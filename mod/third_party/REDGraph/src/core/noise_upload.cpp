#include "core/noise_upload.hpp"
#include "core/engine_250.hpp"
#include "core/engine_231.hpp"
#include "core/internal.hpp"

#include <Windows.h>
#include <bcrypt.h>
#include <wrl/client.h>
#include <intrin.h>
#include <array>
#include <atomic>
#include <bit>
#include <cstring>
#include <memory>
#include <new>
#include <mutex>
#include <utility>

namespace core::noise_upload {
namespace {
using Microsoft::WRL::ComPtr;
constexpr uint32_t Width=64,Height=64,Slices=64,RowBytes=Width*8,SliceBytes=RowBytes*Height,PayloadBytes=SliceBytes*Slices;
constexpr size_t Capacity=4;
constexpr uint64_t SourceBudget=512ull*1024*1024; // actual retained upload resources, charged once per object
constexpr GUID CreationKey{0xc9574531,0x5529,0x49ff,{0xa1,0x35,0x87,0x99,0xf2,0x55,0x8c,0x74}};
constexpr GUID CreationLifeKey{0xc9574532,0x5529,0x49ff,{0xa1,0x35,0x87,0x99,0xf2,0x55,0x8c,0x74}};
constexpr GUID ListKey{0xdd196832,0x86c1,0x4d39,{0xb7,0xa0,0x83,0x4c,0x80,0x2d,0x58,0x10}};
constexpr GUID QueueKey{0x4814c5a1,0x7bb3,0x4986,{0xac,0x25,0x76,0xdc,0x31,0xb7,0x69,0x90}};
constexpr uint64_t MarkerMagic=0x435644434e4f4953ull;
constexpr std::array<uint8_t,32> ReferenceDigest={0x0f,0x14,0x2e,0x95,0xb8,0xfd,0x4c,0x92,0x52,0xb7,0x99,0x39,0x38,0xc9,0x49,0x59,
    0xcd,0xd1,0x6a,0x80,0x07,0x7c,0x44,0xb1,0x93,0xed,0x10,0x16,0x05,0xfc,0x40,0xd5};
enum Reason:uint32_t { None,ObserverUnavailable,CreationUnobserved,GenerationMismatch,CopyUnobserved,IncompleteUpload,
    InvalidFootprint,RecordingChanged,QueueUnverified,FencePending,MarkerMismatch,ResourceWritten,UnsupportedView,
    IdentityChanged,Budget,NativePathUnverified,HooksIncomplete,DuplicateSubmission,FenceFailed,ReferenceMismatch,AliasDiscard,DeviceUnverified };

struct ListStamp { uint64_t generation=0,closed=0; };
struct Candidate {
  ID3D12Resource* resource=nullptr;
  IUnknown* resourceIdentity=nullptr; // non-owning, guarded by CreationLifeKey generation marker
  uint64_t generation=0,listGeneration=0,submission=0,mask=0;
  uint64_t sourceCharge=0;
  uint32_t status=RG_DITHER_UPLOAD_UNAVAILABLE,reason=CopyUnobserved;
  bool submitted=false,recordingReset=false,unsafeRetire=false,copyInFlight=false;
  ComPtr<ID3D12GraphicsCommandList> list;
  ComPtr<IUnknown> listIdentity;
  ComPtr<ID3D12Resource> targetPin,source,readback,marker;
  ComPtr<ID3D12Fence> fence;
  std::unique_ptr<uint8_t[]> payload;
};
std::array<Candidate,Capacity> g_candidates;
std::array<std::array<std::atomic<void*>,3>,Capacity> g_candidatePointers{};
std::array<std::atomic<IUnknown*>,Capacity> g_candidateIdentities{};
std::array<std::atomic<uint64_t>,Capacity> g_candidateLives{};
std::mutex g_mutex,g_hookMutex;
std::atomic<bool> g_enabled{false},g_stopping{false},g_failed{false},g_active{false};
std::atomic<uint64_t> g_generation{0},g_submission{0};
thread_local void* t_forwardedCaller=nullptr;

// Hooks are independent from the later instance-mask hooks. Their saved
// originals chain through these early observers. The host detaches the later
// hooks first. Originals remain published for callers already in flight.
constexpr size_t HookSlots=96,HookTables=32;
struct HookTable {std::atomic<void**> vt{nullptr};std::array<std::atomic<void*>,HookSlots> originals{};
                  std::array<void*,HookSlots> detours{};};
std::array<HookTable,HookTables> g_hooks;
bool module_pinned() noexcept {
  static const bool pinned=[] {HMODULE module=nullptr;return GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_PIN,
      reinterpret_cast<LPCWSTR>(&observe_device),&module)!=FALSE;}();
  return pinned;
}
template<class Fn,class Interface> Fn original(Interface* object,size_t slot) noexcept {
  auto** vt=*reinterpret_cast<void***>(object);
  for(auto& table:g_hooks) {
    const auto known=table.vt.load(std::memory_order_acquire);
    if(known==vt)return reinterpret_cast<Fn>(table.originals[slot].load(std::memory_order_acquire));
    if(!known)break;
  }
  return nullptr;
}
bool patch(void* object,size_t slot,void* detour) noexcept {
  if(!object || slot>=HookSlots)return false;
  auto** vt=*reinterpret_cast<void***>(object);
  MEMORY_BASIC_INFORMATION memory{};
  if(!vt || !VirtualQuery(vt+slot,&memory,sizeof(memory)) || memory.Type!=MEM_IMAGE || memory.State!=MEM_COMMIT ||
      (memory.Protect&(PAGE_NOACCESS|PAGE_GUARD)))return false;
  std::lock_guard lock(g_hookMutex);
  if(g_stopping)return false;
  for(auto& table:g_hooks) {
    const auto known=table.vt.load(std::memory_order_relaxed);
    if(known && known!=vt)continue;
    if(!known)table.vt.store(vt,std::memory_order_release);
    if(table.detours[slot]) {
      // Another REDGraph hook can legitimately chain over this entry later.
      return table.detours[slot]==detour && table.originals[slot].load()!=nullptr;
    }
    DWORD old=0;
    if(!VirtualProtect(vt+slot,sizeof(void*),PAGE_EXECUTE_READWRITE,&old))return false;
    const auto before=vt[slot];bool changed=false;
    MEMORY_BASIC_INFORMATION owner{},self{};
    const bool native=before && VirtualQuery(before,&owner,sizeof(owner)) && owner.Type==MEM_IMAGE &&
        VirtualQuery(reinterpret_cast<void*>(&observe_device),&self,sizeof(self)) && owner.AllocationBase!=self.AllocationBase;
    // Refuse to install above any later REDGraph hook. Its independent
    // detach runs first; restoring it from our earlier layer would be unsafe.
    if(native && before!=detour) {
      table.originals[slot].store(before,std::memory_order_release);
      changed=InterlockedCompareExchangePointer(vt+slot,detour,before)==before;
      if(changed)table.detours[slot]=detour;
    }
    VirtualProtect(vt+slot,sizeof(void*),old,&old);
    return changed;
  }
  return false;
}
template<class T> bool get_stamp(ID3D12Object* object,const GUID& key,T& stamp) noexcept {
  UINT bytes=sizeof(stamp);
  return object && SUCCEEDED(object->GetPrivateData(key,&bytes,&stamp)) && bytes==sizeof(stamp);
}
bool texture_shape(const D3D12_RESOURCE_DESC& d) noexcept {
  return d.Dimension==D3D12_RESOURCE_DIMENSION_TEXTURE2D && d.Width==Width && d.Height==Height &&
      d.DepthOrArraySize==Slices && d.MipLevels==1 && d.SampleDesc.Count==1 && !d.SampleDesc.Quality &&
      d.Flags==D3D12_RESOURCE_FLAG_NONE && (d.Format==DXGI_FORMAT_R16G16B16A16_UNORM || d.Format==DXGI_FORMAT_R16G16B16A16_TYPELESS);
}
bool digest_matches(uint8_t* data) noexcept {
  BCRYPT_ALG_HANDLE algorithm=nullptr;
  if(BCryptOpenAlgorithmProvider(&algorithm,BCRYPT_SHA256_ALGORITHM,nullptr,0)<0)return false;
  std::array<uint8_t,32> digest{};
  const bool valid=BCryptHash(algorithm,nullptr,0,data,PayloadBytes,digest.data(),ULONG(digest.size()))>=0 && digest==ReferenceDigest;
  BCryptCloseAlgorithmProvider(algorithm,0);return valid;
}
bool native_copy_site(const void* caller) noexcept {
  if(!g_base || caller!=reinterpret_cast<void*>(g_base+e250::NoiseUploadCopyReturn))return false;
  // 342f48 receives the native texture's actual upload context, and its
  // verified 343334 CopyTextureRegion call copies a full array subresource.
  constexpr auto& call=e250::NoiseUploadCopyBytes;
  IMAGE_DOS_HEADER dos{};IMAGE_NT_HEADERS64 nt{};SIZE_T read=0;
  if(!ReadProcessMemory(GetCurrentProcess(),reinterpret_cast<void*>(g_base),&dos,sizeof(dos),&read) || read!=sizeof(dos) ||
      dos.e_magic!=IMAGE_DOS_SIGNATURE || dos.e_lfanew<sizeof(dos) || dos.e_lfanew>=0x10000 ||
      !ReadProcessMemory(GetCurrentProcess(),reinterpret_cast<void*>(g_base+dos.e_lfanew),&nt,sizeof(nt),&read) || read!=sizeof(nt) ||
      nt.Signature!=IMAGE_NT_SIGNATURE || nt.FileHeader.TimeDateStamp!=e250::ImageTimestamp || nt.OptionalHeader.SizeOfImage!=e250::ImageSize)return false;
  std::array<uint8_t,sizeof(call)> actual{};
  if(!ReadProcessMemory(GetCurrentProcess(),reinterpret_cast<void*>(g_base+e250::NoiseUploadCopyReturn-sizeof(call)),actual.data(),actual.size(),&read) ||
      read!=actual.size() || std::memcmp(call,actual.data(),actual.size()))return false;
  return true;
}
void revoke(Candidate& c,Reason why) noexcept {
  c.status=RG_DITHER_UPLOAD_REVOKED;c.reason=why;c.payload.reset();
}
void release_mirror(Candidate& c) noexcept {
  if(c.status==RG_DITHER_UPLOAD_SUBMITTED || !c.recordingReset || c.unsafeRetire ||
      (c.submitted && (!c.fence || c.fence->GetCompletedValue()<1)))return;
  c.readback.Reset();c.marker.Reset();c.source.Reset();c.targetPin.Reset();c.fence.Reset();c.list.Reset();c.listIdentity.Reset();
}
Candidate* candidate(ID3D12Resource* resource) noexcept {
  if(!resource)return nullptr;
  ComPtr<IUnknown> identity;
  for(size_t i=0;i<g_candidates.size();++i) {
    auto& c=g_candidates[i];bool match=false;
    for(auto& pointer:g_candidatePointers[i])match|=pointer.load(std::memory_order_relaxed)==resource;
    if(!match && c.resourceIdentity && texture_shape(resource->GetDesc())) {
      if(!identity && FAILED(resource->QueryInterface(IID_PPV_ARGS(&identity)))){g_failed=true;return nullptr;}
      match=identity.Get()==c.resourceIdentity;
    }
    if(!match)continue;
    uint64_t stamp=0;
    if(!get_stamp(resource,CreationKey,stamp) || stamp!=c.generation){revoke(c,GenerationMismatch);continue;}
    return &c;
  }
  return nullptr;
}
bool candidate_pointer(ID3D12Resource* resource) noexcept {
  if(!resource || !g_active || g_stopping)return false;
  for(auto& aliases:g_candidatePointers)for(auto& ptr:aliases)if(ptr.load(std::memory_order_acquire)==resource)return true;
  if(!texture_shape(resource->GetDesc()))return false;
  ComPtr<IUnknown> identity;
  if(FAILED(resource->QueryInterface(IID_PPV_ARGS(&identity)))){g_failed=true;return false;}
  for(auto& known:g_candidateIdentities)if(known.load(std::memory_order_acquire)==identity.Get())return true;
  return false;
}
void written(ID3D12Resource* resource,Reason why=ResourceWritten) noexcept {
  if(!candidate_pointer(resource))return;
  std::lock_guard lock(g_mutex);
  if(auto* c=candidate(resource))revoke(*c,why);
}
class Lifetime final : public IUnknown {
public:
  Lifetime(size_t index,uint64_t serial):index_(index),serial_(serial){}
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id,void** out) override {
    if(!out)return E_POINTER;*out=nullptr;
    if(id!=IID_IUnknown)return E_NOINTERFACE;*out=this;AddRef();return S_OK;
  }
  ULONG STDMETHODCALLTYPE AddRef() override {return ++references_;}
  ULONG STDMETHODCALLTYPE Release() override {const auto left=--references_;if(!left)delete this;return left;}
private:
  ~Lifetime(){g_candidateLives[index_].compare_exchange_strong(serial_,0,std::memory_order_release);}
  std::atomic<ULONG> references_{1};size_t index_;uint64_t serial_;
};
void created(const D3D12_HEAP_PROPERTIES* heap,D3D12_HEAP_FLAGS flags,void** out,bool eligible) noexcept {
  if(!eligible || !heap || heap->Type!=D3D12_HEAP_TYPE_DEFAULT || (flags&D3D12_HEAP_FLAG_SHARED) || !out || !*out || g_stopping || g_failed)return;
  ComPtr<ID3D12Resource> resource;
  if(FAILED(static_cast<IUnknown*>(*out)->QueryInterface(IID_PPV_ARGS(&resource))) || !texture_shape(resource->GetDesc()))return;
  std::lock_guard lock(g_mutex);
  if(candidate(resource.Get()))return;
  for(size_t i=0;i<g_candidates.size();++i) {
    auto& c=g_candidates[i];
    if(c.resource) {
      release_mirror(c);
      if(g_candidateLives[i].load(std::memory_order_acquire) || c.targetPin || c.readback || c.list)continue;
      c={};for(auto& pointer:g_candidatePointers[i])pointer=nullptr;g_candidateIdentities[i]=nullptr;
    }
    const auto generation=++g_generation;
    if(!generation || FAILED(resource->SetPrivateData(CreationKey,sizeof(generation),&generation)))return;
    // LifetimeObserver may be released after this host's logical detach.
    if(!module_pinned())return;
    ComPtr<IUnknown> lifetime;lifetime.Attach(new(std::nothrow) Lifetime(i,generation));if(!lifetime)return;
    g_candidateLives[i]=generation;
    if(FAILED(resource->SetPrivateDataInterface(CreationLifeKey,lifetime.Get()))){g_candidateLives[i]=0;return;}
    ComPtr<IUnknown> identity;if(FAILED(resource.As(&identity)) || !identity)return;
    c.resource=resource.Get();c.resourceIdentity=identity.Get();c.generation=generation;
    ComPtr<ID3D12Resource1> r1;ComPtr<ID3D12Resource2> r2;
    if(SUCCEEDED(resource.As(&r1)))g_candidatePointers[i][1].store(r1.Get(),std::memory_order_release);
    if(SUCCEEDED(resource.As(&r2)))g_candidatePointers[i][2].store(r2.Get(),std::memory_order_release);
    g_candidateIdentities[i].store(c.resourceIdentity,std::memory_order_release);
    g_candidatePointers[i][0].store(c.resource,std::memory_order_release);g_active=true;return;
  }
}
bool source_budget(ID3D12Resource* source,uint64_t charge) noexcept {
  if(!source || !charge || charge>SourceBudget)return false;
  uint64_t retained=0;std::array<ID3D12Resource*,Capacity> counted{};size_t count=0;
  for(const auto& c:g_candidates)if(c.source) {
    auto* existing=c.source.Get();bool duplicate=false;
    for(size_t i=0;i<count;++i)duplicate|=counted[i]==existing;
    if(duplicate)continue;
    if(c.sourceCharge>SourceBudget-retained)return false;
    retained+=c.sourceCharge;counted[count++]=existing;
  }
  for(size_t i=0;i<count;++i)if(counted[i]==source)return true;
  return charge<=SourceBudget-retained;
}
bool allocate(Candidate& c,ID3D12GraphicsCommandList* list,IUnknown* identity,ID3D12Resource* target,ID3D12Resource* source,uint64_t generation) noexcept {
  ComPtr<ID3D12Device> device,sourceDevice,targetDevice;
  if(FAILED(list->GetDevice(IID_PPV_ARGS(&device))) || FAILED(source->GetDevice(IID_PPV_ARGS(&sourceDevice))) ||
      FAILED(target->GetDevice(IID_PPV_ARGS(&targetDevice))) || device.Get()!=sourceDevice.Get() || device.Get()!=targetDevice.Get()) {
    revoke(c,DeviceUnverified);return false;
  }
  const auto sourceDesc=source->GetDesc();
  const auto sourceCharge=device->GetResourceAllocationInfo(0,1,&sourceDesc).SizeInBytes;
  if(sourceCharge<sourceDesc.Width || !source_budget(source,sourceCharge)){revoke(c,Budget);return false;}
  D3D12_RESOURCE_DESC buffer{};buffer.Dimension=D3D12_RESOURCE_DIMENSION_BUFFER;buffer.Width=PayloadBytes+16;buffer.Height=1;
  buffer.DepthOrArraySize=buffer.MipLevels=1;buffer.SampleDesc.Count=1;buffer.Layout=D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
  D3D12_HEAP_PROPERTIES heap{};heap.Type=D3D12_HEAP_TYPE_READBACK;
  if(FAILED(device->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_NONE,&buffer,D3D12_RESOURCE_STATE_COPY_DEST,nullptr,IID_PPV_ARGS(&c.readback)))){revoke(c,Budget);return false;}
  heap.Type=D3D12_HEAP_TYPE_UPLOAD;buffer.Width=32;
  if(FAILED(device->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_NONE,&buffer,D3D12_RESOURCE_STATE_GENERIC_READ,nullptr,IID_PPV_ARGS(&c.marker))) ||
      FAILED(device->CreateFence(0,D3D12_FENCE_FLAG_NONE,IID_PPV_ARGS(&c.fence)))){revoke(c,Budget);return false;}
  void* mapped=nullptr;D3D12_RANGE noRead{0,0},markerRange{0,32};
  if(FAILED(c.marker->Map(0,&noRead,&mapped)) || !mapped){revoke(c,Budget);return false;}
  const uint64_t marker[]={MarkerMagic,c.generation,0,0};std::memcpy(mapped,marker,sizeof(marker));c.marker->Unmap(0,&markerRange);
  c.list=list;c.listIdentity=identity;c.source=source;c.sourceCharge=sourceCharge;c.targetPin=target;c.listGeneration=generation;c.status=RG_DITHER_UPLOAD_RECORDING;c.reason=IncompleteUpload;
  return true;
}
using CopyTextureFn=void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*,const D3D12_TEXTURE_COPY_LOCATION*,UINT,UINT,UINT,const D3D12_TEXTURE_COPY_LOCATION*,const D3D12_BOX*);
void STDMETHODCALLTYPE copyTexture(ID3D12GraphicsCommandList* list,const D3D12_TEXTURE_COPY_LOCATION* dst,UINT x,UINT y,UINT z,
    const D3D12_TEXTURE_COPY_LOCATION* src,const D3D12_BOX* box) {
  const auto forward=original<CopyTextureFn>(list,16);
  const void* forwarded=std::exchange(t_forwardedCaller,nullptr);
  const void* caller=forwarded?forwarded:_ReturnAddress();
  uint64_t generation=0;uint32_t slice=0;uint64_t offset=0;
  if(dst && candidate_pointer(dst->pResource)) {
    std::lock_guard lock(g_mutex);
    if(auto* c=candidate(dst->pResource)) {
      if(c->status!=RG_DITHER_UPLOAD_UNAVAILABLE && c->status!=RG_DITHER_UPLOAD_RECORDING)revoke(*c,ResourceWritten);
      else if(g_failed || !native_copy_site(caller))revoke(*c,NativePathUnverified);
      else {
        ListStamp stamp{};ComPtr<IUnknown> listIdentity;D3D12_HEAP_PROPERTIES heap{};D3D12_HEAP_FLAGS flags{};
        const auto sourceDesc=src && src->pResource?src->pResource->GetDesc():D3D12_RESOURCE_DESC{};
        if(!src || !src->pResource || box || x || y || z || dst->Type!=D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX ||
           dst->SubresourceIndex>=Slices || src->Type!=D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT ||
           sourceDesc.Dimension!=D3D12_RESOURCE_DIMENSION_BUFFER ||
           FAILED(src->pResource->GetHeapProperties(&heap,&flags)) ||
           (heap.Type!=D3D12_HEAP_TYPE_UPLOAD && heap.Type!=D3D12_HEAP_TYPE_GPU_UPLOAD) ||
           src->PlacedFootprint.Offset%D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT || src->PlacedFootprint.Offset>sourceDesc.Width ||
           SliceBytes>sourceDesc.Width-src->PlacedFootprint.Offset || src->PlacedFootprint.Footprint.Width!=Width ||
           src->PlacedFootprint.Footprint.Height!=Height || src->PlacedFootprint.Footprint.Depth!=1 ||
           src->PlacedFootprint.Footprint.RowPitch!=RowBytes ||
           (src->PlacedFootprint.Footprint.Format!=DXGI_FORMAT_R16G16B16A16_UNORM && src->PlacedFootprint.Footprint.Format!=DXGI_FORMAT_R16G16B16A16_TYPELESS)) {
          revoke(*c,InvalidFootprint);
        } else if(list->GetType()!=D3D12_COMMAND_LIST_TYPE_COPY || FAILED(list->QueryInterface(IID_PPV_ARGS(&listIdentity))) || !listIdentity ||
                  !get_stamp(list,ListKey,stamp) || !stamp.generation || stamp.closed) {
          revoke(*c,RecordingChanged);
        } else if(c->status==RG_DITHER_UPLOAD_RECORDING && (c->copyInFlight || c->listIdentity.Get()!=listIdentity.Get() || c->listGeneration!=stamp.generation ||
                  c->source.Get()!=src->pResource || (c->mask&(1ull<<dst->SubresourceIndex))))revoke(*c,RecordingChanged);
        else if(c->status==RG_DITHER_UPLOAD_RECORDING || allocate(*c,list,listIdentity.Get(),dst->pResource,src->pResource,stamp.generation)) {
          generation=c->generation;slice=dst->SubresourceIndex;offset=src->PlacedFootprint.Offset;c->copyInFlight=true;
        }
      }
    }
  }
  forward(list,dst,x,y,z,src,box);
  if(!generation)return;
  ComPtr<ID3D12Resource> readback,source,marker;bool first=false,last=false;
  {
    std::lock_guard lock(g_mutex);
    auto* c=candidate(dst->pResource);
    if(!c || c->generation!=generation || c->status!=RG_DITHER_UPLOAD_RECORDING)return;
    readback=c->readback;source=c->source;marker=c->marker;first=!c->mask;last=(c->mask|(1ull<<slice))==UINT64_MAX;
  }
  // Mirror the exact bytes that the actual game copy consumed, on the same
  // COPY list. ResourceBarrier is never called on the real texture.
  if(first)list->CopyBufferRegion(readback.Get(),PayloadBytes,marker.Get(),16,16);
  list->CopyBufferRegion(readback.Get(),uint64_t(slice)*SliceBytes,source.Get(),offset,SliceBytes);
  if(last)list->CopyBufferRegion(readback.Get(),PayloadBytes,marker.Get(),0,16);
  std::lock_guard lock(g_mutex);
  if(auto* c=candidate(dst->pResource);c && c->generation==generation && c->status==RG_DITHER_UPLOAD_RECORDING) {
    c->mask|=1ull<<slice;c->copyInFlight=false;
  }
}
using CloseFn=HRESULT(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*);
HRESULT STDMETHODCALLTYPE closeList(ID3D12GraphicsCommandList* list) {
  const auto result=original<CloseFn>(list,9)(list);
  if(!g_stopping && list->GetType()==D3D12_COMMAND_LIST_TYPE_COPY) {
    ListStamp stamp{};
    if(get_stamp(list,ListKey,stamp)) {
      stamp.closed=SUCCEEDED(result);
      if(FAILED(list->SetPrivateData(ListKey,sizeof(stamp),&stamp)))g_failed=true;
    }
  }
  return result;
}
using ResetFn=HRESULT(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*,ID3D12CommandAllocator*,ID3D12PipelineState*);
HRESULT STDMETHODCALLTYPE resetList(ID3D12GraphicsCommandList* list,ID3D12CommandAllocator* allocator,ID3D12PipelineState* pso) {
  ListStamp previous{};ComPtr<IUnknown> identity;
  const bool copy=!g_stopping && list->GetType()==D3D12_COMMAND_LIST_TYPE_COPY;
  const bool identified=copy && g_active && get_stamp(list,ListKey,previous) && SUCCEEDED(list->QueryInterface(IID_PPV_ARGS(&identity))) && identity;
  const auto result=original<ResetFn>(list,10)(list,allocator,pso);
  if(copy && !g_stopping) {
    if(g_active && SUCCEEDED(result)) {
      std::lock_guard lock(g_mutex);
      for(auto& c:g_candidates)if(c.listIdentity && identified && c.listIdentity.Get()==identity.Get()) {
        if(c.listGeneration!=previous.generation){c.unsafeRetire=true;revoke(c,RecordingChanged);continue;}
        if(!c.submitted){if(c.mask || c.copyInFlight)c.unsafeRetire=true;revoke(c,RecordingChanged);}
        c.recordingReset=true;c.list.Reset();c.listIdentity.Reset();release_mirror(c);
      }
    }
    ListStamp stamp{SUCCEEDED(result)?++g_generation:0,0};
    if(FAILED(list->SetPrivateData(ListKey,sizeof(stamp),&stamp)))g_failed=true;
  }
  return result;
}
using CopyResourceFn=void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*,ID3D12Resource*,ID3D12Resource*);
void STDMETHODCALLTYPE copyResource(ID3D12GraphicsCommandList* list,ID3D12Resource* dst,ID3D12Resource* src) {written(dst);original<CopyResourceFn>(list,17)(list,dst,src);}
using TilesFn=void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*,ID3D12Resource*,const D3D12_TILED_RESOURCE_COORDINATE*,const D3D12_TILE_REGION_SIZE*,ID3D12Resource*,UINT64,D3D12_TILE_COPY_FLAGS);
void STDMETHODCALLTYPE copyTiles(ID3D12GraphicsCommandList* list,ID3D12Resource* tiled,const D3D12_TILED_RESOURCE_COORDINATE* coordinate,
    const D3D12_TILE_REGION_SIZE* size,ID3D12Resource* buffer,UINT64 offset,D3D12_TILE_COPY_FLAGS flags) {
  if(!(flags&D3D12_TILE_COPY_FLAG_SWIZZLED_TILED_RESOURCE_TO_LINEAR_BUFFER))written(tiled);
  original<TilesFn>(list,18)(list,tiled,coordinate,size,buffer,offset,flags);
}
using ResolveFn=void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*,ID3D12Resource*,UINT,ID3D12Resource*,UINT,DXGI_FORMAT);
void STDMETHODCALLTYPE resolve(ID3D12GraphicsCommandList* list,ID3D12Resource* dst,UINT ds,ID3D12Resource* src,UINT ss,DXGI_FORMAT format) {
  written(dst);original<ResolveFn>(list,19)(list,dst,ds,src,ss,format);
}
using BarrierFn=void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*,UINT,const D3D12_RESOURCE_BARRIER*);
void STDMETHODCALLTYPE barrier(ID3D12GraphicsCommandList* list,UINT count,const D3D12_RESOURCE_BARRIER* barriers) {
  if(g_active && barriers)for(UINT i=0;i<count;++i)if(barriers[i].Type==D3D12_RESOURCE_BARRIER_TYPE_ALIASING) {
    // A committed resource has its own allocation. Wildcard aliasing of
    // unrelated placed resources cannot alias it. Explicit references revoke.
    written(barriers[i].Aliasing.pResourceBefore,AliasDiscard);written(barriers[i].Aliasing.pResourceAfter,AliasDiscard);
  }
  original<BarrierFn>(list,26)(list,count,barriers);
}
using DiscardFn=void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*,ID3D12Resource*,const D3D12_DISCARD_REGION*);
void STDMETHODCALLTYPE discard(ID3D12GraphicsCommandList* list,ID3D12Resource* resource,const D3D12_DISCARD_REGION* region) {written(resource,AliasDiscard);original<DiscardFn>(list,51)(list,resource,region);}
using ResolveRegionFn=void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList1*,ID3D12Resource*,UINT,UINT,UINT,ID3D12Resource*,UINT,const D3D12_RECT*,DXGI_FORMAT,D3D12_RESOLVE_MODE);
void STDMETHODCALLTYPE resolveRegion(ID3D12GraphicsCommandList1* list,ID3D12Resource* dst,UINT ds,UINT x,UINT y,ID3D12Resource* src,UINT ss,const D3D12_RECT* rect,DXGI_FORMAT format,D3D12_RESOLVE_MODE mode) {
  written(dst);original<ResolveRegionFn>(list,64)(list,dst,ds,x,y,src,ss,rect,format,mode);
}
using EnhancedFn=void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList7*,UINT,const D3D12_BARRIER_GROUP*);
void STDMETHODCALLTYPE enhanced(ID3D12GraphicsCommandList7* list,UINT count,const D3D12_BARRIER_GROUP* groups) {
  if(g_active && groups)for(UINT i=0;i<count;++i)if(groups[i].Type==D3D12_BARRIER_TYPE_TEXTURE && groups[i].pTextureBarriers)
    for(UINT j=0;j<groups[i].NumBarriers;++j)if(groups[i].pTextureBarriers[j].Flags&D3D12_TEXTURE_BARRIER_FLAG_DISCARD)
      written(groups[i].pTextureBarriers[j].pResource,AliasDiscard);
  original<EnhancedFn>(list,80)(list,count,groups);
}
void install_list(void** out,bool initiallyClosed) noexcept {
  if(!out || !*out || g_stopping)return;
  ComPtr<ID3D12GraphicsCommandList> list;
  if(FAILED(static_cast<IUnknown*>(*out)->QueryInterface(IID_PPV_ARGS(&list))))return;
  const auto install=[&](void* object) {
    return patch(object,9,reinterpret_cast<void*>(&closeList)) && patch(object,10,reinterpret_cast<void*>(&resetList)) &&
      patch(object,16,reinterpret_cast<void*>(&copyTexture)) && patch(object,17,reinterpret_cast<void*>(&copyResource)) &&
      patch(object,18,reinterpret_cast<void*>(&copyTiles)) && patch(object,19,reinterpret_cast<void*>(&resolve)) &&
      patch(object,26,reinterpret_cast<void*>(&barrier)) && patch(object,51,reinterpret_cast<void*>(&discard));
  };
  bool valid=install(list.Get());
  ComPtr<ID3D12GraphicsCommandList1> list1;
  if(SUCCEEDED(list.As(&list1)))valid=install(list1.Get()) && patch(list1.Get(),64,reinterpret_cast<void*>(&resolveRegion)) && valid;
  // Every inherited interface that could bypass the base vtable must use
  // the same mutation observers. Most drivers return the identical object.
  const auto installLater=[&](auto& iface,bool enhancedBarrier) {
    if(FAILED(list.As(&iface)))return true;
    return install(iface.Get()) && patch(iface.Get(),64,reinterpret_cast<void*>(&resolveRegion)) &&
        (!enhancedBarrier || patch(iface.Get(),80,reinterpret_cast<void*>(&enhanced)));
  };
  ComPtr<ID3D12GraphicsCommandList2> list2;ComPtr<ID3D12GraphicsCommandList3> list3;
  ComPtr<ID3D12GraphicsCommandList4> list4;ComPtr<ID3D12GraphicsCommandList5> list5;ComPtr<ID3D12GraphicsCommandList6> list6;
  valid=installLater(list2,false) && installLater(list3,false) && installLater(list4,false) &&
        installLater(list5,false) && installLater(list6,false) && valid;
  ComPtr<ID3D12GraphicsCommandList7> list7;
  ComPtr<ID3D12GraphicsCommandList8> list8;ComPtr<ID3D12GraphicsCommandList9> list9;ComPtr<ID3D12GraphicsCommandList10> list10;
  valid=installLater(list7,true) && installLater(list8,true) && installLater(list9,true) && installLater(list10,true) && valid;
  if(!valid)g_failed=true;
  if(list->GetType()==D3D12_COMMAND_LIST_TYPE_COPY) {
    ListStamp stamp{++g_generation,initiallyClosed?1u:0u};
    if(FAILED(list->SetPrivateData(ListKey,sizeof(stamp),&stamp)))g_failed=true;
  }
}
using ExecuteFn=void(STDMETHODCALLTYPE*)(ID3D12CommandQueue*,UINT,ID3D12CommandList* const*);
void STDMETHODCALLTYPE execute(ID3D12CommandQueue* queue,UINT count,ID3D12CommandList* const* lists) {
  struct Pending {Candidate* candidate=nullptr;uint64_t serial=0;ComPtr<ID3D12Fence> fence;};std::array<Pending,Capacity> pending{};size_t used=0;
  if(g_active && !g_stopping && queue->GetDesc().Type==D3D12_COMMAND_LIST_TYPE_COPY) {
    std::lock_guard lock(g_mutex);
    uint64_t queueId=0;const bool known=get_stamp(queue,QueueKey,queueId) && queueId && lists && count<=256;
    for(auto& c:g_candidates)if(c.listIdentity) {
      if(!lists || count>256){c.unsafeRetire=true;revoke(c,QueueUnverified);continue;}
      UINT occurrences=0;bool identitiesKnown=true;
      for(UINT i=0;i<count;++i) {
        ComPtr<IUnknown> identity;
        if(!lists[i] || FAILED(lists[i]->QueryInterface(IID_PPV_ARGS(&identity))) || !identity){identitiesKnown=false;continue;}
        occurrences+=identity.Get()==c.listIdentity.Get();
      }
      if(!identitiesKnown){c.unsafeRetire=true;revoke(c,QueueUnverified);continue;}
      if(!occurrences)continue;
      ListStamp stamp{};
      if(!get_stamp(c.list.Get(),ListKey,stamp) || stamp.generation!=c.listGeneration || !stamp.closed) {c.unsafeRetire=true;revoke(c,RecordingChanged);continue;}
      if(c.submitted || occurrences!=1){c.unsafeRetire=true;revoke(c,DuplicateSubmission);continue;}
      c.submitted=true;c.submission=++g_submission;
      if(c.status==RG_DITHER_UPLOAD_RECORDING && c.mask==UINT64_MAX && !c.copyInFlight && known && !g_failed)c.status=RG_DITHER_UPLOAD_SUBMITTED,c.reason=FencePending;
      else revoke(c,known?IncompleteUpload:QueueUnverified);
      if(c.fence)pending[used++]={&c,c.submission,c.fence};
    }
  }
  original<ExecuteFn>(queue,10)(queue,count,lists);
  // Queue-local fence only, with no Wait or CPU blocking of engine work.
  for(size_t i=0;i<used;++i) {
    auto& p=pending[i];const HRESULT hr=queue->Signal(p.fence.Get(),1);
    if(FAILED(hr)){std::lock_guard lock(g_mutex);if(p.candidate->submission==p.serial)revoke(*p.candidate,FenceFailed);}
  }
}
using CreateQueueFn=HRESULT(STDMETHODCALLTYPE*)(ID3D12Device*,const D3D12_COMMAND_QUEUE_DESC*,REFIID,void**);
void install_queue(const D3D12_COMMAND_QUEUE_DESC* desc,void** out) noexcept {
  if(!desc || desc->Type!=D3D12_COMMAND_LIST_TYPE_COPY || !out || !*out || g_stopping)return;
  ComPtr<ID3D12CommandQueue> queue;
  if(FAILED(static_cast<IUnknown*>(*out)->QueryInterface(IID_PPV_ARGS(&queue))) ||
     !patch(queue.Get(),10,reinterpret_cast<void*>(&execute)))g_failed=true;
  else {const uint64_t identity=++g_generation;if(FAILED(queue->SetPrivateData(QueueKey,sizeof(identity),&identity)))g_failed=true;}
}
HRESULT STDMETHODCALLTYPE createQueue(ID3D12Device* device,const D3D12_COMMAND_QUEUE_DESC* desc,REFIID id,void** out) {
  const HRESULT hr=original<CreateQueueFn>(device,8)(device,desc,id,out);
  if(SUCCEEDED(hr))install_queue(desc,out);
  return hr;
}
using CreateQueue1Fn=HRESULT(STDMETHODCALLTYPE*)(ID3D12Device9*,const D3D12_COMMAND_QUEUE_DESC*,REFIID,REFIID,void**);
HRESULT STDMETHODCALLTYPE createQueue1(ID3D12Device9* device,const D3D12_COMMAND_QUEUE_DESC* desc,REFIID creator,REFIID id,void** out) {
  const HRESULT hr=original<CreateQueue1Fn>(device,75)(device,desc,creator,id,out);
  if(SUCCEEDED(hr))install_queue(desc,out);return hr;
}
using CreateListFn=HRESULT(STDMETHODCALLTYPE*)(ID3D12Device*,UINT,D3D12_COMMAND_LIST_TYPE,ID3D12CommandAllocator*,ID3D12PipelineState*,REFIID,void**);
HRESULT STDMETHODCALLTYPE createList(ID3D12Device* dev,UINT mask,D3D12_COMMAND_LIST_TYPE type,ID3D12CommandAllocator* allocator,ID3D12PipelineState* pso,REFIID id,void** out) {
  const HRESULT hr=original<CreateListFn>(dev,12)(dev,mask,type,allocator,pso,id,out);
  if(SUCCEEDED(hr))install_list(out,false);return hr;
}
using CreateList1Fn=HRESULT(STDMETHODCALLTYPE*)(ID3D12Device4*,UINT,D3D12_COMMAND_LIST_TYPE,D3D12_COMMAND_LIST_FLAGS,REFIID,void**);
HRESULT STDMETHODCALLTYPE createList1(ID3D12Device4* dev,UINT mask,D3D12_COMMAND_LIST_TYPE type,D3D12_COMMAND_LIST_FLAGS flags,REFIID id,void** out) {
  const HRESULT hr=original<CreateList1Fn>(dev,51)(dev,mask,type,flags,id,out);
  if(SUCCEEDED(hr))install_list(out,true);return hr;
}
using CreateResourceFn=HRESULT(STDMETHODCALLTYPE*)(ID3D12Device*,const D3D12_HEAP_PROPERTIES*,D3D12_HEAP_FLAGS,const D3D12_RESOURCE_DESC*,D3D12_RESOURCE_STATES,const D3D12_CLEAR_VALUE*,REFIID,void**);
HRESULT STDMETHODCALLTYPE createResource(ID3D12Device* dev,const D3D12_HEAP_PROPERTIES* heap,D3D12_HEAP_FLAGS flags,const D3D12_RESOURCE_DESC* desc,D3D12_RESOURCE_STATES state,const D3D12_CLEAR_VALUE* clear,REFIID id,void** out) {
  const HRESULT hr=original<CreateResourceFn>(dev,27)(dev,heap,flags,desc,state,clear,id,out);
  if(SUCCEEDED(hr))created(heap,flags,out,desc && texture_shape(*desc));return hr;
}
using CreateResource1Fn=HRESULT(STDMETHODCALLTYPE*)(ID3D12Device4*,const D3D12_HEAP_PROPERTIES*,D3D12_HEAP_FLAGS,const D3D12_RESOURCE_DESC*,D3D12_RESOURCE_STATES,const D3D12_CLEAR_VALUE*,ID3D12ProtectedResourceSession*,REFIID,void**);
HRESULT STDMETHODCALLTYPE createResource1(ID3D12Device4* dev,const D3D12_HEAP_PROPERTIES* heap,D3D12_HEAP_FLAGS flags,const D3D12_RESOURCE_DESC* desc,D3D12_RESOURCE_STATES state,const D3D12_CLEAR_VALUE* clear,ID3D12ProtectedResourceSession* session,REFIID id,void** out) {
  const HRESULT hr=original<CreateResource1Fn>(dev,53)(dev,heap,flags,desc,state,clear,session,id,out);
  if(SUCCEEDED(hr))created(heap,flags,out,!session && desc && texture_shape(*desc));return hr;
}
using CreateResource2Fn=HRESULT(STDMETHODCALLTYPE*)(ID3D12Device8*,const D3D12_HEAP_PROPERTIES*,D3D12_HEAP_FLAGS,const D3D12_RESOURCE_DESC1*,D3D12_RESOURCE_STATES,const D3D12_CLEAR_VALUE*,ID3D12ProtectedResourceSession*,REFIID,void**);
HRESULT STDMETHODCALLTYPE createResource2(ID3D12Device8* dev,const D3D12_HEAP_PROPERTIES* heap,D3D12_HEAP_FLAGS flags,const D3D12_RESOURCE_DESC1* desc,D3D12_RESOURCE_STATES state,const D3D12_CLEAR_VALUE* clear,ID3D12ProtectedResourceSession* session,REFIID id,void** out) {
  const HRESULT hr=original<CreateResource2Fn>(dev,69)(dev,heap,flags,desc,state,clear,session,id,out);
  if(SUCCEEDED(hr))created(heap,flags,out,!session && desc && desc->Dimension==D3D12_RESOURCE_DIMENSION_TEXTURE2D && desc->Width==Width && desc->Height==Height);return hr;
}
using CreateResource3Fn=HRESULT(STDMETHODCALLTYPE*)(ID3D12Device10*,const D3D12_HEAP_PROPERTIES*,D3D12_HEAP_FLAGS,const D3D12_RESOURCE_DESC1*,D3D12_BARRIER_LAYOUT,const D3D12_CLEAR_VALUE*,ID3D12ProtectedResourceSession*,UINT32,const DXGI_FORMAT*,REFIID,void**);
HRESULT STDMETHODCALLTYPE createResource3(ID3D12Device10* dev,const D3D12_HEAP_PROPERTIES* heap,D3D12_HEAP_FLAGS flags,const D3D12_RESOURCE_DESC1* desc,D3D12_BARRIER_LAYOUT layout,const D3D12_CLEAR_VALUE* clear,ID3D12ProtectedResourceSession* session,UINT32 formats,const DXGI_FORMAT* castable,REFIID id,void** out) {
  const HRESULT hr=original<CreateResource3Fn>(dev,76)(dev,heap,flags,desc,layout,clear,session,formats,castable,id,out);
  if(SUCCEEDED(hr))created(heap,flags,out,!session && desc && desc->Dimension==D3D12_RESOURCE_DIMENSION_TEXTURE2D && desc->Width==Width && desc->Height==Height);return hr;
}
void refresh(Candidate& c) noexcept {
  if(c.status!=RG_DITHER_UPLOAD_SUBMITTED || !c.fence)return;
  const auto completed=c.fence->GetCompletedValue();
  if(completed==UINT64_MAX){revoke(c,FenceFailed);return;}
  if(completed<1)return;
  void* mapped=nullptr;D3D12_RANGE read{0,PayloadBytes+16},none{0,0};
  if(FAILED(c.readback->Map(0,&read,&mapped)) || !mapped){revoke(c,MarkerMismatch);return;}
  uint64_t marker[2]{};std::memcpy(marker,static_cast<uint8_t*>(mapped)+PayloadBytes,16);
  if(marker[0]!=MarkerMagic || marker[1]!=c.generation)revoke(c,MarkerMismatch);
  else if(!digest_matches(static_cast<uint8_t*>(mapped)))revoke(c,ReferenceMismatch);
  else {
    c.payload.reset(new(std::nothrow) uint8_t[PayloadBytes]);
    if(!c.payload)revoke(c,Budget);
    else {std::memcpy(c.payload.get(),mapped,PayloadBytes);c.status=RG_DITHER_UPLOAD_VERIFIED;c.reason=None;}
  }
  c.readback->Unmap(0,&none);
  // Keep every command-list resource until its next successful Reset as
  // well as the queue fence. A closed list can legally execute again.
  release_mirror(c);
}
void describe(Candidate& c,rg_dither_upload_row& evidence) noexcept {
  refresh(c);release_mirror(c);evidence.status=c.status;evidence.reason=c.reason;evidence.upload_generation=c.generation;
  evidence.list_generation=c.listGeneration;evidence.submission_id=c.submission;
  evidence.fence_value=c.status==RG_DITHER_UPLOAD_VERIFIED?1u:0u;evidence.copied_slices=std::popcount(c.mask);
  evidence.payload_bytes=c.status==RG_DITHER_UPLOAD_VERIFIED?PayloadBytes:0u;
}
bool valid_mapping(uint32_t mapping) noexcept {
  if((mapping&0xfffff000u)!=D3D12_SHADER_COMPONENT_MAPPING_ALWAYS_SET_BIT_AVOIDING_ZEROMEM_MISTAKES)return false;
  for(UINT i=0;i<4;++i)if(D3D12_DECODE_SHADER_4_COMPONENT_MAPPING(i,mapping)>D3D12_SHADER_COMPONENT_MAPPING_FORCE_VALUE_1)return false;
  return true;
}
} // namespace

void* forwarded_copy_caller(void* caller) noexcept {return std::exchange(t_forwardedCaller,caller);}

void observe_device(ID3D12Device* device) noexcept {
  if(!device || g_stopping || !module_pinned())return;
  const auto base=[&](void* iface) {return patch(iface,8,reinterpret_cast<void*>(&createQueue)) && patch(iface,12,reinterpret_cast<void*>(&createList)) &&
      patch(iface,27,reinterpret_cast<void*>(&createResource));};
  const auto four=[&](void* iface){return base(iface) && patch(iface,51,reinterpret_cast<void*>(&createList1)) && patch(iface,53,reinterpret_cast<void*>(&createResource1));};
  const auto eight=[&](void* iface){return four(iface) && patch(iface,69,reinterpret_cast<void*>(&createResource2));};
  const auto ten=[&](void* iface){return eight(iface) && patch(iface,75,reinterpret_cast<void*>(&createQueue1)) && patch(iface,76,reinterpret_cast<void*>(&createResource3));};
  const auto alias=[&](auto& iface,const auto& install){return FAILED(device->QueryInterface(IID_PPV_ARGS(&iface))) || install(iface.Get());};
  bool ready=base(device);
  ComPtr<ID3D12Device1> d1;ComPtr<ID3D12Device2> d2;ComPtr<ID3D12Device3> d3;
  ready=alias(d1,base) && alias(d2,base) && alias(d3,base) && ready;
  ComPtr<ID3D12Device4> d4;
  ComPtr<ID3D12Device5> d5;ComPtr<ID3D12Device6> d6;ComPtr<ID3D12Device7> d7;
  ready=alias(d4,four) && alias(d5,four) && alias(d6,four) && alias(d7,four) && ready;
  ComPtr<ID3D12Device8> d8;
  if(SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&d8))))ready=eight(d8.Get()) && ready;
  ComPtr<ID3D12Device9> d9;
  if(SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&d9))))ready=eight(d9.Get()) && patch(d9.Get(),75,reinterpret_cast<void*>(&createQueue1)) && ready;
  ComPtr<ID3D12Device10> d10;
  ComPtr<ID3D12Device11> d11;ComPtr<ID3D12Device12> d12;ComPtr<ID3D12Device13> d13;ComPtr<ID3D12Device14> d14;
  ready=alias(d10,ten) && alias(d11,ten) && alias(d12,ten) && alias(d13,ten) && alias(d14,ten) && ready;
  if(ready)g_enabled=true;else g_failed=true;
}
void detach() noexcept {
  g_stopping=true;g_enabled=false;
  {std::lock_guard lock(g_hookMutex);for(auto& table:g_hooks) {
    auto** vt=table.vt.load();if(!vt)break;
    for(size_t i=0;i<HookSlots;++i)if(table.detours[i]) {
      DWORD old=0;if(!VirtualProtect(vt+i,sizeof(void*),PAGE_EXECUTE_READWRITE,&old))continue;
      InterlockedCompareExchangePointer(vt+i,table.originals[i].load(),table.detours[i]);VirtualProtect(vt+i,sizeof(void*),old,&old);
    }
  }}
  std::lock_guard lock(g_mutex);
  for(auto& c:g_candidates) {
    // COPY queue may still execute a mirror recorded in an abandoned command
    // list. Retain the bounded pins until process teardown unless its own
    // queue fence completed or a successful Reset discarded the recording.
    if(c.fence && (c.unsafeRetire || !c.recordingReset || (c.submitted && c.fence->GetCompletedValue()<1))) {
      c.list.Detach();c.source.Detach();c.targetPin.Detach();c.marker.Detach();c.readback.Detach();c.fence.Detach();
    }
    c={};
  }
}
void snapshot(ID3D12Resource* resource,const D3D12_SHADER_RESOURCE_VIEW_DESC& view,rg_dither_upload_row& evidence) noexcept {
  evidence.status=RG_DITHER_UPLOAD_UNAVAILABLE;evidence.reason=ObserverUnavailable;
  evidence.component_mapping=view.Shader4ComponentMapping;
  if(g_failed){evidence.reason=HooksIncomplete;return;}
  if(!g_enabled || g_stopping)return;
  if(!resource || view.Format!=DXGI_FORMAT_R16G16B16A16_UNORM || view.ViewDimension!=D3D12_SRV_DIMENSION_TEXTURE2DARRAY ||
      view.Texture2DArray.MostDetailedMip || (view.Texture2DArray.MipLevels!=1 && view.Texture2DArray.MipLevels!=UINT32_MAX) || view.Texture2DArray.FirstArraySlice ||
      view.Texture2DArray.ArraySize!=Slices || view.Texture2DArray.PlaneSlice || !valid_mapping(view.Shader4ComponentMapping)) {
    evidence.reason=UnsupportedView;return;
  }
  std::lock_guard lock(g_mutex);
  if(auto* c=candidate(resource))describe(*c,evidence);else evidence.reason=CreationUnobserved;
}
bool current(ID3D12Resource* resource,rg_dither_upload_row& evidence) noexcept {
  std::lock_guard lock(g_mutex);
  if(g_failed || g_stopping){evidence.status=RG_DITHER_UPLOAD_REVOKED;evidence.reason=HooksIncomplete;evidence.payload_bytes=0;return false;}
  auto* c=candidate(resource);
  if(!c || c->generation!=evidence.upload_generation) {evidence.status=RG_DITHER_UPLOAD_REVOKED;evidence.reason=IdentityChanged;evidence.payload_bytes=0;return false;}
  describe(*c,evidence);return evidence.status==RG_DITHER_UPLOAD_VERIFIED && c->payload!=nullptr;
}
bool read_slice(ID3D12Resource* resource,rg_dither_upload_row& evidence,uint32_t slice,uint32_t* words) noexcept {
  if(!words || slice>=Slices || !valid_mapping(evidence.component_mapping))return false;
  std::lock_guard lock(g_mutex);
  auto* c=candidate(resource);
  if(g_failed || g_stopping || !c || c->generation!=evidence.upload_generation || c->status!=RG_DITHER_UPLOAD_VERIFIED || !c->payload)return false;
  const uint32_t component=D3D12_DECODE_SHADER_4_COMPONENT_MAPPING(0,evidence.component_mapping);
  const auto* base=c->payload.get()+uint64_t(slice)*SliceBytes;
  for(uint32_t i=0;i<Width*Height;++i) {
    float value=0;
    if(component==D3D12_SHADER_COMPONENT_MAPPING_FORCE_VALUE_1)value=1;
    else if(component<4){uint16_t raw=0;std::memcpy(&raw,base+8*i+2*component,2);value=float(raw)/65535.0f;}
    words[i]=std::bit_cast<uint32_t>(value);
  }
  return true;
}
} // namespace core::noise_upload

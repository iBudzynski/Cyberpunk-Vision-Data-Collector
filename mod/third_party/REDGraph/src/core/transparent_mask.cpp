#include "transparent_mask.hpp"
#include "transparent_depth_shader.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstring>
#include <mutex>
#include <wrl/client.h>

namespace core::transparent_mask {
namespace {
using Microsoft::WRL::ComPtr;

[[maybe_unused]] constexpr char TransparentDepthSource[]=R"transparentdepth(
Texture2D<float> fragmentDepth : register(t0);
Texture2D<float> sceneDepth : register(t1);
RWByteAddressBuffer output : register(u0);
cbuffer Constants : register(b0) { uint4 marker0; uint4 marker1; uint4 marker2; }
[numthreads(8,8,1)] void main(uint3 id : SV_DispatchThreadID) {
    if (all(id.xy==uint2(0,0))) {
        output.Store4(0,marker0);
        output.Store4(16,marker1);
        output.Store4(32,marker2);
    }
    if (id.x>=marker2.x || id.y>=marker2.y) return;
    uint address=48+8*(id.y*marker2.x+id.x);
    output.Store2(address,uint2(asuint(fragmentDepth.Load(int3(id.xy,0))),
                               asuint(sceneDepth.Load(int3(id.xy,0)))));
}
)transparentdepth";

constexpr uint32_t MaxSlots=RG_TRANSPARENT_MASK_CAPACITY;
constexpr uint64_t GpuBudget=RG_TRANSPARENT_MASK_BUDGET_BYTES;
constexpr uint32_t MarkerMagic=0x54524E35u;
constexpr uint32_t InvalidSlot=UINT32_MAX;

struct Marker {
  uint64_t frame,draw,generation;
  uint32_t phase,magic,width,height,label,materialClass;
};
static_assert(sizeof(Marker)==48);

struct Layout {
  uint32_t width=0,height=0,rowPitch=0;
  uint64_t colorStride=0,depthOffset=0,depthBytes=0,markerOffset=0,readbackBytes=0;
};

struct Slot {
  SlotInfo info;
  ComPtr<ID3D12Resource> privateDepth,output,readback,color,sceneDepth;
  ComPtr<ID3D12GraphicsCommandList> list;
};

struct Capture {
  Stats summary;
  Layout layout;
  ComPtr<ID3D12Device> device;
  ComPtr<IUnknown> deviceIdentity;
  ComPtr<ID3D12RootSignature> root;
  ComPtr<ID3D12PipelineState> pso;
  ComPtr<ID3D12DescriptorHeap> shaderViews,depthViews;
  ComPtr<ID3D12Resource> marks;
  UINT shaderStride=0,depthStride=0;
  std::array<Slot,MaxSlots> slots;
};

std::mutex g_mutex;
Capture g_capture;
bool g_pendingRetire=false;

constexpr uint64_t align(uint64_t value,uint64_t alignment) {
  return (value+alignment-1)&~(alignment-1);
}

Layout layout(uint32_t width,uint32_t height) {
  Layout result{};
  if (!width || !height || width>D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION || height>D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION)
    return result;
  result.width=width;result.height=height;
  result.rowPitch=uint32_t(align(uint64_t(width)*8,D3D12_TEXTURE_DATA_PITCH_ALIGNMENT));
  result.colorStride=align(uint64_t(result.rowPitch)*height,D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT);
  result.depthOffset=2*result.colorStride;
  result.depthBytes=sizeof(Marker)+uint64_t(width)*height*8;
  result.markerOffset=result.depthOffset+result.depthBytes;
  result.readbackBytes=result.markerOffset+sizeof(Marker);
  if (result.depthBytes>UINT32_MAX || result.readbackBytes>GpuBudget) return {};
  return result;
}

D3D12_RESOURCE_DESC buffer_desc(uint64_t bytes,D3D12_RESOURCE_FLAGS flags=D3D12_RESOURCE_FLAG_NONE) {
  D3D12_RESOURCE_DESC desc{};
  desc.Dimension=D3D12_RESOURCE_DIMENSION_BUFFER;desc.Width=bytes;desc.Height=1;
  desc.DepthOrArraySize=1;desc.MipLevels=1;desc.SampleDesc.Count=1;
  desc.Layout=D3D12_TEXTURE_LAYOUT_ROW_MAJOR;desc.Flags=flags;
  return desc;
}

D3D12_RESOURCE_DESC depth_desc(const Layout& l) {
  D3D12_RESOURCE_DESC desc{};
  desc.Dimension=D3D12_RESOURCE_DIMENSION_TEXTURE2D;desc.Width=l.width;desc.Height=l.height;
  desc.DepthOrArraySize=1;desc.MipLevels=1;desc.Format=DXGI_FORMAT_R32G8X24_TYPELESS;
  desc.SampleDesc.Count=1;desc.Layout=D3D12_TEXTURE_LAYOUT_UNKNOWN;
  desc.Flags=D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
  return desc;
}

bool resource(ID3D12Device* device,const D3D12_RESOURCE_DESC& desc,D3D12_HEAP_TYPE type,
              D3D12_RESOURCE_STATES state,ComPtr<ID3D12Resource>& out,const D3D12_CLEAR_VALUE* clear=nullptr) {
  D3D12_HEAP_PROPERTIES heap{};heap.Type=type;heap.CreationNodeMask=heap.VisibleNodeMask=1;
  return SUCCEEDED(device->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_NONE,&desc,state,clear,IID_PPV_ARGS(&out)));
}

uint64_t allocation(ID3D12Device* device,const D3D12_RESOURCE_DESC& desc) {
  return device->GetResourceAllocationInfo(0,1,&desc).SizeInBytes;
}

bool create_pipeline(Capture& c) {
  const D3D12_DESCRIPTOR_RANGE range{D3D12_DESCRIPTOR_RANGE_TYPE_SRV,2,0,0,0};
  D3D12_ROOT_PARAMETER parameters[3]{};
  parameters[0].ParameterType=D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;parameters[0].DescriptorTable={1,&range};
  parameters[1].ParameterType=D3D12_ROOT_PARAMETER_TYPE_UAV;parameters[1].Descriptor={0,0};
  parameters[2].ParameterType=D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;parameters[2].Constants={0,0,12};
  const D3D12_ROOT_SIGNATURE_DESC rootDesc{3,parameters,0,nullptr,D3D12_ROOT_SIGNATURE_FLAG_NONE};
  ComPtr<ID3DBlob> blob,error;
  if (FAILED(D3D12SerializeRootSignature(&rootDesc,D3D_ROOT_SIGNATURE_VERSION_1,&blob,&error)) ||
      FAILED(c.device->CreateRootSignature(0,blob->GetBufferPointer(),blob->GetBufferSize(),IID_PPV_ARGS(&c.root)))) return false;
  D3D12_COMPUTE_PIPELINE_STATE_DESC pipeline{};pipeline.pRootSignature=c.root.Get();
  pipeline.CS={CVDCTransparentDepth,sizeof(CVDCTransparentDepth)};
  return SUCCEEDED(c.device->CreateComputePipelineState(&pipeline,IID_PPV_ARGS(&c.pso)));
}

D3D12_CPU_DESCRIPTOR_HANDLE cpu_srv(const Capture& c,uint32_t slot,uint32_t index) {
  auto handle=c.shaderViews->GetCPUDescriptorHandleForHeapStart();
  handle.ptr+=SIZE_T(slot*2+index)*c.shaderStride;return handle;
}

D3D12_CPU_DESCRIPTOR_HANDLE cpu_dsv(const Capture& c,uint32_t slot) {
  auto handle=c.depthViews->GetCPUDescriptorHandleForHeapStart();
  handle.ptr+=SIZE_T(slot)*c.depthStride;return handle;
}

void srv(ID3D12Device* device,ID3D12Resource* resource,DXGI_FORMAT format,D3D12_CPU_DESCRIPTOR_HANDLE handle) {
  D3D12_SHADER_RESOURCE_VIEW_DESC view{};
  view.Format=format;view.ViewDimension=D3D12_SRV_DIMENSION_TEXTURE2D;
  view.Shader4ComponentMapping=D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;view.Texture2D.MipLevels=1;
  device->CreateShaderResourceView(resource,&view,handle);
}

bool shader_load(ID3D12Device* device,DXGI_FORMAT format) {
  D3D12_FEATURE_DATA_FORMAT_SUPPORT support{format};
  return SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT,&support,sizeof(support))) &&
      (support.Support1&D3D12_FORMAT_SUPPORT1_SHADER_LOAD);
}

bool allocate(Capture& c) {
  const auto& l=c.layout;
  const auto depthDesc=depth_desc(l);
  const auto outputDesc=buffer_desc(l.depthBytes,D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
  const auto readbackDesc=buffer_desc(l.readbackBytes);
  const auto marksDesc=buffer_desc(MaxSlots*sizeof(Marker));
  // Charge committed resources with driver-reported alignment, plus one
  // placement alignment unit for each private descriptor heap.
  const std::array slotAllocations{allocation(c.device.Get(),depthDesc),allocation(c.device.Get(),outputDesc),
                                   allocation(c.device.Get(),readbackDesc)};
  uint64_t slotBytes=0;
  for (const auto bytes:slotAllocations) {
    if (!bytes || bytes>GpuBudget-slotBytes) return false;
    slotBytes+=bytes;
  }
  uint64_t overhead=allocation(c.device.Get(),marksDesc);
  // Two module heaps and two host frozen-OM heaps share this budget.
  constexpr auto heapReserve=4*D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;
  if (!overhead || overhead>GpuBudget-heapReserve) return false;
  overhead+=heapReserve;
  const uint32_t wanted=uint32_t((std::min)(uint64_t(MaxSlots),(GpuBudget-overhead)/slotBytes));
  if (!wanted || !shader_load(c.device.Get(),DXGI_FORMAT_R32_FLOAT) ||
      !shader_load(c.device.Get(),DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS)) return false;
  if (!create_pipeline(c)) return false;
  c.shaderStride=c.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
  c.depthStride=c.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_DSV);
  if (!c.shaderStride || !c.depthStride) return false;
  const D3D12_DESCRIPTOR_HEAP_DESC shaderDesc{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,2*wanted,D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE,0};
  const D3D12_DESCRIPTOR_HEAP_DESC dsvDesc{D3D12_DESCRIPTOR_HEAP_TYPE_DSV,wanted,D3D12_DESCRIPTOR_HEAP_FLAG_NONE,0};
  if (FAILED(c.device->CreateDescriptorHeap(&shaderDesc,IID_PPV_ARGS(&c.shaderViews))) ||
      FAILED(c.device->CreateDescriptorHeap(&dsvDesc,IID_PPV_ARGS(&c.depthViews))) ||
      !resource(c.device.Get(),marksDesc,D3D12_HEAP_TYPE_UPLOAD,D3D12_RESOURCE_STATE_GENERIC_READ,c.marks)) return false;

  D3D12_CLEAR_VALUE clear{};clear.Format=DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
  D3D12_DEPTH_STENCIL_VIEW_DESC dsv{};dsv.Format=clear.Format;dsv.ViewDimension=D3D12_DSV_DIMENSION_TEXTURE2D;
  for (uint32_t i=0;i<wanted;++i) {
    auto& slot=c.slots[i];
    if (!resource(c.device.Get(),depthDesc,D3D12_HEAP_TYPE_DEFAULT,D3D12_RESOURCE_STATE_DEPTH_WRITE,slot.privateDepth,&clear) ||
        !resource(c.device.Get(),outputDesc,D3D12_HEAP_TYPE_DEFAULT,D3D12_RESOURCE_STATE_COMMON,slot.output) ||
        !resource(c.device.Get(),readbackDesc,D3D12_HEAP_TYPE_READBACK,D3D12_RESOURCE_STATE_COPY_DEST,slot.readback)) {
      // Partial allocation is acceptable. No commands have used this slot.
      slot={};break;
    }
    c.device->CreateDepthStencilView(slot.privateDepth.Get(),&dsv,cpu_dsv(c,i));
    srv(c.device.Get(),slot.privateDepth.Get(),DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS,cpu_srv(c,i,0));
    ++c.summary.capacity;
  }
  if (!c.summary.capacity) return false;
  c.summary.bytes=overhead+c.summary.capacity*slotBytes;
  return true;
}

Marker marker(const SlotInfo& row,uint32_t phase) {
  return {row.frame,row.drawId,row.generation,phase,MarkerMagic,row.width,row.height,row.label,row.materialClass};
}

bool same_device(ID3D12DeviceChild* object,const Capture& c) {
  ComPtr<ID3D12Device> device;
  ComPtr<IUnknown> identity;
  return object && SUCCEEDED(object->GetDevice(IID_PPV_ARGS(&device))) && device &&
      SUCCEEDED(device.As(&identity)) && identity.Get()==c.deviceIdentity.Get();
}

bool texture(const D3D12_RESOURCE_DESC& desc,const Layout& l) {
  return desc.Dimension==D3D12_RESOURCE_DIMENSION_TEXTURE2D && desc.Width==l.width && desc.Height==l.height &&
      desc.MipLevels==1 && desc.DepthOrArraySize==1 && desc.SampleDesc.Count==1 && desc.SampleDesc.Quality==0;
}

bool resources_valid(const Capture& c,ID3D12GraphicsCommandList* list,ID3D12Resource* color,ID3D12Resource* depth) {
  if (!list || !color || !depth || color==depth || list->GetType()!=D3D12_COMMAND_LIST_TYPE_DIRECT ||
      !same_device(list,c) || !same_device(color,c) || !same_device(depth,c)) return false;
  const auto rgb=color->GetDesc(),d32=depth->GetDesc();
  return texture(rgb,c.layout) && (rgb.Format==DXGI_FORMAT_R16G16B16A16_FLOAT || rgb.Format==DXGI_FORMAT_R16G16B16A16_TYPELESS) &&
      (rgb.Flags&D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET) && texture(d32,c.layout) &&
      d32.Format==DXGI_FORMAT_R32_TYPELESS && (d32.Flags&D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL) &&
      !(d32.Flags&D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE);
}

void transition(ID3D12GraphicsCommandList* list,material_probe::BarrierFn barrier,ID3D12Resource* resource,
                D3D12_RESOURCE_STATES before,D3D12_RESOURCE_STATES after,UINT subresource=0) {
  D3D12_RESOURCE_BARRIER b{};b.Type=D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
  b.Transition={resource,subresource,before,after};barrier(list,1,&b);
}

void color_copy(const Capture& c,Slot& slot,ID3D12GraphicsCommandList* list,uint32_t phase,material_probe::BarrierFn barrier) {
  auto* color=slot.color.Get();const auto& l=c.layout;
  transition(list,barrier,color,D3D12_RESOURCE_STATE_RENDER_TARGET,D3D12_RESOURCE_STATE_COPY_SOURCE);
  D3D12_TEXTURE_COPY_LOCATION dst{slot.readback.Get(),D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT};
  dst.PlacedFootprint={phase*l.colorStride,{DXGI_FORMAT_R16G16B16A16_FLOAT,l.width,l.height,1,l.rowPitch}};
  D3D12_TEXTURE_COPY_LOCATION src{color,D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};src.SubresourceIndex=0;
  list->CopyTextureRegion(&dst,0,0,0,&src,nullptr);
  transition(list,barrier,color,D3D12_RESOURCE_STATE_COPY_SOURCE,D3D12_RESOURCE_STATE_RENDER_TARGET);
}

void depth_copy(const Capture& c,Slot& slot,uint32_t index,ID3D12GraphicsCommandList* list,
                const material_probe::DepthBindings& bindings,material_probe::BarrierFn barrier) {
  struct Restore {
    ID3D12GraphicsCommandList* list;
    const material_probe::DepthBindings& binding;
    ~Restore() { binding.restore(list,binding.context); }
  } restore{list,bindings};

  // Both planes started DEPTH_WRITE. Only the depth plane is sampled, and
  // the source D32 already includes NON_PIXEL_SHADER_RESOURCE at the draw.
  transition(list,barrier,slot.privateDepth.Get(),D3D12_RESOURCE_STATE_DEPTH_WRITE,D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
  ID3D12DescriptorHeap* heap=c.shaderViews.Get();
  bindings.compute_root(list,c.root.Get());bindings.heaps(list,1,&heap);
  auto table=heap->GetGPUDescriptorHandleForHeapStart();table.ptr+=uint64_t(index)*2*c.shaderStride;
  bindings.compute_table(list,0,table);bindings.pipeline(list,c.pso.Get());
  const auto m=marker(slot.info,1);
  list->SetComputeRootUnorderedAccessView(1,slot.output->GetGPUVirtualAddress());
  list->SetComputeRoot32BitConstants(2,12,&m,0);
  list->Dispatch((c.layout.width+7)/8,(c.layout.height+7)/8,1);
  transition(list,barrier,slot.output.Get(),D3D12_RESOURCE_STATE_UNORDERED_ACCESS,D3D12_RESOURCE_STATE_COPY_SOURCE);
  list->CopyBufferRegion(slot.readback.Get(),c.layout.depthOffset,slot.output.Get(),0,c.layout.depthBytes);
  transition(list,barrier,slot.privateDepth.Get(),D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,D3D12_RESOURCE_STATE_DEPTH_WRITE);
}

void copy_pixels(const Capture& c,const uint8_t* source,void* pixels) {
  const auto& l=c.layout;
  auto* destination=static_cast<uint8_t*>(pixels);
  for (uint32_t y=0;y<l.height;++y) {
    const auto* before=source+uint64_t(y)*l.rowPitch;
    const auto* after=before+l.colorStride;
    const auto* depth=source+l.depthOffset+sizeof(Marker)+uint64_t(y)*l.width*8;
    for (uint32_t x=0;x<l.width;++x) {
      Pixel pixel{};
      auto* packed=reinterpret_cast<uint8_t*>(&pixel);
      std::memcpy(packed,depth+x*8,8);
      std::memcpy(packed+offsetof(Pixel,beforeRg),before+x*8,8);
      std::memcpy(packed+offsetof(Pixel,afterRg),after+x*8,8);
      std::memcpy(destination,&pixel,sizeof(pixel));destination+=sizeof(pixel);
    }
  }
}

} // namespace

bool prepare(ID3D12Device* device,uint64_t frame,uint32_t width,uint32_t height) noexcept {
  std::lock_guard lock(g_mutex);
  if (!device || !frame || g_pendingRetire || g_capture.summary.capacity) return false;
  Capture c;c.summary.frame=frame;c.layout=layout(width,height);c.device=device;
  if (!c.layout.width || FAILED(c.device.As(&c.deviceIdentity)) || !allocate(c)) {
    // Nothing has been recorded, so local allocation rollback needs no fence.
    g_capture.summary={frame,0,0,0,1,0};return false;
  }
  g_capture=std::move(c);return true;
}

uint32_t before(ID3D12GraphicsCommandList* list,ID3D12Resource* color,ID3D12Resource* depth,
                uint64_t drawId,uint64_t generation,uint32_t label,uint32_t materialClass,
                material_probe::BarrierFn barrier) noexcept {
  std::lock_guard lock(g_mutex);
  auto& c=g_capture;
  if (!c.summary.frame || !c.summary.capacity || c.summary.slots>=c.summary.capacity) {
    ++c.summary.budget_rejections;return InvalidSlot;
  }
  if (!drawId || !generation || !label || !materialClass || !barrier || !resources_valid(c,list,color,depth)) {
    ++c.summary.invalid_rejections;return InvalidSlot;
  }
  for (uint32_t i=0;i<c.summary.slots;++i) if (c.slots[i].info.drawId==drawId) {
    ++c.summary.invalid_rejections;return InvalidSlot;
  }
  const auto index=c.summary.slots;
  auto& slot=c.slots[index];const auto& l=c.layout;
  const SlotInfo row{c.summary.frame,drawId,generation,l.width,l.height,label,materialClass,uint32_t(Status::BeforeRecorded)};
  const auto m=marker(row,0);
  void* data=nullptr;
  const size_t markerStart=size_t(index)*sizeof(Marker);
  const D3D12_RANGE noRead{0,0},written{markerStart,markerStart+sizeof(m)};
  if (FAILED(c.marks->Map(0,&noRead,&data)) || !data) {
    ++c.summary.invalid_rejections;return InvalidSlot;
  }
  std::memcpy(static_cast<uint8_t*>(data)+markerStart,&m,sizeof(m));c.marks->Unmap(0,&written);
  slot.info=row;slot.list=list;slot.color=color;slot.sceneDepth=depth;
  srv(c.device.Get(),depth,DXGI_FORMAT_R32_FLOAT,cpu_srv(c,index,1));
  ++c.summary.slots;
  color_copy(c,slot,list,0,barrier);
  list->CopyBufferRegion(slot.readback.Get(),l.markerOffset,c.marks.Get(),markerStart,sizeof(m));
  return index;
}

D3D12_CPU_DESCRIPTOR_HANDLE private_dsv(uint32_t index) noexcept {
  std::lock_guard lock(g_mutex);
  const auto& c=g_capture;
  if (index>=c.summary.slots || c.slots[index].info.status!=uint32_t(Status::BeforeRecorded)) return {};
  return cpu_dsv(c,index);
}

bool after(ID3D12GraphicsCommandList* list,uint32_t index,const material_probe::DepthBindings& bindings,
           material_probe::BarrierFn barrier) noexcept {
  std::lock_guard lock(g_mutex);
  auto& c=g_capture;
  if (index>=c.summary.slots) return false;
  auto& slot=c.slots[index];
  if (slot.info.status!=uint32_t(Status::BeforeRecorded)) return false;
  if (list!=slot.list.Get() || !barrier || !bindings.heaps || !bindings.compute_root || !bindings.compute_table ||
      !bindings.pipeline || !bindings.restore) {
    slot.info.status=uint32_t(Status::InvalidRequest);return false;
  }
  color_copy(c,slot,list,1,barrier);
  depth_copy(c,slot,index,list,bindings,barrier);
  slot.info.status=uint32_t(Status::BothRecorded);return true;
}

bool read(uint64_t frame,uint64_t completedFrame,uint32_t index,SlotInfo& info,void* pixels,uint64_t bytes) noexcept {
  std::lock_guard lock(g_mutex);
  const auto& c=g_capture;
  info={};
  if (!frame || frame!=c.summary.frame || index>=c.summary.slots) return false;
  const auto& slot=c.slots[index];info=slot.info;
  if (info.status!=uint32_t(Status::BothRecorded)) return !pixels;
  if (completedFrame<frame || completedFrame==UINT64_MAX) {
    info.status=uint32_t(Status::FencePending);return !pixels;
  }
  const auto& l=c.layout;
  const uint64_t wanted=uint64_t(l.width)*l.height*sizeof(Pixel);
  if (pixels && bytes<wanted) { info.status=uint32_t(Status::InvalidRequest);return false; }
  void* data=nullptr;const D3D12_RANGE range{pixels?0:SIZE_T(l.depthOffset),SIZE_T(l.readbackBytes)},noWrite{0,0};
  if (FAILED(slot.readback->Map(0,&range,&data)) || !data) {info.status=uint32_t(Status::ReadbackFailed);return !pixels;}
  const auto* source=static_cast<const uint8_t*>(data);
  const auto before=marker(info,0),after=marker(info,1);
  if (std::memcmp(source+l.markerOffset,&before,sizeof(before)) || std::memcmp(source+l.depthOffset,&after,sizeof(after)))
    info.status=uint32_t(Status::MarkerFailed);
  else {
    info.status=uint32_t(Status::Completed);
    if (pixels) copy_pixels(c,source,pixels);
  }
  slot.readback->Unmap(0,&noWrite);
  return !pixels || info.status==uint32_t(Status::Completed);
}

void cancel(material_probe::RetireFn retire) noexcept {
  std::lock_guard lock(g_mutex);
  if (!retire) return;
  bool pending=false;
  const auto release=[retire,&pending](auto& object) {
    if (object) {
      try { retire(object.Get());object.Detach(); }
      catch (...) { pending=true; }
    }
  };
  for (auto& slot:g_capture.slots) {
    release(slot.privateDepth);release(slot.output);release(slot.readback);
    release(slot.color);release(slot.sceneDepth);release(slot.list);
  }
  release(g_capture.root);release(g_capture.pso);release(g_capture.shaderViews);release(g_capture.depthViews);release(g_capture.marks);
  release(g_capture.deviceIdentity);release(g_capture.device);
  if (!pending) g_capture={};
  else g_capture.summary={};
  g_pendingRetire=pending;
}

Stats stats() noexcept {std::lock_guard lock(g_mutex);return g_capture.summary;}
uint32_t slot_count() noexcept {return stats().slots;}
uint32_t capacity() noexcept {return stats().capacity;}

} // namespace core::transparent_mask

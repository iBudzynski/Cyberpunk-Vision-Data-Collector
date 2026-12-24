// Full-frame transparent evidence from the production module, using a
// non-square extent with padded copy rows. Run on hardware or WARP.
#include <Windows.h>
#include <d3d12.h>
#include <d3d12sdklayers.h>
#include <dxgi1_4.h>
#include <wrl/client.h>
#include "core/transparent_mask.hpp"

#include <array>
#include <bit>
#include <cstdlib>
#include <iostream>
#include <string_view>
#include <vector>

using Microsoft::WRL::ComPtr;
namespace evidence=core::transparent_mask;
namespace {
constexpr uint32_t Width=67,Height=43;
constexpr uint64_t Frame=4109,Draw=509,Generation=73;
constexpr D3D12_RESOURCE_STATES DepthRead=D3D12_RESOURCE_STATE_DEPTH_READ|D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
const D3D12_RECT SourceBlock{13,6,40,32},Fragment1{8,5,50,37},Fragment2{23,15,32,28},ColorBlock{18,7,59,39};

void check(bool good,const char* msg) {
  if (!good) {std::cerr<<msg<<'\n';std::exit(1);}
}
void ok(HRESULT result,const char* msg) {
  if (FAILED(result)) {std::cerr<<"HRESULT 0x"<<std::hex<<uint32_t(result)<<std::dec<<' ';check(false,msg);}
}
void STDMETHODCALLTYPE barrier(ID3D12GraphicsCommandList* list,UINT count,const D3D12_RESOURCE_BARRIER* barriers) {list->ResourceBarrier(count,barriers);}
void STDMETHODCALLTYPE heaps(ID3D12GraphicsCommandList* list,UINT count,ID3D12DescriptorHeap* const* values) {list->SetDescriptorHeaps(count,values);}
void STDMETHODCALLTYPE root(ID3D12GraphicsCommandList* list,ID3D12RootSignature* value) {list->SetComputeRootSignature(value);}
void STDMETHODCALLTYPE table(ID3D12GraphicsCommandList* list,UINT index,D3D12_GPU_DESCRIPTOR_HANDLE value) {list->SetComputeRootDescriptorTable(index,value);}
void STDMETHODCALLTYPE pipeline(ID3D12GraphicsCommandList* list,ID3D12PipelineState* value) {list->SetPipelineState(value);}
void restore(ID3D12GraphicsCommandList* list,void* context) noexcept {
  ++*static_cast<uint32_t*>(context);list->SetComputeRootSignature(nullptr);
  ID3D12DescriptorHeap* empty=nullptr;list->SetDescriptorHeaps(0,&empty);
}
void retire(void* p) {static_cast<IUnknown*>(p)->Release();}

bool contains(const D3D12_RECT& r,uint32_t x,uint32_t y) {
  return x>=uint32_t(r.left) && y>=uint32_t(r.top) && x<uint32_t(r.right) && y<uint32_t(r.bottom);
}

struct Gpu {
  ComPtr<ID3D12Device> device;
  ComPtr<ID3D12CommandQueue> queue;
  ComPtr<ID3D12CommandAllocator> allocator;
  ComPtr<ID3D12GraphicsCommandList> list;
  ComPtr<ID3D12Fence> fence;
  bool debug=false;

  explicit Gpu(bool warp) {
    ComPtr<ID3D12Debug> layer;
    if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&layer)))) {layer->EnableDebugLayer();debug=true;}
    ComPtr<IDXGIFactory4> factory;ok(CreateDXGIFactory1(IID_PPV_ARGS(&factory)),"Factory");
    if (warp) {
      ComPtr<IDXGIAdapter> adapter;ok(factory->EnumWarpAdapter(IID_PPV_ARGS(&adapter)),"WARP adapter");
      ok(D3D12CreateDevice(adapter.Get(),D3D_FEATURE_LEVEL_11_0,IID_PPV_ARGS(&device)),"WARP device");
      std::cout<<"WARP\n";
    } else for (UINT i=0;;++i) {
      ComPtr<IDXGIAdapter1> adapter;if (factory->EnumAdapters1(i,&adapter)==DXGI_ERROR_NOT_FOUND) break;
      DXGI_ADAPTER_DESC1 desc{};
      if (FAILED(adapter->GetDesc1(&desc)) || (desc.Flags&DXGI_ADAPTER_FLAG_SOFTWARE) || desc.VendorId!=0x10de) continue;
      if (FAILED(D3D12CreateDevice(adapter.Get(),D3D_FEATURE_LEVEL_11_0,IID_PPV_ARGS(&device)))) continue;
      std::wcout<<desc.Description<<L'\n';break;
    }
    check(bool(device),"Hardware device missing");
    const D3D12_COMMAND_QUEUE_DESC q{};
    ok(device->CreateCommandQueue(&q,IID_PPV_ARGS(&queue)),"Queue");
    ok(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,IID_PPV_ARGS(&allocator)),"Allocator");
    ok(device->CreateCommandList(0,D3D12_COMMAND_LIST_TYPE_DIRECT,allocator.Get(),nullptr,IID_PPV_ARGS(&list)),"List");
    ok(device->CreateFence(0,D3D12_FENCE_FLAG_NONE,IID_PPV_ARGS(&fence)),"Fence");
  }

  ComPtr<ID3D12DescriptorHeap> heap(D3D12_DESCRIPTOR_HEAP_TYPE type) {
    ComPtr<ID3D12DescriptorHeap> result;const D3D12_DESCRIPTOR_HEAP_DESC desc{type,1,D3D12_DESCRIPTOR_HEAP_FLAG_NONE,0};
    ok(device->CreateDescriptorHeap(&desc,IID_PPV_ARGS(&result)),"Descriptor heap");return result;
  }

  ComPtr<ID3D12Resource> texture(DXGI_FORMAT format,D3D12_RESOURCE_FLAGS flags,D3D12_RESOURCE_STATES state) {
    const D3D12_HEAP_PROPERTIES heap{D3D12_HEAP_TYPE_DEFAULT,D3D12_CPU_PAGE_PROPERTY_UNKNOWN,D3D12_MEMORY_POOL_UNKNOWN,1,1};
    const D3D12_RESOURCE_DESC desc{D3D12_RESOURCE_DIMENSION_TEXTURE2D,0,Width,Height,1,1,format,{1,0},D3D12_TEXTURE_LAYOUT_UNKNOWN,flags};
    D3D12_CLEAR_VALUE clear{};clear.Format=flags==D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL?DXGI_FORMAT_D32_FLOAT:DXGI_FORMAT_R16G16B16A16_FLOAT;
    ComPtr<ID3D12Resource> image;
    ok(device->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_NONE,&desc,state,&clear,IID_PPV_ARGS(&image)),"Texture");return image;
  }

  void transition(ID3D12Resource* resource,D3D12_RESOURCE_STATES before,D3D12_RESOURCE_STATES after) {
    D3D12_RESOURCE_BARRIER b{};b.Type=D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition={resource,0,before,after};list->ResourceBarrier(1,&b);
  }

  void submit(ID3D12GraphicsCommandList* prefix) {
    ok(prefix->Close(),"Close prefix");ok(list->Close(),"Close body");
    ID3D12CommandList* commands[]={prefix,list.Get()};queue->ExecuteCommandLists(2,commands);
    ok(queue->Signal(fence.Get(),1),"Signal");HANDLE event=CreateEventW(nullptr,FALSE,FALSE,nullptr);
    check(event!=nullptr,"Event");ok(fence->SetEventOnCompletion(1,event),"Completion");
    check(WaitForSingleObject(event,15000)==WAIT_OBJECT_0 && fence->GetCompletedValue()==1,"Fence wait");
    CloseHandle(event);ok(device->GetDeviceRemovedReason(),"Device removal");
  }

  void check_debug() {
    if (!debug) {std::cout<<"Debug layer unavailable\n";return;}
    ComPtr<ID3D12InfoQueue> info;ok(device.As(&info),"Info queue");
    for (UINT64 i=0;i<info->GetNumStoredMessages();++i) {
      SIZE_T size=0;ok(info->GetMessage(i,nullptr,&size),"Message size");std::vector<uint8_t> data(size);
      auto* message=reinterpret_cast<D3D12_MESSAGE*>(data.data());ok(info->GetMessage(i,message,&size),"Message");
      // The fixture uses partial clears with intentionally distinct values
      // to encode a synthetic draw and exercise both occlusion branches.
      if (message->ID==D3D12_MESSAGE_ID_CLEARRENDERTARGETVIEW_MISMATCHINGCLEARVALUE ||
          message->ID==D3D12_MESSAGE_ID_CLEARDEPTHSTENCILVIEW_MISMATCHINGCLEARVALUE) continue;
      if (message->Severity<=D3D12_MESSAGE_SEVERITY_WARNING) {
        std::cerr<<message->ID<<' '<<message->pDescription<<'\n';check(false,"D3D12 debug warning/error");
      }
    }
    std::cout<<"D3D12 debug clean\n";
  }
};

} // namespace

int main(int argc,char** argv) {
  Gpu g(argc>1 && std::string_view(argv[1])=="warp");
  auto color=g.texture(DXGI_FORMAT_R16G16B16A16_TYPELESS,D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,D3D12_RESOURCE_STATE_COMMON);
  auto depth=g.texture(DXGI_FORMAT_R32_TYPELESS,D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL,D3D12_RESOURCE_STATE_DEPTH_WRITE);
  auto rtvHeap=g.heap(D3D12_DESCRIPTOR_HEAP_TYPE_RTV),dsvHeap=g.heap(D3D12_DESCRIPTOR_HEAP_TYPE_DSV);
  const auto rtv=rtvHeap->GetCPUDescriptorHandleForHeapStart(),dsv=dsvHeap->GetCPUDescriptorHandleForHeapStart();
  D3D12_RENDER_TARGET_VIEW_DESC colorView{};colorView.Format=DXGI_FORMAT_R16G16B16A16_FLOAT;colorView.ViewDimension=D3D12_RTV_DIMENSION_TEXTURE2D;
  g.device->CreateRenderTargetView(color.Get(),&colorView,rtv);
  D3D12_DEPTH_STENCIL_VIEW_DESC depthView{};depthView.Format=DXGI_FORMAT_D32_FLOAT;depthView.ViewDimension=D3D12_DSV_DIMENSION_TEXTURE2D;
  g.device->CreateDepthStencilView(depth.Get(),&depthView,dsv);
  const float first[]={0.25f,0.5f,0.125f,0.5f},second[]={0.75f,0.125f,0.0f,1.0f},late[]={0,0,0,0};
  // The actual state-establishing barriers are in a distinct submitted
  // prefix. The draw recording has no local original-resource barrier.
  ComPtr<ID3D12CommandAllocator> prefixAllocator;ComPtr<ID3D12GraphicsCommandList> prefix;
  ok(g.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,IID_PPV_ARGS(&prefixAllocator)),"Prefix allocator");
  ok(g.device->CreateCommandList(0,D3D12_COMMAND_LIST_TYPE_DIRECT,prefixAllocator.Get(),nullptr,IID_PPV_ARGS(&prefix)),"Prefix list");
  D3D12_RESOURCE_BARRIER transitions[2]{};
  transitions[0].Type=transitions[1].Type=D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
  transitions[0].Transition={color.Get(),0,D3D12_RESOURCE_STATE_COMMON,D3D12_RESOURCE_STATE_RENDER_TARGET};
  transitions[1].Transition={depth.Get(),0,D3D12_RESOURCE_STATE_DEPTH_WRITE,DepthRead};
  prefix->ResourceBarrier(1,&transitions[0]);
  prefix->ClearRenderTargetView(rtv,first,0,nullptr);
  prefix->ClearDepthStencilView(dsv,D3D12_CLEAR_FLAG_DEPTH,0.125f,0,0,nullptr);
  prefix->ClearDepthStencilView(dsv,D3D12_CLEAR_FLAG_DEPTH,0.75f,0,1,&SourceBlock);
  prefix->ResourceBarrier(1,&transitions[1]);
  rg_depth_state_proof colorClaim{},depthClaim{};
  colorClaim.proof_id=11;colorClaim.recording_generation=Generation;colorClaim.status=1;colorClaim.state_source=2;
  colorClaim.local_state=colorClaim.first_state=D3D12_RESOURCE_STATE_RENDER_TARGET;
  depthClaim=colorClaim;depthClaim.proof_id=12;depthClaim.local_state=depthClaim.first_state=DepthRead;
  check(!evidence::state_proof_verified(colorClaim,colorClaim,Generation,true) &&
        !evidence::state_proof_verified(depthClaim,depthClaim,Generation,false),"Pending prefix proof cannot authorize payload");

  check(evidence::prepare(g.device.Get(),Frame,Width,Height),"Prepare");
  const auto budget=evidence::stats();
  check(budget.capacity==RG_TRANSPARENT_MASK_CAPACITY && budget.bytes>0 && budget.bytes<=RG_TRANSPARENT_MASK_BUDGET_BYTES,"Committed budget");
  check(evidence::before(g.list.Get(),color.Get(),color.Get(),Draw,Generation,7,6,barrier)==UINT32_MAX,"Reject aliased resources");
  const auto slot=evidence::before(g.list.Get(),color.Get(),depth.Get(),Draw,Generation,7,6,barrier);
  check(slot==0,"Record before");
  check(evidence::before(g.list.Get(),color.Get(),depth.Get(),Draw,Generation,7,6,barrier)==UINT32_MAX,"Reject duplicate draw");
  evidence::SlotInfo meta;
  check(evidence::read(Frame,Frame-1,slot,meta,nullptr,0) && meta.status==uint32_t(evidence::Status::BeforeRecorded),"Before-only status");

  // Simulate color changes made by the original draw, and the private depth
  // geometry pass. Deliberately use regions that cross padded color rows.
  g.list->ClearRenderTargetView(rtv,second,1,&ColorBlock);
  const auto privateDsv=evidence::private_dsv(slot);check(privateDsv.ptr!=0,"Private DSV");
  g.list->ClearDepthStencilView(privateDsv,D3D12_CLEAR_FLAG_DEPTH,0,0,0,nullptr);
  g.list->ClearDepthStencilView(privateDsv,D3D12_CLEAR_FLAG_DEPTH,0.5f,0,1,&Fragment1);
  g.list->ClearDepthStencilView(privateDsv,D3D12_CLEAR_FLAG_DEPTH,0.875f,0,1,&Fragment2);
  uint32_t restores=0;const core::material_probe::DepthBindings bindings{heaps,root,table,pipeline,restore,&restores};
  check(evidence::after(g.list.Get(),slot,bindings,barrier) && restores==1,"Record after and restore");
  check(!evidence::after(g.list.Get(),slot,bindings,barrier),"Reject duplicate completion");
  std::vector<evidence::Pixel> pixels(Width*Height);
  const auto bytes=pixels.size()*sizeof(evidence::Pixel);
  check(evidence::read(Frame,Frame-1,slot,meta,nullptr,0) && meta.status==uint32_t(evidence::Status::FencePending),"Fence pending");
  check(!evidence::read(Frame,Frame-1,slot,meta,pixels.data(),bytes),"No payload before fence");
  for (uint32_t i=1;i<budget.capacity;++i) {
    check(evidence::before(g.list.Get(),color.Get(),depth.Get(),Draw+i,Generation,7,6,barrier)==i,"Reserve slot");
  }
  check(evidence::before(g.list.Get(),color.Get(),depth.Get(),Draw+budget.capacity,Generation,7,6,barrier)==UINT32_MAX &&
      evidence::stats().budget_rejections==1,"Explicit slot budget refusal");

  // Later commands deliberately further alter the sources. The completed
  // evidence must contain the immediate original draw snapshots and leave
  // the source color/depth and private depth in the expected original states.
  g.list->ClearRenderTargetView(rtv,late,0,nullptr);
  g.transition(depth.Get(),DepthRead,D3D12_RESOURCE_STATE_DEPTH_WRITE);
  g.list->ClearDepthStencilView(dsv,D3D12_CLEAR_FLAG_DEPTH,0,0,0,nullptr);
  g.list->ClearDepthStencilView(privateDsv,D3D12_CLEAR_FLAG_DEPTH,0,0,0,nullptr);
  g.submit(prefix.Get());
  auto verifiedColor=colorClaim,verifiedDepth=depthClaim;
  verifiedColor.status=verifiedDepth.status=2;verifiedColor.submission_verified=verifiedDepth.submission_verified=1;
  check(evidence::state_proof_verified(colorClaim,verifiedColor,Generation,true) &&
        evidence::state_proof_verified(depthClaim,verifiedDepth,Generation,false),"Submitted exact prefix states");
  auto wrong=verifiedDepth;wrong.submission_verified=0;
  check(!evidence::state_proof_verified(depthClaim,wrong,Generation,false),"Missing submission is not verified");
  wrong=verifiedDepth;wrong.proof_id++;
  check(!evidence::state_proof_verified(depthClaim,wrong,Generation,false),"Different claim is not verified");
  wrong=verifiedDepth;wrong.recording_generation++;
  check(!evidence::state_proof_verified(depthClaim,wrong,Generation,false),"Different generation is not verified");
  wrong=verifiedDepth;wrong.local_state=D3D12_RESOURCE_STATE_DEPTH_WRITE;
  check(!evidence::state_proof_verified(depthClaim,wrong,Generation,false),"Conflicting depth state is not verified");
  wrong=verifiedDepth;wrong.first_state=D3D12_RESOURCE_STATE_COMMON;
  check(!evidence::state_proof_verified(depthClaim,wrong,Generation,false),"Different first state is not verified");
  check(!evidence::state_proof_verified(colorClaim,verifiedColor,Generation,false),"RTV state cannot prove D32");
  check(!evidence::state_proof_verified(depthClaim,verifiedDepth,Generation,true),"D32 state cannot prove RTV");
  auto direct=verifiedColor;direct.proof_id=0;direct.state_source=1;direct.submission_verified=0;
  check(evidence::state_proof_verified(direct,direct,Generation,true),"Direct exact local RTV observation");
  std::cout<<"Deferred prefix state certificates: 10 checks passed (submission flags exercised independently of game hooks).\n";
  check(evidence::read(Frame,Frame,slot,meta,nullptr,0) && meta.status==uint32_t(evidence::Status::Completed),"Verified markers");
  check(meta.frame==Frame && meta.drawId==Draw && meta.generation==Generation && meta.label==7 && meta.materialClass==6 &&
      meta.width==Width && meta.height==Height,"Metadata");
  check(!evidence::read(Frame,Frame,slot,meta,pixels.data(),bytes-1),"Reject short buffer");
  check(!evidence::read(Frame+1,Frame+1,slot,meta,pixels.data(),bytes),"Reject wrong frame");
  check(evidence::read(Frame,Frame,slot,meta,pixels.data(),bytes),"Read full payload");
  check(!evidence::read(Frame,Frame,1,meta,pixels.data(),bytes) && meta.status==uint32_t(evidence::Status::BeforeRecorded),"Unfinished slot has no payload");
  unsigned occluded=0,visible=0,changed=0;
  for (uint32_t y=0;y<Height;++y) for (uint32_t x=0;x<Width;++x) {
    const auto& p=pixels[size_t(y)*Width+x];
    const float scene=contains(SourceBlock,x,y)?0.75f:0.125f;
    const float fragment=contains(Fragment2,x,y)?0.875f:contains(Fragment1,x,y)?0.5f:0.0f;
    const bool delta=contains(ColorBlock,x,y);
    check(p.sceneDepthBits==std::bit_cast<uint32_t>(scene) && p.fragmentDepthBits==std::bit_cast<uint32_t>(fragment),"Depth bits");
    check(p.beforeRg==0x38003400u && p.beforeBa==0x38003000u,"Original before FP16 words");
    check(p.afterRg==(delta?0x30003a00u:0x38003400u) && p.afterBa==(delta?0x3c000000u:0x38003000u),"Original after FP16 words");
    occluded+=fragment>0 && fragment<scene;visible+=fragment>0 && fragment>=scene;changed+=delta;
  }
  check(occluded && visible && changed,"Nonvacuous geometry/delta");
  g.check_debug();
  std::cout<<"Full-frame transparent evidence: "<<Width*Height<<" pixels, "<<visible<<" visible, "<<occluded
           <<" occluded, "<<changed<<" RGB deltas, all FP16 and depth bits exact.\n";
  evidence::cancel(retire);check(!evidence::slot_count(),"Cancellation clears slots");

  check(evidence::prepare(g.device.Get(),Frame+1,Width,Height),"Rearm");
  ComPtr<ID3D12CommandAllocator> discardAllocator;ComPtr<ID3D12GraphicsCommandList> discardList;
  ok(g.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,IID_PPV_ARGS(&discardAllocator)),"Discard allocator");
  ok(g.device->CreateCommandList(0,D3D12_COMMAND_LIST_TYPE_DIRECT,discardAllocator.Get(),nullptr,IID_PPV_ARGS(&discardList)),"Discard list");
  D3D12_RESOURCE_BARRIER readDepth{};readDepth.Type=D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
  readDepth.Transition={depth.Get(),0,D3D12_RESOURCE_STATE_DEPTH_WRITE,DepthRead};discardList->ResourceBarrier(1,&readDepth);
  const auto discard=evidence::before(discardList.Get(),color.Get(),depth.Get(),Draw,Generation+1,7,6,barrier);
  check(discard==0,"Record discarded before");
  discardList->ClearDepthStencilView(evidence::private_dsv(discard),D3D12_CLEAR_FLAG_DEPTH,0,0,0,nullptr);
  check(evidence::after(discardList.Get(),discard,bindings,barrier),"Record discarded after");
  ok(discardList->Close(),"Close discarded list");
  // Deliberately omit the submission but present a completed-frame value.
  // Both independent marker checks must prevent advertising a valid payload.
  check(!evidence::read(Frame+1,Frame+1,discard,meta,pixels.data(),bytes) && meta.status==uint32_t(evidence::Status::MarkerFailed),"Unexecuted marker rejection");
  evidence::cancel(retire);
  check(evidence::prepare(g.device.Get(),Frame+2,1485,835),"Production-sized preparation");
  const auto native=evidence::stats();
  check(native.capacity>0 && native.capacity<=RG_TRANSPARENT_MASK_CAPACITY && native.bytes<=RG_TRANSPARENT_MASK_BUDGET_BYTES,"Production-sized budget");
  std::cout<<"1485x835 capacity="<<native.capacity<<" committed bytes="<<native.bytes<<'\n';
  evidence::cancel(retire);
  check(!evidence::prepare(g.device.Get(),Frame+3,16384,16384) && evidence::stats().budget_rejections,"Oversized capture refusal");
  evidence::cancel(retire);g.check_debug();
  return 0;
}

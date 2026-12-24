// Standalone VRS Tier 2 test of the production resource copy. No game code
// or assets are used. Compare actual raster output with and without the copy.
#include <Windows.h>
#include <d3d12.h>
#include <d3d12sdklayers.h>
#include <d3dcompiler.h>
#include <dxgi1_4.h>
#include <wrl/client.h>
#include <array>
#include <cstdlib>
#include <iostream>
#include <vector>
#include "core/vrs_map.hpp"

using Microsoft::WRL::ComPtr;
namespace probe=core::vrs_map;
void check(bool condition,const char* message) {
  if (!condition) {std::cerr<<message<<'\n';std::exit(1);}
}
void ok(HRESULT result,const char* message) {
  if (FAILED(result)) {std::cerr<<std::hex<<uint32_t(result)<<std::dec<<' ';check(false,message);}
}

ComPtr<ID3D12Resource> resource(ID3D12Device* device,const D3D12_RESOURCE_DESC& desc,
                              D3D12_HEAP_TYPE type,D3D12_RESOURCE_STATES state) {
  D3D12_HEAP_PROPERTIES heap{};heap.Type=type;
  ComPtr<ID3D12Resource> out;
  ok(device->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_NONE,&desc,state,nullptr,IID_PPV_ARGS(&out)),"CreateCommittedResource");
  return out;
}
D3D12_RESOURCE_DESC buffer(uint64_t bytes) {
  D3D12_RESOURCE_DESC desc{};desc.Dimension=D3D12_RESOURCE_DIMENSION_BUFFER;desc.Width=bytes;
  desc.Height=1;desc.DepthOrArraySize=1;desc.MipLevels=1;desc.SampleDesc.Count=1;
  desc.Layout=D3D12_TEXTURE_LAYOUT_ROW_MAJOR;return desc;
}
D3D12_RESOURCE_DESC texture(UINT width,UINT height,DXGI_FORMAT format,D3D12_RESOURCE_FLAGS flags) {
  auto desc=buffer(width);desc.Dimension=D3D12_RESOURCE_DIMENSION_TEXTURE2D;desc.Height=height;
  desc.Format=format;desc.Layout=D3D12_TEXTURE_LAYOUT_UNKNOWN;desc.Flags=flags;return desc;
}
void transition(ID3D12GraphicsCommandList* list,ID3D12Resource* resource,
                D3D12_RESOURCE_STATES before,D3D12_RESOURCE_STATES after) {
  D3D12_RESOURCE_BARRIER barrier{};
  barrier.Type=D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;barrier.Transition={resource,0,before,after};
  list->ResourceBarrier(1,&barrier);
}
ComPtr<ID3DBlob> compile(const char* code,const char* target) {
  ComPtr<ID3DBlob> blob,error;
  auto hr=D3DCompile(code,std::strlen(code),nullptr,nullptr,nullptr,"main",target,0,0,&blob,&error);
  if (FAILED(hr) && error) std::cerr<<static_cast<const char*>(error->GetBufferPointer())<<'\n';
  ok(hr,"Compile fixture shader");return blob;
}
void write(ID3D12Resource* resource,uint64_t offset,const void* source,size_t size) {
  D3D12_RANGE noRead{0,0},written{SIZE_T(offset),SIZE_T(offset+size)};
  void* data=nullptr;ok(resource->Map(0,&noRead,&data),"Map upload");
  std::memcpy(static_cast<uint8_t*>(data)+offset,source,size);resource->Unmap(0,&written);
}
probe::EnhancedBarrierFn originalEnhanced=nullptr;
ID3D12GraphicsCommandList7* observedList=nullptr;
const D3D12_BARRIER_GROUP* observedGroups=nullptr;
UINT observedCount=0,calls=0;
void STDMETHODCALLTYPE observedBarrier(ID3D12GraphicsCommandList7* list,UINT count,const D3D12_BARRIER_GROUP* groups) {
  observedList=list;observedCount=count;observedGroups=groups;++calls;
  originalEnhanced(list,count,groups);
}
int main(int argc,char**) {
  const bool warp=argc>1;
  ComPtr<ID3D12Debug> debug;
  if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)))) debug->EnableDebugLayer();
  ComPtr<IDXGIFactory4> factory;ok(CreateDXGIFactory1(IID_PPV_ARGS(&factory)),"Factory");
  ComPtr<ID3D12Device> device;
  D3D12_FEATURE_DATA_D3D12_OPTIONS6 options{};
  const auto supported=[&] {
    return device && SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS6,&options,sizeof(options))) &&
        options.VariableShadingRateTier==D3D12_VARIABLE_SHADING_RATE_TIER_2;
  };
  if (warp) {
    ComPtr<IDXGIAdapter> adapter;ok(factory->EnumWarpAdapter(IID_PPV_ARGS(&adapter)),"WARP");
    ok(D3D12CreateDevice(adapter.Get(),D3D_FEATURE_LEVEL_11_0,IID_PPV_ARGS(&device)),"WARP device");
    if (!supported()) {std::cout<<"WARP lacks Tier 2; skipped\n";return 77;}
  } else {
    for (UINT index=0;;++index) {
      ComPtr<IDXGIAdapter1> adapter;
      if (factory->EnumAdapters1(index,&adapter)==DXGI_ERROR_NOT_FOUND) break;
      DXGI_ADAPTER_DESC1 desc{};ok(adapter->GetDesc1(&desc),"Adapter description");
      if (desc.Flags&DXGI_ADAPTER_FLAG_SOFTWARE) continue;
      if (SUCCEEDED(D3D12CreateDevice(adapter.Get(),D3D_FEATURE_LEVEL_11_0,IID_PPV_ARGS(&device))) && supported()) {
        std::wcout<<desc.Description<<L"\n";break;
      }
      device.Reset();
    }
    check(bool(device),"No hardware D3D12 VRS Tier 2 device");
  }
  const UINT tile=options.ShadingRateImageTileSize,width=3*tile+1,height=2*tile+1;
  std::cout<<"Tier 2 tile "<<tile<<"x"<<tile<<"\n";
  ComPtr<ID3D12CommandQueue> queue;const D3D12_COMMAND_QUEUE_DESC queueDesc{};
  ok(device->CreateCommandQueue(&queueDesc,IID_PPV_ARGS(&queue)),"Queue");
  D3D12_FEATURE_DATA_D3D12_OPTIONS12 advanced{};
  ComPtr<ID3D12CommandAllocator> hookAllocator;
  ComPtr<ID3D12GraphicsCommandList7> hookList;
  if (SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS12,&advanced,sizeof(advanced))) &&
      advanced.EnhancedBarriersSupported) {
    ok(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,IID_PPV_ARGS(&hookAllocator)),"Hook allocator");
    ok(device->CreateCommandList(0,D3D12_COMMAND_LIST_TYPE_DIRECT,hookAllocator.Get(),nullptr,IID_PPV_ARGS(&hookList)),"List7");
    auto** hookVt=*reinterpret_cast<void***>(hookList.Get());
    void* original=hookVt[80];
    DWORD protection=0,ignored=0;
    check(VirtualProtect(hookVt+80,sizeof(void*),PAGE_EXECUTE_READWRITE,&protection)!=FALSE,"Expose actual List7 hook slot");
    probe::installEnhancedBarrier(hookVt,&observedBarrier,originalEnhanced);
    check(VirtualProtect(hookVt+80,sizeof(void*),protection,&ignored)!=FALSE,"Protect hooked vtable");
    D3D12_GLOBAL_BARRIER global{D3D12_BARRIER_SYNC_ALL,D3D12_BARRIER_SYNC_ALL,D3D12_BARRIER_ACCESS_COMMON,D3D12_BARRIER_ACCESS_COMMON};
    D3D12_BARRIER_GROUP group{};group.Type=D3D12_BARRIER_TYPE_GLOBAL;group.NumBarriers=1;group.pGlobalBarriers=&global;
    hookList->Barrier(1,&group);
    check(calls==1 && observedList==hookList.Get() && observedCount==1 && observedGroups==&group &&
          reinterpret_cast<void*>(originalEnhanced)==original,"Enhanced Barrier not hooked/forwarded");
    check(VirtualProtect(hookVt+80,sizeof(void*),PAGE_EXECUTE_READWRITE,&protection)!=FALSE,"Expose List7 detach");
    probe::uninstallEnhancedBarrier(hookVt,&observedBarrier,originalEnhanced);
    check(VirtualProtect(hookVt+80,sizeof(void*),protection,&ignored)!=FALSE,"Protect detached vtable");
    hookList->Barrier(1,&group);
    check(calls==1 && hookVt[80]==original,"Enhanced Barrier not detached");
    ok(hookList->Close(),"Close hook list");
    ID3D12CommandList* hooked[]{hookList.Get()};queue->ExecuteCommandLists(1,hooked);
    std::cout<<"Enhanced Barrier slot 80 install/forward/detach PASS\n";
  } else std::cout<<"Enhanced barriers not supported; hook test skipped\n";
  ComPtr<ID3D12CommandAllocator> allocator;
  ok(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,IID_PPV_ARGS(&allocator)),"Allocator");
  ComPtr<ID3D12GraphicsCommandList5> list;
  ok(device->CreateCommandList(0,D3D12_COMMAND_LIST_TYPE_DIRECT,allocator.Get(),nullptr,IID_PPV_ARGS(&list)),"List5");
  auto** vtable=*reinterpret_cast<void***>(list.Get());
  const auto barrier=reinterpret_cast<probe::BarrierFn>(vtable[26]);
  const auto copyTexture=reinterpret_cast<probe::CopyFn>(vtable[16]);
  const auto imageDesc=texture(4,3,DXGI_FORMAT_R8_UINT,D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
  const auto image=resource(device.Get(),imageDesc,D3D12_HEAP_TYPE_DEFAULT,D3D12_RESOURCE_STATE_COPY_DEST);
  const auto wrongImage=resource(device.Get(),texture(4,3,DXGI_FORMAT_R8_UNORM,D3D12_RESOURCE_FLAG_NONE),
                                 D3D12_HEAP_TYPE_DEFAULT,D3D12_RESOURCE_STATE_COPY_DEST);
  const auto readback=resource(device.Get(),buffer(probe::ReadbackBytes),D3D12_HEAP_TYPE_READBACK,D3D12_RESOURCE_STATE_COPY_DEST);
  const auto markerUpload=resource(device.Get(),buffer(probe::UploadBytes),D3D12_HEAP_TYPE_UPLOAD,D3D12_RESOURCE_STATE_GENERIC_READ);
  const auto imageUpload=resource(device.Get(),buffer(3*1024),D3D12_HEAP_TYPE_UPLOAD,D3D12_RESOURCE_STATE_GENERIC_READ);
  const std::array<std::array<uint8_t,12>,3> patterns{{
    {{0,5,1,4,0,5,1,4,0,5,1,4}},
    {{5,0,4,1,5,0,4,1,5,0,4,1}},
    {{0,5,1,4,0,255,1,4,0,5,1,4}}
  }};
  probe::Footprint invalid{};
  check(!probe::describe(device.Get(),wrongImage.Get(),0,width,height,invalid),"Incorrect image format accepted");
  check(!probe::describe(device.Get(),image.Get(),0,5*tile,height,invalid),"Incomplete viewport extent accepted");
  check(!probe::describe(device.Get(),image.Get(),RG_COVERAGE_VRS_MAP_CAPACITY,width,height,invalid),"Out of budget slot accepted");

  const auto vs=compile("float4 main(uint v:SV_VertexID):SV_Position { return float4(v==2?3:-1,v==1?-3:1,0,1); }","vs_5_0");
  const auto ps=compile("uint main(float4 p:SV_Position):SV_Target {return uint(p.x)+1024*uint(p.y)+1;}","ps_5_0");
  D3D12_ROOT_SIGNATURE_DESC rootDesc{};rootDesc.Flags=D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
  ComPtr<ID3DBlob> signature;ok(D3D12SerializeRootSignature(&rootDesc,D3D_ROOT_SIGNATURE_VERSION_1,&signature,nullptr),"Signature");
  ComPtr<ID3D12RootSignature> root;
  ok(device->CreateRootSignature(0,signature->GetBufferPointer(),signature->GetBufferSize(),IID_PPV_ARGS(&root)),"Root");
  D3D12_GRAPHICS_PIPELINE_STATE_DESC psoDesc{};
  psoDesc.pRootSignature=root.Get();psoDesc.VS={vs->GetBufferPointer(),vs->GetBufferSize()};
  psoDesc.PS={ps->GetBufferPointer(),ps->GetBufferSize()};
  auto& blend=psoDesc.BlendState.RenderTarget[0];blend.SrcBlend=blend.SrcBlendAlpha=D3D12_BLEND_ONE;
  blend.DestBlend=blend.DestBlendAlpha=D3D12_BLEND_ZERO;
  blend.BlendOp=blend.BlendOpAlpha=D3D12_BLEND_OP_ADD;blend.LogicOp=D3D12_LOGIC_OP_NOOP;blend.RenderTargetWriteMask=D3D12_COLOR_WRITE_ENABLE_ALL;
  psoDesc.SampleMask=UINT_MAX;psoDesc.RasterizerState.FillMode=D3D12_FILL_MODE_SOLID;
  psoDesc.RasterizerState.CullMode=D3D12_CULL_MODE_NONE;psoDesc.RasterizerState.DepthClipEnable=TRUE;
  psoDesc.DepthStencilState.DepthFunc=D3D12_COMPARISON_FUNC_ALWAYS;
  psoDesc.PrimitiveTopologyType=D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
  psoDesc.NumRenderTargets=1;psoDesc.RTVFormats[0]=DXGI_FORMAT_R32_UINT;psoDesc.SampleDesc.Count=1;
  ComPtr<ID3D12PipelineState> pso;
  ok(device->CreateGraphicsPipelineState(&psoDesc,IID_PPV_ARGS(&pso)),"Pipeline");
  const auto colorDesc=texture(width,height,DXGI_FORMAT_R32_UINT,D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET);
  D3D12_PLACED_SUBRESOURCE_FOOTPRINT colorFp{};UINT64 colorBytes=0;
  device->GetCopyableFootprints(&colorDesc,0,1,0,&colorFp,nullptr,nullptr,&colorBytes);
  const D3D12_DESCRIPTOR_HEAP_DESC heapDesc{D3D12_DESCRIPTOR_HEAP_TYPE_RTV,4,D3D12_DESCRIPTOR_HEAP_FLAG_NONE,0};
  ComPtr<ID3D12DescriptorHeap> heap;ok(device->CreateDescriptorHeap(&heapDesc,IID_PPV_ARGS(&heap)),"RTV heap");
  std::array<ComPtr<ID3D12Resource>,4> targets,targetReadback;
  std::array<D3D12_CPU_DESCRIPTOR_HANDLE,4> rtvs{};
  for (uint32_t i=0;i<targets.size();++i) {
    targets[i]=resource(device.Get(),colorDesc,D3D12_HEAP_TYPE_DEFAULT,D3D12_RESOURCE_STATE_RENDER_TARGET);
    targetReadback[i]=resource(device.Get(),buffer(colorBytes),D3D12_HEAP_TYPE_READBACK,D3D12_RESOURCE_STATE_COPY_DEST);
    rtvs[i]=heap->GetCPUDescriptorHandleForHeapStart();
    rtvs[i].ptr+=SIZE_T(i)*device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    device->CreateRenderTargetView(targets[i].Get(),nullptr,rtvs[i]);
  }
  list->SetPipelineState(pso.Get());list->SetGraphicsRootSignature(root.Get());
  list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  D3D12_VIEWPORT viewport{0,0,float(width),float(height),0,1};
  D3D12_RECT scissor{0,0,LONG(width),LONG(height)};
  list->RSSetViewports(1,&viewport);list->RSSetScissorRects(1,&scissor);
  const D3D12_SHADING_RATE_COMBINER combiners[]{D3D12_SHADING_RATE_COMBINER_PASSTHROUGH,D3D12_SHADING_RATE_COMBINER_OVERRIDE};
  list->RSSetShadingRate(D3D12_SHADING_RATE_1X1,combiners);
  list->RSSetShadingRateImage(image.Get());
  const auto draw=[&](uint32_t i) {
    list->OMSetRenderTargets(1,&rtvs[i],FALSE,nullptr);
    list->DrawInstanced(3,1,0,0);
    transition(list.Get(),targets[i].Get(),D3D12_RESOURCE_STATE_RENDER_TARGET,D3D12_RESOURCE_STATE_COPY_SOURCE);
    D3D12_TEXTURE_COPY_LOCATION s{},d{};s.pResource=targets[i].Get();s.Type=D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    d.pResource=targetReadback[i].Get();d.Type=D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;d.PlacedFootprint=colorFp;
    list->CopyTextureRegion(&d,0,0,0,&s,nullptr);
  };
  std::array<probe::Footprint,3> footprints{};
  std::array<probe::Marker,3> markers{};
  for (uint32_t i=0;i<patterns.size();++i) {
    if (i) transition(list.Get(),image.Get(),D3D12_RESOURCE_STATE_SHADING_RATE_SOURCE,D3D12_RESOURCE_STATE_COPY_DEST);
    for (uint32_t y=0;y<3;++y) write(imageUpload.Get(),1024ull*i+256ull*y,patterns[i].data()+4*y,4);
    D3D12_TEXTURE_COPY_LOCATION s{},d{};s.pResource=imageUpload.Get();s.Type=D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    s.PlacedFootprint={1024ull*i,{DXGI_FORMAT_R8_UINT,4,3,1,256}};
    d.pResource=image.Get();d.Type=D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    list->CopyTextureRegion(&d,0,0,0,&s,nullptr);
    transition(list.Get(),image.Get(),D3D12_RESOURCE_STATE_COPY_DEST,D3D12_RESOURCE_STATE_SHADING_RATE_SOURCE);
    check(probe::describe(device.Get(),image.Get(),i,width,height,footprints[i]),"Invalid footprint");
    if (i<2) draw(i*2);
    check(!probe::copy(list.Get(),image.Get(),readback.Get(),footprints[i],D3D12_RESOURCE_STATE_COPY_DEST,barrier,copyTexture),
          "Mismatched state permitted copy");
    check(probe::copy(list.Get(),image.Get(),readback.Get(),footprints[i],D3D12_RESOURCE_STATE_SHADING_RATE_SOURCE,barrier,copyTexture),
          "Observed shading-rate state rejected");
    if (i<2) draw(i*2+1);
    markers[i]={7,uint64_t(i)+1,13,9};
    write(markerUpload.Get(),i*probe::MarkerBytes,&markers[i],sizeof(markers[i]));
    list->CopyBufferRegion(readback.Get(),footprints[i].markerOffset,markerUpload.Get(),i*probe::MarkerBytes,probe::MarkerBytes);
  }
  ok(list->Close(),"Close");ID3D12CommandList* commands[]{list.Get()};queue->ExecuteCommandLists(1,commands);
  ComPtr<ID3D12Fence> fence;ok(device->CreateFence(0,D3D12_FENCE_FLAG_NONE,IID_PPV_ARGS(&fence)),"Fence");
  ok(queue->Signal(fence.Get(),1),"Signal");
  const auto event=CreateEventW(nullptr,FALSE,FALSE,nullptr);check(event!=nullptr,"Event");
  ok(fence->SetEventOnCompletion(1,event),"Completion");check(WaitForSingleObject(event,30000)==WAIT_OBJECT_0,"GPU timeout");
  CloseHandle(event);ok(device->GetDeviceRemovedReason(),"GPU execution");
  std::array<uint8_t,RG_COVERAGE_VRS_MAP_BYTES> rates{};uint32_t bytes=0;
  for (uint32_t i=0;i<2;++i) {
    check(probe::read(readback.Get(),footprints[i],markers[i],rates.data(),bytes)==RG_VRS_MAP_COMPLETED &&
          bytes==patterns[i].size() && std::memcmp(rates.data(),patterns[i].data(),bytes)==0,"Map bytes differ");
  }
  auto wrongMarker=markers[0];++wrongMarker.generation;
  check(probe::read(readback.Get(),footprints[0],wrongMarker,rates.data(),bytes)==RG_VRS_MAP_MARKER_FAILED && !bytes,"Wrong marker accepted");
  check(probe::read(readback.Get(),footprints[2],markers[2],rates.data(),bytes)==RG_VRS_MAP_INVALID_RATE && !bytes,"Invalid rate accepted");
  std::array<std::vector<uint32_t>,4> pixels;
  for (uint32_t i=0;i<4;++i) {
    D3D12_RANGE range{0,SIZE_T(colorBytes)},noWrite{0,0};void* data=nullptr;
    ok(targetReadback[i]->Map(0,&range,&data),"Map raster output");
    pixels[i].resize(width*height);
    for (UINT y=0;y<height;++y)
      std::memcpy(pixels[i].data()+y*width,static_cast<uint8_t*>(data)+uint64_t(y)*colorFp.Footprint.RowPitch,width*4);
    targetReadback[i]->Unmap(0,&noWrite);
  }
  check(pixels[0]==pixels[1] && pixels[2]==pixels[3],"Raster result changed after VRS copy");
  check(pixels[0]!=pixels[2],"Raster output ignored distinct VRS image contents");
  check(pixels[0][0]!=pixels[0][1] && pixels[0][tile]==pixels[0][tile+1],"Actual fine/coarse VRS pattern absent");
  if (debug) {
    ComPtr<ID3D12InfoQueue> info;
    if (SUCCEEDED(device.As(&info))) {
      for (UINT64 i=0;i<info->GetNumStoredMessages();++i) {
        SIZE_T size=0;ok(info->GetMessage(i,nullptr,&size),"Debug message");
        std::vector<uint8_t> storage(size);
        auto* message=reinterpret_cast<D3D12_MESSAGE*>(storage.data());ok(info->GetMessage(i,message,&size),"Debug message");
        if (message->Severity==D3D12_MESSAGE_SEVERITY_ERROR || message->Severity==D3D12_MESSAGE_SEVERITY_CORRUPTION) {
          std::cerr<<message->pDescription<<'\n';check(false,"D3D12 validation error");
        }
      }
    }
  }
  std::cout<<"PASS: two distinct full maps from one bound resource, exact byte copies, identical raster output after state restoration, "
              "format/extent/budget/state/marker/rate negatives.\n";
}

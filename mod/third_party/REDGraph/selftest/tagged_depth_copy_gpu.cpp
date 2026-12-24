#include <Windows.h>
#include <d3d12.h>
#include <d3d12sdklayers.h>
#include <dxgi1_4.h>
#include <wrl/client.h>

#include "core/instance_mask.hpp"
#include "core/tagged_depth_copy.hpp"

#include <array>
#include <bit>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

using Microsoft::WRL::ComPtr;
namespace tag=core::tagged_depth_copy;
using core::instance_mask::DepthTraceGraphNode;
using core::instance_mask::assign_transparent_scopes;
namespace {
void check(bool good,const char* msg) {if(!good){std::cerr<<"FAIL: "<<msg<<'\n';std::exit(1);}}
void ok(HRESULT result,const char* msg) {if(FAILED(result)){std::cerr<<"HRESULT 0x"<<std::hex<<uint32_t(result)<<std::dec<<' ';check(false,msg);}}
constexpr std::string_view Setter="CRenderNode_SetRenderTargetsMain",Draw="CRenderNode_RenderElements",End="CRenderNode_EndRenderTargetsMain";

DepthTraceGraphNode node(uint32_t member,std::string_view name,bool unique=true) {
  DepthTraceGraphNode n{};n.object=reinterpret_cast<const void*>(uintptr_t(member)+1);
  n.data.graph_node=56;n.data.submission_rank=56;n.data.member_order=member;n.data.unique=unique;
  std::memcpy(n.data.name,name.data(),name.size());n.uniqueObject=n.leaf=unique;
  if(name==Draw && unique)n.transparentPass=RG_ID_GLASS_TRANSPARENT;
  return n;
}
void scopeChecks(const char* fixture) {
  // The actual 0.36.36 graph has two scopes, one with multiple draw nodes.
  auto graph=std::array{node(4,"CRenderNode_RenderVolumetricClouds"),node(5,Setter),node(6,Draw),node(7,End),
                        node(8,Setter),node(9,Draw),node(10,Draw),node(11,End)};
  assign_transparent_scopes(graph);
  check(graph[2].transparentSetter==graph[1].object && graph[5].transparentSetter==graph[4].object &&
        graph[6].transparentSetter==graph[4].object && !graph[1].transparentSetter && !graph[3].transparentSetter,
        "pair both distinct setters with their draws, keep setters outside draw coverage");
  auto rejected=graph;rejected[3].data.unique=false;assign_transparent_scopes(rejected);
  check(!rejected[2].transparentSetter && rejected[5].transparentSetter==rejected[4].object,"ambiguous End invalidates only its scope");
  rejected=graph;rejected[4].data.unique=false;assign_transparent_scopes(rejected);
  check(!rejected[5].transparentSetter && !rejected[6].transparentSetter,"ambiguous setter cannot authorize draw");
  rejected=graph;rejected[6].data.graph_node++;assign_transparent_scopes(rejected);
  check(!rejected[5].transparentSetter && !rejected[6].transparentSetter,"cross-group scope invalid");
  rejected=graph;rejected[5].data.submission_rank++;assign_transparent_scopes(rejected);
  check(!rejected[5].transparentSetter,"cross-submission scope invalid");
  rejected=graph;rejected[6].data.member_order++;assign_transparent_scopes(rejected);
  check(!rejected[5].transparentSetter,"gap or reordering invalid");
  rejected=graph;rejected[5]=node(9,"CRenderNode_Unknown");assign_transparent_scopes(rejected);
  check(!rejected[6].transparentSetter,"unknown intervening node invalid");
  rejected=graph;assign_transparent_scopes(std::span(rejected).first(7));
  check(!rejected[5].transparentSetter && !rejected[6].transparentSetter,"unclosed binding invalid");
  check(!tag::readable(D3D12_RESOURCE_STATE_COMMON) && !tag::readable(D3D12_RESOURCE_STATE_DEPTH_WRITE) &&
        !tag::readable(D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE) && !tag::readable(D3D12_RESOURCE_STATE_COPY_DEST) &&
        tag::readable(D3D12_RESOURCE_STATE_COPY_SOURCE),"only an observed COPY_SOURCE read combination is eligible");
  std::cout<<"PASS transparent graph scope and copy-state negative controls\n";
  if(!fixture)return;
  std::ifstream in(fixture);check(bool(in),"recorded graph fixture");uint32_t groups=0,draws=0;
  size_t count=0;
  while(in>>count) {
    std::vector<DepthTraceGraphNode> group;std::vector<uint32_t> expected;
    for(size_t i=0;i<count;++i) {
      uint32_t member,unique,setter;std::string name;
      check(bool(in>>member>>unique>>name>>setter),"recorded graph row");
      group.push_back(node(member,name,unique!=0));expected.push_back(setter);
    }
    assign_transparent_scopes(group);
    for(size_t i=0;i<count;++i) {
      const auto* expectedNode=expected[i]==UINT32_MAX?nullptr:reinterpret_cast<const void*>(uintptr_t(expected[i])+1);
      check(group[i].transparentSetter==expectedNode,"recorded graph scope mismatch");draws+=expectedNode!=nullptr;
    }
    ++groups;
  }
  check(groups && draws,"recorded graph fixture nonempty");
  std::cout<<"PASS recorded transparent groups="<<groups<<" scoped draw nodes="<<draws<<'\n';
}
void STDMETHODCALLTYPE copyTexture(ID3D12GraphicsCommandList* list,const D3D12_TEXTURE_COPY_LOCATION* d,UINT x,UINT y,UINT z,
                                   const D3D12_TEXTURE_COPY_LOCATION* s,const D3D12_BOX* box) {
  list->CopyTextureRegion(d,x,y,z,s,box);
}
struct Gpu {
  ComPtr<ID3D12Device> device;ComPtr<ID3D12CommandQueue> queue;ComPtr<ID3D12CommandAllocator> allocator;
  ComPtr<ID3D12GraphicsCommandList> list;ComPtr<ID3D12Fence> fence;
  bool debug=false;
  explicit Gpu(bool warp) {
    ComPtr<ID3D12Debug> layer;if(SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&layer)))){layer->EnableDebugLayer();debug=true;}
    ComPtr<IDXGIFactory4> factory;ok(CreateDXGIFactory1(IID_PPV_ARGS(&factory)),"Factory");
    if(warp){ComPtr<IDXGIAdapter> adapter;ok(factory->EnumWarpAdapter(IID_PPV_ARGS(&adapter)),"WARP adapter");
      ok(D3D12CreateDevice(adapter.Get(),D3D_FEATURE_LEVEL_11_0,IID_PPV_ARGS(&device)),"WARP device");std::cout<<"WARP\n";}
    else for(UINT i=0;;++i){ComPtr<IDXGIAdapter1> adapter;if(factory->EnumAdapters1(i,&adapter)==DXGI_ERROR_NOT_FOUND)break;
      DXGI_ADAPTER_DESC1 desc{};if(FAILED(adapter->GetDesc1(&desc)) || (desc.Flags&DXGI_ADAPTER_FLAG_SOFTWARE) || desc.VendorId!=0x10de)continue;
      if(SUCCEEDED(D3D12CreateDevice(adapter.Get(),D3D_FEATURE_LEVEL_11_0,IID_PPV_ARGS(&device)))){std::wcout<<desc.Description<<L'\n';break;}}
    check(bool(device),"GPU device");D3D12_COMMAND_QUEUE_DESC q{};
    ok(device->CreateCommandQueue(&q,IID_PPV_ARGS(&queue)),"Queue");
    ok(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,IID_PPV_ARGS(&allocator)),"Allocator");
    ok(device->CreateCommandList(0,D3D12_COMMAND_LIST_TYPE_DIRECT,allocator.Get(),nullptr,IID_PPV_ARGS(&list)),"List");
    ok(device->CreateFence(0,D3D12_FENCE_FLAG_NONE,IID_PPV_ARGS(&fence)),"Fence");
  }
  ComPtr<ID3D12Resource> resource(D3D12_RESOURCE_DESC desc,D3D12_HEAP_TYPE kind,D3D12_RESOURCE_STATES state,const D3D12_CLEAR_VALUE* clear=nullptr) {
    ComPtr<ID3D12Resource> res;D3D12_HEAP_PROPERTIES heap{};heap.Type=kind;
    ok(device->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_NONE,&desc,state,clear,IID_PPV_ARGS(&res)),"Resource");return res;
  }
  ComPtr<ID3D12Resource> buffer(uint64_t bytes,D3D12_HEAP_TYPE kind) {
    D3D12_RESOURCE_DESC desc{D3D12_RESOURCE_DIMENSION_BUFFER,0,bytes,1,1,1,DXGI_FORMAT_UNKNOWN,{1,0},D3D12_TEXTURE_LAYOUT_ROW_MAJOR,D3D12_RESOURCE_FLAG_NONE};
    return resource(desc,kind,kind==D3D12_HEAP_TYPE_UPLOAD?D3D12_RESOURCE_STATE_GENERIC_READ:D3D12_RESOURCE_STATE_COPY_DEST);
  }
  void transition(ID3D12Resource* resource,D3D12_RESOURCE_STATES before,D3D12_RESOURCE_STATES after) {
    D3D12_RESOURCE_BARRIER b{};b.Type=D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition={resource,D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,before,after};list->ResourceBarrier(1,&b);
  }
  void submit(uint64_t value) {
    ok(list->Close(),"Close");ID3D12CommandList* lists[]={list.Get()};queue->ExecuteCommandLists(1,lists);
    ok(queue->Signal(fence.Get(),value),"Signal");HANDLE event=CreateEventW(nullptr,FALSE,FALSE,nullptr);check(event!=nullptr,"Event");
    ok(fence->SetEventOnCompletion(value,event),"Completion");check(WaitForSingleObject(event,15000)==WAIT_OBJECT_0,"Fence wait");
    CloseHandle(event);ok(device->GetDeviceRemovedReason(),"Device removal");
  }
  void checkDebug() {
    check(debug,"D3D12 debug layer available");ComPtr<ID3D12InfoQueue> info;ok(device.As(&info),"Info queue");
    for(UINT64 i=0;i<info->GetNumStoredMessages();++i){SIZE_T size=0;ok(info->GetMessage(i,nullptr,&size),"Message size");
      std::vector<uint8_t> bytes(size);auto* m=reinterpret_cast<D3D12_MESSAGE*>(bytes.data());ok(info->GetMessage(i,m,&size),"Message");
      if(m->ID==D3D12_MESSAGE_ID_CLEARDEPTHSTENCILVIEW_MISMATCHINGCLEARVALUE)continue;
      if(m->Severity<=D3D12_MESSAGE_SEVERITY_WARNING){std::cerr<<m->ID<<' '<<m->pDescription<<'\n';check(false,"D3D12 debug warning/error");}}
    std::cout<<"D3D12 debug clean\n";
  }
};

void compare(Gpu& g,uint32_t width,uint32_t height,uint64_t frame) {
  D3D12_RESOURCE_DESC desc{D3D12_RESOURCE_DIMENSION_TEXTURE2D,0,width,height,1,1,DXGI_FORMAT_R32_TYPELESS,{1,0},
                         D3D12_TEXTURE_LAYOUT_UNKNOWN,D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL};
  check(tag::texture(desc,width,height) && !tag::texture(desc,width+1,height),"tag texture shape check");
  auto bad=desc;bad.MipLevels=2;check(!tag::texture(bad,width,height),"mips unsupported");
  bad=desc;bad.Format=DXGI_FORMAT_R32G8X24_TYPELESS;check(!tag::texture(bad,width,height),"multiple planes unsupported");
  D3D12_CLEAR_VALUE clear{};clear.Format=DXGI_FORMAT_D32_FLOAT;
  auto src=g.resource(desc,D3D12_HEAP_TYPE_DEFAULT,D3D12_RESOURCE_STATE_DEPTH_WRITE,&clear);
  // Streamline's copy uses the same full resource, with a separate clone.
  auto clone=g.resource(desc,D3D12_HEAP_TYPE_DEFAULT,D3D12_RESOURCE_STATE_COPY_DEST,&clear);
  ComPtr<ID3D12DescriptorHeap> ds;D3D12_DESCRIPTOR_HEAP_DESC hd{D3D12_DESCRIPTOR_HEAP_TYPE_DSV,1,D3D12_DESCRIPTOR_HEAP_FLAG_NONE,0};
  ok(g.device->CreateDescriptorHeap(&hd,IID_PPV_ARGS(&ds)),"DSV heap");auto dsv=ds->GetCPUDescriptorHandleForHeapStart();
  D3D12_DEPTH_STENCIL_VIEW_DESC view{DXGI_FORMAT_D32_FLOAT,D3D12_DSV_DIMENSION_TEXTURE2D};g.device->CreateDepthStencilView(src.Get(),&view,dsv);
  const D3D12_RECT region{LONG(width/4),LONG(height/4),LONG(width*3/4),LONG(height*3/4)};
  g.list->ClearDepthStencilView(dsv,D3D12_CLEAR_FLAG_DEPTH,0.125f,0,0,nullptr);
  g.list->ClearDepthStencilView(dsv,D3D12_CLEAR_FLAG_DEPTH,0.75f,0,1,&region);
  constexpr auto read=D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE|D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
  g.transition(src.Get(),D3D12_RESOURCE_STATE_DEPTH_WRITE,read);
  // This is the barrier observed inside the original SDK tag. The injected
  // readback leaves the actual source state and original copy untouched.
  g.transition(src.Get(),read,D3D12_RESOURCE_STATE_COPY_SOURCE);
  D3D12_PLACED_SUBRESOURCE_FOOTPRINT placed{};UINT rows=0;uint64_t rowBytes=0,bytes=0;
  g.device->GetCopyableFootprints(&desc,0,1,0,&placed,&rows,&rowBytes,&bytes);
  check(rows==height && rowBytes==uint64_t(width)*4 && tag::footprint(placed,width,height),"actual D32 copy footprint");
  const uint64_t markerOffset=(bytes+7)&~uint64_t(7);auto a=g.buffer(markerOffset+tag::MarkerBytes,D3D12_HEAP_TYPE_READBACK);
  auto b=g.buffer(markerOffset+tag::MarkerBytes,D3D12_HEAP_TYPE_READBACK);auto marker=g.buffer(tag::MarkerBytes,D3D12_HEAP_TYPE_UPLOAD);
  void* data=nullptr;D3D12_RANGE none{0,0};ok(marker->Map(0,&none,&data),"Map marker");
  const uint64_t words[]={frame,tag::Marker,1234,tag::CloneMarker};std::memcpy(data,words,sizeof(words));D3D12_RANGE written{0,tag::MarkerBytes};marker->Unmap(0,&written);
  tag::record(g.list.Get(),src.Get(),a.Get(),placed,marker.Get(),markerOffset,copyTexture);
  g.list->CopyResource(clone.Get(),src.Get());
  g.transition(src.Get(),D3D12_RESOURCE_STATE_COPY_SOURCE,read);
  // A later game operation can change the input texture. The SDK clone and
  // the collector must both retain the exact earlier version.
  g.transition(src.Get(),read,D3D12_RESOURCE_STATE_DEPTH_WRITE);
  g.list->ClearDepthStencilView(dsv,D3D12_CLEAR_FLAG_DEPTH,1.0f,0,0,nullptr);
  g.transition(clone.Get(),D3D12_RESOURCE_STATE_COPY_DEST,D3D12_RESOURCE_STATE_COPY_SOURCE);
  tag::record(g.list.Get(),clone.Get(),b.Get(),placed,marker.Get(),markerOffset,copyTexture);
  g.submit(frame);
  void* pa=nullptr;void* pb=nullptr;D3D12_RANGE all{0,SIZE_T(markerOffset+tag::MarkerBytes)};
  ok(a->Map(0,&all,&pa),"Map adjacent copy");ok(b->Map(0,&all,&pb),"Map SDK clone");
  check(!std::memcmp(static_cast<uint8_t*>(pa)+markerOffset,words,sizeof(words)) &&
        !std::memcmp(static_cast<uint8_t*>(pb)+markerOffset,words,sizeof(words)),"GPU frame markers");
  for(uint32_t y=0;y<height;++y)for(uint32_t x=0;x<width;++x){uint32_t p=0,q=0;
    const uint64_t offset=uint64_t(y)*placed.Footprint.RowPitch+uint64_t(x)*4;
    std::memcpy(&p,static_cast<uint8_t*>(pa)+offset,4);std::memcpy(&q,static_cast<uint8_t*>(pb)+offset,4);
    const float expected=x>=uint32_t(region.left)&&x<uint32_t(region.right)&&y>=uint32_t(region.top)&&y<uint32_t(region.bottom)?0.75f:0.125f;
    check(p==q && p==std::bit_cast<uint32_t>(expected),"source/clone/expected depth bit mismatch");}
  a->Unmap(0,&none);b->Unmap(0,&none);
  std::cout<<"PASS adjacent readback vs SDK clone "<<width<<'x'<<height<<" words="<<uint64_t(width)*height
           <<" differences=0 format="<<placed.Footprint.Format<<" row_pitch="<<placed.Footprint.RowPitch<<'\n';
  ok(g.allocator->Reset(),"Reset allocator");ok(g.list->Reset(g.allocator.Get(),nullptr),"Reset list");
}
}
int main(int argc,char** argv) {
  scopeChecks(argc>2?argv[2]:nullptr);
  Gpu g(argc>1 && std::string_view(argv[1])=="warp");
  compare(g,67,43,1);compare(g,1485,835,2);g.checkDebug();
  return 0;
}

// Runs with local, user-provided original DXIL containers. No game shader bytecode is embedded.
#include <Windows.h>
#include "core/native_id_shader.hpp"
#include <algorithm>
#include <array>
#include <cstring>
#include <filesystem>
#include <span>
#include <vector>
#include <bit>
#include <fstream>
#include <iostream>
#include <string_view>
#include <dxgi1_4.h>

using namespace core::native_id_shader;
using Microsoft::WRL::ComPtr;
using Bytes=std::vector<uint8_t>;
using Float4=std::array<float,4>;
constexpr UINT W=192,H=144;
constexpr UINT CbCount=16,BaseSrv=CbCount,Space1=BaseSrv+128;
constexpr DXGI_FORMAT formats[]{DXGI_FORMAT_R10G10B10A2_UNORM,DXGI_FORMAT_R10G10B10A2_UNORM,
  DXGI_FORMAT_R8G8B8A8_UNORM,DXGI_FORMAT_R16G16B16A16_FLOAT};
void check(bool good,const char* msg) { if (!good) { std::cerr << msg << '\n'; std::exit(1); } }
void ok(HRESULT hr,const char* msg) {
  if (FAILED(hr)) { std::cerr << "HRESULT=0x" << std::hex << uint32_t(hr) << std::dec << ' '; check(false,msg); }
}
Bytes load(const std::filesystem::path& path) {
  std::ifstream in(path,std::ios::binary);
  Bytes b{std::istreambuf_iterator<char>(in), {}};
  check(!b.empty(),path.string().c_str());
  return b;
}

struct Gpu {
  ComPtr<ID3D12Device> device;
  ComPtr<ID3D12CommandQueue> queue;
  ComPtr<ID3D12CommandAllocator> allocator;
  ComPtr<ID3D12GraphicsCommandList> list;
  ComPtr<ID3D12Fence> fence;
  ComPtr<ID3D12RootSignature> root;
  ComPtr<ID3D12DescriptorHeap> shader,samplers,rtvs,dsvs;
  UINT64 serial=0;
  bool debugEnabled=false;

  Gpu() {
    ComPtr<ID3D12Debug> debug;
    if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)))) {
      debug->EnableDebugLayer();
      debugEnabled=true;
    }
    ComPtr<IDXGIFactory4> factory;
    ok(CreateDXGIFactory1(IID_PPV_ARGS(&factory)),"CreateDXGIFactory1");
    ComPtr<IDXGIAdapter> adapter;
    ok(factory->EnumWarpAdapter(IID_PPV_ARGS(&adapter)),"WARP adapter");
    ok(D3D12CreateDevice(adapter.Get(),D3D_FEATURE_LEVEL_11_0,IID_PPV_ARGS(&device)),"WARP device");
    const D3D12_COMMAND_QUEUE_DESC q{};
    ok(device->CreateCommandQueue(&q,IID_PPV_ARGS(&queue)),"Queue");
    ok(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,IID_PPV_ARGS(&allocator)),"Allocator");
    ok(device->CreateCommandList(0,D3D12_COMMAND_LIST_TYPE_DIRECT,allocator.Get(),nullptr,IID_PPV_ARGS(&list)),"List");
    ok(device->CreateFence(0,D3D12_FENCE_FLAG_NONE,IID_PPV_ARGS(&fence)),"Fence");
    shader=heap(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,Space1+32768,D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE);
    samplers=heap(D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER,16,D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE);
    rtvs=heap(D3D12_DESCRIPTOR_HEAP_TYPE_RTV,5);
    dsvs=heap(D3D12_DESCRIPTOR_HEAP_TYPE_DSV,1);
    const D3D12_DESCRIPTOR_RANGE ranges[]{
      {D3D12_DESCRIPTOR_RANGE_TYPE_CBV, CbCount, 0, 0, 0},
      {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 128, 0, 0, BaseSrv},
      {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 32768, 0, 1, Space1},
    };
    const D3D12_DESCRIPTOR_RANGE sampler{D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER,16,0,0,0};
    D3D12_ROOT_PARAMETER tables[2]{};
    tables[0].ParameterType=tables[1].ParameterType=D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    tables[0].DescriptorTable={3,ranges};
    tables[1].DescriptorTable={1,&sampler};
    const D3D12_ROOT_SIGNATURE_DESC rd{2,tables,0,nullptr,D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT};
    ComPtr<ID3DBlob> blob;
    ok(D3D12SerializeRootSignature(&rd,D3D_ROOT_SIGNATURE_VERSION_1,&blob,nullptr),"Serialize root");
    ok(device->CreateRootSignature(0,blob->GetBufferPointer(),blob->GetBufferSize(),IID_PPV_ARGS(&root)),"Create root");
  }
  ComPtr<ID3D12DescriptorHeap> heap(D3D12_DESCRIPTOR_HEAP_TYPE kind,UINT count,
      D3D12_DESCRIPTOR_HEAP_FLAGS flags=D3D12_DESCRIPTOR_HEAP_FLAG_NONE) {
    ComPtr<ID3D12DescriptorHeap> result;
    D3D12_DESCRIPTOR_HEAP_DESC desc{kind,count,flags};
    ok(device->CreateDescriptorHeap(&desc,IID_PPV_ARGS(&result)),"Create heap");
    return result;
  }
  D3D12_CPU_DESCRIPTOR_HANDLE cpu(ID3D12DescriptorHeap* h,UINT i) {
    return {h->GetCPUDescriptorHandleForHeapStart().ptr+SIZE_T(i)*device->GetDescriptorHandleIncrementSize(h->GetDesc().Type)};
  }
  ComPtr<ID3D12Resource> resource(D3D12_RESOURCE_DESC desc,D3D12_HEAP_TYPE kind,D3D12_RESOURCE_STATES state,const D3D12_CLEAR_VALUE* clear=nullptr) {
    ComPtr<ID3D12Resource> res;
    const D3D12_HEAP_PROPERTIES heap{kind,D3D12_CPU_PAGE_PROPERTY_UNKNOWN,D3D12_MEMORY_POOL_UNKNOWN,1,1};
    ok(device->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_NONE,&desc,state,clear,IID_PPV_ARGS(&res)),"Create resource");
    return res;
  }
  ComPtr<ID3D12Resource> buffer(UINT64 size,D3D12_HEAP_TYPE kind) {
    return resource({D3D12_RESOURCE_DIMENSION_BUFFER,0,size,1,1,1,DXGI_FORMAT_UNKNOWN,{1,0},
      D3D12_TEXTURE_LAYOUT_ROW_MAJOR,D3D12_RESOURCE_FLAG_NONE},kind,
      kind==D3D12_HEAP_TYPE_UPLOAD?D3D12_RESOURCE_STATE_GENERIC_READ:D3D12_RESOURCE_STATE_COPY_DEST);
  }
  ComPtr<ID3D12Resource> upload(std::span<const uint8_t> data) {
    auto u=buffer(data.size(),D3D12_HEAP_TYPE_UPLOAD);
    void* ptr=nullptr;
    const D3D12_RANGE noRead{0,0};
    ok(u->Map(0,&noRead,&ptr),"Map upload");
    std::memcpy(ptr,data.data(),data.size());
    u->Unmap(0,nullptr);
    return u;
  }
  void barrier(ID3D12Resource* resource,D3D12_RESOURCE_STATES before,D3D12_RESOURCE_STATES after) {
    D3D12_RESOURCE_BARRIER b{};
    b.Type=D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition={resource,D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,before,after};
    list->ResourceBarrier(1,&b);
  }
  void submit() {
    ok(list->Close(),"Close");
    ID3D12CommandList* pp=list.Get();
    queue->ExecuteCommandLists(1,&pp);
    ok(queue->Signal(fence.Get(),++serial),"Signal");
    HANDLE event=CreateEventW(nullptr,FALSE,FALSE,nullptr);
    check(event!=nullptr,"Create event");
    ok(fence->SetEventOnCompletion(serial,event),"Fence event");
    check(WaitForSingleObject(event,15000)==WAIT_OBJECT_0 && fence->GetCompletedValue()==serial,"Fence wait or removal");
    CloseHandle(event);
    ok(device->GetDeviceRemovedReason(),"GetDeviceRemovedReason");
    ok(allocator->Reset(),"Reset allocator");
    ok(list->Reset(allocator.Get(),nullptr),"Reset list");
  }
  void checkDebug() {
    if (!debugEnabled) return;
    ComPtr<ID3D12InfoQueue> info;
    ok(device.As(&info),"Debug info queue");
    for (UINT64 i=0;i<info->GetNumStoredMessages();++i) {
      SIZE_T size=0;
      info->GetMessage(i,nullptr,&size);
      Bytes message(size);
      auto* m=reinterpret_cast<D3D12_MESSAGE*>(message.data());
      ok(info->GetMessage(i,m,&size),"Get debug message");
      if (m->Severity<=D3D12_MESSAGE_SEVERITY_WARNING &&
          m->ID!=D3D12_MESSAGE_ID_CLEARDEPTHSTENCILVIEW_MISMATCHINGCLEARVALUE) {
        std::cerr << m->pDescription << '\n';
        check(false,"D3D12 debug warning or error");
      }
    }
  }
};
template<class T> std::span<const uint8_t> bytes(const T& value) {
  return {reinterpret_cast<const uint8_t*>(&value),sizeof(value)};
}
template<class T> void put(Bytes& b,size_t at,T data) {
  check(at+sizeof(data)<=b.size(),"Fixture write outside buffer");
  std::memcpy(b.data()+at,&data,sizeof(data));
}
D3D12_RESOURCE_DESC texture(DXGI_FORMAT format,UINT w,UINT h,D3D12_RESOURCE_FLAGS flags={},
                            D3D12_RESOURCE_DIMENSION dimension=D3D12_RESOURCE_DIMENSION_TEXTURE2D) {
  return {dimension,0,w,h,1,1,format,{1,0},D3D12_TEXTURE_LAYOUT_UNKNOWN,flags};
}


struct Inputs {
  Gpu& g;
  ComPtr<ID3D12Resource> cb,skin,indices,material,dither;
  std::vector<ComPtr<ID3D12Resource>> staging;
  static constexpr UINT constantSize=3072;

  Inputs(Gpu& gpu,bool clip=false,bool discard=false,std::string_view ps={}) : g(gpu) {
    Bytes c(CbCount*constantSize);
    auto row=[&](UINT idx,UINT r,Float4 data){put(c,idx*constantSize+r*16,data);};
    for (UINT offset : {16,28}) for (UINT i=0;i<4;++i) {
      Float4 line{};
      line[i]=1;
      row(1,offset+i,line);
    }
    row(1,26,{0,0,0,1}); row(1,50,clip?Float4{1,0,0,0}:Float4{0,0,0,1});
    row(5,4,{1,1,1,0});
    row(7,0,{0,0,0,discard?-1.0f:1.0f});
    row(0,0,{1,1,1,1});
    row(4,1,{1,1,1,1}); row(4,3,{1,1,1,1}); row(4,4,{1,1,1,1});
    row(4,6,{1,1,1,1}); row(4,7,{1,1,1,1}); row(4,9,{1,1,1,1});
    row(4,11,{1,1,1,1}); row(4,12,{1,1,1,1}); row(4,13,{1,1,1,1});
    row(4,14,{1,1,1,1}); row(4,15,{1,1,1,1}); row(4,16,{1,1,1,1});
    row(4,17,{0.1f,0,0,0}); row(4,18,{1,1,1,1});
    if (ps.starts_with("1d11") || ps.starts_with("f02e")) {
      for (UINT r : {0,8,11,13,16,17,20,28}) row(4,r,{0,0,0,0});
      for (UINT r : {2,12,24,26,27}) row(4,r,{1,1,1,1});
    } else if (ps.starts_with("54c0") || ps.starts_with("144c")) {
      for (UINT r=0;r<35;++r) row(4,r,{1,1,1,1});
      for (UINT r : {0,3,7,15,18,19,21,24,27,35}) row(4,r,{0,0,0,0});
    } else if (ps.starts_with("da5f")) {
      for (UINT r=0;r<30;++r) row(4,r,{1,1,1,1});
      for (UINT r : {0,1,4,5,8,11,14,17,22,28,29}) row(4,r,{0,0,0,0});
    } else if (ps.starts_with("a787") || ps.starts_with("5578")) {
      row(4,8,{1,1,1,1}); row(4,10,{1,1,1,1}); row(4,14,{0,0,0,0});
    }
    cb=g.upload(c);
    for (UINT i=0;i<CbCount;++i) {
      const D3D12_CONSTANT_BUFFER_VIEW_DESC d{cb->GetGPUVirtualAddress()+i*constantSize,constantSize};
      g.device->CreateConstantBufferView(&d,g.cpu(g.shader.Get(),i));
    }
    Bytes skinData(4*48);
    for (UINT i=0;i<4;++i) for (UINT j=0;j<3;++j) {
      Float4 line{};
      line[j]=1;
      put(skinData,i*48+j*16,line);
    }
    skin=g.upload(skinData);
    D3D12_SHADER_RESOURCE_VIEW_DESC raw{};
    raw.Format=DXGI_FORMAT_R32_TYPELESS;
    raw.Shader4ComponentMapping=D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    raw.ViewDimension=D3D12_SRV_DIMENSION_BUFFER;
    raw.Buffer.NumElements=UINT(skinData.size()/4);
    raw.Buffer.Flags=D3D12_BUFFER_SRV_FLAG_RAW;
    g.device->CreateShaderResourceView(skin.Get(),&raw,g.cpu(g.shader.Get(),BaseSrv+10));
    material=makeTexture(texture(DXGI_FORMAT_R32G32B32A32_FLOAT,W,H),bytes(Float4{0.83f,0.64f,0.38f,0.94f}));
    auto arrayDesc=texture(DXGI_FORMAT_R32_FLOAT,64,64);
    arrayDesc.DepthOrArraySize=64;
    dither=makeTexture(arrayDesc,bytes(0.5f));
    for (UINT i=0;i<32768;++i) {
      srv(Space1+i,material.Get(),false);
    }
    for (UINT i : {33,74,77}) srv(BaseSrv+i,material.Get(),false);
    srv(BaseSrv+67,dither.Get(),true);
    D3D12_SAMPLER_DESC sampler{};
    sampler.Filter=D3D12_FILTER_MIN_MAG_MIP_POINT;
    sampler.AddressU=sampler.AddressV=sampler.AddressW=D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sampler.MaxAnisotropy=1;
    sampler.ComparisonFunc=D3D12_COMPARISON_FUNC_NEVER;
    sampler.MaxLOD=D3D12_FLOAT32_MAX;
    for (UINT i=0;i<16;++i) g.device->CreateSampler(&sampler,g.cpu(g.samplers.Get(),i));
    indices=g.upload(bytes(std::array<uint16_t,3>{0,1,2}));
    g.submit();
    staging.clear();
  }
  void srv(UINT descriptor,ID3D12Resource* res,bool array) {
    D3D12_SHADER_RESOURCE_VIEW_DESC d{};
    d.Format=res->GetDesc().Format;
    d.Shader4ComponentMapping=D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    if (array) {
      d.ViewDimension=D3D12_SRV_DIMENSION_TEXTURE2DARRAY;
      d.Texture2DArray.MipLevels=1;
      d.Texture2DArray.ArraySize=res->GetDesc().DepthOrArraySize;
    } else {
      d.ViewDimension=D3D12_SRV_DIMENSION_TEXTURE2D;
      d.Texture2D.MipLevels=1;
    }
    g.device->CreateShaderResourceView(res,&d,g.cpu(g.shader.Get(),descriptor));
  }
  ComPtr<ID3D12Resource> makeTexture(D3D12_RESOURCE_DESC d,std::span<const uint8_t> pixel) {
    auto res=g.resource(d,D3D12_HEAP_TYPE_DEFAULT,D3D12_RESOURCE_STATE_COPY_DEST);
    std::vector<D3D12_PLACED_SUBRESOURCE_FOOTPRINT> feet(d.DepthOrArraySize);
    UINT64 size=0;
    g.device->GetCopyableFootprints(&d,0,d.DepthOrArraySize,0,feet.data(),nullptr,nullptr,&size);
    Bytes data(size);
    for (const auto& foot:feet) for (UINT y=0;y<d.Height;++y) for (UINT x=0;x<d.Width;++x) {
      const UINT64 at=foot.Offset+y*foot.Footprint.RowPitch+x*pixel.size();
      std::memcpy(data.data()+at,pixel.data(),pixel.size());
    }
    staging.push_back(g.upload(data));
    for (UINT i=0;i<d.DepthOrArraySize;++i) {
      D3D12_TEXTURE_COPY_LOCATION src{staging.back().Get(),D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT};
      src.PlacedFootprint=feet[i];
      D3D12_TEXTURE_COPY_LOCATION dst{res.Get(),D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
      dst.SubresourceIndex=i;
      g.list->CopyTextureRegion(&dst,0,0,0,&src,nullptr);
    }
    g.barrier(res.Get(),D3D12_RESOURCE_STATE_COPY_DEST,
      D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE|D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    return res;
  }
};

std::vector<D3D12_INPUT_ELEMENT_DESC> layout(bool extended,UINT uvColumns,bool extra,bool light=false) {
  std::vector<D3D12_INPUT_ELEMENT_DESC> out;
  auto add=[&](const char* name,UINT index,DXGI_FORMAT format){out.push_back({name,index,format});};
  add("POSITION",0,DXGI_FORMAT_R32G32B32_FLOAT);
  for (UINT i=0;i<(extended?2u:1u);++i) {
    add("BLENDINDICES",i,DXGI_FORMAT_R32G32B32A32_UINT);
    add("BLENDWEIGHT",i,DXGI_FORMAT_R32G32B32A32_FLOAT);
  }
  if (uvColumns) add("TEXCOORD",0,uvColumns==4?DXGI_FORMAT_R32G32B32A32_FLOAT:DXGI_FORMAT_R32G32_FLOAT);
  add("NORMAL",0,DXGI_FORMAT_R32G32B32_FLOAT);
  add("TANGENT",0,DXGI_FORMAT_R32G32B32A32_FLOAT);
  add("COLOR",0,DXGI_FORMAT_R32G32B32A32_FLOAT);
  add("TEXCOORD",1,DXGI_FORMAT_R32G32_FLOAT);
  for (UINT i=0;i<3;++i) add("INSTANCE_TRANSFORM",i,DXGI_FORMAT_R32G32B32A32_FLOAT);
  add("INSTANCE_SKINNING_DATA",0,DXGI_FORMAT_R32G32B32A32_UINT);
  if (extra) add("EXTRA_DATA",0,DXGI_FORMAT_R32G32B32_FLOAT);
  if (light) add("LIGHT_BLOCKER_INTENSITY",0,DXGI_FORMAT_R32_FLOAT);
  return out;
}
struct Geometry {
  std::vector<D3D12_INPUT_ELEMENT_DESC> layout;
  ComPtr<ID3D12Resource> vertices,instances;
  D3D12_VERTEX_BUFFER_VIEW views[2]{};
  Geometry(Gpu& g,std::span<const D3D12_INPUT_ELEMENT_DESC> original) : layout(original.begin(),original.end()) {
    UINT stride[2]{};
    auto size=[](DXGI_FORMAT format) -> UINT {
      switch (format) {
        case DXGI_FORMAT_R32_FLOAT: return 4;
        case DXGI_FORMAT_R32G32_FLOAT: return 8;
        case DXGI_FORMAT_R32G32B32_FLOAT: return 12;
        case DXGI_FORMAT_R32G32B32A32_FLOAT: case DXGI_FORMAT_R32G32B32A32_UINT: return 16;
        default: check(false,"Unexpected layout format"); return 0;
      }
    };
    for (auto& f:layout) {
      if (std::string_view(f.SemanticName).starts_with("INSTANCE_")) {
        f.InputSlot=1;
        f.InputSlotClass=D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA;
        f.InstanceDataStepRate=1;
      }
      f.AlignedByteOffset=stride[f.InputSlot];
      stride[f.InputSlot]+=size(f.Format);
    }
    Bytes data[2]{Bytes(3*stride[0]),Bytes(5*stride[1])};
    const float px[3]{-0.64f,0.49f,-0.43f},py[3]{-0.63f,-0.58f,0.82f};
    const float u[3]{0.07f,0.94f,0.17f},v[3]{0.09f,0.24f,0.89f};
    for (const auto& f:layout) {
      const auto name=std::string_view(f.SemanticName);
      for (UINT n=0;n<(f.InputSlot?5u:3u);++n) {
        const auto at=n*stride[f.InputSlot]+f.AlignedByteOffset;
        auto& dst=data[f.InputSlot];
        if (name=="POSITION") put(dst,at,std::array{px[n],py[n],0.46f});
        else if (name=="BLENDWEIGHT") put(dst,at,Float4{f.SemanticIndex?0.0f:1.0f,0,0,0});
        else if (name=="TEXCOORD") {
          if (f.Format==DXGI_FORMAT_R32G32B32A32_FLOAT) put(dst,at,Float4{u[n],v[n],1,1});
          else put(dst,at,std::array{u[n],v[n]});
        }
        else if (name=="LIGHT_BLOCKER_INTENSITY") put(dst,at,1.0f);
        else if (name=="NORMAL") put(dst,at,std::array{0.0f,0.0f,1.0f});
        else if (name=="TANGENT") put(dst,at,Float4{1,0,0,1});
        else if (name=="COLOR") put(dst,at,Float4{1,1,1,1});
        else if (name=="INSTANCE_TRANSFORM") {
          Float4 row{};
          row[f.SemanticIndex]=1;
          int offset=0;
          if (!f.SemanticIndex) offset=n==3?-10000:39000;
          if (f.SemanticIndex==2) offset=n==3?0:18000;
          row[3]=std::bit_cast<float>(offset);
          put(dst,at,row);
        } else if (name=="INSTANCE_SKINNING_DATA") put(dst,at,std::array<UINT,4>{0,48,0,0});
      }
    }
    vertices=g.upload(data[0]); instances=g.upload(data[1]);
    views[0]={vertices->GetGPUVirtualAddress(),UINT(data[0].size()),stride[0]};
    views[1]={instances->GetGPUVirtualAddress(),UINT(data[1].size()),stride[1]};
  }
};

struct Plane {
  ComPtr<ID3D12Resource> buffer;
  D3D12_PLACED_SUBRESOURCE_FOOTPRINT foot{};
  UINT64 rowBytes=0,bytes=0;
  UINT rows=0;
  void capture(Gpu& g,ID3D12Resource* src,UINT index) {
    const auto desc=src->GetDesc();
    g.device->GetCopyableFootprints(&desc,index,1,0,&foot,&rows,&rowBytes,&bytes);
    buffer=g.buffer(bytes,D3D12_HEAP_TYPE_READBACK);
    D3D12_TEXTURE_COPY_LOCATION dst{buffer.Get(),D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT};
    dst.PlacedFootprint=foot;
    const D3D12_TEXTURE_COPY_LOCATION source{src,D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX,index};
    g.list->CopyTextureRegion(&dst,0,0,0,&source,nullptr);
  }
  Bytes packed() {
    const D3D12_RANGE range{0,SIZE_T(bytes)};
    const uint8_t* data=nullptr;
    ok(buffer->Map(0,&range,reinterpret_cast<void**>(const_cast<uint8_t**>(&data))),"Map readback");
    Bytes out(rows*rowBytes);
    for (UINT y=0;y<rows;++y) std::memcpy(out.data()+y*rowBytes,data+foot.Offset+y*foot.Footprint.RowPitch,rowBytes);
    const D3D12_RANGE unwritten{0,0};
    buffer->Unmap(0,&unwritten);
    return out;
  }
};
using Result=std::array<Bytes,7>;

Result draw(Gpu& g,Inputs& input,Geometry& geometry,ID3D12PipelineState* pso,bool blocked,UINT colorCount,bool execute=true) {
  ComPtr<ID3D12Resource> targets[5];
  D3D12_CPU_DESCRIPTOR_HANDLE handles[5]{};
  constexpr float clear[4]{0,0,0,0};
  for (UINT i=0;i<colorCount;++i) {
    const auto format=formats[i];
    const D3D12_CLEAR_VALUE colorClear{format,{0,0,0,0}};
    targets[i]=g.resource(texture(format,W,H,D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET),
      D3D12_HEAP_TYPE_DEFAULT,D3D12_RESOURCE_STATE_RENDER_TARGET,&colorClear);
    handles[i]=g.cpu(g.rtvs.Get(),i);
    g.device->CreateRenderTargetView(targets[i].Get(),nullptr,handles[i]);
    g.list->ClearRenderTargetView(handles[i],clear,0,nullptr);
  }
  D3D12_CLEAR_VALUE depthClear{};
  depthClear.Format=DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
  depthClear.DepthStencil={0,7};
  auto depth=g.resource(texture(DXGI_FORMAT_R32G8X24_TYPELESS,W,H,D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL),
    D3D12_HEAP_TYPE_DEFAULT,D3D12_RESOURCE_STATE_DEPTH_WRITE,&depthClear);
  const auto dsv=g.cpu(g.dsvs.Get(),0);
  const D3D12_DEPTH_STENCIL_VIEW_DESC ds{DXGI_FORMAT_D32_FLOAT_S8X24_UINT,D3D12_DSV_DIMENSION_TEXTURE2D};
  g.device->CreateDepthStencilView(depth.Get(),&ds,dsv);
  g.list->ClearDepthStencilView(dsv,D3D12_CLEAR_FLAG_DEPTH|D3D12_CLEAR_FLAG_STENCIL,0,7,0,nullptr);
  if (blocked) {
    const D3D12_RECT rects[]{{63,34,81,104},{105,40,126,102}};
    g.list->ClearDepthStencilView(dsv,D3D12_CLEAR_FLAG_DEPTH,0.95f,0,1,&rects[0]);
    g.list->ClearDepthStencilView(dsv,D3D12_CLEAR_FLAG_STENCIL,0,19,1,&rects[1]);
  }
  const D3D12_RECT rect{0,0,W,H};
  const D3D12_VIEWPORT vp{0,0,float(W),float(H),0,1};
  g.list->OMSetRenderTargets(colorCount,handles,FALSE,&dsv);
  g.list->OMSetStencilRef(21);
  g.list->RSSetScissorRects(1,&rect);
  g.list->RSSetViewports(1,&vp);
  ID3D12DescriptorHeap* heaps[]{g.shader.Get(),g.samplers.Get()};
  g.list->SetDescriptorHeaps(2,heaps);
  g.list->SetGraphicsRootSignature(g.root.Get());
  g.list->SetGraphicsRootDescriptorTable(0,g.shader->GetGPUDescriptorHandleForHeapStart());
  g.list->SetGraphicsRootDescriptorTable(1,g.samplers->GetGPUDescriptorHandleForHeapStart());
  g.list->SetPipelineState(pso);
  g.list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  const D3D12_INDEX_BUFFER_VIEW ib{input.indices->GetGPUVirtualAddress(),6,DXGI_FORMAT_R16_UINT};
  g.list->IASetIndexBuffer(&ib);
  g.list->IASetVertexBuffers(0,2,geometry.views);
  if (execute) g.list->DrawIndexedInstanced(3,2,0,0,3);
  std::array<Plane,7> reads;
  for (UINT i=0;i<colorCount;++i) {
    g.barrier(targets[i].Get(),D3D12_RESOURCE_STATE_RENDER_TARGET,D3D12_RESOURCE_STATE_COPY_SOURCE);
    reads[i].capture(g,targets[i].Get(),0);
  }
  g.barrier(depth.Get(),D3D12_RESOURCE_STATE_DEPTH_WRITE,D3D12_RESOURCE_STATE_COPY_SOURCE);
  reads[5].capture(g,depth.Get(),0);
  reads[6].capture(g,depth.Get(),1);
  g.submit();
  Result out;
  for (UINT i=0;i<out.size();++i) if (reads[i].buffer) out[i]=reads[i].packed();

  return out;
}




D3D12_GRAPHICS_PIPELINE_STATE_DESC sourceDesc(Gpu& g,Geometry& geometry,const Bytes& vs,const Bytes& ps={}) {
  constexpr D3D12_RENDER_TARGET_BLEND_DESC color{FALSE,FALSE,D3D12_BLEND_ONE,D3D12_BLEND_ZERO,D3D12_BLEND_OP_ADD,
    D3D12_BLEND_ONE,D3D12_BLEND_ZERO,D3D12_BLEND_OP_ADD,D3D12_LOGIC_OP_NOOP,D3D12_COLOR_WRITE_ENABLE_ALL};
  D3D12_GRAPHICS_PIPELINE_STATE_DESC desc{};
  desc.pRootSignature=g.root.Get();
  desc.VS={vs.data(),vs.size()};
  if (!ps.empty()) desc.PS={ps.data(),ps.size()};
  desc.InputLayout={geometry.layout.data(),UINT(geometry.layout.size())};
  for (auto& rt:desc.BlendState.RenderTarget) rt=color;
  desc.SampleMask=UINT_MAX;
  desc.RasterizerState.FillMode=D3D12_FILL_MODE_SOLID;
  desc.RasterizerState.CullMode=D3D12_CULL_MODE_NONE;
  desc.RasterizerState.DepthClipEnable=TRUE;
  desc.DepthStencilState.DepthEnable=TRUE;
  desc.DepthStencilState.DepthWriteMask=D3D12_DEPTH_WRITE_MASK_ALL;
  desc.DepthStencilState.DepthFunc=D3D12_COMPARISON_FUNC_GREATER_EQUAL;
  desc.DepthStencilState.StencilEnable=TRUE;
  desc.DepthStencilState.StencilReadMask=desc.DepthStencilState.StencilWriteMask=0xff;
  const D3D12_DEPTH_STENCILOP_DESC st{D3D12_STENCIL_OP_KEEP,D3D12_STENCIL_OP_KEEP,D3D12_STENCIL_OP_REPLACE,D3D12_COMPARISON_FUNC_ALWAYS};
  desc.DepthStencilState.FrontFace=desc.DepthStencilState.BackFace=st;
  desc.PrimitiveTopologyType=D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
  desc.DSVFormat=DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
  desc.SampleDesc.Count=1;
  return desc;
}

ComPtr<ID3D12PipelineState> makePso(Gpu& g,const D3D12_GRAPHICS_PIPELINE_STATE_DESC& desc) {
  ComPtr<ID3D12PipelineState> pso;
  ok(g.device->CreateGraphicsPipelineState(&desc,IID_PPV_ARGS(&pso)),"CreateGraphicsPipelineState");
  return pso;
}

UINT changedPixels(const Bytes& a,const Bytes& b,UINT pixelBytes=4) {
  check(a.size()==b.size() && a.size()==W*H*pixelBytes,"Image dimensions");
  UINT changed=0;
  for (UINT i=0;i<W*H;++i)
    changed+=std::memcmp(a.data()+i*pixelBytes,b.data()+i*pixelBytes,pixelBytes)!=0;
  return changed;
}

void testDepth(Gpu& g,const std::filesystem::path& dir) {
  const char* names[]{"88458774464c68f44f0c0cf62192a36f","8c15e55fb919d195c960fba8e5cc2d3b",
    "4d907e88b3c379e60da5d7a19ad885cf","cf07fae817a97c48c8021b8b393fdcbd"};
  for (UINT i=0;i<std::size(names);++i) {
    const auto vs=load(dir/(std::string(names[i])+".dxil"));
    Geometry geometry(g,layout(i%2==0,0,true));
    auto desc=sourceDesc(g,geometry,vs);
    uint32_t features=0;
    check(depth_replay_candidate(desc),"VS-only depth structural admission");
    const auto status=inspect_depth_replay(desc,features);
    if (status!=Status::Ok) std::cerr << "Depth status " << unsigned(status) << '\n';
    check(status==Status::Ok,"VS-only original shader qualification");
    auto bad=desc;
    bad.RasterizerState.DepthBias=838;
    check(inspect_depth_replay(bad,features)==Status::UnsupportedPipeline,"Reject biased null PS");
    bad=desc;
    bad.DepthStencilState.FrontFace.StencilFunc=D3D12_COMPARISON_FUNC_EQUAL;
    check(inspect_depth_replay(bad,features)==Status::UnsupportedPipeline,"Reject conditional stencil null PS");
    bad=desc;
    bad.DepthStencilState.DepthWriteMask=D3D12_DEPTH_WRITE_MASK_ZERO;
    check(inspect_depth_replay(bad,features)==Status::UnsupportedPipeline,"Reject read-only null PS");
    const auto clone=opaque_replay_desc(desc);
    check(!clone.PS.BytecodeLength && clone.VS.pShaderBytecode==desc.VS.pShaderBytecode &&
      !clone.DepthStencilState.StencilEnable,"Preserve original null PS and VS");
    const auto original=makePso(g,desc), replay=makePso(g,clone);
    UINT whole=0;
    for (UINT scenario=0;scenario<3;++scenario) {
      Inputs inputs(g,scenario==1);
      const bool blocked=scenario==2;
      const auto baseline=draw(g,inputs,geometry,original.Get(),blocked,0,false);
      const auto a=draw(g,inputs,geometry,original.Get(),blocked,0);
      const auto b=draw(g,inputs,geometry,replay.Get(),blocked,0);
      check(a[5]==b[5],"VS-only private replay changed depth bits");
      check(b[6]==baseline[6],"VS-only replay changed private stencil");
      UINT changed=changedPixels(a[5],baseline[5]);
      check(changed>100,"Depth fixture produced no visible coverage");
      UINT depthBlocks=0;
      for (UINT pixel=0;pixel<W*H;++pixel) {
        float z;
        std::memcpy(&z,b[5].data()+pixel*4,sizeof(z));
        if (z==0.95f) ++depthBlocks;
        const bool changedDepth=std::memcmp(a[5].data()+pixel*4,baseline[5].data()+pixel*4,4)!=0;
        check((a[6][pixel]==21)==changedDepth,"Original stencil differs from written depth coverage");
      }
      if (!scenario) whole=changed;
      else check(changed<whole,"Depth clip or occluder control ineffective");
      if (blocked) check(depthBlocks>100,"No retained blocking depth");
      std::cout << "Null PS " << names[i] << " scenario " << scenario << " pixels " << changed << " exact depth; stencil preserved\n";
    }
  }
}

struct MaterialFixture {
  const char* vs;
  const char* ps;
  bool extended;
  UINT uv;
  bool extra;
  bool light;
  MaterialClass expected;
  UINT reads;
};

void testMaterials(Gpu& g,const std::filesystem::path& dir) {
  using C=MaterialClass;
  const MaterialFixture cases[]{
    {"3325472e19d42e9951e6bf6400f59dc9","6968e9f5ea307a74e3c08f25aa66cd0f",true,4,true,false,C::GBufferBlend,8},
    {"3325472e19d42e9951e6bf6400f59dc9","f22cb6bb860d1d5c130789661c006455",true,4,true,false,C::GBufferBlend,24},
    {"d1f8a5ce217ba1cbcfbed70c2929a131","68c8a3966b5c4cae141e22578d0e9621",true,4,false,true,C::GBufferBlend,8},
    {"6ed57f2b592573ac5014d4fb71bbe03d","1d11ac0501d2282c177d071edb1d7ed1",false,2,true,false,C::GBufferDecalBias,12},
    {"6ed57f2b592573ac5014d4fb71bbe03d","54c02c1ec37ac2568bc97b35d74a7f80",false,2,true,false,C::GBufferDecalBias,12},
    {"6ed57f2b592573ac5014d4fb71bbe03d","144c7623637e17905942c59578bba9bd",false,2,true,false,C::GBufferDecalBias,28},
    {"6ed57f2b592573ac5014d4fb71bbe03d","f02e2215aa55c449a77b97428baf5645",false,2,true,false,C::GBufferDecalBias,28},
    {"92fcc561d7a102397b6a6a2d94df76f8","da5fbc4b49065e6a784de57cfb39c4c5",true,2,false,false,C::GBufferDecalBias,12},
    {"a5c66d4cdd1de2d7a9c5d57cfad2a717","a78718bb7b1bd7522e21ac5cf5727c2a",false,2,true,false,C::GBufferEmissive,0},
    {"a5c66d4cdd1de2d7a9c5d57cfad2a717","557846d348b405c4cd94d1b2147c1a25",false,2,true,false,C::GBufferEmissive,16},
    {"567e1450f79bf1b74b0bee23d846a39b","6314c51b75bd2524c8d749b47f59246e",false,2,false,false,C::HairBaseColor,1},
    {"567e1450f79bf1b74b0bee23d846a39b","c129e361d4850a56924f00649d33354b",false,2,false,false,C::HairBaseColor,17},
    {"42fc0fe886055225c25bcdaf0f0e3a30","476a23ff00ebac8fdb2db7ce1d155e6c",false,2,false,false,C::HairSolid,3},
    {"d7bbbca3b67fe3b3e94ff10705b6a436","585859169ff0ed523277312dce1decad",true,2,false,false,C::HairSolid,19},
  };
  for (const auto& fixture:cases) {
    const auto vs=load(dir/(std::string(fixture.vs)+".dxil")), ps=load(dir/(std::string(fixture.ps)+".dxil"));
    Geometry geometry(g,layout(fixture.extended,fixture.uv,fixture.extra,fixture.light));
    auto desc=sourceDesc(g,geometry,vs,ps);
    const bool hair=fixture.expected==C::HairBaseColor;
    const bool solid=fixture.expected==C::HairSolid;
    desc.NumRenderTargets=hair?1:solid?4:3;
    if (hair) {
      desc.RTVFormats[0]=DXGI_FORMAT_R16G16B16A16_FLOAT;
      desc.DepthStencilState.FrontFace.StencilFunc=desc.DepthStencilState.BackFace.StencilFunc=D3D12_COMPARISON_FUNC_EQUAL;
      desc.DepthStencilState.FrontFace.StencilPassOp=desc.DepthStencilState.BackFace.StencilPassOp=D3D12_STENCIL_OP_KEEP;
    } else std::copy_n(formats,desc.NumRenderTargets,desc.RTVFormats);
    if (solid) {
      desc.DepthStencilState.FrontFace.StencilFunc=desc.DepthStencilState.BackFace.StencilFunc=D3D12_COMPARISON_FUNC_EQUAL;
      desc.DepthStencilState.FrontFace.StencilPassOp=desc.DepthStencilState.BackFace.StencilPassOp=D3D12_STENCIL_OP_KEEP;
    }
    if (fixture.expected==C::GBufferDecalBias || fixture.expected==C::GBufferEmissive) {
      desc.RasterizerState.DepthBias=838;
      desc.DepthStencilState.StencilEnable=FALSE;
    }
    desc.DepthStencilState.DepthWriteMask=D3D12_DEPTH_WRITE_MASK_ZERO;
    desc.BlendState.IndependentBlendEnable=TRUE;
    for (UINT i=0;i<desc.NumRenderTargets;++i) {
      auto& blend=desc.BlendState.RenderTarget[i];
      blend.BlendEnable=solid?FALSE:TRUE;
      blend.SrcBlend=blend.SrcBlendAlpha=D3D12_BLEND_SRC_ALPHA;
      blend.DestBlend=blend.DestBlendAlpha=D3D12_BLEND_INV_SRC_ALPHA;
    }
    if (fixture.expected==C::GBufferEmissive) desc.BlendState.RenderTarget[1].RenderTargetWriteMask=0;
    uint32_t features=0, reads=0;
    MaterialClass materialClass=C::None;
    const auto status=inspect_blended_material(desc,features,&materialClass,&reads);
    std::cout << "Material PS " << fixture.ps << " status " << unsigned(status) << ", class " << unsigned(materialClass)
      << ", reads " << reads << '\n';
    check(status==Status::Ok && materialClass==fixture.expected && reads==fixture.reads,"Original diagnostic shader qualification");
    if (fixture.expected==C::GBufferEmissive) {
      auto bad=desc;
      bad.BlendState.RenderTarget[1].RenderTargetWriteMask=15;
      check(inspect_blended_material(bad,features,&materialClass,&reads)==Status::UnsupportedShader,"Missing emissive output write mask");
    }
    // These are diagnostic shader classes. The test deliberately preserves the
    // original shader pair and never turns its depth into an NPC label.
    if (hair || solid) {
      auto bad=desc;
      bad.DepthStencilState.StencilEnable=FALSE;
      check(inspect_blended_material(bad,features,&materialClass,&reads)==Status::UnsupportedPipeline,"Hair needs original stencil");
      continue;
    }
    const auto pso=makePso(g,desc);
    Inputs input(g,false,false,fixture.ps);
    const auto empty=draw(g,input,geometry,pso.Get(),false,3,false);
    const auto original=draw(g,input,geometry,pso.Get(),false,3);
    const auto repeated=draw(g,input,geometry,pso.Get(),false,3);
    check(original==repeated,"Original material fixture repeatability");
    UINT contribution=0;
    for (UINT rt=0;rt<3;++rt) contribution+=changedPixels(original[rt],empty[rt]);
    std::cout << "  material RT changed pixels " << contribution << '\n';
    check(contribution>0,"Original material produced no changed pixel");
    check(original[5]==empty[5],"Depth-read-only material changed depth");
    const auto blockedEmpty=draw(g,input,geometry,pso.Get(),true,3,false);
    const auto blocked=draw(g,input,geometry,pso.Get(),true,3);
    UINT blockedContributions=0;
    for (UINT rt=0;rt<3;++rt) {
      blockedContributions+=changedPixels(blocked[rt],blockedEmpty[rt]);
      for (UINT y=34;y<104;++y) for (UINT x=63;x<81;++x) {
        const UINT at=(y*W+x)*4;
        check(std::memcmp(blocked[rt].data()+at,blockedEmpty[rt].data()+at,4)==0,"Behind-depth material changed RT");
      }
    }
    check(blockedContributions>0 && blockedContributions<contribution,"Material depth blocker ineffective");
    if (fixture.reads&16) {
      Inputs ditherInput(g,false,true,fixture.ps);
      const auto rejected=draw(g,ditherInput,geometry,pso.Get(),false,3);
      check(rejected==empty,"Dither rejection changed a plane");
    }
  }
}

int main(int argc,char** argv) {
  check(argc==2,"Usage: cvdc_depth_material_replay_test <local-dxil-directory>");
  Gpu g;
  testDepth(g,argv[1]);
  testMaterials(g,argv[1]);
  g.checkDebug();
  std::cout << "Original DXIL depth and material diagnostics passed on WARP; debug " << g.debugEnabled << '\n';
}







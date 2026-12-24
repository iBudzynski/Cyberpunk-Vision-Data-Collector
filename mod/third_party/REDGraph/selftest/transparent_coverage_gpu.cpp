// Standalone GPU fixture for D32 transparent coverage. It consumes separately
// extracted, hash-checked game shader containers; it contains no game bytecode.
// Inputs are synthetic and cannot establish the game's live resource identity.
#define NOMINMAX
#include <Windows.h>
#include <d3d12.h>
#include <d3d12sdklayers.h>
#include <d3dcompiler.h>
#include <dxgi1_4.h>
#include <wrl/client.h>
#include <array>
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <span>
#include <string_view>
#include <vector>
#include "core/native_id_shader.hpp"
using Microsoft::WRL::ComPtr;
namespace native_id_shader = core::native_id_shader;
using Bytes=std::vector<uint8_t>;
using Float4=std::array<float,4>;
constexpr UINT W=192,H=144;
constexpr UINT CbCount=16,BaseSrv=CbCount,Space1=BaseSrv+128;
void check(bool good,const char* msg) { if (!good) { std::cerr << msg << '\n'; std::exit(1); } }
void ok(HRESULT hr,const char* msg) { if (FAILED(hr)) { std::cerr << "HRESULT=0x" << std::hex << uint32_t(hr) << std::dec << ' '; check(false,msg); } }
Bytes load(const std::filesystem::path& path) {
  std::ifstream in(path,std::ios::binary); Bytes b{std::istreambuf_iterator<char>(in), {}};
  check(!b.empty(),"Missing game shader fixture"); return b;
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

  explicit Gpu(bool warp) {
    ComPtr<ID3D12Debug> debug;
    if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)))) {
      debug->EnableDebugLayer();
      debugEnabled=true;
    }
    ComPtr<IDXGIFactory4> factory;
    ok(CreateDXGIFactory1(IID_PPV_ARGS(&factory)),"CreateDXGIFactory1");
    if (warp) {
      ComPtr<IDXGIAdapter> adapter;
      ok(factory->EnumWarpAdapter(IID_PPV_ARGS(&adapter)),"WARP adapter");
      ok(D3D12CreateDevice(adapter.Get(),D3D_FEATURE_LEVEL_11_0,IID_PPV_ARGS(&device)),"WARP D3D12");
    }
    for (UINT i=0;!warp;++i) {
      ComPtr<IDXGIAdapter1> adapter;
      if (factory->EnumAdapters1(i,&adapter)==DXGI_ERROR_NOT_FOUND) break;
      DXGI_ADAPTER_DESC1 desc{};
      if (FAILED(adapter->GetDesc1(&desc)) || (desc.Flags&DXGI_ADAPTER_FLAG_SOFTWARE) || desc.VendorId!=0x10de)
        continue;
      if (FAILED(D3D12CreateDevice(adapter.Get(),D3D_FEATURE_LEVEL_11_0,IID_PPV_ARGS(&device)))) continue;
      D3D12_FEATURE_DATA_D3D12_OPTIONS1 feat{};
      if (SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS1,&feat,sizeof(feat))) && feat.WaveOps) {
        std::wcout << L"Hardware GPU: " << desc.Description << L", wave lanes "
                   << feat.WaveLaneCountMin << L".." << feat.WaveLaneCountMax << L'\n';
        break;
      }
      device.Reset();
    }
    check(bool(device),"No D3D12 WaveOps adapter");
    const D3D12_COMMAND_QUEUE_DESC q{};
    ok(device->CreateCommandQueue(&q,IID_PPV_ARGS(&queue)),"Queue");
    ok(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,IID_PPV_ARGS(&allocator)),"Allocator");
    ok(device->CreateCommandList(0,D3D12_COMMAND_LIST_TYPE_DIRECT,allocator.Get(),nullptr,IID_PPV_ARGS(&list)),"List");
    ok(device->CreateFence(0,D3D12_FENCE_FLAG_NONE,IID_PPV_ARGS(&fence)),"Fence");
    shader=heap(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,Space1+32768,D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE);
    samplers=heap(D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER,16,D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE);
    rtvs=heap(D3D12_DESCRIPTOR_HEAP_TYPE_RTV,5);
    dsvs=heap(D3D12_DESCRIPTOR_HEAP_TYPE_DSV,3);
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
  void checkDebug(bool depthOnlyPso=false) {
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
          m->ID!=D3D12_MESSAGE_ID_CLEARDEPTHSTENCILVIEW_MISMATCHINGCLEARVALUE &&
          !(depthOnlyPso && m->Severity==D3D12_MESSAGE_SEVERITY_WARNING &&
            m->ID==D3D12_MESSAGE_ID_CREATEGRAPHICSPIPELINESTATE_RENDERTARGETVIEW_NOT_SET)) {
        std::cerr << "D3D12 message " << m->ID << " severity " << m->Severity << ": " << m->pDescription << '\n';
        check(false,"D3D12 debug warning or error");
      }
    }
    info->ClearStoredMessages();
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

struct Geometry {
  std::vector<D3D12_INPUT_ELEMENT_DESC> layout;
  ComPtr<ID3D12Resource> vertices,instances;
  D3D12_VERTEX_BUFFER_VIEW views[2]{};
  Geometry(Gpu& g,std::span<const D3D12_INPUT_ELEMENT_DESC> original,bool mirror) : layout(original.begin(),original.end()) {
    UINT stride[2]{};
    auto size=[](DXGI_FORMAT format) -> UINT {
      switch (format) {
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
        if (name=="POSITION") put(dst,at,std::array{px[n]*(mirror?-1.0f:1.0f),py[n],0.46f});
        else if (name=="BLENDWEIGHT") put(dst,at,Float4{f.SemanticIndex?0.0f:1.0f,0,0,0});
        else if (name=="TEXCOORD") put(dst,at,std::array{u[n],v[n]});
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

constexpr D3D12_INPUT_ELEMENT_DESC layout[]={
  {"POSITION",0,DXGI_FORMAT_R32G32B32_FLOAT},
  {"BLENDINDICES",0,DXGI_FORMAT_R32G32B32A32_UINT},
  {"BLENDWEIGHT",0,DXGI_FORMAT_R32G32B32A32_FLOAT},
  {"TEXCOORD",0,DXGI_FORMAT_R32G32_FLOAT},
  {"NORMAL",0,DXGI_FORMAT_R32G32B32_FLOAT},
  {"TANGENT",0,DXGI_FORMAT_R32G32B32A32_FLOAT},
  {"COLOR",0,DXGI_FORMAT_R32G32B32A32_FLOAT},
  {"TEXCOORD",1,DXGI_FORMAT_R32G32_FLOAT},
  {"INSTANCE_TRANSFORM",0,DXGI_FORMAT_R32G32B32A32_FLOAT},
  {"INSTANCE_TRANSFORM",1,DXGI_FORMAT_R32G32B32A32_FLOAT},
  {"INSTANCE_TRANSFORM",2,DXGI_FORMAT_R32G32B32A32_FLOAT},
  {"INSTANCE_SKINNING_DATA",0,DXGI_FORMAT_R32G32B32A32_UINT},
};
constexpr D3D12_INPUT_ELEMENT_DESC sourceAlphaLayout[]={
  {"POSITION",0,DXGI_FORMAT_R32G32B32_FLOAT},
  {"BLENDINDICES",0,DXGI_FORMAT_R32G32B32A32_UINT},
  {"BLENDWEIGHT",0,DXGI_FORMAT_R32G32B32A32_FLOAT},
  {"BLENDINDICES",1,DXGI_FORMAT_R32G32B32A32_UINT},
  {"BLENDWEIGHT",1,DXGI_FORMAT_R32G32B32A32_FLOAT},
  {"TEXCOORD",0,DXGI_FORMAT_R32G32_FLOAT},
  {"NORMAL",0,DXGI_FORMAT_R32G32B32_FLOAT},
  {"TANGENT",0,DXGI_FORMAT_R32G32B32A32_FLOAT},
  {"COLOR",0,DXGI_FORMAT_R32G32B32A32_FLOAT},
  {"TEXCOORD",1,DXGI_FORMAT_R32G32_FLOAT},
  {"INSTANCE_TRANSFORM",0,DXGI_FORMAT_R32G32B32A32_FLOAT},
  {"INSTANCE_TRANSFORM",1,DXGI_FORMAT_R32G32B32A32_FLOAT},
  {"INSTANCE_TRANSFORM",2,DXGI_FORMAT_R32G32B32A32_FLOAT},
  {"INSTANCE_SKINNING_DATA",0,DXGI_FORMAT_R32G32B32A32_UINT},
};
constexpr auto ReadDepth=D3D12_RESOURCE_STATE_DEPTH_READ|D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE|D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
struct Inputs {
  static constexpr UINT ConstantSize=8192;
  Gpu& g;
  ComPtr<ID3D12Resource> cb,skin,exposure,structured,floatTex,arrayTex,volume,noise,mrtDepth,mrtOpacity,indices;
  std::vector<ComPtr<ID3D12Resource>> staging;
  Inputs(Gpu& gpu,bool glass,bool clip,bool discard,UINT material,bool sourceAlpha=false,bool additionalTarget=false) : g(gpu) {
    Bytes c(CbCount*ConstantSize);
    auto row=[&](UINT idx,UINT r,Float4 data){put(c,idx*ConstantSize+r*16,data);};
    for (UINT offset : {16,28}) for (UINT i=0;i<4;++i) {
      Float4 line{}; line[i]=1; row(1,offset+i,line);
    }
    row(1,26,{0,0,0,1}); row(1,36,{0,0,2,0}); row(1,50,clip?Float4{1,0,0,0.06f}:Float4{0,0,0,1});
    row(5,4,{1,1,1,0});
    row(0,3,{float(W),float(H),1.0f/W,1.0f/H});
    row(7,0,{0,0,discard?1.0f:0.0f,discard?-0.5f:1.0f});
    row(7,2,{1,0,0,0}); row(7,3,{0,1,0,0}); row(7,4,{0,0,1,0});
    row(12,25,{-0.99f,1,0,0}); row(12,26,{1,0,0,0}); row(12,27,{0,0,1.0f/W,1.0f/H});
    if(sourceAlpha) {
      row(4,1,{0.25f,0.5f,0.75f,1});
      row(4,2,{1,0,0,0});
      row(4,3,{material==1?0.65f:0.0f,0,0,0});
    } else if(glass) {
      row(4,0,{material==1?0.65f:0.0f,0,0,0});
      row(4,9,{1,0,0,0});
      if(discard)put(c,31*16+4,uint32_t(1));
    } else {
      row(4,0,{material==1?0.65f:0.0f,0,0,0});
      row(4,2,{1,0,0,0}); row(4,3,{8,0,0,0}); row(4,4,{8,0,0,0});
      row(4,5,{8,0,0,0}); row(4,6,{1,0,0,0}); row(4,8,{0.8f,0.35f,0.2f,0});
      row(4,9,{0.3f,0.65f,0.9f,0}); row(4,10,{0.6f,0,0,0}); row(4,11,{1,0,0,0});
      row(4,12,{1,0,0,0}); row(4,13,{material==2?1.0f:0.0f,0,0,0}); row(4,14,{0,0,0,0});
    }
    if(additionalTarget) {
      // The material shader writing RT0 and RT2 has a different constant
      // layout from the hologram shader. Keep its tested inputs explicit.
      row(4,0,{0,0,0,1});
      for(UINT r:{1u,2u,3u,4u})row(4,r,{0,0,0,0}); // Bindless texture indices.
      if(discard)put(c,4*ConstantSize+2*16,uint32_t(1));
      row(4,8,{1,1,1,1});
      row(4,24,{0,1,1,1});
      row(4,25,{1,1,1,1});
      row(4,27,{1,0,0,0});
      row(4,30,{material==1?0.8f:0.0f,0,0,0});
    }
    cb=g.upload(c);
    for(UINT i=0;i<CbCount;++i) {
      const D3D12_CONSTANT_BUFFER_VIEW_DESC d{cb->GetGPUVirtualAddress()+i*ConstantSize,ConstantSize};
      g.device->CreateConstantBufferView(&d,g.cpu(g.shader.Get(),i));
    }
    Bytes skinData(4*48);
    for(UINT i=0;i<4;++i) {
      put(skinData,i*48,Float4{1,0,0,0}); put(skinData,i*48+16,Float4{0,1,0,0}); put(skinData,i*48+32,Float4{0,0,1,0});
    }
    skin=g.upload(skinData);
    D3D12_SHADER_RESOURCE_VIEW_DESC raw{};
    raw.Format=DXGI_FORMAT_R32_TYPELESS;raw.Shader4ComponentMapping=D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    raw.ViewDimension=D3D12_SRV_DIMENSION_BUFFER;raw.Buffer.NumElements=UINT(skinData.size()/4);raw.Buffer.Flags=D3D12_BUFFER_SRV_FLAG_RAW;
    g.device->CreateShaderResourceView(skin.Get(),&raw,g.cpu(g.shader.Get(),BaseSrv+10));
    const float energy=material==2?0.0f:1.0f;
    exposure=g.upload(bytes(std::array<float,7>{energy,1,1,energy,1,1,1}));
    bufferSrv(exposure.Get(),37,28,1);
    structured=g.upload(bytes(std::array<uint32_t,64>{}));
    bufferSrv(structured.Get(),45,4,64);
    floatTex=makeTex(texture(DXGI_FORMAT_R32G32B32A32_FLOAT,16,16),bytes(Float4{0.52f,0.48f,1,1}));
    arrayTex=makeTex(texture(DXGI_FORMAT_R32G32B32A32_FLOAT,16,16),bytes(Float4{0.4f,0.3f,0.2f,1}));
    volume=makeTex(texture(DXGI_FORMAT_R32G32B32A32_FLOAT,16,16,{},D3D12_RESOURCE_DIMENSION_TEXTURE3D),bytes(Float4{0.39f,0.58f,0.85f,1}));
    noise=makeTex(texture(DXGI_FORMAT_R32_FLOAT,64,64),bytes(0.75f),true);
    for(UINT i=0;i<32768;++i)srv(Space1+i,floatTex.Get(),D3D12_SRV_DIMENSION_TEXTURE2D);
    srv(BaseSrv+38,volume.Get(),D3D12_SRV_DIMENSION_TEXTURE3D);
    for(UINT i:{39u,42u,44u})srv(BaseSrv+i,arrayTex.Get(),D3D12_SRV_DIMENSION_TEXTURE2DARRAY);
    for(UINT i:{56u,64u})srv(BaseSrv+i,floatTex.Get(),D3D12_SRV_DIMENSION_TEXTURE2D);
    if(additionalTarget) {
      mrtDepth=makeTex(texture(DXGI_FORMAT_R32_FLOAT,W,H),bytes(0.95f));
      srv(BaseSrv+49,mrtDepth.Get(),D3D12_SRV_DIMENSION_TEXTURE2D);
      if(discard) {
        // Alternating zero-alpha texels exercise the actual discard in the
        // RT0/RT2 material shader, rather than only testing clipped geometry.
        mrtOpacity=makeTex(texture(DXGI_FORMAT_R32G32B32A32_FLOAT,16,16),bytes(Float4{0.52f,0.48f,1,1}),true);
        srv(Space1+1,mrtOpacity.Get(),D3D12_SRV_DIMENSION_TEXTURE2D);
      }
    }
    srv(BaseSrv+67,noise.Get(),D3D12_SRV_DIMENSION_TEXTURE2DARRAY);
    D3D12_SAMPLER_DESC sampler{};
    sampler.AddressU=sampler.AddressV=sampler.AddressW=D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sampler.MaxAnisotropy=1;sampler.ComparisonFunc=D3D12_COMPARISON_FUNC_ALWAYS;sampler.MaxLOD=D3D12_FLOAT32_MAX;
    for(UINT i=0;i<16;++i) {
      sampler.Filter=i==9?D3D12_FILTER_COMPARISON_MIN_MAG_MIP_POINT:D3D12_FILTER_MIN_MAG_MIP_POINT;
      sampler.ComparisonFunc=i==9?D3D12_COMPARISON_FUNC_ALWAYS:D3D12_COMPARISON_FUNC_NEVER;
      g.device->CreateSampler(&sampler,g.cpu(g.samplers.Get(),i));
    }
    indices=g.upload(bytes(std::array<uint16_t,3>{0,1,2}));
    g.submit(); staging.clear();
  }
  void bufferSrv(ID3D12Resource* res,UINT slot,UINT stride,UINT count) {
    D3D12_SHADER_RESOURCE_VIEW_DESC d{};
    d.Shader4ComponentMapping=D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;d.ViewDimension=D3D12_SRV_DIMENSION_BUFFER;
    d.Buffer.NumElements=count;d.Buffer.StructureByteStride=stride;
    g.device->CreateShaderResourceView(res,&d,g.cpu(g.shader.Get(),BaseSrv+slot));
  }
  void srv(UINT descriptor,ID3D12Resource* res,D3D12_SRV_DIMENSION kind,DXGI_FORMAT fmt=DXGI_FORMAT_UNKNOWN) {
    D3D12_SHADER_RESOURCE_VIEW_DESC d{};
    d.ViewDimension=kind;d.Format=fmt==DXGI_FORMAT_UNKNOWN?res->GetDesc().Format:fmt;
    d.Shader4ComponentMapping=D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    if(kind==D3D12_SRV_DIMENSION_TEXTURE2DARRAY){d.Texture2DArray.MipLevels=1;d.Texture2DArray.ArraySize=1;}
    else if(kind==D3D12_SRV_DIMENSION_TEXTURE3D)d.Texture3D.MipLevels=1;
    else d.Texture2D.MipLevels=1;
    g.device->CreateShaderResourceView(res,&d,g.cpu(g.shader.Get(),descriptor));
  }
  ComPtr<ID3D12Resource> makeTex(D3D12_RESOURCE_DESC d,std::span<const uint8_t> pixel,bool checker=false) {
    auto res=g.resource(d,D3D12_HEAP_TYPE_DEFAULT,D3D12_RESOURCE_STATE_COPY_DEST);
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT foot{}; UINT64 size=0;
    g.device->GetCopyableFootprints(&d,0,1,0,&foot,nullptr,nullptr,&size); Bytes data(size);
    for(UINT y=0;y<d.Height;++y)for(UINT x=0;x<d.Width;++x) {
      const UINT64 at=foot.Offset+y*foot.Footprint.RowPitch+x*pixel.size();
      if(checker && ((x+y)&1))put(data,at,0.25f); else std::memcpy(data.data()+at,pixel.data(),pixel.size());
    }
    staging.push_back(g.upload(data));
    D3D12_TEXTURE_COPY_LOCATION src{staging.back().Get(),D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT};src.PlacedFootprint=foot;
    const D3D12_TEXTURE_COPY_LOCATION dst{res.Get(),D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
    g.list->CopyTextureRegion(&dst,0,0,0,&src,nullptr);
    g.barrier(res.Get(),D3D12_RESOURCE_STATE_COPY_DEST,D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE|D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    return res;
  }
};

struct Pipelines {
  ComPtr<ID3D12PipelineState> original,geometry,oracle,source;
  Pipelines(Gpu& g,const Bytes& vs,const Bytes& ps,native_id_shader::MaterialClass expected,
            std::span<const D3D12_INPUT_ELEMENT_DESC> inputLayout,const std::filesystem::path* negativeDirectory=nullptr) {
    using native_id_shader::MaterialClass;
    const bool glass=expected==MaterialClass::TransparentGlass;
    const bool sourceAlpha=expected==MaterialClass::TransparentSourceAlpha;
    D3D12_GRAPHICS_PIPELINE_STATE_DESC p{};
    p.pRootSignature=g.root.Get();p.VS={vs.data(),vs.size()};p.PS={ps.data(),ps.size()};
    // Geometry constructs the matching packed two-stream native input layout.
    std::vector<D3D12_INPUT_ELEMENT_DESC> packed(inputLayout.begin(),inputLayout.end());
    for(auto& f:packed) {
      if(std::string_view(f.SemanticName).starts_with("INSTANCE_")){f.InputSlot=1;f.InputSlotClass=D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA;f.InstanceDataStepRate=1;}
      f.AlignedByteOffset=std::string_view(f.SemanticName)=="INSTANCE_TRANSFORM"?16*f.SemanticIndex:D3D12_APPEND_ALIGNED_ELEMENT;
    }
    p.InputLayout={packed.data(),UINT(packed.size())};
    p.SampleMask=UINT_MAX;p.SampleDesc.Count=1;p.PrimitiveTopologyType=D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    p.RasterizerState.FillMode=D3D12_FILL_MODE_SOLID;p.RasterizerState.CullMode=D3D12_CULL_MODE_NONE;p.RasterizerState.DepthClipEnable=TRUE;
    p.DepthStencilState.DepthEnable=TRUE;p.DepthStencilState.DepthFunc=D3D12_COMPARISON_FUNC_GREATER_EQUAL;
    p.DepthStencilState.DepthWriteMask=D3D12_DEPTH_WRITE_MASK_ZERO;p.DSVFormat=DXGI_FORMAT_D32_FLOAT;
    p.NumRenderTargets=3;p.RTVFormats[0]=DXGI_FORMAT_R16G16B16A16_FLOAT;p.RTVFormats[2]=DXGI_FORMAT_R8_UNORM;
    const auto dst=glass?D3D12_BLEND_SRC1_COLOR:sourceAlpha?D3D12_BLEND_SRC_ALPHA:D3D12_BLEND_INV_SRC_ALPHA;
    const D3D12_RENDER_TARGET_BLEND_DESC blend{TRUE,FALSE,D3D12_BLEND_ONE,dst,D3D12_BLEND_OP_ADD,
      D3D12_BLEND_ONE,sourceAlpha?D3D12_BLEND_SRC_ALPHA:D3D12_BLEND_INV_SRC_ALPHA,D3D12_BLEND_OP_ADD,D3D12_LOGIC_OP_NOOP,D3D12_COLOR_WRITE_ENABLE_ALL};
    for(auto& rt:p.BlendState.RenderTarget)rt=blend;
    uint32_t features=0;
    MaterialClass material=MaterialClass::None;
    check(native_id_shader::blended_material_candidate(p),"Production transparent PSO candidate");
    const auto status=native_id_shader::inspect_blended_material(p,features,&material);
    if(status!=native_id_shader::Status::Ok)std::cerr << "Production transparent inspection status="<<unsigned(status)<<" features="<<features<<'\n';
    check(status==native_id_shader::Status::Ok && material==expected,"Production transparent shader qualification");
    const auto reject=[&](auto bad) {
      material=MaterialClass::None;
      check(!native_id_shader::blended_material_candidate(bad) &&
          native_id_shader::inspect_blended_material(bad,features,&material)==native_id_shader::Status::UnsupportedPipeline &&
          material==MaterialClass::None,"Unsafe transparent PSO accepted");
    };
    auto bad=p;bad.DepthStencilState.DepthWriteMask=D3D12_DEPTH_WRITE_MASK_ALL;reject(bad);
    bad=p;bad.DepthStencilState.DepthFunc=D3D12_COMPARISON_FUNC_ALWAYS;reject(bad);
    bad=p;bad.DepthStencilState.StencilEnable=TRUE;reject(bad);
    bad=p;bad.RasterizerState.DepthBias=1;reject(bad);
    bad=p;bad.RTVFormats[1]=DXGI_FORMAT_R16G16B16A16_FLOAT;reject(bad);
    bad=p;bad.BlendState.RenderTarget[0].DestBlend=D3D12_BLEND_ONE;reject(bad);
    bad=p;bad.BlendState.AlphaToCoverageEnable=TRUE;reject(bad);
    bad=p;bad.SampleDesc.Count=4;reject(bad);
    bad=p;bad.BlendState.RenderTarget[0].DestBlend=glass?D3D12_BLEND_INV_SRC_ALPHA:D3D12_BLEND_SRC1_COLOR;
    bad.BlendState.RenderTarget[0].DestBlendAlpha=D3D12_BLEND_INV_SRC_ALPHA;
    check(native_id_shader::inspect_blended_material(bad,features,&material)==native_id_shader::Status::UnsupportedShader &&
        material==MaterialClass::None,"Incorrect transparent blend/output contract accepted");
    if(negativeDirectory) {
      const auto synthetic=[&](const char* name,bool safe) {
        const auto shader=load(*negativeDirectory/name);
        auto candidate=p;candidate.PS={shader.data(),shader.size()};
        const auto result=native_id_shader::inspect_blended_material(candidate,features,&material);
        check(result==(safe?native_id_shader::Status::Ok:native_id_shader::Status::UnsupportedShader) &&
            material==(safe?MaterialClass::TransparentPremultiplied:MaterialClass::None),"Synthetic DXIL coverage qualification mismatch");
      };
      synthetic("safe.dxil",true);
      synthetic("waveDiscard.dxil",false);
      synthetic("early.dxil",false);
      synthetic("uav.dxil",false);
      synthetic("depth.dxil",false);
      std::cout << "Signed DXIL coverage: safe=1, wave discard/early depth/UAV/PS depth rejected=4\n";
      const auto target2Vs=load(*negativeDirectory/"b73d6d911d51f2f625430d60fdef4964.dxil");
      const auto target2Ps=load(*negativeDirectory/"29ca2db7fca6af832a486dda932b9385.dxil");
      auto target2Only=p;
      target2Only.VS={target2Vs.data(),target2Vs.size()};
      target2Only.PS={target2Ps.data(),target2Ps.size()};
      check(native_id_shader::inspect_blended_material(target2Only,features,&material)==native_id_shader::Status::UnsupportedShader &&
          material==MaterialClass::None,"RT2-only shader must not qualify as a colour contributor");
      target2Only.BlendState.IndependentBlendEnable=TRUE;
      target2Only.BlendState.RenderTarget[0]={FALSE,FALSE,D3D12_BLEND_ONE,D3D12_BLEND_ZERO,D3D12_BLEND_OP_ADD,
          D3D12_BLEND_ONE,D3D12_BLEND_ZERO,D3D12_BLEND_OP_ADD,D3D12_LOGIC_OP_NOOP,0};
      target2Only.BlendState.RenderTarget[2].RenderTargetWriteMask=D3D12_COLOR_WRITE_ENABLE_RED;
      reject(target2Only);
      std::cout << "Actual-cache RT2-only shader and non-colour PSO rejected=2\n";
    }
    const auto originalResult=g.device->CreateGraphicsPipelineState(&p,IID_PPV_ARGS(&original));
    if(FAILED(originalResult))g.checkDebug();
    ok(originalResult,"Original exact 3-slot transparent PSO");
    // Separate diagnostic source-output test unblends the original PS, with
    // original D32 and matching RT declarations. Its values are never used
    // to decide material contribution, which uses actual destination deltas.
    if(!glass && !sourceAlpha) {
      auto unblended=p;
      for(auto& rt:unblended.BlendState.RenderTarget)rt.BlendEnable=FALSE;
      ok(g.device->CreateGraphicsPipelineState(&unblended,IID_PPV_ARGS(&source)),"Unblended source output test");
    }
    g.checkDebug();
    // Do not add a regular target to the dual-source shader or alter its
    // outputs. Depth-only replay preserves the original VS/PS and discard.
    const auto replay=native_id_shader::transparent_replay_desc(p);
    check(replay.VS.pShaderBytecode==p.VS.pShaderBytecode && replay.PS.pShaderBytecode==p.PS.pShaderBytecode &&
        replay.VS.BytecodeLength==p.VS.BytecodeLength && replay.PS.BytecodeLength==p.PS.BytecodeLength &&
        replay.NumRenderTargets==0 && replay.DSVFormat==DXGI_FORMAT_D32_FLOAT_S8X24_UINT &&
        replay.DepthStencilState.DepthFunc==p.DepthStencilState.DepthFunc &&
        replay.DepthStencilState.DepthWriteMask==D3D12_DEPTH_WRITE_MASK_ALL && !replay.DepthStencilState.StencilEnable,
        "Production replay changed original shader or coverage contract");
    p=replay;
    ok(g.device->CreateGraphicsPipelineState(&p,IID_PPV_ARGS(&geometry)),"Original VS/PS depth-only replay");
    p.DepthStencilState.DepthWriteMask=D3D12_DEPTH_WRITE_MASK_ZERO;p.DepthStencilState.StencilEnable=TRUE;
    p.DepthStencilState.StencilReadMask=p.DepthStencilState.StencilWriteMask=0xff;
    p.DepthStencilState.FrontFace=p.DepthStencilState.BackFace={D3D12_STENCIL_OP_KEEP,D3D12_STENCIL_OP_KEEP,D3D12_STENCIL_OP_INCR_SAT,D3D12_COMPARISON_FUNC_ALWAYS};
    ok(g.device->CreateGraphicsPipelineState(&p,IID_PPV_ARGS(&oracle)),"Private stencil occlusion oracle");
    // The test intentionally discards color outputs in these two private
    // PSOs while keeping the original pixel shader, and only here accepts
    // the SDK's warning about expected pixel outputs with zero RTVs.
    g.checkDebug(true);
  }
};

ComPtr<ID3DBlob> compile(const char* code,const char* entry,const char* profile) {
  ComPtr<ID3DBlob> blob,error;
  const HRESULT hr=D3DCompile(code,std::strlen(code),nullptr,nullptr,nullptr,entry,profile,D3DCOMPILE_ENABLE_STRICTNESS,0,&blob,&error);
  if(FAILED(hr) && error)std::cerr << static_cast<const char*>(error->GetBufferPointer()) << '\n';
  ok(hr,"Compile owned fixture shader");return blob;
}
struct DepthCompare {
  ComPtr<ID3D12RootSignature> root;
  ComPtr<ID3D12PipelineState> pipeline;
  explicit DepthCompare(Gpu& g) {
    const char* code=R"(
      Texture2D<float> fragment : register(t0);
      Texture2D<float> occluder : register(t1);
      RWTexture2D<uint> coverage : register(u0);
      [numthreads(8,8,1)] void main(uint3 id:SV_DispatchThreadID) {
        uint w,h; coverage.GetDimensions(w,h);
        if(id.x>=w || id.y>=h)return;
        float f=fragment.Load(int3(id.xy,0)),d=occluder.Load(int3(id.xy,0));
        coverage[id.xy]=isfinite(f) && isfinite(d) && f>0 && f>=d;
      })";
    const D3D12_DESCRIPTOR_RANGE ranges[]={{D3D12_DESCRIPTOR_RANGE_TYPE_SRV,2,0,0,0},{D3D12_DESCRIPTOR_RANGE_TYPE_UAV,1,0,0,2}};
    D3D12_ROOT_PARAMETER param{};param.ParameterType=D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;param.DescriptorTable={2,ranges};
    const D3D12_ROOT_SIGNATURE_DESC rd{1,&param,0,nullptr,D3D12_ROOT_SIGNATURE_FLAG_NONE};
    ComPtr<ID3DBlob> blob;
    ok(D3D12SerializeRootSignature(&rd,D3D_ROOT_SIGNATURE_VERSION_1,&blob,nullptr),"Depth compare root blob");
    ok(g.device->CreateRootSignature(0,blob->GetBufferPointer(),blob->GetBufferSize(),IID_PPV_ARGS(&root)),"Depth compare root");
    auto cs=compile(code,"main","cs_5_0"); D3D12_COMPUTE_PIPELINE_STATE_DESC p{};
    p.pRootSignature=root.Get();p.CS={cs->GetBufferPointer(),cs->GetBufferSize()};
    ok(g.device->CreateComputePipelineState(&p,IID_PPV_ARGS(&pipeline)),"Depth compare PSO");
  }
  void record(Gpu& g,ID3D12Resource* fragment,ID3D12Resource* occluder,ID3D12Resource* coverage,ID3D12DescriptorHeap* heap) {
    D3D12_SHADER_RESOURCE_VIEW_DESC d{};d.ViewDimension=D3D12_SRV_DIMENSION_TEXTURE2D;d.Shader4ComponentMapping=D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    d.Texture2D.MipLevels=1;d.Format=DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
    g.device->CreateShaderResourceView(fragment,&d,g.cpu(heap,0));d.Format=DXGI_FORMAT_R32_FLOAT;
    g.device->CreateShaderResourceView(occluder,&d,g.cpu(heap,1));
    D3D12_UNORDERED_ACCESS_VIEW_DESC u{};u.ViewDimension=D3D12_UAV_DIMENSION_TEXTURE2D;u.Format=DXGI_FORMAT_R32_UINT;
    g.device->CreateUnorderedAccessView(coverage,nullptr,&u,g.cpu(heap,2));
    g.list->SetDescriptorHeaps(1,&heap);g.list->SetComputeRootSignature(root.Get());g.list->SetPipelineState(pipeline.Get());
    g.list->SetComputeRootDescriptorTable(0,heap->GetGPUDescriptorHandleForHeapStart());g.list->Dispatch((W+7)/8,(H+7)/8,1);
  }
};

struct Result {Bytes before,after,rt2Before,rt2,depth,replay,oracleDepth,oracleStencil,gpuCoverage,restoredRgb,restoredRt2;};
Result draw(Gpu& g,Inputs& input,Geometry& geom,Pipelines& pso,DepthCompare& compare,bool instrumented,bool occluded,bool source) {
  const Float4 clear{0.25f,0.5f,0.125f,0.5f};
  D3D12_CLEAR_VALUE colorClear{DXGI_FORMAT_R16G16B16A16_FLOAT,{clear[0],clear[1],clear[2],clear[3]}};
  D3D12_CLEAR_VALUE secondClear{DXGI_FORMAT_R8_UNORM,{clear[0],clear[1],clear[2],clear[3]}};
  auto rgb=g.resource(texture(DXGI_FORMAT_R16G16B16A16_FLOAT,W,H,D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET),D3D12_HEAP_TYPE_DEFAULT,D3D12_RESOURCE_STATE_RENDER_TARGET,&colorClear);
  auto rt2=g.resource(texture(DXGI_FORMAT_R8_UNORM,W,H,D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET),D3D12_HEAP_TYPE_DEFAULT,D3D12_RESOURCE_STATE_RENDER_TARGET,&secondClear);
  D3D12_CPU_DESCRIPTOR_HANDLE handles[]={g.cpu(g.rtvs.Get(),0),g.cpu(g.rtvs.Get(),1),g.cpu(g.rtvs.Get(),2)};
  g.device->CreateRenderTargetView(rgb.Get(),nullptr,handles[0]);
  D3D12_RENDER_TARGET_VIEW_DESC nullView{};nullView.Format=DXGI_FORMAT_R16G16B16A16_FLOAT;nullView.ViewDimension=D3D12_RTV_DIMENSION_TEXTURE2D;
  g.device->CreateRenderTargetView(nullptr,&nullView,handles[1]);
  g.device->CreateRenderTargetView(rt2.Get(),nullptr,handles[2]);
  g.list->ClearRenderTargetView(handles[0],clear.data(),0,nullptr);
  g.list->ClearRenderTargetView(handles[2],clear.data(),0,nullptr);
  D3D12_CLEAR_VALUE nativeClear{};nativeClear.Format=DXGI_FORMAT_D32_FLOAT;
  const auto native=g.resource(texture(DXGI_FORMAT_R32_TYPELESS,W,H,D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL),D3D12_HEAP_TYPE_DEFAULT,D3D12_RESOURCE_STATE_DEPTH_WRITE,&nativeClear);
  auto nativeDsv=g.cpu(g.dsvs.Get(),0);
  D3D12_DEPTH_STENCIL_VIEW_DESC ds{DXGI_FORMAT_D32_FLOAT,D3D12_DSV_DIMENSION_TEXTURE2D};
  g.device->CreateDepthStencilView(native.Get(),&ds,nativeDsv);
  const D3D12_RECT block{57,24,90,120};
  g.list->ClearDepthStencilView(nativeDsv,D3D12_CLEAR_FLAG_DEPTH,0,0,0,nullptr);
  if(occluded)g.list->ClearDepthStencilView(nativeDsv,D3D12_CLEAR_FLAG_DEPTH,0.95f,0,1,&block);
  // Use a distinct read-only descriptor, keeping the clear descriptor intact.
  const auto readonly=g.cpu(g.dsvs.Get(),1);ds.Flags=D3D12_DSV_FLAG_READ_ONLY_DEPTH;
  g.device->CreateDepthStencilView(native.Get(),&ds,readonly);
  g.barrier(native.Get(),D3D12_RESOURCE_STATE_DEPTH_WRITE,ReadDepth);
  input.srv(BaseSrv+63,native.Get(),D3D12_SRV_DIMENSION_TEXTURE2D,DXGI_FORMAT_R32_FLOAT);
  Plane pre,post,secondPre,second,depth,replay,oracleDepth,oracleStencil,covered,restoredRgb,restoredRt2;
  auto copyColor=[&](Plane& image,ID3D12Resource* color) {
    g.barrier(color,D3D12_RESOURCE_STATE_RENDER_TARGET,D3D12_RESOURCE_STATE_COPY_SOURCE);
    image.capture(g,color,0);g.barrier(color,D3D12_RESOURCE_STATE_COPY_SOURCE,D3D12_RESOURCE_STATE_RENDER_TARGET);
  };
  if(instrumented){copyColor(pre,rgb.Get());copyColor(secondPre,rt2.Get());}
  const D3D12_RECT rect{0,0,W,H};const D3D12_VIEWPORT vp{0,0,float(W),float(H),0,1};
  g.list->RSSetScissorRects(1,&rect);g.list->RSSetViewports(1,&vp);
  ID3D12DescriptorHeap* heaps[]{g.shader.Get(),g.samplers.Get()};g.list->SetDescriptorHeaps(2,heaps);
  g.list->SetGraphicsRootSignature(g.root.Get());g.list->SetGraphicsRootDescriptorTable(0,g.shader->GetGPUDescriptorHandleForHeapStart());
  g.list->SetGraphicsRootDescriptorTable(1,g.samplers->GetGPUDescriptorHandleForHeapStart());
  g.list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  const D3D12_INDEX_BUFFER_VIEW ib{input.indices->GetGPUVirtualAddress(),6,DXGI_FORMAT_R16_UINT};
  g.list->IASetIndexBuffer(&ib);g.list->IASetVertexBuffers(0,2,geom.views);
  ComPtr<ID3D12DescriptorHeap> frozenRtvs,frozenDsvs;
  D3D12_CPU_DESCRIPTOR_HANDLE frozen[3]{},frozenDepth{};
  if(instrumented) {
    // The original native setter freezes the exact three slots including
    // the null RTV1, and the read-only DSV. Reuse the game's source handles
    // before restoration to expose stale-descriptor bugs.
    frozenRtvs=g.heap(D3D12_DESCRIPTOR_HEAP_TYPE_RTV,3);frozenDsvs=g.heap(D3D12_DESCRIPTOR_HEAP_TYPE_DSV,1);
    for(UINT i=0;i<3;++i){frozen[i]=g.cpu(frozenRtvs.Get(),i);g.device->CopyDescriptorsSimple(1,frozen[i],handles[i],D3D12_DESCRIPTOR_HEAP_TYPE_RTV);}
    frozenDepth=g.cpu(frozenDsvs.Get(),0);g.device->CopyDescriptorsSimple(1,frozenDepth,readonly,D3D12_DESCRIPTOR_HEAP_TYPE_DSV);
    g.device->CreateRenderTargetView(nullptr,&nullView,handles[0]);
    nullView.Format=DXGI_FORMAT_R8_UNORM;g.device->CreateRenderTargetView(nullptr,&nullView,handles[2]);
    g.device->CreateDepthStencilView(nullptr,&ds,readonly);
  }
  const auto* originalRtvs=instrumented?frozen:handles;const auto* originalDsv=instrumented?&frozenDepth:&readonly;
  g.list->OMSetRenderTargets(3,originalRtvs,FALSE,originalDsv);g.list->SetPipelineState(source?pso.source.Get():pso.original.Get());
  g.list->DrawIndexedInstanced(3,1,0,0,3);
  g.list->OMSetRenderTargets(0,nullptr,FALSE,nullptr);
  copyColor(post,rgb.Get()); copyColor(second,rt2.Get());
  ComPtr<ID3D12Resource> privateDepth,oracle,coverage;
  ComPtr<ID3D12DescriptorHeap> compareHeap;
  if(instrumented) {
    auto privDesc=texture(DXGI_FORMAT_R32G8X24_TYPELESS,W,H,D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL);
    D3D12_CLEAR_VALUE privClear{};privClear.Format=DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
    privateDepth=g.resource(privDesc,D3D12_HEAP_TYPE_DEFAULT,D3D12_RESOURCE_STATE_DEPTH_WRITE,&privClear);
    oracle=g.resource(privDesc,D3D12_HEAP_TYPE_DEFAULT,D3D12_RESOURCE_STATE_DEPTH_WRITE,&privClear);
    const auto privateDsv=g.cpu(g.dsvs.Get(),2); D3D12_DEPTH_STENCIL_VIEW_DESC privateView{DXGI_FORMAT_D32_FLOAT_S8X24_UINT,D3D12_DSV_DIMENSION_TEXTURE2D};
    g.device->CreateDepthStencilView(privateDepth.Get(),&privateView,privateDsv);
    g.list->ClearDepthStencilView(privateDsv,D3D12_CLEAR_FLAG_DEPTH|D3D12_CLEAR_FLAG_STENCIL,0,0,0,nullptr);
    g.list->OMSetRenderTargets(0,nullptr,FALSE,&privateDsv);g.list->SetPipelineState(pso.geometry.Get());
    g.list->DrawIndexedInstanced(3,1,0,0,3);g.list->OMSetRenderTargets(0,nullptr,FALSE,nullptr);
    coverage=g.resource(texture(DXGI_FORMAT_R32_UINT,W,H,D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS),D3D12_HEAP_TYPE_DEFAULT,D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    compareHeap=g.heap(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,3,D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE);
    g.barrier(privateDepth.Get(),D3D12_RESOURCE_STATE_DEPTH_WRITE,D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    // The original D32 remains in its exact combined depth/SRV read state
    // throughout the GPU Load; no transition or writable alias is needed.
    compare.record(g,privateDepth.Get(),native.Get(),coverage.Get(),compareHeap.Get());
    g.barrier(coverage.Get(),D3D12_RESOURCE_STATE_UNORDERED_ACCESS,D3D12_RESOURCE_STATE_COPY_SOURCE);covered.capture(g,coverage.Get(),0);
    g.barrier(privateDepth.Get(),D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,D3D12_RESOURCE_STATE_COPY_SOURCE);replay.capture(g,privateDepth.Get(),0);
    g.list->SetDescriptorHeaps(2,heaps);g.list->SetGraphicsRootSignature(g.root.Get());
    g.list->SetGraphicsRootDescriptorTable(0,g.shader->GetGPUDescriptorHandleForHeapStart());
    g.list->SetGraphicsRootDescriptorTable(1,g.samplers->GetGPUDescriptorHandleForHeapStart());
    // Use the now-unused native writable clear descriptor for the independent
    // stencil pass. The original source D32 stays read-only and shader-readable.
    g.device->CreateDepthStencilView(oracle.Get(),&privateView,nativeDsv);
    g.list->ClearDepthStencilView(nativeDsv,D3D12_CLEAR_FLAG_DEPTH|D3D12_CLEAR_FLAG_STENCIL,0,0,0,nullptr);
    if(occluded)g.list->ClearDepthStencilView(nativeDsv,D3D12_CLEAR_FLAG_DEPTH,0.95f,0,1,&block);
    g.list->OMSetRenderTargets(0,nullptr,FALSE,&nativeDsv);g.list->SetPipelineState(pso.oracle.Get());
    g.list->DrawIndexedInstanced(3,1,0,0,3);g.list->OMSetRenderTargets(0,nullptr,FALSE,nullptr);
    g.barrier(oracle.Get(),D3D12_RESOURCE_STATE_DEPTH_WRITE,D3D12_RESOURCE_STATE_COPY_SOURCE);
    oracleDepth.capture(g,oracle.Get(),0);oracleStencil.capture(g,oracle.Get(),1);
  }
  if(!source) {
    // A following original draw verifies that restored OM and PSO still
    // render to both expected targets, despite the reused source handles.
    g.list->OMSetRenderTargets(3,originalRtvs,FALSE,originalDsv);g.list->SetPipelineState(pso.original.Get());
    g.list->DrawIndexedInstanced(3,1,0,0,3);g.list->OMSetRenderTargets(0,nullptr,FALSE,nullptr);
    copyColor(restoredRgb,rgb.Get());copyColor(restoredRt2,rt2.Get());
  }
  g.barrier(native.Get(),ReadDepth,D3D12_RESOURCE_STATE_COPY_SOURCE);depth.capture(g,native.Get(),0);
  g.submit();
  Result result;result.after=post.packed();result.rt2=second.packed();result.depth=depth.packed();
  if(!source){result.restoredRgb=restoredRgb.packed();result.restoredRt2=restoredRt2.packed();}
  if(instrumented){result.before=pre.packed();result.rt2Before=secondPre.packed();result.replay=replay.packed();result.oracleDepth=oracleDepth.packed();result.oracleStencil=oracleStencil.packed();result.gpuCoverage=covered.packed();}
  return result;
}

uint16_t halfAt(const Bytes& data,size_t pixel,UINT channel) {
  uint16_t value=0;std::memcpy(&value,data.data()+(pixel*4+channel)*2,2); return value;
}
float depthAt(const Bytes& data,size_t pixel) {
  float value=0;std::memcpy(&value,data.data()+pixel*4,4); return value;
}
bool finiteHalf(uint16_t value){return (value&0x7c00)!=0x7c00;}
bool sameHalf(uint16_t a,uint16_t b){return a==b || ((a&0x7fff)==0 && (b&0x7fff)==0);}
bool rgbDelta(const Bytes& before,const Bytes& after,size_t pixel) {
  bool changed=false;
  for(UINT c=0;c<3;++c) {
    const auto a=halfAt(before,pixel,c),b=halfAt(after,pixel,c);
    if(!finiteHalf(a)||!finiteHalf(b))return false;
    changed|=!sameHalf(a,b);
  }
  return changed;
}
uint32_t resolveOwner(uint32_t first,uint32_t second,bool laterWrite,bool geometryDomain,bool postDepthAgrees,bool post) {
  if(laterWrite || (post && (!geometryDomain || !postDepthAgrees)))return 0;
  return !first?second:(!second || first==second)?first:0;
}
// Small, controlled GPU blend cases isolate numeric behavior from material
// inputs. The shader below is test-owned. It cannot certify any game shader.
void controlledBlend(Gpu& g) {
  const char* code=R"(
    cbuffer Data:register(b0){float4 s;float4 t;};
    float4 vs(uint id:SV_VertexID):SV_Position {
      return float4(id==2?3:-1,id==1?3:-1,0,1);
    }
    float4 ps():SV_Target0{return s;}
    struct Dual {float4 source:SV_Target0;float4 factor:SV_Target1;};
    Dual dual(){Dual o;o.source=s;o.factor=t;return o;}
    )";
  auto vs=compile(code,"vs","vs_5_0"),ps=compile(code,"ps","ps_5_0"),dual=compile(code,"dual","ps_5_0");
  D3D12_ROOT_PARAMETER param{};param.ParameterType=D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
  param.Constants={0,0,8};param.ShaderVisibility=D3D12_SHADER_VISIBILITY_PIXEL;
  D3D12_ROOT_SIGNATURE_DESC rd{1,&param,0,nullptr,D3D12_ROOT_SIGNATURE_FLAG_NONE};ComPtr<ID3DBlob> blob;ComPtr<ID3D12RootSignature> root;
  ok(D3D12SerializeRootSignature(&rd,D3D_ROOT_SIGNATURE_VERSION_1,&blob,nullptr),"Blend root blob");
  ok(g.device->CreateRootSignature(0,blob->GetBufferPointer(),blob->GetBufferSize(),IID_PPV_ARGS(&root)),"Blend root");
  D3D12_GRAPHICS_PIPELINE_STATE_DESC p{};p.pRootSignature=root.Get();p.VS={vs->GetBufferPointer(),vs->GetBufferSize()};
  p.SampleDesc.Count=1;p.SampleMask=UINT_MAX;p.PrimitiveTopologyType=D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
  p.RasterizerState.FillMode=D3D12_FILL_MODE_SOLID;p.RasterizerState.CullMode=D3D12_CULL_MODE_NONE;p.RasterizerState.DepthClipEnable=TRUE;
  p.NumRenderTargets=3;p.RTVFormats[0]=DXGI_FORMAT_R16G16B16A16_FLOAT;p.RTVFormats[2]=DXGI_FORMAT_R8_UNORM;
  p.DepthStencilState.DepthEnable=FALSE;p.DepthStencilState.StencilEnable=FALSE;
  const D3D12_RENDER_TARGET_BLEND_DESC b{TRUE,FALSE,D3D12_BLEND_ONE,D3D12_BLEND_INV_SRC_ALPHA,D3D12_BLEND_OP_ADD,
    D3D12_BLEND_ONE,D3D12_BLEND_INV_SRC_ALPHA,D3D12_BLEND_OP_ADD,D3D12_LOGIC_OP_NOOP,D3D12_COLOR_WRITE_ENABLE_ALL};
  ComPtr<ID3D12PipelineState> premul,dualSource,overwrite;
  for(auto& rt:p.BlendState.RenderTarget)rt=b;
  p.PS={ps->GetBufferPointer(),ps->GetBufferSize()};ok(g.device->CreateGraphicsPipelineState(&p,IID_PPV_ARGS(&premul)),"Controlled premultiplied PSO");
  p.PS={dual->GetBufferPointer(),dual->GetBufferSize()};
  for(auto& rt:p.BlendState.RenderTarget)rt.DestBlend=D3D12_BLEND_SRC1_COLOR;
  ok(g.device->CreateGraphicsPipelineState(&p,IID_PPV_ARGS(&dualSource)),"Controlled dual-source PSO");
  p.PS={ps->GetBufferPointer(),ps->GetBufferSize()};
  for(auto& rt:p.BlendState.RenderTarget){rt.BlendEnable=FALSE;rt.DestBlend=D3D12_BLEND_ZERO;}
  ok(g.device->CreateGraphicsPipelineState(&p,IID_PPV_ARGS(&overwrite)),"Controlled later-writer PSO");
  const Float4 initial{0.25f,0.5f,0.125f,0.5f};
  struct Case {Float4 source;Float4 factor;bool dual,delta;};
  const Case cases[]={
    {{0.25f,0,0,0},{},false,true}, // alpha zero with visible emissive RGB
    {{0,0,0,0},{},false,false}, // zero RGBA
    {{0.125f,0.25f,0.0625f,0.5f},{},false,false}, // exact cancellation by destination attenuation
    {{0.0000001f,0,0,0},{},false,false}, // below FP16 rounding quantum
    {{0,0,0,0.5f},{},false,true}, // attenuation alone
    {{0.125f,0,0.0625f,0.25f},{0.5f,0.25f,0,0},true,true},
    {{0,0,0,0},{1,1,1,1},true,false},
  };
  uint32_t touched=0;
  for(UINT i=0;i<std::size(cases);++i) {
    const auto& c=cases[i];
    D3D12_CLEAR_VALUE col{DXGI_FORMAT_R16G16B16A16_FLOAT,{initial[0],initial[1],initial[2],initial[3]}};
    D3D12_CLEAR_VALUE other{DXGI_FORMAT_R8_UNORM,{initial[0],initial[1],initial[2],initial[3]}};
    auto rgb=g.resource(texture(col.Format,1,1,D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET),D3D12_HEAP_TYPE_DEFAULT,D3D12_RESOURCE_STATE_RENDER_TARGET,&col);
    auto second=g.resource(texture(other.Format,1,1,D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET),D3D12_HEAP_TYPE_DEFAULT,D3D12_RESOURCE_STATE_RENDER_TARGET,&other);
    D3D12_CPU_DESCRIPTOR_HANDLE handles[]={g.cpu(g.rtvs.Get(),0),g.cpu(g.rtvs.Get(),1),g.cpu(g.rtvs.Get(),2)};
    g.device->CreateRenderTargetView(rgb.Get(),nullptr,handles[0]);
    D3D12_RENDER_TARGET_VIEW_DESC v{};v.Format=col.Format;v.ViewDimension=D3D12_RTV_DIMENSION_TEXTURE2D;g.device->CreateRenderTargetView(nullptr,&v,handles[1]);
    g.device->CreateRenderTargetView(second.Get(),nullptr,handles[2]);
    g.list->ClearRenderTargetView(handles[0],initial.data(),0,nullptr);g.list->ClearRenderTargetView(handles[2],initial.data(),0,nullptr);
    Plane before,after,later,secondOwner;
    auto snapshot=[&](Plane& image){g.barrier(rgb.Get(),D3D12_RESOURCE_STATE_RENDER_TARGET,D3D12_RESOURCE_STATE_COPY_SOURCE);image.capture(g,rgb.Get(),0);g.barrier(rgb.Get(),D3D12_RESOURCE_STATE_COPY_SOURCE,D3D12_RESOURCE_STATE_RENDER_TARGET);};
    snapshot(before);
    const D3D12_VIEWPORT vp{0,0,1,1,0,1};const D3D12_RECT rect{0,0,1,1};
    g.list->SetGraphicsRootSignature(root.Get());g.list->SetPipelineState(c.dual?dualSource.Get():premul.Get());
    g.list->RSSetViewports(1,&vp);g.list->RSSetScissorRects(1,&rect);g.list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    g.list->OMSetRenderTargets(3,handles,FALSE,nullptr);
    g.list->SetGraphicsRoot32BitConstants(0,4,c.source.data(),0);g.list->SetGraphicsRoot32BitConstants(0,4,c.factor.data(),4);
    g.list->DrawInstanced(3,1,0,0);g.list->OMSetRenderTargets(0,nullptr,FALSE,nullptr);snapshot(after);
    if(i==0) {
      // Another owner draws to the same pixel, then a later independent write
      // reproduces the first draw's exact final color. Equal final values
      // cannot distinguish preservation from replacement.
      g.list->OMSetRenderTargets(3,handles,FALSE,nullptr);g.list->DrawInstanced(3,1,0,0);
      g.list->OMSetRenderTargets(0,nullptr,FALSE,nullptr);snapshot(secondOwner);
      const Float4 replacement{0.5f,0.5f,0.125f,0.5f};
      g.list->OMSetRenderTargets(3,handles,FALSE,nullptr);g.list->SetPipelineState(overwrite.Get());
      g.list->SetGraphicsRoot32BitConstants(0,4,replacement.data(),0);g.list->DrawInstanced(3,1,0,0);
      g.list->OMSetRenderTargets(0,nullptr,FALSE,nullptr);snapshot(later);
    }
    g.submit();const auto a=before.packed(),z=after.packed();
    check(rgbDelta(a,z,0)==c.delta,"Controlled FP16 blend delta");++touched;
    if(i==0) {
      check(rgbDelta(z,secondOwner.packed(),0) && z==later.packed(),"GPU later writer and second-owner fixture");
      check(resolveOwner(7,9,false,true,true,false)==0 && resolveOwner(7,0,true,true,true,false)==0,
            "Conflicting positive owners and same-color writer must block selection");
    }
  }
  check(touched==std::size(cases),"Controlled numeric fixtures incomplete");
  std::cout << "Controlled GPU blend cases=" << touched << '\n';
}
int main(int argc,char** argv) {
  check(argc>=2,"Usage: transparent_coverage_gpu <hash-checked shader directory> [warp]");
  Gpu g(argc>2 && std::string_view(argv[2])=="warp");
  DepthCompare compare(g);
  controlledBlend(g);
  const std::filesystem::path dir=argv[1];
  using native_id_shader::MaterialClass;
  struct ShaderPair {const char* vs;const char* ps;MaterialClass material;bool additionalTarget=false;};
  const ShaderPair shaders[]={
    {"c1c83f18bfdcfde8da67c8380ff49fbb.dxil","673cd485ba824e3133fa4a1ecae80d01.dxil",MaterialClass::TransparentPremultiplied},
    {"c1c83f18bfdcfde8da67c8380ff49fbb.dxil","dc2cece8f92c73efd49d3af4583036fa.dxil",MaterialClass::TransparentPremultiplied},
    {"fa17f270aa7f210c7ee6ef38f03c4fc7.dxil","e5216b1075d8e6149d5cfc5ac6fbba89.dxil",MaterialClass::TransparentGlass},
    {"fa17f270aa7f210c7ee6ef38f03c4fc7.dxil","2f9e961b0acb8fed3e4928a72f378153.dxil",MaterialClass::TransparentGlass},
    {"68a74fc308f6392a209637507c22f35a.dxil","5c4239543c702b5ee513230db9acb660.dxil",MaterialClass::TransparentSourceAlpha},
    {"68a74fc308f6392a209637507c22f35a.dxil","d0933de3408ff5284091f9f5b25ba891.dxil",MaterialClass::TransparentSourceAlpha},
    {"d0340d98065cfd47d9b6705853abece8.dxil","ef8efb0ceb129d5e17e512a26b45e4a0.dxil",MaterialClass::TransparentPremultiplied,true},
    {"d0340d98065cfd47d9b6705853abece8.dxil","ef8efb0ceb129d5e17e512a26b45e4a0.dxil",MaterialClass::TransparentSourceAlpha,true},
  };
  uint64_t compared=0,geometryPixels=0,blockedPixels=0,deltaPixels=0,zeroAlphaDelta=0,zeroRgbDelta=0;
  uint64_t mrtGeometry=0,mrtBlocked=0,mrtRgbDelta=0,mrtSecondDelta=0,mrtDiscarded=0;
  uint32_t mrtCases=0;
  std::array<uint64_t,3> classGeometry{},classDelta{},classBlocked{};
  uint32_t cases=0;
  for(UINT shader=0;shader<std::size(shaders);++shader) {
    const auto& pair=shaders[shader];
    const bool glass=pair.material==MaterialClass::TransparentGlass;
    const bool sourceAlpha=pair.material==MaterialClass::TransparentSourceAlpha;
    const bool hologram=pair.material==MaterialClass::TransparentPremultiplied && !pair.additionalTarget;
    const auto classIndex=unsigned(pair.material)-unsigned(MaterialClass::TransparentGlass);
    const auto input=sourceAlpha && !pair.additionalTarget?std::span<const D3D12_INPUT_ELEMENT_DESC>(sourceAlphaLayout):
        std::span<const D3D12_INPUT_ELEMENT_DESC>(layout);
    auto vs=load(dir/pair.vs);auto ps=load(dir/pair.ps);
    Pipelines p(g,vs,ps,pair.material,input,shader==0?&dir:nullptr);
    std::array<uint64_t,8> uncutGeometry{};
    uint64_t pairSecondDelta=0,pairDiscarded=0;
    for(bool clip:{false,true})for(bool discard:{false,true})for(bool occluded:{false,true})
    for(UINT mode=0;mode<(hologram?3u:2u);++mode) {
      Inputs constants(g,glass,clip,discard,mode,sourceAlpha && !pair.additionalTarget,pair.additionalTarget);Geometry geom(g,input,false);
      auto a=draw(g,constants,geom,p,compare,false,occluded,false);auto b=draw(g,constants,geom,p,compare,true,occluded,false);
      check(a.after==b.after && a.rt2==b.rt2 && a.depth==b.depth,"Exact original RT0/RT2/D32 A/B mismatch");
      check(a.restoredRgb==b.restoredRgb && a.restoredRt2==b.restoredRt2,"Frozen OM restoration with reused CPU descriptors differs");
      check(b.depth==b.oracleDepth,"Private stencil test changed D32");
      compared+=a.after.size()+a.rt2.size()+a.depth.size()+a.restoredRgb.size()+a.restoredRt2.size();++cases;
      Result s;if(hologram)s=draw(g,constants,geom,p,compare,false,occluded,true);
      uint64_t localGeometry=0,localDelta=0,localZeroAlpha=0,localFinite=0,localBlocked=0,localRt2Delta=0;
      for(size_t px=0;px<W*H;++px) {
        const float f=depthAt(b.replay,px),d=depthAt(b.depth,px);
        const bool geometry=f>0 && f>=d;
        check(geometry==(b.oracleStencil[px]!=0),"Private geometry/D32/stencil oracle mismatch");
        uint32_t gpu=0;std::memcpy(&gpu,b.gpuCoverage.data()+px*4,4);
        check(gpu==uint32_t(geometry),"Direct GPU D32 SRV coverage mismatch");
        if(f>0 && f<d){++blockedPixels;++classBlocked[classIndex];++localBlocked;}
        const bool delta=rgbDelta(b.before,b.after,px);
        if(delta)check(geometry,"Original destination color changed outside qualified geometry");
        if(pair.additionalTarget && b.rt2Before[px]!=b.rt2[px]) {
          check(geometry,"Original RT2 changed outside qualified geometry");++localRt2Delta;
        }
        if(geometry){++geometryPixels;++localGeometry;++classGeometry[classIndex];if(delta){++deltaPixels;++localDelta;++classDelta[classIndex];}
          if(finiteHalf(halfAt(b.after,px,0)) && finiteHalf(halfAt(b.after,px,1)) && finiteHalf(halfAt(b.after,px,2)))++localFinite;
          if(hologram && (halfAt(s.after,px,3)&0x7fff)==0 && delta){++zeroAlphaDelta;++localZeroAlpha;}
          if(hologram && mode==2)for(UINT c=0;c<4;++c)check((halfAt(s.after,px,c)&0x7fff)==0,"Expected exact zero RGBA source");
          if(!delta)++zeroRgbDelta;
        }
      }
      if(pair.additionalTarget) {
        const auto key=4*unsigned(clip)+2*unsigned(occluded)+mode;
        if(!discard)uncutGeometry[key]=localGeometry;
        else {
          check(localGeometry && localGeometry<uncutGeometry[key],"Actual RT0/RT2 shader discard fixture is vacuous");
          pairDiscarded+=uncutGeometry[key]-localGeometry;
        }
        pairSecondDelta+=localRt2Delta;
        ++mrtCases;mrtGeometry+=localGeometry;mrtBlocked+=localBlocked;mrtRgbDelta+=localDelta;mrtSecondDelta+=localRt2Delta;
      }
      std::cout << "shader=" << shader << " clip=" << clip << " discard=" << discard << " occluded=" << occluded
                << " mode=" << mode << " geometry=" << localGeometry << " finite_rgb=" << localFinite << " rgb_delta=" << localDelta << " alpha0_delta=" << localZeroAlpha << '\n';
      if(pair.additionalTarget)std::cout << "  additional RT2 delta=" << localRt2Delta << '\n';
      if(hologram && mode==2)check(localGeometry && !localDelta,"Zero RGBA original hologram case did not preserve RGB");
    }
    if(pair.additionalTarget) {
      check(pairSecondDelta && pairDiscarded,"Missing output or discard evidence for RT0/RT2 blend class");
      mrtDiscarded+=pairDiscarded;
    }
  }
  check(mrtCases==32 && mrtGeometry && mrtBlocked && mrtRgbDelta && mrtSecondDelta && mrtDiscarded,"Missing non-vacuous additional RT2 coverage cases");
  std::cout << "Additional RT0/RT2 GPU cases=" << mrtCases << " geometry=" << mrtGeometry << " occluded=" << mrtBlocked
            << " rgb_delta=" << mrtRgbDelta << " rt2_delta=" << mrtSecondDelta << " discard_removed=" << mrtDiscarded << '\n';
  check(geometryPixels && blockedPixels && deltaPixels && zeroRgbDelta && zeroAlphaDelta,"Missing non-vacuous geometry/occlusion/material cases");
  for(UINT i=0;i<classGeometry.size();++i) {
    check(classGeometry[i] && classBlocked[i] && classDelta[i] && classDelta[i]<classGeometry[i],
        "Missing visible, occluded or no-contribution case for one transparent class");
    std::cout << "material_class=" << i+unsigned(MaterialClass::TransparentGlass) << " geometry=" << classGeometry[i]
              << " occluded=" << classBlocked[i] << " rgb_delta=" << classDelta[i] << '\n';
  }
  check(resolveOwner(7,7,false,true,true,false)==7 && resolveOwner(7,9,false,true,true,false)==0 &&
        resolveOwner(7,0,true,true,true,false)==0 && resolveOwner(7,0,false,false,true,false)==7 &&
        resolveOwner(7,0,false,false,true,true)==0 && resolveOwner(7,0,false,true,false,true)==0,
        "Owner conflict/later-writer/post-domain checks");
  g.checkDebug();
  std::cout << "PASS cases="<<cases<<" bytes="<<compared<<" covered="<<geometryPixels<<" occluded="<<blockedPixels
            <<" rgb_delta="<<deltaPixels<<" alpha0_rgb_delta="<<zeroAlphaDelta<<" unchanged_rgb="<<zeroRgbDelta<<'\n';
}

#include "material_probe.hpp"
#include "material_depth_shader.hpp"

#include <wrl/client.h>

#include <algorithm>
#include <bit>
#include <cstring>
#include <mutex>

namespace core::material_probe {
namespace {
using Microsoft::WRL::ComPtr;

[[maybe_unused]] constexpr char MaterialDepthSource[]=R"materialdepth(
Texture2D<float> sourceDepth : register(t0);
RWByteAddressBuffer output : register(u0);
cbuffer Constants : register(b0) { uint4 marker0; uint4 marker1; uint4 roi; }
[numthreads(8,8,1)] void main(uint3 id : SV_DispatchThreadID) {
    if (all(id.xy==uint2(0,0))) { output.Store4(0,marker0); output.Store4(16,marker1); }
    if (id.x>=roi.z || id.y>=roi.w) return;
    output.Store(32+4*(id.y*64+id.x),asuint(sourceDepth.Load(int3(roi.xy+id.xy,0))));
}
)materialdepth";

constexpr uint32_t RowPitch=Extent*8;
constexpr uint64_t ImageBytes=uint64_t(RowPitch)*Extent;
constexpr uint64_t MarkerOffset=2*8*ImageBytes;
constexpr uint64_t GpuBudget=3*1024*1024;
constexpr uint64_t DepthGpuBudget=1024*1024;
struct Marker {
  uint64_t frame,draw,generation;
  uint32_t phase,magic;
};
static_assert(sizeof(Marker)==32);
constexpr uint32_t MarkerMagic=0x4D415436u;
constexpr uint32_t DepthMarkerMagic=0x44333236u;
constexpr uint64_t DepthOffset=MarkerOffset+2*sizeof(Marker);
constexpr uint64_t DepthPayload=sizeof(Marker)+uint64_t(Extent)*Extent*sizeof(uint32_t);
constexpr uint64_t ReadbackBytes=DepthOffset+2*DepthPayload;
constexpr uint64_t UploadBytes=Capacity*2*sizeof(Marker);
static_assert(RowPitch%D3D12_TEXTURE_DATA_PITCH_ALIGNMENT==0 && ImageBytes%D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT==0);

struct Slot {
  Summary summary;
  ComPtr<ID3D12Resource> readback;
  std::array<ComPtr<ID3D12Resource>,8> colors;
  std::array<ComPtr<ID3D12Resource>,2> depthOutput;
  ComPtr<ID3D12Resource> depthSource;
  std::array<DXGI_FORMAT,8> formats{};
  ID3D12GraphicsCommandList* list=nullptr;
  uint32_t count=0;
  bool contiguous=false,hasDepth=false;
  std::array<D3D12_CPU_DESCRIPTOR_HANDLE,8> handles{};
  D3D12_CPU_DESCRIPTOR_HANDLE depth{};
  uint64_t depthRevision=0;
};
std::mutex g_mutex;
std::array<Slot,Capacity> g_slots;
ComPtr<ID3D12Resource> g_markers;
ComPtr<ID3D12RootSignature> g_depthRoot;
ComPtr<ID3D12PipelineState> g_depthPso;
ComPtr<ID3D12DescriptorHeap> g_depthViews;
UINT g_depthDescriptorStride=0;
uint64_t g_frame=0;
uint32_t g_count=0;
uintptr_t g_device=0;
bool g_pendingRetire=false;

D3D12_RESOURCE_DESC buffer_desc(uint64_t bytes) {
  D3D12_RESOURCE_DESC desc{};
  desc.Dimension=D3D12_RESOURCE_DIMENSION_BUFFER;desc.Width=bytes;desc.Height=1;
  desc.DepthOrArraySize=1;desc.MipLevels=1;desc.SampleDesc.Count=1;
  desc.Layout=D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
  return desc;
}
bool buffer(ID3D12Device* device,const D3D12_RESOURCE_DESC& desc,D3D12_HEAP_TYPE type,
            D3D12_RESOURCE_STATES state,ComPtr<ID3D12Resource>& out) {
  D3D12_HEAP_PROPERTIES heap{};heap.Type=type;heap.CreationNodeMask=heap.VisibleNodeMask=1;
  return SUCCEEDED(device->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_NONE,&desc,state,nullptr,IID_PPV_ARGS(&out)));
}

// Only packed, single-plane formats whose byte layout is known. A typed copy
// may use the matching format family of a typeless texture.
uint32_t pixel_bytes(DXGI_FORMAT resource,DXGI_FORMAT view) {
  switch (view) {
    case DXGI_FORMAT_R10G10B10A2_UNORM:
      return resource==view || resource==DXGI_FORMAT_R10G10B10A2_TYPELESS?4:0;
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
      return resource==view || resource==DXGI_FORMAT_R8G8B8A8_TYPELESS?4:0;
    case DXGI_FORMAT_R16G16B16A16_FLOAT:
      return resource==view || resource==DXGI_FORMAT_R16G16B16A16_TYPELESS?8:0;
    case DXGI_FORMAT_R8_UNORM:
      return resource==view || resource==DXGI_FORMAT_R8_TYPELESS?1:0;
    default:return 0;
  }
}
uint64_t image_offset(uint32_t slot,uint32_t phase) {
  return (uint64_t(phase)*8+slot)*ImageBytes;
}
Marker marker(const Summary& row,uint32_t phase) {
  return {row.frame,row.draw_id,row.recording_generation,phase,MarkerMagic};
}
Marker depth_marker(const Summary& row,uint32_t phase) {
  return {row.frame,row.draw_id,row.recording_generation,phase,DepthMarkerMagic};
}

bool prepare_depth(ID3D12Device* device) {
  auto outputDesc=buffer_desc(DepthPayload);outputDesc.Flags=D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
  const auto allocation=device->GetResourceAllocationInfo(0,1,&outputDesc).SizeInBytes;
  if (!allocation || allocation>(DepthGpuBudget-D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT)/(2*Capacity)) return false;
  const UINT stride=device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
  if (!stride) return false;
  const D3D12_DESCRIPTOR_RANGE range{D3D12_DESCRIPTOR_RANGE_TYPE_SRV,1,0,0,0};
  D3D12_ROOT_PARAMETER parameters[3]{};
  parameters[0].ParameterType=D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;parameters[0].DescriptorTable={1,&range};
  parameters[1].ParameterType=D3D12_ROOT_PARAMETER_TYPE_UAV;parameters[1].Descriptor={0,0};
  parameters[2].ParameterType=D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;parameters[2].Constants={0,0,12};
  const D3D12_ROOT_SIGNATURE_DESC rootDesc{3,parameters,0,nullptr,D3D12_ROOT_SIGNATURE_FLAG_NONE};
  ComPtr<ID3DBlob> blob,error;
  ComPtr<ID3D12RootSignature> root;
  if (FAILED(D3D12SerializeRootSignature(&rootDesc,D3D_ROOT_SIGNATURE_VERSION_1,&blob,&error)) ||
      FAILED(device->CreateRootSignature(0,blob->GetBufferPointer(),blob->GetBufferSize(),IID_PPV_ARGS(&root)))) return false;
  D3D12_COMPUTE_PIPELINE_STATE_DESC pipeline{};pipeline.pRootSignature=root.Get();
  pipeline.CS={CVDCMaterialDepth,sizeof(CVDCMaterialDepth)};
  ComPtr<ID3D12PipelineState> pso;
  if (FAILED(device->CreateComputePipelineState(&pipeline,IID_PPV_ARGS(&pso)))) return false;
  const D3D12_DESCRIPTOR_HEAP_DESC descriptors{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,Capacity,D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE,0};
  ComPtr<ID3D12DescriptorHeap> views;
  if (FAILED(device->CreateDescriptorHeap(&descriptors,IID_PPV_ARGS(&views)))) return false;
  std::array<std::array<ComPtr<ID3D12Resource>,2>,Capacity> outputs;
  for (auto& pair:outputs) for (auto& output:pair) {
    if (!buffer(device,outputDesc,D3D12_HEAP_TYPE_DEFAULT,D3D12_RESOURCE_STATE_COMMON,output)) return false;
  }
  g_depthRoot=std::move(root);g_depthPso=std::move(pso);g_depthViews=std::move(views);g_depthDescriptorStride=stride;
  for (uint32_t i=0;i<Capacity;++i) g_slots[i].depthOutput=std::move(outputs[i]);
  return true;
}

DepthStatus depth_status(const Request& request,const renderer_id_probe::Targets& current) {
  if (!request.has_depth) return DepthStatus::NoDepth;
  const auto& expected=request.targets;
  if (!expected.boundDepth.live() || !current.boundDepth.live() || !expected.depthRevision ||
      expected.depthRevision!=current.depthRevision || expected.boundDepth.view.resource!=current.boundDepth.view.resource)
    return DepthStatus::DescriptorUnknown;
  if (!request.depth_state_known) return DepthStatus::StateUnknown;
  const auto& view=current.boundDepth.view.desc;
  const bool stencil=view.Format==DXGI_FORMAT_D24_UNORM_S8_UINT || view.Format==DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
  const bool readOnly=(view.Flags&D3D12_DSV_FLAG_READ_ONLY_DEPTH) && (!stencil || (view.Flags&D3D12_DSV_FLAG_READ_ONLY_STENCIL));
  constexpr auto readStates=D3D12_RESOURCE_STATE_DEPTH_READ|D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE|
      D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE|D3D12_RESOURCE_STATE_COPY_SOURCE;
  if (readOnly && (request.depth_state&D3D12_RESOURCE_STATE_DEPTH_READ) && !(request.depth_state&~readStates))
    return DepthStatus::ReadOnlyObserved;
  return DepthStatus::OtherObservedState;
}

DepthRoiStatus validate_depth_roi(const Request& request,const renderer_id_probe::Targets& current) {
  if (!request.depth_roi_requested) return DepthRoiStatus::NotRequested;
  if (!g_depthRoot || !g_depthPso || !g_depthViews || !g_depthDescriptorStride) return DepthRoiStatus::Budget;
  const auto& bindings=request.depth_bindings;
  if (!bindings.heaps || !bindings.compute_root || !bindings.compute_table || !bindings.pipeline || !bindings.restore)
    return DepthRoiStatus::RestoreUnknown;
  if (!request.has_depth || !request.targets.boundDepth.live() || !current.boundDepth.live() ||
      !request.targets.depthRevision || !current.depth.resource_id) return DepthRoiStatus::BindingUnknown;
  if (request.targets.depthRevision!=current.depthRevision || request.targets.depth.resource_id!=current.depth.resource_id ||
      request.targets.boundDepth.view.resource!=current.boundDepth.view.resource) return DepthRoiStatus::DescriptorChanged;
  constexpr auto required=D3D12_RESOURCE_STATE_DEPTH_READ|D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
  constexpr auto allowed=required|D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
  if (!request.depth_state_known || (request.depth_state&required)!=required || (request.depth_state&~allowed))
    return DepthRoiStatus::StateUnknown;
  const auto& view=current.boundDepth.view.desc;
  const auto desc=current.boundDepth.view.resource->GetDesc();
  if (view.Format!=DXGI_FORMAT_D32_FLOAT || view.ViewDimension!=D3D12_DSV_DIMENSION_TEXTURE2D ||
      view.Flags!=D3D12_DSV_FLAG_READ_ONLY_DEPTH || view.Texture2D.MipSlice!=0 ||
      desc.Format!=DXGI_FORMAT_R32_TYPELESS || desc.Dimension!=D3D12_RESOURCE_DIMENSION_TEXTURE2D ||
      desc.MipLevels!=1 || desc.DepthOrArraySize!=1 || desc.SampleDesc.Count!=1 ||
      !(desc.Flags&D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL) || (desc.Flags&D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE) ||
      uint64_t(request.left)+request.width>desc.Width || request.top+request.height>desc.Height)
    return DepthRoiStatus::UnsupportedView;
  return DepthRoiStatus::BeforeRecorded;
}

DepthRoiStatus bind_depth_roi(ID3D12GraphicsCommandList* list,Slot& slot,uint32_t index,const Request& request,
                             const renderer_id_probe::Targets& current) {
  const auto status=validate_depth_roi(request,current);
  if (status!=DepthRoiStatus::BeforeRecorded) return status;
  ComPtr<ID3D12Device> device;
  if (FAILED(list->GetDevice(IID_PPV_ARGS(&device))) || renderer_id_probe::device_identity(device.Get())!=g_device)
    return DepthRoiStatus::BindingUnknown;
  D3D12_FEATURE_DATA_FORMAT_SUPPORT support{DXGI_FORMAT_R32_FLOAT};
  if (FAILED(device->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT,&support,sizeof(support))) ||
      !(support.Support1&D3D12_FORMAT_SUPPORT1_SHADER_LOAD)) return DepthRoiStatus::UnsupportedView;
  auto handle=g_depthViews->GetCPUDescriptorHandleForHeapStart();handle.ptr+=SIZE_T(index)*g_depthDescriptorStride;
  D3D12_SHADER_RESOURCE_VIEW_DESC view{};view.Format=DXGI_FORMAT_R32_FLOAT;view.ViewDimension=D3D12_SRV_DIMENSION_TEXTURE2D;
  view.Shader4ComponentMapping=D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;view.Texture2D.MipLevels=1;
  slot.depthSource=current.boundDepth.view.resource;
  slot.summary.depth_roi_resource_id=current.depth.resource_id;slot.summary.depth_roi_revision=current.depthRevision;
  device->CreateShaderResourceView(slot.depthSource.Get(),&view,handle);
  return DepthRoiStatus::BeforeRecorded;
}

void record_depth(ID3D12GraphicsCommandList* list,Slot& slot,uint32_t index,uint32_t phase,
                  const DepthBindings& bindings,BarrierFn barrier) {
  // The caller supplies raw setters: the host's tracked game bindings do not
  // observe the private compute pipeline, and are restored on every exit.
  struct Restore {
    ID3D12GraphicsCommandList* list;
    const DepthBindings& bindings;
    ~Restore() { bindings.restore(list,bindings.context); }
  } restore{list,bindings};
  ID3D12DescriptorHeap* heap=g_depthViews.Get();
  bindings.compute_root(list,g_depthRoot.Get());bindings.heaps(list,1,&heap);
  auto table=heap->GetGPUDescriptorHandleForHeapStart();table.ptr+=uint64_t(index)*g_depthDescriptorStride;
  bindings.compute_table(list,0,table);bindings.pipeline(list,g_depthPso.Get());
  const auto& row=slot.summary;
  const auto m=depth_marker(row,phase);
  const uint32_t constants[12]={uint32_t(m.frame),uint32_t(m.frame>>32),uint32_t(m.draw),uint32_t(m.draw>>32),
      uint32_t(m.generation),uint32_t(m.generation>>32),m.phase,m.magic,row.left,row.top,row.width,row.height};
  auto* output=slot.depthOutput[phase].Get();
  list->SetComputeRootUnorderedAccessView(1,output->GetGPUVirtualAddress());
  list->SetComputeRoot32BitConstants(2,12,constants,0);
  list->Dispatch((row.width+7)/8,(row.height+7)/8,1);
  D3D12_RESOURCE_BARRIER order{};order.Type=D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
  order.Transition={output,0,D3D12_RESOURCE_STATE_UNORDERED_ACCESS,D3D12_RESOURCE_STATE_COPY_SOURCE};
  barrier(list,1,&order);
  list->CopyBufferRegion(slot.readback.Get(),DepthOffset+phase*DepthPayload,output,0,DepthPayload);
}

Status validate(ID3D12GraphicsCommandList* list,const Request& request,BarrierFn barrier,
                renderer_id_probe::Targets& current,std::array<uint32_t,8>& bytes) {
  if (!list || !barrier || !request.safe_recording || !request.frame || !request.draw_id ||
      !request.recording_generation || !request.width || !request.height || request.width>Extent || request.height>Extent ||
      request.left>UINT32_MAX-request.width || request.top>UINT32_MAX-request.height ||
      list->GetType()!=D3D12_COMMAND_LIST_TYPE_DIRECT) return Status::InvalidRequest;
  const auto& expected=request.targets;
  if (expected.kind!=1 || !expected.rangeKnown || !expected.count || expected.count>8 ||
      !request.target_mask || (request.target_mask&~((1u<<expected.count)-1)) ||
      expected.hasDepth!=request.has_depth) return Status::BindingUnknown;
  if ((request.target_mask&request.render_target_state_mask)!=request.target_mask) return Status::StateUnknown;
  ComPtr<ID3D12Device> device;
  if (FAILED(list->GetDevice(IID_PPV_ARGS(&device))) || renderer_id_probe::device_identity(device.Get())!=g_device)
    return Status::BindingUnknown;
  current=renderer_id_probe::targets(list,expected.count,request.colors.data(),request.contiguous,
      request.has_depth?&request.depth:nullptr);
  if ((request.target_mask&expected.knownMask)!=request.target_mask) return Status::BindingUnknown;
  for (uint32_t i=0;i<expected.count;++i) {
    if (!(request.target_mask&(1u<<i))) continue;
    const auto& frozen=expected.boundColors[i];
    const auto& actual=current.boundColors[i];
    if (!frozen.live() || !actual.live() || !expected.colorRevision[i] ||
        expected.colorRevision[i]!=current.colorRevision[i] || frozen.resource!=actual.resource ||
        current.color[i].resource_id!=expected.color[i].resource_id) return Status::DescriptorChanged;
    if (request.has_depth && current.boundDepth.live() && actual.resource==current.boundDepth.view.resource)
      return Status::UnsupportedView;
    for (uint32_t prior=0;prior<i;++prior) {
      if ((request.target_mask&(1u<<prior)) && actual.resource==current.boundColors[prior].resource)
        return Status::UnsupportedView;
    }
    const auto& view=current.color[i];
    const auto desc=actual.resource->GetDesc();
    if (view.dimension!=D3D12_RTV_DIMENSION_TEXTURE2D || view.mip!=0 || view.first_slice!=0 || view.slices!=1 ||
        view.plane!=0 || view.samples!=1 || desc.Dimension!=D3D12_RESOURCE_DIMENSION_TEXTURE2D ||
        desc.DepthOrArraySize!=1 || !desc.MipLevels || desc.SampleDesc.Count!=1 ||
        !(desc.Flags&D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET) ||
        uint64_t(request.left)+request.width>desc.Width || request.top+request.height>desc.Height)
      return Status::UnsupportedView;
    bytes[i]=pixel_bytes(desc.Format,DXGI_FORMAT(view.format));
    if (!bytes[i]) return Status::UnsupportedView;
  }
  return Status::BeforeRecorded;
}

void record(ID3D12GraphicsCommandList* list,Slot& slot,uint32_t index,uint32_t phase,BarrierFn barrier) {
  const auto& row=slot.summary;
  std::array<D3D12_RESOURCE_BARRIER,8> barriers{};
  UINT count=0;
  for (uint32_t i=0;i<slot.count;++i) {
    if (!(row.target_mask&(1u<<i))) continue;
    auto& transition=barriers[count++];transition.Type=D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    transition.Transition={slot.colors[i].Get(),0,D3D12_RESOURCE_STATE_RENDER_TARGET,D3D12_RESOURCE_STATE_COPY_SOURCE};
  }
  barrier(list,count,barriers.data());
  const D3D12_BOX box{row.left,row.top,0,row.left+row.width,row.top+row.height,1};
  for (uint32_t i=0;i<slot.count;++i) {
    if (!(row.target_mask&(1u<<i))) continue;
    D3D12_TEXTURE_COPY_LOCATION dst{slot.readback.Get(),D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT};
    dst.PlacedFootprint={image_offset(i,phase),{slot.formats[i],row.width,row.height,1,RowPitch}};
    D3D12_TEXTURE_COPY_LOCATION src{slot.colors[i].Get(),D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
    src.SubresourceIndex=0;
    list->CopyTextureRegion(&dst,0,0,0,&src,&box);
  }
  for (UINT i=0;i<count;++i) std::swap(barriers[i].Transition.StateBefore,barriers[i].Transition.StateAfter);
  barrier(list,count,barriers.data());
  list->CopyBufferRegion(slot.readback.Get(),MarkerOffset+phase*sizeof(Marker),g_markers.Get(),
      (uint64_t(index)*2+phase)*sizeof(Marker),sizeof(Marker));
}

bool same_recording(const Slot& slot,ID3D12GraphicsCommandList* list,const Request& request) {
  const auto& row=slot.summary;
  if (list!=slot.list || row.frame!=request.frame || row.draw_id!=request.draw_id ||
      row.recording_generation!=request.recording_generation || row.left!=request.left || row.top!=request.top ||
      row.width!=request.width || row.height!=request.height || row.target_mask!=request.target_mask ||
      slot.count!=request.targets.count || slot.contiguous!=request.contiguous || slot.hasDepth!=request.has_depth ||
      (slot.hasDepth && slot.depth.ptr!=request.depth.ptr)) return false;
  const uint32_t handles=slot.contiguous?1:slot.count;
  for (uint32_t i=0;i<handles;++i) if (slot.handles[i].ptr!=request.colors[i].ptr) return false;
  return true;
}

void compare(Summary& row,const uint8_t* data) {
  for (uint32_t i=0;i<8;++i) {
    if (!(row.target_mask&(1u<<i))) continue;
    auto& target=row.targets[i];
    target.compared_pixels=row.width*row.height;
    for (uint32_t y=0;y<row.height;++y) for (uint32_t x=0;x<row.width;++x) {
      const auto offset=uint64_t(y)*RowPitch+x*target.bytes_per_pixel;
      const auto* pre=data+image_offset(i,0)+offset;
      const auto* post=data+image_offset(i,1)+offset;
      if (std::memcmp(pre,post,target.bytes_per_pixel)) {
        ++target.bitwise_changed_pixels;row.changed_union_rows[y]|=uint64_t(1)<<x;
      }
      if (target.format!=DXGI_FORMAT_R16G16B16A16_FLOAT) continue;
      bool finite=true,different=false;
      for (uint32_t c=0;c<3;++c) {
        uint16_t a,b;std::memcpy(&a,pre+c*2,2);std::memcpy(&b,post+c*2,2);
        finite=finite && (a&0x7c00)!=0x7c00 && (b&0x7c00)!=0x7c00;
        different=different || (a!=b && ((a|b)&0x7fff));
      }
      if (!finite) ++target.nonfinite_half_rgb_pixels;
      else {
        ++target.finite_half_rgb_pixels;
        if (different) {
          ++target.finite_half_rgb_changed_pixels;
          if (!i) row.target0_finite_rgb_delta_rows[y]|=uint64_t(1)<<x;
        }
      }
    }
  }
  for (const auto bits:row.changed_union_rows) row.changed_union_pixels+=std::popcount(bits);
}

void compare_depth(Summary& row,const uint8_t* data) {
  for (uint32_t phase=0;phase<2;++phase) {
    const auto expected=depth_marker(row,phase);
    if (std::memcmp(data+DepthOffset+phase*DepthPayload,&expected,sizeof(expected))) {
      row.depth_roi_status=DepthRoiStatus::MarkerFailed;return;
    }
  }
  const auto* pre=data+DepthOffset+sizeof(Marker);
  const auto* post=data+DepthOffset+DepthPayload+sizeof(Marker);
  row.depth_roi_compared_pixels=row.width*row.height;
  for (uint32_t y=0;y<row.height;++y) {
    const uint32_t offset=y*Extent;
    std::memcpy(row.depth_pre_bits.data()+offset,pre+uint64_t(offset)*4,row.width*4);
    std::memcpy(row.depth_post_bits.data()+offset,post+uint64_t(offset)*4,row.width*4);
    for (uint32_t x=0;x<row.width;++x) if (row.depth_pre_bits[offset+x]!=row.depth_post_bits[offset+x]) {
      ++row.depth_roi_changed_pixels;row.depth_roi_changed_rows[y]|=uint64_t(1)<<x;
    }
  }
  row.depth_roi_status=DepthRoiStatus::Completed;
}
} // namespace

bool prepare(ID3D12Device* device,uint64_t frame) noexcept {
  std::lock_guard lock(g_mutex);
  if (!device || !frame || g_frame || g_markers || g_pendingRetire) return false;
  const auto identity=renderer_id_probe::device_identity(device);
  if (!identity) return false;
  const auto rbDesc=buffer_desc(ReadbackBytes),uploadDesc=buffer_desc(UploadBytes);
  const auto rbBytes=device->GetResourceAllocationInfo(0,1,&rbDesc).SizeInBytes;
  const auto uploadBytes=device->GetResourceAllocationInfo(0,1,&uploadDesc).SizeInBytes;
  if (!rbBytes || !uploadBytes || uploadBytes>GpuBudget || rbBytes>(GpuBudget-uploadBytes)/Capacity) return false;
  ComPtr<ID3D12Resource> upload;
  std::array<ComPtr<ID3D12Resource>,Capacity> readbacks;
  if (!buffer(device,uploadDesc,D3D12_HEAP_TYPE_UPLOAD,D3D12_RESOURCE_STATE_GENERIC_READ,upload)) return false;
  for (auto& rb:readbacks) {
    // Each readback is a new committed, zero-initialized allocation. Its
    // marker area is written only by GPU copies from the paired recording.
    if (!buffer(device,rbDesc,D3D12_HEAP_TYPE_READBACK,D3D12_RESOURCE_STATE_COPY_DEST,rb)) return false;
  }
  g_markers=std::move(upload);
  for (uint32_t i=0;i<Capacity;++i) g_slots[i].readback=std::move(readbacks[i]);
  // Optional depth only. Its independent allocation/pipeline failure keeps
  // every color probe available and yields an explicit depth budget status.
  prepare_depth(device);
  g_device=identity;g_frame=frame;g_count=0;
  return true;
}

BeginResult before(ID3D12GraphicsCommandList* list,const Request& request,BarrierFn barrier) noexcept {
  std::lock_guard lock(g_mutex);
  if (!g_markers || g_count>=Capacity) return {UINT32_MAX,Status::Budget};
  if (request.frame!=g_frame) return {UINT32_MAX,Status::InvalidRequest};
  for (uint32_t i=0;i<g_count;++i) {
    if (g_slots[i].summary.draw_id==request.draw_id) return {UINT32_MAX,Status::InvalidRequest};
  }
  renderer_id_probe::Targets current;
  std::array<uint32_t,8> bytes{};
  const auto valid=validate(list,request,barrier,current,bytes);
  if (valid!=Status::BeforeRecorded) return {UINT32_MAX,valid};
  auto& slot=g_slots[g_count];auto& row=slot.summary;
  row.frame=request.frame;row.draw_id=request.draw_id;row.recording_generation=request.recording_generation;
  row.left=request.left;row.top=request.top;row.width=request.width;row.height=request.height;row.target_mask=request.target_mask;
  const Marker markers[2]={marker(row,0),marker(row,1)};
  const size_t markerStart=size_t(g_count)*sizeof(markers);
  void* data=nullptr;const D3D12_RANGE noRead{0,0},written{markerStart,markerStart+sizeof(markers)};
  if (FAILED(g_markers->Map(0,&noRead,&data)) || !data) return {UINT32_MAX,Status::ReadbackFailed};
  std::memcpy(static_cast<uint8_t*>(data)+markerStart,markers,sizeof(markers));g_markers->Unmap(0,&written);
  for (uint32_t i=0;i<current.count;++i) {
    if (!(row.target_mask&(1u<<i))) continue;
    slot.colors[i]=current.boundColors[i].resource;slot.formats[i]=DXGI_FORMAT(current.color[i].format);
    auto& target=row.targets[i];target.resource_id=current.color[i].resource_id;target.revision=current.colorRevision[i];
    target.format=current.color[i].format;target.bytes_per_pixel=bytes[i];
  }
  row.depth_before=depth_status(request,current);row.depth_before_state=request.depth_state_known?request.depth_state:0;
  slot.list=list;slot.count=current.count;slot.contiguous=request.contiguous;slot.hasDepth=request.has_depth;
  slot.handles=request.colors;slot.depth=request.depth;slot.depthRevision=current.depthRevision;
  const auto index=g_count++;
  record(list,slot,index,0,barrier);row.status=Status::BeforeRecorded;
  row.depth_roi_status=bind_depth_roi(list,slot,index,request,current);
  if (row.depth_roi_status==DepthRoiStatus::BeforeRecorded) record_depth(list,slot,index,0,request.depth_bindings,barrier);
  return {index,row.status};
}

Status after(ID3D12GraphicsCommandList* list,uint32_t index,const Request& request,BarrierFn barrier) noexcept {
  std::lock_guard lock(g_mutex);
  if (index>=g_count || request.frame!=g_frame) return Status::InvalidRequest;
  auto& slot=g_slots[index];auto& row=slot.summary;
  if (row.status!=Status::BeforeRecorded) return Status::InvalidRequest;
  if (!same_recording(slot,list,request)) return row.status=Status::BindingUnknown;
  renderer_id_probe::Targets current;std::array<uint32_t,8> bytes{};
  const auto valid=validate(list,request,barrier,current,bytes);
  if (valid!=Status::BeforeRecorded) return row.status=valid;
  if (slot.depthRevision && slot.depthRevision!=current.depthRevision) return row.status=Status::DescriptorChanged;
  for (uint32_t i=0;i<slot.count;++i) {
    if (!(row.target_mask&(1u<<i))) continue;
    const auto& target=row.targets[i];
    if (slot.colors[i].Get()!=current.boundColors[i].resource || target.revision!=current.colorRevision[i] ||
        target.resource_id!=current.color[i].resource_id || target.format!=current.color[i].format ||
        target.bytes_per_pixel!=bytes[i]) return row.status=Status::DescriptorChanged;
  }
  row.depth_after=depth_status(request,current);row.depth_after_state=request.depth_state_known?request.depth_state:0;
  record(list,slot,index,1,barrier);row.status=Status::BothRecorded;
  if (row.depth_roi_status==DepthRoiStatus::BeforeRecorded) {
    const auto depthStatus=validate_depth_roi(request,current);
    if (depthStatus!=DepthRoiStatus::BeforeRecorded) row.depth_roi_status=depthStatus==DepthRoiStatus::NotRequested?
        DepthRoiStatus::RestoreUnknown:depthStatus;
    else if (slot.depthSource.Get()!=current.boundDepth.view.resource || row.depth_roi_revision!=current.depthRevision ||
        row.depth_roi_resource_id!=current.depth.resource_id) row.depth_roi_status=DepthRoiStatus::DescriptorChanged;
    else {
      record_depth(list,slot,index,1,request.depth_bindings,barrier);
      row.depth_roi_status=DepthRoiStatus::BothRecorded;
    }
  }
  return row.status;
}

uint32_t snapshot(uint64_t frame,uint64_t completed_frame,std::span<Summary> out) noexcept {
  std::lock_guard lock(g_mutex);
  if (!frame || frame!=g_frame || out.size()<g_count) return 0;
  for (uint32_t i=0;i<g_count;++i) {
    const auto& slot=g_slots[i];auto& row=out[i];row=slot.summary;
    if (row.status!=Status::BothRecorded) continue;
    if (completed_frame<frame || completed_frame==UINT64_MAX) {
      row.status=Status::FencePending;
      if (row.depth_roi_status==DepthRoiStatus::BothRecorded) row.depth_roi_status=DepthRoiStatus::FencePending;
      continue;
    }
    void* data=nullptr;const D3D12_RANGE range{0,SIZE_T(ReadbackBytes)},noWrite{0,0};
    if (FAILED(slot.readback->Map(0,&range,&data)) || !data) {
      row.status=Status::ReadbackFailed;
      if (row.depth_roi_status==DepthRoiStatus::BothRecorded) row.depth_roi_status=DepthRoiStatus::ReadbackFailed;
      continue;
    }
    const auto* bytes=static_cast<const uint8_t*>(data);
    const Marker markers[2]={marker(row,0),marker(row,1)};
    if (std::memcmp(bytes+MarkerOffset,markers,sizeof(markers))) row.status=Status::MarkerFailed;
    else { compare(row,bytes);row.status=Status::Completed; }
    if (row.depth_roi_status==DepthRoiStatus::BothRecorded) compare_depth(row,bytes);
    slot.readback->Unmap(0,&noWrite);
  }
  return g_count;
}

void cancel(RetireFn retire) noexcept {
  std::lock_guard lock(g_mutex);
  if (!retire) return;
  bool pending=false;
  const auto release=[retire,&pending](auto& resource) {
    if (resource) {
      // The reference is transferred only after successful enqueue. If queue
      // allocation fails, retain it and retry at the next cancellation.
      try { retire(resource.Get());resource.Detach(); }
      catch (...) { pending=true; }
    }
  };
  for (auto& slot:g_slots) {
    release(slot.readback);
    for (auto& color:slot.colors) release(color);
    for (auto& output:slot.depthOutput) release(output);
    release(slot.depthSource);
  }
  release(g_markers);
  release(g_depthRoot);release(g_depthPso);release(g_depthViews);g_depthDescriptorStride=0;
  if (!pending) for (auto& slot:g_slots) slot={};
  g_pendingRetire=pending;g_frame=0;g_device=0;g_count=0;
}
} // namespace core::material_probe

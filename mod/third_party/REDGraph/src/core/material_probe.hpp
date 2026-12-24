#pragma once

#include "renderer_id_probe.hpp"

#include <array>
#include <span>

namespace core::material_probe {

inline constexpr uint32_t Capacity=4, Extent=64;
enum class Status : uint32_t {
  NotAttempted, BeforeRecorded, BothRecorded, Completed, Budget, InvalidRequest,
  BindingUnknown, DescriptorChanged, StateUnknown, UnsupportedView, ReadbackFailed, MarkerFailed,
  FencePending
};
enum class DepthStatus : uint32_t {
  NoDepth, DescriptorUnknown, StateUnknown, ReadOnlyObserved, OtherObservedState
};
enum class DepthRoiStatus : uint32_t {
  NotRequested, BeforeRecorded, BothRecorded, Completed, Budget, BindingUnknown,
  DescriptorChanged, StateUnknown, UnsupportedView, RestoreUnknown, ReadbackFailed, MarkerFailed, FencePending
};
using RestoreFn=void(*)(ID3D12GraphicsCommandList*,void*) noexcept;
struct DepthBindings {
  void (STDMETHODCALLTYPE* heaps)(ID3D12GraphicsCommandList*,UINT,ID3D12DescriptorHeap* const*)=nullptr;
  void (STDMETHODCALLTYPE* compute_root)(ID3D12GraphicsCommandList*,ID3D12RootSignature*)=nullptr;
  void (STDMETHODCALLTYPE* compute_table)(ID3D12GraphicsCommandList*,UINT,D3D12_GPU_DESCRIPTOR_HANDLE)=nullptr;
  void (STDMETHODCALLTYPE* pipeline)(ID3D12GraphicsCommandList*,ID3D12PipelineState*)=nullptr;
  RestoreFn restore=nullptr;
  void* context=nullptr;
};

// The caller verifies the exact recording and graph member, absence of render
// pass/predication/queries and observed state of each selected RTV. No state is
// inferred by the probe from a descriptor or resource description.
struct Request {
  uint64_t frame=0, draw_id=0, recording_generation=0;
  uint32_t left=0, top=0, width=0, height=0;
  uint32_t target_mask=0, render_target_state_mask=0;
  bool safe_recording=false, contiguous=false, has_depth=false, depth_state_known=false;
  D3D12_RESOURCE_STATES depth_state=D3D12_RESOURCE_STATE_COMMON;
  std::array<D3D12_CPU_DESCRIPTOR_HANDLE,8> colors{};
  D3D12_CPU_DESCRIPTOR_HANDLE depth{};
  renderer_id_probe::Targets targets;
  bool depth_roi_requested=false;
  DepthBindings depth_bindings;
};
struct BeginResult {
  uint32_t index=UINT32_MAX;
  Status status=Status::NotAttempted;
};
struct TargetSummary {
  uint64_t resource_id=0, revision=0;
  uint32_t format=0, bytes_per_pixel=0, compared_pixels=0, bitwise_changed_pixels=0;
  uint32_t finite_half_rgb_pixels=0, finite_half_rgb_changed_pixels=0, nonfinite_half_rgb_pixels=0;
};
struct Summary {
  uint64_t frame=0, draw_id=0, recording_generation=0;
  uint32_t left=0, top=0, width=0, height=0, target_mask=0, changed_union_pixels=0;
  Status status=Status::NotAttempted;
  DepthStatus depth_before=DepthStatus::NoDepth, depth_after=DepthStatus::NoDepth;
  uint32_t depth_before_state=0, depth_after_state=0;
  std::array<TargetSummary,8> targets;
  std::array<uint64_t,Extent> changed_union_rows{}, target0_finite_rgb_delta_rows{};
  DepthRoiStatus depth_roi_status=DepthRoiStatus::NotRequested;
  uint64_t depth_roi_resource_id=0,depth_roi_revision=0;
  uint32_t depth_roi_compared_pixels=0,depth_roi_changed_pixels=0;
  std::array<uint32_t,Extent*Extent> depth_pre_bits{},depth_post_bits{};
  std::array<uint64_t,Extent> depth_roi_changed_rows{};
};
using BarrierFn=void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*,UINT,const D3D12_RESOURCE_BARRIER*);
using RetireFn=void(*)(void*);

// All resources are allocated before recording. The probe temporarily changes
// selected color resources from RENDER_TARGET to COPY_SOURCE and back. OM,
// depth/stencil are untouched. The optional D32 read uses an exact read-only
// DSV resource already in NPSR, a private SRV and the caller's guaranteed
// native compute/graphics binding restoration. No depth barrier is issued.
bool prepare(ID3D12Device* device,uint64_t frame) noexcept;
BeginResult before(ID3D12GraphicsCommandList* list,const Request& request,BarrierFn barrier) noexcept;
Status after(ID3D12GraphicsCommandList* list,uint32_t index,const Request& request,BarrierFn barrier) noexcept;
// The caller only publishes completed summaries for verified graph members.
uint32_t snapshot(uint64_t frame,uint64_t completed_frame,std::span<Summary> out) noexcept;
// Retire all private allocations and source pins through the host's fence path.
void cancel(RetireFn retire) noexcept;

} // namespace core::material_probe

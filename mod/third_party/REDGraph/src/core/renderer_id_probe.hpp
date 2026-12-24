#pragma once

#include "instance_mask.hpp"

#include <array>
#include <atomic>
#include <memory>
#include <wrl/client.h>

namespace core::renderer_id_probe {
struct DepthView {
  ID3D12Resource* resource = nullptr;
  D3D12_DEPTH_STENCIL_VIEW_DESC desc{};
};
struct BoundDepth {
  DepthView view;
  std::shared_ptr<std::atomic<bool>> lifetime;
  bool live() const { return view.resource && lifetime && lifetime->load(std::memory_order_acquire); }
};
struct BoundColor {
  ID3D12Resource* resource = nullptr;
  std::shared_ptr<std::atomic<bool>> lifetime;
  bool live() const { return resource && lifetime && lifetime->load(std::memory_order_acquire); }
};
struct Targets {
  uint32_t kind = 0, count = 0, knownMask = 0, heapMask = 0;
  bool hasDepth = false, depthHeapKnown = false, rangeKnown = true;
  std::array<rg_renderer_probe_view, 8> color{};
  rg_renderer_probe_view depth{};
  std::array<uint64_t,8> colorRevision{};
  uint64_t depthRevision = 0;
  BoundDepth boundDepth;
  BoundColor boundColor0;
  std::array<BoundColor,8> boundColors;
};

// QueryInterface returns an owning reference to the base interface for a
// Streamline proxy, or E_NOINTERFACE for a regular D3D12 object.
inline constexpr GUID StreamlineBaseInterface{0xadec44e2,0x61f0,0x45c3,{0xad,0x9f,0x1b,0x37,0x37,0x92,0x84,0xff}};
void register_heap(ID3D12Device* device, ID3D12DescriptorHeap* heap) noexcept;
void device_hooks_ready(bool early) noexcept;
void device_hooks_failed() noexcept;
void srv_device_observation_failed() noexcept;
void device_dispatch_status(uint32_t status) noexcept;
rg_renderer_id_descriptor_stats descriptor_stats() noexcept;
uintptr_t device_identity(ID3D12Device* device) noexcept;
Microsoft::WRL::ComPtr<ID3D12Device> command_device(ID3D12GraphicsCommandList* list);
uintptr_t srv_device_identity(ID3D12Device* device) noexcept;
uint64_t resource_identity(ID3D12Resource* resource) noexcept;
void describe(ID3D12Device* device, ID3D12Resource* resource, const D3D12_RENDER_TARGET_VIEW_DESC* view,
              D3D12_CPU_DESCRIPTOR_HANDLE handle) noexcept;
void describe(ID3D12Device* device, ID3D12Resource* resource, const D3D12_DEPTH_STENCIL_VIEW_DESC* view,
              D3D12_CPU_DESCRIPTOR_HANDLE handle) noexcept;
void copy(uintptr_t device, D3D12_DESCRIPTOR_HEAP_TYPE type, SIZE_T dst, SIZE_T src) noexcept;
struct NoiseView {
  ID3D12Resource* resource = nullptr;
  uint64_t resourceId = 0,revision = 0;
  D3D12_SHADER_RESOURCE_VIEW_DESC desc{};
  std::shared_ptr<std::atomic<bool>> lifetime;
  uint64_t sourceRevision = 0;
  bool copyObserved = false, shaderVisible = false;
  bool live() const { return resource && resourceId && lifetime && lifetime->load(std::memory_order_acquire); }
};
enum class NoiseLookupStatus : uint8_t {
  Ready, DeviceUnknown, HeapUnknown, SlotUnobserved, ViewRejected, CopySourceUnknown,
  ResourceDead, RegistryLimit, IdentityFailed
};
enum class SrvHeapOrigin : uint32_t { Creation, EnginePool, BoundHeap };
struct SrvHeapObservation {
  std::shared_ptr<std::atomic<bool>> lifetime;
  NoiseLookupStatus status=NoiseLookupStatus::HeapUnknown;
  uintptr_t device=0, identity=0;
  SIZE_T start=0;
  UINT stride=0;
  bool ready() const { return status==NoiseLookupStatus::Ready && lifetime && lifetime->load(std::memory_order_acquire); }
};
SrvHeapObservation observe_srv_heap(ID3D12Device* device, ID3D12DescriptorHeap* heap, SrvHeapOrigin origin) noexcept;
void srv_engine_layout_verified(bool verified) noexcept;
void srv_engine_pool_status(uint32_t pool,uint32_t status) noexcept;
int32_t srv_registry_diagnostics(rg_srv_registry_stats* stats) noexcept;
int32_t srv_registry_diagnostics_v2(rg_srv_registry_stats_v2* stats) noexcept;
bool srv_shared_slots_observed() noexcept;
// Cheap current-range filter for a possible verified engine destination.
// A true result still requires the separate native payload proof.
bool srv_destination_conflict(const SrvHeapObservation& expected,SIZE_T first,UINT count) noexcept;
uint64_t srv_provenance_epoch() noexcept;
void describe_noise(ID3D12Device* device,ID3D12Resource* resource,const D3D12_SHADER_RESOURCE_VIEW_DESC* view,
                    D3D12_CPU_DESCRIPTOR_HANDLE handle,const SrvHeapObservation* verifiedDestination=nullptr) noexcept;
void forget_noise(ID3D12Device* device,D3D12_CPU_DESCRIPTOR_HANDLE handle) noexcept;
void copy_noise(ID3D12Device* device,UINT nd,const D3D12_CPU_DESCRIPTOR_HANDLE* dst,const UINT* dn,
                UINT ns,const D3D12_CPU_DESCRIPTOR_HANDLE* src,const UINT* sn,const SrvHeapObservation* verifiedDestination=nullptr) noexcept;
NoiseView noise_view(ID3D12Device* device,D3D12_CPU_DESCRIPTOR_HANDLE handle,
                     NoiseLookupStatus* status = nullptr,ID3D12DescriptorHeap* boundHeap = nullptr) noexcept;
// Exact explicitly created Texture2D/Texture2DArray SRV, with the same slot and
// source lifetime checks. A caller must still prove its binding and read state.
NoiseView material_view(ID3D12Device* device,D3D12_CPU_DESCRIPTOR_HANDLE handle,
                        NoiseLookupStatus* status = nullptr,ID3D12DescriptorHeap* boundHeap = nullptr) noexcept;
// Dedicated depth pool. A t0 proof always needs the exact bound graphics heap;
// an unbound CPU handle is insufficient even when currently unique.
NoiseView depth_srv_view(ID3D12Device* device,D3D12_CPU_DESCRIPTOR_HANDLE handle,
                         ID3D12DescriptorHeap* boundHeap,NoiseLookupStatus* status = nullptr) noexcept;
// For the engine's live, bound view. Only explicitly described DSVs qualify.
BoundDepth depth_view(ID3D12GraphicsCommandList* list, D3D12_CPU_DESCRIPTOR_HANDLE handle) noexcept;
Targets targets(ID3D12GraphicsCommandList* list, UINT count, const D3D12_CPU_DESCRIPTOR_HANDLE* color,
                BOOL contiguous, const D3D12_CPU_DESCRIPTOR_HANDLE* depth) noexcept;
Targets targets(ID3D12GraphicsCommandList* list, UINT count, const D3D12_RENDER_PASS_RENDER_TARGET_DESC* color,
                const D3D12_RENDER_PASS_DEPTH_STENCIL_DESC* depth) noexcept;
void clear_descriptors() noexcept;

void arm(uint64_t frame) noexcept;
void cancel() noexcept;
bool active(uint64_t frame = 0) noexcept;
uint64_t current_frame() noexcept;
void graph(uint64_t frame, uint64_t signature, std::span<const instance_mask::DepthTraceGraphNode> nodes) noexcept;
bool unique_node(uint64_t frame, const void* node, const char* name);
void draw(uint64_t frame, const void* node, rg_renderer_probe_draw row) noexcept;
int32_t snapshot(uint64_t frame, rg_renderer_probe_info* info, rg_renderer_probe_draw* rows, uint32_t capacity);

enum class MeshEvent { Setup, Constructor, RegisteredOwner };
void mesh_event(uint64_t mesh, MeshEvent event) noexcept;
} // namespace core::renderer_id_probe

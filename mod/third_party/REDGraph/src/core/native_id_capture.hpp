#pragma once

#include "rg_host.h"
#include "core/native_id_shader.hpp"

#include <d3d12.h>
#include <array>
#include <memory>
#include <span>

namespace core::native_id_capture {

inline constexpr UINT LabelSlot = 15;
struct Pipeline;
using PipelinePtr = std::shared_ptr<Pipeline>;
using Labels = std::span<const rg_mask_target>;

struct VariantIdentity {
  uint64_t pipelineId = 0;
  uint32_t shaderMask = 0;
  std::array<uint8_t,16> vs{}, ps{};
  rg_renderer_id_pipeline_evidence pipeline{};
  uint32_t writeMasksKnown = 0;
  std::array<uint32_t,4> writeMasks{};
};
bool is_gbuffer_layout(const D3D12_GRAPHICS_PIPELINE_STATE_DESC& source) noexcept;
// Only the async preparation worker creates a variant PSO.
PipelinePtr remember(const D3D12_GRAPHICS_PIPELINE_STATE_DESC& source, ID3D12Device* device,
                     uint32_t& limits, bool depthReplay = false, bool blendMaterial = false) noexcept;
void set_prewarm(uint32_t enabled) noexcept;
void set_prewarm_mode(uint32_t modes) noexcept;
uint32_t prewarm_mode() noexcept;
bool prewarm_enabled() noexcept;
bool needs_prewarm(const PipelinePtr& pipeline) noexcept;
// Registration is under the capture mutex. Creation requests are restricted
// to instanced skinned pipelines and remain bounded even before gameplay.
void register_pipeline(const PipelinePtr& pipeline, uint64_t frame, bool replayCandidate);
void forget_pipeline(const PipelinePtr& pipeline) noexcept;
void reclaim_sources() noexcept;
void service_creation_prewarm(uint64_t frame);
void observe_usage(const PipelinePtr& pipeline, uint64_t frame) noexcept;
// An audited original GBuffer pair whose ID variant was successfully built.
bool material_replay_verified(const PipelinePtr& pipeline) noexcept;
// Returns an original-bytecode, zero-colour replay descriptor only after
// the async DXIL classifier has admitted the opaque or depth-only class.
enum class ReplayResult { Ready, Pending, QueueLimit, SourceLimit, Unsupported, Failed };
ReplayResult opaque_replay_desc(const PipelinePtr& pipeline, uint64_t frame, D3D12_GRAPHICS_PIPELINE_STATE_DESC& desc,
                               uint32_t* shaderFeatures = nullptr);
// Diagnostic material classification, including static SRV reads. It never grants depth replay.
ReplayResult inspect_blended_material(const PipelinePtr& pipeline,uint64_t frame,uint32_t* shaderFeatures,
                                      native_id_shader::MaterialClass* materialClass = nullptr,
                                      uint32_t* materialRegisterMask = nullptr);
ReplayResult transparent_replay_desc(const PipelinePtr& pipeline,uint64_t frame,
                                    D3D12_GRAPHICS_PIPELINE_STATE_DESC& desc,
                                    native_id_shader::MaterialClass& materialClass);
void begin_scheduler_capture(uint64_t frame) noexcept;
void missed_scheduler_capture(uint64_t selected) noexcept;
void record_replay_wait(ReplayResult result) noexcept;
int32_t scheduler_diagnostics(uint64_t frame, rg_renderer_id_scheduler_info* out);
// Shares the capture mutex and cache with stage(). Never binds the variant.
void prewarm(const PipelinePtr& pipeline, uint64_t frame);
void stop_worker();

// Frame state is serialized by instance_mask's capture mutex.
int32_t arm(ID3D12Device* device, uint64_t frame, uint32_t width, uint32_t height, Labels targets,
            bool backgroundTags = false, bool crowdTags = false, bool depthOwner = false) noexcept;
void cancel(bool discardCache = false);
void begin(uint64_t frame, ID3D12GraphicsCommandList* commands);
void unavailable(uint64_t frame, uint32_t reason) noexcept;
void missed(uint64_t frame, uint32_t width, uint32_t height) noexcept;
int32_t seal(uint64_t frame, uint32_t width, uint32_t height, ID3D12GraphicsCommandList* commands);
int32_t read(uint64_t frame, rg_renderer_id_mask_info* info, void* pixels, uint64_t bytes);
int32_t read_fragments(uint64_t frame, rg_renderer_id_mask_info* info, rg_renderer_id_fragment* pixels, uint64_t bytes);
int32_t read_fragments_raw(uint64_t frame, rg_renderer_id_mask_info* info, rg_renderer_id_fragment* pixels, uint64_t bytes);
int32_t read_fragments_owner_raw(uint64_t frame, rg_renderer_id_mask_info* info, rg_renderer_id_fragment* pixels, uint64_t bytes);
int32_t owner_raw_depth_proof(uint64_t frame, rg_renderer_id_depth_proof* proof);
int32_t empty_observation(uint64_t frame, rg_renderer_id_empty_observation* info, rg_renderer_id_fragment* pixels, uint64_t bytes);
int32_t depth_owner_observation(uint64_t frame, rg_renderer_id_depth_owner_observation* info,
                                rg_renderer_id_fragment* pixels, uint64_t bytes);
bool depth_owner_enabled() noexcept;
bool depth_owner_verified(const PipelinePtr& pipeline) noexcept;
void depth_owner_graph(uint64_t frame, bool verified) noexcept;
void depth_owner_skip(uint32_t reason, const rg_draw_info& draw) noexcept;

constexpr bool is_background_tag(uint32_t label) noexcept {
  return label != UINT32_MAX && (label & RG_RENDERER_ID_BACKGROUND_TAG_BIT) != 0;
}
constexpr bool is_crowd_tag(uint32_t label) noexcept {
  return is_background_tag(label) && (label & RG_RENDERER_ID_CROWD_TAG_BIT) != 0;
}
constexpr uint32_t normalize_background_tag(uint32_t label) noexcept {
  return is_background_tag(label) ? 0u : label;
}
constexpr rg_renderer_id_fragment normalize_fragment(rg_renderer_id_fragment value, bool rawClear, bool ownerRaw) noexcept {
  if (!ownerRaw) value.label = normalize_background_tag(value.label);
  if (!rawClear && !value.label && value.depth_bits == RG_RENDERER_ID_CLEAR_DEPTH_BITS) value.depth_bits = 0;
  return value;
}
// Used only for the separate untagged-frame readback. The clear depth is
// outside the raster domain. Unknown ownership remains a distinct count.
constexpr bool count_empty_fragment(rg_renderer_id_empty_observation& observation,
                                    const rg_renderer_id_fragment& fragment) noexcept {
  if (fragment.depth_bits == RG_RENDERER_ID_CLEAR_DEPTH_BITS) {
    if (fragment.label != 0) return false;
    ++observation.clear_pixels;
  } else {
    // D3D raster depth is in [0,1], including signed zero.
    if ((fragment.depth_bits & 0x7fffffffu) > 0x3f800000u ||
        (fragment.depth_bits > 0x80000000u)) return false;
    if (fragment.label == UINT32_MAX) ++observation.unknown_pixels;
    else if (!fragment.label || is_background_tag(fragment.label)) {
      if (fragment.label && (!observation.owner_raw || !(fragment.label & RG_RENDERER_ID_OWNER_TAG_ID_MASK)))
        return false;
      ++observation.background_pixels;
    } else ++observation.positive_pixels;
  }
  return true;
}
void depth_graph(uint64_t frame, bool verified) noexcept;
int32_t scene_depth(uint64_t frame, ID3D12Resource* source);
void reject_scene_depth(uint64_t frame, uint32_t reason) noexcept;
int32_t depth_proof(uint64_t frame, rg_renderer_id_depth_proof* proof);
int32_t diagnostics(uint64_t frame, rg_renderer_id_diagnostic_info* info,
                    rg_renderer_id_skip_variant* variants, uint32_t capacity);
int32_t diagnostics_v3(uint64_t frame, rg_renderer_id_diagnostic_info* info,
                       rg_renderer_id_skip_variant_v3* variants, uint32_t capacity);
int32_t diagnostics_v4(uint64_t frame, rg_renderer_id_diagnostic_info* info,
                       rg_renderer_id_skip_variant_v4* variants, uint32_t capacity);
void checkpoint_bindings(uint64_t frame) noexcept;
int32_t binding_diagnostics(uint64_t frame, rg_renderer_id_binding_diagnostics* info);
int32_t preparation_diagnostics(uint64_t frame, rg_renderer_id_preparation_info* info,
    rg_renderer_id_preparation_row* rows, uint32_t capacity);
int32_t preparation_diagnostics_v2(uint64_t frame, rg_renderer_id_preparation_info* info,
    rg_renderer_id_preparation_row_v2* rows, uint32_t capacity);
void record_transparent(const rg_renderer_id_transparent_row& row) noexcept;
void record_transparent(const rg_renderer_id_transparent_row_v2& row) noexcept;
void set_transparent_graph(uint64_t frame,uint32_t status,uint32_t transparent_nodes,uint32_t distortion_nodes) noexcept;
int32_t transparent_diagnostics(uint64_t frame, rg_renderer_id_transparent_info* info,
    rg_renderer_id_transparent_row* rows, uint32_t capacity);
int32_t transparent_diagnostics_v2(uint64_t frame, rg_renderer_id_transparent_info_v2* info,
    rg_renderer_id_transparent_row_v2* rows, uint32_t capacity);
uint64_t frame() noexcept;
void skip(uint32_t reason, const rg_draw_info& draw, bool matched,
          const VariantIdentity& variant = {}, uint32_t limits = 0, uint32_t bindingChecks = 0) noexcept;

using CopyDescriptor = void (STDMETHODCALLTYPE*)(ID3D12Device*, UINT, D3D12_CPU_DESCRIPTOR_HANDLE,
    D3D12_CPU_DESCRIPTOR_HANDLE, D3D12_DESCRIPTOR_HEAP_TYPE);
struct TargetViews {
  std::array<D3D12_CPU_DESCRIPTOR_HANDLE, 8> colors{};
  D3D12_CPU_DESCRIPTOR_HANDLE depth{};
};
uint32_t freeze_targets(UINT count, const D3D12_CPU_DESCRIPTOR_HANDLE* colors, BOOL contiguous,
                       D3D12_CPU_DESCRIPTOR_HANDLE depth, CopyDescriptor copy, TargetViews& out);

struct StagedDraw {
  ID3D12PipelineState* pipeline = nullptr;
  D3D12_CPU_DESCRIPTOR_HANDLE target{};
  D3D12_VERTEX_BUFFER_VIEW vertex{};
};
uint32_t stage(const PipelinePtr& pipeline, native_id_shader::Pass pass,
               const rg_draw_info& draw, uint64_t depthResourceId, StagedDraw& result, VariantIdentity& diagnostic);

// Match the single real COM draw made by our supported engine wrapper. Other
// callers on the same thread, including companions, do not get its owner data.
struct ExpectedDraw {
  const rg_draw_info* draw = nullptr;
  const void* list = nullptr;
};
ExpectedDraw enter(ExpectedDraw draw) noexcept;
void leave(ExpectedDraw previous) noexcept;
bool consume(const rg_draw_info& draw, const void* list) noexcept;

} // namespace core::native_id_capture


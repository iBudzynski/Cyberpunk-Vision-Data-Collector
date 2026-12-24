#pragma once
#include <d3d12.h>

#include <span>
#include <cstring>

#include "rg_host.h"
#include "core/native_id_shader.hpp"
namespace core::instance_mask {
void copy_streamline_depth(uint64_t frame,void* list,void* source,uint32_t lifecycle);
uint64_t begin_streamline_depth_tag_copy(uint64_t frame,void* list,const void* source,const void* caller,const uint32_t* extent);
void end_streamline_depth_tag_copy(uint64_t token);
void invalidate_nested_streamline_tag_copy();
void accept_streamline_depth_tag(uint64_t frame,void* list,const void* source,bool accepted);
uint64_t begin_streamline_depth_evaluation(uint64_t frame);
void finish_streamline_depth_evaluation(uint64_t frame,uint64_t token,void* list,const void* source,bool verified);
int32_t camera_depth_snapshot(uint64_t frame,const void* expected_source,const void* native_depth,uint64_t native_bytes,uint32_t width,uint32_t height,rg_camera_depth* out);
int32_t camera_depth_audit_snapshot(uint64_t frame,const void* geometry_source,const void* modified_source,const void* native_depth,uint64_t bytes,uint32_t width,uint32_t height,rg_camera_depth* out);
enum CoveragePass : uint32_t { CoverageNone, CoverageDepthPrepass=RG_COVERAGE_PREPASS, CoverageGBuffer=RG_COVERAGE_GBUFFER, CoveragePostGBuffer=RG_COVERAGE_POST_GBUFFER, CoverageTransparent=RG_COVERAGE_TRANSPARENT, CoverageDistortion=RG_COVERAGE_DISTORTION, CoverageDeferredDecals=RG_COVERAGE_DEFERRED_DECALS, CoverageHairOpaque=RG_COVERAGE_HAIR_OPAQUE };
struct DepthTraceGraphNode { const void* object; rg_depth_trace_node data; native_id_shader::Pass rendererId; uint32_t transparentPass; CoveragePass coveragePass; bool uniqueObject,leaf; const void* transparentSetter; };
// Transparents has distinct setter, draw and end nodes. Only a complete,
// contiguous, unique scope inside one submission group can restore its OM.
inline void assign_transparent_scopes(std::span<DepthTraceGraphNode> group) {
  for (auto& node : group) node.transparentSetter=nullptr;
  for (size_t i=0;i<group.size();++i) {
    const auto& setter=group[i];
    if (!setter.data.unique || std::strcmp(setter.data.name,"CRenderNode_SetRenderTargetsMain")) continue;
    size_t end=i+1;
    while (end<group.size() && group[end].data.unique && group[end].transparentPass==RG_ID_GLASS_TRANSPARENT &&
           group[end].data.graph_node==setter.data.graph_node && group[end].data.submission_rank==setter.data.submission_rank &&
           group[end].data.member_order==setter.data.member_order+(end-i)) ++end;
    if (end==i+1 || end==group.size()) continue;
    const auto& delimiter=group[end];
    if (!delimiter.data.unique || std::strcmp(delimiter.data.name,"CRenderNode_EndRenderTargetsMain") ||
        delimiter.data.graph_node!=setter.data.graph_node || delimiter.data.submission_rank!=setter.data.submission_rank ||
        delimiter.data.member_order!=setter.data.member_order+(end-i)) continue;
    for (size_t draw=i+1;draw<end;++draw) group[draw].transparentSetter=setter.object;
    i=end;
  }
}
inline constexpr size_t DepthTraceGraphCapacity=8192;
int32_t coverage_diagnostics(uint64_t frame, rg_coverage_diagnostic_info* info,
    rg_coverage_draw_row* rows, uint32_t rowCapacity, rg_dither_evidence* dither, uint32_t ditherCapacity);
int32_t coverage_diagnostics_v2(uint64_t frame, rg_coverage_diagnostic_info* info,
    rg_coverage_draw_row_v2* rows, uint32_t rowCapacity, rg_dither_evidence* dither, uint32_t ditherCapacity,
    rg_coverage_material_probe_summary* materialProbes,uint32_t materialProbeCapacity);
int32_t coverage_vrs_diagnostics(uint64_t frame, rg_coverage_vrs_info* info,
    rg_coverage_vrs_row* rows,uint32_t capacity);
int32_t coverage_vrs_maps(uint64_t frame, rg_coverage_vrs_map_info* info,
    rg_coverage_vrs_map_link* links,uint32_t linkCapacity,
    rg_coverage_vrs_map_evidence* evidence,uint32_t evidenceCapacity);
int32_t coverage_dither_states(uint64_t frame,rg_dither_state_info* info,rg_dither_state_row* rows,uint32_t capacity);
int32_t coverage_dither_uploads(uint64_t frame,rg_dither_upload_info* info,rg_dither_upload_row* rows,uint32_t capacity);
bool material_probe_needed() noexcept;
void material_draw_begin(const rg_draw_info& draw,void* list) noexcept;
void material_draw_end() noexcept;
void depth_trace_graph(uint64_t frame,uint64_t signature,std::span<const DepthTraceGraphNode> nodes);
void mask_group_graph(uint64_t frame,std::span<const DepthTraceGraphNode> nodes,std::span<const DepthTraceGraphNode> writerNodes);
bool wants_transparent_mask(uint64_t frame) noexcept;
int32_t camera_depth_input_pixels(uint64_t frame,void* output,uint64_t bytes,uint32_t* constants,uint32_t words);
int32_t camera_depth_trace(uint64_t frame,rg_depth_trace_info* info,rg_depth_write_event* events,uint32_t event_capacity,rg_depth_trace_node* nodes,uint32_t node_capacity);
int32_t camera_depth_pixels(uint64_t frame,void* output,uint64_t bytes);
int32_t camera_snapshot(uint64_t frame, rg_camera_evidence* out);
int32_t enable();
bool needed();
void observe_device_creation();
void observe_device_initialized();
void observe_renderer_id_prewarm(uint8_t* ctx, const rg_draw_info& draw);
int32_t capture_arm(const rg_mask_target* targets, uint32_t count, uint64_t firstFrame, uint32_t work);
bool wants_depth_journal(uint64_t frame);
int32_t camera_depth_input_info(uint64_t frame, rg_depth_trace_info* info);
int32_t camera_depth_tag_info(uint64_t frame, rg_camera_depth* info);
void depth_trace_native_point(uint64_t frame, void* list, void* source);
int32_t arm(const rg_mask_target* targets, uint32_t count, uint64_t firstFrame);
int32_t begin(uint64_t frame, uint32_t width, uint32_t height, void* list);
int32_t seal(uint64_t frame, uint32_t width, uint32_t height, void* list, rg_mask_info* out);
int32_t snapshot(rg_mask_info* out, rg_mask_skip* skips, uint32_t capacity);
int32_t mask_material_recovery(uint64_t frame, rg_mask_material_recovery_info* info);
int32_t mask_depth_owner_replay(uint64_t frame, rg_mask_depth_owner_replay_info* info);
int32_t transparent_mask_native_color(uint64_t frame,void* cmdlist,void* color);
int32_t transparent_mask_read(uint64_t frame,rg_transparent_mask_info* info,uint32_t slot,
                              rg_transparent_mask_slot* row,rg_transparent_mask_pixel* pixels,uint64_t bytes);
int32_t transparent_mask_diagnostics(uint64_t frame,rg_transparent_mask_diagnostics* info,
                                    rg_transparent_mask_attempt* rows,uint32_t capacity);
int32_t draw_diagnostics(uint64_t frame, rg_mask_info* mask, rg_mask_draw_diagnostics* info,
    rg_mask_skip* skips, uint32_t skipCapacity, rg_mask_replay* replays, uint32_t replayCapacity);
int32_t hair_source(uint64_t frame, rg_renderer_hair_source* info, void* pixels, uint64_t bytes);
int32_t renderer_id_mask(uint64_t frame, rg_renderer_id_mask_info* info, void* pixels, uint64_t bytes);
int32_t renderer_id_fragments(uint64_t frame, rg_renderer_id_mask_info* info, rg_renderer_id_fragment* pixels, uint64_t bytes);
int32_t renderer_id_fragments_raw(uint64_t frame, rg_renderer_id_mask_info* info, rg_renderer_id_fragment* pixels, uint64_t bytes);
int32_t renderer_id_fragments_owner_raw(uint64_t frame, rg_renderer_id_mask_info* info, rg_renderer_id_fragment* pixels, uint64_t bytes);
int32_t renderer_id_empty_observation(uint64_t frame, rg_renderer_id_empty_observation* info, rg_renderer_id_fragment* pixels, uint64_t bytes);
int32_t renderer_id_depth_owner_observation(uint64_t frame, rg_renderer_id_depth_owner_observation* info,
    rg_renderer_id_fragment* pixels, uint64_t bytes);
int32_t renderer_id_scene_depth(uint64_t frame, void* list, void* source);
int32_t renderer_id_depth_proof(uint64_t frame, rg_renderer_id_depth_proof* proof);
int32_t renderer_id_owner_raw_depth_proof(uint64_t frame, rg_renderer_id_depth_proof* proof);
int32_t renderer_id_preparation(uint64_t frame, rg_renderer_id_preparation_info* info,
    rg_renderer_id_preparation_row* rows, uint32_t capacity);
int32_t renderer_id_transparent_diagnostics(uint64_t frame, rg_renderer_id_transparent_info* info,
    rg_renderer_id_transparent_row* rows, uint32_t capacity);
int32_t renderer_id_scheduler(uint64_t frame, rg_renderer_id_scheduler_info* info);
int32_t renderer_id_diagnostics_v4(uint64_t frame, rg_renderer_id_diagnostic_info* info,
    rg_renderer_id_skip_variant_v4* rows, uint32_t capacity);
int32_t renderer_id_preparation_v2(uint64_t frame, rg_renderer_id_preparation_info* info,
    rg_renderer_id_preparation_row_v2* rows, uint32_t capacity);
int32_t renderer_id_transparent_v2(uint64_t frame, rg_renderer_id_transparent_info_v2* info,
    rg_renderer_id_transparent_row_v2* rows, uint32_t capacity);
int32_t set_entity_kind(rg_entity_kind_fn callback);
int32_t set_background_tag(rg_background_owner_tag_fn callback);
uint32_t classify_entity_kind(const void* entity) noexcept; // During serialized capture only.
uint32_t background_owner_tag(const rg_instance_owner& owner) noexcept; // During serialized capture only.
int32_t renderer_id_seal(uint64_t frame, uint32_t width, uint32_t height, void* list);
int32_t renderer_id_diagnostics(uint64_t frame, rg_renderer_id_diagnostic_info* info,
                                rg_renderer_id_skip_variant* variants, uint32_t capacity);
int32_t renderer_id_diagnostics_v3(uint64_t frame, rg_renderer_id_diagnostic_info* info,
                                  rg_renderer_id_skip_variant_v3* variants, uint32_t capacity);
int32_t renderer_id_binding_diagnostics(uint64_t frame, rg_renderer_id_binding_diagnostics* info);
bool wants_renderer_id(uint64_t frame) noexcept;
void renderer_id_graph(uint64_t frame, std::span<const DepthTraceGraphNode> nodes);
bool wants_graph();
void graph_hook_ready(bool ready);
void set_graph(uint64_t frame, uint64_t signature, std::span<const void* const> nodes);
int32_t copy_scene(uint64_t frame, void* list, void* source);
void cancel();
void detach();
// Owned GPU buffers, retired by the caller even on cancellation. Status 1=pending,
// 2=unsupported shader/layout, 3=unknown bindings, 4=unsafe instance buffer, 5=allocation failure.
struct PaletteCopy { ID3D12Resource* gpu=nullptr; ID3D12Resource* readback=nullptr; ID3D12Resource* instance=nullptr;
  uint32_t status=0,reason=0,instanceSlot=UINT32_MAX,instanceStride=0; uint64_t bytes=0; uint8_t vsHash[16]{};
  uint32_t reservation=0; int32_t failureHresult=0; };
bool palette_frame(uint64_t frame);
PaletteCopy copy_palette(uint8_t* context,const rg_owned_draw& draw,const rg_instance_owner& range,uint32_t count);
rg_skinning_draw_status classify_skinning_draw(uint8_t* context,const rg_owned_draw& draw);
void on_pso(ID3D12PipelineState* pso, const D3D12_GRAPHICS_PIPELINE_STATE_DESC& desc);
void observe_list(uint8_t* context);
uint64_t recording_generation(void* list,bool create=true);
bool recorded_texture_state(void* list,uint64_t generation,void* resource,uint32_t* state);
bool whole_noise_recording_safe(void* list,uint64_t generation,void* resource);
bool noise_recording_untracked(void* list,uint64_t generation,void* resource);
bool transparent_state_recording_safe(void* list,uint64_t generation,void* resource);
bool whole_vrs_recording_safe(void* list,uint64_t generation,void* resource);
bool recorded_whole_noise_state(void* list,uint64_t generation,void* resource,uint32_t* state);
bool reserve_state_evidence();
void release_state_evidence(uint32_t entries);
void observe_depth_draw(uint8_t* context,const rg_draw_info& draw);
void on_draw(uint8_t* context, const rg_owned_draw& draw);
}  // namespace core::instance_mask

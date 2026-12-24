#pragma once
#include "rg_host.h"
#include <span>

namespace core::instance_owners {
rg_handle subscribe(const char* name, rg_instance_owner_fn fn, void* user);
uint64_t window(rg_handle subscription, uint32_t enabled);
uint32_t status(rg_handle subscription);
int32_t skinning_watch(const void* const* entities, uint32_t count);
int32_t skinning_draw_status(uint32_t index,rg_skinning_draw_status* out);
int32_t skinning_snapshot(uint32_t range_index, rg_skinning_sample* out);
int32_t skinning_gpu(uint64_t frame,uint64_t draw,uint64_t sequence,rg_skinning_gpu* out);
int32_t skinning_sources(const rg_skinning_source* sources,uint32_t count);
int32_t skinning_resolve(uint64_t frame,uint64_t draw,uint64_t observedSequence,rg_skinning_sample* out);
int32_t skinning_watch_state(rg_skinning_watch_state* state);
int32_t skinning_gpu_owned(uint64_t frame,uint64_t draw,uint64_t sequence,uint64_t ownerGeneration,uint64_t epoch,rg_skinning_gpu* out);
int32_t skinning_resolve_owned(uint64_t frame,uint64_t draw,uint64_t sequence,uint64_t ownerGeneration,uint64_t epoch,rg_skinning_sample* out);
int32_t skinning_sources_partial(const rg_skinning_source* sources,uint32_t count,uint32_t* results,uint32_t capacity);
void source_error();
void source_hooks_ready(bool ready);
void draw_hooks_ready(bool ready);
bool reserve_diagnostic_bytes(size_t bytes);
void release_diagnostic_bytes(size_t bytes);
bool needed();
bool client_callback_allowed(const void* caller,rg_entity_kind_fn callback) noexcept;
bool background_callback_allowed(const void* caller,rg_background_owner_tag_fn callback) noexcept;
bool capturing();
void attach();
void detach();
// The caller must validate the view and correlate the actual draw with its engine wrapper.
// Labels are in draw order, beginning at draw.start_instance. UINT32_MAX means
// unknown. False leaves every label unknown. True confirms only the range layout.
// The callback translates a live entity join key without re-entering the renderer.
using InstanceLabelFn = uint32_t (*)(const void* entity, void* context) noexcept;
bool label_instances(const rg_draw_info& draw, uint64_t hostFrame, std::span<uint32_t> out,
                     InstanceLabelFn labelForEntity, void* context) noexcept;
using InstanceRangeLabelFn = uint32_t (*)(const rg_instance_owner& owner, void* context) noexcept;
bool label_owner_ranges(const rg_draw_info& draw, uint64_t hostFrame, std::span<uint32_t> out,
                        InstanceRangeLabelFn labelForOwner, void* context) noexcept;
uint64_t current_owner_batch_generation() noexcept;
struct InstanceLabelCounts {
  uint32_t npc = 0, background = 0, unknown = 0;
};
// Counts the same labels by range. Zero is observed background; an unconfirmed
// layout or frame contributes all declared instances to unknown.
InstanceLabelCounts classify_instance_labels(const rg_draw_info& draw, uint64_t hostFrame,
                                             InstanceLabelFn labelForEntity, void* context) noexcept;
// passes.cpp calls this only after a real, non-skipped engine draw.
void on_draw(uint8_t* context, const rg_draw_info& draw);
}

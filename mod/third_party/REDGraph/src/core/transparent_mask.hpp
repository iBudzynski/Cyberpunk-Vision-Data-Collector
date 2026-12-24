#pragma once

#include "material_probe.hpp"

namespace core::transparent_mask {

// Slot evidence is independent of every other recorded draw. Only the caller
// can establish graph membership, draw ownership and the actual source states.
enum class Status : uint32_t {
  NotAttempted, BeforeRecorded, BothRecorded, Completed, Budget,
  InvalidRequest, UnsupportedView, MarkerFailed, FencePending, ReadbackFailed
};

inline bool source_state_valid(uint32_t state,bool color) noexcept {
  constexpr uint32_t depthRead=D3D12_RESOURCE_STATE_DEPTH_READ|D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
  constexpr uint32_t depthAllowed=depthRead|D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
  return color?state==D3D12_RESOURCE_STATE_RENDER_TARGET:(state&depthRead)==depthRead && !(state&~depthAllowed);
}

// The native tracker may authorize recording, but its proof must independently
// reach verified submission before any evidence bytes are used. A directly
// observed local state still needs the module's frame/fence/marker checks.
inline bool state_proof_verified(const rg_depth_state_proof& original,const rg_depth_state_proof& resolved,
                                 uint64_t generation,bool color) noexcept {
  if (!generation || original.recording_generation!=generation || resolved.recording_generation!=generation ||
      !source_state_valid(original.local_state,color) || original.local_state!=resolved.local_state ||
      original.proof_id!=resolved.proof_id || original.state_source!=resolved.state_source ||
      resolved.status!=2 || resolved.reason) return false;
  if (original.state_source==1) return original.status==2 && !original.proof_id;
  return original.state_source==2 && original.status==1 && original.proof_id &&
      original.first_state==resolved.first_state && resolved.submission_verified;
}

struct SlotInfo {
  uint64_t frame=0,drawId=0,generation=0;
  uint32_t width=0,height=0,label=0,materialClass=0,status=0;
};

// Depth words retain the original FLOAT bits. Color words are two packed
// little-endian pairs of FP16 components from the actual original RTV0.
struct Pixel {
  uint32_t fragmentDepthBits=0,sceneDepthBits=0;
  uint32_t beforeRg=0,beforeBa=0,afterRg=0,afterBa=0;
};
static_assert(sizeof(Pixel)==24);

struct Stats {
  uint64_t frame=0,bytes=0;
  uint32_t capacity=0,slots=0,budget_rejections=0,invalid_rejections=0;
};

bool prepare(ID3D12Device*,uint64_t frame,uint32_t width,uint32_t height) noexcept;
// Caller verifies the live RTV0/DSV, RENDER_TARGET and DEPTH_READ|NPSR
// respectively, and absence of incompatible render pass/query/predication.
uint32_t before(ID3D12GraphicsCommandList*,ID3D12Resource* color,ID3D12Resource* depth,
                uint64_t drawId,uint64_t generation,uint32_t label,uint32_t materialClass,
                material_probe::BarrierFn) noexcept;
// Clear the returned private DSV to depth zero before the qualified replay.
// The caller must restore the original OM/PSO after replay before after().
D3D12_CPU_DESCRIPTOR_HANDLE private_dsv(uint32_t slot) noexcept;
bool after(ID3D12GraphicsCommandList*,uint32_t slot,const material_probe::DepthBindings&,
           material_probe::BarrierFn) noexcept;
// A metadata-only query returns true for any existing slot. Pixel payloads
// are available exclusively for Completed, with both GPU markers verified.
bool read(uint64_t frame,uint64_t completedFrame,uint32_t slot,SlotInfo&,void* pixels,uint64_t bytes) noexcept;
void cancel(material_probe::RetireFn) noexcept;
Stats stats() noexcept;
uint32_t slot_count() noexcept;
uint32_t capacity() noexcept;

} // namespace core::transparent_mask

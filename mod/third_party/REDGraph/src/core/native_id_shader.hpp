#pragma once

#include <d3d12.h>
#include <wrl/client.h>
#include <cstdint>

namespace core::native_id_shader {

enum class Status : unsigned {
  Ok = 0,
  UnsupportedPipeline = 1,
  UnsupportedShader = 2,
  CompilerUnavailable = 3,
  RewriteFailed = 4,
  PipelineFailed = 5,
};
enum class Pass { None, GBuffer, OpaqueHair, DepthPrepass };
// Diagnostic-only material classes. Neither PSO admission nor inspection
// proves that a fragment contributes visible material, or owns a pixel.
enum class MaterialClass : uint32_t {
  None, GBufferBlend, GBufferDecalBias, GBufferEmissive, HairBaseColor, HairSolid,
  TransparentGlass, TransparentPremultiplied, TransparentSourceAlpha
};

// Prepare off the draw thread. The caller owns all inputs until this returns.
// The clone appends R32G32_UINT (label, raster depth bits) at source.NumRenderTargets
// and requires a uint per instance in labelSlot (step rate 1). The caller must qualify the original
// graphics pipeline stream and bind and restore IA/OM/PSO on the draw list.
Status prepare(const D3D12_GRAPHICS_PIPELINE_STATE_DESC& source, UINT labelSlot,
               ID3D12Device* device, Microsoft::WRL::ComPtr<ID3D12PipelineState>& variant,
               Pass& pass, uint64_t& failedChecks, bool* opaqueReplaySafe = nullptr,
               uint32_t* shaderFeatures = nullptr, bool* materialReplaySafe = nullptr) noexcept;

// Diagnostic owner tag for an original zero-RT depth draw with a real discard PS.
// The added RT0 records owner and raster depth bits, not material coverage.
// Keep the original depth/stencil state and VRS when executing the variant.
bool depth_owner_candidate(const D3D12_GRAPHICS_PIPELINE_STATE_DESC& source) noexcept;
Status prepare_depth_owner(const D3D12_GRAPHICS_PIPELINE_STATE_DESC& source, UINT labelSlot,
                           ID3D12Device* device, Microsoft::WRL::ComPtr<ID3D12PipelineState>& variant,
                           uint64_t& failedChecks, uint32_t* shaderFeatures = nullptr) noexcept;

bool opaque_replay_candidate(const D3D12_GRAPHICS_PIPELINE_STATE_DESC& source) noexcept;
// Zero colour targets, real depth write, independently replayable coverage.
bool depth_replay_candidate(const D3D12_GRAPHICS_PIPELINE_STATE_DESC& source) noexcept;
// A material-writing blended source or the narrowly scoped solid hair
// companion may be inspected for diagnostics only.
bool blended_material_candidate(const D3D12_GRAPHICS_PIPELINE_STATE_DESC& source) noexcept;
// Effective material colour masks of the three GBuffer material targets.
bool has_material_writes(const D3D12_GRAPHICS_PIPELINE_STATE_DESC& source) noexcept;
// Whole-draw qualification can preserve instance IDs and stepped attributes;
// selecting individual instance ranges additionally requires this check.
bool split_replay_safe(const D3D12_GRAPHICS_PIPELINE_STATE_DESC& source) noexcept;
// Inspect the original shader pair without appending an ID input/output or
// creating a pipeline. The caller keeps all source data alive on the worker.
Status inspect_opaque_replay(const D3D12_GRAPHICS_PIPELINE_STATE_DESC& source,
                            uint32_t& shaderFeatures) noexcept;
Status inspect_depth_replay(const D3D12_GRAPHICS_PIPELINE_STATE_DESC& source,
                            uint32_t& shaderFeatures) noexcept;
Status inspect_blended_material(const D3D12_GRAPHICS_PIPELINE_STATE_DESC& source,
                                uint32_t& shaderFeatures, MaterialClass* materialClass = nullptr,
                                uint32_t* materialRegisterMask = nullptr) noexcept;
D3D12_GRAPHICS_PIPELINE_STATE_DESC opaque_replay_desc(const D3D12_GRAPHICS_PIPELINE_STATE_DESC& source,
                                                     uint32_t shaderFeatures = 0) noexcept;
// Only after inspect_blended_material returns one of the transparent classes.
// The clone preserves VS/PS and discard, with no colour targets and a private
// D32S8 depth plane. Its Z must be tested against the original read-only D32.
D3D12_GRAPHICS_PIPELINE_STATE_DESC transparent_replay_desc(const D3D12_GRAPHICS_PIPELINE_STATE_DESC& source) noexcept;

}  // namespace core::native_id_shader

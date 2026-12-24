#pragma once

#include <rg_host.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>

namespace cvdc
{
inline bool ValidSceneDepth(float value) noexcept
{
    return std::isfinite(value) && value>0 && value<=1;
}

inline bool DepthAgrees(float a,float b) noexcept
{
    if (!ValidSceneDepth(a) || !ValidSceneDepth(b)) return false;
    const float ulp=std::nextafter(b,std::numeric_limits<float>::infinity())-b;
    return std::abs(a-b)<=std::max(4*ulp,1e-8f);
}

// Reversed-Z float32 raster depths must be finite and strictly positive.
constexpr bool PositiveSceneDepthBits(uint32_t bits) noexcept
{
    return bits>0 && bits<=0x3f800000u;
}

// The proof label comes from the independently resolved private prepass,
// after its bit-exact native D32 test and unique-owner test. The original
// coarse raster Z may differ from fine-pixel D32; it must still be valid.
constexpr bool CanRecoverDepthOwner(const rg_renderer_id_fragment& material,uint32_t replayLabel,
    const rg_renderer_id_fragment& depthOwner,uint32_t exactProofLabel,uint32_t sceneDepthBits,
    uint32_t targetCount) noexcept
{
    return material.label==0 && material.depth_bits==RG_RENDERER_ID_CLEAR_DEPTH_BITS &&
        replayLabel>0 && replayLabel!=UINT32_MAX && replayLabel<=targetCount &&
        depthOwner.label==replayLabel && exactProofLabel==replayLabel &&
        PositiveSceneDepthBits(depthOwner.depth_bits) && PositiveSceneDepthBits(sceneDepthBits);
}

// Identical point-load convention to InitUpscaledDepth in game 2.5.
inline uint32_t NativeMaskSourceIndex(uint32_t pixel,float scale,uint32_t nativeExtent) noexcept
{
    return std::min(static_cast<uint32_t>(float(pixel)*scale),nativeExtent-1);
}
}

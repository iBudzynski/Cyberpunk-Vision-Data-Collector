#pragma once

#include <rg_host.h>
#include <bit>
#include <cmath>
#include <cstdint>

namespace cvdc
{
inline bool TransparentFiniteHalf(uint16_t bits) noexcept { return (bits & 0x7c00u)!=0x7c00u; }
inline bool TransparentSameHalf(uint16_t a,uint16_t b) noexcept
{
    return a==b || (!(a&0x7fffu) && !(b&0x7fffu)); // Signed zero has no colour delta.
}
inline bool TransparentGeometry(const rg_transparent_mask_pixel& p,uint32_t sceneBits) noexcept
{
    const float fragment=std::bit_cast<float>(p.fragment_depth_bits),scene=std::bit_cast<float>(sceneBits);
    return p.scene_depth_bits==sceneBits && std::isfinite(fragment) && std::isfinite(scene) &&
        fragment>0 && fragment<=1 && scene>0 && scene<=1 && fragment>=scene;
}
inline bool TransparentCandidate(const rg_transparent_mask_pixel& p,uint32_t material,uint32_t sceneBits) noexcept
{
    if (!TransparentGeometry(p,sceneBits)) return false;
    const uint16_t after[]{uint16_t(p.after_rg),uint16_t(p.after_rg>>16),uint16_t(p.after_ba)};
    for (auto v:after) if (!TransparentFiniteHalf(v)) return false;
    if (material==RG_TRANSPARENT_MASK_GLASS) return true;
    if (material!=RG_TRANSPARENT_MASK_PREMULTIPLIED && material!=RG_TRANSPARENT_MASK_SOURCE_ALPHA) return false;
    const uint16_t before[]{uint16_t(p.before_rg),uint16_t(p.before_rg>>16),uint16_t(p.before_ba)};
    bool changed=false;
    for (unsigned c=0;c<3;++c) {
        if (!TransparentFiniteHalf(before[c])) return false;
        changed|=!TransparentSameHalf(before[c],after[c]);
    }
    return changed;
}
inline bool TransparentFinalColorMatches(const rg_transparent_mask_pixel& p,uint32_t rg,uint32_t ba) noexcept
{
    return p.after_rg==rg && uint16_t(p.after_ba)==uint16_t(ba);
}
inline bool TransparentBlockedRectValid(const rg_transparent_mask_slot& row) noexcept
{
    if (!row.blocked_left && !row.blocked_top && !row.blocked_right && !row.blocked_bottom) return true;
    return row.blocked_left<row.blocked_right && row.blocked_top<row.blocked_bottom &&
        row.blocked_right<=row.width && row.blocked_bottom<=row.height;
}
inline bool TransparentPixelBlocked(const rg_transparent_mask_slot& row,uint32_t x,uint32_t y) noexcept
{
    return x>=row.blocked_left && y>=row.blocked_top && x<row.blocked_right && y<row.blocked_bottom;
}
struct TransparentOverlayPixel {
    uint32_t candidate=0, verified=0, replayBefore=0, idBefore=0;
    void Observe(uint32_t label,bool eligibleAndFinalColorMatches) noexcept {
        if (!candidate) candidate=label;
        else if (candidate!=label) candidate=UINT32_MAX;
        if (eligibleAndFinalColorMatches) verified=label;
    }
    uint32_t accepted() const noexcept {
        return candidate!=UINT32_MAX && candidate==verified?verified:0;
    }
    // Conflicting verified geometry invalidates the effective label even
    // when the original opaque mask contains a positive owner.
    uint32_t resolved() const noexcept { return candidate==UINT32_MAX?UINT32_MAX:accepted(); }
};
}

#pragma once

#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <dxgiformat.h>

namespace cvdc {
enum class CaptureGate : uint8_t { Ready, CarriedBody, CarryStateUnavailable, SceneTransition, GameplayUnavailable, NotObserved };

constexpr CaptureGate EvaluateCarryGate(std::optional<int32_t> bodyState,std::optional<bool> shoulderOccupied) noexcept {
    if ((bodyState && *bodyState>=1 && *bodyState<=6) || (shoulderOccupied && *shoulderOccupied))
        return CaptureGate::CarriedBody;
    if (!bodyState || *bodyState!=0 || !shoulderOccupied) return CaptureGate::CarryStateUnavailable;
    return CaptureGate::Ready;
}

enum class NpcDatasetKind : uint8_t { Unknown, Human, Android, Mechanical, Other };
enum class NpcTypeEvidence : uint8_t { None, NpcType, ExactRig };
// Matches the verified game 2.5 gamedataNPCType enum. A humanoid Android
// remains subject to ordinary pose completeness. Device is not proof of a mech.
constexpr NpcDatasetKind DatasetKindFromNpcType(int32_t value) noexcept {
    switch(value) {
    case 0: return NpcDatasetKind::Android;
    case 2: case 3: case 5: case 7: case 8: return NpcDatasetKind::Mechanical;
    case 6: return NpcDatasetKind::Human;
    case 4: return NpcDatasetKind::Other;
    default: return NpcDatasetKind::Unknown;
    }
}

constexpr bool VisibleMechanicalNpc(NpcDatasetKind kind,uint64_t nativeReplay,uint64_t nativeId,
                                    uint64_t postReplay,uint64_t postId) noexcept {
    return kind==NpcDatasetKind::Mechanical && (nativeReplay || nativeId || postReplay || postId);
}

enum class UniformRgbStatus : uint8_t { NotEvaluated, Nonuniform, Uniform };
// Compare the three actual stored RGB channels exactly. Alpha may contain
// unrelated data, row padding is outside the image, and no brightness
// threshold is applied. Unsupported or incomplete data cannot certify uniformity.
inline UniformRgbStatus UniformRgb(uint32_t format,uint32_t width,uint32_t height,uint32_t rowBytes,
                                   std::span<const uint8_t> pixels) noexcept {
    size_t pixelBytes=0,rgbBytes=0;
    bool packed=false;
    switch(format) {
    case DXGI_FORMAT_R8G8B8A8_UNORM: case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
    case DXGI_FORMAT_B8G8R8A8_UNORM: case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB: pixelBytes=4;rgbBytes=3;break;
    case DXGI_FORMAT_R16G16B16A16_FLOAT: pixelBytes=8;rgbBytes=6;break;
    case DXGI_FORMAT_R32G32B32A32_FLOAT: pixelBytes=16;rgbBytes=12;break;
    case DXGI_FORMAT_R10G10B10A2_UNORM: pixelBytes=4;packed=true;break;
    default: return UniformRgbStatus::NotEvaluated;
    }
    if(!width || !height || uint64_t(width)*pixelBytes>rowBytes || uint64_t(rowBytes)*height!=pixels.size())
        return UniformRgbStatus::NotEvaluated;
    for (uint32_t y=0;y<height;++y) for(uint32_t x=0;x<width;++x) {
        const auto* pixel=pixels.data()+size_t(y)*rowBytes+size_t(x)*pixelBytes;
        if(packed) {
            uint32_t first=0,current=0;
            std::memcpy(&first,pixels.data(),4);std::memcpy(&current,pixel,4);
            if((first^current)&0x3fffffffu)return UniformRgbStatus::Nonuniform;
        } else if(std::memcmp(pixels.data(),pixel,rgbBytes))return UniformRgbStatus::Nonuniform;
    }
    return UniformRgbStatus::Uniform;
}
} // namespace cvdc

#pragma once

#include <d3d12.h>
#include <cstdint>
#include <cstring>

#include "rg_host.h"

namespace core::vrs_map {
inline constexpr uint64_t SlotBytes=256ull*1024;
inline constexpr uint64_t MarkerBytes=4*sizeof(uint64_t);
inline constexpr uint64_t ReadbackBytes=SlotBytes*RG_COVERAGE_VRS_MAP_CAPACITY;
inline constexpr uint64_t UploadBytes=MarkerBytes*RG_COVERAGE_VRS_MAP_CAPACITY;

struct Footprint {
  D3D12_PLACED_SUBRESOURCE_FOOTPRINT texture{};
  uint64_t markerOffset=0;
  uint32_t width=0,height=0,tileSize=0;
  bool additionalRates=false;
};
struct Marker {
  uint64_t frame,token,generation,resourceId;
};
static_assert(sizeof(Marker)==MarkerBytes);

inline bool legalRate(uint8_t rate,bool additional) noexcept {
  return rate==D3D12_SHADING_RATE_1X1 || rate==D3D12_SHADING_RATE_1X2 ||
         rate==D3D12_SHADING_RATE_2X1 || rate==D3D12_SHADING_RATE_2X2 ||
         (additional && (rate==D3D12_SHADING_RATE_2X4 ||
                          rate==D3D12_SHADING_RATE_4X2 || rate==D3D12_SHADING_RATE_4X4));
}

inline bool describe(ID3D12Device* device,ID3D12Resource* image,uint32_t slot,
                     uint32_t viewportWidth,uint32_t viewportHeight,Footprint& out) noexcept {
  out={};
  if (!device || !image || slot>=RG_COVERAGE_VRS_MAP_CAPACITY || !viewportWidth || !viewportHeight) return false;
  D3D12_FEATURE_DATA_D3D12_OPTIONS6 options{};
  if (FAILED(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS6,&options,sizeof(options))) ||
      options.VariableShadingRateTier!=D3D12_VARIABLE_SHADING_RATE_TIER_2) return false;
  const auto tile=options.ShadingRateImageTileSize;
  if (tile!=8 && tile!=16 && tile!=32) return false;
  const auto desc=image->GetDesc();
  constexpr auto flags=D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS|D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE;
  if (desc.Dimension!=D3D12_RESOURCE_DIMENSION_TEXTURE2D || desc.Format!=DXGI_FORMAT_R8_UINT ||
      desc.Layout!=D3D12_TEXTURE_LAYOUT_UNKNOWN || desc.DepthOrArraySize!=1 || desc.MipLevels!=1 ||
      desc.SampleDesc.Count!=1 || desc.SampleDesc.Quality || (desc.Flags&~flags) ||
      !desc.Width || !desc.Height || desc.Width>RG_COVERAGE_VRS_MAP_BYTES ||
      uint64_t(desc.Height)>RG_COVERAGE_VRS_MAP_BYTES/desc.Width ||
      desc.Width<(uint64_t(viewportWidth)+tile-1)/tile || desc.Height<(uint64_t(viewportHeight)+tile-1)/tile) return false;
  D3D12_HEAP_PROPERTIES heap{};
  if (FAILED(image->GetHeapProperties(&heap,nullptr)) || heap.Type!=D3D12_HEAP_TYPE_DEFAULT) return false;
  const auto base=uint64_t(slot)*SlotBytes;
  out.markerOffset=base+SlotBytes-MarkerBytes;
  UINT rows=0;UINT64 rowSize=0,bytes=0;
  device->GetCopyableFootprints(&desc,0,1,base,&out.texture,&rows,&rowSize,&bytes);
  if (out.texture.Offset!=base || out.texture.Footprint.Format!=DXGI_FORMAT_R8_UINT ||
      out.texture.Footprint.Width!=desc.Width || out.texture.Footprint.Height!=desc.Height ||
      out.texture.Footprint.Depth!=1 || rows!=desc.Height || rowSize!=desc.Width ||
      out.texture.Footprint.RowPitch<desc.Width ||
      uint64_t(out.texture.Footprint.RowPitch)*rows>out.markerOffset-base ||
      bytes>out.markerOffset-base) return false;
  out.width=static_cast<uint32_t>(desc.Width);out.height=desc.Height;out.tileSize=tile;
  out.additionalRates=options.AdditionalShadingRatesSupported!=FALSE;
  return true;
}

using BarrierFn=void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*,UINT,const D3D12_RESOURCE_BARRIER*);
using CopyFn=void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*,const D3D12_TEXTURE_COPY_LOCATION*,
    UINT,UINT,UINT,const D3D12_TEXTURE_COPY_LOCATION*,const D3D12_BOX*);
using EnhancedBarrierFn=void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList7*,UINT,const D3D12_BARRIER_GROUP*);
// The caller must expose List7 at the same interface identity and make the
// vtable writable. Save the original before publishing the replacement.
inline void installEnhancedBarrier(void** vtable,EnhancedBarrierFn replacement,EnhancedBarrierFn& original) noexcept {
  original=reinterpret_cast<EnhancedBarrierFn>(vtable[80]);
  vtable[80]=reinterpret_cast<void*>(replacement);
}
inline void uninstallEnhancedBarrier(void** vtable,EnhancedBarrierFn replacement,EnhancedBarrierFn original) noexcept {
  if (vtable[80]==reinterpret_cast<void*>(replacement)) vtable[80]=reinterpret_cast<void*>(original);
}

// The image is validated at Draw time by D3D12. Leave the actual binding,
// VRS combiners, render targets, root signatures and shaders untouched. The
// caller supplies the original methods so the temporary transition need not
// invalidate the game's state journal.
inline bool copy(ID3D12GraphicsCommandList* list,ID3D12Resource* image,ID3D12Resource* readback,
                 const Footprint& footprint,D3D12_RESOURCE_STATES observedState,BarrierFn barrierFn,CopyFn copyFn) noexcept {
  if (!list || !image || !readback || !barrierFn || !copyFn ||
      observedState!=D3D12_RESOURCE_STATE_SHADING_RATE_SOURCE || !footprint.width || !footprint.height) return false;
  D3D12_RESOURCE_BARRIER barrier{};
  barrier.Type=D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
  barrier.Transition={image,0,D3D12_RESOURCE_STATE_SHADING_RATE_SOURCE,D3D12_RESOURCE_STATE_COPY_SOURCE};
  barrierFn(list,1,&barrier);
  D3D12_TEXTURE_COPY_LOCATION source{},destination{};
  source.pResource=image;source.Type=D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;source.SubresourceIndex=0;
  destination.pResource=readback;destination.Type=D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
  destination.PlacedFootprint=footprint.texture;
  copyFn(list,&destination,0,0,0,&source,nullptr);
  barrier.Transition.StateBefore=D3D12_RESOURCE_STATE_COPY_SOURCE;
  barrier.Transition.StateAfter=D3D12_RESOURCE_STATE_SHADING_RATE_SOURCE;
  barrierFn(list,1,&barrier);
  return true;
}

inline uint32_t read(ID3D12Resource* readback,const Footprint& footprint,const Marker& expected,
                     uint8_t* rates,uint32_t& bytes) noexcept {
  bytes=0;
  if (!readback || !rates || !footprint.width || !footprint.height) return RG_VRS_MAP_READBACK_FAILED;
  const D3D12_RANGE range{SIZE_T(footprint.texture.Offset),SIZE_T(footprint.markerOffset+MarkerBytes)};
  void* data=nullptr;
  if (FAILED(readback->Map(0,&range,&data)) || !data) return RG_VRS_MAP_READBACK_FAILED;
  uint32_t status=RG_VRS_MAP_MARKER_FAILED;
  const auto* base=static_cast<const uint8_t*>(data);
  Marker marker{};std::memcpy(&marker,base+footprint.markerOffset,sizeof(marker));
  if (std::memcmp(&marker,&expected,sizeof(marker))==0) {
    status=RG_VRS_MAP_COMPLETED;
    for (uint32_t y=0;y<footprint.height;++y) {
      const auto* row=base+footprint.texture.Offset+uint64_t(y)*footprint.texture.Footprint.RowPitch;
      for (uint32_t x=0;x<footprint.width;++x)
        if (!legalRate(row[x],footprint.additionalRates)) status=RG_VRS_MAP_INVALID_RATE;
    }
    if (status==RG_VRS_MAP_COMPLETED) {
      for (uint32_t y=0;y<footprint.height;++y)
        std::memcpy(rates+uint64_t(y)*footprint.width,
                    base+footprint.texture.Offset+uint64_t(y)*footprint.texture.Footprint.RowPitch,footprint.width);
      bytes=footprint.width*footprint.height;
    }
  }
  D3D12_RANGE noWrite{0,0};readback->Unmap(0,&noWrite);
  return status;
}
}  // namespace core::vrs_map

#pragma once

#include <d3d12.h>
#include <cstdint>

namespace core::tagged_depth_copy {
inline constexpr uint64_t Marker=0x43564443444c5353ull;
inline constexpr uint64_t CloneMarker=0x4356444354414743ull;
inline constexpr uint32_t MarkerBytes=32;

inline bool format(DXGI_FORMAT value) {
  return value==DXGI_FORMAT_R32_TYPELESS || value==DXGI_FORMAT_R32_FLOAT || value==DXGI_FORMAT_D32_FLOAT;
}
inline bool texture(const D3D12_RESOURCE_DESC& desc,uint32_t width,uint32_t height) {
  return width && height && width<=16384 && height<=16384 &&
         desc.Dimension==D3D12_RESOURCE_DIMENSION_TEXTURE2D && desc.Width==width && desc.Height==height &&
         desc.DepthOrArraySize==1 && desc.MipLevels==1 && desc.SampleDesc.Count==1 && format(desc.Format);
}
inline bool footprint(const D3D12_PLACED_SUBRESOURCE_FOOTPRINT& placed,uint32_t width,uint32_t height) {
  const auto& f=placed.Footprint;
  return placed.Offset==0 && f.Width==width && f.Height==height && f.Depth==1 && format(f.Format) &&
         f.RowPitch>=uint64_t(width)*4 && f.RowPitch%D3D12_TEXTURE_DATA_PITCH_ALIGNMENT==0;
}
inline bool readable(D3D12_RESOURCE_STATES state) {
  // Read-only combinations are permitted by D3D12. This copy never changes
  // them and requires COPY_SOURCE to be present in the observed state.
  constexpr auto readMask=D3D12_RESOURCE_STATE_COPY_SOURCE|D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE|
    D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE|D3D12_RESOURCE_STATE_DEPTH_READ|D3D12_RESOURCE_STATE_RESOLVE_SOURCE;
  return (state&D3D12_RESOURCE_STATE_COPY_SOURCE)!=0 && !(uint32_t(state)&~uint32_t(readMask));
}

using CopyTexture=void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*,const D3D12_TEXTURE_COPY_LOCATION*,UINT,UINT,UINT,
                                         const D3D12_TEXTURE_COPY_LOCATION*,const D3D12_BOX*);
// Whole subresource only, as required for a depth/stencil resource. The
// original SDK copy and its source state must already be qualified by caller.
inline void record(ID3D12GraphicsCommandList* list,ID3D12Resource* source,ID3D12Resource* readback,
                   const D3D12_PLACED_SUBRESOURCE_FOOTPRINT& placed,ID3D12Resource* marker,uint64_t markerOffset,
                   CopyTexture copy) {
  D3D12_TEXTURE_COPY_LOCATION src{},dst{};
  src.pResource=source;src.Type=D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;src.SubresourceIndex=0;
  dst.pResource=readback;dst.Type=D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;dst.PlacedFootprint=placed;
  copy(list,&dst,0,0,0,&src,nullptr);
  list->CopyBufferRegion(readback,markerOffset,marker,0,MarkerBytes);
}
}

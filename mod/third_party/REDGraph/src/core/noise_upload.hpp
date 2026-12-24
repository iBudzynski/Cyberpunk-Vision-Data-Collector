#pragma once

#include <d3d12.h>
#include <cstdint>
#include "rg_host.h"

namespace core::noise_upload {
// Installed before the engine creates its upload queue and texture resources.
void observe_device(ID3D12Device* device) noexcept;
void detach() noexcept;
// The instance-mask CopyTextureRegion hook is installed later and forwards
// its exact native caller to this earlier hook on the same thread.
void* forwarded_copy_caller(void* caller) noexcept;

// No GPU texture access at the diagnostic draw. The candidate must be the
// actual live bound SRV and the native immutable/tracker-bypass holder.
void snapshot(ID3D12Resource* resource, const D3D12_SHADER_RESOURCE_VIEW_DESC& view,
              rg_dither_upload_row& evidence) noexcept;
bool current(ID3D12Resource* resource, rg_dither_upload_row& evidence) noexcept;
bool read_slice(ID3D12Resource* resource, rg_dither_upload_row& evidence,
                uint32_t slice, uint32_t* words) noexcept;
}

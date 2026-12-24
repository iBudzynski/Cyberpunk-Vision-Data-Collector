#pragma once

// Client buffers in DEFAULT heaps and the host's frame fence (gpu_assets.cpp; the API entries are in internal.hpp).

#include <string>
#include <cstdint>

struct IUnknown;

namespace core::gpu_assets {

// One line for the status report: buffers alive, copies pending, retired waiting, frame / fence, lists submitted.
std::string summary();

// Sample after all references for an attempt have entered retire. The second
// value advances only after the actual fence-delayed Releases have finished.
// A UINT64_MAX retirement target means device loss or an exhausted timeline;
// the second value still contains only the last actual reap.
void retirement_status(uint64_t* retire_after, uint64_t* reaped) noexcept;

// Skinning palette allocations use a reserved slot from allocation through
// actual fence-delayed COM release. Zero is an invalid reservation.
struct PaletteBudgetStats { uint64_t bytes, retiring_bytes; };
uint32_t reserve_palette(uint64_t bytes) noexcept;
void release_palette(uint32_t reservation) noexcept;
void retire_palette(uint32_t reservation, IUnknown* gpu, IUnknown* readback, IUnknown* instance) noexcept;
PaletteBudgetStats palette_budget_stats() noexcept;

}  // namespace core::gpu_assets

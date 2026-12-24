#include "frame_readback.hpp"
#include "transparent_mask_validation.hpp"
#include "renderer_id_empty.hpp"
#include "renderer_id_recovery.hpp"

#include <rg_host.h>
#include <d3d12.h>
#include <wrl/client.h>
#include <array>
#include <bit>
#include <cstddef>
#include <cstring>
#include <cmath>
#include <algorithm>
#include <limits>
#include <mutex>
#include <numeric>
#include <optional>
#include <stdexcept>
#include <sstream>
#include <string_view>
#include <unordered_map>

namespace
{
using Microsoft::WRL::ComPtr;
constexpr uint64_t TimeoutMs = 5000;
constexpr uint64_t MaxCaptureBytes = 512ull * 1024 * 1024;

// A bit-difference map preserves signed-zero/NaN distinctions. It is a
// diagnostic comparison of two snapshots, never a fitted depth correction.
cvdc::FrameImage DepthDifference(const cvdc::FrameImage& input,const cvdc::FrameImage& saved,uint64_t& mismatches)
{
    const uint64_t bytes=uint64_t(input.width)*input.height*4;
    if(!input.width || !input.height || input.width!=saved.width || input.height!=saved.height ||
       input.fileFormat!=DXGI_FORMAT_R32_FLOAT || saved.fileFormat!=DXGI_FORMAT_R32_FLOAT ||
       input.pixels.size()!=bytes || saved.pixels.size()!=bytes || bytes>MaxCaptureBytes)
        throw std::runtime_error("ModifyDepth difference image contract mismatch");
    cvdc::FrameImage difference;difference.width=input.width;difference.height=input.height;
    difference.sourceFormat=difference.footprintFormat=difference.fileFormat=DXGI_FORMAT_R32_UINT;
    difference.rowBytes=difference.gpuRowPitch=input.width*4;difference.pixels.resize(bytes);mismatches=0;
    for(size_t offset=0;offset<bytes;offset+=4) {
        uint32_t a=0,b=0;std::memcpy(&a,input.pixels.data()+offset,4);std::memcpy(&b,saved.pixels.data()+offset,4);
        uint32_t changed=a!=b;mismatches+=changed;std::memcpy(difference.pixels.data()+offset,&changed,4);
    }
    return difference;
}
constexpr uint32_t RgbHash = 0x3d7e6258, DepthHash = 0x61f178d4, UpscaledDepthHash = 0x5f3b69e1;
std::mutex g_mutex;
const rg_host* g_host = nullptr;
rg_handle g_rgb = 0, g_depth = 0, g_upscaledDepth = 0, g_modifiedDepth = 0;
bool g_registered = false;
enum class State { Idle, Armed, AwaitingPost, Pending, Failed, TimedOut };
State g_state = State::Idle;
std::array<char, 256> g_error{};
void SetError(const char* message) noexcept
{
    strncpy_s(g_error.data(), g_error.size(), message, _TRUNCATE);
}
// Keep a self-contained failure description before cancellation releases the
// host snapshot. Failed captures have no JSON, so the log is their only record.
const char* DepthAuditReason(uint32_t reason) noexcept
{
    switch(reason)
    {
    case RG_DEPTH_AUDIT_OK: return "ok";
    case RG_DEPTH_AUDIT_NO_PRODUCER: return "no_producer";
    case RG_DEPTH_AUDIT_AMBIGUOUS_PRODUCER: return "ambiguous_producer";
    case RG_DEPTH_AUDIT_UNVERIFIED_NODE: return "unverified_node";
    case RG_DEPTH_AUDIT_UNSUPPORTED_DRAW: return "unsupported_draw";
    case RG_DEPTH_AUDIT_UNVERIFIED_PSO: return "unverified_pso";
    case RG_DEPTH_AUDIT_UNVERIFIED_LIST_CONTEXT: return "unverified_list_context";
    case RG_DEPTH_AUDIT_UNSAFE_DYNAMIC_STATE: return "unsafe_dynamic_state";
    case RG_DEPTH_AUDIT_NO_ROOT_DEFINITION: return "no_root_definition";
    case RG_DEPTH_AUDIT_UNKNOWN_DESCRIPTOR_TABLE: return "unknown_descriptor_table";
    case RG_DEPTH_AUDIT_UNKNOWN_TEXTURE_DESCRIPTOR: return "unknown_texture_descriptor";
    case RG_DEPTH_AUDIT_UNSUPPORTED_VIEW: return "unsupported_view";
    case RG_DEPTH_AUDIT_UNSUPPORTED_EXTENT: return "unsupported_extent";
    case RG_DEPTH_AUDIT_UNVERIFIED_RESOURCE_STATE: return "unverified_resource_state";
    case RG_DEPTH_AUDIT_SETUP_FAILED: return "setup_failed";
    case RG_DEPTH_AUDIT_CPU_FAILURE: return "cpu_failure";
    case RG_DEPTH_AUDIT_TRACKER_OVERFLOW: return "tracker_overflow";
    case RG_DEPTH_AUDIT_INPUT_MAP_FAILED: return "input_map_failed";
    case RG_DEPTH_AUDIT_OUTPUT_MAP_FAILED: return "output_map_failed";
    case RG_DEPTH_AUDIT_REPLAY_MAP_FAILED: return "replay_map_failed";
    case RG_DEPTH_AUDIT_INPUT_MARKER_FAILED: return "input_marker_failed";
    case RG_DEPTH_AUDIT_OUTPUT_MARKER_FAILED: return "output_marker_failed";
    case RG_DEPTH_AUDIT_REPLAY_MARKER_FAILED: return "replay_marker_failed";
    case RG_DEPTH_AUDIT_CONSTANTS_MAP_FAILED: return "constants_map_failed";
    case RG_DEPTH_AUDIT_CONSTANTS_MARKER_FAILED: return "constants_marker_failed";
    case RG_DEPTH_AUDIT_SAVED_EXTENT_MISMATCH: return "saved_extent_mismatch";
    case RG_DEPTH_AUDIT_TAG_MAP_FAILED: return "tag_map_failed";
    case RG_DEPTH_AUDIT_GEOMETRY_INPUT_MISMATCH: return "geometry_input_mismatch";
    case RG_DEPTH_AUDIT_INPUT_RESOURCE_MISMATCH: return "producer_input_resource_mismatch";
    case RG_DEPTH_AUDIT_PRODUCER_INVALID_DEPTH: return "producer_nonfinite_or_out_of_range_depth";
    case RG_DEPTH_AUDIT_REPLAY_OUTPUT_MISMATCH: return "replay_output_mismatch";
    case RG_DEPTH_AUDIT_REPLAY_TOPOLOGY_UNVERIFIED: return "replay_topology_unverified";
    case RG_DEPTH_AUDIT_REPLAY_PIPELINE_MISMATCH: return "replay_pipeline_mismatch";
    case RG_DEPTH_AUDIT_TAG_SNAPSHOT_UNAVAILABLE: return "tag_snapshot_unavailable_not_compared";
    case RG_DEPTH_AUDIT_PRODUCER_TAG_MISMATCH: return "producer_tag_mismatch";
    case RG_DEPTH_AUDIT_TAG_EVALUATION_UNVERIFIED: return "tag_evaluation_unverified";
    case RG_DEPTH_AUDIT_CAMERA_CONSTANTS_MISMATCH: return "camera_constants_mismatch";
    case RG_DEPTH_AUDIT_PIXEL_MAPPING_UNVERIFIED: return "pixel_mapping_unverified";
    case RG_DEPTH_AUDIT_NO_RECORDING_GENERATION: return "no_recording_generation";
    case RG_DEPTH_AUDIT_OM_UNKNOWN: return "om_unknown";
    case RG_DEPTH_AUDIT_NO_DEPTH_TARGET: return "no_depth_target";
    case RG_DEPTH_AUDIT_COLOR_TARGETS_BOUND: return "color_targets_bound";
    case RG_DEPTH_AUDIT_ROOT_UNKNOWN: return "root_unknown";
    case RG_DEPTH_AUDIT_ROOT_PSO_MISMATCH: return "root_pso_mismatch";
    case RG_DEPTH_AUDIT_HEAPS_UNKNOWN: return "heaps_unknown";
    case RG_DEPTH_AUDIT_VIEWPORT_UNKNOWN: return "viewport_unknown";
    case RG_DEPTH_AUDIT_SCISSOR_UNKNOWN: return "scissor_unknown";
    case RG_DEPTH_AUDIT_PREDICATION_UNKNOWN: return "predication_unknown";
    case RG_DEPTH_AUDIT_PREDICATION_ACTIVE: return "predication_active";
    case RG_DEPTH_AUDIT_QUERY_SCOPE_UNKNOWN: return "query_scope_unknown";
    case RG_DEPTH_AUDIT_QUERY_SCOPE_ACTIVE: return "query_scope_active";
    case RG_DEPTH_AUDIT_NATIVE_ROOT_UNKNOWN: return "native_root_unknown";
    case RG_DEPTH_AUDIT_NATIVE_ROOT_MISMATCH: return "native_root_mismatch";
    case RG_DEPTH_AUDIT_NATIVE_ROOT_CACHE_MISMATCH: return "native_root_cache_mismatch";
    case RG_DEPTH_AUDIT_T0_TABLE_UNKNOWN: return "t0_table_unknown";
    case RG_DEPTH_AUDIT_B0_TABLE_UNKNOWN: return "b0_table_unknown";
    case RG_DEPTH_AUDIT_B1_TABLE_UNKNOWN: return "b1_table_unknown";
    case RG_DEPTH_AUDIT_B6_TABLE_UNKNOWN: return "b6_table_unknown";
    case RG_DEPTH_AUDIT_B12_TABLE_UNKNOWN: return "b12_table_unknown";
    case RG_DEPTH_AUDIT_DSV_DESCRIPTOR_UNKNOWN: return "dsv_descriptor_unknown";
    case RG_DEPTH_AUDIT_T0_DESCRIPTOR_UNKNOWN: return "t0_descriptor_unknown";
    case RG_DEPTH_AUDIT_INPUT_STATE_UNKNOWN: return "input_state_unknown";
    case RG_DEPTH_AUDIT_INPUT_NOT_PIXEL_READABLE: return "input_not_compute_readable";
    case RG_DEPTH_AUDIT_OUTPUT_STATE_UNKNOWN: return "output_state_unknown";
    case RG_DEPTH_AUDIT_OUTPUT_NOT_DEPTH_WRITABLE: return "output_not_depth_writable";
    case RG_DEPTH_AUDIT_LIST_REGISTRY_FULL: return "list_registry_full";
    case RG_DEPTH_AUDIT_LIST_RESOURCE_LIMIT: return "list_resource_limit";
    case RG_DEPTH_AUDIT_GLOBAL_STATE_LIMIT: return "global_state_limit";
    case RG_DEPTH_AUDIT_STATE_ALLOCATION_FAILED: return "state_allocation_failed";
    case RG_DEPTH_AUDIT_SUBRESOURCE_LIMIT: return "subresource_limit";
    case RG_DEPTH_AUDIT_NATIVE_PROOF_OVERFLOW: return "native_proof_overflow";
    case RG_DEPTH_AUDIT_NATIVE_STATE_UNVERIFIED: return "native_state_unverified";
    case RG_DEPTH_AUDIT_READ_SHADER_STATE_UNAVAILABLE: return "read_shader_state_unavailable";
    default: return "unknown_reason";
    }
}
const char* DepthSnapshotReason(uint32_t reason) noexcept
{
    switch(reason)
    {
    case 0: return "none";
    case 1: return "source_observation_incomplete";
    case 2: return "unsupported_texture_or_footprint";
    case 3: return "memory_budget_exceeded";
    case 4: return "readback_setup_failed";
    case 5: return "map_failed";
    case 6: return "marker_mismatch";
    case 8: return "ambiguous_snapshot";
    case 9: return "native_barrier_flush_failed";
    case 10: return "unsupported_lifecycle";
    case 11: return "missing_command_list_or_resource";
    case 12: return "no_recording_generation";
    case 13: return "resource_state_unknown";
    case 14: return "plane_state_unknown";
    case 15: return "unverified_command_list";
    case 16: return "resource_in_common_state";
    case 17: return "read_shader_bindings_unavailable";
    case 19: return "depth_not_compute_readable";
    default: return "unknown_reason";
    }
}
std::runtime_error DepthReadbackFailure(const char* stage,const rg_camera_depth& proof,
                                      int32_t result,uint64_t frame,uint64_t fence)
{
    std::ostringstream text;
    text << "depth capture rejected: stage=" << stage << " frame=" << frame
         << " completed_fence=" << fence << " api_result=" << result
         << " snapshot_status=" << proof.status << " snapshot_reason=" << proof.reason
         << '(' << DepthSnapshotReason(proof.reason) << ')'
         << " producer_status=" << proof.producer_status << " producer_reason=" << proof.producer_reason
         << '(' << DepthAuditReason(proof.producer_reason) << ')'
         << " producer_chain_reason=" << proof.producer_chain_reason << '(' << DepthAuditReason(proof.producer_chain_reason) << ')'
         << " setup_steps=" << proof.producer_setup_step << '/' << proof.dlss_setup_step
         << " binding_reasons=" << proof.producer_binding_reason << '/' << proof.dlss_binding_reason
         << " draw=" << proof.producer_draw_id << " draws=" << proof.producer_draw_count
         << " recording_generation=" << proof.producer_recording_generation
         << " audit_readback_failed=" << proof.audit_readback_failed
         << " native_states_verified=" << proof.state_proofs_verified << " native_overflow=" << proof.state_proof_overflow
         << " constants_verified=" << proof.constants_verified
         << " tag_accepted=" << proof.tag_accepted << " evaluation_linked=" << proof.evaluation_linked;
    return std::runtime_error(text.str());
}

uint64_t g_selectionDeadline = 0, g_readbackDeadline = 0, g_frame = 0, g_marker = 0, g_sequence = 0;
uint64_t g_retireAfter = 0;
uint64_t g_previousRetireAfter = 0, g_previousReaped = 0;
bool g_waitRetiredPalettes = false;
rg_vram_stats g_nativeGpuMemory{}, g_postGpuMemory{};
bool g_finalCapture = false;
cvdc::CaptureWork g_work;
uint32_t g_view = 0;
uint64_t g_firstOwnerFrame = 0;
std::array<ComPtr<ID3D12Resource>,4> g_cameraResources;
void* g_captureList = nullptr; // Comparison key only, never retained for later recording.
DWORD g_captureThread = 0;
struct TextureCopy
{
    ComPtr<ID3D12Resource> buffer;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
    uint64_t markerOffset = 0, size = 0;
    cvdc::FrameImage image;
};
std::array<TextureCopy, 7> g_copies; // pre/post RGB/depth, replay labels, material and depth-owner proofs
rg_mask_info g_maskInfo{sizeof(rg_mask_info)};
rg_mask_material_recovery_info g_materialRecoveryInfo{sizeof(rg_mask_material_recovery_info)};
rg_mask_depth_owner_replay_info g_depthOwnerReplayInfo{sizeof(rg_mask_depth_owner_replay_info)};
bool g_depthOwnerReplayCopyOmitted=false;
const char* g_transparentColorStatus="not_requested";
// NPC outputs (including skeleton-only capture) use the same selected
// work predicate as excluded-crowd observation. RGB-only internal mechanical
// gating still has the opaque replay and does not request this extra proof.
bool TransparentRequested() noexcept { return g_finalCapture && g_work.excludedCrowdFilter; }
bool OptionalTransparentRgb() noexcept { return TransparentRequested() && !g_work.images[0]; }
void OmitTransparentRgb(const char* reason)
{
    g_transparentColorStatus=reason;
    if (!OptionalTransparentRgb()) return;
    auto& copy=g_copies[0];
    const auto width=copy.image.width,height=copy.image.height;
    if (copy.buffer) g_host->retire(copy.buffer.Detach());
    copy={};copy.image.width=width;copy.image.height=height;
}
std::array<cvdc::CaptureCamera, 2> g_cameras;
cvdc::RootPoseCapture g_poses;
ComPtr<ID3D12Resource> g_markerUpload;
ComPtr<ID3D12Resource> g_sparseStatus;

void Check(HRESULT hr, const char* operation)
{
    if (FAILED(hr))
    {
        char message[160];
        sprintf_s(message, "%s failed (HRESULT 0x%08lX)", operation, static_cast<unsigned long>(hr));
        throw std::runtime_error(message);
    }
}

// Sample after the last retire call. The host's reaped watermark is stronger
// than a GPU fence alone, since the fence can pass before COM Releases finish.
void TrackRetirement(bool palettes = false)
{
    if (!g_host) return;
    uint64_t after = 0;
    g_host->gpu_retirement_status(&after,nullptr);
    g_retireAfter = std::max(g_retireAfter,after ? after : UINT64_MAX);
    g_waitRetiredPalettes |= palettes;
}

bool PreviousGpuRetired(std::string& error)
{
    error.clear();
    if (!g_host) { error = "GPU retirement host unavailable"; return false; }
    uint64_t after = 0, reaped = 0;
    g_host->gpu_retirement_status(&after,&reaped);
    if (after == UINT64_MAX) {
        error = "D3D12 device removed or GPU retirement fence exhausted";
        return false;
    }
    if (!after || g_retireAfter == UINT64_MAX || reaped == UINT64_MAX) {
        error = "previous capture GPU retirement cannot be verified";
        return false;
    }
    if (!g_retireAfter) return true;
    if (reaped < g_retireAfter) return false;
    if (g_waitRetiredPalettes) {
        // A callback that still owns a palette may retire it after our marker.
        rg_skinning_watch_state skin{sizeof(skin)};
        if (g_host->skinning_watch_state(&skin)!=0 || skin.watching || skin.readers || skin.gpu_bytes || skin.gpu_retiring_bytes)
            return false;
    }
    g_previousRetireAfter = g_retireAfter;
    g_previousReaped = reaped;
    g_retireAfter = 0;
    g_waitRetiredPalettes = false;
    return true;
}

// Retire even on timeout/cancellation: recorded commands may still execute later.
void ReleaseCopies()
{
    if (g_host && g_host->mask_cancel) g_host->mask_cancel();
    g_maskInfo = {sizeof(rg_mask_info)};
    g_cameras = {};
    g_poses = {};
    for(auto& resource:g_cameraResources)if(resource)g_host->retire(resource.Detach());
    g_captureList = nullptr;
    g_captureThread = 0;
    for (auto& copy : g_copies)
    {
        if (copy.buffer) g_host->retire(copy.buffer.Detach());
        copy = {};
    }
    g_materialRecoveryInfo={sizeof(rg_mask_material_recovery_info)};
    g_depthOwnerReplayInfo={sizeof(rg_mask_depth_owner_replay_info)};
    g_depthOwnerReplayCopyOmitted=false;
    g_transparentColorStatus="not_requested";
    if (g_markerUpload) g_host->retire(g_markerUpload.Detach());
    if (g_sparseStatus) g_host->retire(g_sparseStatus.Detach());
    if (g_state != State::Idle) TrackRetirement();
    g_nativeGpuMemory = {};
    g_postGpuMemory = {};
}

DXGI_FORMAT FileFormat(DXGI_FORMAT source, DXGI_FORMAT footprint, bool depth)
{
    if (depth)
    {
        switch (source)
        {
        case DXGI_FORMAT_R32_TYPELESS:
        case DXGI_FORMAT_D32_FLOAT: return DXGI_FORMAT_R32_FLOAT;
        case DXGI_FORMAT_R24G8_TYPELESS:
        case DXGI_FORMAT_D24_UNORM_S8_UINT: return DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
        case DXGI_FORMAT_R32G8X24_TYPELESS:
        case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
            // D3D12 buffer copies separate depth and stencil. Plane 0 contains
            // one float32 per pixel, not the 64-bit D3D11/SRV interleaved layout.
            // Microsoft DirectX-Specs: PlanarDepthStencilDDISpec, D32 depth plane.
            if (footprint != DXGI_FORMAT_R32_TYPELESS && footprint != DXGI_FORMAT_R32_FLOAT &&
                footprint != DXGI_FORMAT_D32_FLOAT)
                throw std::runtime_error("D32S8 depth plane has an unsupported non-R32 copy format");
            return DXGI_FORMAT_R32_FLOAT;
        case DXGI_FORMAT_R16_TYPELESS:
        case DXGI_FORMAT_D16_UNORM: return DXGI_FORMAT_R16_UNORM;
        default: throw std::runtime_error("unsupported depth resource format; no guessed conversion");
        }
    }
    switch (source)
    {
    case DXGI_FORMAT_R8G8B8A8_TYPELESS: return DXGI_FORMAT_R8G8B8A8_UNORM;
    case DXGI_FORMAT_B8G8R8A8_TYPELESS: return DXGI_FORMAT_B8G8R8A8_UNORM;
    case DXGI_FORMAT_R16G16B16A16_TYPELESS: return DXGI_FORMAT_R16G16B16A16_FLOAT;
    case DXGI_FORMAT_R32G32B32A32_TYPELESS: return DXGI_FORMAT_R32G32B32A32_FLOAT;
    case DXGI_FORMAT_R10G10B10A2_TYPELESS: return DXGI_FORMAT_R10G10B10A2_UNORM;
    case DXGI_FORMAT_R32_UINT:
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
    case DXGI_FORMAT_B8G8R8A8_UNORM:
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
    case DXGI_FORMAT_R10G10B10A2_UNORM:
    case DXGI_FORMAT_R16G16B16A16_FLOAT:
    case DXGI_FORMAT_R32G32B32A32_FLOAT: return footprint;
    default: throw std::runtime_error("unsupported color resource format; no guessed conversion");
    }
}

uint32_t PixelBytes(DXGI_FORMAT format)
{
    switch (format)
    {
    case DXGI_FORMAT_R32G32B32A32_FLOAT: return 16;
    case DXGI_FORMAT_R16G16B16A16_FLOAT: return 8;
    case DXGI_FORMAT_R16_UNORM: return 2;
    default: return 4; // The remaining formats admitted above are all 32-bit.
    }
}

TextureCopy Prepare(ID3D12Device* device, ID3D12Resource* resource, bool depth)
{
    const auto desc = resource->GetDesc();
    if (desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || desc.DepthOrArraySize != 1 ||
        desc.SampleDesc.Count != 1 || desc.MipLevels == 0 || !desc.Width || !desc.Height ||
        desc.Width > 16384 || desc.Height > 16384)
        throw std::runtime_error("expected a non-MSAA 2D texture, one slice, dimensions <=16384");
    TextureCopy copy;
    UINT rows = 0;
    UINT64 rowBytes = 0, total = 0;
    // Subresource 0 is mip 0 / array slice 0 / depth plane 0. Stencil is not exported.
    device->GetCopyableFootprints(&desc, 0, 1, 0, &copy.footprint, &rows, &rowBytes, &total);
    const auto fileFormat = FileFormat(desc.Format, copy.footprint.Footprint.Format, depth);
    if (total > MaxCaptureBytes)
        throw std::runtime_error("single texture readback exceeds the 512 MiB limit");
    if (rows != desc.Height || rowBytes != desc.Width * PixelBytes(fileFormat) ||
        copy.footprint.Footprint.Depth != 1)
    {
        char message[320];
        sprintf_s(message, "%s footprint mismatch: source_dxgi=%u plane_dxgi=%u file_dxgi=%u "
            "size=%llux%u rows=%u row_bytes=%llu expected_row_bytes=%llu footprint_depth=%u",
            depth ? "depth" : "RGB", static_cast<unsigned>(desc.Format),
            static_cast<unsigned>(copy.footprint.Footprint.Format), static_cast<unsigned>(fileFormat),
            desc.Width, desc.Height, rows, rowBytes, desc.Width * PixelBytes(fileFormat), copy.footprint.Footprint.Depth);
        throw std::runtime_error(message);
    }
    copy.image.width = static_cast<uint32_t>(desc.Width);
    copy.image.height = desc.Height;
    copy.image.sourceFormat = desc.Format;
    copy.image.footprintFormat = copy.footprint.Footprint.Format;
    copy.image.fileFormat = fileFormat;
    copy.image.rowBytes = static_cast<uint32_t>(rowBytes);
    copy.image.gpuRowPitch = copy.footprint.Footprint.RowPitch;
    copy.markerOffset = (total + 7) & ~uint64_t(7);
    copy.size = copy.markerOffset + sizeof(uint64_t);
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_READBACK;
    D3D12_RESOURCE_DESC buffer{};
    buffer.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    buffer.Width = copy.size;
    buffer.Height = buffer.DepthOrArraySize = buffer.MipLevels = 1;
    buffer.SampleDesc.Count = 1;
    buffer.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    Check(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer,
        D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&copy.buffer)), "Create readback buffer");
    void* mapped = nullptr;
    D3D12_RANGE none{0, 0};
    Check(copy.buffer->Map(0, &none, &mapped), "Initialize copy marker");
    std::memset(static_cast<uint8_t*>(mapped) + copy.markerOffset, 0, sizeof(uint64_t));
    D3D12_RANGE written{static_cast<SIZE_T>(copy.markerOffset), static_cast<SIZE_T>(copy.size)};
    copy.buffer->Unmap(0, &written);
    return copy;
}

// One upload buffer contains five distinct completion markers, one per image.
void PrepareMarkers(ID3D12Device* device)
{
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = g_copies.size() * sizeof(uint64_t);
    desc.Height = desc.DepthOrArraySize = desc.MipLevels = 1;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    Check(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
        D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&g_markerUpload)), "Create marker upload");
    void* mapped = nullptr;
    D3D12_RANGE none{0, 0};
    Check(g_markerUpload->Map(0, &none, &mapped), "Map marker upload");
    for (size_t i = 0; i < g_copies.size(); ++i)
    {
        const uint64_t value = g_marker + i;
        std::memcpy(static_cast<uint8_t*>(mapped) + i * sizeof value, &value, sizeof value);
    }
    D3D12_RANGE written{0, static_cast<SIZE_T>(desc.Width)};
    g_markerUpload->Unmap(0, &written);
}

void RecordPair(const rg_node_info &info, bool post)
{
    const auto depthHandle = post ? g_upscaledDepth : g_depth;
    // Resolve again at the second stage: ApplyDLSS redirects the color tag to
    // its output. An engine resource pointer from the first callback is stale.
    const size_t first = post ? 2 : 0;
    const bool readRgb = g_work.images[first], readDepth = g_work.images[first + 1];
    const bool transparentRgb = !post && TransparentRequested();
    const bool requireRgb = readRgb || (post && g_work.postRendererId);
    const bool needRgb = requireRgb || g_work.projection || transparentRgb;
    const bool needNativeDepth = !post && (g_work.mask || g_work.depthJournal || g_work.rendererId);
    const bool needDepth = readDepth || needNativeDepth || g_work.camera;
    auto* rgb = needRgb ? static_cast<ID3D12Resource*>(g_host->flow_texture(g_rgb, nullptr)) : nullptr;
    auto* depth = needDepth ? static_cast<ID3D12Resource*>(g_host->flow_texture(depthHandle, nullptr)) : nullptr;
    if ((requireRgb && !rgb) || ((readDepth || needNativeDepth) && !depth))
        throw std::runtime_error("required scene texture is unavailable at the capture point");
    if (g_work.projection)
    {
        if (post) g_cameraResources[2] = rgb;
        else
        {
            g_cameraResources[0] = rgb;
            g_cameraResources[1] = depth;
        }
    }
    if (!post && g_work.depthAudit)
    {
        g_cameraResources[1] = depth;
        g_cameraResources[3] = static_cast<ID3D12Resource*>(g_host->flow_texture(g_modifiedDepth, nullptr));
    }
    if (!readRgb && !readDepth && !g_work.mask && !needDepth && !needRgb) return;
    auto* device = static_cast<ID3D12Device*>(g_host->device());
    if (!device) throw std::runtime_error("game D3D12 device unavailable");
    const auto describe = [](TextureCopy& copy, ID3D12Resource* resource)
    {
        if (!resource) return;
        const auto desc = resource->GetDesc();
        copy.image.width = static_cast<uint32_t>(desc.Width);
        copy.image.height = desc.Height;
    };
    if (readRgb) g_copies[first] = Prepare(device, rgb, false);
    else describe(g_copies[first], rgb);
    if (readDepth) g_copies[first + 1] = Prepare(device, depth, true);
    else describe(g_copies[first + 1], depth);
    if (transparentRgb) {
        g_transparentColorStatus="native_color_unavailable";
        if (rgb) {
            if (g_host->transparent_mask_native_color(g_frame,info.cmdlist,rgb)==0) {
                g_transparentColorStatus="native_color_observed";
                if (!readRgb) try {
                    g_copies[first]=Prepare(device,rgb,false);
                } catch (...) { OmitTransparentRgb("native_color_copy_unavailable"); }
            } else g_transparentColorStatus="native_color_identity_unverified";
        }
    }
    uint64_t total = 0;
    for (const auto& copy : g_copies) total += copy.size;
    const auto fitBudget=[&]() {
        if (total>MaxCaptureBytes && OptionalTransparentRgb() && g_copies[0].buffer) {
            total-=g_copies[0].size;
            OmitTransparentRgb("native_color_image_budget");
        }
    };
    fitBudget();
    if (total > MaxCaptureBytes) throw std::runtime_error("capture exceeds 512 MiB readback limit");
    const auto& color = g_copies[first].image;
    const auto& z = g_copies[first + 1].image;
    if (rgb && depth && (color.width != z.width || color.height != z.height)) {
        if (requireRgb || g_work.projection)
            throw std::runtime_error("RGB and depth dimensions differ; capture rejected without resampling");
        total-=g_copies[first].size;
        OmitTransparentRgb("native_color_extent_mismatch");
    }
    if (post && g_work.mask)
    {
        g_maskInfo = {sizeof(rg_mask_info)};
        const auto &native = g_copies[1].image;
        if (g_host->mask_seal(g_frame, native.width, native.height, info.cmdlist, &g_maskInfo) != 0)
        {
            g_host->mask_snapshot(&g_maskInfo, nullptr, 0);
            char message[320];
            sprintf_s(message,
                      "NPC mask snapshot failed: status=%u graph_verified=%u clear_recorded=%u mask_frame=%llu "
                      "rgb_frame=%llu mask_size=%ux%u native_size=%ux%u; capture rejected",
                      g_maskInfo.status, g_maskInfo.graph_validated, g_maskInfo.clear_recorded, g_maskInfo.frame,
                      g_frame, g_maskInfo.width, g_maskInfo.height, native.width, native.height);
            throw std::runtime_error(message);
        }
        g_copies[4] = Prepare(device, static_cast<ID3D12Resource *>(g_maskInfo.labels), false);
        total += g_copies[4].size + 16; // Sparse status readback accompanies the fifth image marker.
        if (g_work.rendererIdRequested) {
            g_materialRecoveryInfo={sizeof(rg_mask_material_recovery_info)};
            if (g_host->mask_material_recovery(g_frame,&g_materialRecoveryInfo) ||
                g_materialRecoveryInfo.version!=RG_MASK_MATERIAL_RECOVERY_VERSION ||
                g_materialRecoveryInfo.frame!=g_frame)
                throw std::runtime_error("material recovery metadata unavailable");
            if (g_materialRecoveryInfo.labels) {
                if (g_materialRecoveryInfo.width!=native.width || g_materialRecoveryInfo.height!=native.height)
                    throw std::runtime_error("material recovery extent mismatch");
                g_copies[5]=Prepare(device,static_cast<ID3D12Resource*>(g_materialRecoveryInfo.labels),false);
                total+=g_copies[5].size;
            }
        }
        // The extra colour copy has lower priority than either mandatory mask
        // or the previously supported depth-owner recovery proof.
        fitBudget();
        if (g_finalCapture && g_work.rendererIdRequested) {
            if (g_host->mask_depth_owner_replay(g_frame,&g_depthOwnerReplayInfo) ||
                g_depthOwnerReplayInfo.version!=RG_MASK_DEPTH_OWNER_REPLAY_VERSION ||
                g_depthOwnerReplayInfo.frame!=g_frame || g_depthOwnerReplayInfo.width!=native.width ||
                g_depthOwnerReplayInfo.height!=native.height) {
                g_depthOwnerReplayInfo={sizeof(g_depthOwnerReplayInfo)};g_depthOwnerReplayCopyOmitted=true;
            } else if (g_depthOwnerReplayInfo.labels) {
                try {
                    auto copy=Prepare(device,static_cast<ID3D12Resource*>(g_depthOwnerReplayInfo.labels),false);
                    if (total<=MaxCaptureBytes && copy.size>MaxCaptureBytes-total && OptionalTransparentRgb() && g_copies[0].buffer) {
                        total-=g_copies[0].size;OmitTransparentRgb("native_color_image_budget");
                    }
                    if (total<=MaxCaptureBytes && copy.size<=MaxCaptureBytes-total) {
                        total+=copy.size;
                        g_copies[6]=std::move(copy);
                    } else g_depthOwnerReplayCopyOmitted=true;
                } catch (...) {g_depthOwnerReplayCopyOmitted=true;}
            }
        }
        if (total > MaxCaptureBytes)
            throw std::runtime_error("capture exceeds 512 MiB readback limit");
    }
    if (!g_markerUpload && (g_copies[first].buffer || readDepth || (post && g_work.mask))) PrepareMarkers(device);
    if (g_copies[first].buffer && !g_host->flow_transition(g_rgb,D3D12_RESOURCE_STATE_COPY_SOURCE)) {
        if (readRgb) throw std::runtime_error("RenderFlow could not transition a required color image for copying");
        OmitTransparentRgb("native_color_copy_transition");
    }
    if ((readDepth || (g_work.mask && !post)) && !g_host->flow_transition(depthHandle, D3D12_RESOURCE_STATE_COPY_SOURCE))
        throw std::runtime_error("RenderFlow could not transition a required image for copying");
    auto *commands = static_cast<ID3D12GraphicsCommandList *>(info.cmdlist);
    if (post && g_work.mask)
    {
        auto* status = static_cast<ID3D12Resource*>(g_maskInfo.sparse_status);
        if (!status || status->GetDesc().Dimension != D3D12_RESOURCE_DIMENSION_BUFFER || status->GetDesc().Width != 16)
            throw std::runtime_error("sparse mask GPU status buffer unavailable");
        D3D12_HEAP_PROPERTIES heap{}; heap.Type=D3D12_HEAP_TYPE_READBACK;
        D3D12_RESOURCE_DESC desc{}; desc.Dimension=D3D12_RESOURCE_DIMENSION_BUFFER; desc.Width=16; desc.Height=1;
        desc.DepthOrArraySize=desc.MipLevels=1; desc.SampleDesc.Count=1; desc.Layout=D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        Check(device->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_NONE,&desc,D3D12_RESOURCE_STATE_COPY_DEST,nullptr,IID_PPV_ARGS(&g_sparseStatus)),"Create sparse mask status readback");
        // Before the final image marker: its completion covers this status copy too.
        commands->CopyBufferRegion(g_sparseStatus.Get(),0,status,0,16);
    }
    if (!post && g_work.depthJournal && !g_work.mask)
        g_host->depth_trace_native_point(g_frame, info.cmdlist, depth);
    if (!post && g_work.mask && g_host->mask_scene_copy(g_frame, info.cmdlist, depth) != 0)
        throw std::runtime_error("cannot snapshot native scene depth for synchronized GPU instance resolve");
    if (!post && g_work.rendererId)
    {
        const auto result = g_host->renderer_id_scene_depth(g_frame, info.cmdlist, depth);
        if (result != 0 && result != RG_E_UNAVAILABLE)
            throw std::runtime_error("native renderer ID scene depth observation failed");
    }
    const std::array<ID3D12Resource *, 5> sources{rgb, depth, static_cast<ID3D12Resource *>(g_maskInfo.labels),
        static_cast<ID3D12Resource*>(g_materialRecoveryInfo.labels),static_cast<ID3D12Resource*>(g_depthOwnerReplayInfo.labels)};
    for (size_t i = 0; i < (post ? sources.size() : 2u); ++i)
    {
        const size_t index = i < 2 ? first + i : i + 2;
        if (!g_copies[index].buffer) continue;
        D3D12_TEXTURE_COPY_LOCATION source{};
        source.pResource = sources[i];
        source.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        D3D12_TEXTURE_COPY_LOCATION destination{};
        destination.pResource = g_copies[index].buffer.Get();
        destination.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        destination.PlacedFootprint = g_copies[index].footprint;
        commands->CopyTextureRegion(&destination, 0, 0, 0, &source, nullptr);
        commands->CopyBufferRegion(g_copies[index].buffer.Get(), g_copies[index].markerOffset,
                                   g_markerUpload.Get(), index * sizeof(uint64_t), sizeof(uint64_t));
    }
}

// Clear in StartRender, before any scene groups execute on the GPU. Native
// dimensions were fixed at arm and are checked against native RGB at snapshot.
uint32_t BeginMask(void*, const rg_node_info* info)
{
    std::lock_guard lock(g_mutex);
    if ((!g_work.mask && !g_work.rendererId) || g_state == State::Idle || g_state == State::Failed) return 0;
    if (!g_host || !info || info->declare || !info->cmdlist || info->view != 0) return 0;
    rg_mask_info prepared{sizeof(rg_mask_info)};
    rg_vram_stats stats{}; stats.struct_size=sizeof stats;
    if (g_host->mask_snapshot(&prepared,nullptr,0)==0 && g_host->vram_stats(&stats)==0 && stats.frame==prepared.frame)
    {
        g_host->mask_begin(stats.frame,prepared.width,prepared.height,info->cmdlist);
        // Sparse initialization changes the descriptor heap, including on a failure path.
        return g_work.mask ? RG_PASS_TOUCHED_STATE : 0;
    }
    return 0;
}

// No blending of categorical labels. Match the point-load branch of 2.5
// InitUpscaledDepth: floor(output_integer_pixel * native_size/output_size).
// Every transferred positive label must independently agree with captured post depth.
// Filtered/jittered depth variants may reject pixels; they are never silently filled.
using cvdc::ValidSceneDepth;
using cvdc::DepthAgrees;

cvdc::MaskOwnerState LabelState(uint32_t label)
{
    return !label ? cvdc::MaskOwnerState::Zero : label==UINT32_MAX ? cvdc::MaskOwnerState::Uncertain : cvdc::MaskOwnerState::Positive;
}

void CompareMaskLabels(cvdc::CapturedFrame& frame,cvdc::MaskComparison& summary,
    cvdc::MaskLabelComparison cvdc::NpcMaskTarget::* detail,uint32_t replayLabel,cvdc::MaskOwnerState replayState,
    uint32_t idLabel,cvdc::MaskOwnerState idState)
{
    using cvdc::MaskOwnerState;
    const auto r=static_cast<size_t>(replayState),i=static_cast<size_t>(idState);
    ++summary.pixels[r][i];
    if (replayState==MaskOwnerState::Positive && idState==MaskOwnerState::Positive) {
        auto& replica=frame.instances.targets[replayLabel-1].*detail;
        if (replayLabel==idLabel) { ++summary.samePositiveLabel; ++replica.sameOwner; }
        else {
            ++summary.conflictingPositiveLabels; ++replica.conflictingReplay;
            ++(frame.instances.targets[idLabel-1].*detail).conflictingRendererId;
        }
    } else if (replayState==MaskOwnerState::Positive)
        ++(frame.instances.targets[replayLabel-1].*detail).replayWithIdState[i];
    else if (idState==MaskOwnerState::Positive)
        ++(frame.instances.targets[idLabel-1].*detail).idWithReplayState[r];
}

constexpr bool BackgroundOwnerTag(uint32_t label) noexcept
{
    return (label & RG_RENDERER_ID_BACKGROUND_TAG_BIT) && label!=UINT32_MAX;
}

uint32_t CanonicalRendererIdTag(uint32_t label,bool ownerRaw) noexcept
{
    return ownerRaw && BackgroundOwnerTag(label)?0u:label;
}

void ResolveNativeRendererId(cvdc::CapturedFrame& frame,std::span<const rg_renderer_id_fragment> fragments,
    std::span<const rg_renderer_id_fragment> depthOwners,std::span<uint8_t> depthOwnerRecovered)
{
    auto& image=frame.rendererIdImage;
    const auto& depth=frame.preDlss.depth;
    const auto& replay=frame.npcMask;
    if(!depth.width || !depth.height || depth.fileFormat!=DXGI_FORMAT_R32_FLOAT ||
       fragments.size()!=uint64_t(depth.width)*depth.height || fragments.size()*sizeof(uint32_t)!=depth.pixels.size() ||
       image.pixels.size()!=depth.pixels.size() ||
       replay.fileFormat!=DXGI_FORMAT_R32_UINT || replay.width!=depth.width || replay.height!=depth.height ||
       replay.pixels.size()!=depth.pixels.size() ||
       (!frame.materialRecoveryImage.pixels.empty() && frame.materialRecoveryImage.pixels.size()!=depth.pixels.size()) ||
       (!depthOwners.empty() && depthOwners.size()!=fragments.size()) ||
       (!depthOwnerRecovered.empty() && depthOwnerRecovered.size()!=fragments.size()) ||
       (!frame.depthOwnerReplayImage.pixels.empty() && frame.depthOwnerReplayImage.pixels.size()!=depth.pixels.size()))
        throw std::runtime_error("native renderer ID fragment/depth/replay extent or format mismatch");
    const bool depthOwnerAvailable=frame.rendererId.tagged_draws && frame.rendererIdDepthProof.verified &&
        !depthOwners.empty() && !frame.depthOwnerReplayImage.pixels.empty() &&
        frame.depthOwnerReplay.status==RG_DEPTH_OWNER_REPLAY_RECORDED &&
        frame.depthOwner.scene_resource_id==frame.depthOwnerReplay.scene_dsv_id;
    constexpr size_t tagCapacity=4096;
    std::unordered_map<uint32_t,size_t> background;
    if (frame.rendererIdOwnerRaw && g_work.maskDetails) {
        // Bound the optional histogram independently from the raw diagnostic
        // image. High-bit tags themselves are preserved even at this limit.
        constexpr size_t budget=tagCapacity*(128+sizeof(cvdc::BackgroundTagPixelStats));
        if (!cvdc::ReserveCaptureDiagnosticBytes(g_frame,budget))
            throw std::runtime_error("background owner diagnostic CPU budget exceeded");
        background.reserve(tagCapacity);
        frame.backgroundTagPixels.reserve(tagCapacity);
    }
    const auto& inventory=frame.instances.backgroundOwners;
    if (frame.rendererIdOwnerRaw && inventory.crowdInventoryAvailable) {
        uint64_t previousId=0;
        for (const auto& owner:inventory.owners) {
            if (!owner.id || owner.id<=previousId) throw std::runtime_error("invalid excluded owner inventory order");
            previousId=owner.id;
        }
        const cvdc::InstancedCrowdOwner* previous=nullptr;
        for (const auto& body:inventory.crowdComponents) {
            if (previous && body.id<previous->id) throw std::runtime_error("invalid excluded body inventory order");
            if (previous && body.id==previous->id) {
                if (body.kind!=previous->kind || body.templateHash!=previous->templateHash ||
                    body.registrationGeneration!=previous->registrationGeneration)
                    throw std::runtime_error("conflicting excluded body identity");
            } else {
                const auto found=std::lower_bound(inventory.owners.begin(),inventory.owners.end(),body.id,
                    [](const auto& owner,uint64_t id){return owner.id<id;});
                if (found==inventory.owners.end() || found->id!=body.id || found->kind!=RG_ENTITY_KIND_NON_NPC ||
                    !body.registrationGeneration || found->registrationGeneration!=body.registrationGeneration)
                    throw std::runtime_error("excluded body lacks matching registered owner");
            }
            previous=&body;
        }
    }
    for(size_t i=0;i<fragments.size();++i) {
        const uint32_t encoded=fragments[i].label;
        if (frame.rendererIdOwnerRaw && BackgroundOwnerTag(encoded) && !(encoded & RG_RENDERER_ID_OWNER_TAG_ID_MASK))
            throw std::runtime_error("native renderer ID contains an empty background owner tag");
        if (frame.rendererIdOwnerRaw && BackgroundOwnerTag(encoded)) {
            if (fragments[i].depth_bits==RG_RENDERER_ID_CLEAR_DEPTH_BITS)
                throw std::runtime_error("background owner tag has a clear sentinel");
            uint32_t sceneBits=0;
            std::memcpy(&sceneBits,depth.pixels.data()+i*sizeof(uint32_t),sizeof(sceneBits));
            const bool exact=sceneBits==fragments[i].depth_bits;
            const bool positive=exact && ValidSceneDepth(std::bit_cast<float>(sceneBits));
            if (encoded & RG_RENDERER_ID_CROWD_TAG_BIT) {
                const uint64_t id=encoded & RG_RENDERER_ID_OWNER_TAG_ID_MASK;
                const auto found=std::lower_bound(inventory.crowdComponents.begin(),inventory.crowdComponents.end(),id,
                    [](const auto& owner,uint64_t value){return owner.id<value;});
                if (!inventory.crowdInventoryAvailable || found==inventory.crowdComponents.end() ||
                    found->id!=id || !found->registrationGeneration)
                    throw std::runtime_error("excluded body pixel lacks its captured component owner identity");
                auto tagPixels=&frame.excludedCrowdTagPixels;
                auto verifiedPixels=&frame.verifiedExcludedCrowdPixels;
                auto firstTag=&frame.firstExcludedCrowdTag;
                if (found->kind==cvdc::ExcludedBodyKind::PreparedBody) {
                    if (!found->templateHash) throw std::runtime_error("prepared body lacks template identity");
                    tagPixels=&frame.preparedBodyTagPixels;
                    verifiedPixels=&frame.verifiedPreparedBodyPixels;
                    firstTag=&frame.firstPreparedBodyTag;
                } else if (found->kind!=cvdc::ExcludedBodyKind::InstancedCrowd) {
                    throw std::runtime_error("excluded body identity has unknown classification");
                }
                ++*tagPixels;
                if (positive) {
                    ++*verifiedPixels;
                    if (!*firstTag) *firstTag=encoded;
                }
            }
            if (g_work.maskDetails) {
                auto found=background.find(encoded);
                if (found==background.end()) {
                    if (frame.backgroundTagPixels.size()<tagCapacity) {
                        found=background.emplace(encoded,frame.backgroundTagPixels.size()).first;
                        frame.backgroundTagPixels.push_back({encoded});
                    } else frame.backgroundTagHistogramTruncated=true;
                }
                if (found!=background.end()) {
                    auto& stats=frame.backgroundTagPixels[found->second];
                    ++stats.pixels;
                    if (exact) ++stats.sceneDepthBitMatches;
                    if (positive) ++stats.positiveDepthBitMatches;
                }
            }
        }
        uint32_t label=CanonicalRendererIdTag(encoded,frame.rendererIdOwnerRaw);
        if(label!=UINT32_MAX && label>frame.instances.targets.size())
            throw std::runtime_error("native renderer ID contains a label outside the target table");
        uint32_t replayLabel=0;
        std::memcpy(&replayLabel,replay.pixels.data()+i*sizeof(uint32_t),sizeof(replayLabel));
        if(replayLabel!=UINT32_MAX && replayLabel>frame.instances.targets.size())
            throw std::runtime_error("native replay mask contains a label outside the target table");
        const auto replayState=LabelState(replayLabel);
        const auto rawLabel=label;
        CompareMaskLabels(frame,frame.rawNativeComparison,&cvdc::NpcMaskTarget::rawNativeComparison,
            replayLabel,replayState,rawLabel,LabelState(rawLabel));
        if (replayLabel && replayLabel <= frame.instances.targets.size()) {
            auto& target=frame.instances.targets[replayLabel-1];
            if (label==UINT32_MAX) ++target.idRawUnknown;
            if (!label) {
                float fragmentDepth=0,sceneDepth=0;
                std::memcpy(&fragmentDepth,&fragments[i].depth_bits,sizeof(float));
                std::memcpy(&sceneDepth,depth.pixels.data()+i*sizeof(float),sizeof(float));
                if (fragments[i].depth_bits==RG_RENDERER_ID_CLEAR_DEPTH_BITS) ++target.idZeroClear;
                else if (!ValidSceneDepth(fragmentDepth) || !ValidSceneDepth(sceneDepth)) ++target.idZeroInvalidDepth;
                else if (DepthAgrees(fragmentDepth,sceneDepth)) ++target.idZeroBackgroundMatch;
                else ++target.idZeroBackgroundMismatch;
                // Compare exact label-zero occurrences at the known shader
                // period and its neighbours, within the same replay NPC.
                const auto x=i%depth.width,y=i/depth.width;
                const auto sample=[&](size_t neighbour,uint64_t& compared,uint64_t& repeated) {
                    uint32_t other=0;
                    std::memcpy(&other,replay.pixels.data()+neighbour*sizeof(uint32_t),sizeof(other));
                    if (other!=replayLabel) return;
                    ++compared;
                    if (!CanonicalRendererIdTag(fragments[neighbour].label,frame.rendererIdOwnerRaw)) ++repeated;
                };
                for (uint32_t s=0;s<3;++s) {
                    const auto shift=63u+s;
                    if (x+shift<depth.width) sample(i+shift,target.idZeroXCompared[s],target.idZeroXRepeated[s]);
                    if (y+shift<depth.height) sample(i+size_t(shift)*depth.width,target.idZeroYCompared[s],target.idZeroYRepeated[s]);
                }
            }
        }
        if(label && label!=UINT32_MAX) {
            ++frame.rendererIdCandidates;
            float fragmentDepth=0,sceneDepth=0;
            std::memcpy(&fragmentDepth,&fragments[i].depth_bits,sizeof(float));
            std::memcpy(&sceneDepth,depth.pixels.data()+i*sizeof(float),sizeof(float));
            if(DepthAgrees(fragmentDepth,sceneDepth))++frame.rendererIdDepthMatched;
            else if(!ValidSceneDepth(fragmentDepth) || !ValidSceneDepth(sceneDepth)) {
                ++frame.rendererIdInvalidDepth;label=UINT32_MAX;
            } else {
                // With coarse shading, SV_Position.z can be shared by fine
                // pixels with distinct DSV depths. The independently resolved
                // replay has tested this exact native pixel and its NPC against
                // the captured scene depth. Only agreement on the same label
                // is evidence to retain a mismatching original MRT tag.
                if(replayLabel==label) {
                    if(sceneDepth>fragmentDepth)++frame.rendererIdReplayNearer;
                    else ++frame.rendererIdReplayFarther;
                } else {
                    if(sceneDepth>fragmentDepth)++frame.rendererIdNearerScene;
                    else ++frame.rendererIdFartherScene;
                    label=UINT32_MAX;
                }
            }
            if(label!=UINT32_MAX)++frame.instances.targets[label-1].rendererIdPixels;
        }
        if (!encoded && fragments[i].depth_bits==RG_RENDERER_ID_CLEAR_DEPTH_BITS &&
            replayLabel && replayLabel<=frame.instances.targets.size()) {
            uint32_t proofLabel=0;
            if (!frame.materialRecoveryImage.pixels.empty())
                std::memcpy(&proofLabel,frame.materialRecoveryImage.pixels.data()+i*sizeof(uint32_t),sizeof(proofLabel));
            if (frame.rendererId.tagged_draws && proofLabel==replayLabel) {
                label=replayLabel;
                ++frame.rendererIdMaterialRecovered;
                ++frame.instances.targets[label-1].idMaterialRecovered;
                ++frame.instances.targets[label-1].rendererIdPixels;
            } else {
                if (depthOwnerAvailable) {
                    const auto& depthOwner=depthOwners[i];
                    uint32_t depthProofLabel=0,sceneBits=0;
                    std::memcpy(&depthProofLabel,frame.depthOwnerReplayImage.pixels.data()+i*sizeof(uint32_t),sizeof(uint32_t));
                    std::memcpy(&sceneBits,depth.pixels.data()+i*sizeof(uint32_t),sizeof(uint32_t));
                    if (cvdc::CanRecoverDepthOwner(fragments[i],replayLabel,depthOwner,depthProofLabel,sceneBits,
                        static_cast<uint32_t>(frame.instances.targets.size()))) {
                        label=replayLabel;
                        if (!depthOwnerRecovered.empty()) depthOwnerRecovered[i]=1;
                        ++frame.depthOwnerClearExactReplay;
                        auto& target=frame.instances.targets[replayLabel-1];
                        ++target.idClearDepthOwnerProved;
                        ++target.rendererIdPixels;
                        if (depthOwner.depth_bits==sceneBits) {
                            ++frame.depthOwnerClearExactRaw;
                            ++target.idClearDepthOwnerRawExact;
                        } else ++frame.depthOwnerClearDifferentRaw;
                    }
                }
                if (!label) {
                    ++frame.rendererIdReplayClearUnproved;
                    ++frame.instances.targets[replayLabel-1].idZeroClearUnproved;
                }
            }
        }
        if(label==UINT32_MAX)++frame.rendererIdUnknownPixels;
        const bool rejected=rawLabel && rawLabel!=UINT32_MAX && label==UINT32_MAX;
        if(rejected)++frame.instances.targets[rawLabel-1].idNativeDepthRejected;
        CompareMaskLabels(frame,frame.resolvedNativeComparison,&cvdc::NpcMaskTarget::resolvedNativeComparison,
            replayLabel,replayState,label,rejected?cvdc::MaskOwnerState::DepthRejected:LabelState(label));
        std::memcpy(image.pixels.data()+i*sizeof(label),&label,sizeof(label));
    }
    std::sort(frame.backgroundTagPixels.begin(),frame.backgroundTagPixels.end(),
        [](const auto& a,const auto& b){return a.tag<b.tag;});
}

void QueryDepthOwner(cvdc::CapturedFrame& frame)
{
    if (!g_finalCapture || !g_work.rendererIdRequested) return;
    auto& observed=frame.depthOwner;
    const auto query=g_host->renderer_id_depth_owner_observation(g_frame,&observed,nullptr,0);
    if (query==RG_E_UNAVAILABLE) {frame.depthOwnerStatus="host_unavailable";return;}
    if (query || observed.version!=RG_RENDERER_ID_DEPTH_OWNER_VERSION || observed.frame!=g_frame ||
        observed.status>RG_ID_DEPTH_OWNER_UNAVAILABLE || observed.reason>RG_ID_DEPTH_OWNER_LIMIT || observed.reserved ||
        observed.graph_verified>1 || observed.npc_tagged_draws>observed.instrumented_draws ||
        observed.unknown_owner_draws>observed.instrumented_draws) {
        frame.depthOwnerStatus="invalid_metadata";return;
    }
    if (observed.status!=RG_ID_DEPTH_OWNER_OBSERVED) {frame.depthOwnerStatus="observation_unavailable";return;}
    const auto& depth=frame.preDlss.depth;
    if (observed.reason!=RG_ID_DEPTH_OWNER_NONE || !observed.graph_verified || !observed.instrumented_draws ||
        !observed.scene_resource_id || observed.scene_resource_id!=observed.draw_resource_id ||
        (frame.rendererIdDepthProof.scene_resource_id && observed.scene_resource_id!=frame.rendererIdDepthProof.scene_resource_id) ||
        observed.width!=depth.width || observed.height!=depth.height || depth.fileFormat!=DXGI_FORMAT_R32_FLOAT ||
        depth.pixels.size()!=uint64_t(depth.width)*depth.height*sizeof(uint32_t)) {
        frame.depthOwnerStatus="invalid_scene_provenance";return;
    }
    if (!frame.depthOwnerReplayImage.pixels.empty() && frame.depthOwnerReplay.scene_dsv_id!=observed.scene_resource_id) {
        frame.depthOwnerStatus="replay_source_mismatch";return;
    }
    frame.depthOwnerStatus="observed_metadata";
}

std::vector<rg_renderer_id_fragment> ReadDepthOwner(cvdc::CapturedFrame& frame,uint64_t& total,uint64_t reserved)
{
    if (std::strcmp(frame.depthOwnerStatus,"observed_metadata")!=0) return {};
    const auto& observed=frame.depthOwner;
    const auto& depth=frame.preDlss.depth;
    const uint64_t count=uint64_t(depth.width)*depth.height,bytes=count*sizeof(rg_renderer_id_fragment);
    if (total>MaxCaptureBytes || reserved>MaxCaptureBytes-total || bytes>MaxCaptureBytes-total-reserved) {
        frame.depthOwnerStatus="image_budget";return {};
    }
    std::vector<rg_renderer_id_fragment> fragments;
    try {fragments.resize(size_t(count));}
    catch (const std::bad_alloc&) {frame.depthOwnerStatus="image_budget";return {};}
    rg_renderer_id_depth_owner_observation copied{sizeof(copied)};
    const auto result=g_host->renderer_id_depth_owner_observation(g_frame,&copied,fragments.data(),bytes);
    if (result || copied.version!=observed.version || copied.frame!=observed.frame || copied.status!=observed.status ||
        copied.reason!=observed.reason || copied.width!=observed.width || copied.height!=observed.height ||
        copied.graph_verified!=observed.graph_verified || copied.draw_resource_id!=observed.draw_resource_id ||
        copied.scene_resource_id!=observed.scene_resource_id || copied.instrumented_draws!=observed.instrumented_draws ||
        copied.npc_tagged_draws!=observed.npc_tagged_draws || copied.skipped_draws!=observed.skipped_draws ||
        copied.unknown_owner_draws!=observed.unknown_owner_draws) {
        frame.depthOwnerStatus="copy_unverified";return {};
    }
    for (size_t i=0;i<fragments.size();++i) {
        const auto& fragment=fragments[i];
        if (!fragment.label || fragment.label==UINT32_MAX) continue;
        if (fragment.label>frame.instances.targets.size()) {
            frame.depthOwnerRawPositive=frame.depthOwnerRawExact=0;frame.depthOwnerStatus="invalid_label";return {};
        }
        ++frame.depthOwnerRawPositive;
        uint32_t sceneBits=0;std::memcpy(&sceneBits,depth.pixels.data()+i*sizeof(sceneBits),sizeof(sceneBits));
        if (fragment.depth_bits==sceneBits && ValidSceneDepth(std::bit_cast<float>(sceneBits))) ++frame.depthOwnerRawExact;
    }
    total+=bytes;
    frame.depthOwnerStatus="observed";
    return fragments;
}

void ReadRendererId(cvdc::CapturedFrame& frame,std::vector<uint8_t>& depthOwnerRecovered)
{
    constexpr uint32_t available = 3, unavailable = 4;
    auto& info = frame.rendererId;
    frame.rendererIdOwnerRaw=g_finalCapture && (g_work.maskDetails || g_work.excludedCrowdFilter);
    auto reader=frame.rendererIdOwnerRaw?g_host->renderer_id_fragments_owner_raw:g_host->renderer_id_fragments_raw;
    auto query=reader(g_frame,&info,nullptr,0);
    if (g_work.excludedCrowdFilter) frame.excludedCrowdEvidenceStatus="raw_unavailable";
    if (query==RG_E_UNAVAILABLE && !g_work.rendererIdRequested) return;
    if (frame.rendererIdOwnerRaw && query==RG_E_UNAVAILABLE) {
        frame.rendererIdOwnerRaw=false;
        reader=g_host->renderer_id_fragments_raw;
        info={sizeof(info)};
        query=reader(g_frame,&info,nullptr,0);
    }
    const uint32_t expectedVersion=frame.rendererIdOwnerRaw?RG_RENDERER_ID_OWNER_RAW_VERSION:RG_RENDERER_ID_FRAGMENT_RAW_VERSION;
    if (query != 0 || info.version != expectedVersion || info.frame != g_frame ||
        (info.status != available && info.status != unavailable))
        throw std::runtime_error("native renderer ID metadata/readback failed: result=" + std::to_string(query) +
            " status=" + std::to_string(info.status) + " reason=" + std::to_string(info.reason));
    auto& proof = frame.rendererIdDepthProof;
    const auto proofReader=frame.rendererIdOwnerRaw?g_host->renderer_id_owner_raw_depth_proof:g_host->renderer_id_depth_proof;
    const auto proofResult = proofReader(g_frame,&proof);
    if (proofResult != 0 || proof.version != RG_RENDERER_ID_DEPTH_PROOF_VERSION || proof.frame != g_frame ||
        proof.verified > 1 || proof.pre_graph_verified > 1 || proof.source_observed > 1 ||
        proof.reason > RG_RENDERER_ID_DEPTH_SOURCE_LAYOUT ||
        bool(proof.verified) != (proof.reason == RG_RENDERER_ID_DEPTH_OK) ||
        proof.differing_dsv_draws > proof.instrumented_draws ||
        (proof.verified && (!proof.pre_graph_verified || !proof.source_observed || !proof.scene_resource_id ||
            proof.scene_resource_id != proof.draw_resource_id || proof.differing_dsv_draws ||
            proof.instrumented_draws < uint64_t(info.tagged_draws) + info.background_draws)))
        throw std::runtime_error("native renderer ID depth identity proof is inconsistent");
    if (g_work.excludedCrowdFilter && frame.rendererIdOwnerRaw) frame.excludedCrowdDepthProof=proof;
    QueryDepthOwner(frame);
    bool acceptEmpty=false;
    if (g_work.rendererIdRequested && !info.tagged_draws) {
        auto& observation=frame.rendererIdEmpty;
        frame.rendererIdEmptyPolicy="raw_observation_unavailable";
        const auto result=g_host->renderer_id_empty_observation(g_frame,&observation,nullptr,0);
        if (result==0) {
            if (observation.version!=RG_RENDERER_ID_EMPTY_OBSERVATION_VERSION || observation.frame!=g_frame ||
                observation.status<RG_ID_EMPTY_OBSERVED || observation.status>RG_ID_EMPTY_UNAVAILABLE ||
                observation.reason>RG_ID_EMPTY_POSITIVE_FRAGMENT || observation.owner_raw>1 ||
                observation.pre_graph_verified>1 || observation.source_observed>1 ||
                (observation.status==RG_ID_EMPTY_OBSERVED)!=(observation.reason==RG_ID_EMPTY_NONE))
                throw std::runtime_error("invalid empty renderer ID observation metadata");
            if (observation.status==RG_ID_EMPTY_OBSERVED) {
                const uint64_t pixelCount=uint64_t(info.width)*info.height;
                if (!pixelCount || !observation.pre_graph_verified || !observation.source_observed ||
                    !observation.scene_resource_id || observation.width!=info.width || observation.height!=info.height ||
                    observation.scene_resource_id!=proof.scene_resource_id ||
                    observation.instrumented_draws!=proof.instrumented_draws || observation.draw_resource_id!=proof.draw_resource_id ||
                    observation.positive_pixels || observation.clear_pixels>pixelCount || observation.background_pixels>pixelCount ||
                    observation.unknown_pixels>pixelCount || observation.npc_skipped_draws>info.skipped_draws ||
                    observation.unknown_skipped_draws>info.skipped_draws ||
                    observation.clear_pixels+observation.background_pixels+observation.unknown_pixels!=pixelCount)
                    throw std::runtime_error("inconsistent empty renderer ID observation");
            }
            const auto restriction=cvdc::EmptyRendererIdPolicy(observation,frame.instances.registrySnapshotComplete,
                frame.instances.registryStable,frame.instances.available && frame.instances.observedFrame==g_frame,
                !frame.instances.targets.empty(),frame.instances.statusFlags,frame.instances.truncated,
                frame.maskInfo.status==3 && !frame.npcMask.pixels.empty(),frame.maskVisiblePixels,
                frame.maskAmbiguousPixels,frame.maskInfo.skipped_ranges);
            acceptEmpty=!restriction;
            frame.rendererIdEmptyPolicy=acceptEmpty?"observed_no_positive_npc":restriction;
        } else if (result!=RG_E_UNAVAILABLE) {
            throw std::runtime_error("empty renderer ID observation query failed: result="+std::to_string(result));
        }
    }
    const bool ownerRawDepthVerified=frame.rendererIdOwnerRaw && proof.verified && info.status==available;
    if (info.status == unavailable && !acceptEmpty) return;
    if (!proof.verified && !acceptEmpty) {
        if (g_work.excludedCrowdFilter) frame.excludedCrowdEvidenceStatus="depth_unverified";
        return;
    }

    if (!frame.materialRecoveryImage.pixels.empty() && frame.materialRecovery.scene_dsv_id!=proof.scene_resource_id)
        throw std::runtime_error("native material recovery and renderer ID refer to different scene resources");
    const auto& depth = frame.preDlss.depth;
    if (!(info.flags & RG_RENDERER_ID_PARTIAL))
        throw std::runtime_error("native renderer ID did not report partial coverage");
    if (!info.width || !info.height || info.width != depth.width || info.height != depth.height ||
        info.width > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION || info.height > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION)
        throw std::runtime_error("native renderer ID and source depth dimensions differ");
    const auto rowBytes = static_cast<uint32_t>(info.width * sizeof(uint32_t));
    const uint64_t imageBytes = uint64_t(rowBytes) * info.height;
    const uint64_t fragmentCount=uint64_t(info.width)*info.height;
    const uint64_t fragmentBytes=fragmentCount*sizeof(rg_renderer_id_fragment);
    if(depth.fileFormat!=DXGI_FORMAT_R32_FLOAT || depth.pixels.size()!=imageBytes)
        throw std::runtime_error("native renderer ID visibility requires complete float32 scene depth");
    const auto postDepthBytes = frame.postDlss.depth.pixels.size();
    uint64_t total = imageBytes + fragmentBytes + postDepthBytes * (uint64_t(g_work.postMaskImage) + uint64_t(g_work.postRendererIdImage)) +
        frame.dlssInputDepth.pixels.size() +
        frame.hairSourceImage.pixels.size() + frame.materialRecoveryImage.pixels.size() + (g_work.mask ? 16 : 0);
    for (size_t i=0;i<6;++i) total += g_copies[i].size;
    if (total>MaxCaptureBytes && OptionalTransparentRgb() && g_copies[0].buffer) {
        total-=g_copies[0].size;
        OmitTransparentRgb("native_color_image_budget");
        std::vector<uint8_t>().swap(frame.preDlss.rgb.pixels);
    }
    if (total > MaxCaptureBytes) {
        if (g_work.rendererIdRequested) throw std::runtime_error("native renderer ID exceeds the capture image budget");
        frame.excludedCrowdEvidenceStatus="image_budget";
        return;
    }
    const uint64_t depthOwnerCharge=g_copies[6].size+frame.depthOwnerReplayImage.pixels.size();
    if (depthOwnerCharge>MaxCaptureBytes-total && OptionalTransparentRgb() && g_copies[0].buffer) {
        total-=g_copies[0].size;
        OmitTransparentRgb("native_color_image_budget");
        std::vector<uint8_t>().swap(frame.preDlss.rgb.pixels);
    }
    if (depthOwnerCharge>MaxCaptureBytes-total) {
        if (g_copies[6].buffer) g_host->retire(g_copies[6].buffer.Detach());
        g_copies[6]={};frame.depthOwnerReplayImage={};frame.depthOwnerReplayCopyOmitted=true;
    } else total+=depthOwnerCharge;

    auto& image = frame.rendererIdImage;
    image.pixels.resize(imageBytes);
    std::vector<rg_renderer_id_fragment> fragments(fragmentCount);
    if (acceptEmpty) {
        rg_renderer_id_empty_observation copied{sizeof(copied)};
        const auto& expected=frame.rendererIdEmpty;
        const auto result=g_host->renderer_id_empty_observation(g_frame,&copied,fragments.data(),fragmentBytes);
        if (result || copied.version!=expected.version || copied.frame!=expected.frame || copied.status!=expected.status ||
            copied.reason!=expected.reason || copied.width!=expected.width || copied.height!=expected.height ||
            copied.scene_resource_id!=expected.scene_resource_id || copied.draw_resource_id!=expected.draw_resource_id ||
            copied.instrumented_draws!=expected.instrumented_draws || copied.pre_graph_verified!=expected.pre_graph_verified ||
            copied.source_observed!=expected.source_observed || copied.owner_raw!=expected.owner_raw ||
            copied.clear_pixels!=expected.clear_pixels || copied.background_pixels!=expected.background_pixels ||
            copied.unknown_pixels!=expected.unknown_pixels || copied.positive_pixels!=expected.positive_pixels ||
            copied.npc_skipped_draws!=expected.npc_skipped_draws || copied.unknown_skipped_draws!=expected.unknown_skipped_draws)
            throw std::runtime_error("empty renderer ID observation changed during pixel copy");
        frame.rendererIdOwnerRaw=bool(copied.owner_raw);
        frame.rendererIdEmptyAccepted=true;
    } else {
        rg_renderer_id_mask_info copied{sizeof(copied)};
        const auto result = reader(g_frame, &copied, fragments.data(), fragmentBytes);
        if (result != 0 || copied.version != info.version || copied.frame != info.frame ||
            copied.status != info.status || copied.width != info.width || copied.height != info.height ||
            copied.flags != info.flags || copied.reason != info.reason || copied.tagged_draws != info.tagged_draws ||
            copied.background_draws != info.background_draws || copied.skipped_draws != info.skipped_draws)
            throw std::runtime_error("native renderer ID pixel copy failed: result=" + std::to_string(result) +
                " reason=" + std::to_string(copied.reason));
        info = copied;
    }
    image.width = info.width;
    image.height = info.height;
    image.sourceFormat = image.footprintFormat = DXGI_FORMAT_R32G32_UINT;
    image.fileFormat = DXGI_FORMAT_R32_UINT;
    image.rowBytes = rowBytes;
    // Surface recovery is needed for either selected ID output regardless of
    // whether the user requests the optional raw diagnostic files.
    const bool canRecover=proof.verified && info.tagged_draws && frame.depthOwnerProofPixels && !frame.depthOwnerReplayImage.pixels.empty();
    const uint64_t markBytes=canRecover && g_work.postRendererIdVisibility?fragmentCount:0;
    auto depthOwners=(canRecover || (g_finalCapture && g_work.maskDetails))?
        ReadDepthOwner(frame,total,markBytes):std::vector<rg_renderer_id_fragment>{};
    if (!depthOwners.empty() && markBytes) {
        try {depthOwnerRecovered.resize(size_t(markBytes));total+=markBytes;}
        catch (const std::bad_alloc&) {
            total-=depthOwners.size()*sizeof(rg_renderer_id_fragment);
            std::vector<rg_renderer_id_fragment>().swap(depthOwners);
            frame.depthOwnerStatus="image_budget";
        }
    }
    ResolveNativeRendererId(frame,fragments,depthOwners,depthOwnerRecovered);
    // The verified staging copy is no longer needed, even when its decoded
    // diagnostic image will be saved. Prioritize existing raw DDS files.
    total-=g_copies[6].size;
    if (g_copies[6].buffer) g_host->retire(g_copies[6].buffer.Detach());
    g_copies[6]={};
    if (acceptEmpty && (frame.rendererIdCandidates || frame.rendererIdUnknownPixels!=frame.rendererIdEmpty.unknown_pixels))
        throw std::runtime_error("empty renderer ID pixel counts changed on resolve");
    frame.excludedCrowdEvidenceAvailable=g_work.excludedCrowdFilter && ownerRawDepthVerified &&
        frame.instances.backgroundOwners.crowdInventoryAvailable;
    if (g_work.excludedCrowdFilter) frame.excludedCrowdEvidenceStatus=frame.excludedCrowdEvidenceAvailable?
        "observed":"inventory_or_raw_unavailable";
    if (g_finalCapture && g_work.maskDetails && g_work.rendererIdRequested) {
        // Recovery already consumed the original prepass tag. If necessary,
        // release it before the previously supported material raw DDS.
        if (fragmentBytes>MaxCaptureBytes-total && !depthOwners.empty()) {
            total-=depthOwners.size()*sizeof(rg_renderer_id_fragment);
            std::vector<rg_renderer_id_fragment>().swap(depthOwners);
            frame.depthOwnerRawFileOmitted=true;
        }
        if (fragmentBytes>MaxCaptureBytes-total && !frame.depthOwnerReplayImage.pixels.empty()) {
            total-=frame.depthOwnerReplayImage.pixels.size();
            frame.depthOwnerReplayImage={};frame.depthOwnerReplayFileOmitted=true;
        }
        if (fragmentBytes>MaxCaptureBytes-total) frame.rendererIdRawBudgetOmitted=true;
        else {
            auto& raw=frame.rendererIdRawImage;
            try {
                raw.pixels.resize(size_t(fragmentBytes));
                std::memcpy(raw.pixels.data(),fragments.data(),size_t(fragmentBytes));
                raw.width=info.width;raw.height=info.height;raw.rowBytes=info.width*sizeof(rg_renderer_id_fragment);
                raw.sourceFormat=raw.footprintFormat=raw.fileFormat=DXGI_FORMAT_R32G32_UINT;
                total+=fragmentBytes;
            }
            catch (const std::bad_alloc&) { frame.rendererIdRawBudgetOmitted=true; }
        }
        if (!depthOwners.empty()) {
            const uint64_t bytes=depthOwners.size()*sizeof(rg_renderer_id_fragment);
            if (bytes>MaxCaptureBytes-total) frame.depthOwnerRawFileOmitted=true;
            else {
                auto& raw=frame.depthOwnerRawImage;
                try {
                    raw.pixels.resize(size_t(bytes));
                    std::memcpy(raw.pixels.data(),depthOwners.data(),size_t(bytes));
                    raw.width=info.width;raw.height=info.height;raw.rowBytes=info.width*sizeof(rg_renderer_id_fragment);
                    raw.sourceFormat=raw.footprintFormat=raw.fileFormat=DXGI_FORMAT_R32G32_UINT;
                } catch (const std::bad_alloc&) {frame.depthOwnerRawFileOmitted=true;}
            }
        }
    } else {
        frame.depthOwnerReplayImage={};
    }
    if (info.version==RG_RENDERER_ID_OWNER_RAW_VERSION && !info.tagged_draws) {
        // A raw background-only certificate can drive the crowd filter. It
        // must not turn a missing legacy NPC ID mask into an available one.
        rg_renderer_id_mask_info legacy{sizeof(legacy)};
        rg_renderer_id_depth_proof legacyProof{sizeof(legacyProof)};
        if (g_host->renderer_id_fragments_raw(g_frame,&legacy,nullptr,0) ||
            legacy.version!=RG_RENDERER_ID_FRAGMENT_RAW_VERSION || legacy.frame!=g_frame || legacy.status!=unavailable ||
            g_host->renderer_id_depth_proof(g_frame,&legacyProof) || legacyProof.version!=RG_RENDERER_ID_DEPTH_PROOF_VERSION ||
            legacyProof.frame!=g_frame || legacyProof.verified)
            throw std::runtime_error("unexpected legacy NPC status for raw background-only renderer ID");
        info=legacy;
        proof=legacyProof;
        if (!frame.rendererIdEmptyAccepted) image={};
    }
}

void CompareCoverageMaterialProbe(const cvdc::CapturedFrame& frame,const rg_coverage_material_probe_summary& probe,
                                  cvdc::CoverageMaterialComparison& out)
{
    if (!probe.probe_token) return;
    const auto& native=frame.preDlss.depth;const auto& post=frame.postDlss.depth;
    const auto validImage=[](const cvdc::FrameImage& image,uint32_t format) {
        return image.fileFormat==format && image.width && image.height && image.pixels.size()==uint64_t(image.width)*image.height*4;
    };
    if (probe.left>native.width || probe.top>native.height || probe.width>native.width-probe.left || probe.height>native.height-probe.top) return;
    const bool color=probe.status==RG_COVERAGE_PROBE_COMPLETED;
    const auto* delta=probe.pass==RG_COVERAGE_TRANSPARENT?probe.target0_finite_rgb_delta_rows:probe.changed_union_rows;
    const auto sameMaskExtent=[&](const cvdc::FrameImage& image) {
        return validImage(image,DXGI_FORMAT_R32_UINT) && image.width==native.width && image.height==native.height;
    };
    out.replayEvaluated=color && sameMaskExtent(frame.npcMask);
    out.rendererIdEvaluated=color && sameMaskExtent(frame.rendererIdImage);
    out.nativeDepthEvaluated=probe.depth_roi_status==RG_COVERAGE_DEPTH_ROI_COMPLETED && validImage(native,DXGI_FORMAT_R32_FLOAT);
    out.postDepthEvaluated=out.nativeDepthEvaluated && color && validImage(post,DXGI_FORMAT_R32_FLOAT);
    const auto countLabel=[&](const cvdc::FrameImage& image,size_t offset,std::array<uint32_t,4>& counts) {
        uint32_t label=0;std::memcpy(&label,image.pixels.data()+offset,4);
        const uint32_t index=label==probe.npc_label?0u:!label?1u:label==UINT32_MAX?2u:3u;
        ++counts[index];
    };
    std::array<uint8_t,RG_COVERAGE_MATERIAL_PROBE_EXTENT*RG_COVERAGE_MATERIAL_PROBE_EXTENT> deltaPositive{};
    for (uint32_t y=0;y<probe.height;++y) for (uint32_t x=0;x<probe.width;++x) {
        const auto offset=(size_t(probe.top+y)*native.width+probe.left+x)*4;
        const bool changed=color && ((delta[y]>>x)&1u);
        if (changed) {
            ++out.deltaPixels;
            if (out.replayEvaluated) countLabel(frame.npcMask,offset,out.replayDeltaLabels);
            if (out.rendererIdEvaluated) countLabel(frame.rendererIdImage,offset,out.rendererIdDeltaLabels);
        }
        if (!out.nativeDepthEvaluated) continue;
        ++out.nativeDepthCompared;
        const auto index=y*RG_COVERAGE_MATERIAL_PROBE_EXTENT+x;
        uint32_t geometry=0;std::memcpy(&geometry,native.pixels.data()+offset,4);
        if (probe.depth_pre_bits[index]!=geometry || probe.depth_post_bits[index]!=geometry) continue;
        ++out.nativeDepthExact;if(changed)++out.deltaNativeExact;
        const float value=std::bit_cast<float>(geometry);
        if (ValidSceneDepth(value)) {
            ++out.nativePositiveExact;
            if(changed){++out.deltaNativePositiveExact;deltaPositive[index]=1;}
        } else if (value==0.0f) {
            ++out.nativeClearExact;if(changed)++out.deltaNativeClearExact;
        }
    }
    if (!out.postDepthEvaluated || !out.deltaNativePositiveExact) return;
    // Use the identical source-index convention as BuildPostMasks. Only the
    // bounded ROI is visited; this does not promote or modify an owner label.
    const float scaleX=float(native.width)/post.width,scaleY=float(native.height)/post.height;
    const auto sourceX=[&](uint32_t x){return std::min(static_cast<uint32_t>(float(x)*scaleX),native.width-1);};
    uint32_t xBegin=0,xEnd=0;
    while(xBegin<post.width && sourceX(xBegin)<probe.left)++xBegin;
    xEnd=xBegin;while(xEnd<post.width && sourceX(xEnd)<probe.left+probe.width)++xEnd;
    for(uint32_t y=0;y<post.height;++y) {
        const auto sy=std::min(static_cast<uint32_t>(float(y)*scaleY),native.height-1);
        if(sy<probe.top)continue;
        if(sy>=probe.top+probe.height)break;
        for(uint32_t x=xBegin;x<xEnd;++x) {
            const auto sx=sourceX(x),index=(sy-probe.top)*RG_COVERAGE_MATERIAL_PROBE_EXTENT+sx-probe.left;
            if(!deltaPositive[index])continue;
            ++out.postMappedDeltaPositive;
            float value=0;std::memcpy(&value,post.pixels.data()+(size_t(y)*post.width+x)*4,4);
            if(DepthAgrees(std::bit_cast<float>(probe.depth_pre_bits[index]),value))++out.postDepthAgreed;
        }
    }
}
int32_t ReadSrvRegistry(rg_srv_registry_stats_v2& stats)
{
    stats={sizeof(stats)};
    const auto result=g_host->srv_registry_diagnostics_v2(&stats);
    if (!result && (stats.version!=RG_SRV_REGISTRY_DIAGNOSTIC_V2_VERSION || stats.struct_size!=sizeof(stats) ||
        stats.legacy.version!=RG_SRV_REGISTRY_DIAGNOSTIC_VERSION || stats.legacy.struct_size!=sizeof(stats.legacy) ||
        stats.legacy.noise_views>4096 || stats.legacy.material_views>65536 || !stats.depth_view_limit ||
        stats.depth_views>stats.depth_view_limit || stats.pair_count>RG_SRV_OVERLAP_PAIR_CAPACITY ||
        stats.pair_count+stats.dropped_pairs!=stats.overlapping_range_pairs ||
        stats.disjoint_slot_pairs+stats.shared_slot_pairs!=stats.overlapping_range_pairs))
        throw std::runtime_error("SRV registry diagnostics version invalid");
    return result;
}

std::optional<uint64_t> ReadSrvProvenanceEpoch()
{
    rg_srv_registry_stats_v2 stats{};
    if(ReadSrvRegistry(stats)!=0) return std::nullopt;
    return stats.provenance_epoch;
}

void RevokeSrvEvidence(cvdc::CapturedFrame& frame,rg_camera_depth& depth)
{
    if(frame.hairSource.verified) {
        frame.hairSource.verified=0;frame.hairSource.reason=RG_HAIR_T0_VIEW_UNKNOWN;
        frame.hairSource.native_scene_resource_match=0;frame.hairSourceImage={};
    }
    if(depth.producer_input_resource_matches || depth.producer_input_snapshot_verified || depth.producer_chain_verified || depth.correction_verified) {
        depth.producer_input_resource_matches=0;depth.producer_input_snapshot_verified=0;
        depth.producer_input_matches_geometry=0;depth.geometry_snapshot_relation=0;
        depth.producer_chain_verified=0;depth.correction_verified=0;
        depth.producer_reason=depth.producer_chain_reason=RG_DEPTH_AUDIT_T0_DESCRIPTOR_UNKNOWN;
        frame.modifyDepthDifference={};
    }
    if(frame.depthTrace.available) {
        frame.depthTrace.available=0;frame.depthTrace.coverage_unknown=1;
        frame.depthTrace.source_allows_uav=0;frame.depthTrace.input_format=0;
        for(auto& event:frame.depthWrites)event.target_matches=0;
    }
    for(auto& row:frame.coverageRows) for(uint32_t i=0;i<row.material_binding_count;++i) {
        auto& binding=row.material_bindings[i];
        if(binding.status!=RG_COVERAGE_SRV_OBSERVED && binding.status!=RG_COVERAGE_SRV_COPY_UNVERIFIED) continue;
        const auto reg=binding.shader_register,tag=binding.flow_tag;
        binding={};binding.shader_register=reg;binding.flow_tag=tag;
        binding.status=RG_COVERAGE_SRV_VIEW_UNKNOWN;
        binding.descriptor_status=8; // NoiseLookupStatus::IdentityFailed, the public diagnostic code.
        if(tag)binding.flow_relation=RG_COVERAGE_SRV_FLOW_UNAVAILABLE;
    }
    for(auto& proof:frame.ditherEvidence) if(proof.noise_status==RG_DITHER_NOISE_COMPLETED) {
        proof.noise_status=RG_DITHER_NOISE_DESCRIPTOR_CHANGED;proof.noise_words=0;
        std::fill(std::begin(proof.noise),std::end(proof.noise),0);
    }
    for (auto& state:frame.ditherStateRows) if (state.resource_id && state.status!=RG_DITHER_STATE_NOT_ATTEMPTED)
        state.status=RG_DITHER_STATE_PROVENANCE_REVOKED;
    for (auto& upload:frame.ditherUploadRows) if (upload.status==RG_DITHER_UPLOAD_VERIFIED) {
        upload.status=RG_DITHER_UPLOAD_REVOKED;
        upload.reason=RG_DITHER_UPLOAD_SOURCE_CHANGED;
    }
}

void ReadCoverageVrsMaps(cvdc::CapturedFrame& frame)
{
    auto& info=frame.coverageVrsMaps;
    const auto rowCount=frame.coverageInfo.row_count;
    const auto validInfo=[&] {
        return info.struct_size==sizeof(info) && info.version==RG_COVERAGE_VRS_MAP_VERSION &&
            info.frame==g_frame && info.row_count==rowCount && info.evidence_count<=RG_COVERAGE_VRS_MAP_CAPACITY;
    };
    if (g_host->coverage_vrs_maps(g_frame,&info,nullptr,0,nullptr,0)!=0 || !validInfo())
        throw std::runtime_error("invalid VRS map diagnostic summary");
    const auto count=info.evidence_count;
    const uint64_t bytes=sizeof(info)+uint64_t(rowCount)*sizeof(rg_coverage_vrs_map_link)+
        uint64_t(count)*sizeof(rg_coverage_vrs_map_evidence);
    if (!cvdc::ReserveCaptureDiagnosticBytes(g_frame,bytes))
        throw std::runtime_error("VRS map diagnostic CPU budget exceeded");
    auto& links=frame.coverageVrsMapLinks;
    auto& evidence=frame.coverageVrsMapEvidence;
    links.resize(rowCount);evidence.resize(count);
    const uint64_t extra=(links.capacity()-rowCount)*sizeof(rg_coverage_vrs_map_link)+
        (evidence.capacity()-count)*sizeof(rg_coverage_vrs_map_evidence);
    if (extra && !cvdc::ReserveCaptureDiagnosticBytes(g_frame,extra))
        throw std::runtime_error("VRS map diagnostic allocation exceeded CPU budget");
    if (g_host->coverage_vrs_maps(g_frame,&info,links.empty()?nullptr:links.data(),rowCount,
            evidence.empty()?nullptr:evidence.data(),count)!=0 || !validInfo() || info.evidence_count!=count)
        throw std::runtime_error("invalid VRS map diagnostic snapshot");
    std::array<bool,RG_COVERAGE_VRS_MAP_CAPACITY> used{};
    for (size_t i=0;i<links.size();++i) {
        const auto& link=links[i];
        const auto& row=frame.coverageRows[i];
        const auto& vrs=frame.coverageVrsRows[i];
        if (link.draw_id!=row.legacy.draw_id || link.recording_generation!=row.legacy.recording_generation ||
            link.image_resource_id!=vrs.image_resource_id || link.status>RG_VRS_MAP_ALIAS_UNKNOWN)
            throw std::runtime_error("invalid VRS map draw link");
        if (link.evidence_index==UINT32_MAX) {
            if (link.status==RG_VRS_MAP_COMPLETED || link.status==RG_VRS_MAP_RECORDING ||
                link.status==RG_VRS_MAP_FENCE_PENDING || link.status==RG_VRS_MAP_MARKER_FAILED || link.status==RG_VRS_MAP_INVALID_RATE)
                throw std::runtime_error("missing VRS map evidence");
            continue;
        }
        if (link.evidence_index>=count) throw std::runtime_error("VRS map index outside snapshot");
        const auto& proof=evidence[link.evidence_index];
        if (proof.draw_id!=link.draw_id || proof.recording_generation!=link.recording_generation ||
            proof.image_resource_id!=link.image_resource_id || proof.status!=link.status ||
            proof.pass!=row.legacy.pass || proof.submission_rank!=row.legacy.submission_rank ||
            proof.member_order!=row.member_order)
            throw std::runtime_error("VRS map evidence does not join source draw");
        used[link.evidence_index]=true;
    }
    for (size_t i=0;i<evidence.size();++i) {
        const auto& proof=evidence[i];
        const bool unmatched=proof.status==RG_VRS_MAP_DRAW_UNMATCHED;
        if (proof.frame!=g_frame || !proof.recording_generation || !proof.image_resource_id ||
            proof.status>RG_VRS_MAP_ALIAS_UNKNOWN || (unmatched?(used[i] || proof.draw_id!=0):(!used[i] || !proof.draw_id)))
            throw std::runtime_error("invalid VRS map identity");
        const auto& state=proof.state_proof;
        if (!proof.state_source || proof.state_source>2 || state.status>3 || proof.status==RG_VRS_MAP_RECORDING ||
            proof.view || proof.source_state!=D3D12_RESOURCE_STATE_SHADING_RATE_SOURCE ||
            proof.viewport_width!=frame.preDlss.depth.width || proof.viewport_height!=frame.preDlss.depth.height ||
            !proof.width || !proof.height || (proof.tile_size!=8 && proof.tile_size!=16 && proof.tile_size!=32) ||
            (proof.state_source==1 && (state.status || state.proof_id)) ||
            (proof.state_source==2 && (!state.proof_id || !state.status || state.recording_generation!=proof.recording_generation ||
                state.state_source!=2 || state.local_state!=proof.source_state || state.first_state!=proof.source_state)))
            throw std::runtime_error("invalid VRS resource state proof");
        if (proof.status!=RG_VRS_MAP_COMPLETED) {
            if (proof.bytes) throw std::runtime_error("unverified VRS map has payload");
            continue;
        }
        if (proof.view || !proof.width || !proof.height || !proof.viewport_width || !proof.viewport_height ||
            (proof.tile_size!=8 && proof.tile_size!=16 && proof.tile_size!=32) ||
            proof.source_state!=D3D12_RESOURCE_STATE_SHADING_RATE_SOURCE || !proof.state_source ||
            (proof.state_source==2 && (!state.proof_id || state.status!=2 || !state.submission_verified ||
                state.state_source!=2 || !state.resolution_edges || state.local_state!=proof.source_state ||
                state.first_state!=proof.source_state || state.resolved_state!=proof.source_state)) ||
            uint64_t(proof.width)*proof.height!=proof.bytes || proof.bytes>RG_COVERAGE_VRS_MAP_BYTES ||
            uint64_t(proof.width)*proof.tile_size<proof.viewport_width ||
            uint64_t(proof.height)*proof.tile_size<proof.viewport_height)
            throw std::runtime_error("invalid completed VRS map extent or state");
        if (!std::all_of(proof.rates,proof.rates+proof.bytes,[](uint8_t rate) {
            return rate==0 || rate==1 || rate==4 || rate==5 || rate==6 || rate==9 || rate==10;
        })) throw std::runtime_error("invalid VRS shading rate payload");
    }
}

bool VerifiedNoiseState(const rg_depth_state_proof& state)
{
    constexpr uint32_t shaderRead=D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE|D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    constexpr uint32_t readStates=shaderRead|D3D12_RESOURCE_STATE_DEPTH_READ|D3D12_RESOURCE_STATE_COPY_SOURCE|D3D12_RESOURCE_STATE_RESOLVE_SOURCE;
    return state.status==2 && state.proof_id && state.submission_verified && state.state_source==2 &&
        state.resolution_edges && state.local_state==shaderRead && state.first_state==shaderRead &&
        (state.resolved_state & shaderRead)==shaderRead && !(state.resolved_state & ~readStates);
}

bool VerifiedNoiseUpload(const rg_dither_upload_row& upload)
{
    const auto mapping=upload.component_mapping;
    const bool mapped=(mapping&D3D12_SHADER_COMPONENT_MAPPING_ALWAYS_SET_BIT_AVOIDING_ZEROMEM_MISTAKES)!=0 &&
        !(mapping&~0x1fffu) && D3D12_DECODE_SHADER_4_COMPONENT_MAPPING(0,mapping)<=5 &&
        D3D12_DECODE_SHADER_4_COMPONENT_MAPPING(1,mapping)<=5 && D3D12_DECODE_SHADER_4_COMPONENT_MAPPING(2,mapping)<=5 &&
        D3D12_DECODE_SHADER_4_COMPONENT_MAPPING(3,mapping)<=5;
    return upload.status==RG_DITHER_UPLOAD_VERIFIED && upload.reason==RG_DITHER_UPLOAD_NONE && mapped &&
        upload.resource_id && upload.upload_generation && upload.list_generation && upload.submission_id &&
        upload.fence_value && upload.copied_slices==64 && upload.payload_bytes==2097152u;
}

void ReadCoverageDiagnostics(cvdc::CapturedFrame& frame)
{
    auto& info=frame.coverageInfo;
    frame.coverageResult=g_host->coverage_diagnostics_v2(g_frame,&info,nullptr,0,nullptr,0,nullptr,0);
    if (frame.coverageResult==RG_E_UNAVAILABLE) return;
    if (frame.coverageResult || info.version!=RG_COVERAGE_DIAGNOSTIC_V2_VERSION || info.frame!=g_frame ||
        info.row_count>RG_COVERAGE_DIAGNOSTIC_CAPACITY || info.dither_count>RG_DITHER_EVIDENCE_CAPACITY || info.graph_status>RG_ID_TRANSPARENT_GRAPH_FAILED)
        throw std::runtime_error("coverage diagnostic summary invalid");
    const auto rowCount=info.row_count,ditherCount=info.dither_count;
    const uint64_t bytes=sizeof(info)+sizeof(frame.srvRegistry)+sizeof(frame.coverageVrs)+sizeof(frame.ditherStateInfo)+sizeof(frame.ditherUploadInfo)+
        uint64_t(rowCount)*(sizeof(rg_coverage_draw_row_v2)+sizeof(rg_coverage_vrs_row))+
        uint64_t(ditherCount)*(sizeof(rg_dither_evidence)+sizeof(rg_dither_state_row)+sizeof(rg_dither_upload_row))+
        sizeof(frame.coverageMaterialProbes)+sizeof(frame.coverageMaterialComparisons);
    if (!cvdc::ReserveCaptureDiagnosticBytes(g_frame,bytes)) throw std::runtime_error("coverage diagnostic CPU budget exceeded");
    frame.coverageRows.resize(rowCount);frame.coverageVrsRows.resize(rowCount);
    frame.ditherEvidence.resize(ditherCount);frame.ditherStateRows.resize(ditherCount);frame.ditherUploadRows.resize(ditherCount);
    const uint64_t extra=(frame.coverageRows.capacity()-rowCount)*sizeof(rg_coverage_draw_row_v2)+
        (frame.coverageVrsRows.capacity()-rowCount)*sizeof(rg_coverage_vrs_row)+
        (frame.ditherEvidence.capacity()-ditherCount)*sizeof(rg_dither_evidence)+
        (frame.ditherStateRows.capacity()-ditherCount)*sizeof(rg_dither_state_row)+
        (frame.ditherUploadRows.capacity()-ditherCount)*sizeof(rg_dither_upload_row);
    if (extra && !cvdc::ReserveCaptureDiagnosticBytes(g_frame,extra)) throw std::runtime_error("coverage diagnostic allocation exceeded CPU budget");
    if (rowCount || ditherCount) {
        frame.coverageResult=g_host->coverage_diagnostics_v2(g_frame,&info,rowCount?frame.coverageRows.data():nullptr,rowCount,
            ditherCount?frame.ditherEvidence.data():nullptr,ditherCount,frame.coverageMaterialProbes.data(),RG_COVERAGE_MATERIAL_PROBE_CAPACITY);
        if (frame.coverageResult || info.version!=RG_COVERAGE_DIAGNOSTIC_V2_VERSION || info.frame!=g_frame ||
            info.row_count!=rowCount || info.dither_count!=ditherCount || info.graph_status>RG_ID_TRANSPARENT_GRAPH_FAILED) throw std::runtime_error("coverage diagnostic snapshot invalid");
    }
    const auto vrsResult=g_host->coverage_vrs_diagnostics(g_frame,&frame.coverageVrs,
        rowCount?frame.coverageVrsRows.data():nullptr,rowCount);
    if (vrsResult || frame.coverageVrs.struct_size!=sizeof(frame.coverageVrs) ||
        frame.coverageVrs.version!=RG_COVERAGE_VRS_VERSION || frame.coverageVrs.frame!=g_frame ||
        frame.coverageVrs.row_count!=rowCount || frame.coverageVrs.reserved)
        throw std::runtime_error("invalid VRS coverage summary");
    constexpr uint32_t vrsComplete=RG_VRS_RATE_KNOWN|RG_VRS_COMBINERS_KNOWN|RG_VRS_IMAGE_KNOWN;
    for (size_t i=0;i<rowCount;++i) {
        const auto& proof=frame.coverageVrsRows[i];const auto& source=frame.coverageRows[i].legacy;
        const bool rate=proof.flags&RG_VRS_RATE_KNOWN,combiners=proof.flags&RG_VRS_COMBINERS_KNOWN;
        const bool image=proof.flags&RG_VRS_IMAGE_KNOWN,present=proof.flags&RG_VRS_IMAGE_PRESENT;
        const auto validRate=[](uint32_t value){return value==0 || value==1 || value==4 || value==5 || value==6 || value==9 || value==10;};
        const uint32_t expected=!proof.flags?(proof.status==RG_VRS_HOOK_UNAVAILABLE?RG_VRS_HOOK_UNAVAILABLE:RG_VRS_BINDING_UNKNOWN):
            (proof.flags&vrsComplete)!=vrsComplete?RG_VRS_STATE_PARTIAL:!present?RG_VRS_NO_IMAGE:
            proof.image_resource_id?RG_VRS_IMAGE_UNREAD:RG_VRS_IMAGE_ID_UNKNOWN;
        if (proof.draw_id!=source.draw_id || proof.recording_generation!=source.recording_generation ||
            proof.reserved || (proof.flags&~15u) || proof.status!=expected || (proof.flags&&!proof.recording_generation) ||
            (rate?!validRate(proof.base_rate):proof.base_rate!=0) ||
            (combiners?(proof.combiners[0]>4 || proof.combiners[1]>4):(proof.combiners[0] || proof.combiners[1])) ||
            (present&&!image) || (proof.image_resource_id&&!present))
            throw std::runtime_error("invalid VRS draw observation");
    }
    ReadCoverageVrsMaps(frame);
    if (g_host->coverage_dither_states(g_frame,&frame.ditherStateInfo,
            ditherCount?frame.ditherStateRows.data():nullptr,ditherCount)!=0 ||
        frame.ditherStateInfo.struct_size!=sizeof(frame.ditherStateInfo) ||
        frame.ditherStateInfo.version!=RG_DITHER_STATE_VERSION || frame.ditherStateInfo.frame!=g_frame ||
        frame.ditherStateInfo.row_count!=ditherCount || frame.ditherStateInfo.reserved)
        throw std::runtime_error("invalid dither state proof summary");
    if (g_host->coverage_dither_uploads(g_frame,&frame.ditherUploadInfo,
            ditherCount?frame.ditherUploadRows.data():nullptr,ditherCount)!=0 ||
        frame.ditherUploadInfo.struct_size!=sizeof(frame.ditherUploadInfo) ||
        frame.ditherUploadInfo.version!=RG_DITHER_UPLOAD_VERSION || frame.ditherUploadInfo.frame!=g_frame ||
        frame.ditherUploadInfo.row_count!=ditherCount || frame.ditherUploadInfo.reserved)
        throw std::runtime_error("invalid dither upload proof summary");
    for (size_t i=0;i<ditherCount;++i) {
        auto& state=frame.ditherStateRows[i];
        auto& upload=frame.ditherUploadRows[i];
        auto& proof=frame.ditherEvidence[i];
        const auto& native=state.native_proof;
        if (upload.frame!=proof.frame || upload.draw_id!=proof.draw_id ||
            (upload.resource_id && upload.resource_id!=proof.noise_resource_id) ||
            upload.status>RG_DITHER_UPLOAD_REVOKED || upload.reason>RG_DITHER_UPLOAD_DEVICE_UNVERIFIED ||
            upload.copied_slices>64 || upload.payload_bytes>2097152u || upload.reserved ||
            (upload.status==RG_DITHER_UPLOAD_VERIFIED && !VerifiedNoiseUpload(upload)))
            throw std::runtime_error("invalid dither texture upload proof");
        if (state.frame!=proof.frame || state.draw_id!=proof.draw_id ||
            state.recording_generation!=proof.recording_generation || state.resource_id!=proof.noise_resource_id ||
            state.status>RG_DITHER_STATE_UPLOAD_REJECTED || state.direct_reason>RG_DITHER_STATE_FORMAT_LOAD_UNSUPPORTED ||
            (state.required_slices!=0 && state.required_slices!=64) || state.known_slices>state.required_slices ||
            state.compatible_slices>state.known_slices ||
            (state.first_unknown_slice!=UINT32_MAX && state.first_unknown_slice>=state.required_slices) ||
            (state.first_incompatible_slice!=UINT32_MAX && state.first_incompatible_slice>=state.required_slices) ||
            native.status>3 || (native.status && native.recording_generation!=state.recording_generation) ||
            (state.status==RG_DITHER_STATE_EXPLICIT &&
             (state.required_slices!=64 || state.known_slices!=64 || state.compatible_slices!=64)) ||
            (state.status==RG_DITHER_STATE_DEFERRED_VERIFIED &&
             (state.required_slices!=64 || !VerifiedNoiseState(native))))
            throw std::runtime_error("invalid dither texture state proof");
        if (state.status==RG_DITHER_STATE_UPLOAD_VERIFIED && !VerifiedNoiseUpload(upload))
            state.status=RG_DITHER_STATE_UPLOAD_REJECTED;
        if (upload.status==RG_DITHER_UPLOAD_VERIFIED && state.status!=RG_DITHER_STATE_UPLOAD_VERIFIED) {
            upload.status=RG_DITHER_UPLOAD_REVOKED;
            upload.reason=RG_DITHER_UPLOAD_SOURCE_CHANGED;
        }
        if (state.status==RG_DITHER_STATE_UPLOAD_VERIFIED &&
            (proof.noise_format!=DXGI_FORMAT_R16G16B16A16_UNORM || proof.noise_first_slice || proof.noise_slices!=64 || proof.noise_mip))
            throw std::runtime_error("verified dither upload is incompatible with the original SRV");
        // The native holder may be invalidated between the two host getters.
        // Keep the constants and image capture; revoke only the optional SRV
        // payload whose proof no longer survives the join.
        if (proof.noise_status==RG_DITHER_NOISE_COMPLETED && state.status!=RG_DITHER_STATE_EXPLICIT &&
            state.status!=RG_DITHER_STATE_DEFERRED_VERIFIED && state.status!=RG_DITHER_STATE_UPLOAD_VERIFIED) {
            proof.noise_status=state.status==RG_DITHER_STATE_PROVENANCE_REVOKED?
                RG_DITHER_NOISE_DESCRIPTOR_CHANGED:RG_DITHER_NOISE_STATE_UNKNOWN;
            proof.noise_words=0;
            std::fill(std::begin(proof.noise),std::end(proof.noise),0);
        }
    }
    for (const auto& proof:frame.ditherEvidence) {
        if (proof.frame!=g_frame || !proof.draw_id || proof.status>RG_DITHER_MARKER_FAILED ||
            proof.noise_status>RG_DITHER_NOISE_IDENTITY_FAILED ||
            (proof.noise_words!=0 && proof.noise_words!=RG_DITHER_NOISE_WORDS) ||
            ((proof.noise_status==RG_DITHER_NOISE_COMPLETED)!=(proof.noise_words==RG_DITHER_NOISE_WORDS)) ||
            (proof.noise_words && (proof.status!=RG_DITHER_COMPLETED || !proof.noise_resource_id || proof.noise_mip!=0 || proof.noise_slices<64)) ||
            (proof.status>=RG_DITHER_RECORDED && !proof.recording_generation))
            throw std::runtime_error("invalid dither GPU evidence");
    }
    for (const auto& full:frame.coverageRows) {
        const auto& row=full.legacy;
        if (!row.draw_id || !row.npc_label || row.npc_label>frame.instances.targets.size() || !row.instances ||
            row.pass<RG_COVERAGE_PREPASS || row.pass>RG_COVERAGE_HAIR_OPAQUE || row.target_count>8 || row.bound_target_count>8 ||
            row.pso_known>1 || row.depth_state_known>1 || row.blend_factor_known>1 || row.stencil_ref_known>1 ||
            row.binding_kind>2 || row.depth_state_reason>RG_ID_TRANSPARENT_DEPTH_STATE_UNVERIFIED || row.depth_flow_proof.status>3 ||
            row.blended_material_analysis>6 || row.depth_flow_status>6 || row.dither_audited>1 || row.replay_status>RG_COVERAGE_REPLAY_GEOMETRY_ONLY ||
            row.replay_reason>=RG_MASK_REASON_COUNT || row.replay_qualification>RG_MASK_SHADER_OPAQUE_SOLID_CLASS ||
            (row.replay_status==1 && (!row.replay_qualification || row.replay_reason)) ||
            (row.replay_status==2 && (!row.replay_reason || row.replay_qualification)) ||
            (row.replay_status==RG_COVERAGE_REPLAY_GEOMETRY_ONLY && (row.replay_qualification!=RG_MASK_SHADER_DEPTH_VS_ONLY || row.replay_reason || full.depth_replay_analysis!=1)) ||
            (full.geometry_recorded && row.replay_status!=RG_COVERAGE_REPLAY_GEOMETRY_ONLY) ||
            ((row.depth_flow_status==1)!=(row.depth_flow_tag!=0)) ||
            (row.depth_flow_proof.status && (row.depth_flow_status!=1 || row.depth_flow_proof.recording_generation!=row.recording_generation)) ||
            ((row.depth_flow_proof.status==1 || row.depth_flow_proof.status==2) && !row.depth_flow_proof.proof_id) ||
            (row.depth_flow_proof.status==2 && !row.depth_flow_proof.submission_verified) ||
            row.blended_material_candidate>1 || (row.shader_mask&~3u) ||
            (row.known_target_mask&~((1u<<row.bound_target_count)-1u)) ||
            (row.dither_evidence_index!=UINT32_MAX && (row.dither_evidence_index>=ditherCount ||
                frame.ditherEvidence[row.dither_evidence_index].draw_id!=row.draw_id ||
                (frame.ditherEvidence[row.dither_evidence_index].recording_generation &&
                 frame.ditherEvidence[row.dither_evidence_index].recording_generation!=row.recording_generation))))
            throw std::runtime_error("invalid coverage diagnostic row");
        if (full.full_draw_single_owner>1 || full.geometry_recorded>1 || full.depth_replay_analysis>6 ||
            full.geometry_scene_status>RG_COVERAGE_GEOMETRY_SCENE_DIFFERENT ||
            ((row.replay_status==RG_COVERAGE_REPLAY_GEOMETRY_ONLY)!=(full.geometry_scene_status!=RG_COVERAGE_GEOMETRY_SCENE_NOT_ATTEMPTED)) ||
            full.dither_noise_copy_observed>1 || full.material_class>RG_TRANSPARENT_MASK_SOURCE_ALPHA ||
            (full.material_class>RG_COVERAGE_MATERIAL_HAIR_SOLID && row.pass!=RG_COVERAGE_TRANSPARENT) ||
            full.material_binding_count>RG_COVERAGE_MATERIAL_BINDING_CAPACITY || (full.material_register_mask&~31u) ||
            full.material_probe_status>RG_COVERAGE_PROBE_FENCE_PENDING || (full.material_probe_token && !full.full_draw_single_owner) ||
            (!full.material_probe_token && (full.material_probe_status==RG_COVERAGE_PROBE_COMPLETED ||
                full.material_probe_status==RG_COVERAGE_PROBE_FENCE_PENDING || full.material_probe_status==RG_COVERAGE_PROBE_MARKER_FAILED)) ||
            ((full.material_class || full.material_register_mask) && row.blended_material_analysis!=1) ||
            (full.full_draw_single_owner && (!full.draw_instances || full.source_range_count!=1 || row.owner_flags ||
                full.draw_instances!=full.mapped_instances || full.draw_instances!=row.instances || full.draw_start_instance!=row.first_instance)) ||
            full.depth_flow_reason>19 || full.depth_flow_color_reason>19 ||
            (row.depth_flow_status==1 && (full.depth_flow_reason || !full.depth_flow_use_count || !full.depth_flow_native_id)) ||
            (row.pass==RG_COVERAGE_TRANSPARENT && !full.depth_flow_color_reason && (!full.depth_flow_color_native_id || !full.depth_flow_color_use_count || !row.color_resource_ids[0])))
            throw std::runtime_error("invalid coverage diagnostic extension");
        for (uint32_t t=0;t<full.material_binding_count;++t) {
            const auto& view=full.material_bindings[t];
            if ((view.shader_register!=8 && view.shader_register!=10 && view.shader_register!=33 && view.shader_register!=74) ||
                view.status>RG_COVERAGE_SRV_COPY_UNVERIFIED || view.descriptor_status>8 ||
                view.flow_relation>RG_COVERAGE_SRV_FLOW_DIFFERENT || view.copy_observed>1 || view.state_known>1 ||
                (view.status==RG_COVERAGE_SRV_OBSERVED && (!view.resource_id || !view.revision || !view.source_revision || !view.copy_observed)) ||
                (view.flow_relation==RG_COVERAGE_SRV_FLOW_MATCHED && (view.status!=RG_COVERAGE_SRV_OBSERVED || !view.flow_tag)))
                throw std::runtime_error("invalid coverage diagnostic material view");
        }
        if (row.pso_known) for(uint32_t t=0;t<row.target_count;++t) if(row.blend[t].write_mask>15)
            throw std::runtime_error("invalid coverage diagnostic blend write mask");
        if (row.dither_evidence_index!=UINT32_MAX && frame.ditherEvidence[row.dither_evidence_index].noise_words &&
            (!full.dither_noise_copy_observed || !full.dither_noise_revision || !full.dither_noise_source_revision))
            throw std::runtime_error("invalid completed dither descriptor evidence");
        if (row.dither_evidence_index!=UINT32_MAX && frame.ditherEvidence[row.dither_evidence_index].noise_words &&
            frame.ditherStateRows[row.dither_evidence_index].status==RG_DITHER_STATE_UPLOAD_VERIFIED &&
            frame.ditherUploadRows[row.dither_evidence_index].component_mapping!=full.dither_noise_component_mapping)
            throw std::runtime_error("dither upload and original SRV component mapping differ");
    }
    for (size_t i=0;i<frame.coverageMaterialProbes.size();++i) {
        const auto& probe=frame.coverageMaterialProbes[i];
        if (!probe.probe_token) continue;
        const auto row=std::find_if(frame.coverageRows.begin(),frame.coverageRows.end(),[&](const auto& entry){return entry.material_probe_token==probe.probe_token;});
        if (row==frame.coverageRows.end() || probe.frame!=g_frame || probe.draw_id!=row->legacy.draw_id ||
            probe.recording_generation!=row->legacy.recording_generation || probe.npc_label!=row->legacy.npc_label ||
            probe.pass!=row->legacy.pass || probe.member_order!=row->member_order || probe.status!=row->material_probe_status ||
            !probe.width || !probe.height || probe.width>RG_COVERAGE_MATERIAL_PROBE_EXTENT || probe.height>RG_COVERAGE_MATERIAL_PROBE_EXTENT ||
            !probe.target_mask || (probe.target_mask&~((1u<<row->legacy.bound_target_count)-1u)) ||
            probe.depth_before>4 || probe.depth_after>4 ||
            (probe.status!=RG_COVERAGE_PROBE_COMPLETED && probe.status!=RG_COVERAGE_PROBE_FENCE_PENDING &&
             probe.status!=RG_COVERAGE_PROBE_READBACK_FAILED && probe.status!=RG_COVERAGE_PROBE_MARKER_FAILED) ||
            probe.left>frame.preDlss.depth.width || probe.top>frame.preDlss.depth.height ||
            probe.width>frame.preDlss.depth.width-probe.left || probe.height>frame.preDlss.depth.height-probe.top ||
            std::count_if(frame.coverageRows.begin(),frame.coverageRows.end(),[&](const auto& entry){return entry.material_probe_token==probe.probe_token;})!=1)
            throw std::runtime_error("invalid coverage material probe identity");
        const bool completed=probe.status==RG_COVERAGE_PROBE_COMPLETED;
        const uint32_t pixels=probe.width*probe.height;
        const uint64_t columns=probe.width==64?UINT64_MAX:(uint64_t{1}<<probe.width)-1;
        uint32_t changed=0,finiteChanged=0;
        for (uint32_t y=0;y<RG_COVERAGE_MATERIAL_PROBE_EXTENT;++y) {
            const auto bits=probe.changed_union_rows[y],finite=probe.target0_finite_rgb_delta_rows[y];
            if ((bits&~columns) || (finite&~bits) || (y>=probe.height && (bits||finite))) throw std::runtime_error("invalid coverage material probe bitmap");
            changed+=std::popcount(bits);finiteChanged+=std::popcount(finite);
        }
        if (changed!=probe.changed_union_pixels || finiteChanged!=probe.targets[0].finite_half_rgb_changed_pixels || (!completed && changed))
            throw std::runtime_error("invalid coverage material probe histogram");
        uint32_t maxChanged=0;uint64_t totalChanged=0;
        for (uint32_t t=0;t<8;++t) {
            const auto& target=probe.targets[t];
            if (!(probe.target_mask&(1u<<t))) {if(target.resource_id)throw std::runtime_error("unexpected material probe target");continue;}
            const bool half=target.format==DXGI_FORMAT_R16G16B16A16_FLOAT;
            const uint32_t bytesPerPixel=half?8u:target.format==DXGI_FORMAT_R8_UNORM?1u:
                target.format==DXGI_FORMAT_R10G10B10A2_UNORM || target.format==DXGI_FORMAT_R8G8B8A8_UNORM ||
                target.format==DXGI_FORMAT_R8G8B8A8_UNORM_SRGB?4u:0u;
            if (!target.resource_id || target.resource_id!=row->legacy.color_resource_ids[t] || target.format!=row->legacy.color_formats[t] ||
                !target.revision || !bytesPerPixel || target.bytes_per_pixel!=bytesPerPixel || t>=row->legacy.target_count || !row->legacy.blend[t].write_mask ||
                target.compared_pixels!=(completed?pixels:0u) || target.bitwise_changed_pixels>target.compared_pixels ||
                uint64_t(target.finite_half_rgb_pixels)+target.nonfinite_half_rgb_pixels!=(half?target.compared_pixels:0u) ||
                target.finite_half_rgb_changed_pixels>target.finite_half_rgb_pixels || target.finite_half_rgb_changed_pixels>target.bitwise_changed_pixels)
                throw std::runtime_error("invalid coverage material probe target");
            maxChanged=std::max(maxChanged,target.bitwise_changed_pixels);totalChanged+=target.bitwise_changed_pixels;
        }
        if (probe.changed_union_pixels<maxChanged || probe.changed_union_pixels>totalChanged) throw std::runtime_error("invalid material probe union");
        const bool depthComplete=probe.depth_roi_status==RG_COVERAGE_DEPTH_ROI_COMPLETED;
        const auto depthReadOnly=[](uint32_t state,bool requireNpsr) {
            constexpr uint32_t reads=D3D12_RESOURCE_STATE_DEPTH_READ|D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE|
                D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
            const uint32_t allowed=reads|(requireNpsr?0u:uint32_t(D3D12_RESOURCE_STATE_COPY_SOURCE));
            return (state&D3D12_RESOURCE_STATE_DEPTH_READ) && (!requireNpsr || (state&D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE)) && !(state&~allowed);
        };
        if (probe.pass==RG_COVERAGE_TRANSPARENT && (probe.target_mask!=1 || probe.targets[0].format!=DXGI_FORMAT_R16G16B16A16_FLOAT ||
            row->legacy.depth_format!=DXGI_FORMAT_D32_FLOAT || row->legacy.depth_dimension!=D3D12_DSV_DIMENSION_TEXTURE2D ||
            row->legacy.depth_width!=frame.preDlss.depth.width || row->legacy.depth_height!=frame.preDlss.depth.height ||
            row->legacy.depth_mip!=0 || row->legacy.depth_first_slice!=0 || row->legacy.depth_slices!=1 || row->legacy.depth_samples!=1 ||
            !(row->legacy.depth_view_flags&D3D12_DSV_FLAG_READ_ONLY_DEPTH) || !row->legacy.pso_known ||
            !row->legacy.state.depth_enabled || row->legacy.state.depth_func!=D3D12_COMPARISON_FUNC_GREATER_EQUAL || row->legacy.depth_write_mask ||
            !row->legacy.depth_state_known || row->legacy.depth_state!=probe.depth_after_state || probe.depth_before!=3 || probe.depth_after!=3 ||
            !depthReadOnly(probe.depth_before_state,false) || !depthReadOnly(probe.depth_after_state,false)))
            throw std::runtime_error("invalid transparent material probe binding");
        if (probe.depth_roi_status>RG_COVERAGE_DEPTH_ROI_FENCE_PENDING || probe.depth_roi_status==RG_COVERAGE_DEPTH_ROI_BEFORE_RECORDED ||
            probe.depth_roi_status==RG_COVERAGE_DEPTH_ROI_BOTH_RECORDED ||
            (probe.pass!=RG_COVERAGE_TRANSPARENT && probe.depth_roi_status!=RG_COVERAGE_DEPTH_ROI_NOT_REQUESTED) ||
            (depthComplete && (!probe.depth_roi_resource_id || !probe.depth_roi_revision ||
                probe.depth_roi_resource_id!=row->legacy.depth_resource_id || probe.depth_before!=3 || probe.depth_after!=3 ||
                row->legacy.depth_view_flags!=D3D12_DSV_FLAG_READ_ONLY_DEPTH ||
                !depthReadOnly(probe.depth_before_state,true) || !depthReadOnly(probe.depth_after_state,true))) ||
            probe.depth_roi_compared_pixels!=(depthComplete?pixels:0u)) throw std::runtime_error("invalid material probe depth identity");
        uint32_t depthChanged=0;
        for(uint32_t y=0;y<RG_COVERAGE_MATERIAL_PROBE_EXTENT;++y) {
            uint64_t expected=0;
            for(uint32_t x=0;x<RG_COVERAGE_MATERIAL_PROBE_EXTENT;++x) {
                const auto index=y*RG_COVERAGE_MATERIAL_PROBE_EXTENT+x;
                const auto before=probe.depth_pre_bits[index],after=probe.depth_post_bits[index];
                if (!depthComplete || y>=probe.height || x>=probe.width) {
                    if(before||after)throw std::runtime_error("unexpected material probe depth words");
                } else if(before!=after)expected|=uint64_t{1}<<x;
            }
            if(expected!=probe.depth_roi_changed_rows[y])throw std::runtime_error("invalid material probe depth bitmap");
            depthChanged+=std::popcount(expected);
        }
        if(depthChanged!=probe.depth_roi_changed_pixels)throw std::runtime_error("invalid material probe depth count");
        CompareCoverageMaterialProbe(frame,probe,frame.coverageMaterialComparisons[i]);
    }
    for (const auto& row:frame.coverageRows) if (row.material_probe_token &&
        std::count_if(frame.coverageMaterialProbes.begin(),frame.coverageMaterialProbes.end(),[&](const auto& probe){return probe.probe_token==row.material_probe_token;})!=1)
        throw std::runtime_error("missing coverage material probe summary");
}

void RevalidateDeferredCoverage(cvdc::CapturedFrame& frame)
{
    const auto hasDeferredMap=[](const rg_coverage_vrs_map_evidence& row) {
        return row.status==RG_VRS_MAP_COMPLETED && row.state_source==2;
    };
    const auto hasDeferredNoise=[](const rg_dither_state_row& row) {
        return row.status==RG_DITHER_STATE_DEFERRED_VERIFIED;
    };
    const auto revoke=[](rg_depth_state_proof& state) {
        state.status=3;state.reason=51;state.submission_verified=0;
    };
    auto& maps=frame.coverageVrsMapEvidence;
    if (std::ranges::any_of(maps,hasDeferredMap)) {
        std::vector<rg_coverage_vrs_map_evidence> latest;
        rg_coverage_vrs_map_info info{sizeof(info)};
        bool available=false;
        try {
            if (cvdc::ReserveCaptureDiagnosticBytes(g_frame,maps.size()*sizeof(maps.front()))) {
                latest.resize(maps.size());
                available=latest.capacity()==maps.size() &&
                    !g_host->coverage_vrs_maps(g_frame,&info,nullptr,0,latest.data(),uint32_t(latest.size())) &&
                    info.version==frame.coverageVrsMaps.version && info.frame==g_frame &&
                    info.evidence_count==maps.size() && info.row_count==frame.coverageVrsMaps.row_count;
            }
        } catch (const std::bad_alloc&) {}
        for (size_t i=0;i<maps.size();++i) if (hasDeferredMap(maps[i])) {
            auto& old=maps[i];
            // Never replace an earlier payload with a later certificate.
            if (available) {
                const auto& now=latest[i];
                const bool same=now.frame==old.frame && now.draw_id==old.draw_id && now.recording_generation==old.recording_generation &&
                    now.image_resource_id==old.image_resource_id && now.state_source==old.state_source &&
                    now.pass==old.pass && now.submission_rank==old.submission_rank && now.member_order==old.member_order &&
                    now.view==old.view && now.tile_size==old.tile_size && now.width==old.width && now.height==old.height &&
                    now.viewport_width==old.viewport_width && now.viewport_height==old.viewport_height &&
                    now.state_proof.proof_id==old.state_proof.proof_id &&
                    now.state_proof.recording_generation==old.state_proof.recording_generation;
                if (same && now.source_state==old.source_state && now.state_proof.status==2 &&
                    now.state_proof.submission_verified && now.status==RG_VRS_MAP_COMPLETED && now.bytes==old.bytes &&
                    now.state_proof.local_state==old.state_proof.local_state &&
                    now.state_proof.first_state==old.state_proof.first_state &&
                    now.state_proof.resolved_state==old.state_proof.resolved_state &&
                    !std::memcmp(now.rates,old.rates,old.bytes)) continue;
                if (same && now.state_proof.status==3)
                    old.state_proof=now.state_proof;
                else revoke(old.state_proof);
            } else revoke(old.state_proof);
            old.status=RG_VRS_MAP_STATE_UNKNOWN;old.bytes=0;
            std::fill(std::begin(old.rates),std::end(old.rates),0);
            for (auto& link:frame.coverageVrsMapLinks) if (link.evidence_index==i) link.status=old.status;
        }
    }
    auto& states=frame.ditherStateRows;
    if (std::ranges::any_of(states,hasDeferredNoise)) {
        std::array<rg_dither_state_row,RG_DITHER_EVIDENCE_CAPACITY> latest{};
        rg_dither_state_info info{sizeof(info)};
        const bool available=!g_host->coverage_dither_states(g_frame,&info,latest.data(),uint32_t(latest.size())) &&
            info.version==frame.ditherStateInfo.version && info.frame==g_frame && info.row_count==states.size();
        for(size_t i=0;i<states.size();++i) if (hasDeferredNoise(states[i])) {
            auto& old=states[i];const auto& now=latest[i];
            const bool same=available && now.frame==old.frame && now.draw_id==old.draw_id &&
                now.recording_generation==old.recording_generation && now.resource_id==old.resource_id &&
                now.required_slices==old.required_slices && now.resource_flags==old.resource_flags &&
                now.mip_levels==old.mip_levels && now.array_size==old.array_size &&
                now.native_proof.proof_id==old.native_proof.proof_id &&
                now.native_proof.recording_generation==old.native_proof.recording_generation;
            if (same && now.status==RG_DITHER_STATE_DEFERRED_VERIFIED && VerifiedNoiseState(now.native_proof)) continue;
            if (same && now.native_proof.status==3) old.native_proof=now.native_proof;
            else revoke(old.native_proof);
            old.status=same && now.status==RG_DITHER_STATE_PROVENANCE_REVOKED?
                RG_DITHER_STATE_PROVENANCE_REVOKED:RG_DITHER_STATE_DEFERRED_REJECTED;
            auto& proof=frame.ditherEvidence[i];
            if (proof.noise_status==RG_DITHER_NOISE_COMPLETED) {
                proof.noise_status=old.status==RG_DITHER_STATE_PROVENANCE_REVOKED?
                    RG_DITHER_NOISE_DESCRIPTOR_CHANGED:RG_DITHER_NOISE_STATE_UNKNOWN;
                proof.noise_words=0;std::fill(std::begin(proof.noise),std::end(proof.noise),0);
            }
        }
    }
    const auto hasUpload=[](const rg_dither_upload_row& row) {return row.status==RG_DITHER_UPLOAD_VERIFIED;};
    auto& uploads=frame.ditherUploadRows;
    if (std::ranges::any_of(uploads,hasUpload)) {
        std::array<rg_dither_upload_row,RG_DITHER_EVIDENCE_CAPACITY> latest{};
        std::array<rg_dither_state_row,RG_DITHER_EVIDENCE_CAPACITY> latestStates{};
        rg_dither_upload_info info{sizeof(info)};
        rg_dither_state_info stateInfo{sizeof(stateInfo)};
        const bool available=!g_host->coverage_dither_states(g_frame,&stateInfo,latestStates.data(),uint32_t(latestStates.size())) &&
            stateInfo.version==frame.ditherStateInfo.version && stateInfo.frame==g_frame && stateInfo.row_count==states.size() &&
            !g_host->coverage_dither_uploads(g_frame,&info,latest.data(),uint32_t(latest.size())) &&
            info.version==frame.ditherUploadInfo.version && info.frame==g_frame && info.row_count==uploads.size();
        for (size_t i=0;i<uploads.size();++i) if (hasUpload(uploads[i])) {
            auto& old=uploads[i];const auto& now=latest[i];
            auto& state=states[i];const auto& current=latestStates[i];
            const bool same=available && now.frame==old.frame && now.draw_id==old.draw_id && now.resource_id==old.resource_id &&
                now.upload_generation==old.upload_generation && now.list_generation==old.list_generation &&
                now.submission_id==old.submission_id && now.fence_value==old.fence_value && now.component_mapping==old.component_mapping;
            const bool stateMatches=available && current.frame==state.frame && current.draw_id==state.draw_id &&
                current.resource_id==state.resource_id && current.recording_generation==state.recording_generation &&
                current.status==RG_DITHER_STATE_UPLOAD_VERIFIED;
            if (same && stateMatches && VerifiedNoiseUpload(now)) continue;
            if (same && now.status==RG_DITHER_UPLOAD_REVOKED) old=now;
            else {old.status=RG_DITHER_UPLOAD_REVOKED;old.reason=RG_DITHER_UPLOAD_SOURCE_CHANGED;}
            if (state.status==RG_DITHER_STATE_UPLOAD_VERIFIED) state.status=RG_DITHER_STATE_UPLOAD_REJECTED;
            auto& proof=frame.ditherEvidence[i];
            if (proof.noise_status==RG_DITHER_NOISE_COMPLETED) {
                proof.noise_status=RG_DITHER_NOISE_DESCRIPTOR_CHANGED;proof.noise_words=0;
                std::fill(std::begin(proof.noise),std::end(proof.noise),0);
            }
        }
    }
}

void ReadRendererIdDiagnostics(cvdc::CapturedFrame& frame)
{
    auto& info = frame.rendererIdDiagnostics;
    auto& bindings = frame.rendererIdBindingDiagnostics;
    auto& variants = frame.rendererIdSkippedVariants;
    auto& preparation = frame.rendererIdPreparation;
    auto& preparationRows = frame.rendererIdPreparationRows;
    auto& transparent = frame.rendererIdTransparent;
    auto& transparentRows = frame.rendererIdTransparentRows;
    const auto summary = g_host->renderer_id_diagnostics_v4(g_frame, &info, nullptr, 0);
    if (summary != 0 || info.version != RG_RENDERER_ID_DIAGNOSTIC_V4_VERSION || info.frame != g_frame ||
        info.variant_count > RG_RENDERER_ID_VARIANT_CAPACITY)
        throw std::runtime_error("native renderer ID diagnostic summary failed: result=" + std::to_string(summary));
    const auto variantCount = info.variant_count;
    const auto preparationResult = g_host->renderer_id_preparation_v2(g_frame,&preparation,nullptr,0);
    if (preparationResult || preparation.version != RG_RENDERER_ID_PREPARATION_V2_VERSION || preparation.frame != g_frame ||
        preparation.row_count > RG_RENDERER_ID_VARIANT_CAPACITY)
        throw std::runtime_error("native renderer ID preparation diagnostics failed");
    const auto preparationCount = preparation.row_count;
    const auto transparentResult = g_host->renderer_id_transparent_v2(g_frame,&transparent,nullptr,0);
    if (transparentResult || transparent.legacy.version != RG_RENDERER_ID_TRANSPARENT_V2_VERSION || transparent.legacy.frame != g_frame ||
        transparent.legacy.row_count > RG_RENDERER_ID_TRANSPARENT_CAPACITY || transparent.graph_status>RG_ID_TRANSPARENT_GRAPH_FAILED)
        throw std::runtime_error("native renderer ID transparent diagnostics failed");
    const auto transparentCount = transparent.legacy.row_count;
    if (!cvdc::ReserveCaptureDiagnosticBytes(g_frame, sizeof(info) + sizeof(bindings) + sizeof(preparation) +
        sizeof(transparent) + variantCount * sizeof(rg_renderer_id_skip_variant_v4) +
        preparationCount * sizeof(rg_renderer_id_preparation_row_v2) + transparentCount * sizeof(rg_renderer_id_transparent_row_v2)))
        throw std::runtime_error("native renderer ID diagnostic CPU budget exceeded");
    preparationRows.resize(preparationCount);
    if (preparationRows.capacity() > preparationCount && !cvdc::ReserveCaptureDiagnosticBytes(g_frame,
        (preparationRows.capacity()-preparationCount) * sizeof(preparationRows.front())))
        throw std::runtime_error("native renderer ID preparation allocation exceeds the CPU budget");
    if (preparationCount && (g_host->renderer_id_preparation_v2(g_frame,&preparation,preparationRows.data(),preparationCount) ||
        preparation.version != RG_RENDERER_ID_PREPARATION_V2_VERSION || preparation.frame != g_frame || preparation.row_count != preparationCount))
        throw std::runtime_error("native renderer ID preparation snapshot failed");
    transparentRows.resize(transparentCount);
    if (transparentRows.capacity()>transparentCount && !cvdc::ReserveCaptureDiagnosticBytes(g_frame,
        (transparentRows.capacity()-transparentCount)*sizeof(transparentRows.front())))
        throw std::runtime_error("native renderer ID transparent allocation exceeds the CPU budget");
    if (transparentCount && (g_host->renderer_id_transparent_v2(g_frame,&transparent,transparentRows.data(),transparentCount) ||
        transparent.legacy.version != RG_RENDERER_ID_TRANSPARENT_V2_VERSION || transparent.legacy.frame != g_frame ||
        transparent.legacy.row_count != transparentCount || transparent.graph_status>RG_ID_TRANSPARENT_GRAPH_FAILED))
        throw std::runtime_error("native renderer ID transparent snapshot failed");
    const auto validWriteMasks=[](uint32_t known,std::span<const uint32_t> masks) {
        if (known & ~((1u<<masks.size())-1u)) return false;
        for(size_t i=0;i<masks.size();++i) if((known&(1u<<i)) && masks[i]>15u)return false;
        return true;
    };
    for (const auto& extended : transparentRows) {
        const auto& row=extended.legacy;
        if (!row.draw_id || !row.npc_label || row.npc_label>frame.instances.targets.size() || !row.instances ||
            row.pass<RG_ID_GLASS_DISTORTION || row.pass>RG_ID_GLASS_TRANSPARENT || row.before_native_copy>2 ||
            row.pso_known>1 || row.depth_state_known>1 || (row.shader_mask&~3u) ||
            (row.pso_known && extended.depth_enabled>1) || extended.depth_state_reason>RG_ID_TRANSPARENT_DEPTH_STATE_UNVERIFIED ||
            !validWriteMasks(extended.write_masks_known,extended.write_masks))
            throw std::runtime_error("native renderer ID invalid transparent range");
    }
    uint64_t tagged = 0;
    for (const auto& extended : preparationRows) {
        const auto& row=extended.legacy;
        if (!row.pipeline_id || !row.stage_draws || row.first_state > RG_RENDERER_ID_SKIP_COUNT || row.last_state > RG_RENDERER_ID_SKIP_COUNT ||
            row.request_origin > RG_ID_REQUEST_CAPTURE || row.prewarm_result >= RG_ID_PREWARM_RESULT_COUNT ||
            row.last_prewarm_origin > RG_ID_REQUEST_GBUFFER || row.creation_eligible>1 || row.creation_backlog_recorded>1 ||
            (row.creation_backlog_recorded && !row.creation_eligible) || (row.shader_mask & ~3u) ||
            (row.shader_features & ~uint32_t(RG_ID_SHADER_FEATURE_MASK)) ||
            row.ready_draws > row.stage_draws || row.staged_draws > row.ready_draws || row.tagged_draws > row.staged_draws ||
            !validWriteMasks(extended.write_masks_known,extended.write_masks))
            throw std::runtime_error("native renderer ID invalid preparation row");
        tagged += row.tagged_draws;
    }
    if (tagged > frame.rendererId.tagged_draws || (!preparation.unlisted_stage_draws && tagged != frame.rendererId.tagged_draws))
        throw std::runtime_error("native renderer ID preparation counts inconsistent");
    const auto bindingResult = g_host->renderer_id_binding_diagnostics(g_frame, &bindings);
    if (bindingResult || bindings.version != RG_RENDERER_ID_BINDING_DIAGNOSTIC_VERSION || bindings.frame != g_frame ||
        !bindings.at_arm.entry_capacity || !bindings.at_seal.entry_capacity)
        throw std::runtime_error("native renderer ID binding diagnostics failed: result=" + std::to_string(bindingResult));
    variants.resize(variantCount);
    if (variants.capacity() > variantCount &&
        !cvdc::ReserveCaptureDiagnosticBytes(g_frame, (variants.capacity() - variantCount) * sizeof(variants.front())))
        throw std::runtime_error("native renderer ID diagnostic allocation exceeds the CPU budget");
    if (variantCount)
    {
        const auto result = g_host->renderer_id_diagnostics_v4(g_frame, &info, variants.data(), variantCount);
        if (result != 0 || info.version != RG_RENDERER_ID_DIAGNOSTIC_V4_VERSION || info.frame != g_frame ||
            info.variant_count != variantCount)
            throw std::runtime_error("native renderer ID diagnostic snapshot failed: result=" + std::to_string(result));
    }
    if (info.instance_label_bytes > info.limits[RG_RENDERER_ID_LIMIT_INSTANCE_UPLOAD] ||
        info.oversized_instance_views > info.limit_hits[RG_RENDERER_ID_LIMIT_INSTANCE_UPLOAD])
        throw std::runtime_error("native renderer ID diagnostics contain invalid upload counts");

    uint64_t skipped = 0;
    for (size_t reason = 0; reason < RG_RENDERER_ID_SKIP_COUNT; ++reason)
    {
        for (size_t mask = 0; mask < RG_RENDERER_ID_OWNER_COMBINATIONS; ++mask)
        {
            const auto count = info.skips[reason][mask];
            if (count && (!reason || !mask))
                throw std::runtime_error("native renderer ID diagnostics used a reserved reason or owner mask");
            skipped += count;
        }
    }

    uint64_t listed = 0;
    uint64_t listedByCell[RG_RENDERER_ID_SKIP_COUNT][RG_RENDERER_ID_OWNER_COMBINATIONS]{};
    constexpr uint64_t graphMismatch = uint64_t{1} << RG_RENDERER_ID_PSO_GRAPH_CLASS_MISMATCH;
    constexpr uint64_t validChecks = (uint64_t{1} << RG_RENDERER_ID_PSO_CHECK_COUNT) - 1;
    for (const auto& extended : variants)
    {
        const auto& row=extended.legacy;
        const auto& variant = row.variant;
        const auto& pipeline = row.pipeline;
        if (!variant.reason || variant.reason >= RG_RENDERER_ID_SKIP_COUNT ||
            !variant.owner_mask || variant.owner_mask >= RG_RENDERER_ID_OWNER_COMBINATIONS ||
            (variant.shader_mask & ~3u) || !variant.draws || variant.uncounted_instance_draws > variant.draws ||
            (variant.uncounted_instance_draws && !(variant.owner_mask & RG_RENDERER_ID_OWNER_UNKNOWN)) ||
            !validWriteMasks(extended.write_masks_known,extended.write_masks))
            throw std::runtime_error("native renderer ID diagnostics contain an invalid variant row");
        const auto checks = pipeline.failed_checks;
        if ((checks & ~validChecks) ||
            (variant.reason == RG_RENDERER_ID_SKIP_VARIANT_PIPELINE_UNSUPPORTED && (!checks || (checks & graphMismatch))) ||
            (checks && (!variant.pipeline_id || pipeline.stencil_enabled > 1 ||
                        pipeline.stencil_read_mask > UINT8_MAX || pipeline.stencil_write_mask > UINT8_MAX ||
                        (variant.reason != RG_RENDERER_ID_SKIP_VARIANT_PIPELINE_UNSUPPORTED &&
                         (variant.reason != RG_RENDERER_ID_SKIP_PIPELINE_UNSUPPORTED || checks != graphMismatch)))))
            throw std::runtime_error("native renderer ID diagnostics contain invalid pipeline rejection evidence");
        auto& draws = listedByCell[variant.reason][variant.owner_mask];
        draws += variant.draws;
        if (draws > info.skips[variant.reason][variant.owner_mask])
            throw std::runtime_error("native renderer ID variant counts exceed their reason/owner cell");
        listed += variant.draws;
    }
    if (skipped != frame.rendererId.skipped_draws || skipped != listed + info.unlisted_draws)
        throw std::runtime_error("native renderer ID diagnostic and skipped draw totals disagree");
    for (const auto& check : bindings.skips)
    {
        if (check[0]) throw std::runtime_error("native renderer ID binding diagnostics used a reserved owner mask");
        for (size_t owner = 1; owner < RG_RENDERER_ID_OWNER_COMBINATIONS; ++owner)
        {
            const uint64_t compatibleSkips = uint64_t(info.skips[RG_RENDERER_ID_SKIP_BINDING][owner]) +
                info.skips[RG_RENDERER_ID_SKIP_TARGET_SNAPSHOT][owner] +
                info.skips[RG_RENDERER_ID_SKIP_TARGET_BINDING_LIMIT][owner] +
                info.skips[RG_RENDERER_ID_SKIP_TARGET_MISMATCH][owner];
            if (check[owner] > compatibleSkips)
                throw std::runtime_error("native renderer ID binding diagnostic counts exceed their owner cell");
        }
    }
}

void CompareComposedLabels(cvdc::MaskComparison& summary,uint32_t replay,cvdc::MaskOwnerState replayState,
                          uint32_t id,cvdc::MaskOwnerState idState)
{
    ++summary.pixels[static_cast<size_t>(replayState)][static_cast<size_t>(idState)];
    if (replayState==cvdc::MaskOwnerState::Positive && idState==cvdc::MaskOwnerState::Positive) {
        if (replay==id) ++summary.samePositiveLabel;
        else ++summary.conflictingPositiveLabels;
    }
}

bool SameTransparentInfo(const rg_transparent_mask_info& a,const rg_transparent_mask_info& b) noexcept
{
    return a.struct_size==b.struct_size && a.version==b.version && a.status==b.status && a.reason==b.reason &&
        a.width==b.width && a.height==b.height && a.slot_count==b.slot_count && a.capacity==b.capacity &&
        a.frame==b.frame && a.color_resource_id==b.color_resource_id && a.bytes==b.bytes &&
        a.attempted==b.attempted && a.recorded==b.recorded && a.budget_rejections==b.budget_rejections &&
        a.invalid_rejections==b.invalid_rejections;
}

void ReadTransparentDiagnostics(cvdc::CapturedFrame& frame)
{
    auto& summary=frame.transparentDiagnostics;
    frame.transparentDiagnosticsStatus="host_unavailable";
    if (g_host->transparent_mask_diagnostics(g_frame,&summary,nullptr,0)) return;
    const uint64_t count=std::accumulate(std::begin(summary.counts),std::end(summary.counts),uint64_t{0});
    if (summary.struct_size!=sizeof(summary) || summary.version!=RG_TRANSPARENT_MASK_DIAGNOSTIC_VERSION || summary.frame!=g_frame ||
        summary.row_count>RG_TRANSPARENT_MASK_DIAGNOSTIC_CAPACITY || count!=summary.row_count ||
        count+summary.unlisted_attempts!=frame.transparentMask.attempted) {
        frame.transparentDiagnosticsStatus="invalid_summary";return;
    }
    frame.transparentDiagnosticsStatus="summary_only";
    if (!g_work.maskDetails || !summary.row_count) return;
    const size_t bytes=size_t(summary.row_count)*sizeof(rg_transparent_mask_attempt);
    if (!cvdc::ReserveCaptureDiagnosticBytes(g_frame,bytes)) {frame.transparentDiagnosticsStatus="budget";return;}
    try {frame.transparentAttempts.resize(summary.row_count);}
    catch (const std::bad_alloc&) {frame.transparentDiagnosticsStatus="allocation";return;}
    const auto extra=(frame.transparentAttempts.capacity()-summary.row_count)*sizeof(rg_transparent_mask_attempt);
    if (extra && !cvdc::ReserveCaptureDiagnosticBytes(g_frame,extra)) {
        std::vector<rg_transparent_mask_attempt>().swap(frame.transparentAttempts);frame.transparentDiagnosticsStatus="budget";return;
    }
    rg_transparent_mask_diagnostics again{sizeof(again)};
    if (g_host->transparent_mask_diagnostics(g_frame,&again,frame.transparentAttempts.data(),summary.row_count) ||
        again.version!=summary.version || again.frame!=summary.frame || again.row_count!=summary.row_count ||
        again.unlisted_attempts!=summary.unlisted_attempts || !std::equal(std::begin(summary.counts),std::end(summary.counts),std::begin(again.counts))) {
        frame.transparentAttempts.clear();frame.transparentDiagnosticsStatus="invalid_rows";return;
    }
    frame.transparentDiagnosticsStatus="available";
}

std::vector<cvdc::TransparentOverlayPixel> ComposeTransparentMasks(cvdc::CapturedFrame& frame,
    std::span<const uint8_t> depthOwnerRecovered)
{
    if (!TransparentRequested()) return {};
    frame.transparentColorStatus=g_transparentColorStatus;
    frame.transparentStatus="host_unavailable";
    auto& info=frame.transparentMask;
    if (g_host->transparent_mask_read(g_frame,&info,UINT32_MAX,nullptr,nullptr,0)) return {};
    if (info.version!=RG_TRANSPARENT_MASK_VERSION || info.frame!=g_frame || info.struct_size!=sizeof(info) ||
        info.capacity>frame.transparentSlots.size() || info.slot_count>info.capacity ||
        info.bytes>RG_TRANSPARENT_MASK_BUDGET_BYTES || info.status>RG_TRANSPARENT_MASK_UNAVAILABLE) {
        frame.transparentStatus="invalid_host_summary";return {};
    }
    ReadTransparentDiagnostics(frame);
    if (info.status!=RG_TRANSPARENT_MASK_AVAILABLE || !info.color_resource_id) {
        frame.transparentStatus="host_proof_unavailable";return {};
    }
    // Keep diagnostics on both completed and rejected slots, even if a
    // separate colour/depth readback is unavailable on the collector side.
    for (uint32_t slot=0;slot<info.slot_count;++slot) {
        rg_transparent_mask_info again{sizeof(again)};
        rg_transparent_mask_slot row{};
        if (g_host->transparent_mask_read(g_frame,&again,slot,&row,nullptr,0) || !SameTransparentInfo(info,again) ||
            row.frame!=g_frame || row.width!=info.width || row.height!=info.height || row.composition_allowed>1 ||
            row.owner_verified>1 || (row.composition_allowed && !row.owner_verified) || (row.owner_verified && row.status!=3) ||
            !cvdc::TransparentBlockedRectValid(row)) {
            frame.transparentStatus="invalid_slot_summary";return {};
        }
        frame.transparentSlots[frame.transparentSlotRows++]=row;
        if (row.status==3) ++frame.transparentCompletedSlots;
        if (row.status==3 && row.owner_verified) {
            if (!row.draw_id || !row.generation || !row.label || row.label>frame.instances.targets.size() ||
                row.material_class<RG_TRANSPARENT_MASK_GLASS || row.material_class>RG_TRANSPARENT_MASK_SOURCE_ALPHA) {
                frame.transparentStatus="invalid_slot_owner";return {};
            }
            ++frame.transparentVerifiedSlots;
            if (row.composition_allowed) ++frame.transparentAllowedSlots;
        }
    }
    if (!frame.transparentVerifiedSlots) {frame.transparentStatus="no_completed_verified_owner";return {};}
    const auto& rgb=frame.preDlss.rgb;
    const auto& depth=frame.preDlss.depth;
    const uint64_t count=uint64_t(depth.width)*depth.height;
    const bool idAvailable=!frame.rendererIdImage.pixels.empty() && !frame.rendererIdEmptyAccepted;
    const bool rgbAvailable=(frame.copyMask&1u) && rgb.fileFormat==DXGI_FORMAT_R16G16B16A16_FLOAT &&
        rgb.width==depth.width && rgb.height==depth.height && rgb.pixels.size()==count*8 &&
        std::string_view(g_transparentColorStatus)=="native_color_observed";
    if (depth.fileFormat!=DXGI_FORMAT_R32_FLOAT || !count || depth.pixels.size()!=count*4 ||
        info.width!=depth.width || info.height!=depth.height || frame.npcMask.pixels.size()!=count*4 ||
        (idAvailable && frame.rendererIdImage.pixels.size()!=count*4)) {
        frame.transparentStatus="native_depth_unverified";return {};
    }
    if (rgbAvailable) frame.transparentColorStatus="native_color_copy_verified";
    // Only one host slot is copied at a time. Include both the image staging
    // already held by this capture and its future post masks in the limit.
    uint64_t bytes=count*(sizeof(rg_transparent_mask_pixel)+sizeof(cvdc::TransparentOverlayPixel))+
        depthOwnerRecovered.size()+frame.postDlss.depth.pixels.size()*(uint64_t(g_work.postMaskImage)+uint64_t(g_work.postRendererIdImage));
    for (const auto& copy:g_copies) bytes+=copy.size;
    for (const auto* image:{&frame.preDlss.rgb,&frame.preDlss.depth,&frame.postDlss.rgb,&frame.postDlss.depth,
            &frame.npcMask,&frame.rendererIdImage,&frame.rendererIdRawImage,&frame.dlssInputDepth,&frame.hairSourceImage,
            &frame.materialRecoveryImage,&frame.depthOwnerRawImage,&frame.depthOwnerReplayImage}) bytes+=image->pixels.size();
    if (bytes>MaxCaptureBytes) {frame.transparentStatus="image_budget";return {};}
    std::vector<cvdc::TransparentOverlayPixel> overlay;
    std::vector<rg_transparent_mask_pixel> pixels;
    try {
        overlay.resize(size_t(count));pixels.resize(size_t(count));
        frame.transparentUnderlyingMechanical.resize(frame.instances.targets.size());
    }
    catch (const std::bad_alloc&) {frame.transparentStatus="cpu_allocation";return {};}
    for (uint32_t slot=0;slot<frame.transparentSlotRows;++slot) {
        const auto& expected=frame.transparentSlots[slot];
        if (expected.status!=3 || !expected.owner_verified) continue;
        rg_transparent_mask_info again{sizeof(again)};
        rg_transparent_mask_slot row{};
        if (g_host->transparent_mask_read(g_frame,&again,slot,&row,pixels.data(),count*sizeof(pixels.front())) ||
            !SameTransparentInfo(info,again) || row.frame!=expected.frame || row.draw_id!=expected.draw_id ||
            row.generation!=expected.generation || row.width!=expected.width || row.height!=expected.height ||
            row.label!=expected.label || row.material_class!=expected.material_class || row.status!=3 ||
            row.composition_allowed!=expected.composition_allowed || row.owner_verified!=expected.owner_verified ||
            row.blocked_left!=expected.blocked_left || row.blocked_top!=expected.blocked_top ||
            row.blocked_right!=expected.blocked_right || row.blocked_bottom!=expected.blocked_bottom) {
            frame.transparentStatus="slot_copy_unverified";return {};
        }
        for (size_t i=0;i<pixels.size();++i) {
            uint32_t sceneBits=0,rg=0,ba=0;
            std::memcpy(&sceneBits,depth.pixels.data()+i*4,4);
            const auto& pixel=pixels[i];
            if (!cvdc::TransparentGeometry(pixel,sceneBits)) continue;
            ++frame.transparentGeometryObservations;
            bool match=false;
            if (rgbAvailable && row.composition_allowed &&
                !cvdc::TransparentPixelBlocked(row,uint32_t(i%depth.width),uint32_t(i/depth.width)) &&
                cvdc::TransparentCandidate(pixel,row.material_class,sceneBits)) {
                ++frame.transparentCandidateObservations;
                std::memcpy(&rg,rgb.pixels.data()+i*8,4);
                std::memcpy(&ba,rgb.pixels.data()+i*8+4,4);
                match=cvdc::TransparentFinalColorMatches(pixel,rg,ba);
                if (match) ++frame.transparentColorMatches;
            }
            // Geometry with the verified owner can disqualify another owner
            // independently of this slot's later-writer or colour evidence.
            overlay[i].Observe(row.label,match);
        }
    }
    for (size_t i=0;i<overlay.size();++i) {
        auto& p=overlay[i];
        const uint32_t label=p.resolved();
        if (!label) continue;
        if (label==UINT32_MAX) ++frame.transparentConflictingPixels;
        else ++frame.transparentNativePixels;
        std::memcpy(&p.replayBefore,frame.npcMask.pixels.data()+i*4,4);
        if (p.replayBefore!=label) {
            if (p.replayBefore && p.replayBefore!=UINT32_MAX &&
                frame.instances.targets[p.replayBefore-1].datasetKind==cvdc::NpcDatasetKind::Mechanical)
                frame.transparentUnderlyingMechanical[p.replayBefore-1]=1;
            std::memcpy(frame.npcMask.pixels.data()+i*4,&label,4);
            ++frame.transparentReplayChanged;
        }
        if (idAvailable) {
            std::memcpy(&p.idBefore,frame.rendererIdImage.pixels.data()+i*4,4);
            if (p.idBefore!=label) {
                if (p.idBefore && p.idBefore!=UINT32_MAX &&
                    frame.instances.targets[p.idBefore-1].datasetKind==cvdc::NpcDatasetKind::Mechanical)
                    frame.transparentUnderlyingMechanical[p.idBefore-1]=1;
                std::memcpy(frame.rendererIdImage.pixels.data()+i*4,&label,4);
                ++frame.transparentIdChanged;
            }
        }
    }
    if (!frame.transparentNativePixels && !frame.transparentConflictingPixels) {
        frame.transparentStatus="no_final_pixel_proof";return {};
    }
    if (frame.rendererIdEmptyAccepted) {
        // A verified transparent NPC contradicts any earlier empty ID
        // certificate. Composition may improve replay, but must not publish
        // an empty ID or replace a missing renderer ID on this evidence.
        frame.rendererIdEmptyAccepted=false;frame.rendererIdEmptyPolicy="unverified_transparent_npc";
        frame.rendererIdImage={};
    }
    // Original material and renderer comparisons remain independent and
    // unchanged. Recompute final effective visibility for filters and poses.
    frame.maskVisiblePixels=frame.maskAmbiguousPixels=0;
    if (idAvailable) frame.rendererIdUnknownPixels=0;
    for (auto& target:frame.instances.targets) {
        target.nativePixels=0;
        if (idAvailable) target.rendererIdPixels=0;
    }
    for (size_t i=0;i<overlay.size();++i) {
        uint32_t replay=0,id=0;
        std::memcpy(&replay,frame.npcMask.pixels.data()+i*4,4);
        if (replay==UINT32_MAX) ++frame.maskAmbiguousPixels;
        else if (replay) {++frame.maskVisiblePixels;++frame.instances.targets[replay-1].nativePixels;}
        if (idAvailable) {
            std::memcpy(&id,frame.rendererIdImage.pixels.data()+i*4,4);
            if (id==UINT32_MAX) ++frame.rendererIdUnknownPixels;
            else if (id) ++frame.instances.targets[id-1].rendererIdPixels;
            CompareComposedLabels(frame.transparentNativeComparison,replay,LabelState(replay),id,LabelState(id));
        }
    }
    frame.maskCandidatePixels=frame.maskVisiblePixels+frame.maskAmbiguousPixels;
    frame.transparentNativeCompared=idAvailable;
    frame.transparentStatus=frame.transparentNativePixels?"composed_partial":"conflicts_marked_partial";
    return overlay;
}

void BuildPostMasks(cvdc::CapturedFrame& frame, const cvdc::CaptureWork& work,std::span<const uint8_t> depthOwnerRecovered,
                    std::span<const cvdc::TransparentOverlayPixel> transparentOverlay)
{
    const bool replay = work.postVisibility;
    const bool rendererId = work.postRendererIdVisibility && !frame.rendererIdImage.pixels.empty();
    if (!replay && !rendererId) return;
    if (rendererId && !replay) throw std::runtime_error("post renderer ID comparison requires post replay visibility");
    const auto& native = frame.preDlss.depth;
    const auto& post = frame.postDlss.depth;
    const auto validDepth = [](const cvdc::FrameImage& image)
    {
        return image.fileFormat == DXGI_FORMAT_R32_FLOAT && image.width && image.height &&
            image.pixels.size() == uint64_t(image.width) * image.height * sizeof(float);
    };
    if (!validDepth(native) || !validDepth(post))
        throw std::runtime_error("post mask requires complete float32 depth from both resolutions");
    if (frame.npcMask.fileFormat!=DXGI_FORMAT_R32_UINT || frame.npcMask.width!=native.width || frame.npcMask.height!=native.height ||
        frame.npcMask.pixels.size()!=native.pixels.size() ||
        (rendererId && (frame.rendererIdImage.width!=native.width || frame.rendererIdImage.height!=native.height ||
                         frame.rendererIdImage.pixels.size()!=native.pixels.size())) ||
        (!depthOwnerRecovered.empty() && depthOwnerRecovered.size()!=uint64_t(native.width)*native.height) ||
        (!transparentOverlay.empty() && transparentOverlay.size()!=uint64_t(native.width)*native.height))
        throw std::runtime_error("post mask source extent mismatch");
    const auto init = [&](cvdc::FrameImage& mask, bool store)
    {
        mask.width = post.width;
        mask.height = post.height;
        mask.sourceFormat = mask.footprintFormat = mask.fileFormat = DXGI_FORMAT_R32_UINT;
        mask.rowBytes = post.width * sizeof(uint32_t);
        mask.gpuRowPitch = 0; // CPU-derived, no additional GPU texture.
        if (store) mask.pixels.resize(post.pixels.size(), 0);
    };
    auto& mask = frame.npcMaskPostDlss;
    auto& idMask = frame.rendererIdPostDlss;
    if (replay) init(mask, work.postMaskImage);
    if (rendererId) init(idMask, work.postRendererIdImage);
    frame.postMaskCandidates = frame.postMaskVisible = frame.postMaskRejected = 0;
    frame.postDepthCompared = frame.postDepthMatched = 0;
    frame.postRendererIdCandidates = frame.postRendererIdAccepted = frame.postRendererIdRejected = 0;
    frame.postRendererIdUnknownPixels = 0;
    const float scaleX = float(native.width) / post.width, scaleY = float(native.height) / post.height;
    for (uint32_t y = 0; y < post.height; ++y)
    {
        const auto sy = cvdc::NativeMaskSourceIndex(y,scaleY,native.height);
        for (uint32_t x = 0; x < post.width; ++x)
        {
            const auto sx = cvdc::NativeMaskSourceIndex(x,scaleX,native.width);
            const size_t source = (size_t(sy) * native.width + sx) * 4, dest = (size_t(y) * post.width + x) * 4;
            float scene = 0, z = 0;
            std::memcpy(&scene, native.pixels.data() + source, 4);
            std::memcpy(&z, post.pixels.data() + dest, 4);
            const bool agrees = DepthAgrees(scene, z);
            uint32_t replayLabel=0;
            std::memcpy(&replayLabel,frame.npcMask.pixels.data()+source,4);
            if(replayLabel!=UINT32_MAX && replayLabel>frame.instances.targets.size())
                throw std::runtime_error("post replay mask contains a label outside the target table");
            auto replayState=LabelState(replayLabel);
            const auto* overlay=transparentOverlay.empty()?nullptr:&transparentOverlay[source/4];
            const bool composed=overlay && overlay->resolved()!=0;
            const bool transparentConflict=composed && overlay->resolved()==UINT32_MAX;
            const uint32_t replayBefore=composed?overlay->replayBefore:replayLabel;
            auto replayBeforeState=LabelState(replayBefore);
            if (replayBeforeState==cvdc::MaskOwnerState::Positive && !agrees)
                replayBeforeState=cvdc::MaskOwnerState::DepthRejected;
            if (transparentConflict) {
                ++frame.transparentPostConflictingPixels;
                if (replayBeforeState==cvdc::MaskOwnerState::Zero || replayBeforeState==cvdc::MaskOwnerState::Positive)
                    ++frame.transparentPostReplayChanged;
            } else if (composed) {
                ++frame.transparentPostCandidates;
                if (agrees) {
                    ++frame.transparentPostAccepted;
                    if (replayBefore!=replayLabel) ++frame.transparentPostReplayChanged;
                } else ++frame.transparentPostRejected;
            }
            if (replay)
            {
                if (std::isfinite(z) && z > 0 && z <= 1)
                {
                    ++frame.postDepthCompared;
                    if (agrees) ++frame.postDepthMatched;
                }
                if (replayState==cvdc::MaskOwnerState::Positive)
                {
                    ++frame.postMaskCandidates;
                    if (agrees)
                    {
                        ++frame.postMaskVisible;
                        ++frame.instances.targets[replayLabel - 1].postPixels;
                        if (work.postMaskImage) std::memcpy(mask.pixels.data() + dest, &replayLabel, 4);
                    }
                    else {
                        ++frame.postMaskRejected;
                        ++frame.instances.targets[replayLabel-1].replayPostDepthRejected;
                        replayState=cvdc::MaskOwnerState::DepthRejected;
                    }
                }
                if (work.postMaskImage && (replayState==cvdc::MaskOwnerState::Uncertain ||
                                           replayState==cvdc::MaskOwnerState::DepthRejected)) {
                    // Internal diagnostic lookup needs to distinguish an
                    // uncertain owner from an established zero. Keep the
                    // legacy DDS representation at the final write boundary.
                    constexpr uint32_t uncertain=UINT32_MAX;
                    std::memcpy(mask.pixels.data()+dest,&uncertain,sizeof(uncertain));
                }
            }
            if (rendererId)
            {
                uint32_t label;
                std::memcpy(&label, frame.rendererIdImage.pixels.data() + source, 4);
                if(label!=UINT32_MAX && label>frame.instances.targets.size())
                    throw std::runtime_error("post renderer ID mask contains a label outside the target table");
                auto idState=LabelState(label);
                uint32_t idBefore=composed?overlay->idBefore:label;
                auto idBeforeState=LabelState(idBefore);
                if (transparentConflict) {
                    if (idBeforeState==cvdc::MaskOwnerState::Zero || (idBeforeState==cvdc::MaskOwnerState::Positive && agrees))
                        ++frame.transparentPostIdChanged;
                } else if (composed && agrees && idBefore!=label) ++frame.transparentPostIdChanged;
                if (!idBefore) {
                    if (replayBefore && replayBefore<=frame.instances.targets.size()) {
                        auto& target=frame.instances.targets[replayBefore-1];
                        ++target.idPostZeroFromNative;
                        if (agrees) ++target.idPostZeroWithDepthMatch;
                    }
                }
                // Preserve the established depth-owner recovery counters
                // against the pre-transparent label, not a new foreground
                // owner replacing it on the composed output.
                const bool recovered=!depthOwnerRecovered.empty() && depthOwnerRecovered[source/4];
                if (recovered && idBeforeState==cvdc::MaskOwnerState::Positive) {
                    if (agrees) {
                        ++frame.postDepthOwnerRecovered;
                        ++frame.instances.targets[idBefore-1].idPostDepthOwnerRecovered;
                    } else {
                        ++frame.postDepthOwnerRejected;
                        ++frame.instances.targets[idBefore-1].idPostDepthOwnerRejected;
                    }
                }
                if (idBeforeState==cvdc::MaskOwnerState::Positive && !agrees) {
                    idBeforeState=cvdc::MaskOwnerState::DepthRejected;idBefore=UINT32_MAX;
                }
                if (label && label != UINT32_MAX)
                {
                    ++frame.postRendererIdCandidates;
                    if (agrees)
                    {
                        ++frame.postRendererIdAccepted;
                        ++frame.instances.targets[label - 1].postRendererIdPixels;
                    }
                    else
                    {
                        ++frame.postRendererIdRejected;
                        ++frame.instances.targets[label-1].idPostDepthRejected;
                        idState=cvdc::MaskOwnerState::DepthRejected;
                        label = UINT32_MAX;
                    }
                }
                if (label == UINT32_MAX) ++frame.postRendererIdUnknownPixels;
                CompareMaskLabels(frame,frame.postComparison,&cvdc::NpcMaskTarget::postComparison,
                    replayBefore,replayBeforeState,idBefore,idBeforeState);
                if (!transparentOverlay.empty())
                    CompareComposedLabels(frame.transparentPostComparison,replayLabel,replayState,label,idState);
                if (work.postRendererIdImage) std::memcpy(idMask.pixels.data() + dest, &label, 4);
            }
        }
    }
    frame.postRendererIdEvaluated=rendererId;
    frame.transparentPostCompared=rendererId && !transparentOverlay.empty();
}

uint32_t CopyFrame(void* stage, const rg_node_info* info)
{
    std::lock_guard lock(g_mutex);
    if (!g_registered || !info || info->declare || !info->cmdlist || info->view != 0) return 0;
    const bool post = stage != nullptr;
    if ((post && g_state != State::AwaitingPost) ||
        (!post && g_state != State::Armed && g_state != State::AwaitingPost)) return 0;
    if (GetTickCount64() >= g_selectionDeadline)
    {
        SetError(post ? "same-frame post-upscaling callback missed the selection deadline" : "frame selection deadline elapsed");
        g_state = State::TimedOut;
        return 0;
    }
    try
    {
        rg_vram_stats current{};
        current.struct_size = sizeof current;
        if (g_host->vram_stats(&current) != 0 || !current.frame)
            throw std::runtime_error("REDGraph frame/fence information unavailable");
        if (g_state == State::AwaitingPost)
        {
            if (current.frame != g_frame || info->view != g_view)
            {
                char message[256];
                sprintf_s(message, "capture sequence mismatch at %s: pre_frame=%llu current_frame=%llu pre_view=%u current_view=%u; both pairs rejected",
                    post ? "post" : "next pre", g_frame, current.frame, g_view, info->view);
                throw std::runtime_error(message);
            }
            if (!post) return 0; // A repeated pre callback cannot replace the first pair.
            if (info->cmdlist != g_captureList || GetCurrentThreadId() != g_captureThread)
                throw std::runtime_error("upscaling capture callbacks used different command lists or recording threads; both pairs rejected");
        }
        if (!post)
        {
            if (current.frame < g_firstOwnerFrame) return 0;
            // Alternate/menu graphs may lack scene resources. Wait for the first eligible pre frame.
            if (g_work.images[0] && !g_host->flow_texture(g_rgb, nullptr)) return 0;
            if ((g_work.mask || g_work.rendererId || g_work.images[1]) && !g_host->flow_texture(g_depth, nullptr)) return 0;
            if (g_work.mask || g_work.rendererId || g_work.camera || g_work.depthJournal || g_work.depthAudit)
                cvdc::SelectNpcInstanceFrame(current.frame);
            if (g_work.rawPose) g_poses = cvdc::SnapshotRootPoses();
            if (g_work.camera) g_cameras[0] = cvdc::ReadCaptureCamera(current.frame, info->view);
            g_nativeGpuMemory = current;
            g_frame = current.frame;
            RecordPair(*info, false);
            g_view = info->view;
            g_captureList = info->cmdlist;
            g_captureThread = GetCurrentThreadId();
            if (g_work.images[2] || g_work.images[3] || g_work.mask || g_work.rendererId ||
                g_work.camera || g_work.dlssInput || g_work.depthAudit || g_work.depthJournal)
                g_state = State::AwaitingPost;
            else
            {
                g_readbackDeadline = GetTickCount64() + TimeoutMs;
                g_state = State::Pending;
            }
        }
        else
        {
            g_postGpuMemory = current;
            if (g_work.camera) g_cameras[1] = cvdc::ReadCaptureCamera(current.frame, info->view);
            RecordPair(*info, true);
            if (g_work.rendererId)
            {
                const auto& native = g_copies[1].image;
                const auto result = g_host->renderer_id_seal(g_frame, native.width, native.height, info->cmdlist);
                if (result != 0 && result != RG_E_UNAVAILABLE)
                    throw std::runtime_error("native renderer ID copy recording failed: result=" + std::to_string(result));
            }
            const auto now = GetTickCount64();
            g_readbackDeadline = g_finalCapture ? now + TimeoutMs : g_selectionDeadline;
            if (now >= g_selectionDeadline)
            {
                SetError("finalizing the same-frame copies exceeded the selection deadline");
                g_state = State::TimedOut;
            }
            else g_state = State::Pending;
        }
        if (g_work.camera)
        {
            auto& camera = g_cameras[post ? 1 : 0];
            const auto after = cvdc::ReadCaptureCamera(current.frame, info->view);
            camera.writeAfter = after.write;
            camera.stableDuringCopy = camera.available && after.available && camera.write == after.write &&
                std::memcmp(camera.raw.data(), after.raw.data(), sizeof(camera.raw)) == 0;
        }
    }
    catch (const std::exception& e) { SetError(e.what()); g_state = State::Failed; }
    catch (...) { SetError("unexpected failure while recording image pairs"); g_state = State::Failed; }
    return post && g_work.mask ? RG_PASS_TOUCHED_STATE : 0; // Resolve changes compute PSO/root/heaps.
}
}

namespace cvdc
{
void RegisterFrameReadback(const rg_host* host)
{
    std::lock_guard lock(g_mutex);
    constexpr size_t size = offsetof(rg_host, transparent_mask_diagnostics) + sizeof(host->transparent_mask_diagnostics);
    if (!host || host->version != RG_HOST_API_VERSION || host->struct_size < size ||
        !host->device || !host->flow_register || !host->flow_texture || !host->flow_transition ||
        !host->node_wrap || !host->node_wrap_use || !host->node_register || !host->node_use ||
        !host->vram_stats || !host->retire || !host->mask_enable || !host->mask_arm ||
        !host->mask_begin || !host->mask_seal || !host->mask_snapshot || !host->mask_cancel || !host->mask_scene_copy ||
        !host->mask_draw_diagnostics || !host->renderer_id_probe || !host->renderer_hair_source ||
        !host->renderer_id_seal || !host->renderer_id_mask || !host->renderer_id_diagnostics_v3 ||
        !host->renderer_id_binding_diagnostics || !host->renderer_id_preparation || !host->renderer_id_fragments_raw ||
        !host->renderer_id_transparent_diagnostics || !host->renderer_id_scheduler || !host->renderer_id_diagnostics_v4 ||
        !host->renderer_id_preparation_v2 || !host->renderer_id_transparent_v2 || !host->renderer_id_set_entity_kind ||
        !host->renderer_id_scene_depth || !host->renderer_id_depth_proof || !host->coverage_diagnostics_v2 || !host->srv_registry_diagnostics ||
        !host->srv_registry_diagnostics_v2 || !host->gpu_retirement_status || !host->skinning_watch_state ||
        !host->coverage_vrs_diagnostics || !host->coverage_vrs_maps || !host->coverage_dither_states ||
        !host->renderer_id_set_background_tag || !host->renderer_id_fragments_owner_raw || !host->renderer_id_owner_raw_depth_proof || !host->mask_material_recovery ||
        !host->renderer_id_depth_owner_observation || !host->mask_depth_owner_replay ||
        !host->transparent_mask_native_color || !host->transparent_mask_read || !host->transparent_mask_diagnostics)
    {
        SetError("RGB/depth capture requires the REDGraph API bundled with this CVDC release");
        return;
    }
    g_host = host;
    if (host->mask_enable() != 0) { SetError("REDGraph trial mask API unavailable"); return; }
    const auto startMask = host->node_register("CVDC_BeginNpcMask", "CRenderNode_StartRender", &BeginMask, nullptr);
    g_rgb = host->flow_register("CVDC scene color", RgbHash);
    g_depth = host->flow_register("CVDC scene depth", DepthHash);
    g_modifiedDepth = host->flow_register("CVDC modified scene depth used by DLSS",0xdebf0c27u);
    g_upscaledDepth = host->flow_register("CVDC engine-upscaled depth", UpscaledDepthHash);
    // A separate node after the last upscaler keeps its declarations outside
    // the engine node's tag redirection, and both copies inside TXAA_Blurs.
    static int postStage = 1;
    const auto pre = host->node_wrap(PreCaptureNode, &CopyFrame, nullptr, nullptr);
    const auto post = host->node_register("CVDC_PostUpscalingCapture", PostCaptureNode, &CopyFrame, &postStage);
    g_registered = startMask > 0 && g_rgb > 0 && g_depth > 0 && g_modifiedDepth > 0 && g_upscaledDepth > 0 && pre > 0 && post > 0 &&
        host->node_wrap_use(pre, g_rgb, RG_FLOW_READ | RG_FLOW_KEEP) == 0 &&
        host->node_wrap_use(pre, g_depth, RG_FLOW_READ | RG_FLOW_KEEP) == 0 &&
        host->node_wrap_use(pre, g_modifiedDepth, RG_FLOW_READ | RG_FLOW_KEEP) == 0 &&
        host->node_use(post, g_rgb, RG_FLOW_READ | RG_FLOW_KEEP) == 0 &&
        host->node_use(post, g_upscaledDepth, RG_FLOW_READ | RG_FLOW_KEEP) == 0;
    if (!g_registered) SetError("REDGraph refused dual-pair capture registration or resource lifetime declarations");
}

bool ArmFrameReadback(uint64_t selectionDeadline, bool finalCapture, const CaptureWork& work, std::string& error)
{
    std::lock_guard lock(g_mutex);
    if (!g_registered || g_state != State::Idle)
    {
        error = g_registered ? "another readback is active" :
            (g_error[0] == 0 ? "REDGraph capture is not ready" : g_error.data());
        return false;
    }
    if (GetTickCount64() >= selectionDeadline) { error = "frame selection deadline elapsed before arming"; return false; }
    if (!PreviousGpuRetired(error)) {
        if (error.empty()) error = "previous capture GPU retirement pending";
        return false;
    }
    g_error[0] = 0;
    uint32_t hostWork = 0;
    if (work.mask) hostWork |= RG_CAPTURE_MASK;
    if (work.maskDetails) hostWork |= RG_CAPTURE_MASK_DETAILS;
    if (work.camera) hostWork |= RG_CAPTURE_CAMERA;
    if (work.projection) hostWork |= RG_CAPTURE_PROJECTION;
    if (work.dlssInput) hostWork |= RG_CAPTURE_DLSS_INPUT;
    if (work.depthAudit) hostWork |= RG_CAPTURE_DEPTH_AUDIT;
    if (work.depthJournal) hostWork |= RG_CAPTURE_DEPTH_JOURNAL;
    if (work.rendererIdRequested) hostWork |= RG_CAPTURE_RENDERER_ID | RG_CAPTURE_MATERIAL_RECOVERY;
    if (finalCapture && work.rendererIdRequested) hostWork |= RG_CAPTURE_DEPTH_OWNER_DIAGNOSTICS;
    if (finalCapture && work.excludedCrowdFilter) hostWork |= RG_CAPTURE_TRANSPARENT_MASK;
    if (finalCapture && (work.maskDetails || work.rendererIdRequested)) hostWork |= RG_CAPTURE_COVERAGE_DIAGNOSTICS;
    if (finalCapture && work.excludedCrowdFilter) hostWork |= RG_CAPTURE_EXCLUDED_CROWD;
    const auto cleanupFailedArm = [&]() noexcept {
        bool cleaned = true;
        if (hostWork) try { g_host->mask_cancel(); } catch (...) { cleaned = false; }
        if (work.mask || work.rendererId || work.camera) try { CancelNpcInstanceCapture(); } catch (...) { cleaned = false; }
        if (hostWork) TrackRetirement();
        if (!cleaned) g_retireAfter = UINT64_MAX;
        return cleaned;
    };
    g_firstOwnerFrame = 0;
    try { g_firstOwnerFrame = ArmNpcInstanceCapture(hostWork, work.maskDetails, work.skinning, work.skinningDetails, !finalCapture); }
    catch (...) { cleanupFailedArm(); throw; }
    if (!g_firstOwnerFrame) {
        error = cleanupFailedArm() ? "cannot arm the selected render observations" : "capture arm failed; GPU retirement cannot be verified";
        return false;
    }
    g_work = work;
    g_selectionDeadline = selectionDeadline;
    g_finalCapture = finalCapture;
    g_transparentColorStatus="not_requested";
    g_marker = 0x4356444300000000ull | ((++g_sequence & 0x1fffffffull) << 3);
    g_state = State::Armed;
    return true;
}

ReadbackResult PollFrameReadback(CapturedFrame& frame, std::string& error)
{
    std::lock_guard lock(g_mutex);
    auto failure = ReadbackResult::Failed;
    try
    {
        if (g_state == State::Idle) throw std::runtime_error("readback was cancelled");
        if (g_state == State::Failed) throw std::runtime_error(g_error.data());
        if (g_state == State::TimedOut || GetTickCount64() >= (g_state == State::Pending ? g_readbackDeadline : g_selectionDeadline))
        {
            failure = g_finalCapture && g_state == State::Pending ? ReadbackResult::FenceTimedOut : ReadbackResult::TimedOut;
            if (g_state == State::TimedOut) throw std::runtime_error(g_error.data());
            if (g_state == State::Armed) throw std::runtime_error("no eligible pre-upscaling frame within 5 seconds");
            if (g_state == State::AwaitingPost) throw std::runtime_error("post-upscaling callback did not complete the same frame within 5 seconds");
            std::ostringstream reason;
            reason << (g_finalCapture ? "final GPU fence or markers timed out" : "preliminary GPU readback exceeded the selection budget")
                   << " frame=" << g_frame << " view=" << g_view << " marker=" << g_marker;
            throw std::runtime_error(reason.str());
        }
        if (g_state != State::Pending) return ReadbackResult::Waiting;
        rg_vram_stats stats{};
        stats.struct_size = sizeof stats;
        if (g_host->vram_stats(&stats) != 0)
            throw std::runtime_error("cannot query GPU completion fence");
        if (stats.fence_completed == std::numeric_limits<uint64_t>::max())
            throw std::runtime_error("D3D12 device was removed");
        // Host signal N precedes graph N. Signal N+1 follows this graph's direct-queue copies.
        if (stats.fence_completed < g_frame + 1) return ReadbackResult::Waiting;
        for (size_t index = 0; index < g_copies.size(); ++index)
        {
            auto& copy = g_copies[index];
            if (!copy.buffer) continue;
            const auto omitDepthOwner=[&]() {
                g_host->retire(copy.buffer.Detach());copy={};g_depthOwnerReplayCopyOmitted=true;
            };
            void* mapped = nullptr;
            D3D12_RANGE read{0, static_cast<SIZE_T>(copy.size)};
            const HRESULT mappedResult=copy.buffer->Map(0, &read, &mapped);
            if (index==6 && (FAILED(mappedResult) || !mapped)) {omitDepthOwner();continue;}
            if (index==0 && OptionalTransparentRgb() && (FAILED(mappedResult) || !mapped)) {
                OmitTransparentRgb("native_color_map_failed");continue;
            }
            Check(mappedResult, "Map completed readback");
            uint64_t marker = 0;
            std::memcpy(&marker, static_cast<const uint8_t*>(mapped) + copy.markerOffset, sizeof marker);
            D3D12_RANGE none{0, 0};
            if (marker != g_marker + index)
            {
                copy.buffer->Unmap(0, &none);
                if (index==6) {omitDepthOwner();continue;}
                if (index==0 && OptionalTransparentRgb()) {OmitTransparentRgb("native_color_marker_missing");continue;}
                return ReadbackResult::Waiting; // Fence alone cannot prove that this command list was submitted.
            }
            try
            {
                copy.image.pixels.resize(size_t(copy.image.rowBytes) * copy.image.height);
                for (uint32_t row = 0; row < copy.image.height; ++row)
                    std::memcpy(copy.image.pixels.data() + size_t(row) * copy.image.rowBytes,
                        static_cast<const uint8_t*>(mapped) + copy.footprint.Offset +
                            size_t(row) * copy.image.gpuRowPitch, copy.image.rowBytes);
            }
            catch (...) {
                copy.buffer->Unmap(0, &none);
                if(index==6) {omitDepthOwner();continue;}
                if(index==0 && OptionalTransparentRgb()) {OmitTransparentRgb("native_color_cpu_budget");continue;}
                throw;
            }
            copy.buffer->Unmap(0, &none);
            frame.copyMask |= uint32_t(1) << index;
        }
        if (g_work.mask)
        {
        if (!g_sparseStatus) throw std::runtime_error("sparse mask status readback missing");
        void* statusData=nullptr; D3D12_RANGE statusRange{0,16}, noWrite{0,0};
        Check(g_sparseStatus->Map(0,&statusRange,&statusData),"Map sparse mask status");
        uint32_t status[4]{}; std::memcpy(status,statusData,sizeof(status)); g_sparseStatus->Unmap(0,&noWrite);
        frame.maskSparseEntries=status[0]; frame.maskSparseFlags=status[1];
        if (status[1] || status[0]>g_maskInfo.sparse_entry_capacity)
        {
            char message[224];
            sprintf_s(message,"sparse NPC mask rejected: entries=%u capacity=%u flags=0x%X (1=pool overflow, 2=invalid list); no capture published",
                status[0],g_maskInfo.sparse_entry_capacity,status[1]);
            throw std::runtime_error(message);
        }
        }
        // The individual host proof getters freeze at distinct times. Cover
        // their entire readback interval so later discovery cannot invalidate
        // an earlier t0 certificate while we consume another getter.
        const bool usesSrvProof=g_work.depthAudit || g_work.depthJournal ||
            (g_finalCapture && (g_work.maskDetails || g_work.rendererIdRequested));
        const auto srvEpochBefore=usesSrvProof?ReadSrvProvenanceEpoch():std::nullopt;
        frame.preDlss.rgb = std::move(g_copies[0].image);
        frame.preDlss.depth = std::move(g_copies[1].image);
        frame.postDlss.rgb = std::move(g_copies[2].image);
        frame.postDlss.depth = std::move(g_copies[3].image);
        if (g_work.mask || g_work.rendererId || g_work.camera) frame.instances = TakeNpcInstanceCapture(g_frame);
        if (g_work.mask)
        {
        if(frame.instances.skinningOverflow)throw std::runtime_error("skinning snapshot memory budget exceeded; no capture published");
        frame.maskCandidatePixels = frame.maskVisiblePixels = 0;
        frame.maskInfo = {sizeof(rg_mask_info)};
        if (g_work.maskDetails)
        {
            frame.maskSkips.resize(RG_MASK_DRAW_DIAGNOSTIC_CAPACITY);
            frame.maskReplays.resize(RG_MASK_DRAW_DIAGNOSTIC_CAPACITY);
            if (g_host->mask_draw_diagnostics(g_frame, &frame.maskInfo, &frame.maskDiagnostics,
                    frame.maskSkips.data(), RG_MASK_DRAW_DIAGNOSTIC_CAPACITY,
                    frame.maskReplays.data(), RG_MASK_DRAW_DIAGNOSTIC_CAPACITY) != 0 ||
                frame.maskInfo.skips_count > RG_MASK_DRAW_DIAGNOSTIC_CAPACITY ||
                frame.maskDiagnostics.replays_count > RG_MASK_DRAW_DIAGNOSTIC_CAPACITY)
                throw std::runtime_error("mask draw diagnostics unavailable");
            frame.maskSkips.resize(frame.maskInfo.skips_count);
            frame.maskReplays.resize(frame.maskDiagnostics.replays_count);
            try
            {
                frame.rendererProbeDraws.resize(RG_RENDERER_PROBE_DRAW_CAPACITY);
                rg_renderer_probe_info info{sizeof(info)};
                if (g_host->renderer_id_probe(g_frame, &info, frame.rendererProbeDraws.data(),
                        RG_RENDERER_PROBE_DRAW_CAPACITY) == 0 &&
                    info.frame == g_frame && info.version == RG_RENDERER_PROBE_VERSION &&
                    info.draw_count <= frame.rendererProbeDraws.size())
                {
                    frame.rendererProbe = info;
                    frame.rendererProbeDraws.resize(info.draw_count);
                }
                else frame.rendererProbeDraws.clear();
            }
            catch (const std::bad_alloc&) { frame.rendererProbeDraws.clear(); }
            auto& probe = frame.hairSource;
            auto& source = frame.hairSourceImage;
            if (g_host->renderer_hair_source(g_frame, &probe, nullptr, 0) == 0 &&
                probe.verified && probe.frame == g_frame && probe.width && probe.height &&
                probe.width == frame.preDlss.depth.width && probe.height == frame.preDlss.depth.height)
            {
                try
                {
                    source.pixels.resize(uint64_t(probe.width)*probe.height*4);
                    if (g_host->renderer_hair_source(g_frame, &probe, source.pixels.data(), source.pixels.size()) == 0 &&
                        probe.verified && probe.frame == g_frame)
                    {
                        source.width = probe.width;
                        source.height = probe.height;
                        source.sourceFormat = probe.source_format;
                        source.footprintFormat = source.fileFormat = DXGI_FORMAT_R32_UINT;
                        source.rowBytes = source.width * 4;
                    }
                    else source.pixels.clear();
                }
                catch (const std::bad_alloc&) { source.pixels.clear(); }
            }
            if (probe.verified && source.pixels.empty())
            {
                probe.verified = 0;
                probe.reason = RG_HAIR_CPU_READ_FAILED;
            }
        }
        else if (g_host->mask_snapshot(&frame.maskInfo, nullptr, 0) != 0)
            throw std::runtime_error("mask metadata unavailable");
        if (frame.maskInfo.status != 3 || frame.maskInfo.frame != g_frame ||
            !frame.maskInfo.graph_validated || !frame.maskInfo.clear_recorded || !frame.maskInfo.copy_recorded || !frame.maskInfo.scene_copy_recorded)
            throw std::runtime_error("mask metadata/frame changed before GPU completion");
        frame.maskInfo.labels=nullptr;
        frame.maskInfo.sparse_status=nullptr;
        if(frame.maskInfo.target_count!=frame.instances.targets.size())throw std::runtime_error("target/label table mismatch");
        frame.npcMask=std::move(g_copies[4].image);
        if(frame.npcMask.fileFormat!=DXGI_FORMAT_R32_UINT || frame.npcMask.width!=frame.preDlss.depth.width || frame.npcMask.height!=frame.preDlss.depth.height ||
           frame.npcMask.pixels.size()!=uint64_t(frame.npcMask.width)*frame.npcMask.height*sizeof(uint32_t))
            throw std::runtime_error("GPU labels/native depth dimensions or format mismatch");
        frame.maskAmbiguousPixels=0;
        for(size_t offset=0;offset<frame.npcMask.pixels.size();offset+=4)
        {
            uint32_t label=0;std::memcpy(&label,frame.npcMask.pixels.data()+offset,4);
            if(label==UINT32_MAX){++frame.maskAmbiguousPixels;continue;}
            if(label>frame.instances.targets.size())throw std::runtime_error("GPU produced a label outside the target table");
            if(label){++frame.maskVisiblePixels;++frame.instances.targets[label-1].nativePixels;}
        }
        frame.maskCandidatePixels=frame.maskVisiblePixels+frame.maskAmbiguousPixels;
        if (g_work.rendererIdRequested) {
            auto& proof=frame.materialRecovery;
            if (g_host->mask_material_recovery(g_frame,&proof) ||
                proof.version!=RG_MASK_MATERIAL_RECOVERY_VERSION || proof.frame!=g_frame ||
                proof.status>RG_MATERIAL_RECOVERY_UNAVAILABLE || proof.status==RG_MATERIAL_RECOVERY_NOT_REQUESTED ||
                proof.labels!=g_materialRecoveryInfo.labels)
                throw std::runtime_error("material recovery metadata changed before GPU completion");
            proof.labels=nullptr;
            if (proof.status==RG_MATERIAL_RECOVERY_RECORDED) {
                if (!proof.recorded_ranges || !proof.draw_dsv_id || proof.draw_dsv_id!=proof.scene_dsv_id ||
                    proof.width!=frame.npcMask.width || proof.height!=frame.npcMask.height)
                    throw std::runtime_error("invalid original-rate material depth provenance");
                auto& image=frame.materialRecoveryImage;
                image=std::move(g_copies[5].image);
                if (image.fileFormat!=DXGI_FORMAT_R32_UINT || image.width!=proof.width || image.height!=proof.height ||
                    image.pixels.size()!=frame.npcMask.pixels.size())
                    throw std::runtime_error("invalid material recovery image");
                for (size_t offset=0;offset<image.pixels.size();offset+=4) {
                    uint32_t label=0,replayLabel=0;
                    float sceneDepth=0;
                    std::memcpy(&label,image.pixels.data()+offset,4);
                    if (!label) continue;
                    std::memcpy(&replayLabel,frame.npcMask.pixels.data()+offset,4);
                    std::memcpy(&sceneDepth,frame.preDlss.depth.pixels.data()+offset,4);
                    if (label!=replayLabel || label>frame.instances.targets.size() || !ValidSceneDepth(sceneDepth))
                        throw std::runtime_error("material recovery pixel lacks matching positive replay and scene depth");
                    ++frame.materialRecoveryProofPixels;
                }
            }
        }
        if (g_finalCapture && g_work.rendererIdRequested) {
            auto& proof=frame.depthOwnerReplay;
            frame.depthOwnerReplayCopyOmitted=g_depthOwnerReplayCopyOmitted;
            const bool validMetadata=g_host->mask_depth_owner_replay(g_frame,&proof)==0 &&
                proof.version==RG_MASK_DEPTH_OWNER_REPLAY_VERSION && proof.frame==g_frame &&
                proof.status<=RG_DEPTH_OWNER_REPLAY_UNAVAILABLE && proof.status!=RG_DEPTH_OWNER_REPLAY_NOT_REQUESTED &&
                proof.labels==g_depthOwnerReplayInfo.labels;
            if (!validMetadata) {
                proof={sizeof(proof),RG_MASK_DEPTH_OWNER_REPLAY_VERSION,RG_DEPTH_OWNER_REPLAY_UNAVAILABLE};
                frame.depthOwnerReplayCopyOmitted=true;
            }
            proof.labels=nullptr;
            if (proof.status==RG_DEPTH_OWNER_REPLAY_RECORDED && !frame.depthOwnerReplayCopyOmitted) {
                auto& image=frame.depthOwnerReplayImage;
                image=std::move(g_copies[6].image);
                bool valid=proof.recorded_ranges && proof.draw_dsv_id && proof.draw_dsv_id==proof.scene_dsv_id &&
                    proof.width==frame.npcMask.width && proof.height==frame.npcMask.height &&
                    image.fileFormat==DXGI_FORMAT_R32_UINT && image.width==proof.width && image.height==proof.height &&
                    image.pixels.size()==frame.npcMask.pixels.size();
                for (size_t offset=0;valid && offset<image.pixels.size();offset+=4) {
                    uint32_t label=0,replayLabel=0;float sceneDepth=0;
                    std::memcpy(&label,image.pixels.data()+offset,4);
                    if (!label) continue;
                    std::memcpy(&replayLabel,frame.npcMask.pixels.data()+offset,4);
                    std::memcpy(&sceneDepth,frame.preDlss.depth.pixels.data()+offset,4);
                    valid=label==replayLabel && label<=frame.instances.targets.size() && ValidSceneDepth(sceneDepth);
                    if (valid) ++frame.depthOwnerProofPixels;
                }
                if (!valid) {image={};frame.depthOwnerProofPixels=0;proof.status=RG_DEPTH_OWNER_REPLAY_UNAVAILABLE;frame.depthOwnerReplayCopyOmitted=true;}
            }
            // A completed copy with NO_DRAWS, invalid provenance, or a
            // discarded image must not keep an unaccounted CPU pixel vector.
            if (frame.depthOwnerReplayImage.pixels.empty()) {
                if (g_copies[6].buffer) g_host->retire(g_copies[6].buffer.Detach());
                g_copies[6]={};
            }
        }
        }
        if (!g_work.mask && (g_work.depthAudit || g_work.dlssInput || g_work.depthJournal || g_work.camera))
        {
            rg_mask_info observation{sizeof(observation)};
            if (g_host->mask_snapshot(&observation,nullptr,0)!=0 || observation.frame!=g_frame || observation.status==4)
                throw std::runtime_error("selected render observation failed or changed before completion");
        }
        frame.preDlss.camera = g_cameras[0];
        frame.poses = std::move(g_poses);
        frame.postDlss.camera = g_cameras[1];
        const void* cameraResources[4]={g_cameraResources[0].Get(),g_cameraResources[1].Get(),g_cameraResources[2].Get(),g_cameraResources[3].Get()};
        rg_camera_depth depthProof{sizeof(depthProof)};
        int32_t auditResult=RG_E_UNAVAILABLE;
        if(g_work.depthAudit && frame.preDlss.depth.fileFormat==DXGI_FORMAT_R32_FLOAT)
            auditResult=g_host->camera_depth_audit_snapshot(g_frame,cameraResources[1],cameraResources[3],frame.preDlss.depth.pixels.data(),frame.preDlss.depth.pixels.size(),frame.preDlss.depth.width,frame.preDlss.depth.height,&depthProof);
        if (g_work.depthAudit && frame.preDlss.depth.fileFormat != DXGI_FORMAT_R32_FLOAT)
            throw std::runtime_error("ModifyDepth audit requires float32 native depth");
        if (g_work.dlssInput && !g_work.depthAudit) g_host->camera_depth_tag_info(g_frame, &depthProof);
        if(auditResult==RG_E_ARG)throw DepthReadbackFailure("audit_api_contract",depthProof,auditResult,g_frame,stats.fence_completed);
        if(depthProof.audit_readback_failed || depthProof.producer_status==1)throw DepthReadbackFailure("producer_replay_readback",depthProof,auditResult,g_frame,stats.fence_completed);
        if (g_work.dlssInput && depthProof.status==2 && depthProof.tag_accepted && depthProof.evaluation_linked) {
            auto& image=frame.dlssInputDepth;image.width=depthProof.width;image.height=depthProof.height;
            image.sourceFormat=depthProof.format;image.fileFormat=DXGI_FORMAT_R32_FLOAT;image.footprintFormat=depthProof.snapshot_footprint_format;
            image.rowBytes=image.width*4;image.gpuRowPitch=depthProof.snapshot_row_pitch;
            image.pixels.resize(uint64_t(image.rowBytes)*image.height);
            const auto pixelsResult=g_host->camera_depth_pixels(g_frame,image.pixels.data(),image.pixels.size());
            if(pixelsResult!=0)
                throw DepthReadbackFailure("tagged_depth_pixels",depthProof,pixelsResult,g_frame,stats.fence_completed);
        }
        std::vector<uint8_t> depthOwnerRecovered;
        if (g_work.rendererId)
        {
            ReadRendererId(frame,depthOwnerRecovered);
            if (g_work.rendererIdRequested || (g_work.maskDetails && frame.excludedCrowdEvidenceAvailable)) ReadRendererIdDiagnostics(frame);
            if (frame.rendererIdEmptyAccepted && (frame.rendererIdTransparent.graph_status!=RG_ID_TRANSPARENT_GRAPH_OBSERVED ||
                frame.rendererIdTransparent.legacy.row_count || frame.rendererIdTransparent.legacy.unlisted_ranges)) {
                frame.rendererIdEmptyAccepted=false;
                frame.rendererIdEmptyPolicy="unverified_transparent_npc";
                frame.rendererIdImage={};
            }
        }
        if (g_finalCapture && (g_work.maskDetails || g_work.rendererIdRequested)) ReadCoverageDiagnostics(frame);
        if (g_work.mask) {
            auto& scheduler=frame.rendererIdScheduler;
            if (!ReserveCaptureDiagnosticBytes(g_frame,sizeof(scheduler)) || g_host->renderer_id_scheduler(g_frame,&scheduler)!=0 ||
                scheduler.version!=RG_RENDERER_ID_SCHEDULER_VERSION || scheduler.frame!=g_frame || scheduler.source_bytes>scheduler.source_budget)
                throw std::runtime_error("mask PSO scheduler diagnostics unavailable or inconsistent");
        }
        auto transparentOverlay=ComposeTransparentMasks(frame,depthOwnerRecovered);
        if (OptionalTransparentRgb()) {
            // This colour exists only to validate transparency. It must not
            // change output selection or unrelated RGB-quality filtering.
            std::vector<uint8_t>().swap(frame.preDlss.rgb.pixels);
            if (g_copies[0].buffer) g_host->retire(g_copies[0].buffer.Detach());
            g_copies[0]={};
        }
        BuildPostMasks(frame,g_work,depthOwnerRecovered,transparentOverlay);
        // A selected diagnostic capture can reproduce the native composition
        // from the two uncomposed labels at affected pixels and the resolved
        // candidate/verified owner. Keep it separate from the dataset masks.
        if (g_work.maskDetails && TransparentRequested()) {
            frame.transparentCompositionProofStatus="no_composed_pixels";
            if (!transparentOverlay.empty()) {
                static_assert(sizeof(cvdc::TransparentOverlayPixel)==4*sizeof(uint32_t));
                try {
                    auto& proof=frame.transparentCompositionProof;
                    proof.width=frame.preDlss.depth.width;proof.height=frame.preDlss.depth.height;
                    proof.sourceFormat=proof.footprintFormat=proof.fileFormat=DXGI_FORMAT_R32G32B32A32_UINT;
                    proof.rowBytes=proof.width*uint32_t(sizeof(cvdc::TransparentOverlayPixel));
                    proof.pixels.resize(transparentOverlay.size()*sizeof(cvdc::TransparentOverlayPixel));
                    std::memcpy(proof.pixels.data(),transparentOverlay.data(),proof.pixels.size());
                    frame.transparentCompositionProofStatus="saved";
                } catch (const std::bad_alloc&) {
                    frame.transparentCompositionProof={};frame.transparentCompositionProofStatus="allocation";
                }
            }
        }
        std::vector<cvdc::TransparentOverlayPixel>().swap(transparentOverlay);
        std::vector<uint8_t>().swap(depthOwnerRecovered);
        // The classic DDS has always exposed ambiguous replay labels as zero.
        // Preserve the internal ambiguity through all comparisons first.
        if(g_work.mask && frame.maskAmbiguousPixels)for(size_t offset=0;offset<frame.npcMask.pixels.size();offset+=4) {
            uint32_t label=0;std::memcpy(&label,frame.npcMask.pixels.data()+offset,4);
            if(label==UINT32_MAX){label=0;std::memcpy(frame.npcMask.pixels.data()+offset,&label,4);}
        }
        // Retain the original producer input without conversion. A uint32 map
        // records bit differences, including signed zero; no epsilon is used.
        if (g_work.depthJournal)
        {
        const auto traceResult=g_host->camera_depth_trace(g_frame,&frame.depthTrace,nullptr,0,nullptr,0);
        if(traceResult!=0)throw std::runtime_error("ModifyDepth journal query failed: result="+std::to_string(traceResult));
        const uint64_t journalBytes=uint64_t(frame.depthTrace.event_count)*sizeof(rg_depth_write_event)+uint64_t(frame.depthTrace.node_count)*sizeof(rg_depth_trace_node);
        if(!ReserveCaptureDiagnosticBytes(g_frame,journalBytes))
            throw std::runtime_error("ModifyDepth diagnostic CPU budget exceeded");
        frame.depthWrites.resize(frame.depthTrace.event_count);frame.depthTraceNodes.resize(frame.depthTrace.node_count);
        // The completed fence plus existing image markers permits readback,
        // but does not promote every journal command to executed/pixel-writing.
        const auto journalResult=g_host->camera_depth_trace(g_frame,&frame.depthTrace,frame.depthWrites.data(),uint32_t(frame.depthWrites.size()),frame.depthTraceNodes.data(),uint32_t(frame.depthTraceNodes.size()));
        if(journalResult!=0)throw std::runtime_error("ModifyDepth journal copy failed: result="+std::to_string(journalResult));
        }
        rg_depth_trace_info inputInfo{sizeof(inputInfo)};
        if(g_work.depthAudit && g_host->camera_depth_input_info(g_frame, &inputInfo)==0) {
            auto& input=frame.modifyDepthInput;input.width=depthProof.producer_width;input.height=depthProof.producer_height;
            if(input.width!=frame.preDlss.depth.width || input.height!=frame.preDlss.depth.height || inputInfo.constants_words!=1004)
                throw std::runtime_error("ModifyDepth input extent/constants contract mismatch");
            input.fileFormat=DXGI_FORMAT_R32_FLOAT;input.sourceFormat=inputInfo.input_format;input.footprintFormat=inputInfo.input_footprint_format;
            input.rowBytes=input.width*4;input.gpuRowPitch=inputInfo.input_row_pitch;
            const uint64_t bytes=uint64_t(input.rowBytes)*input.height;
            uint64_t total=bytes*2+frame.preDlss.rgb.pixels.size()+frame.preDlss.depth.pixels.size()+frame.postDlss.rgb.pixels.size()+frame.postDlss.depth.pixels.size()+frame.npcMask.pixels.size()+frame.npcMaskPostDlss.pixels.size()+frame.dlssInputDepth.pixels.size()+frame.rendererIdImage.pixels.size()+frame.rendererIdPostDlss.pixels.size()+frame.hairSourceImage.pixels.size()+frame.materialRecoveryImage.pixels.size()+frame.depthOwnerReplayImage.pixels.size()+frame.depthOwnerRawImage.pixels.size()+frame.transparentCompositionProof.pixels.size();
            if ((total>MaxCaptureBytes || frame.rendererIdRawImage.pixels.size()>MaxCaptureBytes-total) &&
                !frame.transparentCompositionProof.pixels.empty()) {
                total-=frame.transparentCompositionProof.pixels.size();frame.transparentCompositionProof={};
                frame.transparentCompositionProofStatus="image_budget";
            }
            if ((total>MaxCaptureBytes || frame.rendererIdRawImage.pixels.size()>MaxCaptureBytes-total) &&
                (!frame.depthOwnerRawImage.pixels.empty() || !frame.depthOwnerReplayImage.pixels.empty())) {
                total-=frame.depthOwnerRawImage.pixels.size()+frame.depthOwnerReplayImage.pixels.size();
                frame.depthOwnerRawFileOmitted|=!frame.depthOwnerRawImage.pixels.empty();
                frame.depthOwnerReplayFileOmitted|=!frame.depthOwnerReplayImage.pixels.empty();
                frame.depthOwnerRawImage={};frame.depthOwnerReplayImage={};
            }
            if (frame.rendererIdRawImage.pixels.size()>MaxCaptureBytes || total>MaxCaptureBytes-frame.rendererIdRawImage.pixels.size()) {
                if (!frame.rendererIdRawImage.pixels.empty()) {
                    std::vector<uint8_t>().swap(frame.rendererIdRawImage.pixels);frame.rendererIdRawBudgetOmitted=true;
                }
            }
            if(total>MaxCaptureBytes)throw std::runtime_error("ModifyDepth diagnostic image budget exceeded");
            if (!ReserveCaptureDiagnosticBytes(g_frame,1004*sizeof(uint32_t)))
                throw std::runtime_error("ModifyDepth constants CPU budget exceeded");
            input.pixels.resize(bytes);frame.modifyDepthConstants.resize(1004);
            const auto result=g_host->camera_depth_input_pixels(g_frame,input.pixels.data(),bytes,frame.modifyDepthConstants.data(),1004);
            if(result!=0)throw DepthReadbackFailure("modify_depth_input_export",depthProof,result,g_frame,stats.fence_completed);
            uint64_t mismatches=0;
            frame.modifyDepthDifference=DepthDifference(input,frame.preDlss.depth,mismatches);
            if(mismatches!=depthProof.producer_input_differences || depthProof.producer_compared_pixels!=uint64_t(input.width)*input.height)
                throw std::runtime_error("ModifyDepth difference export disagrees with full audit");
        }
        if (g_finalCapture && (g_work.maskDetails || g_work.rendererIdRequested)) RevalidateDeferredCoverage(frame);
        if(usesSrvProof) {
            frame.srvRegistryResult=ReadSrvRegistry(frame.srvRegistry);
            if(!srvEpochBefore || frame.srvRegistryResult || frame.srvRegistry.provenance_epoch!=*srvEpochBefore)
                RevokeSrvEvidence(frame,depthProof);
        }
        // The host may already have rejected the t0 certificate before our
        // first epoch observation. Keep raw input and bit-comparison counts as
        // diagnostics, but do not publish an image claiming its relationship.
        if(!depthProof.producer_input_snapshot_verified && depthProof.producer_reason==RG_DEPTH_AUDIT_T0_DESCRIPTOR_UNKNOWN)
            frame.modifyDepthDifference={};
        if (g_work.camera) VerifyCaptureCameras(frame.preDlss.camera,frame.postDlss.camera,frame.preDlss.depth.width,frame.preDlss.depth.height,frame.postDlss.depth.width,frame.postDlss.depth.height,g_captureList,cameraResources,depthProof);
        frame.depthProof = depthProof;
        if(depthProof.status==1 && g_work.depthAudit)throw DepthReadbackFailure("tagged_depth_readback",depthProof,auditResult,g_frame,stats.fence_completed);
        if(frame.preDlss.camera.gpu.status==1) {
            const auto& camera=frame.preDlss.camera.gpu;
            std::ostringstream message;
            message << "camera capture rejected: stage=gpu_readback frame=" << g_frame
                    << " completed_fence=" << stats.fence_completed << " status=" << camera.status
                    << " failure_reason=" << camera.failure_reason << " draw=" << camera.draw_id;
            throw std::runtime_error(message.str());
        }
        frame.executed = g_work;
        frame.frame = g_frame;
        frame.view = g_view;
        frame.marker = g_marker;
        frame.completedFence = stats.fence_completed;
        frame.nativeGpuMemory = g_nativeGpuMemory;
        frame.postGpuMemory = g_postGpuMemory;
        frame.readbackGpuMemory = stats;
        frame.previousRetireAfter = g_previousRetireAfter;
        frame.previousReaped = g_previousReaped;
        g_previousRetireAfter = 0;
        g_previousReaped = 0;
        ReleaseCopies();
        frame.retireAfter = g_retireAfter;
        g_state = State::Idle;
        return ReadbackResult::Ready;
    }
    catch (const std::exception& e) { error = e.what(); }
    catch (...) { error = "unexpected CPU readback failure"; }
    CancelNpcInstanceCapture();
    ReleaseCopies();
    g_state = State::Idle;
    return failure;
}

void CancelFrameReadback()
{
    std::lock_guard lock(g_mutex);
    CancelNpcInstanceCapture();
    ReleaseCopies();
    TrackRetirement(true);
    g_state = State::Idle;
}

bool FrameReadbackGpuRetired(std::string& error)
{
    std::lock_guard lock(g_mutex);
    return PreviousGpuRetired(error);
}

void NoteCapturePoseRetirement()
{
    std::lock_guard lock(g_mutex);
    TrackRetirement(true);
}

void ShutdownFrameReadback()
{
    std::lock_guard lock(g_mutex);
    CancelNpcInstanceCapture();
    g_registered = false;
    ReleaseCopies();
    g_state = State::Idle;
    g_retireAfter = 0;
    g_previousRetireAfter = 0;
    g_previousReaped = 0;
    g_waitRetiredPalettes = false;
    g_host = nullptr;
}
}

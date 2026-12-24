#include "capture.hpp"
#include "rig_profile.hpp"
#include "renderer_id_empty.hpp"
#include "frame_readback.hpp"
#include "render_collector.hpp"
#include "settings.hpp"

#include <Windows.h>
#include <ShlObj.h>
#include <objbase.h>
#include <dxgiformat.h>
#include <RED4ext/CName.hpp>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <iomanip>
#include <limits>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <sstream>
#include <span>
#include <stdexcept>
#include <system_error>
#include <thread>
#include <unordered_set>
#include <unordered_map>

namespace
{
namespace fs = std::filesystem;
std::mutex g_mutex;
std::condition_variable g_changed;
std::thread g_worker;
bool g_stop = false, g_busy = false, g_cancel = false;
cvdc::CaptureStatus g_cancelStatus=cvdc::CaptureStatus::Cancelled;
cvdc::CaptureGate g_captureGate=cvdc::CaptureGate::CarryStateUnavailable;
uint64_t g_gateRevision=0;
bool g_publishing = false, g_storageReady = false, g_storageFailed = false;
uint64_t g_storageLimit = cvdc::DefaultStorageLimit;
std::optional<uint64_t> g_limitAfterPublication;
constexpr uint64_t SelectionTimeout = 5000, FinalArmingWindow = 1000;
constexpr uint32_t EmptyRegistryRetryReason = 1u << 3;
struct CaptureJob
{
    std::wstring id;
    cvdc::CaptureSelection selection;
    cvdc::CaptureSource source;
    uint64_t accepted;
};
std::optional<CaptureJob> g_job;
std::optional<cvdc::CaptureOutcome> g_outcome;
struct CaptureAbort : std::runtime_error
{
    CaptureAbort(cvdc::CaptureStatus result, const std::string& message) : std::runtime_error(message), status(result) {}
    cvdc::CaptureStatus status;
};
cvdc::CaptureStatus GateStatus(cvdc::CaptureGate gate) noexcept
{
    using enum cvdc::CaptureGate;
    switch(gate) {
    case CarriedBody:return cvdc::CaptureStatus::CarriedBody;
    case CarryStateUnavailable:return cvdc::CaptureStatus::CarryStateUnavailable;
    case SceneTransition:return cvdc::CaptureStatus::SceneTransition;
    case GameplayUnavailable:return cvdc::CaptureStatus::GameplayUnavailable;
    case NotObserved:return cvdc::CaptureStatus::CarryStateUnavailable;
    default:return cvdc::CaptureStatus::Cancelled;
    }
}
void ThrowIfCancelledLocked(const char* message)
{
    if(g_stop)throw CaptureAbort(cvdc::CaptureStatus::Cancelled,message);
    if(!g_cancel)return;
    using enum cvdc::CaptureStatus;
    switch(g_cancelStatus) {
    case CarriedBody:throw CaptureAbort(CarriedBody,"carried_body: active carrying state or observed shoulder attachment");
    case CarryStateUnavailable:throw CaptureAbort(CarryStateUnavailable,"carried_body_state_unavailable: required game-thread observation unavailable");
    case SceneTransition:throw CaptureAbort(SceneTransition,"scene_transition: game state restoration observed");
    case GameplayUnavailable:throw CaptureAbort(GameplayUnavailable,"gameplay_unavailable: menu, lost player or unavailable gameplay state");
    default:throw CaptureAbort(g_cancelStatus,message);
    }
}
void ConfirmFinalGameplayGate()
{
    std::unique_lock lock(g_mutex);
    ThrowIfCancelledLocked("capture cancelled after GPU readback");
    const auto revision=g_gateRevision;
    // A fresh Running update after readback catches a carrying/restore change
    // around the target frame. The worker does not call game objects.
    if(!g_changed.wait_for(lock,std::chrono::milliseconds(1000),[&] {return g_stop || g_cancel || g_gateRevision!=revision;}))
        throw CaptureAbort(cvdc::CaptureStatus::CarryStateUnavailable,"carried_body_state_unavailable: no game-thread gate observation after final readback");
    ThrowIfCancelledLocked("capture cancelled after GPU readback");
    if(g_captureGate!=cvdc::CaptureGate::Ready)throw CaptureAbort(GateStatus(g_captureGate),"gameplay gate closed after final readback");
}

const char* PhaseName(cvdc::CapturePhase phase)
{
    using enum cvdc::CapturePhase;
    switch (phase)
    {
    case Preliminary: return "preliminary_visibility";
    case Observation: return "root_observation";
    case Final: return "final_capture";
    case GpuReadback: return "final_gpu_readback";
    case RigInventory: return "rig_inventory";
    case PoseValidation: return "pose_validation";
    case Writing: return "file_write";
    }
    return "unknown";
}
enum class Rearm { Idle, Pending, Ready, Failed };
Rearm g_rearm = Rearm::Idle;
uint64_t g_rearmNotBefore = 0;
bool g_rearmPreliminary = false;
std::string g_rearmError;
fs::path g_root;
RED4ext::v1::PluginHandle g_handle = nullptr;
const RED4ext::v1::Logger* g_logger = nullptr;
constexpr wchar_t PendingPrefix[] = L".cvdc-writing-";
constexpr char PendingOwner[] = "CVDC_CAPTURE_PENDING_V2\n";
constexpr char LegacyPendingOwner[] = "CVDC_CAPTURE_PENDING_V1\n";
const char* NpcDatasetKindName(cvdc::NpcDatasetKind kind) noexcept;
const char* NpcTypeEvidenceName(cvdc::NpcTypeEvidence evidence) noexcept;
const char* MechanicalRigName(cvdc::rig_profile::MechanicalRig profile) noexcept;
const char* GpuCopyReason(uint32_t reason);

std::wstring NewId()
{
    GUID guid{};
    if (FAILED(CoCreateGuid(&guid))) throw std::runtime_error("CoCreateGuid failed");
    wchar_t guidText[39]{};
    if (StringFromGUID2(guid, guidText, 39) != 39) throw std::runtime_error("GUID formatting failed");
    guidText[37] = L'\0';
    SYSTEMTIME time{};
    GetLocalTime(&time);
    wchar_t id[80]{};
    swprintf_s(id, L"%04u-%02u-%02u_%02u-%02u-%02u_%ls", time.wYear, time.wMonth, time.wDay,
        time.wHour, time.wMinute, time.wSecond, guidText + 1);
    return id;
}

std::string AsciiId(const std::wstring& id)
{
    std::string result;
    result.reserve(id.size());
    for (const auto character : id)
    {
        if (character > 127) throw std::runtime_error("capture ID is not ASCII");
        result.push_back(static_cast<char>(character));
    }
    return result;
}

void WinError(const char* operation)
{
    throw std::system_error(static_cast<int>(GetLastError()), std::system_category(), operation);
}

void WriteFileParts(const fs::path& path, std::span<const uint8_t> header, std::span<const uint8_t> data = {})
{
    const auto raw = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (raw == INVALID_HANDLE_VALUE) WinError("Create capture file");
    std::unique_ptr<void, decltype(&CloseHandle)> file(raw, &CloseHandle);
    for (auto bytes : {header, data})
    {
        while (!bytes.empty())
        {
            const auto chunk = static_cast<DWORD>(std::min<size_t>(bytes.size(), 16 * 1024 * 1024));
            DWORD written = 0;
            if (!WriteFile(file.get(), bytes.data(), chunk, &written, nullptr)) WinError("Write capture file");
            if (!written) throw std::runtime_error("capture file write made no progress");
            bytes = bytes.subspan(written);
        }
    }
    if (!FlushFileBuffers(file.get())) WinError("Flush capture file");
}

std::span<const uint8_t> TextBytes(const std::string& text)
{
    return {reinterpret_cast<const uint8_t*>(text.data()), text.size()};
}

// DDS + DX10 header; little-endian uint32 fields on Windows x64. Payload is
// tightly packed mip 0, slice 0, plane 0, without color/depth conversion.
std::array<uint32_t, 37> DdsHeader(const cvdc::FrameImage& image)
{
    std::array<uint32_t, 37> header{};
    header[0] = 0x20534444;
    header[1] = 124;
    header[2] = 0x100f;
    header[3] = image.height;
    header[4] = image.width;
    header[5] = image.rowBytes;
    header[7] = 1;
    header[19] = 32;
    header[20] = 4;
    header[21] = 0x30315844;
    header[27] = 0x1000;
    header[32] = image.fileFormat;
    header[33] = 3; // D3D10_RESOURCE_DIMENSION_TEXTURE2D
    header[35] = 1;
    return header;
}

// All work here runs on the worker, after GPU readback. The previous sparse
// cloud is diagnostic only: moving geometry, disocclusions and wrong camera
// constants can all cause disagreement. It is never an NPC visibility result.
struct CameraComparison
{
    std::string previousId, status = "no_previous_usable_capture";
    size_t projected = 0, compared = 0, withinOnePercent = 0;
    double medianRelativeError = 0, p95RelativeError = 0;
    cvdc::FrameImage overlay;
};
struct ReferenceCloud
{
    std::string id;
    std::vector<std::array<double, 3>> points;
};
ReferenceCloud g_reference;

bool DepthAt(const cvdc::FrameImage& image, uint32_t x, uint32_t y, double& depth)
{
    if (image.fileFormat != 41 || x >= image.width || y >= image.height) return false; // R32_FLOAT
    float value = 0;
    std::memcpy(&value, image.pixels.data() + size_t(y) * image.rowBytes + size_t(x) * 4, sizeof value);
    depth = value;
    return std::isfinite(value) && value > 0 && value < 1; // Exclude clear/clip boundary values.
}

CameraComparison CompareCamera(const cvdc::CapturedFrame& frame, bool renderOverlay)
{
    CameraComparison result;
    const auto& pair = frame.postDlss;
    if (!pair.camera.streamlineVerified || !pair.camera.usable || !pair.camera.stableDuringCopy)
    {
        result.status = "camera_unavailable_invalid_or_changed_during_copy";
        return result;
    }
    if (pair.depth.fileFormat != 41)
    {
        result.status = "depth_comparison_requires_R32_FLOAT";
        return result;
    }
    if (g_reference.points.empty()) return result;
    result.previousId = g_reference.id;
    result.status = "static_scene_reprojection_only; not_camera_binding_proof";
    // Actual captures use RGBA16_FLOAT. Preserve their HDR payload and replace
    // only small markers; unsupported color formats keep numeric diagnostics.
    if (renderOverlay && pair.rgb.fileFormat == 10) result.overlay = pair.rgb;
    std::vector<double> errors;
    errors.reserve(g_reference.points.size());
    for (const auto& world : g_reference.points)
    {
        std::array<double, 3> projected{};
        if (!cvdc::ProjectCaptureWorld(pair.camera, world, projected) || projected[0] < 0 || projected[0] >= 1 ||
            projected[1] < 0 || projected[1] >= 1 || projected[2] <= 0 || projected[2] >= 1) continue;
        ++result.projected;
        const auto x = static_cast<uint32_t>(projected[0] * pair.depth.width);
        const auto y = static_cast<uint32_t>(projected[1] * pair.depth.height);
        double scene = 0;
        if (!DepthAt(pair.depth, x, y, scene)) continue;
        const double relative = std::abs(projected[2] - scene) / std::max(std::abs(scene), 1e-8);
        errors.push_back(relative);
        ++result.compared;
        const bool close = relative <= 0.01;
        result.withinOnePercent += close ? 1 : 0;
        if (!result.overlay.pixels.empty())
        {
            const std::array<uint16_t, 4> color = close ? std::array<uint16_t, 4>{0, 0x3c00, 0, 0x3c00} :
                std::array<uint16_t, 4>{0x3c00, 0, 0x3c00, 0x3c00}; // float16 green / magenta
            for (uint32_t dy = 0; dy < 2 && y + dy < pair.rgb.height; ++dy)
                for (uint32_t dx = 0; dx < 2 && x + dx < pair.rgb.width; ++dx)
                    std::memcpy(result.overlay.pixels.data() + size_t(y + dy) * pair.rgb.rowBytes + size_t(x + dx) * 8,
                        color.data(), sizeof color);
        }
    }
    if (!errors.empty())
    {
        std::sort(errors.begin(), errors.end());
        result.medianRelativeError = errors[(errors.size() - 1) / 2];
        result.p95RelativeError = errors[(errors.size() - 1) * 95 / 100];
    }
    return result;
}

void RememberCamera(const std::wstring& id, const cvdc::FramePair& pair)
{
    g_reference = {};
    if (!pair.camera.streamlineVerified || !pair.camera.usable || !pair.camera.stableDuringCopy || pair.depth.fileFormat != 41) return;
    g_reference.id = AsciiId(id);
    g_reference.points.reserve(96 * 54);
    for (unsigned gy = 0; gy < 54; ++gy)
        for (unsigned gx = 0; gx < 96; ++gx)
        {
            const auto x = static_cast<uint32_t>((gx + 0.5) * pair.depth.width / 96);
            const auto y = static_cast<uint32_t>((gy + 0.5) * pair.depth.height / 54);
            double depth = 0;
            std::array<double, 3> world{};
            if (DepthAt(pair.depth, x, y, depth) && cvdc::UnprojectCaptureDepth(pair.camera,
                (x + 0.5) / pair.depth.width, (y + 0.5) / pair.depth.height, depth, world))
                g_reference.points.push_back(world);
        }
}

void JsonString(std::ostream& out, const std::string& value);

const char* DepthStateReason(uint32_t reason)
{
    switch(reason) {
    case 0:return "none";
    case 1:return "native_context_unavailable";
    case 2:return "native_state_map_unavailable";
    case 3:return "submission_observer_unavailable";
    case 14:return "prefix_not_before_body";
    case 15:return "overlapping_submissions";
    case 16:return "duplicate_recording_submission";
    case 17:return "unverified_resolver_path";
    case 18:return "first_or_global_state_unavailable";
    case 19:return "resolution_result_unverified";
    case 20:return "state_evidence_limit";
    case 21:return "first_use_ancestor_unavailable";
    case 22:return "state_proof_retired";
    case 23:return "context_or_recording_changed";
    case 24:return "local_state_not_covered_by_first_use";
    case 25:return "aliasing_in_resolution";
    case 26:return "split_transition_in_resolution";
    case 27:return "state_tracker_failure";
    case 28:return "plane0_split_unresolved";
    case 29:return "native_texture_identity_mismatch";
    case 30:return "ambiguous_reseed";
    case 31:return "history_lost_without_verified_reseed";
    case 32:return "no_first_use_or_verified_reseed";
    case 33:return "state_capture_frame_mismatch";
    case 34:return "resource_alias_without_verified_reseed";
    case 35:return "inplace_current_map_not_cleared";
    case 36:return "history_lost_outside_capture";
    case 37:return "native_state_observers_unavailable";
    case 38:return "reseed_invalidated";
    case 39:return "native_reseed_not_completed";
    case 40:return "alias_barrier_not_observed";
    case 41:return "reseed_local_state_changed";
    case 42:return "prefix_final_state_mismatch";
    case 43:return "unverified_texture_state_engine_layout";
    case 44:return "pending_native_barriers";
    case 45:return "no_unique_local_texture_entry";
    case 46:return "native_texture_holder_or_default_state_mismatch";
    case 47:return "missing_or_nonuniform_texture_state";
    case 48:return "invalid_texture_recording_history";
    case 49:return "diagnostic_cpu_budget";
    case 50:return "native_texture_submission_proof_incomplete";
    case 51:return "late_diagnostic_state_recheck_failed";
    case 52:return "native_noise_holder_absent";
    case 53:return "native_noise_holder_ambiguous";
    case 54:return "native_noise_holder_table_unavailable";
    case 55:return "native_noise_tracker_bypass_flag";
    case 56:return "native_noise_no_local_entries_global_shader_read";
    case 57:return "native_noise_no_local_entries_global_other_state";
    case 58:return "native_noise_no_local_or_global_entry";
    case 59:return "native_noise_map_or_recording_unverified";
    case 60:return "native_noise_first_use_missing";
    default:return "unknown_state_reason";
    }
}

const char* DepthBindingReason(uint32_t reason)
{
    switch(reason) {
    case 0:return "none";
    case 1:return "command_list4_identity_unavailable";
    case 2:return "pipeline_unknown";
    case 3:return "graphics_root_unknown";
    case 4:return "compute_root_history_unknown";
    case 5:return "render_targets_unknown";
    case 6:return "descriptor_heaps_unknown";
    case 7:return "topology_unknown";
    case 8:return "viewport_unknown";
    case 9:return "scissor_unknown";
    case 10:return "predication_unknown";
    case 11:return "predication_active";
    case 12:return "query_history_unknown";
    case 13:return "query_active";
    case 14:return "graphics_root_not_native";
    case 15:return "compute_root_layout_unverified";
    case 16:return "source_not_texture2d";
    case 17:return "source_extent_mismatch";
    case 18:return "source_format_unsupported";
    case 19:return "source_mips_array_samples_unsupported";
    case 20:return "source_denies_shader_resource";
    case 21:return "source_compute_read_state_unverified";
    case 22:return "source_copy_read_state_unverified";
    default:return "unknown_binding_reason";
    }
}

const char* TagDepthCopyStatus(uint32_t status)
{
    switch(status) {
    case RG_TAG_DEPTH_COPY_NOT_ATTEMPTED:return "not_attempted";
    case RG_TAG_DEPTH_COPY_ARMED:return "armed";
    case RG_TAG_DEPTH_COPY_RECORDED:return "recorded";
    case RG_TAG_DEPTH_COPY_NOT_OBSERVED:return "original_copy_not_observed";
    case RG_TAG_DEPTH_COPY_SCOPE:return "scope_mismatch";
    case RG_TAG_DEPTH_COPY_CALLSITE:return "callsite_unverified";
    case RG_TAG_DEPTH_COPY_STATE:return "copy_source_state_unverified";
    case RG_TAG_DEPTH_COPY_RESOURCE:return "resource_mismatch";
    case RG_TAG_DEPTH_COPY_BUDGET:return "budget";
    case RG_TAG_DEPTH_COPY_SETUP:return "setup_failed";
    case RG_TAG_DEPTH_COPY_AMBIGUOUS:return "ambiguous_original_copy";
    default:return "unknown";
    }
}

void DepthProofJson(std::ostream& out,const rg_camera_depth& proof,bool depthLink,bool producerLink)
{
    out << "{\"status\": " << proof.status << ", \"reason\": " << proof.reason
        << ", \"geometry_resource_hash\": \"61f178d4\", \"dlss_resource_hash\": \"debf0c27\", \"processing\": \"ModifyDepth / weapon depth correction, separate resource\""
        << ", \"source_matches_modified_depth\": " << (proof.source_matches?"true":"false")
        << ", \"gpu_link_verified\": " << (depthLink?"true":"false")
        << ", \"producer_chain_gpu_link_verified\": " << (producerLink?"true":"false")
        << ", \"weapon_shader_observed\": " << (proof.weapon_shader_observed?"true":"false")
        << ", \"width\": " << proof.width << ", \"height\": " << proof.height << ", \"source_format\": " << proof.format
        << ", \"frame\": " << proof.frame << ", \"compared_pixels\": " << proof.compared_pixels
        << ", \"different_pixels\": " << proof.different_pixels << ", \"different_outside_weapon_range\": " << proof.nonweapon_different_pixels
        << ", \"invalid_pixels\": " << proof.invalid_pixels << ", \"readback_bytes\": " << proof.readback_bytes
        << ", \"comparison\": \"bit-exact float32; differences require full original-shader producer replay and input/output identity proof\"";
    out << ", \"tag_lifecycle\": " << proof.lifecycle
        << ", \"snapshot_timing\": " << proof.snapshot_timing
        << ", \"tag_copy_status\": \"" << TagDepthCopyStatus(proof.tag_copy_status) << '\"'
        << ", \"tag_copy_attempts\": " << proof.tag_copy_attempts
        << ", \"tag_copy_initial_reason\": " << proof.tag_copy_initial_reason
        << ", \"tag_copy_initial_state_reason\": " << proof.tag_copy_initial_state_reason
        << ", \"tag_read_method\": \"" << (proof.snapshot_timing==3?"original_Streamline_CopyResource_adjacent_readback":
            proof.readback_bytes?"compute_Load_asuint_private_R32_UINT":"unavailable") << '\"'
        << ", \"snapshot_row_pitch\": " << proof.snapshot_row_pitch
        << ", \"snapshot_footprint_format\": " << proof.snapshot_footprint_format
        << ", \"tag_accepted\": " << (proof.tag_accepted?"true":"false")
        << ", \"evaluation_linked\": " << (proof.evaluation_linked?"true":"false")
        << ", \"producer_target_matches\": " << (proof.producer_target_matches?"true":"false")
        << ", \"producer_draw_id\": ";
    if(proof.producer_draw_id)out << proof.producer_draw_id;else out << "null";
    out << ", \"correction_verified\": " << (proof.correction_verified?"true":"false")
        << ", \"producer_status\": " << proof.producer_status
        << ", \"producer_reason\": " << proof.producer_reason
        << ", \"producer_draw_count\": " << proof.producer_draw_count
        << ", \"producer_recording_generation\": " << proof.producer_recording_generation
        << ", \"producer_width\": " << proof.producer_width << ", \"producer_height\": " << proof.producer_height
        << ", \"producer_input_matches_geometry\": " << (proof.producer_input_matches_geometry?"true":"false")
        << ", \"producer_replay_verified\": " << (proof.producer_replay_verified?"true":"false")
        << ", \"producer_output_matches_tag\": " << (proof.producer_output_matches_tag?"true":"false")
        << ", \"constants_verified\": " << (proof.constants_verified?"true":"false")
        << ", \"producer_camera_constants_match\": " << (proof.producer_camera_constants_match?"true":"false")
        << ", \"producer_pixel_mapping_verified\": " << (proof.producer_pixel_mapping_verified?"true":"false")
        << ", \"shared_camera_different_words\": " << proof.shared_camera_different_words
        << ", \"shared_camera_used_word_mismatches\": " << proof.shared_camera_used_word_mismatches
        << ", \"constants_hash\": " << proof.constants_hash
        << ", \"audit_readback_failed\": " << (proof.audit_readback_failed?"true":"false")
        << ", \"producer_compared_pixels\": " << proof.producer_compared_pixels
        << ", \"producer_input_differences\": " << proof.producer_input_differences
        << ", \"replay_differences\": " << proof.replay_differences
        << ", \"producer_tag_differences\": " << (proof.producer_tag_comparison_performed?std::to_string(proof.producer_tag_differences):"null")
        << ", \"weapon_input_pixels\": " << proof.weapon_input_pixels
        << ", \"correction_method\": \"audited original VS/PS replay with live original bindings on private DSV; full bit-exact payload comparisons\""
        << ", \"producer_chain_verified\": " << (proof.producer_chain_verified?"true":"false")
        << ", \"producer_chain_reason\": " << proof.producer_chain_reason
        << ", \"producer_input_resource_matches\": " << (proof.producer_input_resource_matches?"true":"false")
        << ", \"producer_input_snapshot_verified\": " << (proof.producer_input_snapshot_verified?"true":"false")
        << ", \"producer_invalid_pixels\": " << proof.producer_invalid_pixels
        << ", \"geometry_snapshot_relation\": " << proof.geometry_snapshot_relation
        << ", \"geometry_snapshot_relation_meaning\": \"0=unavailable,1=same resource/equal bits,2=same resource/changed between snapshots,3=different resource; does not identify writer\""
        << ", \"gpu_link_scope\": \"legacy gpu_link_verified and correction_verified retain later-geometry equality requirements; independent producer_chain_gpu_link_verified certifies frozen ModifyDepth input -> original producer/replay -> actual Evaluate depth, excluding the later geometry snapshot\"";
    out << ", \"state_proofs_verified\": " << (proof.state_proofs_verified?"true":"false")
        << ", \"producer_binding_reason\": " << proof.producer_binding_reason
        << ", \"producer_binding_reason_name\": \"" << DepthBindingReason(proof.producer_binding_reason) << '"'
        << ", \"dlss_binding_reason\": " << proof.dlss_binding_reason
        << ", \"dlss_binding_reason_name\": \"" << DepthBindingReason(proof.dlss_binding_reason) << '"'
        << ", \"producer_setup_step\": " << proof.producer_setup_step
        << ", \"dlss_setup_step\": " << proof.dlss_setup_step
        << ", \"state_proof_overflow\": " << (proof.state_proof_overflow?"true":"false")
        << ", \"source_read_shader_recorded\": " << (proof.source_read_shader?"true":"false")
        << ", \"producer_tag_comparison_performed\": " << (proof.producer_tag_comparison_performed?"true":"false")
        << ", \"read_conditions\": [";
    for(unsigned role=0;role<2;++role) {
        const auto& c=proof.read_conditions[role];if(role)out << ',';
        out << "{\"role\":\"" << (role?"dlss_input":"producer_input") << "\",\"evaluated\":" << c.evaluated
            << ",\"failed\":" << c.failed << ",\"source_width\":" << c.source_width << ",\"source_height\":" << c.source_height
            << ",\"source_format\":" << c.source_format << ",\"source_flags\":" << c.source_flags
            << ",\"mips\":" << c.mip_levels << ",\"array_size\":" << c.array_size << ",\"samples\":" << c.sample_count
            << ",\"source_state\":" << c.source_state << ",\"failures\":[";
        bool comma=false;for(unsigned bit=1;bit<=22;++bit)if(c.failed&(uint64_t(1)<<bit)) {
            if(comma)out << ',';comma=true;out << '\"' << DepthBindingReason(bit) << '\"';
        }
        out << "]}";
    }
    out << ']'
        << ", \"source_read_method\": \"" << (proof.snapshot_timing==3?
            "producer_compute_Load_asuint_private_R32_UINT; tag_original_copy_readback; original_read_texture_state_unchanged":
            "compute_Load_asuint_private_R32_UINT; original_read_texture_state_unchanged") << "\", \"state_proofs\": [";
    for(size_t i=0;i<3;++i) {
        const auto& state=proof.state_proofs[i];if(i)out << ',';
        out << "{\"role\":\"" << (i==0?"producer_input":i==1?"producer_target":"dlss_input")
            << "\",\"proof_id\":" << state.proof_id << ",\"recording_generation\":" << state.recording_generation
            << ",\"status\":" << state.status << ",\"reason\":" << state.reason << ",\"reason_name\":\"" << (state.status?DepthStateReason(state.reason):"not_attempted") << '"'
            << ",\"state_source\":" << state.state_source << ",\"local_state\":" << state.local_state
            << ",\"first_state\":" << state.first_state << ",\"resolved_state\":" << state.resolved_state
            << ",\"anchor_source\":" << state.anchor_source << ",\"resolution_edges\":" << state.resolution_edges
            << ",\"submission_verified\":" << (state.submission_verified?"true":"false") << '}';
    }
    out << ']';
    out << '}';
}

void CameraJson(std::ostream& out, const cvdc::CaptureCamera& camera)
{
    const auto number = [&out](double value) { if (std::isfinite(value)) out << value; else out << "null"; };
    const auto values = [&](const auto& array)
    {
        out << '[';
        for (size_t i = 0; i < std::size(array); ++i) { if (i) out << ", "; number(array[i]); }
        out << ']';
    };
    out << "{\"source\": \"CPU shared block, GPU-read VS b1 and Streamline evaluation certificates\", "
        << "\"engine_frame_view_binding_proven\": " << (camera.gpuVerified && (!camera.postDlss || camera.streamlineVerified) ? "true" : "false") << ", \"available\": " << (camera.available ? "true" : "false")
        << ", \"candidate_layout_usable\": " << (camera.usable ? "true" : "false")
        << ", \"stable_during_copy_recording\": " << (camera.stableDuringCopy ? "true" : "false")
        << ", \"observed_host_frame\": " << camera.observedFrame << ", \"observed_view\": " << camera.observedView
        << ", \"write_before\": " << camera.write << ", \"write_after\": " << camera.writeAfter
        << ", \"bytes\": " << camera.bytes << ", \"inverse_residual\": ";
    number(camera.inverseResidual);

    out << ", \"verification_status\": "; JsonString(out,camera.verificationStatus);
    out << ", \"gpu_camera\": {\"status\": " << camera.gpu.status << ", \"failure_reason\": " << camera.gpu.failure_reason
        << ", \"frame\": " << camera.gpu.frame << ", \"view\": " << camera.gpu.view << ", \"evidence_draw_id\": " << camera.gpu.draw_id
        << ", \"source_cb12_write\": " << camera.gpu.cpu_write << ", \"source_buffer_ref\": " << camera.gpu.cpu_buffer_ref
        << ", \"scope\": \"one audited main-view VS b1 draw; rows 28..31 and fixed-point origin 38\", \"viewport\": ";
    values(camera.gpu.viewport);
    out << ", \"raw_b1_rows_0_39_uint32\": ";
    // Row 38 contains integer bit patterns. Export those separately rather than
    // serializing their float reinterpretation as meaningful camera numbers.
    std::array<uint32_t,160> words{};std::memcpy(words.data(),camera.gpu.camera_vs,sizeof(words));
    values(words);
    out << ", \"world_to_clip\": ";if(camera.gpuVerified)values(camera.gpuWorldToClip);else out << "null";
    out << ", \"max_projection_absolute_error\": ";number(camera.gpuProjectionError);
    out << "}, \"dlss_input\": {\"status\": " << camera.streamline.status << ", \"constants_version\": " << camera.streamline.version
        << ", \"frame\": " << camera.streamline.frame << ", \"view\": " << camera.streamline.view
        << ", \"viewport_id\": " << camera.streamline.viewport_id << ", \"constants_calls\": " << camera.streamline.calls
        << ", \"node_hash\": " << camera.streamline.node_hash << ", \"evaluate_node_hash\": " << camera.streamline.evaluate_node_hash
        << ", \"evaluated_feature\": " << camera.streamline.evaluated_feature
        << ", \"depth_inverted\": " << camera.streamline.depth_inverted << ", \"history_reset\": " << camera.streamline.reset
        << ", \"resource_known_mask\": " << camera.streamline.resource_known_mask << ", \"resource_match_mask\": " << camera.streamline.resource_match_mask
        << ", \"evaluation_list_matches\": " << (camera.streamline.evaluation_list_matches?"true":"false")
        << ", \"resource_identity_matches\": " << (camera.streamline.resource_identity_matches?"true":"false")
        << ", \"same_frame_token_evaluated\": " << (camera.streamline.evaluation_verified?"true":"false")
        << ", \"evaluation_reason\": " << camera.streamline.evaluation_reason
        << ", \"evaluation_attempts\": " << camera.streamline.evaluation_attempts
        << ", \"set_token_status\": " << camera.streamline.set_token_status
        << ", \"evaluate_token_status\": " << camera.streamline.evaluate_token_status
        << ", \"set_frame_index\": ";
    if(camera.streamline.set_token_status==RG_SL_TOKEN_VERIFIED)out << camera.streamline.set_frame_index;else out << "null";
    out << ", \"evaluate_frame_index\": ";
    if(camera.streamline.evaluate_token_status==RG_SL_TOKEN_VERIFIED)out << camera.streamline.evaluate_frame_index;else out << "null";
    out << ", \"token_pointer_matches\": " << (camera.streamline.token_pointer_matches?"true":"false")
        << ", \"evaluation_result\": ";
    if(camera.streamline.evaluation_attempts && camera.streamline.evaluation_result!=INT32_MIN)out << camera.streamline.evaluation_result;else out << "null";
    out << ", \"evaluation_result_name\": ";
    if(camera.streamline.evaluation_attempts && camera.streamline.evaluation_result==0)out << "\"eOk\"";
    else if(camera.streamline.evaluation_attempts && camera.streamline.evaluation_result==39)out << "\"eWarnOutOfVRAM\"";
    else out << "null";
    out
        << ", \"camera_and_jitter_verified\": " << (camera.streamlineVerified?"true":"false") << ", \"jitter_pixels\": ";
    values(camera.streamline.jitter);
    out << ", \"resource_extents_input_depth_output\": [";
    for(unsigned i=0;i<3;++i){if(i)out<<',';values(camera.streamline.resource_extent[i]);}out<<']';
    out << ", \"unjittered_view_to_clip\": ";values(camera.streamline.projection);
    out << ", \"clip_to_view\": ";values(camera.streamline.inverse_projection);
    out << ", \"position\": ";values(camera.streamline.position);
    out << ", \"up\": ";values(camera.streamline.up);
    out << ", \"right\": ";values(camera.streamline.right);
    out << ", \"forward\": ";values(camera.streamline.forward);
    out << ", \"near_far_fov_aspect\": ";values(camera.streamline.near_far_fov_aspect);
    out << ", \"max_projection_error\": ";number(camera.streamlineProjectionError);
    out << ", \"max_position_error\": ";number(camera.streamlinePoseError);
    out << ", \"position_comparison_performed\": " << (camera.positionCompared?"true":"false")
        << ", \"position_source\": \"GPU b1 row38 int32 -> float32 * 2^-17, exact numeric equality; inverse translation is diagnostic only\""
        << ", \"position_origin_verified\": " << (camera.positionOriginVerified?"true":"false")
        << ", \"gpu_origin_fixed\": ";if(camera.positionCompared)values(camera.gpuOriginFixed);else out << "null";
    out << ", \"gpu_origin_float32\": ";if(camera.positionCompared)values(camera.gpuOriginPosition);else out << "null";
    out << ", \"position_absolute_errors\": ";if(camera.positionCompared)values(camera.positionErrors);else out << "null";
    out << ", \"inverse_translation_absolute_errors\": ";if(camera.positionCompared)values(camera.inversePositionErrors);else out << "null";
    out << ", \"inverse_translation_legacy_limits_diagnostic_only\": ";if(camera.positionCompared)values(camera.inversePositionLegacyLimits);else out << "null";
    out << ", \"max_inverse_translation_error_diagnostic_only\": ";number(camera.inversePositionError);

    out << "}, \"projection_domain\": ";
    JsonString(out,camera.postDlss && camera.streamlineVerified?"post_dlss_unjittered_geometric_reference":"native_jittered_raster_reference");
    out << ", \"image_size\": [" << camera.width << ',' << camera.height << "], \"active_viewport\": ";values(camera.viewport);
    out << ", \"output_view_to_clip\": ";if(camera.streamlineVerified && camera.postDlss)values(camera.outputProjection);else out << "null";
    out << ", \"temporal_pixel_exactness\": false, \"depth_reference\": \"native jittered raster; post depth is point mapped, not temporally reconstructed\"";
    out << ", \"matrix_convention\": \"row vectors v*M; texture UV top-left; pixel centers\", \"world_to_view\": ";
    values(camera.worldToView);
    out << ", \"view_to_world\": "; values(camera.viewToWorld);
    out << ", \"view_to_clip\": "; values(camera.viewToClip);
    out << ", \"depth_view_to_clip\": "; values(camera.depthViewToClip);
    out << ", \"depth_clip_to_view\": "; values(camera.depthClipToView);
    out << ", \"depth_projection_model\": \"reversed Z: W-Z shared projection; GPU verification recorded separately\"";
    out << ", \"jitter\": \"native raw off-center retained; separate Streamline jitter and unjittered projection when verified\", "
        << "\"axis_projection_samples\": [";
    // These are probes in engine view units, not asserted near/far planes or metres.
    const auto& p = camera.depthViewToClip;
    const double sign = p[11] < 0 ? -1 : 1;
    bool first = true;
    for (double distance : {0.1, 1.0, 10.0, 100.0, 1000.0})
    {
        if (!first) out << ", ";
        first = false;
        const double z = sign * distance, w = z * p[11] + p[15];
        out << "{\"view_z\": " << z << ", \"clip_w\": "; number(w);
        out << ", \"ndc_xyz\": [";
        for (unsigned i = 0; i < 3; ++i)
        {
            if (i) out << ", ";
            number(camera.usable && std::abs(w) > 1e-12 ? (z * p[8 + i] + p[12 + i]) / w :
                std::numeric_limits<double>::quiet_NaN());
        }
        out << "]}";
    }
    out << "], \"raw_cb12_floats\": "; values(camera.raw);
    out << '}';
}

void RigNameJson(std::ostream& out, const cvdc::RigName& name);
void ExcludedOwnerJson(std::ostream& out, const cvdc::RenderOwnerIdentity& owner, bool snapshot)
{
    if (!owner.id) { out << "null"; return; }
    out << "{\"registry_id\":" << owner.id << ",\"registration_generation\":" << owner.registrationGeneration
        << ",\"entity_kind\":\"" << (owner.kind==RG_ENTITY_KIND_NPC?"npc":owner.kind==RG_ENTITY_KIND_NON_NPC?"non_npc":"unknown")
        << "\",\"type_hash\":";
    if (owner.typeHash) out << owner.typeHash; else out << "null";
    out << ",\"native_type_hash\":";
    if (owner.nativeTypeHash) out << owner.nativeTypeHash; else out << "null";
    if (snapshot) {
        out << ",\"background_raw_tag\":";
        if (owner.kind==RG_ENTITY_KIND_NON_NPC && owner.id<RG_RENDERER_ID_OWNER_TAG_ID_MASK)
            out << (RG_RENDERER_ID_BACKGROUND_TAG_BIT|static_cast<uint32_t>(owner.id));
        else out << "null";
    }
    out << '}';
}
void InstanceOwnersJson(std::ostream& out, const cvdc::NpcInstanceCapture& data)
{
    size_t npcDraws = 0, npcRanges = 0, mixedDraws = 0;
    std::unordered_set<uint64_t> npcs;
    for (const auto& draw : data.draws)
    {
        std::unordered_set<uint64_t> owners;
        for (const auto& range : draw.ranges) if (range.npcId)
        { ++npcRanges; npcs.insert(range.npcId); owners.insert(range.npcId); }
        npcDraws += !owners.empty() ? 1 : 0;
        mixedDraws += owners.size() > 1 ? 1 : 0;
    }
    out << "{\"available\": " << (data.available ? "true" : "false") << ", \"status\": \"" << data.status
        << "\", \"truncated\": " << (data.truncated ? "true" : "false") << ", \"status_flags\": " << data.statusFlags
        << ", \"first_eligible_host_frame\": " << data.firstFrame << ", \"observed_host_frame\": " << data.observedFrame
        << ", \"coverage_complete\": false, \"visibility_evaluated\": false, "
        << "\"scope\": \"component-backed bodies/clothes and observed verified morph heads; distant crowd and other paths unverified\", "
        << "\"npc_identity\": \"session IDs; pinned entity handles during capture\", "
        << "\"draw_count\": " << data.draws.size() << ", \"npc_draw_count\": " << npcDraws
        << ", \"npc_range_count\": " << npcRanges << ", \"unique_npc_count\": " << npcs.size()
        << ", \"multi_npc_draw_count\": " << mixedDraws << ",\"excluded_owner_snapshot\":{\"available\":"
        << (data.backgroundOwners.available?"true":"false") << ",\"owners\":[";
    for (size_t i=0;i<data.backgroundOwners.owners.size();++i) {
        if(i)out<<',';
        ExcludedOwnerJson(out,data.backgroundOwners.owners[i],true);
    }
    out << "],\"types\":[";
    for (size_t i=0;i<data.backgroundOwners.types.size();++i) {
        if(i)out<<',';
        const auto& type=data.backgroundOwners.types[i];
        out<<"{\"type_hash\":"<<type.hash<<",\"ancestry_complete\":"<<(type.complete?"true":"false")<<",\"ancestry\":[";
        for (size_t j=0;j<type.ancestry.size();++j) {
            if(j)out<<',';
            RigNameJson(out,type.ancestry[j]);
        }
        out<<"]}";
    }
    out << "],\"instanced_crowd_requested\":" << (data.backgroundOwners.crowdRequested?"true":"false")
        << ",\"instanced_crowd_inventory_available\":" << (data.backgroundOwners.crowdInventoryAvailable?"true":"false")
        << ",\"instanced_crowd_entity_candidates\":" << data.backgroundOwners.crowdEntityCandidates
        << ",\"instanced_crowd_entities_unavailable\":" << data.backgroundOwners.crowdEntitiesUnavailable
        << ",\"instanced_crowd_catalog_mesh_candidates\":" << data.backgroundOwners.crowdCatalogMeshCandidates
        << ",\"prepared_body_entity_candidates\":" << data.backgroundOwners.preparedBodyEntityCandidates
        << ",\"prepared_body_entities_unavailable\":" << data.backgroundOwners.preparedBodyEntitiesUnavailable
        << ",\"prepared_body_catalog_mesh_candidates\":" << data.backgroundOwners.preparedBodyCatalogMeshCandidates
        << ",\"excluded_body_components\":[";
    for (size_t i=0;i<data.backgroundOwners.crowdComponents.size();++i) {
        if(i)out<<',';
        const auto& row=data.backgroundOwners.crowdComponents[i];
        out << "{\"registry_id\":" << row.id << ",\"registration_generation\":" << row.registrationGeneration
            << ",\"mesh_hash\":" << row.meshHash << ",\"animations_hash\":" << row.animationsHash
            << ",\"sample_hash\":" << row.sampleHash << ",\"component_id\":" << row.componentId
            << ",\"source_component_id\":" << row.sourceComponentId
            << ",\"kind\":";
        JsonString(out,row.kind==cvdc::ExcludedBodyKind::PreparedBody?"prepared_body":"instanced_crowd");
        out << ",\"template_hash\":";
        if (row.templateHash) out << row.templateHash; else out << "null";
        out << '}';
    }
    out << "],\"scope\":\"registered excluded owner identities at arm; raw tags require matching live owner; draw ranges are observations without visibility proof\"},\"draws\": [";
    bool firstDraw = true;
    for (const auto& draw : data.draws)
    {
        if (!firstDraw) out << ',';
        firstDraw = false;
        out << "\n      {\"draw_id\": " << draw.drawId << ", \"host_frame\": " << draw.hostFrame
            << ", \"engine_frame\": " << draw.engineFrame << ", \"view\": ";
        if (draw.view == UINT32_MAX) out << "null"; else out << draw.view;
        out << ", \"node_hash\": " << draw.nodeHash << ", \"batch_generation\": " << draw.batchGeneration
            << ", \"flags\": " << draw.flags << ", \"kind\": " << draw.kind
            << ", \"vertex_or_index_count\": " << draw.vertexCount << ", \"instance_count\": " << draw.instanceCount
            << ", \"start_instance\": " << draw.startInstance << ", \"mapped_owner_instances\": " << draw.mapped
            << ", \"ranges\": [";
        bool firstRange = true;
        for (const auto& range : draw.ranges)
        {
            if (!firstRange) out << ',';
            firstRange = false;
            out << "{\"first_instance\": " << range.first << ", \"instance_count\": " << range.count
                << ", \"owner_status\": " << range.ownerStatus << ", \"proxy_handle\": " << range.proxy
                << ", \"owner_generation\": " << range.ownerGeneration << ", \"mesh_hash\": " << range.meshHash
                << ", \"npc_id\": ";
            if (range.npcId) out << range.npcId; else out << "null";
            if (!range.npcId) {
                out << ",\"excluded_owner_observation\":";
                ExcludedOwnerJson(out,range.excludedOwner,false);
            }
            out << '}';
        }
        out << "]}";
    }
    out << "\n    ]}";
}

const char* MaskSkipReason(uint32_t reason)
{
    switch (reason)
    {
    case RG_MASK_UNKNOWN_PSO: return "unknown_or_patched_pso";
    case RG_MASK_UNKNOWN_SHADER: return "shader_not_qualified_for_replay";
    case RG_MASK_UAV_WRITES: return "shader_has_external_uav_writes";
    case RG_MASK_EARLY_DEPTH: return "forced_early_depth_coverage_not_verified";
    case RG_MASK_BLEND: return "blended_material_requires_coverage_policy";
    case RG_MASK_STENCIL_DESCRIPTOR: return "original_stencil_descriptor_or_format_not_tracked";
    case RG_MASK_STENCIL_STATE: return "original_stencil_state_not_known_on_recording_list";
    case RG_MASK_STATE: return "unsupported_blend_depth_stencil_or_raster_state";
    case RG_MASK_GEOMETRY: return "unsupported_geometry_stage_or_topology";
    case RG_MASK_PSO_FAILURE: return "mask_pso_creation_failed";
    case RG_MASK_BUDGET: return "mask_pso_budget";
    case RG_MASK_BINDINGS: return "render_targets_native_viewport_or_graphics_bindings_not_tracked";
    case RG_MASK_OWNER_FLAGS: return "uncertain_owner_or_unsupported_draw";
    case RG_MASK_QUERY: return "active_gpu_query";
    case RG_MASK_PREDICATION: return "predication_active_or_unknown";
    case RG_MASK_SHADER_BYTECODE: return "shader_bytecode_differs_from_audited_cache";
    case RG_MASK_PASS_OUTSIDE_SNAPSHOT: return "pass_outside_gpu_snapshot_interval";
    default: return "unknown";
    }
}
void MaskDrawJson(std::ostream& out, const rg_mask_skip& skip, const rg_mask_replay* replay = nullptr)
{
    out << "{\"draw_id\": " << skip.draw_id << ", \"mesh_hash\": " << skip.mesh_hash
        << ", \"instances\": " << skip.instances << ", \"material_name\": null, \"ps_hash\": \"";
    constexpr char digits[] = "0123456789abcdef";
    for (uint8_t byte : skip.ps_hash)
        out << digits[byte >> 4] << digits[byte & 15];
    out << "\", \"vs_hash\": \"";
    for (uint8_t byte : skip.vs_hash)
        out << digits[byte >> 4] << digits[byte & 15];
    out << "\", \"reason\": \"" << (replay ? "recorded" : MaskSkipReason(skip.reason)) << "\", \"npc_label\": " << skip.npc_label;
    const auto &state = skip.state;
    out << ",\"pso_state\":{\"depth_enabled\":" << state.depth_enabled
        << ",\"depth_func\":" << state.depth_func << ",\"stencil_enabled\":" << state.stencil_enabled
        << ",\"front_stencil_func\":" << state.stencil_front_func
        << ",\"back_stencil_func\":" << state.stencil_back_func << ",\"samples\":" << state.sample_count
        << ",\"sample_mask\":" << state.sample_mask << ",\"alpha_to_coverage\":" << state.alpha_to_coverage
        << ",\"fill_mode\":" << state.fill_mode << ",\"forced_samples\":" << state.forced_samples
        << ",\"conservative_raster\":" << state.conservative_raster << ",\"depth_bias\":" << state.depth_bias
        << ",\"slope_bias\":" << state.slope_bias << ",\"blend_enabled\":" << state.blend_enabled
        << ",\"logic_op_enabled\":" << state.logic_op_enabled << '}';
    if (replay)
    {
        const auto qualification = replay->shader_qualification == RG_MASK_SHADER_HAIR_SOLID_CLASS ? "hair_solid_class"
            : replay->shader_qualification == RG_MASK_SHADER_DEPTH_CLASS ? "depth_only_class"
            : replay->shader_qualification == RG_MASK_SHADER_DEPTH_VS_ONLY ? "depth_vs_only"
            : replay->shader_qualification == RG_MASK_SHADER_OPAQUE_WAVE_CLASS ? "opaque_wave_class"
            : replay->shader_qualification == RG_MASK_SHADER_OPAQUE_SOLID_CLASS ? "opaque_solid_class"
            : replay->shader_qualification == RG_MASK_SHADER_CACHE_PAIR ? "cache_pair"
            : replay->shader_qualification == RG_MASK_SHADER_OBSERVED_PAIR ? "observed_pair" : "legacy_stage_lists";
        out << ",\"first_instance\":" << replay->first_instance
            << ",\"shader_qualification\":\"" << qualification << '\"'
            << ",\"pixel_shader_features\":" << replay->pixel_shader_features
            << ",\"stencil_copied\":" << (replay->stencil_copied ? "true" : "false");
    }
    out << '}';
}

void RendererProbeJson(std::ostream& out, const cvdc::CapturedFrame& frame)
{
    const auto& info = frame.rendererProbe;
    if (!info.version)
    {
        out << "{\"status\":\"unavailable\"}";
        return;
    }
    const auto knownNumber = [&](uint32_t value) {
        if (value == UINT32_MAX) out << "null"; else out << value;
    };
    const auto shaderHash = [&](std::span<const uint8_t> hash) {
        if (std::ranges::all_of(hash, [](uint8_t byte) { return byte == 0; })) { out << "null"; return; }
        constexpr char digits[] = "0123456789abcdef";
        out << '"';
        for (const uint8_t byte : hash) out << digits[byte >> 4] << digits[byte & 15];
        out << '"';
    };
    const auto view = [&](const rg_renderer_probe_view& target) {
        out << "{\"resource_id\":";
        if (target.resource_id) out << target.resource_id; else out << "null";
        out << ",\"resource_width\":" << target.width << ",\"resource_height\":" << target.height
            << ",\"dxgi_format\":" << target.format << ",\"samples\":" << target.samples << ",\"view_dimension\":" << target.dimension
            << ",\"mip\":";
        knownNumber(target.mip);
        out << ",\"first_slice\":"; knownNumber(target.first_slice);
        out << ",\"slices\":"; knownNumber(target.slices);
        out << ",\"plane\":"; knownNumber(target.plane);
        out << '}';
    };
    out << "{\"status\":\"" << (info.observed_draws ? "observed" : "no_original_draws_observed")
        << "\",\"version\":" << info.version << ",\"host_frame\":" << info.frame << ",\"view\":0"
        << ",\"scope\":\"observed_owned_draw_callbacks_in_main_view; includes_unknown_owners\""
        << ",\"descriptor_evidence\":\"metadata_from_observed_create_copy_and_bind; heap_lifetime_not_certified\""
        << ",\"resource_id_scope\":\"host_session\""
        << ",\"graph_signature\":" << info.graph_signature << ",\"graph_nodes_available\":" << info.graph_nodes_available
        << ",\"observed_draws\":" << info.observed_draws << ",\"recorded_draws\":" << info.draw_count
        << ",\"dropped_draws\":" << info.dropped_draws
        << ",\"descriptor_tracking_limited\":" << (info.descriptor_tracking_limited ? "true" : "false")
        << ",\"reed_meshes_session_counts\":[";
    for (size_t i = 0; i < std::size(info.reed_meshes); ++i)
    {
        if (i) out << ',';
        const auto& mesh = info.reed_meshes[i];
        out << "{\"mesh_hash\":\"" << mesh.mesh_hash << "\",\"setups\":" << mesh.setups
            << ",\"constructors\":" << mesh.constructors << ",\"registered_owners\":" << mesh.registered_owners << '}';
    }
    out << "],\"draws\":[";
    bool comma = false;
    for (const auto& draw : frame.rendererProbeDraws)
    {
        if (comma) out << ',';
        comma = true;
        out << "{\"draw_id\":" << draw.draw_id << ",\"node_hash\":" << draw.node_hash
            << ",\"batch_generation\":" << draw.batch_generation << ",\"kind\":" << draw.kind
            << ",\"draw_flags\":" << draw.flags << ",\"owner_flags\":" << draw.owner_flags
            << ",\"instances\":" << draw.instances << ",\"mapped_instances\":" << draw.mapped_instances
            << ",\"range_count\":" << draw.range_count << ",\"graph_node\":";
        knownNumber(draw.graph_node);
        out << ",\"submission_rank\":"; knownNumber(draw.submission_rank);
        out << ",\"member_order\":"; knownNumber(draw.member_order);
        out << ",\"pso\":";
        if (draw.pso_known)
        {
            out << "{\"vs_hash\":"; shaderHash(draw.vs_hash);
            out << ",\"ps_hash\":"; shaderHash(draw.ps_hash);
            out << ",\"targets\":[";
            for (uint32_t i = 0; i < draw.pso_target_count; ++i)
            {
                if (i) out << ',';
                out << draw.pso_formats[i];
            }
            const auto& state = draw.pso_state;
            out << "],\"depth_format\":" << draw.pso_depth_format << ",\"depth_enabled\":" << state.depth_enabled
                << ",\"depth_func\":" << state.depth_func << ",\"stencil_enabled\":" << state.stencil_enabled
                << ",\"front_stencil_func\":" << state.stencil_front_func << ",\"back_stencil_func\":" << state.stencil_back_func
                << ",\"blend_enabled\":" << state.blend_enabled << ",\"samples\":" << state.sample_count << '}';
        }
        else out << "null";
        out << ",\"bindings\":";
        if (draw.binding_kind)
        {
            out << "{\"source\":\"" << (draw.binding_kind == 1 ? "om_set_render_targets" : "begin_render_pass") << "\",\"targets\":[";
            for (uint32_t i = 0; i < draw.bound_target_count; ++i)
            {
                if (i) out << ',';
                if (draw.known_target_mask & (1u << i)) view(draw.targets[i]); else out << "null";
            }
            out << "],\"has_bound_depth\":" << (draw.has_bound_depth ? "true" : "false") << ",\"depth\":";
            if (draw.depth.width) view(draw.depth); else out << "null";
            out << '}';
        }
        else out << "null";
        out << '}';
    }
    out << "]}";
}

void HairSourceJson(std::ostream& out, const cvdc::CapturedFrame& frame)
{
    const auto& info = frame.hairSource;
    const bool saved = !frame.hairSourceImage.pixels.empty();
    constexpr std::array reasons{
        "verified", "draw_not_observed", "node_unverified", "ambiguous_draw", "list_unverified",
        "bindings_unverified", "t0_table_unknown", "t0_view_unknown", "t0_unsupported",
        "t0_state_unknown", "t0_not_compute_readable", "state_restore_unverified", "allocation_failed",
        "fence_unverified", "submission_unverified", "marker_unverified", "cpu_read_failed"
    };
    static_assert(reasons.size() == RG_HAIR_CPU_READ_FAILED+1);
    out << "{\"status\":\"" << (saved ? "saved" : "unavailable") << "\",\"reason\":";
    JsonString(out, info.reason < reasons.size() ? reasons[info.reason] : "unknown");
    out << ",\"host_frame\":" << info.frame << ",\"draw_id\":";
    if (info.draw_id) out << info.draw_id; else out << "null";
    out << ",\"attempts\":" << info.attempts << ",\"width\":" << info.width << ",\"height\":" << info.height
        << ",\"source_format\":" << info.source_format << ",\"srv_format\":" << info.srv_format
        << ",\"source_state\":" << info.source_state << ",\"recording_state_source\":" << info.recording_state_source
        << ",\"state_proof_reason\":" << info.state_proof_reason
        << ",\"native_scene_resource_match\":";
    if (info.native_scene_resource_match) out << (info.native_scene_resource_match == 1 ? "true" : "false");
    else out << "null";
    out << ",\"encoding\":\"uint32_bits_of_scalar_float_load\",\"texture_path\":";
    if (saved) JsonString(out, "pre_dlss/hair_fullscreen_t0.dds"); else out << "null";
    out << ",\"native_geometry_depth_bit_comparison\":";
    const auto& depth = frame.preDlss.depth;
    const auto& source = frame.hairSourceImage;
    if (saved && depth.fileFormat == DXGI_FORMAT_R32_FLOAT && source.width == depth.width &&
        source.height == depth.height && source.pixels.size() == depth.pixels.size())
    {
        size_t matches = 0;
        for (size_t offset = 0; offset < source.pixels.size(); offset += sizeof(uint32_t))
            matches += std::memcmp(source.pixels.data() + offset, depth.pixels.data() + offset, sizeof(uint32_t)) == 0;
        out << "{\"pixels\":" << source.pixels.size()/sizeof(uint32_t) << ",\"matching\":" << matches << '}';
    }
    else out << "null";
    out << '}';
}

void MaskJson(std::ostream &out, const cvdc::CapturedFrame &frame, bool savedNative, bool savedPost)
{
    out << "{\"path\":" << (savedPost?"\"post_dlss/npc_mask.dds\"":"null") << ",\"format\": \"R32_UINT\", \"resolution_domain\": "
           "\"post_dlss_output\", "
        << "\"width\": " << frame.npcMaskPostDlss.width << ", \"height\": " << frame.npcMaskPostDlss.height
        << ", \"background_label\": 0, \"selection\": \"all_registered_npc_labels; "
           "visibility_from_instance_mask\", "
        << "\"status\": \""
        << (frame.instances.targets.empty()   ? "no_candidates"
            : !frame.maskInfo.replayed_ranges && !frame.transparentNativePixels ? "no_supported_draws"
                                              : "partial_multi_npc_instance_mask")
        << "\", \"coverage_complete\": false, \"ground_truth_validated\": false, "
        << "\"untracked_geometry\": \"unobserved_morph_variants_crowd_and_other_unmapped_owners_not_covered\", "
        << "\"host_frame\": " << frame.maskInfo.frame << ", \"view\":" << frame.view
        << ",\"synchronized_image_copies\":" << (frame.copyMask & 0x0Fu)
        << ",\"post_visibility_evaluated\":" << (frame.executed.postVisibility?"true":"false") << ','
        << "\"replayed_ranges\": " << frame.maskInfo.replayed_ranges
        << ", \"skipped_ranges\": " << frame.maskInfo.skipped_ranges
        << ", \"method\": \"original_vs_ps_depth_only; no_color_targets; optional_verified_transparent_composition\", \"original_ps_unmodified\": true, "
           "\"transparent_composition\": \"see_transparent_mask_composition\", "
           "\"color_targets_bound\": 0, \"original_ps_ranges\": "
        << frame.maskInfo.original_ps_ranges << ", \"no_ps_ranges\": " << frame.maskInfo.no_ps_ranges
        << ", \"discard_ranges\": " << frame.maskInfo.discard_ranges
        << ", \"shader_depth_ranges\": " << frame.maskInfo.shader_depth_ranges
        << ", \"stencil_copied_ranges\": " << frame.maskInfo.stencil_copied_ranges
        << ", \"hair_stencil_policy\": \"audited_solid_hair_only; original_stencil_plane_copied_at_draw; "
           "original_stencil_ref_and_read_mask_preserved; stencil_writes_disabled\""
        << ", \"skips_truncated\": " << (frame.maskInfo.skips_truncated ? "true" : "false")
        << ", \"candidate_pixels\": " << frame.postMaskCandidates
        << ", \"visible_pixels\": " << frame.postMaskVisible
        << ", \"depth_disagreement_pixels\": " << frame.postMaskRejected
        << ", \"depth_test\": \"opaque_native: abs(npc_depth-native_depth)<=max(4*ULP(native_depth),1e-8); transparency: separate exact D32 and RGB witness; post: "
           "abs(mapped_native_depth-post_depth)<=max(4*ULP(post_depth),1e-8); all finite and in (0,1]\", "
        << "\"native_mask\": {\"path\":" << (savedNative?"\"pre_dlss/npc_mask.dds\"":"null") << ",\"width\": " << frame.npcMask.width
        << ", \"height\": " << frame.npcMask.height << ", \"candidate_pixels\": " << frame.maskCandidatePixels
        << ", \"visible_pixels\": " << frame.maskVisiblePixels << ", \"depth_disagreement_pixels\": " << "null}, "
        << "\"post_dlss_mask\": {\"path\":" << (savedPost?"\"post_dlss/npc_mask.dds\"":"null") << ",\"mapping\": \"floor(integer_output_pixel "
           "* native_size/output_size); categorical point sample; captured depth gate\", "
        << "\"depth_compared_pixels\": " << frame.postDepthCompared
        << ", \"depth_matched_pixels\": " << frame.postDepthMatched
        << ", \"reconstructed_from_native\": true, \"exact_dlss_segmentation\": false, "
           "\"filtered_depth_compatibility\": \"not_assumed; mismatches_rejected\"}, "
        << "\"synchronization\": {\"mask_readback_stage\": \"" << cvdc::PostCaptureStage
        << "\", \"ordering\": \"validated_type_1_gpu_submission_chain; "
           "exact_RenderElements_nodes_between_clear_and_copy\", "
        << "\"graph_signature\": " << frame.maskInfo.graph_signature
        << ", \"graph_validated\": " << (frame.maskInfo.graph_validated ? "true" : "false")
        << ", \"allowed_nodes\": " << frame.maskInfo.allowed_nodes
        << ", \"clear_recorded\": " << (frame.maskInfo.clear_recorded ? "true" : "false")
        << ", \"copy_recorded\": " << (frame.maskInfo.copy_recorded ? "true" : "false")
        << ",\"native_scene_snapshot_recorded\":" << (frame.maskInfo.scene_copy_recorded ? "true" : "false")
        << "}, "
        << "\"ambiguous_native_pixels\": " << frame.maskAmbiguousPixels
        << ", \"sparse_storage\": {\"method\":\"shared_D32S8_scratch; per_pixel_NPC_nearest_depth_lists\","
           "\"working_depth_bytes\":" << frame.maskInfo.working_depth_bytes
        << ",\"pool_bytes\":" << frame.maskInfo.sparse_pool_bytes
        << ",\"entry_capacity\":" << frame.maskInfo.sparse_entry_capacity
        << ",\"entries_used\":" << frame.maskSparseEntries
        << ",\"gpu_flags\":" << frame.maskSparseFlags
        << ",\"estimated_max_payload_bytes\":" << frame.maskInfo.gpu_resource_bytes
        << ",\"merge_dispatches\":" << frame.maskInfo.merge_dispatches
        << ",\"overflow_policy\":\"reject_entire_capture\"}"
        << ", \"visible_rule\": \"at_least_one_unambiguous_post_mask_pixel; partial_occlusion_retained\", "
           "\"targets\": [";
    bool firstTarget = true;
    for (const auto &target : frame.instances.targets)
    {
        if (!firstTarget)
            out << ',';
        firstTarget = false;
        out << "{\"label\":" << target.label << ",\"npc_id\":" << target.npcId
            << ",\"native_pixels\":" << target.nativePixels << ",\"post_pixels\":" << target.postPixels
            << ",\"annotation_visible\":" << (cvdc::VisibleNpc(target)?"true":"false")
            << ",\"post_renderer_id_pixels\":";
        if(frame.postRendererIdEvaluated)out<<target.postRendererIdPixels;else out<<"null";
        out
            << ",\"visible\":" << (target.postPixels ? "true" : "false") << ",\"status\":\""
            << (target.postPixels ? "visible_pixels_confirmed"
                                  : "no_visible_pixels_in_supported_geometry; occluded_or_unresolved")
            << "\"}";
    }
    out << "], \"visible_npc_ids\": [";
    bool firstVisible = true;
    for (const auto &target : frame.instances.targets)
        if (target.postPixels)
        {
            if (!firstVisible)
                out << ',';
            firstVisible = false;
            out << target.npcId;
        }
    out << "], \"material_name_available\": false, \"omissions\": [";
    bool comma = false;
    for (const auto &skip : frame.maskSkips)
    {
        if (comma)
            out << ',';
        comma = true;
        MaskDrawJson(out, skip);
    }
    out << "],\"omissions_by_reason\":{";
    comma = false;
    for (uint32_t reason = 0; reason < RG_MASK_REASON_COUNT; ++reason)
    {
        const auto count = frame.maskDiagnostics.omissions_by_reason[reason];
        if (!count)
            continue;
        if (comma)
            out << ',';
        comma = true;
        out << '"' << MaskSkipReason(reason) << "\":" << count;
    }
    out << "},\"replays_truncated\":" << (frame.maskDiagnostics.replays_truncated ? "true" : "false")
        << ",\"replay_evidence\":\"draw_and_sparse_merge_recorded_in_validated_graph_not_pixel_attribution\""
        << ",\"replays\":[";
    comma = false;
    for (const auto& replay : frame.maskReplays)
    {
        if (comma)
            out << ',';
        comma = true;
        MaskDrawJson(out, replay.draw, &replay);
    }
    out << "]}";
}

// JSON strings from the game may contain quotes/backslashes/control characters.
void JsonString(std::ostream& out, const std::string& value)
{
    constexpr char digits[] = "0123456789abcdef";
    out << '"';
    for (unsigned char ch : value)
        if (ch == '"' || ch == '\\') out << '\\' << char(ch);
        else if (ch < 32) out << "\\u00" << digits[ch >> 4] << digits[ch & 15];
        else out << char(ch);
    out << '"';
}
std::string HashText(uint64_t hash)
{
    std::ostringstream text; text << std::hex << std::setfill('0') << std::setw(16) << hash; return text.str();
}
void RigNameJson(std::ostream& out, const cvdc::RigName& name)
{
    out << "{\"hash\":\"" << HashText(name.hash) << "\",\"text\":";
    if (name.text.empty()) out << "null"; else JsonString(out, name.text);
    out << ",\"text_status\":"; JsonString(out, name.status);
    out << '}';
}
template<class T, class Write>
void RigArrayJson(std::ostream& out, const std::vector<T>& values, const std::string& status, Write write)
{
    if (status != "available" && status != "partial_unresolved_names") { out << "null"; return; }
    out << '['; bool comma = false;
    for (const auto& value : values) { if (comma) out << ','; comma = true; write(value); }
    out << ']';
}
std::string RigJson(const cvdc::RigDefinition& rig)
{
    std::ostringstream out; out << std::setprecision(9);
    out << "{\"schema_version\":1,\"rig_id\":"; JsonString(out, rig.id);
    out << ",\"identity_scope\":\"capture_local_loaded_resource\",\"resource_path_hash\":\"" << HashText(rig.pathHash)
        << "\",\"engine_rig_hash\":";
    if (rig.engineHash) JsonString(out, HashText(*rig.engineHash)); else out << "null";
    out << ",\"source\":\"pinned_RED4ext_SDK_animRig; runtime_RTTI_layout_checked\","
           "\"dynamic_pose_captured\":false,\"units\":\"engine_native; metric_scale_unverified\","
           "\"quaternion_order\":\"i_j_k_r\",\"vector_order\":\"X_Y_Z_W; fourth_lane_preserved\","
           "\"expected_bone_count\":";
    if (rig.declaredBones) out << *rig.declaredBones; else out << "null";
    out << ",\"read_bone_count\":" << rig.boneNames.size()
        << ",\"field_status\":{\"bone_names\":"; JsonString(out, rig.boneStatus);
    out << ",\"parent_indices\":"; JsonString(out, rig.parentStatus);
    out << ",\"reference_transforms_local\":"; JsonString(out, rig.localStatus);
    out << ",\"reference_transforms_model\":"; JsonString(out, rig.modelStatus);
    out << ",\"track_names\":"; JsonString(out, rig.trackStatus);
    out << ",\"reference_tracks\":"; JsonString(out, rig.trackValueStatus);
    out << "},\"parent_root_index\":-1,\"bone_names\":";
    RigArrayJson(out, rig.boneNames, rig.boneStatus, [&](const auto& name) { RigNameJson(out, name); });
    out << ",\"parent_indices\":";
    RigArrayJson(out, rig.parents, rig.parentStatus, [&](auto index) { out << index; });
    const auto transform = [&](const cvdc::RigTransform& q)
    {
        out << "{\"translation\":[";
        for (unsigned i=0;i<4;++i) { if(i) out << ','; out << q.translation[i]; }
        out << "],\"rotation\":[";
        for (unsigned i=0;i<4;++i) { if(i) out << ','; out << q.rotation[i]; }
        out << "],\"scale\":[";
        for (unsigned i=0;i<4;++i) { if(i) out << ','; out << q.scale[i]; }
        out << "]}";
    };
    out << ",\"reference_transforms_local\":"; RigArrayJson(out, rig.referenceLocal, rig.localStatus, transform);
    out << ",\"reference_transforms_model\":"; RigArrayJson(out, rig.referenceModel, rig.modelStatus, transform);
    out << ",\"track_names\":";
    RigArrayJson(out, rig.trackNames, rig.trackStatus, [&](const auto& name) { RigNameJson(out, name); });
    out << ",\"reference_tracks\":";
    RigArrayJson(out, rig.referenceTracks, rig.trackValueStatus, [&](float value) { out << value; });
    out << "}\n"; return out.str();
}
const cvdc::NpcRigInventory* FindNpcRigs(const cvdc::CapturedFrame& frame, uint64_t npcId)
{
    for (const auto& npc : frame.instances.rigs.npcs) if (npc.npcId == npcId) return &npc;
    return nullptr;
}
const cvdc::RootPoseSample* FindRootPose(const cvdc::CapturedFrame& frame, uint64_t npcId)
{
    for (const auto& sample : frame.poses.samples) if (sample.npcId == npcId) return &sample;
    return nullptr;
}
const cvdc::RigComponent* PoseComponent(const cvdc::CapturedFrame& frame, const cvdc::RootPoseSample& sample)
{
    if (const auto* npc = FindNpcRigs(frame, sample.npcId))
        for (const auto& component : npc->components)
            if (component.id == sample.componentId && component.poseBindingMatches && !component.rigId.empty()) return &component;
    return nullptr;
}
bool PoseMappingMatchesFinalRig(const cvdc::CapturedFrame& frame, const cvdc::RootPoseSample& sample)
{
    const auto* component=PoseComponent(frame,sample);
    if(!component || sample.rigToPose.empty())return false;
    const auto rig=std::find_if(frame.instances.rigs.definitions.begin(),frame.instances.rigs.definitions.end(),[&](const auto& r){return r.id==component->rigId;});
    if(rig==frame.instances.rigs.definitions.end() || rig->parentStatus!="available" ||
        rig->boneNames.size()!=sample.rigToPose.size() || rig->parents.size()!=sample.rigToPose.size())return false;
    for(size_t i=0;i<sample.rigToPose.size();++i)
    {
        const auto index=sample.rigToPose[i];const auto parent=rig->parents[i];
        if(parent < -1 || parent>=static_cast<int>(sample.rigToPose.size()))return false;
        if(index==UINT32_MAX)continue;
        if(index>=sample.local.size() || index>=sample.runtimeNameHashes.size() || index>=sample.runtimeParents.size() ||
            (parent>=0 && sample.rigToPose[parent]==UINT32_MAX) || sample.runtimeNameHashes[index]!=rig->boneNames[i].hash ||
            sample.runtimeParents[index]!=(parent<0 ? -1 : static_cast<int>(sample.rigToPose[parent])))return false;
    }
    return std::count_if(sample.rigToPose.begin(),sample.rigToPose.end(),[](auto index){return index!=UINT32_MAX;})==sample.headerRigBones;
}
void PoseTransformJson(std::ostream& out, const cvdc::RigTransform& q)
{
    const auto array = [&](const auto& values) {
        out << '['; bool comma = false;
        for (const auto value : values) { if (comma) out << ','; comma = true; if(std::isfinite(value))out << value;else out << "null"; } out << ']';
    };
    out << "{\"translation\":"; array(q.translation);
    out << ",\"rotation\":"; array(q.rotation);
    out << ",\"scale\":"; array(q.scale); out << '}';
}
void RootPoseJson(std::ostream& out, const cvdc::CapturedFrame& frame, const cvdc::RootPoseSample& sample)
{
    const auto* component = PoseComponent(frame, sample);
    out << "{\"source\":\"outermost_animAnimNode_Output_Sample_after_original\","
           "\"space\":\"full_graph_stack_local_candidate; engine_units; quaternion_i_j_k_r\","
           "\"bone_order_verified\":false,\"render_consumption_verified\":false,"
           "\"world_binding_verified\":false,\"sample_id\":" << sample.sampleId
        << ",\"component_id\":\"" << HashText(sample.componentId) << "\",\"rig_id\":";
    if (component) JsonString(out, component->rigId); else out << "null";
    out << ",\"rig_ref\":";
    if (component) JsonString(out, "rigs/"+component->rigId+".json"); else out << "null";
    out << ",\"component_and_resource_match_after_readback\":" << (component ? "true" : "false")
        << ",\"rig_resource_path_hash\":\"" << HashText(sample.rigPathHash)
        << "\",\"observed_sample_count\":" << sample.calls
        << ",\"qpc_begin\":" << sample.qpcBegin << ",\"qpc_end\":" << sample.qpcEnd
        << ",\"sample_age_ms_at_cutoff\":";
    if (sample.qpcEnd && sample.qpcEnd <= frame.poses.cutoffQpc && frame.poses.qpcFrequency)
        out << double(frame.poses.cutoffQpc-sample.qpcEnd)*1000/frame.poses.qpcFrequency;
    else out << "null";
    out
        << ",\"engine_counter_before\":" << sample.engineFrameBefore << ",\"engine_counter_after\":" << sample.engineFrameAfter
        << ",\"counter_is_render_consumption_token\":false,\"header_rig_bones\":" << sample.headerRigBones
        << ",\"header_pose_bones\":" << sample.poseBones << ",\"status\":";
    JsonString(out, sample.status);
    out << ",\"transforms_local\":";
    if (sample.local.empty()) out << "null";
    else { out << '['; bool comma = false; for (const auto& q : sample.local) { if (comma) out << ','; comma = true; PoseTransformJson(out, q); } out << ']'; }
    out << ",\"runtime_stack\":{\"source\":\"Sample_context_metadata; snapshot_checked\",\"metadata_status\":";
    JsonString(out,sample.metadataStatus);
    out << ",\"header_partitions\":{\"rig\":" << sample.headerRigBones << ",\"static_extra\":" << sample.headerStaticExtra
        << ",\"dynamic_extra\":" << sample.headerDynamicExtra << ",\"total\":" << sample.poseBones
        << "},\"metadata_partitions\":{\"rig\":" << sample.metadataRigBones << ",\"static_extra\":" << sample.metadataStaticExtra
        << ",\"dynamic_extra\":" << sample.metadataDynamicExtra << "},\"names\":";
    if(sample.runtimeNameHashes.empty())out << "null";
    else out << '[';
    for(size_t i=0;i<sample.runtimeNameHashes.size();++i)
    {
        if(i)out << ',';
        const auto hash=sample.runtimeNameHashes[i];
        const auto found=std::find_if(frame.instances.rigs.poseNames.begin(),frame.instances.rigs.poseNames.end(),[&](const auto& name){return name.hash==hash;});
        if(found!=frame.instances.rigs.poseNames.end())RigNameJson(out,*found);
        else RigNameJson(out,cvdc::RigName{hash,{},"not_resolved_on_game_thread"});
    }
    if(!sample.runtimeNameHashes.empty())out << ']';
    out << ",\"parent_indices\":";
    if(sample.runtimeParents.empty())out << "null";
    else out << '[';
    for(size_t i=0;i<sample.runtimeParents.size();++i){if(i)out << ',';out << sample.runtimeParents[i];}
    if(!sample.runtimeParents.empty())out << ']';
    out << ",\"reference_local_status\":";JsonString(out,sample.referenceStatus);
    out << ",\"reference_transforms_local\":";
    if(sample.runtimeReferenceLocal.empty())out << "null";
    else{out << '[';for(size_t i=0;i<sample.runtimeReferenceLocal.size();++i){if(i)out << ',';PoseTransformJson(out,sample.runtimeReferenceLocal[i]);}out << ']';}
    out << ",\"rig_mapping_status\":";JsonString(out,sample.mappingStatus);
    out << ",\"mapping_matches_final_rig\":" << (PoseMappingMatchesFinalRig(frame,sample) ? "true" : "false");
    out << ",\"rig_bone_to_transform\":";
    if(sample.rigToPose.empty())out << "null";
    else{out << '[';for(size_t i=0;i<sample.rigToPose.size();++i){if(i)out << ',';if(sample.rigToPose[i]==UINT32_MAX)out << "null";else out << sample.rigToPose[i];}out << ']';}
    out << ",\"rig_bone_status\":";
    if(sample.rigToPose.empty())out << "null";
    else
    {
        out << '[';for(size_t i=0;i<sample.rigToPose.size();++i){if(i)out << ',';JsonString(out,sample.rigToPose[i]==UINT32_MAX ? "unavailable_in_sample" : "available_in_sample");}out << ']';
    }
    out << ",\"available_rig_bones\":";
    const auto available=std::count_if(sample.rigToPose.begin(),sample.rigToPose.end(),[](auto index){return index!=UINT32_MAX;});
    if(sample.rigToPose.empty())out << "null";else out << available;
    out << ",\"unavailable_rig_bones\":";
    if(sample.rigToPose.empty())out << "null";else out << sample.rigToPose.size()-available;
    out << ",\"unmapped_transform_indices\":";
    if(sample.rigToPose.empty())out << "null";
    else
    {
        std::vector<bool> mapped(sample.local.size());for(const auto index:sample.rigToPose)if(index<mapped.size())mapped[index]=true;
        out << '[';bool comma=false;for(size_t i=0;i<mapped.size();++i)if(!mapped[i]){if(comma)out << ',';comma=true;out << i;}out << ']';
    }
    out << ",\"extra_transform_semantics\":\"names_and_parents_observed; function_not_inferred\"}";
    out << ",\"trajectory\":";
    if (sample.trajectory) PoseTransformJson(out, *sample.trajectory); else out << "null";
    out << ",\"component_world_observed_at_sample\":";
    if (!sample.worldAvailable) out << "null";
    else
    {
        out << "{\"position\":[" << sample.worldPosition[0] << ',' << sample.worldPosition[1] << ',' << sample.worldPosition[2]
            << "],\"rotation_i_j_k_r\":[" << sample.worldRotation[0] << ',' << sample.worldRotation[1] << ','
            << sample.worldRotation[2] << ',' << sample.worldRotation[3] << "]}";
    }
    out << '}';
}

enum class BoneEvidence { Unavailable, SkinningInput, GpuPalette };
struct NamedSkinPoint {
    std::array<double,3> world{};
    std::array<float,12> qs{};
    BoneEvidence evidence=BoneEvidence::Unavailable;
    bool conflict=false;
};
using NamedSkinPoints=std::unordered_map<uint64_t,NamedSkinPoint>;
bool FinalSkinComponentMatches(const cvdc::CapturedFrame& frame,const cvdc::SkinningSample& sample)
{
    const auto* npc=FindNpcRigs(frame,sample.npcId);
    return npc && std::count_if(npc->components.begin(),npc->components.end(),[&](const auto& c) {
        return c.id==sample.componentId && c.kind=="skin_target";
    })==1;
}
std::array<double,3> SkinWorld(const cvdc::SkinningSample& sample,std::span<const float,3> position)
{
    std::array<double,3> point{};
    for(size_t row=0;row<3;++row) {
        point[row]=sample.skeletonWorld[row*4+3];
        for(size_t col=0;col<3;++col) point[row]+=sample.skeletonWorld[row*4+col]*position[col];
    }
    return point;
}
const cvdc::RigComponent* SkinRigComponent(const cvdc::CapturedFrame& frame,const cvdc::SkinningSample& sample) {
    const auto* npc=FindNpcRigs(frame,sample.npcId);if(!npc || !sample.sourceRigPinned)return nullptr;
    const cvdc::RigComponent* result=nullptr;
    for(const auto& c:npc->components)if(c.id==sample.componentId && c.kind=="skin_target" &&
        c.skinSourcePinned && c.skinSourceComponentId==sample.sourceComponentId && c.rigPathHash==sample.sourceRigPathHash && !c.rigId.empty()) {
        if(result)return nullptr;result=&c;
    }
    return result;
}
NamedSkinPoints SkinPoints(const cvdc::CapturedFrame& frame,uint64_t npcId,uint64_t sourceComponentId,const cvdc::RigDefinition& rig)
{
    NamedSkinPoints points;
    std::unordered_map<uint64_t,uint64_t> rigParents;
    bool uniqueRigNames=true;
    for(size_t i=0;i<rig.boneNames.size();++i) {
        const auto parent=rig.parents[i];
        const auto hash=rig.boneNames[i].hash;
        if(hash && !rigParents.emplace(hash,parent<0?0:rig.boneNames[parent].hash).second)uniqueRigNames=false;
    }
    for(const auto& sample:frame.instances.skinning)
    {
        if(sample.npcId!=npcId || sample.sourceComponentId!=sourceComponentId || sample.status!=1 ||
           sample.hostFrame!=frame.frame || sample.view!=frame.view || sample.gpuStatus!=1 ||
           !frame.instances.skinningWatchEpoch || sample.epoch!=frame.instances.skinningWatchEpoch ||
           !sample.posePaletteConsistent || sample.skeletonWorldStatus!=1) continue;
        const auto* binding=SkinRigComponent(frame,sample);
        if(!binding || binding->rigId!=rig.id)continue;
        const auto add=[&](uint64_t name,std::span<const float,12> qs,BoneEvidence evidence,bool duplicate) {
            const auto world=SkinWorld(sample,qs.first<3>());
            NamedSkinPoint point{world,{},evidence,duplicate};
            std::ranges::copy(qs,point.qs.begin());
            auto [at,inserted]=points.try_emplace(name,point);
            if(!inserted) {
                auto& saved=at->second;
                saved.conflict |= duplicate || saved.qs!=point.qs;
                for(size_t k=0;k<3;++k)if(std::abs(saved.world[k]-world[k])>0.001)saved.conflict=true;
                if(evidence==BoneEvidence::GpuPalette && saved.evidence!=evidence) {
                    saved.evidence=evidence;
                    saved.world=world;
                }
            }
        };
        std::unordered_set<uint64_t> names;
        for(const auto& bone:sample.bones)
            add(bone.nameHash,bone.modelTransform,BoneEvidence::GpuPalette,!names.insert(bone.nameHash).second);
        if(!uniqueRigNames || sample.sourcePoseStatus!=RG_SKIN_POSE_MATCHED)continue;
        names.clear();
        for(const auto& joint:sample.sourcePose) {
            const auto parent=rigParents.find(joint.name_hash);
            if(parent==rigParents.end() || parent->second!=joint.parent_name_hash)continue;
            add(joint.name_hash,joint.model_transform,BoneEvidence::SkinningInput,!names.insert(joint.name_hash).second);
        }
    }
    return points;
}
bool ReadPostLabel(const cvdc::CapturedFrame& frame,uint32_t x,uint32_t y,uint32_t& label)
{
    const auto read=[&](const cvdc::FrameImage& mask,uint32_t& value) {
        if(mask.fileFormat!=42 || mask.width!=frame.postDlss.depth.width || mask.height!=frame.postDlss.depth.height ||
           x>=mask.width || y>=mask.height || mask.rowBytes<uint64_t(mask.width)*4 ||
           mask.pixels.size()<uint64_t(mask.rowBytes)*mask.height) return false;
        std::memcpy(&value,mask.pixels.data()+size_t(y)*mask.rowBytes+size_t(x)*4,4);
        return true;
    };
    uint32_t replay=0,id=0;
    const bool haveReplay=read(frame.npcMaskPostDlss,replay),haveId=read(frame.rendererIdPostDlss,id);
    if(!haveReplay&&!haveId)return false;
    // Draw and check the union of established positive labels. A conflict,
    // or an unknown owner without positive evidence, has no label to measure.
    const bool positiveReplay=replay && replay!=UINT32_MAX, positiveId=id && id!=UINT32_MAX;
    if(positiveReplay && positiveId && replay!=id)return false;
    if(positiveReplay)label=replay;
    else if(positiveId)label=id;
    else if(replay==UINT32_MAX || id==UINT32_MAX)return false;
    else label=0;
    return true;
}
struct PoseOverlayCheck {
    uint64_t npcId=0,componentId=0,rigPathHash=0; bool skinning=false,gpuVerified=false;
    std::string rigId,componentName;
    std::vector<std::array<double,3>> worldPoints, projected;
    std::vector<bool> projectionValid,behindCamera;
    std::vector<BoneEvidence> evidence;
    std::vector<uint8_t> conflicting;
    std::vector<size_t> bodyJoints;
    std::vector<int16_t> parents;
    std::vector<cvdc::RigName> names;
    size_t points=0, ownMask=0, otherMask=0, background=0, conflicts=0,gpuSamples=0,unverifiedSamples=0,worldUnavailableSamples=0;
};
struct PoseOverlay {
    cvdc::FrameImage image; size_t skeletons=0,segments=0,skinningSkeletons=0,outlinePixels=0;
    std::vector<PoseOverlayCheck> checks;
};

// The standard 71-name humanoid body rig observed in 2.5. Keep its complete
// anatomy, including articulated fingers. Never use a face/cloth or a different
// body rig as an equivalent pose just because some joints have matching names.
constexpr std::array BodyJointNames{
    "Hips","Spine","Spine1","Spine2","Spine3","Neck","Neck1","Head",
    "LeftShoulder","LeftArm","LeftForeArm","LeftHand","LeftUpLeg","LeftLeg","LeftFoot","LeftHeel","LeftToeBase","LeftEye",
    "RightShoulder","RightArm","RightForeArm","RightHand","RightUpLeg","RightLeg","RightFoot","RightHeel","RightToeBase","RightEye",
    "LeftInHandThumb","LeftInHandIndex","LeftInHandMiddle","LeftInHandRing","LeftInHandPinky",
    "RightInHandThumb","RightInHandIndex","RightInHandMiddle","RightInHandRing","RightInHandPinky",
    "LeftHandThumb1","LeftHandThumb2","LeftHandIndex1","LeftHandIndex2","LeftHandIndex3",
    "LeftHandMiddle1","LeftHandMiddle2","LeftHandMiddle3","LeftHandRing1","LeftHandRing2","LeftHandRing3",
    "LeftHandPinky1","LeftHandPinky2","LeftHandPinky3",
    "RightHandThumb1","RightHandThumb2","RightHandIndex1","RightHandIndex2","RightHandIndex3",
    "RightHandMiddle1","RightHandMiddle2","RightHandMiddle3","RightHandRing1","RightHandRing2","RightHandRing3",
    "RightHandPinky1","RightHandPinky2","RightHandPinky3"
};
constexpr std::array BodyUtilityNames{"Root","Trajectory","reference_joint","WeaponLeft","WeaponRight"};
static_assert(BodyJointNames.size()+BodyUtilityNames.size()==71);
std::vector<size_t> BodyJointIndices(const std::vector<cvdc::RigName>& names)
{
    if(names.size()!=BodyJointNames.size()+BodyUtilityNames.size())return {};
    const auto find=[&](const char* name) {
        return std::ranges::find(names,RED4ext::CName(name).hash,&cvdc::RigName::hash);
    };
    for(const auto* name:BodyUtilityNames)if(find(name)==names.end())return {};
    std::vector<size_t> result;
    result.reserve(BodyJointNames.size());
    for(const auto* name:BodyJointNames) {
        const auto joint=find(name);
        if(joint==names.end())return {};
        result.push_back(static_cast<size_t>(joint-names.begin()));
    }
    return result;
}
const char* BoneStatus(const PoseOverlayCheck& check,size_t index)
{
    if(check.conflicting[index])return "conflicting_confirmed_skinning_inputs";
    switch(check.evidence[index]) {
    case BoneEvidence::GpuPalette:return "available_gpu_verified";
    case BoneEvidence::SkinningInput:return "available_from_matched_skinning_input";
    default:return "unavailable_in_confirmed_pose";
    }
}
const char* SourcePoseStatus(uint32_t status)
{
    switch(status) {
    case RG_SKIN_POSE_MATCHED:return "stable_live_input_matches_resolved_version";
    case RG_SKIN_POSE_DISPATCH_UNSUPPORTED:return "live_dispatch_not_verified";
    case RG_SKIN_POSE_LAYOUT_UNSUPPORTED:return "named_model_span_unsupported";
    case RG_SKIN_POSE_INPUT_CHANGED:return "invalid_or_changed_input";
    case RG_SKIN_POSE_AMBIGUOUS:return "equal_palettes_with_different_source_poses";
    default:return "no_resolved_source_pose";
    }
}
PoseOverlay MakePoseOverlay(const cvdc::CapturedFrame& frame, bool renderOverlay, bool save2d, bool measureMask)
{
    PoseOverlay result;
    renderOverlay = renderOverlay && frame.postDlss.camera.streamlineVerified && frame.postDlss.rgb.fileFormat == 10;
    if (renderOverlay) result.image=frame.postDlss.rgb;
    const bool needProjection = (renderOverlay || save2d || measureMask) && frame.postDlss.camera.streamlineVerified;
    // Outline the actual post-DLSS label image on the copied RGB. Source RGB and
    // labels remain untouched. A joint outside its mask is not proof of bad sync
    // (joints can be occluded or inside a reconstructed body).
    for(uint32_t y=1;y+1<result.image.height;++y) for(uint32_t x=1;x+1<result.image.width;++x) {
        uint32_t label=0,right=0,down=0;
        if(ReadPostLabel(frame,x,y,label) && label && ReadPostLabel(frame,x+1,y,right) && ReadPostLabel(frame,x,y+1,down) &&
           (right!=label || down!=label)) {
            const std::array<uint16_t,4> white{0x3c00,0x3c00,0x3c00,0x3c00};
            std::memcpy(result.image.pixels.data()+size_t(y)*result.image.rowBytes+size_t(x)*8,white.data(),8);
            ++result.outlinePixels;
        }
    }
    for (const auto& target : frame.instances.targets) if (cvdc::VisibleNpc(target))
    {
        const auto* npc=FindNpcRigs(frame,target.npcId);if(!npc)continue;
        std::vector<const cvdc::RigComponent*> sources;
        for(const auto& c:npc->components)if(c.kind=="animated" && !c.rigId.empty()) {
            const bool used=std::any_of(frame.instances.skinning.begin(),frame.instances.skinning.end(),[&](const auto& sample) {
                return sample.npcId==target.npcId && sample.sourceComponentId==c.id && sample.status==1 && SkinRigComponent(frame,sample);
            });
            if(used)sources.push_back(&c);
        }
        for(const auto* component:sources) {
        const auto definition = std::find_if(frame.instances.rigs.definitions.begin(), frame.instances.rigs.definitions.end(),
            [&](const auto& rig) { return rig.id == component->rigId; });
        if (definition == frame.instances.rigs.definitions.end() || definition->parentStatus != "available" ||
            definition->parents.size() != definition->boneNames.size()) continue;
        const auto count = definition->boneNames.size();
        const auto skin=SkinPoints(frame,target.npcId,component->id,*definition);
        PoseOverlayCheck check;check.npcId=target.npcId;check.componentId=component->id;check.rigId=component->rigId;
        check.componentName=component->name.text;check.skinning=!skin.empty();
        check.rigPathHash=definition->pathHash;
        check.parents=definition->parents;check.names=definition->boneNames;
        check.bodyJoints=BodyJointIndices(check.names);
        check.worldPoints.resize(count);check.evidence.resize(count);check.conflicting.resize(count);
        for(const auto& s:frame.instances.skinning)if(s.npcId==target.npcId && s.sourceComponentId==component->id &&
            s.hostFrame==frame.frame && s.view==frame.view && SkinRigComponent(frame,s)) {
            if(s.status==1 && s.gpuStatus==1 && s.posePaletteConsistent && s.skeletonWorldStatus==1)++check.gpuSamples;
            else {++check.unverifiedSamples;
                if(s.status==1 && s.gpuStatus==1 && s.posePaletteConsistent && s.skeletonWorldStatus!=1)++check.worldUnavailableSamples;
            }
        }
        for(size_t i=0;i<count;++i) {
            const auto found=skin.find(definition->boneNames[i].hash);
            if(found==skin.end())continue;
            if(found->second.conflict) {++check.conflicts;check.conflicting[i]=1;continue;}
            if(!std::ranges::all_of(found->second.world,[](double n){return std::isfinite(n);}))continue;
            check.worldPoints[i]=found->second.world;check.evidence[i]=found->second.evidence;
        }
        check.gpuVerified=std::ranges::find(check.evidence,BoneEvidence::GpuPalette)!=check.evidence.end();
        // The cyan overlay still shows only joints directly checked against GPU matrices.
        std::vector<bool> onScreen;
        if(needProjection)
        {
            onScreen.resize(count);
            check.projected.resize(count);
            check.projectionValid.resize(count);
            check.behindCamera.resize(count);
            for(size_t i=0;i<count;++i)
            {
                auto& point=check.projected[i];
                bool behind=false;
                check.projectionValid[i]=check.evidence[i]!=BoneEvidence::Unavailable &&
                    cvdc::ProjectCaptureWorld(frame.postDlss.camera,check.worldPoints[i],point,&behind) &&
                    std::isfinite(point[0]*frame.postDlss.camera.width) && std::isfinite(point[1]*frame.postDlss.camera.height);
                check.behindCamera[i]=behind;
                onScreen[i]=check.projectionValid[i] && point[0]>=0 && point[0]<1 &&
                    point[1]>=0 && point[1]<1 && point[2]>0 && point[2]<1 && check.evidence[i]==BoneEvidence::GpuPalette;
            }
        }
        const auto& projected=check.projected;
        bool drawn = false;
        for(size_t i=0;i<count;++i)
        {
            const auto parent=definition->parents[i];
            if(!renderOverlay || parent<0 || !onScreen[i] || !onScreen[parent])continue;
            if(result.image.pixels.empty())result.image=frame.postDlss.rgb;
            const int x0=static_cast<int>(projected[i][0]*result.image.width),y0=static_cast<int>(projected[i][1]*result.image.height);
            const int x1=static_cast<int>(projected[parent][0]*result.image.width),y1=static_cast<int>(projected[parent][1]*result.image.height);
            const int steps=std::max(std::abs(x1-x0),std::abs(y1-y0));
            const std::array<uint16_t,4> color={0,0x3c00,0x3c00,0x3c00}; // GPU-confirmed skinning only
            for(int step=0;step<=steps;++step)
            {
                const auto alpha=steps ? double(step)/steps : 0;
                const auto x=static_cast<uint32_t>(x0+(x1-x0)*alpha),y=static_cast<uint32_t>(y0+(y1-y0)*alpha);
                if(x<result.image.width && y<result.image.height)
                    std::memcpy(result.image.pixels.data()+size_t(y)*result.image.rowBytes+size_t(x)*8,color.data(),8);
            }
            ++result.segments; drawn=true;
        }
        for(size_t i=0;needProjection && (renderOverlay || measureMask) && i<count;++i) if(onScreen[i]) {
            const auto x=static_cast<uint32_t>(projected[i][0]*frame.npcMaskPostDlss.width);
            const auto y=static_cast<uint32_t>(projected[i][1]*frame.npcMaskPostDlss.height);
            uint32_t label=0; if(!ReadPostLabel(frame,x,y,label))continue;
            ++check.points;
            if(label==target.label)++check.ownMask; else if(label)++check.otherMask; else ++check.background;
            if (!renderOverlay) continue;
            const std::array<uint16_t,4> color=label==target.label ? std::array<uint16_t,4>{0,0x3c00,0,0x3c00} :
                std::array<uint16_t,4>{0x3c00,0,0x3c00,0x3c00};
            for(int dy=-1;dy<=1;++dy)for(int dx=-1;dx<=1;++dx) {
                const int px=static_cast<int>(x)+dx,py=static_cast<int>(y)+dy;
                if(px>=0 && py>=0 && px<static_cast<int>(result.image.width) && py<static_cast<int>(result.image.height))
                    std::memcpy(result.image.pixels.data()+size_t(py)*result.image.rowBytes+size_t(px)*8,color.data(),8);
            }
        }
        result.checks.push_back(std::move(check));
        if(drawn) {++result.skeletons;++result.skinningSkeletons;}
        } // independent runtime source hierarchy; never stitch rigs by matching names
    }
    return result;
}

using cvdc::VisibleNpc;
const cvdc::NpcScopeMember* WatchScopeMember(std::span<const cvdc::NpcScopeMember> rows,uint64_t id)
{
    const auto row=std::ranges::lower_bound(rows,id,std::ranges::less{},&cvdc::NpcScopeMember::npcId);
    return row!=rows.end() && row->npcId==id?&*row:nullptr;
}
const char* FrustumStatus(cvdc::NpcFrustumStatus status)
{
    using enum cvdc::NpcFrustumStatus;
    switch(status) {
        case CameraUnavailable:return "camera_unavailable_or_stale";
        case PotentiallyInFrame:return "potentially_in_frame";
        case Uncertain:return "uncertain_reference_bounds";
        case Outside:return "outside_reference_bounds";
        default:return "not_evaluated";
    }
}
void LogOutsideWatch(const CaptureJob& job,const cvdc::CapturedFrame& frame,const cvdc::NpcMaskTarget& target)
{
    const auto& scope=frame.instances.watchScope;
    const auto* preliminary=WatchScopeMember(scope.preliminary,target.npcId);
    const auto* registered=WatchScopeMember(scope.registration,target.npcId);
    const auto* final=WatchScopeMember(scope.final,target.npcId);
    const bool owner=std::ranges::binary_search(scope.preliminaryOwners,target.npcId,std::ranges::less{},&cvdc::NpcPreliminaryOwner::npcId);
    const char* reason=!registered?"absent_at_watch_registration":
        !final?"absent_at_final_arm":registered->registrationGeneration!=final->registrationGeneration?"registration_generation_changed":
        "not_selected_at_watch_registration";
    g_logger->InfoF(g_handle,"Skinning outside scope: request=%ls frame=%llu preliminary_frame=%llu npc_id=%llu post_mask_pixels=%llu post_renderer_id_pixels=%llu reason=%s preliminary_generation=%llu registration_generation=%llu final_generation=%llu preliminary_frustum=%s registration_frustum=%s preliminary_owner=%u preliminary_visible=%u watch_epoch=%llu camera_preliminary_write=%llu camera_registration_write=%llu.",
        job.id.c_str(),frame.frame,frame.instances.skinningPreliminaryFrame,target.npcId,target.postPixels,target.postRendererIdPixels,reason,
        preliminary?preliminary->registrationGeneration:0,registered?registered->registrationGeneration:0,final?final->registrationGeneration:0,
        preliminary?FrustumStatus(preliminary->frustum):"absent",registered?FrustumStatus(registered->frustum):"absent",unsigned(owner),
        unsigned(std::ranges::binary_search(frame.instances.skinningPreliminaryVisibleNpcIds,target.npcId)),frame.instances.skinningWatchEpoch,
        scope.preliminaryCamera.write,scope.registrationCamera.write);
}
struct SkinningVisibility {
    size_t finalVisible=0, newlyVisible=0, newlyVisibleWatched=0, outsideWatch=0;
};
SkinningVisibility SkinningVisibilitySummary(const cvdc::NpcInstanceCapture& instances)
{
    SkinningVisibility result;
    for (const auto& target : instances.targets) if (VisibleNpc(target)) {
        ++result.finalVisible;
        const bool watched=cvdc::NpcInSkinningWatch(instances,target.npcId);
        if(!watched)++result.outsideWatch;
        if(!std::ranges::binary_search(instances.skinningPreliminaryVisibleNpcIds,target.npcId)) {
            ++result.newlyVisible;
            if(watched)++result.newlyVisibleWatched;
        }
    }
    return result;
}
void RequireCompletePose(const CaptureJob& job,const cvdc::CapturedFrame& frame,const PoseOverlay& pose)
{
    using enum cvdc::CaptureOutput;
    if((!job.selection.Has(Pose2d) && !job.selection.Has(Pose3d)) ||
       std::ranges::none_of(frame.instances.targets,VisibleNpc))return;
    const auto& camera=frame.postDlss.camera;
    const bool require2d=job.selection.Has(Pose2d);
    const bool missingProjection=require2d && (!camera.streamlineVerified || !camera.usable || !camera.width || !camera.height);
    if(missingProjection) {
        const auto& sl=camera.streamline;
        const auto setIndex=sl.set_token_status==RG_SL_TOKEN_VERIFIED?std::to_string(sl.set_frame_index):"unavailable";
        const auto evalIndex=sl.evaluate_token_status==RG_SL_TOKEN_VERIFIED?std::to_string(sl.evaluate_frame_index):"unavailable";
        const auto evalResult=sl.evaluation_attempts && sl.evaluation_result!=INT32_MIN?std::to_string(sl.evaluation_result):"unavailable";
        g_logger->InfoF(g_handle,"Pose rejected: request=%ls frame=%llu view=%u reason=unverified_post_dlss_projection camera_status=%s sl_status=%u sl_eval_reason=%u sl_eval_attempts=%u sl_result=%s set_token_status=%u evaluate_token_status=%u set_frame_index=%s evaluate_frame_index=%s token_pointer_matches=%u evaluation_list_matches=%u resource_match_mask=%u",
            job.id.c_str(),frame.frame,frame.view,camera.verificationStatus,sl.status,sl.evaluation_reason,sl.evaluation_attempts,
            evalResult.c_str(),sl.set_token_status,sl.evaluate_token_status,setIndex.c_str(),evalIndex.c_str(),sl.token_pointer_matches,
            sl.evaluation_list_matches,sl.resource_match_mask);
    }
    size_t rejectedNpcs=0;
    for(const auto& target:frame.instances.targets) {
        if(!VisibleNpc(target))continue;
        const PoseOverlayCheck* body=nullptr;
        size_t bodyCandidates=0;
        for(const auto& check:pose.checks)if(check.npcId==target.npcId && !check.bodyJoints.empty()) {
            body=&check;++bodyCandidates;
        }
        std::ostringstream missing;
        const auto& instances=frame.instances;
        const char* reason=nullptr;
        if(instances.skinningWatchResult!=0)reason="observation_registration_failed";
        else if(instances.skinningSourceWatchResult!=0)reason="source_registration_failed";
        else if(!cvdc::NpcInSkinningWatch(instances,target.npcId))reason="outside_candidate_observation";
        else if(bodyCandidates>1)reason="ambiguous_body_rig";
        else if(!body) {
            reason="bound_humanoid_body_rig_unavailable";
            for (const auto& check:pose.checks) if (check.npcId==target.npcId) {
                if (check.gpuSamples && check.gpuVerified) {
                    using enum cvdc::rig_profile::MechanicalRig;
                    switch(cvdc::rig_profile::Classify(check.rigPathHash,check.names)) {
                    case Minotaur:reason="non_humanoid_minotaur_rig";break;
                    case Bombus:reason="non_humanoid_bombus_rig";break;
                    case Wyvern:reason="non_humanoid_wyvern_rig";break;
                    default:break;
                    }
                }
                size_t matches=0;
                for (const auto* name:BodyJointNames)
                    matches+=std::ranges::find(check.names,RED4ext::CName(name).hash,&cvdc::RigName::hash)!=check.names.end();
                missing << " rig_path=" << HashText(check.rigPathHash) << " declared=" << check.names.size()
                    << " body_joint_name_matches=" << matches << " gpu_samples=" << check.gpuSamples;
            }
        }
        else {
            bool missingJoints=false,invalidProjection=false;
            for(size_t i=0;i<body->bodyJoints.size();++i) {
                const auto joint=body->bodyJoints[i];
                if(body->evidence[joint]==BoneEvidence::Unavailable) {
                    missingJoints=true;missing << ' ' << BodyJointNames[i] << '=' << BoneStatus(*body,joint);
                } else if(require2d && !missingProjection &&
                          (joint>=body->projectionValid.size() || (!body->projectionValid[joint] && !body->behindCamera[joint]))) {
                    invalidProjection=true;missing << ' ' << BodyJointNames[i] << "=invalid_projection";
                }
            }
            if(!body->gpuVerified)reason="body_pose_gpu_anchor_unavailable";
            else if(missingJoints)reason="missing_or_conflicting_body_joints";
            else if(invalidProjection)reason="invalid_body_joint_projection";
        }
        if(!reason)continue;
        ++rejectedNpcs;
        const auto* inventory=FindNpcRigs(frame,target.npcId);
        if (!body && inventory) {
            for (const auto& component:inventory->components) if (component.rigPathHash || !component.rigId.empty()) {
                missing << " inventory_component=" << HashText(component.id) << " rig_path=" << HashText(component.rigPathHash)
                    << " rig_status=" << component.rigStatus;
            }
        }
        const auto excludedSources=std::ranges::count_if(instances.skinningSourceRejections,[&](const auto& source){return source.npcId==target.npcId;});
        size_t observed=0,verified=0,worldVerified=0;
        std::array<size_t,RG_SKIN_POSE_AMBIGUOUS+1> poseSources{};
        // Condense rejection diagnostics by bounded reason code. Keep the
        // actual sample and copy-attempt counts distinct from GPU verification.
        using Histogram=std::array<uint64_t,65>;
        Histogram sampleStatuses{},bindingReasons{},validationStages{},gpuStatuses{},copyReasons{},attemptReasons{},worldStatuses{},worldObservations{};
        const auto countCode=[](Histogram& h,uint32_t code){++h[std::min<size_t>(code,h.size()-1)];};
        uint64_t paletteCompared=0,paletteDifferences=0,candidateVersions=0,matchingVersions=0,qsConsistent=0,worldMatched=0,resolvedVersions=0;
        for(const auto& sample:instances.skinning) {
            if(sample.npcId!=target.npcId || sample.hostFrame!=frame.frame || sample.view!=frame.view ||
               (bodyCandidates==1 && sample.sourceComponentId!=body->componentId))continue;
            ++observed;
            if(sample.gpuStatus==1)++verified;
            if(sample.gpuStatus==1 && sample.skeletonWorldStatus==1)++worldVerified;
            if(sample.sourcePoseStatus<poseSources.size())++poseSources[sample.sourcePoseStatus];
            countCode(sampleStatuses,sample.status);countCode(bindingReasons,sample.bindingReason);
            countCode(validationStages,sample.validationStage);countCode(gpuStatuses,sample.gpuStatus);
            countCode(copyReasons,sample.gpuCopyReason);countCode(worldStatuses,sample.skeletonWorldStatus);
            countCode(worldObservations,sample.worldObservationStatus);
            for(const auto& attempt:sample.gpuAttempts)countCode(attemptReasons,attempt.reason);
            paletteCompared+=sample.gpuComparedMatrices;paletteDifferences+=sample.gpuDifferentWords;
            candidateVersions+=sample.gpuCandidateVersions;matchingVersions+=sample.gpuMatchingVersions;
            qsConsistent+=sample.posePaletteConsistent;worldMatched+=sample.gpuWorldMatches;resolvedVersions+=sample.resolvedSequence!=0;
        }
        std::ostringstream sources;
        for(size_t i=0;i<poseSources.size();++i)if(poseSources[i])sources << ' ' << SourcePoseStatus(static_cast<uint32_t>(i)) << '=' << poseSources[i];
        g_logger->InfoF(g_handle,"Pose rejected: request=%ls frame=%llu view=%u npc_id=%llu post_mask_pixels=%llu post_renderer_id_pixels=%llu reason=%s watch=%d source_watch=%d excluded_sources=%zu rig_inventory=%s body_candidates=%zu samples=%zu gpu=%zu world=%zu source_pose:%s joints:%s",
            job.id.c_str(),frame.frame,frame.view,target.npcId,target.postPixels,target.postRendererIdPixels,reason,instances.skinningWatchResult,instances.skinningSourceWatchResult,
            size_t(excludedSources),inventory?inventory->status.c_str():instances.rigs.status.c_str(),bodyCandidates,observed,verified,worldVerified,
            sources.str().c_str(),missing.str().c_str());
        std::ostringstream details;
        const auto histogram=[&](const char* label,const Histogram& values,bool isCopy=false) {
            details << ' ' << label << '=';
            for(size_t n=0;n<values.size();++n)if(values[n]) {
                if(isCopy)details << GpuCopyReason(n==64?UINT32_MAX:uint32_t(n));else details << n;
                details << ':' << values[n] << ',';
            }
        };
        histogram("sample_status",sampleStatuses);histogram("binding_reason",bindingReasons);histogram("validation_stage",validationStages);
        histogram("gpu_status",gpuStatuses);histogram("gpu_copy_reason",copyReasons,true);histogram("gpu_attempt_reason",attemptReasons,true);
        histogram("world_status",worldStatuses);histogram("world_observation",worldObservations);
        g_logger->InfoF(g_handle,"Pose evidence rejected: request=%ls frame=%llu view=%u npc_id=%llu compared_matrices=%llu different_words=%llu candidate_versions=%llu matching_versions=%llu resolved_versions=%llu QS_consistent=%llu instance_world_matches=%llu reasons:%s.",
            job.id.c_str(),frame.frame,frame.view,target.npcId,paletteCompared,paletteDifferences,candidateVersions,matchingVersions,resolvedVersions,qsConsistent,worldMatched,details.str().c_str());
    }
    if(!missingProjection && !rejectedNpcs)return;
    std::lock_guard lock(g_mutex);
    ThrowIfCancelledLocked("capture cancelled during pose validation");
    std::ostringstream reason;
    reason << "IncompletePose: frame=" << frame.frame << " view=" << frame.view << " rejected_npcs=" << rejectedNpcs
           << " unverified_post_dlss_projection=" << missingProjection;
    throw CaptureAbort(cvdc::CaptureStatus::IncompletePose,reason.str());
}
const char* GpuCopyReason(uint32_t reason)
{
    static constexpr const char* names[]={
        "copy_recorded_requires_fence_and_exact_validation","missing_render_context","invalid_palette_count",
        "range_not_single_instance","draw_not_indexed","missing_command_list","pso_not_observed",
        "vertex_shader_not_audited","instance_layout_unsupported","root_or_descriptor_heaps_unknown",
        "submission_frame_node_or_draw_flags_unverified","instance_vertex_buffer_not_bound","frame_resource_definition_unavailable",
        "VS_t10_root_table_unknown","VS_t10_before_descriptor_table_base","device_unavailable",
        "VS_t10_descriptor_outside_bound_heap","instance_stride_not_64","instance_range_outside_vertex_buffer",
        "instance_resource_not_observed","instance_heap_properties_unavailable","instance_resource_state_unverified",
        "palette_copy_pipeline_unavailable","copy_initialization_failed","instance_transform_rows_layout_unsupported",
        "instance_skinning_semantic_missing","instance_skinning_format_not_uint4","instance_skinning_offset_not_48",
        "instance_skinning_stream_differs_from_transform","instance_skinning_step_not_per_instance_one",
        "instance_slot_outside_tracked_range","GPU_copy_buffer_allocation_failed","readback_allocation_failed",
        "readback_initialization_map_failed","instance_world_changed_between_draw_attempts","vertex_shader_hash_unavailable",
        "GPU_copy_budget_exhausted","GPU_allocation_info_unavailable","readback_result_map_failed"
    };
    if(reason==UINT32_MAX)return "no_copy_attempt";
    return reason<std::size(names)?names[reason]:"unknown_copy_reason";
}
const char* SkeletonWorldReason(uint32_t status) {
    switch(status) {
    case 1:return "native_binding_composition_publication_consumption_and_append_matched";
    case 2:return "composition_or_publication_not_completed";
    case 3:return "binding_not_direct_registered_source_or_world_differs";
    case 4:return "publication_outside_verified_binding_path";
    case 5:return "composition_output_or_unit_scale_not_verified";
    case 6:return "render_consumption_without_matching_publication";
    case 7:return "ambiguous_equal_publication_payloads";
    case 8:return "source_identity_changed";
    case 9:return "unsupported_nonqueued_or_multi_instance_world";
    case 10:return "proxy_world_changed_after_consumption";
    case 11:return "conflicting_world_evidence_between_appends";
    case 12:return "consumed_proxy_world_read_failed";
    case 13:return "overlapping_world_queue_operations";
    case 14:return "world_update_callsite_not_supported";
    case 15:return "native_transform_attachment_not_in_incoming_list";
    case 16:return "world_attachment_snapshot_read_failed";
    case 17:return "runtime_attachment_destination_mismatch";
    case 18:return "runtime_attachment_weak_reference_expired";
    case 19:return "runtime_attachment_source_not_registered";
    case 20:return "runtime_attachment_source_rig_changed";
    case 21:return "slot_transform_attachment_not_supported";
    case 22:return "transform_attachment_layout_not_supported";
    case 23:return "resolver_result_differs_from_source_world";
    case 24:return "source_world_quaternion_invalid";
    case 25:return "native_composition_copy_failed";
    case 26:return "publication_outside_observed_world_update";
    case 27:return "publication_component_differs_from_updated_component";
    case 28:return "world_update_watch_epoch_changed";
    case 29:return "world_update_generation_changed";
    case 30:return "updated_component_world_read_failed";
    case 31:return "updated_world_differs_from_native_composition";
    case 32:return "publication_world_differs_from_updated_component";
    case 33:return "child_local_transform_changed";
    case 34:return "runtime_attachment_or_incoming_list_changed";
    case 35:return "source_world_changed_during_update";
    case 36:return "publication_scale_not_unit";
    case 37:return "queue_submission_without_sender_context";
    case 38:return "sender_queue_watch_epoch_changed";
    case 39:return "sender_queue_world_generation_changed";
    case 40:return "sender_queue_proxy_or_component_mismatch";
    case 41:return "sender_queue_owner_generation_changed";
    case 42:return "sender_queue_descriptor_mismatch";
    case 43:return "duplicate_native_transform_attachment_entries";
    case 44:return "runtime_transform_attachment_inactive";
    case 45:return "sender_queue_identity_mismatch";
    case 46:return "entity_root_world_update_without_transform_resolver";
    case 47:return "native_binding_caller_context_unavailable";
    case 48:return "native_binding_or_source_differs_from_runtime_attachment";
    case 49:return "native_binding_child_or_result_buffer_mismatch";
    case 50:return "world_proof_not_from_GPU_evidence_draw";
    default:return "render_consumption_not_observed";
    }
}
const char* WorldUpdatePath(uint32_t path) {
    constexpr const char* names[]={"unavailable","recursive_child_update","entity_root_child_update",
        "scheduled_binding_update","immediate_binding_update","immediate_binding_update_alternate",
        "outlined_binding_update","outlined_forced_binding_update","explicit_transform_without_resolver"};
    return path<std::size(names)?names[path]:"unknown_update_path";
}
const char* SkinningDrawReason(uint32_t reason) {
    switch(reason) {
    case RG_SKIN_DRAW_AUDITED:return "audited_draw";
    case RG_SKIN_DRAW_PSO_UNKNOWN:return "pso_unknown";
    case RG_SKIN_DRAW_SHADER_UNKNOWN:return "shader_not_audited_for_applicability";
    case RG_SKIN_DRAW_GEOMETRY_STAGE:return "unsupported_geometry_stage";
    case RG_SKIN_DRAW_LAYOUT:return "input_layout_unverified";
    case RG_SKIN_DRAW_CONTEXT:return "actual_draw_pipeline_unverified";
    case RG_SKIN_DRAW_INSTANCE_STREAM:return "instance_transform_stream_unverified";
    case RG_SKIN_DRAW_SCOPE:return "outside_verified_draw_scope";
    default:return "unknown_reason";
    }
}
const char* SkinningEventKind(uint32_t kind) {
    switch(kind) {
    case 1:return "not_applicable_to_palette_observer";
    case 2:return "snapshot_unavailable_or_failed";
    case 3:return "original_sample_rejected";
    case 4:return "conflicting_world_at_append";
    case 5:return "gpu_resolved_copy_unavailable";
    default:return "unknown_event";
    }
}
void SkinningEventsJson(std::ostream& out,const cvdc::NpcInstanceCapture& data) {
    out << '[';bool comma=false;
    for(const auto& e:data.skinningEvents) {
        if(comma)out << ',';comma=true;
        out << "{\"status\":\"" << SkinningEventKind(e.kind) << "\",\"npc_id\":" << e.npcId
            << ",\"frame\":" << e.frame << ",\"draw_id\":" << e.drawId << ",\"owner_generation\":" << e.ownerGeneration
            << ",\"mesh_hash\":\"" << HashText(e.meshHash) << "\",\"range_index\":";
        if(e.rangeIndex==UINT32_MAX)out << "null";else out << e.rangeIndex;
        out << ",\"snapshot_or_resolve_result\":" << e.result << ",\"original_sample_status\":";
        if(e.originalStatus)out << e.originalStatus;else out << "null";
        out << ",\"original_validation_stage\":";
        if(e.validationStage)out << e.validationStage;else out << "null";
        out << ",\"original_sequence\":";
        if(e.sequence)out << e.sequence;else out << "null";
        out << ",\"gpu_verified\":false,\"classification_query_result\":" << e.classificationResult << ",\"draw_applicability\":";
        if(e.classificationResult) {out << "null}";continue;}
        const auto& c=e.draw;
        out << "{\"class\":" << c.classification << ",\"reason\":\"" << SkinningDrawReason(c.reason)
            << "\",\"recording_generation\":";
        if(c.recording_generation)out << c.recording_generation;else out << "null";
        out << ",\"watch_epoch\":" << c.watch_epoch
            << ",\"instance_slot\":";
        if(c.instance_slot==UINT32_MAX)out << "null";else out << c.instance_slot;
        out << ",\"instance_stride\":" << c.instance_stride << ",\"vs_hash\":\"";
        constexpr char hex[]="0123456789abcdef";for(auto b:c.vs_hash)out << hex[b>>4] << hex[b&15];
        out << "\",\"scope\":\"direct_VS_palette_observer_only; preceding_compute_deformation_not_certified\"}}";
    }
    out << ']';
}
void RegistryObservationJson(std::ostream& out,const cvdc::NpcRegistryObservation& observation)
{
    out << "{\"register_callbacks\":" << observation.registerCalls << ",\"unregister_callbacks\":" << observation.unregisterCalls
        << ",\"complete\":" << (observation.complete?"true":"false") << '}';
}

void WatchScopeJson(std::ostream& out,const cvdc::CapturedFrame& frame)
{
    const auto& scope=frame.instances.watchScope;
    const auto camera=[&](const cvdc::WatchCameraObservation& observation) {
        out << "{\"write\":" << observation.write << ",\"previous_write\":" << observation.previousWrite
            << ",\"usable\":" << (observation.usable?"true":"false")
            << ",\"used_for_frustum\":" << (observation.usedForFrustum?"true":"false")
            << ",\"freshness\":\"" << (!observation.usable?"unavailable":!observation.previousWrite?"baseline_unavailable":
                observation.write>observation.previousWrite?"advanced_since_last_probe":"not_advanced")
            << "\",\"watch_margin\":" << observation.margin << ",\"wide_motion\":" << (observation.wideMotion?"true":"false")
            << ",\"frame_identity\":null,\"view_identity\":null}";
    };
    const auto map=[&](std::span<const cvdc::NpcScopeMember> rows) {
        out << '[';
        bool comma=false;
        for(const auto& row:rows) {
            if(comma)out << ',';comma=true;
            out << "{\"npc_id\":" << row.npcId << ",\"registration_generation\":" << row.registrationGeneration
                << ",\"frustum\":\"" << FrustumStatus(row.frustum) << "\",\"watched\":" << (row.watched?"true":"false")
                << ",\"dataset_kind\":\"" << NpcDatasetKindName(row.datasetKind) << "\"}";
        }
        out << ']';
    };
    out << "{\"preliminary_frame\":" << frame.instances.skinningPreliminaryFrame
        << ",\"watch_epoch\":" << frame.instances.skinningWatchEpoch
        << ",\"watch_registration_result\":" << frame.instances.skinningWatchResult
        << ",\"source_registration_result\":" << frame.instances.skinningSourceWatchResult
        << ",\"preliminary_visible_npc_ids\":[";
    for(size_t i=0;i<frame.instances.skinningPreliminaryVisibleNpcIds.size();++i) {
        if(i)out << ',';out << frame.instances.skinningPreliminaryVisibleNpcIds[i];
    }
    out << "],\"sample_collection_npc_ids\":[";
    for(size_t i=0;i<frame.instances.skinningObservedNpcIds.size();++i) {
        if(i)out << ',';out << frame.instances.skinningObservedNpcIds[i];
    }
    out << "],\"owned_scope_vector_capacity_bytes\":"
        << ((scope.preliminary.capacity()+scope.registration.capacity()+scope.final.capacity())*sizeof(cvdc::NpcScopeMember)
            +scope.preliminaryOwners.capacity()*sizeof(cvdc::NpcPreliminaryOwner)+scope.forced.capacity()*sizeof(cvdc::NpcScopeIdentity))
        << ",\"host_evidence_budget\":";
    if(frame.instances.skinningBudgetStateValid) {
        const auto& state=frame.instances.skinningBudgetState;
        out << "{\"cpu_bytes\":" << state.cpu_bytes << ",\"cpu_limit\":" << state.cpu_limit
            << ",\"gpu_bytes\":" << state.gpu_bytes << ",\"gpu_retiring_bytes\":" << state.gpu_retiring_bytes
            << ",\"gpu_limit\":" << state.gpu_limit << ",\"overflow_reasons\":" << state.overflow_reasons << '}';
    }else out << "null";
    out << ",\"preliminary_camera\":";camera(scope.preliminaryCamera);
    out << ",\"registration_camera\":";camera(scope.registrationCamera);
    out << ",\"preliminary_registry\":";RegistryObservationJson(out,scope.preliminaryRegistry);
    out << ",\"registration_registry\":";RegistryObservationJson(out,scope.registrationRegistry);
    out << ",\"final_registry\":";RegistryObservationJson(out,scope.finalRegistry);
    out << ",\"preliminary_map\":";map(scope.preliminary);
    out << ",\"registration_map\":";map(scope.registration);
    out << ",\"final_arm_map\":";map(scope.final);
    out << ",\"preliminary_owner_frame\":";
    if(scope.observedOwnerFrame)out << scope.observedOwnerFrame;else out << "null";
    out << ",\"preliminary_draw_owners\":[";
    bool comma=false;
    for(const auto& owner:scope.preliminaryOwners) {
        if(comma)out << ',';comma=true;
        out << "{\"npc_id\":" << owner.npcId << ",\"owner_generation\":" << owner.ownerGeneration << '}';
    }
    out << "],\"pose_scope_retry_frame\":";
    if(frame.poseScopeRetryFrame)out << frame.poseScopeRetryFrame;else out << "null";
    out << ",\"forced_retry_identities\":[";
    comma=false;
    for(const auto& identity:scope.forced) {
        if(comma)out << ',';comma=true;
        out << "{\"npc_id\":" << identity.npcId << ",\"registration_generation\":" << identity.registrationGeneration << '}';
    }
    out << "],\"outside_watch\":[";
    comma=false;
    for(const auto& target:frame.instances.targets)if(VisibleNpc(target) && !cvdc::NpcInSkinningWatch(frame.instances,target.npcId)) {
        if(comma)out << ',';comma=true;
        const auto* registered=WatchScopeMember(scope.registration,target.npcId);
        const auto* final=WatchScopeMember(scope.final,target.npcId);
        out << "{\"npc_id\":" << target.npcId << ",\"reason\":\""
            << (!registered?"absent_at_watch_registration":!final?"absent_at_final_arm":
                registered->registrationGeneration!=final->registrationGeneration?"registration_generation_changed":"not_selected_at_watch_registration") << "\"}";
    }
    out << "]}";
}
void SkinningJson(std::ostream& out,const cvdc::CapturedFrame& frame,const PoseOverlay& overlay)
{
    const auto visibility=SkinningVisibilitySummary(frame.instances);
    size_t gpuVerified=0,poseVerified=0,worldVerified=0,exported=0;
    for(const auto& sample:frame.instances.skinning) {
        const auto visible=std::find_if(frame.instances.targets.begin(),frame.instances.targets.end(),[&](const auto& t){return t.npcId==sample.npcId && VisibleNpc(t);});
        if(visible!=frame.instances.targets.end()) {++exported;if(sample.gpuStatus==1 && SkinRigComponent(frame,sample)) {
            ++gpuVerified;if(sample.status==1 && sample.posePaletteConsistent)++poseVerified;
            if(sample.status==1 && sample.posePaletteConsistent && sample.skeletonWorldStatus==1)++worldVerified;
        }}
    }
    out << "{\"source\":\"ISkinTarget_UpdateSkinning_after_original; named_mesh_binding_and_mapped_CPU_palette\","
        "\"join\":\"skin_object_and_component_at_main_view_batch_append; exact_GPU_payload_selects_frozen_pre_append_version\","
        "\"reference_domain\":\"post_dlss\","
        "\"gpu_palette_consumption_verified\":" << (exported && gpuVerified==exported?"true":"false")
        << ",\"root_skin_source_verified\":" << (exported && poseVerified==exported?"true":"false")
        << ",\"skeleton_world_draw_link_verified\":" << (exported && worldVerified==exported?"true":"false")
        << ",\"skeleton_world_verified_samples\":" << worldVerified
        << ",\"gpu_verified_samples\":" << gpuVerified << ",\"exported_samples\":" << exported
        << ",\"verification_scope\":\"exported_samples_at_gpu_palette.evidence_draw_id; rejected_draw_attempts_not_verified; not_all_materials_or_engine_paths\","
        "\"pose_selection\":\"GPU_confirmed_palette_and_native_source_world_link_only; raw_CPU_and_rejected_attempts_retained_separately; no_joint_fallback\","
        "\"temporal_DLSS_segmentation_exact\":false,\"sample_collection_incomplete\":" << (frame.instances.skinningIncomplete?"true":"false")
        << ",\"sample_collection_scope\":\"union_of_preliminary_and_registration_frustum_candidates_including_uncertain\""
        << ",\"collection_events\":";SkinningEventsJson(out,frame.instances);
    out << ",\"watch_registration_result\":" << frame.instances.skinningWatchResult
        << ",\"source_registration_result\":" << frame.instances.skinningSourceWatchResult
        << ",\"watch_epoch\":" << frame.instances.skinningWatchEpoch << ",\"budget_at_readback\":";
    if(frame.instances.skinningBudgetStateValid) {
        const auto& state=frame.instances.skinningBudgetState;
        out << "{\"cpu_bytes\":" << state.cpu_bytes << ",\"cpu_limit\":" << state.cpu_limit
            << ",\"gpu_bytes\":" << state.gpu_bytes << ",\"gpu_retiring_bytes\":" << state.gpu_retiring_bytes
            << ",\"gpu_limit\":" << state.gpu_limit << ",\"overflow_reasons\":" << state.overflow_reasons
            << ",\"gpu_allocation_failures\":" << state.gpu_allocation_failures
            << ",\"readback_allocation_failures\":" << state.readback_allocation_failures
            << ",\"readback_map_failures\":" << state.readback_map_failures
            << ",\"allocation_info_failures\":" << state.allocation_info_failures
            << ",\"pipeline_setup_failures\":" << state.pipeline_setup_failures << ",\"first_gpu_failure\":";
        if(state.first_gpu_failure_draw) {
            out << "{\"frame\":" << state.first_gpu_failure_frame << ",\"draw_id\":" << state.first_gpu_failure_draw
                << ",\"reason\":" << state.first_gpu_failure_reason << ",\"hresult\":";
            if(state.first_gpu_failure_hresult)out << state.first_gpu_failure_hresult;else out << "null";
            out << '}';
        }else out << "null";
        out << '}';
    }else out << "null";
    out << ",\"source_registration_rejections\":[";
    for(size_t i=0;i<frame.instances.skinningSourceRejections.size();++i) {
        if(i)out << ',';
        const auto& source=frame.instances.skinningSourceRejections[i];
        out << "{\"npc_id\":" << source.npcId << ",\"component_id\":\"" << HashText(source.componentId)
            << "\",\"status\":" << source.status << ",\"reason\":\""
            << (source.status==RG_SKIN_REG_INVALID?"invalid_source":source.status==RG_SKIN_REG_CONFLICT?"conflicting_source":"unavailable") << "\"}";
    }
    out << ']'
        << ",\"preliminary_frame\":" << frame.instances.skinningPreliminaryFrame
        << ",\"final_visible_npcs\":" << visibility.finalVisible
        << ",\"newly_visible_npcs\":" << visibility.newlyVisible
        << ",\"newly_visible_watched_npcs\":" << visibility.newlyVisibleWatched
        << ",\"visible_outside_watch_npcs\":" << visibility.outsideWatch
        << ",\"skipped_out_of_scope_ranges\":" << frame.instances.skinningOutOfScopeRanges
        << ",\"preliminary_visible_npc_ids\":[";
    for(size_t i=0;i<frame.instances.skinningPreliminaryVisibleNpcIds.size();++i) {
        if(i)out << ',';out << frame.instances.skinningPreliminaryVisibleNpcIds[i];
    }
    out << ']'
        << ",\"sample_collection_npc_ids\":[";
    for(size_t i=0;i<frame.instances.skinningObservedNpcIds.size();++i) {
        if(i)out << ',';out << frame.instances.skinningObservedNpcIds[i];
    }
    out << "],\"watch_scope\":";WatchScopeJson(out,frame);
    out
        << ",\"exported_samples_world_verification\":\"" << (!exported?"no_exported_samples":worldVerified==exported?"all_exported_samples_verified":"incomplete") << "\""
        << ",\"skeleton_output_status\":\"" << (std::ranges::any_of(overlay.checks,[](const auto& c){return c.gpuVerified;})?"available_from_confirmed_skinning":"unavailable") << "\""
        << ",\"skinning_skeletons\":" << std::ranges::count_if(overlay.checks,[](const auto& c){return c.gpuVerified;}) << ",\"graph_fallback_skeletons\":" << 0
        << ",\"checks\":[";
    bool comma=false;
    for(const auto& check:overlay.checks) {
        if(comma)out << ','; comma=true;
        out << "{\"npc_id\":" << check.npcId << ",\"source\":\"" << (check.skinning?"gpu_confirmed_skinner":check.worldUnavailableSamples?"unavailable_source_world":"unavailable_gpu_source")
            << "\",\"projected_joints\":" << check.points << ",\"on_own_post_mask\":" << check.ownMask
            << ",\"on_other_post_mask\":" << check.otherMask << ",\"on_background\":" << check.background
            << ",\"conflicting_named_joints\":" << check.conflicts
            << ",\"source_component_id\":\"" << HashText(check.componentId) << "\",\"rig_id\":";JsonString(out,check.rigId);
        out << ",\"component_name\":";JsonString(out,check.componentName);
        out << ",\"verification_scope\":\"per_bone; only palette entries were verified directly on the GPU\""
            << ",\"selected_gpu_samples\":" << check.gpuSamples
            << ",\"excluded_unverified_samples\":" << check.unverifiedSamples
            << ",\"excluded_source_world_samples\":" << check.worldUnavailableSamples
            << ",\"gpu_palette_verified\":" << (check.gpuVerified?"true":"false")
            << ",\"available_rig_bones\":" << std::ranges::count_if(check.evidence,[](auto value){return value!=BoneEvidence::Unavailable;})
            << ",\"gpu_verified_rig_bones\":" << std::ranges::count(check.evidence,BoneEvidence::GpuPalette)
            << ",\"matched_source_pose_rig_bones\":" << std::ranges::count(check.evidence,BoneEvidence::SkinningInput)
            << ",\"bone_domain\":\"full_source_rig\",\"bones\":[";
        for(size_t i=0;i<check.names.size();++i) {
            if(i)out << ',';out << "{\"index\":" << i << ",\"name\":";RigNameJson(out,check.names[i]);
            out << ",\"parent\":" << check.parents[i] << ",\"status\":\""
                << BoneStatus(check,i)
                << "\",\"world_position\":";
            if(check.evidence[i]!=BoneEvidence::Unavailable)out << '[' << check.worldPoints[i][0] << ',' << check.worldPoints[i][1] << ',' << check.worldPoints[i][2] << ']';else out << "null";
            out << '}';
        }
        out << "]}";
    }
    out << "],\"joint_mask_test\":\"exact_projected_pixel; not_joint_visibility_or_sync_proof\","
        "\"cross_component_consistency_metres\":0.001,"
        "\"binding_check_bits\":{\"1\":\"source_asset_and_control_identity\",\"2\":\"engine_freshness_tokens\","
        "\"4\":\"source_fingerprint\",\"8\":\"all_copied_matrix_bytes\",\"16\":\"source_stable_across_snapshot\"},"
        "\"validation_stage_meanings\":{\"1\":\"mapped_palette_and_object\",\"2\":\"actual_source_component_and_pinned_rig\","
        "\"3\":\"source_mesh_identity_tokens_and_copied_matrices\",\"4\":\"binding_group_layout\",\"5\":\"source_pose_span\","
        "\"6\":\"snapshot_budget\",\"7\":\"live_named_entries\",\"8\":\"stable_headers_and_payload\",\"9\":\"copied\",\"10\":\"source_QS_reproduces_palette\"},"
        "\"samples\":["; comma=false;
    for(const auto& sample:frame.instances.skinning) {
        const auto target=std::find_if(frame.instances.targets.begin(),frame.instances.targets.end(),[&](const auto& t) {
            return t.npcId==sample.npcId && VisibleNpc(t);
        });
        if(target==frame.instances.targets.end())continue;
        if(comma)out << ','; comma=true;
        out << "{\"npc_id\":" << sample.npcId << ",\"mask_label\":" << target->label
            << ",\"component_id\":\"" << HashText(sample.componentId) << "\",\"mesh_hash\":\"" << HashText(sample.meshHash)
            << "\",\"sequence\":" << sample.sequence << ",\"watch_epoch\":" << sample.epoch << ",\"update_qpc\":" << sample.qpc
            << ",\"update_engine_counter\":" << sample.updateEngineFrame << ",\"draw_host_frame\":" << sample.hostFrame
            << ",\"draw_id\":" << sample.firstDraw << ",\"owner_generation\":" << sample.ownerGeneration
            << ",\"view\":" << sample.view << ",\"status_code\":" << sample.status
            << ",\"validation_stage\":" << sample.validationStage
            << ",\"source_component_id\":\"" << HashText(sample.sourceComponentId) << "\",\"source_rig_path_hash\":\"" << HashText(sample.sourceRigPathHash)
            << "\",\"source_rig_matches_pin\":" << (sample.sourceRigPinned?"true":"false")
            << ",\"source_variant\":\"" << (sample.sourceVariant==1?"morph_override":"ordinary_mesh") << "\",\"rig_id\":";
        const auto* linked=SkinRigComponent(frame,sample);if(linked)JsonString(out,linked->rigId);else out << "null";
        out << ",\"pose_palette_consistent\":" << (sample.posePaletteConsistent?"true":"false")
            << ",\"pose_palette_max_absolute_error\":" << sample.posePaletteMaxError;
        out << ",\"gpu_palette\":{\"status_code\":" << sample.gpuStatus
            << ",\"status\":\"" << ([&]()->const char* {switch(sample.gpuStatus) {
                case 1:return "verified_exact_palette_and_instance_world";case 2:return "palette_bytes_differ";
                case 3:return "gpu_pending";case 4:return "unsupported_shader_or_instance_layout";
                case 5:return "unknown_gpu_bindings_or_submission";case 6:return "instance_buffer_state_unverified";
                case 7:return "gpu_readback_allocation_failed";case 8:return "gpu_marker_or_palette_range_invalid";
                case 9:return "instance_world_differs";case 10:return "ambiguous_exact_palette_versions";
                case 11:return "resolved_CPU_copy_unavailable";case 12:return "gpu_readback_map_failed";default:return "no_gpu_evidence";}})()
            << "\",\"compared_matrices\":" << sample.gpuComparedMatrices << ",\"different_words\":" << sample.gpuDifferentWords
            << ",\"max_finite_absolute_error\":" << sample.gpuMaxError << ",\"instance_world_matches\":" << (sample.gpuWorldMatches?"true":"false")
            << ",\"vertex_shader_hash\":\"" << ([&](){std::string value;const char* digits="0123456789abcdef";
                for(auto byte:sample.gpuVsHash){value+=digits[byte>>4];value+=digits[byte&15];}return value;})() << '\"'
            << ",\"append_sequence\":" << sample.appendSequence << ",\"resolved_sequence\":";
        if(sample.resolvedSequence)out << sample.resolvedSequence;else out << "null";
        out << ",\"candidate_versions\":" << sample.gpuCandidateVersions << ",\"exact_matching_versions\":" << sample.gpuMatchingVersions
            << ",\"append_different_words\":" << sample.gpuAppendDifferentWords
            << ",\"append_max_finite_absolute_error\":" << sample.gpuAppendMaxError
            << ",\"evidence_draw_id\":" << sample.gpuDraw
            << ",\"copy_reason_code\":" << sample.gpuCopyReason << ",\"copy_reason\":\"" << GpuCopyReason(sample.gpuCopyReason) << "\""
            << ",\"palette_byte_offset\":" << sample.gpuPaletteOffset << ",\"palette_byte_stride\":" << sample.gpuPaletteStride
            << ",\"attempts\":[";
        bool attemptComma=false;
        for(const auto& a:sample.gpuAttempts) {
            if(attemptComma)out << ',';attemptComma=true;
            out << "{\"draw_id\":" << a.drawId << ",\"copy_status_code\":" << a.status
                << ",\"reason_code\":" << a.reason << ",\"reason\":\"" << GpuCopyReason(a.reason)
                << "\",\"instance_slot\":";
            if(a.instanceSlot==UINT32_MAX)out << "null";else out << a.instanceSlot;
            out << ",\"instance_stride\":" << a.instanceStride << ",\"vertex_shader_hash\":\"";
            const char* digits="0123456789abcdef";
            for(auto byte:a.vsHash)out << digits[byte>>4] << digits[byte&15];
            out << "\",\"world_status_code\":" << a.worldStatus << ",\"world_status\":\"" << SkeletonWorldReason(a.worldStatus)
                << "\",\"world_observation_status_code\":" << a.worldObservationStatus
                << ",\"world_update_path\":\"" << WorldUpdatePath(a.worldUpdatePath)
                << "\",\"world_binding_kind_code\":" << a.worldBindingKind
                << ",\"attachment_flags\":";
            if(a.attachmentFlagsObserved)out << a.attachmentFlags;else out << "null";
            out << ",\"world_publication_sequence\":";
            if(a.worldPublication)out << a.worldPublication;else out << "null";
            out << ",\"world_consumption_sequence\":";
            if(a.worldConsumption)out << a.worldConsumption;else out << "null";
            out << '}';
        }
        out << "]}"
            << ",\"binding_reason_code\":" << sample.bindingReason
            << ",\"binding_reason\":\"" << ([&]() -> const char* {
                switch(sample.bindingReason) {
                case 1:return "unsupported_binding_creator_or_matrix_override";
                case 2:return "source_holder_or_binding_unavailable";
                case 3:return "source_mesh_asset_identity_mismatch";
                case 4:return "stale_binding_source_or_pose_token";
                case 5:return "unsupported_source_arrays_or_matrix_counts";
                case 6:return "source_fingerprint_mismatch";
                case 7:return "copied_matrix_payload_mismatch";
                case 8:return "source_changed_during_copy";
                case 9:return "source_snapshot_budget_exceeded";
                case 10:return "actual_skin_source_component_or_pinned_rig_unavailable";
                default:return (sample.bindingChecks&31)==31?(sample.sourceVariant==1?"verified_morph_override_source":"verified_ordinary_mesh_source"):
                    (sample.bindingChecks&15)==15?"source_checks_passed_stability_not_completed":"not_checked";
                }
            })() << "\",\"binding_checks\":" << sample.bindingChecks
            << ",\"source_matrix_count\":" << sample.sourceMatrixCount
            << ",\"binding_matrix_count\":" << sample.bindingMatrixCount
            << ",\"status\":\"" << (sample.status==1?"copied_named_skinning_input_and_CPU_palette":
                sample.status==3?"snapshot_budget_exceeded":sample.status==5?"source_pose_does_not_reproduce_CPU_palette":sample.status==4?"conflicting_proxy_world_in_draws":"layout_or_binding_unavailable")
            << "\",\"matches_final_component_id\":" << (FinalSkinComponentMatches(frame,sample)?"true":"false")
            << ",\"palette_entry_count\":" << sample.paletteCount << ",\"copied_live_named_bones\":" << sample.bones.size()
            << ",\"source_pose_status\":\"" << SourcePoseStatus(sample.sourcePoseStatus) << "\""
            << ",\"source_pose_joints\":" << sample.sourcePose.size()
            << ",\"unavailable_entries_not_reference_filled\":true,\"proxy_world_at_append_3x4\":[";
        for(size_t i=0;i<12;++i) { if(i)out << ','; out << sample.world[i]; }
        out << "],\"skeleton_world\":{\"status_code\":" << sample.skeletonWorldStatus
            << ",\"status\":\"" << SkeletonWorldReason(sample.skeletonWorldStatus)
            << "\",\"observation_status_code\":" << sample.worldObservationStatus
            << ",\"observation_status\":\"" << SkeletonWorldReason(sample.worldObservationStatus)
            << "\",\"update_path_code\":" << sample.worldUpdatePath
            << ",\"update_path\":\"" << WorldUpdatePath(sample.worldUpdatePath)
            << "\",\"binding_kind\":\"" << (sample.worldBindingKind==1?"direct_runtime_attachment":sample.worldBindingKind==2?"slot_runtime_attachment":sample.worldBindingKind==3?"unsupported_runtime_attachment":"unavailable")
            << "\",\"attachment_flags_policy\":\"audited_native_resolver_call_required; lifecycle_flags_observed_and_stability_checked; not_an_activity_verdict\""
            << ",\"attachment_flags\":";
        if(sample.worldAttachmentFlagsObserved)out << sample.worldAttachmentFlags;else out << "null";
        out << ",\"attachment_flag_bit_3\":";
        if(sample.worldAttachmentFlagsObserved)out << (sample.worldAttachmentFlags&8?"true":"false");else out << "null";
        out << ",\"attachment_flag_bit_1\":";
        if(sample.worldAttachmentFlagsObserved)out << (sample.worldAttachmentFlags&2?"true":"false");else out << "null";
        out << ",\"evidence_draw_id\":";
        if(sample.worldEvidenceDraw)out << sample.worldEvidenceDraw;else out << "null";
        out << ",\"gpu_draw_link_verified\":"
            << (sample.skeletonWorldStatus==1 && sample.gpuStatus==1?"true":"false")
            << ",\"publication_sequence\":";
        if(sample.worldPublication)out << sample.worldPublication;else out << "null";
        out << ",\"consumption_sequence\":";
        if(sample.worldConsumption)out << sample.worldConsumption;else out << "null";
        out << ",\"source_component_id\":";
        if(sample.worldSourceComponent)out << '\"' << HashText(sample.worldSourceComponent) << '\"';else out << "null";
        out << ",\"source_rig_path_hash\":";
        if(sample.worldSourceRig)out << '\"' << HashText(sample.worldSourceRig) << '\"';else out << "null";
        out << ",\"source_world_3x4\":";
        if(sample.skeletonWorldStatus==1) {out << '[';for(size_t i=0;i<12;++i){if(i)out << ',';out << sample.skeletonWorld[i];}out << ']';}
        else out << "null";
        const auto worldArray=[&](const auto& values) {
            if(sample.skeletonWorldStatus!=1) {out << "null";return;}
            out << '[';for(size_t i=0;i<values.size();++i){if(i)out << ',';out << values[i];}out << ']';
        };
        out << ",\"source_position_fixed\":";worldArray(sample.sourcePositionFixed);
        out << ",\"source_rotation_ijkr\":";worldArray(sample.sourceRotation);
        out << ",\"child_local_position_fixed\":";worldArray(sample.localPositionFixed);
        out << ",\"child_local_rotation_ijkr\":";worldArray(sample.localRotation);
        out << "},\"bones\":["; bool boneComma=false;
        for(const auto& bone:sample.bones) {
            if(boneComma)out << ',';boneComma=true;
            const auto world=SkinWorld(sample,bone.modelPosition); std::array<double,3> projected{};
            const bool projectedOk=frame.postDlss.camera.streamlineVerified && sample.skeletonWorldStatus==1 && sample.gpuStatus==1 && cvdc::ProjectCaptureWorld(frame.postDlss.camera,world,projected);
            out << "{\"name_hash\":\"" << HashText(bone.nameHash) << "\",\"source_pose_index\":" << bone.sourceIndex
                << ",\"mesh_bone_index\":" << bone.meshBone << ",\"palette_index\":" << bone.paletteIndex
                << ",\"model_position\":[" << bone.modelPosition[0] << ',' << bone.modelPosition[1] << ',' << bone.modelPosition[2]
                << "],\"world_position\":";
            if(sample.skeletonWorldStatus==1 && sample.gpuStatus==1)out << '[' << world[0] << ',' << world[1] << ',' << world[2] << ']';else out << "null";
            out << ",\"post_dlss_uv_depth\":";
            if(projectedOk)out << '[' << projected[0] << ',' << projected[1] << ',' << projected[2] << ']'; else out << "null";
            out << ",\"post_mask_label_at_joint\":";
            uint32_t label=0;
            if(projectedOk && projected[0]>=0 && projected[0]<1 && projected[1]>=0 && projected[1]<1 &&
                ReadPostLabel(frame,static_cast<uint32_t>(projected[0]*frame.postDlss.depth.width),
                    static_cast<uint32_t>(projected[1]*frame.postDlss.depth.height),label))out << label; else out << "null";
            std::array<double,3> meshWorld{},meshProjection{};
            for(size_t row=0;row<3;++row) {
                meshWorld[row]=sample.world[row*4+3];
                for(size_t col=0;col<3;++col)meshWorld[row]+=sample.world[row*4+col]*bone.modelPosition[col];
            }
            out << ",\"mesh_world_position\":[" << meshWorld[0] << ',' << meshWorld[1] << ',' << meshWorld[2]
                << "],\"mesh_post_dlss_uv_depth\":";
            if(frame.postDlss.camera.streamlineVerified && cvdc::ProjectCaptureWorld(frame.postDlss.camera,meshWorld,meshProjection))
                out << '[' << meshProjection[0] << ',' << meshProjection[1] << ',' << meshProjection[2] << ']';else out << "null";
            out << ",\"model_transform_qs\":{\"translation\":[";
            for(size_t i=0;i<4;++i) {if(i)out << ',';out << bone.modelTransform[i];}out << "],\"rotation_ijkr\":[";
            for(size_t i=4;i<8;++i) {if(i!=4)out << ',';out << bone.modelTransform[i];}out << "],\"scale\":[";
            for(size_t i=8;i<12;++i) {if(i!=8)out << ',';out << bone.modelTransform[i];}out << "]}";
            out << ",\"CPU_palette_float12\":[";
            for(size_t i=0;i<12;++i) { if(i)out << ',';out << bone.palette[i]; } out << "]}";
        }
        out << "]}";
    }
    out << "]}";
}
std::unordered_set<std::string> VisibleRigIds(const cvdc::CapturedFrame& frame)
{
    std::unordered_set<std::string> ids;
    for (const auto& target : frame.instances.targets) if (VisibleNpc(target))
        if (const auto* npc = FindNpcRigs(frame, target.npcId))
            for (const auto& component : npc->components) if (!component.rigId.empty()) ids.insert(component.rigId);
    return ids;
}
void NpcRigsJson(std::ostream& out, const cvdc::CapturedFrame& frame)
{
    out << '['; bool comma = false;
    for (const auto& target : frame.instances.targets) if (VisibleNpc(target))
    {
        if (comma) out << ','; comma = true;
        const auto* npc = FindNpcRigs(frame, target.npcId);
        out << "{\"npc_id\":" << target.npcId << ",\"mask_label\":" << target.label
            << ",\"visible\":true,\"native_mask_pixels\":" << target.nativePixels
            << ",\"post_dlss_mask_pixels\":" << target.postPixels
            << ",\"post_renderer_id_pixels\":";
        if(frame.postRendererIdEvaluated)out<<target.postRendererIdPixels;else out<<"null";
        out << ",\"component_inventory_status\":";
        JsonString(out, npc ? npc->status : (frame.instances.rigs.status == "completed" ? "inventory_missing" : frame.instances.rigs.status));
        out << ",\"expected_component_count\":";
        if (npc && npc->declaredComponents) out << *npc->declaredComponents; else out << "null";
        out << ",\"read_component_count\":" << (npc ? npc->components.size() : 0);
        const auto* pose = FindRootPose(frame, target.npcId);
        out << ",\"dynamic_pose_status\":";
        JsonString(out, pose ? pose->status : "not_preselected_or_no_supported_root; no_pose_inferred");
        out << ",\"dynamic_pose\":";
        if (pose) RootPoseJson(out, frame, *pose); else out << "null";
        out << ",\"components\":[";
        bool componentComma = false;
        if (npc) for (const auto& component : npc->components)
        {
            if (componentComma) out << ','; componentComma = true;
            out << "{\"component_index\":" << component.index << ",\"component_id\":\"" << HashText(component.id)
                << "\",\"identity_scope\":\"npc_and_capture\",\"name\":"; RigNameJson(out, component.name);
            out << ",\"type\":"; RigNameJson(out, component.type);
            out << ",\"enabled\":" << (component.enabled ? "true" : "false") << ",\"kind\":";
            JsonString(out, component.kind);
            out << ",\"rig_status\":"; JsonString(out, component.rigStatus);
            out << ",\"runtime_skin_source_component_id\":";
            if(component.skinSourceComponentId)out << '\"' << HashText(component.skinSourceComponentId) << '\"';else out << "null";
            out << ",\"runtime_skin_source_pinned\":" << (component.skinSourcePinned?"true":"false");
            out << ",\"rig_resource_path_hash\":\"" << HashText(component.rigPathHash) << "\",\"rig_id\":";
            if (component.rigId.empty()) out << "null,\"rig_ref\":null";
            else { JsonString(out, component.rigId); out << ",\"rig_ref\":"; JsonString(out, "rigs/"+component.rigId+".json"); }
            out << '}';
        }
        out << "]}";
    }
    out << ']';
}

struct SelectedImage
{
    cvdc::CaptureOutput option;
    const wchar_t* path;
    const cvdc::FrameImage* image;
    bool required;
};
using SelectedImages = std::array<SelectedImage,19>;

bool IsReparsePoint(const fs::path& path)
{
    const auto attributes=GetFileAttributesW(path.c_str());
    if(attributes==INVALID_FILE_ATTRIBUTES) WinError("Read capture path attributes");
    return (attributes&FILE_ATTRIBUTE_REPARSE_POINT)!=0;
}

bool IsRigFilename(std::wstring_view name)
{
    if(name.size()<=9 || !name.starts_with(L"rig_") || !name.ends_with(L".json")) return false;
    return std::ranges::all_of(name.substr(4,name.size()-9),[](wchar_t c){return c>=L'0' && c<=L'9';});
}

bool RemovePending(const fs::path& directory)
{
    if(IsReparsePoint(directory) || !fs::is_directory(directory)) return false;
    const auto name=directory.filename().wstring();
    if(!name.starts_with(PendingPrefix))return false;
    if(fs::is_empty(directory))return fs::remove(directory);
    const auto marker=directory/L"owner.marker";
    if(!fs::is_regular_file(marker) || IsReparsePoint(marker) || fs::file_size(marker)>256) return false;
    {
        std::ifstream input(marker,std::ios::binary);
        const std::string content((std::istreambuf_iterator<char>(input)),{});
        const auto id=AsciiId(name.substr(std::size(PendingPrefix)-1));
        if(content!=std::string(PendingOwner)+id && content!=std::string(LegacyPendingOwner)+id) return false;
    }
    const auto isImage=[](const std::wstring& file)
    {
        return file==L"rgb.dds" || file==L"depth.dds" || file==L"npc_mask.dds" || file==L"npc_renderer_id.dds" ||
            file==L"dlss_input_depth.dds" || file==L"modify_depth_input.dds" || file==L"modify_depth_difference.dds";
    };
    std::vector<fs::path> files, folders;
    for(const auto& item:fs::directory_iterator(directory))
    {
        if(IsReparsePoint(item.path()))return false;
        const auto file=item.path().filename().wstring();
        if(item.is_directory() && (file==L"pre_dlss" || file==L"post_dlss" || file==L"rigs"))
        {
            for(const auto& child:fs::directory_iterator(item.path()))
            {
                if(IsReparsePoint(child.path()) || !child.is_regular_file())return false;
                const auto leaf=child.path().filename().wstring();
                if (!(file==L"rigs" ? IsRigFilename(leaf) : isImage(leaf) ||
                    (file==L"pre_dlss" && (leaf==L"hair_fullscreen_t0.dds" || leaf==L"npc_renderer_id_raw.dds" ||
                        leaf==L"npc_id_material_proof.dds" || leaf==L"npc_depth_owner_raw.dds" || leaf==L"npc_depth_owner_proof.dds" ||
                        leaf==L"npc_transparent_composition.dds"))))
                    return false;
                files.push_back(child.path());
            }
            folders.push_back(item.path());
        }
        else if(item.is_regular_file() && (file==L"capture.json" || file==L"camera_check.dds" ||
            file==L"pose_check.dds" || file==L"owner.marker" || file==L"rgb.dds" || file==L"depth.dds" || file==L"npc_mask.dds"))
        {
            if(file!=L"owner.marker")files.push_back(item.path());
        }
        else return false;
    }
    for(const auto& file:files)fs::remove(file);
    for(const auto& folder:folders)fs::remove(folder);
    fs::remove(marker);
    return fs::remove(directory);
}

void CleanInterruptedWrites()
{
    for(const auto& entry:fs::directory_iterator(g_root))
    {
        const auto name=entry.path().filename().wstring();
        if(!name.starts_with(PendingPrefix))continue;
        const auto id=std::wstring_view(name).substr(std::size(PendingPrefix)-1);
        if(id.size()!=56)continue;
        bool valid=true;
        for(size_t i=0;i<id.size() && valid;++i)
        {
            const wchar_t c=id[i];
            if(i==10 || i==19) valid=c==L'_';
            else if(i==4 || i==7 || i==13 || i==16 || i==28 || i==33 || i==38 || i==43) valid=c==L'-';
            else valid=(c>=L'0' && c<=L'9') || (i>=20 && ((c>=L'A' && c<=L'F') || (c>=L'a' && c<=L'f')));
        }
        if(!valid)continue;
        try { RemovePending(entry.path()); } catch(const std::exception&) {}
    }
}

struct PlannedFile
{
    fs::path path;
    std::optional<std::array<uint32_t,37>> header;
    std::span<const uint8_t> data;
};

uint64_t AddBytes(uint64_t a,uint64_t b)
{
    if(b>UINT64_MAX-a)throw std::overflow_error("capture storage size overflow");
    return a+b;
}

uint64_t MeasureStorage()
{
    uint64_t used=0;
    if(IsReparsePoint(g_root))throw std::runtime_error("capture storage root is a reparse point");
    for(const auto& entry:fs::recursive_directory_iterator(g_root))
    {
        if(IsReparsePoint(entry.path()))throw std::runtime_error("capture storage contains a reparse point");
        const auto status=entry.symlink_status();
        if(fs::is_regular_file(status))used=AddBytes(used,entry.file_size());
    }
    return used;
}

void DiskBoundary(uint64_t used,uint64_t needed,bool publish=false)
{
    std::lock_guard lock(g_mutex);
    ThrowIfCancelledLocked("capture cancelled before publication");
    if(!g_storageLimit)throw CaptureAbort(cvdc::CaptureStatus::StorageUnavailable,"invalid storage limit");
    if(used>g_storageLimit || needed>g_storageLimit-used)
    {
        std::ostringstream reason;
        reason << "StorageLimitExceeded: used=" << used << " required=" << needed << " limit=" << g_storageLimit;
        throw CaptureAbort(cvdc::CaptureStatus::StorageLimit,reason.str());
    }
    if(publish)g_publishing=true;
}

void KeypointsJson(std::ostream& out,const cvdc::CapturedFrame& frame,const PoseOverlay& pose,bool use2d,bool use3d)
{
    const auto& camera=frame.postDlss.camera;
    out << "{\"visibility_domain\":\"post_dlss_replay_or_selected_renderer_id\",\"pixel_origin\":\"top_left\",\"temporal_pixel_exactness\":false,"
        "\"body_profile\":\"cyberpunk_250_humanoid_body\",\"required_body_joints\":" << BodyJointNames.size()
        << ",\"width\":" << frame.postDlss.depth.width << ",\"height\":" << frame.postDlss.depth.height << ",\"npcs\":[";
    bool npcComma=false;
    for(const auto& npc:frame.instances.targets)
    {
        if(!VisibleNpc(npc))continue;
        if(npcComma)out << ',';
        npcComma=true;
        out << "{\"npc_id\":" << npc.npcId << ",\"mask_label\":" << npc.label << ",\"post_mask_pixels\":" << npc.postPixels
            << ",\"post_renderer_id_pixels\":";
        if(frame.postRendererIdEvaluated)out<<npc.postRendererIdPixels;else out<<"null";
        out << ",\"status\":\"available\",\"body_status\":\"complete\",\"components\":[";
        bool componentComma=false;
        for(const auto& check:pose.checks)
        {
            if(check.npcId!=npc.npcId)continue;
            if(componentComma)out << ',';
            componentComma=true;
            out << "{\"source_component_id\":\"" << HashText(check.componentId) << "\",\"role\":\""
                << (check.bodyJoints.empty()?"supplemental":"body") << "\",\"keypoints\":[";
            for(size_t i=0;i<check.names.size();++i)
            {
                if(i)out << ',';
                const auto& world=check.worldPoints[i];
                const bool available=check.evidence[i]!=BoneEvidence::Unavailable;
                out << "{\"index\":" << i << ",\"parent\":" << check.parents[i] << ",\"name\":";
                RigNameJson(out,check.names[i]);
                out << ",\"required_for_body\":" << (std::ranges::find(check.bodyJoints,i)!=check.bodyJoints.end()?"true":"false")
                    << ",\"status\":";
                JsonString(out,BoneStatus(check,i));
                if(use3d)
                {
                    out << ",\"world_xyz\":";
                    if(available)out << '[' << world[0] << ',' << world[1] << ',' << world[2] << ']';
                    else out << "null";
                }
                if(use2d)
                {
                    const bool valid=available && i<check.projectionValid.size() && check.projectionValid[i];
                    const auto p=valid?check.projected[i]:std::array<double,3>{};
                    const bool inside=valid && p[0]>=0 && p[0]<1 && p[1]>=0 && p[1]<1 && p[2]>0 && p[2]<1;
                    out << ",\"post_dlss_xy\":";
                    if(valid)out << '[' << p[0]*camera.width << ',' << p[1]*camera.height << ']';
                    else out << "null";
                    out << ",\"projection_status\":";
                    JsonString(out,!available?"keypoint_unavailable":!camera.streamlineVerified?"projection_unverified":
                        !valid?(i<check.behindCamera.size() && check.behindCamera[i]?"behind_camera":"invalid_projection"):
                        inside?"in_frame":"outside_frame");
                }
                out << '}';
            }
            out << "]}";
        }
        out << "]}";
    }
    out << "]}";
}

void DepthJournalJson(std::ostream& out,const cvdc::CapturedFrame& frame)
{
    const auto& trace=frame.depthTrace;
    out << "{\"frame\":" << trace.frame << ",\"graph_signature\":" << trace.graph_signature
        << ",\"available\":" << (trace.available?"true":"false") << ",\"coverage_unknown\":" << (trace.coverage_unknown?"true":"false")
        << ",\"source_allows_uav\":" << (trace.source_allows_uav?"true":"false")
        << ",\"semantics\":\"observed commands; GPU order from submission rank, never CPU worker order\""
        << ",\"kinds\":{\"1\":\"draw\",\"2\":\"indexed\",\"3\":\"clear_depth\",\"4\":\"copy_texture\",\"5\":\"copy_resource\",\"6\":\"resolve\",\"7\":\"discard\",\"8\":\"indirect\",\"9\":\"bundle_unknown\",\"10\":\"alias\",\"11\":\"copy_tiles\",\"12\":\"render_pass_begin\",\"13\":\"render_pass_end\",\"14\":\"resolve_region\",\"100\":\"producer_input_snapshot\",\"101\":\"native_geometry_capture_point\"}"
        << ",\"between_snapshots_encoding\":\"0 unknown, 1 outside, 2 between\",\"nodes\":[";
    const auto optional=[&](uint32_t v){if(v==UINT32_MAX)out << "null";else out << v;};
    for(size_t i=0;i<frame.depthTraceNodes.size();++i)
    {
        const auto& n=frame.depthTraceNodes[i];
        if(i)out << ',';
        out << "{\"id\":" << n.node_id << ",\"graph_node\":" << n.graph_node << ",\"submission_rank\":" << n.submission_rank
            << ",\"member_order\":" << n.member_order << ",\"unique\":" << (n.unique?"true":"false") << ",\"name\":";
        JsonString(out,n.name);out << '}';
    }
    out << "],\"events\":[";
    for(size_t i=0;i<frame.depthWrites.size();++i)
    {
        const auto& e=frame.depthWrites[i];
        if(i)out << ',';
        out << "{\"record_id\":" << e.record_id << ",\"list_id\":" << e.list_id << ",\"generation\":" << e.recording_generation
            << ",\"kind\":" << e.kind << ",\"node_hash\":" << e.node_hash << ",\"graph_node\":";optional(e.graph_node);
        out << ",\"submission_rank\":";optional(e.submission_rank);
        out << ",\"member_order\":";optional(e.member_order);
        out << ",\"view\":";optional(e.view);
        out << ",\"subresource\":";optional(e.subresource);
        out << ",\"depth_write_enabled\":";
        if(!e.depth_write)out << "null";else out << (e.depth_write==2?"true":"false");
        out << ",\"depth_func\":";if(e.depth_func)out << e.depth_func;else out << "null";
        out << ",\"viewport\":";
        if(!e.viewport_known)out << "null";
        else {out << '[';for(unsigned j=0;j<6;++j){if(j)out << ',';if(std::isfinite(e.viewport[j]))out << e.viewport[j];else out << "null";}out << ']';}
        out << ",\"scissor\":";
        if(!e.scissor_known)out << "null";
        else {out << '[';for(unsigned j=0;j<4;++j){if(j)out << ',';out << e.scissor[j];}out << ']';}
        out << ",\"target_matches\":" << (e.target_matches?"true":"null") << ",\"detail\":" << e.detail
            << ",\"between_snapshots\":" << e.between_snapshots << ",\"shader_hash_known_mask\":" << e.shader_hash_known_mask;
        const auto hash=[&](uint32_t bit,const uint8_t* bytes) {
            if(!(e.shader_hash_known_mask&bit)){out << "null";return;}
            const char* hex="0123456789abcdef";
            out << '"';for(unsigned j=0;j<16;++j)out << hex[bytes[j]>>4] << hex[bytes[j]&15];out << '"';
        };
        out << ",\"vs_hash\":";hash(1,e.vs_hash);out << ",\"ps_hash\":";hash(2,e.ps_hash);out << '}';
    }
    out << "]}";
}

using RendererIdOwnerCounts = std::array<uint64_t, RG_RENDERER_ID_OWNER_COMBINATIONS>;
constexpr std::array RendererIdSkipNames{
    "none", "draw_kind", "draw_unmatched", "command_list", "binding", "recording_state",
    "target_snapshot", "target_binding_limit", "pipeline_unknown", "pipeline_unsupported",
    "pipeline_identity", "viewport", "target_mismatch", "variant_queued", "variant_compiling",
    "variant_queue_limit", "compiler_unavailable", "shader_unsupported", "shader_rewrite_failed",
    "variant_pipeline_failed", "variant_pipeline_unsupported", "pipeline_cache_limit",
    "draw_instance_limit", "instance_upload_limit", "preparation_failed", "no_instances",
    "vertex_slot", "topology", "predication", "query", "root"
};
constexpr std::array RendererIdBindingNames{
    "command_list_untracked", "om_binding_unknown", "dsv_unbound", "rtv_count_mismatch",
    "binding_wrong_frame", "graph_unverified", "render_pass_unsupported", "rtv_range_unknown",
    "rtv0_unobserved", "rtv1_unobserved", "rtv2_unobserved", "rtv3_unobserved",
    "rtv0_heap_unknown", "rtv1_heap_unknown", "rtv2_heap_unknown", "rtv3_heap_unknown",
    "dsv_unobserved", "dsv_heap_unknown",
    "rtv_format_mismatch", "rtv_extent_mismatch", "rtv_subresource_or_samples_unsupported",
    "dsv_format_mismatch", "dsv_extent_mismatch", "dsv_subresource_or_samples_unsupported",
    "snapshot_unavailable", "target_binding_limit"
};
static_assert(RendererIdSkipNames.size() == RG_RENDERER_ID_SKIP_COUNT);
static_assert(RendererIdBindingNames.size() == RG_ID_BINDING_COUNT);

const char* RendererIdReasonName(uint32_t reason)
{
    constexpr std::array reasons{"none", "graph_unavailable", "allocation_failed", "copy_unavailable",
        "no_tagged_draw", "variants_pending", "compiler_unavailable", "variant_unsupported", "missed_frame", "depth_source_unverified"};
    static_assert(reasons.size() == RG_RENDERER_ID_DEPTH_SOURCE_UNVERIFIED + 1);
    return reason < reasons.size() ? reasons[reason] : "unknown";
}

const char* RendererIdDepthReason(uint32_t reason)
{
    constexpr std::array reasons{"verified", "pre_graph_unverified", "scene_depth_not_observed", "scene_depth_identity_unknown",
        "no_instrumented_draw", "multiple_draw_depth_resources", "scene_draw_resource_mismatch", "conflicting_scene_depth",
        "readback_unverified", "scene_depth_context_unverified", "scene_depth_layout_unverified"};
    static_assert(reasons.size() == RG_RENDERER_ID_DEPTH_SOURCE_LAYOUT + 1);
    return reason < reasons.size() ? reasons[reason] : "unknown";
}

uint32_t EffectiveRendererIdReason(const cvdc::CapturedFrame& frame)
{
    if(frame.rendererIdEmptyAccepted)return RG_RENDERER_ID_NONE;
    return frame.rendererId.status == 3 && !frame.rendererIdDepthProof.verified
        ? RG_RENDERER_ID_DEPTH_SOURCE_UNVERIFIED : frame.rendererId.reason;
}

const char* PostRendererIdMissingReason(const cvdc::CapturedFrame& frame)
{
    if (EffectiveRendererIdReason(frame) == RG_RENDERER_ID_DEPTH_SOURCE_UNVERIFIED)
        return "native_renderer_id_depth_source_unverified";
    return frame.rendererIdImage.pixels.empty() ? "native_renderer_id_unavailable" : "post_dlss_renderer_id_unavailable";
}

std::string ExcludedCrowdReason(const cvdc::CapturedFrame& frame)
{
    if (!frame.executed.excludedCrowdFilter || !frame.excludedCrowdEvidenceAvailable ||
        !(frame.verifiedExcludedCrowdPixels || frame.verifiedPreparedBodyPixels)) return {};
    if (frame.verifiedPreparedBodyPixels) {
        std::ostringstream message;
        message << "ExcludedBody: class=prepared_body frame=" << frame.frame << " view=" << frame.view
            << " verified_visible_pixels=" << frame.verifiedPreparedBodyPixels
            << " raw_body_pixels=" << frame.preparedBodyTagPixels << " first_owner_tag=" << frame.firstPreparedBodyTag
            << " verified_crowd_pixels=" << frame.verifiedExcludedCrowdPixels;
        return message.str();
    }
    std::ostringstream message;
    message << "ExcludedCrowd: frame=" << frame.frame << " view=" << frame.view
        << " verified_visible_pixels=" << frame.verifiedExcludedCrowdPixels
        << " raw_crowd_pixels=" << frame.excludedCrowdTagPixels
        << " first_owner_tag=" << frame.firstExcludedCrowdTag;
    return message.str();
}

const char* NpcDatasetKindName(cvdc::NpcDatasetKind kind) noexcept
{
    using enum cvdc::NpcDatasetKind;
    switch(kind) {
    case Human:return "human";
    case Android:return "android";
    case Mechanical:return "mechanical";
    case Other:return "other";
    default:return "unknown";
    }
}
const char* NpcTypeEvidenceName(cvdc::NpcTypeEvidence evidence) noexcept
{
    return evidence==cvdc::NpcTypeEvidence::NpcType?"rtti_npc_type":
        evidence==cvdc::NpcTypeEvidence::ExactRig?"exact_loaded_root_rig":"unavailable";
}
const char* MechanicalRigName(cvdc::rig_profile::MechanicalRig profile) noexcept
{
    using enum cvdc::rig_profile::MechanicalRig;
    switch(profile) {
    case Minotaur:return "minotaur";
    case Bombus:return "bombus";
    case Wyvern:return "wyvern";
    default:return "none";
    }
}
void RequireDatasetScene(const CaptureJob& job,const cvdc::CapturedFrame& frame)
{
    size_t mechanical=0;
    for (const auto& target:frame.instances.targets) {
        const bool underlying=target.label && target.label<=frame.transparentUnderlyingMechanical.size() &&
            frame.transparentUnderlyingMechanical[target.label-1];
        if (!underlying && !cvdc::VisibleMechanicalNpc(target.datasetKind,
            target.nativePixels,target.rendererIdPixels,target.postPixels,target.postRendererIdPixels)) continue;
        ++mechanical;
        g_logger->InfoF(g_handle,"Mechanical NPC rejected: request=%ls frame=%llu view=%u npc_id=%llu registration_generation=%llu npc_type=%d evidence=%s rig=%s native_pixels=%llu native_id_pixels=%llu post_pixels=%llu post_id_pixels=%llu transparent_underlying=%u.",
            job.id.c_str(),frame.frame,frame.view,target.npcId,target.registrationGeneration,target.npcType,
            NpcTypeEvidenceName(target.typeEvidence),MechanicalRigName(target.mechanicalRig),
            target.nativePixels,target.rendererIdPixels,target.postPixels,target.postRendererIdPixels,unsigned(underlying));
    }
    if(mechanical) {
        std::ostringstream reason;reason << "visible_mechanical_npc: frame=" << frame.frame << " view=" << frame.view << " visible_npcs=" << mechanical;
        throw CaptureAbort(cvdc::CaptureStatus::VisibleMechanicalNpc,reason.str());
    }
    for(const auto domain:{std::pair{&frame.preDlss.rgb,"native"},std::pair{&frame.postDlss.rgb,"post_dlss"}}) {
        const auto& image=*domain.first;
        if(cvdc::UniformRgb(image.fileFormat,image.width,image.height,image.rowBytes,image.pixels)==cvdc::UniformRgbStatus::Uniform) {
            std::ostringstream reason;reason << "uniform_rgb: frame=" << frame.frame << " view=" << frame.view
                << " domain=" << domain.second << " pixels=" << uint64_t(image.width)*image.height;
            throw CaptureAbort(cvdc::CaptureStatus::UniformRgb,reason.str());
        }
    }
}

void AppendEmptyRegistryDiagnostics(std::ostream& message,const cvdc::CapturedFrame& frame)
{
    const auto& instances=frame.instances;
    message << " registry_snapshot_complete=" << instances.registrySnapshotComplete
            << " registry_stable=" << instances.registryStable
            << " registry_arm_register=" << instances.registryAtArm.registerCalls
            << " registry_arm_unregister=" << instances.registryAtArm.unregisterCalls
            << " registry_readback_register=" << instances.registryAtReadback.registerCalls
            << " registry_readback_unregister=" << instances.registryAtReadback.unregisterCalls
            << " registry_readback_complete=" << instances.registryAtReadback.complete
            << " owner_first_frame=" << instances.firstFrame << " owner_observed_frame=" << instances.observedFrame
            << " owner_available=" << instances.available << " owner_status=" << instances.statusFlags
            << " owner_truncated=" << instances.truncated << " npc_targets=" << instances.targets.size()
            << " replay_status=" << frame.maskInfo.status << " replay_visible=" << frame.maskVisiblePixels
            << " replay_ambiguous=" << frame.maskAmbiguousPixels << " replay_skipped=" << frame.maskInfo.skipped_ranges
            << " empty_npc_skips=" << frame.rendererIdEmpty.npc_skipped_draws
            << " empty_unknown_skips=" << frame.rendererIdEmpty.unknown_skipped_draws;
}

std::string MissingRendererIdReason(const cvdc::CaptureSelection& selection, const cvdc::CapturedFrame& frame)
{
    using enum cvdc::CaptureOutput;
    if (!selection.rejectMissingRendererId) return {};
    const bool nativeMissing = selection.Has(RendererId) && frame.rendererIdImage.pixels.empty();
    const bool postMissing = selection.Has(PostRendererId) && frame.rendererIdPostDlss.pixels.empty();
    if (!nativeMissing && !postMissing) return {};

    std::ostringstream message;
    message << "capture rejected because a selected renderer ID mask is missing"
            << " frame=" << frame.frame << " view=" << frame.view;
    if (nativeMissing) message << " missing_native_id=" << RendererIdReasonName(EffectiveRendererIdReason(frame));
    if (postMissing) message << " missing_post_dlss_id=" << PostRendererIdMissingReason(frame);
    message << " native_host_status=" << frame.rendererId.status
            << " native_host_reason=" << RendererIdReasonName(frame.rendererId.reason)
            << " tagged_draws=" << frame.rendererId.tagged_draws << " skipped_draws=" << frame.rendererId.skipped_draws;
    message << " empty_policy=" << frame.rendererIdEmptyPolicy << " empty_host_status=" << frame.rendererIdEmpty.status
            << " empty_host_reason=" << frame.rendererIdEmpty.reason;
    AppendEmptyRegistryDiagnostics(message,frame);
    message << " depth_owner_status=" << frame.depthOwnerStatus << " depth_owner_host_reason=" << frame.depthOwner.reason
            << " depth_owner_draws=" << frame.depthOwner.instrumented_draws;
    const auto& proof=frame.rendererIdDepthProof;
    message << " depth_proof=" << RendererIdDepthReason(proof.reason)
            << " scene_resource_id=" << proof.scene_resource_id << " draw_resource_id=" << proof.draw_resource_id
            << " differing_dsv_draws=" << proof.differing_dsv_draws;
    const auto writeNpcCounts = [&message](const auto& names, const auto& counts, const char* prefix)
    {
        for (size_t reason = 0; reason < names.size(); ++reason)
        {
            uint64_t draws = 0;
            for (size_t owner = 1; owner < RG_RENDERER_ID_OWNER_COMBINATIONS; ++owner)
                if (owner & RG_RENDERER_ID_OWNER_NPC) draws += counts[reason][owner];
            if (draws) message << ' ' << prefix << names[reason] << '=' << draws;
        }
    };
    writeNpcCounts(RendererIdSkipNames, frame.rendererIdDiagnostics.skips, "npc_skip_");
    writeNpcCounts(RendererIdBindingNames, frame.rendererIdBindingDiagnostics.skips, "npc_binding_");
    return message.str();
}

void RendererIdByOwnerJson(std::ostream& out, const RendererIdOwnerCounts& counts)
{
    uint64_t npc = 0, background = 0, unknown = 0;
    for (size_t mask = 1; mask < counts.size(); ++mask)
    {
        if (mask & RG_RENDERER_ID_OWNER_NPC) npc += counts[mask];
        if (mask & RG_RENDERER_ID_OWNER_BACKGROUND) background += counts[mask];
        if (mask & RG_RENDERER_ID_OWNER_UNKNOWN) unknown += counts[mask];
    }
    out << "{\"npc\":" << npc << ",\"background\":" << background << ",\"unknown\":" << unknown << '}';
}

void RendererIdByOwnerMaskJson(std::ostream& out, const RendererIdOwnerCounts& counts)
{
    out << '{';
    for (size_t mask = 1; mask < counts.size(); ++mask)
    {
        if (mask > 1) out << ',';
        out << '"' << mask << "\":" << counts[mask];
    }
    out << '}';
}

void RendererIdPipelineJson(std::ostream& out, const rg_renderer_id_pipeline_evidence& evidence)
{
    if (!evidence.failed_checks) { out << "null"; return; }
    constexpr std::array checks{
        "device_unavailable", "root_signature_missing", "sample_count", "sample_quality",
        "forced_sample_count", "alpha_to_coverage", "depth_disabled", "depth_format", "topology",
        "additional_shader_stages", "stream_output", "label_slot", "input_layout_missing",
        "input_element_count", "gbuffer_targets", "blend", "logic_op", "label_slot_in_use",
        "input_semantic_missing", "label_semantic_in_use", "hair_depth_format", "hair_sample_mask",
        "hair_fill_mode", "hair_conservative_raster", "hair_depth_bias", "hair_depth_func",
        "hair_stencil_disabled", "hair_stencil_read_mask", "hair_clip_distance_missing",
        "hair_front_stencil_func", "hair_back_stencil_func",
        "hair_front_stencil_write", "hair_back_stencil_write", "graph_class_mismatch", "material_write_masks"
    };
    static_assert(checks.size() == RG_RENDERER_ID_PSO_CHECK_COUNT);
    out << "{\"failed_checks\":[";
    bool comma = false;
    for (size_t i = 0; i < checks.size(); ++i)
    {
        if (!(evidence.failed_checks & (uint64_t{1} << i))) continue;
        if (comma) out << ',';
        comma = true;
        JsonString(out, checks[i]);
    }
    out << "],\"sample_quality\":" << evidence.sample_quality << ",\"input_elements\":" << evidence.input_elements
        << ",\"stencil\":{\"enabled\":" << (evidence.stencil_enabled ? "true" : "false")
        << ",\"read_mask\":" << evidence.stencil_read_mask << ",\"write_mask\":" << evidence.stencil_write_mask;
    const auto face = [&out](std::string_view side, const rg_renderer_id_stencil_face& state)
    {
        constexpr std::array functions{"unspecified", "never", "less", "equal", "less_equal",
            "greater", "not_equal", "greater_equal", "always"};
        constexpr std::array operations{"unspecified", "keep", "zero", "replace",
            "increment_saturate", "decrement_saturate", "invert", "increment", "decrement"};
        const auto value = [&out](std::string_view field, uint32_t raw, const auto& names)
        {
            out << '"'; out << field << "\":" << raw << ",\"" << field << "_name\":";
            if (raw < names.size()) JsonString(out, names[raw]);
            else out << "null";
        };
        out << ",\"" << side << "\":{";
        value("comparison", state.comparison, functions);
        out << ',';
        value("fail_op", state.fail_op, operations);
        out << ',';
        value("depth_fail_op", state.depth_fail_op, operations);
        out << ',';
        value("pass_op", state.pass_op, operations);
        out << '}';
    };
    face("front", evidence.front);
    face("back", evidence.back);
    out << "}}";
}

void RendererIdDescriptorStatsJson(std::ostream& out, const rg_renderer_id_descriptor_stats& stats)
{
    constexpr std::array dispatchNames{"not_attempted", "unverified", "unresolved", "export_mismatch",
                                       "write_failed", "installed"};
    const auto counts = [&out](const rg_renderer_id_descriptor_counts& value)
    {
        out << "{\"heaps_observed\":" << value.heaps_observed << ",\"heaps_retired\":" << value.heaps_retired
            << ",\"heap_errors\":" << value.heap_errors << ",\"heap_limit\":" << value.heap_limit
            << ",\"writes\":" << value.writes << ",\"entry_limit\":" << value.entry_limit
            << ",\"untracked_heap_writes\":" << value.untracked_heap_writes
            << ",\"resource_identity_errors\":" << value.resource_identity_errors
            << ",\"unknown_copy_sources\":" << value.unknown_copy_sources
            << ",\"observation_errors\":" << value.observation_errors
            << ",\"live_heaps\":" << value.live_heaps << ",\"live_entries\":" << value.live_entries
            << ",\"allocated_slots\":" << value.allocated_slots
            << ",\"peak_retained_entries\":" << value.peak_entries << '}';
    };
    out << "{\"entry_capacity_per_type\":" << stats.entry_capacity << ",\"heap_capacity\":" << stats.heap_capacity
        << ",\"early_device_observed\":" << (stats.early_device_observed ? "true" : "false")
        << ",\"device_hooks_ready\":" << (stats.device_hooks_ready ? "true" : "false")
        << ",\"device_hook_tables\":" << stats.device_hook_tables
        << ",\"device_hook_failures\":" << stats.device_hook_failures
        << ",\"device_dispatch_status\":";
    JsonString(out,stats.device_dispatch_status < dispatchNames.size()
        ? dispatchNames[stats.device_dispatch_status] : "unknown");
    out << ",\"rtv\":";
    counts(stats.rtv);
    out << ",\"dsv\":";
    counts(stats.dsv);
    out << '}';
}

void RendererIdBindingDiagnosticsJson(std::ostream& out, const rg_renderer_id_binding_diagnostics& info)
{
    const auto& names = RendererIdBindingNames;
    out << "{\"version\":" << info.version << ",\"frame\":" << info.frame
        << ",\"check_counts_can_overlap\":true,\"skipped_by_check\":{";
    for (size_t i = 0; i < names.size(); ++i)
    {
        if (i) out << ',';
        RendererIdOwnerCounts byMask{};
        std::ranges::copy(info.skips[i],byMask.begin());
        uint64_t draws = 0;
        for (const auto count : byMask) draws += count;
        out << '"' << names[i] << "\":{\"draws\":" << draws << ",\"by_owner\":";
        RendererIdByOwnerJson(out,byMask);
        out << ",\"by_owner_mask\":";
        RendererIdByOwnerMaskJson(out,byMask);
        out << '}';
    }
    out << "},\"descriptor_tracking\":{\"counter_scope\":\"host_session_totals_frozen_at_arm_and_seal\",\"at_arm\":";
    RendererIdDescriptorStatsJson(out,info.at_arm);
    out << ",\"at_seal\":";
    RendererIdDescriptorStatsJson(out,info.at_seal);
    out << "}}";
}

void RendererIdDiagnosticsJson(std::ostream& out, const cvdc::CapturedFrame& frame)
{
    const auto& reasons = RendererIdSkipNames;
    constexpr std::array limits{
        "pipeline_entries", "pipeline_bytes", "variant_queue", "target_bindings", "draw_instances",
        "instance_upload", "resource_bytes", "variant_records", "diagnostic_bytes"
    };
    constexpr std::array limitHitScopes{
        "affected_draws", "affected_draws", "queue_attempts", "binding_attempts", "affected_draws",
        "affected_draws", "resource_checks", "unlisted_draws", "table_reservations"
    };
    static_assert(limits.size() == RG_RENDERER_ID_LIMIT_COUNT);
    static_assert(limits.size() == limitHitScopes.size());
    const auto& info = frame.rendererIdDiagnostics;
    RendererIdOwnerCounts totalByMask{};
    for (const auto& counts : info.skips)
        for (size_t mask = 1; mask < totalByMask.size(); ++mask)
            totalByMask[mask] += counts[mask];

    out << "{\"version\":" << info.version << ",\"frame\":" << info.frame
        << ",\"owner_mask_bits\":{\"npc\":" << RG_RENDERER_ID_OWNER_NPC
        << ",\"background\":" << RG_RENDERER_ID_OWNER_BACKGROUND << ",\"unknown\":" << RG_RENDERER_ID_OWNER_UNKNOWN << '}'
        << ",\"owner_counting\":\"A draw can have several owner bits. The per-owner totals can overlap.\""
        << ",\"background_meaning\":\"verified_owner_outside_npc_candidate_set\""
        << ",\"skipped_by_owner\":";
    RendererIdByOwnerJson(out, totalByMask);
    out << ",\"skipped_by_owner_mask\":";
    RendererIdByOwnerMaskJson(out, totalByMask);
    out << ",\"skipped_by_reason\":{";
    for (size_t reason = 1; reason < reasons.size(); ++reason)
    {
        RendererIdOwnerCounts byMask{};
        std::ranges::copy(info.skips[reason], byMask.begin());
        uint64_t draws = 0;
        for (const auto count : byMask) draws += count;
        if (reason > 1) out << ',';
        out << '"' << reasons[reason] << "\":{\"reason\":" << reason << ",\"draws\":" << draws << ",\"by_owner\":";
        RendererIdByOwnerJson(out, byMask);
        out << ",\"by_owner_mask\":";
        RendererIdByOwnerMaskJson(out, byMask);
        out << '}';
    }
    out << "},\"bindings\":";
    RendererIdBindingDiagnosticsJson(out,frame.rendererIdBindingDiagnostics);
    out << ",\"limits\":{";
    for (size_t limit = 0; limit < limits.size(); ++limit)
    {
        if (limit) out << ',';
        out << '"' << limits[limit] << "\":{\"threshold\":" << info.limits[limit] << ",\"hits\":" << info.limit_hits[limit]
            << ",\"hit_scope\":\"" << limitHitScopes[limit] << "\"}";
    }
    out << "},\"instance_upload\":{\"label_bytes\":" << info.instance_label_bytes
        << ",\"prefix_bytes_avoided\":" << info.instance_prefix_bytes_avoided
        << ",\"max_prefix_bytes\":" << info.max_instance_prefix_bytes
        << ",\"oversized_views\":" << info.oversized_instance_views
        << "},\"pipeline_id_scope\":\"host_session\",\"unlisted_draws\":" << info.unlisted_draws
        << ",\"variants\":[";
    const auto shaderHash = [&out](std::span<const uint8_t> bytes, bool known)
    {
        if (!known) { out << "null"; return; }
        constexpr char hex[] = "0123456789abcdef";
        out << '"';
        for (const auto byte : bytes) out << hex[byte >> 4] << hex[byte & 15];
        out << '"';
    };
    const auto writeMasks=[&out](uint32_t known,std::span<const uint32_t> masks) {
        out << '[';
        for(size_t i=0;i<masks.size();++i) {
            if(i)out<<',';
            if(known&(1u<<i))out<<masks[i];else out<<"null";
        }
        out << ']';
    };
    bool comma = false;
    for (const auto& extended : frame.rendererIdSkippedVariants)
    {
        const auto& row=extended.legacy;
        const auto& variant = row.variant;
        if (comma) out << ',';
        comma = true;
        out << "{\"reason\":" << variant.reason << ",\"reason_name\":\"" << reasons[variant.reason] << "\",\"pipeline_id\":";
        if (variant.pipeline_id) JsonString(out, HashText(variant.pipeline_id));
        else out << "null";
        out << ",\"owner_mask\":" << variant.owner_mask << ",\"draws\":" << variant.draws
            << ",\"npc_instances\":" << variant.npc_instances << ",\"background_instances\":" << variant.background_instances
            << ",\"unknown_instances\":" << variant.unknown_instances
            << ",\"uncounted_instance_draws\":" << variant.uncounted_instance_draws
            << ",\"shader_hash_known_mask\":" << variant.shader_mask
            << ",\"vs_hash\":";
        shaderHash(variant.vs_hash, (variant.shader_mask & 1u) != 0);
        out << ",\"ps_hash\":";
        shaderHash(variant.ps_hash, (variant.shader_mask & 2u) != 0);
        out << ",\"pipeline_rejection\":";
        RendererIdPipelineJson(out, row.pipeline);
        out << ",\"rtv_write_masks\":"; writeMasks(extended.write_masks_known,extended.write_masks);
        out << '}';
    }
    out << "],\"preparation\":{\"version\":" << frame.rendererIdPreparation.version
        << ",\"unlisted_stage_draws\":" << frame.rendererIdPreparation.unlisted_stage_draws
        << ",\"state_ready_value\":" << RG_RENDERER_ID_SKIP_COUNT << ",\"request_origin_codes\":[\"none\",\"creation\",\"hair\",\"gbuffer\",\"capture\"]"
        << ",\"prewarm_result_codes\":[\"none\",\"accepted\",\"lock_busy\",\"frame_limit\",\"queue_limit\",\"cache_limit\",\"failed\",\"backlog_limit\"],\"rows\":[";
    comma = false;
    const auto numberOrNull=[&out](uint64_t value){if (value) out << value; else out << "null";};
    for (const auto& extended : frame.rendererIdPreparationRows) {
        const auto& row=extended.legacy;
        if (comma) out << ',';
        comma = true;
        out << "{\"pipeline_id\":"; JsonString(out,HashText(row.pipeline_id));
        out << ",\"vs_hash\":"; shaderHash(row.vs_hash,(row.shader_mask&1u)!=0);
        out << ",\"ps_hash\":"; shaderHash(row.ps_hash,(row.shader_mask&2u)!=0);
        out << ",\"created_frame\":"; numberOrNull(row.created_frame);
        out << ",\"first_observed_frame\":"; numberOrNull(row.first_observed_frame);
        out << ",\"last_observed_frame\":"; numberOrNull(row.last_observed_frame);
        out << ",\"request_frame\":"; numberOrNull(row.request_frame);
        out << ",\"request_origin\":" << row.request_origin << ",\"prewarm_result\":" << row.prewarm_result
            << ",\"prewarm_attempts\":" << row.prewarm_attempts << ",\"last_prewarm_frame\":"; numberOrNull(row.last_prewarm_frame);
        out << ",\"last_prewarm_origin\":" << row.last_prewarm_origin << ",\"creation_eligible\":" << (row.creation_eligible?"true":"false")
            << ",\"creation_backlog_recorded\":" << (row.creation_backlog_recorded?"true":"false") << ",\"prewarm_result_counts\":[";
        for (size_t i=0;i<RG_ID_PREWARM_RESULT_COUNT;++i) { if(i)out<<','; out<<row.prewarm_results[i]; }
        out << "],\"queue_depth_at_request\":" << row.queue_depth_at_request << ",\"queued_ms\":"; numberOrNull(row.queued_ms);
        out << ",\"compile_started_ms\":"; numberOrNull(row.compile_started_ms);
        out << ",\"compile_finished_ms\":"; numberOrNull(row.compile_finished_ms);
        out << ",\"evictions\":" << row.evictions
            << ",\"promotions\":" << row.promotions << ",\"first_state\":" << row.first_state << ",\"last_state\":" << row.last_state
            << ",\"shader_feature_bits\":" << row.shader_features
            << ",\"stage_draws\":" << row.stage_draws << ",\"ready_draws\":" << row.ready_draws
            << ",\"staged_draws\":" << row.staged_draws << ",\"tagged_draws\":" << row.tagged_draws
            << ",\"rtv_write_masks\":"; writeMasks(extended.write_masks_known,extended.write_masks);
        out << '}';
    }
    const auto& transparent=frame.rendererIdTransparent;
    constexpr std::array graphStates{"unavailable","observed","failed"};
    out << "]},\"transparent_equipment\":{\"version\":" << transparent.legacy.version
        << ",\"coverage_policy\":\"visible_glass_geometry_belongs_to_npc; separate_depth_proof_required\""
        << ",\"scope\":\"owned_NPC_ranges_in_transparent_or_distortion_groups; material_not_classified\""
        << ",\"mask_composition_verified\":" << (frame.transparentNativePixels?"true":"false")
        << ",\"composition_verification_scope\":\"accepted_pixels_only; see_transparent_mask_composition\",\"graph_status\":";
    JsonString(out,graphStates[transparent.graph_status]);
    out << ",\"transparent_graph_nodes\":" << transparent.transparent_nodes << ",\"distortion_graph_nodes\":" << transparent.distortion_nodes
        << ",\"unlisted_ranges\":" << transparent.legacy.unlisted_ranges << ",\"ranges\":[";
    comma=false;
    for (const auto& extended : frame.rendererIdTransparentRows) {
        const auto& row=extended.legacy;
        if (comma) out << ',';
        comma=true;
        out << "{\"draw_id\":" << row.draw_id << ",\"mesh_hash\":" << row.mesh_hash
            << ",\"npc_label\":" << row.npc_label << ",\"instances\":" << row.instances
            << ",\"pass\":\"" << (row.pass==RG_ID_GLASS_DISTORTION?"distortion":"transparent") << '"'
            << ",\"submission_rank\":" << row.submission_rank << ",\"native_copy_order\":";
        if (row.before_native_copy) JsonString(out,row.before_native_copy==1?"before":"same_rank_or_after"); else out << "null";
        out << ",\"pso_known\":" << (row.pso_known?"true":"false") << ",\"vs_hash\":";
        shaderHash(row.vs_hash,(row.shader_mask&1u)!=0);
        out << ",\"ps_hash\":"; shaderHash(row.ps_hash,(row.shader_mask&2u)!=0);
        out << ",\"depth_enabled\":"; if(row.pso_known)out<<(extended.depth_enabled?"true":"false");else out<<"null";
        out << ",\"depth_write_mask\":"; if (row.pso_known) out << row.depth_write_mask; else out << "null";
        out << ",\"depth_func\":"; if (row.pso_known) out << row.depth_func; else out << "null";
        out << ",\"blend_enabled\":"; if (row.pso_known) out << (row.blend_enabled?"true":"false"); else out << "null";
        out << ",\"depth_resource_id\":"; if (row.depth_resource_id) out << row.depth_resource_id; else out << "null";
        out << ",\"depth_format\":"; numberOrNull(row.depth_format);
        out << ",\"depth_width\":"; numberOrNull(row.depth_width);
        out << ",\"depth_height\":"; numberOrNull(row.depth_height);
        out << ",\"depth_view_flags\":"; if (row.depth_resource_id) out << row.depth_view_flags; else out << "null";
        out << ",\"depth_mip\":"; if(row.depth_resource_id && extended.depth_mip!=UINT32_MAX)out<<extended.depth_mip;else out<<"null";
        out << ",\"depth_first_slice\":"; if(row.depth_resource_id && extended.depth_first_slice!=UINT32_MAX)out<<extended.depth_first_slice;else out<<"null";
        out << ",\"depth_slices\":"; if(row.depth_resource_id && extended.depth_slices!=UINT32_MAX)out<<extended.depth_slices;else out<<"null";
        out << ",\"depth_samples\":"; if(row.depth_resource_id && extended.depth_samples)out<<extended.depth_samples;else out<<"null";
        out << ",\"depth_dimension\":"; if(row.depth_resource_id && extended.depth_dimension)out<<extended.depth_dimension;else out<<"null";
        out << ",\"recording_generation\":"; numberOrNull(row.recording_generation);
        out << ",\"depth_state\":";
        if (row.depth_state_known) out << row.depth_state; else out << "null";
        constexpr std::array depthReasons{"unknown","observed","no_pso","no_binding","no_live_view","subresource_unverified","state_unverified"};
        out << ",\"depth_state_reason\":";JsonString(out,depthReasons[extended.depth_state_reason]);
        out << ",\"draw_kind\":" << extended.draw_kind << ",\"draw_flags\":" << extended.draw_flags
            << ",\"owner_flags\":" << extended.owner_flags << ",\"first_instance\":" << extended.first_instance;
        out << ",\"binding_kind\":"; numberOrNull(row.binding_kind);
        out << ",\"rtv_count\":"; if(row.binding_kind)out<<row.rtv_count;else out<<"null";
        out << ",\"known_rtv_mask\":"; if(row.binding_kind)out<<row.known_rtv_mask;else out<<"null";
        out << ",\"rtv_write_masks\":";writeMasks(extended.write_masks_known,extended.write_masks);
        out << '}';
    }
    out << "]}}";
}

void SrvRegistryJson(std::ostream& out,const cvdc::CapturedFrame& frame)
{
    out << "{\"version\":" << RG_SRV_REGISTRY_DIAGNOSTIC_V2_VERSION
        << ",\"available\":" << (frame.srvRegistryResult?"false":"true")
        << ",\"result\":" << frame.srvRegistryResult
        << ",\"counter_scope\":\"host_session_totals_at_readback\"";
    if (!frame.srvRegistryResult) {
        const auto& v=frame.srvRegistry;
        const auto& s=v.legacy;
        out << ",\"engine_layout_verified\":" << (s.engine_layout_verified?"true":"false")
            << ",\"registration_origin_codes\":[\"create_descriptor_heap\",\"engine_pool\",\"bound_heap\"]";
        const auto array=[&](const char* name,const auto& values) {
            out << ",\"" << name << "\":[";
            bool first=true;
            for (const auto value:values) { if (!first) out << ',';first=false;out << value; }
            out << ']';
        };
        array("registration_attempts",s.registration_attempts);
        array("heaps_registered",s.heaps_registered);
        array("existing_heaps",s.existing_heaps);
        out << ",\"engine_pool_codes\":[\"cpu\",\"shader_visible\"]"
            << ",\"engine_pool_status_codes\":[\"not_attempted\",\"layout_unverified\",\"init_not_ready\",\"device_unavailable\",\"heap_unavailable\",\"heap_interface\",\"description_mismatch\",\"ready\",\"registry_limit\",\"identity_failed\",\"device_unknown\",\"heap_unknown\"]";
        array("engine_pool_status",s.engine_pool_status);
        out << ",\"registration_invalid\":" << s.registration_invalid
            << ",\"registration_device_unknown\":" << s.registration_device_unknown
            << ",\"registration_owner_mismatch\":" << s.registration_owner_mismatch
            << ",\"registration_identity_failed\":" << s.registration_identity_failed
            << ",\"registration_overlap\":" << s.registration_overlap
            << ",\"registration_heap_limit\":" << s.registration_heap_limit
            << ",\"registration_slot_limit\":" << s.registration_slot_limit
            << ",\"registration_observer_failed\":" << s.registration_observer_failed
            << ",\"registration_allocation_failed\":" << s.registration_allocation_failed
            << ",\"heaps_retired\":" << s.heaps_retired << ",\"slots_recovered\":" << s.slots_recovered
            << ",\"cpu_heaps\":" << s.cpu_heaps << ",\"visible_heaps\":" << s.visible_heaps
            << ",\"cpu_slots\":" << s.cpu_slots << ",\"visible_slots\":" << s.visible_slots
            << ",\"noise_views\":" << s.noise_views << ",\"material_views\":" << s.material_views
            << ",\"depth_views\":" << v.depth_views << ",\"depth_view_limit\":" << v.depth_view_limit
            << ",\"depth_view_limit_hits\":" << v.depth_view_limit_hits
            << ",\"srv_writes\":" << s.srv_writes << ",\"untracked_srv_writes\":" << s.untracked_srv_writes
            << ",\"srv_writes_ready\":" << s.srv_writes_ready
            << ",\"invalidating_writes\":" << s.invalidating_writes << ",\"untracked_invalidations\":" << s.untracked_invalidations
            << ",\"copied_slots\":" << s.copied_slots << ",\"copy_sources_unknown\":" << s.copy_sources_unknown
            << ",\"copy_destinations_unknown\":" << s.copy_destinations_unknown << ",\"copied_slots_ready\":" << s.copied_slots_ready
            << ",\"copy_device_unknown\":" << s.copy_device_unknown;
        array("copy_source_status",s.copy_source_status);
        array("lookup_status",s.lookup_status);
        out << ",\"overlapping_range_pairs\":" << v.overlapping_range_pairs
            << ",\"disjoint_slot_pairs\":" << v.disjoint_slot_pairs << ",\"shared_slot_pairs\":" << v.shared_slot_pairs
            << ",\"shared_slots\":" << v.shared_slots << ",\"overlap_invalidated_slots\":" << v.overlap_invalidated_slots
            << ",\"ambiguous_writes\":" << v.ambiguous_writes << ",\"ambiguous_copy_sources\":" << v.ambiguous_copy_sources
            << ",\"ambiguous_copy_destinations\":" << v.ambiguous_copy_destinations
            << ",\"ambiguous_unbound_lookups\":" << v.ambiguous_unbound_lookups
            << ",\"heap_identity_changes\":" << v.heap_identity_changes << ",\"stride_mismatches\":" << v.stride_mismatches
            << ",\"untrackable_overlaps\":" << v.untrackable_overlaps
            << ",\"late_conflict_records_invalidated\":" << v.late_conflict_records_invalidated
            << ",\"provenance_history_limited\":" << v.provenance_history_limited
            << ",\"heap_marker_aliases\":" << v.heap_marker_aliases
            << ",\"verified_write_destinations\":" << v.verified_write_destinations
            << ",\"verified_copy_destinations\":" << v.verified_copy_destinations
            << ",\"provenance_epoch\":" << v.provenance_epoch
            << ",\"provenance_incomplete\":" << (v.provenance_incomplete?"true":"false")
            << ",\"dropped_overlap_pairs\":" << v.dropped_pairs << ",\"overlap_pairs\":[";
        for (uint32_t i=0;i<v.pair_count;++i) {
            if (i) out << ',';
            const auto& p=v.pairs[i];
            out << "{\"existing_heap_id\":" << p.existing_heap_id << ",\"new_heap_id\":" << p.new_heap_id
                << ",\"relative_start_distance\":" << p.relative_start_distance << ",\"interval_overlap_bytes\":" << p.interval_overlap_bytes
                << ",\"shared_slots\":" << p.shared_slots << ",\"existing_slots\":" << p.existing_slots << ",\"new_slots\":" << p.new_slots
                << ",\"stride\":" << p.stride << ",\"existing_residue\":" << p.existing_residue << ",\"new_residue\":" << p.new_residue
                << ",\"existing_visible\":" << (p.existing_visible?"true":"false") << ",\"new_visible\":" << (p.new_visible?"true":"false")
                << ",\"new_starts_after_existing\":" << (p.new_starts_after_existing?"true":"false") << '}';
        }
        out << ']';
    }
    out << '}';
}

void CoverageVrsMapsJson(std::ostream& out,const cvdc::CapturedFrame& frame)
{
    const auto& info=frame.coverageVrsMaps;
    out << "{\"version\":" << info.version << ",\"available\":"
        << (info.version==RG_COVERAGE_VRS_MAP_VERSION?"true":"false")
        << ",\"frame\":" << info.frame << ",\"row_count\":" << info.row_count
        << ",\"status_codes\":[\"not_attempted\",\"no_image\",\"binding_unknown\",\"state_unknown\",\"state_mismatch\","
           "\"unsafe_context\",\"unsupported_image\",\"budget\",\"recording\",\"completed\",\"fence_pending\","
           "\"marker_failed\",\"readback_failed\",\"invalid_rate\",\"draw_unmatched\",\"alias_unknown\"]"
        << ",\"encoding\":\"D3D12_SHADING_RATE: R8_UINT tile image, row major\""
        << ",\"effective_rate_verified\":false,\"maps\":[";
    for (size_t i=0;i<frame.coverageVrsMapEvidence.size();++i) {
        const auto& proof=frame.coverageVrsMapEvidence[i];
        if (i) out << ',';
        out << "{\"index\":" << i << ",\"draw_id\":";
        if (proof.draw_id) out << proof.draw_id; else out << "null";
        out << ",\"recording_generation\":" << proof.recording_generation
            << ",\"image_setter_id\":" << proof.image_resource_id
            << ",\"status\":" << proof.status << ",\"pass\":" << proof.pass
            << ",\"submission_rank\":" << proof.submission_rank << ",\"member_order\":" << proof.member_order
            << ",\"view\":" << proof.view << ",\"tile_size\":" << proof.tile_size
            << ",\"width\":" << proof.width << ",\"height\":" << proof.height
            << ",\"viewport_width\":" << proof.viewport_width << ",\"viewport_height\":" << proof.viewport_height
            << ",\"source_state\":" << proof.source_state << ",\"state_source\":" << proof.state_source
            << ",\"native_state_proof\":";
        const auto& state=proof.state_proof;
        if (proof.state_source==2) {
            out << "{\"proof_id\":" << state.proof_id << ",\"recording_generation\":" << state.recording_generation
                << ",\"status\":" << state.status << ",\"state_source\":" << state.state_source
                << ",\"anchor_source\":" << state.anchor_source << ",\"reason\":" << state.reason << ",\"reason_name\":";
            JsonString(out,DepthStateReason(state.reason));
            out << ",\"local_state\":" << state.local_state << ",\"first_state\":" << state.first_state
                << ",\"resolved_state\":" << state.resolved_state << ",\"resolution_edges\":" << state.resolution_edges
                << ",\"submission_verified\":" << (state.submission_verified?"true":"false") << '}';
        } else out << "null";
        out << ",\"bytes\":" << proof.bytes << ",\"rates_row_major\":";
        if (proof.status==RG_VRS_MAP_COMPLETED) {
            out << '[';
            for (uint32_t j=0;j<proof.bytes;++j) {
                if (j) out << ',';
                out << unsigned(proof.rates[j]);
            }
            out << ']';
        } else out << "null";
        out << '}';
    }
    out << "]}";
}

void CoverageDiagnosticsJson(std::ostream& out,const cvdc::CapturedFrame& frame)
{
    const auto& info=frame.coverageInfo;
    out << "{\"version\":" << RG_COVERAGE_DIAGNOSTIC_V2_VERSION << ",\"available\":" << (frame.coverageResult?"false":"true")
        << ",\"result\":" << frame.coverageResult << ",\"frame\":" << info.frame << ",\"graph_status\":" << info.graph_status
        << ",\"unlisted_ranges\":" << info.unlisted_ranges << ",\"dither_overflow\":" << info.dither_overflow
        << ",\"geometry_only_ranges\":" << info.reserved
        << ",\"vrs_version\":" << frame.coverageVrs.version
        << ",\"vrs_status_codes\":[\"hook_unavailable\",\"binding_unknown\",\"state_partial\",\"no_image\",\"image_unread\",\"image_identity_unknown\"]"
        << ",\"transparent_mask_status\":";
    JsonString(out,frame.transparentStatus);
    out
        << ",\"pass_codes\":[\"none\",\"depth_prepass\",\"gbuffer\",\"post_gbuffer\",\"transparent\",\"distortion\",\"deferred_decals\",\"hair_opaque\"]"
        << ",\"depth_flow_codes\":[\"not_attempted\",\"holder_matched\",\"observation_unavailable\",\"no_active_match\",\"ambiguous\",\"limit\",\"unstable\"]"
        << ",\"depth_flow_reason_codes\":[\"verified\",\"not_armed\",\"context\",\"list_generation\",\"om_callsite\",\"unwind\",\"native_node_flags\",\"native_descriptor\",\"no_active_use\",\"request_rejected_or_unstable\",\"holder_unavailable\",\"holder_kind_or_native_id\",\"live_view_identity\",\"changed_or_expired_use\",\"overflow\",\"binding_unavailable\",\"descriptor_revision\",\"live_view_unknown\",\"image_callsite_unverified\",\"missing_audited_main_depth_begin\"]"
        << ",\"blended_analysis_codes\":[\"not_requested\",\"qualified_read_only_material\",\"pending\",\"queue_limit\",\"source_limit\",\"unsupported\",\"failed\"]"
        << ",\"material_class_codes\":[\"none\",\"gbuffer_blend\",\"decal_depth_bias\",\"decal_emissive\",\"hair_basecolor\",\"hair_solid\",\"glass\",\"premultiplied\",\"source_alpha\"]"
        << ",\"material_binding_status_codes\":[\"not_attempted\",\"table_unknown\",\"view_unknown\",\"observed\",\"copy_unverified\"]"
        << ",\"material_descriptor_status_codes\":[\"ready\",\"device_unknown\",\"heap_unknown\",\"slot_unobserved\",\"view_rejected\",\"copy_source_unknown\",\"resource_dead\",\"registry_limit\",\"identity_failed\"]"
        << ",\"material_flow_codes\":[\"not_attempted\",\"matched\",\"unavailable\",\"different\"]"
        << ",\"static_material_read_registers\":[8,10,33,74,67]"
        << ",\"material_probe_status_codes\":[\"not_attempted\",\"before_recorded\",\"both_recorded\",\"completed\",\"budget\",\"invalid_request\",\"binding_unknown\",\"descriptor_changed\",\"state_unknown\",\"unsupported_view\",\"readback_failed\",\"marker_failed\",\"fence_pending\"]"
        << ",\"material_probe_depth_status_codes\":[\"no_depth\",\"descriptor_unknown\",\"state_unknown\",\"read_only_observed\",\"other_observed_state\"]"
        << ",\"depth_roi_status_codes\":[\"not_requested\",\"before_recorded\",\"both_recorded\",\"completed\",\"budget\",\"binding_unknown\",\"descriptor_changed\",\"state_unknown\",\"unsupported_view\",\"restore_unknown\",\"readback_failed\",\"marker_failed\",\"fence_pending\"]"
        << ",\"delta_final_owner_codes\":[\"same_label\",\"zero\",\"uncertain\",\"other_label\"]"
        << ",\"material_probe_scope\":\"bounded_roi_actual_draw_delta_no_final_coverage_claim\""
        << ",\"dither_status_codes\":[\"not_audited\",\"preflight_failed\",\"allocation_unavailable\",\"recorded\",\"completed\",\"marker_failed\"]"
        << ",\"dither_noise_status_codes\":[\"no_table\",\"no_view\",\"state_unknown\",\"unsupported\",\"recorded\",\"completed\",\"descriptor_changed\",\"marker_failed\",\"device_unknown\",\"heap_unknown\",\"slot_unobserved\",\"view_rejected\",\"copy_source_unknown\",\"resource_dead\",\"registry_limit\",\"identity_failed\"]"
        << ",\"dither_state_version\":" << frame.ditherStateInfo.version
        << ",\"dither_state_status_codes\":[\"not_attempted\",\"explicit\",\"history_invalid\",\"wildcard_alias\",\"resource_untracked\","
           "\"resource_alias\",\"split_unknown\",\"range_invalid\",\"slice_unknown\",\"read_flags_missing\","
           "\"flags_incompatible\",\"format_load_unsupported\",\"deferred_pending\",\"deferred_verified\",\"deferred_rejected\",\"provenance_revoked\",\"upload_verified\",\"upload_rejected\"]"
        << ",\"dither_upload_version\":" << frame.ditherUploadInfo.version
        << ",\"dither_upload_status_codes\":[\"not_attempted\",\"unavailable\",\"recording\",\"submitted\",\"verified\",\"revoked\"]"
        << ",\"dither_upload_reason_codes\":[\"none\",\"observer_unavailable\",\"creation_unobserved\",\"generation_mismatch\",\"copy_unobserved\",\"incomplete\",\"invalid_footprint\",\"recording_changed\",\"submission_unverified\",\"fence_pending\",\"marker_mismatch\",\"written_after\",\"unsupported_view\",\"source_changed\",\"budget\",\"native_path_unverified\",\"hooks_incomplete\",\"duplicate_submission\",\"fence_failed\",\"reference_mismatch\",\"alias_or_discard\",\"device_unverified\"]"
        << ",\"replay_status_codes\":[\"not_attempted\",\"recorded\",\"skipped\",\"geometry_only\"]"
        << ",\"geometry_scene_status_codes\":[\"not_attempted\",\"matched\",\"unavailable\",\"different\"]"
        << ",\"srv_registry\":";
    SrvRegistryJson(out,frame);
    out << ",\"vrs_maps\":";
    CoverageVrsMapsJson(out,frame);
    out << ",\"raw_renderer_id_status\":";
    JsonString(out,frame.rendererIdRawImage.pixels.empty()?(frame.rendererIdRawBudgetOmitted?"image_budget":
        frame.executed.maskDetails && frame.executed.rendererIdRequested?"unavailable":"not_requested"):"saved");
    out << ",\"raw_renderer_id_file\":";
    if(frame.rendererIdRawImage.pixels.empty())out<<"null";else JsonString(out,"pre_dlss/npc_renderer_id_raw.dds");
    out << ",\"raw_renderer_id_encoding\":";
    JsonString(out,frame.rendererIdOwnerRaw?
        "R32G32_UINT: dataset label or high-bit background owner tag (bit30=excluded body), depth_float32_bits_before_resolve":
        "R32G32_UINT: label, depth_float32_bits_before_resolve");
    out << ",\"raw_background_tags\":{\"version\":" << RG_RENDERER_ID_OWNER_RAW_VERSION
        << ",\"available\":" << (frame.rendererIdOwnerRaw&&frame.excludedCrowdEvidenceAvailable?"true":"false")
        << ",\"tag_bit\":" << RG_RENDERER_ID_BACKGROUND_TAG_BIT
        << ",\"excluded_body_bit\":" << RG_RENDERER_ID_EXCLUDED_BODY_TAG_BIT
        << ",\"registry_id_mask\":" << RG_RENDERER_ID_OWNER_TAG_ID_MASK
        << ",\"dictionary_available\":" << (frame.instances.backgroundOwners.available?"true":"false")
        << ",\"histogram_truncated\":" << (frame.backgroundTagHistogramTruncated?"true":"false")
        << ",\"tags\":[";
    for (size_t i=0;i<frame.backgroundTagPixels.size();++i) {
        const auto& tag=frame.backgroundTagPixels[i];
        const uint64_t id=tag.tag&RG_RENDERER_ID_OWNER_TAG_ID_MASK;
        const auto& owners=frame.instances.backgroundOwners.owners;
        const auto found=std::lower_bound(owners.begin(),owners.end(),id,
            [](const auto& owner,uint64_t value){return owner.id<value;});
        const bool mapped=frame.instances.backgroundOwners.available && found!=owners.end() &&
            found->id==id && found->kind==RG_ENTITY_KIND_NON_NPC;
        const auto& bodies=frame.instances.backgroundOwners.crowdComponents;
        const auto body=std::lower_bound(bodies.begin(),bodies.end(),id,
            [](const auto& owner,uint64_t value){return owner.id<value;});
        const bool excluded=(tag.tag&RG_RENDERER_ID_EXCLUDED_BODY_TAG_BIT)!=0;
        const bool bodyMapped=excluded && body!=bodies.end() && body->id==id;
        if (i) out << ',';
        out << "{\"tag\":" << tag.tag << ",\"registry_id\":" << id
            << ",\"identity_mapped\":" << (mapped?"true":"false")
            << ",\"excluded_body\":" << (excluded?"true":"false")
            << ",\"excluded_crowd\":" << (bodyMapped && body->kind==cvdc::ExcludedBodyKind::InstancedCrowd?"true":"false")
            << ",\"excluded_body_kind\":";
        if (bodyMapped) JsonString(out,body->kind==cvdc::ExcludedBodyKind::PreparedBody?"prepared_body":"instanced_crowd");
        else out << "null";
        out << ",\"pixels\":" << tag.pixels << ",\"scene_depth_bit_matches\":" << tag.sceneDepthBitMatches
            << ",\"positive_scene_depth_bit_matches\":" << tag.positiveDepthBitMatches << '}';
    }
    out << "]},\"rows\":[";
    const auto maybeNumber=[&out](uint64_t number,bool known){if(known)out<<number;else out<<"null";};
    const auto shaderHash=[&out](std::span<const uint8_t> bytes,bool known) {
        if(!known){out<<"null";return;}
        constexpr char hex[]="0123456789abcdef";
        out<<'"';for(const auto byte:bytes)out<<hex[byte>>4]<<hex[byte&15];out<<'"';
    };
    const auto face=[&out](const rg_renderer_id_stencil_face& value) {
        out << "{\"func\":" << value.comparison << ",\"fail_op\":" << value.fail_op
            << ",\"depth_fail_op\":" << value.depth_fail_op << ",\"pass_op\":" << value.pass_op << '}';
    };
    const auto previous=[&out,&maybeNumber](const rg_depth_state_proof& value) {
        if(!value.proof_id && !value.status){out<<"null";return;}
        out << "{\"proof_id\":";maybeNumber(value.proof_id,value.proof_id!=0);
        out << ",\"recording_generation\":" << value.recording_generation
            << ",\"status\":" << value.status << ",\"reason\":" << value.reason << ",\"reason_name\":";
        JsonString(out,DepthStateReason(value.reason));
        out << ",\"state_source\":" << value.state_source << ",\"local_state\":" << value.local_state
            << ",\"first_state\":" << value.first_state << ",\"resolved_state\":" << value.resolved_state
            << ",\"anchor_source\":" << value.anchor_source << ",\"resolution_edges\":" << value.resolution_edges
            << ",\"submission_verified\":" << (value.submission_verified?"true":"false") << '}';
    };
    bool comma=false;
    for (size_t coverageIndex=0;coverageIndex<frame.coverageRows.size();++coverageIndex) {
        const auto& full=frame.coverageRows[coverageIndex];
        const auto& row=full.legacy;
        const auto& vrs=frame.coverageVrsRows[coverageIndex];
        const auto& vrsMap=frame.coverageVrsMapLinks[coverageIndex];
        if(comma)out<<',';comma=true;
        out << "{\"draw_id\":" << row.draw_id << ",\"mesh_hash\":" << row.mesh_hash
            << ",\"npc_label\":" << row.npc_label << ",\"first_instance\":" << row.first_instance << ",\"instances\":" << row.instances
            << ",\"pass\":" << row.pass << ",\"submission_rank\":" << row.submission_rank << ",\"member_order\":" << full.member_order
            << ",\"draw_instances\":" << full.draw_instances << ",\"draw_start_instance\":" << full.draw_start_instance
            << ",\"mapped_instances\":" << full.mapped_instances << ",\"source_range_count\":" << full.source_range_count
            << ",\"full_draw_single_owner\":" << (full.full_draw_single_owner?"true":"false") << ",\"recording_generation\":";
        maybeNumber(row.recording_generation,row.recording_generation!=0);
        out << ",\"vrs\":{\"status\":" << vrs.status << ",\"base_rate\":";
        maybeNumber(vrs.base_rate,(vrs.flags&RG_VRS_RATE_KNOWN)!=0);
        out << ",\"combiners\":";
        if(vrs.flags&RG_VRS_COMBINERS_KNOWN)out<<'['<<vrs.combiners[0]<<','<<vrs.combiners[1]<<']';else out<<"null";
        out << ",\"image_present\":";
        if(vrs.flags&RG_VRS_IMAGE_KNOWN)out<<((vrs.flags&RG_VRS_IMAGE_PRESENT)?"true":"false");else out<<"null";
        out << ",\"image_setter_id\":";maybeNumber(vrs.image_resource_id,vrs.image_resource_id!=0);
        out << ",\"map_status\":" << vrsMap.status << ",\"map_index\":";
        maybeNumber(vrsMap.evidence_index,vrsMap.evidence_index!=UINT32_MAX);
        out << ",\"effective_rate_verified\":false}";
        out << ",\"draw_kind\":" << row.draw_kind << ",\"draw_flags\":" << row.draw_flags << ",\"owner_flags\":" << row.owner_flags
            << ",\"pso_known\":" << (row.pso_known?"true":"false") << ",\"vs_hash\":";
        shaderHash(row.vs_hash,(row.shader_mask&1u)!=0);out<<",\"ps_hash\":";shaderHash(row.ps_hash,(row.shader_mask&2u)!=0);
        out << ",\"depth_resource_id\":";maybeNumber(row.depth_resource_id,row.depth_resource_id!=0);
        out << ",\"depth_format\":";maybeNumber(row.depth_format,row.depth_resource_id!=0);
        out << ",\"depth_view_flags\":";maybeNumber(row.depth_view_flags,row.depth_resource_id!=0);
        out << ",\"depth_width\":";maybeNumber(row.depth_width,row.depth_resource_id!=0);
        out << ",\"depth_height\":";maybeNumber(row.depth_height,row.depth_resource_id!=0);
        out << ",\"depth_dimension\":";maybeNumber(row.depth_dimension,row.depth_resource_id!=0);
        out << ",\"depth_mip\":";maybeNumber(row.depth_mip,row.depth_resource_id!=0 && row.depth_mip!=UINT32_MAX);
        out << ",\"depth_first_slice\":";maybeNumber(row.depth_first_slice,row.depth_resource_id!=0 && row.depth_first_slice!=UINT32_MAX);
        out << ",\"depth_slices\":";maybeNumber(row.depth_slices,row.depth_resource_id!=0 && row.depth_slices!=UINT32_MAX);
        out << ",\"depth_samples\":";maybeNumber(row.depth_samples,row.depth_resource_id!=0);
        out << ",\"depth_state\":";maybeNumber(row.depth_state,row.depth_state_known!=0);
        out << ",\"depth_state_reason\":" << row.depth_state_reason << ",\"binding_kind\":" << row.binding_kind;
        out << ",\"bound_target_count\":" << row.bound_target_count << ",\"known_target_mask\":" << row.known_target_mask
            << ",\"color_resource_ids\":[";
        for (uint32_t t=0;t<row.bound_target_count;++t) {if(t)out<<',';maybeNumber(row.color_resource_ids[t],row.color_resource_ids[t]!=0);}
        out << "],\"color_formats\":[";
        for (uint32_t t=0;t<row.bound_target_count;++t) {if(t)out<<',';maybeNumber(row.color_formats[t],row.color_resource_ids[t]!=0);}
        out << "],\"pso\":";
        if(!row.pso_known)out<<"null";
        else {
            out << "{\"depth_enabled\":" << row.state.depth_enabled << ",\"depth_func\":" << row.state.depth_func
                << ",\"depth_write_mask\":" << row.depth_write_mask << ",\"stencil_enabled\":" << row.state.stencil_enabled
                << ",\"stencil_read_mask\":" << row.stencil_read_mask << ",\"stencil_write_mask\":" << row.stencil_write_mask
                << ",\"stencil_front\":";face(row.stencil_front);out<<",\"stencil_back\":";face(row.stencil_back);
            out << ",\"stencil_front_ref\":";maybeNumber(row.stencil_front_ref,row.stencil_ref_known!=0);
            out << ",\"stencil_back_ref\":";maybeNumber(row.stencil_back_ref,row.stencil_ref_known!=0);
            out << ",\"sample_count\":" << row.state.sample_count << ",\"sample_mask\":" << row.state.sample_mask
                << ",\"alpha_to_coverage\":" << row.alpha_to_coverage << ",\"independent_blend\":" << row.independent_blend
                << ",\"blend_factor_float32_bits\":";
            if(!row.blend_factor_known)out<<"null";
            else {out<<'[';for(size_t t=0;t<4;++t){if(t)out<<',';out<<row.blend_factor_bits[t];}out<<']';}
            out << ",\"targets\":[";
            for(uint32_t t=0;t<row.target_count;++t) {
                if(t)out<<',';const auto& value=row.blend[t];
                out << "{\"blend_enabled\":" << unsigned(value.enabled) << ",\"logic_enabled\":" << unsigned(value.logic_enabled)
                    << ",\"src\":" << unsigned(value.src) << ",\"dst\":" << unsigned(value.dst) << ",\"op\":" << unsigned(value.op)
                    << ",\"src_alpha\":" << unsigned(value.src_alpha) << ",\"dst_alpha\":" << unsigned(value.dst_alpha)
                    << ",\"op_alpha\":" << unsigned(value.op_alpha) << ",\"logic_op\":" << unsigned(value.logic_op)
                    << ",\"write_mask\":" << unsigned(value.write_mask) << '}';
            }
            out << "]}";
        }
        out << ",\"replay_status\":" << row.replay_status << ",\"replay_reason\":";
        if(row.replay_status==2)JsonString(out,MaskSkipReason(row.replay_reason));else out<<"null";
        out << ",\"replay_qualification\":";maybeNumber(row.replay_qualification,row.replay_status==1 || row.replay_status==RG_COVERAGE_REPLAY_GEOMETRY_ONLY);
        out << ",\"depth_replay_analysis\":" << full.depth_replay_analysis << ",\"geometry_recorded\":" << (full.geometry_recorded?"true":"false")
            << ",\"geometry_scene_status\":" << full.geometry_scene_status;
        out << ",\"blended_material_candidate\":" << (row.blended_material_candidate?"true":"false")
            << ",\"blended_material_analysis\":" << row.blended_material_analysis
            << ",\"blended_material_features\":" << row.blended_material_features
            << ",\"material_class\":" << full.material_class << ",\"static_material_reads_mask\":" << full.material_register_mask
            << ",\"material_bindings\":[";
        for (uint32_t t=0;t<full.material_binding_count;++t) {
            if(t)out<<',';const auto& view=full.material_bindings[t];const bool known=view.resource_id!=0;
            out << "{\"shader_register\":" << view.shader_register << ",\"status\":" << view.status
                << ",\"descriptor_status\":";maybeNumber(view.descriptor_status,view.status>=RG_COVERAGE_SRV_VIEW_UNKNOWN);
            out << ",\"resource_id\":";maybeNumber(view.resource_id,known);
            out << ",\"revision\":";maybeNumber(view.revision,known);
            out << ",\"source_revision\":";maybeNumber(view.source_revision,known && view.source_revision!=0);
            out << ",\"copy_observed\":" << (view.copy_observed?"true":"false") << ",\"format\":";maybeNumber(view.format,known);
            out << ",\"dimension\":";maybeNumber(view.dimension,known);
            out << ",\"mip\":";maybeNumber(view.mip,known);
            out << ",\"mip_count\":";maybeNumber(view.mip_count,known);
            out << ",\"first_slice\":";maybeNumber(view.first_slice,known);
            out << ",\"slices\":";maybeNumber(view.slices,known);
            out << ",\"plane\":";maybeNumber(view.plane,known);
            out << ",\"component_mapping\":";maybeNumber(view.component_mapping,known);
            out << ",\"flow_tag\":";maybeNumber(view.flow_tag,view.flow_tag!=0);
            out << ",\"flow_relation\":" << view.flow_relation << ",\"state\":";maybeNumber(view.state,view.state_known!=0);out<<'}';
        }
        out << ']'
            << ",\"dither_audited\":" << (row.dither_audited?"true":"false") << ",\"dither_evidence_index\":";
        maybeNumber(row.dither_evidence_index,row.dither_evidence_index!=UINT32_MAX);
        out << ",\"dither_noise_revision\":";maybeNumber(full.dither_noise_revision,full.dither_noise_revision!=0);
        out << ",\"dither_noise_source_revision\":";maybeNumber(full.dither_noise_source_revision,full.dither_noise_source_revision!=0);
        out << ",\"dither_noise_component_mapping\":";maybeNumber(full.dither_noise_component_mapping,full.dither_noise_revision!=0);
        out << ",\"dither_noise_copy_observed\":" << (full.dither_noise_copy_observed?"true":"false");
        out << ",\"depth_flow_status\":" << row.depth_flow_status << ",\"depth_flow_tag\":";
        maybeNumber(row.depth_flow_tag,row.depth_flow_status==1);
        out << ",\"depth_flow_proof\":";previous(row.depth_flow_proof);
        out << ",\"depth_flow_reason\":";maybeNumber(full.depth_flow_reason,row.pass==RG_COVERAGE_TRANSPARENT);
        out << ",\"depth_flow_use_count\":";maybeNumber(full.depth_flow_use_count,row.pass==RG_COVERAGE_TRANSPARENT);
        out << ",\"depth_flow_native_id\":";maybeNumber(full.depth_flow_native_id,full.depth_flow_native_id!=0);
        out << ",\"depth_flow_color_reason\":";maybeNumber(full.depth_flow_color_reason,row.pass==RG_COVERAGE_TRANSPARENT);
        out << ",\"depth_flow_color_native_id\":";maybeNumber(full.depth_flow_color_native_id,full.depth_flow_color_native_id!=0);
        out << ",\"depth_flow_color_use_count\":";maybeNumber(full.depth_flow_color_use_count,row.pass==RG_COVERAGE_TRANSPARENT);
        out << ",\"material_probe_status\":" << full.material_probe_status << ",\"material_probe_token\":";
        maybeNumber(full.material_probe_token,full.material_probe_token!=0);out<<'}';
    }
    out << "],\"dither\":[";comma=false;
    for(size_t ditherIndex=0;ditherIndex<frame.ditherEvidence.size();++ditherIndex) {
        const auto& proof=frame.ditherEvidence[ditherIndex];
        const auto& state=frame.ditherStateRows[ditherIndex];
        if(comma)out<<',';comma=true;
        out << "{\"draw_id\":" << proof.draw_id << ",\"frame\":" << proof.frame << ",\"recording_generation\":";
        maybeNumber(proof.recording_generation,proof.recording_generation!=0);
        out << ",\"status\":" << proof.status << ",\"noise_status\":";
        maybeNumber(proof.noise_status,proof.status>=RG_DITHER_RECORDED);
        out << ",\"recording_noise_resource_id\":";
        maybeNumber(proof.noise_resource_id,proof.noise_resource_id!=0);
        out << ",\"noise_format\":";maybeNumber(proof.noise_format,proof.noise_resource_id!=0);
        out << ",\"noise_first_slice\":";maybeNumber(proof.noise_first_slice,proof.noise_resource_id!=0);
        out << ",\"noise_slices\":";maybeNumber(proof.noise_slices,proof.noise_resource_id!=0);
        out << ",\"noise_mip\":";maybeNumber(proof.noise_mip,proof.noise_resource_id!=0);
        const bool completed=proof.status==RG_DITHER_COMPLETED;
        out << ",\"cb0_row30_y_bits\":";maybeNumber(proof.cb0_row30_y_bits,completed);
        out << ",\"cb7_row0_z_bits\":";maybeNumber(proof.cb7_row0_z_bits,completed);
        out << ",\"cb7_row0_w_bits\":";maybeNumber(proof.cb7_row0_w_bits,completed);
        out << ",\"relative_slice\":";maybeNumber(proof.cb0_row30_y_bits&63,completed);
        out << ",\"noise_state\":{\"status\":" << state.status << ",\"direct_reason\":" << state.direct_reason
            << ",\"required_slices\":" << state.required_slices << ",\"known_slices\":" << state.known_slices
            << ",\"compatible_slices\":" << state.compatible_slices << ",\"first_unknown_slice\":";
        maybeNumber(state.first_unknown_slice,state.first_unknown_slice!=UINT32_MAX);
        out << ",\"first_incompatible_slice\":";
        maybeNumber(state.first_incompatible_slice,state.first_incompatible_slice!=UINT32_MAX);
        out << ",\"observed_flags_or\":";maybeNumber(state.observed_flags_or,state.known_slices!=0);
        out << ",\"observed_flags_and\":";maybeNumber(state.observed_flags_and,state.known_slices!=0);
        out << ",\"resource_flags\":";maybeNumber(state.resource_flags,state.resource_id!=0);
        out << ",\"mip_levels\":";maybeNumber(state.mip_levels,state.resource_id!=0);
        out << ",\"array_size\":";maybeNumber(state.array_size,state.resource_id!=0);
        out << ",\"native_proof\":";previous(state.native_proof);out<<'}';
        out << ",\"upload_proof\":";
        if(ditherIndex<frame.ditherUploadRows.size()) {
            const auto& upload=frame.ditherUploadRows[ditherIndex];
            out << "{\"status\":" << upload.status << ",\"reason\":" << upload.reason
                << ",\"resource_id\":" << upload.resource_id << ",\"upload_generation\":" << upload.upload_generation
                << ",\"list_generation\":" << upload.list_generation << ",\"submission_id\":" << upload.submission_id
                << ",\"fence_value\":" << upload.fence_value << ",\"copied_slices\":" << upload.copied_slices
                << ",\"payload_bytes\":" << upload.payload_bytes << ",\"component_mapping\":" << upload.component_mapping << '}';
        }else out << "null";
        out << ",\"noise_float32_bits_row_major\":";
        if(!proof.noise_words)out<<"null";
        else {out<<'[';for(uint32_t i=0;i<proof.noise_words;++i){if(i)out<<',';out<<proof.noise[i];}out<<']';}
        out<<'}';
    }
    out << "],\"material_probes\":[";comma=false;
    const auto bitRows=[&](const uint64_t* bits,uint32_t height,bool completed) {
        if(!completed){out<<"null";return;}
        constexpr char hex[]="0123456789abcdef";
        out<<'[';
        for(uint32_t y=0;y<height;++y) {
            if(y)out<<',';out<<'"';
            for(int digit=15;digit>=0;--digit)out<<hex[(bits[y]>>(4*digit))&15u];
            out<<'"';
        }
        out<<']';
    };
    for (size_t pi=0;pi<frame.coverageMaterialProbes.size();++pi) {
        const auto& probe=frame.coverageMaterialProbes[pi];
        if(!probe.probe_token)continue;
        if(comma)out<<',';comma=true;
        const bool completed=probe.status==RG_COVERAGE_PROBE_COMPLETED;
        out << "{\"probe_token\":" << probe.probe_token << ",\"draw_id\":" << probe.draw_id << ",\"frame\":" << probe.frame
            << ",\"recording_generation\":" << probe.recording_generation << ",\"npc_label\":" << probe.npc_label
            << ",\"pass\":" << probe.pass << ",\"member_order\":" << probe.member_order << ",\"status\":" << probe.status
            << ",\"roi\":{\"left\":" << probe.left << ",\"top\":" << probe.top << ",\"width\":" << probe.width << ",\"height\":" << probe.height << '}'
            << ",\"target_mask\":" << probe.target_mask << ",\"depth_before_status\":" << probe.depth_before
            << ",\"depth_after_status\":" << probe.depth_after << ",\"depth_before_state\":";
        maybeNumber(probe.depth_before_state,probe.depth_before>=3);
        out<<",\"depth_after_state\":";maybeNumber(probe.depth_after_state,probe.depth_after>=3);
        out<<",\"changed_union_pixels\":";maybeNumber(probe.changed_union_pixels,completed);
        out<<",\"changed_union_rows_hex\":";bitRows(probe.changed_union_rows,probe.height,completed);
        out<<",\"target0_finite_rgb_delta_rows_hex\":";bitRows(probe.target0_finite_rgb_delta_rows,probe.height,completed && probe.targets[0].format==DXGI_FORMAT_R16G16B16A16_FLOAT);
        out<<",\"targets\":[";bool targetComma=false;
        for(uint32_t t=0;t<8;++t) {
            if(!(probe.target_mask&(1u<<t)))continue;
            if(targetComma)out<<',';targetComma=true;
            const auto& target=probe.targets[t];
            out<<"{\"slot\":"<<t<<",\"resource_id\":"<<target.resource_id<<",\"revision\":"<<target.revision
                <<",\"format\":"<<target.format<<",\"bytes_per_pixel\":"<<target.bytes_per_pixel<<",\"compared_pixels\":";
            maybeNumber(target.compared_pixels,completed);
            out<<",\"bitwise_changed_pixels\":";maybeNumber(target.bitwise_changed_pixels,completed);
            const bool half=completed && target.format==DXGI_FORMAT_R16G16B16A16_FLOAT;
            out<<",\"finite_half_rgb_pixels\":";maybeNumber(target.finite_half_rgb_pixels,half);
            out<<",\"finite_half_rgb_changed_pixels\":";maybeNumber(target.finite_half_rgb_changed_pixels,half);
            out<<",\"nonfinite_half_rgb_pixels\":";maybeNumber(target.nonfinite_half_rgb_pixels,half);out<<'}';
        }
        out<<']';
        const bool depthComplete=probe.depth_roi_status==RG_COVERAGE_DEPTH_ROI_COMPLETED;
        out<<",\"depth_roi_status\":"<<probe.depth_roi_status<<",\"depth_roi_resource_id\":";
        maybeNumber(probe.depth_roi_resource_id,probe.depth_roi_resource_id!=0);
        out<<",\"depth_roi_revision\":";maybeNumber(probe.depth_roi_revision,probe.depth_roi_revision!=0);
        out<<",\"depth_roi_compared_pixels\":";maybeNumber(probe.depth_roi_compared_pixels,depthComplete);
        out<<",\"depth_roi_changed_pixels\":";maybeNumber(probe.depth_roi_changed_pixels,depthComplete);
        out<<",\"depth_roi_changed_rows_hex\":";bitRows(probe.depth_roi_changed_rows,probe.height,depthComplete);
        const auto depthWords=[&](const uint32_t* words) {
            if(!depthComplete){out<<"null";return;}
            out<<'[';
            for(uint32_t y=0;y<probe.height;++y)for(uint32_t x=0;x<probe.width;++x) {
                if(x||y)out<<',';
                out<<words[y*RG_COVERAGE_MATERIAL_PROBE_EXTENT+x];
            }
            out<<']';
        };
        out<<",\"depth_roi_encoding\":\"float32_bits_compact_row_major\",\"depth_pre_bits\":";depthWords(probe.depth_pre_bits);
        out<<",\"depth_post_bits\":";depthWords(probe.depth_post_bits);
        const auto& comparison=frame.coverageMaterialComparisons[pi];
        const auto ownerCounts=[&](const std::array<uint32_t,4>& counts,bool evaluated) {
            if(!evaluated){out<<"null";return;}
            out<<'[';for(size_t i=0;i<counts.size();++i){if(i)out<<',';out<<counts[i];}out<<']';
        };
        out<<",\"comparison\":{\"delta_kind\":\""<<(probe.pass==RG_COVERAGE_TRANSPARENT?"finite_rgb":"material_bitwise")<<"\",\"delta_pixels\":";
        maybeNumber(comparison.deltaPixels,completed);
        out<<",\"replay_delta_owner_counts\":";ownerCounts(comparison.replayDeltaLabels,comparison.replayEvaluated);
        out<<",\"renderer_id_delta_owner_counts\":";ownerCounts(comparison.rendererIdDeltaLabels,comparison.rendererIdEvaluated);
        out<<",\"native_depth_compared\":";maybeNumber(comparison.nativeDepthCompared,comparison.nativeDepthEvaluated);
        out<<",\"native_depth_bits_exact_pre_and_post\":";maybeNumber(comparison.nativeDepthExact,comparison.nativeDepthEvaluated);
        out<<",\"native_positive_depth_bits_exact\":";maybeNumber(comparison.nativePositiveExact,comparison.nativeDepthEvaluated);
        out<<",\"native_clear_depth_bits_exact\":";maybeNumber(comparison.nativeClearExact,comparison.nativeDepthEvaluated);
        out<<",\"delta_native_depth_bits_exact\":";maybeNumber(comparison.deltaNativeExact,comparison.nativeDepthEvaluated && completed);
        out<<",\"delta_native_positive_depth_bits_exact\":";maybeNumber(comparison.deltaNativePositiveExact,comparison.nativeDepthEvaluated && completed);
        out<<",\"delta_native_clear_depth_bits_exact\":";maybeNumber(comparison.deltaNativeClearExact,comparison.nativeDepthEvaluated && completed);
        out<<",\"post_mapped_delta_positive\":";maybeNumber(comparison.postMappedDeltaPositive,comparison.postDepthEvaluated);
        out<<",\"post_depth_agreed\":";maybeNumber(comparison.postDepthAgreed,comparison.postDepthEvaluated);out<<"}}";
    }
    out << "]}";
}

void MaskComparisonJson(std::ostream& out,const cvdc::MaskComparison& summary)
{
    out << "{\"states\":[\"zero\",\"uncertain\",\"depth_rejected\",\"positive\"],"
        "\"replay_uncertain\":\"ambiguous_owner\",\"renderer_id_uncertain\":\"unknown_owner\",\"rows_replay_columns_id\":[";
    for(size_t r=0;r<summary.pixels.size();++r) {
        if(r)out<<',';
        out<<'[';
        for(size_t c=0;c<summary.pixels[r].size();++c) { if(c)out<<','; out<<summary.pixels[r][c]; }
        out<<']';
    }
    out << "],\"same_positive_label\":" << summary.samePositiveLabel
        << ",\"conflicting_positive_labels\":" << summary.conflictingPositiveLabels << '}';
}

void TransparentCompositionJson(std::ostream& out,const cvdc::CapturedFrame& frame)
{
    const auto& info=frame.transparentMask;
    out << "{\"status\":";JsonString(out,frame.transparentStatus);
    out << ",\"native_color_status\":";JsonString(out,frame.transparentColorStatus);
    out << ",\"composition_proof_status\":";JsonString(out,frame.transparentCompositionProofStatus);
    out << ",\"composition_proof_path\":";
    if(frame.transparentCompositionProof.pixels.empty())out<<"null";else JsonString(out,"pre_dlss/npc_transparent_composition.dds");
    out << ",\"composition_proof_format\":\"R32G32B32A32_UINT: candidate_owner, verified_contributor, opaque_replay_label, opaque_id_label; last_two_defined_only_for_resolved_pixels; candidate_UINT32_MAX_marks_conflict\"";
    out << ",\"composition_proof_opaque_id_available\":" << (frame.transparentNativeCompared?"true":"false");
    out << ",\"coverage\":\"partial\",\"frame\":" << info.frame << ",\"host_version\":" << info.version
        << ",\"host_status\":" << info.status << ",\"host_reason\":" << info.reason
        << ",\"width\":" << info.width << ",\"height\":" << info.height
        << ",\"color_resource_id\":" << info.color_resource_id << ",\"host_bytes\":" << info.bytes
        << ",\"slot_capacity\":" << info.capacity << ",\"slot_count\":" << info.slot_count
        << ",\"attempted_draws\":" << info.attempted << ",\"recorded_draws\":" << info.recorded
        << ",\"budget_rejected_draws\":" << info.budget_rejections << ",\"invalid_rejected_draws\":" << info.invalid_rejections
        << ",\"completed_slots\":" << frame.transparentCompletedSlots << ",\"owner_verified_slots\":" << frame.transparentVerifiedSlots
        << ",\"composition_allowed_slots\":" << frame.transparentAllowedSlots
        << ",\"geometry_pixel_observations\":" << frame.transparentGeometryObservations
        << ",\"candidate_pixel_observations\":" << frame.transparentCandidateObservations
        << ",\"final_color_matching_observations\":" << frame.transparentColorMatches
        << ",\"conflicting_pixels\":" << frame.transparentConflictingPixels
        << ",\"native_confirmed_pixels\":" << frame.transparentNativePixels
        << ",\"native_replay_labels_changed\":" << frame.transparentReplayChanged
        << ",\"native_id_labels_changed\":" << frame.transparentIdChanged
        << ",\"post_candidates\":" << frame.transparentPostCandidates
        << ",\"post_accepted\":" << frame.transparentPostAccepted << ",\"post_depth_rejected\":" << frame.transparentPostRejected
        << ",\"post_conflicting_pixels\":" << frame.transparentPostConflictingPixels
        << ",\"post_replay_labels_changed\":" << frame.transparentPostReplayChanged
        << ",\"post_id_labels_changed\":" << frame.transparentPostIdChanged
        << ",\"coverage_policy\":\"owned_glass_geometry_or_actual_finite_rgb_delta; exact_depth_domain; unique_owner; final_rgb_bits; later_writer_blocked_pixels_excluded; overlapping_verified_owners_are_uncertain\""
        << ",\"blocked_rect_encoding\":\"half_open_left_top_right_bottom; all_zero_empty\""
        << ",\"comparison_scope\":\"raw_native,resolved_native,post_comparison_preserve_base_before_transparency\""
        << ",\"composed_native_comparison\":";
    if (frame.transparentNativeCompared) MaskComparisonJson(out,frame.transparentNativeComparison);else out<<"null";
    out << ",\"composed_post_comparison\":";
    if (frame.transparentPostCompared) MaskComparisonJson(out,frame.transparentPostComparison);else out<<"null";
    out << ",\"slots\":[";
    for (uint32_t slot=0;slot<frame.transparentSlotRows;++slot) {
        if (slot) out<<',';
        const auto& row=frame.transparentSlots[slot];
        out << "{\"frame\":" << row.frame << ",\"draw_id\":" << row.draw_id << ",\"generation\":" << row.generation
            << ",\"width\":" << row.width << ",\"height\":" << row.height << ",\"npc_label\":" << row.label
            << ",\"material_class\":" << row.material_class << ",\"status\":" << row.status
            << ",\"owner_verified\":" << (row.owner_verified?"true":"false")
            << ",\"composition_allowed\":" << (row.composition_allowed?"true":"false")
            << ",\"later_writer_blocked_rect\":[" << row.blocked_left << ',' << row.blocked_top << ','
            << row.blocked_right << ',' << row.blocked_bottom << "]}";
    }
    out << "],\"attempt_diagnostics\":{\"status\":";JsonString(out,frame.transparentDiagnosticsStatus);
    const auto& diagnostics=frame.transparentDiagnostics;
    constexpr const char* reasonNames[]={"joined","pending","binding_snapshot","pso_source","shader_analysis",
        "frozen_om","recording","root","raster","targets","flow_identity","vrs","color_state","depth_state",
        "compute_bindings","clone","writer","slot_budget","gpu_resource","after_binding","after_color_state",
        "after_depth_state","after_copy","owner_join"};
    static_assert(std::size(reasonNames)==RG_TRANSPARENT_ATTEMPT_REASON_COUNT);
    constexpr const char* proofNames[]={"none","verified","marker","owner","color_state","depth_state","later_writer","full_scissor"};
    constexpr const char* writerNames[]={"none","rtv_scissor","unknown_resource","possible_uav","unbounded","unverified_slot"};
    constexpr const char* analysisNames[]={"ready","pending","queue_limit","source_limit","unsupported","failed"};
    const auto name=[](const auto& names,uint32_t value){return value<std::size(names)?names[value]:"unknown";};
    const auto state=[&out](const rg_depth_state_proof& value) {
        if(!value.proof_id && !value.status){out<<"null";return;}
        out << "{\"proof_id\":" << value.proof_id << ",\"recording_generation\":" << value.recording_generation
            << ",\"status\":" << value.status << ",\"reason\":" << value.reason << ",\"reason_name\":";
        JsonString(out,DepthStateReason(value.reason));
        out << ",\"state_source\":" << value.state_source << ",\"local_state\":" << value.local_state
            << ",\"first_state\":" << value.first_state << ",\"resolved_state\":" << value.resolved_state
            << ",\"anchor_source\":" << value.anchor_source << ",\"resolution_edges\":" << value.resolution_edges
            << ",\"submission_verified\":" << (value.submission_verified?"true":"false") << '}';
    };
    out << ",\"version\":" << diagnostics.version << ",\"row_count\":" << diagnostics.row_count
        << ",\"unlisted_attempts\":" << diagnostics.unlisted_attempts << ",\"reasons\":{";
    for (size_t i=0;i<std::size(reasonNames);++i) {
        if(i)out<<',';JsonString(out,reasonNames[i]);out<<':'<<diagnostics.counts[i];
    }
    out << "},\"rows\":[";
    bool comma=false;
    for (const auto& row:frame.transparentAttempts) {
        if(comma)out<<',';comma=true;
        out << "{\"draw_id\":" << row.draw_id << ",\"generation\":" << row.generation << ",\"writer_id\":" << row.writer_id
            << ",\"npc_label\":" << row.label << ",\"reason\":";JsonString(out,name(reasonNames,row.reason));
        out << ",\"shader_analysis\":";JsonString(out,name(analysisNames,row.analysis_status));
        out << ",\"slot\":";if(row.slot==UINT32_MAX)out<<"null";else out<<row.slot;
        out << ",\"slot_proof\":";JsonString(out,name(proofNames,row.slot_proof));
        out << ",\"material_class\":" << row.material_class << ",\"depth_resource_id\":" << row.depth_resource_id
            << ",\"color_resource_id\":" << row.color_resource_id << ",\"depth_resource_format\":" << row.depth_resource_format
            << ",\"color_resource_format\":" << row.color_resource_format << ",\"later_writer_rank\":";
        if(row.later_writer_rank==UINT32_MAX)out<<"null";else out<<row.later_writer_rank;
        out << ",\"later_writer_kind\":";JsonString(out,name(writerNames,row.later_writer_kind));
        out << ",\"color_state\":";state(row.color_state);out << ",\"depth_state\":";state(row.depth_state);
        out << ",\"after_color_state\":";state(row.after_color_state);out << ",\"after_depth_state\":";state(row.after_depth_state);out<<'}';
    }
    out << "]}}";
}

void MaskLabelComparisonJson(std::ostream& out,const cvdc::MaskLabelComparison& counts)
{
    const auto states=[&out](const auto& values) {
        out << "{\"zero\":" << values[0] << ",\"uncertain\":" << values[1] << ",\"depth_rejected\":" << values[2] << '}';
    };
    out << "{\"same_label\":" << counts.sameOwner << ",\"replay_positive_with_other_id\":" << counts.conflictingReplay
        << ",\"id_positive_with_other_replay\":" << counts.conflictingRendererId << ",\"replay_positive_with_id\":";
    states(counts.replayWithIdState);
    out << ",\"id_positive_with_replay\":";
    states(counts.idWithReplayState);
    out << '}';
}

void RendererIdSchedulerJson(std::ostream& out,const cvdc::CapturedFrame& frame)
{
    const auto& s=frame.rendererIdScheduler;
    out << "{\"version\":" << s.version << ",\"frame\":" << s.frame << ",\"prewarm_modes\":" << s.prewarm_modes
        << ",\"requested_prewarm_modes\":" << ((frame.executed.rendererId?RG_PREWARM_ID:0u)|(frame.executed.mask?RG_PREWARM_REPLAY:0u)|
            (frame.executed.rendererIdRequested?RG_PREWARM_DEPTH_OWNER:0u))
        << ",\"source_bytes\":" << s.source_bytes << ",\"source_budget\":" << s.source_budget << ",\"source_blobs\":" << s.source_blobs
        << ",\"active_variants\":" << s.active_variants << ",\"queued_id\":" << s.queued_id << ",\"queued_replay\":" << s.queued_replay
        << ",\"compiling_id\":" << s.compiling_id << ",\"compiling_replay\":" << s.compiling_replay
        << ",\"orphaned_compiling\":" << s.orphaned_compiling << ",\"registered_psos\":" << s.registered_psos
        << ",\"retired_source_psos\":" << s.retired_source_psos << ",\"registry_limit_hits\":" << s.registry_limit_hits
        << ",\"lifetime_tracking_failures\":" << s.lifetime_tracking_failures << ",\"id_waiting_by_owner_mask\":";
    RendererIdOwnerCounts waiting{},sourceLimit{};
    std::ranges::copy(s.id_waiting,waiting.begin()); std::ranges::copy(s.id_source_limit,sourceLimit.begin());
    RendererIdByOwnerMaskJson(out,waiting);
    out << ",\"id_source_limit_by_owner_mask\":"; RendererIdByOwnerMaskJson(out,sourceLimit);
    out << ",\"replay_pending_ranges\":" << s.replay_pending_ranges << ",\"replay_queue_limit_ranges\":" << s.replay_queue_limit_ranges
        << ",\"replay_source_limit_ranges\":" << s.replay_source_limit_ranges << ",\"replay_unsupported_ranges\":" << s.replay_unsupported_ranges
        << ",\"replay_failed_ranges\":" << s.replay_failed_ranges << ",\"replay_material_write_rejected_ranges\":" << s.replay_material_write_rejected_ranges
        << ",\"replay_split_rejected_ranges\":" << s.replay_split_rejected_ranges
        << ",\"outside_candidate_npc_ranges\":" << s.outside_candidate_npc_ranges << ",\"outside_candidate_unknown_ranges\":" << s.outside_candidate_unknown_ranges
        << ",\"retry_reason_bits\":{\"id_waiting\":1,\"replay_pending\":2,\"replay_queue_limit\":4,\"empty_registry_unstable\":"
        << EmptyRegistryRetryReason << "},\"retry_frames\":[";
    for(uint32_t i=0;i<frame.rendererIdRetryCount;++i) {
        if(i)out<<',';
        out << "{\"frame\":" << frame.rendererIdRetriedFrames[i] << ",\"reason_mask\":" << frame.rendererIdRetryReasons[i] << '}';
    }
    out<<"]}";
}

void RendererIdJson(std::ostream& out, const cvdc::CapturedFrame& frame, bool nativeSelected)
{
    const auto& info = frame.rendererId;
    const auto& proof = frame.rendererIdDepthProof;
    const auto reason = EffectiveRendererIdReason(frame);
    const bool available = !frame.rendererIdImage.pixels.empty();
    const char* status = !available ? "unavailable" : nativeSelected ? "saved" : "internal";
    out << "{\"status\":\"" << status << "\",\"host_status\":" << info.status
        << ",\"version\":" << info.version << ",\"reason\":" << reason << ",\"host_reason\":" << info.reason << ",\"frame\":" << info.frame
        << ",\"reason_name\":\"" << RendererIdReasonName(reason) << "\""
        << ",\"reason_scope\":\"all_in_scope_draws\""
        << ",\"coverage\":\"partial\",\"coverage_status\":\"" << (frame.rendererIdReplayClearUnproved?"incomplete":"partial")
        << "\",\"pixel_meaning\":\"original_material_id_or_original_rate_material_recovery_or_original_depth_prepass_owner_with_exact_independent_scene_depth_and_unique_replay_or_verified_transparent_owner\""
        << ",\"zero_meaning\":\"cleared_or_observed_noncandidate\",\"unknown_label\":" << UINT32_MAX
        << ",\"tagged_draws\":" << info.tagged_draws << ",\"background_draws\":" << info.background_draws
        << ",\"skipped_draws\":" << info.skipped_draws << ",\"flags\":" << info.flags
        << ",\"unknown_pixels\":";
    if (available) out << frame.rendererIdUnknownPixels;
    else out << "null";
    const auto& empty=frame.rendererIdEmpty;
    out << ",\"empty_observation\":{\"accepted\":" << (frame.rendererIdEmptyAccepted?"true":"false") << ",\"policy\":";
    JsonString(out,frame.rendererIdEmptyPolicy);
    out << ",\"version\":" << empty.version << ",\"status\":" << empty.status << ",\"reason\":" << empty.reason
        << ",\"frame\":" << empty.frame << ",\"width\":" << empty.width << ",\"height\":" << empty.height
        << ",\"scene_resource_id\":" << empty.scene_resource_id << ",\"draw_resource_id\":" << empty.draw_resource_id
        << ",\"instrumented_draws\":" << empty.instrumented_draws << ",\"pre_graph_verified\":" << (empty.pre_graph_verified?"true":"false")
        << ",\"source_observed\":" << (empty.source_observed?"true":"false") << ",\"owner_raw\":" << (empty.owner_raw?"true":"false")
        << ",\"clear_pixels\":" << empty.clear_pixels << ",\"background_pixels\":" << empty.background_pixels
        << ",\"unknown_pixels\":" << empty.unknown_pixels << ",\"positive_pixels\":" << empty.positive_pixels
        << ",\"npc_skipped_draws\":" << empty.npc_skipped_draws << ",\"unknown_skipped_draws\":" << empty.unknown_skipped_draws
        << ",\"registry_snapshot_complete\":" << (frame.instances.registrySnapshotComplete?"true":"false")
        << ",\"registry_stable\":" << (frame.instances.registryStable?"true":"false")
        << ",\"registry_at_arm\":";
    RegistryObservationJson(out,frame.instances.registryAtArm);
    out << ",\"registry_at_readback\":";
    RegistryObservationJson(out,frame.instances.registryAtReadback);
    out << '}';
    out << ",\"depth_resource_proof\":{\"version\":" << proof.version << ",\"verified\":" << (proof.verified?"true":"false")
        << ",\"reason\":\"" << RendererIdDepthReason(proof.reason) << "\",\"pre_graph_verified\":" << (proof.pre_graph_verified?"true":"false")
        << ",\"source_observed\":" << (proof.source_observed?"true":"false") << ",\"scene_resource_id\":";
    if(proof.scene_resource_id) out << proof.scene_resource_id; else out << "null";
    out << ",\"draw_resource_id\":";
    if(proof.draw_resource_id) out << proof.draw_resource_id; else out << "null";
    out << ",\"instrumented_draws\":" << proof.instrumented_draws << ",\"differing_dsv_draws\":" << proof.differing_dsv_draws << '}';
    out << ",\"native_depth_validation\":";
    if(available && !frame.rendererIdEmptyAccepted) {
        out << "{\"status\":\"evaluated\",\"method\":\"original_fragment_raster_depth_vs_native_scene_depth_or_same_label_depth_resolved_replay; reversed_z\","
            "\"scope\":\"before_transparent_composition\",\"tolerance\":\"max(4*ULP(scene_depth),1e-8)\",\"candidate_pixels\":" << frame.rendererIdCandidates
            << ",\"matched_pixels\":" << (frame.rendererIdDepthMatched+frame.rendererIdReplayNearer+frame.rendererIdReplayFarther)
            << ",\"direct_depth_matched_pixels\":" << frame.rendererIdDepthMatched
            << ",\"replay_confirmed_pixels\":" << (frame.rendererIdReplayNearer+frame.rendererIdReplayFarther)
            << ",\"replay_confirmed_nearer_scene_pixels\":" << frame.rendererIdReplayNearer
            << ",\"replay_confirmed_farther_scene_pixels\":" << frame.rendererIdReplayFarther
            << ",\"rejected_pixels\":" << (frame.rendererIdNearerScene+frame.rendererIdFartherScene+frame.rendererIdInvalidDepth)
            << ",\"nearer_scene_pixels\":" << frame.rendererIdNearerScene
            << ",\"farther_scene_pixels\":" << frame.rendererIdFartherScene
            << ",\"invalid_depth_pixels\":" << frame.rendererIdInvalidDepth << '}';
    }else out << "null";
    const auto& recovery=frame.materialRecovery;
    out << ",\"material_recovery\":{\"method\":\"original_rate_material_replay\",\"version\":" << recovery.version << ",\"status\":" << recovery.status
        << ",\"status_name\":";
    constexpr const char* recoveryStatuses[]={"not_requested","recorded","dsv_mismatch","no_draws","unavailable"};
    JsonString(out,recovery.status<std::size(recoveryStatuses)?recoveryStatuses[recovery.status]:"unknown");
    out << ",\"recorded_ranges\":" << recovery.recorded_ranges << ",\"unknown_rate_ranges\":" << recovery.unknown_rate_ranges
        << ",\"unsafe_binding_ranges\":" << recovery.unsafe_binding_ranges << ",\"draw_dsv_id\":" << recovery.draw_dsv_id
        << ",\"scene_dsv_id\":" << recovery.scene_dsv_id << ",\"verified_material_pixels\":" << frame.materialRecoveryProofPixels
        << ",\"recovered_clear_pixels\":" << frame.rendererIdMaterialRecovered
        << ",\"replay_only_raw_clear_unproved\":" << (frame.rendererIdReplayClearUnproved+frame.depthOwnerClearExactReplay)
        << ",\"coverage_status\":\"" << ((frame.rendererIdReplayClearUnproved+frame.depthOwnerClearExactReplay)?"incomplete":"partial") << "\",\"proof_file\":";
    if (frame.executed.maskDetails && !frame.materialRecoveryImage.pixels.empty()) JsonString(out,"pre_dlss/npc_id_material_proof.dds");
    else out << "null";
    out << '}';
    const auto& depthOwner=frame.depthOwner;
    const auto& depthOwnerReplay=frame.depthOwnerReplay;
    out << ",\"depth_owner_observation\":{\"method\":\"original_depth_prepass_discard_and_exact_private_replay\",\"status\":";
    JsonString(out,frame.depthOwnerStatus);
    out << ",\"version\":" << depthOwner.version << ",\"host_status\":" << depthOwner.status << ",\"host_reason\":" << depthOwner.reason
        << ",\"frame\":" << depthOwner.frame << ",\"graph_verified\":" << (depthOwner.graph_verified?"true":"false")
        << ",\"draw_dsv_id\":" << depthOwner.draw_resource_id << ",\"scene_dsv_id\":" << depthOwner.scene_resource_id
        << ",\"instrumented_draws\":" << depthOwner.instrumented_draws << ",\"npc_tagged_draws\":" << depthOwner.npc_tagged_draws
        << ",\"unknown_owner_draws\":" << depthOwner.unknown_owner_draws << ",\"skipped_draws\":" << depthOwner.skipped_draws
        << ",\"raw_positive_pixels\":" << frame.depthOwnerRawPositive << ",\"raw_positive_exact_scene_depth\":" << frame.depthOwnerRawExact
        << ",\"replay_status\":" << depthOwnerReplay.status << ",\"replay_ranges\":" << depthOwnerReplay.recorded_ranges
        << ",\"replay_unknown_rate_ranges\":" << depthOwnerReplay.unknown_rate_ranges
        << ",\"replay_unsafe_binding_ranges\":" << depthOwnerReplay.unsafe_binding_ranges
        << ",\"replay_draw_dsv_id\":" << depthOwnerReplay.draw_dsv_id << ",\"replay_scene_dsv_id\":" << depthOwnerReplay.scene_dsv_id
        << ",\"exact_replay_pixels\":" << frame.depthOwnerProofPixels
        << ",\"material_clear_with_exact_owner_replay\":" << frame.depthOwnerClearExactReplay
        << ",\"material_clear_with_exact_raw_depth\":" << frame.depthOwnerClearExactRaw
        << ",\"material_clear_with_different_raw_depth\":" << frame.depthOwnerClearDifferentRaw
        << ",\"recovered_clear_pixels\":" << frame.depthOwnerClearExactReplay
        << ",\"remaining_raw_clear_unproved\":" << frame.rendererIdReplayClearUnproved
        << ",\"replay_copy_omitted\":" << (frame.depthOwnerReplayCopyOmitted?"true":"false")
        << ",\"raw_file_omitted\":" << (frame.depthOwnerRawFileOmitted?"true":"false")
        << ",\"replay_file_omitted\":" << (frame.depthOwnerReplayFileOmitted?"true":"false")
        << ",\"raw_file\":";
    if (frame.executed.maskDetails && !frame.depthOwnerRawImage.pixels.empty()) JsonString(out,"pre_dlss/npc_depth_owner_raw.dds");else out << "null";
    out << ",\"proof_file\":";
    if (frame.executed.maskDetails && !frame.depthOwnerReplayImage.pixels.empty()) JsonString(out,"pre_dlss/npc_depth_owner_proof.dds");else out << "null";
    out << '}';
    out << ",\"raw_native_comparison\":";
    if(available)MaskComparisonJson(out,frame.rawNativeComparison);else out<<"null";
    out << ",\"resolved_native_comparison\":";
    if(available)MaskComparisonJson(out,frame.resolvedNativeComparison);else out<<"null";
    out << ",\"comparison_scope\":\"before_transparent_composition\"";
    out << ",\"tagged_pixel_scope\":\"final_composed_mask\"";
    out << ",\"labels\":[";
    bool comma = false;
    for (const auto& target : frame.instances.targets)
    {
        if (comma) out << ',';
        comma = true;
        out << "{\"label\":" << target.label << ",\"npc_id\":" << target.npcId << ",\"tagged_pixels\":";
        if (available) out << target.rendererIdPixels;
        else out << "null";
        out << ",\"material_recovered_pixels\":" << target.idMaterialRecovered << ",\"depth_owner_recovered_pixels\":" << target.idClearDepthOwnerProved
            << ",\"clear_depth_owner_proved_pixels\":" << target.idClearDepthOwnerProved
            << ",\"clear_depth_owner_exact_raw_pixels\":" << target.idClearDepthOwnerRawExact << ",\"replay_coverage_difference\":";
        if (!available) out << "null";
        else {
            out << "{\"raw_zero_clear\":" << target.idZeroClear << ",\"replay_only_raw_clear_unproved\":" << (target.idZeroClearUnproved+target.idClearDepthOwnerProved)
                << ",\"remaining_raw_clear_unproved\":" << target.idZeroClearUnproved
                << ",\"raw_zero_background_depth_match\":" << target.idZeroBackgroundMatch
                << ",\"raw_zero_background_depth_mismatch\":" << target.idZeroBackgroundMismatch
                << ",\"raw_zero_invalid_depth\":" << target.idZeroInvalidDepth << ",\"raw_unknown\":" << target.idRawUnknown
                << ",\"period_offsets\":[63,64,65],\"period_x\":[";
            for (size_t s=0;s<3;++s) {
                if (s) out << ',';
                out << "{\"compared\":" << target.idZeroXCompared[s] << ",\"repeated_zero\":" << target.idZeroXRepeated[s] << '}';
            }
            out << "],\"period_y\":[";
            for (size_t s=0;s<3;++s) {
                if (s) out << ',';
                out << "{\"compared\":" << target.idZeroYCompared[s] << ",\"repeated_zero\":" << target.idZeroYRepeated[s] << '}';
            }
            out << "],\"id_depth_rejected\":" << target.idNativeDepthRejected << ",\"raw_comparison\":";
            MaskLabelComparisonJson(out,target.rawNativeComparison);
            out << ",\"resolved_comparison\":";
            MaskLabelComparisonJson(out,target.resolvedNativeComparison);
            out << '}';
        }
        out << '}';
    }
    out << "],\"diagnostics\":";
    RendererIdDiagnosticsJson(out, frame);
    out << ",\"final_variant_retry_frames\":[";
    for (uint32_t i=0;i<frame.rendererIdRetryCount;++i) {
        if (i) out << ',';
        out << frame.rendererIdRetriedFrames[i];
    }
    out << ']';
    out << '}';
}

void PostRendererIdJson(std::ostream& out, const cvdc::CapturedFrame& frame,bool selected)
{
    const bool evaluated=frame.postRendererIdEvaluated;
    const bool saved = selected && !frame.rendererIdPostDlss.pixels.empty();
    const bool available = evaluated && (!selected || saved);
    out << "{\"status\":";
    JsonString(out, saved ? "saved" : available ? "internal" : "unavailable");
    out << ",\"reason\":";
    if (available) out << "null";
    else JsonString(out, PostRendererIdMissingReason(frame));
    out << ",\"frame\":" << frame.frame << ",\"coverage\":\"partial\""
        << ",\"sampling\":\"native_depth_validated_labels_including_verified_transparency; nearest_source_index_with_scene_depth_check\""
        << ",\"temporal_reconstruction_verified\":false,\"unknown_label\":" << UINT32_MAX;
    if (available)
        out << ",\"candidate_pixels\":" << frame.postRendererIdCandidates
            << ",\"depth_matched_pixels\":" << frame.postRendererIdAccepted
            << ",\"depth_rejected_pixels\":" << frame.postRendererIdRejected
            << ",\"depth_owner_recovered_pixels\":" << frame.postDepthOwnerRecovered
            << ",\"depth_owner_depth_rejected_pixels\":" << frame.postDepthOwnerRejected
            << ",\"unknown_pixels\":" << frame.postRendererIdUnknownPixels;
    else out << ",\"candidate_pixels\":null,\"depth_matched_pixels\":null"
                ",\"depth_rejected_pixels\":null,\"depth_owner_recovered_pixels\":null,\"depth_owner_depth_rejected_pixels\":null,\"unknown_pixels\":null";
    out << ",\"comparison\":";
    if(available)MaskComparisonJson(out,frame.postComparison);else out<<"null";
    out << ",\"comparison_scope\":\"before_transparent_composition\"";
    out << ",\"tagged_pixel_scope\":\"final_composed_mask\",\"depth_owner_recovered_scope\":\"before_transparent_composition\"";
    out << ",\"labels\":[";
    bool comma = false;
    for (const auto& target : frame.instances.targets)
    {
        if (comma) out << ',';
        comma = true;
        out << "{\"label\":" << target.label << ",\"npc_id\":" << target.npcId << ",\"tagged_pixels\":";
        if (available) out << target.postRendererIdPixels;
        else out << "null";
        out << ",\"depth_owner_recovered_pixels\":"; if(available)out<<target.idPostDepthOwnerRecovered;else out<<"null";
        out << ",\"depth_owner_depth_rejected_pixels\":"; if(available)out<<target.idPostDepthOwnerRejected;else out<<"null";
        out << ",\"zero_from_native_replay_pixel\":";
        if (available) out << target.idPostZeroFromNative; else out << "null";
        out << ",\"zero_from_native_with_matching_depth\":";
        if (available) out << target.idPostZeroWithDepthMatch; else out << "null";
        out << ",\"depth_rejected_id_pixels\":"; if(available)out<<target.idPostDepthRejected;else out<<"null";
        out << ",\"depth_rejected_replay_pixels\":"; if(available)out<<target.replayPostDepthRejected;else out<<"null";
        out << ",\"comparison\":"; if(available)MaskLabelComparisonJson(out,target.postComparison);else out<<"null";
        out << '}';
    }
    out << "]}";
}

std::string Metadata(const CaptureJob& job,const cvdc::CapturedFrame& frame,const CameraComparison& comparison,
    const PoseOverlay& poseOverlay,const SelectedImages& images,const std::vector<std::pair<std::string,std::string>>& rigs)
{
    using enum cvdc::CaptureOutput;
    const auto& selection=job.selection;
    std::ostringstream out;
    out << std::setprecision(17);
    out << "{\n\"schema_version\":70,\"capture_id\":\"" << AsciiId(job.id)
        << "\",\"capture_source\":\"" << (job.source==cvdc::CaptureSource::Manual?"manual":"interval")
        << "\",\"plugin_version\":\"" << CVDC_VERSION_MAJOR << '.' << CVDC_VERSION_MINOR << '.' << CVDC_VERSION_PATCH
        << "\",\"redgraph_build_id\":\"" << CVDC_RG_BUILD_ID
        << "\",\"complete\":true,\"host_frame\":" << frame.frame << ",\"view\":" << frame.view
        << ",\"completed_fence\":" << frame.completedFence << ",\"verified_copy_mask\":" << frame.copyMask
        << ",\"copy_marker_base\":" << frame.marker << ",\"executed\":{\"mask\":" << (frame.executed.mask?"true":"false")
        << ",\"renderer_id\":" << (frame.executed.rendererId?"true":"false")
        << ",\"renderer_id_requested\":" << (frame.executed.rendererIdRequested?"true":"false")
        << ",\"excluded_crowd_filter\":" << (frame.executed.excludedCrowdFilter?"true":"false")
        << ",\"post_renderer_id\":" << (frame.executed.postRendererId?"true":"false")
        << ",\"post_renderer_id_visibility\":" << (frame.executed.postRendererIdVisibility?"true":"false")
        << ",\"post_renderer_id_image\":" << (frame.executed.postRendererIdImage?"true":"false")
        << ",\"post_visibility\":" << (frame.executed.postVisibility?"true":"false")
        << ",\"post_mask_image\":" << (frame.executed.postMaskImage?"true":"false")
        << ",\"camera\":" << (frame.executed.camera?"true":"false")
        << ",\"depth_audit\":" << (frame.executed.depthAudit?"true":"false")
        << ",\"depth_journal\":" << (frame.executed.depthJournal?"true":"false")
        << ",\"skinning\":" << (frame.executed.skinning?"true":"false")
        << ",\"raw_pose\":" << (frame.executed.rawPose?"true":"false")
        << ",\"preliminary_visibility\":" << (frame.executed.NeedsPreliminary()?"true":"false")
        << ",\"keypoint_projection_requested\":" << (selection.Has(Pose2d)||selection.Has(PoseCheck)||selection.Has(SkinningDetails)?"true":"false")
        << "},\n\"outputs\":{";
    constexpr std::array names{"native_rgb","native_depth","native_mask","post_dlss_rgb","post_dlss_depth","post_dlss_mask",
        "post_dlss_pose_2d","post_dlss_pose_3d","dlss_input_depth","modify_depth","depth_journal","camera_reprojection",
        "pose_overlay","raw_pose","skinning_details","mask_details","camera_details","native_renderer_id","post_dlss_renderer_id"};
    static_assert(names.size()==cvdc::CaptureSelection::Count);
    const auto visibleNpcs=std::ranges::count_if(frame.instances.targets,VisibleNpc);
    const bool hasPose=std::ranges::any_of(poseOverlay.checks,[](const auto& c){return c.gpuVerified;});
    for(size_t i=0;i<names.size();++i)
    {
        if(i)out << ',';
        const auto option=static_cast<cvdc::CaptureOutput>(i);
        const bool selected=selection.Has(option);
        bool present=false,missing=false;
        out << '\n' << '"' << names[i] << "\":{\"files\":[";
        if(selected)for(const auto& item:images)
        {
            if(item.option!=option)continue;
            if((item.image==&frame.rendererIdRawImage || item.image==&frame.materialRecoveryImage ||
                item.image==&frame.depthOwnerRawImage || item.image==&frame.depthOwnerReplayImage) && !frame.executed.rendererIdRequested)continue;
            if(item.image==&frame.transparentCompositionProof &&
                (std::string_view(frame.transparentCompositionProofStatus)=="not_requested" ||
                 std::string_view(frame.transparentCompositionProofStatus)=="no_composed_pixels"))continue;
            if(item.image->pixels.empty()){missing=true;continue;}
            if(present)out << ',';
            present=true;
            out << "{\"path\":";JsonString(out,fs::path(item.path).generic_string());
            out << ",\"width\":" << item.image->width << ",\"height\":" << item.image->height
                << ",\"dxgi_format\":" << item.image->fileFormat << '}';
        }
        if(selected)switch(option)
        {
        case Pose2d:
        case Pose3d:present=true;break; // Required anatomical annotation was validated before the writer.
        case RawPose:
            for(const auto& rig:rigs)
            {
                if(present)out << ',';
                present=true;
                out << "{\"path\":";JsonString(out,"rigs/"+rig.first);out << '}';
            }
            present|=!frame.poses.samples.empty();break;
        case DepthJournal:present=frame.depthTrace.available!=0;break;
        case MaskDetails:present=frame.executed.mask;break;
        case SkinningDetails:present=!frame.instances.skinning.empty() || !frame.instances.skinningEvents.empty();break;
        case CameraDetails:present=frame.preDlss.camera.available;break;
        default:break;
        }
        out << "],\"status\":";
        JsonString(out,!selected?"disabled":!present?"unavailable":missing?"partial":"saved");
        if(selected && (option==Pose2d || option==Pose3d)) {
            out << ",\"visible_npcs\":" << visibleNpcs << ",\"complete_body_poses\":" << visibleNpcs;
            if(option==Pose2d) {
                size_t inFrame=0;
                for(const auto& check:poseOverlay.checks)for(const auto joint:check.bodyJoints)if(check.projectionValid[joint]) {
                    const auto& p=check.projected[joint];
                    if(p[0]>=0 && p[0]<1 && p[1]>=0 && p[1]<1 && p[2]>0 && p[2]<1)++inFrame;
                }
                out << ",\"in_frame_body_joints\":" << inFrame << ",\"projection_status\":";
                JsonString(out,visibleNpcs?"verified":"no_visible_npcs");
            }
        }
        if(selected && option==PoseCheck) {
            out << ",\"visible_npcs\":" << visibleNpcs << ",\"segments\":" << poseOverlay.segments
                << ",\"outline_pixels\":" << poseOverlay.outlinePixels << ",\"content_status\":";
            JsonString(out,poseOverlay.segments?"skeleton_drawn":!visibleNpcs?"no_visible_npcs":
                !frame.postDlss.camera.streamlineVerified?"projection_unverified":!hasPose?"no_verified_palette_joints":"no_segments_in_frame");
            out << ",\"camera_verification\":";JsonString(out,frame.postDlss.camera.verificationStatus);
        }
        out << '}';
    }
    out << '}';
    const auto uniformStatus=[](const cvdc::FrameImage& image) {
        using enum cvdc::UniformRgbStatus;
        const auto status=cvdc::UniformRgb(image.fileFormat,image.width,image.height,image.rowBytes,image.pixels);
        return status==Nonuniform?"nonuniform":status==Uniform?"uniform":"not_evaluated";
    };
    const char* mechanicalCoverage=!frame.instances.registrySnapshotComplete || !frame.instances.registryStable ? "registry_unverified" :
        !frame.instances.available || frame.instances.observedFrame!=frame.frame || frame.instances.statusFlags || frame.instances.truncated ?
        "owner_observation_incomplete" : frame.maskInfo.skipped_ranges ? "observed_with_skips" : "observed_partial";
    out << ",\"dataset_scene_filter\":{\"gameplay_gate\":\"clear_observed_at_request_and_after_final_readback\""
        << ",\"whole_frame_mechanical_filter\":true,\"mechanical_filter_status\":\"" << mechanicalCoverage
        << "\",\"mechanical_mask_skipped_ranges\":" << frame.maskInfo.skipped_ranges
        << ",\"native_rgb_uniformity\":\"" << uniformStatus(frame.preDlss.rgb)
        << "\",\"post_dlss_rgb_uniformity\":\"" << uniformStatus(frame.postDlss.rgb) << '"'
        << ",\"registry_snapshot_complete\":" << (frame.instances.registrySnapshotComplete?"true":"false")
        << ",\"registry_stable\":" << (frame.instances.registryStable?"true":"false")
        << ",\"mechanical_candidates\":" << std::ranges::count_if(frame.instances.targets,[](const auto& target){return target.datasetKind==cvdc::NpcDatasetKind::Mechanical;})
        << ",\"unknown_type_candidates\":" << std::ranges::count_if(frame.instances.targets,[](const auto& target){return target.datasetKind==cvdc::NpcDatasetKind::Unknown;})
        << ",\"visible_npc_types\":[";
    bool firstType=true;
    for(const auto& target:frame.instances.targets)if(target.nativePixels || target.rendererIdPixels || VisibleNpc(target)) {
        if(!firstType)out<<',';firstType=false;
        out << "{\"npc_id\":" << target.npcId << ",\"registration_generation\":" << target.registrationGeneration
            << ",\"kind\":\"" << NpcDatasetKindName(target.datasetKind) << "\",\"evidence\":\"" << NpcTypeEvidenceName(target.typeEvidence)
            << "\",\"npc_type\":";
        if(target.npcType<0)out<<"null";else out<<target.npcType;
        out << ",\"mechanical_rig\":\"" << MechanicalRigName(target.mechanicalRig) << "\"}";
    }
    out << "]}";
    if(frame.executed.excludedCrowdFilter) {
        out << ",\"excluded_body_filter\":{\"evidence_available\":"
            << (frame.excludedCrowdEvidenceAvailable?"true":"false") << ",\"status\":";
        JsonString(out,frame.excludedCrowdEvidenceStatus);
        const auto& inventory=frame.instances.backgroundOwners;
        out << ",\"inventory_available\":" << (inventory.crowdInventoryAvailable?"true":"false")
            << ",\"entity_candidates\":" << inventory.crowdEntityCandidates
            << ",\"entities_unavailable\":" << inventory.crowdEntitiesUnavailable
            << ",\"catalog_mesh_candidates\":" << inventory.crowdCatalogMeshCandidates
            << ",\"prepared_body_entity_candidates\":" << inventory.preparedBodyEntityCandidates
            << ",\"prepared_body_entities_unavailable\":" << inventory.preparedBodyEntitiesUnavailable
            << ",\"prepared_body_catalog_mesh_candidates\":" << inventory.preparedBodyCatalogMeshCandidates
            << ",\"classified_components\":" << inventory.crowdComponents.size()
            << ",\"raw_crowd_tag_pixels\":" << frame.excludedCrowdTagPixels
            << ",\"verified_crowd_visible_pixels\":" << frame.verifiedExcludedCrowdPixels
            << ",\"raw_prepared_body_tag_pixels\":" << frame.preparedBodyTagPixels
            << ",\"verified_prepared_body_visible_pixels\":" << frame.verifiedPreparedBodyPixels
            << ",\"raw_depth_proof_reason\":";
        if (frame.excludedCrowdDepthProof.version) JsonString(out,RendererIdDepthReason(frame.excludedCrowdDepthProof.reason));
        else out << "null";
        out << ",\"universal_body_detection\":false}";
    }
    if(frame.executed.mask) {
        out << ",\"renderer_id_scheduler\":"; RendererIdSchedulerJson(out,frame);
    }
    if(frame.executed.NeedsPreliminary()) {
        out << ",\"annotation_visibility\":{\"domain\":\"post_dlss_depth_gated_replay_or_selected_renderer_id\",\"npcs\":[";
        bool comma=false;
        for(const auto& target:frame.instances.targets)if(VisibleNpc(target)) {
            if(comma)out<<','; comma=true;
            out << "{\"label\":" << target.label << ",\"npc_id\":" << target.npcId
                << ",\"post_replay_pixels\":" << target.postPixels << ",\"post_renderer_id_pixels\":";
            if(frame.postRendererIdEvaluated)out<<target.postRendererIdPixels;else out<<"null";
            out<<'}';
        }
        out<<"]}";
    }
    if(selection.Has(NativeMask)||selection.Has(PostMask)||selection.Has(MaskDetails))
    {
        out << ",\"mask_labels\":{\"background\":0,\"coverage\":\"partial\",\"labels\":[";
        bool comma=false;
        for(const auto& target:frame.instances.targets)
        {
            if(!target.nativePixels && !target.postPixels)continue;
            if(comma)out << ',';
            comma=true;
            out << "{\"label\":" << target.label << ",\"npc_id\":" << target.npcId
                << ",\"native_pixels\":" << target.nativePixels << ",\"post_dlss_pixels\":";
            if(frame.executed.postVisibility)out << target.postPixels;else out << "null";
            out << '}';
        }
        out << "],\"skipped_ranges\":" << frame.maskInfo.skipped_ranges
            << ",\"ambiguous_native_pixels\":" << frame.maskAmbiguousPixels << ",\"post_depth_rejected\":" << frame.postMaskRejected << '}';
    }
    if(selection.Has(Pose2d)||selection.Has(Pose3d))
    {
        out << ",\"skeleton\":";
        KeypointsJson(out,frame,poseOverlay,selection.Has(Pose2d),selection.Has(Pose3d));
    }
    if(selection.Has(Pose3d))
    {
        const auto& camera=frame.preDlss.camera;
        out << ",\"camera_world\":{\"status\":\"" << (camera.gpuVerified?"gpu_verified":"unavailable")
            << "\",\"matrix_convention\":\"row vectors v*M, engine world and view axes\",\"position\":";
        if(camera.gpuVerified)
            out << '[' << camera.gpuOriginPosition[0] << ',' << camera.gpuOriginPosition[1] << ',' << camera.gpuOriginPosition[2] << ']';
        else out << "null";
        out << ",\"world_to_view\":";
        if(camera.gpuVerified)
        {
            out << '[';
            std::array<double,16> transform{};
            std::copy(camera.worldToView.begin(),camera.worldToView.end(),transform.begin());
            for(size_t axis=0;axis<3;++axis)
            {
                double translation=0;
                for(size_t worldAxis=0;worldAxis<3;++worldAxis)
                    translation-=double(camera.gpuOriginPosition[worldAxis])*transform[worldAxis*4+axis];
                transform[12+axis]=translation;
            }
            for(size_t i=0;i<transform.size();++i){if(i)out << ',';out << transform[i];}
            out << ']';
        }
        else out << "null";
        out << '}';
    }
    if(selection.Has(CameraDetails))
    {
        out << ",\"camera_details\":{\"pre_dlss\":";CameraJson(out,frame.preDlss.camera);
        out << ",\"post_dlss\":";CameraJson(out,frame.postDlss.camera);out << '}';
    }
    if(selection.Has(DlssInput))
        out << ",\"dlss_input_depth\":{\"status\":" << frame.depthProof.status << ",\"reason\":" << frame.depthProof.reason
            << ",\"tag_accepted\":" << frame.depthProof.tag_accepted << ",\"evaluation_linked\":" << frame.depthProof.evaluation_linked << '}';
    if(selection.Has(ModifyDepth))
    {
        out << ",\"modify_depth_audit\":{\"proof\":";
        DepthProofJson(out,frame.depthProof,frame.postDlss.camera.depthLinkVerified,frame.postDlss.camera.producerDepthLinkVerified);
        out << ",\"constants_words\":[";
        for(size_t i=0;i<frame.modifyDepthConstants.size();++i){if(i)out << ',';out << frame.modifyDepthConstants[i];}
        out << "]}";
    }
    if(selection.Has(DepthJournal)){out << ",\"depth_journal\":";DepthJournalJson(out,frame);}
    if(selection.Has(MaskDetails))
    {
        out << ",\"instance_owners\":";InstanceOwnersJson(out,frame.instances);
        out << ",\"mask_details\":";MaskJson(out,frame,selection.Has(NativeMask),selection.Has(PostMask));
        out << ",\"renderer_id_probe\":";RendererProbeJson(out,frame);
        out << ",\"renderer_hair_source\":";HairSourceJson(out,frame);
    }
    if (frame.executed.maskDetails || frame.executed.rendererIdRequested) {
        out << ",\"coverage_diagnostics\":";CoverageDiagnosticsJson(out,frame);
    }
    out << ",\"transparent_mask_composition\":";TransparentCompositionJson(out,frame);
    if (selection.Has(RendererId) || selection.Has(PostRendererId))
    {
        out << ",\"native_renderer_id\":";
        RendererIdJson(out, frame, selection.Has(RendererId));
    }
    if (selection.Has(PostRendererId) || frame.executed.postRendererIdVisibility)
    {
        out << ",\"post_dlss_renderer_id\":";
        PostRendererIdJson(out, frame,selection.Has(PostRendererId));
    }
    if(selection.Has(RawPose))
    {
        out << ",\"raw_pose\":{\"status\":";JsonString(out,frame.poses.status);
        out << ",\"preliminary_frame\":" << frame.poses.preliminaryFrame
            << ",\"cutoff_qpc\":" << frame.poses.cutoffQpc << ",\"qpc_frequency\":" << frame.poses.qpcFrequency
            << ",\"outer_sample_calls\":" << frame.poses.outerCalls << ",\"matched_context_calls\":" << frame.poses.contextMatches
            << ",\"npcs\":";
        NpcRigsJson(out,frame);out << '}';
    }
    if(selection.Has(SkinningDetails)){out << ",\"skinning_observation\":";SkinningJson(out,frame,poseOverlay);}
    else if(frame.executed.skinning){out << ",\"skinning_watch_scope\":";WatchScopeJson(out,frame);}
    if(selection.Has(CameraCheck))
    {
        out << ",\"camera_comparison\":{\"previous_capture_id\":";JsonString(out,comparison.previousId);
        out << ",\"status\":";JsonString(out,comparison.status);
        out << ",\"projected\":" << comparison.projected << ",\"compared\":" << comparison.compared
            << ",\"within_one_percent\":" << comparison.withinOnePercent;
        if(comparison.compared)out << ",\"relative_depth_error_median\":" << comparison.medianRelativeError
            << ",\"relative_depth_error_p95\":" << comparison.p95RelativeError;
        out << '}';
    }
    out << "\n}\n";
    return out.str();
}

void NormalizeExportedReplayMask(cvdc::FrameImage& image)
{
    if(image.fileFormat!=DXGI_FORMAT_R32_UINT || image.pixels.size()!=uint64_t(image.width)*image.height*sizeof(uint32_t))
        throw std::runtime_error("invalid post replay mask export extent or format");
    for(size_t offset=0;offset<image.pixels.size();offset+=sizeof(uint32_t)) {
        uint32_t label=0;
        std::memcpy(&label,image.pixels.data()+offset,sizeof(label));
        if(label==UINT32_MAX) {
            label=0;
            std::memcpy(image.pixels.data()+offset,&label,sizeof(label));
        }
    }
}

void SaveCapture(const CaptureJob& job,cvdc::CapturedFrame& frame,const PoseOverlay& poseOverlay)
{
    const auto& id=job.id;
    using enum cvdc::CaptureOutput;
    const auto& selection=job.selection;
    const auto comparison=selection.Has(CameraCheck)?CompareCamera(frame,true):CameraComparison{};
    std::vector<std::pair<std::string,std::string>> rigFiles;
    if(selection.Has(RawPose))
    {
        const auto ids=VisibleRigIds(frame);
        for(const auto& rig:frame.instances.rigs.definitions)
            if(ids.contains(rig.id))rigFiles.emplace_back(rig.id+".json",RigJson(rig));
        if(rigFiles.size()!=ids.size())throw std::runtime_error("visible NPC references a missing rig definition");
    }
    const SelectedImages images{{
        {NativeRgb,L"pre_dlss/rgb.dds",&frame.preDlss.rgb,true},
        {NativeDepth,L"pre_dlss/depth.dds",&frame.preDlss.depth,true},
        {NativeMask,L"pre_dlss/npc_mask.dds",&frame.npcMask,true},
        {PostRgb,L"post_dlss/rgb.dds",&frame.postDlss.rgb,true},
        {PostDepth,L"post_dlss/depth.dds",&frame.postDlss.depth,true},
        {PostMask,L"post_dlss/npc_mask.dds",&frame.npcMaskPostDlss,true},
        {DlssInput,L"pre_dlss/dlss_input_depth.dds",&frame.dlssInputDepth,false},
        {ModifyDepth,L"pre_dlss/modify_depth_input.dds",&frame.modifyDepthInput,false},
        {ModifyDepth,L"pre_dlss/modify_depth_difference.dds",&frame.modifyDepthDifference,false},
        {MaskDetails,L"pre_dlss/hair_fullscreen_t0.dds",&frame.hairSourceImage,false},
        {MaskDetails,L"pre_dlss/npc_renderer_id_raw.dds",&frame.rendererIdRawImage,false},
        {MaskDetails,L"pre_dlss/npc_id_material_proof.dds",&frame.materialRecoveryImage,false},
        {MaskDetails,L"pre_dlss/npc_depth_owner_raw.dds",&frame.depthOwnerRawImage,false},
        {MaskDetails,L"pre_dlss/npc_depth_owner_proof.dds",&frame.depthOwnerReplayImage,false},
        {MaskDetails,L"pre_dlss/npc_transparent_composition.dds",&frame.transparentCompositionProof,false},
        {RendererId,L"pre_dlss/npc_renderer_id.dds",&frame.rendererIdImage,false},
        {PostRendererId,L"post_dlss/npc_renderer_id.dds",&frame.rendererIdPostDlss,false},
        {CameraCheck,L"camera_check.dds",&comparison.overlay,false},
        {PoseCheck,L"pose_check.dds",&poseOverlay.image,false},
    }};
    const auto marker=std::string(PendingOwner)+AsciiId(id);
    std::vector<PlannedFile> files;
    files.push_back({L"owner.marker",std::nullopt,TextBytes(marker)});
    for(const auto& [name,contents]:rigFiles)
        files.push_back({fs::path(L"rigs")/name,std::nullopt,TextBytes(contents)});
    for(const auto& item:images)
    {
        if(!selection.Has(item.option))continue;
        if(!item.image->pixels.empty())files.push_back({item.path,DdsHeader(*item.image),item.image->pixels});
        else if(item.required)throw std::runtime_error("selected image did not complete");
    }
    const auto metadata=Metadata(job,frame,comparison,poseOverlay,images,rigFiles);
    // All pose, overlay and JSON lookups are complete. Preserve the existing
    // classic DDS representation without an extra full-frame allocation.
    // Planned file spans reference this same (unchanged-size) pixel buffer.
    if(selection.Has(PostMask))NormalizeExportedReplayMask(frame.npcMaskPostDlss);
    files.push_back({L"capture.json",std::nullopt,TextBytes(metadata)});
    uint64_t needed = 0;
    for (const auto& file : files)
        needed = AddBytes(AddBytes(needed, file.data.size()), file.header ? sizeof(*file.header) : 0);
    const auto used = MeasureStorage();
    DiskBoundary(used, needed);
    if (fs::space(g_root).available < AddBytes(needed, 1024 * 1024))
        throw CaptureAbort(cvdc::CaptureStatus::NoDiskSpace, "not enough free disk space");
    const auto final = g_root / id;
    const auto pending = g_root / (std::wstring(PendingPrefix) + id);
    DiskBoundary(used, needed);
    if (fs::exists(final) || !fs::create_directory(pending)) throw std::runtime_error("capture ID/path already exists");
    try
    {
        for (const auto& file : files)
        {
            // Write the owner marker first so a rejected or interrupted write can be cleaned safely.
            if (file.path != L"owner.marker") DiskBoundary(used, needed);
            const auto path = pending / file.path;
            fs::create_directories(path.parent_path());
            const auto header = file.header ?
                std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(file.header->data()), sizeof(*file.header)) :
                std::span<const uint8_t>{};
            WriteFileParts(path, header, file.data);
        }
        DiskBoundary(used, needed, true);
        // Same-volume rename, no overwrite of an existing completed capture.
        if (!MoveFileExW(pending.c_str(), final.c_str(), MOVEFILE_WRITE_THROUGH)) WinError("Publish completed capture");
    }
    catch (...)
    {
        try { RemovePending(pending); } catch (...) {}
        throw;
    }
    try
    {
    std::error_code ignored;
    fs::remove(final / L"owner.marker", ignored); // Rename already published a complete bundle.
    if(selection.Has(CameraCheck))
    {
        try { RememberCamera(id,frame.postDlss); } catch (...) { g_reference={}; }
    }
    else g_reference={};
    g_logger->InfoF(g_handle,"Capture saved: %ls frame=%llu view=%u copies=0x%X mask=%u skinning=%u raw_pose=%u audit=%u journal=%u bytes=%llu",
        final.c_str(),frame.frame,frame.view,frame.copyMask,unsigned(frame.executed.mask),
        unsigned(frame.executed.skinning),unsigned(frame.executed.rawPose),unsigned(frame.executed.depthAudit),
        unsigned(frame.executed.depthJournal),needed);
    }
    catch (...)
    {
        g_logger->Error(g_handle, "Capture published; post-publication logging or marker cleanup failed.");
    }
}

uint32_t PendingMaskReasons(const cvdc::CapturedFrame& frame,bool rejectMissingRendererId)
{
    const auto& scheduler=frame.rendererIdScheduler;
    uint32_t reasons=0;
    for (size_t owner=1;owner<RG_RENDERER_ID_OWNER_COMBINATIONS;++owner)
        if ((owner & RG_RENDERER_ID_OWNER_NPC) && scheduler.id_waiting[owner]) { reasons|=1; break; }
    if(scheduler.replay_pending_ranges)reasons|=2;
    if(scheduler.replay_queue_limit_ranges)reasons|=4;
    const auto& instances=frame.instances;
    if(rejectMissingRendererId && frame.executed.rendererIdRequested && frame.rendererIdImage.pixels.empty() &&
       !frame.rendererId.tagged_draws && frame.rendererIdEmpty.frame==frame.frame &&
       cvdc::RetryUnstableEmptyRendererId(frame.rendererIdEmpty,instances.registrySnapshotComplete,instances.registryStable,
           instances.available && instances.observedFrame==frame.frame,instances.statusFlags,instances.truncated,
           frame.maskInfo.status==3 && !frame.npcMask.pixels.empty(),frame.maskVisiblePixels,
           frame.maskAmbiguousPixels,frame.maskInfo.skipped_ranges))
        reasons|=EmptyRegistryRetryReason;
    return reasons;
}

void LogCaptureGpuMemory(const CaptureJob& job, const cvdc::CapturedFrame& frame, bool preliminary)
{
    const auto& native = frame.nativeGpuMemory;
    const auto& post = frame.postGpuMemory;
    const auto& readback = frame.readbackGpuMemory;
    const auto& skin = frame.instances.skinningBudgetState;
    g_logger->InfoF(g_handle,
        "Capture GPU memory: request=%ls frame=%llu preliminary=%u native_local_usage=%llu native_local_budget=%llu "
        "post_local_usage=%llu post_local_budget=%llu readback_local_usage=%llu readback_local_budget=%llu "
        "native_nonlocal_usage=%llu native_nonlocal_budget=%llu post_nonlocal_usage=%llu post_nonlocal_budget=%llu "
        "readback_nonlocal_usage=%llu readback_nonlocal_budget=%llu native_retire_pending=%u post_retire_pending=%u "
        "readback_retire_pending=%u native_fence=%llu post_fence=%llu readback_host_frame=%llu readback_fence=%llu "
        "previous_retire_after=%llu previous_reaped=%llu retire_after=%llu "
        "mask_gpu_charge=%llu skin_gpu_charge=%llu skin_gpu_retiring=%llu skin_budget_valid=%u",
        job.id.c_str(),frame.frame,unsigned(preliminary),native.local_usage,native.local_budget,
        post.local_usage,post.local_budget,readback.local_usage,readback.local_budget,
        native.nonlocal_usage,native.nonlocal_budget,post.nonlocal_usage,post.nonlocal_budget,
        readback.nonlocal_usage,readback.nonlocal_budget,native.retire_pending,post.retire_pending,readback.retire_pending,
        native.fence_completed,post.fence_completed,readback.frame,readback.fence_completed,
        frame.previousRetireAfter,frame.previousReaped,frame.retireAfter,frame.maskInfo.gpu_resource_bytes,
        skin.gpu_bytes,skin.gpu_retiring_bytes,unsigned(frame.instances.skinningBudgetStateValid));
}

void WaitForRearm(uint64_t deadline, uint64_t notBefore, bool preliminary)
{
    std::unique_lock lock(g_mutex);
    ThrowIfCancelledLocked("capture cancelled before rearm");
    g_rearmNotBefore = notBefore;
    g_rearmPreliminary = preliminary;
    g_rearm = Rearm::Pending;
    g_rearmError.clear();
    while (g_rearm == Rearm::Pending) {
        ThrowIfCancelledLocked("capture cancelled during rearm");
        if (GetTickCount64() >= deadline) throw CaptureAbort(cvdc::CaptureStatus::TimedOut,
            g_rearmError.empty()?"game thread did not rearm before the selection deadline":g_rearmError);
        g_changed.wait_for(lock,std::chrono::milliseconds(5));
    }
    if (g_rearm != Rearm::Ready) {
        if (GetTickCount64() >= deadline) throw CaptureAbort(cvdc::CaptureStatus::TimedOut,g_rearmError);
        throw std::runtime_error(g_rearmError);
    }
    g_rearm = Rearm::Idle;
    g_rearmNotBefore = 0;
    g_rearmPreliminary = false;
}

void Worker()
{
    std::unique_ptr<void, decltype(&CloseHandle)> storageOwner(nullptr, &CloseHandle);
    try
    {
        const auto base = g_root.parent_path();
        fs::create_directories(base);
        if (IsReparsePoint(base)) throw std::runtime_error("capture storage directory is a reparse point");
        const auto lockPath = base / L"captures.lock";
        const auto lock = CreateFileW(lockPath.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS,
            FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        if (lock == INVALID_HANDLE_VALUE) WinError("Acquire exclusive capture storage (another collector may own it)");
        storageOwner.reset(lock);
        BY_HANDLE_FILE_INFORMATION info{};
        if (!GetFileInformationByHandle(lock, &info) || (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT))
            throw std::runtime_error("capture storage lock is inaccessible or a reparse point");
        fs::create_directory(g_root);
        if (IsReparsePoint(g_root)) throw std::runtime_error("capture directory is a reparse point");
        CleanInterruptedWrites();
        std::lock_guard ready(g_mutex);
        g_storageReady = true;
    }
    catch (const std::exception& e)
    {
        g_logger->ErrorF(g_handle, "Capture storage unavailable: %s", e.what());
        std::lock_guard lock(g_mutex);
        g_storageFailed = true;
        return;
    }
    for (;;)
    {
        CaptureJob job{};
        {
            std::unique_lock lock(g_mutex);
            g_changed.wait(lock, [] { return g_stop || g_busy; });
            if (g_stop && !g_busy) return;
            job = std::move(*g_job);
        }
        const uint64_t deadline = job.accepted + SelectionTimeout;
        const auto work = cvdc::PlanCapture(job.selection, false);
        auto phase = work.NeedsPreliminary() ? cvdc::CapturePhase::Preliminary : cvdc::CapturePhase::Final;
        auto status = cvdc::CaptureStatus::Failed;
        try
        {
            cvdc::CapturedFrame frame;
            std::string error;
            unsigned maskRetries = 0;
            unsigned finalRetries = 0;
            uint64_t poseScopeRetryFrame = 0;
            std::vector<cvdc::NpcScopeIdentity> forcedNpcIds;
            std::array<uint64_t,2> retryFrames{};
            std::array<uint32_t,2> retryReasons{};
            for (unsigned stage = work.NeedsPreliminary() ? 0u : 1u; stage < 2;)
            {
                phase = stage == 0 ? cvdc::CapturePhase::Preliminary : cvdc::CapturePhase::Final;
                for (;;)
                {
                    {
                        std::lock_guard lock(g_mutex);
                        ThrowIfCancelledLocked("capture cancelled");
                    }
                    const auto result = cvdc::PollFrameReadback(frame, error);
                    if (result == cvdc::ReadbackResult::FenceTimedOut)
                    {
                        phase = cvdc::CapturePhase::GpuReadback;
                        throw CaptureAbort(cvdc::CaptureStatus::TimedOut, error);
                    }
                    if (result == cvdc::ReadbackResult::TimedOut) throw CaptureAbort(cvdc::CaptureStatus::TimedOut, error);
                    if (result == cvdc::ReadbackResult::Failed) throw std::runtime_error(error);
                    if (result == cvdc::ReadbackResult::Ready) break;
                    std::unique_lock lock(g_mutex);
                    g_changed.wait_for(lock, std::chrono::milliseconds(5), [] { return g_stop || g_cancel; });
                }
                LogCaptureGpuMemory(job,frame,stage==0);
                if (stage == 1) {
                    ConfirmFinalGameplayGate();
                    RequireDatasetScene(job,frame);
                    if (const auto rejection=ExcludedCrowdReason(frame); !rejection.empty()) {
                        std::lock_guard lock(g_mutex);
                        ThrowIfCancelledLocked("capture cancelled after GPU readback");
                        throw CaptureAbort(frame.verifiedPreparedBodyPixels?cvdc::CaptureStatus::ExcludedBody:cvdc::CaptureStatus::ExcludedCrowd,rejection);
                    }
                }
                const auto now = GetTickCount64();
                const bool restartPreliminary = work.NeedsPreliminary();
                // Final readback closes the animation observation. A pose
                // retry must restart the preliminary stage and create a fresh
                // watch, rather than reusing the completed epoch/graph pose.
                const auto pendingMaskReasons=PendingMaskReasons(frame,job.selection.rejectMissingRendererId);
                if (stage == 1 && work.mask && finalRetries < retryFrames.size() &&
                    now + (restartPreliminary ? 1500u : 250u) < deadline && pendingMaskReasons) {
                    ++finalRetries;
                    retryFrames[maskRetries] = frame.frame;
                    retryReasons[maskRetries++] = pendingMaskReasons;
                    g_logger->InfoF(g_handle,"Mask final retry: request=%ls frame=%llu attempt=%u restart_preliminary=%u reason_mask=0x%X",
                        job.id.c_str(),frame.frame,maskRetries,unsigned(restartPreliminary),pendingMaskReasons);
                    if(pendingMaskReasons&EmptyRegistryRetryReason) {
                        std::ostringstream diagnostics;
                        AppendEmptyRegistryDiagnostics(diagnostics,frame);
                        g_logger->InfoF(g_handle,"Empty renderer ID registry retry: request=%ls frame=%llu%s",
                            job.id.c_str(),frame.frame,diagnostics.str().c_str());
                    }
                    frame = {};
                    if (restartPreliminary) {
                        cvdc::EndRootPoseObservation();
                        cvdc::CancelFrameReadback();
                        stage = 0;
                    }
                    WaitForRearm(deadline,now+100,restartPreliminary);
                    continue;
                }
                if (stage != 0)
                {
                    if (const auto rejection = MissingRendererIdReason(job.selection, frame); !rejection.empty())
                    {
                        std::lock_guard lock(g_mutex);
                        ThrowIfCancelledLocked("capture cancelled after GPU readback");
                        throw CaptureAbort(cvdc::CaptureStatus::MissingRendererId, rejection);
                    }
                    using enum cvdc::CaptureOutput;
                    if(work.skinning && (job.selection.Has(Pose2d) || job.selection.Has(Pose3d)) &&
                       frame.instances.skinningWatchResult==0 && frame.instances.skinningSourceWatchResult==0) {
                        size_t outside=0;
                        for(const auto& target:frame.instances.targets)
                            if(VisibleNpc(target) && !cvdc::NpcInSkinningWatch(frame.instances,target.npcId)) {
                                ++outside;LogOutsideWatch(job,frame,target);
                            }
                        if(outside && finalRetries<retryFrames.size() && now+1500u<deadline) {
                            // Carry identities alone into a new preliminary capture. A streaming
                            // generation change must not let a previous identity force a new one.
                            const auto required=std::max(forcedNpcIds.capacity(),forcedNpcIds.size()+outside);
                            if(!cvdc::ReserveCaptureDiagnosticBytes(frame.frame,required*sizeof(cvdc::NpcScopeIdentity)))
                                throw std::runtime_error("pose scope retry identity budget exceeded");
                            forcedNpcIds.reserve(required);
                            if(forcedNpcIds.capacity()>required && !cvdc::ReserveCaptureDiagnosticBytes(frame.frame,
                                (forcedNpcIds.capacity()-required)*sizeof(cvdc::NpcScopeIdentity)))
                                throw std::runtime_error("pose scope retry identity allocation exceeds the CPU budget");
                            for(const auto& target:frame.instances.targets)
                                if(VisibleNpc(target) && !cvdc::NpcInSkinningWatch(frame.instances,target.npcId)) {
                                    const auto* identity=WatchScopeMember(frame.instances.watchScope.final,target.npcId);
                                    if(!identity || !identity->registrationGeneration)
                                        throw std::runtime_error("pose scope retry requires the captured NPC registration generation");
                                    const auto existing=std::ranges::lower_bound(forcedNpcIds,target.npcId,std::ranges::less{},&cvdc::NpcScopeIdentity::npcId);
                                    if(existing!=forcedNpcIds.end() && existing->npcId==target.npcId)
                                        existing->registrationGeneration=identity->registrationGeneration;
                                    else forcedNpcIds.insert(existing,{target.npcId,identity->registrationGeneration});
                                    g_logger->InfoF(g_handle,"Pose scope retry identity: request=%ls frame=%llu npc_id=%llu registration_generation=%llu",
                                        job.id.c_str(),frame.frame,target.npcId,identity->registrationGeneration);
                                }
                            std::ranges::sort(forcedNpcIds,std::ranges::less{},&cvdc::NpcScopeIdentity::npcId);
                            poseScopeRetryFrame=frame.frame;++finalRetries;
                            g_logger->InfoF(g_handle,"Pose scope retry: request=%ls frame=%llu outside_watch=%zu total_retries=%u deadline_ms=%llu",
                                job.id.c_str(),frame.frame,outside,finalRetries,deadline);
                            frame={};
                            cvdc::EndRootPoseObservation();
                            cvdc::CancelFrameReadback();
                            stage=0;
                            WaitForRearm(deadline,now+100,true);
                            continue;
                        }
                    }
                }
                // Visibility is known only after the native mask and depth-gated
                // post mask are read. Ask Running update for static data of these IDs.
                if (!work.NeedsPreliminary())
                {
                    if (work.mask || work.rendererId) cvdc::CancelNpcInstanceCapture();
                    break;
                }
                if (!cvdc::RequestVisibleNpcRigs(frame.frame, frame.instances.targets, stage == 0, work.rawPose, work.skinning,
                    stage==0?std::span<const cvdc::NpcScopeIdentity>(forcedNpcIds):std::span<const cvdc::NpcScopeIdentity>{}))
                    throw std::runtime_error("cannot queue visible NPC rig inventory for captured identities");
                if (stage != 0) phase = cvdc::CapturePhase::RigInventory;
                const auto rigDeadline = stage == 0 ? deadline : GetTickCount64() + 5000;
                while (!cvdc::TakeVisibleNpcRigs(frame.frame, frame.instances.rigs))
                {
                    std::unique_lock lock(g_mutex);
                    ThrowIfCancelledLocked("capture cancelled before static rig collection");
                    if (GetTickCount64() >= rigDeadline)
                    {
                        lock.unlock();
                        cvdc::CancelNpcInstanceCapture();
                        frame.instances.rigs.status = "game_thread_collection_timeout";
                        if (stage == 0) throw CaptureAbort(cvdc::CaptureStatus::TimedOut, "preliminary visibility could not register root observation before the selection deadline");
                        break; // Preserve the completed images and explicitly report missing static data.
                    }
                    g_changed.wait_for(lock, std::chrono::milliseconds(5), [] { return g_stop || g_cancel; });
                }
                if (stage == 0)
                {
                    if (frame.instances.rigs.status != "completed")
                        throw std::runtime_error("preliminary pose observation preparation failed on game thread");
                    g_logger->InfoF(g_handle, "Preliminary visibility frame=%llu complete; requested pose observation prepared; preliminary images are not saved.", frame.frame);
                    phase = cvdc::CapturePhase::Observation;
                    WaitForRearm(deadline,0,false);
                    frame = {}; // Release preliminary CPU images/definitions before reading the final pair.
                }
                ++stage;
            }
            if (work.NeedsPreliminary()) {
                cvdc::EndRootPoseObservation();
                cvdc::NoteCapturePoseRetirement();
            }
            frame.rendererIdRetryCount = maskRetries;
            frame.rendererIdRetriedFrames = retryFrames;
            frame.rendererIdRetryReasons = retryReasons;
            frame.poseScopeRetryFrame=poseScopeRetryFrame;
            PoseOverlay poseOverlay;
            if(work.skinning)
            {
                using enum cvdc::CaptureOutput;
                phase=cvdc::CapturePhase::PoseValidation;
                const auto visibility=SkinningVisibilitySummary(frame.instances);
                g_logger->InfoF(g_handle,"Skinning visibility: request=%ls preliminary_frame=%llu final_frame=%llu candidates=%zu preliminary_visible=%zu final_visible=%zu newly_visible=%zu newly_visible_watched=%zu outside_watch=%zu watch_epoch=%llu excluded_sources=%zu watch=%d source_watch=%d.",
                    job.id.c_str(),frame.instances.skinningPreliminaryFrame,frame.frame,frame.instances.skinningObservedNpcIds.size(),
                    frame.instances.skinningPreliminaryVisibleNpcIds.size(),visibility.finalVisible,visibility.newlyVisible,visibility.newlyVisibleWatched,
                    visibility.outsideWatch,frame.instances.skinningWatchEpoch,frame.instances.skinningSourceRejections.size(),frame.instances.skinningWatchResult,frame.instances.skinningSourceWatchResult);
                poseOverlay=MakePoseOverlay(frame,job.selection.Has(PoseCheck),job.selection.Has(Pose2d),job.selection.Has(SkinningDetails));
                RequireCompletePose(job,frame,poseOverlay);
            }
            phase = cvdc::CapturePhase::Writing;
            {
                std::lock_guard lock(g_mutex);
                ThrowIfCancelledLocked("capture cancelled before disk write");
            }
            SaveCapture(job, frame, poseOverlay);
            status = cvdc::CaptureStatus::Saved;
        }
        catch (const CaptureAbort& e)
        {
            status = e.status;
            g_logger->InfoF(g_handle, "Capture ended: request=%ls phase=%s: %s", job.id.c_str(), PhaseName(phase), e.what());
        }
        catch (const std::exception& e)
        {
            if (phase == cvdc::CapturePhase::Writing) status = cvdc::CaptureStatus::StorageUnavailable;
            g_logger->ErrorF(g_handle, "RGB/depth capture failed: request=%ls phase=%s: %s", job.id.c_str(), PhaseName(phase), e.what());
        }
        catch (...)
        {
            if (phase == cvdc::CapturePhase::Writing) status = cvdc::CaptureStatus::StorageUnavailable;
            g_logger->ErrorF(g_handle, "RGB/depth capture failed unexpectedly: request=%ls phase=%s", job.id.c_str(), PhaseName(phase));
        }
        if (status != cvdc::CaptureStatus::Saved)
        {
            cvdc::EndRootPoseObservation();
            cvdc::CancelFrameReadback();
        }
        g_logger->InfoF(g_handle, "Capture outcome: request=%ls phase=%s status=%u elapsed_ms=%llu",
            job.id.c_str(), PhaseName(phase), unsigned(status), GetTickCount64() - job.accepted);
        std::lock_guard lock(g_mutex);
        g_outcome = cvdc::CaptureOutcome{job.source, status, phase};
        g_job.reset();
        g_busy = false;
        g_cancel = false;
        g_cancelStatus=cvdc::CaptureStatus::Cancelled;
        g_publishing = false;
        if (g_limitAfterPublication)
        {
            g_storageLimit = *g_limitAfterPublication;
            g_limitAfterPublication.reset();
        }
        g_rearm = Rearm::Idle;
        g_rearmNotBefore = 0;
        g_rearmPreliminary = false;
    }
}
}

namespace cvdc
{
CaptureWork PlanCapture(const CaptureSelection& selection, bool preliminary)
{
    using enum CaptureOutput;
    CaptureWork work;
    if (preliminary)
    {
        work.images[1] = work.images[3] = work.mask = work.postVisibility = true;
        // The preliminary visible set is the same union that the final pose
        // must cover, including a selected native ID evaluated after DLSS.
        work.rendererIdRequested=work.rendererId=selection.Has(RendererId)||selection.Has(PostRendererId);
        work.postRendererIdVisibility=work.rendererId;
        return work;
    }
    work.images = {selection.Has(NativeRgb), selection.Has(NativeDepth),
        selection.Has(PostRgb), selection.Has(PostDepth)};
    work.rawPose = selection.Has(RawPose);
    work.skinningDetails = selection.Has(SkinningDetails);
    work.skinning = selection.Has(Pose2d) || selection.Has(Pose3d) || selection.Has(PoseCheck) || work.skinningDetails;
    work.maskDetails = selection.Has(MaskDetails);
    work.postMaskImage = selection.Has(PostMask) || selection.Has(PoseCheck) || work.skinningDetails;
    work.postVisibility = work.postMaskImage || work.skinning || work.rawPose || work.maskDetails;
    work.postRendererId = selection.Has(PostRendererId);
    work.rendererIdRequested = selection.Has(RendererId) || work.postRendererId;
    work.postRendererIdVisibility=work.rendererIdRequested && (work.postRendererId || work.NeedsPreliminary());
    work.postRendererIdImage=work.postRendererId || (work.postRendererIdVisibility && (selection.Has(PoseCheck)||work.skinningDetails));
    work.postVisibility |= work.postRendererIdVisibility;
    // The independently depth-resolved native replay also certifies original
    // ID tags whose coarse raster depth is not a fine-pixel measurement.
    const bool npcOutputs=selection.Has(NativeMask) || work.postVisibility || work.maskDetails || work.rendererIdRequested;
    // The mechanical exclusion rule needs a current native pixel even for
    // RGB/depth-only datasets. Other output dependencies remain conditional.
    work.mask = true;
    // The final renderer IDs also identify proven, excluded animated crowd.
    // This does not opt the user into saving any unselected ID image.
    work.excludedCrowdFilter=npcOutputs;
    work.rendererId=work.rendererIdRequested || work.excludedCrowdFilter;
    work.depthAudit = selection.Has(ModifyDepth);
    work.projection = selection.Has(Pose2d) || selection.Has(PoseCheck) ||
        selection.Has(CameraCheck) || selection.Has(CameraDetails) || work.skinningDetails || work.depthAudit;
    work.camera = work.projection || selection.Has(Pose3d);
    work.dlssInput = selection.Has(DlssInput);
    work.depthJournal = selection.Has(DepthJournal);
    work.images[1] = true;
    work.images[2] = work.images[2] || selection.Has(CameraCheck) || selection.Has(PoseCheck);
    work.images[3] = work.images[3] || work.postVisibility || selection.Has(CameraCheck) || work.postRendererId;
    return work;
}

bool InitializeCapture(RED4ext::v1::PluginHandle handle, const RED4ext::v1::Logger& logger)
{
    g_handle = handle;
    g_logger = &logger;
    g_reference = {};
    PWSTR localAppData = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, KF_FLAG_DEFAULT, nullptr, &localAppData)))
    {
        logger.Error(handle, "RGB/depth capture unavailable: cannot locate LocalAppData.");
        return false;
    }
    try
    {
        g_root = fs::path(localAppData) / L"CyberpunkVisionDataCollector" / L"captures";
        CoTaskMemFree(localAppData);
        localAppData = nullptr;
        g_stop = g_busy = g_cancel = g_publishing = g_storageReady = g_storageFailed = false;
        g_cancelStatus=CaptureStatus::Cancelled;
        g_captureGate=CaptureGate::CarryStateUnavailable;
        g_gateRevision=0;
        g_storageLimit = DefaultStorageLimit;
        g_limitAfterPublication.reset();
        g_job.reset(); g_outcome.reset();
        g_worker = std::thread(&Worker);
        logger.InfoWF(handle, L"RGB/depth output root: %ls", g_root.c_str());
        return true;
    }
    catch (...)
    {
        CoTaskMemFree(localAppData);
        logger.Error(handle, "RGB/depth capture unavailable: worker initialization failed.");
        return false;
    }
}

const std::filesystem::path& CaptureOutputDirectory()
{
    return g_root;
}

CaptureRequest RequestCapture(CaptureSource source, const CaptureSelection& selection)
{
    std::lock_guard lock(g_mutex);
    if (selection.Empty()) return CaptureRequest::EmptySelection;
    if (g_storageFailed || !g_storageLimit) return CaptureRequest::StorageUnavailable;
    if (!g_storageReady || g_stop || !g_worker.joinable()) return CaptureRequest::Unavailable;
    if (g_busy || g_outcome) return CaptureRequest::Busy;
    if (g_captureGate!=CaptureGate::Ready) return CaptureRequest::GameplayBlocked;
    try
    {
        std::string retirementError;
        if (!FrameReadbackGpuRetired(retirementError)) {
            if (retirementError.empty()) return CaptureRequest::Busy;
            g_logger->ErrorF(g_handle, "RGB/depth request rejected: %s.", retirementError.c_str());
            return CaptureRequest::Unavailable;
        }
        if (!RootPoseObservationRetired()) return CaptureRequest::Busy;
        CaptureJob job{NewId(), selection, source, GetTickCount64()};
        const auto final = PlanCapture(selection, false);
        const bool preliminary = final.NeedsPreliminary();
        const auto work = preliminary ? PlanCapture(selection, true) : final;
        std::string error;
        if (!ArmFrameReadback(job.accepted + SelectionTimeout, !preliminary, work, error))
        {
            g_logger->ErrorF(g_handle, "RGB/depth request rejected: %s.", error.c_str());
            return CaptureRequest::Unavailable;
        }
        g_job = std::move(job);
        g_busy = true;
        g_cancel = false;
        g_cancelStatus=CaptureStatus::Cancelled;
        g_logger->InfoF(g_handle, "Capture requested: %ls source=%u preliminary=%u at_ms=%llu", g_job->id.c_str(), unsigned(source), unsigned(preliminary), g_job->accepted);
        g_changed.notify_one();
        return CaptureRequest::Accepted;
    }
    catch (const std::exception& e) { g_logger->ErrorF(g_handle, "RGB/depth request failed: %s.", e.what()); }
    return CaptureRequest::Unavailable;
}

void UpdateCapture()
{
    std::lock_guard lock(g_mutex);
    if (!g_busy || g_stop || g_cancel || g_rearm != Rearm::Pending) return;
    if (GetTickCount64() < g_rearmNotBefore) return;
    const auto deadline = g_job->accepted + SelectionTimeout;
    try
    {
        std::string retirementError;
        if (!FrameReadbackGpuRetired(retirementError)) {
            if (retirementError.empty()) {
                g_rearmError = "previous capture GPU retirement did not complete before the selection deadline";
                return;
            }
            g_rearmError = std::move(retirementError);
            g_rearm = Rearm::Failed;
            g_changed.notify_one();
            return;
        }
        if (g_rearmPreliminary) {
            if (!RootPoseObservationRetired()) return;
        } else if (!RootPoseObservationReady() && GetTickCount64() < deadline - FinalArmingWindow) return;
        g_rearm = ArmFrameReadback(deadline, !g_rearmPreliminary, PlanCapture(g_job->selection, g_rearmPreliminary), g_rearmError) ? Rearm::Ready : Rearm::Failed;
    }
    catch (const std::exception& e) { g_rearmError = e.what(); g_rearm = Rearm::Failed; }
    catch (...) { g_rearmError = "final frame arming failed on game thread"; g_rearm = Rearm::Failed; }
    g_changed.notify_one();
}

std::optional<CaptureOutcome> TakeCaptureOutcome()
{
    std::lock_guard lock(g_mutex);
    auto outcome = g_outcome;
    g_outcome.reset();
    return outcome;
}

void SetCaptureStorageLimit(uint64_t limitBytes)
{
    std::lock_guard lock(g_mutex);
    // Once the worker commits to the rename, apply edits at the next boundary.
    // This keeps the game thread off the filesystem while ordering the two operations.
    if (g_publishing) g_limitAfterPublication = limitBytes;
    else g_storageLimit = limitBytes;
}

bool CancelCapture()
{
    std::lock_guard lock(g_mutex);
    if (!g_busy || g_publishing || g_cancel) return false;
    g_cancel = true;
    g_cancelStatus=CaptureStatus::Cancelled;
    g_changed.notify_one();
    return true;
}

void ObserveCaptureGate(CaptureGate gate)
{
    std::lock_guard lock(g_mutex);
    g_captureGate=gate;
    ++g_gateRevision;
    if(g_busy && !g_publishing && !g_cancel && gate!=CaptureGate::Ready) {
        g_cancel=true;
        g_cancelStatus=GateStatus(gate);
    }
    if(g_busy)g_changed.notify_all();
}

bool CaptureNeedsGateObservation()
{
    std::lock_guard lock(g_mutex);
    return g_busy && !g_publishing;
}

void ShutdownCapture()
{
    {
        std::lock_guard lock(g_mutex);
        g_stop = true;
        g_changed.notify_one();
    }
    if (g_worker.joinable()) g_worker.join();
    ShutdownFrameReadback();
}
}

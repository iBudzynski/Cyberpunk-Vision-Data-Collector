#pragma once

#include "capture.hpp"
#include "render_collector.hpp"
#include <rg_host.h>

#include <cstdint>
#include <array>
#include <string>
#include <vector>

struct rg_host;

namespace cvdc
{
// 2.5 graph: this member precedes ApplyDLSS/FSR/XeSS/TXAA and DoF_MotionBlur.
// Capture before Streamline setup and the engine's later preparation of upscaler inputs.
inline constexpr char PreCaptureNode[] = "CRenderNode_SetStreamlineConstants";
inline constexpr char PreCaptureStage[] = "before CRenderNode_SetStreamlineConstants";
// Own node follows the last upscaler in TXAA_Blurs, on the pre-copy's list.
inline constexpr char PostCaptureNode[] = "CRenderNode_ApplyTXAA";
inline constexpr char PostCaptureStage[] = "after CRenderNode_ApplyTXAA in TXAA_Blurs";

struct FrameImage
{
    uint32_t width = 0, height = 0;
    uint32_t sourceFormat = 0, footprintFormat = 0, fileFormat = 0;
    uint32_t rowBytes = 0, gpuRowPitch = 0;
    std::vector<uint8_t> pixels;
};
struct FramePair
{
    FrameImage rgb, depth;
    CaptureCamera camera;
};
struct MaskComparison {
    static constexpr size_t StateCount = static_cast<size_t>(MaskOwnerState::Count);
    std::array<std::array<uint64_t,StateCount>,StateCount> pixels{};
    uint64_t samePositiveLabel = 0, conflictingPositiveLabels = 0;
};
struct CoverageMaterialComparison {
    bool replayEvaluated=false, rendererIdEvaluated=false, nativeDepthEvaluated=false, postDepthEvaluated=false;
    uint32_t deltaPixels=0;
    // Delta pixels by final owner: same label, zero, uncertain, other label.
    std::array<uint32_t,4> replayDeltaLabels{}, rendererIdDeltaLabels{};
    uint32_t nativeDepthCompared=0, nativeDepthExact=0, nativePositiveExact=0, nativeClearExact=0;
    uint32_t deltaNativeExact=0, deltaNativePositiveExact=0, deltaNativeClearExact=0;
    uint64_t postMappedDeltaPositive=0, postDepthAgreed=0;
};
struct BackgroundTagPixelStats {
    uint32_t tag=0;
    uint64_t pixels=0,sceneDepthBitMatches=0,positiveDepthBitMatches=0;
};
struct CapturedFrame
{
    RootPoseCapture poses;
    FramePair preDlss, postDlss;
    FrameImage modifyDepthInput, modifyDepthDifference;
    std::vector<uint32_t> modifyDepthConstants;
    rg_depth_trace_info depthTrace{sizeof(rg_depth_trace_info)};
    std::vector<rg_depth_write_event> depthWrites;
    std::vector<rg_depth_trace_node> depthTraceNodes;
    FrameImage dlssInputDepth; // Actual tagged depth at internal resolution, separate from geometry depth.
    NpcInstanceCapture instances; // Includes owned static rig inventory; writer joins visible mask labels by NPC ID.
    FrameImage npcMask; // Native visible mask, preserved for validation.
    FrameImage npcMaskPostDlss;
    uint64_t postMaskCandidates = 0, postMaskVisible = 0, postMaskRejected = 0;
    uint64_t postDepthCompared = 0, postDepthMatched = 0;
    rg_mask_info maskInfo{sizeof(rg_mask_info)};
    rg_mask_draw_diagnostics maskDiagnostics{sizeof(rg_mask_draw_diagnostics)};
    std::vector<rg_mask_skip> maskSkips;
    std::vector<rg_mask_replay> maskReplays;
    rg_renderer_probe_info rendererProbe{sizeof(rg_renderer_probe_info)};
    std::vector<rg_renderer_probe_draw> rendererProbeDraws;
    rg_renderer_hair_source hairSource{sizeof(rg_renderer_hair_source), RG_HAIR_DRAW_NOT_OBSERVED};
    FrameImage hairSourceImage;
    rg_renderer_id_mask_info rendererId{sizeof(rg_renderer_id_mask_info)};
    rg_renderer_id_depth_proof rendererIdDepthProof{sizeof(rg_renderer_id_depth_proof)};
    rg_renderer_id_empty_observation rendererIdEmpty{sizeof(rg_renderer_id_empty_observation)};
    bool rendererIdEmptyAccepted=false;
    const char* rendererIdEmptyPolicy="not_requested";
    rg_renderer_id_diagnostic_info rendererIdDiagnostics{sizeof(rg_renderer_id_diagnostic_info)};
    rg_renderer_id_binding_diagnostics rendererIdBindingDiagnostics{sizeof(rg_renderer_id_binding_diagnostics)};
    std::vector<rg_renderer_id_skip_variant_v4> rendererIdSkippedVariants;
    rg_renderer_id_preparation_info rendererIdPreparation{sizeof(rg_renderer_id_preparation_info)};
    std::vector<rg_renderer_id_preparation_row_v2> rendererIdPreparationRows;
    rg_renderer_id_transparent_info_v2 rendererIdTransparent{{sizeof(rg_renderer_id_transparent_info_v2)}};
    std::vector<rg_renderer_id_transparent_row_v2> rendererIdTransparentRows;
    rg_transparent_mask_info transparentMask{sizeof(rg_transparent_mask_info)};
    rg_transparent_mask_diagnostics transparentDiagnostics{sizeof(rg_transparent_mask_diagnostics)};
    std::vector<rg_transparent_mask_attempt> transparentAttempts;
    const char* transparentDiagnosticsStatus="not_requested";
    FrameImage transparentCompositionProof;
    const char* transparentCompositionProofStatus="not_requested";
    std::array<rg_transparent_mask_slot,RG_TRANSPARENT_MASK_CAPACITY> transparentSlots{};
    const char* transparentStatus="not_requested";
    const char* transparentColorStatus="not_requested";
    uint32_t transparentSlotRows=0, transparentCompletedSlots=0, transparentVerifiedSlots=0, transparentAllowedSlots=0;
    uint64_t transparentGeometryObservations=0, transparentCandidateObservations=0, transparentColorMatches=0, transparentConflictingPixels=0;
    uint64_t transparentNativePixels=0, transparentReplayChanged=0, transparentIdChanged=0;
    uint64_t transparentPostCandidates=0, transparentPostAccepted=0, transparentPostRejected=0;
    uint64_t transparentPostConflictingPixels=0;
    uint64_t transparentPostReplayChanged=0, transparentPostIdChanged=0;
    bool transparentNativeCompared=false, transparentPostCompared=false;
    MaskComparison transparentNativeComparison, transparentPostComparison;
    std::vector<uint8_t> transparentUnderlyingMechanical;
    int32_t coverageResult=RG_E_UNAVAILABLE;
    rg_coverage_diagnostic_info coverageInfo{sizeof(rg_coverage_diagnostic_info)};
    int32_t srvRegistryResult=RG_E_UNAVAILABLE;
    rg_srv_registry_stats_v2 srvRegistry{sizeof(rg_srv_registry_stats_v2)};
    std::vector<rg_coverage_draw_row_v2> coverageRows;
    rg_coverage_vrs_info coverageVrs{sizeof(rg_coverage_vrs_info)};
    std::vector<rg_coverage_vrs_row> coverageVrsRows;
    rg_coverage_vrs_map_info coverageVrsMaps{sizeof(rg_coverage_vrs_map_info)};
    std::vector<rg_coverage_vrs_map_link> coverageVrsMapLinks;
    std::vector<rg_coverage_vrs_map_evidence> coverageVrsMapEvidence;
    std::vector<rg_dither_evidence> ditherEvidence;
    rg_dither_state_info ditherStateInfo{sizeof(rg_dither_state_info)};
    std::vector<rg_dither_state_row> ditherStateRows;
    rg_dither_upload_info ditherUploadInfo{sizeof(rg_dither_upload_info)};
    std::vector<rg_dither_upload_row> ditherUploadRows;
    std::array<rg_coverage_material_probe_summary,RG_COVERAGE_MATERIAL_PROBE_CAPACITY> coverageMaterialProbes{};
    std::array<CoverageMaterialComparison,RG_COVERAGE_MATERIAL_PROBE_CAPACITY> coverageMaterialComparisons{};
    rg_renderer_id_scheduler_info rendererIdScheduler{sizeof(rg_renderer_id_scheduler_info)};
    std::array<uint64_t,2> rendererIdRetriedFrames{};
    std::array<uint32_t,2> rendererIdRetryReasons{};
    uint32_t rendererIdRetryCount = 0;
    uint64_t poseScopeRetryFrame = 0;
    FrameImage rendererIdImage, rendererIdPostDlss, rendererIdRawImage, materialRecoveryImage;
    rg_mask_material_recovery_info materialRecovery{sizeof(rg_mask_material_recovery_info)};
    uint64_t materialRecoveryProofPixels=0, rendererIdMaterialRecovered=0, rendererIdReplayClearUnproved=0;
    rg_renderer_id_depth_owner_observation depthOwner{sizeof(rg_renderer_id_depth_owner_observation)};
    rg_mask_depth_owner_replay_info depthOwnerReplay{sizeof(rg_mask_depth_owner_replay_info)};
    FrameImage depthOwnerRawImage,depthOwnerReplayImage;
    const char* depthOwnerStatus="not_requested";
    uint64_t depthOwnerProofPixels=0,depthOwnerRawPositive=0,depthOwnerRawExact=0;
    uint64_t depthOwnerClearExactReplay=0,depthOwnerClearExactRaw=0,depthOwnerClearDifferentRaw=0;
    uint64_t postDepthOwnerRecovered=0,postDepthOwnerRejected=0;
    bool depthOwnerReplayCopyOmitted=false,depthOwnerRawFileOmitted=false,depthOwnerReplayFileOmitted=false;
    bool rendererIdRawBudgetOmitted=false;
    bool rendererIdOwnerRaw=false, backgroundTagHistogramTruncated=false;
    bool excludedCrowdEvidenceAvailable=false;
    const char* excludedCrowdEvidenceStatus="not_requested";
    rg_renderer_id_depth_proof excludedCrowdDepthProof{sizeof(rg_renderer_id_depth_proof)};
    uint64_t excludedCrowdTagPixels=0, verifiedExcludedCrowdPixels=0;
    uint32_t firstExcludedCrowdTag=0;
    uint64_t preparedBodyTagPixels=0, verifiedPreparedBodyPixels=0;
    uint32_t firstPreparedBodyTag=0;
    std::vector<BackgroundTagPixelStats> backgroundTagPixels;
    bool postRendererIdEvaluated=false;
    MaskComparison rawNativeComparison, resolvedNativeComparison, postComparison;
    uint64_t rendererIdUnknownPixels = 0;
    uint64_t rendererIdCandidates = 0, rendererIdDepthMatched = 0;
    uint64_t rendererIdReplayNearer = 0, rendererIdReplayFarther = 0;
    uint64_t rendererIdNearerScene = 0, rendererIdFartherScene = 0, rendererIdInvalidDepth = 0;
    uint64_t postRendererIdCandidates = 0, postRendererIdAccepted = 0, postRendererIdRejected = 0;
    uint64_t postRendererIdUnknownPixels = 0;
    uint64_t maskCandidatePixels = 0, maskVisiblePixels = 0, maskAmbiguousPixels = 0;
    uint32_t maskSparseEntries = 0, maskSparseFlags = 0;
    rg_vram_stats nativeGpuMemory{}, postGpuMemory{}, readbackGpuMemory{};
    uint64_t retireAfter = 0;
    uint64_t previousRetireAfter = 0, previousReaped = 0;
    uint64_t frame = 0, completedFence = 0, marker = 0;
    uint32_t view = 0, copyMask = 0;
    CaptureWork executed;
    rg_camera_depth depthProof{sizeof(rg_camera_depth)};
};
enum class ReadbackResult { Waiting, Ready, Failed, TimedOut, FenceTimedOut };
void RegisterFrameReadback(const rg_host* host);
bool ArmFrameReadback(uint64_t selectionDeadline, bool finalCapture, const CaptureWork& work, std::string& error);
// Polls the host's already reaped fence and any previous skinning retirement.
// Called from Running update before admitting another attempt; never waits.
// False with an empty error means pending. A nonempty error is terminal.
bool FrameReadbackGpuRetired(std::string& error);
// The final pose inventory can outlive image readback. Record the retirement
// marker again after the worker stops that observation.
void NoteCapturePoseRetirement();
// Called only by the capture worker. No mapping or row copies on the game thread.
ReadbackResult PollFrameReadback(CapturedFrame& frame, std::string& error);
void CancelFrameReadback();
void ShutdownFrameReadback();
}

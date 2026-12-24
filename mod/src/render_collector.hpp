#pragma once

#include <string_view>
#include <rg_host.h>
#include "game_collector.hpp"

#include <RED4ext/Common.hpp>
#include <RED4ext/Api/v1/Logger.hpp>
#include <array>
#include <span>
#include <limits>
#include <string>
#include <vector>

namespace RED4ext { struct Box; struct WorldTransform; }

namespace cvdc
{
void InitializeRenderCollector(RED4ext::v1::PluginHandle handle, const RED4ext::v1::Logger& logger);
void ShutdownRenderCollector();
void SetRendererIdPrewarm(uint32_t modes);
void ClearRendererIdEntityKind();
struct NpcInstanceRange
{
    uint32_t first = 0, count = 0, ownerStatus = 0;
    int32_t proxy = 0;
    uint64_t npcId = 0, meshHash = 0, ownerGeneration = 0;
    RenderOwnerIdentity excludedOwner;
};
struct NpcInstanceDraw
{
    uint64_t hostFrame = 0, drawId = 0, batchGeneration = 0, nodeHash = 0;
    uint32_t engineFrame = 0, view = UINT32_MAX, flags = 0;
    uint32_t kind = 0, vertexCount = 0, instanceCount = 0, startInstance = 0, mapped = 0;
    std::vector<NpcInstanceRange> ranges;
};
enum class MaskOwnerState : size_t { Zero, Uncertain, DepthRejected, Positive, Count };
struct MaskLabelComparison {
    uint64_t sameOwner = 0, conflictingReplay = 0, conflictingRendererId = 0;
    std::array<uint64_t,3> replayWithIdState{}, idWithReplayState{};
};
struct NpcMaskTarget {
    uint32_t label = 0;
    uint64_t npcId = 0, nativePixels = 0, postPixels = 0, rendererIdPixels = 0, postRendererIdPixels = 0;
    uint64_t idMaterialRecovered=0;
    uint64_t idClearDepthOwnerProved=0,idClearDepthOwnerRawExact=0;
    uint64_t idPostDepthOwnerRecovered=0,idPostDepthOwnerRejected=0;
    // Coverage differences against the independently depth-resolved replay.
    uint64_t idZeroClear = 0, idZeroBackgroundMatch = 0, idZeroBackgroundMismatch = 0, idZeroInvalidDepth = 0, idRawUnknown = 0;
    uint64_t idZeroClearUnproved=0;
    uint64_t idPostZeroFromNative = 0, idPostZeroWithDepthMatch = 0;
    std::array<uint64_t,3> idZeroXCompared{}, idZeroXRepeated{}, idZeroYCompared{}, idZeroYRepeated{};
    MaskLabelComparison rawNativeComparison, resolvedNativeComparison, postComparison;
    uint64_t idNativeDepthRejected=0, idPostDepthRejected=0, replayPostDepthRejected=0;
    uint64_t registrationGeneration=0;
    NpcDatasetKind datasetKind=NpcDatasetKind::Unknown;
    NpcTypeEvidence typeEvidence=NpcTypeEvidence::None;
    int32_t npcType=-1;
    rig_profile::MechanicalRig mechanicalRig=rig_profile::MechanicalRig::None;
};
// Replay remains an independent image. Either depth-gated post result makes
// this NPC visible for requested rig/pose outputs, without modifying labels.
constexpr bool VisibleNpc(const NpcMaskTarget& target) noexcept {
    return target.postPixels!=0 || target.postRendererIdPixels!=0;
}
struct SkinningBone
{
    uint64_t nameHash=0;
    uint32_t sourceIndex=0, meshBone=0, paletteIndex=0;
    std::array<float,3> modelPosition{};
    std::array<float,12> palette{},modelTransform{};
};
struct SkinningAttempt {
    uint64_t drawId=0;
    uint32_t status=0,reason=0,instanceSlot=UINT32_MAX,instanceStride=0;
    std::array<uint8_t,16> vsHash{};
    uint32_t worldStatus=0,worldObservationStatus=0,worldUpdatePath=0,worldBindingKind=0;
    uint32_t attachmentFlags=0,attachmentFlagsObserved=0;
    uint64_t worldPublication=0,worldConsumption=0;
};
struct SkinningSample
{
    uint64_t npcId=0, componentId=0, sequence=0, qpc=0, epoch=0, ownerGeneration=0, meshHash=0;
    uint64_t hostFrame=0, firstDraw=0, nodeHash=0;
    uint32_t updateEngineFrame=0, view=UINT32_MAX, status=0, paletteCount=0, validationStage=0;
    uint64_t sourceComponentId=0,sourceRigPathHash=0;
    bool sourceRigPinned=false,posePaletteConsistent=false;uint32_t sourceVariant=0;
    double posePaletteMaxError=0;
    uint32_t bindingReason=0, bindingChecks=0, sourceMatrixCount=0, bindingMatrixCount=0;
    uint32_t gpuStatus=0,gpuComparedMatrices=0,gpuDifferentWords=0,gpuPaletteOffset=0,gpuPaletteStride=0;
    uint64_t appendSequence=0,resolvedSequence=0,gpuDraw=0;
    uint32_t gpuCopyReason=UINT32_MAX;
    std::vector<SkinningAttempt> gpuAttempts;
    uint32_t gpuCandidateVersions=0,gpuMatchingVersions=0,gpuAppendDifferentWords=0;
    double gpuAppendMaxError=0;
    bool gpuWorldMatches=false;
    double gpuMaxError=0;
    std::array<uint8_t,16> gpuVsHash{};
    std::array<double,12> world{},skeletonWorld{};
    uint32_t skeletonWorldStatus=0,worldObservationStatus=0,worldUpdatePath=0,worldBindingKind=0;
    uint32_t worldAttachmentFlags=0,worldAttachmentFlagsObserved=0;
    uint64_t worldEvidenceDraw=0;
    uint64_t worldPublication=0,worldConsumption=0,worldSourceComponent=0,worldSourceRig=0;
    std::array<int32_t,3> sourcePositionFixed{},localPositionFixed{};
    std::array<float,4> sourceRotation{},localRotation{};
    std::vector<SkinningBone> bones;
    uint32_t sourcePoseStatus=RG_SKIN_POSE_NOT_RESOLVED;
    std::vector<rg_skinning_pose_joint> sourcePose;
};
// CPU observation events, owned copies only. Applicability never certifies a pose.
struct SkinningObservationEvent {
    uint64_t npcId=0,frame=0,drawId=0,ownerGeneration=0,meshHash=0,sequence=0;
    uint32_t kind=0,rangeIndex=UINT32_MAX,originalStatus=0,validationStage=0;
    int32_t result=0,classificationResult=RG_E_UNAVAILABLE;
    rg_skinning_draw_status draw{sizeof(rg_skinning_draw_status)};
};
struct SkinningSourceRejection {uint64_t npcId=0,componentId=0;uint32_t status=0;};
struct NpcPreliminaryOwner {uint64_t npcId=0, ownerGeneration=0;};
struct WatchCameraObservation {
    uint64_t write=0,previousWrite=0;
    bool usable=false,usedForFrustum=false;
    std::array<float,16> worldToView{};
    double margin=0;
    bool wideMotion=false;
    uint64_t observedTick=0;
};
struct NpcWatchScope {
    std::vector<NpcScopeMember> preliminary, registration, final;
    std::vector<NpcPreliminaryOwner> preliminaryOwners;
    std::vector<NpcScopeIdentity> forced;
    WatchCameraObservation preliminaryCamera, registrationCamera;
    NpcRegistryObservation preliminaryRegistry, registrationRegistry, finalRegistry;
    uint64_t observedOwnerFrame=0;
};
struct NpcInstanceCapture
{
    bool available = false, truncated = false;
    uint64_t firstFrame = 0, observedFrame = 0;
    uint32_t statusFlags = 0;
    bool registrySnapshotComplete=false,registryStable=false;
    NpcRegistryObservation registryAtArm,registryAtReadback;
    std::string status = "not_armed";
    std::vector<NpcInstanceDraw> draws;
    std::vector<NpcMaskTarget> targets;
    RenderOwnerInventory backgroundOwners;
    NpcRigCapture rigs;
    std::vector<SkinningSample> skinning;
    std::vector<SkinningObservationEvent> skinningEvents;
    std::vector<uint64_t> skinningObservedNpcIds;
    std::vector<uint64_t> skinningPreliminaryVisibleNpcIds;
    std::vector<SkinningSourceRejection> skinningSourceRejections;
    NpcWatchScope watchScope;
    uint64_t skinningPreliminaryFrame=0, skinningOutOfScopeRanges=0, skinningWatchEpoch=0;
    int32_t skinningWatchResult=0, skinningSourceWatchResult=0;
    bool skinningIncomplete=false;
    bool skinningOverflow=false;
    rg_skinning_watch_state skinningBudgetState{sizeof(rg_skinning_watch_state)};
    bool skinningBudgetStateValid=false;
};
// Main thread, candidates and sources pinned by game_collector before opening the watch.
int WatchNpcSkinning(std::span<const NpcIdentity> candidates, std::span<const NpcIdentity> preliminaryVisible,
    uint64_t preliminaryFrame, std::span<const SkinningSourceRegistration> sources,std::span<uint32_t> results,
    size_t scratchBudget);
void StopNpcSkinning(); // Stop copies before releasing the game-thread pins.
bool SkinningPinsCanRetire();
uint64_t ArmNpcInstanceCapture(uint32_t work, bool maskDetails, bool skinning, bool skinningDetails, bool preliminary); // Main thread: snapshot NPC IDs, arm next full frame.
void SelectNpcInstanceFrame(uint64_t frame); // Select the frame at the RGB/depth callback.
NpcInstanceCapture TakeNpcInstanceCapture(uint64_t frame); // Seal only after GPU readback.
// Worker queues IDs only, then polls owned data. Running update performs all engine reads.
bool RequestVisibleNpcRigs(uint64_t frame, std::span<const NpcMaskTarget> targets, bool preparePose, bool rawPose, bool skinning,
    std::span<const NpcScopeIdentity> forced={});
// Membership includes the registry generation from the final arm.
bool NpcInSkinningWatch(const NpcInstanceCapture& instances,uint64_t npcId) noexcept;
bool TakeVisibleNpcRigs(uint64_t frame, NpcRigCapture& result);
void CancelNpcInstanceCapture();
void UpdateNpcInstanceCapture(); // Main thread: release entity pins after callbacks stop.

// Observed at a capture callback, not a claim that this is the CBV bound by a draw.
struct CaptureCamera
{
    std::array<float, 628> raw{}; // cb12 on 2.5, retained for layout/jitter analysis.
    std::array<float, 16> worldToView{}, viewToWorld{}, viewToClip{};
    std::array<float, 16> depthViewToClip{};
    std::array<double, 16> depthClipToView{};
    uint64_t observedFrame = 0, write = 0, writeAfter = 0;
    uint32_t observedView = 0, bytes = 0;
    double inverseResidual = 0;
    bool available = false, usable = false, stableDuringCopy = false;
    rg_camera_evidence gpu{sizeof(rg_camera_evidence)};
    rg_camera_streamline streamline{sizeof(rg_camera_streamline)};
    rg_camera_depth dlssDepth{sizeof(rg_camera_depth)};
    std::array<double,16> gpuWorldToClip{}, outputProjection{};
    std::array<float,6> viewport{};
    double gpuProjectionError=std::numeric_limits<double>::quiet_NaN(),
        streamlineProjectionError=std::numeric_limits<double>::quiet_NaN(), streamlinePoseError=std::numeric_limits<double>::quiet_NaN();
    std::array<int32_t,3> gpuOriginFixed{};
    std::array<float,3> gpuOriginPosition{};
    std::array<double,3> positionErrors{},inversePositionErrors{},inversePositionLegacyLimits{};
    double inversePositionError=std::numeric_limits<double>::quiet_NaN();
    bool positionCompared=false,positionOriginVerified=false;
    uint32_t width=0,height=0;
    bool gpuVerified=false, streamlineVerified=false, depthLinkVerified=false, producerDepthLinkVerified=false, postDlss=false;
    const char* verificationStatus="not_evaluated";
};
CaptureCamera ReadCaptureCamera(uint64_t frame, uint32_t view);
void VerifyCaptureCameras(CaptureCamera& native, CaptureCamera& post,uint32_t nativeWidth,uint32_t nativeHeight,uint32_t postWidth,uint32_t postHeight,void* evaluationList,const void* const* capturedResources,const rg_camera_depth& depthProof);
bool UnprojectCaptureDepth(const CaptureCamera& camera, double u, double v, double depth,
    std::array<double, 3>& world);
bool ProjectCaptureWorld(const CaptureCamera& camera, const std::array<double, 3>& world,
    std::array<double, 3>& uvDepth, bool* behindCamera = nullptr);
// One copied camera block is shared by every projection in a request; this is not frame synchronization.
struct DiagnosticCamera
{
    std::array<float, 16> worldToView{};
    std::array<float, 16> viewToClip{};
    uint64_t write = 0;
    bool usable = false;
    double watchMargin = 0;
};

enum class ProjectionStatus { PotentiallyInFrame, Outside, Uncertain };
struct BoundsProjection
{
    ProjectionStatus status = ProjectionStatus::Uncertain;
    const char* reason = "camera_unavailable";
    // Unclamped normalized screen coordinates: top-left=(0,0), bottom-right=(1,1).
    std::array<double, 4> screenRect{}; // left, top, right, bottom
    bool hasScreenRect = false;
};

DiagnosticCamera LogCameraDiagnostics(RED4ext::v1::PluginHandle handle, const RED4ext::v1::Logger& logger);
BoundsProjection ProjectReferenceBounds(const DiagnosticCamera& camera, const RED4ext::Box& box,
    const RED4ext::WorldTransform& transform);

inline constexpr size_t MaxDiagnosticOverlayRects = 120; // Fits REDGraph's 4096-byte cbuffer limit.
struct DiagnosticOverlayRect
{
    uint64_t npcId;
    std::array<double, 4> rect;
    bool incomplete;
};
void ClearDiagnosticOverlay();
void SetCaptureFeedback(bool seriesActive, std::string_view message);
void SetCaptureFeedbackVisible(bool visible);
void ShowDiagnosticOverlay(std::span<const DiagnosticOverlayRect> rectangles,
    RED4ext::v1::PluginHandle handle, const RED4ext::v1::Logger& logger);

// Opaque addresses are join keys only; the render callback never dereferences game objects.
struct MeshProxyLink
{
    int32_t proxy;
    const void* entity;
    const void* component;
    uint64_t meshHash;
    uint32_t chunks;
    bool skinned;
    bool live = false;
    uint32_t frame = 0, collectedFrame = 0, collectedViews = 0;
};
struct MeshProxySnapshot
{
    std::vector<MeshProxyLink> links;
    uint64_t created = 0, destroyed = 0;
    unsigned frameQueryFailures = 0;
    bool available = false, trackingError = false;
};
MeshProxySnapshot SnapshotMeshProxyLinks();
bool ReserveCaptureDiagnosticBytes(uint64_t frame,size_t bytes);
}

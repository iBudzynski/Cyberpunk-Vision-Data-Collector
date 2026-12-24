#pragma once

#include "dataset_filter.hpp"
#include "rig_profile.hpp"

#include <RED4ext/Common.hpp>
#include <RED4ext/Api/v1/Sdk.hpp>
#include <RED4ext/Handle.hpp>
#include <RED4ext/ISerializable.hpp>
#include <array>
#include <optional>
#include <span>
#include <string>
#include <vector>
#include <rg_host.h>

namespace cvdc
{
enum class ProjectionStatus;
struct DiagnosticCamera;
// Strong handles belong only to this request. Uncertain candidates remain available to the caller.
struct NpcCandidate
{
    uint64_t id;
    RED4ext::Handle<RED4ext::ISerializable> entity;
    ProjectionStatus projection;
};
struct NpcIdentity
{
    uint64_t id;
    RED4ext::Handle<RED4ext::ISerializable> entity;
    uint64_t registrationGeneration = 0;
    NpcDatasetKind datasetKind = NpcDatasetKind::Unknown;
    NpcTypeEvidence typeEvidence = NpcTypeEvidence::None;
    int32_t npcType = -1;
    rig_profile::MechanicalRig mechanicalRig = rig_profile::MechanicalRig::None;
};
struct NpcScopeIdentity { uint64_t npcId=0, registrationGeneration=0; };
struct NpcRegistryObservation {uint64_t registerCalls=0,unregisterCalls=0;bool complete=false;};
NpcRegistryObservation ReadNpcRegistryObservation() noexcept;
// Copies of registry evidence. An ID is session-local and never an engine pointer.
struct RenderOwnerIdentity {
    uint64_t id=0, registrationGeneration=0, typeHash=0, nativeTypeHash=0;
    uint32_t kind=0;
};
enum class NpcFrustumStatus : uint8_t { NotEvaluated, CameraUnavailable, PotentiallyInFrame, Uncertain, Outside };
struct NpcScopeMember {
    uint64_t npcId=0, registrationGeneration=0;
    NpcFrustumStatus frustum=NpcFrustumStatus::NotEvaluated;
    bool watched=false;
    NpcDatasetKind datasetKind=NpcDatasetKind::Unknown;
};
// Owned, capture-local static data. No engine pointers or live poses reach the writer.
struct RigName { uint64_t hash = 0; std::string text; std::string status = "not_read"; };
struct RenderOwnerType {
    uint64_t hash=0;
    bool complete=false;
    std::vector<RigName> ancestry;
};
enum class ExcludedBodyKind : uint32_t { InstancedCrowd=1, PreparedBody=2 };
struct InstancedCrowdOwner {
    uint64_t id=0, registrationGeneration=0, meshHash=0, animationsHash=0, sampleHash=0;
    uint64_t componentId=0, sourceComponentId=0;
    ExcludedBodyKind kind=ExcludedBodyKind::InstancedCrowd;
    uint64_t templateHash=0;
};
struct RenderOwnerInventory {
    bool available=false;
    bool crowdRequested=false, crowdInventoryAvailable=false;
    size_t crowdPinnedBytes=0;
    uint64_t crowdEntityCandidates=0, crowdEntitiesUnavailable=0, crowdCatalogMeshCandidates=0;
    uint64_t preparedBodyEntityCandidates=0, preparedBodyEntitiesUnavailable=0, preparedBodyCatalogMeshCandidates=0;
    std::vector<RenderOwnerIdentity> owners;
    std::vector<RenderOwnerType> types;
    std::vector<InstancedCrowdOwner> crowdComponents;
    size_t Bytes() const noexcept;
};
struct RigTransform { std::array<float, 4> translation{}, rotation{}, scale{}; };
// A copied animation-graph output, not a claim of final skinning/render synchronization.
struct RootPoseSample
{
    uint64_t npcId = 0, componentId = 0, rigPathHash = 0, sampleId = 0;
    uint64_t qpcBegin = 0, qpcEnd = 0, calls = 0;
    uint32_t engineFrameBefore = 0, engineFrameAfter = 0, headerRigBones = 0, poseBones = 0;
    uint32_t headerStaticExtra = 0, headerDynamicExtra = 0;
    uint32_t metadataRigBones = 0, metadataStaticExtra = 0, metadataDynamicExtra = 0;
    std::vector<RigTransform> local;
    std::vector<uint64_t> runtimeNameHashes;
    std::vector<int16_t> runtimeParents;
    std::vector<RigTransform> runtimeReferenceLocal;
    std::vector<uint32_t> rigToPose; // Full rig domain: UINT32_MAX = unavailable in this sample; JSON uses null.
    std::string metadataStatus = "not_read", mappingStatus = "not_read", referenceStatus = "not_read";
    std::optional<RigTransform> trajectory;
    std::array<double, 3> worldPosition{};
    std::array<float, 4> worldRotation{};
    bool worldAvailable = false;
    std::string status = "no_sample_observed";
};
struct RootPoseCapture
{
    uint64_t preliminaryFrame = 0, cutoffQpc = 0, qpcFrequency = 0;
    uint64_t outerCalls = 0, contextMatches = 0;
    std::string status = "not_observing";
    std::vector<RootPoseSample> samples;
};
struct RigDefinition
{
    std::string id;
    uint64_t pathHash = 0;
    std::optional<uint64_t> engineHash;
    std::optional<uint32_t> declaredBones;
    std::vector<RigName> boneNames, trackNames;
    std::vector<int16_t> parents;
    std::vector<RigTransform> referenceLocal, referenceModel;
    std::vector<float> referenceTracks;
    std::string boneStatus, parentStatus, localStatus, modelStatus, trackStatus, trackValueStatus;
};
struct RigComponent
{
    uint32_t index = 0;
    uint64_t id = 0;
    RigName name, type;
    bool enabled = false;
    std::string kind, rigId, rigStatus;
    uint64_t rigPathHash = 0;
    uint64_t skinSourceComponentId=0;
    bool skinSourcePinned=false;
    bool poseBindingMatches = false; // Same pinned component AND loaded rig as the observed sample.
};
struct NpcRigInventory
{
    uint64_t npcId = 0;
    std::string status;
    std::vector<RigComponent> components;
    std::optional<uint32_t> declaredComponents;
};
struct NpcRigCapture
{
    std::vector<NpcRigInventory> npcs;
    std::vector<RigDefinition> definitions;
    std::vector<RigName> poseNames; // Resolve copied CNames on the game thread, not inside Sample or the writer.
    std::string status = "not_requested";
};
struct SkinningSourceRegistration { const void* component;const void* rig;uint64_t componentId,rigPathHash,npcId; };
struct SkinningRigLink { uint64_t npcId,componentId,sourceComponentId,rigPathHash;bool pinned; };
// Main game thread, only identities with post-mask visible pixels. Static definitions, not live pose samples.
NpcRigCapture CollectNpcRigDefinitions(std::span<const NpcIdentity> visible,std::span<const SkinningRigLink> links, bool full);
// Main thread: raw graph roots use preliminary visibility, skinning uses all prepared candidates.
void BeginRootPoseObservation(std::span<const NpcIdentity> visible, std::span<const NpcIdentity> candidates,
    uint64_t preliminaryFrame, bool rawPose, bool skinning, size_t inputBytes);
bool RootPoseObservationReady();
bool RootPoseObservationRetired();
RootPoseCapture SnapshotRootPoses(); // Called at image-copy recording; temporal evidence only.
void EndRootPoseObservation(); // Thread-safe disable; handles released on the next game update.
void UpdateRootPoseObservation(); // Main-thread handle retirement.
// Main game thread only. Pins prevent address reuse while matching render owners.
std::optional<std::vector<NpcIdentity>> SnapshotNpcIdentities(size_t budget,NpcRegistryObservation* observation=nullptr,
    RenderOwnerInventory* excludedOwners=nullptr,bool genericTags=true,bool crowdFilter=false);
// Render callback reads only a cached registry classification, never engine RTTI.
uint32_t CachedRenderEntityKind(const void* entity) noexcept;
RenderOwnerIdentity CachedRenderOwnerIdentity(const void* entity) noexcept;
uint32_t CachedBackgroundTag(const rg_instance_owner* owner) noexcept;
void ClearBackgroundObservation(); // Main thread: retire pinned crowd components after owner window closes.
std::vector<NpcScopeMember> ClassifyMaskCandidates(std::span<const NpcIdentity> identities, const DiagnosticCamera& camera, size_t budget);
bool InitializeGameCollector(RED4ext::v1::PluginHandle handle, const RED4ext::v1::Sdk& sdk);
bool ShutdownGameCollector(RED4ext::v1::PluginHandle handle, const RED4ext::v1::Sdk& sdk);
// nullopt means the collection failed; an empty vector is a complete result with no retained NPCs.
std::optional<std::vector<NpcCandidate>> CollectNpcCandidates(RED4ext::v1::PluginHandle handle, const RED4ext::v1::Logger& logger,
    const DiagnosticCamera& camera);
void LogNpcMeshLinkDiagnostics(std::span<const NpcCandidate> candidates,
    RED4ext::v1::PluginHandle handle, const RED4ext::v1::Logger& logger);
}

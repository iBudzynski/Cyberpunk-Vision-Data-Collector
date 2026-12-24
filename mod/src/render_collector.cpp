#include "render_collector.hpp"
#include "frame_readback.hpp"
#include "game_collector.hpp"

#include <cmath> // SDK vector/quaternion inline methods require std::sqrtf before their headers.
#include <rg_host.h>
#include <d3d12.h>
#include "diagnostic_overlay_shader.hpp" // Generated in build/ by DXC; no runtime compiler dependency.
#include <RED4ext/Scripting/Natives/Generated/Box.hpp>
#include <RED4ext/Scripting/Natives/Generated/WorldTransform.hpp>

#include <algorithm>
#include <iterator>
#include <array>
#include <atomic>
#include <bit>
#include <cstddef>
#include <cstring>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <unordered_map>

// CMake extracts this one embedded HLSL source and compiles it into the generated header above.
// TEXCOORD0 comes from the game's m_present VS. Its alignment with the scene is what this diagnostic tests.
[[maybe_unused]] constexpr char OverlayShaderSource[] = R"cvdc(
cbuffer Overlay : register(b11)
{
    uint4 info;
    float4 entries[240]; // rectangle/color pairs or tail entries for feedback glyphs
};
float4 main(float4 position : SV_Position, float2 uv : TEXCOORD0) : SV_Target
{
    float2 thickness = max(fwidth(uv) * 2.0, float2(0.000001, 0.000001));
    float2 text = (uv - float2(0.025, 0.035)) / thickness;
    if (info.y != 0 && all(text >= 0) && text.x < info.y * 6.0 + 4.0 && text.y < 11.0)
    {
        float2 ink = text - 2.0;
        if (all(ink >= 0) && ink.x < info.y * 6.0 && ink.y < 7.0)
        {
            uint letter = uint(ink.x) / 6;
            uint column = uint(ink.x) % 6;
            uint row = uint(ink.y);
            uint4 packed = asuint(entries[208 + letter / 2]);
            uint2 glyph = (letter & 1) ? packed.zw : packed.xy;
            uint rowBits = row < 6 ? glyph.x >> (row * 5) : glyph.y;
            if (column < 5 && (rowBits & (16u >> column)))
                return info.z != 0 && letter < 3 ? float4(1, 0.25, 0.25, 1) : float4(1, 1, 1, 1);
        }
        return float4(0.025, 0.025, 0.025, 1);
    }
    [loop] for (uint i = 0; i < min(info.x, 120u); ++i)
    {
        float4 r = entries[i * 2];
        if (all(uv >= r.xy) && all(uv <= r.zw))
        {
            float2 edge = min(uv - r.xy, r.zw - uv);
            if (any(edge <= thickness)) return entries[i * 2 + 1];
        }
    }
    discard;
    return 0;
}
)cvdc";

namespace
{
std::atomic<bool> g_enabled = false;
std::atomic<const rg_host*> g_host = nullptr;
std::atomic<int32_t> g_cameraBlock = -1;
RED4ext::v1::PluginHandle g_handle = nullptr;
const RED4ext::v1::Logger* g_logger = nullptr;
uint64_t g_previousWrite = 0;

// Owner callbacks never inspect engine objects; the game thread pins NPC identities.
std::mutex g_instanceMutex;
rg_handle g_instanceSubscription = 0;
bool g_instanceArmed = false, g_releasePins = false;
cvdc::NpcInstanceCapture g_instanceData;
std::vector<cvdc::NpcIdentity> g_instancePins;
std::unordered_map<const void*, uint64_t> g_npcIds;
// Render labels keep every registered NPC, while animation watch uses a
// separate conservative candidate list from the preliminary arm.
cvdc::NpcWatchScope g_preliminaryScope,g_watchScope;
std::unordered_map<uint64_t,uint64_t> g_preliminaryDrawOwners; // owner generation -> pinned NPC ID
uint64_t g_lastCandidateCameraWrite=0;
bool g_collectPreliminaryOwners=false;
// The watch scope includes all preliminary/current frustum candidates, including
// occluded ones. Keep it separate from both visibility lists across the rearm.
std::vector<uint64_t> g_skinningObservedIds;
std::vector<uint64_t> g_skinningPreliminaryVisibleIds;
uint64_t g_skinningPreliminaryFrame=0;
uint64_t g_skinningWatchEpoch=0;
std::vector<cvdc::SkinningSourceRejection> g_skinningSourceRejections;
std::atomic<bool> g_skinningPinsPending=false;
bool g_collectOwnerDetails = false, g_collectSkinning = false, g_collectSkinningDetails = false;
bool g_collectRawPose = false, g_prepareSkinning = false;
int32_t g_skinningWatchResult=0, g_skinningSourceWatchResult=0;
size_t g_instanceRangeCount = 0;
size_t g_skinningBytes = 0;
const char* g_skinningCopyFailure = nullptr;
uint64_t g_instanceSelectedFrame = 0;
enum class RigRequest { Idle, Pending, Collecting, Ready };
RigRequest g_rigRequest = RigRequest::Idle;
uint64_t g_rigFrame = 0;
std::vector<uint64_t> g_visibleRigIds;
std::vector<cvdc::SkinningRigLink> g_skinRigLinks;
cvdc::NpcRigCapture g_visibleRigs;
bool g_preparePose = false;
constexpr size_t MaxCaptureOwnerRanges = (8 * 1024 * 1024) / sizeof(cvdc::NpcInstanceRange);
constexpr size_t SkinningCopyBudget = RG_SKINNING_CPU_BUDGET_BYTES;
// Account conservatively for node payload, allocator and chaining metadata.
constexpr size_t NpcOwnerMapEntryBytes = 128;
template<class T> size_t VectorBytes(const std::vector<T>& values) noexcept {
    return values.capacity()*sizeof(T);
}
size_t ScopeBytes(const cvdc::NpcWatchScope& scope) noexcept {
    return VectorBytes(scope.preliminary)+VectorBytes(scope.registration)+VectorBytes(scope.final)+
        VectorBytes(scope.preliminaryOwners)+2*VectorBytes(scope.forced); // Includes the worker's retry IDs.
}
size_t DrawOwnerBytes() noexcept {
    return g_preliminaryDrawOwners.size()*NpcOwnerMapEntryBytes+
        g_preliminaryDrawOwners.bucket_count()*sizeof(void*);
}
const cvdc::NpcScopeMember* FindScopeMember(std::span<const cvdc::NpcScopeMember> rows,uint64_t id) noexcept {
    const auto row=std::ranges::lower_bound(rows,id,std::ranges::less{},&cvdc::NpcScopeMember::npcId);
    return row!=rows.end() && row->npcId==id?&*row:nullptr;
}
bool SameGeneration(const cvdc::NpcScopeMember* row,const cvdc::NpcIdentity& identity) noexcept {
    return row && row->registrationGeneration==identity.registrationGeneration;
}
struct WatchSelectionCounts {size_t preliminary=0,current=0,ownerAdded=0,forcedAdded=0,mechanicalExcluded=0;};
constexpr double PreliminaryWatchMargin=0.35;
// Compute the camera movement from the two observed view transforms, not from
// an assumed player heading. A rapid turn or a stale/long interval watches
// all loaded non-mechanical candidates instead of extrapolating the frustum.
void ExpandWatchForMotion(const cvdc::WatchCameraObservation& preliminary,cvdc::WatchCameraObservation& registration) {
    registration.margin=PreliminaryWatchMargin;
    if(!preliminary.usedForFrustum || !registration.usedForFrustum || registration.observedTick<preliminary.observedTick) {
        registration.wideMotion=true;return;
    }
    const auto& a=preliminary.worldToView;const auto& b=registration.worldToView;
    double rotationChange=0,translationChange=0;
    for(size_t row=0;row<3;++row)for(size_t column=0;column<3;++column) {
        const auto i=row*4+column;
        if(!std::isfinite(a[i]) || !std::isfinite(b[i])) {registration.wideMotion=true;return;}
        rotationChange=std::max(rotationChange,std::abs(double(a[i])-b[i]));
    }
    for(size_t i=12;i<15;++i) {
        if(!std::isfinite(a[i]) || !std::isfinite(b[i])) {registration.wideMotion=true;return;}
        translationChange=std::max(translationChange,std::abs(double(a[i])-b[i]));
    }
    const auto elapsed=registration.observedTick-preliminary.observedTick;
    registration.wideMotion=rotationChange>0.15 || translationChange>2.0 || elapsed>750;
    registration.margin=std::min(0.9,PreliminaryWatchMargin+rotationChange*2+translationChange*0.1+double(elapsed)*0.0004);
}
// All inputs are ordered by session ID; candidates is pre-reserved against the
// CPU budget. Keep the complete registration map alongside the watched subset.
WatchSelectionCounts BuildWatchCandidates(cvdc::NpcWatchScope& scope,std::span<const cvdc::NpcIdentity> identities,
    std::span<const cvdc::NpcIdentity> selected,std::vector<cvdc::NpcIdentity>& candidates) {
    if(scope.registration.size()!=identities.size())throw std::runtime_error("incomplete candidate registry map");
    WatchSelectionCounts counts;
    for(size_t i=0;i<identities.size();++i) {
        const auto& npc=identities[i];
        auto& row=scope.registration[i];
        if(row.npcId!=npc.id || row.registrationGeneration!=npc.registrationGeneration)
            throw std::runtime_error("candidate registry identity mismatch");
        if(npc.datasetKind==cvdc::NpcDatasetKind::Mechanical) {++counts.mechanicalExcluded;continue;}
        const auto* earlier=FindScopeMember(scope.preliminary,npc.id);
        const bool same=SameGeneration(earlier,npc);
        const bool preliminaryCandidate=same && earlier->frustum!=cvdc::NpcFrustumStatus::Outside;
        const bool currentCandidate=row.frustum!=cvdc::NpcFrustumStatus::Outside;
        const bool observed=same && std::ranges::binary_search(scope.preliminaryOwners,npc.id,std::ranges::less{},&cvdc::NpcPreliminaryOwner::npcId);
        const auto visible=std::ranges::lower_bound(selected,npc.id,std::ranges::less{},&cvdc::NpcIdentity::id);
        const bool wasVisible=visible!=selected.end() && visible->id==npc.id && visible->registrationGeneration==npc.registrationGeneration;
        const auto forced=std::ranges::lower_bound(scope.forced,npc.id,std::ranges::less{},&cvdc::NpcScopeIdentity::npcId);
        const bool isForced=forced!=scope.forced.end() && forced->npcId==npc.id && forced->registrationGeneration==npc.registrationGeneration;
        counts.preliminary+=preliminaryCandidate;counts.current+=currentCandidate;
        counts.ownerAdded+=observed && !preliminaryCandidate && !currentCandidate && !wasVisible;
        counts.forcedAdded+=isForced && !preliminaryCandidate && !currentCandidate && !wasVisible && !observed;
        row.watched=scope.registrationCamera.wideMotion || preliminaryCandidate || currentCandidate || wasVisible || observed || isForced;
        if(row.watched)candidates.push_back(npc);
    }
    return counts;
}
// g_instanceMutex held. This is the subset counted in ResetSkinningFrame
// which can be released independently after the readback has selected IDs.
size_t OwnerPinBytes() noexcept {
    return VectorBytes(g_instancePins)+ScopeBytes(g_preliminaryScope)+DrawOwnerBytes()+
        g_npcIds.size()*NpcOwnerMapEntryBytes+g_npcIds.bucket_count()*sizeof(void*);
}
void ReleaseOwnerPins() {
    decltype(g_instancePins){}.swap(g_instancePins);
    decltype(g_npcIds){}.swap(g_npcIds);
    g_preliminaryScope={};
    decltype(g_preliminaryDrawOwners){}.swap(g_preliminaryDrawOwners);
}
size_t SkinningPayloadBytes(const cvdc::SkinningSample& sample) {
    return sample.bones.capacity()*sizeof(cvdc::SkinningBone)+
        sample.sourcePose.capacity()*sizeof(rg_skinning_pose_joint)+
        sample.gpuAttempts.capacity()*sizeof(cvdc::SkinningAttempt);
}
// g_instanceMutex held. Preserve the first failure in this capture's own copies.
void MarkSkinningCopyFailure(const char* reason) {
    if(!g_skinningCopyFailure)g_skinningCopyFailure=reason;
    g_instanceData.skinningOverflow=true;
}
const char* SkinGpuFailureName(uint32_t reason) {
    switch(reason) {
        case RG_SKIN_COPY_GPU_ALLOCATION_FAILED:return "gpu_buffer_allocation";
        case RG_SKIN_COPY_READBACK_ALLOCATION_FAILED:return "readback_buffer_allocation";
        case RG_SKIN_COPY_READBACK_MAP_FAILED:return "readback_initialization_map";
        case RG_SKIN_COPY_READBACK_RESULT_MAP_FAILED:return "readback_result_map";
        case RG_SKIN_COPY_ALLOCATION_INFO_FAILED:return "allocation_info";
        case RG_SKIN_COPY_PIPELINE_UNAVAILABLE:return "palette_pipeline_setup";
        default:return "unknown";
    }
}
// g_instanceMutex held. Snapshot the scope into owned capture metadata.
void ResetSkinningFrame() {
    g_instanceData.skinning.clear();
    g_instanceData.skinningEvents.clear();
    g_instanceData.skinningObservedNpcIds=g_skinningObservedIds;
    g_instanceData.skinningPreliminaryVisibleNpcIds=g_skinningPreliminaryVisibleIds;
    g_instanceData.skinningPreliminaryFrame=g_skinningPreliminaryFrame;
    g_instanceData.skinningWatchEpoch=g_skinningWatchEpoch;
    g_instanceData.skinningSourceRejections=g_skinningSourceRejections;
    g_instanceData.skinningWatchResult=g_skinningWatchResult;
    g_instanceData.skinningSourceWatchResult=g_skinningSourceWatchResult;
    g_instanceData.skinningOutOfScopeRanges=0;
    g_instanceData.skinningIncomplete=!g_skinningObservedIds.empty() &&
        (g_skinningWatchResult!=0 || g_skinningSourceWatchResult!=0 || !g_skinningSourceRejections.empty());
    g_skinningBytes=(g_instanceData.skinningObservedNpcIds.capacity()+g_skinningObservedIds.capacity()+
        g_instanceData.skinningPreliminaryVisibleNpcIds.capacity()+g_skinningPreliminaryVisibleIds.capacity())*sizeof(uint64_t)+
        g_instanceData.skinning.capacity()*sizeof(cvdc::SkinningSample)+
        g_instanceData.skinningEvents.capacity()*sizeof(cvdc::SkinningObservationEvent)+
        (g_skinningSourceRejections.capacity()+g_instanceData.skinningSourceRejections.capacity())*sizeof(cvdc::SkinningSourceRejection)+
        g_instanceData.targets.capacity()*sizeof(cvdc::NpcMaskTarget)+g_instanceData.backgroundOwners.Bytes()+
        OwnerPinBytes()+ScopeBytes(g_instanceData.watchScope)+ScopeBytes(g_watchScope);
    if(g_skinningBytes>SkinningCopyBudget)MarkSkinningCopyFailure("observation_metadata_budget");
    if(g_skinningWatchResult==RG_E_FULL || g_skinningSourceWatchResult==RG_E_FULL)
        g_instanceData.skinningOverflow=true;
}
// g_instanceMutex held. A new request must never inherit either observation list.
void ResetSkinningWatch() {
    decltype(g_skinningObservedIds){}.swap(g_skinningObservedIds);
    decltype(g_skinningPreliminaryVisibleIds){}.swap(g_skinningPreliminaryVisibleIds);g_skinningPreliminaryFrame=0;
    g_skinningWatchEpoch=0;decltype(g_skinningSourceRejections){}.swap(g_skinningSourceRejections);
    g_skinningWatchResult=0;g_skinningSourceWatchResult=0;
    g_watchScope={};
}
// The event vector shares the collector's CPU evidence budget, including capacity.
// Never truncate evidence to turn an incomplete collection into a clean one.
void RecordSkinningEvent(const cvdc::SkinningObservationEvent& event) {
    if (!g_collectSkinningDetails) return;
    auto& events=g_instanceData.skinningEvents;
    try {
        if(events.size()==events.capacity()) {
            const auto capacity=std::max<size_t>(4,events.capacity()*2);
            const auto bytes=(capacity-events.capacity())*sizeof(cvdc::SkinningObservationEvent);
            if(g_skinningBytes>SkinningCopyBudget || bytes>SkinningCopyBudget-g_skinningBytes) {
                MarkSkinningCopyFailure("observation_event_budget");return;
            }
            const auto oldCapacity=events.capacity();events.reserve(capacity);
            const auto allocated=(events.capacity()-oldCapacity)*sizeof(cvdc::SkinningObservationEvent);
            if(allocated>SkinningCopyBudget-g_skinningBytes){MarkSkinningCopyFailure("observation_event_budget");return;}
            g_skinningBytes+=allocated;
        }
        events.push_back(event);
    }catch(const std::bad_alloc&) {MarkSkinningCopyFailure("observation_event_allocation");}
}
// Copy borrowed host evidence immediately. Never retain engine/host pointers.
void CopySkinningSample(const rg_skinning_sample& sample,cvdc::SkinningSample& copied)
{
    copied.componentId=sample.component_id;copied.sequence=sample.sequence;
    copied.epoch=sample.watch_epoch;copied.qpc=sample.qpc;copied.updateEngineFrame=sample.update_engine_frame;
    copied.bones.clear();copied.bones.reserve(sample.bone_count);
    copied.status=sample.status; copied.paletteCount=sample.palette_count;
    copied.validationStage=sample.validation_stage;
    copied.sourceComponentId=sample.source_component_id;copied.sourceRigPathHash=sample.source_rig_path_hash;
    copied.posePaletteConsistent=sample.pose_palette_consistent!=0;copied.posePaletteMaxError=sample.pose_palette_max_error;
    copied.sourceRigPinned=sample.source_rig_matches_pin!=0;copied.sourceVariant=sample.source_variant;
    copied.bindingReason=sample.binding_reason; copied.bindingChecks=sample.binding_checks;
    copied.sourceMatrixCount=sample.source_matrix_count; copied.bindingMatrixCount=sample.binding_matrix_count;
    std::copy_n(sample.world,12,copied.world.begin());
    const auto& sw=sample.skeleton_world;
    copied.skeletonWorldStatus=sw.status;copied.worldObservationStatus=sw.observation_status;copied.worldPublication=sw.publication_sequence;
    copied.worldUpdatePath=sw.update_path;copied.worldBindingKind=sw.binding_kind;
    copied.worldAttachmentFlags=sw.attachment_flags;copied.worldAttachmentFlagsObserved=sw.attachment_flags_observed;
    copied.worldEvidenceDraw=sw.evidence_draw_id;
    copied.worldConsumption=sw.consumption_sequence;copied.worldSourceComponent=sw.source_component_id;
    copied.worldSourceRig=sw.source_rig_path_hash;
    std::copy_n(sw.source_world,12,copied.skeletonWorld.begin());
    std::copy_n(sw.source_position_fixed,3,copied.sourcePositionFixed.begin());
    std::copy_n(sw.local_position_fixed,3,copied.localPositionFixed.begin());
    std::copy_n(sw.source_rotation,4,copied.sourceRotation.begin());
    std::copy_n(sw.local_rotation,4,copied.localRotation.begin());
    for(uint32_t bi=0;bi<sample.bone_count;++bi)
    {
        const auto& source=sample.bones[bi]; cvdc::SkinningBone bone;
        bone.nameHash=source.name_hash; bone.sourceIndex=source.source_index;
        bone.meshBone=source.mesh_bone; bone.paletteIndex=source.palette_index;
        std::copy_n(source.model_position,3,bone.modelPosition.begin());
        std::copy_n(source.palette,12,bone.palette.begin());
        std::copy_n(source.model_transform,12,bone.modelTransform.begin()); copied.bones.push_back(bone);
    }
}

void OnOwnedDraw(void*, const rg_owned_draw* input)
{
    std::lock_guard lock(g_instanceMutex);
    if (!g_instanceArmed || !input || input->struct_size < sizeof(rg_owned_draw) ||
        input->host_frame < g_instanceData.firstFrame ||
        (g_instanceSelectedFrame && input->host_frame != g_instanceSelectedFrame)) return;
    try
    {
        if (g_instanceData.observedFrame != input->host_frame)
        {
            g_instanceData.draws.clear(); g_instanceRangeCount = 0;
            g_preliminaryDrawOwners.clear();
            ResetSkinningFrame();
            g_instanceData.observedFrame = input->host_frame;
        }
        if(g_collectPreliminaryOwners && input->view==0 && input->node_hash==15253558024475347786ull &&
           !(input->flags&~RG_IM_UNKNOWN_OWNER)) {
            // Same owner map as replay; no skinning snapshot or full draw copy.
            // A generation names a live proxy, so repeated material ranges deduplicate.
            for(uint32_t i=0;i<input->range_count && !g_instanceData.skinningOverflow;++i) {
                const auto& range=input->ranges[i];
                if(range.status!=1 || !range.owner_generation || !range.instance_count)continue;
                const auto npc=g_npcIds.find(range.entity);
                if(npc==g_npcIds.end())continue;
                const auto prior=g_preliminaryDrawOwners.find(range.owner_generation);
                if(prior!=g_preliminaryDrawOwners.end()) {
                    if(prior->second!=npc->second)MarkSkinningCopyFailure("preliminary_owner_generation_conflict");
                    continue;
                }
                if(g_skinningBytes>SkinningCopyBudget || NpcOwnerMapEntryBytes>SkinningCopyBudget-g_skinningBytes) {
                    MarkSkinningCopyFailure("preliminary_owner_budget");break;
                }
                const auto bytes=DrawOwnerBytes();
                g_preliminaryDrawOwners.emplace(range.owner_generation,npc->second);
                const auto added=DrawOwnerBytes()-bytes;
                if(added>SkinningCopyBudget-g_skinningBytes)MarkSkinningCopyFailure("preliminary_owner_budget");
                else g_skinningBytes+=added;
            }
        }
        if (!g_collectOwnerDetails && !g_collectSkinning) return;
        const bool collectOwnerDetails=g_collectOwnerDetails &&
            input->range_count<=MaxCaptureOwnerRanges-g_instanceRangeCount && g_instanceData.draws.size()<MaxCaptureOwnerRanges;
        if(g_collectOwnerDetails && !collectOwnerDetails)g_instanceData.truncated=true;
        if(!collectOwnerDetails && !g_collectSkinning)return;
        cvdc::NpcInstanceDraw draw;
        draw.hostFrame = input->host_frame; draw.drawId = input->draw_id;
        draw.batchGeneration = input->batch_generation; draw.nodeHash = input->node_hash;
        draw.engineFrame = input->engine_frame; draw.view = input->view; draw.flags = input->flags;
        draw.kind = input->draw.kind; draw.vertexCount = input->draw.count;
        draw.instanceCount = input->draw.instances; draw.startInstance = input->draw.start_instance;
        draw.mapped = input->mapped_instances;
        if (collectOwnerDetails) draw.ranges.reserve(input->range_count);
        for (uint32_t i = 0; i < input->range_count; ++i)
        {
            if(g_instanceData.skinningOverflow)break;
            const auto& range = input->ranges[i];
            const auto npc = g_npcIds.find(range.entity);
            if (collectOwnerDetails) {
                draw.ranges.push_back({range.first_instance, range.instance_count, range.status, range.proxy,
                    npc == g_npcIds.end() ? 0 : npc->second, range.mesh_hash, range.owner_generation});
                if (range.status==1 && npc==g_npcIds.end())
                    draw.ranges.back().excludedOwner=cvdc::CachedRenderOwnerIdentity(range.entity);
            }
            // Same main-view scene node as the mask replay. Query returns the
            // immutable snapshot saved when THIS batch range was appended.
            const auto* host=g_host.load();
            if(g_collectSkinning && npc!=g_npcIds.end() && input->view==0 && input->node_hash==15253558024475347786ull &&
               host && host->skinning_snapshot)
            {
                if(!cvdc::NpcInSkinningWatch(g_instanceData,npc->second)) {
                    ++g_instanceData.skinningOutOfScopeRanges;
                    continue; // Expected absence: this NPC was deliberately not watched.
                }
                rg_skinning_sample sample{sizeof(sample)};
                auto skinResult=host->skinning_snapshot(i,&sample);
                if(skinResult==0 && (!g_skinningWatchEpoch || sample.watch_epoch!=g_skinningWatchEpoch || !range.owner_generation))
                    skinResult=RG_E_UNAVAILABLE;
                cvdc::SkinningObservationEvent event;
                event.npcId=npc->second;event.frame=input->host_frame;event.drawId=input->draw_id;
                event.ownerGeneration=range.owner_generation;event.meshHash=range.mesh_hash;event.rangeIndex=i;
                event.sequence=sample.sequence;event.originalStatus=sample.status;event.validationStage=sample.validation_stage;
                if(skinResult!=0) {
                    event.kind=2;event.result=skinResult;
                    // Only expected absence may use a separately qualified draw witness.
                    // FULL/ARG/other errors, and any existing sample, retain legacy handling.
                    if(skinResult==RG_E_UNAVAILABLE) {
                        event.classificationResult=host->skinning_draw_status(i,&event.draw);
                        const auto& proof=event.draw;
                        if(event.classificationResult==0 && proof.classification==RG_SKIN_DRAW_NO_PALETTE &&
                           proof.reason==RG_SKIN_DRAW_AUDITED && proof.frame==input->host_frame && proof.draw_id==input->draw_id &&
                           proof.recording_generation && g_skinningWatchEpoch && proof.watch_epoch==g_skinningWatchEpoch && proof.owner_generation==range.owner_generation &&
                           proof.mesh_hash==range.mesh_hash && proof.instance_slot<32 &&
                           (proof.instance_stride==48 || proof.instance_stride==64)) {
                            event.kind=1;RecordSkinningEvent(event);continue;
                        }
                        if(event.classificationResult==RG_E_FULL)g_instanceData.skinningOverflow=true;
                    }
                    RecordSkinningEvent(event);g_instanceData.skinningIncomplete=true;
                    if(skinResult==RG_E_FULL)g_instanceData.skinningOverflow=true;
                    continue;
                }
                auto existing=std::find_if(g_instanceData.skinning.begin(),g_instanceData.skinning.end(),[&](const auto& s) {
                    return s.sequence==sample.sequence && s.ownerGeneration==range.owner_generation;
                });
                if(existing!=g_instanceData.skinning.end())
                {
                    if(!std::equal(existing->world.begin(),existing->world.end(),sample.world))
                    { existing->status=4; existing->bones.clear(); g_instanceData.skinningIncomplete=true; event.kind=4;RecordSkinningEvent(event); }
                    continue;
                }
                const bool invalid=sample.bone_count>1024 || (sample.bone_count && !sample.bones);
                const size_t bytes=size_t(sample.bone_count)*sizeof(cvdc::SkinningBone);
                if(invalid || g_skinningBytes>SkinningCopyBudget || bytes>SkinningCopyBudget-g_skinningBytes) {
                    g_instanceData.skinningIncomplete=true;MarkSkinningCopyFailure(invalid?"sample_metadata_invalid":"sample_copy_budget");continue;
                }
                auto& samples=g_instanceData.skinning;
                if(samples.size()==samples.capacity()) {
                    const auto old=samples.capacity();
                    const auto available=(SkinningCopyBudget-g_skinningBytes-bytes)/sizeof(cvdc::SkinningSample);
                    const auto capacity=std::min(available,std::max<size_t>(4,old*2));
                    if(capacity<=old){MarkSkinningCopyFailure("sample_vector_budget");continue;}
                    samples.reserve(capacity);
                    g_skinningBytes+=(samples.capacity()-old)*sizeof(cvdc::SkinningSample);
                    if(g_skinningBytes>SkinningCopyBudget || bytes>SkinningCopyBudget-g_skinningBytes) {
                        MarkSkinningCopyFailure("sample_vector_budget");continue;
                    }
                }
                cvdc::SkinningSample copied;
                copied.npcId=npc->second;copied.ownerGeneration=range.owner_generation;
                copied.meshHash=range.mesh_hash;copied.hostFrame=input->host_frame;copied.firstDraw=input->draw_id;
                copied.nodeHash=input->node_hash;copied.view=input->view;copied.appendSequence=sample.sequence;
                CopySkinningSample(sample,copied);
                const auto payload=SkinningPayloadBytes(copied);
                if(payload>SkinningCopyBudget-g_skinningBytes){MarkSkinningCopyFailure("sample_copy_budget");continue;}
                samples.push_back(std::move(copied));g_skinningBytes+=payload;
                if(sample.status!=1){g_instanceData.skinningIncomplete=true;event.kind=3;RecordSkinningEvent(event);}
            }
        }
        if (collectOwnerDetails)
        {
            g_instanceRangeCount += draw.ranges.size();
            g_instanceData.draws.push_back(std::move(draw));
        }
    }
    catch (const std::bad_alloc&) { MarkSkinningCopyFailure("owned_draw_allocation"); g_instanceData.truncated=true; }
    catch (...) {
        g_instanceData.truncated = true;
        if(g_collectPreliminaryOwners)MarkSkinningCopyFailure("preliminary_owner_observation_exception");
    }
}

// Lifecycle metadata only. Host callbacks can run on engine job threads while F8 reads a copy.
std::atomic<bool> g_meshLinksReady = false;
std::atomic<bool> g_meshTrackingError = false;
std::mutex g_meshLinksMutex;
std::unordered_map<int32_t, cvdc::MeshProxyLink> g_meshLinks;
uint64_t g_meshCreated = 0, g_meshDestroyed = 0;

void OnMeshProxy(void*, uint32_t event, const rg_mesh_proxy_info* info)
{
    if (!g_enabled)
    {
        return;
    }
    if (info == nullptr || info->struct_size < sizeof(rg_mesh_proxy_info) || info->proxy <= 0)
    {
        g_meshTrackingError = true;
        return;
    }
    try
    {
        std::lock_guard lock(g_meshLinksMutex);
        if (!g_enabled)
        {
            return;
        }
        if (event == RG_MESH_PROXY_CREATED)
        {
            ++g_meshCreated;
            g_meshLinks.insert_or_assign(info->proxy, cvdc::MeshProxyLink{info->proxy, info->entity,
                info->component, info->mesh_hash, info->chunk_count, info->skinned != 0});
        }
        else if (event == RG_MESH_PROXY_DESTROYED)
        {
            ++g_meshDestroyed;
            g_meshLinks.erase(info->proxy);
        }
        else
        {
            g_meshTrackingError = true;
        }
    }
    catch (...)
    {
        g_meshTrackingError = true; // No exceptions, logs or engine-object reads through this callback.
    }
}

void RegisterMeshLinkDiagnostics(const rg_host* host)
{
    constexpr size_t requiredSize = offsetof(rg_host, mesh_proxy_frame) + sizeof(host->mesh_proxy_frame);
    if (host->struct_size < requiredSize || host->mesh_proxy_subscribe == nullptr || host->mesh_proxy_frame == nullptr)
    {
        g_logger->Error(g_handle, "Mesh-link diagnostic unavailable: REDGraph mesh-proxy API is missing; install the host from the same CVDC package.");
        return;
    }
    // count=0 subscribes to all component-backed meshes. No hide, BVH or material changes are requested.
    const rg_handle subscription = host->mesh_proxy_subscribe("CVDC NPC mesh links", nullptr, 0, &OnMeshProxy, nullptr);
    g_meshLinksReady = subscription > 0;
    if (!g_meshLinksReady)
    {
        g_logger->ErrorF(g_handle, "Mesh-link diagnostic unavailable: REDGraph subscription failed (%d).", subscription);
        return;
    }
    g_logger->Info(g_handle, "Mesh-link diagnostic registered: component-backed proxies only; morph heads/distant crowd coverage is unverified. Occlusion filtering is off.");
}

// Host-owned GPU assets live for the session. CPU rectangles live only for the three-second diagnostic.
std::atomic<bool> g_overlayReady = false;
rg_handle g_overlayCompanion = 0, g_overlayBuffer = 0, g_overlayLease = 0;
std::mutex g_overlayMutex;
uint64_t g_overlayExpires = 0, g_overlayAccepted = 0, g_overlayRefused = 0;
bool g_overlayReported = false;
struct OverlayConstants
{
    std::array<uint32_t, 4> info{};
    std::array<std::array<float, 4>, cvdc::MaxDiagnosticOverlayRects * 2> entries{};
    std::array<float, 60> padding{}; // CBVs are allocated in multiples of 256 bytes.
};
static_assert(cvdc::MaxDiagnosticOverlayRects == 120 && sizeof(OverlayConstants) == 4096);
OverlayConstants g_boundsConstants;
std::array<char, 60> g_feedbackText{};
size_t g_feedbackSize = 0;
uint64_t g_feedbackExpires = 0;
bool g_feedbackSeries = false, g_feedbackVisible = false, g_overlayDirty = false;

std::array<uint32_t, 2> FeedbackGlyph(char letter)
{
    // 5x7 rows, high bit on the left. Only uppercase status text uses this font.
    static constexpr uint8_t letters[26][7]{
        {14,17,17,31,17,17,17}, {30,17,17,30,17,17,30}, {14,17,16,16,16,17,14},
        {30,17,17,17,17,17,30}, {31,16,16,30,16,16,31}, {31,16,16,30,16,16,16},
        {14,17,16,23,17,17,15}, {17,17,17,31,17,17,17}, {14,4,4,4,4,4,14},
        {7,2,2,2,2,18,12}, {17,18,20,24,20,18,17}, {16,16,16,16,16,16,31},
        {17,27,21,21,17,17,17}, {17,25,21,19,17,17,17}, {14,17,17,17,17,17,14},
        {30,17,17,30,16,16,16}, {14,17,17,17,21,18,13}, {30,17,17,30,20,18,17},
        {15,16,16,14,1,1,30}, {31,4,4,4,4,4,4}, {17,17,17,17,17,17,14},
        {17,17,17,17,17,10,4}, {17,17,17,21,21,21,10}, {17,17,10,4,10,17,17},
        {17,17,10,4,4,4,4}, {31,1,2,4,8,16,31}};
    static constexpr uint8_t digits[10][7]{
        {14,17,19,21,25,17,14}, {4,12,4,4,4,4,14}, {14,17,1,2,4,8,31},
        {30,1,1,14,1,1,30}, {2,6,10,18,31,2,2}, {31,16,16,30,1,1,30},
        {14,16,16,30,17,17,14}, {31,1,2,4,8,8,8}, {14,17,17,14,17,17,14},
        {14,17,17,15,1,1,14}};
    const uint8_t* rows = nullptr;
    if (letter >= 'A' && letter <= 'Z') rows = letters[letter - 'A'];
    else if (letter >= '0' && letter <= '9') rows = digits[letter - '0'];
    if (!rows) return {};
    uint32_t packed = 0;
    for (uint32_t row = 0; row < 6; ++row) packed |= uint32_t(rows[row]) << (row * 5);
    return {packed, rows[6]};
}

void WriteOverlayConstants(const rg_host& host, bool bounds, bool message, bool series)
{
    auto data = bounds ? g_boundsConstants : OverlayConstants{};
    if (message || series)
    {
        constexpr std::string_view prefix = "REC ";
        constexpr size_t glyphStart = 208;
        const size_t prefixSize = series ? prefix.size() : 0;
        const size_t messageSize = message ? g_feedbackSize : 0;
        data.info[0] = std::min(data.info[0], uint32_t(glyphStart / 2));
        data.info[1] = uint32_t(prefixSize + messageSize);
        data.info[2] = series ? 1 : 0;
        for (size_t index = 0; index < data.info[1]; ++index)
        {
            const auto bits = FeedbackGlyph(index < prefixSize ? prefix[index] : g_feedbackText[index - prefixSize]);
            auto& entry = data.entries[glyphStart + index / 2];
            const auto offset = 2 * (index % 2);
            entry[offset] = std::bit_cast<float>(bits[0]);
            entry[offset + 1] = std::bit_cast<float>(bits[1]);
        }
    }
    host.cbuffer_write(g_overlayBuffer, 0, &data, sizeof data);
    g_overlayDirty = false;
}

void OnPresentDraw(void*, const rg_draw_info*)
{
    if (!g_enabled || !g_overlayReady)
    {
        return;
    }
    try
    {
        std::lock_guard lock(g_overlayMutex);
        if (!g_enabled)
        {
            return;
        }
        const auto now = GetTickCount64();
        if (g_overlayExpires && now >= g_overlayExpires)
        {
            g_overlayExpires = 0;
            g_overlayDirty = true;
            g_logger->InfoF(g_handle, "Diagnostic overlay expired: accepted_draws=%llu refused_draws=%llu.",
                g_overlayAccepted, g_overlayRefused);
        }
        if (g_feedbackExpires && now >= g_feedbackExpires)
        {
            g_feedbackExpires = 0;
            g_overlayDirty = true;
        }
        const bool bounds = g_overlayExpires != 0;
        const bool message = g_feedbackVisible && g_feedbackExpires != 0;
        const bool series = g_feedbackVisible && g_feedbackSeries;
        if (!bounds && !message && !series) return;
        const auto* host = g_host.load();
        if (host == nullptr)
        {
            return;
        }
        if (g_overlayDirty) WriteOverlayConstants(*host, bounds, message, series);
        const bool accepted = host->draw_companion_request(g_overlayCompanion) != 0;
        accepted ? ++g_overlayAccepted : ++g_overlayRefused;
        if (!g_overlayReported)
        {
            rg_patch_stats stats{};
            rg_lease_stats lease{};
            host->draw_companion_stats(g_overlayCompanion, &stats);
            host->lease_stats(g_overlayLease, &lease);
            g_logger->InfoF(g_handle, "Diagnostic overlay first draw: accepted=%s clones=%u clone_failed=%u "
                "lease_state=%u lease_ready=%u mapping=present_uv_unverified.", accepted ? "true" : "false",
                stats.clones, stats.clone_failed, lease.state, lease.ready);
            g_overlayReported = true;
        }
    }
    catch (...)
    {
        g_overlayReady = false; // Never unwind through the engine's render callback.
    }
}

void RegisterDiagnosticOverlay(const rg_host* host)
{
    if (host->draw_companion_register == nullptr || host->draw_companion_scope == nullptr ||
        host->draw_subscribe == nullptr || host->draw_companion_request == nullptr ||
        host->draw_companion_stats == nullptr || host->cbuffer_create == nullptr ||
        host->cbuffer_write == nullptr || host->lease_register == nullptr || host->lease_stats == nullptr)
    {
        g_logger->Error(g_handle, "Diagnostic overlay unavailable: REDGraph draw/lease API is missing.");
        return;
    }
    // m_present PS from the installed 2.5 staticshader_final.cache; scope excludes unrelated full-screen passes.
    constexpr std::array<uint8_t, 16> presentHash{
        0xd1, 0x68, 0xb3, 0x5b, 0xae, 0x1b, 0xdd, 0xd1, 0x28, 0xba, 0xe1, 0xc9, 0x24, 0x12, 0x13, 0xcd};
    rg_pso_state state{};
    state.struct_size = sizeof state;
    state.set = RG_PSO_DEPTH | RG_PSO_BLEND | RG_PSO_WRITE_MASK | RG_PSO_CULL | RG_PSO_FILL;
    state.depth_func = D3D12_COMPARISON_FUNC_ALWAYS;
    state.cull_mode = D3D12_CULL_MODE_NONE;
    state.fill_mode = D3D12_FILL_MODE_SOLID;
    state.rt_mask = 1;
    state.write_mask[0] = D3D12_COLOR_WRITE_ENABLE_ALL;
    state.blend.src = state.blend.src_alpha = D3D12_BLEND_ONE;
    state.blend.dst = state.blend.dst_alpha = D3D12_BLEND_ZERO;
    state.blend.op = state.blend.op_alpha = D3D12_BLEND_OP_ADD;
    g_overlayCompanion = host->draw_companion_register("CVDC presentation feedback", RG_STAGE_PS,
        presentHash.data(), {CVDCOverlayPixelShader, sizeof CVDCOverlayPixelShader}, &state);
    if (g_overlayCompanion <= 0 || host->draw_companion_scope(g_overlayCompanion, "CRenderNode_RenderFinal2D") != 0)
    {
        g_logger->Error(g_handle, "Diagnostic overlay unavailable: final-pass companion registration failed.");
        return;
    }
    const OverlayConstants empty{};
    g_overlayBuffer = host->cbuffer_create(sizeof empty, 3, &empty);
    rg_lease_desc lease{};
    lease.name = "CVDC presentation feedback constants";
    lease.stage = RG_STAGE_PS;
    lease.kind = RG_KIND_CBV;
    lease.reg = 11; // Free in the verified m_present PS (which reads b0 and b6); host verifies this per PSO.
    lease.cbuffer = g_overlayBuffer;
    lease.companions = &g_overlayCompanion;
    lease.companion_count = 1;
    g_overlayLease = g_overlayBuffer > 0 ? host->lease_register(&lease) : 0;
    const rg_handle subscription = g_overlayLease > 0 ? host->draw_subscribe("CVDC final-pass overlay",
        RG_STAGE_PS, presentHash.data(), &OnPresentDraw, nullptr) : 0;
    if (subscription <= 0)
    {
        g_logger->ErrorF(g_handle, "Diagnostic overlay unavailable: cbuffer=%d lease=%d subscription=%d. "
            "Draw-companion leases require REDGraph 0.5.2 or newer (0.6.0 recommended). "
            "RG_E_ARG from an older host may mean this capability is missing despite host API version 1. Check REDGraph log.",
            g_overlayBuffer, g_overlayLease, subscription);
        return;
    }
    g_overlayReady = true;
    g_logger->Info(g_handle, "Capture feedback registered: presentation-only companion in RenderFinal2D.");
}

// REDGraph registration is performed during Load, including when it loads after our plugin.
void OnHostReady(const rg_host* host, void*)
{
    if (!g_enabled)
    {
        return;
    }
    constexpr size_t requiredSize = offsetof(rg_host, engine_block_find) + sizeof(host->engine_block_find);
    if (host == nullptr || host->version != RG_HOST_API_VERSION || host->struct_size < requiredSize ||
        host->engine_block == nullptr || host->engine_block_find == nullptr)
    {
        g_logger->Error(g_handle, "Camera diagnostic unavailable: REDGraph host API is incompatible.");
        return;
    }
    const auto module = GetModuleHandleW(RG_HOST_MODULE);
    const auto getBuild = module ? reinterpret_cast<rg_cvdc_get_build_fn>(GetProcAddress(module, RG_CVDC_BUILD_EXPORT)) : nullptr;
    const auto* build = getBuild ? getBuild(CVDC_RG_BUILD_ABI) : nullptr;
    if (!build || build->struct_size < sizeof(rg_cvdc_build) || build->abi_version != CVDC_RG_BUILD_ABI ||
        !build->build_id || !build->upstream_commit || std::strcmp(build->build_id, CVDC_RG_BUILD_ID) != 0 ||
        std::strcmp(build->upstream_commit, CVDC_RG_COMMIT) != 0 || build->integration_revision != CVDC_RG_REVISION ||
        build->camera_api_version != CVDC_RG_CAMERA_API || build->mask_api_version != CVDC_RG_MASK_API || build->skinning_api_version != CVDC_RG_SKINNING_API ||
        host->struct_size<offsetof(rg_host,transparent_mask_diagnostics)+sizeof(host->transparent_mask_diagnostics) ||
        !host->renderer_id_probe || !host->renderer_hair_source || !host->renderer_id_seal || !host->renderer_id_mask ||
        !host->renderer_id_diagnostics_v3 || !host->renderer_id_prewarm || !host->renderer_id_binding_diagnostics ||
        !host->capture_arm || !host->camera_depth_input_info || !host->camera_depth_tag_info || !host->depth_trace_native_point || !host->mask_draw_diagnostics ||
        !host->camera_depth_trace || !host->camera_depth_input_pixels || !host->camera_depth_audit_snapshot || !host->camera_depth_pixels || !host->skinning_watch || !host->skinning_snapshot || !host->skinning_draw_status ||
        !host->skinning_watch_state || !host->skinning_gpu_owned || !host->skinning_resolve_owned || !host->skinning_sources_partial ||
        !host->renderer_id_fragments || !host->renderer_id_scene_depth || !host->renderer_id_depth_proof ||
        !host->renderer_id_preparation || !host->renderer_id_fragments_raw || !host->renderer_id_transparent_diagnostics ||
        !host->renderer_id_prewarm_mode || !host->renderer_id_scheduler || !host->renderer_id_diagnostics_v4 ||
        !host->renderer_id_preparation_v2 || !host->renderer_id_transparent_v2 || !host->renderer_id_set_entity_kind || !host->coverage_diagnostics_v2 || !host->srv_registry_diagnostics ||
        !host->srv_registry_diagnostics_v2 || !host->gpu_retirement_status || !host->coverage_vrs_diagnostics ||
        !host->coverage_vrs_maps || !host->coverage_dither_states || !host->renderer_id_set_background_tag ||
        !host->renderer_id_fragments_owner_raw || !host->renderer_id_owner_raw_depth_proof || !host->mask_material_recovery ||
        !host->renderer_id_empty_observation || !host->coverage_dither_uploads ||
        !host->renderer_id_depth_owner_observation || !host->mask_depth_owner_replay ||
        !host->transparent_mask_native_color || !host->transparent_mask_read || !host->transparent_mask_diagnostics)
    {
        g_logger->Error(g_handle, "Capture disabled: incompatible REDGraph build. Install REDGraph.dll from the same CVDC package; the separately installed official host is insufficient for this collector.");
        return;
    }
    g_logger->InfoF(g_handle, "REDGraph build verified: %s upstream=%s revision=%u build_abi=%u mask_api=%u.",
        build->build_id, build->upstream_commit, build->integration_revision, build->abi_version, build->mask_api_version);
    const int32_t block = host->engine_block_find("CRenderInterface::CalculateSharedConstants");
    if (block < 0)
    {
        g_logger->ErrorF(g_handle, "Camera diagnostic unavailable: REDGraph rejected cb12 registration (%d).", block);
        return;
    }
    constexpr size_t ownerSize = offsetof(rg_host, instance_owner_status) + sizeof(host->instance_owner_status);
    if (host->struct_size >= ownerSize && host->instance_owner_subscribe && host->instance_owner_window && host->instance_owner_status)
        g_instanceSubscription = host->instance_owner_subscribe("CVDC capture owners", &OnOwnedDraw, nullptr);
    if (g_instanceSubscription <= 0 || host->renderer_id_set_entity_kind(&cvdc::CachedRenderEntityKind) != 0 ||
        host->renderer_id_set_background_tag(&cvdc::CachedBackgroundTag) != 0)
    {
        host->renderer_id_set_background_tag(nullptr);
        host->renderer_id_set_entity_kind(nullptr);
        g_logger->Error(g_handle, "Capture disabled: REDGraph instance owner and entity kind registration failed.");
        return;
    }
    g_cameraBlock = block;
    g_host = host;
    cvdc::RegisterFrameReadback(host);
    g_logger->InfoF(g_handle, "Camera diagnostic: REDGraph API %u ready, cb12 block=%d.", host->version, block);
    RegisterMeshLinkDiagnostics(host);
    g_logger->InfoF(g_handle, "Draw-owner capture registration: subscription=%d; skinned bodies/clothes; original-shader depth-only mask enabled.", g_instanceSubscription);

    RegisterDiagnosticOverlay(host);
}

bool MatrixFinite(const float* matrix)
{
    return std::all_of(matrix, matrix + 16, [](float value) { return std::isfinite(value); });
}

// An inverse check diagnoses the proposed layout. It does not identify the main view or a render frame.
double InverseResidual(const float* view, const float* inverse)
{
    double error = 0;
    for (unsigned row = 0; row < 4; ++row)
    {
        for (unsigned column = 0; column < 4; ++column)
        {
            double value = 0;
            for (unsigned k = 0; k < 4; ++k)
            {
                value += static_cast<double>(view[row * 4 + k]) * inverse[k * 4 + column];
            }
            error = std::max(error, std::abs(value - (row == column ? 1.0 : 0.0)));
        }
    }
    return error;
}

void LogMatrix(RED4ext::v1::PluginHandle handle, const RED4ext::v1::Logger& logger,
    const char* name, const float* matrix)
{
    for (unsigned row = 0; row < 4; ++row)
    {
        logger.InfoF(handle, "  camera %s row%u=[%.6g %.6g %.6g %.6g].", name, row,
            matrix[row * 4], matrix[row * 4 + 1], matrix[row * 4 + 2], matrix[row * 4 + 3]);
    }
}

bool InvertProjection(const float* input, std::array<double, 16>& inverse)
{
    double work[4][8]{};
    for (unsigned row = 0; row < 4; ++row)
        for (unsigned col = 0; col < 4; ++col)
        {
            work[row][col] = input[row * 4 + col];
            work[row][col + 4] = row == col ? 1.0 : 0.0;
        }
    for (unsigned col = 0; col < 4; ++col)
    {
        unsigned pivot = col;
        for (unsigned row = col + 1; row < 4; ++row)
            if (std::abs(work[row][col]) > std::abs(work[pivot][col])) pivot = row;
        if (std::abs(work[pivot][col]) < 1e-12) return false;
        if (pivot != col)
            for (unsigned k = 0; k < 8; ++k) std::swap(work[pivot][k], work[col][k]);
        const double divisor = work[col][col];
        for (double& value : work[col]) value /= divisor;
        for (unsigned row = 0; row < 4; ++row)
        {
            if (row == col) continue;
            const double factor = work[row][col];
            for (unsigned k = 0; k < 8; ++k) work[row][k] -= factor * work[col][k];
        }
    }
    for (unsigned row = 0; row < 4; ++row)
        for (unsigned col = 0; col < 4; ++col)
        {
            inverse[row * 4 + col] = work[row][col + 4];
            if (!std::isfinite(inverse[row * 4 + col])) return false;
        }
    return true;
}

template<typename T>
std::array<double, 4> TransformRow(const std::array<double, 4>& point, const std::array<T, 16>& matrix)
{
    std::array<double, 4> result{};
    for (unsigned col = 0; col < 4; ++col)
        for (unsigned row = 0; row < 4; ++row) result[col] += point[row] * matrix[row * 4 + col];
    return result;
}
}

namespace cvdc
{
bool NpcInSkinningWatch(const NpcInstanceCapture& instances,uint64_t npcId) noexcept {
    if(!std::ranges::binary_search(instances.skinningObservedNpcIds,npcId))return false;
    const auto* registered=FindScopeMember(instances.watchScope.registration,npcId);
    const auto* final=FindScopeMember(instances.watchScope.final,npcId);
    return registered && final && registered->watched && registered->registrationGeneration==final->registrationGeneration;
}
int WatchNpcSkinning(std::span<const NpcIdentity> candidates,std::span<const NpcIdentity> preliminaryVisible,
    uint64_t preliminaryFrame,std::span<const SkinningSourceRegistration> sources,std::span<uint32_t> results,
    size_t scratchBudget)
{
    const auto* host=g_host.load();
    if(candidates.size()*(sizeof(void*)+sizeof(uint64_t))+preliminaryVisible.size()*sizeof(uint64_t)+
       sources.size()*(sizeof(rg_skinning_source)+sizeof(SkinningSourceRejection))>scratchBudget)
        throw std::runtime_error("skinning watch registration scratch budget exceeded");
    std::vector<const void*> entities;entities.reserve(candidates.size());
    std::vector<uint64_t> ids;ids.reserve(candidates.size());
    for(const auto& npc:candidates) {entities.push_back(npc.entity.GetPtr());ids.push_back(npc.id);}
    std::sort(ids.begin(),ids.end());
    std::vector<uint64_t> visibleIds;visibleIds.reserve(preliminaryVisible.size());
    for(const auto& npc:preliminaryVisible)visibleIds.push_back(npc.id);
    std::sort(visibleIds.begin(),visibleIds.end());
    std::vector<rg_skinning_source> registered;registered.reserve(sources.size());
    for(const auto& source:sources)registered.push_back({source.component,source.rig,source.componentId,source.rigPathHash});
    const auto scratchBytes=VectorBytes(entities)+VectorBytes(ids)+VectorBytes(visibleIds)+VectorBytes(registered);
    if(scratchBytes>scratchBudget || sources.size()>(scratchBudget-scratchBytes)/sizeof(SkinningSourceRejection))
        throw std::runtime_error("skinning watch registration allocation exceeds the CPU budget");
    // Publish scope and registration result atomically relative to callbacks.
    // Retain requested IDs on failure: genuine failure must still report missing data.
    std::lock_guard lock(g_instanceMutex);
    g_skinningObservedIds=std::move(ids);
    g_skinningPreliminaryVisibleIds=std::move(visibleIds);
    g_skinningPreliminaryFrame=preliminaryFrame;
    g_skinningWatchEpoch=0;g_skinningSourceRejections.clear();
    g_skinningWatchResult=RG_E_UNAVAILABLE;
    if(entities.size()>UINT32_MAX)g_skinningWatchResult=RG_E_FULL;
    else if(host && host->struct_size>=offsetof(rg_host,skinning_snapshot)+sizeof(host->skinning_snapshot) && host->skinning_watch)
        g_skinningWatchResult=host->skinning_watch(entities.data(),static_cast<uint32_t>(entities.size()));
    g_skinningSourceWatchResult=RG_E_UNAVAILABLE;
    if(g_skinningWatchResult==0) {
        if(!entities.empty())g_skinningPinsPending=true;
        if(registered.size()>UINT32_MAX || results.size()>UINT32_MAX)g_skinningSourceWatchResult=RG_E_FULL;
        else if(host->skinning_sources_partial)
            g_skinningSourceWatchResult=host->skinning_sources_partial(registered.data(),static_cast<uint32_t>(registered.size()),results.data(),static_cast<uint32_t>(results.size()));
        rg_skinning_watch_state state{sizeof(state)};
        const auto stateResult=host->skinning_watch_state(&state);
        if(stateResult!=0 || !state.watch_epoch || (!entities.empty() && !state.watching))
            g_skinningWatchResult=stateResult!=0?stateResult:RG_E_UNAVAILABLE;
        else g_skinningWatchEpoch=state.watch_epoch;
        if(g_skinningSourceWatchResult==0) {
          const auto excluded=std::ranges::count_if(results,[](uint32_t result) {
              return result!=RG_SKIN_REG_ACCEPTED && result!=RG_SKIN_REG_DUPLICATE;
          });
          g_skinningSourceRejections.reserve(static_cast<size_t>(excluded));
          if(VectorBytes(g_skinningSourceRejections)>scratchBudget-scratchBytes)
              throw std::runtime_error("skinning watch rejection allocation exceeds the CPU budget");
          for(size_t i=0;i<sources.size();++i) {
            const auto result=results[i];
            if(result==RG_SKIN_REG_ACCEPTED || result==RG_SKIN_REG_DUPLICATE)continue;
            const auto& source=sources[i];
            g_skinningSourceRejections.push_back({source.npcId,source.componentId,result});
            g_logger->InfoF(g_handle,"Skinning source excluded: watch_epoch=%llu npc_id=%llu component_id=%llu status=%u reason=%s.",
                g_skinningWatchEpoch,source.npcId,source.componentId,result,
                result==RG_SKIN_REG_INVALID?"invalid_source":result==RG_SKIN_REG_CONFLICT?"conflicting_source":"unavailable");
          }
        }
    }
    g_logger->InfoF(g_handle,"Skinning watch: preliminary_frame=%llu preliminary_visible=%zu candidates=%zu sources=%zu excluded_sources=%zu watch_epoch=%llu watch=%d source_watch=%d.",
        preliminaryFrame,preliminaryVisible.size(),candidates.size(),sources.size(),g_skinningSourceRejections.size(),g_skinningWatchEpoch,g_skinningWatchResult,g_skinningSourceWatchResult);
    return g_skinningWatchResult!=0?g_skinningWatchResult:g_skinningSourceWatchResult;
}
void StopNpcSkinning()
{
    const auto* host=g_host.load();
    std::lock_guard lock(g_instanceMutex);
    ResetSkinningWatch();
    if(host && host->struct_size>=offsetof(rg_host,skinning_snapshot)+sizeof(host->skinning_snapshot) && host->skinning_watch)
        host->skinning_watch(nullptr,0);
}
bool SkinningPinsCanRetire()
{
    const auto* host=g_host.load();
    if(!g_skinningPinsPending)return true;
    if(!host)return false;
    rg_skinning_watch_state state{sizeof(state)};
    if(host->skinning_watch_state(&state)!=0 || state.watching || state.readers)return false;
    g_skinningPinsPending=false;
    return true;
}
uint64_t ArmNpcInstanceCapture(uint32_t work, bool maskDetails, bool skinning, bool skinningDetails, bool preliminary)
{
    const bool mask = (work & RG_CAPTURE_MASK) != 0;
    const bool labelOwners = mask || (work & RG_CAPTURE_RENDERER_ID);
    const bool owners = labelOwners || (work & RG_CAPTURE_CAMERA);
    const auto* host = g_host.load();
    if (!host) return 0;
    if (!owners)
    {
        rg_vram_stats stats{sizeof(stats)};
        if (host->vram_stats(&stats) != 0 || stats.frame == UINT64_MAX) return 0;
        if (!work) return stats.frame + 1;
        if (host->capture_arm(nullptr, 0, stats.frame + 1, work) != 0) return 0;
        rg_mask_info prepared{sizeof(prepared)};
        return host->mask_snapshot(&prepared, nullptr, 0) == 0 && prepared.status == 1 ? prepared.frame : 0;
    }
    {
        // ArmFrameReadback only enters from idle; a completed attempt may
        // still retain its old label map until the next Running update.
        std::lock_guard lock(g_instanceMutex);
        if(!g_instanceArmed)ReleaseOwnerPins();
    }
    NpcRegistryObservation registry;
    RenderOwnerInventory backgroundOwners;
    const bool crowdFilter=(work&RG_CAPTURE_EXCLUDED_CROWD)!=0;
    const bool ownerDetails=maskDetails && !preliminary;
    auto identities = labelOwners ? SnapshotNpcIdentities(SkinningCopyBudget,&registry,
        (ownerDetails||crowdFilter)?&backgroundOwners:nullptr,ownerDetails,crowdFilter) : std::optional{std::vector<NpcIdentity>{}};
    NpcWatchScope preliminaryScope;
    if (preliminary && labelOwners && identities)
    {
        const auto camera = ReadCaptureCamera(0, 0);
        const bool fresh=camera.usable && (!g_lastCandidateCameraWrite || camera.write>g_lastCandidateCameraWrite);
        preliminaryScope.preliminaryCamera={camera.write,g_lastCandidateCameraWrite,camera.usable,fresh};
        preliminaryScope.preliminaryCamera.worldToView=camera.worldToView;
        preliminaryScope.preliminaryCamera.margin=PreliminaryWatchMargin;
        preliminaryScope.preliminaryCamera.observedTick=GetTickCount64();
        g_lastCandidateCameraWrite=std::max(g_lastCandidateCameraWrite,camera.write);
        preliminaryScope.preliminary=ClassifyMaskCandidates(*identities,
            {camera.worldToView, camera.viewToClip, camera.write, fresh,PreliminaryWatchMargin},
            SkinningCopyBudget-VectorBytes(*identities)-backgroundOwners.Bytes());
        preliminaryScope.preliminaryRegistry=registry;
    }
    std::lock_guard lock(g_instanceMutex);
    g_instanceData = {};
    g_instanceData.backgroundOwners=std::move(backgroundOwners);
    g_instanceData.registryAtArm=registry;
    g_instanceData.registrySnapshotComplete=labelOwners && identities.has_value() && registry.complete;
    g_skinningCopyFailure = nullptr;
    g_rigRequest = RigRequest::Idle; g_rigFrame = 0;
    g_visibleRigIds.clear(); g_visibleRigs = {};
    g_instanceRangeCount = 0;
    g_instanceSelectedFrame = 0;
    ReleaseOwnerPins();
    g_preliminaryScope=std::move(preliminaryScope);
    g_releasePins = false;
    g_instanceArmed = false;
    if (!identities || g_instanceSubscription <= 0)
    {
        g_instanceData.status = "registry_or_owner_subscription_unavailable";
        return 0;
    }
    constexpr size_t targetBytes=sizeof(cvdc::NpcIdentity)+sizeof(cvdc::NpcMaskTarget)+sizeof(rg_mask_target)+sizeof(NpcScopeMember)+
        NpcOwnerMapEntryBytes+4*sizeof(void*);
    if (identities->size() >= UINT32_MAX || identities->size()>SkinningCopyBudget/targetBytes) {
        g_instanceData.status="mask_target_metadata_budget_exceeded";
        return 0;
    }
    g_collectOwnerDetails = maskDetails;
    g_collectSkinning = skinning;
    g_collectSkinningDetails = skinningDetails;
    g_collectPreliminaryOwners=preliminary && labelOwners;
    g_instancePins = std::move(*identities);
    std::vector<rg_mask_target> targets;
    try {
        g_instanceData.targets.reserve(g_instancePins.size());
        targets.reserve(g_instancePins.size());
        g_npcIds.reserve(g_instancePins.size());
        if(skinning) {
            g_instanceData.watchScope=std::move(g_watchScope);
            g_instanceData.watchScope.final.reserve(g_instancePins.size());
            g_instanceData.watchScope.finalRegistry=registry;
        }
        const uint64_t targetStorage=uint64_t(g_instanceData.targets.capacity())*sizeof(NpcMaskTarget)+
            uint64_t(targets.capacity())*sizeof(rg_mask_target)+g_instanceData.backgroundOwners.Bytes()+
            OwnerPinBytes()+ScopeBytes(g_instanceData.watchScope)+
            uint64_t(g_instancePins.size())*NpcOwnerMapEntryBytes;
        if(targetStorage>SkinningCopyBudget)throw std::runtime_error("mask target metadata budget exceeded");
        for (const auto &npc : g_instancePins)
        {
            if(!g_npcIds.emplace(npc.entity.GetPtr(),npc.id).second)
                throw std::runtime_error("nonunique NPC target identity");
            const auto label = static_cast<uint32_t>(targets.size() + 1);
            targets.push_back({npc.entity.GetPtr(), label});
            g_instanceData.targets.push_back({label, npc.id});
            auto& target=g_instanceData.targets.back();
            target.registrationGeneration=npc.registrationGeneration;
            target.datasetKind=npc.datasetKind;target.typeEvidence=npc.typeEvidence;
            target.npcType=npc.npcType;target.mechanicalRig=npc.mechanicalRig;
            if(skinning) {
                const auto* registered=FindScopeMember(g_instanceData.watchScope.registration,npc.id);
                g_instanceData.watchScope.final.push_back({npc.id,npc.registrationGeneration,NpcFrustumStatus::NotEvaluated,
                    SameGeneration(registered,npc) && registered->watched,npc.datasetKind});
            }
        }
        ResetSkinningFrame();
    } catch (const std::exception& e) {
        g_logger->WarnF(g_handle,"NPC mask target preparation failed: %s",e.what());
        g_instanceData.status="mask_target_metadata_allocation_or_budget_failed";
        g_releasePins=true;
        return 0;
    }
    if (g_skinningBytes>SkinningCopyBudget || targets.capacity()>(SkinningCopyBudget-g_skinningBytes)/sizeof(rg_mask_target)) {
        g_instanceData.status="mask_target_metadata_budget_exceeded";
        g_releasePins=true;
        return 0;
    }
    auto first = host->instance_owner_window(g_instanceSubscription, 1);
    const auto maskResult =
        first ? host->capture_arm(targets.data(), static_cast<uint32_t>(targets.size()), first, work) : RG_E_UNAVAILABLE;
    if (first && maskResult != 0)
    {
        host->instance_owner_window(g_instanceSubscription, 0);
        g_logger->ErrorF(g_handle,
                         "Cannot arm NPC render capture: targets=%zu result=%d (RG_E_FULL means layer/memory budget "
                         "exceeded; no targets silently dropped).",
                         targets.size(), maskResult);
        g_instanceData.status = "mask_arming_failed";
        g_releasePins = true;
        return 0;
    }
    if (first)
    {
        rg_mask_info prepared{sizeof(rg_mask_info)};
        if (host->mask_snapshot(&prepared, nullptr, 0) != 0 || prepared.status != 1 || prepared.frame < first)
        {
            host->instance_owner_window(g_instanceSubscription, 0);
            host->mask_cancel();
            g_instanceData.status = "mask_frame_arming_failed";
            g_releasePins = true;
            return 0;
        }
        first = prepared.frame;
    }
    g_instanceData.firstFrame = first;
    g_instanceData.available = first != 0 && mask;
    g_instanceData.status = first ? "armed" : "owner_hooks_unavailable";
    if (!first)
        g_instanceData.statusFlags = host->instance_owner_status(g_instanceSubscription);
    g_instanceArmed = first != 0;
    if (!first)
        g_releasePins = true;
    return first;
}
void SelectNpcInstanceFrame(uint64_t frame)
{
    std::lock_guard lock(g_instanceMutex);
    g_instanceSelectedFrame = frame;
    if (g_instanceData.observedFrame != frame)
    { g_instanceData.draws.clear(); g_instanceRangeCount = 0; g_preliminaryDrawOwners.clear(); ResetSkinningFrame(); }
}
NpcInstanceCapture TakeNpcInstanceCapture(uint64_t frame)
{
    const auto* host = g_host.load();
    if (host && g_instanceSubscription > 0) host->instance_owner_window(g_instanceSubscription, 0);
    std::lock_guard lock(g_instanceMutex);
    g_instanceArmed = false;
    g_instanceData.registryAtReadback=ReadNpcRegistryObservation();
    g_instanceData.registryStable=g_instanceData.registrySnapshotComplete && g_instanceSelectedFrame==frame &&
        g_instanceData.firstFrame && g_instanceData.registryAtReadback.complete &&
        g_instanceData.registryAtReadback.registerCalls==g_instanceData.registryAtArm.registerCalls &&
        g_instanceData.registryAtReadback.unregisterCalls==g_instanceData.registryAtArm.unregisterCalls;
    if(g_collectPreliminaryOwners) {
        if(g_instanceData.observedFrame!=frame)g_preliminaryDrawOwners.clear();
        else g_preliminaryScope.observedOwnerFrame=frame;
    }
    // Keep original identities alive until visible-only rig collection on the game thread.
    g_rigFrame = frame;
    if (g_instanceData.available)
    {
        g_instanceData.statusFlags = host->instance_owner_status(g_instanceSubscription);
        if (g_instanceData.observedFrame != frame)
        {
            g_instanceData.draws.clear(); g_instanceData.available = false;
            g_instanceData.status = "no_draws_from_captured_frame";
        }
        else g_instanceData.status = "owner_ranges_only; visibility_not_evaluated; coverage_partial";
    }
    // Probe the host budget even when no CPU sample reached a callback.
    if(g_collectSkinning && host) {
        rg_skinning_watch_state state{sizeof(state)};
        const auto result=host->skinning_watch_state(&state);
        const bool sameWatch=result==0 && state.struct_size==sizeof(state) && state.watch_epoch==g_instanceData.skinningWatchEpoch;
        if(!sameWatch || state.error || state.gathering) {
            g_instanceData.skinningIncomplete=true;
            if(g_instanceData.skinningWatchResult==0)g_instanceData.skinningWatchResult=result!=0?result:RG_E_UNAVAILABLE;
        }
        if(sameWatch && (state.overflow || state.overflow_reasons))g_instanceData.skinningOverflow=true;
    }
    if(host && host->skinning_gpu_owned)for(auto& sample:g_instanceData.skinning) {
        if(g_instanceData.skinningOverflow)break;
        rg_skinning_gpu gpu{sizeof(gpu)};
        const auto gpuResult=host->skinning_gpu_owned(frame,sample.firstDraw,sample.appendSequence,sample.ownerGeneration,sample.epoch,&gpu);
        if(gpuResult!=0) {
            if(gpuResult==RG_E_FULL)g_instanceData.skinningOverflow=true;
            continue;
        }
        const auto attemptCount=g_collectSkinningDetails?gpu.attempt_count:0;
        const size_t attemptBytes=size_t(attemptCount)*sizeof(cvdc::SkinningAttempt);
        if(attemptBytes>SkinningCopyBudget-g_skinningBytes || (attemptCount && !gpu.attempts)) {
            MarkSkinningCopyFailure(attemptCount && !gpu.attempts?"gpu_attempt_metadata_invalid":"gpu_attempt_copy_budget");continue;
        }
        const auto oldCapacity=sample.gpuAttempts.capacity();
        try {sample.gpuAttempts.reserve(attemptCount);}
        catch(const std::bad_alloc&) {MarkSkinningCopyFailure("gpu_attempt_allocation");continue;}
        g_skinningBytes+=(sample.gpuAttempts.capacity()-oldCapacity)*sizeof(cvdc::SkinningAttempt);
        if(g_skinningBytes>SkinningCopyBudget){MarkSkinningCopyFailure("gpu_attempt_copy_budget");continue;}
        for(uint32_t i=0;i<attemptCount;++i) {
            const auto& a=gpu.attempts[i];cvdc::SkinningAttempt copy;
            copy.drawId=a.draw_id;copy.status=a.status;copy.reason=a.reason;
            copy.instanceSlot=a.instance_slot;copy.instanceStride=a.instance_stride;
            copy.worldStatus=a.world_status;copy.worldObservationStatus=a.world_observation_status;
            copy.worldUpdatePath=a.world_update_path;copy.worldBindingKind=a.world_binding_kind;
            copy.attachmentFlags=a.attachment_flags;copy.attachmentFlagsObserved=a.attachment_flags_observed;
            copy.worldPublication=a.world_publication_sequence;copy.worldConsumption=a.world_consumption_sequence;
            std::copy_n(a.vs_hash,16,copy.vsHash.begin());sample.gpuAttempts.push_back(copy);
        }
        sample.gpuDraw=gpu.draw_id;sample.gpuCopyReason=gpu.copy_reason;
        sample.gpuStatus=gpu.status;sample.gpuComparedMatrices=gpu.matrix_count;sample.gpuDifferentWords=gpu.different_words;
        sample.gpuPaletteOffset=gpu.palette_offset;sample.gpuPaletteStride=gpu.palette_stride;
        sample.gpuWorldMatches=gpu.instance_world_matches!=0;sample.gpuMaxError=gpu.max_absolute_error;
        std::copy_n(gpu.vs_hash,16,sample.gpuVsHash.begin());
        sample.gpuCandidateVersions=gpu.candidate_versions;sample.gpuMatchingVersions=gpu.matching_versions;
        sample.gpuAppendDifferentWords=gpu.append_different_words;sample.gpuAppendMaxError=gpu.append_max_absolute_error;
        sample.resolvedSequence=gpu.resolved_sequence;
        // A later proof must not erase an observed world conflict in this range.
        if(sample.status==4) {sample.gpuStatus=9;continue;}
        if(gpu.status==1) {
            rg_skinning_sample resolved{sizeof(resolved)};
            const auto result=host->skinning_resolve_owned(frame,sample.firstDraw,sample.appendSequence,sample.ownerGeneration,sample.epoch,&resolved);
            if(result!=0 || resolved.sequence!=gpu.resolved_sequence || resolved.component_id!=sample.componentId ||
               resolved.watch_epoch!=sample.epoch || resolved.status!=1 || !resolved.pose_palette_consistent ||
               resolved.bone_count>1024 || !resolved.bones || resolved.source_pose_count>1024 ||
               (resolved.source_pose_status==RG_SKIN_POSE_MATCHED ? !resolved.source_pose_count || !resolved.source_pose
                                                                : resolved.source_pose_count!=0)) {
                sample.gpuStatus=11;g_instanceData.skinningIncomplete=true;
                cvdc::SkinningObservationEvent event;event.kind=5;event.npcId=sample.npcId;event.frame=frame;event.drawId=sample.firstDraw;
                event.ownerGeneration=sample.ownerGeneration;event.meshHash=sample.meshHash;event.sequence=sample.appendSequence;
                event.result=result;event.originalStatus=resolved.status;event.validationStage=resolved.validation_stage;RecordSkinningEvent(event);
                if(result==RG_E_FULL)g_instanceData.skinningOverflow=true;
                continue;
            }
            const size_t oldBytes=SkinningPayloadBytes(sample);
            const size_t newBytes=size_t(resolved.bone_count)*sizeof(cvdc::SkinningBone)+
                size_t(resolved.source_pose_count)*sizeof(rg_skinning_pose_joint);
            if(oldBytes+newBytes+sizeof(cvdc::SkinningSample)>SkinningCopyBudget-g_skinningBytes) {
                sample.gpuStatus=11;MarkSkinningCopyFailure("resolved_sample_copy_budget");continue;
            }
            // Allocate a replacement first, so an allocation failure cannot leave
            // a partly copied sample carrying a GPU verification flag.
            try {
                auto replacement=sample;CopySkinningSample(resolved,replacement);
                replacement.sourcePoseStatus=resolved.source_pose_status;
                if(resolved.source_pose_count)replacement.sourcePose.assign(resolved.source_pose,resolved.source_pose+resolved.source_pose_count);
                else replacement.sourcePose.clear();
                const auto replacementBytes=SkinningPayloadBytes(replacement);
                if(replacementBytes>SkinningCopyBudget-g_skinningBytes) {
                    sample.gpuStatus=11;MarkSkinningCopyFailure("resolved_sample_copy_budget");continue;
                }
                sample=std::move(replacement);g_skinningBytes=g_skinningBytes-oldBytes+replacementBytes;
            }catch(const std::bad_alloc&) {sample.gpuStatus=11;MarkSkinningCopyFailure("resolved_sample_allocation");}
        }
    }
    if(g_collectSkinning || g_instanceData.skinningOverflow) {
        rg_skinning_watch_state state{sizeof(state)};
        const auto result=host?host->skinning_watch_state(&state):RG_E_UNAVAILABLE;
        const bool sameWatch=result==0 && state.struct_size==sizeof(state) && state.watch_epoch==g_instanceData.skinningWatchEpoch;
        if(!sameWatch || state.error || state.gathering) {
            g_instanceData.skinningIncomplete=true;
            if(g_instanceData.skinningWatchResult==0)g_instanceData.skinningWatchResult=result!=0?result:RG_E_UNAVAILABLE;
        }
        if(sameWatch) {
            g_instanceData.skinningBudgetState=state;
            g_instanceData.skinningBudgetStateValid=true;
            if(state.overflow || state.overflow_reasons)g_instanceData.skinningOverflow=true;
            if(state.first_gpu_failure_draw)g_logger->WarnF(g_handle,
                "Skinning GPU failure: frame=%llu epoch=%llu first_frame=%llu first_draw=%llu first_reason=%s first_reason_code=%u first_hresult=0x%08X gpu_allocations_failed=%llu readback_allocations_failed=%llu readback_maps_failed=%llu allocation_info_failures=%llu pipeline_setup_failures=%llu gpu_bytes=%llu gpu_retiring_bytes=%llu gpu_limit=%llu.",
                frame,state.watch_epoch,state.first_gpu_failure_frame,state.first_gpu_failure_draw,SkinGpuFailureName(state.first_gpu_failure_reason),
                state.first_gpu_failure_reason,static_cast<unsigned>(state.first_gpu_failure_hresult),state.gpu_allocation_failures,
                state.readback_allocation_failures,state.readback_map_failures,state.allocation_info_failures,state.pipeline_setup_failures,
                state.gpu_bytes,state.gpu_retiring_bytes,state.gpu_limit);
        }
        if(g_instanceData.skinningOverflow)g_logger->WarnF(g_handle,"Skinning budget exceeded: frame=%llu epoch=%llu host_state_valid=%u host_cpu_bytes=%llu host_cpu_limit=%llu host_gpu_bytes=%llu host_gpu_retiring_bytes=%llu host_gpu_limit=%llu host_cpu_overflow=%u host_gpu_overflow=%u host_other_overflow=%u collector_bytes=%zu collector_limit=%zu collector_failure=%s watch=%d source_watch=%d.",
            frame,g_instanceData.skinningWatchEpoch,unsigned(sameWatch),state.cpu_bytes,state.cpu_limit,state.gpu_bytes,state.gpu_retiring_bytes,state.gpu_limit,
            unsigned(sameWatch && (state.overflow_reasons&RG_SKIN_OVERFLOW_CPU_BUDGET)),unsigned(sameWatch && (state.overflow_reasons&RG_SKIN_OVERFLOW_GPU_BUDGET)),
            unsigned(sameWatch && (state.overflow_reasons&RG_SKIN_OVERFLOW_ALLOCATION_OR_LIMIT)),g_skinningBytes,SkinningCopyBudget,
            g_skinningCopyFailure?g_skinningCopyFailure:"none",g_instanceData.skinningWatchResult,g_instanceData.skinningSourceWatchResult);
    }
    decltype(g_skinRigLinks){}.swap(g_skinRigLinks);
    const auto linkCount=std::ranges::count_if(g_instanceData.skinning,[](const auto& sample){return sample.status==1 || sample.status==5;});
    if(g_skinningBytes>SkinningCopyBudget || static_cast<size_t>(linkCount)>(SkinningCopyBudget-g_skinningBytes)/sizeof(SkinningRigLink))
        MarkSkinningCopyFailure("skinning_rig_link_budget");
    else {
        g_skinRigLinks.reserve(static_cast<size_t>(linkCount));
        if(VectorBytes(g_skinRigLinks)>SkinningCopyBudget-g_skinningBytes)MarkSkinningCopyFailure("skinning_rig_link_budget");
        else for(const auto& sample:g_instanceData.skinning)if(sample.status==1 || sample.status==5)
            g_skinRigLinks.push_back({sample.npcId,sample.componentId,sample.sourceComponentId,sample.sourceRigPathHash,sample.sourceRigPinned});
    }
    return std::move(g_instanceData);
}
bool RequestVisibleNpcRigs(uint64_t frame, std::span<const NpcMaskTarget> targets, bool preparePose, bool rawPose, bool skinning,
    std::span<const NpcScopeIdentity> forced)
{
    std::lock_guard lock(g_instanceMutex);
    if (!frame || g_rigFrame != frame || g_rigRequest != RigRequest::Idle || g_releasePins) return false;
    decltype(g_visibleRigIds){}.swap(g_visibleRigIds);
    const auto visibleCount=std::ranges::count_if(targets,VisibleNpc);
    const auto residentBytes=g_skinningBytes+VectorBytes(g_skinRigLinks);
    const auto visibleBytes=static_cast<size_t>(visibleCount)*sizeof(uint64_t);
    if(residentBytes>SkinningCopyBudget || visibleBytes>SkinningCopyBudget-residentBytes ||
       forced.size()>(SkinningCopyBudget-residentBytes-visibleBytes)/(2*sizeof(NpcScopeIdentity)))
        throw std::runtime_error("visible NPC rig request exceeds the CPU budget");
    g_visibleRigIds.reserve(static_cast<size_t>(visibleCount));
    if(VectorBytes(g_visibleRigIds)>SkinningCopyBudget-residentBytes)
        throw std::runtime_error("visible NPC rig request allocation exceeds the CPU budget");
    if(preparePose && skinning) {
        g_preliminaryScope.forced.assign(forced.begin(),forced.end());
        if(VectorBytes(g_preliminaryScope.forced)>(SkinningCopyBudget-residentBytes-VectorBytes(g_visibleRigIds))/2)
            throw std::runtime_error("forced NPC observation allocation exceeds the CPU budget");
        g_skinningBytes+=2*VectorBytes(g_preliminaryScope.forced);
    }
    for (const auto& target : targets) if (VisibleNpc(target))
    {
        // Only ID comparisons here: the disk/readback worker never inspects an engine object.
        if (!std::ranges::binary_search(g_instancePins,target.npcId,std::ranges::less{},&NpcIdentity::id)) return false;
        g_visibleRigIds.push_back(target.npcId);
    }
    g_visibleRigs = {};
    g_preparePose = preparePose;
    g_collectRawPose = rawPose;
    g_prepareSkinning = skinning;
    g_rigRequest = g_visibleRigIds.empty() ? RigRequest::Ready : RigRequest::Pending;
    if (g_visibleRigIds.empty() && !preparePose) { g_visibleRigs.status = "completed"; g_releasePins = true; }
    if (g_visibleRigIds.empty() && preparePose) g_rigRequest = RigRequest::Pending;
    return true;
}
bool TakeVisibleNpcRigs(uint64_t frame, NpcRigCapture& result)
{
    std::lock_guard lock(g_instanceMutex);
    if (g_rigFrame != frame || g_rigRequest != RigRequest::Ready) return false;
    result = std::move(g_visibleRigs);
    g_rigRequest = RigRequest::Idle; g_rigFrame = 0; g_visibleRigIds.clear();
    return true;
}
void CancelNpcInstanceCapture()
{
    const auto* host = g_host.load();
    if (host && g_instanceSubscription > 0) host->instance_owner_window(g_instanceSubscription, 0);
    std::lock_guard lock(g_instanceMutex);
    g_instanceArmed = false; g_releasePins = true; g_instanceData = {};
    g_skinningCopyFailure = nullptr;
    ResetSkinningWatch();
    g_rigRequest = RigRequest::Idle; g_rigFrame = 0; g_visibleRigIds.clear(); g_visibleRigs = {};
}
void UpdateNpcInstanceCapture()
{
    uint64_t frame = 0;
    bool preparePose = false, rawPose = false, skinning = false;
    try
    {
        const bool previousPoseRetired=RootPoseObservationRetired();
        std::vector<NpcIdentity> selected;
        NpcWatchScope scope;
        std::vector<SkinningRigLink> skinLinks;
        size_t baseBytes=0;
        {
            std::lock_guard lock(g_instanceMutex);
            if (g_releasePins) {
                ReleaseOwnerPins(); g_releasePins = false;
                ClearBackgroundObservation();
            }
            if (g_rigRequest != RigRequest::Pending) return;
            if(g_preparePose && !previousPoseRetired)return; // Running update retires the previous watch passively.
            frame = g_rigFrame; g_rigRequest = RigRequest::Collecting;
            preparePose = g_preparePose; rawPose = g_collectRawPose; skinning = g_prepareSkinning;
            const auto residentBytes=g_skinningBytes+VectorBytes(g_visibleRigIds)+VectorBytes(g_skinRigLinks);
            const auto copyBytes=g_visibleRigIds.size()*sizeof(NpcIdentity);
            if(residentBytes>SkinningCopyBudget || copyBytes>SkinningCopyBudget-residentBytes)
                throw std::runtime_error("NPC rig/candidate preparation exceeds the CPU budget");
            selected.reserve(g_visibleRigIds.size());
            if(VectorBytes(selected)>SkinningCopyBudget-residentBytes)
                throw std::runtime_error("NPC rig/candidate allocation exceeds the CPU budget");
            if (!preparePose) skinLinks=std::move(g_skinRigLinks);
            for (auto id : g_visibleRigIds) {
                const auto npc=std::ranges::lower_bound(g_instancePins,id,std::ranges::less{},&NpcIdentity::id);
                if(npc==g_instancePins.end() || npc->id!=id)
                    throw std::runtime_error("visible NPC identity was not retained");
                selected.push_back(*npc);
            }
            // Readback has ended. The selected/candidate copies now own the
            // necessary identities; release the rest on this game thread.
            baseBytes=g_skinningBytes-std::min(g_skinningBytes,OwnerPinBytes());
            if(preparePose && skinning) {
                if(g_preliminaryDrawOwners.size()>(SkinningCopyBudget-residentBytes-VectorBytes(selected))/sizeof(NpcPreliminaryOwner))
                    throw std::runtime_error("preliminary draw owner snapshot exceeds the CPU budget");
                g_preliminaryScope.preliminaryOwners.reserve(g_preliminaryDrawOwners.size());
                if(VectorBytes(g_preliminaryScope.preliminaryOwners)>SkinningCopyBudget-residentBytes-VectorBytes(selected))
                    throw std::runtime_error("preliminary draw owner allocation exceeds the CPU budget");
                for(const auto& [generation,id]:g_preliminaryDrawOwners)
                    g_preliminaryScope.preliminaryOwners.push_back({id,generation});
                scope=std::move(g_preliminaryScope);
                std::ranges::sort(scope.preliminaryOwners,[](const auto& a,const auto& b) {
                    return a.npcId!=b.npcId?a.npcId<b.npcId:a.ownerGeneration<b.ownerGeneration;
                });
            }
            ReleaseOwnerPins();
            ClearBackgroundObservation();
            decltype(g_visibleRigIds){}.swap(g_visibleRigIds);
            decltype(g_skinRigLinks){}.swap(g_skinRigLinks);
        }
        // No callback mutex during registry/asset reads. These handles are copied
        // and destroyed only on the game thread; cancellation cannot recycle IDs.
        NpcRigCapture result;
        if (preparePose)
        {
            std::vector<NpcIdentity> candidates;
            if (skinning)
            {
                // Refresh the registry, then union the two approximate frusta,
                // visible preliminary NPCs, actual preliminary owners and any
                // generation-matched IDs requested by a fresh observation retry.
                const auto resident=baseBytes+VectorBytes(selected)+ScopeBytes(scope);
                if(resident>SkinningCopyBudget)throw std::runtime_error("skinning candidate preparation exceeds the CPU budget");
                auto identities=SnapshotNpcIdentities(SkinningCopyBudget-resident,&scope.registrationRegistry);
                if (!identities) throw std::runtime_error("NPC registry or CPU budget unavailable while preparing skinning candidates");
                const auto camera=ReadCaptureCamera(0,0);
                const bool fresh=camera.usable && camera.write>g_lastCandidateCameraWrite;
                scope.registrationCamera={camera.write,g_lastCandidateCameraWrite,camera.usable,fresh};
                scope.registrationCamera.worldToView=camera.worldToView;
                scope.registrationCamera.observedTick=GetTickCount64();
                ExpandWatchForMotion(scope.preliminaryCamera,scope.registrationCamera);
                g_lastCandidateCameraWrite=std::max(g_lastCandidateCameraWrite,camera.write);
                scope.registration=ClassifyMaskCandidates(*identities,
                    {camera.worldToView,camera.viewToClip,camera.write,fresh,scope.registrationCamera.margin},
                    SkinningCopyBudget-resident-VectorBytes(*identities));
                const auto mergeResident=resident+VectorBytes(*identities)+VectorBytes(scope.registration);
                if(mergeResident>SkinningCopyBudget || identities->size()>(SkinningCopyBudget-mergeResident)/sizeof(NpcIdentity))
                    throw std::runtime_error("skinning candidate union budget exceeded; no candidates silently dropped");
                candidates.reserve(identities->size());
                if(VectorBytes(candidates)>SkinningCopyBudget-mergeResident)
                    throw std::runtime_error("skinning candidate union allocation exceeds the CPU budget");
                const auto counts=BuildWatchCandidates(scope,*identities,selected,candidates);
                if(candidates.size()>UINT32_MAX)throw std::runtime_error("skinning candidate count exceeds the API range");
                identities.reset();
                g_logger->InfoF(g_handle,"Skinning candidate selection: preliminary_frame=%llu preliminary_candidates=%zu current_candidates=%zu union=%zu preliminary_visible=%zu actual_owner_pairs=%zu owner_added=%zu forced_requested=%zu forced_added=%zu mechanical_excluded=%zu watch_margin=%f wide_motion=%u camera_preliminary_write=%llu camera_preliminary_previous_write=%llu camera_registration_write=%llu camera_preliminary_used=%u camera_registration_used=%u scope_bytes=%zu collector_limit=%zu.",
                    frame,counts.preliminary,counts.current,candidates.size(),selected.size(),scope.preliminaryOwners.size(),counts.ownerAdded,scope.forced.size(),counts.forcedAdded,
                    counts.mechanicalExcluded,scope.registrationCamera.margin,unsigned(scope.registrationCamera.wideMotion),
                    scope.preliminaryCamera.write,scope.preliminaryCamera.previousWrite,scope.registrationCamera.write,
                    unsigned(scope.preliminaryCamera.usedForFrustum),unsigned(scope.registrationCamera.usedForFrustum),ScopeBytes(scope),SkinningCopyBudget);
            }
            BeginRootPoseObservation(selected,candidates,frame,rawPose,skinning,
                baseBytes+VectorBytes(selected)+VectorBytes(candidates)+ScopeBytes(scope));
            result.status = "completed";
        }
        else result = CollectNpcRigDefinitions(selected, skinLinks, rawPose);
        bool cancelled=false;
        {
            std::lock_guard lock(g_instanceMutex);
            if (g_rigFrame == frame && g_rigRequest == RigRequest::Collecting)
            { if(preparePose && skinning)g_watchScope=std::move(scope);g_visibleRigs = std::move(result); g_rigRequest = RigRequest::Ready; g_releasePins = true; }
            else cancelled=preparePose;
        }
        if(cancelled)EndRootPoseObservation(); // Stop takes the callback mutex too.
    }
    catch (const std::exception& e)
    {
        // Do not unwind allocation/asset failures through Running update. The
        // worker still saves the images with an explicit missing-inventory status.
        g_logger->WarnF(g_handle,"NPC pose/rig preparation failed: frame=%llu reason=%s",frame,e.what());
        if(preparePose)EndRootPoseObservation();
        std::lock_guard lock(g_instanceMutex);
        if (frame && g_rigFrame == frame && g_rigRequest == RigRequest::Collecting)
        { g_visibleRigs = {}; g_visibleRigs.status = "failed"; g_rigRequest = RigRequest::Ready; g_releasePins = true; }
    }
    catch (...)
    {
        if(preparePose)EndRootPoseObservation();
        std::lock_guard lock(g_instanceMutex);
        if (frame && g_rigFrame == frame && g_rigRequest == RigRequest::Collecting)
        { g_visibleRigs = {}; g_visibleRigs.status = "failed"; g_rigRequest = RigRequest::Ready; g_releasePins = true; }
    }
}

CaptureCamera ReadCaptureCamera(uint64_t frame, uint32_t view)
{
    CaptureCamera result;
    result.observedFrame = frame;
    result.observedView = view;
    const auto* host = g_host.load();
    const int32_t block = g_cameraBlock.load();
    if (!g_enabled || !host || block < 0) return result;
    result.write = host->engine_block(static_cast<uint32_t>(block), result.raw.data(),
        static_cast<uint32_t>(sizeof(result.raw)), &result.bytes);
    result.available = result.write != 0 && result.bytes == sizeof(result.raw);
    if (!result.available) return result;
    std::copy_n(result.raw.data() + 4, 16, result.worldToView.begin());
    std::copy_n(result.raw.data() + 36, 16, result.viewToWorld.begin());
    std::copy_n(result.raw.data() + 52, 16, result.viewToClip.begin());
    if (!MatrixFinite(result.worldToView.data()) || !MatrixFinite(result.viewToWorld.data()) ||
        !MatrixFinite(result.viewToClip.data())) return result;
    result.inverseResidual = InverseResidual(result.worldToView.data(), result.viewToWorld.data());
    // cb12 rows 13-16 project forward Z, but the captured depth uses reversed Z.
    // Preserve the raw matrix; W-Z supplies the depth projection for this known
    // 2.5 perspective layout. Do not apply the conversion to arbitrary layouts.
    const auto& p = result.viewToClip;
    const bool forwardPerspective = std::abs(p[3]) < 1e-6f && std::abs(p[7]) < 1e-6f &&
        std::abs(p[15]) < 1e-6f && std::abs(p[11] - 1.0f) < 1e-6f && p[10] >= 1.0f && p[14] < 0;
    result.depthViewToClip = p;
    for (unsigned row = 0; row < 4; ++row)
        result.depthViewToClip[row * 4 + 2] = p[row * 4 + 3] - p[row * 4 + 2];
    result.usable = result.inverseResidual < 0.01 &&
        std::abs(result.worldToView[15] - 1.0f) < 0.001f &&
        std::abs(result.viewToWorld[15] - 1.0f) < 0.001f &&
        forwardPerspective && InvertProjection(result.depthViewToClip.data(), result.depthClipToView);
    return result;
}


// 2.5 SetStreamlineConstants: 7ee736..7ee773 converts the camera's
// int32 XYZ to float32 then scales by 2^-17; 7eebb6..7eebc6 copies it
// into public Constants.position. b1 row38 is read from the audited GPU draw.
static void VerifyCameraPosition(CaptureCamera& camera,const rg_camera_streamline& sl) {
    camera.positionCompared=true;camera.positionOriginVerified=true;
    camera.streamlinePoseError=0;camera.inversePositionError=0;
    bool finite=true;
    for(unsigned i=0;i<3;++i) {
        int32_t fixed=0;std::memcpy(&fixed,camera.gpu.camera_vs+152+i,4);
        camera.gpuOriginFixed[i]=fixed;camera.gpuOriginPosition[i]=float(fixed)*0x1p-17f;
        const double actual=sl.position[i];
        camera.positionErrors[i]=std::abs(actual-double(camera.gpuOriginPosition[i]));
        camera.inversePositionErrors[i]=std::abs(actual-double(camera.viewToWorld[12+i]));
        camera.inversePositionLegacyLimits[i]=64*std::numeric_limits<float>::epsilon()*std::max(1.0,std::abs(actual));
        camera.streamlinePoseError=std::max(camera.streamlinePoseError,camera.positionErrors[i]);
        camera.inversePositionError=std::max(camera.inversePositionError,camera.inversePositionErrors[i]);
        if(!std::isfinite(actual) || sl.position[i]!=camera.gpuOriginPosition[i])camera.positionOriginVerified=false;
        finite&=std::isfinite(actual);
    }
    if(!finite)camera.streamlinePoseError=camera.inversePositionError=std::numeric_limits<double>::quiet_NaN();
}

// Independent inputs: GPU-read VS b1, observed shared block, and the public
// Streamline constants actually submitted/evaluated for this host frame/view.
void VerifyCaptureCameras(CaptureCamera& native,CaptureCamera& post,uint32_t nw,uint32_t nh,uint32_t pw,uint32_t ph,void* evaluationList,const void* const* capturedResources,const rg_camera_depth& depthProof)
{
    const auto* host=g_host.load();
    native.width=nw;native.height=nh;post.width=pw;post.height=ph;native.postDlss=false;post.postDlss=true;
    native.gpuVerified=post.gpuVerified=false;native.streamlineVerified=post.streamlineVerified=false;
    native.depthLinkVerified=post.depthLinkVerified=false;post.outputProjection.fill(0);
    native.producerDepthLinkVerified=post.producerDepthLinkVerified=false;
    native.positionCompared=post.positionCompared=false;native.positionOriginVerified=post.positionOriginVerified=false;
    native.verificationStatus=post.verificationStatus="not_evaluated";
    native.gpuProjectionError=post.gpuProjectionError=std::numeric_limits<double>::quiet_NaN();
    native.streamlineProjectionError=post.streamlineProjectionError=std::numeric_limits<double>::quiet_NaN();
    native.streamlinePoseError=post.streamlinePoseError=std::numeric_limits<double>::quiet_NaN();
    native.inversePositionError=post.inversePositionError=std::numeric_limits<double>::quiet_NaN();
    if(!host || !host->camera_snapshot || !host->camera_streamline)return;
    rg_camera_evidence gpu{sizeof(gpu)};
    const auto read=host->camera_snapshot(native.observedFrame,&gpu);
    rg_camera_streamline sl{sizeof(sl)};sl.evaluation_result=INT32_MIN;
    if(capturedResources[0] && capturedResources[2])
        host->camera_streamline(native.observedFrame,native.observedView,evaluationList,capturedResources,&sl);
    native.gpu=post.gpu=gpu;native.streamline=post.streamline=sl;native.dlssDepth=post.dlssDepth=depthProof;
    const auto fail=[&](const char* reason){native.verificationStatus=post.verificationStatus=reason;};
    fail("audited_main_view_camera_draw_unavailable");
    if(read!=0 || gpu.status!=2)return;
    fail("camera_frame_view_or_viewport_mismatch");
    if(gpu.frame!=native.observedFrame || gpu.view!=native.observedView || post.observedFrame!=gpu.frame || post.observedView!=gpu.view ||
       gpu.viewport[0]!=0 || gpu.viewport[1]!=0 || gpu.viewport[2]!=float(nw) || gpu.viewport[3]!=float(nh) || gpu.viewport[4]!=0 || gpu.viewport[5]!=1)return;
    fail("shared_camera_changed_between_draw_and_image_copies");
    if(!native.available || !post.available || !native.stableDuringCopy || !post.stableDuringCopy ||
       std::memcmp(gpu.cb12,native.raw.data(),sizeof(gpu.cb12)) || std::memcmp(gpu.cb12,post.raw.data(),sizeof(gpu.cb12)))return;
    // Audited shader computes clip components as dot(b1[28+c],
    // world - fixed_point_origin(b1[38])/131072). No offset is fitted.
    std::array<double,3> origin{};
    for(unsigned i=0;i<3;++i)
    {
        int32_t fixed=0;
        std::memcpy(&fixed,gpu.camera_vs+152+i,4);
        origin[i]=double(fixed)/131072.0;
        native.gpuOriginFixed[i]=post.gpuOriginFixed[i]=fixed;
        native.gpuOriginPosition[i]=post.gpuOriginPosition[i]=float(fixed)*0x1p-17f;
    }
    std::array<double,16> matrix{};
    for(unsigned col=0;col<4;++col) {
        for(unsigned row=0;row<4;++row)matrix[row*4+col]=gpu.camera_vs[112+col*4+row];
        for(unsigned row=0;row<3;++row)matrix[12+col]-=origin[row]*matrix[row*4+col];
    }
    if(!std::all_of(matrix.begin(),matrix.end(),[](double x){return std::isfinite(x);})) {fail("nonfinite_gpu_camera");return;}
    native.gpuWorldToClip=post.gpuWorldToClip=matrix;
    double maxError=0;
    // Check the FULL transform, including depth, at deterministic view-space
    // probes. Arithmetic budget is derived from float precision/conditioning;
    // no nearest matrix, sign search, pixel-fitting or adjustable tolerance.
    for(double z:{1.0,10.0,100.0})for(double x:{-0.25,0.0,0.25})for(double y:{-0.25,0.25}) {
        const auto world=TransformRow(std::array<double,4>{x*z,y*z,z,1},native.viewToWorld);
        const auto actual=TransformRow(world,matrix);
        const auto expected=TransformRow(TransformRow(world,native.worldToView),native.depthViewToClip);
        for(unsigned c=0;c<4;++c) {
            double magnitude=1;
            for(unsigned r=0;r<4;++r)magnitude+=std::abs(world[r]*matrix[r*4+c]);
            const double error=std::abs(actual[c]-expected[c]);
            maxError=std::max(maxError,error);
            if(!std::isfinite(error) || error>128*std::numeric_limits<float>::epsilon()*magnitude) {
                native.gpuProjectionError=post.gpuProjectionError=maxError;fail("gpu_vs_projection_differs_from_shared_camera");return;
            }
        }
    }
    native.gpuProjectionError=post.gpuProjectionError=maxError;
    native.gpuVerified=post.gpuVerified=true;
    std::copy_n(gpu.viewport,6,native.viewport.begin());
    post.viewport={0,0,float(pw),float(ph),0,1};
    fail("gpu_camera_verified_streamline_missing_or_not_evaluated");
    if(sl.frame!=gpu.frame || sl.view!=gpu.view || !pw || !ph || !nw || !nh)return;
    if(sl.status!=1 || !sl.evaluation_verified || sl.evaluation_reason!=RG_SL_EVAL_VERIFIED || sl.evaluation_result!=0 ||
       sl.set_token_status!=RG_SL_TOKEN_VERIFIED || sl.evaluate_token_status!=RG_SL_TOKEN_VERIFIED ||
       sl.set_frame_index!=sl.evaluate_frame_index || sl.evaluation_attempts!=1 || !sl.evaluation_list_matches) {
        // sl::Result::eWarnOutOfVRAM in Streamline 2.14.1. The original warning
        // remains a non-eOk result and grants no post-upscaling certificate.
        if(sl.evaluation_reason==RG_SL_EVAL_ORIGINAL_FAILED && sl.evaluation_result==39) {
            fail("dlss_evaluation_warning_out_of_vram");return;
        }
        constexpr std::array reasons{
            "dlss_evaluation_not_observed", "dlss_evaluation_proof_inconsistent", "dlss_evaluation_multiple",
            "dlss_evaluation_constants_unavailable", "dlss_evaluation_viewport_unverified", "dlss_evaluation_viewport_mismatch",
            "dlss_set_token_unverified", "dlss_evaluate_token_unverified", "dlss_evaluation_frame_index_mismatch",
            "dlss_evaluation_tags_unavailable", "dlss_evaluation_original_failed", "dlss_evaluation_observation_changed",
            "dlss_evaluation_command_list_mismatch", "dlss_evaluation_not_completed", "dlss_evaluation_mutation_in_flight",
            "dlss_evaluation_mutation_conflict", "dlss_evaluation_mutated_during"};
        fail(sl.evaluation_reason<reasons.size()?reasons[sl.evaluation_reason]:"dlss_evaluation_reason_unknown");return;
    }
    fail("streamline_depth_or_orthographic_variant_unsupported");
    if(sl.depth_inverted!=1 || sl.orthographic!=0)return;
    fail("dlss_resource_identity_or_extent_mismatch");
    // Preserve the historical direct identity result (usually mask=5).
    // The depth may instead be the independently identified ModifyDepth output.
    if((sl.resource_match_mask&5)!=5)return;
    // Matrix proof is independent. Depth needs either exact identity or a
    // complete producer -> original-shader replay -> actual DLSS input proof.
    // A PS hash or the weapon range alone cannot authorize differences.
    const bool taggedDepthReady=
        depthProof.status==2 && depthProof.frame==gpu.frame && depthProof.source_matches &&
        depthProof.tag_accepted && depthProof.evaluation_linked && depthProof.state_proofs[2].status==2 && depthProof.state_proofs[2].submission_verified && depthProof.width==nw && depthProof.height==nh &&
        depthProof.compared_pixels==uint64_t(nw)*nh && !depthProof.invalid_pixels;
    const bool depthMatches=taggedDepthReady && (!depthProof.different_pixels || depthProof.correction_verified);
    const bool producerMatches=taggedDepthReady && depthProof.producer_chain_verified;
    fail("dlss_resource_extent_mismatch");
    for(unsigned i=0;i<3;++i) {
        const auto* extent=sl.resource_extent[i];
        const uint32_t width=i==2?pw:nw,height=i==2?ph:nh;
        if(extent[0]!=0 || extent[1]!=0 || ((extent[2] || extent[3]) && (extent[2]!=width || extent[3]!=height)))return;
    }
    if(!MatrixFinite(sl.projection) || !MatrixFinite(sl.inverse_projection) ||
       InverseResidual(sl.projection,sl.inverse_projection)>0.001 || !std::isfinite(sl.jitter[0]) || !std::isfinite(sl.jitter[1])) {
        fail("streamline_projection_invalid");return;
    }
    VerifyCameraPosition(native,sl);VerifyCameraPosition(post,sl);
    for(unsigned i=0;i<3;++i) {
        for(unsigned col=0;col<3;++col) {
            const float* axis=col==0?sl.right:col==1?sl.up:sl.forward;
            const double error=std::abs(double(axis[i])-native.worldToView[i*4+col]);
            if(!std::isfinite(error) || error>64*std::numeric_limits<float>::epsilon()) {fail("streamline_camera_axes_mismatch");return;}
        }

    }
    if(!native.positionOriginVerified || !post.positionOriginVerified){fail("streamline_camera_gpu_origin_mismatch");return;}
    // NVIDIA pixel-space jitter -> D3D clip-space shift. Verify every matrix
    // coefficient; an off-centre lens is retained in the observed SL matrix.
    std::array<double,16> jittered{};
    for(unsigned r=0;r<4;++r)for(unsigned c=0;c<4;++c) {
        double expected=sl.projection[r*4+c];
        if(c==0)expected+=2.0*sl.jitter[0]/nw*sl.projection[r*4+3];
        if(c==1)expected-=2.0*sl.jitter[1]/nh*sl.projection[r*4+3];
        jittered[r*4+c]=expected;
    }
    double projectionError=0;
    for(unsigned i=0;i<16;++i) {
        const double error=std::abs(jittered[i]-native.depthViewToClip[i]);
        projectionError=std::max(projectionError,error);
        if(!std::isfinite(error) || error>64*std::numeric_limits<float>::epsilon()*std::max(1.0,std::abs(jittered[i]))) {
            native.streamlineProjectionError=post.streamlineProjectionError=projectionError;fail("streamline_jitter_or_depth_projection_mismatch");return;
        }
    }
    native.streamlineProjectionError=post.streamlineProjectionError=projectionError;
    native.streamlineVerified=post.streamlineVerified=true;
    native.depthLinkVerified=post.depthLinkVerified=depthMatches;
    native.producerDepthLinkVerified=post.producerDepthLinkVerified=producerMatches;
    std::copy_n(sl.projection,16,post.outputProjection.begin());
    fail(post.depthLinkVerified?"gpu_camera_and_dlss_depth_verified; temporal_output_not_pixel_exact":
        post.producerDepthLinkVerified?"gpu_camera_and_dlss_producer_chain_verified; later_geometry_snapshot_unlinked; temporal_output_not_pixel_exact":
        "gpu_camera_and_dlss_matrices_verified; depth_correspondence_unverified; temporal_output_not_pixel_exact");
}

bool UnprojectCaptureDepth(const CaptureCamera& camera, double u, double v, double depth,
    std::array<double, 3>& world)
{
    if (!camera.usable || !std::isfinite(depth) || depth <= 0 || depth >= 1) return false;
    const auto view = TransformRow(std::array<double, 4>{2 * u - 1, 1 - 2 * v, depth, 1}, camera.depthClipToView);
    const auto point = TransformRow(view, camera.viewToWorld);
    if (!std::isfinite(point[3]) || std::abs(point[3]) < 1e-12) return false;
    for (unsigned i = 0; i < 3; ++i)
    {
        world[i] = point[i] / point[3];
        if (!std::isfinite(world[i])) return false;
    }
    return true;
}

bool ProjectCaptureWorld(const CaptureCamera& camera, const std::array<double, 3>& world,
    std::array<double, 3>& uvDepth, bool* behindCamera)
{
    if(behindCamera)*behindCamera=false;
    if (!camera.usable) return false;
    const auto view = TransformRow(std::array<double, 4>{world[0], world[1], world[2], 1}, camera.worldToView);
    const auto clip = camera.postDlss && camera.streamlineVerified ? TransformRow(view,camera.outputProjection) : TransformRow(view, camera.depthViewToClip);
    if (!std::ranges::all_of(clip,[](double n){return std::isfinite(n);})) return false;
    if (clip[3]<=1e-12) {
        if(behindCamera)*behindCamera=clip[3]<=0;
        return false;
    }
    uvDepth = {(clip[0] / clip[3] + 1) * 0.5, (1 - clip[1] / clip[3]) * 0.5, clip[2] / clip[3]};
    return std::all_of(uvDepth.begin(), uvDepth.end(), [](double value) { return std::isfinite(value); });
}

void InitializeRenderCollector(RED4ext::v1::PluginHandle handle, const RED4ext::v1::Logger& logger)
{
    g_handle = handle;
    g_logger = &logger;
    g_previousWrite = 0;
    g_lastCandidateCameraWrite=0;
    g_enabled = true;
    const int state = rg_host_when_ready(&OnHostReady, nullptr);
    if (state < 0)
    {
        logger.Error(handle, "Camera diagnostic unavailable: cannot connect to REDGraph. Install REDGraph.dll from the same CVDC package for game 2.5.");
    }
    else if (state == 0)
    {
        logger.Info(handle, "Camera diagnostic: waiting for REDGraph to load.");
    }
}

void SetRendererIdPrewarm(uint32_t modes)
{
    if (const auto* host = g_host.load()) host->renderer_id_prewarm_mode(modes);
}
void ClearRendererIdEntityKind()
{
    if (const auto* host=g_host.load()) {
        host->renderer_id_set_background_tag(nullptr);
        host->renderer_id_set_entity_kind(nullptr);
    }
}

void ShutdownRenderCollector()
{
    SetRendererIdPrewarm(0);
    ClearRendererIdEntityKind();
    CancelNpcInstanceCapture();
    UpdateNpcInstanceCapture();
    g_enabled = false;
    g_meshLinksReady = false;
    {
        std::lock_guard lock(g_meshLinksMutex);
        g_meshLinks.clear();
    }
    g_overlayReady = false;
    ClearDiagnosticOverlay();
    g_host = nullptr;
    g_cameraBlock = -1;
}

bool ReserveCaptureDiagnosticBytes(uint64_t frame,size_t bytes) {
    std::lock_guard lock(g_instanceMutex);
    if(g_instanceSelectedFrame!=frame || g_skinningBytes>SkinningCopyBudget || bytes>SkinningCopyBudget-g_skinningBytes) {
        MarkSkinningCopyFailure(g_instanceSelectedFrame!=frame?"diagnostic_frame_mismatch":"diagnostic_copy_budget");return false;
    }
    g_skinningBytes+=bytes;return true;
}
MeshProxySnapshot SnapshotMeshProxyLinks()
{
    MeshProxySnapshot snapshot;
    const auto* host = g_host.load();
    snapshot.available = g_enabled && g_meshLinksReady && host != nullptr;
    if (!snapshot.available)
    {
        return snapshot;
    }
    {
        std::lock_guard lock(g_meshLinksMutex);
        snapshot.created = g_meshCreated;
        snapshot.destroyed = g_meshDestroyed;
        snapshot.links.reserve(g_meshLinks.size());
        for (const auto& [proxy, link] : g_meshLinks)
        {
            snapshot.links.push_back(link);
        }
    }
    // Never call the host while holding our mutex: CREATED/DESTROYED can arrive under its own proxy lock.
    for (auto& link : snapshot.links)
    {
        rg_mesh_proxy_frame frame{};
        frame.struct_size = sizeof frame;
        link.live = host->mesh_proxy_frame(link.proxy, &frame) == 0;
        if (!link.live)
        {
            ++snapshot.frameQueryFailures;
            continue;
        }
        link.frame = frame.frame;
        link.collectedFrame = frame.collected_frame;
        link.collectedViews = frame.collected_views;
    }
    snapshot.trackingError = g_meshTrackingError;
    return snapshot;
}

void ClearDiagnosticOverlay()
{
    std::lock_guard lock(g_overlayMutex);
    g_overlayExpires = 0;
    g_overlayDirty = true;
}

void SetCaptureFeedback(bool seriesActive, std::string_view message)
{
    std::lock_guard lock(g_overlayMutex);
    g_feedbackSeries = seriesActive;
    g_feedbackSize = std::min(message.size(), g_feedbackText.size());
    std::copy_n(message.begin(), g_feedbackSize, g_feedbackText.begin());
    g_feedbackExpires = g_feedbackSize ? GetTickCount64() + 4000 : 0;
    g_overlayDirty = true;
}

void SetCaptureFeedbackVisible(bool visible)
{
    std::lock_guard lock(g_overlayMutex);
    if (g_feedbackVisible == visible) return;
    g_feedbackVisible = visible;
    g_overlayDirty = true;
}

void ShowDiagnosticOverlay(std::span<const DiagnosticOverlayRect> rectangles,
    RED4ext::v1::PluginHandle handle, const RED4ext::v1::Logger& logger)
{
    std::lock_guard lock(g_overlayMutex);
    g_overlayExpires = 0;
    const auto* host = g_host.load();
    if (!g_enabled || !g_overlayReady || host == nullptr)
    {
        logger.Error(handle, "Diagnostic overlay unavailable: REDGraph overlay registration failed.");
        return;
    }
    rg_patch_stats pipeline{};
    rg_lease_stats binding{};
    host->draw_companion_stats(g_overlayCompanion, &pipeline);
    host->lease_stats(g_overlayLease, &binding);
    if (pipeline.engine_psos == 0 || pipeline.clones == 0 || pipeline.state == RG_STATE_REFUSED ||
        binding.state == RG_STATE_REFUSED || !binding.ready)
    {
        logger.ErrorF(handle, "Diagnostic overlay unavailable: final-pass pipeline/binding is not ready "
            "(engine_psos=%u clones=%u clone_failed=%u last_hr=%08X lease_state=%u lease_ready=%u). "
            "Check REDGraph log; no fallback render target is used.", pipeline.engine_psos, pipeline.clones,
            pipeline.clone_failed, pipeline.last_hr, binding.state, binding.ready);
        return;
    }
    OverlayConstants data;
    unsigned clippedOrInvalid = 0, truncated = 0;
    for (const auto& entry : rectangles)
    {
        const auto& r = entry.rect;
        if (!std::all_of(r.begin(), r.end(), [](double value) { return std::isfinite(value); }) ||
            r[0] >= r[2] || r[1] >= r[3] || r[2] <= 0 || r[3] <= 0 || r[0] >= 1 || r[1] >= 1)
        {
            ++clippedOrInvalid;
            continue;
        }
        if (data.info[0] >= MaxDiagnosticOverlayRects)
        {
            ++truncated;
            continue;
        }
        const unsigned index = data.info[0]++;
        auto& rect = data.entries[index * 2];
        for (unsigned k = 0; k < 4; ++k)
        {
            rect[k] = static_cast<float>(std::clamp(r[k], 0.0, 1.0));
        }
        data.entries[index * 2 + 1] = entry.incomplete ? std::array<float, 4>{1, 1, 0, 1} : std::array<float, 4>{0, 1, 0, 1};
        if (index < 5)
        {
            logger.InfoF(handle, "Overlay rectangle: id=npc_%llu color=%s rect=[%.6g %.6g %.6g %.6g].",
                entry.npcId, entry.incomplete ? "yellow" : "green", r[0], r[1], r[2], r[3]);
        }
    }
    g_boundsConstants = data;
    g_overlayDirty = true;
    g_overlayAccepted = g_overlayRefused = 0;
    g_overlayReported = false;
    if (data.info[0] != 0)
    {
        g_overlayExpires = GetTickCount64() + 3000;
    }
    logger.InfoF(handle, "Diagnostic overlay snapshot: rectangles=%u supplied=%llu clipped_or_invalid=%u truncated=%u capacity=%llu "
        "duration_ms=3000 mapping=present_uv_unverified npc_filter=frustum. Keep camera and scene still for comparison.",
        data.info[0], static_cast<unsigned long long>(rectangles.size()), clippedOrInvalid, truncated,
        static_cast<unsigned long long>(MaxDiagnosticOverlayRects));
}

DiagnosticCamera LogCameraDiagnostics(RED4ext::v1::PluginHandle handle, const RED4ext::v1::Logger& logger)
{
    const rg_host* host = g_host.load();
    const int32_t block = g_cameraBlock.load();
    if (!g_enabled || host == nullptr || block < 0)
    {
        logger.Error(handle, "Camera diagnostic unavailable: REDGraph is missing, not ready or incompatible. Bounds diagnostic will still run.");
        return {};
    }

    // REDGraph copies the block under its own lock. This is the latest write, not a proven main-view snapshot.
    constexpr uint32_t cb12Bytes = 2512;
    std::array<float, cb12Bytes / sizeof(float)> data{};
    uint32_t bytes = 0;
    const uint64_t write = host->engine_block(static_cast<uint32_t>(block), data.data(), cb12Bytes, &bytes);
    if (write == 0 || bytes != cb12Bytes)
    {
        logger.ErrorF(handle, "Camera diagnostic unavailable: cb12 writes=%llu bytes=%u (expected 2512 for game 2.5).", write, bytes);
        return {};
    }

    // Candidate 2.5 layout from REDGraph docs/internals.md: zero-based float4 rows 1-4, 9-12, 13-16.
    const float* view = data.data() + 1 * 4;
    const float* inverse = data.data() + 9 * 4;
    const float* projection = data.data() + 13 * 4;
    if (!MatrixFinite(view) || !MatrixFinite(inverse) || !MatrixFinite(projection))
    {
        logger.Error(handle, "Camera diagnostic unavailable: candidate matrices contain non-finite values.");
        return {};
    }
    const double residual = InverseResidual(view, inverse);
    const bool affine = std::abs(view[15] - 1.0f) < 0.001f &&
        std::abs(inverse[15] - 1.0f) < 0.001f;
    const bool layoutConsistent = affine && residual < 0.01;
    logger.InfoF(handle, "Camera diagnostic: source=REDGraph_cb12 bytes=%u write=%llu changed_since_previous=%s "
        "layout_check=%s inverse_residual=%.6g main_view=unverified frame=unavailable viewport=unavailable npc_filter=frustum.",
        bytes, write, g_previousWrite == 0 ? "first_sample" : (write != g_previousWrite ? "yes" : "no"),
        layoutConsistent ? "consistent" : "failed", residual);
    logger.InfoF(handle, "  camera candidate_position_world=[%.6g %.6g %.6g] row_vectors=v*M; "
        "cb12_row0=[%.6g %.6g %.6g %.6g].", inverse[12], inverse[13], inverse[14],
        data[0], data[1], data[2], data[3]);
    LogMatrix(handle, logger, "world_to_view", view);
    LogMatrix(handle, logger, "view_to_world", inverse);
    LogMatrix(handle, logger, "view_to_clip", projection);
    g_previousWrite = write;
    DiagnosticCamera camera;
    std::copy_n(view, 16, camera.worldToView.begin());
    std::copy_n(projection, 16, camera.viewToClip.begin());
    camera.write = write;
    camera.usable = layoutConsistent;
    return camera;
}

// Diagnostic rigid placement only: skinning, additional render scale and main-view identity are unverified.
BoundsProjection ProjectReferenceBounds(const DiagnosticCamera& camera, const RED4ext::Box& box,
    const RED4ext::WorldTransform& transform)
{
    BoundsProjection result;
    if (!camera.usable)
    {
        return result;
    }
    const auto origin = transform.Position.AsVector3();
    const auto& q = transform.Orientation;
    const float magnitude = q.MagnitudeSquared();
    if (!std::isfinite(origin.X) || !std::isfinite(origin.Y) || !std::isfinite(origin.Z) ||
        !std::isfinite(magnitude) || std::abs(magnitude - 1.0f) > 0.01f)
    {
        result.reason = "invalid_component_transform";
        return result;
    }

    // Row vectors, Direct3D homogeneous clip volume: -w<=x,y<=w and 0<=z<=w.
    // A common outside plane proves separation; no common plane means only a potential intersection.
    unsigned commonOutside = 0x3f;
    bool crossesNearOrEye = false;
    const double infinity = std::numeric_limits<double>::infinity();
    std::array<double, 4> rect{infinity, infinity, -infinity, -infinity};
    for (unsigned corner = 0; corner < 8; ++corner)
    {
        const RED4ext::Vector4 local{(corner & 1) ? box.Max.X : box.Min.X,
            (corner & 2) ? box.Max.Y : box.Min.Y, (corner & 4) ? box.Max.Z : box.Min.Z, 0};
        const auto rotated = q.Transform(local);
        const std::array<double, 4> world{rotated.X + static_cast<double>(origin.X),
            rotated.Y + static_cast<double>(origin.Y), rotated.Z + static_cast<double>(origin.Z), 1};
        std::array<double, 4> view{}, clip{};
        for (unsigned column = 0; column < 4; ++column)
        {
            for (unsigned row = 0; row < 4; ++row)
            {
                view[column] += world[row] * camera.worldToView[row * 4 + column];
            }
        }
        for (unsigned column = 0; column < 4; ++column)
        {
            for (unsigned row = 0; row < 4; ++row)
            {
                clip[column] += view[row] * camera.viewToClip[row * 4 + column];
            }
        }
        if (!std::all_of(clip.begin(), clip.end(), [](double value) { return std::isfinite(value); }))
        {
            result.reason = "nonfinite_clip_coordinates";
            return result;
        }
        const auto [x, y, z, w] = clip;
        // Keep points close to a plane uncertain/intersecting rather than declaring separation.
        const double epsilon = 1e-5 * std::max(1.0, std::abs(w));
        const double expandedW=w*(1+camera.watchMargin);
        const std::array<double, 6> distances{expandedW + x, expandedW - x, expandedW + y, expandedW - y, z, w - z};
        unsigned outside = 0;
        for (unsigned plane = 0; plane < distances.size(); ++plane)
        {
            if (distances[plane] < -epsilon)
            {
                outside |= 1u << plane;
            }
        }
        commonOutside &= outside;
        if (w <= epsilon || z <= epsilon)
        {
            crossesNearOrEye = true;
            continue; // Never divide by w at/behind the eye or report an unclipped near-plane rectangle.
        }
        const double u = (x / w + 1) * 0.5;
        const double v = (1 - y / w) * 0.5;
        rect[0] = std::min(rect[0], u);
        rect[1] = std::min(rect[1], v);
        rect[2] = std::max(rect[2], u);
        rect[3] = std::max(rect[3], v);
    }
    if (!crossesNearOrEye)
    {
        result.screenRect = rect;
        result.hasScreenRect = true;
    }
    if (commonOutside != 0)
    {
        result.status = ProjectionStatus::Outside;
        result.reason = "common_clip_plane";
    }
    else if (crossesNearOrEye)
    {
        result.reason = "near_or_eye_plane_crossing";
    }
    else
    {
        result.status = ProjectionStatus::PotentiallyInFrame;
        result.reason = "no_separating_clip_plane";
    }
    return result;
}
}

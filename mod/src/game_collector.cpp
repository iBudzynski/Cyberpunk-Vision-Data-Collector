#include "game_collector.hpp"
#include "render_collector.hpp"
#include "instanced_crowd_catalog.hpp"
#include "prepared_body_catalog.hpp"
#include "../third_party/REDGraph/src/core/engine_250.hpp" // Shared executable identity; no host internals linked.

#include <RED4ext/Common.hpp>
#include <RED4ext/RTTITypes.hpp>
#include <RED4ext/Scripting/Natives/entEntity.hpp>
#include <RED4ext/Scripting/Natives/entMorphTargetSkinnedMeshComponent.hpp>
#include <RED4ext/Scripting/Natives/MorphTargetMesh.hpp>
#include <RED4ext/Scripting/Natives/entSkinnedMeshComponent.hpp>
#include <RED4ext/Scripting/Natives/Generated/ent/MeshComponent.hpp>
#include <RED4ext/Scripting/Natives/Generated/ent/AnimatedComponent.hpp>
#include <RED4ext/Scripting/Natives/Generated/ent/InstancedAnimationComponent.hpp>
#include <RED4ext/Scripting/Natives/Generated/ent/SkinningBinding.hpp>
#include <RED4ext/Scripting/Natives/Generated/ent/HardTransformBinding.hpp>
#include <RED4ext/Scripting/Natives/Generated/game/data/NPCType.hpp>
#include <RED4ext/Scripting/Natives/animAnimSet.hpp>
#include <RED4ext/Scripting/Natives/animRig.hpp>
#include <RED4ext/Scripting/CProperty.hpp>
#include <RED4ext/Scripting/Utils.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>
#include <stdexcept>
#include <tuple>
#include <malloc.h>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace
{
// Runtime 2.5: address-library hashes and ABI, not hardcoded executable offsets.
// Reference: psiberx/cp2077-codeware, src/Red/RuntimeScene.hpp and Addresses/Library.hpp.
constexpr uint32_t RegisterEntityHash = 2840271332;
constexpr uint32_t UnregisterEntityHash = 3878623943;
using RegistryFunction = void (*)(void* registry, RED4ext::ent::Entity* entity);
RegistryFunction g_originalRegister = nullptr;
RegistryFunction g_originalUnregister = nullptr;
void* g_registerTarget = nullptr;
void* g_unregisterTarget = nullptr;

// Weak references do not keep streamed-out entities alive. Pointer keys are never exported as IDs.
struct TrackedEntity
{
    uint64_t id;
    RED4ext::WeakHandle<RED4ext::ISerializable> entity;
    bool registered;
    uint64_t registrationGeneration = 1;
    uint32_t cachedKind = RG_ENTITY_KIND_UNKNOWN;
    uint64_t typeHash = 0, nativeTypeHash = 0;
    uint64_t registrationRevision = 1;
    bool cachedAttached = false, backgroundTagArmed = false;
};
struct LiveEntity
{
    uint64_t id;
    RED4ext::Handle<RED4ext::ISerializable> entity;
};
std::mutex g_registryMutex;
std::unordered_map<RED4ext::ent::Entity*, TrackedEntity> g_entities;
uint64_t g_nextId = 1;
std::atomic<bool> g_enabled = false;
std::atomic<bool> g_trackingError = false;
std::atomic<uint64_t> g_registerCalls = 0;
std::atomic<uint64_t> g_unregisterCalls = 0;
std::atomic<uint32_t> g_registryCallbacks = 0;
struct RegistryCallGuard {
    RegistryCallGuard() { ++g_registryCallbacks; }
    ~RegistryCallGuard() { --g_registryCallbacks; }
};
struct CrowdComponentPin {
    cvdc::NpcIdentity entity;
    RED4ext::Handle<RED4ext::ent::IComponent> mesh,source;
    uint64_t registrationRevision=0,meshHash=0;
};
std::unordered_map<const void*,CrowdComponentPin> g_crowdComponents; // g_registryMutex, released on game thread.

// The loader's resolver may return zero. Unlike UniversalRelocFunc, failure here must not terminate the game.
bool IsExecutableGameAddress(uintptr_t address)
{
    const auto base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    const auto dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    const auto nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    if (address < base || address - base >= nt->OptionalHeader.SizeOfImage)
    {
        return false;
    }
    MEMORY_BASIC_INFORMATION memory{};
    if (VirtualQuery(reinterpret_cast<void*>(address), &memory, sizeof(memory)) == 0 ||
        memory.State != MEM_COMMIT || (memory.Protect & PAGE_GUARD) != 0)
    {
        return false;
    }
    const DWORD access = memory.Protect & 0xFF;
    return access == PAGE_EXECUTE || access == PAGE_EXECUTE_READ ||
        access == PAGE_EXECUTE_READWRITE || access == PAGE_EXECUTE_WRITECOPY;
}

// Lifecycle hooks preserve the original calls and never log or inspect components on engine worker threads.
void OnRegisterEntity(void* registry, RED4ext::ent::Entity* entity)
{
    const RegistryCallGuard active;
    ++g_registerCalls;
    g_originalRegister(registry, entity);
    if (!g_enabled || entity == nullptr)
    {
        return;
    }
    try
    {
        std::lock_guard lock(g_registryMutex);
        if (!g_enabled || entity->ref.refCount == nullptr)
        {
            return;
        }
        const auto found = g_entities.find(entity);
        if (found == g_entities.end() || found->second.entity.refCount != entity->ref.refCount)
        {
            g_entities.insert_or_assign(entity, TrackedEntity{g_nextId++, entity->ref, true});
        }
        else
        {
            if (!found->second.registered) {
                ++found->second.registrationGeneration;
            }
            // Registration can precede script activation. Do not retain a
            // previous RTTI decision through another registration callback.
            found->second.cachedKind = RG_ENTITY_KIND_UNKNOWN;
            ++found->second.registrationRevision;
            found->second.typeHash = found->second.nativeTypeHash = 0;
            found->second.cachedAttached = found->second.backgroundTagArmed = false;
            found->second.registered = true;
        }
    }
    catch (...)
    {
        // Do not unwind a C++ allocation/locking failure through the game's callback.
        g_trackingError = true;
    }
}

void OnUnregisterEntity(void* registry, RED4ext::ent::Entity* entity)
{
    const RegistryCallGuard active;
    ++g_unregisterCalls;
    try
    {
        std::lock_guard lock(g_registryMutex);
        const auto found = g_entities.find(entity);
        if (found != g_entities.end())
        {
            // Detaching and reattaching the same live object must not change its diagnostic ID.
            found->second.registered = false;
            ++found->second.registrationGeneration;
            found->second.cachedKind = RG_ENTITY_KIND_UNKNOWN;
            ++found->second.registrationRevision;
            found->second.typeHash = found->second.nativeTypeHash = 0;
            found->second.cachedAttached = found->second.backgroundTagArmed = false;
        }
    }
    catch (...)
    {
        g_trackingError = true;
    }
    g_originalUnregister(registry, entity);
}

bool DerivesFrom(RED4ext::CClass* type, RED4ext::CName base)
{
    for (unsigned depth = 0; type != nullptr && depth < 64; ++depth, type = type->parent)
    {
        if (type->name == base)
        {
            return true;
        }
    }
    return false;
}

cvdc::RenderOwnerIdentity ObserveEntityType(RED4ext::ent::Entity* entity)
{
    cvdc::RenderOwnerIdentity result;
    auto* type = entity->GetType();
    auto* native = entity->GetNativeType();
    if (type) result.typeHash = type->name.hash;
    if (native) result.nativeTypeHash = native->name.hash;
    bool complete = false, player = false, puppet = false;
    const RED4ext::CName npcBase("NPCPuppet"), playerBase("PlayerPuppet"),
        puppetBase("gamePuppetBase"), scriptedPuppet("ScriptedPuppet"), nativePuppet("gamePuppet");
    for (unsigned depth=0; type && depth<64; ++depth,type=type->parent) {
        if (type->name==npcBase) { result.kind=RG_ENTITY_KIND_NPC; return result; }
        player |= type->name==playerBase;
        puppet |= type->name==puppetBase || type->name==nativePuppet || type->name==scriptedPuppet;
        if (!type->parent) { complete=true; break; }
    }
    // A native puppet without an observed NPC or player script class is
    // inconclusive. The 2.5 caches show both branches of ScriptedPuppet;
    // they do not justify promoting the entire native hierarchy to NPCs.
    puppet |= DerivesFrom(native,puppetBase) || DerivesFrom(native,nativePuppet);
    if (entity->status==RED4ext::EntityStatus::Attached && complete && result.typeHash && result.nativeTypeHash &&
        (player || !puppet)) result.kind=RG_ENTITY_KIND_NON_NPC;
    return result;
}

const char* NameText(RED4ext::CName name)
{
    const char* text = name.ToString();
    return text != nullptr && text[0] != '\0' ? text : "<unresolved>";
}

// These remain asset-local reference boxes, not bounds deformed by the current pose.
bool ValidReferenceBox(const RED4ext::Box& box)
{
    const float minimum[] = {box.Min.X, box.Min.Y, box.Min.Z};
    const float maximum[] = {box.Max.X, box.Max.Y, box.Max.Z};
    bool nonzero = false;
    for (unsigned axis = 0; axis < 3; ++axis)
    {
        if (!std::isfinite(minimum[axis]) || !std::isfinite(maximum[axis]) || minimum[axis] > maximum[axis])
        {
            return false;
        }
        nonzero |= minimum[axis] < maximum[axis];
    }
    return nonzero;
}

// Both diagnostics use the same lifecycle and array checks. This does not freeze engine component edits.
const char* AcquireComponents(RED4ext::ent::Entity* entity,
    std::vector<RED4ext::Handle<RED4ext::ent::IComponent>>& components, uint32_t& count,
    const cvdc::NpcIdentity* identity=nullptr)
{
    std::lock_guard lock(g_registryMutex);
    const auto tracked = g_entities.find(entity);
    count = entity->components.Size();
    if (tracked == g_entities.end() || !tracked->second.registered || entity->status != RED4ext::EntityStatus::Attached)
    {
        return "entity is no longer registered/attached";
    }
    if(identity && (tracked->second.id!=identity->id ||
        tracked->second.registrationGeneration!=identity->registrationGeneration ||
        tracked->second.entity.refCount!=identity->entity.refCount))
        return "entity registration generation changed";
    if (count > 4096 || count > entity->components.Capacity() || (count != 0 && entity->components.Data() == nullptr))
    {
        return "SDK component-array layout validation failed";
    }
    components.assign(entity->components.begin(), entity->components.end());
    return nullptr;
}

// Static resource snapshots. ReadProcessMemory reports invalid/unmapped spans
// without taking an access violation through a callback. It does not pin memory;
// the caller holds component/resource handles for the duration of these copies.
bool CopyReadable(const void* source, void* destination, size_t bytes)
{
    SIZE_T copied = 0;
    return bytes == 0 || (source && ReadProcessMemory(GetCurrentProcess(), source, destination, bytes, &copied) && copied == bytes);
}

// Read-only animation output observation. Contexts are pooled: resolve the
// component on EVERY callback and match an explicitly pinned, visible root.
// Layout source/provenance and validation limits: docs/mod-specification.md §39.
struct PoseOutput { const void* pose; const void* trajectory; };
using SampleFunction = void (*)(void*, void*, void*, PoseOutput*);
SampleFunction g_originalSample = nullptr;
void* g_sampleTarget = nullptr;
RED4ext::v1::PluginHandle g_poseHandle = nullptr;
const RED4ext::v1::Sdk* g_poseSdk = nullptr;
std::string g_poseHookStatus = "not_initialized";
struct ObservedRoot
{
    RED4ext::Handle<RED4ext::ISerializable> entity; // Keep session identity alive across preliminary/final frames.
    RED4ext::Handle<RED4ext::ent::IComponent> component;
    RED4ext::Handle<RED4ext::anim::Rig> rig;
    std::vector<uint64_t> boneNames;
    std::vector<int16_t> parents;
    cvdc::RootPoseSample sample;
    uint64_t registrationGeneration=0;
};
std::mutex g_poseMutex;
std::vector<ObservedRoot> g_roots;
struct ObservedRigSource { uint64_t npcId; RED4ext::Handle<RED4ext::ent::IComponent> component;RED4ext::Handle<RED4ext::anim::Rig> rig; uint64_t registrationGeneration; };
std::vector<ObservedRigSource> g_skinSources;
std::vector<cvdc::NpcIdentity> g_poseEntityPins; // Keep registered candidates alive even without an animated source.
cvdc::RootPoseCapture g_poseCapture;
std::atomic<bool> g_observingPose = false;
std::atomic<bool> g_retirePose = true;
std::atomic<bool> g_poseCopyFailed = false;
bool g_skinningAwaitUpdate = false; // Protected by g_poseMutex.
uint64_t g_poseSequence = 0;
thread_local unsigned g_sampleDepth = 0;
uint64_t PoseClock()
{
    LARGE_INTEGER value{}; QueryPerformanceCounter(&value); return static_cast<uint64_t>(value.QuadPart);
}
bool CopyPoseTransform(const RED4ext::QsTransform& value, cvdc::RigTransform& result)
{
    std::memcpy(result.translation.data(), &value.Translation, 16);
    std::memcpy(result.rotation.data(), &value.Rotation, 16);
    std::memcpy(result.scale.data(), &value.Scale, 16);
    for (const auto* field : {&result.translation, &result.rotation, &result.scale})
        for (const auto number : *field) if (!std::isfinite(number)) return false;
    double norm = 0; for (const auto v : result.rotation) norm += double(v)*v;
    return std::abs(norm - 1) <= 0.02;
}
uint32_t PoseEngineFrame()
{
    uint32_t frame = 0;
    CopyReadable(reinterpret_cast<const void*>(reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr)) + core::e250::RenderFrame), &frame, sizeof frame);
    return frame; // Concurrent engine counter observation, never treated as a consumption token.
}
// Only declared typed fields are copied. No pointer values or arbitrary memory
// dumps are exported. Counts/pointers and both typed arrays are reread for stability.
struct PoseDescriptor
{
    uint32_t rig = 0, fixed = 0, dynamic = 0, total = 0;
    const void* data = nullptr;
    bool operator==(const PoseDescriptor&) const = default;
};
struct PoseMetadata
{
    uint32_t rig = 0, fixed = 0, dynamic = 0;
    const void *names = nullptr, *parents = nullptr, *reference = nullptr;
    bool operator==(const PoseMetadata&) const = default;
};
template<class T> bool PoseField(const void* object, size_t offset, T& value)
{
    return object && CopyReadable(static_cast<const char*>(object)+offset, &value, sizeof value);
}
bool ReadPoseDescriptor(const void* object, PoseDescriptor& value)
{
    namespace layout = core::e250::animation_candidate;
    return PoseField(object,layout::RigCount,value.rig) && PoseField(object,layout::StaticExtra,value.fixed) &&
        PoseField(object,layout::DynamicExtra,value.dynamic) && PoseField(object,layout::BoneCount,value.total) &&
        PoseField(object,layout::Bones,value.data);
}
bool ReadPoseMetadata(const void* object, PoseMetadata& value)
{
    namespace layout = core::e250::animation_candidate;
    return PoseField(object,layout::MetaRigCount,value.rig) && PoseField(object,layout::MetaStaticExtra,value.fixed) &&
        PoseField(object,layout::MetaDynamicExtra,value.dynamic) && PoseField(object,layout::MetaNames,value.names) &&
        PoseField(object,layout::MetaParents,value.parents) && PoseField(object,layout::MetaReferenceLocal,value.reference);
}
constexpr size_t PoseBudget = 64ull*1024*1024;
constexpr uint32_t PoseEntryLimit = 32768; // Signed int16 parent domain, same limit as static rigs.
size_t OwnedPoseBytes()
{
    size_t bytes = 0;
    for (const auto& root : g_roots)
    {
        const auto& s = root.sample;
        bytes += (s.local.capacity()+s.runtimeReferenceLocal.capacity())*sizeof(cvdc::RigTransform) +
            s.runtimeNameHashes.capacity()*8+s.runtimeParents.capacity()*2+s.rigToPose.capacity()*4+
            root.boneNames.capacity()*8+root.parents.capacity()*2;
    }
    return bytes;
}
void MapPoseToRig(cvdc::RootPoseSample& sample, std::span<const uint64_t> names, std::span<const int16_t> parents)
{
    sample.rigToPose.clear();
    sample.mappingStatus = "runtime_metadata_unavailable";
    if (sample.metadataStatus != "available") return;
    sample.mappingStatus = "rig_count_or_parent_definition_mismatch";
    if (!sample.headerRigBones || sample.headerRigBones>names.size() || parents.size()!=names.size() ||
        sample.runtimeParents.size()!=sample.runtimeNameHashes.size() || sample.local.size()!=sample.runtimeNameHashes.size()) return;
    std::unordered_map<uint64_t,uint32_t> indices;
    for (uint32_t i=0;i<sample.runtimeNameHashes.size();++i)
        if (!sample.runtimeNameHashes[i] || !indices.emplace(sample.runtimeNameHashes[i],i).second)
        { sample.mappingStatus="empty_or_duplicate_runtime_name"; return; }
    std::vector<uint32_t> mapping; mapping.reserve(names.size());
    size_t available=0;
    std::unordered_map<uint64_t,bool> expected;
    for (const auto name : names)
    {
        const auto found=indices.find(name);
        if (!name || !expected.emplace(name,true).second)
        { sample.mappingStatus="rig_name_missing_or_ambiguous"; return; }
        // A missing rig bone stays unavailable. Auxiliary stack entries are
        // never promoted to body bones merely because their names match.
        const auto index=found==indices.end() ? UINT32_MAX : found->second;
        const bool present=index<sample.headerRigBones;
        mapping.push_back(present ? index : UINT32_MAX);
        if(present)++available;
    }
    if(available!=sample.headerRigBones){sample.mappingStatus="runtime_rig_bone_not_found_in_definition";return;}
    for (size_t i=0;i<mapping.size();++i)
    {
        const auto parent=parents[i];
        if(parent < -1 || parent>=static_cast<int>(mapping.size()))
        {sample.mappingStatus="invalid_rig_parent_index";return;}
        if(mapping[i]==UINT32_MAX)continue;
        // Local transforms require their real parent. Do not bridge omitted
        // ancestors or substitute a reference transform to complete the chain.
        if ((parent>=0 && mapping[parent]==UINT32_MAX) ||
            sample.runtimeParents[mapping[i]] != (parent<0 ? -1 : static_cast<int>(mapping[parent])))
        { sample.mappingStatus="runtime_parent_disagrees_with_rig"; return; }
        const auto& q=sample.local[mapping[i]];
        double norm=0;for(const auto v:q.rotation)norm+=double(v)*v;
        for(const auto* values:{&q.translation,&q.rotation,&q.scale})for(const auto v:*values)
            if(!std::isfinite(v)){sample.mappingStatus="mapped_transform_nonfinite";return;}
        if(std::abs(norm-1)>0.02){sample.mappingStatus="mapped_rotation_invalid";return;}
    }
    sample.rigToPose=std::move(mapping);
    sample.mappingStatus=available==names.size() ? "verified_names_and_parents; render_consumption_unverified" :
        "verified_partial_names_and_parents; missing_bones_unavailable; render_consumption_unverified";
}
void ObserveRootSample(void* context, const PoseOutput* output, uint64_t begin, uint32_t frameBefore)
{
    namespace layout = core::e250::animation_candidate;
    std::lock_guard lock(g_poseMutex);
    if (!g_observingPose) return;
    ++g_poseCapture.outerCalls;
    const void* runtime = nullptr; const void* component = nullptr;
    if (!PoseField(context,layout::ContextRuntime,runtime) || !runtime || !PoseField(runtime,layout::RuntimeComponent,component)) return;
    auto found = std::find_if(g_roots.begin(), g_roots.end(), [&](const auto& root) { return root.component.GetPtr() == component; });
    if (found == g_roots.end()) return;
    ++g_poseCapture.contextMatches;
    auto& root = *found;
    auto& sample = root.sample;
    const auto npcId=sample.npcId,componentId=sample.componentId,path=sample.rigPathHash,calls=sample.calls;
    sample={};sample.npcId=npcId;sample.componentId=componentId;sample.rigPathHash=path;sample.calls=calls+1;
    sample.sampleId = ++g_poseSequence; sample.qpcBegin = begin;
    sample.engineFrameBefore = frameBefore; sample.engineFrameAfter = PoseEngineFrame();
    sample.status = "unreadable_pose_header";
    PoseOutput copy{}; PoseDescriptor descriptor;
    if (!CopyReadable(output,&copy,sizeof copy) || !ReadPoseDescriptor(copy.pose,descriptor)) return;
    sample.headerRigBones=descriptor.rig;sample.headerStaticExtra=descriptor.fixed;
    sample.headerDynamicExtra=descriptor.dynamic;sample.poseBones=descriptor.total;
    if (!descriptor.data || !descriptor.total || descriptor.total>PoseEntryLimit || descriptor.rig>descriptor.total ||
        uint64_t(descriptor.rig)+descriptor.fixed+descriptor.dynamic!=descriptor.total)
    { sample.status="invalid_pose_partition_counts_or_entry_limit";return; }
    // Full stack plus temporary stability copies and name-map allocations share
    // the existing 64 MiB observation budget; never shorten the stack to fit.
    const auto required=size_t(descriptor.total)*512; // Includes temporary copies, vectors and hash-map nodes.
    if (OwnedPoseBytes()+required>PoseBudget) {sample.status="full_pose_snapshot_budget_exceeded";return;}
    std::vector<RED4ext::QsTransform> transforms(descriptor.total);
    if (!CopyReadable(descriptor.data,transforms.data(),transforms.size()*sizeof(transforms[0])))
    {sample.status="unreadable_full_pose_transforms";return;}
    bool validTransforms=true;
    sample.local.reserve(descriptor.total);
    for (const auto& value:transforms)
    {
        cvdc::RigTransform q;validTransforms=CopyPoseTransform(value,q)&&validTransforms;
        sample.local.push_back(q); // Preserve EVERY declared entry, including diagnostically invalid values.
    }
    sample.status=validTransforms ? "copied_full_graph_stack; render_consumption_unverified" : "copied_full_graph_stack_with_invalid_transforms";
    const void* metadata=nullptr;PoseMetadata meta;
    sample.metadataStatus="unreadable_runtime_metadata";
    if (PoseField(context,layout::ContextMetadata,metadata) && ReadPoseMetadata(metadata,meta))
    {
        sample.metadataRigBones=meta.rig;sample.metadataStaticExtra=meta.fixed;sample.metadataDynamicExtra=meta.dynamic;
        sample.metadataStatus="runtime_metadata_partition_mismatch";
        const auto total=uint64_t(meta.rig)+meta.fixed+meta.dynamic;
        const bool partitionsMatch=meta.rig==descriptor.rig && meta.fixed==descriptor.fixed && meta.dynamic==descriptor.dynamic;
        const auto metadataCount=static_cast<uint32_t>(total);
        if (total && total<=PoseEntryLimit && meta.names && meta.parents &&
            OwnedPoseBytes()+size_t(metadataCount)*512<=PoseBudget)
        {
            sample.runtimeNameHashes.resize(metadataCount);sample.runtimeParents.resize(metadataCount);
            if (!CopyReadable(meta.names,sample.runtimeNameHashes.data(),metadataCount*8ull) ||
                !CopyReadable(meta.parents,sample.runtimeParents.data(),metadataCount*2ull))
            {sample.runtimeNameHashes.clear();sample.runtimeParents.clear();sample.metadataStatus="unreadable_runtime_names_or_parents";}
            else
            {
                sample.metadataStatus=partitionsMatch ? "available" : "runtime_metadata_partition_mismatch";
                // Verify the entire runtime hierarchy, including auxiliary entries.
                std::vector<uint8_t> marks(metadataCount);
                for (size_t i=0;i<marks.size() && sample.metadataStatus=="available";++i)
                {
                    auto at=static_cast<int>(i);
                    while(at>=0 && !marks[at])
                    {
                        marks[at]=1;const auto parent=sample.runtimeParents[at];
                        if(parent < -1 || parent>=static_cast<int>(marks.size())){sample.metadataStatus="invalid_runtime_parent_index";break;}
                        at=parent;
                    }
                    if(sample.metadataStatus!="available")break;
                    if(at>=0 && marks[at]==1){sample.metadataStatus="cyclic_runtime_parent_hierarchy";break;}
                    at=static_cast<int>(i);while(at>=0 && marks[at]==1){marks[at]=2;at=sample.runtimeParents[at];}
                }
            }
            sample.referenceStatus="unreadable_runtime_reference_local";
            std::vector<RED4ext::QsTransform> reference(metadataCount);
            if(CopyReadable(meta.reference,reference.data(),reference.size()*sizeof(reference[0])))
            {
                bool valid=true;sample.runtimeReferenceLocal.reserve(reference.size());
                for(const auto& value:reference){cvdc::RigTransform q;valid=CopyPoseTransform(value,q)&&valid;sample.runtimeReferenceLocal.push_back(q);}
                sample.referenceStatus=valid ? "available" : "copied_with_invalid_transforms";
            }
            PoseMetadata after;const void* afterMetadata=nullptr;
            std::vector<uint64_t> namesAfter(metadataCount);std::vector<int16_t> parentsAfter(metadataCount);
            if (!PoseField(context,layout::ContextMetadata,afterMetadata) || afterMetadata!=metadata || !ReadPoseMetadata(metadata,after) || !(after==meta) ||
                !CopyReadable(meta.names,namesAfter.data(),metadataCount*8ull) || !CopyReadable(meta.parents,parentsAfter.data(),metadataCount*2ull) ||
                namesAfter!=sample.runtimeNameHashes || parentsAfter!=sample.runtimeParents)
            {sample.metadataStatus="runtime_metadata_changed_during_copy";sample.runtimeNameHashes.clear();sample.runtimeParents.clear();sample.runtimeReferenceLocal.clear();sample.referenceStatus="runtime_metadata_changed_during_copy";}
        }
    }
    // A changed buffer/context invalidates this sample rather than mixing two poses.
    PoseDescriptor after;const void *afterComponent=nullptr,*afterRuntime=nullptr;PoseOutput afterOutput{};
    if (!ReadPoseDescriptor(copy.pose,after) || !(after==descriptor) || !CopyReadable(output,&afterOutput,sizeof afterOutput) || afterOutput.pose!=copy.pose ||
        !PoseField(context,layout::ContextRuntime,afterRuntime) || afterRuntime!=runtime ||
        !PoseField(runtime,layout::RuntimeComponent,afterComponent) || afterComponent!=component)
    {sample.local.clear();sample.runtimeNameHashes.clear();sample.runtimeParents.clear();sample.runtimeReferenceLocal.clear();sample.mappingStatus="pose_or_context_changed";sample.status="pose_header_or_context_changed_during_copy";return;}
    MapPoseToRig(sample,root.boneNames,root.parents);
    RED4ext::QsTransform trajectory{};cvdc::RigTransform trajectoryCopy;
    if(copy.trajectory && CopyReadable(copy.trajectory,&trajectory,sizeof trajectory) && CopyPoseTransform(trajectory,trajectoryCopy))sample.trajectory=trajectoryCopy;
    RED4ext::WorldTransform world{},worldAfter{};
    const auto* placed=static_cast<const RED4ext::ent::AnimatedComponent*>(component);
    if(CopyReadable(&placed->worldTransform,&world,sizeof world) && CopyReadable(&placed->worldTransform,&worldAfter,sizeof worldAfter) &&
        std::memcmp(&world,&worldAfter,sizeof world)==0)
    {
        const auto p=world.Position.AsVector3();sample.worldPosition={p.X,p.Y,p.Z};
        std::memcpy(sample.worldRotation.data(),&world.Orientation,16);
        double norm=0;for(const auto v:sample.worldRotation)norm+=double(v)*v;
        sample.worldAvailable=std::isfinite(norm)&&std::abs(norm-1)<=0.02;
    }
    sample.qpcEnd=PoseClock();
}
void OnSample(void* node, void* context, void* argument, PoseOutput* output)
{
    const bool observe = g_observingPose.load(std::memory_order_relaxed) && g_sampleDepth == 0;
    const auto begin = observe ? PoseClock() : 0;
    const auto frame = observe ? PoseEngineFrame() : 0;
    ++g_sampleDepth;
    g_originalSample(node, context, argument, output);
    --g_sampleDepth;
    if (observe) try { ObserveRootSample(context, output, begin, frame); }
    catch (...) { g_poseCopyFailed = true; } // Never unwind our allocations/locks through an animation worker.
}

// Resolve identity through RTTI, then verify code bytes. A prologue scan alone
// has three matches in the local executable and cannot identify this method.
bool InstallPoseHook()
{
    if (g_sampleTarget) return true;
    g_poseHookStatus = "unsupported_executable_or_output_node";
    const auto base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base+dos->e_lfanew);
    if (nt->FileHeader.TimeDateStamp != core::e250::ImageTimestamp || nt->OptionalHeader.SizeOfImage != core::e250::ImageSize) return false;
    auto* rtti = RED4ext::CRTTISystem::Get();
    auto* type = rtti ? rtti->GetClass("animAnimNode_Output") : nullptr;
    if (!type || type->GetSize() != 0x60 || type->GetAlignment() > 16) return false;
    auto* memory = _aligned_malloc(type->GetSize(), 16);
    if (!memory) { g_poseHookStatus = "allocation_failed"; return false; }
    std::memset(memory, 0, type->GetSize());
    type->ConstructCls(memory);
    const auto vtable = *static_cast<uintptr_t*>(memory);
    type->DestructCls(memory); _aligned_free(memory);
    uintptr_t method = 0;
    if (vtable < base || vtable + (core::e250::animation_candidate::SampleSlot+1)*8 > base+core::e250::ImageSize ||
        !CopyReadable(reinterpret_cast<const void*>(vtable+core::e250::animation_candidate::SampleSlot*8), &method, sizeof method) || !IsExecutableGameAddress(method)) return false;
    uint8_t head[sizeof core::e250::animation_candidate::Head]{};
    if (!CopyReadable(reinterpret_cast<const void*>(method), head, sizeof head) || std::memcmp(head, core::e250::animation_candidate::Head, sizeof head))
    { g_poseHookStatus = "sample_prologue_mismatch_or_other_hook"; return false; }
    if (!g_poseSdk || !g_poseSdk->hooking->Attach(g_poseHandle, reinterpret_cast<void*>(method), reinterpret_cast<void*>(&OnSample), reinterpret_cast<void**>(&g_originalSample)))
    { g_poseHookStatus = "sample_hook_attach_failed"; return false; }
    g_sampleTarget = reinterpret_cast<void*>(method);
    g_poseHookStatus = "hook_installed; context_and_pose_layout_require_game_validation";
    g_poseSdk->logger->InfoF(g_poseHandle, "Root pose observer: RTTI Output Sample RVA=0x%llX; read-only, no render-consumption proof.", method-base);
    return true;
}
constexpr uint32_t MaxRigEntries = 32768; // Parent indices are signed int16, not an arbitrary NPC cap.
constexpr size_t StaticRigBudget = 64ull * 1024 * 1024;
struct ArrayHeader { const void* data; uint32_t capacity, size; };
static_assert(sizeof(ArrayHeader) == sizeof(RED4ext::DynArray<RED4ext::CName>));
template<class T>
std::string CopyRigArray(const void* address, std::vector<T>& values, size_t& budget, std::optional<uint32_t>* declared = nullptr)
{
    ArrayHeader header{};
    if (!CopyReadable(address, &header, sizeof(header))) return "unreadable_array_header";
    if (declared) *declared = header.size;
    if (header.size > MaxRigEntries || header.size > header.capacity || (header.size && !header.data))
        return "invalid_array_layout_or_entry_limit";
    const size_t bytes = size_t(header.size) * sizeof(T);
    if (bytes > budget) return "static_snapshot_budget_exceeded";
    values.resize(header.size);
    if (!CopyReadable(header.data, values.data(), bytes)) { values.clear(); return "unreadable_array_payload"; }
    ArrayHeader after{};
    if (!CopyReadable(address, &after, sizeof(after)) || std::memcmp(&header, &after, sizeof(header)) != 0)
    { values.clear(); return "array_changed_during_copy"; }
    budget -= bytes;
    return "available";
}
cvdc::RigName CopyRigName(RED4ext::CName name, size_t& budget)
{
    cvdc::RigName result{name.hash, {}};
    result.status = "empty_cname";
    if (!name.hash) return result;
    const char* text = name.ToString();
    result.status = "unresolved_cname";
    if (!text) return result;
    // Stop at a page boundary before the next bounded read; long/unresolved
    // names retain their CName hash instead of inventing a display name.
    char buffer[1024]; size_t used = 0;
    while (used < sizeof(buffer))
    {
        const size_t chunk = (std::min)(sizeof(buffer)-used, size_t(4096-(reinterpret_cast<uintptr_t>(text+used)&4095)));
        if (!CopyReadable(text+used, buffer+used, chunk)) { result.status = "unreadable_name"; return result; }
        if (const auto* end = static_cast<const char*>(std::memchr(buffer+used, 0, chunk)))
        {
            const size_t length = size_t(end-buffer);
            if (length > budget) result.status = "static_snapshot_budget_exceeded";
            else if (length && !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, buffer, static_cast<int>(length), nullptr, 0))
                result.status = "invalid_utf8";
            else { result.text.assign(buffer, length); budget -= length; result.status = "available"; }
            return result;
        }
        used += chunk;
    }
    result.status = "name_length_limit";
    return result;
}
bool PropertyMatches(RED4ext::CClass* type, const char* name, uint32_t offset, uint32_t size)
{
    // Resolve the SDK entry explicitly: an unavailable address must become a
    // missing-layout status, not UniversalRelocFunc's fatal resolver path.
    using GetProperty = RED4ext::CProperty* (*)(RED4ext::CClass*, RED4ext::CName);
    static const auto getProperty = []() -> GetProperty
    {
        using Resolve = uintptr_t (*)(uint32_t);
        const auto module = GetModuleHandleW(L"RED4ext.dll");
        const auto resolve = module ? reinterpret_cast<Resolve>(GetProcAddress(module, "RED4ext_ResolveAddress")) : nullptr;
        const auto address = resolve ? resolve(RED4ext::Detail::AddressHashes::CClass_GetProperty) : 0;
        return IsExecutableGameAddress(address) ? reinterpret_cast<GetProperty>(address) : nullptr;
    }();
    const auto* property = getProperty ? getProperty(type, name) : nullptr;
    return property && property->type && !property->flags.isScripted && !property->flags.inValueHolder &&
        property->valueOffset == offset && property->type->GetSize() == size;
}
std::string CopyRigNames(const void* source, std::vector<cvdc::RigName>& output, size_t& budget, std::optional<uint32_t>* count = nullptr)
{
    std::vector<RED4ext::CName> names;
    auto status = CopyRigArray(source, names, budget, count);
    if (status != "available") return status;
    for (const auto name : names)
    {
        output.push_back(CopyRigName(name, budget));
        if (name.hash && output.back().text.empty()) status = "partial_unresolved_names";
    }
    return status;
}
std::string CopyReferencePose(const void* source, size_t count, std::vector<cvdc::RigTransform>& output, size_t& budget)
{
    const size_t bytes = count * sizeof(RED4ext::QsTransform);
    if (bytes > budget) return "static_snapshot_budget_exceeded";
    std::vector<RED4ext::QsTransform> pose(count);
    if (!CopyReadable(source, pose.data(), bytes)) return "unreadable_reference_transforms";
    for (const auto& q : pose)
    {
        cvdc::RigTransform transform;
        std::memcpy(transform.translation.data(), &q.Translation, 16);
        std::memcpy(transform.rotation.data(), &q.Rotation, 16);
        std::memcpy(transform.scale.data(), &q.Scale, 16);
        for (const auto* fields : {&transform.translation, &transform.rotation, &transform.scale})
            for (float value : *fields)
                if (!std::isfinite(value)) { output.clear(); return "nonfinite_reference_transform"; }
        const auto& r = transform.rotation;
        const double norm = double(r[0])*r[0]+double(r[1])*r[1]+double(r[2])*r[2]+double(r[3])*r[3];
        if (std::abs(norm-1) > 0.02) { output.clear(); return "invalid_reference_quaternion"; }
        output.push_back(transform);
    }
    budget -= bytes;
    return "available";
}
cvdc::RigDefinition CopyRigDefinition(RED4ext::anim::Rig* rig, uint64_t path, size_t index, size_t& budget, bool full)
{
    cvdc::RigDefinition result;
    result.id = "rig_" + std::to_string(index+1);
    result.pathHash = path;
    result.boneStatus = result.parentStatus = result.localStatus = result.modelStatus =
        result.trackStatus = result.trackValueStatus = "runtime_rig_layout_unavailable_or_mismatch";
    auto* type = rig->GetType();
    if (!DerivesFrom(type, "animRig") ||
        !PropertyMatches(type, "boneNames", offsetof(RED4ext::anim::Rig, boneNames), 16) ||
        (full && (!PropertyMatches(type, "referencePoseMS", offsetof(RED4ext::anim::Rig, referencePoseMS), 16) ||
        !PropertyMatches(type, "trackNames", offsetof(RED4ext::anim::Rig, trackNames), 16) ||
        !PropertyMatches(type, "referenceTracks", offsetof(RED4ext::anim::Rig, referenceTracks), 16)))) return result;
    uint64_t hash = 0;
    if (CopyReadable(&rig->hash, &hash, sizeof(hash))) result.engineHash = hash;
    result.boneStatus = CopyRigNames(&rig->boneNames, result.boneNames, budget, &result.declaredBones);
    if (full)
    {
        result.trackStatus = CopyRigNames(&rig->trackNames, result.trackNames, budget);
        result.trackValueStatus = CopyRigArray(&rig->referenceTracks, result.referenceTracks, budget);
        for (float v : result.referenceTracks) if (!std::isfinite(v))
        { result.referenceTracks.clear(); result.trackValueStatus = "nonfinite_reference_track"; break; }
        if (result.trackValueStatus == "available" && result.referenceTracks.size() != result.trackNames.size())
        { result.referenceTracks.clear(); result.trackValueStatus = "track_count_mismatch"; }
    }
    const auto count = result.boneNames.size();
    result.parentStatus = result.localStatus = result.modelStatus = "bone_names_unavailable";
    if (!count) return result;
    int16_t* parents = nullptr; RED4ext::QsTransform* reference = nullptr;
    result.parentStatus = "unreadable_parent_indices";
    const size_t parentBytes = count*sizeof(int16_t);
    if (parentBytes > budget) result.parentStatus = "static_snapshot_budget_exceeded";
    else if (CopyReadable(&rig->parentIndices, &parents, sizeof(parents)))
    {
        result.parents.resize(count);
        if (CopyReadable(parents, result.parents.data(), parentBytes))
        {
            budget -= parentBytes;
            result.parentStatus = "available";
            // Validate arbitrary parent order and detect cycles without assuming parent<i.
            std::vector<uint8_t> marks(count, 0);
            for (size_t i = 0; i < count && result.parentStatus == "available"; ++i)
            {
                int current = static_cast<int>(i);
                while (current != -1 && marks[current] == 0)
                {
                    marks[current] = 1;
                    int next = result.parents[current];
                    if (next < -1 || next >= static_cast<int>(count)) { result.parentStatus = "invalid_parent_index"; break; }
                    current = next;
                }
                if (result.parentStatus != "available") break;
                if (current != -1 && marks[current] == 1) { result.parentStatus = "cyclic_parent_hierarchy"; break; }
                current = static_cast<int>(i);
                while (current != -1 && marks[current] == 1) { marks[current] = 2; current = result.parents[current]; }
            }
        }
        if (result.parentStatus != "available") result.parents.clear();
    }
    if (!full) return result;
    result.localStatus = CopyReadable(&rig->referencePoseLS, &reference, sizeof(reference))
        ? CopyReferencePose(reference, count, result.referenceLocal, budget) : "unreadable_reference_pointer";
    std::vector<RED4ext::QsTransform> model;
    result.modelStatus = CopyRigArray(&rig->referencePoseMS, model, budget);
    if (result.modelStatus == "available")
    {
        if (model.size() != count) result.modelStatus = "bone_count_mismatch";
        else
        {
            // Data is already owned; validate/copy without a second engine read or budget charge.
            size_t localBudget = model.size()*sizeof(RED4ext::QsTransform);
            result.modelStatus = CopyReferencePose(model.data(), count, result.referenceModel, localBudget);
        }
    }
    return result;
}
}

namespace cvdc
{
void BeginRootPoseObservation(std::span<const NpcIdentity> visible,std::span<const NpcIdentity> candidates,
    uint64_t preliminaryFrame,bool rawPose,bool skinning,size_t inputBytes)
{
    StopNpcSkinning(); // Stop callbacks before replacing the previous identity pins.
    g_observingPose = false;
    std::lock_guard lock(g_poseMutex);
    if(!g_retirePose || !g_roots.empty() || !g_skinSources.empty() || !g_poseEntityPins.empty())
        throw std::runtime_error("previous animation observation pins are still active");
    g_roots.clear(); g_skinSources.clear(); g_poseCapture = {}; g_poseSequence = 0;
    const auto pinned=skinning?candidates:visible;
    if(inputBytes>RG_SKINNING_CPU_BUDGET_BYTES || pinned.size()>(RG_SKINNING_CPU_BUDGET_BYTES-inputBytes)/sizeof(NpcIdentity))
        throw std::runtime_error("animation candidate pin budget exceeded");
    g_poseEntityPins.assign(pinned.begin(),pinned.end());
    g_retirePose = false;
    const uint64_t pinBytes=uint64_t(g_poseEntityPins.capacity())*sizeof(NpcIdentity);
    if(pinBytes>RG_SKINNING_CPU_BUDGET_BYTES-inputBytes)
        throw std::runtime_error("animation candidate pin allocation exceeds the CPU budget");
    g_poseCopyFailed = false;
    g_skinningAwaitUpdate = false;
    g_poseCapture.preliminaryFrame = preliminaryFrame;
    LARGE_INTEGER frequency{}; QueryPerformanceFrequency(&frequency);
    g_poseCapture.qpcFrequency = frequency.QuadPart;
    // Pin every loaded animated source of the skinning candidates, including
    // candidates without preliminary mask pixels and their face rigs.
    // The host joins by the component that ACTUALLY dispatches runtime bindings.
    if (skinning)
    {
        std::vector<SkinningSourceRegistration> registrations;
        const auto sourcesBudget=RG_SKINNING_CPU_BUDGET_BYTES-inputBytes-pinBytes;
        constexpr size_t sourceBytes=sizeof(SkinningSourceRegistration)+sizeof(ObservedRigSource)+sizeof(uint32_t);
        constexpr size_t watchSourceBytes=sizeof(rg_skinning_source)+sizeof(SkinningSourceRejection);
        constexpr size_t componentScratch=4096*sizeof(RED4ext::Handle<RED4ext::ent::IComponent>);
        const size_t watchFixedBytes=candidates.size()*(sizeof(void*)+sizeof(uint64_t))+visible.size()*sizeof(uint64_t);
        const auto reservedScratch=std::max(componentScratch,watchFixedBytes);
        if(reservedScratch>sourcesBudget)throw std::runtime_error("animation source scratch budget exceeded");
        const auto sourceRegistrationBudget=sourcesBudget-reservedScratch;
        for(const auto& npc:candidates) {
            std::vector<RED4ext::Handle<RED4ext::ent::IComponent>> components;uint32_t count=0;
            auto* entity=static_cast<RED4ext::ent::Entity*>(npc.entity.GetPtr());
            if(AcquireComponents(entity,components,count,&npc))continue;
            for(const auto& handle:components) {
                if(!handle || handle->owner!=entity || !handle->isEnabled || !DerivesFrom(handle->GetType(),"entAnimatedComponent"))continue;
                auto* component=static_cast<RED4ext::ent::AnimatedComponent*>(handle.GetPtr());
                if(!PropertyMatches(component->GetType(),"rig",offsetof(RED4ext::ent::AnimatedComponent,rig),sizeof(component->rig)) ||
                   !component->rig.IsLoaded())continue;
                auto rig=component->rig.Get();if(!rig)continue;
                if(registrations.size()>=sourceRegistrationBudget/(sourceBytes+watchSourceBytes))
                    throw std::runtime_error("animation source pin budget exceeded; no candidates silently dropped");
                registrations.push_back({component,rig.GetPtr(),static_cast<uint64_t>(component->id.unk00),component->rig.path.hash,npc.id});
                g_skinSources.push_back({npc.id,handle,std::move(rig),npc.registrationGeneration});
                if(uint64_t(registrations.capacity())*sizeof(SkinningSourceRegistration)+uint64_t(g_skinSources.capacity())*sizeof(ObservedRigSource)+
                    uint64_t(registrations.size())*(sizeof(uint32_t)+watchSourceBytes)>sourceRegistrationBudget)
                    throw std::runtime_error("animation source pin allocation exceeds the CPU budget");
            }
        }
        // Opening the watch after pinning avoids accumulating unbound updates
        // while walking the larger candidate set on the game thread.
        std::vector<uint32_t> registrationResults(registrations.size());
        const uint64_t registrationBytes=uint64_t(registrations.capacity())*sizeof(SkinningSourceRegistration)+
            uint64_t(g_skinSources.capacity())*sizeof(ObservedRigSource)+uint64_t(registrationResults.capacity())*sizeof(uint32_t);
        if(registrationBytes>sourcesBudget)
            throw std::runtime_error("animation source registration allocation exceeds the CPU budget");
        const int skinResult=WatchNpcSkinning(candidates,visible,preliminaryFrame,registrations,registrationResults,
            static_cast<size_t>(sourcesBudget-registrationBytes));
        if(skinResult==0) {
            size_t accepted=0;
            for(size_t i=0;i<registrationResults.size();++i)if(registrationResults[i]==RG_SKIN_REG_ACCEPTED) {
                if(accepted!=i)g_skinSources[accepted]=std::move(g_skinSources[i]);
                ++accepted;
            }
            g_skinSources.resize(accepted);
        }
        g_skinningAwaitUpdate = skinResult==0 && !candidates.empty();
    }
    if (!rawPose) { g_poseCapture.status = "raw_graph_disabled"; return; }
    if (visible.empty()) { g_poseCapture.status = "no_preliminary_visible_NPCs"; return; }
    if (!InstallPoseHook()) { g_poseCapture.status = g_poseHookStatus; return; }
    size_t budget = StaticRigBudget;
    for (const auto& npc : visible)
    {
        if(npc.datasetKind==NpcDatasetKind::Mechanical)continue;
        std::vector<RED4ext::Handle<RED4ext::ent::IComponent>> components; uint32_t count = 0;
        auto* entity = static_cast<RED4ext::ent::Entity*>(npc.entity.GetPtr());
        if (AcquireComponents(entity, components, count,&npc)) continue;
        std::vector<RED4ext::Handle<RED4ext::ent::IComponent>> roots;
        for (const auto& component : components)
            if (component && component->owner == entity && component->isEnabled && component->name == RED4ext::CName("root") &&
                DerivesFrom(component->GetType(), "entAnimatedComponent")) roots.push_back(component);
        if (roots.size() != 1) continue; // Ambiguous or absent roots are not guessed.
        auto* component = static_cast<RED4ext::ent::AnimatedComponent*>(roots[0].GetPtr());
        if (!PropertyMatches(component->GetType(), "rig", offsetof(RED4ext::ent::AnimatedComponent, rig), sizeof(component->rig)) ||
            !component->rig.IsLoaded()) continue;
        auto rig = component->rig.Get();
        if (!rig || !PropertyMatches(rig->GetType(), "boneNames", offsetof(RED4ext::anim::Rig, boneNames), 16)) continue;
        std::vector<RED4ext::CName> bones;
        const auto boneStatus = CopyRigArray(&rig->boneNames, bones, budget);
        if (boneStatus == "static_snapshot_budget_exceeded")
        { g_roots.clear(); g_poseCapture.status = "root_pose_snapshot_budget_exceeded"; return; }
        if (boneStatus != "available" || bones.empty()) continue;
        const auto reserve = bones.size()*sizeof(RigTransform);
        if (reserve > budget) { g_roots.clear(); g_poseCapture.status = "root_pose_snapshot_budget_exceeded"; return; }
        budget -= reserve;
        ObservedRoot root; root.entity = npc.entity; root.component = roots[0]; root.rig = std::move(rig);
        root.registrationGeneration=npc.registrationGeneration;
        root.boneNames.reserve(bones.size());for(const auto name:bones)root.boneNames.push_back(name.hash);
        root.parents.resize(bones.size());
        if(!CopyReadable(root.rig->parentIndices,root.parents.data(),root.parents.size()*sizeof(int16_t)))root.parents.clear();
        root.sample.npcId = npc.id; root.sample.componentId = static_cast<uint64_t>(component->id.unk00);
        root.sample.rigPathHash = component->rig.path.hash;
        g_roots.push_back(std::move(root));
    }
    g_poseCapture.status = g_roots.empty() ? "no_supported_preliminary_visible_root" : "observing_root_graph_outputs";
    g_observingPose = !g_roots.empty();
}
bool RootPoseObservationReady()
{
    std::lock_guard lock(g_poseMutex);
    // Failure to attach or absent roots must not prevent an otherwise valid image capture.
    return !g_skinningAwaitUpdate && (!g_observingPose ||
        std::all_of(g_roots.begin(),g_roots.end(),[](const auto& root){return root.sample.calls!=0;}));
}
bool RootPoseObservationRetired()
{
    std::lock_guard lock(g_poseMutex);
    return g_retirePose && g_roots.empty() && g_skinSources.empty() && g_poseEntityPins.empty();
}
RootPoseCapture SnapshotRootPoses()
{
    std::lock_guard lock(g_poseMutex);
    auto result = g_poseCapture;
    if (g_poseCopyFailed) result.status = "animation_sample_copy_exception; samples_not_validated";
    result.cutoffQpc = PoseClock();
    for (const auto& root : g_roots)
    {
        result.samples.push_back(root.sample);
        if (g_poseCopyFailed) { result.samples.back().local.clear(); result.samples.back().trajectory.reset(); result.samples.back().rigToPose.clear(); result.samples.back().mappingStatus = "animation_sample_copy_exception"; result.samples.back().status = "animation_sample_copy_exception"; }
    }
    g_observingPose = false; // Keep identity pins for the final rig join, but stop copying animation outputs.
    return result;
}
void EndRootPoseObservation() { StopNpcSkinning(); g_observingPose = false; g_retirePose = true; }
void UpdateRootPoseObservation()
{
    std::lock_guard lock(g_poseMutex);
    g_skinningAwaitUpdate = false;
    if (g_retirePose && SkinningPinsCanRetire()) {
        g_roots.clear(); decltype(g_skinSources){}.swap(g_skinSources);
        decltype(g_poseEntityPins){}.swap(g_poseEntityPins); g_poseCapture = {};
    }
}
NpcRigCapture CollectNpcRigDefinitions(std::span<const NpcIdentity> visible,std::span<const SkinningRigLink> links, bool full)
{
    NpcRigCapture snapshot;
    size_t budget = StaticRigBudget;
    std::unordered_map<const RED4ext::anim::Rig*, std::string> definitions;
    // Resource handles are released on this game-thread call, never by the disk worker.
    std::vector<RED4ext::Handle<RED4ext::anim::Rig>> pins;
    for (const auto& npc : visible)
    {
        NpcRigInventory inventory; inventory.npcId = npc.id;
        std::vector<RED4ext::Handle<RED4ext::ent::IComponent>> components; uint32_t count = 0;
        auto* entity = static_cast<RED4ext::ent::Entity*>(npc.entity.GetPtr());
        if (const auto* error = AcquireComponents(entity, components, count,&npc)) inventory.status = error;
        else
        {
            inventory.status = "available";
            inventory.declaredComponents = count;
            for (uint32_t i = 0; i < components.size(); ++i)
            {
                RigComponent entry; entry.index = i;
                if (!components[i]) { entry.rigStatus = "null_component_handle"; inventory.components.push_back(std::move(entry)); continue; }
                auto* component = components[i].GetPtr(); auto* type = component->GetType();
                entry.id = static_cast<uint64_t>(component->id.unk00);
                entry.name = CopyRigName(component->name, budget);
                if (type) entry.type = CopyRigName(type->name, budget);
                entry.enabled = component->isEnabled;
                entry.kind = "other"; entry.rigStatus = "no_supported_direct_rig_field";
                if (component->owner != entity) entry.rigStatus = "component_owner_mismatch";
                else if (DerivesFrom(type, "entAnimatedComponent"))
                {
                    entry.kind = "animated";
                    entry.rigStatus = "runtime_component_layout_unavailable_or_mismatch";
                    if (PropertyMatches(type, "rig", offsetof(RED4ext::ent::AnimatedComponent, rig), sizeof(RED4ext::Ref<RED4ext::anim::Rig>)))
                    {
                        const auto resource = static_cast<RED4ext::ent::AnimatedComponent*>(component)->rig;
                        entry.rigPathHash = resource.path.hash;
                        entry.rigStatus = resource.IsFailed() ? "rig_load_failed" : "rig_not_loaded";
                        if (resource.IsLoaded())
                        {
                            auto rig = resource.Get();
                            if (!rig) entry.rigStatus = "loaded_token_has_no_resource";
                            else
                            {
                                {
                                    std::lock_guard lock(g_poseMutex);
                                    entry.poseBindingMatches = std::any_of(g_roots.begin(), g_roots.end(), [&](const auto& observed) {
                                        return observed.sample.npcId == npc.id && observed.registrationGeneration==npc.registrationGeneration && observed.component.GetPtr() == component && observed.rig.GetPtr() == rig.GetPtr();
                                    });
                                }
                                {
                                    std::lock_guard lock(g_poseMutex);
                                    entry.skinSourcePinned=std::any_of(g_skinSources.begin(),g_skinSources.end(),[&](const auto& observed) {
                                        return observed.npcId==npc.id && observed.registrationGeneration==npc.registrationGeneration && observed.component.GetPtr()==component && observed.rig.GetPtr()==rig.GetPtr();
                                    });
                                }
                                const auto found = definitions.find(rig.GetPtr());
                                if (found == definitions.end())
                                {
                                    auto definition = CopyRigDefinition(rig.GetPtr(), entry.rigPathHash, snapshot.definitions.size(), budget, full);
                                    entry.rigId = definition.id;
                                    snapshot.definitions.push_back(std::move(definition));
                                    definitions.emplace(rig.GetPtr(), entry.rigId); pins.push_back(std::move(rig));
                                }
                                else entry.rigId = found->second;
                                entry.rigStatus = "direct_loaded_resource; definition_field_statuses_apply";
                            }
                        }
                    }
                }
                else if (DerivesFrom(type, "entISkinTargetComponent"))
                { entry.kind = "skin_target"; entry.rigStatus = "skin_binding_not_resolved; no_rig_inferred"; }
                inventory.components.push_back(std::move(entry));
            }
        }
        for(auto& component:inventory.components)if(component.kind=="skin_target") {
            const SkinningRigLink* link=nullptr;bool conflict=false;
            for(const auto& observed:links)if(observed.npcId==npc.id && observed.componentId==component.id && observed.pinned) {
                if(link && (link->sourceComponentId!=observed.sourceComponentId || link->rigPathHash!=observed.rigPathHash))conflict=true;
                link=&observed;
            }
            if(conflict) {component.rigStatus="conflicting_runtime_skin_sources";continue;}
            if(!link) {component.rigStatus="no_observed_runtime_skin_source";continue;}
            const auto source=std::find_if(inventory.components.begin(),inventory.components.end(),[&](const auto& c) {
                return c.id==link->sourceComponentId && c.kind=="animated" && c.skinSourcePinned && c.rigPathHash==link->rigPathHash;
            });
            if(source==inventory.components.end() || source->rigId.empty()) {component.rigStatus="runtime_source_rig_changed_or_unavailable";continue;}
            component.skinSourceComponentId=source->id;component.skinSourcePinned=true;
            component.rigId=source->rigId;component.rigPathHash=source->rigPathHash;
            component.rigStatus="actual_runtime_source_component_and_pinned_rig_verified";
        }
        snapshot.npcs.push_back(std::move(inventory));
    }
    // Resolve copied hashes after sampling, on the game thread. Never call
    // CName::ToString from an animation worker or the disk writer.
    {
        std::lock_guard lock(g_poseMutex);
        std::unordered_set<uint64_t> names;
        for(const auto& root:g_roots)
        {
            if(std::none_of(visible.begin(),visible.end(),[&](const auto& npc){return npc.id==root.sample.npcId;}))continue;
            for(const auto hash:root.sample.runtimeNameHashes)if(names.insert(hash).second)
                snapshot.poseNames.push_back(CopyRigName(RED4ext::CName(hash),budget));
        }
    }
    snapshot.status = "completed";
    return snapshot;
}
// Hook installation and rollback
size_t RenderOwnerInventory::Bytes() const noexcept
{
    size_t bytes=owners.capacity()*sizeof(RenderOwnerIdentity)+types.capacity()*sizeof(RenderOwnerType)+
        crowdComponents.capacity()*sizeof(InstancedCrowdOwner)+crowdPinnedBytes;
    for (const auto& type:types) {
        bytes+=type.ancestry.capacity()*sizeof(RigName);
        for (const auto& name:type.ancestry) bytes+=name.text.capacity()+name.status.capacity();
    }
    return bytes;
}

void ClearBackgroundObservation()
{
    decltype(g_crowdComponents) previous;
    {
        std::lock_guard lock(g_registryMutex);
        previous.swap(g_crowdComponents);
    }
    // Strong handles retire outside the registry lock and only on the game thread.
}

static bool CollectExcludedBodies(RenderOwnerInventory& inventory,size_t budget)
{
    struct Candidate {NpcIdentity entity;uint64_t revision=0,typeHash=0;};
    std::vector<Candidate> candidates;
    {
        std::lock_guard lock(g_registryMutex);
        const auto eligible=std::ranges::count_if(g_entities,[&](const auto& entry) {
            const auto& row=entry.second;
            return row.registered && row.cachedAttached && row.cachedKind==RG_ENTITY_KIND_NON_NPC &&
                prepared_body::EligibleOwnerType(row.typeHash) && !row.entity.Expired();
        });
        if (static_cast<uint64_t>(eligible)>budget/sizeof(Candidate)) return false;
        candidates.reserve(static_cast<size_t>(eligible));
        if(candidates.capacity()>budget/sizeof(Candidate))return false;
        for (auto& [entity,row]:g_entities) {
            if (!row.registered || !row.cachedAttached || row.cachedKind!=RG_ENTITY_KIND_NON_NPC ||
                !prepared_body::EligibleOwnerType(row.typeHash)) continue;
            const auto prior=std::lower_bound(inventory.owners.begin(),inventory.owners.end(),row.id,
                [](const auto& owner,uint64_t id){return owner.id<id;});
            if (prior==inventory.owners.end() || prior->id!=row.id || prior->kind!=RG_ENTITY_KIND_NON_NPC ||
                prior->registrationGeneration!=row.registrationGeneration || prior->typeHash!=row.typeHash) continue;
            auto live=row.entity.Lock();
            if (live) candidates.push_back({{row.id,std::move(live),row.registrationGeneration},row.registrationRevision,row.typeHash});
        }
    }
    budget-=candidates.capacity()*sizeof(Candidate);
    constexpr size_t componentScratch=4096*sizeof(RED4ext::Handle<RED4ext::ent::IComponent>);
    constexpr size_t pinCharge=sizeof(CrowdComponentPin)+128;
    if(componentScratch>budget)return false;
    budget-=componentScratch;
    decltype(g_crowdComponents) pins;
    for (const auto& candidate:candidates) {
        auto* entity=static_cast<RED4ext::ent::Entity*>(candidate.entity.entity.GetPtr());
        uint64_t templateHash=0;
        const bool templateObserved=CopyReadable(&entity->templatePath.hash,&templateHash,sizeof(templateHash));
        const bool knownCorpseTemplate=templateObserved && prepared_body::ContainsTemplate(templateHash);
        const bool prepared=candidate.typeHash==prepared_body::LootBodyType || knownCorpseTemplate;
        auto& candidatesCount=prepared?inventory.preparedBodyEntityCandidates:inventory.crowdEntityCandidates;
        auto& unavailableCount=prepared?inventory.preparedBodyEntitiesUnavailable:inventory.crowdEntitiesUnavailable;
        ++candidatesCount;
        // The script class can own ordinary loot. Demand a positively audited
        // corpse template before evaluating its live component inventory.
        if (prepared && !knownCorpseTemplate) {++unavailableCount;continue;}
        std::vector<RED4ext::Handle<RED4ext::ent::IComponent>> components;
        uint32_t declared=0;
        const auto* type=entity->GetType();
        if(!type || type->name.hash!=candidate.typeHash || AcquireComponents(entity,components,declared,&candidate.entity)) {
            ++unavailableCount;
            continue;
        }
        if(prepared) {
            uint64_t currentTemplate=0;
            if(!CopyReadable(&entity->templatePath.hash,&currentTemplate,sizeof(currentTemplate)) || currentTemplate!=templateHash) {
                ++unavailableCount;continue;
            }
        }
        for (const auto& meshHandle:components) {
            if(!meshHandle || meshHandle->owner!=entity || !meshHandle->isEnabled ||
                !DerivesFrom(meshHandle->GetType(),RED4ext::CName("entSkinnedMeshComponent"))) continue;
            auto* mesh=static_cast<RED4ext::ent::SkinnedMeshComponent*>(meshHandle.GetPtr());
            const auto meshHash=mesh->mesh.path.hash;
            if (!meshHash || !(prepared?prepared_body::ContainsMesh(templateHash,meshHash):instanced_crowd::ContainsMesh(meshHash)))continue;
            ++(prepared?inventory.preparedBodyCatalogMeshCandidates:inventory.crowdCatalogMeshCandidates);
            if (!mesh->meshHandle ||
                !PropertyMatches(mesh->GetType(),"mesh",offsetof(RED4ext::ent::SkinnedMeshComponent,mesh),sizeof(mesh->mesh)) ||
                !PropertyMatches(mesh->GetType(),"skinning",offsetof(RED4ext::ent::ISkinTargetComponent,skinning),sizeof(mesh->skinning)) ||
                !PropertyMatches(mesh->GetType(),"parentTransform",offsetof(RED4ext::ent::IPlacedComponent,parentTransform),sizeof(mesh->parentTransform)) ||
                !mesh->skinning || !mesh->parentTransform ||
                !DerivesFrom(mesh->skinning->GetType(),RED4ext::CName("entSkinningBinding")) ||
                !DerivesFrom(mesh->parentTransform->GetType(),RED4ext::CName("entHardTransformBinding")))continue;
            auto* parent=static_cast<RED4ext::ent::HardTransformBinding*>(mesh->parentTransform.GetPtr());
            const auto binding=mesh->skinning->bindName;
            if(!binding.hash || !mesh->skinning->enabled || !parent->enabled || parent->bindName!=binding)continue;
            // This establishes the authored geometry group only. It is not a
            // substitute for runtime skinning/pose binding certification.
            const RED4ext::Handle<RED4ext::ent::IComponent>* sourceHandle=nullptr;
            for(const auto& component:components) {
                if(!component || component->owner!=entity || component->name!=binding)continue;
                if(sourceHandle){sourceHandle=nullptr;break;}
                sourceHandle=&component;
            }
            if(!sourceHandle || !(*sourceHandle)->isEnabled)continue;
            auto* source=sourceHandle->GetPtr();
            auto* sourceType=source->GetType();
            if(!sourceType)continue;
            const auto meshId=static_cast<uint64_t>(mesh->id.unk00),sourceId=static_cast<uint64_t>(source->id.unk00);
            InstancedCrowdOwner record{candidate.entity.id,candidate.entity.registrationGeneration,meshHash,
                0,0,meshId,sourceId};
            if(prepared) {
                if(sourceType->name!=RED4ext::CName("entCorpseComponent") || source->name!=RED4ext::CName("root") ||
                    !prepared_body::IsPreparedBodyKey(candidate.typeHash,{templateHash,meshHash,mesh->name.hash,meshId,sourceId}))continue;
                record.kind=ExcludedBodyKind::PreparedBody;
                record.templateHash=templateHash;
            } else {
                if(!DerivesFrom(sourceType,RED4ext::CName("entInstancedAnimationComponent")))continue;
                auto* animated=static_cast<RED4ext::ent::InstancedAnimationComponent*>(source);
                if(!PropertyMatches(sourceType,"animations",offsetof(RED4ext::ent::InstancedAnimationComponent,animations),sizeof(animated->animations)) ||
                    !PropertyMatches(sourceType,"animToSample",offsetof(RED4ext::ent::InstancedAnimationComponent,animToSample),sizeof(animated->animToSample)) ||
                    !animated->animations.IsLoaded() || !animated->animations.Get())continue;
                const instanced_crowd::Key key{meshHash,animated->animations.path.hash,
                    animated->animToSample.hash,source->name.hash,candidate.typeHash};
                if(!instanced_crowd::Contains(key))continue;
                record.animationsHash=key.animations;
                record.sampleHash=key.sample;
            }
            if (pins.size()>=budget/(pinCharge+sizeof(InstancedCrowdOwner)))return false;
            if (!pins.emplace(mesh,CrowdComponentPin{candidate.entity,meshHandle,*sourceHandle,candidate.revision,meshHash}).second)
                continue;
            inventory.crowdComponents.push_back(record);
            const auto bytes=pins.size()*pinCharge+pins.bucket_count()*sizeof(void*)+
                inventory.crowdComponents.capacity()*sizeof(InstancedCrowdOwner);
            if(bytes>budget)return false;
        }
    }
    inventory.crowdPinnedBytes=pins.size()*pinCharge+pins.bucket_count()*sizeof(void*);
    std::ranges::sort(inventory.crowdComponents,[](const auto& a,const auto& b) {
        return std::tie(a.id,a.registrationGeneration,a.meshHash,a.componentId)<
            std::tie(b.id,b.registrationGeneration,b.meshHash,b.componentId);
    });
    {
        std::lock_guard lock(g_registryMutex);
        g_crowdComponents.swap(pins);
    }
    inventory.crowdInventoryAvailable=true;
    return true;
}

NpcRegistryObservation ReadNpcRegistryObservation() noexcept
{
    NpcRegistryObservation result;
    const uint32_t active=g_registryCallbacks.load();
    result.registerCalls=g_registerCalls.load();
    result.unregisterCalls=g_unregisterCalls.load();
    result.complete=!active && g_enabled && !g_trackingError && !g_registryCallbacks.load() &&
        result.registerCalls==g_registerCalls.load() && result.unregisterCalls==g_unregisterCalls.load();
    return result;
}

static void ObserveNpcDatasetType(NpcIdentity& npc,size_t scratchBudget)
{
    using namespace RED4ext;
    using Type=gamedataNPCType;
    static_assert(int32_t(Type::Android)==0 && int32_t(Type::Cerberus)==2 && int32_t(Type::Chimera)==3 &&
        int32_t(Type::Device)==4 && int32_t(Type::Drone)==5 && int32_t(Type::Human)==6 &&
        int32_t(Type::Mech)==7 && int32_t(Type::Spiderbot)==8);
    auto* entity=static_cast<ent::Entity*>(npc.entity.GetPtr());
    auto* type=entity->GetType();
    auto* getter=type?type->GetFunction("GetNPCType"):nullptr;
    if(!getter && type)getter=type->GetFunction("GetNPCType;");
    auto* valueType=getter && getter->returnType?getter->returnType->type:nullptr;
    if(getter && !getter->flags.isStatic && getter->params.Size()==0 && valueType &&
       valueType->GetName()==CName("gamedataNPCType") && valueType->GetType()==rtti::ERTTIType::Enum &&
       valueType->GetSize()==sizeof(Type)) {
        Type result=Type::Invalid;StackArgs_t noArgs;
        if(ExecuteFunction(entity,getter,&result,noArgs)) {
            npc.npcType=int32_t(result);
            npc.datasetKind=DatasetKindFromNpcType(npc.npcType);
            if(npc.datasetKind!=NpcDatasetKind::Unknown) {
                npc.typeEvidence=NpcTypeEvidence::NpcType;
                if(npc.datasetKind!=NpcDatasetKind::Other)return;
            }
        }
    }
    // Unknown or nonspecific device type: inspect the unique loaded animated root of the same
    // pinned NPC. An accessory or a matching resource name alone cannot
    // identify a mechanical body. Copy and validate all declared CNames.
    constexpr size_t componentScratch=4096*sizeof(Handle<ent::IComponent>);
    if(scratchBudget<componentScratch)throw std::runtime_error("NPC mechanical rig check exceeds the CPU budget");
    std::vector<Handle<ent::IComponent>> components;uint32_t count=0;
    if(AcquireComponents(entity,components,count,&npc))return;
    ent::AnimatedComponent* root=nullptr;
    for(const auto& component:components) if(component && component->owner==entity && component->isEnabled &&
        component->name==CName("root") && DerivesFrom(component->GetType(),"entAnimatedComponent")) {
        if(root)return;
        root=static_cast<ent::AnimatedComponent*>(component.GetPtr());
    }
    if(!root || !PropertyMatches(root->GetType(),"rig",offsetof(ent::AnimatedComponent,rig),sizeof(root->rig)))return;
    const auto path=root->rig.path.hash;
    if(!rig_profile::KnownMechanicalPath(path) || !root->rig.IsLoaded())return;
    auto rig=root->rig.Get();
    if(!rig || !DerivesFrom(rig->GetType(),"animRig") ||
        !PropertyMatches(rig->GetType(),"boneNames",offsetof(anim::Rig,boneNames),sizeof(rig->boneNames)))return;
    std::array<CName,rig_profile::MinotaurNames.size()> names{},namesAfter{};
    ArrayHeader header{},after{};
    if(!CopyReadable(&rig->boneNames,&header,sizeof(header)) || !header.size || header.size>names.size() ||
       header.size>header.capacity || !header.data ||
       !CopyReadable(header.data,names.data(),header.size*sizeof(CName)) ||
       !CopyReadable(header.data,namesAfter.data(),header.size*sizeof(CName)) ||
       std::memcmp(names.data(),namesAfter.data(),header.size*sizeof(CName)) ||
       !CopyReadable(&rig->boneNames,&after,sizeof(after)) || std::memcmp(&header,&after,sizeof(header)) ||
       root->rig.path.hash!=path || !root->rig.IsLoaded() || root->rig.Get().GetPtr()!=rig.GetPtr())return;
    const auto profile=rig_profile::Classify(path,std::span<const CName>{names.data(),header.size});
    if(profile!=rig_profile::MechanicalRig::None) {
        npc.mechanicalRig=profile;
        npc.datasetKind=NpcDatasetKind::Mechanical;
        npc.typeEvidence=NpcTypeEvidence::ExactRig;
    }
}

std::optional<std::vector<NpcIdentity>> SnapshotNpcIdentities(size_t budget,NpcRegistryObservation* observation,
    RenderOwnerInventory* excludedOwners,bool genericTags,bool crowdFilter)
{
    if (!g_enabled || g_trackingError) return std::nullopt;
    const auto registryStart=ReadNpcRegistryObservation();
    bool complete=registryStart.complete;
    const auto finishObservation=[&] {
        if(!observation)return;
        *observation=ReadNpcRegistryObservation();
        observation->complete=observation->complete && complete &&
            observation->registerCalls==registryStart.registerCalls && observation->unregisterCalls==registryStart.unregisterCalls;
    };
    ClearBackgroundObservation();
    struct RegisteredIdentity { NpcIdentity npc; RenderOwnerIdentity type; uint64_t revision=0; bool attached=false; };
    std::vector<RegisteredIdentity> liveEntities;
    {
        std::lock_guard lock(g_registryMutex);
        const auto eligible=std::ranges::count_if(g_entities,[](const auto& entry) {
            return entry.second.registered && !entry.second.entity.Expired();
        });
        if(static_cast<uint64_t>(eligible)>budget/sizeof(RegisteredIdentity))return std::nullopt;
        liveEntities.reserve(static_cast<size_t>(eligible));
        if(liveEntities.capacity()>budget/sizeof(RegisteredIdentity))return std::nullopt;
        for (auto it = g_entities.begin(); it != g_entities.end();)
        {
            auto live = it->second.entity.Lock();
            if (!live) {
                if(it->second.registered)complete=false;
                it = g_entities.erase(it);continue;
            }
            auto& tracked=it->second;
            tracked.backgroundTagArmed=false;
            if (tracked.registered) {
                // Revisit unresolved types and every NPC. A complete attached
                // non-NPC observation may be reused within the same lifecycle.
                const bool attached=it->first->status==RED4ext::EntityStatus::Attached;
                if (tracked.cachedKind!=RG_ENTITY_KIND_NON_NPC || !tracked.cachedAttached || !attached) {
                    if (liveEntities.size()>=liveEntities.capacity()) return std::nullopt;
                    liveEntities.push_back({{tracked.id,std::move(live),tracked.registrationGeneration},{},tracked.registrationRevision,attached});
                }
            }
            ++it;
        }
    }
    // RTTI and CName resolution are confined to the game thread. Native puppet
    // types without the matching script class remain unknown even if animated.
    for (auto& item:liveEntities) {
        auto* entity=static_cast<RED4ext::ent::Entity*>(item.npc.entity.GetPtr());
        item.type=ObserveEntityType(entity);
        item.attached=item.attached && entity->status==RED4ext::EntityStatus::Attached;
        if(item.type.kind==RG_ENTITY_KIND_NPC)ObserveNpcDatasetType(item.npc,budget-liveEntities.capacity()*sizeof(RegisteredIdentity));
        else if(item.attached && item.type.kind==RG_ENTITY_KIND_UNKNOWN)complete=false;
    }
    std::vector<NpcIdentity> snapshot;
    const auto npcCount=std::ranges::count_if(liveEntities,[](const auto& item){return item.type.kind==RG_ENTITY_KIND_NPC;});
    const auto snapshotBudget=(budget-liveEntities.capacity()*sizeof(RegisteredIdentity))/sizeof(NpcIdentity);
    if(static_cast<uint64_t>(npcCount)>snapshotBudget)return std::nullopt;
    snapshot.reserve(static_cast<size_t>(npcCount));
    if (snapshot.capacity() > snapshotBudget) return std::nullopt;
    budget-=liveEntities.capacity()*sizeof(RegisteredIdentity)+snapshot.capacity()*sizeof(NpcIdentity);
    {
        std::lock_guard lock(g_registryMutex);
        if (!g_enabled || g_trackingError) return std::nullopt;
        for (auto& item:liveEntities) {
            auto* entity=static_cast<RED4ext::ent::Entity*>(item.npc.entity.GetPtr());
            const auto tracked=g_entities.find(entity);
            if (tracked==g_entities.end() || !tracked->second.registered || tracked->second.id!=item.npc.id ||
                tracked->second.registrationGeneration!=item.npc.registrationGeneration ||
                tracked->second.registrationRevision!=item.revision ||
                tracked->second.entity.refCount!=item.npc.entity.refCount) {complete=false;continue;}
            auto& cache=tracked->second;
            if(item.attached!=(entity->status==RED4ext::EntityStatus::Attached))complete=false;
            cache.cachedAttached=item.attached && entity->status==RED4ext::EntityStatus::Attached;
            cache.cachedKind=item.type.kind;
            if (cache.cachedKind==RG_ENTITY_KIND_NON_NPC && !cache.cachedAttached)
                cache.cachedKind=RG_ENTITY_KIND_UNKNOWN;
            cache.typeHash=item.type.typeHash;
            cache.nativeTypeHash=item.type.nativeTypeHash;
            if (cache.cachedKind==RG_ENTITY_KIND_NPC) snapshot.push_back(std::move(item.npc));
        }
        if (excludedOwners) {
            *excludedOwners={};
            const auto eligible=std::ranges::count_if(g_entities,[](const auto& entry) {
                return entry.second.registered && entry.second.cachedKind!=RG_ENTITY_KIND_NPC && !entry.second.entity.Expired();
            });
            if (static_cast<uint64_t>(eligible)>budget/sizeof(RenderOwnerIdentity)) return std::nullopt;
            auto& rows=excludedOwners->owners;
            rows.reserve(static_cast<size_t>(eligible));
            if (rows.capacity()>budget/sizeof(RenderOwnerIdentity)) return std::nullopt;
            for (auto& [entity,tracked]:g_entities) {
                if (!tracked.registered || tracked.cachedKind==RG_ENTITY_KIND_NPC || tracked.entity.Expired()) continue;
                rows.push_back({tracked.id,tracked.registrationGeneration,tracked.typeHash,tracked.nativeTypeHash,tracked.cachedKind});
                tracked.backgroundTagArmed=genericTags && tracked.cachedKind==RG_ENTITY_KIND_NON_NPC;
            }
        }
    }
    if (excludedOwners) {
        auto& inventory=*excludedOwners;
        std::ranges::sort(inventory.owners,std::ranges::less{},&RenderOwnerIdentity::id);
        inventory.crowdRequested=crowdFilter;
        if (!genericTags) {
            if (crowdFilter && (inventory.Bytes()>budget || !CollectExcludedBodies(inventory,budget-inventory.Bytes())))
                return std::nullopt;
            inventory.available=true;
            std::sort(snapshot.begin(),snapshot.end(),[](const auto& a,const auto& b){return a.id<b.id;});
            finishObservation();
            return snapshot;
        }
        // Resolve unique type names and their ancestry on the game thread. Do
        // not call GetType or CName methods through the render-owner callback.
        if (inventory.Bytes()>budget || inventory.owners.size()>(budget-inventory.Bytes())/(2*sizeof(uint64_t)))
            return std::nullopt;
        std::vector<uint64_t> hashes;
        hashes.reserve(inventory.owners.size()*2);
        if (hashes.capacity()>(budget-inventory.Bytes())/sizeof(uint64_t)) return std::nullopt;
        for (const auto& owner:inventory.owners) {
            if (owner.typeHash) hashes.push_back(owner.typeHash);
            if (owner.nativeTypeHash) hashes.push_back(owner.nativeTypeHash);
        }
        std::ranges::sort(hashes);
        hashes.erase(std::unique(hashes.begin(),hashes.end()),hashes.end());
        budget-=hashes.capacity()*sizeof(uint64_t);
        if (hashes.size()>(budget-inventory.Bytes())/sizeof(RenderOwnerType)) return std::nullopt;
        inventory.types.reserve(hashes.size());
        if (inventory.Bytes()>budget) return std::nullopt;
        size_t retained=inventory.Bytes();
        auto* rtti=RED4ext::CRTTISystem::Get();
        for (const uint64_t hash:hashes) {
            auto& row=inventory.types.emplace_back();
            row.hash=hash;
            auto* type=rtti?rtti->GetClass(RED4ext::CName(hash)):nullptr;
            if (type && type->name.hash!=hash) type=nullptr;
            // Charge the maximum CName byte copy as scratch, then account
            // actual vector and string capacities in the retained payload.
            uint64_t current=hash;
            for (unsigned depth=0; depth<64; ++depth) {
                if (retained>budget || budget-retained<sizeof(RigName)*64+1024)
                    return std::nullopt;
                size_t scratch=1024;
                const auto oldCapacity=row.ancestry.capacity();
                row.ancestry.push_back(CopyRigName(RED4ext::CName(current),scratch));
                retained+=(row.ancestry.capacity()-oldCapacity)*sizeof(RigName)+
                    row.ancestry.back().text.capacity()+row.ancestry.back().status.capacity();
                if (!type) break;
                if (!type->parent) { row.complete=true; break; }
                type=type->parent;
                current=type->name.hash;
            }
        }
        if (inventory.Bytes()>budget) return std::nullopt;
        if (crowdFilter && !CollectExcludedBodies(inventory,budget-inventory.Bytes()))return std::nullopt;
        inventory.available=true;
    }
    std::sort(snapshot.begin(),snapshot.end(),[](const auto& a,const auto& b){return a.id<b.id;});
    finishObservation();
    return snapshot;
}

RenderOwnerIdentity CachedRenderOwnerIdentity(const void* entity) noexcept
{
    if (!entity || !g_enabled || g_trackingError) return {};
    try {
        std::unique_lock lock(g_registryMutex,std::try_to_lock);
        if (!lock || !g_enabled || g_trackingError) return {};
        const auto found=g_entities.find(const_cast<RED4ext::ent::Entity*>(static_cast<const RED4ext::ent::Entity*>(entity)));
        if (found==g_entities.end() || !found->second.registered || found->second.entity.Expired()) return {};
        const auto& row=found->second;
        return {row.id,row.registrationGeneration,row.typeHash,row.nativeTypeHash,row.cachedKind};
    } catch (...) { return {}; }
}

uint32_t CachedRenderEntityKind(const void* entity) noexcept
{
    return CachedRenderOwnerIdentity(entity).kind;
}

uint32_t CachedBackgroundTag(const rg_instance_owner* owner) noexcept
{
    if (!owner || owner->status!=1 || !owner->entity || !owner->component || !g_enabled || g_trackingError) return UINT32_MAX;
    try {
        std::unique_lock lock(g_registryMutex,std::try_to_lock);
        if (!lock || !g_enabled || g_trackingError) return UINT32_MAX;
        const auto found=g_entities.find(const_cast<RED4ext::ent::Entity*>(static_cast<const RED4ext::ent::Entity*>(owner->entity)));
        if (found==g_entities.end() || !found->second.registered || found->second.entity.Expired()) return UINT32_MAX;
        const auto& row=found->second;
        if (row.cachedKind!=RG_ENTITY_KIND_NON_NPC) return UINT32_MAX;
        if (!row.id || row.id>=RG_RENDERER_ID_OWNER_TAG_ID_MASK) return 0;
        const auto crowd=g_crowdComponents.find(owner->component);
        if(crowd!=g_crowdComponents.end() && owner->mesh_hash==crowd->second.meshHash &&
            owner->entity==crowd->second.entity.entity.GetPtr() && row.id==crowd->second.entity.id &&
            row.registrationRevision==crowd->second.registrationRevision &&
            row.registrationGeneration==crowd->second.entity.registrationGeneration &&
            row.entity.refCount==crowd->second.entity.entity.refCount)
            return RG_RENDERER_ID_BACKGROUND_TAG_BIT|RG_RENDERER_ID_CROWD_TAG_BIT|static_cast<uint32_t>(row.id);
        return row.backgroundTagArmed ? RG_RENDERER_ID_BACKGROUND_TAG_BIT|static_cast<uint32_t>(row.id) : 0u;
    } catch (...) { return UINT32_MAX; }
}

std::vector<NpcScopeMember> ClassifyMaskCandidates(std::span<const NpcIdentity> identities,
                                              const DiagnosticCamera &camera,size_t budget)
{
    std::vector<NpcScopeMember> selected;
    constexpr size_t componentScratch=4096*sizeof(RED4ext::Handle<RED4ext::ent::IComponent>);
    if(camera.usable && !identities.empty()) {
        if(componentScratch>budget)throw std::runtime_error("candidate component scratch budget exceeded");
        budget-=componentScratch;
    }
    if(identities.size()>budget/sizeof(NpcScopeMember))throw std::runtime_error("candidate ID budget exceeded");
    selected.reserve(identities.size());
    if(selected.capacity()>budget/sizeof(NpcScopeMember))throw std::runtime_error("candidate ID allocation exceeds the CPU budget");
    for (const auto &npc : identities)
    {
        if(!camera.usable) { selected.push_back({npc.id,npc.registrationGeneration,NpcFrustumStatus::CameraUnavailable,false,npc.datasetKind}); continue; }
        auto *entity = static_cast<RED4ext::ent::Entity *>(npc.entity.GetPtr());
        std::vector<RED4ext::Handle<RED4ext::ent::IComponent>> components;
        uint32_t count = 0;
        bool uncertain = !camera.usable, inFrame = false, sawBox = false;
        if (AcquireComponents(entity, components, count,&npc))
            uncertain = true;
        else
            for (const auto &component : components)
            {
                if (!component || component->owner != entity)
                {
                    uncertain = true;
                    continue;
                }
                if (!component->isEnabled) continue;
                const auto type=component->GetType();
                const auto project=[&](const auto& meshHandle,const auto& transform) {
                    if (!meshHandle || !ValidReferenceBox(meshHandle->boundingBox)) { uncertain=true; return; }
                    sawBox=true;
                    const auto projection=ProjectReferenceBounds(camera,meshHandle->boundingBox,transform);
                    inFrame |= projection.status==ProjectionStatus::PotentiallyInFrame;
                    uncertain |= projection.status==ProjectionStatus::Uncertain;
                };
                if (DerivesFrom(type,RED4ext::CName("entMorphTargetSkinnedMeshComponent"))) {
                    const auto* morph=static_cast<RED4ext::ent::MorphTargetSkinnedMeshComponent*>(component.GetPtr());
                    project(morph->meshHandle,morph->worldTransform);
                } else if (DerivesFrom(type,RED4ext::CName("entSkinnedMeshComponent"))) {
                    const auto* skinned=static_cast<RED4ext::ent::SkinnedMeshComponent*>(component.GetPtr());
                    project(skinned->meshHandle,skinned->worldTransform);
                } else if (DerivesFrom(type,RED4ext::CName("entMeshComponent"))) {
                    // RaRef has only a resource path. Never resolve/load it
                    // just to disqualify an animation-watch candidate.
                    uncertain=true;
                } else if (!type) uncertain=true;
            }
        selected.push_back({npc.id,npc.registrationGeneration,inFrame?NpcFrustumStatus::PotentiallyInFrame:
            uncertain || !sawBox?NpcFrustumStatus::Uncertain:NpcFrustumStatus::Outside,false,npc.datasetKind});
    }
    std::ranges::sort(selected,std::ranges::less{},&NpcScopeMember::npcId);
    return selected;
}

bool InitializeGameCollector(RED4ext::v1::PluginHandle handle, const RED4ext::v1::Sdk& sdk)
{
    g_poseHandle = handle; g_poseSdk = &sdk;
    if (sdk.hooking == nullptr || sdk.hooking->Attach == nullptr || sdk.hooking->Detach == nullptr)
    {
        sdk.logger->Error(handle, "NPC registry unavailable: RED4ext hooking API is missing.");
        return false;
    }
    using ResolveAddress = uintptr_t (*)(uint32_t);
    const auto module = GetModuleHandleW(L"RED4ext.dll");
    const auto resolve = module == nullptr ? nullptr :
        reinterpret_cast<ResolveAddress>(GetProcAddress(module, "RED4ext_ResolveAddress"));
    if (resolve == nullptr)
    {
        sdk.logger->Error(handle, "NPC registry unavailable: RED4ext address resolver is missing.");
        return false;
    }
    const uintptr_t registerAddress = resolve(RegisterEntityHash);
    const uintptr_t unregisterAddress = resolve(UnregisterEntityHash);
    if (!IsExecutableGameAddress(registerAddress) || !IsExecutableGameAddress(unregisterAddress) ||
        registerAddress == unregisterAddress)
    {
        sdk.logger->Error(handle, "NPC registry unavailable: unresolved or invalid registry entrypoints; no hooks installed.");
        return false;
    }
    g_registerTarget = reinterpret_cast<void*>(registerAddress);
    g_unregisterTarget = reinterpret_cast<void*>(unregisterAddress);
    if (!sdk.hooking->Attach(handle, g_registerTarget, reinterpret_cast<void*>(&OnRegisterEntity),
        reinterpret_cast<void**>(&g_originalRegister)))
    {
        g_registerTarget = nullptr;
        g_unregisterTarget = nullptr;
        sdk.logger->Error(handle, "NPC registry unavailable: cannot hook RegisterEntity.");
        return false;
    }
    if (!sdk.hooking->Attach(handle, g_unregisterTarget, reinterpret_cast<void*>(&OnUnregisterEntity),
        reinterpret_cast<void**>(&g_originalUnregister)))
    {
        g_unregisterTarget = nullptr;
        ShutdownGameCollector(handle, sdk);
        sdk.logger->Error(handle, "NPC registry unavailable: cannot hook UnregisterEntity.");
        return false;
    }
    g_enabled = true;
    sdk.logger->InfoF(handle, "NPC registry hooks installed: RegisterEntity=%p UnregisterEntity=%p (runtime 2.5).",
        g_registerTarget, g_unregisterTarget);
    return true;
}

bool ShutdownGameCollector(RED4ext::v1::PluginHandle handle, const RED4ext::v1::Sdk& sdk)
{
    g_enabled = false;
    EndRootPoseObservation();
    bool detached = true;
    for (void** target : {&g_sampleTarget, &g_registerTarget, &g_unregisterTarget})
    {
        if (*target != nullptr)
        {
            if (sdk.hooking->Detach(handle, *target))
            {
                *target = nullptr;
            }
            else
            {
                detached = false;
                sdk.logger->Error(handle, "NPC registry hook detach failed.");
            }
        }
    }
    UpdateRootPoseObservation();
    // At unload there may be no further Running update. Only our bounded memory
    // copies count as readers, so the original native update is never awaited.
    const auto retireDeadline=GetTickCount64()+2000;
    while(!RootPoseObservationRetired() && GetTickCount64()<retireDeadline) {
        Sleep(1);UpdateRootPoseObservation();
    }
    if(!RootPoseObservationRetired()) {
        HMODULE module=nullptr;
        const bool pinned=GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_PIN,
            reinterpret_cast<LPCWSTR>(&ShutdownGameCollector),&module)!=FALSE;
        sdk.logger->Error(handle,pinned?"Animation source readers did not retire before unload; collector module and pins retained."
            :"Animation source readers did not retire before unload; failed to pin collector module, unload refused.");
        detached=false;
    }
    ClearBackgroundObservation();
    std::lock_guard lock(g_registryMutex);
    g_entities.clear();
    return detached;
}

// Classify every NPC, then exclude only Outside from the returned list and downstream diagnostics.
std::optional<std::vector<NpcCandidate>> CollectNpcCandidates(RED4ext::v1::PluginHandle handle, const RED4ext::v1::Logger& logger,
    const DiagnosticCamera& camera)
{
    if (!g_enabled)
    {
        logger.Error(handle, "Bounds diagnostic unavailable: registry hooks are inactive.");
        return std::nullopt;
    }
    try
    {
        std::vector<LiveEntity> snapshot;
        {
            std::lock_guard lock(g_registryMutex);
            snapshot.reserve(g_entities.size());
            for (auto entry = g_entities.begin(); entry != g_entities.end();)
            {
                auto live = entry->second.entity.Lock();
                if (!live)
                {
                    entry = g_entities.erase(entry);
                    continue;
                }
                if (entry->second.registered)
                {
                    snapshot.push_back({entry->second.id, std::move(live)});
                }
                ++entry;
            }
        }
        std::sort(snapshot.begin(), snapshot.end(), [](const LiveEntity& left, const LiveEntity& right) { return left.id < right.id; });
        logger.InfoF(handle, "Bounds diagnostic begin: tracked_entities=%llu register_calls=%llu unregister_calls=%llu tracking_error=%s filter=frustum.",
            static_cast<unsigned long long>(snapshot.size()), g_registerCalls.load(), g_unregisterCalls.load(),
            g_trackingError ? "true" : "false");
        unsigned npcCount = 0;
        unsigned npcsWithReferenceBounds = 0;
        unsigned missingComponents = 0;
        unsigned validBoxes = 0;
        unsigned invalidBoxes = 0;
        unsigned missingMeshes = 0;
        unsigned disabledMeshes = 0;
        unsigned invalidComponents = 0;
        unsigned samplesLogged = 0;
        unsigned potentiallyInFrame = 0, outsideFrame = 0, uncertain = 0;
        std::array<unsigned, 3> projectionSamples{};
        std::vector<NpcCandidate> retained;
        retained.reserve(snapshot.size());
        for (const auto& entry : snapshot)
        {
            auto* entity = static_cast<RED4ext::ent::Entity*>(entry.entity.GetPtr());
            auto* type = entity->GetType();
            // NPCPuppet is a script type; its native base alone would also include the player.
            if (!DerivesFrom(type, RED4ext::CName("NPCPuppet")))
            {
                continue;
            }
            ++npcCount;
            std::vector<RED4ext::Handle<RED4ext::ent::IComponent>> components;
            uint32_t count = 0;
            const char* missingReason = AcquireComponents(entity, components, count);
            if (missingReason != nullptr)
            {
                ++missingComponents;
                ++uncertain;
                retained.push_back({entry.id, entry.entity, ProjectionStatus::Uncertain});
                if (projectionSamples[2]++ < 2)
                {
                    logger.InfoF(handle, "Projection sample: id=npc_%llu result=uncertain reason=component_list_unavailable retained=true filter=frustum.", entry.id);
                }
                if (samplesLogged < 5)
                {
                    logger.InfoF(handle, "NPC bounds sample: id=npc_%llu reference_bounds=unavailable retained=true reason=%s.", entry.id, missingReason);
                    ++samplesLogged;
                }
                continue;
            }

            unsigned npcValidBoxes = 0;
            RED4ext::Box sampleBox{};
            RED4ext::CName sampleComponent;
            RED4ext::Vector3 sampleOrigin{};
            bool originFinite = false;
            unsigned boxesInFrame = 0, boxesOutside = 0, boxesUncertain = 0;
            bool incomplete = false;
            BoundsProjection projectionExample;
            bool hasProjectionExample = false;
            for (const auto& component : components)
            {
                if (!component || component->owner != entity)
                {
                    ++invalidComponents;
                    incomplete = true;
                    continue;
                }
                if (!DerivesFrom(component->GetType(), RED4ext::CName("entSkinnedMeshComponent")))
                {
                    continue;
                }
                if (!component->isEnabled)
                {
                    ++disabledMeshes;
                    continue;
                }
                auto* skinned = static_cast<RED4ext::ent::SkinnedMeshComponent*>(component.GetPtr());
                const auto mesh = skinned->meshHandle;
                if (!mesh)
                {
                    ++missingMeshes;
                    incomplete = true;
                    continue;
                }
                const auto box = mesh->boundingBox;
                if (!ValidReferenceBox(box))
                {
                    ++invalidBoxes;
                    incomplete = true;
                    continue;
                }
                ++validBoxes;
                const auto transform = skinned->worldTransform;
                const auto projection = ProjectReferenceBounds(camera, box, transform);
                if (projection.status == ProjectionStatus::PotentiallyInFrame)
                {
                    ++boxesInFrame;
                }
                else if (projection.status == ProjectionStatus::Outside)
                {
                    ++boxesOutside;
                }
                else
                {
                    ++boxesUncertain;
                }
                // Prefer an intersecting box, then an uncertain box, over an outside example.
                if (!hasProjectionExample ||
                    (projection.status == ProjectionStatus::PotentiallyInFrame && projectionExample.status != ProjectionStatus::PotentiallyInFrame) ||
                    (projection.status == ProjectionStatus::Uncertain && projectionExample.status == ProjectionStatus::Outside))
                {
                    projectionExample = projection;
                    hasProjectionExample = true;
                }
                if (npcValidBoxes++ == 0)
                {
                    sampleBox = box;
                    sampleComponent = component->name;
                    sampleOrigin = transform.Position.AsVector3();
                    originFinite = std::isfinite(sampleOrigin.X) && std::isfinite(sampleOrigin.Y) && std::isfinite(sampleOrigin.Z);
                }
            }
            if (npcValidBoxes != 0)
            {
                ++npcsWithReferenceBounds;
            }
            // Missing geometry/camera prevents Outside: uncertain cases must survive the filter.
            const bool potential = boxesInFrame != 0;
            const bool outside = !potential && camera.usable && !incomplete && boxesUncertain == 0 && boxesOutside != 0;
            const unsigned category = potential ? 0 : (outside ? 1 : 2);
            potentiallyInFrame += potential;
            outsideFrame += outside;
            uncertain += !potential && !outside;
            if (projectionSamples[category]++ < 2)
            {
                const char* reason = !camera.usable ? "camera_unavailable_or_inconsistent" :
                    (potential ? "reference_box_potentially_in_frame" :
                    (incomplete ? "incomplete_reference_geometry" :
                    (hasProjectionExample ? projectionExample.reason : "no_reference_boxes")));
                logger.InfoF(handle, "Projection sample: id=npc_%llu result=%s reason=%s boxes_potential=%u boxes_outside=%u "
                    "boxes_uncertain=%u incomplete=%s camera_write=%llu retained=%s filter=frustum.", entry.id,
                    potential ? "potentially_in_frame" : (outside ? "outside" : "uncertain"), reason,
                    boxesInFrame, boxesOutside, boxesUncertain, incomplete ? "true" : "false", camera.write, outside ? "false" : "true");
                if (hasProjectionExample && projectionExample.hasScreenRect)
                {
                    const auto& rect = projectionExample.screenRect;
                    logger.InfoF(handle, "  projection_reference_rect: space=normalized_screen_unclamped "
                        "left=%.6g top=%.6g right=%.6g bottom=%.6g source=one_component_example pixels=unavailable.",
                        rect[0], rect[1], rect[2], rect[3]);
                }
            }
            if (outside)
            {
                continue; // Do not pass this NPC to subsequent request processing. Registry/ID lifetime is unchanged.
            }
            retained.push_back({entry.id, entry.entity,
                potential ? ProjectionStatus::PotentiallyInFrame : ProjectionStatus::Uncertain});
            if (samplesLogged < 5)
            {
                logger.InfoF(handle, "NPC bounds sample: id=npc_%llu engine_id=%016llX components=%u valid_reference_boxes=%u "
                    "world_bounds=unavailable animated_bounds=unverified retained=true filter=frustum.", entry.id, entity->entityID.hash, count, npcValidBoxes);
                if (npcValidBoxes != 0)
                {
                    logger.InfoF(handle, "  reference_box: component=%s space=mesh_local source=loaded_CMesh.boundingBox "
                        "min=[%.6g %.6g %.6g] max=[%.6g %.6g %.6g] "
                        "component_origin_world=[%.6g %.6g %.6g] origin_finite=%s pose_deformation=not_applied.",
                        NameText(sampleComponent), sampleBox.Min.X, sampleBox.Min.Y, sampleBox.Min.Z,
                        sampleBox.Max.X, sampleBox.Max.Y, sampleBox.Max.Z,
                        sampleOrigin.X, sampleOrigin.Y, sampleOrigin.Z, originFinite ? "true" : "false");
                }
                ++samplesLogged;
            }
        }
        logger.InfoF(handle, "Bounds diagnostic end: npc_candidates=%u npcs_with_reference_bounds=%u "
            "npcs_without_reference_bounds=%u missing_component_lists=%u valid_reference_boxes=%u "
            "invalid_reference_boxes=%u enabled_meshes_without_resource=%u disabled_skinned_meshes=%u "
            "invalid_components=%u samples_logged=%u source=enabled_skinned_meshes_only "
            "world_bounds=unavailable frustum=enabled bounds_counts=all_candidates samples=retained_only sync=unverified.", npcCount, npcsWithReferenceBounds,
            npcCount - npcsWithReferenceBounds, missingComponents, validBoxes, invalidBoxes,
            missingMeshes, disabledMeshes, invalidComponents, samplesLogged);
        logger.InfoF(handle, "Projection diagnostic end: npc_candidates=%u potentially_in_frame=%u outside=%u uncertain=%u "
            "camera_usable=%s camera_write=%llu source=rigid_reference_boxes scale=unverified pose_deformation=not_applied "
            "main_view=unverified sync=unverified occlusion=not_tested filter=frustum filter_applied=%s "
            "retained_npcs=%llu rejected_npcs=%u uncertain_retained=%u.",
            npcCount, potentiallyInFrame, outsideFrame, uncertain, camera.usable ? "true" : "false", camera.write,
            camera.usable ? "true" : "false", static_cast<unsigned long long>(retained.size()), outsideFrame, uncertain);
        ClearDiagnosticOverlay();
        logger.Info(handle, "Visibility overlay withheld: reference bounds/frustum are not visible-pixel evidence; the all-NPC visibility overlay is not implemented; the single-NPC trial mask is saved with captures.");
        return retained;
    }
    catch (...)
    {
        ClearDiagnosticOverlay();
        logger.Error(handle, "NPC collection aborted by a C++ exception; no partial candidate list returned.");
        return std::nullopt;
    }
}

// Coverage of identity links only: neither a proxy nor scene collection proves visible pixels.
void LogNpcMeshLinkDiagnostics(std::span<const NpcCandidate> candidates,
    RED4ext::v1::PluginHandle handle, const RED4ext::v1::Logger& logger)
{
    try
    {
        const auto snapshot = SnapshotMeshProxyLinks();
        if (!snapshot.available)
        {
            logger.Error(handle, "Mesh-link diagnostic unavailable: renderer subscription is not ready. NPC filter result is unchanged.");
            return;
        }
        // Multimap permits several live proxies for one component. Addresses are compared, never dereferenced here.
        std::unordered_multimap<const void*, const MeshProxyLink*> linksByComponent;
        for (const auto& link : snapshot.links)
        {
            if (link.live && link.entity != nullptr && link.component != nullptr)
            {
                linksByComponent.emplace(link.component, &link);
            }
        }
        std::array<unsigned, 3> enabled{}, linked{}, componentSamples{};
        constexpr std::array<const char*, 3> kindNames{"morph", "skinned", "mesh"};
        unsigned missingLists = 0, invalidComponents = 0, npcsWithLinks = 0, npcSamples = 0;
        unsigned matchedProxies = 0, disabledMeshes = 0, unlinkedLogged = 0, ownersWithUnlinked = 0;
        logger.InfoF(handle, "Mesh-link diagnostic begin: retained_npcs=%llu tracked_proxies=%llu created=%llu destroyed=%llu "
            "frame_query_failures=%u tracking_error=%s scope=retained_npcs occlusion_filter=off.",
            static_cast<unsigned long long>(candidates.size()), static_cast<unsigned long long>(snapshot.links.size()),
            snapshot.created, snapshot.destroyed, snapshot.frameQueryFailures, snapshot.trackingError ? "true" : "false");
        for (const auto& npc : candidates)
        {
            auto* entity = static_cast<RED4ext::ent::Entity*>(npc.entity.GetPtr());
            std::vector<RED4ext::Handle<RED4ext::ent::IComponent>> components;
            uint32_t count = 0;
            const char* missingReason = AcquireComponents(entity, components, count);
            if (missingReason != nullptr)
            {
                ++missingLists;
                if (npcSamples++ < 5)
                {
                    logger.InfoF(handle, "Mesh-link NPC sample: id=npc_%llu coverage=unavailable reason=%s.", npc.id, missingReason);
                }
                continue;
            }
            unsigned npcEnabled = 0, npcLinked = 0, npcProxies = 0;
            bool ownerLogged = false;
            for (const auto& component : components)
            {
                if (!component || component->owner != entity)
                {
                    ++invalidComponents;
                    continue;
                }
                auto* type = component->GetType();
                const unsigned kind = DerivesFrom(type, RED4ext::CName("entMorphTargetSkinnedMeshComponent")) ? 0 :
                    (DerivesFrom(type, RED4ext::CName("entSkinnedMeshComponent")) ? 1 :
                    (DerivesFrom(type, RED4ext::CName("entMeshComponent")) ? 2 : 3));
                if (kind == 3)
                {
                    continue;
                }
                if (!component->isEnabled)
                {
                    ++disabledMeshes;
                    continue;
                }
                ++enabled[kind];
                ++npcEnabled;
                unsigned proxyCount = 0;
                const MeshProxyLink* example = nullptr;
                const auto [begin, end] = linksByComponent.equal_range(component.GetPtr());
                for (auto it = begin; it != end; ++it)
                {
                    if (it->second->entity == entity)
                    {
                        ++proxyCount;
                        // Stable example within this snapshot, without assuming one proxy per component.
                        if (example == nullptr || it->second->proxy < example->proxy)
                        {
                            example = it->second;
                        }
                    }
                }
                if (proxyCount != 0)
                {
                    ++linked[kind];
                    ++npcLinked;
                    npcProxies += proxyCount;
                }
                else
                {
                    if (!ownerLogged)
                    {
                        auto* ownerType = entity->GetType();
                        // Script class membership is only a diagnostic hint, not proof this is the controlled player.
                        const bool playerClass = DerivesFrom(ownerType, RED4ext::CName("PlayerPuppet"));
                        logger.InfoF(handle, "Unlinked mesh owner: id=npc_%llu engine_id=%016llX owner_type=%s "
                            "appearance=%s template_hash=%016llX player_class=%s player_identity=unverified "
                            "display_name=unavailable projection=%s.", npc.id, entity->entityID.hash,
                            ownerType != nullptr ? NameText(ownerType->name) : "<unresolved>",
                            NameText(entity->appearanceName), entity->templatePath.hash, playerClass ? "true" : "false",
                            npc.projection == ProjectionStatus::PotentiallyInFrame ? "potentially_in_frame" : "uncertain");
                        ownerLogged = true;
                        ++ownersWithUnlinked;
                    }
                    // Read only the resource identifier already in the component: do not load/resolve the resource.
                    uint64_t resourceHash = 0;
                    RED4ext::CName meshAppearance;
                    if (kind == 0)
                    {
                        auto* morph = static_cast<RED4ext::ent::MorphTargetSkinnedMeshComponent*>(component.GetPtr());
                        resourceHash = morph->morphResource.path.hash;
                        meshAppearance = morph->meshAppearance;
                    }
                    else if (kind == 1)
                    {
                        auto* skinned = static_cast<RED4ext::ent::SkinnedMeshComponent*>(component.GetPtr());
                        resourceHash = skinned->mesh.path.hash;
                        meshAppearance = skinned->meshAppearance;
                    }
                    else
                    {
                        auto* mesh = static_cast<RED4ext::ent::MeshComponent*>(component.GetPtr());
                        resourceHash = mesh->mesh.path.hash;
                        meshAppearance = mesh->meshAppearance;
                    }
                    logger.InfoF(handle, "Unlinked mesh component: id=npc_%llu kind=%s name=%s type=%s "
                        "resource_hash=%016llX mesh_appearance=%s enabled=true reason=no_confirmed_live_proxy "
                        "anatomical_role=unverified visibility=unverified.", npc.id, kindNames[kind], NameText(component->name),
                        type != nullptr ? NameText(type->name) : "<unresolved>", resourceHash, NameText(meshAppearance));
                    ++unlinkedLogged;
                }
                if (proxyCount != 0 && componentSamples[kind]++ < 2)
                {
                    logger.InfoF(handle, "Mesh-link component sample: id=npc_%llu kind=%s name=%s type=%s linked=%s "
                        "live_proxies=%u visibility=unverified.", npc.id, kindNames[kind], NameText(component->name),
                        type != nullptr ? NameText(type->name) : "<unresolved>", proxyCount ? "true" : "false", proxyCount);
                    if (example != nullptr)
                    {
                        logger.InfoF(handle, "  mesh_proxy: handle=%d mesh_hash=%016llX chunks_at_creation=%u skinned=%s "
                            "frame=%u collected_frame=%u collected_views=%08X collection_is_not_visibility=true.",
                            example->proxy, example->meshHash, example->chunks, example->skinned ? "true" : "false",
                            example->frame, example->collectedFrame, example->collectedViews);
                    }
                }
            }
            npcsWithLinks += npcLinked != 0;
            matchedProxies += npcProxies;
            if (npcSamples++ < 5)
            {
                logger.InfoF(handle, "Mesh-link NPC sample: id=npc_%llu enabled_mesh_components=%u linked_components=%u "
                    "unlinked_components=%u live_proxies=%u head_coverage=unverified visibility=unverified.",
                    npc.id, npcEnabled, npcLinked, npcEnabled - npcLinked, npcProxies);
            }
        }
        const unsigned total = enabled[0] + enabled[1] + enabled[2];
        const unsigned totalLinked = linked[0] + linked[1] + linked[2];
        logger.InfoF(handle, "Mesh-link diagnostic end: retained_npcs=%llu npcs_with_links=%u missing_component_lists=%u "
            "enabled_mesh_components=%u linked_components=%u unlinked_components=%u matched_proxies=%u "
            "morph_enabled=%u morph_linked=%u skinned_enabled=%u skinned_linked=%u mesh_enabled=%u mesh_linked=%u "
            "disabled_mesh_components=%u invalid_components=%u tracking_error=%s unlinked_logged=%u owners_with_unlinked=%u "
            "head_coverage=unverified host_capacity_coverage=unverified sync=unverified occlusion_filter=off rejected_by_mesh_links=0.",
            static_cast<unsigned long long>(candidates.size()), npcsWithLinks, missingLists, total, totalLinked, total - totalLinked,
            matchedProxies, enabled[0], linked[0], enabled[1], linked[1], enabled[2], linked[2], disabledMeshes, invalidComponents,
            snapshot.trackingError ? "true" : "false", unlinkedLogged, ownersWithUnlinked);
    }
    catch (...)
    {
        logger.Error(handle, "Mesh-link diagnostic aborted by a C++ exception; coverage is incomplete. NPC filter result is unchanged.");
    }
}
}

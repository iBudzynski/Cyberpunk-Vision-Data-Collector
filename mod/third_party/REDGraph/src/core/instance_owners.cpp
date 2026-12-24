#include "instance_owners.hpp"
#include "instance_mask.hpp"
#include "gpu_assets.hpp"
#include "engine_250.hpp"
#include "internal.hpp"
#include "clients.hpp"
#include <Windows.h>
#include <intrin.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <unordered_map>
#include <vector>
#include <memory>
#include <mutex>
#include <unordered_set>
#include <cmath>
#include <limits>
#include <cstddef>

namespace core::instance_owners {
namespace {
std::atomic<bool> g_ready{false}, g_on{false}, g_sourceError{false}, g_drawHooks{false}, g_sourceHooks{false};
std::atomic<uint64_t> g_first{0}, g_generation{0}, g_drawId{0};
std::atomic<uint64_t> g_ownerWindow{0},g_ownerErrorWindow{0};
rg_instance_owner_fn g_callback = nullptr;
void* g_user = nullptr;
HMODULE g_client = nullptr;
HMODULE CallerModule(const void* address) {
  HMODULE module = nullptr;
  GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
      reinterpret_cast<LPCWSTR>(address), &module);
  return module;
}
// A protective CPU metadata budget, not a maximum NPC count. Overflow is explicit.
constexpr size_t MaxThreadRanges = (8 * 1024 * 1024) / sizeof(rg_instance_owner);
// CPU evidence owns its payload through append/flush/draw. Never read a later
// skinning sample back into an earlier batch, even when its CPU draw runs late.
struct SkinRecord {
  const void* component = nullptr;
  const void* sourceComponent=nullptr;const void* sourceRig=nullptr;
  rg_skinning_sample info{};
  std::vector<rg_skinning_bone> bones;
  std::vector<rg_skinning_pose_joint> sourcePose;
  std::vector<float> palette;
  // Immutable version chain; append freezes its head, never a later update.
  std::shared_ptr<const SkinRecord> previous;
  std::array<uintptr_t,18> sourceIdentity{};
  size_t bytes = 0;
};
struct SkinEvidence {
  std::shared_ptr<const SkinRecord> record;
  std::array<double,12> world{};
  std::shared_ptr<const rg_skinning_world> skeletonWorld;
};
std::atomic<size_t> g_skinBytes = 0;
constexpr size_t SkinCpuBudget = RG_SKINNING_CPU_BUDGET_BYTES;
constexpr size_t SkinGpuBudget = RG_SKINNING_GPU_BUDGET_BYTES;
std::mutex g_skinMutex;
std::unordered_set<const void*> g_skinEntities;
size_t g_skinEntityBytes=0;
std::unordered_map<const void*,std::shared_ptr<const SkinRecord>> g_skinRecords;
std::unordered_map<const void*,std::shared_ptr<const SkinRecord>> g_skinHistory;
std::atomic<uint64_t> g_skinEpoch = 0;
uint64_t g_skinSequence = 0;
std::atomic<bool> g_skinReady = false, g_skinWatching = false, g_skinGathering = false;
std::atomic<uint64_t> g_skinOverflowEpoch = 0, g_skinErrorEpoch = 0;
std::atomic<uint64_t> g_skinCpuOverflowEpoch=0,g_skinGpuOverflowEpoch=0,g_skinOtherOverflowEpoch=0;
std::atomic<uint32_t> g_skinReaders = 0;
// Serialize budget admission and error publication with window closure. Native
// callbacks may finish later, but can neither reserve nor fail a closed watch.
std::mutex g_skinAccountingMutex;
bool g_skinAccountingOpen = false;
struct SkinGpuFailure {
  uint64_t gpuAllocation=0, readbackAllocation=0, readbackMap=0, allocationInfo=0, pipelineSetup=0;
  uint64_t firstFrame=0, firstDraw=0;
  uint32_t firstReason=0;
  int32_t firstHresult=0;
} g_skinGpuFailures;
void MarkSkinFailure(std::atomic<uint64_t>& failure,uint64_t epoch) {
  auto previous=failure.load();
  while(previous<epoch && !failure.compare_exchange_weak(previous,epoch)) {}
}
void MarkSkinOverflowLocked(uint64_t epoch,uint32_t reason) {
  if(!g_skinAccountingOpen || !epoch || epoch!=g_skinEpoch)return;
  if(reason==RG_SKIN_OVERFLOW_CPU_BUDGET)MarkSkinFailure(g_skinCpuOverflowEpoch,epoch);
  else if(reason==RG_SKIN_OVERFLOW_GPU_BUDGET)MarkSkinFailure(g_skinGpuOverflowEpoch,epoch);
  else MarkSkinFailure(g_skinOtherOverflowEpoch,epoch);
  MarkSkinFailure(g_skinOverflowEpoch,epoch);
}
void MarkSkinOverflow(uint64_t epoch,uint32_t reason=RG_SKIN_OVERFLOW_ALLOCATION_OR_LIMIT) {
  std::lock_guard lock(g_skinAccountingMutex);
  MarkSkinOverflowLocked(epoch,reason);
}
void MarkSkinError(uint64_t epoch) {
  std::lock_guard lock(g_skinAccountingMutex);
  if(g_skinAccountingOpen && epoch && epoch==g_skinEpoch)MarkSkinFailure(g_skinErrorEpoch,epoch);
}
// Call with g_skinMutex held. A registration failure can be reported before
// gathering starts, while an epoch closed by window(0) is immutable.
uint64_t BeginSkinAccounting(bool open) {
  std::lock_guard lock(g_skinAccountingMutex);
  g_skinWatching=false;g_skinGathering=false;
  g_skinAccountingOpen=open;
  g_skinGpuFailures={};
  return ++g_skinEpoch;
}
void CloseSkinAccounting() {
  std::lock_guard lock(g_skinAccountingMutex);
  g_skinGathering=false;
  g_skinAccountingOpen=false;
}
void MarkOwnerError(uint64_t window) {MarkSkinFailure(g_ownerErrorWindow,window);}
bool OwnerBroken() {const auto window=g_ownerWindow.load();return window && g_ownerErrorWindow==window;}
bool SkinOverflow() {const auto epoch=g_skinEpoch.load();return epoch && g_skinOverflowEpoch==epoch;}
bool SkinError() {const auto epoch=g_skinEpoch.load();return epoch && g_skinErrorEpoch==epoch;}
// Enter only under g_skinMutex after checking the watch. The engine's original
// update runs outside the borrow, so retirement never waits for that call.
struct SkinReadScope {
  bool active=false;
  void enter() {g_skinReaders.fetch_add(1);active=true;}
  void leave() {if(active){g_skinReaders.fetch_sub(1);active=false;}}
  ~SkinReadScope() {leave();}
};
struct PaletteEvidence {
  instance_mask::PaletteCopy copy;
  std::shared_ptr<const SkinRecord> record, selected;
  std::array<double,12> world{};
  rg_skinning_world skeletonWorld{};
  rg_skinning_world referenceWorld{};
  bool hasWorldReference=false,worldConflict=false,sourcePoseAmbiguous=false;
  uint64_t frame=0,draw=0,evidenceDraw=0,ownerGeneration=0;
  std::vector<rg_skinning_attempt> attempts;
  size_t cpuReserved=0;
  ~PaletteEvidence() {
    if(copy.reservation)gpu_assets::retire_palette(copy.reservation,copy.gpu,copy.readback,copy.instance);
    g_skinBytes.fetch_sub(cpuReserved);
  }
};
std::unordered_map<uint64_t,std::vector<std::unique_ptr<PaletteEvidence>>> g_gpuEvidence;
std::unordered_map<uint64_t,std::unordered_map<uint64_t,PaletteEvidence*>> g_gpuSeen;

// Certificates may come from different native update paths, but their source
// and complete source/local transforms must agree. Missing evidence is not a conflict.
bool SameWorldCertificate(const rg_skinning_world& a,const rg_skinning_world& b) {
  return a.source_component_id==b.source_component_id && a.source_rig_path_hash==b.source_rig_path_hash &&
    !std::memcmp(a.source_world,b.source_world,sizeof a.source_world) &&
    !std::memcmp(a.source_position_fixed,b.source_position_fixed,sizeof a.source_position_fixed) &&
    !std::memcmp(a.source_rotation,b.source_rotation,sizeof a.source_rotation) &&
    !std::memcmp(a.local_position_fixed,b.local_position_fixed,sizeof a.local_position_fixed) &&
    !std::memcmp(a.local_rotation,b.local_rotation,sizeof a.local_rotation);
}
void AttemptWorld(rg_skinning_attempt& attempt,const rg_skinning_world* world) {
  if(!world)return;
  attempt.world_status=world->status;attempt.world_observation_status=world->observation_status;
  attempt.world_update_path=world->update_path;attempt.world_binding_kind=world->binding_kind;
  attempt.attachment_flags=world->attachment_flags;attempt.attachment_flags_observed=world->attachment_flags_observed;
  attempt.world_publication_sequence=world->publication_sequence;attempt.world_consumption_sequence=world->consumption_sequence;
}

// Charge every retained version, including failed-update metadata. Never evict
// versions silently: exhaustion rejects the capture. Flatten chain destruction
// to avoid recursion when an observation window contains many updates.
bool TryReserveSkinBytes(size_t bytes) {
  auto used=g_skinBytes.load();
  while(used<=SkinCpuBudget && bytes<=SkinCpuBudget-used)
    if(g_skinBytes.compare_exchange_weak(used,used+bytes))return true;
  return false;
}
bool ReserveSkinBytes(size_t bytes,uint64_t epoch) {
  std::lock_guard lock(g_skinAccountingMutex);
  if(!g_skinAccountingOpen || !epoch || epoch!=g_skinEpoch)return false;
  if(TryReserveSkinBytes(bytes))return true;
  MarkSkinOverflowLocked(epoch,RG_SKIN_OVERFLOW_CPU_BUDGET);return false;
}
bool ReserveSkinBytes(size_t bytes) {return ReserveSkinBytes(bytes,g_skinEpoch.load());}

// g_skinMutex held. Readback failures may also be reported after the draw
// window is closed, because they concern the already frozen evidence.
void RecordGpuFailure(uint64_t frame,uint64_t draw,uint32_t reason,int32_t hr) {
  auto& failures=g_skinGpuFailures;
  switch(reason) {
    case RG_SKIN_COPY_GPU_ALLOCATION_FAILED:++failures.gpuAllocation;break;
    case RG_SKIN_COPY_READBACK_ALLOCATION_FAILED:++failures.readbackAllocation;break;
    case RG_SKIN_COPY_READBACK_MAP_FAILED:
    case RG_SKIN_COPY_READBACK_RESULT_MAP_FAILED:++failures.readbackMap;break;
    case RG_SKIN_COPY_ALLOCATION_INFO_FAILED:++failures.allocationInfo;break;
    case RG_SKIN_COPY_PIPELINE_UNAVAILABLE:++failures.pipelineSetup;break;
    default:return;
  }
  if(!failures.firstDraw) {
    failures.firstFrame=frame;failures.firstDraw=draw;failures.firstReason=reason;failures.firstHresult=hr;
  }
}
bool SameSkinBones(const std::vector<rg_skinning_bone>& a,const std::vector<rg_skinning_bone>& b) {
  if(a.size()!=b.size())return false;
  for(size_t i=0;i<a.size();++i) {
    if(a[i].name_hash!=b[i].name_hash || a[i].source_index!=b[i].source_index ||
       a[i].mesh_bone!=b[i].mesh_bone || a[i].palette_index!=b[i].palette_index ||
       std::memcmp(a[i].model_position,b[i].model_position,sizeof(a[i].model_position)) ||
       std::memcmp(a[i].model_transform,b[i].model_transform,sizeof(a[i].model_transform)) ||
       std::memcmp(a[i].palette,b[i].palette,sizeof(a[i].palette)))return false;
  }
  return true;
}
bool SameSourcePose(const SkinRecord& a,const SkinRecord& b) {
  static_assert(sizeof(rg_skinning_pose_joint)==64);
  return a.info.source_pose_status==b.info.source_pose_status && a.sourcePose.size()==b.sourcePose.size() &&
    (a.sourcePose.empty() || !std::memcmp(a.sourcePose.data(),b.sourcePose.data(),a.sourcePose.size()*sizeof(rg_skinning_pose_joint)));
}
// Old clients pass the original prefix. Never write the API 11 suffix into it.
constexpr size_t SkinSamplePrefix=offsetof(rg_skinning_sample,source_pose_status);
void CopySkinSamplePrefix(rg_skinning_sample* destination,const rg_skinning_sample& source) {
  const auto bytes=destination->struct_size>=sizeof(source)?sizeof(source):SkinSamplePrefix;
  std::memcpy(destination,&source,bytes);
  destination->struct_size=static_cast<uint32_t>(bytes);
}
void ReleaseSkinRecord(SkinRecord* record) {
  auto previous=std::move(record->previous);
  g_skinBytes.fetch_sub(record->bytes);delete record;
  while(previous && previous.use_count()==1) {
    auto tail=std::move(const_cast<SkinRecord*>(previous.get())->previous);
    previous.reset();previous=std::move(tail);
  }
}

using SkinUpdate = void (*)(void*,void*,void*,void*);
using SkinMap = void* (*)(void*,void*,const void*);
SkinUpdate g_skinUpdate = nullptr;
SkinMap g_skinMap = nullptr;
bool g_skinUpdateAttached = false, g_skinMapAttached = false;
struct SkinWork { const void* object = nullptr; const void* data = nullptr; uint32_t count = 0; bool mapped = false; };
thread_local SkinWork* t_skinWork = nullptr;
using SourceDispatch=void(*)(void*,const void*);
SourceDispatch g_sourceDispatch=nullptr;
bool g_sourceDispatchAttached=false;
std::array<bool,std::size(e250::skinning_candidate::LivePoseCalls)> g_livePoseCallVerified{};
thread_local const void* t_sourceComponent=nullptr;
thread_local const void* t_sourcePose=nullptr;
thread_local bool t_liveSourcePose=false;
thread_local uint64_t t_sourceEpoch=0;
std::unordered_map<const void*,rg_skinning_source> g_skinSources;
size_t g_skinSourceBytes=0;
constexpr size_t SkinRegistrationBytes=128; // Conservative node and bucket allocation per registration.
void ClearSkinSources() {
  decltype(g_skinSources)().swap(g_skinSources);
  g_skinBytes.fetch_sub(g_skinSourceBytes);g_skinSourceBytes=0;
}
void ClearSkinEntities() {
  decltype(g_skinEntities)().swap(g_skinEntities);
  g_skinBytes.fetch_sub(g_skinEntityBytes);g_skinEntityBytes=0;
}
void DispatchSource(void* component,const void* pose) {
  const auto* oldComponent=t_sourceComponent;const auto* oldPose=t_sourcePose;
  const bool oldLive=t_liveSourcePose;
  const auto oldEpoch=t_sourceEpoch;
  t_sourceEpoch=oldComponent?oldEpoch:g_skinEpoch.load();
  t_liveSourcePose=false;
  if(g_skinWatching && g_skinGathering) {
    const auto caller=reinterpret_cast<uintptr_t>(_ReturnAddress());
    for(size_t i=0;i<g_livePoseCallVerified.size();++i)
      t_liveSourcePose |= g_livePoseCallVerified[i] && caller==g_base+e250::skinning_candidate::LivePoseCalls[i]+5;
  }
  t_sourceComponent=component;t_sourcePose=pose;
  g_sourceDispatch(component,pose);
  t_sourceComponent=oldComponent;t_sourcePose=oldPose;t_liveSourcePose=oldLive;t_sourceEpoch=oldEpoch;
}

thread_local std::vector<SkinEvidence> t_drawSkin;
struct Batch {
  uint32_t frame = 0;
  uint64_t hostFrame = 0;
  uint64_t generation = 0;
  std::array<std::vector<rg_instance_owner>, 2> ranges;
  std::array<std::vector<SkinEvidence>, 2> skin;
  std::array<uint32_t, 2> count{};
  uint32_t flags = 0;
};
thread_local std::unordered_map<const void*, Batch> t_batches;
thread_local uint32_t t_frame = 0;
thread_local size_t t_rangeCount = 0;
struct Scope {
  const void* batch = nullptr;
  uint32_t lane = 0;
  bool single = false, valid = false;
  uint32_t frame = 0, count = 0;
  uint64_t hostFrame = 0, generation = 0;
  rg_instance_owner owner{};
  SkinEvidence skin;
};
thread_local Scope t_scope;
thread_local std::vector<rg_instance_owner> t_drawRanges;
thread_local bool t_inCallback = false;
thread_local rg_skinning_draw_status t_drawStatus{sizeof(rg_skinning_draw_status)};
uint32_t EngineFrame() { return *reinterpret_cast<const uint32_t*>(g_base + e250::RenderFrame); }
uint64_t HostFrame() { return gpu_assets::current_frame(); }
// Guard isolated raw copies only; SEH is not a replacement for lifetime tracking.
bool Read(const void* source, void* destination, size_t bytes) {
  __try { std::memcpy(destination, source, bytes); return true; }
  __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
template<class T> bool Field(const void* object, size_t offset, T& value) {
  return object && Read(static_cast<const uint8_t*>(object) + offset, &value, sizeof value);
}

// Native parent binding -> child-local composition -> queued publication ->
// actual render-proxy setter. No inverse/fitted correction and no QPC selection.
struct WorldRaw { int32_t position[3]; uint32_t padding; float rotation[4]; };
struct WorldDescriptor { WorldRaw world; float scale[3]; uint32_t padding; };
static_assert(sizeof(WorldRaw)==32 && sizeof(WorldDescriptor)==48);
static_assert(offsetof(WorldRaw,rotation)==16 && offsetof(WorldDescriptor,scale)==32);
struct WorldPublication {
  uintptr_t proxy=0; const void* component=nullptr; const void* source=nullptr;
  const void* queue=nullptr;uintptr_t entry=0;bool consumed=false;
  uint64_t generation=0,epoch=0,worldGeneration=0;
  WorldDescriptor descriptor{};
  rg_skinning_world proof{};
};
struct ConsumedWorld { WorldPublication publication; std::array<uint32_t,12> raw{}; };
// Indexed by the actual accepted slot, not by an attempted/equal payload.
std::unordered_map<uintptr_t,WorldPublication> g_worldPublications;
struct WorldOwnerState {
  uint64_t queueSerial=0;
  uint32_t queueActive=0,receiveActive=0;
  bool queueOverlap=false,receiveOverlap=false;
};
std::unordered_map<uintptr_t,WorldOwnerState> g_worldOwners;
constexpr size_t WorldMapOverhead=256; // conservative node/bucket allocation charge
uint64_t g_worldQueueSerial=0;
std::atomic<uint32_t> g_worldCalls=0;
std::atomic<bool> g_worldAwaitQuiescence=false;
thread_local const WorldPublication* t_pendingWorld=nullptr;
std::unordered_map<uintptr_t,ConsumedWorld> g_consumedWorld;
size_t g_worldBytes=0;
uint64_t g_worldSequence=0,g_worldConsumption=0,g_worldGeneration=0;
void ClearWorldEvidence() {
  ++g_worldGeneration; // Also invalidates callbacks during source-registration replacement.
  // An older, untracked sender may still enqueue after reset. Admit new evidence
  // only after sender/receiver callbacks have naturally drained; never wait/block here.
  g_worldAwaitQuiescence=g_worldCalls.load()!=0;
  decltype(g_worldPublications)().swap(g_worldPublications);decltype(g_consumedWorld)().swap(g_consumedWorld);
  decltype(g_worldOwners)().swap(g_worldOwners);
  g_skinBytes.fetch_sub(g_worldBytes);g_worldBytes=0;
}
bool SameWorldRaw(const WorldRaw& a,const WorldRaw& b) {
  return !std::memcmp(a.position,b.position,sizeof a.position) &&
         !std::memcmp(a.rotation,b.rotation,sizeof a.rotation);
}
bool SameWorldDescriptor(const WorldDescriptor& a,const WorldDescriptor& b) {
  return SameWorldRaw(a.world,b.world) && !std::memcmp(a.scale,b.scale,sizeof a.scale);
}
bool SourceMatrix(const WorldRaw& raw,double* out) {
  const double x=raw.rotation[0],y=raw.rotation[1],z=raw.rotation[2],w=raw.rotation[3];
  const double norm=x*x+y*y+z*z+w*w;
  if(!std::isfinite(norm) || std::abs(norm-1)>0.00001)return false;
  const double rows[9]={1-2*(y*y+z*z),2*(x*y-z*w),2*(x*z+y*w),
    2*(x*y+z*w),1-2*(x*x+z*z),2*(y*z-x*w),
    2*(x*z-y*w),2*(y*z+x*w),1-2*(x*x+y*y)};
  for(size_t r=0;r<3;++r) {
    for(size_t c=0;c<3;++c)out[r*4+c]=rows[r*3+c];
    out[r*4+3]=double(raw.position[r])/131072.;
  }
  return true;
}
using BindingWorldFn=void(*)(void*,const WorldRaw*);
using ChildWorldFn=void(*)(void*,const WorldRaw*);
using ComposeWorldFn=WorldRaw*(*)(const WorldRaw*,WorldRaw*,const WorldRaw*);
using PublishWorldFn=void(*)(void*,const WorldDescriptor*,const void*,bool);
using PublishSkinnedWorldFn=void(*)(void*,const WorldDescriptor*,const void*,const void*,const void*,bool);
using QueueSubmitFn=bool(*)(void*,const void*);
using ConsumeWorldFn=bool(*)(void*,const void*,const WorldDescriptor*);
BindingWorldFn g_bindingWorld=nullptr;ChildWorldFn g_childWorld=nullptr;
PublishWorldFn g_publishWorld=nullptr;
PublishSkinnedWorldFn g_publishSkinnedWorld=nullptr;
ConsumeWorldFn g_consumeWorld=nullptr;QueueSubmitFn g_queueSubmit=nullptr;
bool g_worldAttached[6]{};
// Incoming runtime attachments, NOT the serialized parentTransform definition.
// Native 405ab8/4056c8 selects transform attachments in [0, component+80).
struct IncomingHeader {
  uintptr_t entries=0;uint32_t capacity=0,count=0;uint16_t incoming=0;
  bool operator==(const IncomingHeader&) const = default;
};
bool ReadIncoming(const void* child,IncomingHeader& h) {
  return Field(child,0x70,h.entries) && Field(child,0x78,h.capacity) && Field(child,0x7c,h.count) &&
    Field(child,0x80,h.incoming) && h.incoming<=h.count && h.count<=h.capacity && h.count<=65536 &&
    (!h.count || (h.entries && h.entries<=UINTPTR_MAX-size_t(h.count)*16));
}
// Decode the native GetType leaf instead of calling arbitrary engine code.
// 4056c8 walks this same RTTI parent chain to ITransformAttachment.
bool IsTransformAttachment(uintptr_t attachment,bool& isTransform) {
  namespace wc=e250::world_candidate;
  uintptr_t vt=0,method=0,type=0,baseType=0;uint8_t code[8]{};
  isTransform=false;
  if(!Field(reinterpret_cast<void*>(attachment),0,vt) || vt<g_base || vt>g_base+e250::ImageSize-16 ||
     !Field(reinterpret_cast<void*>(vt),8,method) || method<g_base || method>g_base+e250::ImageSize-8 ||
     !Read(reinterpret_cast<void*>(method),code,8) || code[0]!=0x48 || code[1]!=0x8b || code[2]!=0x05 || code[7]!=0xc3)return false;
  int32_t delta=0;std::memcpy(&delta,code+3,4);
  const uintptr_t slot=uintptr_t(int64_t(method)+7+delta);
  if(slot<g_base || slot>g_base+e250::ImageSize-8 || !Field(reinterpret_cast<void*>(slot),0,type) ||
     !Field(reinterpret_cast<void*>(g_base+wc::TransformAttachmentType),0,baseType) || !baseType)return false;
  for(uint32_t i=0;i<64 && type;++i) {
    if(type==baseType) {isTransform=true;return true;}
    uintptr_t parent=0;if(!Field(reinterpret_cast<void*>(type),0x10,parent) || parent==type)return false;type=parent;
  }
  return !type;
}
struct ChildWorldWork {
  const void* child=nullptr;const void* source=nullptr;const void* sourceRig=nullptr;
  IncomingHeader incoming{};uint32_t attachmentIndex=0;
  uintptr_t attachment[2]{},ends[4]{},vtable=0;uint8_t flags=0;
  WorldRaw sourceWorld{},local{},resolved{},composed{};
  rg_skinning_world proof{};uint64_t epoch=0,worldGeneration=0;bool composedValid=false;
};
thread_local ChildWorldWork* t_childWorld=nullptr;
thread_local uint64_t t_worldEpoch=0;
thread_local uint32_t t_worldDepth=0;
// Count update/sender callbacks too: source replacement invalidates in-flight
// work and waits passively for native callbacks to drain before admitting evidence.
struct WorldCallScope {
  WorldCallScope() {
    if(!t_worldDepth++)t_worldEpoch=g_skinEpoch.load();
    g_worldCalls.fetch_add(1);
  }
  ~WorldCallScope() {
    if(g_worldCalls.fetch_sub(1)==1 && g_worldAwaitQuiescence) {
      try {std::lock_guard lock(g_skinMutex);if(!g_worldCalls.load())g_worldAwaitQuiescence=false;}
      catch(...) {MarkSkinError(t_worldEpoch);}
    }
    if(!--t_worldDepth)t_worldEpoch=0;
  }
};
bool AttachmentStable(const ChildWorldWork& w) {
  IncomingHeader h;uintptr_t row[2]{},ends[4]{},vt=0;uint8_t flags=0;
  return ReadIncoming(w.child,h) && h==w.incoming &&
    Read(reinterpret_cast<void*>(h.entries+size_t(w.attachmentIndex)*16),row,sizeof row) &&
    !std::memcmp(row,w.attachment,sizeof row) && Field(reinterpret_cast<void*>(row[0]),0,vt) && vt==w.vtable &&
    Field(reinterpret_cast<void*>(row[0]),0x30,ends) && !std::memcmp(ends,w.ends,sizeof ends) &&
    Field(reinterpret_cast<void*>(row[0]),0x50,flags) && flags==w.flags;
}
uint32_t UpdatePath(const void* caller,bool bindingUpdate) {
  namespace wc=e250::world_candidate;
  const auto at=reinterpret_cast<uintptr_t>(caller)-g_base;
  if(!bindingUpdate)return at==wc::ChildReturn?1:at==wc::RootChildCall+5?2:0;
  for(size_t i=0;i<std::size(wc::BindingCalls);++i)if(at==wc::BindingCalls[i]+5)return uint32_t(i)+3;
  return at==wc::ExplicitWorldCall+5?8:0;
}
// Recover ONLY the audited caller's nonvolatile registers through Windows x64
// unwind metadata. No breakpoint, stack mutation or shared resolver detour.
// Reading a frame by guessed offsets from our own RBP would be incorrect.
bool WorldCallerContext(uintptr_t expected,CONTEXT& result) {
  __try {
    CONTEXT c{};RtlCaptureContext(&c);ULONG_PTR low=0,high=0;GetCurrentThreadStackLimits(&low,&high);
    for(uint32_t i=0;i<24;++i) {
      if(c.Rsp<low || c.Rsp>high-sizeof(uintptr_t))return false;
      if(c.Rip==expected) {result=c;return true;}
      const auto previous=c.Rsp;DWORD64 image=0,establisher=0;PVOID data=nullptr;
      const auto entry=RtlLookupFunctionEntry(c.Rip,&image,nullptr);
      if(entry)RtlVirtualUnwind(UNW_FLAG_NHANDLER,image,c.Rip,entry,&c,&data,&establisher,nullptr);
      else {c.Rip=*reinterpret_cast<const uintptr_t*>(c.Rsp);c.Rsp+=sizeof(uintptr_t);}
      if(c.Rsp<=previous)return false;
    }
  } __except(EXCEPTION_EXECUTE_HANDLER) {return false;}
  return false;
}
struct NativeBindingUse { uintptr_t attachment=0,source=0,child=0,output=0; };
bool ReadNativeBindingUse(uint32_t path,NativeBindingUse& use) {
  namespace wc=e250::world_candidate;
  const uintptr_t expected=path==1?wc::ChildReturn:path>=3 && path<=7?wc::BindingCalls[path-3]+5:0;
  if(!expected)return false;
  CONTEXT c{};if(!WorldCallerContext(g_base+expected,c))return false;
  if(path==1) {
    use.source=c.Rdi;use.output=c.Rbp-0x20;
    return Field(reinterpret_cast<void*>(c.Rbp-0x30),0,use.attachment) && Field(reinterpret_cast<void*>(c.Rbp-0x40),0,use.child);
  }
  if(path==3) {
    use.output=c.Rbp-0x20;
    return Field(reinterpret_cast<void*>(c.Rdi),0,use.child) && Field(reinterpret_cast<void*>(c.Rdi),0x10,use.source) &&
      Field(reinterpret_cast<void*>(c.Rdi),0x18,use.attachment);
  }
  if(path==6) {
    use.child=c.Rbx;use.output=c.Rbp-0x20;
    return Field(reinterpret_cast<void*>(c.Rbp-0x30),0,use.attachment) && Field(reinterpret_cast<void*>(c.Rbp-0x40),0,use.source);
  }
  use.attachment=path==5?c.Rbx:c.Rdi;use.child=path==5?c.Rdi:c.Rbx;use.output=c.Rsp+0x30;
  return Field(reinterpret_cast<void*>(c.Rsi),0,use.source);
}
void PrepareChildWorld(ChildWorldWork& w,const WorldRaw* resolved,uint32_t path) {
  namespace wc=e250::world_candidate;
  std::lock_guard lock(g_skinMutex);
  if(t_worldEpoch!=g_skinEpoch || !g_skinWatching || !g_skinGathering)return;
  const void* entity=nullptr;
  if(!Field(w.child,0x50,entity) || !g_skinEntities.contains(entity))return;
  w.epoch=g_skinEpoch;w.worldGeneration=g_worldGeneration;w.proof.update_path=path;
  auto reject=[&](uint32_t reason){w.proof.status=reason;};
  if(!path || path==8) {reject(14);return;}
  // 329555 applies the entity root world without invoking a transform resolver.
  // Observe it, but never infer a binding certificate from equal numeric output.
  if(path==2) {reject(46);return;}
  NativeBindingUse native;
  if(!ReadNativeBindingUse(path,native)) {reject(47);return;}
  if(native.child!=reinterpret_cast<uintptr_t>(w.child) || native.output!=reinterpret_cast<uintptr_t>(resolved)) {reject(49);return;}
  if(!ReadIncoming(w.child,w.incoming)) {reject(16);return;}
  uint32_t matches=0;
  for(uint32_t i=0;i<w.incoming.incoming;++i) {
    uintptr_t row[2]{};bool transform=false;uint32_t strong=0;
    if(!Read(reinterpret_cast<void*>(w.incoming.entries+size_t(i)*16),row,sizeof row)) {reject(16);return;}
    // Several attachments are allowed. Select by the ACTUAL native call,
    // never by a coincidentally equal world or by ordering unrelated bindings.
    if(row[0]!=native.attachment)continue;
    if(!row[1] || !Field(reinterpret_cast<void*>(row[1]),0,strong) || !strong) {reject(18);return;}
    if(!IsTransformAttachment(row[0],transform)) {reject(16);return;}
    if(!transform) {reject(22);return;}
    ++matches;w.attachmentIndex=i;std::copy_n(row,2,w.attachment);
  }
  if(!matches) {reject(15);return;}
  if(matches!=1) {reject(43);return;}
  const auto* attachment=reinterpret_cast<const void*>(w.attachment[0]);uintptr_t resolver=0;
  if(!Field(attachment,0,w.vtable) || !Field(attachment,0x30,w.ends) || !Field(attachment,0x50,w.flags) ||
     !Field(reinterpret_cast<void*>(w.vtable),0xd8,resolver)) {reject(16);return;}
  w.proof.attachment_flags=w.flags;w.proof.attachment_flags_observed=1;
  w.proof.binding_kind=w.vtable==g_base+wc::DirectBindingVtable && resolver==g_base+wc::DirectResolver?1:
    w.vtable==g_base+wc::SlotBindingVtable && resolver==g_base+wc::SlotResolver?2:3;
  if(native.attachment!=w.attachment[0] || native.source!=w.ends[0]) {reject(48);return;}
  if(reinterpret_cast<const void*>(w.ends[2])!=w.child) {reject(17);return;}
  for(auto control:{w.ends[1],w.ends[3]}) {
    uint32_t strong=0;if(!control || !Field(reinterpret_cast<void*>(control),0,strong) || !strong) {reject(18);return;}
  }
  // These bits filter construction of the recursive propagation cache (403fd4).
  // They do NOT veto an already executed resolver call in 329460/other callers.
  // Admission here is the audited native call + exact attachment/source/output,
  // not a guessed "active" bit. AttachmentStable still checks the whole byte.
  w.source=reinterpret_cast<const void*>(w.ends[0]);
  const auto source=g_skinSources.find(w.source);
  if(source==g_skinSources.end()) {reject(19);return;}
  w.sourceRig=source->second.rig;w.proof.source_component_id=source->second.component_id;
  w.proof.source_rig_path_hash=source->second.rig_path_hash;
  const void* token=nullptr;const void* rig=nullptr;uint64_t id=0,pathHash=0;
  if(!Field(w.source,0x60,id) || id!=source->second.component_id ||
     !Field(w.source,0x138,pathHash) || pathHash!=source->second.rig_path_hash ||
     !Field(w.source,0x140,token) || !token || !Field(token,0x28,rig) || rig!=w.sourceRig) {reject(20);return;}
  // Slot/other resolvers are explicitly unavailable: equal output by coincidence
  // does not qualify them as a direct source-world binding.
  if(w.proof.binding_kind!=1) {reject(w.proof.binding_kind==2?21:22);return;}
  if(!Field(w.source,0xe0,w.sourceWorld) || !Field(w.child,0xc0,w.local) ||
     !Read(resolved,&w.resolved,sizeof w.resolved)) {reject(16);return;}
  if(!SameWorldRaw(w.sourceWorld,w.resolved)) {reject(23);return;}
  if(!SourceMatrix(w.sourceWorld,w.proof.source_world)) {reject(24);return;}
  const auto compose=reinterpret_cast<ComposeWorldFn>(g_base+wc::ComposeWorld);
  w.composedValid=compose(&w.resolved,&w.composed,&w.local)==&w.composed;
  if(!w.composedValid) {reject(25);return;}
  if(!AttachmentStable(w)) {reject(34);return;}
  std::copy_n(w.sourceWorld.position,3,w.proof.source_position_fixed);
  std::copy_n(w.sourceWorld.rotation,4,w.proof.source_rotation);
  std::copy_n(w.local.position,3,w.proof.local_position_fixed);
  std::copy_n(w.local.rotation,4,w.proof.local_rotation);
  w.proof.status=2;
}
void RunWorldUpdate(void* child,const WorldRaw* resolved,uint32_t path,ChildWorldFn original) {
  if(!g_skinWatching || !g_skinGathering) {original(child,resolved);return;}
  WorldCallScope call;ChildWorldWork work;work.child=child;
  try {PrepareChildWorld(work,resolved,path);}catch(...) {MarkSkinError(t_worldEpoch);work.proof.status=16;}
  if(!work.epoch) {original(child,resolved);return;}
  struct Context {
    ChildWorldWork* old;
    explicit Context(ChildWorldWork* work):old(t_childWorld) {t_childWorld=work;}
    ~Context() {t_childWorld=old;}
  } context(&work);
  original(child,resolved); // publishes synchronously; no engine calls under our mutex
}
void ChildWorld(void* child,const WorldRaw* resolved) {
  RunWorldUpdate(child,resolved,UpdatePath(_ReturnAddress(),false),g_childWorld);
}
void BindingWorld(void* child,const WorldRaw* resolved) {
  RunWorldUpdate(child,resolved,UpdatePath(_ReturnAddress(),true),g_bindingWorld);
}
WorldPublication PrepareWorldPublication(void* queue,void* proxy,const WorldDescriptor* descriptor) {
  WorldPublication value;rg_instance_owner owner{};
  bool skinned=false;
  if(!mesh_proxy::copy_instance_owner(reinterpret_cast<uintptr_t>(proxy),&owner,&skinned) || !owner.status || !skinned)return value;
  try {
    std::lock_guard lock(g_skinMutex);
    if(t_worldEpoch!=g_skinEpoch || !g_skinWatching || !g_skinGathering || !g_skinEntities.contains(owner.entity))return value;
    value.queue=queue;value.proxy=reinterpret_cast<uintptr_t>(proxy);value.component=owner.component;
    value.generation=owner.owner_generation;value.epoch=g_skinEpoch;value.worldGeneration=g_worldGeneration;
    value.proof.status=26;
    if(!Read(descriptor,&value.descriptor,sizeof value.descriptor)) {MarkSkinError(t_worldEpoch);value.proof.status=16;return value;}
    const auto* work=t_childWorld;
    if(!work)return value;
    value.proof.update_path=work->proof.update_path;value.proof.binding_kind=work->proof.binding_kind;
    if(work->child!=owner.component) {value.proof.status=27;return value;}
    if(work->epoch!=g_skinEpoch) {value.proof.status=28;return value;}
    if(work->worldGeneration!=g_worldGeneration) {value.proof.status=29;return value;}
    value.source=work->source;value.proof=work->proof;
    if(value.proof.status!=2)return value;
    WorldRaw current{},sourceCurrent{},localCurrent{};const void* token=nullptr;const void* rig=nullptr;
    uint64_t sourceId=0,rigPath=0;
    if(!Field(owner.component,0xe0,current))value.proof.status=30;
    else if(!SameWorldRaw(current,work->composed))value.proof.status=31;
    else if(!SameWorldRaw(current,value.descriptor.world))value.proof.status=32;
    else if(!Field(owner.component,0xc0,localCurrent) || !SameWorldRaw(localCurrent,work->local))value.proof.status=33;
    else if(!AttachmentStable(*work))value.proof.status=34;
    else if(!Field(work->source,0xe0,sourceCurrent) || !SameWorldRaw(sourceCurrent,work->sourceWorld))value.proof.status=35;
    else if(!g_skinSources.contains(work->source) || !Field(work->source,0x60,sourceId) || sourceId!=work->proof.source_component_id ||
            !Field(work->source,0x138,rigPath) || rigPath!=work->proof.source_rig_path_hash || !Field(work->source,0x140,token) || !token ||
            !Field(token,0x28,rig) || rig!=work->sourceRig)value.proof.status=20;
    else if(value.descriptor.scale[0]!=1 || value.descriptor.scale[1]!=1 || value.descriptor.scale[2]!=1)value.proof.status=36;
    else value.proof.status=1;
  } catch(const std::bad_alloc&) {MarkSkinOverflow(t_worldEpoch);} catch(...) {MarkSkinError(t_worldEpoch);}
  return value;
}
WorldPublication ObserveWorldPublication(void* handle,const WorldDescriptor* descriptor) {
  if(g_skinWatching && g_skinGathering) {
    void* queue=nullptr;void* proxy=nullptr;
    if(Field(handle,8,queue) && queue && Field(handle,0x10,proxy) && proxy)
      return PrepareWorldPublication(queue,proxy,descriptor);
  }
  return {};
}
void PublishWorld(void* handle,const WorldDescriptor* descriptor,const void* bounds,bool flag) {
  WorldCallScope call;
  const auto pending=ObserveWorldPublication(handle,descriptor);const auto* old=t_pendingWorld;
  t_pendingWorld=pending.epoch?&pending:nullptr;
  g_publishWorld(handle,descriptor,bounds,flag);t_pendingWorld=old;
}
void PublishSkinnedWorld(void* handle,const WorldDescriptor* descriptor,const void* bounds,
                         const void* skinReference,const void* auxiliaryReference,bool flag) {
  WorldCallScope call;
  const auto pending=ObserveWorldPublication(handle,descriptor);const auto* old=t_pendingWorld;
  t_pendingWorld=pending.epoch?&pending:nullptr;
  g_publishSkinnedWorld(handle,descriptor,bounds,skinReference,auxiliaryReference,flag);t_pendingWorld=old;
}
// A slot's proxy handle is cleared by native 32dd84/26117fc after consumption.
// Each queue allocation gets a unique atomic index; concurrent SAME-proxy calls
// are rejected, so another producer cannot supply our apparent admission.
struct WorldQueueHeader { uintptr_t base=0;uint32_t lane=0,count=0,capacity=0; };
bool ReadWorldQueue(const void* queue,WorldQueueHeader& out) {
  namespace wc=e250::world_candidate;
  if(!Field(queue,wc::QueueLane,out.lane) || out.lane>1)return false;
  const size_t at=wc::QueueBuffers+size_t(out.lane)*16;
  uint32_t lane=0,capacity=0;uintptr_t base=0;
  return Field(queue,at,out.base) && out.base && Field(queue,at+12,out.capacity) &&
    out.capacity && out.base<=UINTPTR_MAX-size_t(out.capacity)*wc::QueueStride && Field(queue,wc::QueueCount,out.count) &&
    Field(queue,wc::QueueLane,lane) && lane==out.lane && Field(queue,at,base) && base==out.base &&
    Field(queue,at+12,capacity) && capacity==out.capacity;
}
bool EnsureWorldOwner(uintptr_t proxy) { // g_skinMutex held
  if(g_worldOwners.contains(proxy))return true;
  const size_t charge=sizeof(WorldOwnerState)+WorldMapOverhead;
  if(!ReserveSkinBytes(charge))return false;
  g_worldBytes+=charge;g_worldOwners.emplace(proxy,WorldOwnerState{});return true;
}
bool ObserveQueueWorld(void* queue,const void* packet) {
  uint64_t entryEpoch=0;
  try {
    if(g_skinWatching && g_skinGathering) {
      std::lock_guard lock(g_skinMutex);
      if(t_worldEpoch==g_skinEpoch && g_skinWatching && g_skinGathering && !g_worldAwaitQuiescence)entryEpoch=g_worldGeneration;
    }
  }catch(...) {MarkSkinError(t_worldEpoch);}
  const uint32_t frame=EngineFrame();const uint64_t hostFrame=HostFrame();
  uint64_t epoch=0,serial=0;WorldPublication value;rg_instance_owner owner{};
  bool skinned=false;
  WorldQueueHeader before{};bool snapshot=false;
  uintptr_t proxy=0,skin=0,auxiliary=0,spans[4]{};WorldDescriptor descriptor{};
  std::array<float,8> bounds{};uint8_t flag=0;
  try {
    if(entryEpoch && Field(packet,0,proxy) && proxy &&
       mesh_proxy::copy_instance_owner(proxy,&owner,&skinned) && owner.status && skinned) {
      std::lock_guard lock(g_skinMutex);
      if(entryEpoch==g_worldGeneration && g_skinWatching && g_skinGathering && g_skinEntities.contains(owner.entity) && EnsureWorldOwner(proxy)) {
        epoch=g_worldGeneration;auto& state=g_worldOwners.at(proxy);
        if(!state.queueActive)state.queueOverlap=false;else state.queueOverlap=true;
        ++state.queueActive;serial=state.queueSerial=++g_worldQueueSerial;
        value.proxy=proxy;value.component=owner.component;value.generation=owner.owner_generation;
        value.epoch=g_skinEpoch;value.worldGeneration=epoch;value.queue=queue;value.proof.status=37;
        snapshot=Field(packet,0x10,descriptor) && Field(packet,8,skin) && Field(packet,0x80,auxiliary) &&
          Field(packet,0x60,spans) && Field(packet,0x40,bounds) && Field(packet,0x88,flag) &&
          ReadWorldQueue(queue,before);
        if(snapshot && t_pendingWorld) {
          value.proof.update_path=t_pendingWorld->proof.update_path;value.proof.binding_kind=t_pendingWorld->proof.binding_kind;
          if(t_pendingWorld->epoch!=g_skinEpoch)value.proof.status=38;
          else if(t_pendingWorld->worldGeneration!=epoch)value.proof.status=39;
          else if(t_pendingWorld->queue!=queue)value.proof.status=45;
          else if(t_pendingWorld->proxy!=proxy || t_pendingWorld->component!=owner.component)value.proof.status=40;
          else if(t_pendingWorld->generation!=owner.owner_generation)value.proof.status=41;
          else if(!SameWorldDescriptor(t_pendingWorld->descriptor,descriptor))value.proof.status=42;
          else value=*t_pendingWorld;
        }
        value.descriptor=descriptor;
      }
    }
  }catch(const std::bad_alloc&) {MarkSkinOverflow(t_worldEpoch);}catch(...) {MarkSkinError(t_worldEpoch);}
  // Full original handler, once, no serialization of the engine by our mutex.
  // TRUE also means "identical request skipped" and is never admission proof.
  const bool result=g_queueSubmit(queue,packet);
  if(!epoch)return result;
  WorldQueueHeader after{};
  const bool stable=snapshot && result && EngineFrame()==frame && HostFrame()==hostFrame &&
    ReadWorldQueue(queue,after) && before.lane==after.lane && before.base==after.base &&
    before.capacity==after.capacity && after.count>=before.count &&
    uint64_t(after.count)-before.count<=SkinCpuBudget/e250::world_candidate::QueueStride;
  const bool alive=mesh_proxy::instance_owner_alive(owner);
  try {
    std::lock_guard lock(g_skinMutex);
    if(epoch!=g_worldGeneration)return result; // Never decrement a new window's state.
    auto found=g_worldOwners.find(proxy);if(found==g_worldOwners.end())return result;
    auto& state=found->second;
    if(state.queueActive)--state.queueActive;
    if(!g_skinWatching || !g_skinGathering || !alive || !stable)return result;
    const bool overlap=state.queueOverlap || state.queueSerial!=serial;
    uintptr_t accepted=0;uint32_t matches=0;
    const uint32_t end=std::min(after.count,after.capacity);
    for(uint32_t i=before.count;i<end;++i) {
      const uintptr_t address=after.base+size_t(i)*e250::world_candidate::QueueStride;
      const auto* entry=reinterpret_cast<const void*>(address);
      uintptr_t actualProxy=0;
      if(!Field(entry,0,actualProxy) || actualProxy!=proxy)continue;
      // Slot reuse/overlap cannot retain an older successful certificate.
      const auto previous=g_worldPublications.find(address);
      if(previous!=g_worldPublications.end())previous->second.consumed=true;
      WorldDescriptor actual{};uintptr_t actualSkin=0,actualAuxiliary=0;
      std::array<float,6> actualBounds{};uint32_t count=0;uint8_t actualFlag=0;
      if(overlap || spans[0] || spans[1] || spans[2] || spans[3] ||
         !Field(entry,0x20,actual) || !SameWorldDescriptor(actual,descriptor) ||
         !Field(entry,8,actualSkin) || actualSkin!=skin || !Field(entry,0x10,actualAuxiliary) || actualAuxiliary!=auxiliary ||
         !Field(entry,0x50,actualBounds) || !Field(entry,0x7c,count) || count ||
         !Field(entry,0x68,actualFlag) || actualFlag!=flag)continue;
      bool sameBounds=true;
      for(size_t j=0;j<6;++j)if(std::memcmp(&actualBounds[j],&bounds[j<3?j:j+1],4))sameBounds=false;
      if(!sameBounds)continue;
      accepted=address;++matches;
    }
    // A skipped request has zero matching NEW slots and contributes no record.
    if(matches!=1 || overlap)return result;
    if(!g_worldPublications.contains(accepted)) {
      const size_t charge=sizeof(WorldPublication)+WorldMapOverhead;
      if(!ReserveSkinBytes(charge))return result;g_worldBytes+=charge;
    }
    value.entry=accepted;value.proof.publication_sequence=++g_worldSequence;
    g_worldPublications.insert_or_assign(accepted,value);
  }catch(const std::bad_alloc&) {MarkSkinOverflow(t_worldEpoch);}catch(...) {MarkSkinError(t_worldEpoch);}
  return result;
}
bool QueueWorld(void* queue,const void* packet) {
  WorldCallScope call;
  return ObserveQueueWorld(queue,packet);
}
bool ObserveConsumeWorld(void* proxy,const void* bounds,const WorldDescriptor* descriptor,bool queued) {
  uint64_t entryEpoch=0;
  try {std::lock_guard lock(g_skinMutex);if(t_worldEpoch==g_skinEpoch && g_skinWatching && g_skinGathering && !g_worldAwaitQuiescence)entryEpoch=g_worldGeneration;}
  catch(...) {MarkSkinError(t_worldEpoch);}
  uint64_t epoch=0,sequence=0;rg_instance_owner owner{};ConsumedWorld consumed;
  bool skinned=false;
  consumed.publication.proof.status=queued?6:9;
  WorldDescriptor input{};
  try {
    if(entryEpoch && Read(descriptor,&input,sizeof input) &&
       mesh_proxy::copy_instance_owner(reinterpret_cast<uintptr_t>(proxy),&owner,&skinned) && owner.status && skinned) {
      std::lock_guard lock(g_skinMutex);
      if(entryEpoch==g_worldGeneration && g_skinWatching && g_skinGathering && g_skinEntities.contains(owner.entity) &&
         EnsureWorldOwner(reinterpret_cast<uintptr_t>(proxy))) {
        epoch=g_worldGeneration;sequence=++g_worldConsumption;
        auto& state=g_worldOwners.at(reinterpret_cast<uintptr_t>(proxy));
        if(!state.receiveActive)state.receiveOverlap=false;else state.receiveOverlap=true;
        ++state.receiveActive;
        if(queued) {
          const uintptr_t address=reinterpret_cast<uintptr_t>(descriptor)-e250::world_candidate::QueueWorld;
          auto found=g_worldPublications.find(address);
          if(found!=g_worldPublications.end()) {
            const auto& p=found->second;
            if(!p.consumed && p.epoch==g_skinEpoch && p.worldGeneration==epoch && p.proxy==reinterpret_cast<uintptr_t>(proxy) && p.component==owner.component &&
               p.generation==owner.owner_generation && SameWorldDescriptor(p.descriptor,input))consumed.publication=p;
            // One receipt owns this accepted slot. No later equal-payload search.
            found->second.consumed=true;
          }
        }
        if(state.queueActive || state.receiveOverlap)consumed.publication.proof.status=13;
      }
    }
  }catch(const std::bad_alloc&) {MarkSkinOverflow(t_worldEpoch);}catch(...) {MarkSkinError(t_worldEpoch);}
  const bool result=g_consumeWorld(proxy,bounds,descriptor);
  if(!epoch)return result;
  const bool copied=Read(static_cast<const uint8_t*>(proxy)+0x18,consumed.raw.data(),48);
  const bool alive=mesh_proxy::instance_owner_alive(owner);
  try {
    std::lock_guard lock(g_skinMutex);
    if(epoch!=g_worldGeneration)return result;
    auto state=g_worldOwners.find(reinterpret_cast<uintptr_t>(proxy));
    if(state==g_worldOwners.end())return result;
    if(state->second.receiveActive)--state->second.receiveActive;
    if(!g_skinWatching || !g_skinGathering || !alive)return result;
    if(state->second.receiveOverlap)consumed.publication.proof.status=13;
    if(!copied)consumed.publication.proof.status=12;
    consumed.publication.proof.consumption_sequence=sequence;
    consumed.publication.proof.observation_status=consumed.publication.proof.status;
    const auto key=reinterpret_cast<uintptr_t>(proxy);
    const auto prior=g_consumedWorld.find(key);
    if(prior!=g_consumedWorld.end() && prior->second.publication.proof.consumption_sequence>sequence)return result;
    if(prior==g_consumedWorld.end()) {
      const size_t charge=sizeof(ConsumedWorld)+WorldMapOverhead;
      if(!ReserveSkinBytes(charge))return result;g_worldBytes+=charge;
    }
    g_consumedWorld.insert_or_assign(key,consumed);
  }catch(const std::bad_alloc&) {MarkSkinOverflow(t_worldEpoch);}catch(...) {MarkSkinError(t_worldEpoch);}
  return result;
}

bool ConsumeWorld(void* proxy,const void* bounds,const WorldDescriptor* descriptor) {
  const bool queued=_ReturnAddress()==reinterpret_cast<void*>(g_base+e250::world_candidate::ConsumeReturn);
  WorldCallScope call;
  return ObserveConsumeWorld(proxy,bounds,descriptor,queued);
}

// Verified ordinary/morph paths: the binding owns a COPY of the selected
// inverse-bind array. Its source holder and freshness tokens identify the source;
// full byte comparison additionally checks the constructor's non-override path.
struct SkinSource {
  std::array<uintptr_t,18> identity{};
  uint32_t variant=0;
  std::array<const void*,4> arrays{};
  std::array<uint32_t,4> counts{};
  std::array<std::vector<uint8_t>,4> payload;
  const void* bound = nullptr;
  uint32_t boundCount = 0;
  size_t reserved = 0;
  ~SkinSource() { g_skinBytes.fetch_sub(reserved); }
};
bool SameBytes(const void* address,const void* data,size_t size) {
  std::array<uint8_t,1024> block{};
  for(size_t at=0;at<size;at+=block.size()) {
    const size_t bytes=std::min(block.size(),size-at);
    if(!Read(static_cast<const uint8_t*>(address)+at,block.data(),bytes) ||
       std::memcmp(block.data(),static_cast<const uint8_t*>(data)+at,bytes)!=0) return false;
  }
  return true;
}

struct SkinPoseRange {
  uintptr_t begin=0,end=0;
  bool operator==(const SkinPoseRange&) const = default;
  const void* Data() const { return reinterpret_cast<const void*>(begin); }
  size_t Bytes() const { return end-begin; }
};
struct SkinPoseInput {
  std::array<SkinPoseRange,3> ranges{};
  std::vector<uint64_t> names;
  std::vector<int16_t> parents;
  std::vector<std::array<float,12>> transforms;
  size_t reserved=0;
  uint32_t status=RG_SKIN_POSE_DISPATCH_UNSUPPORTED;
  ~SkinPoseInput() { g_skinBytes.fetch_sub(reserved); }
};
bool ReadSkinPoseRanges(const void* pose,std::array<SkinPoseRange,3>& ranges) {
  namespace sc=e250::skinning_candidate;
  return Field(pose,sc::PoseNames,ranges[0]) && Field(pose,sc::PoseParents,ranges[1]) && Field(pose,sc::PoseModel,ranges[2]);
}
void CopySkinPoseInput(const void* pose,const void* rig,SkinPoseInput& input,uint64_t epoch) {
  if(!t_liveSourcePose)return;
  input.status=RG_SKIN_POSE_LAYOUT_UNSUPPORTED;
  if(!ReadSkinPoseRanges(pose,input.ranges))return;
  constexpr size_t strides[]={sizeof(uint64_t),sizeof(int16_t),sizeof(std::array<float,12>)};
  constexpr size_t MaxJoints=1024;
  std::array<size_t,3> count{};
  size_t bytes=0;
  for(size_t i=0;i<input.ranges.size();++i) {
    const auto& range=input.ranges[i];
    if(!range.begin || range.end<=range.begin || range.Bytes()%strides[i] || range.Bytes()/strides[i]>MaxJoints)return;
    count[i]=range.Bytes()/strides[i];bytes+=range.Bytes();
  }
  // Neither reference span is a live observation, even if a dispatch uses
  // the same name/parent layout and its palette matches such a pose.
  for(const auto offset:e250::skinning_candidate::RigReferencePoses) {
    uintptr_t begin=0;
    uint32_t referenceCount=0;
    if(!Field(rig,offset,begin) || !Field(rig,offset+12,referenceCount) || referenceCount>32768 ||
       (referenceCount && !begin) || begin>UINTPTR_MAX-size_t(referenceCount)*strides[2])return;
    if(referenceCount && input.ranges[2].begin<begin+size_t(referenceCount)*strides[2] && begin<input.ranges[2].end)return;
  }
  // The model span may be shorter than the source hierarchy. Never read or
  // reconstruct anything past the span actually passed by this dispatch.
  if(count[0]!=count[1] || count[2]>count[0] || !ReserveSkinBytes(bytes+input.ranges[0].Bytes(),epoch))return;
  bytes+=input.ranges[0].Bytes(); // Also account for the temporary uniqueness check.
  input.reserved=bytes;
  input.names.resize(count[0]);input.parents.resize(count[1]);input.transforms.resize(count[2]);
  input.status=RG_SKIN_POSE_INPUT_CHANGED;
  if(!Read(input.ranges[0].Data(),input.names.data(),input.ranges[0].Bytes()) ||
     !Read(input.ranges[1].Data(),input.parents.data(),input.ranges[1].Bytes()) ||
     !Read(input.ranges[2].Data(),input.transforms.data(),input.ranges[2].Bytes()))return;
  auto sorted=input.names;
  std::ranges::sort(sorted);
  if(std::adjacent_find(std::upper_bound(sorted.begin(),sorted.end(),0),sorted.end())!=sorted.end()) {
    input.status=RG_SKIN_POSE_LAYOUT_UNSUPPORTED;return;
  }
  input.status=RG_SKIN_POSE_MATCHED;
}
void FinishSkinPoseInput(const void* pose,const SkinPoseInput& input,const std::vector<uint64_t>& referenceNames,
                         bool referenceNamesKnown,SkinRecord& record) {
  record.info.source_pose_status=input.status;
  if(input.status!=RG_SKIN_POSE_MATCHED)return;
  record.info.source_pose_status=RG_SKIN_POSE_INPUT_CHANGED;
  std::array<SkinPoseRange,3> after{};
  if(!referenceNamesKnown || !ReadSkinPoseRanges(pose,after) || after!=input.ranges ||
     !SameBytes(after[0].Data(),input.names.data(),after[0].Bytes()) ||
     !SameBytes(after[1].Data(),input.parents.data(),after[1].Bytes()) ||
     !SameBytes(after[2].Data(),input.transforms.data(),after[2].Bytes()) ||
     !ReadSkinPoseRanges(pose,after) || after!=input.ranges)return;
  for(const auto& bone:record.bones) {
    if(bone.source_index>=input.transforms.size() || input.names[bone.source_index]!=bone.name_hash ||
       std::memcmp(input.transforms[bone.source_index].data(),bone.model_transform,sizeof bone.model_transform))return;
  }
  const size_t bytes=input.transforms.size()*sizeof(rg_skinning_pose_joint);
  if(!ReserveSkinBytes(bytes,record.info.watch_epoch))return;
  record.bytes+=bytes;
  record.sourcePose.reserve(input.transforms.size());
  for(size_t i=0;i<input.transforms.size();++i) {
    const auto& transform=input.transforms[i];
    const auto parent=input.parents[i];
    const auto name=input.names[i];
    if(!name || parent < -1 || parent>=static_cast<int>(input.names.size()) || parent==static_cast<int>(i) ||
       (parent>=0 && !input.names[parent]) || !std::ranges::all_of(transform,[](float n){return std::isfinite(n);}) ||
       std::find(referenceNames.begin(),referenceNames.end(),name)!=referenceNames.end())continue;
    const double rotationLength=double(transform[4])*transform[4]+double(transform[5])*transform[5]+
      double(transform[6])*transform[6]+double(transform[7])*transform[7];
    if(rotationLength<0.99 || rotationLength>1.01)continue;
    rg_skinning_pose_joint joint{name,parent<0?0:input.names[parent],{}};
    std::copy(transform.begin(),transform.end(),joint.model_transform);
    record.sourcePose.push_back(joint);
  }
  if(!record.sourcePose.empty())record.info.source_pose_status=RG_SKIN_POSE_MATCHED;
}
bool CopySkinSource(const void* component,const void* binding,const void* pose,
                    SkinSource& source,rg_skinning_sample& result,uint64_t epoch) {
  namespace sc=e250::skinning_candidate;
  const void *vtable=nullptr,*holderMethod=nullptr,*bindingMethod=nullptr;
  result.binding_reason=RG_SKIN_SOURCE_UNAVAILABLE;
  if(!Field(component,0,vtable) || !Field(vtable,0x2a0,holderMethod) ||
     !Field(vtable,0x2c0,bindingMethod)) return false;
  result.binding_reason=RG_SKIN_UNSUPPORTED_CREATOR_OR_OVERRIDE;
  const bool ordinary=holderMethod==reinterpret_cast<const void*>(g_base+sc::SourceHolderMethod) &&
    bindingMethod==reinterpret_cast<const void*>(g_base+sc::DefaultBindingMethod);
  const bool morph=holderMethod==reinterpret_cast<const void*>(g_base+sc::MorphHolderMethod) &&
    bindingMethod==reinterpret_cast<const void*>(g_base+sc::MorphBindingMethod) &&
    vtable==reinterpret_cast<const void*>(g_base+sc::MorphComponentVtable);
  if(!ordinary && !morph)return false;
  source.variant=morph?1:0;
  result.binding_reason=RG_SKIN_SOURCE_UNAVAILABLE;
  auto& id=source.identity;
  if(!Field(component,0x198,id[0]) || !id[0] || !Field(component,0x1a0,id[1]) || !id[1] ||
     !Field(component,0x1a8,id[2]) || id[2]!=reinterpret_cast<uintptr_t>(binding) ||
     !Field(component,0x1b0,id[3]) || !id[3])return false;
  if(ordinary) {
    if(!Field(component,0x200,id[4]) || !id[4] || !Field(component,0x208,id[5]) || !id[5])return false;
  } else {
    // Passive ResourceToken access only: never call Get/Resolve/Fetch here.
    const void *morphMesh=nullptr,*token=nullptr; uint32_t overrideCount=0;
    if(!Field(component,0x208,morphMesh) || !morphMesh ||
       !Field(morphMesh,0x68,token) || !token || !Field(token,0x28,id[4]) || !id[4] ||
       !Field(token,0x30,id[5]) || !id[5] || !Field(component,0x210,id[12]) ||
       !Field(component,0x2f8,id[13]) || !Field(component,0x304,overrideCount))return false;
    id[14]=overrideCount;
    id[15]=reinterpret_cast<uintptr_t>(morphMesh);id[16]=reinterpret_cast<uintptr_t>(token);
    id[17]=1;
  }
  const auto* holder=reinterpret_cast<const void*>(id[0]);
  uintptr_t asset=0,control=0;
  result.binding_reason=RG_SKIN_SOURCE_ASSET_MISMATCH;
  if(!Field(holder,0,asset) || !Field(holder,8,control) || asset!=id[4] || control!=id[5]) return false;
  result.binding_checks|=1;
  result.binding_reason=RG_SKIN_STALE_BINDING;
  if(!Field(holder,0x10,id[6]) || !Field(binding,0x50,id[7]) || id[6]!=id[7] ||
     !Field(pose,0x30,id[8]) || !Field(binding,0x48,id[9]) || id[8]!=id[9]) return false;
  result.binding_checks|=2;
  id[10]=reinterpret_cast<uintptr_t>(vtable); id[11]=reinterpret_cast<uintptr_t>(pose);
  const auto* mesh=reinterpret_cast<const void*>(asset);
  result.binding_reason=RG_SKIN_SOURCE_ARRAYS_UNSUPPORTED;
  constexpr size_t offsets[]={0x80,0x90,0xa0,0xb0};
  constexpr size_t strides[]={8,64,4,1};
  size_t bytes=0;
  for(size_t i=0;i<4;++i) {
    if(!Field(mesh,offsets[i],source.arrays[i]) || !Field(mesh,offsets[i]+12,source.counts[i]) ||
       source.counts[i]>2048 || (source.counts[i] && !source.arrays[i])) return false;
    bytes+=size_t(source.counts[i])*strides[i];
  }
  if(morph && id[14]) {
    if(id[14]>2048 || id[14]!=source.counts[0] || !id[13])return false;
    source.arrays[1]=reinterpret_cast<const void*>(id[13]); source.counts[1]=static_cast<uint32_t>(id[14]);
    bytes=0;for(size_t i=0;i<4;++i)bytes+=size_t(source.counts[i])*strides[i];
  }
  result.source_matrix_count=source.counts[1];
  if(!source.counts[0] || source.counts[0]!=source.counts[1] ||
     !Field(binding,0,source.bound) || !source.bound ||
     !Field(binding,12,source.boundCount)) return false;
  result.binding_matrix_count=source.boundCount;
  if(source.boundCount!=source.counts[1]) return false;
  // Transient source copies participate in the same global evidence budget.
  if(!ReserveSkinBytes(bytes,epoch)) {
    result.status=3; result.binding_reason=RG_SKIN_SOURCE_BUDGET; return false;
  }
  source.reserved=bytes;
  uint64_t hash=0xcbf29ce484222325ull;
  for(size_t i=0;i<4;++i) {
    auto& copy=source.payload[i]; copy.resize(size_t(source.counts[i])*strides[i]);
    if(!copy.empty() && !Read(source.arrays[i],copy.data(),copy.size())) return false;
    for(uint8_t byte:copy) { hash^=byte; hash*=0x100000001b3ull; }
  }
  result.binding_reason=RG_SKIN_SOURCE_FINGERPRINT_MISMATCH;
  if(hash!=id[6]) return false;
  result.binding_checks|=4;
  result.binding_reason=RG_SKIN_MATRIX_COPY_MISMATCH;
  if(!SameBytes(source.bound,source.payload[1].data(),source.payload[1].size())) return false;
  result.binding_checks|=8;
  result.binding_reason=RG_SKIN_BINDING_OK;
  return true;
}
bool StableSkinSource(const void* component,const void* binding,const void* pose,
                      const SkinSource& before,rg_skinning_sample& result) {
  SkinSource after;
  rg_skinning_sample check{};
  const bool same=CopySkinSource(component,binding,pose,after,check,result.watch_epoch) &&
    before.identity==after.identity && before.arrays==after.arrays && before.counts==after.counts &&
    before.bound==after.bound && before.boundCount==after.boundCount && before.payload==after.payload;
  if(!same) {
    result.binding_reason=check.status==3?RG_SKIN_SOURCE_BUDGET:RG_SKIN_SOURCE_CHANGED;
    if(check.status==3)result.status=3;
    return false;
  }
  result.binding_checks|=16;
  return true;
}

// 298f4c builds model-space columns from QS; 299d80 multiplies model *
// inverse-bind (CMesh column-major), and 298ee0 stores three row-major float4.
// This closes the gap between a later copied QS and the already computed palette.
bool PosePaletteMatches(const rg_skinning_bone& bone,const SkinSource& source,double& maximum) {
  std::array<float,16> inverse{};
  if(size_t(bone.mesh_bone)*64+64>source.payload[1].size())return false;
  std::memcpy(inverse.data(),source.payload[1].data()+size_t(bone.mesh_bone)*64,64);
  const auto* qs=bone.model_transform;
  const double x=qs[4],y=qs[5],z=qs[6],w=qs[7];
  const double sx=qs[8],sy=qs[9],sz=qs[10];
  const double model[3][4]={
    {(1-2*(y*y+z*z))*sx,2*(x*y-z*w)*sy,2*(x*z+y*w)*sz,qs[0]},
    {2*(x*y+z*w)*sx,(1-2*(x*x+z*z))*sy,2*(y*z-x*w)*sz,qs[1]},
    {2*(x*z-y*w)*sx,2*(y*z+x*w)*sy,(1-2*(x*x+y*y))*sz,qs[2]}};
  bool valid=true;
  for(size_t row=0;row<3;++row)for(size_t col=0;col<4;++col) {
    double value=0,magnitude=0;
    for(size_t k=0;k<4;++k) {const double term=model[row][k]*inverse[col*4+k];value+=term;magnitude+=std::abs(term);}
    const double error=std::abs(value-bone.palette[row*4+col]);
    // Conservative float arithmetic envelope for QS construction + dot4, not
    // a visual/pixel-distance threshold. The independent GPU match is bitwise.
    const double bound=64*double(std::numeric_limits<float>::epsilon())*(1+magnitude);
    valid=valid && std::isfinite(error) && error<=bound;
    if(std::isfinite(error))maximum=std::max(maximum,error);
  }
  return valid;
}

void* MapSkin(void* object, void* output, const void* descriptor) {
  auto* result = g_skinMap(object,output,descriptor);
  if (t_skinWork && t_skinWork->object == object) {
    t_skinWork->mapped = true;
    if (!Field(output,0,t_skinWork->data) || !Field(output,8,t_skinWork->count))
      t_skinWork->data = nullptr;
  }
  return result;
}
// Capture after the real skinner fills the mapped palette. The original runs
// once and unconditionally; exceptions in our copies never unwind into the game.
void UpdateSkin(void* component,void* argument,void* binding,void* pose) {
  SkinWork work;
  uint64_t epoch = 0;
  const auto entryEpoch=g_skinEpoch.load();
  SkinReadScope readers;
  rg_skinning_source sourceRegistration{};
  const void* entity = nullptr;
  SkinPoseInput sourcePose;
  try {
    if (g_skinWatching && g_skinGathering && Field(component,0x50,entity)) {
      std::lock_guard lock(g_skinMutex);
      if (entryEpoch==g_skinEpoch && (!t_sourceComponent || t_sourceEpoch==entryEpoch) &&
          g_skinWatching && g_skinGathering && g_skinEntities.contains(entity)) {
        epoch = entryEpoch;
        const auto source=g_skinSources.find(t_sourceComponent);
        if(source!=g_skinSources.end() && t_sourcePose==pose)sourceRegistration=source->second;
        Field(component,0x1b8,work.object);
        if(work.object)g_skinRecords.erase(work.object); // No old fallback after a failed new update.
        readers.enter();
      }
    }
  } catch (...) { epoch=0; }
  try {
    if(epoch && work.object && sourceRegistration.component)CopySkinPoseInput(pose,sourceRegistration.rig,sourcePose,epoch);
  } catch (const std::bad_alloc&) {
    MarkSkinOverflow(epoch);sourcePose.status=RG_SKIN_POSE_LAYOUT_UNSUPPORTED;
  } catch (...) { sourcePose.status=RG_SKIN_POSE_LAYOUT_UNSUPPORTED; }
  readers.leave();
  auto* previous = t_skinWork;
  t_skinWork = epoch ? &work : nullptr;
  g_skinUpdate(component,argument,binding,pose);
  t_skinWork = previous;
  if (!epoch || !work.object) return;
  try {
    {
      std::lock_guard lock(g_skinMutex);
      if(epoch!=g_skinEpoch || !g_skinWatching || !g_skinGathering)return;
      readers.enter();
    }
    auto record=std::shared_ptr<SkinRecord>(new SkinRecord,ReleaseSkinRecord);
    if(!ReserveSkinBytes(sizeof(SkinRecord),epoch))return;
    record->bytes=sizeof(SkinRecord);
    record->component = component;
    record->sourceComponent=sourceRegistration.component;record->sourceRig=sourceRegistration.rig;
    auto& out = record->info;
    out.struct_size = sizeof out; out.status = 2; out.watch_epoch = epoch;
    Field(component,0x60,out.component_id);
    out.update_engine_frame = EngineFrame();
    LARGE_INTEGER clock{}; QueryPerformanceCounter(&clock); out.qpc = clock.QuadPart;
    out.palette_count = work.count;
    out.source_component_id=sourceRegistration.component_id;out.source_rig_path_hash=sourceRegistration.rig_path_hash;
    const void *mesh=nullptr,*names=nullptr,*inverse=nullptr,*boundInverse=nullptr,*mapping=nullptr,*groups=nullptr;
    const void *poseBegin=nullptr,*poseEnd=nullptr,*poseNames=nullptr,*poseNamesEnd=nullptr,*vt=nullptr,*objectAfter=nullptr;
    uint32_t nameCount=0,mapCount=0,groupCount=0,group=0;
    out.validation_stage=1;
    bool valid = work.mapped && work.data && work.count && work.count<=1024 &&
      Field(work.object,0,vt) && vt==reinterpret_cast<const void*>(g_base+e250::skinning_candidate::SkinningVtable) &&
      Field(component,0x1b8,objectAfter) && objectAfter==work.object;
    const void *sourceToken=nullptr,*sourceRig=nullptr;uint64_t sourceId=0,rigPath=0;
    if(valid) {
      out.validation_stage=2;out.binding_reason=RG_SKIN_ACTUAL_SOURCE_UNAVAILABLE;
      valid=sourceRegistration.component && Field(sourceRegistration.component,0x60,sourceId) && sourceId==sourceRegistration.component_id &&
        Field(sourceRegistration.component,0x138,rigPath) && rigPath==sourceRegistration.rig_path_hash &&
        Field(sourceRegistration.component,0x140,sourceToken) && sourceToken && Field(sourceToken,0x28,sourceRig) &&
        sourceRig==sourceRegistration.rig;
      out.source_rig_matches_pin=valid?1:0;
    }
    SkinSource source;
    if(valid) {
      out.validation_stage=3;
      valid=CopySkinSource(component,binding,pose,source,out,epoch);
      if(valid) {
        out.source_variant=source.variant;record->sourceIdentity=source.identity;
        mesh=reinterpret_cast<const void*>(source.identity[4]);
        names=source.arrays[0]; nameCount=source.counts[0];
        inverse=source.arrays[1];
        boundInverse=source.bound;
      }
    }
    if(valid) { out.validation_stage=4; valid=Field(binding,0x10,mapping) && Field(binding,0x1c,mapCount) && mapCount<=32768 &&
      Field(binding,0x20,groups) && Field(binding,0x2c,groupCount) &&
      mapping && groups && groupCount && groupCount<=1024 && Read(groups,&group,4) &&
      (group>>21)==work.count && (group&0x3ff)<=mapCount && work.count<=mapCount-(group&0x3ff); }
    if(valid) { out.validation_stage=5; valid=Field(pose,0x38,poseBegin) && Field(pose,0x40,poseEnd) && poseBegin &&
      reinterpret_cast<uintptr_t>(poseEnd)>=reinterpret_cast<uintptr_t>(poseBegin); }
    const auto poseBytes=reinterpret_cast<uintptr_t>(poseEnd)-reinterpret_cast<uintptr_t>(poseBegin);
    valid = valid && poseBytes%48==0 && poseBytes/48<=32768 && Field(pose,0,poseNames) && poseNames &&
      Field(pose,8,poseNamesEnd) && reinterpret_cast<uintptr_t>(poseNamesEnd)>=reinterpret_cast<uintptr_t>(poseNames) &&
      (reinterpret_cast<uintptr_t>(poseNamesEnd)-reinterpret_cast<uintptr_t>(poseNames))%8==0 &&
      (reinterpret_cast<uintptr_t>(poseNamesEnd)-reinterpret_cast<uintptr_t>(poseNames))/8<=32768;
    const auto sourceNameCount=(reinterpret_cast<uintptr_t>(poseNamesEnd)-reinterpret_cast<uintptr_t>(poseNames))/8;
    const size_t bytes=size_t(work.count)*(sizeof(rg_skinning_bone)+48);
    if (valid) {
      out.validation_stage=6;
      if(!ReserveSkinBytes(bytes,epoch)) {valid=false;out.status=3;}
      else record->bytes+=bytes;
    }
    if (valid) {
      out.validation_stage=7;
      std::vector<uint8_t> destinations(work.count);
      std::vector<std::array<uint32_t,3>> entries(work.count),afterEntries(work.count);
      std::vector<uint64_t> referenceNames;
      bool referenceNamesKnown=true;
      if(sourcePose.status==RG_SKIN_POSE_MATCHED) {
        const auto referenceBytes=size_t(work.count)*sizeof(uint64_t);
        if(ReserveSkinBytes(referenceBytes,epoch)) {sourcePose.reserved+=referenceBytes;referenceNames.reserve(work.count);}
        else sourcePose.status=RG_SKIN_POSE_LAYOUT_UNSUPPORTED;
      }
      const auto* groupStart=static_cast<const uint8_t*>(mapping)+size_t(group&0x3ff)*12;
      valid=Read(groupStart,entries.data(),size_t(work.count)*12);
      record->bones.reserve(work.count);
      record->palette.resize(size_t(work.count)*12);
      valid=valid && Read(work.data,record->palette.data(),size_t(work.count)*48);
      for(uint32_t i=0;i<work.count && valid;++i) {
        // 0x2987e4 selects group zero exactly as the original Update does.
        const uint32_t packed=entries[i][0]; const uint8_t enabled=static_cast<uint8_t>(entries[i][1]);
        if (!enabled) continue;
        rg_skinning_bone bone{};
        bone.source_index=packed&0x7ff; bone.mesh_bone=(packed>>11)&0x7ff; bone.palette_index=packed>>22;
        // The game can substitute a reference transform for unavailable source
        // entries. Never export that substitution as an observed live joint.
        if(bone.source_index==0x7ff || bone.source_index>=poseBytes/48) {
          if(sourcePose.status==RG_SKIN_POSE_MATCHED) {
            uint64_t name=0;
            if(bone.mesh_bone<nameCount && Read(static_cast<const uint8_t*>(names)+size_t(bone.mesh_bone)*8,&name,8) && name)
              referenceNames.push_back(name);
            else referenceNamesKnown=false;
          }
          continue;
        }
        valid=bone.mesh_bone<nameCount &&
          bone.palette_index<work.count && !destinations[bone.palette_index];
        if (!valid) break;
        destinations[bone.palette_index]=1;
        uint64_t sourceName=0;
        valid=bone.source_index<sourceNameCount && Read(static_cast<const uint8_t*>(poseNames)+size_t(bone.source_index)*8,&sourceName,8) &&
          Read(static_cast<const uint8_t*>(names)+size_t(bone.mesh_bone)*8,&bone.name_hash,8) && bone.name_hash && sourceName==bone.name_hash &&
          Read(static_cast<const uint8_t*>(poseBegin)+size_t(bone.source_index)*48,bone.model_transform,48) &&
          Read(static_cast<const uint8_t*>(work.data)+size_t(bone.palette_index)*48,bone.palette,48);
        std::copy_n(bone.model_transform,3,bone.model_position);
        for(float v:bone.model_transform) valid=valid && std::isfinite(v);
        for(float v:bone.model_position) valid=valid && std::isfinite(v);
        for(float v:bone.palette) valid=valid && std::isfinite(v);
        if(valid) record->bones.push_back(bone);
      }
      valid=valid && !record->bones.empty();
      if(valid)out.validation_stage=8;
      const void *check=nullptr; uint32_t count=0;
      valid=valid && Field(mesh,0x80,check) && check==names && Field(mesh,0x8c,count) && count==nameCount &&
        Field(binding,0,check) && check==boundInverse;
      valid=valid && StableSkinSource(component,binding,pose,source,out);
      valid=valid && Field(sourceRegistration.component,0x140,check) && check==sourceToken &&
        Field(sourceToken,0x28,check) && check==sourceRig && Field(sourceRegistration.component,0x138,rigPath) && rigPath==sourceRegistration.rig_path_hash &&
        Field(pose,0,check) && check==poseNames && Field(pose,8,check) && check==poseNamesEnd;
      valid=valid && Field(pose,0x38,check) && check==poseBegin && Field(pose,0x40,check) && check==poseEnd;
      valid=valid && Field(binding,0x10,check) && check==mapping && Field(binding,0x1c,count) && count==mapCount &&
        Field(binding,0x20,check) && check==groups && Read(groups,&count,4) && count==group &&
        Read(groupStart,afterEntries.data(),size_t(work.count)*12) && entries==afterEntries;
      for(const auto& bone:record->bones) {
        uint64_t name=0,sourceName=0; std::array<float,12> position{}; std::array<float,12> palette{};
        valid=valid && Read(static_cast<const uint8_t*>(names)+size_t(bone.mesh_bone)*8,&name,8) && name==bone.name_hash &&
          Read(static_cast<const uint8_t*>(poseNames)+size_t(bone.source_index)*8,&sourceName,8) && sourceName==bone.name_hash &&
          Read(static_cast<const uint8_t*>(poseBegin)+size_t(bone.source_index)*48,position.data(),48) &&
          std::memcmp(position.data(),bone.model_transform,48)==0 &&
          Read(static_cast<const uint8_t*>(work.data)+size_t(bone.palette_index)*48,palette.data(),48) &&
          std::memcmp(palette.data(),bone.palette,48)==0;
      }
      if(valid) {
        std::array<float,256> block{};
        for(size_t at=0;at<record->palette.size() && valid;at+=block.size()) {
          const auto blockCount=std::min(block.size(),record->palette.size()-at);
          valid=Read(static_cast<const uint8_t*>(work.data)+at*4,block.data(),blockCount*4) &&
            std::memcmp(block.data(),record->palette.data()+at,blockCount*4)==0;
        }
      }
      if(valid && !record->bones.empty()) {
        out.pose_palette_consistent=1;
        for(const auto& bone:record->bones)if(!PosePaletteMatches(bone,source,out.pose_palette_max_error))out.pose_palette_consistent=0;
        out.status=out.pose_palette_consistent?1:5;
        out.validation_stage=out.pose_palette_consistent?9:10;
        if(out.status==1)FinishSkinPoseInput(pose,sourcePose,referenceNames,referenceNamesKnown,*record);
      }
    }
    if(out.status!=1 && out.status!=5) record->bones.clear();
    std::lock_guard lock(g_skinMutex);
    if(epoch!=g_skinEpoch || !g_skinWatching || !g_skinGathering) return;
    if((out.status==1 || out.status==5) && source.variant==1) {
      const void* proxy=nullptr;
      if(Field(component,0x1e8,proxy) && proxy)
        mesh_proxy::note_skin_owner(reinterpret_cast<uintptr_t>(proxy),component,entity);
    }
    out.sequence=++g_skinSequence;
    const auto prior=g_skinHistory.find(work.object);
    if(prior!=g_skinHistory.end())record->previous=prior->second;
    g_skinHistory.insert_or_assign(work.object,record);
    g_skinRecords.insert_or_assign(work.object,std::move(record));
  } catch (const std::bad_alloc&) { MarkSkinOverflow(epoch); }
    catch (...) { /* Missing evidence stays unavailable; source images remain usable. */ }
}
SkinEvidence SkinAtAppend(const rg_instance_owner& owner,const void* entry,uint64_t epoch) {
  SkinEvidence evidence;
  if (!g_skinWatching || !owner.status) return evidence;
  const void* object=nullptr;
  // 0x49bc60 stores Skinning custom data +0x10 in this batch entry +0x08.
  if(!Field(entry,8,object) || !object) return evidence;
  std::lock_guard lock(g_skinMutex);
  if(epoch!=g_skinEpoch || !g_skinWatching || !g_skinGathering)return evidence;
  const auto found=g_skinRecords.find(object);
  if(found==g_skinRecords.end() || found->second->component!=owner.component ||
     found->second->info.watch_epoch!=g_skinEpoch) return evidence;
  std::array<uint32_t,12> raw{};
  if(!Read(static_cast<const uint8_t*>(owner.proxy_address)+0x18,raw.data(),48)) return evidence;
  for(size_t row=0;row<3;++row) {
    for(size_t col=0;col<3;++col) {
      float value=0; std::memcpy(&value,&raw[row*4+col],4);
      if(!std::isfinite(value)) return {};
      evidence.world[row*4+col]=value;
    }
    int32_t fixed=0; std::memcpy(&fixed,&raw[row*4+3],4);
    evidence.world[row*4+3]=double(fixed)/131072.0;
  }
  const auto consumed=g_consumedWorld.find(reinterpret_cast<uintptr_t>(owner.proxy_address));
  rg_skinning_world proof{}; // No receipt is distinct from receipt without a matching publication.
  if(consumed!=g_consumedWorld.end()) {
    const auto& c=consumed->second;const auto& p=c.publication;
    proof=p.proof;
    if(proof.status==1) {
      if(p.epoch!=g_skinEpoch || p.worldGeneration!=g_worldGeneration || p.generation!=owner.owner_generation || p.component!=owner.component ||
         p.source!=found->second->sourceComponent || p.proof.source_component_id!=found->second->info.source_component_id ||
         p.proof.source_rig_path_hash!=found->second->info.source_rig_path_hash)proof.status=8;
      else if(raw!=c.raw)proof.status=10;
      const auto state=g_worldOwners.find(reinterpret_cast<uintptr_t>(owner.proxy_address));
      if(state!=g_worldOwners.end() && state->second.receiveActive)proof.status=13;
    }
  }
  // Batch ranges share this immutable copy. Charge its allocation/control block,
  // rather than multiplying a large uncharged inline proof in every TLS batch.
  constexpr size_t proofBytes=sizeof(rg_skinning_world)+64;
  if(!ReserveSkinBytes(proofBytes))return evidence;
  rg_skinning_world* copy=nullptr;
  try {copy=new rg_skinning_world(proof);}
  catch(...) {g_skinBytes.fetch_sub(proofBytes);throw;}
  evidence.skeletonWorld=std::shared_ptr<const rg_skinning_world>(copy,[](const rg_skinning_world* p) {
    delete p;g_skinBytes.fetch_sub(sizeof(rg_skinning_world)+64);
  });
  evidence.record=found->second;
  return evidence;
}
void ResetFrame(uint32_t frame) {
  if (t_frame == frame) return;
  t_batches.clear(); t_rangeCount = 0; t_frame = frame;
}
struct AppendInfo {
  uint64_t words[2]{};
  uint32_t frame = 0, before = 0, count = 0, lane = 0;
  uint64_t hostFrame = 0;
  rg_instance_owner owner{};
  SkinEvidence skin;
  bool valid = false;
};
AppendInfo BeforeAppend(const void* record, const void* batch,uint64_t epoch) {
  AppendInfo value;
  value.frame = EngineFrame(); value.hostFrame = HostFrame();
  if (!Read(record, value.words, sizeof value.words)) return value;
  value.lane = static_cast<uint32_t>((value.words[1] >> 50) & 1);
  value.count = static_cast<uint32_t>((value.words[1] >> 18) & 0x7fff);
  if (!Field(batch, value.lane ? 0x1c : 0x0c, value.before)) return value;
  uintptr_t entry = 0, packed = 0;
  uint32_t index = 0;
  // This is the CURRENT RECORD's entry, checked before appending. Never use it
  // as the owner of an already accumulated draw.
  if (Field(batch, 0x50, entry) && Field(reinterpret_cast<const void*>(entry), 0, packed)) {
    const uintptr_t proxy = packed & 0x00ffffffffffffffull;
    bool skinned=false;
    if (Field(reinterpret_cast<const void*>(proxy), 0x98, index) &&
        (index & 0x3ffffu) == (value.words[1] & 0x3ffffu))
      mesh_proxy::copy_instance_owner(proxy, &value.owner, &skinned);
    if(value.owner.status && skinned) value.skin=SkinAtAppend(value.owner,reinterpret_cast<const void*>(entry),epoch);
  }
  value.valid = true;
  return value;
}
void AfterAppend(const void* batch, const AppendInfo& info,uint64_t window) {
  if(window!=g_ownerWindow)return;
  ResetFrame(info.frame);
  auto& stored = t_batches[batch];
  if (!stored.generation || stored.frame != info.frame || stored.hostFrame != info.hostFrame) {
    t_rangeCount -= stored.ranges[0].size() + stored.ranges[1].size();
    stored = {}; stored.frame = info.frame; stored.hostFrame = info.hostFrame; stored.generation = ++g_generation;
  }
  if (!info.valid) { stored.flags |= RG_IM_READ_FAILURE; return; }
  auto& ranges = stored.ranges[info.lane];
  auto& skin = stored.skin[info.lane];
  if (!info.before) {
    t_rangeCount -= ranges.size(); ranges.clear(); stored.count[info.lane] = 0;
    skin.clear();
    stored.generation = ++g_generation;
  }
  uint32_t after = 0;
  if (stored.count[info.lane] != info.before ||
      !Field(batch, info.lane ? 0x1c : 0x0c, after) || after != info.before + info.count ||
      EngineFrame() != info.frame || HostFrame() != info.hostFrame) {
    stored.flags |= RG_IM_COUNT_MISMATCH; return;
  }
  if (t_rangeCount >= MaxThreadRanges) { MarkOwnerError(window); stored.flags |= RG_IM_OVERFLOW; return; }
  if (info.count) {
    auto range = info.owner;
    range.first_instance = info.before; range.instance_count = info.count;
    ranges.push_back(range); ++t_rangeCount;
    skin.push_back(info.skin);
  }
  stored.count[info.lane] = after;
}
// x64 ABI confirmed by caller 0x335324: transforms, record, unused r8/r9,
// batch in stack argument 5. Preserve all arguments and call original once.
using AppendFn = void (*)(const void*, const void*, uint64_t, uint64_t, void*);
using FlushFn = void (*)(void*);
using Draw48Fn = void (*)(void*, void*, void*, uint32_t, uint8_t);
using Draw64Fn = void (*)(void*, void*, void*, uint8_t);
AppendFn g_append = nullptr, g_single = nullptr;
FlushFn g_flush = nullptr;
Draw48Fn g_draw48 = nullptr;
Draw64Fn g_draw64 = nullptr;
void Append(const void* transforms, const void* record, uint64_t a3, uint64_t a4, void* batch) {
  const auto window=g_ownerWindow.load();
  const auto epoch=g_skinEpoch.load();
  const bool active = capturing();
  AppendInfo info;
  if (active) { try { info = BeforeAppend(record, batch,epoch); } catch (...) { MarkOwnerError(window); } }
  g_append(transforms, record, a3, a4, batch);
  if (active) { try { AfterAppend(batch, info,window); } catch (...) { MarkOwnerError(window); } }
}
void Flush(void* context) {
  const bool active = capturing();
  const void* batch = nullptr;
  if (active) Field(context, 0, batch); // disassembly 0x335426: batch = [flushContext]
  g_flush(context);
  if (active && batch) {
    const auto it = t_batches.find(batch);
    if (it != t_batches.end()) {
      t_rangeCount -= it->second.ranges[0].size() + it->second.ranges[1].size();
      t_batches.erase(it);
    }
  }
}
Scope BatchDrawScope(const void* batch, uint32_t lane) {
  Scope scope{batch, lane};
  if (g_on.load(std::memory_order_relaxed)) {
    const auto it = t_batches.find(batch);
    if (it != t_batches.end()) scope.generation = it->second.generation;
  }
  return scope;
}
void Draw48(void* renderer, void* mesh, void* batch, uint32_t binding, uint8_t flag) {
  const Scope previous = t_scope; t_scope = BatchDrawScope(batch, 0);
  g_draw48(renderer, mesh, batch, binding, flag); t_scope = previous;
}
void Draw64(void* renderer, void* mesh, void* batch, uint8_t flag) {
  const Scope previous = t_scope; t_scope = BatchDrawScope(batch, 1);
  g_draw64(renderer, mesh, batch, flag); t_scope = previous;
}
void DrawSingle(const void* transforms, const void* record, uint64_t a3, uint64_t a4, void* batch) {
  const auto window=g_ownerWindow.load();
  const auto epoch=g_skinEpoch.load();
  if (!capturing()) { g_single(transforms, record, a3, a4, batch); return; }
  AppendInfo info;
  try { info = BeforeAppend(record, batch,epoch); } catch (...) { MarkOwnerError(window); }
  const Scope previous = t_scope;
  t_scope = {}; t_scope.batch = batch; t_scope.single = true; t_scope.valid = info.valid;
  t_scope.frame = info.frame; t_scope.hostFrame = info.hostFrame; t_scope.count = info.count;
  t_scope.owner = info.owner; t_scope.generation = ++g_generation;
  t_scope.skin = info.skin;
  g_single(transforms, record, a3, a4, batch);
  t_scope = previous;
}
struct Hook { uintptr_t rva, call; const uint8_t* head; void* detour; void** original; bool attached; };
Hook g_hooks[] = {
  {e250::DrawSingle,e250::SingleCall,e250::SingleHead,reinterpret_cast<void*>(&DrawSingle),reinterpret_cast<void**>(&g_single),false},
  {e250::AppendInstances,e250::AppendCall,e250::AppendHead,reinterpret_cast<void*>(&Append),reinterpret_cast<void**>(&g_append),false},
  {e250::FlushBatch,e250::FlushCall,e250::FlushHead,reinterpret_cast<void*>(&Flush),reinterpret_cast<void**>(&g_flush),false},
  {e250::DrawMesh48,e250::Draw48Call,e250::DrawHead,reinterpret_cast<void*>(&Draw48),reinterpret_cast<void**>(&g_draw48),false},
  {e250::DrawMesh64,e250::Draw64Call,e250::DrawHead,reinterpret_cast<void*>(&Draw64),reinterpret_cast<void**>(&g_draw64),false}
};
}
void source_error() { g_sourceError = true; }
void source_hooks_ready(bool ready) { g_sourceHooks = ready; }
void draw_hooks_ready(bool ready) { g_drawHooks = ready; }
bool reserve_diagnostic_bytes(size_t bytes) {
  std::lock_guard lock(g_skinAccountingMutex);
  if(TryReserveSkinBytes(bytes))return true;
  MarkSkinOverflowLocked(g_skinEpoch,RG_SKIN_OVERFLOW_CPU_BUDGET);
  return false;
}
void release_diagnostic_bytes(size_t bytes) { g_skinBytes.fetch_sub(bytes); }
bool needed() { return g_callback != nullptr; }
bool client_callback_allowed(const void* caller,rg_entity_kind_fn callback) noexcept {
  return g_client && g_callback && CallerModule(caller)==g_client &&
      (!callback || CallerModule(reinterpret_cast<const void*>(callback))==g_client);
}
bool background_callback_allowed(const void* caller,rg_background_owner_tag_fn callback) noexcept {
  return g_client && g_callback && CallerModule(caller)==g_client &&
      (!callback || CallerModule(reinterpret_cast<const void*>(callback))==g_client);
}
bool capturing() { return g_on.load(std::memory_order_acquire) && HostFrame() >= g_first.load(); }
rg_handle subscribe(const char*, rg_instance_owner_fn fn, void* user) {
  if (!registration_open()) return RG_E_LATE;
  if (!fn) return RG_E_ARG;
  if (g_callback) return RG_E_TAKEN;
  const auto client=CallerModule(_ReturnAddress());
  if (!client || CallerModule(reinterpret_cast<const void*>(fn)) != client) return RG_E_FOREIGN;
  g_client=client;g_user = user; g_callback = fn; return 1;
}
uint64_t window(rg_handle subscription, uint32_t enabled) {
  if (CallerModule(_ReturnAddress()) != g_client || subscription != 1 || !g_callback || !g_ready || !g_sourceHooks) return 0;
  std::lock_guard lock(g_skinMutex);
  g_on = false;
  if(!enabled)CloseSkinAccounting();
  if (!enabled) return 0;
  ++g_ownerWindow;
  const uint64_t first = HostFrame() + 1;
  g_first = first; g_on.store(true, std::memory_order_release); return first;
}
uint32_t status(rg_handle subscription) {
  if (CallerModule(_ReturnAddress()) != g_client || subscription != 1 || !g_ready || !g_sourceHooks) return RG_IM_UNAVAILABLE;
  return (OwnerBroken() || g_sourceError || SkinError()) ? RG_IM_CAPTURE_ERROR : 0;
}
void attach() {
  if (!needed()) return;
  if (!g_drawHooks) { g_sdk->logger->Error(g_handle, "Instance owners: incomplete draw hooks; feature disabled."); return; }
  const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(g_base);
  const auto* pe = reinterpret_cast<const IMAGE_NT_HEADERS64*>(g_base + dos->e_lfanew);
  if (pe->FileHeader.TimeDateStamp != e250::ImageTimestamp || pe->OptionalHeader.SizeOfImage != e250::ImageSize) {
    g_sdk->logger->Error(g_handle, "Instance owners: executable differs from verified 2.5; feature disabled."); return;
  }
  for (const auto& hook : g_hooks) {
    const auto* call = reinterpret_cast<const uint8_t*>(g_base + hook.call);
    int32_t displacement = 0;
    std::memcpy(&displacement, call + 1, sizeof displacement);
    if (std::memcmp(reinterpret_cast<const void*>(g_base + hook.rva),hook.head,20) != 0 ||
        call[0] != 0xe8 || static_cast<int64_t>(hook.call) + 5 + displacement != static_cast<int64_t>(hook.rva)) {
      g_sdk->logger->Error(g_handle, "Instance owners: signature/call-site mismatch or existing hook; feature disabled."); return;
    }
  }
  for (auto& hook : g_hooks) {
    hook.attached = attach_hook_head(hook.rva,hook.head,20,hook.detour,hook.original,"CVDC instance owners 2.5");
    if (!hook.attached) { detach(); return; }
  }
  const auto& sc = *reinterpret_cast<const uintptr_t*>(g_base+e250::skinning_candidate::SkinningVtable+0x28);
  const auto* updateCall=reinterpret_cast<const uint8_t*>(g_base+e250::skinning_candidate::UpdateCall);
  int32_t updateDisplacement=0; std::memcpy(&updateDisplacement,updateCall+1,4);
  if(updateCall[0]==0xe8 && static_cast<int64_t>(e250::skinning_candidate::UpdateCall)+5+updateDisplacement==e250::skinning_candidate::Update &&
     sc==g_base+e250::skinning_candidate::Map &&
     std::memcmp(reinterpret_cast<const void*>(g_base+e250::skinning_candidate::Update),e250::skinning_candidate::UpdateHead,20)==0 &&
     std::memcmp(reinterpret_cast<const void*>(sc),e250::skinning_candidate::MapHead,20)==0) {
    g_skinUpdateAttached=attach_hook_head(e250::skinning_candidate::Update,e250::skinning_candidate::UpdateHead,20,
      reinterpret_cast<void*>(&UpdateSkin),reinterpret_cast<void**>(&g_skinUpdate),"CVDC skinning update 2.5");
    if(g_skinUpdateAttached) g_skinMapAttached=attach_hook_head(e250::skinning_candidate::Map,e250::skinning_candidate::MapHead,20,
      reinterpret_cast<void*>(&MapSkin),reinterpret_cast<void**>(&g_skinMap),"CVDC skinning map 2.5");
    if(!g_skinMapAttached && g_skinUpdateAttached) { detach_hook(e250::skinning_candidate::Update); g_skinUpdateAttached=false; }
    g_skinReady=g_skinMapAttached && g_skinUpdateAttached;
  }
  if(g_skinReady) {
    const auto rva=e250::skinning_candidate::SourceDispatch;
    namespace sc=e250::skinning_candidate;
    for(size_t i=0;i<g_livePoseCallVerified.size();++i) {
      const auto bytes=reinterpret_cast<const void*>(g_base+sc::LivePoseCalls[i]-sc::LivePoseCallPrefix[i]);
      g_livePoseCallVerified[i]=!std::memcmp(bytes,sc::LivePoseCallBytes[i],sc::LivePoseCallPrefix[i]+5);
    }
    const auto* call=reinterpret_cast<const uint8_t*>(g_base+e250::skinning_candidate::SourceDispatchCall);
    int32_t displacement=0;std::memcpy(&displacement,call+1,4);
    if(call[0]==0xe8 && int64_t(e250::skinning_candidate::SourceDispatchCall)+5+displacement==int64_t(rva))
      g_sourceDispatchAttached=attach_hook_head(rva,e250::skinning_candidate::SourceDispatchHead,20,
        reinterpret_cast<void*>(&DispatchSource),reinterpret_cast<void**>(&g_sourceDispatch),"CVDC actual skinning source component 2.5");
    g_skinReady=g_sourceDispatchAttached;
  }
  if(g_skinReady) {
    namespace wc=e250::world_candidate;
    struct WorldHook {uintptr_t rva;const uint8_t* head;void* detour;void** original;};
    const WorldHook hooks[]={
      {wc::BindingWorld,wc::BindingHead,reinterpret_cast<void*>(&BindingWorld),reinterpret_cast<void**>(&g_bindingWorld)},
      {wc::ChildWorld,wc::ChildHead,reinterpret_cast<void*>(&ChildWorld),reinterpret_cast<void**>(&g_childWorld)},
      {wc::PublishWorld,wc::PublishHead,reinterpret_cast<void*>(&PublishWorld),reinterpret_cast<void**>(&g_publishWorld)},
      {wc::PublishSkinnedWorld,wc::PublishSkinnedHead,reinterpret_cast<void*>(&PublishSkinnedWorld),reinterpret_cast<void**>(&g_publishSkinnedWorld)},
      {wc::QueueSubmit,wc::QueueSubmitHead,reinterpret_cast<void*>(&QueueWorld),reinterpret_cast<void**>(&g_queueSubmit)},
      {wc::ConsumeWorld,wc::ConsumeHead,reinterpret_cast<void*>(&ConsumeWorld),reinterpret_cast<void**>(&g_consumeWorld)}};
    bool valid=std::memcmp(reinterpret_cast<void*>(g_base+wc::ComposeWorld),wc::ComposeHead,20)==0 &&
      std::memcmp(reinterpret_cast<void*>(g_base+wc::PacketConstructor),wc::PacketHead,20)==0;
    for(const auto check:{std::pair{wc::DirectResolver,wc::DirectResolverHead},std::pair{wc::SlotResolver,wc::SlotResolverHead},
                         std::pair{wc::IncomingFinder,wc::IncomingFinderHead}})
      if(std::memcmp(reinterpret_cast<void*>(g_base+check.first),check.second,20))valid=false;
    if(*reinterpret_cast<const uintptr_t*>(g_base+wc::DirectBindingVtable+0xd8)!=g_base+wc::DirectResolver ||
       *reinterpret_cast<const uintptr_t*>(g_base+wc::SlotBindingVtable+0xd8)!=g_base+wc::SlotResolver)valid=false;
    for(const auto& h:hooks)if(std::memcmp(reinterpret_cast<void*>(g_base+h.rva),h.head,20))valid=false;
    for(const auto check:{std::pair{wc::QueueCleanup,wc::QueueCleanupHead},std::pair{wc::QueueSwap,wc::QueueSwapHead}}) {
      const size_t length=check.first==wc::QueueCleanup?20:13;
      if(std::memcmp(reinterpret_cast<void*>(g_base+check.first),check.second,length))valid=false;
    }
    if(std::memcmp(reinterpret_cast<void*>(g_base+wc::QueueReserve),wc::QueueReserveBytes,9) ||
       std::memcmp(reinterpret_cast<void*>(g_base+wc::QueueSkip),wc::QueueSkipBytes,6) ||
       std::memcmp(reinterpret_cast<void*>(g_base+wc::PlainQueueCall),wc::QueueCallBytes,6) ||
       std::memcmp(reinterpret_cast<void*>(g_base+wc::SkinnedQueueCall),wc::QueueCallBytes,6))valid=false;
    for(const auto pair:{std::pair{wc::ChildReturn-5,wc::ChildWorld},std::pair{wc::ComposeReturn-5,wc::ComposeWorld},
                         std::pair{wc::RootChildCall,wc::ChildWorld},
                         std::pair{wc::PacketCall,wc::PacketConstructor},
                         std::pair{wc::PublishCall,wc::PublishWorld},std::pair{wc::PublishSkinnedCall,wc::PublishSkinnedWorld},
                         std::pair{wc::PublishMorphSkinnedCall,wc::PublishSkinnedWorld}}) {
      const auto* call=reinterpret_cast<const uint8_t*>(g_base+pair.first);int32_t delta=0;std::memcpy(&delta,call+1,4);
      if(call[0]!=0xe8 || int64_t(pair.first)+5+delta!=int64_t(pair.second))valid=false;
    }
    for(const auto at:wc::BindingCalls) {
      const auto* call=reinterpret_cast<const uint8_t*>(g_base+at);int32_t delta=0;std::memcpy(&delta,call+1,4);
      if(call[0]!=0xe8 || int64_t(at)+5+delta!=int64_t(wc::BindingWorld))valid=false;
    }
    if(*reinterpret_cast<const uintptr_t*>(g_base+wc::MeshVtable+0x88)!=g_base+wc::ConsumeWorld ||
       std::memcmp(reinterpret_cast<void*>(g_base+wc::ConsumeCall),wc::ConsumeCallBytes,6) ||
       std::memcmp(reinterpret_cast<void*>(g_base+wc::MultiConsumeCall),wc::ConsumeCallBytes,6))valid=false;
    const auto* tail=reinterpret_cast<const uint8_t*>(g_base+wc::ConsumeTail);int32_t tailDelta=0;
    std::memcpy(&tailDelta,tail+1,4);
    if(tail[0]!=0xe9 || int64_t(wc::ConsumeTail)+5+tailDelta!=int64_t(wc::UpdateWorld))valid=false;
    if(valid)for(size_t i=0;i<std::size(hooks);++i) {
      const auto& h=hooks[i];g_worldAttached[i]=attach_hook_head(h.rva,h.head,20,h.detour,h.original,"CVDC native skeleton/mesh world provenance 2.5");
      if(!g_worldAttached[i]) {valid=false;break;}
    }
    if(!valid)for(size_t i=0;i<std::size(hooks);++i)if(g_worldAttached[i]) {detach_hook(hooks[i].rva);g_worldAttached[i]=false;}
    if(valid)g_sdk->logger->Info(g_handle,"Skeleton world: runtime-attachment-source/both-updates/both-senders/actual-queue-slots receiver hooks attached; leaf constructor and composition unhooked; independent source world, exact publication payload and draw-world checks enabled.");
    else g_sdk->logger->Warn(g_handle,"Skeleton world provenance unavailable; palettes and images remain available, canonical overlay disabled.");
  }
  if(g_skinReady) g_sdk->logger->Info(g_handle,"Skinning observer: source-dispatch/update/map hooks attached; actual source component + pinned rig, ordinary/morph bindings, CPU palette through batch; draw-specific GPU proof enabled.");
  else g_sdk->logger->Warn(g_handle,"Skinning observer unavailable; image/mask capture remains enabled.");
  g_ready = true;
  g_sdk->logger->Info(g_handle, "Instance owners: 2.5 append/flush/draw-48/draw-64/draw-single hooks attached; capture-window only, masks off.");
}
void detach() {
  g_on = false; g_ready = false;
  {std::lock_guard lock(g_skinMutex);CloseSkinAccounting();}
  for (auto& hook : g_hooks) if (hook.attached) { detach_hook(hook.rva); hook.attached = false; }
  g_skinWatching=false; g_skinReady=false;
  const uintptr_t worldRvas[]={e250::world_candidate::BindingWorld,e250::world_candidate::ChildWorld,
    e250::world_candidate::PublishWorld,e250::world_candidate::PublishSkinnedWorld,e250::world_candidate::QueueSubmit,e250::world_candidate::ConsumeWorld};
  for(size_t i=0;i<std::size(worldRvas);++i)if(g_worldAttached[i]) {detach_hook(worldRvas[i]);g_worldAttached[i]=false;}
  if(g_sourceDispatchAttached) {detach_hook(e250::skinning_candidate::SourceDispatch);g_sourceDispatchAttached=false;}
  if(g_skinMapAttached) { detach_hook(e250::skinning_candidate::Map); g_skinMapAttached=false; }
  if(g_skinUpdateAttached) { detach_hook(e250::skinning_candidate::Update); g_skinUpdateAttached=false; }
  std::lock_guard lock(g_skinMutex); BeginSkinAccounting(false); g_skinRecords.clear(); g_skinHistory.clear(); ClearWorldEvidence(); g_gpuEvidence.clear(); g_gpuSeen.clear(); ClearSkinSources(); ClearSkinEntities();
}
namespace {
constexpr uint32_t UnknownInstanceLabel = UINT32_MAX;

bool resolve_instance_labels(const rg_draw_info& draw, uint64_t hostFrame, std::span<uint32_t> out,
                             InstanceLabelFn labelForEntity, InstanceRangeLabelFn labelForOwner, void* context,
                             InstanceLabelCounts& counts) noexcept {
  const auto captureMatches = [hostFrame] {
    return g_on.load(std::memory_order_acquire) && hostFrame && hostFrame >= g_first.load() &&
           HostFrame() == hostFrame && !OwnerBroken() && !g_sourceError && !SkinError();
  };
  if ((!labelForEntity && !labelForOwner) || draw.kind != RG_DRAW_INDEXED || draw.flags || !draw.count ||
      !draw.instances || draw.instances - 1 > UINT32_MAX - draw.start_instance || t_inCallback ||
      !t_scope.batch || !t_scope.generation || !captureMatches()) return false;

  const uint32_t engineFrame = EngineFrame();
  const auto applyLabel = [&](uint32_t first, uint32_t count, const rg_instance_owner& owner) {
    uint32_t label = UnknownInstanceLabel;
    if (owner.status == 1 && owner.entity && owner.component && owner.proxy_address &&
        owner.owner_generation && mesh_proxy::instance_owner_alive(owner))
      label = labelForOwner ? labelForOwner(owner,context) : labelForEntity(owner.entity, context);
    if (!out.empty()) std::fill_n(out.begin() + first, count, label);
    else if (label == UnknownInstanceLabel) counts.unknown += count;
    else if (label == 0) counts.background += count;
    else counts.npc += count;
  };
  try {
    if (t_scope.single) {
      if (!t_scope.valid || t_scope.frame != engineFrame || t_scope.hostFrame != hostFrame ||
          t_scope.count != draw.instances) return false;
      applyLabel(0, draw.instances, t_scope.owner);
    } else {
      const auto it = t_batches.find(t_scope.batch);
      if (it == t_batches.end() || t_scope.lane >= it->second.count.size()) return false;
      const auto& batch = it->second;
      const auto lane = t_scope.lane;
      if (batch.generation != t_scope.generation || batch.flags || batch.frame != engineFrame ||
          batch.hostFrame != hostFrame || batch.count[lane] != draw.instances) return false;

      // The ranges are relative to the batch. Verify the complete partition
      // before translating any owner so gaps and overlapping ranges stay unknown.
      uint32_t next = 0;
      for (const auto& range : batch.ranges[lane]) {
        if (range.first_instance != next || !range.instance_count ||
            range.instance_count > draw.instances - next) return false;
        next += range.instance_count;
      }
      if (next != draw.instances) return false;
      for (const auto& range : batch.ranges[lane])
        applyLabel(range.first_instance, range.instance_count, range);
    }
    if (captureMatches() && EngineFrame() == engineFrame) return true;
  } catch (...) {
    // A failed owner registry lookup cannot certify any labels for this draw.
  }
  std::fill(out.begin(), out.end(), UnknownInstanceLabel);
  return false;
}
}

bool label_instances(const rg_draw_info& draw, uint64_t hostFrame, std::span<uint32_t> out,
                     InstanceLabelFn labelForEntity, void* context) noexcept {
  std::fill(out.begin(), out.end(), UnknownInstanceLabel);
  if (out.size() != draw.instances) return false;
  InstanceLabelCounts counts;
  return resolve_instance_labels(draw, hostFrame, out, labelForEntity, nullptr, context, counts);
}
bool label_owner_ranges(const rg_draw_info& draw,uint64_t hostFrame,std::span<uint32_t> out,
                        InstanceRangeLabelFn labelForOwner,void* context) noexcept {
  std::fill(out.begin(),out.end(),UnknownInstanceLabel);
  if (out.size()!=draw.instances) return false;
  InstanceLabelCounts counts;
  return resolve_instance_labels(draw,hostFrame,out,nullptr,labelForOwner,context,counts);
}
uint64_t current_owner_batch_generation() noexcept { return t_scope.generation; }

InstanceLabelCounts classify_instance_labels(const rg_draw_info& draw, uint64_t hostFrame,
                                             InstanceLabelFn labelForEntity, void* context) noexcept {
  InstanceLabelCounts counts;
  if (resolve_instance_labels(draw, hostFrame, {}, labelForEntity, nullptr, context, counts)) return counts;
  return {0, 0, draw.instances};
}

void on_draw(uint8_t* context, const rg_draw_info& draw) {
  const auto callbackWindow=g_ownerWindow.load();
  const auto callbackEpoch=g_skinEpoch.load();
  if (!capturing() || t_inCallback) return;
  t_inCallback = true;
  t_drawStatus={sizeof(t_drawStatus)};
  try {
    rg_owned_draw info{}; info.struct_size = sizeof info; info.draw = draw;
    info.host_frame = HostFrame(); info.engine_frame = EngineFrame(); info.draw_id = ++g_drawId;
    info.view = UINT32_MAX;
    if (!render_flow::owner_context(&info.view, &info.node_hash)) info.flags |= RG_IM_VIEW_UNKNOWN;
    if (OwnerBroken() || g_sourceError || SkinError()) info.flags |= RG_IM_CAPTURE_ERROR;
    t_drawRanges.clear();
    t_drawSkin.clear();
    if (draw.kind == RG_DRAW_INDIRECT || draw.kind == RG_DRAW_INDEXED_INDIRECT) info.flags |= RG_IM_INDIRECT;
    const auto it = t_batches.find(t_scope.batch);
    if (t_scope.single) {
      info.batch_generation = t_scope.generation;
      if (!t_scope.valid) info.flags |= RG_IM_READ_FAILURE;
      if (t_scope.frame != info.engine_frame || t_scope.hostFrame != info.host_frame) info.flags |= RG_IM_STALE;
      if (t_scope.count != draw.instances) info.flags |= RG_IM_COUNT_MISMATCH;
      if (!(info.flags & (RG_IM_READ_FAILURE | RG_IM_STALE | RG_IM_COUNT_MISMATCH | RG_IM_INDIRECT))) {
        auto range = t_scope.owner;
        if (range.status && !mesh_proxy::instance_owner_alive(range)) range = {};
        range.first_instance = draw.start_instance; range.instance_count = draw.instances;
        if (range.status) info.mapped_instances = draw.instances; else info.flags |= RG_IM_UNKNOWN_OWNER;
        t_drawRanges.push_back(range);
        t_drawSkin.push_back(range.status ? t_scope.skin : SkinEvidence{});
      }
    }
    else     if (!t_scope.batch || it == t_batches.end()) info.flags |= RG_IM_NO_BATCH;
    else {
      const auto& batch = it->second;
      info.batch_generation = batch.generation; info.flags |= batch.flags;
      if (batch.frame != info.engine_frame || batch.hostFrame != info.host_frame) info.flags |= RG_IM_STALE;
      if (batch.count[t_scope.lane] != draw.instances) info.flags |= RG_IM_COUNT_MISMATCH;
      if (!(info.flags & (RG_IM_STALE | RG_IM_COUNT_MISMATCH | RG_IM_INDIRECT | RG_IM_READ_FAILURE | RG_IM_OVERFLOW)))
        for (size_t ri=0;ri<batch.ranges[t_scope.lane].size();++ri) {
          auto range=batch.ranges[t_scope.lane][ri];
          if (range.first_instance > draw.instances || range.instance_count > draw.instances - range.first_instance ||
              range.first_instance > UINT32_MAX - draw.start_instance) {
            info.flags |= RG_IM_COUNT_MISMATCH; t_drawRanges.clear(); break;
          }
          if (range.status && !mesh_proxy::instance_owner_alive(range)) range = {range.first_instance,range.instance_count};
          if (range.status) info.mapped_instances += range.instance_count;
          else info.flags |= RG_IM_UNKNOWN_OWNER;
          range.first_instance += draw.start_instance;
          t_drawRanges.push_back(range);
          t_drawSkin.push_back(range.status && ri<batch.skin[t_scope.lane].size() ? batch.skin[t_scope.lane][ri] : SkinEvidence{});
        }
    }
    if (info.flags & RG_IM_COUNT_MISMATCH) { t_drawRanges.clear(); info.mapped_instances = 0; }
    if (t_drawRanges.empty() && draw.instances) {
      info.mapped_instances = 0; info.flags |= RG_IM_UNKNOWN_OWNER;
      t_drawRanges.push_back({draw.start_instance,draw.instances});
    }
    if (info.mapped_instances != draw.instances) info.flags |= RG_IM_UNKNOWN_OWNER;
    info.range_count = static_cast<uint32_t>(t_drawRanges.size()); info.ranges = t_drawRanges.data();
    // Freeze the actual draw's PSO before any private GPU work or client callback.
    t_drawStatus=instance_mask::classify_skinning_draw(context,info);
    t_drawStatus.watch_epoch=callbackEpoch;
    if(info.view==0 && info.node_hash==15253558024475347786ull && instance_mask::palette_frame(info.host_frame)) {
      std::lock_guard lock(g_skinMutex);
      for(size_t i=0;i<t_drawSkin.size() && i<t_drawRanges.size();++i) {
        if(callbackWindow!=g_ownerWindow || callbackEpoch!=g_skinEpoch || !g_on || !g_skinWatching || !g_skinGathering || SkinOverflow())break;
        const auto& e=t_drawSkin[i];
        if(!t_drawRanges[i].status || !t_drawRanges[i].owner_generation || !e.record ||
           e.record->info.watch_epoch!=callbackEpoch || (e.record->info.status!=1 && e.record->info.status!=5))continue;
        // Record a rejected flags/bindings attempt too: the client's first
        // observation must remain a stable lookup key for later eligible draws.
        auto& seen=g_gpuSeen[e.record->info.sequence];
        auto prior=seen.find(t_drawRanges[i].owner_generation);
        PaletteEvidence* evidence=prior==seen.end()?nullptr:prior->second;
        if(!evidence || evidence->frame!=info.host_frame) {
          auto fresh=std::make_unique<PaletteEvidence>();
          if(!ReserveSkinBytes(sizeof(PaletteEvidence)))continue;
          fresh->cpuReserved=sizeof(PaletteEvidence);
          fresh->record=e.record;fresh->world=e.world;if(e.skeletonWorld)fresh->skeletonWorld=*e.skeletonWorld;fresh->frame=info.host_frame;fresh->draw=info.draw_id;
          fresh->ownerGeneration=t_drawRanges[i].owner_generation;
          evidence=fresh.get();
          g_gpuEvidence[info.draw_id].push_back(std::move(fresh));
          seen.insert_or_assign(t_drawRanges[i].owner_generation,evidence);
        }
        // Keep conflicts between CONFIRMED appends sticky. A missing/failed
        // certificate keeps its own reason, never a comparison against empty IDs.
        if(e.skeletonWorld && e.skeletonWorld->status==1) {
          if(evidence->hasWorldReference && !SameWorldCertificate(evidence->referenceWorld,*e.skeletonWorld))
            evidence->worldConflict=true;
          if(!evidence->hasWorldReference) {
            evidence->referenceWorld=*e.skeletonWorld;evidence->hasWorldReference=true;
          }
        }
        if(evidence->worldConflict && evidence->skeletonWorld.status==1)evidence->skeletonWorld.status=11;
        if(evidence->copy.status==1)continue; // One recorded copy; fence/byte checks still required.
        if(evidence->attempts.size()==evidence->attempts.capacity()) {
          const auto capacity=std::max<size_t>(4,evidence->attempts.capacity()*2);
          const size_t extra=(capacity-evidence->attempts.capacity())*sizeof(rg_skinning_attempt);
          if(!ReserveSkinBytes(extra))continue;
          evidence->cpuReserved+=extra;evidence->attempts.reserve(capacity);
        }
        if(evidence->world!=e.world) {
          rg_skinning_attempt attempt{};attempt.draw_id=info.draw_id;attempt.status=3;attempt.reason=RG_SKIN_COPY_WORLD_CHANGED;
          attempt.instance_slot=UINT32_MAX;AttemptWorld(attempt,e.skeletonWorld.get());evidence->attempts.push_back(attempt);continue;
        }
        evidence->copy=instance_mask::copy_palette(context,info,t_drawRanges[i],e.record->info.palette_count);
        evidence->evidenceDraw=info.draw_id;
        if(evidence->copy.reason==RG_SKIN_COPY_GPU_BUDGET_EXHAUSTED)
          MarkSkinOverflow(callbackEpoch,RG_SKIN_OVERFLOW_GPU_BUDGET);
        RecordGpuFailure(info.host_frame,info.draw_id,evidence->copy.reason,evidence->copy.failureHresult);
        if(evidence->copy.status==1) {
          // Freeze the certificate belonging to THIS draw's append only when
          // a copy is recorded. Do not substitute newer CPU history or world.
          evidence->skeletonWorld=e.skeletonWorld?*e.skeletonWorld:rg_skinning_world{};
          evidence->skeletonWorld.evidence_draw_id=info.draw_id;
          if(evidence->worldConflict && evidence->skeletonWorld.status==1)evidence->skeletonWorld.status=11;
        }
        rg_skinning_attempt attempt{};attempt.draw_id=info.draw_id;
        attempt.status=evidence->copy.status;attempt.reason=evidence->copy.reason;
        attempt.instance_slot=evidence->copy.instanceSlot;attempt.instance_stride=evidence->copy.instanceStride;
        AttemptWorld(attempt,e.skeletonWorld.get());
        std::copy_n(evidence->copy.vsHash,16,attempt.vs_hash);evidence->attempts.push_back(attempt);

      }
    }
    if(callbackWindow==g_ownerWindow && g_on) {
      instance_mask::on_draw(context, info);
      clients::Running running(reinterpret_cast<const void*>(g_callback));
      g_callback(g_user, &info);
    }
  } catch (const std::bad_alloc&) {
    MarkSkinOverflow(callbackEpoch);
    MarkOwnerError(callbackWindow);
  } catch (...) {
    MarkOwnerError(callbackWindow);
  }
  t_drawSkin.clear();
  t_drawStatus={sizeof(t_drawStatus)};
  t_inCallback = false; // Never unwind a client/metadata failure through the engine.
}

int32_t skinning_watch(const void* const* entities,uint32_t count) {
  if(CallerModule(_ReturnAddress())!=g_client || (count && !entities)) return RG_E_ARG;
  if(count && !g_skinReady) return RG_E_UNAVAILABLE;
  uint64_t epoch=0;
  try {
    std::lock_guard lock(g_skinMutex);
    epoch=BeginSkinAccounting(count!=0); g_skinRecords.clear(); g_skinHistory.clear(); ClearWorldEvidence(); g_gpuEvidence.clear(); g_gpuSeen.clear(); ClearSkinSources(); ClearSkinEntities();
    const size_t bytes=size_t(count)*SkinRegistrationBytes;
    if(count && !ReserveSkinBytes(bytes,epoch))return RG_E_FULL;
    g_skinEntityBytes=bytes;
    if(count)g_skinEntities.reserve(count);
    for(uint32_t i=0;i<count;++i) if(entities[i]) g_skinEntities.insert(entities[i]);
    g_skinWatching=!g_skinEntities.empty();g_skinGathering=g_skinWatching.load();
    return 0;
  } catch (...) {
    std::lock_guard lock(g_skinMutex);
    if(epoch==g_skinEpoch)ClearSkinEntities();
    MarkSkinOverflow(epoch);return RG_E_FULL;
  }
}
int32_t skinning_watch_state(rg_skinning_watch_state* state) {
  constexpr auto prefix=offsetof(rg_skinning_watch_state,cpu_bytes);
  constexpr auto prefix13=offsetof(rg_skinning_watch_state,gpu_retiring_bytes);
  if(CallerModule(_ReturnAddress())!=g_client || !state || state->struct_size<prefix)return RG_E_ARG;
  const auto bytes=state->struct_size>=sizeof(*state)?sizeof(*state):state->struct_size>=prefix13?prefix13:prefix;
  std::lock_guard lock(g_skinMutex);
  std::lock_guard accounting(g_skinAccountingMutex);
  const auto epoch=g_skinEpoch.load();
  const auto gpu=gpu_assets::palette_budget_stats();
  rg_skinning_watch_state value{static_cast<uint32_t>(bytes),g_skinWatching,g_skinGathering,g_skinReaders,epoch,SkinOverflow(),SkinError(),
    g_skinBytes.load(),bytes>=sizeof(*state)?gpu.bytes:gpu.bytes-gpu.retiring_bytes,SkinCpuBudget,SkinGpuBudget};
  if(epoch && g_skinCpuOverflowEpoch==epoch)value.overflow_reasons|=RG_SKIN_OVERFLOW_CPU_BUDGET;
  if(epoch && g_skinGpuOverflowEpoch==epoch)value.overflow_reasons|=RG_SKIN_OVERFLOW_GPU_BUDGET;
  if(epoch && g_skinOtherOverflowEpoch==epoch)value.overflow_reasons|=RG_SKIN_OVERFLOW_ALLOCATION_OR_LIMIT;
  value.gpu_retiring_bytes=gpu.retiring_bytes;
  value.gpu_allocation_failures=g_skinGpuFailures.gpuAllocation;
  value.readback_allocation_failures=g_skinGpuFailures.readbackAllocation;
  value.readback_map_failures=g_skinGpuFailures.readbackMap;
  value.allocation_info_failures=g_skinGpuFailures.allocationInfo;
  value.pipeline_setup_failures=g_skinGpuFailures.pipelineSetup;
  value.first_gpu_failure_frame=g_skinGpuFailures.firstFrame;value.first_gpu_failure_draw=g_skinGpuFailures.firstDraw;
  value.first_gpu_failure_reason=g_skinGpuFailures.firstReason;value.first_gpu_failure_hresult=g_skinGpuFailures.firstHresult;
  std::memcpy(state,&value,bytes);
  return 0;
}
int32_t skinning_draw_status(uint32_t index,rg_skinning_draw_status* out) {
  if(CallerModule(_ReturnAddress())!=g_client || !t_inCallback || !out || out->struct_size<sizeof(*out))return RG_E_ARG;
  std::lock_guard lock(g_skinMutex);
  if(!g_on || !g_skinWatching || t_drawStatus.watch_epoch!=g_skinEpoch)return RG_E_UNAVAILABLE;
  if(SkinOverflow())return RG_E_FULL;
  if(SkinError())return RG_E_UNAVAILABLE;
  if(index>=t_drawRanges.size() || index>=t_drawSkin.size())return RG_E_ARG;
  const auto& range=t_drawRanges[index];
  if(!range.status || !range.owner_generation || !t_drawStatus.frame || !t_drawStatus.draw_id)return RG_E_UNAVAILABLE;
  *out=t_drawStatus;out->owner_generation=range.owner_generation;out->mesh_hash=range.mesh_hash;
  return 0;
}
int32_t skinning_snapshot(uint32_t index,rg_skinning_sample* out) {
  if(CallerModule(_ReturnAddress())!=g_client || !t_inCallback || !out || out->struct_size<SkinSamplePrefix) return RG_E_ARG;
  CopySkinSamplePrefix(out,{});
  std::lock_guard lock(g_skinMutex);
  if(!g_on || !g_skinWatching || t_drawStatus.watch_epoch!=g_skinEpoch)return RG_E_UNAVAILABLE;
  if(SkinOverflow())return RG_E_FULL;
  if(SkinError())return RG_E_UNAVAILABLE;
  if(index>=t_drawSkin.size() || index>=t_drawRanges.size() || !t_drawRanges[index].status ||
     !t_drawRanges[index].owner_generation || !t_drawSkin[index].record ||
     t_drawSkin[index].record->info.watch_epoch!=g_skinEpoch) return RG_E_UNAVAILABLE;
  const auto& e=t_drawSkin[index];
  auto reported=e.record->info;
  reported.source_pose_status=RG_SKIN_POSE_NOT_RESOLVED;
  CopySkinSamplePrefix(out,reported);
  std::copy(e.world.begin(),e.world.end(),out->world);
  if(e.skeletonWorld)out->skeleton_world=*e.skeletonWorld;
  out->bone_count=static_cast<uint32_t>(e.record->bones.size()); out->bones=e.record->bones.data();
  return 0;
}
int32_t skinning_sources(const rg_skinning_source* sources,uint32_t count) {
  if(CallerModule(_ReturnAddress())!=g_client || (count && !sources))return RG_E_ARG;
  std::lock_guard lock(g_skinMutex);
  try {
    ClearSkinSources();ClearWorldEvidence();
    if(count>65536) {MarkSkinOverflow(g_skinEpoch);return RG_E_FULL;}
    if(count && !ReserveSkinBytes(size_t(count)*SkinRegistrationBytes))return RG_E_FULL;
    g_skinSourceBytes=size_t(count)*SkinRegistrationBytes;
    if(count)g_skinSources.reserve(count);
    for(uint32_t i=0;i<count;++i) {
      const auto& source=sources[i];
      if(!source.component || !source.rig || !source.component_id ||
         !g_skinSources.emplace(source.component,source).second) {ClearSkinSources();return RG_E_ARG;}
    }
    return 0;
  }catch(...) {ClearSkinSources();MarkSkinOverflow(g_skinEpoch);return RG_E_FULL;}
}
int32_t skinning_sources_partial(const rg_skinning_source* sources,uint32_t count,uint32_t* results,uint32_t capacity) {
  if(CallerModule(_ReturnAddress())!=g_client || (count && (!sources || !results)) || capacity<count)return RG_E_ARG;
  std::lock_guard lock(g_skinMutex);
  ClearSkinSources();ClearWorldEvidence();
  if(count>65536) {MarkSkinOverflow(g_skinEpoch);return RG_E_FULL;}
  if(!count)return 0;
  std::fill_n(results,count,RG_SKIN_REG_UNAVAILABLE);
  // Group by actual pointer before admitting any registration. A conflicting
  // description cannot leave the first candidate in the live lookup table.
  const size_t bytes=size_t(count)*sizeof(uint32_t);
  if(!ReserveSkinBytes(bytes))return RG_E_FULL;
  struct Reservation {size_t bytes;~Reservation(){g_skinBytes.fetch_sub(bytes);}} reservation{bytes};
  try {
    if(!ReserveSkinBytes(size_t(count)*SkinRegistrationBytes))return RG_E_FULL;
    g_skinSourceBytes=size_t(count)*SkinRegistrationBytes;
    g_skinSources.reserve(count);
    std::vector<uint32_t> order(count);
    for(uint32_t i=0;i<count;++i)order[i]=i;
    std::sort(order.begin(),order.end(),[&](uint32_t a,uint32_t b) {
      if(sources[a].component==sources[b].component)return a<b;
      return std::less<const void*>{}(sources[a].component,sources[b].component);
    });
    for(size_t begin=0;begin<order.size();) {
      size_t end=begin+1;
      const auto& first=sources[order[begin]];
      while(end<order.size() && sources[order[end]].component==first.component)++end;
      const bool valid=first.component && first.rig && first.component_id;
      bool equivalent=valid;
      for(size_t i=begin+1;i<end;++i) {
        const auto& other=sources[order[i]];
        equivalent &= other.rig==first.rig && other.component_id==first.component_id && other.rig_path_hash==first.rig_path_hash;
      }
      if(equivalent) {
        g_skinSources.emplace(first.component,first);
        results[order[begin]]=RG_SKIN_REG_ACCEPTED;
        for(size_t i=begin+1;i<end;++i)results[order[i]]=RG_SKIN_REG_DUPLICATE;
      } else {
        const auto reason=first.component && end-begin>1?RG_SKIN_REG_CONFLICT:RG_SKIN_REG_INVALID;
        for(size_t i=begin;i<end;++i)results[order[i]]=reason;
      }
      begin=end;
    }
    return 0;
  }catch(...) {
    ClearSkinSources();std::fill_n(results,count,RG_SKIN_REG_UNAVAILABLE);
    MarkSkinOverflow(g_skinEpoch);return RG_E_FULL;
  }
}
// g_skinMutex held. Older callers may omit owner generation, but a lookup
// with multiple matching ranges cannot be resolved by iteration order.
static PaletteEvidence* FindPaletteEvidence(uint64_t frame,uint64_t draw,uint64_t sequence,uint64_t ownerGeneration,uint64_t epoch) {
  if(!epoch || epoch!=g_skinEpoch || g_on)return nullptr;
  const auto found=g_gpuEvidence.find(draw);
  if(found==g_gpuEvidence.end())return nullptr;
  PaletteEvidence* result=nullptr;
  for(const auto& item:found->second) {
    if(item->frame!=frame || item->draw!=draw || item->record->info.sequence!=sequence ||
       item->record->info.watch_epoch!=epoch || (ownerGeneration && item->ownerGeneration!=ownerGeneration))continue;
    if(result)return nullptr;
    result=item.get();
  }
  return result;
}
static int32_t ReadSkinningGpu(uint64_t frame,uint64_t draw,uint64_t sequence,uint64_t ownerGeneration,uint64_t epoch,rg_skinning_gpu* out) {
  *out={sizeof(*out)};out->frame=frame;out->draw_id=draw;out->sequence=sequence;
  std::lock_guard lock(g_skinMutex);
  if(epoch!=g_skinEpoch)return RG_E_UNAVAILABLE;
  if(SkinOverflow())return RG_E_FULL;
  if(SkinError())return RG_E_UNAVAILABLE;
  if(auto* evidence=FindPaletteEvidence(frame,draw,sequence,ownerGeneration,epoch)) {
    auto& e=*evidence;
    out->draw_id=e.evidenceDraw;out->copy_reason=e.copy.reason;
    out->attempt_count=static_cast<uint32_t>(e.attempts.size());out->attempts=e.attempts.data();
    std::copy_n(e.copy.vsHash,16,out->vs_hash);
    out->matrix_count=e.record->info.palette_count;
    if(e.copy.status!=1) {out->status=e.copy.status+2;return 0;}
    rg_vram_stats stats{sizeof(stats)};
    if(gpu_assets::vram_stats(&stats,reinterpret_cast<const void*>(&skinning_gpu))!=0 ||
       stats.fence_completed==UINT64_MAX || stats.fence_completed<frame+1) {out->status=3;return 0;}
    void* data=nullptr;D3D12_RANGE read{0,static_cast<SIZE_T>(e.copy.bytes)},noWrite{0,0};
    const auto hr=e.copy.readback->Map(0,&read,&data);
    if(FAILED(hr) || !data) {
      RecordGpuFailure(frame,e.evidenceDraw,RG_SKIN_COPY_READBACK_RESULT_MAP_FAILED,FAILED(hr)?hr:E_POINTER);
      out->status=12;return 0;
    }
    const auto* raw=static_cast<const uint8_t*>(data);uint32_t header[4]{};std::memcpy(header,raw,16);
    out->palette_offset=header[2];out->palette_stride=header[3];out->status=8;
    if(header[0]==0x43565047 && header[1]==1 && header[3]==48) {
      bool worldMatches=true;
      for(size_t row=0;row<3;++row)for(size_t col=0;col<4;++col) {
        double v=0;
        if(col==3) {int32_t x=0;std::memcpy(&x,raw+32+(row*4+col)*4,4);v=double(x)/131072.0;}
        else {float x=0;std::memcpy(&x,raw+32+(row*4+col)*4,4);v=x;}
        worldMatches=worldMatches && std::isfinite(v) && v==e.world[row*4+col];
      }
      out->instance_world_matches=worldMatches?1:0;
      for(size_t i=0;i<e.record->palette.size();++i) {
        uint32_t a=0,b=0;float gpu=0;
        std::memcpy(&a,raw+96+i*4,4);std::memcpy(&b,&e.record->palette[i],4);std::memcpy(&gpu,&a,4);
        if(a!=b)++out->different_words;
        const double delta=std::abs(double(gpu)-e.record->palette[i]);
        if(std::isfinite(delta))out->max_absolute_error=std::max(out->max_absolute_error,delta);
      }
      // Preserve the failed latest-at-append comparison as evidence. Reconcile
      // ONLY completed versions frozen at append, with the same real source.
      out->append_different_words=out->different_words;
      out->append_max_absolute_error=out->max_absolute_error;
      e.selected.reset();e.sourcePoseAmbiguous=false;bool ambiguous=false;
      for(auto candidate=e.record;candidate;candidate=candidate->previous) {
        bool sameSource=true;
        for(size_t i=0;i<e.record->sourceIdentity.size();++i)
          if(i!=11 && candidate->sourceIdentity[i]!=e.record->sourceIdentity[i])sameSource=false;
        const auto& a=e.record->info;const auto& b=candidate->info;
        if(b.status!=1 || !b.pose_palette_consistent || candidate->component!=e.record->component ||
           candidate->sourceComponent!=e.record->sourceComponent || candidate->sourceRig!=e.record->sourceRig ||
           b.watch_epoch!=a.watch_epoch || b.component_id!=a.component_id ||
           b.source_component_id!=a.source_component_id || b.source_rig_path_hash!=a.source_rig_path_hash ||
           !b.source_rig_matches_pin || !sameSource ||
           b.palette_count!=a.palette_count || candidate->palette.size()!=e.record->palette.size())continue;
        ++out->candidate_versions;
        if(std::memcmp(raw+96,candidate->palette.data(),candidate->palette.size()*4)!=0)continue;
        ++out->matching_versions;
        if(!e.selected)e.selected=candidate;
        else {
          // Equal palettes do not by themselves identify the exported QS/rig
          // mapping. Equivalent versions are allowed only for identical payloads.
          const auto& selected=e.selected->bones;
          if(!SameSkinBones(selected,candidate->bones))ambiguous=true;
          if(!SameSourcePose(*e.selected,*candidate))e.sourcePoseAmbiguous=true;
        }
      }
      out->status=!worldMatches?9:ambiguous?10:e.selected?1:2;
      if(out->status==1) {
        out->resolved_sequence=e.selected->info.sequence;
        out->different_words=0;out->max_absolute_error=0;
      } else e.selected.reset();
    }
    e.copy.readback->Unmap(0,&noWrite);return 0;
  }
  return RG_E_UNAVAILABLE;
}

int32_t skinning_gpu(uint64_t frame,uint64_t draw,uint64_t sequence,rg_skinning_gpu* out) {
  if(CallerModule(_ReturnAddress())!=g_client || !out || out->struct_size<sizeof(*out))return RG_E_ARG;
  return ReadSkinningGpu(frame,draw,sequence,0,g_skinEpoch.load(),out);
}
int32_t skinning_gpu_owned(uint64_t frame,uint64_t draw,uint64_t sequence,uint64_t ownerGeneration,uint64_t epoch,rg_skinning_gpu* out) {
  if(CallerModule(_ReturnAddress())!=g_client || !out || out->struct_size<sizeof(*out) || !ownerGeneration || !epoch)return RG_E_ARG;
  return ReadSkinningGpu(frame,draw,sequence,ownerGeneration,epoch,out);
}
static int32_t ResolveSkinning(uint64_t frame,uint64_t draw,uint64_t observedSequence,uint64_t ownerGeneration,uint64_t epoch,rg_skinning_sample* out) {
  CopySkinSamplePrefix(out,{});
  std::lock_guard lock(g_skinMutex);
  if(epoch!=g_skinEpoch)return RG_E_UNAVAILABLE;
  if(SkinOverflow())return RG_E_FULL;
  if(SkinError())return RG_E_UNAVAILABLE;
  if(const auto* evidence=FindPaletteEvidence(frame,draw,observedSequence,ownerGeneration,epoch);evidence && evidence->selected) {
    const auto& e=*evidence;
    auto reported=e.selected->info;
    if(e.sourcePoseAmbiguous)reported.source_pose_status=RG_SKIN_POSE_AMBIGUOUS;
    else if(reported.source_pose_status==RG_SKIN_POSE_MATCHED) {
      reported.source_pose_count=static_cast<uint32_t>(e.selected->sourcePose.size());
      reported.source_pose=e.selected->sourcePose.data();
    }
    CopySkinSamplePrefix(out,reported);
    std::copy(e.world.begin(),e.world.end(),out->world);
    out->skeleton_world=e.skeletonWorld;
    if(out->skeleton_world.status==1 && out->skeleton_world.evidence_draw_id!=e.evidenceDraw)out->skeleton_world.status=50;
    if(out->skeleton_world.status==1 && (out->skeleton_world.source_component_id!=out->source_component_id ||
       out->skeleton_world.source_rig_path_hash!=out->source_rig_path_hash))out->skeleton_world.status=8;
    out->bone_count=static_cast<uint32_t>(e.selected->bones.size());out->bones=e.selected->bones.data();
    return 0;
  }
  return RG_E_UNAVAILABLE;
}
int32_t skinning_resolve(uint64_t frame,uint64_t draw,uint64_t observedSequence,rg_skinning_sample* out) {
  if(CallerModule(_ReturnAddress())!=g_client || !out || out->struct_size<SkinSamplePrefix)return RG_E_ARG;
  return ResolveSkinning(frame,draw,observedSequence,0,g_skinEpoch.load(),out);
}
int32_t skinning_resolve_owned(uint64_t frame,uint64_t draw,uint64_t observedSequence,uint64_t ownerGeneration,uint64_t epoch,rg_skinning_sample* out) {
  if(CallerModule(_ReturnAddress())!=g_client || !out || out->struct_size<SkinSamplePrefix || !ownerGeneration || !epoch)return RG_E_ARG;
  return ResolveSkinning(frame,draw,observedSequence,ownerGeneration,epoch,out);
}

}

// M5: the engine's render graph from the inside (docs/internals.md). One hook, CRenderNodeBase::Process: the node and
// its SRenderNodeImplContext on the recording thread, nested for group members. On it:
//   * current_node() - for graph_probe's census, M11, the debug skip;
//   * JOBS -> node (2026-10-08, render-graph.md "Next" 3): a node that hands work to a job WAITS for it (job::RunJob ->
//     Builder::Sync - e.g. AccelerationStructureUpdateDynamic's skinned-BVH job, our db18e315). Every job submitted
//     while a node (or a job carrying one) runs on the thread is WRAPPED at Dispatcher::RunJob: its descriptor goes
//     to the queue as {our thunk, a record {fn, data, node}}; the thunk sets the node for the job's run. Jobs a job
//     submits inherit it. Work no node submitted (CRenderInterface::FrameTick: surface cache, texture compression)
//     stays "(no node)". (Run 25 tried "the node owning the bound command list" instead: the job binds a flow-table
//     slot no node holds, and a context can be bound on two threads - FrameTick got a stale node. Dropped.)
//   * flow_texture() - an engine RenderFlow resource BY NAME: the name hash a node's code declares (t64 = 583c0f7f),
//     resolved the way the engine's own nodes do it - SRenderFlowInternalData::GetResource<TextureRef>(data, out,
//     hash ^ view << 24, ctx[0x38]) -> GpuApi texture id -> the texture container's ID3D12Resource*. It answers for the
//     node recording on this thread NOW (a dispatch subscription, an after-dispatch pass), at this point of the
//     frame's resource timeline: a transient (t64) is a different resource every frame and may be aliased after its
//     last consumer, so the pointer is good for this recording only.

#include <Windows.h>
#include <d3d12.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <utility>
#include <array>
#include <algorithm>
#include <wrl/client.h>
#include <intrin.h>

#include <RED4ext/CName.hpp>

#include "core/ab.hpp"
#include "core/clients.hpp"
#include "core/engine_231.hpp"
#include "core/engine_250.hpp"
#include "core/instance_mask.hpp"
#include "core/instance_owners.hpp"
#include "core/internal.hpp"
#include "core/noise_upload.hpp"
#include "core/prof.hpp"

namespace core::render_flow {
namespace {

using namespace e231;

using Process_t = void (*)(const void* node, const void* ctx, void* builder);
using GetResource_t = uint32_t* (*)(const void* data, uint32_t* out, const uint32_t* tag, uint8_t thread, bool b);
using HandleRequest_t = bool (*)(void* data, const void* request, uint8_t thread);
using GetCtx_t = void* (*)();
using Transition_t = void (*)(void* cl_ctx, uint32_t texture, uint32_t state, uint32_t subresource);
using Flush_t = void (*)(void* cl_ctx);
struct DescRange {
  ID3D12DescriptorHeap* heap;
  uint32_t offset, count;
};
using AllocateRange_t = DescRange* (*)(void* allocator, DescRange* out, uint32_t n);
using RestoreState_t = void (*)(ID3D12GraphicsCommandList* cl);

Process_t g_orig = nullptr;
GetResource_t g_get_resource = nullptr;
HandleRequest_t g_handle_request = nullptr;
GetCtx_t g_get_ctx = nullptr;
Transition_t g_transition = nullptr;
Flush_t g_flush = nullptr;
AllocateRange_t g_allocate_range = nullptr;
RestoreState_t g_restore_state = nullptr;
std::atomic<uint64_t> g_desc_allocs{0}, g_desc_fails{0};
std::atomic<bool> g_desc_logged{false};
std::atomic<uint64_t> g_desc_own_bind{0};
bool g_attached = false;
std::atomic<bool> g_want{false};
HandleRequest_t g_orig_request = nullptr;  // the detour's trampoline (g_handle_request = the hooked entry)
bool g_req_attached = false;
std::atomic<bool> g_want_req{false};
thread_local FlowRecord* t_rec = nullptr;
thread_local const void* t_node = nullptr;
thread_local const uint8_t* t_ctx = nullptr;

// ---- jobs carry the node that submitted them ----
struct JobDesc {
  void (*fn)(void* data, void* run_ctx);
  void* data;
  void* name;
  void* extra;
};
static_assert(sizeof(JobDesc) == 32);
using RunJob_t = uint64_t (*)(void* dispatcher, const JobDesc* desc, uint8_t priority, void* waiting, void* counter);
RunJob_t g_orig_runjob = nullptr;
bool g_job_attached = false;
struct JobRec {
  void (*fn)(void* data, void* run_ctx);
  void* data;
  const void* node;
  std::atomic<uint32_t> busy{0};
};
constexpr uint32_t kJobRecs = 65536;  // run 26: 4096 overflowed in a heavy window (all freed - in flight at once)
JobRec g_jobs[kJobRecs];
std::atomic<uint32_t> g_job_next{0};
std::atomic<uint64_t> g_job_wrapped{0}, g_job_ran{0}, g_job_full{0};
thread_local const void* t_job_node = nullptr;

void job_thunk(void* data, void* run_ctx) {
  prof::Scope prof_scope(prof::kJob);  // kJob = the submit (d_runjob) + this run
  auto* r = static_cast<JobRec*>(data);
  const auto fn = r->fn;
  void* const orig = r->data;
  const void* const node = r->node;
  r->busy.store(0, std::memory_order_release);  // each job runs once; its fields are copied
  g_job_ran.fetch_add(1, std::memory_order_relaxed);
  const void* const prev = t_job_node;
  t_job_node = node;
  const int32_t cls = render_nodes::class_of(node);
  const int32_t prev_cls = render_nodes::enter_class(cls);  // our GPU work recorded in a job: its node's class
  {
    prof::Pause engine;
    if (cls >= 0 && ab::measuring()) {
      ab::Span span(cls, true);
      fn(orig, run_ctx);
    } else {
      fn(orig, run_ctx);
    }
  }
  render_nodes::leave_class(prev_cls);
  t_job_node = prev;
}

uint64_t d_runjob(void* dispatcher, const JobDesc* desc, uint8_t priority, void* waiting, void* counter) {
  prof::Scope prof_scope(prof::kJob);
  const void* node = t_node ? t_node : t_job_node;
  if (!node || !desc || !desc->fn) {
    prof::Pause engine;
    return g_orig_runjob(dispatcher, desc, priority, waiting, counter);
  }
  for (uint32_t tries = 0; tries < 64; ++tries) {
    JobRec& r = g_jobs[g_job_next.fetch_add(1, std::memory_order_relaxed) % kJobRecs];
    uint32_t free = 0;
    if (!r.busy.compare_exchange_strong(free, 1, std::memory_order_acquire)) continue;
    r.fn = desc->fn;
    r.data = desc->data;
    r.node = node;
    JobDesc d = *desc;
    d.fn = &job_thunk;
    d.data = &r;
    g_job_wrapped.fetch_add(1, std::memory_order_relaxed);
    prof::Pause engine;
    return g_orig_runjob(dispatcher, &d, priority, waiting, counter);
  }
  g_job_full.fetch_add(1, std::memory_order_relaxed);  // every record in flight: this job runs without its node
  prof::Pause engine;
  return g_orig_runjob(dispatcher, desc, priority, waiting, counter);
}

constexpr uint32_t kMaxRes = 16;
// origin: what the name is - one the engine's code declares (a 32-bit constant from a census), one a client PUBLISHES
// (node_alloc, "<mod>/<name>"), or one a client LOOKS UP by that published name (flow_register with hash 0).
enum Origin : uint8_t { kEngine, kPublished, kByName };
struct Res {
  const char* name;
  uint32_t hash;
  Origin origin;
  std::atomic<uint64_t> hits{0}, misses{0}, outside{0}, changes{0};
  std::atomic<uint32_t> last_id{0};
};
Res g_r[kMaxRes];
static_assert(FlowRecord::kSize == kFlowRequestSize);
std::atomic<uint32_t> g_nr{0};

template <class T>
T rd(const uint8_t* p, uintptr_t off) {
  T v;
  std::memcpy(&v, p + off, sizeof v);
  return v;
}

const uint8_t* flow_data(const uint8_t* ctx) {
  const auto* flow = ctx ? rd<const uint8_t*>(ctx, kNodeCtxFlow) : nullptr;
  return flow ? rd<const uint8_t*>(flow, 0) : nullptr;
}

// As RTAlloc builds a tag: view = ctx+0x34 unless ctx+0x30 bit 0; a 32-bit shift (only its low byte survives).
uint32_t tag_of(const uint8_t* ctx, uint32_t name_hash) {
  const uint32_t view = (rd<uint8_t>(ctx, kNodeCtxFlags) & 1) ? 0u : rd<uint32_t>(ctx, kNodeCtxView);
  return name_hash ^ (view << 24);
}

// The engine's GetResource, guarded. Asked for a name whose entry exists but that is not alive at this node (a
// transient between its allocation and last use only), it faults inside the engine; the same checks run here first and
// the lookup is skipped (id 0) when it would. A name not in the table answers 0 in the engine too.
uint32_t get_id(const uint8_t* data, uint32_t tag, uint8_t thread) {
  uint32_t id = 0;
  const uint32_t n_tab = rd<uint32_t>(data, kFlowTabCount), n_buckets = rd<uint32_t>(data, kFlowTabBucketCount);
  if (!n_tab || !n_buckets) return 0;
  const auto* buckets = rd<const uint8_t*>(data, kFlowTabBuckets);
  const auto* entries = rd<const uint8_t*>(data, kFlowTabEntries);
  const uint32_t stride = rd<uint32_t>(data, kFlowTabStride);
  if (!buckets || !entries) return 0;
  uint32_t i = rd<uint32_t>(buckets, size_t(tag % n_buckets) * 4);
  const uint8_t* e = nullptr;
  for (; i != 0xffffffffu; i = rd<uint32_t>(e, 0)) {
    e = entries + size_t(i) * stride;
    if (rd<uint32_t>(e, 4) == tag && rd<uint32_t>(e, 8) == tag) break;
  }
  if (i == 0xffffffffu) return 0;
  if (!rd<const uint8_t*>(e, kFlowEntryInstance)) {
    uint32_t count = rd<uint32_t>(data, size_t(thread) * kFlowThreadStride + kFlowThreadCount);
    if (count < 1) count = 1;
    const uint64_t key = (uint64_t(thread) << 16) | uint16_t(count - 1);
    const uint32_t n = rd<uint32_t>(e, kFlowEntryIntervalCount);
    const auto* iv = rd<const uint8_t*>(e, kFlowEntryIntervals);
    bool reached = false;
    for (uint32_t k = 0; iv && k < n && !reached; ++k) reached = rd<uint64_t>(iv, size_t(k) * 24 + 8) >= key;
    if (!reached) return 0;  // the engine would fault here
  }
  g_get_resource(data, &id, &tag, thread, false);
  return id;
}

Res* res_of(rg_handle h) {
  return h > 0 && static_cast<uint32_t>(h) <= g_nr.load(std::memory_order_acquire) ? &g_r[h - 1] : nullptr;
}

// Record only real-pass use requests actually accepted by the flow engine.
// The tag is already view-qualified by the native caller.
struct TransparentRequest {
  uint64_t epoch=0,token=0;
  const void* data=nullptr;
  const void* context=nullptr;
  const void* node=nullptr;
  uint32_t tag=0;
  uint8_t thread=0,type=0;
  bool contextValid=false,mainDepthBegin=false;
};
TransparentRequest beforeTransparentRequest(void* data,const uint8_t* req,uint8_t thread,const void* caller);
void afterTransparentRequest(const TransparentRequest& request,bool accepted);

// The one funnel of every RenderFlow request: the census sees it, a removal records its node's declaration run.
bool d_request(void* data, const void* request, uint8_t thread) {
  prof::Scope prof_scope(prof::kRequest);
  const auto* req = static_cast<const uint8_t*>(request);
  if (req && graph_probe::census()) graph_probe::on_request(data, req);
  if (FlowRecord* r = t_rec; r && req) {
    if (r->n < FlowRecord::kMax) {
      std::memcpy(r->req[r->n], req, FlowRecord::kSize);
      r->thread[r->n] = thread;
      ++r->n;
    } else {
      r->overflow = true;
    }
  }
  const auto observation=beforeTransparentRequest(data,req,thread,_ReturnAddress());
  bool accepted=false;
  {
    prof::Pause engine;
    accepted=g_orig_request(data, request, thread);
  }
  afterTransparentRequest(observation,accepted);
  return accepted;
}

void d_process(const void* node, const void* ctx, void* builder) {
  prof::Scope prof_scope(prof::kProcess);
  const void* prev_node = t_node;
  const uint8_t* prev_ctx = t_ctx;
  t_node = node;
  t_ctx = static_cast<const uint8_t*>(ctx);
  {
    prof::Pause engine;
    g_orig(node, ctx, builder);
  }
  t_node = prev_node;
  t_ctx = prev_ctx;
}

// GpuApi texture id -> ID3D12Resource*, from the texture container (docs/internals.md "Resources by name (M5)"): 32768 handles of 0xB0
// after a 0x10 header, refCount at +0 (< 0 = unused), the resource at +8.
void* texture_resource(uint32_t id) {
  if (id == 0 || id > kTexSlots) return nullptr;
  const auto* dev = *reinterpret_cast<const uint8_t* const*>(g_base + kDeviceData);
  if (!dev) return nullptr;
  const uint8_t* h = dev + kTexContainer + kTexHandles + size_t(id - 1) * kTexStride;
  if (rd<int32_t>(h, 0) < 0) return nullptr;
  return rd<void*>(h, kTexResource);
}


// ---- Capture-owned evidence for native deferred first uses ----
// No state is copied from the last CPU callback on another list. Native
// reconciliation supplies the ancestry; actual ExecuteCommandLists supplies
// the order. Source read snapshots never transition the original read texture.
using Microsoft::WRL::ComPtr;
constexpr size_t MaxStateClaims=8,MaxTransparentClaims=4,MaxStateEdges=256;
constexpr size_t NoiseStateStart=MaxStateClaims+MaxTransparentClaims;
constexpr size_t VrsStateStart=NoiseStateStart+RG_DITHER_EVIDENCE_CAPACITY;
constexpr size_t TransparentMaskStateStart=VrsStateStart+RG_COVERAGE_VRS_MAP_CAPACITY;
constexpr size_t StateClaimSlots=TransparentMaskStateStart+2*RG_TRANSPARENT_MASK_CAPACITY;
struct StateMapHeader {uint64_t buckets;uint32_t count,bucketCount;uint64_t entries;uint32_t poolSize,stride;};
struct StateRange {uint16_t first,count;uint32_t all;};
struct StateNode {uint32_t next,hash,key;StateRange range;};
static_assert(sizeof(StateMapHeader)==32 && sizeof(StateNode)==20);
// Keep raw byte copies separate from typed offset reads. In particular a
// literal zero offset with a uintptr_t destination can otherwise select
// the non-template overload (null destination, value-as-size) on Win64.
bool stateReadBytes(const void* from,void* to,size_t bytes) {
  SIZE_T copied=0;return from && ReadProcessMemory(GetCurrentProcess(),from,to,bytes,&copied) && copied==bytes;
}
template<class T> bool stateRead(const void* base,size_t offset,T& out) {
  return base && stateReadBytes(static_cast<const uint8_t*>(base)+offset,&out,sizeof(out));
}
bool stateMap(const void* map,uint32_t id,StateRange& out) {
  StateMapHeader a{},z{};
  if(!id || id>32768 || !stateRead(map,0,a) || !a.count || !a.buckets || !a.entries || !a.bucketCount ||
     a.bucketCount>65536 || a.count>32768 || a.stride!=sizeof(StateNode))return false;
  uint32_t index=UINT_MAX;
  if(!stateRead(reinterpret_cast<const void*>(a.buckets),size_t(id%a.bucketCount)*4,index))return false;
  for(uint32_t steps=0;index!=UINT_MAX && steps<=a.count;++steps) {
    if(index>=32768)return false;
    StateNode n{},again{};const auto* node=reinterpret_cast<const uint8_t*>(a.entries)+size_t(index)*a.stride;
    if(!stateReadBytes(node,&n,sizeof(n)))return false;
    if(n.hash==id && n.key==id) {
      if(!stateReadBytes(node,&again,sizeof(again)) || std::memcmp(&n,&again,sizeof(n)) ||
         !stateRead(map,0,z) || std::memcmp(&a,&z,sizeof(a)))return false;
      out=n.range;return true;
    }
    index=n.next;
  }
  return false;
}
bool rangeState(const void* array,const StateRange& r,uint32_t& value) {
  if(r.all!=0x80000000u){value=r.all;return true;}
  // 337AB0 stores uint16 indices; A1FDA8 manages the uint32 used count.
  struct Array {uint64_t data;uint32_t capacity,used;};
  Array a{},z{};
  if(r.first==UINT16_MAX || !r.count || r.count>64 || !stateRead(array,0,a) ||
     !a.data || a.capacity>65535 || a.used>a.capacity || uint32_t(r.first)+r.count>a.used ||
     !stateRead(reinterpret_cast<const void*>(a.data),size_t(r.first)*4,value) || value==0x80000000u ||
     !stateRead(array,0,z) || std::memcmp(&a,&z,sizeof(a)))return false;
  return true;
}
bool trackerState(const void* tracker,uint32_t id,bool first,uint32_t& out) {
  StateRange r{};const auto* b=static_cast<const uint8_t*>(tracker);
  return tracker && stateMap(b+(first?0x70:0),id,r) && rangeState(b+(first?0xd0:0x60),r,out);
}
bool globalState(const void* global,uint32_t id,uint32_t& out) {
  StateRange r{};const auto* b=static_cast<const uint8_t*>(global);
  return global && stateMap(b+8,id,r) && rangeState(b+0x68,r,out);
}
// Noise has exactly one mip and 64 slices. The plane-zero helper used by
// depth cannot establish a full array statement. Accept a native uniform
// range or an entire stable 64-subresource vector with identical values.
bool wholeNoiseRangeState(const void* array,const StateRange& r,uint32_t& value) {
  if(r.all!=0x80000000u){value=r.all;return true;}
  struct Array {uint64_t data;uint32_t capacity,used;};
  Array a{},z{};std::array<uint32_t,64> states{},confirm{};
  if(r.first==UINT16_MAX || r.count!=states.size() || !stateRead(array,0,a) ||
     !a.data || a.capacity>65535 || a.used>a.capacity || uint32_t(r.first)+r.count>a.used)return false;
  const auto* payload=reinterpret_cast<const uint8_t*>(a.data)+size_t(r.first)*sizeof(uint32_t);
  if(!stateReadBytes(payload,states.data(),sizeof(states)) || !stateReadBytes(payload,confirm.data(),sizeof(confirm)) ||
     states!=confirm || !stateRead(array,0,z) || std::memcmp(&a,&z,sizeof(a)) || states[0]==0x80000000u ||
     !std::all_of(states.begin(),states.end(),[&](uint32_t state){return state==states[0];}))return false;
  value=states[0];return true;
}
enum class NoiseMapLookup { Invalid, Absent, Present };
NoiseMapLookup wholeNoiseMap(const void* map,uint32_t id,StateRange& range) {
  StateMapHeader a{},z{};
  if(!id || id>32768 || !stateRead(map,0,a) || a.count>32768 || a.bucketCount>65536)return NoiseMapLookup::Invalid;
  if(!a.count)return stateRead(map,0,z) && !std::memcmp(&a,&z,sizeof(a))?NoiseMapLookup::Absent:NoiseMapLookup::Invalid;
  if(!a.buckets || !a.entries || !a.bucketCount || a.stride!=sizeof(StateNode))return NoiseMapLookup::Invalid;
  const uint32_t bucket=id%a.bucketCount;
  uint32_t index=UINT32_MAX,firstIndex=UINT32_MAX,steps=0;bool found=false;
  if(!stateRead(reinterpret_cast<const void*>(a.buckets),size_t(bucket)*4,index))return NoiseMapLookup::Invalid;
  firstIndex=index;
  while(index!=UINT32_MAX) {
    if(index>=32768 || ++steps>a.count)return NoiseMapLookup::Invalid;
    StateNode n{},again{};const auto* node=reinterpret_cast<const uint8_t*>(a.entries)+size_t(index)*a.stride;
    if(!stateReadBytes(node,&n,sizeof(n)) || !n.key || n.key>32768 || n.hash!=n.key || n.hash%a.bucketCount!=bucket)
      return NoiseMapLookup::Invalid;
    if(n.key==id) {
      if(found || !stateReadBytes(node,&again,sizeof(again)) || std::memcmp(&n,&again,sizeof(n)))return NoiseMapLookup::Invalid;
      range=n.range;found=true;
    }
    index=n.next;
  }
  if(!stateRead(reinterpret_cast<const void*>(a.buckets),size_t(bucket)*4,index) || index!=firstIndex ||
     !stateRead(map,0,z) || std::memcmp(&a,&z,sizeof(a)))return NoiseMapLookup::Invalid;
  return found?NoiseMapLookup::Present:NoiseMapLookup::Absent;
}
bool wholeNoiseTrackerState(const void* tracker,uint32_t id,bool first,uint32_t& out) {
  if(!tracker)return false;
  StateRange r{},check{};const auto* b=static_cast<const uint8_t*>(tracker);
  const auto* map=b+(first?0x70:0);
  return wholeNoiseMap(map,id,r)==NoiseMapLookup::Present && wholeNoiseRangeState(b+(first?0xd0:0x60),r,out) &&
    wholeNoiseMap(map,id,check)==NoiseMapLookup::Present && !std::memcmp(&r,&check,sizeof(r));
}
bool wholeNoiseTrackerAbsent(const void* tracker,uint32_t id,bool first) {
  StateRange range{};
  return tracker && wholeNoiseMap(static_cast<const uint8_t*>(tracker)+(first?0x70:0),id,range)==NoiseMapLookup::Absent;
}
bool wholeNoiseGlobalState(const void* global,uint32_t id,uint32_t& out) {
  StateRange r{},check{};const auto* b=static_cast<const uint8_t*>(global);
  return global && wholeNoiseMap(b+8,id,r)==NoiseMapLookup::Present && wholeNoiseRangeState(b+0x68,r,out) &&
    wholeNoiseMap(b+8,id,check)==NoiseMapLookup::Present && !std::memcmp(&r,&check,sizeof(r));
}
bool wholeVrsRangeState(const void* array,const StateRange& range,uint32_t& out) {
  if(range.all!=0x80000000u){out=range.all;return true;}
  uint32_t confirm=0;
  return range.count==1 && rangeState(array,range,out) && rangeState(array,range,confirm) && out==confirm;
}
bool wholeVrsTrackerState(const void* tracker,uint32_t id,bool first,uint32_t& out) {
  if(!tracker)return false;
  StateRange range{},confirm{};const auto* b=static_cast<const uint8_t*>(tracker);
  const auto* map=b+(first?0x70:0);
  return wholeNoiseMap(map,id,range)==NoiseMapLookup::Present && wholeVrsRangeState(b+(first?0xd0:0x60),range,out) &&
      wholeNoiseMap(map,id,confirm)==NoiseMapLookup::Present && !std::memcmp(&range,&confirm,sizeof(range));
}
bool wholeVrsGlobalState(const void* global,uint32_t id,uint32_t& out) {
  StateRange range{},confirm{};const auto* b=static_cast<const uint8_t*>(global);
  return global && wholeNoiseMap(b+8,id,range)==NoiseMapLookup::Present && wholeVrsRangeState(b+0x68,range,out) &&
      wholeNoiseMap(b+8,id,confirm)==NoiseMapLookup::Present && !std::memcmp(&range,&confirm,sizeof(range));
}
constexpr uint32_t NoiseReadState=D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE|D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
struct NoiseNativeTexture {
  void* resource=nullptr;
  uint32_t state=0,flags=0;
  uint16_t width=0,height=0,arraySize=0;
  uint8_t kindAndMip=0,format=0;
  bool operator==(const NoiseNativeTexture&)const=default;
};
bool readNoiseTexture(const void* device,uint32_t id,NoiseNativeTexture& out) {
  if(!device || !id || id>e231::kTexSlots)return false;
  const auto* entry=static_cast<const uint8_t*>(device)+e231::kTexContainer+e231::kTexHandles+size_t(id-1)*e231::kTexStride;
  int32_t references=-1;
  const auto* native=entry+e231::kTexResource;
  return stateRead(entry,0,references) && references>0 && stateRead(native,0,out.resource) &&
    stateRead(native,e250::NoiseTextureStateOffset,out.state) && stateRead(native,e250::NoiseTextureFlagsOffset,out.flags) &&
    stateRead(native,e250::NoiseTextureDescOffset,out.width) && stateRead(native,e250::NoiseTextureDescOffset+2,out.height) &&
    stateRead(native,e250::NoiseTextureDescOffset+4,out.arraySize) && stateRead(native,e250::NoiseTextureDescOffset+6,out.kindAndMip) &&
    stateRead(native,e250::NoiseTextureDescOffset+7,out.format);
}
bool sameNoiseTexture(const void* device,uint32_t id,void* resource) {
  NoiseNativeTexture a{},z{};
  return readNoiseTexture(device,id,a) && readNoiseTexture(device,id,z) && a==z && a.resource==resource &&
    a.width==64 && a.height==64 && a.arraySize==64 && (a.kindAndMip&3)==2 && ((a.kindAndMip>>2)&15)==1 &&
    (a.kindAndMip>>6)==0 && a.state==NoiseReadState && (a.flags&0x40)==0;
}
bool sameVrsTexture(const void* device,uint32_t id,void* resource) {
  NoiseNativeTexture a{},z{};
  if(!resource || !readNoiseTexture(device,id,a) || !readNoiseTexture(device,id,z) ||
     !(a==z) || a.resource!=resource || (a.flags&0x40))return false;
  // The actual bound COM image supplies dimension, format, mip and array
  // count. Native metadata supplies its stable live texture slot and size.
  const auto desc=static_cast<ID3D12Resource*>(resource)->GetDesc();
  return desc.Dimension==D3D12_RESOURCE_DIMENSION_TEXTURE2D && desc.Format==DXGI_FORMAT_R8_UINT &&
      desc.Width==a.width && desc.Height==a.height && desc.MipLevels==1 && desc.DepthOrArraySize==1 &&
      desc.SampleDesc.Count==1 && !desc.SampleDesc.Quality;
}
// Enumerate only current texture-tracker keys, validating the hash chains.
// The matched live COM resource is supplied by the actual bound SRV; no
// global texture number, descriptor token, or asset name identifies it here.
bool findNoiseTexture(const void* tracker,const void* device,void* resource,uint32_t& id) {
  id=0;StateMapHeader a{},z{};
  if(!stateRead(tracker,0,a) || !a.count || !a.buckets || !a.entries || !a.bucketCount ||
     a.bucketCount>65536 || a.count>32768 || a.stride!=sizeof(StateNode))return false;
  std::array<uint32_t,256> buckets{};uint32_t seen=0;
  for(uint32_t start=0;start<a.bucketCount;) {
    const uint32_t count=std::min(uint32_t(buckets.size()),a.bucketCount-start);
    if(!stateReadBytes(reinterpret_cast<const uint8_t*>(a.buckets)+size_t(start)*4,buckets.data(),size_t(count)*4))return false;
    for(uint32_t bucket=0;bucket<count;++bucket)
      for(uint32_t index=buckets[bucket];index!=UINT32_MAX;) {
        StateNode node{};
        if(index>=32768 || ++seen>a.count || !stateRead(reinterpret_cast<const void*>(a.entries),size_t(index)*a.stride,node) ||
           !node.key || node.key>e231::kTexSlots || node.hash!=node.key || node.hash%a.bucketCount!=start+bucket)return false;
        const auto* entry=static_cast<const uint8_t*>(device)+e231::kTexContainer+e231::kTexHandles+size_t(node.key-1)*e231::kTexStride;
        void* actual=nullptr;
        if(!stateRead(entry,e231::kTexResource,actual))return false;
        if(actual==resource) {if(id)return false;id=node.key;}
        index=node.next;
      }
    start+=count;
  }
  return id && seen==a.count && stateRead(tracker,0,z) && !std::memcmp(&a,&z,sizeof(a));
}
// Some native textures are omitted deliberately by TransitionTexture. Join
// the observed COM resource to the independent live holder container to
// distinguish that path from incomplete/invalid tracker maps and recover
// the exact key for a direct state lookup. The holder's default state does
// not establish its execution state.
enum class NoiseHolderLookup { Unavailable, Absent, Ambiguous, Found };
NoiseHolderLookup findNoiseHolder(const void* device,void* resource,uint32_t& id) {
  id=0;
  if(!device || !resource)return NoiseHolderLookup::Unavailable;
  constexpr uint32_t blockSlots=128;
  std::array<uint8_t,blockSlots*e231::kTexStride> block{};
  const auto* table=static_cast<const uint8_t*>(device)+e231::kTexContainer+e231::kTexHandles;
  for(uint32_t start=0;start<e231::kTexSlots;start+=blockSlots) {
    const uint32_t count=std::min(blockSlots,e231::kTexSlots-start);
    if(!stateReadBytes(table+size_t(start)*e231::kTexStride,block.data(),size_t(count)*e231::kTexStride))
      return NoiseHolderLookup::Unavailable;
    for(uint32_t i=0;i<count;++i) {
      const auto* entry=block.data()+size_t(i)*e231::kTexStride;
      int32_t references=-1;void* actual=nullptr;
      std::memcpy(&references,entry,sizeof(references));
      std::memcpy(&actual,entry+e231::kTexResource,sizeof(actual));
      if(references<=0 || actual!=resource)continue;
      if(id)return NoiseHolderLookup::Ambiguous;
      id=start+i+1;
    }
  }
  if(!id)return NoiseHolderLookup::Absent;
  NoiseNativeTexture found{},confirm{};
  if(!readNoiseTexture(device,id,found) || !readNoiseTexture(device,id,confirm) ||
     !(found==confirm) || found.resource!=resource)return NoiseHolderLookup::Unavailable;
  return NoiseHolderLookup::Found;
}
// Repeated optional diagnostics of the same view in one recording frame
// should not scan the 5.5 MiB native slot container at every draw. Re-read
// the found holder before interpreting any of its fields or tracker keys.
uint32_t noiseMissingTrackerReason(uint64_t frame,const void* tracker,const void* device,void* resource,uint32_t* holderId=nullptr,uint32_t* bypassId=nullptr) {
  if(holderId)*holderId=0;
  if(bypassId)*bypassId=0;
  struct Cache {uint64_t frame=0;const void* device=nullptr;void* resource=nullptr;uint32_t id=0;
                NoiseHolderLookup lookup=NoiseHolderLookup::Unavailable;};
  thread_local Cache cache{};
  if(cache.frame!=frame || cache.device!=device || cache.resource!=resource) {
    cache={};cache.frame=frame;cache.device=device;cache.resource=resource;
    cache.lookup=findNoiseHolder(device,resource,cache.id);
  }
  if(cache.lookup==NoiseHolderLookup::Absent)return 52;
  if(cache.lookup==NoiseHolderLookup::Ambiguous)return 53;
  if(cache.lookup!=NoiseHolderLookup::Found)return 54;
  NoiseNativeTexture holder{},confirm{};
  if(!readNoiseTexture(device,cache.id,holder) || !readNoiseTexture(device,cache.id,confirm) ||
     !(holder==confirm) || holder.resource!=resource){cache={};return 54;}
  if(holder.flags&0x40){if(bypassId)*bypassId=cache.id;return 55;}
  if(!sameNoiseTexture(device,cache.id,resource))return 46;
  if(holderId)*holderId=cache.id;
  if(!wholeNoiseTrackerAbsent(tracker,cache.id,false) || !wholeNoiseTrackerAbsent(tracker,cache.id,true))return 59;
  const auto* global=static_cast<const uint8_t*>(device)+e250::GlobalTextureStates;
  uint32_t state=0;
  if(wholeNoiseGlobalState(global,cache.id,state))return state==NoiseReadState?56u:57u;
  StateRange range{};
  return wholeNoiseMap(global+8,cache.id,range)==NoiseMapLookup::Absent?58u:59u;
}
constexpr uint32_t ReadStates=D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE|D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE|
  D3D12_RESOURCE_STATE_DEPTH_READ|D3D12_RESOURCE_STATE_COPY_SOURCE|D3D12_RESOURCE_STATE_RESOLVE_SOURCE;
bool stateCovers(uint32_t actual,uint32_t required) {
  return actual==required || (required && !(actual&~ReadStates) && !(required&~ReadStates) && (actual&required)==required);
}
struct StateEdge {
  ComPtr<ID3D12GraphicsCommandList> prefix,body;
  uint64_t prefixGeneration=0,bodyGeneration=0,prefixSubmission=0,bodySubmission=0;
  uint32_t prefixIndex=0,bodyIndex=0,before=0,after=0,currentState=0;
  bool barrierRequired=false,barrierSeen=false;
};
struct StateClaim {
  rg_depth_state_proof proof{};uint64_t epoch=0,frame=0;
  uint32_t texture=0;void* context=nullptr;const void* tracker=nullptr;
  ComPtr<ID3D12Resource> resource;ComPtr<ID3D12GraphicsCommandList> effective;
  uint64_t effectiveGeneration=0;uint32_t required=0,edges=0;bool globalResolved=false;
  bool diagnostic=false,wholeTexture=false,vrsMap=false,transparentMask=false;
  std::array<StateEdge,MaxStateEdges> path;
  // An intra-recording anchor is NOT a submission self-edge.
  ComPtr<ID3D12GraphicsCommandList> anchor;
  uint64_t anchorGeneration=0,anchorSubmission=0;
  uint32_t anchorBefore=0,anchorAfter=0,anchorCurrentState=0;
  bool anchorBarrierSeen=true;
};
bool claimTrackerState(const StateClaim& c,const void* tracker,bool first,uint32_t& out) {
  if(c.vrsMap || c.transparentMask)return wholeVrsTrackerState(tracker,c.texture,first,out);
  return c.wholeTexture?wholeNoiseTrackerState(tracker,c.texture,first,out):trackerState(tracker,c.texture,first,out);
}
bool claimGlobalState(const StateClaim& c,const void* global,uint32_t& out) {
  if(c.vrsMap || c.transparentMask)return wholeVrsGlobalState(global,c.texture,out);
  return c.wholeTexture?wholeNoiseGlobalState(global,c.texture,out):globalState(global,c.texture,out);
}
bool claimRecordingSafe(const StateClaim& c,ID3D12GraphicsCommandList* list,uint64_t generation) {
  if(c.transparentMask)return instance_mask::transparent_state_recording_safe(list,generation,c.resource.Get());
  return c.vrsMap?instance_mask::whole_vrs_recording_safe(list,generation,c.resource.Get()):
                  instance_mask::whole_noise_recording_safe(list,generation,c.resource.Get());
}
struct StateSeed {
  uint64_t serial=0,epoch=0,frame=0,generation=0;
  uint32_t texture=0,state=0,calls=0;
  void* context=nullptr;
  ComPtr<ID3D12Resource> resource,before;
  ComPtr<ID3D12GraphicsCommandList> list;
  bool completed=false,barrierSeen=false,invalid=false;
};
std::array<StateSeed,MaxStateClaims> g_stateSeeds;
struct AliasRecord {
  void* context=nullptr;uint64_t generation=0;
  uint32_t index=0;bool consumed=false;
  ComPtr<ID3D12GraphicsCommandList> list;
  ComPtr<ID3D12Resource> before,after;
  D3D12_RESOURCE_BARRIER barrier{};
};
std::vector<AliasRecord> g_stateAliases;
std::array<StateClaim,StateClaimSlots> g_stateClaims;
std::mutex g_stateMutex;
// The retirement scratch grows with claim capacity. Keep it off an engine
// callback's stack, and prevent a concurrent cancel from overwriting pins.
std::mutex g_stateRetireMutex;
std::array<IUnknown*,StateClaimSlots*(6+2*MaxStateEdges)> g_stateRetirePins{};
std::atomic<bool> g_stateArmed{false},g_stateOverflow{false};
uint64_t g_stateEpoch=1,g_stateSerial=0,g_submitSerial=0;
std::atomic<uint64_t> g_stateFrame{0};
uint32_t g_submitActive=0;
// This fixed-size observation has its own diagnostic capacity and never
// consumes the mandatory native depth claims or their entry budget.
constexpr size_t MaxTransparentUses=128;
struct TransparentHolder {
  const void* instance=nullptr;
  const void* holder=nullptr;
  void* resource=nullptr;
  uint32_t texture=0;
  uint8_t kind=0;
  bool operator==(const TransparentHolder&)const=default;
};
struct TransparentUse {
  const void* data=nullptr;
  const void* mainDepthNode=nullptr;
  const void* mainDepthContext=nullptr;
  uint64_t serial=0,lifetime=0,pendingToken=0;
  uint64_t mainDepthBegin=0;
  uint32_t tag=0,count=0,pending=0,failure=0;
  uint8_t thread=0;
  TransparentHolder holder;
};
std::array<TransparentUse,MaxTransparentUses> g_transparentUses;
uint64_t g_transparentUseSerial=0;
bool g_transparentUseOverflow=false;
std::atomic<uint64_t> g_transparentFlowFrame{0};
std::atomic<bool> g_transparentFlowArmed{false};
std::atomic<bool> g_transparentCodeValid{false};
bool transparentMainDepthBegin(const uint8_t* req,uint8_t thread,const void* caller);

// Walk the same holder path as native GetResource, without invoking it on
// unrelated active tags. Bounded checked reads and stable
// headers are essential here: a texture ID alone cannot identify its holder.
bool transparentHolder(const void* data,uint32_t tag,uint8_t thread,TransparentHolder& out) {
  StateMapHeader map{},again{};
  if(!stateRead(data,kFlowTabBuckets,map) || !map.buckets || !map.entries ||
     !map.count || map.count>65536 || !map.bucketCount || map.bucketCount>65536 ||
     map.stride<0x38 || map.stride>256)return false;
  uint32_t index=UINT_MAX;
  if(!stateRead(reinterpret_cast<const void*>(map.buckets),size_t(tag%map.bucketCount)*4,index))return false;
  for(uint32_t steps=0;index!=UINT_MAX && steps<map.count;++steps) {
    if(index>=65536)return false;
    const auto* entry=reinterpret_cast<const uint8_t*>(map.entries)+size_t(index)*map.stride;
    std::array<uint8_t,0x38> e{},confirm{};
    if(!stateReadBytes(entry,e.data(),e.size()))return false;
    if(rd<uint32_t>(e.data(),4)!=tag || rd<uint32_t>(e.data(),8)!=tag) {
      index=rd<uint32_t>(e.data(),0);continue;
    }
    out.instance=rd<const void*>(e.data(),kFlowEntryInstance);
    if(!out.instance) {
      uint32_t count=0,current=0;
      const auto countOffset=size_t(thread)*kFlowThreadStride+kFlowThreadCount;
      const auto intervals=rd<const uint8_t*>(e.data(),kFlowEntryIntervals);
      const auto n=rd<uint32_t>(e.data(),kFlowEntryIntervalCount);
      if(!intervals || !n || n>65536 || !stateRead(data,countOffset,count))return false;
      const uint64_t key=(uint64_t(thread)<<16)|uint16_t(std::max(count,1u)-1);
      uint64_t end=0;
      for(uint32_t i=0;i<n;++i) {
        if(!stateRead(intervals,size_t(i)*e250::FlowIntervalStride+e250::FlowIntervalEnd,end))return false;
        if(end<key)continue;
        const auto offset=size_t(i?i-1:0)*e250::FlowIntervalStride;
        if(!stateRead(intervals,offset,out.instance))return false;
        break;
      }
      if(!stateRead(data,countOffset,current) || current!=count)return false;
    }
    if(!out.instance || !stateRead(out.instance,e250::FlowInstanceHolder,out.holder) || !out.holder ||
       !stateRead(out.holder,e250::FlowHolderId,out.texture) ||
       !stateRead(out.holder,e250::FlowHolderKind,out.kind) ||
       !stateReadBytes(entry,confirm.data(),confirm.size()) || e!=confirm ||
       !stateRead(data,kFlowTabBuckets,again) || std::memcmp(&map,&again,sizeof(map)))return false;
    if(out.kind)return true; // HandleRequest dispatches nonzero to AliasBuffer.
    const uint8_t* device=nullptr;
    if(!out.texture || out.texture>kTexSlots || !stateRead(reinterpret_cast<const void*>(g_base+kDeviceData),0,device) || !device)return false;
    const auto* handle=device+kTexContainer+kTexHandles+size_t(out.texture-1)*kTexStride;
    int32_t references=-1;
    return stateRead(handle,0,references) && references>=0 &&
      stateRead(handle,kTexResource,out.resource) && out.resource;
  }
  return false;
}

bool transparentHolderStable(const void* data,uint32_t tag,uint8_t thread,TransparentHolder& holder) {
  TransparentHolder confirm{};
  return transparentHolder(data,tag,thread,holder) && transparentHolder(data,tag,thread,confirm) && holder==confirm;
}

bool transparentContext(const void* data,uint8_t thread) {
  return data && t_ctx && t_node && flow_data(t_ctx)==data &&
    rd<uint8_t>(t_ctx,kNodeCtxFlowThread)==thread && tag_of(t_ctx,0)==0 &&
    rd<uint8_t>(static_cast<const uint8_t*>(data),kFlowPhase)==e250::FlowExecutionPhase;
}

TransparentUse* transparentUse(const void* data,uint32_t tag,uint8_t thread,TransparentUse** vacant=nullptr) {
  for(auto& use:g_transparentUses) {
    if(use.data==data && use.tag==tag && use.thread==thread)return &use;
    if(vacant && !*vacant && !use.data)*vacant=&use;
  }
  return nullptr;
}

TransparentRequest beforeTransparentRequest(void* data,const uint8_t* req,uint8_t thread,const void* caller) {
  if(!g_transparentFlowArmed.load() || !g_transparentCodeValid.load() || !data || !req ||
     (req[0]!=kFlowReqUseBegin && req[0]!=kFlowReqUseEnd) ||
     rd<uint8_t>(static_cast<const uint8_t*>(data),kFlowPhase)!=e250::FlowExecutionPhase ||
     gpu_assets::current_frame()!=g_transparentFlowFrame.load())return {};
  const auto tag=rd<uint32_t>(req,4);
  // Only the two statically audited tags are relevant. Nested unrelated
  // RTUse (e.g. BindGlobalConstants) cannot invalidate a D32 identity.
  if(tag!=e250::ModifiedSceneDepthHash && tag!=e250::TransparentColorHash)return {};
  const bool validContext=req[1]==thread && transparentContext(data,thread);
  const bool mainDepthBegin=validContext && tag==e250::ModifiedSceneDepthHash && req[0]==kFlowReqUseBegin &&
    transparentMainDepthBegin(req,thread,caller);
  std::lock_guard lock(g_stateMutex);
  if(!g_transparentFlowArmed.load() || g_transparentUseOverflow ||
     gpu_assets::current_frame()!=g_transparentFlowFrame.load())return {};
  TransparentUse* vacant=nullptr;
  auto* use=transparentUse(data,tag,thread,&vacant);
  if(!use) {
    if(!vacant){g_transparentUseOverflow=true;return {};}
    use=vacant;use->data=data;use->tag=tag;use->thread=thread;
  } else if(req[0]==kFlowReqUseBegin && !use->count && !use->pending) {
    // A previous fully ended scope (e.g. VolumetricClouds) may have had
    // insufficient proof. Its failure must not migrate into a new lifetime
    // established by a completed Begin and the audited native setter.
    *use={};use->data=data;use->tag=tag;use->thread=thread;
  }
  if(use->pending==UINT32_MAX){g_transparentUseOverflow=true;return {};}
  // Concurrent/overlapping requests for this particular tag have no
  // demonstrable order. Balanced *completed* nested uses are allowed.
  if((!validContext || use->pending) && !use->failure)use->failure=9;
  ++use->pending;use->pendingToken=++g_transparentUseSerial;
  use->serial=use->pendingToken;
  return {g_stateEpoch,use->pendingToken,data,t_ctx,t_node,tag,thread,req[0],validContext,mainDepthBegin};
}

void afterTransparentRequest(const TransparentRequest& request,bool accepted) {
  if(!request.epoch)return;
  std::lock_guard lock(g_stateMutex);
  if(!g_transparentFlowArmed.load() || request.epoch!=g_stateEpoch || g_transparentUseOverflow)return;
  auto* use=transparentUse(request.data,request.tag,request.thread);
  if(!use || !use->pending){g_transparentUseOverflow=true;return;}
  const bool stable=request.contextValid && t_ctx==request.context && t_node==request.node && transparentContext(request.data,request.thread) &&
    gpu_assets::current_frame()==g_transparentFlowFrame.load();
  if((!accepted || !stable || use->pendingToken!=request.token) && !use->failure)use->failure=9;
  --use->pending;
  use->serial=++g_transparentUseSerial;
  if(!accepted)return;
  if(request.type==kFlowReqUseBegin) {
    if(use->count==UINT32_MAX){g_transparentUseOverflow=true;return;}
    if(!use->count)use->lifetime=use->serial;
    ++use->count;
  } else {
    // An End of this tag could close the observed native Main scope even
    // when other same-holder uses remain. Without an explicit pair of
    // native Begin/End identities, do not assume a LIFO end association.
    use->mainDepthBegin=0;use->mainDepthNode=nullptr;use->mainDepthContext=nullptr;
    if(!use->count){if(!use->failure)use->failure=9;return;}
    --use->count;
  }
  if(use->count && stable) {
    TransparentHolder holder{};
    uint32_t failure=0;
    if(!transparentHolderStable(request.data,request.tag,request.thread,holder))failure=10;
    else if(holder.kind || !holder.texture)failure=11;
    else if(use->holder.instance && holder!=use->holder)failure=13;
    if(failure){if(!use->failure)use->failure=failure;}
    else {
      use->holder=holder;
      if(request.mainDepthBegin && !use->failure) {
        use->mainDepthBegin=use->serial;use->mainDepthNode=request.node;use->mainDepthContext=request.context;
      }
    }
  } else if(!use->count && !use->pending && !use->failure)*use={};
}

// Revalidate the exact active use at OM and at draw. The lifetime changes
// across a complete end/rebegin even if a native texture ID is reused.
// No engine state or other tag is modified to obtain the observation.
uint32_t readTransparentUse(const void* data,uint32_t tag,uint8_t thread,TransparentUse& out) {
  std::lock_guard lock(g_stateMutex);
  if(!g_transparentFlowArmed.load())return 1;
  if(g_transparentUseOverflow)return 14;
  const auto* use=transparentUse(data,tag,thread);
  if(!use)return 8;
  if(use->failure)return use->failure;
  if(use->pending)return 9;
  if(!use->count)return 8;
  TransparentHolder holder{};
  if(!transparentHolderStable(data,tag,thread,holder))return 10;
  if(holder.kind || !holder.texture)return 11;
  if(holder!=use->holder)return 13;
  out=*use;
  return 0;
}

template<size_t N> bool transparentBytes(uintptr_t rva,const uint8_t (&expected)[N]) {
  uint8_t actual[N]{};
  return stateReadBytes(reinterpret_cast<const void*>(g_base+rva),actual,N) && !std::memcmp(actual,expected,N);
}

bool transparentImageValid() {
  IMAGE_DOS_HEADER dos{};IMAGE_NT_HEADERS64 nt{};
  return stateRead(reinterpret_cast<const void*>(g_base),0,dos) && dos.e_magic==IMAGE_DOS_SIGNATURE &&
    dos.e_lfanew>=static_cast<LONG>(sizeof(dos)) && dos.e_lfanew<0x10000 &&
    stateRead(reinterpret_cast<const void*>(g_base),dos.e_lfanew,nt) && nt.Signature==IMAGE_NT_SIGNATURE &&
    nt.FileHeader.Machine==IMAGE_FILE_MACHINE_AMD64 && nt.OptionalHeader.Magic==IMAGE_NT_OPTIONAL_HDR64_MAGIC &&
    nt.FileHeader.TimeDateStamp==e250::ImageTimestamp && nt.OptionalHeader.SizeOfImage==e250::ImageSize;
}
bool noiseNativeCodeValid() {
  return transparentImageValid() && transparentBytes(e250::NoiseTextureBindA,e250::NoiseTextureBindABytes) &&
    transparentBytes(e250::NoiseTextureBindB,e250::NoiseTextureBindBBytes) &&
    transparentBytes(e250::NoiseTextureDefaultState,e250::NoiseTextureDefaultStateBytes) &&
    transparentBytes(e250::NoiseTextureTrackerGate,e250::NoiseTextureTrackerGateBytes);
}
bool vrsNativeCodeValid() {
  return transparentImageValid() && transparentBytes(e250::VrsImageBind,e250::VrsImageBindBytes) &&
      transparentBytes(e250::VrsFlush,e250::VrsFlushBytes) &&
      transparentBytes(e250::NoiseTextureTrackerGate,e250::NoiseTextureTrackerGateBytes);
}

bool flowHolderCodeValid() {
  return transparentImageValid() &&
    transparentBytes(e250::FlowGetResourceHeadAt,e250::FlowGetResourceHead) &&
    transparentBytes(e250::FlowGetResourceMapAt,e250::FlowGetResourceMap) &&
    transparentBytes(e250::FlowGetResourcePersistentAt,e250::FlowGetResourcePersistent) &&
    transparentBytes(e250::FlowGetResourceIntervalAt,e250::FlowGetResourceInterval) &&
    transparentBytes(e250::FlowSelectInstance,e250::FlowSelectInstanceHead) &&
    transparentBytes(e250::FlowSelectInstanceReturnAt,e250::FlowSelectInstanceReturn) &&
    transparentBytes(e250::FlowHolderKindDispatchAt,e250::FlowHolderKindDispatch);
}

bool transparentCodeValid() {
  return flowHolderCodeValid() &&
    transparentBytes(e250::TransparentDepthSelectAt,e250::TransparentDepthSelect) &&
    transparentBytes(e250::TransparentMainExecute,e250::TransparentMainHead) &&
    transparentBytes(e250::TransparentSetTargets,e250::TransparentSetterHead) &&
    transparentBytes(e250::TransparentMainUnwind,e250::TransparentMainUnwindInfo) &&
    transparentBytes(e250::TransparentSetterUnwind,e250::TransparentSetterUnwindInfo) &&
    transparentBytes(e250::TransparentBeginWrapper,e250::TransparentBeginArgs) &&
    transparentBytes(e250::TransparentBeginUnwind,e250::TransparentBeginUnwindInfo) &&
    transparentBytes(e250::TransparentMainDepthTagAt,e250::TransparentMainDepthTag) &&
    transparentBytes(e250::TransparentMainDepthBeginReturn-sizeof(e250::TransparentMainDepthBeginArgs),e250::TransparentMainDepthBeginArgs) &&
    transparentBytes(e250::TransparentMainReturn-sizeof(e250::TransparentMainArgs),e250::TransparentMainArgs) &&
    transparentBytes(e250::TransparentOmReturn-sizeof(e250::TransparentOmArgs),e250::TransparentOmArgs) &&
    transparentBytes(e250::TransparentAbsentColorAt,e250::TransparentAbsentColor) &&
    transparentBytes(e250::TransparentDepthFieldsAt,e250::TransparentDepthFields) &&
    transparentBytes(e250::TransparentDepthResolver,e250::TransparentDepthResolverHead);
}

bool transparentUnwindEntry(const RUNTIME_FUNCTION* entry,DWORD64 image,uintptr_t begin,uintptr_t end,uintptr_t unwind) {
  return entry && image==g_base && entry->BeginAddress==begin && entry->EndAddress==end && entry->UnwindData==unwind;
}

bool transparentNativeFrames(uintptr_t firstReturn,uintptr_t firstBegin,uintptr_t firstEnd,uintptr_t firstUnwind,
                             uintptr_t mainReturn,CONTEXT& first,CONTEXT& main) {
  __try {
    CONTEXT c{};RtlCaptureContext(&c);
    ULONG_PTR low=0,high=0;GetCurrentThreadStackLimits(&low,&high);
    bool found=false;
    for(uint32_t i=0;i<24;++i) {
      if(c.Rsp<low || c.Rsp>high-sizeof(uintptr_t))return false;
      const auto previous=c.Rsp;DWORD64 image=0,establisher=0;PVOID data=nullptr;
      const auto entry=RtlLookupFunctionEntry(c.Rip,&image,nullptr);
      if(found) {
        if(c.Rip!=g_base+mainReturn ||
           !transparentUnwindEntry(entry,image,e250::TransparentMainExecute,e250::TransparentMainEnd,e250::TransparentMainUnwind))return false;
        main=c;return true;
      }
      if(c.Rip==g_base+firstReturn) {
        if(!transparentUnwindEntry(entry,image,firstBegin,firstEnd,firstUnwind))return false;
        first=c;found=true;
      }
      if(entry)RtlVirtualUnwind(UNW_FLAG_NHANDLER,image,c.Rip,entry,&c,&data,&establisher,nullptr);
      else {c.Rip=*reinterpret_cast<const uintptr_t*>(c.Rsp);c.Rsp+=sizeof(uintptr_t);}
      if(c.Rsp<=previous)return false;
    }
  } __except(EXCEPTION_EXECUTE_HANDLER) {return false;}
  return false;
}

bool transparentMainDepthBegin(const uint8_t* req,uint8_t thread,const void* caller) {
  if(caller!=reinterpret_cast<void*>(g_base+e250::TransparentBeginReturn) || !req ||
     rd<uint32_t>(req,8)!=2 || !transparentCodeValid())return false;
  CONTEXT wrapper{},main{};
  if(!transparentNativeFrames(e250::TransparentBeginReturn,e250::TransparentBeginWrapper,e250::TransparentBeginEnd,
      e250::TransparentBeginUnwind,e250::TransparentMainDepthBeginReturn,wrapper,main))return false;
  uint8_t flags=0,nativeThread=0;uint32_t nativeTag=0;
  return wrapper.Rsp+0x20==reinterpret_cast<uintptr_t>(req) &&
    main.Rdi==reinterpret_cast<uintptr_t>(t_node) && main.R15==reinterpret_cast<uintptr_t>(t_ctx) &&
    main.Rsi==reinterpret_cast<uintptr_t>(t_ctx)+kNodeCtxFlowThread &&
    stateRead(t_node,0x18,flags) && (flags&0x40) &&
    stateRead(reinterpret_cast<const void*>(main.Rsi),0,nativeThread) && nativeThread==thread &&
    stateRead(reinterpret_cast<const void*>(main.Rsp),0x40,nativeTag) && nativeTag==e250::ModifiedSceneDepthHash;
}
using ResolveStateFn=void(*)(void*,void*,const void*,const void*);
using MergeStateFn=void(*)(void*,void*,void*);
ResolveStateFn g_resolveState=nullptr;MergeStateFn g_mergeState=nullptr;
bool g_stateHooks=false;
using AliasStateFn=void(*)(bool,uint32_t,uint32_t);
using ReseedStateFn=void(*)(void*,void*,uint32_t);
AliasStateFn g_aliasState=nullptr,g_aliasBuffer=nullptr;ReseedStateFn g_reseedState=nullptr;
thread_local uint64_t t_stateSeed=0;
struct AliasContext {
  void* context=nullptr;ID3D12GraphicsCommandList* list=nullptr;
  uint64_t generation=0,epoch=0;
  ID3D12Resource* before=nullptr;ID3D12Resource* after=nullptr;
};
thread_local AliasContext* t_stateAlias=nullptr;
struct MergeStateContext {void* out;void* left;void* right;};
thread_local MergeStateContext* t_stateMerge=nullptr;
using ExecuteListsFn=void(STDMETHODCALLTYPE*)(ID3D12CommandQueue*,UINT,ID3D12CommandList* const*);
ExecuteListsFn g_executeLists=nullptr;void** g_queueVt=nullptr;ComPtr<ID3D12CommandQueue> g_stateQueue;
void stateReject(StateClaim& c,uint32_t reason) {c.proof.status=3;c.proof.reason=reason;c.proof.submission_verified=0;}
bool liveStateTexture(const StateClaim& c) {
  if(!c.wholeTexture)return texture_resource(c.texture)==c.resource.Get();
  const uint8_t* device=nullptr;
  return stateRead(reinterpret_cast<const void*>(g_base+e231::kDeviceData),0,device) &&
    (c.vrsMap?sameVrsTexture(device,c.texture,c.resource.Get()):sameNoiseTexture(device,c.texture,c.resource.Get()));
}
void verifyStatePath(StateClaim& c) {
  if(c.proof.status==3 || !c.globalResolved || (!c.edges && !c.anchor))return;
  if(c.anchor && (!c.anchorSubmission || !c.anchorBarrierSeen))return;
  if(c.anchor && c.proof.anchor_source!=3 && !stateCovers(c.anchorCurrentState,c.anchorAfter)){stateReject(c,42);return;}
  for(uint32_t i=0;i<c.edges;++i) {
    const auto& e=c.path[i];if(!e.prefixSubmission || !e.bodySubmission || !e.barrierSeen)return;
    if(e.prefixSubmission>e.bodySubmission ||
       (e.prefixSubmission==e.bodySubmission && e.prefixIndex>=e.bodyIndex)){stateReject(c,14);return;}
    if(!stateCovers(e.currentState,e.after)){stateReject(c,42);return;}
  }
  c.proof.status=2;c.proof.submission_verified=1;
}
void STDMETHODCALLTYPE stateExecuteLists(ID3D12CommandQueue* q,UINT n,ID3D12CommandList* const* lists) {
  // Freeze generations BEFORE native execution; a legal later Reset must not
  // rewrite the identity of the already submitted recording.
  uint64_t epoch=0,submission=0;bool observed=false,counted=false;
  std::array<uint64_t,256> generations{};
  struct FrozenClaim {uint64_t id=0;uint32_t edges=0;bool anchor=false;};
  std::array<FrozenClaim,StateClaimSlots-TransparentMaskStateStart> transparentClaims{};
  if(q==g_stateQueue.Get()) {
    const bool armed=g_stateArmed.load();
    const bool bounded=n<=generations.size() && (!n || lists);
    if(armed && !bounded)g_stateOverflow=true;
    if(armed && bounded)for(UINT i=0;i<n;++i)generations[i]=instance_mask::recording_generation(lists[i]);
    std::lock_guard lock(g_stateMutex);epoch=g_stateEpoch;submission=++g_submitSerial;counted=true;
    observed=armed && bounded && g_stateArmed.load();
    if(g_submitActive++ && g_stateArmed.load())for(auto& c:g_stateClaims)if(c.proof.proof_id)stateReject(c,15);
    if(observed)for(size_t index=TransparentMaskStateStart;index<g_stateClaims.size();++index) {
      auto& c=g_stateClaims[index];if(!c.proof.proof_id || c.proof.status==3)continue;
      auto& frozen=transparentClaims[index-TransparentMaskStateStart];
      frozen.id=c.proof.proof_id;frozen.edges=c.edges;frozen.anchor=bool(c.anchor);
      // Check the recordings while the generations are still current. A
      // later legal Reset after ExecuteCommandLists must not erase the proof.
      for(UINT i=0;i<n;++i) {
        if(c.anchor.Get()==lists[i] && c.anchorGeneration==generations[i] &&
           !claimRecordingSafe(c,c.anchor.Get(),c.anchorGeneration))stateReject(c,48);
        for(uint32_t j=0;j<c.edges;++j) {
          const auto& e=c.path[j];
          if((e.prefix.Get()==lists[i] && e.prefixGeneration==generations[i] && !claimRecordingSafe(c,e.prefix.Get(),e.prefixGeneration)) ||
             (e.body.Get()==lists[i] && e.bodyGeneration==generations[i] && !claimRecordingSafe(c,e.body.Get(),e.bodyGeneration)))stateReject(c,48);
        }
      }
    }
  }
  g_executeLists(q,n,lists); // Never serialize the engine's queue calls.
  if(counted) {
    std::lock_guard lock(g_stateMutex);--g_submitActive;
    if(!observed || epoch!=g_stateEpoch)return;
    for(size_t index=0;index<g_stateClaims.size();++index)if(auto& c=g_stateClaims[index];c.proof.proof_id && c.proof.status!=3) {
      const auto frozen=c.transparentMask?transparentClaims[index-TransparentMaskStateStart]:FrozenClaim{};
      for(UINT i=0;i<n;++i)if(c.anchor.Get()==lists[i] && c.anchorGeneration==generations[i]) {
        if(c.anchorSubmission)stateReject(c,16);
        if(c.transparentMask && (frozen.id!=c.proof.proof_id || !frozen.anchor))stateReject(c,48);
        if(c.wholeTexture && !claimRecordingSafe(c,c.anchor.Get(),c.anchorGeneration))stateReject(c,48);
        c.anchorSubmission=submission;
      }
      for(uint32_t j=0;j<c.edges;++j) {
        auto& e=c.path[j];
        for(UINT i=0;i<n;++i) {
          if(lists[i]==e.prefix.Get() && generations[i]==e.prefixGeneration) {
            if(e.prefixSubmission)stateReject(c,16);
            if(c.transparentMask && (frozen.id!=c.proof.proof_id || j>=frozen.edges))stateReject(c,48);
            if(c.wholeTexture && !claimRecordingSafe(c,e.prefix.Get(),e.prefixGeneration))stateReject(c,48);
            e.prefixSubmission=submission;e.prefixIndex=i;
          }
          if(lists[i]==e.body.Get() && generations[i]==e.bodyGeneration) {
            if(e.bodySubmission)stateReject(c,16);
            if(c.transparentMask && (frozen.id!=c.proof.proof_id || j>=frozen.edges))stateReject(c,48);
            if(c.wholeTexture && !claimRecordingSafe(c,e.body.Get(),e.bodyGeneration))stateReject(c,48);
            e.bodySubmission=submission;e.bodyIndex=i;
          }
        }
      }
      verifyStatePath(c);
    }
  }
}
bool stateQueueHook() {
  if(g_queueVt)return true;
  const uint8_t* device=nullptr;ID3D12CommandQueue* q=nullptr;
  if(!stateRead(reinterpret_cast<const void*>(g_base+e231::kDeviceData),0,device) ||
     !stateRead(device,e231::kDirectQueueInData,q) || !q)return false;
  auto** vt=*reinterpret_cast<void***>(q);DWORD old=0;
  if(!VirtualProtect(vt+10,sizeof(void*),PAGE_EXECUTE_READWRITE,&old))return false;
  g_executeLists=reinterpret_cast<ExecuteListsFn>(vt[10]);g_stateQueue=q;g_queueVt=vt;
  vt[10]=reinterpret_cast<void*>(&stateExecuteLists);VirtualProtect(vt+10,sizeof(void*),old,&old);return true;
}
struct ResolveObservation {uint64_t proof=0,epoch=0;uint32_t required=0,incoming=0;bool global=false,anchor=false,inPlace=false;};
void stateResolve(void* target,void* destination,const void* source,const void* global) {
  if(!g_stateArmed.load()){g_resolveState(target,destination,source,global);return;}
  const auto ret=reinterpret_cast<uintptr_t>(_ReturnAddress())-g_base;
  const bool direct=ret==e250::ResolveFirstReturn,merged=ret==e250::ResolveMergedReturn && t_stateMerge;
  const bool transfer=ret==e250::TransferFirstReturn && !global;
  std::array<ResolveObservation,StateClaimSlots> observed{};
  ID3D12GraphicsCommandList* prefix=nullptr;uint64_t prefixGeneration=0;
  try {
    if(stateRead(target,e231::kCtxCmdList,prefix) && prefix)prefixGeneration=instance_mask::recording_generation(prefix);
    std::lock_guard lock(g_stateMutex);
    const uint8_t* device=nullptr;stateRead(reinterpret_cast<const void*>(g_base+e231::kDeviceData),0,device);
    const bool globalValid=(direct || merged) && device && global==device+e250::GlobalTextureStates;
    for(size_t i=0;i<g_stateClaims.size();++i) {
      auto& c=g_stateClaims[i];if(!c.proof.proof_id || c.proof.status==3 || c.globalResolved)continue;
      const bool fromMerge=merged && (c.context==t_stateMerge->left || c.context==t_stateMerge->right);
      if(source!=c.tracker && !fromMerge)continue;
      if((!globalValid && !transfer) || !prefixGeneration || destination!=static_cast<uint8_t*>(target)+e250::TextureTracker || !liveStateTexture(c)) {stateReject(c,17);continue;}
      ID3D12GraphicsCommandList* current=nullptr;
      if(!stateRead(c.context,e231::kCtxCmdList,current) || current!=c.effective.Get() ||
         instance_mask::recording_generation(c.effective.Get(),false)!=c.effectiveGeneration){stateReject(c,23);continue;}
      if((c.wholeTexture || c.transparentMask) && (!claimRecordingSafe(c,prefix,prefixGeneration) ||
         !claimRecordingSafe(c,c.effective.Get(),c.effectiveGeneration))){stateReject(c,48);continue;}
      uint32_t required=0,incoming=0;
      if(!claimTrackerState(c,source,true,required) || !stateCovers(required,c.required) ||
         (globalValid && !claimGlobalState(c,global,incoming))) {stateReject(c,18);continue;}
      uint32_t before=0;const bool beforeKnown=claimTrackerState(c,destination,false,before);
      if((c.wholeTexture || c.transparentMask) && !beforeKnown && !wholeNoiseTrackerAbsent(destination,c.texture,false)){stateReject(c,47);continue;}
      if(!beforeKnown && globalValid)before=incoming;
      const bool inPlace=prefix==c.effective.Get();
      if(inPlace) {
        if(!globalValid || source!=destination || c.anchor || !c.edges){stateReject(c,19);continue;}
        // The audited merged-root caller clears its local current map before
        // resolving in-place. Its old first-use requirement is NOT an incoming
        // state; only the actual global entry supplies StateBefore here.
        if(beforeKnown){stateReject(c,35);continue;}
        before=incoming;
        c.anchor=prefix;c.anchorGeneration=prefixGeneration;
        c.anchorBefore=before;c.anchorAfter=required;c.anchorCurrentState=before;c.anchorBarrierSeen=before==required;
      } else {
        if(c.edges==c.path.size() || (!c.diagnostic && !instance_mask::reserve_state_evidence())){
          if(!c.diagnostic)g_stateOverflow=true;
          stateReject(c,20);continue;
        }
        auto& edge=c.path[c.edges++];edge.prefix=prefix;edge.prefixGeneration=prefixGeneration;
        edge.body=c.effective;edge.bodyGeneration=c.effectiveGeneration;
        edge.before=before;edge.after=required;
        // A transfer without a destination entry defers to its next ancestor.
        edge.barrierRequired=(beforeKnown || globalValid) && before!=required;
        edge.barrierSeen=!edge.barrierRequired;
        edge.currentState=edge.barrierRequired?before:required;
      }
      uint32_t recorded=0;const bool anchor=beforeKnown &&
        (c.wholeTexture?instance_mask::recorded_whole_noise_state(prefix,prefixGeneration,c.resource.Get(),&recorded):
         instance_mask::recorded_texture_state(prefix,prefixGeneration,c.resource.Get(),&recorded)) && recorded==before;
      observed[i]={c.proof.proof_id,g_stateEpoch,required,incoming,globalValid,anchor,inPlace};
    }
  }catch(...){g_stateOverflow=true;}
  g_resolveState(target,destination,source,global);
  try {
    std::lock_guard lock(g_stateMutex);
    for(size_t i=0;i<observed.size();++i) {
      const auto& o=observed[i];auto& c=g_stateClaims[i];
      if(!o.proof || o.epoch!=g_stateEpoch || c.proof.proof_id!=o.proof || c.proof.status==3)continue;
      ID3D12GraphicsCommandList* current=nullptr;ID3D12GraphicsCommandList* targetNow=nullptr;
      if(!stateRead(c.context,e231::kCtxCmdList,current) || current!=c.effective.Get() ||
         !stateRead(target,e231::kCtxCmdList,targetNow) || targetNow!=prefix ||
         instance_mask::recording_generation(prefix,false)!=prefixGeneration ||
         instance_mask::recording_generation(c.effective.Get(),false)!=c.effectiveGeneration){stateReject(c,23);continue;}
      uint32_t after=0;
      if(!liveStateTexture(c) || !claimTrackerState(c,destination,false,after) || !stateCovers(after,o.required)) {stateReject(c,19);continue;}
      if(c.edges==1 || o.inPlace)c.proof.resolved_state=after;
      c.proof.resolution_edges=c.edges;c.context=target;c.tracker=destination;c.effective=prefix;c.effectiveGeneration=prefixGeneration;
      if(o.global){c.globalResolved=true;c.proof.anchor_source=2;}
      else if(!claimTrackerState(c,destination,true,c.required)) {
        if((c.wholeTexture || c.transparentMask) && !wholeNoiseTrackerAbsent(destination,c.texture,true)){stateReject(c,47);continue;}
        if(o.anchor){c.globalResolved=true;c.proof.anchor_source=1;}
        else {stateReject(c,21);continue;}
      }
      verifyStatePath(c);
    }
  }catch(...){g_stateOverflow=true;}
}
void stateMerge(void* out,void* left,void* right) {
  if(!g_stateArmed.load()){g_mergeState(out,left,right);return;}
  MergeStateContext context{out,left,right};auto* previous=t_stateMerge;
  if(reinterpret_cast<uintptr_t>(_ReturnAddress())-g_base==e250::MergeFirstReturn)t_stateMerge=&context;
  g_mergeState(out,left,right);t_stateMerge=previous;
}

// Observe the complete native alias sender AND its actual reseed invocation.
// The local result after the audited reseed is authoritative. An unlocked
// snapshot of the global map is not misrepresented as its atomically read source.
void recordNativeAlias(const AliasContext& a) {
  D3D12_RESOURCE_BARRIER* data=nullptr;uint32_t count=0,capacity=0;ID3D12GraphicsCommandList* list=nullptr;
  if(!a.context || !a.generation || !a.after ||
     !stateRead(a.context,e231::kCtxCmdList,list) || list!=a.list ||
     instance_mask::recording_generation(list,false)!=a.generation ||
     !stateRead(a.context,0x528,data) || !stateRead(a.context,0x534,count) || !stateRead(a.context,0x530,capacity) ||
     !data || !count || count>capacity || count>131072)return;
  D3D12_RESOURCE_BARRIER b{};
  if(!stateReadBytes(data+count-1,&b,sizeof(b)) || b.Type!=D3D12_RESOURCE_BARRIER_TYPE_ALIASING || b.Flags ||
      b.Aliasing.pResourceBefore!=a.before || b.Aliasing.pResourceAfter!=a.after)return;
  std::lock_guard lock(g_stateMutex);if(a.epoch!=g_stateEpoch)return;
  size_t perList=0;for(const auto& item:g_stateAliases)if(item.list.Get()==list && item.generation==a.generation)++perList;
  if(perList>=1024 || !instance_mask::reserve_state_evidence()){g_stateOverflow=true;return;}
  try {
    AliasRecord r;r.context=a.context;r.generation=a.generation;r.index=count-1;r.list=list;r.before=a.before;r.after=a.after;r.barrier=b;
    g_stateAliases.push_back(std::move(r));
  }catch(...){instance_mask::release_state_evidence(1);g_stateOverflow=true;}
}
void stateReseed(void* global,void* tracker,uint32_t texture) {
  const auto serial=t_stateSeed;
  const auto caller=reinterpret_cast<uintptr_t>(_ReturnAddress())-g_base;
  if(t_stateAlias && caller==e250::ReseedTextureReturn &&
      tracker==static_cast<uint8_t*>(t_stateAlias->context)+e250::TextureTracker &&
      texture_resource(texture)==t_stateAlias->after)recordNativeAlias(*t_stateAlias);
  g_reseedState(global,tracker,texture);
  if(!serial)return;
  std::lock_guard lock(g_stateMutex);
  for(auto& seed:g_stateSeeds)if(seed.serial==serial && seed.epoch==g_stateEpoch) {
    const uint8_t* device=nullptr;ID3D12GraphicsCommandList* list=nullptr;uint32_t result=0;
    const bool valid=caller==e250::ReseedTextureReturn && ++seed.calls==1 && texture==seed.texture &&
      tracker==static_cast<uint8_t*>(seed.context)+e250::TextureTracker &&
      stateRead(reinterpret_cast<const void*>(g_base+e231::kDeviceData),0,device) && device && global==device+e250::GlobalTextureStates &&
      stateRead(seed.context,e231::kCtxCmdList,list) && list==seed.list.Get() &&
      instance_mask::recording_generation(list,false)==seed.generation && texture_resource(texture)==seed.resource.Get() &&
      trackerState(tracker,texture,false,result);
    if(valid){seed.state=result;seed.completed=true;}else seed.invalid=true;
  }
}
void stateAlias(bool discard,uint32_t texture,uint32_t before) {
  uint64_t serial=0,epoch=0;
  AliasContext alias;
  if(g_stateArmed.load() && gpu_assets::current_frame()==g_stateFrame.load())try {
    // Only the two named capture depth resources enter this small evidence pool.
    // Other alias barriers still invalidate history through the COM observer.
    void* named=nullptr;
    uint32_t view=UINT_MAX;uint64_t node=0;
    const bool watched=owner_context(&view,&node) && view==0 &&
      (resolve_here(0x61f178d4,&named)==texture || resolve_here(e250::ModifiedSceneDepthHash,&named)==texture);
    auto* context=static_cast<uint8_t*>(g_get_ctx());ID3D12GraphicsCommandList* list=nullptr;
    auto* resource=static_cast<ID3D12Resource*>(texture_resource(texture));
    const auto generation=context && stateRead(context,e231::kCtxCmdList,list)?instance_mask::recording_generation(list):0;
    if(resource && generation){std::lock_guard lock(g_stateMutex);alias={context,list,generation,g_stateEpoch,static_cast<ID3D12Resource*>(texture_resource(before)),resource};}
    if(watched && resource && named==resource && generation) {
      std::lock_guard lock(g_stateMutex);epoch=g_stateEpoch;
      StateSeed* slot=nullptr;for(auto& seed:g_stateSeeds)if(!seed.serial){slot=&seed;break;}
      if(!slot || !instance_mask::reserve_state_evidence())g_stateOverflow=true;
      else {
        auto& seed=*slot;seed.serial=serial=++g_stateSerial;seed.epoch=epoch;seed.frame=g_stateFrame.load();
        seed.context=context;seed.generation=generation;seed.texture=texture;seed.resource=resource;seed.list=list;
        seed.before=static_cast<ID3D12Resource*>(texture_resource(before));
      }
    }
  }catch(...){g_stateOverflow=true;}
  const auto previous=t_stateSeed;auto* previousAlias=t_stateAlias;t_stateSeed=serial;t_stateAlias=alias.context?&alias:nullptr;
  g_aliasState(discard,texture,before); // Never call native code under our locks.
  t_stateSeed=previous;t_stateAlias=previousAlias;
  if(serial) {
    std::lock_guard lock(g_stateMutex);
    for(auto& seed:g_stateSeeds)if(seed.serial==serial && seed.epoch==epoch && epoch==g_stateEpoch) {
      ID3D12GraphicsCommandList* list=nullptr;
      if(!seed.completed || seed.calls!=1 || texture_resource(texture)!=seed.resource.Get() ||
         !stateRead(seed.context,e231::kCtxCmdList,list) || list!=seed.list.Get() ||
         instance_mask::recording_generation(list,false)!=seed.generation)seed.invalid=true;
    }
  }
}
void stateBufferAlias(bool discard,uint32_t after,uint32_t before) {
  AliasContext alias;
  if(g_stateArmed.load() && gpu_assets::current_frame()==g_stateFrame.load())try {
    void* context=g_get_ctx();ID3D12GraphicsCommandList* list=nullptr;
    const auto generation=context && stateRead(context,e231::kCtxCmdList,list)?instance_mask::recording_generation(list):0;
    auto* resource=static_cast<ID3D12Resource*>(engine_buffer(after,nullptr));
    if(resource && generation) {std::lock_guard lock(g_stateMutex);alias={context,list,generation,g_stateEpoch,static_cast<ID3D12Resource*>(engine_buffer(before,nullptr)),resource};}
  }catch(...){g_stateOverflow=true;}
  g_aliasBuffer(discard,after,before);
  if(alias.context)recordNativeAlias(alias);
}

}  // namespace

void* engine_buffer(uint32_t id, uint64_t* bytes) {
  if (bytes) *bytes = 0;
  if (id == 0 || id > kTexSlots) return nullptr;
  const auto* dev = *reinterpret_cast<const uint8_t* const*>(g_base + kDeviceData);
  if (!dev) return nullptr;
  const uint8_t* h = dev + kBufContainer + kTexHandles + size_t(id - 1) * kTexStride;
  if (rd<int32_t>(h, 0) < 0) return nullptr;
  auto* res = rd<ID3D12Resource*>(h, kBufResource);
  if (res && bytes) *bytes = res->GetDesc().Width;
  return res;
}

uint64_t engine_buffer_va(uint32_t id, uint64_t* bytes) {
  if (bytes) *bytes = 0;
  if (id == 0 || id > kTexSlots) return 0;
  const auto* dev = *reinterpret_cast<const uint8_t* const*>(g_base + kDeviceData);
  if (!dev) return 0;
  const uint8_t* h = dev + kBufContainer + kTexHandles + size_t(id - 1) * kTexStride;
  if (rd<int32_t>(h, 0) < 0) return 0;
  auto* res = rd<ID3D12Resource*>(h, kBufResource);
  const uint64_t va = rd<uint64_t>(dev + kBufferVa + size_t(id - 1) * kBufferStride, 0);
  if (!res || !va) return 0;
  const uint64_t base = res->GetGPUVirtualAddress(), end = base + res->GetDesc().Width;
  if (va < base || va >= end) return 0;  // not this resource's: refuse rather than guess
  if (bytes) *bytes = end - va;
  return va;
}

void want() { g_want.store(true); }
bool attached() { return g_attached; }
bool declaring(const void* ctx) {
  const uint8_t* data = flow_data(static_cast<const uint8_t*>(ctx));
  return data && data[kFlowPhase] == kFlowPhaseDeclare;
}
bool owner_context(uint32_t* view, uint64_t* node_hash) {
  if (!t_ctx || !t_node) return false; // Job-only context has no verified view.
  *view = (t_ctx[kNodeCtxFlags] & 1) ? 0u : (rd<uint32_t>(t_ctx,kNodeCtxView) & 0xffu);
  *node_hash = node_name_hash(t_node);
  return true;
}

void native_state_begin(uint64_t frame) {
  std::lock_guard lock(g_stateMutex);g_stateFrame=frame;
  g_stateArmed=g_stateHooks && stateQueueHook();
}
void transparent_depth_begin(uint64_t frame) {
  std::lock_guard lock(g_stateMutex);
  g_transparentUses={};g_transparentUseOverflow=false;
  g_transparentCodeValid=transparentCodeValid();
  g_transparentFlowFrame=frame;
  g_transparentFlowArmed=g_req_attached && frame!=0;
}
enum class TransparentStateKind { None, Depth, Color };
static bool nativeTextureState(uint64_t frame,uint32_t hash,void* list,void* resource,uint64_t generation,
                               bool requireReseed,bool diagnostic,uint32_t validatedId,rg_depth_state_proof* out,
                               TransparentStateKind transparentKind=TransparentStateKind::None,uint64_t existingProof=0) {
  if(!out)return false;*out={};out->reason=1;out->status=3;out->recording_generation=generation;
  if(!g_stateHooks){out->reason=37;return false;}
  if(!g_stateArmed.load() || frame!=g_stateFrame.load()){out->reason=33;return false;}
  if(!frame || !generation || !list || !resource || !t_ctx || !t_node || declaring(t_ctx))return false;
  auto* context=static_cast<uint8_t*>(g_get_ctx());void* actual=nullptr;
  if(!context || !stateRead(context,e231::kCtxCmdList,actual) || actual!=list)return false;
  void* resolved=nullptr;
  uint32_t id=0;
  if(diagnostic) {
    TransparentHolder holder{},confirm{};
    const auto* data=flow_data(t_ctx);
    const auto thread=rd<uint8_t>(t_ctx,kNodeCtxFlowThread);
    if(transparentHolder(data,hash,thread,holder) && transparentHolder(data,hash,thread,confirm) &&
       holder==confirm && !holder.kind && holder.texture==validatedId) {
      id=holder.texture;resolved=holder.resource;
    }
  } else id=resolve_here(hash,&resolved);
  if(!id || resolved!=resource){out->reason=29;return false;}
  const bool transparent=transparentKind!=TransparentStateKind::None;
  uint32_t local=0,first=0;auto* tracker=context+e250::TextureTracker;
  const auto readState=transparent?wholeVrsTrackerState:trackerState;
  if(!readState(tracker,id,false,local)){out->reason=2;return false;}
  out->local_state=local;
  const bool firstKnown=readState(tracker,id,true,first);
  constexpr uint32_t transparentDepthRead=D3D12_RESOURCE_STATE_DEPTH_READ|D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
  constexpr uint32_t transparentDepthAllowed=transparentDepthRead|D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
  if((transparentKind==TransparentStateKind::Color && local!=D3D12_RESOURCE_STATE_RENDER_TARGET) ||
     (transparentKind==TransparentStateKind::Depth && ((local&transparentDepthRead)!=transparentDepthRead || (local&~transparentDepthAllowed))) ||
     (!transparent && diagnostic && (!(local&D3D12_RESOURCE_STATE_DEPTH_READ) || (local&~ReadStates)))) {
    out->reason=24;return false;
  }
  // An absent local COM state is not permission to override an observed
  // conflicting state or an invalidated recording. Require the exact native
  // tracker state and its first-use requirement to be stable at this draw.
  if(transparent) {
    uint32_t confirmLocal=0,confirmFirst=0;
    if(!firstKnown || !readState(tracker,id,false,confirmLocal) || confirmLocal!=local ||
       !readState(tracker,id,true,confirmFirst) || confirmFirst!=first ||
       !instance_mask::noise_recording_untracked(list,generation,resource) ||
       !stateCovers(first,local)) {out->reason=24;return false;}
  }
  std::lock_guard lock(g_stateMutex);
  if(transparent && g_stateOverflow.load()){out->reason=33;return false;}
  const StateSeed* seed=nullptr;uint32_t seedFailure=requireReseed?31:32;
  for(const auto& s:g_stateSeeds)if(s.serial &&
      s.frame==frame && s.epoch==g_stateEpoch && s.texture==id && s.context==context &&
      s.list.Get()==list && s.generation==generation && s.resource.Get()==resource) {
    if(s.invalid){seedFailure=38;continue;}
    if(!s.completed){seedFailure=39;continue;}
    if(!s.barrierSeen){seedFailure=40;continue;}
    if(s.state!=local){seedFailure=41;continue;}
    if(seed){out->reason=30;return false;}seed=&s;
  }
  if(transparent && seed){out->reason=24;return false;}
  if((requireReseed || !firstKnown) && !seed){out->reason=seedFailure;return false;}
  if(!seed && !stateCovers(first,local)){out->reason=24;return false;}
  if(!seed && frame!=g_stateFrame.load()){out->reason=33;return false;}
  if(!stateQueueHook()){out->reason=3;return false;}
  const size_t start=transparent?TransparentMaskStateStart:diagnostic?MaxStateClaims:0;
  const size_t end=transparent?StateClaimSlots:diagnostic?NoiseStateStart:MaxStateClaims;
  if(transparent) {
    // Reuse a claim only while this exact recording and both current and
    // first-use states are unchanged. The after-draw check must find the
    // very same claim, never allocate a replacement.
    for(size_t i=start;i<end;++i) {
      const auto& c=g_stateClaims[i];
      if(c.proof.proof_id && (!existingProof || c.proof.proof_id==existingProof) &&
         c.transparentMask && c.proof.status==1 && !c.globalResolved && c.epoch==g_stateEpoch && c.frame==frame &&
         c.context==context && c.tracker==tracker && c.texture==id && c.resource.Get()==resource &&
         c.effective.Get()==list && c.effectiveGeneration==generation && c.proof.local_state==local && c.required==first) {
        *out=c.proof;return true;
      }
    }
    if(existingProof){out->reason=23;return false;}
  }
  for(size_t i=start;i<end;++i)if(auto& c=g_stateClaims[i];!c.proof.proof_id) {
    if(!diagnostic && !instance_mask::reserve_state_evidence()){g_stateOverflow=true;out->reason=20;return false;}
    if(transparent && !instance_owners::reserve_diagnostic_bytes(sizeof(StateClaim))){out->reason=49;return false;}
    c.diagnostic=diagnostic;c.transparentMask=transparent;
    c.proof.proof_id=++g_stateSerial;c.proof.recording_generation=generation;
    c.proof.status=1;c.proof.reason=0;c.proof.state_source=seed?3:2;c.proof.local_state=local;c.proof.first_state=seed?seed->state:first;
    c.epoch=g_stateEpoch;c.frame=frame;c.texture=id;c.context=context;c.tracker=tracker;
    c.resource=static_cast<ID3D12Resource*>(resource);c.effective=static_cast<ID3D12GraphicsCommandList*>(list);
    c.effectiveGeneration=generation;c.required=first;
    if(seed) {
      c.globalResolved=true;c.proof.resolved_state=seed->state;c.proof.anchor_source=3;
      c.anchor=static_cast<ID3D12GraphicsCommandList*>(list);c.anchorGeneration=generation;
    }
    *out=c.proof;g_stateArmed=true;return true;
  }
  if(!diagnostic)g_stateOverflow=true;
  out->reason=20;return false;
}

bool native_texture_state(uint64_t frame,uint32_t hash,void* list,void* resource,uint64_t generation,
                          bool requireReseed,rg_depth_state_proof* out) {
  return nativeTextureState(frame,hash,list,resource,generation,requireReseed,false,0,out);
}

bool transparent_mask_state(uint64_t frame,void* list,void* resource,uint64_t generation,
                            uint32_t id,bool color,uint64_t existingProof,rg_depth_state_proof* out) {
  return nativeTextureState(frame,color?e250::TransparentColorHash:e250::ModifiedSceneDepthHash,
      list,resource,generation,false,true,id,out,color?TransparentStateKind::Color:TransparentStateKind::Depth,existingProof);
}

bool native_noise_bypass_current(void* resource,uint32_t holder) {
  const uint8_t* device=nullptr;NoiseNativeTexture a{},z{};
  return resource && holder && noiseNativeCodeValid() && stateRead(reinterpret_cast<const void*>(g_base+e231::kDeviceData),0,device) &&
      readNoiseTexture(device,holder,a) && readNoiseTexture(device,holder,z) && a==z && a.resource==resource &&
      a.width==64 && a.height==64 && a.arraySize==64 && (a.kindAndMip&3)==2 && ((a.kindAndMip>>2)&15)==1 &&
      (a.kindAndMip>>6)==0 && (a.flags&0x40);
}
bool native_noise_state(uint64_t frame,void* context,void* list,void* resource,uint64_t generation,rg_depth_state_proof* out,uint32_t* bypassHolder) {
  if(bypassHolder)*bypassHolder=0;
  if(!out)return false;*out={};out->status=3;out->reason=1;out->recording_generation=generation;
  if(!g_stateHooks){out->reason=37;return false;}
  if(!g_stateArmed.load() || !frame || frame!=g_stateFrame.load()){out->reason=33;return false;}
  if(!noiseNativeCodeValid()){out->reason=43;return false;}
  if(!context || !list || !resource || !generation || !g_get_ctx || g_get_ctx()!=context ||
     !t_ctx || !t_node || declaring(t_ctx))return false;
  void* actual=nullptr;uint32_t pending=0;uint8_t const* device=nullptr;
  if(!stateRead(context,e231::kCtxCmdList,actual) || actual!=list)return false;
  if(!stateRead(context,0x534,pending) || pending){out->reason=44;return false;}
  if(!stateRead(reinterpret_cast<const void*>(g_base+e231::kDeviceData),0,device) || !device)return false;
  const auto desc=static_cast<ID3D12Resource*>(resource)->GetDesc();
  // The actual 2.5 t67 shape is the only supported native whole-texture
  // claim. Other shapes may use the explicit per-subresource proof instead.
  if(desc.Dimension!=D3D12_RESOURCE_DIMENSION_TEXTURE2D || desc.Width!=64 || desc.Height!=64 ||
     desc.DepthOrArraySize!=64 || desc.MipLevels!=1 ||
     (desc.Format!=DXGI_FORMAT_R16G16B16A16_UNORM && desc.Format!=DXGI_FORMAT_R16G16B16A16_TYPELESS) ||
     desc.SampleDesc.Count!=1 || desc.Flags!=D3D12_RESOURCE_FLAG_NONE){out->reason=46;return false;}
  if(!instance_mask::whole_noise_recording_safe(list,generation,resource)){out->reason=48;return false;}
  const auto* tracker=static_cast<const uint8_t*>(context)+e250::TextureTracker;
  uint32_t currentId=0,firstId=0,local=0,first=0;
  bool currentFound=findNoiseTexture(tracker,device,resource,currentId);
  bool firstFound=findNoiseTexture(tracker+0x70,device,resource,firstId);
  if(!currentFound || !firstFound) {
    uint32_t holderId=0;
    const uint32_t reason=noiseMissingTrackerReason(frame,tracker,device,resource,&holderId,bypassHolder);
    if(reason==55){out->reason=55;return false;}
    // Enumerating every key can fail on a malformed/unrelated chain. A
    // unique live holder plus both independently validated hash lookups for
    // that exact key is enough; don't discard it because another key failed.
    uint32_t checkedFirst=0,checkedCurrent=0,confirmed=0;
    const bool specificFirst=holderId && wholeNoiseTrackerState(tracker,holderId,true,checkedFirst);
    const bool specificCurrent=holderId && wholeNoiseTrackerState(tracker,holderId,false,checkedCurrent);
    if((!firstFound && specificFirst) || (!currentFound && specificCurrent)) {
      if(findNoiseHolder(device,resource,confirmed)!=NoiseHolderLookup::Found || confirmed!=holderId ||
         (firstFound && firstId!=confirmed) || (currentFound && currentId!=confirmed)){
        out->reason=59;return false;
      }
      if(specificFirst){firstFound=true;firstId=confirmed;}
      if(specificCurrent){currentFound=true;currentId=confirmed;}
    }
    if(!currentFound && !firstFound){out->reason=reason;return false;}
  }
  if(!firstFound){out->reason=60;return false;}
  if(currentFound && currentId!=firstId){out->reason=53;return false;}
  const uint32_t id=firstId;
  if(!sameNoiseTexture(device,id,resource)){out->reason=46;return false;}
  if(!wholeNoiseTrackerState(tracker,id,true,first)){
    out->reason=47;return false;
  }
  if(currentFound) {
    if(!wholeNoiseTrackerState(tracker,id,false,local)){out->reason=47;return false;}
  } else {
    // A native first-use entry supplies the complete deferred requirement
    // even if the current map contains no entry for the resource yet. Only
    // a positively absent map AND an untouched list journal support this
    // conclusion; an unreadable/mixed current state never substitutes zero.
    if(!wholeNoiseTrackerAbsent(tracker,id,false) ||
       !instance_mask::noise_recording_untracked(list,generation,resource)){out->reason=59;return false;}
    local=first;
  }
  out->local_state=local;out->first_state=first;
  // Both the native first-use requirement and the current whole-array state
  // must be exactly the observed default shader-read flags. No source
  // transition is inserted by us to make this claim true.
  if(local!=NoiseReadState || first!=NoiseReadState){out->reason=24;return false;}
  std::lock_guard lock(g_stateMutex);
  uint32_t checkLocal=0,checkFirst=0;
  if(!g_stateArmed.load() || frame!=g_stateFrame.load() || g_stateOverflow.load()){
    out->reason=33;return false;
  }
  const bool currentConfirmed=currentFound?wholeNoiseTrackerState(tracker,id,false,checkLocal) && checkLocal==local:
    wholeNoiseTrackerAbsent(tracker,id,false) && instance_mask::noise_recording_untracked(list,generation,resource);
  if(!sameNoiseTexture(device,id,resource) || !currentConfirmed ||
     !wholeNoiseTrackerState(tracker,id,true,checkFirst) || checkFirst!=first ||
     !stateRead(context,0x534,pending) || pending || !stateRead(context,e231::kCtxCmdList,actual) || actual!=list){
    out->reason=47;return false;
  }
  if(!stateQueueHook()){out->reason=3;return false;}
  for(size_t i=NoiseStateStart;i<VrsStateStart;++i)if(auto& c=g_stateClaims[i];!c.proof.proof_id) {
    if(!instance_owners::reserve_diagnostic_bytes(sizeof(StateClaim))){out->reason=49;return false;}
    c.diagnostic=true;c.wholeTexture=true;
    c.proof.proof_id=++g_stateSerial;c.proof.recording_generation=generation;
    c.proof.status=1;c.proof.state_source=2;c.proof.local_state=local;c.proof.first_state=first;
    c.epoch=g_stateEpoch;c.frame=frame;c.texture=id;c.context=context;c.tracker=tracker;
    c.resource=static_cast<ID3D12Resource*>(resource);c.effective=static_cast<ID3D12GraphicsCommandList*>(list);
    c.effectiveGeneration=generation;c.required=first;
    *out=c.proof;return true;
  }
  out->reason=20;return false;
}

namespace {
struct VrsTrackerObservation {
  void* context=nullptr;
  const uint8_t* device=nullptr;
  const void* tracker=nullptr;
  uint32_t texture=0;
  bool operator==(const VrsTrackerObservation&)const=default;
};
bool vrsTrackerObservation(uint64_t frame,void* list,void* resource,uint64_t generation,VrsTrackerObservation& out) {
  if(!frame || !list || !resource || !generation || !g_stateArmed.load() || g_stateFrame.load()!=frame ||
     gpu_assets::current_frame()!=frame || !g_get_ctx || !t_ctx || !t_node || declaring(t_ctx))return false;
  uint32_t view=UINT32_MAX;uint64_t node=0;
  if(!owner_context(&view,&node) || view!=0 || !vrsNativeCodeValid())return false;
  void* context=g_get_ctx();void* actual=nullptr;void* extended=nullptr;
  const uint8_t* device=nullptr;uint32_t id=0,pending=0,local=0,first=0,joined=0;
  if(!stateRead(context,e231::kCtxCmdList,actual) || actual!=list ||
     !stateRead(context,e250::VrsList5Offset,extended) || extended!=list ||
     !stateRead(context,e250::VrsImageRefOffset,id) || !stateRead(context,0x534,pending) || pending ||
     !stateRead(reinterpret_cast<const void*>(g_base+e231::kDeviceData),0,device) ||
     !sameVrsTexture(device,id,resource) || !instance_mask::whole_vrs_recording_safe(list,generation,resource))return false;
  const auto* tracker=static_cast<const uint8_t*>(context)+e250::TextureTracker;
  constexpr auto state=D3D12_RESOURCE_STATE_SHADING_RATE_SOURCE;
  if(!findNoiseTexture(tracker,device,resource,joined) || joined!=id ||
     !wholeVrsTrackerState(tracker,id,false,local) || !wholeVrsTrackerState(tracker,id,true,first) ||
     local!=state || first!=state)return false;
  out={context,device,tracker,id};return true;
}
}
bool native_vrs_state_current(uint64_t frame,void* list,void* resource,uint64_t generation,uint32_t texture) {
  VrsTrackerObservation observation{};
  return texture && vrsTrackerObservation(frame,list,resource,generation,observation) && observation.texture==texture;
}
bool native_vrs_state(uint64_t frame,void* list,void* resource,uint64_t generation,uint32_t* texture,rg_depth_state_proof* out) {
  if(!out || !texture)return false;
  *texture=0;*out={};out->status=3;out->reason=1;out->recording_generation=generation;
  if(!g_stateHooks){out->reason=37;return false;}
  VrsTrackerObservation before{},confirm{};
  if(!vrsTrackerObservation(frame,list,resource,generation,before)){out->reason=47;return false;}
  std::lock_guard lock(g_stateMutex);
  if(g_stateOverflow.load() || !vrsTrackerObservation(frame,list,resource,generation,confirm) || !(before==confirm)){
    out->reason=47;return false;
  }
  if(!stateQueueHook()){out->reason=3;return false;}
  for(size_t i=VrsStateStart;i<TransparentMaskStateStart;++i)if(auto& c=g_stateClaims[i];!c.proof.proof_id) {
    if(!instance_owners::reserve_diagnostic_bytes(sizeof(StateClaim))){out->reason=49;return false;}
    constexpr auto state=D3D12_RESOURCE_STATE_SHADING_RATE_SOURCE;
    c.diagnostic=true;c.wholeTexture=true;c.vrsMap=true;
    c.proof.proof_id=++g_stateSerial;c.proof.recording_generation=generation;
    c.proof.status=1;c.proof.reason=0;c.proof.state_source=2;c.proof.local_state=state;c.proof.first_state=state;
    c.epoch=g_stateEpoch;c.frame=frame;c.texture=before.texture;c.context=before.context;c.tracker=before.tracker;
    c.resource=static_cast<ID3D12Resource*>(resource);c.effective=static_cast<ID3D12GraphicsCommandList*>(list);
    c.effectiveGeneration=generation;c.required=state;
    *texture=before.texture;*out=c.proof;return true;
  }
  out->reason=20;return false;
}

TransparentDepthBinding transparent_depth_om(uint64_t frame,void* list,uint64_t generation,const void* caller,
    uint32_t count,bool contiguous,const void* rtArray,const void* dsPointer,void* liveDepth,uint64_t depthRevision,
    void* liveColor,uint64_t colorRevision) {
  TransparentDepthBinding result{};
  auto reject=[&](uint32_t reason){result.reason=reason;return result;};
  if(!g_transparentFlowArmed.load() || !frame || frame!=g_transparentFlowFrame.load() ||
     frame!=gpu_assets::current_frame())return reject(1);
  if(!g_transparentCodeValid.load())return reject(18);
  if(!t_ctx || !t_node || declaring(t_ctx))return reject(2);
  const auto* flow=flow_data(t_ctx);const auto thread=rd<uint8_t>(t_ctx,kNodeCtxFlowThread);
  if(!transparentContext(flow,thread))return reject(2);
  if(caller!=reinterpret_cast<void*>(g_base+e250::TransparentOmReturn))return reject(4);
  if(!transparentCodeValid())return reject(18);
  if(!list || !generation || !g_get_ctx)return reject(3);
  void* context=g_get_ctx();void* actual=nullptr;
  if(!context || !stateRead(context,e231::kCtxCmdList,actual) || actual!=list)return reject(3);
  if(!liveDepth || !depthRevision || !dsPointer)return reject(17);
  CONTEXT setter{},main{};
  if(!transparentNativeFrames(e250::TransparentOmReturn,e250::TransparentSetTargets,e250::TransparentSetterEnd,
      e250::TransparentSetterUnwind,e250::TransparentMainReturn,setter,main))return reject(5);
  const auto* node=reinterpret_cast<const void*>(main.Rdi);
  const auto* desc=reinterpret_cast<const void*>(setter.Rdi);
  uint8_t nodeFlags=0,nodeFlags2=0;
  if(node!=t_node || main.R15!=reinterpret_cast<uintptr_t>(t_ctx) ||
     !stateRead(node,0x18,nodeFlags) || !(nodeFlags&0x40) ||
     !stateRead(node,0x19,nodeFlags2) || !(nodeFlags2&2))return reject(6);
  uint32_t nativeCount=0,nativeDepthId=0,nativeColorId=0;
  uint8_t readOnly=0;int32_t depthSlice=0;int16_t colorSlice=0;
  uintptr_t dsvHandle=0,rtvHandle=0,expectedDsv=0,expectedRtv=0;
  if(!desc || setter.Rsi!=reinterpret_cast<uintptr_t>(context) ||
     setter.Rdi!=main.Rsp+e250::TransparentTargetDescOffset ||
     setter.Rbx!=setter.Rsp+e250::TransparentOmDepthLocal ||
     setter.Rbx!=reinterpret_cast<uintptr_t>(dsPointer) ||
     setter.Rbp<e250::TransparentOmColorRbpDelta ||
     setter.Rbp-e250::TransparentOmColorRbpDelta!=reinterpret_cast<uintptr_t>(rtArray) ||
     count!=3 || contiguous || !stateRead(desc,0,nativeCount) || nativeCount!=count ||
     !stateRead(desc,e250::TransparentTargetDepthId,nativeDepthId) || !nativeDepthId || nativeDepthId>kTexSlots ||
     !stateRead(desc,e250::TransparentTargetReadOnly,readOnly) || readOnly!=1 ||
     !stateRead(desc,e250::TransparentTargetDepthSlice,depthSlice) || depthSlice!=-1 ||
     !stateRead(dsPointer,0,dsvHandle) || !dsvHandle)return reject(7);
  const uint8_t* device=nullptr;
  if(!stateRead(reinterpret_cast<const void*>(g_base+kDeviceData),0,device) || !device ||
     setter.R14!=reinterpret_cast<uintptr_t>(device) ||
     !stateRead(device,e250::TransparentReadOnlyDsv+size_t(nativeDepthId-1)*kTexStride,expectedDsv) ||
     expectedDsv!=dsvHandle)return reject(7);
  // An absent slot in the native descriptor is not an unobserved texture.
  // Verify the exact dedicated fallback handle which the audited setter uses
  // for slot 1. This certifies the native argument, not the contents/revision
  // of a CPU descriptor which may be reused after the original bind.
  uint32_t absentColorId=0;int16_t absentColorSlice=0;
  uintptr_t absentRtv=0,expectedAbsentRtv=0;
  if(!stateRead(desc,e250::TransparentTargetColorId+sizeof(uint32_t),absentColorId) || absentColorId ||
     !stateRead(desc,e250::TransparentTargetColorSlice+sizeof(int16_t),absentColorSlice) || absentColorSlice!=-1 ||
     !stateRead(rtArray,sizeof(uintptr_t),absentRtv) || !absentRtv ||
     !stateRead(device,e250::TransparentAbsentRtv,expectedAbsentRtv) || expectedAbsentRtv!=absentRtv)return reject(7);
  uint64_t epoch=0;
  {std::lock_guard lock(g_stateMutex);epoch=g_stateEpoch;}
  TransparentUse depth{};
  result.reason=readTransparentUse(flow,e250::ModifiedSceneDepthHash,thread,depth);
  if(result.reason)return result;
  if(!depth.mainDepthBegin || depth.mainDepthBegin!=depth.serial || depth.mainDepthNode!=node || depth.mainDepthContext!=t_ctx)return reject(19);
  if(depth.holder.texture!=nativeDepthId)return reject(11);
  if(depth.holder.resource!=liveDepth)return reject(12);
  result.frame=frame;result.generation=generation;result.epoch=epoch;
  result.flow=flow;result.node=node;result.context=context;result.thread=thread;
  result.depthInstance=depth.holder.instance;result.depthHolder=depth.holder.holder;
  result.depthResource=liveDepth;result.depthRevision=depthRevision;result.depthId=nativeDepthId;
  result.depthLifetime=depth.lifetime;result.depthBegin=depth.mainDepthBegin;
  uint64_t colorSerial=0;
  // RGB proof is independent. A depth match is insufficient to identify RTV0.
  if(!liveColor || !colorRevision)result.colorReason=17;
  else if(!stateRead(desc,e250::TransparentTargetColorId,nativeColorId) || !nativeColorId || nativeColorId>kTexSlots ||
          !stateRead(desc,e250::TransparentTargetColorSlice,colorSlice) || colorSlice!=-1 ||
          !stateRead(rtArray,0,rtvHandle) || !rtvHandle ||
          !stateRead(device,e250::TransparentDefaultRtv+size_t(nativeColorId-1)*kTexStride,expectedRtv) ||
          expectedRtv!=rtvHandle)result.colorReason=7;
  else {
    TransparentUse color{};
    result.colorReason=readTransparentUse(flow,e250::TransparentColorHash,thread,color);
    if(!result.colorReason) {
      if(color.holder.texture!=nativeColorId)result.colorReason=11;
      else if(color.holder.resource!=liveColor)result.colorReason=12;
      else {
        result.colorInstance=color.holder.instance;result.colorHolder=color.holder.holder;
        result.colorResource=liveColor;result.colorRevision=colorRevision;result.colorId=nativeColorId;
        result.colorLifetime=color.lifetime;
        colorSerial=color.serial;
      }
    }
  }
  if(!transparentContext(flow,thread) || t_node!=node || g_get_ctx()!=context ||
     !stateRead(context,e231::kCtxCmdList,actual) || actual!=list || frame!=gpu_assets::current_frame())return reject(13);
  {
    std::lock_guard lock(g_stateMutex);
    if(epoch!=g_stateEpoch || !g_transparentFlowArmed.load())return reject(1);
    const auto* live=transparentUse(flow,e250::ModifiedSceneDepthHash,thread);
    if(!live || live->serial!=depth.serial)return reject(13);
    if(!result.colorReason) {
      const auto* color=transparentUse(flow,e250::TransparentColorHash,thread);
      if(!color || color->serial!=colorSerial)result.colorReason=13;
    }
  }
  return result;
}

uint32_t known_material_flow_source(uint32_t tag,void* actualResource) {
  if(!actualResource || !t_ctx || !t_node || declaring(t_ctx) || !g_base ||
     (tag!=e250::DeferredNormalFeedbackHash && tag!=e250::HairColorFlowHash && tag!=e250::HairAccumulationFlowHash))return 2;
  const auto* data=flow_data(t_ctx);const auto thread=rd<uint8_t>(t_ctx,kNodeCtxFlowThread);
  if(!transparentContext(data,thread) || !flowHolderCodeValid())return 2;
  TransparentHolder holder{};
  if(!transparentHolderStable(data,tag,thread,holder) || holder.kind || !holder.resource ||
     !transparentContext(data,thread))return 2;
  return holder.resource==actualResource?1:3;
}

uint32_t transparent_depth_source(uint64_t frame,void* list,void* resource,uint64_t generation,
                                  const TransparentDepthBinding& binding,uint64_t currentDepthRevision,
                                  void* liveColor,uint64_t currentColorRevision,TransparentDepthIdentity* details,
                                  bool requestDeferred,bool requireReseed,uint32_t* flowTag,rg_depth_state_proof* proof) {
  if(flowTag)*flowTag=0;
  if(proof)*proof={};
  if(!details || !flowTag || !proof)return 2;
  *details={};
  auto reject=[&](uint32_t reason) {
    details->reason=reason;
    if(reason){details->color_reason=binding.colorReason?binding.colorReason:13;
      details->native_id=details->use_count=details->color_native_id=details->color_use_count=0;}
    if(reason==1 || reason==15 || reason==18)return 2u;
    if(reason==8)return 3u;
    if(reason==11 || reason==12 || reason==16)return 4u;
    if(reason==14)return 5u;
    return 6u;
  };
  if(!g_transparentFlowArmed.load() || !frame || frame!=g_transparentFlowFrame.load() ||
     frame!=gpu_assets::current_frame())return reject(1);
  if(!g_transparentCodeValid.load())return reject(18);
  if(binding.reason)return reject(binding.reason);
  if(!flowHolderCodeValid())return reject(18);
  if(!list || !resource || !generation || binding.frame!=frame || binding.generation!=generation ||
     !g_get_ctx || instance_mask::recording_generation(list,false)!=generation)return reject(3);
  if(!t_ctx || !t_node || declaring(t_ctx))return reject(2);
  const auto* data=flow_data(t_ctx);const auto thread=rd<uint8_t>(t_ctx,kNodeCtxFlowThread);
  if(!transparentContext(data,thread) || data!=binding.flow || thread!=binding.thread)return reject(2);
  void* context=g_get_ctx();void* current=nullptr;
  if(!context || context!=binding.context || !stateRead(context,e231::kCtxCmdList,current) || current!=list)return reject(3);
  if(binding.depthResource!=resource)return reject(12);
  if(!currentDepthRevision || currentDepthRevision!=binding.depthRevision)return reject(16);
  {std::lock_guard lock(g_stateMutex);if(binding.epoch!=g_stateEpoch)return reject(13);}
  TransparentUse depth{};
  if(const auto reason=readTransparentUse(data,e250::ModifiedSceneDepthHash,thread,depth))return reject(reason);
  if(depth.lifetime!=binding.depthLifetime || depth.holder.instance!=binding.depthInstance ||
     depth.holder.holder!=binding.depthHolder)return reject(13);
  if(!binding.depthBegin || depth.mainDepthBegin!=binding.depthBegin || depth.mainDepthNode!=binding.node)return reject(19);
  if(depth.holder.texture!=binding.depthId)return reject(11);
  if(depth.holder.resource!=resource)return reject(12);
  details->reason=0;details->native_id=binding.depthId;details->use_count=depth.count;
  details->color_reason=binding.colorReason;
  uint64_t colorSerial=0;
  if(!details->color_reason) {
    if(!liveColor)details->color_reason=17;
    else if(liveColor!=binding.colorResource)details->color_reason=12;
    else if(!currentColorRevision || currentColorRevision!=binding.colorRevision)details->color_reason=16;
    else {
      TransparentUse color{};
      details->color_reason=readTransparentUse(data,e250::TransparentColorHash,thread,color);
      if(!details->color_reason) {
        if(color.lifetime!=binding.colorLifetime || color.holder.instance!=binding.colorInstance ||
           color.holder.holder!=binding.colorHolder)details->color_reason=13;
        else if(color.holder.texture!=binding.colorId)details->color_reason=11;
        else if(color.holder.resource!=liveColor)details->color_reason=12;
        else {details->color_native_id=binding.colorId;details->color_use_count=color.count;colorSerial=color.serial;}
      }
    }
  }
  if(!transparentContext(data,thread) || frame!=gpu_assets::current_frame() || g_get_ctx()!=context ||
     !stateRead(context,e231::kCtxCmdList,current) || current!=list ||
     instance_mask::recording_generation(list,false)!=generation)return reject(13);
  {
    std::lock_guard lock(g_stateMutex);
    if(!g_transparentFlowArmed.load() || binding.epoch!=g_stateEpoch)return reject(1);
    if(g_transparentUseOverflow)return reject(14);
    const auto* use=transparentUse(data,e250::ModifiedSceneDepthHash,thread);
    if(!use || use->serial!=depth.serial)return reject(13);
    if(!details->color_reason) {
      const auto* color=transparentUse(data,e250::TransparentColorHash,thread);
      if(!color || color->lifetime!=binding.colorLifetime || color->serial!=colorSerial || color->pending || color->failure || !color->count) {
        details->color_reason=13;details->color_native_id=details->color_use_count=0;
      }
    }
  }
  *flowTag=e250::ModifiedSceneDepthHash;
  if(requestDeferred)nativeTextureState(frame,*flowTag,list,resource,generation,requireReseed,true,binding.depthId,proof);
  return 1;
}

bool native_alias_barrier(void* list,uint64_t generation,uint32_t count,const void* data,uint32_t index,bool nativeFlush) {
  if(!nativeFlush || !g_stateArmed.load() || !data || index>=count)return false;
  const auto& b=static_cast<const D3D12_RESOURCE_BARRIER*>(data)[index];
  if(b.Type!=D3D12_RESOURCE_BARRIER_TYPE_ALIASING || b.Flags)return false;
  std::lock_guard lock(g_stateMutex);AliasRecord* match=nullptr;
  for(auto& r:g_stateAliases)if(!r.consumed && r.list.Get()==list && r.generation==generation && r.index==index &&
      r.before.Get()==b.Aliasing.pResourceBefore && r.after.Get()==b.Aliasing.pResourceAfter) {
    if(std::memcmp(&r.barrier,&b,sizeof(b)))continue;
    D3D12_RESOURCE_BARRIER* current=nullptr;uint32_t pending=0;ID3D12GraphicsCommandList* cmd=nullptr;
    if(!stateRead(r.context,0x528,current) || current!=data || !stateRead(r.context,0x534,pending) || pending!=count ||
       !stateRead(r.context,e231::kCtxCmdList,cmd) || cmd!=list)continue;
    if(match){match->consumed=true;r.consumed=true;return false;}match=&r;
  }
  if(!match)return false;match->consumed=true;return true;
}
void native_state_barriers(void* list,uint64_t generation,uint32_t count,const void* data,const uint8_t* scopedAliases) {
  if(!g_stateArmed.load() || !list || !data)return;
  const auto* barriers=static_cast<const D3D12_RESOURCE_BARRIER*>(data);
  std::lock_guard lock(g_stateMutex);
  for(uint32_t j=0;j<count;++j) {
    const auto& b=barriers[j];
    if(b.Type==D3D12_RESOURCE_BARRIER_TYPE_ALIASING) {
      uint32_t matches=0;
      for(const auto& s:g_stateSeeds)if(scopedAliases[j] && s.serial && !s.invalid && !s.barrierSeen && s.list.Get()==list && s.generation==generation &&
        s.resource.Get()==b.Aliasing.pResourceAfter && s.before.Get()==b.Aliasing.pResourceBefore)++matches;
      for(auto& s:g_stateSeeds)if(s.serial && s.list.Get()==list && s.generation==generation) {
        if(!s.barrierSeen && s.resource.Get()==b.Aliasing.pResourceAfter && s.before.Get()==b.Aliasing.pResourceBefore) {
          if(scopedAliases[j] && matches==1)s.barrierSeen=true;else s.invalid=true;
        } else if(s.barrierSeen && ((!scopedAliases[j] && (!b.Aliasing.pResourceAfter || !b.Aliasing.pResourceBefore)) ||
          s.resource.Get()==b.Aliasing.pResourceAfter || s.resource.Get()==b.Aliasing.pResourceBefore))s.invalid=true;
      }
    } else if(b.Type==D3D12_RESOURCE_BARRIER_TYPE_TRANSITION &&
      (b.Transition.Subresource==0 || b.Transition.Subresource==D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES)) {
      for(auto& s:g_stateSeeds)if(s.serial && s.barrierSeen && s.list.Get()==list && s.generation==generation &&
          s.resource.Get()==b.Transition.pResource)s.invalid=true;
    }
  }
  for(auto& c:g_stateClaims)if(c.proof.proof_id && c.proof.status!=3) {
    if(c.anchor.Get()==list && c.anchorGeneration==generation && c.proof.anchor_source!=3)
      for(uint32_t j=0;j<count;++j) {
        const auto& b=barriers[j];
        if(b.Type==D3D12_RESOURCE_BARRIER_TYPE_ALIASING && ((!scopedAliases[j] && (!b.Aliasing.pResourceBefore || !b.Aliasing.pResourceAfter)) ||
          b.Aliasing.pResourceBefore==c.resource.Get() || b.Aliasing.pResourceAfter==c.resource.Get()))stateReject(c,25);
        if(b.Type==D3D12_RESOURCE_BARRIER_TYPE_TRANSITION && b.Transition.pResource==c.resource.Get() &&
          (c.wholeTexture || b.Transition.Subresource==0 || b.Transition.Subresource==D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES)) {
          if((c.wholeTexture && b.Transition.Subresource!=D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES) ||
             ((c.wholeTexture || c.transparentMask) && uint32_t(b.Transition.StateBefore)!=c.anchorCurrentState)){
            stateReject(c,48);continue;
          }
          if(b.Flags!=D3D12_RESOURCE_BARRIER_FLAG_NONE)stateReject(c,26);
          else if(uint32_t(b.Transition.StateBefore)==c.anchorBefore && uint32_t(b.Transition.StateAfter)==c.anchorAfter)c.anchorBarrierSeen=true;
          c.anchorCurrentState=uint32_t(b.Transition.StateAfter);
        }
      }
    for(uint32_t i=0;i<c.edges;++i) {
      auto& edge=c.path[i];if(edge.prefix.Get()!=list || edge.prefixGeneration!=generation)continue;
      for(uint32_t j=0;j<count;++j) {
        const auto& b=barriers[j];
        if(b.Type==D3D12_RESOURCE_BARRIER_TYPE_ALIASING) {
          if((!scopedAliases[j] && (!b.Aliasing.pResourceBefore || !b.Aliasing.pResourceAfter)) ||
             b.Aliasing.pResourceBefore==c.resource.Get() || b.Aliasing.pResourceAfter==c.resource.Get())stateReject(c,25);
          continue;
        }
        if(b.Type!=D3D12_RESOURCE_BARRIER_TYPE_TRANSITION || b.Transition.pResource!=c.resource.Get() ||
           (!c.wholeTexture && b.Transition.Subresource!=0 && b.Transition.Subresource!=D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES))continue;
        if((c.wholeTexture && b.Transition.Subresource!=D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES) ||
           ((c.wholeTexture || c.transparentMask) && uint32_t(b.Transition.StateBefore)!=edge.currentState)){
          stateReject(c,48);continue;
        }
        if(b.Flags!=D3D12_RESOURCE_BARRIER_FLAG_NONE){stateReject(c,26);continue;}
        if(edge.barrierRequired && uint32_t(b.Transition.StateBefore)==edge.before && uint32_t(b.Transition.StateAfter)==edge.after)edge.barrierSeen=true;
        edge.currentState=uint32_t(b.Transition.StateAfter);
      }
    }
    verifyStatePath(c);
  }
  // No pending-slot witness survives a ResourceBarrier callback. This also
  // fails closed if another hook copied/rewrote the pending array or flushed it
  // through an unverified caller; a reused slot cannot inherit old provenance.
  for(auto& r:g_stateAliases)if(r.list.Get()==list && r.generation==generation)r.consumed=true;
}
void native_state_snapshot(uint64_t proof,rg_depth_state_proof* out) {
  if(!out || !proof)return;std::lock_guard lock(g_stateMutex);
  for(const auto& c:g_stateClaims)if(c.proof.proof_id==proof){
    *out=c.proof;
    if((c.wholeTexture || c.transparentMask) && (g_stateOverflow.load() || (c.wholeTexture && !liveStateTexture(c)))) {
      out->status=3;out->reason=g_stateOverflow.load()?33u:29u;out->submission_verified=0;
    }
    return;
  }
  out->status=3;out->reason=22;
}
bool native_state_overflow(){return g_stateOverflow.load();}
void native_state_cancel() {
  // Final COM releases follow retire, never the callback's mutex.
  std::lock_guard retireLock(g_stateRetireMutex);
  auto& pins=g_stateRetirePins;size_t count=0,noiseCharge=0;uint32_t entries=0;
  std::vector<AliasRecord> aliases;
  {
    std::lock_guard lock(g_stateMutex);g_stateArmed=false;g_stateFrame=0;++g_stateEpoch;g_stateOverflow=false;
    g_transparentFlowArmed=false;g_transparentFlowFrame=0;g_transparentUses={};g_transparentUseOverflow=false;
    aliases=std::move(g_stateAliases);entries+=uint32_t(aliases.size());
    for(auto& s:g_stateSeeds) {
      if(s.serial)++entries;
      if(s.resource)pins[count++]=s.resource.Detach();if(s.before)pins[count++]=s.before.Detach();if(s.list)pins[count++]=s.list.Detach();
      s={};
    }
    for(auto& c:g_stateClaims) {
      if(c.proof.proof_id && !c.diagnostic)entries+=1+c.edges;
      if(c.proof.proof_id && (c.wholeTexture || c.transparentMask))noiseCharge+=sizeof(StateClaim);
      if(c.resource)pins[count++]=c.resource.Detach();if(c.effective)pins[count++]=c.effective.Detach();
      if(c.anchor)pins[count++]=c.anchor.Detach();
      for(auto& edge:c.path){if(edge.prefix)pins[count++]=edge.prefix.Detach();if(edge.body)pins[count++]=edge.body.Detach();}
      c={};
    }
  }
  instance_mask::release_state_evidence(entries);
  if(noiseCharge)instance_owners::release_diagnostic_bytes(noiseCharge);
  for(auto& r:aliases){if(r.list)gpu_assets::retire(r.list.Detach());if(r.before)gpu_assets::retire(r.before.Detach());if(r.after)gpu_assets::retire(r.after.Detach());}
  for(size_t i=0;i<count;++i)gpu_assets::retire(std::exchange(pins[i],nullptr));
}

bool flush_pending_for_list(void* list) {
  if(!list || !g_attached || !g_get_ctx || !g_flush || !t_ctx || !t_node || declaring(t_ctx))return false;
  auto* context=static_cast<uint8_t*>(g_get_ctx());
  if(!context || rd<void*>(context,kCtxCmdList)!=list)return false;
  // Same verified native operation as flow_transition; no state is invented.
  g_flush(context);
  return true;
}
const void* current_node() { return t_node ? t_node : t_job_node; }
bool current_is_job() { return !t_node && t_job_node; }
void job_stats(uint64_t* wrapped, uint64_t* ran, uint64_t* full) {
  *wrapped = g_job_wrapped.load();
  *ran = g_job_ran.load();
  *full = g_job_full.load();
}

uint64_t node_name_hash(const void* node) {
  const auto* vt = node ? *static_cast<const void* const* const*>(node) : nullptr;
  if (!vt) return 0;
  RED4ext::CName cn;
  reinterpret_cast<RED4ext::CName* (*)(const void*, RED4ext::CName*)>(vt[kNodeVtGetName])(node, &cn);
  return cn.hash;
}

bool attach() {
  if (!g_want.load()) return false;
  g_get_resource = reinterpret_cast<GetResource_t>(g_base + kFlowGetTexture);
  g_handle_request = reinterpret_cast<HandleRequest_t>(g_base + kFlowHandleRequest);
  g_get_ctx = reinterpret_cast<GetCtx_t>(g_base + kGetCommandListContext);
  g_transition = reinterpret_cast<Transition_t>(g_base + kTransitionTexture);
  g_flush = reinterpret_cast<Flush_t>(g_base + kFlushPendingBarriers);
  g_allocate_range = reinterpret_cast<AllocateRange_t>(g_base + kAllocateRange);
  g_restore_state = reinterpret_cast<RestoreState_t>(g_base + kRestoreState);
  g_attached = attach_hook(kNodeProcess, kGroupProcessRet, reinterpret_cast<void*>(&d_process),
                           reinterpret_cast<void**>(&g_orig), "CRenderNodeBase::Process");
  if (g_attached)
    g_job_attached = attach_hook(kDispatcherRunJob, kJobRunJobRet, reinterpret_cast<void*>(&d_runjob),
                                 reinterpret_cast<void**>(&g_orig_runjob), "job::Dispatcher::RunJob");
  if (g_attached && (g_want_req.load() || graph_probe::census() || instance_mask::needed()))
    g_req_attached = attach_hook(kFlowHandleRequest, kFlowAccessRet, reinterpret_cast<void*>(&d_request),
                                 reinterpret_cast<void**>(&g_orig_request), "SRenderFlowInternalData::HandleRequest");
  const bool resolveHook=attach_hook_head(e250::ResolveFirstTextureUses,e250::ResolveFirstHead,sizeof(e250::ResolveFirstHead),reinterpret_cast<void*>(&stateResolve),reinterpret_cast<void**>(&g_resolveState),"native first texture uses");
  const bool mergeHook=resolveHook && attach_hook_head(e250::MergeFirstTextureUses,e250::MergeFirstHead,sizeof(e250::MergeFirstHead),reinterpret_cast<void*>(&stateMerge),reinterpret_cast<void**>(&g_mergeState),"native merged first texture uses");
  const bool aliasHook=mergeHook && attach_hook_head(e250::AliasTexture,e250::AliasTextureHead,sizeof(e250::AliasTextureHead),reinterpret_cast<void*>(&stateAlias),reinterpret_cast<void**>(&g_aliasState),"native alias texture sender");
  const bool bufferHook=aliasHook && attach_hook_head(e250::AliasBuffer,e250::AliasBufferHead,sizeof(e250::AliasBufferHead),reinterpret_cast<void*>(&stateBufferAlias),reinterpret_cast<void**>(&g_aliasBuffer),"native alias buffer sender");
  const bool reseedHook=bufferHook && attach_hook_head(e250::ReseedTexture,e250::ReseedTextureHead,sizeof(e250::ReseedTextureHead),reinterpret_cast<void*>(&stateReseed),reinterpret_cast<void**>(&g_reseedState),"native alias texture reseed");
  g_stateHooks=resolveHook && mergeHook && aliasHook && bufferHook && reseedHook;
  if(!g_stateHooks) {
    if(bufferHook)detach_hook(e250::AliasBuffer);
    if(aliasHook)detach_hook(e250::AliasTexture);
    if(mergeHook)detach_hook(e250::MergeFirstTextureUses);
    if(resolveHook)detach_hook(e250::ResolveFirstTextureUses);
  }
  g_sdk->logger->InfoF(g_handle,"Depth state observers: first-use=%u merge=%u alias=%u buffer=%u reseed=%u ready=%u",resolveHook,mergeHook,aliasHook,bufferHook,reseedHook,g_stateHooks);
  // A name looked up that nobody publishes: its flow_texture stays NULL and the engine ignores its node_use.
  for (uint32_t i = 0; i < g_nr.load(); ++i) {
    if (g_r[i].origin != kByName) continue;
    bool found = false;
    for (uint32_t j = 0; j < g_nr.load() && !found; ++j) found = g_r[j].origin == kPublished && g_r[j].hash == g_r[i].hash;
    if (!found)
      g_sdk->logger->WarnF(g_handle, "render flow: '%s' is looked up by name, but no client publishes it (node_alloc) - "
                           "it never resolves", g_r[i].name);
  }
  g_sdk->logger->InfoF(g_handle, "render flow: node context %s%s (%u resource(s) by name)",
                       g_attached ? "ATTACHED (CRenderNodeBase::Process)" : "NOT attached",
                       !g_attached ? "" : g_job_attached ? " + jobs carry their node (job::Dispatcher::RunJob)"
                                                         : " - jobs NOT attributed (Dispatcher::RunJob not attached)",
                       g_nr.load());
  return g_attached;
}

void detach() {
  native_state_cancel();
  if(g_stateHooks){detach_hook(e250::ReseedTexture);detach_hook(e250::AliasBuffer);detach_hook(e250::AliasTexture);detach_hook(e250::MergeFirstTextureUses);detach_hook(e250::ResolveFirstTextureUses);}
  g_stateHooks=false;
  if(g_queueVt){DWORD old=0;if(VirtualProtect(g_queueVt+10,sizeof(void*),PAGE_EXECUTE_READWRITE,&old)) {
    if(g_queueVt[10]==reinterpret_cast<void*>(&stateExecuteLists))g_queueVt[10]=reinterpret_cast<void*>(g_executeLists);
    VirtualProtect(g_queueVt+10,sizeof(void*),old,&old);
  }g_queueVt=nullptr;}
  if(g_stateQueue)gpu_assets::retire(g_stateQueue.Detach());
  noise_upload::detach();
  if (g_req_attached) detach_hook(kFlowHandleRequest);
  g_req_attached = false;
  if (g_job_attached) detach_hook(kDispatcherRunJob);  // records still in flight finish through the thunk
  g_job_attached = false;
  if (g_attached) detach_hook(kNodeProcess);
  g_attached = false;
}

// The module an interface's vtable lives in - "dxgi.dll" there = ReShade's proxy wraps that object.
void module_of_vtable(const void* object, char* out, DWORD size) {
  out[0] = 0;
  HMODULE m = nullptr;
  const void* vt = object ? *static_cast<const void* const*>(object) : nullptr;
  if (vt && GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               static_cast<LPCSTR>(vt), &m)) {
    char path[MAX_PATH];
    const DWORD n = GetModuleFileNameA(m, path, MAX_PATH);
    const char* base = path;
    for (DWORD i = 0; i < n; ++i)
      if (path[i] == '\\' || path[i] == '/') base = path + i + 1;
    lstrcpynA(out, base, static_cast<int>(size));
  }
}

// M10: as GpuApi::ClearBufferUAV_Zero does - a range from the engine's ring, addressed in its heap with the frame
// resources' descriptor size. The heap must be BOUND on the list: a list the engine has not drawn on yet has none (run
// 18: the driver AV'd on SetGraphicsRootDescriptorTable in Transparents with the clouds - its first drawing node -
// removed). So first the engine's own Hacks::RestoreState: its root signatures (Ensure*RootSignature), then
// SFrameResources::BindDescriptorHeaps (SetDescriptorHeaps + the engine root signature's static tables) - hence the
// client sets ITS root signature only after this call.
uint32_t gpu_descriptors(uint32_t count, rg_descriptors* out) {
  if (out) *out = {};
  if (!out || !count || !g_allocate_range) return 0;
  const auto* lctx = static_cast<const uint8_t*>(g_get_ctx());
  const auto* frame = lctx ? rd<const uint8_t*>(lctx, kCtxFrameRes) : nullptr;
  auto* cl = lctx ? rd<ID3D12GraphicsCommandList*>(lctx, kCtxCmdList) : nullptr;
  auto* dev = *reinterpret_cast<uint8_t* const*>(g_base + kDeviceData);
  if (!frame || !cl || !dev) {
    g_desc_fails.fetch_add(1, std::memory_order_relaxed);
    return 0;
  }
  DescRange r{};
  g_allocate_range(dev + kDescRangeAllocator, &r, count);
  // The heap must be the ring's (allocator+0x38), shader-visible, and BOUND on this list. SFrameResources[0] is the
  // heap the engine has bound for this context - NULL until the engine's first draw / dispatch on the list (run 20:
  // NULL in Transparents with the clouds removed; BindDescriptorHeaps then returns without binding anything - why
  // runs 18 / 19 AV'd in the driver on a table into nothing). Then we bind what BindDescriptorHeaps would: the ring
  // heap + the sampler heap (allocator+0x60), leaving SFrameResources[0] NULL - the engine still does its own full
  // bind (with its static tables) at its first draw. Otherwise RestoreState (the engine's root signatures + heaps).
  auto* bound = rd<ID3D12DescriptorHeap*>(frame, 0);
  auto* ring_heap = rd<ID3D12DescriptorHeap*>(dev + kDescRangeAllocator, kDescRingHeap);
  auto* sampler_heap = rd<ID3D12DescriptorHeap*>(dev + kDescRangeAllocator, kDescSamplerHeap);
  const D3D12_DESCRIPTOR_HEAP_DESC hd = r.heap ? r.heap->GetDesc() : D3D12_DESCRIPTOR_HEAP_DESC{};
  const bool ok = r.heap && r.heap == ring_heap && (!bound || bound == ring_heap) && sampler_heap &&
                  hd.Type == D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV &&
                  (hd.Flags & D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE) && r.offset + count <= hd.NumDescriptors;
  if (!g_desc_logged.exchange(true)) {
    char heap_mod[64], cl_mod[64];
    module_of_vtable(r.heap, heap_mod, sizeof heap_mod);
    module_of_vtable(cl, cl_mod, sizeof cl_mod);
    g_sdk->logger->InfoF(
        g_handle,
        "render flow: engine descriptor range #1 - range heap %p (type %u, flags 0x%x, %u descriptors), offset %u, "
        "count %u | SFrameResources[0] %p, allocator+0x38 %p, allocator+0x60 (samplers) %p | range heap CPU start "
        "0x%llx GPU start 0x%llx, increment %u | vtables: heap in %s, command list in %s | %s",
        static_cast<void*>(r.heap), static_cast<unsigned>(hd.Type), static_cast<unsigned>(hd.Flags),
        hd.NumDescriptors, r.offset, r.count, static_cast<void*>(bound), static_cast<void*>(ring_heap),
        static_cast<void*>(sampler_heap),
        r.heap ? static_cast<unsigned long long>(r.heap->GetCPUDescriptorHandleForHeapStart().ptr) : 0ull,
        r.heap ? static_cast<unsigned long long>(r.heap->GetGPUDescriptorHandleForHeapStart().ptr) : 0ull,
        rd<uint32_t>(frame, kFrameResDescIncrement), heap_mod, cl_mod,
        ok ? (bound ? "HANDED OUT (heaps bound by the engine)" : "HANDED OUT (no heap bound yet - we bind ring + samplers)")
           : "REFUSED - not the ring's shader-visible heap");
  }
  if (!ok) {
    g_desc_fails.fetch_add(1, std::memory_order_relaxed);
    return 0;
  }
  if (bound) {
    g_restore_state(cl);  // the engine's root signatures, heaps and static tables
  } else {
    ID3D12DescriptorHeap* heaps[2] = {ring_heap, sampler_heap};
    cl->SetDescriptorHeaps(2, heaps);
    g_desc_own_bind.fetch_add(1, std::memory_order_relaxed);
  }
  const uint32_t inc = rd<uint32_t>(frame, kFrameResDescIncrement);
  out->cpu = r.heap->GetCPUDescriptorHandleForHeapStart().ptr + uint64_t(r.offset) * inc;
  out->gpu = r.heap->GetGPUDescriptorHandleForHeapStart().ptr + uint64_t(r.offset) * inc;
  out->increment = inc;
  out->count = count;
  g_desc_allocs.fetch_add(1, std::memory_order_relaxed);
  return 1;
}

void want_requests() {
  g_want_req.store(true);
  g_want.store(true);
}
bool requests_attached() { return g_req_attached; }
void record_into(FlowRecord* r) { t_rec = r; }

namespace {
// ---- node_remove_clear: the removed node's written textures cleared in its place ----
// Our own CPU-only RTV / DSV heaps on the engine's device; a descriptor is read when the Clear is RECORDED, so a small
// ring reused at once is enough.
constexpr uint32_t kClearRing = 64;
ID3D12Device* g_cdev = nullptr;
ID3D12DescriptorHeap *g_rtv = nullptr, *g_dsv = nullptr;
uint32_t g_rtv_inc = 0, g_dsv_inc = 0;
std::atomic<uint32_t> g_rtv_next{0}, g_dsv_next{0};
std::once_flag g_clear_once;
std::atomic<uint64_t> g_cleared{0}, g_clear_skipped{0};
std::atomic<bool> g_skip_logged{false};
std::atomic<bool> g_member_logged{false}, g_named_logged{false};

void clear_setup() {
  const auto* data = *reinterpret_cast<const uint8_t* const*>(g_base + kDeviceData);
  auto* engine_dev = data ? *reinterpret_cast<IUnknown* const*>(data + kDeviceInData) : nullptr;
  if (!engine_dev || FAILED(engine_dev->QueryInterface(IID_PPV_ARGS(&g_cdev)))) return;
  g_cdev->Release();  // the engine holds it for the process
  D3D12_DESCRIPTOR_HEAP_DESC d{};
  d.NumDescriptors = kClearRing;
  d.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
  if (FAILED(g_cdev->CreateDescriptorHeap(&d, IID_PPV_ARGS(&g_rtv)))) g_rtv = nullptr;
  d.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV;
  if (FAILED(g_cdev->CreateDescriptorHeap(&d, IID_PPV_ARGS(&g_dsv)))) g_dsv = nullptr;
  g_rtv_inc = g_cdev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
  g_dsv_inc = g_cdev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_DSV);
}

DXGI_FORMAT depth_format(DXGI_FORMAT f) {
  switch (f) {
    case DXGI_FORMAT_R32_TYPELESS: return DXGI_FORMAT_D32_FLOAT;
    case DXGI_FORMAT_R24G8_TYPELESS: return DXGI_FORMAT_D24_UNORM_S8_UINT;
    case DXGI_FORMAT_R32G8X24_TYPELESS: return DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
    case DXGI_FORMAT_R16_TYPELESS: return DXGI_FORMAT_D16_UNORM;
    default: return f;
  }
}
DXGI_FORMAT color_format(DXGI_FORMAT f) {  // a typeless color resource: the plain typed view of it
  switch (f) {
    case DXGI_FORMAT_R32G32B32A32_TYPELESS: return DXGI_FORMAT_R32G32B32A32_FLOAT;
    case DXGI_FORMAT_R16G16B16A16_TYPELESS: return DXGI_FORMAT_R16G16B16A16_FLOAT;
    case DXGI_FORMAT_R32G32_TYPELESS: return DXGI_FORMAT_R32G32_FLOAT;
    case DXGI_FORMAT_R10G10B10A2_TYPELESS: return DXGI_FORMAT_R10G10B10A2_UNORM;
    case DXGI_FORMAT_R8G8B8A8_TYPELESS: return DXGI_FORMAT_R8G8B8A8_UNORM;
    case DXGI_FORMAT_B8G8R8A8_TYPELESS: return DXGI_FORMAT_B8G8R8A8_UNORM;
    case DXGI_FORMAT_R16G16_TYPELESS: return DXGI_FORMAT_R16G16_FLOAT;
    case DXGI_FORMAT_R32_TYPELESS: return DXGI_FORMAT_R32_FLOAT;
    case DXGI_FORMAT_R8G8_TYPELESS: return DXGI_FORMAT_R8G8_UNORM;
    case DXGI_FORMAT_R16_TYPELESS: return DXGI_FORMAT_R16_FLOAT;
    case DXGI_FORMAT_R8_TYPELESS: return DXGI_FORMAT_R8_UNORM;
    default: return f;
  }
}

void skip(const char* why, uint32_t tag, const D3D12_RESOURCE_DESC& d) {
  g_clear_skipped.fetch_add(1, std::memory_order_relaxed);
  if (!g_skip_logged.exchange(true))
    g_sdk->logger->WarnF(g_handle, "node_remove_clear: tag %08x NOT cleared - %s (dimension %u, format %u, flags 0x%x; "
                         "logged once, counted)", tag, why, static_cast<unsigned>(d.Dimension),
                         static_cast<unsigned>(d.Format), static_cast<unsigned>(d.Flags));
}

// Mip 0, every slice: ClearRenderTargetView / ClearDepthStencilView after the engine's own transition (its state
// tracker then knows where the texture is). A texture only a UAV can write is not cleared (v1).
void clear_texture(uint32_t id, uint32_t tag, const float v[4]) {
  std::call_once(g_clear_once, clear_setup);
  auto* res = static_cast<ID3D12Resource*>(texture_resource(id));
  auto* cl_ctx = static_cast<uint8_t*>(g_get_ctx());
  if (!res || !cl_ctx || !g_cdev) return;
  auto* cl = *reinterpret_cast<ID3D12GraphicsCommandList**>(cl_ctx + kCtxCmdList);
  const D3D12_RESOURCE_DESC d = res->GetDesc();
  const bool ds = d.Flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
  const bool rt = d.Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
  if (d.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER) return skip("a buffer", tag, d);
  if (!ds && !rt) return skip("neither a render target nor a depth target (a UAV-only texture)", tag, d);
  if (ds ? !g_dsv : !g_rtv) return skip("no descriptor heap", tag, d);
  const bool ms = d.SampleDesc.Count > 1;
  const bool arr = d.DepthOrArraySize > 1 && d.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D;
  if (ds) {
    if (d.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D) return skip("a depth target that is not 2D", tag, d);
    D3D12_DEPTH_STENCIL_VIEW_DESC vd{};
    vd.Format = depth_format(d.Format);
    vd.ViewDimension = ms ? (arr ? D3D12_DSV_DIMENSION_TEXTURE2DMSARRAY : D3D12_DSV_DIMENSION_TEXTURE2DMS)
                          : (arr ? D3D12_DSV_DIMENSION_TEXTURE2DARRAY : D3D12_DSV_DIMENSION_TEXTURE2D);
    if (ms && arr) vd.Texture2DMSArray.ArraySize = d.DepthOrArraySize;
    else if (arr) vd.Texture2DArray.ArraySize = d.DepthOrArraySize;
    D3D12_CPU_DESCRIPTOR_HANDLE h = g_dsv->GetCPUDescriptorHandleForHeapStart();
    h.ptr += SIZE_T(g_dsv_next.fetch_add(1, std::memory_order_relaxed) % kClearRing) * g_dsv_inc;
    g_cdev->CreateDepthStencilView(res, &vd, h);
    g_transition(cl_ctx, id, D3D12_RESOURCE_STATE_DEPTH_WRITE, 0xffffffffu);
    g_flush(cl_ctx);
    const bool stencil = vd.Format == DXGI_FORMAT_D24_UNORM_S8_UINT || vd.Format == DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
    cl->ClearDepthStencilView(h, stencil ? D3D12_CLEAR_FLAG_DEPTH | D3D12_CLEAR_FLAG_STENCIL : D3D12_CLEAR_FLAG_DEPTH,
                              v[0], static_cast<UINT8>(v[1]), 0, nullptr);
  } else {
    D3D12_RENDER_TARGET_VIEW_DESC vd{};
    vd.Format = color_format(d.Format);
    if (d.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D) {
      vd.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE3D;
      vd.Texture3D.WSize = UINT(-1);
    } else if (d.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D) {
      vd.ViewDimension = ms ? (arr ? D3D12_RTV_DIMENSION_TEXTURE2DMSARRAY : D3D12_RTV_DIMENSION_TEXTURE2DMS)
                            : (arr ? D3D12_RTV_DIMENSION_TEXTURE2DARRAY : D3D12_RTV_DIMENSION_TEXTURE2D);
      if (ms && arr) vd.Texture2DMSArray.ArraySize = d.DepthOrArraySize;
      else if (arr) vd.Texture2DArray.ArraySize = d.DepthOrArraySize;
    } else {
      return skip("a 1D render target", tag, d);
    }
    D3D12_CPU_DESCRIPTOR_HANDLE h = g_rtv->GetCPUDescriptorHandleForHeapStart();
    h.ptr += SIZE_T(g_rtv_next.fetch_add(1, std::memory_order_relaxed) % kClearRing) * g_rtv_inc;
    g_cdev->CreateRenderTargetView(res, &vd, h);
    g_transition(cl_ctx, id, D3D12_RESOURCE_STATE_RENDER_TARGET, 0xffffffffu);
    g_flush(cl_ctx);
    cl->ClearRenderTargetView(h, v, 0, nullptr);
  }
  if (g_cleared.fetch_add(1, std::memory_order_relaxed) == 0)
    g_sdk->logger->InfoF(g_handle, "node_remove_clear: first clear - tag %08x, %llux%u x%u, format %u, as a %s target "
                         "to (%g, %g, %g, %g)", tag, static_cast<unsigned long long>(d.Width), d.Height,
                         static_cast<unsigned>(d.DepthOrArraySize), static_cast<unsigned>(d.Format),
                         ds ? "depth" : "render", v[0], v[1], v[2], v[3]);
}
}  // namespace

// The recorded requests, raw, through the engine's own entry (the census still sees them as phase 2). With clears:
// right after a request that begins a WRITE use (RTUseBegin, access bit 2) of a matching resource, it is cleared - the
// node's place in the frame, the resource live and declared.
void replay(const void* node_ctx, const FlowRecord& r, const RemoveClear* clears, uint32_t nclears) {
  const auto* ctx = static_cast<const uint8_t*>(node_ctx);
  auto* data = const_cast<uint8_t*>(flow_data(ctx));
  if (!data) return;
  alignas(8) uint8_t req[FlowRecord::kSize];
  // The node's OWN textures (RTAlloc in its record): what a name_hash 0 rule may clear. A target it only writes INTO
  // (scene colour: the clouds composite there) also gets a write RTUseBegin - clearing it wipes the frame (2026-10-11,
  // the whole screen magenta) - so a shared target is cleared only by its name.
  constexpr uint32_t kMaxOwn = 32;
  uint32_t own[kMaxOwn], nown = 0;
  bool fired[kMaxRemoveClears] = {};
  for (uint32_t i = 0; i < r.n; ++i) {
    std::memcpy(req, r.req[i], sizeof req);
    g_handle_request(data, req, r.thread[i]);
    if (!nclears) continue;
    if (r.req[i][0] == kFlowReqAlloc && nown < kMaxOwn) own[nown++] = rd<uint32_t>(r.req[i], 4);
    if (r.req[i][0] != kFlowReqUseBegin || !(rd<uint32_t>(r.req[i], kFlowRequestPayload) & 2)) continue;
    const uint32_t tag = rd<uint32_t>(r.req[i], 4);
    bool owned = false;
    for (uint32_t k = 0; k < nown && !owned; ++k) owned = own[k] == tag;
    for (uint32_t c = 0; c < nclears; ++c) {
      if (clears[c].name_hash ? tag_of(ctx, clears[c].name_hash) != tag : !owned) continue;
      const uint32_t id = get_id(data, tag, r.thread[i]);
      if (id) clear_texture(id, tag, clears[c].value);
      if (c < kMaxRemoveClears) fired[c] = true;
      break;  // the first matching rule, in registration order
    }
  }
  // A member of a command-list group declares nothing itself (its group declares for it, 2026-10-12: a client removing
  // CRenderNode_ScreenSpacePlanarReflections got no clear and no log). A NAMED rule that met no write in the node's own
  // record is cleared here, at the node's place, if that texture is live now - as flow_texture resolves one.
  for (uint32_t c = 0; c < nclears && c < kMaxRemoveClears; ++c) {
    if (fired[c]) continue;
    if (!clears[c].name_hash) {
      if (!nown && !g_member_logged.exchange(true))
        g_sdk->logger->WarnF(g_handle, "node_remove_clear: a rule with name_hash 0 found nothing - the node allocates "
                             "no texture of its own (a member of a command-list group declares nothing itself): name "
                             "the texture it writes (logged once)");
      continue;
    }
    const uint32_t tag = tag_of(ctx, clears[c].name_hash);
    const uint32_t id = get_id(data, tag, rd<uint8_t>(ctx, kNodeCtxFlowThread));
    if (texture_resource(id)) {
      clear_texture(id, tag, clears[c].value);
    } else if (!g_named_logged.exchange(true)) {
      g_clear_skipped.fetch_add(1, std::memory_order_relaxed);
      g_sdk->logger->WarnF(g_handle, "node_remove_clear: name %08x NOT cleared - the node declared no write of it and "
                           "it is not live at the node's place (logged once)", clears[c].name_hash);
    }
  }
}

void clear_stats(uint64_t* cleared, uint64_t* skipped) {
  *cleared = g_cleared.load();
  *skipped = g_clear_skipped.load();
}

namespace {
rg_handle add_res(const char* name, uint32_t hash, Origin origin) {
  const uint32_t n = g_nr.load();
  if (n >= kMaxRes) return RG_E_FULL;
  g_r[n].name = name ? name : "?";
  g_r[n].hash = hash;
  g_r[n].origin = origin;
  g_nr.store(n + 1, std::memory_order_release);
  want();
  return static_cast<rg_handle>(n + 1);
}
}  // namespace

uint32_t client_name_hash(const char* name) {
  // "<mod>/<name>": both parts non-empty, printable ASCII, no blanks.
  const char* slash = name ? std::strchr(name, '/') : nullptr;
  if (!slash || slash == name || !slash[1]) return 0;
  uint32_t hash = 0x811c9dc5u;  // FNV-1a 32 (the engine's names are 32-bit constants)
  for (const char* c = name; *c; ++c) {
    if (*c <= ' ' || *c > '~') return 0;
    hash = (hash ^ static_cast<uint8_t>(*c)) * 0x01000193u;
  }
  return hash == 0xdd5f1d0au ? 0u : hash;  // 0xdd5f1d0a is the engine's "nameless" marker
}

rg_handle flow_register(const char* name, uint32_t name_hash) {
  if (!registration_open()) return RG_E_LATE;
  if (name_hash) return add_res(name, name_hash, kEngine);
  const uint32_t h = client_name_hash(name);
  if (!h) {
    clients::reason("a published name is \"<mod>/<name>\" (hash 0 = look it up by that name)");
    return RG_E_ARG;
  }
  return add_res(name, h, kByName);
}

rg_handle flow_publish(const char* name, uint32_t hash) {
  const uint32_t n = g_nr.load();
  for (uint32_t i = 0; i < n; ++i)
    if (g_r[i].origin == kPublished && g_r[i].hash == hash) {
      char why[160];
      std::snprintf(why, sizeof why, "the name '%s' is already published (by '%s' - one publisher per name)", name,
                    g_r[i].name);
      clients::reason(why);
      return RG_E_TAKEN;
    }
  return add_res(name, hash, kPublished);
}

uint32_t flow_hash(rg_handle h) {
  const Res* r = res_of(h);
  return r ? r->hash : 0u;
}

// The engine's RTAlloc / RTUseBegin / RTUseEnd in one: an SRequest on the stack, handed to HandleRequest with the
// node context's flow data and thread. In the declaration run it is recorded; in the real run it is matched to that
// record by its index within the thread and gets the aliasing barrier / discard / retire Resolve placed on it.
void request(const void* node_ctx, uint8_t type, uint32_t name_hash, const void* payload, uint32_t size) {
  const auto* ctx = static_cast<const uint8_t*>(node_ctx);
  auto* data = const_cast<uint8_t*>(flow_data(ctx));
  if (!data || !g_handle_request) return;
  alignas(8) uint8_t req[kFlowRequestSize] = {};
  req[0] = type;
  req[1] = rd<uint8_t>(ctx, kNodeCtxFlowThread);
  const uint32_t tag = tag_of(ctx, name_hash);
  std::memcpy(req + 4, &tag, 4);
  if (payload) std::memcpy(req + kFlowRequestPayload, payload, size < kFlowDescSize ? size : kFlowDescSize);
  g_handle_request(data, req, req[1]);
}

namespace {
// The texture id the node recording on this thread sees for r now; 0 outside a node / in the declaration pass /
// not alive. Counts the outcome.
uint32_t resolve(Res* r) {
  const uint8_t* ctx = t_ctx;
  const uint8_t* data = flow_data(ctx);
  // Outside a node, or in the declaration pass (the graph's first run of the frame: nothing is recorded).
  if (!g_attached || !data || data[kFlowPhase] == kFlowPhaseDeclare) {
    r->outside.fetch_add(1, std::memory_order_relaxed);
    return 0;
  }
  const uint32_t tag = tag_of(ctx, r->hash);
  const uint32_t id = get_id(data, tag, rd<uint8_t>(ctx, kNodeCtxFlowThread));
  if (!texture_resource(id)) {
    r->misses.fetch_add(1, std::memory_order_relaxed);
    return 0;
  }
  r->hits.fetch_add(1, std::memory_order_relaxed);
  if (r->last_id.exchange(id, std::memory_order_relaxed) != id) r->changes.fetch_add(1, std::memory_order_relaxed);
  return id;
}
}  // namespace

void* flow_texture(rg_handle h, uint32_t* gpuapi_id) {
  if (gpuapi_id) *gpuapi_id = 0;
  Res* r = res_of(h);
  const uint32_t id = r ? resolve(r) : 0;
  if (!id) return nullptr;
  if (gpuapi_id) *gpuapi_id = id;
  return texture_resource(id);
}

// Through the engine's own state tracker, so its next bind of the texture starts from the state we left: the
// transition is recorded on the thread's command list context, flushed at once.
uint32_t flow_transition(rg_handle h, uint32_t d3d12_state) {
  Res* r = res_of(h);
  const uint32_t id = r ? resolve(r) : 0;
  void* cl_ctx = id ? g_get_ctx() : nullptr;
  if (!cl_ctx) return 0;
  g_transition(cl_ctx, id, d3d12_state, 0xffffffffu);
  g_flush(cl_ctx);
  return 1;
}

// [Dev] Readback: a name resolved for the node recording on this thread, outside the registered table.
uint32_t resolve_here(uint32_t name_hash, void** resource) {
  if (resource) *resource = nullptr;
  const uint8_t* ctx = t_ctx;
  const uint8_t* data = flow_data(ctx);
  if (!g_attached || !data || data[kFlowPhase] == kFlowPhaseDeclare) return 0;
  const uint32_t tag = tag_of(ctx, name_hash);
  const uint32_t id = get_id(data, tag, rd<uint8_t>(ctx, kNodeCtxFlowThread));
  void* res = texture_resource(id);
  if (!res) return 0;
  if (resource) *resource = res;
  return id;
}

bool transition_here(uint32_t id, uint32_t d3d12_state) {
  void* cl_ctx = id && g_transition ? g_get_ctx() : nullptr;
  if (!cl_ctx) return false;
  g_transition(cl_ctx, id, d3d12_state, 0xffffffffu);
  g_flush(cl_ctx);
  return true;
}

void flow_stats(rg_handle h, rg_flow_stats* out) {
  if (!out) return;
  *out = {};
  Res* r = res_of(h);
  if (!r) return;
  out->attached = g_attached ? 1u : 0u;
  out->last_id = r->last_id.load();
  out->hits = r->hits.load();
  out->misses = r->misses.load();
  out->outside = r->outside.load();
  out->id_changes = r->changes.load();
}

}  // namespace core::render_flow

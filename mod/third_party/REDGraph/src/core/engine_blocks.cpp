#include "core/engine_blocks.hpp"

#include <Windows.h>
#include <intrin.h>

#include <atomic>
#include <cstring>
#include <cwchar>
#include <mutex>
#include <array>
#include "core/engine_250.hpp"
#include "core/instance_mask.hpp"

#include <RED4ext/Api/v1/GameState.hpp>
#include <RED4ext/Api/v1/GameStates.hpp>
#include <RED4ext/GameStates.hpp>

#include "core/internal.hpp"
#include "core/prof.hpp"

namespace engine_blocks {
namespace {

// 2.31 RVAs (cp2077-symbols data/names_by_address.csv, ea - 0x140000000).
constexpr uintptr_t kUpdate3 = 0x334328;  // ?UpdateBuffer@GpuApi@@YAXUBufferRef@1@IPEBX@Z
constexpr uintptr_t kRawCS = 0x41a780;    // ?SetComputeShaderConstsRaw@GpuApi@@YAXIPEBX@Z
enum Fn : uint8_t { kFnUpdate3 = 0, kFnRawCS = 1, kFns = 2 };

// THE CATALOG - append only (an index is an id clients hold). name = the writing engine function (cp2077-symbols);
// ret = the return address right after its call into the hooked GpuApi function; size = the exact byte count it
// writes (0 = whatever it passes, kept up to kMaxBytes).
struct Entry {
  const char* name;
  Fn fn;
  uintptr_t ret;
  uint32_t size;
  const char* what;
};
const Entry kCatalog[] = {
    // 0-3: rg_engine_block of API v1 (RG_ENGINE_FOG_B6, _CLOUD_BAKE_B6, _CLOUD_WORLD_B6, _CB12) - always captured.
    {"CRenderVolumetricFogManager::Update", kFnRawCS, 0x7f93f0, 0,
     "the volumetric fog CS constants (b6, SVolFogConstants)"},
    {"CRenderNode_RenderVolumetricCloudsLighting::Execute", kFnRawCS, 0x7f3896, 0,
     "the volumetric clouds lighting CS constants (b6 of its self-shadow bake, 53c455b6)"},
    {"CRenderNode_RenderVolumetricClouds::Execute", kFnRawCS, 0x7f2672, 0,
     "the volumetric clouds CS constants (b6, VolumetricCludsState, 192 B; 3dd31a42)"},
    {"CRenderInterface::CalculateSharedConstants", kFnUpdate3, 0x229cf54, 2512,
     "the shared per-frame constants (cb12)"},
};
constexpr uint32_t kCount = sizeof(kCatalog) / sizeof(kCatalog[0]);
constexpr uint32_t kLegacy = 4;      // always captured
constexpr uint32_t kMaxBytes = 4096; // the most of one block kept (cb12 is 2512 B since 2.5)

// Every parameter is declared register-wide and forwarded untouched: BufferRef is 4 bytes and trivially copyable
// (passed in a register).
using Update3_t = void (*)(uint64_t buf, uint64_t a, const void* data);
using RawCS_t = void (*)(uint64_t size, const void* data);
Update3_t g_update3 = nullptr;
RawCS_t g_raw_cs = nullptr;

struct Block {
  std::atomic<bool> wanted{false};
  uintptr_t ret = 0;  // absolute, set at attach (0 = not captured)
  uint64_t seq = 0;   // writes seen so far (0 = none yet)
  uint32_t size = 0;
  uint32_t bufferRef = 0;
  uint8_t data[kMaxBytes];
};
Block g_blocks[kCount];
SRWLOCK g_lock = SRWLOCK_INIT;

std::mutex g_attach_mutex;
bool g_settled = false;            // BaseInitialization passed: a hook wanted from now on attaches at once
bool g_fn_attached[kFns] = {};
bool g_no_hooks = false;
RED4ext::v1::PluginHandle g_handle = nullptr;
const RED4ext::v1::Sdk* g_sdk = nullptr;

void store(uint32_t id, const void* data, uint32_t n, uint32_t bufferRef) {
  Block& b = g_blocks[id];
  const uint32_t c = n < kMaxBytes ? n : kMaxBytes;  // the engine reads n bytes
  AcquireSRWLockExclusive(&g_lock);
  std::memcpy(b.data, data, c);
  b.size = n;
  b.bufferRef = bufferRef;
  ++b.seq;
  ReleaseSRWLockExclusive(&g_lock);
  core::bindings::on_engine_block(id, data, c);  // cbuffers fed from it (host API)
}

// One writer per entry, at most a handful of entries per function: a linear compare of the return address.
void capture(Fn fn, uintptr_t ret, const void* data, uint64_t n, uint32_t bufferRef = 0) {
  if (!data) return;
  for (uint32_t i = 0; i < kCount; ++i)
    if (kCatalog[i].fn == fn && g_blocks[i].ret == ret) {
      if (!kCatalog[i].size || n == kCatalog[i].size) store(i, data, static_cast<uint32_t>(n), bufferRef);
      return;
    }
}

void d_update3(uint64_t buf, uint64_t a, const void* data) {
  core::prof::Scope prof_scope(core::prof::kEngineBlock);
  capture(kFnUpdate3, reinterpret_cast<uintptr_t>(_ReturnAddress()), data, a, static_cast<uint32_t>(buf));
  core::prof::Pause engine;
  g_update3(buf, a, data);
}

void d_raw_cs(uint64_t size, const void* data) {
  core::prof::Scope prof_scope(core::prof::kEngineBlock);
  capture(kFnRawCS, reinterpret_cast<uintptr_t>(_ReturnAddress()), data, size);
  core::prof::Pause engine;
  g_raw_cs(size, data);
}

// A flag file next to this DLL.
bool flag_file(const wchar_t* name) {
  HMODULE self = nullptr;
  if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                          reinterpret_cast<LPCWSTR>(&flag_file), &self))
    return false;
  wchar_t path[MAX_PATH];
  const DWORD n = GetModuleFileNameW(self, path, MAX_PATH);
  if (!n || n >= MAX_PATH) return false;
  wchar_t* slash = wcsrchr(path, L'\\');
  if (!slash || (slash - path) + 1 + wcslen(name) >= MAX_PATH) return false;
  wcscpy_s(slash + 1, MAX_PATH - (slash + 1 - path), name);
  return GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES;
}

// The exe is 2.31 iff the return address sits right after an E8 call whose target is exactly the hooked function.
bool call_site_ok(uintptr_t base, uintptr_t ret_rva, uintptr_t target_rva) {
  const auto* p = reinterpret_cast<const uint8_t*>(base + ret_rva - 5);
  if (p[0] != 0xE8) return false;
  int32_t rel;
  std::memcpy(&rel, p + 1, 4);
  return base + ret_rva + static_cast<intptr_t>(rel) == base + target_rva;
}

// Entry `id` starts being captured: its call site checked, its function hooked if it is not yet. g_attach_mutex held.
void arm_locked(uint32_t id) {
  if (g_no_hooks || g_blocks[id].ret) return;
  const auto base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
  const Entry& e = kCatalog[id];
  const uintptr_t target = e.fn == kFnUpdate3 ? kUpdate3 : kRawCS;
  if (!call_site_ok(base, e.ret, target)) {
    g_sdk->logger->WarnF(g_handle, "engine blocks: %s - the call site is not game 2.31's, NOT captured", e.name);
    return;
  }
  if (!g_fn_attached[e.fn]) {
    // A jmp already in a prologue = another plugin hooked it before us (FilmGrainFix does SetComputeShaderConstsRaw).
    g_sdk->logger->InfoF(g_handle, "engine blocks: prologue byte of %s 0x%02x",
                         e.fn == kFnUpdate3 ? "UpdateBuffer" : "SetComputeShaderConstsRaw",
                         *reinterpret_cast<const uint8_t*>(base + target));
    const bool ok = e.fn == kFnUpdate3
                        ? g_sdk->hooking->Attach(g_handle, reinterpret_cast<void*>(base + target),
                                                 reinterpret_cast<void*>(&d_update3), reinterpret_cast<void**>(&g_update3))
                        : g_sdk->hooking->Attach(g_handle, reinterpret_cast<void*>(base + target),
                                                 reinterpret_cast<void*>(&d_raw_cs), reinterpret_cast<void**>(&g_raw_cs));
    if (!ok) {
      g_sdk->logger->WarnF(g_handle, "engine blocks: %s did not attach - %s NOT captured",
                           e.fn == kFnUpdate3 ? "UpdateBuffer" : "SetComputeShaderConstsRaw", e.name);
      return;
    }
    g_fn_attached[e.fn] = true;
  }
  g_blocks[id].ret = base + e.ret;
  g_sdk->logger->InfoF(g_handle, "engine blocks: #%u %s captured - %s", id, e.name, e.what);
}


// Streamline's public x64 BaseStructure prefix is 32 B. These are copied fields
// of Constants v1/v2, not an embedded SDK or a reinterpretation of FrameToken.
// The DLL export is a public ABI boundary; no engine leaf is detoured here.
using SlSetFn = int32_t (*)(const void*, const void*, const void*);
std::atomic<uint64_t> g_cameraCaptureFrame{0};
SlSetFn g_slSet = nullptr;
using SlEvaluateFn=int32_t (*)(uint32_t,const void*,const void* const*,uint32_t,void*);
SlEvaluateFn g_slEvaluate=nullptr;
void* g_slEvaluateTarget=nullptr;
std::array<const void*,8> g_slTokens{};
using SlGetTokenFn=int32_t (*)(void**,const uint32_t*);
SlGetTokenFn g_slGetToken=nullptr;
void* g_slGetTokenTarget=nullptr;
struct TokenReceipt {
  uint64_t epoch=0,frame=0,generation=0;
  const void* token=nullptr;
  uint32_t index=0,status=RG_SL_TOKEN_NOT_OBSERVED;
};
struct TokenSlot {
  const void* token=nullptr;
  uint64_t generation=0,batch=0;
  uint32_t index=0;
  bool valid=false;
};
// The installed interposer has a rotating token pool. Record the *explicit*
// factory index and track repeated use of each returned object until its call
// completes. No token methods or private layout are used.
std::array<TokenSlot,32> g_slTokenSlots{};
uint64_t g_slWindowEpoch=0,g_slTokenGeneration=0,g_slGetBatch=0,g_slPoisonedBatch=0;
uint32_t g_slGetsInFlight=0;
bool g_slTokenLimit=false;
thread_local TokenReceipt t_setToken{},t_evaluateToken{};

std::array<void*,8> g_slCommands{};
std::array<uint64_t,8> g_slEvaluateFrames{};
std::array<uint32_t,8> g_slEvaluateAttempts{};
using SlTagFn=int32_t (*)(const void*,const void*,uint32_t,void*);
SlTagFn g_slTag=nullptr;void* g_slTagTarget=nullptr;
struct TaggedCameraResources {
  uint64_t frame=0,sequence=0;uint32_t view=UINT32_MAX,viewport=UINT32_MAX,known=0;
  const void* resources[3]{};uint32_t extent[3][4]{};
  uint32_t lifecycle[3]{UINT32_MAX,UINT32_MAX,UINT32_MAX};
};
std::array<TaggedCameraResources,8> g_slTags{},g_slEvaluatedTags{};
void* g_slTarget = nullptr;
std::mutex g_slMutex;
std::array<rg_camera_streamline,8> g_slFrames{};
static_assert(offsetof(rg_camera_streamline,evaluation_reason)==336 && sizeof(rg_camera_streamline)==368);
// Set/Tag must finish before the evaluation observation starts. An original
// may change SDK state before its observer publishes the completed payload.
struct CameraMutations {
  uint64_t sequence=0;
  uint32_t sets=0,tagCalls=0,ambiguousTags=0;
  std::array<uint32_t,3> tags{};
  bool ambiguousSet=false;
};
CameraMutations g_slMutations;
// Keep the lifetime of original calls across cancellation/rearm and even
// calls begun before an observation window. These counters are never reset.
std::atomic<uint64_t> g_slGlobalMutationSequence{0};
std::atomic<uint32_t> g_slGlobalMutationsInFlight{0};
struct SlMutationActivity {
  SlMutationActivity() {++g_slGlobalMutationsInFlight;++g_slGlobalMutationSequence;}
  ~SlMutationActivity() {--g_slGlobalMutationsInFlight;}
};
uint32_t cameraMutationReason() {
  if(g_slGlobalMutationsInFlight.load() || g_slMutations.sets || g_slMutations.tagCalls)return RG_SL_EVAL_MUTATION_IN_FLIGHT;
  if(g_slMutations.ambiguousSet || g_slMutations.ambiguousTags)return RG_SL_EVAL_MUTATION_CONFLICT;
  return RG_SL_EVAL_VERIFIED;
}
void beginTagMutation(uint32_t known) {
  ++g_slMutations.sequence;++g_slMutations.tagCalls;
  for(unsigned i=0;i<3;++i)if(known&(1u<<i)) {
    if(g_slMutations.tags[i]++)g_slMutations.ambiguousTags|=1u<<i;
  }
}
void endTagMutation(uint32_t known) {
  --g_slMutations.tagCalls;
  for(unsigned i=0;i<3;++i)if(known&(1u<<i))--g_slMutations.tags[i];
}
// Legacy SetTag writes viewport-global state. An unobserved or old-window
// mutation might have overwritten our selected tags. Later observed tags may
// reestablish them; an already completed evaluation keeps its frozen payload.
void invalidateUnobservedTagLocked(uint32_t viewport) {
  const auto selected=g_cameraCaptureFrame.load();
  if(!selected || selected!=core::gpu_assets::current_frame())return;
  const auto i=selected%g_slTags.size();
  if(g_slFrames[i].evaluation_verified)return;
  auto& saved=g_slTags[i];
  if(saved.frame==selected && viewport!=UINT32_MAX && saved.viewport!=viewport && !g_slMutations.tagCalls)return;
  if(g_slMutations.tagCalls)g_slMutations.ambiguousTags|=7;
  if(saved.frame==selected)saved={};
}
void invalidateUnobservedSetLocked(uint32_t viewport,bool indexVerified,uint32_t index) {
  const auto selected=g_cameraCaptureFrame.load();
  if(!selected || selected!=core::gpu_assets::current_frame())return;
  const auto i=selected%g_slFrames.size();auto& record=g_slFrames[i];
  if(record.evaluation_verified)return;
  if(!g_slMutations.sets) {
    if(record.frame!=selected || record.status!=1)return;
    if(viewport!=UINT32_MAX && record.viewport_id!=viewport)return;
    if(indexVerified && record.set_token_status==RG_SL_TOKEN_VERIFIED && index!=record.set_frame_index)return;
  }
  g_slMutations.ambiguousSet=true;
  if(record.frame==selected)record.status=2;
}
bool readOwn(const void* src, void* dst, size_t size) noexcept {
  SIZE_T copied=0;
  return src && ReadProcessMemory(GetCurrentProcess(),src,dst,size,&copied) && copied==size;
}

bool noExtension(const uint8_t* bytes) noexcept {
  uint64_t next=0;std::memcpy(&next,bytes,8);return next==0;
}
bool readViewport(const void* handle,uint32_t& id) noexcept {
  std::array<uint8_t,36> bytes{};
  constexpr uint8_t guid[16]={0x35,0x64,0x1b,0x17,0x3c,0x9b,0xc8,0x4f,0x99,0x94,0xfb,0xe5,0x25,0x69,0xaa,0xa4};
  uint64_t version=0;
  if(!readOwn(handle,bytes.data(),bytes.size()))return false;
  std::memcpy(&version,bytes.data()+24,8);
  if(std::memcmp(bytes.data()+8,guid,16) || version!=1 || !noExtension(bytes.data()))return false;
  std::memcpy(&id,bytes.data()+32,4);return true;
}
bool readEvaluationViewport(const void* const* inputs,uint32_t count,uint32_t& id) noexcept {
  if(!inputs || count>64)return false;
  bool found=false;
  for(uint32_t i=0;i<count;++i) {
    const void* input=nullptr;
    if(!readOwn(inputs+i,&input,sizeof(input)))return false;
    uint32_t candidate=UINT32_MAX;
    // Only exact typed ViewportHandle inputs count. Do not follow extension chains.
    if(readViewport(input,candidate)) {
      if(found)return false;
      found=true;id=candidate;
    }
  }
  return found;
}

uint32_t validateTokenLocked(const TokenReceipt& receipt,uint64_t frame,const void* token,bool completed=true) {
  if(receipt.status!=RG_SL_TOKEN_VERIFIED)return receipt.status;
  if(receipt.epoch!=g_slWindowEpoch || receipt.frame!=frame || g_cameraCaptureFrame.load()!=frame)
    return RG_SL_TOKEN_WINDOW_CHANGED;
  if(!token || receipt.token!=token)return RG_SL_TOKEN_POINTER_MISMATCH;
  if(g_slTokenLimit)return RG_SL_TOKEN_TRACKING_LIMIT;
  if(completed && g_slGetsInFlight)return RG_SL_TOKEN_OVERLAP;
  for(const auto& slot:g_slTokenSlots)if(slot.token==token) {
    return slot.valid && slot.generation==receipt.generation && slot.index==receipt.index ? RG_SL_TOKEN_VERIFIED : RG_SL_TOKEN_REUSED;
  }
  return RG_SL_TOKEN_NOT_OBSERVED;
}

int32_t d_slGetToken(void** output,const uint32_t* index) {
  uint64_t window=0,epoch=0,batch=0;
  {
    std::lock_guard lock(g_slMutex);
    window=g_cameraCaptureFrame.load();epoch=g_slWindowEpoch;
    if(!g_slGetsInFlight)++g_slGetBatch;
    batch=g_slGetBatch;++g_slGetsInFlight;
  }
  TokenReceipt* receipt=nullptr;
  if(window) {
    const auto caller=reinterpret_cast<uintptr_t>(_ReturnAddress())-reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    receipt=caller==core::e250::StreamlineSetTokenReturn?&t_setToken:
      caller==core::e250::StreamlineEvaluateTokenReturn?&t_evaluateToken:nullptr;
    if(receipt)*receipt={};
  } else {
    t_setToken={};t_evaluateToken={};
  }
  uint32_t first=0,last=0,view=UINT32_MAX;uint64_t node=0;
  const bool selected=receipt && window && window==core::gpu_assets::current_frame() &&
    core::render_flow::owner_context(&view,&node) && view==0;
  const bool haveIndex=window && readOwn(index,&first,sizeof(first));
  const auto result=g_slGetToken(output,index);
  const void* token=nullptr;
  const bool haveToken=g_cameraCaptureFrame.load() && result==0 && readOwn(output,&token,sizeof(token)) && token;
  const bool stableIndex=haveIndex && readOwn(index,&last,sizeof(last)) && first==last;
  {
    std::lock_guard lock(g_slMutex);
    --g_slGetsInFlight;
    if(!g_cameraCaptureFrame.load())return result;
    const bool sameWindow=window==g_cameraCaptureFrame.load() && epoch==g_slWindowEpoch;
    uint32_t status=RG_SL_TOKEN_VERIFIED;
    if(!sameWindow)status=RG_SL_TOKEN_WINDOW_CHANGED;
    else if(result!=0 || !haveToken)status=RG_SL_TOKEN_FACTORY_FAILED;
    else if(!stableIndex)status=RG_SL_TOKEN_INDEX_UNAVAILABLE;
    if(batch==g_slPoisonedBatch)status=RG_SL_TOKEN_OVERLAP;
    uint64_t generation=0;
    if(haveToken) {
      TokenSlot* slot=nullptr;
      for(auto& candidate:g_slTokenSlots)if(candidate.token==token){slot=&candidate;break;}
      if(!slot)for(auto& candidate:g_slTokenSlots)if(!candidate.token){slot=&candidate;break;}
      if(!slot)g_slTokenLimit=true;
      else {
        // Overlapping factory calls with different returned objects cannot
        // overwrite one another. Conflicting observations of the same slot
        // in one overlapping batch have no known mutation order.
        if(slot->token && slot->batch==batch && (!slot->valid || slot->index!=first))status=RG_SL_TOKEN_OVERLAP;
        const bool valid=status==RG_SL_TOKEN_VERIFIED;
        if(!slot->valid || !valid || slot->index!=first)slot->generation=++g_slTokenGeneration;
        slot->token=token;slot->index=first;slot->valid=valid;slot->batch=batch;
        generation=slot->generation;
      }
    } else if(result==0) {
      // The factory may have rotated an unobserved slot. Fail closed.
      g_slPoisonedBatch=batch;
      for(auto& slot:g_slTokenSlots)slot.valid=false;
    }
    if(g_slTokenLimit)status=RG_SL_TOKEN_TRACKING_LIMIT;
    if(selected && sameWindow)*receipt={epoch,window,generation,token,first,status};
  }
  return result;
}

int32_t d_slTag(const void* viewport,const void* tags,uint32_t count,void* command) {
  const void* caller=_ReturnAddress();
  core::instance_mask::invalidate_nested_streamline_tag_copy();
  SlMutationActivity activity;
  uint32_t view=UINT32_MAX;uint64_t node=0;const auto frame=core::gpu_assets::current_frame();
  const auto window=g_cameraCaptureFrame.load();
  uint32_t viewportId=UINT32_MAX;
  bool context=frame && window==frame && core::render_flow::owner_context(&view,&node) && view==0;
  const bool validViewport=window && readViewport(viewport,viewportId);
  uint64_t epoch=0;
  if(context) {
    std::lock_guard lock(g_slMutex);context=g_cameraCaptureFrame.load()==frame;epoch=g_slWindowEpoch;
  }
  TaggedCameraResources incoming;incoming.frame=frame;incoming.view=view;incoming.viewport=viewportId;
  constexpr uint8_t tagGuid[16]={0xad,0x5a,0x6a,0x4c,0x45,0xb4,0x6c,0x49,0x87,0xff,0x1a,0xf3,0x84,0x5b,0xe6,0x53};
  constexpr uint8_t resourceGuid[16]={0xcf,0x70,0x9d,0x3a,0x18,0x24,0x72,0x4b,0x83,0x91,0x13,0xf8,0x72,0x1c,0x72,0x61};
  if(context && (!validViewport || !tags || count>64))incoming.known=7;
  if(context && validViewport && tags && count<=64)for(uint32_t i=0;i<count;++i) {
    std::array<uint8_t,64> tag{};std::array<uint8_t,48> resource{};
    if(!readOwn(static_cast<const uint8_t*>(tags)+size_t(i)*64,tag.data(),tag.size())) {incoming.known=7;for(auto& r:incoming.resources)r=nullptr;break;}
    uint64_t version=0;std::memcpy(&version,tag.data()+24,8);
    if(version!=1 || std::memcmp(tag.data()+8,tagGuid,16) || !noExtension(tag.data())) {incoming.known=7;for(auto& r:incoming.resources)r=nullptr;break;}
    uint32_t type=UINT32_MAX;std::memcpy(&type,tag.data()+40,4);
    const unsigned index=type==3?0:type==0?1:type==4?2:3;
    if(index==3)continue;
    if(incoming.known&(1u<<index)) {incoming.known=7;for(auto& r:incoming.resources)r=nullptr;break;}
    incoming.known|=1u<<index; // Also invalidate an explicitly removed/unsupported resource.
    incoming.resources[index]=nullptr;std::fill(std::begin(incoming.extent[index]),std::end(incoming.extent[index]),0u);
    const void* wrapper=nullptr;std::memcpy(&wrapper,tag.data()+32,8);
    if(!readOwn(wrapper,resource.data(),resource.size()))continue;
    std::memcpy(&version,resource.data()+24,8);
    uint32_t lifecycle=UINT32_MAX;std::memcpy(&lifecycle,tag.data()+44,4);
    if(version!=1 || std::memcmp(resource.data()+8,resourceGuid,16) || resource[32]!=0 ||
       !noExtension(resource.data()) || lifecycle>2)continue;
    incoming.lifecycle[index]=lifecycle;
    // Ephemeral RGB tags cannot certify a later captured RGB resource.
    if(index!=1 && lifecycle==0)continue;
    std::memcpy(&incoming.resources[index],resource.data()+40,8);
    std::memcpy(incoming.extent[index],tag.data()+48,16);
    incoming.known|=1u<<index;
  }
  const uint32_t mutationMask=incoming.known;
  if(context) {
    std::lock_guard lock(g_slMutex);
    context=epoch==g_slWindowEpoch && g_cameraCaptureFrame.load()==frame;
    if(context)beginTagMutation(mutationMask);
  }
  // OnlyValidNow: copy before SetTag returns, never dereference its resource
  // later at Evaluate. The SDK may make a private copy in the original call.
  uint64_t tagCopy=0;
  if(context && (incoming.known&2) && incoming.resources[1] && incoming.lifecycle[1]==0) {
    core::instance_mask::copy_streamline_depth(frame,command,const_cast<void*>(incoming.resources[1]),incoming.lifecycle[1]);
    if(count==1)tagCopy=core::instance_mask::begin_streamline_depth_tag_copy(frame,command,incoming.resources[1],caller,incoming.extent[1]);
  }
  const auto result=g_slTag(viewport,tags,count,command);
  if(tagCopy)core::instance_mask::end_streamline_depth_tag_copy(tagCopy);
  if(context && (incoming.known&2) && incoming.resources[1] && incoming.lifecycle[1]==0)
    core::instance_mask::accept_streamline_depth_tag(frame,command,incoming.resources[1],result==0);
  uint32_t viewportAfter=UINT32_MAX;
  const bool stableViewport=validViewport && readViewport(viewport,viewportAfter) && viewportId==viewportAfter;
  if(context && (result!=0 || !stableViewport)) {
    incoming.known=7;for(auto& r:incoming.resources)r=nullptr;
    if(!stableViewport)viewportId=UINT32_MAX;
  }
  if(context) {
    std::lock_guard lock(g_slMutex);auto& saved=g_slTags[frame%g_slTags.size()];
    if(epoch!=g_slWindowEpoch || g_cameraCaptureFrame.load()!=frame) {
      invalidateUnobservedTagLocked(stableViewport?viewportId:UINT32_MAX);return result;
    }
    endTagMutation(mutationMask);
    if(frame!=core::gpu_assets::current_frame())return result;
    if(!incoming.known)return result;
    if(saved.frame!=frame || saved.viewport!=viewportId)saved={};
    saved.frame=frame;saved.view=view;saved.viewport=viewportId;++saved.sequence;
    for(unsigned i=0;i<3;++i)if(incoming.known&(1u<<i)) {
      saved.resources[i]=incoming.resources[i];saved.lifecycle[i]=incoming.lifecycle[i];std::memcpy(saved.extent[i],incoming.extent[i],16);saved.known|=1u<<i;
    }
  } else if(g_cameraCaptureFrame.load()) {
    std::lock_guard lock(g_slMutex);invalidateUnobservedTagLocked(stableViewport?viewportId:UINT32_MAX);
  }
  return result;
}

int32_t d_slSet(const void* constants,const void* token,const void* viewport) {
  SlMutationActivity activity;
  uint32_t view=UINT32_MAX; uint64_t node=0;
  const auto frame=core::gpu_assets::current_frame();
  const auto window=g_cameraCaptureFrame.load();
  bool context=frame && window==frame && core::render_flow::owner_context(&view,&node) && view==0 &&
    reinterpret_cast<uintptr_t>(_ReturnAddress())==reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr))+core::e250::StreamlineSetReturn;
  TokenReceipt receipt,unobservedReceipt;
  uint32_t tokenStatus=RG_SL_TOKEN_NOT_OBSERVED;
  uint64_t epoch=0;
  if(window) {
    if(context) {receipt=t_setToken;t_setToken={};}
    std::lock_guard lock(g_slMutex);epoch=g_slWindowEpoch;
    context=context && g_cameraCaptureFrame.load()==frame && (!receipt.epoch || receipt.epoch==epoch);
    if(g_cameraCaptureFrame.load()==window && !g_slGetsInFlight && !g_slTokenLimit)
      for(const auto& slot:g_slTokenSlots)if(slot.token==token && slot.valid) {
        unobservedReceipt={epoch,window,slot.generation,token,slot.index,RG_SL_TOKEN_VERIFIED};break;
      }
    if(context) {
      tokenStatus=validateTokenLocked(receipt,frame,token,false);
      ++g_slMutations.sequence;
      if(g_slMutations.sets++)g_slMutations.ambiguousSet=true;
      const auto i=frame%g_slFrames.size();
      if(g_slEvaluateAttempts[i] && g_slFrames[i].frame==frame) {
        g_slFrames[i].status=2;g_slFrames[i].evaluation_verified=0;
        g_slFrames[i].evaluation_reason=RG_SL_EVAL_OBSERVATION_CHANGED;
        g_slCommands[i]=nullptr;g_slEvaluatedTags[i]={};
      }
    }
  }
  std::array<uint8_t,456> before{},after{};
  uint32_t viewportBefore=UINT32_MAX,viewportId=UINT32_MAX;
  const bool validViewport=window && readViewport(viewport,viewportBefore);
  const bool copied=context && validViewport && readOwn(constants,before.data(),before.size());
  const auto result=g_slSet(constants,token,viewport);
  const bool stableViewport=validViewport && readViewport(viewport,viewportId) && viewportBefore==viewportId;
  const auto invalidateUnobserved=[&]() {
    const bool indexVerified=validateTokenLocked(unobservedReceipt,g_cameraCaptureFrame.load(),token)==RG_SL_TOKEN_VERIFIED;
    invalidateUnobservedSetLocked(stableViewport?viewportId:UINT32_MAX,indexVerified,unobservedReceipt.index);
  };
  const auto invalidate=[&]() {
    if(!context || g_cameraCaptureFrame.load()!=frame) {
      if(g_cameraCaptureFrame.load()) {
        std::lock_guard lock(g_slMutex);invalidateUnobserved();
      }
      return;
    }
    std::lock_guard lock(g_slMutex);const auto index=frame%g_slFrames.size();
    if(g_cameraCaptureFrame.load()!=frame || epoch!=g_slWindowEpoch) {
      invalidateUnobserved();return;
    }
    --g_slMutations.sets;
    if(tokenStatus==RG_SL_TOKEN_VERIFIED)tokenStatus=validateTokenLocked(receipt,frame,token);
    auto& record=g_slFrames[index];const auto previous=record;
    record={sizeof(rg_camera_streamline),3,view,0,frame};g_slTokens[index]=nullptr;g_slCommands[index]=nullptr;
    g_slEvaluatedTags[index]={};
    record.set_token_status=tokenStatus;
    if(tokenStatus==RG_SL_TOKEN_VERIFIED)record.set_frame_index=receipt.index;
    record.evaluation_result=INT32_MIN;record.evaluation_attempts=g_slEvaluateAttempts[index];
    if(record.evaluation_attempts) {
      record.evaluation_reason=RG_SL_EVAL_OBSERVATION_CHANGED;record.evaluation_result=previous.evaluation_result;
      record.evaluate_token_status=previous.evaluate_token_status;record.evaluate_frame_index=previous.evaluate_frame_index;
      record.token_pointer_matches=previous.token_pointer_matches;
    }
  };
  if(!copied || result!=0 || g_cameraCaptureFrame.load()!=frame || frame!=core::gpu_assets::current_frame() ||
     !readOwn(constants,after.data(),after.size()) || before!=after || !stableViewport) {invalidate();return result;}
  constexpr uint8_t guid[16]={0xd7,0x5a,0xd3,0xdc,0x4a,0x4e,0xad,0x4b,0xa9,0x0c,0xe0,0xc4,0x9e,0xb2,0x3a,0xfe};
  uint64_t version=0;std::memcpy(&version,before.data()+24,8);
  if(std::memcmp(before.data()+8,guid,16) || (version!=1 && version!=2) || !noExtension(before.data())) {invalidate();return result;}
  rg_camera_streamline value{sizeof(value),1,view,static_cast<uint32_t>(version),frame,1,node};
  value.viewport_id=viewportId;
  value.depth_inverted=before[444];value.reset=before[447];value.orthographic=before[448];
  std::memcpy(value.projection,before.data()+32,64);
  std::memcpy(value.inverse_projection,before.data()+96,64);
  std::memcpy(value.jitter,before.data()+352,8);
  std::memcpy(value.position,before.data()+376,12);
  std::memcpy(value.up,before.data()+388,12);
  std::memcpy(value.right,before.data()+400,12);
  std::memcpy(value.forward,before.data()+412,12);
  std::memcpy(value.near_far_fov_aspect,before.data()+424,16);
  std::lock_guard lock(g_slMutex);
  if(g_cameraCaptureFrame.load()!=frame || epoch!=g_slWindowEpoch) {
    invalidateUnobserved();return result;
  }
  --g_slMutations.sets;
  if(tokenStatus==RG_SL_TOKEN_VERIFIED)tokenStatus=validateTokenLocked(receipt,frame,token);
  value.set_token_status=tokenStatus;
  if(tokenStatus==RG_SL_TOKEN_VERIFIED)value.set_frame_index=receipt.index;
  value.evaluation_result=INT32_MIN;
  const auto i=frame%g_slFrames.size();
  auto& previous=g_slFrames[i];
  if(previous.frame==frame) {
    value.calls=previous.calls+1;
    // Multiple unequal constants for one observed main view are ambiguous.
    if(previous.status!=1 || std::memcmp(previous.projection,value.projection,64) ||
       std::memcmp(previous.inverse_projection,value.inverse_projection,64) ||
       std::memcmp(previous.position,value.position,12) || std::memcmp(previous.jitter,value.jitter,8) ||
       std::memcmp(previous.up,value.up,12) || std::memcmp(previous.right,value.right,12) ||
       std::memcmp(previous.forward,value.forward,12) ||
       std::memcmp(previous.near_far_fov_aspect,value.near_far_fov_aspect,16) ||
       previous.viewport_id!=value.viewport_id || previous.depth_inverted!=value.depth_inverted ||
       previous.reset!=value.reset || previous.orthographic!=value.orthographic ||
       previous.set_token_status!=RG_SL_TOKEN_VERIFIED || value.set_token_status!=RG_SL_TOKEN_VERIFIED ||
       previous.set_frame_index!=value.set_frame_index || g_slEvaluateAttempts[i]!=0)value.status=2;
  }
  if(g_slEvaluateAttempts[i] || frame!=core::gpu_assets::current_frame()) {
    value.status=2;value.evaluation_reason=RG_SL_EVAL_OBSERVATION_CHANGED;
    value.evaluation_attempts=g_slEvaluateAttempts[i];value.evaluation_result=previous.evaluation_result;
    value.evaluate_token_status=previous.evaluate_token_status;value.evaluate_frame_index=previous.evaluate_frame_index;
    value.token_pointer_matches=previous.token_pointer_matches;
    g_slCommands[i]=nullptr;g_slEvaluatedTags[i]={};
  }
  previous=value;
  g_slTokens[i]=token;
  return result;
}

int32_t d_slEvaluate(uint32_t feature,const void* token,const void* const* inputs,uint32_t count,void* command) {
  uint32_t view=UINT32_MAX;uint64_t node=0;
  const auto frame=core::gpu_assets::current_frame();
  bool context=frame && g_cameraCaptureFrame.load()==frame && core::render_flow::owner_context(&view,&node) && view==0 && (feature==0 || feature==1001) &&
    reinterpret_cast<uintptr_t>(_ReturnAddress())==reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr))+core::e250::StreamlineEvaluateReturn;

  uint32_t evaluatedViewport=UINT32_MAX;
  const bool uniqueViewport=context && readEvaluationViewport(inputs,count,evaluatedViewport);

  uint64_t constantsCalls=0,observationEpoch=0,mutationSequence=0,globalMutationSequence=0;TaggedCameraResources frozenTags;
  TokenReceipt receipt;
  uint32_t attempt=0;
  if(context) {
    receipt=t_evaluateToken;t_evaluateToken={};
    std::lock_guard lock(g_slMutex);const auto i=frame%g_slFrames.size();
    observationEpoch=g_slWindowEpoch;
    context=g_cameraCaptureFrame.load()==frame && (!receipt.epoch || receipt.epoch==observationEpoch);
    if(context) {
      if(g_slEvaluateFrames[i]!=frame) {g_slEvaluateFrames[i]=frame;g_slEvaluateAttempts[i]=0;}
      attempt=++g_slEvaluateAttempts[i];
      auto& record=g_slFrames[i];
      if(record.frame!=frame)record={sizeof(record),0,view,0,frame};
      record.evaluation_verified=0;record.evaluation_attempts=attempt;record.evaluation_result=INT32_MIN;
      record.evaluate_token_status=validateTokenLocked(receipt,frame,token,false);
      record.token_pointer_matches=token && g_slTokens[i]==token;
      if(record.evaluate_token_status==RG_SL_TOKEN_VERIFIED)record.evaluate_frame_index=receipt.index;
      else record.evaluate_frame_index=0;
      g_slCommands[i]=nullptr;g_slEvaluatedTags[i]={};
      globalMutationSequence=g_slGlobalMutationSequence.load();
      if(attempt!=1) {record.status=2;record.evaluation_reason=RG_SL_EVAL_MULTIPLE;}
      else if(record.status!=1 || record.view!=view || !record.calls)record.evaluation_reason=RG_SL_EVAL_CONSTANTS_UNAVAILABLE;
      else if(!uniqueViewport)record.evaluation_reason=RG_SL_EVAL_VIEWPORT_UNVERIFIED;
      else if(record.viewport_id!=evaluatedViewport)record.evaluation_reason=RG_SL_EVAL_VIEWPORT_MISMATCH;
      else if(record.set_token_status!=RG_SL_TOKEN_VERIFIED)record.evaluation_reason=RG_SL_EVAL_SET_TOKEN_UNVERIFIED;
      else if(record.evaluate_token_status!=RG_SL_TOKEN_VERIFIED)record.evaluation_reason=RG_SL_EVAL_TOKEN_UNVERIFIED;
      else if(record.set_frame_index!=record.evaluate_frame_index)record.evaluation_reason=RG_SL_EVAL_FRAME_INDEX_MISMATCH;
      else if(!command)record.evaluation_reason=RG_SL_EVAL_COMMAND_LIST_MISMATCH;
      else if(const auto reason=cameraMutationReason();reason!=RG_SL_EVAL_VERIFIED)record.evaluation_reason=reason;
      else {
        frozenTags=g_slTags[i];
        if(frozenTags.frame!=frame || frozenTags.view!=view || frozenTags.viewport!=evaluatedViewport)
          record.evaluation_reason=RG_SL_EVAL_TAGS_UNAVAILABLE;
        else {constantsCalls=record.calls;mutationSequence=g_slMutations.sequence;record.evaluation_reason=RG_SL_EVAL_PENDING;}
      }
    }
  }
  // Invalidate any earlier depth link before entering the original call. No
  // mutex spans Streamline; completion must retain this exact evaluation.
  const uint64_t depthEvaluation=context?core::instance_mask::begin_streamline_depth_evaluation(frame):0;
  if(constantsCalls && uniqueViewport && frozenTags.frame==frame &&
     frozenTags.viewport==evaluatedViewport && (frozenTags.known&2))
  {
    // These contracts retain valid input until Evaluate/Present. OnlyValidNow
    // was already copied inside SetTag and must NEVER be dereferenced here.
    if(frozenTags.lifecycle[1]==1 || frozenTags.lifecycle[1]==2) {
      core::instance_mask::copy_streamline_depth(frame,command,const_cast<void*>(frozenTags.resources[1]),frozenTags.lifecycle[1]);
      core::instance_mask::accept_streamline_depth_tag(frame,command,frozenTags.resources[1],true);
    }
  }
  const auto result=g_slEvaluate(feature,token,inputs,count,command);
  uint32_t viewportAfter=UINT32_MAX;
  const bool sameViewport=context && uniqueViewport && readEvaluationViewport(inputs,count,viewportAfter) && viewportAfter==evaluatedViewport;
  bool evaluationVerified=false;
  if(context) {
    std::lock_guard lock(g_slMutex);const auto i=frame%g_slFrames.size();auto& record=g_slFrames[i];
    if(observationEpoch==g_slWindowEpoch && g_cameraCaptureFrame.load()==frame && record.frame==frame &&
       g_slEvaluateFrames[i]==frame && g_slEvaluateAttempts[i]==attempt) {
      record.evaluation_result=result;
      if(record.evaluation_reason==RG_SL_EVAL_PENDING) {
        record.evaluate_token_status=validateTokenLocked(receipt,frame,token);
        if(result!=0)record.evaluation_reason=RG_SL_EVAL_ORIGINAL_FAILED;
        else if(record.evaluate_token_status!=RG_SL_TOKEN_VERIFIED)record.evaluation_reason=RG_SL_EVAL_TOKEN_UNVERIFIED;
        else if(g_slMutations.sequence!=mutationSequence || g_slGlobalMutationSequence.load()!=globalMutationSequence ||
                cameraMutationReason()!=RG_SL_EVAL_VERIFIED)record.evaluation_reason=RG_SL_EVAL_MUTATED_DURING;
        else if(!sameViewport || frame!=core::gpu_assets::current_frame() || record.view!=view || record.status!=1 || attempt!=1 ||
                record.calls!=constantsCalls || !constantsCalls || record.set_token_status!=RG_SL_TOKEN_VERIFIED ||
                record.set_frame_index!=receipt.index || record.viewport_id!=evaluatedViewport ||
                g_slTags[i].frame!=frozenTags.frame || g_slTags[i].viewport!=frozenTags.viewport ||
                g_slTags[i].sequence!=frozenTags.sequence)record.evaluation_reason=RG_SL_EVAL_OBSERVATION_CHANGED;
        else {
          evaluationVerified=true;record.evaluation_verified=1;record.evaluation_reason=RG_SL_EVAL_VERIFIED;
          record.evaluate_node_hash=node;record.evaluated_feature=feature;g_slCommands[i]=command;g_slEvaluatedTags[i]=frozenTags;
        }
      }
    }
    auto& tags=g_slTags[i];
    if(observationEpoch==g_slWindowEpoch && tags.frame==frame && tags.viewport==evaluatedViewport && tags.lifecycle[1]==2) {
      // The contract expires at this Evaluate, including a failed call.
      tags.resources[1]=nullptr;tags.lifecycle[1]=UINT32_MAX;++tags.sequence;
    }
  }
  // A successful native return is insufficient: commit only the unchanged
  // frame/token/viewport/constants/tags observation checked above. This call
  // is outside g_slMutex, and its host token rejects stale concurrent finishes.
  if(context)core::instance_mask::finish_streamline_depth_evaluation(frame,depthEvaluation,command,frozenTags.resources[1],evaluationVerified);
  // Streamline 2.14.1 may return its VRAM warning after the feature callback
  // completes. Keep the original result and withhold the capture certificate.
  constexpr int32_t warnOutOfVram=39; // sl::Result::eWarnOutOfVRAM
  if(context && result==warnOutOfVram)
    g_sdk->logger->WarnF(g_handle,"Camera: Streamline Evaluate frame=%llu view=%u feature=%u attempt=%u result=%d (eWarnOutOfVRAM); projection certificate withheld",
      frame,view,feature,attempt,result);
  return result;
}
void attachStreamline() {
  auto module=GetModuleHandleW(L"sl.interposer.dll");
  auto* target=module?reinterpret_cast<void*>(GetProcAddress(module,"slSetConstants")):nullptr;
  if(!target || !g_sdk->hooking || !g_sdk->hooking->Attach)return;
  if(g_sdk->hooking->Attach(g_handle,target,reinterpret_cast<void*>(&d_slSet),reinterpret_cast<void**>(&g_slSet)))g_slTarget=target;
  auto* tag=module?reinterpret_cast<void*>(GetProcAddress(module,"slSetTag")):nullptr;
  if(g_slTarget && tag && g_sdk->hooking->Attach(g_handle,tag,reinterpret_cast<void*>(&d_slTag),reinterpret_cast<void**>(&g_slTag)))g_slTagTarget=tag;
  auto* evaluate=module?reinterpret_cast<void*>(GetProcAddress(module,"slEvaluateFeature")):nullptr;
  if(g_slTarget && evaluate && g_sdk->hooking->Attach(g_handle,evaluate,reinterpret_cast<void*>(&d_slEvaluate),reinterpret_cast<void**>(&g_slEvaluate)))g_slEvaluateTarget=evaluate;
  auto* factory=module?reinterpret_cast<void*>(GetProcAddress(module,"slGetNewFrameToken")):nullptr;
  if(g_slTarget && g_slEvaluateTarget && factory && g_sdk->hooking->Attach(g_handle,factory,reinterpret_cast<void*>(&d_slGetToken),reinterpret_cast<void**>(&g_slGetToken)))g_slGetTokenTarget=factory;
  g_sdk->logger->InfoF(g_handle,"Camera: Streamline observers set=%s tag=%s evaluate=%s frame_token=%s",g_slTarget?"attached":"unavailable",g_slTagTarget?"attached":"unavailable",g_slEvaluateTarget?"attached":"unavailable",g_slGetTokenTarget?"attached":"unavailable");
}

// The hooks attach at BaseInitialization's OnEnter, not in Main(Load): by then every RED4ext plugin has loaded (and
// registered with us). FilmGrainFix byte-checks SetComputeShaderConstsRaw's prologue before hooking it and unloads
// itself on a mismatch - our jmp, written first (plugins load alphabetically), made it unload. Attaching last also keeps
// OUR detour the outermost one, which the _ReturnAddress() match in the bodies requires.
bool on_base_init_enter(RED4ext::CGameApplication*) {
  std::lock_guard<std::mutex> lock(g_attach_mutex);
  g_settled = true;
  g_no_hooks = flag_file(L"no_hooks");
  if (g_no_hooks) {
    g_sdk->logger->Info(g_handle, "engine blocks: flag file no_hooks - nothing captured");
    return true;
  }
  for (uint32_t i = 0; i < kCount; ++i)
    if (g_blocks[i].wanted.load()) arm_locked(i);
  attachStreamline();
  return true;
}

}  // namespace

void attach(RED4ext::v1::PluginHandle handle, const RED4ext::v1::Sdk* sdk) {
  g_handle = handle;
  g_sdk = sdk;
  for (uint32_t i = 0; i < kLegacy; ++i) g_blocks[i].wanted.store(true);
  static RED4ext::v1::GameState state{&on_base_init_enter, nullptr, nullptr};
  if (!sdk->gameStates->Add(handle, RED4ext::EGameStateType::BaseInitialization, &state)) {
    sdk->logger->Warn(handle, "engine blocks: could not register the BaseInitialization state - attaching now");
    on_base_init_enter(nullptr);
  }
}

void detach(RED4ext::v1::PluginHandle handle, const RED4ext::v1::Sdk* sdk) {
  std::lock_guard<std::mutex> lock(g_attach_mutex);
  const auto base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
  if (g_fn_attached[kFnUpdate3]) sdk->hooking->Detach(handle, reinterpret_cast<void*>(base + kUpdate3));
  if (g_fn_attached[kFnRawCS]) sdk->hooking->Detach(handle, reinterpret_cast<void*>(base + kRawCS));
  if(g_slGetTokenTarget)sdk->hooking->Detach(handle,g_slGetTokenTarget);
  g_slGetTokenTarget=nullptr;
  if(g_slTagTarget)sdk->hooking->Detach(handle,g_slTagTarget);
  g_slTagTarget=nullptr;
  if(g_slEvaluateTarget)sdk->hooking->Detach(handle,g_slEvaluateTarget);
  g_slEvaluateTarget=nullptr;
  if(g_slTarget) sdk->hooking->Detach(handle,g_slTarget);
  g_slTarget=nullptr;
  g_fn_attached[kFnUpdate3] = g_fn_attached[kFnRawCS] = false;
  for (Block& b : g_blocks) b.ret = 0;
}

uint32_t count() { return kCount; }

bool want(uint32_t id) {
  if (id >= kCount) return false;
  if (g_blocks[id].wanted.exchange(true)) return true;
  std::lock_guard<std::mutex> lock(g_attach_mutex);
  if (g_settled) arm_locked(id);  // asked after BaseInitialization: hooked now
  return true;
}

int32_t find(const char* name) {
  if (!name) return -1;
  for (uint32_t i = 0; i < kCount; ++i)
    if (std::strcmp(kCatalog[i].name, name) == 0) return static_cast<int32_t>(i);
  return -1;
}

const char* name(uint32_t id) { return id < kCount ? kCatalog[id].name : "?"; }

uint64_t latest(uint32_t id, void* out, uint32_t max_bytes, uint32_t* size) {
  if (id >= kCount) return 0;
  const Block& b = g_blocks[id];
  AcquireSRWLockShared(&g_lock);
  const uint64_t s = b.seq;
  if (size) *size = b.size;
  if (out && s) {
    uint32_t c = b.size < kMaxBytes ? b.size : kMaxBytes;
    if (c > max_bytes) c = max_bytes;
    std::memcpy(out, b.data, c);
  }
  ReleaseSRWLockShared(&g_lock);
  return s;
}


void camera_window(uint64_t frame) {
  std::lock_guard lock(g_slMutex);
  ++g_slWindowEpoch;g_slTokenSlots={};g_slTokenLimit=false;g_slMutations={};
  if(frame) {
    const auto i=frame%g_slFrames.size();
    g_slFrames[i]={};g_slTokens[i]=nullptr;g_slCommands[i]=nullptr;
    g_slEvaluateFrames[i]=frame;g_slEvaluateAttempts[i]=0;g_slTags[i]={};g_slEvaluatedTags[i]={};
  }
  g_cameraCaptureFrame.store(frame);
}
uint64_t camera_source(float* out,uint32_t* bufferRef) {
  AcquireSRWLockShared(&g_lock);
  const auto& b=g_blocks[RG_ENGINE_CB12];
  const uint64_t seq=b.size==2512?b.seq:0;
  if(seq) {std::memcpy(out,b.data,2512);*bufferRef=b.bufferRef;}
  ReleaseSRWLockShared(&g_lock);
  return seq;
}
int32_t camera_streamline(uint64_t frame,uint32_t view,void* evaluation_list,const void* const* captured_resources,rg_camera_streamline* out) {
  constexpr auto oldSize=offsetof(rg_camera_streamline,evaluation_reason);
  if(!out || out->struct_size<oldSize)return RG_E_ARG;
  const size_t size=out->struct_size<sizeof(*out)?out->struct_size:sizeof(*out);
  std::lock_guard lock(g_slMutex);
  const auto& value=g_slFrames[frame%g_slFrames.size()];
  rg_camera_streamline copy{static_cast<uint32_t>(size)};
  copy.evaluation_result=INT32_MIN;
  if(g_cameraCaptureFrame.load()!=frame || value.frame!=frame || value.view!=view) {
    std::memcpy(out,&copy,size);return RG_E_UNAVAILABLE;
  }
  copy=value;copy.struct_size=static_cast<uint32_t>(size);
  copy.evaluation_list_matches=evaluation_list && evaluation_list==g_slCommands[frame%g_slFrames.size()];
  if(copy.evaluation_verified && !copy.evaluation_list_matches) {
    copy.evaluation_verified=0;copy.evaluation_reason=RG_SL_EVAL_COMMAND_LIST_MISMATCH;
  }

  const auto& tags=g_slEvaluatedTags[frame%g_slFrames.size()];
  if(tags.frame==frame && tags.view==view && tags.viewport==value.viewport_id) {
    copy.resource_known_mask=tags.known;
    for(unsigned i=0;i<3;++i) {
      if(captured_resources && (tags.known&(1u<<i)) && tags.resources[i] && tags.resources[i]==captured_resources[i])copy.resource_match_mask|=1u<<i;
      std::memcpy(copy.resource_extent[i],tags.extent[i],16);
    }
    copy.resource_identity_matches=copy.resource_match_mask==7;
  }
  std::memcpy(out,&copy,size);
  return 0;
}
}  // namespace engine_blocks

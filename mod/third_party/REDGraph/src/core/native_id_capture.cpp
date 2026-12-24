#include "core/native_id_capture.hpp"
#include "core/renderer_id_probe.hpp"

#include "core/instance_owners.hpp"
#include "core/instance_mask.hpp"
#include "core/internal.hpp"

#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstring>
#include <deque>
#include <iterator>
#include <mutex>
#include <new>
#include <thread>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

namespace core::native_id_capture {
using Microsoft::WRL::ComPtr;

bool is_gbuffer_layout(const D3D12_GRAPHICS_PIPELINE_STATE_DESC& d) noexcept {
  return (d.NumRenderTargets == 3 || d.NumRenderTargets == 4) &&
         d.RTVFormats[0] == DXGI_FORMAT_R10G10B10A2_UNORM &&
         d.RTVFormats[1] == DXGI_FORMAT_R10G10B10A2_UNORM &&
         d.RTVFormats[2] == DXGI_FORMAT_R8G8B8A8_UNORM &&
         (d.NumRenderTargets == 3 || d.RTVFormats[3] == DXGI_FORMAT_R16G16B16A16_FLOAT) &&
         d.DSVFormat == DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
}

namespace {
constexpr UINT UploadBytes = 1024 * 1024;
constexpr UINT DrawInstanceLimit = 4096;
constexpr UINT TargetBindingLimit = 512;
constexpr uint64_t ResourceBudget = 192ull * 1024 * 1024;
constexpr uint64_t DepthOwnerResourceBudget = 192ull * 1024 * 1024;
static_assert(sizeof(rg_renderer_id_fragment)==8);
constexpr uint64_t SourceBudget = 48ull * 1024 * 1024;
constexpr uint64_t DepthOwnerSourceBudget = 16ull * 1024 * 1024;
constexpr size_t PipelineLimit = 1024, QueueLimit = 256;
constexpr size_t DepthOwnerPipelineLimit = 128, DepthOwnerQueueLimit = 16;
constexpr size_t DepthOwnerPrewarmQueueLimit = 4;
constexpr unsigned DepthOwnerPrewarmRequestsPerFrame = 2;
constexpr size_t GBufferPrewarmSlots = PipelineLimit - 128;
constexpr size_t CharacterPrewarmSlots = PipelineLimit - 64;
constexpr size_t HairQueueLimit = 16, CharacterQueueLimit = 12, GBufferQueueLimit = 8;
constexpr unsigned HairRequestsPerFrame = 6, CharacterRequestsPerFrame = 8, GBufferRequestsPerFrame = 2;
constexpr size_t CreationBacklogLimit = 32768;
constexpr uint64_t PrewarmColdFrames = 240;
constexpr uint64_t MarkerTag = 0x4356444349443031ull;
constexpr uint64_t DepthOwnerMarkerTag = 0x4356444349444431ull;
constexpr uint32_t Unknown = UINT32_MAX;
using Marker = std::array<uint64_t, 4>;

std::atomic<uint64_t> g_sourceBytes = 0;
std::atomic<uint64_t> g_depthOwnerSourceBytes = 0;
std::atomic<uint64_t>& source_bytes(bool depthOwnerOnly) noexcept {
  return depthOwnerOnly ? g_depthOwnerSourceBytes : g_sourceBytes;
}
struct ShaderSource {
  std::vector<uint8_t> bytes;
  uint64_t charge = 0;
  bool depthOwnerOnly = false;
  ~ShaderSource() { source_bytes(depthOwnerOnly) -= charge; }
};
std::unordered_multimap<uint64_t, std::shared_ptr<const ShaderSource>> g_shaderSources;
std::unordered_multimap<uint64_t, std::shared_ptr<const ShaderSource>> g_depthOwnerShaderSources;
auto& shader_sources(bool depthOwnerOnly) noexcept {
  return depthOwnerOnly ? g_depthOwnerShaderSources : g_shaderSources;
}
void reclaim_source_pool(bool depthOwnerOnly) noexcept;

bool source_room(uint64_t bytes, bool depthOwnerOnly) {
  const auto budget = depthOwnerOnly ? DepthOwnerSourceBudget : SourceBudget;
  const auto fits = [&] {
    const auto used = source_bytes(depthOwnerOnly).load();
    return used <= budget && bytes <= budget - used;
  };
  if (fits()) return true;
  std::erase_if(shader_sources(depthOwnerOnly), [](const auto& entry) { return entry.second.use_count() == 1; });
  if (!fits()) reclaim_source_pool(depthOwnerOnly);
  return fits();
}

std::shared_ptr<const ShaderSource> keep_shader(D3D12_SHADER_BYTECODE code, uint32_t& limits, bool depthOwnerOnly) {
  const auto* begin = static_cast<const uint8_t*>(code.pShaderBytecode);
  uint64_t key = code.BytecodeLength;
  if (code.BytecodeLength >= 20) {
    uint64_t low, high;
    std::memcpy(&low, begin + 4, sizeof(low));
    std::memcpy(&high, begin + 12, sizeof(high));
    key ^= low ^ (high * 1099511628211ull);
  }
  auto& sources = shader_sources(depthOwnerOnly);
  const auto [first, last] = sources.equal_range(key);
  for (auto entry = first; entry != last; ++entry) {
    const auto& bytes = entry->second->bytes;
    if (bytes.size() == code.BytecodeLength && std::memcmp(bytes.data(), begin, bytes.size()) == 0)
      return entry->second;
  }
  const uint64_t charge = sizeof(ShaderSource) + 128 + code.BytecodeLength;
  if (!source_room(charge, depthOwnerOnly)) {
    limits |= 1u << RG_RENDERER_ID_LIMIT_PIPELINE_BYTES;
    return {};
  }
  auto shader = std::make_shared<ShaderSource>();
  shader->bytes.assign(begin, begin + code.BytecodeLength);
  shader->depthOwnerOnly = depthOwnerOnly;
  shader->charge = charge;
  source_bytes(depthOwnerOnly) += charge;
  sources.emplace(key, shader);
  return shader;
}

enum class Preparation : uint32_t {
  Idle = RG_RENDERER_ID_SKIP_NONE,
  Queued = RG_RENDERER_ID_SKIP_VARIANT_QUEUED,
  Compiling = RG_RENDERER_ID_SKIP_VARIANT_COMPILING,
  UnsupportedPipeline = RG_RENDERER_ID_SKIP_VARIANT_PIPELINE_UNSUPPORTED,
  UnsupportedShader = RG_RENDERER_ID_SKIP_SHADER_UNSUPPORTED,
  CompilerMissing = RG_RENDERER_ID_SKIP_COMPILER_UNAVAILABLE,
  RewriteFailed = RG_RENDERER_ID_SKIP_SHADER_REWRITE_FAILED,
  PipelineFailed = RG_RENDERER_ID_SKIP_VARIANT_PIPELINE_FAILED,
  Failed = RG_RENDERER_ID_SKIP_PREPARATION_FAILED,
  Ready = RG_RENDERER_ID_SKIP_COUNT,
};

enum class Priority { Capture, Hair, Character, GBuffer };
enum class JobKind { Id, Replay, DepthOwner };
enum class ReplayPreparation { Idle, Queued, Compiling, Ready, Unsupported, Failed };

bool candidate(const D3D12_GRAPHICS_PIPELINE_STATE_DESC& d) noexcept {
  if (!d.pRootSignature || !d.VS.pShaderBytecode || !d.PS.pShaderBytecode ||
      !d.VS.BytecodeLength || !d.PS.BytecodeLength || d.VS.BytecodeLength > 262144 ||
      d.PS.BytecodeLength > 262144 || !d.InputLayout.pInputElementDescs ||
      !d.InputLayout.NumElements || d.InputLayout.NumElements > 32 ||
      !is_gbuffer_layout(d) || d.SampleDesc.Count != 1 ||
      d.SampleMask != UINT_MAX || !d.DepthStencilState.DepthEnable ||
      d.PrimitiveTopologyType != D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE ||
      d.GS.BytecodeLength || d.HS.BytecodeLength || d.DS.BytecodeLength ||
      d.StreamOutput.NumEntries || d.StreamOutput.NumStrides || d.BlendState.AlphaToCoverageEnable)
    return false;
  for (UINT i = 0; i < d.NumRenderTargets; ++i) {
    const auto& blend = d.BlendState.RenderTarget[d.BlendState.IndependentBlendEnable ? i : 0];
    if (blend.BlendEnable || blend.LogicOpEnable) return false;
  }
  for (UINT i = 0; i < d.InputLayout.NumElements; ++i)
    if (d.InputLayout.pInputElementDescs[i].InputSlot == LabelSlot ||
        !d.InputLayout.pInputElementDescs[i].SemanticName) return false;
  return true;
}

rg_renderer_id_pipeline_evidence pipeline_evidence(const D3D12_GRAPHICS_PIPELINE_STATE_DESC& desc,
                                                    uint64_t failures) noexcept {
  const auto& d = desc.DepthStencilState;
  const auto face = [](const D3D12_DEPTH_STENCILOP_DESC& f) -> rg_renderer_id_stencil_face {
    return {uint32_t(f.StencilFunc), uint32_t(f.StencilFailOp), uint32_t(f.StencilDepthFailOp), uint32_t(f.StencilPassOp)};
  };
  return {failures, desc.SampleDesc.Quality, desc.InputLayout.NumElements,
          uint32_t(d.StencilEnable != FALSE), d.StencilReadMask, d.StencilWriteMask,
          face(d.FrontFace), face(d.BackFace)};
}
} // namespace

struct Pipeline {
  D3D12_GRAPHICS_PIPELINE_STATE_DESC desc{};
  ComPtr<ID3D12Device> device;
  ComPtr<ID3D12RootSignature> root;
  std::shared_ptr<const ShaderSource> vertex, pixel;
  std::vector<std::string> names;
  std::vector<D3D12_INPUT_ELEMENT_DESC> layout;
  ComPtr<ID3D12PipelineState> variant;
  ComPtr<ID3D12PipelineState> depthOwnerVariant;
  native_id_shader::Pass pass = native_id_shader::Pass::None;
  uint64_t failedChecks = 0;
  std::atomic<Preparation> preparation{Preparation::Idle};
  std::atomic<Preparation> depthOwnerPreparation{Preparation::Idle};
  std::atomic<ReplayPreparation> replayAnalysis{ReplayPreparation::Idle};
  std::atomic<uint32_t> shaderFeatures{0};
  std::atomic<bool> materialReplayVerified{false};
  std::atomic<native_id_shader::MaterialClass> materialClass{native_id_shader::MaterialClass::None};
  std::atomic<uint32_t> materialRegisterMask{0};
  bool idEligible = false, depthReplay = false, blendMaterial = false, orphaned = false;
  bool depthOwnerEligible = false, depthOwnerOnly = false;
  std::atomic<bool> replayEligible{false};
  bool queuedForCapture = false;
  uint64_t lastRequestedFrame = 0;
  uint64_t depthOwnerLastRequestedFrame = 0;
  uint64_t createdFrame = 0, firstObservedFrame = 0, lastObservedFrame = 0;
  uint64_t requestFrame = 0, queuedMs = 0;
  std::atomic<uint64_t> compileStartedMs{0}, compileFinishedMs{0};
  uint32_t requestOrigin = 0, prewarmResult = 0, prewarmAttempts = 0;
  uint64_t lastPrewarmFrame = 0;
  uint32_t lastPrewarmOrigin = 0, creationEligible = 0, creationBacklogRecorded = 0;
  std::array<uint32_t,RG_ID_PREWARM_RESULT_COUNT> prewarmResults{};
  uint32_t queueDepthAtRequest = 0, evictions = 0, promotions = 0;
  uint64_t charge = 0;
  ~Pipeline() {
    if (variant) gpu_assets::retire(variant.Detach());
    if (depthOwnerVariant) gpu_assets::retire(depthOwnerVariant.Detach());
    source_bytes(depthOwnerOnly) -= charge;
  }
};

namespace {
std::mutex g_jobsMutex;
std::condition_variable g_jobsChanged;
struct Job {
  PipelinePtr pipeline;
  Priority priority;
  JobKind kind;
};
std::deque<Job> g_jobs;
struct DepthOwnerJob {
  PipelinePtr pipeline;
  bool capture = false;
};
std::deque<DepthOwnerJob> g_depthOwnerJobs;
std::thread g_worker;
bool g_stopping = false;
std::atomic<uint32_t> g_prewarmMode{0};
uint64_t g_prewarmFrame = 0;
unsigned g_hairRequests = 0, g_gbufferRequests = 0;
unsigned g_characterRequests = 0;
uint64_t g_depthOwnerPrewarmFrame = 0;
unsigned g_depthOwnerPrewarmRequests = 0;
std::deque<std::weak_ptr<Pipeline>> g_creationBacklogId,g_creationBacklogReplay;
uint64_t g_lastCreationService = UINT64_MAX;
bool g_creationReplayFirst = false;
// Observations and capture requests share the same bounded cache under the capture mutex.
std::array<PipelinePtr, PipelineLimit> g_activePipelines;
std::array<PipelinePtr, DepthOwnerPipelineLimit> g_depthOwnerPipelines;
PipelinePtr g_runningPipeline;
JobKind g_runningKind = JobKind::Id;

bool mode_allows(JobKind kind) noexcept {
  const auto modes = g_prewarmMode.load(std::memory_order_relaxed);
  return (modes & (kind == JobKind::Id ? RG_PREWARM_ID :
                    kind == JobKind::DepthOwner ? RG_PREWARM_DEPTH_OWNER : RG_PREWARM_REPLAY)) != 0;
}

bool needs_id(const PipelinePtr& p) noexcept {
  return p && !p->orphaned && p->idEligible && p->preparation.load(std::memory_order_acquire) == Preparation::Idle;
}

bool needs_replay(const PipelinePtr& p) noexcept {
  if (!p || p->orphaned || !p->replayEligible || p->replayAnalysis.load(std::memory_order_acquire) != ReplayPreparation::Idle)
    return false;
  const auto id = p->preparation.load(std::memory_order_acquire);
  return id != Preparation::Queued && id != Preparation::Compiling;
}

bool needs_depth_owner(const PipelinePtr& p) noexcept {
  return p && !p->orphaned && p->depthOwnerEligible &&
         p->depthOwnerPreparation.load(std::memory_order_acquire) == Preparation::Idle;
}

bool retire_variant(Pipeline& p) noexcept {
  if (!p.variant) return true;
  try { gpu_assets::retire(p.variant.Get()); p.variant.Detach(); return true; }
  catch (...) { return false; }
}
bool retire_depth_owner_variant(Pipeline& p) noexcept {
  if (!p.depthOwnerVariant) return true;
  try { gpu_assets::retire(p.depthOwnerVariant.Get()); p.depthOwnerVariant.Detach(); return true; }
  catch (...) { return false; }
}

Preparation preparation_result(native_id_shader::Status status, bool hasPipeline) noexcept {
  using native_id_shader::Status;
  switch (status) {
    case Status::Ok: return hasPipeline ? Preparation::Ready : Preparation::PipelineFailed;
    case Status::UnsupportedPipeline: return Preparation::UnsupportedPipeline;
    case Status::UnsupportedShader: return Preparation::UnsupportedShader;
    case Status::CompilerUnavailable: return Preparation::CompilerMissing;
    case Status::RewriteFailed: return Preparation::RewriteFailed;
    case Status::PipelineFailed: return Preparation::PipelineFailed;
  }
  return Preparation::Failed;
}

void prepare_loop() {
  for (;;) {
    PipelinePtr pipeline;
    JobKind kind;
    {
      std::unique_lock lock(g_jobsMutex);
      g_jobsChanged.wait(lock, [] { return g_stopping || !g_jobs.empty() || !g_depthOwnerJobs.empty(); });
      if (g_stopping) return;
      if (g_jobs.empty()) {
        // Optional depth-owner jobs never displace or count as legacy ID or replay jobs.
        auto job = std::move(g_depthOwnerJobs.front());
        g_depthOwnerJobs.pop_front();
        pipeline = std::move(job.pipeline);
        kind = JobKind::DepthOwner;
        if (pipeline->orphaned || (!job.capture && !mode_allows(kind))) {
          pipeline->depthOwnerPreparation.store(Preparation::Idle, std::memory_order_release);
          continue;
        }
        pipeline->depthOwnerPreparation.store(Preparation::Compiling, std::memory_order_release);
      } else {
        pipeline = std::move(g_jobs.front().pipeline);
        kind = g_jobs.front().kind;
        const auto priority = g_jobs.front().priority;
        g_jobs.pop_front();
        if (pipeline->orphaned || (priority != Priority::Capture && !mode_allows(kind))) {
          if (kind == JobKind::Id) pipeline->preparation.store(Preparation::Idle,std::memory_order_release);
          else pipeline->replayAnalysis.store(ReplayPreparation::Idle,std::memory_order_release);
          continue;
        }
        g_runningPipeline = pipeline;
        g_runningKind = kind;
        if (kind == JobKind::Id) {
          pipeline->compileStartedMs.store(GetTickCount64(), std::memory_order_relaxed);
          pipeline->preparation.store(Preparation::Compiling, std::memory_order_release);
        } else pipeline->replayAnalysis.store(ReplayPreparation::Compiling,std::memory_order_release);
      }
    }
    bool replaySafe = false;
    bool materialReplaySafe=false;
    uint32_t shaderFeatures = 0;
    native_id_shader::MaterialClass materialClass=native_id_shader::MaterialClass::None;
    uint32_t materialRegisterMask=0;
    ComPtr<ID3D12PipelineState> variant;
    native_id_shader::Pass pass = native_id_shader::Pass::None;
    uint64_t failedChecks = 0;
    auto status = native_id_shader::Status::RewriteFailed;
    try {
      if (kind == JobKind::Id)
        status = native_id_shader::prepare(pipeline->desc, LabelSlot,pipeline->device.Get(),variant,pass,
                                           failedChecks,&replaySafe,&shaderFeatures,&materialReplaySafe);
      else if (kind == JobKind::DepthOwner)
        status = native_id_shader::prepare_depth_owner(pipeline->desc, LabelSlot, pipeline->device.Get(), variant,
                                                       failedChecks, &shaderFeatures);
      else if (pipeline->blendMaterial) status = native_id_shader::inspect_blended_material(pipeline->desc,shaderFeatures,&materialClass,&materialRegisterMask);
      else if (pipeline->depthReplay) status = native_id_shader::inspect_depth_replay(pipeline->desc,shaderFeatures);
      else status = native_id_shader::inspect_opaque_replay(pipeline->desc,shaderFeatures);
    } catch (...) { status = native_id_shader::Status::RewriteFailed; }
    {
      std::lock_guard lock(g_jobsMutex);
      if (kind == JobKind::DepthOwner) {
        pipeline->depthOwnerVariant = std::move(variant);
        if (pipeline->orphaned) {
          const bool retired = retire_depth_owner_variant(*pipeline);
          pipeline->depthOwnerPreparation.store(retired ? Preparation::Idle : Preparation::Ready, std::memory_order_release);
        } else pipeline->depthOwnerPreparation.store(preparation_result(status,pipeline->depthOwnerVariant != nullptr),std::memory_order_release);
      } else if (kind == JobKind::Id) {
        pipeline->variant=std::move(variant);
        pipeline->pass=pass;
        pipeline->failedChecks=failedChecks;
        pipeline->compileFinishedMs.store(GetTickCount64(),std::memory_order_relaxed);
        if (pipeline->orphaned) {
          // A compiling slot remains pinned until publication. Its result has
          // never been bound; retirement is deferred just like a ready variant.
          const bool retired=retire_variant(*pipeline);
          pipeline->preparation.store(retired ? Preparation::Idle : Preparation::Ready,std::memory_order_release);
        } else {
          pipeline->shaderFeatures.fetch_or(shaderFeatures,std::memory_order_relaxed);
          if (status==native_id_shader::Status::Ok && pipeline->variant && materialReplaySafe)
            pipeline->materialReplayVerified.store(true,std::memory_order_release);
          if (pipeline->replayEligible && replaySafe && !pipeline->blendMaterial)
            pipeline->replayAnalysis.store(ReplayPreparation::Ready,std::memory_order_release);
          // A failure in the ID-specific rewrite does not reject the original
          // shader for replay. An independent inspect-only job may still run.
          pipeline->preparation.store(preparation_result(status,pipeline->variant != nullptr),std::memory_order_release);
        }
      } else if (pipeline->orphaned) {
        pipeline->replayAnalysis.store(ReplayPreparation::Idle,std::memory_order_release);
      } else {
        pipeline->shaderFeatures.fetch_or(shaderFeatures,std::memory_order_relaxed);
        pipeline->materialClass.store(materialClass,std::memory_order_relaxed);
        pipeline->materialRegisterMask.store(materialRegisterMask,std::memory_order_relaxed);
        using native_id_shader::Status;
        const auto result = status == Status::Ok ? ReplayPreparation::Ready :
            status == Status::UnsupportedPipeline || status == Status::UnsupportedShader ? ReplayPreparation::Unsupported : ReplayPreparation::Failed;
        pipeline->replayAnalysis.store(result,std::memory_order_release);
      }
      g_runningPipeline.reset();
    }
  }
}

size_t reusable_slot(const PipelinePtr& pipeline,uint64_t completedFence, uint64_t now, Priority priority) {
  const bool forCapture = priority == Priority::Capture;
  const size_t slotLimit = priority == Priority::GBuffer ? GBufferPrewarmSlots :
                           priority == Priority::Character ? CharacterPrewarmSlots : g_activePipelines.size();
  for (size_t i = 0; i < slotLimit; ++i)
    if (g_activePipelines[i] == pipeline) return i;
  for (size_t i = 0; i < slotLimit; ++i)
    if (!g_activePipelines[i]) return i;
  size_t oldest = g_activePipelines.size();
  for (size_t i = 0; i < slotLimit; ++i) {
    const auto& item = g_activePipelines[i];
    const auto state = item->preparation.load(std::memory_order_acquire);
    if (state == Preparation::Queued || state == Preparation::Compiling) continue;
    if (item->orphaned) return i;
    // Keep negative results on their source, without using a variant slot.
    if (state != Preparation::Ready) return i;
    if (item->lastRequestedFrame && item->lastRequestedFrame >= completedFence) continue;
    // Reserve room for new character/hair variants only by evicting cold,
    // fence-safe entries. Ordinary GBuffer speculation cannot evict ready PSOs.
    const auto recent = (std::max)({item->lastObservedFrame,item->requestFrame,item->lastRequestedFrame});
    if (!forCapture && (priority == Priority::GBuffer || now <= recent || now - recent < PrewarmColdFrames)) continue;
    if (oldest == g_activePipelines.size() ||
        item->lastRequestedFrame < g_activePipelines[oldest]->lastRequestedFrame)
      oldest = i;
  }
  return oldest;
}

uint32_t queue_locked(const PipelinePtr& pipeline, uint64_t completedFence, uint64_t now, Priority priority, JobKind kind) {
  if (g_stopping) return RG_RENDERER_ID_SKIP_PREPARATION_FAILED;
  if (kind == JobKind::Id ? !needs_id(pipeline) : !needs_replay(pipeline)) return RG_RENDERER_ID_SKIP_PREPARATION_FAILED;
  const bool forCapture = priority == Priority::Capture;
  const auto queueLimit = forCapture ? QueueLimit : priority == Priority::Hair ? HairQueueLimit :
      priority == Priority::Character ? CharacterQueueLimit : GBufferQueueLimit;
  // An ID request can replace an inspect-only job that has not started yet.
  // A running inspection simply finishes before the single worker starts ID.
  const bool replaceReplay = kind == JobKind::Id && pipeline->replayAnalysis.load(std::memory_order_acquire) == ReplayPreparation::Queued;
  if (replaceReplay && !forCapture && std::any_of(g_jobs.begin(),g_jobs.end(),[&](const Job& job) {
      return job.pipeline==pipeline && job.kind==JobKind::Replay && job.priority==Priority::Capture;
    })) return RG_RENDERER_ID_SKIP_VARIANT_QUEUE_LIMIT;
  if (g_jobs.size() - size_t(replaceReplay) >= queueLimit) return RG_RENDERER_ID_SKIP_VARIANT_QUEUE_LIMIT;
  const auto slot = kind == JobKind::Id ? reusable_slot(pipeline,completedFence, now, priority) : g_activePipelines.size();
  if (kind == JobKind::Id && slot == g_activePipelines.size()) return RG_RENDERER_ID_SKIP_PIPELINE_CACHE_LIMIT;
  try {
    if (!g_worker.joinable()) g_worker = std::thread(prepare_loop);
    const auto position = std::find_if(g_jobs.begin(), g_jobs.end(),
                                       [priority](const Job& job) { return job.priority > priority; });
    const auto job = g_jobs.insert(position, Job{pipeline, priority,kind});
    if (kind == JobKind::Id) {
      auto& previous = g_activePipelines[slot];
      if (previous && previous != pipeline) {
        if (previous->variant) {
          if (!retire_variant(*previous)) {
            g_jobs.erase(job);
            return RG_RENDERER_ID_SKIP_PIPELINE_CACHE_LIMIT;
          }
          ++previous->evictions;
          previous->preparation.store(Preparation::Idle,std::memory_order_release);
        }
      }
      // An idle/cancelled request can already occupy another slot.
      for (size_t i=0;i<g_activePipelines.size();++i)
        if (i!=slot && g_activePipelines[i]==pipeline) g_activePipelines[i].reset();
      previous = pipeline;
      if (replaceReplay) {
        const auto old=std::find_if(g_jobs.begin(),g_jobs.end(),[&](const Job& queued){
          return queued.pipeline==pipeline && queued.kind==JobKind::Replay;
        });
        if (old!=g_jobs.end()) g_jobs.erase(old);
        pipeline->replayAnalysis.store(ReplayPreparation::Idle,std::memory_order_release);
      }
      pipeline->queuedForCapture = forCapture;
      pipeline->requestOrigin = forCapture ? RG_ID_REQUEST_CAPTURE : priority == Priority::Hair ? RG_ID_REQUEST_HAIR :
          priority == Priority::Character ? RG_ID_REQUEST_CREATION : RG_ID_REQUEST_GBUFFER;
      pipeline->requestFrame = now;
      pipeline->queuedMs = GetTickCount64();
      pipeline->compileStartedMs.store(0,std::memory_order_relaxed);
      pipeline->compileFinishedMs.store(0,std::memory_order_relaxed);
      pipeline->queueDepthAtRequest = uint32_t(g_jobs.size());
      pipeline->preparation.store(Preparation::Queued,std::memory_order_release);
    } else {
      pipeline->replayAnalysis.store(ReplayPreparation::Queued,std::memory_order_release);
    }
    g_jobsChanged.notify_one();
    return RG_RENDERER_ID_SKIP_VARIANT_QUEUED;
  } catch (...) {
    // A speculative allocation/worker failure is not shader evidence.
    return RG_RENDERER_ID_SKIP_VARIANT_QUEUE_LIMIT;
  }
}

uint32_t queue(const PipelinePtr& pipeline, uint64_t completedFence) {
  std::lock_guard lock(g_jobsMutex);
  return queue_locked(pipeline, completedFence, pipeline->lastRequestedFrame, Priority::Capture,JobKind::Id);
}

uint32_t queue_depth_owner_locked(const PipelinePtr& pipeline, uint64_t completedFence, uint64_t now, bool capture) {
  if (g_stopping || !needs_depth_owner(pipeline)) return RG_RENDERER_ID_SKIP_PREPARATION_FAILED;
  if (!capture && g_depthOwnerJobs.size() >= DepthOwnerPrewarmQueueLimit)
    return RG_RENDERER_ID_SKIP_VARIANT_QUEUE_LIMIT;
  if (g_depthOwnerJobs.size() >= DepthOwnerQueueLimit) {
    // Capture requests may replace queued warmup work, never running work.
    if (!capture || g_depthOwnerJobs.back().capture) return RG_RENDERER_ID_SKIP_VARIANT_QUEUE_LIMIT;
    const auto cancelled = std::move(g_depthOwnerJobs.back().pipeline);
    g_depthOwnerJobs.pop_back();
    cancelled->depthOwnerPreparation.store(Preparation::Idle, std::memory_order_release);
    for (auto& slot : g_depthOwnerPipelines) if (slot == cancelled) slot.reset();
  }
  // Never evict a ready variant that might still be referenced by a draw.
  PipelinePtr* selected = nullptr;
  for (auto& slot : g_depthOwnerPipelines)
    if (slot == pipeline) { selected = &slot; break; }
  if (!selected) for (auto& slot : g_depthOwnerPipelines)
    if (!slot) { selected = &slot; break; }
  if (!selected) {
    for (auto& slot : g_depthOwnerPipelines) {
      const auto state = slot->depthOwnerPreparation.load(std::memory_order_acquire);
      if (state == Preparation::Queued || state == Preparation::Compiling) continue;
      if (!slot->depthOwnerVariant) { selected = &slot; break; }
      if (slot->depthOwnerLastRequestedFrame && slot->depthOwnerLastRequestedFrame >= completedFence) continue;
      if (!capture) {
        const auto recent = (std::max)(slot->lastObservedFrame, slot->depthOwnerLastRequestedFrame);
        if (now <= recent || now - recent < PrewarmColdFrames) continue;
      }
      if (!selected || (std::max)(slot->lastObservedFrame,slot->depthOwnerLastRequestedFrame) <
                       (std::max)((*selected)->lastObservedFrame,(*selected)->depthOwnerLastRequestedFrame))
        selected = &slot;
    }
  }
  if (!selected) return RG_RENDERER_ID_SKIP_PIPELINE_CACHE_LIMIT;
  try {
    if (!g_worker.joinable()) g_worker = std::thread(prepare_loop);
    const auto firstWarmup = capture ? std::find_if(g_depthOwnerJobs.begin(), g_depthOwnerJobs.end(),
        [](const DepthOwnerJob& job) { return !job.capture; }) : g_depthOwnerJobs.end();
    const auto job = g_depthOwnerJobs.insert(firstWarmup, DepthOwnerJob{pipeline, capture});
    if (*selected && *selected != pipeline && !retire_depth_owner_variant(**selected)) {
      g_depthOwnerJobs.erase(job);
      return RG_RENDERER_ID_SKIP_PIPELINE_CACHE_LIMIT;
    }
    if (*selected && *selected != pipeline && (*selected)->depthOwnerPreparation.load() == Preparation::Ready)
      (*selected)->depthOwnerPreparation.store(Preparation::Idle, std::memory_order_release);
    *selected = pipeline;
    pipeline->depthOwnerPreparation.store(Preparation::Queued, std::memory_order_release);
    g_jobsChanged.notify_one();
    return RG_RENDERER_ID_SKIP_VARIANT_QUEUED;
  } catch (...) {
    return RG_RENDERER_ID_SKIP_VARIANT_QUEUE_LIMIT;
  }
}

uint32_t queue_depth_owner(const PipelinePtr& pipeline, uint64_t completedFence) {
  std::lock_guard lock(g_jobsMutex);
  return queue_depth_owner_locked(pipeline, completedFence, pipeline->depthOwnerLastRequestedFrame, true);
}

void promote_depth_owner(const PipelinePtr& pipeline) {
  std::lock_guard lock(g_jobsMutex);
  const auto pending = std::find_if(g_depthOwnerJobs.begin(),g_depthOwnerJobs.end(),
      [&](const DepthOwnerJob& job) { return job.pipeline == pipeline; });
  if (pending == g_depthOwnerJobs.end() || pending->capture) return;
  const auto firstWarmup = std::find_if(g_depthOwnerJobs.begin(),pending,
      [](const DepthOwnerJob& job) { return !job.capture; });
  pending->capture = true;
  std::rotate(firstWarmup,pending,std::next(pending));
}

void promote(const PipelinePtr& pipeline, JobKind kind = JobKind::Id) {
  std::lock_guard lock(g_jobsMutex);
  if (kind == JobKind::Id) pipeline->queuedForCapture = true;
  const auto position = std::find_if(g_jobs.begin(), g_jobs.end(),
                                     [&](const Job& job) { return job.pipeline == pipeline && job.kind==kind; });
  if (position == g_jobs.end() || position->priority==Priority::Capture) return;
  if (kind==JobKind::Id) ++pipeline->promotions;
  const auto firstWarmup = std::find_if(g_jobs.begin(), position,
                                       [](const Job& job) { return job.priority != Priority::Capture; });
  position->priority = Priority::Capture;
  std::rotate(firstWarmup, position, std::next(position));
}

struct Resources {
  ComPtr<ID3D12Resource> target, upload, readback;
  ComPtr<ID3D12DescriptorHeap> heap, depthViews;
  ComPtr<ID3D12Device> device;
  D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
  D3D12_RESOURCE_STATES initialState = D3D12_RESOURCE_STATE_RENDER_TARGET;
  uint8_t* mapped = nullptr;
  uint64_t markerOffset = 0;
  UINT colorStride = 0, depthStride = 0;
};
struct DepthOwnerFrame {
  Resources resources;
  rg_renderer_id_depth_owner_observation info{};
  ComPtr<ID3D12Resource> sceneDepth;
  uint32_t used = 0;
  UINT targetBindings = 0;
  bool requested = false, allocated = false, cleared = false, sealed = false;
  bool graphRejected = false, sourceConflict = false, sourceRejected = false, multipleDsv = false, resourceLimit = false;
};
struct Frame {
  Resources resources;
  DepthOwnerFrame depthOwner;
  rg_renderer_id_mask_info info{};
  rg_renderer_id_depth_proof depthProof{};
  ComPtr<ID3D12Resource> sceneDepth;
  bool depthSourceConflict = false;
  uint32_t depthSourceRejection = 0;
  std::unordered_map<const void*, uint32_t> labels;
  size_t labelCharge = 0;
  uint32_t used = 0;
  UINT targetBindings = 0;
  uint64_t completedFenceAtArm = 0;
  bool pipelineCacheFull = false;
  bool backgroundTags = false, crowdTags = false, ownerRawVerified = false;
  bool cleared = false, sealed = false, reusable = false;
  bool pending = false, compilerMissing = false, unsupported = false;
};
Frame g_capture;
Resources g_reusable;
std::atomic<uint64_t> g_frame = 0;
std::atomic<bool> g_depthOwnerEnabled = false;
thread_local ExpectedDraw t_draw;

struct VariantTable {
  // Slots hold one-based row indices. Keep the table below 50% occupancy.
  std::array<uint16_t, 2 * RG_RENDERER_ID_VARIANT_CAPACITY> slots{};
  std::array<rg_renderer_id_skip_variant_v4, RG_RENDERER_ID_VARIANT_CAPACITY> rows;
  std::array<uint16_t, 2 * RG_RENDERER_ID_VARIANT_CAPACITY> preparationSlots{};
  std::array<rg_renderer_id_preparation_row_v2, RG_RENDERER_ID_VARIANT_CAPACITY> preparationRows;
  std::array<rg_renderer_id_transparent_row_v2, RG_RENDERER_ID_TRANSPARENT_CAPACITY> transparentRows;
};
static_assert(RG_RENDERER_ID_VARIANT_CAPACITY < UINT16_MAX);
rg_renderer_id_diagnostic_info g_diagnostics{};
rg_renderer_id_binding_diagnostics g_bindingDiagnostics{};
rg_renderer_id_preparation_info g_preparationInfo{};
rg_renderer_id_transparent_info_v2 g_transparentInfo{};
rg_renderer_id_scheduler_info g_schedulerInfo{};
std::unique_ptr<VariantTable> g_variants;

void reset_diagnostics(uint64_t wanted) noexcept {
  g_diagnostics = {sizeof(g_diagnostics), RG_RENDERER_ID_DIAGNOSTIC_VERSION, 0, 0, wanted};
  g_bindingDiagnostics = {sizeof(g_bindingDiagnostics), RG_RENDERER_ID_BINDING_DIAGNOSTIC_VERSION, wanted};
  g_preparationInfo = {sizeof(g_preparationInfo),RG_RENDERER_ID_PREPARATION_VERSION,0,0,wanted};
  g_transparentInfo = {{sizeof(rg_renderer_id_transparent_info),RG_RENDERER_ID_TRANSPARENT_VERSION,0,0,wanted},
                        RG_ID_TRANSPARENT_GRAPH_UNAVAILABLE};
  g_bindingDiagnostics.at_arm = renderer_id_probe::descriptor_stats();
  constexpr std::array<uint64_t,RG_RENDERER_ID_LIMIT_COUNT> limits{
    PipelineLimit, SourceBudget, QueueLimit, TargetBindingLimit, DrawInstanceLimit, UploadBytes,
    ResourceBudget, RG_RENDERER_ID_VARIANT_CAPACITY, RG_SKINNING_CPU_BUDGET_BYTES,
  };
  std::copy(limits.begin(),limits.end(),g_diagnostics.limits);
  if (g_variants) { g_variants->slots.fill(0); g_variants->preparationSlots.fill(0); }
}

rg_renderer_id_preparation_row* record_preparation(const Pipeline& p, const VariantIdentity& identity,
                                                    Preparation observed) noexcept {
  if (!g_variants || !identity.pipelineId) { ++g_preparationInfo.unlisted_stage_draws; return nullptr; }
  size_t slot = identity.pipelineId % g_variants->preparationSlots.size();
  for (;;) {
    auto& index = g_variants->preparationSlots[slot];
    if (!index) {
      if (g_preparationInfo.row_count == g_variants->preparationRows.size()) {
        ++g_preparationInfo.unlisted_stage_draws;
        return nullptr;
      }
      index = uint16_t(++g_preparationInfo.row_count);
      auto& entry = g_variants->preparationRows[index-1];
      entry = {};
      auto& row = entry.legacy;
      entry.write_masks_known=identity.writeMasksKnown;
      std::copy(identity.writeMasks.begin(),identity.writeMasks.end(),entry.write_masks);
      row.pipeline_id = identity.pipelineId;
      row.created_frame = p.createdFrame;
      row.first_observed_frame = p.firstObservedFrame;
      row.first_state = uint32_t(observed);
      row.shader_mask = identity.shaderMask;
      std::copy(identity.vs.begin(),identity.vs.end(),row.vs_hash);
      std::copy(identity.ps.begin(),identity.ps.end(),row.ps_hash);
    }
    auto& row = g_variants->preparationRows[index-1].legacy;
    if (row.pipeline_id == identity.pipelineId) {
      row.last_observed_frame = p.lastObservedFrame;
      row.last_state = uint32_t(observed);
      row.shader_features = p.shaderFeatures.load(std::memory_order_relaxed);
      row.request_frame = p.requestFrame;
      row.request_origin = p.requestOrigin;
      row.prewarm_result = p.prewarmResult;
      row.prewarm_attempts = p.prewarmAttempts;
      row.last_prewarm_frame = p.lastPrewarmFrame;
      row.last_prewarm_origin = p.lastPrewarmOrigin;
      row.creation_eligible = p.creationEligible;
      row.creation_backlog_recorded = p.creationBacklogRecorded;
      std::copy(p.prewarmResults.begin(),p.prewarmResults.end(),row.prewarm_results);
      row.queue_depth_at_request = p.queueDepthAtRequest;
      row.queued_ms = p.queuedMs;
      row.compile_started_ms = observed == Preparation::Idle || observed == Preparation::Queued ? 0 :
          p.compileStartedMs.load(std::memory_order_relaxed);
      row.compile_finished_ms = observed == Preparation::Idle || observed == Preparation::Queued || observed == Preparation::Compiling ? 0 :
          p.compileFinishedMs.load(std::memory_order_relaxed);
      row.evictions = p.evictions;
      row.promotions = p.promotions;
      ++row.stage_draws;
      if (observed == Preparation::Ready) ++row.ready_draws;
      return &row;
    }
    slot = (slot+1)%g_variants->preparationSlots.size();
  }
}

void note_limit(uint32_t limit) noexcept {
  ++g_diagnostics.limit_hits[limit];
  if (limit < RG_RENDERER_ID_LIMIT_VARIANT_RECORDS)
    g_capture.info.flags |= RG_RENDERER_ID_CAPACITY_LIMIT;
}

void record_skip(uint32_t reason, const VariantIdentity& variant,
                 const instance_owners::InstanceLabelCounts& counts, bool countUnavailable,
                 uint32_t bindingChecks,uint32_t limits) noexcept {
  const uint32_t owners = (counts.npc ? RG_RENDERER_ID_OWNER_NPC : 0) |
                          (counts.background ? RG_RENDERER_ID_OWNER_BACKGROUND : 0) |
                          (counts.unknown || (!counts.npc && !counts.background) ? RG_RENDERER_ID_OWNER_UNKNOWN : 0);
  ++g_diagnostics.skips[reason][owners];
  if (g_schedulerInfo.frame == g_capture.info.frame && g_schedulerInfo.frame) {
    if (reason==RG_RENDERER_ID_SKIP_PIPELINE_CACHE_LIMIT && (limits&(1u<<RG_RENDERER_ID_LIMIT_PIPELINE_BYTES)))
      ++g_schedulerInfo.id_source_limit[owners];
    else if (reason==RG_RENDERER_ID_SKIP_VARIANT_QUEUED || reason==RG_RENDERER_ID_SKIP_VARIANT_COMPILING ||
             reason==RG_RENDERER_ID_SKIP_VARIANT_QUEUE_LIMIT || reason==RG_RENDERER_ID_SKIP_PIPELINE_CACHE_LIMIT)
      ++g_schedulerInfo.id_waiting[owners];
  }
  for (uint32_t check = 0; bindingChecks; ++check, bindingChecks >>= 1)
    if (bindingChecks & 1u) ++g_bindingDiagnostics.skips[check][owners];
  if (!g_variants) {
    ++g_diagnostics.unlisted_draws;
    return;
  }
  uint64_t hash = variant.pipelineId;
  const auto mix = [&hash](uint32_t value) { hash = (hash ^ value) * 1099511628211ull; };
  mix(reason);
  mix(owners);
  mix(variant.shaderMask);
  mix(uint32_t(variant.pipeline.failed_checks));
  mix(uint32_t(variant.pipeline.failed_checks >> 32));
  mix(variant.writeMasksKnown);
  for (const auto mask:variant.writeMasks) mix(mask);
  for (const auto value : variant.vs) mix(value);
  for (const auto value : variant.ps) mix(value);
  size_t slot = hash % g_variants->slots.size();
  for (;;) {
    auto& index = g_variants->slots[slot];
    if (!index) {
      if (g_diagnostics.variant_count == g_variants->rows.size()) {
        ++g_diagnostics.unlisted_draws;
        note_limit(RG_RENDERER_ID_LIMIT_VARIANT_RECORDS);
        return;
      }
      auto& entry = g_variants->rows[g_diagnostics.variant_count++];
      auto& row = entry.legacy.variant;
      index = static_cast<uint16_t>(g_diagnostics.variant_count);
      row = {variant.pipelineId,counts.npc,counts.background,counts.unknown,
             reason,owners,variant.shaderMask,1,uint32_t(countUnavailable)};
      std::copy(variant.vs.begin(),variant.vs.end(),row.vs_hash);
      std::copy(variant.ps.begin(),variant.ps.end(),row.ps_hash);
      entry.legacy.pipeline = variant.pipeline;
      entry.write_masks_known=variant.writeMasksKnown;
      std::copy(variant.writeMasks.begin(),variant.writeMasks.end(),entry.write_masks);
      return;
    }
    auto& entry = g_variants->rows[index-1];
    auto& row = entry.legacy.variant;
    if (row.pipeline_id == variant.pipelineId && row.reason == reason && row.owner_mask == owners &&
        row.shader_mask == variant.shaderMask && entry.legacy.pipeline.failed_checks == variant.pipeline.failed_checks &&
        entry.write_masks_known==variant.writeMasksKnown && std::equal(variant.writeMasks.begin(),variant.writeMasks.end(),entry.write_masks) &&
        std::equal(variant.vs.begin(),variant.vs.end(),row.vs_hash) &&
        std::equal(variant.ps.begin(),variant.ps.end(),row.ps_hash)) {
      ++row.draws;
      row.npc_instances += counts.npc;
      row.background_instances += counts.background;
      row.unknown_instances += counts.unknown;
      row.uncounted_instance_draws += uint32_t(countUnavailable);
      return;
    }
    slot = (slot+1) % g_variants->slots.size();
  }
}

D3D12_RESOURCE_DESC buffer(uint64_t bytes) {
  D3D12_RESOURCE_DESC d{};
  d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
  d.Width = bytes;
  d.Height = 1;
  d.DepthOrArraySize = d.MipLevels = 1;
  d.SampleDesc.Count = 1;
  d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
  return d;
}
bool resource(ID3D12Device* device, const D3D12_RESOURCE_DESC& d, D3D12_HEAP_TYPE type,
              D3D12_RESOURCE_STATES state, ComPtr<ID3D12Resource>& out, const D3D12_CLEAR_VALUE* clear = nullptr) {
  D3D12_HEAP_PROPERTIES heap{};
  heap.Type = type;
  heap.CreationNodeMask = heap.VisibleNodeMask = 1;
  return SUCCEEDED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &d, state, clear,
                                                    IID_PPV_ARGS(&out)));
}

bool allocate(ID3D12Device* device, UINT width, UINT height, Resources& r, bool* depthOwnerLimit = nullptr) {
  D3D12_RESOURCE_DESC d{};
  d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
  d.Width = width;
  d.Height = height;
  d.DepthOrArraySize = d.MipLevels = 1;
  d.Format = DXGI_FORMAT_R32G32_UINT;
  d.SampleDesc.Count = 1;
  d.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
  D3D12_FEATURE_DATA_FORMAT_SUPPORT format{d.Format};
  if (FAILED(device->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &format, sizeof(format))) ||
      !(format.Support1 & D3D12_FORMAT_SUPPORT1_RENDER_TARGET)) return false;

  UINT rows = 0;
  uint64_t rowBytes = 0, bytes = 0;
  device->GetCopyableFootprints(&d, 0, 1, 0, &r.footprint, &rows, &rowBytes, &bytes);
  if (!bytes || bytes == UINT64_MAX || rows != height || rowBytes != uint64_t(width) * sizeof(rg_renderer_id_fragment))
    return false;
  const auto budget = depthOwnerLimit ? DepthOwnerResourceBudget : ResourceBudget;
  const auto report_limit = [&]() {
    if (depthOwnerLimit) *depthOwnerLimit = true;
    else note_limit(RG_RENDERER_ID_LIMIT_RESOURCE_BYTES);
  };
  if (bytes > budget) {
    report_limit();
    return false;
  }
  r.markerOffset = (bytes + 15) & ~uint64_t(15);
  const auto up = buffer(UploadBytes + 2 * sizeof(Marker));
  const auto down = buffer(r.markerOffset + 2 * sizeof(Marker));
  uint64_t charge = 2 * D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;
  const std::array<const D3D12_RESOURCE_DESC*, 3> allocations{&d, &up, &down};
  for (const auto* desc : allocations) {
    const auto size = device->GetResourceAllocationInfo(0, 1, desc).SizeInBytes;
    if (size == UINT64_MAX) return false;
    if (size > budget - charge) {
      report_limit();
      return false;
    }
    charge += size;
  }
  D3D12_DESCRIPTOR_HEAP_DESC heap{D3D12_DESCRIPTOR_HEAP_TYPE_RTV, depthOwnerLimit ? 1u : 1 + 4 * TargetBindingLimit,
                                 D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
  const D3D12_DESCRIPTOR_HEAP_DESC depthViews{D3D12_DESCRIPTOR_HEAP_TYPE_DSV, TargetBindingLimit,
                                            D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
  const D3D12_CLEAR_VALUE clear{d.Format,{0.0f,float(RG_RENDERER_ID_CLEAR_DEPTH_BITS),0.0f,0.0f}};
  if (!resource(device, d, D3D12_HEAP_TYPE_DEFAULT, r.initialState, r.target,&clear) ||
      !resource(device, up, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ, r.upload) ||
      !resource(device, down, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST, r.readback) ||
      FAILED(device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&r.heap))) ||
      FAILED(device->CreateDescriptorHeap(&depthViews, IID_PPV_ARGS(&r.depthViews)))) return false;
  device->CreateRenderTargetView(r.target.Get(), nullptr, r.heap->GetCPUDescriptorHandleForHeapStart());
  D3D12_RANGE noRead{};
  void* mapped = nullptr;
  if (FAILED(r.upload->Map(0, &noRead, &mapped)) || !mapped) return false;
  r.mapped = static_cast<uint8_t*>(mapped);
  r.device = device;
  r.colorStride = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
  r.depthStride = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_DSV);
  return true;
}

void retire(Resources& r) {
  if (r.mapped) r.upload->Unmap(0, nullptr);
  if (r.target) gpu_assets::retire(r.target.Detach());
  if (r.upload) gpu_assets::retire(r.upload.Detach());
  if (r.readback) gpu_assets::retire(r.readback.Detach());
  if (r.heap) gpu_assets::retire(r.heap.Detach());
  if (r.depthViews) gpu_assets::retire(r.depthViews.Detach());
  r = {};
}

Marker marker(const rg_renderer_id_mask_info& info, bool seal) noexcept {
  return {MarkerTag + uint64_t(seal), info.frame, info.width, info.height};
}

Marker depth_owner_marker(const rg_renderer_id_depth_owner_observation& info, bool seal) noexcept {
  return {DepthOwnerMarkerTag + uint64_t(seal), info.frame, info.width, info.height};
}

void transition(ID3D12GraphicsCommandList* l, ID3D12Resource* target,
                D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) noexcept {
  if (before == after) return;
  D3D12_RESOURCE_BARRIER barrier{};
  barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
  barrier.Transition = {target, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, before, after};
  l->ResourceBarrier(1, &barrier);
}

uint32_t lookup(const void* entity, void*) noexcept {
  const auto found = g_capture.labels.find(entity);
  if (found != g_capture.labels.end()) return found->second;
  return instance_mask::classify_entity_kind(entity)==RG_ENTITY_KIND_NON_NPC ? 0u : Unknown;
}
uint32_t lookup_owner_tag(const rg_instance_owner& owner, void*) noexcept {
  const auto found = g_capture.labels.find(owner.entity);
  if (found != g_capture.labels.end()) return found->second;
  const auto tag=instance_mask::background_owner_tag(owner);
  if (!is_background_tag(tag)) return tag;
  return (is_crowd_tag(tag) ? g_capture.crowdTags : g_capture.backgroundTags) ? tag : 0u;
}
} // namespace

PipelinePtr remember(const D3D12_GRAPHICS_PIPELINE_STATE_DESC& source, ID3D12Device* device,
                     uint32_t& limits, bool depthReplay, bool blendMaterial) noexcept {
  limits = 0;
  const bool idEligible = candidate(source);
  const bool depthOwnerEligible = native_id_shader::depth_owner_candidate(source);
  const bool legacyEligible = idEligible || native_id_shader::opaque_replay_candidate(source) || depthReplay || blendMaterial;
  const bool depthOwnerOnly = depthOwnerEligible && !legacyEligible;
  const bool absentPixel = depthReplay && !source.PS.BytecodeLength && !idEligible && !blendMaterial &&
      native_id_shader::depth_replay_candidate(source);
  if (!device || (!legacyEligible && !depthOwnerEligible) || !source.pRootSignature ||
      !source.VS.pShaderBytecode || !source.VS.BytecodeLength ||
      (!absentPixel && (!source.PS.pShaderBytecode || !source.PS.BytecodeLength)) ||
      source.VS.BytecodeLength>262144 || source.PS.BytecodeLength>262144 || !source.InputLayout.pInputElementDescs ||
      !source.InputLayout.NumElements || source.InputLayout.NumElements>32) return {};
  const uint64_t bytes = sizeof(Pipeline) +
      uint64_t(source.InputLayout.NumElements) * (sizeof(D3D12_INPUT_ELEMENT_DESC) + sizeof(std::string) + 128);
  // Newly retained diagnostic-only pipelines must never consume the source
  // budget or set the limits used by existing ID/replay capture requests.
  uint32_t optionalLimits = 0;
  auto& sourceLimits = depthOwnerOnly ? optionalLimits : limits;
  if (!source_room(bytes, depthOwnerOnly)) {
    sourceLimits |= 1u << RG_RENDERER_ID_LIMIT_PIPELINE_BYTES;
    return {};
  }
  try {
    auto p = std::make_shared<Pipeline>();
    p->idEligible = idEligible;
    p->depthOwnerEligible = depthOwnerEligible;
    p->depthOwnerOnly = depthOwnerOnly;
    p->depthReplay = depthReplay;
    p->blendMaterial = blendMaterial;
    p->charge = bytes;
    source_bytes(depthOwnerOnly) += bytes;
    p->desc = source;
    p->device = device;
    p->root = source.pRootSignature;
    p->desc.CachedPSO = {};
    p->desc.GS = p->desc.HS = p->desc.DS = {};
    p->desc.StreamOutput = {};
    p->layout.assign(source.InputLayout.pInputElementDescs,
                     source.InputLayout.pInputElementDescs + source.InputLayout.NumElements);
    p->names.reserve(p->layout.size());
    for (auto& element : p->layout) {
      if (strnlen_s(element.SemanticName, 128) >= 128) return {};
      p->names.emplace_back(element.SemanticName);
      element.SemanticName = p->names.back().c_str();
    }
    p->vertex = keep_shader(source.VS, sourceLimits, depthOwnerOnly);
    if (!p->vertex) return {};
    p->desc.VS = {p->vertex->bytes.data(), p->vertex->bytes.size()};
    if (absentPixel) p->desc.PS = {};
    else {
      p->pixel = keep_shader(source.PS, sourceLimits, depthOwnerOnly);
      if (!p->pixel) return {};
      p->desc.PS = {p->pixel->bytes.data(), p->pixel->bytes.size()};
    }
    p->desc.InputLayout.pInputElementDescs = p->layout.data();
    return p;
  } catch (...) {
    return {};
  }
}

void stop_worker() {
  set_prewarm(0);
  {
    std::lock_guard lock(g_jobsMutex);
    g_stopping = true;
    g_jobs.clear();
    g_depthOwnerJobs.clear();
  }
  g_jobsChanged.notify_all();
  if (g_worker.joinable()) g_worker.join();
}

void set_prewarm(uint32_t enabled) noexcept {
  set_prewarm_mode(enabled ? RG_PREWARM_ID : 0u);
}

void set_prewarm_mode(uint32_t modes) noexcept {
  g_prewarmMode.store(modes & (RG_PREWARM_ID|RG_PREWARM_REPLAY|RG_PREWARM_DEPTH_OWNER),std::memory_order_relaxed);
}

uint32_t prewarm_mode() noexcept {
  return g_prewarmMode.load(std::memory_order_relaxed);
}

bool prewarm_enabled() noexcept {
  return prewarm_mode()!=0;
}

bool needs_prewarm(const PipelinePtr& pipeline) noexcept {
  return (mode_allows(JobKind::Id)&&needs_id(pipeline)) || (mode_allows(JobKind::Replay)&&needs_replay(pipeline)) ||
      (mode_allows(JobKind::DepthOwner)&&needs_depth_owner(pipeline));
}

namespace {
void note_prewarm_result(Pipeline& pipeline,uint32_t result) noexcept {
  pipeline.prewarmResult = result;
  ++pipeline.prewarmResults[result];
}
void request_prewarm(const PipelinePtr& pipeline, uint64_t frame, Priority priority, JobKind kind) {
  if (!mode_allows(kind) || (kind==JobKind::Id ? !needs_id(pipeline) : !needs_replay(pipeline))) return;
  if (g_schedulerInfo.frame && g_schedulerInfo.frame==frame) return;
  ++pipeline->prewarmAttempts;
  pipeline->lastPrewarmFrame = frame;
  pipeline->lastPrewarmOrigin = priority == Priority::Character ? RG_ID_REQUEST_CREATION :
      priority == Priority::Hair ? RG_ID_REQUEST_HAIR : RG_ID_REQUEST_GBUFFER;
  std::unique_lock lock(g_jobsMutex, std::try_to_lock);
  if (!lock) { note_prewarm_result(*pipeline,RG_ID_PREWARM_LOCK_BUSY); return; }
  if (!mode_allows(kind)) { note_prewarm_result(*pipeline,RG_ID_PREWARM_NONE); return; }
  if (kind==JobKind::Id ? !needs_id(pipeline) : !needs_replay(pipeline)) {
    note_prewarm_result(*pipeline,RG_ID_PREWARM_NONE); return;
  }
  if (g_prewarmFrame != frame) {
    g_prewarmFrame = frame;
    g_hairRequests = 0;
    g_characterRequests = 0;
    g_gbufferRequests = 0;
  }
  auto& requests = priority == Priority::Hair ? g_hairRequests : priority == Priority::Character ? g_characterRequests : g_gbufferRequests;
  const auto limit = priority == Priority::Hair ? HairRequestsPerFrame : priority == Priority::Character ? CharacterRequestsPerFrame : GBufferRequestsPerFrame;
  if (requests >= limit) { note_prewarm_result(*pipeline,RG_ID_PREWARM_FRAME_LIMIT); return; }
  ++requests;
  const auto completed = gpu_assets::completed_frame();
  const auto fence = completed == UINT64_MAX ? 0 : (std::min)(completed,frame);
  const auto result = queue_locked(pipeline,fence,frame,priority,kind);
  note_prewarm_result(*pipeline,result == RG_RENDERER_ID_SKIP_VARIANT_QUEUED ? RG_ID_PREWARM_ACCEPTED :
      result == RG_RENDERER_ID_SKIP_VARIANT_QUEUE_LIMIT ? RG_ID_PREWARM_QUEUE_LIMIT :
      result == RG_RENDERER_ID_SKIP_PIPELINE_CACHE_LIMIT ? RG_ID_PREWARM_CACHE_LIMIT : RG_ID_PREWARM_FAILED);
}

void request_depth_owner_prewarm(const PipelinePtr& pipeline, uint64_t frame) {
  if (!mode_allows(JobKind::DepthOwner) || !needs_depth_owner(pipeline) ||
      (g_schedulerInfo.frame && g_schedulerInfo.frame == frame)) return;
  std::unique_lock lock(g_jobsMutex,std::try_to_lock);
  if (!lock || !mode_allows(JobKind::DepthOwner) || !needs_depth_owner(pipeline)) return;
  if (g_depthOwnerPrewarmFrame != frame) {
    g_depthOwnerPrewarmFrame = frame;
    g_depthOwnerPrewarmRequests = 0;
  }
  if (g_depthOwnerPrewarmRequests >= DepthOwnerPrewarmRequestsPerFrame) return;
  ++g_depthOwnerPrewarmRequests;
  const auto completed = gpu_assets::completed_frame();
  const auto fence = completed == UINT64_MAX ? 0 : (std::min)(completed,frame);
  queue_depth_owner_locked(pipeline,fence,frame,false);
}
}

void register_pipeline(const PipelinePtr& pipeline, uint64_t frame, bool replayCandidate) {
  if (!pipeline) return;
  pipeline->createdFrame = frame;
  pipeline->replayEligible = replayCandidate && (pipeline->depthReplay || native_id_shader::opaque_replay_candidate(pipeline->desc) ||
      (pipeline->blendMaterial && pipeline->desc.DSVFormat==DXGI_FORMAT_D32_FLOAT));
  // The actual instance input layout is an inexpensive scheduling hint. The
  // worker still validates the full PSO and DXIL before creating anything.
  const auto skin = std::find_if(pipeline->layout.begin(),pipeline->layout.end(),[](const auto& e) {
    return !std::strcmp(e.SemanticName,"INSTANCE_SKINNING_DATA") && e.SemanticIndex == 0 &&
           e.Format == DXGI_FORMAT_R32G32B32A32_UINT && e.InputSlotClass == D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA &&
           e.InstanceDataStepRate == 1;
  });
  const bool earlyId = pipeline->idEligible && (skin != pipeline->layout.end() || pipeline->replayEligible);
  const bool earlyReplay = pipeline->replayEligible;
  if (!earlyId && !earlyReplay) return;
  pipeline->creationEligible = 1;
  const auto append=[&](auto& backlog) {
    if (backlog.size() >= CreationBacklogLimit)
      std::erase_if(backlog,[](const auto& entry){const auto p=entry.lock();return !p||p->orphaned;});
    if (backlog.size() >= CreationBacklogLimit) { note_prewarm_result(*pipeline,RG_ID_PREWARM_BACKLOG_LIMIT); return; }
    try { backlog.emplace_back(pipeline); pipeline->creationBacklogRecorded=1; }
    catch (...) { note_prewarm_result(*pipeline,RG_ID_PREWARM_BACKLOG_LIMIT); }
  };
  // Keep weak references even when disabled or queued already. A mode change
  // can cancel a speculative job before it starts; the backlog may retry it.
  if (earlyId) append(g_creationBacklogId);
  if (earlyReplay) append(g_creationBacklogReplay);
  if (native_id_capture::frame()) return;
  if (earlyId && mode_allows(JobKind::Id)) request_prewarm(pipeline,frame,Priority::Character,JobKind::Id);
  else if (earlyReplay && mode_allows(JobKind::Replay)) request_prewarm(pipeline,frame,Priority::Character,JobKind::Replay);
}

void forget_pipeline(const PipelinePtr& pipeline) noexcept {
  if (!pipeline) return;
  try {
    std::lock_guard lock(g_jobsMutex);
    pipeline->orphaned=true;
    std::erase_if(g_jobs,[&](const Job& job) {
      if (job.pipeline!=pipeline) return false;
      if (job.kind==JobKind::Id) pipeline->preparation.store(Preparation::Idle,std::memory_order_release);
      else pipeline->replayAnalysis.store(ReplayPreparation::Idle,std::memory_order_release);
      return true;
    });
    std::erase_if(g_depthOwnerJobs,[&](const DepthOwnerJob& queued) {
      if (queued.pipeline != pipeline) return false;
      pipeline->depthOwnerPreparation.store(Preparation::Idle, std::memory_order_release);
      return true;
    });
    // The worker still owns a compiling source. Keep its active slot until
    // the worker finishes, discards the result and releases its reference.
    for (auto& slot:g_activePipelines) {
      if (slot!=pipeline || pipeline->preparation.load(std::memory_order_acquire)==Preparation::Compiling) continue;
      if (retire_variant(*pipeline)) {
        pipeline->preparation.store(Preparation::Idle,std::memory_order_release);
        slot.reset();
      }
    }
    for (auto& slot : g_depthOwnerPipelines) {
      if (slot != pipeline || pipeline->depthOwnerPreparation.load(std::memory_order_acquire) == Preparation::Compiling) continue;
      if (retire_depth_owner_variant(*pipeline)) {
        pipeline->depthOwnerPreparation.store(Preparation::Idle, std::memory_order_release);
        slot.reset();
      }
    }
  } catch (...) {
    // A lifetime sweep can retry retirement. No raw pointer to a source PSO
    // is kept by a worker, and the cache still owns any nonretired variant.
  }
}

namespace {
void reclaim_source_pool(bool depthOwnerOnly) noexcept {
  try {
    std::lock_guard lock(g_jobsMutex);
    if (!depthOwnerOnly) for (auto& slot:g_activePipelines) {
      if (!slot || !slot->orphaned || slot->preparation.load(std::memory_order_acquire)==Preparation::Compiling) continue;
      if (retire_variant(*slot)) slot.reset();
    }
    for (auto& slot : g_depthOwnerPipelines) {
      if (!slot || slot->depthOwnerOnly != depthOwnerOnly || !slot->orphaned ||
          slot->depthOwnerPreparation.load(std::memory_order_acquire) == Preparation::Compiling) continue;
      if (retire_depth_owner_variant(*slot)) slot.reset();
    }
    // Immutable shader copies may outlive their source until a worker releases
    // its owned Pipeline. Only the cache's sole reference can be removed.
    std::erase_if(shader_sources(depthOwnerOnly),[](const auto& entry){return entry.second.use_count()==1;});
  } catch (...) { /* Retry at the next source sweep. */ }
}
} // namespace

void reclaim_sources() noexcept {
  reclaim_source_pool(false);
  reclaim_source_pool(true);
}

void service_creation_prewarm(uint64_t frame) {
  if (!prewarm_enabled() || frame == g_lastCreationService || native_id_capture::frame()) return;
  g_lastCreationService = frame;
  const auto unresolved=[](const PipelinePtr& p,JobKind kind) {
    if (!p || p->orphaned) return false;
    if (kind==JobKind::Id) {
      const auto status=p->preparation.load(std::memory_order_acquire);
      return p->idEligible && (status==Preparation::Idle || status==Preparation::Queued || status==Preparation::Compiling);
    }
    const auto status=p->replayAnalysis.load(std::memory_order_acquire);
    return p->replayEligible && (status==ReplayPreparation::Idle || status==ReplayPreparation::Queued || status==ReplayPreparation::Compiling);
  };
  const auto service=[&](auto& backlog,JobKind kind) {
    if (backlog.empty() || !mode_allows(kind)) return;
    auto pipeline=backlog.front().lock(); backlog.pop_front();
    // Let ID work supply replay proof when both are wanted. Replay analysis
    // itself never submits a graphics PSO or consumes an active variant slot.
    const auto preferred=kind==JobKind::Replay && mode_allows(JobKind::Id) && needs_id(pipeline) ? JobKind::Id : kind;
    request_prewarm(pipeline,frame,Priority::Character,preferred);
    if (unresolved(pipeline,kind)) {
      try { backlog.emplace_back(pipeline); }
      catch (...) { note_prewarm_result(*pipeline,RG_ID_PREWARM_BACKLOG_LIMIT); }
    }
  };
  // Eight total attempts. Alternate modes when both queues have work, so an
  // inactive mode's sources never block progress in the other queue.
  auto idRemaining=g_creationBacklogId.size(),replayRemaining=g_creationBacklogReplay.size();
  for (unsigned i=0;i<CharacterRequestsPerFrame;++i) {
    const bool id=mode_allows(JobKind::Id)&&idRemaining;
    const bool replay=mode_allows(JobKind::Replay)&&replayRemaining;
    if (!id&&!replay) break;
    const bool useReplay=replay&&(!id||g_creationReplayFirst);
    if (useReplay) { service(g_creationBacklogReplay,JobKind::Replay); --replayRemaining; }
    else { service(g_creationBacklogId,JobKind::Id); --idRemaining; }
    g_creationReplayFirst=!useReplay;
  }
}

void observe_usage(const PipelinePtr& pipeline, uint64_t frame) noexcept {
  if (!pipeline) return;
  if (!pipeline->firstObservedFrame) pipeline->firstObservedFrame = frame;
  pipeline->lastObservedFrame = frame;
}

bool material_replay_verified(const PipelinePtr& pipeline) noexcept {
  return pipeline && pipeline->materialReplayVerified.load(std::memory_order_acquire);
}

static ReplayResult request_replay_analysis(const PipelinePtr& pipeline, uint64_t frame,uint32_t* shaderFeatures) {
  if (shaderFeatures) *shaderFeatures=0;
  if (!pipeline || pipeline->orphaned || !pipeline->replayEligible) return ReplayResult::Unsupported;
  const auto ready=[&]() {
    if (shaderFeatures) *shaderFeatures=pipeline->shaderFeatures.load(std::memory_order_relaxed);
    return ReplayResult::Ready;
  };
  const auto qualification=pipeline->replayAnalysis.load(std::memory_order_acquire);
  if (qualification==ReplayPreparation::Ready) return ready();
  if (qualification==ReplayPreparation::Unsupported) return ReplayResult::Unsupported;
  if (qualification==ReplayPreparation::Failed) return ReplayResult::Failed;
  pipeline->lastRequestedFrame=frame;
  // ID preparation can also certify the original bytecode. Prefer promoting
  // that existing job to submitting a duplicate inspection.
  const auto id=pipeline->preparation.load(std::memory_order_acquire);
  if (qualification==ReplayPreparation::Queued) { promote(pipeline,JobKind::Replay); return ReplayResult::Pending; }
  if (qualification==ReplayPreparation::Compiling) return ReplayResult::Pending;
  if(id==Preparation::Queued && (native_id_capture::frame()==frame || mode_allows(JobKind::Id) || pipeline->queuedForCapture)) {
    if(!pipeline->queuedForCapture)promote(pipeline);
    return ReplayResult::Pending;
  }
  if(id==Preparation::Compiling) return ReplayResult::Pending;
  std::lock_guard lock(g_jobsMutex);
  // The user may change from ID to replay-only while a speculative ID job
  // waits. Cancel that dormant job rather than promoting unneeded compilation.
  if (!mode_allows(JobKind::Id) && native_id_capture::frame()!=frame && !pipeline->queuedForCapture &&
      pipeline->preparation.load(std::memory_order_acquire)==Preparation::Queued) {
    const auto pending=std::find_if(g_jobs.begin(),g_jobs.end(),[&](const Job& job){return job.pipeline==pipeline && job.kind==JobKind::Id;});
    if (pending!=g_jobs.end() && pending->priority!=Priority::Capture) {
      g_jobs.erase(pending);
      pipeline->preparation.store(Preparation::Idle,std::memory_order_release);
      for (auto& slot:g_activePipelines) if (slot==pipeline) slot.reset();
    }
  }
  const auto now=pipeline->replayAnalysis.load(std::memory_order_acquire);
  if (now==ReplayPreparation::Ready) return ready();
  if (now==ReplayPreparation::Unsupported) return ReplayResult::Unsupported;
  if (now==ReplayPreparation::Failed) return ReplayResult::Failed;
  if (!needs_replay(pipeline)) return ReplayResult::Pending;
  const auto completed=gpu_assets::completed_frame();
  const auto result=queue_locked(pipeline,completed == UINT64_MAX ? 0 : (std::min)(completed,frame),frame,Priority::Capture,JobKind::Replay);
  return result==RG_RENDERER_ID_SKIP_VARIANT_QUEUED ? ReplayResult::Pending :
      result==RG_RENDERER_ID_SKIP_VARIANT_QUEUE_LIMIT || result==RG_RENDERER_ID_SKIP_PIPELINE_CACHE_LIMIT ? ReplayResult::QueueLimit : ReplayResult::Failed;
}

ReplayResult opaque_replay_desc(const PipelinePtr& pipeline,uint64_t frame,D3D12_GRAPHICS_PIPELINE_STATE_DESC& desc,uint32_t* shaderFeatures) {
  if (shaderFeatures) *shaderFeatures=0;
  if (!pipeline) return ReplayResult::Unsupported;
  // A Ready ID variant has already inspected this exact source PSO and
  // certified the solid-hair replay. Do not wait for a separate material
  // diagnostics job; that job retains its own analysis and class result.
  if (pipeline->blendMaterial && !pipeline->orphaned &&
      pipeline->replayEligible.load(std::memory_order_acquire) &&
      pipeline->preparation.load(std::memory_order_acquire)==Preparation::Ready) {
    const uint32_t features=pipeline->shaderFeatures.load(std::memory_order_relaxed);
    constexpr uint32_t hairReplay=RG_ID_SHADER_HAIR_SOLID|RG_ID_SHADER_OPAQUE_REPLAY;
    if ((features&hairReplay)==hairReplay) {
      if (shaderFeatures) *shaderFeatures=features;
      desc=native_id_shader::opaque_replay_desc(pipeline->desc,features);
      return ReplayResult::Ready;
    }
  }
  uint32_t features=0;
  const auto status=request_replay_analysis(pipeline,frame,&features);
  if (shaderFeatures) *shaderFeatures=features;
  if (status==ReplayResult::Ready) {
    // The solid-hair diagnostic and original-shader replay may share a
    // read-only PSO inspection. Other material probe classes are still
    // diagnostic only, even when their analysis completed successfully.
    if (pipeline->blendMaterial && !(features&RG_ID_SHADER_HAIR_SOLID))
      return ReplayResult::Unsupported;
    desc=native_id_shader::opaque_replay_desc(pipeline->desc,features);
  }
  return status;
}
ReplayResult inspect_blended_material(const PipelinePtr& pipeline,uint64_t frame,uint32_t* shaderFeatures,
                                      native_id_shader::MaterialClass* materialClass,uint32_t* materialRegisterMask) {
  if (shaderFeatures) *shaderFeatures=0;
  if (materialClass) *materialClass=native_id_shader::MaterialClass::None;
  if (materialRegisterMask) *materialRegisterMask=0;
  if (!pipeline || !pipeline->blendMaterial || pipeline->orphaned) return ReplayResult::Unsupported;
  pipeline->replayEligible=true;
  const auto result=request_replay_analysis(pipeline,frame,shaderFeatures);
  if (result==ReplayResult::Ready) {
    const auto qualified=pipeline->materialClass.load(std::memory_order_relaxed);
    if (qualified==native_id_shader::MaterialClass::None) return ReplayResult::Unsupported;
    if (materialClass) *materialClass=qualified;
    if (materialRegisterMask) *materialRegisterMask=pipeline->materialRegisterMask.load(std::memory_order_relaxed);
  }
  return result;
}

ReplayResult transparent_replay_desc(const PipelinePtr& pipeline,uint64_t frame,
                                    D3D12_GRAPHICS_PIPELINE_STATE_DESC& desc,
                                    native_id_shader::MaterialClass& materialClass) {
  const auto status=inspect_blended_material(pipeline,frame,nullptr,&materialClass);
  if (status!=ReplayResult::Ready) return status;
  using native_id_shader::MaterialClass;
  if (materialClass!=MaterialClass::TransparentGlass && materialClass!=MaterialClass::TransparentPremultiplied &&
      materialClass!=MaterialClass::TransparentSourceAlpha) return ReplayResult::Unsupported;
  desc=native_id_shader::transparent_replay_desc(pipeline->desc);
  return ReplayResult::Ready;
}

void prewarm(const PipelinePtr& pipeline, uint64_t frame) {
  if (!needs_prewarm(pipeline)) return;
  // Stencil is a scheduling hint. The worker still classifies the DXIL and full PSO.
  const auto& d = pipeline->desc.DepthStencilState;
  const bool hair = (pipeline->desc.NumRenderTargets == 3 || pipeline->desc.NumRenderTargets == 4) &&
                    d.StencilEnable && d.StencilReadMask &&
                    d.FrontFace.StencilFunc == d.BackFace.StencilFunc &&
                    (d.FrontFace.StencilFunc == D3D12_COMPARISON_FUNC_EQUAL ||
                     (d.FrontFace.StencilFunc == D3D12_COMPARISON_FUNC_ALWAYS && d.StencilReadMask == 0xE0));
  if (mode_allows(JobKind::Id) && needs_id(pipeline))
    request_prewarm(pipeline,frame,hair ? Priority::Hair : Priority::GBuffer,JobKind::Id);
  else if (mode_allows(JobKind::Replay) && needs_replay(pipeline))
    request_prewarm(pipeline,frame,hair ? Priority::Hair : Priority::GBuffer,JobKind::Replay);
  request_depth_owner_prewarm(pipeline,frame);
}

uint64_t frame() noexcept { return g_frame.load(std::memory_order_relaxed); }

void cancel(bool discardCache) {
  g_frame = 0;
  g_depthOwnerEnabled = false;
  if (g_variants) {
    g_variants.reset();
    instance_owners::release_diagnostic_bytes(sizeof(VariantTable));
  }
  g_diagnostics = {};
  g_bindingDiagnostics = {};
  g_preparationInfo = {};
  g_transparentInfo = {};
  g_schedulerInfo = {};
  if (g_capture.sceneDepth) gpu_assets::retire(g_capture.sceneDepth.Detach());
  if (g_capture.depthOwner.sceneDepth) gpu_assets::retire(g_capture.depthOwner.sceneDepth.Detach());
  retire(g_capture.depthOwner.resources);
  if (g_capture.reusable && !discardCache) {
    retire(g_reusable);
    g_capture.resources.initialState = D3D12_RESOURCE_STATE_COPY_SOURCE;
    g_reusable = std::move(g_capture.resources);
    g_capture.resources = {};
  } else {
    retire(g_capture.resources);
  }
  const auto labelCharge=g_capture.labelCharge;
  g_capture = {};
  if (labelCharge) instance_owners::release_diagnostic_bytes(labelCharge);
  if (discardCache) {
    retire(g_reusable);
    g_creationBacklogId.clear();g_creationBacklogReplay.clear();
    g_activePipelines.fill({});
    g_depthOwnerPipelines.fill({});
    g_shaderSources.clear();
    g_depthOwnerShaderSources.clear();
  }
}

int32_t arm(ID3D12Device* device, uint64_t wanted, uint32_t width, uint32_t height, Labels targets,
            bool backgroundTags, bool crowdTags, bool depthOwner) noexcept {
  auto& capture = g_capture;
  capture.backgroundTags = backgroundTags;
  capture.crowdTags = crowdTags;
  capture.info = {sizeof(capture.info), RG_RENDERER_ID_MASK_VERSION, 1, RG_RENDERER_ID_NONE,
                  width, height, wanted, 0, 0, 0, RG_RENDERER_ID_PARTIAL};
  capture.depthProof = {sizeof(capture.depthProof), RG_RENDERER_ID_DEPTH_PROOF_VERSION, 0,
                        RG_RENDERER_ID_DEPTH_GRAPH, wanted};
  auto& diagnostic = capture.depthOwner;
  diagnostic.requested = depthOwner;
  diagnostic.info = {sizeof(diagnostic.info), RG_RENDERER_ID_DEPTH_OWNER_VERSION,
                     uint32_t(depthOwner ? RG_ID_DEPTH_OWNER_UNAVAILABLE : RG_ID_DEPTH_OWNER_NOT_EVALUATED),
                     uint32_t(depthOwner ? RG_ID_DEPTH_OWNER_NO_READBACK : RG_ID_DEPTH_OWNER_NOT_REQUESTED),
                     width, height};
  diagnostic.info.frame = wanted;
  const auto completedFence = gpu_assets::completed_frame();
  capture.completedFenceAtArm = completedFence == UINT64_MAX ? 0 : (std::min)(completedFence, wanted);
  reset_diagnostics(wanted);
  if (g_schedulerInfo.frame != wanted) begin_scheduler_capture(wanted);
  // The essential owner map has priority over optional detailed diagnostics.
  // Account conservatively for buckets, node allocations and allocator overhead.
  constexpr size_t LabelBytes = 128;
  const auto labelFailure=[&]() {
    std::unordered_map<const void*,uint32_t>{}.swap(capture.labels);
    if(capture.labelCharge)instance_owners::release_diagnostic_bytes(std::exchange(capture.labelCharge,0));
    capture.info.status=4;
    capture.info.reason=RG_RENDERER_ID_ALLOC;
    capture.info.flags|=RG_RENDERER_ID_CAPACITY_LIMIT;
    note_limit(RG_RENDERER_ID_LIMIT_DIAGNOSTIC_BYTES);
    return RG_E_FULL;
  };
  if (!targets.empty()) {
    if (targets.size()>SIZE_MAX/LabelBytes || !instance_owners::reserve_diagnostic_bytes(targets.size()*LabelBytes))
      return labelFailure();
    capture.labelCharge=targets.size()*LabelBytes;
    try {
      capture.labels.reserve(targets.size());
      for (size_t i=0;i<targets.size();++i) {
        const auto& target=targets[i];
        if (!target.entity || target.label!=i+1 || target.label>=RG_RENDERER_ID_BACKGROUND_TAG_BIT || !capture.labels.emplace(target.entity,target.label).second)
          return labelFailure();
      }
    } catch (...) { return labelFailure(); }
  }
  if (!g_variants) {
    if (instance_owners::reserve_diagnostic_bytes(sizeof(VariantTable))) {
      g_variants.reset(new(std::nothrow) VariantTable);
      if (!g_variants) {
        instance_owners::release_diagnostic_bytes(sizeof(VariantTable));
        note_limit(RG_RENDERER_ID_LIMIT_DIAGNOSTIC_BYTES);
      }
    } else {
      note_limit(RG_RENDERER_ID_LIMIT_DIAGNOSTIC_BYTES);
    }
  }
  try {
    if (g_reusable.device.Get() == device && g_reusable.footprint.Footprint.Width == width &&
        g_reusable.footprint.Footprint.Height == height) {
      capture.resources = std::move(g_reusable);
      g_reusable = {};
    } else {
      retire(g_reusable);
      if (!allocate(device, width, height, capture.resources)) {
        capture.info.status = 4;
        capture.info.reason = RG_RENDERER_ID_ALLOC;
        return 0;
      }
    }
    const std::array proof{marker(capture.info,false), marker(capture.info,true)};
    std::memcpy(capture.resources.mapped + UploadBytes, proof.data(), sizeof(proof));
    if (depthOwner) {
      try {
        diagnostic.allocated = allocate(device, width, height, diagnostic.resources, &diagnostic.resourceLimit);
        if (diagnostic.allocated) {
          const std::array markers{depth_owner_marker(diagnostic.info,false),depth_owner_marker(diagnostic.info,true)};
          std::memcpy(diagnostic.resources.mapped + UploadBytes, markers.data(), sizeof(markers));
        } else diagnostic.info.reason = diagnostic.resourceLimit ? RG_ID_DEPTH_OWNER_LIMIT : RG_ID_DEPTH_OWNER_ALLOC;
      } catch (...) {
        diagnostic.info.reason = RG_ID_DEPTH_OWNER_ALLOC;
      }
    }
    g_depthOwnerEnabled = depthOwner;
    g_frame = wanted;
  } catch (...) {
    capture.info.status = 4;
    capture.info.reason = RG_RENDERER_ID_ALLOC;
  }
  return 0;
}

void begin(uint64_t wanted, ID3D12GraphicsCommandList* l) {
  auto& capture = g_capture;
  auto& r = capture.resources;
  if (wanted != frame() || !l || !r.target || capture.cleared) return;
  transition(l, r.target.Get(), r.initialState, D3D12_RESOURCE_STATE_RENDER_TARGET);
  constexpr float clear[4]{0.0f,float(RG_RENDERER_ID_CLEAR_DEPTH_BITS),0.0f,0.0f};
  l->ClearRenderTargetView(r.heap->GetCPUDescriptorHandleForHeapStart(), clear, 0, nullptr);
  // The marker is subject to the same current predication as the clear.
  l->CopyBufferRegion(r.readback.Get(), r.markerOffset, r.upload.Get(), UploadBytes, sizeof(Marker));
  capture.cleared = true;
  auto& diagnostic = capture.depthOwner;
  auto& owner = diagnostic.resources;
  if (diagnostic.allocated && diagnostic.info.graph_verified && !diagnostic.cleared) {
    transition(l, owner.target.Get(), owner.initialState, D3D12_RESOURCE_STATE_RENDER_TARGET);
    l->ClearRenderTargetView(owner.heap->GetCPUDescriptorHandleForHeapStart(), clear, 0, nullptr);
    l->CopyBufferRegion(owner.readback.Get(), owner.markerOffset, owner.upload.Get(), UploadBytes, sizeof(Marker));
    diagnostic.cleared = true;
  }
}

void unavailable(uint64_t wanted, uint32_t reason) noexcept {
  if (wanted != g_capture.info.frame || g_capture.info.status != 1) return;
  g_capture.info.status = 4;
  g_capture.info.reason = reason;
  g_frame = 0;
  g_depthOwnerEnabled = false;
}

void missed(uint64_t selected, uint32_t width, uint32_t height) noexcept {
  auto& capture = g_capture;
  if (!capture.info.frame || selected <= capture.info.frame || capture.sealed) return;
  g_frame = 0;
  g_depthOwnerEnabled = false;
  capture.info = {sizeof(capture.info), RG_RENDERER_ID_MASK_VERSION, 4, RG_RENDERER_ID_MISSED_FRAME,
                  width, height, selected, 0, 0, 0, RG_RENDERER_ID_PARTIAL};
  capture.depthProof = {sizeof(capture.depthProof), RG_RENDERER_ID_DEPTH_PROOF_VERSION, 0,
                        RG_RENDERER_ID_DEPTH_GRAPH, selected};
  capture.depthSourceConflict = false;
  capture.depthSourceRejection = 0;
  auto& diagnostic = capture.depthOwner;
  diagnostic.info = {sizeof(diagnostic.info), RG_RENDERER_ID_DEPTH_OWNER_VERSION,
                     uint32_t(diagnostic.requested ? RG_ID_DEPTH_OWNER_UNAVAILABLE : RG_ID_DEPTH_OWNER_NOT_EVALUATED),
                     uint32_t(diagnostic.requested ? RG_ID_DEPTH_OWNER_NO_READBACK : RG_ID_DEPTH_OWNER_NOT_REQUESTED),
                     width, height};
  diagnostic.info.frame = selected;
  diagnostic.cleared = diagnostic.sealed = false;
  reset_diagnostics(selected);
  missed_scheduler_capture(selected);
}

void depth_graph(uint64_t wanted, bool verified) noexcept {
  if (wanted == g_capture.info.frame) g_capture.depthProof.pre_graph_verified = verified;
}

bool depth_owner_enabled() noexcept {
  return g_depthOwnerEnabled.load() && frame() != 0;
}

bool depth_owner_verified(const PipelinePtr& pipeline) noexcept {
  return pipeline && !pipeline->orphaned && pipeline->depthOwnerEligible &&
      pipeline->depthOwnerPreparation.load(std::memory_order_acquire) == Preparation::Ready;
}

void depth_owner_graph(uint64_t wanted, bool verified) noexcept {
  auto& diagnostic = g_capture.depthOwner;
  if (diagnostic.requested && diagnostic.info.frame == wanted) {
    diagnostic.graphRejected |= !verified;
    diagnostic.info.graph_verified = verified && !diagnostic.graphRejected;
    if (diagnostic.graphRejected) g_depthOwnerEnabled = false;
  }
}

void reject_scene_depth(uint64_t wanted, uint32_t reason) noexcept {
  if (wanted == g_capture.info.frame && !g_capture.depthSourceRejection)
    g_capture.depthSourceRejection = reason;
  if (wanted == g_capture.depthOwner.info.frame && g_capture.depthOwner.requested)
    g_capture.depthOwner.sourceRejected = true;
}

int32_t scene_depth(uint64_t wanted, ID3D12Resource* source) {
  auto& capture = g_capture;
  auto& proof = capture.depthProof;
  if (!wanted || wanted != capture.info.frame || !source)
    return RG_E_UNAVAILABLE;
  auto& diagnostic = capture.depthOwner;
  if (diagnostic.requested && diagnostic.info.graph_verified) {
    const auto id = renderer_id_probe::resource_identity(source);
    if (diagnostic.sceneDepth) {
      if (!id || id != diagnostic.info.scene_resource_id || diagnostic.sceneDepth.Get() != source)
        diagnostic.sourceConflict = true;
    } else {
      diagnostic.info.scene_resource_id = id;
      diagnostic.sceneDepth = source;
    }
  }
  if (!proof.pre_graph_verified) return RG_E_UNAVAILABLE;
  const auto id = renderer_id_probe::resource_identity(source);
  if (proof.source_observed) {
    if (!id || id != proof.scene_resource_id || capture.sceneDepth.Get() != source)
      capture.depthSourceConflict = true;
    return capture.depthSourceConflict ? RG_E_UNAVAILABLE : 0;
  }
  proof.source_observed = 1;
  proof.scene_resource_id = id;
  capture.sceneDepth = source;
  return id ? 0 : RG_E_UNAVAILABLE;
}

static int32_t read_depth_proof(uint64_t wanted, rg_renderer_id_depth_proof* out,bool ownerRaw) {
  if (!out || out->struct_size != sizeof(*out)) return RG_E_ARG;
  const auto& capture = g_capture;
  if (!wanted || wanted != capture.info.frame || wanted != capture.depthProof.frame) return RG_E_UNAVAILABLE;
  auto proof = capture.depthProof;
  proof.reason = !proof.pre_graph_verified ? RG_RENDERER_ID_DEPTH_GRAPH :
      capture.depthSourceConflict ? RG_RENDERER_ID_DEPTH_SOURCE_CONFLICT :
      capture.depthSourceRejection ? capture.depthSourceRejection :
      !proof.source_observed ? RG_RENDERER_ID_DEPTH_SOURCE_MISSING :
      !proof.scene_resource_id ? RG_RENDERER_ID_DEPTH_SOURCE_UNKNOWN :
      !proof.instrumented_draws || !proof.draw_resource_id ? RG_RENDERER_ID_DEPTH_NO_DRAW :
      proof.differing_dsv_draws ? RG_RENDERER_ID_DEPTH_MULTIPLE_DSV :
      proof.draw_resource_id != proof.scene_resource_id ? RG_RENDERER_ID_DEPTH_DSV_MISMATCH :
      !capture.reusable || (capture.info.status != 3 && !(ownerRaw && capture.ownerRawVerified)) ? RG_RENDERER_ID_DEPTH_READBACK_UNVERIFIED :
      RG_RENDERER_ID_DEPTH_OK;
  proof.verified = proof.reason == RG_RENDERER_ID_DEPTH_OK;
  *out = proof;
  return 0;
}
int32_t depth_proof(uint64_t wanted,rg_renderer_id_depth_proof* out) {
  return read_depth_proof(wanted,out,false);
}
int32_t owner_raw_depth_proof(uint64_t wanted,rg_renderer_id_depth_proof* out) {
  return read_depth_proof(wanted,out,true);
}

void skip(uint32_t reason, const rg_draw_info& draw, bool matched,
          const VariantIdentity& variant, uint32_t limits, uint32_t bindingChecks) noexcept {
  ++g_capture.info.skipped_draws;
  g_capture.info.flags |= RG_RENDERER_ID_SKIPPED_DRAW;
  for (uint32_t i = 0; i < RG_RENDERER_ID_LIMIT_COUNT; ++i)
    if (limits & (1u << i)) note_limit(i);
  const auto counts = matched
    ? instance_owners::classify_instance_labels(draw,g_capture.info.frame,lookup,nullptr)
    : instance_owners::InstanceLabelCounts{0,0,draw.instances};
  record_skip(reason,variant,counts,draw.kind == RG_DRAW_INDIRECT || draw.kind == RG_DRAW_INDEXED_INDIRECT,bindingChecks,limits);
}

void checkpoint_bindings(uint64_t wanted) noexcept {
  if (wanted == g_bindingDiagnostics.frame && !g_bindingDiagnostics.at_seal.entry_capacity)
    g_bindingDiagnostics.at_seal = renderer_id_probe::descriptor_stats();
}

uint32_t freeze_targets(UINT count, const D3D12_CPU_DESCRIPTOR_HANDLE* colors, BOOL contiguous,
                       D3D12_CPU_DESCRIPTOR_HANDLE depth, CopyDescriptor copy, TargetViews& out) {
  auto& capture = g_capture;
  if (!count) {
    auto& diagnostic = capture.depthOwner;
    const auto& r = diagnostic.resources;
    if (!diagnostic.requested || !diagnostic.info.graph_verified || !diagnostic.allocated ||
        !r.depthViews || !r.depthStride || !copy || !depth.ptr)
      return RG_RENDERER_ID_SKIP_TARGET_SNAPSHOT;
    if (diagnostic.targetBindings == TargetBindingLimit) {
      diagnostic.resourceLimit = true;
      return RG_RENDERER_ID_SKIP_TARGET_BINDING_LIMIT;
    }
    const UINT slot = diagnostic.targetBindings++;
    out = {};
    out.depth = {r.depthViews->GetCPUDescriptorHandleForHeapStart().ptr + SIZE_T(slot) * r.depthStride};
    copy(r.device.Get(), 1, out.depth, depth, D3D12_DESCRIPTOR_HEAP_TYPE_DSV);
    return RG_RENDERER_ID_SKIP_NONE;
  }
  const auto& r = capture.resources;
  if (!r.heap || !r.depthViews || !r.colorStride || !r.depthStride || !copy || !colors ||
      (count != 3 && count != 4)) return RG_RENDERER_ID_SKIP_TARGET_SNAPSHOT;
  if (capture.targetBindings == TargetBindingLimit) {
    note_limit(RG_RENDERER_ID_LIMIT_TARGET_BINDINGS);
    return RG_RENDERER_ID_SKIP_TARGET_BINDING_LIMIT;
  }
  const UINT slot = capture.targetBindings++;
  const auto colorBase = r.heap->GetCPUDescriptorHandleForHeapStart().ptr + SIZE_T(1 + 4 * slot) * r.colorStride;
  for (UINT i = 0; i < count; ++i) {
    out.colors[i] = {colorBase + SIZE_T(i) * r.colorStride};
    const auto src = contiguous ? D3D12_CPU_DESCRIPTOR_HANDLE{colors[0].ptr + SIZE_T(i) * r.colorStride}
                                : colors[i];
    copy(r.device.Get(), 1, out.colors[i], src, D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
  }
  out.depth = {r.depthViews->GetCPUDescriptorHandleForHeapStart().ptr + SIZE_T(slot) * r.depthStride};
  copy(r.device.Get(), 1, out.depth, depth, D3D12_DESCRIPTOR_HEAP_TYPE_DSV);
  return RG_RENDERER_ID_SKIP_NONE;
}

void depth_owner_skip(uint32_t reason, const rg_draw_info&) noexcept {
  auto& diagnostic = g_capture.depthOwner;
  if (!diagnostic.requested) return;
  ++diagnostic.info.skipped_draws;
  if (reason == RG_RENDERER_ID_SKIP_TARGET_BINDING_LIMIT || reason == RG_RENDERER_ID_SKIP_INSTANCE_UPLOAD_LIMIT ||
      reason == RG_RENDERER_ID_SKIP_DRAW_INSTANCE_LIMIT) diagnostic.resourceLimit = true;
}

static uint32_t stage_depth_owner(const PipelinePtr& p, const rg_draw_info& draw, uint64_t depthResourceId,
                                  StagedDraw& result) {
  auto& capture = g_capture;
  auto& diagnostic = capture.depthOwner;
  auto& r = diagnostic.resources;
  if (!diagnostic.requested || !diagnostic.allocated || !r.target || !p || !depthResourceId)
    return RG_RENDERER_ID_SKIP_TARGET_SNAPSHOT;
  if (!diagnostic.info.graph_verified || !p->depthOwnerEligible || p->orphaned)
    return RG_RENDERER_ID_SKIP_PIPELINE_UNSUPPORTED;
  if (!draw.instances || !draw.count) return RG_RENDERER_ID_SKIP_NO_INSTANCES;
  p->depthOwnerLastRequestedFrame = capture.info.frame;
  auto preparation = p->depthOwnerPreparation.load(std::memory_order_acquire);
  if (preparation == Preparation::Queued) {
    promote_depth_owner(p);
    preparation = p->depthOwnerPreparation.load(std::memory_order_acquire);
  }
  if (preparation != Preparation::Ready)
    return preparation != Preparation::Idle ? uint32_t(preparation) : queue_depth_owner(p, capture.completedFenceAtArm);
  if (draw.instances > DrawInstanceLimit) return RG_RENDERER_ID_SKIP_DRAW_INSTANCE_LIMIT;
  const auto labelBytes = UINT(draw.instances * sizeof(uint32_t));
  const uint64_t prefixBytes = uint64_t(draw.start_instance) * sizeof(uint32_t);
  const uint64_t viewBytes = prefixBytes + labelBytes;
  if (viewBytes > UploadBytes - diagnostic.used) return RG_RENDERER_ID_SKIP_INSTANCE_UPLOAD_LIMIT;
  std::array<uint32_t, DrawInstanceLimit> scratch;
  const std::span<uint32_t> labels{scratch.data(), draw.instances};
  instance_owners::label_instances(draw,capture.info.frame,labels,lookup,nullptr);
  bool known = false, unknown = false;
  for (const auto label : labels) {
    unknown |= label == Unknown;
    known |= label != Unknown && label != 0;
  }
  // Keep the label upload and counters independent from the primary ID pass.
  const UINT payloadOffset = UploadBytes - diagnostic.used - labelBytes;
  const UINT viewOffset = payloadOffset - UINT(prefixBytes);
  std::memcpy(r.mapped + payloadOffset, labels.data(), labelBytes);
  result = {p->depthOwnerVariant.Get(), r.heap->GetCPUDescriptorHandleForHeapStart(),
            {r.upload->GetGPUVirtualAddress() + viewOffset, UINT(viewBytes), sizeof(uint32_t)}};
  diagnostic.used += labelBytes;
  auto& info = diagnostic.info;
  if (!info.instrumented_draws) info.draw_resource_id = depthResourceId;
  if (info.draw_resource_id != depthResourceId) diagnostic.multipleDsv = true;
  ++info.instrumented_draws;
  if (known) ++info.npc_tagged_draws;
  if (unknown) ++info.unknown_owner_draws;
  return RG_RENDERER_ID_SKIP_NONE;
}

uint32_t stage(const PipelinePtr& p, native_id_shader::Pass pass, const rg_draw_info& draw,
               uint64_t depthResourceId, StagedDraw& result, VariantIdentity& diagnostic) {
  if (pass == native_id_shader::Pass::DepthPrepass) return stage_depth_owner(p,draw,depthResourceId,result);
  auto& capture = g_capture;
  auto& r = capture.resources;
  if (!r.target || !p || !depthResourceId) return RG_RENDERER_ID_SKIP_TARGET_SNAPSHOT;
  if (!p->idEligible || p->orphaned) return RG_RENDERER_ID_SKIP_PIPELINE_UNSUPPORTED;
  if (!draw.instances || !draw.count) return RG_RENDERER_ID_SKIP_NO_INSTANCES;
  p->lastRequestedFrame = capture.info.frame;
  observe_usage(p,capture.info.frame);
  const auto preparation = p->preparation.load(std::memory_order_acquire);
  if (preparation != Preparation::Ready) {
    if (preparation == Preparation::Queued && !p->queuedForCapture) promote(p);
    const uint32_t reason = preparation != Preparation::Idle ? uint32_t(preparation) :
        capture.pipelineCacheFull ? RG_RENDERER_ID_SKIP_PIPELINE_CACHE_LIMIT : queue(p, capture.completedFenceAtArm);
    if (reason == RG_RENDERER_ID_SKIP_PIPELINE_CACHE_LIMIT) {
      capture.pipelineCacheFull = true;
      note_limit(RG_RENDERER_ID_LIMIT_PIPELINE_ENTRIES);
    }
    const bool waiting = reason == RG_RENDERER_ID_SKIP_VARIANT_QUEUED ||
                         reason == RG_RENDERER_ID_SKIP_VARIANT_COMPILING ||
                         reason == RG_RENDERER_ID_SKIP_VARIANT_QUEUE_LIMIT ||
                         reason == RG_RENDERER_ID_SKIP_PIPELINE_CACHE_LIMIT;
    if (reason == RG_RENDERER_ID_SKIP_VARIANT_QUEUE_LIMIT) note_limit(RG_RENDERER_ID_LIMIT_VARIANT_QUEUE);
    capture.pending |= waiting;
    capture.compilerMissing |= reason == RG_RENDERER_ID_SKIP_COMPILER_UNAVAILABLE;
    capture.unsupported |= !waiting && reason != RG_RENDERER_ID_SKIP_COMPILER_UNAVAILABLE;
    if (preparation == Preparation::UnsupportedPipeline)
      diagnostic.pipeline = pipeline_evidence(p->desc, p->failedChecks);
    record_preparation(*p,diagnostic,preparation);
    return reason;
  }
  auto* lifecycle = record_preparation(*p,diagnostic,preparation);
  if (p->pass != pass) {
    capture.unsupported = true;
    diagnostic.pipeline = pipeline_evidence(p->desc, uint64_t{1} << RG_RENDERER_ID_PSO_GRAPH_CLASS_MISMATCH);
    return RG_RENDERER_ID_SKIP_PIPELINE_UNSUPPORTED;
  }
  if (draw.instances > DrawInstanceLimit) {
    note_limit(RG_RENDERER_ID_LIMIT_DRAW_INSTANCES);
    return RG_RENDERER_ID_SKIP_DRAW_INSTANCE_LIMIT;
  }
  const auto labelBytes = UINT(draw.instances * sizeof(uint32_t));
  const uint64_t prefixBytes = uint64_t(draw.start_instance) * sizeof(uint32_t);
  const uint64_t viewBytes = prefixBytes + labelBytes;
  g_diagnostics.max_instance_prefix_bytes = std::max(g_diagnostics.max_instance_prefix_bytes, prefixBytes);
  if (viewBytes > UploadBytes - capture.used) {
    if (viewBytes > UploadBytes) ++g_diagnostics.oversized_instance_views;
    note_limit(RG_RENDERER_ID_LIMIT_INSTANCE_UPLOAD);
    return RG_RENDERER_ID_SKIP_INSTANCE_UPLOAD_LIMIT;
  }
  std::array<uint32_t, DrawInstanceLimit> scratch;
  const std::span<uint32_t> labels{scratch.data(), draw.instances};
  if (capture.backgroundTags || capture.crowdTags)
    instance_owners::label_owner_ranges(draw,capture.info.frame,labels,lookup_owner_tag,nullptr);
  else instance_owners::label_instances(draw,capture.info.frame,labels,lookup,nullptr);
  bool known = false, unknown = false;
  for (auto label : labels) {
    label = normalize_background_tag(label);
    unknown |= label == Unknown;
    known |= label != Unknown && label != 0;
  }
  if (unknown) capture.info.flags |= RG_RENDERER_ID_UNKNOWN_OWNER;
  if (known) ++capture.info.tagged_draws;
  else if (!unknown) ++capture.info.background_draws;
  // Pack labels from the end of the allocation. StartInstanceLocation skips
  // the view's prefix, so it can overlap other draws' views without writing
  // or reading the prefix. Only the actual label ranges are disjoint.
  const UINT payloadOffset = UploadBytes - capture.used - labelBytes;
  const UINT viewOffset = payloadOffset - UINT(prefixBytes);
  std::memcpy(r.mapped + payloadOffset, labels.data(), labelBytes);
  result = {p->variant.Get(), r.heap->GetCPUDescriptorHandleForHeapStart(),
            {r.upload->GetGPUVirtualAddress() + viewOffset, UINT(viewBytes), sizeof(uint32_t)}};
  capture.used += labelBytes;
  auto& proof = capture.depthProof;
  if (!proof.instrumented_draws) proof.draw_resource_id = depthResourceId;
  if (proof.draw_resource_id != depthResourceId) ++proof.differing_dsv_draws;
  ++proof.instrumented_draws;
  if (lifecycle) { ++lifecycle->staged_draws; if (known) ++lifecycle->tagged_draws; }
  g_diagnostics.instance_label_bytes = capture.used;
  g_diagnostics.instance_prefix_bytes_avoided += prefixBytes;
  return RG_RENDERER_ID_SKIP_NONE;
}

int32_t seal(uint64_t wanted, uint32_t width, uint32_t height, ID3D12GraphicsCommandList* l) {
  auto& capture = g_capture;
  auto& r = capture.resources;
  if (capture.info.frame != wanted || capture.sealed || capture.info.status != 1) return RG_E_UNAVAILABLE;
  if (!l || !r.target || capture.info.width != width || capture.info.height != height ||
      l->GetType() != D3D12_COMMAND_LIST_TYPE_DIRECT) {
    capture.info.status = 4;
    capture.info.reason = RG_RENDERER_ID_COPY;
    return RG_E_UNAVAILABLE;
  }
  // CPU recording may visit this callback before an earlier graph node.
  // The audited submission chain orders the clear, original draws, and copy.
  transition(l, r.target.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE);
  D3D12_TEXTURE_COPY_LOCATION dst{};
  dst.pResource = r.readback.Get();
  dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
  dst.PlacedFootprint = r.footprint;
  D3D12_TEXTURE_COPY_LOCATION src{};
  src.pResource = r.target.Get();
  src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
  l->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
  l->CopyBufferRegion(r.readback.Get(), r.markerOffset + sizeof(Marker),
                     r.upload.Get(), UploadBytes + sizeof(Marker), sizeof(Marker));
  capture.sealed = true;
  capture.info.status = 2;
  auto& diagnostic = capture.depthOwner;
  auto& owner = diagnostic.resources;
  if (diagnostic.allocated && diagnostic.info.graph_verified && !diagnostic.sealed) {
    transition(l, owner.target.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE);
    dst.pResource = owner.readback.Get();
    dst.PlacedFootprint = owner.footprint;
    src.pResource = owner.target.Get();
    l->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    l->CopyBufferRegion(owner.readback.Get(), owner.markerOffset + sizeof(Marker),
                       owner.upload.Get(), UploadBytes + sizeof(Marker), sizeof(Marker));
    diagnostic.sealed = true;
  }
  return 0;
}

static int32_t read_image(uint64_t wanted, rg_renderer_id_mask_info* out, void* pixels, uint64_t bytes,bool fragments,bool rawClear = false, bool ownerRaw = false) {
  auto& capture = g_capture;
  auto& r = capture.resources;
  if (!out || out->struct_size != sizeof(*out) || (!pixels && bytes) ||
      (pixels && bytes != uint64_t(capture.info.width) * capture.info.height * (fragments?sizeof(rg_renderer_id_fragment):sizeof(uint32_t)))) return RG_E_ARG;
  if (wanted != capture.info.frame || !wanted) return RG_E_UNAVAILABLE;
  if (ownerRaw && !(capture.backgroundTags || capture.crowdTags)) return RG_E_UNAVAILABLE;
  const auto version = ownerRaw ? RG_RENDERER_ID_OWNER_RAW_VERSION : rawClear ? RG_RENDERER_ID_FRAGMENT_RAW_VERSION : RG_RENDERER_ID_FRAGMENT_VERSION;
  if (capture.info.status == 4 && !(ownerRaw && capture.reusable)) {
    *out = capture.info;
    if(fragments)out->version=version;
    return pixels ? RG_E_UNAVAILABLE : 0;
  }
  if (!capture.cleared || !capture.sealed || !r.readback) return RG_E_UNAVAILABLE;
  rg_vram_stats stats{sizeof(stats)};
  if (gpu_assets::vram_stats(&stats, reinterpret_cast<const void*>(&read)) ||
      stats.fence_completed == UINT64_MAX || stats.fence_completed <= wanted) return RG_E_UNAVAILABLE;
  void* view = nullptr;
  const bool scanOwnerTags=ownerRaw && !capture.info.tagged_draws && !capture.ownerRawVerified;
  const D3D12_RANGE range{pixels || scanOwnerTags ? 0 : SIZE_T(r.markerOffset), SIZE_T(r.markerOffset + 2 * sizeof(Marker))};
  if (FAILED(r.readback->Map(0, &range, &view)) || !view) return RG_E_UNAVAILABLE;
  const auto* data = static_cast<const uint8_t*>(view);
  const std::array proof{marker(capture.info,false), marker(capture.info,true)};
  const bool valid = std::memcmp(data + r.markerOffset, proof.data(), sizeof(proof)) == 0;
  if (valid && scanOwnerTags) {
    // A background-only result becomes available solely through the new API
    // when an actual diagnostic tag survives the original GPU draws and copy.
    for (uint32_t y=0;y<capture.info.height && !capture.ownerRawVerified;++y) {
      const auto* source=data+uint64_t(y)*r.footprint.Footprint.RowPitch;
      for (uint32_t x=0;x<capture.info.width;++x) {
        uint32_t label;
        std::memcpy(&label,source+size_t(x)*sizeof(rg_renderer_id_fragment),sizeof(label));
        if (is_background_tag(label)) { capture.ownerRawVerified=true; break; }
      }
    }
  }
  if (pixels && valid && (capture.info.tagged_draws || (ownerRaw && capture.ownerRawVerified))) {
    const auto row = size_t(capture.info.width) * (fragments?sizeof(rg_renderer_id_fragment):sizeof(uint32_t));
    auto* outData = static_cast<uint8_t*>(pixels);
    for (uint32_t y = 0; y < capture.info.height; ++y) {
      const auto* source=data+uint64_t(y)*r.footprint.Footprint.RowPitch;
      if(fragments) {
        std::memcpy(outData+y*row,source,row);
        auto* values = reinterpret_cast<rg_renderer_id_fragment*>(outData+y*row);
        for (uint32_t x=0;x<capture.info.width;++x)
          values[x] = normalize_fragment(values[x],rawClear,ownerRaw);
      }
      else for(uint32_t x=0;x<capture.info.width;++x) {
        uint32_t label;
        std::memcpy(&label,source+size_t(x)*sizeof(rg_renderer_id_fragment),sizeof(label));
        label = normalize_background_tag(label);
        std::memcpy(outData+y*row+size_t(x)*sizeof(uint32_t),&label,sizeof(label));
      }
    }
  }
  const D3D12_RANGE noWrite{};
  r.readback->Unmap(0, &noWrite);
  if (!valid) return RG_E_UNAVAILABLE;
  capture.reusable = true;
  if (capture.info.tagged_draws) capture.info.status = 3;
  else {
    capture.info.status = 4;
    capture.info.reason = capture.compilerMissing ? RG_RENDERER_ID_COMPILER_UNAVAILABLE
                        : capture.pending ? RG_RENDERER_ID_VARIANTS_PENDING
                        : capture.unsupported ? RG_RENDERER_ID_VARIANT_UNSUPPORTED : RG_RENDERER_ID_NO_TAGGED_DRAW;
  }
  *out = capture.info;
  if (ownerRaw && capture.ownerRawVerified) { out->status=3; out->reason=RG_RENDERER_ID_NONE; }
  if(fragments)out->version=version;
  return 0;
}
int32_t read(uint64_t wanted, rg_renderer_id_mask_info* out, void* pixels, uint64_t bytes) {
  return read_image(wanted,out,pixels,bytes,false);
}
int32_t read_fragments(uint64_t wanted, rg_renderer_id_mask_info* out, rg_renderer_id_fragment* pixels, uint64_t bytes) {
  return read_image(wanted,out,pixels,bytes,true);
}
int32_t read_fragments_raw(uint64_t wanted, rg_renderer_id_mask_info* out, rg_renderer_id_fragment* pixels, uint64_t bytes) {
  return read_image(wanted,out,pixels,bytes,true,true);
}
int32_t read_fragments_owner_raw(uint64_t wanted, rg_renderer_id_mask_info* out, rg_renderer_id_fragment* pixels, uint64_t bytes) {
  return read_image(wanted,out,pixels,bytes,true,true,true);
}

int32_t empty_observation(uint64_t wanted, rg_renderer_id_empty_observation* out,
                          rg_renderer_id_fragment* pixels, uint64_t bytes) {
  const auto& capture = g_capture;
  const auto& r = capture.resources;
  if (!out || out->struct_size != sizeof(*out) || (!pixels && bytes) ||
      (pixels && bytes != uint64_t(capture.info.width)*capture.info.height*sizeof(*pixels))) return RG_E_ARG;
  if (!wanted || wanted != capture.info.frame || wanted != capture.depthProof.frame) return RG_E_UNAVAILABLE;
  const auto& depth = capture.depthProof;
  rg_renderer_id_empty_observation observation{sizeof(observation),RG_RENDERER_ID_EMPTY_OBSERVATION_VERSION,
      RG_ID_EMPTY_UNAVAILABLE,RG_ID_EMPTY_NO_READBACK};
  observation.frame=wanted;
  observation.width=capture.info.width;
  observation.height=capture.info.height;
  observation.scene_resource_id=depth.scene_resource_id;
  observation.draw_resource_id=depth.draw_resource_id;
  observation.instrumented_draws=depth.instrumented_draws;
  observation.pre_graph_verified=depth.pre_graph_verified;
  observation.source_observed=depth.source_observed;
  observation.owner_raw=capture.backgroundTags || capture.crowdTags;
  const auto finish=[&](uint32_t reason) {
    observation.reason=reason;
    *out=observation;
    return pixels && reason!=RG_ID_EMPTY_NONE ? RG_E_UNAVAILABLE : 0;
  };
  if (capture.info.tagged_draws) return finish(RG_ID_EMPTY_TAGGED_DRAW);
  // The legacy query must first have validated clear/copy markers, completed
  // the fence and recognized the missing-tag case. A failed arm/copy never
  // acquires this observation, even if a reusable texture exists.
  if (!capture.cleared || !capture.sealed || !capture.reusable || !r.readback ||
      !observation.width || !observation.height || !r.footprint.Footprint.RowPitch)
    return finish(RG_ID_EMPTY_NO_READBACK);
  if (!depth.pre_graph_verified || !depth.source_observed || !depth.scene_resource_id || !capture.sceneDepth ||
      capture.depthSourceConflict || capture.depthSourceRejection || depth.differing_dsv_draws ||
      (depth.instrumented_draws ? depth.draw_resource_id!=depth.scene_resource_id : depth.draw_resource_id!=0))
    return finish(RG_ID_EMPTY_DEPTH_UNVERIFIED);
  if (g_diagnostics.frame!=wanted) return finish(RG_ID_EMPTY_DIAGNOSTICS_UNVERIFIED);
  uint64_t skipped=0;
  for (size_t reason=0;reason<RG_RENDERER_ID_SKIP_COUNT;++reason) {
    for (size_t owner=0;owner<RG_RENDERER_ID_OWNER_COMBINATIONS;++owner) {
      const auto count=g_diagnostics.skips[reason][owner];
      if (count && (!reason || !owner)) return finish(RG_ID_EMPTY_DIAGNOSTICS_UNVERIFIED);
      skipped+=count;
      if (owner&RG_RENDERER_ID_OWNER_NPC) observation.npc_skipped_draws+=count;
      if (owner&RG_RENDERER_ID_OWNER_UNKNOWN) observation.unknown_skipped_draws+=count;
    }
  }
  if (skipped!=capture.info.skipped_draws) return finish(RG_ID_EMPTY_DIAGNOSTICS_UNVERIFIED);
  rg_vram_stats stats{sizeof(stats)};
  if (gpu_assets::vram_stats(&stats,reinterpret_cast<const void*>(&read)) ||
      stats.fence_completed==UINT64_MAX || stats.fence_completed<=wanted) return finish(RG_ID_EMPTY_NO_READBACK);
  const uint64_t rowBytes=uint64_t(observation.width)*sizeof(*pixels);
  if (rowBytes>r.footprint.Footprint.RowPitch ||
      r.footprint.Offset || uint64_t(r.footprint.Footprint.RowPitch)*(observation.height-1)+rowBytes>r.markerOffset)
    return finish(RG_ID_EMPTY_NO_READBACK);
  void* mapped=nullptr;
  const D3D12_RANGE range{0,SIZE_T(r.markerOffset+2*sizeof(Marker))};
  if (FAILED(r.readback->Map(0,&range,&mapped)) || !mapped) return finish(RG_ID_EMPTY_NO_READBACK);
  const auto* data=static_cast<const uint8_t*>(mapped);
  const std::array markers{marker(capture.info,false),marker(capture.info,true)};
  uint32_t reason=std::memcmp(data+r.markerOffset,markers.data(),sizeof(markers)) ? RG_ID_EMPTY_NO_READBACK : RG_ID_EMPTY_NONE;
  for (uint32_t y=0;y<observation.height && !reason;++y) {
    const auto* row=data+uint64_t(y)*r.footprint.Footprint.RowPitch;
    for (uint32_t x=0;x<observation.width;++x) {
      rg_renderer_id_fragment fragment{};
      std::memcpy(&fragment,row+sizeof(fragment)*x,sizeof(fragment));
      if (!count_empty_fragment(observation,fragment)) {reason=RG_ID_EMPTY_INVALID_FRAGMENT;break;}
    }
  }
  if (!reason && observation.positive_pixels) reason=RG_ID_EMPTY_POSITIVE_FRAGMENT;
  if (!reason && pixels) {
    for (uint32_t y=0;y<observation.height;++y)
      std::memcpy(reinterpret_cast<uint8_t*>(pixels)+y*rowBytes,
                  data+uint64_t(y)*r.footprint.Footprint.RowPitch,size_t(rowBytes));
  }
  const D3D12_RANGE noWrite{};
  r.readback->Unmap(0,&noWrite);
  if (!reason) observation.status=RG_ID_EMPTY_OBSERVED;
  return finish(reason);
}

int32_t depth_owner_observation(uint64_t wanted, rg_renderer_id_depth_owner_observation* out,
                                rg_renderer_id_fragment* pixels, uint64_t bytes) {
  const auto& capture = g_capture;
  const auto& diagnostic = capture.depthOwner;
  const auto& r = diagnostic.resources;
  if (!out || out->struct_size != sizeof(*out) || (!pixels && bytes) ||
      (pixels && bytes != uint64_t(diagnostic.info.width)*diagnostic.info.height*sizeof(*pixels))) return RG_E_ARG;
  if (!wanted || wanted != capture.info.frame || wanted != diagnostic.info.frame) return RG_E_UNAVAILABLE;
  auto info = diagnostic.info;
  const auto finish = [&](uint32_t reason) {
    info.reason = reason;
    if (reason == RG_ID_DEPTH_OWNER_NONE) info.status = RG_ID_DEPTH_OWNER_OBSERVED;
    *out = info;
    return pixels && reason != RG_ID_DEPTH_OWNER_NONE ? RG_E_UNAVAILABLE : 0;
  };
  if (!diagnostic.requested) return finish(RG_ID_DEPTH_OWNER_NOT_REQUESTED);
  if (diagnostic.resourceLimit) return finish(RG_ID_DEPTH_OWNER_LIMIT);
  if (!diagnostic.allocated) return finish(info.reason == RG_ID_DEPTH_OWNER_ALLOC ? info.reason : RG_ID_DEPTH_OWNER_NO_READBACK);
  if (!info.graph_verified) return finish(RG_ID_DEPTH_OWNER_GRAPH);
  if (diagnostic.sourceConflict) return finish(RG_ID_DEPTH_OWNER_SOURCE_CONFLICT);
  if (diagnostic.sourceRejected || !diagnostic.sceneDepth || !info.scene_resource_id) return finish(RG_ID_DEPTH_OWNER_SOURCE_MISSING);
  if (!info.instrumented_draws || !info.draw_resource_id) return finish(RG_ID_DEPTH_OWNER_NO_DRAW);
  if (diagnostic.multipleDsv) return finish(RG_ID_DEPTH_OWNER_MULTIPLE_DSV);
  if (info.draw_resource_id != info.scene_resource_id) return finish(RG_ID_DEPTH_OWNER_DSV_MISMATCH);
  if (!diagnostic.cleared || !diagnostic.sealed || !r.readback || !info.width || !info.height)
    return finish(RG_ID_DEPTH_OWNER_NO_READBACK);
  rg_vram_stats stats{sizeof(stats)};
  if (gpu_assets::vram_stats(&stats,reinterpret_cast<const void*>(&read)) ||
      stats.fence_completed == UINT64_MAX || stats.fence_completed <= wanted) return finish(RG_ID_DEPTH_OWNER_NO_READBACK);
  const uint64_t rowBytes = uint64_t(info.width)*sizeof(*pixels);
  if (r.footprint.Offset || rowBytes > r.footprint.Footprint.RowPitch ||
      uint64_t(r.footprint.Footprint.RowPitch)*(info.height-1)+rowBytes > r.markerOffset)
    return finish(RG_ID_DEPTH_OWNER_NO_READBACK);
  void* mapped = nullptr;
  const D3D12_RANGE range{0,SIZE_T(r.markerOffset+2*sizeof(Marker))};
  if (FAILED(r.readback->Map(0,&range,&mapped)) || !mapped) return finish(RG_ID_DEPTH_OWNER_NO_READBACK);
  const auto* data = static_cast<const uint8_t*>(mapped);
  const std::array markers{depth_owner_marker(info,false),depth_owner_marker(info,true)};
  uint32_t reason = std::memcmp(data+r.markerOffset,markers.data(),sizeof(markers)) ?
      RG_ID_DEPTH_OWNER_NO_READBACK : RG_ID_DEPTH_OWNER_NONE;
  for (uint32_t y=0;y<info.height && !reason;++y) {
    const auto* row = data+uint64_t(y)*r.footprint.Footprint.RowPitch;
    for (uint32_t x=0;x<info.width;++x) {
      rg_renderer_id_fragment fragment{};
      std::memcpy(&fragment,row+sizeof(fragment)*x,sizeof(fragment));
      const auto depth = fragment.depth_bits;
      const bool valid = depth == RG_RENDERER_ID_CLEAR_DEPTH_BITS ? fragment.label == 0 :
          (depth & 0x7fffffffu) <= 0x3f800000u && depth <= 0x80000000u &&
          (fragment.label <= capture.labels.size() || fragment.label == Unknown);
      if (!valid) { reason = RG_ID_DEPTH_OWNER_INVALID_FRAGMENT; break; }
    }
  }
  if (!reason && pixels) {
    for (uint32_t y=0;y<info.height;++y)
      std::memcpy(reinterpret_cast<uint8_t*>(pixels)+y*rowBytes,
                  data+uint64_t(y)*r.footprint.Footprint.RowPitch,size_t(rowBytes));
  }
  const D3D12_RANGE noWrite{};
  r.readback->Unmap(0,&noWrite);
  return finish(reason);
}

template<class Row>
int32_t read_diagnostics(uint64_t wanted, rg_renderer_id_diagnostic_info* out,
                         Row* variants, uint32_t capacity) {
  constexpr auto v1Size = offsetof(rg_renderer_id_diagnostic_info, instance_prefix_bytes_avoided);
  constexpr bool v4 = std::is_same_v<Row, rg_renderer_id_skip_variant_v4>;
  constexpr bool v3 = std::is_same_v<Row, rg_renderer_id_skip_variant_v3>;
  constexpr bool extended = v4 || v3;
  if (!out || (out->struct_size != sizeof(*out) && (extended || out->struct_size != v1Size)) ||
      (!variants && capacity)) return RG_E_ARG;
  const auto outputSize = out->struct_size;
  if (!wanted || g_diagnostics.frame != wanted || g_capture.info.frame != wanted ||
      (g_capture.info.status != 3 && g_capture.info.status != 4)) return RG_E_UNAVAILABLE;
  rg_vram_stats stats{sizeof(stats)};
  if (gpu_assets::vram_stats(&stats,reinterpret_cast<const void*>(&diagnostics)) ||
      stats.fence_completed == UINT64_MAX || stats.fence_completed <= wanted) return RG_E_UNAVAILABLE;
  std::memcpy(out, &g_diagnostics, outputSize);
  out->struct_size = outputSize;
  out->version = v4 ? RG_RENDERER_ID_DIAGNOSTIC_V4_VERSION : v3 ? RG_RENDERER_ID_DIAGNOSTIC_VERSION : outputSize == v1Size ? 1u : 2u;
  if (!variants || !g_diagnostics.variant_count) return 0;
  if (capacity < g_diagnostics.variant_count) return RG_E_FULL;
  if constexpr (v4)
    std::copy_n(g_variants->rows.begin(),g_diagnostics.variant_count,variants);
  else if constexpr (v3)
    for (uint32_t i=0;i<g_diagnostics.variant_count;++i) variants[i]=g_variants->rows[i].legacy;
  else
    for (uint32_t i = 0; i < g_diagnostics.variant_count; ++i)
      variants[i] = g_variants->rows[i].legacy.variant;
  return 0;
}

int32_t diagnostics(uint64_t wanted, rg_renderer_id_diagnostic_info* out,
                    rg_renderer_id_skip_variant* variants, uint32_t capacity) {
  return read_diagnostics(wanted,out,variants,capacity);
}

int32_t diagnostics_v3(uint64_t wanted, rg_renderer_id_diagnostic_info* out,
                       rg_renderer_id_skip_variant_v3* variants, uint32_t capacity) {
  return read_diagnostics(wanted,out,variants,capacity);
}

int32_t diagnostics_v4(uint64_t wanted, rg_renderer_id_diagnostic_info* out,
                       rg_renderer_id_skip_variant_v4* variants, uint32_t capacity) {
  return read_diagnostics(wanted,out,variants,capacity);
}

int32_t binding_diagnostics(uint64_t wanted, rg_renderer_id_binding_diagnostics* out) {
  if (!out || out->struct_size != sizeof(*out)) return RG_E_ARG;
  rg_renderer_id_diagnostic_info validated{sizeof(validated)};
  const auto status = diagnostics_v3(wanted,&validated,nullptr,0);
  if (status) return status;
  *out = g_bindingDiagnostics;
  return 0;
}

int32_t preparation_diagnostics(uint64_t wanted, rg_renderer_id_preparation_info* out,
                                rg_renderer_id_preparation_row* rows, uint32_t capacity) {
  if (!out || out->struct_size != sizeof(*out) || (!rows && capacity)) return RG_E_ARG;
  rg_renderer_id_diagnostic_info validated{sizeof(validated)};
  const auto status = diagnostics_v3(wanted,&validated,nullptr,0);
  if (status || g_preparationInfo.frame != wanted) return status ? status : RG_E_UNAVAILABLE;
  *out = g_preparationInfo;
  if (!rows || !out->row_count) return 0;
  if (capacity < out->row_count || !g_variants) return RG_E_FULL;
  for (uint32_t i=0;i<out->row_count;++i) rows[i]=g_variants->preparationRows[i].legacy;
  return 0;
}

int32_t preparation_diagnostics_v2(uint64_t wanted, rg_renderer_id_preparation_info* out,
                                  rg_renderer_id_preparation_row_v2* rows,uint32_t capacity) {
  if (!out || out->struct_size != sizeof(*out) || (!rows && capacity)) return RG_E_ARG;
  rg_renderer_id_diagnostic_info validated{sizeof(validated)};
  const auto status=diagnostics_v3(wanted,&validated,nullptr,0);
  if (status || g_preparationInfo.frame!=wanted) return status ? status : RG_E_UNAVAILABLE;
  *out=g_preparationInfo;
  out->version=RG_RENDERER_ID_PREPARATION_V2_VERSION;
  if (!rows || !out->row_count) return 0;
  if (capacity<out->row_count || !g_variants) return RG_E_FULL;
  std::copy_n(g_variants->preparationRows.begin(),out->row_count,rows);
  return 0;
}

void record_transparent(const rg_renderer_id_transparent_row& row) noexcept {
  record_transparent(rg_renderer_id_transparent_row_v2{row});
}

void record_transparent(const rg_renderer_id_transparent_row_v2& row) noexcept {
  auto& legacy=g_transparentInfo.legacy;
  if (!g_variants || legacy.row_count == g_variants->transparentRows.size()) {
    ++legacy.unlisted_ranges;
    return;
  }
  g_variants->transparentRows[legacy.row_count++] = row;
}

void set_transparent_graph(uint64_t frame,uint32_t status,uint32_t transparent_nodes,uint32_t distortion_nodes) noexcept {
  if (g_transparentInfo.legacy.frame!=frame) return;
  g_transparentInfo.graph_status=status;
  g_transparentInfo.transparent_nodes=transparent_nodes;
  g_transparentInfo.distortion_nodes=distortion_nodes;
}

int32_t transparent_diagnostics(uint64_t wanted, rg_renderer_id_transparent_info* out,
                                rg_renderer_id_transparent_row* rows, uint32_t capacity) {
  if (!out || out->struct_size != sizeof(*out) || (!rows && capacity)) return RG_E_ARG;
  rg_renderer_id_diagnostic_info validated{sizeof(validated)};
  const auto status = diagnostics_v3(wanted,&validated,nullptr,0);
  if (status || g_transparentInfo.legacy.frame != wanted) return status ? status : RG_E_UNAVAILABLE;
  *out = g_transparentInfo.legacy;
  if (!rows || !out->row_count) return 0;
  if (capacity < out->row_count || !g_variants) return RG_E_FULL;
  for(uint32_t i=0;i<out->row_count;++i) rows[i]=g_variants->transparentRows[i].legacy;
  return 0;
}

int32_t transparent_diagnostics_v2(uint64_t wanted, rg_renderer_id_transparent_info_v2* out,
                                   rg_renderer_id_transparent_row_v2* rows,uint32_t capacity) {
  if (!out || out->legacy.struct_size!=sizeof(*out) || (!rows&&capacity)) return RG_E_ARG;
  rg_renderer_id_diagnostic_info validated{sizeof(validated)};
  const auto status=diagnostics_v3(wanted,&validated,nullptr,0);
  if (status || g_transparentInfo.legacy.frame!=wanted) return status?status:RG_E_UNAVAILABLE;
  *out=g_transparentInfo;
  out->legacy.struct_size=sizeof(*out);
  out->legacy.version=RG_RENDERER_ID_TRANSPARENT_V2_VERSION;
  if (!rows||!out->legacy.row_count) return 0;
  if (capacity<out->legacy.row_count||!g_variants) return RG_E_FULL;
  std::copy_n(g_variants->transparentRows.begin(),out->legacy.row_count,rows);
  return 0;
}

void begin_scheduler_capture(uint64_t frame) noexcept {
  g_schedulerInfo={sizeof(g_schedulerInfo),RG_RENDERER_ID_SCHEDULER_VERSION,frame};
  reclaim_sources();
}

void missed_scheduler_capture(uint64_t selected) noexcept {
  if (g_schedulerInfo.frame && selected>g_schedulerInfo.frame) begin_scheduler_capture(selected);
}

void record_replay_wait(ReplayResult result) noexcept {
  if (!g_schedulerInfo.frame) return;
  switch (result) {
    case ReplayResult::Ready: break;
    case ReplayResult::Pending: ++g_schedulerInfo.replay_pending_ranges; break;
    case ReplayResult::QueueLimit: ++g_schedulerInfo.replay_queue_limit_ranges; break;
    case ReplayResult::SourceLimit: ++g_schedulerInfo.replay_source_limit_ranges; break;
    case ReplayResult::Unsupported: ++g_schedulerInfo.replay_unsupported_ranges; break;
    case ReplayResult::Failed: ++g_schedulerInfo.replay_failed_ranges; break;
  }
}

int32_t scheduler_diagnostics(uint64_t wanted,rg_renderer_id_scheduler_info* out) {
  if (!out || out->struct_size!=sizeof(*out)) return RG_E_ARG;
  const auto completed=gpu_assets::completed_frame();
  if (!wanted || g_schedulerInfo.frame!=wanted || completed==UINT64_MAX || completed<=wanted) return RG_E_UNAVAILABLE;
  reclaim_sources();
  std::lock_guard lock(g_jobsMutex);
  *out=g_schedulerInfo;
  out->source_bytes=g_sourceBytes.load();
  out->source_budget=SourceBudget;
  out->source_blobs=g_shaderSources.size();
  out->prewarm_modes=prewarm_mode();
  for (const auto& slot:g_activePipelines)
    if (slot && slot->preparation.load(std::memory_order_acquire)==Preparation::Ready && slot->variant) ++out->active_variants;
  for (const auto& job:g_jobs)
    if (job.kind==JobKind::Id) ++out->queued_id; else ++out->queued_replay;
  if (g_runningPipeline) {
    if (g_runningKind==JobKind::Id) ++out->compiling_id; else ++out->compiling_replay;
    if (g_runningPipeline->orphaned) ++out->orphaned_compiling;
  }
  return 0;
}

ExpectedDraw enter(ExpectedDraw draw) noexcept {
  return std::exchange(t_draw, draw);
}
void leave(ExpectedDraw previous) noexcept { t_draw = previous; }
bool consume(const rg_draw_info& d, const void* list) noexcept {
  const auto* expected = t_draw.draw;
  if (!expected || !list || list != t_draw.list || expected->kind != d.kind || expected->count != d.count ||
      expected->instances != d.instances || expected->start != d.start || expected->base_vertex != d.base_vertex ||
      expected->start_instance != d.start_instance)
    return false;
  t_draw = {};
  return true;
}

} // namespace core::native_id_capture

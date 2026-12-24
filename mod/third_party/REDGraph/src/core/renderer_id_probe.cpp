#include "renderer_id_probe.hpp"

#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <compare>
#include <cstring>
#include <iterator>
#include <map>
#include <unordered_map>
#include <memory>
#include <mutex>
#include <tuple>
#include <vector>

namespace core::renderer_id_probe {
namespace {
constexpr GUID ResourceKey{0xd7018f50, 0x37a7, 0x46c5, {0x87, 0x3e, 0xd4, 0x70, 0xe7, 0xd4, 0x28, 0x50}};
constexpr GUID ResourceLifeKey{0x69da5b3e,0x0b9a,0x43f4,{0x8e,0xee,0x76,0xdc,0x01,0x31,0xec,0xed}};
constexpr size_t DescriptorCapacity = 1024 * 1024;
constexpr size_t HeapCapacity = 4096;
constexpr GUID HeapKey{0x777596a6, 0xaaa2, 0x464e, {0xb7,0x26,0x03,0xdd,0xee,0x73,0x20,0x0d}};
constexpr GUID SrvHeapLifeKey{0xc74208ca,0x4227,0x4bdd,{0xb7,0x58,0x1d,0x5b,0x30,0xed,0x82,0xaf}};
using HeapKeyRange = std::tuple<uintptr_t, D3D12_DESCRIPTOR_HEAP_TYPE, SIZE_T>;
using Alive = std::atomic<bool>;
std::atomic<uint64_t> g_resourceReleases{0};
// The D3D object owns the observer. The registry owns only the lifetime flag,
// so copying descriptors keeps neither the resource nor its device alive.
class LifetimeObserver final : public IUnknown {
public:
  explicit LifetimeObserver(std::shared_ptr<Alive> alive, bool resource = false,bool srvHeap=false)
      : alive_(std::move(alive)), resource_(resource),srvHeap_(srvHeap) {}
  std::shared_ptr<Alive> alive() const { return alive_; }
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** out) override {
    if (!out) return E_POINTER;
    *out = nullptr;
    if (id != __uuidof(IUnknown) && !(resource_ && id == ResourceLifeKey) && !(srvHeap_ && id==SrvHeapLifeKey)) return E_NOINTERFACE;
    *out = static_cast<IUnknown*>(this);
    AddRef();
    return S_OK;
  }
  ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
  ULONG STDMETHODCALLTYPE Release() override {
    const auto refs = --refs_;
    if (!refs) {
      alive_->store(false, std::memory_order_release);
      if (resource_) ++g_resourceReleases;
      delete this;
    }
    return refs;
  }
private:
  std::atomic<ULONG> refs_{1};
  std::shared_ptr<Alive> alive_;
  bool resource_;
  bool srvHeap_;
};
struct DescriptorEntry {
  rg_renderer_probe_view view{};
  std::shared_ptr<Alive> resource;
  uint64_t revision = 0;
  bool live() const { return resource && resource->load(std::memory_order_acquire); }
};
static_assert(sizeof(DescriptorEntry) * DescriptorCapacity <= 72ull * 1024 * 1024);
struct HeapRange {
  SIZE_T start, end;
  UINT stride;
  std::shared_ptr<Alive> alive;
  // Each heap is its own generation. Reusing the address never reuses entries.
  std::vector<DescriptorEntry> entries;
  std::vector<DepthView> depthViews; // DSV only, shares the slot's resource lifetime.
  std::vector<ID3D12Resource*> colorResources; // RTV only, non-owning like DSV.
  uint32_t retained = 0;
  size_t index(SIZE_T handle) const { return (handle - start) / stride; }
  DescriptorEntry& at(SIZE_T handle) { return entries[index(handle)]; }
  const DescriptorEntry& at(SIZE_T handle) const { return entries[index(handle)]; }
};
static_assert(sizeof(DepthView) * DescriptorCapacity <= 40ull * 1024 * 1024);
std::mutex g_descriptorsMutex;
std::map<HeapKeyRange, HeapRange> g_heaps;
rg_renderer_id_descriptor_stats g_descriptorStats{DescriptorCapacity, HeapCapacity};
uint64_t g_resourceId = 0;
uint64_t g_writeRevision = 0;
uint64_t g_heapRegistrations = 0;
uint64_t g_resourceReaped = 0;
std::atomic<bool> g_descriptorLimited{false};

// Slot storage is reserved per live heap. A ring of one million copied SRVs
// has no effect on the separate capacity for original view metadata.
constexpr size_t NoiseHeapLimit=4096,NoiseViewLimit=4096,MaterialViewLimit=65536,DepthViewLimit=16384;
constexpr size_t VisibleSlotLimit=2*1024*1024,CpuSlotLimit=1024*1024;
struct NoiseSlot {
  uint64_t revision=0;
  uint32_t record=0;
  NoiseLookupStatus status=NoiseLookupStatus::SlotUnobserved;
  bool copied=false;
};
static_assert(sizeof(NoiseSlot)==16);
enum class ViewKind : uint8_t { Material, Noise, Depth };
struct NoiseRecord {
  struct CpuHistory {
    uint64_t heapId=0;
    SIZE_T first=0,last=0; // inclusive, same descriptor-token residue
    UINT stride=0;
  };
  NoiseView view;
  uint32_t references=0;
  ViewKind kind=ViewKind::Material;
  bool identityFailed=false,historyLimited=false;
  uintptr_t device=0;
  std::array<CpuHistory,4> history{};
};
static_assert(sizeof(NoiseRecord)*(NoiseViewLimit+MaterialViewLimit+DepthViewLimit)<=24ull*1024*1024);
struct NoiseHeap {
  SIZE_T start,end;
  UINT stride;
  std::shared_ptr<Alive> alive;
  bool visible;
  uintptr_t identity;
  NoiseLookupStatus unavailable=NoiseLookupStatus::RegistryLimit;
  std::vector<NoiseSlot> slots;
  uint64_t id=0;
  SIZE_T prefixEnd=0;
  NoiseSlot& at(SIZE_T handle) { return slots[(handle-start)/stride]; }
};
// CPU handles are opaque tokens with an increment, not a byte-addressed
// allocation. Distinct COM objects and alignment residues must remain distinct.
struct NoiseHeapKey {
  uintptr_t device;
  UINT stride;
  SIZE_T residue,start;
  uintptr_t identity;
  auto operator<=>(const NoiseHeapKey&) const=default;
};
std::map<NoiseHeapKey,NoiseHeap> g_noiseHeaps;
NoiseHeapKey noise_heap_key(uintptr_t dev,UINT stride,SIZE_T start,uintptr_t identity) {
  return {dev,stride,start%stride,start,identity};
}
bool same_noise_group(const NoiseHeapKey& a,const NoiseHeapKey& b) {
  return a.device==b.device && a.stride==b.stride && a.residue==b.residue;
}
// Record IDs never identify a different source. Slots with a retired resource
// retain their old record ID, which resolves to ResourceDead, until overwritten.
std::unordered_map<uint32_t,NoiseRecord> g_noiseRecords;
size_t g_noiseViewCount=0,g_materialViewCount=0,g_depthViewCount=0,g_noiseCpuSlots=0,g_noiseVisibleSlots=0;
uint32_t g_noiseRecordSerial=0;
uint64_t g_noiseRevision=0,g_noiseResourceReaped=0;
uint64_t g_noiseHeapSerial=0;
rg_srv_registry_stats g_srvStats{sizeof(g_srvStats),RG_SRV_REGISTRY_DIAGNOSTIC_VERSION};
rg_srv_registry_stats_v2 g_srvStatsV2{sizeof(g_srvStatsV2),RG_SRV_REGISTRY_DIAGNOSTIC_V2_VERSION};
std::atomic<bool> g_srvSharedSlots{false};
std::atomic<uint64_t> g_srvProvenanceEpoch{0};
void mark_noise_incomplete() {
  if (!g_srvStatsV2.provenance_incomplete) {
    g_srvStatsV2.provenance_incomplete=1;
    ++g_srvProvenanceEpoch;
  }
}
bool pin_descriptor_observer() noexcept {
  static const bool pinned=[] {
    HMODULE module{};
    return GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
        reinterpret_cast<LPCWSTR>(&pin_descriptor_observer), &module) != FALSE;
  }();
  return pinned;
}
size_t& view_count(ViewKind kind) noexcept {
  if (kind==ViewKind::Depth) return g_depthViewCount;
  if (kind==ViewKind::Noise) return g_noiseViewCount;
  return g_materialViewCount;
}
void release_noise_record(uint32_t token) {
  if (!token) return;
  const auto it=g_noiseRecords.find(token);
  if (it==g_noiseRecords.end()) return;
  if (!--it->second.references) {
    --view_count(it->second.kind);
    g_noiseRecords.erase(it);
  }
}
// Rebuilt only on heap insertion or retirement. A handle query ordinarily
// examines a single predecessor; overlapping intervals can require more.
void rebuild_noise_prefixes() {
  NoiseHeapKey prior{};
  SIZE_T end=0;
  for (auto& [key,heap]:g_noiseHeaps) {
    if (!same_noise_group(prior,key)) end=0;
    heap.prefixEnd=end=std::max(end,heap.end);
    prior=key;
  }
}
void reap_noise_heaps() {
  bool changed=false;
  for (auto it=g_noiseHeaps.begin();it!=g_noiseHeaps.end();) {
    if (!it->second.alive->load(std::memory_order_acquire)) {
      auto& heap=it->second;
      for (const auto& slot:heap.slots) release_noise_record(slot.record);
      (heap.visible?g_noiseVisibleSlots:g_noiseCpuSlots)-=heap.slots.size();
      ++g_srvStats.heaps_retired;
      it=g_noiseHeaps.erase(it);
      changed=true;
    } else ++it;
  }
  if (changed) rebuild_noise_prefixes();
}
template<class Visit> void each_noise_heap(uintptr_t dev,UINT stride,SIZE_T handle,bool cpuOnly,Visit visit) {
  if (!dev || !stride) return;
  const auto key=noise_heap_key(dev,stride,handle,UINTPTR_MAX);
  auto upper=g_noiseHeaps.upper_bound(key);
  while (upper!=g_noiseHeaps.begin()) {
    auto it=std::prev(upper);auto& heap=it->second;
    if (!same_noise_group(it->first,key) || heap.prefixEnd<=handle) break;
    if (handle<heap.end && (!cpuOnly || !heap.visible) && heap.alive->load(std::memory_order_acquire))
      visit(heap);
    upper=it;
  }
}
struct NoiseHeapMatch {
  NoiseHeap* heap=nullptr;
  bool ambiguous=false;
};
NoiseHeapMatch noise_heap(uintptr_t dev,UINT stride,SIZE_T handle,bool cpuOnly=false) {
  NoiseHeapMatch match;
  each_noise_heap(dev,stride,handle,cpuOnly,[&](NoiseHeap& heap) {
    if (match.heap) match.ambiguous=true;
    else match.heap=&heap;
  });
  return match;
}
NoiseHeap* exact_noise_heap(uintptr_t dev,UINT stride,SIZE_T handle,const SrvHeapObservation& observed) {
  if (!observed.ready() || dev!=observed.device || stride!=observed.stride || !stride) return nullptr;
  const auto it=g_noiseHeaps.find(noise_heap_key(dev,stride,observed.start,observed.identity));
  if (it==g_noiseHeaps.end()) return nullptr;
  auto& heap=it->second;
  if (heap.alive!=observed.lifetime || !heap.alive->load(std::memory_order_acquire) ||
      handle<heap.start || handle>=heap.end || (handle-heap.start)%stride) return nullptr;
  return &heap;
}
void write_noise(NoiseSlot& target,NoiseLookupStatus status,uint32_t record=0,bool copied=false) {
  if (record) ++g_noiseRecords.find(record)->second.references;
  release_noise_record(target.record);
  target={++g_noiseRevision,record,status,copied};
}
// A raw mutation at an exactly shared token cannot name either heap. Clear
// only those candidate slots, even if a different slot of either heap is valid.
void invalidate_ambiguous_noise(uintptr_t dev,UINT stride,SIZE_T handle) {
  each_noise_heap(dev,stride,handle,false,[&](NoiseHeap& heap) {
    if (!heap.slots.empty()) write_noise(heap.at(handle),NoiseLookupStatus::IdentityFailed);
  });
}

void record_noise_overlap(NoiseHeap& old,const NoiseHeap& added) {
  if (old.end<=added.start || added.end<=old.start) return;
  ++g_srvStatsV2.overlapping_range_pairs;
  const auto begin=std::max(old.start,added.start),end=std::min(old.end,added.end);
  const bool aligned=old.stride==added.stride && old.start%old.stride==added.start%added.stride;
  const uint64_t shared=aligned?(end-begin)/old.stride:0;
  if (shared) {
    g_srvSharedSlots.store(true,std::memory_order_release);
    ++g_srvStatsV2.shared_slot_pairs;g_srvStatsV2.shared_slots+=shared;
    if (!old.slots.empty()) for (SIZE_T address=begin;address<end;address+=old.stride) {
      auto& slot=old.at(address);
      if (slot.revision) {write_noise(slot,NoiseLookupStatus::IdentityFailed);++g_srvStatsV2.overlap_invalidated_slots;}
    }
  } else ++g_srvStatsV2.disjoint_slot_pairs;
  if (g_srvStatsV2.pair_count==RG_SRV_OVERLAP_PAIR_CAPACITY) {++g_srvStatsV2.dropped_pairs;return;}
  auto& out=g_srvStatsV2.pairs[g_srvStatsV2.pair_count++];
  out.existing_heap_id=old.id;out.new_heap_id=added.id;
  out.relative_start_distance=old.start<=added.start?added.start-old.start:old.start-added.start;
  out.interval_overlap_bytes=end-begin;out.shared_slots=shared;
  out.existing_slots=static_cast<uint32_t>((old.end-old.start)/old.stride);
  out.new_slots=static_cast<uint32_t>((added.end-added.start)/added.stride);
  out.stride=old.stride;out.existing_residue=static_cast<uint32_t>(old.start%old.stride);
  out.new_residue=static_cast<uint32_t>(added.start%added.stride);
  out.existing_visible=old.visible;out.new_visible=added.visible;out.new_starts_after_existing=added.start>=old.start;
}
// CPU copies can become sources of further copies even after their original
// slot is overwritten. Retain a bounded conservative history per live view
// record so late heap discovery cannot turn a historical false attribution
// into a supposedly valid visible descriptor. Visible heaps are never copy sources.
void track_noise_cpu_history(NoiseRecord& record,const NoiseHeap& heap,SIZE_T address) {
  if (heap.visible || record.historyLimited) return;
  for (auto& h:record.history) {
    if (h.heapId==heap.id) {
      h.first=std::min(h.first,address);h.last=std::max(h.last,address);return;
    }
    if (!h.heapId) {h={heap.id,address,address,heap.stride};return;}
  }
  record.historyLimited=true;++g_srvStatsV2.provenance_history_limited;
}
void invalidate_late_noise_history(uintptr_t dev,const NoiseHeap& added) {
  for (auto& [id,record]:g_noiseRecords) {
    if (record.identityFailed || record.device!=dev) continue;
    bool intersects=record.historyLimited;
    for (const auto& h:record.history) {
      if (!h.heapId) break;
      // The min/max span may include unused slots. An intersection can only
      // take away a certificate; it never creates one.
      if (h.stride==added.stride && h.first%h.stride==added.start%added.stride &&
          h.first<added.end && added.start<=h.last) {intersects=true;break;}
    }
    if (intersects) {record.identityFailed=true;++g_srvStatsV2.late_conflict_records_invalidated;}
  }
}
void reap_noise_resources() {
  const auto releases=g_resourceReleases.load(std::memory_order_acquire);
  if (g_noiseResourceReaped==releases) return;
  for (auto it=g_noiseRecords.begin();it!=g_noiseRecords.end();) {
    if (!it->second.view.live()) {
      --view_count(it->second.kind);
      it=g_noiseRecords.erase(it);
    } else ++it;
  }
  g_noiseResourceReaped=releases;
}
NoiseLookupStatus noise_slot_status(const NoiseSlot& slot) {
  if (slot.status!=NoiseLookupStatus::Ready) return slot.status;
  const auto it=g_noiseRecords.find(slot.record);
  if (it==g_noiseRecords.end() || !it->second.view.live()) return NoiseLookupStatus::ResourceDead;
  return it->second.identityFailed?NoiseLookupStatus::IdentityFailed:NoiseLookupStatus::Ready;
}
bool valid_texture_view(const D3D12_RESOURCE_DESC& resource,const D3D12_SHADER_RESOURCE_VIEW_DESC& view) {
  if (resource.Dimension!=D3D12_RESOURCE_DIMENSION_TEXTURE2D || resource.SampleDesc.Count!=1 || !resource.MipLevels ||
      view.Format==DXGI_FORMAT_UNKNOWN) return false;
  if (view.ViewDimension==D3D12_SRV_DIMENSION_TEXTURE2D) {
    const auto& d=view.Texture2D;
    return resource.DepthOrArraySize==1 && d.MostDetailedMip<resource.MipLevels && d.MipLevels &&
        (d.MipLevels==UINT_MAX || d.MipLevels<=resource.MipLevels-d.MostDetailedMip);
  }
  if (view.ViewDimension==D3D12_SRV_DIMENSION_TEXTURE2DARRAY) {
    const auto& d=view.Texture2DArray;
    return d.MostDetailedMip<resource.MipLevels && d.MipLevels &&
        (d.MipLevels==UINT_MAX || d.MipLevels<=resource.MipLevels-d.MostDetailedMip) &&
        d.ArraySize && d.FirstArraySlice<resource.DepthOrArraySize && d.ArraySize<=resource.DepthOrArraySize-d.FirstArraySlice;
  }
  return false;
}

bool depth_srv_candidate(const D3D12_RESOURCE_DESC& resource,const D3D12_SHADER_RESOURCE_VIEW_DESC& view) noexcept {
  // Protect the small set of native depth views from material registry pressure.
  // Each consumer still checks its exact format, component mapping and state.
  if (view.ViewDimension!=D3D12_SRV_DIMENSION_TEXTURE2D ||
      (view.Format!=DXGI_FORMAT_R32_FLOAT && view.Format!=DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS) ||
      view.Texture2D.MostDetailedMip || (view.Texture2D.MipLevels!=1 && view.Texture2D.MipLevels!=UINT_MAX) ||
      view.Texture2D.PlaneSlice || view.Texture2D.ResourceMinLODClamp!=0) return false;
  return resource.MipLevels==1 && (resource.Format==DXGI_FORMAT_R32_FLOAT || resource.Format==DXGI_FORMAT_R32_TYPELESS ||
      resource.Format==DXGI_FORMAT_D32_FLOAT || resource.Format==DXGI_FORMAT_R32G8X24_TYPELESS ||
      resource.Format==DXGI_FORMAT_D32_FLOAT_S8X24_UINT);
}

std::mutex g_traceMutex;
std::atomic<uint64_t> g_frame{0};
std::vector<rg_renderer_probe_draw> g_draws;
std::vector<instance_mask::DepthTraceGraphNode> g_nodes;
uint64_t g_signature = 0, g_numDraws = 0;
bool g_frozen = false;
constexpr std::array<uint64_t, RG_RENDERER_PROBE_REED_MESH_COUNT> ReedMeshes{
    5733928648861003869ull, 1085232170880071657ull};
std::array<std::array<std::atomic<uint64_t>, 3>, ReedMeshes.size()> g_meshCounts{};

static_assert(2ull * RG_RENDERER_PROBE_DRAW_CAPACITY * sizeof(rg_renderer_probe_draw) +
    2ull * instance_mask::DepthTraceGraphCapacity * sizeof(instance_mask::DepthTraceGraphNode) <= 8ull * 1024 * 1024);

rg_renderer_id_descriptor_counts& counts(D3D12_DESCRIPTOR_HEAP_TYPE type) {
  return type == D3D12_DESCRIPTOR_HEAP_TYPE_RTV ? g_descriptorStats.rtv : g_descriptorStats.dsv;
}

bool tracked(D3D12_DESCRIPTOR_HEAP_TYPE type) {
  return type == D3D12_DESCRIPTOR_HEAP_TYPE_RTV || type == D3D12_DESCRIPTOR_HEAP_TYPE_DSV;
}

auto retire_heap(std::map<HeapKeyRange, HeapRange>::iterator heap) {
  auto& stats = counts(std::get<1>(heap->first));
  ++stats.heaps_retired;
  --stats.live_heaps;
  stats.live_entries -= heap->second.retained;
  stats.allocated_slots -= static_cast<uint32_t>(heap->second.entries.size());
  return g_heaps.erase(heap);
}

void reap_heaps() {
  for (auto it = g_heaps.begin(); it != g_heaps.end();) {
    if (!it->second.alive->load(std::memory_order_acquire)) it = retire_heap(it);
    else ++it;
  }
}

void reap_resources() {
  const auto releases = g_resourceReleases.load(std::memory_order_acquire);
  if (releases == g_resourceReaped) return;
  for (auto& [key, heap] : g_heaps) {
    if (!heap.retained) continue;
    auto& stats = counts(std::get<1>(key));
    for (size_t i = 0; i < heap.entries.size(); ++i) {
      auto& entry = heap.entries[i];
      if (entry.resource && !entry.live()) {
        entry = {};
        if (!heap.depthViews.empty()) heap.depthViews[i] = {};
        if (!heap.colorResources.empty()) heap.colorResources[i] = nullptr;
        --heap.retained;
        --stats.live_entries;
      }
    }
  }
  g_resourceReaped = releases;
}

HeapRange* find_heap(uintptr_t dev, D3D12_DESCRIPTOR_HEAP_TYPE type, SIZE_T handle) {
  if (!dev || !handle) return nullptr;
  const auto upper = g_heaps.upper_bound({dev,type,handle});
  if (upper == g_heaps.begin()) return nullptr;
  const auto found = std::prev(upper);
  const auto [owner, heapType, start] = found->first;
  auto& heap = found->second;
  if (owner != dev || heapType != type || handle >= heap.end || (handle - start) % heap.stride)
    return nullptr;
  return heap.alive->load(std::memory_order_acquire) ? &heap : nullptr;
}

rg_renderer_probe_view view_info(ID3D12Resource* resource, rg_renderer_id_descriptor_counts& stats) {
  rg_renderer_probe_view info{};
  if (!resource) return info;
  uint64_t id = 0;
  UINT bytes = sizeof(id);
  if (FAILED(resource->GetPrivateData(ResourceKey, &bytes, &id)) || bytes != sizeof(id) || !id) {
    id = ++g_resourceId;
    if (FAILED(resource->SetPrivateData(ResourceKey, sizeof(id), &id))) {
      ++stats.resource_identity_errors;
      g_descriptorLimited = true;
      id = 0;
    }
  }
  const auto desc = resource->GetDesc();
  info.resource_id = id;
  info.width = desc.Width;
  info.height = desc.Height;
  info.format = desc.Format;
  info.samples = desc.SampleDesc.Count;
  info.mip = info.first_slice = info.slices = info.plane = UINT32_MAX;
  return info;
}

std::shared_ptr<Alive> resource_lifetime(ID3D12Resource* resource) {
  // The private interface is held by the resource; GetPrivateData AddRefs it.
  // Query our private interface identifier before accessing the shared flag.
  Microsoft::WRL::ComPtr<IUnknown> observer;
  UINT bytes = sizeof(IUnknown*);
  if (SUCCEEDED(resource->GetPrivateData(ResourceLifeKey, &bytes, observer.GetAddressOf())) &&
      bytes == sizeof(IUnknown*) && observer) {
    Microsoft::WRL::ComPtr<IUnknown> own;
    if (SUCCEEDED(observer->QueryInterface(ResourceLifeKey, reinterpret_cast<void**>(own.GetAddressOf()))))
      return static_cast<LifetimeObserver*>(own.Get())->alive();
    return {};
  }
  auto alive = std::make_shared<Alive>(true);
  observer.Attach(new LifetimeObserver(alive, true));
  if (FAILED(resource->SetPrivateDataInterface(ResourceLifeKey, observer.Get()))) return {};
  return alive;
}

void erase(HeapRange& heap, SIZE_T handle, rg_renderer_id_descriptor_counts& stats) {
  auto& entry = heap.at(handle);
  if (entry.resource) {
    --heap.retained;
    --stats.live_entries;
  }
  entry = {};
  entry.revision = ++g_writeRevision;
  if (!heap.depthViews.empty()) heap.depthViews[heap.index(handle)] = {};
  if (!heap.colorResources.empty()) heap.colorResources[heap.index(handle)] = nullptr;
}

void save(HeapRange& heap, SIZE_T handle, DescriptorEntry info,
          rg_renderer_id_descriptor_counts& stats, DepthView depth = {}, ID3D12Resource* color = nullptr) {
  if (!heap.alive->load(std::memory_order_acquire) || !info.view.resource_id || !info.live()) return;
  info.revision = heap.at(handle).revision;
  heap.at(handle) = std::move(info);
  if (!heap.depthViews.empty()) heap.depthViews[heap.index(handle)] = depth;
  if (!heap.colorResources.empty()) heap.colorResources[heap.index(handle)] = color;
  ++heap.retained;
  ++stats.live_entries;
  stats.peak_entries = (std::max)(stats.peak_entries, stats.live_entries);
}

void save_resource(HeapRange& heap, SIZE_T handle, const rg_renderer_probe_view& info,
                   ID3D12Resource* resource, rg_renderer_id_descriptor_counts& stats, DepthView depth = {}) {
  if (!info.resource_id) return;
  auto alive = resource_lifetime(resource);
  if (!alive) {
    ++stats.resource_identity_errors;
    g_descriptorLimited = true;
    return;
  }
  save(heap, handle, {info, std::move(alive)}, stats, depth, resource);
}

void find_color(uintptr_t device, Targets& out, UINT slot, SIZE_T handle) {
  const auto* heap = find_heap(device,D3D12_DESCRIPTOR_HEAP_TYPE_RTV,handle);
  if (!heap) return;
  out.heapMask |= 1u << slot;
  if (const auto& entry = heap->at(handle); entry.live()) {
    out.color[slot] = entry.view;
    out.colorRevision[slot] = entry.revision;
    out.knownMask |= 1u << slot;
    if (!heap->colorResources.empty()) {
      out.boundColors[slot]={heap->colorResources[heap->index(handle)],entry.resource};
      if (!slot) out.boundColor0=out.boundColors[0];
    }
  }
}

void find_depth(uintptr_t device, Targets& out, SIZE_T handle) {
  const auto* heap = find_heap(device,D3D12_DESCRIPTOR_HEAP_TYPE_DSV,handle);
  if (!heap) return;
  out.depthHeapKnown = true;
  if (const auto& entry = heap->at(handle); entry.live()) {
    out.depth = entry.view;
    out.depthRevision = entry.revision;
    out.boundDepth = {heap->depthViews[heap->index(handle)], entry.resource};
  }
}

} // namespace

Microsoft::WRL::ComPtr<ID3D12Device> command_device(ID3D12GraphicsCommandList* list) {
  Microsoft::WRL::ComPtr<ID3D12Device> device;
  if (!list) return device;
  Microsoft::WRL::ComPtr<IUnknown> base;
  if (SUCCEEDED(list->QueryInterface(StreamlineBaseInterface,reinterpret_cast<void**>(base.GetAddressOf()))) && base) {
    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> native;
    if (SUCCEEDED(base.As(&native))) native->GetDevice(IID_PPV_ARGS(&device));
  } else {
    list->GetDevice(IID_PPV_ARGS(&device));
  }
  return device;
}
uintptr_t device_identity(ID3D12Device* device) noexcept {
  Microsoft::WRL::ComPtr<IUnknown> identity;
  if (device) device->QueryInterface(IID_PPV_ARGS(&identity));
  return reinterpret_cast<uintptr_t>(identity.Get());
}

uintptr_t srv_device_identity(ID3D12Device* device) noexcept {
  if (!device) return 0;
  Microsoft::WRL::ComPtr<IUnknown> base;
  const HRESULT hr=device->QueryInterface(StreamlineBaseInterface,reinterpret_cast<void**>(base.GetAddressOf()));
  if (hr==E_NOINTERFACE) return device_identity(device);
  Microsoft::WRL::ComPtr<ID3D12Device> native;
  return SUCCEEDED(hr) && base && SUCCEEDED(base.As(&native))?device_identity(native.Get()):0;
}

uint64_t resource_identity(ID3D12Resource* resource) noexcept {
  std::lock_guard lock(g_descriptorsMutex);
  return view_info(resource,g_descriptorStats.dsv).resource_id;
}

SrvHeapObservation observe_srv_heap(ID3D12Device* device,ID3D12DescriptorHeap* heap,SrvHeapOrigin origin) noexcept {
  const auto index=static_cast<uint32_t>(origin);
  std::lock_guard lock(g_descriptorsMutex);
  ++g_srvStats.registration_attempts[index];
  const bool relevantHeap=heap && heap->GetDesc().Type==D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
  const auto fail=[origin,relevantHeap](uint64_t& counter,NoiseLookupStatus status) {
    ++counter;
    if (origin!=SrvHeapOrigin::BoundHeap || relevantHeap) mark_noise_incomplete();
    return SrvHeapObservation{{},status};
  };
  if (!heap || !device) return fail(g_srvStats.registration_invalid,NoiseLookupStatus::HeapUnknown);
  const auto desc=heap->GetDesc();
  if (desc.Type!=D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV || !desc.NumDescriptors)
    return fail(g_srvStats.registration_invalid,NoiseLookupStatus::HeapUnknown);
  const auto dev=srv_device_identity(device);
  if (!dev) return fail(g_srvStats.registration_device_unknown,NoiseLookupStatus::DeviceUnknown);
  Microsoft::WRL::ComPtr<ID3D12Device> owner;
  if (FAILED(heap->GetDevice(IID_PPV_ARGS(&owner))) || srv_device_identity(owner.Get())!=dev)
    return fail(g_srvStats.registration_owner_mismatch,NoiseLookupStatus::IdentityFailed);
  Microsoft::WRL::ComPtr<IUnknown> identity;
  if (FAILED(heap->QueryInterface(IID_PPV_ARGS(&identity))) || !identity)
    return fail(g_srvStats.registration_identity_failed,NoiseLookupStatus::IdentityFailed);
  const auto start=heap->GetCPUDescriptorHandleForHeapStart().ptr;
  const auto stride=owner->GetDescriptorHandleIncrementSize(desc.Type);
  if (!start || !stride || stride!=device->GetDescriptorHandleIncrementSize(desc.Type) || desc.NumDescriptors>(SIZE_MAX-start)/stride)
    return fail(g_srvStats.registration_invalid,NoiseLookupStatus::HeapUnknown);
  const bool visible=(desc.Flags&D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE)!=0;
  const SIZE_T end=start+SIZE_T(desc.NumDescriptors)*stride;
  const auto heapIdentity=reinterpret_cast<uintptr_t>(identity.Get());
  const auto key=noise_heap_key(dev,stride,start,heapIdentity);
  auto& used=visible?g_noiseVisibleSlots:g_noiseCpuSlots;
  const auto limit=visible?VisibleSlotLimit:CpuSlotLimit;
  const auto reserve=[&](NoiseHeap& range) {
    if (desc.NumDescriptors>limit-used) {
      ++g_srvStats.registration_slot_limit;
      return;
    }
    try { range.slots.resize(desc.NumDescriptors); }
    catch (...) { ++g_srvStats.registration_allocation_failed; }
    used+=range.slots.size();
  };
  try {
    // A wrapper may present a different IUnknown pointer for the same actual
    // D3D object. Only our private, live observer on that object can establish
    // that both interfaces share a heap generation. Equal handles alone cannot.
    std::shared_ptr<Alive> marker;
    Microsoft::WRL::ComPtr<IUnknown> privateObserver,ownObserver;
    UINT bytes=sizeof(IUnknown*);
    if (SUCCEEDED(heap->GetPrivateData(SrvHeapLifeKey,&bytes,privateObserver.GetAddressOf())) &&
        bytes==sizeof(IUnknown*) && privateObserver &&
        SUCCEEDED(privateObserver->QueryInterface(SrvHeapLifeKey,reinterpret_cast<void**>(ownObserver.GetAddressOf()))) && ownObserver)
      marker=static_cast<LifetimeObserver*>(ownObserver.Get())->alive();
    auto exact=g_noiseHeaps.find(key);
    if (marker && (exact==g_noiseHeaps.end() || exact->second.alive!=marker)) {
      auto sameMarker=std::find_if(g_noiseHeaps.begin(),g_noiseHeaps.end(),[&](const auto& entry){return entry.second.alive==marker;});
      if (sameMarker!=g_noiseHeaps.end()) {
        exact=sameMarker;
        if (exact->first.device==dev && exact->second.start==start && exact->second.end==end && exact->second.stride==stride && exact->second.visible==visible)
          ++g_srvStatsV2.heap_marker_aliases;
      }
    }
    if (exact!=g_noiseHeaps.end() && exact->second.alive->load(std::memory_order_acquire) &&
        exact->second.alive==marker && exact->first.device==dev && exact->second.start==start &&
        exact->second.end==end && exact->second.stride==stride && exact->second.visible==visible) {
      auto& range=exact->second;
      ++g_srvStats.existing_heaps[index];
      if (range.slots.empty() && range.unavailable==NoiseLookupStatus::RegistryLimit) {
        reap_noise_heaps();
        reserve(range);
        if (!range.slots.empty()) ++g_srvStats.slots_recovered;
      }
      return {range.alive,range.slots.empty()?range.unavailable:NoiseLookupStatus::Ready,dev,range.identity,start,stride};
    }
    reap_noise_heaps();
    bool shared=false;
    for (const auto& [otherKey,old]:g_noiseHeaps) {
      if (otherKey.device!=dev) continue;
      if (old.identity==heapIdentity || (marker && old.alive==marker)) {
        ++g_srvStatsV2.heap_identity_changes;
        mark_noise_incomplete();
        return fail(g_srvStats.registration_identity_failed,NoiseLookupStatus::IdentityFailed);
      }
      if (old.stride!=stride) {
        ++g_srvStatsV2.stride_mismatches;
        mark_noise_incomplete();
        return fail(g_srvStats.registration_identity_failed,NoiseLookupStatus::IdentityFailed);
      }
      shared|=old.start%stride==start%stride && old.start<end && start<old.end;
    }
    const auto untrackable=[&](uint64_t& counter,NoiseLookupStatus status) {
      // We cannot maintain ownership of an actual heap without a lifetime
      // record. Never claim that a remaining raw handle uniquely identifies
      // its storage in such a session.
      mark_noise_incomplete();
      if (shared) ++g_srvStatsV2.untrackable_overlaps;
      return fail(counter,status);
    };
    if (g_noiseHeaps.size()>=NoiseHeapLimit) return untrackable(g_srvStats.registration_heap_limit,NoiseLookupStatus::RegistryLimit);
    if (!pin_descriptor_observer()) return untrackable(g_srvStats.registration_observer_failed,NoiseLookupStatus::IdentityFailed);
    auto alive=std::make_shared<Alive>(true);
    Microsoft::WRL::ComPtr<IUnknown> observer;
    observer.Attach(new LifetimeObserver(alive,false,true));
    if (FAILED(heap->SetPrivateDataInterface(SrvHeapLifeKey,observer.Get())))
      return untrackable(g_srvStats.registration_observer_failed,NoiseLookupStatus::IdentityFailed);
    auto [it,inserted]=g_noiseHeaps.emplace(key,NoiseHeap{start,end,stride,alive,visible,heapIdentity});
    if (!inserted) return untrackable(g_srvStats.registration_identity_failed,NoiseLookupStatus::IdentityFailed);
    it->second.id=++g_noiseHeapSerial;
    if (origin!=SrvHeapOrigin::Creation) {
      invalidate_late_noise_history(dev,it->second);
      ++g_srvProvenanceEpoch;
    }
    for (auto& [otherKey,old]:g_noiseHeaps)
      if (otherKey.device==dev && &old!=&it->second && old.alive->load(std::memory_order_acquire))
        record_noise_overlap(old,it->second);
    rebuild_noise_prefixes();
    ++g_srvStats.heaps_registered[index];
    reserve(it->second);
    return {alive,it->second.slots.empty()?it->second.unavailable:NoiseLookupStatus::Ready,dev,heapIdentity,start,stride};
  } catch (...) {
    mark_noise_incomplete();
    return fail(g_srvStats.registration_allocation_failed,NoiseLookupStatus::RegistryLimit);
  }
}

void register_heap(ID3D12Device* device, ID3D12DescriptorHeap* heap) noexcept {
  if (!device || !heap) return;
  const auto desc = heap->GetDesc();
  if (desc.Type==D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV) {
    observe_srv_heap(device,heap,SrvHeapOrigin::Creation);
    return;
  }
  // A heap can outlive logical Unload; its observer code must stay mapped.
  const bool modulePinned=pin_descriptor_observer();
  if (!tracked(desc.Type)) return;
  const auto start = heap->GetCPUDescriptorHandleForHeapStart().ptr;
  const auto stride = device->GetDescriptorHandleIncrementSize(desc.Type);
  const auto dev = device_identity(device);
  std::lock_guard lock(g_descriptorsMutex);
  auto& stats = counts(desc.Type);
  if (!(++g_heapRegistrations % 64) || g_heaps.size() == HeapCapacity) reap_heaps();
  if (g_heaps.size() == HeapCapacity) {
    ++stats.heap_limit;
    g_descriptorLimited = true;
    return;
  }
  if (!modulePinned || !dev || !start || !stride || !desc.NumDescriptors ||
      desc.NumDescriptors > (SIZE_MAX - start) / stride) {
    ++stats.heap_errors;
    g_descriptorLimited = true;
    return;
  }
  const SIZE_T end = start + SIZE_T(desc.NumDescriptors) * stride;
  const HeapKeyRange key{dev,desc.Type,start};
  auto it = g_heaps.lower_bound(key);
  if (it != g_heaps.begin()) {
    auto prev = std::prev(it);
    if (std::get<0>(prev->first) == dev && std::get<1>(prev->first) == desc.Type &&
        prev->second.end > start) it = prev;
  }
  while (it != g_heaps.end() && std::get<0>(it->first) == dev &&
         std::get<1>(it->first) == desc.Type && std::get<2>(it->first) < end) {
    if (it->second.alive->load(std::memory_order_acquire)) {
      ++stats.heap_errors;
      g_descriptorLimited = true;
      return;
    }
    it = retire_heap(it);
  }
  // Reserve the entire live heap's address range once. Descriptor creation and
  // copies into any of these slots can then never run out of registry entries.
  if (desc.NumDescriptors > DescriptorCapacity - stats.allocated_slots) reap_heaps();
  if (desc.NumDescriptors > DescriptorCapacity - stats.allocated_slots) {
    ++stats.entry_limit;
    g_descriptorLimited = true;
    return;
  }
  try {
    auto alive = std::make_shared<Alive>(true);
    Microsoft::WRL::ComPtr<IUnknown> observer;
    observer.Attach(new LifetimeObserver(alive));
    HeapRange range{start, end, stride, std::move(alive), std::vector<DescriptorEntry>(desc.NumDescriptors)};
    if (desc.Type == D3D12_DESCRIPTOR_HEAP_TYPE_DSV) range.depthViews.resize(desc.NumDescriptors);
    if (desc.Type == D3D12_DESCRIPTOR_HEAP_TYPE_RTV) range.colorResources.resize(desc.NumDescriptors);
    if (SUCCEEDED(heap->SetPrivateDataInterface(HeapKey, observer.Get()))) {
      g_heaps.emplace(key, std::move(range));
      ++stats.heaps_observed;
      ++stats.live_heaps;
      stats.allocated_slots += desc.NumDescriptors;
      return;
    }
  } catch (...) { ++stats.observation_errors; }
  ++stats.heap_errors;
  g_descriptorLimited = true;
}

void device_hooks_ready(bool early) noexcept {
  std::lock_guard lock(g_descriptorsMutex);
  g_descriptorStats.device_hooks_ready = 1;
  ++g_descriptorStats.device_hook_tables;
  if (early) g_descriptorStats.early_device_observed = 1;
}

void device_hooks_failed() noexcept {
  std::lock_guard lock(g_descriptorsMutex);
  ++g_descriptorStats.device_hook_failures;
}

void srv_device_observation_failed() noexcept {
  std::lock_guard lock(g_descriptorsMutex);
  mark_noise_incomplete();
}

void device_dispatch_status(uint32_t status) noexcept {
  std::lock_guard lock(g_descriptorsMutex);
  g_descriptorStats.device_dispatch_status = status;
}

rg_renderer_id_descriptor_stats descriptor_stats() noexcept {
  std::lock_guard lock(g_descriptorsMutex);
  reap_heaps();
  reap_resources();
  return g_descriptorStats;
}

void describe(ID3D12Device* device, ID3D12Resource* resource, const D3D12_RENDER_TARGET_VIEW_DESC* view,
              D3D12_CPU_DESCRIPTOR_HANDLE handle) noexcept {
  const auto identity = device_identity(device);
  std::lock_guard lock(g_descriptorsMutex);
  auto& stats = g_descriptorStats.rtv;
  ++stats.writes;
  auto* heap = find_heap(identity,D3D12_DESCRIPTOR_HEAP_TYPE_RTV,handle.ptr);
  if (!heap) { ++stats.untracked_heap_writes; return; }
  erase(*heap, handle.ptr, stats);
  if (!resource) return;
  try {
    auto info = view_info(resource, stats);
    if (view) {
      info.format = view->Format == DXGI_FORMAT_UNKNOWN ? info.format : view->Format;
      info.dimension = view->ViewDimension;
      switch (view->ViewDimension) {
        case D3D12_RTV_DIMENSION_TEXTURE2D:
          info.mip = view->Texture2D.MipSlice; info.first_slice = 0; info.slices = 1; info.plane = view->Texture2D.PlaneSlice;
          break;
        case D3D12_RTV_DIMENSION_TEXTURE2DARRAY:
          info.mip = view->Texture2DArray.MipSlice; info.first_slice = view->Texture2DArray.FirstArraySlice;
          info.slices = view->Texture2DArray.ArraySize; info.plane = view->Texture2DArray.PlaneSlice;
          break;
        case D3D12_RTV_DIMENSION_TEXTURE2DMS:
          info.mip = 0; info.first_slice = 0; info.slices = 1; info.plane = 0;
          break;
        case D3D12_RTV_DIMENSION_TEXTURE2DMSARRAY:
          info.mip = 0; info.first_slice = view->Texture2DMSArray.FirstArraySlice;
          info.slices = view->Texture2DMSArray.ArraySize; info.plane = 0;
          break;
        default: break;
      }
    }
    save_resource(*heap, handle.ptr, info, resource, stats);
  } catch (...) { ++stats.observation_errors; g_descriptorLimited = true; }
}

void describe(ID3D12Device* device, ID3D12Resource* resource, const D3D12_DEPTH_STENCIL_VIEW_DESC* view,
              D3D12_CPU_DESCRIPTOR_HANDLE handle) noexcept {
  const auto identity = device_identity(device);
  std::lock_guard lock(g_descriptorsMutex);
  auto& stats = g_descriptorStats.dsv;
  ++stats.writes;
  auto* heap = find_heap(identity,D3D12_DESCRIPTOR_HEAP_TYPE_DSV,handle.ptr);
  if (!heap) { ++stats.untracked_heap_writes; return; }
  erase(*heap, handle.ptr, stats);
  if (!resource) return;
  try {
    auto info = view_info(resource, stats);
    if (view) {
      info.format = view->Format == DXGI_FORMAT_UNKNOWN ? info.format : view->Format;
      info.dimension = view->ViewDimension;
      switch (view->ViewDimension) {
        case D3D12_DSV_DIMENSION_TEXTURE2D:
          info.mip = view->Texture2D.MipSlice; info.first_slice = 0; info.slices = 1;
          break;
        case D3D12_DSV_DIMENSION_TEXTURE2DARRAY:
          info.mip = view->Texture2DArray.MipSlice; info.first_slice = view->Texture2DArray.FirstArraySlice;
          info.slices = view->Texture2DArray.ArraySize;
          break;
        case D3D12_DSV_DIMENSION_TEXTURE2DMS:
          info.mip = 0; info.first_slice = 0; info.slices = 1;
          break;
        case D3D12_DSV_DIMENSION_TEXTURE2DMSARRAY:
          info.mip = 0; info.first_slice = view->Texture2DMSArray.FirstArraySlice;
          info.slices = view->Texture2DMSArray.ArraySize;
          break;
        default: break;
      }
    }
    save_resource(*heap, handle.ptr, info, resource, stats, view ? DepthView{resource, *view} : DepthView{});
  } catch (...) { ++stats.observation_errors; g_descriptorLimited = true; }
}

void copy(uintptr_t device, D3D12_DESCRIPTOR_HEAP_TYPE type, SIZE_T dst, SIZE_T src) noexcept {
  if (!tracked(type)) return;
  std::lock_guard lock(g_descriptorsMutex);
  auto& stats = counts(type);
  ++stats.writes;
  auto* target = find_heap(device,type,dst);
  if (!target) { ++stats.untracked_heap_writes; return; }
  const auto* source = find_heap(device,type,src);
  DescriptorEntry info;
  DepthView depth;
  ID3D12Resource* color = nullptr;
  if (source) {
    info = source->at(src);
    if (!source->depthViews.empty()) depth = source->depthViews[source->index(src)];
    if (!source->colorResources.empty()) color = source->colorResources[source->index(src)];
  }
  erase(*target,dst,stats);
  if (!info.live()) { ++stats.unknown_copy_sources; return; }
  try {
    save(*target,dst,std::move(info),stats,depth,color);
  } catch (...) { ++stats.observation_errors; g_descriptorLimited = true; }
}

void describe_noise(ID3D12Device* device,ID3D12Resource* resource,const D3D12_SHADER_RESOURCE_VIEW_DESC* view,
                    D3D12_CPU_DESCRIPTOR_HANDLE handle,const SrvHeapObservation* verifiedDestination) noexcept {
  const auto dev=srv_device_identity(device);
  const auto stride=device?device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV):0;
  std::lock_guard lock(g_descriptorsMutex);
  ++g_srvStats.srv_writes;
  if (!dev || !stride) mark_noise_incomplete();
  if (g_srvStatsV2.provenance_incomplete) {++g_srvStats.untracked_srv_writes;return;}
  const auto match=noise_heap(dev,stride,handle.ptr);
  auto* heap=match.heap;
  if (match.ambiguous) ++g_srvStatsV2.ambiguous_writes;
  if (match.ambiguous || verifiedDestination) {
    heap=verifiedDestination?exact_noise_heap(dev,stride,handle.ptr,*verifiedDestination):nullptr;
    if (heap) ++g_srvStatsV2.verified_write_destinations;
    else invalidate_ambiguous_noise(dev,stride,handle.ptr);
  }
  if (!heap || heap->slots.empty()) { ++g_srvStats.untracked_srv_writes;return; }
  auto& slot=heap->at(handle.ptr);
  write_noise(slot,NoiseLookupStatus::ViewRejected);
  if (!resource || !view || (view->ViewDimension!=D3D12_SRV_DIMENSION_TEXTURE2D &&
      view->ViewDimension!=D3D12_SRV_DIMENSION_TEXTURE2DARRAY)) return;
  const auto desc=resource->GetDesc();
  if (!valid_texture_view(desc,*view)) return;
  const bool noise=view->ViewDimension==D3D12_SRV_DIMENSION_TEXTURE2DARRAY && desc.Width==64 && desc.Height==64 &&
      view->Texture2DArray.MostDetailedMip==0 && view->Texture2DArray.ArraySize>=64;
  const auto kind=noise?ViewKind::Noise:depth_srv_candidate(desc,*view)?ViewKind::Depth:ViewKind::Material;
  auto& count=view_count(kind);
  const auto limit=kind==ViewKind::Noise?NoiseViewLimit:kind==ViewKind::Depth?DepthViewLimit:MaterialViewLimit;
  if (count>=limit) reap_noise_resources();
  if (count>=limit || g_noiseRecordSerial==UINT32_MAX) {
    if (kind==ViewKind::Depth && count>=limit) ++g_srvStatsV2.depth_view_limit_hits;
    slot.status=NoiseLookupStatus::RegistryLimit;return;
  }
  slot.status=NoiseLookupStatus::IdentityFailed;
  try {
    Microsoft::WRL::ComPtr<ID3D12Device> owner;
    if (FAILED(resource->GetDevice(IID_PPV_ARGS(&owner))) || srv_device_identity(owner.Get())!=dev) return;
    uint64_t id=0;UINT bytes=sizeof(id);
    if (FAILED(resource->GetPrivateData(ResourceKey,&bytes,&id)) || bytes!=sizeof(id) || !id) {
      id=++g_resourceId;
      if (FAILED(resource->SetPrivateData(ResourceKey,sizeof(id),&id))) return;
    }
    NoiseView observed{resource,id,0,*view,resource_lifetime(resource)};
    if (!observed.live()) return;
    observed.sourceRevision=slot.revision;
    const uint32_t token=++g_noiseRecordSerial;
    NoiseRecord record{std::move(observed),1,kind};
    record.device=dev;track_noise_cpu_history(record,*heap,handle.ptr);
    g_noiseRecords.emplace(token,std::move(record));
    ++count;
    slot.record=token;slot.status=NoiseLookupStatus::Ready;
    ++g_srvStats.srv_writes_ready;
  } catch (...) { slot.status=NoiseLookupStatus::RegistryLimit; }
}
void forget_noise(ID3D12Device* device,D3D12_CPU_DESCRIPTOR_HANDLE handle) noexcept {
  const auto dev=srv_device_identity(device);
  const auto stride=device?device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV):0;
  std::lock_guard lock(g_descriptorsMutex);
  ++g_srvStats.invalidating_writes;
  if (!dev || !stride) mark_noise_incomplete();
  if (g_srvStatsV2.provenance_incomplete) {++g_srvStats.untracked_invalidations;return;}
  const auto match=noise_heap(dev,stride,handle.ptr);
  if (match.ambiguous) {
    ++g_srvStatsV2.ambiguous_writes;++g_srvStats.untracked_invalidations;
    invalidate_ambiguous_noise(dev,stride,handle.ptr);return;
  }
  if (auto* heap=match.heap;heap && !heap->slots.empty())
    write_noise(heap->at(handle.ptr),NoiseLookupStatus::ViewRejected);
  else ++g_srvStats.untracked_invalidations;
}
void copy_noise(ID3D12Device* device,UINT nd,const D3D12_CPU_DESCRIPTOR_HANDLE* dst,const UINT* dn,
                UINT ns,const D3D12_CPU_DESCRIPTOR_HANDLE* src,const UINT* sn,const SrvHeapObservation* verifiedDestination) noexcept {
  if (!device || !dst) return;
  const auto dev=srv_device_identity(device);
  const auto stride=device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
  std::lock_guard lock(g_descriptorsMutex);
  if (!dev || !stride) {++g_srvStats.copy_device_unknown;mark_noise_incomplete();return;}
  uint64_t destinations=0,sources=0;
  for (UINT d=0;d<nd;++d) destinations+=dn?dn[d]:1;
  if (src) for (UINT s=0;s<ns;++s) sources+=sn?sn[s]:1;
  if (g_srvStatsV2.provenance_incomplete) {
    g_srvStats.copied_slots+=destinations;g_srvStats.copy_destinations_unknown+=destinations;
    g_srvStats.copy_source_status[static_cast<uint32_t>(NoiseLookupStatus::IdentityFailed)]+=destinations;
    return;
  }
  const bool countsMatch=destinations==sources && src;
  UINT s=0,offset=0;
  for (UINT d=0;d<nd;++d) for (UINT i=0;i<(dn?dn[d]:1);++i) {
    ++g_srvStats.copied_slots;
    while (s<ns && offset>=(sn?sn[s]:1)) { ++s; offset=0; }
    NoiseLookupStatus status=NoiseLookupStatus::CopySourceUnknown;
    uint32_t record=0;
    if (countsMatch && s<ns && offset<=(SIZE_MAX-src[s].ptr)/stride) {
      const SIZE_T from=src[s].ptr+SIZE_T(offset)*stride;
      // D3D12 CopyDescriptors sources are CPU-only. A numerically identical
      // shader-visible token must not make a valid CPU source ambiguous.
      const auto match=noise_heap(dev,stride,from,true);
      if (match.ambiguous) {
        ++g_srvStatsV2.ambiguous_copy_sources;status=NoiseLookupStatus::IdentityFailed;
      } else if (auto* source=match.heap;source) {
        if (source->slots.empty()) status=source->unavailable;
        else {
          const auto& slot=source->at(from);
          status=noise_slot_status(slot);
          if (status==NoiseLookupStatus::Ready) record=slot.record;
          if (status==NoiseLookupStatus::SlotUnobserved) status=NoiseLookupStatus::CopySourceUnknown;
        }
      }
    }
    if (s<ns) ++offset;
    ++g_srvStats.copy_source_status[static_cast<uint32_t>(status)];
    if (status==NoiseLookupStatus::CopySourceUnknown) ++g_srvStats.copy_sources_unknown;
    if (i>(SIZE_MAX-dst[d].ptr)/stride) {++g_srvStats.copy_destinations_unknown;continue;}
    const SIZE_T address=dst[d].ptr+SIZE_T(i)*stride;
    const auto match=noise_heap(dev,stride,address);
    auto* target=match.heap;
    if (match.ambiguous) ++g_srvStatsV2.ambiguous_copy_destinations;
    if (match.ambiguous || verifiedDestination) {
      // A verified allocator destination identifies the only mutated heap,
      // even if the same token also names the CPU copy source.
      target=verifiedDestination?exact_noise_heap(dev,stride,address,*verifiedDestination):nullptr;
      if (target) ++g_srvStatsV2.verified_copy_destinations;
      else invalidate_ambiguous_noise(dev,stride,address);
    }
    if (target && !target->slots.empty()) {
      if (record) track_noise_cpu_history(g_noiseRecords.find(record)->second,*target,address);
      write_noise(target->at(address),status,record,true);
      if (status==NoiseLookupStatus::Ready) ++g_srvStats.copied_slots_ready;
    } else ++g_srvStats.copy_destinations_unknown;
  }
}
namespace {
enum class ViewRequirement { Any, Noise, Depth };
NoiseView lookup_noise(ID3D12Device* device,D3D12_CPU_DESCRIPTOR_HANDLE handle,NoiseLookupStatus* status,ViewRequirement requirement,
                       ID3D12DescriptorHeap* boundHeap) noexcept {
  SrvHeapObservation observed;
  if (boundHeap) observed=observe_srv_heap(device,boundHeap,SrvHeapOrigin::BoundHeap);
  const auto dev=srv_device_identity(device);
  const auto stride=device?device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV):0;
  std::lock_guard lock(g_descriptorsMutex);
  const auto fail=[status](NoiseLookupStatus reason) {
    ++g_srvStats.lookup_status[static_cast<uint32_t>(reason)];
    if (status) *status=reason;
    return NoiseView{};
  };
  if (!dev) return fail(NoiseLookupStatus::DeviceUnknown);
  if (g_srvStatsV2.provenance_incomplete) return fail(NoiseLookupStatus::IdentityFailed);
  if (requirement==ViewRequirement::Depth && !boundHeap) return fail(NoiseLookupStatus::HeapUnknown);
  if (boundHeap && !observed.ready()) return fail(observed.status==NoiseLookupStatus::Ready?NoiseLookupStatus::IdentityFailed:observed.status);
  NoiseHeap* heap=nullptr;
  if (boundHeap) {
    // The exact heap from the graphics binding owns this observation, even
    // if another live heap's numeric CPU interval intersects it.
    heap=exact_noise_heap(dev,stride,handle.ptr,observed);
    if (!heap || !heap->visible) return fail(NoiseLookupStatus::IdentityFailed);
  } else {
    const auto match=noise_heap(dev,stride,handle.ptr);
    if (match.ambiguous) {++g_srvStatsV2.ambiguous_unbound_lookups;return fail(NoiseLookupStatus::IdentityFailed);}
    heap=match.heap;
    if (!heap) return fail(NoiseLookupStatus::HeapUnknown);
  }
  if (heap->slots.empty()) return fail(heap->unavailable);
  const auto& slot=heap->at(handle.ptr);
  const auto reason=noise_slot_status(slot);
  if (reason!=NoiseLookupStatus::Ready) return fail(reason);
  const auto& source=g_noiseRecords.find(slot.record)->second;
  if ((requirement==ViewRequirement::Noise && source.kind!=ViewKind::Noise) ||
      (requirement==ViewRequirement::Depth && source.kind!=ViewKind::Depth)) return fail(NoiseLookupStatus::ViewRejected);
  NoiseView view=source.view;
  view.revision=slot.revision;view.copyObserved=slot.copied;view.shaderVisible=heap->visible;
  ++g_srvStats.lookup_status[static_cast<uint32_t>(NoiseLookupStatus::Ready)];
  if (status) *status=NoiseLookupStatus::Ready;
  return view;
}
} // namespace
NoiseView noise_view(ID3D12Device* device,D3D12_CPU_DESCRIPTOR_HANDLE handle,NoiseLookupStatus* status,ID3D12DescriptorHeap* boundHeap) noexcept {
  return lookup_noise(device,handle,status,ViewRequirement::Noise,boundHeap);
}
NoiseView material_view(ID3D12Device* device,D3D12_CPU_DESCRIPTOR_HANDLE handle,NoiseLookupStatus* status,ID3D12DescriptorHeap* boundHeap) noexcept {
  return lookup_noise(device,handle,status,ViewRequirement::Any,boundHeap);
}
NoiseView depth_srv_view(ID3D12Device* device,D3D12_CPU_DESCRIPTOR_HANDLE handle,ID3D12DescriptorHeap* boundHeap,NoiseLookupStatus* status) noexcept {
  return lookup_noise(device,handle,status,ViewRequirement::Depth,boundHeap);
}
BoundDepth depth_view(ID3D12GraphicsCommandList* list, D3D12_CPU_DESCRIPTOR_HANDLE handle) noexcept {
  const auto device = command_device(list);
  const auto identity = device_identity(device.Get());
  std::lock_guard lock(g_descriptorsMutex);
  const auto* heap = find_heap(identity,D3D12_DESCRIPTOR_HEAP_TYPE_DSV,handle.ptr);
  if (!heap || !heap->at(handle.ptr).live() || heap->depthViews.empty()) return {};
  return {heap->depthViews[heap->index(handle.ptr)], heap->at(handle.ptr).resource};
}

Targets targets(ID3D12GraphicsCommandList* list, UINT count, const D3D12_CPU_DESCRIPTOR_HANDLE* color,
                BOOL contiguous, const D3D12_CPU_DESCRIPTOR_HANDLE* depth) noexcept {
  if (count > 8 || (count && !color)) return {};
  Targets out;
  out.kind = 1;
  out.count = count;
  out.hasDepth = depth != nullptr;
  const auto device = command_device(list);
  const UINT stride = contiguous && count > 1 && device
      ? device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV) : 0;
  const auto identity = device_identity(device.Get());
  out.rangeKnown = !contiguous || count <= 1 || stride;
  std::lock_guard lock(g_descriptorsMutex);
  for (UINT i = 0; i < count; ++i) {
    if (contiguous && i && !stride) break;
    find_color(identity,out,i,contiguous ? color->ptr + SIZE_T(i) * stride : color[i].ptr);
  }
  if (depth) find_depth(identity,out,depth->ptr);
  return out;
}

Targets targets(ID3D12GraphicsCommandList* list, UINT count, const D3D12_RENDER_PASS_RENDER_TARGET_DESC* color,
                const D3D12_RENDER_PASS_DEPTH_STENCIL_DESC* depth) noexcept {
  if (count > 8 || (count && !color)) return {};
  Targets out;
  out.kind = 2;
  out.count = count;
  out.hasDepth = depth != nullptr;
  const auto device = command_device(list);
  const auto identity = device_identity(device.Get());
  std::lock_guard lock(g_descriptorsMutex);
  for (UINT i = 0; i < count; ++i) find_color(identity,out,i,color[i].cpuDescriptor.ptr);
  if (depth) find_depth(identity,out,depth->cpuDescriptor.ptr);
  return out;
}

void clear_descriptors() noexcept {
  std::lock_guard lock(g_descriptorsMutex);
  g_heaps.clear();
  g_noiseHeaps.clear();g_noiseRecords.clear();
  g_noiseViewCount=g_materialViewCount=g_depthViewCount=g_noiseCpuSlots=g_noiseVisibleSlots=0;
  g_srvStats={sizeof(g_srvStats),RG_SRV_REGISTRY_DIAGNOSTIC_VERSION};
  g_srvStatsV2={sizeof(g_srvStatsV2),RG_SRV_REGISTRY_DIAGNOSTIC_V2_VERSION};
  g_srvSharedSlots=false;++g_srvProvenanceEpoch;
  g_descriptorStats = {DescriptorCapacity, HeapCapacity};
  g_heapRegistrations = 0;
  g_resourceReaped = g_resourceReleases.load(std::memory_order_acquire);
  g_descriptorLimited = false;
}

void srv_engine_layout_verified(bool verified) noexcept {
  std::lock_guard lock(g_descriptorsMutex);
  g_srvStats.engine_layout_verified=verified;
}
void srv_engine_pool_status(uint32_t pool,uint32_t status) noexcept {
  std::lock_guard lock(g_descriptorsMutex);
  if (pool<2) g_srvStats.engine_pool_status[pool]=status;
}

namespace {
void snapshot_srv_stats(rg_srv_registry_stats& stats) {
  reap_noise_heaps();reap_noise_resources();
  stats=g_srvStats;
  for (const auto& [key,heap]:g_noiseHeaps) {
    if (!heap.alive->load(std::memory_order_acquire)) continue;
    if (heap.visible) ++stats.visible_heaps;else ++stats.cpu_heaps;
  }
  stats.cpu_slots=g_noiseCpuSlots;stats.visible_slots=g_noiseVisibleSlots;
  stats.noise_views=g_noiseViewCount;stats.material_views=g_materialViewCount;
}
}
int32_t srv_registry_diagnostics(rg_srv_registry_stats* stats) noexcept {
  if (!stats || stats->struct_size<sizeof(*stats)) return RG_E_ARG;
  std::lock_guard lock(g_descriptorsMutex);
  snapshot_srv_stats(*stats);
  return 0;
}
int32_t srv_registry_diagnostics_v2(rg_srv_registry_stats_v2* stats) noexcept {
  if (!stats || stats->struct_size<sizeof(*stats)) return RG_E_ARG;
  std::lock_guard lock(g_descriptorsMutex);
  snapshot_srv_stats(g_srvStatsV2.legacy);
  g_srvStatsV2.provenance_epoch=g_srvProvenanceEpoch.load(std::memory_order_acquire);
  g_srvStatsV2.depth_views=g_depthViewCount;
  g_srvStatsV2.depth_view_limit=DepthViewLimit;
  *stats=g_srvStatsV2;
  return 0;
}
bool srv_shared_slots_observed() noexcept { return g_srvSharedSlots.load(std::memory_order_acquire); }
bool srv_destination_conflict(const SrvHeapObservation& expected,SIZE_T first,UINT count) noexcept {
  if (!srv_shared_slots_observed() || !expected.ready() || !expected.device || !expected.stride || !count ||
      count-1>(SIZE_MAX-first)/expected.stride) return false;
  const auto last=first+SIZE_T(count-1)*expected.stride;
  std::lock_guard lock(g_descriptorsMutex);
  if (g_srvStatsV2.provenance_incomplete) return false;
  const auto* target=exact_noise_heap(expected.device,expected.stride,first,expected);
  if (!target || last>=target->end) return false;
  // Both ends have the target residue. Any intersecting live interval in
  // this group therefore contains at least one actual destination slot.
  const auto key=noise_heap_key(expected.device,expected.stride,last,UINTPTR_MAX);
  auto upper=g_noiseHeaps.upper_bound(key);
  while (upper!=g_noiseHeaps.begin()) {
    auto it=std::prev(upper);auto& heap=it->second;
    if (!same_noise_group(it->first,key) || heap.prefixEnd<=first) break;
    if (&heap!=target && heap.end>first && heap.alive->load(std::memory_order_acquire)) return true;
    upper=it;
  }
  return false;
}
uint64_t srv_provenance_epoch() noexcept { return g_srvProvenanceEpoch.load(std::memory_order_acquire); }

void arm(uint64_t frame) noexcept {
  std::lock_guard lock(g_traceMutex);
  g_draws.clear();
  g_nodes.clear();
  g_signature = g_numDraws = 0;
  g_frozen = false;
  try { g_draws.reserve(RG_RENDERER_PROBE_DRAW_CAPACITY); } catch (...) {}
  g_frame = frame;
}

void cancel() noexcept {
  std::lock_guard lock(g_traceMutex);
  g_frame = 0;
  std::vector<rg_renderer_probe_draw>().swap(g_draws);
  std::vector<instance_mask::DepthTraceGraphNode>().swap(g_nodes);
}

bool active(uint64_t frame) noexcept {
  const auto armed = current_frame();
  return armed && (!frame || armed == frame);
}
uint64_t current_frame() noexcept { return g_frame.load(); }

void graph(uint64_t frame, uint64_t signature,
           std::span<const instance_mask::DepthTraceGraphNode> nodes) noexcept {
  std::lock_guard lock(g_traceMutex);
  if (!active(frame) || g_frozen || !signature || nodes.size() > instance_mask::DepthTraceGraphCapacity) return;
  try {
    g_nodes.assign(nodes.begin(), nodes.end());
    g_signature = signature;
  } catch (...) { g_nodes.clear(); }
}

bool unique_node(uint64_t frame, const void* node, const char* name) {
  if (!node) return false;
  std::lock_guard lock(g_traceMutex);
  return active(frame) && g_signature && std::any_of(g_nodes.begin(), g_nodes.end(), [&](const auto& entry) {
    return entry.object == node && entry.data.unique && std::strcmp(entry.data.name, name) == 0;
  });
}

void draw(uint64_t frame, const void* node, rg_renderer_probe_draw row) noexcept {
  std::lock_guard lock(g_traceMutex);
  if (!active(frame) || g_frozen) return;
  ++g_numDraws;
  if (g_draws.size() >= std::min<size_t>(RG_RENDERER_PROBE_DRAW_CAPACITY, g_draws.capacity())) return;
  row.graph_node = row.submission_rank = row.member_order = UINT32_MAX;
  if (node) {
    const auto found = std::find_if(g_nodes.begin(), g_nodes.end(),
        [node](const auto& entry) { return entry.object == node && entry.data.unique; });
    if (found != g_nodes.end()) {
      row.graph_node = found->data.graph_node;
      row.submission_rank = found->data.submission_rank;
      row.member_order = found->data.member_order;
    }
  }
  g_draws.push_back(row);
}

int32_t snapshot(uint64_t frame, rg_renderer_probe_info* info, rg_renderer_probe_draw* rows, uint32_t capacity) {
  if (!frame || !info || info->struct_size < sizeof(*info) || (capacity && !rows)) return RG_E_ARG;
  std::lock_guard lock(g_traceMutex);
  if (!active(frame)) return RG_E_UNAVAILABLE;
  *info = {sizeof(*info), RG_RENDERER_PROBE_VERSION};
  info->frame = frame;
  info->graph_signature = g_signature;
  info->graph_nodes_available = static_cast<uint32_t>(g_nodes.size());
  info->descriptor_tracking_limited = g_descriptorLimited;
  info->observed_draws = g_numDraws;
  info->draw_count = static_cast<uint32_t>(std::min<size_t>(g_draws.size(), capacity));
  info->dropped_draws = g_numDraws - info->draw_count;
  if (info->draw_count) std::copy_n(g_draws.begin(), info->draw_count, rows);
  for (size_t i = 0; i < ReedMeshes.size(); ++i)
    info->reed_meshes[i] = {ReedMeshes[i], g_meshCounts[i][0], g_meshCounts[i][1], g_meshCounts[i][2]};
  g_frozen = true;
  return 0;
}

void mesh_event(uint64_t mesh, MeshEvent event) noexcept {
  for (size_t i = 0; i < ReedMeshes.size(); ++i)
    if (ReedMeshes[i] == mesh) g_meshCounts[i][static_cast<size_t>(event)].fetch_add(1, std::memory_order_relaxed);
}
} // namespace core::renderer_id_probe

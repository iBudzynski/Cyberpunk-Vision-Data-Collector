#include "core/native_id_capture.hpp"
#include "../../../src/instanced_crowd_catalog.hpp"
#include <array>
#include <cstdlib>

using namespace core::native_id_capture;

int main() {
  constexpr auto high = RG_RENDERER_ID_BACKGROUND_TAG_BIT | 19u;
  constexpr auto largest = UINT32_MAX-1u;
  constexpr uint32_t depth = 0x3f123456;
  constexpr auto crowd = high|RG_RENDERER_ID_CROWD_TAG_BIT;
  const std::array<rg_renderer_id_fragment,7> original{{
    {0,RG_RENDERER_ID_CLEAR_DEPTH_BITS}, {0,depth}, {3,depth},
    {UINT32_MAX,depth}, {high,depth}, {largest,depth}, {crowd,depth}}};
  const std::array<uint32_t,7> oldLabels{0,0,3,UINT32_MAX,0,0,0};
  if(is_crowd_tag(high)||is_crowd_tag(UINT32_MAX)||is_crowd_tag(3)||!is_crowd_tag(crowd) ||
    (crowd&RG_RENDERER_ID_OWNER_TAG_ID_MASK)!=19u)return EXIT_FAILURE;
  for (size_t i=0;i<original.size();++i) {
    if (normalize_background_tag(original[i].label)!=oldLabels[i]) return EXIT_FAILURE;
    const auto legacy = normalize_fragment(original[i],false,false);
    if (legacy.label!=oldLabels[i] || legacy.depth_bits!=(i==0?0:depth)) return EXIT_FAILURE;
    const auto raw = normalize_fragment(original[i],true,false);
    if (raw.label!=oldLabels[i] || raw.depth_bits!=original[i].depth_bits) return EXIT_FAILURE;
    const auto ownerRaw = normalize_fragment(original[i],true,true);
    if (ownerRaw.label!=original[i].label || ownerRaw.depth_bits!=original[i].depth_bits) return EXIT_FAILURE;
  }
  using namespace cvdc::instanced_crowd;
  const Key gold{0xc129803bb96cf946ull,0xdf34a57f635886bfull,0xb0ed0e2ac8cb8b03ull,
    0x41ae81f2a5a0d174ull,0xe6a7e706b7af70c4ull};
  if (!std::is_sorted(Catalog.begin(),Catalog.end()) || std::adjacent_find(Catalog.begin(),Catalog.end())!=Catalog.end() ||
      !Contains(gold)) return EXIT_FAILURE;
  auto wrong=gold;wrong.mesh^=1u;if(Contains(wrong))return EXIT_FAILURE;
  wrong=gold;wrong.animations^=1u;if(Contains(wrong))return EXIT_FAILURE;
  wrong=gold;wrong.sample^=1u;if(Contains(wrong))return EXIT_FAILURE;
  wrong=gold;wrong.sourceName^=1u;if(Contains(wrong))return EXIT_FAILURE;
  wrong=gold;wrong.ownerClass^=1u;if(Contains(wrong))return EXIT_FAILURE;
  return EXIT_SUCCESS;
}

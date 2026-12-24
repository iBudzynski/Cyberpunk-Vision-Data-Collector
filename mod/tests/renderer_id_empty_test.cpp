#include "core/native_id_capture.hpp"
#include "renderer_id_empty.hpp"

#include <iostream>
#include <string_view>

int main()
{
    using core::native_id_capture::count_empty_fragment;
    unsigned checks=0;
    const auto require=[&](bool value, std::string_view message) {
        ++checks;
        if (!value) {std::cerr << "FAIL: " << message << '\n';return false;}
        return true;
    };
    bool passed=true;
    rg_renderer_id_empty_observation raw{};
    raw.owner_raw=1;
    passed &= require(count_empty_fragment(raw,{0,RG_RENDERER_ID_CLEAR_DEPTH_BITS}),"clear fragment");
    passed &= require(count_empty_fragment(raw,{0,0x3f000000u}),"ordinary background");
    passed &= require(count_empty_fragment(raw,{RG_RENDERER_ID_BACKGROUND_TAG_BIT|3u,0x3f800000u}),"actual background tag");
    passed &= require(count_empty_fragment(raw,{UINT32_MAX,0x3e000000u}),"unknown ownership");
    passed &= require(raw.clear_pixels==1 && raw.background_pixels==2 && raw.unknown_pixels==1 && !raw.positive_pixels,
                      "raw counts distinguish clear, background and unknown");
    passed &= require(!count_empty_fragment(raw,{UINT32_MAX,RG_RENDERER_ID_CLEAR_DEPTH_BITS}),"invalid unknown clear sentinel");
    passed &= require(!count_empty_fragment(raw,{RG_RENDERER_ID_BACKGROUND_TAG_BIT,0x3f800000u}),"background owner tag must have identity");
    passed &= require(!count_empty_fragment(raw,{0,0x7fc00000u}),"invalid depth NaN");
    passed &= require(!count_empty_fragment(raw,{0,0xbf800000u}),"invalid negative depth");
    passed &= require(count_empty_fragment(raw,{1,0x3f000000u}) && raw.positive_pixels==1,"positive fragment remains positive");
    raw.owner_raw=0;
    passed &= require(!count_empty_fragment(raw,{RG_RENDERER_ID_BACKGROUND_TAG_BIT|3u,0x3f800000u}),"owner tags require raw mode");

    rg_renderer_id_empty_observation observed{};
    observed.status=RG_ID_EMPTY_OBSERVED;
    observed.unknown_pixels=17; // Preserve unknown labels in an observed, partially covered empty result.
    const auto policy=[&](bool complete=true,bool stable=true,uint32_t owner=0,bool truncated=false,
                          bool replay=true,uint64_t visible=0,uint64_t ambiguous=0,uint64_t skipped=0,
                          bool ownerObserved=true,bool hasTargets=true) {
        return cvdc::EmptyRendererIdPolicy(observed,complete,stable,ownerObserved,hasTargets,owner,truncated,replay,visible,ambiguous,skipped);
    };
    const auto retry=[&](bool complete=true,bool stable=false,uint32_t owner=0,bool truncated=false,
                         bool replay=true,uint64_t visible=0,uint64_t ambiguous=0,uint64_t skipped=0,bool ownerObserved=true) {
        return cvdc::RetryUnstableEmptyRendererId(observed,complete,stable,ownerObserved,owner,truncated,replay,visible,ambiguous,skipped);
    };
    passed &= require(!policy(),"verified independent empty result accepted");
    const auto unstablePolicy=policy(true,false);
    passed &= require(retry() && unstablePolicy && std::string_view(unstablePolicy)=="registry_unverified",
                      "complete unstable registry requests fresh observation and still rejects current frame");
    passed &= require(!retry(false) && !retry(true,true),"incomplete arm or already stable registry cannot request registry retry");
    observed.positive_pixels=1;
    passed &= require(policy()!=nullptr,"positive original fragment rejects");
    passed &= require(!retry(),"registry retry requires no positive original fragment");
    observed.positive_pixels=0;
    passed &= require(policy(false)!=nullptr && policy(true,false)!=nullptr,"complete and stable registry required");
    passed &= require(policy(true,true,RG_IM_CAPTURE_ERROR)!=nullptr && policy(true,true,0,true)!=nullptr,"owner coverage failures reject");
    passed &= require(policy(true,true,0,false,true,0,0,0,false)!=nullptr,"missing owner observation in the same frame rejects");
    passed &= require(policy(true,true,0,false,false)!=nullptr,"missing replay rejects");
    passed &= require(policy(true,true,0,false,true,1)!=nullptr,"visible replay rejects");
    passed &= require(policy(true,true,0,false,true,0,1)!=nullptr,"ambiguous replay rejects");
    passed &= require(policy(true,true,0,false,true,0,0,1)!=nullptr,"skipped replay rejects");
    passed &= require(!retry(true,false,RG_IM_CAPTURE_ERROR) && !retry(true,false,0,true) &&
        !retry(true,false,0,false,true,0,0,0,false),"registry retry requires complete same-frame owner observation");
    passed &= require(!retry(true,false,0,false,false) && !retry(true,false,0,false,true,1) &&
        !retry(true,false,0,false,true,0,1) && !retry(true,false,0,false,true,0,0,1),
        "registry retry requires a complete empty independent replay");
    observed.npc_skipped_draws=1;
    passed &= require(policy()!=nullptr,"known skipped NPC draw rejects");
    passed &= require(!retry(),"registry retry cannot substitute for missing known NPC draws");
    observed.npc_skipped_draws=0;
    observed.unknown_skipped_draws=1;
    passed &= require(policy()!=nullptr,"unknown skipped draw with possible NPC rejects");
    const auto unknownPolicy=policy();
    passed &= require(retry() && policy(true,false)!=nullptr && unknownPolicy && std::string_view(unknownPolicy)=="unknown_draw_with_npc_candidates",
                      "unknown skipped owners may disappear on fresh observation but still block acceptance with NPC candidates");
    passed &= require(!policy(true,true,0,false,true,0,0,0,true,false),"unknown background remains partial when registry is empty");
    observed.unknown_skipped_draws=0;
    observed.status=RG_ID_EMPTY_UNAVAILABLE;observed.reason=RG_ID_EMPTY_NO_READBACK;
    passed &= require(policy()!=nullptr,"missing readback cannot produce zeros");
    passed &= require(!retry(),"missing GPU observation cannot be reclassified as registry churn");
    std::cout << checks << " empty renderer ID checks, " << (passed?"passed":"failed") << '\n';
    return passed?0:1;
}

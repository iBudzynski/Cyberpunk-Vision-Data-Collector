#pragma once

#include <rg_host.h>

namespace cvdc
{
constexpr bool EmptyRendererIdRawObserved(const rg_renderer_id_empty_observation& observation) noexcept
{
    return observation.status==RG_ID_EMPTY_OBSERVED && observation.reason==RG_ID_EMPTY_NONE && !observation.positive_pixels;
}

constexpr const char* EmptyRendererIdIndependentPolicy(const rg_renderer_id_empty_observation& observation,
    bool ownerObserved, uint32_t ownerStatus, bool truncated, bool replayAvailable, uint64_t replayVisible,
    uint64_t replayAmbiguous, uint64_t replaySkipped) noexcept
{
    if (!ownerObserved || ownerStatus || truncated) return "owner_observation_incomplete";
    if (!replayAvailable || replayVisible || replayAmbiguous) return "replay_unavailable_or_nonempty";
    if (observation.npc_skipped_draws || replaySkipped) return "known_npc_draw_skipped";
    return nullptr;
}

// The raw observation says whether the GPU buffer was read correctly. The
// separate replay/registry checks determine if it can serve as an empty NPC
// annotation. Unclassified background and clear pixels still imply partial
// coverage, exactly as with a nonempty renderer ID image.
constexpr const char* EmptyRendererIdPolicy(const rg_renderer_id_empty_observation& observation,
    bool registryComplete, bool registryStable, bool ownerObserved, bool hasNpcTargets, uint32_t ownerStatus, bool truncated,
    bool replayAvailable, uint64_t replayVisible, uint64_t replayAmbiguous, uint64_t replaySkipped) noexcept
{
    if (!EmptyRendererIdRawObserved(observation)) return "raw_observation_unavailable";
    if (!registryComplete || !registryStable) return "registry_unverified";
    if (const auto restriction=EmptyRendererIdIndependentPolicy(observation,ownerObserved,ownerStatus,truncated,
        replayAvailable,replayVisible,replayAmbiguous,replaySkipped)) return restriction;
    if (hasNpcTargets && observation.unknown_skipped_draws) return "unknown_draw_with_npc_candidates";
    return nullptr;
}

// Request a fresh observation when the armed registry was complete but changed
// before readback. A later frame may also resolve unclassified skipped owners.
// Acceptance of that new frame must run the full policy again.
constexpr bool RetryUnstableEmptyRendererId(const rg_renderer_id_empty_observation& observation,
    bool registryComplete, bool registryStable, bool ownerObserved, uint32_t ownerStatus, bool truncated,
    bool replayAvailable, uint64_t replayVisible, uint64_t replayAmbiguous, uint64_t replaySkipped) noexcept
{
    return registryComplete && !registryStable && EmptyRendererIdRawObserved(observation) &&
        !EmptyRendererIdIndependentPolicy(observation,ownerObserved,ownerStatus,truncated,
            replayAvailable,replayVisible,replayAmbiguous,replaySkipped);
}
}

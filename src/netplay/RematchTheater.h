#pragma once

#include <cstdint>

#include "input/InputActions.h"

namespace qnetplay {

struct RematchTheaterObserved {
    uint32_t scene = 0;
    uint32_t sceneNext = 0;
    uint32_t formationRow = 0;
    int32_t matchSub = 0;
    uint32_t formationActive = 0;
    uint32_t loserSide = 0;
    uint32_t vacancyMask = 0;
    uint32_t continueOwner = 0;
    uint32_t continueTimer = 0;
    uint32_t committedCpuMask = 0;
};

constexpr uint32_t kRematchTheaterNoOwner = 0xFFFFFFFFu;

inline bool rematchTheaterHumanVersusHuman(const RematchTheaterObserved& o) {
    return o.formationActive == 1u && o.committedCpuMask == 0u;
}

// vacancyMask == 0 is not a cpu check: 0x6236CC is zeroed by match init in every mode
inline bool rematchTheaterDoorwayEligible(const RematchTheaterObserved& o) {
    return o.scene == 2u
        && (o.sceneNext == 3u || o.sceneNext == 2u)
        && (o.formationRow == 1u || o.formationRow == 2u)
        && o.matchSub == 5
        && o.formationActive == 1u
        && o.loserSide <= 1u
        && o.vacancyMask == 0u
        && o.continueOwner == kRematchTheaterNoOwner
        && o.continueTimer > 60u
        && rematchTheaterHumanVersusHuman(o);
}

struct RematchTheaterFlipPlan {
    uint32_t formationRow = 0;
    int32_t matchSub = 0;
    uint32_t sceneNext = 0;
    uint32_t vacancyMask = 0;
};

inline RematchTheaterFlipPlan rematchTheaterFlipPlan(
    const RematchTheaterObserved& o) {
    RematchTheaterFlipPlan plan{};
    plan.formationRow = 0u;
    plan.matchSub = 2;
    plan.sceneNext = 2u;
    plan.vacancyMask = o.vacancyMask | (1u << (o.loserSide & 1u));
    return plan;
}

inline bool rematchTheaterFlippedStateSane(const RematchTheaterObserved& o,
                                           uint32_t flippedLoserSide) {
    return o.scene == 2u
        && o.sceneNext == 2u
        && o.formationRow == 0u
        && o.matchSub == 2
        && o.formationActive == 1u
        && o.continueOwner == kRematchTheaterNoOwner
        && ((o.vacancyMask >> (flippedLoserSide & 1u)) & 1u) == 1u
        && o.continueTimer > 60u;
}

// mask every button bit: a leaked confirm edge reaches the native arcade machine
inline uint32_t rematchTheaterLocalFeed(uint32_t sampledLogicalMask,
                                        bool locallyReady) {
    if (locallyReady) return 0u;
    return sampledLogicalMask & qinput::kLogicalDirectionMask;
}

inline bool rematchTheaterCursorIsYes(uint32_t promptCursor) {
    return promptCursor == 0u;
}

inline bool rematchTheaterFallbackCursorToggles(uint32_t previousMask,
                                                uint32_t currentMask) {
    const uint32_t rising = currentMask & ~previousMask;
    const bool left = (rising & qinput::kLogicalLeft) != 0u;
    const bool right = (rising & qinput::kLogicalRight) != 0u;
    return left != right;
}

inline bool rematchTheaterConfirmEdge(uint32_t previousMask,
                                      uint32_t currentMask) {
    return (previousMask & qinput::kLogicalButtonMask) == 0u
        && (currentMask & qinput::kLogicalButtonMask) != 0u;
}

}

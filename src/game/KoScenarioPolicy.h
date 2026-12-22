#pragma once

#include "FaultInjectionPolicy.h"
#include "../input/InputActions.h"

#include <cstdint>
#include <cstring>

namespace qgame {

constexpr char kKoScenarioEnv[] = "QOH99_NP_TEST_SCENARIO";

enum class KoScenario : uint8_t {
    None,
    PartnerBodyKo,
    PartnerBodyKoControl,
    PartnerActiveKo,
};

constexpr uint32_t kScenarioPartnerCharacter = 35u;
constexpr uint32_t kScenarioSplitForm = 4u;
constexpr int32_t kScenarioLethalLife = 27;
constexpr int32_t kScenarioBodyGap = 100;
constexpr int32_t kScenarioPartnerReach = 70;
constexpr int32_t kScenarioTakeoffGap = 26;
constexpr int32_t kScenarioLandedGap = 20;
constexpr int32_t kScenarioSpecialRange = 80;
constexpr int32_t kScenarioNormalRange = 34;
constexpr uint32_t kScenarioSpecialPeriod = 60u;
constexpr uint32_t kScenarioNormalPeriod = 40u;
constexpr uint32_t kScenarioSwapPeriod = 40u;
constexpr uint32_t kScenarioPressFrames = 3u;

inline KoScenario parseKoScenario(const char* value) {
    const char* const body = faultOptInBody(value);
    if (body == nullptr) return KoScenario::None;
    if (std::strcmp(body, "partner-body-ko") == 0)
        return KoScenario::PartnerBodyKo;
    if (std::strcmp(body, "partner-body-ko:control") == 0)
        return KoScenario::PartnerBodyKoControl;
    if (std::strcmp(body, "partner-body-ko:active") == 0)
        return KoScenario::PartnerActiveKo;
    return KoScenario::None;
}

struct KoScenarioView {
    int32_t attackerX = 0;
    int32_t activeX = 0;
    int32_t bodyX = 0;
    uint32_t activeCharacter = 0;
    uint32_t form = 0;
    bool attackerReady = false;
    bool activeReady = false;
    bool activeAirborne = false;
};

constexpr bool scenarioSplit(const KoScenarioView& v) {
    return v.activeCharacter == kScenarioPartnerCharacter
        && v.form == kScenarioSplitForm;
}

constexpr int32_t scenarioSide(const KoScenarioView& v) {
    return v.bodyX >= v.attackerX ? 1 : -1;
}

constexpr bool scenarioPlaced(KoScenario scenario, const KoScenarioView& v) {
    if (!scenarioSplit(v)) return false;
    const int32_t gap = (v.activeX - v.bodyX) * scenarioSide(v);
    return scenario == KoScenario::PartnerActiveKo
        ? gap <= -kScenarioPartnerReach
        : gap >= kScenarioBodyGap;
}

constexpr uint32_t scenarioWalk(int32_t direction) {
    return direction > 0 ? qinput::kLogicalRight : qinput::kLogicalLeft;
}

inline uint32_t scenarioDefenderInput(KoScenario scenario,
                                      const KoScenarioView& v,
                                      uint32_t frame) {
    if (!scenarioSplit(v)) {
        return v.activeReady && frame % kScenarioSwapPeriod
                < kScenarioPressFrames
            ? qinput::kLogicalD : 0u;
    }
    if (scenarioPlaced(scenario, v) || v.activeAirborne) return 0u;
    const int32_t side = scenarioSide(v);
    const int32_t gap = (v.activeX - v.bodyX) * side;
    if (scenario == KoScenario::PartnerActiveKo) return scenarioWalk(-side);
    if (gap >= kScenarioLandedGap) return scenarioWalk(side);
    // a partner that walks back through the body drags it along: step clear in front, then jump over it
    if (gap > -kScenarioTakeoffGap) return scenarioWalk(-side);
    return qinput::kLogicalUp | scenarioWalk(side);
}

struct KoScenarioAttack {
    bool running = false;
    uint32_t startFrame = 0;
};

inline uint32_t scenarioAttackerInput(KoScenario scenario,
                                      const KoScenarioView& v,
                                      uint32_t frame,
                                      KoScenarioAttack& attack) {
    const bool special = scenario != KoScenario::PartnerBodyKoControl;
    const int32_t side = scenarioSide(v);
    if (attack.running) {
        const uint32_t age = frame - attack.startFrame;
        if (age >= (special ? kScenarioSpecialPeriod
                            : kScenarioNormalPeriod)) {
            attack.running = false;
        } else if (special) {
            const uint32_t back = scenarioWalk(-side);
            switch (age / kScenarioPressFrames) {
                case 0: return qinput::kLogicalDown;
                case 1: return qinput::kLogicalDown | back;
                case 2: return back | qinput::kLogicalB;
                default: return 0u;
            }
        } else {
            return age < kScenarioPressFrames ? qinput::kLogicalB : 0u;
        }
    }
    if (!v.attackerReady || !scenarioPlaced(scenario, v)) return 0u;
    const int32_t targetX =
        scenario == KoScenario::PartnerActiveKo ? v.activeX : v.bodyX;
    if ((targetX - v.attackerX) * side
        > (special ? kScenarioSpecialRange : kScenarioNormalRange)) {
        return scenarioWalk(side);
    }
    attack.running = true;
    attack.startFrame = frame;
    return special ? qinput::kLogicalDown : qinput::kLogicalB;
}

}

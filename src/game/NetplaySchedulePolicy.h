#pragma once

#include <cstdint>

#include "net/FrameArithmetic.h"

namespace qgame {

enum class WorkKind : uint8_t {
    Advance,
    Correct,
    Hold,
};

enum class HoldCause : uint8_t {
    None,
    NotCadence,
    LocalInputMissing,
    PredictionLimit,
    LifecycleBoundary,
};

enum class DebtDisposition : uint8_t {
    None,
    CreateOne,
    Consume,
};

struct SchedulePlan {
    WorkKind kind = WorkKind::Hold;
    HoldCause hold = HoldCause::None;
    uint32_t forwardFrames = 0;
    uint32_t visibleIndex = 0;
    DebtDisposition debt = DebtDisposition::None;
    uint32_t debtConsumed = 0;
    int32_t frameAdvantage = 0;
    bool frameAdvantageValid = false;
    uint32_t confirmedLeadFrames = 0;
    uint32_t confirmedBehindFrames = 0;
    uint32_t confirmedExtraFrames = 0;
    uint32_t hiddenBudgetUs = 0;
    bool confirmedCostLimited = false;
};

struct FrameDomains {
    uint32_t simFrontier = 0;
    uint32_t remoteActualPrefix = 0;
    uint32_t peerSimFrontier = 0;
    bool     peerSampleFresh = false;
    uint8_t  localMaxRollback = 0;
};

struct OpportunityInputs {
    bool cadenceOpportunity = false;
    bool pendingCorrection = false;
    bool localInputReady = false;
    bool remoteActualAtFrontier = false;
    bool lifecycleExactBoundary = false;
    // a drain must not batch the final b-1 -> b step into a landing at b+1
    bool sessionEventDrain = false;
    uint32_t recoverableDebtFrames = 0;
    uint32_t safeForwardHeadroom = 0;
    bool confirmedCatchupPermitted = false;
    uint32_t remoteInputDelayFrames = 0;
    uint32_t hiddenTickCostUs = 0;
    bool peerFrontierKnown = false;
    uint32_t peerFrontierNow = 0;
};

struct SchedulePolicyConfig {
    uint32_t maxCatchupExtraPerOpportunity = 1;
    int32_t  frameAdvantageDeadband = 2;
    uint32_t confirmedCatchupSlackFrames = 2;
    uint32_t confirmedCatchupMaxExtra = 8;
    uint32_t frameIntervalUs = 16500;
    uint32_t confirmedCatchupBudgetNumerator = 3;
    uint32_t confirmedCatchupBudgetDenominator = 4;
    uint32_t assumedHiddenTickCostUs = 4000;
};

constexpr uint32_t predictionDepth(const FrameDomains& d) {
    return qnet::frameAfter(d.simFrontier, d.remoteActualPrefix)
        ? qnet::forwardDistance(d.remoteActualPrefix, d.simFrontier)
        : 0u;
}

constexpr int32_t frameAdvantage(const FrameDomains& d) {
    return d.peerSampleFresh ? qnet::signedLead(d.simFrontier, d.peerSimFrontier) : 0;
}

constexpr uint32_t confirmedLeadFrames(const FrameDomains& d) {
    return qnet::frameAfter(d.remoteActualPrefix, d.simFrontier)
        ? qnet::forwardDistance(d.simFrontier, d.remoteActualPrefix)
        : 0u;
}

constexpr uint32_t confirmedCatchupBudgetUs(const SchedulePolicyConfig& cfg) {
    return cfg.confirmedCatchupBudgetDenominator == 0u
        ? 0u
        : static_cast<uint32_t>(
              (static_cast<uint64_t>(cfg.frameIntervalUs)
               * cfg.confirmedCatchupBudgetNumerator)
              / cfg.confirmedCatchupBudgetDenominator);
}

struct ConfirmedCatchup {
    uint32_t leadFrames = 0;
    uint32_t behindFrames = 0;
    uint32_t extraFrames = 0;
    uint32_t budgetUs = 0;
    bool costLimited = false;
};

inline ConfirmedCatchup planConfirmedCatchup(const FrameDomains& d,
                                             const OpportunityInputs& in,
                                             const SchedulePolicyConfig& cfg) {
    ConfirmedCatchup c{};
    c.leadFrames = confirmedLeadFrames(d);
    const uint32_t tolerated =
        in.remoteInputDelayFrames + cfg.confirmedCatchupSlackFrames;
    if (c.leadFrames > tolerated)
        c.behindFrames = c.leadFrames - tolerated;
    // the delay is the peer's at match start: after an in-match change both sides would chase each other
    const uint32_t peerAhead =
        in.peerFrontierKnown && qnet::frameAfter(in.peerFrontierNow, d.simFrontier)
            ? qnet::forwardDistance(d.simFrontier, in.peerFrontierNow)
            : 0u;
    const uint32_t reachable = peerAhead > 0u ? peerAhead - 1u : 0u;
    if (c.behindFrames > reachable)
        c.behindFrames = reachable;
    if (!in.confirmedCatchupPermitted || in.sessionEventDrain
        || in.lifecycleExactBoundary || c.behindFrames == 0u
        || cfg.confirmedCatchupMaxExtra == 0u) {
        return c;
    }
    c.budgetUs = confirmedCatchupBudgetUs(cfg);
    const uint32_t cost = in.hiddenTickCostUs != 0u
        ? in.hiddenTickCostUs
        : (cfg.assumedHiddenTickCostUs != 0u ? cfg.assumedHiddenTickCostUs : 1u);
    const uint32_t affordable = c.budgetUs / cost;

    uint32_t extra = c.behindFrames;
    if (extra > cfg.confirmedCatchupMaxExtra)
        extra = cfg.confirmedCatchupMaxExtra;
    if (extra > affordable) {
        extra = affordable;
        c.costLimited = true;
    }
    c.extraFrames = extra;
    return c;
}

// the back-off must decay: with no hidden tick run nothing is measured and catch-up would latch off
class HiddenTickCostEstimate {
public:
    void reset() { costUs_ = 0; }

    void observe(const uint64_t tickUs) {
        uint32_t sample = tickUs > 0xFFFFFFFFull
            ? 0xFFFFFFFFu : static_cast<uint32_t>(tickUs);
        if (sample == 0u) sample = 1u;
        if (costUs_ == 0u) {
            costUs_ = sample;
        } else if (sample > costUs_) {
            costUs_ += (sample - costUs_) / 2u;
        } else {
            costUs_ -= (costUs_ - sample) / 4u;
        }
    }

    void ageBackedOff() {
        if (costUs_ > 1u) {
            const uint32_t step = costUs_ / 32u;
            costUs_ -= step != 0u ? step : 1u;
        }
    }

    uint32_t costUs() const { return costUs_; }

private:
    uint32_t costUs_ = 0;
};

inline SchedulePlan planSchedule(const FrameDomains& d, const OpportunityInputs& in,
                                 const SchedulePolicyConfig& cfg) {
    SchedulePlan p{};
    p.frameAdvantageValid = d.peerSampleFresh;
    p.frameAdvantage = frameAdvantage(d);

    if (!in.cadenceOpportunity) {
        p.kind = WorkKind::Hold;
        p.hold = HoldCause::NotCadence;
        return p;
    }
    if (in.pendingCorrection) {
        p.kind = WorkKind::Correct;
        return p;
    }
    if (!in.localInputReady) {
        p.kind = WorkKind::Hold;
        p.hold = HoldCause::LocalInputMissing;
        return p;
    }
    if (in.lifecycleExactBoundary && !in.remoteActualAtFrontier) {
        p.kind = WorkKind::Hold;
        p.hold = HoldCause::LifecycleBoundary;
        return p;
    }
    const uint32_t depth = predictionDepth(d);
    if (!in.remoteActualAtFrontier && depth >= d.localMaxRollback) {
        p.kind = WorkKind::Hold;
        p.hold = HoldCause::PredictionLimit;
        p.debt = DebtDisposition::CreateOne;
        return p;
    }

    uint32_t wanted = in.sessionEventDrain
        ? 0u
        : in.recoverableDebtFrames;
    if (!in.sessionEventDrain
        && p.frameAdvantageValid
        && p.frameAdvantage < -cfg.frameAdvantageDeadband) {
        const uint32_t behindBy =
            static_cast<uint32_t>(-p.frameAdvantage - cfg.frameAdvantageDeadband);
        if (behindBy > wanted) wanted = behindBy;
    }
    uint32_t extra = wanted;
    if (extra > cfg.maxCatchupExtraPerOpportunity) extra = cfg.maxCatchupExtraPerOpportunity;
    if (extra > in.safeForwardHeadroom) extra = in.safeForwardHeadroom;

    const ConfirmedCatchup confirmed = planConfirmedCatchup(d, in, cfg);
    p.confirmedLeadFrames = confirmed.leadFrames;
    p.confirmedBehindFrames = confirmed.behindFrames;
    p.confirmedExtraFrames = confirmed.extraFrames;
    p.confirmedCostLimited = confirmed.costLimited;
    if (confirmed.extraFrames > 0u && confirmed.extraFrames >= extra) {
        extra = confirmed.extraFrames;
        p.hiddenBudgetUs = confirmed.budgetUs;
    }

    p.kind = WorkKind::Advance;
    p.forwardFrames = 1u + extra;
    p.visibleIndex = p.forwardFrames - 1u;
    if (extra > 0u) {
        p.debt = DebtDisposition::Consume;
        p.debtConsumed = extra;
    }
    return p;
}

class CadenceDebt {
public:
    static constexpr uint32_t kMaxFrames = 8;

    void reset() { debt_ = 0; }

    void apply(const SchedulePlan& plan) {
        if (plan.debt == DebtDisposition::CreateOne) {
            if (debt_ < kMaxFrames) ++debt_;
        } else if (plan.debt == DebtDisposition::Consume) {
            debt_ = plan.debtConsumed >= debt_ ? 0u : debt_ - plan.debtConsumed;
        }
    }

    void createBounded(uint32_t frames) {
        const uint32_t room = kMaxFrames - debt_;
        debt_ += frames < room ? frames : room;
    }

    void discardExternal() { debt_ = 0; }

    uint32_t frames() const { return debt_; }
    bool saturated() const { return debt_ >= kMaxFrames; }

private:
    uint32_t debt_ = 0;
};

inline void applyRebasedFrames(CadenceDebt& debt, int64_t rebasedFrames,
                               HoldCause lastHold) {
    if (rebasedFrames <= 0) return;
    if (lastHold != HoldCause::PredictionLimit) return;
    const uint64_t frames = static_cast<uint64_t>(rebasedFrames);
    debt.createBounded(frames > CadenceDebt::kMaxFrames
                           ? CadenceDebt::kMaxFrames
                           : static_cast<uint32_t>(frames));
}

}

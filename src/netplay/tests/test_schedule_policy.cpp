#include "TestHarness.h"

#include "game/NetplaySchedulePolicy.h"

using namespace qgame;

namespace {

FrameDomains domains(uint32_t simFrontier, uint32_t remotePrefix,
                     uint8_t maxRollback) {
    FrameDomains d;
    d.simFrontier = simFrontier;
    d.remoteActualPrefix = remotePrefix;
    d.localMaxRollback = maxRollback;
    return d;
}

OpportunityInputs advanceable() {
    OpportunityInputs in;
    in.cadenceOpportunity = true;
    in.localInputReady = true;
    in.remoteActualAtFrontier = true;
    in.safeForwardHeadroom = 8;
    return in;
}

const SchedulePolicyConfig kCfg{};

}

QNP_TEST(RetryPollHoldsWithoutDebt) {
    OpportunityInputs in = advanceable();
    in.cadenceOpportunity = false;
    const SchedulePlan p = planSchedule(domains(100, 100, 8), in, kCfg);
    QNP_CHECK(p.kind == WorkKind::Hold);
    QNP_CHECK(p.hold == HoldCause::NotCadence);
    QNP_CHECK(p.forwardFrames == 0 && p.debt == DebtDisposition::None);
}

QNP_TEST(PendingCorrectionRunsFirstAndOwesNoForwardDebt) {
    OpportunityInputs in = advanceable();
    in.pendingCorrection = true;
    const SchedulePlan p = planSchedule(domains(108, 100, 8), in, kCfg);
    QNP_CHECK(p.kind == WorkKind::Correct);
    QNP_CHECK(p.debt == DebtDisposition::None && p.forwardFrames == 0);
}

QNP_TEST(LocalInputMissingIsNotARecoverableNetworkWait) {
    OpportunityInputs in = advanceable();
    in.localInputReady = false;
    const SchedulePlan p = planSchedule(domains(100, 100, 8), in, kCfg);
    QNP_CHECK(p.kind == WorkKind::Hold && p.hold == HoldCause::LocalInputMissing);
    QNP_CHECK(p.debt == DebtDisposition::None);
}

QNP_TEST(EightSpeculativeFramesLegalNinthPredictionLimitStalls) {
    OpportunityInputs in = advanceable();
    in.remoteActualAtFrontier = false;

    const SchedulePlan a = planSchedule(domains(107, 100, 8), in, kCfg);
    QNP_CHECK(a.kind == WorkKind::Advance && a.forwardFrames == 1);

    const SchedulePlan b = planSchedule(domains(108, 100, 8), in, kCfg);
    QNP_CHECK(b.kind == WorkKind::Hold && b.hold == HoldCause::PredictionLimit);
    QNP_CHECK(b.debt == DebtDisposition::CreateOne);
    QNP_CHECK(predictionDepth(domains(108, 100, 8)) == 8);
}

QNP_TEST(IncreasingMaxRollbackPreventsTheCapHoldWithoutForcingACorrection) {
    OpportunityInputs in = advanceable();
    in.remoteActualAtFrontier = false;
    QNP_CHECK(planSchedule(domains(108, 100, 8), in, kCfg).kind == WorkKind::Hold);
    QNP_CHECK(planSchedule(domains(108, 100, 12), in, kCfg).kind == WorkKind::Advance);
}

QNP_TEST(ShortPredictionHoldAccruesOneOpportunityAndRepays) {
    CadenceDebt debt;
    OpportunityInputs hold = advanceable();
    hold.remoteActualAtFrontier = false;
    const SchedulePlan h = planSchedule(domains(108, 100, 8), hold, kCfg);
    debt.apply(h);
    QNP_CHECK(debt.frames() == 1);

    OpportunityInputs go = advanceable();
    go.recoverableDebtFrames = debt.frames();
    const SchedulePlan g = planSchedule(domains(108, 108, 8), go, kCfg);
    QNP_CHECK(g.kind == WorkKind::Advance);
    QNP_CHECK(g.forwardFrames == 2);
    QNP_CHECK(g.visibleIndex == 1);
    QNP_CHECK(g.debt == DebtDisposition::Consume && g.debtConsumed == 1);
    debt.apply(g);
    QNP_CHECK(debt.frames() == 0);
}

QNP_TEST(CorrectionReplayDoesNotReduceForwardDebt) {
    CadenceDebt debt;
    OpportunityInputs hold = advanceable();
    hold.remoteActualAtFrontier = false;
    debt.apply(planSchedule(domains(108, 100, 8), hold, kCfg));
    debt.apply(planSchedule(domains(108, 100, 8), hold, kCfg));
    QNP_CHECK(debt.frames() == 2);
    OpportunityInputs corr = advanceable();
    corr.pendingCorrection = true;
    debt.apply(planSchedule(domains(108, 100, 8), corr, kCfg));
    QNP_CHECK(debt.frames() == 2);
}

QNP_TEST(ExternalSuspendDiscardsDebtAndDebtIsBounded) {
    CadenceDebt debt;
    OpportunityInputs hold = advanceable();
    hold.remoteActualAtFrontier = false;
    for (int i = 0; i < 50; ++i)
        debt.apply(planSchedule(domains(108, 100, 8), hold, kCfg));
    QNP_CHECK(debt.frames() == CadenceDebt::kMaxFrames);
    QNP_CHECK(debt.saturated());
    debt.discardExternal();
    QNP_CHECK(debt.frames() == 0);
}

QNP_TEST(CatchupIsBoundedByCapAndHeadroom) {
    OpportunityInputs go = advanceable();
    go.recoverableDebtFrames = 5;
    go.safeForwardHeadroom = 3;
    QNP_CHECK(planSchedule(domains(108, 108, 8), go, kCfg).forwardFrames == 2);
    SchedulePolicyConfig wide{};
    wide.maxCatchupExtraPerOpportunity = 4;
    const SchedulePlan p = planSchedule(domains(108, 108, 8), go, wide);
    QNP_CHECK(p.forwardFrames == 4);
    QNP_CHECK(p.debtConsumed == 3);
}

QNP_TEST(SessionEventDrainCannotCatchUpPastItsExactBoundary) {
    OpportunityInputs drain = advanceable();
    drain.sessionEventDrain = true;
    drain.recoverableDebtFrames = CadenceDebt::kMaxFrames;
    drain.safeForwardHeadroom = 8u;

    FrameDomains trailing = domains(100u, 100u, 8u);
    trailing.peerSimFrontier = 108u;
    trailing.peerSampleFresh = true;
    const SchedulePlan plan = planSchedule(trailing, drain, kCfg);
    QNP_CHECK(plan.kind == WorkKind::Advance);
    QNP_CHECK(plan.forwardFrames == 1u);
    QNP_CHECK(plan.visibleIndex == 0u);
    QNP_CHECK(plan.debt == DebtDisposition::None);
    QNP_CHECK(plan.debtConsumed == 0u);
}

QNP_TEST(LeadingPeerIsNeverHeldToChaseIt) {
    FrameDomains d = domains(108, 108, 8);
    d.peerSimFrontier = 105;
    d.peerSampleFresh = true;
    const SchedulePlan p = planSchedule(d, advanceable(), kCfg);
    QNP_CHECK(p.kind == WorkKind::Advance);
    QNP_CHECK(p.forwardFrames == 1);
    QNP_CHECK(p.debt == DebtDisposition::None);
    QNP_CHECK(p.frameAdvantageValid && p.frameAdvantage == 3);

    d.peerSimFrontier = 60;
    const SchedulePlan far = planSchedule(d, advanceable(), kCfg);
    QNP_CHECK(far.kind == WorkKind::Advance);

    FrameDomains atCeiling = domains(108, 100, 8);
    atCeiling.peerSimFrontier = 60;
    atCeiling.peerSampleFresh = true;
    OpportunityInputs noActual = advanceable();
    noActual.remoteActualAtFrontier = false;
    const SchedulePlan held = planSchedule(atCeiling, noActual, kCfg);
    QNP_CHECK(held.kind == WorkKind::Hold);
    QNP_CHECK(held.hold == HoldCause::PredictionLimit);
}

QNP_TEST(TrailingPeerGetsBoundedCatchupOnlyWithLegalRoom) {
    FrameDomains d = domains(108, 108, 8);
    d.peerSimFrontier = 113;
    d.peerSampleFresh = true;
    OpportunityInputs go = advanceable();
    go.safeForwardHeadroom = 8;
    SchedulePolicyConfig wide{};
    wide.maxCatchupExtraPerOpportunity = 4;
    const SchedulePlan p = planSchedule(d, go, wide);
    QNP_CHECK(p.kind == WorkKind::Advance);
    QNP_CHECK(p.frameAdvantage == -5);
    QNP_CHECK(p.forwardFrames == 4 && p.debtConsumed == 3);
    go.safeForwardHeadroom = 1;
    QNP_CHECK(planSchedule(d, go, wide).forwardFrames == 2);
}

QNP_TEST(WithinDeadbandNormalSingleVisibleAdvance) {
    FrameDomains d = domains(108, 108, 8);
    d.peerSimFrontier = 107;
    d.peerSampleFresh = true;
    const SchedulePlan p = planSchedule(d, advanceable(), kCfg);
    QNP_CHECK(p.kind == WorkKind::Advance && p.forwardFrames == 1);
    QNP_CHECK(p.debt == DebtDisposition::None);
}

QNP_TEST(FrameAdvantageIgnoredWithoutAFreshPeerSample) {
    FrameDomains d = domains(108, 108, 8);
    d.peerSimFrontier = 90;
    d.peerSampleFresh = false;
    const SchedulePlan p = planSchedule(d, advanceable(), kCfg);
    QNP_CHECK(!p.frameAdvantageValid && p.frameAdvantage == 0);
    QNP_CHECK(p.kind == WorkKind::Advance && p.forwardFrames == 1);
}

QNP_TEST(PredictionDepthIsWrapSafe) {
    QNP_CHECK(predictionDepth(domains(100, 100, 8)) == 0);
    QNP_CHECK(predictionDepth(domains(100, 105, 8)) == 0);
    QNP_CHECK(predictionDepth(domains(105, 100, 8)) == 5);
    QNP_CHECK(predictionDepth(domains(3u, 0xFFFFFFFEu, 8)) == 5);
}

#include "game/NetplayPacingDeadline.h"
#include "game/NetplayPresentationPolicy.h"

QNP_TEST(RoundIntroRotationPresentationCriticalWindowIsExact) {
    QNP_CHECK(roundIntroRotationPresentationCritical(6u, 0u));
    QNP_CHECK(roundIntroRotationPresentationCritical(6u, 120u));
    QNP_CHECK(roundIntroRotationPresentationCritical(5u, 120u));
    QNP_CHECK(roundIntroRotationPresentationCritical(5u, 61u));
    QNP_CHECK(!roundIntroRotationPresentationCritical(5u, 60u));
    QNP_CHECK(!roundIntroRotationPresentationCritical(5u, 0u));
    QNP_CHECK(!roundIntroRotationPresentationCritical(4u, 999u));
    QNP_CHECK(!roundIntroRotationPresentationCritical(7u, 999u));
}

QNP_TEST(RoundIntroRotationWindowDefersCatchupWithoutConsumingDebt) {
    CadenceDebt debt;
    debt.createBounded(3u);

    OpportunityInputs critical = advanceable();
    critical.recoverableDebtFrames = debt.frames();
    if (roundIntroRotationPresentationCritical(5u, 61u))
        critical.safeForwardHeadroom = 0u;

    SchedulePolicyConfig wide{};
    wide.maxCatchupExtraPerOpportunity = 4u;
    const SchedulePlan guarded =
        planSchedule(domains(108, 108, 8), critical, wide);
    QNP_CHECK(guarded.kind == WorkKind::Advance);
    QNP_CHECK(guarded.forwardFrames == 1u);
    QNP_CHECK(guarded.visibleIndex == 0u);
    QNP_CHECK(guarded.debt == DebtDisposition::None);
    QNP_CHECK(guarded.debtConsumed == 0u);
    debt.apply(guarded);
    QNP_CHECK(debt.frames() == 3u);

    OpportunityInputs resumed = advanceable();
    resumed.recoverableDebtFrames = debt.frames();
    if (roundIntroRotationPresentationCritical(5u, 60u))
        resumed.safeForwardHeadroom = 0u;
    const SchedulePlan catchup =
        planSchedule(domains(108, 108, 8), resumed, wide);
    QNP_CHECK(catchup.forwardFrames == 4u);
    QNP_CHECK(catchup.visibleIndex == 3u);
    QNP_CHECK(catchup.debt == DebtDisposition::Consume);
    QNP_CHECK(catchup.debtConsumed == 3u);
    debt.apply(catchup);
    QNP_CHECK(debt.frames() == 0u);

    QNP_CHECK(rollbackCorrectionTickVisibility()
              == NativeTickVisibility::Historical);
    QNP_CHECK(spectatorCatchupTickVisibility(0u, 2u)
              == NativeTickVisibility::Historical);
    QNP_CHECK(spectatorCatchupExecutedTickVisibility(0u, 8u, true)
              == NativeTickVisibility::VisibleCanonical);
}

QNP_TEST(DeadlineRebaseReportsDiscardedWholeFrames) {
    NetplayPacingDeadline dl;
    dl.configure(1000);
    QNP_CHECK(dl.poll(0).ready());
    const PacingDeadlinePoll p = dl.poll(4500);
    QNP_CHECK(p.ready() && p.rebased());
    QNP_CHECK(p.rebasedDebtFrames == 3);
    QNP_CHECK(dl.idealDeadline() == 5500);
}

QNP_TEST(DeadlineSubFrameLatenessKeepsSmoothingNoDebtReport) {
    NetplayPacingDeadline dl;
    dl.configure(1000);
    QNP_CHECK(dl.poll(0).ready());
    const PacingDeadlinePoll p = dl.poll(1400);
    QNP_CHECK(p.ready() && !p.rebased());
    QNP_CHECK(p.rebasedDebtFrames == 0);
    QNP_CHECK(dl.idealDeadline() == 2000);
}

QNP_TEST(RebasedFramesBecomeDebtOnlyForNetworkWaits) {
    CadenceDebt debt;
    applyRebasedFrames(debt, 3, HoldCause::PredictionLimit);
    QNP_CHECK(debt.frames() == 3);
    applyRebasedFrames(debt, 2, HoldCause::LocalInputMissing);
    QNP_CHECK(debt.frames() == 3);
    applyRebasedFrames(debt, 5, HoldCause::LifecycleBoundary);
    QNP_CHECK(debt.frames() == 3);
    applyRebasedFrames(debt, 50, HoldCause::PredictionLimit);
    QNP_CHECK(debt.frames() == CadenceDebt::kMaxFrames);
    applyRebasedFrames(debt, -4, HoldCause::PredictionLimit);
    QNP_CHECK(debt.frames() == CadenceDebt::kMaxFrames);
}

QNP_TEST(CadenceDebtCreateBoundedSaturates) {
    CadenceDebt debt;
    debt.createBounded(5);
    QNP_CHECK(debt.frames() == 5);
    debt.createBounded(9);
    QNP_CHECK(debt.frames() == CadenceDebt::kMaxFrames && debt.saturated());
    debt.discardExternal();
    QNP_CHECK(debt.frames() == 0);
}

QNP_TEST(PlayerCatchupVisibilityMarksTheLastEXECUTEDTickVisible) {
    QNP_CHECK(playerCatchupTickVisibility(0, 0) == NativeTickVisibility::VisibleCanonical);
    QNP_CHECK(playerCatchupTickVisibility(0, 1) == NativeTickVisibility::HiddenNewForward);
    QNP_CHECK(playerCatchupTickVisibility(1, 1) == NativeTickVisibility::VisibleCanonical);

    for (size_t planned = 1; planned <= 4; ++planned) {
        for (size_t lastIndex = 0; lastIndex < planned; ++lastIndex) {
            size_t visible = 0;
            for (size_t i = 0; i <= lastIndex; ++i) {
                if (playerCatchupTickVisibility(i, lastIndex)
                    == NativeTickVisibility::VisibleCanonical)
                    ++visible;
            }
            QNP_CHECK(visible == 1);
            QNP_CHECK(playerCatchupTickVisibility(lastIndex, lastIndex)
                      == NativeTickVisibility::VisibleCanonical);
        }
    }

    QNP_CHECK(rollbackCorrectionTickVisibility() == NativeTickVisibility::Historical);
    QNP_CHECK(spectatorCatchupTickVisibility(0, 2) == NativeTickVisibility::Historical);
    for (size_t planned = 3; planned <= 24; ++planned) {
        for (size_t closing = 1; closing + 1 < planned; ++closing) {
            QNP_CHECK(spectatorCatchupExecutedTickVisibility(
                          closing, planned, true)
                      == NativeTickVisibility::VisibleCanonical);
        }
    }
    QNP_CHECK(playerCatchupTickVisibility(0, 1) != rollbackCorrectionTickVisibility());
}

QNP_TEST(PresentationContractRejectsSimulatingWithoutDrawing) {
    QNP_CHECK(opportunityStarvedPresentation(1, 0));
    QNP_CHECK(opportunityStarvedPresentation(62, 0));
    QNP_CHECK(!opportunityStarvedPresentation(1, 1));
    QNP_CHECK(!opportunityStarvedPresentation(4, 1));
    QNP_CHECK(!opportunityStarvedPresentation(0, 0));
}

namespace {

constexpr uint32_t kModelFrameUs = 16500;

struct ModelMachine {
    uint32_t hiddenTickUs;
    uint32_t visibleTickUs;
    uint32_t briefWaitUs;
};

struct ModelRun {
    bool closed = false;
    uint64_t closedAtUs = 0;
    uint32_t worstLeadAfterClose = 0;
    uint32_t finalLead = 0;
    uint32_t opportunities = 0;
    uint32_t hiddenFrames = 0;
    uint32_t hiddenOpportunities = 0;
    uint32_t mostHiddenInOne = 0;
    uint32_t predictedHiddenFrames = 0;
    uint64_t worstOpportunityUs = 0;
    uint32_t framesRun = 0;
};

ModelRun runCatchupModel(const ModelMachine& machine, const uint32_t initialLead,
                         const uint64_t durationUs, const bool permitted,
                         const SchedulePolicyConfig& cfg) {
    constexpr uint32_t kStart = 2000u;
    uint32_t frontier = kStart;
    uint64_t now = 0;
    NetplayPacingDeadline deadline;
    deadline.configure(kModelFrameUs);
    HiddenTickCostEstimate cost;
    ModelRun run;
    const auto prefixAt = [&](const uint64_t us) {
        return kStart + initialLead + static_cast<uint32_t>(us / kModelFrameUs);
    };
    while (now < durationUs) {
        const uint32_t prefix = prefixAt(now);
        OpportunityInputs in;
        in.cadenceOpportunity = true;
        in.localInputReady = true;
        in.remoteActualAtFrontier = qnet::frameAfter(prefix, frontier);
        in.confirmedCatchupPermitted = permitted;
        in.peerFrontierKnown = true;
        in.peerFrontierNow = prefix;
        in.hiddenTickCostUs = cost.costUs();
        const SchedulePlan plan =
            planSchedule(domains(frontier, prefix, 8), in, cfg);
        if (plan.kind != WorkKind::Advance) {
            now += 1000u;
            continue;
        }
        if (plan.confirmedCostLimited && plan.confirmedExtraFrames == 0u)
            cost.ageBackedOff();

        const uint64_t began = now;
        const uint64_t budgetUs =
            plan.hiddenBudgetUs != 0u ? plan.hiddenBudgetUs : 6000u;
        uint32_t ran = 0;
        for (uint32_t i = 0; i + 1u < plan.forwardFrames; ++i) {
            if (i != 0u && now - began >= budgetUs)
                break;
            if (!qnet::frameAfter(prefix, frontier + ran))
                ++run.predictedHiddenFrames;
            now += machine.hiddenTickUs;
            cost.observe(machine.hiddenTickUs);
            ++ran;
        }
        frontier += ran + 1u;
        now += machine.visibleTickUs;
        if (now - began > run.worstOpportunityUs)
            run.worstOpportunityUs = now - began;

        ++run.opportunities;
        run.hiddenFrames += ran;
        if (ran != 0u) ++run.hiddenOpportunities;
        if (ran > run.mostHiddenInOne) run.mostHiddenInOne = ran;

        while (!deadline.poll(static_cast<int64_t>(now)).ready())
            now += machine.briefWaitUs;

        const uint32_t prefixNow = prefixAt(now);
        const uint32_t lead = qnet::frameAfter(prefixNow, frontier)
            ? qnet::forwardDistance(frontier, prefixNow) : 0u;
        if (!run.closed && lead <= cfg.confirmedCatchupSlackFrames) {
            run.closed = true;
            run.closedAtUs = now;
        }
        if (run.closed && lead > run.worstLeadAfterClose)
            run.worstLeadAfterClose = lead;
        run.finalLead = lead;
    }
    run.framesRun = frontier - kStart;
    return run;
}

OpportunityInputs behindAndPermitted() {
    OpportunityInputs in;
    in.cadenceOpportunity = true;
    in.localInputReady = true;
    in.remoteActualAtFrontier = true;
    in.confirmedCatchupPermitted = true;
    in.peerFrontierKnown = true;
    in.peerFrontierNow = 100000;
    return in;
}

}

QNP_TEST(ConfirmedLeadIsMeasuredFromTheFrontierAndIsWrapSafe) {
    QNP_CHECK(confirmedLeadFrames(domains(100, 100, 8)) == 0);
    QNP_CHECK(confirmedLeadFrames(domains(105, 100, 8)) == 0);
    QNP_CHECK(confirmedLeadFrames(domains(100, 112, 8)) == 12);
    QNP_CHECK(confirmedLeadFrames(domains(0xFFFFFFFEu, 3u, 8)) == 5);
    QNP_CHECK(confirmedCatchupBudgetUs(kCfg) == 12375u);
}

QNP_TEST(IncidentOpportunityRunsTheConfirmedFramesHidden) {
    OpportunityInputs in = behindAndPermitted();
    in.hiddenTickCostUs = 1531;
    const SchedulePlan p = planSchedule(domains(2046, 2058, 8), in, kCfg);
    QNP_CHECK(p.kind == WorkKind::Advance);
    QNP_CHECK(p.confirmedLeadFrames == 12);
    QNP_CHECK(p.confirmedBehindFrames == 10);
    QNP_CHECK(p.confirmedExtraFrames == 8);
    QNP_CHECK(p.forwardFrames == 9 && p.visibleIndex == 8);
    QNP_CHECK(p.hiddenBudgetUs == 12375u);
    QNP_CHECK(!p.confirmedCostLimited);
    QNP_CHECK(p.debt == DebtDisposition::Consume && p.debtConsumed == 8);

    in.hiddenTickCostUs = 5654;
    const SchedulePlan starved = planSchedule(domains(2046, 2058, 8), in, kCfg);
    QNP_CHECK(starved.forwardFrames == 3);
    QNP_CHECK(starved.confirmedCostLimited);

    in.hiddenTickCostUs = 0;
    QNP_CHECK(planSchedule(domains(2046, 2058, 8), in, kCfg).forwardFrames == 4);

    in.confirmedCatchupPermitted = false;
    const SchedulePlan old = planSchedule(domains(2046, 2058, 8), in, kCfg);
    QNP_CHECK(old.forwardFrames == 1 && old.hiddenBudgetUs == 0u);
    QNP_CHECK(old.confirmedLeadFrames == 12);
    QNP_CHECK(old.confirmedExtraFrames == 0);
}

QNP_TEST(ConfirmedCatchupNeverHidesAPredictedFrame) {
    for (uint32_t lead = 0; lead <= 40; ++lead) {
        for (uint32_t delay = 0; delay <= 4; ++delay) {
            for (uint32_t cost = 0; cost <= 20000; cost += 500) {
                OpportunityInputs in = behindAndPermitted();
                in.remoteActualAtFrontier = lead != 0;
                in.remoteInputDelayFrames = delay;
                in.hiddenTickCostUs = cost;
                const SchedulePlan p =
                    planSchedule(domains(500, 500 + lead, 8), in, kCfg);
                QNP_REQUIRE(p.kind == WorkKind::Advance);
                const uint32_t extra = p.forwardFrames - 1u;
                QNP_CHECK(extra <= kCfg.confirmedCatchupMaxExtra);
                if (extra != 0u) {
                    QNP_CHECK(extra + delay + kCfg.confirmedCatchupSlackFrames
                              <= lead);
                    QNP_CHECK(500u + extra < 500u + lead);
                    QNP_CHECK(p.hiddenBudgetUs != 0u);
                }
            }
        }
    }
}

QNP_TEST(ConfirmedCatchupToleratesThePeersInputDelayAndTheSlack) {
    OpportunityInputs in = behindAndPermitted();
    in.hiddenTickCostUs = 1000;
    QNP_CHECK(planSchedule(domains(100, 102, 8), in, kCfg).forwardFrames == 1);
    QNP_CHECK(planSchedule(domains(100, 103, 8), in, kCfg).forwardFrames == 2);
    in.remoteInputDelayFrames = 3;
    QNP_CHECK(planSchedule(domains(100, 105, 8), in, kCfg).forwardFrames == 1);
    QNP_CHECK(planSchedule(domains(100, 106, 8), in, kCfg).forwardFrames == 2);
}

QNP_TEST(ConfirmedCatchupRespectsEveryExactBarrier) {
    const FrameDomains d = domains(100, 112, 8);
    OpportunityInputs drain = behindAndPermitted();
    drain.sessionEventDrain = true;
    QNP_CHECK(planSchedule(d, drain, kCfg).forwardFrames == 1);

    OpportunityInputs lifecycle = behindAndPermitted();
    lifecycle.lifecycleExactBoundary = true;
    const SchedulePlan boundary = planSchedule(d, lifecycle, kCfg);
    QNP_CHECK(boundary.kind == WorkKind::Advance && boundary.forwardFrames == 1);

    OpportunityInputs retry = behindAndPermitted();
    retry.cadenceOpportunity = false;
    QNP_CHECK(planSchedule(d, retry, kCfg).kind == WorkKind::Hold);

    SchedulePolicyConfig off{};
    off.confirmedCatchupMaxExtra = 0;
    QNP_CHECK(planSchedule(d, behindAndPermitted(), off).forwardFrames == 1);
}

QNP_TEST(LargerPredictedRequestKeepsItsOwnBudget) {
    OpportunityInputs in = behindAndPermitted();
    in.recoverableDebtFrames = 3;
    in.safeForwardHeadroom = 8;
    in.hiddenTickCostUs = 1000;
    SchedulePolicyConfig wide{};
    wide.maxCatchupExtraPerOpportunity = 4;
    const SchedulePlan p = planSchedule(domains(100, 103, 8), in, wide);
    QNP_CHECK(p.forwardFrames == 4);
    QNP_CHECK(p.confirmedExtraFrames == 1);
    QNP_CHECK(p.hiddenBudgetUs == 0u);
    const SchedulePlan q = planSchedule(domains(100, 110, 8), in, wide);
    QNP_CHECK(q.forwardFrames == 9 && q.hiddenBudgetUs == 12375u);
}

QNP_TEST(HiddenTickCostRisesFastFallsSlowlyAndABackOffEnds) {
    HiddenTickCostEstimate cost;
    QNP_CHECK(cost.costUs() == 0u);
    cost.observe(1500);
    QNP_CHECK(cost.costUs() == 1500u);
    cost.observe(9500);
    QNP_CHECK(cost.costUs() == 5500u);
    cost.observe(1500);
    QNP_CHECK(cost.costUs() == 4500u);
    cost.reset();
    QNP_CHECK(cost.costUs() == 0u);

    cost.observe(20000);
    OpportunityInputs in = behindAndPermitted();
    in.hiddenTickCostUs = cost.costUs();
    const SchedulePlan blocked = planSchedule(domains(100, 112, 8), in, kCfg);
    QNP_CHECK(blocked.forwardFrames == 1);
    QNP_CHECK(blocked.confirmedCostLimited && blocked.confirmedExtraFrames == 0);
    uint32_t blockedOpportunities = 0;
    for (; blockedOpportunities < 200u; ++blockedOpportunities) {
        in.hiddenTickCostUs = cost.costUs();
        if (planSchedule(domains(100, 112, 8), in, kCfg).forwardFrames > 1u)
            break;
        cost.ageBackedOff();
    }
    QNP_CHECK(blockedOpportunities >= 8u);
    QNP_CHECK(blockedOpportunities <= 32u);
}

QNP_TEST(TenFramesBehindIsClosedWellInsideOneSecond) {
    const ModelMachine healthy{1500, 6000, 1500};
    const ModelRun run = runCatchupModel(healthy, 10, 2000000, true, kCfg);
    QNP_CHECK(run.closed);
    QNP_CHECK(run.closedAtUs <= 100000u);
    QNP_CHECK(run.worstLeadAfterClose <= kCfg.confirmedCatchupSlackFrames + 1u);
    QNP_CHECK(run.predictedHiddenFrames == 0u);
    QNP_CHECK(run.mostHiddenInOne <= kCfg.confirmedCatchupMaxExtra);
    QNP_CHECK(run.worstOpportunityUs <= 2u * kModelFrameUs);
    QNP_CHECK(run.hiddenFrames <= 10u);

    const ModelRun shipped = runCatchupModel(healthy, 10, 2000000, false, kCfg);
    QNP_CHECK(!shipped.closed);
    QNP_CHECK(shipped.hiddenFrames == 0u);
    QNP_CHECK(shipped.finalLead >= 8u);
}

QNP_TEST(AStarvedMachineStillSimulatesAtFullSpeed) {
    const ModelMachine starved{5654, 9000, 12000};
    constexpr uint64_t kWindowUs = 13000000;
    const uint32_t opponentFrames =
        static_cast<uint32_t>(kWindowUs / kModelFrameUs);

    const ModelRun run = runCatchupModel(starved, 10, kWindowUs, true, kCfg);
    QNP_CHECK(run.closed);
    QNP_CHECK(run.closedAtUs <= 250000u);
    QNP_CHECK(run.worstLeadAfterClose <= kCfg.confirmedCatchupSlackFrames + 2u);
    QNP_CHECK(run.predictedHiddenFrames == 0u);
    QNP_CHECK(run.framesRun + kCfg.confirmedCatchupSlackFrames + 2u
              >= opponentFrames + 10u);
    QNP_CHECK(run.opportunities < run.framesRun);
    QNP_CHECK(run.hiddenFrames >= 100u);

    const ModelRun shipped = runCatchupModel(starved, 10, kWindowUs, false, kCfg);
    QNP_CHECK(!shipped.closed);
    QNP_CHECK(shipped.finalLead >= 100u);
}

QNP_TEST(DeepGapIsRepaidEightFramesAtATime) {
    const ModelMachine fast{700, 5000, 1500};
    const ModelRun run = runCatchupModel(fast, 40, 2000000, true, kCfg);
    QNP_CHECK(run.closed);
    QNP_CHECK(run.closedAtUs <= 250000u);
    QNP_CHECK(run.mostHiddenInOne == kCfg.confirmedCatchupMaxExtra);
    QNP_CHECK(run.predictedHiddenFrames == 0u);
}

QNP_TEST(CatchupThatCostsMoreThanItGainsBacksOff) {
    const ModelMachine tooSlow{20000, 22000, 1000};
    const ModelRun slow = runCatchupModel(tooSlow, 10, 5000000, true, kCfg);
    QNP_CHECK(slow.mostHiddenInOne <= 1u);
    QNP_CHECK(slow.hiddenOpportunities * 6u <= slow.opportunities);
    QNP_CHECK(slow.worstOpportunityUs <= 42000u);
    QNP_CHECK(slow.predictedHiddenFrames == 0u);

    const ModelMachine marginal{12000, 14000, 1000};
    const ModelRun edge = runCatchupModel(marginal, 10, 5000000, true, kCfg);
    QNP_CHECK(edge.closed);
    QNP_CHECK(edge.closedAtUs <= 1000000u);
    QNP_CHECK(edge.mostHiddenInOne <= 2u);
}

QNP_TEST(NoLagMeansNoHiddenFrames) {
    const ModelMachine healthy{1500, 6000, 1500};
    const ModelRun run = runCatchupModel(healthy, 2, 2000000, true, kCfg);
    QNP_CHECK(run.hiddenFrames == 0u);
    QNP_CHECK(run.opportunities == run.framesRun);
}

QNP_TEST(ConfirmedCatchupNeverRunsPastThePeersReportedFrame) {
    OpportunityInputs in = behindAndPermitted();
    in.hiddenTickCostUs = 1000;

    in.peerFrontierNow = 2052;
    const SchedulePlan capped = planSchedule(domains(2046, 2058, 8), in, kCfg);
    QNP_CHECK(capped.confirmedLeadFrames == 12);
    QNP_CHECK(capped.confirmedBehindFrames == 5);
    QNP_CHECK(capped.forwardFrames == 6);

    in.peerFrontierNow = 2047;
    const SchedulePlan level = planSchedule(domains(2046, 2058, 8), in, kCfg);
    QNP_CHECK(level.confirmedBehindFrames == 0);
    QNP_CHECK(level.forwardFrames == 1);

    in.peerFrontierNow = 2040;
    QNP_CHECK(planSchedule(domains(2046, 2058, 8), in, kCfg).forwardFrames == 1);

    in.peerFrontierKnown = false;
    in.peerFrontierNow = 100000;
    QNP_CHECK(planSchedule(domains(2046, 2058, 8), in, kCfg).forwardFrames == 1);
}

QNP_TEST(ARaisedPeerDelayDoesNotFastForwardTheMatch) {
    constexpr uint32_t kRaisedDelay = 5;
    uint32_t a = 1000;
    uint32_t b = 1000;
    uint32_t extraA = 0;
    uint32_t extraB = 0;
    for (int turn = 0; turn < 600; ++turn) {
        OpportunityInputs inA = behindAndPermitted();
        inA.hiddenTickCostUs = 800;
        inA.peerFrontierNow = b;
        OpportunityInputs inB = inA;
        inB.peerFrontierNow = a;
        const SchedulePlan pa =
            planSchedule(domains(a, b + kRaisedDelay, 8), inA, kCfg);
        const SchedulePlan pb =
            planSchedule(domains(b, a + kRaisedDelay, 8), inB, kCfg);
        extraA += pa.forwardFrames - 1u;
        extraB += pb.forwardFrames - 1u;
        a += pa.forwardFrames;
        b += pb.forwardFrames;
    }
    QNP_CHECK(extraA == 0);
    QNP_CHECK(extraB == 0);
    QNP_CHECK(a == 1600 && b == 1600);
}

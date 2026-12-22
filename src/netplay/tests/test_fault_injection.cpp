#include "TestHarness.h"

#include "game/FaultInjectionPolicy.h"
#include "../RollbackSession.h"

#include <vector>

using namespace qgame;
using namespace qnetplay;

namespace {

uint16_t remoteTruth(uint32_t frame) {
    return (frame / 7u) % 2u != 0u ? uint16_t{0x0002} : uint16_t{0};
}

struct LanRun {
    uint32_t rollbacks = 0;
    uint32_t minDepth = UINT32_MAX;
    uint32_t maxDepth = 0;
    uint32_t confirmed = 0;
    uint32_t wrongConfirmed = 0;
    std::vector<uint32_t> rollbackFrames;
    bool ok = true;
};

LanRun runZeroLagLan(uint32_t every, uint16_t mask, uint32_t depth,
                     uint32_t frames, bool predictionAllowed = true) {
    LanRun run;
    RollbackConfig config{};
    config.localPlayer = 0;
    config.inputDelayFrames = 0;
    config.maxRollbackFrames = 8;
    config.neutralInput = 0;
    config.firstFrame = 0;
    config.maxRemoteFutureFrames = 32;
    config.historyCapacity = 64;
    RollbackSession session(config);
    session.setPredictionFault(every, mask);
    FaultMispredictHold hold;
    hold.configure(every, faultMispredictEffectiveDepth(
                              depth, config.maxRollbackFrames));

    uint32_t ingest = 0;
    for (uint32_t tick = 0; tick < frames * 4u; ++tick) {
        if (session.currentFrame() >= frames) break;
        while (ingest <= session.currentFrame()) {
            if (hold.holds(ingest, session.currentFrame(),
                           predictionAllowed)) {
                break;
            }
            const RemoteInputResult result =
                session.receiveRemoteInput(ingest, remoteTruth(ingest));
            run.ok = run.ok && result == RemoteInputResult::Inserted;
            ++ingest;
        }
        if (session.needsLocalCapture()) {
            run.ok = run.ok
                && session.captureLocalInput(session.currentFrame(), 1);
        }
        TaggedInput submission{};
        while (session.popLocalSubmission(submission)) {}

        const FrameAction action = session.nextAction();
        if (action.kind == ActionKind::Advance) {
            run.ok = run.ok && session.commitAdvance(action.inputs, tick);
        } else if (action.kind == ActionKind::Rollback) {
            const uint32_t span =
                action.replayUntilExclusive - action.rollbackFrom;
            ++run.rollbacks;
            run.rollbackFrames.push_back(action.rollbackFrom);
            if (span < run.minDepth) run.minDepth = span;
            if (span > run.maxDepth) run.maxDepth = span;
            run.ok = run.ok && session.beginRollback(
                action.rollbackFrom, action.replayUntilExclusive);
            for (uint32_t frame = action.rollbackFrom;
                 frame != action.replayUntilExclusive; ++frame) {
                CanonicalInputs inputs{};
                run.ok = run.ok && session.inputsForFrame(frame, inputs)
                    && session.commitReplayFrame(inputs, tick);
            }
            run.ok = run.ok && session.finishRollback();
        }
        ConfirmedFrame confirmed{};
        while (session.popConfirmedFrame(confirmed)) {
            ++run.confirmed;
            if (confirmed.p1 != 1u
                || confirmed.p2 != remoteTruth(confirmed.frame)) {
                ++run.wrongConfirmed;
            }
        }
    }
    return run;
}

}

QNP_TEST(FaultValuesNeedTheLiveE2ePrefix) {
    int32_t ppm = 7;
    QNP_CHECK(!faultParseClockSkew(nullptr, ppm) && ppm == 0);
    QNP_CHECK(!faultParseClockSkew("", ppm));
    QNP_CHECK(!faultParseClockSkew("500", ppm) && ppm == 0);
    QNP_CHECK(!faultParseClockSkew("1", ppm));
    QNP_CHECK(!faultParseClockSkew("live-e2e:", ppm));
    QNP_CHECK(!faultParseClockSkew("LIVE-E2E:500", ppm));
    QNP_CHECK(!faultParseClockSkew(" live-e2e:500", ppm));

    uint32_t frame = 9;
    QNP_CHECK(!faultParseFrame("600", frame) && frame == 0);
    uint32_t ms = 9;
    QNP_CHECK(!faultParseMute("600:2000", frame, ms) && ms == 0);
    uint32_t every = 9;
    uint16_t mask = 9;
    uint32_t depth = 9;
    QNP_CHECK(!faultParseMispredict("30:0x1", every, mask, depth));
    QNP_CHECK(every == 0 && mask == 0 && depth == 0);

    FaultPlan plan{};
    QNP_CHECK(!plan.any());
}

QNP_TEST(FaultClockSkewParsesSignedPpmWithinTheClamp) {
    int32_t ppm = 0;
    QNP_CHECK(faultParseClockSkew("live-e2e:500", ppm) && ppm == 500);
    QNP_CHECK(faultParseClockSkew("live-e2e:+500", ppm) && ppm == 500);
    QNP_CHECK(faultParseClockSkew("live-e2e:-2000", ppm) && ppm == -2000);
    QNP_CHECK(faultParseClockSkew("live-e2e:50000", ppm) && ppm == 50000);
    QNP_CHECK(!faultParseClockSkew("live-e2e:50001", ppm) && ppm == 0);
    QNP_CHECK(!faultParseClockSkew("live-e2e:0", ppm));
    QNP_CHECK(!faultParseClockSkew("live-e2e:--5", ppm));
    QNP_CHECK(!faultParseClockSkew("live-e2e:5x", ppm));
    QNP_CHECK(!faultParseClockSkew("live-e2e:5 ", ppm));
    QNP_CHECK(!faultParseClockSkew("live-e2e:99999999999", ppm));

    QNP_CHECK(faultSkewedPeriodTicks(1000000, 0) == 1000000);
    QNP_CHECK(faultSkewedPeriodTicks(1000000, 500) == 1000500);
    QNP_CHECK(faultSkewedPeriodTicks(1000000, -2000) == 998000);
    QNP_CHECK(faultSkewedPeriodTicks(165016, 1000) == 165181);
}

QNP_TEST(FaultMispredictParsesEveryMaskAndOptionalDepth) {
    uint32_t every = 0;
    uint16_t mask = 0;
    uint32_t depth = 0;
    QNP_CHECK(faultParseMispredict("live-e2e:30:0x1", every, mask, depth));
    QNP_CHECK(every == 30 && mask == 0x0001
              && depth == kFaultMispredictDefaultDepth);
    QNP_CHECK(faultParseMispredict("live-e2e:60:256:7", every, mask, depth));
    QNP_CHECK(every == 60 && mask == 0x0100 && depth == 7);
    QNP_CHECK(faultParseMispredict("live-e2e:8:0x0F0F:7", every, mask, depth));

    QNP_CHECK(!faultParseMispredict("live-e2e:30", every, mask, depth));
    QNP_CHECK(!faultParseMispredict("live-e2e:30:0", every, mask, depth));
    QNP_CHECK(!faultParseMispredict("live-e2e:30:0x10", every, mask, depth));
    QNP_CHECK(!faultParseMispredict("live-e2e:30:0x1000", every, mask, depth));
    QNP_CHECK(!faultParseMispredict("live-e2e:30:1:0", every, mask, depth));
    QNP_CHECK(!faultParseMispredict("live-e2e:30:1:31", every, mask, depth));
    QNP_CHECK(!faultParseMispredict("live-e2e:4:1", every, mask, depth));
    QNP_CHECK(!faultParseMispredict("live-e2e:7:1:7", every, mask, depth));
    QNP_CHECK(!faultParseMispredict("live-e2e:36001:1", every, mask, depth));
    QNP_CHECK(!faultParseMispredict("live-e2e:30:1:4:", every, mask, depth));
    QNP_CHECK(!faultParseMispredict("live-e2e:30:1,4", every, mask, depth));
    QNP_CHECK(every == 0 && mask == 0 && depth == 0);
}

QNP_TEST(FaultFrameAndMuteParseDecimalFramesNotOctal) {
    uint32_t frame = 0;
    QNP_CHECK(faultParseFrame("live-e2e:600", frame) && frame == 600);
    QNP_CHECK(faultParseFrame("live-e2e:0600", frame) && frame == 600);
    QNP_CHECK(!faultParseFrame("live-e2e:0", frame) && frame == 0);
    QNP_CHECK(!faultParseFrame("live-e2e:-5", frame));
    QNP_CHECK(!faultParseFrame("live-e2e:600:1", frame));
    QNP_CHECK(!faultParseFrame("live-e2e:4294967296", frame));

    uint32_t ms = 0;
    QNP_CHECK(faultParseMute("live-e2e:600:2000", frame, ms));
    QNP_CHECK(frame == 600 && ms == 2000);
    QNP_CHECK(faultParseMute("live-e2e:1:600000", frame, ms));
    QNP_CHECK(!faultParseMute("live-e2e:1:600001", frame, ms));
    QNP_CHECK(!faultParseMute("live-e2e:600", frame, ms));
    QNP_CHECK(!faultParseMute("live-e2e:600:0", frame, ms));
    QNP_CHECK(!faultParseMute("live-e2e:0:2000", frame, ms));
    QNP_CHECK(!faultParseMute("live-e2e:600:2000:1", frame, ms));
    QNP_CHECK(frame == 0 && ms == 0);
}

QNP_TEST(FaultTriggerFiresOnceAtOrAfterItsFrame) {
    FaultTrigger trigger;
    QNP_CHECK(!trigger.armed());
    QNP_CHECK(!trigger.fire(1000));

    trigger.arm(300);
    QNP_CHECK(trigger.armed());
    QNP_CHECK(!trigger.fire(0));
    QNP_CHECK(!trigger.fire(299));
    QNP_CHECK(trigger.fire(302));
    QNP_CHECK(!trigger.armed());
    QNP_CHECK(!trigger.fire(303));

    trigger.arm(300);
    QNP_CHECK(trigger.fire(300));
    trigger.arm(0);
    QNP_CHECK(!trigger.armed() && !trigger.fire(5));
}

QNP_TEST(FaultMispredictWordOnlyChangesFaultFrames) {
    QNP_CHECK(!faultMispredictFrame(0, 30));
    QNP_CHECK(!faultMispredictFrame(30, 0));
    QNP_CHECK(faultMispredictFrame(30, 30));
    QNP_CHECK(!faultMispredictFrame(30, 31));
    QNP_CHECK(faultMispredictWord(30, 0x0001, 60, 0x0100) == 0x0101);
    QNP_CHECK(faultMispredictWord(30, 0x0001, 61, 0x0100) == 0x0100);
    QNP_CHECK(faultMispredictWord(0, 0x0001, 60, 0x0100) == 0x0100);
    QNP_CHECK(faultMispredictEffectiveDepth(4, 8) == 4);
    QNP_CHECK(faultMispredictEffectiveDepth(12, 8) == 8);
    QNP_CHECK(faultMispredictEffectiveDepth(4, 0) == 0);
}

QNP_TEST(FaultMispredictHoldWithholdsAWholeWindowInOrder) {
    FaultMispredictHold hold;
    QNP_CHECK(!hold.enabled());
    QNP_CHECK(!hold.holds(30, 0, true));

    hold.configure(30, 4);
    QNP_CHECK(hold.enabled());
    QNP_CHECK(!hold.holds(0, 0, true));
    QNP_CHECK(!hold.holds(29, 20, true));
    QNP_CHECK(hold.holds(30, 25, true));
    QNP_CHECK(hold.holds(30, 30, true));
    QNP_CHECK(hold.holds(30, 33, true));
    QNP_CHECK(hold.holds(45, 33, true));
    QNP_CHECK(!hold.holds(30, 34, true));
    QNP_CHECK(!hold.holds(45, 34, true));
    QNP_CHECK(hold.holds(60, 34, true));

    hold.configure(30, 0);
    QNP_CHECK(!hold.enabled() && !hold.holds(30, 30, true));
}

QNP_TEST(FaultMispredictHoldLetsGoWhenThePredictionCannotRun) {
    FaultMispredictHold hold;
    hold.configure(30, 4);
    QNP_CHECK(hold.holds(30, 30, true));
    QNP_CHECK(!hold.holds(30, 30, false));
    QNP_CHECK(!hold.holds(30, 31, true));
    QNP_CHECK(!hold.holds(40, 31, true));
    QNP_CHECK(hold.holds(60, 58, true));
    QNP_CHECK(hold.stuckReleases() == 0);

    hold.configure(30, 4);
    uint32_t polls = 0;
    while (hold.holds(30, 31, true)) {
        ++polls;
        QNP_REQUIRE(polls < 10000u);
    }
    QNP_CHECK(polls == kFaultHoldStuckPolls);
    QNP_CHECK(hold.stuckReleases() == 1);
    QNP_CHECK(!hold.holds(31, 31, true));

    hold.configure(30, 4);
    for (uint32_t i = 0; i < kFaultHoldStuckPolls * 3u; ++i)
        QNP_CHECK(hold.holds(30, 30u + (i / 200u), true));
    QNP_CHECK(hold.stuckReleases() == 0);
}

QNP_TEST(FaultMispredictForcesDeepRollbacksOnAZeroLagLink) {
    const LanRun clean = runZeroLagLan(0, 0, 0, 200);
    QNP_CHECK(clean.ok);
    QNP_CHECK(clean.rollbacks == 0);
    QNP_CHECK(clean.wrongConfirmed == 0 && clean.confirmed >= 190);

    const LanRun faulted = runZeroLagLan(30, 0x0001, 4, 200);
    QNP_CHECK(faulted.ok);
    QNP_CHECK(faulted.rollbacks == 6);
    QNP_CHECK(faulted.minDepth == 4 && faulted.maxDepth == 4);
    QNP_REQUIRE(faulted.rollbackFrames.size() == 6u);
    for (size_t i = 0; i < faulted.rollbackFrames.size(); ++i)
        QNP_CHECK(faulted.rollbackFrames[i] == 30u * (i + 1u));
    QNP_CHECK(faulted.wrongConfirmed == 0 && faulted.confirmed >= 190);

    const LanRun clamped = runZeroLagLan(30, 0x0001, 20, 200);
    QNP_CHECK(clamped.ok);
    QNP_CHECK(clamped.rollbacks == 6);
    QNP_CHECK(clamped.minDepth == 8 && clamped.maxDepth == 8);
    QNP_CHECK(clamped.wrongConfirmed == 0);

    const LanRun exact = runZeroLagLan(30, 0x0001, 4, 200, false);
    QNP_CHECK(exact.ok);
    QNP_CHECK(exact.rollbacks == 0 && exact.wrongConfirmed == 0);
}

QNP_TEST(FaultDesyncTargetPrefersTheNamedAddressInAHashedRegion) {
    const FaultDesyncRegion regions[] = {
        {0x1000u, 0x100u, false},
        {0x2000u, 0u, true},
        {0x3000u, 0x40u, true},
        {0x4000u, 0x100u, true},
    };
    FaultDesyncTarget target =
        faultPickDesyncTarget(regions, 4, 0x4010u);
    QNP_CHECK(target.valid && target.region == 3 && target.offset == 0x10);

    target = faultPickDesyncTarget(regions, 4, 0x1010u);
    QNP_CHECK(target.valid && target.region == 2 && target.offset == 0);

    target = faultPickDesyncTarget(regions, 4, 0x4100u);
    QNP_CHECK(target.valid && target.region == 2 && target.offset == 0);

    target = faultPickDesyncTarget(regions, 2, 0x4010u);
    QNP_CHECK(!target.valid);
    target = faultPickDesyncTarget(nullptr, 0, 0x4010u);
    QNP_CHECK(!target.valid);
}

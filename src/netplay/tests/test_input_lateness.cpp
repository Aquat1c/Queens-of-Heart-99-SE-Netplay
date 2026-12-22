#include "TestHarness.h"

#include "game/InputLatenessEstimator.h"
#include "game/NetplayPacingDeadline.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <vector>

using namespace qgame;

namespace {

constexpr int64_t kPeriodUs = 16500;

void fillSteady(InputLatenessEstimator& e, uint32_t firstHead, int count,
                uint32_t behindFrames, int64_t offsetUs, int64_t& nowUs) {
    for (int i = 0; i < count; ++i) {
        const uint32_t head = firstHead + static_cast<uint32_t>(i);
        e.noteLocalPublish(head, nowUs);
        e.noteRemoteInput(head - behindFrames, nowUs + offsetUs, kPeriodUs);
        nowUs += kPeriodUs;
    }
}

struct ModelPacket {
    int64_t arriveUs;
    uint32_t head;
    int16_t lateness;
};

struct ModelPeer {
    InputLatenessEstimator estimator;
    LatenessPaceController controller;
    double crystal = 0.0;
    double nextFrameUs = 0.0;
    uint32_t head = 0;
    int32_t ppm = 0;
    int32_t minPpm = 0;
    int32_t maxPpm = 0;
    std::deque<ModelPacket> inbox;
};

struct ModelResult {
    double worstLeadFrames = 0.0;
    double finalLeadFrames = 0.0;
};

double headAt(const ModelPeer& p, double nowUs) {
    const double period = kPeriodUs * (1.0 + p.ppm / 1.0e6) * (1.0 + p.crystal);
    return static_cast<double>(p.head) + 1.0 - (p.nextFrameUs - nowUs) / period;
}

ModelResult runModel(ModelPeer& a, ModelPeer& b, int64_t latencyUs,
                     int64_t durationUs, int64_t measureFromUs,
                     const LatenessPaceConfig& cfg, bool controlled) {
    ModelResult result;
    ModelPeer* peers[2] = {&a, &b};
    for (int64_t now = 0; now < durationUs; now += 250) {
        for (int i = 0; i < 2; ++i) {
            ModelPeer& self = *peers[i];
            ModelPeer& other = *peers[1 - i];
            while (!self.inbox.empty() && self.inbox.front().arriveUs <= now) {
                const ModelPacket packet = self.inbox.front();
                self.inbox.pop_front();
                self.estimator.noteRemoteInput(packet.head, now, kPeriodUs);
                self.estimator.notePeerLateness(packet.lateness, now);
            }
            if (static_cast<double>(now) < self.nextFrameUs) continue;
            ++self.head;
            self.estimator.noteLocalPublish(self.head, now);
            if (controlled && self.head % 4u == 0u) {
                self.ppm = self.controller.update(
                    self.estimator.advantage(now), now, cfg);
                if (self.ppm < self.minPpm) self.minPpm = self.ppm;
                if (self.ppm > self.maxPpm) self.maxPpm = self.ppm;
            }
            self.nextFrameUs += kPeriodUs * (1.0 + self.ppm / 1.0e6)
                * (1.0 + self.crystal);
            other.inbox.push_back(
                {now + latencyUs, self.head, self.estimator.wireValue(now)});
        }
        const double lead = headAt(a, static_cast<double>(now))
            - headAt(b, static_cast<double>(now));
        if (now >= measureFromUs && std::fabs(lead) > result.worstLeadFrames)
            result.worstLeadFrames = std::fabs(lead);
        result.finalLeadFrames = lead;
    }
    return result;
}

}

QNP_TEST(InputLatenessWireValueClampsAndKeepsTheSentinel) {
    QNP_CHECK(encodeInputLatenessQ8(false, 100) == kInputLatenessNone);
    QNP_CHECK(encodeInputLatenessQ8(true, 100) == 100);
    QNP_CHECK(encodeInputLatenessQ8(true, 900000) == 32767);
    QNP_CHECK(encodeInputLatenessQ8(true, -900000) == -32767);
    InputLatenessEstimator e;
    QNP_CHECK(e.wireValue(0) == kInputLatenessNone);
}

QNP_TEST(InputLatenessIsOwnHeadMinusPeerHeadInFractionsOfAFrame) {
    InputLatenessEstimator e;
    int64_t now = 1000000;
    fillSteady(e, 100, 16, 3, kPeriodUs / 2, now);
    int32_t q8 = 0;
    QNP_REQUIRE(e.localLatenessQ8(now, q8));
    QNP_CHECK(q8 == 3 * 256 + 128);
    QNP_CHECK(e.wireValue(now) == 3 * 256 + 128);
}

QNP_TEST(InputLatenessNeedsSixteenSamples) {
    InputLatenessEstimator e;
    int64_t now = 0;
    fillSteady(e, 10, 15, 2, 100, now);
    int32_t q8 = 0;
    QNP_CHECK(!e.localLatenessQ8(now, q8));
    fillSteady(e, 25, 1, 2, 100, now);
    QNP_CHECK(e.localLatenessQ8(now, q8));
}

QNP_TEST(InputLatenessRejectsAReadLongAfterTheLastPublish) {
    InputLatenessEstimator e;
    e.noteLocalPublish(50, 0);
    QNP_CHECK(!e.noteRemoteInput(48, kPeriodUs * 2, kPeriodUs));
    QNP_CHECK(e.sampleCount() == 0);
    QNP_CHECK(e.noteRemoteInput(49, kPeriodUs, kPeriodUs));
    QNP_CHECK(e.sampleCount() == 1);
}

QNP_TEST(InputLatenessIgnoresARemoteFrameItAlreadySaw) {
    InputLatenessEstimator e;
    e.noteLocalPublish(50, 0);
    QNP_CHECK(e.noteRemoteInput(48, 2000, kPeriodUs));
    QNP_CHECK(!e.noteRemoteInput(48, 4000, kPeriodUs));
    QNP_CHECK(!e.noteRemoteInput(47, 6000, kPeriodUs));
    QNP_CHECK(e.sampleCount() == 1);
}

QNP_TEST(InputLatenessCoalescesABurstToItsSmallestValue) {
    InputLatenessEstimator e;
    e.noteLocalPublish(50, 0);
    QNP_CHECK(e.noteRemoteInput(46, 2000, kPeriodUs));
    QNP_CHECK(e.noteRemoteInput(47, 2400, kPeriodUs));
    QNP_CHECK(e.noteRemoteInput(48, 2800, kPeriodUs));
    QNP_CHECK(e.sampleCount() == 1);
}

QNP_TEST(InputLatenessLowerQuartileIgnoresLateBursts) {
    InputLatenessEstimator e;
    int64_t now = 0;
    fillSteady(e, 100, 12, 2, 0, now);
    fillSteady(e, 112, 4, 2, 23000, now);
    int32_t q8 = 0;
    QNP_REQUIRE(e.localLatenessQ8(now, q8));
    QNP_CHECK(q8 == 2 * 256);
}

QNP_TEST(InputLatenessExpiresOldSamplesAndAStalePeerValue) {
    InputLatenessEstimator e;
    int64_t now = 0;
    fillSteady(e, 100, 20, 2, 0, now);
    e.notePeerLateness(256, now);
    QNP_CHECK(e.advantage(now).valid);
    QNP_CHECK(e.advantage(now).advQ8 == (2 * 256 - 256) / 2);
    QNP_CHECK(!e.advantage(now + 600000).valid);
    int32_t q8 = 0;
    QNP_CHECK(!e.localLatenessQ8(now + 2000000, q8));
    e.notePeerLateness(kInputLatenessNone, now);
    QNP_CHECK(!e.advantage(now).valid);
}

QNP_TEST(InputLatenessRestartsAfterTheHeadRewinds) {
    InputLatenessEstimator e;
    int64_t now = 0;
    fillSteady(e, 5000, 20, 2, 0, now);
    e.noteLocalPublish(10, now);
    QNP_CHECK(e.sampleCount() == 0);
    QNP_CHECK(e.noteRemoteInput(8, now + 100, kPeriodUs));
}

QNP_TEST(LatenessPaceOnlyTheTrailingSideChangesSpeedByDefault) {
    LatenessPaceController c;
    InputLatenessEstimator::Advantage ahead{true, 512, 1024, 0};
    int64_t now = 0;
    for (int i = 0; i < 40; ++i) {
        QNP_CHECK(c.update(ahead, now) == 0);
        now += 66000;
    }
    InputLatenessEstimator::Advantage behind{true, -512, 0, 1024};
    LatenessPaceController t;
    now = 0;
    int32_t ppm = 0;
    for (int i = 0; i < 40; ++i) {
        ppm = t.update(behind, now);
        now += 66000;
    }
    QNP_CHECK(ppm == -15000);
}

QNP_TEST(LatenessPaceSlewsByTwoThousandPpmPerUpdate) {
    LatenessPaceController c;
    InputLatenessEstimator::Advantage behind{true, -256, 0, 512};
    QNP_CHECK(c.update(behind, 0) == -2000);
    QNP_CHECK(c.update(behind, 66000) == -4000);
    QNP_CHECK(c.update(behind, 132000) == -6000);
    const int32_t settled = c.update(behind, 198000);
    QNP_CHECK(settled <= -7180 && settled > -7400);
    QNP_CHECK(c.update(behind, 264000) - settled >= -30);
}

QNP_TEST(LatenessPaceDeadBandLeavesTheProportionalTermOff) {
    LatenessPaceController c;
    InputLatenessEstimator::Advantage tiny{true, -20, 0, 40};
    const int32_t ppm = c.update(tiny, 0);
    QNP_CHECK(ppm == 0 || ppm == -1);
    QNP_CHECK(c.acting());
}

QNP_TEST(LatenessPaceHoldsWhenEitherSideJumps) {
    LatenessPaceController c;
    InputLatenessEstimator::Advantage steady{true, -64, 0, 128};
    int64_t now = 0;
    for (int i = 0; i < 4; ++i) {
        c.update(steady, now);
        now += 66000;
    }
    QNP_CHECK(c.acting());
    InputLatenessEstimator::Advantage jumped{true, -564, 0, 1128};
    const int32_t before = c.ppm();
    const int32_t held = c.update(jumped, now);
    QNP_CHECK(c.holding());
    QNP_CHECK(!c.acting());
    QNP_CHECK(held >= before);
    int32_t ppm = held;
    for (int i = 0; i < 6; ++i) {
        now += 66000;
        ppm = c.update(jumped, now);
    }
    QNP_CHECK(!c.holding());
    QNP_CHECK(ppm < before);
}

QNP_TEST(LatenessPaceKeepsItsIntegralAcrossAnUnusableSampleAndAMatch) {
    LatenessPaceController c;
    InputLatenessEstimator::Advantage slightlyBehind{true, -100, 0, 200};
    int64_t now = 0;
    for (int i = 0; i < 200; ++i) {
        c.update(slightlyBehind, now);
        now += 66000;
    }
    const int32_t learned = c.integralPpm();
    QNP_CHECK(learned < -1000);
    c.update(InputLatenessEstimator::Advantage{}, now);
    const int32_t kept = c.integralPpm();
    QNP_CHECK(kept <= learned + 3 && kept < -1000);
    c.resetMatch();
    QNP_CHECK(c.integralPpm() == kept);
    QNP_CHECK(c.ppm() == 0);
    c.resetSession();
    QNP_CHECK(c.integralPpm() == 0);
}

QNP_TEST(LatenessModelATrailingPeerClosesAThreeFrameGap) {
    ModelPeer a;
    ModelPeer b;
    a.head = 3;
    const LatenessPaceConfig cfg{};
    const ModelResult r =
        runModel(a, b, 70000, 12000000, 8000000, cfg, true);
    QNP_CHECK(r.worstLeadFrames < 0.5);
    QNP_CHECK(a.minPpm > -1000 && a.maxPpm == 0);
    QNP_CHECK(b.minPpm < -5000);
    QNP_CHECK(b.maxPpm == 0);

    ModelPeer c;
    ModelPeer d;
    c.head = 3;
    const ModelResult open =
        runModel(c, d, 70000, 12000000, 8000000, cfg, false);
    QNP_CHECK(open.worstLeadFrames > 2.5);
}

QNP_TEST(LatenessModelAClockOffsetIsLearnedNotChased) {
    ModelPeer a;
    ModelPeer b;
    b.crystal = 0.0005;
    const LatenessPaceConfig cfg{};
    const ModelResult r =
        runModel(a, b, 70000, 90000000, 30000000, cfg, true);
    QNP_CHECK(r.worstLeadFrames < 0.5);
    QNP_CHECK(b.controller.integralPpm() < -200);
    QNP_CHECK(a.controller.integralPpm() > -100);

    ModelPeer c;
    ModelPeer d;
    d.crystal = 0.0005;
    const ModelResult open =
        runModel(c, d, 70000, 90000000, 30000000, cfg, false);
    QNP_CHECK(open.worstLeadFrames > 2.0);
}

QNP_TEST(LatenessModelSymmetricModeSharesTheCorrection) {
    ModelPeer a;
    ModelPeer b;
    a.head = 3;
    LatenessPaceConfig cfg{};
    cfg.leaderSlowsDown = true;
    const ModelResult r =
        runModel(a, b, 70000, 12000000, 8000000, cfg, true);
    QNP_CHECK(r.worstLeadFrames < 0.5);
    QNP_CHECK(a.maxPpm > 5000);
    QNP_CHECK(b.minPpm < -5000);
}

QNP_TEST(LatenessPaceLeaksTheIntegralWhileItHasNoSignal) {
    LatenessPaceController c;
    InputLatenessEstimator::Advantage slightlyBehind{true, -100, 0, 200};
    int64_t now = 0;
    for (int i = 0; i < 200; ++i) {
        c.update(slightlyBehind, now);
        now += 66000;
    }
    const int32_t learned = c.integralPpm();
    for (int i = 0; i < 4000; ++i) {
        c.update(InputLatenessEstimator::Advantage{}, now);
        now += 66000;
    }
    QNP_CHECK(c.integralPpm() > learned / 20);
    QNP_CHECK(c.ppm() > learned / 20);
}

QNP_TEST(InputLatenessIgnoresTheNoFrameSentinel) {
    InputLatenessEstimator e;
    e.noteLocalPublish(0xFFFFFFFFu, 0);
    QNP_CHECK(!e.noteRemoteInput(10, 100, kPeriodUs));
    e.noteLocalPublish(50, 0);
    QNP_CHECK(!e.noteRemoteInput(0xFFFFFFFFu, 100, kPeriodUs));
    QNP_CHECK(e.noteRemoteInput(48, 200, kPeriodUs));
}

QNP_TEST(PaceModeDefaultsToLatenessUnlessDepth) {
    QNP_CHECK(parsePaceMode(nullptr) == PaceMode::Lateness);
    QNP_CHECK(parsePaceMode("") == PaceMode::Lateness);
    QNP_CHECK(parsePaceMode("depth") == PaceMode::Depth);
    QNP_CHECK(parsePaceMode("Depth") == PaceMode::Lateness);
    QNP_CHECK(parsePaceMode("depth ") == PaceMode::Lateness);
    QNP_CHECK(parsePaceMode("dep") == PaceMode::Lateness);
    QNP_CHECK(parsePaceMode("lateness") == PaceMode::Lateness);
    QNP_CHECK(paceTextEquals(paceModeName(PaceMode::Lateness), "lateness"));
    QNP_CHECK(paceTextEquals(paceModeName(PaceMode::Depth), "depth"));
    QNP_CHECK(parsePaceMode(paceModeName(PaceMode::Lateness))
              == PaceMode::Lateness);
}

QNP_TEST(PaceLeaderSlowsUnlessDisabled) {
    QNP_CHECK(parsePaceLeaderSlows(nullptr));
    QNP_CHECK(parsePaceLeaderSlows(""));
    QNP_CHECK(!parsePaceLeaderSlows("0"));
    QNP_CHECK(parsePaceLeaderSlows("true"));
    QNP_CHECK(parsePaceLeaderSlows("00"));
    QNP_CHECK(parsePaceLeaderSlows("1"));
}

QNP_TEST(LatenessUpdateGateOpensOncePerInterval) {
    LatenessUpdateGate gate;
    QNP_CHECK(gate.due(5000000));
    QNP_CHECK(!gate.due(5000000));
    QNP_CHECK(!gate.due(5065999));
    QNP_CHECK(gate.due(5066000));
    QNP_CHECK(!gate.due(5100000));
    int opened = 0;
    for (int64_t now = 5066000; now < 6066000; now += 16500) {
        if (gate.due(now)) ++opened;
    }
    QNP_CHECK(opened == 15);
    QNP_CHECK(gate.due(4000000));
    gate.reset();
    QNP_CHECK(gate.due(4000001));
}

QNP_TEST(LatenessClearSamplesKeepsTheAnchorAndThePeerValue) {
    InputLatenessEstimator e;
    int64_t now = 0;
    fillSteady(e, 100, 20, 2, 0, now);
    e.notePeerLateness(256, now);
    QNP_CHECK(e.advantage(now).valid);
    e.clearSamples();
    QNP_CHECK(e.sampleCount() == 0);
    QNP_CHECK(!e.advantage(now).valid);
    QNP_CHECK(e.wireValue(now) == kInputLatenessNone);
    QNP_CHECK(!e.noteRemoteInput(117, now, kPeriodUs));
    fillSteady(e, 120, 16, 2, 0, now);
    QNP_CHECK(e.advantage(now).valid);
    QNP_CHECK(e.advantage(now).localQ8 == 2 * 256);
}

QNP_TEST(LatenessDropDebtWaitsOnTimeTicksBetweenRepayments) {
    LatenessRepayConfig cfg{};
    cfg.onTimeTicks = 2;
    cfg.minBehindQ8 = 64;
    cfg.maxFrames = 3;
    LatenessDropDebt debt;
    debt.noteDropped(2, true, cfg);
    QNP_CHECK(debt.frames() == 2);
    QNP_CHECK(debt.due(true, -128, false, cfg) == 0);
    debt.noteOnTime(cfg);
    QNP_CHECK(debt.due(true, -128, false, cfg) == 0);
    debt.noteOnTime(cfg);
    QNP_CHECK(debt.due(true, -128, false, cfg) == 1);
    debt.noteRepaid(1);
    QNP_CHECK(debt.frames() == 1);
    QNP_CHECK(debt.due(true, -128, false, cfg) == 0);
    debt.noteOnTime(cfg);
    QNP_CHECK(debt.due(true, -128, false, cfg) == 0);
    debt.noteOnTime(cfg);
    QNP_CHECK(debt.due(true, -128, false, cfg) == 1);
}

QNP_TEST(LatenessOneHiddenFrameDoesNotClearTheRing) {
    QNP_CHECK(!latenessBatchInvalidatesSamples(0));
    QNP_CHECK(!latenessBatchInvalidatesSamples(1));
    QNP_CHECK(latenessBatchInvalidatesSamples(2));
    QNP_CHECK(latenessBatchInvalidatesSamples(6));

    InputLatenessEstimator e;
    int64_t now = 0;
    uint32_t head = 100;
    int valid = 0;
    int polls = 0;
    for (int batch = 0; batch < 20; ++batch) {
        fillSteady(e, head, 12, 2, 0, now);
        head += 12;
        ++polls;
        int32_t q8 = 0;
        if (e.localLatenessQ8(now, q8)) ++valid;
        e.clearSamples();
    }
    QNP_CHECK(polls == 20 && valid == 0);
}

namespace {

constexpr int64_t kStepUs = 66000;

InputLatenessEstimator::Advantage steadyAdvantage(int32_t localQ8,
                                                  int32_t peerQ8) {
    InputLatenessEstimator::Advantage adv;
    adv.valid = true;
    adv.localQ8 = localQ8;
    adv.peerQ8 = peerQ8;
    adv.advQ8 = (localQ8 - peerQ8) / 2;
    adv.skipFresh = true;
    adv.recentValid = true;
    adv.recentLocalQ8 = localQ8;
    return adv;
}

LatenessPaceConfig skipConfig() {
    LatenessPaceConfig cfg{};
    cfg.skipsEnabled = true;
    return cfg;
}

struct SkipSeen {
    uint32_t frames = 0;
    bool urgent = false;
    int64_t atUs = -1;
};

SkipSeen runUntilSkip(LatenessPaceController& c,
                      const InputLatenessEstimator::Advantage& adv,
                      int64_t& now, int updates,
                      const LatenessPaceConfig& cfg) {
    SkipSeen seen;
    for (int i = 0; i < updates; ++i) {
        const LatenessPaceStep step = c.step(adv, now, cfg);
        if (step.skipFrames != 0) {
            seen.frames = step.skipFrames;
            seen.urgent = step.skipUrgent;
            seen.atUs = now;
            return seen;
        }
        now += kStepUs;
    }
    return seen;
}

struct SkipPeer {
    InputLatenessEstimator estimator;
    LatenessPaceController controller;
    LatenessUpdateGate gate;
    LatenessSkipLedger ledger;
    double nextTickUs = 0.0;
    uint32_t head = 0;
    uint32_t lastRx = 0;
    bool hasRx = false;
    int32_t ppm = 0;
    uint32_t skipFrames = 0;
    uint32_t urgentSkips = 0;
    uint32_t stalledTicks = 0;
    int64_t frozenFromUs = -1;
    int64_t frozenUntilUs = -1;
    std::deque<ModelPacket> inbox;
};

struct SkipModel {
    int64_t latencyUs = 20000;
    uint32_t window = 8;
    int64_t outageFromUs = -1;
    int64_t outageUntilUs = -1;
    bool skips = true;
    int64_t durationUs = 0;
    int64_t settledAtUs = -1;
    double finalLead = 0.0;
};

double skipHeadAt(const SkipPeer& p, double nowUs) {
    const double period = kPeriodUs * (1.0 + p.ppm / 1.0e6);
    double fraction = 1.0 - (p.nextTickUs - nowUs) / period;
    if (fraction < 0.0) fraction = 0.0;
    if (fraction > 1.0) fraction = 1.0;
    return static_cast<double>(p.head) + fraction;
}

void runSkipModel(SkipPeer& a, SkipPeer& b, SkipModel& m) {
    LatenessPaceConfig cfg{};
    cfg.leaderSlowsDown = true;
    cfg.skipsEnabled = m.skips;
    SkipPeer* peers[2] = {&a, &b};
    int64_t inStepSinceUs = -1;
    for (int64_t now = 0; now < m.durationUs; now += 250) {
        for (int i = 0; i < 2; ++i) {
            SkipPeer& self = *peers[i];
            SkipPeer& other = *peers[1 - i];
            if (now >= self.frozenFromUs && now < self.frozenUntilUs) continue;
            while (!self.inbox.empty() && self.inbox.front().arriveUs <= now) {
                const ModelPacket packet = self.inbox.front();
                self.inbox.pop_front();
                if (!self.hasRx || packet.head > self.lastRx) {
                    self.lastRx = packet.head;
                    self.hasRx = true;
                }
                self.estimator.noteRemoteInput(packet.head, now, kPeriodUs);
                self.estimator.notePeerLateness(packet.lateness, now);
            }
            if (static_cast<double>(now) < self.nextTickUs) continue;
            if (static_cast<double>(now) - self.nextTickUs > kPeriodUs)
                self.nextTickUs = static_cast<double>(now);
            if (self.gate.due(now)) {
                self.controller.setSkipPending(self.ledger.owed());
                const LatenessPaceStep step = self.controller.step(
                    self.controller.observe(self.estimator, now), now, cfg);
                self.ppm = step.ppm;
                if (step.skipFrames != 0) {
                    self.ledger.request(step.skipFrames, step.skipUrgent,
                                        step.skipAdvQ8);
                    self.estimator.clearForSkip();
                    if (step.skipUrgent) ++self.urgentSkips;
                }
            }
            const bool blocked = self.hasRx
                && self.head >= self.lastRx + m.window;
            if (blocked) {
                ++self.stalledTicks;
                self.controller.noteWindowStall(now);
            }
            if (self.ledger.owed()) {
                ++self.skipFrames;
                if (self.ledger.takeTick()) {
                    self.controller.noteSkipTaken(now, 2 * m.latencyUs);
                    self.estimator.clearForSkip();
                }
            } else if (!blocked) {
                ++self.head;
                self.estimator.noteLocalPublish(self.head, now);
            }
            self.nextTickUs += kPeriodUs * (1.0 + self.ppm / 1.0e6);
            const bool lost = i == 0 && now >= m.outageFromUs
                && now < m.outageUntilUs;
            if (!lost) {
                other.inbox.push_back({now + m.latencyUs, self.head,
                                       self.estimator.wireValue(now)});
            }
        }
        const double lead = skipHeadAt(a, static_cast<double>(now))
            - skipHeadAt(b, static_cast<double>(now));
        m.finalLead = lead;
        const bool disturbed = now < m.outageUntilUs
            || now < a.frozenUntilUs || now < b.frozenUntilUs;
        if (disturbed || std::fabs(lead) >= 1.0) {
            inStepSinceUs = -1;
            m.settledAtUs = -1;
        } else if (inStepSinceUs < 0) {
            inStepSinceUs = now;
            m.settledAtUs = now;
        }
    }
}

}

QNP_TEST(LatenessRecentValueUsesTheNewestSixteenSamples) {
    InputLatenessEstimator e;
    int64_t now = 0;
    fillSteady(e, 100, 16, 2, 0, now);
    fillSteady(e, 116, 16, 2, kPeriodUs, now);
    int32_t all = 0;
    int32_t recent = 0;
    QNP_REQUIRE(e.localLatenessQ8(now, all));
    QNP_REQUIRE(e.localLatenessRecentQ8(now, false, 0, recent));
    QNP_CHECK(all == 2 * 256);
    QNP_CHECK(recent == 3 * 256);
}

QNP_TEST(LatenessRecentValueCountsOnlySamplesAfterAStall) {
    InputLatenessEstimator e;
    int64_t now = 0;
    fillSteady(e, 100, 29, 2, 0, now);
    const int64_t cut = now - 1;
    fillSteady(e, 129, 3, 2, kPeriodUs, now);
    int32_t recent = 0;
    QNP_CHECK(!e.localLatenessRecentQ8(now, true, cut, recent));
    fillSteady(e, 132, 1, 2, kPeriodUs, now);
    QNP_REQUIRE(e.localLatenessRecentQ8(now, true, cut, recent));
    QNP_CHECK(recent == 3 * 256);
    QNP_REQUIRE(e.localLatenessRecentQ8(now, false, 0, recent));
    QNP_CHECK(recent == 2 * 256);
}

QNP_TEST(LatenessAdvantageReportsFreshnessForASkipAndASilentPeer) {
    InputLatenessEstimator e;
    int64_t now = 0;
    fillSteady(e, 100, 20, 2, 0, now);
    e.notePeerLateness(256, now);
    QNP_CHECK(e.advantage(now).skipFresh);
    QNP_CHECK(!e.advantage(now).peerSilent);
    QNP_CHECK(e.advantage(now + 200000).skipFresh);
    const InputLatenessEstimator::Advantage late = e.advantage(now + 300000);
    QNP_CHECK(late.valid && !late.skipFresh && late.peerSilent);
    e.clearForSkip();
    QNP_CHECK(e.sampleCount() == 0);
    QNP_CHECK(!e.advantage(now).peerSilent);
}

QNP_TEST(LatenessSlowSkipNeedsTwoSecondsOfUninterruptedAction) {
    LatenessPaceController c;
    const LatenessPaceConfig cfg = skipConfig();
    int64_t now = 1000000;
    const int64_t start = now;
    const SkipSeen seen =
        runUntilSkip(c, steadyAdvantage(7 * 256, 0), now, 100, cfg);
    QNP_CHECK(seen.frames == 3 && !seen.urgent);
    QNP_CHECK(seen.atUs - start >= 2000000);
    QNP_CHECK(seen.atUs - start < 2000000 + kStepUs);
    QNP_CHECK(c.skipPending());
    QNP_CHECK(c.ppm() == c.integralPpm());

    LatenessPaceController below;
    now = 1000000;
    QNP_CHECK(runUntilSkip(below, steadyAdvantage(5 * 256 + 200, 0), now,
                           100, cfg).frames == 0);

    LatenessPaceController off;
    now = 1000000;
    QNP_CHECK(runUntilSkip(off, steadyAdvantage(7 * 256, 0), now, 100,
                           LatenessPaceConfig{}).frames == 0);
}

QNP_TEST(LatenessSlowSkipNeedsValuesFromTheLastQuarterSecond) {
    LatenessPaceController c;
    InputLatenessEstimator::Advantage stale = steadyAdvantage(7 * 256, 0);
    stale.skipFresh = false;
    int64_t now = 0;
    QNP_CHECK(runUntilSkip(c, stale, now, 100, skipConfig()).frames == 0);
    QNP_CHECK(runUntilSkip(c, steadyAdvantage(7 * 256, 0), now, 2,
                           skipConfig()).frames == 3);
}

QNP_TEST(LatenessUpdateGapDropsTheCalmAndHoldsAQuarterSecond) {
    LatenessPaceController c;
    const LatenessPaceConfig cfg = skipConfig();
    const InputLatenessEstimator::Advantage ahead =
        steadyAdvantage(7 * 256, 0);
    int64_t now = 0;
    QNP_CHECK(runUntilSkip(c, ahead, now, 28, cfg).frames == 0);
    now += 300000;
    const int64_t resumed = now;
    QNP_CHECK(c.step(ahead, now, cfg).skipFrames == 0);
    QNP_CHECK(c.holding() && !c.acting());
    now += kStepUs;
    const SkipSeen seen = runUntilSkip(c, ahead, now, 100, cfg);
    QNP_CHECK(seen.frames == 3);
    QNP_CHECK(seen.atUs - resumed >= 250000 + 2000000);
}

QNP_TEST(LatenessOwedSkipAsksForNoSecondOneAndHoldsTheProportionalPart) {
    LatenessPaceController c;
    const LatenessPaceConfig cfg = skipConfig();
    const InputLatenessEstimator::Advantage ahead =
        steadyAdvantage(7 * 256, 0);
    int64_t now = 0;
    QNP_CHECK(runUntilSkip(c, ahead, now, 100, cfg).frames == 3);
    now += kStepUs;
    c.setSkipPending(true);
    for (int i = 0; i < 60; ++i) {
        const LatenessPaceStep step = c.step(ahead, now, cfg);
        QNP_CHECK(step.skipFrames == 0);
        QNP_CHECK(!c.acting());
        QNP_CHECK(step.ppm == c.integralPpm());
        now += kStepUs;
    }
    c.noteSkipTaken(now);
    QNP_CHECK(!c.skipPending());
    const int64_t taken = now;
    const SkipSeen again = runUntilSkip(c, ahead, now, 100, cfg);
    QNP_CHECK(again.frames == 3);
    QNP_CHECK(again.atUs - taken >= 2000000);
}

QNP_TEST(LatenessStopAtTheWindowShortensTheWaitAtFourFrames) {
    const LatenessPaceConfig cfg = skipConfig();
    LatenessPaceController c;
    int64_t now = 0;
    c.noteWindowStall(now);
    const SkipSeen quick =
        runUntilSkip(c, steadyAdvantage(9 * 256, 0), now, 100, cfg);
    QNP_CHECK(quick.frames == 4 && !quick.urgent);
    QNP_CHECK(quick.atUs >= 500000 && quick.atUs < 500000 + kStepUs);

    LatenessPaceController three;
    now = 0;
    three.noteWindowStall(now);
    const SkipSeen slow =
        runUntilSkip(three, steadyAdvantage(7 * 256, 0), now, 100, cfg);
    QNP_CHECK(slow.frames == 3);
    QNP_CHECK(slow.atUs >= 2000000);
}

QNP_TEST(LatenessSideBehindLeavesTheLeadToThePeersSkipAfterAStop) {
    const LatenessPaceConfig cfg = skipConfig();
    const InputLatenessEstimator::Advantage behind =
        steadyAdvantage(0, 9 * 256);
    LatenessPaceController waits;
    waits.noteWindowStall(0);
    QNP_CHECK(waits.step(behind, 0, cfg).ppm == 0);
    QNP_CHECK(waits.step(behind, kStepUs, cfg).ppm == 0);
    QNP_CHECK(waits.acting());

    LatenessPaceController steers;
    QNP_CHECK(steers.step(behind, 0, cfg).ppm == -2000);
}

QNP_TEST(LatenessFastSkipNeedsBothValuesToMoveApartAndAnInterruption) {
    const LatenessPaceConfig cfg = skipConfig();
    const InputLatenessEstimator::Advantage inStep =
        steadyAdvantage(2 * 256, 2 * 256);
    const InputLatenessEstimator::Advantage apart =
        steadyAdvantage(8 * 256, -4 * 256);

    LatenessPaceController c;
    int64_t now = 0;
    QNP_CHECK(runUntilSkip(c, inStep, now, 8, cfg).frames == 0);
    c.noteWindowStall(now);
    QNP_CHECK(c.step(apart, now, cfg).skipFrames == 0);
    now += kStepUs;
    const LatenessPaceStep fired = c.step(apart, now, cfg);
    QNP_CHECK(fired.skipFrames == 6 && fired.skipUrgent);
    QNP_CHECK(c.skipUrgent());

    LatenessPaceController noEvidence;
    now = 0;
    QNP_CHECK(runUntilSkip(noEvidence, inStep, now, 8, cfg).frames == 0);
    QNP_CHECK(runUntilSkip(noEvidence, apart, now, 6, cfg).frames == 0);

    LatenessPaceController oneWay;
    now = 0;
    QNP_CHECK(runUntilSkip(oneWay, inStep, now, 8, cfg).frames == 0);
    oneWay.noteWindowStall(now);
    const SkipSeen step = runUntilSkip(
        oneWay, steadyAdvantage(14 * 256, 2 * 256), now, 6, cfg);
    QNP_CHECK(!step.urgent);

    LatenessPaceController noBase;
    now = 0;
    noBase.noteWindowStall(now);
    QNP_CHECK(runUntilSkip(noBase, apart, now, 6, cfg).urgent == false);
}

QNP_TEST(LatenessFastSkipArmsOnPeerInterruptionWithoutSilence) {
    const LatenessPaceConfig cfg = skipConfig();
    const InputLatenessEstimator::Advantage inStep =
        steadyAdvantage(2 * 256, 2 * 256);
    InputLatenessEstimator::Advantage apart =
        steadyAdvantage(8 * 256, -4 * 256);
    apart.peerSilent = false;

    LatenessPaceController c;
    int64_t now = 0;
    QNP_CHECK(runUntilSkip(c, inStep, now, 8, cfg).frames == 0);
    c.notePeerInterruption(now);
    QNP_CHECK(c.step(apart, now, cfg).skipFrames == 0);
    now += kStepUs;
    const LatenessPaceStep fired = c.step(apart, now, cfg);
    QNP_CHECK(fired.skipFrames == 6 && fired.skipUrgent);
}

QNP_TEST(LatenessFastSkipTakesTheSmallerOfTheTwoMoves) {
    const LatenessPaceConfig cfg = skipConfig();
    LatenessPaceController c;
    int64_t now = 0;
    QNP_CHECK(runUntilSkip(c, steadyAdvantage(512, 512), now, 8, cfg).frames
              == 0);
    c.noteWindowStall(now);
    InputLatenessEstimator::Advantage second =
        steadyAdvantage(512 + 5 * 256, 512 - 11 * 256);
    QNP_CHECK(c.step(second, now, cfg).skipFrames == 0);
    now += kStepUs;
    const LatenessPaceStep fired = c.step(second, now, cfg);
    QNP_CHECK(fired.skipFrames == 5 && fired.skipUrgent);
}

QNP_TEST(LatenessFastSkipHoldsHalfASecondPlusHalfTheRoundTripAfterwards) {
    const LatenessPaceConfig cfg = skipConfig();
    LatenessPaceController c;
    int64_t now = 0;
    QNP_CHECK(runUntilSkip(c, steadyAdvantage(512, 512), now, 8, cfg).frames
              == 0);
    c.noteWindowStall(now);
    const InputLatenessEstimator::Advantage apart =
        steadyAdvantage(8 * 256, -4 * 256);
    (void)c.step(apart, now, cfg);
    now += kStepUs;
    QNP_REQUIRE(c.step(apart, now, cfg).skipUrgent);
    c.noteSkipTaken(now, 200000);
    QNP_CHECK(c.holding());
    const InputLatenessEstimator::Advantage behind =
        steadyAdvantage(0, 2 * 256);
    const int64_t taken = now;
    int32_t ppm = 0;
    while (now - taken < 600000) {
        now += kStepUs;
        if (now - taken >= 600000) break;
        ppm = c.step(behind, now, cfg).ppm;
        QNP_CHECK(c.holding() && ppm == 0);
    }
    ppm = c.step(behind, now, cfg).ppm;
    QNP_CHECK(!c.holding() && ppm == -2000);
}

QNP_TEST(LatenessReleaseKeepsTheIntegralAndDropsTheProportionalPart) {
    LatenessPaceController c;
    LatenessPaceConfig cfg{};
    cfg.leaderSlowsDown = true;
    const InputLatenessEstimator::Advantage ahead =
        steadyAdvantage(256, 0);
    int64_t now = 0;
    for (int i = 0; i < 50; ++i) {
        c.update(ahead, now, cfg);
        now += kStepUs;
    }
    QNP_CHECK(c.ppm() > c.integralPpm());
    c.release();
    QNP_CHECK(c.ppm() == c.integralPpm());
    QNP_CHECK(!c.acting());
}

QNP_TEST(LatenessSkipStartsOnlyOnAnUnchangedStickOrAfterTheWait) {
    constexpr uint16_t kDir = 0x0F00;
    constexpr uint16_t kRight = 0x0800;
    constexpr uint16_t kDown = 0x0200;
    constexpr uint16_t kA = 0x0001;
    uint16_t hist[10];
    for (uint16_t& w : hist) w = kRight;
    QNP_CHECK(latenessSkipMayStart(hist, 10, kRight, kDir, 0, false));
    QNP_CHECK(latenessSkipMayStart(hist, 10, kRight | kA, kDir, 0, false));
    QNP_CHECK(!latenessSkipMayStart(hist, 10, kDown, kDir, 0, false));
    QNP_CHECK(!latenessSkipMayStart(hist, 10, 0, kDir, 0, false));
    QNP_CHECK(!latenessSkipMayStart(hist, 4, kRight, kDir, 0, false));
    hist[6] = kDown;
    QNP_CHECK(!latenessSkipMayStart(hist, 10, kRight, kDir, 127, false));
    QNP_CHECK(latenessSkipMayStart(hist, 10, kRight, kDir, 128, false));
    QNP_CHECK(!latenessSkipMayStart(hist, 10, kRight, kDir, 7, true));
    QNP_CHECK(latenessSkipMayStart(hist, 10, kRight, kDir, 8, true));
    QNP_CHECK(latenessSkipMayStart(nullptr, 0, kDown, kDir, 128, false));
}

QNP_TEST(LatenessSkipLedgerTakesLaterFramesWithoutWaitingAgain) {
    constexpr uint16_t kDir = 0x0F00;
    uint16_t moving[10] = {0x0800, 0x0200, 0x0800, 0x0200, 0x0800,
                           0x0200, 0x0800, 0x0200, 0x0800, 0x0200};
    LatenessSkipLedger ledger;
    QNP_CHECK(!ledger.owed());
    QNP_CHECK(!ledger.mayStart(moving, 10, 0x0800, kDir));
    ledger.request(3, false, 900);
    QNP_CHECK(ledger.owed() && ledger.pending() == 3);
    QNP_CHECK(ledger.totalFrames() == 3 && ledger.advQ8() == 900);
    uint32_t waited = 0;
    while (!ledger.mayStart(moving, 10, 0x0800, kDir)) {
        ledger.noteWaited();
        ++waited;
    }
    QNP_CHECK(waited == kLatenessSkipMaxWaitTicks);
    QNP_CHECK(!ledger.started());
    QNP_CHECK(!ledger.takeTick());
    QNP_CHECK(ledger.started());
    QNP_CHECK(ledger.mayStart(moving, 10, 0x0800, kDir));
    QNP_CHECK(!ledger.takeTick());
    QNP_CHECK(ledger.takeTick());
    QNP_CHECK(!ledger.owed() && ledger.waitedTicks() == 0);
    QNP_CHECK(!ledger.takeTick());

    ledger.request(2, true, 1100);
    QNP_CHECK(!ledger.started() && ledger.totalFrames() == 2);
    for (uint32_t i = 0; i < kLatenessSkipUrgentMaxWaitTicks; ++i) {
        QNP_CHECK(!ledger.mayStart(moving, 10, 0x0800, kDir));
        ledger.noteWaited();
    }
    QNP_CHECK(ledger.mayStart(moving, 10, 0x0800, kDir));
}

QNP_TEST(LatenessStopAtTheWindowPaysOneFrameOfAnOwedSkip) {
    LatenessSkipLedger ledger;
    QNP_CHECK(!ledger.stallPays());
    ledger.request(2, false, 700);
    QNP_CHECK(!ledger.stallPays());
    QNP_CHECK(ledger.pending() == 1);
    QNP_CHECK(ledger.stallPays());
    QNP_CHECK(!ledger.owed());
    ledger.request(4, false, 1100);
    ledger.request(3, false, 800);
    QNP_CHECK(ledger.pending() == 4);
    ledger.cancel();
    QNP_CHECK(!ledger.owed());
}

QNP_TEST(LatenessSkippedTickKeepsItsButtonsAndDropsItsDirection) {
    constexpr uint16_t kButtons = 0x000F;
    LatenessSkipLedger ledger;
    ledger.carryButtons(0x0801, kButtons);
    ledger.carryButtons(0x0204, kButtons);
    QNP_CHECK(ledger.takeCarry() == 0x0005);
    QNP_CHECK(ledger.takeCarry() == 0);
}

QNP_TEST(PaceSkipsAreOnUnlessTheTextIsExactlyZero) {
    QNP_CHECK(parsePaceSkipEnabled(nullptr));
    QNP_CHECK(parsePaceSkipEnabled(""));
    QNP_CHECK(parsePaceSkipEnabled("1"));
    QNP_CHECK(parsePaceSkipEnabled("00"));
    QNP_CHECK(!parsePaceSkipEnabled("0"));
}

QNP_TEST(LatenessModelAOneWayOutageIsGivenBackByTheSideAhead) {
    SkipPeer a;
    SkipPeer b;
    SkipModel m;
    m.outageFromUs = 4000000;
    m.outageUntilUs = 4500000;
    m.durationUs = 10000000;
    runSkipModel(a, b, m);
    QNP_CHECK(std::fabs(m.finalLead) < 1.0);
    QNP_CHECK(m.settledAtUs >= 0 && m.settledAtUs < m.outageUntilUs + 1000000);
    QNP_CHECK(a.skipFrames >= 4 && b.skipFrames == 0);
    QNP_CHECK(a.urgentSkips == 1);
    QNP_CHECK(a.stalledTicks > 0 && b.stalledTicks > 0);

    SkipPeer c;
    SkipPeer d;
    SkipModel control;
    control.outageFromUs = 4000000;
    control.outageUntilUs = 4500000;
    control.durationUs = 10000000;
    control.skips = false;
    runSkipModel(c, d, control);
    QNP_CHECK(c.skipFrames + d.skipFrames == 0);
    QNP_CHECK(control.settledAtUs < 0
              || control.settledAtUs > m.settledAtUs + 1000000);
}

QNP_TEST(LatenessModelALocalFreezeIsGivenBackByTheSideAhead) {
    SkipPeer a;
    SkipPeer b;
    SkipModel m;
    a.frozenFromUs = 4000000;
    a.frozenUntilUs = 4650000;
    m.durationUs = 10000000;
    runSkipModel(a, b, m);
    QNP_CHECK(std::fabs(m.finalLead) < 1.0);
    QNP_CHECK(m.settledAtUs >= 0 && m.settledAtUs < a.frozenUntilUs + 1000000);
    QNP_CHECK(b.skipFrames >= 4 && b.urgentSkips == 1);
    QNP_CHECK(a.skipFrames == 0 && a.stalledTicks == 0);
}

QNP_TEST(LatenessCatchupMinParsesOneDigitAndDefaultsToThree) {
    QNP_CHECK(parsePaceCatchupMin(nullptr) == 3u);
    QNP_CHECK(parsePaceCatchupMin("") == 3u);
    QNP_CHECK(parsePaceCatchupMin("x") == 3u);
    QNP_CHECK(parsePaceCatchupMin("12") == 3u);
    QNP_CHECK(parsePaceCatchupMin("0") == 0u);
    QNP_CHECK(parsePaceCatchupMin("5") == 5u);
}

QNP_TEST(LatenessCatchupIsOffBelowTheThresholdAndBoundedAboveIt) {
    LatenessCatchupInputs in;
    in.lateValid = true;
    in.advQ8 = -2 * 256 - 200;
    QNP_CHECK(latenessCatchupAllowance(in) == 0u);
    in.advQ8 = -3 * 256;
    QNP_CHECK(latenessCatchupAllowance(in) == 1u);
    in.advQ8 = -6 * 256;
    QNP_CHECK(latenessCatchupAllowance(in) == 4u);
    in.advQ8 = -40 * 256;
    QNP_CHECK(latenessCatchupAllowance(in) == kLatenessCatchupMaxFrames);
    in.advQ8 = 5 * 256;
    QNP_CHECK(latenessCatchupAllowance(in) == 0u);
}

QNP_TEST(LatenessCatchupFallsBackToTheFrontierWithoutASample) {
    LatenessCatchupInputs in;
    in.frontierValid = true;
    in.frontierAdvantage = -7;
    QNP_CHECK(latenessCatchupAllowance(in) == 5u);
    in.lateValid = true;
    in.advQ8 = -256;
    QNP_CHECK(latenessCatchupAllowance(in) == 0u);
    in.lateValid = false;
    in.frontierValid = false;
    QNP_CHECK(latenessCatchupAllowance(in) == 0u);
}

QNP_TEST(LatenessCatchupLeavesALeadToASkip) {
    LatenessCatchupInputs in;
    in.lateValid = true;
    in.advQ8 = -6 * 256;
    in.peerSkipExpected = true;
    QNP_CHECK(latenessCatchupAllowance(in) == 0u);
    in.peerSkipExpected = false;
    in.skipOwed = true;
    QNP_CHECK(latenessCatchupAllowance(in) == 0u);
}

QNP_TEST(LatenessCatchupThresholdZeroKeepsTheOldCatchup) {
    LatenessCatchupInputs in;
    in.minFrames = 0u;
    QNP_CHECK(latenessCatchupAllowance(in) == kLatenessCatchupMaxFrames);
    in.peerSkipExpected = true;
    QNP_CHECK(latenessCatchupAllowance(in) == kLatenessCatchupMaxFrames);
}

QNP_TEST(LatenessShiftLocalMovesEverySample) {
    InputLatenessEstimator e;
    int64_t now = 1000000;
    fillSteady(e, 100, 20, 3, 0, now);
    int32_t before = 0;
    QNP_REQUIRE(e.localLatenessQ8(now, before));
    e.shiftLocal(-256);
    int32_t after = 0;
    QNP_REQUIRE(e.localLatenessQ8(now, after));
    QNP_CHECK(after == before - 256);
}

QNP_TEST(LatenessAnUnknownWholeFrameStepHoldsTheController) {
    LatenessPaceController c;
    LatenessPaceConfig cfg{};
    cfg.leaderSlowsDown = true;
    cfg.holdStepQ8 = 192;
    int64_t now = 0;
    for (int i = 0; i < 8; ++i, now += kStepUs)
        c.step(steadyAdvantage(700, 300), now, cfg);
    QNP_CHECK(c.acting());
    c.step(steadyAdvantage(700 - 256, 300), now, cfg);
    QNP_CHECK(c.holding());
    QNP_CHECK(c.holdsEntered() == 1u);
    QNP_CHECK(c.heldUpdates() == 1u);
}

QNP_TEST(LatenessAKnownStepAndItsEchoDoNotHoldTheController) {
    LatenessPaceController c;
    LatenessPaceConfig cfg{};
    cfg.leaderSlowsDown = true;
    cfg.holdStepQ8 = 192;
    int64_t now = 0;
    for (int i = 0; i < 8; ++i, now += kStepUs)
        c.step(steadyAdvantage(700, 300), now, cfg);
    c.noteKnownStep(-256, now);
    c.step(steadyAdvantage(700 - 256, 300), now, cfg);
    QNP_CHECK(!c.holding());
    now += kStepUs;
    for (int i = 0; i < 5; ++i, now += kStepUs)
        c.step(steadyAdvantage(700 - 256, 300), now, cfg);
    c.step(steadyAdvantage(700 - 256, 300 + 256), now, cfg);
    QNP_CHECK(!c.holding());
    QNP_CHECK(c.acting());
    QNP_CHECK(c.holdsEntered() == 0u);
    now += kStepUs;
    c.step(steadyAdvantage(700 - 256, 300 + 512), now, cfg);
    QNP_CHECK(c.holding());
}

QNP_TEST(LatenessAKnownStepEchoExpires) {
    LatenessPaceController c;
    LatenessPaceConfig cfg{};
    cfg.leaderSlowsDown = true;
    cfg.holdStepQ8 = 192;
    int64_t now = 0;
    for (int i = 0; i < 8; ++i, now += kStepUs)
        c.step(steadyAdvantage(700, 300), now, cfg);
    c.noteKnownStep(-256, now);
    for (int i = 0; i < 30; ++i, now += kStepUs)
        c.step(steadyAdvantage(700 - 256, 300), now, cfg);
    c.step(steadyAdvantage(700 - 256, 300 + 256), now, cfg);
    QNP_CHECK(c.holding());
}

namespace {

struct QohPeer {
    InputLatenessEstimator estimator;
    LatenessPaceController controller;
    LatenessUpdateGate gate;
    double nextTickUs = 0.0;
    double crystal = 0.0;
    bool cpuLimited = false;
    int64_t hitchEveryUs = 0;
    int64_t nextHitchUs = 0;
    int64_t busyUntilUs = 0;
    uint32_t head = 0;
    uint32_t lastRx = 0;
    int64_t lastRxUs = 0;
    bool hasRx = false;
    int32_t ppm = 0;
    uint32_t debt = 0;
    uint32_t hiddenFrames = 0;
    uint32_t batches = 0;
    uint32_t droppedFrames = 0;
    std::deque<ModelPacket> inbox;
};

struct QohModel {
    bool newRules = true;
    int64_t latencyUs = 78000;
    uint32_t window = 6;
    uint32_t inputDelay = 2;
    int64_t durationUs = 0;
    int64_t measureFromUs = 0;
    double meanAbsLead = 0.0;
    double finalLead = 0.0;
    double worstLead = 0.0;
};

double qohHeadAt(const QohPeer& p, double nowUs) {
    double fraction = 1.0 - (p.nextTickUs - nowUs) / kPeriodUs;
    if (fraction < 0.0) fraction = 0.0;
    if (fraction > 1.0) fraction = 1.0;
    return static_cast<double>(p.head) + fraction;
}

void runQohModel(QohPeer& a, QohPeer& b, QohModel& m) {
    LatenessPaceConfig cfg{};
    cfg.leaderSlowsDown = m.newRules;
    QohPeer* peers[2] = {&a, &b};
    double sum = 0.0;
    int64_t samples = 0;
    for (int64_t now = 0; now < m.durationUs; now += 250) {
        for (int i = 0; i < 2; ++i) {
            QohPeer& self = *peers[i];
            QohPeer& other = *peers[1 - i];
            while (!self.inbox.empty() && self.inbox.front().arriveUs <= now) {
                const ModelPacket packet = self.inbox.front();
                self.inbox.pop_front();
                if (!self.hasRx || packet.head > self.lastRx) {
                    self.lastRx = packet.head;
                    self.lastRxUs = now;
                    self.hasRx = true;
                }
                self.estimator.noteRemoteInput(packet.head, now, kPeriodUs);
                self.estimator.notePeerLateness(packet.lateness, now);
            }
            if (static_cast<double>(now) < self.nextTickUs) continue;
            if (self.hitchEveryUs > 0 && now >= self.nextHitchUs) {
                self.nextHitchUs += self.hitchEveryUs;
                self.busyUntilUs = now + kPeriodUs * 14 / 10;
            }
            if (now < self.busyUntilUs) {
                continue;
            }
            const double lateUs = static_cast<double>(now) - self.nextTickUs;
            if (lateUs > kPeriodUs) {
                const int32_t dropped = static_cast<int32_t>(lateUs / kPeriodUs);
                self.nextTickUs = static_cast<double>(now);
                self.droppedFrames += static_cast<uint32_t>(dropped);
                if (m.newRules) {
                    self.estimator.shiftLocal(-dropped * kLatenessQ8One);
                    self.controller.noteKnownStep(
                        -dropped * kLatenessQ8One, now);
                }
            }
            if (self.gate.due(now)) {
                self.ppm = self.controller
                    .step(self.controller.observe(self.estimator, now), now,
                          cfg)
                    .ppm;
            }
            const int64_t confirmedHead = self.hasRx
                ? static_cast<int64_t>(self.lastRx) + m.inputDelay : 0;
            const uint32_t depth = self.hasRx
                    && static_cast<int64_t>(self.head) > confirmedHead
                ? static_cast<uint32_t>(self.head - confirmedHead) : 0u;
            const bool blocked = self.hasRx && depth >= m.window;
            if (blocked) {
                if (self.debt < 8u) ++self.debt;
            } else {
                const int32_t staleFrames = static_cast<int32_t>(
                    (now - self.lastRxUs + m.latencyUs + kPeriodUs / 2)
                    / kPeriodUs);
                const int32_t frontierAdv = self.hasRx
                    ? static_cast<int32_t>(self.head)
                        - (static_cast<int32_t>(self.lastRx) + staleFrames)
                    : 0;
                uint32_t wanted = self.debt;
                if (frontierAdv < -3) {
                    const uint32_t behindBy =
                        static_cast<uint32_t>(-frontierAdv - 3);
                    if (behindBy > wanted) wanted = behindBy;
                }
                uint32_t extra = wanted > 3u ? 3u : wanted;
                uint32_t headroom =
                    m.window > depth + 1u ? m.window - depth - 1u : 0u;
                const uint32_t lead = confirmedHead
                        > static_cast<int64_t>(self.head)
                    ? static_cast<uint32_t>(confirmedHead - self.head) : 0u;
                uint32_t confirmed =
                    lead > m.inputDelay + 2u ? lead - m.inputDelay - 2u : 0u;
                if (confirmed > 8u) confirmed = 8u;
                if (m.newRules) {
                    const InputLatenessEstimator::Advantage adv =
                        self.controller.observe(self.estimator, now);
                    LatenessCatchupInputs gate;
                    gate.lateValid = adv.valid;
                    gate.advQ8 = adv.advQ8;
                    gate.frontierValid = self.hasRx;
                    gate.frontierAdvantage = frontierAdv;
                    gate.peerSkipExpected =
                        self.controller.peerSkipExpected();
                    const uint32_t allowance = latenessCatchupAllowance(gate);
                    if (allowance == 0u) self.debt = 0u;
                    if (headroom > allowance) headroom = allowance;
                    if (confirmed > allowance) confirmed = allowance;
                }
                if (extra > headroom) extra = headroom;
                if (confirmed > extra) extra = confirmed;
                self.debt = extra >= self.debt ? 0u : self.debt - extra;
                self.head += 1u + extra;
                self.estimator.noteLocalPublish(self.head, now);
                if (extra != 0u) {
                    ++self.batches;
                    self.hiddenFrames += extra;
                    if (m.newRules) {
                        const int32_t q8 =
                            static_cast<int32_t>(extra) * kLatenessQ8One;
                        self.estimator.shiftLocal(q8);
                        self.controller.noteKnownStep(q8, now);
                    }
                }
            }
            double period = kPeriodUs * (1.0 + self.ppm / 1.0e6)
                * (1.0 + self.crystal);
            if (self.cpuLimited && period < kPeriodUs) period = kPeriodUs;
            self.nextTickUs += period;
            other.inbox.push_back({now + m.latencyUs, self.head,
                                   self.estimator.wireValue(now)});
        }
        const double lead = qohHeadAt(a, static_cast<double>(now))
            - qohHeadAt(b, static_cast<double>(now));
        m.finalLead = lead;
        if (now >= m.measureFromUs) {
            sum += std::fabs(lead);
            ++samples;
            if (std::fabs(lead) > m.worstLead) m.worstLead = std::fabs(lead);
        }
    }
    m.meanAbsLead = samples > 0 ? sum / static_cast<double>(samples) : 0.0;
}

void seedQohPeers(QohPeer& a, QohPeer& b, uint32_t leadFrames) {
    a.head = 1000u + leadFrames;
    b.head = 1000u;
    b.cpuLimited = true;
    b.crystal = 300.0e-6;
}

}

QNP_TEST(LatenessQohModelACpuLimitedTrailerConvergesWithTheNewRules) {
    QohPeer a, b;
    seedQohPeers(a, b, 2);
    QohModel m;
    m.newRules = true;
    m.durationUs = 60000000;
    m.measureFromUs = 30000000;
    runQohModel(a, b, m);
    std::printf("qoh-model new steady: mean=%.3f worst=%.3f final=%.3f "
                "batchesB=%u hiddenB=%u\n",
                m.meanAbsLead, m.worstLead, m.finalLead, b.batches,
                b.hiddenFrames);
    QNP_CHECK(m.worstLead < 0.5);
    QNP_CHECK(b.batches == 0u);
}

QNP_TEST(LatenessQohModelACpuLimitedTrailerStaysBehindWithTheOldRules) {
    QohPeer a, b;
    seedQohPeers(a, b, 2);
    QohModel m;
    m.newRules = false;
    m.durationUs = 60000000;
    m.measureFromUs = 30000000;
    runQohModel(a, b, m);
    std::printf("qoh-model old steady: mean=%.3f worst=%.3f final=%.3f "
                "batchesB=%u hiddenB=%u\n",
                m.meanAbsLead, m.worstLead, m.finalLead, b.batches,
                b.hiddenFrames);
    QNP_CHECK(m.meanAbsLead > 1.5);
}

namespace {

double qohHitchMean(bool newRules, int64_t hitchEveryUs) {
    QohPeer a, b;
    seedQohPeers(a, b, 0);
    b.hitchEveryUs = hitchEveryUs;
    b.nextHitchUs = 1000000;
    QohModel m;
    m.newRules = newRules;
    m.durationUs = 120000000;
    m.measureFromUs = 40000000;
    runQohModel(a, b, m);
    std::printf("qoh-model %s hitch every %lld ms: mean=%.3f worst=%.3f "
                "dropsB=%u batchesB=%u hiddenB=%u heldA=%u/%u heldB=%u/%u\n",
                newRules ? "new" : "old",
                static_cast<long long>(hitchEveryUs / 1000), m.meanAbsLead,
                m.worstLead, b.droppedFrames, b.batches, b.hiddenFrames,
                a.controller.heldUpdates(), a.controller.updates(),
                b.controller.heldUpdates(), b.controller.updates());
    return m.meanAbsLead;
}

}

QNP_TEST(LatenessQohModelADroppedFrameEveryEightSecondsStaysUnderHalfAFrame) {
    QNP_CHECK(qohHitchMean(true, 8000000) < 0.5);
    QNP_CHECK(qohHitchMean(false, 8000000) > 1.5);
}

QNP_TEST(LatenessQohModelADroppedFrameEveryFourSecondsIsBoundedByTheGain) {
    QNP_CHECK(qohHitchMean(true, 4000000) < 0.75);
    QNP_CHECK(qohHitchMean(false, 4000000) > 1.5);
}

QNP_TEST(LatenessAJumpHoldKeepsTheProportionalPart) {
    LatenessPaceController c;
    LatenessPaceConfig cfg{};
    cfg.leaderSlowsDown = true;
    int64_t now = 0;
    for (int i = 0; i < 12; ++i, now += kStepUs)
        c.step(steadyAdvantage(512, 0), now, cfg);
    const int32_t before = c.ppm();
    QNP_CHECK(before > 6000);
    const int32_t integral = c.integralPpm();
    c.step(steadyAdvantage(512 + 600, 0), now, cfg);
    QNP_CHECK(c.holding() && !c.acting());
    QNP_CHECK(c.ppm() == before);
    QNP_CHECK(c.integralPpm() == integral);

    now += cfg.holdUs + kStepUs;
    c.step(steadyAdvantage(512, 0), now, cfg);
    QNP_CHECK(c.holding());
    QNP_CHECK(c.ppm() == before - cfg.slewPpmPerUpdate);
}

QNP_TEST(LatenessIntegralStopsAtTheLimitAndOutsideItsZone) {
    LatenessPaceConfig cfg{};
    cfg.leaderSlowsDown = true;
    LatenessPaceController far;
    LatenessPaceController saturated;
    LatenessPaceController inside;
    LatenessPaceConfig low = cfg;
    low.maxPpm = 3000;
    int64_t now = 0;
    for (int i = 0; i < 200; ++i, now += kStepUs) {
        far.step(steadyAdvantage(3 * cfg.integralZoneQ8, 0), now, cfg);
        saturated.step(steadyAdvantage(400, 0), now, low);
        inside.step(steadyAdvantage(400, 0), now, cfg);
    }
    QNP_CHECK(far.integralPpm() == 0);
    QNP_CHECK(saturated.integralPpm() == 0);
    QNP_CHECK(inside.integralPpm() > 2000);
}

QNP_TEST(LatenessAnOwedRepaymentIsNotLearned) {
    LatenessPaceConfig cfg{};
    cfg.leaderSlowsDown = true;
    LatenessPaceController c;
    c.setRepayOwed(true);
    int64_t now = 0;
    for (int i = 0; i < 20; ++i, now += kStepUs)
        c.step(steadyAdvantage(0, 256), now, cfg);
    QNP_CHECK(c.ppm() == 0 && c.integralPpm() == 0);
    c.setRepayOwed(false);
    c.step(steadyAdvantage(0, 256), now, cfg);
    QNP_CHECK(c.ppm() < 0);
}

QNP_TEST(LatenessDropDebtIsPaidOnlyBehindAndOnTime) {
    LatenessDropDebt debt;
    debt.noteDropped(1, true);
    QNP_CHECK(debt.due(true, -256, false) == 0u);
    debt.noteOnTime();
    QNP_CHECK(debt.due(true, -256, false) == 0u);
    debt.noteOnTime();
    QNP_CHECK(debt.due(true, -256, false) == 1u);
    QNP_CHECK(debt.due(true, 0, false) == 0u);
    QNP_CHECK(debt.due(false, -256, false) == 0u);
    QNP_CHECK(debt.due(true, -256, true) == 0u);
    debt.noteRepaid(1);
    QNP_CHECK(debt.frames() == 0u && debt.repaidFrames() == 1u);
    debt.reset();
    QNP_CHECK(debt.repaidFrames() == 1u);

    debt.noteDropped(2, false);
    QNP_CHECK(debt.frames() == 0u);
    debt.noteDropped(2, true);
    debt.noteDropped(2, true);
    QNP_CHECK(debt.frames() == LatenessRepayConfig{}.maxFrames);
    debt.noteDropped(10, true);
    QNP_CHECK(debt.frames() == 0u);

    debt.noteDropped(1, true);
    for (uint32_t i = 0; i <= LatenessRepayConfig{}.expireTicks; ++i)
        debt.noteOnTime();
    QNP_CHECK(debt.frames() == 0u);
}

QNP_TEST(LatenessDropDebtIsNeverPaidWhileEveryFrameIsLate) {
    LatenessDropDebt debt;
    for (int i = 0; i < 100; ++i) {
        debt.noteDropped(1, true);
        QNP_CHECK(debt.due(true, -512, false) == 0u);
        debt.noteOnTime();
        QNP_CHECK(debt.due(true, -512, false) == 0u);
    }
}

QNP_TEST(PaceRepayIsOnUnlessTheTextIsExactlyZero) {
    QNP_CHECK(parsePaceRepayEnabled(nullptr));
    QNP_CHECK(parsePaceRepayEnabled(""));
    QNP_CHECK(parsePaceRepayEnabled("1"));
    QNP_CHECK(!parsePaceRepayEnabled("0"));
}

QNP_TEST(LatenessWindowReportsRangesAndSignFlips) {
    LatenessWindow w;
    w.add(true, 100, 500);
    w.add(true, -50, -500);
    w.add(false, 9999, 0);
    w.add(true, 10, 300);
    const LatenessWindow first = w.take();
    QNP_CHECK(first.advMinQ8 == -50 && first.advMaxQ8 == 100);
    QNP_CHECK(first.advMeanQ8() == 20);
    QNP_CHECK(first.ppmMin == -500 && first.ppmMax == 500);
    QNP_CHECK(first.ppmMean() == 75);
    QNP_CHECK(first.ppmFlips == 2u);
    QNP_CHECK(first.updates == 4u && first.validUpdates == 3u);
    w.add(true, 0, -1);
    QNP_CHECK(w.take().ppmFlips == 1u);
}

QNP_TEST(PacingRebaseKeepsThePartFrameOnlyWhenAsked) {
    NetplayPacingDeadline plain;
    plain.configure(1000);
    (void)plain.poll(5000);
    const PacingDeadlinePoll a = plain.poll(8300);
    QNP_CHECK(a.rebased() && a.rebasedDebtFrames == 2);
    QNP_CHECK(plain.idealDeadline() == 9300);

    NetplayPacingDeadline kept;
    kept.configure(1000);
    kept.setRebaseKeepsPhase(true);
    (void)kept.poll(5000);
    const PacingDeadlinePoll b = kept.poll(8300);
    QNP_CHECK(b.rebased() && b.rebasedDebtFrames == 2);
    QNP_CHECK(kept.idealDeadline() == 9000);
    kept.configure(1000);
    (void)kept.poll(5000);
    (void)kept.poll(8300);
    QNP_CHECK(kept.idealDeadline() == 9300);
}

namespace {

struct LoadPeer {
    InputLatenessEstimator estimator;
    LatenessPaceController controller;
    LatenessUpdateGate gate;
    LatenessDropDebt dropDebt;
    LatenessSkipLedger skip;
    NetplayPacingDeadline deadline;
    double hitchesPerSecond = 0.0;
    int64_t slowFromUs = 0;
    int64_t slowToUs = 0;
    int64_t slowFrameUs = 0;
    int64_t busyUntilUs = 0;
    int64_t nextResendUs = 0;
    uint32_t head = 1000;
    uint32_t lastHitchHead = 0;
    uint32_t lastRx = 0;
    int64_t lastRxUs = 0;
    bool hasRx = false;
    bool stopped = false;
    int32_t ppm = 0;
    double ppmTravel = 0.0;
    uint32_t ppmUpdates = 0;
    int32_t ppmPeak = 0;
    uint32_t skippedFrames = 0;
    std::vector<ModelPacket> inbox;
};

struct LoadModel {
    bool repay = true;
    bool reportLongStops = false;
    int64_t latencyUs = 78000;
    int64_t jitterUs = 3000;
    double loss = 0.0;
    int64_t outageFromUs = 0;
    int64_t outageToUs = 0;
    bool outageOnlyFromA = false;
    uint32_t window = 6;
    uint32_t inputDelay = 2;
    int64_t durationUs = 120000000;
    int64_t measureFromUs = 10000000;
    int64_t eventEndUs = 0;
    uint32_t seed = 1;
    LatenessPaceConfig cfg{};
    double meanLead = 0.0;
    double meanAbsLead = 0.0;
    double overshoot = 0.0;
    double settleSeconds = 0.0;
    double finalLead = 0.0;
};

double loadHeadAt(const LoadPeer& p, int64_t nowUs) {
    const double left = static_cast<double>(p.deadline.idealDeadline() - nowUs);
    double fraction = 1.0 - left / kPeriodUs;
    if (fraction < 0.0) fraction = 0.0;
    if (fraction > 1.0) fraction = 1.0;
    return static_cast<double>(p.head) + fraction;
}

class ModelRandom {
public:
    explicit ModelRandom(uint32_t seed) : _state(seed * 2654435761u + 1u) {}
    double unit() {
        _state ^= _state << 13;
        _state ^= _state >> 17;
        _state ^= _state << 5;
        return static_cast<double>(_state) / 4294967296.0;
    }

private:
    uint32_t _state;
};

void runLoadModel(LoadPeer& a, LoadPeer& b, LoadModel& m) {
    LatenessPaceConfig cfg = m.cfg;
    cfg.leaderSlowsDown = true;
    cfg.skipsEnabled = true;
    ModelRandom random(m.seed);
    LoadPeer* peers[2] = {&a, &b};
    for (LoadPeer* p : peers) {
        p->deadline.configure(kPeriodUs);
        p->deadline.setRebaseKeepsPhase(m.repay);
    }
    double sum = 0.0;
    double sumAbs = 0.0;
    int64_t samples = 0;
    int64_t outsideAtUs = m.eventEndUs;
    for (int64_t now = 1000; now < m.durationUs; now += 250) {
        for (int i = 0; i < 2; ++i) {
            LoadPeer& self = *peers[i];
            LoadPeer& other = *peers[1 - i];
            const auto send = [&] {
                self.nextResendUs = now + kPeriodUs;
                if (now >= m.outageFromUs && now < m.outageToUs
                    && (i == 0 || !m.outageOnlyFromA)) {
                    return;
                }
                if (random.unit() < m.loss) return;
                const int64_t jitter = static_cast<int64_t>(
                    random.unit() * static_cast<double>(m.jitterUs));
                other.inbox.push_back({now + m.latencyUs + jitter, self.head,
                                       self.estimator.wireValue(now)});
            };
            for (size_t k = 0; k < self.inbox.size();) {
                if (self.inbox[k].arriveUs > now) {
                    ++k;
                    continue;
                }
                const ModelPacket packet = self.inbox[k];
                self.inbox.erase(self.inbox.begin()
                                 + static_cast<std::ptrdiff_t>(k));
                if (!self.hasRx || packet.head > self.lastRx) {
                    self.lastRx = packet.head;
                    self.lastRxUs = now;
                    self.hasRx = true;
                }
                self.estimator.noteRemoteInput(packet.head, now, kPeriodUs);
                self.estimator.notePeerLateness(packet.lateness, now);
            }
            if (now < self.busyUntilUs) continue;
            const int64_t confirmed = self.hasRx
                ? static_cast<int64_t>(self.lastRx) + m.inputDelay : 0;
            const uint32_t depth =
                self.hasRx && static_cast<int64_t>(self.head) > confirmed
                ? static_cast<uint32_t>(self.head - confirmed) : 0u;
            const bool blocked = self.hasRx && depth >= m.window;
            if (blocked && !self.skip.owed()) {
                self.stopped = true;
                self.controller.noteWindowStall(now);
                self.deadline.semanticHold(now);
                if (now >= self.nextResendUs) send();
                self.busyUntilUs = now + 1000;
                continue;
            }
            if (now >= self.deadline.idealDeadline()
                && self.head != self.lastHitchHead) {
                self.lastHitchHead = self.head;
                if (random.unit() < self.hitchesPerSecond * 0.0165) {
                    self.busyUntilUs = now + static_cast<int64_t>(
                        kPeriodUs * (1.05 + 0.9 * random.unit()));
                    continue;
                }
            }
            const PacingDeadlinePoll poll = self.deadline.poll(now);
            if (!poll.ready()) continue;
            if (self.gate.due(now)) {
                self.controller.setSkipPending(self.skip.owed());
                self.controller.setRepayOwed(
                    m.repay && self.dropDebt.frames() != 0u);
                const LatenessPaceStep step = self.controller.step(
                    self.controller.observe(self.estimator, now), now, cfg);
                if (step.skipFrames != 0u) {
                    self.skip.request(step.skipFrames, step.skipUrgent,
                                      step.skipAdvQ8);
                    self.estimator.clearForSkip();
                }
                if (now >= m.measureFromUs) {
                    self.ppmTravel += std::abs(step.ppm - self.ppm);
                    ++self.ppmUpdates;
                    if (std::abs(step.ppm) > self.ppmPeak)
                        self.ppmPeak = std::abs(step.ppm);
                }
                self.ppm = step.ppm;
                self.deadline.setFrameTicks(
                    kPeriodUs + kPeriodUs * self.ppm / 1000000);
            }
            if (self.skip.owed()) {
                ++self.skippedFrames;
                if (self.skip.takeTick()) {
                    self.controller.noteSkipTaken(now, 2 * m.latencyUs);
                    self.estimator.clearForSkip();
                }
                send();
                continue;
            }
            uint32_t extra = 0;
            {
                const InputLatenessEstimator::Advantage adv =
                    self.controller.observe(self.estimator, now);
                LatenessCatchupInputs gate;
                gate.lateValid = adv.valid;
                gate.advQ8 = adv.advQ8;
                gate.peerSkipExpected = self.controller.peerSkipExpected();
                uint32_t allowance = latenessCatchupAllowance(gate);
                if (allowance == 0u && m.repay) {
                    allowance = self.dropDebt.due(
                        adv.valid, adv.advQ8, gate.peerSkipExpected);
                }
                const uint32_t headroom =
                    m.window > depth + 1u ? m.window - depth - 1u : 0u;
                extra = allowance < headroom ? allowance : headroom;
                if (extra > 3u) extra = 3u;
            }
            self.head += 1u + extra;
            self.estimator.noteLocalPublish(self.head, now);
            const auto known = [&](int32_t frames) {
                self.estimator.shiftLocal(frames * kLatenessQ8One);
                self.controller.noteKnownStep(frames * kLatenessQ8One, now);
            };
            if (extra != 0u) {
                known(static_cast<int32_t>(extra));
                self.dropDebt.noteRepaid(extra);
            }
            if (poll.rebased()) {
                const int64_t dropped = poll.rebasedDebtFrames > 64
                    ? 64 : poll.rebasedDebtFrames;
                if (m.reportLongStops
                    || latenessDropIsKnownStep(static_cast<uint32_t>(dropped))) {
                    known(-static_cast<int32_t>(dropped));
                }
                self.dropDebt.noteDropped(static_cast<uint32_t>(dropped),
                                          !self.stopped);
            } else {
                self.dropDebt.noteOnTime();
            }
            self.stopped = false;
            send();
            int64_t cost = 3000 * static_cast<int64_t>(extra);
            if (now >= self.slowFromUs && now < self.slowToUs)
                cost += self.slowFrameUs;
            self.busyUntilUs = now + cost;
        }
        if (now % 5000 != 0) continue;
        const double lead = loadHeadAt(a, now) - loadHeadAt(b, now);
        m.finalLead = lead;
        if (now >= m.measureFromUs) {
            sum += lead;
            sumAbs += std::fabs(lead);
            ++samples;
        }
        if (m.eventEndUs != 0 && now >= m.eventEndUs) {
            if (std::fabs(lead) > 0.75) outsideAtUs = now;
            if (-lead > m.overshoot) m.overshoot = -lead;
        }
    }
    m.meanLead = sum / static_cast<double>(samples);
    m.meanAbsLead = sumAbs / static_cast<double>(samples);
    m.settleSeconds =
        static_cast<double>(outsideAtUs - m.eventEndUs) / 1000000.0;
}

struct LoadTotals {
    double meanLead = 0.0;
    double meanAbsLead = 0.0;
    double travel = 0.0;
};

LoadTotals runLoadSeeds(const char* name, double hitchesA, double hitchesB,
                        const LoadModel& base) {
    constexpr int kSeeds = 6;
    LoadTotals t;
    for (int i = 0; i < kSeeds; ++i) {
        LoadPeer a, b;
        a.hitchesPerSecond = hitchesA;
        b.hitchesPerSecond = hitchesB;
        LoadModel m = base;
        m.seed = static_cast<uint32_t>(i + 1);
        runLoadModel(a, b, m);
        t.meanLead += m.meanLead / kSeeds;
        t.meanAbsLead += m.meanAbsLead / kSeeds;
        t.travel += (a.ppmTravel / a.ppmUpdates + b.ppmTravel / b.ppmUpdates)
            / (2 * kSeeds);
    }
    std::printf("load-model %s: mean=%+.3f meanAbs=%.3f ppmTravel=%.0f\n",
                name, t.meanLead, t.meanAbsLead, t.travel);
    return t;
}

void printEvent(const char* name, const LoadPeer& a, const LoadPeer& b,
                const LoadModel& m) {
    std::printf("load-model %s: overshoot=%.3f settle=%.2fs final=%+.3f "
                "skips=%u/%u integral=%d/%d\n",
                name, m.overshoot, m.settleSeconds, m.finalLead,
                a.skippedFrames, b.skippedFrames,
                a.controller.integralPpm(), b.controller.integralPpm());
}

}

QNP_TEST(LatenessLoadModelDroppedFramesAtHighLatencyDoNotLeaveAnOffset) {
    const LoadTotals repaid =
        runLoadSeeds("drops 0.5/1.4 per s, repaid", 0.5, 1.4, LoadModel{});
    QNP_CHECK(std::fabs(repaid.meanLead) < 0.15);
    QNP_CHECK(repaid.meanAbsLead < 0.4);
    QNP_CHECK(repaid.travel < 200.0);

    LoadModel old;
    old.repay = false;
    old.cfg.smoothDivisor = 1;
    old.cfg.integralZoneQ8 = 128;
    old.cfg.holdStepQ8 = 192;
    const LoadTotals lost =
        runLoadSeeds("drops 0.5/1.4 per s, lost", 0.5, 1.4, old);
    QNP_CHECK(lost.meanLead > 0.8);
    QNP_CHECK(lost.travel > 2.0 * repaid.travel);
}

QNP_TEST(LatenessLoadModelNoisyArrivalsDoNotMoveTheClocks) {
    LoadModel m;
    m.jitterUs = 25000;
    m.loss = 0.05;
    const LoadTotals t = runLoadSeeds("25 ms jitter, 5% loss", 0.0, 0.0, m);
    QNP_CHECK(std::fabs(t.meanLead) < 0.15);
    QNP_CHECK(t.meanAbsLead < 0.3);
    QNP_CHECK(t.travel < 250.0);
}

QNP_TEST(LatenessLoadModelACpuHogLeavesNoWindupBehind) {
    for (const int64_t frameUs : {17500, 25000}) {
        LoadPeer a, b;
        b.slowFromUs = 20000000;
        b.slowToUs = 30000000;
        b.slowFrameUs = frameUs;
        LoadModel m;
        m.latencyUs = 50000;
        m.durationUs = 60000000;
        m.eventEndUs = b.slowToUs;
        runLoadModel(a, b, m);
        printEvent("cpu hog", a, b, m);
        QNP_CHECK(m.overshoot < 1.0);
        QNP_CHECK(m.settleSeconds < 4.0);
        QNP_CHECK(std::fabs(m.finalLead) < 0.3);
    }
}

QNP_TEST(LatenessLoadModelAnOutageLeavesNoWindupBehind) {
    for (const int64_t lengthUs : {500000, 1500000, 4000000}) {
        LoadPeer a, b;
        LoadModel m;
        m.latencyUs = 50000;
        m.loss = 0.05;
        m.outageFromUs = 20000000;
        m.outageToUs = m.outageFromUs + lengthUs;
        m.eventEndUs = m.outageToUs;
        m.durationUs = 60000000;
        runLoadModel(a, b, m);
        printEvent("outage", a, b, m);
        QNP_CHECK(a.skippedFrames == 0u && b.skippedFrames == 0u);
        QNP_CHECK(m.overshoot < 1.0);
        QNP_CHECK(m.settleSeconds < 3.0);
        QNP_CHECK(std::fabs(m.finalLead) < 0.3);
    }
}

QNP_TEST(LatenessLoadModelALongStopReportedAsAStepMakesBothSidesSkip) {
    LoadPeer a, b;
    LoadModel m;
    m.latencyUs = 50000;
    m.loss = 0.05;
    m.outageFromUs = 20000000;
    m.outageToUs = 20500000;
    m.eventEndUs = m.outageToUs;
    m.durationUs = 40000000;
    m.reportLongStops = true;
    runLoadModel(a, b, m);
    QNP_CHECK(a.skippedFrames > 5u && b.skippedFrames > 5u);
}

QNP_TEST(LatenessLoadModelAOneWayOutageAndAFreezeAreGivenBack) {
    for (const bool freeze : {false, true}) {
        LoadPeer a, b;
        LoadModel m;
        m.latencyUs = 50000;
        m.durationUs = 40000000;
        if (freeze) {
            b.slowFromUs = 20000000;
            b.slowToUs = 20017000;
            b.slowFrameUs = 650000;
            m.eventEndUs = 20670000;
        } else {
            m.outageFromUs = 20000000;
            m.outageToUs = 20500000;
            m.outageOnlyFromA = true;
            m.eventEndUs = m.outageToUs;
        }
        runLoadModel(a, b, m);
        printEvent(freeze ? "freeze" : "one-way outage", a, b, m);
        QNP_CHECK(b.skippedFrames == 0u);
        QNP_CHECK(m.overshoot < 1.0);
        QNP_CHECK(m.settleSeconds < 5.0);
        QNP_CHECK(std::fabs(m.finalLead) < 0.3);
    }
}

QNP_TEST(LatenessLoadModelTwoSteeringSidesDoNotOscillate) {
    for (const int64_t latencyUs : {1000, 78000, 150000}) {
        LoadPeer a, b;
        a.head += 2;
        LoadModel m;
        m.latencyUs = latencyUs;
        m.window = 15;
        m.durationUs = 40000000;
        m.eventEndUs = 1000;
        runLoadModel(a, b, m);
        printEvent("start two frames apart", a, b, m);
        QNP_CHECK(m.overshoot < 0.4);
        QNP_CHECK(m.settleSeconds < 5.0);
        QNP_CHECK(std::fabs(m.finalLead) < 0.2);
    }
}

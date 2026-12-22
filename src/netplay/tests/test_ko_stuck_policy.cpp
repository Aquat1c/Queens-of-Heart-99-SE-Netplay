#include "TestHarness.h"

#include "game/KoStuckPolicy.h"

using namespace qgame;

namespace {

uint32_t samplesOver(KoStuckMonitor& monitor, uint32_t stage,
                     uint32_t frames) {
    uint32_t samples = 0;
    for (uint32_t i = 0; i < frames; ++i) {
        if (monitor.observe(stage).event == KoStuckEvent::Sample) ++samples;
    }
    return samples;
}

}

QNP_TEST(KoStuckStaysSilentForNormalStagesAndCombat) {
    KoStuckMonitor monitor;
    QNP_CHECK(samplesOver(monitor, 0u, 5000u) == 0u);
    for (const uint32_t stage : { 2u, 3u, 4u, 5u, 6u, 7u, 8u }) {
        QNP_CHECK(monitor.observe(stage).event == KoStuckEvent::None);
        QNP_CHECK(samplesOver(
            monitor, stage, KoStuckMonitor::kThresholdFrames - 1u) == 0u);
    }
    QNP_CHECK(monitor.observe(0u).event == KoStuckEvent::None);
}

QNP_TEST(KoStuckFiresPastTheThresholdThenOncePerInterval) {
    KoStuckMonitor monitor;
    QNP_CHECK(samplesOver(
        monitor, 5u, KoStuckMonitor::kThresholdFrames) == 0u);
    const KoStuckDecision first = monitor.observe(5u);
    QNP_CHECK(first.event == KoStuckEvent::Sample);
    QNP_CHECK(first.stage == 5u);
    QNP_CHECK(first.sample == 1u);
    QNP_CHECK(first.heldFrames == KoStuckMonitor::kThresholdFrames + 1u);
    QNP_CHECK(samplesOver(
        monitor, 5u, KoStuckMonitor::kIntervalFrames - 1u) == 0u);
    const KoStuckDecision second = monitor.observe(5u);
    QNP_CHECK(second.event == KoStuckEvent::Sample);
    QNP_CHECK(second.sample == 2u);
}

QNP_TEST(KoStuckCapsSamplesAndStillReportsTheFullDuration) {
    KoStuckMonitor monitor;
    QNP_CHECK(samplesOver(monitor, 5u, 10000u)
              == KoStuckMonitor::kMaxSamples);
    const KoStuckDecision cleared = monitor.observe(6u);
    QNP_CHECK(cleared.event == KoStuckEvent::Cleared);
    QNP_CHECK(cleared.stage == 5u);
    QNP_CHECK(cleared.heldFrames == 10000u);
    QNP_CHECK(cleared.sample == KoStuckMonitor::kMaxSamples);
    QNP_CHECK(samplesOver(
        monitor, 6u, KoStuckMonitor::kThresholdFrames - 1u) == 0u);
    QNP_CHECK(monitor.observe(6u).event == KoStuckEvent::Sample);
    QNP_CHECK(monitor.observe(0u).event == KoStuckEvent::Cleared);
    QNP_CHECK(monitor.observe(0u).event == KoStuckEvent::None);
}

QNP_TEST(FighterActionTrailKeepsTheNewestDistinctStates) {
    FighterActionTrail trail;
    trail.note({ 10u, 0u, 0u, 0u, 500 });
    trail.note({ 11u, 0u, 0u, 0u, 400 });
    QNP_REQUIRE(trail.size() == 1u);
    QNP_CHECK(trail.at(0).frame == 10u);
    trail.note({ 12u, 0u, 0u, 1u, 0 });
    QNP_CHECK(trail.size() == 2u);
    trail.note({ 13u, 0u, 0u, 1u, 0, 0x61465Cu, 4u, 58u });
    QNP_CHECK(trail.size() == 3u);
    trail.note({ 14u, 0u, 0u, 1u, 0, 0x61465Cu, 4u, 59u });
    QNP_CHECK(trail.size() == 4u);
    for (uint32_t i = 0; i < 25u; ++i)
        trail.note({ 100u + i, 1u + i, 0u, 1u, 0 });
    QNP_REQUIRE(trail.size() == FighterActionTrail::kDepth);
    QNP_CHECK(trail.at(0).frame == 125u - FighterActionTrail::kDepth);
    QNP_CHECK(trail.at(FighterActionTrail::kDepth - 1u).frame == 124u);
    trail.clear();
    QNP_CHECK(trail.size() == 0u);
}

QNP_TEST(NovMizuhoKoFixMatchesDecemberGuard) {
    QNP_CHECK(novMizuhoShouldForcePartnerSwap(4u, -1, 0x3Au, 1u, 1u, -10));
    QNP_CHECK(novMizuhoShouldForcePartnerSwap(4u, -1, 0x19u, 1u, 1u, 0));
    QNP_CHECK(novMizuhoShouldForcePartnerSwap(4u, -1, 0x23u, 1u, 0u, -1));
    QNP_CHECK(!novMizuhoShouldForcePartnerSwap(4u, -1, 0x3Au, 1u, 0u, 0));
    QNP_CHECK(!novMizuhoShouldForcePartnerSwap(4u, -1, 0x3Au, 1u, 0u, 100));
    QNP_CHECK(!novMizuhoShouldForcePartnerSwap(4u, -1, 0x15u, 1u, 1u, -10));
    QNP_CHECK(!novMizuhoShouldForcePartnerSwap(4u, -1, 0x16u, 1u, 1u, -10));
    QNP_CHECK(!novMizuhoShouldForcePartnerSwap(4u, -1, 0x17u, 1u, 1u, -10));
    QNP_CHECK(!novMizuhoShouldForcePartnerSwap(3u, -1, 0x3Au, 1u, 1u, -10));
    QNP_CHECK(!novMizuhoShouldForcePartnerSwap(4u, 0, 0x3Au, 1u, 1u, -10));
    QNP_CHECK(!novMizuhoShouldForcePartnerSwap(4u, -1, 0x3Au, 0u, 1u, -10));
}

#include "netplay/tests/TestHarness.h"
#include "training/TrainingFramebar.h"

namespace {

using namespace qtraining;

TrainingFramebarOwnerInput makeAttack(uint64_t epoch, uint32_t action,
                                      bool attackActive, bool invuln = false,
                                      bool freeze = false) {
    TrainingFramebarOwnerInput in{};
    in.action = action;
    in.actionEpoch = epoch;
    in.actionMeta.semantic = TrainingActionSemantic::Attack;
    in.actionMeta.flags = TrainingActionFlagAttack;
    in.attackActive = attackActive;
    in.invuln = invuln;
    in.freeze = freeze;
    return in;
}

TrainingFramebarOwnerInput makeNeutral(uint64_t epoch) {
    TrainingFramebarOwnerInput in{};
    in.action = 0;
    in.actionEpoch = epoch;
    in.actionMeta.semantic = TrainingActionSemantic::Neutral;
    in.dispatchFamily = TrainingDispatchFamily::Neutral;
    in.responseReady = true;
    return in;
}

}

QNP_TEST(FramebarClassifiesStartupActiveRecoveryAndCounters) {
    TrainingFramebarComposer composer;
    composer.reset(1u);

    uint64_t step = 1u;
    auto push = [&](const TrainingFramebarOwnerInput& p1,
                    const TrainingFramebarOwnerInput& p2) {
        TrainingFramebarStep s{};
        s.generation = 1u;
        s.stepSerial = step++;
        s.owners[0] = p1;
        s.owners[1] = p2;
        composer.publishStep(s);
    };

    push(makeAttack(10u, 100u, false), makeNeutral(1u));
    push(makeAttack(10u, 100u, false), makeNeutral(1u));
    push(makeAttack(10u, 100u, false), makeNeutral(1u));
    push(makeAttack(10u, 100u, true), makeNeutral(1u));
    push(makeAttack(10u, 100u, true), makeNeutral(1u));
    push(makeAttack(10u, 100u, false), makeNeutral(1u));
    push(makeAttack(10u, 100u, false), makeNeutral(1u));
    push(makeAttack(10u, 100u, false), makeNeutral(1u));
    push(makeAttack(10u, 100u, false), makeNeutral(1u));

    TrainingFramebarSnapshotV1 snap{};
    QNP_REQUIRE(composer.read(snap));
    QNP_CHECK(snap.active == 1u);
    QNP_CHECK(snap.count == 9u);
    QNP_CHECK(snap.lanes[0].startupFrames == 3u);
    QNP_CHECK(snap.lanes[0].activeFrames == 2u);
    QNP_CHECK(snap.lanes[0].recoveryFrames == 4u);
    QNP_CHECK(snap.lanes[0].totalFrames == 9u);
    QNP_CHECK(framebarCellState(framebarReadCell(snap.lanes[0], 0u))
              == FramebarState::Startup);
    QNP_CHECK(framebarCellState(framebarReadCell(snap.lanes[0], 3u))
              == FramebarState::Active);
    QNP_CHECK(framebarCellState(framebarReadCell(snap.lanes[0], 5u))
              == FramebarState::Recovery);
}

QNP_TEST(FramebarClassifiesStunKnockdownInvulnAndFreeze) {
    TrainingFramebarComposer composer;
    composer.reset(2u);

    TrainingFramebarOwnerInput guard{};
    guard.action = 18u;
    guard.actionEpoch = 2u;
    guard.actionMeta.semantic = TrainingActionSemantic::Guard;
    guard.invuln = true;
    guard.freeze = true;

    TrainingFramebarOwnerInput hit{};
    hit.action = 21u;
    hit.actionEpoch = 3u;
    hit.actionMeta.semantic = TrainingActionSemantic::HitReaction;

    TrainingFramebarOwnerInput kd{};
    kd.action = 36u;
    kd.actionEpoch = 4u;
    kd.actionMeta.semantic = TrainingActionSemantic::KnockdownOrWall;

    TrainingFramebarStep s{};
    s.generation = 2u;
    s.stepSerial = 1u;
    s.owners[0] = makeNeutral(1u);
    s.owners[1] = guard;
    composer.publishStep(s);

    TrainingFramebarSnapshotV1 snap{};
    QNP_REQUIRE(composer.read(snap));
    const uint8_t guardCell = framebarReadCell(snap.lanes[1], 0u);
    QNP_CHECK(framebarCellState(guardCell) == FramebarState::Blockstun);
    QNP_CHECK((framebarCellFlags(guardCell) & FramebarFlagInvuln) != 0u);
    QNP_CHECK((framebarCellFlags(guardCell) & FramebarFlagFreeze) != 0u);
    QNP_CHECK((framebarCellFlags(guardCell) & FramebarFlagNewAction) != 0u);
    QNP_CHECK(snap.lanes[1].stunFrames == 1u);

    s.stepSerial = 2u;
    s.owners[1] = hit;
    composer.publishStep(s);
    QNP_REQUIRE(composer.read(snap));
    QNP_CHECK(framebarCellState(framebarReadCell(snap.lanes[1], 1u))
              == FramebarState::Hitstun);

    s.stepSerial = 3u;
    s.owners[1] = kd;
    composer.publishStep(s);
    QNP_REQUIRE(composer.read(snap));
    QNP_CHECK(framebarCellState(framebarReadCell(snap.lanes[1], 2u))
              == FramebarState::Knockdown);
}

QNP_TEST(FramebarSkipsMutualHitstopAndAutoClearsAfterIdlePause) {
    TrainingFramebarComposer composer;
    composer.reset(3u);

    TrainingFramebarStep s{};
    s.generation = 3u;
    s.stepSerial = 1u;
    s.owners[0] = makeAttack(1u, 100u, true, false, false);
    s.owners[1] = makeNeutral(1u);
    composer.publishStep(s);

    s.stepSerial = 2u;
    s.owners[0].freeze = true;
    s.owners[1].freeze = true;
    composer.publishStep(s);

    TrainingFramebarSnapshotV1 snap{};
    QNP_REQUIRE(composer.read(snap));
    QNP_CHECK(snap.count == 1u);
    QNP_CHECK(snap.lanes[0].activeFrames == 1u);

    s.owners[0] = makeNeutral(2u);
    s.owners[1] = makeNeutral(1u);
    for (uint32_t i = 0; i < kTrainingFramebarIdlePauseSteps + 3u; ++i) {
        s.stepSerial = 3u + i;
        composer.publishStep(s);
    }
    QNP_REQUIRE(composer.read(snap));
    const uint32_t pausedCount = snap.count;
    QNP_CHECK(pausedCount == 1u + kTrainingFramebarIdlePauseSteps);

    s.stepSerial = 20u;
    s.owners[0] = makeAttack(3u, 101u, false);
    composer.publishStep(s);
    QNP_REQUIRE(composer.read(snap));
    QNP_CHECK(snap.count == 1u);
    QNP_CHECK(snap.head == 0u);
    QNP_CHECK(framebarCellState(framebarReadCell(snap.lanes[0], 0u))
              == FramebarState::Startup);
}

QNP_TEST(FramebarSeqlockPublishesAndWrapsRingWithAdvantage) {
    TrainingFramebarComposer composer;
    composer.reset(4u);

    for (uint32_t i = 0; i < kTrainingFramebarCapacity + 15u; ++i) {
        TrainingFramebarStep s{};
        s.generation = 4u;
        s.stepSerial = i + 1u;
        s.owners[0] = makeAttack(1u, 100u, (i % 10u) == 0u);
        s.owners[1] = makeNeutral(1u);
        s.advantage.advantageValid = true;
        s.advantage.advantageFrames = -3;
        s.advantage.attackerOwner = 1u;
        s.advantage.contactKind = CombatContactKind::Block;
        s.advantage.gapValid = true;
        s.advantage.gapFrames = 4u;
        composer.publishStep(s);
    }

    TrainingFramebarSnapshotV1 snap{};
    QNP_REQUIRE(composer.read(snap));
    QNP_CHECK(snap.count == kTrainingFramebarCapacity);
    QNP_CHECK(snap.head == 14u);
    QNP_CHECK(snap.advantageValid == 1u);
    QNP_CHECK(static_cast<int32_t>(snap.advantageFrames) == -3);
    QNP_CHECK((snap.advantageMeta & 0xFFu) == 1u);
    QNP_CHECK(((snap.advantageMeta >> 8) & 0xFFu)
              == static_cast<uint32_t>(CombatContactKind::Block));
    QNP_CHECK(((snap.advantageMeta >> 16) & 0xFFu) == 1u);
    QNP_CHECK(((snap.advantageMeta >> 24) & 0xFFu) == 4u);
}

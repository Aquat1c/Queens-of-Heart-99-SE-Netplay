#include "training/TrainingFramebar.h"

#include <cstring>

namespace qtraining {

namespace {

void packSnapshot(const TrainingFramebarSnapshotV1& snapshot,
                  std::array<uint32_t, sizeof(TrainingFramebarSnapshotV1) / sizeof(uint32_t)>& words) {
    std::memcpy(words.data(), &snapshot, sizeof(snapshot));
}

void unpackSnapshot(const std::array<uint32_t, sizeof(TrainingFramebarSnapshotV1) / sizeof(uint32_t)>& words,
                    TrainingFramebarSnapshotV1& snapshot) {
    std::memcpy(&snapshot, words.data(), sizeof(snapshot));
}

}

FramebarState classifyFramebarState(const TrainingFramebarOwnerInput& in,
                                    bool seenActiveInEpoch) noexcept {
    if (in.attackActive) return FramebarState::Active;
    if (combatActionIsGuard(in.action)
        || in.dispatchFamily == TrainingDispatchFamily::AirGuardCrush
        || in.actionMeta.semantic == TrainingActionSemantic::Guard) {
        return FramebarState::Blockstun;
    }
    if (combatActionIsKnockdown(in.action)
        || combatActionIsWallRecoveryPath(in.action)
        || in.actionMeta.semantic == TrainingActionSemantic::KnockdownOrWall) {
        return FramebarState::Knockdown;
    }
    if (combatActionIsGroundHit(in.action)
        || combatActionIsAirReaction(in.action)
        || combatActionIsThrowReception(in.action)
        || in.actionMeta.semantic == TrainingActionSemantic::HitReaction
        || in.actionMeta.semantic == TrainingActionSemantic::ThrowReception) {
        return FramebarState::Hitstun;
    }
    if (combatActionIsAirRecovery(in.action)
        || combatActionIsGroundRecovery(in.action)
        || combatActionIsThrowTechResult(in.action)
        || in.actionMeta.semantic == TrainingActionSemantic::Recovery
        || in.actionMeta.semantic == TrainingActionSemantic::ThrowTech
        || in.actionMeta.semantic == TrainingActionSemantic::ThrowTechCounterpart) {
        return FramebarState::Recovery;
    }
    if (in.actionMeta.semantic == TrainingActionSemantic::Attack
        || in.actionMeta.semantic == TrainingActionSemantic::Throw
        || in.actionMeta.has(TrainingActionFlagAttack)
        || combatActionIsThrowAttackerPath(in.action)) {
        return seenActiveInEpoch ? FramebarState::Recovery : FramebarState::Startup;
    }
    if (in.actionMeta.semantic == TrainingActionSemantic::Neutral
        || in.actionMeta.semantic == TrainingActionSemantic::MovementOrTurn
        || in.dispatchFamily == TrainingDispatchFamily::Neutral
        || in.dispatchFamily == TrainingDispatchFamily::Walk
        || in.dispatchFamily == TrainingDispatchFamily::Crouch
        || in.dispatchFamily == TrainingDispatchFamily::Jump
        || in.dispatchFamily == TrainingDispatchFamily::GroundDash) {
        return FramebarState::Neutral;
    }
    return in.responseReady ? FramebarState::Neutral : FramebarState::System;
}

TrainingFramebarPublisher::TrainingFramebarPublisher() {
    TrainingFramebarSnapshotV1 empty{};
    publish(empty);
}

void TrainingFramebarPublisher::publish(
    const TrainingFramebarSnapshotV1& snapshot) {
    std::array<uint32_t, kWordCount> words{};
    packSnapshot(snapshot, words);

    const uint32_t nextIndex = writerIndex_ ^ 1u;
    Buffer& target = buffers_[nextIndex];
    const uint32_t prev = target.sequence.load(std::memory_order_relaxed);
    target.sequence.store(prev + 1u, std::memory_order_release);
    for (size_t i = 0; i < kWordCount; ++i) {
        target.words[i].store(words[i], std::memory_order_relaxed);
    }
    target.sequence.store(prev + 2u, std::memory_order_release);
    publishedIndex_.store(nextIndex, std::memory_order_release);
    writerIndex_ = nextIndex;
}

bool TrainingFramebarPublisher::read(
    TrainingFramebarSnapshotV1& snapshot) const {
    for (int attempt = 0; attempt < 8; ++attempt) {
        const uint32_t index = publishedIndex_.load(std::memory_order_acquire);
        const Buffer& source = buffers_[index];
        const uint32_t seqBefore = source.sequence.load(std::memory_order_acquire);
        if ((seqBefore & 1u) != 0u) continue;
        std::array<uint32_t, kWordCount> words{};
        for (size_t i = 0; i < kWordCount; ++i) {
            words[i] = source.words[i].load(std::memory_order_relaxed);
        }
        const uint32_t seqAfter = source.sequence.load(std::memory_order_acquire);
        if (seqBefore == seqAfter
            && index == publishedIndex_.load(std::memory_order_acquire)) {
            unpackSnapshot(words, snapshot);
            return true;
        }
    }
    return false;
}

TrainingFramebarComposer::TrainingFramebarComposer() {
    publisher_.publish(pending_);
}

void TrainingFramebarComposer::clearRing() {
    pending_.count = 0u;
    pending_.head = 0u;
    for (uint32_t o = 0; o < kTrainingFramebarLanes; ++o) {
        std::memset(pending_.lanes[o].packedCells, 0,
                    sizeof(pending_.lanes[o].packedCells));
    }
}

void TrainingFramebarComposer::applyHeader(const TrainingFramebarStep& step) {
    pending_.apiVersion = kTrainingFramebarApiVersion;
    pending_.structSize = kTrainingFramebarSnapshotV1BaseSize;
    pending_.active = 1u;
    pending_.generation = step.generation;
    pending_.stepSerialLow = static_cast<uint32_t>(step.stepSerial & 0xFFFFFFFFull);
    pending_.stepSerialHigh = static_cast<uint32_t>(step.stepSerial >> 32);
    pending_.capacity = kTrainingFramebarCapacity;
    pending_.advantageValid = step.advantage.advantageValid ? 1u : 0u;
    pending_.advantageFrames = static_cast<uint32_t>(step.advantage.advantageFrames);
    pending_.advantageMeta = framebarPackAdvantageMeta(
        step.advantage.attackerOwner,
        static_cast<uint8_t>(step.advantage.contactKind),
        step.advantage.gapValid,
        step.advantage.gapFrames);
}

void TrainingFramebarComposer::reset(uint32_t generation) {
    pending_ = TrainingFramebarSnapshotV1{};
    pending_.generation = generation;
    laneState_[0] = LaneState{};
    laneState_[1] = LaneState{};
    haveStep_ = false;
    lastStepSerial_ = 0;
    lastGeneration_ = generation;
    idleStreak_ = 0;
    publisher_.publish(pending_);
}

void TrainingFramebarComposer::resetTimeline(uint32_t generation) {
    pending_ = TrainingFramebarSnapshotV1{};
    pending_.generation = generation;
    laneState_[0] = LaneState{};
    laneState_[1] = LaneState{};
    haveStep_ = false;
    lastStepSerial_ = 0;
    lastGeneration_ = generation;
    idleStreak_ = 0;
    publisher_.publish(pending_);
}

void TrainingFramebarComposer::publishIdle() {
    pending_.active = 0u;
    pending_.advantageValid = 0u;
    pending_.advantageFrames = 0u;
    pending_.advantageMeta = 0u;
    publisher_.publish(pending_);
}

void TrainingFramebarComposer::publishStep(const TrainingFramebarStep& step) {
    if (haveStep_ && step.generation == lastGeneration_
        && step.stepSerial <= lastStepSerial_) {
        return;
    }
    if (step.generation != lastGeneration_) {
        resetTimeline(step.generation);
    }
    haveStep_ = true;
    lastStepSerial_ = step.stepSerial;
    lastGeneration_ = step.generation;
    applyHeader(step);

    // mutual hitstop does not advance frame totals or strip cells
    if (step.owners[0].freeze && step.owners[1].freeze) {
        publisher_.publish(pending_);
        return;
    }

    FramebarState states[kTrainingFramebarLanes] = {};
    bool newAction[kTrainingFramebarLanes] = {};
    for (uint32_t o = 0; o < kTrainingFramebarLanes; ++o) {
        const TrainingFramebarOwnerInput& in = step.owners[o];
        LaneState& ls = laneState_[o];
        newAction[o] = !ls.hasEpoch || ls.lastEpoch != in.actionEpoch;
        if (newAction[o]) {
            ls.hasEpoch = true;
            ls.lastEpoch = in.actionEpoch;
            ls.seenActiveInEpoch = false;
            ls.inAttackEpoch = false;
            ls.inStunEpoch = false;
        }
        states[o] = classifyFramebarState(in, ls.seenActiveInEpoch);
        if (states[o] == FramebarState::Active) {
            ls.seenActiveInEpoch = true;
        }
    }

    const bool bothIdle =
        states[0] == FramebarState::Neutral && !step.owners[0].freeze
        && states[1] == FramebarState::Neutral && !step.owners[1].freeze;
    if (bothIdle) {
        if (idleStreak_ <= kTrainingFramebarIdlePauseSteps) {
            ++idleStreak_;
        }
        if (idleStreak_ > kTrainingFramebarIdlePauseSteps) {
            publisher_.publish(pending_);
            return;
        }
    } else {
        if (idleStreak_ > kTrainingFramebarIdlePauseSteps) {
            clearRing();
        }
        idleStreak_ = 0u;
    }

    const uint32_t slot = pending_.count == 0u
        ? 0u
        : (pending_.head + 1u) % kTrainingFramebarCapacity;
    pending_.head = slot;
    if (pending_.count < kTrainingFramebarCapacity) {
        ++pending_.count;
    }

    for (uint32_t o = 0; o < kTrainingFramebarLanes; ++o) {
        const TrainingFramebarOwnerInput& in = step.owners[o];
        const FramebarState state = states[o];
        LaneState& ls = laneState_[o];
        TrainingFramebarLaneV1& lane = pending_.lanes[o];

        if (state == FramebarState::Startup
            || state == FramebarState::Active
            || (state == FramebarState::Recovery && ls.inAttackEpoch)) {
            if (!ls.inAttackEpoch) {
                lane.startupFrames = 0u;
                lane.activeFrames = 0u;
                lane.recoveryFrames = 0u;
                lane.totalFrames = 0u;
                ls.inAttackEpoch = true;
            }
            if (state == FramebarState::Startup) ++lane.startupFrames;
            else if (state == FramebarState::Active) ++lane.activeFrames;
            else ++lane.recoveryFrames;
            lane.totalFrames =
                lane.startupFrames + lane.activeFrames + lane.recoveryFrames;
        } else if (state != FramebarState::Recovery) {
            ls.inAttackEpoch = false;
        }

        if (state == FramebarState::Hitstun
            || state == FramebarState::Blockstun) {
            if (!ls.inStunEpoch) {
                lane.stunFrames = 0u;
                ls.inStunEpoch = true;
            }
            ++lane.stunFrames;
        } else {
            ls.inStunEpoch = false;
        }

        uint8_t flags = FramebarFlagNone;
        if (in.invuln) flags |= FramebarFlagInvuln;
        if (in.freeze) flags |= FramebarFlagFreeze;
        if (newAction[o]) flags |= FramebarFlagNewAction;
        if (in.responseReady) flags |= FramebarFlagActionable;
        const uint8_t cell = framebarPackCell(state, flags);
        framebarWriteCell(lane, slot, cell);
        lane.currentAction = in.action;
        lane.currentCell = cell;
    }

    publisher_.publish(pending_);
}

bool TrainingFramebarComposer::read(TrainingFramebarSnapshotV1& out) const {
    return publisher_.read(out);
}

TrainingFramebarComposer& trainingFramebar() {
    static TrainingFramebarComposer instance;
    return instance;
}

}

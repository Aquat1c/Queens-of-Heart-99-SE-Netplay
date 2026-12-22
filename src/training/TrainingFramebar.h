#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <type_traits>

#include "training/TrainingActionCatalog.h"
#include "training/TrainingCombatTools.h"

namespace qtraining {

constexpr uint32_t kTrainingFramebarApiVersion = 1u;
constexpr uint32_t kTrainingFramebarLanes = 2u;
constexpr uint32_t kTrainingFramebarCapacity = 80u;
constexpr uint32_t kTrainingFramebarPackedWords = 20u;
constexpr uint32_t kTrainingFramebarSnapshotV1BaseSize = 272u;
constexpr uint32_t kTrainingFramebarIdlePauseSteps = 4u;

enum class FramebarState : uint8_t {
    Empty = 0,
    Neutral = 1,
    Startup = 2,
    Active = 3,
    Recovery = 4,
    Hitstun = 5,
    Blockstun = 6,
    Knockdown = 7,
    System = 8,
};

enum FramebarFlag : uint8_t {
    FramebarFlagNone = 0,
    FramebarFlagInvuln = 0x10u,
    FramebarFlagFreeze = 0x20u,
    FramebarFlagNewAction = 0x40u,
    FramebarFlagActionable = 0x80u,
};

struct TrainingFramebarLaneV1 {
    uint32_t currentAction = 0;
    uint32_t startupFrames = 0;
    uint32_t activeFrames = 0;
    uint32_t recoveryFrames = 0;
    uint32_t totalFrames = 0;
    uint32_t stunFrames = 0;
    uint32_t currentCell = 0;
    uint32_t reserved0 = 0;
    uint32_t packedCells[kTrainingFramebarPackedWords] = {};
};

struct TrainingFramebarSnapshotV1 {
    uint32_t apiVersion = kTrainingFramebarApiVersion;
    uint32_t structSize = kTrainingFramebarSnapshotV1BaseSize;
    uint32_t active = 0;
    uint32_t generation = 0;
    uint32_t stepSerialLow = 0;
    uint32_t stepSerialHigh = 0;
    uint32_t capacity = kTrainingFramebarCapacity;
    uint32_t count = 0;
    uint32_t head = 0;
    uint32_t advantageValid = 0;
    uint32_t advantageFrames = 0;
    uint32_t advantageMeta = 0;
    TrainingFramebarLaneV1 lanes[kTrainingFramebarLanes] = {};
};

static_assert(sizeof(TrainingFramebarLaneV1) == 112u,
              "framebar lane layout must match render_dx9_imgui.h");
static_assert(sizeof(TrainingFramebarSnapshotV1)
                  == kTrainingFramebarSnapshotV1BaseSize,
              "framebar snapshot layout must match render_dx9_imgui.h");
static_assert(sizeof(TrainingFramebarSnapshotV1) % sizeof(uint32_t) == 0u,
              "framebar snapshot must stay word-copyable");
static_assert(offsetof(TrainingFramebarSnapshotV1, lanes) == 48u,
              "framebar lanes offset must match render_dx9_imgui.h");
static_assert(std::is_trivially_copyable_v<TrainingFramebarSnapshotV1>,
              "framebar snapshot must be trivially copyable");
static_assert(std::is_standard_layout_v<TrainingFramebarSnapshotV1>,
              "framebar snapshot must be standard layout");
static_assert(std::atomic<uint32_t>::is_always_lock_free,
              "framebar publication requires lock-free u32 atomics");

constexpr uint8_t framebarPackCell(FramebarState state, uint8_t flags) noexcept {
    return static_cast<uint8_t>(
        (static_cast<uint8_t>(state) & 0x0Fu) | (flags & 0xF0u));
}

constexpr FramebarState framebarCellState(uint8_t cell) noexcept {
    return static_cast<FramebarState>(cell & 0x0Fu);
}

constexpr uint8_t framebarCellFlags(uint8_t cell) noexcept {
    return static_cast<uint8_t>(cell & 0xF0u);
}

constexpr uint8_t framebarReadCell(const TrainingFramebarLaneV1& lane,
                                   uint32_t slot) noexcept {
    return slot >= kTrainingFramebarCapacity
        ? 0u
        : static_cast<uint8_t>(
              (lane.packedCells[slot >> 2] >> ((slot & 3u) * 8u)) & 0xFFu);
}

inline void framebarWriteCell(TrainingFramebarLaneV1& lane,
                              uint32_t slot,
                              uint8_t cell) noexcept {
    if (slot >= kTrainingFramebarCapacity) return;
    const uint32_t word = slot >> 2;
    const uint32_t shift = (slot & 3u) * 8u;
    const uint32_t mask = 0xFFu << shift;
    lane.packedCells[word] =
        (lane.packedCells[word] & ~mask) | (static_cast<uint32_t>(cell) << shift);
}

constexpr uint32_t framebarPackAdvantageMeta(uint8_t attackerOwner,
                                             uint8_t contactKind,
                                             bool gapValid,
                                             uint32_t gapFrames) noexcept {
    const uint32_t clampedGap = gapFrames > 255u ? 255u : gapFrames;
    return static_cast<uint32_t>(attackerOwner)
        | (static_cast<uint32_t>(contactKind) << 8)
        | ((gapValid ? 1u : 0u) << 16)
        | (clampedGap << 24);
}

struct TrainingFramebarOwnerInput {
    uint32_t action = 0;
    uint64_t actionEpoch = 0;
    TrainingActionMeta actionMeta{};
    TrainingDispatchFamily dispatchFamily = TrainingDispatchFamily::Unmapped;
    bool attackActive = false;
    bool invuln = false;
    bool freeze = false;
    bool responseReady = false;
};

struct TrainingFramebarStep {
    uint32_t generation = 0;
    uint64_t stepSerial = 0;
    TrainingFramebarOwnerInput owners[kTrainingFramebarLanes] = {};
    FrameAdvantageStatus advantage{};
};

FramebarState classifyFramebarState(const TrainingFramebarOwnerInput& in,
                                    bool seenActiveInEpoch) noexcept;

class TrainingFramebarPublisher {
public:
    TrainingFramebarPublisher();

    TrainingFramebarPublisher(const TrainingFramebarPublisher&) = delete;
    TrainingFramebarPublisher& operator=(const TrainingFramebarPublisher&) = delete;

    void publish(const TrainingFramebarSnapshotV1& snapshot);
    bool read(TrainingFramebarSnapshotV1& snapshot) const;

private:
    static constexpr size_t kWordCount =
        sizeof(TrainingFramebarSnapshotV1) / sizeof(uint32_t);

    struct Buffer {
        std::atomic<uint32_t> sequence{0};
        std::array<std::atomic<uint32_t>, kWordCount> words{};
    };

    Buffer buffers_[2];
    std::atomic<uint32_t> publishedIndex_{0};
    uint32_t writerIndex_ = 0;
};

class TrainingFramebarComposer {
public:
    TrainingFramebarComposer();

    TrainingFramebarComposer(const TrainingFramebarComposer&) = delete;
    TrainingFramebarComposer& operator=(const TrainingFramebarComposer&) = delete;

    void reset(uint32_t generation);
    void resetTimeline(uint32_t generation);
    void publishIdle();
    void publishStep(const TrainingFramebarStep& step);
    bool read(TrainingFramebarSnapshotV1& out) const;

private:
    struct LaneState {
        bool hasEpoch = false;
        uint64_t lastEpoch = 0;
        bool seenActiveInEpoch = false;
        bool inAttackEpoch = false;
        bool inStunEpoch = false;
    };

    void clearRing();
    void applyHeader(const TrainingFramebarStep& step);

    TrainingFramebarSnapshotV1 pending_{};
    LaneState laneState_[kTrainingFramebarLanes] = {};
    TrainingFramebarPublisher publisher_;
    bool haveStep_ = false;
    uint64_t lastStepSerial_ = 0;
    uint32_t lastGeneration_ = 0;
    uint32_t idleStreak_ = 0;
};

TrainingFramebarComposer& trainingFramebar();

}

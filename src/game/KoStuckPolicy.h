#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace qgame {

enum class KoStuckEvent : uint8_t { None, Sample, Cleared };

struct KoStuckDecision {
    KoStuckEvent event = KoStuckEvent::None;
    uint32_t stage = 0;
    uint32_t heldFrames = 0;
    uint32_t sample = 0;
};

class KoStuckMonitor {
public:
    static constexpr uint32_t kThresholdFrames = 180;
    static constexpr uint32_t kIntervalFrames = 60;
    static constexpr uint32_t kMaxSamples = 30;

    KoStuckDecision observe(const uint32_t stage) {
        KoStuckDecision out{};
        if (stage != _stage) {
            if (_samples != 0u) {
                out.event = KoStuckEvent::Cleared;
                out.stage = _stage;
                out.heldFrames = _held;
                out.sample = _samples;
            }
            _stage = stage;
            _held = stage != 0u ? 1u : 0u;
            _samples = 0;
            return out;
        }
        if (stage == 0u) return out;
        if (_held != UINT32_MAX) ++_held;
        if (_held <= kThresholdFrames || _samples >= kMaxSamples
            || (_held - kThresholdFrames - 1u) % kIntervalFrames != 0u)
            return out;
        out.event = KoStuckEvent::Sample;
        out.stage = stage;
        out.heldFrames = _held;
        out.sample = ++_samples;
        return out;
    }

private:
    uint32_t _stage = 0;
    uint32_t _held = 0;
    uint32_t _samples = 0;
};

struct FighterActionMark {
    uint32_t frame = 0;
    uint32_t action = 0;
    uint32_t roundEnd = 0;
    uint32_t roundLost = 0;
    int32_t life = 0;
    uint32_t body = 0;
    uint32_t altForm = 0;
    uint32_t partnerAction = 0;

    bool sameState(const FighterActionMark& o) const {
        return action == o.action && roundEnd == o.roundEnd
            && roundLost == o.roundLost && body == o.body
            && altForm == o.altForm && partnerAction == o.partnerAction;
    }
};

class FighterActionTrail {
public:
    static constexpr size_t kDepth = 16;

    void clear() { _count = 0; _next = 0; }

    void note(const FighterActionMark& mark) {
        if (_count != 0u && at(_count - 1u).sameState(mark)) return;
        _marks[_next] = mark;
        _next = (_next + 1u) % kDepth;
        if (_count < kDepth) ++_count;
    }

    size_t size() const { return _count; }

    const FighterActionMark& at(const size_t oldestFirst) const {
        return _marks[(_next + kDepth - _count + oldestFirst) % kDepth];
    }

private:
    std::array<FighterActionMark, kDepth> _marks{};
    size_t _count = 0;
    size_t _next = 0;
};

constexpr bool novMizuhoShouldForcePartnerSwap(
    uint32_t formState,
    int32_t subState,
    uint32_t action,
    uint32_t forceNoSwapFlag,
    uint32_t deathFlag,
    int32_t effectiveLife) {
    if (formState != 4u || subState > -1 || forceNoSwapFlag == 0u)
        return false;
    const bool lethalSwappableReaction =
        action == 0x19u || action == 0x23u || action == 0x24u
        || action == 0x26u || action == 0x38u || action == 0x39u
        || action == 0x3Au;
    if (!lethalSwappableReaction) return false;
    return deathFlag != 0u || effectiveLife < 0;
}

}

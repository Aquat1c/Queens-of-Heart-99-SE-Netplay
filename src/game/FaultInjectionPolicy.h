#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>

namespace qgame {

constexpr char kFaultOptInPrefix[] = "live-e2e:";
constexpr char kFaultClockSkewEnv[] = "QOH99_NP_TEST_CLOCK_SKEW_PPM";
constexpr char kFaultMispredictEnv[] = "QOH99_NP_TEST_MISPREDICT";
constexpr char kFaultMuteEnv[] = "QOH99_NP_TEST_MUTE";
constexpr char kFaultDieEnv[] = "QOH99_NP_TEST_DIE";
constexpr char kFaultDesyncEnv[] = "QOH99_NP_TEST_DESYNC";

constexpr int32_t kFaultClockSkewMaxPpm = 50000;
constexpr uint32_t kFaultMispredictMaxEvery = 36000u;
constexpr uint32_t kFaultMispredictMaxDepth = 30u;
constexpr uint32_t kFaultMispredictDefaultDepth = 4u;
constexpr uint32_t kFaultMuteMaxMs = 600000u;
constexpr uint16_t kFaultInputMask = 0x0F0Fu;
constexpr uint32_t kFaultHoldStuckPolls = 240u;

struct FaultPlan {
    int32_t clockSkewPpm = 0;
    uint32_t mispredictEvery = 0;
    uint16_t mispredictMask = 0;
    uint32_t mispredictDepth = 0;
    uint32_t muteFrame = 0;
    uint32_t muteMs = 0;
    uint32_t dieFrame = 0;
    uint32_t desyncFrame = 0;

    bool any() const {
        return clockSkewPpm != 0 || mispredictEvery != 0 || muteFrame != 0
            || dieFrame != 0 || desyncFrame != 0;
    }
};

inline const char* faultOptInBody(const char* value) {
    if (value == nullptr) return nullptr;
    const std::size_t prefix = sizeof(kFaultOptInPrefix) - 1u;
    if (std::strncmp(value, kFaultOptInPrefix, prefix) != 0) return nullptr;
    return value[prefix] != '\0' ? value + prefix : nullptr;
}

inline bool faultParseUnsigned(const char*& cursor, uint32_t& out) {
    if (cursor == nullptr || *cursor < '0' || *cursor > '9') return false;
    char* end = nullptr;
    const bool hex = cursor[0] == '0' && (cursor[1] == 'x' || cursor[1] == 'X');
    const unsigned long long parsed =
        std::strtoull(cursor, &end, hex ? 16 : 10);
    if (end == cursor || parsed > 0xFFFFFFFFull) return false;
    out = static_cast<uint32_t>(parsed);
    cursor = end;
    return true;
}

inline bool faultParseClockSkew(const char* value, int32_t& ppm) {
    ppm = 0;
    const char* cursor = faultOptInBody(value);
    if (cursor == nullptr) return false;
    bool negative = false;
    if (*cursor == '+' || *cursor == '-') {
        negative = *cursor == '-';
        ++cursor;
    }
    uint32_t magnitude = 0;
    if (!faultParseUnsigned(cursor, magnitude) || *cursor != '\0'
        || magnitude == 0u
        || magnitude > static_cast<uint32_t>(kFaultClockSkewMaxPpm)) {
        return false;
    }
    ppm = negative ? -static_cast<int32_t>(magnitude)
                   : static_cast<int32_t>(magnitude);
    return true;
}

inline bool faultParseMispredict(const char* value, uint32_t& every,
                                 uint16_t& mask, uint32_t& depth) {
    every = 0;
    mask = 0;
    depth = 0;
    const char* cursor = faultOptInBody(value);
    uint32_t parsedEvery = 0;
    uint32_t parsedMask = 0;
    uint32_t parsedDepth = kFaultMispredictDefaultDepth;
    if (cursor == nullptr || !faultParseUnsigned(cursor, parsedEvery)
        || *cursor != ':') {
        return false;
    }
    ++cursor;
    if (!faultParseUnsigned(cursor, parsedMask)) return false;
    if (*cursor == ':') {
        ++cursor;
        if (!faultParseUnsigned(cursor, parsedDepth)) return false;
    }
    if (*cursor != '\0') return false;
    if (parsedMask == 0u || (parsedMask & ~uint32_t{kFaultInputMask}) != 0u
        || parsedDepth == 0u || parsedDepth > kFaultMispredictMaxDepth
        || parsedEvery > kFaultMispredictMaxEvery
        || parsedEvery <= parsedDepth) {
        return false;
    }
    every = parsedEvery;
    mask = static_cast<uint16_t>(parsedMask);
    depth = parsedDepth;
    return true;
}

inline bool faultParseFrame(const char* value, uint32_t& frame) {
    frame = 0;
    const char* cursor = faultOptInBody(value);
    uint32_t parsed = 0;
    if (cursor == nullptr || !faultParseUnsigned(cursor, parsed)
        || *cursor != '\0' || parsed == 0u) {
        return false;
    }
    frame = parsed;
    return true;
}

inline bool faultParseMute(const char* value, uint32_t& frame,
                           uint32_t& milliseconds) {
    frame = 0;
    milliseconds = 0;
    const char* cursor = faultOptInBody(value);
    uint32_t parsedFrame = 0;
    uint32_t parsedMs = 0;
    if (cursor == nullptr || !faultParseUnsigned(cursor, parsedFrame)
        || *cursor != ':') {
        return false;
    }
    ++cursor;
    if (!faultParseUnsigned(cursor, parsedMs) || *cursor != '\0'
        || parsedFrame == 0u || parsedMs == 0u
        || parsedMs > kFaultMuteMaxMs) {
        return false;
    }
    frame = parsedFrame;
    milliseconds = parsedMs;
    return true;
}

constexpr int64_t faultSkewedPeriodTicks(int64_t nominalTicks, int32_t ppm) {
    return nominalTicks + (nominalTicks * ppm) / 1000000;
}

constexpr bool faultMispredictFrame(uint32_t every, uint32_t frame) {
    return every != 0u && frame != 0u && frame % every == 0u;
}

constexpr uint16_t faultMispredictWord(uint32_t every, uint16_t mask,
                                       uint32_t frame, uint16_t predicted) {
    return faultMispredictFrame(every, frame)
        ? static_cast<uint16_t>(predicted ^ mask)
        : predicted;
}

constexpr uint32_t faultMispredictEffectiveDepth(uint32_t depth,
                                                 uint32_t rollbackWindow) {
    return depth < rollbackWindow ? depth : rollbackWindow;
}

class FaultTrigger {
public:
    void arm(uint32_t frame) {
        _frame = frame;
        _fired = false;
    }
    bool armed() const { return _frame != 0u && !_fired; }
    uint32_t frame() const { return _frame; }
    bool fire(uint32_t gameplayFrame) {
        if (!armed() || gameplayFrame < _frame) return false;
        _fired = true;
        return true;
    }

private:
    uint32_t _frame = 0;
    bool _fired = false;
};

class FaultMispredictHold {
public:
    void configure(uint32_t every, uint32_t depth) {
        _every = depth != 0u ? every : 0u;
        _depth = depth;
        _hasReleased = false;
        _released = 0;
        _hasLastFrontier = false;
        _lastFrontier = 0;
        _stuckPolls = 0;
        _stuckReleases = 0;
    }
    bool enabled() const { return _every != 0u; }
    uint32_t stuckReleases() const { return _stuckReleases; }

    bool holds(uint32_t remoteFrame, uint32_t frontier,
               bool predictionAllowed) {
        if (_every == 0u || remoteFrame < _every) return false;
        const uint32_t faultFrame = remoteFrame - remoteFrame % _every;
        if (_hasReleased && _released == faultFrame) return false;
        // the window is closed once the frontier is depth frames past the fault frame, also across a frame-counter wrap
        if (static_cast<int32_t>(frontier - faultFrame)
            >= static_cast<int32_t>(_depth)) {
            return false;
        }
        if (!predictionAllowed) {
            release(faultFrame);
            return false;
        }
        if (_hasLastFrontier && _lastFrontier == frontier) {
            // a frontier that cannot move while the word is withheld would wait on it forever
            if (++_stuckPolls >= kFaultHoldStuckPolls) {
                ++_stuckReleases;
                release(faultFrame);
                return false;
            }
        } else {
            _lastFrontier = frontier;
            _hasLastFrontier = true;
            _stuckPolls = 0;
        }
        return true;
    }

private:
    void release(uint32_t faultFrame) {
        _released = faultFrame;
        _hasReleased = true;
        _stuckPolls = 0;
    }

    uint32_t _every = 0;
    uint32_t _depth = 0;
    bool _hasReleased = false;
    uint32_t _released = 0;
    bool _hasLastFrontier = false;
    uint32_t _lastFrontier = 0;
    uint32_t _stuckPolls = 0;
    uint32_t _stuckReleases = 0;
};

struct FaultDesyncRegion {
    uintptr_t address = 0;
    std::size_t size = 0;
    bool gameplayHashed = false;
};

struct FaultDesyncTarget {
    bool valid = false;
    std::size_t region = 0;
    std::size_t offset = 0;
};

inline FaultDesyncTarget faultPickDesyncTarget(
    const FaultDesyncRegion* regions, std::size_t count,
    uintptr_t preferredAddress) {
    FaultDesyncTarget first{};
    for (std::size_t i = 0; i < count; ++i) {
        const FaultDesyncRegion& region = regions[i];
        if (!region.gameplayHashed || region.size == 0u) continue;
        if (preferredAddress >= region.address
            && preferredAddress - region.address < region.size) {
            return {true, i, preferredAddress - region.address};
        }
        if (!first.valid) first = {true, i, 0u};
    }
    return first;
}

}

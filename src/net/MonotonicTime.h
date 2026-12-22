#pragma once

#include <cstdint>

namespace qnet {

// split quotient and remainder: ticks * 1e6 overflows int64 within hours on a 10 mhz qpc
constexpr int64_t ticksToMicros(int64_t ticks, int64_t freq) {
    if (freq <= 0 || ticks <= 0) {
        return 0;
    }
    const int64_t whole = ticks / freq;
    const int64_t remainder = ticks % freq;
    return whole * 1000000 + (remainder * 1000000) / freq;
}

constexpr int64_t ticksToMillis(int64_t ticks, int64_t freq) {
    if (freq <= 0 || ticks <= 0) {
        return 0;
    }
    const int64_t whole = ticks / freq;
    const int64_t remainder = ticks % freq;
    return whole * 1000 + (remainder * 1000) / freq;
}

constexpr int64_t microsToMillisRounded(int64_t micros) {
    return micros <= 0 ? 0 : (micros + 500) / 1000;
}

}

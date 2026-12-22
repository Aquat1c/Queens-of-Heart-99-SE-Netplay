#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace qgame {

constexpr char kRematchAnchorOptInEnv[] = "QOH99_NP_TEST_REMATCH_ANCHOR";
constexpr char kRematchAnchorOptInValue[] = "live-e2e:anchor-restore";

inline bool rematchAnchorOptIn(const char* value) {
    return value != nullptr
        && std::strcmp(value, kRematchAnchorOptInValue) == 0;
}

inline bool rematchAnchorDisabledByEnv(const char* value) {
    return value != nullptr
        && (std::strcmp(value, "off") == 0 || std::strcmp(value, "0") == 0);
}

inline bool rematchAnchorEnabledForEnv(const char* value) {
    return !rematchAnchorDisabledByEnv(value);
}

struct RematchAnchorArenaState {
    uint8_t logicalArenaId = 0;
    uint8_t appliedArenaId = 1;
    uint8_t bgmTrack = 0;
    bool valid = false;
};

constexpr bool rematchAnchorNeedsArenaReload(
    const RematchAnchorArenaState& anchor,
    uint8_t targetLogical,
    uint8_t targetApplied) {
    return anchor.valid
        && (anchor.logicalArenaId != targetLogical
            || anchor.appliedArenaId != targetApplied);
}

constexpr bool rematchAnchorStage13Special(uint8_t appliedArenaId,
                                           const uint8_t* fighterIds,
                                           std::size_t count) {
    if (appliedArenaId != 13u || fighterIds == nullptr) return false;
    for (std::size_t i = 0; i < count; ++i) {
        if (fighterIds[i] == 33u) return true;
    }
    return false;
}

struct RematchAnchorRegion {
    std::string name;
    uint64_t hash = 0;
    std::size_t size = 0;
    bool present = false;
};

class RematchAnchorBuffer {
public:
    bool store(const uint8_t* bytes, std::size_t size,
               uint32_t layoutGeneration,
               std::vector<RematchAnchorRegion> regions) {
        clear();
        if (bytes == nullptr || size == 0u || layoutGeneration == 0u)
            return false;
        try {
            _bytes.assign(bytes, bytes + size);
        } catch (...) {
            clear();
            return false;
        }
        _regions = std::move(regions);
        _layoutGeneration = layoutGeneration;
        return true;
    }
    void clear() {
        _bytes.clear();
        _regions.clear();
        _layoutGeneration = 0u;
    }
    bool valid() const { return !_bytes.empty(); }
    bool matches(uint32_t layoutGeneration, std::size_t size) const {
        return valid() && layoutGeneration == _layoutGeneration
            && size == _bytes.size();
    }
    const uint8_t* data() const {
        return _bytes.empty() ? nullptr : _bytes.data();
    }
    std::size_t size() const { return _bytes.size(); }
    uint32_t layoutGeneration() const { return _layoutGeneration; }
    const std::vector<RematchAnchorRegion>& regions() const {
        return _regions;
    }

private:
    std::vector<uint8_t> _bytes;
    std::vector<RematchAnchorRegion> _regions;
    uint32_t _layoutGeneration = 0u;
};

struct RematchAnchorComparison {
    std::size_t regions = 0u;
    std::size_t same = 0u;
    std::size_t differing = 0u;
    bool shapeMatches = true;
};

template <typename Visitor>
RematchAnchorComparison compareRematchAnchorRegions(
    const std::vector<RematchAnchorRegion>& anchor,
    const std::vector<RematchAnchorRegion>& live,
    Visitor&& visit) {
    RematchAnchorComparison out{};
    out.shapeMatches = anchor.size() == live.size();
    const std::size_t count =
        anchor.size() < live.size() ? anchor.size() : live.size();
    for (std::size_t i = 0; i < count; ++i) {
        const RematchAnchorRegion& a = anchor[i];
        const RematchAnchorRegion& l = live[i];
        if (a.name != l.name || a.size != l.size)
            out.shapeMatches = false;
        const bool same = a.name == l.name && a.size == l.size
            && a.present == l.present && a.hash == l.hash;
        ++out.regions;
        if (same) ++out.same; else ++out.differing;
        visit(a, l, same);
    }
    return out;
}

struct RematchAnchorCarryRange {
    uintptr_t address;
    std::size_t size;
    const char* name;
};

constexpr RematchAnchorCarryRange kRematchAnchorCarryRanges[] = {
    {0x4A9938u, 4u, "rng_gameplay_seed"},
    {0x4A993Cu, 4u, "rng_cosmetic_seed"},
    {0x615860u, 0x1F6Cu, "config_file_image"},
};
constexpr std::size_t kRematchAnchorCarryRangeCount =
    sizeof(kRematchAnchorCarryRanges) / sizeof(kRematchAnchorCarryRanges[0]);

constexpr std::size_t rematchAnchorCarryBytes() {
    std::size_t total = 0u;
    for (const RematchAnchorCarryRange& range : kRematchAnchorCarryRanges)
        total += range.size;
    return total;
}

template <typename Read, typename Restore, typename Write>
bool rematchAnchorRestoreCarrying(const RematchAnchorCarryRange* ranges,
                                  std::size_t count, Read&& read,
                                  Restore&& restore, Write&& write) {
    std::size_t total = 0u;
    for (std::size_t i = 0; i < count; ++i) total += ranges[i].size;
    std::vector<uint8_t> carried(total);
    std::size_t cursor = 0u;
    for (std::size_t i = 0; i < count; ++i) {
        if (!read(ranges[i].address, carried.data() + cursor,
                  ranges[i].size)) {
            return false;
        }
        cursor += ranges[i].size;
    }
    if (!restore()) return false;
    cursor = 0u;
    for (std::size_t i = 0; i < count; ++i) {
        write(ranges[i].address, carried.data() + cursor, ranges[i].size);
        cursor += ranges[i].size;
    }
    return true;
}

constexpr uint64_t kRematchAnchorSoundLooping = UINT64_MAX;

constexpr uint64_t rematchAnchorRebaseSoundUntil(uint64_t remainingFrames,
                                                 uint64_t nextFrame) {
    if (remainingFrames == kRematchAnchorSoundLooping)
        return kRematchAnchorSoundLooping;
    if (remainingFrames == 0u) return 0u;
    return remainingFrames >= kRematchAnchorSoundLooping - nextFrame
        ? kRematchAnchorSoundLooping - 1u
        : nextFrame + remainingFrames;
}

}

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace qnetplay {

constexpr char kComInputOptInEnv[] = "QOH99_NP_TEST_COM_INPUT";
constexpr char kComInputOptInValue[] = "live-e2e:com-as-player";

inline bool comInputOptInMatches(const char* text, size_t length,
                                 size_t capacity) {
    return text != nullptr && length != 0u && length < capacity
        && std::strcmp(text, kComInputOptInValue) == 0;
}

constexpr uint32_t kComWordUp = 0x10000u;
constexpr uint32_t kComWordDown = 0x20000u;
constexpr uint32_t kComWordLeft = 0x40000u;
constexpr uint32_t kComWordRight = 0x80000u;
constexpr uint32_t kComWordButtons = 0x0000FFFFu;
constexpr uint32_t kComWordMask =
    kComWordButtons | kComWordUp | kComWordDown | kComWordLeft
    | kComWordRight;

// the com word is facing-relative and the human read mirrors left/right when facing is 1: pre-mirror or the fighter walks away
constexpr uint32_t comWordToCaptureMask(uint32_t word, uint32_t facing) {
    const uint32_t masked = word & kComWordMask;
    if (facing != 1u) return masked;
    if ((masked & kComWordRight) != 0u)
        return (masked & ~(kComWordLeft | kComWordRight)) | kComWordLeft;
    if ((masked & kComWordLeft) != 0u)
        return (masked & ~(kComWordLeft | kComWordRight)) | kComWordRight;
    return masked;
}

// both entries sit above the build code shift, so their distance is the same in either build
constexpr uintptr_t kComDispatcherBelowReadLogical = 0x8770u;
constexpr std::array<uint8_t, 19> kComDispatcherPrologue{{
    0x51, 0x56, 0x8B, 0xF1, 0x57, 0x89, 0x54, 0x24, 0x08, 0x8B,
    0x86, 0x78, 0x05, 0x00, 0x00, 0x85, 0xC0, 0x75, 0x6C,
}};

constexpr uintptr_t comDispatcherAddress(uintptr_t readLogicalVa) {
    return readLogicalVa > kComDispatcherBelowReadLogical
        ? readLogicalVa - kComDispatcherBelowReadLogical
        : 0u;
}

constexpr uint32_t kComCharselectCells = 24u;
constexpr uint32_t kComCharselectColumns = 8u;
constexpr uint32_t kComCharselectRows = 3u;
constexpr uint32_t kComCharselectCycleFrames = 24u;
constexpr uint32_t kComCharselectPressFrames = 3u;
constexpr uint32_t kComCharselectConfirm = 0x1u;
constexpr uint32_t kComCharselectAlternate = 0x8u;

constexpr uint32_t comCharselectTarget(uint32_t requested, uint32_t visit) {
    return (requested + (visit > 1u ? visit - 1u : 0u))
        % kComCharselectCells;
}

constexpr uint32_t comCharselectMask(bool browsing, uint32_t cursor,
                                     uint32_t target, bool alternate) {
    if (!browsing || cursor >= kComCharselectCells
        || target >= kComCharselectCells) {
        return kComCharselectConfirm;
    }
    if (cursor == target) {
        return kComCharselectConfirm
            | (alternate ? kComCharselectAlternate : 0u);
    }
    const uint32_t row = cursor / kComCharselectColumns;
    const uint32_t targetRow = target / kComCharselectColumns;
    if (row != targetRow) {
        return (targetRow + kComCharselectRows - row) % kComCharselectRows
                == 1u
            ? kComWordDown
            : kComWordUp;
    }
    const uint32_t right =
        (target + kComCharselectColumns - cursor) % kComCharselectColumns;
    return right <= kComCharselectColumns / 2u ? kComWordRight
                                               : kComWordLeft;
}

constexpr uintptr_t kComQueueBase = 0x8A5D60u;
constexpr size_t kComQueueStride = 436u;
constexpr uintptr_t kComScriptVarsAddr = 0x6248E0u;
constexpr size_t kComScriptVarsSize = 0x100u;
constexpr uintptr_t kComScriptVmAddr = 0x62EB80u;
constexpr size_t kComScriptVmSize = 0x40024u;
constexpr uintptr_t kComRngSeedsAddr = 0x4A9938u;
constexpr size_t kComRngSeedsSize = 8u;
constexpr uintptr_t kComContextAddr = 0x870500u;
constexpr size_t kComContextSize = 16u;
constexpr uintptr_t kComUnknownOpcodeLatchAddr = 0x4AB750u;
constexpr uintptr_t kComScriptIdAddr = 0x62D634u;
constexpr uintptr_t kComHudTextAddr = 0x623940u;
constexpr size_t kComHudTextSize = 0x104u;
constexpr uintptr_t kComWindowHandleAddr = 0x66EE4Cu;
constexpr uintptr_t kComScriptBankIdsAddr = 0x623920u;
constexpr uintptr_t kComScriptBankHeadersAddr = 0x62D744u;
constexpr size_t kComScriptBankStride = 272u;
constexpr uint32_t kComScriptBankCount = 20u;
constexpr size_t kComFighterOwnershipOffset = 1400u;
constexpr size_t kComFighterFacingOffset = 170u;
constexpr size_t kComFighterTeamOffset = 171u;
constexpr size_t kComFighterSlotOffset = 172u;

struct ComShadowRangeSpec {
    uintptr_t address = 0;
    size_t size = 0;
    bool carried = false;
};

constexpr size_t kComShadowRangeCount = 9u;

constexpr std::array<ComShadowRangeSpec, kComShadowRangeCount>
comShadowRangeSpecs(uint32_t slot) {
    return {{
        { kComQueueBase + kComQueueStride * slot, kComQueueStride, true },
        { kComScriptVarsAddr, kComScriptVarsSize, true },
        { kComScriptVmAddr, kComScriptVmSize, true },
        { kComRngSeedsAddr, kComRngSeedsSize, true },
        { kComContextAddr, kComContextSize, false },
        { kComUnknownOpcodeLatchAddr, sizeof(uint32_t), false },
        { kComScriptIdAddr, sizeof(uint32_t), false },
        { kComHudTextAddr, kComHudTextSize, false },
        { kComWindowHandleAddr, sizeof(uint32_t), false },
    }};
}

constexpr size_t kComShadowRngRangeIndex = 3u;
constexpr size_t kComScriptBankMaxBytes = 0x100000u;

constexpr bool comScriptBankCarryable(uintptr_t pointer, size_t bytes) {
    return pointer != 0u && bytes >= 2u && bytes <= kComScriptBankMaxBytes;
}

struct ComShadowKey {
    uint32_t epoch = 0;
    uint32_t layout = 0;
    uint32_t slot = 0;
    uintptr_t bankPointer = 0;
    size_t bankBytes = 0;

    constexpr bool operator==(const ComShadowKey& other) const {
        return epoch == other.epoch && layout == other.layout
            && slot == other.slot && bankPointer == other.bankPointer
            && bankBytes == other.bankBytes;
    }
};

class ComShadowSwap {
public:
    void clear() {
        _ranges.clear();
        _private.clear();
        _saved.clear();
        _entered = false;
        _seeded = false;
    }

    bool add(uint8_t* live, size_t size, bool carried) {
        if (_entered || live == nullptr || size == 0u) return false;
        for (const Range& other : _ranges) {
            if (live < other.live + other.size && other.live < live + size)
                return false;
        }
        Range range{};
        range.live = live;
        range.size = size;
        range.carried = carried;
        range.savedOffset = _saved.size();
        range.privateOffset = _private.size();
        _saved.resize(_saved.size() + size);
        if (carried) _private.resize(_private.size() + size);
        _ranges.push_back(range);
        _seeded = false;
        return true;
    }

    bool seedPrivateFromLive() {
        if (_entered) return false;
        for (const Range& range : _ranges) {
            if (range.carried) {
                std::memcpy(_private.data() + range.privateOffset,
                            range.live, range.size);
            }
        }
        _seeded = true;
        return true;
    }

    bool setPrivate(size_t index, const uint8_t* bytes, size_t size) {
        if (_entered || index >= _ranges.size() || bytes == nullptr)
            return false;
        const Range& range = _ranges[index];
        if (!range.carried || size != range.size) return false;
        std::memcpy(_private.data() + range.privateOffset, bytes, size);
        return true;
    }

    const uint8_t* privateBytes(size_t index) const {
        if (index >= _ranges.size() || !_ranges[index].carried)
            return nullptr;
        return _private.data() + _ranges[index].privateOffset;
    }

    bool enter() {
        if (_entered || !_seeded || _ranges.empty()) return false;
        for (const Range& range : _ranges) {
            std::memcpy(_saved.data() + range.savedOffset, range.live,
                        range.size);
        }
        for (const Range& range : _ranges) {
            if (range.carried) {
                std::memcpy(range.live,
                            _private.data() + range.privateOffset,
                            range.size);
            }
        }
        _entered = true;
        return true;
    }

    bool leave(bool keepPrivate) {
        if (!_entered) return false;
        for (const Range& range : _ranges) {
            if (range.carried && keepPrivate) {
                std::memcpy(_private.data() + range.privateOffset,
                            range.live, range.size);
            }
            std::memcpy(range.live, _saved.data() + range.savedOffset,
                        range.size);
        }
        _entered = false;
        return true;
    }

    bool entered() const { return _entered; }
    bool seeded() const { return _seeded; }
    size_t rangeCount() const { return _ranges.size(); }

private:
    struct Range {
        uint8_t* live = nullptr;
        size_t size = 0;
        bool carried = false;
        size_t savedOffset = 0;
        size_t privateOffset = 0;
    };
    std::vector<Range> _ranges;
    std::vector<uint8_t> _private;
    std::vector<uint8_t> _saved;
    bool _entered = false;
    bool _seeded = false;
};

constexpr uint32_t kComShadowIssueLimit = 3u;

struct ComShadowHealth {
    uint32_t calls = 0;
    uint32_t leaks = 0;
    uint32_t faults = 0;
    bool disabled = false;

    void recordCall() { ++calls; }
    void recordLeak() {
        if (++leaks >= kComShadowIssueLimit) disabled = true;
    }
    void recordFault() {
        ++faults;
        disabled = true;
    }
};

}

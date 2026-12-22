#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace qnetplay::spectator {

constexpr size_t kSetFighterSlots = 4u;
constexpr uint8_t kInactiveFighterId = 0xFFu;
constexpr uint8_t kMaxSelectableFighterId = 33u;
constexpr uint8_t kSelectorCells = 24u;
constexpr uint8_t kMaxPaletteIndex = 3u;
constexpr uint8_t kMaxConfirmState = 4u;

enum class SetEventClass : uint8_t {
    DeterministicCommand = 1,
    Assertion = 2,
    PresentationMetadata = 3,
    Terminal = 4,
};

enum class SetEventKind : uint16_t {
    RosterSelected = 1,
    StageSelected = 2,
    MatchStarted = 3,
    RoundStarted = 4,
    RoundEnded = 5,
    MatchResult = 6,
    RematchRequested = 7,
    ReturnedToCharacterSelect = 8,
    RouteEpochChanged = 9,
    SessionPaused = 20,
    SessionResumed = 21,
    DelayChanged = 40,
    NetworkSample = 41,
    WallClockPause = 42,
    PaletteSelected = 43,
    SegmentTerminal = 60,
};

enum class SetSegmentTerminalReason : uint16_t {
    Completed = 1,
    Disconnected = 2,
    ProcessExit = 3,
    RecordingFailure = 4,
    RecoveredPrefix = 5,
    RecorderOverflow = 6,
};

bool isKnownSetEventKind(uint16_t value);
bool isKnownSetSegmentTerminalReason(uint16_t value);

SetEventClass setEventClassOf(SetEventKind kind);

struct SetFighterIdentity {
    uint8_t nativeCharacterId = kInactiveFighterId;
    uint8_t paletteIndex = 0;

    bool operator==(const SetFighterIdentity& o) const {
        return nativeCharacterId == o.nativeCharacterId
            && paletteIndex == o.paletteIndex;
    }
    bool operator!=(const SetFighterIdentity& o) const {
        return !(*this == o);
    }
};

struct SetSelectorProof {
    uint8_t cursorCell = 0;
    uint8_t alternateFlag = 0;
    uint8_t confirmState = 0;

    bool operator==(const SetSelectorProof& o) const {
        return cursorCell == o.cursorCell
            && alternateFlag == o.alternateFlag
            && confirmState == o.confirmState;
    }
    bool operator!=(const SetSelectorProof& o) const {
        return !(*this == o);
    }
};

constexpr size_t kSetPaletteEntryBytes = 64;

struct SetEvent {
    uint32_t eventIndex = 0;
    uint32_t recordCursor = 0;
    uint64_t recordDigest = 0;
    uint32_t timelineFrame = 0;
    SetEventKind kind = SetEventKind::MatchStarted;
    SetSegmentTerminalReason terminalReason =
        SetSegmentTerminalReason::Completed;
    uint32_t matchId = 0;
    uint32_t rosterEpoch = 0;
    uint64_t valueA = 0;
    uint64_t valueB = 0;
    uint32_t valueC = 0;
    uint8_t selectorProofMask = 0;
    uint8_t activeSlotMask = 0;
    SetFighterIdentity roster[kSetFighterSlots]{};
    SetSelectorProof selectorProof[kSetFighterSlots]{};
    uint8_t slotToSourceRoute[kSetFighterSlots] = {0, 1, 2, 3};
    uint8_t paletteEntries[kSetPaletteEntryBytes] = {};
    uint64_t stateProof = 0;
    uint64_t rollingDigest = 0;

    bool operator==(const SetEvent& other) const;
    bool operator!=(const SetEvent& other) const { return !(*this == other); }
};

uint64_t advanceSetEventDigest(uint64_t previous,
                               uint64_t gameId,
                               const SetEvent& event);

bool isValidSetEvent(const SetEvent& event);

enum class SetEventResult {
    Ok,
    ExactDuplicate,
    InvalidArgument,
    Gap,
    ConflictingDuplicate,
    BoundaryMismatch,
    DigestMismatch,
    OrderViolation,
    LimitReached,
};

constexpr uint64_t kMatchStartedHasJumpMetaBit = 1ull << 24;
constexpr uint64_t kMatchStartedAnchorExactBit = 1ull << 25;
constexpr uint64_t kMatchStartedFreshRosterBit = 1ull << 26;
constexpr unsigned kMatchStartedP1CharShift = 27u;
constexpr unsigned kMatchStartedP1ColorShift = 33u;
constexpr unsigned kMatchStartedP2CharShift = 35u;
constexpr unsigned kMatchStartedP2ColorShift = 41u;
constexpr unsigned kMatchStartedP1WinsShift = 43u;
constexpr unsigned kMatchStartedP2WinsShift = 53u;
constexpr uint8_t kMatchStartedMaxCharId = 35u;
constexpr uint8_t kMatchStartedMaxColor = 3u;
constexpr uint16_t kMatchStartedMaxWins = 1023u;
constexpr uint8_t kMaxLogicalArenaId = 27u;
constexpr uint8_t kMinAppliedArenaId = 1u;
constexpr uint8_t kMaxAppliedArenaId = 28u;
constexpr uint8_t kMaxBgmTrackId = 36u;

struct MatchStartedJumpMeta {
    bool present = false;
    bool anchorExact = false;
    bool freshRoster = false;
    uint32_t rngGameplay = 0;
    uint32_t rngCosmetic = 0;
    uint8_t logicalArenaId = 0;
    uint8_t appliedArenaId = 0;
    uint8_t bgmTrack = 0;
    uint8_t p1Char = 0;
    uint8_t p1Color = 0;
    uint8_t p2Char = 0;
    uint8_t p2Color = 0;
    uint16_t p1Wins = 0;
    uint16_t p2Wins = 0;
    uint64_t preStateHash = 0;
};

inline void packMatchStartedJumpMeta(const MatchStartedJumpMeta& meta,
                                     uint64_t& valueA,
                                     uint64_t& valueB,
                                     uint64_t& stateProof) {
    if (!meta.present) {
        valueA = 0;
        valueB = 0;
        stateProof = 0;
        return;
    }
    const uint8_t clampedP1Char =
        meta.p1Char > kMatchStartedMaxCharId ? kMatchStartedMaxCharId : meta.p1Char;
    const uint8_t clampedP2Char =
        meta.p2Char > kMatchStartedMaxCharId ? kMatchStartedMaxCharId : meta.p2Char;
    const uint8_t clampedP1Color =
        meta.p1Color > kMatchStartedMaxColor ? kMatchStartedMaxColor : meta.p1Color;
    const uint8_t clampedP2Color =
        meta.p2Color > kMatchStartedMaxColor ? kMatchStartedMaxColor : meta.p2Color;
    const uint16_t clampedP1Wins =
        meta.p1Wins > kMatchStartedMaxWins ? kMatchStartedMaxWins : meta.p1Wins;
    const uint16_t clampedP2Wins =
        meta.p2Wins > kMatchStartedMaxWins ? kMatchStartedMaxWins : meta.p2Wins;
    valueA = static_cast<uint64_t>(meta.rngGameplay)
        | (static_cast<uint64_t>(meta.rngCosmetic) << 32);
    valueB = static_cast<uint64_t>(meta.logicalArenaId)
        | (static_cast<uint64_t>(meta.appliedArenaId) << 8)
        | (static_cast<uint64_t>(meta.bgmTrack) << 16)
        | kMatchStartedHasJumpMetaBit
        | (meta.anchorExact ? kMatchStartedAnchorExactBit : 0ull)
        | (meta.freshRoster ? kMatchStartedFreshRosterBit : 0ull)
        | (static_cast<uint64_t>(clampedP1Char & 0x3Fu) << kMatchStartedP1CharShift)
        | (static_cast<uint64_t>(clampedP1Color & 0x03u) << kMatchStartedP1ColorShift)
        | (static_cast<uint64_t>(clampedP2Char & 0x3Fu) << kMatchStartedP2CharShift)
        | (static_cast<uint64_t>(clampedP2Color & 0x03u) << kMatchStartedP2ColorShift)
        | (static_cast<uint64_t>(clampedP1Wins & 0x3FFu) << kMatchStartedP1WinsShift)
        | (static_cast<uint64_t>(clampedP2Wins & 0x3FFu) << kMatchStartedP2WinsShift);
    stateProof = meta.preStateHash;
}

inline MatchStartedJumpMeta unpackMatchStartedJumpMeta(const SetEvent& event) {
    MatchStartedJumpMeta out{};
    if ((event.valueB & kMatchStartedHasJumpMetaBit) == 0) return out;
    out.present = true;
    out.anchorExact = (event.valueB & kMatchStartedAnchorExactBit) != 0;
    out.freshRoster = (event.valueB & kMatchStartedFreshRosterBit) != 0;
    out.rngGameplay = static_cast<uint32_t>(event.valueA & 0xFFFFFFFFull);
    out.rngCosmetic = static_cast<uint32_t>((event.valueA >> 32) & 0xFFFFFFFFull);
    out.logicalArenaId = static_cast<uint8_t>(event.valueB & 0xFFu);
    out.appliedArenaId = static_cast<uint8_t>((event.valueB >> 8) & 0xFFu);
    out.bgmTrack = static_cast<uint8_t>((event.valueB >> 16) & 0xFFu);
    out.p1Char = static_cast<uint8_t>((event.valueB >> kMatchStartedP1CharShift) & 0x3Fu);
    out.p1Color = static_cast<uint8_t>((event.valueB >> kMatchStartedP1ColorShift) & 0x03u);
    out.p2Char = static_cast<uint8_t>((event.valueB >> kMatchStartedP2CharShift) & 0x3Fu);
    out.p2Color = static_cast<uint8_t>((event.valueB >> kMatchStartedP2ColorShift) & 0x03u);
    out.p1Wins = static_cast<uint16_t>((event.valueB >> kMatchStartedP1WinsShift) & 0x3FFu);
    out.p2Wins = static_cast<uint16_t>((event.valueB >> kMatchStartedP2WinsShift) & 0x3FFu);
    out.preStateHash = event.stateProof;
    return out;
}

struct SetMatchIndexEntry {
    uint32_t matchId = 0;
    uint32_t ordinal = 0;
    uint32_t firstRecord = 0;
    uint32_t lastRecord = 0;
    uint32_t firstTimelineFrame = 0;
    uint32_t lastTimelineFrame = 0;
    uint32_t roundCount = 0;
    uint8_t winningSideMask = 0;
    uint8_t roundsSideZero = 0;
    uint8_t roundsSideOne = 0;
    bool independentBootstrap = false;
    bool ended = false;
    uint32_t startEventIndex = 0;
    uint32_t endEventIndex = 0;
    uint32_t rosterEpoch = 0;
    uint32_t stageId = 0;
    SetFighterIdentity roster[kSetFighterSlots]{};
    uint8_t activeSlotMask = 0;
    uint8_t ownership[kSetFighterSlots] = {0, 1, 2, 3};
    bool hasJumpMeta = false;
    bool anchorExact = false;
    bool freshRoster = false;
    uint32_t rngGameplay = 0;
    uint32_t rngCosmetic = 0;
    uint8_t logicalArenaId = 0;
    uint8_t appliedArenaId = 0;
    uint8_t bgmTrack = 0;
    uint8_t p1Char = 0;
    uint8_t p1Color = 0;
    uint8_t p2Char = 0;
    uint8_t p2Color = 0;
    uint16_t p1Wins = 0;
    uint16_t p2Wins = 0;
    uint64_t preStateHash = 0;
};

constexpr size_t kMaxSetEvents = 65536u;

class SpectatorSetTimeline {
public:
    SpectatorSetTimeline() = default;

    void reset(uint64_t gameId, uint32_t firstTimelineFrame);
    void jumpToBoundary(uint32_t targetEventIndex, uint32_t targetMatchId);
    bool truncateTo(uint32_t eventCount);

    bool isBound() const { return _bound; }
    uint64_t gameId() const { return _gameId; }

    SetEventResult append(const SetEvent& event,
                          uint32_t confirmedNextRecord,
                          uint64_t chainDigestBefore,
                          SetEvent* stored = nullptr);

    size_t eventCount() const { return _events.size(); }
    uint32_t nextEventIndex() const {
        return _eventBase + static_cast<uint32_t>(_events.size());
    }
    bool event(uint32_t index, SetEvent& out) const;
    const std::vector<SetEvent>& events() const { return _events; }

    uint32_t eventsBeforeRecord(uint32_t cursor) const;
    bool boundaryDigest(uint32_t cursor, uint64_t& digest) const;
    bool nextEventCursorAfter(uint32_t cursor, uint32_t& out) const;

    const std::vector<SetMatchIndexEntry>& matches() const {
        return _matches;
    }
    bool matchById(uint32_t matchId, SetMatchIndexEntry& out) const;
    bool matchByOrdinal(uint32_t ordinal, SetMatchIndexEntry& out) const;
    bool currentMatch(uint32_t receivedNext, SetMatchIndexEntry& out) const;

    bool seekRecordForMatch(uint32_t matchId, uint32_t& outRecord) const;
    bool seekRecordForCurrentMatch(uint32_t receivedNext,
                                   uint32_t& outRecord) const;

    bool paused() const { return _paused; }
    uint32_t matchCount() const {
        return static_cast<uint32_t>(_matches.size());
    }
    void setScore(uint32_t& sideZero, uint32_t& sideOne) const;

private:
    bool _bound = false;
    uint64_t _gameId = 0;
    uint32_t _firstTimelineFrame = 0;
    uint32_t _eventBase = 0;
    std::vector<SetEvent> _events;
    std::vector<SetMatchIndexEntry> _matches;
    bool _paused = false;
    uint32_t _openMatchId = 0;
    uint32_t _highestMatchId = 0;
    uint32_t _baseHighestMatchId = 0;
    uint32_t _pendingRosterEpoch = 0;
    uint32_t _pendingStageId = 0;
    uint8_t _pendingActiveSlotMask = 0;
    uint8_t _pendingOwnership[kSetFighterSlots] = {0, 1, 2, 3};
    SetFighterIdentity _pendingRoster[kSetFighterSlots]{};

    SetEventResult checkOrder(const SetEvent& event) const;
    void applyToIndex(const SetEvent& event);
    SetMatchIndexEntry* findMatch(uint32_t matchId);
};

}

#pragma once

#include "game/replay/ReplayIpcWorker.h"
#include "ipc/IpcConfig.h"
#include "spectator/SpectatorProtocol.h"
#include "spectator/SpectatorProtocolV4.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace qreplay {
class ReplayRecordPublisherV2;
}

namespace qgame::spectator_publish {

constexpr uint32_t kSidecarMagic = 0x53504351u;
constexpr uint16_t kSidecarSchemaVersion = 3u;
constexpr size_t kSidecarHeaderBytes = 36u;
constexpr uint32_t kMaxSidecarPayloadBytes = 2u * 1024u * 1024u;

enum class SidecarMessageKind : uint16_t {
    Hello = 1,
    Start = 2,
    Confirmed = 3,
    Seal = 5,
    TailProof = 6,
    PublicationFault = 7,
    ConnectedDescriptorV4 = 8,
    ConnectedPublicationV4 = 9,
    ChainedSetEvent = 10,
};

enum class PublishDisableReason : uint16_t {
    None = 0,
    RingOverflow = 1,
    ChannelFailed = 3,
    Stopped = 4,
    InvalidRecord = 5,
};

const char* publishDisableReasonText(PublishDisableReason reason);

struct SidecarStartInfo {
    uint64_t gameId = 0u;
    uint64_t simulationContract = 0u;
    qnetplay::compat::CompatibilityIdentityWire compatibilityIdentity{};
    uint64_t initialStateHash = 0u;
    uint64_t initialDigest = 0u;
    uint32_t firstTimelineFrame = 0u;
    uint16_t playerOneDelay = 0u;
    uint16_t playerTwoDelay = 0u;
    uint16_t rollbackWindow = 0u;
};
constexpr size_t kConfirmedRingCapacity = 8192u;

struct SidecarPublisherOptions {
    size_t drainPerTurn = 512u;
    uint32_t connectTimeoutMs = 2000u;
    uint32_t writeTimeoutMs = 1000u;
    uint32_t maxReconnectAttempts = 8u;
    uint32_t reconnectDeadlineMs = 6000u;
    uint32_t reconnectBackoffMs = 25u;
    uint32_t idleSleepMs = 1u;
    uint32_t tailProofIdleMs = 40u;
    bool inlineWorker = false;
};

struct SidecarPublisherStats {
    uint8_t active = 0u;
    uint8_t connected = 0u;
    uint8_t disabled = 0u;
    uint16_t disableReason = 0u;
    uint64_t published = 0u;
    uint64_t dropped = 0u;
    uint64_t written = 0u;
    uint32_t ringHighWater = 0u;
    uint8_t sealed = 0u;
    uint8_t faulted = 0u;
    uint8_t faultSent = 0u;
    uint32_t terminalRecordCursor = 0u;
    uint64_t terminalPrefixDigest = 0u;
    uint64_t tailProofsWritten = 0u;
    uint64_t connectedPublicationsWritten = 0u;
    uint32_t connectedNextItemSequence = 0u;
    uint32_t connectedNextRecordCursor = 0u;
    uint8_t connectedEnabled = 0u;
    uint8_t connectedSealed = 0u;
};
bool startSidecarPublisher(const qipc::IpcConfig& cfg);

bool startClientPrivateSidecarPublisher(const qipc::IpcConfig& cfg);

void stopSidecarPublisher();

bool publishConfirmed(const qnetplay::spectator::ConfirmedRecord& record);

bool publishChainedSetEvent(qnetplay::spectator::SetEvent event);

void publishSeal(uint16_t reason, uint64_t postTailStateHash);

void publishFault(PublishDisableReason reason,
                  uint64_t postTailStateHash = 0u);

void publishTailProof(uint32_t recordCursor, uint64_t postTailStateHash);

bool sidecarPublisherActive();

bool publishStart(const SidecarStartInfo& info, const void* metadata,
                  size_t metadataLen);

SidecarPublisherStats sidecarStats();

bool startSidecarPublisherForTest(const qipc::IpcConfig& cfg,
                                  const SidecarPublisherOptions& options,
                                  ByteChannel* channel);
bool startClientPrivateSidecarPublisherForTest(
    const qipc::IpcConfig& cfg, const SidecarPublisherOptions& options,
    ByteChannel* channel);
void pumpSidecarForTest();

qreplay::ReplayRecordPublisherV2* connectedReplayPublisherV4();
bool connectedReplayPublisherReadyV4();
bool publishConnectedOutOfGameV4(
    uint32_t sourceTimelineFrame,
    const qreplay::ConfirmedGameFrameCoreV2& frame);
bool publishConnectedSetEventV4(
    const qnetplay::spectator::SetEventPayloadV4& event);
bool publishConnectedSetSealV4(
    qnetplay::spectator::ConnectedSetTerminalReasonV4 reason,
    uint64_t postTailStateHash);
bool popConnectedAcceptedEndAckV4(qreplay::GameCommitAckV2& out);

constexpr size_t kConnectedPublisherMinCapacityV4 = 4u;
constexpr size_t kConnectedPublisherMaxCapacityV4 = 8192u;
constexpr size_t kConnectedPublisherDefaultCapacityV4 = 1024u;

enum class ConnectedPublishResultV4 : uint8_t {
    Accepted,
    InvalidArgument,
    OrderViolation,
    Overflow,
    Disabled,
};

struct ConnectedPublisherStatsV4 {
    uint64_t accepted = 0u;
    uint64_t consumed = 0u;
    uint64_t rejected = 0u;
    uint32_t highWater = 0u;
    bool overflowLatched = false;
    bool gameOpen = false;
    bool sealQueued = false;
};

class ConnectedPublisherQueueV4 {
public:
    explicit ConnectedPublisherQueueV4(
        size_t capacity = kConnectedPublisherDefaultCapacityV4);

    bool valid() const { return valid_; }
    ConnectedPublishResultV4 publish(
        const qnetplay::spectator::ConnectedPublicationV4& publication);
    bool pop(qnetplay::spectator::ConnectedPublicationV4& out);
    void reset();
    ConnectedPublisherStatsV4 stats() const;
    size_t capacity() const { return slots_.size(); }

private:
    std::vector<qnetplay::spectator::ConnectedPublicationV4> slots_;
    std::atomic<uint64_t> read_{0u};
    std::atomic<uint64_t> write_{0u};
    std::atomic<uint64_t> accepted_{0u};
    std::atomic<uint64_t> consumed_{0u};
    std::atomic<uint64_t> rejected_{0u};
    std::atomic<uint32_t> highWater_{0u};
    std::atomic<bool> overflowLatched_{false};
    std::atomic<bool> gameOpen_{false};
    std::atomic<bool> sealQueued_{false};
    bool valid_ = false;
};

}

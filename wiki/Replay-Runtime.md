# Replay runtime

This page covers the in-game side of replays: the code inside the injected `qoh99_netplay.dll` that records a match and plays one back. The caster side (recording host, catalog, browser, playback launch) is in [Replays](Replays.md). The on-disk byte layout is in [Replay file format](Replay-File-Format.md).

Two independent features live in the runtime because they share one worker and one vocabulary:

- Playback (`MODE_REPLAY`): consume one caster-validated game, inject its recorded actions, check every proof, and obey local viewer controls.
- Recording (any owning mode with `recordEnabled`): publish the confirmed canonical timeline to the caster, which writes the `.q99r` file.

## Files

Game-side glue, under `src/game/replay/`:

| File | Holds |
| --- | --- |
| [ReplayRuntime.h](../src/game/replay/ReplayRuntime.h), [ReplayRuntime.cpp](../src/game/replay/ReplayRuntime.cpp) | The game-thread facade GameHooks calls: playback lifecycle, viewer transport, slot planning, takeover, folder playback, recorder seam, status publication to the wrapper |
| [ReplayIpcWorker.h](../src/game/replay/ReplayIpcWorker.h), [ReplayIpcWorker.cpp](../src/game/replay/ReplayIpcWorker.cpp) | The non-simulation worker thread that owns both pipes, the SPSC rings, framing checks, reconnect budgets |
| [ReplayTimelineSource.h](../src/game/replay/ReplayTimelineSource.h), [ReplayTimelineSource.cpp](../src/game/replay/ReplayTimelineSource.cpp) | Legacy (wire-v2) producer that drains the worker rings into the shared timeline, plus the ephemeral snapshot pool |

Shared, platform-free logic, under `src/replay/` (no Windows headers, no I/O, unit-testable on any host):

| File | Holds |
| --- | --- |
| [ReplayIpcWire.h](../src/replay/ReplayIpcWire.h) | The only definition of the game/caster IPC wire format, both generations |
| [ReplayPlaybackSessionV2.h](../src/replay/ReplayPlaybackSessionV2.h), [.cpp](../src/replay/ReplayPlaybackSessionV2.cpp) | One-game playback state machine: proofs, input latch, terminal fence, typed result |
| [ConfirmedTimeline.h](../src/replay/ConfirmedTimeline.h), [.cpp](../src/replay/ConfirmedTimeline.cpp) | V2 timeline validator and the fully prebuffered timeline buffer |
| [ReplayRecordingCoordinator.h](../src/replay/ReplayRecordingCoordinator.h), [.cpp](../src/replay/ReplayRecordingCoordinator.cpp) | Per-game recording segmentation: Begin, Tick, End |
| [ReplayPublisherQueueV2.h](../src/replay/ReplayPublisherQueueV2.h), [.cpp](../src/replay/ReplayPublisherQueueV2.cpp) | V2 publication ring between the game thread and the worker |
| [GameEpochTracker.h](../src/replay/GameEpochTracker.h), [.cpp](../src/replay/GameEpochTracker.cpp) | Decides when a new independently bootable game begins |
| [ReplayTakeoverController.h](../src/replay/ReplayTakeoverController.h), [.cpp](../src/replay/ReplayTakeoverController.cpp) | Takeover state machine and its input branch store |
| [ReplayNavigation.h](../src/replay/ReplayNavigation.h) | Seek/restart/step-back target tracking for V3 playback |
| [ReplaySeekCache.h](../src/replay/ReplaySeekCache.h) | In-process snapshot cache used to shorten a rewind |
| [ReplayWinScreen.h](../src/replay/ReplayWinScreen.h) | Win screen epilogue predicates and Bye reason selection |
| [ReplayCheckpoint.h](../src/replay/ReplayCheckpoint.h), [.cpp](../src/replay/ReplayCheckpoint.cpp) | Portable, pointer-free checkpoint codec |
| [ReplayTimeline.h](../src/replay/ReplayTimeline.h), [.cpp](../src/replay/ReplayTimeline.cpp) | Legacy transport-neutral confirmed timeline buffer |
| [ReplayPlaybackController.h](../src/replay/ReplayPlaybackController.h), [.cpp](../src/replay/ReplayPlaybackController.cpp) | Legacy shared pacing scheduler |
| [ReplayRecorderQueue.h](../src/replay/ReplayRecorderQueue.h), [.cpp](../src/replay/ReplayRecorderQueue.cpp) | Legacy session-wide publication ring |

Tests sit next to each group in `tests/`.

## Two generations

Two generations of the stack exist side by side.

- Product path: container Q99R v2, IPC wire v3. One game per transaction. The broker transfers one complete validated game before playback becomes ready. Recording is segmented per game. Every product `MODE_REPLAY` launch and every product recorder start uses this path.
- Legacy path: IPC wire v2, the streaming `ReplayTimelineSource`, `ConfirmedTimelineBuffer` and `PlaybackController`, and the session-wide `ReplayRecorderQueue`. It is kept only for the older focused unit fixtures, which run the worker inline. The test start options choose it by default; new tests opt in to v3 explicitly.

The two never share a queue slot or a message: a v1 session-wide record and a v2 per-game transaction must not be able to reinterpret each other's bytes.

## Terms

- Canonical tick, replay frame: one advancing simulation frame of one game. Replay frames are numbered from 0 inside a game.
- Source frame: the frame number of the run that produced the recording (netplay or offline). It proves adjacency while recording. It is never the canonical game identity.
- Outer slot: one pass of the game's frame dispatcher hook. A slot runs zero, one or several canonical ticks and presents at most one frame.
- Lane: one of four logical input sources. A 1v1 game uses lanes 0 and 1; lanes 2 and 3 are stated inactive, never omitted.
- Compact action mask: the stored input form, buttons in bits 0..3 and directions in bits 8..11 (`0x0F0F`). Any other bit is invalid.
- Pre-state hash, post-state hash: the state hash before and after one tick.
- Rolling digest: an ordered digest chained over frames and events. Each record carries the chained value.
- Endpoint: where the transferred game ends. Either `RecordedGameEnd` (the file has its terminal) or `UnsealedValidatedPrefix` (a validated prefix of an unfinished file).
- Launch generation and nonce: per-launch values from the IPC config that bind every IPC frame to this launch.
- Game identity: game generation plus a 128-bit game UUID. Generation 1 is the first game of a session; a higher generation is a rematch.
- Recording generation: one start-to-stop life of the recorder channel.

## Invariants

The runtime exists to hold five rules.

1. No game-thread I/O. The per-frame entry points do bounded copies only: no allocation, no contended lock, no wait, no file, pipe or socket call. All pipe traffic is on the worker thread, reached through preallocated bounded single-producer single-consumer rings.
2. Verified replay mode owns no player input. No netplay core, spectator session, socket, native DirectInput/WinMM/SDL polling or binding evaluation feeds the verified transaction. `startReplayRuntime` refuses to run unless the mode is `MODE_REPLAY` and `qipc::validateReplayLaunch` accepts the config. A replay that could own a socket, a player slot, an input profile or a probe driver is not a replay; "watch anyway" never bypasses this.
3. Repeated reads are stable. `replayInjectedAction(lane)` returns the same latched value for every call inside one canonical tick. QOH reads input more than once per frame and must never see two masks. A lane that is not active this frame reads neutral, never a stale or predicted value.
4. Fail closed. A structural mismatch halts before another record is consumed and produces a typed diagnostic. The first cause wins, so a cascade cannot overwrite the real diagnosis. A diagnostic never carries an endpoint, device identity, path or cookie.
5. Recording is disposable, gameplay is not. A full queue, a dead caster or a pipe error disables that recording generation, counts the drop, and leaves the match untouched. It never delays, stalls or alters a frame.

Logging follows rule 1. `QLOG` is a buffered file write, so the per-frame paths never log. The legacy path latches what it needs into a deferred slot that is flushed at outer-slot boundaries (`replayPlanOuterSlot`, `replayCommitFrame`). Periodic lines: one `[replay.play] frame` line per 300 frames plus the first frame and the frame after each seek; one `[replay.record] published` line per 600 records.

## The IPC worker

`ReplayIpcWorker` is one thread that owns the two private channels:

- the playback (broker) channel, caster to game and back;
- the recorder channel, game to caster with acknowledgements coming back.

Rules, in order of importance:

1. The game thread never touches a pipe, a file, a mutex held by the worker or an allocation it owns. It only pushes to and pops from preallocated rings.
2. Every inbound byte is untrusted even though the peer is a local process. Magic, version, generation, nonce, monotonic sequence, payload length, header CRC and payload CRC are checked before a decoder sees the bytes. All length arithmetic is checked.
3. Generation plus nonce make a stale worker structurally unable to feed a new game. A message without the exact pair for this launch is a protocol violation, not a hiccup.
4. Playback is flow-controlled, never lossy. Recording is the opposite: a full queue drops and disables.
5. Reconnect is bounded. When the budget is spent the worker publishes a typed fault; it never spins and never leaves playback stalled with no explanation.

Details:

- The byte channel is an explicitly non-blocking duplex interface (`ByteChannel`). Production uses an overlapped Win32 named pipe; tests use an in-memory channel. The interface is byte-oriented so framing, length checks and CRC are identical for every transport. A read that returns zero bytes with success is the normal idle case. A partial write is a failure: framing is all or nothing.
- Pipe access: the playback server is duplex, but the recorder and spectator publication servers are inbound-only. Opening an inbound-only pipe with read access fails with access denied. The client asks for duplex first and falls back to write-only. A write-only channel is healthy and permanently empty; reading it reports "nothing to read", never a fault.
- One connect call is one bounded attempt. The worker owns the retry policy.
- Reconnect defaults: connect timeout 2000 ms, write timeout 1000 ms, 8 attempts, 6000 ms deadline, 25 ms backoff, 1 ms idle sleep.
- The playback channel uses the attempt budget with no backoff: the caster creates that pipe before it asks the game to play, so a spent budget really is a dead channel.
- The recorder channel races its server into existence. The caster arms the recorder only after the game reports ready, and connect fails instantly while the server does not exist. Attempts are therefore spaced by the backoff, and both the attempt count and the deadline must be spent before the recording is written off.
- A protocol violation is never retried. Retrying a channel that just produced an invalid message would let a stale or hostile writer keep spending the budget. Only a clean transport loss reconnects.
- A fault is the only way playback learns the source became untrustworthy, so it is never lost to a full control ring: the worker retries the publication next turn.
- The worker thread is created with `CreateThread`, not `std::thread`, like every thread in the DLL, so a shutdown under the loader lock cannot deadlock joining a CRT thread object.
- `stop()` is idempotent, joins the thread and closes both channels.
- The header does not include `<windows.h>` (the pipe handle is an opaque pointer) or the shared timeline headers, to keep GameHooks and the headless tests free of those dependencies.

Ring and buffer sizes: frame prefetch 2048, event prefetch 256, control 16, seek commands 8, recorder commit acks 16, playback commands 32, playback outbound 32. Receive staging buffer 128 KiB, allocated once at start. The receive buffer never grows past two staging buffers plus one maximum payload and is compacted once the consumed prefix is significant. The recorder drains at most 256 queue elements per worker turn, so a burst cannot become an unbounded synchronous write loop.

`SourceFault` names why a source stopped being trustworthy: channel lost, reconnect deadline, bad framing, bad payload CRC, stale generation, wrong nonce, sequence violation (replay, regression or gap), payload too large, decode failed, manifest mismatch (the broker streamed a different session than the launch pinned), frame gap, invalid action mask, invalid lane shape, digest break, unexpected message. The worker keeps the specific cause: "the caster sent an impossible action mask" and "the payload was garbage" are different diagnoses.

## IPC wire protocol

[ReplayIpcWire.h](../src/replay/ReplayIpcWire.h) is the single definition. It lives in the `qoh99_replay` library that both the DLL and the caster link, and it is header-only. Both ends use the same encoder and decoder so they cannot drift.

Trust model for both generations: decoders check magic, then the header CRC (which authenticates every other header field), then version, channel, type and the payload bound, with checked arithmetic, and leave the output untouched on any failure. Generation, nonce and sequence are per-peer policy and are checked by each side for its own launch and direction. A frame whose channel byte disagrees with its type is refused.

### Wire v2 envelope (legacy)

Little-endian, fixed 44-byte header, no padding, magic `QRP1`, wire version 2.

| Offset | Field |
| --- | --- |
| 0 | u32 magic |
| 4 | u16 wireVersion |
| 6 | u8 channel (1 recorder, 2 broker) |
| 7 | u8 type |
| 8 | u32 generation |
| 12 | u64 nonce |
| 20 | u32 sequence, +1 per message per direction |
| 24 | u32 param0 (per type; never a length or offset) |
| 28 | u32 param1 |
| 32 | u32 payloadBytes, at most 512 KiB |
| 36 | u32 payloadCrc32c, 0 when the payload is empty |
| 40 | u32 headerCrc32c over bytes 0..39 |
| 44 | payload |

Why this shape:

- Generation, nonce and wire version are in the envelope, not in a handshake payload. Every frame is bound to the launch, and no decoder has to remember whether the peer authenticated earlier.
- The payload CRC is a header field covered by the header CRC. One verified header authenticates the length arithmetic and the payload digest before a payload byte is read, and the exact frame size is known up front.
- param0/param1 carry per-type block metadata (first frame, count, match ordinal, resume point), so payload decoders stay pure record codecs.
- The 512 KiB payload cap is above the largest legal record block and far below the container's chunk limit, so a hostile length cannot become a large allocation inside the game.

Message types: broker game to caster `Hello` 1 (param0 match ordinal, param1 resume frame), `SeekRequest` 2 (from, target), `Bye` 3; broker caster to game `SessionInfo` 16, `SessionStart` 17, `InputBlock` 18 (first frame, count), `EventBlock` 19, `Terminal` 20; recorder `RecorderHello` 32, `RecorderFrames` 33, `RecorderEvents` 34, `RecorderTerminal` 35, `RecorderManifest` 36, `RecorderSessionStart` 37, `RecorderMatchStart` 38, `RecorderMatchEnd` 39.

Payloads:

- Hello (28 bytes): nonce, game pid, wire version, feature bits, manifest digest, reserved zero. The nonce is repeated although the envelope has it: a hello whose body disagrees with its envelope is torn or forged. Outside `MODE_REPLAY` the launch contract pins the nonce to zero, so the recorder channel authenticates on generation plus pid.
- SessionInfo (88 bytes): manifest digest, session UUID, simulation contract id, content digest, match id and ordinal, first/last timeline frame, total frames, match count, bootstrap kind, VS row, CPU mask, lane and slot masks, slot-to-source route, bootstrap fingerprint. The bootstrap fields are stated explicitly because none of them can be inferred from input records. Product limits are never trusted from the peer.
- The manifest digest is the value the launch pins and the broker must repeat. The nonce makes it per-launch, so a broker from a previous launch cannot reproduce it. The formula lives in the wire header because both the launch path and the broker must produce the same value.
- RecorderManifest: the 48-byte replay prefix, a u32 manifest length, then the encoded session manifest. Prefix and manifest travel together so a file can never be opened from half an opening record. The envelope length is authoritative: a shorter manifest inside a longer payload is refused.
- Terminal (24 bytes): reason, reserved zero, last timeline frame, post-tail state hash, rolling digest.
- A reconnect Hello carries the resume point so the caster restreams from where the local timeline stopped. A seek request restarts the inbound stream at the requested frame.

### Wire v3 envelope (product)

Kept in the nested namespace `qreplay::ipc::v3`. Magic `QRP3`, wire version 3, 64-byte header (CRC over the first 60), 512 KiB payload cap.

Header fields in order: magic, wireVersion, channel, type, launchGeneration, gameGeneration, gameUuidLow, gameUuidHigh, launchNonce, sequence, param0, param1, payloadBytes, payloadCrc32c, headerCrc32c.

- Every frame binds a nonzero launch generation and a nonzero random launch nonce.
- Per-game messages also bind the game generation and UUID in the envelope. A message that requires a game binding and has none, or one that must not have a binding and has one, is refused (`BadGameBinding`). Only `RecorderHello`, `RecorderDrain`, `RecorderBye`, `CasterRecorderStatus` and `CasterDrainAck` carry no game binding.
- Payloads do not repeat the game UUID: duplicating identity in a payload creates a disagreement case.

Channels: 1 recorder, 2 playback. Types below 32 belong to the recorder channel.

| Type | Number | Direction |
| --- | --- | --- |
| RecorderHello | 1 | game to caster |
| RecorderGameBegin | 2 | game to caster |
| RecorderFrames | 3 | game to caster |
| RecorderEvents | 4 | game to caster |
| RecorderGameEnd | 5 | game to caster |
| RecorderDrain | 6 | game to caster |
| RecorderBye | 7 | game to caster |
| RecorderPalette | 8 | game to caster |
| CasterGameAccepted | 16 | caster to game |
| CasterGameCommitted | 17 | caster to game |
| CasterGameFailed | 18 | caster to game |
| CasterRecorderStatus | 19 | caster to game |
| CasterDrainAck | 20 | caster to game |
| PlaybackHello | 32 | game to caster |
| PlaybackCommandAck | 33 | game to caster |
| PlaybackStatus | 34 | game to caster |
| PlaybackResult | 35 | game to caster |
| PlaybackBye | 36 | game to caster |
| PlaybackNextGameAck | 37 | game to caster |
| PlaybackSessionInfo | 48 | caster to game |
| PlaybackGameStart | 49 | caster to game |
| PlaybackFrames | 50 | caster to game |
| PlaybackEvents | 51 | caster to game |
| PlaybackEndpoint | 52 | caster to game |
| PlaybackCommand | 53 | caster to game |
| PlaybackPalette | 54 | caster to game |
| PlaybackNextGame | 55 | caster to game |

Required feature sets are exact, not free bitfields. Recorder: composite boundaries, confirmed-only, four source lanes, commit ack. Playback: full prebuffer, headless, presentation ack, device isolation, four source lanes. The worker's `featureBits` option is validated against the required set on start and sent verbatim in the hello; anything extra fails the worker. Launcher-only flags are stripped at the one seam where the launch config becomes worker options. The "superseded state schema" decision travels in its own option for that reason.

Recorder conversation:

1. `RecorderHello` (pid, features, runtime compatibility id, queue capacity).
2. Per game: `RecorderGameBegin` (start plus frame 0), then `RecorderFrames` / `RecorderEvents` batches, optional `RecorderPalette`, then `RecorderGameEnd`.
3. The caster answers `CasterGameAccepted` after Begin and `CasterGameCommitted` (next record, terminal reason, canonical game digest, file digest, file bytes) or `CasterGameFailed` (code: protocol, identity, sequence, validation, storage, flush, rename, process exit, internal) after End. Begin and End wait for their acknowledgement before another queue element may acquire or release the game binding.
4. `CasterRecorderStatus` reports the host state (listening, connected, waiting for game, writing, finalizing, draining, finished, failed transport, failed file) and counters. An exact retransmission of an ack or status is idempotent.
5. At shutdown: `RecorderDrain` (next publisher sequence, games begun and ended, whether an open game was abandoned), `CasterDrainAck`, `RecorderBye`.

The typed encoders are named after their wire message so a caller cannot encode `RecorderGameEnd` as the smaller bare game-end payload. A completed game carries its final confirmed win screen tick together with the game result in the End message; an abnormal end carries no extra tick. A palette message is cosmetic: the recorder host writes it as a non-critical chunk and a failure to carry it never fails the recording. A palette with no game to belong to is dropped.

Playback conversation:

1. `PlaybackHello` (pid, features, headless flag, prebuffer limits, container reader major, runtime compatibility id, state-hash algorithm id, bootstrap schema id).
2. `PlaybackSessionInfo` (400 bytes: container version, feature flags, frame and event counts, lane and fighter masks, file and canonical digests, validated source byte count and range digest, recorded simulation contract, endpoint).
3. `PlaybackGameStart`, then `PlaybackFrames`, optional `PlaybackPalette`, `PlaybackEvents`, and `PlaybackEndpoint`.
4. After the endpoint: `PlaybackCommand` from the caster, answered by `PlaybackCommandAck`; periodic `PlaybackStatus`; one `PlaybackResult`; `PlaybackBye`.
5. For folder playback: `PlaybackNextGame` answered by `PlaybackNextGameAck`.

Receive phases in the worker: waiting for session info, waiting for game start, receiving frames, receiving events or endpoint, ready, faulted. A message that arrives in the wrong phase is a fault.

Session info is checked against the launch binding. The recorded contract is compared against the local contract with membership on the state-hash algorithm and equality on everything else: the runtime keeps every state-hash primitive it has ever written and plays each file back with its own. The game start's contract is compared with the contract the same file declared in its session info by strict equality: the file must not contradict itself. A mismatch log names the exact disagreeing field.

The endpoint must match the one in the session info byte for byte, and the frame count, event count, validated byte count, range digest and endpoint kind must match what the launch pinned. The worker then builds a `ConfirmedTimelineBufferV2` of exactly the expected frame count, appends every tick with its pre- and post-events, and seals it when the endpoint is a recorded game end. The temporary flat frame and event arrays are released before the prebuffer is published, so the process holds one copy of the game. Ownership passes to the runtime exactly once.

Cosmetic palettes are accepted only while frames or events are still arriving. Malformed or late ones are ignored: published palettes belong to the game thread and a late message cannot modify a published prebuffer.

Status payload (80 bytes): phase, paused, buffering, seeking, headless, terminal armed, failure flag and reason, next record, endpoint next record, next event sequence, buffered frames, speed, presentation serials, rolling digest, post-state hash, last command id, dropped commands, device call count, mismatch frame. `paused` is the live hold, not the latched intent.

Runtime phases on the wire: waiting for channel 1, waiting for start 2, bootstrapping 3, ready 4, playing 5, paused 6, buffering 7, seeking 8, terminal armed 9, awaiting terminal presentation 10, complete 11, failed 12. A hold with a step already queued is reported as playing for that slot, because the slot is about to run one frame.

Result payload (308 bytes): reason, presentation flags, endpoint kind, file and canonical game digests, validated source count and digest, runtime contract, records consumed, final rolling digest, post-tail state hash, recorded terminal, device call count, and the mismatch frame, region, expected and actual values. The decoder also re-encodes and compares, which keeps the large fixed payload honest.

Result reasons: `VerifiedCompleted` 1, `VerifiedAbnormalEnd` 2, `VerifiedUnsealedPrefix` 3, `UserExit` 4, `Unsupported` 5, `BrokerFailure` 6, `BootstrapMismatch` 7, `FramePreHashMismatch` 8, `FramePostHashMismatch` 9, `RollingDigestMismatch` 10, `TerminalMismatch` 11, `PresentationAckTimeout` 12, `DeviceIsolationViolation` 13, `InternalFailure` 14, `VerifiedBehaviourOnly` 15, `CompletedWithDivergence` 16. Values are append-only.

- Verified reasons are 1, 2, 3 and 15.
- "Played through" is any verified reason or `CompletedWithDivergence`. It answers whether the replay ran to its end and was watchable; "verified" answers the narrower question of whether it was a faithful reproduction.
- Trap: the encoder and decoder range checks must track the last reason. If a new reason is appended and the bound is not raised, the runtime queues a result the peer refuses to decode, the channel drops, and the caster reports "replay IPC channel closed" with no hint that a good result was on the wire.

Bye reasons: normal after result, user exit after result, failure after result, channel closed without result.

## Recording

### The recorder seam

GameHooks calls the recorder at owned dispatcher boundaries with facts it sampled there. The runtime supplies the private per-launch UUID and series identity; GameHooks is never asked to make one up.

- `startReplayRecorder` starts the channel for a non-replay launch with recording enabled. Returning false when recording is not configured is a normal outcome. A replay never records another replay.
- The recorder's source kind comes from the owning run mode, never from the file or the peer.
- `replayRecordStageFreshGameV2` is called once at the real match-launch barrier (scene 3 or direct boot). It stages a new per-game identity.
- `replayRecordConfirmedV2` is called for each confirmed (netplay) or committed (offline) frame, in source order.
- `replayRecordAbnormalEndV2` publishes a typed abnormal tail.
- `replayAbandonOpenGameV2` abandons whatever is open, including a launch nobody armed.
- `replayRecordPalette` records one slot's custom colours into the game being written.
- `replayRecordSetSourceLaneNamesV2` replaces the lane names (spectator only).

All of these are bounded copies. A false return means this recording generation is disabled or the fact was refused; the caller ignores it and continues the match unchanged.

### Session identity and contract

Built once at recorder start, where allocation and file I/O are legal:

- The simulation contract describes the executable the DLL is actually injected into. Its digest is the SHA-256 of that module, computed once per process. The caster computes the same digest over the resolved game executable, which is what turns "recorded against a different build" into a refusal. A failed hash leaves the digest zero, which makes the contract invalid and the recording refuse. A hardcoded build digest must never be substituted: it would stamp one edition's identity into another edition's replays and playback could never match them. The read is capped far above the real executable size so a wrong module cannot become an unbounded read.
- The file's 128-bit identity is derived from process, launch and clock entropy only. It never uses the session cookie or any secret: a replay file is not an authenticated artifact and must not carry one.
- Each game's UUID is derived from the series UUID and the game generation.
- Display names: a launch nickname that is not already canonical replay text (UTF-8, no control bytes) is recorded as unknown. An empty label is honest; a mojibake one is not.
- The rule for every field is to state only what the process can prove and leave the rest zero or empty, because the compatibility decision treats these values as identities.
- The FPU control words recorded are the contract the build simulates under, not a live register read.
- Online play is 1v1 all-human by construction, and the fighter-slot to logical-source route is the identity route, so the manifest states those. Lanes and slots 2..3 are encoded explicitly as inactive.
- Route label and title stay empty. The measured route window (median RTT of the selected route) is display-only and never enters a digest.
- Per-match facts (roster, palettes, selector proof, roster epoch, stage) are not session facts: no character is chosen when a session opens.

A fresh-game start is refused unless the capture has a nonzero layout generation, a valid launch source frame, a nonzero bootstrap fingerprint and nonzero FPU words, and both active roster slots name a selectable character with a valid palette index and a selector proof that verifies. Slots 2 and 3 must be inactive.

### Game epochs

`GameEpochTrackerV2` proves the ordering that defines one independently bootable game:

```
qualified launch barrier  ->  initial scene 2 / matchSub -1 entry
```

- `stageLaunchBarrier` records the launch descriptor. An exact duplicate is accepted. A conflicting second barrier, a non-monotonic game generation or an invalid descriptor is a fault.
- `observeBeforeFrame` is called in source-frame order with the lifecycle before each frame. When it sees scene 2 with matchSub -1 after the barrier it arms the epoch and hands out the descriptor.
- A short scene 3 tail before the scene owner commits the requested scene is legal and ignored. Any other scene means the staged launch no longer names an initial match and fails closed.
- A later round's 5 -> -1 -> 0 sequence has no launch barrier, so it cannot create a new game or split a file.
- The launch descriptor is captured before QOH assigns and loads the stage in the initial setup tick. The ordinary manifest validator rejects that staging form because it must never be written. The staged validator accepts exactly the unverified-zero stage (or an already complete verified stage) and validates every other field with the writer-grade validators.

Runtime handling around the tracker:

- The launch-barrier tick itself can become confirmed after staging. It precedes the tracker contract and belongs to no replay file, so records at or before the staged source frame are ignored.
- While a launch is pending, a second staging call succeeds only if it names the same launch source frame.
- Staging is refused while a previous game is still open. From the caller this looks the same as an invalid capture, so `replayRecordStateV2` exposes the coordinator state for diagnostics.
- A game can be staged with no record having armed it yet. That state survives an abnormal end of the coordinator. If it is left standing, the next record whose "before" is still the setup state arms the abandoned game and records character select under its roster, and every later game is refused staging for the rest of the process. A player leaving mid-match (F1) lands in exactly that window for the one frame QOH spends at matchSub -1. `replayAbandonOpenGameV2` therefore clears the staged launch first and then ends the coordinator's game; a discarded staged launch counts as a successful abandonment.
- Spectator recordings: the recorder's source lanes are built at start from the viewer's own nickname and a placeholder. The real player names arrive later from the source's session metadata and are applied by `replayRecordSetSourceLaneNamesV2`. This is refused once a game is staged or armed, because the names are copied into the manifest at staging time and a set whose games disagree about who played is worse than one filed under a placeholder.

### Recording coordinator

`ReplayRecordingCoordinatorV2` is pure and allocation-free. It consumes confirmed game facts and publishes one ordered fixed-copy stream per game:

```
Begin(start + frame 0), Tick*, End(optional final tick + terminal)
```

It never waits, opens a file, samples game memory or changes simulation state. The publisher owns IPC, threads and storage.

States: `Disabled`, `WaitingForFreshGame`, `WaitingForFrameZero`, `Recording`, `AwaitFirstWinScreenTick`, `Failed`.

- `armFreshGame` moves to `WaitingForFrameZero`.
- Stale frames from the preceding epoch may still drain after a launch barrier. They do not belong to the new game and are ignored.
- The setup tick (matchSub -1 -> 0) is hashed with the deterministic frontend profile, because no rollback layout may be initialised while matchSub is -1. Before the next tick the gameplay-entry barrier resolves that layout, so frame zero's pre-state uses the stronger gameplay/FPU/audio profile. These are different hash domains and are not compared byte for byte. Continuity is proven by exact source-frame adjacency plus full lifecycle equality; frame zero binds its own nonzero hash.
- The applied stage does not exist at the launch barrier. QOH applies it inside the setup tick. The coordinator accepts the temporary zero stage and binds the first verified applied-stage proof at frame zero, folding it into the immutable start before either digest is computed. After Begin, every source frame must repeat that exact stage proof.
- Frame zero may carry a real, non-neutral action.
- `ProvenGameFrameV2` is a runtime-only proof carrier. Its core is the canonical frame payload; the other members prove the frame still belongs to the armed start. The coordinator stamps the replay frame and digests itself.
- A completed game ends at the final matchSub 1 -> 2 transition; the coordinator then waits for the first win screen tick and publishes it together with the terminal.
- `requestAbnormalEnd` publishes a typed terminal with a close provenance (peer orderly, local orderly, process observed, recorder channel).
- Commit acks from the caster are tracked in a ledger of at most 8 pending games. An ack is applied, an exact duplicate, stale or a conflict.
- `reset` is a hard process-generation reset only. Rematches retire through End and `armFreshGame` without clearing the publisher or the commit ledger.
- `publishPalette` works only while a game is being written. Before frame zero there is no game for the chunk to belong to and after the end the file is sealed; in both cases the answer is "not recorded", never a fault. `replayRecordingActive` is true only in the `Recording` state, which is how the palette layer knows a new file started and records palettes per game.

When a frame is refused the runtime logs the source frame, state, fault, lifecycle transition and round flags once, plus the expected/observed lifecycle for a timeline validation failure or the round proof for an invalid round transition.

### Publisher queue (v2)

`ReplayPublisherQueueV2` is the fixed-copy ring between the game thread and the worker. Capacity is 2..8192, default 1024, allocated once in the constructor.

- Ordinary Begin and Tick records may never take the last slot. End alone may take it. An old game's terminal therefore cannot be overtaken or blocked by a rematch Begin.
- After an End takes the reserved slot, a later Begin may follow it, but a second End cannot use the reserved capacity until the consumer drains the first.
- A record from a stale generation is rejected without poisoning the current launch.
- `beginGeneration` is legal only at a quiescent point with producer and consumer both stopped.

### Legacy recorder queue and container stream

`ReplayRecorderQueue` is the session-wide ring of the legacy path. Capacity is clamped to 1..65536, default 1024.

- `publish` copies one fixed-size slot, stamps a monotonic sequence that starts at 1, and returns. It never allocates, locks, waits or calls the caster.
- When the ring is full it counts the drop, latches this generation disabled and returns false. The latch stays set even after the consumer drains. The worker emits a best-effort `RecorderOverflow` terminal and the file is never finalised as complete.
- A disabled generation still drains first. Records already published are real confirmed history; discarding them would make an overflow lose more than the records it refused. The terminal goes out only once the queue is empty.
- `publishFor(generation, ...)` rejects a stale producer without counting a drop and without disabling the new generation.
- `beginGeneration` clears the ring, sequence, counters and the disabled latch. Quiescent point only.
- Head and tail are wrapping 32-bit counters compared by unsigned difference.
- A session manifest owns strings, so the model can never travel through the ring. It is encoded once at recording start and only its bytes are published, in a fixed 768-byte carrier whose size is derived from the encoder's worst case and rounded up. A manifest that does not fit is refused, never truncated.
- Three message kinds reuse an existing member rather than growing the slot: SessionStart carries its deterministic start in `matchStart.start`, Terminal uses `sessionEnd`, Manifest carries the prefix plus pre-encoded bytes.

Order on the legacy wire, each exactly once per boundary:

```
manifest -> session start -> match start -> input blocks -> match end -> terminal
```

- The manifest is the first message of a generation; the caster's writer cannot open a file without it. `replayRecordManifest` is idempotent.
- The session start (RNG seeds, initial phase, bootstrap barrier, timer/life/rounds/AI configuration, lane names, first timeline frame, initial state hash and digest, all as they were before the first recorded frame) follows the manifest and precedes every frame. The recorder host refuses input blocks until it has one. It is idempotent, and it is refused if the manifest was never published.
- Match start and match end are rejected before the session start. Their field grammar is validated on the worker thread because the encoders allocate; an unencodable record disables recording, never the match.
- Input blocks must be contiguous; the worker flushes its batch on a break. Whatever is batched lands before a container record so the wire keeps queue order.
- Container records are not timeline records: only confirmed frames count as published.
- A new generation inherits nothing: no manifest, session start or match segmentation from the previous one.

## Playback (wire v3)

### Lifecycle

1. `startReplayRuntime` validates the launch and starts the worker. The speed vocabulary has one definition site (`kSpeedNormal` and the rung constants).
2. The worker receives and validates the whole game and publishes the prebuffer. Stage A of startup is not ready until then. The prebuffer wait has its own deadline (120 s), independent of the connect deadline. `replayChannelFailedV3` lets the startup thread fail immediately on a terminal source fault instead of waiting out the deadline.
3. On the next outer slot the runtime takes ownership of the prebuffer and builds a `ReplayPlaybackSessionV2`. Replay palettes are handed to the palette layer here, on the simulation thread: the old hold is cleared first, then the new palettes are held.
4. GameHooks boots the game to the recorded start and calls `replayCompleteBootstrapV2` with what it observed.
5. Each tick runs the transaction peek, beginFrame, native dispatch, commitFrame.
6. The final frame goes through the presentation fence, then the win screen epilogue (interactive only), then the result and Bye.

Headless verification runs with no wall-clock presentation cadence. Visible playback uses the DLL-owned replay pacing clock.

### The playback session

`ReplayPlaybackSessionV2` owns no hooks, devices, sockets, audio, timers or process lifetime. It takes a moved, fully validated timeline plus its endpoint and enforces the transaction around exactly one native tick at a time. The buffer must be exact-capacity, begun, fully populated, and either sealed with a recorded game end or unsealed with an unsealed-prefix endpoint. Construction moves storage and performs no frame-sized allocation.

Phases: `Bound`, `Ready`, `FrameInFlight`, `TerminalArmed`, `AwaitingFinalPresentation`, `ResultReady`, `Faulted`.

- `completeBootstrap` moves Bound to Ready.
- `peek` returns the current tick bundle without advancing. Only Ready exposes a tick.
- `beginFrame` validates the observation, then latches all four lanes and advances the cursor exactly once. Everything before the consume boundary is non-mutating; a failed structural validation never advances.
- `commitFrame` compares the post-state, lifecycle after and the native dispatcher result.
- `tickAt` reads the immutable source without moving the cursor. It is weaker than `peek`: it exposes file data, never permission to advance the proof. Takeover uses it.
- `restart` and `restoreCheckpoint` are accepted only between ticks. After a restart the native state must be restored and `completeBootstrap` must succeed again. A session checkpoint holds only the proof cursor and divergence bookkeeping; it is valid only for the same unmoved session, and the caller must restore the matching native state first. Recorded proofs stay immutable.
- The first terminal result is immutable. A later callback cannot turn a verified completion into a fault or hide the original failure.

### Verification mode

The mode is a property of the recording, fixed before any proof runs. No caller can ask for a weaker proof.

- `ByteExact`: a first game (generation 1) under the current state schema. Per-frame state hashes are compared.
- `BehaviourVerified`: a rematch (generation above 1), or a file whose state-schema id the caster recognised as superseded. A rematch began on top of the previous game's memory, which a fresh boot cannot reproduce byte for byte. A superseded schema hashed a different set of bytes. In both cases the state-hash comparison is dropped and everything else is still enforced: the input stream, the lifecycle tuple, the dispatcher result, the rolling digest chain, event ordering, the frame count and the recorded terminal.

The superseded-schema decision is carried in from the caster, because the schema id lives in the recording's identity envelope, which the caster parses and the runtime does not. It can only demote from ByteExact, never claim a stronger proof. The caster derives the mode from the same file independently, so the two cannot disagree. Before a session exists, `replayVerificationModeV2` answers ByteExact.

The log distinguishes the two causes of behaviour-verified playback. Generation 1 means a superseded schema, not a rematch.

### Per-frame proofs and divergence

A state divergence is reported, not enforced. Playback runs to the end and the result says where it first went its own way.

Not fatal (recorded as a divergence, playback continues):

- the bootstrap fingerprint and frame-zero pre-state against the freshly booted process;
- each frame's pre-state hash;
- each frame's post-state hash, lifecycle after and dispatcher result.

Only the first divergence is kept (frame, region, expected, actual). Everything after it is downstream of a simulation that already diverged. A run that reached the end with a divergence reports `CompletedWithDivergence`: watchable, never claimable as a faithful reproduction, and never a failure to play.

Still fatal (the session faults and stops):

- frame numbering and frame count;
- the active lane mask;
- an unsupported input domain, an invalid prebuffer or endpoint, a runtime contract mismatch;
- a device boundary call;
- an invalid state transition, a missing presentation serial, a broker failure.

The reasoning: the lane mask and frame numbering are the recorded input stream and its ordering, which is the one thing a replay is. Diverging state can still be watched; feeding the game different inputs than were recorded cannot.

Mode details:

- The recorded bootstrap fingerprint is a hash of the freshly booted process image, so in behaviour-verified mode it is not compared at all. Enforcing it there would refuse every rematch recording at frame zero.
- The recording's own agreement is checked in both modes: the declared frame-zero pre-state must equal the one frame zero recorded. (The timeline validator already refuses such a file; the session keeps the check as redundancy.)
- A behaviour-verified run that completes reports `VerifiedBehaviourOnly` instead of the byte-exact family. The rest of the result payload is unchanged.
- Runtime contract comparison is membership on the state-hash algorithm and equality on everything else.

### Device isolation

Every physical-input entry point in the managed roles calls `replayNoteDeviceCall` on its suppression path while a replay is active. Under wire v3 the first call fails the run closed with `DeviceIsolationViolation`. The count must be zero for a whole session; the release test connects, disconnects and remaps controllers during playback and asserts that.

An explicit takeover may lazily create one separate local P1-profile worker. Its actions feed only the disposable branch, never the timeline or the verified cursor.

### Terminal presentation fence

The final frame must actually be shown before the run is declared verified.

- For the interactive final tick the caller reserves a nonzero presentation serial before entering the native dispatcher, so the session is `TerminalArmed` before the game can publish the frame.
- After the final commit the session is `AwaitingFinalPresentation` until `acknowledgeFinalPresentation` arrives with the right serial.
- The wait is budgeted at 300 outer slots. Expiry finishes the run with `PresentationAckTimeout`, which is not a verified reason.
- These slots are cheap (about 1 ms each). That is why only slow-motion slots are charged a full presentation period: pacing the terminal wait would stretch its budget from about 0.3 s to about 5 s and turn earned proofs into timeouts.

### Win screen and result delivery

- `replayCompletedGame` is true when the result carries a recorded `Completed` terminal and its reason is `VerifiedCompleted`, `VerifiedBehaviourOnly` or `CompletedWithDivergence`.
- For an interactive completed game the result is held back while the native win screen epilogue runs (`replayWinScreenPendingV3`, `replayCompleteWinScreenV3`).
- `replayWinScreenAction` decides each epilogue tick: fail unless scene is 2 and the formation row is 1 or 2; hold when matchSub is 5, or when matchSub is 2 with the result counter at 61 or more and the banner settled; advance while matchSub is 2 and fewer than 600 ticks have run; otherwise fail.
- If the epilogue fails, the outgoing result reason becomes `InternalFailure` and the Bye is `FailureAfterResult`, so the Bye closes the failure that was actually transmitted.
- With the hold-final flag, a completed interactive game holds its final picture for 1000 ms before the result is queued.
- The result carries the display flags the viewer ended with.
- Exit: the caster's Exit command is acked; once the result is queued and acknowledged, the runtime queues a Bye and asks the game to close 100 ms later, which gives the worker a bounded chance to flush the ack and the Bye.
- Custom hitbox presentation is allowed only in scene 2 with matchSub 0.

### Folder and playlist playback

The caster can play several games in one process.

- After a completed game's result is queued, the broker may send `PlaybackNextGame` (switch id, next game identity, frame and event counts, validated source digest, endpoint kind, superseded-schema flag, presentation flags, runtime contract).
- The runtime accepts it only at the completed-result boundary: result queued, no Bye queued, no win screen failure, no next game already pending. Anything else halts and exits.
- `replayBeginNextGameV3` retires the old file at the native scene boundary. It queues `PlaybackNextGameAck`, bumps the presentation generation, resets the playback session with auto-start, clears cursors, latches and counters, and starts a new input-display generation.
- Both the request and the ack carry the old game's envelope. The ack is a FIFO marker in the outbound ring: entries before it keep the old binding, entries after it use the new one. The worker adopts the new pinned expectations only after the ack is written, then returns to waiting for session info.
- Presentation generations fence hotkeys across the switch: a key held across the boundary cannot reach the new game.

## Viewer transport

### Where commands come from

Viewer controls are local presentation controls. They never come from the input runtime, are never mapped to a QOH action, and never enter the canonical timeline or the state hash.

Two producers exist:

- The ddraw wrapper's keys. The producer cannot live in the DLL: every physical input read during playback counts as a device call and fails the run, and hotkey edge detection is forbidden during a replay simulation. The one legal reader in the process is the wrapper's render-side message pump. The DLL registers a provider with the wrapper (`EFZDX9_RegisterReplayTransportProvider`, ordinal 17), the same way training (ordinal 15) and the input display (ordinal 16) do.
- The caster's wire commands (`PlaybackCommand`).

Flow for the local path:

```
game thread    replayPlanOuterSlot -> register provider with ddraw.dll
render thread  wrapper key edge -> submit callback -> bounded SPSC ring
game thread    drain at the slot boundary -> transport fields -> tick arithmetic
```

- `replaySubmitPresentationCommand` runs on the render thread. It never blocks, allocates or touches the session. The ring holds 64 commands. A false return (stale generation, unknown command, full ring) means nothing happened; the wrapper must not retry against a locally synthesised state.
- Each command carries the presentation generation. `startPlayback`, `stopReplayRuntime` and a next-game switch bump it.
- The local path generates no wire traffic. It has no command id allocator (the broker owns that), and every wire command must be matched by an ack the broker drains.
- Registration is retried every 500 ms because `ddraw.dll` may not be loaded when a replay arms. After it succeeds it is one bool test per slot. A wrapper that predates the export never registers and playback is unaffected. The registration export returns nothing, so the struct size is logged with the version to make a mismatched pair identifiable from the log.
- A NULL provider pair is a clean de-registration.

Both producers reach the same fields through the same gates. Two producers that disagreed about when a hold is legal would give two answers to "may the viewer stop here".

Wire command kinds: `Pause` 1, `Resume` 2, `Step` 3, `SpeedSet` 4, `Restart` 5, `SeekFrame` 6, `SeekRound` 7, `Exit` 8. Kinds 1..4 are the viewer transport. A new producer must reuse those four numbers and never append a second pause, step or speed kind: two encodings would let two producers disagree about what was pressed and would hand an older DLL a legal-looking frame it must reject. `isPresentationOnlyPlaybackCommandKind` names kinds 1..4 so a control surface can gate on it.

Ack results: `Applied`, `Queued`, `RejectedPhase`, `RejectedArgument`, `StaleCommand`, `InternalFailure`. A command id at or below the last seen id is stale. For a speed command the argument is checked before the phase, so an unsupported rung is always `RejectedArgument`.

Local commands add `TogglePause`, `SpeedStepSlower`, `SpeedStepFaster`, `StepBack`, `ToggleCollisionDisplay` and the takeover commands. Toggle and relative speed have no wire twin on purpose: a relative control needs the current value, and only the game side holds it. A wrapper that computed the next rung from polled status would lose a rung whenever two presses landed inside one refresh.

### The transport invariant

Pause, frame-step and speed write four fields: paused, pending steps, speed rung and speed credit. Those fields are read for pacing in exactly one place, the tick-count arithmetic in `replayPlanOuterSlot`. They decide how many times the outer slot runs the peek/begin/commit transaction and nothing else. They are never read inside the transaction.

- A paused slot runs the transaction zero times. No frame is skipped, substituted or re-run, so no comparison is skipped.
- A frame-step runs exactly one transaction, the same one a playing frame runs. There is no separate step path.
- A speed change changes only the count.
- Once the session has a result the arithmetic is unreachable, so the transport cannot resurrect a concluded run.

The session owns no transport state. A test drives one recording straight through and an identical one through a hostile pacing script and requires the rolling digest at every record and the encoded result payload to be byte-identical.

### When a hold is legal

Only the session can answer, because the answer comes from its phase. A hold is legal only at a slot boundary in `Ready` with no result:

- `Bound`: the bootstrap proof is not made yet; a hold would only stall it.
- `FrameInFlight`: a slot never ends here.
- `TerminalArmed`, `AwaitingFinalPresentation`: the wait for the final frame is budgeted and its expiry is `PresentationAckTimeout`. A viewer holding there would burn a proof already earned.
- `ResultReady`, `Faulted`: nothing left to pace.

The runtime adds: not during takeover and not during navigation. Callers fail the command closed (drop and count it locally, `RejectedPhase` on the wire). They never hold anyway.

`replayPlanOuterSlot` returns for the terminal phases before it reaches the transport arithmetic, so a latched pause is inert there. The flag is not cleared: clearing it would silently resume a frame still in flight. This ordering and the `transportMayHold` gate must stay agreed.

"Holding right now" and "asked to hold once" are different facts. Status reports the live hold. A pause latched in Ready stops being a hold the moment the final frame is dispatched.

### Command semantics

- Pause: applied only when a hold is legal.
- Resume: legal whenever the session is still running, outside takeover and navigation. It is deliberately not gated on "may hold": refusing a release is the one failure that could strand a paused viewer. Resume drops queued steps so they do not fire as a burst of hidden frames.
- Step: defines the paused state. Pressing it while playing pauses and advances one frame, so there is no "pause first" requirement. Presses queue and saturate; each slot consumes exactly one, so one press is one visible, fully verified frame. Auto-repeat on a held key queues presses. Step needs a completed bootstrap. On the wire it is acked `Queued`.
- Speed: the ladder is closed: 250, 500, 1000, 2000, 4000, 8000 permille. An unsupported value is dropped, counted and logged, never clamped or repaired, because a control that repaired a speed nobody asked for would report a speed nobody asked for. The ladder length is derived from the array. Relative steps saturate at both ends and never wrap.
- A speed change never clears the pause. An implicit resume would advance the verified frame path from a keypress that only asked about presentation. The rung is stored and takes effect on the next resume.
- A speed change starts a fresh fractional cycle and primes the credit.
- Exit: requests a user exit on the session.
- Collision display toggle: flips a local cosmetic flag for the DLL's own render-phase hitbox overlay. It is valid while paused and during takeover and never touches the simulation. GameHooks is the only writer of the native display byte.

### Slot arithmetic

`replayTransportTicksForSlotV3(paused, pendingSteps, speed, credit, remaining)` is the whole of the transport's effect on pacing, as a pure function.

- Paused: zero ticks unless a step is queued and a recorded frame remains; then exactly one step is consumed and one tick runs.
- Not paused: `credit += speed; ticks = credit / 1000; credit %= 1000`, clamped to the frames remaining.
- `paused` is passed by value. Spending a step can never resume the session.
- `remaining` gates the consumption of a step, not just the result. The headroom is computed before the arithmetic. If it were clamped afterwards, a step pressed at the endpoint would be consumed by a slot that ran nothing: the viewer pressed step, the pending count went down and no frame happened. At the endpoint the press stays queued.
- The fractional remainder is carried, so 0.25x is exactly one tick every four slots and never drifts. Over N slots the count is `N * speed / 1000` to within the one slot held as credit, for any rung, including one that does not divide 1000.
- A zero rung cannot occur (the ladder is validated); it is treated as 1x rather than a freeze or a division by zero.
- Initial credit for a rung below 1x is `1000 - speed`, so the first slot after the change ticks and the rate change is visible at once. At 1x and above the credit starts at zero.
- Above 1x a slot runs N identical transactions: N-1 hidden and one presented.

Slow motion needs wall time as well as arithmetic. The 60 Hz gate is charged per presented frame, so a skipped slot has no wall-clock cost by itself. The plan marks a zero-tick slot caused by a slow rung with `slowMotionHold`, and the driver spends one full presentation period on it. Every other zero-tick slot (viewer pause, bootstrap, buffering, terminal presentation) stays on the cheap ~1 ms hold, because those budgets are slot-counted. A paused slot must not set `slowMotionHold`, or unpausing would feel laggy. The takeover countdown is the one other hold that spends a full period (`takeoverCountdownHold`).

### Navigation and seek

`ReplayNavigation` tracks a target record for restart, step back and seek-to-frame.

- A request is accepted only when the bootstrap is complete, a hold is legal, playback is not headless, and the target is before the endpoint. It pauses, clears queued steps and re-primes the speed credit.
- The request sets `restorePending`. GameHooks sees `replayRewindRequested`, restores native state (from a seek cache snapshot or by re-running the bootstrap) and calls `replayCompleteRewind`. With a session checkpoint the session cursor is restored; without one the session restarts and the bootstrap proof is made again. A failed restore reports a broker failure.
- A rewind clears the input latch, the observed post-state and the terminal presentation state, and starts a new input-display generation.
- While navigation is active each slot runs up to 16 ticks toward the target. The slot that reaches the target presents it; the per-slot budget includes that visible tick. When the cursor passes the target, navigation ends and the session is left paused.
- Step back targets `nextRecord - 2` (or 0), so the frame before the one on screen becomes visible.
- Without auto-start (and outside headless), a new session begins with navigation active at target 0, which shows the first frame and leaves the replay paused.
- Local `SeekMatch`, `SeekRound`, `NextMatch` and `PreviousMatch` and wire `SeekRound` are refused. Moving only the replay cursor without rebuilding native state would corrupt the run, so an unsupported request is an honest dropped command or `RejectedPhase`.
- Status reports `seeking` while navigation is active.

### Seek cache

`ReplaySeekCache` holds in-process snapshots keyed by record cursor. Raw native pointers never enter a replay file.

- Default budget 256 MiB. Initial stride 16 records.
- A snapshot is wanted at a nonzero cursor that is a multiple of the stride and beyond the newest entry.
- When the budget would be exceeded, the stride doubles and entries off the new stride are dropped. The cache thins uniformly instead of evicting the beginning of a long replay.
- `find(target)` returns the newest entry at or before the target. `discardAfter` drops entries past a cursor.

### Takeover

Takeover lets the viewer take control of P1 or P2 from the current replay frame. It freezes the verified session and drives an ephemeral native branch. Branch input and savestate never enter beginFrame/commitFrame or the broker wire.

`ReplayTakeoverController` is a pure state machine that owns only the input branch store. The replay, the native snapshot, devices and the renderer stay outside it.

- Storage for the whole branch is allocated when the prebuffer is installed: endpoint frames plus 300000 continuation frames, capped at the timeline limit. Nothing grows afterwards. If allocation fails, takeover is unavailable for that game. Takeover is never available headless.
- Phases: `Inactive`, `Countdown`, `Active`, `RestorePending`, `Faulted`.
- Begin is accepted only when the session is live, bootstrap is complete, a hold is legal, no navigation is active, and the cursor is at record 2 or later and before the endpoint. It resets pause, queued steps and speed to 1x.
- The countdown is 40 counts, one per presented outer slot, each costing one normal presentation period. GameHooks captures the native branch-point snapshot during the countdown (`replayTakeoverNeedsSnapshot`, `replayTakeoverCompleteSnapshot`). If the snapshot fails, takeover is refused and disabled. The transport status is published before the countdown hold returns so the render thread sees the count that belongs to the frame it is about to present.
- Input delay is 0..9 frames. `capture` stores the local sample for the selected lane at current + delay and fills any skipped frames with the newest sample.
- `resolve` builds each branch frame from the recorded tick (while one exists) with the captured lane value overlaid. Past the recorded endpoint there is no recorded tick: the lane mask falls back to the last recorded frame's mask and the source frame counts on from the branch point.
- A takeover tick belongs to the branch and never enters the verified peek/begin/commit transaction.
- Retry, switch side and exit all go through `RestorePending`: GameHooks restores the branch-point snapshot and reports back. Retry and switch restart the countdown; exit returns to inactive replay. A failed restore faults the controller.
- Before the snapshot exists, a switch cannot request a restore; the first queued lane wins and later edges are rejected. An exit before the snapshot exists needs no restore; it resets the controller and keeps the configured delay.
- Branch input history is as disposable as the branch: each completed restore starts a new input-display generation.
- Faults: storage unavailable, capacity exceeded, invalid input, restore failed, simulation failed.

### Status for the wrapper

The wrapper never mirrors transport state. A wrapper-side copy of "am I paused" would drift the first time a submit was dropped by a full ring.

- The runtime publishes a pointer-free POD of u32 words (`ReplayTransportStatusV2`) once per outer slot, including held slots, through a two-buffer seqlock. An overlay can therefore show "Paused" rather than a frozen readout that could mean a hung runtime.
- The render thread reads it and must never dereference anything the game thread owns: the session is destroyed at stop while that thread may be mid-poll.
- A reader gets a complete old or a complete new snapshot, and may fail rather than block. On failure the wrapper keeps its previous view.
- The never-published initial state fails validation on purpose, so the wrapper draws nothing and accepts no key until a real slot has published.
- The struct version and size are stamped by the publisher, never by the caller. The generation is passed back verbatim on submit.
- Fields include: holding now, whether a hold or step would be accepted now, the speed rung, the runtime phase, pending steps, and the takeover phase, lane, delay, countdown and fault.
- The two wrapper callbacks touch only the seqlock and the command ring.
- Display flags (show inputs, show transport, show hitboxes) are applied to the wrapper once via `EFZDX9_SetReplayDisplayFlags` and read back via `EFZDX9_QueryReplayDisplayFlags`.

Status to the caster is throttled to one message per 250 ms. A transport change bypasses the throttle. The cadence keeps running while the viewer holds: it is the caster's liveness signal, and a paused replay must be distinguishable from a runtime that stopped answering.

### Input display during playback

Playback is the input-display overlay's second producer.

- One folding helper (`publishInputDisplayLatch`) has two call sites: the wire-v3 latch in `replayBeginFrameV2` and the legacy latch in `replayNextFrame`. It is also used for takeover branch frames.
- It is called only when a frame's lanes have just been latched and accepted. It is never called from commit, which clears the latch; that would emit a neutral entry on every frame. A rejected beginFrame publishes nothing.
- It has no effect on verification. It calls nothing on the session, source or codec; it reads already-latched fields and writes the input-display seqlock. It does not go through `replayInjectedAction`, because that increments a read counter the release tests check. It touches no device and no clock, cannot fail the frame, and allocates, locks and logs nothing.
- Masks are converted from the compact form to the native logical domain (directions in bits 16..19) with the same codec the input hook uses. Reinterpreting a compact word as logical would draw every direction as a button.
- No lane is marked as driven: nobody drives a recording. An inactive lane is left out, so the display and the simulation agree about which lanes exist.
- The step serial is the runtime's latch tick, a process-lifetime counter that never rewinds. The composer refuses a repeated serial inside one timeline, so a re-entered latch cannot double-count a hold. A separate generation number, bumped per session, tells the overlay to discard the previous file's history.
- The overlay registration belongs to the process, not to a session, and is independent of the transport registration: they are two separately versioned ABIs, and a partly updated install can have one export without the other. Registration is attempted for both playback generations.

### Stop order

`stopReplayRuntime` runs in this order, and the render thread is the reason:

1. Publish the inactive transport snapshot.
2. De-register the transport provider.
3. Destroy the session and wipe every ephemeral snapshot.
4. Publish an idle input-display frame, then release the overlay provider.
5. Bump the presentation generation.

A submit that slips in between is refused by the cleared active flag and by the bumped generation.

## Legacy streaming playback

This path serves the wire-v2 fixtures. Its building blocks are also the shared model that spectator playback is designed to sit on.

### Confirmed timeline buffer

`ConfirmedTimelineBuffer` is a bounded, ordered, gap-free frame ring with absolute frame numbers and three cursors:

```
[ retentionFloor .. consumeCursor )   consumed, kept for rewind
[ consumeCursor  .. nextFrame     )   buffered, not yet simulated
```

- The whole ring is allocated in the constructor. Events have their own preallocated ceiling.
- `reset(start)` arms the buffer at the descriptor's first frame and initial digest. An impossible lane or slot shape is latched so every later append fails.
- `append` rejects a gap, a conflicting duplicate, an overflow, an action outside `0x0F0F`, a lane outside the start mask, a nonzero action on an inactive lane and a digest break. A byte-identical duplicate of a retained record succeeds and changes nothing, because producers legitimately resend. A duplicate of a trimmed record can no longer be proven consistent and is refused.
- A producer that outruns the retention floor gets `Overflow`, never a silent overwrite.
- Events share the digest chain with frames and must be appended in canonical order. An event may not be dated past the frame frontier.
- `consume` checks the record's pre-state proof and is the only way the cursor advances, so an unverified frame is never counted as played. A mismatch halts before consuming.
- `recordPostState` compares the observed post-state with the record's when the record carries a nonzero one. Zero means unknown (the spectator wire carries only pre-state proofs).
- `verifyTerminal` requires a terminal, every declared record appended and consumed, an equal final digest, and the observed post-state after the last record equal to the terminal's. With zero records the terminal must prove the start's initial state hash. A missing terminal is not a clean completion.
- `trimConsumedBelow` never drops an unconsumed record and never moves the floor back. `rewindConsumeTo` works only inside the retained window, and clears every proof observed after the new cursor so a terminal can only be proven by re-simulating the tail.
- Each rejection yields a `ParseStatus` and a more exact `TimelineFault`.
- `makeFrameFromConfirmedPair` converts a spectator record into this model without linking the spectator library: lanes 0..1 active, post-state hash zero, out-of-domain bits carried verbatim so `append` rejects them. The rolling digest must be this timeline's digest (`sealFrameDigest`), never a copied spectator wire digest.

### Timeline source

`ReplayTimelineSource` runs on the game thread and drains the worker's rings into the buffer. It owns no socket, knows no filename or game address, polls no device and decides no pacing.

- Defaults: retained window 8192 frames, 4 snapshot slots of 1 MiB, snapshot interval 600 frames (about 10 s), 256 frames and 64 events per pump.
- The streamed session must match the manifest digest from the launch config. The worker already refuses a mismatch; the source checks again. A zero expected digest disables the check and is legal only in tests.
- A frame the window cannot accept yet is held, never dropped, and retried after the consumer trims.
- An event dated past the frame frontier arrived on its own ring before its records. That is back-pressure, not corruption.
- The terminal travels on the control ring and can arrive before its records. Sealing early would reject records still in flight, so it is held until the append frontier reaches the declared end.
- The buffer object outlives `stop()`, because the playback controller holds a reference to it.
- First fault wins.
- Simulation hooks (capture snapshot, restore snapshot, state hash) are optional. Without them playback still verifies by chaining observed post-states and a seek falls back to the nearest match start.

Ephemeral snapshots: captured at the interval and at markers, from confirmed pre-frame boundaries only. They exist only to speed up a seek in this process. They are wiped before release at stop. There is no serialisation path: no encoder and no accessor that yields snapshot bytes. A state that does not fit a slot disables that capture only. A free slot is preferred, else the oldest is evicted. A slot already holding this frame is never overwritten.

Seek positioning (`positionFor`): best snapshot, else nearest registered match start, else session bootstrap. An in-window rewind is preferred because the retained records are already verified. Outside the window the source asks the caster to restream from the checkpoint frame. Without a restored snapshot the host must re-run the bootstrap first. The runtime keeps 4096 consumed frames behind the cursor for this.

### Playback controller

`PlaybackController` is the shared scheduler. Each call returns a bounded plan for one visible slot: hidden ticks, whether to present, and whether to hold.

| Speed | Plan |
| --- | --- |
| 1x | one tick, one presentation |
| 2x, 4x, 8x | 1, 3 or 7 hidden ticks plus one presented tick |
| 0.5x | alternate advance and hold |
| 0.25x | one advance, three holds |
| pause | hold |
| step | advance exactly once |
| seek | bounded hidden ticks, no presentation |

- A hold repeats the previous picture and runs zero native ticks.
- Pacing is one integer credit in microsecond-permille units: `credit += clamp(elapsed) * speed; owed = credit / (tick * 1000)`. Scaled units make 0.25x and 0.5x exact.
- The credit is primed to threshold minus one on reset, so the first slot after a reset owns its tick and 1x stays self-sustaining.
- `owed` is capped by the per-slot budget and by the records that exist. Capped ticks are discarded, not carried: playback runs slower than asked rather than skipping, reordering or dropping frames.
- Tuning defaults: nominal tick 16501 us, slot budget 12000 us, at most 16 ticks per slot, elapsed clamp 66004 us (four slots), initial tick cost 1200 us, command queue 32, pending steps 8. One tick is always affordable. The measured tick cost is smoothed.
- The deadline resets after pause, seek and speed change, so a stall is never repaid as a burst.
- A step implies paused; otherwise it would race the credit accumulator into a double tick. A step does not resume.
- Speeds are a closed set; an unsupported value is refused.
- The command queue is bounded and nonblocking.
- Match markers must be added in order; duplicates and out-of-order markers are refused.
- Seek handshake: the controller produces a request, the host repositions and reports where the simulation stands, the controller rewinds the consume cursor and drives the hidden verified advance. While the request is unfulfilled the last frame is held. The slot that reaches the target presents the arrival frame rather than ticking again. A target below the retention floor fails closed.
- An underrun buffers. An unsealed empty timeline is buffering, not complete.

### Legacy frame execution and halts

`replayNextFrame` drains the rings (memory only), then checks in order: the expected frame, the active-lane shape, the pre-state proof; then latches for the whole tick. On an underrun it returns false and the caller holds the frame: never predict, never poll hardware. `replayCommitFrame` records the post-state, takes a snapshot when due (the state then standing is the pre-frame boundary of the next record, the only legal snapshot point), trims retention, and verifies the terminal once the whole timeline is drained.

An absolute-frame seek is owned by the runtime: reposition, then hidden hash-verified batches of 16 ticks with a return to the message pump between batches. After a snapshot restore the chained post-state is no longer the next record's pre-state and is dropped.

A halt diagnostic is pointer-free and allocation-free. It carries file, session and match ids, the replay frame, expected and actual state hash and digest, phase, match substate, input masks, the caller's nearest named-region text (truncated, never a pointer), and the compatibility and content identities.

## Checkpoints

Three different things are called a checkpoint.

- Session checkpoint (`ReplayPlaybackSessionV2::Checkpoint`): the proof cursor and divergence bookkeeping for one live session. Used by rewind.
- In-process snapshots (seek cache, timeline source pool, takeover branch point): native state held in memory for this process only. They never leave memory.
- Portable checkpoint (`ReplayCheckpoint`): a pointer-free serialised seek state.

The rollback and training savestate is an in-process mechanism that may hold absolute pointers, heap-layout assumptions and process-owned resources. Raw process state stays in-process: no such buffer may be copied into a `.q99r`.

The portable codec enforces this structurally. Its whole input is a list of opaque `{regionId, byteLength, bytes}` triples plus fixed scalars. No API accepts a pointer, address, handle, callback or path, so it cannot encode heap pointers, DirectDraw/DirectSound/MCI/SDL/WinMM objects, windows, threads, sockets, files, device snapshots, clocks or raw savestate bytes.

- Regions are named by catalog id and length, never by address. Id 0 is reserved and rejected. Id 1 is the deterministic extension state. Ids must be strictly ascending.
- `regionCatalogDigest` binds the checkpoint to the state-region catalog it was captured under.
- Cross-region identity is carried by relocation records (region, offset, owner kind, index). A relocation must land inside a region the checkpoint carries.
- Framing: magic `Q9CP`, schema version 1, 200-byte little-endian header with CRC32C, then regions with a 20-byte header each and payload split into 65536-byte chunks, each with its own CRC32C; then 24-byte relocations with a block CRC; then a SHA-256 over everything before it. The 128-byte contract is written field by field, never as a struct image.
- Limits: 64 regions, 8 MiB per region, 4096 relocations, plus a total decoded ceiling. Every count and length is checked before any allocation.
- The encoder appends and truncates back to the original size on failure. The decoder leaves its output untouched unless the whole blob validates.
- An unknown schema version is unsupported, never best-effort. A nonzero reserved field, a chunk count that does not match the framing rule, a decoded total that does not match the regions, and trailing bytes are all refused.
- The whole-blob digest is checked last, so a local corruption reports the exact chunk or header CRC that failed.

## Native facts

## Source-text test anchors

`src/tests/production/test_production_training.cpp` reads `ReplayRuntime.cpp`, `ReplayRuntime.h` and `ReplayIpcWorker.cpp` as text and slices them between anchors. Things to keep stable:

- The `} // namespace` line that closes the anonymous namespace right after `publishInputDisplayLatch` is the end anchor of a slice that proves the helper is log-free. `tryRegisterInputDisplayProvider` logs and is therefore defined above the helper.
- Function signatures used as slice starts, such as `void stopReplayRuntime() {`, `ReplayTickPlan replayPlanOuterSlot() {`, `bool installPlaybackPrebufferV3(`, `void applyPlaybackSpeedV3(`, `void resetPlaybackSessionV3(`, `bool requestNavigationV3(`, `bool startPlayback(`, `bool replayBeginNextGameV3(`, `bool replayRecordSetSourceLaneNamesV2(`.
- Statements the test counts or orders, such as `plan.slowMotionHold = !s.pausedV3;` (exactly once), `publishIdle()` before `inputDisplayReleaseOverlay()`, and `paletteClearReplayHold` before `paletteHoldFromReplay`.

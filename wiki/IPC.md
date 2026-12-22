# IPC

This page covers `src/ipc`: the configuration block the caster hands to the injected DLL, the launch handshake around it, and the rule for changing it.

## What it is

`IpcConfig` is one packed struct. The caster (`qoh99caster.exe`) writes it to the injected `qoh99_netplay.dll` over a named pipe right after injection. It tells the DLL which mode to run, who the peer is, which sockets it owns, the compiled input configuration, and every identity the DLL must check before the game runs.

- [IpcConfig.h](../src/ipc/IpcConfig.h): the struct, its constants, the validators and the channel names.
- [BuildContract.h](../src/ipc/BuildContract.h): the build-contract marker and the static assertions that pin it.

The block is caster-to-DLL configuration. It is a one-shot, exact-size transfer: the DLL reads exactly `sizeof(IpcConfig)` bytes and checks `magic` and `version`. There is no negotiation and no partial read.

## Launch handshake

1. The caster creates the game process suspended and injects the DLL.
2. The caster creates the server end of the pipe `\\.\pipe\qoh99np_<gamePid>` before it resumes the game. The DLL's init thread connects and reads the block.
3. The DLL validates the block and installs its hooks. It then sets the ready event `Local\qoh99np_ready_<gamePid>`. This is stage A, HookReady. The caster keeps the game suspended until it is set. Stage A never claims SDL or device readiness.
4. If validation or hook installation fails, the DLL sets `Local\qoh99np_failed_<gamePid>` instead. The caster then reports the failure at once; it does not wait for a timeout.
5. The caster closes the launch pipe and resumes the game.
6. On the game's main thread, the guarded native input-init hook runs the managed input bootstrap: the window handle side effect, neutral native globals, the required workers started and pending-neutral snapshots published. It then sets `Local\qoh99np_inputready_<gamePid>` (stage B, InputRuntimeReady) or `Local\qoh99np_inputfailed_<gamePid>`.

A finite replay of maximum size is copied and validated before the suspended game may resume. The DLL worker and the stage A wait share one deadline, `kReplayPrebufferDeadlineMs` (120 s). The launcher adds a small margin for reporting and teardown.

### Sockets

UDP sockets are passed as `WSAPROTOCOL_INFOW` (from `WSADuplicateSocketW`), so a bound and hole-punched socket survives the move into the game process. `hasSocket` and `hasSpectatorSocket` say which of the two blocks is valid. The authoritative host gets a second, dedicated spectator socket. Spectator traffic never shares the player socket.

### Other channels

The launch pipe is not reused after the handover. Longer-lived channels have their own pipes:

| Pipe | Purpose |
|---|---|
| `qoh99np_replay_<pid>_<generation>` | replay playback broker |
| `qoh99np_record_<pid>_<generation>` | replay recorder |
| `qoh99np_spectator_<pid>` | spectator sidecar: the game publishes confirmed records and set events; the caster owns the socket, spool, admission, fan-out and terminal drain |
| `qoh99np_spectator_clientpub_<pid>_<generation>` | client-private spectator publisher; separate from the host sidecar channel |

## Versions and identities

Four values pin the caster and the DLL to each other.

| Value | Current | Meaning |
|---|---|---|
| `kIpcMagic` | `'QIBC'` | marks the block |
| `kIpcVersion` | 26 | layout version of `IpcConfig` |
| `sizeof(IpcConfig)` | 14964 | asserted in `BuildContract.h` |
| `kRuntimeCompatibilityId` | a 64-bit token | runtime, wire and savestate compatibility generation |

`kRuntimeCompatibilityId` rejects peers and spectators built with a different protocol or canonical state layout. The launcher enforces the exact game executable hash separately. Bump the token whenever deterministic state membership or runtime hook semantics change. Older launchers, peers and spectators must fail before simulation starts.

Peer-local presentation settings (HUD hiding, volume) are deliberately not part of the compatibility token. A HUD preference must not force both peers to match.

### Build-contract marker

`kBuildContractMarker` is a literal string compiled into the DLL. It names the IPC version, the struct size, the compatibility id, the control protocol version and a list of feature tags. The launcher scans the DLL file on disk for this marker before it creates the game process. A new DLL beside an old caster, or the reverse, therefore fails immediately instead of timing out after injection.

`BuildContract.h` asserts that the marker's numbers match the real constants: IPC version, struct size, compatibility id, control protocol version, relay spectator version, player wire version, spectator protocol and ready-metadata versions, replay container versions and the replay playback IPC schema. It also asserts that the IPC spectator-route constants equal the control protocol's route values. Changing any of them without editing the marker is a build error.

## Run modes

| `mode` | Meaning |
|---|---|
| `MODE_OFF` | no netplay runtime |
| `MODE_OBSERVE` | general offline run: local versus, free play, and training when `trainingEnabled` is set |
| `MODE_SELFTEST` | self-test |
| `MODE_NETPLAY` | player in a network match |
| `MODE_SPECTATOR` | viewer |
| `MODE_REPLAY` | deterministic `.q99r` playback; owns no socket and no player identity |

Training is never inferred from `MODE_OBSERVE`. It is an explicit bit.

Spectator service for a launch is one of: off (host opted out; no adjacent port, no archive), in-process (the game owns the socket and archive) or sidecar (the game publishes; the caster owns fan-out and drain).

## Fields

Fields are listed in struct order, grouped by purpose. The version column is the IPC version that introduced the group, where the code records it.

### Session and role

| Field | Meaning |
|---|---|
| `magic`, `version` | `kIpcMagic`, `kIpcVersion` |
| `mode` | run mode |
| `isHost` | 1 on the host side |
| `localPlayer` | 1 or 2: the slot this side controls |
| `delay`, `rollback` | this peer's input capture delay and prediction window |
| `remoteDelay`, `remoteRollback` | informational; never applied locally |
| `maxDelay`, `maxRollback` | negotiated capability |
| `directBoot`, `vsRow` | 1 = drive the game straight into the versus mode-select row `vsRow` (0 = 1P vs COM, 1 = 1P vs 2P; netplay uses 1) |
| `probeMode` | probe driver mode, 0 = none |
| `sessionId` | session id |
| `compatibilityId` | must equal `kRuntimeCompatibilityId` |
| `cookieLow/High` | 128-bit bearer cookie negotiated on the control link (UDP on a direct session) |
| `spectatorCookieLow/High` | independent receive-only spectator cookie |
| `serveSpectators` | authoritative host only |

### Presentation and local policy

| Field | Meaning |
|---|---|
| `musicVolume`, `soundVolume` | 0..100, 0 = silent. Applied through the DirectSound buffers' own volume interface, so game control flow and determinism are untouched |
| `hideNativeScore`, `hideNativeTimer` | hide the game's own score and time readouts. Peer-local, never negotiated; they gate cosmetic draw detours only |
| `disableExtraFunctions` | 1 = disable the game's hidden F2..F9 extra-function commands and the joystick poll they gate |

`disableExtraFunctions` is not presentation. Those inputs write a hashed gameplay region non-deterministically, so leaving them enabled desyncs a match as soon as either peer's local input state moves, even when both peers agree on 0. The caster defaults it to 1 and applies it on both peers. 0 is an unsafe override, and a mismatch halts instead of corrupting.

### Peer, paths and names

| Field | Meaning |
|---|---|
| `peerAddrBE`, `peerPortBE` | peer UDP endpoint in network byte order |
| `hasSocket`, `hasSpectatorSocket` | validity of the two socket blocks |
| `sessionDir`, `sessionDirBytes` | the session log directory the caster created; UTF-8, up to 512 bytes excluding the terminator, with its exact length |
| `localName`, `remoteName` | canonical nicknames (32 bytes each) |
| `localNameCodePage`, `remoteNameCodePage` | code pages used to canonicalize the names |
| `routeLabel` (v8) | committed player route: 0 none, 1 LAN direct, 2 public direct, 3 public direct with possible NAT hairpin, 4 relay |
| `prelaunchRoute*` (v8) | p50, p95, jitter (microseconds), loss (per mille) and sample count of the route sample window the launcher's recommendation used. Zero samples means no prelaunch window |
| `protocolInfo` | duplicated player UDP socket |
| `spectatorProtocolInfo` | host-only spectator UDP socket |

The session directory is never truncated. The caster refuses to launch when the path does not fit, and the DLL rejects a length that disagrees with the bytes, a missing terminator or an embedded NUL. Every file open widens the UTF-8 path before it reaches the CRT.

The runtime reports the prelaunch route statistics beside its own live window, so prelaunch and runtime measurements can be compared.

### Input

| Field | Version | Meaning |
|---|---|---|
| `inputEnvelope`, `inputConfig` | v9 | the framed compiled input configuration for the local player |
| `offlineExtraPresent[3]`, `offlineExtraConfigs[3]`, `offlineExtrasHash` | v10 | offline-only configs for players 2..4 |
| `trainingEnabled` | v12 | explicit offline training launch |
| `modeControls` | v23 | compiled online and training mode controls |

- The envelope's size and hash are checked against `inputConfig` before stage A may signal. A spectator payload must carry no player authority.
- Netplay and spectator launches send all three extra slots absent. Each present slot must pass the player validator, and the hash (FNV over the present flags, then each config) must match. A mismatch rejects startup the same way a torn primary payload does.
- A training launch requires `MODE_OBSERVE`, local player-one authority, direct boot into row 1, no probe driver, no network or spectator socket, and only the local P1 input profile.
- Wrapper and replay mode-control bindings stay in the wrapper's own derived ini file and are absent from this block. Mode controls are local only and never enter peer, replay or spectator identity.

See [Input](Input.md) for the contents of the input config.

### Compatibility layer, spectator service and recording (v13)

| Field | Meaning |
|---|---|
| `compatFlags` | compatibility layer the caster detected (Wine `0x01`, Proton `0x02`). Advisory: it changes diagnostics and deadlines, never simulation |
| `spectatorServiceMode` | off, in-process or sidecar |
| `recordEnabled` | 1 = publish the confirmed timeline to the caster's replay recorder |
| `replayChannelGeneration`, `recordChannelGeneration` | per-launch channel generations, so a stale worker cannot feed a new game |
| `recordChannelNonce` (v16), `replayBrokerNonce` | channel authentication |
| `replayManifestDigest` | digest of the manifest the caster parsed |
| `replayIpcSchemaVersion`, `replayFeatureBits` | playback wire contract |
| `replayMatchOrdinal`, `replaySpeedPermille` | start match and initial presentation speed; neither is a simulation input |
| `spectatorGrantId`, `spectatorGrantExpiryUnix`, `spectatorGrantMacLow/High` | per-viewer admission grant |
| `spectatorMaxViewers` | host viewer capacity; 0 = built-in default |

- Recording is disposable. A full queue or a dead caster disables it. It never delays, stalls or alters the match.
- A generation names one launch but is not a secret. The nonces come from the caster's CSPRNG. The recorder nonce is distinct from the broker nonce, so a recorder can never authenticate as a playback broker or the reverse.
- The grant is bound to session, viewer, cursor, route and expiry by the issuing caster. The shared bearer cookie alone can neither reserve capacity nor be revoked.

### Spectator session handoff (v14, v24)

The caster's preflight and the launched viewer are one session. The socket travels through `spectatorProtocolInfo`; these fields carry the state that goes with it.

| Field | Meaning |
|---|---|
| `spectatorViewerId` | the stable identity that authenticates detach, migrate and every generation change. Minted once in the caster from the platform CSPRNG and never regenerated |
| `spectatorGameId`, `spectatorGeneration` | the source generation and game the preflight attached to. A zero game id means "latest" |
| `spectatorResumeRecord`, `spectatorResumeDigest` | where playback resumes. A retry after route loss carries the cursor and digest already received, so migration never destroys received history |
| `spectatorSequenceBase` (v24) | the next unused viewer-to-source header sequence on the proved socket. Zero when no preflight spoke on the socket; the viewer then starts at 1 |

Without the handoff the runtime would open a new identity and say hello again, discarding the NAT mapping, the source-side slot and the accepted cursor. With a capacity of one viewer, the preflight could even cause the real viewer to be rejected as full. Preflight and viewer share one identity and one generation, so they must also share one sequence space.

### Viewer relay handoff (v15)

| Field | Meaning |
|---|---|
| `spectatorRelayActive` | 1 = the viewer route is the traffic relay |
| `spectatorRelayRoomLow/High`, `spectatorRelayTokenLow/High`, `spectatorRelaySourceGeneration` | the relay-issued binding |

A relay route uses the same duplicated socket as preflight, but the spectator protocol is not sent raw on it: the relay requires a per-viewer outer frame header. The runtime continues the exact reservation and generation. The registration token is a capability and must never be logged.

A relay binding is receive-only spectator state. It may not appear in a player, offline or replay launch, and a disabled binding must be all zero bytes.

### Replay identity (v17, v18, v25)

| Field | Meaning |
|---|---|
| `replayContentManifestRoot` (v17) | SHA-256 root digest over the launch's game directory. Required for recording and playback; all zero otherwise |
| `replayGameGeneration`, `replayGameUuidLow/High` (v18) | the one game this replay process is bound to |
| `replayExpectedFrameCount`, `replayExpectedEventCount` | expected totals |
| `replayValidatedSourceByteCount`, `replayValidatedSourceRangeDigest` | the validated source range and its SHA-256 digest |
| `replayEndpointKind` | recorded game end (1) or validated prefix (2) |
| `replayHeadless` | the exact headless bit of the playback hello |
| `replayPresentationFlags` (v25) | local presentation: auto start, hold final frame, show inputs, show transport, show hitboxes |

The game generation and UUID must match every replay wire envelope. The frame and event counts, endpoint kind, byte count and range digest must match the broker's session info before the runtime accepts frame zero. No path, legacy set ordinal or synthetic manifest id crosses this boundary. The runtime cannot derive the content root from the executable alone, so a replay or recording launch with an absent root is rejected before resume.

Replay limits: at most 300000 prebuffered frames, 8 events per tick, and 512 MiB of source.

A `MODE_REPLAY` launch owns nothing that could reach a peer or viewer: no player identity, no socket, no spectator service, no session cookie, no peer endpoint, no training bit, no recording, no probe driver and no offline extra profiles. Its primary input config is a dormant local takeover profile that is never polled during verified playback.

Playback feature bits: every required bit must be present and nothing outside the known set may be. One optional bit exists, `kReplayPlaybackSupersededStateSchemaBit`. It means the recording's state-schema id is one this build has superseded, so its per-frame state proofs cover different bytes and cannot match. Playback still compares and logs them, but a difference is not a failure. The caster sets it only when its identity preflight found the schema to be the sole difference and a recognized one. It is a bit, not a size change, so it needs no IPC version bump.

### Compatibility identity and provenance (v19, v20)

| Field | Meaning |
|---|---|
| `compatibilityIdentity` (v19) | launcher-computed executable and content identity. Path free. Its PE timestamp is forensic metadata only |
| `configurationProvenance` (v20) | where the committed delay and rollback values came from |

- `compatibilityId` is a release-bundle marker. It does not replace the executable and content identity. A nonzero marker with a missing identity is rejected; the DLL validates the semantic identity fields before hook admission.
- Provenance is separate from identity: executable and content identity do not prove a value was selected, committed or applied. It carries no claim that the remote runtime applied its advertised values.

### Spectator topology bootstrap (v21)

| Field | Meaning |
|---|---|
| `spectatorTopologyEnabled` | explicit viewer opt-in |
| `spectatorTopologyRouteKind` | the already-proved viewer route: direct (1), punched (2) or relay (3) |
| `spectatorTopologyHostControlIpv4BE`, `spectatorTopologyHostControlPort` | host control endpoint. The address is network byte order; the port is host order |
| `spectatorTopologyQspRouteGeneration` | the source-authenticated viewer-route generation |
| `spectatorTopologyGrantSourceGeneration` | the source generation carried by the per-viewer grant |

This is only a request to start the topology proof flow after the spectator handshake. It is not an enrollment. The topology credential, the node id and the control-lane endpoint come back later through the authenticated runtime flow and never cross this boundary.

- All bootstrap fields must be zero when the feature is disabled.
- The route kind must match the relay binding. A relay route is valid only with a complete v15 relay binding. A direct or punched route must carry no relay state. Anything else fails closed and the viewer continues as an ordinary spectator.

### Client-private publisher (v22)

| Field | Meaning |
|---|---|
| `spectatorClientPublisherEnabled` | private client-player publisher plumbing |
| `spectatorClientPublisherGeneration`, `spectatorClientPublisherNonce` | bind the one-shot local receipt to one launcher transaction |

- The publisher bit never makes the runtime serve spectators by itself. A later authenticated activation must create and own the receiver and source lifecycle. The publisher is narrower than the host's public service: a distinct caster-side socket, no public admission, inert until activated.
- A client-private publisher must not inherit the host-side injected spectator socket.
- The nonce authenticates the local pipe payload. It is not a spectator-cookie replacement and must never be logged.

The DLL answers with a `SpectatorClientPublisherRuntimeAppliedReceipt`: a 64-byte, one-shot local pipe record (magic `'QCPR'`). It states that netplay arming returned for this process and this launcher transaction. It is not a peer protocol and not a compatibility claim.

## Validators

Each validator returns `nullptr` on success or a stable reason string. The caster's preflight, the ABI tests and the DLL's pre-resume check share them, so a malformed or stale launcher never degrades silently into an ordinary offline run.

| Validator | Checks |
|---|---|
| `validateIpcCompatibilityIdentity` | bundle marker present and identity complete |
| `validateIpcConfigurationProvenance` | provenance block |
| `validateTrainingLaunch` | the training contract above |
| `validateSessionDir` | exact length, terminator, no embedded NUL |
| `validateReplayLaunch` | the replay contract above; replay fields outside `MODE_REPLAY` are rejected |
| `validateRecorderLaunch` | recorder channel identity; a disabled recorder carries no credentials |
| `validateSpectatorService` | service mode against role. Off or sidecar hosts get no in-process socket; only a netplay host serves publicly; the client-private publisher is the one exception |
| `validateSpectatorSocketHandoff` | the source socket has exactly one owner: duplicated into the game for in-process, kept by the caster for sidecar |
| `validateSpectatorRelayViewer` | relay binding completeness and role |
| `validateSpectatorTopologyClient` | topology bootstrap and its route rule; reuses the relay validator |
| `validateSpectatorClientPrivatePublisher` | the publisher contract above |

`validateRecorderLaunch` is independent of `validateReplayLaunch`, because ordinary player, spectator and offline launches are the ones that may own a recorder.

## Adding a field

1. Append. Put the new field at the end of the struct, or reclaim reserved bytes of the same size. Never move or resize an existing field: every earlier offset stays byte-for-byte stable.
2. Bump `kIpcVersion`, unless you reclaimed reserved bytes or added a feature bit in a way that leaves the layout and the meaning of old values unchanged. A reclaimed field that old casters filled with zero must treat zero as "off".
3. Update `BuildContract.h`: the `IPC<n>` and `SIZE<n>` parts of the marker and the two static assertions. The build fails until they agree.
4. If the field changes deterministic state or hook semantics, also bump `kRuntimeCompatibilityId` and the marker's runtime part. A local presentation preference must not touch it.
5. Add or extend a validator. A disabled feature must be all zero bytes, so a stale launcher cannot carry state into an unrelated mode. Reject it in every mode that must not own it.
6. Fill the field in the caster and read it in the DLL in the same change. The caster and DLL ship as one bundle; the marker scan and the exact-size read make every old and new pairing fail before the game resumes.
7. If the change bumps a wire version that the relay also speaks, rebuild the relay.
8. Never put a local path, user name or other secret in a field that is logged. Tokens and nonces are capabilities and are never logged.
9. Update this page.

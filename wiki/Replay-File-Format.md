# Replay file format

A replay is a `.q99r` file. This page describes the container: its layout, the two format versions, the record shapes, the hashes, the identity and contract blocks, the limits, the roster and stage catalogs used for metadata, and how the caster writes, reads and recovers files on disk.

Related pages:

- [Replays](Replays.md): the caster side (recording host, publishing, catalog, browser, playback launch).
- [Replay runtime](Replay-Runtime.md): the in-game side (recorder seam, playback, checkpoints, state hashes, IPC wire).

## Where the code lives

Shared core, linked into both the caster and the injected DLL (no I/O, no Windows headers, no sockets):

| File | Holds |
| --- | --- |
| [ReplayTypes.h](../src/replay/ReplayTypes.h) | The single definition of the on-disk contract: magic, versions, chunk kinds, limits, every decoded record model, parse statuses |
| [ReplayCodec.h](../src/replay/ReplayCodec.h), [ReplayCodec.cpp](../src/replay/ReplayCodec.cpp) | Byte primitives, text rules, V1 encoders and decoders, model validators |
| [ReplayCodecV2.cpp](../src/replay/ReplayCodecV2.cpp) | V2 encoders, decoders and validators |
| [ReplayIntegrity.h](../src/replay/ReplayIntegrity.h), [ReplayIntegrity.cpp](../src/replay/ReplayIntegrity.cpp) | CRC32C, SHA-256, rolling digests, canonical game digest |
| [ReplayCompatibilityIdentityV3.h](../src/replay/ReplayCompatibilityIdentityV3.h), [.cpp](../src/replay/ReplayCompatibilityIdentityV3.cpp) | The RCI3 identity envelope and the recorded-versus-local comparison |
| [ReplaySimulationContractV2.h](../src/replay/ReplaySimulationContractV2.h), [.cpp](../src/replay/ReplaySimulationContractV2.cpp) | Schema identifiers and the contract builder |
| [CharacterCatalog.h](../src/replay/CharacterCatalog.h), [.cpp](../src/replay/CharacterCatalog.cpp) | Roster catalog |
| [StageCatalog.h](../src/replay/StageCatalog.h), [.cpp](../src/replay/StageCatalog.cpp) | Stage catalog |

Caster-side file handling:

| File | Holds |
| --- | --- |
| [ReplayParser.h](../src/client/replay/ReplayParser.h), [.cpp](../src/client/replay/ReplayParser.cpp) | Byte sources, file identity, text sanitizer, path gate, V1 streaming walk and parse modes |
| [ReplayParserV2.h](../src/client/replay/ReplayParserV2.h), [.cpp](../src/client/replay/ReplayParserV2.cpp) | V2 strict reader and file classification |
| [ReplayWriter.h](../src/client/replay/ReplayWriter.h), [.cpp](../src/client/replay/ReplayWriter.cpp) | File sinks, filename policy, V1 writer |
| [ReplayWriterV2.h](../src/client/replay/ReplayWriterV2.h), [.cpp](../src/client/replay/ReplayWriterV2.cpp) | V2 one-game writer |
| [ReplayRecovery.h](../src/client/replay/ReplayRecovery.h), [.cpp](../src/client/replay/ReplayRecovery.cpp) | V1 recovery |
| [ReplayRecoveryV2.h](../src/client/replay/ReplayRecoveryV2.h), [.cpp](../src/client/replay/ReplayRecoveryV2.cpp) | V2 recovery and the footer-complete rename action |

Tests: `src/replay/tests/` (`test_replay_codec.cpp`, `test_replay_v2_contract.cpp`, `test_replay_compatibility_identity_v3.cpp`, `test_replay_simulation_contract_v2.cpp`, `test_character_catalog.cpp`, `test_replay_main.cpp`) and `src/client/replay/tests/` (`ReplayTestFixtures.h`, `test_replay_parser.cpp`, `test_replay_writer_recovery.cpp`, `test_replay_storage_v2.cpp`, `test_replay_fuzz.cpp`).

## Ground rules

These hold for both versions.

1. No C++ object is ever serialized. Every integer is written little-endian by hand. The structs in `ReplayTypes.h` are decoded models, not a memory image of the file. Signed values go through an explicit two's-complement projection, so no implementation-defined conversion is involved.
2. Limits are product policy. A reader checks every count, length, offset and frame number against the constants before it allocates or seeks. Nothing is trusted because the file says so.
3. Four source lanes and four fighter slots are part of the model from the start. They are not padding and not interchangeable. A 1v1 recording is the same model with lanes and slots 2 and 3 inactive.
4. The container makes no authenticity claim. The digests prove that a file was not modified relative to itself. They never prove who played.
5. Nothing in the format is a path, a handle or a pointer, and the reader never opens or resolves anything named by file content.

Codec contract:

- Encoders append to the output and never clear it. They return false only when the model cannot be represented (string or count over a limit, value out of range). A successful encode always produces bytes a compliant decoder accepts.
- A payload decoder receives the exact payload span. Trailing bytes are an error (`LimitExceeded`), because the chunk header's length is authoritative and a short record inside a long payload is a framing lie. The prefix and chunk-header decoders are the two exceptions: they sit at the head of a longer stream and read only their fixed size.
- Every decoder checks bounds before reading, uses checked arithmetic, and leaves its output untouched on failure.
- Reserved fields are written as zero and rejected when nonzero with `UnsupportedContainerVersion`. A nonzero reserved field can only come from a writer using a revision this reader does not implement.
- The published size constants are asserted at compile time against the sum of their field sizes. Adding a field to an encoder without updating its size constant fails the build instead of shifting every following chunk.

## File layout

```text
prefix (48 bytes)
chunk 0: header (48 bytes) + payload
chunk 1: header (48 bytes) + payload
...
last chunk: FooterIndex
```

Every chunk is complete when written. There is no in-place header patch and no forward reference anywhere in the file.

### Prefix

| Offset | Field | Size | Notes |
| --- | --- | --- | --- |
| 0 | magic | 4 | `0x52393951`, the bytes "Q99R" |
| 4 | containerMajor | 2 | |
| 6 | containerMinor | 2 | |
| 8 | minimumReaderMajor | 2 | |
| 10 | prefixBytes | 2 | always 48 |
| 12 | endianMarker | 4 | `0x04030201` |
| 16 | featureFlags | 4 | |
| 20 | uuidLow | 8 | session UUID (V1) or game UUID (V2) |
| 28 | uuidHigh | 8 | |
| 36 | reserved | 8 | zero |
| 44 | prefixCrc32c | 4 | CRC32C of the 48 bytes with this field zeroed |

The UUID is the file's identity. It is independent of the file name.

Feature flags:

| Bit | Name | Meaning |
| --- | --- | --- |
| `0x1` | FourPlayer | |
| `0x2` | CpuFighters | |
| `0x4` | PortableCheckpoint | |
| `0x8` | CompatibilityIdentityV3 | V2 only. The file carries one CompatibilityIdentity chunk right after its manifest |

Every defined bit is a required feature. A reader refuses any bit outside its mask (`UnsupportedFeature`). The V1 mask is `0x7` and the V2 mask is `0xF`. The identity bit is kept out of the V1 mask on purpose, so a V1 reader cannot mistake it for a feature it understands.

V1 prefix decode order: length, magic (`BadMagic`), CRC (`BadPrefixCrc`), reserved, then version fields. V1 rejects with `UnsupportedContainerVersion` when prefixBytes is not 48, the endian marker is wrong, containerMajor or minimumReaderMajor is zero, minimumReaderMajor exceeds containerMajor, or minimumReaderMajor exceeds 1. A newer container that still declares reader major 1 is accepted.

V2 prefix decode order: length, CRC, then magic. V2 requires containerMajor 2, containerMinor 0 and minimumReaderMajor 2 exactly, and a nonzero game UUID (`BadMatchIndex` otherwise).

### Chunk header

| Offset | Field | Size | Notes |
| --- | --- | --- | --- |
| 0 | syncWord | 4 | `0x4B4E4843`, the bytes "CHNK" |
| 4 | kind | 2 | |
| 6 | schemaVersion | 2 | 1 in V1 files, 2 in V2 files |
| 8 | critical | 1 | 0 or 1 |
| 9 | codec | 1 | 0 = Raw, the only codec |
| 10 | reserved | 2 | zero |
| 12 | sequence | 4 | 0, 1, 2, ... across the file |
| 16 | matchId (V1) / gameGeneration (V2) | 4 | V1: 0 when not match-scoped. V2: never 0 |
| 20 | firstTimelineFrame (V1) / firstRecord (V2) | 4 | |
| 24 | lastTimelineFrame (V1, inclusive) / nextRecord (V2, exclusive) | 4 | |
| 28 | recordCount | 4 | |
| 32 | payloadBytes | 4 | bytes on disk |
| 36 | decodedBytes | 4 | equals payloadBytes under Raw |
| 40 | payloadCrc32c | 4 | |
| 44 | headerCrc32c | 4 | CRC32C of the 48 bytes with this field zeroed |

The sync word lets a scanner find chunk boundaries in a damaged region, but a sync-word match is never trusted without a valid header CRC.

Header rules shared by both versions:

- The kind decides criticality. A header whose critical byte disagrees with its kind is rejected (`UnknownCriticalChunk`), not reconciled, because it is an attempt to have a critical chunk skipped.
- An unknown kind or a zero schema version is `UnknownCriticalChunk`. Unknown kinds are treated as critical.
- An unknown codec is `UnknownChunkCodec`.
- `sequence` must be below the chunk limit, `payloadBytes` at most 8 MiB, `decodedBytes` at most 64 MiB, and under Raw the two sizes must be equal (`LimitExceeded`). A future codec adds its own expansion-ratio check at the same place.
- An input block's declared range must be exactly its run of consecutive records (`FrameGap`).

V1 extras: both frame fields at most the timeline limit, first not above last (`FrameConflict`), input record count at most 4096, event record count at most 1024.

V2 extras: schemaVersion must be exactly 2, gameGeneration nonzero, firstRecord not above nextRecord, nextRecord at most the timeline limit. An input block needs a nonzero record count of at most 4096 with `nextRecord - firstRecord == recordCount`. An event block needs a nonzero record count of at most 1024.

## Limits

| Constant | Value | Meaning |
| --- | --- | --- |
| `kMaxFileBytes` | 512 MiB | whole file |
| `kMaxChunkPayloadBytes` | 8 MiB | one chunk payload |
| `kMaxCheckpointDecodedBytes` | 64 MiB | decoded size ceiling |
| `kMaxMatchesPerSet` | 4096 | V1 matches per file |
| `kMaxChunksPerFile` | 1,000,000 | |
| `kMaxTimelineFrames` | 5,236,000 | 24 hours at the game's nominal 60.6 Hz, rounded up |
| `kMaxRecordsPerInputBlock` | 4096 | |
| `kMaxEventsPerBlock` | 1024 | also the V2 round index ceiling |
| `kMaxLabelBytes` | 64 | player, team and title labels |
| `kMaxNoteBytes` | 1024 | user note |
| `kMaxTagBytes`, `kMaxTags` | 32, 16 | |
| `kMaxCodecExpansionRatio` | 64 | a codec claiming more expansion is rejected before decoding |
| `kMaxEncodedStringBytes` | 65535 | the string length prefix is 16-bit |
| `kMaxPlaybackPrebufferFramesV2` | 300,000 | default retained-frame budget, about 82 minutes |
| `kMaxEventsPerTickV2` | 8 | per phase (pre or post) of one tick |
| `kMaxTimelineEventsV2` | frames x 16 | |
| V2 tick or bundle size | 512 KiB | transport bundle ceiling |
| timezone offset | +/-1440 minutes | |
| loss | 0..1000 permille | |
| vsRow | 0..5 (V1), 1..5 (V2) | native VS layout row |
| native stage id | 1..28 | |

## Text

Canonical replay text is well-formed UTF-8 with no overlong forms, no surrogate code points, nothing above U+10FFFF, and no C0 or C1 control character or DEL. That excludes NUL, newline and every terminal escape introducer. The codec refuses to write text that is not canonical, which is why the parser never has to repair any. A string that fails on decode is `BadUtf8`.

V1 strings are a 16-bit length followed by the bytes, checked against the applicable product limit. A length over the limit is refused even when the bytes are present. A length that claims more than the span holds is `Truncated`.

V2 strings (`ReplayTextV2`) are fixed: one length byte plus 64 bytes of storage, zero padded after the text. Nonzero padding is invalid.

Game display names are a separate thing. They are the exact bytes the game shows, in the session's code page, not necessarily UTF-8. Each is a 32-byte field with at most 20 payload bytes, a NUL terminator inside the field, zero padding after the terminator, and no control byte in the payload (checked byte-wise). Exactly 20 payload bytes is legal.

## Lanes, slots and the action domain

The game has exactly four logical input sources and four persistent fighter slots. Both counts are fixed by the game.

Actions are stored in the compact mask `0x0F0F`: bits 0..3 are A, B, C, D and bits 8..11 are Up, Down, Left, Right. Any other bit is a hard decode failure.

This is not the form the game's own input reader uses. Native code expects the expanded form (`qinput::kLogicalFightMask`, `0xF000F`, directions at bits 16..19). Everything stored in a file, sent on a wire or held in a frame model is compact. Anything handed to the game goes through `qinput::logicalFromCompact`, and anything captured from the game goes through `qinput::compactFromLogical`. The two forms share the button nibble, so skipping the conversion keeps the buttons right and silently loses every direction.

Each frame states its input domain explicitly. Playback never infers a domain from a neutral value.

| Input domain | Value | Meaning |
| --- | --- | --- |
| `LogicalSourceV1` | 1 | Four pre-facing logical source masks, as the game's input reader would have produced them. Valid for the frontend, character select, and all-human gameplay where the native slot-to-source route is restored |
| `EffectiveFighterV1` | 2 | Reserved. A post-AI per-fighter effective action. Decode-only: playback reports it as an unsupported feature rather than guessing the injection seam |

Frame lane rules: the active lane mask uses only the low four bits. An active lane's action must be inside `0x0F0F` (`BadActionMask`). An inactive lane's action must be exactly zero, even a valid mask (`BadLaneShape`). V2 also requires a nonzero active lane mask that is a subset of the manifest's active lanes.

Slot ownership: `Inactive` (0), `RecordedHuman` (1), `NativeCpu` (2).

CPU contract: `None` (0, every active slot is a recorded human), `NativeAiDeterministicV1` (1, restore every AI dependency and RNG stream and run native AI at playback), `EffectiveFighterV1` (2, inject a captured post-AI action and bypass native AI). A recording never writes neutral actions for a CPU fighter and calls that recorded behaviour.

Roster identity: the resolved native character ID is the authority (0..33 selectable, `0xFF` inactive) plus a palette index 0..3. The selector proof (cursor cell 0..23, alternate flag exactly 0 or 1, confirm state 0..4) is kept only as evidence of how the selection was made. See the character catalog below.

Slot side is fixed by slot number: side 0 is slots 0 and 2 (P1 and P3), side 1 is slots 1 and 3 (P2 and P4).

## Version 1: one set per file

V1 (container major 1, reader major 1) records a whole session: the frontend timeline plus any number of matches. The V1 models stay in the code beside V2 and are not aliased. A parsed V1 file always carries an explicit `LegacyUnattested` compatibility identity, because the V1 container has no complete identity record. V1 is decode-only for playback: injection-backed playback goes through the V2 preflight, which rejects the legacy state.

### Chunk kinds

| Kind | Value | Critical | Singleton |
| --- | --- | --- | --- |
| SessionManifest | 1 | yes | yes |
| SessionStart | 2 | yes | yes |
| MatchStart | 3 | yes | no |
| InputBlock | 4 | yes | no |
| EventBlock | 5 | no | no |
| ProofBlock | 6 | no | no |
| Checkpoint | 7 | no | no |
| MatchEnd | 8 | yes | no |
| SessionEnd | 9 | yes | yes |
| FooterIndex | 10 | yes | yes |

A critical chunk with an unknown kind or schema version rejects the file. An optional chunk may be skipped, but only after its sync word, header CRC, extent and payload CRC have all validated. This build has no decoder for ProofBlock and Checkpoint, so they are always skipped. Every implemented kind uses schema version 1.

### Session manifest

| Offset | Field | Size |
| --- | --- | --- |
| 0 | SimulationContract | 128 |
| 128 | bootstrapKind | 1 |
| 129 | vsRow | 1 |
| 130 | cpuMask | 1 |
| 131 | cpuContract | 1 |
| 132 | slotToSourceRoute | 4 |
| 136 | lane[0..3] | variable: active u8, u16 length, UTF-8 name |
| .. | slot[0..3] | 8 each: ownership, side, identity (2), proof-present flag, proof (3) |
| .. | rosterEpoch | 4 |
| .. | recordedUnixSeconds | 8 |
| .. | timezoneOffsetMinutes | 4 |
| .. | sourceKind | 1 |
| .. | networkMetadataPresent | 1 |
| .. | playerOneDelay, playerTwoDelay, rollbackWindow | 2 each |
| .. | averageRttMicros | 4 |
| .. | lossPermille | 4 |
| .. | routeLabel | variable |
| .. | title | variable |
| .. | reserved | 4, zero |

The V1 `SimulationContract` is everything a playback engine must match before it may simulate: executable SHA-256, runtime simulation id, state region fingerprint, state hash projection id, state hash algorithm id, bootstrap codec version, event schema version, content manifest root, character catalog id, x87 control word (default `0x027F`) and MXCSR (default `0x1F80`).

`cpuMask` holds the native per-fighter ownership bits. `slotToSourceRoute` is the native four-entry fighter-slot to logical-source route.

Display metadata (timestamps, source kind, delays, RTT, loss, route label, title, lane names) is display only. None of it takes part in any digest. The route label is empty unless the user enabled diagnostics.

Bootstrap kinds: `NetworkVsDirectBootV1` (1, held main-menu rendezvous plus the recorded frontend and set timeline), `OfflineVsDirectBootV1` (2, caster-selected VS or team row driven under owned input), `NativeOfflineMenuS0V1` (3, reserved: a native offline menu start, not writable until a complete native-menu bootstrap and hash contract exists).

Source kinds (both versions): `OfflineVsPlayer` (1), `NetplayPlayer` (2), `SpectatorSave` (3), `RecoveredPrefix` (4).

An unknown bootstrap kind, CPU contract, source kind or terminal reason is `UnsupportedFeature`. Booleans outside 0 and 1 are rejected. Lane, slot, domain and roster shape problems are `BadLaneShape`.

### Deterministic start

200 bytes. Shared by SessionStart and by every MatchStart. Fields: gameplay seed, cosmetic seed, selector, initial phase, bootstrap hash, timer mode, AI difficulty, life multiplier, rounds-to-win minus one, two name code pages, four 32-byte game display names, first timeline frame, initial state hash, initial digest.

### Match records

MatchStart is 268 bytes: match id (nonzero), ordinal, first timeline frame, `dependsOnMatchId`, independent-bootstrap flag, a deterministic start, four slot descriptors, the slot-to-source route, vsRow, cpuMask, roster epoch, stage id and a stage-verified flag. `dependsOnMatchId == 0` means the match has its own bootstrap. Otherwise playback must begin at the named earlier match's start. The flag and the dependency must agree.

MatchEnd is 32 bytes: match id, last timeline frame, winning side mask (bit N set means slot N was on the winning side, zero means draw or abort), rounds for each side, terminal reason, post-tail state hash, rolling digest.

SessionEnd is 32 bytes: last timeline frame, terminal reason, post-tail state hash, rolling digest, match count.

Terminal reasons (both versions): `Completed` (1), `Disconnected` (2), `ProcessExit` (3), `RecordingFailure` (4), `RecoveredPrefix` (5), `RecorderOverflow` (6).

### Input block

| Offset | Field | Size |
| --- | --- | --- |
| 0 | firstTimelineFrame | 4 |
| 4 | reserved | 4, zero |
| 8 | record[0..count-1] | 90 each |

Only the first frame number is stored. Record N is frame `firstTimelineFrame + N`. Non-consecutive, duplicated or descending runs cannot be represented. A block that does not start where the caller's framing says is `FrameGap`, including a zero-record block.

One record (90 bytes) carries: input domain, active lane mask, four actions, route epoch, pre-state hash, post-state hash, the lifecycle tag before the tick, the lifecycle tag after the tick, the dispatcher result, and the rolling digest.

A lifecycle tag is six 32-bit values: scene, requested scene, scene-three state, match state, round state, layout generation. They are stored on both sides of every tick because the compact phase tag alone cannot identify internal scene-3, team-routing, round-result or layout and asset-generation boundaries.

### Event block

A run of 76-byte typed events. Each event carries: timeline frame, kind, match id (zero when not match-scoped), a four-slot roster, four selector proofs, a selector-proof mask, roster epoch, three scalars (`valueA`, `valueB` as 64-bit, `valueC` as 32-bit), a terminal reason, a state proof (the simulation state hash at the event's frame) and the rolling digest after the event.

| Kind | Value | Class | Scalars |
| --- | --- | --- | --- |
| RosterSelected | 1 | Assertion | roster, selector proofs and roster epoch are the whole payload |
| StageSelected | 2 | Assertion | C = native stage id |
| MatchStarted | 3 | Assertion | C = match ordinal within the set |
| RoundStarted | 4 | Assertion | C = round number, 1-based |
| RoundEnded | 5 | Assertion | A = winning side mask (at most `0x0F`), C = round number |
| MatchResult | 6 | Assertion | A = winning side mask (at most `0x0F`), B = round wins (low byte side 0, next byte side 1) |
| RematchRequested | 7 | Assertion | C = requesting slot |
| ReturnedToCharacterSelect | 8 | Assertion | none |
| RouteEpochChanged | 9 | Assertion | A = packed route (byte N = source lane for slot N), B = packed ownership (byte N), C = new route epoch |
| SessionPaused, SessionResumed | 20, 21 | DeterministicCommand | C = requesting slot |
| DelayChanged | 40 | PresentationMetadata | A = player-one delay, B = player-two delay, C = rollback window, in frames |
| NetworkSample | 41 | PresentationMetadata | A = average RTT in microseconds, B = jitter in microseconds, C = loss permille |
| WallClockPause | 42 | PresentationMetadata | A = wall-clock microseconds stalled outside simulation time |
| SegmentTerminal | 60 | Terminal | the terminal reason carries the meaning |

Event classes: a deterministic command is an exact session control no fighter mask can represent. An assertion is something the simulation must reach and verify by itself. Presentation metadata never affects simulation. A terminal closes the segment or session. An unknown kind is never classified as display-only: it is treated as an assertion, which forces the caller to verify rather than trust.

Rules:

- Scalars not listed for a kind are reserved. Writers emit zero and readers attach no meaning to them. No scalar is ever a pointer, handle, path or length prefix.
- Only RosterSelected carries roster identity. Every other kind must leave the roster block in its inactive form with a zero proof mask, so two events with the same meaning always have the same bytes and the same digest.
- A selector proof must be zero unless its mask bit is set. The mask uses only the low four bits.
- Only SegmentTerminal may carry a reason other than Completed.
- Any problem inside an event is `BadEventPayload`.

### Footer index

| Offset | Field | Size |
| --- | --- | --- |
| 0 | chunkCount | 4 |
| 4 | matchCount | 4, also the number of entries |
| 8 | totalFrames | 4 |
| 12 | finalRollingDigest | 8 |
| 20 | reserved | 4, zero |
| 24 | entry[0..n-1] | 56 each |
| .. | fileDigest | 32 |

A match index entry holds: match id (nonzero), ordinal, match start offset, first input offset, first and last timeline frame, frame count, round count, winning side mask, independent-bootstrap flag, four roster identities and four ownership values. Entries have strictly increasing ordinal and offset and unique match ids. Segmentation and index problems are `BadMatchIndex`.

## Version 2: one game per file

V2 (container major 2, minor 0, reader major 2) stores exactly one independently bootable game. V2 is encoded and decoded only through the `...V2` entry points, and major 1 only through the legacy ones, so a caller cannot pair a V2 prefix with a V1 payload model.

### Chunk kinds (V2)

| Kind | Value | Critical |
| --- | --- | --- |
| GameManifest | 1 | yes |
| GameStart | 2 | yes |
| InputBlock | 3 | yes |
| EventBlock | 4 | yes |
| ProofBlock | 5 | no |
| Checkpoint | 6 | no |
| GameEnd | 7 | yes |
| FooterIndex | 8 | yes |
| CompatibilityIdentity | 9 | yes |
| Palette | 10 | no |

The V2 header check rejects any kind above 10 before it looks at the critical byte. So marking Palette non-critical does not buy compatibility with readers that already exist. It states the truth about the chunk, and a reader that learns to skip unknown non-critical kinds will then be right about this one. A production test reads `ReplayTypes.h` as text and checks that the Palette kind stays 10 and stays non-critical.

ProofBlock and Checkpoint are framed and CRC-checked and otherwise ignored. They are not playback authority.

### Chunk order

As the writer emits it and the parser requires it:

1. `GameManifest`, sequence 0, record count 1, range 0..0. Its game UUID must equal the prefix UUID and its generation must equal the header generation.
2. `CompatibilityIdentity`, sequence 1, record count 1, range 0..0. Present if and only if the prefix sets the identity feature bit.
3. `GameStart`, sequence 1 or 2, record count 1.
4. The timeline: `EventBlock` and `InputBlock` chunks, with `Palette` chunks allowed between them.
5. `GameEnd`, record count 1, range `nextRecord-1 .. nextRecord`.
6. `FooterIndex`, record count 1, range `0 .. nextRecord`. Its payload ends exactly at end of file.

Every chunk in a file carries the same game generation. The identity chunk sits before GameStart and before any input so that the full identity is part of the opening composite.

### Game identity and verification mode

`GameIdentityV2` is a 128-bit game UUID plus a `gameGeneration` (20 bytes encoded). Both must be nonzero.

The generation decides which proof a recording can be held to. This is a property of the recording, not a runtime option:

- `ByteExact` (generation 1): the first game of its session. Playback direct-boots a fresh process into the identical memory image, so the frame-zero proof and every per-frame pre and post state hash must reproduce bit for bit.
- `BehaviourVerified` (generation above 1): a rematch. It began on top of the previous game's memory. A fresh boot cannot reconstruct that residue: unallocated actor-pool slots and free-running counters sit inside the hashed regions but are never read by the simulation. The byte-exact state hash can therefore never match, while the simulation still reproduces exactly. Playback drops only the state-hash comparison. The recorded inputs, the lifecycle tuple, the dispatcher result, the rolling digest chain, event ordering, the frame count and the recorded terminal are all still enforced per frame.

The caster (at preflight) and the injected runtime both derive the mode from the same recorded manifest identity. The runtime reports a distinct terminal reason per mode, and the caster refuses a result whose reason does not match the mode it selected for the file.

### Game manifest

716 bytes, fixed. In order: game identity (20), simulation contract (144), bootstrap kind, vsRow, active lane mask, active fighter mask, cpuMask, CPU contract, 2 reserved bytes, the slot-to-source route (4), four lanes (active flag plus fixed text, 66 each), four slots (8 each), route epoch, roster epoch, layout generation, stage identity (16: native stage id, verified flag, 3 reserved bytes, catalog entry id), display metadata (216, including 2 trailing reserved bytes).

Manifest validity:

- Bootstrap kind is `MatchActiveDirectBootV1` (1), the only V2 kind.
- vsRow is 1..5. The lane and fighter masks are nonzero and use only the low four bits. cpuMask is a subset of the fighter mask.
- A lane's active flag matches its mask bit. An inactive lane has an empty name.
- Each slot's route entry is below 4 and its side equals `slot & 1`.
- An inactive slot is fully inactive: ownership Inactive, character `0xFF`, no proof.
- An active slot has a real character and a non-Inactive ownership. A RecordedHuman slot must route to an active lane.
- cpuMask equals exactly the set of NativeCpu slots. The CPU contract is None if and only if cpuMask is zero.
- The stage must be verified, with a native id in 1..28 and a nonzero catalog entry id. Stage zero or unverified is a coordinator-only staging value and must be resolved before a begin bundle or a writable manifest is accepted.
- Display: known source kind, only known flag bits, non-negative timestamp, timezone within +/-1440, loss at most 1000, valid title and route label.
- Without the Network flag, all delay, RTT, jitter and loss fields and the route label are zero or empty.
- Without the Series flag, the series UUID, game ordinal and previous-game flag are zero. With it, the series UUID is nonzero.
- Without the PreviousGameDigest flag, the previous-game digest is all zero.

Display metadata flags: Network (bit 0), Series (bit 1), PreviousGameDigest (bit 2).

### Simulation contract (V2)

144 bytes: executable SHA-256 (32), native build identity, runtime simulation id, state region schema fingerprint, state hash projection id, state hash algorithm id (five 64-bit values), content manifest root (32), bootstrap schema id, event schema id, character catalog id, terminal result schema id (four 64-bit values), compact action domain version (32-bit), reserved (32-bit). Every field must be nonzero.

See "Simulation contract" below for where the values come from.

### Deterministic game start

208 bytes: match configuration (timer mode, AI difficulty, life multiplier, rounds-to-win minus one), RNG state (gameplay, cosmetic, selector), FPU contract (x87 control word default `0x027F`, MXCSR default `0x1F80`, both nonzero), native display state (four code pages and four 32-byte display names), initial phase, bootstrap fingerprint, frame-zero pre-state hash, initial rolling digest.

### Frames

A file frame record is 136 bytes: the 128-byte frame core plus the 8-byte rolling digest. The core holds input domain, active lane mask, four actions, the lifecycle before and after (48 bytes each), the dispatcher result, the pre-state hash and the post-state hash.

The V2 lifecycle is: scene, requested scene, `matchSub` (signed), scene-three state, round state, round counter, result counter, winner slot (signed, -1..3), two round tallies, route epoch, roster epoch, layout generation.

File records omit the source frame and take their replay frame from the input block header. The transport form of a frame is 144 bytes and carries both `sourceFrame` and `replayFrame` explicitly for provenance. `sourceFrame` is never hashed.

A V2 input block payload is an 8-byte header (first replay frame, record count) followed by the records. Both header fields must match the chunk header (`FrameGap`).

### Events

64 bytes each: replay frame, event sequence, kind, phase, transition site id, round ordinal, winning side mask, two round tallies, winner slot, delays and rollback window, RTT, jitter, loss, state proof, rolling digest.

| Kind | Value | Phase | Rules |
| --- | --- | --- | --- |
| GameStarted | 1 | PreFrame | site id 0, round ordinal 0 |
| RoundStarted | 2 | PreFrame | nonzero site id and ordinal, no winner, zero tallies |
| RoundEnded | 3 | PostFrame | nonzero site id and ordinal. Side mask within `0x03`. Mask 0 with winner -1, or a nonzero mask with a winner slot whose side bit is set |
| GameResult | 4 | PostFrame | same as RoundEnded |
| DelayChanged | 40 | PostFrame | only the delay fields may be nonzero |
| NetworkSample | 41 | PostFrame | only the network fields may be nonzero |

The first four are canonical events. They advance the rolling digest and are part of the canonical game digest. DelayChanged and NetworkSample are presentation metadata and leave the digest chain unchanged.

A V2 event block payload is an 8-byte header (first event sequence, count) followed by the events. Event sequences are consecutive across the whole file (`SequenceRegression` otherwise). The chunk header's record range covers the frames of the events inside, and every event's frame must fall in that range.

### Tick composites

The timeline is a sequence of ticks. One tick is: zero to eight pre-frame events, one frame, zero to eight post-frame events. On disk a tick is spread over event blocks and input blocks, and the reader reassembles ticks before it accepts any timeline.

The writer lays ticks out like this: pre-events are written as their own event block after flushing any pending frames. The frame is queued. Post-events flush the pending frames and then go out as another event block. Frames with no events in between accumulate into one input block of up to 4096 consecutive records.

The begin bundle is the manifest, the deterministic start and tick zero. Frame zero's first two pre-events are GameStarted and RoundStarted.

The end bundle is a composite. A `Completed` ending carries the inclusive final tick, whose last post-event is GameResult and whose frame is `nextRecord - 1`, together with the end record. An abnormal ending carries no new tick and seals the tail that was already accepted.

The end record (`ConfirmedGameEndV2`) is 64 bytes: reason, `nextRecord` (exclusive, 1..limit), winning side mask (within `0x03`), round tallies, winner slot, post-tail state hash, final rolling digest, canonical game digest. The mask and winner must agree the same way as for RoundEnded.

### Palette chunk

One slot's custom colours for this game: 260 bytes. A 4-byte head (slot 0..3, variant 0..3 chosen at character select, present flag 0 or 1, reserved zero) and a 256-byte table: four variants of sixteen BGRX entries. It is the same 256-byte unit the wrapper validates and the network sends.

A palette is presentation only. It is in no state hash, no proof and no post-state, so a reader that ignores it replays the identical match in the character's own colours. A file with no palette chunks parses to an empty palette list. That is every replay written before palettes existed.

Entry 0 of every variant is the game's transparent key, which the game's own loader forces to black. A present table whose key entry is not black is rejected (`BadPalettePayload`), because it would draw the fighter's cut-out as solid colour.

The writer accepts a palette only between begin and finalize and at most once per slot. A second palette for the same slot is silently ignored: the palette does not change mid-match, since the in-game toggle changes what is drawn and not what was chosen. A palette has no frame range, so its chunk header carries the empty range at the current frontier with record count 0. The reader keeps one palette per slot and lets a later chunk for the same slot replace the earlier one.

### Footer index (V2)

128 bytes fixed plus 40 per round: chunk count, frame count, event count, round count, manifest offset, start offset, first input offset, game-end offset, final rolling digest, canonical game digest (32), reserved (8), the round entries, then the file digest (32).

A round entry holds: round ordinal, winning side mask, two tallies, first record and next record, first and next event sequence, first and last chunk offset, 4 reserved bytes. Rounds are ordered by ordinal and do not overlap in records, event sequences or offsets. The writer opens a round at RoundStarted and closes it at the RoundEnded with the same ordinal in a later chunk. A round that never ends is not indexed.

Footer validity: chunk count and frame count nonzero, canonical and file digests nonzero, at most 1024 rounds, and offsets strictly ordered: `48 <= manifest < start < firstInput < gameEnd <= 512 MiB`. The decoder re-encodes what it decoded and rejects the footer if that fails.

## Integrity

### CRC32C

Castagnoli polynomial `0x1EDC6F41`, used reflected as `0x82F63B78`. The register starts at `0xFFFFFFFF` and is inverted at the end (the iSCSI convention). `crc32c("123456789") == 0xE3069283`. The function composes: feeding a previous result as the seed continues the same CRC. A zero length returns the seed and never touches the data pointer.

The prefix has one CRC. Every chunk has a header CRC and a payload CRC. CRCs catch localized corruption and carry no integrity claim of their own.

### SHA-256

A streaming FIPS 180-4 implementation with no third-party dependency. `finish()` is idempotent. `update()` after `finish()` is ignored instead of corrupting the digest, so a recorder that mis-sequences calls cannot emit a plausible wrong hash. Hex output is 64 lowercase characters. The hex parser accepts exactly 64 hex characters in either case and leaves its output untouched otherwise.

### File digest

The footer's `fileDigest` is a SHA-256 over the file in order.

V1 domain:

1. the prefix (48 bytes)
2. for every chunk before the footer: header and payload
3. the footer chunk header with bytes 40..47 (payload CRC and header CRC) replaced by zero
4. the footer payload without its last 32 bytes

V2 domain: the same, except step 4 is the whole footer payload with the digest field zeroed.

The two CRC words are excluded because they are computed over bytes that contain the digest, which would be circular. The digest field is excluded for the same reason. Everything else, including every field of the footer header and the whole index, is covered. Palette and identity chunks are ordinary chunks and are covered.

### Rolling timeline digest

`digest(n) = mix(digest(n-1), canonical scalar encoding of record n)`.

The accumulator is FNV-1a/64 (offset basis `0xCBF29CE484222325`, prime `0x100000001B3`) fed one little-endian byte at a time. The result goes through the splitmix64 finalizer so one changed bit spreads over all 64 bits. FNV-1a alone is order sensitive but diffuses poorly in the high bits. A keyed construction is avoided on purpose, because it would imply an authenticity claim the format does not make.

Nothing ever hashes object memory. Padding, struct layout, ABI and compiler version cannot change a digest. A record's own `rollingDigest` field is the output and is never an input. A one-byte class tag keeps frames and events in separate domains, so a frame can never collide with an event carrying the same scalars.

V1 frame order (tag `0x01`): previous, tag, timeline frame, input domain, active lane mask, four actions, route epoch, pre-state hash, post-state hash, lifecycle before (scene, requested scene, scene-three state, match state, round state, layout generation), lifecycle after, dispatcher result.

V1 event order (tag `0x02`): previous, tag, timeline frame, kind, match id, per-slot roster (character id, palette index), per-slot selector proof (cursor cell, alternate flag, confirm state), selector-proof mask, roster epoch, valueA, valueB, valueC, terminal reason, state proof.

V2:

- The initial digest hashes the domain string `Q99R-TIMELINE-V2`, tag `0x20`, the canonical manifest projection and the deterministic start without its own `initialRollingDigest`.
- The canonical manifest projection is the simulation contract, bootstrap kind, vsRow, lane mask, fighter mask, cpuMask, CPU contract, route, lane active flags, per-slot ownership, side, character and palette index, the three epochs and the stage identity. Game identity (UUID and generation), display metadata, lane names and selector proofs are left out. Selector proof is diagnostic evidence, not roster authority.
- A frame advances the chain with tag `0x21`: replay frame, domain, lane mask, actions, both lifecycles, dispatcher result, both state hashes. `sourceFrame` is left out.
- A canonical event advances the chain with tag `0x22`: frame, sequence, kind, phase, site id, ordinal, side mask, tallies, winner slot, delays, RTT, jitter, loss, state proof. A presentation event returns the previous digest unchanged.

### Canonical game digest

A SHA-256 over the same normalized simulation domain plus the terminal. It starts with the domain string `Q99R-CANONICAL-GAME-V2` and a NUL, then tag `0x20`, the canonical manifest and the full deterministic start. Each frame adds tag `0x21` and the frame fields. Each canonical event adds tag `0x22` and the event fields. The end adds tag `0x23`, reason, next record, side mask, tallies, winner slot, post-tail state hash and final rolling digest.

It is a stateful accumulator, so a writer or validator never holds the whole game in memory. It also checks the rolling chain as it goes: `begin` requires the start's initial rolling digest to equal the computed genesis, each record's rolling digest must equal the expected next value, and `finish` requires the end's next record and final rolling digest to match. Presentation events are accepted and excluded.

Because game identity and display metadata are outside this digest, the same game re-saved under a new UUID (a recovered prefix, for example) keeps a comparable simulation digest.

## Compatibility identity (RCI3)

The identity envelope is the replay-side carrier for a complete simulation compatibility identity. It is 204 bytes:

| Field | Size | Notes |
| --- | --- | --- |
| magic | 4 | `0x33494352`, the bytes "RCI3" |
| envelope version | 2 | 3 |
| reserved flags | 2 | zero |
| payload length | 4 | 192 |
| identity | 192 | schema version, protocol version, profile id, executable SHA-256, executable size, PE timestamp, content manifest schema version and flags, simulation root, validation root, entry count, required entry count, state schema id, mod simulation id, timing profile id, reserved |

The envelope does not depend on the container. A later container revision can place the same bytes elsewhere and keep one parser and one comparison rule.

Status is never serialized as a byte:

- `Attested`: a valid V3 envelope, by construction.
- `LegacyUnattested`: created only by a parser that already knows its source predates the envelope (every V1 file, and any V2 file without the identity feature bit). It carries no partial legacy fields, because partial information must not be mistaken for attestation. Such files can be inspected but are not eligible for injection-backed playback.
- `Invalid`: anything else. Decode has no legacy fallback. A truncated or malformed envelope resets to Invalid and is never downgraded to a harmless legacy replay.

Decode statuses: `NullInput`, `WrongLength`, `BadMagic`, `UnsupportedVersion`, `NonzeroReserved`, `InvalidIdentity`.

### Comparing a recording to the local install

`evaluateReplayCompatibilityIdentityV3` compares a recorded envelope with the local runtime identity and returns one of:

| Decision | Accepted | State proofs binding |
| --- | --- | --- |
| `Exact` | yes | yes |
| `LegacyContentRootMembership` | yes | yes |
| `SupersededStateSchema` | yes | no |
| `LegacyUnattested` | no | |
| `RecordedIdentityInvalid`, `RuntimeIdentityInvalid`, `IdentityMismatch` | no | |

Rules:

- The comparator is the one used for the peer handshake, and one of its fields does not belong to a file: the protocol version names the wire dialect of a live session, and playback speaks no wire. The local protocol version is replaced by the recorded one before comparing. Holding a recording to the current protocol version would orphan the whole library on every protocol bump. Everything that can change the simulation is still compared: executable SHA-256 and size, content roots and counts, state schema, mod simulation id, timing profile. A replay may hold no PE timestamp, or a different one, and still match.
- Two differences are allowed, because in both what moved is how a proof is written and not the simulation it describes:
  - a state schema this build has superseded (the set of bytes hashed into a per-frame proof changed);
  - the content-root rule (which files are folded into the two roots, and the version number that labels the rule). The rule narrowed to `.chr` files. The `.chr` bytes are the same, so the recorded simulation is the same.
- The two allowances must be tried together. The comparator reports only the first field that differs, so applying one allowance, fixing that field, and then stopping at the other refuses a recording that needs both.
- Only recognised values may be substituted. An unknown state schema or an unknown manifest version could come from a fork that hashed something else, and matching digests under an unknown rule is a coincidence, not a proof.
- After substitution the whole comparison must come back clean. Nothing is waived field by field. A recording that also differs in a real way (a different executable, for example) is still refused however many recognised labels it carries.
- The legacy roots are supplied by the caller (`LegacyContentRootsV3`), because this layer reads no filesystem. They are recomputed from the local installation as it is now, so different character data still fails. If they could not be computed (`valid == false`), no fallback is attempted. That is not a licence to skip the check.
- The manifest schema version is substituted together with the roots, because it names the rule the digests obey. There are two spellings to try: the current roots under the old version label (recordings exist with current roots and the old label), and the roots recomputed under the old membership.
- A superseded state schema means the recorded per-frame proofs cover different bytes than this build produces. Playback still compares and logs them but must not call the result verified. A content-rule difference does not touch a state hash, so its proofs stay binding. When both apply, the weaker guarantee wins and the decision is `SupersededStateSchema`.
- The legacy-roots fallback is for playback only. A live session never passes it: two peers meeting now both prove under the current rule.

State schemas v1, v2 and v3 are superseded and v4 is current. Every schema id must stay distinct, or one generation's recordings would claim another's proof rules.

## Simulation contract

`ReplaySimulationContractV2` holds the schema identifiers for the first independently bootable replay contract. They are schema identifiers, not wildcards: changing any named projection, bootstrap or event rule needs a new identifier and a new runtime compatibility generation.

Each id is FNV-1a/64 over a domain string. The spelling of the string is part of the contract.

| Id | Domain string |
| --- | --- |
| state region schema | `qoh99-se-state-region-schema-v2:gameplay+frontend+fpu+virtual-audio` |
| state hash projection | `qoh99-se-state-hash-projection-v2:frontend-or-gameplay+fpu+virtual-audio` |
| state hash algorithm, first | `qoh99-replay-state-hash:fnv1a64-le-v1` |
| state hash algorithm, current | `qoh99-replay-state-hash:block64-le-v1` |
| bootstrap schema | `qoh99-se-match-active-direct-boot-v1` |
| event schema | `qoh99-se-replay-events-v2:game-start+round-start+round-end+game-result` |
| terminal result schema | `qoh99-se-replay-terminal-result-v2:exclusive-end+presentation-ack` |

The compact action domain version is 1.

### State hash algorithm

This field says which primitive produced the per-frame state proofs in a file. Unlike the other ids it is not a single value a file must match. The runtime keeps every algorithm it has ever written and plays each file with the one it was recorded with. The check is "do we still know how to compute this", not "is this what we write today".

- The first primitive is byte-at-a-time FNV-1a. It cost about 1.15 ms per full-state pass on this 32-bit target and a frame takes two passes, which was 13 to 19 percent of the 16.5 ms frame budget.
- The current primitive (block64) hashes the same bytes under the same projection in four independent 32-bit lanes.
- `kReplayStateHashAlgorithmIdCurrent` is what this build writes into new recordings. It must name the primitive that `RollbackManager::kHashAlgorithmCurrent` actually computes. A disagreement would stamp every new file with a false statement about its own contents.
- `replayStateHashAlgorithmSupportedV2` lists what this build can still verify. Never remove an entry: every recording that used it would become unwatchable.

`replayContractAgreesForPlaybackV2` compares a recorded contract to the local one. Every field is compared for equality except the state hash algorithm, which only has to be supported. It does this by normalizing a copy and comparing whole structs, so a field added to the contract later is compared by default. Comparing the algorithm for equality refuses every older recording at the playback handshake even though the compatibility gate let the file through.

### Qualified executables

The contract layer knows two game executables, the November and the December builds, as literal SHA-256 digests. A contract is built only for one of them. This is not an admission decision: the caster's installation gate and the DLL's host-image gate both run earlier and refuse an unqualified build by themselves.

The digests are literals here instead of being read from the generated profile table, because `qoh99_replay` is a leaf library with no dependency on the RE model. The cost of the duplication is drift, and a test compares this table with the generated one (`test_build_signatures.cpp`, `ReplayContractDigestsMatchQualifiedProfiles`). Index order in the table has no meaning.

If a qualified build is missing from this table, its recordings get a contract that can never be rebuilt, and its own browser shows every one of its files as "Game not set up".

`nativeBuildIdentity` is the first eight digest bytes read in display order. It is a compact label only. The executable SHA-256 stays the authority. It is derived from the actual executable, so each build labels itself. For November the derivation must reproduce the constant `kSeNativeBuildIdentityV2` exactly, and a test pins that. If it stopped matching, every November replay on disk would stop matching the runtime that recorded it.

`makeSeSimulationContractV2` returns an empty contract when the runtime simulation id is zero, the executable is not qualified, or the content manifest root is all zero. The content manifest root comes from the caster's path-normalized game-content scanner. It must describe the current installation and must never be synthesized from the executable alone.

## Character catalog

`CharacterCatalog` is the versioned roster catalog used by the writer, the parser's compatibility gate and the browser. Every id, label, raw token, grid byte and alternate mapping is derived from the fingerprinted executable. Nothing in the tables may be edited from memory, a player guide, a wiki or an installed asset folder. Known guide errors: its top-left cell is wrong, its "H row" is really the hidden eighth column, and its alternate epithets vary. Guide spellings go in the alias list and never in the entry table.

Rules:

1. The resolved native character id is the roster identity. Cursor cell and alternate flag are selector proof only.
2. Identity is numeric and catalog-versioned. A replay never carries a display string, a path or an icon key that a reader would trust as identity. Labels live in the catalog, keyed by id.
3. Aliases are a search convenience. They never change identity and are not part of the catalog id.
4. Ids 34..36 are internal partner or form actors: Kaede's Edifel partner, Mizuho's Kanako partner, and the Komode Serika alternate-form clone. They are never roster participants, never selector entries and never catalog entries. Selectable Kanako (24) and partner Kanako (35) are different objects.

A different executable build needs its own catalog backed by its own evidence. It must not reuse `forSeBuild()`.

### Selector grid

Three rows of eight columns, row-major, 24 cells. The eighth column is the visually hidden column, not a fourth row. The executable's trailing `FF` is a search sentinel and is not a cell.

```text
 0  1  2  3  4  5  6 | 30
 7  8  9 10 11 12 13 | 32
14 15 16 17 18 19 20 | 33
```

Every base id occupies exactly one cell, so the reverse lookup is unambiguous. The hidden column holds ordinary base cells (7, 15, 23 by cell index), not alternates.

### Entries

34 selectable ids, 0..33. The raw token is the executable's own spelling and must not be corrected to the label.

| Id | Label | Raw token | Notes |
| --- | --- | --- | --- |
| 0 | Saori | Saori | |
| 1 | Mizuho | Mizuho | |
| 2 | Ruriko | Ruriko | |
| 3 | Hatsune | Hatune | |
| 4 | Kaede | Kaede | |
| 5 | Azusa | Azusa | |
| 6 | Chizuru | Chizuru | |
| 7 | Mizuki | Mizuki | |
| 8 | Akari | Akari | |
| 9 | Serika | Serika | |
| 10 | Tomoko | Tomoko | |
| 11 | Shiho | Siho | |
| 12 | Aoi | Aoi | |
| 13 | Yuki | Yuki | |
| 14 | Serio | Serio | |
| 15 | Multi | Multi | |
| 16 | Kotone | Kotone | |
| 17 | Lemmy | Remy | |
| 18 | Rio | Rio | |
| 19 | Ayaka | Ayaka | |
| 20 | Rina | rina | |
| 21 | Young Akari | o_akari | alternate of 8 |
| 22 | HM-12 | m_multi | alternate of 15 |
| 23 | Demon Chizuru | o_chizuru | alternate of 6 |
| 24 | Kanako | kanako | alternate of 1 |
| 25 | Komode Serika | c_serika | alternate of 9 |
| 26 | Arrange Shiho | s_siho | alternate of 11 |
| 27 | True Heroine Kotone | s_kotone | alternate of 16 |
| 28 | LF'97 Aoi | LF97_aoi | alternate of 12 |
| 29 | Badness Hatsune | H_Hatune | alternate of 3 |
| 30 | Tiria | Tiria | hidden column |
| 31 | Rapid Ayaka | R_Ayaka | alternate of 19 |
| 32 | Corin | Corin | hidden column |
| 33 | Yoshie | Yosie | hidden column |

Search aliases: Hatune (3), Chitzuru (6), Siho (11), Remy (17), Yosie (33), Thiria (30), Comede and Comode (25), HMX-12 (15, the guide's spelling of base Multi).

### Alternate mapping

There are exactly ten Stand alternates. The forward mapping takes a base id and the alternate flag. With the flag clear the base id is returned unchanged. With the flag set the alternate is returned if one exists. An ordinary cell has no alternate and ignores Stand; it does not fall into a neighbouring id. Alternates do not chain.

The inverse mapping takes a resolved id back to its base cell id and the flag. Random select uses it: it picks among all 34 resolved ids, inverse-maps to a base cell and sets the selector flag. Unknown and internal ids have no inverse.

### Lookups and verification

- `find` returns null for an unknown id, including `0xFF` and the internal ids.
- The display label of an uncatalogued id is exactly `Unknown character #N`. A future or modded id is displayed, never used to index outside the catalog. An internal or inactive id reaching the label lookup is an upstream bug, and showing it verbatim is what makes the bug visible.
- A selector proof verifies when the cell's base id, resolved with the proof's alternate flag, equals the stored id. A cell outside 0..23 or a flag that is not exactly 0 or 1 is rejected, not normalized. A set flag on a cell with no alternate is a reachable native state (Stand plus confirm resolves to the same id and the flag is stored), so it verifies.
- Search is a case-insensitive ASCII substring match over label, raw token and aliases. An empty query matches every known id. An unknown id matches nothing.
- Out-of-range enumeration returns a static inactive placeholder instead of reading past the table.

### Catalog id

`catalogId()` is written into the simulation contract as `characterCatalogId` and compared before playback may simulate. It is FNV-1a/64 over:

```text
domain string "qoh99.se.character-catalog.v1", 0x1F,
cell count, all grid bytes, 0x1F,
entry count,
per entry in table order:
    id, baseId, flags (bit 0 hidden column, bit 1 stand alternate),
    label bytes, 0x1F, raw token bytes, 0x1F
```

The `0x1F` terminator keeps ("ab","c") and ("a","bc") from producing the same bytes. The domain string keeps the value apart from any other FNV-1a value in the codebase and pins the derivation: changing the derivation means changing the string.

Editing any id, label, token, flag, base mapping, grid byte or the entry order changes the catalog id, and files written against the old content fail closed with `CharacterCatalogMismatch` instead of silently renaming or remapping a fighter. Aliases are not hashed, so adding one cannot invalidate replays. The test holds a golden value: if it changes, catalog content changed, and the right response is to bump the contract deliberately, not to "fix" the constant.

The catalog is a process-wide immutable singleton. The id is computed once on first use and is the same across runs, compilers and machines.

## Stage catalog

`StageCatalogV2` holds the stage identities used by the replay bootstrap. The game keeps a logical stage index (0..27) and an applied background resource id (1..28), and a 28-entry table maps the first to the second. In the supported executable that table is exactly 1..28.

A replay stores the applied native id plus a build-catalogued entry id. It never guesses a logical index from a path and never accepts a bare unverified integer.

- The catalog id is FNV-1a/64 over the domain `qoh99.se.stage-catalog.v1`, `0x1F`, the stage count, then each (logical, native) pair as little-endian 32-bit values.
- An entry id is FNV-1a/64 over the domain `qoh99.se.stage-entry.v1`, `0x1F`, the catalog id, the logical index and the native id.
- These are compatibility identities, not security claims.
- `makeIdentity` produces the only `StageIdentityV2` accepted for this build catalog. `validateIdentity` is the strict gate: verified must be true, the native id must be in the table, and the entry id must match that exact entry.
- Lookups by native id walk the table instead of computing `native - 1`. The table is identity-shaped today, but another qualified build may not be.
- Inversions leave their output untouched on failure. Out-of-range enumeration returns an inert entry.

## Writing a file

Both writers follow the same publication policy.

- The stream is built in memory. No filesystem object exists while the game is still being recorded. This keeps the replay root free of active or partial files, and a power loss or process kill cannot leave a partial replay.
- No `.part` file is ever created.
- The file is created only in `finalize`, after the footer exists, with create-new semantics. On a name collision the writer tries the next suffix. Two casters that pick the same second get two files, and neither loses.
- A previous replay is never deleted or replaced to make room for a name. Reaching the attempt limit is `NameExhausted`. It never becomes "overwrite the existing file".
- A failed or abandoned recording is disposable. Its in-memory bytes are dropped, the sink is closed and asked to discard, and nothing is published.
- Every record is re-encoded through the shared codec before it is accepted, and the prefix and each chunk header are decoded back before they are committed. An out-of-range mask, count, string or lane shape fails the recording here instead of producing a file the parser would later reject.

### File names

`buildBaseName` produces `YYYY-MM-DD_HH-MM-SS_<token>_<XXXXXXXX>` in local time. The token is the caller's name hint. The hint is untrusted display metadata, so it is first sanitized for a terminal and then reduced to letters and digits, with each run of other characters collapsed to one `-`. It is capped at 48 characters, trailing dashes are removed, and an empty result becomes `session`. That alphabet cannot express a path, a stream, a wildcard or a switch. The hex suffix is the top 32 bits of the UUID's high half.

On collision the writer appends `_2`, `_3`, ... up to `maxNameAttempts` (default 64). The file's identity is the UUID and the digest, never the name.

### Configuration

`WriterConfig`: `rootDirectory` (must already exist and be writable; the caller resolves it before calling begin), `nameHint`, `recordedUnixSeconds` (0 means now; explicit so recordings are reproducible in tests), `flushEveryChunks` (64), `flushEveryMs` (2000), `maxNameAttempts` (64).

Flush is a logical counter only. The stream is memory-backed until finalize, so the flush cadence feeds status and tests and does not touch the disk. The V1 writer forces a logical flush at begin, at every match terminal and at finalize.

### Sinks

`ReplayFileSink` is the byte destination: `createNew` (must fail when the path exists), `append`, `flush`, `close`, `discard`, `renameNoReplace` (must fail when the target exists).

- `Win32FileSink` is the real one. Its rename deliberately omits `MOVEFILE_REPLACE_EXISTING`.
- `MemoryFileSink` is a deterministic fault-injecting sink. It lives in the production header on purpose: the crash-safety claim only means something if the test that proves it drives the same code path as the shipping writer. Its faults: fail the append that would pass a byte count (models a volume filling mid-chunk, and writes the partial bytes up to the limit), fail create, fail flush, fail rename, and a list of paths that already exist.

On publish, a `createNew` failure reporting `DiskFull`, `AccessDenied` or `RenameFailed` is fatal. Any other create failure is treated as a name collision and the next suffix is tried.

Writer errors: `AlreadyOpen`, `NotOpen`, `Finalized`, `RootUnusable`, `NameExhausted`, `CreateFailed`, `WriteFailed`, `FlushFailed`, `RenameFailed`, `DiskFull`, `AccessDenied`, `InvalidRecord`, `LimitExceeded`, `WrongOrder`.

### V1 writer

Call order: `begin` (prefix and manifest), `writeSessionStart` (must be chunk 1), then `writeMatchStart`, `writeInputBlock`, `writeEventBlock`, `writeMatchEnd` as the session runs, then `finalize` (SessionEnd, FooterIndex, publish).

Ordering rules it enforces (`WrongOrder`):

- A match start sits at the timeline head, has a new id and a higher ordinal than every earlier match, and may only depend on a match already seen.
- An input block starts at the next expected frame.
- Events in one block share one match id, are ordered, are not ahead of the timeline head and not behind the last written event.
- A match end closes the most recently opened match, and its last frame lies inside the match and the written timeline.
- `finalize` refuses while a match is still open. That keeps a footer from claiming a complete set the timeline does not contain.

The footer is built in three steps: encode a draft with the digest zeroed (its length is final, because the digest is a fixed 32 bytes); hash the footer header with its two CRC words zeroed and the draft without its last 32 bytes; re-encode with the real digest and commit. The footer's rolling digest is the session terminal's value, not a fresh one, and the parser cross-checks the two.

`writeTerminalAndAbandon` appends the session terminal for validation and then discards the recording. Abnormal or unfinished V1 recordings are not published.

### V2 writer

`begin` validates the whole opening composite (manifest, start, tick zero) before anything is staged, then writes prefix, manifest, the identity chunk if one was supplied, the start, and tick zero.

- Production recording uses the overload that takes the launcher-preflighted identity envelope. It sets the identity feature bit and binds the identity to this game before frame zero is accepted.
- The overload without an identity exists only for recovery and inspection paths where no complete historical identity exists. It writes a pre-identity V2 file that playback classifies as unattested.
- Feature bits: FourPlayer when the active fighter mask uses slots 2 or 3, CpuFighters when cpuMask is nonzero.

`append` validates a tick against the running timeline validator and the canonical digest before committing it.

`finalize` takes an end bundle. Every terminal reason uses the same sealing transaction. The writer recomputes the canonical game digest and refuses an end record whose digest is zero or does not match. It then writes the final tick (if any), the GameEnd chunk and the footer, and publishes.

`makeAbnormalEnd` builds, without writing, a truthful terminal for exactly the tail the writer has accepted: no winner, the last post-state hash, the current rolling digest and the matching canonical digest. The caster uses it when it observes a pipe or process teardown.

`abandon` is for storage or protocol failure only and discards the in-memory stream.

A fault injector can be installed for tests. Returning true injects a failure just before the named stage: `CreatePart`, `Prefix`, `Manifest`, `CompatibilityIdentity`, `Start`, `InitialEvents`, `InitialFrame`, `TimelineEvents`, `TimelineFrames`, `GameEnd`, `Footer`, `Flush`, `Close`, `Rename`, `CommitAck`. The `CreatePart` and `Rename` stage names remain as injection boundaries even though publication is now a single create-new write of the final `.q99r`.

## Reading a file

### Opening

`isSafeReplayPath` is a syntactic gate: non-empty, at most 32768 characters, no NUL, no `*`, `?`, `|`, `<` or `>`, no `:` except the one after a drive letter (that is how an NTFS alternate data stream is addressed), and no `.` or `..` component in either separator form. The real containment check, comparing the canonical absolute path to the configured root, is done by the caller.

`FileByteSource` opens with `FILE_FLAG_OPEN_REPARSE_POINT`, which returns the link itself instead of following it. The attributes are then read from the handle, so a symlink or junction cannot be swapped in between an attribute query and the open. A reparse point or a directory is refused. A file over 512 MiB is refused at open.

A byte source must either fill the whole requested span or fail. A short read is never accepted. `MemoryByteSource` counts its read calls so tests can prove the parser streams instead of loading the file whole.

`FileIdentity` (volume id, file id, size, modified time) is captured with the open handle. A later state-changing action re-queries it and can prove it still operates on the file that was scanned. This closes the check-then-use race between a scan and a delete. `sameFile` compares volume and file id. `unchanged` also compares size and modified time.

### Untrusted text

`sanitizeForDisplay` is the only way replay-supplied text reaches a renderer. It validates the input as canonical replay text and replaces every invalid sequence with `?`. That is why no ESC, CSI or OSC sequence can come out of file content.

- One invalid sequence becomes exactly one placeholder. Overlong, surrogate and out-of-range forms are rejected and never normalized into the character they encode, because a decoder that "fixes" them is how escape smuggling gets through a sanitizer.
- The byte limit applies to every append, including the placeholders. A limit that only bounded valid text would let a string of invalid bytes expand past it.
- Truncation lands on a UTF-8 boundary and appends `...`. Room for the marker is made by removing whole characters, never raw bytes.
- It is idempotent on safe text.
- The wide-string overload narrows through the project's UTF-16 layer. Input that cannot be represented (a lone surrogate, an embedded NUL) falls back to a lossy ASCII projection instead of showing nothing.

### V1 streaming walk

`ReplayParser::walk` is the shared core. It never loads a file whole. It holds at most one chunk payload (8 MiB) plus a small read buffer, so a 512 MiB file costs bounded memory. All offset arithmetic is 64-bit and overflow-checked. The walk is reentrant: its scratch records are locals, not static or thread-local, because recovery walks one source while a scan walks another.

Per chunk, in this order:

1. Chunk count limit, then the header fits in the file (`Truncated`).
2. Header decode: sync word, header CRC, field rules.
3. Extent: the payload must fit in the file (`Truncated`, or `IntegerOverflow` if the arithmetic would wrap).
4. The first chunk must be the manifest (`MissingManifest`). This is checked before the sequence rule, so a file whose manifest was removed reports the missing manifest and not a sequence number.
5. Sequence must be exactly the next value. A regression, a repeat or a gap is `SequenceRegression`.
6. Singleton rule (`DuplicateSingletonChunk`), applied before the next position rule. A second manifest where the session start belongs reports as a duplicate, not as a missing session start.
7. The second chunk must be the session start (`MissingSessionStart`).
8. Nothing but the footer may follow the session end (`FrameConflict`).
9. Payload read in slices (64 KiB by default, at most 1 MiB) with a running CRC (`BadChunkPayloadCrc`).
10. Digest update.
11. Criticality: a critical chunk with an unimplemented schema is `UnknownCriticalChunk`. An optional one is marked skipped.
12. Record decode and structural checks, then the visitor callback.

Structural checks by kind:

- Manifest: match id 0 and record count 1.
- Session start: match id 0 and the header's first frame equal to the record's.
- Match start: after the session start; header matches the record; new match id; ordinal increasing; dependency already seen; first frame at the timeline head; at most 4096 matches.
- Input block: after the session start; not empty; starts exactly at the next frame (earlier is `FrameConflict`, later is `FrameGap`); if match-scoped, the match exists and has not ended.
- Event block: every event's match id equals the header's; a named match exists; no event ahead of the timeline head; event frames ordered across the file; each event inside the block's declared range; no RoundEnded after its match ended.
- Match end: header matches the record; the match exists and is still open; the last frame lies inside the match and the observed timeline.
- Session end: match id 0; match count equals the number observed; last frame not ahead of the timeline.
- Footer: the last chunk, ending exactly at end of file; chunk count and match count agree with the walk; then the file digest comparison (`FileDigestMismatch`).

On failure the result names the exact first invalid byte offset, the last valid chunk sequence and the last valid match and frame. That is exactly what recovery needs.

The visitor is called once per accepted chunk with the exact payload span and a decoded view that is valid only during the callback. Returning false stops the walk successfully at that chunk.

Walk options: `decodeRecords` (default true, fail closed), `verifyFileDigest` (costs one pass over the file), `stopAfterSessionStart`, `readChunkBytes`.

### V1 parse modes

| Mode | What it does |
| --- | --- |
| `Metadata` | Prefix, manifest, session start, then the footer located from the tail. No digest check. The input blocks are never read. Used by the catalog scanner |
| `Verify` | Full streaming walk with the file digest recomputed. Records are not retained |
| `Full` | Verify plus retention of the decoded timeline, optionally narrowed to one match id (set-scoped records are always kept) |

Retention budgets are 300,000 frames (about 82 minutes) and 200,000 events. Going over is `LimitExceeded`, never a silently truncated timeline. A caller that wants a partial view asks for a narrower match.

A file that stops exactly on a chunk boundary after the session start parses as a legal incomplete recording with no footer. With `requireFooter` the same bytes are `MissingFooter`, which is what lets the browser say "Incomplete" instead of "Corrupt".

The footer is an index, not an authority. In Verify and Full modes everything it claims is cross-checked against what the walk observed: frame total, match count, and per match the id, ordinal, both offsets, frame range, frame count, round count, winning side mask, bootstrap flag, roster and ownership (`BadMatchIndex`). The footer's rolling digest must equal the session end's (`DigestMismatch`). Because the digest is compared while the footer chunk is being decoded, a tampered footer claim reports as `FileDigestMismatch` before the cross-check runs.

### Finding the footer from the tail

`findFooter` scans a bounded window at the end of the file backwards for the sync word. A hit is only a candidate. It is accepted when the header CRC validates, the kind is FooterIndex, the payload ends exactly at end of file, the payload CRC validates and the footer decodes. A sync word planted in the tail is not a footer.

The window is staged: 8 KiB, then 64 KiB, then the maximum. The maximum is the fixed footer head plus a full 4096-entry index plus one header, about 229,000 bytes. A typical footer is a few hundred bytes, so the common case reads 8 KiB. Keeping this cheap is what makes a metadata scan of 10,000 files responsive.

### V2 reader

`ReplayParserV2` is independent of the V1 parser. It reconstructs tick composites before it accepts any timeline, and runs every tick through the confirmed-timeline validator (see [Replay runtime](Replay-Runtime.md)).

Options: `retainTimeline` (default true), `allowUnsealedPrefix` (default true), `sourceNameEndsInPart`, `collectChunkIndex`, `verifyFileDigest` (default true), `maxRetainedFrames` (300,000), `maxRetainedEvents`. `parseFile` sets `sourceNameEndsInPart` when the path ends in `.q99r.part`, case-insensitively.

Tick assembly:

- A pre-frame event must be for the next record and may not arrive for a frame that is already staged. If a frame is staged, it is committed first.
- A frame must be the next record and must match any pre-events already staged.
- A post-frame event must be for the staged frame.
- A commit validates the tick against a copy of the validator and only then adopts it. With retention on, exceeding the frame or event budget is `LimitExceeded`.
- At most eight events per phase.

The parser stops at the first chunk that fails framing, CRC, sequence, generation or meaning, and records the end of the last valid chunk.

Classification:

| Class | When |
| --- | --- |
| `Sealed` | A footer is present and everything agrees |
| `FooterCompleteRenameFailure` | Same, but the source name ends in `.q99r.part` |
| `UnsealedValidatedPrefix` | No end and no footer, but an independently playable prefix validated |
| `MetadataOnly` | A manifest was read and there is no playable endpoint |
| `Invalid` | Not even a manifest |

Sealed requirements: the terminal was sealed, no tick is left staged, and the footer agrees with the walk on chunk count, frame count (both the end's next record and the frames seen), event count, all four offsets, the game-end offset below the footer offset, the final rolling digest and the canonical game digest (`BadMatchIndex` otherwise). Then the file digest is verified if requested (`FileDigestMismatch`).

A GameEnd without a footer is a failed sealing transaction (`MissingFooter`). It is never treated as an unsealed endpoint.

Unsealed prefix: at end of file or a torn tail, only a fully validated composite boundary is accepted.

- A staged frame that has explicit post-events is complete and is committed.
- Frame zero whose pre-events start with GameStarted and RoundStarted is the atomic begin composite and is committed.
- Any other bare tail frame is dropped. A torn post-event chunk cannot be told apart from a tick that had no events.

The prefix is accepted when unsealed prefixes are allowed and the file has a manifest, a start, the identity chunk if the feature bit requires one, at least one event block, frame zero and at least one committed boundary. The validated byte count is the end of the last committed composite. An unsealed prefix is never promoted to sealed. `structurallyVerified` is false when the walk stopped on an invalid chunk instead of at end of file. `prebufferTooLarge` is set when the frame count exceeds the retention budget.

For every accepted file the parser also records a SHA-256 over exactly the validated byte range. Recovery uses it as provenance.

The compatibility identity starts as `LegacyUnattested` and is upgraded to attested only by a valid identity chunk in the required position. An absent identity is never treated as an all-zero identity.

## Recovery

Recovery never mutates, truncates, renames or deletes its source. It is a pure read of one file and a create-new write of another, so it can be run twice, cancelled or interrupted without making things worse. The current writers never leave a partial file behind, so recovery inputs are files from other sources: older builds, copies cut short, damaged media.

### V1

`plan` is a read-only analysis. It reads the prefix first and separately, because nothing else means anything without it and a bad prefix must not be reported as "zero valid chunks". Then it walks consecutive chunks from the start and stops at the first truncated header or payload, CRC failure, bad sequence, gap, conflict or unsupported critical chunk. Only the fully validated prefix is kept. A stop status of Ok means the source was already structurally complete and there is nothing to salvage.

Classification:

| Class | Meaning |
| --- | --- |
| `Nothing` | The prefix did not validate, or there is no manifest |
| `MetadataOnly` | A manifest, possibly a session start, but no usable timeline |
| `NotBootable` | A valid timeline in which no match declared its own bootstrap, so playback has no frame it may start from |
| `Playable` | Structurally valid and playable through its last complete proof |

`execute` writes the salvaged prefix into a new `.q99r` under the output root.

- Every record goes back through the codec's encoders, so recovery cannot emit a record the parser would later reject. Skipped optional chunks are not copied: re-emitting a payload this reader does not understand would be a false claim of having validated it. The source's footer and session end are never copied.
- If the source left a match open, a MatchEnd with reason `RecoveredPrefix` and no winner is synthesized, so the browser never shows a salvaged match as a clean result. Round counts come from the RoundEnded events seen.
- A `SegmentTerminal` event with reason `RecoveredPrefix` is appended, then a SessionEnd with the same reason, carrying the last validated post-state hash and rolling digest.
- The manifest's source kind becomes `RecoveredPrefix`.
- The recovered file is a new session with a fresh UUID. The UUID is derived from the salvaged bytes: SHA-256 of the domain string `q99r-recovered-session-v1` plus the source digest, first 16 bytes. The same input always yields the same identity, and the domain string keeps it from colliding with a digest used for anything else.
- The name hint is `recovered-<sanitized source base name>`. The source file name is used only for provenance and the hint. It is sanitized and never resolved as a path.
- The original session UUID, file name and digest are returned as `RecoveryProvenance` for the annotation store (see [Replays](Replays.md)). They are deliberately not written into the container, which has no free-form field and must not grow one.

The provenance digest is the SHA-256 over exactly the salvaged byte range. It is not the recovered file's own digest.

### V2

`plan` runs the V2 parser with retention and unsealed prefixes enabled and maps its classification to `Nothing`, `MetadataOnly`, `PlayableUnsealedPrefix` or `FooterCompleteRenameFailure`.

`execute` works only for a playable unsealed prefix. It creates a new sealed file:

- game UUID derived from the validated source range: SHA-256 of `Q99R-RECOVERED-PREFIX-V2` plus the range digest, first 16 bytes, with a fallback so it is never zero;
- generation kept, or set to 1 if it was zero;
- source kind `RecoveredPrefix`, with the series and previous-game metadata cleared;
- an end record with reason `RecoveredPrefix`, no winner, the last tick's round tallies and post-state hash, the validated rolling digest, and a canonical game digest rebuilt from the retained ticks;
- written through the V2 writer's no-identity overload, so the recovered file is unattested.

`finishFooterCompleteRename` is the only operation that moves a source. It applies to a `.part` file that is already sealed: after a fresh strict parse classifies it as a footer-complete rename failure, the file is renamed byte for byte to the name without `.part`, with no replace. The classification and the action remain for such files even though the current writer does not produce them.

## Parse statuses

`ParseStatus` values are appended, never inserted, because existing numbers are what diagnostics and logs already carry.

| Status | Used for |
| --- | --- |
| `Truncated` | The span is shorter than the shape requires |
| `BadMagic`, `BadPrefixCrc` | Prefix |
| `UnsupportedContainerVersion` | A nonzero reserved field, or a container shape this reader does not implement |
| `UnsupportedFeature` | An undefined feature bit, or a known field with an enum value this reader does not implement |
| `BadSyncWord`, `BadChunkHeaderCrc`, `BadChunkPayloadCrc` | Chunk framing |
| `UnknownCriticalChunk` | Chunk kind problems only: unknown kind, zero or unimplemented schema version, criticality that contradicts the kind |
| `UnknownChunkCodec` | Unknown codec id |
| `DuplicateSingletonChunk` | A repeated singleton, or (V2) a singleton out of position |
| `SequenceRegression` | Chunk sequence not exactly the next value, or (V2) event sequence not consecutive |
| `MissingManifest`, `MissingSessionStart`, `MissingFooter` | Structure |
| `LimitExceeded` | A count, length or range over a product limit, a retention budget exceeded, or unconsumed trailing payload bytes |
| `IntegerOverflow` | A checked size or frame computation would wrap |
| `BadActionMask` | An active lane carries a bit outside the compact mask |
| `BadLaneShape` | Any lane, slot, domain or roster shape problem |
| `FrameGap` | An input block does not start where the framing says it must |
| `FrameConflict` | A frame range contradicts itself or the timeline |
| `DigestMismatch` | Footer rolling digest disagrees with the terminal |
| `FileDigestMismatch` | SHA-256 disagrees with the footer |
| `BadEventPayload` | Any problem inside an event record |
| `BadMatchIndex` | Any problem in match segmentation or a footer index. V2 also uses it for identity, generation and footer disagreements |
| `BadUtf8` | A string is not canonical replay text |
| `IoError` | A read or open failed |
| `BadPalettePayload` | A palette block with bad fields or a non-black key entry |

A result also carries the byte offset where parsing stopped (for recovery, the first invalid byte), the chunk sequence, the last valid match id and the last valid timeline frame.

`ReplayTypes.h` also defines the catalog-facing `CompatibilityState` (Exact, Compatible, FileIntact, SimulationVerified, Recording, Incomplete, Recoverable, ContentMismatch, Unsupported, Corrupt) and `CompatibilityReason` enums. How they are assigned is described in [Replays](Replays.md).

## Test invariants

The tests state the invariants the format depends on.

Fixtures (`ReplayTestFixtures.h`):

- Fixtures are produced by driving the real writer through a `MemoryFileSink`. Hand-built golden bytes would let the writer and the parser drift apart while both still passed. Everything is deterministic: fixed UUIDs, fixed timestamps, fixed seeds and a correctly chained rolling digest.
- An event's whole payload is filled in before the digest is advanced. The digest covers the scalars, so patching the payload afterwards produces a chain the recorder host rejects.
- Each lane gets a distinct valid mask, so a collapsed lane is detectable.

Codec and parser:

- Every truncation of a valid encoding fails without reading past the buffer. The tests copy into an exact-sized buffer so an overread lands on heap guard bytes.
- No failing decode writes to the caller's model.
- Re-encoding a decoded model is byte-identical.
- Every byte after the prefix is covered by a header CRC, a payload CRC or the footer digest. A single flipped byte anywhere is noticed.
- Every negative case asserts the specific typed status, not just "not ok", because user-facing messages depend on it. A test that only asserted failure would let the browser start showing "corrupt" for a merely incomplete recording.
- CRC-good but SHA-bad files are caught: a flipped digest byte with a repaired payload CRC leaves every CRC valid and only the SHA-256 disagrees.
- The parser's read counters prove metadata mode never reads the input blocks.

Writer and recovery fault matrix (disk full and quota, access denied, read-only directory, flush and publish failure, power loss at every chunk boundary, two casters choosing a name at once). Every case asserts two promises: existing data is never destroyed (no replay deleted or overwritten, the recovery source byte-identical afterwards), and a failed recording never ends up looking complete. Cutting a stream at any byte, the salvaged length only moves forward, never passes the cut, and always lands on a chunk boundary.

Fuzz (`test_replay_fuzz.cpp`): a deterministic, seeded corpus mutator over every untrusted decoder the caster owns. Fixed seeds, no clock, no threads, so a failure reproduces from the printed seed. The mutations model real corruption and real attacks: a flipped bit, a truncated write, a spliced chunk, a claimed length that does not exist, a planted sync word, a hostile control byte in text. The invariant for every case:

- A rejected input leaves all state and cursors unchanged and the destination as empty as it was.
- The result names a byte offset inside the input.
- No allocation is driven by a length the input merely claimed.
- An accepted mutant is internally consistent, and an accepted header is inside every product limit.
- Partial retention never exceeds its budget.
- A recovery plan's salvaged range is a real prefix of the input, and `Playable` implies a bootstrap and at least one validated frame.
- Sanitized text has no C0 control and no DEL, and a C1 byte appears only as a continuation byte of a validated sequence.

The same file also holds the cross-process IPC agreement tests and the end-to-end recording path test, because it is the one translation unit where both ends of the replay IPC are linked together. `test_replay_v2_contract.cpp` also pins the playback command wire (command kinds, argument domains, the speed ladder, ACK and status round trips). Those wires are described in [Replay runtime](Replay-Runtime.md). The rules those tests pin: the two ends emit identical bytes for the same logical frame; every message type exists on both sides; a truncated header or payload means "not yet" and never a guess; an over-limit length is refused from the header alone; trailing bytes belong to the next frame; a recorder that never sent its manifest never gets a file, however many frames it offers afterwards; a command argument outside its domain is refused, never clamped; and the command layout is pinned field by field, because an append-only wire keeps its offsets.

Test entry point (`test_replay_main.cpp`): the replay-core test binary performs no socket startup. Every translation unit in that target is transport-neutral by contract, so needing Winsock would be evidence of a layering violation. The crash wrapper holds no C++ objects that need unwinding, so the structured exception guard can report an access violation as a test name and code instead of a modal error dialog.

# Spectator protocol

This page describes the spectator wire formats: the direct viewer protocol (QSP), the connected-set publication format (QSP4), the resilient topology control protocol (QSR), the confirmed-record archive, admission grants and the relay adapter.

What a viewer and a source do with these messages (join, buffering, catch-up, waits) is on [Spectating](Spectating.md). The relay tree and its authority are on [Spectator topology](Spectator-Topology.md). The caster-side process that owns the sockets is on [Spectator sidecar](Spectator-Sidecar.md).

## Common rules

- No C++ object layout, packing pragma, native handle or socket address crosses a wire. Every integer is written explicitly in little-endian order, field by field. This includes the compatibility identity: it has a fixed C++ layout for convenience, and the packed object image is allowed only in local same-ABI IPC records.
- Every datagram is bounded, has its own magic that never overlaps a player packet, is scoped to one session, and is checksummed.
- Decoders validate in a fixed order and leave the output untouched on any failure.
- Limits are checked against the declared values before any allocation or copy.
- Unknown enum values, unknown flag bits and nonzero reserved fields are refused, never masked. A field can then grow deliberately and never by accident.
- Hashes and digests are computed over explicit scalar encodings, never over object memory. They detect damage and divergence. They are integrity checks, not MACs.
- Each hash has its own 64-bit domain constant, so a digest of one kind cannot stand in for another.

## The three generations

| Name | Magic | Purpose |
| --- | --- | --- |
| QSP (direct) | `QSP1` | Viewer to source datagrams: handshake, confirmed input batches, acks, terminal proof, set events |
| QSP4 (connected set) | `Q4PI` publication, `Q4DS` descriptor, `Q4FR` fragment | Per-game replay lens over one connected set, used between the game, the sidecar and the save path |
| QSR (resilient control) | `QSR1`, wrapped in a `QTA1` envelope | Control plane of the resilient relay topology |

The direct QSP wire version and the QSP4 connected-set schema are separate numbers. Do not read one as the other.

## Direct protocol (QSP)

Files: [SpectatorProtocol.h](../src/spectator/SpectatorProtocol.h), [SpectatorProtocol.cpp](../src/spectator/SpectatorProtocol.cpp).

### Versions

- Version 5 is current. Hello defines the join-latest flag (`kHelloFlagJoinLatest`) for both initial `--latest` joins (record 0) and on-demand mid-session jump requests from the viewer's current playback record. Reject adds `UnknownViewer`, and `JumpPlan` (type 15) carries the zero-foreign-RAM jump descriptor (with `kJumpPlanFlagMoreRosterSegments` when a return to character select follows the target match) used to enter the latest game in a roster segment without replaying earlier matches. Version 4 datagrams remain decodable for backwards-compatible full-replay viewers.
- Version 4 introduced the complete, immutable compatibility identity (executable plus deterministic content) on Hello and GameStart.
- Version 3 is legacy. It has a stable random viewer identity, an explicit wrap-safe handshake generation on every control message, the header sequence used as an anti-replay window, Detach, Migrate and Heartbeat. It has no content identity.
- A version 3 datagram can be decoded for diagnostics and recovery. Its parser is kept separate. The decoded header is marked `compatibilityIdentityAttested == false`. Callers that do live admission must reject such a header before applying any stream state. A version 3 Hello carries only the legacy 56-byte prefix.
- The terminal message has carried a true post-tail state proof, echoed in TerminalAck, since version 2.

### Framing

- Header: 56 bytes. Datagram ceiling: 1200 bytes.
- Decode order: bounds, magic and version, type / direction / role / header / length, session / epoch / cookie, CRC, strict payload validation.
- The CRC is CRC32 computed with the CRC field treated as zero. It detects damaged datagrams and is not authentication.
- The 128-bit session cookie is an off-path capability: it keeps out senders who never saw the session. Every viewer holds it, so it authenticates nothing per viewer. Per-viewer admission belongs to grants (below).
- Generic framing still validates the full payload shape. A caller cannot emit a known message type with a malformed body.
- Each message type has one legal direction and one legal sender role.

### Message types

| Value | Type | Direction | Purpose |
| --- | --- | --- | --- |
| 1 | Hello | viewer to source | Open or resume a stream |
| 2 | GameStart | source to viewer | Immutable match descriptor plus the resume point chosen for this viewer |
| 3 | InitAck | viewer to source | Confirms GameStart |
| 4 | ConfirmedInputBatch | source to viewer | Contiguous confirmed records |
| 5 | Ack | viewer to source | Cumulative record and event cursor with chain digest |
| 6 | Terminal | source to viewer | Sealed tail and post-tail state proof |
| 7 | TerminalAck | viewer to source | Echo of the verified proof |
| 8 | Reject | source to viewer | Typed refusal |
| 9 | Detach | viewer to source | Authenticated capacity release |
| 10 | Migrate | viewer to source | Authenticated endpoint migration |
| 11 | Heartbeat | source to viewer | Cheap liveness and status |
| 12 | reserved | source to viewer | Never sent; decoded and dropped |
| 13 | reserved | source to viewer | Never sent; decoded and dropped |
| 14 | SetEvent | source to viewer | Batch of typed set / match / session events |
| 15 | JumpPlan | source to viewer | Fixed 72-byte jump descriptor (target record, event index, chain digest, pre-state hash, RNG seeds, arena and BGM track) for joining the latest game |

Reject reasons: GameUnavailable, ResumeMismatch, ContractMismatch, CapacityReached, InvalidRequest, ArchiveUnavailable, GrantInvalid, GrantExpired, MigrationRejected, RateLimited, UnknownViewer.

An unknown-viewer `InitAck`, `Ack` or `Migrate` queues a rate-limited `Reject(UnknownViewer)` so an evicted or restarted viewer detects the mismatch immediately instead of waiting for its idle timeout. `Detach` and `TerminalAck` do not emit `UnknownViewer` rejects, and a viewer that has already verified `Complete` ignores late `UnknownViewer` rejects.

Terminal reasons: MatchEnded, SourceStopped, Superseded, ProtocolFailure.

### Source phase

The source states its lifecycle explicitly. "No inbound traffic" is never a substitute for one of these.

| Phase | Meaning |
| --- | --- |
| Waiting | The authoritative start has not been published yet |
| Active | Publishing confirmed records |
| Paused | Simulation held; the archive is not growing |
| (value 4) | Reserved; never sent |
| Sealed | Archive immutable, tail still being delivered |
| Draining | Sealed and retiring the last viewers |
| Retained | Post-game retention window |
| Expired | Retention window elapsed |
| Failed | Archive or protocol failure |

An idle or paused source must still answer with a Heartbeat. Silence is indistinguishable from link loss, and a viewer that hears nothing churns resume generations. The Heartbeat also carries the current match id from the set index (0 before the first MatchStarted). Its `checkpointRecord` field is always sent as 0.

A viewer that is still draining a backlog also receives Heartbeats, at the same interval, so it knows the source frontier while it catches up. These are sent only from packet budget left over after the data pass: they never take a slot from records or events, so a source whose budget is saturated by backlogged viewers sends them none until there is room. A caught-up viewer's Heartbeat comes from the control share as before.

### Header sequence window

The header sequence is an anti-replay window, 64 entries wide, over a wrap-safe 32-bit serial space.

- Bit 0 of the mask is the highest sequence seen; bit N is `highest - N`.
- A mask of zero means "nothing observed yet". The first admitted sequence sets a bit, so the window never returns to that state.
- A new sequence is admitted and recorded. An exact duplicate, a replay inside the window, and a sequence older than the window are refused.
- A backfill inside the window is admitted once.
- A jump wider than the window clears it.
- Comparison uses the signed-difference idiom, so a stream that wraps through the top of the range keeps working. A difference of exactly half the serial space is ambiguous and is treated as older. The code avoids negating that boundary because it would be signed overflow.

Consequences that callers rely on:

- A duplicated datagram carries no new information and is dropped before processing.
- A retransmission is a new datagram with a fresh sequence and the same body. A Hello or GameStart re-sent that way stays idempotent. A re-sent GameStart can arrive behind records sent after it; it repairs a lost InitAck and does not rewind or fail the proven prefix.
- A late copy of the original Hello does not rewind the source's highest-sent frontier. If it did, the viewer's next valid cumulative ack would look like a future ack.
- The caster's spectate preflight and the injected runtime share one viewer identity and one generation, so they share one sequence space. The runtime starts at the preflight's next sequence (`ViewerConfig::initialSequence`). A runtime that restarts at 1 has its Hello and every InitAck dropped as replays, misses the handshake deadline, and its one-use grant is spent.

### Viewer identity and generation

- A viewer has a stable random identity. Each handshake generation of that identity has a nonce.
- The nonce is derived from (viewer id, generation) alone and is never zero. A migration names a new generation without negotiating a new random token, so both peers must derive the same value. Carrying the nonce on the wire lets a source reject a nonce that does not belong to the named pair without holding prior state.
- A delayed Hello from an old generation is ignored. It does not refresh liveness and no reject is queued for it.
- A bare Hello from a new endpoint never moves a live identity. Only Migrate does.

### Hello

Hello names the viewer identity and generation, the full compatibility identity, and a resume cursor:

- `resumeRecord`: next record needed. `resumeEvent`: next set event needed.
- The resume digest is the shared chain digest after records `[0, resumeRecord)` and set events `[0, resumeEvent)`. Records and events share one chain, so a cursor is complete only when both halves are named.
- Flags: bit 0 is reserved. A source accepts it and ignores it, and a viewer never sets it. Unknown bits are refused.
- The legacy scalar simulation-contract marker is a bundle discriminator. It does not replace the compatibility identity.

A source checks the archived game's descriptor, not only the peer's local compatibility, before it creates a viewer slot. A retransmission cannot replace the stream's compatibility identity after the game epoch has begun.

### GameStart

GameStart carries the immutable match descriptor and the resume point selected for one viewer.

- The descriptor is fixed for one game epoch. It feeds both the initial digest and the game-start fingerprint.
- The viewer nonce, viewer id, generation, resume record and resume digest are per viewer and are not part of the fingerprint.
- Layout: 56-byte header, 280 fixed bytes, then metadata. Metadata is at most 512 bytes. There is no truncation path: a GameStart that does not fit one datagram is refused. If the metadata ceiling is raised, the GameStart encoder must be re-checked against the datagram ceiling.

### Ready metadata

GameStart metadata is a typed block describing the deterministic start. Its codec lives in the protocol so version, size, constants and peer values can be validated strictly.

- Magic `QNP1`, version 5, 224 bytes: an 80-byte fixed scalar block plus four lanes of a 4-byte code page and a 32-byte name.
- Fixed block: magic, version, seeds, selector, phase, four literal contract constants, bootstrap hash (64-bit), four match-config words, VS row, CPU mask, four route bytes, active lane mask, active slot mask, roster-epoch low byte, one reserved byte.
- Offsets: VS row 64, CPU mask 68, route 72..75, active lane mask 76, active slot mask 77, roster epoch low 78, reserved 79, code pages 80..95, names at 96, 128, 160 and 192.
- The phase must be the initial phase value. The player source opens its archive only at the held main-menu rendezvous. A viewer started at any other phase can overshoot that one-way barrier and wait forever.
- Four-lane team model: VS row (0..5), CPU ownership mask (4 bits), the native fighter-slot to logical-source route (four entries), the active lane mask (bit N: lane N carries an action value and a name) and the active slot mask (bit N: native fighter slot N participates). These are canonical start state, not presentation. Lanes for P1 and P2 always participate. A route entry must be in range and must not point at an inactive lane.
- The roster-epoch low byte detects a stale character or palette roster without widening the fingerprint-bound block.
- Names are presentation only but sit inside fingerprint-bound metadata. A named lane holds the canonical display form: 1 to 20 bytes, NUL terminated, zero padded, with no leading, trailing or repeated spaces, no ASCII controls and no `|`. An inactive lane is entirely absent: all 32 name bytes and the code page are zero.
- Name validation does not depend on the viewer process's current code page and does not assume both peers share one.

### Confirmed records and batches

- One record holds both players' confirmed inputs for one frame. A half-confirmed frame cannot be represented.
- Records carry only canonical fighter masks. Physical provenance and unknown bits never enter the archive wire. Unknown P1 or P2 input bits are rejected independently, not masked.
- A record's `stateHash` proves the state before that record is applied.
- A batch holds at most 32 contiguous records.
- The batch's base digest is the shared chain digest immediately before `startRecord`, after every set event that sits on that boundary. A batch never spans an event boundary, so one base value is exact for the whole batch.
- The batch states how many set events must already be applied before `startRecord`. The receiver refuses to fold a record into the chain until it holds them. This makes a dropped event detectable instead of producing a silently diverged digest.
- A decoded batch must fold exactly onto its declared base.

### Set events

Typed set, match and session lifecycle events are delivered in band and in emission order. They are folded into the same rolling digest chain as confirmed records, so a dropped, reordered or inserted event breaks the chain exactly like a tampered record.

- Wire size per event: 96 scalar and roster bytes plus a 64-byte colour variant. The colour bytes are meaningful only for a PaletteSelected event and are zero for every other kind. Any other event carrying colour bytes is refused, so they cannot become a side channel.
- Batch: 24 fixed bytes plus a contiguous run of events. The maximum events per batch is derived from the datagram budget (7 at the current event size). It is not a chosen number: a hand-picked count that stops fitting makes the encoder refuse every batch and delivery drops to zero events.
- The batch's base digest is the chain digest immediately before `startEvent`. The receiver verifies the whole batch folds onto the chain it already holds.
- A batch folds event onto event with no record in between, so it can only hold events that sit on the same record boundary. The archive ends a batch at the first event with records before it. A set whose events are a game apart is delivered one boundary per batch. A batch that mixed boundaries cannot be encoded, and the source would send no event at all.
- The source sends a new event only when its record boundary is inside the viewer's record send window (acknowledged record plus the window). A late joiner therefore receives each event together with the records around it, and its pending-event buffer (256 events) is never filled by events from games it has not reached. Event repairs are not windowed.
- Every wire event carries its derived chain digest. The decoder rejects a batch whose digests do not fold, so a fabricated position is refused.
- An event is published at the current confirmed boundary. An event above or below the confirmed frontier is refused.
- Assertions carried by events are proofs a viewer must reach independently. They never force a scene transition.
- A partial roster is refused: independently ordered per-player selection events could describe a state that never existed. A selector-proof bit outside the slot mask is refused.
- Ending a match that never started is an ordering violation. Pause is authoritative and cannot be repeated.
- DelayChanged is presentation metadata. It does not change the confirmed actions a viewer applies, but it does advance the chain.
- A palette event is legal only inside the match it names, for a single slot, with a variant the selector can produce. With no match open it is refused. Naming a different match than the open one is refused. After the match closes, a late palette for it is refused. Colour entry 0 stays black (the transparent key). These rules stop a set of several games from showing a fighter in another game's colours.

The event kinds, the per-match index and seek-by-match live in the set archive; see [Spectating](Spectating.md).

### Ack and repair

- Ack is cumulative: next record, next event, and the chain digest at that pair.
- Receiving and acking the archive is not completion; see Terminal below.
- GameStart establishes both the one-shot InitAck and the cumulative ack heartbeat, even when no further input batch is needed. While playback lags, or a resumed tail is idle, the established cumulative ack keeps the source slot alive without a new Hello.
- A duplicate InitAck outside the handshake phase is valid but useless. It is refused and does not extend the slot.
- Repair is driven by the retransmission timeout (RTO) and by repeated cumulative acks that prove no progress.
- Being caught up does not age a hole that does not exist. The first publication after an idle period opens the outstanding interval at that time, so stale idle time cannot cause an immediate repair.
- After a repair, another repair is rate limited until one full RTO after the previous one, even while publication continues.
- The per-viewer budget on a live source leaves room for one packet per turn. A due repair takes it ahead of fresh records; the fresh record stays queued for the next turn. A steady stream of newer records therefore cannot postpone the repair of a lost batch until the send window fills.
- The same rule holds for events: at the RTO, a proven event gap owns the control opportunity even when a newer event was just published. Sending newest first would leave the viewer unable to fold its pending suffix.
- An ack whose (record, event) pair is not a chain position the source can reproduce cannot verify. This happens when a viewer loses one set event: later records pile up unapplied and its cursor names a pair the source never produced. The source does not discard such an ack. It arms repairs from the ack's cursors without letting them advance anything, so the missing event is repaired and the held records fold in behind it.

### Terminal and TerminalAck

- Terminal names the sealed tail by both cursors. A set event emitted after the last record still advances the chain.
- Terminal carries the canonical state after applying records `[0, nextRecord)`. This is distinct from the last record's `stateHash`, which proves the state before the last record. Adjacent records can cross hash profiles, so only the final post-state is compared with the proof.
- The viewer acknowledges Terminal only after playback has applied and verified the final record. TerminalAck echoes the verified proof. An ack with the right cursor, digest and reason but another state does not retire the slot. A viewer that produced a different final state fails instead of acknowledging.
- A Terminal cannot hide already buffered evidence of a longer tail.
- After Terminal, the receive side is self-contained. The relay may close immediately after forwarding it; playback completes normally and auto-resume is a no-op.
- The retirement reason outlives the slot, so an operator can tell a clean completion from a deadline retirement.
- Equal-cursor ack heartbeats refresh transport activity, so the idle timeout never retires a viewer that stops at the sealed tail without finishing playback. Only the bounded terminal-ack deadline does.

### Detach

Detach releases one capacity slot immediately. Without it a closing viewer leaves a ghost until the idle timeout.

- The sender proves it holds the stream prefix it claims (`nextRecord` and digest), so an off-path forgery cannot evict a healthy viewer.
- One exception: a source can create a slot awaiting InitAck before its GameStart reaches the viewer. That viewer holds only the capability and a zero resume marker. That exact zero marker retires the provisional slot, which is what a direct-to-relay fallback needs after a lost GameStart. Once InitAck has established streaming, a Detach must prove its prefix again.
- A duplicate relay Detach is idempotent and does not rewrite the reason.

### Migrate

Migrate moves a live identity to a new endpoint: a NAT rebind, a new local port, or a new process that owns the same identity.

- The old generation must name the source's current generation. The new generation must be strictly newer.
- The resume cursor and digest must match the archive exactly.
- The message has room for a grant id and MAC, for deployments that require cryptographic admission and not cursor proof alone.
- The old endpoint is retired only when the genuine migration is accepted. Traffic from it afterwards is an endpoint mismatch, not a second viewer.
- A spoofed copy with a wrong digest from a third endpoint changes nothing.
- The migrated stream resumes at the proven cursor with no history lost.
- A migration flood is rate limited.

### Reserved message types

Types 12 and 13 are reserved. The datagram codec still validates their payload shape. A viewer drops one before its anti-replay window: it changes no state and keeps no bytes. A source never sends one. A viewer never receives game state from the network; it starts each set at its first frame.

### Hash domains

`QSP-NONC` (generation nonce), `QSP-INIT` (initial digest), `QSP-STAR` (game-start fingerprint), `QSP-FRAM` (frame/chain digest). The PE timestamp is kept in the serialized identity for forensic support and is not part of the compatibility or stream projection.

## Archive

Files: [SpectatorArchive.h](../src/spectator/SpectatorArchive.h), [SpectatorArchive.cpp](../src/spectator/SpectatorArchive.cpp).

The archive is a thread-safe, immutable store of atomic P1+P2 confirmed records. Viewer state never takes part in publication.

### Publication rules

- Record indices and timeline frames are contiguous. `record.record` must be the next index and the timeline frame must equal `firstTimelineFrame + record`.
- The rolling digest on a published record may be zero (the archive derives it) or the exact expected value. The caller gets the canonical stored record back.
- An exact duplicate is idempotent. A gap or a conflicting duplicate is rejected before any mutation. A duplicate below the retained window can no longer be proven either way.
- The archive stores only canonical fighter masks, even when a caller bypassed protocol decode.
- At most one retained game is unsealed. Starting a new game evicts the oldest sealed game when retention is full. A slow viewer is rejected on its own and never stalls publication of the new game.
- A descriptor with a zero initial digest asks `beginGame` to derive it. The descriptor carries the full compatibility identity of the game epoch.
- When a descriptor is converted to GameStart fields, the viewer nonce and id are set to 1 only to make the payload structurally valid. A source must replace them and fill the resume fields before sending.

### The shared chain

- Records and set events share one rolling digest chain.
- The base for record N is the digest after every event that sits on boundary N. When an event sits exactly on the boundary, the base is the event's digest, not the previous record's.
- The archive answers two questions: the digest immediately before record N, and the digest after records `[0, N)` and events `[0, M)`. The second fails closed when the pair is an interleaving that cannot exist: an applied event above the record cursor, or an unapplied event below it.
- A read returns an immutable contiguous batch from `startRecord`, clamped to the protocol batch limit, and never spans an event boundary. Unavailable history returns GameUnavailable or Gap; nothing is skipped silently.

### Sealing

- Sealing proves the complete tail. The post-tail state hash is the canonical state after all records. It is not required to equal the last record's pre-state hash.
- For a game with no records, the post-tail state is the descriptor's initial state. Once a record exists, only the simulation can produce the proof; the archive stores it immutably.
- A trailing set event still advances the final digest, so the sealed tail is named by both cursors.

### Storage and retention

- Storage is a segmented append-only spool: fixed-capacity segments (4096 records) in a deque of owning pointers. Appending never reallocates or copies history on the publishing thread.
- Retention is bounded by default: 219,600 records (60 x 60 x 61), about one hour at the production rate of 60.6 records per second.
- `retainAllRecords` is an explicit opt-in for embedders and tests that need the whole set.
- Segment storage has a hard byte ceiling (64 MiB by default), measured from allocated segment capacity and not from the logical cursor, so partly consumed segments cannot hide growth. Descriptor metadata and set events have their own limits.
- Old sealed games are evicted oldest first before the byte budget can fail the active stream. The active game is never selected.
- A segment that would cross the byte budget is refused without mutating the tail and without reporting an allocation failure.
- The first resident record index is the retention floor. A viewer cannot resume below it. The digest through the floor and the digest and state through the tail survive rotation, so a resume exactly at the floor still has a prefix proof.
- A live viewer's resume floor pins history. A pin is a promise only while it fits inside the hard limit. When it does not, the archive records retention pressure and invalidates the pin; the source then rejects that viewer with ResumeMismatch and retires it. A viewer's cursor is never jumped, and a viewer that keeps acking is not disturbed.
- Rotation happens for the projected cursor before allocating or writing, so neither a pin nor segment granularity lets the archive exceed its record bound even briefly. The floor digest is captured before the floor moves. A partial-segment trim makes the record ceiling exact; the segment's memory is reclaimed once the whole segment is below the floor.

### Allocation failure

Every allocation on the publishing path is no-throw. Container growth is the one place that can still throw; it is treated the same way. On failure the archive reports AllocationFailed and sets `serviceDisabled()`. Every later publication returns AllocationFailed. Reads of retained history keep working. The authoritative game process continues without spectator service. A test seam forces the next N segment allocations to fail.

## Admission grants

Files: [SpectatorGrant.h](../src/spectator/SpectatorGrant.h), [SpectatorGrant.cpp](../src/spectator/SpectatorGrant.cpp).

The shared session cookie is a capability, not admission control. Anyone who reaches the host can read it, it cannot be revoked per viewer, and one holder can occupy every slot. A grant is a short-lived, authenticated, single-viewer admission token.

### What a grant binds

One viewer identity to one session, one source generation, one resume cursor and digest, one route class (direct, punched or relayed), one expiry, and one reserved capacity slot. A grant issued for one route cannot authorise another.

### MAC

- HMAC-SHA256 truncated to 128 bits (two little-endian 64-bit words) over an explicit little-endian canonical body of 56 bytes. The MAC fields are excluded from the body. 128 bits is far beyond forgery reach for a short-lived token and costs two words in Migrate.
- The key is a separate 32-byte per-session secret generated from a CSPRNG by the caster or sidecar. It is never sent to a viewer.
- The viewer cookie must never be the MAC key. Every viewer holds the cookie, so a cookie-keyed MAC is forgeable by every viewer.
- A grant is a bearer token. Redact it from ordinary logs exactly like the cookie.

### Verification and redemption

- Verification compares the MAC in constant time, then checks expiry and bindings. The binding checks run only after the MAC, so an unauthenticated caller learns nothing about which field was wrong.
- Verdicts: Ok, Malformed, BadMac, Expired, WrongViewer, WrongSession, Replayed, CapacityReached.
- Verification does not reserve capacity. Redemption through the registry verifies, then reserves one slot for the grant id.
- A grant is redeemed exactly once. A replay is refused even with a valid MAC.
- Releasing a reservation (viewer detached, migrated away or retired) frees the slot. The grant id stays remembered, so the grant can never be redeemed again.
- Remembered ids are dropped only after their expiry has passed. This bounds memory without forgetting a grant that could still be replayed.

Topology grants are a separate mechanism; see [Spectator topology](Spectator-Topology.md).

## Relay adapter

Files: [SpectatorRelayAdapter.h](../src/spectator/SpectatorRelayAdapter.h), [SpectatorRelayAdapter.cpp](../src/spectator/SpectatorRelayAdapter.cpp).

The relay never forwards a bare QSP datagram. Each one travels inside the fixed spectator frame header defined by the relay protocol. The adapter is the one codec and the one set of binding checks, shared by the caster preflight and the injected runtime. Direct spectator traffic does not use it: with the adapter disabled, datagrams are copied byte for byte.

### Viewer side

- Outbound, relay mode accepts only a complete viewer-origin QSP datagram bound to this session and emits one viewer frame header plus that datagram.
- Inbound, `fromRelay` is set by the socket owner only after exact endpoint pinning. A relay endpoint may never send raw QSP. Source frames are unwrapped and checked against viewer, generation and session identity.
- Inbound results: PassThrough (adapter disabled or a non-relay source; exact copy), Data (a bound source frame; the output is its inner QSP datagram), Ready (a valid Ready for this binding; no QSP bytes), Detached (a valid relay Detach for this binding; no QSP bytes), Rejected (malformed, foreign, or relay control chatter that is not server-to-viewer; consumed). Hello, Welcome and Register are never UDP server-to-viewer data and never reach the QSP decoder.
- Registration: retry every 500 ms for the first 8 attempts while a route is being established, then every 2 s to keep the TCP lease recoverable. There is no attempt ceiling; a fixed ceiling strands a viewer after a loss burst longer than a few seconds. `force` bypasses only the cadence. The owning preflight or session supplies the overall timeout.

### Source side

- Every relayed viewer gets a stable, distinct, non-routable virtual endpoint. The sidecar and source can then keep their ordinary endpoint-keyed state without mistaking all relayed viewers for the relay server's one UDP address.
- The virtual address is in administratively scoped multicast space, which can never be a valid direct unicast viewer. It is an in-process routing key only. The transport intercepts it before any send, so it never appears on the network. It is exposed so source admission can bind relay-only grants to real relay ingress instead of trusting the grant's route field.
- A relay lease authenticates exactly one stable viewer identity, and QSP carries that identity in every viewer-originated payload. The adapter binds the two before a virtual endpoint or a sidecar quota owner is created, so one lease cannot create or target another viewer's source state.
- Every current QSP payload without a viewer id is source-originated. The adapter treats that as an explicit list and fails closed for future message types until their identity ownership is defined.
- Token comparisons do not short-circuit. The adapter never logs either value and never reflects a detailed failure to an untrusted sender.
- On an authenticated named Detach, the adapter removes the route but still returns the retired viewer's former virtual endpoint. The socket owner must report it to the sidecar immediately. Without that event the sidecar's viewer record and capacity slot stay alive until the idle deadline.
- Sending to an unknown or non-relay destination returns false; the caller uses its direct UDP path.
- The source refreshes its relay registration every 20 s.

## Connected-set format (QSP4)

Files: [SpectatorProtocolV4.h](../src/spectator/SpectatorProtocolV4.h), [SpectatorProtocolV4.cpp](../src/spectator/SpectatorProtocolV4.cpp), [SpectatorConnectedArchiveV4.h](../src/spectator/SpectatorConnectedArchiveV4.h), [SpectatorConnectedArchiveV4.cpp](../src/spectator/SpectatorConnectedArchiveV4.cpp), [SpectatorConnectedSessionV4.h](../src/spectator/SpectatorConnectedSessionV4.h), [SpectatorConnectedSessionV4.cpp](../src/spectator/SpectatorConnectedSessionV4.cpp).

The direct stream is a connected-set input stream. QSP4 adds an independent per-game replay lens without turning a connected set into one replay file. All QSP4 structures are decoded models.

### Descriptor

- The descriptor (`Q4DS`) is bound into the set genesis. No endpoint, cookie, grant, private path or device identity is admitted to that projection.
- Schema 2 binds the complete compatibility identity to the genesis. This identity is separate from the simulation contract, which is a historical compact fingerprint; the identity supplies the versioned executable and content-root proof used for admission.
- Schema 1 (68 bytes) is decode-only. It surfaces as unattested, can be inspected or archived, and can never start a live stream. Writers never emit it, so it cannot be republished as a content-qualified stream.
- The private game-to-caster bootstrap and the QSP4 Start share one canonical descriptor projection. The cookie is present only in the process-local form. The genesis digest (`GEN-QSP4`) omits it: resume and save artifacts hold no capability material. Session id and epoch still separate streams.
- The genesis projection follows the exact field order of the explicit codec. The PE timestamp is kept in the wire descriptor for support and omitted from the compatibility projection, so it neither creates a different stream nor rejects an otherwise identical descriptor.
- A local sidecar admits a connected-tree descriptor or snapshot only when a schema-2 descriptor carries exactly the source's complete identity.

### Items and publications

Item kinds: PerGameStart, ConfirmedRecord, SetEvent, PerGameEnd, SetSeal, Palette.

Publication kinds: BeginGameBundle, ConfirmedRecord, SetEvent, EndGameBundle, SetSeal, Palette. A publication is one queue or sidecar transaction. Begin and End are composites (Begin owns two chain items).

- A publication (`Q4PI`, schema 1) is self-framing and CRC32C protected. A transport may fragment it, but a receiver decodes and commits the complete transaction or none of it.
- A publication builder stamps a complete publication at its exact frontier and advances only on success.
- Publication boundaries are the only legal resume and ack points. A cursor between Start and frame zero, or between the final frame and End, does not exist.
- A game's record range is `[C, E)`: the start record cursor and the next record cursor (the current frontier while the game is open).
- Rebuilding a file-replay tick from a connected record does not trust transport-supplied replay frame or digest values. They are derived from the explicit `[C, E)` range and the caller's game-local event cursor.

### Palettes

A viewer of a match where a player chose custom colours must see those colours, and a viewer's saved replay is written from this stream, so it must carry them too. Spectators receive both players' palettes and never send any.

- A palette is presentation only. It advances the item sequence like any other item and never the record cursor, because it is not a simulated frame. Advancing the record cursor would desynchronise every resuming viewer.
- The archive validates the small fields and stores it. It names no game record and is in no state hash.
- A palette with no game open is dropped, not treated as a fault. A cosmetic item must not take down a working broadcast.
- The colour bytes are carried on both QSP4 and the direct protocol so a palette survives the hop from the game to the caster.

### Fragments

Fragments (`Q4FR`) use strict fixed-size framing for UDP-sized packets. The assembler sits outside the archive, so partial fragments never become commits. The source never interleaves fragments of different ordered publications for one viewer, so one assembly at a time is enough.

### Ceilings

| Limit | Value |
| --- | --- |
| Publication | 8192 bytes |
| Fragment | 1024 bytes |
| Fragments per publication | 8 |
| Items per set | 524,288 |
| Records per set | the replay playback prebuffer frame limit |
| Archive | 128 MiB |
| Unacked items per viewer | 8192 |
| Unacked bytes per viewer | 16 MiB |
| Post-game retention | 120 s |

### Connected archive and session

- The connected archive is transactional and hard bounded. Composite Begin and End publications are validated and made visible atomically. It tracks the exact encoded liability of the retained item range. Re-delivery is absorbed by the archive and never reaches the saver a second time.
- The connected session is pure source and viewer transport state with no endpoint type: resume, ack, retransmit, fragments, per-viewer liability and retention. Socket ownership stays in the caster sidecar. After loss or reconnect, a viewer is rewound to its exact committed prefix and resent from there.
- Set terminal reasons: SourceStopped, SourceProcessExit, SourceDisconnected, PublisherOverflow, SidecarFailure, ProtocolFailure.

## Resilient control protocol (QSR)

Files: [ResilientSpectatorProtocol.h](../src/spectator/ResilientSpectatorProtocol.h), [ResilientSpectatorProtocol.cpp](../src/spectator/ResilientSpectatorProtocol.cpp).

QSR is the versioned, bounded control plane of the resilient spectator topology. It is separate from QSP on purpose: a legacy QSP peer has no resilient-topology attestation and must not be read as a resilient node because it shares a UDP socket. This section covers the wire only. What the authority and nodes do with it is on [Spectator topology](Spectator-Topology.md).

### Framing

- Magic `QSR1`, distinct from QSP and from every player and control magic. Wire version 12. Header 16 bytes. Datagram ceiling equal to the QSP ceiling.
- The packet checksum is CRC32C computed with header bytes 12..15 as zero. Header byte 7 holds flags reserved for a separately versioned extension and is zero.
- Decode validates the header, exact payload length, checksum, every enum and reserved field, bounded vectors and the complete immutable stream identity before assigning the output.
- A decoded datagram holds exactly one payload, selected by type, in a tagged aggregate. Encoding clears the output first and leaves it empty on failure. An unknown or uninitialised payload is never emitted.
- The "is this QSR" test looks only at the first four bytes and is safe for short or null input. It is broader than a successful decode on purpose: a malformed QSR packet is consumed and does not fall through into QSP parsing.

### QTA envelope

Every QSR datagram between an enrolled node and the topology authority travels inside one bounded outer envelope.

- Magic `QTA1`, version 1, control type 1, 16-byte MAC tag.
- Prefix (52 bytes): magic, version, control type, reserved, payload length, reserved, authority generation, node id, sequence, MAC tag.
- The prefix shape is defined with the wire contract so transports and the traffic relay's shape inspector share one definition. The authenticated codec belongs to the topology authority. The MAC is end to end.

### Message types

| Value | Type | Notes |
| --- | --- | --- |
| 1 | NodeAdvertisement | |
| 2 | ParentLease | |
| 3 | ContinuityRequest | |
| 4 | ContinuityProof | |
| 5 | ParentCommit | |
| 6 | DrainNotice | |
| 7 | AuthorityState | Host authority to enrolled child, valid only after the envelope credential check. A child cannot submit it to a root runtime. |
| 8 | RelayDataBindingRequest | Sent in an envelope from a newly bound downstream data socket. The host derives the data endpoint from the authenticated UDP source. The payload never states an address or port. |
| 9 | RelayDataBindingAck | Sent to the already bound control socket. Returns the host-observed data and control routes after an exact attached-lease check. |
| 10 | RelayReady | Sent on the bound control route after the relay opened its host-observed data route and reached a real local cache frontier. Not a promotion request. |
| 11 | RelayChildAssignment | Host instruction to one exact ready relay. The nested ParentLease is signed only by the host. |
| 12 | RelayChildRetirement | Host instruction to retire one exact child from a bound relay. |
| 13 | RelayChildActivation | Paired activation delivered separately to the relay and the child. One host signature binds both recipients. |
| 14 | RelayChildActivationReceipt | Acknowledgement from one recipient of a paired activation. |
| 15 | RelayChildActivationRetirement | Host retirement of a delivered paired activation. |
| 16 | RelayChildActivationCommit | Second host-signed phase, sent after both receipts are accepted. |
| 17 | ClientDataRootAssertion | An attached, ready viewer asserts it holds the host-verified stream prefix. Registry evidence only. |
| 18 | ClientPlayerRootGrant | Host-signed proof that an authenticated remote player is a candidate alternate data root. |
| 19 | ClientPlayerRootAssertion | Assertion from the exact enrollment the grant created. |
| 20 | ClientPlayerRootActivation | Host-signed, target-specific activation for an asserted client player root. |
| 21 | ClientPlayerRootActivationReceipt | Acknowledgement from the exact target viewer. |
| 22 | ClientPlayerRootActivationCommit | Second host-signed authorisation for the target's parent-route handoff. |
| 23 | ClientPlayerRootActivationRetirement | Host-signed cancellation of one exact activation. |

Decode results: Ok, NullInput, TooSmall, TooLarge, WrongMagic, UnsupportedVersion, UnknownMessageType, HeaderReservedNonZero, LengthMismatch, ChecksumMismatch, MalformedPayload.

### What authenticates what

Three layers are kept apart:

- The QTA envelope credential is symmetric and identifies the credential holder. It pins delivery to one enrolled node's control binding.
- Host signatures are raw ECDSA P-256 `r||s`, 64 bytes, made with the authority's enrollment-bound key over a canonical transcript. Each transcript is domain and version separated from QTA, from ordinary QSR payloads and from the other transcripts, and omits its own signature field. A relay or viewer holding the symmetric credential cannot mint a host command.
- The lease MAC inside a ParentLease is made with the private authority lease key.

Neither the signing key nor the lease key is exported to a relay, a client root or a target. Structural validation of a message checks only shape and the presence of signatures. Callers must still verify the host signature with the enrolled authority public key, and the enclosing envelope, before treating an object as an authority command.

Reason enums on these messages (authority-state reason, child-retirement reason, receipt recipient role) are small, non-secret diagnostics. They are never a capability. The envelope and the complete bindings authorise a transition.

### Repeated bindings

Typed payloads repeat facts that the enclosing envelope or a nested lease already carries. This is deliberate: decoding requires the copies to agree, so a valid envelope cannot be reinterpreted for another viewer, route, lease or topology generation. Examples:

- ParentCommit repeats the commit endpoints and ties the commit to the exact lease identity used for its continuity request and proof. The commit has an explicit wire form so a runtime can bind a verified continuity proof to a selected parent without passing it through an untyped status packet.
- DrainNotice is wrapped with the issuing node and the immutable stream binding, so a free-floating notice cannot be sent. It carries two independently bounded node-id lists of at most 32 ids each; the header, stream identity and both full lists still fit one datagram.
- AuthorityState repeats the active child binding.
- RelayChildActivation repeats the child data route, which must equal the nested lease's child binding byte for byte.
- Retirement messages carry the complete lease bindings, so a stale packet cannot retire a replacement child that reuses an endpoint or node id.

### Continuity request and proof

- The request and proof bind the requester's active-parent generation, echoed byte-exactly by the proof, and an optional verified-checkpoint identity (record cursor, event cursor, chain digest). A proof minted for one recovery race cannot satisfy a later one, and both sides agree on the exact checkpoint before a resync uses it.
- A checkpoint identity is present exactly when its digest is nonzero. A present checkpoint sits at or below the stated boundary. The digest is the same folded record and event chain digest that every carried cursor binds.
- An unavailable proof asserts no retained range, so it names no checkpoint.

### Authority state

- The liveness window is at most 10,000 ms. Authority-state traffic is bounded independently of the credential lifetime: a leaf must get fresh authenticated liveness, but the authority cannot make that an unbounded keepalive stream or extend a credential past its admission deadline.
- The absolute times in the message are authority-clock facts. A remote client uses the liveness window only as a bounded local retention interval and never compares the absolute values with its own clock.

### Relay data binding

- The leaf asks the host to bind one newly opened downstream data socket. The request carries the exact lease binding already committed to the leaf and no endpoint.
- The root must observe a fresh direct UDP source. A relayed or punched route would be an assertion, not the direct-source proof this exchange exists for.
- The ack goes only to the authenticated control route. The data route and the control route are both host-observed direct routes and must stay distinct.
- The lease binding is control-plane proof only. Its MAC fields must not appear in public diagnostics or attachment snapshots.
- The root identity scopes the authority and session. The attached lease names the actual upstream parent, which is the root for a first-tier node and a committed relay below that. Decoding does not assume the parent is the root.

### Relay readiness and child assignment

- RelayReady repeats the two routes and the binding nonce exactly as the host observed and acknowledged them, so it cannot promote a self-reported listener. `cacheCursor` is the relay's verified frontier and `cacheRange` its retained record interval. The host checks both against its own verified state before issuing an assignment.
- RelayChildAssignment is the single-recipient form, used for the leaf path. It is not reinterpreted as a coordinated parent switch or a grandchild admission. It is addressed to the relay over its bound control socket; its nested ParentLease names the separately enrolled child and is the sole authority for downstream admission.
- A child lease is structurally valid for a first-tier relay to second-tier child and for deeper assignments. Wire structure requires only a non-root relay parent, a bounded self-consistent depth and ancestry count, and the root and immediate-parent endpoints in the signed chain. The authority's records prove the rest of the upstream chain.
- Ancestry is a fixed-size field directly after its count. Unused slots must be canonical, so nothing hides behind a variable allocation.
- An omitted control route is encoded canonically and resolves to the downstream data route. A partly populated route is rejected, because an invalid endpoint would otherwise influence a signed advertisement.

### Paired activation

The paired form is a two-phase transaction for a ready relay and a separately enrolled child.

1. The host sends the same immutable activation to both recipients over their own control bindings. One host signature binds both.
2. Each recipient returns a receipt. A receipt is envelope-authenticated, holds no secret, repeats the complete activation, and is accepted only from the exact relay or child binding while the retained activation is live. The authority never forwards a receipt to generic root control. A receipt can be built only from a structurally valid activation; the caller verifies the host signature first.
3. After both receipts, the host sends the commit. It carries the entire original signed activation and a second, independent host signature over it, including the original signature. A commit cannot be retargeted without a new host private-key operation.

A recipient acts only when the complete commit matches its retained activation exactly. The commit is the sole authority for the relay's child admission and the child's parent-route arming. A received activation or receipt alone changes no data-plane ownership. A retirement is sent to both retained recipient routes before a rebind or detach clears the reservation; its complete tuple stops a stale cancellation from clearing a replacement transition.

### Client roots

- ClientDataRootAssertion is an optional data-root candidate assertion from an attached, ready viewer. It repeats the whole immutable prefix and every route generation the host must compare: the QSP route generation frozen at enrollment (so a later QSP rebind cannot register an assertion even if the endpoint value recurs) and the control binding generation, which both route descriptors must also carry. The requested fanout is explicit and bounded; a client root cannot claim unbounded fanout or infer capacity from its role. The stream root identity and the game-start fingerprint are separate wire fields even though the released stream derives one from the other, so an accidental alternate root fails closed. The assertion is not a credential, a signature hierarchy, a root election or a parent-switch command. It gives the host a bounded record it may use later.
- The client-player-root family is a separately authenticated transaction: grant, assertion, activation, receipt, commit, retirement. The host stays the sole topology authority. A client player cannot self-elect from a viewer proof or an ordinary enrollment grant.
- The grant is the host-signed response to an externally authenticated host-control enrollment proof. The separate envelope credential for the follow-up assertion is returned only through the authenticated host-control response and is never in the public payload.
- The assertion is sent in the client root's own envelope and never carries a spectator viewer proof. It is evidence only.
- The activation binds one already enrolled target viewer to one asserted client player root. The target lease carries the host lease MAC and is also covered by the host signature. It travels only over the target's existing binding.
- The target's receipt is envelope-authenticated and includes the complete activation. The host sends the separately signed commit only after accepting it. Receipt delivery alone does nothing.
- The retirement carries the complete transaction, so stale traffic cannot withdraw a replacement candidate.
- Every payload in the family carries an immutable, non-secret binding: the full stream identity (session, epoch, compatibility, content, timing), an explicit game-start value so executable identity alone is never taken for gameplay or prefix compatibility, the player role (so a player-one root cannot be replayed as player two), and a neutral projection of the client-private applied-runtime receipt. That projection holds no pipe name, player cookie or raw host-control authenticator. Provenance is repeated in the outer binding and the local receipt, and the two must agree.

## Terms

| Term | Meaning |
| --- | --- |
| Record | One frame of confirmed inputs for both players, with the pre-state hash |
| Set event | A typed set / match / session lifecycle event folded into the record chain |
| Chain digest | The rolling digest over records and events in emission order |
| Cursor | A (record, event) pair naming a chain position |
| Retention floor | The lowest record index still resident in the archive |
| Post-tail state | The canonical state after the last record is applied |
| Generation | One handshake generation of a stable viewer identity |
| Cookie | The shared 128-bit session capability |
| Grant | A MAC-authenticated, single-use, single-viewer admission token |
| Compatibility identity | The executable and deterministic-content identity of a stream |
| Attested | Decoded from a format version that carries the compatibility identity |
| Publication | One atomic QSP4 transaction of one or more items |
| Virtual endpoint | The in-process routing key that stands for one relayed viewer |

## Tests

- [test_spectator.cpp](../src/spectator/tests/test_spectator.cpp): direct protocol codec, sequence window, handshake, repair, terminal proof, migration, detach, bounded archive, set events, reserved message types.
- [test_spectator_v4.cpp](../src/spectator/tests/test_spectator_v4.cpp) and [SpectatorV4TestFixtures.h](../src/spectator/tests/SpectatorV4TestFixtures.h): QSP4 codec, descriptor schemas, palettes, connected archive and session.

Test records use distinct P1 and P2 input words that stay inside the canonical mask. The fixture's post-tail state deliberately differs from the next record's pre-state hash.

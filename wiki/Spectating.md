# Spectating

This page describes how a spectator gets a live match: how the game publishes it, how a viewer finds a route to the source, how the source and viewer state machines keep the stream reliable, and how a spectated stream is saved as a replay.

Related pages:

- [Spectator-Protocol.md](Spectator-Protocol.md): the QSP wire format (records, events, acks, repair, grants).
- [Spectator-Sidecar.md](Spectator-Sidecar.md): the caster-side process that owns the archive, admission and fanout.
- [Spectator-Topology.md](Spectator-Topology.md): the relay tree, the topology authority and parent migration.

## Terms

- Source: the side that owns the authoritative confirmed stream of a match and serves it to viewers. In production the source is the host's caster sidecar, fed by the host's game.
- Viewer: a receive-only peer. It verifies and replays what the source published. It has no API to originate a record or an event.
- QSP: the spectator datagram protocol between a source and a viewer.
- Confirmed record: one corrected, confirmed frame of input. Records are atomic and authoritative.
- Set event: a typed lifecycle event (roster, match start, round end, palette, pause and so on) placed at an exact confirmed record boundary.
- Chain: one rolling digest folded over records and set events together, in emission order. A resume cursor is a (record, event) pair plus the chain digest at that position.
- Connected set: one immutable manifest plus an ordered event timeline and a per-match index. A set can hold several matches (rematches).
- Viewer identity: a stable random 64-bit id. It is the key a source uses for a viewer. The endpoint (address and port) is routing information only and is never an identity.
- Generation: one application-level handshake of one viewer identity. A resume or a migration uses a strictly newer generation.
- Preflight: the caster-side route and admission check that runs before the game process is created.
- Grant: a per-viewer admission pass issued by the host over the control channel.
- Tail proof: the post-state hash of the newest published record, sent while the source is quiet.

## Overview of the pipeline

1. The host's game publishes confirmed records, set events and a terminal into a local pipe ([SpectatorPublisher.h](../src/game/spectator/SpectatorPublisher.h)).
2. The host's caster sidecar spools them into an archive and runs a `SpectatorSource` that fans them out to viewers ([SpectatorSession.h](../src/spectator/SpectatorSession.h)). See [Spectator-Sidecar.md](Spectator-Sidecar.md).
3. A viewer's caster runs a preflight that proves a route and a credential ([SpectatorRoute.h](../src/client/spectator/SpectatorRoute.h)), then launches the game and hands it the proved socket.
4. The viewer's game runs a `SpectatorViewer`, which verifies the chain, buffers records and feeds them to the simulation.

## The game-side publisher

### Ownership rules

- The publisher is the game side of the sidecar channel. It owns no viewer socket. Admission, route establishment, archive spool, fanout, drain and post-game retention belong to the caster sidecar.
- `publishConfirmed()` runs on the simulation thread at the corrected, confirmed publication seam. It does one fixed-size copy into a preallocated slot and a release store. It does not allocate, lock, wait or log, and it never copies history.
- When the consumer falls behind, publication for this session is disabled explicitly and reported. The player match continues unchanged. A false return from any publish call must be ignored by the caller.
- Everything that can block (the named pipe, framing, writes, logging) runs on the publisher's own worker thread. Overflow is latched by the producer and logged by the worker, because logging is a file write.
- The worker is started with raw `CreateThread`, like every other DLL-side worker, so a loader-lock shutdown cannot deadlock joining it.
- All allocation for the session happens at start, on the caller's thread, before the first record. The record buffer is sized for a full record batch.

### Capacities and timings

| Item | Value |
| --- | --- |
| Confirmed ring | 8192 records of 32 bytes (256 KiB), fixed at compile time |
| Records drained per worker turn | 512 |
| Pipe connect timeout | 2000 ms |
| Pipe write timeout | 1000 ms |
| Reconnect attempts | 8 |
| Reconnect deadline | 6000 ms |
| Reconnect backoff | 25 ms |
| Worker idle sleep | 1 ms |
| Tail-proof quiet time | 40 ms |
| Maximum frame payload | 2 MiB |
| QSP4 connected queue | 4 to 8192 slots, default 1024 |

The reconnect gives up only when both the attempt budget and the deadline are exhausted. `connect` fails instantly when the caster-side pipe server does not exist yet, and the caster arms the sidecar only after the DLL has signalled Stage-A ready. Without the backoff, eight attempts at the 1 ms worker cadence would be spent in a few milliseconds and publication would be disabled before the caster was listening.

### Pipe framing

The channel is private, local and self-checking. Each frame has a 36-byte header:

| Offset | Field |
| --- | --- |
| 0 | u32 magic (`QCPS`, little-endian) |
| 4 | u16 schema version (3) |
| 6 | u16 kind |
| 8 | u32 sequence |
| 12 | u32 param0 |
| 16 | u32 payload bytes |
| 20 | u32 payload CRC32C |
| 24 | u64 game id |
| 32 | u32 header CRC32C over bytes 0 to 31 |

The record encoding on this pipe is not the UDP wire layout. The pipe is a local, versioned channel and does not freeze the network record encoding.

Frame kinds and `param0`:

- Start: the immutable start descriptor. It goes first; a viewer cannot interpret records without it.
- Confirmed: a batch of records. `param0` is the record count.
- Seal: the clean terminal. `param0` is the reason. It names the exact exclusive record cursor and the digest of that prefix.
- TailProof: `param0` is the record cursor. It carries the post-tail state hash of record `cursor - 1` without sealing.
- PublicationFault: `param0` is the disable reason. It is a terminal publication fault, not a clean game terminal. The sidecar may keep the longest prefix it can prove but must label the stream truncated.
- Set event: one chain-stamped event. `param0` is 1. The payload is a one-event batch whose codec validates the chain fold on both ends.
- Additional QSP4 kinds ride the same pipe. Kind number 4 is not assigned.

### Start

`publishStart` is called once, before the first confirmed record. The already-encoded start metadata is copied once, on the caller's thread. The start payload binds the same immutable identity the sidecar binds when it opens its archive. That identity is part of the initial digest and of every later record digest; if it is left out, the first held record fails when the sidecar verifies its tail proof.

Publication is only meaningful for a netplay host whose launch selected the sidecar spectator service. Otherwise start returns false and publishes nothing, which is a normal outcome. The public-host entry point refuses the client-private collector flag, and it validates disabled client-private handoff bytes too, so a host cannot accept a stale or unknown handoff. A client player uses a separate narrow collector entry point. It uses only that process's local publication pipe, exposes no QSP listener and admits no spectator; only a later authenticated host enrollment may activate it. The two entry points share the bounded publication mechanics but neither may silently become the other.

### Records, events and their order

- Every accepted record advances the producer's prefix digest before the cursor is published.
- Set events (match markers and palettes) live in the same digest chain as records. The caller supplies semantic fields only. The publisher stamps the event index, the record cursor and the digests on the simulation thread, at the position the next record derives from.
- `MatchStarted` is emitted on the exact confirmed gameplay-entry boundary and carries packed jump metadata (RNG seeds, logical and applied arena ids, BGM track, whether the entry was produced by the exact rematch anchor for its roster segment, and the entry pre-state hash) in its existing `valueA`, `valueB` and `stateProof` fields without changing the 160-byte wire size.
- The archive pins the first roster segment's prefix (from record 0 through the game 1 gameplay-entry record) when that prefix fits within the sanity cap, so late joiners explicitly requesting `--latest` continue to work even after the spool rotates past record 0 during multi-hour sets. By default viewers start from game 1 (`--from-start`) and jump to the latest game on demand when the skip-to-live hotkey (`=`) is pressed; after jumping, fast-forward stays latched until both the local buffer and source frontier reach the 1.0 s live target, and next-roster skipping arms only when actually crossing a character-select screen.
- The event queue is single-producer, single-consumer. The space check happens before the fold. A refused event was never folded and can be offered again next frame. A folded-then-dropped event would fork the chain permanently.
- The worker reproduces one total order on the pipe. An event stamped at cursor C left the producer before record C was minted, so it reaches the sidecar before record C. The record batch is split at each event boundary; it is never reordered around one.
- Events already due at the frontier go out even when no record follows in that turn.
- Folding events anywhere other than the producer forks the chain: the next record's digest is computed on the producer and would not include the event.

### Tail proof

The sidecar holds the newest record back until something proves its post-state. A source that stops advancing (held, paused or quiesced) would leave its viewer one record behind forever. `publishTailProof` records the newest proven post-tail state with two relaxed stores on the simulation thread: the record cursor and the canonical state hash after record `cursor - 1`.

The worker emits a TailProof frame only after publication has been quiet for 40 ms. At the 60.6 Hz confirmed cadence a record lands about every 16.5 ms, so the frame is never sent during steady streaming. A zero hash, a zero cursor or an unchanged (cursor, hash) pair emits nothing, so an unprovable tail stays held. A pending seal supersedes the tail proof. After a pipe reconnect the pending tail proof is offered again, because the new consumer holds nothing already proved.

### Terminals and faults

- `publishSeal` is nonblocking and idempotent. The first request wins. It snapshots the exclusive accepted-record cursor and the prefix digest, the worker drains every queued record through that cursor, and only then writes Seal. The worker never pops past the terminal cursor.
- A publication fault is a separate, higher-priority terminal. It is latched independently of Seal, because a pipe failure can happen after a clean terminal was requested but before its queued prefix was written. The first requested terminal stays immutable, but it is never emitted as a false clean completion. After a fault, no tail proof or clean Seal is written.
- Disable reasons: ring overflow (the sidecar fell behind), channel failed (pipe error or caster exit), stopped (ordinary shutdown), invalid record (a missing or out-of-order record). Their numeric values are 1, 3, 4 and 5; 2 is not assigned.
- For a producer-side fault the accepted ring is intact, so the worker drains that exact accepted prefix before the fault frame. A channel write failure can lose an already-popped batch, so it is reported before touching the remaining ring entries: they no longer form a provably contiguous prefix.
- `publishFault` exists for producer failures found before `publishConfirmed` can be called, such as a missing canonical pre/post proof.
- On stop, a caller that never requested a terminal gets an explicit stopped fault, so channel close never looks like a clean end. A clean Seal can be behind more than one 512-record worker turn, so stop drains the whole ring through the frozen terminal cursor before closing. Stop never reconnects: if the channel is gone, the close is itself an observable truncation at the caster.

### QSP4 connected-set branch

QSP4 is a spectator capability, not a replay-recording preference. It is used whenever the sidecar is enabled, including when replay recording is off. It becomes ready after `publishStart` binds the immutable connected-set descriptor.

- The QSP4 queue shares only the pipe worker with QSP3. Its queue, chain, overflow and lifecycle are independent. A QSP3 overflow is not a QSP4 overflow, and a QSP4 failure only removes QSP4: QSP3 live viewing stays available and the match is untouched.
- The QSP4 descriptor precedes every QSP4 publication. It keeps its own compatibility identity encoding and the legacy GameStart fingerprint. The canonical QSP3 start payload is not reused for it.
- One queue slot is reserved for an open game's End and one for the later SetSeal. Ordinary and Begin publications need more than 2 free slots, End needs more than 1, and Seal may take the last slot. A palette is ordinary traffic and cannot consume the reserved slots.
- Begin and End are one pipe message each, so the sidecar archive never observes half of a composite.

[SpectatorReplayPublisherV4.h](../src/game/spectator/SpectatorReplayPublisherV4.h) adapts the per-game replay recording coordinator's output to this stream. It is independent of the replay recorder host and of the record-enabled setting: replay recording and spectator publication share the coordinator seam but are separate sinks.

- Begin and Tick use the ordinary path. End uses the reserved path. SetSeal is separate from the per-game End and may only follow a closed game.
- Confirmed records outside an explicit replay range keep the connected set continuous but are marked so they cannot be mistaken for replay input.
- Stamping is transactional with queue acceptance. The chain builder advances only when the push succeeds, otherwise a failed push would leave a permanent sequence and digest hole and make the reserved End unusable.
- The reserved End and SetSeal paths stay usable after an ordinary failure, so the longest accepted prefix can still close truthfully.
- Spectators get palettes. A palette must follow a Begin; one with no open game is dropped, not treated as a fault, because it is cosmetic.
- A spectator-only coordinator has no file broker to acknowledge completed games. Its owner may feed the accepted End proofs back to the coordinator. When a file recorder exists, its durable acknowledgement stays authoritative.

## The set model

[SpectatorSetArchive.h](../src/spectator/SpectatorSetArchive.h) holds the set, match and session event model. It is pure: no clock, no game addresses, no I/O.

### Rules

- Confirmed input records stay authoritative. An event never forces a scene transition that should have arisen from recorded inputs.
- An Assertion event that does not match what the simulation independently reached is a failure. It is not permission to patch game state.
- Events are folded into the same rolling digest chain as records, at the exact confirmed record boundary they were emitted at, with their own domain constant (`QSP-EVNT`). Dropping, reordering or inserting an event breaks the chain like tampering with a record would. The domain constant keeps an event from colliding with a record carrying the same scalars.
- DelayChanged is presentation metadata only. An in-game delay change never changes the confirmed actions a viewer applies.
- A viewer never originates an event.
- Kind values, class ranges and per-kind scalar meanings mirror the replay container's event types exactly. They are re-declared, not included, so the spectator wire has no dependency on the replay container. The numeric values must not drift.

### Event classes and kinds

| Class | Meaning | Kinds |
| --- | --- | --- |
| Assertion (1 to 9) | The simulation must independently reach and verify this | RosterSelected, StageSelected, MatchStarted, RoundStarted, RoundEnded, MatchResult, RematchRequested, ReturnedToCharacterSelect, RouteEpochChanged |
| Deterministic command (20 to 21) | An exact session control that no fighter input mask can represent | SessionPaused, SessionResumed |
| Presentation (40 to 43) | Display only; never affects simulation | DelayChanged, NetworkSample, WallClockPause, PaletteSelected |
| Terminal (60) | Closes the segment or session | SegmentTerminal |

An unknown kind classifies as Assertion, never as display-only. A decoder that cannot interpret an event must treat it as something the simulation is expected to have reached.

Per-kind scalars (A, B, C):

| Kind | Scalars |
| --- | --- |
| RosterSelected | only the roster, selector proofs, selector proof mask and roster epoch; A, B, C reserved |
| StageSelected | C = stage id |
| MatchStarted | C = match ordinal (1-based) |
| RoundStarted | C = round ordinal (1-based) |
| RoundEnded | A = winning side mask (at most 0x0F), C = round |
| MatchResult | A = winning side mask, B low byte = round wins side 0, B next byte = round wins side 1 |
| RematchRequested | C = requesting slot |
| ReturnedToCharacterSelect | all reserved |
| RouteEpochChanged | A = packed slot-to-source route, B = packed ownership, C = new route epoch |
| SessionPaused, SessionResumed | C = requesting slot |
| DelayChanged | A = P1 delay, B = P2 delay, C = rollback window |
| NetworkSample | A = average RTT in microseconds, B = loss per mille |
| WallClockPause | A = wall-clock microseconds paused |
| SegmentTerminal | terminal reason; state proof = post-tail state |

Structural rules:

- Every kind other than RosterSelected carries a zero selector proof mask and four inactive fighter identities with zero proofs, so identical meaning always encodes to identical bytes and an identical digest.
- A roster is one atomic four-slot value. Four independently ordered "player selected" events could describe a state that never existed. Fighter fields: native character id 0 to 33 (0xFF inactive), palette index 0 to 3, cursor cell 0 to 23, alternate flag 0 or 1, confirm state 0 to 4.
- Only SegmentTerminal may carry a terminal reason other than Completed.
- Only PaletteSelected may carry colours. Every other kind leaves the field zero so it cannot become a side channel.
- The event's state proof is the canonical pre-state hash observed at the emission boundary. An Assertion is checked against it. It is never applied to game state.
- A submitted event with a zero chain digest asks the archive to derive it. A nonzero digest must match the derivation exactly.

### Palettes

PaletteSelected carries one fighter's custom colours for the match it sits in. The active slot mask names exactly one slot, C is the colour variant, and the payload is that one variant: sixteen entries of B, G, R, X. The viewer rebuilds the full table by replacing that variant in the character's authored palette. A palette is folded into the chain like every other event, so an altered one is rejected, but it is never applied to game state and no assertion is checked against it.

A palette belongs to one match. The match it names must be the open one. In a set of several games, colours from a finished game cannot reach the next, and a late or out-of-order palette is refused. A palette changes nothing the match index tracks.

### Timeline order rules

The timeline appends an event only at the exact confirmed boundary. The caller passes its confirmed record frontier and the chain digest before the event. Rejections:

- Gap: the event index is beyond the contiguous frontier.
- BoundaryMismatch: the event is not on the confirmed frontier. An event above it has not happened yet; one below it would fold into a chain position that is already sealed.
- DigestMismatch: the supplied chain digest contradicts the derivation.
- OrderViolation: the kind is illegal in the current lifecycle state.

Lifecycle order:

- A new match cannot begin while one is open. Match ids and ordinals strictly increase.
- RematchRequested and ReturnedToCharacterSelect only make sense after the named match produced a result.
- A roster is selected between matches, never inside one.

### Match index

Each match is indexed by its confirmed record cursor (a stream has no file offsets). The index records, per match, the active slot mask (bit N set means slot N participates) and the ownership lane per slot.

- Only the first match of a connected set boots from the manifest alone. Every later match depends on the set prefix.
- "Seek to current match" picks the newest indexed match whose first record is at or below the received frontier.
- The timeline can report how many events must be applied before a given record cursor (every event whose cursor is at or below it), and the smallest event cursor strictly above a given cursor. Callers use the second to clip a record batch so it never spans an event boundary.

## How a viewer joins

A viewer starts each set at its first frame. It boots from the set's start descriptor and simulates every confirmed record from record zero; it never receives game state from the network. A viewer that joins late catches up by simulating faster than real time.

### Preflight before process creation

The central contract of [SpectatorRoute.h](../src/client/spectator/SpectatorRoute.h): a wrong key, dead source, stale session, bad port, unavailable archive, full host or unreachable NAT route fails in the caster, with one specific user-facing reason, and leaves no game process and no reserved capacity slot behind. Preflight never creates a process. `ok == true` means a specific endpoint answered with a verified, session-scoped, contract-matching QSP message.

The whole state machine is driven through an I/O seam (`RouteIo`), so every outcome is unit-tested with a scripted implementation and no socket. The production `RouteIo` lives in [SpectatorRoute.cpp](../src/client/spectator/SpectatorRoute.cpp) so the header stays free of winsock. Endpoints are a plain struct (host-order port, network-order address), not a sockaddr, for the same reason.

The route layer performs no DNS. The caller resolves the punch relay once and passes the address; the route code uses exactly that address for data, admission and release. A zero address means the caster could not resolve it and the punch assist is skipped. The assist is an optimisation over the relay lane, never a requirement for it.

### Spectate key

The key parser scans exactly 32 hexadecimal digits after an optional `0x` or `0X` prefix. It allocates nothing, creates no temporary string and commits the high and low halves only after the whole parse succeeds. The high 16 digits come first, matching the printed form. Whitespace, 31 digits and 33 digits are rejected. The all-zero key is rejected: it is the "no credential" sentinel.

### Target

A spectate target carries:

- the address as typed or pasted (numeric IPv4);
- the host caster's control port, where candidates, admission and the per-viewer grant are negotiated before any QSP datagram is sent;
- the direct spectator UDP port printed in the spectate code. It is used as one candidate only and is never assumed reachable;
- this viewer's own bound spectator port, carried to the host in the admission intent so the source can look this registration up on the punch relay and punch at it. It is zero until the socket is open;
- every endpoint carried by a parsed spectate URI, with its candidate kind. The caller copies all of them; the URI is never collapsed to a single public address;
- the simulation contract and the full session compatibility identity. The viewer supplies them in its Hello and refuses source or control metadata that differs before applying any snapshot or record;
- the viewer identity. Zero asks preflight to mint one, from the secure random source. The caller normally mints it so one identity spans preflight and playback. Every Hello of one attempt carries that one identity, even when several candidates are probed, or the source could hold ghost slots;
- the resume point (cursor and digest) for a retry after route loss;
- the caster-integrated relay for the per-viewer spectator lane, and the exact player-relay room carried by the URI. The room is never derived from an endpoint;
- an optional copied-code relay admission capability. The relay uses it only to mint a fresh per-viewer identity, token and lease. It never goes into IPC and is never logged;
- an optional diagnostic forced-route request. Zero is the automatic policy;
- the viewer's own server-observed public address, used only to label a public candidate as a possible NAT hairpin;
- timing: Hello interval 250 ms, punch interval 125 ms, direct race 3000 ms.

### Candidates

Each candidate has a kind: Host (the address in the spectate code), Lan (host-advertised private address), Reflexive (host-advertised server-observed public mapping) or Relay (a relay spectator-lane allocation). Host is kept distinct from an advertised reflexive mapping so a stale printed code cannot pass as an authenticated candidate.

Each candidate source is bounded and validated independently:

- a parsed spectate URI contributes at most one candidate set;
- an authenticated SPECTATE_LIVE control answer contributes at most one set;
- the control-address fallback, the legacy typed fallback and the authenticated same-PC loopback route contribute at most one endpoint each.

The merged race is therefore bounded even when the two advertised sets are disjoint. Duplicate endpoints are collapsed before any datagram is sent. The set decoded from a SPECTATE_LIVE answer fails closed on session binding, reserved bytes, route-id uniqueness, output capacity, candidate kinds, endpoint classes (a public-observed entry may not carry a private address), duplicates and cardinality. The URI's set is validated again at the last boundary before any packet is emitted.

A matching SPECTATE_LIVE answer is authenticated by the session key, so its loopback route is safe to race even when the host did not enumerate a loopback adapter. An unrelated local process cannot forge a valid QSP response.

A relay endpoint is not a raw QSP candidate. It becomes usable only after a relay reservation returns a per-viewer binding and arms the outer frame adapter. The relay endpoint named in the authenticated candidate set is preferred over local settings, so a custom deployment cannot be silently redirected.

The punch-relay lookup list is kept independently of the QSP race's deduplication. A URI commonly contributes an address as Lan before the control answer contributes the same address as the source's direct endpoint; deduplicating the race must not remove that address from the lookup list. A traffic-relay address is never a lookup target. Every lookup entry is tied to the currently admitted source generation, so a late mapping from a former generation cannot add a route.

### Preflight steps

1. Structural validation, before any I/O. A malformed code, zero port, zero key or zero session is InvalidTarget.
2. Viewer socket. It is bound before admission, so the admission intent can tell the host which port this viewer's spectator socket is on. The source needs that port to look the viewer up on the punch relay. A caster machine registers twice from one public address (player socket and spectator socket), so a source that only registers and waits can have the relay's notification delivered to the wrong socket. Every failure path closes this socket.
3. Control exchange. The host's control endpoint is UDP and is reached by punching when necessary, the same dial a joining player uses. Automatic admission starts as Direct even when a relay room is already present in the URI, because direct and punched routes share the source's non-relay ingress class.
   - A transient control failure (dial timeout, lost answer) is retried up to 3 attempts with a 250 ms pause, as long as 12 s of budget remains for the data race that follows. One silent exchange is not evidence of an unreachable host; giving up would launch a blind runtime.
   - A confirmed SPECTATE_LIVE answer must carry a complete matching identity. A host that is live with different credentials means the pasted code is for an older session (StaleSession), and preflight fails before a socket is opened.
   - When the control endpoint is unreachable but the URI carries candidates and a secret, preflight continues with the copied-capability fallback. That path has no asserted control-plane peer identity and carries no per-viewer grant. Its QSP GameStart is capability-correlated and compatibility-attested and is checked before route success. A mismatching GameStart on that path stays terminal; relay fallback never hides a compatibility error observed on a reached direct source.
   - With no control port at all, preflight falls back to the printed direct endpoint only, and the race still has to prove it.
   - In a player-relay room there is no third-party host control listener. The copied URI is the public relay admission contract: the relay validates the bearer token and returns a fresh per-viewer lease.
4. Direct and punched race, for `directRaceMs` (3000 ms). Each round sends a one-byte punch and a Hello to every candidate that is due. The viewer's outbound datagram opens the return mapping so the source's reply is not dropped by this side's NAT. A direct-race budget of zero is the diagnostic contract for forced punch or forced relay: not even one direct Hello is sent.
5. Punch assist, for up to 10 s. It runs only after the direct race failed and before the relay lane, so a viewer who can connect directly never waits for it. The viewer registers its exact socket with the punch relay and asks about every validated non-relay address the source advertised, at a 1 s cadence (one register and one deduplicated lookup per round, not per wait slice). The relay sees both parties from outside and tells both at once, so the two probe bursts cross. Every candidate keeps being probed while the assist runs. Lookups stop once a mapping is known; the race over advertised and learned candidates continues until the window closes or one confirms. A learned address is raced at once. The assist is reported as having run only when the viewer socket registered and sent at least one lookup.
6. Retry race. If nothing confirmed, every candidate (advertised and learned) keeps racing for the rest of the lane budget. Late answers are common: the host's sidecar registers with the relay every two seconds, its punch burst toward the viewer runs for ten, and a loaded host answers Hello late. With a zero direct-race budget only a relay-learned address is retried.
7. Relay fallback, per viewer. It never borrows the player room slot.
8. Diagnosis when nothing confirmed.

When a relay lane is possible, the assist and the retry race leave it a reserve of `min(5000 ms, timeout / 3)` of the total preflight budget.

### Punch-relay mappings

A mapping from the punch relay arrives from an endpoint that is not a candidate, so it is recognised before the unsolicited-endpoint filter. It is accepted only from the relay's exact address: anyone can send eight bytes, and a forged mapping would add an attacker-chosen candidate to the race.

The mapping format has no lookup id, so correlation is local and bounded. A mapping is accepted only while a matching source endpoint and route generation is outstanding. The mapping's internal port is the target's registered internal port and its address is the target's observed address; both must bind the response to an active source candidate. The viewer's own local port has no role in the comparison. A mapping whose internal port is not one of the ports asked about describes a different socket behind the same address, and the rejection log names those fields.

In a forced-punch run, the ordinary QSP candidates are cleared before the relay response is pumped, so a queued direct heartbeat cannot prove the route while the mapping is pending.

A confirmation through a relay-learned address is labelled Punched whatever its address class.

### Handling answers during the race

- An answer from an endpoint that is not a probe is ignored.
- A punch echo proves the route even though no QSP message has been accepted. This separates a refused credential from an unreachable route.
- A source that answers with a different session cookie proves the route works and the credential does not.
- An answer naming an older generation never confirms the attempt.
- A GameStart manifest that passes contract, fingerprint and metadata validation confirms the route.
- An explicit pre-game waiting Heartbeat is a valid result: route and credential are proven, and the game may be launched to hold at the rendezvous.
- A refusal of record zero from a fresh viewer can only mean the source's bounded retention already dropped the start of the set. The message says that, not "the session has ended".
- A compatibility refusal tells the viewer the cause and remedy (update netplay, or fix the game folder), with the engineering name kept beside it for the log.

### Relay fallback

Automatic mode's first admission is non-relay. Once every direct and punched candidate has failed:

1. The direct reservation and source state are retired, and preflight waits for the authenticated release acknowledgement. Reusing the Direct grant on the relay creates a route-confused slot; racing the relay before the release creates two capacity owners.
2. A copied-capability direct race may have created a provisional source-side viewer with no control admission. Every direct QSP endpoint that received a Hello is sent a Detach before the relay ingress starts, while the identity still names the direct viewer. This is best effort.
3. A Relay grant is requested, or, on the copied-code path, the public relay token in the URI is the admission material and no control grant is fabricated.
4. The relay reservation is made. If the room exists but its independently injected source has not registered yet, the reservation is retried inside the existing deadline, waiting the relay's `retryAfterMs` or 500 ms. The host's caster can print the URI slightly before the game's source registers its spectator lane; this is a bounded startup race. Bad grants, stale rooms and capacity are never retried. The wait is a loop of 25 ms cooperative slices until the full backoff has elapsed; treating one slice as the whole backoff reconnects tens of times per second and exhausts the relay's per-address accept bucket.
5. The viewer's exact UDP socket is registered with the relay. Lost registrations are retried at a bounded cadence until Ready or a valid relayed source frame is seen, with no hard ceiling while the lease is live.

The relay's TCP lease owns the capacity reservation. It stays open for the whole launched viewer lifetime; closing it after Welcome makes the relay detach the viewer at once. Closing the lease is also the authoritative cleanup when the UDP socket has already moved into the game.

Through the relay, every QSP datagram travels inside an authenticated outer envelope:

- The relay endpoint never receives a raw punch byte or raw QSP.
- The viewer cannot put a different QSP viewer identity inside its outer lease. The source repeats the check, because the relay boundary is hostile.
- Payloads without a viewer identity are all source-originated and fail closed on the viewer path at both ends.
- Ready, Detach and malformed or foreign relay records are transport control and never reach QSP.
- Source replies are enveloped for exactly the viewer named by the virtual destination. A relay Detach removes only its named viewer.

An unreachable relay is not a diagnosis of the match. If the direct phase already holds a more specific diagnosis, that one is kept and the final step picks the sharpest answer.

### Success and the socket handoff

On success the socket stays open. The caller owns the `RouteIo` across the launch and takes the socket with `detachViewerSocket()`, which transfers ownership without closing. The socket carries the NAT mapping, the punch state, the local port and the source-side slot the Hello created. If preflight closed it and the runtime opened another, the runtime would say Hello as a different viewer, and with a one-viewer limit a successful preflight would cause the real viewer to be rejected as full. For a relay route the relay binding is handed over with the socket.

The result also carries `nextSequence`, the next unused viewer-to-source header sequence. The runtime that adopts the socket continues that sequence space. A runtime that restarts at 1 has its Hello and every InitAck dropped as replays until it burns through the spent sequences (one per 250 ms resend); past the ten-second handshake deadline the source retires the viewer and its one-use grant is spent.

On success `reservationsReleased` is false: the confirmed slot belongs to the viewer.

### Cleanup on failure or cancellation

One shared exit path releases everything a partial handshake may have reserved:

- A Detach goes to every endpoint that ever received a Hello, in both the direct and the relay phase. The source creates viewer state on a valid Hello, so this is the exact set to retire. The Detach is best effort: its cursor and digest may not describe a provisional source-side viewer.
- Once the host has returned a per-viewer grant, capacity is considered released only when the authenticated control endpoint acknowledges the release intent for this exact viewer (the host returns RELEASED).
- The relay's TCP lease is closed.
- A copied-address route can reach QSP without a control reservation. If such a Hello was sent, the best-effort Detach is not proof that source-side state disappeared, and the result does not claim an authenticated release.

Cancellation is polled frequently. `RouteIo::waitMs` returns promptly so cancellation stays responsive. A cancelled preflight sends Detach, releases the relay reservation and returns Cancelled. Preflight never leaves a game process behind; `processCreated` is never true from it.

### Failure taxonomy

Every terminal outcome maps to exactly one failure code with its own stable user-facing sentence. The console, the log contract and the tests read the same sentence.

| Failure | Meaning | Definitive |
| --- | --- | --- |
| Cancelled | the user cancelled before launch | no (the caller has its own path) |
| InvalidTarget | malformed code, zero port, zero key or session | yes |
| WrongKey | route proven, credential refused | yes |
| GrantInvalid | the pass is not valid for that match | yes |
| GrantExpired | the pass has expired | yes |
| StaleSession | session, epoch or generation no longer served | yes |
| SourceUnavailable | host answers but has no live source | no |
| ArchiveUnavailable | the host no longer keeps that recording | yes |
| CapacityFull | spectator limit reached | yes |
| RateLimited | too many attempts from this address | yes |
| Unreachable | no candidate confirmed and no relay available | no |
| RelayUnavailable | direct failed and no relay to fall back to | no |
| ManifestInvalid | contract, fingerprint or metadata refused locally | yes |
| HostDeclined | the host said no | yes |
| Timeout | the handshake did not finish in time | no |
| InternalError | the connection could not be prepared locally | no |
| LiveRouteUnavailable | control proved the session live, but no data candidate or relay answered | yes |

A failed preflight is not automatically a refusal. `isDefinitivePreflightFailure` returns true only for outcomes the host, or this machine's own structural validation, actually proved. For those, refusing saves the viewer a long wait. Silence proves nothing: a source legitimately answers nothing between the moment its host prints the spectate code and the moment the two players clear their READY barrier, and an unreachable relay says nothing about a direct route. On an inconclusive failure the caller launches anyway and lets the runtime hold at the rendezvous; `failureReason` explains what preflight could not establish. An unknown future failure code is treated as inconclusive.

LiveRouteUnavailable is definitive because the authenticated control channel proved this exact session and credential live, and opening the game cannot create a data route.

When the route demonstrably works (a punch echo or foreign-session traffic was seen) but the source never accepted the credential, the result is WrongKey, not Unreachable, and that diagnosis survives a relay that is not running.

### Route labels and diagnostics

Route labels reported to the caller: `lan-direct` (peer-advertised private or loopback candidate), `public-direct` (reflexive or forwarded public mapping), `public-direct (possible NAT hairpin)` (public mapping reached from the same public address), `punched` (confirmed only after a simultaneous punch) and `relay`. A privately addressed Host candidate is LAN, never public.

The result carries a bounded reason when relay was selected only after direct and punch failed, and a status text such as "waiting for match start". `waitingForStart` is true when the source answered a pre-game Heartbeat instead of a manifest.

The log names every endpoint about to be probed and each one's outcome when the race ends: whether a Hello was sent, whether a punch echoed, and whether anything ever came back (a punch echo, a QSP datagram for this session, or one for another session). "Never spoke to this address" and "spoke and it never answered" are different diagnoses. The same evidence, plus punch-relay counters, forms the failure summary shown in the caster's technical detail layer. It contains addresses only.

Grant ids, MACs, session cookies and URI credentials never reach a log line. `redactedTag` returns a short stable non-reversible tag (such as `#3f9c`) that lets two log lines be correlated.

### Route migration and retry

A route that dies mid-stream is re-established without discarding verified records. The caller passes the cursor and digest it holds; the returned target re-runs preflight at that exact resume point with a strictly newer generation (wrap-safe, never zero). Everything that identifies the stream is untouched.

## The source state machine

`SpectatorSource` in [SpectatorSession.h](../src/spectator/SpectatorSession.h) is a pure fanout state machine. A socket adapter supplies opaque endpoint tokens, feeds datagrams and transmits poll results. All clocks are caller-provided monotonic milliseconds.

### Limits and timers

| Setting | Default |
| --- | --- |
| Maximum viewers | 32 |
| Pending rejects | 64 |
| Records per batch | 24 |
| Send window | 96 records |
| Per-viewer packet budget per poll | 4 |
| Global packet budget per poll | 128 |
| Reserved control packet budget | 4 |
| Handshake (GameStart) resend | 250 ms |
| Retransmit timer | 350 ms |
| Terminal resend | 250 ms |
| Idle timeout (silence bound) | 15 s |
| Handshake deadline | 10 s |
| No-progress deadline | 30 s |
| TerminalAck deadline | 15 s |
| Heartbeat interval | 1 s |
| Migration minimum interval | 1 s |
| Migrations per viewer | 8 |
| Retired-viewer telemetry ring | 64 entries |
| Unacknowledged records per viewer | 8192 |
| Unacknowledged bytes per viewer | 512 KiB |

The retransmit timer sits slightly above the supported stable 300 ms RTT, so a healthy high-latency path sees no needless repair traffic. The in-process source in the game runtime arms tighter budgets than these defaults (32 viewers, one packet per viewer per turn, eight packets per poll); the production tests use those budgets. The sidecar's source uses a global budget of 32 packets per poll: 24 data packets plus 8 reserved for control, with the default per-viewer budget.

### Admission

- No state is created until a complete, correctly scoped Hello validates. The per-generation nonce must belong to the named identity and generation pair; a malformed or forged handshake is rejected before any archive lookup.
- Viewers are keyed by viewer identity. A bare Hello never moves a live identity to a new endpoint; that requires an authenticated Migrate.
- A Hello naming a strictly older generation is ignored completely: no liveness refresh, no reject traffic, no state change.
- A viewer may arrive as soon as the host prints the access capability, before the players finish READY and GameStart is published. That is a retryable wait: no viewer state is created and no terminal Reject is sent.
- Once a "latest game" request has resolved for one generation, every retransmission of that generation stays pinned to the concrete game it selected.
- A resume cursor above the tail, or below the bounded retention floor, is refused.
- Records and set events share one chain, so a resume cursor is complete only when both the record and the event index are named.
- A fresh record-zero request does not know the descriptor-derived seed, and neither does a retransmission of that first handshake. A strictly newer generation of a known identity must prove the exact archive prefix it claims to hold.
- One generation identifies one handshake. A different resume prefix must use the next generation, otherwise a reordered Hello could rewind a live window. A strictly newer generation with a proven cursor replaces the old state atomically.
- A 33rd viewer is refused with CapacityReached. An explicit Detach frees the slot and the next Hello is admitted.

### Sequence numbers

The source uses one monotonic sequence for every source-to-viewer datagram, whatever its kind and whichever viewer it names. A viewer keeps a single 64-entry anti-replay window over everything it receives from the source. Two counters that both start at 1 (one for pre-admission control, one per admitted viewer) would collide in that window: the control datagrams burn the low numbers and the handshake that follows is discarded as a replay. Gaps are harmless.

A host-side service that speaks QSP to a viewer around the source, such as the sidecar's waiting Heartbeat, draws from the same sequence.

### Acks and repair

- An InitAck is useful only while the handshake is outstanding. A duplicate in a later phase is valid but refreshes no liveness. The repair clocks start when the generation is actually able to stream, not when its Hello arrived.
- An ack names a record cursor, an event cursor and a chain digest. The digest is reproducible only when both cursors describe a legal interleaving.
- A cursor behind the acknowledged frontier proves nothing new and does not refresh liveness.
- The viewer emits a cumulative ack for every accepted out-of-order batch. Three repeats at an outstanding frontier are hole evidence and request an early, rate-limited repair. The retransmit timer is the fallback for a lost final packet that produces no later ack.
- A proven old hole owns the service opportunity even when newer events keep arriving. New-first delivery can never repair a cumulative chain gap.
- An ack whose digest does not verify is still evidence. The datagram is already authenticated by session cookie, sequence window, viewer id and generation; the digest is a consistency check. A viewer blocked on a missing set event holds its records and honestly acks a (records, events) pair that is not a chain point the source ever produced, so the digest cannot match. The source uses those cursors to arm record and event repairs before it returns the rejection. They never advance the acknowledged frontier or digest. Such an ack refreshes liveness only; progress is tracked separately. The source counts these acks (`unverifiedAcks`) and exposes the last unverified cursors: a nonzero count with a frozen record cursor is the starved-viewer shape. The same status line ends with `eventBatchFails`, the number of set-event batches the source could not read from the archive or encode for that viewer; it stays 0 in a healthy session.
- Repairs are armed only backwards of what was already sent. A cursor claiming more than was sent does not make the source read past its own frontier.
- A caught-up viewer may have been idle for minutes. The loss deadline is armed at the first newly outstanding batch, not from the stale idle timestamp.

### Scheduling

Each poll has a reserved control budget. Handshakes, rejects, terminals, migrations and heartbeats are drained from it before any archive data, so a fully backlogged fanout cannot starve a new viewer's CapacityReached. Set events are also served from the control budget: they are rare, cheap, and must be delivered reliably and in emission order. Anything the data pass does not use goes back to pending control.

Data fanout is fair round-robin. Each viewer has its own window, cursor, retransmit timer and budget. Both the control and data cursors advance to the first unvisited position, so 32 backlogged viewers are served 0 to 7, 8 to 15, 16 to 23, 24 to 31, not 0 to 7, 1 to 8, 2 to 9. Long-run service is equal across viewers, and every viewer is revisited within one full traversal plus slack.

A source with nothing new to deliver still answers with a Heartbeat every second, so an idle or paused stream is never mistaken for a dead link and never churns resume generations. The Heartbeat carries an explicit lifecycle phase. The default is derived from the archive; a runtime that holds the simulation sets Paused.

When bounded retention rotates past a viewer's cursor, the source says so explicitly instead of silently stalling the stream.

### Retirement

A viewer is retired, alone, for one of these reasons: Completed, Detached, Idle, HandshakeDeadline, NoProgressDeadline, TerminalAckDeadline, LagLimit, ArchiveUnavailable, Removed. The reason stays readable from the retired-viewer ring.

- The idle timeout bounds silence, not phase lifetime. A credentialed viewer that keeps sending valid but useless traffic is still retired by the handshake, no-progress or terminal-ack deadline.
- A converged viewer has nothing to make progress on. That is health, not a stall, and the no-progress deadline does not apply.
- LagLimit: a viewer may ack slowly but may never fall more than the record or byte ceiling behind. Lag is measured from the smallest backlog the viewer has had since it entered streaming, starting with the backlog at that moment. A viewer that joins a long set late starts with a backlog far above the ceiling and is allowed to drain it; what retires it is falling a further ceiling behind its best position. Equality is allowed; the first record or event that crosses a limit retires only that viewer. A viewer that stops advancing is retired by the no-progress deadline, and one that falls below the retention floor by ResumeMismatch.
- Retirement telemetry is best effort. Retiring the slot always succeeds.

### Detach and Migrate

- A Detach must prove the claimed prefix. Without that, an off-path forgery could evict a healthy viewer by guessing its identity and generation. The anti-replay window advances only once the proof holds, so a failed forgery cannot poison the window.
- One narrow exception: a preflight can create an awaiting-InitAck slot even when GameStart was lost before the viewer learned the record-zero digest. That exact zero-prefix cancellation is accepted when the session capability, endpoint, generation and replay window already match and no data or event cursor has advanced. This lets a copied-capability route retire its provisional direct slot before using a relay lease.
- Migrate is rate-limited before any proof work (1 s minimum interval, 8 per viewer). A migration requires the cursor proof and, when the deployment configures a verifier, a caster-issued grant. The source holds no key material: it calls a caller-supplied verifier. The shared viewer cookie is never the grant MAC key.
- The old endpoint is retired only when the migration is proven, atomically. A new endpoint may be a new process with a restarted sequence space, so the anti-replay window restarts with it.

## The viewer state machine

`SpectatorViewer` is receive-only. Its phases are Idle, Connecting, Streaming, Complete, Rejected, Failed and Detached.

### Settings

| Setting | Default |
| --- | --- |
| Hello resend | 250 ms |
| Ack resend | 100 ms |
| TerminalAck resend | 250 ms, at most 8 sends |
| Record reorder window | 512 records |
| Pending set-event reorder window | 256 events |
| Relay export suffix | 1024 records, 256 events |

The viewer identity comes from 64 bits of a cryptographically secure random source. It survives NAT rebinds and scopes Detach, Migrate and every generation change. A clock, PID or tick mixer is predictable enough for an off-path attacker to guess a live identity. The legacy nonce seed doubles as the identity only when the secure value is zero, which is acceptable only for tests and embedders that already supply secure randomness there.

`initialSequence` is the first viewer-to-source header sequence. A runtime that adopts a preflight socket sets it to the preflight's `nextSequence`. Zero means start at 1.

The connected set uses the archive's 32-bit record timeline, so a healthy viewer is not failed after one hour.

### Handshake

- `begin()` starts a fresh viewer at record zero and clears any previous playback and archive state. The "latest game" id selects the newest retained game.
- `resume()` re-handshakes at the exact contiguous receive cursor and digest. It keeps received records and the independent playback cursor. It uses a new generation; reusing the old one would let a delayed pre-resume GameStart name the old cursor while still passing the identity check. The source may have restarted with a fresh sequence space, so the inbound window restarts.
- After an accepted Terminal, `resume()` does not re-handshake. The Terminal proves the receive side is complete and the archive cannot grow. Re-handshaking would discard the only post-tail proof and turn an offline catch-up into a timeout.
- The source retransmits GameStart until it receives InitAck. A retransmission can be reordered behind valid record batches, so the receive cursor may already be past the handshake's resume point. The viewer proves that the immutable prefix still names the active generation; it does not require the live cursor to stay frozen there.
- When GameStart is accepted, the viewer arms the ordinary cumulative ack heartbeat at once. A resume can land on the source's current tail and receive no new data for an arbitrary time; without acks the source would idle-evict a healthy viewer after the one-shot InitAck.
- A duplicated or replayed datagram is not reprocessed. Legitimate retransmissions always carry a new sequence.

### Records and events

- Records and events are folded into one chain by a drain that takes every buffered item that is now contiguous, events first at each boundary. A record that follows an event derives from the post-event chain value.
- Each buffered record remembers how many set events must already be folded before it may be applied. A record is never folded before every event that precedes it. A dropped event therefore produces a stall, not a silently diverged digest.
- The viewer remembers which event index the drain is waiting for (`0` when not stalled) so the freeze diagnostic and the periodic link line can name it. Without it a viewer starved of one event looks identical to one whose network went quiet.
- A batch's declared base digest can be checked on arrival only once every set event on that boundary has been folded. Until then the drain is the authoritative check.
- An event that claims an already sealed chain position is refused.
- A duplicate batch marks the ack dirty, which also repairs a lost cumulative ack.
- Delayed pre-terminal batches may arrive after Terminal, but a sealed archive can only retransmit records strictly before its immutable cursor.

### Terminal

- A Terminal is not accepted while any pending record or event sits at or beyond its frontier. That would acknowledge one tail while holding evidence for a longer set.
- When the source repeats Terminal because the TerminalAck was lost, the viewer re-arms exactly one reply. Terminal reliability is primarily source-driven; the viewer's bounded resend (8 sends) closes the window where the source has already retired its terminal timer, without keeping a completed slot alive forever.
- The cumulative ack heartbeat stays armed while playback trails the terminal. A source can send Terminal immediately after a resumed InitAck at the receive tail, before the viewer's first ordinary ack reaches the wire.
- After the complete receive tail and the Terminal proof are local, transport loss cannot invalidate playback. Local playback finishes from history even if the source disappears.

### Playback verification

`peekPlaybackRecord()` returns the next record without moving the playback cursor. After simulating it, the caller reports the observed pre-state and post-state hashes:

- The observed pre-state hash proves this record's archived pre-state.
- The latest observed post-state hash is remembered and checked against the Terminal's post-tail state hash when this is the final record.
- Adjacent records may use different hash profiles across a frontend/gameplay or layout boundary, so no cross-record equality is assumed.
- A Terminal that arrived first is completed at this point. A Terminal that arrives later verifies the remembered post-state before any TerminalAck is sent.

The viewer also exposes the verified set timeline: the event index, the set score and the current match.

### Source status and liveness

An accepted Heartbeat is source liveness, deliberately separate from archive progress. It keeps the link alive while a paused source publishes nothing. Its source phase distinguishes a paused or held source from a dead link, so the runtime does not churn resume generations because the archive stopped growing.

Activity and progress are tracked separately on both sides. Activity is any admitted, correctly scoped inbound traffic. Progress is forward protocol movement only.

### Reject and transport loss

- Reject is the source's refusal at handshake and also its explicit post-admission failure message (archive rotated past the viewer, archive disappeared, or a retained game expired). The viewer honours it in every phase.
- A Reject naming the "latest game" id is accepted as a wildcard for the game. A host refusing before any game is bound has nothing more specific to say. The identity fields still have to match exactly: the wildcard relaxes which game a refusal is about, never who it is about. Requiring an exact game echo makes a viewer that asked for a specific game discard every refusal and hang.
- An explicit transport terminal (for example the relay sending a spectator Detach) enters as RouteLost. It is a transport terminal, not a malformed datagram, and never degrades into an infinite wait. Only RouteLost enters this way; protocol failures still enter through the datagram path. If a Terminal already made the receive tail self-contained, playback is allowed to finish.
- `detach()` arms an authenticated Detach so the source frees the slot at once instead of waiting for the idle timeout. Nothing else is sent afterwards. A pre-game viewer that already owns a one-use caster reservation can send a record-zero Detach before GameStart arrives, scoped by session capability, endpoint and generation.
- `migrate()` arms an authenticated endpoint migration at the current receive cursor, with the caster-issued grant when the deployment requires one. Zero grant fields mean cursor proof only.

### Relay ingest mode

A relay consumes a verified QSP stream but never simulates it. In relay ingest mode the viewer does not grow playback history. It keeps an exact contiguous suffix (1024 records and 256 events by default; zero is invalid) for downstream export and duplicate verification.

- The reported digest names the fully accepted interleaved chain at the next record and event. It is not a digest of the retained suffix.
- The chain value immediately before each retained record is stored, because an event may sit between two records and the value cannot always be re-derived once the preceding record ages out.
- A retransmit of an old record is harmlessly ignored only if the exact accepted body is still in the suffix. Otherwise the viewer fails closed. A caller must resync; it must not treat an unavailable historical record as accepted.
- These limits bound only the export suffix. The set timeline's integrity state is capped separately by the protocol maximum.

### Pending-parent handoff

A topology handoff can move a viewer to a new parent source without a resume. See [Spectator-Topology.md](Spectator-Topology.md) for the control plane. On the data plane:

- The socket owner normally sends every viewer packet to its one active source. During a handoff, one exact activation-bound Hello goes to the one pending candidate while the old source stays active. The packet is marked with a routing hint and the activation id; the transport's route gate compares the id to its armed activation before sending. The hint is not a credential and not a generic migration capability.
- The Hello keeps the viewer's generation and the exact control-plane-proved cursor. It is sent only while the current source is healthy and the local chain cursor still equals the proved cursor.
- The candidate's GameStart is parsed against a separate replay window. Until the route gate commits, packets from the active source keep using the ordinary window, so a malformed candidate cannot poison or fail the old stream.
- Only the candidate's response to the activation-bound Hello is the transition proof. A heartbeat, record or other packet from it is not.
- After the route gate commits, the viewer promotes only the candidate's replay window and handshake cursor. Identity, generation and verified history are kept.

## Buffering, catch-up and the wait ladder

The playback policy is pure code in [SpectatorPlaybackPolicy.h](../src/game/SpectatorPlaybackPolicy.h); the game runtime calls it from its spectator driver. Records arrive at about 60.6 per second, so 36 records is about 0.6 seconds.

### The cushion

A live viewer is latency-biased: being a few seconds behind costs an observer nothing, and every visible hitch costs the picture.

- Playback primes when 36 records (~0.6 s) are buffered. The live target is also 36 records.
- After an underrun, playback resumes at 24 records (~0.4 s) instead of the full prime. The elastic cadence rebuilds the rest.
- Each underrun episode (primed, then empty) raises the live target by 12 records (~0.2 s), up to 48 extra (84 total, ~1.4 s), decaying by 1 record every 15 seconds of healthy playback. Priming, rebuffering and the catch-up band move with the bonus. The elastic watermarks do not.
- An empty buffer counts as an underrun only when the source had something the viewer failed to get: the source frontier is unknown, or it differs from the viewer's received cursor. Draining to empty because the match is not advancing is not an underrun and does not grow the cushion.

Priming has three escapes besides a full cushion. An empty buffer never primes.

- A terminal has arrived. A sealed archive is finite and can never grow to the threshold, so waiting for it deadlocks every short archive.
- The phase is complete.
- The source holds nothing more: the frontier carried in the Heartbeat is known, equals the viewer's received cursor exactly, and has not moved for 2 s (two heartbeats). This covers a source that is alive but held: a netplay pause, the rendezvous before a match, a loading screen. The source keeps heartbeating through a hold, so no timeout ever arms.

The frontier match is exact, not "at or past". Records sent after a Heartbeat often arrive before the next one, so a live viewer is often briefly past the last frontier it was told. Being past the frontier means the reading is old. If Heartbeats are the packets being lost, an "at or past" rule would hold a stale reading still for the whole dwell while records pour in.

The dwell is measured on the source's own frontier, not on the viewer's receive rate. A slow route is still delivering records the source already made, and those are worth waiting for.

### Elastic slow-down

Below 18 records (~0.3 s) of queued play the viewer reduces record consumption by repeating the last presented frame at evenly spread slots. It never invents or skips a record.

| Buffered records | Speed |
| --- | --- |
| 18 or more | 1000 permille |
| 12 to 17 | 970 |
| 6 to 11 | 900 |
| 1 to 5 | 750 |
| 0 | 0 (hold) |

The cadence uses a Bresenham-style credit: 900 permille spreads 90 advances over 100 slots instead of clustering ten holds. The watermarks sit below the rebuffer level, so a healthy viewer at its target never touches them.

### Catch-up

- In gameplay, automatic catch-up engages above the live target plus 30 records (66 records, ~1.1 s with zero bonus) and disengages only at or below the target. Everything inside the band is kept as margin and never chased. Automatic catch-up is disabled during `--from-start` archive replay until the viewer reaches live or requests catch-up.
- Outside gameplay (menus, character select, loading, results) catch-up engages whenever anything sits above the live target and runs at the maximum.
- A viewer's jump-to-live or fast-forward request runs at the maximum in any phase, staying latched across brief receive-buffer dips until playback is within the live target of the source frontier. It terminates even when no automatic episode was entered.
- Gameplay has two rungs above the hysteresis band: gentle 2x inside the sprint band, and a latched 24x sprint once backlog exceeds the live target plus 120 records (156 records, ~2.6 s with zero bonus) or during the initial join backlog. The maximum is 24x.
- A fractional speed is paid with the same credit scheme as the elastic cadence, never as a burst.
- One outer presentation slot may run several archived ticks. The real bound is a wall-clock slice per slot: 24 ms in gameplay (about ten ticks, so a catching-up viewer presents near 40 Hz) and 60 ms outside gameplay.
- Catch-up must yield on a dispatcher boundary, a gameplay boundary, a phase boundary, or whenever the current scene differs from the requested scene. The game consumes a scene request outside the hooked dispatcher, so another archived tick before that transition would observe the old scene.
- The estimated time to live shown to the viewer is the excess divided by the net closing rate (speed minus 1x). It is a readout and never a control input.

### What BUFFERING means

The viewer's wait has four named kinds, shown in the window title:

| Kind | Meaning |
| --- | --- |
| Filling | records are coming and the cushion is not full yet |
| SourceIdle | the viewer holds everything the source has, and the source is not moving |
| AwaitingEvent | records are in hand but held for a set event |
| Joining | playback has not started: the boot rendezvous |

### Viewer runtime waits

| Wait | Bound | Ends when |
| --- | --- | --- |
| GameStart (joining before a match exists) | 300 s | the match starts; or the source is gone |
| Source silence while waiting for GameStart | 45 s | any source contact resets it |
| Start rendezvous (GameStart in hand) | 30 s | deterministic boot reaches the source's held phase |
| Gameplay entry retry | 30 s, or 2 s with an unchanged local hash | the expected pre-state hash is observed |
| Layout hold | 10 s | the local layout refresh settles |
| Idle dwell (prime escape) | 2 s | see the cushion rules |

The GameStart wait has three distinct failure verdicts: the source was answering and stopped (45 s without contact), the source never answered this process at all (45 s since the wait began; the caster proved a route from its own socket but the runtime that inherited it was never answered), and the match never started (300 s with a live source). Each verdict has its own exit message.

The gameplay entry retry applies only before a segment is active: a mismatching nonzero pre-state hash is retried for up to 30 s, because a late viewer can reach the boundary a few outer-loop iterations before the players publish the first gameplay pre-state. The retry ends early once the viewer's own hash has stayed the same for 2 s: a state that has stopped changing will not converge, and the viewer should not sit frozen for the full 30 s before reporting it. An active segment, or a zero hash, rejects at once.

The layout hold is local work. Nothing the source does can end it, so it has its own deadline.

A zero dispatcher return means different things by scene: in the menu or character select it quits the process, in a match it returns to character select. The source seals only at the former boundary and does not change the return value.

### Route and session bounds

The session and route layers contribute these bounds.

| Wait | Bound | Owner |
| --- | --- | --- |
| Control exchange | 3 attempts, 250 ms apart, only while 12 s of budget remains | preflight |
| Direct and punched race | 3 s | preflight |
| Punch assist | 10 s, lookups every 1 s | preflight |
| Retry race | the rest of the budget minus the relay reserve | preflight |
| Relay reserve | min(5 s, budget / 3) | preflight |
| Relay "source not registered yet" retry | relay's retry-after or 500 ms per attempt, inside the budget | preflight |
| Source handshake (awaiting InitAck) | 10 s | source |
| Source idle (silence) | 15 s | source |
| Source no progress | 30 s | source |
| Source awaiting TerminalAck | 15 s | source |
| Viewer TerminalAck resend | 8 sends, 250 ms apart | viewer |

Relations that must hold:

- The 45 s source-gone bound is longer than the source's 15 s idle timeout. The source retires a viewer without telling it, so this bound is the only thing that ends a stream whose source walked away, and it must outlast the source's own patience or the two race.
- The 2 s idle dwell survives one lost Heartbeat and is shorter than the 45 s source-gone bound, so the prime escape fires on a source the viewer still trusts.
- The 30 s start rendezvous is shorter than the 300 s GameStart wait: by then the source has proved it is there.
- The game runtime must reach every bound. A bound nothing calls ends no wait.
- The runtime that adopts a preflight socket must send its first accepted Hello inside the source's 10 s handshake deadline. That is why the sequence handoff matters: a runtime that restarts its sequence loses one 250 ms resend per sequence the preflight spent.
- The punch assist matches the players' own 10 s punch window. The source's registration refreshes every two seconds and its burst toward a viewer runs for ten.
- The Heartbeat interval (1 s) is far below every liveness bound, so a held or paused source never looks dead.
- The retransmit timer (350 ms) stays above the supported 300 ms RTT.

The production playback tests assert the behaviour the cushion must deliver under a stable 300 ms RTT profile and a jittery profile (about 200 ms mean RTT, a 100 ms one-way leg with ±65 ms variance, roughly one packet in 29 delayed enough to be reordered) with one lost data batch: the initial prime reaches at least the startup buffer size, playback primes exactly once, there are no underruns, the buffer never empties after priming, and automatic catch-up runs at most one episode. A high initial backlog may need one convergence episode; repeated catch-up is the oscillation the test guards against.

## Saving a replay from a spectated stream

[SpectatorReplaySaveAdapter.h](../src/client/spectator/SpectatorReplaySaveAdapter.h) saves replays on the viewer's caster from the QSP4 stream. The viewer sidecar commits into the connected archive first. The adapter is a sibling consumer of those validated commits; it never sees raw packets or presentation ticks.

- It runs only on the replay-save worker and performs at most a caller-given number of sink operations per call, so it never blocks the viewer network owner.
- The concrete replay writer stays private to the caster. The adapter talks to a small transaction sink.
- A backfill scan may meet a range that was already saved before a toggle. That range stays live-view data only.
- Connected-set metadata is not a replay boundary. It is not copied unless the producer mapped it inside a frame's event list.
- Palettes are copied into the saved file so the replay keeps the colours the match was played in. A sink that cannot store a palette returns false and the save still succeeds: the replay is complete, in the characters' own palettes.

## Files

| File | Holds |
| --- | --- |
| [SpectatorRoute.h](../src/client/spectator/SpectatorRoute.h), [SpectatorRoute.cpp](../src/client/spectator/SpectatorRoute.cpp) | spectate key parser, target and candidate model, failure taxonomy, preflight state machine, production `RouteIo`, relay lane client, route migration, log redaction |
| [test_spectator_route.cpp](../src/client/spectator/tests/test_spectator_route.cpp) | scripted-`RouteIo` tests for every preflight outcome, the relay envelope and the socket handoff |
| [SpectatorSession.h](../src/spectator/SpectatorSession.h), [SpectatorSession.cpp](../src/spectator/SpectatorSession.cpp) | `SpectatorSource` fanout and `SpectatorViewer` receive state machines |
| [SpectatorSetArchive.h](../src/spectator/SpectatorSetArchive.h), [SpectatorSetArchive.cpp](../src/spectator/SpectatorSetArchive.cpp) | set event model, event digest fold, timeline order rules, match index |
| [test_spectator_production.cpp](../src/spectator/tests/test_spectator_production.cpp) | fairness, control reservation and playback tests at production budgets; grant and relay adapter tests |
| [SpectatorPublisher.h](../src/game/spectator/SpectatorPublisher.h), [SpectatorPublisher.cpp](../src/game/spectator/SpectatorPublisher.cpp) | game-side publication ring, pipe framing, worker, terminals |
| [SpectatorPublisherV4.cpp](../src/game/spectator/SpectatorPublisherV4.cpp) | QSP4 connected-publication queue with reserved End and Seal slots |
| [SpectatorReplayPublisherV4.h](../src/game/spectator/SpectatorReplayPublisherV4.h), [SpectatorReplayPublisherV4.cpp](../src/game/spectator/SpectatorReplayPublisherV4.cpp) | adapter from the replay recording coordinator to the QSP4 stream |
| [SpectatorReplaySaveAdapter.h](../src/client/spectator/SpectatorReplaySaveAdapter.h), [SpectatorReplaySaveAdapter.cpp](../src/client/spectator/SpectatorReplaySaveAdapter.cpp) | viewer-caster replay saving from validated QSP4 commits |

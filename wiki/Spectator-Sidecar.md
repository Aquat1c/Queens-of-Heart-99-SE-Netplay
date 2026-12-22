# Spectator sidecar

The spectator sidecar is the caster-side service that serves viewers. The game process only publishes confirmed records; the sidecar, which lives in the caster (launcher) process, owns the viewer UDP socket, the archive, admission, and the drain after the game closes.

Related pages: [Spectating](Spectating.md) for the viewer side and the join flow, [Spectator protocol](Spectator-Protocol.md) for the QSP wire format, [Spectator topology](Spectator-Topology.md) for the relay tree and the topology authority.

## Why it is a separate service

The game must not own the viewer socket, the archive, the admission state or the terminal drain. If it did, an ordinary host close would cut off every lagging viewer, a flood of malformed spectator datagrams would cost CPU on the player pump, and an archive allocation failure could end the match.

The data flow is:

```
host/client game: confirmed publisher
        | bounded nonblocking records and set events (named pipe)
        v
caster spectator sidecar
  bounded segmented spool | source fanout | admission + per-viewer grants
  ingress token buckets | coalesced diagnostics | sealed-tail drain
  bounded post-game retention | typed status for the caster UI
        |
  direct / punched / relay
        v
viewer game
```

There is one sidecar per caster process. It runs on its own worker thread at below-normal priority, so nothing in it runs on a path the player match depends on. The worker sleeps about 4 ms between service turns.

## The three invariants

Each one has its own regression tests.

- A. The sidecar never invents a `postTailStateHash` it does not possess. A silent upstream loss seals as an explicit truncation of the longest prefix whose post-state the sidecar can prove. It never seals a fabricated proof of a tail it did not receive.
- B. Spool corruption or disk exhaustion stops admitting viewers and seals or reports a spectator-service failure without altering the players. No spectator condition reaches the player match. `SidecarStatus::playersUnaffected` is true in that case and the caster treats the failure as advisory.
- C. Ingress token buckets run before any expensive decoding, and diagnostics are time-windowed and byte-budgeted. Sustained hostile traffic can grow neither the CPU cost per packet nor the log file without bound.

## Seams and testing

The service is driven by a caller-supplied monotonic clock and two injectable seams:

- `PublicationChannel`: game to sidecar. The production implementation is a named pipe.
- `SidecarTransport`: the viewer UDP socket.

Either seam may be null. A null transport means "no socket yet" (tests call `onDatagram` directly). A null channel means publication arrives through `publish()`.

Because of this the tests step the service from the test thread with a fake transport and an injected clock: no socket, no pipe, no wall clock. Real `SpectatorViewer` instances are attached through the fake transport, so drain and completion assertions exercise the real protocol. The fixture uses a deterministic, injective state-hash schedule where `stateHashFor(k)` is the canonical state before record `k`, which is the post-tail state of the prefix `[0, k)`.

Wall-clock seconds (`unixClock`) are used for grant expiry only, never for scheduling. `randomU64` is a secure 64-bit source for viewer and grant identities.

## Publication channel (game to sidecar)

The game writes into a bounded preallocated ring and never blocks on the sidecar. The sidecar reads frames from the named pipe `ipcSpectatorSidecarPipeName(pid)`.

### Frame layout

The constants mirror the producer's framing in [SpectatorPublisher.h](../src/game/spectator/SpectatorPublisher.h). They are mirrored, not included, so the sidecar header stays free of game-side dependencies. Both sides must stay identical. Both use the same CRC-32C implementation.

| Offset | Field |
| --- | --- |
| 0 | u32 magic, `QCPS` little-endian (`0x53504351`) |
| 4 | u16 schema version (3) |
| 6 | u16 kind (`PublicationWireKind`) |
| 8 | u32 sequence, per connection, from 1 |
| 12 | u32 param0 (Confirmed: record count) |
| 16 | u32 payload bytes |
| 20 | u32 payload CRC-32C |
| 24 | u64 game id |
| 32 | u32 header CRC-32C over bytes 0..31 |

The header is 36 bytes. A frame is at most 2 MiB. Every length is checked against that limit before any allocation.

### Kinds and payloads

| Kind | Value | Payload |
| --- | --- | --- |
| Hello | 1 | game id u64, schema version u32, reserved u32 |
| Start | 2 | game id u64, contract u64, initial state hash u64, initial digest u64, first timeline frame u32, p1 delay u16, p2 delay u16, rollback window u16, reserved u16, metadata length u32, metadata |
| Confirmed | 3 | `param0` records of 32 bytes each: record u32, timeline frame u32, p1 u16, p2 u16, reserved u32 (must be 0), state hash u64, rolling digest u64 |
| (not assigned) | 4 | a frame of this kind is refused |
| Seal | 5 | reason u16, reserved u16, exclusive record cursor u32, prefix digest u64, post-tail state hash u64 |
| TailProof | 6 | record cursor u32, reserved u32, post-tail state hash |
| PublicationFault | 7 | `PublishDisableReason` u16, reserved u16, accepted record cursor u32, prefix digest u64, post-tail state hash u64 |
| ConnectedDescriptorV4 | 8 | QSP4 connected-set descriptor |
| ConnectedPublicationV4 | 9 | one complete QSP4 Begin/End transaction |
| ChainedSetEvent | 10 | one chain-stamped set event |

Rules of the decoder:

- Every header and payload field is validated before anything is appended: magic, version, kind, both CRCs, exact declared lengths, every reserved field. The kind is bounds-checked in two places; a new kind must widen both.
- Decoding is staged. A frame that fails halfway leaves the output untouched, so a truncated or corrupt batch is never half-applied to the spool. A malformed frame fails the channel.
- A Confirmed batch is expanded into one Record event per record.
- A Seal or TailProof with a zero post-tail hash is not a proof. A Seal like that seals as a truncation. A TailProof with a zero hash or a zero cursor is refused.
- A fault reason must be 1..5 (the producer's last defined value is `InvalidRecord`, 5) and must equal `param0`. Zero (`None`) is never a fault. Unknown future reasons are refused so an older caster cannot misreport them.
- A QSP4 publication is already one complete Begin/End transaction. Partial fragments never enter the local channel.

`decodePublicationFrame` decodes one complete frame from a contiguous buffer. It is exposed so the producer/consumer contract has a regression that needs no pipe, game process or thread.

### Consumer events

The channel turns frames into `PublicationEvent` values: Start, Record, Seal, Pause, LossReport, TailProof, a chained set event, and the QSP4 connected descriptor and publication.

- The event sequence is strictly monotonic from 1. A gap is a silent upstream loss and is treated exactly like an explicit LossReport. A sequence below the expected one is a replay and is ignored.
- Seal and LossReport carry the producer's exclusive accepted record cursor and the digest of exactly that prefix. Both are mandatory for a clean Seal. A fault may carry them so the sidecar can keep a fully proven prefix, but the result is still a truncation.
- `hasPostTailProof == false` means the game could not prove the post-tail state. The sidecar then seals a truncation.
- A LossReport carries a numeric mirror of the producer's `PublishDisableReason`.

`drain()` is nonblocking, appends at most `maxEvents` events and returns -1 once the channel has failed. One service turn drains at most 1024 events so a saturated channel cannot monopolise the turn. The pipe reader queues at most 65536 events.

### Disconnect and reconnect

- The producer restarts its sequence at 1 on reconnection. A second Hello is accepted but emits an explicit LossReport: a reconnect can recover liveness, never continuity. The result is a truthful truncation, not a silent cursor reset. Reusing the same named-pipe instance is the production reconnect path.
- `connected()` is false once the publisher is gone, whether by normal exit or crash. `reconnectPending()` is true only while a bounded reconnect accept (2000 ms) is still possible.
- The reader publishes reconnect intent before it clears `connected`. The service thread samples both flags between any two stores; a transient false/false pair would be read as final EOF.
- EOF is not loss until every event the reader already queued has been consumed. A terminal can sit behind more than one turn's 1024-event budget. Sealing early would overtake that valid terminal and falsely truncate an exact stream. For the same reason a terminal or fault already accepted by the reader is never overtaken by a later transport failure.
- When the publisher dies without a proven boundary the sidecar seals a truncation.

## Committing records

### One-record hold-back

Record `k` is committed to the spool only after record `k+1`, or a proven seal, proves the post-state of `k`. The arriving record's canonical pre-state hash is the proof of the held record's post-state. This is what makes invariant A possible without fabricating a hash.

`commitPending` has exactly two callers: `applyRecord` (pre-state of the arriving record) and `applyTailProof` (a quiesced source states the hash outright). It returns false and commits nothing when nothing is held or the proof is absent. As a defence in depth, appending the held record must produce exactly the digest that was checked beforehand without mutating the archive.

The sidecar also remembers the newest post-state the source proved for the committed prefix (a record's pre-state hash, or a TailProof frame). A later truncation then seals the committed prefix with the proof it really has, not with "no proof". The value is never derived. The empty prefix's post-state is the descriptor's initial state hash, which the source proved.

### Tail proofs

Hold-back alone leaves the viewers of a source that stops advancing (a cooperative hold, a product pause, a suspended frame thread) one record behind a picture that will not move. The source therefore emits a TailProof: the post-state of the record the sidecar is holding, without sealing.

- `tailRecordCursor` is the number of records the publisher has published. `postTailStateHash` is the state after record `tailRecordCursor - 1`. The held record's index is the committed count, so the proof is accepted only when its cursor is exactly one past it.
- An absent proof, a zero hash, or a cursor naming a different prefix leaves the record held.
- With nothing held, a proof that names exactly the committed prefix is still stored for a later truncation.
- A repeated proof is idempotent. Publication resumes contiguously afterwards and the stream again holds exactly one record.
- Status counts tail proofs received and the subset that released a held record.

### Sealing

`sealTruncated` seals the longest prefix whose post-state the sidecar can prove and drops the rest.

- A clean seal needs the authoritative cursor and prefix digest from the publication frame. No caller outside the publication frame owns them, so the legacy `stop` request without them can only produce a truncation, even with a nonzero hash.
- A game that asks for a clean `MatchEnded` seal but cannot prove its tail gets a truncation. The terminal reads as a failure a viewer can act on.
- A fault is terminal even when its proof is exact. Exact proof only lets the sidecar keep every accepted record before sealing the result as truncated.
- With no records at all, the only provable post-tail state is the descriptor's initial state.
- `SidecarStatus` reports whether the seal is a truncation, and how many records the publisher produced that the sidecar could not prove.

Example: after a publication gap with 20 records published, 19 are committed and the 20th was held; the seal proves the pre-state hash of record 19.

### Set events

Set events share the records' rolling digest chain. The producer stamps each event at an exact record boundary and folds it into the chain there. The sidecar must append it at the same boundary or the next record's digest cannot be verified.

- The archive frontier can lag the wire by the one held-back record, so events wait in a small queue until their boundary commits. The queue holds at most 32 events. An overflow, a gap, or a digest mismatch is chain disagreement and fails the service like a corrupt record.
- A set event is never dropped for arriving early. An event published before the match descriptor opens the archive waits in the same queue, and `beginGame` drains it. The records after it declare it in their `baseEventIndex`, and a viewer refuses to fold a record in before every event that precedes it. One dropped event therefore wedges every viewer of the match, and no retransmission can deliver something that was never stored.
- When an event is queued before the archive opens, the sidecar logs `set event N held at record M`.
- A set event arriving after the seal is refused and noted as a publication gap.
- The periodic summary carries `archiveEvents=`. An archive holding zero set events while its records declare one is the wedge shape above.
- A palette event changes no roster, frame or tally, so it does not touch the presence projection. It exists for the viewer's screen and the saved replay.
- A committed record may be the boundary a held set event was stamped at. The commit hook drains the held events.

### Starting a game

- One connected set per sidecar lifetime: a second Start is ignored.
- The game and the sidecar receive the same launch identity over IPC before either starts. The private publication prefix has no field for it, so the sidecar binds the launch proof to the descriptor itself. QSP v4 carries the bound descriptor to every viewer. A sidecar configuration cannot substitute a different executable or content assertion.
- `beginGame()` canonicalises an omitted initial digest. The accepted archive descriptor, not the pre-archive publication copy, is the source-root identity.
- The source answers idle and paused viewers with a Heartbeat that carries the current phase, so "no inbound traffic" is never the viewer's only signal.
- Retention never rotates away history a live viewer still needs and is never pinned by a retired viewer.

### Presence projection

The live-presence fields in the status (roster, score, per-game lens) update only after a QSP4 connected publication commits, so a speculative rollback frame is never advertised. The completed-game tally is recomputed, not incremented, so duplicates and late reads cannot count a game twice. Returning to character select clears the roster but keeps the connected-set score. The QSP4 fields are additive; QSP3 live-view status is unchanged.

## Spool configuration

- `maxRetainedRecords` defaults to 720000, about 3.3 hours at 60.6 records per second. `maxRetainedBytes` defaults to 32 MiB and measures actual record segment allocation. Both are ceilings; the stricter one wins, which is preferable to reaching `ArchiveFull` mid-session.
- `retainAllRecords` keeps the whole connected set for a short local session.
- The bound fields are applied to `ArchiveConfig` by member detection, so the file compiles whether or not the archive has them.
- The archive allocates in whole segments. For small bounded configurations the segment size is chosen so that the head and tail segment overlap at a rotating boundary also fits: just before a new tail segment opens, up to one segment minus one record plus head padding is still resident.
- `firstAvailableRecord` in the status is above zero once the spool head has rotated.
- Per-viewer archive liability is capped at `maxViewerUnackedRecords` (8192) and `maxViewerUnackedBytes` (512 KiB). Both are measured from the smallest backlog the viewer has had since it entered streaming, so a late joiner or a re-attach that starts further behind than the cap is not retired for the backlog it arrived with. Crossing either retires only the lagging viewer. A viewer that never completes InitAck stays at cursor zero and loses only its own slot when the archive rotates.

## Transport and port handling

### The socket

- `listenPort == 0` binds an ephemeral port. A bind failure disables spectator serving with an exact reason and never aborts hosting.
- The caster can hand over an already-bound socket (`preboundSocket`, a Windows `SOCKET` carried as `uintptr_t`; all bits set means "bind normally"). The caster binds port 0, reads the exact endpoint, advertises it through authenticated control, and transfers ownership. The transport adopts the handle exactly once. It must not close and rebind the numeric port.
- `startSidecar` takes RAII ownership of the prebound socket before it inspects any global state, because the caller has already released the raw handle. Every early refusal (a sidecar already running, a publication-pipe failure) closes it exactly once. Adoption is not deferred to `SpectatorSidecar::start()`.
- A prebound socket does not bypass the source's admission contract.
- `recvFrom` returns bytes received, 0 for nothing pending, -1 for a socket error. One service turn reads at most `ingressDatagramBudget` (128) datagrams.

### AutoPunch on the same socket

Source-side AutoPunch runs on the exact UDP socket that serves QSP viewers. A second helper socket would advertise a NAT mapping no viewer traffic uses.

- The relay address is an already-resolved IPv4 endpoint. DNS belongs to the caster's bounded resolver, not the service thread. If the caster cannot resolve the relay, AutoPunch stays disabled and direct spectators work normally.
- `configureSourceAutopunch` is called only after `open()`, because it registers the bound port. It is fail-soft: a failure disables only AutoPunch and supplies an advisory diagnostic; it never closes the viewer socket.
- Registration is paced but refreshed for the whole sidecar lifetime, including a long wait before the first viewer.
- AutoPunch Mapping and Punch datagrams are consumed in the transport before the sidecar can count, rate-limit or decode them as QSP. At most 32 are consumed per service turn; the rest wait. A one-byte peer punch is transport control, not a QSP datagram.
- Mapping field zero names the remote target's registration (the viewer), not this socket's local port.
- A newly learned peer gets an immediate punch burst, even when two peers arrive in one receive batch; the peer set keeps independent timers. A Mapping arms an immediate burst, and the service turn services traversal again so it goes out in the same turn.
- `noteAdmittedViewer` lets the source start traversal on its own when the control channel admits a viewer, instead of waiting for the relay to notify it. `controlPort` is the port the viewer's control connection came from and `dataPort` is the port its spectator socket is bound to; both are host order and either may be 0. The source asks the relay about the viewer's spectator socket (the viewer registers that port itself, and the request also makes the relay notify the viewer), and at the same time punches at the address it already knows. One outbound datagram is enough on a full-cone or address-restricted NAT; the lookup covers port-restricted NATs. The first burst is sent immediately so the two sides' windows overlap.
- Lookups must carry this socket's own bound port, so the relay answers this socket and not another socket on the machine that shares the public address.

### Control-link bridge

Some NATs assign the host's advertised public port to the source socket after its AutoPunch registration begins. Control-link frames addressed to the public address then land in the sidecar's receive queue. The transport removes only the five exact control wire types and hands them to a bounded process-local queue (256 entries) read by `HostControlEndpoint`, which stays the sole protocol and admission authority. QSP, relay traffic and malformed look-alike packets stay on their normal path.

### Source relay lease

A player session paired through the integrated relay can register the sidecar as the authoritative spectator source. The source token and the resulting grant key are capabilities and are never logged.

- Registration is independent from the player session. Its state changes are advisory and never become a player error. Failure disables only relay spectators.
- Setup runs on the sidecar thread, which also owns direct viewers, the publication pipe and draining, so connecting and receiving are polled. Configuration never waits for the relay and cannot delay player launch. The first service turn starts a nonblocking connect.
- Timing: connect deadline 3000 ms, Welcome deadline 2000 ms, backoff from 250 ms up to 4000 ms, at most 8 attempts inside a 30000 ms retry window. Attempts and backoff are scoped to one outage, so a healthy lease survives many relay restarts over a long set.
- The accepted TCP connection is a lease, not a command stream. No record follows Welcome in this protocol version; an injected or corrupt record is a stable protocol failure.
- A token, room or protocol rejection is stable for the player room and is not retried, even after a clock jump.
- Losing the TCP lease invalidates the old UDP generation and enters the same bounded retry path. TCP keepalive is set to 10 s idle and 2 s interval, because a cable or Wi-Fi loss sends no FIN.
- The relay's UDP source lease is bound to the same socket that serves direct viewers. A dropped bind datagram is refreshed by the normal traversal cadence.
- While the TCP capability is still registering, the relay endpoint may emit only relay control. Those bytes are never fed to the QSP decoder.
- A half-open registration is dropped at shutdown without another handshake wait.
- A replacement registration gets a new generation and grant key. A relay grant that did not attach before the old lease ended can no longer be redeemed: its capacity is released at once and its consumed tombstone is kept through expiry. A viewer that already migrated to a direct route is left alone.
- Recovery is a low-volume event. RouteLost diagnostics are coalesced and the new generation is visible through `relaySourceGeneration()`.

### Relay viewers and virtual endpoints

The relay source adapter maps authenticated relay viewers into a reserved non-routable IPv4 namespace before QSP reaches the sidecar. An ordinary UDP peer can never present a relay-only grant directly.

- A virtual endpoint is an in-process routing key, never a network destination. Sending to an unknown or detached route fails closed and never falls through to `sendto()`.
- The transport resolves a virtual endpoint to the stable authenticated viewer identity. Quota ownership uses that identity; the relay's one physical address is not a per-viewer key. A virtual-looking route without authenticated ownership shares one limiter and quota identity.
- Ready, Detach and malformed or foreign relay bytes are transport control and never reach the QSP decoder. They surface as transport control events, drained in the same service turn as `recvFrom`, so relay capacity does not wait for a viewer idle deadline. At most one event exists per route, and routes are bounded by spectator capacity.
- A transport event may retire only the exact virtual route it authenticated. A stale notification does not evict a viewer that has moved to a direct or newer endpoint.
- Ready can be followed by Detach before the viewer's first Hello. The relay has redeemed the one-use grant, so capacity is released at once and the replay tombstone stays through grant expiry.

`traversalSummary` returns one log-safe line of traversal counters for the periodic summary.

## Ingress

`onDatagram` processes one datagram in this order:

0. Service gating, with no decode. A failed or disabled service refuses everything here.
1. Token buckets, all before any expensive decoding: whole socket, per address, per grant.
2. Topology magic check. QSR and its QTA envelope have a dedicated port. A datagram with either magic on the QSP socket is consumed here even when malformed, so the QSP socket never becomes an alternate topology ingress path. The buckets above bound this classifier.
3. Cheap structural bounds.
4. The full session-scoped decode and the source dispatch.

### Rate limits

| Limit | Default |
| --- | --- |
| Whole socket | 2400 packets/s, burst 128; 2 MiB/s, burst 128 KiB |
| Per source IP | 240 packets/s, burst 32; 256 KiB/s, burst 32 KiB |
| Viewers per IP | 4 |
| Violations before an address is parked | 64 |
| Park duration | 10000 ms |
| Tracked addresses | 512 |
| Per admitted grant | 60 packets/s, burst 16 |

- A zero-capacity bucket is unconfigured and unlimited.
- The per-address map is untrusted pre-decode state and never exceeds `maxTrackedAddresses`. When full and no idle slot can be reclaimed, unseen addresses share one stricter overflow bucket. That bucket is configured once for the service lifetime; reconfiguring it per address would hand every spoofed IP a fresh burst.
- An address first seen through the overflow bucket can become tracked after an idle entry is pruned. Its active viewer count is preserved so the node is not reclaimed while a route is live.
- A parked address is in cooldown, not just throttled. Other addresses are unaffected.
- The per-grant bucket applies once the endpoint is known to belong to an admitted viewer. The lookup is by endpoint token and costs no parsing. It throttles; it does not evict.
- A migration arrives from a token that is not mapped to a viewer yet. It is charged to the existing grant before core authentication, so endpoint changes cannot bypass the per-viewer limiter.
- Pre-decode ingress ownership and admission-capacity ownership are distinct. The first follows the authenticated relay viewer or the direct IPv4 route; the second may be pinned to the real address the control grant observed.

### Endpoint memory

- Viewers are keyed by the stable viewer identity. An endpoint is routing information, not an identity: a NAT rebind or a restarted process keeps its slot.
- Only a datagram that passed the full session-scoped decode may teach the service an address, so the reject and heartbeat path cannot be aimed at a third party.
- A bounded token-to-endpoint map (pruned above 512 entries) lets a source-generated control datagram, typically a capacity Reject, reach an endpoint that never became or no longer is an admitted viewer.
- Both endpoint maps use endpoint-token keys. The viewer map uses viewer ids. Mixing the two key domains during pruning erases healthy routes under endpoint churn.

### Hello handling

- A delayed old Hello does not rewind a healthy newer generation and does not refresh its liveness.
- A bare Hello from another endpoint is not an authenticated migration. Routing, generation and per-address ownership are not changed until the source core accepts the packet. After acceptance every outer routing and accounting map is committed as one operation.
- A same-route retry or resume changes generation transactionally after the core accepts it.
- A newer authenticated generation invalidates any topology offer or attachment until its InitAck completes. InitAck is the point where a re-bound generation is streaming again; only then may the authority reactivate the same node.
- Status evidence is generation-scoped. `handshakeResumeRecord` is the cursor accepted in the current generation's Hello and is immutable for that generation. A migration sets a new one.
- The caster's preflight admits the viewer; the game process that adopts the socket says Hello again seconds later with the same generation; only then can InitAck follow. The handshake deadline is measured from the latest accepted same-generation Hello, but never more than 30000 ms after the first admission, so retransmits cannot pin a slot.
- A Hello that is admitted but creates no source viewer state is the source's pre-game "retryable wait" (the viewer arrived before the players cleared the READY barrier and GameStart was published). The sidecar answers it with an explicit waiting Heartbeat. Without that the viewer's caster cannot tell "not started" from "unreachable". This is the Public-policy answer on the direct route; the other policies deny or hold before this point.
- Replay-window rejects are neither malformed nor liveness.
- A rejected message is logged with a named result. A rejected ACK matters most: the source then never learns what the viewer is waiting for.
- The "hello on wire" and ADMITTED log lines are gated per viewer id (once per 5 s, 64 ids tracked), because a waiting viewer says Hello four times a second.

## Admission

One shared session cookie is a capability, not admission control. A per-viewer grant binds session, source generation, viewer identity, resume cursor and digest, route and expiry to exactly one reserved capacity slot, and can be revoked without rotating the session.

### Policies

| Policy | Meaning |
| --- | --- |
| Public | Anyone holding the session cookie may watch |
| AskHost | Held pending until the host approves |
| CodeOnly | A caster-issued per-viewer grant is mandatory |
| Disabled | Spectators off; the socket is not bound and no archive is retained |

- Public on the direct route admits on the session cookie alone with no reservation. A pasted spectate code has no control channel that could have created one.
- Public over the relay also needs no host reservation. The relay has already redeemed its public bearer token into a fresh per-viewer lease before any QSP reaches the virtual endpoint. The restrictive policies still require the route-bound one-use reservation.
- AskHost is control-channel only. No production callback can approve a raw QSP identity, so a raw Hello under AskHost fails closed and allocates nothing. A control-issued pending request is answered with a waiting Heartbeat on every Hello retransmit, never a silent drop and never a Reject. Declining afterwards retires the viewer immediately.
- Disabling admission retires the optional topology authority and root first, because `service()` returns early once admission is disabled and would otherwise strand the QSR socket.

### Reservations and grants

- `issueGrant` is called by the caster's control channel before the viewer is told anything. The reservation holds a real capacity slot, so a full host fails in the viewer's caster preflight, not after its game window is open. `maxViewers` defaults to 32.
- A reservation request may carry a viewer id (0 means minted here), a route label and the peer IPv4 for the per-IP quota (0 disables that check).
- `maxReservations` (256) counts unbound reservations and consumed or revoked tombstones. At the ceiling new grants fail closed until expiry.
- Control responses can be lost. A repeated request returns the same immutable grant; it never mints a second slot or extends the deadline.
- A same-viewer route transition replaces the current slot atomically. The replacement is signed and validated first; only then is the old route retired.
- AUTO fallback is one-way: non-relay first, then relay. The inverse would let an old relay holder use the new direct grant, because the QSP Hello carries no grant id.
- Direct and punched reservations are bound to the observed public source address. Relay packets arrive through the adapter's virtual address, which is not compared with the control peer's real address.
- An accepted Hello, or an authenticated pre-attach Detach, consumes a one-use grant. The tombstone is kept through grant expiry but holds no capacity after the viewer has gone. The shorter AskHost approval deadline does not discard a consumed tombstone.
- `revokeGrant` revokes the grant and retires any viewer using it. An authenticated control-plane cancel retires active viewers and is idempotent for a consumed entry.
- When no `signGrant`/`verifyGrant` is wired, the sidecar still enforces the structural binding (session, viewer, expiry, capacity) and says so in status.
- The status shows a safe correlation tag per viewer, never the grant id or MAC. Log lines redact grants.
- Reservations, pending AskHost decisions and tombstones expire on their own deadlines even when no QSP arrives.

### Re-attach after a source-side retirement

A one-use grant is right for admission and wrong for recovery. When this source itself retires a viewer for no progress, it re-arms the reservation for 60000 ms (a runtime waits 15 s before it re-hellos).

- Only the source's own timeout earns this. A viewer that left, was declined, revoked, kicked or completed stays spent.
- Inside the window the resume point is checked against this source's own archive chain (`resumePointIsOnOurChain`), not against the original grant, because the viewer is legitimately further along. The check is forward-only and fails closed for a cursor the source cannot prove.
- It is one second chance: the window is cleared when used.

### Admission during drain and retention

A viewer arriving during the sealed-tail drain is refused. It holds no prefix for the tail to continue, and each arrival would re-pin a capacity slot and a handshake deadline and keep the closing host's caster alive. Retained still admits: watching a completed match from the start is a product feature and the drain is over by then.

## Egress

- One service turn emits at most `controlPacketBudget` (8) plus `dataPacketBudget` (24) datagrams. Control traffic (handshake, reject, heartbeat, terminal) has reserved budget and never queues behind archive backlog. A Reject goes out even with the data budget exhausted.
- Upload is bounded by `uploadBudgetBytesPerSecond` (3 MiB/s) with a 512 KiB burst.
- A Reject must echo the `requestedGameId` the viewer asked for. The viewer matches it before accepting a Reject and drops any other value, so a wrong value means a refused viewer never learns it was refused. An active viewer already holds a GameStart, so its refusal names the game being served.
- Every datagram the sidecar sends a viewer uses the source's single monotonic source-to-viewer sequence. The viewer keeps one 64-entry anti-replay window; a private counter on sidecar Heartbeats burns low sequences and makes the following GameStart look like a replay.
- The source addresses outbound QSP by endpoint token, while viewers are keyed by viewer id. The sidecar resolves across the two before accounting bytes, or per-viewer upload telemetry stays at zero.
- Heartbeats for admitted viewers are emitted by the source itself (`heartbeatIntervalMs`, 1000 ms) and are not duplicated by the sidecar.
- A kicked or denied viewer is told why and its slot is released immediately.

## Viewer deadlines

| Deadline | Default | Notes |
| --- | --- | --- |
| Handshake | 10000 ms | From the latest accepted same-generation Hello, capped at 30000 ms after first admission |
| No progress | 20000 ms | Forward progress only |
| Terminal ACK | 15000 ms | |

Stale but valid traffic cannot pin a slot. When there is no archive movement to acknowledge, authenticated equal-cursor ACK heartbeats keep a converged viewer alive in both the core and the outer owner. A viewer retired for no progress is armed for re-attach.

When a viewer is retired, its topology credential is revoked before its QSP identity is erased. Any viewer that reached source state has spent its grant.

## Phases and status

`SidecarPhase` values 1..9 equal `qnetplay::spectator::SourcePhase`, so the caster UI, the status IPC and the QSP Heartbeat name the same thing: Waiting, Active, Paused, Sealed, Draining, Retained, Expired, Failed. Value 4 is not used. Idle (0) is internal and reads as Waiting on the wire.

`SourceStatusCode` gives the caster UI one code per distinguishable state, each with distinct user-facing text: Disabled, WaitingForStart, Streaming, PausedHeld, SealedDraining, CompletedClean, PeerQuitSourceStopped, ProtocolOrArchiveFailure, CapacityRejection, RouteLostResuming, TerminalProofMismatch, RetainedPostGame, RetentionExpired.

`SidecarStatus` is a snapshot that is safe to read from any thread through the facade. It includes:

- per-viewer entries (route, state, acknowledged cursor, the Hello resume cursor, a safe tag);
- a bounded terminal history: a per-viewer terminal classification with QSP generation, kept after the active entry disappears, so one viewer's disconnect reason is never inferred from another's counters;
- counters, including how many datagrams reached the expensive decode path;
- the failure text, which is empty unless the phase is Failed or a degradation is active;
- topology and client-root diagnostics, which never contain a lease key, credential, route or grant material.

The status snapshot is const, so the service stores the newest clock it was driven with to report remaining drain and retention time.

### Periodic summary

Every 5 s with viewers, every 30 s without, the sidecar logs one account of every viewer (route, state, acked cursor, backlog, repair sends, progress and contact ages) plus traversal counters and `archiveEvents=`. This is the host-side line to read for a "can't watch" or "it stutters" report.

### Coalesced diagnostics

Diagnostics are time-windowed, not packet-count based:

- at most one line per event class per window (5000 ms);
- at most 8 lines overall per window;
- a lifetime cap of 256 KiB handed to the sink, after which the sidecar counts and drops forever.

Everything suppressed is counted and reported in the next admitted line. Event classes are independent. The sink defaults to the normal log. The window uses an explicit "started" flag, because monotonic zero is a legitimate timestamp and cannot serve as an unset sentinel.

## Lifecycle

### Start

`startSidecar(config, gamePid)` starts the service and its worker. `gamePid` selects the publication pipe; 0 runs without one. A failure never aborts the player session: the caller reports it and hosts anyway. When start fails, the object is kept so the caster UI can read the exact failure.

### Service turn

One bounded turn does, in order:

1. Drain publication.
2. Drain ingress and transport control events, service traversal, and service the separate QSR socket. QSR runs on the same worker so cache and topology mutations stay serialised with QSP publication.
3. Run deadlines and the drain and retention transitions.
4. Fan out.

### Seal, drain, retention, expiry

- Normal game close: `requestSeal` names the proven canonical boundary. The sidecar takes ownership, seals with the exact post-tail hash and reason, and begins the drain. `hasProof == false` seals a truncation.
- Drain: a lagging viewer gets `drainDeadlineMs` (8000 ms) after the seal to finish. The sidecar records how every viewer's service ended, clean or not, in a history bounded to the newest 64 retirements. With no viewers the drain completes immediately.
- `stop(drain)` returns true once every viewer has completed or expired. `drain == false` stops immediately and reports the viewers that were cut off.
- The process-wide `stopSidecar(drain=true)` waits on the same `drainDeadlineMs` the service enforces. The foreground game-close handoff therefore blocks for at most that budget.
- Retention: `retainSidecarAfterGame` completes the drain and then keeps the socket and archive worker alive for `retentionMs` (120000 ms), measured from the seal. Drain time consumes this budget. A late viewer can be admitted during retention but never extends it; expiry cuts it off at the original deadline. A later session replaces the retained or expired owner.
- After the game exits, a publication disconnect gets 2500 ms to reconnect and report its own terminal or fault. Only then does the sidecar synthesise a truncation.
- If the caster exits while a retained owner exists, the worker is joined before the thread object is destroyed and the pipe and socket are released normally.

### Failure

`failService` (spool failure, chain disagreement, injected fault) seals, stops admitting, and retires every attached viewer explicitly. Later ingress is refused before decode. Failure is terminal for the source owner: the relay-source registration is closed at once, because `retainSidecarAfterGame` returns immediately for a failed service and cannot be relied on to release the room or lease later. The transport owner is dropped after its explicit close.

A resilient-root cache failure after the primary archive accepted a record does not fail the source. Only the optional topology control plane is closed; the ordinary archive-backed stream stays available.

## Peer prefix mirroring

Both peers hold the same confirmed stream, so either caster could serve viewers. A mirror may take over only after it has proven cursor and digest continuity against the exact prefix it holds. `verifyPeerPrefix` is a pure check; `acceptPeerPrefix` verifies and then arms the service as an alternate source. A shorter consistent prefix is accepted. A divergent prefix, a wrong digest, or a peer claiming more than can be verified (`CursorAhead`) is refused and never merged. The local prefix excludes the one held record.

## Topology hooks

The optional topology authority is separate from ordinary QSP service. See [Spectator topology](Spectator-Topology.md) for the protocol. The sidecar's part:

- The authority activates only through `configureTopologyAuthority`, after the host's player sockets resumed. It binds a distinct ephemeral QSR socket and, once a live descriptor exists, initialises a per-session authority. QSR is never sent over the QSP socket. A failure is scoped to topology and ordinary QSP stays online. A QSR socket failure revokes all topology-only state in the turn that sees it.
- The root cache is configured from the accepted GameStart with the empty-prefix digest. The authority's offer cursor and the root's eligibility advance only after the archive accepted a record; startup is not stream progress.
- A topology child is never inferred from a QSP packet. Enrollment names the exact active viewer generation, and the sidecar verifies the streaming QSP binding and possession of the exact one-viewer grant before issuing a separate topology credential. These checks run in one critical section under the facade lock.
- The QSP generation is the sidecar-local route generation: it changes only after the source authenticated a retry or migration.
- A relay-ingress viewer can enrol only while the source holds a live relay lease whose topology lane is ready (a live lease, a running authority, and the relay's own topology enrolment for this generation). Its claim names the relay lease the source holds, because it cannot know the source-local virtual key. Direct and relayed claims never match each other's records. The legacy V1 response has no relayed-QSR offer block, so relay-ingress enrolment is refused there. If the lane grant cannot be minted, the reservation is released and the viewer stays an ordinary spectator.
- The relayed-QSR lane reuses the source-relay capability: same relay, same room, same host registration token. A refused lane disables only relayed topology enrolments.
- Relay assignment, paired activation and client-root reparenting are explicit host selections. The UI passes viewer ids and generations from a status snapshot; the sidecar revalidates them under the facade lock and resolves private node ids itself. Node ids never cross the caster/UI seam. The sidecar never elects a participant, substitutes a node, or changes ordinary admission when the authority rejects a choice.
- On rebind, the old credential is notified before its QSR binding is cleared. A failed rebind does not leave the former endpoint authorised on QSR.
- Topology rollback never releases the ordinary viewer reservation.
- At stop, a best-effort revoke is sent while the authority still owns the child credentials and the QSR socket. The client-side liveness deadline is the fallback for a crashed host.

## Client-private collector

A joining player's caster runs a default-off collector (`clientPrivateRoot`, started through `startClientPrivateSidecar`). It keeps a bounded archive and a bound QSP socket but is not a public spectator service.

- The entry point refuses ordinary or public configurations. `start()` re-checks several independent constraints before it binds a socket or accepts publication.
- All external ingress and grant issuance fail closed. Public packets are rejected before decode. The policy cannot be changed, even by a stale control call. It never mints topology credentials.
- A one-shot local named-pipe receiver accepts the injected runtime's RuntimeApplied record. The caller validates the receipt against its launch; `confirmClientPrivateRuntimeApplied` only records it. It activates nothing.
- `clientPrivateRootStreamFacts` returns a bounded read-only snapshot of the confirmed stream. It is unavailable until the receipt was confirmed and a coherent confirmed prefix exists with complete identity facts. The stream root identity is the canonical GameStart fingerprint, not the raw game id.
- `prepareClientPlayerRootQsr` binds the client-root QSR socket to port 0 before the claim names it, so the claimed route is the socket the authority pins. It is idempotent.
- `armClientPlayerRoot` accepts verified enrollment facts, decodes and signature-checks the host-signed grant first, and starts a bounded assert loop on the prepared socket: one datagram every 500 ms until acknowledged or a 15000 ms local deadline. The authenticated grant echo is the acknowledgement. Only the exact authority QSR source is consulted.
- Serving starts only when the host's final signed commit arrives. The collector then admits exactly the activation-bound viewer, at the signed handoff cursor, using the normal source, archive and viewer accounting.
- `withdrawClientPlayerRoot` stops the assert loop, wipes the credential, retires attached viewers through the normal terminal path, and closes the QSR socket. The collector keeps running.

## Process-wide facade

[Main.cpp](../src/client/Main.cpp) uses free functions that wrap the single sidecar under one mutex: start, status snapshot, request seal, stop, retain after game, the host controls (policy, approve, kick, revoke), `sidecarNoteAdmittedViewer`, the client-root calls and the topology selections.

## Known coverage gaps

- A chained set event published before the match descriptor opens the archive is not covered by a test; the fixture's publish ordering does not reach that branch. The runtime log line and `archiveEvents=` make the condition visible.
- Re-attach on a consumed pass after a source-side retirement is not covered by a test. Coverage needs a fixture where the reservation survives retirement and is marked consumed.

## Files

- [SpectatorSidecar.h](../src/client/spectator/SpectatorSidecar.h): configuration, status types, the two seams, the service class, the facade.
- [SpectatorSidecar.cpp](../src/client/spectator/SpectatorSidecar.cpp): frame decoding, the service, the UDP transport (AutoPunch, relay source lease, control bridge), the pipe channel, the worker and facade.
- [test_spectator_sidecar.cpp](../src/client/spectator/tests/test_spectator_sidecar.cpp): deterministic regressions for the invariants, admission, framing, relay lease and socket ownership.
- [SpectatorPublisher.h](../src/game/spectator/SpectatorPublisher.h): the game-side producer of the publication frames.

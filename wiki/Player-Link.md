# Player link

The player link is the in-game UDP link between the two game processes. [NetplayCore.h](../src/netplay/NetplayCore.h) holds its state. The message layouts are on [Wire protocol](Wire-Protocol.md); the rollback session that produces and consumes the inputs is on [Rollback and pacing](Rollback-and-Pacing.md).

## Shape

`NetplayCore` is deterministic and socket-free. The socket pump owns the socket. It feeds each fully received datagram to `onDatagram` and sends whatever `pollOutbound` returns. The pump calls `pollOutbound` even while the simulation is stalled; that call produces both the immediate sends and every time-driven retransmission and keep-alive. Tests drive the same API with fake endpoints and a fake clock.

The core has no clock of its own. The pre-establishment liveness budget starts on the first pump poll, so an absolute tick value from a long-running machine cannot cause an immediate timeout.

`onDatagram` fully validates wire format, session, source, payload and message semantics before it changes any link, liveness, acknowledgement, ready, hash or input state.

## Endpoints

- The socket adapter copies the IPv4 address unchanged and converts the port to host order. The core treats the address as an opaque exact token.
- A host may start with no known peer port (`learnPeerPort`) and learn the endpoint from a fully validated client Hello. Endpoint policy runs after envelope, session and CRC validation.
- The source address of that Hello is not required to match the control connection's address. The 128-bit session cookie in the validated envelope is the authenticator, and with several route candidates the peer's UDP can legitimately arrive from another address (a LAN peer behind the same NAT, a hairpin through the router, a multihomed host).
- While the host is unlocked, nothing except a valid Hello can lock it or be consumed, whatever its source. Once locked, every other source is rejected.
- The compatibility id is a bundle marker that is checked on its own; the full compatibility identity in Hello is what proves the executable and content match. A mismatch is recorded with a reason the caster can show.

## Defaults

| Setting | Value |
|---|---|
| Hello resend | 200 ms |
| input resend | 50 ms |
| Ready resend | 100 ms |
| hash resend | 100 ms |
| ping interval | 1000 ms |
| disconnect resend | 100 ms |
| liveness timeout | 10000 ms |
| accepted past frames | 1023 |
| accepted future frames | 120 |
| input ring | 2048 frames |
| hash queue / seen history | 64 / 128 |

## Send order

Within one poll an established session emits, in order:

1. Player input.
2. Lifecycle control: the session-event stage.
3. State hash and desync data: hash acknowledgements, then the oldest unacknowledged hash.
4. Pong and keep-alive ping, then the rematch advertisement, the palette and the periodic Ready resend.

These are independent datagrams appended to one outbound list, so nothing blocks in the stream sense, but the packet the match depends on leaves first. Lifecycle control is ahead of hash and keep-alive because a lifecycle barrier stops canonical time on both peers until it commits. Spectator and replay traffic never uses this socket; it has its own sidecar channel, so no spectator queue can delay input.

## Inputs

- Local submissions are immutable and sequential, starting at the configured first input frame. A repeated identical submission is harmless.
- Every Inputs packet carries a 30-frame window, a cumulative acknowledgement, the sender's simulation frontier, the pressure report and the lateness value. The window makes the stream survive loss without a retransmission protocol; unacknowledged input is resent every 50 ms, including while the sender is held, which keeps the peer's freshness window alive.
- The lateness value is an int16 in 1/256 frame units, with -32768 meaning "none". The core sends the value last given to `setLocalLateness` (none until one is set) and keeps the peer's newest value, taken together with its pressure report, for `takePeerLateness`. [InputLatenessEstimator.h](../src/game/InputLatenessEstimator.h) defines the measurement: the lower quartile of recent samples of the local frame head minus the peer's frame head at receive time. The transport feeds it the simulation frontier on both sides: the local one at each `netSetSimulationFrame`, the peer's from the `simFrontier` of each accepted Inputs packet. It stamps the outgoing value before every outbound poll and takes the peer's value after every accepted Inputs packet. See [Game policies](Game-Policies.md#input-lateness-time-sync).
- On receive, every advertised frame is checked before any acknowledgement or ring state is touched.
- Locally queued data cannot be acknowledged until it has appeared in an outbound datagram. A reordered stale cumulative acknowledgement is valid but cannot move the frontier back.
- Acknowledgements are sent immediately when new data arrives, and they carry the sender's own unacknowledged window. A duplicate data packet may mean our acknowledgement was lost, but it is re-acknowledged only on the normal reliability timer. Acknowledging every duplicate at once makes the two peers echo their unacknowledged windows at pump cadence.

## Peer frontier and pressure

- The peer's simulation frontier is kept monotonic under serial-number ordering, so a reordered older packet cannot move it back. It is stamped with the pump's receive clock; consumers require freshness before acting on it. The `kNoFrame` sentinel from a peer that has not ticked yet never overwrites a value.
- The pressure report is accepted at a newer sender frontier, or at an equal frontier with a newer datagram sequence. Equal matters: a peer stuck at its prediction ceiling keeps its frontier fixed while its run state and input production keep changing. Sequence ordering stops an older held snapshot from replacing the sample that steers the local deadline. A report from before the peer's first tick is accepted only until a real frontier has been seen.
- The report is advisory in both directions. It never changes what is sent or what is simulated.

## Ready

Ready seed triples are immutable once submitted. Ready is resent every 100 ms until each side has acknowledged the other's startup state, and stays on that modest periodic resend after local convergence. A peer whose final acknowledgement was lost can recover without the simulation running and without a fourth handshake phase.

## Sync hashes

- Hash submissions must use strictly increasing tags. A submission is answered with Accepted, ExactDuplicate, InvalidState, InvalidPayload, AlreadyAcknowledged, OutOfOrder or QueueFull. A value that was already acknowledged is rejected on re-submission because its payload is no longer retained.
- Only the oldest queued hash is ever transmitted, so an acknowledgement for a queued later hash is impossible. An acknowledgement for the queue head is impossible until that head was sent.
- The receiver keeps a history of seen tags. That history stays immutable after the application consumes a hash and through loss and retransmission.
- A publication from an older layout generation can arrive after the peer has moved to a newer one. It is acknowledged, so the sender can retire it, but it is never shown to the application and never moves the ordering frontier back.
- The layout fingerprint uses the reserved pre-frame tag, so it cannot be submitted after frame 0 of the same layout and epoch, and a queued frame-0 hash cannot overtake it.
- Mismatches between peers are kept for the game thread to compare. The transport never normalises or accepts them.

## Session events

A session event is an action both players must apply at the same canonical frame: pause, terminate, rematch commit, rematch decline and the return to character select. The host sequences every event through a staged ladder (request, quiesce and report, prepare, at-boundary, commit, acknowledge) so that both peers apply it exactly once at one agreed boundary frame.

This page owns the topic. The parts live in four places:

- the stage message layout: [Wire protocol](Wire-Protocol.md#sessionevent)
- the pure state machine (`SessionEventTimeline.h`), authority, kinds and priority: [Input](Input.md#session-events)
- what the rollback session offers a drain toward the boundary: [Rollback and pacing](Rollback-and-Pacing.md#session-event-drain-support)
- the driver that runs the ladder each turn: [Game runtime](Game-Runtime.md#session-events)

The link's own part is the carriage. One outbound slot, latest wins. The current stage is resent on the Ready cadence until the driver clears or supersedes it. The latest received stage is stashed for the driver. The state machine above it is idempotent under duplication and reordering, so only the most recent authenticated stage is needed.

`CommitAck` is the exception: it is sent once and never resent on the cadence. Its loss is covered by the peer re-delivering Commit, which the driver re-acknowledges. A cadence echo of a completed event's acknowledgement would make the host clear its outbound slot, and if the next event's Quiesce is in that slot at that moment it is wiped before it reaches the wire and both peers wait out the no-progress timeout. A non-terminal stage in the same slot keeps the cadence, so a lost Quiesce still heals.

The ladder carries pause, terminate, rematch commit, rematch decline and the return to character select. The game driver originates terminate and the return to character select; the rematch decision is made on the canonical input stream instead (see [Rematch](Rematch.md)).

## Rematch choice

One unreliable outbound slot. Each submit sends exactly once on the next poll; a quiet follow-up poll sends nothing, and the core keeps no retransmission state. The latest received advertisement is stashed and consumed once. Before establishment a valid advertisement is refused and nothing is stashed. The link core supports the message, but the game driver does not send it: the rematch decision runs on the canonical input stream. See [Rematch](Rematch.md).

## Palette

The palette channel is presentation only. Unlike the rematch channel it resends on the Ready cadence for as long as a palette is armed, and it is never acknowledged. A palette must be in the peer's hands before the match builds its colour tables, the arming window (character select) is seconds long, and nobody is waiting on the other end to press a button again. Repeating a 264-byte message a few times removes an acknowledgement type, a timer and a retry path. The receiver is idempotent and latest-wins, and a table with a non-black transparent key is refused at decode.

## Route probes

Route probes are handled by the socket pump before the core. A core that still receives one, for example because the peer's sampler started before this side's probe-aware pump took over the socket, ignores it. It is authenticated traffic from the pinned peer, not a protocol violation, and it never affects session or terminal state.

The core's own Ping and Pong give a single latest millisecond sample and liveness. An identical retry of a ping proves liveness but is excluded from round-trip sampling.

## Terminal errors

- Terminal errors are sticky. A local error is repeated to the peer every 100 ms until acknowledged; a remote error is exposed and not reflected back as a new error.
- A duplicate terminal message is re-acknowledged without changing state.
- Terminal delivery stays pump-owned even before the handshake completes. A client has an exact pinned endpoint and can report its startup timeout. An unlocked host has no authenticated UDP port yet, so it records the same terminal state locally and sends nothing to port 0.
- The link is alive at exactly the liveness boundary and dead after it.

## Files

| File | Holds |
|---|---|
| [NetplayCore.h](../src/netplay/NetplayCore.h), [NetplayCore.cpp](../src/netplay/NetplayCore.cpp) | link state machine |
| [test_core.cpp](../src/netplay/tests/test_core.cpp), [test_udp_loopback.cpp](../src/netplay/tests/test_udp_loopback.cpp) | tests |

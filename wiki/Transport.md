# Transport

This page describes the in-game link: the UDP pump inside the injected DLL that carries the player protocol and the spectator protocol while the game runs. The code is [DPlayTransport.cpp](../src/game/DPlayTransport.cpp) and [DPlayTransport.h](../src/game/DPlayTransport.h). The file name is historical: the first version replaced the game's DirectPlay wire.

What the link carries is on other pages: packet layouts in [Wire protocol](Wire-Protocol.md), the player link's state machine in [Player link](Player-Link.md), the route estimator and hole punching in [Networking and NAT](Networking-and-NAT.md), the spectator protocol in [Spectating](Spectating.md) and [Spectator protocol](Spectator-Protocol.md), the sidecar in [Spectator sidecar](Spectator-Sidecar.md) and the tree topology in [Spectator topology](Spectator-Topology.md). This page covers the adapter between those and the game process.

## The game stays in local mode

The game reads both player slots through its logical input read whenever its network flag is zero, in menus, character select and matches alike. Netplay therefore leaves the game in local mode and drives both players through the input hook. It does not use the game's DirectPlay object, its input ring or its boot batch. `startNetplayLink` starts only the UDP link and the pump: no game-facing writes and no dispatch into game code.

Consequences that still matter:

- In own-pipeline mode the pump never writes game globals and never dispatches a datagram into game code. Writing the game's "client connected" flag in local mode makes the game's boot-batch gate fire and dereference a DirectPlay object that does not exist.
- There is no fake DirectPlay object and no detour on the system COM library. If a DirectPlay shim is ever needed, it must patch the game's own import slot or a verified call site in the game. It must never detour the system library's code, which is shared by every module in the process and may be a relay thunk under Wine.

The vanilla message path (a hello and ping exchange with sentinel values outside the game's message-type range, a redundant input ring, message size validation before dispatch) is still in the file for the non-own-pipeline mode. Production does not use it.

## Entry points

| Call | Role |
| --- | --- |
| `startNetplayLink(cfg)` | player link. Adopts the socket handed over by the caster, builds the player core, starts the pump. |
| `startSpectatorLink(cfg)` | receive-only viewer. Builds no player core and accepts source traffic only from the exact address and port in the launch config. |
| `stopDPlayTransport()` | explicit stop. Never called from the loader lock. |

The launch config and the socket handoff are on [IPC](IPC.md). The peer endpoint was supplied and pinned by the control phase on both sides, so no UDP packet may retarget it.

A socket duplicated across processes can arrive with its type and protocol unset under Wine. The game only ever transfers IPv4 UDP sockets, so a local copy of the protocol info is repaired before adoption. A provider that answered correctly is not overwritten.

## Two protocol domains, two sockets

Traffic belongs to one of two domains: the player protocol and the spectator protocol.

- The primary socket carries the player protocol in a player process and the spectator protocol in a receive-only viewer.
- A host that serves spectators in-process uses a second, separately bound spectator socket. A distinct kernel receive queue keeps spectator traffic from delaying or evicting player datagrams.
- The player socket is always serviced first and can never dispatch spectator magic. The spectator socket can never dispatch bytes into the player core. The first-stage check `modernDatagramMatchesDomain` exists to make cross-domain delivery impossible; full wire validation follows it.
- A receive turn is hard-bounded per domain, so a sustained sender cannot monopolise the pump thread.
- A datagram from an unexpected source is rejected before it can affect liveness, peer identity, input state or game memory.

Spectator serving is optional and never load-bearing for the player session:

- Off: no spectator socket is bound and no archive is created.
- Sidecar: the caster owns the socket, admission, fanout and terminal drain; the game process only publishes.
- In-process: a bind or adopt failure, or an invalid source configuration, degrades to no spectator service and the match continues.

In-process source limits: 240 spectator datagrams per second across all viewers (a token bucket counted in thousandths of a datagram, refilled by elapsed milliseconds), on top of the source's own per-poll fairness limits. One packet carries a batch of confirmed frames. Player protocol work always completes first.

## The pump thread

One thread owns all socket work: handshakes, acks, retransmissions, keepalives, terminal delivery, spectator service. The simulation thread only submits or looks up immutable indexed values.

Each turn:

1. Tell the route sampler the turn started, before any draining. A reply the pump is late to read is then recognised as local lateness and not recorded as wire latency. Game resume, spectator activation and scene loads stall this thread for hundreds of milliseconds.
2. Player outbound work.
3. A route probe every 250 ms (players only).
4. Once per second: route telemetry, then the window title.
5. Wait, then drain the player socket, then the spectator socket, then the optional topology relay socket.
6. Spectator source or viewer work, after the player send and receive phases.

### Waiting

The pump waits on socket read events plus a manual-reset wake event, with a 10 ms fallback timeout that still drives ping and retransmit cadence. A game-thread input submission signals the wake event, so newly dirty input is sent on the first awakened turn. The game thread also stamps the oldest unsent submit, and the pump records the submit-to-first-send delay when a send flushes it.

Event mode is an optimisation, never a requirement:

- Any failure to select, wait on or enumerate the events disables event mode for the life of that pump. The sockets go back to plain nonblocking mode and the events are closed. The loop then uses a bounded nonblocking drain, which is the same path the event branch uses after waking.
- A wait failure must not loop back to the wait. Under a Wine incompatibility the failure repeats at once and the receive queue is never drained.
- Selecting an event on a socket makes it nonblocking. That is preserved when an event is detached.
- Draining is unconditional after a wake: an empty nonblocking socket returns at once and a later datagram re-signals.

### Receive errors

- `WSAECONNRESET` on a UDP receive is Windows reporting an ICMP "port unreachable" from an earlier send. It is not socket corruption. It ends the turn as "no datagram", and peer liveness owns the disconnect decision. Otherwise one closed peer would log an error every pump tick.
- `WSAEMSGSIZE` discards one oversized datagram and consumes one unit of the turn's budget. The receive buffer is 8,192 bytes because a receive into a smaller buffer discards the datagram.

## Player link API

The game thread uses a small API over the player core. All of it is safe to call from the simulation thread.

| Group | Calls |
| --- | --- |
| Frames and input | `netSetSimulationFrame`, `netSubmitLocalInput`, remote input lookup, `netRemoteAckThrough` (highest contiguous peer frame received), `netPeerAckThrough` (highest contiguous local frame the peer has) |
| Link state | `netLinkEstablished`, terminal status, `netSendGoodbyeNow` |
| Ready and sync | ready rendezvous, confirmed sync hashes, the layout fingerprint |
| Session events | `netSubmitSessionEvent` submits the latest local stage, retransmitted until cleared or superseded; the peer's latest authenticated stage is consumed separately |
| Rematch choice | `netSubmitRematchChoice`: unreliable, sent once per submit. The game driver does not call it (see [Rematch](Rematch.md)) |
| Palettes | `netSubmitPalette` arms a resend that continues until teardown or until a different palette replaces it |
| Delay status | `netSetLocalGameplayDelayStatus`: presentation only, keeps the title accurate while a confirmed boundary change is pending |

The accepted compatibility identity from the launch config can be read back (`netAcceptedCompatibilityIdentity`) so the hook-owned game descriptor binds spectator and replay metadata to the same content proof the socket core admitted. See [Content and compatibility](Content-and-Compatibility.md).

### Peer frontier and pressure

- The peer's reported simulation frontier and its age feed the scheduler's bounded hidden catch-up and diagnostics. The age is on the pump clock and is all-ones when absent.
- The pressure report (`NetPeerPressure`) carries the peer's produced-input frontier, confirmed frontier, hold generation, prediction depth, correction debt, run state and the report's age. It is advisory in both directions and may steer only the local wall-clock deadline; see [Game policies](Game-Policies.md#balance).
- When publishing, an out-of-domain run state is clamped. The encoder refuses one, and a refused encode would stop all input sends: a wrong diagnostic byte is a nuisance, a stalled input channel is a broken match.

### Layout fingerprint

After load, the two peers exchange a layout fingerprint over the reliable sync-hash transport, on a reserved frame number that keeps it apart from confirmed gameplay hashes. The digest is the authoritative comparison. The message also carries 32-bit folds of its components in fields that were reserved, so a mismatch can be attributed at no extra wire cost.

`netLayoutComponentMismatch` names the first component that differs and returns three things: a short component name for the log (null when every component matches and the difference is inside a hashed region), one clause for the player that completes "The match was stopped because ...", and whether comparing installations is useful advice.

- Only a difference a file can cause tells the player to compare game folders. A match phase or a floating-point environment difference is not something a player can fix by looking in a folder.
- Components are checked in order of how actionable the answer is, and the first difference is reported: it is usually the cause of the rest.
- Sound files and the mixer state are not considered, although the audio manifest hash is still exchanged for support. They are not in the digest that decides the mismatch, so they cannot be why a match stopped.
- When every component agrees the difference is inside a hashed memory region. Those are logged individually for developers.

## Ping statistics

There are three latency figures. Only one is the measurement.

| Figure | Source | Use |
| --- | --- | --- |
| Route sampler | authenticated probe and ack over the committed player route, timed with the high-resolution counter, with the responder's own service time subtracted | the HUD, policies, summaries |
| Prelaunch median | the caster's window over the same route, taken seconds before launch and carried in the launch config. Zero when there is none (offline, spectator). | stand-in until the live sampler has data |
| Core control ping | the player core's single-sample round trip on the millisecond tick clock | last-resort display fallback and a diagnostic |

The tick-clock ping can only express 0, 16, 31 or 47 ms. On a wired LAN that is quantisation noise, so it must never reach a policy. The estimator itself is described in [Networking and NAT](Networking-and-NAT.md#route-sampling-and-ping-measurement).

### The sampler in the pump

- One probe every 250 ms. Probes cross the same impairment and service path as gameplay datagrams, so the measured distribution is the played route. A receive-only viewer has no player identity and never probes.
- Probes and acks are validated against session, cookie and checksum. The responder measures its real receive-to-send dwell and puts it in the ack. Responses are limited by a token bucket: burst 16, refill about 4,000 per second.
- A pump iteration that took longer than 25 ms marks the samples it read as local stall. A healthy iteration is bounded by the 10 ms wait and usually wakes in under a millisecond, so 25 ms means the thread was descheduled.
- `reset()` at session start bumps the estimator generation, so an ack still in flight from an earlier window is stale and cannot repopulate it.

### When the window starts

The route window starts at the peer's first accepted input, not at DLL init. The first probe goes out as soon as this pump exists, which is before the peer's does. Its reply arrives when the peer's process finishes booting, and the elapsed time looks like network latency. Dwell correction cannot catch it: the datagram sat in the peer's socket buffer before its pump existed, so the peer reports almost no dwell. Local-stall rejection cannot either. The first accepted input is the evidence that the peer is servicing its socket.

At that point the estimator is reset and the published cells are returned to "no data". Nothing is published before it, so `netPeerPingStats` reports no data and every consumer keeps its documented no-data behaviour.

### What is published

Once the window has started, every reply publishes the newest sample, mean, minimum, maximum, p95, jitter (median absolute deviation), loss per mille and sample count, in microseconds. A wired LAN is around 400 us and is not rounded to milliseconds. The millisecond p50 is published once the window has 8 unique replies.

### Which value each consumer reads

| Consumer | Value |
| --- | --- |
| HUD "Ping" readout | `NetPingStats::lastMicros`, the newest sample (about four per second). While the live window has fewer than 4 samples the prelaunch median is shown instead, so the readout opens on the route's real figure and not on one packet's luck. Display only. |
| Policies (frontend delay, input-delay log) | `netPeerRttMicros()`: the live mean; before the first live sample the prelaunch median; before that the core control ping scaled to microseconds, so the display is not blank in the first second. Policies gate on their own sample counts. |
| Delay-relevant tail | `p95Micros` |
| Summaries | mean, minimum, maximum |
| Session classification | the live p95, once the window has 32 unique replies |

`netPeerHasRtt` says whether any sample exists. A millisecond reading of 0 means both "no sample yet" and "sub-millisecond link", and the HUD needs to tell them apart.

### Route telemetry

Once per second the pump logs route and queue telemetry, before the title update so a slow UI call cannot delay it. It includes:

- the submit-to-send queueing window and the responder dwell window;
- the sampler's distribution beside its prelaunch baseline;
- a reclassification of the session's actual delay and rollback against the live route tail, using the same route-derived margin as the pre-match screen, so an underbuffered session says so even when the prelaunch window looked clean (see [Rollback and pacing](Rollback-and-Pacing.md));
- game-thread health: the stage the game thread last published and its age. The pump is independent, so if the game thread is stuck inside native dispatch or presentation the stage age keeps growing here while advancement-driven logs are silent. The stage tuple is published under a sequence counter (odd while writing, even when stable) so the pump never pairs a new stage with an old frame.

`NetTransportDiagnostics` is one nonblocking snapshot of the core link diagnostics, ping stats, ingress counters by result, cross-domain and wrong-source drops, socket errors and game-thread stage. It is diagnostic only.

## Prelaunch fallback

The prelaunch fallback is the rule above: until the live sampler has its own window, the route figure shown and used is the caster's prelaunch measurement of the same route. It is preferred over the core control ping because that one is tick-quantised and, at launch, is taken while both game processes are still booting. The route has not changed in those seconds; the peer simply is not servicing its socket yet.

## Window title and status

- The title keeps only stable identity for a player session: the two player names and which player is local. Live statistics are in the in-game HUD, which is visible in borderless mode and costs no cross-thread call from the pump.
- A viewer's title shows the playback state. It says which wait is in progress (see [Spectating](Spectating.md#what-buffering-means)) and takes the state from a single atomic word published by the game thread: primed, catching up, paused. Separate fields would let the pump read an impossible mix. The wait reason and its two counts are a second word; both counts saturate instead of wrapping.
- The roster in the title is read from the lane array and the active-lane mask, never from a hard-coded pair. Team sides are lanes 0 and 2 against 1 and 3.
- The game registered an ANSI window. Setting the title through the wide API would translate it through the process code page and lose characters outside it, so the pump stores the UTF-16 title through Unicode default window processing, which neither enters the game's window procedure nor blocks on the render thread.
- `netShowTerminalStatus` publishes a fail-closed status even when no player core exists (viewers, early failures). Window delivery is bounded so a hung UI thread cannot stall the network. A peer leaving voluntarily is a normal end of session and does not get the fault caption.
- `netRequestGameWindowClose` asks the game to close through its own close path, which saves its config file and exits normally. It ends a terminal hold so the game never sits frozen after a disconnect; the caster sees the exit and returns to its menu. The game can own two top-level windows, so every visible window of the process with the game's title token is posted to. It returns true only when a close was posted; the caller retries otherwise.
- `netSendGoodbyeNow` tells the peer about a clean local quit: it sets the local terminal, which makes the core emit a reliable disconnect, and flushes it once synchronously in case the process exits before the pump runs again. The peer then ends at once instead of waiting out its liveness timeout. It does nothing for viewers.

## Spectator source in the game process

- Publication is safe from the game thread: the archive has its own lock and the pump takes immutable copies. One record always carries both players' canonical input; half a frame cannot be published.
- The viewer id used by the source is the viewer's IPv4 address and UDP port packed into one opaque token; outbound conversion restores the exact endpoint that authenticated the Hello.
- Sealed-tail drain: sealing the archive is a canonical boundary decision on the game thread. Delivering the tail is network work that can take hundreds of milliseconds, so the game thread only publishes a deadline (`spectatorSourceBeginTailDrain`) and the pump keeps serving until every viewer has acknowledged the terminal or the deadline expires. Publication has already stopped and the terminal already carries the post-tail hash, so the drain changes only whether viewers finish receiving. A drain in progress is never extended. The bound is 3,000 ms. An explicit stop also waits for the drain before closing sockets.
- On teardown the source is destroyed before the archive it references.

## Spectator viewer in the game process

- The viewer's identity comes from the caster. The launch config carries one caster-minted random value that becomes the stable identity; a zero value is refused. The same identity was used by the caster's preflight, so the source sees one viewer, not two. The viewer also continues the preflight's sequence space and attaches to the game the preflight proved, not to whatever is newest at launch.
- Status for playback (`SpectatorViewerStatus`) includes: whether a terminal was accepted (after which playback no longer depends on source liveness), the age of the last accepted source datagram including Heartbeats, the match the playback cursor sits in, the source's own frontier and match from its last Heartbeat, how long that frontier has stood still, the source phase (presentation only), the count of reordered records waiting for a gap, and the index of a set event playback is waiting for.
- The applied set-event stream is read through accessor calls, so the game DLL learns about match markers and palettes without touching session internals.
- Shutdown sends the authenticated inner Detach first, polled synchronously, then releases the relay's viewer capacity lease when a relay is in use. Direct viewers have no outer message. Without the inner Detach a direct viewer would stay alive at the source until its idle timeout.

### Parent route transition

A viewer's source endpoint is pinned. The only way it changes is `SpectatorParentRouteTransitionGate`, a small socket-free state machine:

- The topology client verifies its credentials on its own control lanes and hands the transport a data-only projection. The transport checks only what it owns: the current stream cursor, source generation, candidate endpoint, a monotonic route generation and a local deadline. No credentials cross this boundary.
- Both ports in the projection are in network byte order.
- Arming does not switch the route. While a transition is pending exactly one old source and one candidate are admitted; every other endpoint is rejected. An in-flight request is never replaced by another.
- The candidate must supply a datagram that passes the full parser before the route moves. The commit is two-phase under one lock: prepare the gate, promote the viewer's candidate window, then commit the gate. If the promotion fails the old source stays.
- Expiry and cancellation keep the old route. A retirement names the exact activation it withdraws, so an old retirement cannot clear a newer one.
- Arming also sends one Hello marked with the activation id to the pending endpoint; a streaming viewer otherwise has no reason to send one.

The topology relay socket is owned by the topology client once transferred. The transport keeps only a generation-qualified borrow: a socket handle value can be reused after close, so nothing identifies the borrow by the handle alone.

## Test network profiles

An exact opt-in for the live end-to-end lanes inserts a packet shim below the player core and the spectator stack, so their real retransmit, ack and ordering paths see the configured delay, jitter, loss, duplication and reordering. See [Testing](Testing.md).

- Decisions use a private random generator on the pump thread, per domain and per endpoint. They never consume the game's synchronised RNG, and viewer traffic cannot perturb the player stream.
- Queue pressure in the shim counts as loss; the protocol must recover as from a dropped datagram.
- Named profiles give one-way delays. The relay and pump add about 17 to 20 ms to a round trip on the local harness, so 50 ms each way models about 120 ms.
- The asymmetric profiles delay each process's outbound datagrams differently, giving the same total round trip with opposite directional tails.
- The deliberately underbuffered profile is 140 ms each way. At a round-trip p95 near 307 ms the required coverage is `ceil(307 * 60.60 / 1000 / 2) + 2 = 12` frames against a budget of 10 at delay 2 and rollback 8. The 115 ms profile needs exactly 10 and is marginal, so it is not used as the negative control.
- A statistics snapshot can be requested at shutdown. Only the pump iterates the impairment lanes while it runs; the game thread requests the snapshot and waits a bounded time for it.

## Files

| File | Holds |
| --- | --- |
| [DPlayTransport.h](../src/game/DPlayTransport.h) | the API, ping and diagnostics structs, the domain gate, the parent-route gate |
| [DPlayTransport.cpp](../src/game/DPlayTransport.cpp) | sockets, the pump, the route sampler, title, spectator adapters, test shim |

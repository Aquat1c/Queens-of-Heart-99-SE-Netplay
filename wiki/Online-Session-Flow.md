# Online session flow

This page follows one online session through the caster: hosting, joining, the control handshake, route selection, the measured delay/rollback screen, the commit, the launch, and how each step fails. The code is in [Main.cpp](../src/client/Main.cpp). The launcher steps are on [Caster](Caster.md), the pacing maths on [Rollback and pacing](Rollback-and-Pacing.md), spectator serving on [Spectating](Spectating.md), NAT traversal on [Networking and NAT](Networking-and-NAT.md), the traffic relay on [Relay](Relay.md), and rematch on [Rematch](Rematch.md).

## Terms

- Control link: the pre-game message channel between two casters. On a direct session it is a reliable channel over UDP.
- Data socket: the UDP socket the game uses for the match.
- Punch relay: the public hole-punch helper. It introduces two peers so they can connect directly and carries no game traffic.
- Traffic relay: the project's own relay service (rooms, roles, tokens, a TCP control channel) that carries match data when no direct route exists. There is no public deployment; without one configured the answer is "none configured".
- Route probe: an authenticated UDP round-trip measurement on the data socket.
- Coverage: for one receive direction, the peer's delay plus the receiver's rollback.

The two relays are different services with different protocols. Each has its own accessor. Dialling the punch relay as a traffic relay waits forever, because that server has no idea what a room is.

## Sockets

Each side opens two UDP sockets.

- The control socket is owned by the caster for the whole session. The host binds it to the advertised port, because that is the only address a joiner knows.
- The data socket is ephemeral. Its port travels inside the handshake. It is duplicated into the game.

They are separate because the game's own thread pumps the data socket from the moment the DLL initialises, while the control channel must keep working past that point: the runtime-ready and runtime-start barriers are exchanged after the game process has been prepared. Two readers on one socket would lose those barriers to each other.

The host's control endpoint registers with the punch relay for the whole time the host waits. An idle host otherwise has no NAT mapping and no record at the relay, so a joiner's lookup would be answered with nothing. Mappings and punch probes arrive on this socket too; the endpoint keeps one bounded punch entry per remote mapping so one visitor cannot replace another's traversal state. Every host wait loop services the endpoint, including the loop that runs during a live match.

## Hosting

The menu's Host row and the `host` verb use the one-click flow: the direct listener and, when a traffic relay is configured, the relay-room registration stay live together.

1. Preflight of the game files and package artifacts.
2. Any retained spectator service from an earlier match is stopped first, so both ports can be bound again.
3. The data socket is opened on an ephemeral port. A failure here is a local resource problem, not a port conflict.
4. The spectator source socket is prepared. This is best effort: a failure disables spectators only, never the match. See [Spectating](Spectating.md) for the port ladder and router mapping.
5. The control endpoint opens on the configured port and registers with the punch relay.
6. The host waits on one screen in short slices. Each slice re-registers with the punch relay when due, reads the socket and updates the counter.
7. A direct client wins immediately. While a relay room is only waiting, a queued direct connection cancels the room before negotiation. Once the relay reports an accepted pair, that pair owns the session and later direct connections are not accepted.

The share address is built without I/O. The public-IP lookup is advisory; a missing, malformed or private result is left out. Up to three LAN interfaces are listed and one slot is reserved for loopback, which also covers the common hairpin failure on one PC. A public IP alone is never combined with the bound port into a public route: a NAT need not preserve the port.

When a relay is configured, the room alias is derived from the host's public endpoint as the relay observes it, so both sides can find the same room without a second code. The relay's observation is the authority; the HTTPS public-IP lookup is not used for this.

Handshake-stage failures return the host to waiting. Preflight failures return to the menu.

## Joining

1. Preflight.
2. The data socket is opened early; its port goes into the initial config. The control channel gets its own socket.
3. The joiner dials the host's control endpoint. The dial is the same traversal a spectator uses: direct, then punched through the public relay.
4. A datagram dial has no "connection refused", so silence is the only failure signal and the budget is the failure detector: 15 s when an automatic relay fallback exists, 20 s when it does not. The budget is long because a host that is still running its own preflight is ordinary, and the fallback is one-way.
5. A direct listener that answers the link handshake and then produces no player protocol is treated as a direct-route failure when a relay alias is available.

## Control handshake

All waits on both sides go through one pump. It digests benign traffic (ping, stale pong, settings keepalive, ping statistics) no matter which message the caller is waiting for, so no state mistakes a keepalive for a protocol violation. Any received message counts for liveness. A peer's error text is decoded and surfaced.

Order of the exchange:

1. Version. The host sends first. The joiner answers and then compares, so an older host still receives the joiner's version and can run its own mismatch path. The joiner prefers the host's error text when one arrives because it names both versions. An error is sent with a graceful close so the text survives delivery.
2. Intent. One address serves join, spectate and status. While no match is running a viewer is told so and decides on its side.
3. Identity. Nicknames and the compatibility identity are exchanged. A mismatch is logged under its engineering name and shown to the player as cause and remedy; see [Content and compatibility](Content-and-Compatibility.md). The message shown to the host names the person trying to join. The host states its actual data port here.
4. The join notification rings on each side once the other is known and accepted.
5. Ping burst over the control link. This round trip is diagnostic only. It never feeds the delay recommendation.
6. Provisional tuning. The host advertises seed values so the joiner's screen has a peer value to reason about. Nothing is asked and nothing is persisted at this point.
7. Config, candidate advertisement and UDP rendezvous.
8. Route measurement, the tuning proposal, and the measured-connection screen on both sides at once.
9. Confirm from the joiner, route commit from the host.
10. Optional client-root offer (see [Spectator topology](Spectator-Topology.md)).
11. Launch, runtime-ready and runtime-start barriers.

### Busy host

While a match runs, the same hosting address answers newcomers. A viewer gets the live spectate information. A would-be joiner gets the same information and its caster offers to watch instead. The host sends the information and closes at once, so on the joiner "the host is mid-match" arrives as a closed link, not a timeout; both endings take the offer when live information arrived first. A plain join probe does not receive restricted spectator secrets. A status query returns only the bounded presence block.

## Route selection

Both sides advertise a bounded candidate set after the config (host first). The advertisement also reflects the public address each side observes for the other, so a peer can learn its own public address for hairpin labelling. Received sets are validated fail-closed.

The route probe service owns the launcher-side probe traffic on the data socket.

- It always answers the peer's probes, with the real receive-to-send dwell reported. The responder is rate limited by a token bucket (one ack per 250 microseconds with a burst floor sized for one sweep over the full candidate set).
- A datagram that is probe traffic is consumed and never reaches a netplay core. An ack from an endpoint other than the probed one is never a sample.
- Changing a target's endpoint clears its window.
- Probes are spaced so one scheduler wake-up cannot pass for the distribution.

Racing:

- A candidate validates at 8 unique replies. After a 300 ms settling window the best robust tail wins, with LAN preferred on an effective tie.
- The direct candidate race lasts at most 1500 ms. On the relayed path, the race of the host's private LAN candidates against the punched direct peer lasts at most 900 ms.
- The joiner races the typed endpoint against the host's advertised candidates. The typed endpoint enters first, and the selection keeps the earliest candidate on a tie, so it is displaced only by a candidate that is clearly better or by LAN beating a public hairpin.
- When the observed mapping was reached by punching, private candidates are raced against it before establishment, so two peers behind one NAT take the LAN path. The observed mapping stays on an effective tie.
- The host opens one extra acceptor per client-advertised private candidate, because a Hello from the LAN path arrives from a source the observed-mapping core would reject.

Punch fallback: if the direct race fails, the joiner asks the punch relay for the peer's real external address and races that mapping like any other candidate. The relay answers both sides at once, and the host punches too, which is what makes the two probe bursts cross. The pass is bounded at 4000 ms. A returned probe ends it early. The port is passed to the relay in host byte order; a byte-swapped port matches no registration and is answered with silence.

Relay fallback: with a traffic relay configured, a joiner that cannot reach the listener joins the endpoint-derived room. The relayed path still tries hole punching before committing the raw relay route. An unpaired room is retired by the service after 60 seconds. A relayed player match still advertises the ordinary caster address for spectator admission.

Route labels: a private or loopback peer is LAN-direct, a public peer is public-direct, refined to possible-hairpin when both observed public addresses match. The label carried in the confirm and commit must agree with the binary route kind.

## Measuring the route

After establishment each side samples the committed route in one bounded burst: until 32 unique replies, at most 2 s. Then the target is frozen. A frozen target is still answered but no longer probed.

The burst is the measurement window. Both peers establish within milliseconds of each other and both run the burst, so the two measurements overlap while both sides pump at burst cadence. A side that keeps probing afterwards measures its peer's menu tick (about 50 ms), and because the window is a rolling 128 samples those readings replace the real ones.

While the probe service is live, control-link waits use a 1 ms slice. A longer wait would quantize this side's probe answers and contaminate the peer's measurement.

The recommendation record is computed from the committed-route window only:

- p95, jitter, loss and sample count, plus average, minimum and maximum ping for display;
- both directional requirements and budgets, and the classification of the current settings;
- the recommended pair: the lowest input delay that keeps rollback clean on this route, computed from the median with the spread (p95 minus median) added and capped, honouring each peer's authorized ceilings;
- the hard floor: the one-way input age at the mean round trip, with no jitter margin and no tail, plus one frame because full speed needs a strict excess.

## The measured-connection screen

Both players see this screen at the same time, after measuring. It is the only place delay and rollback are asked.

- The screen opens on the recommendation for the route just measured. Saved values are ignored. What the player confirms applies to this session only; in the match the live hotkeys own the numbers.
- The screen shows what the connection is like, the recommendation, the two knobs, and what the opponent is choosing right now. The full statistics go to the log.
- Each side mirrors its current pick to the peer every 500 ms in the settings-pending message, which both pumps already treat as a keepalive. Because coverage is directional (what I receive is the peer's delay plus my rollback), my rollback trades against the opponent's delay and my delay against their rollback, and the floors move as the peer moves.
- The hard floor is enforced, not displayed. A knob refuses to go below it. What is refused is only what cannot work: coverage below the mean one-way age. My rollback floor is credited by the peer's current delay. My delay knob is free, because the peer's rollback can rise to its own ceiling.
- The number shown as "needed" is the tail-based requirement the recommendation aims at, not the floor. The floor is the physical minimum; showing it as the requirement makes an underbuffered pick look healthy.
- Marginal coverage warns too. Just-fit coverage has no jitter absorption.
- Both peers exchange their measured requirement and the worse of the two wins, because the same route measured from two ends gives different numbers.
- The loop keeps the control pump and the probe responder serviced.

Because this screen is interactive, it uses an application ping every 1 s and treats 10 s of silence as a lost peer, returning the host to its lobby. The link's own transport idle deadline stays long, because launching the game can keep a caster busy for tens of seconds. A timeout with zero messages ever received is logged differently: it means the socket was never read, not that the peer left.

Unattended runs skip the screen and use the flag or ini values.

### Joiner lobby

Until the host's config arrives the joiner waits on a lobby screen that echoes pings, sends its own ping every 2 s, treats 15 s of silence as a lost host, and gives up after 180 s. Esc cancels with a reason the host can display. No settings are asked here.

## Confirm and commit

1. The joiner sends its route-bound tuning proposal before either side asks its player, so the host can open the screen concurrently. The proposal carries the joiner's measured requirement.
2. The joiner's final values travel in the confirm message. They may arrive while the host is still on its screen; the pump keeps them in a one-record mailbox. Route and authorization ceilings cannot change between the proposal and the confirm.
3. The host waits up to 180 s for the confirm. Thinking time is not a transport failure; a disconnect is still detected at once.
4. Session floor on the host: with both final values known, the host raises its own rollback to the minimum that keeps its receive direction at full speed against the joiner's delay, capped by its own authorized ceiling. If the joiner's ceiling cannot cover the joiner's receive direction, the host raises its own delay by the remainder. Both run before the commit is sent so the joiner sees the true values.
5. The host's final tuning rides in the route commit. The joiner never applies the provisional values.
6. Session floor on the joiner: it raises its own rollback against the host's committed delay. This is local only, and it is applied to the value the launch config is built from.

Delay is never raised without need: it is input feel. Rollback is the knob the floor moves. Nothing about the floor is persisted.

The host prints stable route-contract lines after the commit for headless automation. In the rendezvous-only diagnostic the joiner echoes the commit so the host can prove the final frame was consumed before either side closes.

## Launch and barriers

Each side builds its IPC config from one funnel, sets the committed tuning and provenance, and launches (see [Caster](Caster.md)). Delayed rendezvous duplicates are drained from the data socket before it is handed over. The spectator queue is not drained.

The recorder and the spectator sidecar are armed in the gap while the game is suspended. Neither may fail the launch.

The runtime-ready and runtime-start barriers are exchanged over the control link after both games are prepared. A directly accepted player link holds one of the host endpoint's bounded slots; the host releases it after the barriers and before the live spectator loop starts reading the listener.

If the control channel dies during the barriers, the log records whether it was a graceful close, a reset or a local socket error.

## During and after the match

The host's wait loop serves visitors on the control endpoint, shows spectator and recorder status on the pinned row, and withdraws the live spectate answer as soon as the sidecar stops serving.

Rematch is coordinated inside the game on the canonical input stream, not by the caster. A declined or timed-out rematch returns both players to character select with the session alive. See [Rematch](Rematch.md).

After a normal close the sidecar keeps its sealed archive for a bounded late-join window, and the original control endpoint moves to a background worker so the copied address stays valid. That worker has no console, so "ask the host" admission is declined after the match.

## Failure paths

| Situation | Result |
| --- | --- |
| Game or package files unusable | Refused before any socket is advertised or dialled |
| Control port in use | Host fails with a port-conflict message |
| Spectator port unavailable | Hosting continues without spectators, and says so |
| No answer within the dial budget | Relay fallback when configured, otherwise failure |
| Version or name refused | Error text sent, host returns to waiting |
| Compatibility mismatch | Refused at identity exchange with cause and remedy |
| Host is mid-match | Joiner is offered to watch |
| Direct race fails | Punch pass, then relay when configured |
| Peer silent on the settings screen | Lost after 10 s, host returns to its lobby |
| Joiner cancels in the lobby | Reason sent to the host |
| Content changed between preflight and launch | Launch refused on this machine |
| Negotiated data socket cannot be duplicated | Launch fails; it never continues without the socket |
| Match stopped by the runtime | Reason read from the session folder and shown first |

# Relay

The relay is the project's own rendezvous and traffic-relay service. It pairs a host and a client by room id, proxies their control stream, tells each side the other's observed UDP endpoint, and forwards validated UDP traffic when no direct route exists. It also serves a spectator lane and a topology control lane. It is separate from the public hole-punch helper described on [Networking and NAT](Networking-and-NAT.md): that one only helps two NATs find each other and never carries traffic.

## Running it

The service is linked into the caster and started as:

```
qoh99caster relay [--bind IPV4] [--port N] [service options]
```

`qoh99relay.exe` is a transition shim. It prints a deprecation line and forwards its arguments to the same verb. It holds no second copy of the server.

The layers:

- [RelayService.h](../src/relay/RelayService.h) is the whole service: configuration, socket ownership, room and lane state, the pump, rate limits, logging and metrics. It owns no process-level behaviour: no `main`, no `exit`, no console handler.
- [RelayServiceVerb.h](../src/relay/RelayServiceVerb.h) is the process front end: command-line parsing, stop handling (Ctrl+C, Ctrl+Break, console close) and the exit code. It installs the handler, drains within the drain budget, and removes the handler before returning.
- [RelayServerCore.h](../src/relay/RelayServerCore.h) holds socket-free policy helpers: datagram inspectors, constant-time token comparison and the token bucket.

### Exit codes

These are part of the operator contract and are never renumbered.

| Code | Name | Meaning |
|---|---|---|
| 0 | Ok | clean start and drained shutdown, or `--help` |
| 2 | Usage | unparseable, unknown or duplicate command line |
| 3 | BindFailure | TCP or UDP bind or listen refused the endpoint |
| 4 | ConfigInvalid | parsed, but a value is outside its range |
| 5 | FatalRuntime | unrecoverable error inside the pump |

### Options

Every option accepts `--name value` and `--name=value`. Repeating an option is a usage error, not last-wins. `--port` is the only 16-bit option. Defaults are in parentheses.

| Group | Options |
|---|---|
| Endpoint | `--bind` numeric IPv4 (0.0.0.0), `--port` TCP and UDP port (14764) |
| Player lane | `--max-rooms` 1..4096 (256), `--max-connections-per-ip` 1..1024 (8), `--max-rooms-per-ip` 1..4096 (16) |
| Spectator lane | `--spectator` / `--no-spectator` (on), `--max-spectator-rooms` 0..4096 (64), `--max-viewers` 1..65535 (512), `--max-viewers-per-room` 1..1024 (32), `--max-viewers-per-ip` 1..1024 (4), `--max-grant-lifetime` seconds 1..86400 (300), `--spectator-registration-timeout-ms` 100..120000 (15000) |
| Topology lane | `--topology` / `--no-topology` (on), `--max-topology-rooms` 0..4096 (64), `--max-topology-nodes` 1..65535 (512), `--max-topology-nodes-per-room` 1..1024 (32), `--max-topology-nodes-per-ip` 1..1024 (4) |
| Budgets | `--room-kib` per-room UDP KiB/s (512), `--viewer-kib` (256), `--tcp-kib` per connection (512), `--room-packets-per-second` (600), `--viewer-packets-per-second` (400), `--registrations-per-second` (4), `--connections-per-ip-per-second` (8) |
| Fair scheduling | `--udp-packets-per-turn` (512), `--room-packets-per-turn` (64), `--room-kib-per-turn` (96), `--accepts-per-turn` (32), `--poll-interval-ms` (100) |
| Lifecycle | `--drain-ms` 0..60000 (3000), `--retry-after-ms` (5000), `--metrics-ms` health line period, 0 disables (30000) |
| Logging | `--log` path, `--log-max-kib` total across rotations (8192), `--log-files` 2..64 (4), `--quiet`, `--verbose` |
| Help | `--help`, `-h`, `/?` |

`parseRelayOptions` is the pure parser and is exposed for tests. `validateRelayServiceConfig` fills one operator-readable sentence naming the offending option and its range.

## One port, three lanes

One numeric port serves TCP and UDP. The service keeps three strictly separate forwarding domains. UDP bindings are keyed by lane, and the lane used for budgeting is selected from the authenticated endpoint binding, never from packet contents.

| Lane | Carries | Record family |
|---|---|---|
| Player | the two players' control stream and player-link datagrams | version 1 |
| Spectator | one host source and its viewers | version 3 |
| Topology | the resilient spectator control plane for enrolled nodes | version 4 |

A datagram can never cross lanes: each lane's inspector rejects the other lanes' magic, a player endpoint may never be reused as a spectator or topology endpoint, and a framed lane record from a player endpoint is treated as a cross-lane attempt. Capacity is reserved per lane: a spectator never consumes the player lane's room slot, and a full allowance on one lane never consumes another's.

## The player lane

### Pairing over TCP

- A host and a client each connect and send a relay Hello naming a 128-bit room id, a lane domain and a role. Relay records travel as the whole body of the control framing's envelope type (`kTcpEnvelopeType`).
- The relay answers with a Welcome: Accepted, Waiting, RoomNotFound, RoomFull, Rejected or ServerFull.
- Once both are present the relay proxies the existing framed control stream byte for byte. A client may pipeline its control bytes after the Hello; each destination still sees its Accepted welcome first.
- A version 1 Hello may name the spectator domain, but that reserved field is not the spectator lane. It is rejected, so an old client cannot believe it obtained spectator service.
- An Accepted host welcome also carries two extra capabilities, nonzero only there: the spectator registration token for the host's dedicated spectator socket, and the viewer access token for public viewers.

On the client side ([RelayClient.h](../src/net/RelayClient.h)), `RelayPairClient` connects, sends exactly one Hello and pumps at most one TCP frame per poll. Once it reports Ready it never touches the connection again, so a peer frame that arrived coalesced behind the Welcome stays buffered for the caller. The helpers never own or read-loop either socket: the launcher keeps the UDP socket that is later duplicated into the game and keeps sole control of the TCP stream after pairing.

### Room ids

- `generateRoomId` draws a non-zero 128-bit id from the secure random source. A degraded draw still succeeds, because a room id is a rendezvous alias and not a key, but it is reported so the caller can log it. An all-zero or partial id is never published.
- `deriveEndpointRoomId` maps the host's advertised public address and port to a stable room alias (two independently seeded FNV-1a streams and a SplitMix64 avalanche). Both peers know that address, so they can rendezvous without a second code. It is an address alias and makes no secrecy claim.
- Text form: exactly 32 hexadecimal digits, high then low, parsed case-insensitively, formatted uppercase without a prefix. The all-zero room is rejected.

### UDP registration

- Each role registers its UDP socket with a Register datagram naming the room, the role and that role's server-issued 128-bit registration token. The token is the capability. The relay also requires the datagram to come from the same address as that role's control connection, so an unrelated host cannot claim the mapping.
- When both peers are bound the relay sends each a Ready with the other peer's NAT-observed endpoint. The client authenticates a Ready by its source (the pinned relay endpoint) and the echoed registration token; the codec does not.
- A wrong token, wrong source, unknown room or rate-limited request gets no reply at all.
- `RelayUdpClient` sends Register every 500 ms until Ready, then one-byte direct punch packets at the mapped peer every 125 ms (the first one immediately) and no more Register packets. An attempt is recorded even when the send fails, so a per-frame caller honours the interval. A diagnostic forced-relay mode still registers but sends no punch.
- Only relay control magic from the pinned relay endpoint enters the control decoder. Raw relayed player datagrams from that endpoint are returned as not handled.

### Forwarding

Relayed player traffic has no outer envelope: a room has exactly one destination, and sending from the bound service socket makes the datagram arrive from the relay endpoint.

The relay is deliberately unable to forward arbitrary UDP. `inspectPlayerDatagram` performs every check possible without the private session descriptor: bounds, framing, identity, CRC and message-specific payload shape. The session cookie it extracts is not authentication for the relay; the server-issued token is. The strict pass accepts every player-link message a relayed session needs, including route probes (so a committed relay route can be measured like a direct one), session events and rematch choices. It rejects a Ready with a zero bootstrap proof.

The room binds on the client's strict Hello: the link's initiator is the client, so an early host-shaped or stale datagram cannot select the room.

### Observed endpoint

The relay is the only party that sees how a peer's UDP socket looks from the internet. The observed-endpoint extension (record version 3, kinds disjoint from the spectator kinds) returns that view, so hosting does not depend on an outbound HTTPS lookup of the public address.

- `ObservedRequest` authenticates exactly like Register (room, role, registration token, same source as the control connection) and performs the same binding, so it also completes the ordinary punch exchange when both peers are bound.
- The answer goes only to the requesting endpoint and echoes only that role's token. The other peer holds a different token, so it can neither read nor forge the address.
- A refused request gets no record at all.
- On the client, discovery is on automatically for a player-lane host registration, the only party that needs its own public mapping. It sends a request every 500 ms, at most 6 times (about 3 s). An older relay drops the versioned record, so the spent budget becomes an explicit "this relay cannot report your public address" (`observedDiscoveryExhausted`).
- `applyObservedRegistration` fails closed on an unconfigured client, on a token that is not this registration's, on an unusable endpoint, and on a second conflicting answer, which also invalidates the record instead of picking a winner. Repeating the same endpoint is idempotent.
- Accepted shapes: IPv4, non-zero address and port, unicast, not link-local. Loopback and private are accepted so a LAN relay works. A separate, stricter test says whether the observation may be advertised as a public route candidate; a private observation is a valid rendezvous alias and never a public candidate.
- Callers must branch on `relaySupportsObserved`. False means no authoritative answer and requires an explicit message, never a silent fallback that looks like success.

## The spectator lane

One host source registers per room. Each viewer is admitted separately with its own grant, its own relay-issued UDP registration token and its own capacity reservation.

### Source

- The source proves it is the paired host by presenting the spectator registration token from its player Welcome, from the same address as its player control connection. A player registration token is not accepted here, and the spectator token cannot register a player.
- An Accepted source welcome carries a 32-byte HMAC-SHA256 grant key for this source generation. The key goes only to the authenticated source. It never travels toward a viewer and is never logged.
- A new registration supersedes the old generation; every viewer admitted under the old one is detached explicitly.
- A spectator admission is a control-only TCP exchange. Any byte after the Hello is treated as an attempt to tunnel through the lane.

### Viewer

A viewer proves admission one of two ways:

- Grant: a host-issued, single-use grant signed with the source's grant key. The relay verifies the MAC through a seam (`SpectatorGrantVerifier`, backed by the shared grant helper in `src/spectator/`) and enforces every binding itself: session, viewer, generation, route, endpoint, expiry, single use. A grant minted for a direct or punched route is not a relay capability even with a correct MAC. A remaining lifetime beyond the configured maximum (default 300 s) is refused as a minting bug. Consumed grant ids are remembered until their lifetime has elapsed.
- Public token: the copied-code path. The bearer token from the host's Welcome authorizes only a fresh reservation. The relay mints a unique viewer id and UDP registration token for every retained TCP lease. Public leases are bounded by the retained TCP connection and the UDP idle timeout.

Expired, wrong viewer, wrong session and replayed grants are reported to the peer as one refusal and distinguished only in the service's own metrics, so a prober cannot use the reason as an oracle. When no verifier is linked the lane answers Unsupported and admits no one.

Lifetimes:

- A viewer consumes capacity at TCP Welcome and must bind its UDP endpoint within the spectator registration timeout (default 15 s). TCP activity cannot extend that deadline. This budget is separate from the player registration budget so idle TCP leases cannot pin every viewer slot.
- The Welcome is not a detached reservation. Closing the viewer's TCP connection detaches the viewer at once, so the client must keep the connection for the whole session.
- An authenticated endpoint migration keeps the capacity slot and drops the previous binding.
- A Detach from a viewer always names that viewer. A Detach from the source names one viewer (an authenticated kick) or zero for the whole source. When a viewer's slot is released the source is told which one, so it can stop fanning out without waiting for a timeout.

### Data frames

The player lane needs no envelope, but the spectator lane fans one source out to many viewers and several source-to-viewer records do not name a viewer. A spectator data frame is a fixed 24-byte header followed by one complete spectator datagram. The relay validates the header and the inner datagram strictly (`inspectSpectatorDatagram`: bounds, magic, version, type, direction, role, self-consistent session identity, CRC, payload shape) and forwards the whole frame byte for byte. It never rewrites or re-frames the inner record. The header is routing, not authentication; the registered UDP endpoint binding is the authenticator. A viewer may originate only viewer-role records and the source only source-role records. The relay does not own the session descriptor, so it checks the datagram against its own carried identity and requires that identity to equal the one the source pinned at registration. A stale source generation is refused.

### Retention

Player and spectator lifetimes are independent. When either player control stream ends, both player leases and their UDP bindings are discarded, but the room capability and the source and viewer leases stay until the retained source closes or misses its refresh deadline. A retained-only room accepts no replacement source: its player authentication state is gone, so nothing can prove host ownership.

## The topology lane

The topology lane carries the resilient spectator control plane (a signed control envelope around a control datagram) for enrolled nodes whose direct route to the host authority is unavailable. It has its own namespace and credentials.

- The authority is the live game host. It enrolls with the spectator registration token from its player Welcome, from the same address as its player control connection, and receives a fresh per-generation topology grant key. Re-enrollment supersedes the old generation and detaches its nodes.
- Each node is admitted with an authority-signed, single-use HMAC grant naming its exact node id. There is no bearer or public admission: enrollment is always an explicit authority decision. The MAC is verified through `TopologyGrantVerifier`; expiry uses the service's injectable wall clock. A node welcome never carries the grant key.
- Node admission is transport-neutral. The injected game runtime owns no TCP stack, so a node may redeem its grant over UDP; the answer goes only to the exact source that presented it. UDP has no delivery guarantee, so an exact retransmission of an already redeemed grant at the same generation returns the same lease, not a replay refusal and not a second token. An authority Hello is never honoured over UDP.
- The relay never holds a topology credential. Envelope authentication is end to end. `inspectTopologyControlDatagram` validates only public shape: the envelope prefix and a fully decodable inner control datagram. The envelope's own node id is cross-checked against the admitted binding. Node frames name the sending node; authority frames name the destination node.
- A topology data frame has a fixed 24-byte header, like the spectator frame.
- A node must bind its UDP endpoint promptly, registered nodes idle out, and the authority must keep refreshing its registration.
- The lane ends with the player session. It does not survive into the retained recording. A retained-only room accepts no replacement authority. When the authority's lease closes, each node gets a detach naming AuthorityLost.

## Limits and fairness

- Token buckets on a monotonic clock, independent for packets and bytes: per-room and per-viewer UDP, per-connection TCP, registrations, and connections per source address. A zero rate or capacity rejects everything. A bucket that has had time to fill saturates without computing the product of elapsed time and rate.
- The connection bucket for an address is kept after its last room, socket or viewer closes (retention 60 s, at most 4096 tracked addresses). Erasing it at once would give a connect-close loop a fresh burst every time. Rejected attempts count as activity. Only entries with no active owner are swept, and an unexpired entry is never evicted to make room: a new address is rejected instead. No state is created for a socket already rejected by a global or tracking cap.
- A connection is charged to a lane only once its Hello identifies one, so the accept quota is per address, not per lane.
- Per-turn work is bounded: UDP packets per turn, per-room packets and bytes per turn, unbound and control packets per turn, accepts per turn, TCP bytes per connection per turn.
- One UDP socket preserves kernel receive order, but the allowances do not share fate. The receive loop scans enough queued datagrams to serve one full player allowance, one full spectator allowance and the unbound/control allowance. Once a lane has spent its allowance its excess is discarded while scanning continues, so a spectator burst queued before a player input cannot hide it.
- The starting connection rotates each turn so one busy socket cannot always precede the others.
- An unknown record version is dropped, not guessed at.
- Tokens are compared in constant time.

## Lifetimes and shutdown

Defaults: join timeout 10 s, pair timeout 60 s, player and source registration timeout 120 s, spectator viewer registration 15 s, viewer idle timeout 120 s, maximum room idle 12 hours, housekeeping every 250 ms. A spectator registration lease shorter than the housekeeping period is reclaimed on the first turn at its deadline.

Elapsed time is computed so it cannot wrap. A service turn captures the time once, but the TCP receive path stamps connections with a later reading; a plain unsigned subtraction of a stamp slightly ahead of the turn's time would produce a huge value and expire a healthy room.

`requestStop` is cooperative and bounded: stop accepting, tell every spectator and topology peer that the service is stopping and when it may retry (default 5 s), flush queued control bytes, then close everything within the drain budget (default 3 s). The port is released, so an immediate restart succeeds.

`pumpOnce` is one bounded service turn (accept, UDP, TCP, expiry, metrics) and returns false only on an unrecoverable socket error. It is public so a front end or a test can step the service deterministically. Calling `run` before a successful `start` is a fatal runtime misuse.

## Logging and metrics

- No secret reaches a log line. Registration tokens, viewer access tokens, grant MACs, grant keys and session cookies are never formatted. Room ids are join capabilities too, so a room appears as a per-service ordinal plus a salted, non-invertible 32-bit tag.
- The log file rotates over a fixed number of generations with a bounded total size. Nothing is written past the last generation.
- A health line is emitted every metrics interval. The same summary is available on demand, along with a metrics snapshot: rooms, connections, viewers, nodes, tracked addresses, per-lane bytes, observed-endpoint answers and refusals, and the time spent inside pump turns over a recent window (the poll wait is not counted).

## Record families

[RelayProtocol.h](../src/net/RelayProtocol.h) is the socket-independent codec. Every integer is little-endian. No object layout, socket address or handle crosses the wire. The magic spells `QRL1` and the common header is 8 bytes. The 16-bit version selects an independently versioned family, each with a disjoint kind space:

| Family | Version | Kinds | Record sizes (bytes) |
|---|---|---|---|
| Player | 1 | Hello 1, Welcome 2, Register 3, Ready 4 | 28, 80, 48, 52 |
| Observed endpoint | 3 | request and answer (0x30, 0x31) | 48, 56 |
| Spectator | 3 | Hello 0x11, Welcome 0x12, Register 0x13, Ready 0x14, Detach 0x15; data frame 0x16 | 112, 112, 64, 72, 64; frame header 24 |
| Topology | 4 | Hello 0x20, Welcome 0x21, Register 0x22, Ready 0x23, Detach 0x24; data frame 0x25 | 100, 104, 56, 64, 64; frame header 24 |

- A relay or client that predates an extension fails its version check and drops the record. An unsupported extension is an explicit failure, never a misreading.
- The spectator and observed-endpoint families share version 3. A dispatcher must tell them apart by kind and shape.
- The data-frame kinds are excluded from the fixed-size control kind enums, so a variable-length frame can never satisfy a fixed-size control decode.
- The topology domain exists only in version 4 records; the version 1 codec never accepts it.
- An endpoint's IPv4 uses the socket-address representation and its port is host order.
- Encoders and decoders are atomic: output is unchanged on failure. Party rules are enforced at encode and decode: a field that belongs to the other party must be empty.
- `peekRelayVersion` reads only the header's version so a dispatcher can pick a decoder. It returns false when the buffer is too short or carries a different magic.

## Files

| File | Holds |
|---|---|
| [RelayService.h](../src/relay/RelayService.h), [RelayService.cpp](../src/relay/RelayService.cpp) | the service |
| [RelayServiceVerb.h](../src/relay/RelayServiceVerb.h), [RelayServiceVerb.cpp](../src/relay/RelayServiceVerb.cpp) | option parsing, stop handling, exit code |
| [RelayServerCore.h](../src/relay/RelayServerCore.h), [RelayServerCore.cpp](../src/relay/RelayServerCore.cpp) | datagram inspectors, token bucket |
| [RelayServer.cpp](../src/relay/RelayServer.cpp) | the deprecated standalone shim |
| [RelayProtocol.h](../src/net/RelayProtocol.h), [RelayProtocol.cpp](../src/net/RelayProtocol.cpp) | record codec |
| [RelayClient.h](../src/net/RelayClient.h), [RelayClient.cpp](../src/net/RelayClient.cpp) | pairing and UDP registration clients |
| [relay/tests](../src/relay/tests) | service and core tests, live smoke scripts |

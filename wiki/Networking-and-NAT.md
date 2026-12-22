# Networking and NAT

This page covers the transport under a netplay session: sockets and name resolution, the pre-game control link, route candidates and route selection, route sampling (ping measurement), hole punching, router port mapping, the randomness source, and the spectate address. The relay service is on [Relay](Relay.md); message layouts are on [Wire protocol](Wire-Protocol.md).

## Sockets

[Sockets.h](../src/net/Sockets.h) wraps Winsock. The caster uses blocking calls with timeouts; the in-game DLL polls non-blocking each frame.

- `UdpSock`: a bound, non-blocking datagram socket with a select-based wait. It can adopt an existing socket handle (for example one handed over with `WSADuplicateSocket`) and can release ownership without closing, which is how a proved route outlives the object that established it.
- `TcpConn`: a connected stream that frames messages as `[u16 totalLen][header+body]`.
- `TcpListener`: the accept side.
- `netInit` is refcounted process-wide Winsock setup.

Rules and traps:

- Binds are exclusive (`SO_EXCLUSIVEADDRUSE`). A port owned by another application fails at bind with `WSAEADDRINUSE` instead of silently sharing. The error code is captured before the socket is closed.
- UDP sockets request 256 KiB receive and send buffers (`SO_RCVBUF` and `SO_SNDBUF`, best effort) so bursts during stalls or fades do not overflow the OS queue.
- UDP connection resets are disabled (`SIO_UDP_CONNRESET`). Windows otherwise turns every ICMP port-unreachable into a queued `WSAECONNRESET`, so one closed punch target would leave dozens of reset notifications in front of valid datagrams from other peers on the same socket. Wine and unusual providers may ignore the option, so `recvFrom` also skips a bounded backlog of `WSAECONNRESET` and `WSAENETRESET` notifications, and treats `WSAENETDOWN` and `WSAEADDRNOTAVAIL` as transient empty reads to tolerate brief Wi-Fi roams.
- `UdpSock::drain` discards every queued datagram. It is used before launch so stale hellos from a failed session cannot reach the next game's peer-learn path.
- `TcpConn::connect` takes a numeric IPv4 only. It must not block on a name lookup inside a timeout sized for a TCP handshake. It distinguishes refused from timed out. `TCP_NODELAY` is set.
- `TcpConn::sendMsg` gives up after about 5 s of `WSAEWOULDBLOCK`; a wedged peer is an error, not a hang.
- `TcpConn::recvMsgEx` returns distinct outcomes (Msg, Timeout, Closed, Corrupt, Error). A timeout of 0 still polls the socket once, so it works as a pump operation. The legacy `recvMsg` maps Msg and Timeout to true (Timeout leaves the type as `MSG_NONE`) and the rest to false.
- `TcpConn::closeGraceful` shuts down the send side, drains the peer's remaining data for a bounded time, then closes. A bare close answers in-flight peer frames with RST, which destroys the peer's unread data, including a final error text. Use it after any deliberate final send.
- `nowUs` converts QPC ticks with a quotient and remainder split ([MonotonicTime.h](../src/net/MonotonicTime.h)). The naive `ticks * 1000000 / freq` overflows 64 bits at ordinary uptimes on a 10 MHz counter.
- The local-address enumerator probes the default-route interface first (a non-sending UDP `connect` to 8.8.8.8:53 plus `getsockname`) and places it ahead of operational unicast IPv4 addresses from `GetAdaptersAddresses` (deduplicated, loopback included) so a real LAN address beats virtual Docker/WSL/Hyper-V/VPN adapters. `localIpv4RankBE` ranks unusable addresses 0, VPN overlays and CGNAT (25/8, 26/8, 100.64/10) 1, public 2, and RFC1918 LAN 3.
- Public IP discovery ([PublicIp.cpp](../src/client/PublicIp.cpp)) tries RFC 5389 STUN Binding requests ([Stun.h](../src/net/Stun.h)) across four servers (`stun.l.google.com:19302`, `stun1.l.google.com:19302`, `stun.cloudflare.com:3478`, `stun.stunprotocol.org:3478`) with a 1.4 s total deadline before falling back to HTTPS lookups via `wininet.dll`, so discovery works directly over UDP without system HTTP proxies or WinInet TLS.

### Name resolution

`Endpoint::parse` is numeric only: strict dotted quad, no lookup, no allocation, never blocks. Hostnames go through `resolveEndpoints`:

- A numeric IPv4 literal is handled synchronously on the calling thread with no resolver call. Surrounding whitespace and one layer of brackets are accepted.
- An IPv6 literal gets a definite answer: this build cannot reach it.
- A hostname is validated first. Empty, over-long (more than 255 characters), embedded-NUL input, labels longer than 63 characters, and anything a resolver could read as a path, port, credential, scope id or non-ASCII label are rejected before any I/O. Internationalised names must already be punycoded.
- The lookup itself runs on a short-lived worker thread because `GetAddrInfoW` has no timeout. The caller waits at most the budget (default 4000 ms, maximum 60000 ms) and then returns Timeout and abandons the worker; the job object is refcounted so whoever drops the last reference frees it. The worker holds its own Winsock reference so a caller that timed out cannot unload the provider under it.
- Answers are filtered to IPv4, deduplicated, and bounded to 8 candidates, in the resolver's own preference order. An answer of 0.0.0.0, multicast or broadcast is treated as poisoned and dropped.
- `out` is cleared first and empty on failure. The error and a player-readable detail sentence are always written.

### IPv6 status

The stack is IPv4-only at the protocol layer, not only at the parser: `Endpoint` is a `sockaddr_in`, the control protocol carries a 32-bit address and 16-bit port, and the relay protocol's address type is `Ipv4Endpoint`. Resolution therefore filters to `AF_INET`. A host that publishes only AAAA records returns `NoAddress` with the text from `resolveIpv6UnsupportedText()`. The family policy lives in one place, `resolveFamilySupported()`. Adding IPv6 means widening `Endpoint` and the wire encodings and then changing that function.

## The control link

The pre-game handshake (version, identity, tuning, route candidates, route commit, runtime barriers) talks to a [ControlLink](../src/net/ControlLink.h), not to a transport. Two implementations exist:

- `TcpControlLink`: a non-owning pass-through over an existing `TcpConn`. The caster uses it for the handshake that runs through the traffic relay's pairing connection.
- `UdpControlLink`: the same messages over a UDP socket, ordered and retransmitted by the reliable channel, reachable through hole punching. Direct hosting and joining use it.

The handshake code does not branch on which one it has.

The direct control link is UDP because a stream connection cannot cross a NAT with no port forward: the joiner would fail at connect before a single UDP datagram is sent, so hole punching and the relay would never get a chance. Hole punching needs both sides to send outward at the same moment on the port they will use, which only a UDP socket offers.

### Sharing the socket

The UDP link runs on the same socket that carries data, not on one of its own. A punched hole is a property of one 5-tuple, so a handshake on a second socket would prove nothing about the socket the match uses and would double the NAT mappings to open. When the handshake completes, the route it completed over is a route the game can use.

Because the socket is shared, the link never assumes it owns every datagram:

- Anything that is not a control datagram goes to the foreign sink (`setForeignSink`). Route probes, punch packets and game traffic are normal on this socket and must be handed back, not dropped.
- A loop that reads the socket itself must offer what it reads with `offerDatagram` and must not treat an unrecognised datagram as garbage.
- Classification is exact: every control datagram is a `packMsg` frame with magic `Q99N`. The link owns five types: `MSG_LINK_HELLO`, `MSG_LINK_HELLO_ACK`, `MSG_REL_DATA`, `MSG_REL_ACK`, `MSG_KEEPALIVE`. Any other type with the same magic belongs to a different conversation and is passed on. The player link uses a different magic and the punch protocol has no header at all.

### Establishment

Establishment is a two-packet exchange below the message layer, so the message layer is identical to the stream path (the host still speaks first with `MSG_VERSION_CONFIG`):

```
joiner -> host   MSG_LINK_HELLO      { protocolVersion, nonce }
host   -> joiner MSG_LINK_HELLO_ACK  { protocolVersion, nonce echoed }
```

- The hello is sent every 100 ms while connecting, to every known address for the peer (up to 8 targets). Adding a new target while connecting sends one hello immediately without waiting for the next retry interval.
- The nonce comes from the secure random source and is never zero. A degraded draw is reported in the log but does not stop the connection.
- The client accepts an ack only when both conditions hold. The nonce must match, which ties the answer to this attempt and not an abandoned one. The source must be an address the client sent a hello to. Without the source check anyone who observes a hello could answer from an address of their choice and beat the real host, and the link then carries the session cookies.
- The host accepts the first well-formed hello and pins that peer. A repeat of the same attempt means the ack was lost, so it answers again. A different source or nonce is a second connector and is ignored: one control channel serves one peer. `expectPeer` restricts the host to one known source.
- The protocol version is carried but not enforced at the link. A mismatch has a useful message at the message layer; failing here would replace it with a silent timeout.

### Running

- Messages ride the reliable channel. A message whose envelope would exceed 1200 bytes (`kLinkMaxDatagram`) is refused before it reaches the channel. 1200 is the buffer size the shared read loops use.
- More than 64 unacknowledged messages (`kLinkMaxUnacked`) means the peer stopped acknowledging; the link reports itself wedged.
- Any well-formed control datagram from the peer counts as liveness.
- The idle timeout is 90 s (`kLinkIdleTimeoutMs`), not the reliable channel's 10 s. The peer is legitimately silent for a long time in the middle of the handshake while it creates the game process and injects the DLL. The handshake's own waits detect an absent peer promptly; this timeout is only the backstop for a link nobody is waiting on.
- `recvMsgEx` polls the socket once on every call, in both ownership models, and waits in bounded slices so retransmits and keep-alives keep running inside a long wait. A caller passing timeout 0 returns after that single poll.
- `closeGraceful` keeps retransmitting until the peer acknowledges the last message or the budget runs out. This is the datagram form of the stream's graceful close.
- A link is neither copyable nor movable: the reliable channel's callbacks capture its members.

### The accept side

`UdpControlListener` serves several conversations on one address: a joiner and spectate probes before a match, spectate probes during one. Two links reading one socket would lose datagrams to each other, so the listener is the only reader and dispatches by source address.

- Up to 5 peers (`kLinkMaxPeers`).
- An established conversation owns its source address. Only a well-formed hello from an unknown source may create a conversation, so stray datagrams cannot occupy slots. A new link is bound to its source before it sees the hello.
- When every slot is busy a hello is dropped silently; the peer retries.
- Each link is driven through `setExternalPump`, which the listener installs. A link waiting inside `recvMsgEx` pumps through the listener; a re-entry guard stops it from draining the socket under its own iteration.
- `accept` returns the oldest established link not yet handed out. The listener keeps driving it until `release`. Links that died unclaimed are dropped; a claimed one stays until the owner releases it so the owner can read the failure.
- A listener can be built in injected mode: it uses the socket only for replies and receives datagrams through `offerDatagram` from the one owner of the receive queue.

### Dialling

`dialControlLink` is the joiner side. It runs three things at once on one socket:

1. hellos to every address the host might be at
2. a punch-relay registration, so the relay can see our mapping
3. a punch-relay lookup for the host

The lookup is the important one: the relay answers both parties to a lookup, so asking where the host is also tells the host where we are, and it starts sending outward too.

- On a LAN, or against a host with a reachable port, step 1 succeeds on the first hello and the relay is never waited on.
- The relay's answer is an additional address to greet, never a replacement. The advertised address is often the one that works, and on a LAN it is the only one that can. Later valid mappings are added too (NAT rebinding).
- The punch relay may be null; punching is then off and only direct hellos remain.
- `onTick` is called about every 100 ms and returns false to cancel.
- The punch session lives only for the duration of the dial. The link's reference to it is cleared before the function returns, because late relay answers and punch probes are normal.

## The reliable channel

[Reliable.h](../src/net/Reliable.h) is a Go-Back-N sequenced channel over datagrams.

- The sender buffers unacknowledged messages and retransmits all of them, in order, every 50 ms.
- The receiver accepts only the next in-order sequence and acknowledges its latest in-order sequence. A duplicate or a gap re-triggers the same acknowledgement.
- A keep-alive is sent every 1000 ms. The peer is declared dead after 10000 ms without any incoming datagram.
- It is transport-agnostic: raw datagrams leave through a callback, so tests can interpose loss.
- A message is enqueued before it is transmitted, and the retransmit loop works on a snapshot, because a synchronous transport can deliver the acknowledgement re-entrantly.

## Route candidates

[RouteCandidates.h](../src/net/RouteCandidates.h) classifies IPv4 addresses and validates the bounded candidate set each side advertises on the control channel. All addresses and ports in a candidate are in network byte order.

Classification:

- loopback: 127.0.0.0/8
- private: 10.0.0.0/8, 172.16.0.0/12, 192.168.0.0/16
- link-local: 169.254.0.0/16
- never a unicast candidate: 0.0.0.0/8, multicast, class E, broadcast

Candidate kinds: Private (the peer's advertised local address), PublicObserved (the peer's server- or NAT-observed public mapping), Relay (the configured relay allocation).

A received set is validated before a single probe is sent, and fails closed:

- at most 4 private entries plus one public plus one relay (6 total)
- no zero address or port, no duplicate endpoint (even across kinds)
- a private candidate must be private or loopback; loopback is accepted so localhost sessions race and label the loopback path as LAN; link-local is excluded because it needs scope information the wire does not carry
- a public candidate must not be private, loopback or link-local
- a relay candidate may be private (a LAN relay) or public, never link-local
- at most one public and one relay entry

Probes are sent only to accepted candidates.

`collectPrivateCandidates` builds the local advertisement from the enumerated addresses: keep advertisable private and loopback addresses, dedupe, bound the count, and keep non-loopback entries ahead of loopback so a real LAN address is never evicted by 127.0.0.1. A zero advertised port produces no advertisement. `collectPrivateCandidatesWithLoopback` guarantees 127.0.0.1 is present, replacing the last LAN address if the set is full; it exists because adapter enumeration does not always return a loopback adapter and several casters on one PC need that route.

### Labels and selection

[RouteSelection.h](../src/net/RouteSelection.h) adds a finer label to the binary wire route kind: LanDirect, PublicDirect, PublicDirectPossibleHairpin, Relay. A public-direct candidate reached from the same observed public address as this peer is a possible NAT hairpin and is labelled as such, never as LAN.

Selection among validated direct candidates:

- lowest p95 round trip wins
- tails within 3000 microseconds (about a sub-frame) are tied; a tie prefers LAN, then lower loss
- a validated direct candidate always beats the relay, whatever the deadline
- the relay is selected only when no direct candidate validated and the bounded direct deadline has expired
- otherwise there is no selection yet

Both peers must confirm the same session id and route kind before socket handoff. A stale or mismatched commit fails closed.

[RelayRoute.h](../src/net/RelayRoute.h) holds the direct-first commit policy. Probes may run for both routes, but exactly one route is committed and it never migrates under the running match. Direct wins the update in which both become usable. The relay may be chosen only after the direct grace of 1500 ms; the overall deadline is 12000 ms. Once the relay is committed a later direct packet cannot retarget the session. A forced-relay mode skips the direct probe.

## Route sampling and ping measurement

Tuning and the HUD use the selected route's own UDP round trip, measured in microseconds and corrected for responder dwell. A tick-quantised round trip can only express multiples of the system tick (about 15.6 ms), which made a sub-millisecond LAN alternate between 0 and 47 ms.

[RouteRttEstimator.h](../src/net/RouteRttEstimator.h) is the estimator. It does no I/O; the caller supplies monotonic timestamps and the echoed reply fields.

- Each probe carries a unique nonzero sequence and an opaque monotonic send stamp that the peer echoes.
- A reply whose echoed stamp does not match the probe is rejected as stale.
- Karn's rule: a probe that was retransmitted yields no sample, because its reply is ambiguous.
- A session, route or endpoint change calls `reset`, which clears the window and bumps the generation. A reply from an older generation can never repopulate the estimator.
- The responder reports its dwell (probe receive to reply send, on its own clock) and it is subtracted, so the sample is transit only.
- A second reply for a resolved probe, or a reply for an unknown sequence, counts as a duplicate, never as a second sample. Reordered replies still match by sequence.
- A probe older than the timeout that never replied counts as a loss. Loss is reported in parts per thousand of probes sent.
- Counters: sent, unique replies, duplicates, stale, ambiguous, timeouts, losses, local-stall discards.

Local-stall rejection: the receive stamp is taken when our service loop gets to the datagram, not when it arrived. If our own loop was late, the elapsed time is partly ours. The caller calls `onServiceTick` once per loop iteration before draining the socket; when the gap since the previous tick exceeds the configured threshold, replies processed in that iteration are discarded as samples. The probe still resolves and is not charged as a loss. The rule keys on how late our loop was, never on how large the sample is, so a real latency increase is still measured. p95 alone cannot cover this case because a stall produces many consecutive bad samples. The threshold is configuration, survives `reset`, and is off (zero) by default.

[RollingWindowStats.h](../src/net/RollingWindowStats.h) is the bounded window behind it: a fixed inline ring with count, minimum, maximum, mean, nearest-rank percentiles (p50, p90, p95, p99), standard deviation, and median absolute deviation as the robust jitter measure. The policy reads p95, so a single large outlier is visible in the maximum but does not become permanent delay, and a single optimistic zero cannot erase a sustained high tail. `newest()` is what a live display shows while the windowed statistics feed policy.

The probe messages are `RouteProbe` and `RouteProbeAck` on the player link ([Wire protocol](Wire-Protocol.md)). They are handled by the socket pump, not by the link core.

## Hole punching

Two peers behind NATs know only their own private endpoints. A third party that sees both public mappings tells each side about the other, both send probes outward at the same time, the first probe opens the local NAT's return path and the peer's probe arrives through it. After that the two talk directly.

The project uses the public Autopunch relay for this (a lightweight UDP rendezvous protocol). Its host name and port are constants in [Autopunch.h](../src/net/Autopunch.h). It is hard-coded on purpose: a configurable default that points at a placeholder is a traversal helper that is off. It never carries game traffic. It complements the project's own [relay](Relay.md): this one gets a direct route established, the project relay carries the match when no direct route exists.

### Protocol

| Packet | Direction | Bytes | Layout |
|---|---|---|---|
| Register | to relay | 2 | `localPort_be16` |
| Lookup | to relay | 8 | `localPort_be16`, `targetIPv4_be32`, `targetPort_be16` |
| Mapping | from relay | 8 | `internalPort_be16`, `natPort_be16`, `ipv4_be32` |
| Punch | peer to peer | 1 | `0x00` |

- Every multi-byte field is big-endian. The IPv4 address is copied unchanged from the socket layer at both ends; no host-order conversion belongs in the codec.
- The largest packet is 8 bytes.
- There is no version field, no negotiation and no error reply. A wrong byte is silence.
- A mapping is valid only when it is exactly 8 bytes and no field is zero. A zero means the relay has nothing; acting on it would aim punches at a null address.
- The caller must check that a mapping datagram came from the relay endpoint before decoding it. A forged mapping would redirect this client's punch bursts.
- The punch byte is consumed by the transport and never delivered to the game.

Byte-order trap: `encodeLookup`, `encodeRegister` and `AutopunchSession::setTarget` take the port in host order and serialise it big-endian themselves. Every `Endpoint` and route candidate carries a network-order port. Passing one of those asks the relay about a byte-swapped port that no registration matches, and the only symptom is that no mapping ever arrives.

### The one-peer session

[AutopunchSession.h](../src/net/AutopunchSession.h) drives the protocol on a caller-owned socket with a caller-supplied clock.

| Constant | Value | Meaning |
|---|---|---|
| `kRegisterIntervalMs` | 2000 | re-register well inside the shortest NAT mapping lifetime |
| `kLookupIntervalMs` | 1000 | keep asking until a mapping arrives |
| `kPunchBurst` | 4 | probes per burst; any single one may be dropped while the NAT builds its mapping |
| `kPunchIntervalMs` | 250 | time between bursts |
| `kPunchWindowMs` | 10000 | stop punching after this long without success |

- Registration continues for the whole session. The mapping it maintains is the one the peer is told about.
- Only the side that knows whom it is calling sends lookups. The other side is told anyway, because the relay answers both parties. A host that only registers is waiting to be told and must keep registering.
- Punching continues until a probe arrives from the peer's mapped address (or from a shifted port on the same peer IPv4, which updates the learned endpoint and triggers one confirmation burst) or the window closes.
- After burst 0, while the peer is still unreachable and its IPv4 is sweepable (unicast, non-loopback, non-link-local), each burst also sends 4 nearby-port sweep probes rotating through `±1..±8` (clamped to ports `>= 1024`) to punch through symmetric NATs that shift external ports. `RelayUdpClient` applies the same burst-1+ sweep and shifted-port acceptance for direct relay-rendezvous punching.
- The punch window is measured from the moment the relay reports where the peer is, not from session start, and it restarts on every new mapping. A host that has waited an hour punches as hard as one that started ten seconds ago.
- "Send at once" is a flag, not a back-dated timestamp.
- A later mapping supersedes an earlier one; the punch at the new address is immediate and the open-path evidence is reset.
- A clock that goes backwards counts as due.
- A dial with a target accepts a mapping only for that exact target IPv4. The relay may answer with the registered internal port, with the observed NAT port, or with another registration on the same public address (for example the host's spectator sidecar socket, which bridges control hellos). A mapping for a different address is an unrelated notification and cannot redirect the dial. A registration-only session has no target and accepts its caller's mapping.
- A datagram from the relay that is not a usable mapping is still consumed.

### The source-side peer set

A spectator source receives a mapping for every viewer that asks about it, so it needs many punch windows at once. [AutopunchPeerSet.h](../src/net/AutopunchPeerSet.h) holds that state. It owns only traversal state; spectator authentication still decides admission.

- Limits: 32 peers, 4 endpoints per public IPv4, 15000 ms peer lifetime. They match the source's default viewer capacity and are transport limits, not admission limits.
- The source also asks. A caster machine registers twice from one public IPv4 (the player control socket and the spectator sidecar socket), and the relay's notification can reach the wrong socket. So the source sends its own lookup from the sidecar socket for each viewer its control channel told it about (`addLookupTarget`, up to 32 lookups, 10000 ms window per viewer). The answer comes back to that socket and the relay notifies the viewer at the same time. The viewer's spectator port travels in the client intent for this purpose.
- `addKnownPeer` punches at an address the source already knows without waiting for the relay. On a full-cone or address-restricted NAT that alone opens the return path.
- The relay is never a lookup target, and a mapping that points back at the relay or at a non-unicast or link-local address is dropped.
- Asking again for the same viewer restarts its window. A duplicate mapping extends the life of a tracked peer but does not restart a route already proved, and does not disturb other peers.
- A malformed datagram from the relay is consumed so it cannot be decoded as spectator traffic. A one-byte probe never creates a peer or a viewer; it proves an already tracked endpoint, or updates an unproved peer on the same IPv4 (preferring a port within `±8`).
- An optional node id lets a later mapping update exactly one known peer during NAT rebinding. Without one, state is keyed by endpoint.

## Port mapping

Direct hosts run [PortMapper.h](../src/net/PortMapper.h) for both the host control port (exact port required) and the spectator source port (alternate external port allowed on conflict).

It tries three protocols in order:

- **PCP (RFC 6887):** a 60-byte nonce-checked UDP MAP request to the gateway on port 5351. Falls through on timeout or `UNSUPP_VERSION`.
- **NAT-PMP (RFC 6886):** a 12-byte UDP request to the gateway on port 5351, followed by an external-IP query (op 0) on success.
- **UPnP IGD v1/v2:** SSDP `M-SEARCH` sent both to multicast `239.255.255.250:1900` and unicast to the gateway on port 1900, an HTTP GET for the device description (supporting `<URLBase>`, `Content-Length` and chunked framing), and a SOAP `AddPortMapping` preferring `WANIPConnection:2` > `WANIPConnection:1` > `WANPPPConnection:1`. Error `725` retries once with a permanent lease (`0`); error `718` tries `AddAnyPortMapping` (on IGD:2) and nearby ports `+1..+4` when alternate ports are enabled. `GetExternalIPAddress` runs after mapping.

Rules:

- Best effort and optional. A refusal, a timeout, UPnP being off, or a hostile answer all mean the session carries on with the direct and punched routes it already had. Nothing here may fail a match or delay hosting: the work runs on its own thread and `requestUdp` returns at once.
- On startup the worker also checks Windows Firewall inbound UDP rules for the running executable via dynamic COM (`HNetCfg.FwPolicy2`, with `HNetCfg.FwMgr` fallback; reports `Unknown` under Wine) and flags private/CGNAT (`100.64.0.0/10`) external WAN addresses so the host UI can warn when direct hosting may need hole punching or a relay.
- The mapping is a lease of 3600 s, renewed at half-lease (capped at 15 minutes) while the session runs; permanent leases stay active until stopped. If the caster is killed the router forgets a timed lease on its own. `release` removes the mapping (`lifetime 0` for PCP/NAT-PMP or `DeletePortMapping` for UPnP) and stops the worker; the destructor calls it.
- Discovery gives up after 3000 ms; HTTP requests time out after 4000 ms; an HTTP response is bounded.
- The gateway and the local address facing it come from `GetBestRoute` toward 8.8.8.8, falling back to the lowest-metric `0.0.0.0/0` entry in `GetIpForwardTable`. The SSDP search is sent from the router-facing interface, not from the default multicast interface.
- Nothing from the network is trusted. Every response is parsed with explicit bounds. The SSDP LOCATION must be a plain http URL on the device that answered and on the gateway or RFC1918 space. The control URL may be absolute, rooted or relative and is resolved against `<URLBase>` (when on the same host/port) or the description URL; a result on another host is refused. The description is scanned per `<service>` block, not parsed as general XML.
- Values interpolated into SOAP are XML-escaped and control characters are dropped.
- UPnP fault 718 means the port is already mapped to another machine; fault 725 means only permanent leases are accepted.

The `wire` namespace is pure (encode and parse only) and unit-tested without a network. `PortMapper` owns the sockets, the schedule and the state (Idle, Working, Mapped, Failed, with the protocol name and one status sentence).

## Secure randomness

[SecureRandom.h](../src/net/SecureRandom.h) is the one randomness source for control-plane identity (room ids, nonces, viewer identities). The provider chain, in order:

1. `BCryptGenRandom` with the system-preferred RNG
2. `RtlGenRandom`
3. a labelled last-resort mix that always reports `degraded = true`

- Both DLLs are resolved at run time and each provider is probed once with a real draw, so a Wine prefix whose provider is a stub degrades to the next one instead of failing to load the caster. Neither DLL is a load-time import. The modules are never freed.
- `degraded` is always written and must never be swallowed. A caller that mints identity material logs it. A degraded draw is not suitable for anything that must resist an attacker who can observe timing. It still succeeds for a rendezvous alias.
- A buffer of 8 bytes or more that comes back all zero is redrawn a bounded number of times, then the call fails closed. Smaller all-zero draws are accepted.
- On total failure the output is zeroed. `secureRandom64` never returns 0 on success.
- The last-resort mix combines a per-process salt and a call counter so two calls in one clock tick differ.
- A test seam draws from an explicitly chosen backend.

## Spectate address and client intent

One host address serves both join and spectate. The connector declares its intent in one byte right after the version exchange: join, spectate, spectate release, client root, or status. An unknown value is rejected explicitly, never treated as a join. The constants in `RouteCandidates.h` mirror the enum in `Protocol.h` (which includes that header), and a test asserts the two against each other.

The versioned spectate address is a URI:

```
qoh99://spectate/2?s=<session>&cp=<control-port>
                  &lan=<ip:port>[,<ip:port>...]
                  &pub=<ip:port>&relay=<ip:port>&rr=<room>
                  &kt=<8hex>&rat=<8hex>[#k=<32hex>&ra=<32hex>]
```

- It carries a bounded candidate set (LAN addresses, the observed public mapping, the relay allocation) validated with the same rules as route candidates, so a viewer on the same LAN succeeds even when the public address is wrong or missing. `lan`, `pub` and `relay` appear only when the set has that kind. A LAN-only address is legal.
- `cp` is the host's control port for per-viewer admission; zero or absent means the code omits it.
- The long-lived viewer key and the relay viewer access token live only in the fragment. Everything before `#` is safe to log.
- `formatSpectateUriLoggable` produces exactly the prefix of `formatSpectateUri` up to `#`. They are one function with one flag, so they cannot drift. The loggable form is a complete, re-parseable address without the secret.
- `kt` and `rat` are 32-bit tags: a domain-separated one-way mix of the key and of the relay token. They let two pastes be correlated in a log. They are not shortened credentials. A key whose tag does not match is rejected; a tag without a key is the loggable form; a key without a tag is malformed.
- The relay room is an exact, non-secret alias. It is never derived from an endpoint.
- Maximum length 512 characters. Hex fields have exact widths. The IPv4 text parser is strict: four decimal octets, no leading zeros, no shorthand, no whitespace. Ports are 1 to 65535.
- Parsing writes nothing on failure. `redactSpectateUri` redacts arbitrary pasted text so an error path can echo it.

## Files

| File | Holds |
|---|---|
| [Sockets.h](../src/net/Sockets.h), [Sockets.cpp](../src/net/Sockets.cpp) | socket wrappers, name resolution, clock |
| [ControlLink.h](../src/net/ControlLink.h), [ControlLink.cpp](../src/net/ControlLink.cpp) | control link, listener, dial |
| [Reliable.h](../src/net/Reliable.h), [Reliable.cpp](../src/net/Reliable.cpp) | Go-Back-N channel |
| [RouteCandidates.h](../src/net/RouteCandidates.h) | address classes, candidate sets, intent values, spectate URI |
| [RouteSelection.h](../src/net/RouteSelection.h), [RelayRoute.h](../src/net/RelayRoute.h) | labels, selection, commit policy |
| [RouteRttEstimator.h](../src/net/RouteRttEstimator.h), [RollingWindowStats.h](../src/net/RollingWindowStats.h), [MonotonicTime.h](../src/net/MonotonicTime.h) | route sampling |
| [Autopunch.h](../src/net/Autopunch.h), [AutopunchSession.h](../src/net/AutopunchSession.h), [AutopunchPeerSet.h](../src/net/AutopunchPeerSet.h) | hole punching |
| [PortMapper.h](../src/net/PortMapper.h), [PortMapper.cpp](../src/net/PortMapper.cpp) | NAT-PMP and UPnP |
| [SecureRandom.h](../src/net/SecureRandom.h), [SecureRandom.cpp](../src/net/SecureRandom.cpp) | randomness |
| [net/tests](../src/net/tests) | addressing, autopunch, control link, port mapper tests |

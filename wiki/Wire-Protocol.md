# Wire protocol

The project speaks four separate wire formats. Each has its own magic, so a datagram is classified exactly, never by guess.

| Format | Magic | Version | Used for | Defined in |
|---|---|---|---|---|
| Control | `Q99N` | `kProtocolVersion` 21 | the pre-game handshake between two casters | [Protocol.h](../src/net/Protocol.h) |
| Player link | `QNP5` | `kVersion` 15 | the in-game link between two game processes | [WireProtocol.h](../src/netplay/WireProtocol.h) |
| Relay | `QRL1` | per record family | the relay service | [RelayProtocol.h](../src/net/RelayProtocol.h), see [Relay](Relay.md) |
| Hole punch | none | none | the public punch helper | [Autopunch.h](../src/net/Autopunch.h), see [Networking and NAT](Networking-and-NAT.md) |

The spectator protocol has its own magic and its own credential and can never authenticate to the player protocol. It is documented with the spectator code.

The control and player-link versions move independently. A version bump is used whenever two builds cannot work together, even when the bytes look the same, because the version check is what turns a mixed pair into an immediate clear failure instead of a timeout.

## Control protocol

Fixed-layout plain structs, one whole message per datagram. Both peers run the same build, so there is no field-level serialisation; the version exchange rejects a mismatch with a message that tells the player which side to update.

### Framing

The header is 12 bytes: magic, type, flags, body length, CRC-32 of the body. `packMsg` writes header and body and returns 0 on error; `unpackMsg` validates a raw buffer. A whole message must fit one datagram: `kMaxMsgSize` is 1400 bytes. On the UDP control link the reliable envelope adds 12 + 5 bytes and the link refuses anything over 1200 bytes, so every control message must fit that.

On a stream the same message is framed as `[u16 totalLen][header+body]`.

### Message types

| Value | Name | Notes |
|---|---|---|
| 1 | `MSG_VERSION_CONFIG` | host speaks first |
| 2 | `MSG_INITIAL_CONFIG` | names, code page, role, data port, rounds, runtime artifact identity |
| 3 | `MSG_NETPLAY_CONFIG` | common descriptor plus host-local tuning; carries the session cookies |
| 4 | `MSG_CONFIRM_CONFIG` | client's final values and the selected route |
| 5 | `MSG_ERROR_TEXT` | |
| 6 | `MSG_PING_STATS` | client-to-host keep-alive with the client's live peer-local values |
| 7 | `MSG_SETTINGS_PENDING` | client seed; final values use `MSG_CONFIRM_CONFIG` |
| 8 | `MSG_ROUTE_COMMIT` | host acknowledgement of the exact validated route before launch |
| 9 | `MSG_RUNTIME_READY` | both: suspended process and DLL hooks are ready |
| 10 | `MSG_RUNTIME_START` | both: ready barrier observed, safe to resume |
| 11 | `MSG_ROUTE_CANDIDATES` | bounded candidate advertisement |
| 12 | `MSG_CLIENT_INTENT` | connector declares join, spectate, release, client root or status |
| 13 | `MSG_SPECTATE_INFO` | host: match state, plus credentials when live |
| 14, 15 | `MSG_SPECTATE_TOPOLOGY_INFO`, `..._PROOF` | original topology enrollment pair |
| 16, 17 | `MSG_PING`, `MSG_PONG` | also legal on the control channel during the pre-launch handshake (round trip and liveness) |
| 18 | `MSG_PLAYER_INPUTS` | legacy raw input message |
| 19, 20, 21 | `MSG_SPECTATE_TOPOLOGY_PROOF_V2`, `..._INFO_V2`, `..._CHALLENGE_V2` | released topology enrollment exchange |
| 22 to 25 | `MSG_CLIENT_ROOT_OFFER`, `..._CHALLENGE`, `..._CLAIM`, `..._ENROLLMENT` | client-player data-root enrollment |
| 26 | `MSG_TUNING_PROPOSAL` | client's provisional, route-bound tuning |
| 32, 33, 34 | `MSG_REL_DATA`, `MSG_REL_ACK`, `MSG_KEEPALIVE` | reliable channel envelope |
| 35, 36 | `MSG_LINK_HELLO`, `MSG_LINK_HELLO_ACK` | control-link establishment; raw, because they create the reliable channel |
| 48 to 51 | `MSG_RNG_STATE`, `MSG_MENU_INDEX`, `MSG_SYNC_HASH`, `MSG_CHANGE_CONFIG` | carried inside `MSG_REL_DATA` |

The link-establishment types are declared next to the code that produces them and checked against the enum so a renumbering cannot overlap. They sit above every type the stream handshake uses.

### What the current version carries

Each of these is a reason a peer on an older version is refused:

- After the route is committed, both launchers prepare the game suspended, inject and configure the DLL, wait for its ready signal, and exchange session- and cookie-bound runtime barriers before either resumes.
- Player identity carries its explicit Windows code page, so multibyte name boundaries are the same on peers with different system code pages.
- The bounded `MSG_ROUTE_CANDIDATES` exchange, and the selected route label and id in `ConfirmConfig` and `RouteCommit`. Recommendations come from authenticated selected-route UDP probes, never from the control channel.
- The control channel runs over the control link (see [Networking and NAT](Networking-and-NAT.md)).
- `SpectateInfo` carries the source's bounded spectator UDP candidates, a per-viewer grant and the exact relay room and public admission capability, and a credential-free live-presence snapshot.
- A spectator intent binds one fresh viewer identity, resume cursor and requested route. Restricted admission modes fail closed. A relay room is never derived from an endpoint.
- A spectator-release intent gets an explicit release acknowledgement, so a direct-to-relay fallback can retire the old reservation before asking for a relay grant.
- Every pre-game descriptor carries the complete, path-free `CompatibilityIdentity`. The 64-bit `compatibilityId` remains the coarse bundle marker and cannot stand in for executable, content, state, mod or timing identity. A missing or invalid identity is rejected before anything uses the descriptor.
- `InitialConfig` carries an exact identity for the three package files that must move together (caster, injected module, display wrapper), and the host-authoritative round count.
- The joiner sends a route-bound `TuningProposal` before either player's final confirmation, so both settings screens can open at the same time.
- `TuningProposal` and `RouteCommit` carry each side's `requiredFrames`: the one-way input age at the mean round trip (the physical floor), 0 when there is no evidence. Each side floors its delay and rollback against the worse of the two (see [Rollback and pacing](Rollback-and-Pacing.md)).
- Delay is validated against 15 and rollback against 30.
- `ClientIntent` carries `spectatorDataPort`, the UDP port the viewer's spectator socket is bound to, so the source can look that registration up on the punch helper. It is zero for every non-spectate intent.

### Selected structs

- `PeerTuning`: delay, rollback, max delay, max rollback. Delay is this peer's capture lead, rollback is its prediction permission, and the two max fields are the capability advertisement.
- `NetplayConfig`: the common descriptor and the host's provisional tuning. The host's final tuning travels in `RouteCommit`; the client applies that, not the provisional values.
- `TuningProposal`: sent as soon as route measurement finishes. `ConfirmConfig` later binds the client's final values; its route and authorization ceilings must match the proposal exactly.
- `RouteCandidateWire` and the candidate set: see route candidates on [Networking and NAT](Networking-and-NAT.md). `routeId` is a sender-assigned stable id echoed by probes so replies cannot be replayed across candidates. `observedPublicIpv4BE` is the receiver's address as the sender observed it (0 when unknown); it lets the receiver label a possible NAT hairpin and is not another candidate.
- `RuntimeArtifactIdentityWire`: exact, path-free digests of the package files that take part in a launch but are not simulation content. They are compared only between peers and never stored as a replay condition.
- Runtime barrier messages echo the session and cookie and the complete compatibility tuple, so a stale or cross-room control message cannot authorize a different prepared process.
- `ClientIntent`: a fixed layout. `spectatorCapabilities` bit 0 asks for relay topology and bit 1 for the released enrollment exchange; zero is an ordinary request. Neither bit is a grant, a route or a credential. Reserved bytes must be zero.
- `SpectateInfo`: `sourceRoutes` is validated as a candidate set before it can be probed, and is zeroed in idle responses. `spectatorPort` remains as the public-address fallback and as the port for a same-PC loopback candidate. The public viewer access token is a bearer capability and follows the same no-log rule as the key. The viewer must verify the source stream's compatibility identity before applying a snapshot.
- `LivePresence`: public, read-only state returned by the status intent and inside `SpectateInfo`. It contains no endpoint, cookie, grant or route, so tools may expose it verbatim. Names are canonical UTF-8. Character ids are the native roster ids; `0xFF` means no selection. States: hosting, connected without a confirmed roster, live game, completed game in late-view retention.
- Topology enrollment records (`SpectateTopologyChallengeV2`, `SpectateTopologyProofV2`, `SpectateTopologyInfoV2`): sent only on an authenticated control link after the sidecar has verified the viewer's exact spectator session. The host first issues a fresh per-link challenge; the client echoes it inside a proof MACed with its own admission grant, so an old proof cannot be replayed after a reconnect or from another peer. The response is MACed with the same grant and carries the facts the client needs to reproduce the transcript, an optional all-or-nothing relayed fallback block, and the authority's public key for child-admission attestations. All reserved bytes must be zero. IPv4 values are network order and ports host order.
- Client-root enrollment records: a launch-provisioned token is offered once on the launch control link before `MSG_RUNTIME_START`. It authorizes exactly one later claim on a fresh control link, under a fresh challenge bound into the claim MAC. The token grants no spectator access and names no route. Possession alone cannot promote a root: the topology authority validates the complete claim, and only a later host activation makes the root servable.

### Indexed frames

The legacy input message packs `{index:12, frame:20}` into one word: a state-transition counter in the high 12 bits and the frame within it in the low 20 bits. Each inputs packet re-sends the last 30 frames (`kNumInputs`).

## Player link

Every integer is serialised explicitly in little-endian order. No object layout, packing pragma, socket address or Windows type crosses the wire. There is no decoder for older packet formats.

### Header and validation

The header is 44 bytes: magic, version, type, flags, payload length, session id, the 128-bit session cookie, sequence, CRC-32. A datagram is at most 1200 bytes (`kMaxDatagramSize`).

Decode checks run in this order, and the output is changed only after every check passes:

```
minimum size -> magic -> version -> type / length / flags -> session -> CRC
```

A session mismatch is reported before any CRC work. The session id and both cookie halves are compared before branching. The cookie isolates the session from off-path senders; it is not on-path authentication.

### Message types

| Value | Type | Delivery |
|---|---|---|
| 1, 2 | Hello, HelloAck | resent until established |
| 3, 4 | Ping, Pong | periodic |
| 5 | Inputs | redundant window, cumulative ack |
| 6 | Ready | resent until both sides acknowledge |
| 7, 8 | SyncHash, SyncHashAck | reliable, ordered by tag |
| 9, 10 | Disconnect, DisconnectAck | resent until acknowledged |
| 11, 12 | RouteProbe, RouteProbeAck | handled by the socket pump |
| 13 | SessionEvent | latest stage resent until superseded |
| 14 | RematchChoice | unreliable, latest wins |
| 15 | Palette | resent on a timer while armed, never acknowledged |

How each is driven is on [Player link](Player-Link.md).

### What the current version carries

- The sender's simulation frontier in `Inputs`.
- The authenticated route probe pair.
- The exact-boundary `SessionEvent` channel with host-sequenced stages.
- Self-describing terminal failures: `Disconnect` carries a validated reason text and a stable reason id.
- The complete simulation-content identity in Hello and HelloAck.
- The rematch advertisement and the session-event kinds up to 4: PauseSet, TerminateSession, RematchCommit, RematchDecline, ReturnToCharacterSelect. An unknown kind is rejected on encode and decode.
- The per-packet pressure report.
- The input lateness value at the end of `Inputs`.

A peer on an older version fails at Hello instead of entering a match it cannot keep in step.

### Hello

The payload is 12 bytes (compatibility id, role, player) followed by the full compatibility identity. A payload that stops after the 12-byte prefix is rejected. The executable's PE timestamp is carried as forensic metadata only: a zero or different value stays valid, and the identity comparison ignores it.

### Inputs

- Bit `i` of `validMask` describes frame `newestFrame - i`, and `inputs[i]` is that frame's input. The window is 30 frames. Invalid slots serialise as zero.
- `ackThrough` is the highest contiguous remote frame received.
- `simFrontier` is the sender's next new canonical frame, or `kNoFrame` (`0xFFFFFFFF`) before its first canonical tick. Freshness is judged by the receiver's receive timestamp; no wire timestamp is carried.
- Every present slot must be a canonical fighter mask (`0x0F0F`). Unknown bits are rejected at the wire boundary, never masked.

The pressure report follows `simFrontier` (16 bytes). After it comes `latenessQ8`, a signed 16-bit value: how late the peer's input arrives at the sender, in units of 1/256 frame. The value -32768 (`kNoLateness`) means the sender has no measurement. Any other value is accepted as is. The pressure report:

| Field | Meaning |
|---|---|
| `inputProducedThrough` | how far the sender's local input timeline reaches; leads `simFrontier` during a stall |
| `confirmedFrontier` | highest frame the sender considers hash-confirmed |
| `predictionDepth` | how deep the sender is speculating |
| `correctionDebt` | owed simulation frames, kept small |
| `runState` | the sender's run state as a raw byte |
| `holdGeneration` | hold-episode generation; 0 until the sender has ever held |

Rules for the report:

- Nothing in the canonical simulation path may depend on it. It is one transit old by definition and a peer may send only defaults.
- It tells two failures apart from the receiving side: `inputProducedThrough` advances while our contiguous prefix does not means loss; `inputProducedThrough` not advancing means the peer stopped producing.
- `runState` uses its low 7 bits for the run state ordinal; values above `kMaxRunStateOrdinal` (8) are rejected. The limit mirrors the game layer's enum without including its header. Bit 7 (`0x80`) carries the sender's recent local interruption flag so the peer can arm fast-skip recovery without waiting for packet silence. A sender refuses to encode an out-of-domain run state. No other field of the report can fail a packet whose input records are good.
- There is no presented-frontier field: it belongs to the presentation clock and has no receiver-side use.

### Ready

Ready carries the gameplay and cosmetic seeds, the selector, flags, a bootstrap hash and the four match settings. It is repeated until each side has explicitly acknowledged the other's immutable startup state (`kReadyAcknowledgesPeer`), which prevents a one-sided start when the final Ready is lost. The bootstrap hash is a fingerprint of the exact deterministic frontend barrier; peers must agree on it before either enters the canonical timeline. A Ready with a zero bootstrap proof is refused by the relay's strict pass.

The four match settings are bounded by [MatchConfig.h](../src/netplay/MatchConfig.h). No peer-provided value is written into game memory unless the original executable's own UI or state machine can produce it:

| Field | Legal values |
|---|---|
| timer mode | 0 to 2 |
| COM difficulty | 0 to 4 |
| life multiplier | 0 only |
| rounds to win minus one | 0 to 2 |

### SyncHash

A hash describes the corrected, confirmed pre-frame gameplay state for its tag (layout generation, epoch, frame). `gameplayHash` is the authoritative comparison; the RNG and HP fields are diagnostics.

The reserved frame `kLayoutFingerprintFrame` (`0xFFFFFFFE`) marks the post-load layout and content fingerprint. Serial ordering places frame 0 immediately after it, and `kNoFrame` stays invalid on the wire. In a fingerprint the diagnostic fields carry the digest's components (audio manifest, post-load state, phase), so a mismatch can say which part of two installs differs. A fingerprint requires a non-zero digest, so a confirmed gameplay hash cannot be mistaken for one.

### Disconnect

`Disconnect` carries an error code (PeerRequested, ProtocolViolation, TransportFailure, Timeout, InternalFailure, ConfirmedDesync, InvalidConfiguration), a detail value, a reason id and a reason text of at most 128 bytes. The text is sanitised to printable ASCII (other bytes become `?`), and the reason id is a hash of the exact transmitted text. A payload whose id and text disagree is rejected before it can reach a title or log parser.

### SessionEvent

One message type carries every stage of the committed session-event ladder:

| Stage | Direction | Meaning |
|---|---|---|
| Request | non-host to host | start a kind and value |
| Quiesce | host to peer | freeze and report |
| Report | either to host | frozen scheduler facts |
| Prepare | host to peer | chosen boundary |
| AtBoundary | either to host | exactly-before-boundary reached |
| Commit | host to peer | apply exactly once |
| CommitAck | peer to host | applied |
| Abort | host to peer | recoverable, before Prepare only |

The payload carries the event id (never zero), kind, stage, flags (bit 0 delay pending, bit 1 correction pending), a value (desired paused state or terminal reason), the boundary frame, and report fields that are zero outside the Report stage. Reserved flags and bytes must be zero.

### RematchChoice

`(epoch, promptFrame)` names one prompt, so an advertisement from an earlier prompt can never satisfy the next one. Fields: epoch, prompt frame, side (0 or 1), choice (0 undecided, 1 rematch, 2 leave), ready (0 or 1), and a reserved byte that must be zero. The codec and the link core support this message, but the game driver does not send it. See [Rematch](Rematch.md).

### Palette

One player's chosen palette as four variants of sixteen BGRX entries, 256 bytes, with the sender's epoch, slot (0 or 1), colour slot (0 to 3) and a presence flag. It is presentation only: it never reaches the simulation, is not part of any hash, and cannot desync a match.

- The whole table is sent, not a file name. Peers do not share a palette folder, and sending colours makes both screens agree by construction.
- Entry 0 of every variant is the game's transparent key and must be black; a table that disagrees is refused at decode so it is never stored. The wrapper checks again before applying.

### Route probes

`RouteProbe`: sequence (unique, nonzero), generation (nonzero), an opaque monotonic stamp that only the sender interprets, a route id, and the sender's role. `RouteProbeAck` echoes sequence, generation and stamp, reports the responder's own role, and adds `dwellMicros`, the time from probe receive to reply send on the responder's clock. Zero sequence or generation, an invalid role and non-zero padding never encode or decode. See route sampling on [Networking and NAT](Networking-and-NAT.md).

### Rejection wording

Each compatibility mismatch has player wording that says which of two unrelated things is wrong: the netplay build or the game installation. A test pins the wording to the enum so a new mismatch cannot be added with only the engineering name.

## Bounds in one place

| Bound | Value |
|---|---|
| control message, whole | 1400 bytes |
| control datagram on the UDP link | 1200 bytes |
| player-link datagram | 1200 bytes |
| input redundancy window | 30 frames |
| route candidates | 4 private + 1 public + 1 relay |
| terminal reason text | 128 bytes |
| palette table | 256 bytes |
| session-event kinds | 0 to 4 |
| run state byte | 0 to 8 |
| delay / rollback | 0 to 15 / 0 to 30 |
| spectate URI | 512 characters |
| hole-punch packet | 8 bytes |

Wire kind and size bounds for the relay are on [Relay](Relay.md). When a kind domain grows, the relay's strict player pass must learn the new shape as well, or a relayed session drops those datagrams as invalid.

## Files

| File | Holds |
|---|---|
| [Protocol.h](../src/net/Protocol.h) | control protocol structs, message types, framing, CRC |
| [WireProtocol.h](../src/netplay/WireProtocol.h), [WireProtocol.cpp](../src/netplay/WireProtocol.cpp) | player-link codec |
| [MatchConfig.h](../src/netplay/MatchConfig.h) | match-setting bounds |
| [test_wire.cpp](../src/netplay/tests/test_wire.cpp) | player-link codec tests |

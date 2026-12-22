# Spectator topology

The resilient topology lets spectators form a bounded relay tree instead of every viewer hanging off the host. The host caster owns a topology authority. A viewer that wants to take part enrolls with it, gets a node identity and a credential, opens a second UDP socket for topology control, and is then attached to a parent by a signed lease.

The topology is optional and layered on top of ordinary spectating. An ordinary viewer never receives a node id or a topology credential, and every topology failure leaves ordinary spectating running. See [Spectating](Spectating.md) for the viewer and source, [Spectator protocol](Spectator-Protocol.md) for the stream wire format, and [Spectator sidecar](Spectator-Sidecar.md) for the process that owns the authority.

## Terms

- E0: ordinary spectating. One source, direct viewers, the ordinary viewer grant. The topology never changes E0 behaviour.
- QSP: the spectator stream protocol and its UDP socket. It is the data plane. It carries records and set events.
- QSR: the topology control protocol. It runs on its own UDP socket, bound to port 0, never on the QSP socket.
- QTA: the authenticated outer envelope around every QSR datagram. Magic "QTA1", envelope version 1, a 16-byte MAC, a 32-byte credential that never goes on the wire.
- Authority: the session-scoped owner on the host caster that enrolls nodes, signs leases and assignments, and decides every attachment.
- Generic root runtime: the root-side QSR state machine and verified cache owned by the sidecar. It redeems root leases and owns root-to-leaf attachments.
- Node id: a stable topology identity. It survives endpoint rebinding. It is never recycled within one authority.
- Authority generation: a random value created with the authority. A topology identity is the authority generation plus the node id. A new session gives independent identities, never a resume of an old credential.
- Enrollment: the authority's record for one viewer that asked to join the topology.
- ParentLease: a short-lived signed offer that lets one child attach to one parent.
- S1, S2, S3: tree levels below the host. S1 is a child of the root, S2 a child of S1, S3 a child of S2.
- Relay (topology relay): a spectator node that serves children from its own verified cache.
- Traffic relay: the external relay service that forwards datagrams for peers that cannot reach each other. A route through it is a virtual endpoint, not an address.
- Client-player root: the remote player's client acting as a second data root for the same stream.
- Verified cursor / frontier: the exact position in the stream chain, as next record, next event and rolling digest together.

## The two sockets

QSP and QSR are different sockets with different endpoints. This rule is enforced everywhere:

- A proved QSP endpoint is not proof of a QSR endpoint. The QSR port is unknown until the node sends an authenticated envelope from it.
- The authority never sends QSR traffic to a QSP endpoint, and never falls back to QSP when a QSR route is missing.
- A node's data route in every advertisement and lease is its QSP endpoint. The QSR source is never laundered into the data route.
- Route provenance is not transitive between the two. A punched QSP route does not make the QSR route punched, and the reverse.
- QSP ingress recognises the QTA magic with a short-buffer check and consumes it, so a topology envelope sent to the wrong socket never reaches QSP decoding.

The authority's own QSR socket is bound to port 0. The local binding reports the wildcard address, so the binding record keeps the local fact and the advertised route as two separate values. The advertised QSR route reuses the root's advertised address with the bound port, and is marked unproved: a QSP proof does not prove a second UDP port. The authority cannot activate until the advertised route is a real route.

All QSP, QSR and relay-data endpoints live in one namespace. A new or rebound QSP route must not equal either root endpoint or any endpoint of another live enrollment. When a record revalidates its own QSP endpoint it is exempt only for that endpoint: its old QSR and relay-data sockets are still live until a rebind clears them and still block aliasing.

## Authority lifetime

The authority is created per host control session by the sidecar. Initialising it generates a fresh root node id, an authority generation, a lease key, topology-domain key material and an ECDSA signing key. If the random source is degraded, initialisation fails and the topology stays off; it never runs with weaker keys.

The authority holds these immutable facts: session identity, compatibility identity, stream root, GameStart fingerprint, authority generation, root node id, root QSP and QSR bindings, source generation, limits and the assignment signing public key. The stream root is filled only after the sidecar accepts the stream descriptor, so the authority never guesses a root before the game publishes it. The stream root is the canonical GameStart fingerprint; both values are kept so an alternate source must prove both.

The authority expires six hours after creation. Enrollments, leases and stages expire on their own shorter clocks.

Revoking the authority wipes every credential and fact. Nothing can be sent after that, so the QSR owner queues and flushes its stop-time retirements before it calls revoke. After revoke only one non-secret fact remains: that the authority was revoked, as opposed to never initialised.

Keys and what they are for:

- Lease key: signs ParentLease HMACs. It is handed to the generic root runtime in-process only. It is never serialised, logged or exposed to a child.
- Per-enrollment QTA credential (32 bytes): authenticates one node's envelopes in both directions. It proves the sender holds the credential, not that the host sent it.
- Assignment signing key (ECDSA P-256): host-only. It signs everything that must be provably host-originated: relay-child assignments, paired activations, final commits, client-root activations. Its public key travels in the authenticated enrollment transcript so an enrolled node can verify these without holding any private material.

## Enrollment

A viewer enrolls over the authenticated host control channel, after its ordinary QSP bootstrap. The sidecar supplies a viewer proof built from its own source record: the proved, streaming QSP endpoint, the route generation, the binding generation, the source generation from the signed viewer grant, and the acknowledged cursor. The source generation is named separately so a replayed proof cannot cross into a later source or discovery generation.

The enrollment gives the viewer:

- a node id and the authority generation
- the 32-byte QTA credential
- the root's QSR route
- the immutable facts needed to verify later messages, including the assignment signing public key
- the frozen cursor (see below)
- for a relayed viewer only, a relayed-QSR offer

The enrollment is returned only over the authenticated control channel. It is never printed, and never placed in a viewer grant, a spectate address or a route descriptor.

Rules:

- A viewer proof must be for a streaming QSP binding. Enrollment alone does not authorise a root offer.
- A repeated proof for the exact live QSP binding returns the same node id and credential. Control retransmission is normal, and a dropped response must not become a denial. Any change of generation or endpoint fails until the explicit rebind runs.
- A stale generation or a different viewer can neither replace nor inherit an existing enrollment.
- The number of live enrollments plus retired node ids is bounded by the topology node limit (default 64). A peer that churns identities fails closed instead of growing the bookkeeping.
- An enrollment expires after the standby lease time (default 15 s). A viewer rebind or a binding refresh from the sidecar restarts that time.

### The frozen transcript

Every QTA envelope MAC covers a transcript fixed at enrollment: the session, compatibility identity, stream root, authority generation, node id, the proved QSP endpoint and its generations, the topology node limit, the resulting depth, and the cursor the host acknowledged at enrollment. The cursor is not replaced by later archive progress. A child can therefore verify a delayed offer or receipt from the facts it received at enrollment.

Two cursors exist on purpose:

- the frozen cursor in the outer QTA transcript
- the live archive frontier inside the inner ParentLease, checked by the root cache when it signs

The root cache proves that its retention still covers the frozen boundary before signing. A lease range keeps the older frozen boundary while its latest record matches the live offer.

The host must seed the cache genesis digest before admitting any topology viewer. An enrollment frozen without a chain digest cannot be repaired by publishing a cursor later.

## Envelope handling

The envelope carries the authority generation, node id, sequence, MAC and one complete QSR control datagram.

Inbound order of checks:

1. Authenticate the outer MAC against the enrollment's credential and transcript. An unauthenticated datagram never reserves, collides with or updates any endpoint.
2. Check that provenance and physical ingress agree (see relayed topology control).
3. Decode and authorise the complete inner message. A valid MAC around a malformed or unauthorised inner message does not claim the QSR source slot and does not consume a sequence.
4. Bind the QSR source on the first valid node advertisement. Every later envelope must come from exactly that source.
5. Check the sequence is strictly newer, then commit it.

A rejected packet leaves the first-binding slot and the sequence untouched, so the real socket can still use the same sequence.

Results are: accepted, not ready, malformed, unknown node, authority mismatch, expired, endpoint mismatch, replay, authentication rejected, binding rejected.

A port-0 client cannot know the address and port the host observes. On the first node advertisement the authority replaces only the claimed control route with the authenticated source. Node, stream, capability, generation and leaf-shape fields are all still checked exactly. A client-supplied endpoint cannot redirect a root offer.

Ordinary QSR control is pinned to the control socket. A packet from the node's downstream data socket cannot act as a registration, redemption or root-control message, even with a valid MAC. The one exception is the relay data binding request, which is meant to arrive from the new data socket.

Outbound sequences never wrap. When the largest value has been issued the counter becomes a terminal zero and the stream stops; a new authority generation is needed to resume. If encoding fails, nothing was emitted and the sequence is handed back. Once an envelope is encoded the sequence stays reserved even if the UDP send fails.

Inner QSR layouts are version-gated. A frame from a control version that predates a message layout is rejected before its payload is interpreted, not decoded optimistically.

## Attaching a leaf to the root

1. The enrolled node sends a QTA-wrapped node advertisement from its QSR socket. Its data route is its QSP endpoint. The control route is a placeholder that the host normalises.
2. The authority binds the QSR source and builds the advertisement it expects. The node is advertised as relay-capable and as an explicit topology leaf, with child capacity zero. Zero capacity alone means "policy default" in the model, so the leaf capability bit is what makes it fail closed as a parent.
3. If a staged activation exists for this node, it is consumed instead (see paired activation). Otherwise the authority reserves a root offer. Only generic-root attachments count against root capacity. One child cannot hold two outstanding offers, and a second child cannot get an offer the root has no room for.
4. The root runtime signs a ParentLease with the lease key and sends it to the bound QSR route. The lease expiry is capped by the standby lease time and the enrollment.
5. The node redeems the lease. The root runtime attaches it and the authority records the exact HMAC-covered binding, depth and ancestry privately.
6. The authority sends a QTA-authenticated ParentCommit receipt.

Failure handling:

- If the first lease is lost, a fresh monotonic retry of the same node advertisement resends the exact retained lease. No second nonce is minted and the retry is not rebound to a newer cache frontier.
- If the receipt is lost, a fresh retransmission of the same redeemed lease gets the same ParentCommit again. It never reattaches the node.
- If the authority's own transition disagrees after the root accepted the lease, the child is detached again. An inconsistent child never stays registered.
- If the receipt cannot be sent, both owners are rolled back. The one-time nonce stays spent, so the node needs a fresh offer.

## Liveness and revocation

The authority sends each attached child a typed authority-state message on the QTA lane. Liveness goes out once per second with a five-second window, bounded by the child's remaining time. No extra heartbeats are sent inside the interval. A revocation can also be sent to an enrolled child that is still retrying its first attachment.

State messages are best effort. A failed send is not queued; the child's own bounded liveness deadline covers a crash or packet loss. Targeted revocations must be sent before anything wipes the credential.

## Expiry

Expiry runs from the sidecar worker's service tick. In order, it drops expired activation stages, cancels expired paired activations, retires expired client-root activations and roots, and then sweeps enrollments.

- A stage has emitted nothing yet, so it is simply dropped.
- An expired paired activation queues an exact cancellation to both recipients, removes any final commit still waiting to be sent, and clears the authority-owned edge. If the bounded queue is full, the reservation stays in place and the next tick retries.
- An expired child lease held by a relay is retired over that relay's exact QSR route before the host releases the capacity. The retirement is queued before the record is cleared, because it needs the record's live transcript.
- A client-root descriptor is dropped as soon as its enrollment expires, even if the enrollment itself must wait another tick for a queued retirement.
- The tick returns every expired node that was attached to the generic root, so the sidecar can detach it there and release root capacity. A control-path call never erases an attached record by itself; expired attached records stay present but unusable until the tick handles them.
- The tick reports when the authority itself has expired and been revoked.

## Viewer lifecycle and attachment ownership

Two owners hold attachments:

- Root: the generic root runtime redeemed a lease and owns a root-to-leaf edge.
- Relay activation: the authority owns a committed S1-to-S2 edge. The generic root never attached this node and must never be asked to detach it.

Every operation that changes or removes a viewer binding returns which owner released an attachment. The sidecar detaches from the generic root only when the result says the root owned it.

Rebind: an accepted QSP migration proves a replacement endpoint but the source goes back to waiting for its init acknowledgement. The node id is kept. The QSR binding, relay-data binding, readiness and client-root descriptor are cleared, and QSR admission stays closed until the new QSP generation finishes its bootstrap. A replacement is valid only when both the route generation and the binding generation advance. An envelope MACed before the rebind finalised is not admitted afterwards.

Detach: removes the enrollment and retires the node id.

Both rebind and detach first drop any pre-QSR stage, cancel any paired activation and retire downstream assignments.

## Relay capability

A leaf becomes a relay in three explicit steps. None of them promotes anything automatically.

### Relay data binding

After its root attachment the node opens a downstream QSP listener and sends a relay data binding request from that new socket. The authority:

- authenticates the envelope before looking at the source
- requires a direct source that is distinct from every QSP, QSR and relay-data endpoint of every enrollment
- rechecks the complete attached lease and the request nonce
- stores the endpoint only from the packet's actual UDP source, never from a self-reported field
- answers with a binding acknowledgement on the previously bound QSR route, never on the new data socket

An exact retransmission with a newer outer sequence is idempotent. A later nonce, a different endpoint or a stale attachment never replaces an admitted data route. An enrolled but unattached viewer cannot bind a data route. A node that enrolled through the traffic relay owns no routable downstream socket, so the request is refused for it.

A new data route withdraws any client-root descriptor for the node. The route's generation is the enrollment binding generation carried in the attached lease.

For a just-committed S2, the first data binding establishes its relay capability without retiring its own upstream S1-to-S2 attachment.

A binding acknowledgement proves only the socket route. It does not publish a ready relay or reserve capacity.

### Relay ready

The node then sends a readiness assertion naming its cache range and cursor. The authority accepts it only when every route, lease and nonce fact matches the acknowledgement it already holds, and the cursor is exactly the current host frontier. Readiness is private authority state. It is not an advertisement and does not create capacity, publish a traffic relay or issue an offer.

When the host frontier advances, every readiness assertion is cleared. The relay must assert again for the new frontier before it can be assigned a child.

### Relay child assignment

The QSR owner explicitly asks the authority to assign one enrolled leaf to one ready relay. The authority checks that:

- the relay's readiness is current for the present frontier
- the child's frozen enrollment frontier is exactly the relay's host-observed frontier
- the relay's attachment lease has not expired
- the relay has capacity left (default 8 children per relay) and depth allows it (default maximum depth 3)

The signed child lease records the relay's remaining capacity at that moment: the relay limit minus the host's reservations, including assignments whose child has not yet said hello. Two assignments carry 2 then 1 remaining when the limit is 2, and a third is rejected; a client-reported child count is never trusted.

The assignment is signed with the host ECDSA key and sent to the relay's QSR route. The capacity is reserved before the packet is sent. If the send fails, the reservation stays until expiry; there is no retry queue and no second signing path. Issuing only reserves relay capacity. It does not attach the child.

### Retiring a relay child

When a downstream child detaches, expires or rebinds, or when the relay itself changes, the authority queues a typed retirement for the relay. The queue entry snapshots the relay's QTA transcript and credential at that moment. The QSR owner drains the queue in order, only to the exact route recorded with the entry, and removes an entry only after the UDP send succeeds.

- If the relay rebinds before the next tick, the retirement still goes to the old authenticated route. It is never sent through QSP or the replacement route.
- If the recipient is gone, there is no safe route; the reservation is released without a packet.
- The queue is bounded by the topology node limit. When it is full, the transition retries on the next tick instead of dropping the retirement.
- At shutdown, every downstream assignment is queued for retirement while the socket and credentials still exist.

## Paired activation

Paired activation attaches a child under a relay through a two-phase transaction that both sides must receipt. It creates the authority-owned S1-to-S2 edge.

1. Stage (optional). A coordinator may select a ready relay and an enrolled child before the child has opened its QSR socket. The stage pins the live relay and child bindings. It expires at the earliest of the standby lease time, both enrollments, the relay's attachment lease and the authority. While a stage exists the child cannot get a generic root offer. The same request with the same facts is idempotent. A stale stage is removed, never retargeted.
2. Consume. At the child's first authenticated registration the stage is consumed once. The result is none, ready or cancelled. For ready and cancelled the QSR owner must not fall through to a root offer in that turn. If dispatch then fails, the topology lane stays closed for that node and ordinary spectating continues.
3. Issue. The authority creates one host-signed activation naming the exact current verified boundary, the lease, both routes, a nonce and a deadline. The same transaction is sent to the relay and to the child, each wrapped in its own QTA credential. Capacity and loop-freedom are fixed at issuance, and the reservation counts against the relay's capacity.
4. Receipts. Each side acknowledges the exact transaction on its own QTA lane. A child cannot acknowledge the relay's half. A receipt has no route wildcard. One receipt proves one endpoint's observation only. A repeated receipt with a fresh sequence is idempotent.
5. Final commit. After both receipts, the authority creates one host-signed final commit that repeats the complete signed activation. It is built once and reused byte for byte for retries, and does not depend on either recipient's credential. It is queued to the same two exact routes.
6. Adjacency. When the local UDP send of the final commit has succeeded for both recipients, the authority records the S1-to-S2 edge. The send flags are not delivery proof: the protocol has no final-commit receipt.

Rules and failure handling:

- A retry while a reservation is live can only resend the same transaction. No new nonce, cursor, route or deadline is minted. A stale reservation is discarded before a new one is issued.
- A duplicate issue request for an already committed edge does not tear it down or start a second transaction.
- A partial UDP failure leaves the reservation unchanged for an explicit retry.
- If the queue is full when the second receipt arrives, the receipt flag stays set and the envelope is rejected, so a fresh receipt retry resumes the same transaction. It never weakens to a one-sided commit.
- If a recipient's exact route was replaced, the final commit is not sent. The lifecycle operation removes the reservation and emits a retirement instead.
- A rebind, detach or expiry of either participant removes any queued final commit first, then queues a cancellation to both old recipients using their retained transcripts. The edge is cleared immediately even if the cancellation must wait for queue space. A retained transcript may wrap only the exact queued tuple.
- A cancellation repeats the complete transaction tuple, so an old cancellation cannot clear a later activation that shares an endpoint or node id.
- A delayed send completion after expiry does not create an attachment.
- S2 cannot be a parent for S3 because it holds an activation or because receipts exist. Its edge is absent until both final commits were sent. After that it still needs its own data binding and readiness before it can serve S3 under its committed child lease.
- When S2 rebinds or detaches, only the authority-owned edge is released. S1's root-owned attachment and lease stay with the generic root runtime.

## Client-player root

The remote player's client can act as a second data root. This is a separate record family from viewer enrollments. A client-player root has no viewer id, no ordinary viewer grant and no generic-root attachment.

### Claim and enrollment

The claim travels on the rendezvous control lane. A one-shot token provisioned at launch keys a 16-byte tag over a domain label, the direction and the packed body. Claim and response use separate MAC domains, so a captured response tag cannot satisfy a claim check or the reverse. The tag is computed with a domain-separated subkey first and then the body MAC. The token authorises exactly one claim submission.

The claim codec checks wire shape only: schema, role (it must match the launch offer exactly), session identity, route kinds, non-zero authenticated fields, that the game runtime has actually applied the private publisher configuration, that the collector QSP socket and the client-root QSR socket are distinct, and that the frozen resume cursor lies inside the advertised cache range. Record and event zero are valid at a stream origin; the digest is the mandatory chain witness.

The authority accepts only a typed claim delivered after the host control endpoint has authenticated the negotiated remote player. It does not accept raw player cookies, old player-link material or a viewer proof in its place. The claim carries only the public session id and epoch. The external verifier owns credential and challenge validation; the authority owns exact topology binding, expiry, host signatures and replay protection.

A granted enrollment returns a host-signed non-secret grant, a separate QTA credential, and the authority transcript facts the remote root needs to reproduce the envelope MAC and reach the authority's QSR socket. The serializer refuses an enrollment with incomplete transcript facts or without QSR reachability, and refuses oversized blobs instead of truncating them. The client-side decode checks schema, the echoed nonce and grant bounds.

A repeated enrollment request is idempotent; it does not mint another root or credential. An explicit new verified claim is the only way a root replaces a stale prefix, and any selected target is retired first.

### Envelope domain

Client-root envelopes use a credential-domain MAC that is separate from viewer enrollment envelopes, so a spectator credential cannot assert or promote a client root, and the spectator namespace cannot consume a client-root node. The MAC transcript leaves out the session cookie on purpose: no player secret is copied into topology state. Both ends build the MAC input with one shared serializer over the same facts: session, compatibility identity, stream root, GameStart fingerprint, authority generation, root node id, root QSP and QSR bindings, source generation and the assignment signing public key. Client-side verification uses a caller-held exclusive sequence floor for replay protection.

The node id space is shared with viewer enrollments. An accepted assertion is answered with the non-secret grant echo on the same lane. Every failure is silent.

### Assertion and descriptor

An enrolled root asserts its immutable prefix over QTA. The authority compares the complete prefix with its live facts. The comparison is stricter than ordinary compatibility: the full wire identity must match, including provenance fields that compatibility negotiation ignores, such as the executable timestamp and reserved bits. The cursor must be exactly the current one, not merely inside a range.

An accepted assertion creates at most one client-root descriptor per node. The descriptor is a registry entry only. It is not a root election, an endpoint capability or a parent switch.

- A retransmitted assertion is idempotent only when every field is byte-identical. A changed capacity, cursor or route is not an in-place update.
- An endpoint cannot assert a client root before it has proved the current relay-ready prefix.
- Lookup is time-aware: an expired descriptor is not returned even if the sweep has not run.
- A host frontier advance withdraws every descriptor and every client-player-root prefix. Any selected target is cancelled and a new verified claim is required.
- A rebind of the QSP route, a new data route, or a revocation withdraws the descriptor.

### Target activation

The host explicitly selects one current target viewer for an asserted client root. Nothing selects a viewer, opens a source or promotes the root automatically. The signed activation goes to the target on its enrollment QTA and is mirrored to the client root on the credential-domain envelope. The target receipts it; the authority then queues a final commit to the target and mirrors it to the root, and acknowledges the queued entry only after both sends succeed. The serving side must see the final commit before it admits the viewer.

Retries reuse the exact transaction. A lost final commit is answered by resending the same commit on a repeated receipt. A target rebind retires exactly the old route; it does not promote a new root or retarget the activation. If the target has disappeared, local state is retired and nothing is sent elsewhere. Retirements are also mirrored to the root, best effort, so a served subtree withdraws quickly. Activations expire like paired activations and cannot be replayed after expiry.

## Relayed topology control

A viewer that reaches the source only through the traffic relay has no routable QSP address. Its QSP ingress is a relay-owned virtual endpoint. That is a proved ingress for admission, but nothing may dial it.

- Relay provenance, the virtual QSP marker and the signed relayed-QSR offer are one fact set. An enrollment response must carry all of them or none; a mixed response is refused before it is signed.
- Routes built from a relay ingress are marked as traffic-relay routes in every advertisement and lease, so no consumer dials them.
- A relay-provenance enrollment speaks only through the authority's relay lane. A direct or punched enrollment can never arrive as a relayed frame. A relay claim is never normalised into a direct route, and a relay-provenance record must claim exactly its relayed shape.
- A raw datagram that claims the relay-virtual address as its source is dropped.

### The authority's relay lane

The authority may enroll a topology lane on the traffic relay. It proves host ownership with the room capability from its player welcome, over a dedicated TCP connection that it keeps open. That connection is the lane's liveness signal. The relay issues one 32-byte grant key per topology generation to the authority only. The key stays inside the QSR owner and is wiped on close.

The lane is optional. A refused or incomplete configuration disables only relayed QSR; direct QSR is unaffected. Configuration never blocks: the first service turn starts a non-blocking connect.

Lane timing:

- connect deadline 4 s, welcome deadline 4 s
- backoff from 500 ms up to 8 s
- at most 10 attempts per outage; the counter resets when the lane comes up
- room, capability and protocol rejections are terminal for the session
- any record injected on the accepted TCP connection is a protocol failure: the connection is a lease, not a command stream
- the authority refreshes its UDP registration every 20 s for the whole lane lifetime, so the relay re-learns the endpoint after loss or migration

If the lane's lease dies, every relayed node is detached on the relay side. The authority re-enrolls with backoff and nodes redeem fresh grants against the new generation. A named node detach removes only relay reachability; the enrollment's own deadline governs the record. On close, the lane detach is sent while the QSR socket is still open.

Each relayed node gets a synthesised ingress port, allocated once at enrollment and stable for the enrollment. The ports start at 0x8000 so they cannot collide with the QSP lane's virtual ports, which count up from 1 on the same virtual address. After 32767 allocations in one session the allocator stops; it never reuses a live port. Relayed datagrams are presented to the normal pipeline as coming from that endpoint. The endpoint is a routing key only; the QTA MAC still authenticates the node end to end.

Outbound to a relayed node, the envelope rides in an authority frame that names the destination node, and the datagram goes to the relay. Without a live lane the send fails; the virtual address is never dialled. Relayed ingress adds one 24-byte frame header ahead of the largest bare envelope.

### Topology grants

For each relay-ingress enrollment the authority mints a single-node admission grant and packages it with the relay endpoint and room as the relayed-QSR offer. The grant binds one node id to one session, one lane generation and an expiry. It is valid for 120 s: the client redeems it right after accepting the enrollment, and a longer life only widens the replay ledger the relay keeps.

- The MAC is HMAC-SHA256 truncated to 128 bits over a 44-byte little-endian body: domain magic "QTG1", version, reserved bytes and the five bound fields. The domain tag keeps a topology grant from verifying as a spectator grant.
- Verification compares the MAC in constant time and checks bindings only afterwards, so an unauthenticated caller learns nothing about which field was wrong.
- The relay enforces single use; it owns the admission ledger.
- A grant is a bearer token. It is never logged and never emitted for a direct or punched enrollment.
- The grant's generation is the relay's lane generation, the counter the relay checks at redemption. It is independent of the authority generation in the enrollment response.

The offer block in the signed enrollment response is either all zero (no offer) or complete. A partial block is rejected. The grant must name the response's node id and session id, and the relay endpoint must not equal the host's own QSR endpoint. The offer is stamped after every fact it must agree with and before signing; if stamping fails the whole response is invalid. The registration token is the relay's answer to the node's own admission, so it is not part of the signed offer.

### Frame adapters

The relay never forwards a bare QTA envelope. Each one is wrapped in a topology frame header.

Node side:

- Direct mode is a byte-identical copy.
- Relay mode accepts only a complete envelope of the expected public shape and emits a node frame.
- Inbound, the socket owner pins the relay endpoint first. A bare envelope from the relay is rejected. An authority frame is unwrapped and checked against the node id and generation. Ready and detach frames are consumed without returning bytes. Hello, welcome and register records, and any malformed or foreign frame, are consumed and never reach the QTA decoder.
- Registration retries every 500 ms for 8 attempts, then every 2 s with no ceiling, so a long loss burst cannot strand a node with a live lease. A forced attempt bypasses only the cadence.

Authority side:

- There is no single peer node. Each outbound frame names its destination, and readiness is tracked per node by the owner.
- Disabled mode is not a pass-through; the direct send path never uses the adapter.
- Inbound node frames are unwrapped. A detach with node id zero retires the whole lane; a non-zero id retires one node.

The adapters validate only the outer frame and the envelope's public shape (bounds and magic). The MAC is checked end to end by the topology runtime. Token comparisons do not short-circuit and tokens are never logged.

## Released V2 topology control

The V2 exchange on the host control channel carries the viewer's topology proof and the enrollment response. The codec is shared between the caster and the tests.

- The proof names only client-asserted facts that must match the live QSP binding before an enrollment uses a slot. The sidecar fills cursor and streaming state from its own record. The proof is authenticated by possession of the exact viewer grant, which is decoded from it.
- The response carries the host's exact direct QSR candidate. The client proves that endpoint only through the QTA exchange.
- Route names in a proof are a claim shape. The sidecar's enrollment step proves a relayed claim against the live relay lease, and a direct or punched claim against the live QSP binding.
- Temporary canonical control material is cleared before its buffer is released.

## Host signatures

The signer wraps a process-local ECDSA P-256 key held by the operating system's crypto provider. Private key bytes are never exported. The signer cannot be copied or moved and clears its key on reset and destruction.

- The public blob is 72 bytes: an 8-byte header plus 32-byte X and Y. Signatures are 64 bytes (r then s). Inputs are 1 to 4096 bytes and are hashed with SHA-256.
- Generating a key succeeds only when a complete replacement exists. A failed rotation leaves the signer empty, so stale material is never used. A failed sign zeroes the output.
- A verifier is built from the public blob alone and has no signing operation. A malformed blob leaves it empty. An all-zero coordinate pair is rejected explicitly before the provider is asked. Verification takes raw lengths so malformed frames are rejected before any crypto work.

The primitive proves only possession of the key for the given bytes. Domain separation, replay protection, expiry and policy checks belong to the caller.

## The QSR owner

One object owns the dedicated QSR socket. The sidecar worker services it; there is no topology thread, so cache, topology and QSP state change on one thread.

- Each service turn processes at most 32 datagrams, and each flush sends at most 32 items. A flush that hits the budget reports progress and continues next tick.
- A fatal socket failure makes the sidecar revoke the authority, the root runtime and the QSR socket. Ordinary spectating continues. A failed bind leaves no socket or binding behind and does not mean QSP hosting failed.
- Retirement, cancellation and final-commit flushes are independent of inbound processing. An item that fails to encode or send stays queued for the next tick; that is not a socket failure.
- Node identifiers are never written to production diagnostics.

## Distribution model

The distribution model is the transport-neutral policy core under the authority and the node runtimes. It has no network parser. A runtime must authenticate transport first and then feed it verified envelopes and proofs.

### Stream identity

One distributed stream has an immutable identity: the shared compatibility identity plus the topology-local session, epoch and stream root. The compatibility identity is the only authority for build and content identity; the model does not derive a second content root. The capability bits are a local model revision. No peer is admitted because it advertises them.

### Limits

Limits are policy, not protocol. Defaults:

| Limit | Default |
| --- | --- |
| topology nodes | 64 |
| active depth | 3 |
| children per root | 32 |
| children per relay | 8 |
| pending children | 8 |
| standby parents | 3 |
| concurrent route races | 3 |
| route race time | 3000 ms |
| route race record budget | 192 |
| continuity overlap | 128 records |
| retransmission margin | 128 records |
| bootstrap margin | 256 records |
| cached records | 704 |
| cached events | 256 |
| cached bytes | 128 KiB |
| checkpoints | 4 |
| checkpoint bytes | 16 KiB |
| standby lease | 15000 ms |
| recovery budget | 6000 ms |

The default record cache is the sum of the race, overlap, retransmission and bootstrap allowances. A policy may make the cache larger but not smaller than that runway. A policy is valid only if the record and event maxima fit in the byte budget together. Checkpoint payloads use whatever part of the same budget is free and are not reserved in advance.

### Verified cache

The cache holds only confirmed records. There is no interface for speculative input, and every read is limited to the verified range.

- The range is half-open: first cursor to next cursor. The next cursor is the only value reported as the latest verified frontier.
- Set events have their own index, separate from record cursors. A resume point names both, because several events can sit on one record boundary and advance the digest before the next record. The normal resume cursor at a record boundary already includes every event on that boundary.
- An envelope is admitted only after the upstream parser marked it complete, authenticated and non-speculative. The cache repeats the boundary and digest checks itself.
- Events are folded before the record at the same boundary. An event that would change a sealed position is rejected.
- Because an event arrives before its record, a full event or byte budget is handled when the event arrives: the oldest complete record boundaries are retired first. The following record restores the normal record count. If the record never comes, the cache is smaller but still verified and bounded.
- Eviction never blocks. A child that falls behind retention is marked for controlled resync. It cannot pin memory or delay another child.
- Checkpoints are opaque bytes that the upstream verifier marked complete and intact. Only the oldest checkpoint generations are evicted; a checkpoint never consumes the record runway.
- A forwarding batch stops before the next set event, so a caller cannot forward a record without the event its chain position depends on.
- A reconnect under an already admitted node id is a cursor update. It must prove its full cursor and digest, but it is not rejected because the relay is at capacity.
- Event admission is off until the event timeline origin is configured from a validated GameStart descriptor.

A relay node owns two sockets, upstream and downstream, as a move-only pair. A bad or partial pair is released exactly once at the call boundary. The lifecycle owner and the downstream sender share one cache, so there is one verified frontier.

### Node registry and routes

A node's route can change; its identity and role cannot. Parent and child links survive NAT rebinding and route regeneration. Route generation and endpoint-binding generation are separate facts and each can rotate without the other.

An advertisement names the data route and an optional control route. An invalid control route means the single-route model and resolves to the data route. Leases carry the data route only. An unattached node has an invalid parent, zero depth and count, and zeroed ancestry.

A relay that knows only its immediate upstream can seed the ancestor prefix from its authenticated lease before attaching locally, so downstream leases are checked against real depth and ancestry. Seeding creates no attachment and accepts only a canonical, loop-free prefix for an unattached node.

### Parent leases

A lease is an offer signed with an HMAC over every field except the MAC. The key is a coordinator or session secret, never a viewer cookie or content identity.

- Every lease carries a child binding: the child's viewer identity, its proved QSP route with route and binding generations, and the exact record, event and digest frontier the child requested. The binding is copied verbatim into continuity and commit traffic, so a QSR packet cannot detach a lease from the endpoint and frontier that admission approved.
- The consumer must supply the binding it expects from its own enrollment transcript. A default or partial expectation is not a wildcard; it fails. The older entry points without a binding exist for source compatibility and always fail.
- The lease names every ancestor of the child, including the immediate parent.
- A lease is redeemed once. Continuity responders use a separate check that accepts an already redeemed nonce, only after matching an exact retained lease that was redeemed.
- A compact lease identity is carried on continuity traffic. The runtime compares it with the full lease it kept and verifies that lease's MAC before it serves, accepts or commits a route. The QSR checksum is not lease authentication.
- A standby lease stays usable through a short coordinator interruption, up to its expiry. It cannot be renewed indefinitely.

### Parent selection

A candidate parent needs an observed verified-progress sample and enough advertised upload headroom. A missing sample is treated as unhealthy. Branch diversity ranks before latency. A traffic relay is kept as the last viable fallback, not the first low-latency pick. An explicit topology leaf is never nominated or used as a parent.

### Recovery and migration

When a node loses its parent it races a bounded number of standby parents.

- A continuity request binds one selected recovery lease and the requester's current active-parent generation. An unbound request or a zero generation is not valid on the wire.
- A proof answers exactly one offered lease and echoes the parent generation byte for byte. A proof from an earlier race cannot commit a later one. A wrong generation, lease identity, nonce, MAC or overlap digest is refused and quarantines that attempt.
- Request and proof can name the newest retained verified checkpoint at or below the overlap boundary; an all-zero digest means none. A named checkpoint is accepted only if it is outside the node's own verified window, where it is kept as advisory identity, or digest-identical to the local chain at that boundary. A checkable disagreement is treated as a lying provider.
- A commit that fails after its preflight is not reported as a successful reparent.
- A node that loses its parent detects only that loss and reparents by itself. Its own subtree stays attached. When S2 dies, S3 reparents directly to a surviving root; S1 is untouched and descendants do not reconnect in a storm.
- A second upstream loss with no viable parent does not detach the subtree. Children are allowed to fall back only when the cached runway is exhausted.
- An ignored planned-drain notice takes effect only at its deadline. It never creates a child or changes the stream identity.
- Root fan-out covers direct, punched and traffic-relayed routes. A route that falls back from punch to the traffic relay keeps its viewer and node identity. Repeated endpoint churn allocates no nodes, and the route generation only moves forward.

The authority admits registration, lease redemption, relay binding, readiness, activation receipts and client-root assertions. Continuity, reparent and drain messages are not admitted through the authority to the generic root runtime.

## Client side

A viewer joins the relay tree through an optional topology client that runs next to its ordinary viewing session. The ordinary session is called E0 here: one viewer, one QSP stream from the source, no tree. The topology client is opt-in and fail-soft. Any failure in it clears topology material only. E0 playback is never torn down by a topology failure.

### Terms

- E0: the ordinary direct viewing session and its QSP socket, owned by `DPlayTransport`.
- QSP: the spectator data protocol (records, set events, acks). See [Spectator-Protocol.md](Spectator-Protocol.md).
- QSR: the resilient control wire (node advertisement, parent lease, parent commit, drain notice, continuity).
- QTA: the authenticated envelope that carries QSR bodies between a node and the topology authority. The envelope prefix is a fixed 52 bytes, the credential is 32 bytes, the MAC is 16 bytes (HMAC-SHA256 truncated to 128 bits).
- V2 control: the host-control exchange (challenge, proof, signed Info) that enrolls a viewer and hands it the QTA credential.
- Root: the stream source as seen by the tree. A client player root is a second player's machine acting as an alternate source for one target viewer.
- S1, S2, S3: a relay attached to the root, a child attached to S1, a grandchild attached to S2.
- Paired activation: a host-signed transaction that moves an enrolled, not yet attached viewer (S2) under an attached relay (S1).
- Type-15: the host-signed activation retirement. Type-16: the host-signed final commit of a paired activation.
- Canonical mode: a node runtime mode with no raw upstream packet ingress and no lease signing key.

### Layers

Four classes make up the client side.

- `ResilientTopologyClient` is the socket-neutral state machine. It owns no socket and knows no message ids. An adapter supplies the control encoding, the QTA magic/version/type, the canonical MAC transcript and the sends. This keeps an experimental control wire from being admitted as the production one.
- `ReleasedTopologyClientRuntime` is the production I/O adapter around that state machine. It owns the short-lived host-control link, a separate port-0 QSR socket and, when the viewer becomes a relay, the downstream relay-data socket. It also owns the node runtime and every QTA capability.
- `ResilientSpectatorNodeRuntime` is the relay adapter. It owns the only allowed projection: upstream QSP, verified cache, child QSP.
- `ResilientSpectatorRootRuntime` is the root-side control endpoint used by the host authority and the sidecar. See [Spectator-Sidecar.md](Spectator-Sidecar.md).

### Topology client state machine

States: `Disabled`, `WaitingForInitAck`, `EnrollmentPending`, `AwaitingEnrollment`, `AwaitingBootstrapPayload`, `AwaitingRootOffer`, `AwaitingActivationIngress`, `AwaitingRedemptionPayload`, `AwaitingReceipt`, `Attached`, `Failed`.

The normal path:

1. `start` arms an opt-in client. It emits nothing. A disabled client stays fail-closed.
2. `onQspInitAckTransmitted` is called only after the E0 viewer handed a real InitAck to the QSP socket. A queued or dropped test frame does not count.
3. The client returns a `SendEnrollmentRequest` action. The adapter builds the V2 request transcript and asks the client for its tag. The tag is available only while that request action is in flight.
4. The adapter passes the host's response. The client checks the response tag before it admits any claim or the credential. A response is never accepted just because it contains a credential.
5. The adapter queues the QSR NodeAdvertisement body (`SendBootstrapQsr`).
6. A QTA-authenticated root offer arrives. The offer correlation is the lease replay nonce that the later receipt must echo.
7. The adapter queues the lease redemption (`SendRedemptionQsr`). The expected receipt correlation is given explicitly. It is never inferred from transport order.
8. The client becomes `Attached` only after the QSR parser validated an authenticated ParentCommit receipt bound to the issued redemption.

Rules of the action pump:

- `poll` returns at most one due action. The same action is returned until the owner reports the real send result through `completeAction`.
- Each action has an `actionId`. A stale completion cannot advance a later state.
- A successful QSR send consumes exactly one outbound QTA sequence. A retry uses a new sequence.
- A QTA sequence is never reused after a failed send. The datagram may already be on the OS queue. Gaps are harmless, a replayed sequence is not.
- QSR actions carry inner bytes only. `makeQtaEnvelope` wraps them after the adapter produced the exact canonical transcript, including the sequence and payload.

Default retry policy (all in the local monotonic millisecond clock):

| Setting | Value |
| --- | --- |
| first retry delay | 250 ms |
| maximum retry delay | 2000 ms |
| enrollment timeout | 10000 ms |
| QSR stage timeout | 10000 ms |
| enrollment attempts | 4 |
| QSR attempts | 5 |

The delay doubles per attempt up to the maximum, so the default proof sends fall at 0, 250, 750 and 1750 ms. A stage deadline is terminal at equality, not one tick later.

Inbound QTA validation checks the fixed framing, the bound authority and node identities, the exact canonical HMAC transcript and a strictly increasing inbound sequence. Endpoint pinning and QSR parsing stay in the adapter. One exception to the sequence rule exists: the authority records a redemption before the ParentCommit datagram is delivered, so a later liveness envelope can overtake it. The client admits an authenticated lower sequence only for that exact pending receipt type. Any other stale payload is still a replay.

The payload size is capped at 65535 bytes so a control mistake cannot cause an unbounded allocation in the receive pump. The adapter normally supplies the smaller QSR maximum.

After attachment the QTA credential stays live so the runtime can use the typed authority-state lane. `makeAttachedQtaEnvelope` emits one post-attachment envelope for a typed, validated control request. It works only after the ParentCommit receipt, consumes one sequence on success and never exposes the credential.

Secrets: the enrollment proof key and the returned QTA credential are wiped on every terminal failure, disable, stop and destruction. The class is non-copyable so a container cannot duplicate a secret. `stop` can be called repeatedly and never touches the E0 viewer.

### V2 control proof

The proof key is a domain-separated 128-bit key derived from the exact MAC words of the viewer's E0 grant. It is not a cookie or URI-derived key and is never written to diagnostics. Deriving it does not validate the grant. The host still does that.

The request and response are authenticated in separate directions. One helper prepends the `qoh99-topology-control-v2` domain, the version and the direction to the packed body without its final tag. The launcher and the injected client both use that helper, so their HMAC input cannot drift.

The control link works per link:

- The host issues a fresh challenge for each established control link. The proof echoes it inside the grant-MACed V2 proof. A missing or zero challenge is refused by the host. A captured proof replayed on a second link fails because the challenge differs.
- The challenge is wiped whenever the link is retried or topology state is retired. A prior link's challenge is never carried to a new socket.
- The whole control setup has one deadline of 10000 ms. Reconnects share it. `beginControl` keeps a nonzero deadline, and the base client's `restartEnrollment` does not extend its stage deadline.
- After a proof is accepted by the local link transport, the runtime waits 1000 ms for the response. This fires before the fourth proof retry at 1750 ms, so one bounded action is left to prove a fresh challenge after reconnecting. Same-link retransmissions do not extend this wait.
- When the wait expires or the link closes, the runtime discards the link's challenge, rotates the request correlation with a fresh random value and reconnects. At most 4 restarts happen per setup deadline. The count resets only when all topology material is cleared.
- Rotating the correlation matters because the response tag authenticates a message to the E0 grant, not to the link. A valid but delayed Info from the abandoned link is ignored. It is not treated as a malformed current response, and the wait for the fresh response continues.
- A pending action from the abandoned link has its handle retired, so a late completion cannot advance the new correlation.

### Enrollment response checks

The signed Info response must agree with what the client already proved.

- Direct and punched clients require byte equality between the recorded QSP endpoint in the response and the endpoint they proved.
- A relayed viewer's recorded QSP identity is a source-local virtual key. The client recognises it by its marker. The response MAC and the QTA transcript authenticate the exact value. For the same reason the host's advertised QSP route is accepted from the signed response instead of being cross-checked against the relay lease address.
- A separate host QSR port is a direct candidate, not a fact proved by QSP. It becomes proved only when the authenticated QTA offer returns from that endpoint. The on-wire provenance says so.
- The optional relayed-QSR offer block is signed like the rest. It is decoded and cross-checked against the facts the same signature binds. A malformed or disagreeing block fails closed. A well-formed offer is accepted only when the client was launched over a relayed E0 route. For a direct client an offer is an unexpected fact and the binding fails.
- Route, provenance and the relayed-QSR permission must be consistent at start. A direct or punched config with `relayQsrPermitted` set, or a relay config without it, is rejected.
- A punched QSP route does not attest the separate QSR mapping. That path stays E0-only. Direct and local routes are the supported slice. The host also refuses to issue a topology response for a viewer whose punched claim has no QSR proof.
- A signed response whose claims do not match changes the QTA transcript the client later emits. The authority refuses that QTA, sends no offer, and the client's QSR stage expires.

The QTA lease duration from the response is converted once into a local credential deadline. Host monotonic values are kept as evidence but never compared with the local clock.

### Node advertisement

- The advertised data route is the ordinary E0 QSP socket, not the new QSR socket.
- A port-0 client cannot know its public QSR source. It sends a codec-valid placeholder. The host takes the control route from the authenticated QTA source and never rewrites the data route.
- A relayed viewer echoes its recorded virtual key byte-exactly with the TrafficRelay kind, so no consumer ever dials it. The authority checks it against its own record.

### Relayed QSR lane

A relayed viewer reaches the authority only through the traffic relay, so its QSR lane rides the relay as well. The injected runtime has no TCP stack.

- The host must have signed an offer. Without one the topology lane stays unavailable and E0 continues.
- The offer must name a usable lane and agree with the enrollment facts already committed.
- The node redeems the authority-signed grant over UDP at the relay, then keeps the UDP binding alive. Both records are bounded retries and carry no topology credential.
- Only the node's own admission at the offered generation counts. An explicit refusal ends the lane at once instead of using up the setup budget.
- After admission the node binds its UDP endpoint. The relay answers Ready.
- The relay never carries a bare envelope. Until the redemption produced a binding, a QSR send is reported as failed so the normal bounded retry covers it.
- Every QTA envelope then travels inside a topology frame from the relay's own address. A direct lane carries bare envelopes from the host QSR endpoint. Both are source-pinned before any byte reaches the QTA decoder. Ready and refusal records never reach the decoder.

### Client runtime

Runtime states: `Disabled`, `WaitingForInitAck`, `ControlConnecting`, `AwaitingHostVersion`, `AwaitingControlChallenge`, `AwaitingEnrollmentResponse`, `AwaitingRootOffer`, `AwaitingReceipt`, `Attached`, `Unavailable`.

Sockets:

- The host-control link is short-lived.
- The QSR socket is a separate port-0 UDP socket.
- The relay-data socket is separate from both. `DPlayTransport` creates it and transfers it once.
- The ordinary QSP socket stays with `DPlayTransport`. The runtime never reads it and never changes viewer state.

Configuration comes from facts the E0 viewer already established. The viewer's QSP endpoint is taken from the adopted QSP socket's real local binding. The host endpoint must not be substituted for it.

Entry points, all called from the owner thread:

- `start` arms the client and opens nothing. `onQspInitAckTransmitted` is the only transition that opens sockets. `DPlayTransport` calls it only after the viewer has an accepted GameStart and its real InitAck send succeeded.
- `service` pumps bounded control and QSR work. It never blocks.
- `updateVerifiedQspFrontier` receives the viewer's accepted record/event/digest frontier. The frontier is monotonic. A rewind is refused and an identical cursor must keep its exact digest. A parent receipt is accepted only when its frontier equals the current verified observation. A frozen enrollment cursor is not a substitute.
- `status` and the snapshot calls return non-secret data only. The reason text never contains a grant, credential, key, nonce or tag.

Deadlines:

- Credential deadline: local, derived from the signed QTA lease duration. An attached leaf cannot keep a credential or socket after the authority expires or disappears.
- Liveness deadline: starts at 5000 ms after attachment and is always clamped to the credential deadline. Only an exact, monotonically newer authority-state message for the current binding refreshes it.
- `service` checks the liveness deadline before it drains QSR. A heartbeat that was queued while the pump was delayed cannot revive an expired attachment.
- Activation deadlines are host-clock values. Both the activation deadline and the Info expiry are on the host clock, so their difference is portable. The runtime applies that difference below its local credential deadline. The raw host deadline is never exported or compared locally.

Root offer handling:

- The lease expiry inside the offer is host-monotonic and MAC-bound, but retention uses the local credential deadline. The host checks its own absolute value on redemption.
- A normal root offer consumes the pre-attachment state. A former paired candidate cannot later arm a route.
- While a client-player-root acknowledgement is pending, a normal root offer is not redeemed. The base client has one pre-attachment action slot and both states are left unchanged. The host retires the alternate-root activation or lets it expire first.
- A retransmitted exact offer after the redemption was sent is a harmless duplicate.

After attachment:

- The runtime creates the local authority context (lifetime and replay ledger). The client owns it, not the node runtime. Its nonce ledger is bounded by the authenticated relay fan-out, so one root attachment cannot be replayed into more child admissions than the host allowed.
- `rootNodeId` is the stream root, not the immediate parent. They are equal for S1 and differ for S2 and S3.
- The exact signed lease is kept privately so a move-only capability can be built later. `attachmentSnapshot` exposes neither nonce nor MAC.
- The attachment snapshot is unavailable until ParentCommit bound the offered lease to the live verified QSP frontier.

Ingress policy while attached:

- UDP duplicates and reordering are not failures.
- A packet that fails QTA authentication, or is malformed, is ignored. The liveness deadline is the only cleanup path if the host is gone. Before attachment the same failure is fail-soft for topology.
- An authenticated packet that is wrong, stale or premature is ignored too. Only a complete exact assignment can change child service.
- Authority-state handling returns handled for accepted, rejected and ignored assertions alike. Only an exact current binding may change liveness or retire topology.
- A typed but irrelevant packet is ignored.

Teardown (`clearSensitiveState`, reached through `stop`) cancels the narrow QSR actions while the base client is still armed, then wipes its credentials. No teardown packet is sent. The retained relayed-QSR offer is dropped with the rest because it carries an authority-minted grant.

### Becoming a relay

An attached leaf can offer to serve children.

1. `beginRelayDataBinding` takes ownership of an exact nonblocking port-0 UDP socket created by `DPlayTransport` and starts a QTA binding request from that socket. The socket is never closed and rebound by number. On an early state or input rejection the caller keeps ownership. Once the handle is adopted the caller must give it up, even if setting nonblocking mode fails. The runtime closes it on every later failure.
2. The binding request is sent at once and retried up to 5 times, 250 ms apart. Exhaustion leaves the attachment and E0 intact and marks the binding `Unavailable`.
3. The host answers with the downstream route it observed. The binding snapshot holds those routes without the credential, the lease MAC, the replay nonce or the request nonce. It is not an admission capability.
4. The runtime publishes RelayReady, up to 5 attempts 250 ms apart. This is a capability publication, not a heartbeat. A host that misses all attempts never issues a child assignment. The readiness claim is rebuilt from the default record-retention policy plus the authenticated topology limits. The cache supplies the range and digest chain. A caller-supplied coverage claim is not accepted.
5. When the verified frontier advances, a new publication with a new QTA sequence is sent. It may be the first one that matches the root's current cache.

Binding states: `Inactive`, `Pending`, `Ready`, `Unavailable`. `Unavailable` ends the current attempt only.

Socket borrow: `DPlayTransport` gets the relay-data socket as a borrowed handle plus a generation. The generation changes whenever a socket is adopted or retired, including a fail-soft close, and before the host acknowledges a new route. A consumer must compare both fields and re-register its WSA event when either changes, because Windows can reuse a numeric socket value. The generation never wraps and a retired borrow keeps the latest value.

Child assignment:

- The host sends a signed child assignment. The verifier key for it is authenticated at enrollment and gives the relay no signing authority.
- A relay attached under another relay keeps the signed global prefix of its direct parent, up to but excluding that parent. The local coordinator appends the parent on attach, so its depth and ancestry match the next child lease. Without the prefix the parent would start at depth zero and a valid grandchild lease would fail.
- Map capacity is reserved before the move-only lease capability is consumed. An allocation failure cannot leave a child admitted without its route record.
- An exact duplicate assignment is idempotent.

Serving:

- `ingestRelayChildDatagram` matches the source route against a private, lease-installed child mapping. `DPlayTransport` cannot name a node id, endpoint token or route binding. An unknown or rebound route is rejected before it reaches QSP. The overload that takes an endpoint token fails closed.
- Outbound child packets come back with the route already resolved. A stopped or retired child has no route, so its packets are dropped.
- The facade keeps its route map in step with the node runtime after every service turn. It drops only mappings the node confirms are no longer live.
- `stopRelayNode` is an idempotent local stop. It closes the downstream socket and marks the binding unavailable until a new socket is supplied. It does not affect E0 or the root attachment.

Child retirement: the host can retire only the exact child capability minted with an accepted assignment. The comparison covers the current relay attachment, the relay-data request, the child lease and the node runtime capability. A stale retry or a replacement with the same node id cannot select another child. A duplicate retirement is harmless once the map entry is gone.

### Paired activation

The host moves an enrolled, unattached S2 under an attached, ready S1 with one signed transaction. Both sides receive the same activation over their existing QTA binding.

Validation on both sides: the signed child lease must describe one exact loop-free downstream edge. The activation carries only a compact lease binding for the relay. An attached relay holds the full lease and requires the child depth and ancestry to extend it by exactly one node. A new leaf can check only the host-signed child ancestry and the compact binding.

S2 (unattached):

- May arm one exact future parent candidate and queue one Child receipt. It does not change the QSP parent, become a relay or receive a credential.
- The candidate is retained only after every field comparison and the receipt codec check passed.
- The QSR route was observed by the host while authenticating the envelope. S2 binds its local port and generation and does not invent a public address test.
- A fresh QTA sequence of the same transaction is harmless. A different activation cannot overwrite a pending candidate.
- A relay activation cannot displace a pending client-player-root activation, and the reverse.
- Queueing the receipt requires a completed bootstrap and a nonzero activation nonce. It is not available after attachment.

S1 (attached, relay data bound):

- May queue only a Relay-role receipt. It does not create a child mapping or change its own attachment.
- S1 rebuilds its full readiness claim from the node runtime and cache instead of trusting the packet.
- S1 does not acknowledge a transaction that cannot become a child admission. Capacity and duplicates are checked again at commit because a normal assignment may arrive in between.
- Receipt retries are bounded like others. Exhaustion does not revoke S1's attachment or E0.
- If S1's relay binding is retired, the pending activation is dropped too.

Final commit (Type-16): the host sends an independently signed commit after it accepted both receipts. The commit embeds the byte-exact activation. It is the only authority for S1's child admission and for S2's route projection. Receipt delivery alone does nothing. An unrelated commit packet is ignored.

- S1 admits the child. Duplicate delivery does not consume a second admission.
- S2's base client enters `AwaitingActivationIngress`. The runtime stays in `AwaitingRootOffer`. It exposes a data-only handoff projection to `DPlayTransport`: no lease MAC, no credential. The game-facing owner may use it only to arm its transition gate, which keeps the old source pinned until a candidate packet is accepted.
- The root-offer QSR deadline does not discard a committed activation during this wait.

Ingress completion: `DPlayTransport` calls `completeParentRouteActivationAfterIngress` after the candidate source supplied an accepted QSP datagram and its gate committed. It passes the observed endpoint and QSP frontier. The runtime rechecks the committed activation and the frontier monotonicity, then creates the attachment. A failed completion starts no serving and creates no route. After completion the activation is no longer a capability. Only its Type-15 comparison tuple is kept.

Retirement (Type-15):

- Only the exact retained S2 candidate or S1 Relay receipt can be withdrawn. A stale or wrong tuple is a no-op. The `reason` field is the host's disposition and not part of the identity. Every route, cursor, lease, nonce and deadline field must match.
- Cancelling is by nonce, so it cannot touch a bootstrap or root-offer action. An action already handed to the owner is invalidated.
- One retired tuple is kept so a delayed activation datagram cannot revive the transaction. A later, different host grant is still eligible.
- A completed S2 handoff can still be withdrawn by an exact Type-15. That stops the optional topology only. The ordinary viewer keeps streaming.
- If the commit admitted a child on S1, retirement or local expiry consumes the same private node runtime capability that was minted then. There is no removal by node id.
- Local activation expiry releases only the activation and receipt state.

### Client player root activation

A client player root is a host-selected alternate source for one unattached target viewer. It is a separate transaction from the relay activation and has separate state.

- The target lease must have exactly one ancestry entry: the authenticated player root. A nonzero parent depth or a longer chain is refused.
- The target queues one acknowledgement in the same pre-attachment slot, keyed by its own nonce.
- A second host signature (the commit) is required before the candidate is shown to `DPlayTransport`. From there it uses the same narrow handoff and the same ingress completion as a paired activation.
- The path never makes the target a root or a relay and never promotes the remote player.
- Host retirement is authenticated independently and affects only an exact retained activation. The completed activation is kept so an exact later retirement can withdraw the attachment.
- An already attached generic-root child cannot be an activation target.

### Node runtime

One node runtime serves one active parent. It is single-thread-owned. One service turn serialises upstream ingress, child ingress, projection and outbound polling.

The runtime never forwards an upstream packet verbatim. The upstream `SpectatorViewer` validates the full stream. Only its contiguous, identity-bound records and set events enter the resilient cache and the downstream archive. `SpectatorSource` then runs a separate QSP session per child.

Ingress modes:

- `SignedQsp`: the runtime owns one upstream viewer and a lease signing key. This is the older mode used by local fixtures.
- `CanonicalHostAttested`: no raw upstream ingress, no upstream viewer of its own, and the lease key must be all zero. The runtime pulls the verified prefix from the exact viewer bound to its QTA capability and rechecks chain and order locally. A generic recovery trigger is rejected. A valid authority-loss notification stops the runtime.

Configuration rules:

- All values come from an authenticated control decision. Source generation, node identity, parent identity and session credentials are never taken from a packet.
- The ingest suffix must hold one full legal QSP packet, including a full set-event batch. One packet can carry 32 records while the cache retains fewer, so a cache budget smaller than a packet is not a valid ingest configuration.
- The upstream parent and the downstream listener must be different physical endpoints. A different descriptor generation is not enough.
- Production relays configure a separate QSR control route. The data-route fallback exists for local fixtures only.
- The parent prefix must have no repetition and leave depth for a child.

Capabilities are move-only and opaque:

- `QtaAuthorityContext` is the issuer-owned lifetime and nonce ledger. It holds no credential or key. It survives a runtime stop and start, so a restarted runtime cannot revive a redeemed capability.
- A lease capability wraps one original signed ParentLease that the QTA verifier authenticated. Redeeming reserves its nonce. The reservation is released when the claims are dropped. Only a fully installed child commits the nonce, so a failed cache, identity or capacity check does not burn it.
- A retirement capability names one committed child: node id, nonce and full binding. Retiring consumes it. A moved-from or replayed handle is rejected. Idempotence applies only when the ledger proves that exact child was already retired.
- Test factories for these capabilities exist only in test targets that define `QOH99_NODE_RUNTIME_TEST_SEAM`.

Child admission:

- A child is admitted as a bounded leaf. A relay upgrade is never inferred from an endpoint.
- The lease may be signed against an earlier cache range. It is admitted when the relay has advanced to at least the signed frontier and still retains the exact requested record/event/digest boundary. A later range alone is not enough, and a signed future frontier is refused.
- A route tuple or a viewer identity already bound to a live lease cannot be used by a second lease. A refreshed descriptor generation is the same UDP socket.
- After an explicit retirement the detached node view may be refreshed by re-admission. An attached node is never replaced implicitly.
- In canonical mode expiry uses the issuer's local deadline. The host timestamp in the lease is not compared with the local clock.
- An output slot for the retirement capability must be empty. Reusing one would drop another child's capability.

Child QSP ingress:

- Only an installed route/binding/viewer tuple reaches the downstream source. The route owner supplies observed endpoint facts, never a node id.
- Only the exact first Hello of a preinstalled lease binds the transport token. A lease with no Hello is retired at its handshake deadline, which frees capacity.
- The first Hello uses the protocol's seedless zero form. The source canonicalises it to the lease's cache-proven initial digest. This applies at the origin cursor only. Every later or resumed Hello is byte-exact.
- An accepted Ack is checked a second time: its full chain cursor and digest must match the cache under the child's node id. A bad digest is rejected before the source sees it.
- An endpoint change needs an explicit control rebind. A bare QSP packet does not replace the binding.
- A raw sequence replay is reported as rejected, so a route owner cannot count it as progress.
- After sealing, the attached child may send one exact TerminalAck to mirror its final proof and release its slot. Hello, Ack, Detach and migration are not accepted then.
- Events at a record boundary are projected before the record, never after the boundary has moved.

`pollOutbound` drives the source's deadline retirement and mirrors every retired or missing source slot into the cache and topology before packets are exposed. A child Detach leaves the upstream projection running.

Teardown can be triggered only by an already bound context. A rejected foreign handle cannot stop an active stream. Context expiry stops a bound canonical relay.

### Root runtime

`ResilientSpectatorRootRuntime` is the root-side control endpoint. It registers authenticated UDP nodes, redeems a root lease, emits offers, advertisements and drain notices, and marks a node draining. It owns no QSP parser and no relay socket.

- A CRC covers damage, not identity. Every decoded packet needs a decision from the control authorizer. There is no permissive default. The enrollment-binding provider is also fail-closed by default; only the host topology authority overrides it.
- Enabling it requires real authenticated route and authorization facts, a source generation, a verified-progress sample and a dedicated lease key. An all-zero key is rejected. Zero progress keeps the root ineligible for offers. A start timestamp is not progress.
- The cache is fed only with archive output that returned Ok or ExactDuplicate. It is bound from the accepted GameDescriptor, so event admission shares the QSP timeline origin. A first frame of zero is valid. The advertised recovery extent comes from the cache only.
- Before signing a lease the cache must hold the exact record/event/digest tuple the host froze at enrollment.
- If a cache or topology binding fails, the resilient plane stops and the sidecar continues ordinary QSP service.
- Node control must arrive on the node's QSR route. Control sent from the QSP data endpoint is rejected. The lease itself names the parent's QSP route.
- Route kinds and ingress agree: a datagram from the relay-virtual marker carries TrafficRelay routes only, a real ingress carries direct or punched shapes only. A relay-virtual destination is carried through the authority's relay lane and never dialled.
- Issued offers are remembered for their lifetime, bounded by the maximum node count. A newer offer for a child replaces the older one. An offer is remembered before its datagram is written and removed again if the send fails.
- A lost offer is re-sent as the exact same lease. No second nonce is made.
- `sendParentCommit` emits the receipt for a lease the root just accepted. The receipt carries an exact cache frontier including the event cursor and digest.
- A continuity request is answered only for the exact retained offer already redeemed for that child endpoint. The full lease is re-verified. Current capacity is not a reason to refuse. The proof echoes the requester's active-parent generation, which must be nonzero in both request and proof.
- The root serves only its own archive-derived proof. Accepting another parent's proof and committing a re-parent are closed.
- `detachChild` drops a child's attachment and its remembered offers in one step after the owner revoked its credentials.

### Files (client side)

- [ResilientTopologyClient.h](../src/client/spectator/ResilientTopologyClient.h), [ResilientTopologyClient.cpp](../src/client/spectator/ResilientTopologyClient.cpp): socket-neutral enrollment and attachment state machine, V2 proof helpers, QTA envelope handling.
- [ResilientTopologyClientRuntime.h](../src/client/spectator/ResilientTopologyClientRuntime.h), [ResilientTopologyClientRuntime.cpp](../src/client/spectator/ResilientTopologyClientRuntime.cpp): production adapter, control link, QSR socket, relayed lane, relay binding, activations.
- [ResilientSpectatorNodeRuntime.h](../src/client/spectator/ResilientSpectatorNodeRuntime.h), [ResilientSpectatorNodeRuntime.cpp](../src/client/spectator/ResilientSpectatorNodeRuntime.cpp): relay projection and child admission.
- [ResilientSpectatorRuntime.h](../src/client/spectator/ResilientSpectatorRuntime.h), [ResilientSpectatorRuntime.cpp](../src/client/spectator/ResilientSpectatorRuntime.cpp): root-side control runtime.
- [NodeRuntimeTestSeams.h](../src/client/spectator/tests/NodeRuntimeTestSeams.h): test-only capability factories.
- [test_resilient_topology_client.cpp](../src/client/spectator/tests/test_resilient_topology_client.cpp): state machine tests with synthesized transcripts.
- [test_resilient_topology_client_process.cpp](../src/client/spectator/tests/test_resilient_topology_client_process.cpp): real-process tests over loopback: control reconnect, negative response cases, liveness and credential expiry, source to S1 to S2 to S3 handoffs, Type-15 retirement, client player root, relayed QSR. Its side-channel signals carry role, port and status only, never topology material.
- [test_resilient_spectator_node_runtime.cpp](../src/client/spectator/tests/test_resilient_spectator_node_runtime.cpp): node runtime tests for both ingress modes.
- [test_resilient_spectator_runtime.cpp](../src/client/spectator/tests/test_resilient_spectator_runtime.cpp): QSR codec and root runtime tests with fake transport.
- [test_resilient_spectator_local_process.cpp](../src/client/spectator/tests/test_resilient_spectator_local_process.cpp): two-process QSR advertisement, lease and redemption over loopback.
- [test_resilient_spectator_qsp_local_process.cpp](../src/client/spectator/tests/test_resilient_spectator_qsp_local_process.cpp): three-process source, relay, viewer QSP projection over loopback.

## Files

- [ResilientTopologyAuthority.h](../src/client/spectator/ResilientTopologyAuthority.h), [ResilientTopologyAuthority.cpp](../src/client/spectator/ResilientTopologyAuthority.cpp): the authority, the QTA envelope codec, enrollment records, relay assignment, paired activation, client-player roots, and the QSR socket owner with its relay lane.
- [TopologyAuthoritySignature.h](../src/client/spectator/TopologyAuthoritySignature.h), [TopologyAuthoritySignature.cpp](../src/client/spectator/TopologyAuthoritySignature.cpp): the host ECDSA signer and the public-key verifier.
- [ReleasedTopologyControlV2.h](../src/client/spectator/ReleasedTopologyControlV2.h), [ReleasedTopologyControlV2.cpp](../src/client/spectator/ReleasedTopologyControlV2.cpp): codec and proof validation for the V2 topology-control exchange.
- [ReleasedClientRootControl.h](../src/client/spectator/ReleasedClientRootControl.h), [ReleasedClientRootControl.cpp](../src/client/spectator/ReleasedClientRootControl.cpp): codec, tag scheme and claim mapping for the client-player root claim exchange.
- [TopologyGrant.h](../src/spectator/TopologyGrant.h), [TopologyGrant.cpp](../src/spectator/TopologyGrant.cpp): single-node admission grants for the relayed topology lane.
- [TopologyRelayAdapter.h](../src/spectator/TopologyRelayAdapter.h), [TopologyRelayAdapter.cpp](../src/spectator/TopologyRelayAdapter.cpp): node-side and authority-side frame adapters, and the relayed-QSR offer block.
- [ResilientSpectatorDistribution.h](../src/spectator/ResilientSpectatorDistribution.h), [ResilientSpectatorDistribution.cpp](../src/spectator/ResilientSpectatorDistribution.cpp): limits, verified cache, node registry, leases, parent selection and the relay-node recovery model.
- [test_resilient_topology_authority.cpp](../src/client/spectator/tests/test_resilient_topology_authority.cpp): authority policy tests on synthesised facts. They do not exercise a live QSP, relay or NAT.
- [test_resilient_topology_authority_process.cpp](../src/client/spectator/tests/test_resilient_topology_authority_process.cpp): a real-UDP test. The parent runs the production sidecar with both sockets; a hidden child process bootstraps QSP as a viewer, registers a leaf and redeems the root offer. Test control uses a private "QTOP" marker that neither production socket accepts. The child never serves downstream.
- [test_topology_authority_signature.cpp](../src/client/spectator/tests/test_topology_authority_signature.cpp), [test_released_client_root_control.cpp](../src/client/spectator/tests/test_released_client_root_control.cpp): signature primitive and claim codec tests.
- [test_resilient_spectator.cpp](../src/spectator/tests/test_resilient_spectator.cpp), [test_resilient_spectator_process.cpp](../src/spectator/tests/test_resilient_spectator_process.cpp): distribution model tests. The process test is a model of host, S1, S2 and S3, not a live game test.
- [ResilientSpectatorTestIdentity.h](../src/spectator/tests/ResilientSpectatorTestIdentity.h): deterministic test-only identity. Production code takes the compatibility identity from the validated session path.

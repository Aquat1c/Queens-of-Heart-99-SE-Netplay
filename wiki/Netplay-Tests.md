# Netplay tests

This page describes the test code under `src/net/tests`, `netplay/tests`, `relay/tests` and `rollback/tests`: what each suite covers, how its fixtures work, and the reasons behind the less obvious test designs. The behaviour under test is on [Rollback and pacing](Rollback-and-Pacing.md), [Networking and NAT](Networking-and-NAT.md), [Relay](Relay.md), [Wire protocol](Wire-Protocol.md), [Player link](Player-Link.md) and [Rematch](Rematch.md).

## Harness

[TestHarness.h](../src/netplay/tests/TestHarness.h) registers tests and provides the check macros. A check that guards a later dereference or index must use the "require" form, which ends the current test after recording the failure. Continuing would turn an ordinary regression into an access violation.

[test_main.cpp](../src/netplay/tests/test_main.cpp) runs each test inside a structured-exception guard so a crash is reported as a test name and exception code instead of a modal Windows error dialog. The wrapper that holds the guard contains no C++ objects that need unwinding, which is what makes the guard legal there.

## Executable fixtures

Some tests read the real game executables. [RuntimeExecutableFixtures.h](../src/netplay/tests/RuntimeExecutableFixtures.h) finds them through the environment variable `QOH99_RE_EVIDENCE_ROOT`, which must contain:

```
<root>/november/qoh99.exe
<root>/december/QOH99.EXE
```

The evidence root is an explicit prerequisite. Fixtures are never inferred from files at the repository root, and there is no fallback.

[PinnedImageBytes.h](../src/netplay/tests/PinnedImageBytes.h) is a small read-only PE section walker that answers "what bytes are at this virtual address" for a fixture on disk.

- It parses the file itself, with the same arithmetic the model generator uses. A qualification test must compare the catalog's curated bytes with something obtained independently; feeding the catalog its own bytes would assert that a header equals itself.
- It is not a loader. A file image and a loaded image agree on the code section, the only region it is used for. They do not agree on the uninitialised tail of the data section, so a read of an address with no raw bytes in the file is refused, not invented. The gap between file image and loaded image is closed by the live log line, not here.

## Build identity and signatures

[test_build_identity.cpp](../src/netplay/tests/test_build_identity.cpp):

- A known executable digest says nothing about the character files beside it; admission asks the content manifest separately.
- The two qualified builds have the same size and machine type. Only an exact hash tells them apart, which is why nothing weaker may select a profile.
- The test binary links the build-identity code and so contains the current marker. The PE kind check must reject an EXE before the marker search can mistake it for the netplay DLL.

[test_build_signatures.cpp](../src/netplay/tests/test_build_signatures.cpp) checks every mandatory hook-prologue signature against both qualified executables at the address each build's profile resolves.

- Why it reads binaries: some signature windows span an `E8 rel32` call. When the call site or the callee moves between builds, the encoded displacement changes even though the instruction means the same. A source lint cannot hold that invariant; the question is about bytes in two files.
- The signatures are transcribed in the same order and with the same names as the runtime, so the two lists can be compared by eye.
- A per-build signature must match its own build exactly and must not match the other build. Two identical windows would mean the split is unnecessary and may hide a transcription error.
- Each per-build pair may differ only inside a four-byte displacement that follows an `E8` opcode, and only by exactly one profile entry shift (0x20), in either direction. Anything else would mean the builds differ in code, not only in layout.
- A signature that matches neither build fails here, not as a refused launch on someone's machine.
- A third, optional executable (the original release that the supported edit derives from) is checked when present: it must differ from the supported edit in exactly one contiguous 26-byte range, which is 26 NOPs on the supported side. The build identity treats the two as one digest on that basis. The check is skipped when the file is absent.
- The replay library keeps its own literal copy of the qualified executable digests, because it has no dependency on the generated model. The test asserts the two tables are equal in both directions: a build missing from the replay table cannot replay its own recordings, and an extra digest there would build a contract for an executable the launcher refuses.

## Unit suites

| Suite | Covers |
|---|---|
| [test_pacing_budget.cpp](../src/netplay/tests/test_pacing_budget.cpp) | one-way conversion, margins, directional budgets, presets, floors, the balanced curve |
| [test_rollback_session.cpp](../src/netplay/tests/test_rollback_session.cpp) | capture, prediction, rollback, boundary exits, delay and window changes, drains |
| [test_core.cpp](../src/netplay/tests/test_core.cpp) | the player link: handshake, input acknowledgement, send order, hashes, terminal errors, channels |
| [test_wire.cpp](../src/netplay/tests/test_wire.cpp) | player-link codec, field boundaries, rejections, player wording of mismatches |
| [test_route_metrics.cpp](../src/netplay/tests/test_route_metrics.cpp) | tick conversion, rolling statistics, the route estimator |
| [test_route_candidates.cpp](../src/netplay/tests/test_route_candidates.cpp), [test_route_selection.cpp](../src/netplay/tests/test_route_selection.cpp), [test_relay_route.cpp](../src/netplay/tests/test_relay_route.cpp) | classification, validation, labels, selection, commit |
| [test_relay_protocol.cpp](../src/netplay/tests/test_relay_protocol.cpp), [test_relay_client.cpp](../src/netplay/tests/test_relay_client.cpp) | relay codec and client state machines |
| [test_rematch_prompt.cpp](../src/netplay/tests/test_rematch_prompt.cpp), [test_rematch_theater.cpp](../src/netplay/tests/test_rematch_theater.cpp) | rematch agreement and theater predicates |
| [test_schedule_policy.cpp](../src/netplay/tests/test_schedule_policy.cpp), [test_run_state.cpp](../src/netplay/tests/test_run_state.cpp), [test_runtime_session_ui.cpp](../src/netplay/tests/test_runtime_session_ui.cpp) | scheduling, run state, pacing deadlines and session UI policy that live in `src/game/` |
| [test_udp_loopback.cpp](../src/netplay/tests/test_udp_loopback.cpp), [test_zero_timeout.cpp](../src/netplay/tests/test_zero_timeout.cpp) | loopback socket behaviour, zero-timeout pumping, text handling |
| [test_addressing.cpp](../src/net/tests/test_addressing.cpp) | numeric parsing, name resolution, secure random, client intent, spectate URI, observed endpoint client |
| [test_autopunch.cpp](../src/net/tests/test_autopunch.cpp) | punch codec byte for byte, session schedule, source peer set |
| [test_control_link.cpp](../src/net/tests/test_control_link.cpp) | control link establishment, sharing, loss, listener, dial |
| [test_port_mapper.cpp](../src/net/tests/test_port_mapper.cpp) | the pure port-mapping wire layer |
| [test_relay_server_core.cpp](../src/relay/tests/test_relay_server_core.cpp), [test_relay_service.cpp](../src/relay/tests/test_relay_service.cpp) | relay inspectors, codec families, the whole service |
| [test_savestate.cpp](../src/rollback/tests/test_savestate.cpp), [test_hash_and_runtime.cpp](../src/rollback/tests/test_hash_and_runtime.cpp) | capture set, restore rules, hash profiles, the replay facade |

Design notes:

- The punch codec tests are exact-layout tests. The protocol talks to a server the project does not own, with no negotiation, version or error reply, so one misplaced byte is silence. One test asserts the bytes produced when a network-order endpoint is used for a lookup, because that is the only place the two port conventions meet.
- The control-link tests run over real loopback sockets, not a mocked transport. The interesting failures (consuming a datagram that belonged to another subsystem, answering a hello from the wrong session, spinning instead of waiting) do not survive mocking. Where loss matters the two links talk through a small in-process router, so a dropped datagram is a decision the test makes. The links pin whatever address answered them, which makes the router transparent.
- Name-resolution tests use loopback names, the only names guaranteed to resolve offline. A reserved invalid name must fail or time out, and never hang or produce an endpoint.
- The port-mapper tests cover only the pure layer. The router-facing half is exercised by hand against real hardware.
- The relay service tests drive real loopback sockets through `pumpOnce` with injected clocks. There is no background thread and no wall-clock dependency. The grant verifier in those tests is a deterministic function of the bound fields; MAC correctness is tested with the shared grant helper. Under load the kernel may still be completing connects after the per-client pumps, so the accept-limit test keeps pumping a bounded window.
- Relay and soak fixtures use a synthetic, structurally valid compatibility identity. It must not impersonate a known executable or content manifest.
- The rollback tests check that every deterministic-gameplay region of the catalog is captured and that nothing wall-clock, external or unknown is.

## Behaviour pinned by the session and scheduling tests

Several suites in this area test policy code that lives in `src/game/` and elsewhere. The rules those tests pin are listed here; the pages for those areas describe them in full.

Frontend delay (from `test_core.cpp`):

- The policy input is the dwell-corrected microsecond round trip, so every plausible wired-LAN sample lands on the same frame count. The microsecond path never reports less coverage than the whole-millisecond path for the same latency.
- Below a six-frame one-way tail one safety frame is added. From a six-frame one-way tail (about 180 ms round trip) a second frontend-only safety frame is added for phase and pump slack.
- The latch's floor is the session's own agreed delay, never a measurement. With no usable sample window it stays at the baseline.
- The latch rises at a limited rate, one frame per ramp interval, so one poisoned evaluation costs nothing while a real slow link still reaches its full target within about ten intervals. It decays about one frame per 0.3 s and never goes below what the link justifies. Equality neither rises nor falls.
- Intervals and the current time share one unit in the latch; the caller converts.

Prediction policy (from `test_runtime_session_ui.cpp`):

- The KO outro predicts like ordinary gameplay. It is savestate-complete and nothing is freed or re-registered at a round end. Every outro stage is predictable, including draw, double-KO and time-over variants.
- Two things stay exact: the match-end latch (the KO to winner-screen handoff), and the single stage-8 tick that commits the round reset, the round advance and the assist swap. That tick is the one entered with the countdown at 1 or 0. An expiring timer in any other stage is ordinary gameplay.
- Rollback gameplay policy is active through the outro and off only at the match-end handoff and when rollback is not eligible.
- The stalled-input producer must not run across an exact lifecycle barrier, during the rematch prompt, in frontend phases, or for a spectator or replay. Any single blocker is enough, and the fence uses the same barrier predicate as the scheduler.

Held buttons across a boundary:

- A button held when a winner-screen prompt is confirmed must not read as a fresh press in character select. The prompt's own edge passes; everything after it is withheld while the button stays down, including across the boundary. The release consumes the neutral sample itself, and a later press is a real new edge.
- The gate is stepped on the raw canonical word, not on the rematch prompt's zeroed output, or it would disarm while the prompt decides.
- Arriving at character select with no held prompt press withholds nothing. Returning to gameplay clears any carry. Gameplay itself is untouched.

Character select and boot handoff:

- In the connected versus selector, Back cannot leave while browsing or during initialisation; once a side has picked, Back is the native repick.
- One player confirming first does not make the other slot CPU-owned and does not force its selection.
- The direct-boot handoff applies the versus formation, not the Arcade one. Nothing launches while a selector is still browsing, and one player confirming alone is not a launch. At the match-scene boundary the formation pair is set and the CPU mask is the one the versus-list row commits, never what the previous game left behind. Four-fighter rows are outside this handoff.

Names and text:

- Player names carry the sender's code page. Presentation transcodes from that code page to the viewer's; an unrepresentable glyph may become the default character but the result stays a safe display string. A multibyte trail byte equal to an ASCII control is legal inside a character and forbidden at a real ASCII boundary.
- The display wrapper boundary is UTF-8, so names render the same on peers with different locales.
- Menu titles wrap instead of clipping. Wrapping never drops text, never breaks inside a multi-byte character, and counts a fullwidth character as two cells.

In-session tuning keys:

- A key pressed while the game is unfocused or the gate is closed is latched, not replayed later. Spectators and non-player modes can never request a change.
- A second delay key press changes only the desired value and cannot extend the hold by refreshing its deadline. Returning to the applied value cancels locally. Returning to character select clears an outstanding gameplay drain.
- The rollback window has its own key edge, independent of the delay keys. Both keys of a pair at once is ambiguous and ignored. The window's lower clamp is not zero.

Pacing deadlines:

- Changing the frame period for the trailing-peer correction does not reset the running deadlines; only configuration does. The correction is capped at 2.5 percent and only the trailing peer takes it.
- A disturbance of less than one frame is recoverable debt and is repaid with bounded spacing. More than one whole missed opportunity is stale wall time and rebases the deadline. A clock that goes backwards rebases to a future deadline.
- A slow renderer moves only the visible-spacing floor: the next publish cannot begin less than half a frame after the previous completion.
- A multi-frame-late poll reports the discarded whole frames and does not compress visible cadence to repay them. Network waits become debt; clock slews and external waits are dropped.
- A scheduler stall may overlap an adapter hold; per-domain time records both and the blocked wall time counts their union once.

Savestate facts (from `test_hash_and_runtime.cpp`): one word in the data section is filled by a boot-time drive-type scan and differs between machines, so it is excluded from every snapshot and hash profile, while the word just before it, the RNG selector, stays in deterministic state.

## Soak

The `soak/` directory is a deterministic end-to-end harness.

- [DeterministicNetwork.h](../src/netplay/tests/soak/DeterministicNetwork.h): a logical datagram network with loss, delay, duplication and reordering. Randomness is counter-based and scoped to each direction, so adding a consumer or a link cannot disturb another player's fault sequence. Due packets are delivered in stable (deadline, ordinal) order. For long runs the per-decision log can be dropped; the rolling digest and aggregate counters remain.
- [ToySimulation.h](../src/netplay/tests/soak/ToySimulation.h): a small state machine with enough cross-player and RNG-driven transitions to expose wrong input order, incomplete restore or replay drift. Scripted inputs are pure counter-derived values inside the canonical fighter mask, with opposite directions mutually exclusive.
- [SoakRunner.h](../src/netplay/tests/soak/SoakRunner.h): runs the whole matrix and returns zero only if every peer, oracle, acknowledgement, rollback, stall and spectator invariant held. The profiles include an asymmetric one (one direction worse than the other, with independent per-peer delay and rollback), so no symmetric assumption can pass by accident, and a long-route profile that produces corrections deeper than 8 frames. Capture is called repeatedly while prediction-limited to prove a stall cannot relabel or duplicate a local input.
- [ProductionStackSoak.h](../src/netplay/tests/soak/ProductionStackSoak.h): runs the shipped spectator configuration and the shipped catch-up policy, not private test values; a stress variant must be declared explicitly. It measures convergence while the source is still live, because waiting only for completion after the archive is sealed cannot detect a viewer that stays permanently behind a growing archive. Duplicated datagrams are expected to be suppressed by the spectator protocol's replay window.

## The remote end-to-end agent

`qoh99_e2e_agent.exe` ([qoh99_e2e_agent.cpp](../src/netplay/tests/agent/qoh99_e2e_agent.cpp)) is the remote half of the distributed live-game harness. The controller script finds a caster's child game process, reads and writes its memory, suspends its frame thread, enumerates its windows and posts close messages. To place a role on a second machine, all of that has to happen there.

Why a small 32-bit Windows executable run under Wine in the same prefix and session as the game:

- A Linux-native helper could read memory but has no equivalent for module enumeration by name, parent-process matching, window enumeration, thread suspension with its prior-count check, or message posting.
- An embedded Windows Python in the prefix would duplicate the controller's whole Win32 layer.
- Making the same Win32 calls the harness makes locally gives the same semantics by construction, and being in the game's session is what lets it see the game's windows.

Protocol: line-delimited JSON, one request and one reply per line, strictly serial. Two transports share one framing: `--stdio` (the default for real runs, driven over SSH, with diagnostics on stderr) and `--port N` (loopback TCP for local protocol tests). Neither opens a LAN port.

Safety:

- Single instance: a named mutex plus an exclusive lock file. Together they make "never two games at once" hold across machines. The lock file is removed on exit so a stale file does not look like a run in flight.
- Lease: if no heartbeat arrives within the lease the agent kills every child it started and exits. Over stdio the pipe closing is also the end of the lease.
- Build id: the handshake returns the compiled-in build stamp and the agent's own SHA-256, and the controller refuses a mismatch.
- Config model: the handshake also publishes the agent's model of the game's config file layout, and the controller refuses a mismatch with its own constants. A wrong stride would write at the wrong offset and confirm itself with a readback that uses the same wrong arithmetic.

Implementation notes that matter:

- Standard input and output are binary. Text mode would turn a line feed into CR LF and corrupt the framing.
- The read loop uses the low-level read, because a buffered read on a pipe blocks until the full count arrives.
- A trailing carriage return on a request line is stripped.
- Winsock is initialised for both transports; the port reservation verbs use sockets over stdio too.
- The JSON, base64 and SHA-256 code is local and minimal so the test binary adds no dependency.
- Process creation quotes arguments the way the controller's own command-line builder does and sorts the environment block by name, as process creation requires.
- Module snapshots are retried while the target is still mapping modules.
- Suspending a thread that was already suspended means someone else is driving the process; the agent undoes its suspend and refuses.
- Windows are ordered by title, then by handle, the same as on the controller.
- One verb returns liveness, every watched scalar and the window titles in a single round trip, because the controller polls it on a 2 ms cadence inside a barrier. Another returns a batch of scalars with no liveness probe, for counters that are compared with each other and must be sampled with no game time between them.
- File globbing expands one path component at a time, because the operating system rejects a wildcard in a non-final component. A glob that finds nothing is indistinguishable from a role that produced nothing.
- The log tail verb returns the current size and whether the file exists. Size lets the controller detect truncation by rotation or archival. Existence separates a missing file from a rotated-to-empty one; without it the controller would overwrite its local mirror, the only surviving copy of an archived log, with nothing. Each tail reply is bounded.
- File copies preserve timestamps. File times are converted to Unix nanoseconds and compared only remote with remote.
- The install clone excludes mutable caster state, so a "fresh recording" check cannot pass against an inherited artifact.
- The game parses its text config after the binary config, so muting audio changes both, on cloned files only.
- Advisory port reservations bind and close. One exclusive UDP reservation is held for the whole run so a negative test's blocked port is really unavailable.

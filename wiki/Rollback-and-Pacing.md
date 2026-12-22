# Rollback and pacing

This page covers how the two tuning values of a netplay session, input delay and rollback window, are defined, recommended, floored and applied, and how the rollback session coordinates prediction, correction and input production. The wire formats are on [Wire protocol](Wire-Protocol.md); the per-packet link behaviour is on [Player link](Player-Link.md).

## Terms

- Input delay (D): frames between sampling a player's input and consuming it. The player pays it as latency on every input.
- Max rollback (R): a peer-local ceiling on how many frames a peer may simulate ahead of the remote input it has actually received. It is a capacity limit. It is not an instruction to roll back more and it does not control how often corrections happen.
- Authorized max: the ceiling a player has authorized for their own delay or rollback. It is separate from the capability ceiling. Reaching a capability ceiling is never proof that the player authorized it.
- Capability ceiling: the most the engine or product allows. Delay is capped at 15 frames (`kCapabilityDelay`), because 15 frames is already a quarter second of input lag; that cap is a product judgement. Rollback is capped at 30 frames (`kCapabilityRollback`): the savestate pool holds 31 slots and replay depth is qualified to 30.
- Coverage: the number of frames of remote input lateness one receive direction can absorb at full speed.
- Frontier: the next new canonical frame a simulation will run. All frontiers are half-open (one past the last frame).
- Confirmed frame: a frame for which every earlier remote input is actual and any mismatch-driven replay has finished. Only confirmed frames are safe for spectators and state hashes.

## Frame rate and arithmetic

The canonical simulation rate is 60.60 Hz, kept as the exact rational 6060/100 so the budget math is integer-only and identical on both peers. The pacing owner computes the frame period from the performance counter frequency as `(frequency * 10) / 606` ticks, which is 165016 ticks at a 10 MHz counter.

Frame numbers are 32-bit serial numbers. [FrameArithmetic.h](../src/net/FrameArithmetic.h) provides wrap-safe comparison (`frameAfter`, forward distance, signed lead) within half the serial space. Raw unsigned subtraction must not be used to compare frames that may straddle the wrap or where either side may be ahead.

## Directional coverage

Coverage is directional and is never summarised as one number:

- host receives client inputs: covered by `clientDelay + hostMaxRollback`
- client receives host inputs: covered by `hostDelay + clientMaxRollback`

Each player's rollback serves that player's own receive direction. Each player's delay serves the other player's receive direction. The two directions share no knob, so each is solved on its own.

A budget is classified against the required coverage:

| Class | Condition | Meaning |
|---|---|---|
| FullSpeed | budget > required | has headroom |
| Marginal | budget == required | just fits |
| Underbuffered | budget < required | will hold and run slow |

Just-fit coverage does not degrade gracefully. A peer that stalls produces its own inputs late, which starves the other peer, which stalls in turn; the pair settles below full speed and stays there. This is why every target below aims one frame above the requirement.

## Where the requirement comes from

Required coverage comes only from the selected route's UDP round trip (see route sampling on [Networking and NAT](Networking-and-NAT.md)) or from live directional remote-input age. It never comes from the control-channel round trip. The API takes a strongly typed `RouteRttMs` or already-derived frame counts so a control-channel value cannot be passed by mistake.

One-way input age in frames from a route round trip, rounded up so the budget never under-covers:

```
oneWayFrames = ceil(rttMs * 60.60 / 2000)
```

Examples: 120 ms gives 4, 250 ms gives 8, 266 to 280 ms gives 9, a sub-frame link gives 1. This half-RTT form is the fallback; measured directional remote-input age is preferred when available, and then the two directions may differ.

A safety margin for jitter, reorder, pump timing and frame phase is added. The margin is one third of the one-way distance, never less than 2 frames (`safetyMarginFramesForOneWay`). A flat margin is enough on a short route and not on a long one: a 58 ms route keeps margin 2, and so does a 264 ms route (one-way 8). Margin 3 starts at one-way 9, just above 264 ms of round trip. `requiredCoverageForRoute` applies the route-derived margin and is the preferred entry point.

## The session floor

At session commit, after both sides' final values are known, each side raises its own values to the minimum that can run full speed. This stops a pair from starting underbuffered by setting both knobs to zero.

`enforcedOwnRollback` raises only this side's rollback:

- own rollback covers own receive direction exactly (`peerDelay + ownRollback`), so with the peer's committed delay known the floor needs no extra negotiation round trip
- raising rollback costs CPU headroom, never input feel
- each side flooring its own receive direction composes: both directions reach the target without either side knowing the other's floor decision

`enforcedOwnDelay` is the delay counterpart. Own delay covers the peer's receive direction (`ownDelay + peerRollback`). The most the peer can raise its rollback to is its own authorization ceiling, so the floor under own delay is whatever that ceiling cannot cover. Without it a long route where one side keeps delay 0 can never reach full speed, because the other side's rollback stops at its ceiling.

Rules both floors keep:

- The target is required + 1, so the result classifies FullSpeed.
- The requirement passed by the production callers is the one-way age at the mean round trip, without the jitter margin and without the p95 tail. The floor forbids only what cannot run full speed on a spike-free link; the tail and margin belong to the recommendation. A low but workable choice on a low ping stays as the player chose it.
- Raise only. A value above the floor is kept.
- Capped by this side's own authorization. A ceiling the player set on purpose is respected; the session then runs with the underbuffered warning.

Each side sends its measured requirement to the other (`requiredFrames` in `TuningProposal` and `RouteCommit`, see [Wire protocol](Wire-Protocol.md)), and both settings screens floor against the worse of the two measurements.

## Recommendation

`solveDirection` solves one receive direction for a required coverage. It picks the receiver's rollback first (up to the receiver's authorized max and the preset's target), then backfills the sender's delay with the residual, up to the sender's authorized max. Backfilling after the rollback clamp guarantees full coverage whenever the ceilings allow: required 11 with receiver rollback capped at 4 gives delay 7 / rollback 4, never delay 6 / rollback 4. When the ceilings cannot reach the requirement the result is the best achievable and the caller classifies it underbuffered. It never fabricates coverage and never exceeds an authorization.

`solveDirection` solves for exactly the coverage it is given. The decision to aim above the route's requirement belongs to the policy functions below.

### Presets

`recommend` covers both directions, each to its own requirement plus one, honouring each peer's own authorization:

- LowLatency: the receiver's rollback target is the whole requirement; only the residual becomes the sender's delay. Its answer is delay 0 whenever the rollback ceiling reaches the requirement plus one.
- Smoother: the rollback target is half the requirement, so more coverage is paid as delay (less prediction), then delay backfills.

### Balanced curve

`recommendBalanced` answers a different question from LowLatency: the lowest input delay that keeps live rollback visually clean. With LowLatency a route of about 140 ms is recommended delay 0 and every remote input arrives four to five frames late and is corrected by rollback, with no slack left in the window. The balanced curve moves part of the route into delay.

The curve is defined in one-way frames `F`, where `F` is half the median round trip plus the one-way half of the round-trip spread:

```
F <= 5.25 :  want = 0.8 * F - 1.7
F  > 5.25 :  want = 2.5 + (F - 5.25) * 0.5
preferred = max(0, round-half-up(want))
```

Delay steps 0 to 1 at 2.75 F, 1 to 2 at 4.00 F, 2 to 3 at 5.25 F, then one frame of delay per two frames of route. At 60.6 Hz the steps fall at about 91, 132 and 173 ms of round trip.

Details:

- The spread term is p95 minus p50 of the round trip, halved for one way, and capped at two frames so one spike cannot buy a frame of permanent input lag.
- An optional packet-loss penalty (`lossPenaltyMilliFrames`) adds 0.5, 1.0, or 2.0 frames at up to 2%, 5%, or above 5% loss, widening both the effective one-way distance and the required coverage ceiling (`ceil(penalty)`).
- An optional CPU rollback cap (`cpuRollbackCap`) clamps the effective rollback ceiling below the peer's authorization so excess coverage shifts into sender delay.
- The one-way distance is clamped to 255 frames.
- The delay is raised further when rollback alone could not cover the route: `oneWay - rSafe`, where `rSafe` leaves one frame of the receiver's rollback ceiling unspent, or two when the ceiling is 4 or more.
- The result is clamped to the sender's delay authorization.
- The receiver's rollback then covers what is left of required + 1, and `solveDirection` backfills delay if the rollback ceiling falls short.
- All of it is integer math in thousandths of a frame (`microsToMilliFrames`, `oneWayMilliFramesWithJitter`, `preferredDelayForMilliFrames`, `balancedSenderDelay`), so both peers compute the same number from the same evidence.

## Tuning provenance

[ConfigurationProvenance.h](../src/netplay/ConfigurationProvenance.h) records how the two tuning values reached a process. It is separate from compatibility and content identity: an identity says which deterministic contract is requested, not who chose a delay or rollback value.

A value has a stage: Unknown, Default, ProvisionalRecommendation, LocallySelected, CasterAdvertised, SessionCommitted, IpcDelivered, RuntimeApplied, PeerAdvertised, PeerRuntimeAttested. `PeerAdvertised` and `CasterAdvertised` mean a value was received over the control path; neither means the peer's runtime applied it. A peer advertisement can never transition directly to `RuntimeApplied`: that statement is valid only for this process's own assignment. Peer-runtime attestation stays Unknown; no unauthenticated source may claim that this process observed a peer applying a value.

## The rollback session

[RollbackSession.h](../src/netplay/RollbackSession.h) is socket-free and owns no game memory, rendering or audio. It decides which canonical inputs a simulation frame consumes and when the caller must stall or restore and replay. The game adapter and the deterministic soak harness run the same class.

### Inputs

- Canonical input words use the fighter mask `0x0F0F` (buttons A to D in bits 0 to 3, directions in bits 8 to 11). An unknown bit is rejected, never masked into validity, both for a remote value and for a local one. A non-canonical local value is treated as a codec bug and refused before it is stored or queued.
- `captureLocalInput(sourceFrame, value)` captures once for the current visible source frame and schedules the input at `sourceFrame + localDelay`. Repeating the call while stalled is harmless and creates no second submission. It refuses any source frame that is not the frontier.
- `reset` queues neutral input for the delay prefix; these count as submissions.
- An assigned frame is immutable. It is never rewritten.
- `receiveRemoteInput` reports Inserted, Duplicate, Conflict, TooOld, TooFuture, InvalidSession or InvalidValue. Remote input may arrive out of order. The session tracks the contiguous prefix and the newest actual frame; the oldest hole is the contiguous-prefix cursor itself. A hole older than the current frame still bounds how far a restore may travel.

### Advancing

The caller asks `nextAction()` once per simulation opportunity. The answer is Stall, Advance or Rollback. On Advance the caller hashes and saves the pre-frame state, simulates the returned inputs once, then calls `commitAdvance`. Presentation is the caller's business. Calling once per opportunity is also what records stall statistics.

Stall reasons: LocalInputMissing, PredictionLimit (speculative depth reached max rollback), ReplayInProgress, InvalidSession. A replay stall can change directly to another reason; the episode counters treat that as one continuous stall while the per-reason counters record both segments.

The `visibleAdvances` statistic keeps its historical name. It counts every committed new-forward canonical tick, including hidden catch-up ticks; it is not necessarily a count of presented frames.

### Producing input while stalled

Because `captureLocalInput` is tied to the simulation frontier, a stalled simulation would stop feeding the opponent: we stall, we produce no input, the peer reaches its prediction cap and stalls, it stops producing, and we stay starved. One local hiccup becomes a two-sided equilibrium below full speed.

`produceLocalInputAhead(value, maxLeadFrames)` breaks that loop. It seals one input record per cadence opportunity whether or not the simulation could advance, so the peer's contiguous frontier keeps moving.

- Each call must carry a fresh physical sample. Input pressed while the simulation is stuck lands on consecutive frames instead of being dropped.
- It is bounded by `maxLeadFrames`: producing further ahead than the peer can consume (its rollback window plus its delay) buys nothing and spends history. It also never exceeds retained history.
- It never produces while a mismatch is pending, because the frontier is about to move back.
- It never produces the frontier's own delayed slot; that slot belongs to `captureLocalInput`.
- A frame produced here and later reached by the simulation is adopted by `captureLocalInput`, as a re-entered frame already is.
- It must not run before the first capture of a session; it repeats a physical word, it does not invent one.
- `localInputProducedThrough()` is the highest local input frame that exists, or the delayed frontier target when nothing was produced beyond it. `reset` clears the produced high-water mark; a stale one would suppress production in the next session.

The producer is fenced off at exact barriers by the game layer: it does not run across a lifecycle barrier, during the rematch prompt, in frontend phases (exact lockstep), or for a spectator or replay. At a barrier the peer is blocked on the barrier, not on our input, and a pre-filled slot would be adopted in place of a real press.

### Rollback as a transaction

A remote input that disagrees with the prediction schedules a correction. The caller restores the pre-frame snapshot at `rollbackFrom`, then obtains and commits every replay frame up to `replayUntilExclusive` (`beginRollback`, `commitReplayFrame`, `finishRollback`). No local capture is legal during the transaction. After a replay the session rechecks: any actual that still disagrees schedules another correction before the next visible frame.

Two boundary exits exist for a replay that meets a native state or layout boundary:

- `finishRollbackAtBoundary`: a corrected replay tick crossed the boundary earlier than the speculative timeline did. The replay stops at that tick, the uncommitted speculative suffix is discarded, and the frontier becomes the frame after the boundary.
- `finishRollbackBeforeBoundary`: an uncommitted replay tick would cross a layout boundary without a complete actual remote prefix. The caller restores that tick's pre-state and stops before it; the corrected prefix is kept and the frontier becomes the boundary frame.

In both cases inputs that were already captured and submitted stay immutable and are reused when the timeline resumes. A source frame whose delayed input was already captured on the old speculative branch is not captured again: the presence of the target slot is the durable capture fact, so the device is not polled and nothing is submitted twice. A pending mismatch prevents confirmation at and beyond the replay start, so truncating at a boundary never retracts a frame already exposed as confirmed.

### Changing input delay in a session

`tryChangeInputDelayAtConfirmedBoundary` changes only the peer-local delay, and only at a phase boundary where every committed frame is confirmed. Otherwise it reports Deferred with a blocker (ReplayInProgress, PendingMismatch, CaptureTransaction, UnconfirmedBoundary) or Invalid.

- Existing local slots, submissions and all remote history stay immutable.
- Increasing delay queues neutral input only for the holes in the enlarged prefix. If the current source frame was already captured, its old target stays authoritative, the new target is filled too, and the frame is not sampled again.
- Decreasing delay leaves the longer pipeline in place. It drains without recapture or duplicate sends until the first target under the shorter delay is absent.
- Repeating an already-applied value is a no-op.

### Changing the rollback window in a session

The rollback ceiling is pure capacity. It never appears in an assigned frame, never rewrites the timeline, and needs no neutral bridge or drain. It is peer-local, so the opponent needs neither notice nor agreement.

- Raising is safe at any instant.
- Lowering below the live speculative depth is deferred, never forced: existing speculative frames may sit deeper than the new ceiling, and a replay in flight or a pending mismatch was legal under the old one.

### Session-event drain support

For the committed session-event ladder (see [Player link](Player-Link.md#session-events)) the session offers:

- `assignedLocalTailExclusive`: one past the highest contiguously assigned local target slot at or after the frontier
- `oldestRestorableFrame`: the oldest frame a correction can still restore to
- `fillLocalNeutralThrough(B)`: every missing local target slot below the chosen boundary B gets the immutable QuiesceNeutral value and a normal tagged submission. Assigned slots are untouched, hardware is not sampled, and no source frame is marked captured. The caller freezes physical capture first.
- `nextQuiesceDrainAction`: a prepared drain consumes only already assigned slots below B, so it must not require the ordinary source-to-source+delay capture transaction to advance an older stored frame. Without it a peer with delay 1 would stop at B-1 while a delay-0 peer reaches B. Reaching B speculatively cannot hide a late mismatch below B; the correction finishes before the boundary is confirmed.

### Diagnostics

`RollbackDiagnostics` is a clock-free, read-only snapshot: frontier, delay, rollback, speculative depth, the remote prefix and newest actual, the hole span, confirmation state, pending rollback and replay state, and the active stall reason. The adapter combines it with its own timestamps. Neither wall time nor diagnostics can influence rollback decisions.

## Balance and time sync

The simulation is never slowed to chase a peer. A peer that leads is held only by its own prediction ceiling. A peer that trails may run bounded hidden catch-up frames and may shorten its own frame deadline. What the peers exchange for this (the simulation frontier and a pressure report in every `Inputs` packet) is advisory, and nothing in the canonical simulation path depends on it.

The rules are owned by [Game policies](Game-Policies.md): the [schedule policy](Game-Policies.md#schedule-policy), the [pacing deadline](Game-Policies.md#pacing-deadline), [balance](Game-Policies.md#balance) and [run state](Game-Policies.md#run-state). The driver that applies them is on [Game runtime](Game-Runtime.md#cadence-opportunity-and-the-hidden-catch-up-batch). The report itself is on [Player link](Player-Link.md#peer-frontier-and-pressure).

## Savestates, hashes and the local rollback runtime

The `rollback/` directory holds the local-runtime rollback mechanics. It consumes the pure model in `qoh99_re` for region classification and phase policy and owns the save, restore and hash mechanics. Region addresses and their classification belong to the model, not to this page.

### Savestate profile

[SavestateProfile.hpp](../src/rollback/SavestateProfile.hpp) builds the capture set from the model's `GameplayRegionCatalog`:

- DeterministicGameplay regions are captured, restored and included in the gameplay hash.
- Non-nested RenderCosmetic regions are captured for render consistency and hashed only in the render profile.
- WallClockPacing, ExternalResource and Unknown regions are never captured.

Rules:

- Restore fixed regions first, then re-read the child pointers and restore the pointees (the command-history objects).
- A pointee is restored only if the just-restored pointer matches the captured base. A reassigned object fails the restore.
- Every child is validated before any child is written. A restore that writes some children and then fails leaves a corrupted state the caller cannot tell from a clean failure.
- Never restore the whole data section: that overwrites DirectDraw and thread pointers and freezes the game.
- Prune a region only after a green determinism run proves the pruned form.
- A diff between two savestates that disagree about how many children exist reports the structural difference explicitly.

### Sync hash

[SyncHash.hpp](../src/rollback/SyncHash.hpp) hashes three profiles:

- GameplaySync: gameplay regions plus command-history children. It must be zero-diff across a save, tick, restore, replay pass.
- RenderCosmetic: cosmetic regions; may legally differ during replay.
- FullDebugWide: everything captured; diagnostics only.

Wall-clock and pacing state is never captured, so it is never hashed. A child's contents are hashed, never its address: the address depends on the allocator and would make two agreeing peers report a desync. Whether a child is present is hashed instead.

### Rollback runtime

[RollbackRuntime.hpp](../src/rollback/RollbackRuntime.hpp) is the local facade: save state per frame into a ring, restore and replay K frames with a deterministic input override, and suppress rendering and sound effects during replay through RAII gates. The input override must stay inactive outside match gameplay. A replay stops the moment the simulation leaves gameplay and never re-simulates the frame that leaves it.

## Files

| File | Holds |
|---|---|
| [PacingBudget.h](../src/net/PacingBudget.h) | coverage math, margin, classification, floors, presets, balanced curve |
| [FrameArithmetic.h](../src/net/FrameArithmetic.h) | wrap-safe frame comparison |
| [RollbackSession.h](../src/netplay/RollbackSession.h), [RollbackSession.cpp](../src/netplay/RollbackSession.cpp) | prediction, correction, capture, production, delay and window changes |
| [ConfigurationProvenance.h](../src/netplay/ConfigurationProvenance.h) | how a tuning value reached this process |
| [SavestateProfile.hpp](../src/rollback/SavestateProfile.hpp), [SavestateProfile.cpp](../src/rollback/SavestateProfile.cpp) | capture set, save, restore, diff |
| [SyncHash.hpp](../src/rollback/SyncHash.hpp), [SyncHash.cpp](../src/rollback/SyncHash.cpp) | split-profile state hashing |
| [RollbackRuntime.hpp](../src/rollback/RollbackRuntime.hpp), [RollbackRuntime.cpp](../src/rollback/RollbackRuntime.cpp) | local save, restore, replay facade |
| [test_pacing_budget.cpp](../src/netplay/tests/test_pacing_budget.cpp), [test_rollback_session.cpp](../src/netplay/tests/test_rollback_session.cpp) | unit tests |

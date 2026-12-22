# Game policies

The headers directly in `src/game` are mostly pure policy: small, header-only decisions with no game calls, no I/O and no clock of their own. The hooks read memory, take the time and call the game; the policy says what to do. That split is what lets each rule be unit-tested without a game.

This page has one section per policy. The surrounding mechanics are on other pages: prediction, correction and delay changes on [Rollback and pacing](Rollback-and-Pacing.md), the link and its ping figures on [Transport](Transport.md), the wire fields on [Wire protocol](Wire-Protocol.md), spectator playback on [Spectating](Spectating.md).

## Terms

| Term | Meaning |
| --- | --- |
| Cadence opportunity | One 60.60 Hz slot in which the player driver may advance the simulation. A 1 ms retry poll is not one. |
| Canonical frame | A simulation frame both peers agree on, numbered on the shared timeline. |
| Sim frontier | The next new canonical frame to simulate. All frontiers are half-open (one past) and compared wrap-safely. |
| Remote actual prefix | The first remote frame without actual input, counted contiguously. |
| Prediction depth | How far the sim frontier rests ahead of the remote actual prefix. |
| Hidden tick | A native tick that advances the simulation and is not presented. |
| Debt | Simulation frames owed after a recoverable network wait. |
| Exact-input barrier | A frame that may not be simulated on predicted input. |

## Schedule policy

[NetplaySchedulePolicy.h](../src/game/NetplaySchedulePolicy.h) decides, once per cadence opportunity, whether the player driver advances, corrects or holds, and how many frames it runs. It owns decisions, not game calls.

### Contract

- Exactly one 60.60 Hz cadence owner may create or consume debt. A retry poll and a correction replay create and consume none.
- One missed opportunity owes at most one debt unit. One extra hidden new-forward step repays exactly one. The plan is the only source of repayment, so shortened visible spacing must not also repay.
- Prediction depth never exceeds the peer-local maximum rollback. Raising the maximum is capacity, not an instruction to roll back more.
- Frame advantage uses the peer's sim frontier only when a fresh sample exists.

### Decision order

`planSchedule` checks, in this order:

1. Not a cadence opportunity: no advance, no debt motion (hold cause NotCadence).
2. A correction is pending: correct first. The driver re-reads frontiers and may plan forward on the same opportunity. Correction moves no debt.
3. Local input for the frontier is not ready: hold (LocalInputMissing). This is not a network wait and accrues no debt.
4. Advancing would cross an exact-input lifecycle boundary without actual remote input: hold (LifecycleBoundary).
5. Prediction depth is at the rollback ceiling with no actual remote input at the frontier: hold (PredictionLimit) and create one debt unit.
6. Otherwise advance: one visible frame plus bounded hidden frames.

There is no hold for leading the peer. Canonical time stops only for prediction or rollback capacity, an exact lifecycle barrier, an emergency network hold or external suspension. A peer that runs ahead uses up its window until the ceiling holds it, which is measured from data this peer owns. A peer that trails runs hidden catch-up, which spends no canonical time.

### Hidden catch-up

An advancing plan runs `forwardFrames` new frames. The last one is visible; the others are hidden and repay debt or close a gap to the peer.

- Predicted hidden frames are rationed: at most `maxCatchupExtraPerOpportunity` per opportunity, and never past the prediction headroom under the ceiling. The header default is 1; the runtime configures 3 (`kNetSchedulePolicy`).
- Frame advantage (local frontier minus peer frontier) is acted on only beyond the deadband `frameAdvantageDeadband`. The header default is 2 frames; the runtime configures 3.
- During a session-event drain only one frame runs per opportunity. The ladder has frozen capture and is draining toward one exact boundary; a two-frame batch would turn the final step into a landing one frame past it.

### Confirmed-lead catch-up

Confirmed remote input in front of the frontier is not an estimate. The opponent has produced, sent and had acknowledged the input for those frames, so its timeline is at least that far along. Beyond the opponent's input delay and a small slack, every such frame is a frame this peer is late, and it can be simulated now, hidden, with no prediction and so no later rollback.

This case is invisible to the other mechanisms: a peer that is merely slow never holds at the prediction limit, so the debt ledger stays at zero while the opponent sits pinned at its own ceiling.

`planConfirmedCatchup` sizes the batch:

| Bound | Rule |
| --- | --- |
| Evidence | never more hidden frames than the confirmed lag: lead minus the peer's input delay minus `confirmedCatchupSlackFrames` (2). The slack absorbs clock phase jitter and keeps the visible frame of the batch on actual input. |
| Cost | hidden work spends at most three quarters of one frame period (16,500 us), at the measured cost of a hidden tick. A machine on which one hidden tick does not fit runs none (`costLimited`). |
| Peer frontier | never past the peer's reported simulation frame. The batch stops one frame short of the peer's frontier, extrapolated by the age of the report. With no fresh report no hidden frame runs. |
| Hard cap | `confirmedCatchupMaxExtra` (8), whatever was measured. Eight is a batch the runtime already runs as correction work. |
| Phase | only where the caller says hidden forward work is legal; never across an exact lifecycle boundary; never during a session-event drain. |

There is no cooldown, because there is no estimate noise to damp. Both peers cannot hold a confirmed lead against each other at once.

The confirmed request is not clipped by the two bounds on predicted hidden frames. The larger request wins; the frames are counted from the frontier either way, so the confirmed ones are always the first of the batch. When the whole batch was sized by confirmed lead, the plan carries its own wall-clock budget for the hidden ticks; otherwise the caller's ordinary budget applies.

The plan's permissions are read before the first frame of the batch, and a round intro or a match end can begin inside it. The driver therefore re-checks them before each hidden frame of a confirmed batch: rollback eligibility, the exact lifecycle barrier and the round-intro presentation window. It also stops the hidden part when the next frame's remote input is predicted. A failed check makes that frame the visible, last frame of the batch.

### Hidden tick cost estimate

`HiddenTickCostEstimate` tracks the cost of one hidden tick. Before the first measurement the policy assumes 4,000 us.

- It rises fast (half the difference) and falls slowly (a quarter of the difference). One expensive tick shrinks the next batch at once; cheap ticks have to earn the depth back.
- When the estimate says not even one hidden tick fits, none runs, so nothing would be measured and a stale reading would latch catch-up off. `ageBackedOff()` decays the estimate by 1/32 on every opportunity it blocked. Eventually one probe tick is affordable, and its real cost either re-opens catch-up or pushes the estimate back up. The further over budget a machine is, the rarer its probes.

### Cadence debt

`CadenceDebt` is the single ledger of owed frames. It is bounded at 8 frames; chronic saturation means the configuration is underbuffered and is surfaced by telemetry. Focus loss, process suspension or a long external wall-clock gap discards the debt (`discardExternal`): the owed time is no longer useful gameplay time.

`applyRebasedFrames` is the one place where missed cadence frames enter the ledger. When the pacing deadline rebases (see below) it reports the whole frames it discarded. They become debt only if the hold that caused the lateness was a prediction-limit wait. A deliberate hold and an external stall stay discarded. Visible cadence never compresses to repay them, so each frame is repaid at most once.

## Pacing deadline

[NetplayPacingDeadline.h](../src/game/NetplayPacingDeadline.h) is the one visible frame clock for netplay.

- The ideal deadline is absolute and advances by one frame period per granted slot. That prevents cumulative sleep drift and keeps long-term game speed.
- A second, presentation deadline spaces visible frames so a late frame is not followed by a short catch-up burst. A grant sets it to at least 7/8 of a frame after the poll.
- Both are sampled at the completed-frame boundary, so native execution time is part of the interval and is not charged twice.

`poll(now)` returns one of: wait for the ideal deadline, wait for visible spacing, ready, or ready and rebased.

- Lateness of up to one frame is jitter. The remainder is kept, so the next wait shortens slightly, bounded by the spacing floor.
- Lateness beyond one frame (`kTrueStallFrames`) is stale wall time. The ideal deadline rebases to now plus one period and the poll reports the whole frames discarded; while the lateness controller repays dropped frames it moves by whole periods instead and keeps the remainder. The driver decides whether they become debt.
- If the clock goes backwards the deadlines re-anchor to now.

Other entry points:

- `setFrameTicks` changes the period without resetting the running deadlines. `configure` resets, which is right at session start and wrong mid-match: clearing the deadlines shows as a hitch.
- `semanticHold` marks an intentional exact-input, session or lifecycle hold and moves neither deadline. Moving the ideal deadline eagerly can turn repeated 1 ms waits into permanent slow motion; clearing the spacing deadline causes visible bursts.
- `anchorPresentationCompleted` anchors the first owned slot to an external presentation. A presentation can complete before rollback takes ownership, while the direct boot finishes the reliable GO rendezvous; without the anchor the handoff can show an immediate short frame pair.
- `observePresentationCompleted` takes the renderer's report that the granted frame is on screen and extends (never shortens) the spacing floor to half a frame from that point. That prevents two publishes less than 8 ms apart without charging the renderer's full tail again.

### Trailing pace correction

`planTrailingPaceCorrection` turns a signed advantage (local minus peer) into a change of the frame period, in parts per million. Negative shortens the period. The policy can return only zero or a negative value: online play never runs below the game's native 60.60 Hz.

| Constant | Value |
| --- | --- |
| Target lag | 1 frame |
| Proportional gain | 2,500 ppm per frame of lag beyond the target |
| Integral step | 1,500 ppm per step while beyond the deadband |
| Maximum rise per step | 8,000 ppm |
| Maximum correction | 25,000 ppm (2.5%) |

- At or below the target the correction is zero at once. Continuing past the target would make the trailing peer the leading one and oscillate.
- Between the target and the deadband the current rate is kept (hysteresis).
- Beyond the deadband the demand is proportional plus integral, the rise is rate-limited, and a fall is immediate.

Determinism is unaffected: the correction changes how fast wall time is spent, never which frames run or with which inputs.

## Balance

[RollbackBalancePolicy.h](../src/game/RollbackBalancePolicy.h) decides whether a peer pressure sample is safe to feed into the pace correction above.

A match can be directionally unfair even with equal settings: one side spends the match near its prediction ceiling while the other predicts almost nothing. The low-depth side is receiving inputs early. If it briefly runs its own wall clock faster it also sends its inputs earlier, which gives the high-depth peer room back.

The policy cannot change the simulation, the selected input delay, rollback limits, input production, savestates or correction work. `classifyRollbackBalance` returns a usable sample only when every check passes; the reason is reported otherwise.

| Check | Reason when it fails |
| --- | --- |
| balancing is enabled | disabled |
| the match is in rollback gameplay | outside-rollback-gameplay |
| at least 60 gameplay frames observed | warming-up |
| a peer report exists | missing-peer-report |
| the report is at most 250 ms old | stale-peer-report |
| local depth does not exceed the local limit | invalid-local-depth |
| peer depth does not exceed the peer limit | invalid-peer-depth |
| the peer's run state is paceable | peer-state-not-paceable |

A usable sample carries `localDepth - peerDepth`. Negative means this side has the lower exposure and may speed up. A positive value never slows the high-depth side. Missing, stale, malformed or lifecycle-only data always means native cadence.

Paceable peer states are Running, CorrectionCatchUp, PredictionPressure, EmergencyNetworkHold and RecoveryCatchUp. Frontend barriers, suspension, termination and the negotiating state never steer a deadline.

## Input lateness time sync

[InputLatenessEstimator.h](../src/game/InputLatenessEstimator.h) is the default pace controller. `QOH99_NP_PACE_MODE=depth` selects the trailing pace correction above instead. Both feed the same frame-period adjustment, and the balance checks above gate both: outside a usable sample the period is native.

The signal is how far the two simulations are apart in wall time, not how deep either side predicts.

- Lateness is the local simulation frontier, extended by the fraction of a frame since it last moved, minus the peer's simulation frontier as it arrives. One sample is taken per accepted Inputs packet that carries a newer peer frontier. Packets less than 1 ms apart are one sample and keep the smaller value.
- The simulation frontier is used on both sides, not the input head. The input head leads the frontier by the local input delay, which each side chooses and may change in a match, and the stalled-input producer moves it without the simulation moving. Two frontiers differ only by the clock offset and the transit time.
- A sample taken more than 1.5 frame periods after the frontier last moved is dropped: the local frame clock is unknown during a stall.
- The reported value is the lower quartile of the samples of the last 1.5 s, and needs 16 of them. The lower quartile ignores late bursts, which only ever add lateness. A value whose newest sample is older than 500 ms is not reported.
- Each side sends its value to the peer on every Inputs packet. The advantage is half of local minus peer lateness: transit time is in both and cancels, and what remains is how far this side's simulation is ahead. A peer value older than 500 ms makes the advantage invalid.
- The estimator runs in both modes, so `[lateness]` shows the same measurement under either controller.

`LatenessPaceController` turns the advantage into a period change in parts per million. Positive lengthens the period.

| Constant | Value |
| --- | --- |
| Update interval | 66 ms of wall time |
| Proportional gain | 8,000 ppm per frame of advantage |
| Dead band | 26/256 frame, subtracted from the advantage, so the output starts from zero at its edge |
| Smoothing of the advantage | half of the difference per update |
| Integral step | 20 ppm per frame of advantage per update, inside 2 frames (512/256) and only while the output is below its limit |
| Integral limit | 5,000 ppm |
| Maximum correction | 15,000 ppm (1.5%) |
| Slew | 2,000 ppm per update |
| Hold | 250 ms after either lateness value steps by more than 384/256 frame, unless the step is known or is the answer to an earlier one (below) |

- Both sides steer: the trailing side shortens its frame period and the leading side lengthens it. A trailing machine that already runs as fast as it can gains nothing from a shorter period, so the lead closes only if the leader slows. `QOH99_NP_PACE_LEADER_SLOWS=0` restores trailing-only steering: the output is never positive, the integral is never positive and it leaks, so two sides that can only speed up cannot run the match fast for good.
- Each side steers by the whole advantage, so the pair closes an offset at twice the gain, about 1 per second. The measurement lags by roughly 0.3 to 0.45 s (the quartile window plus the trip of the peer's value), which leaves the pair well damped: started 2 frames apart in the model it passes zero by less than 0.2 frame at one-way delays of 1, 78 and 150 ms.
- A jump hold keeps the proportional part at its last value and stops the integral. The hold after a pause in the updates, after a skip or during an owed skip sets the proportional part to zero instead: the last value describes a time before a stall. Dropping to zero on every jump hold would swing the period by the whole correction several times a second on a machine that drops frames.
- The integral has to reach well past half a frame. Frames lost at a steady rate act like a clock difference, and the proportional part alone answers them with a standing offset. At the output limit, outside 2 frames and while a repayment is owed (below) the integral stands still, so a load that the period cannot follow leaves nothing behind when it ends.
- The integral learns a constant clock-rate difference. It is kept across gameplay segments and across a released sample, and cleared when a session starts. The proportional part, the hold and the skip state restart at each gameplay segment. When the sample stops being usable inside a segment the output falls back to the integral, and the in-step values and the stall evidence below are kept: an outage is exactly what makes a sample unusable.
- When more than 250 ms passed since the last update, the jump history and the calm are dropped and the proportional part waits 250 ms. Values from before the pause say nothing about now, and a calm that spanned the pause would let the first value after it skip at once.
- While the lateness controller does not own the pace (depth mode, or an unusable sample), a confirmed catch-up batch that ran two or more hidden frames clears the sample ring: the frontier jumped and the old samples describe the gap before it. A one-frame batch does not clear.

### Known steps

A whole-frame step of one machine's frame clock moves both lateness values by that step in opposite directions, but not at the same moment: the lower quartile of the stepping side's own ring follows within about 0.15 s or 0.4 s depending on direction, and the other side's value arrives a ring turnover and a network trip later. Read as two jumps, one step costs two 250 ms holds. On a machine that drops a frame or two each second the proportional part would spend much of its time held.

In lateness mode two kinds of step are known to the driver and are reported with `netLatenessNoteLocalStep`:

| Step | Reported as |
| --- | --- |
| A batch that ran hidden frames | plus the number of hidden frames |
| A pacing deadline rebase that dropped at most 3 frames | minus the dropped frames |

A longer stop is not reported. The peer usually stops too, at its own rollback window, and this side cannot tell for how long. Counted in full, an outage of half a second makes both sides read themselves ahead by the whole stop and both skip, and a machine that froze runs past its peer.

A known step shifts every sample in the own ring and the own values in the jump history and in the in-step base, so the own value is right at once and no hold starts. The controller then expects the peer's value to move by the opposite amount within 1.5 s; that move shifts the history and the base as well and starts no hold.

The peer's steps are not known, since nothing on the wire announces them. The first of its two value moves starts the hold as before. The controller then expects the other value to answer with the opposite move within 1.5 s and does not hold a second time for it. The in-step base is not shifted for an unknown step: it may be the start of an outage, and the fast skip reads the outage from that base.

### Repaying dropped frames

A slot that comes more than one frame late rebases the pacing deadline and loses whole frames of simulation time. On a slow machine this happens about once a second, and each loss moves the pair a whole frame apart at once. The drift needs seconds for one frame, so at that rate it never catches up. The machine that lost the frame gives it back itself with a hidden frame.

`LatenessDropDebt` holds the frames this side dropped through its own hitches:

| Rule | Value |
| --- | --- |
| What enters | frames dropped by a rebase, unless the slot was late because of a hold |
| Bound | 3 frames; a single drop of more than 3 clears the debt and is left to the catch-up and skip rules |
| When one is repaid | the advantage says this side is at least 64/256 frame behind, and the last 2 slots were on time |
| How many | one hidden frame per slot, inside the prediction headroom |
| Expiry | 20 slots on time without a reason to repay |
| Never | while this side owes a skip or leaves a lead to the peer's skip |

- A machine that misses every slot never has 2 slots on time, so an overloaded machine is not given more work.
- While a repayment is owed the integral stands still and the proportional part keeps its value. Each side sees its own drop at once and the peer's only later, so both would learn a small negative integral and run the match fast.
- With the repayment on, a rebase in rollback gameplay moves the ideal deadline by whole frames only (`setRebaseKeepsPhase`). The part of a frame above them stays as lateness and is made up by the next slots down to the spacing floor. Otherwise each rebase loses about 0.3 frame that nothing reports.
- `QOH99_NP_PACE_REPAY=0` turns the repayment and the kept phase off.

### Catch-up in lateness mode

In depth mode the trailing side closes a gap with hidden frames: the frame-advantage catch-up, the confirmed-input catch-up and the repayment of cadence debt. In lateness mode the drift and the repayment of own dropped frames are the only corrections for a small offset. Hidden frames at a small offset step the lateness values by whole frames against the controller, and debt repaid after a stop at the rollback window gives the leader back exactly the lead the stop had removed.

`latenessCatchupAllowance` decides at each scheduling opportunity how many hidden frames may run:

| Input | Rule |
| --- | --- |
| Frames behind | the lateness advantage when it is valid, otherwise the peer's reported simulation frontier advanced by its age |
| Threshold | 3 frames (`QOH99_NP_PACE_CATCHUP_MIN`, one digit; `0` removes the gate) |
| Below the threshold | no hidden frames except the repayment above; the cadence debt is discarded |
| At or above it | frames behind minus 2, at most 8: the last 2 frames are left to the drift |
| A skip owed by this side, or a lead left to the peer's skip | no hidden frames, so one lead is not removed twice |

The allowance caps the forward headroom and the confirmed catch-up's frame count that the scheduler is given; `planSchedule` itself is the same in both modes. The decision is local to the trailing side. The leader's only assumption about the trailer is the rollback window, which stops the leader whatever the trailer does. The gate applies while the lateness controller owns the pace; when the sample is unusable (warm-up, a stale peer report) the scheduler runs as in depth mode.

The closed-loop model in [test_input_lateness.cpp](../src/netplay/tests/test_input_lateness.cpp) (`runQohModel`) pairs a leader with a trailing peer that cannot run faster than nominal, with the scheduler's catch-up, window stop and debt. Started 2 frames apart, the pair ends within 0.1 frame with these rules and stays 2 frames apart with trailing-only steering. With the trailer dropping 1.4 frames every 4 or 8 s, and no repayment, the mean offset stays under 0.4 frame against about 2.0.

A second model (`runLoadModel`) runs both controllers on the real pacing deadline with random hitches, packet jitter and loss, a slow period, outages and freezes. With 0.5 dropped frames per second on one side and 1.4 on the other at 156 ms round trip, the mean distance between the two is 0.16 frame with the repayment. With the frames lost, a jump hold at 192/256 frame and an integral that stops at half a frame it is 1.5 frames, and the period moves almost eight times as much. The same tests bound the overshoot after a slow period, an outage and a freeze to less than 1 frame.

### Whole-frame skips

In lateness mode the side that is ahead gives a large lead back itself: it holds its simulation for whole frames. This reverses the rule of the depth mode, where the leading side never holds and the trailing side alone closes the gap. The depth mode is unchanged. `QOH99_NP_PACE_SKIP=0` turns the skips off and leaves the drift.

A skip is requested by `LatenessPaceController::step` and owed until `LatenessSkipLedger` has taken its last frame.

| Skip | Condition | Frames |
| --- | --- | --- |
| Slow | advantage of 3 frames or more, the proportional part running without a break for 2 s, own and peer values at most 250 ms old | whole frames of the advantage, rounded down |
| Slow, after a stop | the same at 4 frames or more within 3 s of a stop of this side at the rollback window: 0.5 s is enough | the same |
| Fast | see below; held for 62.5 ms | the in-step advantage plus the smaller of the two moves, rounded |

- While a skip is owed the controller requests no other and its proportional part waits, so the same lead is not skipped twice. Requesting a skip and finishing one both drop the lateness samples and the peer's value: they describe the time before the skip.
- Back within 2 frames, a stop at the window no longer shortens the wait. One skip spends it.
- Within those 3 s the side that is 4 frames or more behind leaves the lead to the peer's skip and holds its own proportional part. Catching up as well removes the lead twice.

The fast skip answers a stall. A stall shifts the two machines against each other, so the two lateness values move apart in opposite directions; a one-way latency step moves only one of them. The controller keeps both values from the last update at which the pair was in step (advantage under 1 frame) and compares them with the newest values:

- the own value is the lower quartile of the newest 16 samples, not of all 32. After a stop of this side at the window, or after a gap in its updates, only samples taken since count, and at least 4 of them: a few packets of one late burst must not be the whole value;
- the own value rose by 2 frames or more, the peer's fell by 2 frames or more, and the in-step advantage plus the smaller of the two moves is 4 frames or more;
- both values are at most 250 ms old, and the in-step values have not been out of step for more than 2 s of updates with valid values. A stall or an outage brings no valid value and does not age them;
- there is evidence of an interruption in the last 3 s: this side stopped at the rollback window, its own updates had a gap of more than 250 ms, the peer's lateness value was silent for more than 250 ms, or the peer's `Inputs` pressure report carried its local interruption flag.

After a fast skip the proportional part waits 0.5 s plus half the round trip (at most another 0.5 s): the peer's value is a quartile of samples from before the skip. A later jump in the values does not shorten that wait.

The sender mirrors its local interruption flag in bit 7 of the pressure report's `runState` byte on `Inputs`, so a peer can arm a fast skip right after a remote stall without waiting for 250 ms of packet silence.

Taking a skipped tick:

- A skip starts only when the direction bits of the last 10 published local input words and the live stick all match, or after 128 ticks of waiting (8 for a fast skip). A skipped tick has no input word of its own, so its stick direction is lost, and a changing direction is a motion input in progress.
- The later frames of the same skip follow on the next ticks without waiting again.
- A skipped tick is one cadence slot spent without simulating: the driver waits out the pacing deadline exactly as it does for an idle slot and returns a hold. Nothing is owed for it afterwards.
- While a skip is owed, a stop at the rollback window spends a whole slot too and pays one frame of the skip. Without that the skip overshoots by every such stop.
- The buttons held during a skipped slot are kept and joined to the next captured word. Directions are not: two of them could combine into Left+Right.
- A skip is dropped when rollback gameplay ends, and waits during a session-event drain, a capture freeze and an exact-input lifecycle boundary.

The scheduler's hidden catch-up (frame advantage, confirmed input lead and repaid window debt, see [Schedule policy](#schedule-policy)) is not changed by the pace mode. The trailing side can therefore still close part of a lead with hidden frames while the leading side skips it.

## Peer pressure

The pressure report is defined on the link side; see [Transport](Transport.md#peer-frontier-and-pressure) and [Player link](Player-Link.md#peer-frontier-and-pressure). It is advisory in both directions: publishing never changes what is sent and receiving never changes what is simulated. A fresh, ordered report may steer only the local wall-clock deadline, through the balance policy.

It also lets a receiver tell "the peer stopped producing input" from "the peer's input is not reaching us". From the contiguous-prefix side those look the same and want opposite fixes.

The balance policy uses the pressure report, not the extrapolated peer sim frontier. The frontier feeds the scheduler's bounded hidden catch-up and diagnostics only.

## Run state

[NetplayRunState.h](../src/game/NetplayRunState.h) names what the session is doing at each opportunity. It does not decide to hold: the schedule policy does, from the same facts, and the classifier is downstream of it. Two authorities for "may we advance" would be one too many.

| State | Meaning | Stops canonical time |
| --- | --- | --- |
| Running | canonical time advances normally | no |
| CorrectionCatchUp | a mismatch correction is queued or running | no (replay is work, not a stall) |
| PredictionPressure | near the rollback ceiling, still advancing; also late local input | no |
| HoldNegotiating | hold request sent, no ack yet | not reachable today |
| EmergencyNetworkHold | at the ceiling with no actual remote input | yes |
| RecoveryCatchUp | owed frames after a hold, hidden forward work | no |
| ExactLifecycleBarrier | a barrier that may not be crossed on prediction | yes |
| ExternalSuspension | focus loss, process suspend, OS discontinuity | yes |
| Terminated | the session is over | yes |

- Precedence, most authoritative first: termination, external suspension, lifecycle barrier, then the network states. A suspension is not the network's fault and is not counted as one.
- The pressure band starts at the local maximum rollback minus a warning margin (default 2). A margin of 0 collapses the band and means no early warning.
- While advancing, pressure outranks recovery.
- Late local input stops canonical time but is not a network emergency: nothing the peer did caused it. It reads as PredictionPressure.
- A retry poll says nothing about the session.
- Only EmergencyNetworkHold is a network emergency. A lifecycle barrier (routine, once per round) and a suspend never inflate the emergency counters.
- A native clash, super flash or global freeze does not stop canonical frames, so it cannot produce a hold. The classifier carries `nativeFreezeActive` in its inputs only so a test can prove it is never consulted.
- `HoldNegotiating` and recovery by agreement need hold request and ack wire messages that do not exist. The enum members are present so a later change extends the classifier instead of widening the type.

### Hold episode ledger

An episode is one contiguous run of emergency opportunities. `HoldEpisodeLedger` is fixed-size: aggregates plus the current and the worst episode. A session may sit in hold indefinitely, so a per-episode list would be an unbounded allocation driven by the network.

- `observe` is called once per cadence opportunity after classification, with the frame that could not be run.
- An episode ended somewhere between the last emergency sample and the current one. The ledger takes the later bound: over-reporting a hold by up to one frame period shows network cost, under-reporting hides it.
- `observeRecovery` records only the first correction after an episode closes as that episode's recovery depth. Mispredictions happen constantly; attributing every rollback to the last hold would over-count.

## Lifecycle policy

[NetplayLifecyclePolicy.h](../src/game/NetplayLifecyclePolicy.h) holds the rules about scene and round boundaries.

### Exact-input barrier

The game keeps the whole round-result sequence inside the match scene. `lifecycleTransitionRequiresExactInput` is true in two cases only:

- The round counter equals 5: the match-end latch, the handoff from KO to the win screen. The win screen is outside rollback and already runs exact lockstep with frontend delay. Keeping these few frames exact means no prediction rides into the handoff that later reaches frame-data re-registration at the rematch.
- The round-result stage is 8 and its timer is at most 1: the single tick that performs the round reset (fighter and assist swap, round counter advance, round reinit).

Everything else in the KO outro is predicted like ordinary gameplay. Nothing is freed or re-registered at a round end, and every gameplay word the result sequencer writes is inside a captured region. The banner descriptors it also writes are pure functions of the saved stage timer and are recomputed every tick.

The barrier is narrow on purpose. Exact-input lockstep at delay 0 costs one one-way latency per frame, so holding the whole outro (about 250 frames) made it take many times its native 4.5 s on a long route. With the narrow barrier the cost is about one one-way latency per round.

The one-tick barrier at stage 8 stays because the self-test proves save and restore with identical inputs. It does not exercise a misprediction that moves which frame commits, and the variants (double KO, draw, time over), the 2v2 assist swap and a skip from either player are not proven.

The stage timer is the word that stage 8 loads with 60 and decrements; both builds agree. A secondary timer used by the earlier zoom stages is normally zero during the stage-8 countdown.

`rollbackGameplayPolicyActive` is rollback eligibility and not at an exact-input barrier.

### Input production fence

The input producer seals one local input record per frame period while the simulation is stalled, so a stall cannot starve the peer. `inputProductionPermitted` is false for a spectator or replay (no local timeline), outside rollback-eligible phases (frontend phases are lockstep), at an exact lifecycle barrier, and for the whole life of the rematch prompt.

Two reasons a barrier stops production:

- It cannot help. At a barrier the peer is blocked on the barrier, not on our input. Once a hold is established no new canonical input frame is created.
- It can swallow a decision. The rematch decision travels in the canonical input stream, and capturing into a slot that already exists adopts the stored word instead of overwriting it. Pre-filling the frames a lifecycle protocol is about to write can replace a real press with the held word, with no error anywhere.

While the prompt is active its own paths decide which words land on which frames.

### Character-select Back filter

In character select, B both undoes a completed selection step and leaves the selector. Online play keeps the first and blocks the second: `filterUnselectedCharacterSelectBack` clears B from a player's input while that player's confirmation state is 1 or lower. The filter runs at the canonical execution seam and its result is what replays and spectators store, so delay cannot queue a second Back against stale selection state and every consumer reproduces it.

### Return to character select

The online return-to-character-select action (F1) is accepted only while the match dispatcher owns the frame (scene 2). Returning zero from the menu or character-select dispatchers exits the process.

### Direct boot input gate

`NetworkDirectBootInputGate` keeps physical input sampled during the deterministic network boot out of the delayed timeline. After the boot it requires one neutral hardware sample before it accepts production input, so a held confirm cannot emerge as a fresh edge several delayed frames later. Automation supplies canonical input instead of hardware and resumes at once.

### Win screen carry gate

The round-result, win-pose and win-screen prompts are edge triggered, and character select keeps its own edge state. Entering it fresh makes a button that is already held read as a new press, so one tap on the win screen would confirm the prompt and then pick a character.

`WinscreenCarryGate` is stepped on each player's canonical input once per canonical frame:

- During gameplay it does nothing and disarms.
- In the post-gameplay phases a nonzero input arms it. The prompt's own edge passes through unchanged; masking it would stall the win screen.
- On the character-select side an armed gate returns zero until the player lets go. The release consumes the neutral sample, so the next press is a new edge.

It reads no device, clock or local-only state, so players, corrections and spectators reproduce it. The whole window is rollback-forbidden, so the armed flag is never re-derived across a re-simulation.

## Presentation policy

[NetplayPresentationPolicy.h](../src/game/NetplayPresentationPolicy.h) decides which native ticks may reach the display.

| Tick kind | Meaning |
| --- | --- |
| Visible | owns the cadence slot, is presented, paced and audible |
| Historical | a rollback correction tick. It reconstructs history that was already consumed and owns no presentation slot. |
| HiddenNewForward | a new canonical frame simulated ahead of the visible tick of the same opportunity. It counts toward simulation rate, never presentation rate, and its audio intents are journaled and reconciled. |

Rules:

- In a player catch-up batch every tick before the last is hidden and the last is visible. The last index is the last tick that actually runs, not the last planned. A batch can end early on a budget stop, a mid-batch refusal or a scene transition; callers shrink the index when they truncate. Computed against the planned count, a truncated batch has no visible tick and the opportunity draws nothing.
- `opportunityStarvedPresentation` states the contract: an opportunity that runs canonical frames and presents none is a defect. The player would be looking at a still image of a match that is still being played.
- The game's native FPS accounting is presentation-only: one counter increment per tick and one read and reset in the FPS readout. Hidden ticks preserve those values, so rollback work cannot inflate the displayed FPS or contaminate pacing telemetry.
- Spectator catch-up: one paced batch advances the viewer's frontier and its final executed tick owns the batch's single presentation. When the wall-clock slice truncates the batch, the caller runs one extra closing tick so the viewer sees the state the batch reached. That tick is also the batch's audio boundary; if it were classified as historical, deep catch-up batches would accumulate unflushed sound intent until the bounded journal failed closed and effects stayed silent.
- Spectator catch-up is drawn (`spectatorCatchupTickDraws`), exactly one frame per batch, and that frame closes the batch. Visibility (who owns the slot, counts toward presentation rate and is audible) and drawing (whether pixels reach the screen) are separate questions. A drawn tick that also owned the slot would end the batch, giving one frame per opportunity, which never converges. Drawing the first tick or every tick spends the slice on a present before the cheap hidden ticks can run.

The spectator cushion, elastic cadence and catch-up ladder are in [Spectating](Spectating.md#buffering-catch-up-and-the-wait-ladder).

## Frontend delay

[FrontendDelayPolicy.h](../src/game/FrontendDelayPolicy.h) sets the input delay for phases that do not roll back: menus, character select, results. Gameplay delay stays the peer-selected rollback delay.

`frontendDelayForRttMicros(rtt, gameplayDelay, maximum)`:

- One-way frames are `ceil(rtt / 2 * 60.6 / 1e6)`.
- One safety frame is added, two once the rounded-up one-way distance reaches six frames, which starts just above 165 ms of round trip. At that range one frame of phase and pump slack no longer covers the exact-input turnaround. The second frame costs 16.5 ms of menu input lag on long routes only.
- The result is at least the gameplay delay and at most the maximum (default 15).
- Zero round trip gives 1. Any nonzero latency buys one covered frame, because an input cannot arrive sooner than the next frame boundary.

The measurement must be the dwell-corrected microsecond round trip. A millisecond tick clock can only report 0, 16, 31 or 47 ms, which makes a LAN link alternate between values and inflates the delay. A millisecond wrapper exists for callers without a microsecond source.

`FrontendDelayLatch` tracks that curve over time:

- `now` and both intervals must be in one unit; the latch never assumes which.
- Both directions move one frame per interval. One poisoned evaluation cannot put the latch at its ceiling.
- While the measurement window is not usable (for example during launch, when the estimator holds samples taken while both processes boot) the latch keeps the value the session armed it with: the delay for the pre-launch round trip when one was measured, otherwise the session baseline, `max(1, gameplay delay)`.
- Being one frame short costs a brief exact-input wait and corrects itself. Being ten frames long costs lag on every menu press. The ramp favours the cheaper mistake.

## Runtime delay and rollback controls

[RuntimeDelayControl.h](../src/game/RuntimeDelayControl.h) is the edge and filter policy for the peer-local hotkeys that change gameplay delay and the rollback window in a session. The key sampler is in the hooks.

| Control | Keys | Range |
| --- | --- | --- |
| Gameplay delay | minus and equals | up to 15 |
| Rollback window | left and right bracket | 2 to 30 |

- The two controls have separate keys because they protect different people: coverage in one direction is the sender's delay plus the receiver's rollback, so a player's own rollback is the only one of the two that protects that same player.
- The rollback ceiling is 30 because that is the deepest window the engine can reproduce: the savestate pool has 31 slots and determinism was qualified for replay depths 1 to 30. A static assert in the hooks ties the two together. A higher ceiling costs nothing by itself; a player who never predicts that deep never pays for it.
- A poll returns -1, 0 or +1. The key latches are updated even while the control is disabled, so a key held outside the focused gameplay state cannot fire on re-entry.
- The controls are allowed during rollback gameplay and in character select (scene 3).

`RuntimeDelayDrain` is the one-shot drain to a confirmed boundary before a delay change applies. The caller withholds capture and advancement while it is active.

- The drain times out after 5,000 ms. That is shorter than the link's terminal liveness timeout: a healthy session resumes at the old, proven delay if the boundary cannot be reached, and a dead peer stays the link's responsibility.
- Re-targeting an active drain does not extend its deadline, so repeated key presses cannot freeze a healthy match.
- Returning to the applied value, or choosing a future delay in the frontend, cancels the drain at once.

How the change is applied to the session is in [Rollback and pacing](Rollback-and-Pacing.md#changing-input-delay-in-a-session).

## Session events and bounded waits

The session-event channel (pause, terminate and similar staged protocols) is owned by [Player link](Player-Link.md#session-events). The policies here touch it in three places:

- The schedule policy runs one frame per opportunity during a session-event drain.
- The pacing deadline's `semanticHold` covers the hold without moving a deadline.
- Health telemetry labels the hold `session-event`.

Bounded waits defined by the policy headers:

| Wait | Bound | Where |
| --- | --- | --- |
| Runtime delay drain | 5 s | `RuntimeDelayControl.h` |
| Peer pressure freshness | 250 ms | `RollbackBalancePolicy.h` |
| Balance warm-up | 60 gameplay frames | `RollbackBalancePolicy.h` |
| Lateness sample window, freshness | 1.5 s, 500 ms | `InputLatenessEstimator.h` |
| Spectator waits (GameStart, rendezvous, layout hold, idle dwell) | see [Spectating](Spectating.md#viewer-runtime-waits) | `SpectatorPlaybackPolicy.h` |

## Deterministic audio

[DeterministicAudioPolicy.h](../src/game/DeterministicAudioPolicy.h) covers the few sounds whose playback status the simulation reads. The rule: nothing about a sound file, not its length and not its presence, may reach the simulation.

- Eleven sound ids gate simulation control flow: 2, 4, 6 and 8 (character-select voice completion), 162 (round announcement) and 166 to 171 (the six round-result announcements). Every other sound is presentation-only and must not enlarge rollback state.
- Their lengths are frozen in code, in frames at 60.6 Hz, and are not read from the installation:

| Sound | Frames |
| --- | --- |
| 162 Round | 64 |
| 166 | 33 |
| 167 | 35 |
| 168 | 52 |
| 169 | 41 |
| 170 | 42 |
| 171 Double KO | 99 |
| 2, 4, 6, 8 and anything else | 61 (fallback) |

- The frozen values are the stock assets' real lengths, identical in both builds. Using them keeps the announcements paced as authored and keeps older recordings playing, because on a stock installation the earlier file-derived rule computed the same numbers.
- The character-select voices vary per character, so they take the fallback.
- Presence is frozen too. The game plays a character-select voice only if its load succeeded, so a peer missing the file would never arm the gate and would leave character select 61 frames early. The sound-load hook answers "loaded" for every gating id whatever is on disk.
- `waveDurationFrames` converts a RIFF data length to frames with an integer ceiling, so every peer expires a one-shot on the same tick without a playback cursor. RIFF chunks are word-aligned, but some stock character files omit the pad byte when an odd data chunk ends exactly at end of file; that form is accepted, while truncation and overflow are rejected.

The audio pipeline itself is on [Audio](Audio.md).

## Deterministic config

[DeterministicConfigPolicy.h](../src/game/DeterministicConfigPolicy.h):

- `netActiveConfigIdentityValid`: once Ready captures a selected profile, a change of the profile or of its derived input-binding owner would swap rules under an immutable session. The check fails closed.
- `qohConfigSaveSucceeded`: the game's config save returns exactly one after it opens, writes and closes the config image, and zero when it cannot open the destination.

Which config fields are normalised and why is in [Savestate and determinism](Savestate-and-Determinism.md#local-configuration-in-the-hash).

## FCommand defaults

[FCommandNetplayPolicy.h](../src/game/FCommandNetplayPolicy.h) lists the developer-file values netplay forces. Only values that can change simulation, pacing, the native network mode or locally driven developer state are in the set. Presentation settings (no sound, vsync, BGM path and play type, screen mode, priority) are not rewritten and not restored.

`applyNetplayFCommandDefaults`:

- Native network mode is 0. The game runs locally and the runtime supplies both input slots.
- Wait-time mode and wait period are restored to the values the game measured at boot. The game measures the period against the machine's high-resolution counter just before it parses the file, so the measured value is the native default; a literal constant, especially zero, is not.
- Damage printing, the versus-version flag, the extra-function flags, wait count and counter, extra skip and counter, and the debug window are zeroed.
- Bit 0 of the display flags (full-colour mode) is set; every other bit is preserved. Sound-off and vsync share the word and stay as the player left them.

Full colour is forced because the game branches on it to decide whether whole effect code paths run: in 8-bit mode hit flashes and other native effects never draw, and a different background set is selected. It is also a determinism input: the match launch copies the flags word into a gameplay-hashed region, so two peers that disagree on bit 0 already differ in the gameplay hash.

## Native developer keys

[NativeDeveloperKeyPolicy.h](../src/game/NativeDeveloperKeyPolicy.h) decides who owns the game's native debug keys (F2 to F9, F12, Delete). The user's own setting is respected only in an interactive offline run whose launch allows it, with no Training, replay, spectator or netplay ownership. Every other case forces them off.

## Native HUD visibility

[NativeHudPolicy.h](../src/game/NativeHudPolicy.h) is the policy for hiding parts of the game's own match HUD. It holds no addresses, detours or memory access.

Two rules:

1. The feature exists only in explicit offline Training and local replay playback. Netplay, spectators, ordinary offline versus, versus CPU, free play and every native frontend behave as if it did not exist, and a saved "hide everything" profile has no effect there. All of those reach the match scene, so the scene number is never part of the answer. Eligibility comes from explicit role and lifecycle facts.
2. An element whose native render node has not been positively identified stays visible. A request for it is reported back as partial.

### Owner

`nativeHudResolveOwner` takes role facts only: no scene, substate, socket state or peer presence.

- Netplay or a spectator role: no owner, unconditionally.
- Training owns the HUD only when a managed Training launch was requested and its lifecycle owns the admitted-step boundary. Character select, returning to character select and a failed session own nothing, so no hidden element survives into the native frontend.
- Replay owns it only while it presents recorded content, not in the browser, while bootstrapping, or once control is handed to a human.
- Both at once means the facts are stale. The result is no owner.

### Elements and groups

Element bits are append-only: they ride local IPC and the wrapper's status word. A set bit means visible. A zero mask means "hide everything qualified", and an older consumer that leaves an unknown bit set keeps that element on screen. A request with a bit this build does not declare is malformed.

Hiding works per whole producer, because one native call emits several sub-layers. A group is hidden only when the user cleared every bit it owns, on every side one call covers. Clearing half of a group leaves it visible and is reported.

| Group | Scope | How it is hidden |
| --- | --- | --- |
| Score | per side | the call is skipped |
| Names | per side | skipped |
| Round wins | per side | skipped |
| Portrait and life (three layers) | per side, together | skipped |
| Guard gauges | both sides in one call: hidden only when neither side wants either layer | skipped |
| Bottom time | global | skipped |
| EX gauge | per side | the original runs and only the descriptors it emitted are discarded |
| Combo readout | per side | same |
| FPS readout, top round timer | global | filtered at the generic emitter by descriptor table |

- A producer is safe to skip when everything it writes is the frame-local descriptor list in the cosmetic arena, which is zeroed every frame and not hashed.
- The EX and combo producers advance real state (the spend transaction, the display lifetime), so their call always runs.
- The FPS readout and the top round timer come from one emission site and are told apart by their descriptor table; one config value picks which of the two is drawn. Suppressing the generic emitter by selector would be wrong.
- Not qualified: any split inside a producer (label versus digits, portrait versus life, the life layers, guard label versus bar, the EX parts, the combo sub-readouts), the transient announcements, the pause overlay and the other native debug readouts.

### Effective masks

`nativeHudEffectiveMasks` produces the only masks a hook may act on, in two steps: with no owner everything is visible; then any bit that is not available is forced back to visible. The result also carries the bits the user asked to hide that are still on screen, so a tick that did nothing is never silent.

### Profiles and presets

Training and replay keep independent layouts. Presets name common layouts (for example a clean match that keeps the round and KO announcements and drops the persistent HUD, a minimal one that keeps life and EX, and one with no native UI). The preset is not stored: `nativeHudPresetOf` names a profile only if it matches a preset exactly, otherwise Custom. A stored id and a stored mask could disagree.

`nativeHudProfileFromLegacy` migrates the two older switches to the corresponding bits and nothing else. The old timer switch is the bottom clock and does not reach the top round timer.

## Session presentation

[SessionPresentation.h](../src/game/SessionPresentation.h) cleans player names. Names are presentation data, but they cross trust boundaries and are copied into the game's small legacy buffers.

- `canonicalPlayerNameForCodePage` keeps the narrow code-page bytes, removes characters that can forge logs or window titles or collide with the game's `0|name` parser, collapses whitespace and bounds the result to 20 bytes. An empty or unsafe name becomes "Player".
- Characters are found whole without transcoding, so truncation never keeps a lone lead byte. An invalid byte is consumed alone; the next byte may start a valid character.
- Delimiters and controls count only when the complete character is that one-byte ASCII character. A valid double-byte trail byte can equal `|` and stays part of its character.
- `playerNameForUtf8Display` is for UTF-8 presentation boundaries such as the wrapper HUD; the native helpers are for the game and Win32 surfaces.

## Palette bridge

[PaletteBridge.h](../src/game/PaletteBridge.h) is the injected DLL's one route to the wrapper's palette layer. The wrapper owns the validator, the per-slot tables and the lookup rebuild.

- The exports are resolved with `GetProcAddress` and may be absent: an older wrapper beside a newer DLL has none. Custom palettes then do nothing, and netplay and playback are unaffected. The absence is logged once.
- `paletteDeclareOwnership` says which fighters this machine chose colours for. Netplay: only the slot this player drives; the other palette arrives from its owner. Replay playback: none. Offline and Training: all. It is declared on every transition, because one process moves between offline, netplay and playback without restarting.
- `paletteQueryLocal` returns what the local player chose for a side. `paletteSubmitToWrapper` hands over a palette from elsewhere; the `remote` flag only labels the source in the wrapper's log, and acceptance follows the same rules either way. The variant form sends one 64-byte variant, which the wrapper splices into the character's authored table.
- `PaletteReplayHold` keeps the palettes a recording carried until the match exists. They arrive before the deterministic boot walks the menus, and entering character select clears the wrapper's pending queue.

## Telemetry helpers

These are observers. Nothing they return may feed a simulation, prediction, pacing or transport decision.

- [NetplayPacingTelemetry.h](../src/game/NetplayPacingTelemetry.h): an allocation-free accumulator for the pacing log. The canonical frontier alone hides burst and stall cadence and says nothing about whether the game's native counter advanced. `nativeSimulationAdvanced` also looks at the arena selector, because the game clears its step counter once per synthetic second and a real step would otherwise read as no change. A window rollover keeps the cross-window interval.
- [RollbackHealthTelemetry.h](../src/game/RollbackHealthTelemetry.h): caller-clocked health reports for a rollback session, one per second of observations, so a stalled session still reports. Adapter hold reasons label holds the game adapter imposed: test-barrier, delay-drain, session-event, layout-refresh, exact-input, presentation-gate, rollback-setup, layout-barrier, correction-wait, frame-advantage. Runnable and blocked wall time count a simultaneous scheduler and adapter hold once and sum to the elapsed time. The new-forward counter includes hidden catch-up ticks and does not mean presented frames.
- [LifecycleStateTrace.h](../src/game/LifecycleStateTrace.h): transition tracing for the native scene, match substate and round-result stage, plus cost accounting. The caller gates every observation on the native tick counter changing; a scan is a few loads and compares; formatting happens only on a transition or a window close. `KoWindowAccounting` accrues wall time per result stage while a KO window is open and reports the stretch against native cost (one tick per frame at 60.6 Hz) in permille. `CadenceBudget` attributes a window's wall clock to buckets (tick, exact-input hold, prediction hold, correction and others) and reports what the buckets do not explain. Timers tick every frame and never cause a trace line by themselves.

## Tests

| Test | Covers |
| --- | --- |
| [test_native_hud_policy.cpp](../src/game/tests/test_native_hud_policy.cpp) | HUD owner model, the zero-effect property outside Training and replay, groups, presets, migration |
| [test_state_proof_digest.cpp](../src/game/tests/test_state_proof_digest.cpp) | the state digest |
| [test_schedule_policy.cpp](../src/netplay/tests/test_schedule_policy.cpp), [test_run_state.cpp](../src/netplay/tests/test_run_state.cpp) | schedule, debt, run state |

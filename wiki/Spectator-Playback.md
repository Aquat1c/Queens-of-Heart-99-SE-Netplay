# Spectator playback

This page describes the viewer side inside the game process: how a viewer joins, the buffering states, catch-up and playback, the local controls and the telemetry. The driver is `doSpectator` in [GameHooks.cpp](../qoh99_netplay/src/GameHooks.cpp). Policy is on [Spectating](Spectating.md), the wire on [Spectator protocol](Spectator-Protocol.md), the source side on [Spectator sidecar](Spectator-Sidecar.md) and [Game runtime](Game-Runtime.md).

A viewer runs the same simulation from confirmed inputs. By default (`--from-start`), it starts from game 1 (record 0) and plays forward through the set. With `--latest` explicitly requested, when the set is already in game 2 or later and the source offers a verified `JumpPlan`, the viewer either restores its own local gameplay-entry anchor (same roster) or exits to character select and loads the target match directly (after a character or stage swap), applying the target game's RNG seeds, arena, BGM track, and cumulative win totals, verifying the exact pre-state hash (failing closed on any mismatch), and resuming streaming at the start of the latest game. It never receives game state from the network. `armSpectator` configures receive-only playback before `installHooks`: no local input and no player link are created. The spectator service setting for a launch defaults to off, so an older caster that never sets it cannot arm an in-process source; off binds no spectator socket and creates no archive, and a spectator failure never aborts a player session.

Proofs cover every owned tick. Gameplay uses the complete rollback profile; deterministic frontend phases use the bootstrap profile.

## Waiting to start

- A wait of five minutes for a match that has not started is legitimate (every wait and its bound is on [Spectating](Spectating.md#viewer-runtime-waits)). Waiting on a host that has closed is not: the heartbeats it sent until it stopped are the evidence, and the wait ends on that.
- The boot rendezvous is joining, not buffering. Records pile up unread during it, so the title must not show a buffering count.
- The deterministic boot runs locally. Until it reaches the source's held rendezvous phase, only neutral-input init ticks run.
- The two players' names come from the source's metadata, slot-indexed, and are handed to the recorder once per viewing session.

## Source liveness

Silence is not link loss. An idle, paused or sealed-but-draining source answers with Heartbeat, and every accepted source datagram refreshes the contact age. While contact is fresh the viewer does not start a new resume generation every 5 s. Terminal makes the receive side self-contained: a lagging viewer can finish and verify the post-tail proof after the source has exited.

A source that answers Heartbeat within the contact window is provably alive. The window is larger than the source's heartbeat period and smaller than the resume cadence, so one lost heartbeat does not restart resume churn and a dead link still escalates.

Every wire reject reason maps to one plain sentence on the failure screen; a number tells a viewer nothing they can act on.

## Layout hold

When gameplay needs a layout refresh, the viewer holds and re-registers frame data. This is the one viewer wait that depends only on a local operation, so it has its own deadline (`kSpectatorLayoutHoldDeadlineMs`, ten seconds). Past it the viewer fails closed with "spectator gameplay layout never settled". A streak line is logged every 300 held turns.

## Buffer gates

- Local presentation commands are consumed above the buffer gates. Pause, resume and fast-forward release stay responsive while the archive is empty or rebuilding its cushion. A Step stays pending until data exists.
- The published wait state is one of: source idle (the viewer holds everything the source has and the source frontier has stood still for two heartbeats), awaiting event, or filling. When the source is idle no cushion will ever fill, so both gates treat it as nothing left to wait for.
- The required cushion is the startup buffer before first prime and the rebuffer amount after, plus the earned bonus.
- An underrun episode is counted once, on the primed-to-empty transition, not once per retry.
- An underrun caused by the match stopping is not charged to the route. Only route underruns grow the cushion.
- A sealed archive is finite and will never reach the streaming prime threshold. Terminal receipt, or an already complete phase, is sufficient to start playing a short tail.
- When the buffer is empty and the phase is complete, playback is over. All confirmed records and the post-tail proof were applied. The final pacing ledger is emitted here, because spectator shutdown does not necessarily pass through the config-save hook.

## Local presentation controls

A viewer can pause, step or fast-forward its own playback. These are presentation controls and never game authority: they never reach the source, never send a datagram, never originate a pause event, and never enter the canonical timeline or a state hash.

- They reuse the shared playback vocabulary (`qreplay::PlaybackCommand`, the outer-slot plan, the supported speed set), so spectator playback and file playback have one command surface.
- Delivery is the wrapper or caster window-message route into a bounded ring (`spectatorSubmitPlaybackCommand`). The producer is the caster or wrapper thread; the consumer is the game thread at a dispatcher boundary. It never blocks and never allocates. A full ring drops the command and logs.
- Fast-forward has no scheduler of its own. Anything above 1x re-enters the converged catch-up plan, which is wall-clock bounded per slot, so a user fast-forward cannot exceed the per-slot budget or starve presentation.
- Hold-to-fast-forward is edge driven: a press sends a speed above normal plus Resume, a release sends normal speed. A dropped release cannot latch fast-forward.
- Exit requests a jump to the latest game and latches fast-forward until the backlog is at or below the live target. A real exit is the caster's process control.
- Next match, previous match, round seek and restart are refused while spectating. A viewer never rewrites its own timeline.

### Wrapper hotkeys

The runtime samples no keyboard in the spectator role, and the replay key bindings live in the wrapper's configuration. The wrapper therefore forwards its replay hotkeys (pause, step, slower, faster) to a sink the runtime registers while no replay transport is registered, and reports the "faster" keys so the HUD can name the one that skips to live. Auto-repeat steps like a replay. "Slower" cancels a jump to live or a held fast-forward. Registration is retried every 500 ms because the wrapper may not be loaded when the viewer arms. A wrapper that predates the export leaves the viewer with the caster's controls only.

### How commands are applied

- "Jump to live" (the replay-faster hotkey, `=` by default) requests an on-demand `JumpPlan` from the source at the viewer's current playback record when streaming in gameplay or character select. Duplicate presses while a jump request or fast-forward is already in flight are ignored so the buffer is not reset mid-seek. "Slower" cancels a pending jump-to-live request or fast-forward. Each `MatchStarted` event carries the target characters, colors, stage, RNG seeds, BGM track, anchor exactness, fresh-roster flag, and cumulative session win totals. The source always plans directly to the latest game: within the same roster segment with an exact anchor, the viewer performs a one-frame anchor restore; across a character-select return or fresh-roster match, the viewer performs a native return to character select, applies the target roster, colors, stage, and RNG seeds, loads the target match, verifies the exact canonical pre-state hash (logging per-region hashes and failing closed on any mismatch), and captures a fresh rematch anchor. Both paths restore the session win totals so the scoreboard matches the players, and latch fast-forward only for the target game's elapsed frames to live. A 1500 ms request timeout cancels the viewer request and falls back to fast-forward; a 5 s wall-clock deadline guards the cross-roster scene transition. If the viewer is already in the latest game, is outside gameplay/character select, or is no longer streaming, pressing jump-to-live falls back to fast-forward.
- Paused: the window and the receive pump stay responsive, the previous frame is presented again and no simulation advances. The source is never told.
- A single step wins over everything: exactly one canonical tick.

## Catch-up plan

- The live cushion targets 36 frames (0.6 s) on startup and during steady playback, rebuffers at 24 frames (0.4 s) after an underrun, enters gentle catch-up at 66 frames (1.1 s), and sprints at 156 frames (2.6 s). Each route underrun adds 12 frames (0.2 s) of cushion up to a 48-frame bonus (84 frames total, 1.4 s), decaying by 1 frame every 15 seconds of healthy playback. Latched post-jump fast-forward stays armed across brief receive-buffer dips until playback is actually within the live target of the source frontier.
- Automatic catch-up speed-up is disabled while replaying archived earlier games from game 1 (`--from-start`) so viewers watch at 1x speed. It is enabled automatically when `--latest` is passed, once the viewer has reached live, or on demand when the viewer presses jump-to-live (`=`) or holds fast-forward.
- When enabled, catch-up applies on every deterministic screen, not only battle, so a late joiner does not replay menus and character select at presentation speed.
- `spectatorCatchupPlan` picks the tick ladder. A hysteresis latch makes the viewer converge on the live target instead of sitting behind at a budget of one. Gameplay has two rungs above the hysteresis band: a gentle 2x for a small correction and the maximum for a sprint (below). Menus, character select, loading and results run at the maximum whenever anything sits above the live target. A jump-to-live or a held fast-forward is the maximum in any phase. A user fast-forward reuses the same plan with the latch forced on.
- A sprint holds the maximum rung all the way down to the live target instead of slowing as it approaches. It starts in two cases: the viewer has not been live since it joined (the join backlog), or the backlog is more than 120 frames (two seconds) above the live target (a long freeze, or a transfer that outran playback). Once started it is latched and ends only at the live target, so a backlog hovering around the two-second sprint mark cannot switch rungs back and forth. The last batch of a sprint is trimmed so it lands on the target instead of a full batch below it.
- A viewer counts as live once a slot runs without catch-up while the source frontier is within the sprint mark. A buffer that ran dry in the middle of a join does not count: the source is still far ahead, so the join sprint resumes when records arrive.
- A correction that starts inside the two-second sprint mark runs at 2x, which removes one second of backlog per second, so it is never longer than two seconds and never looks like a skip.
- The fractional part of the catch-up speed is paid through a credit (1.25x is one extra tick every fourth slot), never as a burst.
- Hold-to-fast-forward with a small backlog allows one extra hidden tick per slot.
- Live elastic low-water pacing owns an ordinary presentation period but consumes no record, leaving the last frame on screen. Holds are spread by fractional credit, so 850 permille looks like gentle slow motion. Initial and deep catch-up, user fast-forward, frame step and sealed-archive completion do not use it.

The hysteresis latch is kept across slots, so the plan engages above the high-water mark and disengages only at or below the live target instead of oscillating around one threshold. The fractional catch-up credit and the cushion bonus earned by underrun episodes are kept with it. The plan's speed for the slot is published for the HUD and the log.

## Executing a batch

- Each slot has a wall-clock ceiling for hidden work. The ladder is an upper bound; a slow machine loses convergence speed, never cadence. Menus and character select get a much larger slice.
- Exactly one presentation slot is consumed per batch. Leading ticks bypass presentation and audio. The final visible tick normally consumes the slot at the frame commit. If a phase boundary ends the batch while every executed tick was hidden, a post-loop fallback consumes one non-presenting slot.
- When the slice expires, the remaining ticks are not executed. They are never reordered or skipped; the next slot resumes at the same record. One more tick is spent and drawn, so a truncated slice still shows the state the batch reached.
- The drawn tick is the batch's last.
- Leading ticks are drawn when the policy asks for a visible fast-forward and hidden otherwise. Either way they do not own the cadence slot.
- Leading ticks suppress DirectSound presentation like rollback replay. Palette uploads and deterministic virtual sound state still run on every tick.
- A batch never crosses a dispatcher or phase boundary. Scene dispatcher return values are interpreted only by the outer loop.

A hidden tick with no disposition query from the wrapper is accepted once the wrapper has queried at all in the session. Otherwise a viewer that speeds through an archived menu, which legally draws nothing, would be terminated. See "Presentation-gate check on hidden ticks" on [Game runtime](Game-Runtime.md).

## Per-record work

- A chained ReturnedToCharacterSelect event names the record where the source's dispatcher returned 0 out of band. The viewer performs the same return before consuming that record. Its inputs belong to the character-select dispatcher, and ticking them into the running match would diverge on the next pre-state hash. If playback ever passes that cursor without executing, the driver logs it and leaves the hash contract to catch it.
- Before comparing the archived hash the viewer mirrors the source's canonical pre-state preparation. Spectator input is receive-only.
- The post-tick half of the replay record (lifecycle and roster fields) is filled by the driver after the tick.

## Palettes and set events on the viewer

The session hands over set events only after folding them into the shared digest chain, so everything consumed is verified and in order. The viewer adds timing. Events are folded at the receive frontier, which runs ahead of what is on screen. A palette applied at receive time would colour the tail of the previous game and then be discarded when playback walks through character select. A palette therefore waits until playback is inside the match it names: the last MatchStarted marker at or before the playback cursor must carry the palette's match id. The viewer keeps the last eight markers.

With the archive's order rule (a palette is accepted only while its match is open) this means a palette can neither arrive attached to the wrong game nor be shown during one.

The players' F1 return is the one out-of-band scene change in a connected set: their dispatcher returned 0 at the committed boundary and no input record carries it. The source publishes it as a chained ReturnedToCharacterSelect event at that cursor, and the viewer executes the same return when playback reaches it.

## Recording while watching

- A viewer opens its own replay file from its own launch barrier, through the same function the netplay driver calls, so the launch-proof rules live in one place. A join starts at record 0 and re-executes the whole timeline including character select, so it can satisfy them.
- The recording carries the source's confirmed input words verbatim, so the file is bit-identical to the players' own.
- A frame is recorded only after the ingress commit that proves the applied state matches the archive.
- Recording is disposable. A viewer that cannot record keeps watching.
- At the visible boundary the whole batch flushes together under the spectator horizon and fold policy. Every spectator record is already confirmed.

## Telemetry

- The viewer publishes the same one-second world-domain pacing window the players publish. Only the visible tick of a batch observes it: hidden catch-up ticks are simulation rate, not presentation rate.
- The convergence line reports receive backlog (records the source has ahead), playback backlog (records buffered locally), the tick budget, executed ticks, slice truncation, estimated slots to live, underruns and, once converged, how long it took. Its leading fields `receiveBacklog= playbackBacklog= tickBudget= executed= sliceTruncated=` are a log contract parsed by the live harness in that order. New fields go after them.

- While spectating, one telemetry line is written every five seconds, one immediately on a source-contact transition, and a full dump on every freeze. It reports how much is buffered, how far behind the source's own frontier playback is (from its Heartbeat, not from what was received), how fast records arrive, whether the source went silent, and what pacing is doing. Backlog is sampled every 250 ms into a 20-entry ring, five seconds of history.
- The freeze dump carries those five seconds (a slow drain or a cliff) and whether the source had newer records (the route is late or lossy) or none (the match stalled or publication stopped).
- The join window is logged too: one line every five seconds during the boot rendezvous.
- An event-starved stall is checked first in the freeze verdict. The records may all be present, held in the reorder buffer, while the drain refuses to fold them in until a set event that precedes them arrives. Repairing records cannot clear that; only the event can.

## Shutdown

At the game's shutdown edge a viewer releases its source-side spectator slot, and in relay mode the relay lease, before process detach closes its socket. When playback of a sealed archive completes, the final pacing ledger is emitted there, because spectator shutdown does not necessarily pass through the config-save hook.

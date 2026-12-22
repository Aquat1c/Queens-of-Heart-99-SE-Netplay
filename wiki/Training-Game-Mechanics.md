# Training game mechanics

This page states how the native game (Queen of Heart '99) behaves in the places the training code models: guard,
recovery, input parsing, throws, contact mechanics, resources, positions and boxes. Everything here is a fact about the
game, not about the mod. Each section ends by naming the training feature that depends on it; the features are described
in [Training mode](Training-Mode.md) and their implementation in [Training internals](Training-Internals.md).

Terms: a "step" (or tick) is one simulated game frame. "Posture nibble" is the low part of a fighter's authored posture
byte. "Ring" is a fighter's input history ring. "Blocking" is the game's parry mechanic; the code calls it Parry.

## Actors, slots and pools

- Fighters, projectiles, spawned objects and the four striker / assist clones are all the same fighter-shaped record. A
  spawned object is a full copy of an actor, so it has its own posture byte and action id.
- Each player has a second actor slot. It is the alternate / transformed form, not a mirror or a backup. It is loaded
  only for characters that change form (Mizuho / Kanako, Kaede / Edifel, and character 25, which is cloned into it).
  For every other character it is readable memory with character byte 0xFF and no action, frame or collision records.
  Native box functions must not be called on it.
- Exactly one of a player's two forms is active. The round reset un-transforms by swapping the pointers. The alternate
  actor feeds collision and camera work only while the active actor's bind state is 2, 3 or 4. An alternate form can
  take part as its own actor (for example Kaede's prior life).
- Bind state 1 (mirror bind) makes the evaluators OR the partner's permission bits into the active actor's. What
  produces the value 1 is unmapped. The native tech evaluator ORs the partner's permission in only in one sub-state.
- Each owner also has a fixed partner / form record, initialised for four owners at round start.
- A fighter's EX owner side and its slot are different numbers. A team shares one EX record.
- Transient pools: 30 effects and 120 clones. Projectiles, clones and hit effects are separate actors; the owner
  returning to idle does not stop them.
- A pool slot is live exactly when its character / resource byte is not 0xFF. The allocator takes the first slot
  holding -1. The declared pool extent is larger than the span the allocator searches, so tail slots may be
  uninitialised.
- Freeing an actor is two steps in this order: the engine's unlink removes it from the update list, then the 0xFF
  marker frees the slot.
- Helper / partner slots hold alternate-form actors that are a permanent part of the character.
- The shared match auxiliary pool also holds stage actors. Fighter-derived entries in it are identified by exact
  pairs: character 34 with action 120 (Kaede's copied form) and character 100 with action 50 (Obj1 transition
  effects). These are freed by marker only, never unlinked.
- In a 1v1 the pointer used inside the slot-2 death branch of round adjudication is null and is dereferenced with no
  check. Slots 2 and 3 must never be written.
- Fighter table pointers and combo pools are not cleared when a match ends, only when the next one sets up.

Used by: the reset path that clears transient actors, the hitbox overlay's actor walk, and every resource writer (which
stays on slots 0 and 1). See [Training internals](Training-Internals.md).

## Action fields

- A fighter has two action domains. One field selects the resource action (the character's authored action). The other
  selects the case in the shared executable dispatcher. They can legitimately differ: the air dash actions 48 / 49
  exist in the resource field and are never dispatched under those ids. The recovery matcher gates on one field and
  the dispatcher switches on the other.
- Other per-actor fields: the next authored-frame cursor, the current duration countdown, the current local frame, the
  requested action, the immediate-transition request, and the handler lifecycle word. None of them is a universal
  "can act" predicate.
- The handler lifecycle (init / phase) word reads -1 (needs init), 0 (running), 1 (pending transition).
- A forced / result transition field other than -1 is an engine-owned interruption, not an authored move ending.
- The posture byte holds the posture nibble plus authored behaviour bits, including an armor bit. Armor lets damage
  through while suppressing the reaction transition.
- A terminal latch bit is set when the action's next-frame word reached the terminal value.
- The KO latch and the round-lost word are one field. It is set when life goes below zero. While set it blocks every
  transition commit, including the recovery results, in all three reaction handlers.
- Each actor has its own hitstop / freeze countdown. Hitstop stops the actor's clock entirely.
- The COM ownership flag is an AI-routing flag. It does not say whether a fighter can act. When a fighter is
  COM-controlled the composed input mask is not read at all, so injected input cannot influence it.

### Action ids

- Free movement is exactly 0, 26, 27, 28. Each has its own handler and belongs to no attack, guard, reaction, recovery
  or throw family. All four are actionable on the next frame. A 2 direction produces a crouch and a 4 a walk-back
  before a motion completes.
- The public names of reaction actions 21..25 and 56..58 are unresolved; control flow only proves set membership.
- Action 99 is in no recovery-eligible set.

Used by: the neutral predicate (accepts exactly the four free-movement ids on both action fields; its other clauses
equal the state the round reset installs and the idle handler maintains, and at round start at least one tested field
is non-zero; it does not prove the fighter can act next frame), the episode deny-set and the wakeup / stun detection
in [Training internals](Training-Internals.md).

## Frame records and playback

- A character action is a list of 64-byte frame records. Loading a frame writes the posture / move-gate byte, the
  permission nibble, the duration in ticks and the next-frame link onto the actor.
- Next-frame link: one value terminates the action (0xFFFE), one advances linearly (0xFFFF), anything else jumps to
  that local frame. A frame list is therefore a graph. Every move with a floor-contact landing branch has a redirect.
  The terminal edge is where a reaction or recovery ends.
- Duration 0xFFFF is a sentinel: the frame runs until a condition (for an airborne frame, the landing), not for 65535
  ticks. Attack Studio does not interpret it either, which is why it reports nonsense startup for such moves.
- Order per tick: hold decrement, state machine, frame load (only when the countdown is 0). A sample taken at the end
  of the tick sees the record that is on screen. The parked current-frame pointer names the displayed record, not the
  next one.
- The duration countdown decrements once per tick and the frame advances at zero. The permission bits of every future
  frame of the current action are therefore readable now.
- Permission nibble bits: 0x01 basic action (ordinary normals open after recovery), 0x04 and 0x08 recovery permits. In
  a guard action 0x04 is the guard-cancel window instead. For the reaction family, an effective 0x0C returns before any
  command parsing.
- A frame flag marks attack boxes live on that frame. Another frame flag bit is a landing branch (the frame can
  redirect or end on floor contact). A motion-init bit is harmless for a frame-counted prediction only when both
  authored vertical lanes are zero.
- Motion mode 2 asks floor geometry for an immediate terminal branch. A frame-counted wakeup suffix is provable only
  in mode 0.
- Five signed vertical-motion words (velocity, acceleration, jerk, tween, tween delta) are integrated before the floor
  test. All must be settled, or Y = 0 can become positive and end the knockdown early.
- The same frame record addresses the authored geometry: body, hurt, secondary and attack ranges (see Boxes).

Used by: the guard lookahead, stun-remaining and wakeup prediction, and the frame-advantage readout. A wakeup suffix
is predictable only when it is grounded, finite and unbranched, after every authored tech and landing redirect has
closed; loops, holds, bad pointers or a later recovery-permission bit make it unpredictable. See
[Training internals](Training-Internals.md).

## Order inside one step

1. A queued forced reaction is consumed at the top of the tick, before input is read. It outranks any command.
2. Guard and hit contact are resolved.
3. Each fighter is turned if the turn rule says so.
4. Input is read and recorded into the rings, normalised by the facing byte as it stands at that read. The evaluators
   run here.

- The input step saves the immediate-transition (pending) request, clears it unconditionally, runs the evaluators and
  restores it.
- Rendering happens inside the simulation step. The display list is built through the simulation body and flushed near
  its end. A step that returns early, a skipped tick or a native paused frame draws nothing, and DirectDraw keeps the
  last image.
- The offline frame limiter is a polling gate inside the match tick. The main loop calls the dispatcher again each time
  the gate answers "not yet". The completed-frame counter tells a real advance from a spin.

Used by: the guard direction re-pointing and the training hold's repaint. See
[Training internals](Training-Internals.md).

## Input history rings

Each fighter has a command child object that keeps its input history.

- Direction ring: 32 entries, each with a dwell count (frames held), and a head index kept modulo 32.
- Button ring: 16 entries with per-slot hold counts, head index modulo 16. It records changes: a press with no button
  held is a new entry. Four per-button "frames held" counters saturate at 0xFF.
- The recorder masks the composed input to the four direction bits, swaps Left and Right when the fighter's facing flag
  is 1, and inserts a new entry only when the value differs from the head. The same value only adds 1 to the head's
  dwell.
- Ring entries are therefore facing-normalised: forward and back, not world left and right. A "forward" tap lands in
  the ring as the same value whichever way the fighter faces.
- The ring stores the full four-bit direction nibble. It is history, not what the fighter is holding now.
- A latch in the command child forces the recorded direction to zero before insertion. It is set across round
  transitions. It is a live input kill switch: an injected tap during it records as neutral.

Consequences:

- A continuously held direction creates no new entry. Its entry ages and eventually falls outside every pattern
  window.
- A tap in a direction that is already held (crouch stance holds Down, guard holds Back) creates no entry either. A
  neutral step is needed first. A neutral step in front of a sequence gives a sequence that opens on an already-held
  direction its own ring entry.
- The posture the mod samples is one step old when the simulation runs. An emission that switched on the ground / air
  boundary would move the ring head on exactly the take-off and landing frames, which are the frames the matcher reads.

### The pattern matcher

One native matcher serves character commands, dashes, recovery and the mash checks.

- It walks the ring backwards from the head. On a mismatch it steps back one ring entry without advancing the pattern
  index. Entries that do not match are skipped; only their dwell is counted.
- Every mode caps the backward scan at 16 ring entries.
- The window is charged in dwell, not in entry count. Mode 0 charges max(dwell, 1) per visited entry. Mode 1 (the
  terminal branches) charges dwell only, with no +1 per entry, and tests the window at the top of each iteration,
  before the compare. Both rewind on mismatch.
- Modes 0 and 1 compare with exact equality over the full nibble. A diagonal does not match a cardinal pattern entry.
  A second direction held at the same time (guard Back during a tap of Down) makes an entry that matches no pattern,
  with no error. A pattern's zero entry needs true neutral on all four bits.
- The pattern terminator is 255.

Each pattern family has its own window: 10 frames for dashes and the terminal roll, 20 for ground and wall recovery
and the buffered jump, 30 for air recovery.

Consequences:

- A completed tap / neutral / tap stays matchable for the whole window after the input stopped and can fire with no
  new input. A stray older entry can complete a pattern early.
- Fed pure neutral after tap / neutral / tap, the matcher stops accepting when the head's dwell reaches window - 3
  (reaching the older tap costs three more entries).
- A motion walked earlier survives behind a later non-matching entry such as a guard direction, as long as everything
  from the head back through the motion totals under the window.
- A policy that changes a fighter's direction every step while a pattern is live can push the taps past the 16-entry
  scan and kill the attempt with no error.
- Character commands are matched by the same skipping matcher, so doubled motions can be misread: a doubled 236 is
  read as 623.
- A dash normal needs the dash pattern at the head and the direction together at the parse.
- The mash check uses the victim's button ring only (see Reduce).

Used by: the recovery (tech) controller, auto guard's roll avoidance, the reversal prebuffer and move triggers. See
[Training internals](Training-Internals.md).

## Button parse timing

- The button parser reads a button in two places only, on different ticks. A tap parses on the frame the
  button is released, whatever its length. A hold parses on the second frame it is held (the hold counter is compared
  against exactly 2). A one-tick press produces only the release-edge parse.
- A freshly pressed button matches neither. A press can never produce a command on the frame it is made; the earliest
  is press frame + 1.
- The direction ring is read at parse time. The normal parser picks the crouching or directional version (2A over 5A,
  6C, directional throws) from the ring head at that moment. "Down+A, then neutral" gives a standing A, because Down is
  released on the frame the button is read. The direction must still be held on the release frame.
- The command evaluator gates on two terms: the basic-action bit (0x01) and the reaction lock (0x0C). The move-gate
  byte masked with 7 gates command checks.
- Ring-matched specials need no action permission at parse time. A plain normal does.
- The response gate opens as soon as the permission byte on the playing frame allows it. Knockdown recovery frames
  allow it before the action's terminal. An input scheduled against the terminal lands one tick late: the direction
  held for the motion renders as its own action first (one tick of crouch before a 623 move), and a frame-1
  invulnerable reversal can be hit out of that crouch.
- On wakeup the transition out of the knockdown happens during a tick. A press landing one tick early is still refused
  by the permission gate at the top of the next tick, so normals never come out. Specials can still come out because
  the special matcher works from ring history.
- Pressing a button for two ticks produces both parses one tick apart, so whichever tick the permission opens on is
  covered. The first accepted parse wins; the fighter is then busy and the gate refuses the other, so there is no
  double fire.
- Timing budget: a reaction that observes readiness after a step and composes input for the next is two frames late.
  A frame-1 reversal takes two or three steps from the press.

Used by: move triggers (the executable sequence holds the direction one more step with the button up), the wakeup
reversal prebuffer and the two-tick button press. See [Training mode](Training-Mode.md) and
[Training internals](Training-Internals.md).

## Guard

### Posture and the guard action

- The guard-request routine switches on the low three bits of the defender's posture byte.

| Posture value | Needs attack permission | Guard action |
| --- | --- | --- |
| 1 (standing) | stand | 18 stand guard |
| 2 (crouching) | crouch | 19 crouch guard |
| 4 (air) | air | 20 air guard |
| 0, 3, 5, 6, 7 | - | no guard is requested on that frame |

- The same posture byte is read with two masks. Guard code and the terminal-roll / throw family mask three bits;
  manual recovery masks four. Values 9 and 0xA therefore read as standing / crouching to guard and the terminal roll
  but do not admit manual recovery (they go to a separate dash arm), and 0xC reads as air to guard but is not admitted
  by manual recovery. No single mask is correct for all consumers.
- Guard poses themselves have posture 0, so no ordinary parse can happen in them.

### Direction and facing

- Guard is decided at contact, never continuously. The direction only has to be held on frames where something can
  land. Contact accepts a guard only when the head of the direction ring is "back".
- "Back" is relative to the defender's own facing at the time the input was recorded. The game never asks which side
  the attacker is on. A hold away from the attacker but toward the facing byte is recorded as forward and blocks
  nothing.
- Because the turn runs after contact and before the input read, a guard direction composed before the turn is
  recorded as forward on a step where the game turns the defender: a meaty after a side-switching tech, a jump-in that
  lands and turns the defender, a cross-under.
- On the ground (posture 1 or 2), Back or Up-Back gives stand guard. In the air, Back, Up-Back and Down-Back all give
  air guard; Down adds nothing to an air guard. One constant Up-Back therefore guards in both postures, but Up-Back is
  also the backward jump request, and the game re-triggers a jump on ground contact while Up stays held.
- A Down still held on the landing frame is a crouch input on that frame.
- A held direction is only a request. The guard parser is free to decline it.

### Attack records and guard legality

- An attack record carries a guard-permission mask: bit 0 stand, bit 1 crouch, bit 2 air. Guard legality is this
  mask, not a geometric high / low property, and it lives in the attack record, not in the attacker's posture. A
  stand-only record is a grounded overhead. An air-only record cannot be blocked from the ground. Permission 5 means
  stand or air.
- With several simultaneous records, a posture must be legal for all of them. A defender cannot use one posture to
  block two contacts; an empty intersection is a real mixup.
- The record's reaction selector decides what kind of record it is. 0..12 are ordinary hits. 13 / 14 go to the
  attack-versus-attack reversal path, which needs both sides to be 13 / 14 and additionally attacker <= defender. 15
  is the capture / grab handshake (participant linking, throws).
- Capture records (selector 15, hitgrabs) are not guarded at all. The test is an inverted exclusion: the capture lands
  only when none of the record's permission bits overlap the victim's full state byte, and the victim escapes while any
  bit overlaps. Mechanism, polarity and tested byte all differ from an ordinary guard check. A "high blockable"
  hitgrab therefore lands on a crouching defender whether or not it guards; the answer is posture.
- One further record bit is read in exactly one place, on the continuing crouch-guard arm of collision resolution. It
  cannot start a crouch guard. It only decides whether an already-active crouch guard may continue against a record
  lacking the crouch permission bit. The condition also depends on a counter whose meaning is unresolved and must not
  be called a combo counter. 1,291 of 5,010 attack records carry the bit.
- Record addressing and the count byte: the attack record count on a frame is not always a count. 0 means no
  collision (the attacker's collision flags are cleared), 254 is an explicit no-collision return, 255 is a one-record
  probe. Never iterate 254 or 255 records.

### Blockstun, hitstun and guard cancel

- Stun is not authored. When guard or ground hitstun starts, the handler writes five pose durations into the
  character's frame table, with linear links and a terminal on the fifth. The hit resolver stamps a guard class that
  the blockstun handler switches on: 0, 1, 2 for the three ground strengths, 3 and 4 for the short special cases.

- Remaining stun = ticks left on the current frame + the durations of the following frames.
- Air guard (20) holds its last pose with the sentinel duration until landing. It has no tick count.
- A blockstring that re-enters guard re-runs the init and resets the frames. The transition into guard routinely sets
  the pending-transition word to 1.
- Guard cancel: while a guard action is active, the game opens its character-command parser when the authored frame
  exposes permission bit 0x04. Guard cancel exists only inside that window. Standing / air and crouching guards reach
  it at different points of their reaction timelines. Only the bits 0x01 / 0x08 would open the lock before the
  terminal.
- Guard accepts a transition request mid-stun (the guard cancel). Hitstun does not: a command during hitstun is held
  and dispatched at the terminal.

### Guard gauge and crush

- One gauge per slot, externally stable on 0..100. Every native increment path is gated on < 100, a guard crush
  writes exactly 100, and resets write 0. A negative value exists only transiently inside the depletion routine and is
  never observable at a pre-simulation boundary.
- It regenerates +1 every 8 match ticks up to 100, about thirteen seconds from empty at 60 fps.
- A guard crush sets a separate per-defender crush latch that forces a critical on the next hit (see Critical hits).
- The native round reset zeroes the gauge.

Used by: the dummy guard modes and guard timing (stand / crouch / air choice from the permission mask, Down-Back
versus pure Back, re-pointing Left / Right at the input read), frame advantage (stun totals), guard-cancel triggers
and the guard gauge refill. See [Training mode](Training-Mode.md) and [Training internals](Training-Internals.md).

## Requests, reactions and the command lock

- Every native path that starts an action writes the same two request fields: a matched command, a matched recovery
  (31 / 33), and guard at contact (18 / 19 / 20, guard class 3) all do.
- A request must be accepted by the current action handler. Crouch and guard handlers do not take an arbitrary
  requested action; a human's command is installed by the evaluator.
- The forced-action applier copies the queued action into the dispatch and request fields, marks the action as needing
  initialisation, consumes the queue and clears the lock. Hit resolution uses it to force a knockdown. Its facing flip
  applies only to actions 0, 14, 26 and 27.
- The command evaluator treats exactly these actions as a reaction: 25, 35, 37, 38, 56, 57, 58 and anything >= 200
  (it lists the family twice). For these, and only these, it applies an extra lock before ordinary command parsing.
- Ground hitstun 21..23 is not in that list. An ordinary hitstun response is governed by the basic-action permission
  alone.
- Action 36 is special. Its handler commits a transition only on the forced / scripted pending flag, which the command
  evaluator never sets, and it ignores the immediate-transition request entirely. It is not in the reaction list
  either, so only the basic-action bit covers it and the authored fall frames can expose that bit. A command issued
  there is ignored.
- Reaction routes: 25 / 38 / 56..58 go through the shared airborne (recoverable) reaction handler, 35 / 36 through the
  hard knockdown and pre-wall handlers, 37 through the wall handler. A natural (no-tech) wake can finish from any of
  the three.

Used by: reversal and trigger timing. Action 36 still arms a wakeup episode but can never be the frame a response
fires on. See [Training internals](Training-Internals.md).

## Manual recovery (tech)

Manual recovery is the conjunction of five things:

1. an eligible reaction action;
2. the authored per-frame permission bit: 0x04 for ground and wall, 0x08 for air (mirrored from the partner when the
   mirror bind is set);
3. a zero per-slot recovery lock;
4. the posture gate;
5. the native recovery evaluator, driving the pattern matcher, accepting a real tap / neutral / tap inside its
   window.

Holding a direction satisfies none of this: no ring transition happens, so the evaluator is not even called. The
recovery evaluator runs only when the ring head's dwell is zero (an entry was inserted this step) or on landing. The
only visible effect of a held Back is that the fighter blocks.

| Branch | Input (numpad) | Pattern | Window | Eligible actions | Result |
| --- | --- | --- | --- | --- | --- |
| Air | 22 | Down, neutral, Down | 30 | 25, 38, 56, 57, 58 | 31 |
| Ground | 88 | Up, neutral, Up | 20 | 25, 35, 38, 56, 57, 58 | 33 |
| Wall | 66 | Forward, neutral, Forward | 20 | 37 only | 33, or 34 when the previous action is 37 and the animation frame is 0 |

Gates:

- Permission: the two bits are separate gates and the wrong bit is as fatal as none. The authored bit is what opens
  the window; no timer can stand in for it.
- The ground branch also requires the air bit to be clear. With the air bit set and the lock clear, the native air arm
  either fires or jumps past the ground branch to the buffered-jump family, so the ground rows are unreachable on those
  frames. Whether frame data ever sets both bits is not known.
- Lock: one per slot, in the per-slot combat record. It is set by attack records and several special / throw paths
  during a combo and cleared only on combo teardown. It is read only inside the manual block.
- Posture: only values 1, 2 and 4 (four-bit mask) reach the manual block. Other values skip it.
- Action >= 200 is refused by all three branches: a throw cannot be teched this way.
- Action 35 is ground-eligible only. Action 37 is wall-eligible only.
- Wall: the engine converts 36 to 37 at the moment of wall contact, when the two world-space wall-contact bits (left
  wall, right wall) are non-zero. The bits are not a latch: they are zeroed every tick and set again only while the
  fighter touches the wall. A wall reaction bounces away on its first frames, so the bits read 0 for most of action 37
  while the tech is still legal. The recovery matcher never reads them. Eligibility is the action alone, in either
  corner.
- Gates every branch shares, each meaning "not eligible" rather than "missed": COM ownership, the round-transition
  direction kill, and the KO latch.
- The matcher only writes a transition request. The commit that changes the action is a later path, blocked by the KO
  latch and by the posture nibble. The matcher can accept and the transition still not happen.
- The recovery matcher is live only in air hitstun, knockdowns and wall reactions. In those states the fighter cannot
  guard, stand or throw-tech.

Traps:

- A crouching fighter contributes exactly one Down entry. That alone never completes the air pattern, but it can
  finish one once a single tap follows.
- A crouch guard that appears, disappears and reappears writes Down, neutral, Down: a blinking guard hold is an air
  tech. Causes of a blink include guard timing disarming and re-arming, a facing flip on a crossup, and a neutral step.
- A motion left in the ring can satisfy a tech pattern by accident.
- The ground tech result (33) and its wall sibling (34) are a hop whose frames read airborne until it lands, for 29 of
  the 35 character resources. Only Akari, O-Akari, Edifel, Kanako and Tiria end theirs on grounded frames. Nothing in
  the hop can be guarded. The tech ends inside the landing step: the natural-end write makes the posture grounded and
  opens the permission field before that step's input is recorded, so the first free frame is judged on the input
  composed during the hop. A guard that drops Down while airborne stand-guards that frame and a meaty low hits.

Used by: the dummy recovery setting and its controller, which counts delays in eligible steps, inserts a neutral step
first and holds true neutral afterwards; and by auto guard's first-frame crouch after a tech hop. See
[Training mode](Training-Mode.md) and [Training internals](Training-Internals.md).

### Buffered jump and the 88 spill

- After the manual block, a buffered-jump family matches Up, neutral at window 20 and requests action 17 (family 15 /
  16 / 17) when a flag nibble on the fighter is set.
- A completed ground-recovery input satisfies it. Because the matcher skips mismatches, the pattern stays matchable
  after Up is released; only accumulated neutral dwell on the ring head retires it. Holding true neutral on both axes
  after the taps is the only full mitigation.

## Knockdown roll (terminal branch)

- On a grounded reaction frame with the terminal latch set, a ring head of exactly Forward or exactly Back runs the
  matcher in mode 1 for X, neutral, X within 10 frames and requests action 13 (forward) or 14 (back). This is the
  double-tap roll out of a knockdown.
- Eligible actions: 25, 35, 37, 38, 56, 57, 58 or anything >= 200. The branch sits above the manual block and its skip
  condition is "action not in the set and action < 200", so a throw reception falls through into it: a throw cannot
  be teched, but the roll can be taken out of one.
- Posture gate: three-bit value 1 or 2, grounded only. Values 9 and 0xA read as 1 and 2 and are admitted; 4 is
  rejected; 3 is admitted by neither family.
- It does not read the recovery lock or the permission byte.
- The check runs on every step that inserts a ring entry, and on landing.
- With no neutral anywhere in the ring there is no roll: a guard that only changes posture cannot roll.
- Taps in between (neutral, Down, neutral, Down) do not protect, because mismatches are skipped.
- The same shape spread over 10 frames of dwell is too old. A Back held through the neutral's window still matches
  while young and stops when the dwell sum reaches the window.
- Down-Back at the head avoids it: the branch never looks at that head, and Down-Back is still an air guard and a
  crouch guard.
- A guarding fighter can trigger the roll by accident. Guard supplies two Back entries (pure Back in the air) and
  anything that writes one neutral between them supplies the rest. A short bounce keeps the pattern inside 10 frames
  (1 + 3 frames in the observed case). It shows as teching on the second landing, on characters whose knockdowns
  bounce low (Akari, O-Akari, Serio).
- Nothing but the recorder writes the ring between the pre-step boundary and this check, so the outcome can be
  predicted exactly by applying the recorder's insert rule and then the matcher.

Used by: auto guard, which predicts the roll and holds Down-Back instead of pure Back. See
[Training internals](Training-Internals.md).

## Reversals and guard

- A motion can be walked early and the guard direction resumed after it: the ring keeps the motion and the matcher
  skips the guard entry.
- The walk itself still takes three or four frames in which the fighter holds Down or Down-Forward instead of Back. A
  hit landing there is not guarded.
- A knocked-down fighter cannot guard, so the walk costs nothing on wakeup and the reversal lands on the first free
  frame (seen from actions 35, 38 and 58).

Used by: the reversal prebuffer. See [Training internals](Training-Internals.md).

## Throws

- A throw request is action 70. An installed throw puts the victim in the reception band (action 200 and above).
- A throw reception does not lead to a knockdown. It holds the victim on one authored frame with a counter running
  down from 999 and ends straight into a free action.
- The >= 200 bound alone is only a defensive-state observation. Exact throw contact is proven by the dispatcher family
  and the paired actor, so unused or scripted values in that band do not prove a throw.
- Unteched throws go through the reception dispatcher actions and need not call the tech evaluator.
- Throw tech is decided by the game's own input-driven throw-response evaluator, not by a directional
  pattern after capture. The input is Back + C, and the button ring head must be exactly C alone: any other button held
  in the same word (for example D) prevents the escape with no error. A neutral victim may never enter the evaluator.
- The verdict is a latch bit on the fighter, consumed by the throw handler before it enters action 73. An accepted
  tech turns the reception into 73, possibly in the same step.
- The thrower sits in 70, then 72 after a tech. Both are paired, non-actionable holds with no authored terminal frame.
  The release is the first non-forced exit.
- Processing order exposes one intermediate state during a tech: the evaluator changes the thrower's dispatch action
  to 72 before the thrower's own handler advances the resource action from 70. The (resource, dispatch) tuples (70,70),
  (70,72) and (72,72) are all the same non-actionable paired-throw path. The only forward transitions are (70,70) to
  (70,72) or (72,72), and (70,72) to (72,72).
- A throw join owns more than the two actions: the accepted victim stored on the thrower, an init status cleared on
  release, a field the holder zeroes when handing the victim back, a struggle counter and the ceiling it was rolled
  against, and a throw-eligibility gate cleared on release. The engine's release path clears all of them; a forced
  idle clears none.
- The struggle escape is the mash check in mode 0 (state advances, two character mash commands).
- The throw install routine differs between the November and December builds.

Used by: the throw tech setting, throw episodes in the combat tools, and the reset path that must break a live join.
See [Training mode](Training-Mode.md) and [Training internals](Training-Internals.md).

## Contact mechanics

The hit resolver owns the whitelists and the precedence between these mechanics. It tries Blocking first and reaches
the guarded-contact path, where Faultless Defence lives, only if the Blocking did not take. A legal Blocking wins
outright and spends no Faultless meter.

### Blocking (parry)

- Whitelist: Saori (id 0), Aoi, LF'97 Aoi, Azusa, Ayaka, Rapid Ayaka (31). This is larger than the "five characters"
  of community documentation. Saori and Rapid Ayaka have Blocking and no Faultless Defence.
- Gates checked before the input matcher is consulted: posture (posture bit 8 set and the low three bits equal to 1,
  both required), the attack record's stand-guard permission bit, and one attacker / action pair that is excluded
  outright.
- The resolver calls the guard matcher with a mode. An odd mode is the Blocking-enabled request; four other call sites
  use even modes for ordinary guard.
- On success the matcher writes the fighter's action request and pending-transition fields and returns 2. A result of
  2 without those writes leaves the resolver marking a Blocking for an action request that was never made.

### Faultless Defence

- Lives on the guarded-contact path only, for whitelisted actors only.
- The native detector returns a character family mode that the resolver consumes. It is not a boolean and not "which
  button was pressed". The wrong mode gives a mode the character does not have.

- The detector's table is broader than the resolver's whitelist; the resolver calls it only for whitelisted actors.
  Ids 34 and 35 are partner actors, not selectable characters. They are whitelisted because they are the actors that
  take the contact for Kaede and Mizuho. Kanako has Faultless Defence and no Blocking.
- Meter gate: the EX fraction must be strictly greater than 6 (exactly 6 refuses); 6 are spent, and the
  guarded-contact path later grants +1. The gate reads the EX owner's fraction, not the fighter slot's. The canonical
  full meter (9 stocks, fraction 0) cannot pay it.

### Critical hits

- The damage scaler picks its random-critical divisor from the defender's combo count plus one (the hit about to
  land): hits 1..8 use 32, hits 9..16 use 8, hit 17 and later use 4. Chances are 1/32, 1/8 and 1/4.
- If the draw is 0 modulo the divisor, damage is doubled (an integer scale) and the critical flag is set. The draw comes from the game RNG.
- A guard crush sets a per-defender latch that forces a critical on its own. The scaler consumes the latch.
- The latch and the random roll can stack, giving roughly x4.

### Reduce

- The hit resolver asks the mash detector (in mode 1) about the victim's recent button ring, per victim
  and per hit. At least 4 button edges within 10 frames returns 2 and the hit lands at 70%. Within 25 frames returns 1
  and it lands at 90%. Otherwise 0, full damage.
- The resolver applies the 70 / 90 arithmetic itself, with a floor of one damage.

Used by: the contact policy settings (Faultless Defence, Blocking, critical, Reduce), which must hand the resolver the
native return values, including the family mode and the Blocking request writes. See
[Training mode](Training-Mode.md) and [Training internals](Training-Internals.md).

## Combos and the per-slot combat record

- One record per slot, cleared as a block at round reset and on combo teardown. It holds a combo-participation bitmask
  (bit 0 active object, bit 1 mirror), the crush latch, the guard gauge, the combo hit count, a phase latch of unproven
  meaning, and the recovery lock.
- The combo hit count is what damage proration and the critical ladder read. The guard resolver is the one damage
  caller that never calls the combo accumulator, so chip damage is not a combo hit.
- Combo accumulators are per owner side, indexed by the victim's owner byte, and include a last-combo snapshot that
  survives the combo ending. Match records are per owner side, indexed by the attacker's owner side.
- The engine ends a combo from its reaction handlers. The teardown clears the actor's participation bit, and when no
  participant is left it zeroes the hit count, the recovery words and the scaling / proration block.
- A forced transition to idle does not visit the teardown, so hit count and scaling survive it.
- The record keeps one participation bit per form. An inactive alternate form's bit can hold the combo open.
- Clearing the recovery lock in isolation would manufacture a recovery eligibility the game never granted. Inside the
  teardown it is part of ending the combo.

Used by: the reset and position restore paths, and the combo readout. See [Training internals](Training-Internals.md).

## Life

- Maximum life = 9200 x (life level + 1), where the life level is a word in the active config record. The game
  computes it in int32 with no overflow guard.
- A life record has four components: current, reserve, pending damage and a settle timer. Effective life = current +
  reserve - pending damage. The death test evaluates effective life.
- Settlement moves the reserve into current, subtracts pending damage after the timer counts down, and caps current at
  the maximum. It is plain int32 arithmetic with no guards. It skips the reserve transfer at reserve 0 and the
  subtraction at pending 0, and the cap does not trip at exactly the maximum. So (max, 0, 0, 0) is a fixed point.
- Round setup puts the maximum in reserve, and the reserve drains into current at round start.
- A native death test can read an intermediate low state as lethal.
- The damage routine skips every mutation when the victim's completion field is already set, and returns that field.
  It has five callers. Two pass the victim's cached attacker field instead of the attacker's slot. One passes an
  unmasked cause dword.

Used by: the life refill and the endless-round damage floor, under which effective life never goes negative and zero
is a legitimate endpoint. See [Training mode](Training-Mode.md) and [Training internals](Training-Internals.md).

## EX meter

- Per owner: completed stocks 0..9 (the only field an activation tests), fractional progress 0..53, four per-slot
  pending reservation lanes, and a spend-animation state with its timer.
- The canonical full state is 9 stocks with fraction 0. Any mutating call at 9 stocks forces the fraction to zero; 9
  stocks with a non-zero fraction is a state the game never produces.
- An EX activation is granted first and debited afterwards. A negative pending lane becomes spend state -1 (single
  stock) or -2 (multi stock), and the stock is removed later, at animation timer 48, through the pending lanes. Zeroing
  a lane or writing stocks in that window makes an already-granted super free.
- Spend state 1 is the gain animation. It only decrements its own timer.
- The native round reset preserves stocks and fraction.

Used by: the EX refill and the charge-fraction command, which must not write during a spend. See
[Training internals](Training-Internals.md).

## Round start, positions, facing and camera

- The native round reset is not a placement helper. It refills both life bars to the maximum, wipes every actor,
  clears the projectile / effect arrays, rebuilds all four per-frame history copies and re-runs the intro. It moves
  round-state fields the training invariants compare.
- Round start writes fixed camera-relative anchors with no geometry check: P1 = camera - 32, P2 = camera + 96. With
  the initial camera X of 96 that is P1 64 and P2 192: a fixed 128 anchor gap for every matchup, with the anchor
  midpoint 32 right of the camera.
- A fighter's anchor is the sprite origin, not the box centre or the silhouette centre. Collision records are
  sprite-local. The box is facing-specific: a facing-1 box is the facing-0 box mirrored, [l, r] becoming
  [255 - r, 255 - l]. Example: character 0's neutral pushbox is [105, 135] for facing 0 and [120, 150] for facing 1.
  The drawn pair therefore sits roughly 128 px right of the anchor midpoint.
- The visible window is 320 wide. A camera seeded from the visual midpoint (bias 160) is about 128 px too far left and
  the game slews it back. The camera update reads a previous / parity pair as well as the live X.
- The game does not require collision boxes to be apart. Every simulated frame the separation pass
  splits any box intersection and writes both anchors until the boxes no longer intersect. Overlapping pairs are
  ordinary engine input. The pass picks its push direction from the two box centres, so a crossed pair is pushed
  further into the swapped arrangement.
- The facing rule turns a fighter only in grounded neutral states and only when the centres of the
  per-frame body boxes cross. It compares box centres, not origins or edges; no anchor X comparison agrees with it.
- The two fighters of a facing pair carry centre offsets of opposite sign. Placed close enough, the centres come out in
  the opposite order to the origins: the engine turns both fighters, the turn re-mirrors the boxes and inverts the
  centres again, and it never converges. It shows as both fighters alternating the turn action (29) forever, with one
  fighter's X jumping between two values, because each turn also applies a mirror correction to world X.
- Stability condition for a left / right pair: 2 x separation > (left.left + left.right) - (right.left + right.right).
  For symmetric boxes the right side is about 0 and the floor is 1.

Used by: the position presets, saved positions and the round-start reset, which reproduce the anchor bias and refuse
or widen unstable pairs. See [Training mode](Training-Mode.md) and [Training internals](Training-Internals.md).

## Boxes, the active latch and clashes

- A frame has four authored box ranges: body (pushbox), hurt, secondary (clash) and attack. Body, hurt and secondary
  are 8-byte records in one array; attack records are 24 bytes.
- Count rule for body, hurt and secondary: 0 none, 1..253 literal, 254 explicit no-collision, 255 a one-record probe.
- On the attack list the clash predicate treats a count of 0 or >= 254 as "no attack geometry on this frame". It
  abandons the attack array and resolves the attacker through the secondary list instead.
- The clash predicate resolves the defender through the secondary list on every clash. 1,452 authored
  frames across 36 of 37 shipped resources carry a live secondary range.
- Contact flags on the actor: bit 0 is the attack-active latch, bit 1 is set whenever the frame's secondary count is
  non-zero, 0x10 hit, 0x20 clash / paired, 0x40 guard. The command parser reads the hit / clash / guard bits.
- The active latch is not the frame byte. A frame bit is only a set signal: the actor tick reads it and sets the
  latch, which stays set while later frames keep using attack records without repeating the bit. Collision processing
  clears it separately. Sampling the frame bit reports every active frame after the first as inert (Rina 2B frame 3,
  Rina 5C frame 5).
- The clash predicate tests the latch before anything else. An attack record without the latch cannot connect.
- On a resolved clash the game sets the clash bit on both actors.
- The contact-midpoint global is the intersection centre, but the effect spawner subtracts the camera scroll where the
  box renderer adds it, so its Y convention is not consistent between consumers.
- Reaction selectors measured on moves reported for early clashes (Rina 2B, Yuki 2B, Shiho 5C, Shiho 2C, Kotone 2B,
  Rina 66C) are all ordinary hits. The selector does not explain an early clash; the secondary list does.

### The game's own box display (F7)

- A flag byte toggled by F7 enables it. The gate is "== 1" exactly; any other non-zero value disables it.
- The frame function calls the box renderer four times per fighter with a category selector, and once
  per live slot over the 120-entry clone pool. It draws nothing for partner slots. Each box becomes four 1-pixel filled
  rects appended to a display list with capacity 300. The boxes go into the same display list as the sprites inside the
  tick, so the display has no phase error.
- The five append sites are an unconditional "if count < 300" with no else, and the pool is emitted last, so
  projectile boxes vanish first.
- Palette (a six-entry table stored B, G, R, X): category 0 blue (body / pushbox), 1 green (hurt), 2 red (hurt again),
  3 cyan (attack). A white entry is loaded and never used. Reading the table as RGB is the origin of "collision boxes
  are yellow".
- Category 2 is the same code path as category 1 with only the colour changed, appended first and painted last. Every
  hurt box is drawn twice, the red copy is invisible, and half the 300-record budget goes on it.
- Category 0 also draws a one-pixel full-height axis line at the body box's horizontal centre.

What it gets wrong:

1. It never reads the secondary list, which decides clashes.
2. It draws attack boxes without testing the active latch. 556 authored action-frames show an attack box that cannot
   connect. Example: Kotone's Psycho Barrier (action 152) has its secondary box up from frame 1, visibly overlapping on
   frames 3-4, while the hit registers on frame 5.
3. Pool actors (projectiles, helpers, partners) get only the attack pass, though they are hittable.
4. Sentinels: body count 0 is forced to 1 (9,179 frames draw a phantom box), body 255 likewise (482 frames), and hurt
   counts >= 254 are not special-cased, so it iterates 254 or 255 records past the action's range.

### Screen space

- The game draws its whole frame into a 320x240 surface and scale-blits it to the window. Its box display list is in
  320x240 space.
- Camera scroll is an X word (initial 96) and a Y word (initial 0), plus a float Y shift the sprite path also adds.
  Sprite screen position is truncated toward zero.

Used by: the training hitbox overlay, which reads the latch, draws the secondary list and applies the engine's count
rule. See [Training mode](Training-Mode.md) and [Training internals](Training-Internals.md).

## Developer keys and pause

- The native hidden-command scanner latches F2..F9, F11, F12 and Delete. F1 is not among them. F10 is dead.
- F6 is the whole native round reset (see Round start).
- F4 flips a broad flag: settled damage evaporates, every owner gets +1 EX fraction every tick, and five resource
  checks pass as if stocks were available. Its toggle is not behind the ExtraFunctionEnable gate.
- F2 / F3 hand a fighter to the COM.
- The F12 / Delete block writes the freeze byte.
- The native F8 / F9 edges and the native pause byte also mutate state.
- A native paused frame draws nothing; the last image stays on screen.

Used by: training suppresses all of these edges, because each mutates state its step invariants assert on and letting
one through freezes training closed. Training has its own hold instead of the native pause. See
[Training internals](Training-Internals.md).

## Action catalog concepts

The generated catalog in the training code is a classification of native facts. What it encodes about the game:

- Character resource ids: 0..33 follow the selectable-character resource order; 34 is Edifel; 35 aliases Kanako's
  resource (Mizuho's partner); 36 aliases Comic Serika's resource (the clone). That is 37 ids over 35 distinct
  resources, each with 256 action cells.
- Live partner / form ids map to a selectable command owner: 34 to Kaede, 35 to Mizuho, 36 to Comic Serika. A command
  belongs to the owner, not to whichever actor resource is visible.
- The dispatch family describes the native dispatcher's switch on the dispatch value, not the resource action. Only the
  exact dispatcher cases belong to the reception family; other values >= 200 are not folded in.
- The two supported game builds classify every cell identically, but their resources do not have identical timings.
  Exit evidence is therefore structural and holds no frame counts.
- Unknown states stay unknown. Permissions cannot be inferred from numeric ranges.
- Kaede's paired-fighter substitutions use a non-contact selector (the alternate-actor mode).

The catalog's API, generator and ABI handshake are described in [Training internals](Training-Internals.md).

## Other native facts

- Sound duplicate endpoints are 0..63. Base buffers 0 / 1 are BGM; 2..255 are transient voice / SFX.
- Character select: the selector advances from slot 0 to slot 1 after P1 confirms. One physical confirm can be consumed
  by both selectors in the same outer-loop call if P2 is active.

## Where the code is

| File | What it holds for this page |
| --- | --- |
| [TrainingTypes.h](../src/training/TrainingTypes.h) | Guard permission bits, posture classes, recovery branch names, life / EX / guard gauge ranges and plans. |
| [TrainingDummy.h](../src/training/TrainingDummy.h), [TrainingDummy.cpp](../src/training/TrainingDummy.cpp) | Guard posture choice from the permission mask and posture nibble. |
| [TrainingGuardTiming.h](../src/training/TrainingGuardTiming.h) | When the dummy guards; relies on guard being decided at contact. |
| [TrainingRecovery.h](../src/training/TrainingRecovery.h), [TrainingRecovery.cpp](../src/training/TrainingRecovery.cpp) | Model of the manual-recovery and terminal-roll conditions, ring insert rule and matcher port. |
| [NativeRecoveryQualification.h](../src/training/NativeRecoveryQualification.h), [NativeRecoveryQualification.cpp](../src/training/NativeRecoveryQualification.cpp) | Qualification of the native recovery evaluator. |
| [TrainingCombatTools.h](../src/training/TrainingCombatTools.h), [TrainingCombatTools.cpp](../src/training/TrainingCombatTools.cpp) | Reaction families, throw tuples, wakeup and stun episodes, frame advantage. |
| [TrainingContactPolicies.h](../src/training/TrainingContactPolicies.h) | Faultless Defence, Blocking, critical and Reduce models. |
| [TrainingActionCatalog.h](../src/training/TrainingActionCatalog.h), [TrainingActionCatalog.cpp](../src/training/TrainingActionCatalog.cpp) | Action and dispatch families, character id mapping, move sequences. |
| [TrainingPositions.h](../src/training/TrainingPositions.h), [TrainingPositions.cpp](../src/training/TrainingPositions.cpp) | Round-start anchors, box mirroring, the facing stability condition. |
| [TrainingResources.h](../src/training/TrainingResources.h), [TrainingResources.cpp](../src/training/TrainingResources.cpp) | Life settlement fixed point, guard gauge and EX rules, the neutral predicate. |
| [TrainingHitboxOverlay.h](../src/training/TrainingHitboxOverlay.h) | Box categories, count rule, active latch, the faults of the native F7 display. |
| [TrainingInput.h](../src/training/TrainingInput.h), [TrainingMacros.h](../src/training/TrainingMacros.h) | Input composition that depends on parse timing and the ring rules. |
| [TrainingGameIntegration.inl](../src/training/TrainingGameIntegration.inl) | Readers of the native fields: rings, frame records, attack records, stun durations, pools, developer-key suppression. |


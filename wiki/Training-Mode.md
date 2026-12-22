# Training mode

Training mode is the offline practice product: a controllable dummy, recording and playback, savestates, position
resets, resource control, frame-advantage and damage readouts, a hitbox overlay and an input viewer. This page
describes what a player or tester sees: every setting, its values and default, and the limits and edge cases that
look like bugs if you do not know them. How it is built is in [Training internals](Training-Internals.md); how the
native game mechanics work is in [Training game mechanics](Training-Game-Mechanics.md).

## Terms

| Term | Meaning |
|---|---|
| Step | One admitted simulation frame. Paused frames and frames held by the menu are not steps. All delays, windows and lifetimes on this page count steps. |
| Dummy | A role, not a side. By default P2. Player swap moves the role to P1. |
| Away | The direction pointing away from the attacker for the guarding fighter; the guard direction. |
| Free | Standing and able to act. |
| Stunned | In hitstun, blockstun or knockdown. |
| Blocking | The game's parry mechanic. The code calls it Parry. |
| Faultless Defence | The guard that spends EX fraction on a guarded contact. |
| Generated move | One character-specific move from the dummy's move list, entered as a command by the mod. |
| Training generation | One armed training session. A return to character select or a new arm starts a new one. A native round transition does not. |

## Session scope and what resets

- Every player-facing setting returns to its default when training is armed and again when the session returns to
  character select. Both paths use one shared list. This includes the F4/F5 resource presets, the EX restore target,
  the contact options, the automatic resource policies, and the auto-start after reset/load (the setting and any
  unspent request).
- The menu shows what the runtime holds, not a local mirror.
- A return to character select also clears the recording slots, puts the dummy role back on P2, discards the learned
  reversal timing corrections (they were measured against one character in one situation), and clears the input
  viewer, which shows nothing until the first step of the new match.
- A latched one-shot refill request does not carry into the next match.
- A native round transition (the game leaves the match scene briefly between rounds) is not a new training generation.
  A delayed response, a pending throw decision and an unfinished frame-advantage measurement from the previous round
  are dropped. Recordings stay available; only a recording or playback in flight is stopped.
- Rounds are endless: a damage floor keeps effective life non-negative, and the timer mode prevents time-over.
- A setting whose native hook did not qualify at install is refused, not stored and ignored. One contact option can be
  unavailable on a build without taking the others, or training, down.

## Hotkeys

Training hotkeys are local control keys. They never enter the game's fight input and never appear in the input
viewer. [TrainingTypes.h](../src/training/TrainingTypes.h) owns only the 16 semantic actions; the
physical keys come from the shared mode controls
([ModeControlPolicy.cpp](../src/input/ModeControlPolicy.cpp)), which is also what the launcher's
Controls page edits, so the runtime defaults and the binding editor cannot drift apart. Every binding can be changed
there. See [Input](Input.md).

| Action | Default key | What it does |
|---|---|---|
| ResetPosition | 1 | Reset to a position preset chosen by the direction held (see Position reset) |
| SaveState | 2 | Save into the selected slot |
| LoadState | 3 | Load the selected slot |
| RecordStop | 4 | Record key: place, capture, stop |
| PlayStop | 5 | Play or stop playback |
| PreviousSlot | 6 | Previous slot |
| NextSlot | 7 | Next slot |
| TogglePause | 8, F8 | Toggle the user pause |
| FrameStep | 9, F9 | Pause, then advance one step per press |
| ReturnToCharacterSelect | F1 | Return to character select |
| CycleDummyStance | F2 | Stand, Crouch, Jump, Stand |
| CycleGuardMode | F3 | Next released guard mode |
| RefillAll | F4 | Tap: toggle the Restore-all preset. Hold: pin the meter (see Resources) |
| ChargeExFraction | F5 | Hold: charge the EX fraction |
| ResetPositionRoundStart | F6 | Reset to the round-start preset, direction modifier ignored |
| ToggleHitboxes | F7 | Hitbox display on/off |

Rules that apply to all of them:

- Every hotkey except the held behaviour of F4 and F5 fires on a strictly rising edge. One physical press is one
  action. Holding never repeats, however long the key is held; it must be released before the next press counts. This
  includes frame step, which never free-runs.
- F4 and F5 are the two level (held) actions. F4 has both an edge (tap) and a level (hold) behaviour.
- Hotkeys are read on every frame, including frames on which the simulation is held, so save, load, reset, the hitbox
  toggle and frame step work while paused.
- A held hotkey does not pin the fighters at neutral.
- Opening the menu disarms the hotkeys. A key still down when the runtime re-arms (menu closed, session start) is
  ignored until released; if nothing is held, the very next press counts.
- Order within one frame: F1 is checked first, and when it succeeds nothing else in that frame runs (if it is rejected
  nothing changed, so the frame's other presses still run). Reset position has priority over every remaining hotkey in
  the same frame, because it replaces both character timelines. Slot selection is processed before save and load, so
  "previous slot, then load" pressed together behaves as pressed.
- F1 is the same transaction as the menu's "Return to Character Select" button; there is no second way out of a match.
  It takes no direction modifier. Returning while recording discards the in-progress recording, and the message says
  "recording" so the player is told.
- One slot number drives both the savestate slot and the recording slot.
- The debug panel and the recovery debugger have no hotkey. A menu checkbox is the only way to raise them. (Number key
  4 is the Record key.)
- Only ResetPosition reads a direction modifier.

The game's own developer F-keys (F2/F3 CPU control, F4 refill, F5 back to character select, F6 round reset, F7
hitboxes, F8/F9 step/pause, F12 freeze, Delete) are suppressed in training, and the game's extra-function switch is
not armed. The same physical keys are read by training's own keyboard worker and run training's own operations, so
each key has one producer and fires once per press.

## Input feel after an operation

- After a load, a position reset or a record toggle the fight controls answer immediately. The player does not have to
  release the stick first.
- The step the operation lands on is neutral for both fighters. The next step answers whatever is still held.
- The direction that chose a reset preset belongs to the chord. It is held back for as long as it stays held, not for
  a fixed number of steps, so the fighter does not walk the moment the reset lands. Once released, pressing it again
  is a real press. Only the consumed direction is held back: a reset taken with Down held keeps Left alive. A load
  consumes no fight input, so nothing is held back.
- Loading a state is an operation, not a new session: whatever is held stays held.
- A session start is different: whatever is held then is ignored until fully released, so a held button never arrives
  as a press nobody made.
- After the menu closes, fight input re-arms only after two real neutral reads of the physical device.

## Pause, frame step and the menu hold

Training has its own simulation hold. It never touches the game's native pause. The hold is a set of reasons (user
pause, menu open, and others); zero reasons means running.

- Pause toggles only the user-pause reason.
- Frame step implies pause: pressed while running it stops the match on this frame; each later press releases exactly
  one step. Outside the menu the frame-step key sets the pause and never toggles it, so holding it cannot resume.
- Opening the menu adds a reason; it is not a second pause. Pausing while the menu is open, or opening the menu while
  paused, leaves the game paused when the menu closes. Opening and closing the menu while running leaves it running.
  Neither transition grants or consumes a step credit.
- A step credit releases one step whichever reasons hold the game, so a combo can be stepped through with the menu
  open. A step taken under a menu-only hold does not create a user pause: closing the menu resumes unless the player
  had paused before.
- At most one step credit exists. Several presses within one frame release one step, not a burst later. Toggling pause
  or resuming discards an unspent credit.
- While held, the screen keeps being presented and repainted, so the menu and the input viewer stay visible and
  animated over the frozen picture.
- The status line is chosen by hold reason:

| Hold reasons | Status line |
|---|---|
| User pause and menu | "Paused (menu open) -- still paused when the menu closes" |
| Menu only | "Held: the training menu is open" |
| User pause only | "Paused: press 9 to step one frame, 8 to resume" |

  The menu-only line does not promise a key, because the menu owns the keyboard there.
- While the menu is open the player's and the recording's inputs are neutral, but the dummy still holds its configured
  guard or stance. The dummy keeps blocking while you read the menu, on a frame-stepped frame with the menu open, and
  through the re-arm frames after the menu closes.
- Recovery (tech) never fires while the menu is open, even on a frame step: the step is admitted but the menu still
  captures input on it. Frame-stepping through a knockdown with the panel open cannot produce a recovery.

## Player swap

| Value | Meaning |
|---|---|
| 0 (default) | P2 is the dummy; your device drives P1 |
| 1 | P1 is the dummy; your device drives P2 |

- Swap exchanges the roles and the devices, not the fighters. The dummy role (blocks, techs, reverses, is what a
  recording records) moves to the other fighter; your stick drives the fighter you play, and a second local device
  drives the other one.
- Position presets, the status record and hitbox pairs always mean the left and right fighter. Swapping moves nobody.
  Menus use the swap readout to label rows with the side they actually affect.
- Swap is refused while a recording or playback owns a lane. It is refused, not deferred: exchanging roles mid-macro
  would leave half a recording on each fighter.
- After a swap all per-fighter state starts again: guard timing (its window counts that dummy's hits) and both
  recovery controllers.
- Under a swap a recording stores the dummy's lane, never the literal P2 lane.

### Which fighter the dummy settings act on

The dummy settings (guard mode, guard timing, stance, throw tech, recovery) act on the fighter you are not driving.
Normally that is the dummy. While a recording is being made your stick drives the dummy, so for the whole recording
the settings move onto your own fighter. Combos are therefore recorded against something that can block, crouch and
tech.

- During a recording the guarding fighter blocks by its own facing, posture and attacker.
- Guard timing counts hits and blocks on the fighter the settings currently act on; the dummy's own blocks are not
  counted during a recording.
- Throw tech follows the same rule: the chance decides whether a tech happens, the role rule decides who techs.
- Recovery also runs on your own fighter during a recording, with the same settings. The guard is stood down in the
  states where the native recovery matcher is live (air hitstun, knockdowns, wall reactions), because a blinking guard
  hold would read as an air tech. This also protects the configured recovery delay.
- Nothing of this enters the slot: a recording stores exactly what you pressed, with no guard bit, stance or tech.

## Dummy stance

| Value | Behaviour |
|---|---|
| Stand (default) | Holds nothing and owns nothing |
| Crouch | Holds Down |
| Jump | Holds Up. The game re-triggers a jump on landing while Up stays held, so the dummy jumps continuously with no timer |

- The cycle key visits Stand, Crouch, Jump, Stand.
- The stance is pure held input. Nothing is written into the character.
- Stance claims the vertical axis only. A direction held on the other axis is left alone.
- Stand is the "no opinion" value, so a recording played back without a guard mode keeps its own crouches and jumps.
- Any guard mode other than Off fully suppresses the stance, because a guard mode owns both direction axes. "Jump
  stance plus guard" does not exist; use the Air guard mode. Jump is for a dummy that is not guarding.
- If the guard mode cannot reach a verdict on a step (unreadable posture), or guard timing has the guard disarmed, the
  stance applies on that step as if no guard mode were selected.
- Stance and tech settings are never written into a recording slot.

## Guard modes

The guard mode decides how the dummy blocks. Menu order: Off, All, Adaptive, Stand, Crouch, Air.

| Menu label | Code name (value) | Held input |
|---|---|---|
| Off | Off (0) | Nothing |
| All | AutoRecord (6) | Away always; on the ground crouch guard by default, stand guard when the active attack demands it; in the air away only |
| Adaptive | AutoHeuristic (4) | Away always; crouch guard against a grounded attacker, stand guard against an airborne one; in the air away only |
| Stand | AlwaysStand (2) | Away in every posture |
| Crouch | AlwaysCrouch (3) | Away + Down on the ground; away only in the air |
| Air | AlwaysAir (5) | Up-back in every posture |
| (not offered) | Auto (1) | Unreleased predictor; selecting it is refused |

- The cycle key visits only released modes, in enum order: Off, Stand, Crouch, Adaptive, Air, All, Off. The list is
  derived from the release gate, not hardcoded, so the unreleased Auto can never be reached by cycling (cycling from it
  lands on a released mode) and a future mode cannot leak in.
- A change of guard mode does not turn on the CPU opponent; nothing else about the dummy changes.
- An airborne dummy under any mode except Air holds away only, never Down. Down does nothing for an air guard and
  would become a crouch input on the landing frame.
- Guard direction follows the guarding fighter's own facing; a flipped facing flips "away" and nothing else.

- Stand: Really stands. A Down held on the dummy's lane does not turn it into crouch guard, because the mode owns the
  vertical axis while holding nothing on it.

- Crouch: Down-back on the ground, away alone in the air.

- Air: The only mode that puts a guarding dummy in the air. Up-back is both a backward jump request and a legal guard on
  the ground and in the air, so the dummy jumps by itself and blocks on the way up, at the apex, on the way down and
  on the landing frame, with no unguarded window. It jumps again on every landing. The stated cost, shown in the
  menu, is that the dummy retreats. It exists because every other mode takes both axes, so the Jump stance is
  suppressed whenever guarding is on and air block could otherwise never be seen.

- Adaptive (AutoHeuristic): A posture rule, not a real blocker, and the menu says so; it must never be labelled "Auto". It reads the
  attacker's already-loaded posture, the same information a human has, and predicts nothing. Grounded attacker:
  crouch guard (the default, because it covers everything stand guard does plus lows). Every readable attacker actor
  airborne: stand guard. Main and alternate-form actor disagree: crouch guard. No readable attacker: still away +
  Down, because holding back costs nothing and waiting for a threat would make the guard one step late. Blind spots
  the menu states: grounded overheads are guarded low, special attack-record types, throws, projectiles and helper
  actors are not considered (only the attacker's main actor and its alternate-form actor are looked at), and it
  decides on the state at the end of the previous step, so a posture change on the contact frame is judged on stale
  information.

- All (AutoRecord): Reads the attack records that are active and picks the posture from them. Cases:

  1. Grounded, nothing active: crouch guard is held anyway.
  2. Grounded, a low (crouch-only): the default already blocks it.
  3. Grounded, an overhead (stand-only or stand-or-air): Down is dropped, the dummy stands and blocks.
  4. Grounded, a mid: stays crouching.
  5. Airborne: away alone. No Up, so the dummy does not re-jump on every landing and stays airborne only as long as
     the air exchange lasts.
  6. Landing: from the step posture becomes grounded the emission is the real ground guard. Away never drops; only
     the secondary axis moves.
  7. Two simultaneous records whose legal guard sets do not intersect: reported as an unblockable mixup. The sets are
     never merged into "either".
  8. Air-only permission against a grounded dummy: not blockable from the ground; reported.
  9. A record whose layout did not validate: falls back to the grounded default and is counted. It never falls back
     to a guessed permission.
  10. Unreadable defender posture: no verdict (the stance applies).

  It looks ahead in the attacker's move so the dummy is in the right posture before the hitbox exists; the mechanism
  and its budget are in [Training internals](Training-Internals.md). Capture (grab) records are never called high or
  low; the only thing taken from them is which posture keeps the dummy out of the grab. A stand-avoidable capture
  makes the dummy stand even when no ordinary record asked for it; a crouch-avoidable one leaves the default alone.
  The capture set is intersected with the ordinary guard set: the posture must both guard the normal and stay out of
  the grab, and if none does, it is a real mixup and is reported. Blind spots the menu states: projectiles, helper
  actors and spawned objects are not scanned (only the pressuring side's primary fighter and its alternate-form
  actor), there is no exact-contact hook, and an attack that becomes active later in the same step is read one step
  late.

What stays unblocked on purpose in every mode: zero-permission attacks, air-only attacks against a grounded dummy,
throws, unknown special paths, and true mixups.

Other guard behaviour a player can see:

- With a plain horizontal guard hold during a reaction, the dummy switches to down-back for the few steps where
  holding back would be read by the game as a knockdown roll, and returns to the plain hold as soon as that is safe.
  A stand guard the dummy is meant to wake up with is only replaced on the steps it would have rolled instead.
- After a ground or wall tech the dummy guards correctly on its first free frame for every character, including the
  characters whose tech is an airborne hop that lands straight into free play. The grounded rule applies on that
  frame: Crouch crouches, Adaptive against an airborne attacker stands, Stand stands, Air still jumps. A real jump
  keeps plain away. See [Training game mechanics](Training-Game-Mechanics.md).

### Guard readout

- The label beside a fixed mode (Stand, Crouch, Air) is synthesised from the selected mode. Only the record-reading
  mode shows a real record value: the intersected legal-posture mask of the attack records active right now. Air mode
  is what makes the "Air" classification reachable in the readout.
- Counters exist so a miss can be explained: posture diverged from the legacy height test; attacker posture ambiguous
  (main and alternate form disagree); defender posture not guardable this frame (the dummy still holds away but the
  engine requests no guard); record mixup; record forced stand guard; a capture record contributed to the posture
  (so a grab avoided by standing is not read as "blocked"); no trustworthy record evidence, fell back to the crouch
  default; and the intersected legal-posture mask with the number of records that fed it. Without the mask, "the
  dummy stood up and ate a low" and "the attack really was stand-only and was blocked" look identical.

### Keep guarding during playback

A checkbox. When on, guard and stance stay active while a recording plays, but only on direction axes the recording
leaves free. It never deletes recorded input: a recorded quarter circle keeps its Down and Forward, and a recorded
jump-in still jumps. If the recording holds Right, the dummy's guard Left is not asserted on that step, while the
free vertical axis still gets the crouch half of the posture. A recorded Down stays, and Stand guard does not clear
it during playback (outside playback it would). Generated moves never get guard added to them. Recovery is the
exception: it needs both directions and stands down entirely during playback.

## Guard timing

Guard timing decides when the selected guard mode is armed. It is independent of the mode.

| Mode | Behaviour |
|---|---|
| Always (default) | The mode applies whenever it is eligible. Selecting it also clears the timing state, so a later switch starts fresh |
| After being hit | Guard is off until the dummy takes a hit. The hit arms it for the window. This is the "block after the first hit" dummy |
| Until first block | Guard is on until the dummy blocks one hit, then off. Use it to test a string: if the next attack connects, the string was not tight |

- Window: 1..600 steps, default 60. The menu offers 30, 60, 90, 120, 180, 240, 300. The floor of 1 makes "armed for
  zero frames" impossible.
- After being hit: the arming step spends nothing (the dummy is in hitstun). Only free steps spend the window;
  hitstun, blockstun and knockdown freeze it, so after a combo ending in a sweep the dummy still guards on wakeup
  however long the knockdown was. More contact (a hit, or a block while armed) re-arms the full window. A block alone
  never arms it: an unarmed dummy cannot block.
- Until first block: armed from the start. The hit that is blocked is blocked; the arm is spent from the next step.
  It re-arms after a full window of consecutive neutral steps. Non-neutral steps make no progress and an interruption
  restarts the count.
- When the gate is disarmed the effective guard mode is Off for that step, so the record scan, the guard label and
  the posture all agree on "not guarding".
- The status shows whether the gate is armed on this step. That is a readout only.

## Recovery (tech) and throw tech

The dummy techs by entering the real input: tap, neutral, tap. Holding a direction does nothing in this game except
make the dummy guard. The dummy never forces a tech; it only presses inputs, and the game decides.

| Family | Input | Result |
|---|---|---|
| Air | Down, neutral, Down | Action 31 |
| Ground | Up, neutral, Up | Action 33 |
| Wall | Forward, neutral, Forward | Action 33, or 34 when taken on the first frame of the wall reaction |
| Terminal (knockdown roll) | Forward or Back, neutral, same | Action 13 (forward) or 14 (back) |

Each family has its own mode:

| Mode | Behaviour |
|---|---|
| Off (default) | The dummy does not attempt it. The controller still observes, so the eligibility readout and the automatic-recovery counters work |
| Earliest | First tap on the first eligible step (delay 0) |
| Fixed delay | Exactly N eligible steps pass before the first tap, counting the step eligibility opened on. N is 0..240 |
| Random delay | N drawn from min..max inclusive, both 0..240, min <= max. The generator is training-local and deterministic; the sequence is reproduced after a savestate load |
| Late | A fixed 8 steps. A comfort value, not a game fact: the real latest point is the move's authored permission window, which the mod does not read |

- The delay counts only steps on which the branch is still eligible. It is not counted from the hit, the combo start
  or the wall contact.
- Terminal roll choice: Preserve (default; do not attempt, the only value that leaves the game's own behaviour
  untouched), Forward, Back, Random.
- When several branches open at once the order is air, ground, wall, then the terminal roll.
- A missed or cancelled attempt is retried after 8 steps while the state stays techable, as a human would press
  again. A new hit in a multihit or juggle is a new episode and arms immediately.
- While the dummy enters the pattern it cannot guard. It gives the stick back at most 4 steps after the last tap.
- Recovery is fully suppressed while a recording plays back and while the menu is open.
- The game's own automatic recovery is never suppressed, scheduled or forced. It is only counted.
- All non-Off modes behave as Off unless the build passed the recovery qualification check at start, and selecting
  one is rejected. A stale saved setting cannot break the dummy.
- The menu shows the branch name plus the numeric action id, never an invented move name.
- The fifth slot, Throw escape (Back+C after capture), is retired: Off is accepted, every active value is refused.
- The old "Hold guard" tech setting is retired. It never teched; it only made the dummy block, which made combos that
  should not work appear to work. A stale saved value behaves as Off and does not disable the stance.

Throw tech is separate: a chance of 0..100 percent. 0 disables it; 100 always accepts the real response opportunity.
There is no delayed mode, because the game's own evaluator is the decision point, not the start of a later window.

### Recovery debugger

- Verdict, latched until the next outcome, together with the tap count of the same attempt:

| Verdict | Meaning |
|---|---|
| Succeeded | The result action appeared while our taps were in the input history and we were still emitting or awaiting |
| BufferedObserved | The result appeared later, while the completed pattern was still matchable. Deliberately ambiguous: neither claimed as ours nor as the game's |
| AutomaticObserved | The game recovered and none of our taps contributed |
| CommitBlocked | The game accepted the pattern but could not commit the transition (the KO latch is set) |
| MissedExpired | The window ran out. With two taps the game refused a real pattern; with zero taps the attempt was parked or expired before pressing anything |
| Cancelled | The situation changed (different fighter, posture, or the action left the eligible set) |

- The latch shows the most recent outcome only; the counters ("Attempts N recovered N missed N") are the session
  totals. One step can move two counters. Counters survive savestate loads, because practising a tech setup is save,
  get hit, load, repeat. They clear at arm and on a new training generation.
- "Armable" is wider than "eligible": the terminal rows need the direction at the head of the input history, and the
  controller creates that head itself by holding the direction. Both are shown.
- Stand-down reasons are published every step so the eligibility bits are never dark without a cause: seven
  ownership terms (unreadable sample, recording playback and so on) and three common gates (KO latch, COM-controlled
  fighter, direction suppression during round transitions).
- The KO / round-lost latch is shown, because it blocks every transition and would make an accepted tech with no
  result look like an unexplained miss.
- The wall row shows the raw wall-contact bits in world space (bit 0 left wall, bit 1 right wall) beside facing.
- The release-gate reason distinguishes "no check has run" from "a check failed".

## Contact options

Faultless Defence, Blocking, critical hits and Reduce are four independent options. A change takes effect on the next
step. The rows show what the user requested, not the per-step latch. The native rules are in
[Training game mechanics](Training-Game-Mechanics.md).

Faultless Defence (dummy):

| Value | Behaviour |
|---|---|
| Native (default) | The dummy's real button state decides |
| Always when legal | Applied to every contact where the game allows it |
| Never | Not applied even with the button held |

- It does not make the dummy block. It only applies to a contact that already became a guarded contact.
- It needs strictly more than 6 fractional EX units and spends 6. The guarded contact then grants +1, so a successful
  Faultless block usually nets -5. The menu shows the dummy's EX fraction against this requirement, read from the EX
  owner's meter.
- Supported characters: Kaede, Mizuho, Kanako, Kotone, True Heroine Kotone, Tomoko, Ruriko (and the partner actors of
  Kaede and Mizuho, which are the actors that actually take the contact).

Blocking (dummy):

| Value | Behaviour |
|---|---|
| Native (default) | The dummy's real input decides |
| Always when legal | Replaces only the input check |
| Never | Never happens |

- Supported characters: Saori, Aoi, LF'97 Aoi, Azusa, Ayaka and Rapid Ayaka. Lists that say "five characters" count
  base identities only; the menu shows Rapid Ayaka as supported.
- Under "Always when legal", posture, the attack's parry permission and the one excluded attacker/action pair still
  apply, and the menu can name which one refused.
- With both Blocking and Faultless on Always, a legal parryable contact is a parry and spends no meter: the game
  tries the parry first.

The menu shows "Unsupported" for Faultless or Blocking when the current dummy character is not on the game's
whitelist. That is resolved from the live dummy actor, not from the selected character index.

Critical hits (per attacker: "P1 attacks" means the hits P1 deals):

| Value | Behaviour |
|---|---|
| Native (default) | The game's roll decides |
| Always | Every eligible hit is critical once. A hit already critical from a guard crush is not doubled again |
| Never random | Random criticals never happen; the guard-crush critical still does |
| Never any | Neither random nor guard-crush criticals happen |
| Stacked (diagnostic) | Forces the random roll even on a guard-crush critical, the native route to roughly x4 |

The readout shows both the native random sample and the sample actually used; they differ when a policy forced the
verdict.

Reduce (per victim: "P1 is hit" means the hits P1 receives):

| Value | Behaviour |
|---|---|
| Native (default) | The real mash check decides |
| Always 70% | Every hit lands at 70%, as if the defender mashed perfectly |
| Always 90% | Every hit lands at 90%, the loose-mash grade |
| Never | Mashing never reduces damage; clean numbers for damage testing |

## Recording and playback

- 8 slots, 3600 steps each, in memory only. A recording stores canonical logical actions plus the facing at record
  time. No device, timing, hotkey, guard, stance or tech data is stored. Slots are cleared on return to character
  select.
- Macro states: Idle, PreRecord, RecordArmed, Recording, RecordStopping, PlayArmed, Playing, PlayStopping.

The Record key has three phases:

1. First press, Pre-record: your device drives the dummy exactly as it does while recording, your own fighter stands
   still, and nothing is kept. Use it to walk the dummy to the range the recording should start from. The status
   line says so. A recording already in the slot survives this phase.
2. Second press: the capture starts from where the dummy stands, after one neutral handover step. The slot is
   replaced only now.
3. Third press: stop and store.

- In Pre-record both Play and Stop mean "never mind": they leave through one owned neutral step, nothing is played,
  and the slot is untouched. This works on an empty slot too. Afterwards the state is Idle and the dummy is back
  under its own control.
- Pre-record has no key of its own because recording is a keyboard flow; a menu-only phase is a step nobody takes.
- Record and playback do not wait for the controls to reach neutral. There is exactly one armed neutral step, then
  it runs, whatever is held; the step after arming records what was held all along.
- Recording stops by itself when the slot is full.
- The menu's direct record path after a load or reset skips the placement phase, because the load or reset already
  positions the dummy.

Playback:

| Playback mode | Behaviour |
|---|---|
| Once | Plays the selected slot once. An empty selected slot is refused |
| Loop | Repeats the selected slot |
| Random | Plays one slot that holds a recording, picked uniformly, whichever slot is selected; one run, then stops |
| Random loop | Picks again each time a run ends. It may pick the same slot again; that is intended and keeps the dummy unreadable with only two slots |

- Random never moves the selected slot. An empty selected slot is not a reason to refuse; only "nothing recorded
  anywhere" is, and that is dropped like an empty slot.
- The random pick is seeded by the step it happens on, so pressing Play on different frames gives different
  sequences.
- The status line shows the slot actually playing, which under a Random mode need not be the selected one.
- Playback starts with one neutral step. Play during playback stops it.
- Facing policy: Relative (default) mirrors the recording to the dummy's current facing; Absolute plays the recorded
  left/right as stored.
- Triggered playback (a dummy response) starts on the next step, does not change the selected slot, and always plays
  exactly once whatever the playback mode. A persistent Loop still applies to the player's later manual playback.
- Generated moves are authored facing right and always mirrored to the dummy's live facing, independent of the
  facing policy. They never modify recordings or the selected slot. A generated sequence holds at most 256 steps.

After reset / after load:

| Value | Behaviour |
|---|---|
| Off (default) | Nothing starts |
| Play | The selected slot starts playing |
| Record | Recording into the selected slot starts |

Each accepted position reset or savestate load raises a one-shot request. It is spent once, on the first step where
the macro runtime is idle and the game is not held, never on the reset step itself, so "Play" does not restart
playback on every idle step. The setting exists because the practice loop is "load, get hit, load, repeat".

## Savestates

- 8 slots, selected by the same slot number as the recordings.
- Save, load and reset work while paused.
- Life, guard gauge and EX are inside the saved image, so a load reverts a refill on purpose.
- The combo pools the damage readout samples are inside the image and revert on load; the last-hit block shows
  nothing until a new hit.
- Recovery counters and the random-delay sequence survive a load (see Recovery).
- A load raises the after-load auto-start request and counts as an operation for input feel.
- What a savestate covers is described in [Savestate and determinism](Savestate-and-Determinism.md).

## Position reset

Reset with a direction held on your stick picks the preset:

| Held | Preset (value) | Layout |
|---|---|---|
| Nothing | RoundStart (1) | The game's own layout: P1 anchor 64, P2 anchor 192, camera 96 |
| Left | LeftCorner (2) | Left corner, touching, P2 on the wall side |
| Right | RightCorner (4) | Right corner, touching, P2 on the wall side |
| Down | Center (3) | Midscreen, touching |
| Up | VeryClose (5) | Midscreen, touching |
| A diagonal or any other combination | none | The reset is refused |

- RoundStart is the only preset that reproduces the game's fixed anchors. The close geometry never reaches it.
- The four close presets place the two collision boxes exactly adjacent (0 pixel gap), derived from the live boxes of
  the matchup, not from the round-start distance. A reset that leaves the fighters a screen apart is useless for
  block and throw practice. The game needs no gap and splits any real overlap itself.
- Center and VeryClose produce the same layout. Both stay bound and both are labelled "midscreen, touching"; the two
  values exist because they are ABI values.
- Some matchups land slightly more than touching: the pair is opened just enough that the game's facing rule stays
  stable. One pixel closer would make the fighters spin on the spot. See
  [Training game mechanics](Training-Game-Mechanics.md).
- The midscreen presets centre the outer silhouette of both collision boxes in the world, not the two anchors. The
  camera is derived for the separation actually planned, so the view does not slew after a reset.
- Presets place the left and right fighter regardless of who is the dummy.
- The round-start key (F6 by default) is the RoundStart preset with the direction modifier ignored. The game's own
  round reset is never called.

What a reset is:

- A character reset, not a match-state load and not a round restart. It restores the captured round-start character
  image and applies only the selected facing, position and camera anchors. Life, EX, guard gauge, round state, timer,
  RNG and camera globals are outside the restored image.
- Resources are handled by the resource policies: for each resource the reset picks either the value observed at the
  reset or the configured restore target.
- It clears the combo counter and damage scaling, removes projectiles, clones and hit effects, and keeps
  alternate-form partners (Kaede's partner and the like), which are a permanent part of the character.
- It starts a new combat episode inside the same training generation. Pending dummy responses and an open
  frame-advantage measurement are discarded.
- It counts as "neutral" immediately for the WhenNeutral resource policies.
- The log line names the resolved preset, not the raw command value.

Round-start neutral reset (menu) puts both fighters into the state the game's own round reset installs and uses the
RoundStart preset. It does not touch the guard gauge or the EX meter.

## Resources: life, EX, guard gauge

Training never uses the game's own broad F4 developer flag, which bundles "damage evaporates" with "supers are free".
It forces that flag off and offers its own operations.

### One-shot refill and set

| Operation | Range | Notes |
|---|---|---|
| Refill life / guard gauge / EX | Target Both, P1 or P2 | Actions, not settings: two presses are two refills. A zero target means both fighters. EX refill sets 9 stocks, fraction 0 |
| Set life | 1..max | 0 is refused, not clamped. Max is 9200 x (life level + 1) for the active config. When the config cannot be read the maximum is zero and the menu shows unavailable, not a 0..0 slider |
| Set guard gauge | 0..100 | 0 is legal. The gauge regenerates +1 every 8 match ticks, so any value below full walks back to 100 in about thirteen seconds; the tooltip says so |
| Set EX | Stocks 0..9, fraction 0..53 | 9 stocks with a nonzero fraction is refused, not coerced: the game never produces it. 9 stocks / fraction 0 is not "infinite meter"; it cannot pay a fractional cost |

- A set can lower a value; a refill never does. An out-of-range set reports the request as the problem, not the game
  record. A rejected operation leaves the player where they were.
- An EX refill or set is refused with a retryable "not right now" (Busy) while a super is being paid for: the game
  grants the super first and removes the stocks later, so a refill in that window would make it free and hide a
  legitimate debit. The meter-gain animation does not block it.
- Both members of a team share one EX record, so the meter is operated once per distinct owner.
- A guard gauge refill does not clear the guard-crush latch (the queued double-damage penalty).
- Nothing re-applies a one-shot operation after a savestate load.

### Automatic restore policies

Health, EX and guard gauge each have their own trigger and their own target (P1, P2, Both). A rejection of one never
suppresses another, and no policy grants another resource.

| Trigger | Fires |
|---|---|
| Off (default) | Never |
| After combo | Per side, when that side's combo episode closes after a quiet period (30 steps by default, configurable; a choice, not a game fact). With target Both only the side whose episode closed is topped up |
| After recovery | Per side, once, on the step a fighter leaves the reaction/recovery states, whatever caused it, including the game's own automatic recovery |
| When neutral | When both fighters are neutral. There is no per-side form: gating on one side would top up a defender still being hit |
| On reset only | On an accepted position reset and nothing else |

- Automatic policies always restore to full (EX: to the restore target, below). A partial bar re-installed every
  neutral would look like the game refusing to take damage; arbitrary values are only set with the Set operations.
- When neutral: EX and guard gauge fire when the broad neutral check has held for 2 consecutive steps, or through the
  slower fallback; health uses only the slower fallback, both fighters in idle, walk or crouch for 11 consecutive
  steps. Idle, walking either way and crouching count as neutral; attacks, dashes and unreadable samples do not. An
  accepted position reset fires it immediately, without the debounce.
- When neutral is a level, not an edge: a resource spent while both fighters stay neutral is restored again without
  a new combo. Fields already full are skipped.
- A dash does not hold a combo episode open, and a dash ending is not a recovery.
- Counters advance per step, not in wall-clock time. A paused game or an open menu never closes a combo.
- "Damage has landed" and "damage has finished settling" are different; a policy does not refill between them.
- A policy that cannot read the state it decides on does not fire; an unreadable sample counts as not neutral and
  resets the debounce. A rejection is logged once per resource per training generation.
- "Not neutral" in the readout means "not proven settled", never "cannot act". The readout lists which clause failed.

### Restore all (F4)

- The Restore-all preset is: When neutral, target Both, on all three resources. The key and the menu checkbox write
  the same thing (that, or Off on all three) and use one definition, so they cannot disagree. A mixed policy reads as
  off in both places.
- A tap toggles the preset. It is not a one-shot refill: a single top-up drains on the next exchange.
- Turning the preset on with the key also unpins the EX restore target, so "restore" means full.
- Holding the key follows the preset. Preset on: the meter is kept full for as long as it is down, like the game's
  own F4. Preset off: the meter is pinned empty and nothing is healed, which gives a known floor for practising a
  charge. In the first case the hold looks like it does nothing, because the automatic restore already keeps the
  meter full; the log names which branch ran, once per change.
- The game's own F4 covers only life and EX; the training key also covers the guard gauge.

### Hold to charge EX (F5)

- While held, the EX fraction advances by one on each charge tick. A completed fraction becomes exactly one stock and
  fraction zero. At nine stocks the next tick wraps to an empty meter and charging continues, so holding the key
  never sticks at full.
- Charge interval: 1..60 steps, default 2. It advances only on steps; pause leaves the counter untouched and
  releasing the key starts the next hold fresh.
- It never touches spend state. With target Both every owner is validated before the first write, so Both cannot be
  half applied. An owner in the middle of paying for a super is skipped for that tick and retried at the next one;
  other owners are still charged.
- F5 is suppressed while F4 is held: both write the same meter.
- A scene transition while either key is held is retryable, not a sticky error.
- Charging pins the EX restore target to the level just charged to: the meter you build is the meter the automatic
  restore gives back. Unpinned (default) means full. The pin holds across resets and savestate loads and clears on a
  new training generation. An invalid pin falls back to full.

## Dummy responses (triggers)

A trigger makes the dummy answer an event with either a recording or one generated move, never both.

| Event | Fires |
|---|---|
| On hit | When the dummy is hit. A hit absorbed by armor counts |
| After block | When the dummy leaves blockstun |
| After hitstun | When the dummy leaves hitstun |
| On wakeup | After a natural (no-tech) knockdown, wall bounce, air reaction or throw reception |
| After air recovery | After the dummy's air tech |
| After ground recovery | After the dummy's ground or wall tech |
| After throw tech | After a successful throw tech. Its own event, not part of generic hitstun |
| Guard cancel | While the game's guard-cancel window is open during guard |

Per event:

| Setting | Values | Default |
|---|---|---|
| Recording | Slot 1..8, or "a random recording" | none |
| Move | A row of the current dummy's move list (at most 64 rows) | none |
| Delay | 0..240 steps | 0 |
| Chance | 0..100 percent | 100 |

- Nothing selected in both Recording and Move disables the row.
- "A random recording" is resolved when the response starts, among the slots that hold a recording at that moment,
  so a slot recorded or cleared after the trigger was set is counted correctly. Status and journal show the slot
  that actually played.
- The chance roll is deterministic per training generation, event and step.
- Only hits received by the dummy are triggers.

How one response is chosen:

- One response owner per combat episode. Priority: (1) Guard cancel; (2) On wakeup, After air recovery, After ground
  recovery, After throw tech; (3) After block, After hitstun; (4) On hit. Events inside one tier are mutually
  exclusive native paths; observation order breaks ties. When two events are due on the same step the more specific
  one wins; the loser is counted as a collision and does not fire later.
- When one request wins, every other request for that episode is discarded, including a lower-priority one with a
  later due time. A delayed higher-priority response (a delayed wakeup move) holds back a generic hitstun response
  that is already due.
- A new accepted contact starts a new episode. A delayed response still queued for the previous hit or block is
  dropped: a block supersedes a delayed On hit, and a new hit supersedes a delayed After block. Same-step multihits
  follow the latest contact.
- A throw is its own episode. It is neither On hit nor After block and inherits no delayed response from the strike
  before it.
- On wakeup: a throw reception does not lead to a knockdown; it runs to its own end and returns to idle, so the
  reception itself is the lock the response is scheduled against. Ground hitstun and air guard crush never start a
  wakeup episode. A new hit that restarts or keeps the knockdown re-arms it.
- Choosing a tech cancels the On wakeup episode for that knockdown; the matching After recovery event takes over.
  The ground/wall recovery event arms on entry into the recovery result action, not on the wall path alone.
- If After air/ground recovery has no response configured (or chance 0), entering the recovery counts as the end of
  hitstun and After hitstun fires there. If an exact recovery response can compete, After hitstun waits for the
  shared boundary and priority picks one.
- A generated move starts only while the game accepts a basic response. A delay that comes due during an unrelated
  lock stays pending; it never becomes blind input. A recording may start regardless, because it can contain its own
  buffered timing.
- A generated On hit move is deferred until recovery, so a later hit in the same string replaces the obsolete
  request.
- The dummy never reverses out of a string it is supposed to be blocking: a response starts only once the dummy has
  left guard or hit stun.
- A response is a normal command through the game's rules. If the game would not accept the input (no meter, wrong
  posture), nothing comes out.
- A zero-delay response is not a frame late: a request made after step N supplies its first input on step N+1.
- A held permission cannot repeat the response by itself; a new contact re-arms it.
- Changing a trigger's settings invalidates any decision made under the old ones. A round change, reset, generation
  change or unreadable sample drops every pending response; settings and session counters survive.
- While a response owns the dummy's input, guard is not held on those steps. The response watch reports how many.

Guard cancel:

- Needs a real block contact first, the dummy in a guard action, and the game's guard-cancel window open. Standing/air
  guard and crouching guard reach that window at different points.
- With zero delay it starts on the next step after the window opens.
- If the window closes before the delay runs out the request is dropped. It is never played later as an ordinary
  post-block special. A response that outlives the window is stopped on neutral before its final button can become
  an unrelated action; this covers generated moves and recordings.
- If the block ends without the window ever opening, the episode is over; a later guard needs its own block.
- A guard cancel that actually started consumes the block episode. An empty slot, an unavailable move or a chance
  skip leaves After block available as the fallback. When both are due, Guard cancel owns the episode.
- Every blocked hit of a multihit opens a fresh opportunity.
- The move picker offers only Special, Super and Partner command rows marked eligible.

### Frame-exact reversals

- A zero-delay generated move is prebuffered so it comes out on the first possible frame: the motion is entered
  during the locked reaction and the final button is withheld until the dummy can act. The button is held for two
  ticks so the game gets both of its parse chances.
- It applies to On wakeup (natural knockdown paths), After block (grounded guard) and After hitstun (ground hit).
  The event is chosen from the dummy's current reaction, not from the contact that caused it: a hit that launches
  has no After hitstun reversal, and a hit that knocks down becomes an On wakeup episode once the knockdown starts.
- On After block and After hitstun the dummy keeps guarding until the motion starts and returns to holding back for
  the rest of the stun; it is off guard only for the motion itself, three or four frames, so a hit landing there is
  not blocked.
- Recordings and delayed responses are never prebuffered. A recording has no known activation frame, and moving a
  delay to before the reaction ends would change what the delay means.
- Tech events are never prebuffered: a tech is a fixed tap pattern, and a prebuffered motion left in the input
  history could match one by accident.
- Priming needs a reaction with a grounded, finite, unbranched ending, which is often not the case. If nothing can
  be primed and this is the only response configured for that boundary, the move still starts normally, a few frames
  late. If another response is configured for the same boundary, that one owns it.
- One attempt per knockdown. If a knockdown chains and the attempt was aimed at the wrong link, the ordinary path
  answers late. A late reversal is accepted; a doubled motion is not.
- The chance is rolled once, when the reaction is recognised. If it declines, nothing is pressed.
- The timing self-corrects per character and move: if a move came out late, the next repetition leads by that many
  ticks, at most 2. The correction lasts for the session only.
- The response log line names the expected and the actual action, the latency in steps, how many steps the guard was
  yielded, and `prebuffered=0` for a late one. A recording response is logged too, without an expected action.

### Move list

- Each character has its own stable, one-based move list. Row 0 means disabled.
- Follow-ups, moves with unqualified mash thresholds, mode-dependent actor variants and rows that do not identify one
  physical command are excluded from the list (they stay in the action catalog). An exact partner command is the one
  mode-dependent exception; Mizuho's exact player command is kept even when the visible move belongs to her partner.
- A partner or form move is one physical command; the game chooses the outcome from the current form. Duplicate
  inputs are collapsed, so the menu never promises that picking a duplicate changes the outcome.
- D alone changes form or control and is not an attack response. The only independently executable partner command
  is 214+D.

### Why the dummy did not respond

The suppression reason explains a decision already taken; it never feeds back into it.

| Reason | Meaning |
|---|---|
| None | A response started or is still playing |
| NoEventArmed | No episode armed, nothing queued |
| EventArmedNotConfigured | An episode is armed but no response is configured for it. The usual real reason behind a "broken" trigger |
| WaitingForResponseReady | Armed and configured, but the dummy is still in hitstun, knockdown or a locked recovery |
| WaitingForDelay | Queued, waiting out the delay |
| WaitingForGuardCancelWindow | Guard cancel queued while the window is shut |
| WaitingForWakeupRelease | A prebuffered reversal is holding its button for the exact frame |
| BlockedMacroBusy | The recording player is already playing something else |
| BlockedMoveUnavailable | The selected move does not exist on this dummy |
| BlockedEmptySlot | The selected slot is empty |
| ChanceSkipped | The chance roll declined this episode |
| TimelineNotMeasurable | The sample was unreadable or the round is no longer measurable. Never reported as "nothing armed" |

- Request outcomes: Started, ChanceSkipped, DroppedBusy, DroppedEmptySlot, DroppedCollision, DroppedQueueFull,
  DroppedUnavailableMove, DroppedWindowClosed, DroppedConfigurationChanged, DroppedSuperseded.
- Status shows the last recording slot as 1..8 (0 = none) and the last move as a one-based row (0 = none). After a
  collision the status names the winner; losers only raise the dropped counter.
- The trigger journal records arming and firing as separate records with a cause field, so a latch that arms and
  never fires can be told from one that never arms.

## Frame advantage and gaps

- Frame advantage is measured per combat episode. An episode opens on an accepted contact and completes when both
  sides are free again. Advantage = defender ready delay minus attacker ready delay.
- It is defined only for a primary fighter that enters a conventional defender lock. Armor and no-lock contacts
  produce no number. Throws and cinematic paths are excluded.
- A completed value or a trade stays on the HUD for 60 steps. Paused frames and menu holds do not age it.
- An episode that never resolves times out after 300 steps. If readiness is seen on the timeout step itself, the
  real measurement is still published.
- A same-direction multihit is defined by its latest contact. A trade is named only when both opposite-direction
  contacts arrive on the same step and every participant is a conventional lock.
- Chains: when the attacker cancels into another attack, the cancelled move has no advantage of its own because it
  never reached its recovery. The measurement re-anchors, and the number shown is the advantage of the last move of
  the string, with no separate label. A chain of three reports one number. A cancel permission during a normal is
  not the end of that move.
- A projectile or helper contact ends on its owner's own ability to act; a primary attack ends at the attacker's
  natural recovery.
- If the round stops being measurable or a fighter is replaced mid-episode, the readout says which side made the
  result unmeasurable instead of showing a stale number, and a completed display is cleared. The display never
  follows a different fighter.

Gaps:

- A gap is the number of steps the defender was actionable between the end of one contact's lock and the next
  contact landing. Example: actionable at step 2, next contact at step 5, gap 3.
- It belongs to the contact that closes it and appears the instant that contact lands.
- It is shown for 20 steps and then clears, even while the episode that carries it is still measuring.
- A gap is not shown when: it is the opening hit of a sequence; it is longer than 60 steps (the defender was simply
  left alone); it is zero (a true blockstring); the previous episode could not be measured; a frame-advantage number
  was already resolved and on screen when the contact landed (dropped, not deferred, so a second figure never
  appears beside a published one); or the roles reversed (a punish, not a gap).
- A gap across a re-chained string is reported with the next hit's own measurement.

## Damage and combo readouts

- Combat numbers (life, pending damage, combo counters, best combo) are shown only inside a live match. Outside one
  the panel says unavailable instead of showing zeros or the previous match.
- Life, reserve and pending damage can be negative and are printed signed. Effective life is current + reserve -
  pending damage, the same expression the game's death test uses, so the parts can be checked against the total.
- The pending-damage timer is shown without a unit; it is not known to be frames.
- The last-hit block reports the nominal damage of the hit separately from how far the life record moved. Under the
  endless-round floor a lethal hit's life change is clamped, so the nominal number is the useful one.
- Combo accumulators are indexed by the victim's side ("taken by that side"); match records by the attacker's side
  ("dealt"). Labels keep that asymmetry.
- The combo hit count is the value the game's damage proration reads. Chip damage is not a combo hit.
- The last-combo snapshot survives the combo ending, which is why it is shown after the fact.

## Hitbox display

| Menu value | Meaning |
|---|---|
| 0 (default) | Off |
| 1 | The mod's overlay (Custom) |
| 2 | The game's own display (Vanilla) |

- The hotkey is an on/off toggle, not a three-way cycle. Which renderer it turns on is a sticky preference (default
  Custom); choosing a renderer in the menu also sets the preference. The two never draw together, and toggling off
  never cycles into the other renderer. An out-of-range value means Off.
- A change is visible on the next present. The toggle works on a paused frame, and in replay.
- "Effective" in the menu means the chosen renderer is producing a picture: for Vanilla its native flag, for Custom
  a live registration with a visible snapshot.
- Vanilla stays available as the only independent check on the custom reader.

Custom display:

| Box | Colour |
|---|---|
| Collision (pushbox) | White |
| Hurt | Green |
| Attack, active | Red |
| Attack, inert (active latch clear, cannot connect) | Dim red outline, no fill |
| Clash (secondary collision list) | Yellow |
| Reflect (attack-vs-attack reversal records) | Cyan-blue |
| Capture (throw / grab records) | Magenta |

- Each box is a 25% alpha fill under an opaque outline of the same hue. All fills are drawn before any outline. Fill
  order, bottom to top: collision, hurt, inert, clash, reflect, capture, attack.
- A one-pixel vertical axis line marks the centre of the body box, under every box.
- A clash marker is drawn on top of everything on the frame a clash resolved, at the clash geometry (with several
  boxes, between them), not on the attack box. A clash is reported even when neither box was drawable, and
  separately from a hit or guard.
- The wrapper's View > Overlay switches filter the display per player and per box kind; the axis line has its own
  row.
- At most 88 boxes are carried per frame. Beyond that, whole boxes are dropped from the end of a fixed order and the
  drop count is reported. Degenerate or fully off-screen boxes use no slot and are not drops; a box straddling the
  screen edge draws its visible part.
- Unknown attack-record selector values are drawn as ordinary attack boxes rather than hidden. The crouch-guard
  continuation flag of attack records is deliberately not shown.
- Boxes are in phase with the picture when the optional render-phase hook is installed; without it the overlay
  still works but can be one frame off.

What Custom shows that Vanilla cannot:

- the secondary-collision boxes that decide clashes (Vanilla never draws them, so a clash looks like two boxes that
  do not touch);
- whether an attack box is live (Vanilla draws attack boxes before their active frames);
- all four box categories for partner actors (Vanilla draws none) and for projectiles and clones (Vanilla draws
  attack only), so a destroyable projectile shows its hurtbox;
- correct handling of "no box" sentinels (Vanilla draws phantom and runaway boxes).

Box formats are in [Training game mechanics](Training-Game-Mechanics.md); the overlay drawing is in
[Menus and overlay](Menus-and-Overlay.md).

## Input viewer

- Shows nine direction states and four button pips in fixed A, B, C, D order.
- An opposing pair cancels its own axis only: Left+Up+Down shows Left.
- A held input extends the newest row with a hold count instead of adding a row per frame. The count saturates.
- It does not scroll while the game is paused or frame-stepped, and a paused stretch leaves no gap.
- In training it shows one lane, the one the human drives. During a recording that is the dummy's side; during
  playback it stays on the player's fighter. When the driven lane changes the history is discarded.
- Replays show both players; lanes the file did not activate stay dark. See [Replays](Replays.md).
- It exists only for training and replay, not for netplay, offline versus or spectating.

## Frame meter

- Dedicated live 80-frame horizontal timeline bar for P1 and P2 showing startup, active, recovery, hitstun, blockstun, knockdown, and system states alongside per-attack startup/active/recovery totals and the latest frame advantage or gap readout.
- Invulnerable frames (no hurtboxes on the current animation frame, including alternate-form actors) show a white top pip; single-side freeze/hitstop frames show a yellow bottom pip; action transitions draw a thin left divider.
- Mutual hitstop frames do not advance the strip or inflate frame totals. After four consecutive neutral frames the strip pauses so the completed exchange remains readable, and the next non-neutral frame clears the strip and begins a new exchange.
- Toggled from the View menu (`Show frame meter` / `Frame meter`) and persisted in `[Overlay] FramebarVisible` (default off).

## Scene visibility

- Offline training only (never installed or active in netplay, spectating, or replay playback).
- Background modes replace the stage background with a solid colour (`Normal`, `Black`, `Dark gray`, `Green` chroma key, or `Magenta` chroma key) by discarding background descriptors and filling the match canvas before the display list executes, so camera zoom scales the solid background and visible sprites cleanly without trails. In 8-bit paletted mode, non-normal backgrounds fall back to palette index 0 (black).
- Independent toggles hide `P1` (including partner/alternate form and afterimages), `P2`, `Shadows`, and `Effects & projectiles` (projectiles, hitsparks, shockwaves, beams, mosaic, and super cut-in visuals). Round callouts and HUD portraits remain visible.
- All scene visibility settings reset to visible when training is armed or returns to character select.

## HUD status lines

Two slots are published together, because a mode can be running while an event fires inside it.

| Slot | Meaning | Lifetime |
|---|---|---|
| Event | Something happened ("Saved slot 2", "Reset to the left corner") | Holds for 2.0 s, then fades over 0.6 s. A sequence number bumps on every raise, so pressing the same key twice restarts the fade |
| Mode | Something is happening | Holds until it ends. Derived from the macro state on every publish, so it cannot be left on |

- Events: position reset (detail = preset), state saved / loaded / cleared / slot selected (detail = 1-based slot),
  recording slot selected / cleared, recording stored (detail = steps captured), recording stopped, round reset. The
  two resets never print a slot number.
- Modes: Pre-record (detail = the slot it will record into), Recording (slot), Playing (the slot actually playing).
  Pre-record is worded differently from the other two because nothing is being kept yet.
- Tones, mapped to colours by the overlay: Neutral (it happened), Good (something was kept), Active (a mode is
  running and the dummy is not itself), Warning (a mode about to change what gets stored; Pre-record uses it).

## Diagnostics

- Native HUD hiding: three masks (global, P1, P2), available in training and in local replay playback. The menu
  shows what is actually on screen and, separately, what was asked for. A bit the build cannot hide is forced visible
  and reported as unavailable.
- Actor list: live non-fighter actors (projectiles, spawned objects, striker clones) with their action id, up to 16,
  with a note when truncated. Shadow and afterimage copies are excluded.
- Labels: raw fighter values are printed as numbers ("action 0x12"), never as "neutral", "actionable", "hitstun" or
  "recovery". The neutral flag is labelled "Neutral (training predicate -- see docs)", never "actionable"; it does
  not prove the fighter can act next frame.
- Training state log: a side file beside the DLL log, on by default and switched from the menu. One line per change: an action
  transition on either fighter, a change in the armed or queued response picture, a change of suppression reason,
  and every step on which the guard yields its direction to a response. A quiet round writes nothing. The guard
  trace, frame trace and response trace follow the same switch.
- Frame-playback trace: a CSV with one row per fighter per tick of what the engine displays, for comparison with
  the authored frame list. Reaching its row cap is a normal end.
- Both files append across game launches in one session and flush after every record. They never gate, delay or
  alter a response. If a file cannot be opened the checkbox request still counts as applied, and the menu shows the
  runtime's own view of the file state.
- Actionable-state probe: enabled only with the environment variable `QOH99_TRAINING_STATE_PROBE=1`; logs candidate
  "can act" fields on change.

## Where the code is

| File | Holds |
|---|---|
| [TrainingTypes.h](../src/training/TrainingTypes.h) | Hotkey actions, setting enums and ranges, slot counts, status record |
| [ModeControlPolicy.cpp](../src/input/ModeControlPolicy.cpp) | Default key bindings for the training actions |
| [TrainingInput.h](../src/training/TrainingInput.h) | Hotkey edges, the input gate, reset modifier handling |
| [TrainingHold.h](../src/training/TrainingHold.h) | Pause, menu hold, frame-step credit, hold status text |
| [TrainingDummy.h](../src/training/TrainingDummy.h) | Stance, guard modes, the guard cycle, posture resolution |
| [TrainingGuardTiming.h](../src/training/TrainingGuardTiming.h) | Guard timing modes and window |
| [TrainingRecovery.h](../src/training/TrainingRecovery.h) | Recovery modes, delays, verdicts, stand-down reasons |
| [TrainingContactPolicies.h](../src/training/TrainingContactPolicies.h) | Faultless Defence, Blocking, critical and Reduce options |
| [TrainingMacros.h](../src/training/TrainingMacros.h) | Recording slots, pre-record, playback modes, facing policy |
| [TrainingPositions.h](../src/training/TrainingPositions.h) | Position presets and their geometry |
| [TrainingResources.h](../src/training/TrainingResources.h) | Refill, set, restore policies, EX charge and restore target |
| [TrainingCombatTools.h](../src/training/TrainingCombatTools.h) | Triggers, priorities, suppression reasons, frame advantage, gaps |
| [TrainingActionCatalog.h](../src/training/TrainingActionCatalog.h) | Per-character move list |
| [TrainingHitboxOverlay.h](../src/training/TrainingHitboxOverlay.h) | Box categories, colours, draw order, capacity |
| [TrainingStatusMessage.h](../src/training/TrainingStatusMessage.h) | HUD event, mode and tone definitions |
| [TrainingGameIntegration.inl](../src/training/TrainingGameIntegration.inl) | Hotkey dispatch, reset, resources, role routing, reversal timing |
| [render_dx9_imgui.cpp](../ddraw_wrapper/render_dx9_imgui.cpp) | The training menu: labels, tooltips, value lists |

# Rematch

After a game between two human players ends, both are asked whether to play again. The question is asked on the game's own Arcade continue screen, which the runtime borrows. This page owns the topic: the netplay prompt, the offline prompt, and the rules for borrowing the native screen. The driver order around it is on [Game runtime](Game-Runtime.md) and the HUD annotation on [In-game HUD](In-Game-HUD.md).

## Parts

- [RematchTheater.h](../src/netplay/RematchTheater.h): pure decision logic for the "theater", the native Arcade continue screen that presents the prompt. It holds the doorway predicate, the flip plan, the flipped-state invariant and the cursor rule.
- [GameHooks.cpp](../src/GameHooks.cpp): the two prompt drivers. `netCanonicalRematchTick` and `netCanonicalRematchPostTick` run the netplay prompt. `netOfflineRematchTick` runs the offline prompt.
- [RematchPrompt.h](../src/netplay/RematchPrompt.h): an out-of-band agreement machine (wall-clock budget, peer advertisements over the RematchChoice message, a commit through the session-event ladder). The type exists and is tested, but the driver never starts it, so nothing on this page depends on it.

## The netplay prompt

The netplay prompt is made of ordinary canonical frames. The winner screen runs in exact lockstep, so both peers and every spectator hold the same native state and the same canonical inputs at every frame of it. The prompt is a pure function of those two things. It uses no network message of its own, no session event and no wall clock.

`netCanonicalRematchTick` runs inside the owned-tick executor (`netRunOwnedTick`), once per canonical frame, before the native tick. Lifecycle frames are exact-input and are never replayed by corrections, so the prompt steps exactly once per frame. It does not run on replay playback or on frames owned by the deterministic boot.

### Doorway

On each frame of the match scene the driver evaluates the doorway predicate (see "Doorway eligibility" below). The first frame on which it holds is the doorway frame. On that frame the driver:

1. saves the native words it is about to touch, plus the other small post-game words the borrowed screen can move;
2. writes the flip plan, which turns the versus post-game state into the Arcade continue screen;
3. clears both players' buttons and directions for that tick.

Because the predicate reads only native state, every simulation reaches the doorway at the same canonical frame.

### Deciding

While the prompt is open, each frame's canonical inputs are read first and then cleared before the native tick, so the native continue screen never sees a button or a direction.

- A fresh Left or Right from either player flips the native cursor. Both players share the one cursor until they lock.
- A fresh button from a player locks that player's choice at the cursor position on that frame. Cursor value 0 is YES and anything else is NO.
- A locked player can no longer move the cursor or change the choice.

### Resolution

The prompt resolves when both players are locked, or when 3660 canonical frames (`kCanonRematchTimeoutFrames`, about 60 s) have passed since the doorway frame. The budget is counted in frames, so every role times out on the same frame.

- A timeout, or a NO from either player, is a decline. The saved words are written back. The native versus exit then runs on the following canonical frames and both simulations arrive at character select. The session stays alive.
- Two YES arm the instant restart. The restart writes are deferred to the post-tick seam of the same frame (`netCanonicalRematchPostTick`).

### Instant restart

The post-tick writes put the saved versus state back, then set the match substate to its setup value and zero both win tallies and the formation game counter. They run only after a tick that returned cleanly, and on every role, so they are inside that frame's post-state hash.

The writes must land after the native tick, not before it. Written before, the native tick consumes the setup substate inside the same frame, no pre-tick observer sees it, and the recorder's fresh-game gate never passes. Written after, the next frame's pre-tick state is the setup state: the rollback layout epoch rotates at its normal boundary and replay staging runs as it does for a first game. The restart also arms a one-shot flag that lets the recorder accept a launch whose preceding record is the winner screen instead of character select.

When the rematch anchor restores a new game, it stops transient sound effects, clears transient physical audio owners, resets the BGM boundary guard so no pending continue-prompt track can drain into the new game, and unconditionally restarts the captured match-entry battle BGM track (never reading the post-game win or continue track). When muted, it updates the tracked battle BGM id without calling the native audio backend so spectator jump metadata still records the battle track.

### Re-arm

After a resolution the prompt stays closed until the match substate is back at setup or gameplay, or the scene leaves the match. An instant restart never leaves the match scene, so the substate test is the one that re-arms it.

### Leaving during the prompt

- Return to character select (F1) is a session event. When it commits, the saved words are written back before the scene owner is asked to return, and the prompt state is cleared. See [Player link](Player-Link.md).
- Leave match ends the session through the session-event ladder as it does anywhere else.
- If the scene changes while the prompt is open, the saved words are written back and the prompt state is cleared.

### HUD

The HUD draws a marker under the native YES and NO for each player: hovering until that player locks, then locked. One detail line names the local choice and the opponent's. The netplay prompt shows no countdown. Details are on [In-game HUD](In-Game-HUD.md).

### Test automation

In an automated full-match run the input generator answers the prompt through the same capture path a player uses. `QOH99_NP_TEST_REMATCH_ANSWER` selects the answer: unset means rematch, `leave` means decline, `none` means no answer (the timeout decides). To decline, only player 1's side moves the shared cursor, so two sides do not cancel each other; both sides then press.

## The offline prompt

`netOfflineRematchTick` runs once per dispatcher entry in an attended offline versus match. The native loop keeps running; the tick flips the state, watches it, and restores it.

- The doorway and the flip are the same predicate and plan as in netplay.
- Both players share one input surface. The input read hook records each player's real mask for edge detection and hands the game an empty mask while the prompt is open.
- A fresh Left or Right from either player flips the native cursor. A fresh button locks that player's choice.
- The flipped-state invariant is checked on every tick. A deviation restores the saved words and closes the prompt.
- Any NO restores the saved words. The native versus exit then runs to character select.
- Two YES set the match substate to the post-game exit value while the flip is still applied. The native Arcade branch then restarts the match in place with the same roster. When the restart arms, the runtime writes the saved versus state back, marks the formation alive and zeroes both win tallies.
- The offline prompt has no timeout.
- F1 is ignored while the offline prompt is open, because the prompt holds the scene request that the return consumes.

## The theater

The theater is the set of rules for borrowing the native continue screen.

### Doorway eligibility

The flip may happen only when every term holds (`rematchTheaterDoorwayEligible`):

- the match scene is current, and the requested scene is either character select or still the match scene
- a two-fighter or team formation row is applied and the formation is alive
- the scene substate is the post-game exit substate
- the winner-screen verdict names player 1 or player 2
- no slot is vacated and nobody owns a continue
- the post-game timer has counted past its 60-tick gate
- both fighters are human

Anything else writes nothing, and the native versus exit runs unchanged.

### Human versus human

A rematch is an agreement between two people, and the borrowed screen is the one a versus-CPU ending already owns. The test (`rematchTheaterHumanVersusHuman`) is that a versus formation is alive and the engine's committed copy of the CPU slot mask is 0.

An empty vacancy mask is not a CPU check. The live mask is zeroed by match initialisation in every mode, and the formation row is the same for "1P vs COM" and "1P vs 2P". The committed mask is written once at match start and is the only stable record of who is a CPU. Netplay boots the human-versus-human row, whose committed mask is 0. The offline F1 return uses the same test.

### The flip

`rematchTheaterFlipPlan` gives the words written:

| Word | Written value | Why |
|---|---|---|
| formation row | 0 (Arcade) | the shape the native prompt drawer requires |
| scene substate | 2 | the only substate whose handler hosts the prompt |
| requested scene | 2 (the current scene) | parks the pending exit so a tick cannot leave for character select |
| vacancy mask | loser's bit set | makes the prompt draw and holds the post-game timer branch |

The restore writes the saved values back, so a decline resumes the native exit sequence.

### The flipped-state invariant

`rematchTheaterFlippedStateSane` describes the parked state: the match scene, the parked requested scene, the Arcade row, substate 2, a live formation, no continue owner, the loser's vacancy bit, and the matured timer. Any other state means an input edge reached the native Arcade machine. The offline prompt checks it every tick. The netplay prompt clears every button and direction on both slots before each tick, so no edge reaches the native machine.

### Cursor

`rematchTheaterCursorIsYes` is the one reading of the native cursor: 0 is YES, the default at every post-game.

## Files

| File | Holds |
|---|---|
| [RematchTheater.h](../src/netplay/RematchTheater.h) | doorway, flip plan, invariant, cursor rule |
| [RematchPrompt.h](../src/netplay/RematchPrompt.h) | the unused out-of-band agreement machine |
| [GameHooks.cpp](../src/GameHooks.cpp) | the netplay and offline prompt drivers |
| [test_rematch_theater.cpp](../src/netplay/tests/test_rematch_theater.cpp), [test_rematch_prompt.cpp](../src/netplay/tests/test_rematch_prompt.cpp) | tests |

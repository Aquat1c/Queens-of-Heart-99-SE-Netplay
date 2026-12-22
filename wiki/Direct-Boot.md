# Direct boot

Direct boot takes the game from launch to character select, or to a match, without the user touching the menus. The code is [DirectBoot.cpp](../src/game/DirectBoot.cpp) (the state machine and its writes) and [DirectBoot.h](../src/game/DirectBoot.h) (pure policy and the entry points).

## Terms

| Term | Meaning |
| --- | --- |
| Scene | The game's top-level state: 1 menu, 2 match, 3 the versus list and character select. |
| VS row | The row chosen in the versus list. Row 0 is 1P vs COM, row 1 is 1P vs 2P; rows 2 to 5 are team formations. |
| Formation row | The applied versus formation: 0 none (the Arcade and Story state), 1 two fighters, 2 four fighters. It is not a game-mode flag and 0 does not mean "versus". |
| Formation applied | A boolean: a versus formation has been applied. Every versus row sets it. |
| CPU slot mask | Bit n set means fighter slot n is CPU. |
| Confirmation state | A selector's progress per player. Both reach 4 before a two-fighter launch. |
| Launch commit | The native function that turns the selector's cursor, alternate and palette into the final roster bytes and requests the match scene. It is the only writer of those bytes. |
| Attended | A human is at the keyboard and picks characters. |
| Unattended | Nobody is at the keyboard: the runtime probe and the self-test. |

## What the boot does

Menu navigation is done by writing the same state the game's own confirm handlers write, not by key presses. The boot is a small state machine with the phases Menu, VsList, CharSel, Match and Done. It runs on the game thread so its writes land in the frame flow.

1. Menu. Every role waits for the native title and menu path to publish "menu shown". Then the boot writes the end state of the main menu's versus entry: next scene 3, the versus-confirmed flag, formation row 1 and the CPU mask seed. It does not write the formation-applied flag: the versus-list confirm sets it one step later for every row, and this branch is shared with netplay, where any extra frontend write shifts the bootstrap fingerprint and would make two builds of the mod disagree.
2. VsList. The boot sets the row cursor and the game's own confirm flag. The game consumes it and advances to character select.
3. CharSel. What happens here depends on the mode (next section). The boot never sets the confirm flag on this screen: there it means "go back to the versus list".
4. Match. Only the unattended mode stays armed here.

The main menu's Arcade entry writes formation 0, applied 0 and a different mask. Writing those values for a versus boot selects the Arcade launch gate, where one confirmed selector is enough, so P2's character is chosen for them; it also leaves the round-end rule live that turns the loser into a CPU until a button is pressed. Both two-fighter rows are established by the versus-list confirm, so the boot observes that state and does not overwrite it.

## Modes

| Entry point | Used by | Ends at |
| --- | --- | --- |
| `startDirectBootToCharSelect` | attended offline versus (VS Player, VS CPU) | character select; the players pick |
| `startTrainingDirectBootToCharSelect` | explicit Training | the native match handoff, with one controller selecting both fighters |
| `startNetworkDirectBootToCharSelect` | netplay and spectator | character select, ticked by the deterministic frame owner |
| `startReplayDirectBootToMatch` | replay playback | the match, from recorded selector facts |
| `startDirectBoot` | unattended probe and self-test | the match, and again after every game |

`rearmTrainingCharacterSelect` re-arms only the Training selector policy after the match returns to character select. It does not walk the menu or the versus list.

The DLL chooses the mode at startup from the launch config: Training if the Training bit is set, unattended if a probe mode is set or the run mode is self-test, otherwise the attended stop at character select. A Training arm failure fails the launch. See [Diagnostics](Diagnostics.md#startup-order).

### Attended offline

A human launch stops at character select. The players pick characters themselves; this is the same handover point online play uses. Auto-confirming characters is wrong for real play.

At character select the boot only observes. For the two-fighter rows it checks the state the versus-list confirm installed (formation row 1, applied 1, CPU mask 0, P1's selector active, and P2's active on row 1 only) and fails closed on anything else: a different state means the match would start from something no native versus launch can produce. There are no formation, applied-flag or CPU-mask writes on this path.

The CPU mask during character select is 0 for every row. The row's CPU slots are installed only by the launch commit, so row 0 reads mask 0 while the players choose and mask 2 once the match is committed. A row with no native meaning is never admissible.

### Netplay and spectator

The network variant walks the same menus and stops at character select. Each player then picks a fighter with their own controls over the synchronised input stream: the host drives P1, the client P2.

- The state machine advances only when the deterministic frame owner calls `directBootNetworkTick`. The render callback is disabled for this mode, so render cadence can never change simulation state outside the confirmed input timeline.
- The versus-list confirm has already installed the two-human state. The boot does not clear the formation or policy: doing so selects a different native confirmation path while P2 is still browsing. The native selector stays the only owner of cursor, palette, form and confirmation transitions.
- The native row-1 launch starts only after both confirmation states are 4 and its own latch has counted 30 quiet frames. The boot never writes that latch.
- The observed selector contract was derived from one build. The other build's selector is the same code at a shifted address and very likely identical, but that has not been re-derived.

Physical input sampled during the network boot is kept out of the delayed timeline; see [Game policies](Game-Policies.md#direct-boot-input-gate).

### Replay playback

Playback must reproduce the recorded match exactly, and the recording was launched by the native launch commit.

- The boot is armed only once the complete game has been received and validated; the selector facts (characters, alternates, palettes, stage) were verified against the build's catalogs during the caster's preflight. See [Replay runtime](Replay-Runtime.md).
- At character select the boot re-installs the recorded selector facts and steps the confirmation states up to 4 itself. It does not replay frontend presses, so the natural gate's preconditions (fresh edges, portrait settle, announcer voice drain) are not what is reproduced.
- After a short settle window it sets the native confirmation latch to 30 and lets the native launch commit run. Forcing the scene transition instead leaves the placeholder roster bytes the versus-list confirm wrote, and playback then fails its roster check.
- The formation pair is left as the versus-list confirm set it, which is what the recording held. Zeroing it lets match setup overwrite the logical stage and breaks the recorded bootstrap fingerprint.
- The stage selection kind and the resolved logical stage are seeded before match setup. The post-setup stage and catalog proof stays the authority and fails playback closed if native code derives anything else.
- The settle window's start frame is file-scope state that is cleared on every arm. Kept per call it would stay set from the first game and force the transition on the first re-armed frame of the next.

### Unattended

The probe and the self-test need sustained match time with nobody at the keyboard.

- The boot walks the menus and then only waits at character select. A press driver in the hooks plays the screen with real confirm edges through the hooked logical input read: character then palette for P1, the same for P2, then the stage confirm. The native selector consumes them, the native latch counts its own 30 quiet frames, and the native launch gate calls the launch commit, including the per-row CPU mask only it writes.
- This branch performs no writes: no cursor defaults, no confirmation stepping, no latch write, no forced transition.
- The press driver is armed before hooks are installed, so its wrap exists during the first character select. It is served only while `directBootUnattendedFrontendActive()` is true, which holds only for this mode; every other entry point clears the flag.
- At the match-scene boundary the boot checks what the native launch installed: next scene 2, formation row 1, applied 1, and the CPU mask equal to the row's committed mask. The mask is read from the match scene's own copy, because match init has already distributed the original into per-fighter flags and zeroed it by the first observable match frame. A refusal fails the run instead of accepting a match it cannot explain.
- A real versus formation ends a game and returns to character select. The native route re-applies the versus row by itself, so in the Match phase the boot only notices that character select is back and re-arms the CharSel phase. It must not go back through the Menu and VsList phases: the flags they wait for never show on this route. This phase has no timeout; sitting inert is harmless, and a false stall detector would abort an unattended run.

### Training

Training always uses row 1 and lets one controller choose both fighters. `TrainingSelectionPolicy` is pure: the boot supplies memory observations and applies only the writes the policy asks for.

- Character selection reads P2 from P1's input source, so one controller chooses both. Reasserting this also keeps stale offline routing out.
- Native row 1 starts both selectors active. Training deactivates P2 once, then lets the native code activate it after P1 reaches state 4.
- The native handoff can activate P2 on the same step that P1 confirms, and the outer loop can then feed the same physical confirm into P2 later in that one call. `decideTrainingSameCallConfirm` qualifies only that explicit-Training transition. If the observed shape is anything but "only the still-human P2 selector activated on the same source", the native contract was violated and the mutation fails closed.
- After P1 confirms, P2 is held inactive for two complete select steps and until every fight button is neutral. Directions are allowed, so the next cursor move can be prepared. A native cancel from P2 returns to the same path with a fresh release gate.
- Source 0 is kept through the confirmation window so cancel stays on the same controls. On the manual stage screen P2 moves to a neutral source, because the selector would otherwise apply each P1 direction twice, once per selector ring. At the match transition P2 must use its gameplay source.
- A native cancel from P1 returns to the versus list. The boot stays on row 1 and starts a fresh selector generation on re-entry.

Two input gates belong to this mode:

- `TrainingFrontendInputGatePolicy` runs once per managed offline dispatch on the game thread. The input hook only consumes its published decision. Repeated logical reads or duplicate snapshot publication within one dispatch cannot satisfy a two-dispatch release requirement. Closing a menu capture with a synthetic zero is not enough: the policy wants a true physical neutral.
- `TrainingStageInputGatePolicy` starts a new input generation when stage selection begins. The stage screen's first branch accepts a held A as the stage confirmation, so two unique dispatches with every action button released are required before any stage input is served.

Returning from Training gameplay straight to character select bypasses the frontend initialiser that sets the manual stage selector to its default kind and cursor 0, so the previous match's cursor would survive. `decideTrainingReturnedStageReset` applies that reset only for a completed Training return that has reached character select. A first launch, netplay, replay and every other scene are untouched. The logical stage is not seeded: the native stage confirmation stays its only owner.

## Who ticks the boot

- The hooked scene dispatcher is the preferred owner: `directBootOfflineTick` runs immediately before the scene's native dispatcher, at the same boundary network boot uses. Transient menu state cannot disappear before the policy sees it; the "menu shown" state is not guaranteed to survive until the later render callback.
- The scene-1 and scene-3 dispatchers are hooked only for deterministic-timeline, managed-offline and explicit-Training launches. A self-test or bare probe launch hooks only the match dispatcher.
- For those launches the exported `qoh99np_boot_tick` is the fallback. The wrapper's frame callback calls it every frame in every scene on the game thread.
- Ownership is a one-frame token. The dispatcher tick sets it and the render callback consumes and clears it. A sticky latch would disable the fallback forever after the first dispatcher-owned tick, and an unattended run would stop being ticked once the game left the match scene.
- The same render callback also ticks the unattended press driver and the probe.
- The game's message pump is not hooked; it is not callable through a trampoline on either build.

## Timeouts and failure

| Phase | Bound | Result |
| --- | --- | --- |
| Menu, Training only | 600 ticks | fail |
| VsList | 300 ticks | fail |
| Training return to character select | 600 ticks | fail |
| CharSel | 1,800 ticks | fail |
| Match, unattended | none | stays inert |

A failure sets the failed and done flags. Offline callers read `directBootOfflineFailed`, network callers `directBootNetworkFailed`. Ticks are render-rate in the menu and character-select scenes.

## The launch commit address

The launch commit address comes from the native symbol catalog, from one build's column, and a static assert pins it to the value this file has always called. It stays a compile-time constant because the call is unconditional on the game thread; a resolver that can return zero would turn an address question into a control-flow question at a site with no failure path. See [Game builds and addresses](Game-Builds-and-Addresses.md).

## Capture mode

A compile-time switch turns the tick into a log-only capture: it writes nothing and logs every tracked menu and scene variable whenever any of them changes. A manual playthrough then yields the transition map the boot is built from.

## Files

| File | Holds |
| --- | --- |
| [DirectBoot.h](../src/game/DirectBoot.h) | handoff models for two-fighter and network character select, match-entry check, Training policies, entry points |
| [DirectBoot.cpp](../src/game/DirectBoot.cpp) | the phase machine, the writes, the tick ownership token |
| [test_direct_boot_training.cpp](../src/game/tests/test_direct_boot_training.cpp) | Training policies and launch validation |

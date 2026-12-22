# Training internals

This page describes how the offline training product is built: the pure policy modules, the game integration file and its native seams, the command and status ABIs shared with the DirectDraw wrapper, and the transactions that mutate game state. What the player sees is on [Training mode](Training-Mode.md). How the native game behaves (guard, recovery patterns, input parsing, meters) is on [Training game mechanics](Training-Game-Mechanics.md). Training never runs online, in a spectator session or under rollback; it shares the savestate, input and audio owners of the netplay runtime but none of its timeline.

## Where the code is

All paths are under `src/training/`.

| File | What it holds |
|---|---|
| [TrainingTypes.h](../src/training/TrainingTypes.h) | Portable policy enums, limits, `TrainingCommandV1`, `TrainingStatusV1`, the tier ladder, ingress validation, coalescing, the pure resource planners |
| [TrainingGameIntegration.inl](../src/training/TrainingGameIntegration.inl) | The game-thread runtime: step gate, hooks, compose, command handlers, transactions, status publish, logs |
| [TrainingCommandQueue.h](../src/training/TrainingCommandQueue.h) / `.cpp` | Render-thread to game-thread command queue |
| [TrainingStatusPublisher.h](../src/training/TrainingStatusPublisher.h) / `.cpp` | Seqlock that carries `TrainingStatusV1` to the wrapper |
| [TrainingStatusMessage.h](../src/training/TrainingStatusMessage.h) | Status event / mode / tone enums for the HUD status line |
| [TrainingInput.h](../src/training/TrainingInput.h) / `.cpp` | Hotkey edge poll, rearm machine, final fight-mask composition |
| [TrainingDummy.h](../src/training/TrainingDummy.h) / `.cpp` | Dummy posture resolution, guard decision, release gates |
| [TrainingGuardTiming.h](../src/training/TrainingGuardTiming.h) | When the dummy guards (always / after hit / until first block) |
| [TrainingMacros.h](../src/training/TrainingMacros.h) / `.cpp` | Recording and playback state machine, generated sequences, buffered reversal |
| [TrainingRecovery.h](../src/training/TrainingRecovery.h) / `.cpp` | The manual-recovery (tech) controller |
| [NativeRecoveryQualification.h](../src/training/NativeRecoveryQualification.h) / `.cpp` | Byte-level check that the transcribed native recovery functions are the loaded ones |
| [TrainingCombatTools.h](../src/training/TrainingCombatTools.h) / `.cpp` | Trigger controller, trigger journal, frame-advantage tracker |
| [TrainingContactPolicies.h](../src/training/TrainingContactPolicies.h) | Faultless Defence, Blocking, critical and Reduce policies |
| [TrainingActionCatalog.h](../src/training/TrainingActionCatalog.h) / `.cpp` | Generated action families, transition rules and move rows |
| [TrainingPositions.h](../src/training/TrainingPositions.h) / `.cpp` | Position preset planning and validation |
| [TrainingResources.h](../src/training/TrainingResources.h) / `.cpp` | Neutral predicate, resource-policy triggers, round-start validation |
| [TrainingHold.h](../src/training/TrainingHold.h) | Pause / menu hold and frame-step credit |
| [TrainingHitboxOverlay.h](../src/training/TrainingHitboxOverlay.h) | What a box is: classification, geometry, snapshot POD |
| [TrainingHitboxPublisher.h](../src/training/TrainingHitboxPublisher.h) / `.cpp` | Seqlock for the box snapshot |
| [TrainingHitboxOverlayBridge.h](../src/training/TrainingHitboxOverlayBridge.h) | Snapshot to wrapper overlay commands, provider registration |
| `generated/generate_training_action_catalog.py` | Generator for the action catalog table |
| `tests/test_training_*.cpp` | Pure tests plus production source-text checks |

## Design rules

### Pure policy modules

`TrainingCombatTools`, `TrainingRecovery`, `TrainingContactPolicies`, `TrainingGuardTiming`, `TrainingDummy`, `TrainingInput`, `TrainingMacros`, `TrainingPositions`, `TrainingResources`, `TrainingHold`, `TrainingHitboxOverlay` and the planners in `TrainingTypes.h` are pure. Pure means: no game addresses, no memory reads or writes, no hooks, no Win32, no I/O. The integration layer samples one snapshot per admitted step, hands it to the module, and receives a request or an emission. A production source scanner enforces this (see [Tests](#tests)).

Consequences that are relied on elsewhere:

- `TrainingTypes.h` contains no Win32 types, no device identifiers, no pointers and no variable-size storage, and depends on nothing but `<cstdint>` plus the three headers it includes (`TrainingContactPolicies.h`, `TrainingHitboxOverlay.h`, `TrainingStatusMessage.h`). It includes them instead of re-declaring their enums: command ingress must validate against the same tables the hooks and the runtime later read. Two copies is how a command gets accepted for a policy that does not exist.
- The pure archive `qoh99_training` is Win32-free, and `qoh99_training_tests` links it. Anything that needs Win32 (the hitbox bridge registration) is a header included by the integration file.

### Logical input only

All dummy behaviour is expressed as held logical direction or button input. The recovery controller and every dummy policy never write the action id, requested action, immediate-transition request, dispatcher action or handler lifecycle fields of a fighter; those fields appear on the read side only, and the production source scanner checks it. The policy never enables COM ownership and never calls the native AI. Because the recovery controller cannot reach memory, it cannot force a recovery.

Three places do ask the engine for something, each through the game's own mechanism:

- the round-start neutral reset requests a transition through the request / immediate-transition fields exactly as the game's guard initiator does, and lets the engine's initialiser perform it;
- a generated trigger move may be installed through the native forced-action applier (see [Engine action request](#engine-action-request));
- a forced Blocking verdict writes the matcher's own action request (see [Contact policies](#contact-policies)).

### Fail closed, and say why

- A failed read never becomes a guessed value. A status field stays zero with its licence flag clear; a controller emits nothing; a planner returns Corrupt.
- Degradations are counters, never silent fallbacks.
- Refusals are named (an enum or a bit mask), never collapsed to a bool, so a panel can say which term refused.
- An unreleased or stale setting behaves as Off. It does not fail the step, so a stale saved setting cannot disable the dummy.

### Append-only values

Enum values that cross the wrapper boundary, are written to session files or are mirrored on the debug HUD are append-only and never renumbered: `GuardMode`, `DummyStance`, `DummyTech`, `TrainingTriggerEvent`, `PlaybackMode`, `MacroState`, `TrainingActorPoolId`, `TrainingWakeupReversalPhase`, `TriggerJournalKind`, `TriggerJournalCause`, `TriggerSuppressionReason`, `RecoveryBranch`, `RecoveryVerdict`, `TrainingCommandKind`, `PositionPreset`, `CombatContactKind`, `FrameAdvantageState`, `DummyPostureSource`, `StatusEvent`, `StatusMode`, `StatusTone`, the contact policy slot enum and the position-plan error values. Retiring a value means keeping the number, never reusing it, and rejecting it.

## Constants

| Constant | Value | Meaning |
|---|---|---|
| `kTrainingApiVersion` | 1 | ABI version of command and status |
| `kTrainingMacroSlotCount` | 8 | recording slots |
| `kTrainingStateSlotCount` | 8 | savestate slots |
| `kTrainingMacroFrameCapacity` | 3600 | frames per recording |
| `kTrainingCommandCapacity` | 64 | command queue capacity |
| `kTrainingTriggerMaximumDelaySteps` | 240 | trigger delay bound |
| `kTrainingTriggerMaximumChancePercent` | 100 | trigger and throw-tech chance bound |
| `kTrainingTriggerMaximumMoveIndex` | 64 | highest one-based move row; availability is one uint64 mask |
| `kTrainingTriggerMoveValueFlag` | 0x80000000 | marks a trigger value as a move row |
| `kTrainingTriggerRandomMacroSlot` | 9 | "a random recording" (slot count + 1) |
| `kTrainingTriggerEventCount` | 8 | trigger events |
| `kTrainingTriggerJournalCapacity` | 128 | trigger journal entries |
| `kTriggerPendingCapacity` | 16 | pending trigger requests |
| `kTrainingActionCount` | 16 | hotkey actions |
| `kTrainingActorReportCapacity` | 16 | actors reported in status |
| `kTrainingActorOwnerUnknown` | 0xFFFFFFFF | actor owner not resolved |
| `kGuardGaugeFull` | 100 | guard gauge range 0..100 |
| `kExStocksFull` | 9 | EX stocks 0..9 |
| `kExFractionMax` | 53 | EX fraction 0..53 |
| `kExFractionFull` | 0 | fraction of the canonical full state (9 stocks) |
| `kExPendingLaneCount` | 4 | EX pending reservation lanes |
| `kExSpendStateSingle` / `kExSpendStateMulti` | -1 / -2 | EX spend-animation states |
| `kRecoveryDelayStepsMax` | 240 | recovery delay bound |
| `kRecoveryBranchCount` | 6 | recovery branches including the frozen legacy one |
| `kRecoveryAwaitCapSteps` | 4 | steps the controller holds after the last tap |
| `kRecoveryRetryGapSteps` | 8 | quiet steps before a retry |
| `kRecoveryWindowAir` / `Ground` / `Terminal` | 30 / 20 / 10 | native matcher windows, in steps |
| `kTrainingRefillPlayerCount` | 2 | refills address players 0..1 only |
| `kLifeUnitsPerLevel` | 9200 | max life = 9200 x (life level + 1) |
| `kLifeLevelClamp` | 255 | highest life level accepted |
| `kLifeSetStepCapacity` | 5 | writes in a life-set plan |
| `kTrainingMacroAfterResetMax` | 2 | highest after-reset value |
| guard timing window | 1..600 | steps, checked at ingress |
| meter charge interval | 1..60 | steps, default 2 |
| `kHitboxDisplayModeMax` | 2 | from `TrainingHitboxOverlay.h` |
| `kTrainingNeutralHoldSteps` | 2 | WhenNeutral debounce |
| `kTrainingExactIdleHoldSteps` | 11 | fallback idle level (ten complete steps, ready on the eleventh) |
| `kGuardPredictionCapacity` | 32 | guard prediction oracle entries |
| `kTrainingGuardLookaheadTicks` / `kTrainingGuardLookaheadFrames` / `kTrainingGuardLookaheadMaxFrameTicks` | 32 / 24 / 240 | AutoRecord lookahead budget |
| `kTrainingGuardSentinelNominalTicks` | 2 | charge for a "hold until condition" frame |
| `kTrainingGuardPostureHoldSteps` | 10 | AutoRecord posture carried across an evidence gap |
| `kBufferedCommitHold` | 1 | extra ticks the buffered commit press is repeated |
| `kTrainingCommandRingWindowFrames` | 16 | spacing budget for the guard pad (not the game's window) |
| `kTrainingParsePressLead` | 1 | press this many ticks before the response gate |
| `kTrainingChainLastTickIsActionable` | 1 | the chain's last tick is already actionable |
| `kTrainingStunWalkMaxFrames` / `kTrainingStunWalkMaxTicks` | 32 / 240 | stun walk bounds |
| `kTrainingSeedMaxEntries` | 8 | direction entries in a seeded motion |
| `kTrainingSeedBarrierDwell` | 64 | dwell of the barrier entry |
| `kTrainingReversalLeadSlots` / `kTrainingReversalLeadMax` | 64 / 2 | learned per-move lead table |
| `kHitboxSnapshotMaxBoxes` | 88 | boxes per snapshot |
| `kOverlayMaxCommands` | 192 | the wrapper's overlay frame |
| `kHitboxCullMargin` | 64 | off-screen cull margin, pixels |
| `kHitboxMirrorAxisOffset` | 128 | facing mirror axis offset from actor X |
| `kHitboxRegisterRetryMs` | 500 | provider registration retry |

Defaults: trigger chance 100, trigger delay 0, guard mode Off, stance Stand, tech Off, playback Once, facing Relative, recovery modes Off, terminal choice Preserve, resource triggers Off with target Both, meter charge target Both.

`kRecoveryDelayStepsMax` (240) and `kLifeLevelClamp` (255) are training-side sanity clamps, not native quantities. The only thing the game needs is that 9200 x (level + 1) survives its int32 multiply. The three recovery windows are native values.

Resource bounds are declared once, above `validCommandPayload`: a constexpr function may only name constants already declared, and a second spelling of 9 / 53 / 100 is how an ingress bound and a planner bound drift apart.

## The integration file

`TrainingGameIntegration.inl` is included from `GameHooks.cpp` after `ensureRollback()`, inside `namespace qoh99 { namespace { ... } }`. Keeping the native seam there gives training the one production savestate, FPU, input, audio and layout owner without exporting game pointers through the portable core or the renderer ABI.

Several headers are included at file scope by closing both namespaces, including, and reopening them. An unnamed namespace is the same namespace throughout one translation unit, so everything declared above stays visible. The reason: an include nested inside the unnamed namespace defines private copies of the types (`InputDisplayComposer`, `TrainingRecoveryController`, `TrainingHold`, the neutral and episode machines, the recovery qualification) that are distinct from the ones their `.cpp` files compile. Out-of-line members are then unresolved at link time, or the overlay polls a singleton nobody writes. The replay registration bridge has the same constraint: it is inline and owns a function-local "already registered" flag that must be one object program-wide.

Headers pulled in this way: the input-display publisher, the registration bridge, the pure policy modules whose only consumer is this file (recovery, hold, neutral/episode), `NativeRecoveryQualification`, and the box overlay's three layers in dependency order (what a box is, the seqlock, the Win32 registration).

Forward declarations in this file declare only new names. Forward-declaring an existing function puts its signature above its definition, and the source-shape tests anchor their slices on that signature (see [Tests](#tests)).

`trainingFighter` returns a pointer only when the whole fighter object is readable, so a null check is the only guard field reads need. A `static_assert` pins the deepest offset read.

### Roles in code

- `trainingDummySlot()` / `trainingHumanSlot()` name the fighter the dummy policy owns and the one the device owns. Use them wherever the meaning is a role. The player swap decides which slot each role is.
- A second pair names the fighter the dummy settings act on (the defender) and the one applying pressure. It is latched at the pre-step boundary, not asked from the macro runtime, because contact hooks run later in the same step and must agree with the step's decision. Every read of a defender's facing, posture, action state or contact goes through this pair.
- Literal 0 and 1 remain where the meaning is left/right or a fixed side: position presets, the status publisher, hitbox pairs.
- A fighter's slot and its EX owner side are different numbers with different named offsets. Slot indexes the per-slot combat record; side indexes the per-owner combo, match and EX blocks. Indexing one array with the other is the mistake the two names prevent.

## Threads

| Thread | What it does for training |
|---|---|
| Game thread | Everything that touches game memory: the step gate, compose, command drain, transactions, the box reader, `trainingPublishStatus` (only from `trainingOuterTick`), all three seqlock writers |
| Render / present thread | Reads the seqlocks, composes overlay commands, produces commands into `TrainingCommandQueue`, and for menu capture performs one interlocked exchange (`trainingMenuCapture`) |
| Managed keyboard worker | Samples hotkeys into `heldTrainingActions` bits |

Rules:

- The render thread never mutates game-thread state and never reads game memory. The menu hold reason is latched on the game thread from the already-published capture atomic.
- Contact hooks run on the game thread inside native collision. The capture path does not allocate, lock or open files. The contact-policy override gate additionally requires `onClockThread()`; the frame-thread id belongs to the cosmetic-RNG experiment and stays 0 unless that hook installs.
- Settings changed by the wrapper thread are latched once per admitted step (see [Contact policies](#contact-policies)), so a change cannot land in the middle of a native collision transaction.

## Lifecycle

### States and disable reasons

- `TrainingLifecycleState`: Off 0, LaunchRequested 1, CharacterSelect 2, MatchInitializing 3, Active 4, Reinitializing 5, ReturningToCharacterSelect 6, Failed 7.
- `TrainingDisableReason`: None 0, NotTrainingLaunch 1, OnlineMode 2, SpectatorMode 3, SelfTestOrProbe 4, UnsupportedBuild 5, UnsupportedStepBoundary 6, UnsafeScene 7, LayoutInvalid 8, InvariantFailure 9, SnapshotFailure 10.
- `StepAdmissionResult`: None 0, Admitted 1, NativeReturnedZero 2, NativeReturnedOne 3, WrongScene 4, WrongMatchSubstate 5, WaitCountBlocked 6, Paused 7, Frozen 8, ReplayOrSpectator 9, InvariantFailure 10.

Training runs only on an explicit training launch. `trainingRefillEnvironmentReady` is the single offline-sandbox check asked before any game memory is touched; it re-reads the scene itself instead of trusting the caller, and the recovery observation sampler asks the same conditions.

### Hook installation

`installTrainingHooksOnce` runs after the runtime profile is selected.

- Hooks are queued, never enabled directly. A direct enable suspends and resumes every thread. The whole set is applied once (`MH_ApplyQueued`) while the game's main thread is still launcher-suspended. Queueing does not patch code, so a rollback of the transaction still removes created hooks.
- Five exact-contact seams are profile-resolved and qualified independently before any hook is created. Exact throw / block / hit contacts and natural action completion are one atomic feature group: a mismatch removes the whole transaction.
- `trainingQualifyRecoveryEvaluator` runs before the apply, on the path where the hook transaction committed. See [Recovery qualification](#recovery-qualification).
- Optional hooks install after the mandatory group, each on its own: the three contact-policy seams, the Reduce seam and the render-phase hitbox hook. A failure disables one control with an exact reason and leaves training intact.
- The throw-pair installer is hooked as a native symbol only, not as an identity function id. Its entry address is shared by both builds but its interior is a documented semantic edit between them. The selected profile and its curated entry bytes are still required before the hook is created.
- The round reset's prologue stays part of build qualification even though training never calls it, because the native F6 edge still reaches it and must stay suppressed.
- A matching scanner prologue proves the native guard scanners are the expected functions. It is not release qualification for the Auto guard mode.
- Detour conventions: native `__thiscall` targets use a `__fastcall` detour with an unused EDX parameter. The Reduce mash detector is a real `__fastcall` with mode in ECX and victim in EDX. The throw-pair function takes both arguments in registers; its detour always calls the profile-qualified original and reproduces none of it.

### Arming, generations and the reset lists

- Arming (`trainingArmInternal`) is the first timeline of the process; nothing survives from a previous armed session.
- A generation is one character-select-to-match lifetime. `trainingBeginNewGeneration` runs when scene 3 is reached. It restarts the step serial at 0, resets the input-display history (rings cleared, mode None), clears the whole hold reason set including the menu bit (the capture atomic was just cleared), resets the recovery controller against the new generation and clears the wrapper's per-generation mirrors in step.
- `trainingResetPlayerSettings` is the shared list used by both. Membership rule: a value a player chose, with a defined default. Timeline and evaluation state belong to `trainingResetTimelineMachines`. Hooks, telemetry and lifecycle are in neither.
- Contact policy is cleared in both the requested and the latched copy. A fresh generation has every contact policy Native and is indistinguishable from stock play.
- Every reset of the recovery policy goes through `trainingResetRecoverySettings`, which re-applies the measured evaluator qualification so a mode reset cannot drop the release gate.
- Fire and reject counters of the resource policies clear at arm and at generation change, never on the restore path.
- The learned reversal lead table is cleared on every generation change (`trainingReversalLeadReset`).

### Character select handoff

- The selector detour preserves the native transition exactly once, then applies the post-call handoff policy.
- P2 is returned to inactive before the native selector advances to slot 1, so P1's same physical confirm is not consumed for P2 in the same outer-loop call. DirectBoot's release policy reactivates P2 after two neutral selector steps.
- DirectBoot moves the second selector ring to source 1 for the stage screen; training owns that lane as neutral so one P1 direction cannot move the cursor through both rings.
- Source 0 is owned until the P2-confirm generation has produced two action-button-neutral dispatches. Directions do not block that requirement but cannot move the stage cursor until the gate arms. Source 0 is also owned while unready, captured or rearming. Once armed, ordinary training falls through to the managed offline evaluator; only the live E2E role keeps the override.
- Menu capture also neutralizes menu and character-select reads, because the managed input worker is not covered by the wrapper's native DirectInput suppression.

### Return to character select

`trainingBeginReturnToCharacterSelect` is a teardown, not a new session. The rule is: timeline state goes, settings stay.

- The overlay publishes "nothing to draw" but the input rings are kept. The generation changes only when scene 3 is reached.
- Any latched one-shot refill is dropped: no pending native write may cross the scene change.
- The recovery controller, the neutral debounce and the two episode machines are reset. Recovery modes and resource triggers survive until the new generation.
- Training's own hold is released, or the next generation could never admit a step.
- The last-hit description and the macro runtime are reset.
- The config overlay is undone (`trainingRestoreOriginalConfigInMemory`).

After the return is armed the caller stops too. The step gate returns 0 (the native match-return path) and discards the scratch image; `g_trainingReturningToSelect` makes `trainingAdmitAfterNativeGate` return early. Continuing would re-apply the config overlay (infinite time, ExtraFunction, WaitCount) that the return just undid, compose input for a match that is tearing down, and let a reset or load write into an image the scene change discards. The same check exists after the command drain and after the hotkey table.

There is one exit. The F1 hotkey handler calls the same function the `ReturnToCharacterSelect` command dispatches; it does not enqueue a command. A second path could leave a return half-armed by one caller and reverted by the other. Neither the action nor the command is image-mutating, and they must agree: otherwise one route out of a match captures a snapshot the other does not, against the same tearing-down image.

### Live E2E hooks

These are inert in production.

- A map-visible volatile word lets the owned harness pulse the native selector without keyboard or window automation. The environment gate is sampled once while explicit training is armed; ordinary launches leave it zero and unreachable.
- Mailbox: the harness writes a bounded payload while the process is suspended and publishes the request id last. The game thread reads the payload only after seeing the id, builds the canonical command locally (supplying all ABI and lifecycle fields, so test memory cannot spoof ABI or generation) and routes it through `TrainingCommandQueue`. It never invokes a handler directly. Status words are mirrors only. On completion the publication word is withdrawn before the payload is cleared.
- An observation-only copy of the last composed input pair exists for the mailbox; no gameplay path reads it.
- For the damage-detour proof the harness publishes only an id. Victim, cause and damage are derived and validated on the game thread after the pre-step scratch exists and after `g_trainingStepPending` is true.

## The step gate

### Admitted steps

Training hooks the game's step dispatcher as its step gate (`hkTrainingStepGate`). One admitted step is exactly one native simulation iteration and one direction-history frame. Every controller advances once per admitted step. Paused frames, frame-step holds, rejected steps and render-only iterations advance nothing.

Two serials exist:

- `g_trainingStepSerial` counts admitted real steps. It is incremented immediately before compose; the held path returns before it.
- `g_trainingPollSerial` increments on every qualified gate call, admitted or held. The action poll is keyed on it so hotkeys work while training holds the simulation.

Every pure module is idempotent for a repeated serial (several native logical reads inside one step get the same cached answer) and fails closed on a backwards serial.

### Order inside one gate call

1. `trainingClearNativeDeveloperEdges` clears the native F-key latches and repairs the fatal-hit-disable flag to 0.
2. If a mutation has failed, only the recovery command is drained and the gate forces either the native return path (0) or a no-step hold (1). See [Failure handling](#failure-handling).
3. Until the first action-0 round image exists, neither fighter receives input that could skip that boundary. This lasts through the round intro and makes capture availability an invariant. The image capture runs here, at the qualified pre-step boundary.
4. One action poll (`TrainingInput::pollActions`), from the same read that latches the menu hold reason (`TrainingHold::setMenuCaptured`).
5. Step latches: the contact-policy snapshot, the defender/pressure role pair, the command-side stand-down copy.
6. Command drain (`trainingDrainCommands`). The transaction image is captured after the first real dequeue. If the drain armed the return to select, the gate returns 0.
7. The hotkey table (`trainingApplyActionEdges`). It early-returns under menu capture. If the F1 edge armed the return, the gate returns 0.
8. `trainingConsumeRefillRequests`, then, gated on the step serial having moved, `trainingConsumeResourcePolicies`, the both-fighters-neutral predicate and the round-start neutral validation, in that order.
9. The shared postcondition: `trainingInvariantsHold`. A bad write from any of the stages above is caught by the same check and scratch restore.
10. The transaction image is replaced with the exact state the native step is about to consume.
11. `trainingAdmitPausedFrame`. A held frame returns 1 here (the game's own no-step return) and issues a presentation-only repaint.
12. The pre-simulation throw-reception state is primed, after any load or reset and only for a frame that will be admitted, so post-step observation can tell a new reception from one already in a restored image.
13. `++g_trainingStepSerial`, then `trainingComposeInputForStep` (see [Input composition](#input-composition)).
14. The native step runs. Detours only append compact facts.
15. The post-step observer consumes the facts: contact batch, trigger controller, frame advantage, response watch, state log, frame trace.
16. `trainingFinalizePendingStep` zeroes `g_trainingFinalInput` when the tick wrapper returns.

Stage 8 sits before `trainingAdmitPausedFrame` and before the serial increment. The serial guard makes it tick once per admitted step, so the tick observes the previously admitted step, which is the step whose simulation produced the state. Without the guard the AfterCombo settle counter and the neutral debounce would advance in wall-clock time while the hold stops the simulation.

After the native system-word collection, Delete and F12 are removed again before the caller can see those debug transitions. Every exit of the native tick returns 1, so a caller cannot tell a held frame from a normal one by the result.

### Native developer edges and invariants

`trainingClearNativeDeveloperEdges` is a pure suppressor. It reads nothing and acts on nothing; it clears the native F-key edge latches (F2..F9, F11, F12, Delete) on every gate call, including non-simulating frames. F1 is free on the game's side.

- The game's scanner latches the keyboard edges every frame regardless of the ExtraFunctionEnable config gate (the gate wraps only the joystick block). Only the dispatcher consults the gate, and two of its branches do not: the F4 fatal-hit-disable toggle and the F12 freeze/abort block. So clearing is load-bearing.
- Each native key mutates state training owns or asserts on: F2/F3 hand a fighter to the COM (the invariant requires both player COM bits clear); F4 flips the fatal-hit-disable flag; F5 changes scene mid-step; F6 runs the whole native round reset; F7 writes the native hitbox flag that training re-asserts; F8/F9 fight the admission gate; F12/Delete freeze or abort the match. A live one fails training closed on the next step.
- The suppressor must never act on a latch. The physical keys are reusable as training hotkeys because the two paths are separate objects: the native latch bytes are filled by the game's own DirectInput scanner, while a training hotkey arrives from the managed keyboard worker as a `heldTrainingActions` bit. A latch reader inside the suppressor would be a second producer for one physical press: a double toggle for the hitbox key, a silent double refill for the refill key.
- The fatal-hit-disable flag is repaired to 0 on every gate call (preserve/repair, never "set": 0 is the native default at match start) and `trainingInvariantsHold` asserts it unconditionally. The flag is never used as a refill because it is not one: settled damage evaporates, every owner gains EX fraction every frame, and five resource checks act as if stocks were available. Training's damage floor is strictly broader anyway, because it also covers a second fatal branch the flag never gated.
- ExtraFunctionEnable stays 0. Arming it would not make the F-keys usable and would add a live `joyGetPosEx` poll inside the step-gate function every tick, a non-deterministic device call. The live E2E script asserts it is 0.
- The native pause byte and the native F8/F9 edges stay untouched; `trainingInvariantsHold` asserts this. The config overlay forces the pause byte to zero and the qualified gameplay gate requires it zero.

## Hold, pause and held frames

`TrainingHold` owns pause, menu hold and frame step. It is applied by returning 1 from the step gate.

- `TrainingHoldReason` is a bit set: User (bit 0, TogglePause or a frame step outside the menu) and Menu (bit 1, ImGui capture). The simulation is held while any reason is set. A reason set is needed so the menu hold composes with the user's pause: entering the menu while paused and leaving it leaves the user still paused.
- Neither reason writes the game's native pause byte. A second owner would fight the config overlay every frame.
- It is not thread-shared.
- `toggleUserHold()` flips only the user reason and clears credits: an unspent credit belongs to the pause it was granted under.
- `requestFrameStep()` grants one credit. Outside the menu it also sets (never toggles) the user reason: step and stay paused. While the menu is already holding, the credit borrows that reason and no user pause is created.
- A credit releases exactly one step regardless of which reasons are set. It saturates at one. Grant and consumption happen inside the same admission call, so no credit survives a frame boundary. A menu transition neither consumes nor grants a credit.
- `setMenuCaptured()` is idempotent and is latched every qualified frame (not on an edge) from the same read that produces the poll's `menuCaptured`. It must run before `admit()` in the same call so zero simulated frames leak between capture toggling and the hold engaging.
- `admit()` runs once per qualified frame. Result fields: `admit`, `consumedCredit` (so the caller can say "stepped one frame"), `presentHeldFrame`, `reasons`. A running hold reports no reasons and consumes nothing.

On a step admitted by a credit while the menu is open, the menu is still capturing. The recovery controller cannot fire on it (stand-down bit MenuCaptured).

### Held-frame presentation

A held frame simulates nothing but must still reach presentation; `admit` and `presentHeldFrame` are two separate outputs. When the hold makes the game's gameplay gate return early, the native frame function returns long before the display-list flush that issues the completed-frame blit. The ImGui overlay is composited in the wrapper during that blit, so without it the menu and the always-on input viewer vanish behind a frozen picture.

- `trainingAdmitPausedFrame` returns true when the frame may become a simulated step. False means held, and the repaint (`trainingRepaintHeldFrame`) is issued from the same decision: zero simulated frames, one presented frame.
- The repaint is presentation only. It asks the ddraw wrapper to repaint the already published frame.
- A running frame and a stepped frame are never present-eligible: the game draws and blits them itself, and asking twice would create a second presentation owner. The held frames either side of a step are present-eligible.
- Routes that are not used: the frame-loop owner config field (renders nothing, and is in the saved and hashed config region); the F12 freeze byte (cleared every frame by the overlay and required clear, the gate refuses to run while set, it opens the native freeze menu, and its path mutates hashed state per effect actor); re-executing the last display list (contains raw callbacks and would go through the frame-commit protocol).
- The presenter is resolved lazily. Failure is logged, not fatal: an older ddraw.dll keeps the old behaviour. Repaint and miss counters are bounded and logged for support.

## Hotkeys and actions

- `TrainingAction` bit indexes are used only by process-local held/edge masks. Nothing of them crosses the wrapper ABI, so appending an action is free. `kTrainingActionMask` covers the 16 bits; `isCanonicalTrainingActions` rejects stray bits, from a wrapper or a poll. Earlier actions keep their bits when one is appended.
- Bindings live in the caster-owned shared mode table (see [Input](Input.md)); this header owns no key table.
- `TrainingInput::pollActions` is the single producer of edges: strictly rising, one per physical press. There is no local latch anywhere else.
- Hotkey edges call their command handler directly (`trainingApplyActionEdges`); they are not enqueued.
- Level actions fire on every admitted step while held: exactly ChargeExFraction and RefillAll (`kTrainingLevelActionMask`). A level action must not be image-mutating, or a held key would rewrite the savestate image every step.
- TogglePause and FrameStep drive training's own hold. They never use the native pause byte or the native F8/F9 edges.
- Stance, auto-tech and the three refills are commands only; they have no action bit.
- `TrainingInputStep` has no action field. The only path from a hotkey into a composed step is the rearm verdict, so a hotkey bit cannot enter the fight wire or the input strip.

### Transaction classes

| Classification | Members | Meaning |
|---|---|---|
| `trainingImageMutatingActionMask()` | ResetPosition, ResetPositionRoundStart, LoadState | Can replace or reposition the whole native deterministic image; the pre-step recovery snapshot must exist before they run |
| `commandOwnsNativeImageTransaction(kind)` | ResetPosition, ResetRoundStartNeutral, LoadState | The handler may restore the pre-command scratch image on failure, so admission serializes them |

- ResetPositionRoundStart is the same transaction as ResetPosition with the preset pinned. If it were missing from the mask, a failed reset would have nothing to roll back to and `trainingRestoreScratchOrFailClosed` would fail the whole session closed on a reset that merely did not commit.
- ResetRoundStartNeutral repositions through the same planner, so it undoes as much and is serialized the same way.
- Not image-mutating: ReturnToCharacterSelect, RefillAll, ToggleHitboxes, CycleDummyStance, CycleGuardMode. A refill or a resource set is a validated component transaction (four validated words in one record) with its own local undo. Serializing one as an image transaction would let a refill roll back a reset. The two cycles are pure policy settings.
- Invariant: an action and the command it drives must agree on what they may undo.

## Command path

### Queue

`TrainingCommandQueue` is a fixed-capacity (64) single-producer single-consumer queue. The render thread is the only producer, the game thread the only consumer. Neither path allocates or blocks. Each side owns its own cursor increment.

- Validation before publication: generation, ABI (the caller-supplied byte count is checked independently against `command.structSize`), payload, and per-generation command id.
- Ids start at one and increase without wrapping inside one training generation. A generation change resets the producer-side id floor.
- Rejected commands never reach the ring. A queue-full rejection does not consume the command id, so a retry with the same id is legal.
- The game thread publishes lifecycle generations. Queued commands are not destructively cleared on a switch; the consumer observes and discards stale generations. A generation can change between validation and publication; publishing is still memory-safe and the consumer's generation check rejects the stale entry. The producer never overwrites a live slot and never rewinds a cursor. The runtime rechecks the generation again immediately before using a command.

### Command struct and results

`TrainingCommandV1` is 32 bytes, all u32, no padding: `apiVersion`, `structSize`, `trainingGeneration`, `commandId`, `commandKind` (offset 16), `slotOrSetting`, `value`, `flags` (offset 28).

| `CommandIngressResult` | Value |
|---|---|
| Accepted | 0 |
| NullCommand | 1 |
| ApiVersionMismatch | 2 |
| StructTooSmall | 3 |
| StaleGeneration | 4 |
| NonMonotonicId | 5 |
| InvalidKind | 6 |
| InvalidPayload | 7 |
| QueueFull | 8 |

| `CommandAckResult` | Value |
|---|---|
| None | 0 |
| Applied | 1 |
| RejectedUnavailable | 2 |
| RejectedUnsafeScene | 3 |
| RejectedInvalidSlot | 4 |
| RejectedInvalidSetting | 5 |
| RejectedStaleLayout | 6 |
| NativeValidationFailed | 7 |
| SnapshotFailed | 8 |

The acknowledged command id and result, the queue depth and the drop count are published in the status. The wrapper sends commands and never assumes one arrived.

### Ingress validation

- `isValidCommandKind`: strictly between None and Count (1..48).
- `validCommandPayload` range-checks every kind at ingress, so an incoherent pair is rejected before it reaches game memory. An unexpected payload is refused, not reinterpreted. Unused fields must be zero for most kinds, so an older wrapper's spare field is never reinterpreted.
- A range check is not a release check. "Is a declared value" and "is released" are separate answers: an unreleased guard mode passes ingress and is refused by `guardModeReleaseQualified`, so the menu can tell "unreleased" from "malformed".
- Ingress bounds name the highest declared enumerator instead of a literal (`GuardMode::AutoRecord`, `kHitboxDisplayModeMax`). An appended mode has to widen the bound deliberately. If it is forgotten, the new mode fails at ingress before any gate is consulted, which shows on screen as a dead menu entry.
- Retiring a command or a value: keep the number, never reuse or redefine it, and reject it at ingress. Struct-size negotiation can detect a struct that grew. It cannot detect a kind whose meaning changed. Rejecting makes an old wrapper's press a visible drop. Old wrapper with a new DLL: refused on the payload. New wrapper with an old DLL: a kind at or past `Count` is refused on the kind itself.
- An out-of-range refill target addresses nobody. It never defaults.

### Command list

Value contract per kind, as `validCommandPayload` enforces it. "zero" means the field must be 0; "-" means unchecked.

| Id | Kind | slotOrSetting | value | flags |
|---|---|---|---|---|
| 0 | None | invalid | | |
| 1 | ResetPosition | - | PositionPreset 0..5 | - |
| 2 | SaveState | state slot 0..7 | - | - |
| 3 | LoadState | state slot 0..7 | - | - |
| 4 | ClearState | state slot 0..7 | - | - |
| 5 | ClearMacro | macro slot 0..7 | - | - |
| 6 | ToggleRecord | - | - | - |
| 7 | TogglePlayback | - | - | - |
| 8 | StopMacro | - | - | - |
| 9 | SelectMacroSlot | macro slot 0..7 | - | - |
| 10 | SelectStateSlot | state slot 0..7 | - | - |
| 11 | SetGuardMode | - | GuardMode 0..6 | - |
| 12 | SetGuardDuringPlayback | - | 0/1 | - |
| 13 | SetPlaybackMode | - | PlaybackMode 0..3 | - |
| 14 | SetFacingPolicy | - | FacingPolicy 0..1 | - |
| 15 | SetHitboxDisplay | - | 0 off, 1 overlay, 2 native | - |
| 16 | ReturnToCharacterSelect | zero | zero | zero |
| 17 | SetHpRegen | retired: always rejected | | |
| 18 | SetStance | zero | DummyStance 0..2 | zero |
| 19 | SetTech | zero | DummyTech 0..1 | zero |
| 20 | RefillLife | zero | TrainingRefillTarget 0..2 | zero |
| 21 | RefillGuardGauge | zero | TrainingRefillTarget 0..2 | zero |
| 22 | RefillExMeter | zero | TrainingRefillTarget 0..2 | zero |
| 23 | SetLifeValue | target 0..2 | life units >= 1 | zero |
| 24 | SetExMeter | target 0..2 | stocks 0..9 | fraction 0..53; must be 0 at 9 stocks |
| 25 | SetGuardGaugeValue | target 0..2 | 0..100 | zero |
| 26 | SetHealthPolicy | target 0..2 | ResourceTrigger 0..4 | zero |
| 27 | SetExPolicy | target 0..2 | ResourceTrigger 0..4 | zero |
| 28 | SetGuardGaugePolicy | target 0..2 | ResourceTrigger 0..4 | zero |
| 29 | ResetRoundStartNeutral | target 0..2 | zero | zero |
| 30 | SetRecoveryPolicy | RecoveryPolicySlot 0..4 | ManualRecoveryMode 0..4 | zero |
| 31 | SetRecoveryTiming | zero | delay steps 0..240 | randomMin low 16, randomMax high 16; each 0..240, min <= max |
| 32 | SetTerminalRecoveryChoice | zero | TerminalRecoveryChoice 0..3 | zero |
| 33 | TogglePause | zero | zero | zero |
| 34 | FrameStep | zero | zero | zero |
| 35 | SetMeterChargeConfig | target 0..2 | interval 1..60 | zero |
| 36 | SetThrowTechChance | zero | percent 0..100 | zero |
| 37 | SetTriggerConfig | TrainingTriggerEvent 0..7 | 0 off, 1..8 slot, 9 random, or move flag + row 1..64 | delay low 16 (0..240), chance high 16 (0..100) |
| 38 | SetFrameAdvantageEnabled | zero | 0/1 | zero |
| 39 | SetDebugOverlayEnabled | zero | 0/1 | zero |
| 40 | SetStateChangeLogEnabled | zero | 0/1 | zero |
| 41 | SetNativeHudMask | 0 global, 1 P1, 2 P2 | new visible mask | zero |
| 42 | SetFrameTraceEnabled | zero | 0/1 | zero |
| 43 | SetContactPolicy | contact policy slot 0..5 | policy value for that slot | zero |
| 44 | SetExRestoreTarget | 0 unpin, 1 pin | unpin: 0; pin: (stocks << 16) or fraction | zero |
| 45 | SetMacroAfterReset | zero | TrainingMacroAfterReset 0..2 | zero |
| 46 | SetGuardTiming | zero | TrainingGuardTimingMode 0..2 | window 1..600 steps |
| 47 | SetPlayerSwap | zero | 0 P2 is dummy, 1 P1 is dummy | zero |
| 48 | BeginPreRecord | zero | zero | zero |
| 49 | Count | invalid | | |

Notes per command:

- SetHpRegen (17) is a reserved kind with no effect. Driving the game's broad fatal-hit-disable flag is forbidden by the design (see above), so every payload is refused, so an old wrapper's "Full HP/Meter" press is a visible drop. Refills are the explicit one-shots instead.
- SetStance / SetTech (18, 19) are pure held-input settings: no game memory, no native helper, nothing written into a macro slot.
- Convention split that must not be unified: kinds 20..22 carry their target in `value` with `slotOrSetting` zero. That is frozen because a shipped wrapper emits it. Kinds from 23 on need two numbers, so the target (or policy slot) rides `slotOrSetting` and the setting rides `value`. This is also why sets are separate commands and not a parameter on the refills.
- SetLifeValue (23): zero is reserved for preserving the endless-round floor, not for authoring. The upper bound 9200 x (life level + 1) is only knowable at the simulation boundary, so `planLifeSet` enforces it against the live config.
- SetExMeter (24): the "9 stocks means fraction 0" coupling is native, so 9 with a nonzero fraction is rejected, not coerced.
- ResetRoundStartNeutral (29): reproduces the values the game's own round reset installs, through the game's own transition request and the RoundStart preset. It never calls the native round reset, which restarts the round in everything but name. It never touches the guard gauge or EX: the native reset zeroes the gauge (a downgrade) and preserves stocks and fraction (so there is nothing to reproduce).
- SetRecoveryTiming (31): packed so one command carries the whole timing triple. min > max is rejected rather than swapped; a swapped range is a UI bug and fixing it silently would hide it.
- TogglePause / FrameStep (33, 34) exist as commands so the ImGui menu can step a frame while it holds the game.
- SetNativeHudMask (41): three idempotent writes rather than one packed word, because a dragged checkbox row emits a burst and only the final value matters. Ingress bounds only the selector and refuses stray flags; the policy range-checks the mask against the declared bits. The handler does a read-modify-write of the requested mask through the exported setter, never the effective mask: that would write forced-visible bits back into the profile, and a both-sides group could not be cleared by two commands.
- SetFrameTraceEnabled (42): pure observation. It writes a CSV and touches no game state.
- SetContactPolicy (43): one kind for all six slots (Faultless dummy 0, Parry dummy 1, critical P1 attacks 2, critical P2 attacks 3, Reduce P1 hit 4, Reduce P2 hit 5). Slot and value are validated together by `contactPolicyAssignmentValid`, because the legal range of the value depends on the slot: `ForceRandomRoll` (4) is valid for a critical slot and invalid for the parry slot. Applying an invalid pair returns false and changes nothing, so a malformed command cannot half-apply.
- SetGuardTiming (46): mode and window travel together so the pair can never be half-applied. The ranges mirror `TrainingGuardTiming.h`, which validates again on apply. A fresh trigger or guard-timing configuration starts from fresh state: no countdown, no spent block, armed.
- BeginPreRecord (48): enters `MacroState::PreRecord`. ToggleRecord starts the capture from there. StopMacro leaves without touching the slot.

### Trigger value encoding

- `TrainingTriggerConfig`: `macroSlot` (0 none, 1..8, or 9 random), `chancePercent`, `delaySteps`, `moveIndex` (one-based row). Exactly one of `macroSlot` / `moveIndex` may be nonzero. `trainingTriggerConfigValid` enforces all bounds.
- On the wire a move is `kTrainingTriggerMoveValueFlag | oneBasedIndex`. The index sits in the low 16 bits; any other bit set makes the value invalid (`isEncodedTrainingTriggerMoveValue`). An invalid index encodes to 0.
- The move bound lives in `TrainingTypes.h` so ingress can reject bad values without depending on generated data. The generated move catalog asserts its real maximum stays below the bound.
- A response either plays a recording or issues one move from the recovered native command catalog. Neither path writes an action state directly.

### Coalescing

`commandMayCoalesce` returns true for idempotent settings, where a dragged control emits a burst and only the final value matters: SelectMacroSlot, SelectStateSlot, SetGuardMode, SetGuardDuringPlayback, SetPlaybackMode, SetFacingPolicy, SetHitboxDisplay, SetStance, SetTech, SetHealthPolicy, SetExPolicy, SetGuardGaugePolicy, SetRecoveryPolicy, SetRecoveryTiming, SetTerminalRecoveryChoice, SetMeterChargeConfig, SetThrowTechChance, SetTriggerConfig, SetFrameAdvantageEnabled, SetDebugOverlayEnabled, SetStateChangeLogEnabled, SetNativeHudMask, SetFrameTraceEnabled, SetContactPolicy, SetExRestoreTarget, SetMacroAfterReset.

- Never coalesced: the three refills, the Set*Value one-shots, ResetRoundStartNeutral, TogglePause, FrameStep, return to character select, retired kinds, and every toggle or transaction. Coalescing two refills swallows the second; coalescing two FrameStep presses swallows a step. A value set is a mutation, not a setting.
- SetContactPolicy coalesces per slot. A Faultless change must never swallow a critical change.
- SetGuardTiming, SetPlayerSwap and BeginPreRecord are not in the coalescing list.
- The classification is exhaustive over all kinds, so a new kind cannot be left unclassified.

### Draining and the transaction image

`trainingDrainCommands` and `trainingApplyCommand` run at the admitted pre-simulation boundary.

- The recovery transaction image (the scratch image) is established only after the consumer has dequeued its first command, and before any handler can mutate native or training state. Capturing inside the drain after a real dequeue removes the queue-depth check/use race. Only Reset and Load replace the whole native image, so only they need the snapshot up front.
- One image covers the training-only prefix and exactly one whole-image transaction. Reset or Load may restore the stable scratch on validation failure, so a later command or the physical Reset edge in the same admitted step must not reuse that older image. An acknowledged image mutation can never be undone by a later command or hotkey in the same native step.
- `imageTransactionConsumed` means a queued whole-image command owns this step. The hotkey table then skips its own image-mutating actions and they wait for the next step. The edge is already consumed by the poll, so it is not replayed later. The physical reset key takes a fresh image of the committed result instead of being dropped.
- Release gates are applied here: guard modes via `guardModeReleaseQualified`, tech via `dummyTechReleaseQualified`, recovery modes via `evaluatorQualified`.
- Pause commands toggle training's own hold (user reason only).

### Replay HUD-only channel

`trainingReplayNativeHudTick` is local replay's only tick into training. It publishes the native-HUD slice, keeps the UI channel registered and services one command kind. Every command except SetNativeHudMask is refused, not deferred: a Reset, Refill or Load during playback would mutate a recorded timeline, and a deferred command would apply later when training starts. With `hudOnly` registration everything else in the status is zero and `explicitTrainingPresent` stays 0, so the wrapper draws no training page. See [Replays](Replays.md).

## Status ABI

### General rules

- `TrainingStatusV1` is an immutable wrapper-facing snapshot. Booleans are u32 so C and C++ consumers agree on layout. 64-bit serials are split into low/high words so the layout is identical on x86 and x64. Signed quantities are carried as two's-complement int32 bit patterns in a u32 slot and rendered with an explicit cast.
- The struct is a standard-layout, trivially copyable POD with no padding and a size that is a multiple of 4. `TrainingStatusPublisher`'s seqlock copies it as uint32 words. Everything appended after the v1 prefix is u32 only: a char array or a 64-bit member there breaks publication at compile time.
- The three text fields (`disableText`, `statusText`, `resultText`, 96 chars each) are always NUL-terminated by the publisher. They are optional UI detail; the numeric enums are authoritative.
- Append-only rule: the first 568 bytes (`kTrainingStatusV1BaseSize`) are the frozen v1 prefix. New fields go at the end of the struct, after the char arrays, never beside the numbers they belong with. Inserting earlier shifts the three strings and makes a mixed DLL/wrapper pair read strings as numbers. No size check can catch an insertion; only a consumer compiled with the old layout notices.
- A new release that appends fields gets its own tier constant. Fields from different releases are never folded into an existing tier.
- Fixed-width arrays let an older wrapper negotiate a lower tier without seeing a partial array. Trigger arrays are indexed by the append-only `TrainingTriggerEvent` ordinal; adding an event without a new status tier would move the scalar tail, so the count and boundaries are pinned.
- Tier and valid flag answer different questions. The tier says "do these bytes exist in the pair I am talking to". The valid flag says "did the native read succeed this publish". Conflating them either hides a field that is present or presents a zero that was never measured.
- Valid-flag rule: on any failed native read the publisher leaves the fields zero and clears the flag. That pair is the whole "not available" marker. There is no sentinel value, because every quantity has a legal zero.
- Readouts are gated on `inMatchReady` by the publisher: the fighter table and combo pools stay readable after a match ends until the next match sets up, so an ungated read would render the previous match's numbers as live.
- Nothing in the status is an input to a decision. The "last*" contact fields, `guardTimingArmed` and `triggerSuppressionReason` are reports of decisions already taken.
- Widening a field's meaning without a version bump is allowed only when it degrades gracefully both ways. `hitboxRequested` is a `HitboxDisplayMode` (0 off, 1 overlay, 2 native) in a field that released wrappers treat as a bool: an old wrapper reads any nonzero as "on" and can still turn boxes off; a new wrapper talking to an old runtime has value 2 rejected at ingress as a visible drop. A version bump would make the wrapper null the whole provider, and a mixed pair would lose the entire training UI with no diagnostic.

### Tier ladder

`kTrainingStatusV1SizeTiers` lists every released size, ascending, ending at the current `sizeof(TrainingStatusV1)`. `kTrainingStatusV1TierCount` is 23.

| Size | Tier constant | What the block ending at this size added |
|---|---|---|
| 568 | `kTrainingStatusV1BaseSize` | Frozen v1 prefix: lifecycle, capability flags, scene, characters, facing, final input masks, COM words, guard mode and classification, endless round / infinite time, admission result, macro and state slot fields, hitbox requested / effective, command ack and queue fields, the three 96-char texts |
| 696 | `kTrainingStatusV1CombatTier` | `combatReadoutValid`, dummy stance and tech, effective life / life max, guard gauge, EX stocks and fraction, the per-hit damage facts, the combo readouts |
| 812 | `kTrainingStatusV1FighterTier` | The two life-component blocks (current, pending, reserve, settle timer), `fighterReadoutValid`, the raw fighter window for both fighters (action state, frame, lock end, anim frame, next action, transition flag, previous action, move-gate byte, position X/Y) |
| 1072 | `kTrainingStatusV1RecoveryTier` | 65 words in four groups shipped together: `holdReasons`; the AutoHeuristic counters and posture classes; the resource-policy / neutral block; the native recovery block |
| 1080 | `kTrainingStatusV1WallTier` | The two raw wall-contact words |
| 1096 | `kTrainingStatusV1RecoveryDiagTier` | The four recovery refusal diagnostics: evaluator reason, stand-down mask, armable mask, taps emitted |
| 1104 | `kTrainingStatusV1MeterChargeTier` | Meter charge target and interval |
| 1300 | `kTrainingStatusV1CombatToolsTier` | `combatToolsReadoutValid`, throw-tech chance and counters, trigger macro-slot / delay / chance arrays and counters, frame-advantage fields |
| 1340 | `kTrainingStatusV1ActionTriggersTier` | Trigger move catalog id, per-event move index array, last move index |
| 1404 | `kTrainingStatusV1DebugOverlayTier` | Debug overlay enabled, debug step serial, debug logical masks, freeze frames, response-ready flags, guard-cancel ready, wakeup reversal fields |
| 1420 | `kTrainingStatusV1StateLogTier` | State-change log enabled / records / failed, trigger suppression reason |
| 1624 | `kTrainingStatusV1ActorPoolTier` | Actor pool valid, live count, reported count, three 16-entry arrays (action, owner, slot) |
| 1652 | `kTrainingStatusV1NativeHudTier` | Native HUD owner, effective global/P1/P2 masks, unavailable global/P1/P2 masks |
| 1664 | `kTrainingStatusV1NativeHudRequestedTier` | Requested global/P1/P2 native HUD masks |
| 1680 | `kTrainingStatusV1FrameTraceTier` | Frame trace enabled, rows, failed, capped |
| 1688 | `kTrainingStatusV1FrameAdvantageGapTier` | Frame-advantage gap valid and gap frames |
| 1808 | `kTrainingStatusV1ContactPolicyTier` | 30 words: 4 policies, 3 availability flags, 2 support flags, 1 dummy fractional meter, 2 contact-step words, 4 Faultless, 3 Parry, 11 critical report words |
| 1820 | `kTrainingStatusV1ExRestoreTargetTier` | EX restore pinned, stocks, fraction |
| 1824 | `kTrainingStatusV1MacroAfterResetTier` | Macro-after-reset setting (one word) |
| 1852 | `kTrainingStatusV1ReducePolicyTier` | Reduce P1/P2 policy, availability, four report words |
| 1864 | `kTrainingStatusV1GuardTimingTier` | Guard timing mode, window, armed |
| 1868 | `kTrainingStatusV1PlayerSwapTier` | Player swap (one word) |
| 1888 | `kTrainingStatusV1StatusMessageTier` | Status event kind / detail / sequence, status mode kind / detail. Newest; equals `sizeof(TrainingStatusV1)` |

Rules of the ladder:

- A growth appends one entry to the table and never edits or removes an earlier one. A wrapper compiled against any listed size has a correct declaration for every byte below it.
- A released tier constant must be a literal. Only the newest tier may be written as `sizeof(TrainingStatusV1)`. The moment another block is appended after it, it must be frozen to its released number. Otherwise the released tier silently redefines itself to the new size and every wrapper built against the old size is told it is stale.
- A newer field group must sit entirely at or above its tier offset so it never leaks into an older view.
- A wrapper that predates a tier keeps every older field and simply does not offer the new control (no contact-policy controls, no EX pin, no after-reset control, no Reduce controls, no guard-timing rows, no swap row, no status line).

### Size negotiation

`ReadTrainingStatus` is size-negotiating. `trainingStatusTierFor(callerSize)` returns the largest released tier that fits the caller's buffer.

- The provider copies exactly one tier and writes back in `structSize` exactly the byte count it copied. It never copies an arbitrary caller-supplied length; that would hand a future wrapper a half-written tail field.
- A caller size below the 568-byte prefix returns tier 0 and is the only refusal: there is no layout to describe.
- A caller at a released size gets that size and is never promoted. A caller between two tiers gets the lower one with every field of it. A caller larger than this build's struct gets the whole struct, never more than the provider wrote.
- A two-level rule ("base, or whole struct when sizes match") is wrong once a third tier exists: a wrapper one tier behind would be demoted all the way to 568, lose fields whose offsets never moved, and be told its own DLL is stale. Rejecting a smaller size outright would drop every training tab and revert the debug window title with no message.
- Old consumer, new producer: the copy covers the consumer's tier exactly and the appended tail never enters the old view. The old wrapper's own gate passes, so it keeps its full UI.
- New consumer, old producer: the consumer memsets its struct before the call, so the tail it does not receive is zero. Zero is a legal value for those fields (`holdReasons` 0 is running, counters 0, modes Off), so the returned `structSize` is the only thing that says a block is absent.
- The consumer's gate: at least the frozen prefix and never more than it can declare. Accepting a larger `structSize` would mean trusting tail fields the producer never wrote.
- A consumer gates each appended group on the tier that group starts in, never on the newest tier. `structSize >= sizeof(my struct)` reads like "has the appended block" and silently becomes "is the newest build" on the next append.
- The registration export is void and cannot report rejection, so the prefix size is logged.

### How offsets are pinned

A `static_assert` block at the end of `TrainingTypes.h` pins the layout.

- `sizeof(TrainingCommandV1) == 32`; `commandKind` at 16, `flags` at 28.
- `sizeof(TrainingStatusV1)` is asserted as 1104 plus a per-tier sum of word counts: (25 + 3 x 8) + (2 + 8) + 16 + 4 + (3 + 3 x 16) + 7 + 3 + 4 + 2 + 30 + 3 + 1 + 7 + 3 + 1 + 5 words.
- Original v1 anchors: `explicitTrainingPresent` 8, `p1FinalLogicalMask` 68, `macroFrameCounts` 184, `disableText` 280, `resultText` 472, `combatReadoutValid` 568, `lastHitCause` 640, `p2MaxComboDamageDealt` 692.
- Fighter tier: `p1LifeCurrent` 696, `p2LifeSettleTimer` 724, `fighterReadoutValid` 728, `p1ActionState` 732, `p2ActionState` 772, `p2PositionY` 808.
- Recovery tier: `holdReasons` 812, `guardHeuristicPostureDivergences` 816, `p1PostureClass` 828, `resourcePolicyValid` 836, `bothFightersNeutral` 864, `lifeSetMax` 948, `recoveryReadoutValid` 976, `recoveryState` 1016, `recoveryContactTestUnknown` 1068.
- Wall tier: `p1WallFlags` 1072, `p2WallFlags` 1076. Recovery diagnostics: `recoveryEvaluatorReason` 1080, `recoveryStandDownMask` 1084, `recoveryArmableMask` 1088, `recoveryTapsEmitted` 1092. Meter charge: `meterChargeTarget` 1096, `meterChargeInterval` 1100. Combat tools: `combatToolsReadoutValid` 1104, `throwTechChancePercent` 1108, `triggerMacroSlot` 1128.
- From there each block's first field is asserted equal to the previous tier constant (`triggerMoveCatalogId` equals the combat-tools tier, `debugOverlayEnabled` equals the action-triggers tier, and so on down to `statusEventKind` equals the player-swap tier), and `sizeof` equals the status-message tier.
- The load-bearing anchor of every growth is the first appended field: the block must begin exactly where the previous released tier ended, or an old wrapper's last field and the new build's first field overlap. Each group's first field inside a tier is anchored too, so a field added to or dropped from one group is caught instead of silently shifting the next group.
- The tail tripwire (`sizeof` equals the newest tier) catches silent struct growth. It moves to whichever block is currently last; it is not deleted when a block gains a successor.
- Other asserts: the table's first entry is the base size, its last entry is `sizeof`, the tiers strictly ascend (`trainingStatusTiersAscend`), named tiers equal their table entries, the size is a multiple of 4, both structs are POD.

A status-tier append therefore moves several pins at once: the table, the tier count, the size sum, the previous newest tier (frozen to a literal), the new first-field anchor and the test copies.

### Capability bits and status enums

`TrainingCapability` bits: Reset 0, EndlessRound 1, InfiniteTime 2, DummyGuard 3, Macros 4, Savestates 5, Hitboxes 6, ReturnToSelect 7, Refill 8, MeterCharge 9, Triggers 10, FrameAdvantage 11, ThrowTech 12, FaultlessPolicy 13, ParryPolicy 14, CriticalPolicy 15, ReducePolicy 16.

- Stance and auto-tech have no bit of their own. They ride DummyGuard, because they are the same dummy policy surface as auto-block; a wrapper cannot then offer a stance control next to a disabled guard control.
- Faultless, Parry and critical are three independent bits because they hook three different native seams and qualify separately. A build whose RNG callsite moved must still offer Faultless and Blocking. Reduce has its own seam and bit.

Other enums in the status: `InputRearmState` (Armed 0, Captured 1, AwaitNeutral 2, NeutralSettle 3), `GuardClassification` (Unguardable 0, Stand 1, Crouch 2, Either 3, Air 4, Invalid 5), `PostureClass` (NotGuardable 0, Standing 1, Crouching 2, Air 3, Unreadable 4), `TrainingWakeupReversalPhase` (Idle 0, WatchingKnockdown 1, WaitingForSafeSuffix 2, Priming 3, AwaitingFirstResponse 4, Released 5, Completed 6, Cancelled 7; observation only).

### Field rules by block

Combat block (696):

- `combatReadoutValid` is the only licence to believe the combat numbers.
- Combo readouts are sampled live from native memory on every publish and never cached. The native structures sit inside GameplayRequired savestate regions, so a cached copy would survive a state load and disagree with the game.
- Combo accumulators are indexed by the victim's side ("taken"); match records are indexed by the attacker's side ("dealt"). The best-combo index asymmetry is native and the labels must keep it.
- Per-hit facts come from the damage detour (see [Damage observation](#damage-observation)). `damageEventSerial` counts entries the native body admitted; `damageDeclinedCount` counts entries it refused. `lastHitDamage` is the nominal damage. `lastHitAttackerSlot` is the credited attacker, not always a live one. `lastHitCause` is a raw word with no decode table; never name it or map it to a hit type.

Fighter block (812):

- Two groups with two licence flags, nested, not chained. The life components ride `combatReadoutValid`, because they come out of the same `trainingReadLifeComponents()` call that produces the effective life; the total always equals its parts. The fighter window rides `fighterReadoutValid`, because it is reached through a different derivation (the fighter pointer table) than the life record (battle life array plus the active config's life level). Either can fail alone. Both players must succeed before a flag is set.
- The fighter-window words are raw. Their offsets are established; their meanings are not, and no consumer may invent one. The move-gate byte in particular is not proven actionability. It is masked the same way `trainingStateProbeTick` logs it; the probe and the readout use the same named offsets.
- Position X/Y are named because training itself writes those two words to place a fighter.

Recovery tier (1072), four groups:

- `holdReasons` and the guard-heuristic counters are pure-layer state. They need no licence flag because they cannot be unavailable. `resourcePolicyValid` licenses the neutral/resource block. `recoveryReadoutValid` licenses the recovery block; recovery settings are published first and unconditionally, and cumulative counters stay readable when the current snapshot is not.
- Guard-heuristic counters: `guardHeuristicPostureDivergences` (steps where the proven posture class disagreed with the older "Y != 0" airborne test), `guardHeuristicAmbiguousAttackers` (the primary actor and its alternate form disagreed and crouch guard was chosen as the superset answer), `guardHeuristicUnguardablePostures` (the defender's posture nibble was one the game requests no guard for).
- `p1PostureClass` / `p2PostureClass` are derived by the publisher from the raw move-gate byte through the shared `classifyPostureNibble` (default Unreadable). The class is not cached. A decoded field next to a raw byte rides the same flag, and the raw byte stays the authority.
- `bothFightersNeutral` is the training neutral predicate, a training-side inference (see [Neutral predicate](#neutral-predicate)). `p1NeutralReasonMask`, `p2NeutralReasonMask` and `neutralGlobalReasonMask` are `TrainingNeutralReason` bit sets; zero means every clause passed.
- The three resource trigger/target pairs are settings and are published outside the licence. Requested-value echoes are published so the wrapper shows runtime values after a relaunch.
- Raw per-slot combat-record words (recovery lock, recovery phase latch, native combo hits, authored frame flags, terminal ready, dispatch action, init status) are published so the debugger can show why a policy did or did not fire without naming any of them.
- `lifeSetMax` is 9200 x (life level + 1) for the active config. It is a measurement and rides `resourcePolicyValid`.
- `roundStartNeutralMask` is a `TrainingRoundStartNeutralBit` set, published after an accepted reset.
- `recoveryEligibleMask`: one bit per `RecoveryBranch`. `recoveryLastResultAction` is a raw action id with no label. `recoveryContactTestUnknown` and `recoveryModeThrowEscape` are frozen legacy fields; current wrappers ignore them.
- Native automatic recovery is observed and counted only. Nothing suppresses, schedules or forces it.

Wall tier (1080): `p1WallFlags` / `p2WallFlags` are the raw wall-contact bits in world space. The panel shows the world wall side beside the fighter's facing and the facing-normalised command, so no left/right assumption hides behind one "wall" light. They are a sanity term for the debugger: the native matcher never reads them.

Recovery refusal diagnostics (1096): all four are pure-layer state from the controller or the release gate. None is a new read of game memory. See [Recovery controller](#recovery-controller) for their meaning. `recoveryStandDownMask` is published unconditionally, not under `recoveryReadoutValid`: NotReadable is exactly the case where that flag is clear.

Later tiers:

- Combat tools: settings and cumulative counters stay visible with the menu open outside a live step; the licence covers only the current combat timeline.
- Action triggers: the per-event macro arrays from the combat-tools tier stay frozen for older wrappers. A row has either `triggerMacroSlot` or `triggerMoveIndex`, never both.
- State log: published so the menu echoes the DLL's own view (open, actually recording, failed).
- Actor pool: each non-fighter actor is a fighter-shaped record, so it carries the same action id field a fighter does. A reported slot word packs the pool id in the high byte and the slot index in the low 24 bits (`encodeTrainingActorSlot`, `decodeTrainingActorPool`, `decodeTrainingActorSlotIndex`); the clone pool has 120 slots, so the index needs more than a byte. `TrainingActorPoolId`: Effect 0, Clone 1, Helper 2 (the four striker/assist clone singletons). `actorPoolLiveCount` is the total observed; `actorPoolReportedCount` is how many fit in 16. They differ exactly when the list was truncated. Owner is 0 or 1 for a resolved side, `kTrainingActorOwnerUnknown` otherwise. The pool is enumerated only while the debug panel is up.
- Native HUD: the effective masks are the owner's, not the request. `nativeHudUnavailable*` names every bit the user asked to hide which this build cannot hide. A control must draw from the requested masks: any bit the build cannot honour is forced visible in the effective masks, so a checkbox reading those would tick itself back on.
- Frame trace: `frameTraceRows` is what has been written; `frameTraceCapped` means the row cap stopped it (a normal end).
- Contact policy: availability is three flags because each hook can fail qualification on its own. `faultlessSupportedDummy` / `parrySupportedDummy` come from the live actor id. `lastCriticalNativeSample` and `lastCriticalFinalSample` differ when a policy forces the verdict; showing both proves the native random stream still advanced exactly once.
- Reduce: per victim side. The policies echo what was requested, availability reports the hook, the last* fields report a native decision.
- Status message: `statusEventKind` / `statusEventDetail` / `statusEventSequence` and `statusModeKind` / `statusModeDetail`. `trainingRaiseStatusEvent(event, detail)` stores kind and detail and bumps `g_trainingStatusEventSequence`. An event is over the moment it is read; a mode is a fact about now, and the runtime re-derives it each publish. The header is pure: no text, no colour, no clock. The wrapper owns the wording and the tone colours. `statusEventTone` / `statusModeTone` map kinds to tones; `statusEventHasSlot` says whether an event's detail is a slot number. Semantics are on [Training mode](Training-Mode.md).

### Publisher and registration

- `TrainingStatusPublisher`: one game-thread writer publishes immutable snapshots into two buffers. Atomic 32-bit words plus per-buffer sequence counters avoid data races even if a reader is delayed across several writes. The reader is nonblocking and bounded; on false the UI keeps its prior view. The publisher stamps its own header (`apiVersion`, `structSize`), which is why the reader can trust its gate.
- The menu-capture block is published immediately on open and on close, because input reads are cache-only and can occur before the next snapshot. Only the game-thread gate re-arms.
- Three registrations exist and are separate: the training UI (`trainingTryRegisterUi`), the input display (`trainingTryRegisterInputDisplay`) and the hitbox overlay. Each ABI has its own version, so one rejected registration does not affect another.
- Publish before registering, in all three. The wrapper may poll on the next present, and an unwritten seqlock gives a zeroed snapshot that looks like a stopped producer.
- On disarm: publish "nothing to draw" first, then hand the provider back. The wrapper then also releases the ImGui path and its D3D9 device.
- A same-tree check proves the DLL's struct and its header agree. It is not a cross-binary check.

## Menu and wrapper contract

The wrapper is described on [Menus and overlay](Menus-and-Overlay.md); the transport is on [IPC](IPC.md). The contract from the training side:

- Version check by `apiVersion` (1) and `structSize`. Optional data is negotiated by size tier, per call.
- The wrapper gates each group of fields on the tier the group starts in, then on that group's valid flag. Zero with a clear valid flag means "unavailable", never a measurement.
- The wrapper sends commands and never assumes one arrived. It echoes the DLL's published state: state log, frame trace, requested native HUD masks, contact policies, acknowledged command id and result, queue depth and drops.
- The wrapper never derives gameplay decisions from status numbers.
- Unknown or retired values are refused at ingress and show as a visible drop. An unreleased mode is refused by its release gate, not by the payload check.
- Raw words are shown as numbers only. The label rules for diagnostics on [Training mode](Training-Mode.md) are part of the contract.
- The wrapper compares the move catalog id (see [Action catalog](#action-catalog)) before sending a one-based move ordinal.
- The debug panel is presentation intent owned by the menu.

## Input composition

`TrainingInput` has two entry points. Neither polls a device. Neither runs during rollback or spectator replay. Fight masks passed in are immutable, already compiled native-logical masks.

### Action poll and the rearm machine

`pollActions()` runs once per qualified frame, admitted or not, because pause and frame step must be readable while the simulation is held. It owns the capture/release rearm machine and is the only producer of training action edges.

- Edges are strictly rising, one per physical press; a held key is suppressed until released (`actionsArmed_`). The poll is idempotent for a repeated serial and fails closed on a backwards serial. It rejects a non-canonical hotkey mask.
- Rearm states: Captured, AwaitNeutral, NeutralSettle, Armed. Leaving menu capture costs at least two qualified frames (two neutral polls).
- The neutral-rearm predicate looks at fight controls only, before the ordinary SOCD cleaner (held Left+Right under Neutral SOCD must not satisfy it). It uses the evaluator's physical pre-SOCD observation, not the capture-neutralized output mask. Hotkeys are not part of it: folding them in pinned both fighters at neutral while a key was down. The gate arms with every hotkey held.
- On reaching Armed: if any hotkey is down, actions stay disarmed until all are released; if none is held, the next press counts.
- Release, rearm, menu capture and operation-neutral polling all appear as an absent level for level actions. None keeps partial cadence progress for a later press.
- `reset()` drops the machine to AwaitNeutral and demands a release. Correct when a session starts or the menu closes.
- `resumeAfterOperation(consumedFightMask)` is for an accepted Load, position reset or record toggle. It keeps an armed machine armed even when the controls are not neutral, forgets SOCD memory (it belonged to the replaced timeline), disarms the hotkey edge, and stores the direction bits the operation consumed as `carryMask_`. `rearmState_` is untouched: a gate closed by someone else stays closed. It never arms early.
- The carried direction bits are tested against the physical mask (not the lane), so a menu-suppressed or macro-driven step cannot clear a bit still held, and are applied to the lane the player drives. Each bit clears when released.
- `p1PhysicalMask` in the poll input is an immutable P1 snapshot used only to capture Reset's direction modifier from the same frame as the edge.

### Precedence ladder

`advance()` runs once per admitted real step and only composes the final fight masks. It reads the rearm state and never mutates it.

1. Canonicality gate: fail closed.
2. Lifecycle unavailable or `operationNeutral`: whole pair neutral.
3. Menu capture or not yet rearmed: physical and macro lanes neutral; dummy posture and the SOCD cleaner still run.
4. Macro recording route (human routed onto the dummy lane; dummy pair forced to zero together).
5. Macro playback (exact; additive yield only when `guardDuringPlayback`).
6. Recovery (owns both direction axes; the frozen throw escape would own all four buttons). Mutually exclusive with playback.
7. Guard controller (owns the axes it asserts).
8. Stance (vertical remainder).
9. Ordinary physical input.
10. SOCD cleaner.

The dummy contribution reaches `advance()` already reduced by `chooseDummyPosture()`; `advance()` only applies ownership. The ladder has no ordering state: the posture is a pure function of its inputs.

Canonicality gate:

- Dummy directions must be a subset of owned axes and inside the direction mask. Owned buttons are all four or none. Rejected: a button bit in directions or in the owned mask, an unknown bit, a direction on an axis the policy does not own, half an axis. This is the structural enforcement of "logical actions only".
- A malformed pair fails the whole step closed: both lanes neutral, not just "dummy contributed nothing".
- The subset rule makes "zero the pair" safe: a caller that cleared the directions but still owned the axes would delete the macro's recorded input.
- `dummyExclusive` (the posture came from a recovery controller, which matches the ring by exact word equality and cannot share an axis or button) and `macroPlaybackActive` cannot both be set. The additive playback yield would hand an axis back to the recording and leave the native matcher half a pattern. An exclusive posture must claim the whole direction mask. An emission asking for a button without claiming the button word, or out of domain, also fails the step.

Two neutralization classes:

- Whole-pair neutral: lifecycle unavailable, or a reset/load accepted this step. A reset has to land the pair at a clean neutral; the operation step and the following rearm step are real neutral steps, and one step of the dummy not guarding right after a reposition is expected.
- Physical-and-macro neutral only: the menu holds the keyboard, or the rearm machine is not armed. While the menu owns the keyboard the physical bits are menu keystrokes and must not reach a fight mask. The posture is derived only from enum settings and the defender's facing, so keeping it adds nothing device-derived.
- Consequence: `bothNeutral` in the result does not imply "the menu is open". A guarding dummy makes it false while the menu holds the game.

Ownership application:

- Dummy directions are applied by ownership, never by OR: on each owned axis the lane's own bits are replaced. The macro or physical owner keeps every other axis and every button. The guard direction is never OR-ed into a lane before the SOCD cleaner; SOCD resolves genuine opposites from a macro or a human and is never handed a self-inflicted pair. With one contributor per axis, all three SOCD policies give the same answer.
- Playback is additive: with `guardDuringPlayback` the dummy yields the whole of any axis the recording asserts on that frame. Without it the whole posture pair is ignored on playback frames. Generated commands force `guardDuringPlayback` false because they need exact native history masks.
- Buttons follow the ownership rule without the additive yield. Full button ownership replaces the human word instead of OR-ing with it. No live branch emits buttons; the all-or-none predicate is pinned anyway so a future exclusive consumer cannot merge human and generated buttons.
- The result reports the lane the posture was applied to and the axes it actually owned after the playback yield (zero when no posture applied).

### Lanes and roles

- Lane index is the input-read player index, which is directly the lane index of the input-display ABI. It is never a fighter slot byte and never an EX owner side.
- `dummyIsP1`: false is the historical arrangement where "p2" means both the second fighter and the dummy. True (player swap) applies the dummy posture, owned axes and owned buttons to the P1 lane; the caller has already exchanged the physical and macro masks so the human's device drives P2. The ownership rules are written in terms of "the lane the dummy owns".
- `humanDrivesDummyLane` is its own field: true while a recording routes the human's device onto the dummy's lane. It is not inferred from `macroOverrideP1`, because with roles swapped playback sets `macroOverrideP1` while no recording is happening.
- `macroOverrideP1` / `macroOverrideP2` are explicit cached overrides and represent armed/stopping neutral frames as well as recording/playback. `TrainingInput` does not infer ownership from a state enum.
- The dummy settings act on the lane the player is not driving. Normal: the dummy. Swapped: the dummy (moved). Recording: the player's own fighter. This is the same lane rule the input strip uses.
- The human-lane value is reported on every path, including failure, not-armed (pair neutral, valid still true) and backwards-serial paths, derived only from the step's own inputs. A record transaction still owns the lane while the pair is held neutral by the rearm gate, so an input viewer that learned the lane only on successful steps would draw the wrong side across the RecordArmed frames. A duplicate serial returns the cached result of the original step, lane included, even if the caller passes a different step body.

### Per-step compose order

`trainingComposeInputForStep` runs inside the validated pre-simulation boundary:

1. wakeup/stun reversal verification and release;
2. guard-cancel playback stop check;
3. choose which fighter the settings act on;
4. advance the dummy's recovery controller;
5. advance the human's recovery controller (recording only);
6. advance guard timing;
7. take the guard decision;
8. compose the posture (`trainingDummyPosture`);
9. map roles to lanes;
10. publish.

Notes:

- If the intended defender cannot be read it has no facing and no guard direction. The step is not failed (that would freeze both fighters); the settings stay where they were and the ownership term declines the lane.
- When the settings move to a different defender, guard timing restarts, as it does on swap, so one fighter's block is not spent on the other's countdown.
- The dummy's recovery controller is advanced unconditionally, also with every mode Off. With nothing armed it only observes and classifies a transition into a result action as AutomaticObserved. `macroOverrideP1` is passed as a hard stop for both macro ownership shapes, so an emission is never counted as a tap that did not reach the ring.
- A second controller instance serves the human's fighter while recording. Its emission goes through the posture composer, not straight onto the lane, so it follows the one precedence ladder. There is one controller per defender; the posture takes the one belonging to the fighter it composes for.
- `policyStandsDownForRecovery`: during a recording, when the recovery armable mask is nonzero and the controller is not emitting, the settings do not own the lane. This is scoped to the recording only; the dummy keeps holding guard through knockdowns, so the hold is present on the first actionable frame.
- Everything before the role mapping is in roles (macro "p1" is the human lane, "p2" the dummy lane). One place decides which physical fighter each role lands on. The routing signal is read before the mapping, never off a lane-named flag the mapping is about to remap.
- `dummyOwnsDirection`: directions and owned axes are zeroed together when the settings do not own the lane. Clearing only the directions deletes the recorded or neutral input on those axes; clearing only the axes fails the subset check. While recording it is `policyFollowsHuman && !policyStandsDownForRecovery`; otherwise it is "no macro armed/stopping frame needs a clean neutral". `policyFollowsHuman` matters: if the intended fighter could not be read, the posture was composed for the other one and must not be written to this lane.
- On the last stun frame of a prebuffered response the guard releases its direction (directions and axes together). Otherwise the held down-back becomes a crouch, then a walk, and the move arrives third.
- A free-running yield counter increments on any step where a guard mode is selected but the dummy may not hold its guard direction because a macro or generated command owns the lane. Consumers read differences.
- `g_trainingLastComposedInput` latches what the step published. `g_trainingFinalInput` is zeroed by `trainingFinalizePendingStep` before the outer status mirror runs, so status and post-step observers must read the latch.

### Read-time guard facing

The guard side is decided by the defender's own facing byte. The value sampled at the pre-simulation boundary can be one turn behind the byte the game normalises with, because the native turn runs after the boundary and before the input read. `trainingGuardAwayAtRead` re-points the guard's Left/Right from the facing byte at the moment the game reads the lane (the `hkInputRead` path). See [Training game mechanics](Training-Game-Mechanics.md) for the native ordering.

- One facing epoch per step: the composer samples facing once and hands it down. The boundary value is only for bookkeeping and the state log.
- The override is armed for exactly the horizontal bit the guard owns on this step, and consumed at the read. It changes only the guard's own bit, on the lane the guard owns, when that lane still carries it. An axis handed back to a recording belongs to the recording even if it holds the same bit. A recording, a recovery pattern or a response that took the lane is served as composed.
- A monotonic counter records steps on which the read pointed the guard the other way from the boundary.
- The override mask has no menu-capture special case. `TrainingInput::advance` neutralizes the physical and macro lanes under capture and keeps the dummy posture. `trainingOverrideActive` still returns true under capture, which keeps raw native DirectInput out. While a full menu hold is engaged no step is admitted and the final input is zero.
- Training input is never replay-recorded.

### Input display

The input display is a second cross-binary ABI (see [Input](Input.md) for the viewer itself).

- Its constants are mirrored by hand in the wrapper, which cannot link the header. It has its own version number, deliberately not `kTrainingApiVersion`: a training ABI break nulls the whole training callback set and must not kill the replay input viewer.
- Layout: header words then the ring entries; four lanes walked by a fixed stride. The snapshot is all uint32 words. The serial is carried as two 32-bit words; comparisons use the full 64 bits. Size negotiation is a tier ladder from the start, with one tier so far.
- Mode `None == 0` is load-bearing: a memset frame, a provider that returns success without writing and a producer that forgot the field all draw nothing. Exactly two modes are publishable (training, replay). Every failure path lands on None.
- Not renderable: a zeroed or default snapshot, a corrupted mode, a wrong version or size, a lane with an impossible ring, a non-canonical stored mask (the whole snapshot is refused, not the lane skipped).
- The publisher owns the header words and overwrites whatever the producer put there. A refused publish writes nothing. An empty lane set is not publishable.
- Ring rules: the first entry lands at head. The same mask extends the duration; a changed mask adds a new newest entry at duration 1. Duration saturates. Ordinal 0 is the newest. Clearing zeroes every stale mask, not only the counters.
- Serial rules: a repeated producer serial (normal while paused or frame-stepping) is rejected whether or not the mask differs. A backwards serial is rejected the same way. Serials may skip.
- `publishIdle` says "nothing to draw" but keeps the rings and the timeline record. `reset()` discards everything. Timeline changes that discard the rings: driven lane change (recording start), generation change, mode change.
- Training drives exactly one active lane and must name a driver; two active lanes in training are refused. Replay mode has no driven lane. The active lane comes from `macroRecordOwnership`.
- The direction mapper is total over all sixteen nibbles. The eight compass indices are a permutation of 0..7. Neutral has no compass index. The nibble converter and `inputDisplayDirectionNibble()` must agree.

The training producer publishes at exactly one place: inside compose, right after the latch. Reasons:

1. it is inside the validated pre-simulation boundary that owns `g_trainingFinalInput`;
2. it runs exactly once per admitted real step, so a paused frame publishes nothing and the strip stands still;
3. it is after a valid compose and after `commitRecordedFrame`, so the mask equals what the input hook serves;
4. it is not in `trainingPublishStatus`, which also runs on non-simulating frames against a zeroed final input and would add neutral history nobody pressed.

The published mask comes from the composed pair, never from a device poll. The composer's result is discarded: on rejection the strip freezes on its last good content, and the simulation step is not failed over an overlay fault.

## Dummy posture and guard pipeline

### Posture resolution

`chooseDummyPosture` reduces guard, tech, stance and recovery to one tuple (directions, ownedAxes, buttons, ownedButtons) before the SOCD cleaner sees anything. It reads no game memory; its only native inputs are the facing and the recovery emission already produced at the boundary.

- Why one resolver: three policies each contributing bits would fight inside the cleaner. Under Neutral SOCD a macro-held toward erases a requested away; under UpPriority a stance Up beats a crouch-guard Down. Naming owned axes makes the result independent of the SOCD policy.
- Precedence is by axis, not by bit: the recovery controller owns both axes on the steps it is active; a guard mode owns every axis it asserts on the remaining steps; stance owns the vertical remainder. With the current unconditional guard modes any non-Off guard mode fully suppresses stance.
- An owned-axis mask is claimed a whole axis at a time (`isCanonicalDummyOwnedAxes`). Owning half an axis would let a policy delete one opposite and leave the other, which is the ambiguity the SOCD cleaner alone must own.
- Owning an axis while contributing zero bits on it is legal. A stand-guard mode contributes zero vertical bits but still owns the vertical axis. That claim is over the live lane only.
- `DummyStance::Stand` owns nothing.
- On recovery steps, guard, tech and stance contribute nothing, and the neutral steps of the pattern are true neutral on all four direction bits. Sharing an axis with the guard would turn a single-direction tap into a diagonal ring entry that matches no pattern, silently.
- `DummyPostureSource` (None, Guard, Tech, Stance, Recovery) says which policy claimed each axis. Diagnostic only. Nothing sources an axis to Tech.
- The guard verdict taken for a step is stored in the posture result so every consumer reuses one decision per facing epoch. A guard verdict carrying a button bit never becomes a held button; "guarding" with nothing to hold is rejected as a contradiction.
- An invalid posture input fails closed to "contributes nothing". The macro or the human then owns every axis.
- Posture composition checks guard mode and tech only for being declared values (`dummyTechValid`, the guard gate called with `true`). Release gating belongs to command ingress. A stale or unreleased setting must not take the stance down with it; an unreleased Auto reports "not guarding" and stance applies.
- The last validation branch in `chooseDummyPosture` is unreachable by construction. It is kept because the composer's canonicality gate enforces the same three clauses and the two must not diverge silently.
- The axis masks (`kDummyHorizontalAxis`, `kDummyVerticalAxis`) live in `TrainingDummy.h`, not `TrainingTypes.h`.

### Release gates

- `guardModeReleaseQualified(mode, autoPredictionQualified)`: Off, AlwaysStand, AlwaysCrouch, AutoHeuristic, AlwaysAir and AutoRecord are released unconditionally. None of them predicts: each emits a legal held direction that the engine's own guard parser is free to decline, and AutoRecord reads only deterministic resource bytes and mutates nothing. Auto returns the qualification flag, which stays false until an upcoming-frame reader, an exact-contact hook and multi-record aggregation exist. The default arm returns false so an appended enumerator cannot ship released by accident.
- Auto (1) keeps its value and meaning forever. AutoHeuristic and AutoRecord are separate enumerators, not relaxations of Auto, so the unqualified predictor never looks shipped.
- `nextReleasedGuardMode` derives the guard cycle from the gate with `false` passed, so Auto is structurally unreachable and a future mode cannot leak in through a forgotten list. `last` must name the highest declared enumerator, not the highest released one: a rejected mode is skipped by the loop, but a mode above `last` never gets a candidate slot.
- `dummyTechReleaseQualified`: Off is released; HoldGuard and the default arm return the knockdown-detection gate. HoldGuard is withdrawn through the gate rather than deleted: its value (1) is frozen and never reused, so an old wrapper's press is rejected, not reinterpreted. `dummyTechValid` accepts HoldGuard (declared, so a stale setting still composes a posture); the release predicate refuses it. The two predicates intentionally disagree on exactly this value.

### Guard mode rules

- AutoHeuristic takes grounded/airborne from the proven posture field, never from a Y-position guess.
- AlwaysAir emits one held direction that never changes: away + Up. It is posture-independent on purpose. The posture is sampled at the pre-simulation boundary and is one step stale; an emission that changed on the ground/air transition would add a direction-ring transition on exactly the take-off and landing frames. A constant hold adds none, so it can neither match nor destroy a native input pattern by accident.
- AutoRecord is posture-dependent on purpose. Away is held in every posture, so the guard has no hole; only the second axis moves. Airborne it holds away alone. On the ground it holds the record's answer. The record only ever picks the secondary axis, so a record arriving one step late costs the refinement, never the block.
- AutoRecord intersects the legal posture sets of the active attack records. It never ORs them: stand-only together with crouch-only is not "either", it is a mixup the defender cannot block.

Posture predicates (a trap):

- `postureClassGrounded` is Standing or Crouching. `postureClassAirborne` is strictly Air. They are not complements, and `postureClassAirborne` must never be written as `!postureClassGrounded`.
- Unreadable is the fail-closed answer; it is produced only by a failed pointer. It must keep whatever the grounded emission was.
- NotGuardable is not airborne. The game declines the guard for those nibbles anyway, so treating them as air would drop the Down input for nothing, and folding them into grounded would promise a guard the engine will decline.
- The fixed Stand/Crouch modes drop Down strictly on the Air class. AutoHeuristic and AutoRecord test "not grounded", which after their Unreadable exit only adds NotGuardable.

### Guard decision inputs

- Guard permission is the game's native legal-posture bit mask, not a geometric high/low label.
- `defenderPosture` comes from the proven posture field. `defenderAirborne` is the legacy "Y != 0" test, kept only as the corroboration input for the divergence counter. The released modes never decide on it.
- `defenderInTechResult`: the defender is in a ground/wall tech result. `chooseGuardDirections` then decides the hold as grounded (posture forced to Standing, legacy flag forced false so the divergence counter keeps counting only genuine disagreements). Unreadable stays unreadable.
- AutoHeuristic candidates: the pressuring side's primary actor and its alternate-form actor. Projectiles and helpers are not scanned: a spawned actor is a full copy with its own posture field, so it would answer with the projectile's posture, not a property of the attack.
- AutoRecord grounded arm, in order: no records, hold the crouch default (never drop the guard); intersect ordinary and capture sets (never merge them); report the mask and count; empty intersection, crouch default plus the mixup flag (never OR the sets to manufacture a posture); crouch legal, the default already blocks; stand-only, drop Down and flag forced stand; air-only against a grounded defender, nothing to refine.
- `GuardPredictionTelemetry` is a bounded oracle (32 entries) fed by exact-contact callbacks. It cannot mutate the already-cached input. `threatKey` must identify the exact attack or projectile record, not merely the attacker. `predictedContactStep` is the real-step serial the cached guard input was built for. Contact results: Match, PermissionMismatch, DirectionMismatch, MissingPrediction, Duplicate, Invalid.
- The unreleased Auto arm is fail-closed until the lookahead probe qualifies it and a threat is present.

### Guard record scan (AutoRecord evidence)

The scan runs only in AutoRecord mode; it costs several validated dereferences per step.

- Candidates: the pressuring side's primary actor and its alternate-form actor. Never a fixed slot.
- `recordEvidenceValid` false means "no trustworthy evidence", which covers both a refused layout and an idle attacker; both fall back to the grounded default. An absent or unreadable candidate contributes nothing and is not a failure. Only a readable actor with a malformed record layout refuses.
- Every pointer, index and range is validated before use. An unvalidated layout is an evidence-refused answer, never a guessed permission. When both are readable, the computed frame pointer must equal the engine's parked current-frame pointer.
- Count sentinels are handled first: 0 is a valid "no collision this frame" and leaves the evidence valid.
- `activeRecordCount` counts ordinary records (selector 0..12) that were active and intersected. Zero with valid evidence means the attacker is not attacking. A zero intersection with a nonzero count is a genuine mixup.
- Capture records (selector 15) are counted separately with their own posture mask and never folded into the ordinary mask, because mechanism, polarity and tested byte all differ. Only the posture question survives: which posture bit keeps the defender out of the capture. A capture is never reported as a guard. Selectors 13/14 are ignored.
- Lookahead: the walk goes forward from the displayed frame to the first frame with ordinary attack records and returns its intersected permission. Budget 32 ticks and 24 frames. It follows the authored next-frame link, not array order. A terminal ends the walk; a backward or repeated link is a loop and stops it. A long authored frame is walked through; only a zero or over-240 duration stops the walk. Duration 0xFFFF is a "hold until a condition" sentinel and is charged 2 ticks so the budget still bounds the search.
- The budget is sized from real data: one move spends 22 authored ticks in startup before its only attack window. A shorter budget delivers the permission only when the record goes live, too late for a crouching dummy to stand.
- The lookahead runs even when the displayed frame already has records, because input composed on this step is consumed by the next engine step. Fold rule: intersect where current and upcoming agree; when they disagree the upcoming frame wins outright. Intersecting to empty would report an unblockable and hold the crouch default, which is a frame-late block.
- The stop reason of the walk is recorded, because "found nothing" has several distinct causes.
- Posture hold: evidence goes empty for a step or two at an action change. The last decided posture is carried for up to 10 steps. It only keeps a posture the records asked for, and it decays, so it cannot strand the dummy standing. The hold and readout are cleared when the mode is not AutoRecord.

### Guard timing

- The integration feeds one `TrainingGuardTimingStep` per admitted step, before the decision that consumes it: `dummyWasHit` and `dummyBlocked` are edge events from the contact hooks since the previous step; `dummyNeutral` means the defender's action is in the proven free-movement set this step.
- The pending flags are latched in the post-step observer and consumed exactly once at the next admitted pre-step boundary. They follow the fighter that boundary chose.
- `advance` answers whether guard is armed for this step. State: `armedCountdown` for After Being Hit; a "spent" flag plus `neutralSteps` (re-arm progress) for Until First Block. A mode change resets by the caller replacing the state.

### Terminal roll avoidance

`trainingGuardAvoidTerminalRoll` runs on the guard decision before the posture is composed. It acts only when the guard is a pure horizontal hold, the defender is in an action the terminal recovery branch covers (`recoveryTerminalEligibleAction`), and `qtraining::terminalRecoveryWouldMatch` says recording this hold would complete the roll pattern. Then it adds Down. The same function logs a native roll that happened while the terminal choice is Preserve, with the ring that spelled it. Avoided-roll logs are capped at 64.

## Macros

States (`MacroState`): Idle, RecordArmed, Recording, RecordStopping, PlayArmed, Playing, PlayStopping, PreRecord.

- `advance()` is idempotent per real-step serial.
- `MacroStepInput.paused`: capture, rearm and transaction-neutral steps are real simulation steps but must not advance a cursor, change an armed state or record a synthetic neutral frame. On such a step the overrides are preserved while `TrainingInput` emits the required neutral; playback is not consumed, arm/stop transitions do not happen and no record commit is created. The serial is still cached.
- PreRecord: both lanes owned (human's own lane neutral, dummy lane carries the human's stream), no frame committed. Holds until Record or Stop/Play. `requestPreRecord` is refused unless the runtime is Idle, like every other transaction start. Leaving PreRecord goes through RecordStopping, so the lane is handed back like every other recording exit.
- RecordArmed: exactly one step, both overrides set, both lanes neutral, slot cleared. It is the ownership handover, and the neutral in front of the recording keeps the dummy's direction ring honest when the first recorded frame holds a direction that was already held. There is no wait for release.
- Recording is two-phase: `advance()` routes the human to the dummy lane and requests a frame; `TrainingInput` applies guard and SOCD; then `commitRecordedFrame()` stores the effective final logical mask and the facing. If the owner forgets the post-compose commit for a step, later frames are never shifted to fill the gap. All request functions are refused while a commit is pending.
- At capacity (3600 frames) the state moves to RecordStopping with `capacityReached`.
- RecordStopping / PlayStopping: one consumed neutral step with the overrides still active. The lane is not released on the same call that requests neutral.
- PlayArmed: one step, dummy-lane override only, for the same reasons as RecordArmed.
- `activePlaybackSlot` is meaningful only while a user recording plays.
- `requestTriggeredPlayback(slot)`: starts on the next `advance()`, plays once, leaves the selected slot alone.
- `requestTriggeredSequence(masks, count, leadingNeutralRedundant)`: a generated sequence in canonical facing-right notation, always remapped relative to live facing. `MacroStepResult.generatedPlayback` tells the composer not to add guard posture.
- Leading-neutral skip: catalog sequences begin with a neutral step to create a genuine native history edge. It is skipped when the live input already gives that edge: no button is held, and the direction about to be pressed differs from the held one. A crouching dummy holding Down must not skip it before a 22 motion, because its Down ring entry is old and outside the matcher's window. The test uses `g_trainingLastComposedInput`. Each unnecessary neutral costs one frame of latency.

Buffered reversal (`requestBufferedReversalSequence` / `releaseBufferedReversal`):

- It plays the direction-only prefix while the dummy is still locked.
- The commit step is the last step that presses a button; it is withheld until release. Prebuffering a motion can never press its button by itself, which keeps chance decisions honest. The steps after the commit (release tail) may hold a direction but press no button.
- If the release does not arrive, the step is emitted as owned neutral and the activation mask is not leaked while the chance decision is unknown.
- The commit press is repeated for `kBufferedCommitHold` (1) extra tick instead of advancing. The cursor does not move, so the release tail is unchanged and starts one tick later.

## Recovery controller

`TrainingRecoveryController` taps the native manual-recovery patterns as logical input. The patterns themselves are on [Training game mechanics](Training-Game-Mechanics.md).

### Types

- `ManualRecoveryMode`: Off 0, Earliest 1, FixedDelay 2, RandomDelay 3, Late 4.
- `RecoveryPolicySlot`: Air 0, Ground 1, Wall 2, Terminal 3, ThrowEscape 4 (frozen legacy), Count 5. This is not the same enumeration as `RecoveryBranch`: the terminal policy is one slot that the terminal choice resolves into one of two branches.
- `RecoveryBranch`: Air22 0, Ground88 1, Wall66 2, TerminalForward66 3, TerminalBack44 4, ThrowEscape 5 (frozen, always inert), Count 6. The eligibility bit mask is indexed by these (`recoveryBranchBit`). Five live directional branches remain; each row is eligible for exactly its own branch.
- `TerminalRecoveryChoice`: Preserve 0, Forward 1, Back 2, Random 3.
- `RecoveryState`: Idle 0, WaitEligible 1, DelayEligibleSteps 2, EmitPreNeutral 3, EmitTap1 4, EmitNeutral 5, EmitTap2 6, AwaitNativeTransition 7, ObservingBuffer 8, Cooldown 9.
- `RecoveryVerdict`: None 0, Succeeded 1, MissedExpired 2, Cancelled 3, BufferedObserved 4, AutomaticObserved 5, CommitBlocked 6.
- `RecoveryEvaluatorReason`: Qualified 0, NotAttempted 1, AddressUnresolved 2, PrologueMismatch 3.
- Frozen ThrowEscape: the numeric branch id, `kRecoveryWindowThrowEscape` (1) and `kRecoveryButtonRingThrow` (4) are kept only for ABI, tests and documentation. Step count 0, neutral masks, mode Off, never eligible, never accepts a result. `ownsButtons` and `contactTestUnknown` in the emission are frozen fields and stay false. Exact throw tech is handled at the native response evaluator.

### Observation

`trainingSampleRecoveryObservation` turns the defender's live object into the POD `RecoveryObservation`, once per step at the validated pre-simulation boundary. The ring head the controller sees is therefore the one before this step's input.

- It reads and never writes. Every field that could force or fake a recovery appears on the read side only.
- `readable` is the single licence. A failed read of any one field leaves it false and the controller emits nothing, because a pattern injected against a state that could not be seen may match something unintended.
- 1v1 only: slots 2 and 3 are refused, and a slot outside the record block is never used to address the per-slot combat record.
- The permission nibble is read and masked. The partner's nibble is ORed in only in the one state where the native tech evaluator does so. For slot 0/1 the partner is that player's alternate-form actor; the slot check is what makes that identification safe.
- Ring heads are masked (modulo 32 for directions, 16 for buttons) instead of refused. The game maintains them modulo those sizes, so the mask only matters if the child object is not what is believed; then every eligibility term consuming the entry fails anyway.
- `hitEpoch` counts exact admitted hit contacts taken by this owner. Zero is reserved for "unknown".
- The per-slot recovery lock and phase latch are read-only. Clearing the lock would manufacture a recovery eligibility the game never granted.

### Masks and stand-down

Two masks are published, both `RecoveryBranch` bit sets:

- `eligibleMask`: the full native conjunction per branch, including the terminal branches' ring-head term. For the debugger.
- `armableMask`: the same without the ring-head term, because the controller creates that term itself by holding the direction. For arming. With only the eligible mask a terminal row reads "NO" on the very frames the controller would arm it.

Eligible is always a subset of armable. Both are zero on a stood-down step. They describe the game's state and do not depend on which option the dummy is set to. The armable mask does not read the wall-contact flags: they are zeroed every tick and set only on contact, so a wall reaction reads 0 for almost its whole length while staying eligible.

`RecoveryStandDown` names, one bit per term, why the controller stood down on a step:

| Bit | Name | Group |
|---|---|---|
| 0 | NotReadable | availability |
| 1 | LifecycleDown | availability |
| 2 | SandboxInactive | availability |
| 3 | MenuCaptured | availability |
| 4 | OperationNeutral | availability |
| 5 | MacroPlayback | availability |
| 6 | MacroOwnsP1 | availability |
| 7 | ComControlled | common gate |
| 8 | DirectionSuppressed | common gate |
| 9 | KoLatch | common gate |

- The mask is the single source for both conjunctions. `available` is `(mask & kRecoveryStandDownAvailabilityMask) == 0` and `recoveryCommonGates` is `(mask & kRecoveryStandDownCommonGateMask) == 0`. It is computed once per step, before the serial guards, and carried on every return path. Two spellings of one fact is how a manual-lock bug happens.
- An availability bit stops the controller in `advance()`: it returns a default emission (every mask zero, state Idle) while `recoveryReadoutValid` stays 1, because that flag is keyed on readability alone. A common-gate bit zeroes the armable mask outright on an otherwise normal step.
- Every ownership term is a hard stop. Under recording playback the composer yields per axis additively; the controller would own half a pattern, and half a pattern matches nothing.
- `isCanonicalRecoveryStandDown` rejects undeclared bits. Every declared bit is producible and the two groups partition the whole mask.

### Arming

- Until `settings.evaluatorQualified` is true every non-Off mode behaves as Off (`modeForBranch`). `nativeRecoveryReleaseQualified` returns the gate in its default arm, so an appended mode cannot ship unqualified by accident. With the gate closed and every slot armed, nothing arms: no attempts, no cancellations, no RNG draw. WaitEligible may still appear, because the armable mask is a property of the observation, not of the settings.
- Arming is on a rising edge of the armable mask. Level-triggering would re-arm on every step of a long knockdown and push the taps out of the 16-entry ring scan.
- A new hit also arms: `hitEpoch` changed while the branch stays armable. It arms immediately, with no retry gap. A later hit of a multihit or juggle can leave every other term unchanged, and an edge-triggered arm would never fire again.
- A retry also arms: `retryNotBeforeStep_` reached. It is set when an attempt ends MissedExpired or Cancelled (8 steps from that step) and cleared by a result, by the branch going un-armable and by every timeline reset. Once the branch stops being armable no retry is owed; becoming armable again is an ordinary edge.
- `chooseArmableBranch` checks air, ground and wall in priority order; the terminal pair is handled after.
- `recoveryBranchConsultsManualLock(branch)` is the single statement of "the per-slot recovery lock applies only to the air, ground and wall branches". Arming, the mid-attempt suspend test and `generationStillValid` all use it. Trap: if any of them reads the raw lock for a terminal branch, a terminal attempt armed during a combo (when the lock is set for the whole knockdown) is cancelled on the next step and never re-arms.
- Delay is counted in admitted steps on which the branch predicate still holds, not from the hit frame, combo start or wall contact. The arming step counts.

### Emission

- The pattern is pre-neutral, tap, neutral, tap (`recoveryEmissionStepCount` = 4), across distinct step serials.
- EmitPreNeutral is required, not decorative. If the dummy is already holding the tap direction (crouch stance holds Down, the guard holds Back), tap 1 produces no ring entry, the native matcher is never called, and the whole attempt disappears with no error. It is skipped only when the ring head is already neutral.
- Neutral steps are true neutral on both axes; tap steps are exactly the tap with no guard bit folded in.
- Facing: emitting `applyNativeFacing(Right, facing)` always records as forward and `applyNativeFacing(Left, facing)` as back. The project's single facing involution is reused. The world bit depends on facing alone; the wall side or corner never enters the decision.
- `emission.active` means the posture composer must hand over the whole direction mask for this step.
- After the last tap: AwaitNativeTransition for 4 steps, holding `recoveryAwaitMask` (true neutral for air, ground and wall; the tap direction for terminal, because the terminal gate reads the ring head). Then ObservingBuffer: axes are released back to guard and stance and the controller only watches until the pattern window expires.
- The cap is 4, not the full window: holding both axes for 30 steps would leave the dummy unable to guard for half a second. It is 4 and not 1 because the in-frame order of the matcher (writes the request) and the action dispatcher (commits it) is not proven. Narrow it once that is known. Recovery holds both axes through the await phase because another policy changing the direction every step could push the taps beyond the ring scan.
- Pattern window: `patternLiveUntilStep = lastTapStep + recoveryBranchWindow(branch)`. It is dated from the last tap on both the completed-emission path and the suspend path, so they cannot drift.

### Cancel, suspend and attribution

- Cancel key (`generationStillValid`): slot, command child identity, common gates, the family's posture gate, and the action still being in the branch's eligible set. Not in the key: facing (the ring stores normalised entries, so a flip only changes which world bit to emit next), the lock (suspends only), and an action change inside the eligible set.
- Losing ownership (menu capture, macro playback, an accepted reset, lifecycle gone) cancels.
- A recovery lock appearing mid-attempt (manual branches only, before await): with zero taps emitted the attempt is cancelled; otherwise it is parked in ObservingBuffer and the window is dated at that moment. The game clears the lock on combo teardown and the taps already in the ring can still match with no more input.
- Attribution: an attempt may own an observed result action as soon as it has put one tap in the ring (`tapsEmitted > 0`), not only after it finished emitting. With the dummy already holding the tap direction, the pre-neutral plus tap 1 already reads tap / neutral / tap, so the game can accept one step before tap 2. An attempt still in its delay or pre-neutral has contributed nothing; that result is AutomaticObserved.
- Four observation buckets exist because the native matcher can fire with no new input: Succeeded (our emission landed it during AwaitNativeTransition), BufferedObserved (the pattern fired after release; "cannot tell"), AutomaticObserved (the game recovered on its own), CommitBlocked.
- CommitBlocked: no action change, the transition flag is set, the requested next action is one the branch accepts, and the KO latch is set. The matcher accepted and the commit was refused downstream. It is not a miss. The same KO latch also fails the common gates, so the latched verdict reads Cancelled on that step; a UI must read the `recoveryCommitBlocked` counter and not conclude from the latched verdict that the matcher never accepted.
- Result action ids are classified, never requested. Timeout ends the attempt as MissedExpired.
- The latch is "most recent outcome"; only the counters are cumulative. If the game recovers on its own and a waiting attempt loses eligibility on the same step, both counters move and the latch reads Cancelled.
- `publishVerdict(result, verdict, taps)`: the verdict and tap count are latched together; `verdictIsNew` is true only on the producing step. `taps` is passed in because several call sites run after `cancelAttempt` has cleared the attempt.
- `recoveryTapsEmitted` is the live count while an attempt runs and the retained count after it ended. It is latched last in `advance()`. MissedExpired after two taps (the game refused a real pattern) and after zero taps (the attempt never got that far) are opposite bugs.
- `advance` is idempotent for a repeated serial: it returns the cached emission verbatim, including the stand-down mask it actually acted on. A backwards serial abandons the attempt.
- The controller's ObservingBuffer bucket is one step optimistic compared with the native matcher (the controller counts admitted steps from the last tap; the matcher charges per ring entry). This affects only the BufferedObserved telemetry.

### Randomness and timeline resets

- Random delays and the random terminal choice use a training-local SplitMix64, never the game's RNG. The native RNG is consumed by the simulation; drawing from it would perturb the deterministic profile that savestates and the rollback ledger depend on.
- The seed is derived from the training generation. Two controllers on the same generation draw the same delays.
- The RNG state is part of the savestate slot (`TrainingStateSlot::recoveryRng`). A load reproduces the same delay sequence.
- `resetTimeline()` is for a savestate load or a fail-safe scratch restore: the timeline was replaced, not the session. It drops the in-flight attempt (it would keep tapping into a ring that was replaced), the cached emission, the latched verdict and its tap count together, the edge memory, the retry debt and the step bookkeeping (the restored slot's serial is usually behind the live one, and the backwards-serial guard would fail the next step closed). It keeps the counters (the normal practice loop is save, get hit, load, repeat), the generation and the RNG; the caller installs the slot's RNG value.
- `reset(generation)` is a new session: counters cleared and the RNG re-seeded. Only here.

### Recovery qualification

`qoh99::recovery::qualifyRecoveryEvaluator` runs once at hook install and produces the measurement behind `RecoverySettings::evaluatorQualified`. The game-side wrapper `trainingQualifyRecoveryEvaluator` keeps the result beside `RecoverySettings`, which is reset wholesale on arm and on each new generation. Defaults are false / NotAttempted, because before the measurement neither pass nor failure is honest.

- The eligibility conjunction was transcribed from three native functions: the recovery evaluator, the pattern matcher and the direction-ring recorder. Throw response is not in the list; it has its own evaluator hook and its own qualification.
- Each address is resolved through the active build profile, never as a literal. The two shipped builds differ by a code shift, so a constant is a wrong address on the other build, not a missing one.
- The bytes at each resolved address are compared with the curated prologue that the model generator read out of the hash-pinned executable.
- It only resolves, reads and compares. It never calls, hooks, patches or writes. None of the three functions is a hook target (a production source scanner asserts this), and the check runs before `MH_ApplyQueued`, so the bytes compared are pristine. After the apply it would compare a trampoline.
- Resolution is one fact with three authorities that must agree: the profile resolver, which re-derives permission from the profile row and not from the cached selection flag; the consolidated catalog's column for the same selected build; and the catalog row reached by function id being the same row as the one reached by native symbol id. Otherwise a mismatched pair would verify one function's bytes and resolve another's address.
- Data requirement (the per-slot combat record that holds the recovery lock): only the address is checked. Static data has no prologue and its content is not in the file image. Its catalog class must be "data unchanged": a data row with a code-shift class would silently move the lock address.
- Two passes: pass 1 resolves every address (code and data); pass 2 re-resolves and compares bytes. A byte mismatch therefore still reports that the addresses were fine. First failure wins inside a pass.
- Fail-closed: no profile, unresolved address, uncurated signature, unreadable page, or one wrong byte all return false flags. An empty requirement list never qualifies. A prologue longer than the fixed compare buffer is refused as not curated.
- Refusal reasons are ordered: NoProfile (launcher problem; nothing was read), AddressUnresolved (model problem, or the address is not the expected catalog column), SignatureNotCurated, Unreadable (page not committed or guarded), PrologueMismatch (wrong image).
- The byte reader is injected so the check can run against a file image with no game. It must return false, not fault, on an unmapped address. The game-side reader (`trainingReadImageBytes`) goes through the guarded `rangeReadable` walk; the unguarded code verifier is only for hook targets already known to exist.
- Report: `addressesResolved`, `prologuesMatched`, the name of the refusing requirement, and `comparedPrologues` so "three matched" differs from "nothing was checked". The log line names the profile, both halves of the verdict, how many prologues were compared and, on refusal, the requirement and address.
- `recoveryEvaluatorReasonFor(attempted, addressesResolved, prologuesMatched)` is a total function. `attempted == false` dominates and gives NotAttempted; AddressUnresolved outranks PrologueMismatch. NotAttempted is reachable: the native seam check or the hook transaction can refuse before qualification runs, and that must not be shown as a failed check.
- A green report proves the transcribed code is the code loaded in this build. It proves nothing about whether the injector works.

## Contact observation

Native detours only append compact facts while an admitted offline-training step is running. The pure policy machines consume them after that same step completes. The command-side stand-down flag is consumed after composition, so detours use a copy latched across the one native call of the step (`g_trainingOperationNeutralForStep`): they stay stood down for a save/load/reset step until post-step finalisation.

### Contact events

`CombatContactEvent` is what the trigger controller and the frame-advantage tracker receive.

- `serial` is strictly monotonic across admitted contacts; zero means absent. `stepSerial` is the admitted step on which the contact was accepted.
- Contacts are delivered as one complete batch per boundary, ordered by serial. Opposite-direction contacts on one step must be delivered together so the tracker can name a trade. Triggers and the tracker get the same batch.
- An incomplete contact batch cannot decide a trigger, the latest multihit boundary or a trade. The whole boundary is discarded and the in-flight policies are reset; session counters and settings are kept. A syntactically valid event from an older step rejects the whole batch, and a rejected batch consumes none of the contact serial watermark. A malformed current boundary replaces an old result instead of leaving it visible.
- `primary` is false for a helper or projectile; its owner is in `attackerOwner`. A helper or projectile contact uses the owner's live response permission.
- Actor tokens and action epochs are captured at contact. Zero is a legacy "unspecified" value that is accepted and never compared; qualified integrations always supply them.
- Frame advantage needs `victimIsPrimary` and a conventional defender lock (`defenderLockEligible`). Armor and no-lock contacts set the latter false: the hit resolver can accept damage while armor suppresses the reaction transition, which is a real hit for On Hit with no conventional frame-advantage episode.

### Owner sample

`CombatOwnerSample` is the per-fighter half of the step sample. Actionability is never guessed from an action id.

- `responseReady`: the first point at which the fighter can make a normal post-contact response. Triggers use it for the dummy, frame advantage uses it for the defender. Native readiness is authoritative even if semantic telemetry disagrees.
- `naturalReady` and the recovery boundary (`PrimaryRecoveryDisposition`) are owned by the integration for the primary attack that opened the episode. Pending is zero so older callers that only set `naturalReady` still work. Ready certifies an exact recovery boundary: authored terminal, landing endpoint or paired throw release. Other terminal values exist so that a cleared or replaced integration latch does not degrade into a long timeout.
- Continued is an exact native continuation proven by the character data: recovery stays live and the action epoch watermark moves to the qualified successor (for example thrower 70 to the tech counterpart 72). Rechained means the attacker cancelled its own move into another attack, which the character data cannot prove. Mechanically both advance the watermark and declare nothing, but they are kept apart: Continued licenses conventional per-move frame advantage, Rechained re-anchors the measurement onto the new move.
- `guardCancelReady`: the exact authored guard-cancel permission, already gated to a valid fighter snapshot. It is sampled separately from the basic-action bit so an After Block recording does not fire several guard frames early.
- `defensiveLock` covers the complete conventional response path, not just numeric hitstun actions. `semanticPathValid` goes false only when the integration positively observed the path escape without a native response boundary.
- `measurable` defaults to true; the integration clears it as soon as the round or lifecycle stops being measurable.

### Response-ready predicate

`trainingNativeResponseReady` mirrors the game's own basic-action admission gate. Three terms:

1. Reaction lock: for the native reaction-command family only, the two recovery permission bits refuse all command parsing.
2. Basic-action bit: must be set (no contact-cancel alternative).
3. The handler must be able to commit an ordinary request at all (`combatActionCannotCommitCommand`; the collision/fall route ignores the transition request).

- Checking only term 2 is wrong during a knockdown: the frame can expose the basic bit while the recovery permits are still up. A trigger fired there presses into a closed gate and, since a response starts once, the dummy does nothing for that episode.
- The masks are effective masks: with the mirror bind the alternate form's bits are ORed in first, or a response is judged a frame early.
- The reaction-command family includes the whole 200+ band and action 37, not 36. It deliberately excludes ground hitstun (After Hitstun keeps the basic-action gate), idle, walk, crouch, guard, air guard crush and the recovery results. Too wide holds ordinary hitstun responses back; too narrow presses a knockdown response into a shut gate.
- Action 36 arms a wakeup episode but can never be the frame it fires on. The integration supplies `responseReady = false` there; the response fires later once the fighter reaches a state that can commit. Firing mid-fall would spend the one-per-episode response.
- This is the defender/reversal-ready fact. Attacker natural recovery additionally needs the exact terminal pulse, because some normals expose the bit during a cancel window while still active.
- A second opening exists (authored terminal latch set). It is published for observation only and nothing reads it as a permission.
- Response permission is never published while the actor-local hitstop countdown is nonzero.
- Throw reception is a defender-lock route only when the dispatcher corroborates the broad action band. Action 73 stays on that route until basic-response permission opens. The paired 70/72 hold and its release are handled explicitly.

### Actor motion pulses and epochs

- The actor-motion detour produces one-step pulses. Only its terminal edge ends conventional attacker recovery. A landing redirect stays in the same action and is followed until the later edge.
- Identity and action epochs distinguish pointer/character replacement and ordinary action changes. A same-id non-looping restart is detected from the handler-initialisation edge or a local-frame rewind. Known loops and landing redirects keep their epoch until an exact terminal or transition.
- Contact flags are captured at entry to the motion function, before the character handler can consume them and change action, so a later transition can be proven against the catalog's rules.

### Damage observation

The pending-damage detour records per-hit facts that exist nowhere in game memory.

- Recorded: nominal damage (pre-floor), the raw fatal-cause word (never decoded; one caller passes an unmasked dword, so values outside 0..15 are legal), the credited attacker slot as passed (two of the five native callers pass the victim's cached attacker field), the victim slot, and an outcome.
- Every genuine native entry is counted, but a detour entry is not a hit. The native body skips every mutation when the victim's completion field is set and returns that field, so `result == 0` means admitted. The pending-damage delta is the independent confirmation, because the result cannot see a mid-call table swap. Declined entries are counted and nothing user-visible advances. Admitted with a delta different from the request is reported as an anomaly count and the session continues.
- The capture is placed before the endless-round floor, which rewrites pending damage. When the floor pins effective life at zero, the published "record moved" value is what was retained; nominal damage and the admission verdict stay pre-floor.
- The native routine derives the owner slot from a byte on the victim. During table swaps the target objects need not repeat the table index there, and the hook does not require it.
- The victim slot doubles as the "nothing described" marker. The detour describes a victim only after proving its slot byte is 0..3, so the marker cannot collide. The wrapper shows the last-hit block only for a slot in range.
- A savestate load clears the description (`trainingClearLastDamageEvent`) by setting that marker, not by zeroing: observation serials stay monotone and nonzero, so an all-zero description would render as a hit of zero damage.

### Throw hooks

- The throw installer is reached from more than one native path. Only a fresh action-70 request is a new throw opportunity; a repeated action-70 actor does not create another automatic decision.
- The installer hook calls the original first. The two builds differ inside this routine, and only the resulting native pair proves a throw installed. No training write happens on a failed or unrelated call.
- The installer boundary sees every installed throw, including when a neutral victim never enters the input-driven tech evaluator. The contact is captured before an automatic latch can turn action 200 into 73 in the same step.
- The tech evaluator is input-driven; a neutral dummy may never reach it. The installer owns automatic admission. The evaluator hook only observes a real native Back+C acceptance and never manufactures a result. Its telemetry counts acceptances against the decision taken for the same defender the installer admitted.
- The verdict latch bit is set by the native evaluator or by training's policy at the proven throw-pair boundary, and consumed by the throw handler before it enters action 73. Other bits are preserved. No hook writes an action or transition field.
- Ordinary unteched throws do not necessarily call the throw response evaluator. The observer detects the exact transition into a catalogued reception dispatcher. The accepted throw victim stored on the thrower is read only to correlate a newly observed reception with the opposing action-70 actor; no broad action-range value can create a contact without that pairing proof.

## Contact policies

`TrainingContactPolicies` decides what the policy is; the integration's hooks decide where the native decision is intercepted. The mechanics are on [Training game mechanics](Training-Game-Mechanics.md). The game's parry mechanic is called Blocking in the wiki; the code says Parry.

- Rule: override the native decision at its existing seam and never reimplement its consequences. No chip suppression, no guard-gauge writes, no meter arithmetic, no hitstop constants, no synthesized flash. The native resolver runs afterwards and produces every effect. The resolver body is verified but never detoured; training overrides its callees.
- There is no per-build branching in the policy. Both shipped builds are semantically identical for these mechanics and differ only in addresses, which belong to the runtime profile.
- Faultless, Blocking and critical are three independent optional capabilities, each with its own qualification bit; Reduce is a fourth with its own seam. None is part of the mandatory training transaction. A total failure leaves training usable with native contact behaviour. Each seam logs a one-shot line proving it is reached.
- `TrainingContactPolicySet` is step-latched: `g_trainingContactPolicyLatched` is copied from the requested set once per admitted pre-step boundary and every contact hook of that step reads it. Without it the wrapper thread could change policy between the Blocking decision and the Faultless decision of one collision. A UI change applies on the next admitted step.
- Precedence (`ContactResolution`): Blocking first, then the guarded-contact path where Faultless lives. Training does not reorder this.

Per policy:

- Critical: selected by the attacker's slot, never by the defender or the EX owner. The one native RNG draw is always made, so the seed advances the same whatever the policy says; skipping it would desynchronise every other consumer of the stream. The bridge (`CriticalRollOverride`) is called from `hkRngDraw` with the draw already made. It returns the native sample, 0 (forces a critical: 0 mod any divisor is 0) or 1 (prevents it: 1 mod 32, 8 or 4 is nonzero). It never draws again and never uses a private stream. It uses the shared RNG hook owned by GameHooks; training requests it and does not create a second detour.
- The critical override uses a thread-local context, so only the draw the damage scaler makes is overridden, never AI, effects or projectiles. It is a depth counter, not a bool, so a re-entrant call cannot leave it armed. The context is reported and then restored unconditionally after the original.
- The critical truth table takes the guard-crush latch as it is before the original scaler runs, because the scaler consumes it. The latch is read without consuming it. Only "never any" touches it, by clearing it before the original runs: the doubling is an integer scale that cannot be undone afterwards. "Always single" with the latch already set does not also force the roll, which would produce the native x4 route.
- Faultless: dummy lane only; P1's own stays native. "Force" returns the detector's native family mode for the actor, not a boolean or a button id. An unexpected character id yields 0 ("no Faultless"). The supported set and the nonzero-mode set must be identical. Faultless does not auto-block: with no guarded contact there is nothing to upgrade. The native meter gate still applies under "always when legal".
- Blocking: the pending request is captured before the original, because Never must restore it. Only the odd, parry-enabled mode is overridden; the resolver calls the same function four other times with an even mode for ordinary guard. "Always when legal" must reproduce the matcher's two action-request writes as well as its return value 2.
- Reduce: selected by the victim's slot. The original always runs (it only reads the victim's command-history ring). The hook replaces only the mash detector's verdict for mode 1 and passes every other mode through untouched (mode 0 is the struggle-escape check). The resolver keeps its own 70/90 arithmetic. Native passes every verdict through unchanged, including unknown future values. Team lanes 2/3 stay native.

## Trigger controller

`TrainingCombatTools` receives one admitted step sample, the native permissions per fighter, and exact contact events. It returns only a request to start a recording or a move, plus display telemetry.

### Scheduling

- `reset()` clears settings and timeline state. `resetTimeline(generation, preserveObservationCounters)` clears generation-scoped latches, requests and counters and keeps the user's event configurations.
- The first observed step is a baseline. An episode is armed only by a transition into a reaction state.
- The pending queue holds 16 requests; overflow is `DroppedQueueFull`.
- `schedule()` sets `dueStep = edgeStep + delay` (saturating). The request is produced after the completed game step, so starting it now makes its first mask available to the next admitted step. Adding another policy step would make a zero-delay guard cancel one frame late.
- `serviceDue()` order:
  1. if the guard-cancel window is shut, drop every Guard Cancel request (`DroppedWindowClosed`);
  2. pick the best active request by priority tier, then sequence. If it is not due or its input window is shut, return and start nothing (priority owns the whole episode);
  3. if the recording owner is busy, drop all pending requests and report `DroppedBusy`;
  4. check availability (slot non-empty, move valid on this dummy); an unavailable best is dropped and the loop picks the next;
  5. on a winner, resolve "random recording" to a real slot, discard every sibling request, and keep the winner as the user-facing last event. Collision losses are only in `droppedCount`.
- Input window for a request: a recording is always allowed; Guard Cancel is governed by its own window; a generated move needs `responseReady`.
- A new accepted contact first discards the previous episode's pending requests and the wakeup latch, then latches the new events. A queued duplicate request for an event is removed together with its latch.
- `TrainingTriggerStepResult`: `macroSlotIndex` is zero-based and valid only with `requestMacroStart`; `moveIndex` is the one-based character-local row and valid only with `requestMoveStart`.
- Timeline boundary (round change, reset, unreadable sample): pending recovery edges and delayed recordings belong to the discarded timeline and never fire. Settings and session counters are preserved.

### Latches

- On Wakeup arms on entering a natural wakeup path action, and also on an accepted hit while already in such an action. A later multi-hit or helper contact can leave the same numeric reaction without restarting its identity; contact processing clears the old episode, so the latch must be re-armed from the current path or the latest hit would erase On Wakeup.
- `wakeupLatchStep_` is stamped on the episode's first step only. The game chains no-tech reactions. Re-stamping on each link moves the "one step after the episode began" guard forward and holds the response an extra step per link.
- Entering an air or ground recovery result clears the wakeup latch and its prebuffer licence.
- Guard Cancel: set by an exact Block contact; it schedules when the dummy is in a guard action (18..20) and `guardCancelReady` is set; it is cleared when a new non-guard action is entered.
- `markEventAnswered(event, step)` tells the controller that the episode was already answered from outside, namely by a prebuffered prefix that pressed while the dummy was locked and produced the move. It clears the latch and any queued request for that event. Without it the latch stays armed while the dummy is mid-reversal and fires the same move a second time when the reversal ends. That is wrong, not just redundant: a doubled motion can spell a different command in the ring. A later episode arms normally.

### Prebuffer licence

- `prebufferApproved(event, moveIndex)` / `wakeupPrebufferApproved(moveIndex)`: true only after the controller has made and kept the chance decision for the current episode, for that exact move index. The integration may push directions into the game's input history only under this licence. A skipped response must not change the native history at all.
- `prebufferEvent` allows On Wakeup, After Block and After Hitstun. Never the recovery (tech) events: a prebuffered motion in the ring can satisfy one of the native recovery patterns by accident. Not the two events that have no lock to schedule in.
- The licence is decided once, at the boundary that opens the episode (`preparePrebuffer`): the contact for After Block / After Hitstun, the wakeup latch for On Wakeup. It uses the same token mix as `schedule()` so the roll is reproducible per generation, event and step. The later request reuses that decision. An unprepared event rolls inside `schedule()`.
- Only a zero-delay generated move can be prebuffered. A recording, a delay or an unconfigured event is refused, and the refusal is journaled with its reason, because "no prefix was licensed" later looks like a trigger that fired late.
- A knockdown withdraws the After Hitstun licence prepared by the hit (a no-tech reaction cannot end in ordinary hitstun recovery) and decides the On Wakeup one instead. The event is chosen from the dummy's current reaction, not from the contact that caused it.
- A configuration change invalidates the licence. Withdrawals are journaled only when a licence actually existed.
- `prebufferRestoresGuard(event)`: true for After Block and After Hitstun. Those need the guard direction back after the motion walk; On Wakeup keeps the contiguous prefix because a knocked-down fighter cannot guard.
- `advance()` parameters: `zeroDelayWakeupMoveReady` is true only when the integration has aligned and retained the zero-delay generated prefix. `wakeupPrebufferInFlight` is true while a reversal is primed and holding its commit mask; it separates "the release is coming, wait" from "the prebuffer never engaged". `requiresWakeupRelease` on a pending request keeps its historic name; it means "prebuffered release" for any prebuffer-capable event.
- The prebuffered release is the preferred path, not a precondition. Priming needs a grounded, finite, unbranched reaction suffix; without it the response still comes out a few frames later through the edge path. With a reversal primed the request is held, not dropped, for its exact commit edge.

### Journal and diagnostics

- The journal records every decision for all eight events in order. `recordOutcome` is the single funnel for all terminal results. A latch that arms and never fires and a latch that never arms look the same from outside and are different bugs; the journal names the difference.
- `TriggerJournalKind`: Latched 0, Cleared 1 (the latch went away without firing), Scheduled 2 (the chance passed and a request was queued), ChanceSkipped 3, Serviced 4 (the queued request was handed to the macro or move), Outcome 5, PrebufferPrepared 6, PrebufferCleared 7.
- `TriggerJournalCause`: None 0, ContactHit 1, ContactBlock 2, ContactThrow 3, ActionEntry 4, NewCombatEpisode 5, Superseded 6, MutuallyExclusive 7 (another path owns this episode, tech versus wakeup), Fired 8, GenerationReset 9, NotConfigured 10, ResponseNotReady 11.
- Log names: kinds `latched`, `cleared`, `scheduled`, `chance-skipped`, `serviced`, `outcome`, `prebuf-prepared`, `prebuf-cleared`; causes `-`, `contact-hit`, `contact-block`, `contact-throw`, `action-entry`, `new-episode`, `superseded`, `mutually-excl`, `fired`, `generation`, `not-configured`, `not-ready`.
- Entry (`TrainingTriggerJournalEntry`): step serial, detail (action id, contact serial or chance roll), move index, event, kind, cause, macro slot. The licence entry carries the roll's verdict in `detail`: a prepared-but-declined prefix presses nothing and looks from outside exactly like an unlicensed one.
- The journal is bounded at 128 entries and drops instead of blocking. Drops are counted (`journalDropped()`). A journal that can grow is a leak, and one that blocks the step it describes is worse than none.
- The integration drains it once per step and writes it to the session. `drainJournal` with no output buffer still empties the ring. Leaving entries would wedge the journal full and count every later decision as a drop.
- `TrainingTriggerDiagnostics` is an allocation-free snapshot recomputed at the end of every `advance()`, including early returns. `armedEventMask` has one bit per event holding a latch. The armed event reported is the one that would win by priority.

## Reversal prebuffer

The prebuffer makes a zero-delay generated move come out on the first actionable frame. The native parse timing it relies on is on [Training game mechanics](Training-Game-Mechanics.md).

### State and rules

- The state names the trigger event, fighter, character, move index, generation, actor token, action epoch, resource and dispatch action, commit index, locked steps remaining, the predicted start step and the applied lead.
- The motion prefix is fed during a proven finite locked suffix. The activation mask is withheld until the native response edge and the chance decision. No state or action word is written.
- Commit index (`trainingWakeupSequenceCommitIndex`): the commit is the last step that presses a button. Everything before it is the motion. From it onward is the button and its release tail, which may hold a direction but press nothing further.
- One attempt per episode. The episode ends when the dummy is in no locked state; only that re-enables a prefix.
- Prime conditions: only generated, zero-delay actions on On Wakeup, After Block (guard 18/19) and After Hitstun (ground hit 21..23). The walk refuses airborne actions and refuses inside hitstop. Inactive WaitEligible telemetry does not suppress a natural or no-tech wakeup command. A recovery emission that is active conflicts with the buffered command and cancels it.
- The prefix does not pause for the guard scanner. During blockstun the attacker's records are active almost throughout, so pausing would delay the prefix past the stun.
- The response edge installs the first actionable action and advances the action epoch. The new identity is pinned so the activation mask cannot cross a replacement or a same-pointer restart before the next input parse.
- At the compose boundary the immediate-transition field may still describe the just-completed wake transition. The game's parser saves and clears it before reading input, so it is not a reason to suppress the activation. Action identity, native permission, forced action, freeze, COM and command-child gates stay pinned across that boundary.
- Cancelling a prebuffer revokes a ring seed it never pressed and runs the trace tail out. Chain-link teardown stops the sequence and does not start another.
- A prebuffered start measures latency from the edge and should read frame 1.

### Scheduling arithmetic

Three independent quantities: A = ticks until the dummy can act (state model), B = how far ahead the button must go (`kTrainingParsePressLead` = 1, the tap is parsed on its release frame), C = direction steps before the button (`commitIndex`). The prefix starts at A - (C + B); the commit lands at A - B.

- `kTrainingChainLastTickIsActionable` = 1: the locked-steps count includes the tick the chain ends on, but the terminal is processed inside that tick, so the fighter can already act during it. The actionable step is `remaining - 1` ticks away.
- Verification each step: `remaining + cursor == commitIndex + 1 + kTrainingChainLastTickIsActionable + appliedLead`. The same lead must appear in the prime, the verification and the release, or a corrected move primes and silently falls to the late path.
- The verification uses the same walk the prime used: the stun walk for events where `prebufferRestoresGuard` is true, otherwise `trainingStepsUntilDummyCanAct`.
- Scheduling is on the response gate, not on the action's terminal. The fallback is the terminal walk when the gate cannot be read ahead. A gate answer of zero means the press window has gone and nothing is prebuffered.
- Early release: when `cursor == commitIndex` and `remaining == 1 + kTrainingChainLastTickIsActionable + appliedLead`, the button is released on the live frame walk. Waiting for the observed response edge is two frames late. An early release presses before the parser gate is open by design, so the gate check is skipped for it; the edge-release path remains as fallback and keeps the check.
- The episode is marked answered the moment the commit goes in. When the activation was already released on the last locked step, the controller's request at the edge is treated as satisfied and recorded as Started. It is not `DroppedBusy` and not refused as an unprimed late command.
- Knockdown chains: the suffix walk covers only the current action's authored chain, and some characters chain several actions. If after the sequence ran out the dummy is still in a reaction, the prefix was aimed at a link: tear it down, set `episodeAttempted`, and do not re-prime in this episode. The late path answers, logged with prebuffered=0.
- Known blind spots of the state model: an alternate form's second authored chain, and whatever a handler chooses after a terminal.

### Guard pad (stun events)

- On a stun event the motion walk is moved to the front of the lock and guard-holding steps fill the gap immediately before the commit (`trainingPadReversalSequenceWithGuard`, `trainingReversalGuardPad`). Back is logical Left in the sequence's facing-relative space; the emitter mirrors it to live facing, so a side switch mid-stun stays correct.
- The pad is solved from `(commitIndex + pad) + 1 + chain + lead == remaining`: `remaining - commitIndex - 1`, zero if the motion already fills the lock, clamped to `kTrainingCommandRingWindowFrames (16) - commitIndex - 2` (the commit and its release tail also sit inside the window). When more remains than the pad may hold, the prime waits for `remaining` to come down. Filling the lock first and computing the target afterwards lands one past `remaining` at every value and never primes.
- `kTrainingCommandRingWindowFrames` is a spacing budget, not the game's window. The real match window is an immediate inside each character's command evaluator; 16 is the most common value. Nothing depends on it for correctness: a seeded motion being read as a longer command is prevented by the barrier entry.
- A stun prefix also waits for the guard's own ring entry to age past the matcher's window. On wakeup there is no guard entry and no wait.

### Stun walk

`trainingStunRemainingSteps` counts the steps the dummy is still stuck in guard stun or ground hit stun: ticks left on the frame being played plus the durations of the frames after it up to the terminal.

- Limits: 32 frames, 240 ticks.
- Refusals (named in `g_trainingStunWalkRefusal`): not a guard or ground-hit family, hitstop active (the clock is stopped, the count would be short), a sentinel duration (air guard), a loop, anything out of bounds.
- A blockstring re-entering guard re-runs the init and resets the frames; this is handled by re-reading every step.
- It is separate from `trainingWakeupLockedStepsRemaining` on purpose. The knockdown walk requires grounded, no vertical motion, no pending transition and no queued forced action; the pending-transition field is routinely set during blockstun, so the knockdown walk always refuses there. Its refusals are named by clause in `g_trainingSuffixRefusal` (for example `not-a-locked-action`, `com-or-permission`).
- `g_trainingPrimeClosest` / `g_trainingPrimeClosestReason` record the smallest `remaining` the walk reached in the episode and why it still refused. The reason a licensed reversal did not prime is logged once per episode, latched on the dummy's action epoch. The first attempt is at the contact edge inside hitstop and always refuses.

### Motion seeding

`trainingSeedMotionIntoRing` writes the motion of a response into the game's direction ring behind the head; the head keeps the guard direction. Only the button is then pressed on the actionable frame.

- Rejected alternatives: synthesising the motion across frames (contends with the guard for the direction lane, so the dummy stops blocking), and forcing the action unconditionally (overwrites blockstun).
- No seed while the direction-kill latch is live; it zeroes what is recorded, so the seed would be blanked.
- Only the directions of the steps before the commit are collected, repeats dropped (the ring gains an entry only on change). At most 8 entries.
- Entries are written oldest first so the newest motion entry is directly behind the head, each with dwell 1 (the matcher charges dwell, not entries, against the window).
- Barrier: the slot behind the oldest motion entry is written neutral with dwell 64, well past the widest native window. The matcher spends its whole budget crossing it, so nothing older can be combined with the motion. Example of the trap: a seeded 236 in front of the guard's own down-back and an older back reads as 41236 and fires a different move. Neutral is used so the barrier is never an element of a command.
- The log records what went into the ring and the head value. If the head ever shows something other than the guard direction, the seed took the guard's slot.
- Revoke (`trainingRevokeSeededMotion`): a seeded motion whose button never came (the next hit of a blockstring replaced the episode) stays reachable in front of its barrier, and any later button could fire it. It is revoked by stamping a barrier over the slot directly behind the head. Never the head.

### Engine action request

`trainingRequestFighterAction` writes the action request the way the game's own paths do and installs it with the native forced-action applier, instead of synthesising a controller. Where the engine can be asked directly, no parse timing or ring collision applies.

- Gates, in order (refusal named in `g_trainingEngineRequestRefusal`): the same permission the native command evaluator applies; the dummy must be in a free action, not guard, ground hit, a reaction family or a cannot-commit action ("still-in-stun"); no queued forced reaction ("forced-queued"); no hitstop.
- A pending transition flag is not a refusal: the native input step saves it, clears it, runs the evaluators and restores it, so it is normally set on the steps a response is wanted.
- Just writing the request pair starts nothing in crouch and guard handlers, so the installer is called. After the call the queue must read consumed, otherwise the applier did not run.
- The applier (`kTrainingForcedActionApplyAddr`, qualified by `trainingQualifyForcedActionApply`) has identical layout in both builds; its prologue is compared before any combat-tool call.
- The trigger fires on the step `responseReady` turns true, which is the step the fighter returns to a free action, so the free-action gate costs no latency.

### Learned lead

- At prime time the prediction is recorded: `remaining` locked steps are left, the commit takes the last, and the move should start on the step after. The difference to the actual action change is the scheduler's error, per character and move.
- Table: 64 slots keyed by (character, move), session local. `trainingReversalLeadObserve` folds in delta = observed start - predicted start, applied whole (integer ticks, deterministic engine). It is updated only from a prebuffered attempt whose prediction survived: the late path never claimed a start step, and a replaced episode would mix in another timing.
- `kTrainingReversalLeadMax` = 2: a larger delta is a different bug, and a large lead can ask for a `remaining` no knockdown reaches so the prefix never primes.
- `trainingReversalLeadDecay`: an episode that ends without priming while a nonzero lead is in force moves the lead one tick toward zero, so the next knockdown can prime and re-measure.

## Frame advantage

- `FrameAdvantageState` values are append-only. Appended diagnostics keep the layout and meaning of all earlier public fields. `reason` names the terminal state. `unmeasurableCount` counts explicit invalidations only; timeouts stay in `timeoutCount`.
- Presentation lifetimes (the readout, the gap alert) are aged inside `advance()`, not in the wrapper, so any number of paused presents leaves a result untouched. Polling or presenting the result is read-only.
- Steps must be contiguous. A missing sample is a StepGap and kills a live episode. After a missing sample the new boundary can still open a self-contained exact-contact episode, but a live episode cannot cross the gap.
- The native terminal edge of an action is the recovery boundary. The post-step action is not required to show the basic-action bit, because a buffered dash, jump or attack may already have consumed the opening in the same step.
- An exact native continuation keeps the contact episode and moves its source identity to the new action. Same-action frame redirects, including exact landing targets, stay inside the same epoch.
- Throw holds (70/70, the 70/72 handoff, 72/72) are paired, non-actionable holds with no authored terminal. Their first actor-identical, non-forced exit is the thrower release and is the recovery boundary, also when a buffered action consumes it in the same step.
- On an attacker cancel the episode re-anchors instead of ending as Cancelled: the epoch watermark moves, nothing is declared ready, and a per-episode counter records each re-anchor. Narrow on purpose: attack-into-attack only, never a throw or cinematic path.
- A cancel or response permission on the attacker is not natural recovery. A helper or projectile has no primary action that reaches a natural terminal, so its owner may be stamped ready on the contact boundary through `responseReady`.
- A terminal result is retained and not counted repeatedly. Both sides becoming ready on the timeout boundary completes the measurement (completion is checked first).
- Lifecycle failures: a live episode may publish one explicit failure. Repeated observation of the same failure is not a new result, and the failure must not become the next round's retained readout.

Gap measurement:

- A gap candidate is armed on the step the defender becomes actionable inside a live episode. It stores the attacker/defender pair and tokens. It is consumed by exactly one contact whether or not it qualified; a declined opening is spent. It is dropped by anything that makes the observation untrustworthy (unmeasurable episode, timeline boundary, identity change).
- The gap decision is made in `beginEpisode` (`applyGapToEpisode`), before the new episode has measured anything, and published with the episode it precedes. "Was a number already on screen" is captured before the state is overwritten. If it was, the gap is suppressed and the anchor is dropped so a later contact cannot revive it.
- Anchor and contact on the same step measures 0.
- The gap display countdown (`ageGapReadout`) is separate from the readout lifetime and ticks once per admitted step.

## Action catalog

- The `.cpp` table is mechanical output of `generated/generate_training_action_catalog.py`. The generator refuses to emit unless both supported game profiles classify all 35 x 256 cells identically (semantic and structural).
- Action families describe the actor action value. Unknown states stay explicit and fail closed; callers must not infer permissions from numeric ranges. The catalog never guesses an action write.
- Exit evidence is structural only and holds no frame counts: the two builds' resources do not have identical timings.
- Character ids: 0..33 follow the selectable-character resource order; 34 is Edifel (Kaede's partner); 35 aliases Kanako's resource (Mizuho's partner); 36 aliases Comic Serika's resource (the clone). Runtime-only actor ids alias the resource rows of their base character without duplicating generated data. Invalid ids and actions return Unused. The same numeric action on an unrelated resource never inherits a rule.
- Episode admission query: false for unproved and unused states, the capture state, throw and throw-tech states, and the broad >= 200 reception/script band. It is an admission policy, not a statement that the action is ready.
- The dispatch family enum describes the complete native action dispatcher switch on the separate dispatch value, not the resource action. Only the exact dispatcher cases belong to the reception family; other values >= 200 are not folded in.
- Contact observations use native result bits where possible. None is a whiff. AlternateActorMode names the non-contact selector used by paired-fighter substitutions.
- Transition proof: an observed action change (or same-action frame redirect) is tested against the exact per-resource move behaviour rules from Attack Studio. Decision frames are zero-based. A rule with extra native state branches is proven only when the observed target disambiguates the branch. Unknown and ambiguous transitions return Unproven. A rule can prove a side effect without continuing the action. A capture, throw or script transition can be proven but must not be used as an ordinary attack continuation for frame advantage.
- A fixed NoHit rule covers whiff, guard and clash, never an ordinary hit; the paired hit rule owns the same decision frame.
- Owner normalisation: live partner and form ids map to the selectable command owner (34 to Kaede, 35 to Mizuho, 36 to Comic Serika). This is separate from the resource mapping: a move trigger sends the selected player's command, it does not write into whichever actor resource is visible.
- Move rows are generated from Attack Studio's per-character move catalog. Presentation families are append-stable metadata and never grant a native permission. The guard-cancel flag is a conservative UI hint; native input and the live parser stay authoritative.
- `moveIndex` is stable and one-based per normalised character; zero is disabled. An invalid pair returns an invalid view and a zeroed sequence.
- `relativeSteps` is a bounded static sequence in the canonical logical mask encoding. Directions are facing-relative: the caller applies `qinput::applyNativeFacing` with the dummy's current facing to every step. The sequence starts and ends neutral. It is meant for the exclusive dummy-lane playback owner and must never be OR-ed with human, recovery or macro input.
- `copyTrainingMoveSequence()` produces the executable sequence: after every step that presses a button it inserts one step with the same direction and the button up, unless the next authored step already keeps that direction. Same button steps in the same order, never shorter. If the bounded array cannot take another step the original notation is kept, not truncated: a clipped command is worse than a late one. The view keeps the pure notation.
- Choice filters are shared by UI and runtime and fail closed. Evidence rows stay queryable even when their notation cannot prove a standalone trigger. The static event filter is shared by the DLL and the wrapper; live posture is a separate check because block, hit and throw recovery can end grounded or airborne. Air guard is a real guard action, so an air-context special stays eligible and live context filtering decides.
- Catalog ABI handshake: a compact value from the first eight hex digits of the full fingerprint (`triggerMoveCatalogId` in the status). The wrapper compares it before sending a move ordinal, so mixed catalog builds fail closed instead of selecting a different command with the same index.

## Reset and restore transactions

### Round character image

- Captured once per round on the first frame both active fighters report action state 0. The capture validates every owned region itself; other action-machine fields are not extra gates that could push the capture to a later idle frame.
- Capture is called at the qualified pre-step boundary, which observes the last completed native frame before this frame's hotkeys or fight input apply, so a held button cannot steal the first idle image.
- Contents: four physical actors (active and alternate form for both players). Each actor owns two mutable children outside its record: the command-history object and the frame-data heap. Children can be shared by the two forms, so they are stored once by address. Plus one fixed partner/form record per player (owner slots 0 and 1 only).
- An unloaded alternate slot is still restored as a physical actor record but owns no children.
- The command-history kill latch is not restored: it exists only to suppress recorded directions across a native round transition, and resurrecting it would make the restored idle fighter ignore movement.
- A form change swaps the active and alternate pointers. Any other pointer pair means the actor allocation changed and the image no longer names the live character.

### Position planning

`TrainingPositions` is pure math. Native helpers still own the facing flip, the collision refresh and the world clamp. A complete proposed layout is calculated and validated before the hooks commit any custom write.

- `planPositionPreset`: RoundStart copies the native anchors and camera from config and must stay excluded from the close-contact derivation, because ResetRoundStartNeutral depends on reproducing them exactly. The four close presets call `closeAnchorSeparation` with the live collision bounds. A constant cannot work because the anchor is the sprite origin and facing mirrors the box.
- Bounds go in world order (left fighter, right fighter), not player order. LeftCorner is the one preset where the left fighter is P2. Passing them in player order there measures the gap from the wrong edges and the plan is then rejected as crossed, hiding the real cause.
- Bounds must be read after the preset's facings are decided, because a collision box is facing-specific.
- `closeAnchorSeparation` = left.right - right.left + contactGap, raised to the centre-order floor (`centreOrderedSeparationFloor`: the smallest integer strictly greater than ((l.left + l.right) - (r.left + r.right)) / 2, using floor division so negatives round correctly), and never below 1. A matchup whose boxes would need a non-positive anchor gap still plans a legal, ordered pair.
- `PositionPlan.anchorSeparation` records the separation the preset actually asked for. The live commit check compares against this value, never against the fixed round-start constant.
- Camera for non-round-start presets: anchor midpoint minus `cameraBias` (32), clamped. This reproduces the relation the native round start has between camera and anchors.
- `validatePositionPlan` rejects: invalid config, invalid facing (the left fighter must face right and the right one left), camera out of range, a fighter's box outside the world, a crossed pair (`FightersCrossed`, value 6), and `EdgeGapNotSatisfied` (value 9) only when the caller asked for a positive `minimumEdgeGap`. The shipped configuration uses 0, so that error is never produced. Overlapping or touching boxes are accepted: the game separates them itself. Only RoundStart can still produce overlap.
- Center and VeryClose are both kept because preset values are ABI. There is no invented spacing constant.

### Placement

`trainingApplyPositionPreset` places the pair. The round reset is never called.

- Order: the caller restores the captured idle image first (so every measured box is an idle box), then facing is committed, then collision bounds are read, then the plan is computed and re-checked against `planPositionPreset`.
- "Separated" means ordered, not disjoint. A crossed pair is rejected: the engine picks its push direction from the box centres and would drive the pair further into the swapped arrangement.
- Alternate-form actors are optional everywhere. They are zero unless the game loaded a character into the slot, and contribute no postcondition. Treating an unloaded slot as a fifth actor makes every custom placement fail closed.
- If the game's own clamp disagrees with the validated plan, neither the one-pixel correction nor an approximation is kept: the reset fails and the caller restores the pre-step scratch image. No native fallback exists.
- Camera: all four camera fields (live, previous, parity pair) are repaired, because the next camera update observes the previous/parity pair.
- On success, and only then, the committed anchors and facings are latched for the validation one step later.

### Reset order

`trainingResetPairToPreset` and `trainingApplyRoundStartNeutral`:

1. capture resource state (`trainingCaptureResetResourceState`);
2. despawn transient actors;
3. restore the captured actor records;
4. native combo teardown;
5. restore the captured child regions;
6. apply the position preset;
7. apply the resource state (`trainingApplyResetResourceState`).

- Transient pools are outside the character image, so they go first. Actor records are restored before the teardown so that routine sees valid idle frame and child pointers even if the reset interrupted a hostile state. The teardown writes four command-child fields, so the captured child regions are restored after it.
- `trainingDespawnTransientActors` walks 30 effect actors and 120 clones (the counts the match loop walks and the rollback snapshot uses). `trainingDespawnCharacterAuxActors` frees only the fighter-derived entries in the shared auxiliary pool (25 slots).
- `trainingClearComboReadout` calls the native teardown for both active actors and both loaded alternate forms, then verifies the visible counter is zero.
- Reset resources are separate from the refill path. Erasing the fighter action also erases the EX payment and life-settlement transactions that action created, so the reset cancels their metadata instead of returning Busy and letting them mutate the restored idle state one tick later.

### Round-start neutral validation

`trainingEvaluateRoundStartNeutral` runs on the admitted step after an accepted reset and proves the restored action-0 image and the committed placement survived one native simulation step.

- It records the step serial the reset was accepted on and does not run until the serial has moved; otherwise it would read back its own transaction.
- It compares against the anchors and facings the last successful commit wrote, not a recomputed plan. The question is "did the reset land and hold", not "would a reset land now".
- `evaluateRoundStartNeutral` returns one set bit per satisfied clause; a clean reset equals `RoundStartNeutralAllBits`. Clauses: action == 0, dispatch == 0, init running, no pending transition, grounded, no terminal latch, no wall contact (informational), facing as expected, no round result, fatal idle, not COM-owned, locks clear, committed position plan matched, frame index in range (the current-frame pointer lands on a frame-record boundary inside the fighter's own frame table).
- Three bits escalate (`trainingRoundStartNeutralEscalatingBits`): no round result, not COM-owned, frame in range. Their failure means the deterministic image is not what the runtime believes, and the session fails closed. An unreadable observation returns zero bits and therefore escalates.
- Every other cleared bit is reported and never repaired. Undoing a committed, validated reset because the next native step changed an informational idle detail (a latched wall bit after a corner reset, a declined action request) would be worse than reporting it. The split must not be flattened.
- The action test here is exactly `== 0` and must not be unified with the free-movement allow-list. A fighter that came out of a reset walking fails here while being neutral for the predicate.

### Savestate slots and restore ordering

Training savestates use the production savestate owner (see [Savestate and determinism](Savestate-and-Determinism.md)). A slot adds training-side state: `TrainingStateSlot::recoveryRng`.

`trainingFinishRestoredImage` runs after a load and after a fail-safe scratch restore:

1. reset the timeline machines first, before any validation (a validation failure does not put the old timeline back). `preserveObservationCounters` distinguishes load/scratch restore (session counters survive) from arm/generation change;
2. install the slot's RNG, after the machine reset (the other order would seed the reloaded timeline from pre-load state). After a scratch restore the scratch image's RNG state is what the pre-step timeline draws from;
3. native validation and sound reconciliation;
4. restore the captured FPU image last, because validation and sound can touch x87/SSE state.

- Timeline state reset on restore: the per-hit description, the AfterCombo settle counter, the neutral debounce, the recovery attempt in progress, the prebuffer state, and both members of every pending pair (including fields that are only read while Pending is set).
- Not reset on restore: the recovery RNG (restored from the slot), settings (policies, recovery modes, guard mode), the EX pin, session counters.
- Macro and character-move playback are timeline state and are stopped inside the restore, not only in the ordinary Load caller. A scratch restore can return to the same admitted step and must not let an orphaned response continue against a different history.
- Sound on load: duplicate endpoints 0..63 are stopped. Base buffers 0 and 1 are BGM-owned and survive a training state load; 2..255 are transient voice/SFX buffers. See [Audio](Audio.md).
- `resumeAfterOperation` (input) and `operationNeutral` (compose) make the load step a clean neutral without demanding a release.

### Failure handling

- A handler that owns the image transaction restores the pre-command scratch image on validation failure (`trainingRestoreScratchOrFailClosed`). If no scratch exists or the restore fails, training fails closed.
- A component transaction (refill, set, resource policy) undoes exactly the records it already wrote (local undo), not by a whole-image scratch restore, which would also revert an already acknowledged command of the same batch. Only a failed local undo escalates to fail-closed. An ordinary validation rejection is a rejection and the step continues.
- A validated address that refuses a write means the process image is not what the runtime believes: fail closed, do not scratch-restore.
- An invariant violation (`trainingInvariantsHold`) or an escalating round-start bit fails the session closed (`trainingFailMutation`). From outside that is a hard freeze: ordinary commands and native simulation stay disabled.
- The one exception is the return-to-select transaction: `trainingDrainFailedRecoveryCommands` is a bounded drain so stale commands ahead of Return cannot trap the player.

## Resources

### Planners

The planners in `TrainingTypes.h` compute and validate values only. The game-thread integration reads the native record at the validated pre-simulation boundary, sign-extends each dword to int64, asks for a plan, and writes only when the verdict is Apply.

- All checks are in signed 64-bit space. The game's life settlement is unguarded int32 arithmetic; an out-of-range component means the record is not what was modelled, and the answer is to refuse, not to clamp.
- `RefillVerdict` maps 1:1 onto the command acknowledgement, so the handler invents no policy: Apply 0 is Applied, Busy 1 is RejectedUnavailable (retryable), Corrupt 2 is NativeValidationFailed, Invalid 3 is RejectedInvalidSetting.
- Corrupt and Invalid blame opposite parties. Corrupt: the record is not what we modelled; look for an unmapped writer. Invalid: the request is outside the modelled range; look at the slider. A malformed record is Corrupt even when the request is legal, and the request is not examined. A refill has no request, so it never returns Invalid.
- Plans default to Corrupt. A refused plan carries no value and an empty step list, so a caller that ignored the verdict still writes nothing.

Life:

- `planLifeMax(lifeLevel)`: valid for level 0..255; a negative level is treated as a misread config record.
- `LifeRecordImage` is the life record: current, pending damage, reserve, settle timer. Effective life = current + reserve - pending damage.
- `planLifeRefill` refuses (Corrupt) when: max life is below 9200, does not fit int32 or is a value no life level produces; any component is negative or does not fit int32; current is above max life (not clamped); current + reserve or the effective life does not fit int32; the effective life is negative; or the intermediate state after the first write (current = max life with the old reserve and pending still live) does not fit or is negative.
- A refill writes four components: current = max life, pending 0, reserve 0, timer 0. All four are replaced, including mid-combo. That state is a fixed point of the game's settlement function, so nothing drifts until the next hit and no "recently lost" segment is left. Planning an already-full record gives the identical write.
- A refill may write its components in any order because it only raises effective life (the integration writes current first). A set can lower it, so the write order is part of the plan. `planLifeFixedPoint` emits up to 5 steps: current = max(current, requested), then pending 0, reserve 0, timer 0, then (only if current was raised above the request) current = requested. Every prefix of the sequence leaves effective life at or above the minimum; the pure test asserts every prefix.
- `planLifeFixedPoint(image, maxLife, requested, minimum)`: Corrupt if the source record is invalid or its effective life is below the minimum; Invalid if the request is below the minimum or above max life.
- `planLifeSet` uses minimum 1: a request of 0 is refused as Invalid, not clamped.
- `planLifeReset(image, maxLife, restore)` uses minimum 0. A position reset discards the hit action, so it must settle the life record too. With restore off it preserves the effective value exactly, including a legitimate zero from the endless-round floor, while clearing pending, reserve and timer. With restore on it installs full life. It never returns Invalid; an Invalid from the inner plan is reported as Corrupt.
- The plan carries the fixed point it lands on, for the read-back check.
- Life and guard gauge have no in-flight state, so they are never Busy.

Guard gauge:

- `planGuardGaugeRefill(observed)`: Corrupt when the observation is outside 0..100, else writes 100.
- `planGuardGaugeSet(observed, requested)`: Corrupt for a bad observation, Invalid for a request outside 0..100. Zero is legal.

EX meter:

- Only stocks and fraction are ever planned. The plan structs have no field for state, timer or pending lanes, so a write to them cannot be expressed. That is a structural guarantee, stronger than a guard.
- Busy comes first and outranks Corrupt and Invalid: spend state -1 or -2, or any nonzero pending lane, returns Busy before any range validation. The lane test covers the removal sequence; the state test covers the tail frame where the last unit is paid but the animation is still up. Spend state 1 (the gain animation) is not Busy; refusing on it would make the refill fail every time the dummy just built meter.
- `planExRefill`: restores to full (9 stocks, fraction 0, the state the game itself converges to) or to the pinned `ExRestoreTarget`. A pinned target that is out of range falls back to full: the pin is a preference, never a licence to put the meter where the game would not.
- `exRestoreTargetValid`: stocks 0..9, fraction 0..53, and not 9 stocks with a nonzero fraction.
- `planExSet`: same Busy rule; Invalid when the request is out of range or is 9 stocks with a nonzero fraction.
- `planExReset(stocks, fraction, restore, target)` is the reposition variant. It has no Busy refusal, because a reposition erases the character action that owns any in-flight EX payment. Stocks and fraction are preserved or replaced, while the runtime side resets state, timer and pending lanes to their round-idle zeroes.
- `planExFractionCharge` (the held charge action): same Busy rule. Corrupt for out-of-range values or 9 stocks with a nonzero fraction. Otherwise: at 9 stocks write 0 stocks / fraction 0 (wrap to empty); at fraction 53 write stocks + 1 / fraction 0; else fraction + 1.
- `planMeterChargeCadence(counter, held, admitted, interval)` is the single source of the held-charge cadence. Not held, or interval outside 1..60: counter resets, no fire. Held but not admitted: the counter is kept. Held and admitted: counter + 1; when it reaches the interval it resets to 0 and fires.

### Targets

- `TrainingRefillTarget`: Both 0, P1 1, P2 2. Both is zero so a zero-initialised payload means "refill everything", never "silently refill only P1". An out-of-range target addresses nobody.
- Slots 2 and 3 are deliberately not expressible. Training is 1v1, and the game's round adjudication dereferences a pointer with no null check inside its slot-2 death branch; that pointer is null in a 1v1. This is a crash gate.
- `refillTargetIncludesPlayer(target, player)` is the only membership test; the caller iterates players 0..1. There is deliberately no first/last-index helper, because an index range invites an off-by-one that would reach slot 2. `refillTargetPlayerMask` gives the same answer as a bit set, built from the same function.

### Transactions

All refills and sets run only from the admitted pre-simulation boundary (the command drain, or `trainingConsumeRefillRequests`). They land before every native life, gauge and meter reader of the tick and never inside a collision resolver. Every transaction validates all targeted records before writing any.

- Refill requests from hotkeys are one-shot bits in `g_trainingRefillRequest` (life bit 0, guard gauge bit 1, EX bit 2). A hotkey edge only latches; the hotkey table can run on a frame that does not simulate at all. `kTrainingRefillNativeF4` is life + EX only and is kept narrow on purpose (a `static_assert` pins that it excludes the guard gauge). It documents the native semantics; the training refill asks for all three separately.
- Life (`trainingApplyLifeRefill`): the max life comes from the active config record (`trainingNativeMaxLife`), which is silent because the publisher calls it every frame. The match-start copy of the config is compared for diagnostics only and is not a gate.
- Guard gauge (`trainingApplyGuardGaugeRefill`): the record is indexed from the live actor like every native writer, with no cross-check against the mirror's identity bytes. A duplicated fighter table is detected and written once. An observed value outside 0..100 is logged with the value.
- EX (`trainingApplyExMeterRefill`): once per distinct owner. Stocks are written before the fraction, and only those two fields. `trainingChargeExFraction` writes stocks first when a fraction completes.
- Sets (`trainingApplyLifeSet`, `trainingApplyGuardGaugeSet`, `trainingApplyExSet`) share every address helper, bound and fail-closed rule with the refills. The life set's write order is applied verbatim from the planner.
- The combat record base comes from the consolidated native catalog, not a literal, because the manual-recovery eligibility and the qualification routine resolve the same row. `static_assert`s pin the catalog value to the expected offsets.
- Trap: the legacy address-map name for the guard gauge address is "health". Lethal life is elsewhere. A `static_assert` ties the two spellings together.

### Neutral predicate

`trainingSampleFighterNeutral` / `trainingSampleNeutralGlobals` only sample. The decisions are pure (`evaluateFighterNeutral`, `evaluateNeutralGlobals`), each refusal reason testable without a game.

- The result is a bit mask naming each failed clause; zero means neutral. The bit values are the wire contract shared with the wrapper; the C++ names are not. All failing clauses are reported.
- Clauses per fighter: unreadable; slot out of range; alternate form active; primary action not in the free-movement set; dispatch action not in the set; init state not "running"; transition pending; the unresolved "lock" word set; posture not grounded; terminal latch; round-result latch; fatal recorded; COM-owned; recovery lock; recovery phase latch; native combo counter active; damage unsettled.
- Global clauses: round-result state nonzero; the fatal-hit-disable flag set. The predicate refuses under that flag in addition to the step invariant, because data taken under it looks plausible and is worthless.
- A failed read answers "not neutral" and nothing else is evaluated: every other clause would be reading zeros that were never measured. A slot outside 0..1 is reported but never used to address the per-slot record.
- The free-movement set is exactly four action ids: 0 idle, 26 and 27 walk, 28 crouch. Both action fields are tested against the allow-list independently and are not required to be equal (the primary field carries ids the dispatch field never does). Each reported bit then means exactly one field.
- Posture accepts both grounded classes, because whether every character's idle frame uses the first has never been observed.
- Not clauses, on purpose: wall contact (idle in the corner is a legitimate neutral) and paused/frozen (the admission gate never reaches this code while frozen).
- It is sound but not complete: a conservative floor, not the actionable-state test. The four ids are known actionable from live observation on one character; states outside the set may also be actionable. Labels must not imply otherwise. The "lock" word's meaning is unresolved; it must never be presented as a proven lock.
- Allow-list, not deny-list: a deny-list over a partly mapped action space would classify an unmapped action as neutral. The reaction deny-set (`trainingReactionOrRecoveryAction`) is used only where a deny-set is sound: to answer "is this side definitely still in a reaction", where over-inclusion only delays a refill. It includes the guard actions (a blockstring is not a settled episode), the throw reception band (everything from 200 up, the same single bound the native recovery evaluator uses) and the throw-tech result 73. It excludes the ground dashes, the free-movement ids, the air dashes and 72.
- With walk and crouch accepted, the predicate is not byte-identical to what the native round reset installs. On every clause other than the action fields it still matches the state the round reset installs and the idle handler maintains.

### Policy triggers and the tick

`trainingConsumeResourcePolicies` runs from the same seam as `trainingConsumeRefillRequests`, once per admitted step. Stages: sample every input (authored frame flags and wall-contact flags for the recovery debugger are sampled in the same epoch; an unreadable fighter leaves both zero and `resourcePolicyValid` false); advance the machines, fail closed; then three independent transactions in fixed order, health first because it is the only lethal-adjacent one. A rejection of one policy never suppresses another.

- `NeutralTrigger`: the broad predicate must hold for 2 consecutive admitted steps. Insurance against a one-frame coincidence during an action transition. One non-neutral step resets the hold. Returns true on every step after maturing.
- `IdleStateTrigger`: both fighters' primary action in the free-movement set for 11 consecutive admitted steps. A level, not an edge. It deliberately ignores the other clauses (action lock, posture and terminal bookkeeping may linger after both fighters are back in free movement), so those fields cannot block a restore-all request. `trainingExactIdleAction` keeps its historical name because source-contract tests search for it; it accepts the whole free-movement set.
- `ComboEpisodeMachine` (per defender side; Idle, InEpisode, Settling) is not keyed to the HUD hit count. Three independent signals make it sound over a partly mapped action space: the native per-slot combo counter, native damage-settlement idleness, and the damage detour's admitted serial, which is the only signal that counts hits the native body actually took. A new admitted hit, a reaction action or a nonzero native combo count reopens the episode from any state. Quiet means combo count zero, damage settled, not in a reaction action, recovery locks clear. Any non-quiet step resets the settle counter (a combo with a gap is one episode). After `settleSteps` quiet steps the episode closes and `advance` returns true once. The first observation after a reset only establishes the serial baseline. An unreadable step neither opens nor closes an episode and does not advance the settle counter.
- `RecoveryExitTrigger`: fires once on the transition out of the reaction/recovery families with locks clear, whatever produced it. The policy only observes; it neither suppresses nor forces recovery.
- `resolvePolicyFire` (EX, guard gauge) returns a player bit set (bit 0 is P1); zero means do not fire. Per-side triggers intersect with the configured target. WhenNeutral accepts the broad level, the fallback level or an accepted reset. An undeclared trigger fires for nobody.
- `resolveHealthPolicyFire`: the same, but WhenNeutral accepts only the fallback level or an accepted reset. Sharing the fallback between all three means lingering bookkeeping fields cannot make restore-all restore only one resource.
- An accepted ResetPosition or ResetRoundStartNeutral satisfies WhenNeutral immediately, because the reposition restores the literal idle fighter image.
- Damage settlement: all three life-record words at zero is the settled fixed point, and it is the same state the refill writes. Refilling between "damage landed" and "damage settled" would race the game's own subtraction.

## Hitbox reading and publishing

Ownership: `TrainingHitboxOverlay.h` decides what a box is (pure). The reader on the game thread walks the actors. `TrainingHitboxPublisher` owns the seqlock. `TrainingHitboxOverlayBridge.h` turns a snapshot into wrapper overlay commands and registers the provider. The wrapper draws. Colours and what the player sees are on [Training mode](Training-Mode.md).

### Classification and geometry

- `boxKindForSource`: Body is Collision, Hurt is Hurt, Secondary is Clash, Attack is classified by record.
- `attackRecordKind`: selector 15 is Capture; 13/14 are Reflect; otherwise Attack when the actor's active latch is set, Inert when clear. Selector values above 15 are not a known dispatch and are reported as ordinary. Only the attack array carries a reaction selector.
- Count sentinels (`hitboxRecordsToDraw`): 0 none, 1..253 literal, 254 none, 255 one record. For the attack source 254 and 255 both mean zero (`hitboxRecordsToDrawFor`).
- The reader samples the actor's contact-flags word for the active latch, not the frame byte that sets it. The frame bit is a set signal; the actor tick latches it and later frames may stay active without repeating it. The flags are read before the boxes so the clash bit can steer the marker.
- `hitboxResolveRect`: four int16 offsets from the actor's world origin. The body/hurt/secondary and attack record arrays differ only in stride, so one function serves both. Right and bottom get +1 because authored edges are inclusive. Facing mirrors horizontally about actorX + 128 and preserves width.
- `hitboxToScreen`: the overlay canvas is 320x240 (`kHitboxVirtualWidth/Height`), not the wrapper's usual 640x480 virtual canvas. The game draws its frame into a 320x240 surface and the wrapper presents that source directly. Declaring 640x480 draws every box at half scale anchored top-left. The transform is a pure translation: scroll subtracts on X and adds on Y, plus the float Y shift the sprite path adds, truncated toward zero like the game does.
- Boxes fully off the visible surface are culled with a 64-pixel margin so they do not use a slot; a box straddling the edge still draws its visible part. Zero-width, zero-height and inverted records are refused (`hitboxRectWellFormed`).

### Snapshot

- `HitboxSnapshotV1` is a flat pointer-free POD of whole 32-bit words: api version 1, struct size, capacity, mode, visible, box count, dropped count, per-slot bit masks (clash, hit, guard, active) read from the actors' contact flags, frame serial, clash marker point, boxes. A box (`HitboxBoxV1`) is 12 bytes: x, y, w, h (int16), kind, owner.
- Capacity is 88 boxes; two overlay commands per box (fill, outline) must fit the wrapper's 192-command frame. The command array is shared with nothing else. An unfilled kind is still budgeted as two commands so accounting never depends on colour. The wrapper silently ignores commands past its cap, so the budget is enforced on this side.
- `hitboxSnapshotAppend` is the single append path: it clamps coordinates to int16, refuses degenerate or invisible rectangles, and counts boxes that were resolved but could not be carried (`droppedBoxes`).
- Owner: 0..3 are fighter table slots. Partner and pool actors are reported against their fighter where knowable, otherwise `kHitboxOwnerPool` (0xFE). `kHitboxOwnerUnknown` is 0xFF.
- The clash mask is set on both actors on the frame a clash resolves, whether or not either box was visible.
- Clash marker point: derived from the snapshot's own clash rectangles (`hitboxNoteClashPoint`, called for every Clash box owned by an actor whose clash bit is set this frame), as a screen-space point after the camera transform. It is not the engine's contact-midpoint global: that global's two in-game consumers disagree about the Y convention, so its coordinate space cannot be proven. A point derived from our rectangles cannot disagree with the boxes it annotates.
- `HitboxDisplayMode`: Off 0, Custom 1, Vanilla 2; invalid values map to Off. `hitboxToggled` switches between Off and the preferred renderer. `hitboxVanillaFlagValue` writes exactly 1 for Vanilla and 0 otherwise; the game enables its own display only when its flag is exactly 1. Static asserts keep Custom and Vanilla mutually exclusive.

### Reader and producers

- Tables are read from the same place the game's display reads them. The actor stride comes from the generated address model, not a literal. A partner slot is live only under the same gate the game applies. In the clone pool a type id of -1 marks a free slot.
- `trainingPublishHitboxSnapshot` has one geometry producer at a time:
  - the render-phase detour on `kTrainingPreBoxRenderFn`, a function with exactly one call site, immediately before the game's own box draw loops and past the tick's early-return spin paths. It publishes after calling the original, so the state read is exactly what the game's own viewer rasterises, once per visible frame;
  - a fallback producer from the outer tick, used only when the detour is not live. It is gated to one read per displayed frame by the native frame counter, because the frame dispatcher is polled many times per frame by the offline limiter.
- The detour must not use the frame-counter gate: it runs before the commit that bumps the counter.
- Once the detour is live it is the only producer (`fromRenderPhase`); a second publisher would overwrite the phase-exact snapshot. When the detour takes over, the fallback's freshness latch is cleared.
- Neither end of the outer tick can substitute for the phase: entry is before actors advance; return is after further advances and the frame commit, which shows the next frame's boxes over the current picture. A one-frame hold does not fix it either: the error is a state difference, not a constant lag.
- Mode handling runs for every caller, so switching the overlay off works from any path. Other callers (the SetHitboxDisplay command, the toggle) only handle mode-off, and publish directly so a mode change shows on the next present. State tracks the display mode and separately the sticky renderer choice, and whether the presenter holds a visible snapshot, so turning off publishes exactly one hidden frame.
- Replay geometry is cached while hidden: the native dispatcher can enter the result screen during the tick before the replay slot sees completion.

### Publisher and bridge

- `TrainingHitboxPublisher` has the same structure as the status and input-display publishers: one game-thread writer, two buffers, per-buffer sequence counters, lock-free 32-bit words. A reader gets a complete old or a complete new snapshot. The writer overwrites the three header words itself. The reader is nonblocking and bounded; false means "keep your previous view". One publisher per process.
- `publishHidden` publishes an empty, not-visible frame. It is distinct from stopping: the overlay keeps its last good view when a read fails, so a producer that stops without clearing leaves the last boxes frozen over a live game.
- Why a seqlock and not a render-thread read of game memory: the provider runs on whichever thread presents. Actor pointer and index fields are updated separately within a tick, so a present landing between them would resolve a frame descriptor from one action with the frame index of another and dereference a bad pointer. Rollback rewrites every actor several times within one displayed frame. So the reader runs where the simulation is quiescent and publishes finished screen-space rectangles. The overlay therefore cannot affect or crash the simulation.
- The wrapper resolves nothing by itself. Registration resolves the wrapper's export by name at runtime from ddraw.dll, like the training UI, netplay HUD and input display providers. Nothing links against the wrapper, and the wrapper's header is not included: the two overlay PODs are redeclared in the bridge and a production ABI test proves them byte-identical.
- Registration state is a function-local static. Registration is retried every 500 ms because ddraw.dll may not be loaded when training arms. The call is idempotent and cheap per frame. It returns true only on the transition that actually registered, so the caller logs it once. A wrapper that predates the export never registers and training is otherwise unaffected.
- Release order: publish a hidden frame, then de-register, then tear down anything the thunk could reach.
- The render-thread thunk touches only the seqlock: no game memory, no session object, no allocation, no logging. The pending buffer is never composed after a failed read.
- Composition (pure): axis line first, then all fills, then all outlines, then the clash marker text last. Fully transparent fills (inert boxes) are skipped, which hands their command slots back. Outline thickness is one virtual pixel; the wrapper multiplies by the present scale and floors at 1.0. The clash text is lifted clear of the boxes and emitted only when the reader could place it.
- Command meta flags (`hitboxOverlayMetaFlags`): bits 8..9 are owner + 1 (1 P1, 2 P2, 0 unowned and never filtered); bits 12..15 are kind + 1 (box kinds 0..6 give 1..7; 8 is the axis line). A wrapper that predates the filter ignores the bits, so both directions degrade to "draw everything".
- Colour words are 0xAARRGGBB. Fill alpha is 63 (25%, the most fill that still lets two stacked boxes be told apart); inert fill alpha is 0.

## Scene visibility hiding

Scene visibility hooks are installed only by the offline training hook installer and gated on offline training lifecycle ownership inside the match scene (never active during netplay, spectating, or replay playback). Each visual emitter still executes normally so timers, animations, and RNG calls stay intact; hidden calls wrap the emitter in a display-list transaction that restores the list head and pool counters afterwards.

When a solid background mode is requested, the stage background emitter discards its descriptors and arms a one-shot fill flag. The display-list executor consumes that flag and fills the match canvas before walking the list, so in-place canvas zoom stretches the solid colour cleanly. If the executor or fill helper fails prologue qualification, background hiding stays unavailable and the stage stays visible. Super cut-in callback queueing is always passed straight through so its palette and RNG callback is never suppressed.

## Diagnostics, traces and logs

All of these are pure observers: nothing reads them back, none can gate or delay a step, and a failed open disables the file only. Command ingress and the status publisher reach them through small accessor functions; the file handles are out of their reach. Session files are opened with wide paths (not through the main log singleton, which owns dll.log) so a non-ASCII user folder does not go through the ANSI code page. They are opened in append mode and flushed per record, because captures end with the user closing the game. What the files look like to a user is on [Training mode](Training-Mode.md).

Order at the end of the post-step observer: the response watch runs before the state log, so a response is reported against the step it resolved on. The state log runs after every decision of the step. The frame trace runs beside it, after hold decrement, state machine and frame load.

| Output | Granularity | Notes |
|---|---|---|
| State-change log (`training_state.log`) | one record per admitted step that changed | Requested by default. Opened on the first observed step, not by the enable command (the command runs only on a change, and the session directory does not exist at static-init time). A `failed` latch bounds retries to one |
| `trigger_journal.log` | one line per trigger decision | Record cap 200000. The controller's ring is drained every step whether or not the file is open. The controller's own drops are reported once |
| `reversal_trace.csv` | one row per admitted step of a reversal window | Row cap 20000, tail of 6 steps after resolution. The cap ends the capture, not the session |
| Frame-playback trace (CSV) | one row per fighter per tick, sampled at the end of the admitted step | Header re-emitted per capture run. Reaching the row cap is a normal end: writing stops, the handle is kept, logged once |
| Response watch | one line per response | Watches one response from the step it starts until the dummy's action changes |
| Guard trace | one line per step per attacking actor | `now` (what the displayed frame demands), `ahead` (what the next will), `chose` (the mask the guard gets) |

State log fields:

- Gate terms: the basic-action-open bit and the reaction lock.
- Guard clause: `dir` is the logical direction word the dummy holds after composition, which is different from the guard decision. Flags after it name the ways AutoRecord degrades: no record evidence, an unguardable defender nibble, records whose legal postures do not intersect, a capture record steering the posture. `yield` marks a guard chosen correctly but not pressed because a response owned the direction lane; it is logged on every such step. `turned=` marks a read-time re-point.
- The composer publishes the guard actually chosen, the composed direction word and which axes the dummy owns, so the log reports the outcome rather than the requested mode.

Reversal trace columns: the action machine fields, the played frame's duration and link, posture and effective permission, the terminal-opening bit, the direction ring walked back from its head with dwell counts, the four per-button hold counters, the emitted logical mask (the dummy's physical mask, not the E2E mailbox field), the predicted start step, the recovery lock and branch mask, world Y and floor. It samples once per step beside the recovery emission. Closing the trace only on resolved responses would let a blockstring fill the cap, so a cancelled prebuffer runs the tail out too.

Frame-playback trace: cursor 65534 is the authored terminal sentinel, not a frame index. A fighter whose object is unreadable is skipped, leaving a gap in the tick column. A null or unreadable frame record is written as a zero row with the pointer shown. Guard columns are per step and repeated on both rows; `guardSrc` is 0 none, 1 the displayed frame, 2 lookahead. The trace exists to reconcile the authored frame list against what actually plays back.

Response watch:

- It watches one response at a time. The trigger controller starts exactly one per admitted step and discards siblings. A second arm means the first was superseded, and that is logged.
- Timeout is 30 steps. A frame-1 reversal needs two or three steps because a tap is parsed on release; a generated motion needs one step per authored step plus the release hold.
- The response has appeared when the action changes away from the action the response started in. For a generated move with an expected action (from the catalog; unknown for a recording or an unresolved row), the free-movement ids are stepped over, because the motion's opening direction produces a crouch or walk-back first. A response that does nothing resolves through the timeout as NO ACTION.
- On a no-show the line names the two native terms the command evaluator gates on, so "nothing came out" is separable from "the trigger never fired". It records yielded-guard steps as a difference of the yield counter.
- A new generation, a replaced actor or an unreadable frame ends the watch.

Other probes:

- `TrainingReversalParseProbe`: for 3 ticks after a released reversal it samples the request fields and the dispatched action to tell "accepted, handler took another tick", "parser matched another command" and "refused or parse never ran" apart.
- The release log line carries the forced-reaction queue, the lock and the permission. A queued reaction at press time means the attack already connected and no command could have beaten it.
- A stun-walk log line is written per change of guard class and its durations, not per step.
- dll.log carries the one-shot seam lines, the qualification line, the seed log, the avoided-roll and native-roll lines (`[training-guard]`) and the repaint counters.

## Savestate and rollback interaction

- Training never runs during rollback or spectator replay; `TrainingInput` has no entry point there and training input is never replay-recorded. See [Rollback and pacing](Rollback-and-Pacing.md).
- Anything that lives inside a savestate region (combo pools, life records) is read live on every publish and never cached, because a cached copy would survive a load.
- Training never draws from the game's RNG. The critical bridge only substitutes the value the scaler sees after the native draw was made.
- Nothing device-dependent runs inside the step: ExtraFunctionEnable stays 0 so the game makes no joystick poll.
- The held-frame repaint avoids every route that touches saved or hashed state.
- Timeline state (controllers, latches, licences, playback, the per-hit description) is discarded on load, scratch restore and generation change. Settings and session counters survive a load.
- The despawn walks use the same pool counts the rollback snapshot uses.

## Tests

The tests are in `src/training/tests/`: `test_training_core.cpp`, `test_training_combat_tools.cpp`, `test_training_contact_policies.cpp`, `test_training_action_catalog.cpp`, `test_training_hitbox_overlay.cpp`, `test_training_main.cpp`. See [Testing](Testing.md) for how to run them.

- Pure tests link the Win32-free `qoh99_training` archive and need no game.
- Production source-text checks: several tests read the production source files as text. They assert that the pure modules contain no memory accessors or hooks, that action fields appear on the read side only in `trainingSampleRecoveryObservation`, and that the three recovery-evaluator functions are never hook targets. Some search for identifiers (`trainingExactIdleAction` is kept under that name for this reason).
- Slice anchors: source-shape tests cut a slice of `TrainingGameIntegration.inl` starting at a function's signature. A function signature must therefore stay above nothing but its own definition: a forward declaration of an existing function puts the signature earlier in the file, and the slice silently becomes the rest of the file, which voids the test without failing it. Do not move or forward-declare anchored functions.
- Some source lines are pinned verbatim by these text checks. Run the tests after rewording or deleting any line in the training sources. The files with pinned lines are `TrainingGameIntegration.inl`, `TrainingRecovery.h`, `TrainingRecovery.cpp`, `NativeRecoveryQualification.cpp`, `TrainingHold.h` and `TrainingPositions.cpp`.
- Mixed-pair tests: building the tree never exercises a mixed wrapper/DLL pair, because both sides compile from one header. The tests keep hand-written frozen copies of the old 568 / 696 / 812 layouts to model shipped wrappers.
- The life-set test asserts every prefix of the write sequence.
- Exhaustive sweeps: no combination of guard mode, stance, tech, facing and posture class may produce a button bit, an unowned direction or half an axis; every emission round-trips through the fight wire codec; the coalescing classification covers every command kind.
- Native-matcher model: the recovery tests include an independent transcription of the native direction ring, the pattern matcher (modes 0, 1, 2) and the manual recovery evaluator. The model never consults the controller. When they disagree the native implementation is re-checked and whichever is wrong is corrected; assertions are not loosened. Fields the evaluator reads but the observation does not sample are assumed zero, which makes the buffered-jump family inert; the airdash arm is modelled as not firing.
- A block of key-binding tests in `test_training_core.cpp` is compiled out (`#if 0`). Key bindings come from the shared mode controls, which have their own tests.
- Live lanes: no live lane can cover an interactive screen; the E2E mailbox above is the only automation path into training commands.

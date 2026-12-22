# Game runtime

This page describes what the injected `qoh99_netplay.dll` does on the game thread: how it takes over the game's per-frame dispatch, how it feeds input, how it saves, advances and rolls back, how it paces and presents, and how it ends a session. Almost all of it lives in one file, [GameHooks.cpp](../src/GameHooks.cpp), with the public surface in [GameHooks.h](../src/GameHooks.h).

Related pages:

- [Hooks and patches](Hooks-and-Patches.md): which native functions are hooked and how the hook set is installed.
- [Rollback and pacing](Rollback-and-Pacing.md): the pure policy (session, schedule plan, balance policy) this driver executes.
- [Spectator playback](Spectator-Playback.md): the viewer driver. [Spectating](Spectating.md) holds the policy.
- [In-game HUD](In-Game-HUD.md): what the runtime publishes to the overlay.
- [Replay runtime](Replay-Runtime.md), [Input](Input.md), [Audio](Audio.md), [Rematch](Rematch.md), [IPC](IPC.md), [Testing](Testing.md).

This page names native functions only where a rule depends on them.

## Run modes

`installHooks(mode)` installs the hook set for one run mode. The mode is fixed for the process.

| Mode | What the runtime does |
| --- | --- |
| Off | No hook is installed. The DLL is inert. |
| Observe | Hooks installed, state logging only. This is the offline mode (VS Player, VS CPU, Free Play, Training). |
| SelfTest | Re-simulates each frame to prove the savestate region set is complete and deterministic. |
| Netplay | Peer-local input delay plus prediction and rollback. |
| Spectator | Receive-only playback of confirmed input. |
| Replay | Deterministic `.q99r` file playback. |

Replay is not a variant of Observe. It starts no netplay core and no spectator session, adopts no socket, starts no keyboard or controller worker, polls no native input device, loads no bindings, and takes its canonical actions only from the replay timeline.

Training is an explicit launch role layered on Observe. `armTraining()` is called once for every launch, with false for non-training launches. The role is never inferred from the mode, because ordinary versus and free play also run in Observe.

Configuration calls (`armNetplay`, `armSpectator`, `armReplay`, `armTraining`, the recorder, spectator-service, input, volume and HUD setters) are made before `installHooks`. The managed-input and replay roles in particular must be known before the game's own input initialization runs for the first time.

Removing the hooks at runtime is not supported. The DLL is pinned for the process lifetime so hooks and transport workers cannot be unmapped while another thread executes them.

## Rollback eligibility

Rollback is allowed only where the scene policy from the RE model says so: scene 2 with match sub-state 0. Every other phase (menus, character select, intros, results, loading) is exact lockstep.

The savestate pool has 31 slots: the maximum window of 30 plus one. The negotiated rollback ceiling is statically asserted not to exceed the depth the pool can reproduce.

The motion lanes the game integrates are 16-bit pairs. Code that writes them writes 16-bit values; a 32-bit write clobbers the neighbouring axis.

## The rollback boundary

The transport and the rollback session are socket- and game-independent. The driver in this file owns the one mutable boundary: tagged pre-frame game and FPU states. Non-gameplay phases are exact lockstep. Gameplay predicts at most this peer's local rollback setting and is corrected from the earliest mismatching input.

## Scene dispatchers

The game has one dispatcher per scene, and only the match one runs during a match:

- scene 1: menu
- scene 2: match (address selected by build profile)
- scene 3: VS list and character select

Netplay runs in every scene. Hooking only the match dispatcher leaves character select without input injection, so both instances drive P1 from their own keyboard.

The common entry does this on every dispatcher call:

- Always-on lifecycle tracing. It gates itself on the native tick counter because the dispatcher is polled far more often than the game ticks.
- A `[flow]` heartbeat about every 10 s of wall clock and around scene changes. It is time-gated: the dispatch counter ticks hundreds of thousands of times per second in the unlimited outer loop.
- Offline per-frame input work (native-table separation, managed bootstrap, per-player evaluation) in Observe mode. Replay owns no physical capture and no offline direct boot.
- In Replay, the native-HUD toggles are serviced but the training machine is not. Character select during playback still draws the native HUD, so the scene 3 detour services the toggles too.
- The offline F1 return. The arm and the take are one dispatcher entry with no native tick between them, so the re-check at the take is redundant. The refusals that matter (rematch theater, versus-human only) are at the arm. The flag is one-shot and is cleared whether or not the scene still qualifies.
- Offline CPU yield. The game's native offline limiter is a polling gate inside the match tick, and its outer loop calls the dispatcher again at once when the gate says "not yet", using a whole core. The detour relinquishes the core only after a proven no-progress gameplay poll. Setup, transitions, menus, replay, spectator and netplay are unchanged.

The deterministic boot ticks in the scene 1 and scene 3 detours for every non-deterministic mode. The offline input tick stays Observe-only there. SelfTest never gets the scene 1 and 3 detours; its unattended boot keeps ticking outside scene 2 through the per-frame ownership token in `DirectBoot.cpp`. Scene 3 is also the scene the unattended rematch loop returns through.

### Returning from a held frame

When the driver holds a frame without entering the native tick, the dispatcher detour returns 1. WinMain treats a dispatcher's return value as a state request. 0 means quit in the menu and character-select dispatchers and "go to character select" in the match dispatcher; -1, -2 and 3 exit the match. 1 falls through to "nothing happened" in all three, which is what a held frame means.

## Startup and the frame-zero rendezvous

- The binding table must exist before the original input trampoline is sampled.
- The frame-zero rendezvous is reliable. Both peers announce immutable triples and the host/P1 triple is applied on both sides. Before entering it, each peer advances neutral local initialization only to the DirectBoot main-menu barrier. The render callback cannot advance the network-driven boot, so both peers hold at the same state.
- The arithmetic (FPU) environment is canonicalized before the frontend barrier is proven and before any network-owned initialization tick.

## Session arming and teardown

- `armNetplay` maps the local player to a control slot: the host drives P1, the client P2.
- Delay and rollback are clamped by the named capability limits, not literals. The rollback ceiling is the engine's real depth (30).
- The arm is the first point at which a tuning value is applied by this runtime. The remote delay and rollback values stay peer advertisements for the HUD and diagnostics and are never applied locally.
- Every arm (netplay, spectator, replay) clears per-session state that must not leak into a second session in the same process: the run-state ledger with its emergency episodes, and the palette "already sent for this epoch" latch. A stale palette latch would silently skip the palette send for the whole match.
- A spectator arm keeps the input trampoline neutral even during deterministic boot. A spectator's keyboard can never select, pause or control play.
- Teardown asks the spectator publisher for its bounded flush and join. It drains every queued confirmed record through the frozen terminal cursor. A failure there is spectator-only and never changes player state.
- Teardown clears any shortened pacing deadline left by the rollback-balance regulator. This is presentation-clock cleanup only.
- Removing hooks at runtime is not supported. The DLL is pinned before it installs process-wide detours or starts transport workers. Teardown cannot be made race-free while game, renderer and UDP threads can still enter trampolines, and waiting from process detach would deadlock under the loader lock.

### Other arming rules

- The accepted future-input horizon is derived: the peer cannot be further ahead than its own delay plus the local rollback window, plus a small reorder allowance.
- Arming a session clears the per-epoch "palette already sent" latch. A second session in the same process would otherwise skip the palette send.
- The disabled pre-GO hotkey samples stay latched across GO. A reset there would turn a key held through startup into a fresh edge on the first gameplay tick. Arm and disarm own the reset.

## Netplay driver turn: order of work

One driver turn (one entry of a scene dispatcher detour in Netplay mode) does its work in a fixed order. The order is what keeps holds from deadlocking the pair.

1. Pump the transport and drain remote inputs. Every repeated outer call does this, so a held turn still confirms frames, exchanges hashes and publishes spectator records.
2. Service the test-only cooperative frame barrier (see below).
3. Service a delay change. While the capture horizon is changing, no physical input is captured and no simulation frame is committed. The transport stays live, so the speculative suffix collapses to a confirmed boundary while confirmed hashes and spectator records keep flowing.
4. Run the session-event driver (`netPumpSessionEvents`). It runs after transport ingress so remote fills keep arriving, and before capture so a frozen event can never assign input at or beyond its boundary. Holding here keeps confirmed and spectator publication alive, exactly like a delay drain.
5. If a committed return to character select is due, return 0 from the dispatcher. This branch is reachable only from scene 2, where the game's outer scene owner reads 0 as the ordinary match to character-select transition and keeps the connected set alive.
6. Refresh the rollback layout if a character or frame-data lifetime boundary was crossed. This must happen before asking `RollbackSession` for an action, because `nextAction()` can request an immediate restore. Every normal gameplay re-entry refreshes the layout on the canonical transition, even when the allocator reused the same address.
7. Capture local input for the frontier frame.
8. Ask `nextAction()` and act on it: Rollback, Stall or Advance.
9. On Advance, plan the cadence opportunity and run its batch.

### Local capture

One physical sample is taken per visible source frame. Repeated calls while stalled keep that sample. Replay never touches a device. The managed pipeline reads only the worker snapshots: no device API, no waits and no allocation on this path. See [Input](Input.md). Bare or diagnostic launches without a managed configuration fall back to the legacy native poll, isolated with SEH.

The rearm gate releases only on pre-SOCD physical neutrality. While it waits for neutral, a physically held but SOCD-neutralized sample is made visibly non-neutral, so held Left+Right cannot release it. Once armed, the sample passes through unchanged.

### Input-production starvation metric

The starvation metric answers "is the peer being starved of our input". The peer consumes the highest local input frame that exists, so the metric is fed `localInputProducedThrough()`, not `frontier + delay`. The frontier-derived value measures frontier stagnation, which the stalled-input producer deliberately does not move, and would make the producer invisible to the number that justifies it.

### Rollback, stall and the pace regulator

`nextAction()` owns the exact stall transition. The run-state classifier observes again at effectively the same timestamp so a begin, reason change or end is attributed immediately without double-counting wall time.

The rollback-balance regulator (`netRegulatePaceSlew`) runs on every turn, including stalled ones. It sits above the Rollback and Stall early returns. If it sat below them, the mechanism that sheds a lead would be switched off by the condition it exists to end: once the ahead peer reaches the ceiling every turn is a Stall.

A correction is canonical work but not a new-forward frame. It is classified separately from scheduler stalls and from runnable forward cadence. If an exact boundary cannot commit, the same label stays latched across repeated outer turns.

The depth of the first correction after an emergency episode is recorded as that episode's recovery cost. Later ordinary mispredictions are not counted.

A correction that did not commit a boundary is a hold, not progress. It yields like the Stall path, so a repeated non-committing correction cannot re-enter at the unlimited outer-loop rate.

A prediction-limit stall is a recoverable network wait. The frames the deadline later rebases away become hidden catch-up debt. Every other stall reason is untyped and its rebase is discarded. A prediction-limit stall is also the hard trigger that opens an emergency episode: the session is at the ceiling with no actual remote input for the frame it was about to run.

While stalled or held, the driver keeps producing one local input record per cadence opportunity. If it stopped, the peer would starve in turn and the pair would settle below full speed with neither able to leave.

### Progress deadline

The driver measures consecutive wall time with no canonical progress at all. Any advance resets it. It warns at 8 s and ends the session at 20 s. This is the detector for a peer that is alive on the wire but not simulating (a hung thread, a debugger break, a long load). It does not shorten an ordinary stall: the keepalive alone cannot catch this case because a wedged game still answers it.

## Input injection

The game reads both player slots through one logical-read function, in menus, character select and matches alike. The runtime wraps that function (`hkInputRead`) and answers it. The function is called several times per frame, so every answer is a pure function of the current frame: repeated reads inside one tick get the same value.

The wrap checks its sources in a fixed order:

1. Netplay. Both slots are served from the frame's resolved masks, in every scene, so both simulations see identical streams. The local player's mask is the device input delayed by the local delay; the other is the peer's input from the link.
2. Replay. The stored compact mask for the canonical tick is expanded and installed for the whole tick. This branch sits before every physical, training and offline path, because a replay must never reach a device, a binding profile, a focus gate or the game's own read. Four lanes are answered.
3. Training. The qualified simulation-iteration boundary publishes one composed logical pair per native iteration; repeated reads return that pair. In character select the same cache blocks stock input until the managed frontend gate is armed. The wrap is a cache-only consumer: no command, macro, device or training clock advances from a repeated read.
4. Unattended harness frontend. The press driver's character-select confirm edges (see Test drivers). It sits after netplay, replay and training, which must never see a synthetic press, and before the offline branch: probe launches are Observe-mode with the offline pipeline armed, and an idle local device answering first would shadow every scheduled edge and time the boot out. It is active only in scene 3.
5. Offline managed players. The mask precomputed for this dispatch. Unconfigured slots fall through to the game's native read.
6. Self-test override and match drive (see Self-test mode).
7. The original function.

Outside gameplay, and whenever every override is inactive, the wrap returns the original, so unmanaged menus, character select and the intro are untouched.

### Input words

Logical masks use the game's expanded form: buttons in bits 0 to 3, directions in bits 16 to 19. The wire, IPC, spectator stream and `.q99r` files use the compact 16-bit form (buttons 0 to 3, directions 8 to 11). All conversion goes through the one shared codec in [InputActions.h](../src/input/InputActions.h). Local construction canonicalizes known actions; every wire, IPC and spectator boundary rejects unknown bits. Injecting a compact value directly aliases the buttons by coincidence and drops every direction.

The words handed to the game after deterministic frontend policy (carry gate, rematch masking, palette confirm) are kept per frame. Those, not the transport words before policy, are what replay and spectator playback must execute to reproduce the frame.

### Raw keyboard state

Player actions are injected through the logical-read wrap. The raw keyboard poll is process-local and can differ between peers, so simulation-owned ticks see a canonical neutral poll. Physical input is sampled once outside that bracket, and replay never polls a device. In self-test the poll result is recorded on the truth tick and re-fed on the replay tick.

### Custom-palette confirm at character select

At the colour stage the game has one confirm button: the palette handler masks the ring entry so that A confirms, B backs out and D does nothing. The wrapper's palette layer uses D to mean "confirm this colour with the custom palette". Something has to supply the confirm bit, and A plus D masks to a confirm. The logical-read wrap is the only place that can add it: the wrapper ticks at present, after the frame's selector logic has read the input ring, so anything it writes is a frame stale.

Rules:

- The translation applies only when D is down and A is not, the selector for that slot is live and that player is on the colour stage. These are the consumer's own two preconditions and nothing else. The scene-3 sub-state is not tested: it reads the expected value on the first visit and a different one on the return from a match.
- It does not apply at the character pick, where the game gives A plus D its own meaning (the alternate form).
- Training drives both selectors from player 1's lane (one human picks P1 and then P2). For training only, and only from lane 0, the gate also accepts the second selector being on the colour stage. In a real two-player match each side owns its lane; minting a confirm into a finished selector's ring there would feed the launch gate, which ORs every player's ring, and start the match while the other player is still choosing.
- It is deterministic for netplay: a pure function of the frame's resolved mask and of native words both peers hold identically during exact-input character select. It is idempotent, so a recorded stream that already carries the pair replays unchanged.
- A refusal is logged once per press per player as `[palette]`, naming the gate that refused.

## Managed input in the game runtime

The input pipeline is described in [Input](Input.md). The hook layer adds these rules.

### When input is managed

- Replay mode is always managed and carries no input payload. Every native DirectInput, WinMM and joystick path is neutralized and the canonical actions come from the stored timeline. This is checked first, because the run mode is committed only at the end of hook installation while the replay role is armed before the first native input-init call.
- Otherwise input is managed only with a validated input payload and a deterministic network mode. The mode test matters: offline launches also carry the compiled profile, but offline must keep running the native input path. Without the test the suppression detours would neutralize the game's own keyboard and joystick offline.
- An offline-managed-launch flag is set before any hook install opt-in runs, because the run mode itself is not yet assigned at that point. Observe is the user-facing offline mode. SelfTest keeps its own deterministic override.

### Input bundle and focus

- One physical snapshot bundle is taken per outer presentation/network iteration and shared by fighter capture and the session-control plane.
- The forward physical capture is one bounded bundle read, one evaluator advance and one canonical logical mask. It makes no device call, wait, allocation or filesystem access.
- Telemetry invariant: unique captures equal binding evaluations, and replay physical polls stay zero.
- Window focus is seeded once at bootstrap and then follows `WM_ACTIVATEAPP` through the window subclass. Both can be wrong on a joining peer: the seed can be sampled before the game window takes the foreground, and an activation edge that arrived before the subclass was installed is lost. Either would latch focus off for the session and the game-window-only focus policy would zero every source mask. The runtime therefore re-verifies focus against the OS and publishes it when it changed. Offline does not install the subclass and publishes focus every frame.
- The window callback path is bounded: one store, no device or foreground query, no allocation, no logging.
- Offline has no outer iteration clock. The iteration counter is advanced by a netplay-only pump, so offline the cached bundle and the online mode-control evaluation return their first value forever. The only evaluation that sees fresh input offline is the training block's in the offline frame tick.

### Session-event capture freeze

While a session event is in flight, or the session is paused, physical fighter capture is frozen. Nothing may be assigned at or beyond the boundary, and drain frames before the boundary consume only assigned or filled inputs. The ladder itself is covered in [Input](Input.md) and [Rollback and pacing](Rollback-and-Pacing.md).

After the ladder commits a return to character select at its shared boundary, the netplay driver publishes every confirmed frame through that boundary, retires the replay and spectator tails, and returns zero from the match dispatcher exactly once.

### Controller backend selection

A compiled profile constrains the backend twice.

- Semantic tokens (gamepad button or axis) are SDL identities. Only SDL can answer them.
- Raw tokens are positions, and SDL and DirectInput do not count alike on pads SDL has its own driver for. The profile states the index space it was captured in and the runtime reproduces it. A profile that names DirectInput's raw space never initializes or routes through SDL. A raw SDL profile is opened positionally with no mapping applied. A profile written before the space was recorded follows the rule of that era: SDL when SDL is up, DirectInput otherwise.
- When the recorded space cannot be reproduced, the controller is left unavailable and the keyboard keeps working. The runtime does not guess.
- Reading raw probes through DirectInput is a choice of reading backend, not of identity space. Matching the same physical device across the two enumeration dialects is the device matcher's job (its vendor/product tier).
- The backend that ends up driving the pad is logged.

### Managed bootstrap

In managed roles the native input init is replaced. In order:

1. Preserve the native side effect: store the game window handle.
2. Verify the expected pre-init state. An unexpected nonzero pointer is a launch error; it is never overwritten.
3. Commit the neutral native input state (DirectInput-active flag, WinMM record array and flags, startup-present flags, joystick states).
4. Start the managed lifecycle for the compiled profile. A spectator starts no physical workers. A keyboard-only player starts only the keyboard worker. Replay starts nothing: no evaluator, worker, SDL subsystem or window subclass.
5. Start the controller runtime only when the profile references probes. SDL subsystem init is a main-thread operation and this hook runs on the game's main thread; the injected init worker only preloads and validates the SDL library. Cold HIDAPI enumeration can take from about 1.3 s to more than 5 s, so that cost is paid here with a longer finite budget and the measured time is logged. A missing or failed SDL backend degrades to DirectInput8.
6. Wait, bounded, for the controller worker to attach, not merely for its thread to start. A worker still in a no-candidate, ambiguous or open-failed state is not reported ready. A controller that cannot attach never fails the launch, but it is logged.
7. Subclass the game window for focus publication and seed focus once, outside any simulation or replay scope.
8. Signal input-runtime readiness, or a typed failure, before returning native success into the rest of the game's startup.

Offline, the native init runs in full, because unconfigured players are served by it. The managed controller runtime is started on top in the scene tick, staged one step per frame: each stage runs at most one slow operation (SDL subsystem init, one worker start), so startup takes a few slightly long frames instead of one visible freeze.

### Offline players

- Offline managed input serves every configured player, keyboard and controller, through the same logical-read override netplay uses. Players 2 to 4 come from the extra IPC slots. Unconfigured players stay native.
- The game's own four-player binding table is still rewritten for key separation: a configured player's slot loses all stock keyboard keys, and a key bound to a configured player is unassigned from any unconfigured player's stock descriptor, so one key never drives two fighters. The stock descriptors of all four players are captured once and restored before the game writes its config file, so the on-disk configuration is not changed. If the table is not resolvable yet the write is retried on a later frame.
- One offline frame tick runs from every scene dispatcher: apply the table separation, drive the staged bootstrap, publish focus, evaluate every configured player's mask.

### Developer keys (F2 to F9, F12, Delete)

- The game's native scanner latches F2 to F9 regardless of the profile's extra-function flag. Owned deterministic and training modes clear the whole developer edge surface, including F12 and Delete, after the scanner and before native dispatch. F12 and Delete are cleared by removing only their freeze and abort bits; gameplay input bits are preserved.
- The launcher allowlists VS Player, VS CPU and Free Play. In those modes the game keeps ownership of its extra functions: after the game's normal physical poll, F2 to F9, F12 and Delete are copied from the managed keyboard snapshot into the native key-state layout. The game then builds its own press edges and applies the user's extra-function setting to F2 to F9. F12 and Delete keep vanilla behaviour. DirectInput uses DIK indexes; the game's `GetKeyboardState` fallback stores virtual-key indexes through its own table, and the bridge follows whichever layout is active.
- The game reads these keys only inside the match loop, never in menus or character select. The offline tick logs the armed state once and each F7 flip.

### Overlay menu navigation

While the overlay menu is open, both players' logical masks (the same masks the read wrap serves the game) drive the menu cursor. The wrapper suppresses game input for that time, so the presses are not also reaching the match. Opening the menu from a pad is a separate action from the keyboard toggle, unbound by default, so it cannot double-fire against the wrapper's own hotkey. The runtime publishes the confirm and back button names for the footer legend, only when the text changes. The forwarder is reset when the menu closes so a button still held is not remembered as down.

### Input diagnostics

- A source stall is logged once when it starts being carried and once when it ends, with its length in frames, keyed by player and source.
- The online local-capture diagnostic logs only when the state tuple (attachment, health, focus) changes, never on mask changes, and makes no device call.
- Offline, `[input-offline]` reports P1's controller match, snapshot health and evaluated mask, only on change and bounded in count.

## One canonical frame advance

One helper runs fences, pre-state capture, the owned tick, post-state verification, commit and confirmed publish for one canonical frame. It returns false when the dispatcher must return the hold value immediately (a fence hold or a fail-closed error). With `hidden` it runs as a hidden new-forward tick.

Fences, in order:

- Non-gameplay phases (menus, character select, intros, results, loading) never predict.
- A rematch's scene-2 / matchSub -1 tick is the lifetime boundary between fighter worlds. The rollback/layout epoch rotates there, before the native setup tick and before replay capture, so setup and frame zero belong to one epoch.
- The round-result machine stays in scene 2 / matchSub 0 but its later ticks cross character and frame-data lifetimes. From the first nonzero result state through round counter 5, the native tick runs only with the complete actual remote prefix.
- Wrapper proof: a player reaches gameplay after completed-frame blits that must have queried the disposition export and called the presentation-slot callback. A fast launch can reach gameplay before the first blit, so the driver holds briefly for the proof. Only a wrapper that never calls is stale.
- The layout rendezvous. Cadence accounting starts after it, so the barrier's wait does not look like slow simulation.

After all gates pass, any previous hold episode is ended there, not at driver entry; ending it at entry would log End/Begin every millisecond during a sustained wait.

- Test lifecycle preparation runs before the rollback pre-state hash. It is keyed only by canonical frame and round and is repeated after a restore.
- Hidden new-forward ticks do not count as visible ticks, do not enter the visible interval chain, and do not count a native FPS miss. They are reported as hidden-forward native ticks and catch-up batches.
- An escaped speculative exit detected after the tick fails closed. It is never retried.
- At a visible boundary the committed audio intent of this frame and of any batched hidden frames is flushed physically, and confirmed BGM commands are drained. Hidden ticks accumulate and flush with the next visible sibling.
- Audio fail-closed silences output but does not end the session. It is announced once.

## The owned tick

`netRunOwnedTick` runs one native tick for a known canonical frame. All roles use it.

- DirectBoot is simulation state. In network modes it advances here, once per canonical timeline frame, never from the render callback. Inputs are held neutral until the deterministic walk reaches character select.
- The rematch prompt is stepped here on the injected canonical inputs (see [Rematch](Rematch.md)), then the winner-screen carry gate.
- Audio disposition: one funnel maps replay, presentation and role onto the audio journal pipeline (see [Audio](Audio.md)). Intent is journaled only for rollback-capable gameplay ticks. Lifecycle ticks (menus, character select, the scene-2 loader burst, round-result windows that cross asset lifetimes) are exact-input and never replayed, so their audio runs natively exactly once. This choice is coupled to the exact-input predicate: the KO outro predicts, so its audio goes through the journal. If the predicate changes, the audio choice must follow it, or a rolled-back KO replays its voice and hit sounds.
- Presentation slot fallback: normally the slot is consumed inside the completed-frame commit, directly before present. Some legal lifecycle ticks return without that blit. Those are paced after the tick so simulation cannot run unbounded through a non-rendering state. The tick serial makes the fallback a no-op after a real commit.
- The audio journal transaction closes with the tick. Commit only publishes intent. Nothing physical happens until the visible-boundary flush or the correction commit.

### Presentation-gate check on hidden ticks

Each hidden tick is expected to see at least one disposition query from the wrapper. A hidden tick with zero queries terminates the session (stale or missing wrapper) only while the gate has never been proven. Once the wrapper has queried the disposition at all (boot ticks query it dozens of times), a zero-query hidden tick is accepted: it drew nothing, so nothing could have leaked to the screen. Menu and boot ticks legally produce no blit. Without this distinction a viewer whose first hidden tick lands on a non-drawing menu frame is terminated although its wrapper works.

### Live-test checkpoint diagnostics

The exact-opt-in checkpoint log prints the gameplay proof, FPU contract and virtual-audio proof already stored in the frame metadata. It does not re-hash the snapshot or rewrite checkpoint files per sample: that causes 90-140 ms presentation hitches every 30 confirmed frames. A confirmed mismatch still takes the expensive per-region dump path.

## Canonical frame preparation

Some state is normalized at a fixed point before each native tick. Truth ticks, correction replays, spectator playback and file playback all run the same preparation for the same canonical frame, before the pre-state hash is captured, so every simulation writes identical bytes at identical frames.

- AI-VM normalization. A human-versus-human game never re-initializes the game's AI script VM, so at a game boundary its globals still hold the previous game's script bank while the next game registers fresh allocations, and live validation refuses that stale selection. The VM region is hashed, so where it is written matters more than what is written. Rollback layout init is not frame-synchronized between peers (they can reach fighter allocation on different render iterations), so it is not done there. It is done here, on non-gameplay ticks only. A selection that goes invalid during gameplay still fails closed through live validation.
- Game-start transients. Character select feeds the same native command rings combat later consumes, and their history depends on how long the frontend stayed open, which a one-game replay does not carry. At the fresh fighter-world boundary the runtime keeps object identity and unknown header and tail bytes and resets every statically proven mutable ring, head and scratch field before frame zero. The per-player COM queues are also reset: the recorded topology is human 1v1 and the game leaves those queues populated by frontend activity.
- Test lifecycle mutations (see Test drivers).

Preparation is part of the boundary between ticks. The next frame's preparation is idempotent and is reflected in the current frame's post-state proof, so the recorded post-state of frame N equals the pre-state of frame N+1. Applying it again before the next pre-state capture is a no-op.

## Rollback correction

- The session rejects a rollback request only on an invariant violation (depth beyond the window, frontier drift, replay already active). The driver fails closed on rejection. Otherwise the session returns the same rollback action forever and the dispatcher spins with the simulation frozen.
- An audio correction transaction opens over the replaced range [R, F). Replay ticks stage replacement journals with no native audio. Pending unconfirmed BGM occurrences in the range are withdrawn for re-capture. A scope guard aborts the staging on every exit without an explicit commit. The commit runs the reconcile plan physically once; if the reconciler cannot bound the plan, audio has failed closed and the session fails closed too, because the corrected emission records are unknown.
- Canonical frame preparation (test lifecycle mutations, AI-VM normalization) is applied before the snapshot and hash capture on each replayed frame, so a correction and the spectator archive name the same pre-state.
- The whole transaction is hidden. Replayed ticks reconstruct history the dispatcher already consumed. The next normal tick consumes its slot and presents the corrected state.
- Reaching an unverified lifetime exit during replay means the pre-tick policy missed a native transition. Memory restore cannot undo native frees, so it is not retried; the session fails closed.
- A late actual input can make a corrected tick take the native gameplay exit where the predicted branch stayed in gameplay. With the complete actual remote prefix this boundary is canonical: it is committed once, the speculative suffix is discarded, and the tick's native return value goes to the outer scene loop.

## Rollback layout: pointer-owned regions

The savestate set is the region catalog plus regions the runtime registers by pointer at match start. See [Rollback-and-Pacing](Rollback-and-Pacing.md) for the manager.

### Frame-data buffers

Each fighter-family object owns a heap frame-data buffer whose duration and link fields the game rewrites at runtime. It is not static data. If it is not saved, deep rollback (depth 8 and up) reads an edited duration on replay. The buffer is saved by pointer, with size `frameCount << 6`.

- P1 and P2 are required. Registration retries every frame until both are loaded with a plausible frame count and buffer.
- P3, P4 and the four helper or partner slots are optional. They are validated per slot and skipped when the descriptor is empty or implausible. Dual characters load their own helper buffer and the game mutates it during transform moves. Striker paths alias the primary descriptor; saving the same buffer twice is harmless.
- `QOH99_NP_FRAMEDATA=0` disables the registration.

Two more load-once descriptor roots (the shared effect object and the system-actor template) are shallow-copied into actor pools. They have no proven mutable frame-data child, so they stay out of the saved pointer regions, but their exact pointee bytes and allocation lifetime are part of the compatibility fingerprint. The loader allocates six descriptor-owned families per object. Pointer values are allocator-local and excluded; counts, exact lengths and post-decryption bytes form the immutable asset identity for a layout generation. The effect template's sixth family is a real allocation with count 0; its owner is kept for lifetime validation and contributes only its zero shape.

### COM AI script banks

The AI bank table has 20 fixed-size records. Each loaded record owns a script allocation of `scriptLength + 2` bytes (the loader appends two zero sentinels). Script opcodes write gameplay variables back into the allocation, so the whole allocation is a rollback child, not an immutable resource.

- The unload routine leaves the old count behind but clears the path and both owners. A stale count is not a live bank.
- A human-versus-human game loads no bank. All 20 records stay in the loader's empty state and the AI VM stays zero. That is a complete layout. Two players may share one bank.
- The script file is not re-read every frame, because loaded bytes are mutable state. The frozen owner, path and count identity plus readability of the full allocation define the generation.
- Registration waits until the exact owners are stable.

### Lifetime tripwire and rebuild

A loader transition re-allocates all six descriptor families and the script children. Sizes or destinations frozen from the old generation would under-save or overwrite a recycled allocation. A check therefore runs before every eligible save or restore; a change (including a late-loaded slot or a bank that appears mid-session) forces one atomic rebuild.

The rebuild tears down the layout and forces full re-registration and pool re-init on the next frame. The online epoch and the rollback manager's layout generation are incremented, which makes every pre-resize slot unreachable before any tagged load. The self-test path also resets its own frame counter. At this lifecycle boundary the audio runtime drains committed BGM, retires its journal ring and carries valid physical ownership forward ([Audio](Audio.md)).

The rollback manager comes online lazily, once state memory is readable (inside a match). The order is: read environment configuration (it can add candidate regions), register frame-data regions, register AI script regions, then initialize the pool with 31 slots. Offline training uses the same savestate, FPU and layout owner.

### Per-frame restore order

A slot restore puts the FPU state back before anything else in the tick.

## Layout fingerprint rendezvous

Before the first gameplay tick of each layout generation both peers exchange a fingerprint of the canonical post-load gameplay state.

- It is stronger than an asset-version check. It proves both independently loaded processes reached the same canonical post-load state, with allocator-local owners canonicalized by the rollback manager.
- Sound files are not in the digest. A missing or replaced .wav is not a divergence: the game plays the same match without it and no sound length reaches the simulation. The digest domain changed with its membership, so values from the two rules cannot be confused.
- The virtual audio mixer state (the deadlines of sounds currently playing) is not in the digest either. Whether a sound started depends on whether its file was present. The mixer and audio-manifest components are still reported for support; a difference there is information, never a refusal.
- No simulation tick runs while the gate is closed. A canonical digest that changes during the gate means an unowned writer or loader crossed the post-load boundary.
- Cache invalidation follows the process-local snapshot layout. The wire tag follows the synchronized session epoch.
- An ordinary confirmed hash queued just before a new layout tag is drained first. The reserved typed record stays at the queue head for the fingerprint take.
- A future record (the peer's loader crossed the boundary one render iteration earlier) is kept at the queue head. The next local lifetime check advances the epoch and re-enters the barrier without losing the proof.
- The wire carries the digest plus five folded components, so the log and the player-facing message name the part that differs.
- The player-facing text accuses files only when a file difference can cause the category. The failure screen's "compare your folders" advice keys off the word "differ".
- When the mixer component differs, the eleven sound deadlines (by sound id) are printed. Their lengths are canonical constants, so a difference means the two sides started a sound on different frames.

### Layout dump file

On a mismatch, and also on a rendezvous timeout, each side writes a dump of everything the digest is built from, in a stable order, so two players can diff the files line by line. A timeout is the other half of a mismatch: this side announced and saw no agreeing partner.

- It contains no paths, key bindings, player names or addresses. Regions are named, with offsets.
- Small regions print their bytes, bounded by a raw dump limit. A 64-bit hash names the region but not the byte.
- Larger regions print a fixed-count ladder of chunk hashes truncated to 32 bits, so a diff names an offset window and line length does not depend on region size.
- The broad low/mid data regions keep installation-local QOH configuration in rollback snapshots but are hashed through the canonical view. The dump logs raw subrange hashes and the four gameplay fields separately.
- A name resolves to a live base only for fixed regions. Pointer children resolve to 0 and print no bytes.

### Layout mutation test hook

The opt-in test mutation applies only in a 1v1 match. P3/P4 command buffers are not gameplay participants there. The applied VS formation row is 1 for two-fighter rows, 2 for four-fighter rows and 0 when no row is applied; only a team formation disqualifies the hook. The mutation toggles one valid direction bit in the first direction-ring word of the active P2 region: real command history, before the first layout hash, with no tick executed.

## Bootstrap fingerprint and state proofs

### Frontend bootstrap fingerprint

Both peers must agree on a deterministic frontend fingerprint before a match starts.

- It covers exact deterministic frontend state. The pre-ready comparison excludes the three RNG words, because the host replaces them right after that barrier. Archive and frame proofs include their reconciled values.
- OS handles, allocator pointers, rendering scratch and wall clocks are outside it.
- No sound file is in the proof. The audio manifest is not hashed and the mixer deadlines are not hashed, because whether a sound started depends on whether its file exists.
- Two older rules stay computable for recordings that stored a proof under them: one that hashed the seven status sounds, and an older one that also hashed every character voice. Playback verifies against the current rule first and falls back. A live session never uses the older rules. The older domain string is reproduced exactly so an old stored proof can be recomputed byte for byte.
- Character voice files are enumerated only to report a count in the log.

### Fingerprint mismatch explainer

When the fingerprint differs, a diagnostic searches for the single input field whose substitution reconciles the two values, trying small values and single-bit differences. It reports the field and its previous value. It never accepts the mismatch; the refusal stands.

### FPU state in hashes

The full FXSAVE image is restored for local rollback fidelity. Only the x87 control word and the MXCSR control bits (sticky exception flags masked) are hashed. Status words, x87 temporaries and XMM registers are caller scratch and can hold renderer or CRT values.

### Which profile a proof uses

A gameplay segment owns a validated rollback layout and uses the full rollback profile. Outside a segment, including the transition tick before the next layout barrier, proofs use the deterministic frontend profile. Archive publication is observational and never initializes or changes player rollback state.

## Peer sync hashes

- A full canonical pre-state proof is sent every 30 confirmed gameplay frames. No zero or wildcard hash is sent.
- A confirmation can become stable after a layout boundary, when a delayed final input for the previous epoch arrives. That input pair is still archived, but its stale proof is not enqueued behind the new epoch's layout fingerprint: the transport rejects backward local tag ordering.
- A process pause can cross the transport's liveness deadline between the frame-level link check and the reliable publication. The terminal cause is preserved; a rejection is not reported as tag ordering in that case.

## Pacing and the presentation slot

In network modes and replay the runtime is the single pacing owner. Its gate hook answers the game's wall-clock limiter itself, so the game's own pacer paces nothing; without a replacement the simulation runs at thousands of frames per second. The wrapper's limiter is disabled by an explicit handoff, and the wrapper also checks `ownsNetplayPacing()` lazily in case of load order.

- The target is 60.6 fps: one frame is `QPF * 10 / 606` performance-counter ticks, about 16.5 ms.
- The two deadlines (ideal and visible spacing) and their rebase rule are owned by [Game policies](Game-Policies.md#pacing-deadline).
- Both peers run the same binary and pace identically. Under lockstep the slower side would otherwise eat the delay buffer.
- If `timeBeginPeriod` is unavailable (it can be under a compatibility layer), the pacing wait keeps the canonical deadline precise instead of turning every 1 ms wait into a 15.6 ms sleep.

### The slot

Each owned native tick is assigned one pacing slot, identified by a tick serial. The wrapper calls `tryAcquirePresentationSlot` at the canonical completed-frame boundary, immediately before publishing the frame. The call returns true only when this exact call may perform a physical publish. Hidden, duplicate and unowned callbacks return false without consuming another slot. A post-tick fallback uses the same serial when a legal non-rendering tick emitted no frame commit.

After a successful publish the wrapper calls back once; that measures post-render wall cadence and carries the renderer tail into the next slot's minimum-spacing floor. When an acquired frame cannot be published (for example a minimized window) the wrapper reports the reason. That is renderer telemetry only: simulation pacing stays owned and deterministic.

Presentation commits happen inside the owned tick, where the game sees a deterministic frame-derived clock. Pacing telemetry reads the unhooked counter, or a perfectly synthetic 16/17 ms sequence would pass for wall cadence.

### Idle slots

`netPaceIdleSlot` spends one presentation period without granting a native tick. It grants no tick serial and counts no presentation grant. Its legal callers are replay slow motion, the spectator's low-water elasticity and the takeover countdown. It exists because an outer slot has no wall-clock duration by itself: the gate is charged per presented frame, so a skipped slot that only sleeps 1 ms costs nothing and 0.25x plays at 1x. It returns false, and the caller falls back to the cheap hold, when pacing is not owned, the run is headless or the presentation clock faulted.

### Holds and the deadline

Exact-input, buffer, delay-drain and lifecycle rendezvous waits are intentional pauses. Their elapsed time is not replayed as accelerated visible frames, and the previous presentation's spacing floor is not erased, since a short hold would then produce a visible burst. A hold marks the contiguous wait and leaves both deadlines intact; the next commit poll decides whether the elapsed debt is recoverable or a true stall. The hold cause is latched so the resume-time rebase can be converted into recoverable debt (network waits) or discarded (everything else).

The debt ledger is the single repayment authority. Whole frames discarded by a deadline rebase become recoverable debt only for network-wait holds, and are repaid by bounded hidden new-forward catch-up. Visible cadence never compresses to repay them.

Wall time spent inside the slot wait is accounted separately per telemetry window, with the longest single wait. The wait asks for 1 ms at a time; on a starved machine each returns many milliseconds late, and without this number that time is indistinguishable from simulation work.

## Tick dispositions

The wrapper asks the runtime, synchronously during the game's draw pass, how the current tick is to be presented (`queryPresentationDisposition`). The call count is part of the compatibility handshake: it proves that historical ticks reached a current wrapper's presentation gate.

| Disposition | Meaning |
| --- | --- |
| Normal | A visible tick. It consumes the slot. |
| SuppressHistorical | A rollback or catch-up re-simulation. The deterministic simulation and the completed-frame commit still run; presentation-only fills, copies, waits and output are elided by the wrapper. |
| CorrectedFinal | Kept in the wrapper ABI for stale-wrapper diagnostics. Rollback correction never uses it. |
| HiddenNewForward | Internal to the DLL: a new canonical frame simulated as bounded catch-up ahead of the opportunity's visible tick. It advances the frontier and its audio runs like a normal forward tick. It is never exported raw; the wrapper sees SuppressHistorical. |
| VisibleFastForward | Spectator catch-up that is drawn but does not own the cadence slot. |

VisibleFastForward exists so a viewer joining late sees a fast-forward instead of a frozen picture followed by a snap to live. It is not Normal: a Normal tick consumes a slot, which paces the tick and ends the batch, so exactly one frame is drawn per opportunity and playback never catches up. It is hidden for every purpose except the pixels: no slot is consumed, no pacing sample is taken, and audio runs the catch-up path. Unlike HiddenNewForward it is not remapped at the wrapper boundary; it falls through to Normal there, so the frame is rendered. That fallthrough is load-bearing.

### Hidden versus drawn

Two questions are asked about a tick and they have different answers for a visible fast-forward tick.

- "Does this tick put nothing on screen?" True for historical replay ticks and hidden new-forward ticks. False for a visible fast-forward tick. The presentation-gate audit (verified/missing counts) covers only these non-drawing ticks; the harness checks `hidden + hidden_forward == verified + missing`.
- "May this tick own a presentation slot?" (`isHiddenDisposition`). False for all three hidden roles, including visible fast-forward: it is drawn, but it must not consume a slot, or it would pace the tick and end the catch-up batch after one frame.

Hidden roles share the presentation mechanics (no visible slot, native FPS accounting isolated, wrapper suppression). They differ in frontier and audio semantics.

## Pacing ownership queries

- Players start owning ticks at the reliable GO rendezvous. A spectator is armed earlier as an online, receive-only process, but its deterministic clock does not own ticks until the deterministic boot reaches the archived start state and playback begins.
- Before player GO or spectator PLAY the boot ticks stay visible. They are not owned by the deterministic clock and bypass its deadline instead of consuming it.
- `HiddenNewForward` is internal to the DLL. At the wrapper boundary, and in the slot and commit observers, it behaves exactly like `SuppressHistorical`. The wrapper compares against 1 and would draw an unknown value as a visible paced frame.
- The "remote peer depends on this thread" query omits the visible-replay term on purpose; see `GameHooks.h` notes on the two pacing questions.
- In replay, the frame-commit callback happens inside the native dispatcher before the session can validate the tick. It records the owned serial there. `doReplay` acknowledges it only after the post-state and lifecycle proofs pass.
- The presented-frame counter is the only count in the process that means "a pixel changed". Everything else named visible or fps counts canonical ticks.

## Cadence opportunity and the hidden catch-up batch

After `nextAction()` returns Advance, the pure plan in `game/NetplaySchedulePolicy.h` decides how many frames this opportunity runs: zero or more hidden new-forward frames followed by exactly one visible frame. The plan's rules are owned by [Game policies](Game-Policies.md#schedule-policy); this section covers how the driver feeds and executes it. The prediction ceiling cannot be exceeded here because Stall and Rollback were already ruled out.

### Inputs to the plan

- Frame advantage steers only rollback-eligible gameplay. Frontend phases run exact lockstep whose frontier offset legitimately oscillates by the frontend delay, and regulating there fights that contract.
- The peer's reported frontier is one transit old and ages until read. The driver estimates the peer's current frontier as report + (age + rtt/2) at 60.6 Hz. The estimate errs toward "peer is ahead", which disables regulation instead of over-holding.
- While a Prepared session event is draining frames below its boundary B, opportunities are forced to a single frame. Otherwise cadence debt or a trailing-peer estimate could execute B-1 and B in one batch and strand this peer at B+1.
- Predicted hidden headroom is the prediction capacity still unspent: local rollback ceiling minus current depth, minus one. The minus one reserves the visible frame's own prediction slot. A hidden frame may run on predicted remote input when the phase is rollback-safe and no exact lifecycle barrier is crossed.
- Confirmed-lead catch-up (`qgame::planConfirmedCatchup`) is separate. Frames whose remote actual input is already in hand cannot be rolled back, so they need no prediction headroom. They are permitted on the phase alone: rollback-safe gameplay with no exact lifecycle boundary in force. The round-intro guard withdraws this permission together with the headroom. The peer's input delay is passed in so a peer that labels its input ahead is not mistaken for one this side trails.
- If this side is behind with confirmed frames to run but not one hidden tick fits the budget at the measured cost, the batch runs none and the cost evidence is aged. Without the aging, a single slow reading would switch catch-up off for good.

### Holds returned by the plan

A plan hold is reported with the cause the plan actually returned. The exact-input lifecycle wait (KO and round-result window) comes from `netLifecycleTransitionRequiresExactInput()`, which `nextAction()` knows nothing about, so it appears here as `LifecycleBoundary`. A hold never stops local input production.

### Executing the batch

- An advancing opportunity is classified too, so "running but two frames from the ceiling" is visible before it becomes a hold.
- A catch-up batch with no owed debt was triggered only by the frame-advantage estimate. It arms the regulator cooldown like a hold, so estimate noise cannot chain batches. Debt-repayment catch-up stays unthrottled. A batch sized by confirmed input does not arm the cooldown.
- Hidden work is bounded by measured wall time. A predicted catch-up batch gets the fixed slice. A batch sized by confirmed lead (`plan.hiddenBudgetUs != 0`) gets the policy's larger allowance, a share of one frame period. Both are measured per batch.
- A confirmed-lead batch may hide only frames that run on actual remote input. The executor re-checks this per frame against what the session handed out and draws the first predicted frame instead of hiding it.
- The visible frame is not optional. Every bound governs the hidden frames only. When the time budget expires, the batch collapses so the current iteration becomes the visible frame. Visibility is asked of the shared policy function for the executed batch, never re-derived from the planned count.
- Hidden frames repeat the already-sampled local word. Hardware is polled at most once per presentation opportunity, and a repeated held word cannot mint a new edge.
- If the session refuses to advance mid-batch, the loop breaks to the common tail. It must not return from inside the loop: the tail holds the debt credit, the pacing fallback, the rebase harvest and the hold-cause reset. Skipping it lets the driver re-enter at about 1 kHz and run a hidden frame every turn with nothing drawn for the whole KO window.
- A native scene transition ends the batch immediately.
- The cost of each hidden frame feeds the measured work budget that decides how deep a rollback window the machine can honour.

### Batch tail

- A full batch credits its hidden frames against the debt ledger. A partial batch still credits the hidden frames it actually ran (`executed - 1`). Crediting only complete batches lets debt saturate at its cap and pins the batch size.
- The opportunity is then paced so simulation cannot outrun presentation.
- Multi-frame lateness is never repaid by compressing visible cadence. The deadline rebases and reports the whole frames it discarded. They become recoverable simulation debt only when the preceding hold was a network wait. Slews and external stalls stay discarded. In lateness mode the frames of a short hitch are the exception: hidden frames give them back, see [repaying dropped frames](Game-Policies.md#repaying-dropped-frames).
- If the frame refused to advance mid-batch, the opportunity is now fully accounted and the turn holds.

### Dispatcher return value

A zero result from the match dispatcher returns to character select and keeps the connected set open. A zero from the menu or character-select dispatcher is a real process quit: the spectator feed is sealed best-effort, without waiting and without changing the return value. Other graceful stops go through `disarmNetplayState()`.

### Constants and counters

- Peer-frontier reports older than 4 frames are too stale to steer pacing. During gameplay inputs are flushed within about 1 ms, so a stale report means the peer is holding; extrapolating its frontier then overshoots and triggers spurious catch-up.
- The frame-advantage deadband is 3 frames. It absorbs the one-frame noise of the transit- and age-compensated peer estimate.
- At most 3 extra hidden frames run per opportunity. A recovery burst (several queued remote inputs landing at once after a jitter spike) can legitimately want more than one frame back; the measured time budget is the real limiter.
- A cadence opportunity is about 16.5 ms and a native tick costs several milliseconds, so two ticks fill most of it. Hidden catch-up gets a fixed wall-clock slice before yielding to the visible frame, and truncations are counted.
- After a frame-advantage action the regulator pauses for about a second of opportunities. Two peers regulating at the deadband edge would otherwise alternate holds.
- The confirmed-lead catch-up keeps session-cumulative counters (batches sized, hidden frames run, batches the cost bounded, opportunities where none was affordable, deepest confirmed lead) and the running cost of a hidden tick. They are local only: not on the wire, not hashed, not read by the simulation.

### Presentation watchdog

An opportunity that executes at least one canonical frame and presents none is counted. A running simulation that draws nothing is always a defect: the player sees a still image of a match that is still being played. `[presentation-starved]` is logged when canonical frames advance and nothing is drawn.

### Measured budgets

- Work budget. Savestate capture, restore and one headless re-simulated frame are sampled into rings of recent values. Percentiles are computed only when a report is due; the hot path is one counter pair and one store. `[work-budget]` reports them with the number of rollback frames that fit one 16.5 ms interval at p95, which is the honest answer to how deep a window this machine can replay.
- Coverage requirement. The required coverage for a route is defined as the upper-percentile arrival lateness of the sender's input at the receiver, in frames. Prediction depth at the moment a frame wants to run is exactly that lateness, so its percentiles are the coverage the route demanded. `[coverage-measured]` prints it beside the estimate that drives negotiation. A p95 at the rollback ceiling means the window is saturated and the value is clipped: the real requirement is higher.

## Rollback balance

The policy (which samples are usable, and the pace correction they feed) is owned by [Game policies](Game-Policies.md#balance). The driver-side rules:

- The controller compares local prediction depth against the peer's fresh reported prediction depth. The low-depth peer acts: it shortens its wall-clock deadline until the depth split is within one frame, then returns to native cadence.
- The local-input-history lead is not used as the signal. The stalled-input producer queues future inputs into that history, so it measures production lead, not simulation or rollback exposure.
- Both sides regulate on a smoothed depth: the median of the prediction-depth ring that `[coverage-measured]` already reports. The instantaneous depth swings across the whole range inside one second because remote input arrives in bursts, and a controller sampling it engages on a peak and releases on a trough. Median, not mean, so one ceiling-length stall does not drag the signal for seconds. Below a useful sample count the raw sample is used.
- The smoothed value is also the one advertised to the peer. The peer's controller compares its own depth against it, and the two sides must compare the same kind of number.
- The deadband is derived from headroom, not a constant: half of the available headroom (our delay plus the peer's rollback, less transit), with a floor of 1 and a ceiling of 3. A fixed 3 sits at or above the largest lead the system permits across the recommended envelope, so it could never fire.
- One adjustment is made per about 0.5 s. Depth moves a frame at a time; reacting every frame regulates on boundary noise.
- The controller state is session-local and separate from rollback and session state, so the feature can be disabled without changing a canonical decision. `QOH99_NP_DISABLE_ROLLBACK_BALANCE=1` restores the native deadline cadence.
- By default the [input lateness time sync](Game-Policies.md#input-lateness-time-sync) replaces the depth comparison; `QOH99_NP_PACE_MODE=depth` restores it. The sample checks, the warm-up and the kill switch apply to both.

### Sampling

The balance controller runs once per cadence opportunity.

- It observes only unique rollback-gameplay frontiers. Its warmup is local bookkeeping, never a frame gate, and it is kept across round frontend barriers in one session.
- Any untrusted sample releases the deadline at once and clears the learned integral. Native cadence is the fallback for frontend, spectator, warmup, stale or missing reports, invalid depths and lifecycle-only peer states.
- Only action edges are logged, with every controller input on the line.

## Input production while the simulation is stalled

Local input capture is keyed to the simulation frontier, so a stalled simulation would feed the peer nothing and drag it into the same stall. The producer creates one input record per canonical frame period while stalled. See [Rollback-and-Pacing](Rollback-and-Pacing.md) for the lead budget.

- Production is rate-limited to one record per 16.5 ms. The hold sites poll every 1 ms, so an ungated producer would spend the whole lead budget inside one frame.
- It stops while a quiesce report has frozen the local assignment tail and at an exact lifecycle barrier ([NetplayLifecyclePolicy.h](../src/game/NetplayLifecyclePolicy.h)). The rematch decision travels in the canonical input stream and local input is immutable, so pre-filled frames would silently refuse the tap and wedge the match with no desync.
- `QOH99_NP_DISABLE_INPUT_PRODUCER=1` selects the control arm.

The producer prefers a fresh device sample so a button pressed during a stall is not lost. A fresh sample is taken only on the managed path, which reads worker-published snapshots and runs the pure evaluator with no device API and no game state touched. It is refused, and the held word is repeated instead, when:

- input is unmanaged: the fallback is the game's own poll routine, which writes native key-state buffers that native edge detection reads; extra calls perturb game state;
- the pseudo-player test driver is active (it is keyed to the canonical frame);
- the DirectBoot capture gate is waiting for neutral (its state machine is clocked by the capture cadence);
- the sample is not a canonical wire word; the wire would reject it.

Repeating the held word is always legal and cannot mint an edge.

Dependency: the worker snapshot bundle is refreshed once per outer iteration by the hotkey poll near the top of the driver, before either hold site. If that pump moves below the hold sites, the producer silently re-evaluates one cached bundle.

### Starvation metric and lead budget

A starvation span is a run of consecutive cadence opportunities that produced no new local input because the simulation could not advance. `[input-production]` reports total starved opportunities, the current span and the worst span. Each starved opportunity is a frame the peer does not receive and a frame closer to its own prediction cap.

The producer's lead budget is the peer's own capacity: its rollback window plus the delay it applies, plus a small reserve for retransmission and scheduling. Producing past that buys nothing, because the peer is blocked by its own ceiling there. The producer also never outruns local history.

The selected arm (producer on or off) is resolved once from the environment and printed with the result, so a log proves which arm produced it.

## Run state classification and hold episodes

Every point in the driver that decides what an opportunity does reports to one classifier ([NetplayRunState.h](../src/game/NetplayRunState.h)). The classifier is pure; its states and precedence are on [Game policies](Game-Policies.md#run-state). The driver side is bookkeeping and logging. It never decides whether a frame runs.

- The two hold sites sit in a 1 ms retry poll. A transition is recorded at once; an unchanged state is re-sampled at most once per canonical frame period, so the ledger counts opportunities, not polls.
- Only observed time is attributed. Several driver paths return before the classifier (layout refresh, everything before the session is running). A gap longer than 100 ms (about six frames) is a discontinuity: the ledger re-anchors and counts it instead of charging it to the current state.
- There is no external-suspension detector. Focus loss and process suspend reach the scheduler only as a deadline rebase whose debt is discarded. The classifier has a field for it and ranks it above every network state.
- Only emergency edges get a log line each. Running and pressure alternate on a lossy route and would drown the log.
- The local report is advertised to the peer on the same cadence-gated path, so a hold cannot flood the transport.

The emergency line explains the rollback window as one budget: transit (with delay 0, the peer's input for a frame cannot exist locally until about half the round trip has passed; that many frames are always committed), lead (each frame run ahead of the peer spends one more) and headroom (what is left; at zero every frame waits for the exact remote input). The formula takes milliseconds. The lead shown is a stale-corrected diagnostic: the peer's frontier is itself about one transit old, and comparing against it raw counts transit twice. Rollback balancing does not use this estimate; it uses the ordered prediction-depth report.

## Liveness and the driver heartbeat

- The driver heartbeat runs on every live driver turn, including delay drains, pause barriers, prediction-limit waits and loss recovery. It does not need a successful native tick.
- Accepted packets are drained before the local liveness timeout is judged. The network thread and game thread are separate; after a long game-thread gap the liveness timestamp can predate traffic the pump already queued. A peer terminal is still applied first.

## Input delay

Policy is in [Rollback and pacing](Rollback-and-Pacing.md). Runtime facts:

### Frontend delay

- Exact-input frontend and results phases use a delay derived from the route: the sampler's dwell-corrected p95 in microseconds, converted to a one-way frame count at 60.6 Hz, plus one safety frame.
- The latch ramps one frame at a time in both directions: 0.15 s per frame added, 0.30 s per frame shed. Being one frame short costs a brief exact-input wait, never a desync. Being many frames long costs input lag on every menu press.
- The controller holds its starting value until the estimator window has samples. Early samples are taken while both processes boot. The starting value is the delay the same formula gives for the round trip measured before launch, so the first seconds of character select run at full speed on a slow route; without a pre-launch measurement it is the baseline.
- `netUnhookedQpcNow()` returns raw QPC ticks. The ramp intervals are microseconds and are converted through the counter frequency explicitly.
- The ramp state is cleared when a session arms.

### Which delay a frame uses

The capture-delay phase is scene-based: scene 2 with matchSub 0 uses the selected gameplay delay. The frontend delay applies only to the no-rollback results/continue phase (matchSub != 0). Round-end KO outros stay in the gameplay scene and keep the gameplay delay. Keying this on the rollback-gameplay policy (which also goes false at every KO) inflates the capture delay after every round. Rollback safety across the KO is a separate gate (the schedule plan's lifecycle exact-input hold).

### Changing delay in a match

- Input delay is local. Only the local hotkey handler and the local test delay script call the setter. No network message may set it. Session negotiation edits only this side's values, and the commit-time session floor raises this side's own values only: each peer raises its own rollback, and the host also raises its own input delay when the client's rollback ceiling cannot cover the route (`enforcedOwnRollback`, `enforcedOwnDelay`).
- Every already-assigned canonical input stays immutable. Raising the delay fills a neutral bridge; lowering drains existing future slots. No frame number is reused.
- While a frontend phase is active the change only selects the next gameplay value; the input horizon is not drained or rewritten.

### Floors for the live controls

Coverage is directional: coverage us -> peer = our delay + peer rollback; coverage peer -> us = peer delay + our rollback. So the floor under our delay is set by the peer's rollback, and the floor under our rollback by the peer's delay.

- Setup target: the p95 tail plus the route's jitter margin. The caster settings screen aims at it; the runtime uses it for telemetry and as context in refusal messages.
- Live floor: the one-way age at the mean round trip, without tail or jitter margin. Below it a frame cannot arrive in time even on a spike-free link. At or above it the choice is the player's. On a 60 ms route the live floor is 2 where the setup target is 4.
- Both return 0 on an unmeasured route. An unmeasured route creates no floor.

### Live rollback window

Our rollback is the only value that protects us, and it needs no agreement from the peer. Raising our delay helps the peer's coverage instead. Changing the ceiling rewrites nothing: it appears in no assigned frame. Raising is immediate. Lowering is deferred while live speculation is deeper than the request, and retried until the depth drops; it is never forced.

### Hotkey sampling

- The outer presentation/network-pump call is the once-per-iteration site. It advances the iteration counter, so fighter capture and the control plane share one physical snapshot bundle per iteration.
- The rollback-window control is evaluated first. The two controls are independent edges and both may fire in one iteration.
- Sampling happens once per authoritative visible tick. Disabled samples still update the edge latch, so a key held through startup, a frontend transition, focus loss or rollback replay does not create a request.
- Offline versus arms the same action in the training evaluation, which is the one offline feeds. The netplay evaluator is driven by a netplay-only pump.

## Session events

Session events are owned by [Player link](Player-Link.md#session-events); this section covers the driver only. The driver runs once per outer iteration, after transport ingress and before physical capture and the next-action decision. It returns true when simulation must hold this iteration (quiesce freeze, at-boundary wait, paused). While draining toward a prepared boundary it returns false so the normal advance path commits frames below the boundary from assigned inputs.

Steps:

1. Local semantic edges from the iteration's shared snapshot bundle. Ordinary match Pause is absent. Leave match and the match-only F1 return enter the ladder.
2. Routing. The host accepts directly. A client relays a request that the host re-sequences. A relayed request the host never answers expires quietly. A test hook can originate one host F1 at an armed frame through the same path.
3. Inbound peer stages. Latest wins; the ladder is idempotent. A refused quiesce is logged with its reason, throttled. A re-delivered commit for an applied event is acked again.
4. Ladder advance.
5. Steady paused state: simulation holds, everything else stays live.

Rules:

- A CommitAck clears only the event it acknowledges. Acks for a completed event keep arriving on the resend cadence; an unconditional clear wipes the outbound slot while it carries the next event's quiesce, the host waits forever, and the 20 s no-progress timeout ends both sides.
- The boundary B is absolute. Once simulation reaches it, the driver waits only for the confirmed prefix [firstFrame, B) and never schedules source frame B. The one exception is a late mismatching actual input below B: the pump is released so the drain can request its rollback, after which the frontier returns to B.
- While draining, capture stays frozen.
- Terminate: the committed value selects a fixed reason string, so both sides show the same text.
- Return to character select (F1): an open rematch prompt is restored to its doorway state before leaving scene 2, then a one-shot dispatcher return is armed. The replay is closed after confirmed publication, so its tail is exactly B - 1. A recording close failure never keeps the players in the game.
- F1 and spectators: session events are not part of the spectator input stream. The return is published as chained set events (MatchResult, then ReturnedToCharacterSelect) at the committed boundary so every viewer performs the same dispatcher return at the same record. If that is impossible (no sidecar publisher, or the chain refuses) the feed is sealed fail-closed.
- Unpause seeds the neutral-resume window so the first physical capture for source frame B targets B + applied local delay, with no hole and no stale pre-pause action.

## Rematch prompt

The netplay and offline rematch prompts are described on [Rematch](Rematch.md). The netplay prompt runs inside `netRunOwnedTick` on the canonical inputs; the offline prompt runs once per dispatcher entry in the offline tick.

### Winner-screen input carry

A button that confirms a winner-screen prompt and is still held must not read as a new press in character select. A per-slot carry gate filters both slots. Both peers run it locally from the canonical words, so nothing goes on the wire.

The gate is stepped on the raw canonical word, not on what the rematch prompt left. The prompt zeroes both slots while it decides; a gate fed that would see neutral, disarm, and pass the held button to character select. The gate's verdict is ANDed into the prompt's result so the prompt's masking is kept.

### Offline tick order

- The HUD provider is registered lazily at the first offline flip, because offline never runs pacing acquisition.
- The offline scoreboard tally runs before the rematch tick, because the flip rewrites the match substate and the tally reads the winner screen.
- The first input sample after the flip uses an all-ones previous value, so a button still held from advancing the winner screen cannot confirm the new prompt.

## Offline return to character select (F1)

F1 in an offline versus match returns to character select through the same mechanism netplay uses: the match dispatcher returns zero, which the game's outer scene owner reads as the ordinary match to character select transition. Online the zero must be committed through the session-event ladder first. Offline the edge arms it directly and the next dispatcher turn takes it. Eligibility, recording close and the one-shot are the same as online.

Rules:

- Scene 2 only. A zero from the menu or character-select dispatcher makes the game exit the process.
- Not while the offline rematch prompt owns the native post-game state. The prompt parks the scene-next value that the dispatcher return consumes and holds the originals for restore. Returning zero there would leave the flip live. Online this cannot happen because F1 and the rematch decision share one ladder; offline this check is the serializer.
- Versus human only, using the rematch theater's own predicate (a live VS formation with no CPU in the committed roster). In VS CPU or a story run a zero would drop the player into a versus character select mid-run.
- Training is excluded because it has its own return action. Replay playback and unattended boots are excluded.
- The online and training return actions share the default key F1. That is legal because the two mode domains never overlap. While the offline return is armed, the training return stands down, so one press cannot raise both.
- The edge is supplied by the training block's evaluation in the offline tick, because that is the only evaluation with fresh input offline, and the evaluator returns an empty result for a second evaluation of the same sample.
- The recording is closed before the scene moves, with the same abandon terminal as the netplay return. A game can be staged with no record having armed it (the one frame at matchSub -1), so the close abandons, not merely ends. A refused close is logged and the return continues. Both the V2 recorder and the V1 segment are closed.

## Fail-closed endings

A terminal latches the session halted. The simulation never advances again.

- The partial health window (under 1 s) is flushed before clocks and session state are torn down. The last fraction of a lag spike is often what explains the terminal.
- The reason is written as one line in the session directory that the caster also reads. Real failures use the failure file. A graceful end writes at most a bounded reason line; it never uses the failure-file format, which the caster and the test harness treat as an error.
- A graceful end (a peer left voluntarily, signalled by the peer-requested code) halts and closes the same way but is not logged as `[netplay] TERMINAL`. That string is a fault marker the end-to-end harness scans for.
- On a hash mismatch the detecting peer writes its tagged snapshot. The peer that receives the terminal writes the same diagnostic, so both canonical pre-states can be byte-compared.

### Terminal hold and auto-close

After a terminal the dispatcher is re-entered at about 60 Hz instead of the 1 ms retry cadence. The game's message pump still runs once per outer-loop iteration, so the window stays responsive. A heartbeat is logged every 10 s.

Wrapper pacing ownership is not released during the hold. The wrapper keeps repainting from the last published snapshot while ownership is held. Releasing it exposes the live surface, possibly mid-replay, and re-enables the online debug menu.

After a grace period long enough to read the terminal banner, the runtime posts WM_CLOSE to the game window once. That runs the game's clean shutdown (config save and normal exit); the caster sees the process exit and returns to its menu. The latch is set only when the message was posted; if the window cannot be resolved the post is retried on the next tick.

## Shutdown edge

The game calls its config writer from one place, WinMain's shutdown path. Reaching the config-save hook therefore means the process is exiting. The hook does the work that must not run under loader lock in DllMain:

- It emits the final pacing ledger. There is exactly one per process, whichever comes first: spectator archive completion, this shutdown edge, or the queued test snapshot served on the pump thread. The once-latch is set before the snapshot request is queued so the pump cannot emit a second one.
- A receive-only viewer releases its source-side spectator slot before process detach closes its UDP socket. In relay mode it also releases the relay lease.
- If this side is quitting a live match that is not already halted, it sends a one-shot goodbye so the opponent terminates at once instead of waiting about 10 s for the liveness timeout. The not-halted guard prevents re-notifying a peer after a peer-initiated terminal.
- A normal window close does not run the disarm path. The source terminal for the spectator feed is frozen and flushed here, while the publication worker and its pipe are alive. Without it the caster sees only EOF and classifies a clean retained prefix as a protocol failure. The sidecar-publisher stop owns the bounded queue and pipe flush. A failure degrades spectator retention and never changes the config-save result.

## Spectator source seams in the player runtime

See [Spectating](Spectating.md) and [Spectator-Sidecar](Spectator-Sidecar.md) for the service itself.

- With the spectator service off, no archive is created.
- The start descriptor is built the same way in both modes. Only the destination differs: an in-process archive, or the caster's publication channel in sidecar mode.
- In sidecar mode the caster's sidecar cannot serve any viewer until it has the start descriptor; without it every viewer Hello is parked as a pre-game wait. The descriptor is captured at the same seam as the in-process begin-game call, so the two cannot describe different games. The archive-begun flag stays false in sidecar mode, and the seal path uses that flag to route the seal to the publication channel.
- Sealing in sidecar mode is a publication. The drain deadline is the caster's; this process only stops publishing at the canonical boundary.
- The first lifecycle terminal is frozen before it is staged. Fatal, dispatcher-exit and disarm paths can converge on the seal; none may overwrite an earlier reason, cursor or hash while the worker drains.
- Publication stops at the proven canonical boundary and the seal carries the exact post-tail state hash and reason. Delivery of the frozen tail is network-bound and does not run on the game thread: the pump-thread drain is armed with the default deadline and the call returns.
- The service is observational. A publish or archive failure never alters player input, pacing, ACKs, rollback or terminal state.

Ready metadata is four-lane. Online play is 1v1: lanes 0 and 1 carry the two names, lanes 2 and 3 are encoded as empty, the CPU mask is 0 and the active lane and slot masks are 0x3. On the reading side lanes 0 and 1 are used; a four-lane recording is accepted structurally and rejected at the launch compatibility gate.

### Confirmed publication

Protocol and policy are in [Spectating](Spectating.md) and [Spectator protocol](Spectator-Protocol.md).

- In sidecar mode the game process owns no spectator socket, archive or fanout. It only publishes the confirmed record. The call is nonblocking and a failure is observational.
- The record index and the canonical frame are the same number (the descriptor's first timeline frame is 0). A frame whose proof is missing is not skipped silently: a skip would leave index and frame one apart, and a viewer draining to a known player frame would stop one record short forever.
- The caster holds the newest record back until something proves its post-state. When the source stops advancing (cooperative hold, pause, suspended frame thread) the runtime stages the post-state proof it already has. The publisher's worker emits it only once publication has gone quiet. Steady-state cost is two relaxed stores.
- Spectators get a pre-state proof for every frontend and gameplay tick. Rollback confirmation keeps its gameplay-only pre-state hash contract.

### Set events and palettes for spectators

The spectator archive is one record stream for the whole session, so anything bound to a single game needs the games marked. The host (the side running the sidecar publisher) emits set events:

- MatchStarted opens a match in the set timeline, MatchResult closes it, and PaletteSelected binds a player's colours to the open match. The archive refuses a palette whose match is not the open one, so colours from one game cannot be shown during another. The markers also fill the archive's match index.
- The game boundary is the recorder's: recording becomes active when a game's frame zero is accepted and inactive when it seals. The MatchResult at the falling edge is neutral (no winner claimed); these are presentation markers.
- The host holds both palettes: its own from the local file and the peer's from the wire channel. Only the variant being worn travels; the viewer owns the character's authored table and splices the variant into it, as the local palette loader does.
- The F1 return is published into the record chain as MatchResult followed by ReturnedToCharacterSelect, both at the committed boundary cursor. The order matters: a return may only name an ended match. If the events cannot be placed (no sidecar publisher, no open set, queue full) the caller seals the feed, because viewers cannot follow a transition the chain never saw.

## Recorder publication from the confirmed timeline

See [Replay runtime](Replay-Runtime.md) for the ring, the IPC worker and the channel generation. What stays on the simulation thread is: choosing the one committed canonical frame, refusing duplicates, sealing the ordered digest, and failing the generation closed.

- The only valid netplay source is the final confirmed effective timeline. It is the same immutable seam that feeds the spectator publication. At that point a remote prediction has been corrected or the frame is not publishable, so no predicted value can enter a file.
- Everything is a bounded copy on the game thread. It never allocates, blocks, opens a file or calls the caster.
- Recording is disposable. A full ring disables the current generation, counts the drop, emits a best-effort overflow terminal and leaves the match untouched. The file is never finalized as complete. The missing footer is what proves the file incomplete.
- Opening records: the session manifest is published once ahead of the first frame (the caster's writer cannot open a file without it). The deterministic start is published once after the manifest and before the first frame; the recorder host refuses every input block until it has one. Both calls are idempotent.
- If no proven session barrier was reached, there is no deterministic start, and the recording is refused instead of fabricated.
- A frame already published in this generation is rejected, so repeated input reads or repeated publication in one frame never append twice.

### Deterministic start

- It is captured once at the barrier the process can prove. Netplay: the GO seam, using the agreed ready triple and the phase tag. The spectator GameStart is built from the same seam, same triple and same tag, so recording and spectator stream describe one session. Offline: the arm seam, the pre-state of the frame about to become timeline frame 0; seeds and match configuration are read from live state there because that is the one instant live state is frame-0 truth.
- Capturing is not publishing. The record goes out with the first confirmed frame.
- The session facts (seeds and selector before the first recorded draw, the frontend barrier, match configuration, display names) are filled at capture. The timeline-relative fields (first timeline frame, initial state hash, initial digest) are stamped from the frame that opens the recording.
- Lanes are slot indexed: lane 0 is P1 on both peers. Lanes 2 and 3 are stated as empty.
- Offline has no canonical player names; the display names are empty.
- An offline configuration the build cannot describe returns false. The timeline does not open on that frame and the attempt repeats at the next boundary.
- The canonical audio manifest hash is cached after the first call, so its directory walk happens once per process at the arm seam, never on a publication.
- Display names are copied into the container's 32-byte field with the container's own bound enforced (at most 20 payload bytes, NUL terminated, zero padded, no control byte). A name the codec would reject must not cost the recording.

### Match segmentation (legacy stream)

- A match is the contiguous span of confirmed frames whose recorded lifecycle is in the match scene. Boundaries are read from the frame's own recorded phase tag (scene in the high half, match substate in the low half), never from live state.
- The first match opens at the timeline head, not at the first match-scene frame, because it is the only match the recording can boot independently: the container requires the start's first timeline frame to equal the match's first timeline frame. Later matches open where the confirmed lifecycle re-enters the match scene. They declare a dependency on the first match and `independentBootstrap = false`.
- A later segment keeps only what is still true at its head: match configuration and display names (frozen for the session), and the initial phase from that frame's recorded lifecycle. The RNG triple is zero because its value at that frame is not retained.
- Roster: slots 0/1 are recorded humans on opposite sides, slots 2/3 inactive. Character id and palette are not retained per confirmed frame, so every slot states the inactive identity.
- A match ends at the frame whose recorded lifecycle left the match scene. Only a segment that reached the match scene can end.
- Match end leaves the winning side mask and round tallies zero. The confirmed stream retains neither, and live state at that instant belongs to a later frame. The native verdict word is valid only on the winner screen and is reset at every round intro.
- The requested scene, scene-3 state and round state fields are zero for the same reason.
- A segment that published no frame has no legal terminal and is dropped.
- Both terminals funnel through the match close, so the stream keeps the shape (match start, frames, match end)* then terminal, even for an abandoned file. On failure a still-open match is closed first so the `.part` file stays well formed for recovery. All of this is best effort; the ring may already be full.

### Provenance captured by the runtime

See [Replay-Runtime](Replay-Runtime.md) and [Replay-File-Format](Replay-File-Format.md) for the recorder. The runtime supplies these proofs:

- Three native addresses are stamped into records as provenance tags. They are part of the serialized format; static assertions pin the values.
- Roster: the first byte per slot is the resolved native character identity; the next is the palette nibble (index shifted left by 4), not the character-select cursor field. The recorder topology is row-1 1v1; slots 2 and 3 are written inactive even if stale team-selection bytes remain.
- Stage: both native stage values are retained. A catalog hit alone does not prove the background was applied.
- Winner: the native verdict word is reset to 0 at every round intro, and 0 is also the valid P1 result. It is a verdict only after the match sub-state 1 to 2 commit, and it is cross-checked against the round tallies.
- Rounds: the game does not re-enter the setup sub-state between rounds. The round proof is the owned tick that increments the native round counter while staying in gameplay with unchanged tallies. The round winner belongs to that transition proof and is not written into the game lifecycle's winner slot.
- Launch: later rounds also enter the setup sub-state. Only a real launch has a directly preceding canonical character-select dispatcher record; that proof stops rounds 2 and 3 from opening another file.
- Instant restart: after a both-yes rematch the record before the setup tick is the winner-screen doorway, not a character-select record. The prompt's resolution is the launch authority; a flag is armed with the restart writes and consumed once. The layout epoch rotates at the confirmed setup frame, so the launch record legally sits one epoch behind.
- Selector proof: the game resets the live selection cursors while committing character select to match. The proof is taken from the preceding canonical metadata. An instant restart reuses the proof that staged the roster; the start builder re-verifies proof against roster.
- FPU: the contract stores the raw x87 control word, as FXSAVE does, not the CRT's abstract control mask.
- A per-side knocked-out latch survives every rematch in a session; only the main-menu VS confirm clears it.

## Offline recording seam

Offline matches record through the same V2 recorder calls as netplay: stage a fresh game at the launch barrier, then publish confirmed frames. Netplay publishes from its own confirm seam; this seam is for sessions with no peer.

- Publication is driven by the game's completed-simulation-step counter moving. That guard stops a held dispatcher entry from publishing a frame twice.
- The launch barrier is not a frame. The setup tick (match scene, setup sub-state) does not step the simulation, so the counter does not move on it. The scene and sub-state are therefore read on every call, before the forward-progress guard. Watching the barrier from behind the guard never fires.
- The selector proof is taken while character select is still on screen, because the commit to the match resets the cursors. An offline rematch keeps the proof that staged the first game.
- The layout epoch must not be 0: the start builder refuses generation 0. Offline uses one nominal constant for the session, carried by the manifest and every lifecycle tag.
- A capture is held between the setup instant that reads it and the first call that may submit it. Leaving the match world (KO, quit, F1 return) drops a held capture so it cannot be submitted into the next game.
- An in-place rematch never leaves the match scene; entering setup again is what marks a new game.
- If nothing described the roster, the seam logs that there is no verifiable start instead of staying silent.
- The seam logs one line per distinct lifecycle state, bounded. A game closes on a final-result proof issued only for the sub-state 1 to 2 edge with the round counter at 5. Offline does not necessarily pass through those states: the offline rematch theater writes the sub-state itself to open the native continue screen. See To check.

### Commit point

Offline has no peer confirmation. A frame is committed when the game's own completed-step counter has moved since the last publication. Repeated input reads, held dispatcher entries and presentation duplicates inside one frame cannot append a duplicate record. See [Replay runtime](Replay-Runtime.md) for the recorder.

- The session's deterministic start is read at the pre-state of the frame that becomes timeline frame 0, before the first RNG draw the recording contains. If the start cannot be stated, the frame is not opened; the pending pre-state rolls forward and recording begins at the next boundary that can be described.
- The stored input is converted with the shared action codec. The offline player mask is the expanded logical value; masking it with the compact mask would keep the buttons and drop all four directions.
- When something closes the V1 match segment under the seam (the F1 return does), the seam re-seeds its pending pre-state exactly as on its first call. Otherwise the next match's first frame would be published with the old match's pending lifecycle tag and pre-state hash.

### When a game is staged

- The launch capture is taken at the setup instant (scene 2, matchSub -1). At that instant the RNG seeds, the FPU words and the roster are the ones frame zero starts from.
- The capture is submitted later: on the first call whose last published record already ends in setup. The next record then carries `before = 2/-1` and arms the game. This works the same from character select and from an in-place rematch.
- Staging at the instant the live state becomes setup is wrong. The game epoch tracker arms from the first frame published after staging, and that frame's `before` must be the setup state. A scene-3 tail is tolerated. Anything else (for example `before = 2/2` on a rematch) fails the tracker closed, and a failed tracker refuses every later game in the session.
- `launchSourceFrame` is not set at capture time. It names the last frame published before the game opens, which is known only when the capture is submitted.
- A refused submission is silent in the container. The runtime logs the capture's verifiable terms together with the coordinator state, because a bare refusal can mean "capture invalid" or "previous game still open", and those need opposite fixes.

### When a record is due

A record is published when the simulation stepped, or when the game's lifecycle moved.

- A game closes only through published records. The coordinator needs one frame whose before/after is the matchSub 1 -> 2 edge (the final-game-result proof), then one more frame whose `before` is that matchSub 2 state. The proof's endpoints are re-verified against the frame's own before/after, so the two states must be consecutive samples of a published record.
- QOH's completed-simulation-step counter does not advance during the whole match-over sequence (KO, win screen, continue doorway). Publishing only on the counter would publish nothing there, the game would never close, and the next launch would find the coordinator still recording.
- Netplay does not need the second reason: its cadence is the session clock.
- A lifecycle-only record says the inputs held while the game moved from one observed state to the next. A cap bounds these records in case the lifecycle oscillates while the counter is frozen.

### Record contents

- The offline per-player mask is the expanded logical value that the input-read hook hands the game. The shared input codec converts it to the container's compact form. A direct copy drops the direction bits at 16..19.
- The lifecycle completion helper takes `after` by reference and fills in the winner slot a round end proves, so it must be given the copy the record will carry.
- The wire-visible layout identity is session-logical. The rollback manager's generation is process-local (it can survive a reconnect) and is used only for local slot and FPU invalidation.
- The life fields in the per-frame proof keep their old wire names but carry QOH's effective life, not the guard gauge.

## Palettes

Custom palettes are presentation only. They are not simulation state and are in no hash.

- Netplay exchange. Peers do not share a palette folder, so a player's custom colours are sent. This runs on the render callback, not on the canonical timeline, or it would be re-sent on every rollback re-simulation. The outbound send happens once per epoch, as soon as the wrapper has a custom palette to give, which is at the start of the match the palette belongs to; the transport's resend carries it across loss without an ack. A player on the character's own colours sends nothing. Inbound is latest-wins and applies only to the peer's own slot: the side is taken from the payload and cross-checked, and a peer that claims the local slot is ignored.
- Recording. Whatever the wrapper is drawing for each slot is recorded into the replay, for every recorded game, netplay or not. The "already recorded" latch is per game: the recorder leaving its recording state between games is the signal that a new file is open.
- Playback. Palettes carried by a recording are handed to the wrapper once the match exists, not on receipt: they arrive before the deterministic boot walks character select, and that walk clears the wrapper's pending queue. Outside the match the applied latch is cleared, so a seek or restart applies them again.
- Ownership. The runtime tells the wrapper every frame which fighter's colours are locally owned, because one process moves between offline, netplay and playback. Offline and training own all slots. A recording owns every slot. A spectator owns neither fighter: it sees both players press D at character select and would otherwise answer with whatever palette files sit on its own disk.

## Replay playback tick

[Replay runtime](Replay-Runtime.md) describes the broker, the session and the transport. This section holds what the game-thread driver (`doReplay`) does.

`doReplay` is modelled on the spectator driver and shares its state projection, so a recording made at the confirmed seam verifies the same way under both consumers. It shares no spectator networking: no socket, cookie, liveness, resume, ACK or authority.

Per decoded record:

1. Require the expected frame. The broker and timeline own contiguity.
2. Verify the pre-state hash against the live projection. The projection is exactly the publisher's: the tagged gameplay hash inside a gameplay segment, the deterministic frontend fingerprint outside one.
3. Install the stored logical masks for the whole canonical tick. The replay branch of the input-read hook serves every repeated native read.
4. Advance exactly one deterministic tick.
5. Report the observed post state. The runtime compares it with the stored post hash and, at the tail, with the terminal proof.
6. Present according to the local replay speed.

The first mismatch halts before another record is consumed.

Rules around the loop:

- The replay tick is self-contained. It does not reuse `netRunOwnedTick`, whose peer notification, confirmation and spectator-archive coupling mean nothing without a player session.
- The deterministic boot is simulation state. It advances once per canonical timeline frame, as in netplay and spectator playback. Until it reaches its held start barrier, only neutral init ticks run and no record is taken.
- File-local replay frames restart at zero. The virtual sound-status clock is kept in the same domain so native sound-status branches see the same remaining lifetimes as the source game.
- Speed, pause and seek are owned by the replay runtime's shared playback controller. They change how many ticks an outer slot performs, never their order or content.
- At most one visible presentation happens per outer slot, and only when the plan asks for one. A bounded hidden seek asks for none.
- On a local buffer underrun the frame is held: no prediction, no hardware poll, no advance.
- A fast-forward batch never crosses a dispatcher or phase boundary. The outer scene machine must consume each transition exactly once.
- A hold keeps the window, the caster control channel and the wrapper responsive.
- Slow motion is measured in wall time. A slot the plan skipped because the speed is below 1x costs one full frame period through `netPaceIdleSlot`. The takeover countdown is the other paced hold. Every other hold (viewer pause, bootstrap, buffering, awaiting final presentation) stays on the roughly 1 ms sleep.
- The session owns the typed terminal. An all-zero observation cannot pass a valid nonzero game start, so it produces the bootstrap-mismatch result the broker expects.
- Replay never adopts a socket, a player identity or the ordinary managed-player input runtime. The takeover worker for the local P1 profile is owned separately and opens only after playback is verified and visibly running.
- In behaviour-verified mode a state-hash difference is the expected steady state. The per-frame difference diagnostic costs a full region hash, so it is logged only where playback is about to stop.
- Audio journals are drained before their timeline is replaced.
- At the end of a file only that file's state is retired. The game's outer scene transition owns native resource destruction, and the process, window and pacing serials live on. The native VS selector state survives match teardown, so it is reset to make the next title to scene 3 visit open the VS list. The match returns 2, which the game handles by requesting the title scene and releasing the old roster and stage resources.
- The recorded proof ends on the first banner tick. The driver finishes only its neutral native animation and stops before character select.
- The broker service (prebuffer, commands, statuses, result delivery, and the Result, Exit ACK, Bye transaction) runs once per outer game slot.
- A new playback session drops the palettes held from the previous file. The playback epoch starts at 1, like the spectator consumer, because the tagged pre-state hash is computed against a live epoch and never against zero.

### Frame-zero bootstrap resolution

Before any proof is taken, the driver selects the hash primitive the file was recorded under. The mapping from recorded algorithm id to primitive is total over the known ids on purpose. A default that picked the current primitive would verify an old recording with the wrong hash and blame the recording.

The replay boot cannot always reproduce small frontend-owned values that live inside the gameplay snapshot. These are resolved against the already authenticated frame-zero proof, and only an exact full gameplay, FPU and audio hash is kept:

- The frontend launch latches that the native setup tick advances after the bootstrap rendezvous. The exact tuple whose fingerprint matched the source is restored before frame zero is captured.
- The four selector-to-fighter routes and the 30-tick launch counter. A real character-select launch and the deterministic boot can reach the same bootstrap fingerprint with a different permutation or counter.
- The two per-side "knocked out since the main menu" latches. The replay boot always walks the main menu, which clears them. A recorded rematch never re-enters the menu.

The bootstrap fingerprint itself is checked in three tiers. This is playback-only; a live session always proves itself under the current rule.

1. The current rule.
2. Each older audio-manifest rule, newest first. An older rule folds character voices into the audio manifest and therefore into the fingerprint. A hit must still reproduce the stored value exactly from the installation as it is now, and it is logged.
3. If the fingerprint still differs but the frame-zero pre-state hash matches byte for byte and the phase matches, playback proceeds. The fingerprint hashes frontend addresses and the FPU environment, which is a proof about the shape of the boot. Every later frame is still compared against its recorded hash. The expensive field search that names the differing field (seconds of work) does not run on this path. It runs only on a real refusal.

Even for old recordings the locally observed state is restored exactly at takeover exit.

### Replay takeover in the driver

- Takeover owns one external branch-point snapshot. It does not use the rollback pool or any training slot. The verified playback cursor stays frozen while takeover is live, so restoring the snapshot resumes the original replay transaction.
- Takeover is serviced only after the verified bootstrap and only at an outer-slot boundary. The session cursor has not been peeked or begun, so capture and restore cannot consume a proof record.
- Activation pauses on the edge and counts down 40 counts at the normal replay cadence. Snapshot capture is the first held period. Retry and lane switch restart the same countdown. Exit has no countdown.
- The fixed-region rollback image is proven through round resets but not through the match-end handoff that frees and re-registers fighters. The driver restores before that boundary.
- Physical audio endpoint state is not in the snapshot. On restore only transient SFX are stopped and the branch-point audio ledger is restored. The two BGM base buffers keep playing and keep their logical ownership. See [Audio](Audio.md).
- If memory is short, the verified start snapshot is kept usable.

### Proof observe mode

`QOH99_REPLAY_PROOF_OBSERVE=diagnose` enables a diagnostic mode that is never on in a normal run. It substitutes the recorded proof so playback continues past a frame-zero difference, while the true observation is logged first and every later frame is still compared for real. It measures all four proofs the session enforces: pre-state, post-state, lifecycle before and after, and dispatcher result. The runtime is fed the recorded post state so its chained pre-state proof stays consistent. Its purpose is to answer whether a recorded rematch, which starts on top of the previous game's memory, still reproduces frame by frame.

## Audio integration in the game runtime

The journal, reconciler and sink are described in [Audio](Audio.md). This section covers only what the hook layer in [GameHooks.cpp](../src/GameHooks.cpp) adds.

### No sound file reaches the simulation

The game gates some transitions on whether a sound is still playing. The runtime answers that question from a virtual clock, never from DirectSound and never from a file.

- A status one-shot has one canonical length for every peer and every replay: `canonicalStatusSoundFrames(sound)`. These are the stock assets' real lengths, frozen in code. They are not one flat number, because the round announcement is 64 frames and a flat 61 ends it three frames early.
- The length of a `.wav` on disk is not a determinism input. A sound file can be missing, present or replaced and the match runs the same. There is no asset manifest for two peers to agree on before the match starts.
- The virtual state holds `statusUntil` deadlines for the status sounds. A deadline is an absolute canonical frame so rollback can restore it in the clock domain native status calls use. A looping sound uses a sentinel value.
- Rollback owns only the frame clocks that can affect control flow. Asset-derived duration metadata is immutable session input and is kept outside the rolled-back structure.
- When the virtual state is hashed, each deadline is hashed as its remaining lifetime relative to the frame being hashed, not as an absolute frame. A file replay restarts its game at frame zero, so absolute session frame numbers are provenance, not state. Expired one-shots hash as zero. The looping sentinel stays distinct.
- The pre-state hash for a frame uses that frame as the clock. The input-override frame variable still names the previously executed tick on the forward path and can name a correction frontier on the rollback path; using it makes identical deadlines hash differently on the two peers.
- Only base-sample status queries (domain 2) are answered from the virtual clock. The executable has no duplicate-slot (domain 1) status callsite, so a duplicate buffer is presentation only. Unsupported domains keep the native `slot & 1` fallback.

### The load result is a constant

The sound-load hook returns "loaded" unconditionally for a status sound, without requiring the call to fall inside an owned canonical tick. Whether a given load lands inside an owned poll depends on when native code happens to ask, so the guarantee cannot depend on it.

The reason: the character-select voice player loads a character voice and plays it only if the load succeeded. Sounds 2, 4, 6 and 8 are character voice slots and are the character-select voice completion gates. If the load result reflected the disk, a peer with the file would arm a virtual deadline and wait, and a peer without it would leave character select immediately. Returning the stock answer makes both peers branch like a stock installation. On a machine without the file the native play is a no-op on an absent buffer and the play hook arms the virtual clock before it reaches native, so the deadline is canonical either way. The sound is silent there, which is a presentation difference only.

All verified call sites pass `voices=0`, where native success is the slot number. Lifecycle and outer work in a net session keeps the legacy path: the native side effect runs exactly once and the canonical constant is returned.

Other load rules:

- Under the journal pipeline, an owned tick's destructive native load is deferred to the post-commit flush, where the journal's load attempt runs in order before any dependent play. Historical work never runs it.
- Status-sensitive buffers can be loaded during asynchronous startup, so their file duration is always collected for presentation. Other loads do no extra filesystem work unless the return value enters an owned canonical tick or the journal needs the catalog facts.
- A historical load whose path was never parsed on the forward path cannot have a deterministic outcome without touching the filesystem. Lifecycle fences keep loads out of correction windows, so this is treated as an invariant violation.
- The asset catalog mirrors the logical binding for every load, including offline preloads, so captured plays can resolve their asset key.
- The parsed file length is used for presentation only.

### WAV parse cache

There is one parse per unique normalized path per process. Forward and offline work fills the cache from disk. Historical work may only read it; correction replay never opens files. The legacy duration value and the full wave facts come from the same cached parse, so a canonical load outcome cannot depend on which pipeline asked first.

Several stock character WAVs omit the optional pad byte after an odd-sized final data chunk. DirectSound accepts them and the declared payload length is still exact, so the parser accepts end of file there and requires the pad only when another chunk follows.

### Other audio hooks

- Unload: native returns 0 only when no DirectSound device exists. An owned capture returns 1, the with-device value, so the outcome does not depend on the local device. The cached volume state for that buffer is invalidated because the COM object is destroyed.
- Stop: domain 1 is a duplicate slot, domain 2 a base sample. Under the legacy inline policy (`QOH99_NP_AUDIO_V2=0`) a historical stop is suppressed because it is not rollback idempotent and can end a newer valid endpoint generation.
- BGM command is the only source-level BGM seam. Owned gameplay commands from the two verified dispatcher callsites are captured into the boundary guard and drain only once committed and confirmed by actual remote input; the hook returns 1 because those callers do not use a failure value. Calls that return into the BGM service or command body itself (a fixed code range, stated by two catalogued symbols and pinned by static asserts) are internal backend work and are never journaled. Menus, results and config pass through natively. A lifecycle callsite reached inside a rollback-capable tick, such as scene-entry music straddling a segment boundary, runs natively exactly once because those frames are exact-input fenced; the first few are logged. The passthrough runs under the physical-flush disposition so the inner load, stop and play detours reach native immediately instead of journaling. Historical and backlog work never reaches native BGM.
- Shutdown: every physical token dies with the device. Historical work never tears the device down.
- Init: observation only. The device generation was bumped at teardown.
- The native audio operations handed to the audio runtime are plain adapter functions, so the audio runtime holds no game addresses. They run on the game thread under the physical-flush disposition. Repositioning a restarted buffer for cursor-aware resume is SEH-guarded; a stale pointer downgrades to a restart from zero.
- The DirectDraw palette upload still runs on every unique and replayed tick. Only its availability result is treated as presentation state.

### Silent device warm-up

The game creates its DirectSound device at startup but submits no buffer until the first character is confirmed. Some drivers activate the physical endpoint on the first `Play`, which can block the game thread for about 600 ms. The runtime plays the device once, silently, inside the game's audio-initialization boundary so that cost cannot land on a character-select simulation frame.

### Playback volumes

The caster's Music and Sound settings (0..100, 0 silent) are applied through the game's own DirectSound buffers. The game creates every buffer with volume control and never sets a volume itself. This is presentation only.

- The slider maps to millibels on a log curve: each halving of the slider costs about 6 dB, 0 is the DirectSound minimum, 100 is full volume.
- The reconcile covers the game's base buffer table (256), duplicate table (64) and the BGM stream buffer. MIDI and CD music go through MCI and are out of scope; netplay normalizes music to Wave.
- It runs on the game thread every dispatched frame but returns at once unless a buffer generation or a volume setting changed. The generation counter is bumped only by the audio hooks that observe a buffer being created, replaced or destroyed (load, duplicate, BGM command, device init, teardown, unload). With default volumes it never touches a buffer.
- Run modes that install no audio hooks (plain Observe) never move the generation counter, so a low-frequency rescan covers them.
- The `SetVolume` call is the only place the runtime calls through a COM vtable owned by the audio backend or a compatibility layer. The object pointer, the vtable prefix (16 slots) and the slot entry are range-checked against committed, readable (for the entry, executable) memory using an explicit list of accepted protections. The call runs under SEH in a function with no destructors in the frame. The HRESULT is reported, throttled. A buffer that fails is cached as bad and not retried until the game publishes a different pointer in that slot.
- A one-shot log line names the game's own music mode, because a saved config with music off makes BGM vanish while every mixer is at full volume.

## Config file protection (QOHcnf.key)

The game stays in its LOCAL mode during every session, so it saves its whole profile image to `QOHcnf.key` on exit. Several roles force values into the active profile for the session. Those values must not reach the file.

- Netplay and spectator playback force the P1-authoritative match rules, the hidden developer-function flags, five neutral frame-pacing controls and the boot-only debug-window switch. The BGM backend field is presentation-local and is not touched.
- The display-flags dword is in the staged list because the netplay policy forces its full-colour bit ([FCommandNetplayPolicy.h](../src/game/FCommandNetplayPolicy.h)). The forced bit lives in memory for the match; the file keeps what the player's config tool wrote. The policy only sets bit 0 of that dword. NoSound and Vsync share the dword and are preserved.
- Offline training uses a narrower overlay: native infinite time, removal of scheduler-owned pacing fields, and the hidden ExtraFunction and pause flags.
- Replay playback forces the recording's four match rules so the file reproduces. It is covered by the same restore. Without it, watching a recording with different match settings saves those settings over the player's own, and the first playback of such a file fails its active-versus-snapshot check.
- Offline rebinds rewrite the native binding table, which lives inside the profile image. The stock descriptors are put back before the write.

The runtime keeps the user's original bytes outside game memory (and outside rollback memory). A hook on the config-save routine stages the originals only while the game writes the file, then puts the session values back, because a save can also happen before process shutdown and play may continue.

Once the session overrides are applied, the active profile no longer describes the installation, so layout validation stops comparing it against the game's own snapshot of it.

### FCommand.Txt policy

The game parses `FCommand.Txt` after injection but before WinMain creates the game window or the optional debug window. The parser hook lets the original parser run, so peer-local presentation choices apply, then resets only the values that can alter simulation, pacing, native networking or developer state. It does not write BgmPlayType, BgmPath, ScreenMode or PriorityTop.

A verified boot calls the parser once for a successful LocalConfig file, or twice when it falls back to System. A failed LocalConfig attempt is followed at once by System with no game behaviour in between, so the boot baseline is left intact and omitted System tokens inherit what the unmodified game would inherit. A later parser call is treated as a fresh parse. If a compatible build reparses after session overrides exist, only the fields FCommand owns are refreshed; replacing the match and scheduler originals at that point would persist live session values into the file.

### ExtraFunction neutralization

In live network roles ExtraFunctionEnable is forced to 0 at the same canonical points on both peers. The config span is already canonicalized out of the cross-peer hash; the write exists to stop the F-key and joystick paths from writing hashed HUD-counter bytes.

## Game error journal

The game writes each of its failure reasons to its own error file through one writer function and then exits with code 1, which is also its normal exit code. The runtime mirrors each line into the session log when it is written, so a closed game has a named cause. The text is Shift-JIS and is re-encoded to UTF-8. The hook only observes; the original still writes its file. Both builds have the same bytes at this function.

## Native HUD ownership and suppression

Two layers hide the game's own HUD elements. Both are presentation-only.

- Legacy flags (`setNativeHudSuppression`): hide the score rows and the bottom clock. Call before `installHooks`. The detours are created for every run mode and are inert unless a flag is set. They are never mandatory.
- Modular profiles (`game/NativeHudPolicy.h`): per-element masks, consulted only when the owner is Training or Replay.

The owner is resolved from explicit role and lifecycle facts only: no scene, matchSub or socket test. Every mode reaches gameplay scene 2, so a scene test cannot separate them. Replay owns the HUD only while presenting recorded content, not while bootstrapping or halted, and not after input authority moves to a human in takeover.

Rules:

- Setting the legacy flags seeds both modular profiles, so a launch that asked to hide the score keeps it hidden once it becomes eligible. Only score and bottom clock migrate. The bottom-clock flag does not reach the top round timer.
- Arming the modular detours installs them for a launch that can become eligible, so an element that starts visible can be hidden live. Installing is not enabling: with an all-visible profile every detour passes through, and outside Training and Replay they do not read a mask.
- The effective-mask getter reports what is actually on screen. The requested-profile getter reports what the user set. A read-modify-write must use the requested profile: reading effective masks would write forced-visible bits back into the stored profile, and a group that needs both sides cleared could never be hidden.
- Training edits only the Training profile. Replay keeps its own.
- Removing the trampolines leaves the armed flags alone, so a re-arm recreates the detours with the same intent.

## Test drivers

These exist for the unattended harness and the live end-to-end lanes ([Testing](Testing.md)). Each is an exact environment opt-in and is inert in production.

### Unattended frontend press driver

Probe and self-test launches need a match with nobody at the keyboard. Under a real VS formation the native launch gate wants a fresh button press before it commits the roster. DirectBoot only observes; this driver plays character select the way a person does: two confirm edges per side (character, then palette), then the stage confirm.

- It ticks once per render-callback frame from the exported `qoh99np_boot_tick`, the same clock DirectBoot's 1800-frame character-select timeout counts, so the press budget and the fail-closed window cannot drift apart.
- Presses are edges: the confirm bit held for 2 frames, then neutral for 8. The native ring pushes a new entry only when the low nibble changes and every native consumer accepts only a fresh entry.
- It waits 30 frames for the native entry animation and re-presses only if a state stalls for 30 frames. The next edge is decided from the observed native confirm states, never from an assumed script position. That makes retries, CPU-owned selectors and the unattended rematch loop work without special cases.
- Once both selectors have committed, the native confirmation latch counts its own 30 quiet frames. The driver holds neutral and never writes the latch. When the latch fires, one fresh P1 edge lets the native gate commit the roster and resolve the stage.
- It reads game memory only. Its only outputs are the masks the input wrap serves.
- Confinement is layered: the launch flag is set only by the unattended arm before `installHooks`; the serving branch and the scheduler both require the unattended DirectBoot to be armed; netplay, replay and training return from the input wrap earlier; presses exist only in scene 3.
- `QOH99_HARNESS_PALETTE_D=<1..4>` places the colour cursor on that slot for both sides and confirms with D alone, which is the only way to exercise the custom-palette confirm unattended.

### Automatch driver

The native full-match and rematch driver generates inputs that still enter through local capture, so they traverse the production delay, prediction, rollback, confirmed-hash and recorder paths. The game itself performs every KO, round, winner screen, character select and rematch transition.

- A narrower mode contributes only ordinary frontend actions until the game leaves character select and then stays neutral. It never performs life or KO mutations.
- Forced cursors are the initial condition only, applied on players and spectators before the native character-select tick, and released as soon as that player's confirm state leaves browsing. The alternate flag is written with its cursor, since the native confirm resolves the character through both.
- On a rematch visit the driver walks both cursors with real direction taps before confirming (visit N performs N-1 steps per side), so each game uses a fresh character pair and exercises the changed script-allocation boundary. It waits four seconds before confirming so a test can take character select away through the cooperative barrier first.
- In gameplay the attacker walks first and then uses short released attack edges once in range; the target stays neutral, unless the COM drives the local player (below). Round identity comes from the native round counter, and scheduling uses the stable gameplay-segment frame plus that counter, never a latch that rollback would not restore.
- Life edits preserve the native components and adjust only accumulated damage. At the bounded deadline the fallback KO uses the same two native operations as a real fatal hit (attributed damage, then the fatal reaction). Making life negative alone starts the result sequencer without a death animation and stalls it. The fallback is refused in a team formation.
- The rematch prompt is answered through the same path a player uses. `QOH99_NP_TEST_REMATCH_ANSWER` selects rematch or leave; one side owns the shared cursor so two flippers do not cancel each other.
- A test hook can originate one F1 return at a chosen canonical frame.

### COM as the local player

`QOH99_NP_TEST_COM_INPUT=live-e2e:com-as-player`, honoured only together with the full-match automatch opt-in, lets the game's own computer-player logic choose each machine's local gameplay input. The scripted walk and attack edges are predictable, so the peer almost never mispredicts them; the COM changes direction, guards, jumps and attacks on its own schedule, and each machine draws from a different private random seed, so prediction misses and rollbacks happen at a realistic rate.

- The COM word replaces only the automatch driver's gameplay input: match scene, play substate, no round result pending, round counter below 5, no rematch prompt. Menus, character select, result screens and the rematch prompt stay with the automatch driver. Every refusal keeps the scripted input for that frame.
- The call happens once per newly sampled local frame, at the capture site, after the automatch driver has produced its own value. Rollback re-simulation and catch-up repeats never call it; they reuse captured words.
- The fighter is never COM-owned in the simulation. Native COM ownership also changes command history, damage scaling and scoring, and only one peer would know about it.
- The call is a shadow call. The native dispatcher is run with the fighter's ownership word set for the duration of the call only, and everything the COM path writes is swapped around it:
  - Carried privately from call to call: the slot's command queue, the script variable block, the script VM, the two RNG seeds and the script data of the slot's COM bank. Before the call the simulation's bytes are saved and the private bytes installed; after it the private bytes are stored again and the simulation's bytes put back. The private copy starts from the simulation's bytes with fresh seeds, and is rebuilt when the epoch, the savestate layout, the slot or the bank's address or size changes. The active fighter address is not part of that key: it changes on every form swap, and rebuilding there would throw the private brain away mid-round.
  - The bank is carried because the interpreter's error exit overwrites the failing instruction with a stop opcode, and the shipped scripts reach that exit in ordinary play. The private brain keeps the patched instruction, as a native COM would; the simulation's bank stays as loaded.
  - Saved and put back without a private copy: the brain context words, the unknown-opcode latch, the script id, the debug text buffer, the ownership word of the active fighter, and the native window-handle global, which is zeroed during the call so the script-bank select cannot retitle the window.
  - The x87/SSE state is saved and restored, and the RNG audit phase is parked so shadow draws are not counted as simulation draws.
- Every call is checked. A full savestate snapshot is taken before the call and another after the swap-back, and the two are compared byte for byte. A difference is logged as an issue with the region, offset and address of each changed range, the pre-call snapshot is loaded back and verified, and the scripted input is used for that frame. Three differences, a repair that does not verify, or an exception inside the native call turn the feature off for the rest of the session.
- The COM word is facing-relative and the capture path is screen-relative, so left and right are mirrored when the fighter's facing byte is 1, using the facing at call time. With input delay the word is applied a few frames later; a side switch inside that window walks the wrong way for those frames, as a late human input would.
- The dispatcher has no model entry. Its address is the profile-resolved logical read minus a fixed distance, valid in both builds because both functions sit above the code shift, and its first 19 bytes are verified before the first call. A mismatch turns the feature off.
- It refuses when the savestate manager is not ready, in any formation other than two fighters, when the fighter table does not hold exactly the two human fighters on opposing teams, or when no COM script bank is loaded for the slot.
- Log tag: `[test-com-input]`.

This mode is input-only: the driver acts through the local player's input stream and writes no game state. A viewer started with no test settings follows the match exactly as it follows a real one, because everything that shapes the match is in the inputs it receives.

- Character select: each machine walks its own cursor to its requested cell with single direction presses, rows first and then the shorter way along the row, and confirms with a real press. The alternate character is chosen the native way, by holding D with the confirm. The walk reads the cursor and the confirm state once per press, holds the press 3 frames out of 24, and so cannot step twice on one decision under input delay. On a rematch visit the target moves one cell further per visit, after the same four-second wait. Without `QOH99_NP_TEST_CHARACTERS` the ordinary tap walk is used.
- No cursor or alternate write, no low-life edit and no forced KO. `QOH99_NP_TEST_FORCE_KO_FRAMES` is ignored. A round ends by real damage or by the native round timer, so a run with the timer off has no upper bound on round length.
- The driver logs one `INPUT-ONLY` line when it arms.

The automatch mode without this opt-in still writes state: the forced character cursors, the low-life edit and the forced KO happen outside the input stream. Every process that simulates such a match has to perform the same writes at the same frames, so a viewer of it needs the same `QOH99_NP_TEST_AUTOMATCH`, `QOH99_NP_TEST_CHARACTERS` and `QOH99_NP_TEST_FORCE_KO_FRAMES` values as the players. A viewer without them plays the received inputs on other characters or keeps a fighter alive that the players killed, and stops at the first state comparison.

### Input verification script

`QOH99_NP_INPUT_TEST=1` drives P1 with a fixed phase script (90 frames per phase: idle, each direction, buttons) through the real input path and logs the measured effect on fighter state as `[input_test]`. On the result and continue screens it pulses the attack buttons on P1 so an unattended run taps through them (`[match_drive]`).

The self-test's generated input holds a decision for 22 frames and is a pure function of frame and player. It never holds two directions at once; such masks cannot come from a real pad and knock the match out of gameplay.

### Cooperative test pause

For live end-to-end tests only (see [Testing](Testing.md)). The harness must not suspend the frame thread from outside; it can be inside native code or a lock. The opt-in handshake runs after link and session pumping and before input capture or native frame work, so held calls keep the peer alive without advancing simulation.

- A nonzero target frame makes it a frame barrier: the peer runs to that canonical frame and parks. Both peers park on the same frame. The held frame is published for the harness.
- While held, confirmed and spectator publication stay alive.
- A frame barrier acknowledges only after the frame before it is confirmed and published.

### Frame barrier acknowledgement

The live end-to-end harness parks both peers on one canonical frame through a cooperative barrier. The barrier acknowledges only after the frame behind it has been confirmed and published, because confirmation is driven from the game thread and the harness hard-suspends that thread the moment it sees the acknowledgement. Acknowledging on the first held tick leaves the last simulated frame unconfirmed and a viewer one record short forever. The wait is bounded (about 2 s at the 1 ms hold tick). After that the barrier acknowledges anyway and the harness's own assertions describe what is missing. See [Testing](Testing.md).

## Self-test mode

Self-test proves the savestate set is complete and deterministic. Each eligible frame it saves state S(f), runs the real tick (truth), snapshots the result, restores an older slot, re-runs the window with the same inputs (replay) and compares. The visible game advances exactly once per frame: after the compare, truth is restored, so actors spawned in replay ticks are undone and the render list rebuilds next frame.

### Sequence

1. The deterministic input override is on for the whole guarded sequence; the logical-read wrap returns the generated input for the frame being ticked.
2. The truth tick runs with natural pacing, because it is the game's real frame and forcing it perturbs state. The runtime records whether it advanced (the game's step counter changed) and how many simulation steps it took.
3. If the truth tick left gameplay (round or match end), the frame is not re-simulated. Replaying a transition frame double-applies its side effects (object free and alloc, win setup) and crashes the win-screen switch.
4. In non-natural modes a truth tick that the wall-clock gate skipped is a no-op and is not compared. Natural mode validates every frame as it is.
5. After restoring the ring slot, live state must equal the saved slot exactly; a nonzero difference means a region is not being restored. The active arena pointer must still be one of the two blocks and the match sub-state still 0.
6. Replay ticks run inside the same dispatch call. The game presents once, after the hook returns with truth restored, so replay frames are never shown. Sound start and stop are gated by their hooks; palette uploads still run.
7. Each replayed frame i gets frame i's own pacing snapshot, clock sequence, redirected RNG values and keyboard state. All rings are indexed by frame slot. A frame that truth skipped is not force-advanced in replay; doing so over-advances the simulation and drifts the arena double-buffer out of phase. The final frame always advanced.
8. Pass or fail is the GameplaySync comparison only. RenderCosmetic and FullDebugWide differences are logged for diagnosis. The compare runs before truth is restored.

The window K starts at 1 and doubles after 180 consecutive good frames, up to 30. `QOH99_NP_K` pins it.

The whole sequence is SEH-guarded, because restoring an incomplete savestate and re-running the tick can dereference a stale pointer. On a fault the phase is logged, truth is restored and the test is disabled. The fault path also clears pacing mode, the pacing freeze, replay suppression and clock mode so none leaks. The SEH filter passes continuable exceptions to the OS (guard-page lazy commit, single-step, breakpoint, debug print); swallowing a guard-page fault blocks normal stack and page growth. Only hard faults are trapped.

Log gating uses the wall clock. The frame counter counts dispatcher entries, and the game's outer loop re-enters far faster than the visible frame rate, so a modulo-of-frame gate floods the log.

### Wall-clock shim

From identical saved state and identical input, the gameplay RNG is still drawn a different number of times if the tick reads the wall clock at a different instant: per-frame effect emitters spawn a clock-gated number of actors and each draws the gameplay RNG. The shim records every clock value the truth tick reads (timeGetTime, GetTickCount, QueryPerformanceCounter) and replays the same sequence during the replay tick. It applies to the frame-dispatch thread only; other threads always get real time. Recording is pass-through.

- Recordings are per frame, in a 32-slot ring indexed like the savestate ring, so a K>1 window replays each frame with its own sequence.
- The frame limiter busy-waits on the clock, about 600 reads per frame in truth and about 1 in replay. Those reads are excluded by bracket hooks on the two pacing entry points; only simulation and effect reads are recorded, and they align one to one.
- During a replay tick the pacing subsystem is frozen: the gate answers without reading the clock or writing any timing global, so the restored timing block stays byte-identical.
- If a replay runs out of recorded values the shim disables itself rather than half-replay.

### Frame gate semantics

The game's limiter gate is re-queried by the tick's own catch-up loop. Under freeze, the first query in a tick answers "advance now" and every later query answers "not yet". An always-true gate lets the replay take an extra partial iteration.

Netplay uses the same advance-exactly-once rule per driver-approved tick. The gate must never answer a permanent 0: the game busy-waits on it inside the tick, so a shut gate hangs the game inside the original call and the driver never runs again. Stalling is done by not entering the tick at all.

The catch-up check ("are we behind schedule") is pure wall clock. When it returns nonzero the tick does a partial extra fighter sub-step without advancing the frame counter. It is forced to 0 for frozen replay and for netplay, which is a fixed timestep driven by input availability. `QOH99_NP_FREEZE_CATCHUP=1` forces it to 0 for the truth tick too.

### Keyboard and RNG parity

Truth records the raw keyboard poll result per frame slot; replay writes that snapshot and skips the live poll.

The RNG hook counts draws per call site for truth and replay and attributes draws made from other threads separately (the audio thread can draw the gameplay seed concurrently). Parity counting compares only the newest frame of the window.

### Environment switches

Debug configuration is read once from the environment before rollback init. The game inherits the variables from the caster.

The audio, test-lane and caster variables are listed on [Diagnostics](Diagnostics.md#environment-variables).

| Variable | Effect |
| --- | --- |
| `QOH99_NP_K` | Pin the window to any value from 1 to 30. Unset or 0 means auto-growth. |
| `QOH99_NP_CANDIDATE` | Append candidate regions (for example `keystate,inputwords`) to the save set. |
| `QOH99_NP_TRACE_RESIDUAL` | Tick-gate tracing (also `--trace-gameplay-residual`). |
| `QOH99_NP_DESYNC_DUMP=0` | Disable the full desync dump. |
| `QOH99_NP_WIDE_DESYNC=1` | Capture the full `.data` span at truth entry and replay entry; on a desync report every differing range outside the save set. |
| `QOH99_NP_FEEDER_RING=1` | Keep a ring of full `.data` images per frame slot; on a K>1 desync diff replay entry against truth's image of the window's first frame on non-saved bytes. Implies wide desync. The ring is allocated lazily. |
| `QOH99_NP_WIDE_RESTORE=1` or `LO-HI` (hex) | Overwrite non-saved `.data` (whole range or a sub-range) with truth's image at replay entry, to confirm and bisect a missing region. Implies the feeder ring. |
| `QOH99_NP_DOUBLE_REPLAY` | On a desync replay the whole window twice and hash P2's history region. Equal means replay is deterministic and the gap is truth versus replay. Different means replay itself is non-deterministic and no save region can fix it. |
| `QOH99_NP_RNG_WHITELIST` | Call sites whose draws are redirected to a private LCG. |
| `QOH99_NP_PACING_REPLAY` | Opt-in pacing record and replay hook. The default self-test uses natural pacing. |
| `QOH99_NP_FREEZE_CATCHUP=1` | Force the catch-up check to 0 on truth ticks. |
| `QOH99_NP_FRAMEDATA=0` | Do not register frame-data buffers. |
| `QOH99_NP_HIST_TRACE=1`, `QOH99_NP_P56_TRACE=1`, `QOH99_NP_B600_TRACE=1`, `QOH99_NP_A0_TRACE=1` | Fighter history, animation-countdown and animation-advance traces for K>1 residuals. Diagnostic only; they add no save regions. |

The RNG hook mode is `trace` (count and attribute only; the default in deterministic replay mode so desync dumps carry call-site attribution), `whitelist` (also redirect whitelisted call sites; `broad` and `narrow` map here) or `off`.

Trap for the trace hooks: instrumentation changes timing and can mask the failure being hunted. The P2 countdown timeline does not install the fighter-transition hook for that reason, and the animation-advance trace is held to a fixed budget of five memory reads per call.

The fighter-transition function fires once per fighter per simulation advance, so a counter of P2's calls is a reliable per-tick step count. The game's own frame counter resets each wall-clock second and is not.

A second replay from the same restore is a self-consistency probe. If the two replays differ, the frame reads a non-deterministic source. The entering states of the two replays differ only in non-saved bytes the first replay wrote, which names the missing region.

The wide-diff coverage check iterates the resolved region lists (catalog plus extras and pointer children) once rollback is online; the static catalog alone misses extras and reports false missing regions. Wide copies are page-safe and SEH-guarded per page, because another thread can re-protect a page between the query and the copy.

### Desync dump

Every GameplaySync desync writes, up to a quota:

- text in the log: the failing region with addresses, RVAs and first-difference bytes (truth from the expected snapshot, replay from live memory captured at compare time, before truth is restored), every diverging offset of the failing region, and the full region table with hashes at four points (before truth, after truth, after restore, after replay; index order equals save order), plus RNG, input and tick metadata;
- a machine-readable line appended to `desync_dump.jsonl` in the session folder;
- the restored slot's raw bytes as `desync_frame_<f>_slot_<s>.bin` (first few only).

### Self-test log tags

| Tag | Meaning |
| --- | --- |
| `[advance_detect]` | Whether the wall-clock gate let the truth tick advance. |
| `[restore_validate]` | Post-restore sanity (arena pointer, match sub-state). |
| `[replay]` | Replay window begin; render and audio suppressed. |
| `[replay_step]` | A replay tick ran a different number of simulation steps than truth for that frame. |
| `[replay2]` | Second-replay self-consistency probe. |
| `[replay_window]` | Per-frame truth-versus-replay timeline dumped on a desync. Rows for skipped frames are labelled and not compared. |
| `[rng_count]`, `[rng_callsite]` | Draw parity per frame and per call site. |
| `[step_parity]`, `[input_parity]` | RNG seeds and input words at the compare points. |
| `[save]` | One-time save-set layout: address, size and role per region. |

### Rules of the test

`doSelfTest` is a rollback determinism test: fast-forward re-simulation with generated input on both sides. A desync names the first savestate region that failed to reproduce. A crash is caught and recovered from.

- It runs only where the scene policy allows rollback (scene 2, matchSub 0). Any other phase resets the frame counter.
- A loader-lifetime tripwire runs before any save or restore each frame. A change in descriptor families or an AI bank means fresh allocations, so the layout is re-registered and re-initialised atomically and no rollback window spans the allocation generation.
- Boot validation runs before the first test: every fixed region and both 1v1 child pointers readable, active block equal to block 0 or block 1. On failure it dumps and disables.
- Self-test is the one mode with a late hook installation. Once the binding table exists it installs the input and presentation-isolation hooks as a single queued transaction. Production modes commit their whole hook set inside `installHooks`.
- The total snapshot size can change after a frame-data re-registration.
- On a desync the true post-advance state is restored so the game keeps running, and the window shrinks to find the largest depth the savestate survives.
- "GameplaySync OK" is claimed only with zero bad frames in the run. Any nonzero cumulative count is reported as residual.
- Render-cosmetic differences (arena render list, camera zoom, HUD rebuild) are allowed and reported separately. The full-debug-wide comparison covers every captured byte and is diagnostic only.
- K grows only after sustained success at the current depth. Pinning with `QOH99_NP_K` disables growth.

#### Self-test diagnostics

| Tag or switch | Meaning |
| --- | --- |
| wide-diff enumeration | One-shot listing of every differing range outside the save set. Disabled by default: its full data restore overwrites DirectDraw and thread pointers and freezes the game. Reports only ranges whose start is not already saved. |
| `[async_writer]` | Two back-to-back snapshots with no tick between. A differing byte is written by another thread and must be carved out of the gameplay hash. |
| desync dump | Full addresses, hashes, JSONL and slot binary on a gameplay desync. |
| tick-gate snapshots | When tracing, on the first desyncs. "after_restore vs before_truth" proves restore fidelity. "after_truth vs after_replay" pinpoints the divergent gate. |
| `[step_parity]` | Gameplay RNG draws taken by truth and by replay. A mismatch means an extra or missing RNG consumer, not a save-region gap. |
| `[input_parity]` | Whether truth and replay fed the simulation the same input. A mismatch means a per-tick hardware re-poll differs between the two ticks. |
| `[cam]` | Camera scroll divergence detail. |
| `[rng_count]`, `[rng_callsite]` | Per-callsite draw attribution for the frame. Return addresses are in the selected profile's runtime address space. |
| per-region hash list | Printed on the first desyncs to point at the wrong region. A byte trace follows when the first differing region is an arena block. |
| `[flow]` | Gate census: every scene or matchSub edge plus a periodic heartbeat, with every gate that can stop the self-test from comparing. The `vsLaunch` field is the VS-match launch flag, not an attract flag; 1 confirms a real direct-booted match. |
| `[fullmatch]` | Match-lifecycle trail: round entries and exits with the cumulative verdict per edge. matchSub 0 is gameplay, 1 to 4 transition, 5 win. Also logs the first frame that leaves scene 2 and every other matchSub edge. |

#### Match-start config snapshot

On every round entry, in every run mode, the runtime logs the game's settings both as requested and as active. The requested value sits in the live settings profile that the in-game config screen writes. The active value is in the per-match copy the game makes at match launch, which is what the running match reads. Both are logged because "the setting shows on but the effect does not draw" and "the setting reads off" are different faults. The line also logs the five-word screen-effect sequencer state: a hit-flash request that never moves it off its baseline for a whole match is the in-memory form of "the effect does not draw".

### Pacing and floating-point switches

SelfTest runs the tick twice per real frame (truth, then replay from the saved state). The game's per-frame advance is gated on the limiter gate, a wall-clock pacing check, so two ticks in one real frame do not both advance unless the clock is controlled.

- Replay tick mode is selected with `QOH99_NP_REPLAY_TICK`. In Deterministic mode the pacing state is captured at save time and restored before the replay tick, so the real pacing function runs and advances with all its side effects.
- The captured timing block covers the FPS counter block and the frame-time ring, pacing scalars, performance counter and history array. Effect emitters read some of these directly to gate spawns that draw gameplay RNG. The block is stored per frame slot (32 slots, at least the pool size) so a deeper window replays each frame with its own timing state.
- `QOH99_NP_CLOCK_SHIM=0` turns off the wall-clock record/replay shim, which is on by default in Deterministic mode.
- `QOH99_NP_PACING_REPLAY` enables the experiment that records the truth tick's limiter-gate verdicts and replays them for the replay tick.
- `QOH99_NP_MINIMAL_DET=1` restores only the four pacing scalars.
- `QOH99_NP_DOUBLE_REPLAY=1` replays each frame twice from the same restore to test self-consistency.
- `QOH99_NP_FPU_SHIM=1` opts in to saving and restoring the full x87 and SSE state (fxsave/fxrstor, 16-byte aligned) between truth and replay. The FPU control word is not in the saved memory, so a truth tick that leaves it changed makes the replay round differently. It is off by default.
- The canonical FPU control word is 0x027F: all exceptions masked, round to nearest, 53-bit precision.
- The native logical-input helper is not hooked: its first instruction is a call, which breaks a trampoline.

## Lifecycle tracing

Every native state or sub-state change is logged as one `[state]` line naming each changed field, in every mode. The line carries the wall time the previous state consumed. The scan is gated on the native tick counter, so a dispatcher polled hundreds of times per frame pays one load per poll. KO window accounting runs every tick; `[ko-window]` reports each window's frame count, wall time and stretch, which shows which outro stage costs the time.

## Log tags

Tags printed by the driver in normal sessions:

| Tag | Meaning |
| --- | --- |
| `[netplay]` | Session lifecycle: arm, GO, delay and rollback changes, terminals. `[netplay] TERMINAL` is a fault marker the test harness scans for; graceful ends do not print it. |
| `[hooks]`, `[host-image]`, `[iat]`, `[build_profile]` | Hook transaction, host-image gate, import patches, selected build profile. See [Hooks and patches](Hooks-and-Patches.md). |
| `[state]`, `[ko-window]`, `[lifecycle]`, `[flow]` | Native lifecycle transitions, KO window cost, dispatch-entry state, scene heartbeat. |
| `[ko-latch]`, `[ko-stuck]` | Both bodies of each slot at the KO, and a result stage held for more than 180 frames, with the state of every fighter. See [Diagnostics](Diagnostics.md#a-round-result-that-does-not-finish). |
| `[cadence]` | Why this frame rate: the window's wall clock split across the reasons an opportunity did not become a simulated frame, in permille, with an explicit unaccounted residue. `ran` is canonical frames, `want` is what 60.6 Hz gives, `presented` is frames drawn. `ran=62 presented=0` is a presentation freeze. |
| `[pacing-world]` | One-second world-domain pacing window. The harness parses this line to its end. The last three fields are `latePpm`, the lateness controller's output; `advQ8`, the measured advantage; and `skips`, the whole frames skipped in this session. |
| `[lateness-skip]` | A whole-frame skip started: `kind` is `slow` or `fast`, `frames` the frames requested, `advQ8` the advantage it was sized from, `waitedTicks` the ticks it waited for a resting stick. |
| `[lateness]` | Once a second in rollback gameplay: the pace mode, whether the advantage is valid, the advantage and both lateness values in 1/256 frame, and the lateness controller's output and integral in ppm. `updates=`, `held=` and `holds=` count, since the gameplay segment began, the controller updates, those with a valid advantage spent in a jump hold, and the holds started. Printed in both pace modes; the three counters move only in lateness mode. The remaining fields cover every controller update since the last row, because the leading ones are a single sample: `advRange=` and `ppmRange=` are minimum/mean/maximum, `ppmFlips=` is how often the output changed sign, `window=` is updates with a valid advantage over all updates. `dropped=` and `repaid=` count, since the game started, the frames lost to own hitches and the hidden frames that gave some back. |
| `[pacing-wait]` | Where the waiting went: number of 1 ms waits and what each really cost. Near 1500 us per wait is healthy; many milliseconds means the scheduler is not returning the thread on time. |
| `[pacing-present]`, `[presentation-wrapper]`, `[presentation-summary]`, `[pacing-publish-failures]`, `[pacing-ledger]` | Presented cadence, wrapper output counters, session presentation totals, publish failures by reason, the final once-per-process pacing ledger. |
| `[presentation-starved]` | Canonical frames advanced and nothing was drawn. |
| `[presentation-gate]` | A hidden tick saw no disposition query. |
| `[rollback-health-v1]` | Speculative depth (the real depth, never submitted minus contiguous), debt ledger, hidden new-forward work, freshness-qualified frame advantage, KO stage and exact-window flag. |
| `[rollback-stall-v1]`, `[rollback-adapter-hold-v1]` | Begin, reason change and end of a session stall or an adapter hold episode. |
| `[run-state]`, `[hold-episode]`, `[stall-cause]` | Wall-time residency per run state, emergency hold episodes, and the rollback window budget (transit, lead, headroom) at an emergency. |
| `[peer-pressure]` | The peer's reported state. `inFlight` is frames the peer says it produced that the local contiguous prefix has not reached: large while the peer advances means loss on the path; small while this side starves means the peer stopped producing. |
| `[input-production]` | Starvation spans and stalled-input production. |
| `[catchup-confirmed]` | Confirmed-lead catch-up, only in windows where it did something. A lead that stays high while frames do not climb means the machine cannot afford a hidden tick: read `costUs` and backoffs. |
| `[coverage-measured]`, `[work-budget]` | Measured coverage requirement and measured rollback cost. |
| `[rollback-balance]` | Balance controller action edges with every controller input. |
| `[frontend-delay]` | Frontend delay ramp steps. |
| `[progress-deadline]` | No canonical progress for 8 s (warning) or 20 s (end). |
| `[session-event]` | Session-event ladder stages. |
| `[rematch]`, `[rematch-canon]`, `[rematch-theater]`, `[rematch-offline]` | Rematch prompts: `[rematch-canon]` is the netplay prompt and `[rematch-offline]` the offline one. |
| `[winscreen-carry]`, `[charselect-input]`, `[netplay-input]`, `[input-net]`, `[input-stall]`, `[input-offline]`, `[input-v2]` | Input policy and diagnostics. |
| `[confirmed-components]`, `[confirmed-region]`, `[sync]` | Confirmed-state proof components, per-region hashes on a mismatch. |
| `[layout-dump]`, `[layout-region]`, `[layout-diagnostic]`, `[layout-audio]`, `[layout-config]`, `[assets]`, `[framedata]`, `[ai_script]`, `[pointer_region]` | Rollback layout registration and the layout fingerprint rendezvous. |
| `[spectator]`, `[spectator-source]`, `[spectator-sidecar]`, `[spectator-trace]` | Viewer driver, source seams, sidecar publication. See [Spectator playback](Spectator-Playback.md). |
| `[replay]`, `[recorder]` | File playback and recorder publication. |
| `[audio-v2]`, `[audio]`, `[audio-load]`, `[audio-play]`, `[audio-stop]`, `[audio-warmup]`, `[presentation]` | Audio hooks and presentation-only notices. |
| `[config]`, `[fcommand-policy]`, `[extra-fn]`, `[mode-controls]`, `[match-settings]`, `[config-provenance]`, `[training-config]` | Config protection and settings snapshots. |
| `[game-error]` | A line the game wrote to its own error file. |
| `[human-match]` | Game-wins tally and winner-slot cross-check. |
| `[native-hud]`, `[netplay-hud]`, `[offline-vs]`, `[palette]` | HUD ownership, overlay registration, offline scoreboard, palette confirm refusals. |
| `[test-automatch]`, `[test-delay]`, `[test-hook]`, `[frontend_press]` | Test drivers. |

Self-test tags are listed under Self-test mode. Format note: the frame counter is 64-bit; printing it with a 32-bit specifier misaligns every following argument on x86.

## Miscellaneous runtime rules

- The developer-poll neutralization setter is kept for IPC compatibility. Live network roles enforce it unconditionally; an older launcher cannot weaken it.
- One presentation slot is about 16.5 ms (60.6 Hz).

## Files

| File | Holds |
| --- | --- |
| [GameHooks.cpp](../src/GameHooks.cpp) | The dispatcher detours, the netplay, spectator, replay and self-test drivers, all native hook bodies, hook installation. |
| [GameHooks.h](../src/GameHooks.h) | Run modes, dispositions, the arm and configuration calls, the wrapper-facing pacing queries, the viewer status readout. |
| `game/NetplaySchedulePolicy.h`, `game/NetplayRunState.h`, `game/NetplayLifecyclePolicy.h` | Pure policy the driver executes. |
| `game/DirectBoot.*`, `game/DPlayTransport.*` | Deterministic boot and the player link. |
| `netplay/RematchPrompt.h`, `netplay/RematchTheater.h` | Rematch theater rules and the agreement machine type. |
| `game/NativeHudPolicy.h` | Native-HUD ownership policy. |

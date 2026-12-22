# Hooks and patches

The injected DLL changes the game in two ways: inline detours (MinHook) on byte-verified functions inside the game image, and patches of the game executable's own import slots for anything that lives in a system DLL. This page lists what is hooked and why, the order in which the set is installed, and the guards that refuse an unknown image. The code is in [GameHooks.cpp](../src/GameHooks.cpp). Behaviour behind the hooks is on [Game runtime](Game-Runtime.md).

Hooks are installed in both qualified builds. A site whose address is the same in both is named by a fixed constant; a site that moves between builds is looked up in the native-symbol table under the running build's column. See [Game builds and addresses](Game-Builds-and-Addresses.md).

## What is hooked

| Target | Why |
| --- | --- |
| Match dispatcher | The frame boundary. Every driver (netplay, spectator, replay, self-test, offline tick) runs from here. |
| Menu dispatcher, VS and character-select dispatcher | Netplay runs in every scene; input injection and the deterministic boot need them. |
| Logical read | Input injection for both slots. |
| Full input poll, input init, joystick presence probe, low-level joystick read | Managed input: neutralize native devices. |
| Raw keyboard poll | Canonical neutral poll on owned ticks; record and replay in self-test. |
| Limiter gate, its sibling entry, catch-up check | Fixed-step ownership of the frame gate. |
| RNG choke point | Draw counting, optional cosmetic redirect, Training critical-hit override. |
| Audio load, play, stop, status, unload, BGM command, init, shutdown; palette upload | Deterministic sound status and the audio journal. |
| Config save, FCommand parser | Keep session overrides out of the saved config; neutralize developer and pacing settings. |
| Error-file writer | Mirror the game's failure reasons into the session log. |
| Pre-transition commit barrier in the per-frame advance | Signature-guarded only; the rollback driver depends on its shape. |
| Native HUD emitters | Hide score, clock and, for Training and Replay, individual HUD elements. |
| Hitbox hooks (replay), Training seams | Installed by their own features. |
| Clock imports (timeGetTime, GetTickCount, QueryPerformanceCounter), WinMM joystick imports | Import-slot patches, not detours. |

## Install transaction

`installHooks(mode)` is one transaction. It runs while the game's main thread is still suspended by the launcher and before the runtime starts any SDL, network or audio worker. Mode Off installs nothing. The run mode is committed only at the end of a successful install, so earlier checks read launch flags instead.

### Mode classification

- Deterministic network mode: Netplay or Spectator.
- Replay mode: a deterministic consumer of a stored timeline. It shares the network modes' fixed-step and scene-hook needs but owns no socket, no player identity and no input worker. It has its own lane and does not inherit Observe's hook set.
- Deterministic timeline mode: network or replay.
- Explicit training: Observe with the training launch flag.
- Self-test or probe: SelfTest, or an unattended harness launch.
- Offline managed: Observe with a validated input configuration and not the spectator role. It uses the same input machinery as netplay (scene dispatch ticks and the logical-read override).
- Scene hooks are needed for deterministic timeline, offline managed and explicit training launches.

The native developer-key policy (force-disabled or respect the user's FCommand file) is computed here from the same facts and logged as `[mode-controls] nativeFKeys policy=...`.

### Step 1: validate the host image and every mandatory target

Nothing is created, queued or patched before this passes.

1. Host-image gate (`netVerifyHostImageOnce`). The launcher validates the game file by SHA-256, but the DLL can also be loaded directly. The gate hashes the actual process-image file, binds it to one exact generated identity, validates mapped-image metadata before any fixed-address access, and refuses profiles that lack hook qualification. The machine type must be 32-bit x86. The mapped image size must be sane and cover every fixed address the runtime writes. The COFF timestamp is logged only and never selects or rejects addresses. The log reports whether the detected profile may run, in two lines: one a person would be shown, one with the details.
2. For deterministic timeline modes: presentation clock preflight (QPC frequency, pace ticks, unhooked QPC reading).
3. For deterministic timeline modes: the single-owner pacing handoff from the ddraw wrapper. Training does not gate on the wrapper here, because the wrapper refuses device preparation before the game window exists. Training's provider registration is retried from its game-thread tick.
4. `MH_Initialize`.
5. Signature guards on the mandatory entry points (next section).

### Signature guards

The mandatory targets are control-flow boundaries, not best-effort instrumentation. Each is compared against expected prologue bytes before anything is patched.

| Site | Required when |
| --- | --- |
| Match dispatcher | Always |
| FCommand parser | Netplay or Spectator |
| Title dispatcher | Timeline modes or training |
| VS dispatcher | Timeline modes or training |
| Config save | Timeline modes or training |
| Full input poll | Timeline modes, self-test or probe, or interactive offline developer keys |
| Pre-transition commit barrier | Netplay with rollback above zero |

Rules:

- The hook targets sit at the same addresses in both admitted builds, and most hold identical bytes. Three differ only by a relative call whose callee moved between builds. Two of those are checked with 8-byte signatures that stop before the displacement. The FCommand parser and the full input poll signatures include the displacement, so they are per-build and are selected from the profile the registry admitted. A build that was never qualified cannot reach a signature.
- The full input poll site is verified only in modes that need it, so an offline or training run does not prove that a build can start netplay.
- The commit barrier guard exists because the rollback driver requires exact remote input whenever the pre-frame indicator reads 5, so the matchSub and lifetime commit that follows can never run speculatively.
- A mismatch names the site: label, profile, address, wanted bytes and found bytes in the `[hooks] mandatory dispatcher signature mismatch` line. The found-bytes dump is guarded against a zero address.
- The guards run before the managed-input detours are created, because those detours patch some of the same entry points the guards read.

### Step 2: create every game-image hook, enabling nothing

Creating a trampoline does not patch the target, so this phase cannot change behaviour and never freezes a thread. In order:

1. Native-HUD suppression detours. Created for every run mode, never mandatory.
2. Managed input suppression and bootstrap detours, for deterministic timeline modes. They are behaviour-gated on the validated launch configuration, so unmanaged runs keep the native input path through the same detours. Replay installs the same set, because it must never reach a DirectInput or WinMM device; it configures no worker behind them. With a managed configuration or in replay, all four guards (input init, presence probe, low-level joystick, full poll) are mandatory. Self-test, probe and interactive offline launches instead install only the developer-key edge guard on the full poll, which is mandatory for them.
3. The FCommand parser hook, for Netplay and Spectator only. It is installed before the game reaches the parser, so the debug window and native net mode are neutralized before either can create boot-time side effects. Replay, Observe, VS, free play and training never create it.
4. The match dispatcher hook. Created here, queued last.
5. The scene 1 and scene 3 dispatcher hooks, when scene hooks are needed.
6. The gameplay hook set (`installGameplayHooksOnce`), when scene hooks are needed or the launch is an unattended harness launch. The logical-read entry can be detoured before the game fills its binding table, because creating a trampoline does not execute the target. Creating it here makes the launcher's "ready" mean input routing and the fixed-step gate are committed. An unattended harness launch takes this path without getting scene hooks: its press driver needs only the logical-read wrap during the first character select, and its per-frame pulse rides the exported `qoh99np_boot_tick` render callback. The lazy call in self-test's boot validation stays as an idempotent backstop.
7. The explicit-training hook transaction, mandatory for training. Character select is unsafe without the qualified selector handoff seam: P2 could otherwise consume the physical P1 confirm later in the same selector loop. It is create-and-queue only.
8. In replay, the custom hitbox hooks.

### Step 3: apply the import-slot patches

The three clock interceptions are patches of the game's import slots, not code detours, and they are not in MinHook's queue. Each patch records its original target so a rollback can restore the image exactly. They are applied for deterministic timeline modes and for the self-test deterministic tick shim. Plain offline Observe patches nothing. Replay needs them because the game's per-frame effect emitters read the wall clock, so a recorded timeline only re-simulates identically under the same owned-thread synthetic clock netplay uses. Failure is fatal for timeline modes.

### Step 4: verify the created set, then one apply

1. Completeness check, when scene hooks are needed:
   - Netplay and Spectator: input read, pace bracket, poll, clock, config save, FCommand policy, and the playback side-effect hooks (palette and audio).
   - Replay: the same without the FCommand policy.
   - Offline managed: only the input read hook. Training additionally needs config save and sound stop.
2. Queue the dispatchers last, so the whole set becomes visible atomically. A partial scene set would route one client differently from the other.
3. `MH_ApplyQueued`, once. This is the single global thread freeze of startup. On failure the MinHook status is logged verbatim with the elapsed time, so a thread-suspension failure under a compatibility layer can be told from a memory or protection failure.
4. Commit the run mode and log `[hooks] ONE queued transaction applied`.

### Rollback of a failed transaction

Any failure after `MH_Initialize` calls `rollbackHookTransaction`: every patched import slot is restored and `MH_Uninitialize` disables and removes every created hook in one internal freeze and frees the trampolines. `MH_RemoveHook` does not accept the all-hooks constant. The game then resumes on a byte-identical image. Network state is disarmed and `installHooks` returns false.

## Per-build prologue signatures

Most hook targets hold byte-identical code in both qualified builds, so one signature verifies both. A few do not. In each case the signature window covers a relative call whose callee did not move between builds while the call site moved by 0x20 in December, so the displacement bytes differ by exactly 0x20.

- Both windows are written out in full, transcribed from the executables. They are not derived by patching the displacement.
- The profile-resolved targets need the same care as the literal ones. The presence probe and the full poll both shift with the profile and carry such a displacement.
- A mismatch on a mandatory target refuses the install as an unsupported game build.
- `test_build_signatures.cpp` checks every signature against both images. See [Testing](Testing.md).

## Import-table patches

Detours are used only for byte-verified functions inside the known game image. Anything intercepted from a system DLL (clock, WinMM joystick, and similar) is patched through the game's own import address table, parsed once by the bounded parser in `src/platform/PeImage.cpp` (see [Platform](Platform.md)). System DLL code is never overwritten: under a compatibility layer those bytes may be relay thunks or forwarders and are shared with every module.

- Every patch is recorded. A failed startup restores every slot, newest first, before the game's main thread resumes.
- An ordinal import, an unbound slot, a forwarder or a protection failure fails closed with a specific log line. It never falls back to a code detour.

### Clock imports

The three clock interceptions (timeGetTime, GetTickCount, QueryPerformanceCounter) patch the game executable's import slots. They are not inline hooks on the system functions. Inline hooks overwrite code shared by every module in the process, and under Wine that code can be a relay thunk. Slot patches intercept only the game's calls; this DLL, the ddraw wrapper, SDL and the compatibility layer keep the real clock. See [Platform](Platform.md).

- Each import is resolved and validated by name. If any of the three fails, nothing is installed by another mechanism; the install rolls back and the launch is refused for modes that need a deterministic clock.
- The pass-through target is the original imported address captured by the patch. A direct call exists only as a defensive floor.
- The patches are applied as step 3 of the single hook transaction.

## The logical-read wrap

The game's logical-read function is wrapped instead of calling the lower-level reader from the frame hook, which faults. Creating the trampoline does not execute the target, so the wrap is committed inside `installHooks` while the main thread is still suspended by the launcher, for netplay, replay, training, managed offline and unattended harness launches alike. A lazy install call remains in the self-test boot validation as an idempotent backstop. The wrap's dispatch order is described under "Input injection" on [Game runtime](Game-Runtime.md).

## Presentation isolation

The palette upload is a DirectDraw operation, not a sound call. Every unique tick must execute it, including hidden catch-up ticks. The DirectSound start, stop and status functions are different: status exposes wall-clock playback state to game logic, so the simulation-facing answer is driven by a deterministic frame clock. See [Audio](Audio.md).

The logical-read function is resolved from the active build profile and its prologue is verified. The wrap is required for netplay (both players' input is served through it), offline controller players, replay (stored masks are installed for the whole tick) and unattended harness launches (the frontend press driver needs it from the first character select). Elsewhere it is opt-in through the environment.

## Managed input suppression hooks

In managed roles (see [Game runtime](Game-Runtime.md)) the game's native input is replaced:

- Native input init: replaced by the managed bootstrap.
- The startup joystick-presence probe (profile-selected address): returns neutral.
- The low-level per-device joystick read: returns neutral without an OS call. Defense in depth, because the extra-function path can reach it outside the full poll.
- The full physical poll (profile-selected address): commits neutral native state and returns. Player actions come from the injected masks.
- The WinMM joystick imports of the game executable are stubbed through its import table. These are optional: a build that does not import an entry has nothing to neutralize.

The full-poll detour has three separate jobs, and is installable on its own so diagnostic roles do not inherit the wider suppression:

- managed network and replay roles: replace the poll with neutral state;
- self-test and probe roles: keep the ordinary poll and clear only the native developer-key edges after it;
- allowlisted offline VS and free-play roles: keep the ordinary poll and mirror the managed F2 to F9, F12 and Delete state before the game's scanners run.

## Pacing gate hooks

The game's limiter gate, its sibling entry and the catch-up check are ordinary verified inline hooks in the game image. The lower-level clock helpers are reachable only through the gate, so these brackets cover every limiter clock read.

- They are installed before the suspended main thread resumes, so startup readiness is transactional. They take ownership only around a driver-approved simulation call; ordinary game initialization uses the original functions.
- In deterministic self-test they exclude limiter reads from the clock shim and freeze pacing in replay ticks.
- In netplay and replay the frame gate is the pacing gate. No clock shim is installed there.
- The self-test pacing record and replay hook is opt-in.

The limiter gate is the game's wall-clock frame limiter check, called before each advance. It is a pure clock read with no gameplay side effects, and the pacing state it updates is not hashed. The runtime hooks it so that a controlled tick advances exactly one simulation frame. In self-test it can also record the truth tick's verdicts and replay them.

The native logical-input helper is not hooked: its first instruction is a call, which breaks a trampoline.

## RNG choke point

Every RNG draw in the game goes through one function; the seeds are referenced nowhere else and there is no inlined generator. The hook address comes from the selected build profile and its prologue is verified before it is detoured. An unverified RNG detour makes every draw wrong at once.

The hook provides draw counting per call site and an optional redirect of whitelisted cosmetic call sites to a private LCG, recorded per frame and replayed. The redirect does not use the game's own cosmetic selector, because the cosmetic seed feeds gameplay-affecting AI decisions.

No call site is whitelisted by default. The script interpreter and its handler family are the per-character COM AI engine; their draws are gameplay RNG, and their divergence is handled by saving AI state. The whitelist is for call sites proven write-cosmetic-only.

Training shares this hook. Two inline hooks on one target are not possible, and the cosmetic path may already own it. Training installs it on demand, because the main install has already run when Training qualifies its seams; the installer is idempotent and uses the same prologue check. It does not stamp the cosmetic path's frame-thread variable. The critical-hit override gates on the clock thread, which is pinned from the real frame dispatcher.

Inside the hook the Training override runs first and, when armed, owns the draw completely: it calls the original exactly once and only changes the verdict of the one draw the damage scaler makes. It never skips a draw, never makes another and never redirects. The override is active only inside the damage scaler's own call on the game thread. The cosmetic path does not call the original when it redirects, so mixing the two would either draw twice or shift the stream.

## Audio hooks

| Role | Why hooked |
| --- | --- |
| load a WAV into a buffer | canonical load result, deferred native load, catalog binding |
| play base / duplicate | virtual clock, journal capture |
| stop | virtual clock, journal capture |
| status | answered from the virtual frame clock |
| unload a buffer | canonical return value, volume cache invalidation |
| BGM command | boundary guard for owned gameplay commands |
| audio shutdown | invalidate physical tokens; never run from historical work |
| audio init | observation; schedules one volume reconcile; silent warm-up |
| palette upload | always executed; only the availability result is presentation state |

Behaviour is described under "Audio integration" in [Game runtime](Game-Runtime.md) and in [Audio](Audio.md).

## Native HUD draw hooks

These hide parts of the game's own HUD. They write only the cosmetic render blocks and frame-local descriptor lists, never gameplay state, so they cannot enter a state hash and peers may differ. They are outside the mandatory hook set: a cosmetic preference must never abort startup. Every one is fail-open: a prologue mismatch or a failed hook leaves that element visible.

Legacy path (every mode):

- The per-side SCORE row emitter, called twice per match tick with the return value discarded. Skipping one call hides one side's row. The draw list head is zeroed every frame, so a skipped emit leaves nothing stale linked.
- The bottom-centre TIME emitter. The match clock itself is advanced elsewhere, so it keeps running; only drawing stops.

These two have their own installer, separate from the gameplay hook installer, so they can be armed in Observe mode without pulling in the gameplay, input and audio hooks. It is idempotent and creates a hook only when its flag is set.

Modular path (offline Training and Replay only; see `game/NativeHudPolicy.h`). Outside those two owners the modular masks are not consulted, so versus, netplay and spectator views are unaffected. The detours are installed whenever a launch can become Training or Replay, so an element that started visible can be hidden live.

Pure producers, hidden by skipping the call:

- Guard gauges: both in one call. Skipped only when neither side wants either layer.
- Portrait and the three life layers, one call per side. The group is hidden together or not at all. The destination block identifies the on-screen side, because team mode alternates which fighter fills it. An unrecognized destination stays visible.
- Character names, one call per side. Indexes 0 and 2 are the left team, 1 and 4 the right. Any other index stays visible.
- Round-win markers, one call per side.

Stateful producers, hidden by the descriptor transaction:

- The EX gauge. It also advances the EX spend transaction, so the original always runs.
- The combo readout. It advances the display lifetime and scaling.
- The generic descriptor emitter. Only two callsites are filtered, identified by their descriptor table: the FPS readout and the top round timer. Its return value is consumed elsewhere, so it must run.

### The descriptor transaction

HUD descriptors are bump-allocated from the cosmetic arena and pushed onto one list. The complete record of what a call emitted is the pair (allocator count, list head). The transaction captures the pair, runs the original in full, then restores the pair. The nodes the call linked are unlinked and their slots freed.

- The head restore is unconditional. It does not depend on a counter having moved: the EX gauge pushes five nodes, of which only one is bump-allocated; the rest are pre-allocated arrays linked without touching a counter.
- Two per-frame bump allocators are rewound (glyph and sprite). Counters only ever go back to where they were.
- The list head is reached through a pointer variable. The head lives at the address that variable points to plus 4, not at the variable's own address plus 4.
- If the arena or the list is not seeded yet, the transaction does nothing and the element stays visible.

The four pure-producer prologues are byte-identical in both qualified builds; all four sit below the address where the December build's code shift starts.

## Game error journal hook

The game's error-file writer is hooked observe-only to mirror each line into the session log.

## Config, parser and other verified hooks

- Config save: mandatory in netplay, spectator, replay and offline-managed roles. It scopes session overrides and rewritten bindings out of the saved file.
- FCommand parser: post-call policy described in Game-Runtime.
- Raw keyboard poll: record and replay in self-test; a canonical neutral poll for simulation-owned ticks.
- Three diagnostic hooks exist only when their trace switch is set.

Audio environment configuration is read before the audio hooks install, because one flag gates four extra detours. The read is idempotent and is also called from the rollback-init path. Input and presentation-isolation hooks install once.

Each target's expected prologue bytes are checked before a hook is created.

## Native bugfix hooks

- **Attack-box lookup guard (both builds):** checks for negative attack-record indices or missing attack-record tables before calling the native box lookup, preventing out-of-bounds reads on Multi and HM-12 explosion objects.
- **Mizuho off-body KO swap guard (November build only):** matches the December rule for forcing the partner swap on lethal off-body reactions so the match-end pose wait does not softlock.

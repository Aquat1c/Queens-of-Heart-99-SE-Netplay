# Input

This page covers `src/input`: the action codec, binding profiles, the compiler, the runtime evaluator, the device workers, device identity, the caster's binding capture, mode controls, the session-event state machine, and the input viewer contract.

This page names native functions only where the code depends on their behaviour.

## Overview

The caster owns device selection, rebinding and preview. The injected DLL owns runtime service. The two never hold the same device at once: the caster closes its preview and releases SDL before every launch.

The data path for a managed (network) session is:

1. The player edits a profile in the caster. It is stored in `qoh99caster-controls.json`.
2. The compiler turns the selected profile into an `InputLaunchConfig`: bounded, pointer-free, immutable.
3. The config crosses the launch pipe inside the IPC block (see [IPC](IPC.md)).
4. In the game process, a keyboard worker and a controller worker poll devices on their own threads and publish snapshots.
5. Once per forward physical capture, the game thread reads the snapshots and runs the evaluator. The result is one canonical action mask.
6. The hook layer hands that mask to the game in place of its native input read.

None of the evaluator state is rollback savestate. Replay and rollback resimulation never call the evaluator or touch a device.

## Action model

[InputActions.h](../src/input/InputActions.h) is the one home for the eight fighter actions and the conversions between mask layouts. No other code may duplicate the bit conversion.

The eight actions, in the game's native action-table order: Up, Down, Left, Right, A (light), B (medium), C (strong), D (stand).

Two layouts exist:

| Layout | Buttons | Directions | Valid mask |
|---|---|---|---|
| Native logical | bits 0..3 (A, B, C, D) | bits 16..19 (Up `0x10000`, Down `0x20000`, Left `0x40000`, Right `0x80000`) | `0xF000F` |
| Compact wire | bits 0..3 | bits 8..11 | exactly `0x0F0F` |

Rules:

- Unknown bits are never controller input. IPC, player wire, spectator and archive boundaries reject a value with bits outside `0x0F0F`. They never mask it into something that looks valid.
- Typed local construction (native logical to compact) may drop unknown logical bits, because that value cannot have come from a validated boundary.
- Compact to native logical requires a canonical input. Boundary code calls `isCanonicalFightInput()` first.
- The round trip is the identity on the whole valid domain (256 combinations).

Facing: when facing is 1 the game swaps horizontal directions. It tests Right first and clears both horizontal bits, so simultaneous Left+Right becomes Left. Simultaneous Up+Down stays simultaneous. The device layer never applies facing; the helper exists for tests and the model.

## Profiles and the controls file

[InputProfile.h](../src/input/InputProfile.h) and [InputProfile.cpp](../src/input/InputProfile.cpp) hold the user-level schema and a strict JSON codec.

A profile holds, per fighter action, a list of binding tokens. A token is a keyboard scan code or a controller button, axis or hat. Axis bindings carry a press threshold (default 0.50) and a release threshold (default 0.35). A profile also holds the selected device identity, the SDL mapping identity for semantic bindings, the SOCD policy and `probeBackend`.

The controls file holds all profiles plus:

- `activeProfileId`: the player 1 profile. It is the legacy single-active id, so older files load unchanged.
- Profile ids for players 2..4 (offline local play). An empty string means not configured. Index 0 mirrors `activeProfileId`.
- The global mode controls (see below). Sparse action values are indexed directly, so an explicitly empty entry stays unbound.

Codec rules:

- Explicit schema version, bounded strings and arrays, duplicate keys rejected, unknown fields rejected, trailing content rejected.
- Numbers are integers only. Fractions and exponents do not parse, so NaN and infinity cannot enter a threshold.
- Serialization is canonical: stable field order, ASCII. A canonical file round-trips byte-exactly. `\u` escapes, including surrogate pairs, are valid input; the writer emits UTF-8.
- 64-bit values (path fingerprint, serial hash) are written as a 1..16-digit hex string. An integer form goes negative for high-bit hashes and the reader then rejects its own output.
- The default profile is the game's player 1 keyboard defaults: arrows and Z X C V.

Traps in the codec:

- Every key the writer can emit must be in the parser's key list. The parser rejects the whole file on an unknown key, so a field added only to the writer makes the caster refuse its own file and fall back to keyboard defaults. A round-trip test only covers an optional field if the test sets it.
- `digitalOnly` in the binding reader means the JSON shape cannot carry an axis (the legacy `sessionControls` block). It does not mean "mode control". Mode controls are read with the full shape and then checked by `validModeControlBinding`.
- Schema 2 files written before takeover, replay collision display and the online return-to-select control get defaults for those names once. After a save, an explicit `[]` stays unbound.
- Schema 1 profiles could carry different per-player copies of a control. The format has no provenance, so the parser records a one-time unresolved choice instead of picking a winner.
- The serial is stored as a hash only. SDL exposes the plaintext only from an opened device, and a hardware identifier does not belong in a settings file. The hash is enough to match.

### Raw index space

`probeBackend` records which backend's index space the raw tokens belong to: `"sdl"`, `"dinput8"`, or `""` for a profile written before the field existed.

Raw button, axis and hat tokens are positions in what the capturing backend enumerated. The two backends do not number alike. SDL has dedicated drivers for first-party pads (DualSense, DualShock 4, Switch Pro, Xbox) that renumber the device into SDL's gamepad order. DirectInput reports the native HID order. For generic sticks and adapter boxes SDL falls back to a DirectInput-shaped enumeration and the two agree. So a raw profile must say which space it was captured in, and the runtime must reproduce that space.

## The compiler

[InputCompiler.h](../src/input/InputCompiler.h) and [InputCompiler.cpp](../src/input/InputCompiler.cpp) compile a profile into an `InputLaunchConfig` and the mode controls into a `CompiledModeControlsV1`.

[InputLaunchConfig.h](../src/input/InputLaunchConfig.h) defines the compiled form. It contains only bounded plain data: source mode, keyboard bindings, a deduplicated controller probe table, fixed-point thresholds and calibration, SOCD and focus policy, the device matcher, the mapping identity, the raw probe backend and a diagnostics-only profile hash. It carries no JSON, pointers, callbacks, SDL handles, live instance ids or peer-visible device details.

Limits:

| Constant | Value |
|---|---|
| `kMaxControllerProbes` | 32 |
| `kMaxBindingsPerAction` | 4 |
| `kMaxKeyboardBindings` | 96 |
| `kMaxModeControlBindings` | 96 |
| `kMaxMappingStringLength` | 1024 |
| `kAxisScale` | 32767 |

What the compiler does:

- Interns each (kind, token) pair once into the probe table. Fighter and mode-control predicates share the table. Overflow fails compilation before launch; the frame path never grows.
- Applies default axis calibration from SDL's documented ranges.
- Requires at least one binding for every fighter action of a player.
- Rejects one physical predicate naming two fighter actions.
- Rejects a physical predicate shared between a fighter action and a mode control, and between mode controls whose domains overlap.
- Treats the authored mode-control table as untrusted. Wrapper and replay rows are not sent to the DLL, but their hard conflicts still stop the launch.
- Emits the device matcher and mapping identity when controller probes exist. Semantic bindings do not compile without a mapping identity; raw profiles must not carry one.
- Uses the plaintext serial when one was supplied, otherwise the hash the picker probed. Both paths use `identityStringHash`, so the caster and the DLL agree.
- Validates the result with `validateInputLaunchConfig` before returning it. The DLL runs the same validator before it signals readiness.

A spectator compiles to the empty no-authority payload: no fighter bindings, no probes, no device matcher, no workers. A player-authority config fails the spectator validator.

Controller mode-control bindings use the selected profile's device. They are omitted from the compiled payload when no device is selected, or when their token namespace (raw or SDL) does not match the profile. This is why the shipped defaults, which bind Start to "open the overlay menu on a pad", still compile on a machine with no controller. The binding stays in the file and compiles once a device is selected.

Wrapper and replay mode controls are evaluated by `ddraw.dll`. Their keyboard rows are kept out of the DLL block, so the injected runtime never becomes a second producer for the same key.

### Probe kinds and backend choice

A probe is one of: `GamepadButton`, `GamepadAxis` (SDL standardized tokens), `RawButton`, `RawAxis`, `RawHat` (zero-based indexes). Hat directions use the SDL hat bit layout: up 1, right 2, down 4, left 8.

The caster and the game choose their controller backend independently, and SDL can initialize in one process and not the other. The compiled probes decide what the game needs:

- Semantic tokens need SDL. DirectInput8 would read the same token as a raw index and bind the wrong controls without any error.
- Raw tokens captured under SDL need SDL.
- Raw tokens captured under DirectInput8 do not need SDL and must not initialize it.
- A legacy profile with an unknown raw backend prefers SDL and otherwise uses DirectInput8.
- An empty probe set never demands SDL.

Triggers are the SDL gamepad axes 4 (left) and 5 (right). They are unipolar: they rest at one extreme. Every other axis is a stick and rests at centre. `probeAxisIsAnalogTrigger` is the single definition, so the compiler and the mode-control validator cannot disagree. A raw axis index says nothing about resting position, so it always counts as a stick.

## The evaluator

[BindingEvaluator.h](../src/input/BindingEvaluator.h) and [BindingEvaluator.cpp](../src/input/BindingEvaluator.cpp) turn snapshots into one action mask. The code is pure: no devices, clocks, threads or allocation. The DLL calls `evaluate()` exactly once per forward physical capture. The caster preview links the same code, so both produce identical results from identical snapshots.

`evaluate()` is the only thing that advances this state: per-direction axis latches, per-source rearm gates, focus-edge serial requirements and the cross-source last-input memory.

### Axis normalization

Integer only.

- Bipolar: requires minimum < centre < maximum. The raw value is clamped. Both calibrated extremes map to ±32767, so SDL's -32768 asymmetry never reaches a later negation. Then inversion, polarity selection and the deadzone.
- Unipolar (trigger): requires minimum < maximum. Positive polarity only.
- The deadzone is zero-only: at or below it the value becomes 0; above it the value is unchanged.
- Invalid calibration returns 0. The compiler rejects it before launch.

An axis binding activates at its press threshold and deactivates at its release threshold, which must be lower. A direct reversal (full positive to full negative in one step) switches direction without a centred frame.

### The per-source rearm gate

Each source (keyboard, controller) has a gate:

```
Disconnected -> AwaitNeutral -> NeutralSettle -> Armed
```

- Disconnected to AwaitNeutral: the source is healthy and its sample serial has advanced past any focus edge.
- AwaitNeutral to NeutralSettle: two consecutive physically neutral captures.
- NeutralSettle to Armed: one more emitted-neutral frame.
- An unhealthy sample, a generation change or a focus loss returns the gate to Disconnected.

"Physically neutral" is judged before SOCD: no healthy configured source holds any fighter predicate. Left+Right held under the Neutral SOCD policy is not physical neutrality. A missing or stale source neither proves nor blocks neutrality; its own gate just stays closed.

The gate exists so that a button held across a reconnect or a focus regain does not fire as a fresh press. After a focus edge, neutral observations count only once the source publishes a later complete sample; older publications cannot count.

A generation change resets the source's latches before any mask is read, so stale hysteresis cannot leak across a reconnect. A source reset also clears the cross-source last-input winners. A disarmed source observes neutrality but does not accumulate latch state.

### Stall hold

A source reads as unhealthy when its newest sample is older than the staleness threshold (100 ms, set by the caller). A brief stall is not an unplug:

- If the source was Armed, is unhealthy with the same generation, and has been quiet for fewer than `kSourceStallHoldEvaluations` (30 evaluations, about half a second at 60 Hz), it keeps emitting the last mask it produced and stays Armed. A held input has no 1-0-1 transition, so recovery produces no phantom edge.
- A stalled source's gate is held, not stepped.
- Each stall gets the full allowance again.
- A stall that outlives the bound becomes Disconnected. A pad that is really gone must not hold a direction forever.
- A new generation is a real reconnect and takes the full neutral rearm.
- Focus loss is not a stall and takes the full neutral rearm. The player may have been typing into another window.

Without the hold, one USB or scheduler hiccup mid-match makes the pad dead until the player releases everything, which a guarding or charging player does not do.

The evaluation result reports whether a stall is currently being carried, for logs.

### SOCD

SOCD is applied once, across sources, on the merged mask.

| Policy | Behaviour |
|---|---|
| Native | preserves simultaneous opposites (the game's keyboard behaviour) |
| Neutral | clears both opposing directions |
| LastInput | keeps the later press edge; a same-frame tie with no prior winner is neutral |
| UpPriority | vertical only: Up+Down gives Up; horizontal falls back to Native |

LastInput order is based only on unique canonical capture opportunities.

### Mode-control bindings on axes

A mode control may be bound to an analog trigger and never to a stick. A trigger is a button with travel. A stick drifts, and a drifting stick bound to "load state" fires unattended. The rule is stated once and enforced at each layer:

- `validModeControlBinding` (policy) accepts only standardized L2/R2 tokens.
- `validateCompiledModeControls` accepts a `ProbeAxis` only when its calibration is unipolar. A bipolar calibration would be read by `axisBindingHeld` and never fire, so it is refused instead of stored.
- `axisBindingHeld` thresholds the trigger with press/release hysteresis and returns false for a bipolar axis.

All layers must agree. If one refuses what another accepts, the Controls page stores a binding and then cannot save or reload the file.

## Workers and snapshots

[InputWorkers.h](../src/input/InputWorkers.h) and [InputWorkers.cpp](../src/input/InputWorkers.cpp) run one keyboard worker and one controller worker.

Worker rules:

- Each worker is a wall-clock service at a 4 ms interval (250 Hz target), waitable and event driven, at below-normal priority.
- The next deadline is rebased to current time, so a slow update never causes a catch-up burst.
- The heartbeat advances only on a complete successful poll, including one with zero transitions. A wakeup, a failed update or a scan attempt does not refresh freshness.
- A fresh acquisition is a new generation.
- Hotplug notification is coalesced: a producer may only set a flag and signal the wake event. It does no SDL, DirectInput or identity work.
- Discovery of a missing device is rate limited with a bounded backoff: 0, 250, 500, 1000 ms.
- The game thread never joins a worker during play. Shutdown signals asynchronously and joins with a bounded deadline only after simulation ownership ends. A worker stuck in a vendor call is leaked for process teardown to reclaim. The code under it is never unloaded.
- Backends are injectable so tests can block or fault every operation.

Controller worker states that are not "serving a device" are published for diagnostics only (`ControllerAttachState`): backend init refused, no match, ambiguous, open or mapping verification failed, layout changed. Nothing in the capture path reads this.

- Ambiguous (two indistinguishable candidates): the worker stays neutral while both are present and re-evaluates on every discovery pass. It is not latched, because SDL's own start-up enumeration can briefly expose one pad twice.
- Layout changed (the mapping changed under an open device): this invalidates the compiled bindings. It is the only permanent state in the worker. Discovery stops until relaunch.
- The worker logs the enumeration it sees on the first pass and whenever the answer changes. This is the game process's view, which can differ from the caster's.

### Snapshot publication

[InputSnapshots.h](../src/input/InputSnapshots.h) implements a two-slot, single-reader hazard publication. It is not a seqlock: a seqlock over non-atomic fields is a data race.

- The writer never touches the slot the reader hazards. If the reader currently hazards the inactive slot, the writer skips this publish and retries on its next cadence. It never waits.
- The reader publishes its hazard, then revalidates the active index. It retries at most `kSnapshotReaderRetryCap` (4) times. On failure the caller emits neutral for that source and enters the rearm gate.
- Both slots are initialized to a complete typed "pending" value before any reader exists. Zero bytes never mean pending.
- Snapshot status is one of: pending, complete poll published, disconnected or identity unresolved, backend fault.
- `sampleTickMs` is the low 32 bits of a monotonic millisecond clock. Freshness is the modular unsigned age `now - sampleTickMs`, with thresholds below 2^31. `sampleSerial` wraps and is used only for equality tests.
- The focus word packs the active bit in bit 0 and a generation in bits 1..31.

### Keyboard backend

[DirectInput8KeyboardBackend.cpp](../src/input/DirectInput8KeyboardBackend.cpp) creates its own DirectInput8 system-keyboard device on the worker thread with background, non-exclusive cooperative flags. The worker polls through focus changes; the separate game-window focus gate decides whether a capture may use the state. `DIERR_INPUTLOST` and `DIERR_NOTACQUIRED` reacquire. A persistent failure faults the slot, so a stalled HID call never reaches the game thread.

[KeyboardScanCodec.h](../src/input/KeyboardScanCodec.h) and [KeyboardScanCodec.cpp](../src/input/KeyboardScanCodec.cpp) map a Raw Input make code plus E0/E1 flags to the DIK byte the profile stores. The identity is a physical scan code, never a layout-dependent character.

- Plain set-1 make codes are the DIK value for the base range.
- Extended (E0) keys map through a table: numpad Enter, right Ctrl, numpad `/`, PrintScreen, right Alt, the navigation cluster, the arrows, the Windows and Menu keys. Left and right modifiers stay distinct, and numpad keys stay distinct from extended navigation keys.
- The only supported E1 sequence is Pause (E1 1D 45). Any other E1 fragment is rejected.
- PrintScreen's fake-shift prefix (E0 2A) is not a key and is rejected. The real PrintScreen make (E0 37) is a key.
- Unknown extended keys and out-of-range codes are rejected, not guessed.

### Controller backends

Two backends implement `IControllerBackend`.

[SdlControllerBackend.cpp](../src/input/SdlControllerBackend.cpp) is built only when the pinned SDL3 x86 artifact is configured (`QOH99_SDL3_DIR`, defining `QOH99_WITH_SDL3`).

- It uses only worker-safe calls: update, enumerate, open, read, close. Joystick and gamepad event streams stay disabled and nothing pumps events.
- A device opens one of three ways, and the log records which:
  1. The profile carries a mapping: it is applied per instance with `SDL_SetGamepadMapping` before the mapped open. `SDL_AddGamepadMapping` is never called, because it would change every device of that model for the whole process.
  2. No profile mapping but SDL's database knows the device: it opens in semantic mode and the database mapping becomes the recorded layout identity.
  3. Raw: the device is driven positionally. This is the normal path for an arcade stick or a custom board. `bindRaw` forces this path even when SDL knows a layout.
- SDL does not hand back the mapping string that was set. `SDL_GetGamepadMapping` regenerates one from SDL's binding table: different order, normalized GUID, added `platform:` and `crc:` fields. A read-back can therefore answer only "does SDL have a mapping for this device". It is never evidence that the mapping is wrong. Byte-comparing it with the sent text refuses working pads.
- `mappingUnchanged()` compares SDL's text at open against SDL's text now. Comparing against the sent text would report a change on every check, and the worker latches that for the life of the process. Both strings are logged when it reports a change.
- The serial is exposed only from an opened device. A bounded temporary raw open, read and close resolves it for unopened devices. The same probe reports whether the device opens at all and how many axes, buttons and hats it has. It uses `SDL_OpenJoystick` even for mapped devices, because a raw open works for both kinds.
- Device names are sanitized and bounded before they reach logs or UI.
- The path fingerprint is qualified by the pinned SDL version plus the path text. The caster computes the same qualification.

[DirectInput8ControllerBackend.cpp](../src/input/DirectInput8ControllerBackend.cpp) has no external dependency.

- It serves buttons, signed axes and POV hats on any enumerable HID controller. Identity comes from the product GUID and the VID/PID embedded in it.
- Xbox-class pads report both triggers on one combined axis under DirectInput, so the triggers cancel each other. Separated triggers and standardized labels need the SDL backend.
- Axes are normalized to the signed range the calibration defaults assume. A POV (hundredths of a degree, clockwise from up, centred = 0xFFFF) is converted to the hat bitmask, which yields two bits for a diagonal.
- The instance GUID distinguishes two identical pads on one machine. It maps onto the path fingerprint.
- Enumeration fills the axis, button and hat counts with a bounded create, query and release. The caster's picker refuses a device that reports no controls, so leaving them at zero makes every controller unusable.
- `SetCooperativeLevel` needs a top-level window. The backend resolves one in this order: the caller's handle, the console window, the foreground window, a hidden zero-size window it creates. Only the last is destroyed on shutdown. A message-only window does not work: DirectInput rejects it. A window that went away is re-resolved.
- The device is opened background and non-exclusive.
- `DIERR_OTHERAPPHASPRIO` at acquire is logged but is not an open failure. Another process holds the device exclusively, usually Steam Input. Background non-exclusive access can acquire later and `poll()` re-acquires.

### SDL lifecycle

[SdlLifecycle.h](../src/input/SdlLifecycle.h) and [SdlLifecycle.cpp](../src/input/SdlLifecycle.cpp) own SDL init and quit.

- `SDL_InitSubSystem` is main-thread-only and `SDL_QuitSubSystem` is not thread safe. So the subsystem lifecycle runs on the game's window thread, in the guarded native input-init hook and its teardown. The worker never does it, and neither does a replay stack.
- SDL3 is delay loaded. Touching an SDL symbol before the load probe succeeds terminates the process. A missing or blocked `SDL3.dll` degrades to the DirectInput8 backend. A keyboard-only player must still launch. The load failure reason is logged once (126 = file not found, 5 = access denied).
- The module initializes only its own gamepad-subsystem reference, with event streams disabled. It refuses a process whose joystick or gamepad subsystem was already initialized by another owner. Teardown releases only what bootstrap acquired and never calls process-global `SDL_Quit`.
- SDL's own raw-input detection thread is pinned on, so hotplug detection does not depend on an event pump.
- One process-wide lock guards init and quit. The warm-up state has its own lock, so waiting for warm-up never holds the lock the warm-up needs.
- `sdlWarmupAsync()` preloads the DLL on a background thread (plain `LoadLibrary`, no SDL calls). `sdlWaitForWarmup()` blocks until it finishes. `sdlReleaseForLaunch()` waits for any preload and then tears down; every launch calls it. If the thread cannot be created, the later bootstrap just does the load itself.
- These entry points exist in every build. Without the SDL artifact they are no-ops and `controllerBackendName()` reports the DirectInput8 fallback.
- `createControllerBackend()` returns SDL when it is present and bootstrapped, otherwise DirectInput8. Callers ask whether the backend answers standardized probes before they start a worker.

## Device identity

[DeviceIdentity.h](../src/input/DeviceIdentity.h) and [DeviceIdentity.cpp](../src/input/DeviceIdentity.cpp) decide which connected candidate a compiled matcher names. The code is pure; candidates come from the worker's enumeration.

Resolution order:

1. Exact serial hash, when the backend exposes one. Two candidates with the same serial are ambiguous. If the serial was recorded but no candidate exposes one now, resolution falls through.
2. Exact path fingerprint, paired with the physical class only (vendor, product, and version when both sides state one).
3. GUID + VID + PID + version + normalized name, only when exactly one candidate matches.
4. VID + PID alone, only when exactly one candidate carries the pair.

Rules:

- Enumeration order never breaks a tie.
- SDL instance ids are live handles and never enter identity.
- Two indistinguishable candidates are ambiguous. The launch is rejected, and a selected device that disconnects never fails over to the other identical pad.
- No candidates is "pending neutral", not a fault.
- The physical class is vendor and product. GUID and name are properties of the enumeration backend: SDL builds part of the GUID from a CRC of the name, and the same pad can enumerate under different names. This is why tier 2 does not require GUID or name, and why tier 4 exists: a profile captured through SDL and resolved through DirectInput8 agrees on nothing but VID/PID.
- A zero version on either side means "not stated", not a mismatch. A version both sides state and disagree on is a different device.
- A path fingerprint alone is never enough. A different pad in the same port must not inherit the bindings.
- An all-zero VID/PID pair is not an identity.
- The result records which tier decided. It is diagnostic only.
- Capability counts (axes, buttons, hats, whether SDL has a mapping, whether a probe open succeeded) are description, never identity. A firmware update that changes a button count does not make a different controller.

Recognized device families, used for reporting only (they never change selection):

- Valve virtual controllers. Steam Input takes a pad exclusively and republishes a synthetic one. The real stick then stops opening, and a profile captured before Steam started matches nothing. An unknown Valve product still counts as Valve-owned but is not asserted to be the virtual pad. A zero vendor id is not Valve.
- Multi-console adapter boxes on USB vendor `0x0925`. The report shape belongs to the console pad plugged in, not the box: a pad with no analog stick sends its d-pad as full-scale axes 0/1, another puts it on the hat. One profile fits one pad type; swapping pad type needs a rebind. SDL's built-in database does not know these boxes, and the community database entry would misbind some pads, so raw positional capture is the correct path. The multi-port models enumerate one joystick per port with identical VID/PID and usually no serial, so they resolve as ambiguous; a player should use one port.

### Profile migration

[DeviceMigration.h](../src/input/DeviceMigration.h) answers one question: the bound device is gone; is there exactly one replacement that can honour the profile's bindings? It decides and never applies.

A bound device can vanish without a hardware fault: Steam Input or a similar remapper republishes it as a virtual pad, the stick moves to another USB port, or a reconnect hands out a new GUID.

- Requirements come from what the profile binds, not from what the old device reported. A raw binding on button 5 needs six buttons. One standardized probe makes the whole profile standardized.
- Presence check: the strongest key wins and a disagreeing strong key is decisive. Matching serials mean the same board on any port. Differing serials mean a different board even when the path matches.
- Standardized bindings can move only to a mapped gamepad. Raw positions can move only within the same device class.
- A candidate that does not open or has no controls is never a target.

Outcomes: still present (nothing to do), no candidates, migrate (exactly one), ask (more than one; never a guess), incompatible (candidates exist but none can serve the profile). A profile with no bound identity has nothing to migrate from.

## Binding capture in the caster

[ControllerPreview.h](../src/input/ControllerPreview.h) and [ControllerPreview.cpp](../src/input/ControllerPreview.cpp) run only in the caster. The preview opens a device, polls it on the UI thread while the Controls page is on screen, and is closed before a launch.

- It bootstraps SDL on the caster UI thread first. Device identity must come from the same backend the runtime will use. The bootstrap result is kept: a backend that cannot initialize is a page-level state reported once, not a fault on every device row. SDL is released on close even when backend creation failed after a successful bootstrap.
- Two device modes, decided at open. Semantic: SDL recognizes the pad, bindings use standardized tokens, and the layout mapping is recorded in the profile. Raw: positional tokens in the namespace of the backend that captured them.
- `bindRaw` is set before open and cleared for every other selection.
- Each device row states whether it will be driven as an SDL gamepad or a raw joystick and its control counts, or why it is unusable. An unusable row stays visible.
- Writing a selection to the profile records the identity, the serial hash, the mapping (semantic only) and the probe backend (always).

Capture is a non-blocking state machine. The UI loop calls `step()` while it also watches the keyboard, so one prompt accepts either source.

- Everything active at entry is ineligible until it rests. A held button or an off-centre stick at entry is logged, because it makes a pad look unresponsive.
- A button or hat becomes a candidate on press and commits on release.
- An axis must cross 0.65 of full scale and then return below 0.25 before it commits.
- Each control edge is logged once.
- A failed read means the device was unplugged; the capture reports it once and stops. A capture with no selection stays pending, so callers check `hasSelection()`.

Probe index spaces: semantic is buttons 0..20 then axes 21..26. Raw is scanned from the counts the device reported, hats first, then buttons, then axes, up to a 64-entry budget. If the device reported nothing, a fixed window of 32 buttons, 8 axes and 4 hats is scanned. All scan buffers share one capacity constant and a `static_assert` checks the fixed window fits.

Movement capture binds all four directions from one press. Eligible inputs are d-pad buttons and stick axes (semantic), hats and paired axes (raw). Triggers never drive movement. Semantic axes pair as left X/Y and right X/Y. Raw axes pair as (0,1), (2,3), (4,5).

Some boards have no hat and no axis pair: leverless and custom firmware often report each direction as an independent button. `directionsMustBindIndividually()` is true for those. Raw buttons then become movement-eligible, the capture commits a single control, and the caller binds the four directions one at a time.

Press-to-identify: two boards of the same model with no serial and no distinguishing path cannot be told apart by any stored key. `ControllerPreview::indistinguishable` is true only then; a serial or a path difference answers without asking. The preview releases its own selected device, opens the tied candidates together, ignores anything already active, and reports which one produced a decisive edge. The axis threshold is stricter here (about 0.7 of full scale) so drift cannot answer. With fewer than two candidates open there is nothing to decide. The handles are closed again immediately.

## Mode controls

Mode controls are local semantic actions such as pause, load state, input delay up or down, and opening the overlay menu. They never enter rollback, replay or spectator fighter streams, peer compatibility or content identity.

- [ModeControlContract.h](../src/input/ModeControlContract.h): the action list, shared by the caster, the DLL and the wrapper. Numeric values are append-only. The table holds 39 descriptors (`kModeControlDescriptorCount`). The enabled set is a 64-bit mask (`1 << action`), so 64 is the capacity and new controls take free slots.
- [ModeControlPolicy.h](../src/input/ModeControlPolicy.h), [ModeControlPolicy.cpp](../src/input/ModeControlPolicy.cpp): authored defaults and the conflict policy. A move is transactional: it removes the physical binding from every hard conflict and installs it on the destination, or changes nothing.
- [ModeControlEvaluator.h](../src/input/ModeControlEvaluator.h), [ModeControlEvaluator.cpp](../src/input/ModeControlEvaluator.cpp): runtime evaluation.

Evaluator rules:

- `enabledActions` is an ownership and phase mask. A disabled control still observes held state. A control held while disabled must release before it can fire.
- Each analog-trigger binding has its own press/release latch, so a worn trigger resting near the threshold does not chatter.
- Offline Training republishes the foreground state every dispatcher tick, which changes the focus generation while focus stays true. That is a heartbeat, not a focus transition, and must not disarm the controls.

Policy notes:

- `OpenOverlayMenuPad` is a separate action from `ToggleOverlayMenu`. The wrapper receives `ToggleOverlayMenu` as a DIK code in its own hotkey table and cannot express a pad button. Making that action controller-capable would fire twice per press, once in the wrapper and once here, because evaluation reports combined edges without device attribution. `OpenOverlayMenuPad` has value 4, a free slot in the wrapper-global block, and sits in the Training domain so the offline input tick evaluates it.
- Its default is the pad Start button (SDL gamepad button 6), expressed as a pad default because Start has no DIK.
- `LeaveMatch` has no default.
- The online return-to-select control is filed under the online domain but also acts in offline versus; its label says so.
- Replay and online domains do not overlap, so one physical default may serve both. Wrapper-global overlaps every mode. Training reserves the native F10, F11, F12 and Delete keys.

### Menu navigation

[MenuNavigationBridge.h](../src/input/MenuNavigationBridge.h) drives the wrapper's in-game menu from the same logical mask the game is served. The wrapper cannot see pads: they belong to this module, its hotkey table is DIK only, and ImGui gamepad navigation is off there because its backend reads XInput and would bypass the player's bindings.

- No new bindings: the fighter directions move the cursor, A confirms, B goes back.
- The masks of both players are OR'd, so either pad can drive the menu.
- One action per press, no auto-repeat, matching the wrapper's keyboard path.
- `reset()` runs when the menu closes. Otherwise a button held as the menu shuts is remembered as down and the first press after reopening is ignored.
- Navigations in one frame are submitted lowest first.
- The wrapper exports are resolved once by name. An older wrapper never resolves them and only pad navigation is lost.
- The bridge names the confirm and back bindings for the menu legend. Keys are named with `GetKeyNameTextA`, with the extended bit set so arrows and numpad keys get distinct names. Pad buttons are named by index, since the profile stores a token and not a face label. Labels are pushed only when the text changes. An unbound action keeps the wrapper's default label.
- The wrapper's structures are spelled locally, because this side's include path does not carry `ddraw_wrapper`.

## Online and offline input paths

Online (netplay, and spectator with no authority): the managed pipeline above replaces the game's native input. Native DirectInput and WinMM initialization and polling are suppressed, and the hook layer drives both player slots from canonical masks. The launch carries exactly one local-player config.

Offline (versus COM, local versus, practice, self-test) keeps the game's native input code. [NativeBindingTable.h](../src/input/NativeBindingTable.h) translates a compiled config into the game's own binding-descriptor table:

- The table holds 4 players × 8 actions × one 12-byte descriptor: source type, code or mask, callback. Source type 0 is keyboard with a DIK scan code. Action order equals `FightAction` order.
- `buildNativeBindingPlan` produces the eight descriptors for one player. A keyboard descriptor must carry the game's keyboard callback, or the table is internally inconsistent.
- The native table holds one descriptor per action, so only the first keyboard binding of each action is expressed.
- An action with no keyboard binding (controller only) sets its bit in `unexpressedMask`. The caller leaves that descriptor alone and reports it, so the binding is not dropped silently.

### Four-player offline

Offline launches can carry configs for players 2..4 in addition to player 1 (three extra slots in the IPC block, each with a present flag, guarded by one hash). Netplay and spectator launches always send all three absent. Each present slot must pass the player validator. The hook layer builds one native binding plan per configured player.

## Session events

Session events are owned by [Player link](Player-Link.md#session-events); this section covers the state machine only.

[SessionEventTimeline.h](../src/input/SessionEventTimeline.h) is the state machine for events that both peers must apply at the same frame: pause, terminate, rematch commit, rematch decline and return to character select. It is pure and transport-agnostic. The caller feeds it authenticated peer messages and local scheduler facts.

State ladder: Requested, Quiescing, Prepared, AtBoundary, Committed, Applied.

- Authority is the transport-session host, independent of P1/P2. Only the host allocates event ids, chooses the boundary, aborts a preparation or commits. Ids are monotonic.
- The boundary frame is never chosen in the first packet. The host waits for both quiesce reports and picks a frame at or after every reported frozen frontier, one past every assignment tail, and every spectator-published frontier, within the protocol's maximum drain. Every possible correction must stay inside retained history. Incompatible reports (for example a lifecycle mismatch, or a delay retarget while quiesced) fail with a typed abort. The host never guesses.
- The host emits Commit only after matching AtBoundary from both sides. Each peer applies an event exactly once, by id. Applied ids are monotonic metadata outside the savestate, so rollback replay cannot repeat a pause or a terminal side effect.
- Duplicate quiesce, prepare and commit deliveries are idempotent. A stale duplicate of an applied id is rejected. A Prepare naming a boundary the peer already crossed fails closed.
- Abort is recoverable only before Prepare. Later failures are terminal on both sides.

Kinds and priority:

- Pause carries the desired state, not a toggle. A request toward the current state allocates nothing.
- Terminate preempts everything. A committed terminate is never preempted, and no rematch can follow it.
- Return to character select preempts any other non-terminal event, including a paused set. Either player may request it. It ends only the current game; the session stays connected. Its boundary is also the replay tail.
- Rematch decline preempts an uncommitted rematch commit. On any "no" or the decision timeout both peers return to character select with the session alive.
- Rematch commit carries the canonical prompt frame. Applying it latches neither paused nor terminated.
- The timeline supports the two rematch kinds, but the game driver does not originate them. See [Rematch](Rematch.md).
- Everything else is serialized: a request while another is in flight is refused.

The held winner screen is not a pause phase. A pause press there produces no edge, so it cannot leave the session behind a pause it could not resume. A session paused in the last gameplay frames can still be unpaused while the prompt is open. A leave control held through the transition fires only after a release.

## Input viewer contract

The input viewer is an overlay drawn by the wrapper. It has one ABI, two producers (training and replay playback) and one consumer. It does not run in netplay, offline versus or spectating.

- [InputDisplayTypes.h](../src/input/InputDisplayTypes.h): the snapshot ABI and the pure folding rules.
- [InputDisplayPublisher.h](../src/input/InputDisplayPublisher.h), [InputDisplayPublisher.cpp](../src/input/InputDisplayPublisher.cpp): the publisher and the composer that owns the history rings.
- [InputDisplayOverlayBridge.h](../src/input/InputDisplayOverlayBridge.h): registration with the wrapper.

### What is shown

The viewer shows the mask the simulation consumed, never a device poll. A poll is wrong in every case the viewer exists for: macro recording routes the human's input into the other lane; macro playback and dummy policy produce inputs nobody pressed; SOCD can delete a held direction; the rearm gate can force neutral; a replay has no device and forbids device calls; rollback replays older frames.

The producer owns the ring. It folds once per confirmed step and publishes the whole ring. The consumer only reads. This is what stops history advancing on a repeated render frame.

### ABI

- `kInputDisplayApiVersion` is separate from the training API version, so a training ABI break cannot disable the replay viewer.
- Four lanes. The lane index is the input-read player index 0..3, not the fighter slot byte and not the EX owner side.
- Ring depth is 32 entries per lane. Hold counts saturate at 999 and never wrap; a wrapped count would read as a new press.
- `kInputDisplayNoLane` is `0xFFFFFFFF`, because 0 is a real lane.
- Mode `None` is 0. A zeroed frame, a provider that wrote nothing and a wrapper with no registered producer all mean "draw nothing".
- All fields are `uint32`. The publisher copies the snapshot as 32-bit words and asserts the size is a multiple of 4. Serials are split into low and high words so the layout is the same on x86 and x64.
- Masks are native logical (`0xF000F`). The replay file stores compact masks and converts through `logicalFromCompact()`.
- The snapshot carries a generation (a change means the consumer discards every derived local), a step serial (equal serials on two reads mean nothing advanced), the driven lane (training only) and echoed capacities.
- Size tiers are append-only. The v1 size is 1128 bytes. A provider copies the largest released tier that fits the caller's buffer and stamps `structSize` with that tier. It refuses only when the buffer is smaller than the v1 size.

Directions: neutral is 0, and the eight compass points are 1..8 clockwise on screen from Right, so a renderer can index a rotation table directly. The mapper is total over all sixteen direction-bit combinations. An opposing pair cancels its own axis only: Up+Down+Left shows Left. Producers publish post-SOCD masks, so this should not occur; the rule cancels and never guesses, because a neutral marker is visible while an invented arrow is not. Buttons are drawn in A, B, C, D order.

Append rule (`inputDisplayLaneAppend`):

- A non-canonical mask or a structurally corrupt lane writes nothing. The strip freezes.
- The same mask as the newest entry extends its hold count (up to the cap). No new row.
- A changed mask adds a new newest entry with a hold count of 1.
- An empty lane writes at `head` and does not advance first.

### Composer

`InputDisplayComposer` is the only code allowed to fold a step into a ring. It is a process singleton: training and replay playback are mutually exclusive, and one composer means two rings can never interleave.

- The timeline is (mode, generation, driven lane). Any change discards the rings. The driven-lane clause matters: without it a macro record transaction re-anchors the human's P1 history onto the P2 strip.
- A repeated or backwards step serial inside one timeline is a re-entry and is not folded.
- An inactive lane publishes neutral and its ring stays frozen.
- Training publishes exactly one active lane, the driven one. Replay publishes no driven lane.
- `reset` clears every ring and publishes mode None. `stop` publishes mode None and keeps the rings; call it before unregistering. It does not change the last folded mode.
- A refused publish writes nothing and the strip keeps its last good content.

The publisher has one game-thread writer, two buffers and per-buffer sequence counters. It stamps the API version, struct size and capacities itself. The reader is bounded and may fail; a consumer that fails keeps its previous view.

### Registration

The wrapper resolves nothing on its own; the DLL asks to be polled. The bridge is one thunk bound to the composer, not to a producer, so it does not matter which producer registered first.

- The thunk runs on the presenting thread. It touches only the publisher: no game memory, no allocation, no logging.
- It returns false ("keep the previous view") when the caller's buffer is smaller than the v1 size or the bounded read failed. It never copies a possibly torn buffer.
- Registration retries every 500 ms, because `ddraw.dll` may not be loaded when a producer starts. After success the call is one flag test. It returns true only on the call that registered, so the caller logs once. An old wrapper without the export never registers.
- Unregister after the producer has published its idle frame. The wrapper keeps its ImGui path, and a D3D9 device, open while a provider is registered.
- The bridge is a header so the Win32 code stays out of the Win32-free training archive. It spells the wrapper's types locally; the production ABI test checks they match.

## Files

| File | Holds |
|---|---|
| [InputActions.h](../src/input/InputActions.h) | action codec and mask conversions |
| [InputProfile.h](../src/input/InputProfile.h), [InputProfile.cpp](../src/input/InputProfile.cpp) | profile schema and the controls-file codec |
| [InputCompiler.h](../src/input/InputCompiler.h), [InputCompiler.cpp](../src/input/InputCompiler.cpp) | profile to launch config |
| [InputLaunchConfig.h](../src/input/InputLaunchConfig.h) | compiled config, probes, envelope, validators |
| [BindingEvaluator.h](../src/input/BindingEvaluator.h), [BindingEvaluator.cpp](../src/input/BindingEvaluator.cpp) | thresholds, rearm gate, stall hold, SOCD, launch-config validation |
| [InputSnapshots.h](../src/input/InputSnapshots.h) | two-slot hazard publication |
| [InputWorkers.h](../src/input/InputWorkers.h), [InputWorkers.cpp](../src/input/InputWorkers.cpp) | keyboard and controller workers, backend interfaces |
| [DirectInput8KeyboardBackend.cpp](../src/input/DirectInput8KeyboardBackend.cpp) | runtime keyboard poller |
| [KeyboardScanCodec.h](../src/input/KeyboardScanCodec.h), [KeyboardScanCodec.cpp](../src/input/KeyboardScanCodec.cpp) | Raw Input scan code to DIK |
| [SdlControllerBackend.cpp](../src/input/SdlControllerBackend.cpp) | SDL3 gamepad and raw joystick backend |
| [DirectInput8ControllerBackend.cpp](../src/input/DirectInput8ControllerBackend.cpp) | dependency-free controller backend |
| [SdlLifecycle.h](../src/input/SdlLifecycle.h), [SdlLifecycle.cpp](../src/input/SdlLifecycle.cpp) | SDL load, init, quit, backend choice |
| [DeviceIdentity.h](../src/input/DeviceIdentity.h), [DeviceIdentity.cpp](../src/input/DeviceIdentity.cpp) | matcher resolution, device families |
| [DeviceMigration.h](../src/input/DeviceMigration.h) | replacement-device decision |
| [ControllerPreview.h](../src/input/ControllerPreview.h), [ControllerPreview.cpp](../src/input/ControllerPreview.cpp) | caster enumeration, capture, press-to-identify |
| [NativeBindingTable.h](../src/input/NativeBindingTable.h) | offline native descriptor plan |
| [ModeControlContract.h](../src/input/ModeControlContract.h), [ModeControlPolicy.h](../src/input/ModeControlPolicy.h), [ModeControlPolicy.cpp](../src/input/ModeControlPolicy.cpp), [ModeControlEvaluator.h](../src/input/ModeControlEvaluator.h), [ModeControlEvaluator.cpp](../src/input/ModeControlEvaluator.cpp) | mode controls |
| [MenuNavigationBridge.h](../src/input/MenuNavigationBridge.h) | pad navigation of the wrapper menu |
| [SessionEventTimeline.h](../src/input/SessionEventTimeline.h) | pause, terminate and rematch state machine |
| [InputDisplayTypes.h](../src/input/InputDisplayTypes.h), [InputDisplayPublisher.h](../src/input/InputDisplayPublisher.h), [InputDisplayPublisher.cpp](../src/input/InputDisplayPublisher.cpp), [InputDisplayOverlayBridge.h](../src/input/InputDisplayOverlayBridge.h) | input viewer |

Tests are under [tests](../src/input/tests).

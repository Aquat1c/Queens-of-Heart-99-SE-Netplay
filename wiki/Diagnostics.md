# Diagnostics

How the runtime DLL logs, where session files live, how the game's own error file is read, what a crash report contains, and the order in which the DLL starts.

The caster side of the same files (the session archive, the error screen, the antivirus preflight) is in [Caster](Caster.md#logs-and-session-archive). The launch handshake is in [IPC](IPC.md#launch-handshake).

## Files

| File | Role |
| --- | --- |
| [Log.h](../src/Log.h) | Bounded in-memory log ring, writer thread, the shared issue latch |
| [Paths.h](../src/Paths.h) | State root, logs root, replay root, session directory names |
| [CrashContext.h](../src/CrashContext.h), [CrashContext.cpp](../src/CrashContext.cpp) | Pointer-free copy of an exception plus the last owned tick |
| [CrashDump.h](../src/CrashDump.h), [CrashDump.cpp](../src/CrashDump.cpp) | Unhandled-exception filter, classified log lines, optional minidump |
| [GameErrorJournal.h](../src/game/GameErrorJournal.h) | Reader for the game's own error text file |
| [SessionLogHighlights.h](../src/game/SessionLogHighlights.h) | Picks the important lines of the current launch out of a log |
| [DllMain.cpp](../src/DllMain.cpp) | DLL entry, exports, startup order |

## Session directories

`qpath::` in Paths.h is a set of thin forwarders over `src/platform/WidePath.h`. The caster (`Main.cpp`) and the DLL entry (`DllMain.cpp`) include it. Every string is UTF-8, never the ANSI code page, and no call is limited to `MAX_PATH`.

The state root is chosen in this order:

1. The environment variable `QOH99_NETPLAY_STATE_DIR`.
2. The executable's directory, when it is writable.
3. A per-user local application-data folder.

`stateRootUsedFallback()` and `stateRootSource()` say which one won, and the DLL logs it.

Each launch gets one directory:

```text
<state root>/logs/session_YYYYMMDD_HHMMSS_mmm_pPID/
    client.log
    dll.log
```

The milliseconds and the process id are part of the name so that two local peers started in the same second never share a directory. The caster creates the directory and passes it in `IpcConfig`. `ensureDir` creates intermediate directories and reports whether it succeeded.

## Logging

`QLOG(...)` formats one record into the `Log` singleton. `QLOG_ISSUE(...)` does the same and first calls `issue()`.

### The ring

Records go into a ring of 1024 slots of 2048 bytes. A producer never holds the lock across file I/O. When the ring overflows the oldest record is dropped, so the newest failure is always kept. Each line is stamped `[HH:MM:SS.mmm]`.

### When records reach disk

A quiet session writes nothing. It keeps only recent context in memory. Records are persisted when one of these holds:

- `issue()` was called in any module or process that uses the same session directory.
- The log was opened as continuous.
- The environment variable `QOH99_LOG` is `1`, `on` or `true`.

The issue latch is a named manual-reset event, `Local\QOH99Diagnostics_<hash of the session directory>`. Every module and process that logs into that directory opens the same event, so an issue raised in the game also turns on persistence in the caster and the reverse. The caster keeps the event alive across child launches. There is no marker file.

When persistence starts, the writer first emits a boundary line, `[logger] process-start pid=... built ...`, and, if history was lost, `[logger] omitted N older history/overflow record(s)`.

### The writer thread

- It drains the ring in batches of 32.
- It pins the DLL so the module cannot unload under it.
- If the thread cannot be created, the log stays bounded in memory. It never falls back to inline I/O on the producer.
- An optional maximum file size stops writes once reached.
- `flushNow` waits up to 500 ms for the writes to actually happen. It is for terminal and crash paths.
- `stopWriter` waits 2 s. If the disk is stuck it leaves the handles alive and returns.

### Reopening and exit

The DLL opens an early log before it knows the session directory. Once the IPC block names the directory, `reopenUtf8` moves the log there and keeps the early history.

On DLL detach only `markProcessExit` runs. Detach happens under the loader lock, so it must not wait on the writer or use the C runtime.

## Reading a log after the fact

`selectHighlightLines` returns the lines of the current launch that match any of a list of substrings, keeping the last N. The launch starts at the last occurrence of the DLL banner (`qoh99_netplay.dll  built`) or of `[logger] process-start `, whichever is later. The second marker matters because quiet history can be dropped before the banner is written.

`readLogTail` reads the last 256 KB of a file with full sharing, so it works while the game still has the file open.

## The game's error journal

The game reports its own failures in a text file and then exits with code 1. Code 1 is also its normal exit code, so the exit code alone says nothing.

- The file is `SYSTEM\QOHerror.txt` next to the game. If that cannot be created the game writes `QOHerror.txt` in the Windows directory. Both paths are checked.
- The game creates the file lazily, on the first error, and truncates it. A file from an older run can therefore still be on disk after a clean run.
- The text is Shift-JIS (code page 932). `gameErrorTextUtf8` converts it to UTF-8 and returns the bytes unchanged when conversion fails.
- A file counts as belonging to this run only if its write time is at or after the launch time, with 5 s of slack. The launch stamp is taken before the process is created and FAT file times have two-second granularity.
- At most 64 KB is read.

There are two readers. The DLL hooks the game's writer and mirrors each line into `dll.log`. The caster reads the files after the game exits and shows the lines on its error screen (see [Caster](Caster.md#errors)).

## Crash context

`CapturedCrashContext` is a plain value with no pointers. It can be copied, stored and logged after the faulting stack is gone.

- `captureExceptionContext` copies the `EXCEPTION_RECORD` and the `CONTEXT` first, before any module lookup or logging. It clears the chained record pointer.
- It records the exception code, the faulting address, the access kind (read, write, execute) and target for access violations, the x86 registers, and the module name, base and RVA of the faulting instruction.
- The module resolver is injectable for tests. Production uses `GetModuleHandleExA`.
- `OwnedTickCrashSnapshot` is sampled before the native tick runs: frame, canonical frame, confirmed frame, rollback origin and depth, speculative depth, lifecycle state, both character ids, actions, animation indices and frames, the last 8 input samples and the last 8 rollback decisions. A field that is unknown stays zero.
- The compatibility identity is cached once, after IPC validation. The crash path never hashes files.
- `BoundedCrashHistory` keeps the last 8 captures.
- `tryEnterCrashReporter` suppresses recursion. It covers both the caught owned-tick path and the unhandled filter.
- The minidump writer is a seam, so tests can replace it.

The schema version is `kCrashContextSchemaVersion` (1).

## Crash reports

`CrashDump::install(dumpDir, tag)` installs the unhandled-exception filter. The tag is `host`, `client` or `offline`. `installW` takes UTF-16 and has no `MAX_PATH` limit. The narrow form treats the directory as UTF-8 and falls back to the ANSI code page.

The classified text in the log is the authoritative report and is written first:

```text
[CRASH] code=... (name) addr=... module=... base=... rva=...
[CRASH]   access <read|write|execute> address ...
[CRASH]   EIP=... EAX=... ...
```

The fault is given as module plus RVA. Because the game image loads at its fixed base, a game fault maps straight to a function in the game binary.

The minidump is optional:

- `dbghelp.dll` is not linked. It is loaded once at install time, never inside the filter.
- `minidumpsAvailable()` is logged in the install preamble.
- The dump type is `MiniDumpWithHandleData` (0x4).
- The file is `crash_<tag>_<pid>.dmp` in the dump directory.

`reportCaughtOwnedTick(captured)` writes the `[CRASH][owned-tick]` lines for an exception the runtime caught around its own tick: the exception, the registers, the tick snapshot and the compatibility identity.

The previous filter is called after the recursion guard is released.

## Environment variables

The self-test and determinism switches are listed on [Game runtime](Game-Runtime.md#environment-switches). The variables below are read by the runtime or the caster and are listed nowhere else. The game inherits its environment from the caster. The `QOH99_NP_TEST_*` variables exist for the live test lanes; most take effect only with the exact opt-in value shown.

| Variable | Read by | Effect |
| --- | --- | --- |
| `QOH99_NP_AUDIO_MUTE=1` | runtime | Mutes the physical audio sink. Audio intent and journals are unaffected. |
| `QOH99_NP_AUDIO_HIDDEN_HORIZON` | runtime | Audio horizon, in frames, for hidden forward ticks. Clamped to the supported range. |
| `QOH99_NP_AUDIO_SPECTATOR_HORIZON` | runtime | Audio horizon, in frames, for spectator playback. Clamped to the supported range. |
| `QOH99_NP_SFX_PASSTHROUGH=1` | runtime | Diagnostic: audio side effects execute during the self-test replay instead of being suppressed. |
| `QOH99_NP_COSMETIC_RNG` | runtime | RNG hook mode: `trace`, `whitelist` (also `narrow`, `broad`), anything else is off. The caster sets it from its command line. |
| `QOH99_NP_PACE_MODE` | runtime | Which controller adjusts the frame period in rollback gameplay: `depth` selects the prediction-depth balance; `lateness`, unset or anything else selects the [input lateness time sync](Game-Policies.md#input-lateness-time-sync), which is the default. Each machine reads its own value. |
| `QOH99_NP_PACE_LEADER_SLOWS=0` | runtime | In lateness mode, only the trailing side speeds up. Any other value, or unset, lets the leading side lengthen its frame period too. |
| `QOH99_NP_PACE_CATCHUP_MIN` | runtime | In lateness mode, how many frames behind the trailing side must be before hidden catch-up frames run. One digit, default 3. `0` removes the gate. See [catch-up in lateness mode](Game-Policies.md#catch-up-in-lateness-mode). |
| `QOH99_NP_PACE_REPAY=0` | runtime | In lateness mode, a machine does not give back the frames its own hitches dropped, and a deadline rebase drops the part frame too. Any other value, or unset, leaves both on. See [repaying dropped frames](Game-Policies.md#repaying-dropped-frames). |
| `QOH99_NP_PACE_SKIP=0` | runtime | In lateness mode, no whole-frame skips: the side ahead only drifts. Any other value, or unset, leaves them on. |
| `QOH99_NP_FEEDERS=0` | runtime | Do not add the render-animation counter region to the save set. |
| `QOH99_NP_INPUT_OVERRIDE=1` | runtime | Opt in to the input override hook in a mode that does not enable it on its own. The caster sets it for deterministic self-test input. |
| `QOH99_NP_TRACE_SPECTATOR_FRONTEND=1` | runtime | Log a frontend fingerprint trace during spectator playback. |
| `QOH99_NP_TEST_AUTOMATCH` | runtime | `live-e2e:native-rematch` enables the unattended full-match driver; `live-e2e:spectator-confirmed-transition` enables its frontend-only form. Without `QOH99_NP_TEST_COM_INPUT` the full-match driver writes cursors, life and the forced KO outside the input stream, so a viewer needs the same automatch, character and forced-KO settings as the players. |
| `QOH99_NP_TEST_COM_INPUT` | runtime | `live-e2e:com-as-player` lets the game's computer-player logic choose the local gameplay input through a side-effect-free shadow call, and makes the driver input-only: characters are picked with real presses, and there is no life edit and no forced KO, so a viewer needs no test settings. Only with `QOH99_NP_TEST_AUTOMATCH=live-e2e:native-rematch`. See [Game runtime](Game-Runtime.md#com-as-the-local-player). |
| `QOH99_NP_TEST_CHARACTERS` | runtime | Character cursors for the unattended driver, `p1,p2`, each 0 to 23 with an optional `:0` or `:1` alternate. Written directly, or walked to with real presses in the input-only mode. |
| `QOH99_NP_TEST_FORCE_KO_FRAMES` | runtime | Frames of gameplay before the unattended driver forces a KO, clamped to 120 to 3600. 0 disables the forced KO. The default is 360. Ignored in the input-only mode. |
| `QOH99_NP_TEST_DELAY_SCRIPT` | runtime | Up to eight `tick:delay` pairs, comma separated, ticks strictly increasing, delay 0 to 15. Changes the local input delay at those gameplay ticks. Only with the unattended driver. |
| `QOH99_NP_TEST_F1_RETURN_FRAME` | runtime | Canonical frame at which the test requests the return to character select. |
| `QOH99_NP_TEST_PAUSE` | runtime | `live-e2e:frame-barrier` enables the test pause barrier. |
| `QOH99_NP_TEST_LAYOUT_COMMAND_HISTORY` | runtime | `live-e2e:inactive-p4` or `live-e2e:active-p2` changes one command-history byte of that fighter once per layout generation, to exercise the layout comparison. |
| `QOH99_NP_TEST_REMATCH_ANCHOR` | runtime | `live-e2e:anchor-restore` is a measurement switch for players in a netplay session; both players must set it, and it does nothing for a viewer. At the first gameplay entry of a roster the runtime keeps a copy of the rollback snapshot and every region hash (`[rematch-anchor] captured`, `anchor-region`). At an instant rematch the setup frame does not run the game's own setup tick: the copy is restored, with the two RNG seeds and the config-file image kept from the live state, transient sounds stopped, the status-sound timers re-based, and the layout epoch advanced without rebuilding the layout (`[rematch-anchor] restored`). If the restore is refused the line `[rematch-anchor] restore REFUSED` names the check and the region, and the game's own setup tick runs instead. At the next gameplay entry one `[rematch-anchor] region=... same=0|1` line per region and a `[rematch-anchor] summary` line compare the state with the copy. Replays and spectator streams produced with the switch on do not describe a game the unmodified runtime can reproduce. |
| `QOH99_NP_TEST_NET_PROFILE` | runtime | Selects a named network impairment (delay, jitter, loss, duplication, reordering) applied in the transport, for example `live-e2e:stable-120` or `live-e2e:packet-loss`. |
| `QOH99_NP_TEST_NET_SEED` | runtime | Seed for the impairment's random source. |
| `QOH99_NP_TEST_CLOCK_SKEW_PPM` | runtime | `live-e2e:<ppm>` runs this machine's frame period that many parts per million long (positive, slower) or short (negative, faster). See [fault injection](#fault-injection). |
| `QOH99_NP_TEST_MISPREDICT` | runtime | `live-e2e:<every>:<mask>[:<depth>]` forces a wrong prediction of the peer's input, and a rollback of `depth` frames, every `every` frames. See [fault injection](#fault-injection). |
| `QOH99_NP_TEST_MUTE` | runtime | `live-e2e:<frame>:<ms>` stops this machine's sends on the player link for `ms` milliseconds from that gameplay frame. See [fault injection](#fault-injection). |
| `QOH99_NP_TEST_DIE` | runtime | `live-e2e:<frame>` terminates the game process at that gameplay frame. See [fault injection](#fault-injection). |
| `QOH99_NP_TEST_DESYNC` | runtime | `live-e2e:<frame>` changes one byte of saved game state on this machine at that gameplay frame. See [fault injection](#fault-injection). |
| `QOH99_NP_TEST_SCENARIO` | runtime | `live-e2e:partner-body-ko`, with an optional `:control` or `:active`, plays a scripted KO on a two-body character instead of the unattended driver's fight. Only with `QOH99_NP_TEST_AUTOMATCH=live-e2e:native-rematch` and without `QOH99_NP_TEST_COM_INPUT`. See [scripted KO scenario](#scripted-ko-scenario). |
| `QOH99_NP_TEST_SPECTATOR_SOURCE_PORT` | caster | Pins the spectator source port. A pinned port is never mapped on the router. An invalid value disables the spectator service for the session. |
| `QOH99_NP_TEST_SPECTATOR_STARTUP_FAILURE` | caster | `after-source-acquisition` makes spectator startup fail after the source port is acquired. |
| `QOH99_TRAINING_LIVE_E2E=1` | runtime | Enables the training test control mailbox for an offline training launch. |
| `QOH99_PUBLIC_IP_OVERRIDE` | caster | A numeric IPv4 address used as the public address instead of asking a lookup service. |
| `QOH99_PUNCH_RELAY_OVERRIDE` | caster | `host:port` of the hole-punch relay, replacing the built-in one. |
| `QOH99_RELAY_OVERRIDE` | caster | `host:port` of a traffic relay. Without it no traffic relay is configured. |

## Fault injection

Five test switches make one machine of a netplay session misbehave on purpose, so that time sync, rollback, the connection-lost path and the desync detector can be exercised between two real machines. The decisions are in [FaultInjectionPolicy.h](../src/game/FaultInjectionPolicy.h); the runtime only reads the variables, counts frames and carries out the action.

- Each machine reads its own variables, once per process. A switch is inert when its variable is unset.
- A value must start with `live-e2e:` and parse completely. Anything else, such as a bare number, a trailing character or a value out of range, leaves the switch off and logs `[fault] ignored <name>=<value>`.
- Numbers are decimal; a `0x` prefix makes one hexadecimal. A leading zero does not mean octal.
- When at least one switch is on, the log has one `[fault] armed` line with every setting. Each injection logs one `[fault]` line with the canonical frame, the kind and its parameters when it fires.
- A gameplay frame is counted on this machine from the start of the session: every canonical frame during which the rollback gameplay policy is active counts once. This is the same count the delay script uses. Menus, loading and the exact-input stretches around a round result do not count.
- Only a player's game acts on the mute, die, desync and misprediction switches. A viewer does not.

| Switch | Value | What happens |
| --- | --- | --- |
| `QOH99_NP_TEST_CLOCK_SKEW_PPM` | `live-e2e:<ppm>`, signed, 1 to 50000 either way | The nominal frame period is multiplied by `1 + ppm / 1000000` when the pacer is set up. Positive is a slow machine, negative a fast one. The pace controller applies its own correction on top of the skewed period, so it has a real drift to cancel. Logged as `kind=clock-skew` with the skewed and the nominal period in timer ticks. |
| `QOH99_NP_TEST_MISPREDICT` | `live-e2e:<every>:<mask>[:<depth>]`; `mask` is input bits within `0x0F0F`, not zero; `depth` is 1 to 30, default 4; `every` is larger than `depth`, at most 36000 | See below. Logged as `kind=mispredict` with the fault frame, mask, depth and interval. |
| `QOH99_NP_TEST_MUTE` | `live-e2e:<frame>:<ms>`, `ms` 1 to 600000 | From that gameplay frame, every datagram this machine would send on the player link is dropped for `ms` milliseconds: inputs, acknowledgements, heartbeats and route probes. Receiving is unchanged, and so is the spectator link. Logged as `kind=mute` when it starts and `kind=mute resumed` with the number of dropped datagrams at the first send after it ends. |
| `QOH99_NP_TEST_DIE` | `live-e2e:<frame>` | At that gameplay frame the log is flushed and the game process ends through `TerminateProcess` with exit code `0xFA17`. Nothing is sent to the peer first. Logged as `kind=die`. |
| `QOH99_NP_TEST_DESYNC` | `live-e2e:<frame>` | See below. Logged as `kind=desync` with the region name, the address, the offset in the region and the byte before and after. |

### Forced misprediction

On a LAN with enough input delay the peer's input is always there before its frame runs, so nothing is predicted and nothing rolls back. The switch creates a wrong prediction of a chosen depth without touching a confirmed input.

- The fault frames are the canonical frames that are positive multiples of `every`.
- The peer's input for a fault frame and for every later frame is kept in the transport and not handed to the rollback session until the session's frontier is `depth` frames past the fault frame. Those `depth` frames therefore run on predictions.
- The prediction for the fault frame itself is the usual one (the last confirmed word) with `mask` flipped, so it differs from what the peer really sent. A prediction is only ever changed for a frame whose real input the session does not have.
- When the kept inputs are handed over, the session finds the mismatch at the fault frame and rolls back `depth` frames with the real inputs. Both machines confirm the same inputs, so the session stays in sync.
- `depth` is limited to this machine's rollback window. With a window of 0 the switch does nothing.
- Nothing is kept back while the game needs exact input: outside rollback gameplay and at the [exact-input barrier](Game-Policies.md#exact-input-barrier). If the frontier stops moving for 240 scheduler polls while inputs are kept back, they are handed over and the log says `released early`.
- A frame that is predicted for an ordinary reason, such as real lag, also gets the flipped mask when it is a fault frame.

### Forced desync

- From the given gameplay frame on, the runtime waits for a tick on which no consumed frame is still predicted and no rollback is pending. A change made under a predicted frame would be undone by the next rollback.
- It then flips bit 0 of one byte of live state that the rollback snapshot captures and the gameplay hash covers: the low byte of the gameplay RNG seed when a hashed region holds it, otherwise the first byte of the first hashed region.
- The next frame's state hash differs from the peer's, and the confirmed-frame hash comparison reports the desync.
- On a link whose lag keeps at least one frame predicted on every tick the flip waits; it logs nothing until it happens.

## Scripted KO scenario

`QOH99_NP_TEST_SCENARIO` plays Saori (P1) against Mizuho (P2) and ends each round with a chosen hit on a chosen body. It needs `QOH99_NP_TEST_CHARACTERS=0,1` and the same value on both machines, and on a viewer. The decisions are in [KoScenarioPolicy.h](../src/game/KoScenarioPolicy.h).

| Value | Body that takes the last hit | Move |
| --- | --- | --- |
| `live-e2e:partner-body-ko` | Mizuho, while Kanako is in play | 214B |
| `live-e2e:partner-body-ko:control` | Mizuho, while Kanako is in play | standing B |
| `live-e2e:partner-body-ko:active` | Kanako, who is in play | 214B |

- Each machine plays its own side through the normal local input stream. P2 presses D to bring Kanako out. For a hit on Mizuho, Kanako steps forward off Mizuho, jumps back over them and walks away behind them; Kanako walking backwards through Mizuho would push Mizuho along. P1 then walks into range and attacks.
- The one write to game memory sets P2's life to 27 while Kanako is out and no result stage is running. It depends on the current game state only, so both machines and every re-simulated frame make the same change.
- The forced KO is off, whatever `QOH99_NP_TEST_FORCE_KO_FRAMES` says. Every round is played the same way, so P2 loses the match and the rematch starts it again.
- On the November build `partner-body-ko` holds the result at `pose-wait` for good; the other two finish the round.
- `[scenario]` lines give the frame, each step, and the position, action and round-end fields of P1 and both P2 bodies. The `in-tick after KO check` lines are written from inside the tick, where `struck` and `offBodyHit` are still set.
- An unknown value, or a missing opt-in, leaves the scenario off. Under the full-match driver the log then says `[scenario] ignored`.

## A round result that does not finish

After a KO the game walks through its result stages (`koStage` in the `[state]` lines). A stage normally lasts from one frame to about two seconds. When the stage holds one nonzero value for more than 180 gameplay frames, the DLL writes `[ko-stuck]` lines. This is always on, in every mode.

- The first sample is written at once, then one every 60 frames, at most 30 per episode. When the stage moves on, `[ko-stuck] cleared` gives the stage, how many frames it was held, and the stage that followed.
- Frames are counted when the native frame counter moves, so a paused or stalled simulation does not count. Nothing is sampled while a rollback replay is in progress, and nothing is written to game memory.
- Only the gameplay part of a match counts. Leaving it ends the episode.
- The first sample raises an issue, so the log reaches the disk (see [When records reach disk](#when-records-reach-disk)).

A sample is a header line followed by one line per fighter object:

```text
[ko-stuck] sample=1/30 frame=.. stage=5(pose-wait) heldFrames=181 stageTimer=../.. round=.. tallies=../.. formation=.. cpuMask=.. freeze=.. comInput=.. local=P1 inputs=<frame>:<P1>/<P2> captured=..
[ko-stuck]   P2 active ptr=.. gates=1 blocks=1 settled=0 lost=1 ... action=.. pending=.. settlePose=.. life=..
[ko-stuck]   P2 trail frame:action/settled/lost/life/body/altForm/partnerAction <oldest> ... <newest>
```

- `gates=1` marks the fighters the result stage checks. `blocks=1` marks the one it is waiting for: read that line first.
- `active` is the body in play, `mirror` the slot's other body: the partner of a tag character, or the swap copy. The game waits on the active one only.
- `settled` is the field the stage waits for and `lost` the round-loss marker. `settlePose` says whether the current animation pose is one that settles a beaten fighter; -1 means the frame record could not be read. A beaten fighter in an action with no such pose never settles.
- `trail` is written with the first sample only. It holds the last 16 changes of the active body and its action, settled, lost and form fields, or of the other body's action, which normally reach back to the hit that ended the round. A change seen on a predicted frame stays in the trail even if a rollback removed it.
- `poseFlags` is the flags word of the current animation pose and `altForm` the form state of a two-body character. `offBodyHit` is a pair of marks the game sets during a hit and clears before the tick ends, so it normally reads 0/0 here.
- `inputs` is the last pair of words handed to the simulation, with its frame. `captured` is the last word this machine captured. `comInput=1` means the `QOH99_NP_TEST_COM_INPUT` switch is on.

Every KO also writes one `[ko-latch]` line when the stage leaves combat. It gives both bodies of each slot after the tick that decided the round: action, previous and pending action, pose flags, `settled`, `lost`, `altForm`, and the KO cause with the slot credited for it. The attacker's action is the `active` entry of that slot. The line stays in memory unless the log is being written. A predicted KO that a rollback withdraws leaves its line behind.

The thresholds live in [KoStuckPolicy.h](../src/game/KoStuckPolicy.h).

## Startup order

### Under the loader lock

`DllMain` does three things on process attach: it stores the module handle, disables thread callbacks, and starts a fallback watchdog. Nothing else is safe there.

The injector then calls the export `qoh99np_initialize` on a second remote thread, located by a validated module RVA. If that call never arrives, the watchdog runs the same initialisation after `kInitializeFallbackMs` (400 ms). The two paths are idempotent against each other.

`qoh99np_initialize` creates the logs directory, opens the early log and starts the init thread.

### The init thread

1. Pin the module. `FreeLibrary` would unmap code under live hooks and the UDP pump.
2. Read `IpcConfig` from the per-process pipe, retrying briefly. Without it, read the environment variable `QOH99_NP_MODE`, which accepts `observe` and `selftest`. Anything else is `off` and the DLL stays inert.
3. Cache the compatibility identity.
4. Reopen the log inside the session directory and set the session directory.
5. Install the crash handler.
6. Validate the IPC input configuration. A bad block is rejected, never repaired.
7. Arm the local policies: native HUD suppression, the native HUD feature (Training and Replay only), the extra-function policy (only VS Player, VS CPU and Free Play launch with extras enabled), spectator service mode, the recorder, and Training, which is armed only by its explicit bit.
8. Preload the SDL runtime. Only the library is loaded here. The subsystems initialise on the game's main thread, because HID enumeration takes between 1.3 and more than 5 seconds.
9. Branch on the run mode.

### Run modes

| Mode | What the init thread does |
| --- | --- |
| Netplay | Starts the player link, arms the network direct boot, optionally starts the sidecar publisher, installs hooks. Ready is signalled only after the socket, the pump and the hooks all exist. |
| Spectator | Starts the spectator runtime and installs hooks. A hook failure is a startup failure. |
| Replay | Starts the replay runtime without a netplay core and installs hooks. Direct boot is deferred until a finite `GameStart` has been validated. Ready is signalled when the prebuffer is ready. If the channel fails or `kReplayPrebufferDeadlineMs` passes, startup fails. |
| Observe, self-test, off | Applies offline rebinds, checks the offline extras hash for players 2 to 4, waits at the launcher barrier, arms the offline direct boot, starts the probe if asked, installs hooks. |

In the offline modes hook installation fails open: the game still runs and ready is still signalled. In Netplay, Spectator and Replay a hook failure stops the launch.

The launcher barrier is a named ready event. When the event does not exist the thread sleeps 1500 ms instead.

The modes themselves are described in [IPC](IPC.md#run-modes). Direct boot is in [Direct boot](Direct-Boot.md).

### Exports

- `qoh99NetplayBuildContract` is a data marker. The caster reads it from the file to validate the DLL without loading it (see [IPC](IPC.md#build-contract-marker)).
- `qoh99np_initialize` starts the runtime, as above.
- `qoh99np_boot_tick` drives direct boot from the wrapper. It is defined in [DirectBoot.cpp](../src/game/DirectBoot.cpp).
- The presentation exports (`qoh99np_presentation_disposition`, `qoh99np_owns_pacing`, `qoh99np_owns_network_pacing`, `qoh99np_presentation_try_acquire_slot_v2`, `qoh99np_presentation_commit`, `qoh99np_presentation_failed_v3`, `qoh99np_presentation_report`) are called by the wrapper. An export whose contract changes gets a new name, so a mismatched wrapper fails to bind and cannot call with the wrong layout.

The client-private publisher confirms that it applied the runtime configuration with a `RuntimeApplied` receipt. The write has a 250 ms deadline.

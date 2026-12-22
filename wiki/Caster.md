# Caster

The caster (`qoh99caster.exe`) is the launcher. It shows the menus, keeps the settings, negotiates online sessions, starts the game with `qoh99_netplay.dll` injected, hands the session over, and collects logs afterwards. This page covers the launcher itself. The network negotiation is on [Online session flow](Online-Session-Flow.md).

## Files

| File | Holds |
| --- | --- |
| [Main.cpp](../src/client/Main.cpp) | settings, menus, CLI verbs, host/join/spectate/offline/replay flows, Controls page, game-config editors, replay browser |
| [Launcher.h](../src/client/Launcher.h), [Launcher.cpp](../src/client/Launcher.cpp) | process creation, injection, IPC handover, phase deadlines |
| [ConsoleUi.h](../src/client/ConsoleUi.h), [ConsoleUi.cpp](../src/client/ConsoleUi.cpp) | console menus, prompts, modals, ini helpers |
| [SdlUi.h](../src/client/SdlUi.h), [SdlUi.cpp](../src/client/SdlUi.cpp) | optional windowed SDL3 frontend and its pure page/navigation/text model |
| [RawInputCapture.h](../src/client/RawInputCapture.h), [RawInputCapture.cpp](../src/client/RawInputCapture.cpp) | physical keyboard capture for rebinding |
| [SessionLogArchive.h](../src/client/SessionLogArchive.h), [SessionLogArchive.cpp](../src/client/SessionLogArchive.cpp) | writer leases, session ZIP archive, retention |
| [AntivirusPreflight.h](../src/client/AntivirusPreflight.h), [AntivirusPreflight.cpp](../src/client/AntivirusPreflight.cpp) | detection of quarantined package files |
| [PublicIp.h](../src/client/PublicIp.h), [PublicIp.cpp](../src/client/PublicIp.cpp) | advisory public IPv4 lookup |
| [WaveGain.h](../src/client/WaveGain.h) | loudness normalisation for the join notification sound |
| [FCommandText.h](../src/client/FCommandText.h) | CRLF canonicalisation for `FCommand.txt` |
| [BuildIdentity.h](../src/client/BuildIdentity.h), [BuildIdentity.cpp](../src/client/BuildIdentity.cpp) | executable and package identity, see [Content and compatibility](Content-and-Compatibility.md) |

## Entry points

With no arguments the caster opens the interactive menu. Command-line verbs are a scripting fast path that runs the same code.

Player verbs: `host [port]`, `join <ip[:port]>`, `spectate <ip[:port]>`, `status <ip[:port]>`, `replays`, `offline`. Player options: `--game`, `--dll`, `--nickname`, `--delay N`, `--rollback N`, `--show-game-score`, `--show-game-timer`, `--show-game-hud`.

Developer verbs and flags stay CLI-only and are listed by `qoh99caster help dev`: `probe --<mode>`, `analyze-desync`, `analyze-layout`, `relay` (the headless traffic relay service; there is no separate relay executable), `replay` file operations, and the game-free launch fixture. `--dev` adds a Diagnostics entry to the menu; it only controls what a player sees, every diagnostic verb works without it.

Rules for argument handling:

- The ini is loaded first and flags override it. The other order lets saved values replace explicit arguments.
- Player and spectator entry accept only `ip[:port]`, numeric IPv4. A legacy second positional argument is read as the port. Ports are parsed as strict decimals; an invalid ini port is never narrowed into a different valid one.
- `help` never creates a session log folder.
- The language is applied before the first frame on both paths. The menu path applies it itself, because the no-argument case enters the menu before `main()` reaches its own language line.
- `--speed` for replays is retired but still parsed so that its value is consumed and not taken as the replay path.

## Main menu and settings

Main menu rows: Host a game, Join a game, Spectate a game, Replays, Play offline, Controls, Settings, and Diagnostics in developer mode.

Settings is a short list of categories, each with its own screen: Language, Player and files, Connection, Audio, In-game display and keys, Game config, Extra functions, Let people watch your matches, Replays and storage.

There is no delay/rollback page. Delay and rollback are chosen once on the measured-connection screen after connecting and adjusted in the match with the live hotkeys. The relay address is not a setting either: the hole-punch relay is one built-in public service.

The "In-game display and keys" screen carries a read-only row that names the in-game panel, because nothing else in the caster tells a player the panel exists. Its explanation modal is sized to fit 23 of 25 console rows.

### Settings file

Settings persist in `qoh99caster.ini` beside the executable, through the Win32 profile API.

- `delay` and `rollback` are unattended defaults only. A CLI host or join without `--delay`/`--rollback` reads them. No interactive path reads or writes them.
- `authMaxDelay` and `authMaxRollback` are the ceilings this player authorizes a recommendation to use. No menu edits them; they stay ini-readable for a machine that cannot afford deep rollback and default to the protocol capability. A stored value equal to the previous capability (15) is treated as the old default and follows the capability up.
- `port` is the host listen port. `joinPort` is the join target port and does not alias it.
- `spectatorAdmission` stores the admission policy: 1 Public, 2 Ask me, 4 Off. The retired value 3 migrates to 2.
- `spectatorPort` 0 means automatic, which is `port + 1`, so a host can forward both ports on a router.
- The nickname is stored as UTF-8 hex (`nicknameUtf8Hex`) so the profile API cannot transcode it. An ASCII fallback key is still written for older builds and the old code-page key is migrated once.
- Music and sound volume are 0..100. Hiding the game's own SCORE and TIME readouts defaults to on; disabling the game's hidden F2..F9 keys in netplay defaults to on because they desync.
- `language` is 0 English or 1 Japanese. See [Localization](Localization.md).
- Replay settings: record netplay, record local VS, record spectated matches, battle log, replay root (empty means the platform replay root), flush interval, free-space warning, pause at start, default audio, and whether the browser displays the delay/rollback/RTT summary. Only the "never delete automatically" retention policy exists; any other stored value is refused.
- Retired keys are deleted from the file on every save. The profile API only writes, so a key whose feature was removed would otherwise stay in every user's file.

Launch-local choices (a CLI flag, a menu choice for one launch) are never persisted.

### Paths

The game and the netplay DLL are package-owned files. A relative name that exists beside the caster wins over the same name in the current directory, because the working directory is not guaranteed to be the install directory. An absolute path from the user or the ini is used verbatim. The stored game path stays a bare name when the game sits beside the caster, so a moved install keeps working. All paths are UTF-8 in the caster and UTF-16 at Win32 calls; see [Platform](Platform.md).

## The game-files check

Hashing the executable and the content manifest is the most expensive thing the caster does. It runs once per session, before the menu is drawn, and the answer is kept, including a failure. It is recomputed only when the configured path changes, so fixing the path in Settings clears the warning without a restart.

- The check identifies the edition, so the header can show it from the first frame. The edition is shown only after identification, never guessed from the path.
- Missing and wrong are different problems and get different sentences. Neither is fatal: the player must still be able to reach Settings.
- The "Wrong or missing game" modal is shown once per distinct bad path.
- "Checking the game files..." is printed only when there is something to wait for.
- The two package DLLs are re-read on every entry. They are small and that read catches a half-updated release copy.

The cache is not an admission gate. Two gates still read the real bytes: the launcher repeats the full preflight immediately before process creation and refuses a launch whose identity no longer matches the negotiated one, and the injected DLL hashes the running image itself.

The header line on every screen names the caster version and, once known, the edition. The player-facing edition name is not the build row's description or the profile key; those stay in the technical layer.

## Console UI

The console UI is a list of styled rows. A frame is written from row 0 with each row's tail erased, and leftover rows from a taller previous frame are blanked. The screen is never cleared between frames, and the cursor is hidden during menus.

- Screens declare a semantic tone (normal, title, dim, accent, good, warn, bad, selected). The renderer decides the look. With VT output the tones are 24-bit colours shared with the SDL view; the legacy path uses console attributes.
- Two write backends share one row model. VT writes one Unicode string per row with colour runs. The legacy backend writes cells and attributes per span. Both decode UTF-8 first and fall back to the ANSI code page for old settings and paths. Clipping happens at character-cell boundaries.
- Under Wine the two console environments need opposite backends. A Unix terminal has no screen buffer, so VT is the one that works. `wineconsole` has a real screen buffer and does not interpret VT, so legacy works. `SetConsoleMode` fails in both, so the choice is made by whether a console window exists. `QOH99_CONSOLE_VT` overrides the choice. The chosen backend is logged.
- Line input and Quick Edit are turned off to get raw key and mouse events. Right-click paste is handled explicitly. The console's input mode, VT setting and font are restored on exit.
- Rows are clipped at the window width. Prose (menu titles, modal bodies) is wrapped by display cells, never by bytes, on ASCII spaces; a token wider than the line is split at a character boundary. East Asian fullwidth characters count as two cells.
- The cursor moves through options. Spacers and section titles are never selectable.
- Translation happens at the edge: `menu()`, `message()`, `statusLine()` and `draw()` translate what they are given, so call sites do not call `tr()`.
- Japanese needs a console font with the glyphs. The caster switches the console face to a Japanese-capable one (keeping the font size so the grid does not change) when the language is Japanese and restores the player's face for English. Hosts that refuse the call keep their font; that is logged, not an error.

Key protocol for live screens (`menuTimed`, `menuTick`): the call waits at most the given timeout and returns `kTimeout` so the caller can pump the network and rebuild labels. Left and Right on the highlighted row return `kLeft`/`kRight`. Screens can opt in to `kClear` (Delete/Backspace) and to `kKey` for unconsumed keys; a printable key reports its uppercase ASCII code, anything else its virtual-key code.

Other rules:

- A zero-timeout key poll still does a zero-time wait and loops past non-key events, so queued mouse or focus records cannot hide a key.
- The clipboard block is allocated and filled before the clipboard is emptied, so a failure keeps what the user had.
- Prompt editing keeps text as UTF-16, holds a high surrogate until its low surrogate arrives, and treats a paste as one operation that drops control characters and stops at the first line break.
- `statusLine` pins one row and rewrites it in place.
- `discardPendingInput` is used only when a Training game returns. Training hotkeys include number keys, and a queued Enter or `1` would start hosting from the main menu.
- Modals show one actionable sentence. Details stay behind `[D]`.
- Binding capture commits on release: debounce, wait for all keys neutral, arm, candidate pressed, commit on its key-up. Keys held on entry (including the Enter that opened the capture) are ineligible until released. Esc cancels.

## SDL frontend

`SdlUi` is an optional windowed view over the same page and action model. SDL3 is delay-loaded. A missing or stale `SDL3.dll`, a headless environment, or a window or renderer that cannot be created makes `start()` return false with a reason, and the caster uses the console UI.

- The pure parts (pages, actions, typed disable reasons, navigation, UTF-8 text entry, sanitisation, renderer selection, font policy) are header-inline so the tests need no SDL, Win32 or device.
- The view never performs an action. It reports an action id and the item payload. A disabled item always carries a reason, and activating it reports that reason.
- Focus skips headers and spacers and wraps. Rebuilding the same page keeps the cursor on the same option, not the same row number. Escape pops one page and reports "nowhere to go" at the root.
- Text entry moves by code points. Inserted text is sanitised first and the byte limit is enforced on whole scalars. A paste stops at the first line break.
- Display and clipboard text is sanitised: C0/C1 controls, DEL, ANSI/VT escape sequences, bidirectional overrides and the BOM are removed; other non-ASCII text is kept byte for byte.
- The renderer is tried accelerated first, then software. The result always states why acceleration was not used.
- Text is rasterised with GDI. No font is embedded. The font probe tries Windows faces, then faces a Linux distribution usually provides through fontconfig, then Latin faces, and proves CJK support with a real glyph lookup. In Japanese a preferred face that cannot draw Japanese is replaced and the replacement is noted. Text is rendered antialiased and coverage is taken from luminance.
- Clipboard copy and paste use `CF_UNICODETEXT`, also for the console fallback.
- The window title is the accessible surface: it carries the page title.
- The on-screen keyboard is ASCII only. Other text is entered by paste or the platform IME.
- Gamepad navigation needs SDL's gamepad subsystem. If another owner already initialised it, the UI leaves it alone. The UI releases it before the Controls page previews a device and before every launch, because the input bootstrap refuses to run under a foreign owner.

## Keyboard capture for rebinding

Console key records carry a console scan code that is translated or zero under Wine, non-US layouts, IMEs and on-screen keyboards. Rebinding therefore uses Raw Input, which reports the set-1 make code and the E0/E1 flags before any translation.

- One thread owns a message-only window (the Raw Input target) and a hidden top-level window. `poll()` reads a bounded queue and is safe from any thread.
- Registration uses `RIDEV_INPUTSINK` because a message-only window is never the foreground window. Every packet is dropped unless the foreground window belongs to this process. `RIDEV_NOLEGACY` is not set, so typing keeps working. No global hook is installed.
- If registration or window creation fails, `start()` returns false and the caller keeps the console scan path.
- The hidden top-level window exists for the DirectInput cooperative level, which needs a top-level window the process owns. The caster can hand over its SDL window as the preferred focus window.
- The normaliser is pure. Key identity is make code plus E0 plus E1, so keypad Enter and main Enter, or left and right Ctrl, are different keys. Pause arrives as E1 1D followed by a separate 45 fragment that must not read as NumLock. The synthetic shifts around PrintScreen and the VKey 0xFF filler are not keys. Auto-repeat is detected from held state and dropped. A break for a key never seen pressed is ignored.
- Held state is cleared on focus loss and by `flush()`, which runs on the capture thread between packets.
- The thread is never terminated by force.

## Controls page

The Controls page edits `qoh99caster-controls.json` beside the caster. Bindings are immutable after a launch: the page edits the file the next launch compiles. The launch reads the file fresh every time. Input details are on [Input](Input.md).

- One prompt accepts either source. Each action keeps one keyboard and one controller binding. A player plays with one source; the prompt listens only to that source.
- A key or pad belongs to one control of one player. Taking it removes it from every other profile and reports the previous owner.
- One directional press on a pad sets all four movement directions. A pad with no hat and no axis pair binds one direction per press. Sticks are not accepted for mode hotkeys; analog triggers are.
- The page must fit an 80x25 console. Player 1's page is 25 rows in the worst case, so there are exactly two hint rows.
- "Plays with a pad" is decided by whether the profile has controller bindings, not by the stored source mode alone, because a profile that carries both sources stores a combined mode.
- Saving compile-validates first. Player 1's profile must compile; other players' profiles are validated once every action is bound. The derived wrapper ini and the JSON are committed as one transaction; a JSON failure restores the old ini bytes.
- A refused save never locks the page. Esc offers to go back and fix the binding or leave and drop the edits, and names the player whose profile refused. The refusal is logged.
- A file that existed but could not be read is never treated as missing and replaced. A rejected file is rebuilt only after the user accepts the loss, and the old bytes are preserved.
- The controller picker shows what each device is, numbers identical names, and logs one line per candidate with hashed hardware identifiers plus the backend and bootstrap result. A backend failure is reported for the page, not per row.
- Picking a device does not strip the profile's controller bindings. The strip is owed and paid by the first committed controller binding, before that binding is written.
- If the bound device is gone and exactly one enumerated device can honour the profile's bindings, the profile moves to it and the page says so. Ambiguity is never resolved by guessing.
- A saved pad is never reconnected by GUID alone; the resolver uses serial, then qualified path, then class-unique, and refuses when two candidates are indistinguishable. When two identical boards cannot be told apart, the player is asked to press something on the one they mean.
- When SDL has a layout for a pad, the player chooses between standardized and by-position binding. The recommended option is listed first.
- The first open of the pad backend can take seconds (HID enumeration). The page preloads SDL when it opens and names the wait when one happens.

## Game config and extra functions

The Game config screen edits `System\QOHcnf.key` through its verified layout. Only fields with proven meanings are exposed; everything else is preserved byte for byte. It saves with one backup and an atomic replace. The game rewrites this file when it exits, so edits made while it runs are lost.

Before every launch the caster normalises two fields of the active profile in that file, because the game reads it in `WinMain` before the DirectDraw wrapper exists:

- the display mode is set to the wrapper-managed path, which is what allows resizing and borderless;
- the full-colour bit is set, because the game draws its effects only in full colour. The other bits of that word (no sound, vsync) are the player's and are not touched.

The Extra functions screen edits `LocalConfig\FCommand.txt`. The game reads it only when `ConfigCheckFile.dmy` of exactly 10 bytes sits beside it. Only verified keys are managed; every other line is preserved. A managed line with a wrong-case or missing value is kept as an unknown line. The hidden key that boots the vanilla DirectPlay lobby is surfaced and dropped because it breaks caster sessions. The game's tokenizer splits on CRLF only, so the file is written with CRLF on every line and repaired, atomically, before the offline modes that may use the native F-keys.

The caster writes the language into `ddraw_wrapper.ini` in the game folder at every launch as a targeted key write.

## Offline modes

Play offline offers VS Player, VS CPU, Training and Free Play.

- Offline modes are never the netplay mode. The netplay mode installs the transport and sets the game's network flag with no peer, which hangs the game.
- Training is an explicit IPC role. It starts from the game's 1v1 row and carries only the local P1 profile. The native F-keys stay suppressed in Training.
- Free Play boots to the game's own title screen with the managed input pipeline active. It is the only launch that keeps the opening movie.
- Players 2..4 are compiled into the offline extra input slots when their profiles are complete. Netplay launches send none.
- Native developer keys are allowed only for VS Player, VS CPU and Free Play, and the DLL enforces the same allowlist.

Recording policy: Training and replay playback are never recorded. VS CPU is not recorded. Local VS and netplay follow their settings. A recording is a request only; a recorder that cannot start is reported and dropped and never delays or fails a match. The battle log records which side the local player was on; spectating has no side and local VS has two.

## Launch and injection

`prepareInjected` creates the game suspended and gets it ready; `resumePrepared` resumes it. No game tick runs before validated IPC.

1. Preflight. The full gate runs again here: executable and content identity, the netplay DLL's ABI marker, and the packaged `ddraw.dll`, which must be a PE32 DLL exporting the pacing ABI. Wine's builtin DirectDraw exports none of it. If the local content changed since the session's preflight, the launch is refused and the message says the game folder changed on this machine.
2. The caster releases SDL gamepad state and waits for any background warm-up.
3. Environment. The child gets a rebuilt Unicode environment with exactly one `ddraw=n,b` rule merged into `WINEDLLOVERRIDES`; every other variable is preserved. Under Wine a failure here stops the launch. The intro-skip variable is always written, so an inherited value never decides it.
4. `CreateProcessW` suspended, optionally on a hidden desktop (test-only; if the hidden desktop cannot be created the launch fails instead of flashing a window).
5. The game is assigned to a kill-on-close job object so it cannot outlive the caster. Failure is logged and the launch continues.
6. A writer lease for the session folder is taken around process creation and replaced by a PID lease.
7. The ready events and the IPC pipe are created, the UDP sockets are duplicated into the child (with the Wine protocol-info repair), then the DLL is loaded with a remote `LoadLibraryW`.
8. The config is written to the pipe. A launch whose config could not be delivered fails.
9. The launcher waits for the DLL's ready signal (hooks installed, transport up for online), with the process handle in the wait set. The DLL's own refusal reason is quoted from its log.
10. Resume, then the Stage-B wait for the input runtime.

### Remote LoadLibraryW

A local function pointer means nothing in another process. The launcher expresses `LoadLibraryW` as owning module plus RVA and resolves the module base in the target.

- A suspended process has an empty module list, so enumeration cannot find kernel32 there. Enumeration is still tried first. Then the caller's own module base is offered as a candidate.
- Machine type and image size are the identity gate. A COFF timestamp difference is logged, not refused.
- On a suspended Windows target the candidate cannot be inspected before the call. After the remote thread has run the loader, the launcher confirms the base really is that module.
- The argument page is freed on every path except a timeout with the remote thread still running. That one leak is deliberate.

### Phase deadlines

Every wait is a named phase with its own deadline, and a timeout names the phase.

| Phase | Native deadline |
| --- | --- |
| remote LoadLibraryW | 10 s |
| DLL connects the pipe | 10 s |
| config handover | 5 s |
| ready signal before resume | 15 s |
| replay ready signal | replay prebuffer deadline + 10 s |
| input runtime ready after resume | 30 s |

Under Wine each deadline is multiplied by 3, capped at 180 s. No wait is infinite. A waiting phase logs a heartbeat every 2 s.

The input-ready wait is fatal only online, where both peers need a live input runtime before the deterministic barrier. Offline it degrades: the pad becomes live a moment later. A vanished process is fatal everywhere.

### Replay launches

The replay broker's pipe is named after the game PID, so it is created in the pre-injection hook while the child is suspended. The broker is armed before `prepareInjected` continues, because that call waits for the prebuffer the broker delivers. Any broker failure terminates the replay process. Closing a replay mid-playback is reported as a cancel, not as a failure. See [Replays](Replays.md).

## While the game runs

The caster waits in short slices so the host can copy the share address and the spectator service keeps running. On exit:

- A clean close of the game returns native exit code 1 (0 is also clean). Only those two are normalised to success, and only when no wait or query failed. Every other status is kept exact.
- The game's own failure journal (`SYSTEM\QOHerror.txt`) is read if it was written after launch, and the file it names is shown.
- A crash is reported from the DLL's classification in the session `dll.log`; an NTSTATUS-looking exit code is treated as a crash even without it.
- `netplay_failure.txt` in the session folder is the runtime's reason for a stopped match and is read before other teardown messages. `netplay_end.txt`, when the runtime writes it, carries the reason for a graceful end and is shown as one informational line.
- A wait failure never leaves an injected game running: if the process is still alive it gets a bounded chance to terminate and the result is a failure.

## Errors

`fail()` is the one sink for failures. It always logs and always displays. Each failure has two halves:

- `detail` is for the player: what happened and what to do, with no error codes and no API names. The game path is allowed because it shows where the caster looked.
- `technical` is for the report: symbolic names, codes, digests, broker states. It is shown behind `[D]` and always logged. A standard context block is added to every failure.

A test scans every `fail(con, ...)` line for engineering words. CLI runs print progress through `info()` so an unattended run still narrates the handshake.

## Notification when someone joins

When each side first knows who the other is, the caster flashes its taskbar button until the player returns and plays a sound. This is interactive only.

- The sound is the game's own challenger cue, read from the game folder. If it is missing or not plain PCM, an embedded Windows Asterisk sound is used. It is embedded as a `WAVE` resource because a Wine prefix has no sound scheme.
- Each sound is measured (RMS of its loudest 400 ms) and brought down to -32 dBFS. A sound is never made louder. Output is always 16-bit so an 8-bit source does not lose resolution. Only uncompressed 8- and 16-bit PCM is handled; anything else yields no buffer and the fallback plays.
- The file is read and scaled in memory. The playing buffer is kept until the next call and playback is stopped before it is replaced.

## Logs and session archive

Each non-test run gets `logs/session_<timestamp>_p<pid>/` under the state root. The first block in the log is the compatibility preamble (see [Platform](Platform.md)). The session folder path is shared with the DLL through IPC and transfers exactly or not at all.

A session stays a normal folder while any writer is alive.

- Writers hold a lease: a marker file with the process id and its start time. A marker left behind by a killed process lets a later caster prove the writer is gone. Only "no such process" counts as gone; a recycled PID is detected by start time.
- An unresolved marker brackets process creation itself. If the caster dies inside that call, the folder is kept forever.
- After the caster's log closes and every retained spectator service has stopped, the session is compressed to `session_*.zip` in process with miniz. Every file below the folder is included except the bookkeeping markers. Entry names are UTF-8.
- The archive is verified before anything is deleted: every file present, the right length, and decompressing to the source bytes. Any failure leaves the folder as it was, drops the partial archive and writes a breadcrumb.
- Directory walks fail closed on unreadable directories and never follow reparse points.
- On start, a later caster compacts only abandoned folders that carry a marker from this implementation. Folders without a marker are left alone.
- An empty session folder is removed instead of archived.

Retention deletes `session_*` folders and archives older than the retention window (two days by default). Only names starting with `session_` are considered. A folder with a live writer or of unknown age is kept. Age is the newest write time among the folder and its children. A window of zero turns retention off. Retention runs after recovery and before this session's own folder exists.

## Antivirus preflight

The caster creates a suspended process and injects a DLL, which security products flag by heuristic. The preflight only observes: it opens the caster, the netplay DLL and the wrapper for read and reports a missing or unreadable file before any launch. It stays quiet when `--dll` or `--game` point elsewhere and for verbs that launch nothing.

- "Missing" and "exists but cannot be opened" are separate states.
- The message names antivirus as the likely cause, not the certain one.
- A breadcrumb left by a run that never exited cleanly is surfaced only together with a degraded install.
- On an explicit user action the caster runs the exclusion helper script that ships beside it, with a visible UAC prompt. Nothing here disables or hides from a security product.

## Public IP lookup

`PublicIp` asks third-party HTTPS services for the public IPv4 through WinINet, which is loaded at run time. It is advisory text for display and copy only. No routing decision reads it; the relay's observation of the socket is the authority. A failed lookup settles on "n/a". The worker is detached, and its state lives for the whole process.

## Replay browser

The Replays page renders the replay browser model. Status, compatibility, action availability and disable reasons all come from the model; the page does not re-derive them. Scanning runs on a worker and the page picks up snapshots. Details are on [Replays](Replays.md). Rules that live in the page:

- Folders are listed above replays under one cursor; `..` is the first row outside the root.
- The detail pane sits beside the list only where the Match column keeps its full width with the pane deducted, so widening the window never narrows a row.
- Enter watches, Del moves to Trash (and deletes only inside Trash, after a second press), F favourites, Tab sorts, R rescans, D opens details and then the developer view, L fills the battle log from older replays when it lacks some.
- The battle log is joined to replays by session UUID and drawn for the row under the cursor. An unnamed opponent stays unnamed. When rebuilding the log from files, the side the player was on is asked, never guessed from a nickname, and existing rows are not touched.
- Playback returns to the same query, filter, scroll position and selection, then rescans.
- The replay content root bound into a playback launch is the recorded one, and playback always arms at normal speed.

## Probes and fixtures

`probe --<mode>` launches the game offline into a 1v1 match with a runtime probe active and a time limit; the mode names map to the probe ids in [qoh99_probe.h](../src/qoh99/qoh99_probe.h). The probe writes JSONL evidence and a summary into the session folder, and it waits for the runtime profile to be selected without spending its frame budget.

The game-free launch fixture exercises the launch mechanics with the caster as its own child: state directory probe, environment merge, UDP duplication with the Wine repair, named pipe and events, and suspended child creation with remote module resolution and post-loader confirmation. Each phase reports separately. The child stays alive until the parent has confirmed.

`analyze-layout` compares two `layout_mismatch.txt` dumps and prints only the lines that differ. `analyze-desync` summarises a session's desync dump.

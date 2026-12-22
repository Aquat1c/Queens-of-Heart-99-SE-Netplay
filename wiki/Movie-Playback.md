# Movie playback

This page covers the opening movie: how the wrapper plays it, how it skips it, and how the Indeo decoder is registered.

## The problem

The game plays `System\OPENING.AVI` through MCI's AVI device. That device decodes only through ICM (Video for Windows). The file is Intel Indeo 5 in the December build and WMV3 in the other edition. Current Windows registers no ICM decompressor for either, so the game's `MCI_OPEN` fails. The game then draws the MCI error string, and the player sees a black screen or a title-load error instead of the title screen.

The wrapper answers the game's MCI digital-video calls itself and plays the file through DirectShow. The game's scene logic is untouched. It still opens, plays, positions, stops and closes a device, and it still leaves the scene on its own completion notification or on a key press.

## Files

| File | Role |
|---|---|
| [qoh99_movie_policy.h](../ddraw_wrapper/qoh99_movie_policy.h), [qoh99_movie_policy.c](../ddraw_wrapper/qoh99_movie_policy.c) | pure decision and byte-encoding logic; no Windows or COM dependency |
| [qoh99_movie.h](../ddraw_wrapper/qoh99_movie.h), [qoh99_movie.cpp](../ddraw_wrapper/qoh99_movie.cpp) | the MCI hooks, the DirectShow graph, the decoder registration, placement |
| [movie_policy_tests.c](../ddraw_wrapper/tests/movie_policy_tests.c) | tests for the policy |

The lossless decoder lives in the netplay tree (`game/OpeningMovieCodec.h`).

## The decision

`qoh99_movie_policy_decide()` returns one of three actions.

| Action | Meaning |
|---|---|
| NONE | Do nothing. There is no AVI, so the game skips the intro itself. |
| PLAY | Patch the game's three WINMM MCI imports and serve the movie device. |
| SKIP | Force the game's own "no movie found" state. |

Inputs are two flags: the launcher asked for no intro, and an `OPENING.AVI` exists where the game looks.

Rules:

- No file gives NONE, even when a skip was requested. The game already boots past the intro, and patching the probe to say the same thing adds nothing.
- A requested skip gives SKIP. The caster always requests it. The intro is about 95 seconds long and is not part of any synchronised timeline, so one peer could be at a different scene from the other.
- Otherwise the result is PLAY.

The launcher's request arrives in the `QOH99_SKIP_INTRO` environment variable.

Whether the file can be decoded is not an input. Finding out costs a DirectShow graph, and the decision runs during wrapper startup on the game thread, inside `DirectDrawCreate`. Nothing in install builds a graph or touches COM. A DirectShow video renderer that initialises DirectDraw from that point re-enters the wrapper's own unfinished init and hangs the game.

An unplayable movie is handled where it is discovered: at the game's `MCI_OPEN`. The wrapper accepts the open and reports completion as soon as the game plays it. The game returns to the title screen with no error text, black screen or wait.

Only the first location the game probes is checked (`.\System\Opening.avi`). The game's second probe is a drive-letter scan for `<drive>\Movie\Opening.avi`. If only that one exists, the wrapper leaves the game alone.

## The skip patch

The game has a probe function that looks for the AVI and copies the winning path into a buffer. A failed probe leaves the first byte zero. Startup selects the movie scene only when that string is not empty. "No movie" is therefore a shipped state of the game.

Skipping rewrites the probe to the exact outcome of a failed probe:

```
mov byte ptr [filenameAddr], 0
xor eax, eax
ret
```

The probe takes no arguments and returns `int`, so a bare `ret` is the whole epilogue.

Rules:

- The patch is 10 bytes. Before writing, 11 bytes of the probe's prologue are compared with the expected bytes. More is verified than is overwritten. The one byte the check covers and the patch leaves behind is unreachable after the `ret`.
- A mismatch means a different build, a different edition, or another tool already patched the site. The wrapper logs it and writes nothing.
- The site is read through `ReadProcessMemory`, so an unreadable address is an error and not an access violation.
- The data address and the probe address are the same in both supported builds. The prologue is verified anyway.
- If the skip patch cannot be applied, the wrapper falls back to serving MCI. That is better than letting the game fail its own open and draw the error.

## MCI hooks

Three WINMM imports are patched: `mciSendCommandA`, `mciSendStringA` and `mciGetErrorStringA`.

- `mciSendCommandA` is the whole movie protocol. If patching it fails, install aborts and the other two are left alone.
- The other two only improve behaviour. A failure to patch either is not undone; pass-through is the correct fallback.
- Each hook must have somewhere to forward to. The IAT patcher reports the replaced target, but a patch can succeed and leave it unset. The fallback resolves the function from the already-loaded winmm.

Classification of calls:

- An open belongs to the wrapper only when its element name ends with the leaf name `Opening.avi`, case-insensitively, and the leaf starts at a path boundary. `...\Opening.avi` matches; `...\MyOpening.avi` does not.
- An open with no element name is another device.
- The game also uses MCI for audio. Every command for any other device goes to the real winmm untouched.
- The wrapper hands out one fixed device id from a high, tagged range. Real MCI ids are small, so the two cannot collide.
- Any other command aimed at the wrapper's device succeeds silently. The caller turns an error into on-screen text, and no command in this scene has a failure the game can act on.
- String commands pass through. The game uses them for audio only.
- The error-string hook clears the buffer for the wrapper's device. The game fetches the error text after every open and has a path that draws it.

The game's open uses the flags `MCI_WAIT | MCI_OPEN_ELEMENT | MCI_DGV_OPEN_WS | MCI_DGV_OPEN_PARENT`. Right after opening it asks for the window handle (`MCI_DGV_STATUS_HWND`), stores it, and uses it as the parent for a later open. The wrapper must return a real window.

The MCI parameter blocks are declared by offset in the source. MCI rectangles are (x, y, width, height), not (left, top, right, bottom).

## The DirectShow graph

Everything runs on the game thread. The graph is created, controlled and destroyed from the MCI calls. Completion arrives through `IMediaEventEx::SetNotifyWindow`, which posts to a message-only window that the movie code creates on the same thread. There is no worker thread and no cross-apartment interface use.

Renderer rule: a VMR-9 renderer is added to the graph before the file is rendered, so the graph builder connects to it. The legacy Video Renderer is DirectDraw based, and in this process DirectDraw is the wrapper. It would call back into `DirectDrawCreate`, and the wrapper refuses the `IDirectDraw7` it wants. VMR-9 uses Direct3D 9 and never touches DirectDraw. If VMR-9 cannot be added, the wrapper logs it loudly, because the builder may then fall back to the DirectDraw renderer.

COM: the game initialises COM itself. `S_FALSE` and `RPC_E_CHANGED_MODE` from `CoInitialize` are both normal. The wrapper only balances a call it made.

The video window: `IVideoWindow` exposes no window handle, and the game asks for one. The wrapper owns a child window of the game's window, gives it to the renderer as owner, and reports it to the game. The background is black so a narrow movie letterboxes.

- Nothing is shown until the game asks. The game hides the movie window first and positions it with `MCI_PUT` before play.
- Input the renderer would swallow is forwarded to the game, so a key press still skips the intro.
- Teardown order: detach the renderer from its owner window, release the renderer, then destroy the window. A renderer window left owned by a window that is being destroyed crashes.

A graph can build with only its audio rendered. `RenderFile` returns a success code for a partial render. The code records whether a video renderer was actually connected.

## Source selection

On open, sources are tried in this order:

1. The game's own file through the Indeo 5 decoder, registered for this process only.
2. The mod's lossless copy, `OPENING_LOSSLESS.AVI` beside the game's file, when it is present. It is in the mod's Q99V format and is decoded by the wrapper's own codec, registered in-process with msvfw32 so DirectShow's AVI Decompressor finds it. It is used only when the file exists, the codec registered, and the graph rendered video.
3. The game's file as is. On a machine with neither decoder this plays the audio over a black picture.

If no graph can be built at all, the open is still accepted and the movie is reported finished when the game plays it.

## Indeo 5 registration

Windows 10 and 11 still ship Intel's Indeo 5 decoder: `ir50_32original.dll` behind a small forwarding shim `ir50_32.dll`. Only its Drivers32 registration was removed.

`ICInstall(ICINSTALL_DRIVER)` with the driver's path registers the `IV50` fourcc for this process. It writes nothing to the registry, needs no admin rights and leaves nothing behind.

Rules:

- Use the driver form. The function-pointer form (`ICINSTALL_FUNCTION`) crashes the driver at its first open.
- Candidates are tried in order: `ir50_32.dll` beside the wrapper, `ir50_32original.dll` beside the wrapper, then the system's `ir50_32.dll`. The shipped copy is first because it is the same file on every machine, and under Wine it is the only one.
- Each candidate must also open. A successful `ICInstall` only proves the path was recorded. A candidate that registers and does not open is removed so the next one can take the fourcc.
- Paths are registered in their 8.3 short form. msvfw32's driver lookup stops at the first space. When the volume has no short names, the path is used as is, which works when it has no space.
- msvfw32 is resolved dynamically. The wrapper gains no import and every failure is a log line.

## Completion

The wrapper sends `MM_MCINOTIFY` to the game's window when the movie ends, as MCI would. It is sent at most once per playback. The game's handler stops and closes the device, and a second notification would name a device that no longer exists.

A graph that fails mid-flight reports completion, not an error. The game has no "movie broke" path.

## Placement

The game computes the movie's destination in its own logical resolution, normally 640x480, taken from `SetDisplayMode`. It knows nothing about the wrapper's resizable window.

Placement has two steps:

1. Find where the game's whole logical frame lands in the current client area, using the same letterbox rule as the game's own frames.
2. Place the movie's rectangle proportionally inside that box.

The intro then occupies the rectangle gameplay will occupy, with the same black bars. Scaling straight to the client would stretch a 4:3 movie across a wide window.

Placement is separate from the `MCI_PUT` handler. The window code calls it again on a resize, so a movie that is playing follows the window. It does nothing when no movie is on screen.

While the wrapper serves a movie, the presenter stays out of the way. DirectShow owns the picture.

## Failure policy

Nothing in this subsystem is fatal. Install is idempotent.

| Failure | Result |
|---|---|
| install cannot decide or cannot patch | logged; the game behaves as before |
| the graph cannot be built | the open is accepted and playback completes at once |
| the graph fails during playback | completion is reported; the game leaves the scene |

# Wrapper

This page covers `ddraw_wrapper`: the `ddraw.dll` that the game loads in place of DirectDraw. It emulates the DirectDraw surfaces the game draws into, presents the finished frame through Direct3D 9 or GDI, owns the window, and hosts the overlay.

The overlay, menus and HUD are on [Menus and overlay](Menus-and-Overlay.md). The opening movie is on [Movie playback](Movie-Playback.md).

## Files

| File | Role |
|---|---|
| [ddraw.c](../ddraw_wrapper/ddraw.c) | DirectDraw objects, frame-commit detection, pacing, window and display modes, hotkeys, startup patches, exports |
| [ddraw.def](../ddraw_wrapper/ddraw.def) | the export table |
| [surface_ops.h](../ddraw_wrapper/surface_ops.h), [surface_ops.c](../ddraw_wrapper/surface_ops.c) | pure surface geometry, pixel copies, format identity, the frame-commit classifier, the letterbox rule |
| [surface_gdi_bridge.h](../ddraw_wrapper/surface_gdi_bridge.h), [surface_gdi_bridge.c](../ddraw_wrapper/surface_gdi_bridge.c) | `GetDC`/`ReleaseDC` on an emulated surface |
| [qoh99_presentation_policy.h](../ddraw_wrapper/qoh99_presentation_policy.h) | presentation mode, renderer backend and historical-render policy; pure |
| [render_dx9_imgui.h](../ddraw_wrapper/render_dx9_imgui.h), [render_dx9_imgui.cpp](../ddraw_wrapper/render_dx9_imgui.cpp) | the D3D9 presenter, device lifecycle, and the whole overlay |
| [ddraw_log.h](../ddraw_wrapper/ddraw_log.h), [ddraw_log.cpp](../ddraw_wrapper/ddraw_log.cpp) | the wrapper log |
| [ddraw_pe.h](../ddraw_wrapper/ddraw_pe.h), [ddraw_pe_shim.cpp](../ddraw_wrapper/ddraw_pe_shim.cpp) | C entry points and a rollback transaction over the shared PE/IAT parser |
| [qoh99_instrument.h](../ddraw_wrapper/qoh99_instrument.h), [qoh99_instrument.c](../ddraw_wrapper/qoh99_instrument.c), [qoh99_instrument_policy.h](../ddraw_wrapper/qoh99_instrument_policy.h) | opt-in memory-diff instrumentation |
| [input_display_layout.h](../ddraw_wrapper/input_display_layout.h) | input viewer geometry; pure |
| [tests](../ddraw_wrapper/tests) | host tests for the pure parts, plus two script tests that slice production source |

## What the game calls

The game uses two exports.

- `DirectDrawCreate(guid, &dd, NULL)`. The aggregation argument is always null. The game then calls `QueryInterface(IID_IDirectDraw2)` and drives everything through that pointer: `SetCooperativeLevel`, the five-argument `SetDisplayMode`, `CreateSurface`, `CreatePalette`, `CreateClipper`, `GetDisplayMode`, `RestoreDisplayMode`, `WaitForVerticalBlank`.
- `DirectDrawEnumerateA`. The game's callback skips the entry whose driver GUID is null and keeps enumerating. The wrapper reports one device, the primary display, with a null GUID. The game's context then stays null and it falls through to `DirectDrawCreate(0, ...)`. Reporting a non-null GUID would make the game build and release a throwaway object, so the null GUID is required.

The other exports in `ddraw.def` exist because the export table is fixed and checked by the distribution verifier. None of them reports success for work it did not do:

- `DirectDrawCreateEx` refuses `IDirectDraw4` and `IDirectDraw7`. The wrapper's object has an `IDirectDraw2` shape and must not be handed out under a different vtable.
- A non-null aggregation argument returns `CLASS_E_NOAGGREGATION`.
- `DirectDrawCreateClipper` builds the same clipper object the interface method does.
- The four enumeration exports call the callback once, for the primary display, whatever flags were asked for.
- `DllCanUnloadNow` always returns `S_FALSE`. The DLL owns a window subclass, IAT patches and a D3D9 device.
- `DllGetClassObject` returns `CLASS_E_CLASSNOTAVAILABLE`. COM activation is not implemented.

Every export is a legal first entry point, so each one runs lazy initialisation first.

## DirectDraw objects

### The DirectDraw object

One vtable with 24 slots in SDK order serves both `IDirectDraw` and `IDirectDraw2`. Slot 21 is the five-argument `SetDisplayMode`. The three-argument form is never used; a three-argument stdcall in that slot would corrupt the caller's stack. Unknown interface ids are refused with `E_NOINTERFACE` and a log line.

The game creates and at once releases a throwaway `IDirectDraw` at init to read the display mode. A display re-init also releases the main one while the window lives on. Runtime teardown therefore does not run on an ordinary `Release`. See [Lifecycle](#lifecycle).

`GetDisplayMode` is called before any `SetDisplayMode`. It reports 640x480 at the emulated depth, because the game's asset loader needs a 16-bit display and the size feeds its windowed-mode buffers.

`SetCooperativeLevel` subclasses the game's window procedure and tries to install the keyboard hook. It does not lay out the window. The game calls it on every focus change, and a `SetWindowPos` there causes a repaint while the back buffer may be half cleared.

`SetDisplayMode` records the mode (8-bit palettised or RGB565), stores the game's logical resolution for the movie code, sets the 1x windowed layout, and arms the display restore.

### Surfaces

The surface descriptor is laid out by hand at exactly 108 bytes to match the 32-bit SDK struct, with a compile-time size guard.

- The game's asset loader only works at 16 bits per pixel. It fails to decompress image files at 8 and 32. Everything the game sees defaults to RGB565.
- A surface's storage size is not its colour format. RGB565, RGB555 and A1R5G5B5 are all two bytes. The exact format stays with the surface through the bridge and the presenter. Nothing picks RGB565 from a bytes-per-pixel value.
- A descriptor can carry the pixel-format flag with an all-zero format block. That is not a format request; the display-mode default is used.
- Pitch is the width times bytes per pixel, rounded up to 4 bytes, with overflow checks.
- The primary surface takes the display-mode size and gets an attached back buffer automatically. `GetAttachedSurface` returns that surface with an extra reference.
- The game queries surfaces for `IDirectDrawSurface3` and receives the same object. The vtable has 36 version-1 slots plus 4 more for the version 2 and 3 methods, so a call past the version-1 end lands on a stub.
- Releasing a surface releases its back buffer, clears the owner's primary pointer, clears the frame-source pointer if it named this surface, and discards any open GDI scratch without writing it back.

Lock rectangles are validated, not clipped. A null rectangle means the whole surface. `BltFast` clips the source rectangle and the signed destination origin together, so the two stay aligned pixel for pixel. An unscaled copy within one buffer uses `memmove` order. A scaled copy within one buffer needs a caller-supplied scratch buffer.

### Clipper and palette

The game's windowed init creates a clipper, sets its window, and attaches it to the primary. `CreateClipper` must succeed or the game aborts display init. The clipper only holds state; presentation ignores clip lists.

The palette object has the 7 SDK slots. Entries are stored already converted from `PALETTEENTRY` to `RGBQUAD` order.

### GetDC and ReleaseDC

GDI never draws directly into an emulated 16-bit surface.

1. `GetDC` converts the RGB565 surface into a cached top-down 32-bit BGRX DIB and returns a memory DC protected by `SaveDC`. It is never the game window's DC.
2. `ReleaseDC` restores the DC, calls `GdiFlush`, and only then converts the scratch back to RGB565.

Rules:

- Only exact RGB565 is accepted. Indexed, RGB555 and A1R5G5B5 surfaces return `DDERR_UNSUPPORTED`. There is no invented grey palette and no reinterpretation by byte size.
- If `RestoreDC` or `GdiFlush` fails, the scratch pixels are not committed. A CPU read of DIB bits is only valid after GDI has flushed.
- A mismatched DC is rejected without ending the open acquisition.
- The presentation disposition is read once, in `GetDC`. `ReleaseDC` does not ask again, because a rollback scope can end between the two calls. Scratch pixels are copied back only when that captured disposition is a visible one.
- The DIB's physical width includes the source row padding, so Windows computes the same pitch as the emulated surface.

A format rejection is counted separately from nested-DC and lock conflicts (`unsupportedFormatRejects`). It is the one `GetDC` failure caused by the surface itself, and the game does not notice it. The first three are logged at the normal level with the surface's actual format. The counter appears in the periodic summary at the normal level: on the first 8 presents and then every 300th.

A bounded capture of one native GDI ellipse transaction exists for diagnosis. It is off unless `QOH99_DDRAW_EFFECT_DIAGNOSTIC` is exactly `1` and records at most three events. It samples the top centre of the bounding box, which lies on the ellipse outline; a corner lies outside the ellipse and would only show background.

## The 320x240 canvas and the frame commit

The game renders each frame into a 320x240 offscreen surface. Its present routine then copies that whole surface onto the primary. In windowed mode the game uses the window client's screen-space rectangle as the destination. The emulated primary is logically 640x480 at the origin, so writing there would clip the frame away.

The wrapper recognises that copy, treats its source as the completed frame, presents the 320x240 surface through its own geometry, and ignores the game's destination coordinates. The primary write is skipped.

This copy is the only game-frame boundary. Rollback and instrumentation state advance only there. Rendering can happen for other reasons (paint, resize, fills, lock and unlock), and none of those is a frame.

`ddw_is_qoh99_frame_commit` in [surface_ops.c](../ddraw_wrapper/surface_ops.c) is the classifier:

- The source must be a full-surface read of the 320x240 back buffer and the target must be the primary. Sprite and UI drawing goes into the offscreen back buffer. The KO zoom magnifies a sub-rectangle. Neither presents a whole source to the primary.
- The destination may be any size at or above 1:1. The game recomputes its destination from the window's client area on every present, so the destination is whatever size the window is. A classifier that requires a fixed destination size stops detecting commits when the window is resized: nothing publishes and the picture freezes while the simulation runs on.
- A destination below 1:1 is refused. The present routine does not downscale.
- An upper bound on the destination uses the same ceiling as the persisted-geometry loader.
- The primary's own size must be one of the game's modes. That comes from `SetDisplayMode`, not from the window.

The fullscreen-320 display configuration presents with `BltFast` because primary and back buffer are both 320x240. That full-source copy is the same commit boundary.

A primary `Unlock`, a blit or fill onto the primary, and `Flip` also ask for a present, as non-canonical ones. Offline these show the primary directly; under netplay pacing they are declined (see [Who owns pacing](#who-owns-pacing)).

Until the first commit, and for 8-bit content, the wrapper presents the primary or its back buffer. The palette is resolved in the order back buffer, primary, blank.

Frame pacing runs at the last boundary before the present, not at dispatch admission. Pacing earlier let native work variation turn a stable long-term rate into short and long visual pairs.

## Presentation dispositions

The netplay DLL scopes a presentation disposition around a native tick. The policy is in [qoh99_presentation_policy.h](../ddraw_wrapper/qoh99_presentation_policy.h).

| Disposition | Meaning |
|---|---|
| Normal | a visible tick; full redraw and publish |
| SuppressHistorical | a rollback or spectator catch-up tick; nothing is shown |
| CorrectedFinal | the last tick of a correction; full redraw and publish |

Surface pixels are presentation state and are not part of rollback state. During a suppressed tick:

- Frame fills and copies can be skipped. The next visible tick rebuilds the 320x240 frame.
- Fills of offscreen resources still run. Native stage setup fills the critical-hit flash textures during hidden boot ticks.
- The completed-frame copy is never skipped as a boundary. It still commits the native tick and records a suppressed present. The wrapper and DLL compatibility handshake depends on observing it.
- `Flip` during a suppressed tick does not consume another wall-clock frame deadline.

The wrapper reports a versioned proof that it calls the frame-boundary callbacks: an acquire callback that returns a value, and completion callbacks for a successful and a failed publish. The post-publish callback fires only after an actual D3D9 or GDI publish. The DLL uses its timestamp for cadence proof and to extend the next slot's minimum spacing.

## Who owns pacing

One owner paces frames.

`EFZDDRAW_SetFrameLimit(fps)` is the handoff. A value of 0 disables the wrapper's throttle; the injected rollback runtime then owns the single frame deadline. A non-zero value restores the wrapper's limiter, for standalone use and for a clean netplay teardown. The limit is published through interlocked scalars, and the game thread re-anchors its own deadline on its next call. This avoids a torn cross-thread deadline write and two limiters charging the same frame.

While netplay owns the clock:

- Only the completed-frame copy may publish. Paint, geometry changes, fades, generic primary operations, `Flip` and `Unlock` must not expose the live surface between canonical ticks.
- Repaints for resize, expose and F11 use the last-published-frame snapshot. The live surfaces may hold mid-rollback pixels. A snapshot repaint is outside every pacing and disposition counter.

Two different questions exist and must not be merged:

- "Who drives presentation timing" (`qoh99_netplay_owns_pacing`). Visible replay playback answers yes.
- "Does a remote peer depend on the game thread" (`qoh99_netplay_owns_network_pacing`). A local replay answers no.

Guards whose hazard is stalling a peer use the second. Using the first for them disables the Insert menu during replay playback. If the DLL predates the second export, the wrapper falls back to the first, which is the more restrictive answer.

`EFZDDRAW_PrepareOverlayDevice` creates the overlay's D3D9 device off the frame boundary. The netplay runtime calls it at its startup barrier, just before it takes pacing ownership, so device setup happens while no peer is waiting. It is idempotent.

## The FPS throttle

The throttle is shared by `Flip` and `WaitForVerticalBlank`. A blocking `WaitForVerticalBlank` sets a flag so `Flip` does not wait a second time.

- When netplay owns pacing the function does nothing, so hidden resimulation stays unthrottled.
- The deadline is absolute and fractional. The counter frequency divided by the rate is not an integer for any useful rate; the remainder is carried so the cadence does not drift.
- The counter frequency is validated once. A sane value is between 1 kHz and 100 GHz. Otherwise frame limiting is disabled with a logged reason.
- The wait sleeps most of the interval. Below 2 ms to the deadline it yields with `SwitchToThread`, falling back to `Sleep(0)`.
- The yield loop is bounded twice: 20000 iterations and 100 ms of wall time. The iteration cap covers a fast spin. The wall-clock cap covers a counter that stops advancing.
- When more than one frame behind (a pause, a modal move loop, a device reset), the deadline is re-anchored. There is no catch-up burst.
- A timer-resolution request is balanced by a release when pacing is handed over or the display object goes away. winmm is resolved dynamically, so a Wine prefix without it only loses the timer request.

A cadence line is logged about once a minute at 60 Hz.

## Repainting a held frame

The game renders from inside its own gameplay tick. When training holds the simulation (its own pause, or its menu being open), the tick returns before the draw-list flush. No copy happens, so nothing presents and the overlay cannot composite.

`EFZDDRAW_PresentHeldFrame` is the repaint for that case. It is presentation only:

- It never commits a frame, never consumes or reports a presentation slot, never fires the publish callback and never re-stores the snapshot. It is the repaint a paint message performs, reached from a different trigger.
- It reads and writes no game state. The caller, on the game thread inside the game's own frame gate, decides when.
- It returns true only on an actual publish.

Rate limit: the ceiling is twice the configured frame limit (half a frame interval between repaints). The caller's natural cadence already is the frame interval. A ceiling placed exactly on that interval would decline about half the repaints, and a declined repaint does not advance the timestamp. The bound exists for a runaway caller only. If the configured limit is 0, a defined floor is still used.

## Presenting

`present_frame` stands down while the opening movie is running. DirectShow owns the picture from a child window.

Placement uses one rule, `ddw_letterbox` in [surface_ops.c](../ddraw_wrapper/surface_ops.c): as large as fits, centred, black bars for the remainder. The game's frames and the opening movie both use it.

The accelerated path is tried first. It is independent of overlay visibility and source format; the D3D9 presenter accepts 8-bit indexed and RGB565 frames. Lifecycle work is only requested from the present; the window message path performs it.

The GDI path is the fallback:

- The reason the accelerated path declined is logged once per distinct reason.
- Only the bar regions are filled black, not the image area. A full clear shows as a flash through the compositor.
- `SetBrushOrgEx` is called after selecting the halftone stretch mode.

A successful publish stores the last-published-frame snapshot.

## The D3D9 presenter

All of this is in [render_dx9_imgui.cpp](../ddraw_wrapper/render_dx9_imgui.cpp).

### Device lifecycle

`CreateDevice`, `Reset`, `TestCooperativeLevel` and the final `Release` run on the focus-window thread. Direct3D 9 fullscreen cooperative ownership requires it. Requesters publish the newest desired generation and post one private message, `WM_QOH99_D3D_DEVICE_WORK`. The window procedure is the only lifecycle owner. The handler reads the latest published values, not message payload copies, so requests coalesce. A request that arrives during lifecycle work is re-posted after the current one settles.

One state word holds the device state.

| State | Meaning |
|---|---|
| idle | no device; creation may be requested |
| pending | newest request posted to the focus-window thread |
| ready | device usable from the game thread |
| failed | last attempt failed; retry after a backoff |
| in-frame | the game thread holds a frame open; lifecycle work must keep out |
| working | the focus-window thread is inside lifecycle work |
| fallback-ready | typed GDI fallback, no D3D device |

Rules:

- The game thread claims in-frame with a compare-and-swap for the whole frame. If the claim fails, the frame publishes through GDI and the device is picked up next frame. No thread can reset or release the device, or invalidate the font atlas, under an open ImGui frame.
- Device work requested from inside an open frame is remembered and issued after the frame closes, by the same thread.
- A nested present does nothing. A `SetWindowPos` from inside the menu delivers a size message synchronously and repaints back through the presenter while the outer frame is open; the nested call returns and the caller uses GDI.
- While the worker owns the presenter, the game thread reads none of its state, including the provider pointers, and stops feeding window messages to ImGui. On the first frame after the handover, ImGui's key and mouse state is cleared, because a release can be missed across the transition.
- A hard creation failure backs off for 5 seconds. A device that is only still lost (fullscreen app in front, display asleep, driver reset) is retried promptly.
- Drag-resize requests are coalesced over 120 ms. A single change (maximize, restore, F11) resets at once because no request preceded it.
- The window frame is captured before an exclusive-mode request is queued. Repeated requests keep the first captured frame.
- The mode actually applied is compared with the requested one. Otherwise an exclusive device could survive a windowed request.

### Device loss and reset

- Every `D3DPOOL_DEFAULT` object must be released before `Reset`, or `Reset` fails with `D3DERR_INVALIDCALL`. That includes the sharp-bilinear render target and any consumer's objects on the shared device.
- Consumers are told through a phase notification: phase 0 means invalidate, phase 1 means recreate. Every invalidate and recreate in the module goes through one latched pair, so a phase is never sent twice or lost. Phase 0 is sent while the device is still alive. A new device publishes phase 1.
- Each ImGui DX9 backend call runs with its owning ImGui context current.
- A failed `Reset` has already invalidated every default-pool object. The code never stops there; it rebuilds the device outright so the matching phase 1 always arrives.
- `D3DERR_DEVICENOTRESET` and `D3DERR_DRIVERINTERNALERROR` go to `Reset` and, if that fails, to a full rebuild. A device that is not resettable yet is kept and retried soon.
- `CreateDeviceEx`, `Reset` and `ResetEx` may rewrite the parameter block. Geometry comparisons and telemetry use the explicitly requested configuration.
- With the FlipEx backend, FlipEx stays the only presenter while the window is occluded. The code retries soon and does not mix a GDI frame into the same window.
- A lost device found at present time is only flagged. The next present requests recovery from the worker.

### Backends and textures

`[Renderer] Backend` selects Auto, classic D3D9, D3D9Ex with FlipEx, or the GDI diagnostic path.

The frame texture is a managed texture on classic D3D9 and a lockable default-pool dynamic texture on D3D9Ex, where the managed pool is invalid. A creation failure is logged with the pool and usage.

Upload failures are logged as one of two kinds: the source format was never presentable, or one raw 16-bit value failed to decode under an accepted format. The second is logged with its position and raw value.

### Scaling

The frame quad is drawn with a half-texel offset for D3D9's pixel-centre convention.

With linear scaling off, the frame is point-sampled. With it on, the presenter uses sharp-bilinear scaling:

1. Point-upscale the source into a render target at the largest integer multiple that covers the destination in both axes. The multiple is capped at 6, which covers 4K.
2. Linear-downscale that target to the exact letterboxed destination.

For an exact integer-multiple destination this is a 1:1 blit. If the render target cannot be created, the presenter draws directly with the configured filter and logs the failure. The render target is a non-power-of-two default-pool texture, so it is the likeliest place for a driver to refuse.

### Telemetry and logging

Presentation telemetry is bounded and allocation-free. A D3D decline followed by a GDI publish is one logical entry. Normal logs carry percentile summaries, never a line per frame. Every `Present` result is recorded; the logger collapses the steady-state success. The D3D9 adapter description is logged once per process, which is how DXVK, WineD3D and a native driver are told apart.

## Window and display

### DPI

The process is made DPI-aware, per-monitor when available, before the game creates its window. The game executable has no manifest; without this, Windows virtualises it on scaled displays and the frame is blurry or cropped. The call is resolved dynamically and made from `DirectDrawCreate`, not from `DllMain`.

Non-client border sizes are taken for the window's current monitor DPI. The work area used for sizing is the one of the monitor the window is on, not the primary.

### Sizing

- The windowed window is resizable. A drag keeps the game aspect continuously and snaps to integer multiples of the game resolution when close to one. Holding Ctrl sizes freely. Integer scales are the only sizes where nearest-neighbour stretching has even pixel columns.
- The minimum client size is 1x.
- A DPI change adopts the system-suggested rectangle.
- A new window is centred at an integer scale on the current monitor's work area.
- Borderless covers the monitor the window is on. Leaving borderless puts the window back where it was, if that spot still exists on some monitor.

### Presentation modes

`[Window] PresentationMode` holds Windowed (0), Borderless (1) or Exclusive (2). The older `Borderless` key is read when `PresentationMode` is absent. The value is local presentation intent and is not part of any peer or wire identity. F11 toggles between windowed and the last fullscreen kind.

### Display persistence

The ini mirrors the current state. Every change writes through immediately, so a mid-session display re-init re-applies the latest choice. The keys are `PresentationMode`, `ClientWidth` and `ClientHeight` under `[Window]`.

Boot always starts at 1x. Enlarging the client before the game has drawn its first frame makes the game publish magnified or partial content. The restore is therefore deferred:

1. `SetDisplayMode` leaves the window at the 1x layout and arms the restore.
2. After 2 published frames, the publish path posts `WM_QOH99_APPLY_DISPLAY`. One frame proves the game owns its surface; the second is margin for a partly drawn first publish.
3. The window message path applies the persisted choice, through the same code an F11 press or a drag-resize uses.

Rules:

- The restore is posted, never run inline. A `SetWindowPos` inside a present re-enters the presenter and, under netplay pacing, could charge a second presentation slot to one frame.
- It runs once per process. After it has run, a later re-init sizes straight to the choice.
- The live client size is not persisted during the restore. At boot it is the temporary 1x size.
- For a borderless restore, the F11 return rectangle is prepared from the persisted windowed size first.
- `SetWindowPos` dispatches messages synchronously. A flag marks a geometry change in progress so those messages do not save the fullscreen client area as the windowed size.
- A maximize during a paused replay's first frame supersedes the delayed restore.
- Values are validated on load and clamped to the monitor work area when applied. A corrupt or absent ini leaves the defaults.

`WindowScale` stays 1 by default for the same boot reason.

### Window messages

The wrapper subclasses the game's window procedure.

- Paint always re-presents the current frame, through the netplay-safe path. Background erase is suppressed.
- Size and end-of-move repaint the frame, re-place a playing movie, and still fall through to the game.
- `WM_MOVING` is never forwarded. The game's own handler pins the drag rectangle while its fullscreen flag is set, which makes title-bar dragging impossible.
- Activation messages are forwarded so the game can release and reacquire DirectInput.
- F1 is swallowed. The game's handler re-initialises the display and tears the presentation state down. F1 is a pure window-message path in the game, so dropping the message is a complete fix. It is dropped before the overlay sees it; nothing in the overlay binds F1.
- Destroy releases the runtime. See [Lifecycle](#lifecycle).

### The keyboard hook

A low-level keyboard hook catches the wrapper hotkeys even when the game swallows keys.

- The hook callback does nothing but post `WM_QOH99_HOTKEY` to the window and return. Windows silently removes a low-level hook that exceeds `LowLevelHooksTimeout` (300 ms by default), and the hotkey is then dead for the session. The window procedure does the work.
- It accepts any window in the game's foreground chain, so an owned window holding focus does not disable F11.
- The hook is optional. Wine, a restricted session or a compositor can refuse or drop it. Installation is retried a bounded number of times and a failure is logged once.
- The window procedure is the authoritative path. It handles the hotkeys itself when no hook is installed. It only does so when the hook is absent, so one key press does not fire twice.
- Replay actions stay ordinary window messages, so their keys are not swallowed outside an active replay.

Hotkey bindings live in `[Hotkeys]` in the ini. The caster derives them from the controls profile and writes them. Values are physical DirectInput scan codes. An empty value means unbound; only a missing key receives the legacy default.

### Cursor

The game hides the cursor through the display counter, so setting a cursor shape cannot bring it back. The wrapper raises or lowers the counter to the wanted state. The loop is bounded at 32 steps; a counter that never crosses zero would hang the game thread. On giving up it logs once.

The cursor shows on mouse movement and hides after 2500 ms idle, checked on every present. While a menu is up the menu owns the cursor.

## Settings

`ddraw_wrapper.ini` sits beside the DLL. If it is missing, the compile-time defaults are used and a file is written; a write failure is ignored.

| Section | Key | Meaning |
|---|---|---|
| `Display` | `FpsLimit` | 0 means uncapped; otherwise 30 to 240; default 60 |
| `Display` | `WindowScale` | integer client multiplier, 1 to 8; default 1 |
| `Display` | `LinearScale` | 0 nearest, 1 sharp-bilinear; default 0 |
| `Renderer` | `Backend` | 0 Auto, 1 classic D3D9, 2 D3D9Ex FlipEx, 3 GDI diagnostic |
| `Replay` | `TakeoverDelay` | replay takeover input delay, 0 to 9 |
| `Window` | `PresentationMode`, `ClientWidth`, `ClientHeight` | persisted window state |
| `Hotkeys` | action names | scan codes written by the caster |
| `Overlay` | see [Menus and overlay](Menus-and-Overlay.md) | overlay preferences |

An out-of-range value is logged and replaced by the default. The configured frame limit is published through the same handoff the netplay runtime uses.

Every wrapper setting is written as a live value. The wrapper keeps every user line and places one short generated comment line above each of its settings. The `[Hotkeys]` comments are written by the caster and left alone.

## Startup

### DllMain

`DllMain` runs under the loader lock. On attach it stores the module handle, disables thread notifications, and applies one patch. On detach it sets one flag. It does no logging, file, D3D, hook or lock work.

The one patch is the December build's startup file-date gate. That build refuses to start unless one message file carries a specific modification time. Copying or extracting the game rewrites that time. The gate is replaced with no-ops, which is the state the other supported build already ships in. It lives in `DllMain` because the game runs the check before any DirectDraw call, and the wrapper is statically imported. Only memory-protection calls run there. The site is patched only when it matches the December gate exactly; a site that is already cleared or matches neither shape is left alone. The outcome is latched and logged later by lazy init.

### Lazy init

Every real entry point calls `wrapper_lazy_init()`. It is idempotent and guarded by one interlocked state word (none, running, done). A second thread waits a bounded time for the first, then continues anyway.

Order:

1. Logging, so everything after it can be diagnosed.
2. Config, which publishes the frame limit.
3. DPI awareness, which must precede the game's window creation.
4. The import patches.
5. The full-colour file patch.
6. The opening-movie install, which must precede the game's probe for the AVI.

### Import patches

All import patching goes through the project's single bounded PE parser, `qplat::PeImage`, via the C shim. The shim adds C linkage and a transaction.

- A failure restores every slot the same call wrote. The DirectInput proxy needs both of its entry points patched or neither; a mix gives wrapped and unwrapped devices.
- The pass-through pointers are seeded before anything is patched, so a call that lands in between still reaches the real DirectInput.
- A slot whose current target lies inside the host image is refused. That is a forwarder, a delay-load stub or another tool's trampoline.
- "Not imported" is a normal result and is told apart from a structural refusal.
- A failure to restore page protection after a successful patch is reported.

The locale shims convert the game's CP932 message-box text and font face name and forward to the wide APIs. Without them, a non-Japanese system code page shows mojibake and never matches the font. The two shims are independent; one failing does not undo the other, and both are kept even if a later install fails.

When the DirectInput device loses focus or fails to reacquire, the pad state is reported neutral. The POV fields are set to `0xFFFFFFFF`; zero there reads as up.

### Full-colour mode

The game draws its effects only in full-colour mode. The setting is bit 0 of a flags word in the active profile in `SYSTEM\QOHcnf.key`. Only the game's separate config tool writes it, so an install that never ran the tool has no effects.

The launcher patches the file before the process exists. The wrapper patches it too, as a fallback for a launch that does not go through the launcher. The game reads the file before it calls `DirectDrawCreate`, so the wrapper's edit takes effect on the next launch.

Rules:

- Only the 8044-byte layout is patched. The older 7732-byte layout is left alone.
- The flags word is at `4 + 764 * index + 376`. The active profile index is bounded against the file itself.
- Only bit 0 is set. The no-sound and vsync bits share the word and belong to the player.
- Only the active profile is edited.
- The file is addressed by the same relative path the game uses.
- The live profile in memory is not written. At `DirectDrawCreate` the config is not loaded, and the profile pointer does not point at a profile. A check that the target is writable does not prove it is the right object.

## Lifecycle

Explicit teardown runs from one of two places: the game window's destroy message, or the release of the presenting `IDirectDraw` after its window is already gone. It never runs from process detach. It is one-shot.

Order: stop the movie first (a running filter graph holds a window, an audio device and decoder threads), then release the D3D9 device, the keyboard hook, the timer-resolution request, and write the instrumentation dump.

## Logging

The logging code is compiled into every configuration. Whether it writes is decided at run time.

| `QOH99_WRAPPER_LOG` | Result |
|---|---|
| `0`, `off`, `false` | silent |
| `1`, `on`, `true` | normal |
| `2`, `verbose`, `trace` | verbose |
| unset | bounded in-memory history only, saved on a session issue |

`QOH99_LOG=1` enables continuous logging for the whole session.

Destination: `ddraw_wrapper.log` in the session directory when `QOH99_NETPLAY_SESSION_DIR` is set, otherwise beside the wrapper. The file is opened for append. Several processes share one session directory, so the file is never truncated or rotated.

Volume control is always on:

- Identical messages inside a time window collapse into "repeated N times".
- A global lines-per-second ceiling drops the excess and reports the drop count.
- The file has a hard cap of 4 MB, or 16 MB when verbose. Past the cap the logger stops.

The level gate is an inline load, so a silent build pays one relaxed read per call site. All entry points are safe from any thread except under the loader lock. At process detach the logger only sets a flag; later writes are no-ops.

The renderer logs every failure and fallback at the normal level and routine per-frame successes at verbose.

## Instrumentation

[qoh99_instrument.c](../ddraw_wrapper/qoh99_instrument.c) diffs tracked memory regions across frames to produce a verified list of regions that change, for savestate work. It is off unless `QOH99_DDRAW_INSTRUMENT` is exactly `1`. When off it creates no log and scans no memory.

- It is called once per game frame, at the frame-commit boundary.
- It tracks the two physical match-state blocks and a window at each fighter pointer. A changed fighter pointer starts a new baseline.
- It resets the accumulation when a match starts and dumps when it ends. Match edges use the scene state. The "in match" flag is set only in netplay matches and stays 0 in local ones, so it is not used as a gate.
- A periodic dump runs inside a tracked match so data survives an abrupt close.
- F2 resets the accumulation and F3 dumps. Both keys are passed through to the game.

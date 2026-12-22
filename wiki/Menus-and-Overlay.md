# Menus and overlay

This page covers everything the wrapper draws on top of the game: the netplay HUD, the input viewer, the replay transport readout, the training status lines, the hitbox overlay, the two training menus, and the palette editor. All of it lives in [render_dx9_imgui.cpp](../ddraw_wrapper/render_dx9_imgui.cpp), with the ABI in [render_dx9_imgui.h](../ddraw_wrapper/render_dx9_imgui.h).

The device, the frame boundary and the window are on [Wrapper](Wrapper.md).

## Ground rules

- The wrapper owns one ImGui context and one D3D9 device. Everything is drawn on the presentation thread, inside the present.
- The overlay is presentation only. It reads no game memory for the training and replay features; it draws what the injected DLL publishes and enqueues commands. The palette editor is the exception and is described in its own section.
- Every bridge from the injected DLL is a set of callbacks registered with an API version. Passing null de-registers. An incompatible version nulls the callbacks and is remembered, so the menu can name both versions. A missing overlay with no explanation is the one mixed-binary outcome a user cannot diagnose.
- Every text field in the presentation ABI is UTF-8. The wrapper never interprets session or native code-page bytes.
- A status struct is memset before each poll. A provider that returns success without writing then yields zeros, not stack contents.
- Nothing is cached across a failed poll. A stale snapshot that outlives its session is the one way an overlay could paint over content it must not.

## When the overlay draws

Two signals exist and they are different:

- "Menu is capturing input" (`menuVisible`). It drives input suppression and window-message routing.
- "The renderer should be invoked". True when the menu is open or an always-on overlay has something to draw. If the consumer's wants-draw callback is unset, the input-visible signal is used.

The ImGui path is also needed when an input-viewer provider or a replay-transport provider is registered. During replay playback no other provider exists; without that clause no ImGui frame would run and no D3D9 device would be provisioned.

A visible overlay does not capture the keyboard. While the menu is closed, the window-message handler returns before ImGui sees any message, so ImGui's key state stays empty and input suppression keys on `menuVisible` alone.

The replay transport keys are handled ahead of the device guard. A viewer can pause a replay on a machine where no D3D9 device can be created.

### Layers

`WrapperOverlayDrawList()` chooses the draw list for everything drawn without an ImGui window: the netplay HUD, the generic overlay, the input viewer and the replay transport.

- Menu closed: the foreground list.
- Menu open: the background list, so the menu sits on top of the overlays.

This is a layer choice and never a visibility gate. "Background" is relative to ImGui windows only. The game frame is not an ImGui list; it is drawn as raw D3D9 earlier in the same scene, and every ImGui list composites on top of it. Opening the menu cannot hide the input viewer.

### Opening and closing the menu

`EFZDX9_Presenter_ToggleMenu` flips `menuVisible` unconditionally. That flag is the only thing that asks for a device in the offline case, so gating the flip on a ready device would make the key do nothing forever. The provider capture handshake reads state the device worker may be rewriting, so only the handshake is deferred while a device request is in flight.

A deferred capture handshake runs at the top of every present, whether or not a frame is drawn. Closing the menu releases training's hold on the player's controls; a device that never comes back must not leave the game uncontrollable.

The menu toggle is offered offline only. The wrapper gates it on the netplay runtime not owning network pacing.

### Fonts

- No font is shipped. The atlas loads normal Windows font files, then the file names commonly installed in Wine prefixes, then a GDI fallback that reaches fonts exposed through fontconfig.
- The base atlas size has a small readability bump. The menu and the HUD apply their own persisted scales on top, so each can be tuned without moving the other. The HUD uses the atlas size directly, not ImGui's global scale.
- A second font, ImGui's built-in ProggyClean 13 px bitmap face, is built for the native-style menu. Merge mode is explicitly off for it; inheriting the previous merge setting would fold it into the CJK face. It is ASCII only.
- Cached font pointers are cleared when the context is destroyed. Consumers fall back to the default font on null.
- `WM_IME_CHAR` is consumed and decoded as a packed DBCS pair. The stock backend handles one byte at a time, which splits a Japanese IME commit in the game's ANSI window.

### Language

`[Overlay] Language` in `ddraw_wrapper.ini` is written by the caster at every launch. The wrapper does not keep its own choice. Strings are translated where they are drawn and measured. A string the table does not know is shown in English. Whole sentences are the translation keys, format specifiers included.

## Netplay HUD

The HUD shows player names, a session line (ping, delay, rollback), a match header, and the rematch choice markers. P1 is always drawn on the left and P2 on the right, on both peers.

Layout is wrapper-side presentation. It never reaches the DLL, the simulation or any hash. Positions are stored in the game's virtual 640x480 space and mapped onto the live letterbox rectangle; every size is multiplied by the scale. A stored value of -1 means unset and uses the built-in default.

| Element | Default (virtual 640x480) | Anchor |
|---|---|---|
| P1 name plate | 0, 13 | left |
| P2 name plate | 640, 13 | right edge |
| Session line | 341, 462 | centred |
| Match header | 313, 112 | centred |

The default HUD font scale is 107 percent; the range is 50 to 300. The menu font scale defaults to 135 percent, range 75 to 200.

Names sit in the clear band under the character name plates. The session line sits in the clear band above the game's TIME readout. Lines wider than their budget are clipped with an ellipsis.

The rematch markers draw, under each native option, a caret and the tags of the players on it. Dim means hovering, bright means locked by a confirm. When both players share an option, P1 is on the left. Text is ASCII only.

The HUD status struct is gated on its size. A mixed pair fails the size check and hides the HUD.

The HUD layout editor (View page) has X and Y per element and a reset per element. Edits go to the in-memory layout and to the ini at once. "Preview HUD offline" draws placeholder identity so positions can be tuned without a match. The preview only runs while the menu is open, and the menu only opens offline, so the placeholder cannot draw over a real session.

### The shared bottom-centre slot

Three readouts share the stored session-line position and HUD scale: the online session line, the replay transport readout, and the training frame-advantage readout. They cannot draw together: the net HUD is visible only in a netplay or spectator session, the transport provider is registered only for playback, and frame advantage needs an explicit training launch. The offline preview of the session line owns the slot while it is visible.

## Input viewer

A per-lane strip of the input masks the simulation consumed, newest at the top, drawn over the match.

### Contract

One ABI (`Qoh99InputDisplaySnapshotV1`), two producers (the training runtime and the replay playback runtime), one consumer. It has its own API version, separate from the training UI version, so a training ABI break cannot remove the replay viewer.

- The producer owns the history ring. It folds once per confirmed simulation step and publishes the whole ring. The consumer performs a pure read. History therefore cannot advance on a repeated present, a paused frame or a frame-step hold.
- Mode `NONE` is 0. A zeroed frame, a provider that wrote nothing, and no provider at all each draw nothing. Neither producer exists in netplay, offline versus or spectating.
- Lane index is the game's player index 0 to 3.
- The hold counter saturates and never wraps. At the cap it is drawn as "999+".
- A lane with active 0 is not drawn. An inactive lane publishes a neutral current mask.
- The index of the newest entry is meaningless while the entry count is 0.
- A change of the session id means every derived local must be discarded. Equal step serials on two reads mean nothing advanced.
- History capacity and hold cap are tested for equality, not "at most mine". They are in the frozen prefix; a producer that changed either owes a version bump.
- Directions: neutral is 0, and the eight compass points are 1 to 8 clockwise on screen starting at Right. The renderer indexes its rotation table with direction minus 1.
- An opposing direction pair cancels its own axis only.

The wrapper re-proves the snapshot before drawing. The authoritative check is in the DLL; the two must be kept in step.

### Visibility

The viewer is toggled by its hotkey (Backspace by default) through `EFZDX9_Presenter_ToggleInputDisplay`. The flip touches nothing the device worker owns. The flag is a UI preference and defaults to on. Visibility is that flag AND a producer that published a drawable mode, so defaulting it on cannot show the viewer in a mode with no producer.

`[Overlay] InputViewerSides` chooses which of P1 and P2 show a strip. Lanes 2 and 3 always draw.

Training shows exactly one lane: the one the local human is driving. During a macro record transaction that lane changes from P1 to P2 and the strip moves from the left edge to the right edge. That jump is the cue that the player is now driving the dummy.

### Geometry

All placement arithmetic is in [input_display_layout.h](../ddraw_wrapper/input_display_layout.h), which has no ImGui or Windows dependency and has tests.

- The band is exactly 14 cells tall with no slack. A cell is 15 units in the virtual 640x480 space. The duration column is 30 units. A row has at most 5 glyph columns.
- Top to bottom: the live box (one cell), a gap, the history box. The live row and history row 0 are the same input by contract, so they are separated by a gap, not only styled differently.
- The gap is floored to a whole device pixel, with a 2 px minimum.
- The visible row count is recomputed from the gap. With no slack, a stale count silently drops a history row.
- The scale is one scalar for both axes, the minimum of the two, so glyphs stay square. It is not the HUD's text scale, which is clamped for readability and would shrink the strip at 4K.
- The strip is anchored to the game image's edges, not the client rectangle, so it stays on the picture on a non-4:3 window.
- Lane 0 anchors left and lane 1 right. Lanes 2 and 3 stack one panel further in on their own side.
- If the destination is too small for the live row, the gap and at least one history row, or two panels do not fit side by side, nothing is drawn.

### Drawing

- The strip is a draw list, not an ImGui window. It cannot be focused, hovered or moved and has no settings entry.
- One clip rectangle covers the whole band. A pushed clip rectangle intersects with the current one, so geometry outside it is erased silently.
- Directions are one arrow shape, pointing +X, rotated in 45 degree steps by a literal table of unit vectors. Screen Y points down, so the table is written out and not derived from sine and cosine. The arrow is two convex pieces that overlap; a concave polygon does not fill correctly.
- The glyph centre is rounded to whole pixels. Rounding each rotated vertex would bend the diagonals.
- Neutral draws nothing. The cell is still advanced, so the buttons keep their column.
- A, B, C and D are filled pips with the letter. A row shows one pip per pressed button in that order.
- The duration text is measured and right-aligned in its reserved column at the opposite edge from the glyphs.
- History is newest first, so the newest row never moves.
- The live row shows all four pips, with unpressed ones ghosted, and the label "NOW" in the duration column. It uses the same panel columns as the history rows.

## Replay transport

The pause, frame-step and speed controls for a replay.

- The wrapper mirrors no transport state. Paused, speed, frame and "would a step be accepted" each come from a fresh poll of the runtime's status. A local copy would drift the first time a submit was dropped by a full ring.
- A poll returning 0 means no fresh status. The caller does nothing; it does not substitute a value.
- A key press does one poll and one submit. The submit carries the generation from that poll, verbatim. A press that races a session change carries the old generation and is refused.
- A submit returning 0 means nothing happened: stale generation, unknown command or a full ring. There is no retry. Re-sending would turn one press into two once the ring drained.
- The command numbers are the runtime's enumerators. The wrapper produces only a subset; arbitrary seeks are not available from here.
- Speed is one of six rungs. The readout prints an unrecognised permille as a number.
- The status is a pointer-free struct read through a seqlock. The playback session can be destroyed while the wrapper is mid-poll.

Training has no transport. It owns its pause and frame-step through the training command queue.

The readout draws the frame, the speed and a paused state in the shared bottom-centre slot, plus a separate line naming the resume key while paused. The two state words have the same length so the plate does not change width. It loads the HUD layout itself, because the net HUD's own load sits behind an early return that always fires during playback. Takeover digits use a fixed size, independent of the HUD text scale.

A spectator has no replay transport. While it spectates, the netplay DLL registers a spectator hotkey sink and the same four keys (pause, step, slower, faster) are forwarded there with the same command numbers.

The injected DLL can also ask which physical keys `[Hotkeys]` binds to a named action, so the spectator HUD can name the key that skips to live.

## Training bridge

`Qoh99TrainingStatusV1` is a fixed, pointer-free status snapshot. The command callback only attempts a nonblocking enqueue into the injected DLL's bounded command queue; game work stays on the game thread.

### Version and size negotiation

- The API version is bumped only when a field changes meaning or a callback signature moves. A bump nulls the whole provider, so a mixed pair loses the entire training UI. Adding fields never bumps it.
- The struct has a frozen prefix of 568 bytes. Offsets inside it are permanent. New fields are appended after it.
- Each call negotiates size. The caller passes its own size. The provider writes either exactly the frozen prefix or its whole struct and reports the byte count. The caller accepts a count between the prefix size and its own size, zero-fills the rest, and gates every group on the count covering it.
- A stale wrapper keeps working as its own release did. A stale DLL leaves newer groups disabled with a visible reason.

### Tiers

Each appended group is gated on the named tier the group starts in, never on the size of the whole struct. A size-of-struct test turns into "is the newest build" on the next append and would disable groups whose offsets never moved.

Tiers in order: combat (health, guard gauge, EX, damage and combos, stance, auto-tech), fighter (life components and the raw fighter window), recovery (hold reasons, guard-heuristic counters, resource policies and the neutral predicate, the recovery controller), wall, recovery diagnostics, meter charge, combat tools, action triggers, debug overlay, state log, actor pool, native HUD, native HUD requested, frame trace, frame-advantage gap, contact policy, EX restore target, macro after reset, reduce policy, guard timing, player swap, status message.

Rules:

- Groups that landed in one release share one tier. A later append gets its own constant and its own predicate.
- Static asserts anchor the first field of each appended block at exactly the end of the previous tier.
- The message shown for a missing tier names the tier the disabled group needs, not the newest one.
- Appending a status tier moves several pinned sizes in tests on both sides.

### Licence flags

A tier says the bytes exist in this pair. A valid flag says the native read succeeded this publish. Both must hold.

- A failed read leaves the fields zero and the flag clear. There is no sentinel, because every quantity has a legal zero. The UI says "unavailable" and does not print the zeros.
- `combatReadoutValid` covers the combat numbers and also the life components, which come from the same read.
- `fighterReadoutValid` covers the raw fighter window. It is a different derivation and can fail independently.
- `resourcePolicyValid` covers the neutral and resource block, including the health slider maximum, which is derived from the active match config.
- `recoveryReadoutValid` covers the live half of the recovery block. The settings echoes are always true.
- Hold reasons and the guard-heuristic counters are policy state, not memory reads, and carry no flag.
- The fighter and combat groups are also gated on a match being live. The tables stay readable after a match ends.

### Commands

- Command kinds and enums are append-only and never renumbered. A kind an older DLL does not know is rejected by its ingress validation and shows as a failed enqueue.
- Retired values are kept and never reused, so an old wrapper's press is rejected and not reinterpreted. Size negotiation cannot detect a command whose meaning changed.
- Command ids are monotonic. Zero means "no command acknowledged". Exhausting the id space fails closed.
- One-shot refills are actions and never coalesce. Two presses refill twice.
- The refill kinds carry their target in `value`. The later set-value and policy kinds carry the target or slot in `slotOrSetting` and the setting in `value`. The difference is frozen and must not be unified.
- A refill target of 0 means both sides, so a zeroed payload refills everything.
- Bounds for sliders are mirrored from the DLL so a malformed request is never sent. The DLL range-checks again.
- Capability bits gate features. The three contact policies and damage reduce each have their own bit, because each hooks a different native seam and qualifies separately. Stance and auto-tech ride the dummy-guard bit.

### Drafts

Slider values are drafts, not measurements. They are seeded from the published value at a generation change, a scene change and a menu reopen, and then left alone. Re-seeding every frame would pull a slider out from under the mouse.

The trigger drafts have two extra rules:

- Seed only from a live trigger block. The runtime fills the trigger fields once its contact hooks are ready; a status published earlier has zeros there. The catalog id is in the same block, so zero means "not filled yet".
- When the block is not live, clear the drafts. At character select the runtime has already cleared its configs. A move index is only meaningful against the character it was picked for.
- A trigger config is not sent while the block is down or its catalog id disagrees with the wrapper's.

The default trigger chance in a never-seeded draft is 100, because that is what the first Set sends.

Controls that show a DLL-held value read the DLL's echo, never a local latch. A latched copy makes a second click send the same word, which looks like the click not registering.

## What the menus may say

These rules apply to both menus.

- Raw engine words are shown as numbers with their source, never as invented names. The action-state semantics are unresolved. "action 0x12" is a fact; "state: neutral", "actionable", "hitstun" or "recovery" would be inventions. The posture byte in particular is documented as not proven actionability.
- The neutral verdict is labelled "Neutral (training predicate)". The predicate is sound and not complete: every state it accepts is one a character can act out of (idle, walk forward, walk back, crouch), and it refuses many states a character can also act out of. It is a conservative floor.
- Reaction branch names are the input the branch performs plus where it applies. They are not move names.
- The fatal-cause word is raw and has no decode table. It is never called a hit type.
- The combo accumulators are indexed by the victim's side ("taken") and the match records by the attacker's side ("dealt"). Labels keep that distinction.
- Signed values travel as 32-bit patterns in unsigned slots and are printed as signed.
- `QOH99_TRAINING_GUARD_AUTO` (value 1) is a qualified but unreleased predictor. The DLL rejects it and the wrapper never offers it. The guard-mode list is therefore mapped by value, not by index. The offered options are Off, All, Adaptive, Stand, Crouch and Air. "All" is the record-reading mode and "Adaptive" is the heuristic mode; neither is labelled plain "Auto".
- An unavailable control states its reason next to it. A tooltip on a disabled widget cannot be hovered, so reasons are drawn inline. Tooltips that must work on disabled items use the allow-when-disabled hover flag.
- A disabled control is drawn dimmed, not hidden. A control that is temporarily unavailable must not look like one that does not exist.
- Warnings about a mode's surprising behaviour are drawn inline when the mode is selected, not only in a tooltip.
- Contact policies override the native decision after the game has checked character, posture and attack eligibility. They do not simulate an input, and the text says so.
- "Blocking" is the game's own name for its forward-tap just-defend.

## Classic menu

The classic menu is an ImGui window. Outside a training launch (netplay, replay) it is the only menu.

### Structure

A sidebar lists task pages, each one click from every other: Quick, Dummy, Triggers, Recording, View, Palette, Keys, Help, Diagnostics. The first four need a training launch. Diagnostics is listed only when Advanced is on.

- The selected page and the Advanced switch persist in the ini (`MenuPage`, `MenuAdvanced`), so reopening lands where the user left it. Advanced is off by default.
- Both values are published to the caller in the same frame. If a page disappears under the cursor (Advanced turned off while on Diagnostics, or a training launch ending), the menu falls back to an available page.
- The sidebar has a fixed width so the content column does not reflow.
- Every page body is drawn inside its own scrolling child, so the navigation stays in place.
- A header above the pages is always visible: the lifecycle word, the "training controls are off" line and the last command failure. The input-viewer bridge version is reported separately there.
- A frame-step button sits at the top right, outside every page. The menu contributes its own hold reason; the button spends one frame credit and returns to the held state.
- The sidebar holds the only route back to the native-style menu, offered while training is present.

Widget rules used throughout:

- Rows of repeated widgets use an ID scope per row and stable `##` suffixes. Changing a visible label must not change the suffix.
- A row helper wraps its items in a group so a tooltip attached afterwards covers the whole row.
- Wrapped coloured text is one helper; ImGui's coloured-text helpers do not wrap.
- A confirm step that changes a button's label also changes its width and ID, so the pointer can fall outside it and disarm it. "Return to character select" is one click.

### Quick

Three sub-tabs.

- Position: five placement buttons, and a separate stronger reset. The stronger reset places the pair at the round-start anchors and asks the game, through its own request mechanism, to put both characters in their idle state. It is not the game's round reset and it leaves the guard gauge and EX meter alone. Which parts landed is reported, never repaired.
- Resources: auto-restore first, then the one-shot refills, then the folded blocks.
  - Auto-restore has two mutually exclusive presets: health only, or all three resources. Both refill missing values while both characters are neutral. The DLL still models three independent policies with five triggers and three targets each; the menu exposes only these presets. A mixed policy state reads as off.
  - The refills are three one-shot buttons on their own fields with a side selector. They are not the game's F4 flag, which makes damage evaporate and gives free EX.
  - The EX restore level: charging with the held control pins the level a refill restores to. A button returns it to full.
  - The held EX charge configuration is folded, because nothing in it happens on click.
  - Set-a-value controls are folded and have their own side selector. The health minimum is 1, not 0. EX at full stocks carries no fraction; the DLL rejects that pair.
  - Criticals and damage reduce are match rules for both sides and sit here, folded.
- Session: pause, which fighter is the dummy, and return to character select.

Pause is training's own hold, expressed as reasons: the player's pause and the menu being open. They compose. Opening the menu while paused and closing it leaves the player paused. Neither is the game's native pause.

Return to character select stays available after an in-match validation failure. It still needs the hook capability and the match scene.

### Dummy

Two sub-tabs.

- Guard and stance: guard mode, guard timing (always, after being hit for a window, until first block), stance, Faultless Defence, Blocking, damage reduce. Stance is suppressed while a guard mode is on, because a guard mode owns both direction axes. The air guard mode holds up-back, so the dummy jumps backward and blocks. The line about the dummy continuing to guard while the menu is open is here.
- Recovery: throw tech first, then the recovery branches.
  - Throw tech is a chance answered at the game's own response decision.
  - Directional recovery is real logical input injected across separate simulated frames. Each branch has a mode (off, earliest, fixed delay, random delay). The end-of-knockdown direction defaults to "Leave it alone", which leaves the game's own behaviour untouched.
  - Delays count admitted steps on which the branch is eligible.
  - A random range whose start passes its end is clamped, not swapped. The DLL rejects a reversed range.
  - If the DLL refuses recovery modes, its published reason is shown below the group. Against an older DLL with no reason field, the wrapper only notes that its request was never echoed.

The old "hold back" auto-tech value is retired. The DLL rejects it and the wrapper does not offer it. Holding one direction never produces the double tap recovery needs; it only made the dummy block.

### Triggers

A table of eight events in ABI order: getting hit, recovering from a block, recovering from a hit, waking up, teching in the air, teching on the ground, teching a throw, blocking (guard cancel). The name list is pinned to the ABI count by a static assert.

Each row has a response (off, a character move, or a recording slot 1 to 8, or a random recording), a delay and a chance. A move and a recording are mutually exclusive. Recording slots that hold something are marked with " *". A "disarm all" control exists. Priority rules and the scheduler's counters are behind a "Details" fold.

Only moves the event can run are offered, through one shared eligibility filter.

### Recording

Recording slots, playback modes, and save states.

- One key drives three phases: place the dummy, record, stop. While placing, Play leaves without keeping anything.
- "After reset" sets what the macro runtime starts by itself after a position reset or a save-state load: nothing, play, or record.
- Save, load and clear send the selected slot in the command. The slot selection command only moves what the menus display.
- A slot with nothing in it, or saved in another match, cannot be loaded.

### View

Everything that changes what is seen and nothing that changes what happens. It serves training and non-training sessions.

- Overlays: frame advantage and its sides, hitboxes, the hitbox style, the per-kind filters and the legend.
- Input viewer: the switch, the sides, and the producer lines that answer "why is nothing showing".
- Game HUD layout: the editor described above, on its own tab.
- Window.

The hitbox setting is a mode: 0 off, 1 the enhanced overlay, 2 the game's own renderer. The checkbox is on or off; the renderer is a separate sticky choice, disabled but not hidden while boxes are off. Both read the runtime status. The hitbox toggle is a policy command, not a synthesized key press, because it drives native state that training's step invariants watch.

### Palette

See [Palette editor](#palette-editor).

### Keys and Help

Keys is a readout of the bindings. Rebinding belongs to the caster's Controls page, which also accepts controller buttons. Outside a training launch a shorter list shows the keys that exist there, including the replay transport keys. The launcher's Controls page is the authoritative legend, because keys keep working when the overlay cannot draw.

Help text is written to be checkable against the code. It does not repeat warnings that a panel already draws beside its own control.

### Diagnostics

Shown only with Advanced on. Four sub-tabs, grouped by the question asked:

- Status: what training and the overlay think is happening now.
- Combat: damage, characters, restore, recovery.
- Tools: the debug instruments and the native game-HUD switches. The debug panel and the state log have no key binding.
- Bridge: raw values for a bug report, including overlay-device health. Non-zero failures, or a rebuild count that climbs while the window is untouched, indicate a lifecycle problem. Resets should tick once per geometry change.

The native game-HUD switches are shared by training and local replay, gated on the HUD owner. Rules:

- Boxes are drawn from the requested masks, not the effective ones. A box drawn from the effective mask ticks itself back on when the DLL cannot honour it.
- Each row that cannot be hidden says so itself.
- Both guard gauges come from one native call, so they are one control that writes both side masks.
- EX and the combo readout also advance state. The DLL runs the original call and discards only what it drew. The switch controls drawing, not scoring.

The idle-test block puts both fighters side by side, one row per clause of the neutral predicate, with the value drawn in the row of the clause it failed. A group whose licence flag is clear shows why, not zeros. Clauses whose raw input is not published show the clause bit and the words "not published". A clause bit is only reported when the predicate ran; an unevaluated clause is unknown, not passed. It also prints the three resource triggers the DLL holds.

The action-state accumulator records every distinct value of the two action fields seen this session, with an entry count and the number of real steps held, most recent first, and copies as plain ASCII.

- It is sampled once per present, from the presenter, not from the menu. Opening the menu holds the game.
- It dedupes on the DLL's step serial, not on presents.
- Rows are keyed on character and value.
- A full table refuses new values and counts the refusals; it does not evict.
- Steps that elapsed between presents are counted and shown as missed.
- A failed read never clears the table and never records a zero. An older DLL logs one field and not the other.
- Only a new training launch clears it.
- It is wrapper-local state. It is never sent to the DLL and never written to disk.

The recovery debugger shows the DLL's eligible bit per branch beside the wrapper's own per-term arithmetic. When they disagree the DLL is right. Its order is fixed: the release-gate reason first, because nothing below can fire while it is closed; the stand-down reasons before the live-readout check, because "could not be read" is one of them; then per-branch policy, the failing value, and the raw fields. Stand-down reasons are labelled as the last admitted step, not as now. The menu holding input capture is itself a stand-down reason. A missing diagnostic field is named as absent, never shown as zero.

Three old tab functions (session, settings, testing) are defined and never called. They read through a mod API that does not exist in this product and would only render "API unavailable".

## Native-style training menu

A second view over the same status snapshot and the same command enqueue as the classic menu. There is no second copy of runtime state, so the two menus cannot disagree. Where a control is gated, both use the same readiness check.

It replaces the classic menu for training only. `[Overlay] MenuStyle` selects it: 0 classic, 1 native-style, default 1. The getter and setter share one cache. If it declines to draw (no pixel font yet, or no game rectangle), the classic menu is drawn.

### Look

- Drawn with draw-list primitives on one list. No ImGui window, widgets or layout.
- Order: a scrim over the game rectangle, the panel, the border, then text. Everything below is clipped to the panel.
- Four colours only, among them white text, a dim translucent field and one accent for the cursor.
- The cursor is a solid right-pointing triangle in the left margin, so labels do not shift.
- Text is snapped to whole pixels and the font scale is a whole number.
- In Japanese the menu uses the default atlas face, because the pixel font has no CJK glyphs.
- On and off are written as words. A missing tick glyph would draw as a box.

### Fitting

The menu is anchored to the game's letterboxed rectangle, with a proportional inset that leaves the health bars, the round timer and the power meters visible.

The scale is chosen to fit, stepping down until the page fits, ending at 1:

- The body must show at least 8 rows. The palette page is a fixed layout of about 21 lines and is fitted as such.
- The tab strip must fit; a strip is wrapped onto more lines when needed.
- At scale 1 with a strip that still needs several lines, the menu draws anyway. That branch must never return early.

### Rows

A page is a flat list of rows rebuilt every frame from the status snapshot. There is no retained widget state.

- Kinds: heading, info, toggle, choice, action, sub-tab strip. Sliders are choices over useful preset values.
- A page holds at most 160 rows. Overflow is reported, not dropped silently.
- A choice normally sends its index as the command value. A value map exists for lists that are not the enum; guard mode needs it. A runtime value absent from the list selects nothing.
- Two slot selectors send the chosen index as the command's slot, not its value.
- A choice can carry one hint per value. The footer then describes only the selected value.
- Info rows own their text. Composed text lives in a per-row buffer.
- Labels passed to a sub-page row are copied. A label built in a stack buffer is gone by draw time.
- A page can name the row the cursor should start on. A picker starts on the current choice. The preference is honoured once on entry.
- The page persists and shares the classic menu's ini key. The row cursor and scroll offset do not persist.

Rows that only change the menu carry tags in the `0xF0xx` range and never reach the command queue. Several tags are bases with a range above them, and the commit handler tests ranges in sequence. Static asserts check that the ranges do not overlap; an overlap makes one row silently do another row's job.

Commit rules:

- Commit is the one place a row becomes an effect. It runs last in the frame.
- When one command carries several settings (guard timing, EX charge, the recovery delay triple), each row resends the others from the status echo, never from a local mirror.
- Set-value rows convert the chosen preset into the command's own unit. Health is absolute out of the runtime's maximum with a floor of 1. EX sends whole stocks.
- The guard-gauge HUD row sends two commands and decides the new state once for both sides.
- Left and Right on an action row do nothing. Only a confirm activates it.
- A choice whose runtime value is not offered selects the first entry on the first press.

### Sub-tabs, sub-pages and grids

- Long pages turn their headings into a second tab strip, showing one section at a time. The transform filters built rows, so command wiring is unchanged. Sections with fewer than three selectable rows fold into their neighbour, and the swallowed heading stays as a separator. Triggers, Palette, Keys and Help do not use it.
- Triggers is a summary list: one row per event showing its whole configuration, or "Off" when nothing is selected. Each opens an event sub-page; the response opens a picker one level deeper. A pick returns to the event page.
- The response picker lists off, every eligible move, then the eight recording slots. It is a grid: rows flow into as many columns as the panel fits. Only pages of plain choices can be grids, because Left and Right mean "change value" elsewhere. Headings span the full width.
- Timing rows for recovery appear only while some branch uses a fixed or random delay.
- Diagnostics is always listed. It is one switch that hands the session to the classic menu with Advanced enabled; both settings are written together.

### Input

- Keys are polled with `GetAsyncKeyState`, not read from ImGui. This is safe only because the wrapper already swallows every input message while the menu is visible.
- Nothing is polled unless the menu is visible and the game window has focus. The call reports the physical keyboard.
- Polling is limited to once per 8 ms (125 Hz). The "pressed since the previous call" bit latches, so a tap during a skipped poll is still reported. That holds only because this is the one caller for these keys.
- One action per press. There is no auto-repeat. The palette channel rows are the exception.
- A press is the latched bit or a new down edge. A tap that goes down and up between two polls still counts.
- Both keys of a pair are polled with a bitwise OR so neither goes stale.
- Back is Backspace, not Escape. Back closes one level per press, deepest first.
- ImGui keyboard navigation is turned off before the frame begins while this menu is up, and restored for the classic menu.
- ImGui gamepad navigation is never enabled. It reads XInput and bypasses the player's bindings.

Controllers arrive from the injected DLL through `EFZDX9_Presenter_SubmitMenuNavigation`. The DLL resolves navigation from the player's own bindings. It returns false when the menu is closed, so the press is left to the game.

- Submissions are an interlocked bitmask plus a saturating count per navigation, capped at 4. The bitmask alone loses the second of two quick presses.
- The menu drains once per drawn frame and applies one step per navigation per frame.
- One keyboard press reaches the menu twice: as a polled edge at present rate, and later as a submitted count from the game thread. The duplicate is suppressed by identity. Whichever side reports first takes the step and leaves a one-press debt against the other. The debt expires after 30 frames.

The DLL also pushes the names of the confirm and cancel buttons for the footer. Until it does, the footer says "A" and "B".

### Cursor movement

- Focus is on the tab strip or in the page body. Up from the top row goes to the strip. Down from the bottom row goes to the strip. From the strip, Down enters at the top and Up enters at the bottom.
- Back from a page goes to the strip; Back on the strip returns to the page.
- A page with nothing selectable (Keys, Help) keeps focus on the strip, and Up and Down scroll the text.
- On a grid, Up and Down move by line in the same column, falling back to the nearest selectable row on that line.
- Hover selects only while the pointer is engaged. The pointer engages when it moves or clicks and disengages when a key or pad button is used. Engagement is resolved before anything reads the pointer.
- The body scrolls in lines and follows the cursor's line. Marks show when there is more above or below.

### Footer and hints

The footer has three lines: two for the hint and one for the key legend.

- The hint replaces a hover tooltip, which would need a mouse.
- A hint is word-wrapped through the font's own layout. A hint longer than its slot scrolls: a dwell at the top, one line at a time, a dwell at the end, back to the top. It is not cut.
- Scroll state belongs to the call site. It restarts when the text or the wrap geometry changes.
- The legend is short and names the buttons the player presses.

## Training status lines

Two lines above the frame-advantage slot, sharing its position and scale.

- Mode holds while the dummy is not itself: pre-record, recording, playing. The runtime derives it from the macro state on every publish.
- Event fades: saved, loaded, reset, slot picked. The runtime's sequence number restarts the fade, so two saves read as two.

The fade runs on wall time in the overlay, not on frames; frames stop while the game is paused. An event holds at full strength for 2.0 s and then fades over 0.6 s. The mode line is furthest from the slot. Modes are coloured by kind; events by whether something now exists that did not.

## Frame advantage and the debug panel

Frame advantage draws only a valid completed value or a trade. Measuring, timed-out and unmeasurable states draw nothing. A result is never kept across a round, select or lifecycle boundary. A live gap (the defender's actionable window before the contact) owns the slot for its short lifetime and is drawn on its own. `[Overlay] FrameAdvantageSides` chooses whose attacks report.

The debug panel has seven fixed rows and up to three rows of live non-fighter actors, four per row. It follows ImGui's global scale. It is raised only from the menu.

## Hitbox overlay

The training DLL sends overlay commands. Each box carries meta bits: owner in bits 8 to 9 (1 is P1, 2 is P2), kind in bits 12 to 15 (box kind plus 1; 8 is the axis line). Commands without those bits are never filtered.

The wrapper filters at the draw loop. `[Overlay] HitboxFilterP1` and `HitboxFilterP2` hold one bit per box kind (0 to 6) plus bit 7 for the axis line; the default is all on. The switches act at once, with no command to the DLL. Only the enhanced style is filtered; the game's own boxes do not pass through the overlay.

The legend's swatches use the same colour constants as the overlay.

## Frame meter

The training frame meter uses its own dedicated provider registration (`EFZDX9_RegisterTrainingFramebarProvider`) and a fixed 272-byte lock-free seqlock snapshot, separate from the 192-command hitbox overlay slot. The wrapper polls the provider statelessly at bottom-centre when `[Overlay] FramebarVisible` is enabled (default off), drawing two chronological 80-cell strips (startup in cyan-green, active in red, recovery in blue, hitstun in amber, blockstun in violet, knockdown in yellow-brown, system in slate) with top invulnerability pips, bottom freeze pips, and left action-boundary dividers.

## Palette editor

Characters are 4-bit. Each sprite pixel is an index 0 to 15, and the colour variant a player picked is applied by offsetting that index. A character's palette holds four 16-colour variants. Each fighter slot has a 256-byte table of those four variants in game memory, and a per-slot byte that holds 16 times the variant.

Every access to a table is bounds-checked against committed, writable memory.

### Making an edit visible

The game runs in 16-bit colour. The presenter receives RGB565 frames with no palette, and the game creates no DirectDraw palette in that mode. The sprite blitter reads a per-player colour lookup table that the game builds from the palette table. An edit to the table is invisible until that lookup table is rebuilt. The editor calls the game's own builder, from the ImGui draw on the game thread, passing the game's current dark-mode flag.

While training holds a frame the game does not blit again, so a rebuilt lookup table changes nothing on screen. The held frame is still re-presented, so the presenter recolours it: a 16-bit to 16-bit remap table, identity except for entries that changed.

- The remap maps from the lookup tables the visible frame was drawn with. Those are recorded on every canonical present. A snapshot from when the editor opened is only right once.
- The remap is rebuilt from identity each time.
- After a real frame the remap is switched off by a null pointer; the table is left alone.
- Limitation: a stage pixel with the same RGB565 value as a changed character colour changes too, until the game draws a real frame.

A presenter-side counter set records how many presents were indexed, had a palette, and had an override applied. The Palette page uses it to say which case is live.

### Files

One file per variant: `<RESOURCE>_<n>.pal`, n from 1 to 4, in a `palettes` folder beside the game. The stem is the character's CHR resource name and n is the variant as a player counts it.

- The format is JASC-PAL: a three-line header and sixteen "R G B" lines. Pixel-art tools read and write it. The game stores B, G, R, X.
- The stem is sanitised: no separators, no drive letters, no parent paths.
- File size is checked first. The floor is 24 bytes. The ceiling is the header plus 256 entries of text.
- A file is parsed into a staging buffer. A truncated file leaves the live palette untouched.
- The resource stems are transcribed from the replay character catalog, which is the authority.

### PaletteSubmit

Every producer goes through one function: the local file loader, a peer's palette, and a recording's palette.

- A submission is 256 bytes (four variants) or 64 bytes (one variant). The spectator stream sends one variant; the receiver splices it into the character's authored table.
- Entry 0 of every variant must be black. It is the transparent key. A blob that disagrees is rejected and the authored palette stays.
- Submissions are queued, not applied. A palette can arrive before the table it belongs to exists. Arrival order does not matter.
- The queue is guarded by a mutex held only for the copy. Producers run on the netplay thread and the IPC worker thread; the consumer is the render thread.
- The submit succeeds while the feature is off, and a log line says the queue will not be applied.

The injected DLL has two calls. Query returns a slot's custom table only when one was chosen. Submit validates and queues.

### Ownership

An ownership mask says which slots this machine may load a local file for. Offline it is all four. In netplay it is the one slot the local player drives. In replay playback it is none. The injected DLL sets it and the change is logged.

The confirm that arms a custom palette travels in the canonical input stream, so both peers see both selectors arm. Without the mask each peer would load its own file onto the opponent's fighter. A slot outside the mask waits for a submitted palette and otherwise keeps the authored colours.

### At character select

`[Overlay] PaletteAutoLoad` gates the whole path. When it is off, a log line says so at the moment a player would expect it to work.

At the colour stage there are two confirm buttons:

- A confirms with the character's own palette.
- A+D confirms with the custom one. The game's selector masks its buttons so that D alone does nothing and A+D reads as its own confirm. The wrapper only observes that D rode along; it injects nothing.

Rules:

- Only the colour stage counts, on the edge out of it. The native handler consumes the confirm in the frame the press arrives, so the previous substate is kept to see the edge.
- The character-pick stage is excluded. A+D there already selects an alternate form.
- Every ring entry gained since the last look is scanned. A press and release inside one displayed frame advance the ring twice.
- Backing out of the colour stage clears the arm.
- Offline, an arm with no file behind it is not an arm.

The game's rule that two seats with the same character cannot share a colour index is relaxed when the blocking seat confirmed with a custom palette that it will really wear. A seat that confirmed with A keeps blocking. The replacement function mirrors the native loop and is installed only after the first 24 bytes of the native function match the known build. In netplay both peers derive the arms from the same input, so both relax the same skips.

### At match start

The palette is applied at match start, on the first present where the game has filled its table.

- A table counts as filled when some entry other than entry 0 is non-black. The match scene becomes current before the game fills the tables.
- The default (authored) table is captured first. The custom table is built from it by replacing only the chosen variant.
- State is keyed on the character byte. A default captured for one fighter is wrong for the next.
- A quick rematch refills the table without passing character select. The refill is recognised when the table equals the captured default while the slot should be wearing the custom palette, and the custom palette is applied again.
- A local file is loaded here, because the character is only known now, then handed to PaletteSubmit. A slot outside the ownership mask loads no file.
- If the file is missing, unreadable or malformed, the authored palette is restored explicitly.
- An all-black table is never painted onto a fighter.

On leaving a match: captured defaults are dropped, the pending queue is cleared, and the game's own tables are zeroed. The tables otherwise still hold the previous match's colours, which pass the "filled" test before this match's fill. The zeroing is invisible, because the blitter reads the lookup tables, and the tables are outside every rollback save region.

### Toggle key

`[Overlay] PaletteToggleKey` is a virtual-key code, default Tab. It acts on the rising edge and only while the game has focus.

- Offline it toggles every slot between authored and custom.
- In netplay it toggles the opponent's slot only; the local custom palette stays on.
- A slot that never loaded a custom palette is not changed.

### The Palette page

The editor is the Palette page of the native-style menu.

- Rows: slot, variant (1 to 4), the colour grid, R, G, B and brightness, undo and redo, then the file actions. The grid is colours 1 to 15 as 5 by 3 swatches; entry 0 is the transparent key and is not offered.
- Selecting a variant puts it on the fighter. The variant byte is hashed gameplay state in netplay, so variant switching is offline only. Colour edits are legal in netplay.
- Brightness is the V of HSV. Brightening black walks up the grey axis.
- Edits publish on every change.
- Save and Load act on the selected variant's own file.
- "Load default" restores the authored colours captured at match start. If none were captured, they are taken on opening the page, only from a filled table that is not wearing a custom palette.
- The channel rows repeat while Left or Right is held. Every other row uses the menu's one-press rule.
- The game's D button hides the whole menu to preview the frame; D or Back brings it back. Input stays owned by the menu. The D key is read from the game's own binding table for P1 when it is a keyboard key; `[Overlay] PaletteEditorHideKey` overrides it for a pad-bound D.
- Ctrl+Z and Ctrl+Y undo and redo.
- A colour picker window and a typed-value box are real ImGui windows. While one is open it owns the keyboard and the pointer completely, and the panel moves to the background list so the window sits above it.
- In the grid, hover only highlights; selection takes a click.
- On a stepped row, a click on the value half steps it; on an action row, a click anywhere commits.
- Two fixed hint slots are anchored to the panel bottom.

Undo and redo: one step is one gesture. Consecutive changes inside a short burst window extend the open step. Entries are whole 256-byte tables, 32 deep. Palettes applied by the system (the confirm loader, the toggle key, a rematch re-apply) move the baseline and record nothing. A character change clears the slot's history.

### Sprite preview

The page shows the edited fighter's current frame, composed from the character's tile data with the palette table applied directly. An edit shows on the same present, with real transparency and no stage pixels.

- The fighter is drawn first, then every live pool entity that uses the same colours.
- The composed texture is cached under a hash of everything drawn and recomposed when it changes.
- A device swap drops the texture and rebuilds it on the current device.
- The sprite has no backdrop and sits on the right, leaving the middle free for the picker.

## Overlay settings

`[Overlay]` keys in `ddraw_wrapper.ini`. Reading a key does not create it; the wrapper writes its defaults so every key appears in the file.

| Key | Meaning | Default |
|---|---|---|
| `Language` | UI language, written by the caster | 0 |
| `MenuStyle` | 0 classic, 1 native-style | 1 |
| `MenuPage` | last page | Quick |
| `MenuAdvanced` | show Diagnostics in the classic menu | 0 |
| `ImGuiFontScalePct` | menu font scale | 135 |
| `InputViewerSides` | bit mask of P1 and P2 | 3 |
| `FrameAdvantageSides` | bit mask of P1 and P2 | 3 |
| `HitboxFilterP1`, `HitboxFilterP2` | per-kind box filter | 0xFF |
| `PaletteAutoLoad` | custom palettes at character select | 1 |
| `PaletteToggleKey` | virtual-key code | Tab |
| `PaletteEditorHideKey` | override for the preview key | 0 |

# In-game HUD

The runtime publishes session state to the wrapper's overlay: nicknames, score, ping, the viewer's distance from live, the rematch markers and the terminal banner. The provider is in [GameHooks.cpp](../src/GameHooks.cpp); the drawing is in the wrapper.

## The provider

The HUD is presentation only. The provider takes a read-only snapshot into the wrapper's fixed-size plain structure and never touches simulation state, so nothing it shows can enter a state hash. It runs on the game thread inside present: no locks, no allocation.

The wrapper consumes UTF-8. Player names are transcoded from the sender's explicit code page; every other string on this surface is ASCII.

### Registration

The launcher injects the DLL before the game creates its window, so the provider cannot always be registered when the hooks install. Registration is retried from the game thread, sparsely, because the dispatcher spins much faster than the visible frame rate during boot. The pacing handoff does not wait for it: device creation needs the window and is cosmetic, while the ABI and limiter handoff are mandatory for determinism. Offline versus has no pacing handoff to register inside, so it registers the provider itself from the first character select. If the wrapper lacks the overlay entry points the HUD is disabled and `[netplay-hud]` says so.

## When it shows

Names and live ping show on character select (scene 3) and during gameplay (scene 2, match sub-state 0). The win, result and continue screens stay clean; the overlay would sit on the winner art.

## Names and score

- Plates are slot-indexed, never local-first: P1 is on the left and P2 on the right on both peers.
- The number in parentheses is completed games won, not rounds.
- A game ends when the native round counter reaches its final exit value; the winner is the side with more round wins at that moment. The native winner verdict is believed only on the winner screen: the dispatcher resets it on every round intro, and its reset value is also the encoding for "P1 won". The tally credits the round counts, applies the game's own tie rule, and logs `[human-match]` when the native verdict disagrees.
- The tally is DLL state. No game memory is written. A latch makes it idempotent across rollback replays of the same transition.
- Offline VS Player and VS CPU use the same tally and show "Wins: N" on the same anchors under the same scene gate, with no names, ping line or header. It is enabled once at launch (`enableOfflineVsScoreboard`) and never for Training, Free Play or a harness launch.

## Ping readout

- The value comes from the dwell-corrected microsecond sampler over the committed game route, never from the tick-quantized control ping.
- It is the newest sample, refreshed on every probe reply (about four times a second). Windowed mean and p95 stay in policy and logs.
- Below 10 ms it shows one decimal. A reading below the display's precision (loopback or switched LAN) is shown as such, not as zero jitter.
- Peer delay and rollback shown beside it are the peer's advertisements. They are never applied locally.

## Viewer readout

A viewer has no ping worth showing: it is not on the game route. The HUD shows how far behind live it is.

- State: caught up, replaying the backlog (with the catch-up speed), or paused.
- Records behind is what the source holds ahead of the viewer plus what is buffered locally, converted at 60.6 Hz. "Behind live" is measured against the source's own confirmed frontier from its last Heartbeat when that is known, otherwise against what was received.
- "game 3/5" is the set match on screen over the source's current one, so a viewer replaying earlier games sees how many remain.
- Every eighth second, for three seconds, the bottom bar names the key that skips ahead: to the latest game while an earlier game is on screen, otherwise to live, when the viewer is far enough behind for it to matter.

`spectatorPlaybackStatus` fills the readout for the caster and HUD. Every field is measured, never inferred from silence. The catch-up speed field is the plan's speed for the slot (1000 when not catching up); the local fast-forward request is reported separately.

## Rematch prompt

The native continue screen is the choice surface, with its own cursor. The HUD annotates it:

- Choice markers under the native yes and no, drawn at the prompt anchors. They are side-anchored: P1 is the left tag on both peers. A dim marker is tentative, OK is confirmed.
- One detail line with the local choice and what the opponent has chosen, which the native screen cannot show. There is no header; the native screen already asks the question. The netplay prompt shows no countdown.
- The markers and the detail line read the same prompt state.
- Offline, the shared native cursor is both players' hover until a confirm locks a side. The offline prompt registers the provider lazily at its first flip when nothing registered it earlier.

## Terminal banner

After a terminal the simulation is latched and holds for a short grace before the game closes. A centred banner says why. It overrides the scene gate, because the halt can happen outside scene 2. A committed terminate carries its own reason text, identical on both peers.

## Native HUD

`setNativeHudSuppression` hides the game's own score rows and bottom clock so the overlay can use that space. Both emitters write only cosmetic render blocks, so peers may differ. The modular per-element hiding for Training and Replay, its ownership rule and its hooks are on [Game runtime](Game-Runtime.md) and [Hooks and patches](Hooks-and-Patches.md).

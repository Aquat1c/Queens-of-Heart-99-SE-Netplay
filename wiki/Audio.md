# Audio

This page covers `src/audio`: how sound stays correct when the game rolls back.

## The problem

Rollback restores game memory and re-runs frames. The game's sound calls would then play again, or a sound from a mispredicted frame would keep playing. Restoring memory also cannot un-play a sound.

The audio subsystem separates intent from emission:

1. During a tick, the hooks record what the game asked for (the intent) into a per-frame journal. They do not call the native sound functions.
2. After the tick commits, the runtime emits the journal physically, once.
3. When a rollback corrects frames, the reconciler compares the old journals with the corrected ones and produces the smallest set of physical actions that makes the output match.

The journals live outside rollback snapshots. Restoring game memory must not erase the knowledge that a sound was already emitted.

## Layers

| Layer | File | Role |
|---|---|---|
| Types | [AudioTypes.h](../src/audio/AudioTypes.h) | commands, endpoints, dispositions, tokens, telemetry; pure data |
| Timeline | [AudioTimeline.h](../src/audio/AudioTimeline.h), [AudioTimeline.cpp](../src/audio/AudioTimeline.cpp) | ring of per-frame journals plus emission records |
| Reconciler | [AudioReconciler.h](../src/audio/AudioReconciler.h), [AudioReconciler.cpp](../src/audio/AudioReconciler.cpp) | old against corrected, producing an ordered plan; pure |
| Sink | [AudioSink.h](../src/audio/AudioSink.h) | the physical backend interface |
| Runtime | [QohAudioRuntime.h](../src/audio/QohAudioRuntime.h), [QohAudioRuntime.cpp](../src/audio/QohAudioRuntime.cpp) | owner of the timeline, asset catalog, sink, BGM guard and telemetry |
| BGM guard | [QohBgmBoundaryGuard.h](../src/audio/QohBgmBoundaryGuard.h) | queue of music transition requests |
| WAV facts | [WaveMetadata.h](../src/audio/WaveMetadata.h), [WaveMetadata.cpp](../src/audio/WaveMetadata.cpp) | RIFF/WAVE parsing, duration and cursor math |

`GameHooks.cpp` keeps only hook signatures, the thread-local disposition scope and ABI conversion. The runtime holds no game addresses; the hook layer supplies the native trampolines. There is one runtime instance per process, allocated on the heap because it is too large for a stack.

## Terms

- Command: one normalized audio intent. Kinds are Load (a destructive load attempt: the old asset is removed first), Unload, Stop, PlayDuplicate (onset on a duplicate slot), PlayBase (onset or restart on a base buffer) and Replace (a normalized Stop+Play on one endpoint).
- Endpoint: an exclusive place a sound plays. Either a duplicate slot 0..63 or a base sample 0..255.
- Occurrence: one command instance. Its diagnostic identity is epoch, frame and ordinal (capture order within the frame).
- Semantic key: kind, endpoint, sample, resolved asset generation, flags and callsite class. The frame is not part of the key: a matching onset may move a few corrected frames. Matching bounds the frame distance separately.
- Asset key: a hash of the normalized path (lowercased, slashes normalized) plus a per-session asset generation that increases on every successful load of the sample. A sample id alone is not content identity, because character-bank changes reuse ids for different WAVs. Each Play and Replace resolves the asset generation at capture time.
- Owner token: a monotonically increasing token attached to each physical play, bound to the current device generation.
- Emission record: the note that an occurrence was physically emitted, with its token. Stored in the timeline, outside snapshots.
- Generation (reconciler): one causal life of an endpoint, from an onset until it is replaced, stopped or still active at the frontier.

## Tick dispositions

Each owned tick runs under a disposition, carried by a thread-local scope on the simulation thread. Only the owning simulation thread produces canonical intent.

| Disposition | Meaning |
|---|---|
| `ImmediateOffline` | no netplay session; hooks call the native functions |
| `ForwardVisible` | ordinary owned tick: intent, then a flush after commit |
| `ForwardHidden` | hidden catch-up tick: intent; flushed at the next visible boundary |
| `HistoricalCorrection` | rollback replay: intent only; zero native calls |
| `SpectatorConfirmedVisible` | spectator visible confirmed tick |
| `SpectatorConfirmedCatchup` | spectator hidden backlog tick; horizon and fold policy apply |
| `BgmPhysicalService` | the outer BGM presentation loop and split-track service |
| `PhysicalFlush` | the sink is doing physical work |

Historical work must never reach a native audio or resource function. PhysicalFlush is also the reentrancy guard: sink work that re-enters the low-level detours reaches the native trampolines and is not journaled again.

## The timeline

The timeline is a ring of 64 frames (`kTimelineFrames`), enough for the rollback window plus the horizons. Each entry is tied to session epoch, layout generation and canonical frame; a ring slot reused by a later frame is not the earlier frame. Each frame holds at most 48 commands and 48 emissions.

Capture, for one owned tick:

```
beginCapture(epoch, layout, frame)
append(...)           during the native tick
commitCapture()       normalize and publish into the ring
abortCapture()        discard; no trace remains
```

Correction, for frames [R, F):

```
beginCorrection(R, F)
capture replacement journals into staging with the same begin/append/commit calls
commitCorrection()    atomically replace the old journals
abortCorrection()     discard staging; old journals and emissions are untouched
```

Rules:

- Overflow marks the journal and latches the fail-closed flag. Occurrences are never dropped silently.
- A Load command owns a copy of its path. The game builds paths in stack buffers, so keeping the caller's pointer past the hook is a use-after-scope bug.
- `commitCorrection` does not clear the emissions of the replaced frames. The reconciler has consumed them, and the caller installs the corrected emissions as the sink executes the plan.
- The per-frame intent digest covers normalized fields only. Local path pointers, physical tokens, HRESULTs and wall-clock cursors are excluded, so host, client and spectator digests can be compared. An unknown frame has digest 0.

### Stop and Play normalization

The game's common helper sequence is Stop(E) followed by PlayDuplicate(S, E) in one frame. At commit, a Stop on endpoint E immediately followed, in capture order, by a Play on E folds into one Replace(E, S). The native play already stops the old duplicate.

- If the play's base asset is absent, the pair still folds, to Replace(E, none): sample -1, load outcome absent. The native play would return early, but the explicit stop still cleared the endpoint. The pair is never dropped.
- Two real play occurrences are never collapsed. Ordinals are reassigned after folding, so order and multiplicity stay significant.

## The sink

`IAudioSink` is the only path to physical audio. The production `QohDirectSoundSink` calls the native trampolines on the game window thread under PhysicalFlush. Tests use a fake that asserts exact command sequences.

- Every successful play returns a fresh owner token.
- A stop acts only if the caller's token still owns the endpoint. A stale token returns false and is counted. A cancellation from a discarded timeline can therefore never stop a newer valid sound.
- Device teardown or reinit bumps the device generation and invalidates every prior token. The device generation survives a session reset: it is process state.
- A native play failure can leave a stale pointer. Ownership does not transfer on failure.
- `PlayAtCursor` is for resuming a looping sound mid-way. The native play always starts at zero and starts before a caller can seek, so the adapter plays first and immediately repositions the buffer. Without a seek adapter it degrades to a restart from zero. Non-looping SFX never seek mid-buffer; they replay cleanly from zero so attack transients are not cut.
- A physical load failure is presentation only. It never changes canonical load outcomes.
- Local mute and volume live in the sink. They change physical output only: never intent, virtual status, digests or reconciliation.
- A native state restore stops all disposable voices. Only the two BGM base owners, whose buffers keep running on purpose, are kept.

## The runtime

Transaction protocol used by the scheduler:

```
beginTick(disposition, epoch, layout, frame)
   hooks call captureX() during the native tick
commitTick()          normalize and publish; flushPending() emits physically
abortTick()           discard; nothing was emitted

beginCorrection(restore, frontier)
   replay ticks capture into staging, with no physical calls
commitCorrection()    reconcile old against corrected; execute the plan once
abortCorrection()     keep old journals and physical state
```

Each capture entry point returns the deterministic value the hook must return, or a pass-through indicator when the disposition does not produce intent.

- A `beginTick` that finds a previous tick neither committed nor aborted discards it. Two frames' intent are never mixed.
- A play with a nonzero `voices` argument cannot use the fixed-slot model; every known callsite passes 0.
- Committed frames wait in a pending list until the visible-boundary flush. The list is sized for the deepest hidden catch-up burst, not only the rollback maximum. Each entry keeps the disposition it was committed under, because horizon and coalescing policy are per-frame facts.
- If the pending list overflows, the flush boundary has stopped running. The runtime latches fail-closed and drops the batch.
- The logical resource map advances with each committed journal.

### Flush

`flushPending(confirmedThrough)` emits committed, unflushed frames. `confirmedThrough` gates BGM draining.

- The last pending frame is the visible one. Earlier entries are a hidden batch.
- In a hidden batch, repeated plays on one endpoint coalesce to the final one, and one-shots older than the horizon are skipped and counted.
- When audio is silenced, the batch is dropped, but a BGM command whose confirmation just arrived still drains.
- Seeking advances resource and BGM bookkeeping without playing hidden audio.

Presentation horizons are local settings and never canonical. The hidden-forward horizon is clamped to 0..12 frames and the spectator backlog horizon to 0..30 frames.

### The asset catalog

The catalog is built from loads that were observed to succeed. It stores WAV facts by sample and asset key.

- A load is destructive first: the old binding is gone whether or not the new load succeeds.
- Historical work only reads the catalog and never opens a file. A miss is a contract violation; the caller decides whether to fail closed, and it is counted either way.
- A native checkpoint cannot recreate released DirectSound buffers.

### Replay takeover and rewind

Replay takeover is a separate local transaction. The runtime captures the logical audio baseline before the first takeover tick, restores it after native memory is rolled back, and discards it when takeover exits. Retry or switch may restore the same baseline more than once. Rewind keeps the initial audio state independently of a takeover branch. Only flushed replay boundaries are cached; checkpoints are never serialized. A restore requires the same session, device and sample bindings and keeps the mute setting. A rejected capture leaves the original checkpoint usable. Pending frames cannot travel across a restore, because timeline journals are discarded on restore.

Netplay correction uses `beginCorrection` and `commitCorrection` only.

### Lifecycle boundary

At an exact lifecycle boundary the runtime rotates the epoch. It drains committed BGM first, carries still-valid ownership forward (the sink's registry survives), and then retires the journals. It does not blindly stop everything.

## The reconciler

`reconcile()` is pure. It reads the old journals and emissions for [R, F), the staged corrected journals, the physical ownership snapshot at the frontier and the resource state before R. It writes an ordered list of sink actions, the corrected emission records and counters. It never calls native code.

Limits:

| Constant | Value |
|---|---|
| `kMaxTrackedEndpoints` | 96 (64 duplicate slots plus active bases) |
| `kMaxGenerationsPerEndpoint` | 24 |
| `kMaxReconcileActions` | 192 |
| `kMaxCorrectedEmissions` | 192 |
| `kMatchMaxFrameDistance` | 30 frames |

On any bound overflow the result is invalid and contains no actions. The caller fails audio closed; there is no partial plan. The working set is heap allocated, one workspace per correction, because the tables are too large for any stack.

### Matching

Each endpoint's history on each side is folded into generations. Old generations carry their emission tokens (matched by frame and ordinal).

- A generation is an onset. Whether it was captured as a bare Play or as a Replace is not identity; the key is canonicalized, so a replay that lost or gained its explicit Stop half still matches.
- A play whose base asset is absent records no onset. Replace(E, none) is a real stop with no new onset.
- Matching is per endpoint, by semantic key (with RNG-selected hit/clash sound variants treated as compatible on the same endpoint and callsite), within the frame distance, stable and monotone. It uses exact dynamic programming preferring latest-to-latest matches on ties, so repeated identical keys align live frontier owners first and same-frame ties never drop a surviving match.
- Matching prevents the "A; Stop; A becomes A" trap: the surviving corrected A matches the latest old generation, and the stale earlier generation cannot take the live ownership.
- The same sample id with a different asset generation never consumes the old occurrence's credit.

### What the plan guarantees

- An identical replay produces zero actions. No native stop or play happens. The corrected emission keeps the original token.
- A matched occurrence that is still playing keeps playing. The credit prevents a duplicate onset. Live ownership transfers only when the exact token still owns the endpoint.
- A matched occurrence where both sides have finished needs nothing. A matched generation that stopped on the corrected timeline emits `StopIfOwner` only when no later active generation replaces it on that endpoint.
- A corrected occurrence matched to an old generation that was never emitted (for example a hidden forward tick that never flushed) is treated as new.
- A corrected-new occurrence plays exactly once.
  - Non-looping SFX within the rollback play-age ceiling (30 frames) play cleanly from byte zero without mid-buffer cursor seeking, and short SFX are not dropped during normal rollback depth.
  - Only looping sounds older than 2 frames resume mid-sound with `PlayAtCursor`.
  - If a non-looping sound is both older than the rollback play-age ceiling and past its WAV duration, it is skipped and counted.
- An old-only occurrence is stopped only through its exact owner token, and only if it is still audible. A finished one-shot needs no action.
- A displaced owner: the corrected timeline keeps A active on an endpoint, but an old-only B replaced it physically. B is stopped by token, then A replays from byte zero (or resumes at cursor if looping).
- The cursor field of a `PlayAtCursor` action carries the age in frames. The executor converts it to bytes with the catalog's WAV facts, so the reconciler does not need metadata.
- Nested rollbacks do not duplicate carried credits: the executor installs the corrected emissions per frame after each correction.

### Resources

Load and Unload commands fold over a base resource map (`foldResources`, shared with forward bookkeeping).

- A load attempt first makes the resource absent. Only a cached success installs a new generation. A failed load leaves the resource absent.
- Identical maps need no action. If the old timeline loaded an asset that the corrected timeline does not, the pre-rollback asset is restored, not merely unloaded.
- Before an asset transition, every old emitted generation of that sample that still owns its endpoint is stopped.
- The baseline must describe the state before R. The frontier map already contains the replaced range's resource commands and cannot be un-folded, so the baseline is rebuilt from the old journals. If that is not possible, audio fails closed instead of reconciling against a wrong base. In-segment resource commands are rare, because asset loads sit behind exact lifecycle fences.

### Order

Stops, unloads and loads come first, then plays. A stop precedes a play on the same endpoint, and a displaced-owner resume runs after the displacing generation's stop.

## BGM

Ongoing music playback is persistent presentation state. It never enters the per-frame rollback model. What rollback owns is the transition request: an owned tick may ask for a track change speculatively.

`QohBgmBoundaryGuard` captures each request from the two known dispatcher callsites (constants in the header) as a pending command. It is pure; the executor drains it on the game window thread under BgmPhysicalService.

- A pending command drains only when its source frame is committed by the owning transaction and confirmed by real remote input.
- Draining runs in frame, callsite, ordinal order, once per occurrence. Nothing executes twice.
- An aborted transaction publishes nothing.
- A correction removes pending entries in [R, F), committed or not. The corrected replay captures them again. Drained history is never touched: it already happened.
- A request from an unknown owned callsite, or a queue overflow, fails physical audio closed.
- Track 255 is the "stop music" request. It drains once at its confirmed boundary like any other.
- Queue capacity is 16: at most one owned request per frame, and the maximum rollback is 15.

Steady-state dedupe: the game's dispatcher issues its desired (track, flags) every gameplay frame, and the native function does nothing when that track is already current. The guard reproduces that check deterministically. A request identical to the latest canonical request (the newest queued entry, or the last drained command when the queue is empty) is suppressed and counted. It is never queued.

- Real transitions differ from their predecessor and all queue. For example 33, 255, 33 is three commands, and the track restarts as the game intends.
- After a correction shrinks the queue, re-capture compares against the pre-window state automatically.
- The drained sequence is identical on every peer even though drain timing is local.

Spectator backlog uses `foldForSpectator()`, which keeps only the latest confirmed desired command from a stale backlog. The player drain path must never use it.

## WAV facts

Parsing is buffer based and pure. A thin Win32 loader reads the bounded file once, because the data chunk may follow large chunks. The loader preserves the caller's `GetLastError` and is never used from historical work.

The facts kept: byte rate, block alignment, PCM bit depth, data size and duration in canonical frames.

- Duration: `frames = ceil(dataBytes * 6060 / (byteRate * 100))`. The frame rate is 60.60 Hz. One second of audio is 61 frames. Duration is control flow for the status-sensitive sample ids.
- Cursor for resume: `bytes = ageFrames * byteRate * 100 / 6060`, rounded down to block alignment. It returns `UINT32_MAX` when a non-looping sound has already expired, or when the facts are unusable. A looping sound never expires; its cursor wraps into the data range.
- Silence byte for a stream: `0x80` for 8-bit PCM, 0 for 16-bit.

RIFF quirks:

- An odd-sized chunk is followed by a pad byte only when another chunk follows. Several stock character WAVs omit the final pad byte and DirectSound accepts them, so the parser accepts end of file at the unpadded boundary.
- The declared chunk length is authoritative for duration, even when the file ends at the unpadded boundary.
- A declared size that overruns the file fails. A chunk that makes no progress fails.

## Fail-closed rules

- Fail-closed silences audio. It never ends the session. Once latched, canonical bookkeeping continues (journals still commit) but flush work is dropped.
- Triggers: journal overflow, pending-list overflow, reconciler bound overflow, an unrecoverable resource baseline, an unknown owned BGM callsite, BGM queue overflow, a historical catalog miss the caller treats as fatal.
- Nothing is dropped silently. `AudioTelemetry` counts each non-played class separately (for example `hiddenForwardCoalesced`, `spectatorStaleSkipped`, `staleStopRejected`, `bgmSteadyStateSuppressed`, `journalOverflow`). "Suppressed" alone is not an acceptable label. The runtime prints a one-line machine-readable ledger in the session summary.
- Rollback replay and other historical ticks make zero native audio calls.

## Tests

Tests are under [tests](../src/audio/tests): the reconciler cases above, timeline capture and correction, the BGM guard, runtime takeover baselines, and WAV parsing.

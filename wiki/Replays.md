# Replays (caster side)

This page covers what the caster (launcher) does with replays: recording a game that is being played, publishing it into the library, naming sets, the battle log and its statistics, the library scanner and browser model, compatibility checks, and serving a replay back to the game for playback.

Related pages:

- [Replay-File-Format.md](Replay-File-Format.md): the `.q99r` container, chunks, versions, hashes, limits, the writer, the parser and recovery internals.
- [Replay-Runtime.md](Replay-Runtime.md): the in-game side: recorder seam, playback runtime, checkpoints, state hashes, and the IPC wire definitions.

## Overview

A replay is one `.q99r` file per game. The game process never touches the replay file and never receives a filesystem path from one. Everything crosses a private named pipe as validated records:

- Recording: the injected runtime drains its bounded recorder queue into framed IPC messages. The caster's recorder host re-validates each message and drives the writer.
- Playback: the caster parses and validates the file before the game exists, prebuffers the whole game in memory, and streams records to the runtime over the broker pipe.

Recording is disposable and gameplay is not. Nothing in the caster's replay code can influence, delay or stall the game: the host runs on its own thread and the game's queue is bounded on the far side.

Two generations of the pipeline exist in the source:

| Generation | Recording | Playback | Status |
| --- | --- | --- | --- |
| Wire v3, Q99R-v2, one game per file | `ReplayRecorderHostV3` | `ReplayBrokerV2` | Used by the product |
| Wire v1 ("QRP1"), multi-match session file | `ReplayRecorderHost` | `ReplayBroker` | Legacy, kept for old files and tests |

## Terms

- Game: one played match (first to N rounds). One Q99R-v2 file.
- Set (series): the games two players play in a row by rematching. Identified by the series UUID. A set is a folder on disk.
- Game generation: the one-based index of a game inside its session. Generation 1 is a first game; higher values are rematches.
- `gameOrdinalInSeries`: the zero-based index of a game in its set, as stored in the container. Game one carries 0.
- Lane: an input source (a player). Slot: a fighter position. Side 0 is slots 0+2 (P1+P3), side 1 is slots 1+3 (P2+P4).
- Finalized (sealed): the file has its final footer and digest. Only finalized files are published and only finalized files can be played.
- RCI3: the digest-bound compatibility identity attestation written into each recording (see [Replay-File-Format.md](Replay-File-Format.md)).
- Library root: the configured replay folder. Battle log, trash and set folders all live under it.

## Recording

Files: [ReplayRecorderHost.h](../src/client/replay/ReplayRecorderHost.h), [ReplayRecorderHost.cpp](../src/client/replay/ReplayRecorderHost.cpp).

### Start order

`start()` creates the recorder pipe (`qipc::ipcRecorderPipeName`, keyed by game PID and launch generation) and starts the worker thread. It must be called before the game is resumed, so the runtime's first connect attempt succeeds. The default connect timeout is 30 s; writer flush defaults are every 64 chunks or every 2000 ms.

`ReplayRecorderHostV3::start()` refuses a config with a zero PID, zero launch generation, zero launch nonce, zero runtime compatibility id, an invalid compatibility identity, or an empty replay root. The compatibility identity comes from the caster's strict pre-injection installation inspection. It stays on the caster side and does not widen the game's recorder queue or the wire messages. A real `start()` therefore always writes the RCI3 chunk. `setConfigForTesting()` deliberately allows a config without a valid identity, so tests can produce the legacy "unattested" classification.

### What the host validates

The runtime already validated every record before publishing it. The caster validates again from scratch:

- Framing: magic, wire version, channel, header CRC, payload CRC, launch generation, per-launch nonce, and a strictly +1 sequence, on every frame. A worker left over from a previous game cannot write into this recording even if it skips the handshake. Sequences start at 1 in both directions.
- Record shape: every payload is decoded by the shared strict codec, so an out-of-range mask, lane, count, string or enum is rejected.
- Timeline: frames must be consecutive and continue the game's timeline. Events must not run ahead of it.
- Digest (legacy host): the ordered rolling digest is recomputed from the session's initial digest and must match each record's own value. A recorder whose digest drifts is disabled rather than allowed to write a plausible file.
- The writer re-encodes each record, which validates it a third time against the container limits.

The frame codec is defined once, in `src/replay/ReplayIpcWire.h`, and shared with the injected runtime. See [Replay-Runtime.md](Replay-Runtime.md).

### Wire-v3 message flow (one transaction per game)

The V3 host stays connected for the whole launch and records one game per transaction:

1. `RecorderHello`: must be the first message, with an empty game identity and zero params. The echoed game PID and runtime compatibility id must match the launch. State becomes WaitingForGame.
2. `RecorderGameBegin`: only legal after Hello and with no open writer. The begin bundle's game identity must equal the frame's. The host resolves the set folder and file name (see "Library layout"), opens a writer, and answers `CasterGameAccepted` with the next record (1) and next event sequence.
3. `RecorderFrames`: `param0` must equal the next expected replay frame, `param1` (count) must be nonzero. Frames must be consecutive.
4. `RecorderEvents`: `param0` must equal the next expected event sequence. A pre-frame event must name the next frame; a post-frame event must name the frame just received. At most `kMaxEventsPerTickV2` events per phase per tick.
5. `RecorderPalette`: optional custom palettes. Presentation only.
6. `RecorderGameEnd`: `param0` must equal the end record's `nextRecord`; `param1` is 1 when the bundle contains the final frame. The pending tick is flushed, the writer finalizes and publishes the file, and the host answers `CasterGameCommitted` (frame count, terminal reason, canonical game digest, file digest, file bytes). State returns to WaitingForGame.
7. `RecorderDrain`: legal only with no open game and only once. The runtime's counts of games begun and ended must match the host's (committed + failed), and it must not report an abandoned open game. The host answers `CasterDrainAck`.
8. `RecorderBye`: legal only after the drain, with `drainCompleted` set. State becomes Finished and the worker stops.

Frames and their events are assembled into one canonical tick bundle (pre events, frame, post events) before being appended; a tick is flushed when the next frame or the next pre-frame event arrives.

Duplicate handling: a frame that repeats the last inbound sequence must be byte-identical to the last one (and must not be a Hello). The host then retransmits the exact prior responses with their original sequence numbers. A different frame with the same sequence, or a gap, is a Sequence failure.

Any other message, or a message in the wrong state, is a protocol failure.

### Palettes never fail a recording

Every other recorder message failing means the timeline is wrong and the file is worthless. A palette failing only means the fighters wear the colours the game authored. A malformed or late palette is dropped and counted (`palettesRejected`); an accepted one is counted in `palettesRecorded`. The game is still recorded.

### Failure handling

Failure policy for recording:

- A failed message makes the host send `CasterGameFailed` (code, stage, next record, next event sequence), abandon the writer, and count the game in `gamesFailed`. Storage, flush and rename failures put the host in FailedFile; everything else in FailedTransport.
- Writer errors map to wire codes: flush failed to Flush; rename failed to Rename; disk full, access denied, write failed, create failed, root unusable and name exhausted to Storage; wrong order, invalid record and limit exceeded to Validation; anything else to Internal.
- Disk full, access denied and write/flush failures disable recording and report the exact reason. Nothing is retried in a way that could block.
- Active recordings are memory-backed. No partial file is published. `partPath` in the status is always empty.

Pipe closed without a drain (game crashed, exited, or the caster is stopping):

- If a game is open, the host tries to seal it with a truthful abnormal terminal. It asks whether the game process is still alive: if the process is gone the terminal reason is ProcessExit, otherwise RecordingFailure.
- The process probe treats `ERROR_INVALID_PARAMETER` from `OpenProcess` as "the PID does not exist". Any other open failure counts as alive/unknown, so a live pipe loss is never mislabelled as a process exit.
- If the pending tick cannot be flushed, or the validated tail cannot form an abnormal terminal, the transaction is abandoned and counted as failed.
- If sealing succeeds, the file is published and counted as committed. With the process gone the host ends in Finished ("QOH exited; validated replay tail sealed"). With the process alive it ends in FailedTransport ("recorder pipe closed while QOH was still alive") but the sealed file stays.
- A sealed game still gets its battle log row: it is in the library and watchable, so the statistics must not disagree with the folder. Its terminal reason says how it ended and its winner mask says nobody won.

Legacy host differences (wire v1): one flat terminal message covers every way a recording can end. The runtime cannot always encode a full session-end record (the overflow path has no confirmed tail), so the typed reason travels in a shared 24-byte terminal payload and the caster reconstitutes the record. Only a clean terminal claims to continue the digest chain, so only a clean terminal is held to it. A non-clean terminal has its reason validated, then the in-memory transaction is discarded. Outside replay mode the launch contract pins the nonce to zero on both ends, so the nonce check is a match on zero and the generation carries the identity. The envelope and payload both state the record count; a payload that disagrees with its own header is treated as torn or forged.

### Test seams

`feedFrameForTesting()` drives the same validation and writing path as the pipe worker from an in-memory frame stream. `setConfigForTesting()` pins the launch identity without creating a pipe. The V3 host also accepts a writer factory, a process-alive probe and a battle clock, so tests can inject faults and assert on stamped rows.

## Library layout and naming

Files: [ReplaySetNaming.h](../src/client/replay/ReplaySetNaming.h), [ReplaySetNaming.cpp](../src/client/replay/ReplaySetNaming.cpp).

A library looks like this:

```
<replay root>\
    battles.q99log
    .trash\
    netplay\ | offline\ | spectate\ | recovered\ | other\
        MM-DD_alice-vs-bob_1A2B3C4D\
            <date>_<source>_G01_Akari-vs-Multi_<uuid>.q99r
```

The naming module is pure: it reads a game manifest and returns text. It touches no filesystem and calls no locale or libc time function.

### Kind folder

One folder per kind of session sits above the set folders: `netplay`, `offline`, `spectate`, `recovered`. These are lower-case ASCII path components. They are never translated and must not change once a library exists, because renaming one orphans every folder under it. A source kind this build does not know goes to `other`; it must not land in one of the known folders.

### Set folder

`MM-DD_<a>-vs-<b>_<8 hex>`.

- The date is the recording's own local date, computed from the manifest's Unix seconds and timezone offset with pure civil-date arithmetic. The same file gives the same folder name on every machine. For times before the epoch the day division floors; it does not truncate toward zero.
- `<a>-vs-<b>` uses the two lane nicknames only when both are present. Otherwise it uses the two characters (`Akari-vs-Multi`). Offline play has one account and two people at one keyboard, so lane 1 carries nobody; naming a nonexistent "P2" would bury what identifies the set.
- The eight hex digits are the top 32 bits of the series UUID. Without them two sets between the same players on the same day would share one folder.

### File name token

`<source>_G<NN>_<char>-vs-<char>`. The source word (netplay / local / spectator hint from the launch) stays in front so a library is greppable from a file manager. The writer puts this token between the date and the UUID of its base name.

`NN` is `gameOrdinalInSeries + 1`. The container ordinal is zero-based and post-incremented, so game one carries 0. Treating 0 as "unstamped, call it one" names the first two games G01.

An uncatalogued character id is not fatal: the catalog's "Unknown character #N" text is sanitized into a usable token.

### Path token sanitizing

`sanitizePathToken(text, maxBytes = 24)`:

- Keeps letters, digits, `_`, `-`, and all non-ASCII bytes (a Japanese nickname is a name; NTFS stores it).
- Folds spaces and every path-hostile ASCII character (the Windows reserved set) and every control byte into `-`, and collapses runs into one dash (`a  //  b` becomes `a-b`).
- Permits `.` inside a token but trims separators and dots at both ends. A trailing dot makes a Windows directory unopenable.
- Bounds the result and never cuts a UTF-8 sequence in half: it walks back off continuation bytes.
- Returns an empty string only when nothing usable survives, so the caller picks its own fallback.

### How the host resolves the folders

The folders are resolved at `RecorderGameBegin`, because that is the only place that has the game's own manifest (names, characters, local date, series UUID).

- Each level falls back independently. If the kind folder cannot be created, the set folder goes directly under the root. If the set folder cannot be created, the file goes one level up. A recording is never lost over a directory.
- The battle log's relative path must describe exactly where the file ended up. When the kind folder exists and the set folder does not, the path is the kind folder alone.
- Two timestamps are kept apart. The incoming manifest's recorded time is the set date; it names the folder, so rematches stay in one folder across midnight. The per-game file timestamp is read from the clock on the caster worker when the game begins, and stamped only into the file copy. Clock reads never happen in gameplay.

## Battle log

Files: [ReplayBattleLog.h](../src/client/replay/ReplayBattleLog.h), [ReplayBattleLog.cpp](../src/client/replay/ReplayBattleLog.cpp) (the line format, no disk), [ReplayBattleLogFile.h](../src/client/replay/ReplayBattleLogFile.h), [ReplayBattleLogFile.cpp](../src/client/replay/ReplayBattleLogFile.cpp) (reading and appending).

`battles.q99log` sits at the library root. The caster appends one line per finished game as it is published. It is history, not an index: rows survive the replay being renamed, moved, trashed or purged. It is also not the library. Deleting it loses the history and no games, and it can be rebuilt from the replay files.

The log can be switched off per launch (`battleLogEnabled`); nothing else about recording changes.

### When a row is written

- After the writer finalizes, so the row describes a file that is on disk under the name the row gives, and before the per-game state is reset (the reset forgets the manifest).
- Also for a game sealed after a disconnect.
- Never for a game whose begin was not seen: no manifest means no players, no characters and no set.
- The append result is ignored. The replay is already published; a full disk loses a statistic, not a match.

### Which side is "me"

The side cannot be worked out from the recording (both sides are in it symmetrically), and matching a nickname would reattribute a player's whole history when they rename. The launching session tells the host:

| `mySide` | Meaning |
| --- | --- |
| 0 | local player on side 0 (P1) |
| 1 | local player on side 1 (P2) |
| -1 | spectated: nobody local. Default for a host that was not told. Counts as play time, never as a result |
| -2 | offline VS: both sides local. Counting these as wins would walk a win rate to 50% |

### Line format

UTF-8, LF-terminated, TAB-separated. No floats, no locale-dependent formatting. Field order (this order is the format):

1. record kind (`G` for a game)
2. schema version (1)
3. game UUID high, game UUID low (16 fixed upper-case hex digits each; read accepts either case)
4. set UUID high, set UUID low
5. game number (one-based, from the game generation; not `gameOrdinalInSeries`)
6. start Unix, end Unix, set start Unix
7. timezone offset minutes
8. source kind (raw byte)
9. my side
10. character one, character two, palette one, palette two
11. character catalog id (which roster the character numbers refer to; without it a roster change renames every old row)
12. winning side mask (bit 0 side 0, bit 1 side 1, 0 neither)
13. rounds one, rounds two (-1/-1 when the end record contradicts itself, for example a winner with a 0-0 tally)
14. terminal reason (raw)
15. frames
16. rounds to win (stored as the real count: container `roundsToWinMinusOne` + 1)
17. stage id, file bytes, digest (first 8 bytes of the canonical game digest)
18. name one, name two, my name, relative path (free text, last)

Rules:

- The game UUID equals the replay's session UUID, so a row joins to a library entry through the same stable id the browser uses.
- The relative path is relative to the library root and composed from the set folder, never cut from the absolute final path (that would put the user's home directory into a shareable file). It exists so a row can be opened, not trusted; a moved replay is found by UUID.
- Durations are stored as frames, not seconds. The tick rate is 60.60 Hz, not 60. `battleLogSecondsFromFrames` computes `frames * 100 / 6060` in integers, promoted to 64 bits before multiplying (a 32-bit multiply overflows at about 43 million frames and a hand-edited row can carry any value).
- Readers take known fields by index and ignore extra trailing fields. Adding a field therefore keeps version 1. The version is bumped only when an existing field changes meaning, units or encoding, and the reader's version check is exact: an old reader must refuse such rows rather than misread them.
- A short line is refused. A missing field is not defaulted.
- An unknown record kind is skipped. The header line (`#q99blog<TAB>1<TAB>...`) uses a kind no reader claims, so it is skipped by the same rule. The header is constant text.
- Numbers are written and parsed by hand. Parsing accepts no sign on unsigned fields, no spaces, no `0x`, and nothing after the last digit. A field that will not parse rejects the whole row; it never reads as zero. Negation is done in unsigned arithmetic so `INT64_MIN` round-trips.
- Decoding fills a local row and commits at the end, so a failed decode never half-overwrites the caller's row.
- Decoding does not judge meaning. An unknown source kind, an unknown side value, or a winner mask with both bits set all decode. What counts as a result is the statistics layer's decision.

### Free text sanitizing

The format has no escaping, so the sanitizer is the format. An unsanitized TAB would shift every later field and the row would still decode.

`sanitizeBattleLogText(text, maxBytes = 64)`:

- TAB, CR, LF, the rest of the C0 set and DEL become spaces. Bytes at 0x80 and above are kept.
- One byte in, one space out. Runs are not collapsed (unlike path tokens), so the function stays local and the width records what was removed.
- Bounded, and never cut through a UTF-8 sequence: it walks back to the lead byte and drops the sequence only if the cut fell inside it. A byte that is not a valid lead byte (a stray continuation byte, or 0xF8 and up) marks non-UTF-8 text, which is left alone rather than trimmed.
- Names are bounded at 64 bytes, the path at 260.
- Applied when encoding and again when decoding (the file is outside data). Sanitizing at the same bound is idempotent, so encoded rows round-trip byte for byte.
- Encoding never fails: unusable text is sanitized, not rejected. Empty text still writes its TAB, so the field count never depends on content.

### File access

- The log is opened with `FILE_APPEND_DATA` (plus `FILE_READ_DATA`), never `GENERIC_WRITE` plus a seek. Append mode positions the write at the end inside the write itself, so two casters sharing a library cannot interleave a seek and a write. `GENERIC_WRITE` would lose that property. The file is shared for read and write, because the statistics page reads it while a match is being recorded.
- One `WriteFile` per row. A short write is reported as a failure.
- The header goes in the same write as the first row. Two casters that both find the file empty can both write a header; the duplicate is skipped by readers. Creating the file exclusively first would turn that cosmetic race into a lost row.
- If the file does not end in a newline (killed mid-write, or copied by a sync client), the next append starts with a newline. Otherwise two halves would form one line that still decodes. A race here costs a blank line, which readers skip.
- An empty root yields an empty path and no write. It never becomes a path relative to the working directory.
- Reading: a missing file is an empty history, not an error, and reading does not create it. The read is chunked (a network share may return short). A file truncated during the read keeps what was readable. Files above 16 MB (about a quarter of a million games) are refused.

### Decoding a whole file

- The LF is the commit marker. A tail with no terminating newline is dropped, even if it would decode.
- A trailing CR on a line is tolerated (a file that went through an editor).
- Blank lines, the header, unknown kinds, unknown versions and noise lines are skipped; they cost exactly themselves and do not hide the rows around them.
- The row vector reserve is capped, so a file of newlines cannot request one row per byte.

## Battle statistics

Files: [ReplayBattleStats.h](../src/client/replay/ReplayBattleStats.h), [ReplayBattleStats.cpp](../src/client/replay/ReplayBattleStats.cpp).

Pure aggregation over decoded rows: no files, no clock, no UI. Everything is integer.

### Rules

1. A set is won by winning more games in it. The game has a first-to-N for rounds and none for games; a set ends when people stop rematching. Equal games is a draw, not a loss.
2. Only games with a local side (0 or 1) count as results. Spectated (-1) and offline (-2) rows count as play time and are listed, but produce no win, loss or draw. An unrecognized side value is neither, so a format change shows instead of being hidden.
3. "Me" is the recorded side, never a nickname match. The opponent is the lane opposite the recorded side.
4. The winner comes from the winning side mask, never from the round tally. Mask 0 (drawn or never finished) and mask 3 (both sides, a contradiction) are a draw for a local row. Rounds of -1/-1 must not be read as 0-0.

### Three passes

Nothing reads input order; two casters sharing a root append interleaved rows.

1. Fold rows that describe the same game. Two rows with the same game UUID are two accounts of one game (a re-append after a crash, or both players sharing a library). A row with a local side beats one without. When both are local, the choice comes from the rows: lower side, then earlier stamps, then names. An all-zero game UUID identifies nothing, so such rows stay separate.
2. Add every row into its set, opponent, character and totals.
3. Score each set and credit it to its opponent.

### Set keys

An all-zero set UUID is not an identity. The grouping key carries a namespace: 0 for the row's own set UUID, 1 for the game UUID standing in for a set of one, 2 for the row's position (a row that identifies nothing). A row with no set but a real game is a set of exactly one game and still counts as won or lost. The summary reports the row's own set UUID, not the key.

### Details

- Game order inside a set: game number first, then the clock, then the id.
- A set's start prefers the set's own date over per-game times. A zero stamp means "not recorded", not 1970.
- A set is remembered by the characters of its first game. Switch flags say whether either side changed character later, compared against the first game (not the previous row). An unknown character is not a switch.
- Seconds are converted per row and then added, so sets sum to the total. Frame totals saturate instead of wrapping.
- `countedGames` is every row with a local side, draws included; it equals wins + losses + draws. The win-rate denominator is wins + losses.
- Opponents are keyed on the name as recorded, including the empty name. No "P2" is substituted.
- The unknown-character value gets no bucket in the by-character views.
- A spectated set has an empty opponent name and `hasLocalSide` false; the UI supplies its own word.
- Averages and "longest set" cover only sets with a local side. Averages are rounded, not truncated. With no qualifying sets the averages are zero and callers must not divide.
- The matchup table is keyed `mine << 8 | theirs`. The most-played matchup is the head of the sorted table; 0xFFFF means none.
- Most-used character: strictly greater count wins, so a tie goes to the lower id.
- Ordering: sets newest first by the set's own clock with the UUID as tail (undated sets last); opponents by most games, then most time, then byte-wise name; games inside one set oldest first.
- The last opponent is the first set with a local side in the newest-first list.
- `battleSetGames` lists one set's games. For an all-zero set UUID the game UUID picks the single row; zeros for both accept any.
- `summarizeAgainst` filters the rows first and then summarizes, so every derived number describes the same population.

### Per-game verdict and cell text

- A single row's verdict uses the same rules: Won / Lost / Draw for a row with a local side; `1P won` / `2P won` / `Draw` for a row without one.
- Win rate is in tenths of a percent, rounded, over decided games; -1 when nothing is decided.
- Record cells are always three numbers (`12-3-1`), with no thousands separator.
- Durations are `1h 23m`, `4m 20s` or `12s`: two units at most, never a bare second count, and seconds are dropped once there is an hour.

## Library scanner and catalog

Files: [ReplayCatalog.h](../src/client/replay/ReplayCatalog.h), [ReplayCatalog.cpp](../src/client/replay/ReplayCatalog.cpp).

The catalog is a worker-thread scanner that publishes immutable snapshots with stable ids, a pure filter/sort engine, and a derived cache.

### Rules

- Filesystem work never runs on the UI thread. The scanner owns a worker and cancels promptly when the roots change or the user exits.
- Only configured roots and accepted extensions are enumerated. The scan never follows a reparse point (file or directory) and never leaves the root.
- Change detection is explicit refresh. Optional polling exists (`pollIntervalMs`, 0 by default) for non-browser consumers. There is no `ReadDirectoryChangesW` dependency, because it has not been qualified on Wine/Proton.
- Every string in an entry is raw file content. The browser sanitizes at render time.

### The walk

- The walk is an index-based queue, not recursion. Children are appended as they are met. The loop copies the current directory record instead of holding a reference, because the queue reallocates while it grows.
- Maximum depth is 4 (`kMaxScanDepth`). The product's own shape is two levels (kind folder, set folder); two more are allowed for a player's own grouping. Deeper folders are counted in `directoriesBeyondDepth`.
- Each entry records `relativeDir`: its folder relative to the root that found it, with no leading or trailing separator, empty for the root itself. For a trashed file it is measured against the trash directory, so a trashed set folder keeps its name.
- The trash is queued as its own root with its own flag. Meeting it as a child is skipped, or it would be scanned twice as ordinary content.
- Accepted files end in `.q99r`. Trash roots also accept the quarantine leaf `<name>.q99r.<stamp>.bak`, and only there. A trashed entry's `fileName` is the original name; `path` stays the real file.
- `.part` files are not indexed. Directories named like a replay are not indexed.
- `maxFiles` (default 100000) stops the whole walk when reached, not just the current directory.

### Two phases and progressive loading

- Phase 1 enumerates everything and opens nothing. `FindFirstFileW` already returns write times, so the whole library costs one directory walk. Candidates are sorted by write time descending with the path as tiebreak, so the order is deterministic.
- Phase 2 opens and parses files newest first in chunks of `loadChunkFiles` (default 24, a little above one screen of rows), publishing a partial snapshot after each chunk.
- There is no final re-sort. Phase 1's order is already deterministic, so each partial snapshot is a true prefix of the finished one and rows on screen never move as more arrive. Display order is the model's job.
- Partial snapshots have `complete == false`. Only the final one is complete.
- `maxLoadedFiles` is an optional ceiling (0 = none, the default). Whatever it drops is counted in `filesBeyondLimit` and shown, because a library that is partly invisible must say so.
- The public generation counter advances atomically with each publish, and each chunk is published under its own generation. Advancing it at scan start would let a consumer sample the new number against the empty placeholder and never fetch the real result.

### Loading one entry

`ReplayScanner::loadEntry()` is public because every state-changing action revalidates its target through it.

- A Q99R-v2 file is parsed without retaining the timeline and without the whole-file digest. The catalog is acceleration only; Watch and Verify reparse with the digest enabled before trusting the row.
- For a v2 file the legacy v1 manifest fields are not decoded. Only a common browser view (stable id, date, duration) is filled in. Anything about simulation, players or source must come from `startV2`.
- `hasEndV2` records that the parser actually read a game-end record. A default-constructed end record is indistinguishable from a real 0-0, so the browser must never show `endV2` without it. `matches[0].hasEnd` is a weaker predicate (that span exists only with a start and a nonzero frame count).
- The entry keeps the RCI3 attestation the parser reported, so the browser can tell verified content drift from a real mismatch.
- At most 64 matches are retained per entry (`kMaxRetainedMatches`); a hostile legacy file may declare 4096.

### Stable ids

The stable id is an FNV-1a hash of the session UUID when the file parsed, otherwise of the lower-cased canonical path (with a different seed). It is never zero, because zero means "no selection" in the browser model. It is stable across scans and renames.

### Cache

The cache ("RCCC", version 1) is derived acceleration only.

- Versioned, CRC'd, bounded (20000 records, 64 MB file, 64 KB manifest, 512 KB footer per record), atomically replaced.
- Guarded by an exclusive process lock (a lock file opened with no sharing). If the lock cannot be taken, another caster owns the cache: this process opens it read-only and rescans. Stores to a read-only cache are dropped.
- A corrupt or version-mismatched cache is discarded and rebuilt, never partly trusted. An empty cache is a valid start.
- A record is served only when file identity, size and write time all still match.
- Records are rebuilt through the codec, so a cache row cannot decode into a shape the parser would reject.
- V2 files are never cached. The cache schema is v1-only; flattening a v2 row into it would erase the start proof that makes it watchable. V2 files are reparsed on every scan.

### Source kind

`resolvedSourceOf()` is the one place that decides what a replay came from. A v2 file answers from `startV2.manifest.display.sourceKind` once the parser read the start (metadata-only classification is enough). A legacy file answers from its v1 manifest. Otherwise the answer is Unknown. A default-constructed v2 start reads as offline, so the default must never be used.

A replay of unknown source is never hidden by a source filter.

### Filter and sort

`applyQuery` is pure. It returns indices into the snapshot, filtered and totally ordered.

- The open folder (`directoryScope`) is tested first and is exact, not a prefix: a folder shows its own files; the folders under it are drawn by the browser. The trash is its own scope.
- The open folder is not part of `active()` and survives a filter reset. It is where the user is, not what they asked to hide.
- Status visibility: corrupt and unsupported rows are visible by default. Hiding a broken file is how a user loses a recording without noticing.
- Fighter count filter: 0 = any, 2 = two fighters only, 4 = more than two.
- Character filters use resolved ids. Base and alternate (Stand) forms are distinct identities, although aliases let one search term find both. Side filters require characters on side 0 or side 1.
- Search covers title, lane names, character labels, engine tokens and community aliases. The character set for an entry is the manifest roster plus every indexed match's roster.
- Sort keys: Newest, Oldest, Title, Duration, Match count, Result, Status, Game order. Ties fall back to file name, then stable id, then path, so the order is total and a partial snapshot orders the same way as a complete one.
- Game order groups by (folder, series UUID) and computes each group's date over the whole folder, so filtering out a set's last game does not move the set.
- 10,000 rows filter and sort within a UI frame budget; the test pins this to catch an accidental quadratic.

## Browser model

Files: [ReplayBrowserModel.h](../src/client/replay/ReplayBrowserModel.h), [ReplayBrowserModel.cpp](../src/client/replay/ReplayBrowserModel.cpp).

The renderer-independent Replays page: selection, query, filter state, action availability with typed disable reasons, and every file operation. Renderers draw this model; they do not reimplement compatibility, status text, roster presentation or file policy.

### Safety rules

- Destructive actions (move to trash, permanent purge, overwrite on rename) need an explicit target and a separate confirmation. `requestAction()` only arms a pending confirmation bound to the exact file identity. `confirmAction()` with the matching single-use token performs it.
- Every state-changing action revalidates its target against the file identity captured at scan time and refuses when the file changed or is missing. It revalidates again at execution, because the confirmation prompt is a window in which the file can change.
- Publishing a new snapshot cancels any pending confirmation.
- Every string that reaches a renderer passes `sanitizeForDisplay()`, so no replay can emit a terminal escape sequence.
- Filter, scroll, expanded match and selection are captured and restored around playback. Selection is preserved by stable id, not index. Selecting a row collapses the expanded match, so scroll and expansion are restored after the selection.
- The model returns paths taken from the scanned root only. It never builds a command line and never derives a path from replay metadata.

### Status

The compatibility layer's badge and detail are kept verbatim for the diagnostics view and support. The default view shows plain-language text, each with a typed tone (Ready, Pending, Attention, Broken, Recording):

| Label | Meaning |
| --- | --- |
| Ready | watchable |
| Ready (older files) | watchable with a content-root difference |
| Checking... | runtime identities not resolved yet |
| Game not set up | identities resolved and still unknown; points at the game folder setting |
| Different game files | content mismatch |
| Different version | unsupported build or schema |
| Unfinished | no final footer |
| Damaged file | corrupt |
| Recording now | still being written |

Rules behind these:

- "Can I watch it" and "how well is it checked" are different facts and are never merged into one sentence. Integrity and simulation verification are separate lines. Neither implies authenticity.
- A rematch reads "Ready" like a first game. Which proof playback will perform is carried as a typed verification mode, derived from the recorded manifest identity (never by matching status text), and stated on the details page. The rematch label is reapplied after the status branches, because some branches replace the detail text.
- A content-root difference without attestation is still watchable. The launch binds the recorded root, and the frame-by-frame verification decides: if the differing files change the simulation, playback reports a real divergence.
- While the caster is still hashing the installed game, every entry classifies RuntimeUnknown; the model reads that as "Checking...". "Game not set up" is used only once the identities are in and still unknown. Only the wording changes, not the decision.
- An empty, incomplete placeholder snapshot reads as in progress. "No replays yet" needs a completed scan.
- A recorded simulation-verified success counts only against the identity (content root and runtime id) that produced it.
- The metadata scan does not decode input blocks, so the input-domain claim comes from the CPU contract until a full Verify replaces it.
- The default list and summary never show hex digests, ids or fingerprints. Those stay in the diagnostics view.

### Who played

One pass (`playerTokensFor`) names the participants, and both the row title and the outcome use it.

- The name is the recorded source-lane name. For v2 files it is the only human-readable name. The native 20-byte display names are not used: the v2 recorder writes them empty and they are code-page tagged, not UTF-8.
- A CPU slot says CPU. Its lane label is not who played, and no "(CPU)" suffix is added.
- A missing name is the ordinary offline case and falls back to the slot label, the same text the summary and details use.
- Two players with the same nickname are qualified by slot. Only colliding tokens are qualified, and collisions are decided over the unqualified names in a first pass.
- Row label: the user's local title if set, otherwise who played and as whom (`Alice (Akari) vs Bob (Multi)`). The recorded manifest title and the file name are not used for the row; they remain for search and the details page.
- `matchupTextFor()` stays the character-only matchup for diagnostics.
- A v2 entry's roster is read from `startV2` (explicit sides, lane names), never from the default-constructed legacy manifest.
- Teams keep both sides whole and in slot order, side 0 on the left, matching the rounds cell. A one-sided roster (permitted by the container, never written) is stated as such. An empty roster returns the same text as `matchupTextFor()`.

### Roster presentation

- Resolved character names are shown, not base families. Base and Stand alternate are distinct identities.
- Hidden-column characters (Tiria 30, Corin 32, Yoshie 33) are ordinary playable identities. Their badge describes grid position and must not read as locked or unsupported.
- Selectable Kanako 24 is a roster identity of its own.
- Internal actors (Edifel 34, partner Kanako 35, C-Serika form 36) are never listed as participants.
- An id that is structurally valid but not in this build's catalog is shown as unknown, never given a borrowed name.

### Score and outcome

- The rounds cell shows per-side rounds won, side 0 first, from the v2 end record's round tallies (inside the canonical digest). It is never reordered to put the winner first, and it is not a count of games.
- `...` is the "no score recorded" sentinel; renderers draw it as a dash. It is used when there is no end record (`hasEndV2` false), when the file has no footer, when the record claims a winner with zero rounds, and for every legacy v1 file (the v1 recorder writes both tallies as zero).
- The details line reads `Rounds 2-1 (first to 2)`. The format is quoted only when `roundsToWinMinusOne` is at most 2, the largest value the game can produce (its config table has three entries). The file field is an unchecked u32, so a larger value is not quoted. The tallies are still shown.
- The outcome names people, not characters or side masks: `Alice wins`, `Alice + Bob win`. The side-mask text stays in `resultText` for diagnostics.
- When nobody won, only a Completed terminal is a "Draw". Every other terminal reads `No result: ...` with the reason, and an unknown terminal is not a draw either. The winner mask alone cannot tell an abort from a draw, because non-Completed terminals are required to carry mask 0 and still get a footer. All of these strings fit the 22-column details cell.
- A v2 file records its own index in the session and nothing about earlier games. The details say "game N" and state that the set score is not in the file.
- Durations use the nominal 60.6 Hz for display only.

### Actions

Actions: watch set, watch match, start at round, verify file, verify simulation, rename, favorite, tags, note, export match, import external, reveal folder, move to trash, undo trash, permanent purge, clear filters, refresh. Each has an enabled flag and a typed disable reason with both a verbatim text (CLI, logs) and a plain text (browser).

- Watch needs a watchable compatibility decision. Without an installed build, structure can be proven but playback cannot.
- A footerless file can be inspected and deleted but never played or recovered. Legacy `.part` artifacts cannot be imported either.
- A trashed file cannot be watched or verified: the quarantine leaf no longer has the `.q99r` name the launch path requires. The reason given is "restore it first".
- Start-at-round is disabled for v2 files (seek not implemented): the runtime does not expose a fresh bootstrap/hidden-seek transaction, and the model never offers a control the launch path would ignore.
- Verify simulation stays disabled until the runtime declares itself capable. The model only produces the launch request; the proof happens in the playback process and is recorded in the annotation store on success. Structural verification never claims simulation verification.
- Permanent purge is available only for a row in the trash. The model enforces this itself, not only the menu.
- Undo trash is available when this session trashed something or when a trashed row is selected.
- Rename uses create-new semantics and never replaces an existing replay. The recorded manifest title is untouched; the local override is stored as an annotation.
- Export writes a new, independently bootable one-match file with a new identity and provenance back to the parent. Frames and events are emitted in timeline order in blocks the codec limits allow.
- Legacy multi-match watch: when a match has no independent bootstrap, playback walks back to the earliest required segment and the browser says where playback begins.
- Clear filters is available exactly when a filter is active.
- An external replay is validated exactly like a library file, then treated as read-only. It is never added to the library, renamed or written. A traversal path is refused.

### Trash

- One shared `.trash` at the library root. A replay trashed out of a set folder is quarantined under the same folder name inside the trash. The scanner measures a trashed file's `relativeDir` against the trash directory, so both halves read the same string.
- Restore of a selected trashed row rebuilds the destination from the quarantine leaf and `relativeDir`, not from the in-memory undo record. It works after a restart and for files another session trashed.
- The file goes back into its set folder. If that folder is gone it is recreated.

## Folder playback

File: [ReplayFolderPlayback.h](../src/client/replay/ReplayFolderPlayback.h).

`folderPlaybackOrder()` freezes the play order of one directory, independent of the browser's search and display sort.

- It needs a complete snapshot; otherwise the order is empty.
- It takes entries sitting directly in the directory, excluding trashed and `.part` entries.
- Base order is recorded time ascending, path as tiebreak.
- Games that carry series metadata and a nonzero series UUID are then reordered among their own positions by `gameOrdinalInSeries`. A clock adjustment or a rename therefore cannot reorder the games of one set.

`folderPlaybackCompleted()` is true only when the process exit code is 0, a result was received, and the result says the game was played through.

## Compatibility

### Legacy (v1) decision

Files: [ReplayCompatibility.h](../src/client/replay/ReplayCompatibility.h), [ReplayCompatibility.cpp](../src/client/replay/ReplayCompatibility.cpp).

`evaluate()` is a pure function of two structs (the installed side and the file side). No I/O, no globals, no override parameter. It considers ten identities, each with its own reason code:

1. container decoder major/minor
2. logical action schema (input domain, lane/slot feature bits)
3. QOH executable SHA-256 / build
4. runtime simulation compatibility id
5. deterministic state-region/schema fingerprint
6. bootstrap and lifecycle-event schemas
7. state-hash projection/algorithm
8. content-manifest root
9. optional checkpoint schema/codec
10. participant/team/CPU feature support

Rules:

- `Exact` requires every simulation-critical identity to match.
- `Compatible` is produced only by an explicit allowlist entry in which every field matches (no wildcards). The shipping allowlist is empty; an entry may be added only after the qualification matrix has replayed files across the two builds and matched every state proof. Executable, content and catalog identities are not part of an allowlist entry: content equality is proven by digest.
- Evaluation order: corruption first (it dominates everything), then the container decoder, then action schema / participants / team / CPU features, then the optional checkpoint, then "runtime unknown", then the simulation-critical identities, then completion.
- An unsupported checkpoint may be ignored only when an earlier compatible bootstrap exists. Otherwise playback is unsupported.
- When no installed game is resolved, the result is "file intact" with nothing to compare against, not a mismatch.
- Completion is evaluated after identity on purpose. A missing footer means the recording never completed, and incomplete files are inspect-only with no recovery path. But an incomplete recording of a build this install cannot run is reported as the identity problem, so the user is not sent looking for a better copy of a file that would never play.

### Content manifest

The content manifest is a deterministic root over the game directory. The caster builds it with `ContentManifestBuilder::build`, called from [Main.cpp](../src/client/Main.cpp), and keeps the result until the game directory changes.

- What is hashed is a conservative superset: every file under the game directory except explicit exclusions. A modded asset reports a content mismatch.
- Excluded directories (any depth, case-insensitive): `logs`, `replays`, `profiles`, `screenshots`, `.trash`, `.cache`, `build`, `dist`, `docs`, `licenses`.
- Excluded extensions: `.log`, `.q99r`, `.part`, `.tmp`, `.bak`, `.dmp`, `.pdb`, `.zip`, `.lnk`.
- Excluded names: this project's own binaries and scripts, user/presentation state (netplay ini, input json, `qohcnf.key`, wrapper ini), and caster-written state and distribution metadata (`qoh99caster.ini`, the controls json, `manifest.sha256`, readme files). Anything the caster or a deploy rewrites must be excluded, or every save reclassifies all existing replays as content mismatches against a byte-identical game.
- Paths are canonical: case-folded ASCII, `/` separators, relative to the game root. Entries are sorted canonically, because Windows and Wine enumerate directories in different orders. The root is a pure function of (path, size, digest); removing a file changes it.
- The walk never descends through a reparse point.
- The build can be cancelled; it then reports incomplete.

The per-file hash cache ("CQHC") is keyed by volume id, file id, size and write time, and is consulted only when all four match. It is acceleration only: a cached pass produces the same root. A corrupt cache file is rejected outright.

The cache file lives inside the game directory at `.cache\qoh99-content-hashes.bin` (portable install). That is safe only because `.cache` is in the excluded directories. If it stops being excluded, every launch that hashes anything changes the content root. A test checks the real path function against the policy.

### Q99R-v2 decision and preflight

Files: [ReplayCompatibilityV2.h](../src/client/replay/ReplayCompatibilityV2.h), [ReplayCompatibilityV2.cpp](../src/client/replay/ReplayCompatibilityV2.cpp), [ReplayProductV2.h](../src/client/replay/ReplayProductV2.h), [ReplayProductV2.cpp](../src/client/replay/ReplayProductV2.cpp).

This layer has no filesystem API. The parser supplies one normalized game plus source proofs; the broker holds only records and opaque identity values. The caster-side source identity (derived from the platform file id or the browser's selected-file identity) is never serialized to the DLL and is not a path.

Compatibility states: Exact, RuntimeUnknown, ContentMismatch, Unsupported, Corrupt. There is no override and no version-based allowlist. The evaluation is fail-closed: Exact means every simulation-critical identity and every qualified topology rule matched.

Specific rules:

- The runtime identity is a complete runtime + content proof supplied by launcher preflight. It is not inferred from the legacy contract or the executable. An identity that is present but not marked known stays refused.
- The state-hash algorithm is checked by membership, not equality. Every other id describes what the state is; this one only says which primitive computed the proof, and the runtime keeps every primitive it has written. Equality would make every older recording unwatchable when the primitive changes.
- The conservative whole-directory content root is checked after every schema and identity field, so a real schema difference is never reported as a content problem.
- Root drift alone is forgiven only against the file's RCI3 attestation: when the complete recorded compatibility identity, including the byte-verified simulation and validation content roots, equals the installed one field for field. The changed bytes are then provably outside the verified simulation set (the typical case is the caster saving its own settings). No attestation, or any identity difference, keeps the strict root equality. The relaxation covers the conservative root only.
- Legacy content roots: the identity can also carry the installation's roots under the pre-v2 membership rule, so a recording made before the roots narrowed to `.chr` can be verified against the rule it was made under. Playback only.

Verification mode, decided once at preflight from the recorded manifest identity:

- A first game (generation 1) is ByteExact: every recorded pre/post state hash must reproduce.
- A rematch recording is BehaviourVerified. It began on top of the previous match's memory image, which a fresh boot cannot reconstruct, so its byte-exact state hash cannot match. Inputs, lifecycle, dispatcher results, digest chain and terminal are still verified.
- A recording whose state-schema id this build has superseded is also demoted to BehaviourVerified (it hashes a different set of bytes). This flag is carried separately because the runtime derives the rematch mode on its own and only this reason has to be told to it.
- The mode is never a reason to refuse a file. It only changes the wording, and it is only ever a demotion.
- `PreparedReplayV2::verificationMode()` must include the superseded-schema demotion. The broker checks the runtime's result against it, so both views must come from one place.

Preflight (`ReplayBrokerV2::prepare`) fully validates and prebuffers before returning Ready, and leaves its output untouched on failure. The facts it requires from the parser are deliberately redundant (presence and verification bits), so a truncated `.part` cannot be relabelled as sealed and a sealed file with an unverified footer cannot be streamed as a completed game. A file that is sealed and verified but was left under a `.part` name after a crash keeps that bit, so the selected-file proof stays truthful.

- The RCI3 envelope must be attested for playback; a legacy envelope is not accepted.
- The prepared frame array has exactly `frameCount` elements and cannot grow while a game process is alive. Events stay in their canonical pre/frame/post bundles.
- Palettes come straight from the parser. An older file has none and plays in the characters' own colours.
- A preflight result carries two texts: `detail` for the player (the cause in their terms and what to change) and `technicalDetail` for the log. The caller shows one and logs the other.

`ReplayProductV2` is the only place that turns parser proofs into a launchable source envelope. It performs no I/O, produces exactly one independently bootable finalized game, requires the retained complete timeline and a proven sealed footer/digest, and leaves its output unchanged on failure. The sealed classification and the whole-file SHA-256 verdict are separate facts.

## Playback broker

Files: [ReplayBrokerV2.h](../src/client/replay/ReplayBrokerV2.h), [ReplayBrokerV2.cpp](../src/client/replay/ReplayBrokerV2.cpp).

### Lifecycle

1. `prepare()`: preflight is complete before a listener can exist.
2. `setNextGameProvider()` (folder playback only), before listening.
3. `listenBeforeInjection()`: called from the launcher's suspended-process callback. A true return proves the pipe is created and listening before DLL injection. `create()` on the listener must not return true until the endpoint can accept a client.
4. `markInjectionStarted()`: called after injection and config transfer. `serve()` refuses to accept a connection before this.
5. `serve()`: a blocking, finite lifecycle that may run on a caster worker thread. A process monitor is required, because process exit alone is never replay success.

Inside `serve()`:

1. Accept the connection and read `PlaybackHello`.
2. Send `PlaybackSessionInfo`, `PlaybackGameStart`, palettes (immediately after the game start and before any frame), then `PlaybackFrames` in batches of 256 and `PlaybackEvents` in batches of 512, then `PlaybackEndpoint`.
3. While sending, the broker polls the inbound side without blocking. The runtime may report status (waiting for start, bootstrapping) while it receives the stream. A Result, Bye or ACK before the endpoint is a protocol violation.
4. Await the result. Accept `PlaybackStatus` and `PlaybackCommandAck`; forward queued viewer commands as `PlaybackCommand`.
5. On `PlaybackResult`, check it binds the selected game (below).
6. Either hand off to the next file (folder playback) or drain: send an Exit command, accept its ACK, read `PlaybackBye`, close, and wait for the process to exit.

Success requires a complete, game-bound result for each file. The final file also requires the Exit ACK, a matching Bye and a finite process exit.

A palette send failure does not fail the session; the replay plays in default colours.

### Timeouts

Defaults: connect 15 s, hello 8 s, I/O progress 8 s, result 300 s, drain 8 s, process exit 8 s. The poll slice is 50 ms.

The result timeout is a liveness deadline, not a total duration. The viewer controls pause, frame-step and speed from inside the game, so a playback can outlast any fixed budget. The deadline is re-armed by every accepted `PlaybackStatus` and every matched `PlaybackCommandAck`. The runtime sends a status at least every 250 ms even while holding, so the deadline still fires on a runtime that stopped talking. Only frames that passed the binding check and their own decode may re-arm it; an unbound or malformed frame closes the connection.

### Result binding

The result must match the prepared file: endpoint kind, headless flag, validated source byte count and range digest, file digest, canonical game digest, recorded terminal, final rolling digest, post-tail state hash, and it must not consume more records than the endpoint has. The endpoint must be a recorded game end; a non-finalized endpoint is refused.

- The echoed simulation contract is compared against the recorded contract (the one the runtime was bound to), not the installed one. Preflight is what admits the installed runtime, and it may forgive a content-root difference; comparing against the installed contract would reject attested replays at the last step. The state-hash algorithm field is compared by membership, because a newer build echoes its own algorithm id while replaying an older file. Everything else must equal the recording.
- A verified result must have consumed the complete endpoint.
- The mode chosen at preflight and the returned reason must agree in both directions. A BehaviourVerified file must return `VerifiedBehaviourOnly`; a ByteExact file must not. A ByteExact file must return `VerifiedCompleted` for a Completed terminal and `VerifiedAbnormalEnd` otherwise.
- `CompletedWithDivergence` (ran to the end with a divergence partway) is exempt from the mode and terminal cross-checks. It is not a verified reproduction and is never reported as one, but it is not a playback failure either: the viewer watched the whole recording.
- The Bye must match the result: normal after a verified or divergence result, user-exit after `UserExit`, failure otherwise; it must carry the same next record and the drain command id.

Final state: Complete for a verified (or divergence) result, Cancelled for `UserExit`, RuntimeFailure otherwise. One log line per replay names the verified terminal and whether the file was admitted with a content root that differs from the installed one.

Transport: an explicit EOF is kept distinct from a transport error. Closing the native window can race a write, including the handoff marker, and the launcher applies its own clean-native-exit check to the EOF case.

### Viewer commands

`enqueueCommand()` returns a broker-generated id, monotonic per launch and starting at 1. Zero means the command was refused locally. It is refused when nothing is prepared, in a terminal state, after the result was received, when the argument is invalid for the kind (for example a speed that is not on the closed ladder, or an argument on a kind that has none), and for Exit. Exit belongs to the broker's own drain. A refused command does not consume an id.

### Folder handoff

After a completed game's bound result, the broker asks the next-game provider for the next file. It asks only when the result was played through and the recorded terminal is Completed. The provider runs on `serve()`'s thread and must return a fully preflighted, immutable next game. At most the current and next replay are retained. An empty answer ends the playlist. An error explains a refused next file: the current game still drains normally, and the run result is then marked `nextGameRefused` with a failure state.

The handoff sends `PlaybackNextGame` (switch id, game identity, counts, source range, endpoint kind, superseded-schema flag, presentation flags with auto-start, runtime contract) and waits up to the drain timeout for `PlaybackNextGameAck`.

- The ACK is the FIFO barrier. Every earlier packet belongs to the old game (an old status queued before the ACK is still valid), and every later packet must use the new binding. No Exit is sent between games.
- Wire sequence, switch ids and command ids stay monotonic, even when the folder repeats one UUID. A repeated UUID does not admit another file's proof: each result must bind its own file digest.
- The runtime contract in the handoff is the loaded runtime's contract with only the recorded content root swapped in, matching the initial launch. An older recording's hash primitive is chosen in its GameStart and must not replace the local capability ids.

### Win32 pipe detail

A timed-out overlapped read is cancelled with `CancelIoEx`, and the cancel can race the completion. An operation that finished between the wait expiring and the cancel landing has already taken its bytes out of the pipe. The connection therefore reports whatever the kernel actually transferred instead of a bare timeout; dropping those bytes would lose one whole message from a sequence-bound stream.

Tests use in-memory implementations of the listener, connection and process-monitor interfaces that exchange the exact encoded frames. `ReplayBrokerV2` has no transport conditional.

### Playback outcome

File: [ReplayPlaybackOutcome.h](../src/client/replay/ReplayPlaybackOutcome.h).

- `replayClosedBeforeResultV2()`: closing the native game window can end IPC before a typed `UserExit` is sent. For an interactive run with a clean native exit, no playback result, and a MissingResult or ProcessExitedWithoutResult state, the caster treats it as "closed by the user". This outcome does not manufacture a result and does not advance a folder.
- `replayPlaybackCompletionTextV2()` gives the completion text per result reason: byte-exact verified, behaviour-verified, finished with differences from the recording, or plain "finished".

### Legacy broker (wire v1)

Files: [ReplayBroker.h](../src/client/replay/ReplayBroker.h), [ReplayBroker.cpp](../src/client/replay/ReplayBroker.cpp).

The legacy broker serves a v1 session file over `qipc::ipcReplayBrokerPipeName`. Its rules:

- The game never receives a filesystem path. The channel is separate from the one-shot launch pipe.
- `prepare()` does all untrusted-file work before the game exists: strict parse with CRC and footer digest verification, compatibility (no override), match and dependency resolution, and normalization of validated data only. Only finalized files are accepted. A file digest is reported as verified only when a footer carried one.
- A selection of match ordinal 0 plays the whole set. For a single match with no independent bootstrap the broker walks back to the earliest required segment. A single match resumes from its own bootstrap; the session bootstrap is only right for whole-set playback.
- The pipe is created before the game resumes. Generation, nonce and a strictly +1 sequence (starting at 1 in both directions) are checked on every frame. A replayed, reordered or dropped frame is a protocol violation.
- The session binding digest must equal the launch config's replay manifest digest; zero means "derive it".
- Serving is push-driven: one input block of 256 frames per turn, and the pipe is the flow control. The game stops reading when its prefetch ring is full. Up to 300000 frames are prebuffered; beyond that the broker streams, and on underrun it reports buffering and stalls. It never predicts and never polls hardware.
- The start the game resumes from must name the first frame that follows it.
- A Hello's `param1` is a reconnecting worker's resume point (0 = from the start). A seek to a frame the file does not contain is refused. A seek restarts the stream.
- Stopping breaks the pipe to unblock a worker parked in `ConnectNamedPipe` or `ReadFile`.

The v1 frame header ("QRP1", 44 bytes plus payload) is defined in `src/replay/ReplayIpcWire.h`; see [Replay-Runtime.md](Replay-Runtime.md). The wire version is bumped together with the DLL/caster build contract whenever a message shape changes, and a mismatch fails the launch contract.

## Annotations

Files: [ReplayAnnotations.h](../src/client/replay/ReplayAnnotations.h), [ReplayAnnotations.cpp](../src/client/replay/ReplayAnnotations.cpp).

Annotations are local, mutable, user-owned metadata for an immutable replay: favorite, local title override, tags, note, verification history, and recovery/export provenance. They live in a separate sidecar store and are never written into the `.q99r` container.

- Key: the session UUID. The file digest is stored when known (zero until the file has been fully verified) but is never the primary key, because an exported or recovered file has a new digest.
- Verification history keeps structural and simulation verification as separate facts with separate timestamps. The simulation entry records the content root and runtime simulation id that produced it.
- Setters validate (canonical replay text, per-field byte limits, no duplicate tags, tag count limit) and refuse; they do not truncate. The validators are exposed so the browser can say why text was refused.
- `mutableEntry` returns null only when the store is full (100000 entries).

Store format ("RAN1", version 1, little-endian, no struct is serialized directly):

```
 0  magic        4  "RAN1"
 4  version      4
 8  entryCount   4
12  bodyCrc32c   4  over everything after byte 16
16  entries...
```

Each entry: uuidLow 8, uuidHigh 8, fileDigest 32, flags 1, reserved 3, structuralVerifiedUnix 8, simulationVerifiedUnix 8, verifiedContentRoot 32, verifiedRuntimeSimulationId 8, sourceUuidLow 8, sourceUuidHigh 8, sourceDigest 32, then u16-length-prefixed title, note and source file name, then tagCount 1 and u16-prefixed tags.

The store is an untrusted input (users can edit it or copy it between machines). On any structural failure the store is emptied and load returns false: bad CRC, a version this build does not implement (discarded, never reinterpreted), trailing bytes, truncation, a count or length over its bound, or a file over 32 MB. Saving writes a temp file and atomically replaces the old one.

## Files

| File | Holds |
| --- | --- |
| [ReplayRecorderHost.h](../src/client/replay/ReplayRecorderHost.h) / [.cpp](../src/client/replay/ReplayRecorderHost.cpp) | recorder pipe hosts (legacy and V3), validation, folder resolution, battle log append |
| [ReplaySetNaming.h](../src/client/replay/ReplaySetNaming.h) / [.cpp](../src/client/replay/ReplaySetNaming.cpp) | kind folder, set folder and file token names |
| [ReplayBattleLog.h](../src/client/replay/ReplayBattleLog.h) / [.cpp](../src/client/replay/ReplayBattleLog.cpp) | battle log line format |
| [ReplayBattleLogFile.h](../src/client/replay/ReplayBattleLogFile.h) / [.cpp](../src/client/replay/ReplayBattleLogFile.cpp) | battle log append and read |
| [ReplayBattleStats.h](../src/client/replay/ReplayBattleStats.h) / [.cpp](../src/client/replay/ReplayBattleStats.cpp) | statistics over battle log rows |
| [ReplayCatalog.h](../src/client/replay/ReplayCatalog.h) / [.cpp](../src/client/replay/ReplayCatalog.cpp) | scanner, snapshots, cache, filter and sort |
| [ReplayBrowserModel.h](../src/client/replay/ReplayBrowserModel.h) / [.cpp](../src/client/replay/ReplayBrowserModel.cpp) | browser state, presentation text, actions, trash |
| [ReplayAnnotations.h](../src/client/replay/ReplayAnnotations.h) / [.cpp](../src/client/replay/ReplayAnnotations.cpp) | sidecar annotation store |
| [ReplayCompatibility.h](../src/client/replay/ReplayCompatibility.h) / [.cpp](../src/client/replay/ReplayCompatibility.cpp) | legacy decision, content manifest, content hash cache |
| [ReplayCompatibilityV2.h](../src/client/replay/ReplayCompatibilityV2.h) / [.cpp](../src/client/replay/ReplayCompatibilityV2.cpp) | v2 decision, preflight, prepared replay |
| [ReplayProductV2.h](../src/client/replay/ReplayProductV2.h) / [.cpp](../src/client/replay/ReplayProductV2.cpp) | parser output to preflight input |
| [ReplayBrokerV2.h](../src/client/replay/ReplayBrokerV2.h) / [.cpp](../src/client/replay/ReplayBrokerV2.cpp) | wire-v3 playback broker, Win32 pipe transport |
| [ReplayBroker.h](../src/client/replay/ReplayBroker.h) / [.cpp](../src/client/replay/ReplayBroker.cpp) | legacy playback broker |
| [ReplayFolderPlayback.h](../src/client/replay/ReplayFolderPlayback.h) | folder play order and completion test |
| [ReplayPlaybackOutcome.h](../src/client/replay/ReplayPlaybackOutcome.h) | closed-before-result outcome and completion text |

Tests live in `src/client/replay/tests/`: `test_replay_battle_log.cpp`, `test_replay_battle_log_file.cpp`, `test_replay_battle_stats.cpp`, `test_replay_broker_v2.cpp`, `test_replay_browser_model.cpp`, `test_replay_catalog.cpp`, `test_replay_compatibility.cpp`, `test_replay_incomplete_playback.cpp`, `test_replay_set_naming.cpp`.

Notes for test authors, taken from those files:

- Round-trip fixtures give every field a different value, including adjacent ones. Two adjacent zero fields hide a decoder that reads them in the wrong order. When a field is added to the battle log row, add it to the test's field-by-field comparison.
- Battle statistics fixtures use durations that are multiples of 303 frames (exactly 5 s at 60.60 Hz) and leave rounds unknown, so a result read from the tally instead of the mask fails.
- Fuzz input comes from a fixed generator so failures reproduce. Non-ASCII names are written as bytes, and a four-byte UTF-8 sequence is included because a walk-back that pops one continuation byte survives the three-byte case.
- A broker deadline test must spend real time; the fake transport has an optional real-time pace for that, and the test asserts it actually ran past the budget.
- Compatibility and broker fixtures use a real state-hash algorithm id. Compatibility asks whether this build can still compute the recorded primitive, so an invented id is correctly refused.
- Catalog ordering tests stamp write times explicitly and compare against the stamps, not file names (`r11` sorts before `r9`).

# Platform

The platform layer is the shared code for paths, encoding, PE images, the child environment and compatibility-layer detection. It exists so that the mod behaves the same on Windows and under Wine or Proton. Everything in it is game-free and can be tested with synthetic fixtures.

## Files

| File | Holds |
| --- | --- |
| [WidePath.h](../src/platform/WidePath.h), [WidePath.cpp](../src/platform/WidePath.cpp) | UTF-8/UTF-16 conversion, path helpers, state directory policy, atomic replace, quarantine |
| [CompatEnv.h](../src/platform/CompatEnv.h), [CompatEnv.cpp](../src/platform/CompatEnv.cpp) | Wine/Proton detection, child environment block |
| [CompatPreamble.h](../src/platform/CompatPreamble.h), [CompatPreamble.cpp](../src/platform/CompatPreamble.cpp) | session log preamble, optional provider loading |
| [PeImage.h](../src/platform/PeImage.h), [PeImage.cpp](../src/platform/PeImage.cpp) | bounded PE and import-table parsing, remote module resolution |
| [WineSocketRepair.h](../src/platform/WineSocketRepair.h), [WineSocketRepair.cpp](../src/platform/WineSocketRepair.cpp) | repair of duplicated-socket protocol info |
| [test_platform.cpp](../src/platform/tests/test_platform.cpp) | fixtures for all of the above |

Public headers stay light: none of them includes `<windows.h>`, except `WineSocketRepair.h`, which owns the `<winsock2.h>`-before-`<windows.h>` include order for its includers.

## Encoding

Text is UTF-8 inside the process and UTF-16 at Win32 calls.

- `widen` and `narrow` convert strictly. They reject embedded NUL bytes, invalid sequences and unpaired surrogates and return an empty string on failure. A path that cannot be represented exactly must never become a different path. Empty input gives empty output.
- `widenAcp` is for legacy text in the process ANSI code page (game data, strings read from the game image, old ini content). It converts best effort and is not for new code.
- UI code that handles pasted or peer-typed text uses its own lenient converters, because a malformed fragment there should degrade instead of making the whole text disappear.

## Paths

Rules:

- No fixed-size path buffers. Every Win32 call that reports a required length is retried with a grown buffer.
- Directory paths that are roots (`exeDirW`, `stateRootW`) end with a backslash. Everything else does not.
- `exeDirW` is the directory of the running process image. Inside the injected DLL that is the game's directory.
- `dirOfW` returns the parent without a trailing backslash, except for a drive root. "C:" alone is a drive-relative path, which is a different location.
- `longPathW` adds the `\\?\` prefix (or `\\?\UNC\` for UNC paths) when a path is absolute and at least 240 characters long. Shorter, relative, already-prefixed and device-namespace paths are returned unchanged.
- `ensureDirW` creates every missing component and judges success by whether the directory exists afterwards, so a concurrent creator is not an error.
- `isDirWritableW` creates, writes, renames and deletes a probe file. The rename step matters: a mount reached through a Wine drive may allow creation while atomic replace would still fail. No probe file is left behind.

### State directory

The state root is where logs, replays and settings-adjacent state go. It is evaluated once per process and cached:

1. `QOH99_NETPLAY_STATE_DIR` when set, creatable and writable;
2. the executable's directory when writable (portable beside the exe);
3. a per-user folder under the local application data directory. When that variable is missing, the temp directory is used and still reported as this step, so callers only ever see three outcomes.

`logsRootW` and `replayRootW` are the state root plus `logs` and `replays`. A session directory is `logs/session_YYYYMMDD_HHMMSS_mmm_pPID`; log tooling, support bundles and the IPC session token depend on that format.

### Atomic replace and quarantine

- `atomicReplaceFileW` moves a finished temporary file over the target with replace-existing and write-through. Config and profile saves use it so a crash cannot leave a half-written file.
- `moveToTrashDirW` moves a corrupt or incompatible file into a trash directory under a timestamped, collision-free name instead of deleting it. It never replaces an existing file and allows a copy across volumes.
- `originalNameFromTrashLeafW` recovers the original leaf name from a quarantined one. It searches for the original extension instead of parsing the stamp, and returns false for any name the renamer could not have produced.

## Compatibility layer detection

`detectCompat` reports whether the process runs under Wine, with the Wine version, build id and host system from ntdll's Wine exports, plus whether Proton and Steam are present, inferred from environment variables. On native Windows the fields stay empty. The result is cached, thread-safe and never throws. It loads nothing. Strings from Wine are length-bounded.

Proton and Steam Input detection are for diagnostics only and never gate behaviour. The Wine flag does change behaviour in three places: launch phase deadlines are scaled (see [Caster](Caster.md)), the console backend is chosen differently, and a failed `ddraw` override stops a launch.

## Child environment

The game's DirectDraw wrapper exports a private pacing ABI, so Wine's builtin DirectDraw is never an acceptable substitute. The child process must be told `ddraw=n,b`.

- `mergeDdrawOverrideValue` removes every existing ddraw rule from one `WINEDLLOVERRIDES` value and appends exactly `ddraw=n,b`. Matching is ASCII case-insensitive and locale-independent, accepts both `ddraw` and `ddraw.dll`, and handles the grouped form `a,b=n,b` by removing only the ddraw name. `ddrawex` is a different module and survives. Unrelated rules survive byte for byte and in order, including disabling rules with an empty value. Empty segments carry no rule. Malformed input (no `=`, no module name, an empty name in a group) fails the merge instead of being rewritten.
- `mergeDdrawOverride` applies that to an environment entry list and creates the variable when it is absent. The merge is idempotent.
- `buildEnvironmentBlockW` sorts entries case-insensitively by name with the special `=X:` drive entries first, and double-NUL terminates the block for `CREATE_UNICODE_ENVIRONMENT`. An empty entry or an embedded NUL is rejected. An empty environment is still two NULs.

The drive entries are the per-drive current directories. Dropping them changes the child's working directories.

## Session preamble

Every component (caster, injected DLL, wrapper, relay) writes the same first block of log records: build, compatibility layer, state directory and which policy step chose it, timer verdict, and the absolute path of each runtime module the package owns. One record per line, with free-form values quoted.

The preamble records the performance-counter verdict because a prefix with a broken or oddly scaled counter makes every pacing measurement meaningless.

It does not record session cookies, peer addresses, relay credentials, nicknames, or any user path other than the state root. A support bundle is meant to be shareable. Hashes are left empty at caster startup; the launcher logs the authoritative digests at preflight.

`writeSessionPreamble` emits the records through the caller's own log sink; a null sink is a no-op.

`loadOptionalModule` loads an optional system DLL (DbgHelp, BCrypt, WinINet) at run time instead of importing it, so a prefix without a working implementation degrades instead of failing to start. It reuses a module that is already mapped, prefers the System32 search path, and falls back to the default search on hosts that reject that flag.

## PE images

`PeImage` is the project's one bounded PE and import-table implementation. Every RVA, data directory, import descriptor, thunk and imported name is checked against `SizeOfImage` and against readable committed memory before it is dereferenced.

- Header rules are shared between the flat-buffer parser and the mapped-module parser; only the readability predicate differs. `e_lfanew` must be small, aligned and outside the DOS header. Only PE32/i386 images are accepted. Pages that are no-access or execute-only count as unreadable.
- `validateHostImage` adds identity: the address must be a real loaded module base, and the whole image range must be committed and belong to the same allocation. This is the gate to run before using any fixed game address.
- `findImportSlot` finds the import slot for a DLL and function name. The DLL name matches with or without `.dll`, case-insensitively; the function name is case-sensitive. Imports by ordinal are skipped. A bound import without a name table cannot be matched.
- `patchImportSlot` changes protection, writes, restores protection and flushes the instruction cache. The original value is captured on the first patch so it can be rolled back. A failure to restore protection after a successful write is reported, not hidden. Clock and COM interception patch the game's own import slots this way instead of detouring Wine's implementation code.

### Remote module resolution

The launcher resolves `LoadLibraryW` in the target process by module and RVA.

- `remoteModuleBase` enumerates the target's modules with bounded retries, because a just-created process answers with a retryable error while its module list is being built.
- A process created suspended has an empty module list and only ntdll mapped. Enumeration cannot resolve kernel32 there, and nothing populates the list until the process resumes. `remoteModuleBaseOrValidatedCandidate` therefore tries enumeration first and then takes the caller's own load address for the same module as a candidate. System DLLs map at one base per boot session, but the candidate is never trusted: the image at that address is read from the target and must match the expected machine, image size and export.
- When the candidate is not mapped yet, the result is reported as unverified, not as a failure. The caller confirms the base after the remote thread has run the loader.
- `remoteValidateModule` reads only the ranges it needs. A mapped system image has pages that cannot be read as one block. The export table size is bounded before allocation, and the export name must match exactly including its terminator.
- An invalid-handle value is not rejected up front, because it is bit-identical to the current-process pseudo-handle. The kernel decides.

## Socket handover under Wine

The caster duplicates its bound UDP sockets into the game and passes the protocol-info record over IPC. Wine can return that record with the socket type and protocol unset, which gives the DLL a socket of the wrong type or a failed adoption. The project only transfers IPv4 UDP sockets, so `repairDuplicatedUdpProtocolInfo` fills address family, socket type and protocol, but only for fields that are zero. A field the provider answered is never overwritten. It returns whether anything changed, for logging.

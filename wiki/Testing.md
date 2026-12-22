# Testing

All tests are registered with CTest from [CMakeLists.txt](../CMakeLists.txt). `qoh99_re` and `ddraw_wrapper` register their own tests from their own CMake files, and both are added as subdirectories, so one build tree runs everything.

Test binaries link the static C runtime, and the ones that share code with the DLL are built 32-bit like the artifacts that load beside the game.

## Kinds of test

| Kind | What it proves | What it cannot prove |
| --- | --- | --- |
| Pure unit test | Logic that has no Win32 and no game memory: policies, codecs, protocol state machines, the rollback layer, the training engine. | That the injected code calls the logic, or calls it in the right place. |
| Loopback and process test | Sockets, relay and spectator stacks on one machine, including tests that start child processes. | Behaviour across two clocks or a real NAT. |
| Source pin | That a piece of code which only runs inside the game still has the shape a fix gave it. See below. | Numbers and runtime behaviour. |
| Executable fixture test | That the generated runtime profile picks the right column for each real game executable. | Anything about a full install. |
| Deterministic soak | The production netplay stack against a toy simulation on an impaired, seeded network. | The game's own simulation. |
| Live lane | Two real game processes reach character select, load, agree at the post-load layout check, exchange confirmed gameplay hashes and stay in sync. | Anything interactive: live lanes run the unattended command-line path, not the caster screens. |

## Suites

Names are the CTest names.

### Run without a game

| CTest name | Binary | Scope |
| --- | --- | --- |
| `qoh99_logging` | `qoh99_log_tests` | Log file behaviour across processes ([LogTests.cpp](../src/tests/LogTests.cpp)). |
| `qoh99_caster_selftests` | `qoh99caster --tests` | Transport tests compiled into the caster ([Tests.cpp](../src/tests/Tests.cpp)). See below. |
| `qoh99_production_surface` | `qoh99_production_tests` | The DLL surface against the RE model, plus the source pins ([production/](../src/tests/production)). See below. |
| `qoh99_training_core` | `qoh99_training_tests` | The pure training engine. |
| `qoh99_rollback_layer` | `qoh99_rollback_tests` | Savestate profile, sync hash, rollback runtime. |
| `qoh99_network_p0` | `qoh99_network_tests` | The broad netplay suite. Needs the executable fixtures. |
| `qoh99_runtime_profiles` | `qoh99_runtime_profile_tests` | Profile selection per executable. Needs the executable fixtures. |
| `qoh99_replay_core` | `qoh99_replay_core_tests` | Replay container and playback core. |
| `qoh99_content_identity` | `qoh99_content_identity_tests` | Content admission. |
| `qoh99_crash_context` | `qoh99_crash_context_tests` | Crash context records. |
| `qoh99_opening_movie` | `qoh99_opening_movie_tests` | Opening movie handling. |
| `qoh99_spectator_stack`, `qoh99_spectator_production` | spectator test binaries | Spectator protocol, archive and session. |
| `qoh99_resilient_spectator*`, `qoh99_resilient_topology*`, `qoh99_topology_authority_signature`, `qoh99_released_client_root_control`, `qoh99_client_root_qualification` | resilient spectator binaries | Spectator topology, authority and node runtime, in-process and as local processes. |
| `qoh99_soak_quick` | `qoh99_soak_tests --quick` | Deterministic impairment soak. The `qoh99_soak_full` and `qoh99_soak_nightly` build targets run the longer forms and are not CTest cases. |
| `qoh99_re_unit`, `qoh99_re_manifest`, `qoh99_re_scan` | `qoh99_re` | The RE model and its generated data. |
| `surface_ops`, `hidden_resource_fill`, `surface_gdi_bridge`, `movie_policy`, `presentation_policy`, `input_display_layout`, `replay_hud`, `pe_parser` | `ddraw_wrapper` | Wrapper policies and helpers. |

### Python-driven, no game

Registered only on Windows and only when CMake finds a Python 3 interpreter.

| CTest name | Scope |
| --- | --- |
| `qoh99_local_autopunch_semantics` | Hole-punch relay semantics on one machine. |
| `qoh99_live_e2e_lifecycle` | The live harness's own lifecycle logic. No game is started. |
| `qoh99_relay_live_smoke` | Starts `qoh99caster relay` and talks to it. |
| `qoh99_agent_protocol` | Wire contract of the remote test agent, without a second machine. |
| `qoh99_auto_route_smoke` | Two caster pairs with `--rendezvous-only`. It validates a complete content-attested install first, so it needs `QOH99_AUTO_ROUTE_GAME_EXE` set to a full-install `qoh99.exe`. It never launches the game. |

### Live lanes

A live lane starts real game processes. The lanes are registered only when all of these hold:

- `QOH99_ENABLE_LIVE_GAME_E2E` is on (the default).
- The `ddraw` wrapper target is part of the build.
- `QOH99_LIVE_GAME_EXE` points at an existing `qoh99.exe` in a complete install, and `System/QOHcnf.key` exists beside it.

If any condition fails the lanes are not registered at all. CTest then reports a green run that contains no live test. Check the test count, or run `ctest -N -L live`, before trusting a result.

- `qoh99_game_e2e_*` lanes run [live_game_e2e.py](../src/netplay/tests/live_game_e2e.py): two casters and two physically separate game copies for 300 gameplay ticks, over a named route and config variant, optionally with a spectator.
- `qoh99_training_live_e2e` runs [live_training_e2e.py](../src/netplay/tests/live_training_e2e.py): one process, Release artifacts only.
- `qoh99_game_e2e_dist_*` lanes place one role on a second machine. They register only when `QOH99_LIVE_GAME_REMOTE_HOST` and `QOH99_LIVE_GAME_CONTROLLER_ADDRESS` are both set. Two processes on one machine share one clock, so only these lanes can exercise clock drift and the rollback balance controller.

All live lanes carry the labels `live;e2e;game` (plus `training`, `spectator;caster` or `distributed`), run serially and share the `qoh99_live_game` resource lock. Game copies, casters and logs stay under the build tree. A passing run keeps its reports and logs and removes the disposable game copy.

Live harness assertions read session logs. A check that reads an empty text passes, so a harness change that moves or archives the logs must be followed by a deliberate failing run.

## The caster self-tests

[Tests.cpp](../src/tests/Tests.cpp) is compiled into the caster and run with `qoh99caster --tests`. It covers transport tests: UDP and TCP sockets on loopback, message framing with CRC, reliable in-order delivery under drops, keep-alive timeout and timer sanity. It also holds static tests of the address registry, input packing, the scene state machine, the Controls page text, session log retention, the wave loudness helper and the translation lookup.

The reliable-channel tests wire two channels through a queue that a `pump()` call drains, so acknowledgements never arrive re-entrantly. A drop mask selects which outgoing datagrams are lost: bit n drops that side's nth datagram, counting retransmits.

Tests that change the UI language restore it before returning, so state does not leak into later tests.

## The production suite

`qoh99_production_tests` is host-side. It links the RE model and the savestate and hash sources, but not the DLL. Its files:

| File | Scope |
| --- | --- |
| [test_production_addresses.cpp](../src/tests/production/test_production_addresses.cpp) | Address aliases equal the RE model. A sweep of `src/` for bare code addresses. Wording of player-facing failure text. |
| [test_production_regions.cpp](../src/tests/production/test_production_regions.cpp) | The save set is derived from the region catalog; which regions are hashed, restored or left alone. |
| [test_production_phase.cpp](../src/tests/production/test_production_phase.cpp) | Rollback eligibility by scene, launch and IPC validation, spectator wait and catch-up policies, config and audio determinism, many pins. |
| [test_production_frame_step.cpp](../src/tests/production/test_production_frame_step.cpp) | A host-side mirror of the self-test compare and skip rule. |
| [test_production_parity.cpp](../src/tests/production/test_production_parity.cpp) | The rollback manager and the savestate profile resolve the same regions and hash the same way. |
| [test_production_ai.cpp](../src/tests/production/test_production_ai.cpp) | AI engine state is classified as gameplay and hashed. |
| [test_production_native_ko.cpp](../src/tests/production/test_production_native_ko.cpp) | Pins on the test-only KO fallback. |
| [test_production_direct_boot.cpp](../src/tests/production/test_production_direct_boot.cpp) | Pins on the direct-boot path, plus the executable half of the formation contract. |
| [test_production_training.cpp](../src/tests/production/test_production_training.cpp) | Training ABI and IPC checks, and the bulk of the pins on the training runtime and the wrapper menus. |
| [ProductionSourceSupport.h](../src/tests/production/ProductionSourceSupport.h) | The shared source readers and pin helpers. |

### The address sweep

The December executable is the November one shifted by a fixed offset for every code entry above the build split point (see [Game builds and addresses](Game-Builds-and-Addresses.md)). A bare code literal above that line is a November address that lands mid-instruction in a December process. The sweep walks every `.cpp`, `.h`, `.hpp` and `.inl` under `src/`, strips comments and string literals, and fails on any six-digit code address above the split.

- Data addresses are exempt: data does not move between builds.
- A `static_assert` that compares a per-build lookup with a literal is allowed.
- Test directories are exempt, and nothing else is. A test must name both columns to prove which one is answered.
- A file that cannot be read fails the sweep, and so does a walk that saw fewer files than a fixed minimum.

A second scan reads the player-facing half of each `fail()` call in the caster and rejects implementation words such as API names. Words a player meets while setting up, such as port, firewall and address, are allowed. The scan fails if it examined too few call sites, so a renamed helper cannot make it pass.

### ABI tripwires

Some checks run as real code because the test includes both sides of an interface.

- The IPC launch struct has a tail check that follows whatever the last field is. When a field is appended, retarget the check; do not delete it.
- The training status struct grows by appended tiers. Each named tier is pinned. Only the newest tier equals `sizeof`; an older tier pins the offset where the next block starts. One append therefore moves several pins.
- Mirrored enum values and command kinds are pinned one by one, because a size check cannot see a renumber. Retired values are kept and never reused.
- Wrapper export ordinals are appended, never renumbered. Export names are pinned on both sides, because a missing export only makes the bridge degrade silently at runtime.
- The test includes the wrapper header and the DLL's hand-written copy of the overlay ABI, so their agreement is a compile-time comparison and not a text search.

## Source pins

Much of the mod runs only inside the injected 32-bit game or the wrapper: hooks, detours, the game-thread training integration, ImGui pages. No host-side binary can execute that code. A source pin reads the file as text and asserts on substrings. It holds the shape of a fix between live runs.

### How a pin is written

The helpers live in [ProductionSourceSupport.h](../src/tests/production/ProductionSourceSupport.h), in namespace `prodsrc`. Every test file reads sources through them.

- The project root comes from the `QOH99_PRODUCTION_SOURCE_ROOT` compile definition that CMake sets on the test target.
- `readProjectSource` and `readWorkspaceSource` load a file, remove carriage returns and, for C and C++ files, remove comments. Markers are written with `\n`; without the normalisation a checkout with CRLF line endings yields empty slices.
- The comment removal knows string, character and raw string literals, so `//` inside a literal stays. A line that held only a comment is dropped whole, and a trailing comment is cut together with the spaces before it. The text a pin sees is therefore the same whether a comment is present or not, and a pin cannot match comment text.
- Other files, such as batch and Python scripts, are returned as they are.
- `sourceSlice(source, begin, end)` (wrapped as `slice` in the direct-boot file) returns the text from the first match of `begin` up to the first match of `end` after it, or an empty string. Pins are taken on a slice so that a match elsewhere in the file cannot satisfy them.
- `functionBody(source, signature)` returns the text from the signature through the closing brace of the definition. It skips a match that reaches `;` before `{`, which is a forward declaration or a call, and it matches braces while ignoring comments and literals. It returns an empty string when there is no definition; the caller checks for that.
- `bracedBlock(source, marker)` is the same search for a statement such as an `if`, or for a braced initialiser.
- `checkBefore(text, a, b)` is true only when both markers are present and `a` comes first.
- `withoutWhitespace` removes whitespace so that reformatting does not break a pin.
- `countOccurrences` supports count pins: exactly one definition, exactly two call sites, a symbol referenced once.
- A pin is one of: present, absent, ordered (`checkBefore`) or counted.

### Rules that keep a pin honest

- An empty slice makes every absence check pass. Assert that the slice is not empty, and assert something known to be inside it before trusting what is absent.
- Pair an absence check with a positive control: show that the same token exists elsewhere, so the check is able to fail.
- A missing marker makes `find` return `npos`, which is larger than every real position. An ordering check written as `find(a) < find(b)` against a marker that no longer exists passes and proves nothing. `checkBefore` fails in that case.
- Anchor a slice on the definition. A forward declaration of the same name earlier in the file gives a slice with no body. `functionBody` skips the declaration.
- Take a whole function with `functionBody`. When a slice must span several functions, end it on the signature of the next function that is not part of it.
- End a slice on something that cannot occur inside it. An end marker of `return;` stops at the first early-out.
- Pin a signature up to the open parenthesis. A pinned `()` breaks when a parameter is added.
- Pin the call form (`name(`) and not the bare identifier when the word can also appear in a string or tooltip.
- When one token is a prefix of another, include the terminator in the pin.
- Do not put a backslash in a scanner pattern unless it is needed. A mangled pattern matches nothing, and that looks the same as clean code.
- A scan that derives its set from the source must also assert how many items it found.
- Avoid pinning whole functions or exact formatting. Pin the argument, the gate or the order that matters.

### Limits

- A pin sees text, not reachability. A function that is defined and never called passes every pin on its body. Where that matters, the call site is pinned too.
- A pin holds the shape of a fix: which call, which gate, which order. It does not check values or behaviour. Where the logic can run host-side, a unit test on the pure code carries the behaviour and the pin only checks that the game-side code asks the same question.
- A pin anchors on code: a function's signature, a statement, a string literal. The readers remove comments, so comment text is never a pin target and a fact that must hold is expressed in code, for example as a `static_assert`.
- Wall-clock behaviour is pinned by text only; the arithmetic behind it is executed in the unit suites.

## Fixtures and `QOH99_RE_EVIDENCE_ROOT`

`qoh99_runtime_profiles` and parts of `qoh99_network_p0` hash the two real game executables. They are found through the environment variable `QOH99_RE_EVIDENCE_ROOT`, read at test run time by [RuntimeExecutableFixtures.h](../src/netplay/tests/RuntimeExecutableFixtures.h). The directory must contain:

```
<root>/november/qoh99.exe
<root>/december/QOH99.EXE
```

There is no fallback to files in the repository. If the variable is unset or a file is missing, those tests fail with a message that names the variable. The game executables are not part of the repository.

This root holds executables only. It is not enough for `qoh99_auto_route_smoke` or the live lanes, which need a complete install.

Other fixtures:

- The caster self-tests build their own inputs in memory or under the system temp directory.
- The production suite uses the repository's own source files as its input.
- Live lanes copy the install named by `QOH99_LIVE_GAME_EXE` into the build tree and never modify the original.

## Running the non-live set

From the build tree, with the evidence root set:

```
set QOH99_RE_EVIDENCE_ROOT=<directory with november/ and december/>
ctest -C Release --output-on-failure -E "e2e|soak|game_"
```

The exclusion drops the live game lanes and the soak. For work that touches only training or UI code, run this set and show with `git diff --stat` that no netplay file changed, instead of running the live lanes.

To run one suite, use `-R`, for example `ctest -C Release -R qoh99_production_surface --output-on-failure`. To run only the live lanes, use `-L live`.

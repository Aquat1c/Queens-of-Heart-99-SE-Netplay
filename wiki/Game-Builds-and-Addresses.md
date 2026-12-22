# Game builds and addresses

This page describes how the injected DLL knows which game executable it is running in and where its functions and data are. Detection of the executable file, the attested variant and launch admission are on [Content and compatibility](Content-and-Compatibility.md#game-builds); this page covers the in-process side.

The address tables themselves live in [qoh99_manifest.toml](../qoh99_re/model/qoh99_manifest.toml) and the generated headers under `qoh99_re/include/qoh99/generated/`: `BuildProfiles.hpp`, `FunctionCatalog.hpp`, `NativeSymbolCatalog.hpp`, `AddressConstants.hpp`, `GameplayRegions.hpp`.

## The executable

The game is a 32-bit PE with a fixed image base, no ASLR and no relocation table. It always loads at that base, so every absolute address of a static is a stable runtime address. No pointer chasing is needed for statics, and a fault address inside the module maps directly to a function in the game binary.

## Two builds and the code shift

Two editions are registered, November (the 1126 release) and December, and both are qualified to run.

- Static data addresses are the same in both builds.
- Code addresses are the same up to a point in the image and differ by a fixed offset above it.
- The model classifies every native symbol by shift class. `IdentityLayout` means the same address in both builds. `ShiftedEntry` means the address depends on the build.
- A mis-selected profile on a shifted pair fails silently: the addresses are plausible, wrong, and land mid-instruction. That is why resolution is strict (below).

The shift must never be applied to a data address.

## Where addresses come from

The generated model is the only address and profile table. Production code does not carry its own literals for anything the model knows.

| Header | Role |
| --- | --- |
| [qoh99_game.h](../src/qoh99_game.h) | the lean game surface for the netplay module: aliases of model addresses for the frame dispatcher, input word, key state, scene and match substate, arena blocks, fighters, RNG, life, score and the vanilla network globals; region roles; the derived savestate region list |
| [RuntimeProfileRegistry.h](../src/RuntimeProfileRegistry.h) | selection state and function resolution for the running build |
| [qoh99_build_se.h](../src/qoh99_build_se.h) | `verifyCodeBytes`, the byte comparison used before hooking |
| `src/qoh99/` | further local views of the model; see [Content and compatibility](Content-and-Compatibility.md#game-model-headers) |

Rules for `qoh99_game.h`:

- Data and global addresses are model-owned layout evidence and may be used directly.
- Function-valued constants there are evidence values, not approved call or hook targets. Runtime code resolves a function id through the registry after the executable has been selected.
- The model's bare function-address namespace is the December column. Every function constant that remains in `qoh99_game.h` is one whose address is the same in both builds, so the alias cannot give a wrong address in November. A function with a shifted address must not be added as a bare constant: a constant cannot express "which build". Check the symbol's shift class in the native symbol catalog first.
- The logical input read and apply functions and the message pump are shifted and are not constants. Callers use the accessors in `qoh99_functions.h`, which resolve through the selected profile and return null when none is active. The message pump is marked not callable in the catalog: hooking it crashes on either build.
- A few values have no model entry and stay literals: the DirectPlay vtable slots for receive and send (indices, not addresses), the menu confirm and cancel scancodes, and one menu flag.

Facts recorded with the aliases:

- The scene word is 1 in the menu, 2 in a match, 3 in the versus list and character select, 4 in the native replay scene. The match substate is -1 during the intro, 0 during play and 5 at the win screen.
- The frame dispatcher runs once per rendered frame while the scene is a match. It is the rollback boundary.
- The two arena blocks form a double buffer; a selector flips each frame and a pointer names the active block.
- The fighters are static objects in 1v1 and live on the heap only in team modes. A four-entry table points at the active ones.
- Lethal life is not the 0 to 100 gauge value. The native KO check uses current plus reserve minus pending damage, from a 16-byte block per player. The name `kHealthBase` is kept for older probes and aliases the guard gauge; it must not be used for KO.
- The "team size" word is the applied versus formation row: 0 none, 1 two fighters, 2 four fighters. The name is kept because callers spell it that way. See [Direct boot](Direct-Boot.md#terms).

## The runtime profile registry

The registry is a small facade over the generated table. It keeps two questions apart: "is this a known executable" and "may hooks be installed in it". Registering a build's addresses gives it no permission to run until it is qualified deliberately.

### Identity

`findProfileByExactExecutableEvidence` matches the generated SHA-256, the file size and the PE32/i386 machine type. This one boundary is shared by the launcher's classification, the in-process hook gate and the tests.

The COFF timestamp is never an input to selection, admission or compatibility. A timestamp match is still an unknown executable. `findProfileByCoffTimestamp` exists for diagnostics only.

Executable identity is not a claim about simulation content. Admission builds a content manifest for every profile and refuses on mismatch; see [Content and compatibility](Content-and-Compatibility.md#simulation-content-identity).

### Selection

- `selectProfileForExactExecutableEvidence` is the only entry point for evidence derived from an executable. It binds hash, size and machine to one generated identity and then applies the qualification gate.
- `selectProfileForRuntime` activates only a runtime-qualified profile. This keeps an unqualified build from borrowing a qualified build's addresses.
- The selection state is atomic. Init and render callbacks can race in a deferred or bare DLL start, and probe code waits for a final decision without seeing a half-selected table.
- `selectedProfile` returns a profile only when the selection state and the profile row both say it may run, so a diagnostic string cannot claim a build is active while resolution refuses it.

### Resolution

- `resolveSelectedFunction` is the only runtime resolution path. It re-derives permission from the profile row on every call instead of trusting the cached selection flag. The selection slot is ordinary process memory; a stray store, a future code path or a test that pokes the slot must never hand out addresses for a build that was not admitted. The flag says a decision was made; the row says the build may run, and only the row is authoritative.
- `resolveFunctionForProfile` resolves for an explicit profile. It serves detection diagnostics and unit tests and is not an authorisation to call or hook the result.

### Before hooking

Callers compare live code bytes with the selected profile's expected prologue (`verifyCodeBytes`) and refuse the hook on any mismatch. Address selection is never a build-wide arithmetic translation; each function has an explicit address per profile.

### Refusal messages

A refusal has two readers. The player needs one sentence: whether their game is broken and whether they can do anything. The engineer needs the profile key, the digests and the qualification word.

- `unsupportedRuntimeProfileReason` is what the player sees. It has no hex, profile keys or jargon, and it always says whether the installation is at fault. It is keyed to the one thing still true at that point, that the row is not qualified, and names the supported editions. It does not name a specific edition as unsupported, and it is not the generic "wrong edition" text: any edition the registry knows is the right game.
- `unsupportedRuntimeProfileDiagnostic` is what the log gets. It reads the qualification from the row.

## Files

| File | Holds |
| --- | --- |
| [qoh99_game.h](../src/qoh99_game.h) | address aliases, region roles, derived region lists |
| [RuntimeProfileRegistry.h](../src/RuntimeProfileRegistry.h) | identity lookup, selection, resolution, refusal text |
| [qoh99_build_se.h](../src/qoh99_build_se.h) | code byte verification |

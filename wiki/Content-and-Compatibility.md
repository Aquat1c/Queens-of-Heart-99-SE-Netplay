# Content and compatibility

Every fixed address, byte signature and savestate region in the runtime belongs to one exact game executable, and rollback replays inputs against the character data on disk. This page describes how the project identifies a game build, decides whether an installation may be used, and decides whether two peers or a replay and a runtime are compatible.

## Files

| File | Holds |
| --- | --- |
| [BuildIdentity.h](../src/client/BuildIdentity.h), [BuildIdentity.cpp](../src/client/BuildIdentity.cpp) | executable inspection and detection, launch admission, DLL and wrapper checks, package identity, the compatibility identity builder |
| [SimulationContentIdentity.h](../src/content/SimulationContentIdentity.h), [SimulationContentIdentity.cpp](../src/content/SimulationContentIdentity.cpp) | simulation-content manifest and roots |
| [SimulationContentCatalog.generated.hpp](../src/content/SimulationContentCatalog.generated.hpp) | generated catalogue of expected content, do not edit |
| [CompatibilityIdentity.h](../src/compat/CompatibilityIdentity.h) | the fixed compatibility record, state schema ids, mismatch reasons and player wording |
| [qoh99/](../src/qoh99) | netplay-local views of the game model: address aliases, fields, inputs, phases, probes |
| [test_runtime_profiles.cpp](../src/runtime/tests/test_runtime_profiles.cpp), [test_simulation_content_identity.cpp](../src/content/tests/test_simulation_content_identity.cpp), [test_launcher_paths.cpp](../src/client/tests/test_launcher_paths.cpp) | tests for the rules on this page |

## Terms

- Profile: one row of the generated runtime-profile table. It names an exact executable (size and SHA-256) and carries that build's address column.
- Detection: recognising an executable as a known profile. Detection does not authorize anything.
- Admission: the decision that an installation may be injected or may join a session.
- Qualified: a profile whose hook signatures and simulation content have been validated, so it may launch.
- Simulation root: a digest over the content that affects the simulation.
- Canonical digest: the executable digest after the startup normalisation the wrapper performs. Physical digest: what is on disk.

## Game builds

Two editions are registered and both are qualified: November (the 1126 release) and December. Each selects its own address column. Most code addresses differ between them by a constant shift; static data addresses are identical in both builds, and the shift must never be applied to a data address. The two builds have the same file size, so size is never sufficient and the hash decides.

Cross-build sessions cannot form. Same-build sessions connect in either direction. The refusal is over-determined: the profile id, the executable digest and the simulation root all differ.

### Detection

`inspectExecutable` reads and hashes a PE without executing it. Detection then goes in this order:

1. Architecture. A 64-bit executable is a different program. The injected runtime is PE32 and cannot load into it, so the message says that instead of "hash mismatch".
2. Exact identity. Size and SHA-256 must match a registered profile. A same-sized unknown file never inherits a profile. A COFF timestamp match alone never selects a profile.
3. On a mismatch the message shows both supported identities and the found one, using the physical digest so it can be compared with the file the player has.

The three rejections (wrong architecture, unknown file, recognised but not launchable) stay distinct because each needs a different action.

### Attested executable variant

The November release exists as two physical files that differ by 26 bytes: an edited copy has one startup date check replaced by no-ops. The wrapper neutralises that same site at process attach, so a process started from the original file runs the same image as one started from the edited file.

Detection therefore substitutes the canonical digest for the attested variant. This is an explicit two-hash equivalence, not a tolerance: an unknown executable is never canonicalised, and one wrong byte in either file falls through to the ordinary rejection. Doing it at detection means profile lookup, the compatibility identity, the replay contract and content admission all see one identity. The physical digest and the variant's key are kept beside it for diagnostics.

### Unqualified profiles

A registered profile that is not qualified is detected and then refused, with the same sentence the in-process selection produces. Both real rows are qualified today, so no shipped executable reaches this branch. It is the fail-closed path for the next build added to the table and is tested with a synthetic unqualified row. The player sentence contains no engineering; the profile key, digests and qualification state go to the log.

Resolution fails closed on the profile row, not on a selection flag. An unknown profile id cannot be resolved even if the selection state claims it is active.

### Recovery-evaluator qualification

A separate gate verifies that the code behind manual-recovery eligibility is the code at the resolved addresses in the running build, by comparing curated bytes. It covers exactly the three functions behind live manual recovery. It reads nothing before a profile is selected, treats an unreadable page as a refusal, treats a requirement with no curated bytes as a failure, and treats "checked nothing" as not passing. A failed report leaves every recovery mode behaving as off.

## Launch admission

`validateRuntimeInstallationForAdmission` is the strict gate before injection and before a session: it hashes the executable and every required content file afresh. `inspectRuntimeInstallation` is the diagnostic form; it may use a process-local metadata cache, and its result is marked non-admissible. A cached result can never cross an admission boundary, even when its first miss happened to read every byte.

The launcher also checks the package:

- The netplay DLL must carry the ABI marker this caster was built with. A stale or mismatched DLL is rejected before the game process is created.
- The `ddraw.dll` beside the game must exist, be a PE32 DLL, and export the two pacing-ABI bridges the runtime needs. The export reader works on the raw file image and range-checks every RVA, directory bound, name pointer and ordinal against the file size and the containing section's raw data. Forwarded exports count as present.
- The package identity hashes the package-owned artifacts that must match exactly between two live peers. It does not include game or content identity.

These checks run at three points: once per session for the menu (see [Caster](Caster.md)), again in full immediately before process creation, and inside the DLL on the running image.

## Simulation content identity

The manifest is built from an exact, generated catalogue of paths. It is never an extension glob. Paths are normalised to lower-case forward-slash relative form, and paths outside the installation are rejected. The canonical bytes contain no absolute path, enumeration order or timestamp.

What the compared roots cover: the `.chr` files only. The executable is compared separately and exactly. The rule for membership is a demonstrated effect on a simulated frame. Character files carry hitboxes, frame data and per-character rules, so a difference diverges two peers when that character is picked. Other catalogued files (CPU behaviour files, `system.bin`, the two validation images) are still catalogued and byte-verified, but they are outside the compared roots, so a difference there cannot refuse two installations. A divergence that slips past still meets the per-frame state-hash comparison during the match.

Rules:

- Required entries are always read and hashed. A missing required entry makes the installation incomplete; a known executable digest never substitutes for it.
- A manifest without a selected profile never admits a changed character file.
- A file from one edition inside the other's directory is detected as a mixed installation.
- A path with a resource-form suffix that is not in the catalogue is not classified as simulation content and is not hashed into a root. It blocks strict admission until reviewed. This is a tripwire, not a classification-by-extension policy.
- A complete extra-resource scan is required before a manifest can claim no additional resource is present.
- Timestamps are forensic metadata only.
- Mismatch diagnostics name bounded, relative paths, so no local absolute path crosses a UI or network boundary.

### Schema version and legacy roots

The content schema version is 2. It changed when the compared roots narrowed to `.chr`. The version travels beside the digest so that two peers with identical files but different recipes are told the schema differs, not that a file is corrupt.

Recordings made under the preceding recipe store roots over the wider membership. The same pass therefore also computes the legacy roots under the old membership and the old domain strings, so an old recording can be verified against the rule it was made under. Legacy roots are local only: never on the wire, never part of a live session. Only the immediately preceding version is recognised. A failure to compute them is not fatal.

### Replay content root

The replay content root is the curated simulation root, not a hash of every file in the game folder. A whole-directory root changes whenever any file appears, including files with no simulation role, and that invalidates every existing replay. A zero root means the manifest never resolved and is refused. See [Replays](Replays.md).

## Compatibility identity

`CompatibilityIdentity` is a fixed-size, path-free record shared by the launcher, the player wire, replays and spectators. It has no pointers, paths or handles. Its canonical wire size is explicit; file and cross-endian protocols write the fields in documented order, little-endian. The packed object image is used only by same-ABI control and IPC records that assert the size.

It holds the profile id (canonical lower-case ASCII, zero padded), executable digest and size, the content schema version, the simulation and validation roots, entry counts, manifest flags, the state schema id, mod-simulation and timing-profile fields, the wire protocol version it was formed for, and a reserved field that must be zero. The observed COFF timestamp is carried for support only and is excluded from validity, equality and every admission decision.

An identity is an admission assertion. It may cross a session boundary only when the content builder marked it complete and no failure flag is set. Flags this build does not know make the identity invalid, so a newer builder cannot make an older runtime accept a flag it does not understand. Structural validation permits a different schema version so a caller can report an explicit schema mismatch.

### Mismatch reasons

`compatibilityMismatch` compares two identities and returns the first difference. Each reason has two texts:

- the engineering name, for logs and bug reports;
- a player sentence that says which of two things is wrong, the netplay build or the game installation, and what to do.

The groups are: one side could not be established; the netplay build differs (identity schema, protocol version, content schema, state schema, mod simulation, timing profile); the game build differs (profile, executable digest or size); the game content differs (roots, entry counts, flags). The two texts sit in the same switch order so a new reason cannot be added with half its wording.

### State schema

The state-schema id answers one question: do two builds hash the same bytes. It is compared peer to peer and stored in every replay. Peers with different ids are refused at the handshake, because they would desync.

The id must be bumped whenever the hashed state set or the hash function changes. In particular, changing `gameplay_hash` on any region in the manifest is a wire-visible change and needs a bump in the same commit. The generations so far changed, in order: which regions are gameplay-hashed, the addition of the shared auxiliary actor pool slots to the hashed set, the move to the four-lane block digest, and registering aliased pointer-child regions once instead of twice.

Superseded ids are kept by name. A recording whose schema is a recognised older one can still be played, but not byte-verified: its hashes cover a different byte set. The caster tells the runtime so, and the result is reported as behaviour-verified. An unrecognised schema is refused.

## Game model headers

The headers under [qoh99/](../src/qoh99) are netplay-local views of the generated native-symbol model.

- [qoh99_addresses.h](../src/qoh99/qoh99_addresses.h) declares no address. Every name is an alias of a generated constant, and static asserts pin the November values so re-pointing an alias fails the build. One table extent is typed by hand because the modelled size is not available to a constant expression; it must be changed together with the model.
- [qoh99_functions.h](../src/qoh99/qoh99_functions.h) declares no address either. Callable functions resolve a generated function id through the selected qualified profile and return null when none is active.
- [qoh99_registry.h](../src/qoh99/qoh99_registry.h) is a typed table of globals and fields with a confidence tier each: confirmed at run time, from static analysis, strongly likely, or unknown. A resolved address there is evidence, not permission to call or hook it.
- [qoh99_fields.h](../src/qoh99/qoh99_fields.h) holds fighter and input-history object offsets. The canonical fighter object size is fixed; changes seen past it in a memory scan belong to adjacent objects.
- [qoh99_savestate_profile.h](../src/qoh99/qoh99_savestate_profile.h) is a conservative static savestate profile: whole fighter objects, both actor-arena blocks and the selector, the per-fighter input-history objects by pointer, RNG and scalars, with an overlap check.
- [qoh99_inputs.h](../src/qoh99/qoh99_inputs.h) keeps four layers apart: the logical input mask, the packed network word, physical keys, and the facing transform. Directions are bits 16-19 and buttons bits 0-3 of the logical mask. The facing transform swaps left and right; native code tests right first, so left plus right under a flipped facing becomes left, and up plus down stays simultaneous. The pack and unpack helpers cover only the normalised valid domain; managed input rejects the stray bits the native code would copy. `IndexedFrame` packs a transition index in the high 12 bits and a frame in the low 20. `InputsContainer` stores inputs by index and frame: `set` never changes a known input, `assign` overwrites, and a range set records the last frame whose value differed from the prediction, which is the rollback target.
- [qoh99_state_machine.h](../src/qoh99/qoh99_state_machine.h) maps the game's state scalars to a phase with a pure function, and each phase to a policy on two axes: how inputs are synchronised and which input bits pass. Rollback runs only in full gameplay. The character intro takes no input and never rolls back. Sub-states whose semantics are unproven get the safe no-rollback policy; where a discriminator is unverified the detector returns a coarser phase.
- [qoh99_vanilla_net_protocol.h](../src/qoh99/qoh99_vanilla_net_protocol.h) describes the game's own DirectPlay message types. Only the transport is replaced.
- [qoh99_probe.h](../src/qoh99/qoh99_probe.h), [qoh99_probe.cpp](../src/qoh99/qoh99_probe.cpp) are unattended runtime probes driven once per rendered frame on the game thread. Every memory read is validated and guarded. A probe waits for the runtime profile decision without consuming its budget, then for a real match, runs its experiment and writes JSONL evidence and a summary. It records evidence; it does not conclude.

# Savestate and determinism

This page describes the production savestate: the `RollbackManager` class that saves, restores, compares and hashes the game's memory. It is what rollback, the determinism self-test, replays and the cross-peer sync check all stand on.

The `rollback/` directory holds a second, model-driven implementation of the same ideas; see [Rollback and pacing](Rollback-and-Pacing.md#savestates-hashes-and-the-local-rollback-runtime). Region addresses and their classification live in the generated model, not on this page.

## Terms

| Term | Meaning |
| --- | --- |
| Fixed region | A span of the game's static memory, named and given a role. |
| Pointer region (pointer child) | A heap object reached through a pointer stored in an owner slot. Saved by following the pointer. |
| Owner slot | The 4-byte word that holds the pointer to a child. |
| Activation word | An optional word that says whether a nullable child takes part at all. |
| Layout | The resolved set of fixed regions, pointer children, canonical maps and the asset fingerprint. |
| Layout generation | A counter that changes on every successful `init`. A slot saved under another generation cannot be restored. |
| Pool | One contiguous buffer holding `numStates` snapshots of `totalSize()` bytes each. |
| Snapshot | Fixed regions concatenated, then for each pointer child a `uint32 present` flag and `size` bytes. |
| State proof | The 64-bit hash over the gameplay part of the state. Two peers and every replay record compare it. |
| Canonical view | The form a value takes for hashing when the raw bytes are process-local (a heap address, a local config field). |

## Why fixed addresses work

The game executable is a 32-bit image with a fixed image base, no ASLR and no relocation table (see [Game builds and addresses](Game-Builds-and-Addresses.md)). Every static address is the same in every run. The two fighters of a 1v1 match are static objects, so they are fixed regions. Only a few objects live on the heap and need pointer regions.

## The region catalog

The save set is derived, not hand-written. `saveRegions()` in [qoh99_game.h](../src/qoh99_game.h) walks the model's `GameplayRegionCatalog` and takes every region whose relevance is DeterministicGameplay or RenderCosmetic. A production test locks this equivalence.

Each region has a role. All captured roles are saved and restored; the role only decides hashing and comparison.

| Role | From model relevance | Saved and restored | In the gameplay hash |
| --- | --- | --- | --- |
| GameplayRequired | DeterministicGameplay | yes | yes |
| GameplayCandidate | nullable team children | yes | yes |
| RenderCosmetic | RenderCosmetic | yes | no (render profile only) |
| WallClockPacing | WallClockPacing | never | never |
| OSPointerUnsafe | ExternalResource | never | never |
| DebugOnly | Unknown | never | never |

Rules behind the carving:

- Inputs are not saved. They are replayed.
- The render and arena state is restored together with gameplay so a replayed tick starts from a consistent frame: the fighter simulation couples to the arena double buffer.
- The arena double-buffer bookkeeping (mirror, active pointer, head, selector, latch) is a coupled, phase-dependent set that the simulation does not read. It is RenderCosmetic. Restoring only part of it desyncs.
- The two physical match-state blocks are the per-frame render list. They are saved for restore correctness and classified RenderCosmetic.
- The screen-effect sequencer state is process-local visual state: one installation setting can start it independently on each peer, and its only consumer emits render descriptors. It is restorable and never part of cross-peer identity.
- The HUD text buffer is render. The HUD counter block is gameplay because it contains the combo counters that scale damage.
- The native FPS frame counter is WallClockPacing and is not captured. The FPS readout resets it once per wall-clock second; a deep replay window that straddles a second boundary would otherwise report a false desync.
- The two global freeze request counters are a GameplayRequired region of their own, split out of a cosmetic carve.
- "GameplaySync is green" means the cumulative bad-frame count is exactly zero. Nothing else may print it as OK.

`legacyReferenceRegions()` in the same header is the hand-written list the catalog replaced. It is kept as a reference and is not the save set.

### Extra regions

Three calls extend the catalog set. All must be made before `init`.

| Call | Adds |
| --- | --- |
| `addExtraRegion` | a fixed region, used to test whether a candidate span closes a residual |
| `addExtraPtrRegion` | a pointer child read from `fighterBase + ptrOffset`. Production uses it for the per-fighter frame-data buffer at fighter+24, whose duration fields the game rewrites at runtime. Its size is constant per character (`frameCount << 6`). |
| `addExternalOwnerPtrRegion` | mutable gameplay bytes whose owner slot must stay live instead of being restored. The AI script banks are the case: the script heaps are mutable, but the descriptor table that points at them also holds process-local loader metadata and is outside the fixed state. The `scriptBank` argument gives the stable bank identity (0..19) used when hashing. |

`clearExtraPtrRegions` removes the extra pointer children. A character reload changes the frame count and reallocates the buffers, so the frame-data children are cleared and registered again, and `init` is run again. `addExtraPtrRegion` only appends, so registering again without clearing would duplicate entries.

Any change to the registered set discards the pool first. A pool belongs to its resolved owners, canonical maps and fingerprint; an old tagged slot must never be read with a new stride or identity map.

## Pointer regions and heap children

The command and input-history object at fighter+164 holds the direction and button rings. It lives on the heap and can be reassigned during a tick, so it is saved by pointer: at save time the owner slot is read and `size` (0x200) bytes of the pointee are copied. The list comes from the catalog's pointer children.

- `ownerCaptured` is true when the owner slot lies inside a captured fixed region, so a restore puts the pointer back before the child. It is false for preserve-live owners such as the AI bank table.
- `activationPointerAddress` is an optional participation gate. The game assigns static command-history buffers to the nullable P3 and P4 team objects even in 1v1, and their inactive bytes depend on the installation and on input history. Such a child takes part only while its entry in the active-fighter table is non-null. Zero means unconditional (P1, P2, external-owner regions).
- Resolving a child never turns an invalid active child into a legitimate inactive one. The active-fighter table entry is the authority on participation.

### Aliased children

Two owners can point at the same heap. Selecting one specific character copies the whole fighter struct into a helper clone, including the frame-data pointer at +24, so the fighter and the clone name one buffer. Registering both would capture and hash the same bytes twice per save.

The duplicate is recognised when it is pushed (by address and size) and is kept in a separate alias list instead of the region list. Deduplication happens at push time because several arrays are built in parallel with the region list; erasing from the middle afterwards lets them get out of step. An absent child never aliases.

That the two still alias is checked on every save. If they diverge, the folded region no longer covers the alias's bytes, so the save fails and the layout is rebuilt.

## Building the layout: init

`init(numStates)` resolves every region, freezes the layout and allocates the pool.

- Every fixed region must be readable. Readability is checked with `VirtualQuery`: the page must be committed and its protection must be one of the six documented readable values. Anything else, including execute-only and unknown values, is rejected. The log names the exact classification, throttled so an absent optional layout cannot flood it.
- A span is rejected before any pointer arithmetic when it is null, empty, or its one-past address does not fit in `uintptr_t`.
- For each pointer child the presence (0 or 1) and the exact child address are frozen for this layout generation.
- A failed probe is not a new layout. Only a fully usable layout advances the generation. The two peers can reach fighter allocation on different render iterations, and the generation is part of the tags exchanged with confirmed hashes.
- The pool is one contiguous allocation of `numStates * totalSize()` bytes, checked for overflow and capped at 512 MiB. The process is 32-bit and shares its address space with the game, the renderer and every loaded asset; a larger pool is never a legitimate layout. Production uses 31 slots.
- An allocation failure is an address-space event. The log reports the requested size, the process memory status and the largest free contiguous run, which is the number that decides whether the pool can exist. A successful allocation logs state bytes, slot count, pool bytes and base address.

`validateLive` is the boot check run before the self-test: every fixed region readable, each 1v1 fighter's child pointer readable, and the active arena block is one of the two blocks. It fills `why` with the first failing check. A second form of the call can also require that the game is in local mode (network mode off) and that the local scheduler fields are zero in both the active profile and the game's snapshot of it. Network mode would bypass the two-slot input wrapper, and nonzero scheduler fields change the deterministic iteration cadence.

## Saving

`snapshotTo` checks the whole snapshot before it copies a byte: every fixed region, every registered child, every alias. A child registered in the layout is part of the contract; losing it is a layout or lifetime boundary, not an absent optional value, so the save fails. Online rollback never continues from a partial snapshot.

The AI VM stack is saved with its inactive tail zeroed, so two states that differ only in dead stack bytes are the same snapshot.

`saveToSlot` and the tagged forms write into the pool.

### Tagged slots

The online driver saves start-of-frame snapshots with a tag: layout generation, epoch, frame and phase. `loadTaggedFromSlot` restores only when all four match. The generation is what stops a modulo slot from an older character or layout from being restored after a re-registration.

## Restoring: all or nothing

`loadFrom` and `loadFromSlot` restore every captured region (gameplay and render). A restore either completes or changes nothing.

It runs in two phases.

1. Preflight and staging. Every destination and every saved presence marker is checked. For each child, the destination is taken from the snapshot's own owner bytes, not from the live pointer those bytes are about to replace; it is proven writable for the child's size; and the saved activation word must agree with the recorded presence marker. Active children must match the frozen identity exactly. A preserve-live owner uses the address frozen by `init`. A logically inactive nullable team child has an absent marker even though its static owner keeps a non-null pointer; it is neither compared nor restored. The child payload sources are offsets into the snapshot, computed in the same walk order.
2. Commit. Fixed regions are copied first, then the staged children. Nothing is recomputed from live memory, so the commit is a sequence of copies that cannot fail.

Skipping a child that has disappeared would create a state that never existed and is certain to desync, so it is a failure, not a skip. The staging list is reused across calls; the hot path allocates nothing after the first restore of a layout.

Wall-clock, OS-pointer and debug regions are never restored. Restoring the whole data section would overwrite DirectDraw and thread pointers and freeze the game.

`verifyAgainstSlot` compares the live state with a slot after a restore. `compareWith` reports the first differing region, the offset in it and the total differing bytes, for one profile: Gameplay (the rollback pass or fail metric), Render, or All. The AI VM is compared on the same semantic state save and hash use: header, the union of active stack slots, and cursor. Bytes inactive in both states are ignored.

`diffBuffers` compares two external snapshot buffers and reports each differing byte range with its region, offset and live address (zero for child bytes). Two snapshots taken back to back with no tick between them differ only in bytes written by other threads, which is how asynchronous writers are found.

## State hashing

`hashLive` and `hashSlot` produce the state proof over the same bytes the savestate holds: fixed regions, then resolved child bytes. An optional `perRegion` vector receives one hash per region in save order; it is cleared on every call.

### Profiles

Hashing takes the same profile argument as comparison. The Gameplay profile is the sync proof. The Render profile covers cosmetic regions, which may legally differ during a replay. All is for diagnostics.

### The hash primitive

Bulk region bytes are hashed with a selectable primitive. The choice is baked into every recorded replay proof and into the confirmed hashes peers exchange, so the old one stays reachable for playback.

| Algorithm | Id | What |
| --- | --- | --- |
| Fnv1a64 | 1 | byte-at-a-time FNV-1a. Costs about 1.0 to 1.5 ms per full-state pass on this 32-bit target, twice per frame. |
| Block64 | 2 | four independent 32-bit lanes folded in with one FNV step. About 19 times faster, because a 64-bit multiply is synthesised from three 32-bit ones on i386. |

- `kHashAlgorithmCurrent` changes together with the replay contract's current algorithm id and a state-schema bump. The three are one change: the first decides what the proof is, the id records which primitive a file was written with, and the schema stops an older peer from joining and reading every frame as a desync.
- `setHashAlgorithm` is called once per session before any proof is taken: the current algorithm for live play and recording, or the one a replay file recorded.
- Only the bulk bytes vary. The small fixed-size folds are always FNV-1a, so the chaining semantics are the same for both.

The block digest is [StateProofDigest.h](../src/game/StateProofDigest.h), free of game state so its properties can be tested directly. Its rules:

- It is a pure function of the bytes and the length. The length is mixed in, so a run of zeroes and a longer run of zeroes are distinct proofs.
- It may use only unsigned integer arithmetic and `memcpy` for unaligned loads. No floating point, CPU feature detection, intrinsics, or anything derived from an address.
- x86 is little-endian and the only target, so loads need no swap. A big-endian port would have to byte-swap to stay compatible with existing recordings.
- The 64-bit result is widened from the lane state, not zero-extended from 32 bits.
- The golden vectors in [test_state_proof_digest.cpp](../src/game/tests/test_state_proof_digest.cpp) are frozen. A mismatch means the recorded proof format changed, which is allowed only with a new algorithm id, a schema bump and a compatibility entry that keeps existing replays playable.

### Asset fingerprint

`setImmutableAssetFingerprint` salts every gameplay proof with the immutable post-load asset content: all six initial fighter descriptor families and the original Fob files. It is not snapshot bytes. It is fixed for one layout generation.

### Canonicalisation

Save and restore always copy the raw bytes: a snapshot never crosses processes. Only the cross-process hash uses a canonical view. The rule for what may be canonicalised is strict: only structural offsets established by reverse engineering. Discovering exclusions from allocator ranges is forbidden, because two processes can classify different numeric fields as addresses and end up with different hash layouts.

| Bytes | Canonical form in the hash |
| --- | --- |
| Owner slot of a pointer child | a fixed marker that keeps null versus present and drops the address. The child's presence and bytes are hashed separately. |
| Presence marker of a child | the exact 0 or 1. A corrupt non-binary marker keeps its raw value plus an invalid sentinel, so it cannot equal absence. |
| Descriptor family pointer in a fighter or actor | the complete identity tuple of its family: family, count, byte count and post-load content hash. Not a truncated replacement word. |
| Unregistered descriptor pointer | its raw value, so a layout violation cannot equal null or any verified identity. |
| Actor interior pointer | family identity plus element offset. |
| The two local config owner slots | null versus present only. |
| Local config bytes | see the next section. |
| AI VM script base and script lvalues | registered bank and byte offset. |
| Static image pointers | raw. The executable has no ASLR. |

Details that matter:

- Descriptor identity is frozen at `init` for the ten descriptor roots found by the loader audit. Actor clones copy these pointers, so an actor field is represented by its family identity, never by a `malloc` address and never by a generic non-null marker.
- When two maps name one slot, the stronger structural mapping wins. fighter+24 is both a descriptor family pointer and the owner of a frame-data child: the descriptor identity is used for the slot, and the child bytes are still hashed.
- Actor pools are initialised lazily. A scan at match entry cannot find pointer fields in a slot that becomes active later, so the descriptor fields are registered structurally for every possible actor object.
- Registration is keyed on the identity fields, which end at +0x59C, not on whether the whole 0x5FC object fits one region. The last eight bytes of the 30th effect actor cross into a render-only carve.
- All 30 effect actors are covered. Several spawn helpers search only the first 20, but result effects use slots 20 to 29.
- The match auxiliary actor pool (slots 5 to 29) and the four summon actors of one character's special (one template plus one copy per player slot, all ticked every frame) are captured and gameplay-hashed, so their descriptor pointers are canonicalised the same way. Each registration fails closed if the exact catalog region is missing or misconfigured.
- An unused actor slot is marked at +0xAE with 0xFF and keeps the rest of the old object. A spawn copies a complete verified source before activation, so stale descriptor owners in an inactive slot are skipped.
- AI VM: the depth and logical bank are already process-independent. Only the selected bank is eligible for (bank, offset) mapping: one opcode is the only constructor of script-heap lvalues and bank switches happen only between runs of the interpreter. An integer that happens to fall inside another bank's allocation stays raw. The stack has 65,536 slots and depth is an inclusive index. The only legitimate null script base is the zero-initialised state before a bank is chosen; otherwise the bank and base must identify one registered allocation and the next 16-bit fetch must fit. The registered allocation includes the loader's two trailing zero sentinels.

### Local configuration in the hash

The game keeps five installation-local configuration records inside one broad gameplay region. The selected record mixes match rules with peer-local state: render and audio options, an install path, and four players' physical bindings. Save and restore copy the original bytes, which rewinds each peer's own state and never imports the other peer's controls. The hash sees a canonical view:

- Only four fields of the selected record affect the current match: round timer mode, the AI setting, the life setting and rounds to win. They form the match-config proof (`QohMatchConfigProof`) and are made P1-authoritative at the reliable Ready barrier.
- Every byte backed by the config file inside that region is canonicalised: profiles and bindings, both persistence blocks the vanilla game transmits, and the gap between them. The vanilla CONFIG message copies those two blocks host to client, but they are frontend persistence (leaderboard and usage history), not match simulation. They are kept in raw save and restore and left out of cross-peer identity.
- The pointer that selects the local profile record keeps null versus present and drops the address.
- Five local pacing fields (record offsets 64, 84, 88, 92, 96) change whether and how many core simulation iterations run in local mode. Netplay normalises them to zero for the session (`kQohNetNormalizedOffsets`). The BGM backend field (offset 60) is not in that set and stays local. The original values of every field a session overrides (`kQohSessionOverrideOffsets`, twelve fields) are restored around the game's own config save, so neither netplay nor spectator playback rewrites user settings. Every other field stays live and local.
- The extra-function enable bit (hidden developer keys, system pause, and the live gamepad poll gate) is zeroed by the extra-function policy, not through this set; see [Game policies](Game-Policies.md#fcommand-defaults).

The live validation compares the active profile's four match rules with the game's own snapshot of them. Netplay and replay playback force the session's rules into the active profile, so that comparison checks an invariant the runtime deliberately broke. `setMatchRulesOverridden(true)` skips it while an override is in effect. Left on, it fails the first playback of any recording whose settings differ from the viewer's and then appears to fix itself. The check still runs for ordinary offline play, where a disagreement is corruption. Its log message names the four fields, prints both values of each and marks the ones that differ, because it reads like a state-hash divergence and is not one.

## What is and is not captured

Captured and gameplay-hashed: fighters, helper clones, shadows, the spawned-actor clone pool, the effect and auxiliary actor pools, health, score, RNG seeds and selector, match substate and round counters, the combo counters, the finish sequence state, the command-history children, the frame-data children, the AI script heaps.

Captured for restore only: the two arena blocks, the arena bookkeeping, camera zoom, HUD text and display feeders, screen-effect state.

Never captured: inputs, wall-clock and frame-pacing state, DirectDraw and window handles, thread state, debug buffers, anything classified External or Unknown.

Outside the state by design and handled elsewhere: sound files and mixer state (see [Audio](Audio.md) and [Game policies](Game-Policies.md#deterministic-audio)), presentation settings, physical bindings.

## Adding a region

1. Add the row to the model's region catalog source and to the model manifest, bump the manifest's expected region count, and regenerate the model. Several checked-in outputs change.
2. Update the pinned counts. They live in three tests: the generated-model test, the region-catalog test, and the production test that tracks the saved region count.
3. If the region holds actor records (0x5FC bytes each), register every slot for descriptor canonicalisation in [RollbackManager.cpp](../src/RollbackManager.cpp), next to the existing pools. Otherwise peers hash process-local descriptor pointers raw and report a desync. The list of descriptor roots is a different list: it names the roots that interior pointers resolve against.
4. Nothing else is needed for pairing safety. The layout fingerprint peers exchange after load contains the gameplay hash, so peers with different region sets refuse to pair. A replay state-hash mismatch is reported, not fatal.

Prune or reclassify a region only after a green determinism run proves the new form.

## Files

| File | Holds |
| --- | --- |
| [RollbackManager.h](../src/RollbackManager.h) | the class, config constants, canonicalisation primitives, hash algorithm selection |
| [RollbackManager.cpp](../src/RollbackManager.cpp) | layout resolution, save, restore, compare, hash |
| [qoh99_game.h](../src/qoh99_game.h) | region roles, the derived save set, pointer regions |
| [StateProofDigest.h](../src/game/StateProofDigest.h) | the block digest |
| [test_state_proof_digest.cpp](../src/game/tests/test_state_proof_digest.cpp) | digest properties and golden vectors |

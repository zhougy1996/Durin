# UE Object Index and Strong Reference Alignment Plan

Summary: Replace address lookup and native strong-reference tables with object indices and slot counts after migrating their lifetime contracts.

Last reviewed: 2026-12-22

Status: Archived
Completed: 2026-12-22

## Current Status

All four stages are complete. The [object registry](../../../Runtime/ObjectSystem/GarbageCollection.md#object-registry-and-outer-index)
uses `DObject::InternalIndex` and `FObjectSlot::StrongReferenceCount`.
Native owners protect marked allocations and their Outer chains until final
release. [Transaction records](../../../Runtime/ObjectSystem/Transactions.md#coredobject-boundary)
retain objects through collector traversal.

Win64 Debug DurinEditor at `dcadadc76` plus Stage 3 passed the Editor `all`
build, all 62 ordinary targets from Stages 1 and 2, and the bounded normal
shutdown case. See [Stage 3](#stage-3-move-counts-into-slots) for receipts.

## Goal

Follow UE 5.8 object indexing and strong ownership while protecting delayed
access, undo, replacement and shutdown. Keep each migration independently
testable. Follow the [build](../../../Agents/BuildAndRun.md) and
[test](../../../Agents/Testing.md) workflows.

## Implementation Stages

### Stage 0: Migrate stale address callers

- [x] Trace Engine and Sandbox callers of membership, raw validity, root
  operations, key capture and delayed destruction. Require readable storage
  for raw operations. Capture keys before GC, callbacks or queued work.
- [x] Replace post-purge address assertions with exact generation checks.
  Test actor removal, class defaults, materials, undo and stale slot reuse.
  Keep the reverse map until every remaining raw caller has a lifetime proof.

#### Lifetime audit and validation on 2026-12-22

UE 5.8 `UObjectArray.cpp` reads the index from readable storage and
`LevelActor.cpp` checks the actor before handling repeated destruction.
Durin keeps `ObjectToSlot` through Stage 0. The remaining direct membership
queries in Engine and Sandbox have these boundaries.

| Callers | Storage guarantee |
| --- | --- |
| Construction, `SetOuterPrivate`, registration and key capture | The caller holds a live allocation. Construction before registration must still yield a null key. Only the constructor test probes membership directly. |
| Raw validity, root and hierarchy operations | Callers borrow through the current safe point. Engine exit, default material and preview teardown release roots while their owners still hold storage. Package roots are established during creation. |
| GC marking, sweep and delayed destruction | Traced slots and native collectors supply readable references. Sweep ordering runs without callbacks. The purge queues own pending allocations through finish and deletion. A new scan drains prior work first. |
| World and Level membership | Actor callbacks can request GC. The host collects after dispatch. Bulk destruction snapshots keys and resolves registered generations, including marked actors. Iterators and timer owners already use weak handles. |

After migration, 12 production calls to `GDObjectArray.Contains` remain and
one test inspects `this` before publication. Post-purge tests use exact keys.
Undo tests distinguish retained garbage from restored live objects. The
actor cases cover removal during callbacks, new spawns and stale candidates
after collection. Stage 1 must preserve these checks when replacing the map.

Win64 Debug DurinEditor at `b46542f61` plus this change passed all 13 targets
in `Build/.agent-state/logs/20261222-230138-336079-44932-ctest.log`. Coverage included
CoreObjectTests, CoreObjectReplacementTests, CorePropertyValueSnapshotTests,
CoreTransactionContractTests, AssetPackageTests, EditorObjectTests,
EditorOperationTests, LevelMutationTests, MaterialRuntimeTests,
MaterialSceneVulkanTests, WorldTests, SandboxGameplayTests and
EngineGarbageCollectionTests. No shared layout changed.

### Stage 1: Store the slot index on DObject

Depends on Stage 0.

- [x] Replace `ObjectToSlot` with an invalid-by-default index. Verify slot
  ownership, registration, detachment, bucket swaps and failed construction.
  Preserve index and serial on successful overwrite. Advance serial on release.
- [x] Verify reconstruction, GC, replacement, transactions, persistence and
  reload. Build Editor `all` for the base layout change and test affected
  Engine and Sandbox consumers. Update the object registry contract.

#### Index migration and validation on 2026-12-22

Like UE 5.8 `FUObjectArray`, registration checks for an invalid index,
binds both sides and verifies ownership before detachment. Durin uses
the existing unsigned key index width with its maximum value reserved.
The slot serial and weak key representation are unchanged. Engine and
Sandbox source, tests and Editor generated code have no remaining
`ObjectToSlot` references.

Win64 Debug DurinEditor at `be27f7a72` plus this change passed `all` and
the 13 Stage 0 targets together with PackagePersistenceTests,
AssetPackageReloadTests, PackageLinkerContractTests and PackageWriterContractTests.
The batch log is `Build/.agent-state/logs/20261222-231040-258073-36052-ctest.log`.
After strengthening the Outer bucket removal assertion, CoreObjectTests
passed again in `Build/.agent-state/logs/20261222-231152-680821-40828-ctest.log`.
Only that target's fixture changed after the batch. Coverage includes
detachment before destruction, native constructor failure, same-slot
overwrite, swap removal and physical collection. No timing claim was made.

### Stage 2: Make strong owners prevent physical destruction

Depends on Stage 1. Establish retention using existing counts first.

- [x] Prevent normal destruction while pinned. Preserve the required Outer
  chain through hierarchy deletion. Keep weak reads invalid after marking.
  Migrate strong callers that rely on implicit nulling to explicit logical
  validity checks before adopting UE's non-null strong access semantics.
- [x] Unroot before marking. Release preview, import, World and module pins
  before teardown. Prove cycles are broken without relying on destructors
  of pinned objects. Reject pinned overwrite before destruction. Check late
  acquisitions and constructor failure. Keep transaction retention separate.
- [x] Replace the forced-purge expectation with a retained-allocation check
  followed by final release, collection and reuse. Verify copies, moves,
  hierarchy deletion, undo, reload and shutdown. Preserve replacement's
  final pin until marking completes.

UE 5.8 `StrongObjectPtrTemplates.h` distinguishes ownership from object
validity. `GarbageCollection.cpp` includes counted objects in the root set
and `UObjectArray.cpp` checks outstanding references before normal release.
Durin keeps game-thread acquisition and rejects new pins during collection,
on a reserved overwrite target or after logical retirement. Existing owners
can still copy. Explicit module shutdown and import completion break cycles
before reclamation. Replacement holds exactly one owner during invalidation.
Undo keeps its separate collector policy.

Win64 Debug DurinEditor at `fd3339eb5` plus this change covered 62 ordinary
targets. The 60-target batch in
`Build/.agent-state/logs/20261222-232841-351422-31052-ctest.log` passed 58.
Only MaterialCompilerTests and ThumbnailVulkanTests failed. Updated the
material expression test to distinguish ownership from validity. Separate
fix `be078d144` corrected the cube preview display range and cache version.
Both targets and four other thumbnail targets passed in
`Build/.agent-state/logs/20261222-233253-072177-34388-ctest.log`.
The other passing cases retain the same lifetime code and fixtures.
The final build passed `FLaunchStartupCharacterizationTests.BoundedTickExitUsesNormalApplicationShutdown`
in `Build/.agent-state/logs/20261222-233339-855655-18104-ctest.log`.

### Stage 3: Move counts into slots

Depends on Stage 2.

- [x] Integrate counts into the root scan. Remove the separate strong table
  and enumeration. Guard release against underflow and slot reuse. Verify
  exact ownership claims, exclusions and the final retirement pin.
- [x] Repeat affected Stage 1 and 2 coverage, including a bounded normal
  shutdown. Build Editor `all` for shared layout changes, update GC and
  transaction contracts and record results for the final inputs.

Like UE 5.8 `FUObjectItem`, the slot holds the native count alongside the
serial. Durin updates it on the game thread. The GC root scan now reads
counts directly. The separate table and enumeration are gone. Tests cover
copy and move assignment, stale keys after reuse, distinct owner exclusions,
participant claims and the last replacement pin during invalidation. They
also distinguish counted snapshot copies from collector-owned undo records.

Win64 Debug DurinEditor receipts are under `Build/.agent-state/logs/`.

- Editor `all` build in `20261222-233946-356846-35352-cmake.log`
- Engine and Sandbox target batch in `20261222-234903-179630-41084-ctest.log`
- `FLaunchStartupCharacterizationTests.BoundedTickExitUsesNormalApplicationShutdown`
  in `20261222-235031-899082-36104-ctest.log`

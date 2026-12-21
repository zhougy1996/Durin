# Editor Actor Import and Export Plan

Summary: Share one Actor import path across Duplicate and Copy/Paste, retire editor-specific PostLoad scheduling and remove tests for unsupported intermediate states.

Last reviewed: 2026-12-21

Status: Archived
Completed: 2026-12-21

## Current Status

Stages 0–3 complete. Duplicate and Paste share the private importer.
The editor session owns a same-Level clipboard. Runtime PostLoad uses
the operation entries directly with linear scheduling. On Win64 Debug
DurinEditor, 14 full targets passed (1,152 cases) and all 18 viewport
picking contract cases passed. The three unrelated viewport failures
recorded in Stage 2 remain outside the focused gate. See
[Stage 3 results](#stage-3-results) for costs and limitations.

This plan supersedes the editor deferral decision in
[object duplication Stage 3](../../SerializationDrivenObjectDuplication.md#stage-3-remove-duplicate-lifecycle-and-editor-bookkeeping).
It can land before partition selection changes. PIE, streaming, cooked cell
groups, asset duplication and individual component duplication remain on
the runtime path. Their reference and validation rules stay in force.

## Goal

Duplicate exports the selection to a local value and immediately imports
it. Copy retains that same value in the editor session. Paste imports it
into the target Level. Duplicate leaves the clipboard unchanged. All three
commands share the same rules for identity, ownership, transforms and undo.

Remove `FDuplicatePostLoad` entirely. Keep editor preparation out of
CoreDObject. Finish with one production Actor importer, no fallback to the
old selection path and no new public lifecycle or serialization framework.

## UE 5.8 reference

Paths are relative to `D:/Programs/UE_5.8/Engine/Source/`.

| Source | Decision for Durin |
| --- | --- |
| `Editor/UnrealEd/Private/EditorActor.cpp:383–425,573–678,714–751,850–875` | UE routes duplicate through copy and paste using local scratch data. Share commands and importer. Use an in-memory value for Durin's first implementation. |
| `Editor/UnrealEd/Private/EditorExporters.cpp:714–770` | UE saves parent and socket identity and exports detached world space. Capture equivalent values without changing source objects, selection or transaction history. |
| `Editor/UnrealEd/Private/Factories/EditorFactories.cpp:1068–1186,1352–1490` | Create Actors first, map source Actors, apply properties, run editor initialization and resolve parents last. Lines 1368–1371 deliberately isolate each Actor's subobject mappings because import order otherwise changes results. |
| `Runtime/CoreUObject/Private/UObject/UObjectGlobals.cpp:3130–3187` | Runtime duplication finishes actual copies from the serialized list. UE's `bSkipPostLoad` suppresses callbacks. It does not return an editor queue. |

## Contracts to retire

Apply these changes only to **editor Actor commands**. Keep an existing
test when it covers a surviving result. Remove individual expectations
before deleting a whole case that also exercises undo or cleanup.

| Current promise | Remove | Keep |
| --- | --- | --- |
| Every cross-Actor subobject is remapped before any callback | Discovery of arbitrary inners of another selected Actor and callback-time visibility of that copy | Direct Actor cycles and forward references, each Actor's own authored subobjects, shared assets and explicit attachment links |
| Attachment repair must precede PostLoad | The intermediate detached state as an observable callback contract and the post-copy repair walk | Correct final parents, world transforms across Actor boundaries, relative transforms internally, unchanged source hierarchy |
| Every copy completes PostLoad while unregistered | Editor dependence on PostLoad, exact registration counts and ordering observations | Correct ownership, valid caches and construction output, no duplicate live registrations or stale generated components |
| Retirement during a callback must preserve a particular subset of siblings | Guaranteed surviving prefix, callback-specific parent substitution and separate per-root recovery in CoreDObject | No invalid result, leaked candidate, stale link or partial history entry. Report only admitted Actors. One undo reverses the accepted edit. |

Ordinary parent lookup still prefers an imported parent, then a valid
same-Level original when applicable. A missing parent leaves a world-space
root. This lookup is independent of any promise to recover a parent
destroyed by a callback.

## Implementation Stages

### Stage 0: Trace the smallest viable import path

- [x] Trace [viewport](../../../../Engine/Source/Editor/LevelEditor/Private/Viewport/LevelEditorViewportEditing.cpp),
  [Outliner](../../../../Engine/Source/Editor/LevelEditor/Private/Panels/WorldOutlinerPanel.cpp)
  and [script](../../../../Engine/Source/Editor/DurinEd/Private/Actors/ActorScriptBindings.cpp)
  entry points through `PrepareActor`, `DLevel::AddActor`, registration,
  selection and undo. Identify which existing edit guards and name, label
  and GUID helpers can be reused without publishing half-applied state.
- [x] Audit serialization and initialization of one mesh hierarchy with
  instance components, a spline with generated output and a RoadWeaver
  Actor with native data. Trace ownership, authored overrides, asset
  references and derived state back to their actual producers. Record
  what each type needs after import. Include an Actor without a root.
- [x] Prove the smallest in-memory round trip with existing
  [object archives](../../../Runtime/ObjectSystem/Serialization.md) before adding
  storage. Check reflected and native values, constructor defaults,
  missing external references and source deletion followed by GC.
  Property snapshots alone only capture selected values and may retain
  live objects. Reject any design that needs a source tree at paste time.
- [x] Inventory `FDuplicatePostLoad`, `bSkipPostLoad` and group overload
  callers across Engine, Sandbox and RoadWeaver. Classify the tests below
  and record the pre-change outcomes. Resolve handling of unsupported
  cross-owner references and clipboard invalidation on Level or class
  replacement before implementing the importer.

Exit when the plan records the payload choice, required initialization
per owner, deletion list and a failing or passing example for each retained
behavior. Dispose of prototype code. Do not introduce a second graph format
to support a hypothetical external clipboard.

#### Stage 0 results and decisions

**Entry and publication.** Viewport Ctrl+D and Outliner Duplicate replace
selection only on success. Script Duplicate returns the subsystem result.
Keep selection at the command boundary. Reuse `RunActorEdit` for thread,
reentrancy and target checks and `ValidateEditTarget` before publication.
Keep the active Level, PIE, read-only and history guards. Copy must not
open a transaction. Paste and Duplicate share one edit scope.

[PrepareActor](../../../../Engine/Source/Editor/DurinEd/Private/Actors/ActorMutations.cpp)
already resolves names, holds an unpublished transient Actor and cleans up
on rejection. Its current spawn path runs construction **before** configuration.
Extract only allocation and rejection cleanup if needed. Do not call the
whole spawn path and construct again. Reserve labels within the batch.
Use `Level.Modify(false)` once and reuse
[AddActor](../../../../Engine/Source/Runtime/Engine/Private/Engine/Level.cpp)
for the absent state in history, membership and component registration.
Check actual membership after callbacks. Do not bypass this via SpawnActor.

**Probe evidence.** Win64 Debug DurinEditor, temporary cases at `95fe656e5`.
The Actor probes used the existing RoadEditorIntegrationTests Plane and
Sphere fixture. Each exported a road preview, mesh hierarchy, generated
spline and rootless Actor. Both cleared the source table, marked the source
hierarchies for collection and checked that every saved source key failed
to resolve after GC. External assets were deliberately kept loaded.

| Probe | Observation and decision |
| --- | --- |
| Bare `FObjectMemoryWriter` | An Actor reference fails with `UnsupportedCapability`. Reuse the byte archives, enable object references and override `SerializeObjectReference` on each side. |
| `ObjectGraph` and `EditableCopy` | Both replayed values through virtual `Serialize` and consumed every byte. Use `EditableCopy` for symmetric field selection. It also omits transient weak state that `ObjectGraph` may include. No new archive purpose. |
| Mesh and ISM | Matched constructor roots by supplying their existing instances. Restored two ordered instance components. ISM native load rebuilt the ID index for rows 10 and 7, preserved custom data and accepted an edit to 7 while rejecting 8. |
| Ownership and transforms | The child had the right parent and relative location (7, 8, 9) but was absent from the reverse child list. Reconnecting with KeepRelative and calling `ResetOwnedComponents` restored membership and world space. A rootless Actor stayed rootless. |
| Identity and overrides | Replay overwrote the newly allocated GUID with the source GUID and omitted a forced override. Restoring the fresh GUID and replaying `GetOverriddenPropertyEntries` through `RestoreOverriddenPropertyOperation` worked. Use the subsystem's existing Actor access. Resolve folder membership against the destination and assign the final unique label after replay. |
| Spline and RoadWeaver | Authored points survived. `UpdateSpline` invoked the existing listener and rebuilt the 27-unit spline's output once. `ARoadNetActor::OnConstruction` rebound the shared road asset and regenerated the Ready preview. Generated counts matched the originals. `DRoadNet::PostLoad` belongs to asset loading. No Actor PostLoad was invoked. |
| CoreObjectTests native fixture | After both sources were collected, one payload produced two independent replays with reflected values, native scalar, struct, array, unresolved soft path and cyclic hard references. Transient scalar and weak fields stayed at defaults. |

Manual object slots and known destination classes isolated serialization
from discovery. A missing required asset slot failed the probe reader.
No automatic closure, unloaded asset loading, cross-Level paste, public
command, registration or history round trip was proven by these probes.
Existing tests separately cover today's commands. Local probe sources and
logs are under `Build/ActorImport0/` (ObjectGraph, EditableCopy, Native and
restored). CoreObjectTests, RoadEditorIntegrationTests, LevelMutationTests,
WorldTests, SplineTests and EditorHostToolTests passed together with the
native probe and restored road fixture. CoreObjectTests passed again after
probe removal.

**Minimum payload.** Use one ordered list of authored objects with class,
owner slot, name, byte range and override entries when present. Preassign
Actor slots before writing. Enqueue same-owner authored children as reached,
including required native defaults and instance components. Match existing
constructor children under the destination parent by name and exact class.
Preallocate all destinations before reading. Validate references, object
graphs and ledgers before admission. Use the existing owner-specific
rebuilds. A spline notification that already ran construction must not be
followed by a second unconditional pass. Check mesh material trimming and
spline mesh refresh explicitly in Stage 1.

- Encode null, local slots and external asset paths in the private adapter.
  Resolve required loaded assets before publication. Reject a missing
  required target. Preserve unresolved soft values without loading.
- Encode cross-Actor attachments separately using world transforms.
  Resolve selected parents by slot and unselected parents by live identity
  in the same Level. A missing parent leaves the root detached. For other
  direct unselected Actor references require a live same-Level target.
  Reject unsupported hard links to another Actor's inner with both paths.
  UE also declines to guarantee remapping such links. Never silently share
  a mutable foreign child.
- Limit the clipboard to the current editor Level and loaded class
  generations. Use non-owning keys and recheck before paste. Discard on
  stale Level or class identity, replacement, or editor shutdown. Source
  Actor deletion alone must not invalidate the payload. No disk format,
  global cache or retained source hierarchy.

**Deletion order.** The current editor `Unique` set repeats the group's
root uniqueness check before construction. The editor's explicit
`bSkipPostLoad = true` also repeats the effect of supplying `Deferred`.
LevelMutationTests passed with both removed together, including duplicate
input rejection, attachment and undo cases, and again after restoring the
source (see `reduced.log` and `restoredActors.log` in the probe directory).
Remove both redundancies at the next edit. Enforce unique inputs
once via the export slot lookup after cutover. The cross-owner forward
reference guarantee and callback timing assertions in the Stage 2 table
need no replacement guarantees. Move remaining outcome checks before
dropping their fixtures. Keep the existing internal hierarchy, rootless,
spline, transaction and registration result cases.

Keep the deferred lifetime protection and attachment preparation until
the importer replaces them. The workspace audit found only ActorMutations
and a Core test using the deferred output. WorldPartitionCook uses the
atomic sibling overload. The independent skip-only Core test remains.
No Sandbox or RoadWeaver caller needs a deferred API. The first import
switch must remove the queue and its test together.

### Stage 1: Export one selection and import it through existing editor services

- [x] Keep the payload and helpers private to DurinEd. Reuse existing
  reflection, native serialization and name/class matching. Record only
  authored values, identities needed for the batch and per-Actor children,
  and boundary attachment data. Exclude generated output, live registration
  state and transient caches. Never enumerate the entire Outer tree.
- [x] Capture selection-local Actor identities and per-owner child identities.
  Preserve shared asset references using existing resolvable identities.
  Never retain raw source pointers across commands. Treat an unsupported
  reference explicitly according to Stage 0. Never silently alias a mutable
  subobject from a deleted or foreign World.
- [x] Reuse the existing creation and transaction primitives. Allocate target
  Actors before applying references, assign fresh Actor GUIDs and unique
  names and labels, and reuse matching constructor components. Recreate
  instance components in authored order. Validate restored data before
  returning live results. Keep the source read-only throughout export.
- [x] Restore internal component links and relative transforms. Represent
  boundary roots by world transform and parent identity. Resolve Actor
  attachments after the batch is available, preserving world space.
  Reuse the current non-root external detach rule. Check parent-first and
  child-first input, missing parents and an unselected original parent.
- [x] Share necessary initialization with existing owners. Inspect
  [Actor](../../../../Engine/Source/Runtime/Engine/Private/Engine/Actor.cpp),
  [spline](../../../../Engine/Source/Runtime/Engine/Private/Components/SplineComponent.cpp),
  mesh overrides, spline meshes and RoadWeaver schema handling.
  Reuse targeted rebuild functions and the existing editor change path.
  Avoid firing both a full property change and a second construction pass.
  Add an import-specific hook only for an identified responsibility that
  existing functions cannot express.

Exit with a round-trip test using the real importer. Verify reference
cycles, native state, final transforms, derived output, fresh identity and
cleanup after rejection. No T3D parser, exporter registry, generic factory
hierarchy or second object discovery service.

#### Stage 1 results

- Removed the editor selection set and explicit skip flag. The old group
  call still enforces root uniqueness and defers PostLoad until Stage 2.
- [FActorCopy](../../../../Engine/Source/Editor/DurinEd/Private/Actors/ActorCopy.h)
  is defined in DurinEd Private. Only its incomplete nested name appears
  in the subsystem header. Its [implementation](../../../../Engine/Source/Editor/DurinEd/Private/Actors/ActorCopy.cpp)
  uses one EditableCopy byte stream. The selection starts the work list.
  Native components and serialized references extend it within each owner.
  Slots and byte ends support cycles and bounded native reads. Asset paths
  resolve against loaded classes. No source pointers survive export.
- Import matches constructor children by Outer, name and class, restores
  fresh GUIDs and authored overrides, and validates before publication.
  Mesh edit notifications trim overrides and refresh spline mesh sources.
  Spline notifications run under construction suspension. One explicit
  construction pass then uses the existing Actor logic, including
  RoadWeaver asset binding and schema checks. No import hook or PostLoad.
- [Three importer tests](../../../../Engine/Tests/Native/EngineTests/Private/Editor/ComponentMutationTests.cpp)
  cover native cycles after GC, generated spline output, shared mesh,
  forced overrides, fresh identity, registration, undo, both input orders,
  unselected and missing parents, required references, foreign inners and
  failed read cleanup. A detached component at world zero initially landed
  at −5. Refreshing its stale world cache before applying the boundary
  transform fixed the regression.
- Win64 Debug DurinEditor passed LevelMutationTests, SplineTests,
  EditorHostToolTests and RoadEditorIntegrationTests (242 tests). Only
  LevelMutationTests invokes the new importer. RoadWeaver coverage here
  exercises existing owner behavior. Command cutover remains in Stage 2.

### Stage 2: Switch the commands and delete deferred duplication

- [x] Route viewport, Outliner and script Duplicate through local export
  and import. Wire Copy and Paste into the existing selection and command
  handling. Respect focus, read-only and busy transaction checks. Copy
  creates no undo entry. Paste and Duplicate each use one transaction.
  Repeated pastes create independent objects. Empty or rejected operations
  leave no new Actors or undo entry.
- [x] Verify Copy, edit or delete source, GC, then Paste. Verify Copy A,
  Duplicate B, then Paste still imports A. Release clipboard state on
  replacement and editor shutdown. Exercise undo, GC and redo and check
  restored attachment, selection and live registration.
- [x] In the same cutover remove the selection call to `DuplicateObjectGroup`,
  the editor's source-to-copy repair loop, pending callback handling and
  any parent or label bookkeeping subsumed by the importer. Keep
  [component duplication](../../../../Engine/Source/Editor/DurinEd/Private/Components/ComponentMutations.cpp)
  independent.
- [x] Delete `FDuplicatePostLoad`, its public output parameter, `FPending`,
  `ByDepth`, `KeepAlive`, `Run` and the dual dispatch policy from
  [ObjectGroupDuplication.h](../../../../Engine/Source/Runtime/CoreDObject/Public/DObject/ObjectGroupDuplication.h)
  and [Archive.cpp](../../../../Engine/Source/Runtime/CoreDObject/Private/DObject/Archive.cpp).
  Make the shared implementation private when the parameterized overload
  loses its last external caller. Preserve the atomic sibling API and
  ordinary `bSkipPostLoad` semantics. Do not replace the queue with another
  callback, result manager or source traversal.
- [x] Use the existing operation entries for immediate completion. Preserve
  component → Actor → Level order across interleaved discovery, validation
  before callbacks, root retirement checks and failure rollback. Prove
  ordering before removing any remaining depth information. Do not assume
  reverse discovery is sufficient.

- [x] Review [ComponentMutationTests.cpp](../../../../Engine/Tests/Native/EngineTests/Private/Editor/ComponentMutationTests.cpp)
  against the table below. Merge equivalent coverage into the fewest
  outcome-based cases. Remove unused probes and counters only after
  checking their other lifecycle tests.

| Existing test | Action at cutover |
| --- | --- |
| `DuplicatePostLoadObservesRemappedForwardReferenceOnce` | Remove the cross-owner mesh and callback promise. Cover Actor forward references and shared material identity in the round trip. |
| `ParentCopyRetiredDuringPreparationStillAllowsChildDuplication` | Delete the editor recovery scenario. Keep the immediate root retirement and no-further-callback checks in runtime coverage. |
| `DuplicationDoesNotPublishBoundaryAttachmentsDuringDerivedStatePreparation` | Drop callback-time observations. Merge final attachment, registration and undo checks with hierarchy coverage. |
| `DuplicateReturnsPublishedPrefixAndOneUndoRestoresTheLevel` | Remove fixed-prefix expectations. Verify rejection cleanup and one undo for accepted objects. |
| `ChildFirstDuplicationResolvesPublishedParentAfterRegistration` | Keep ordinary parent resolution, transform and undo results. Delete registration-time destruction permutations. |
| `DeferredPostLoadCompletesDeeperCopiesOnceAcrossSiblingRoots` | Delete queue-specific assertions. Preserve the interleaved ordering regression through immediate duplication. |

Exit when the three commands use one importer and a workspace source and
test search finds no `FDuplicatePostLoad` or `GatherDuplicatePostLoad`.
No editor Actor command requests skipped PostLoad or handles an object
duplication queue. Remove the superseded tests in the same change.

#### Stage 2 results

- [ActorCopy](../../../../Engine/Source/Editor/DurinEd/Private/Actors/ActorCopy.cpp)
  owns the three operations. The viewport and Outliner share selection
  handling. Python Duplicate calls the same native method. Copy, edit,
  Duplicate of another selection, repeated Paste, missing references,
  GC, replay, read-only and busy history have command-level coverage.
  The Python policy regression now changes access during construction.
- Removed the selection repair walk and deferred API, including its
  independent per-root recovery and strong references. Workspace searches
  across Engine, Sandbox and RoadWeaver found no remaining queue consumers.
  The atomic group test covers a leaf discovered before a shallower peer.
  Reverse discovery would complete that peer first. Stage 2 scanned entries
  once per depth. Stage 3 removes those repeated scans.
- Win64 Debug DurinEditor passed CoreObjectTests, LevelMutationTests,
  WorldTests, SplineTests, PythonReflectionIntegrationTests,
  EditorHostToolTests and RoadEditorIntegrationTests. ViewportTests passed
  175/178 twice. The focused `FViewportPickingContractTests.*` run passed
  18/18 including Copy, Duplicate, Paste with no selection, text focus and
  Undo/Redo. The two resource-count failures and one projection mismatch
  match the [prior viewport baseline](InstanceDataPipeline.md).

### Stage 3: Verify the remaining boundaries

- [x] Verify runtime duplication separately in
  [ReflectionTypeTests.cpp](../../../../Engine/Tests/Native/CoreDObjectTests/Private/ReflectionTypeTests.cpp)
  and [WorldActorTests.cpp](../../../../Engine/Tests/Native/EngineTests/Private/World/WorldActorTests.cpp).
  Retain PIE and instancing construction counts, internal and external
  references, validation, root retirement and group failure isolation.
- [x] Follow [build](../../../Agents/BuildAndRun.md) and [test](../../../Agents/Testing.md)
  guidance. Cover CoreObjectTests, LevelMutationTests, WorldTests,
  SplineTests, EditorHostToolTests and the affected viewport and scripting
  cases. Run RoadSceneIntegrationTests and RoadEditorIntegrationTests for
  native data and partition PIE. Include affected material and asset
  consumers if runtime completion changes. Check shared API consumers
  across all workspace projects.
- [x] Update [viewport editing](../../../Editor/Architecture/LevelEditing/ViewportEditing.md),
  [serialization](../../../Runtime/ObjectSystem/Serialization.md) and
  [Level behavior](../../../Runtime/World/LevelSystem.md) where the implemented
  contracts change. Record tested revisions, coverage, deleted paths
  and remaining limitations. Apply the [result reuse policy](../../../Agents/Testing.md#choose-execution)
  and complete the plan only after the gates pass.

#### Stage 3 results

Base `1329a33ba`, Win64 Debug DurinEditor. UE 5.8 completes the serialized
list directly in `UObjectGlobals.cpp:3130–3187`. Durin keeps its
[component, Actor and Level order](../../../Runtime/ObjectSystem/Serialization.md#duplication-and-graph-validation).
Walking the existing entries backwards once links peers in discovery order.
One head per depth replaces the repeated full scans. Scheduling takes
O(objects + depths) time. On Win64 the cost is one extra 8-byte link per
entry and an 8-byte head per depth when callbacks run. No separate copy
list, deferred lifetime or source traversal is needed.

Temporary CoreObjectTests probe, 769 objects per graph. One reflected owner
referenced 768 plain objects in equal-length Outer chains. Each row uses
the median of 15 duplications after two warmups per implementation. The
timed section starts after validation and includes scheduling, callbacks
and root checks. The last column times duplication through that point.
Cleanup and GC are outside the timers. Probe code was removed.

| Max Outer depth | Stage 2 µs | Stable sort µs | Final µs | Final duplication ms |
| ---: | ---: | ---: | ---: | ---: |
| 3 | 53.8 | 213.7 | 55.2 | 8.65 |
| 16 | 56.0 | 337.9 | 52.8 | 7.73 |
| 96 | 91.7 | 437.5 | 54.9 | 7.78 |
| 192 | 144.6 | 441.5 | 56.2 | 7.84 |

The depth-192 dispatch fell by 61%. At depth 3 it increased by 1.4 µs.
The shallow case spent under 1% of duplication in dispatch. These synthetic
results establish scaling only. They do not measure PIE startup or the cost
of application callbacks. Stable sorting was slower at every depth.

The importer now shares immutable, pointer-free override snapshots until
replay, checks uniqueness during slot insertion and returns an optional
payload. Copy and Duplicate check history availability in one place.
The round trip clears source overrides before collection to verify snapshot
independence. Constructor matching, bounded reads, class identity, rejection
cleanup and late attachment checks remain necessary.

- CoreObjectTests and WorldTests cover interleaved depths, same-depth order,
  skip-only duplication, group failure, references and PIE versus instancing
  construction. LevelMutationTests includes immediate root retirement.
- SplineTests, EditorHostToolTests, PythonReflectionIntegrationTests,
  RoadSceneIntegrationTests and RoadEditorIntegrationTests passed.
- MaterialGraphEditingTests, MaterialCompilerTests, MaterialFunctionTests,
  MaterialEditingPersistenceTests, EditorAssetWorkflowTests and
  AssetPackageReloadTests passed. The focused ViewportTests run used
  `FViewportPickingContractTests.*`. CoreObjectTests passed again after
  renaming the skip-only fixture. No probe remains in source.
- Engine, Sandbox and RoadWeaver source and test searches found no removed
  queue symbols. The public sibling call remains in WorldPartitionCook.
  RoadWeaver exercises runtime duplication directly. Sandbox has no direct
  consumer. [Level behavior](../../../Runtime/World/LevelSystem.md) already
  distinguishes runtime duplication from editor import.

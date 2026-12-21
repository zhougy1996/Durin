# Serialization-Driven Object Duplication Plan

Summary: Discover duplicates during serialization, remove full Outer-tree collection and let PIE owners define the graph before construction.

Last reviewed: 2026-12-21

Status: Archived
Completed: 2026-12-21

## Current Status

All six stages complete. The [final measurements and validation](#stage-4-and-5-results)
cover partition selection, reference collection, lifecycle and rollback.
The subsequent
[editor Actor import work](EditorActorImportExport.md#stage-3-results)
supersedes the deferred dispatch described in Stage 3. CoreDObject now
completes runtime copies immediately. Actor commands use editor import.
Stage 0 measurements at
`b5684d8a0` remain the comparison baseline.
This independent plan revisits
the full-tree and immediate replay decisions in the completed
[property serialization plan](ReflectedPropertySerializationAndDuplication.md).
See the [duplication contract](../../../Runtime/ObjectSystem/Serialization.md#duplication-and-graph-validation)
for the implemented behavior.

## Goal

Start with explicit roots. Let serialized references discover objects whose
Outer chain reaches a mapped owner. Match constructor-created defaults before
discovering more objects. Write the complete graph once, then read it against
the final mapping. Stop copying unrelated inners and removing unwanted spatial
actors after construction.

Use one implementation for Normal, PIE and Instancing. Keep checked references,
failure cleanup and the existing package format. No legacy traversal switch,
general exclusion callbacks, parallel identity registry, new external actor
package system or persistent dependency cache.

## UE 5.8 comparison and decisions

Paths below are relative to UE 5.8 `Engine/Source/Runtime`. Match behavior
where contracts differ. Reuse Durin's existing storage and lifetime machinery.

| UE reference | Change in Durin |
| --- | --- |
| `CoreUObject/Private/UObject/UObjectGlobals.cpp`, `StaticDuplicateObjectEx` and `GatherDefaultSubobjectsForDuplication` | Register roots and constructor-matched defaults, drain pending writes, read recorded ranges, then finalize actual copies. Existing identity substitutions do not own lifecycle callbacks. |
| `CoreUObject/Private/Serialization/DuplicateDataWriter.cpp`, `GetDuplicatedObject` and `AddDuplicate` | A reference can discover its missing Outers. Register each copy before following its fields. A mapped parent permits discovery without recursively copying every child. |
| `CoreUObject/Private/Serialization/DuplicateDataReader.cpp` and `ArchiveUObject.cpp`, `SerializeWeakObjectPtr` | Resolve references through the final mapping. Ordinary weak serialization can participate in discovery and preserve valid external targets. GC and partition residency still ignore weak edges. A soft path alone does not create an object. |
| `Engine/Private/Actor.cpp`, `AActor::Serialize` and `Level.cpp`, `ULevel::Serialize` | PIE explicitly visits non-transient owned components and selects level actors. UE filters partitioned external actors. Durin uses its existing spatial descriptors to make the equivalent choice. |
| `Engine/Private/WorldPartition/`, `OnPreBeginPIE`, `PopulateRuntimeCell`, `UWorldPartitionRuntimeCell::PostDuplicate` and `IssueLoadRequests` | Decide residency before World duplication. Keep unsaved actor groups together and isolate cell templates from active actors. Retain separate runtime instances for unload and reload. |

## Stage 0 findings

### What depends on full Outer traversal

Audited the three workspace projects at `b5684d8a0`. The production calls
to the three duplication entry points are in Engine. Sandbox has no direct
caller. RoadWeaver supplies fragments and exercises cooked World duplication
and PIE through Engine. Counts below are measured on the existing algorithm.
The probe recorded internal hard and weak edges during the normal write,
started at each explicit root and added the Outer chain of each reachable
target to a fixed point. This models current serialized reachability. It
does not simulate new ownership rules or follow references from unreachable
sources. Constructor matches are counted separately.

| Probe | Current copies / PostLoad calls | Hard reach | Including weak | Decision |
| --- | ---: | ---: | ---: | --- |
| Original scalar, nested and mixed benchmarks | 49 / 49 | 1 | 1 | Drop the 48 children that only belong to the root through Outer. References from those children back to the root do not make them reachable. |
| Same shapes with explicit root array | 49 / 49 | 49 | 49 | Use this for equal-work timing. Keep the original as a removal test. |
| Reflected and native sibling cycle | 5 / 5 | 3 | 5 | Preserve the weak-only leaf and its otherwise missing Outer. Register both roots up front. |
| Static mesh Actor with an extra owned component and plain inner | 4 / 4 | 2 | 2 | Keep Actor, matched root component and unreferenced non-transient owned component. Drop the plain inner. A separate transient component was already absent. |
| Mounted PIE, main plus two placements | 206 / 206 | 206 | 206 | 134 + 36 + 36 objects, 98 constructor matches. Placements require distinct state. |
| Partition PIE, main plus eight cell groups | 197 / 197 | 197 | 197 | 133 + 8 × 8 objects, 96 constructor matches. Exclude 32 spatial actors and their 32 components from the main copy in Stage 4. |

**Safe simplifications before changing discovery.** The forward
`EditorToPlayObjects` map is read only during startup. Make it local, remove
the member and its clears, and retain the reverse key pairs used by Keep
Simulation Changes. The single-use graph outputs in partition population and
actor editing are results, not input seeds. No audited caller requires a new
public seed API. Do not add one to carry sibling roots or prior output entries.

**Change together with the new writer.** Retire the promise that every
non-transient inner gets constructed, remapped, validated and notified. Delete
the full tree walk, per-object archive pairs and contiguous-root indexing
together. Replace the external-weak-null expectations in
`DuplicateArchiveRemapsInternalReferencesAndSharesExternal` with valid
external identity for ordinary duplication. Resolve weak fields through
the same mapping as object references, including nested arrays and maps.
Expired targets remain null. Keep unresolved soft paths without loading.
Remap a resolved soft target only when it has a representable mapped path.
Do not make a soft path a discovery edge.

**Do not delete on the strength of the traversal change.** Keep graph
validation, rollback, object retirement checks, default matching and actual
owner reconstruction. The following cases determine the migration order.

| Owner | Contract and disposition |
| --- | --- |
| [Default graph](../../../../Engine/Source/Runtime/CoreDObject/Private/DObject/DefaultObjectGraph.cpp) and [Actor defaults](../../../../Engine/Source/Runtime/Engine/Public/Engine/Actor.h) | CDO children carry default identity. Ordinary `CreateDefaultComponent` uses the instance construction purpose. Match under the mapped parent by template name and exact class. Reuse these identity rules without building a full default graph per copy. Only remove the claim set after proving unique pairing, including nested defaults. |
| [Actor](../../../../Engine/Source/Runtime/Engine/Private/Engine/Actor.cpp) and [construction](../../../../Engine/Source/Runtime/Engine/Private/Engine/ActorConstruction.cpp) | Root and instance fields are serialized. Owned membership is transient and generated records are native. Follow UE Actor.cpp 966 by visiting non-transient owned components for PIE. Keep owner restoration, instance order, generated keys and reconstruction for generated or opted-in actors. `ResetOwnedComponents` examines existing destination children and remains necessary. Preserve component → Actor → Level completion for attachments. |
| [Actor edits](../../../../Engine/Source/Editor/DurinEd/Private/Actors/ActorMutations.cpp) and [component edits](../../../../Engine/Source/Editor/DurinEd/Private/Components/ComponentMutations.cpp) | Defer Actor callbacks until selected forward references and attachment transforms are resolved. Replace the second Outer walk with recorded completion order. Component copies complete before registration. Keep independent editor outcomes. A parent retiring in PostLoad fails an immediate copy but a prepared child may still succeed and undo. Do not impose atomic sibling failure on this editor command. |
| [Materials](../../../../Engine/Source/Runtime/Engine/Public/Materials/MaterialInterface.h) and [expression ownership](../../../../Engine/Source/Runtime/Engine/Private/Materials/MaterialExpressionOwnership.cpp) | Editing copies depend on EditorOnlyData → ExpressionCollection → Expressions and native serialization. Preserve editor-only fields in editing mode. Drop nonmember scratch children. Keep undo ownership repair and graph clipboard link restoration until their separate semantics are covered. Asset Tools explicitly copies package siblings. A sibling is never implied by an asset root. |
| [Travel](../../../../Engine/Source/Runtime/Engine/Private/Engine/MapChangeHandler.cpp), Save As and [streaming](../../../../Engine/Source/Runtime/Engine/Private/Engine/LevelStreaming.cpp) | PersistentLevel, StreamingLevels and actor membership provide the edges. Preserve normal editing data, independent instance transforms, the unsaved child camera and separate runtime instances. No seed or blanket editor-only filter. |
| [Cell groups](../../../../Engine/Source/Runtime/Engine/Private/WorldPartition/WorldPartitionCook.cpp) and road fragments (retired after this plan) | Whole actors in one group share an identity map. A component edge joins its owner. Keep connected providers whole and generate unconnected fragments from live edits. Preserve cooked reload and RoadPartitionPIE unsaved edit and return-trip cases. |

**Boundary decisions.** An object flag and a field flag have different
effects. Skip transient owned components in the explicit PIE list. Do not
equate object `Transient` with UE `RF_DuplicateTransient` or indiscriminately
skip explicitly referenced objects. Keep ordinary transient values at their
constructed defaults. Audit the existing transient-weak field exception
against attachment and editor isolation tests before narrowing it. Native
serializers must participate in the same reference rules as reflected fields.

Before enabling ordinary external weak preservation in PIE, classify targets
by destination ownership. Share external assets. Remap internal targets,
including component Outers. Leave weak edges to excluded editor spatial
objects unbound without forcing residency. Group persistent hard spatial
edges before copying and reject incompatible persistent/spatial edges in
either direction with both object paths. Fail unexpected hard escapes to
mutable editor objects rather than rediscovering them or sharing them.
Stage 4 must suppress both `Actors` and `ActorDescs` paths. If these owner
rules are required for Stage 2 correctness, land them in the same change.

Keep checked native and reflected payload boundaries, ledger replay and
validation before callbacks. Successful `StaticDuplicateObjectEx` merges
results into its caller map. Failure leaves that map alone. Clearing wrappers
keep their documented output behavior. Distinguish atomic cell groups from
editor selection. Check root liveness between callbacks even after removing
the current reverse contiguous traversal.

### Baseline evidence

Win64 Debug DurinEditor, one warmup and ten measured iterations per row.
The end-to-end reference reuses `9c70fe681` samples. Only the plan changed
by `b5684d8a0`. These runs include the PIE fixture but no internal duplication
probes. Values are median [min–max] ms. Each cycle includes successful start,
stop and a separate failed start with rollback before GC.

| Map | Start | Stop | Failed start | GC |
| --- | ---: | ---: | ---: | ---: |
| CPU child | 20.46 [18.89–23.40] | 1.48 [1.28–1.82] | 21.28 [19.80–25.27] | 4.59 [3.52–6.57] |
| CPU partition | 28.34 [24.90–39.05] | 1.15 [0.71–1.72] | 30.68 [26.29–34.27] | 5.15 [4.19–6.80] |
| Vulkan child | 20.36 [18.02–21.75] | 1.70 [1.47–2.01] | 21.91 [19.25–25.46] | 4.31 [3.99–4.97] |
| Vulkan partition | 24.24 [22.89–32.38] | 0.77 [0.65–1.05] | 25.23 [23.31–26.70] | 4.29 [3.80–4.82] |

Fresh probe runs at `b5684d8a0` summed phases over all duplicate calls
within each successful start before taking medians (ms). Timings include
edge tracking. Separate Debug CRT hooks counted normal allocation and
reallocation requests on the copying thread. Traffic is cumulative.

| Map | Gather | Construct | Write | Read | Ledger | Validate | PostLoad | Publish |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| CPU child | 0.26 | 1.30 | 6.06 | 5.21 | 0.12 | 0.16 | 0.69 | 0.04 |
| CPU partition | 0.31 | 1.37 | 6.19 | 5.33 | 0.13 | 0.09 | 0.71 | 0.07 |
| Vulkan child | 0.32 | 1.49 | 6.26 | 5.41 | 0.13 | 0.19 | 0.78 | 0.04 |
| Vulkan partition | 0.30 | 1.40 | 6.22 | 5.20 | 0.13 | 0.09 | 0.71 | 0.07 |

| Vulkan | Requests | Requested bytes | Total payload | Largest operation payload | Peak reused buffer |
| --- | ---: | ---: | ---: | ---: | ---: |
| Child | 28,269 | 1,403,497 | 21,910 B | 14,338 B | 757 B |
| Partition | 27,344 | 1,357,647 | 22,020 B | 15,396 B | 1,702 B |

Peak is the largest capacity of the byte buffer reused across objects,
excluding lookup and object storage.
Both PIE cases used zero external slots. Compare a batch buffer against the
largest single operation, not the sum of sequential calls. The earlier
partition probe measured the hard-reference walk at 24.8% of startup
(`Build/PIELog/PIEStartupBreakdown.csv`). Changing discovery alone cannot
remove that cost. All four fresh runs returned Scene, PIE World, object,
live RHI bytes and pending retirement counts to baseline after GC. Median
consecutive pre-start heap delta was zero in each.

Equal-work controls use a root with an explicit array of 48 children.
Times sum measured duplication phases, excluding probe output (ms).
Mixed cases write 16 external references per child with varying diversity.

| Shape | Normal | PIE | Instancing | Payload / peak bytes |
| --- | ---: | ---: | ---: | ---: |
| Scalar | 2.49 [2.21–3.67] | 2.45 [2.24–3.14] | 2.31 [2.24–3.40] | 5,180 / 711 |
| Nested | 3.49 [2.92–6.98] | 2.98 [2.77–3.46] | 2.81 [2.76–2.96] | 4,268 / 711 |
| Mixed 1 | 7.21 [6.60–9.44] | 7.15 [6.75–8.67] | 7.04 [6.54–9.73] | 16,124 / 711 |
| Mixed 48 | 6.90 [6.51–8.72] | 7.32 [6.75–12.21] | 8.20 [6.90–10.82] | 16,124 / 711 |
| Mixed 768 | 6.84 [6.63–8.68] | 6.90 [6.48–8.53] | 7.41 [6.97–8.12] | 16,124 / 711 |

Local samples and probe sources are in `Build/Discovery0/`. Use `summary.py`,
`tcore2.stats` (shapes 5–9 for equal work), `acore.stats`, `tgroup.stats`,
`actor.stats`, `tcpu*`, `tgpu*`, `agpu*` and `Build/PIELog/removePost*.csv`.
Each stats row records object count, mode, hard reach, reach including weak,
constructor matches, callbacks, requests, requested bytes, payload bytes,
peak buffer bytes, peak external slots, the eight phase durations in table
order (ns) and internal edge count. Exclude the incomplete `tcore` attempt.
Its temporary nested fixture lacked
transactional struct operations. The successful rerun restored the prior
benchmark's typed operations. With probes removed, CoreObjectTests,
EditorHostToolTests and LevelMutationTests passed together (3/3).
RoadWeaver and Cook were source-audited only. Their integration gates remain.

## Implementation Stages

### Stage 0: Establish the graph contract and baseline

- [x] Audit Engine, Sandbox and RoadWeaver callers and tests for all duplication
  entry points, native serializers, constructor-created inners, transient fields,
  grouped roots, weak and soft references, delayed callbacks and output maps.
  Record which unreferenced inners can disappear and which owners must explicitly
  serialize them. Include materials, editor actor operations, travel, streamed
  levels, partition Cook and RoadWeaver fragments.
- [x] Use [reflection tests](../../../../Engine/Tests/Native/CoreDObjectTests/Private/ReflectionTypeTests.cpp)
  to distinguish a truly unreachable inner from the weak-only nested leaf in
  the sibling cycle test. Record changes to external weak nulling, transient
  object versus property handling, PIE attachment and editor isolation.
  Resolve how a reference to a spatial target outside the current graph is
  handled before changing discovery. Reject invalid hard edges with context.
  Never silently share a mutable editor actor with a running World.
- [x] Identify the existing default identity source for CDOs and ordinary
  instances. Trace native and generated components through construction,
  validation and PostLoad. Record actual ordering dependencies, including
  callbacks that retire a root. Decide which callers need prebound mappings
  and which only need completed results.
- [x] Reproduce the comparison below on the current revision. Record graph
  membership, callback counts, timing, allocations and peak scratch space.
  Close this stage with a keep, migrate or delete decision for each dependency.

### Stage 1: Make required subobjects explicit

- [x] Using Stage 0 identities, match nested constructor defaults under their
  mapped parent by name and compatible class. Reuse construction metadata.
  A constructor-created instance need not carry the CDO template flag.
  Register each pair once and fail ambiguous matches before publication.
  Remove the generic constructed-inner claim set once uniqueness is proven.
- [x] In [Actor serialization](../../../../Engine/Source/Runtime/Engine/Private/Engine/Actor.cpp),
  visit non-transient owned components during PIE even when no reflected
  field names them. Keep the live ownership list transient. Cover unreferenced
  native components, generated components, attachments and reconstruction.
  Verify identity, state and a single initialization per component.
- [x] Migrate other proven implicit owners at their serialization boundary.
  Land these prerequisites before removing traversal, or together with Stage 2
  when only the new discovery policy makes the difference observable.
- [x] In [EditorEngine](../../../../Engine/Source/Editor/DurinEd/Private/Editor/EditorEngine.cpp)
  limit the forward mapping to startup and remove repeated clears. Keep the
  keys required by Keep Simulation Changes. Verify stop, failed start and GC.

Construction, rename and reparenting enforce unique live names under each
Outer. The source lookup visits each child once. Both default comparison and
duplication now look up the name under the mapped parent and check exact
class. This follows UE 5.8 `GatherDefaultSubobjectsForDuplication` without
building another graph or requiring a template flag on live instances.
Stage 2 enqueues these matches when constructing their parent.

Actor was the only proven implicit owner needing a new edge. A writer test
checks an unreferenced native component and excludes transient construction
output independently of the full traversal. Level duplication checks state,
ownership, attachment and reconstruction. Two parents with identically named
children retain their own instances without reconstruction. A class mismatch
fails before publication. CoreObjectTests, WorldTests, LevelMutationTests
and EditorHostToolTests passed on Win64 Debug.

### Stage 2: Replace Outer traversal with writer-driven discovery

- [x] In [DuplicateObjectGroup](../../../../Engine/Source/Runtime/CoreDObject/Private/DObject/Archive.cpp)
  validate and register all explicit roots before the first write, including
  siblings with cycles. Reuse one source lookup and stable entry IDs. Resolve
  missing ancestors up to a mapped owner. Share unrelated external objects.
  Queue each new source exactly once. Do not keep references into a growing
  entry vector across construction or serialization.
- [x] Use one Writer, one byte buffer and one Reader per operation. Record
  payload offsets and enforce each read boundary. Resolve internal and external
  identities with checked tokens. Remove per-object archive construction,
  immediate replay and repeated external tables. Preserve native serialization
  and avoid a second reference-discovery pass.
- [x] Migrate weak references in the same switch. Test a weak-only internal
  leaf, external live and expired targets, nested containers, forward references
  and soft paths. Remove blanket external weak nulling. Verify the PIE owner
  rules from Stage 0 before allowing previously cleared references to survive.
- [x] Delete `GatherInnerTree`, the full preconstruction loop and assumptions
  about contiguous root subtrees. Track root ownership through discovery.
  Copy override state and validate after all reads. On failure retire only
  operation-owned roots and publish no partial mapping. Test malformed payloads,
  construction failures, cycles and an unreferenced non-default inner that
  incurs zero construction, serialization or callbacks.

**Implementation.** UE 5.8 writes a source pointer and seeks to each recorded
start during replay. Durin writes a process-local object key and resolves it
against the final source map. One end offset per entry bounds the existing
memory reader. A truncated native reference fails before consuming bytes
from the next object. No external table, per-object archive or second
discovery pass remains. Constructor matching only enumerates children of
the newly constructed destination.

The selected-actor forward-reference test exposed a Stage 3 dependency.
A resource owned by a later actor may be referenced only by the first.
The editor now submits the selection together and drops property repair.
A failed graph aborts preparation. Deferred PostLoad still handles
retirement per actor, so a child can survive a retired parent and undo.
Stage 3 can remove the remaining source walk.

**Stage 2 measurements.** Win64 Debug, Stage 1 parent `b41078bc4` with
Stage 2 applied, same fixtures and sampling as Stage 0. Medians [min–max]
in ms. These end-to-end runs exclude internal probes.

| Map | Stage 0 start | Start | Stop | Failed start | GC |
| --- | ---: | ---: | ---: | ---: | ---: |
| CPU child | 20.46 | 13.89 [13.39–14.22] | 1.31 [1.25–1.52] | 14.68 [14.44–15.52] | 3.38 [3.25–3.70] |
| CPU partition | 28.34 | 20.03 [19.41–21.13] | 0.71 [0.66–0.80] | 20.63 [20.15–21.15] | 3.73 [3.59–4.39] |
| Vulkan child | 20.36 | 14.71 [14.17–15.50] | 1.42 [1.33–1.67] | 16.07 [15.63–16.52] | 3.48 [3.34–5.05] |
| Vulkan partition | 24.24 | 20.16 [19.68–21.70] | 0.66 [0.58–0.93] | 20.83 [20.08–22.48] | 3.74 [3.63–4.05] |

World, Scene, object, live RHI bytes and pending counts returned to baseline
after GC. Median consecutive pre-start heap change was zero in all four runs.
Copies and callbacks stayed at 134 + 2 × 36 and 133 + 8 × 8. The later PIE package guard corrects access to generated RoadWeaver
cell assets. These fixtures did not exercise that branch. The startup
comparison spans separate runs. It includes Stage 1 and host variability.
Stage 4 still needs to exclude spatial actors and measure the separate
partition hard-reference walk.

Independent phase probes sum each successful start before taking medians.
The writer now includes discovery and construction of newly reached objects.
Root setup includes construction and default matching. Stage 0 also tracked
edges for its reachability audit.

| Map | Root setup | Write | Read | Ledger | Validate | PostLoad | Publish |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| CPU child | 0.14 | 6.73 | 4.42 | 0.13 | 0.15 | 0.71 | 0.04 |
| CPU partition | 0.76 | 6.43 | 4.34 | 0.14 | 0.09 | 0.70 | 0.08 |
| Vulkan child | 0.20 | 7.18 | 4.69 | 0.14 | 0.18 | 0.79 | 0.05 |
| Vulkan partition | 0.74 | 6.57 | 4.63 | 0.13 | 0.09 | 0.70 | 0.07 |

Vulkan allocation requests fell from 28,269 to 17,650 for child and
27,344 to 17,467 for partition. Requested bytes fell from 1,403,497 to
1,144,225 and 1,357,647 to 1,106,810 respectively. The shared buffer
increases peak capacity from 757 / 1,702 to 19,381 bytes. Largest operation
payloads were 16,097 / 17,117 bytes. Total payloads were 24,583 / 24,637.

The five Outer-only shapes dropped from 49 copies and callbacks to one.
With explicit references all shapes kept 49. Equal-work phase totals follow
the Stage 0 table order.

| Shape | Normal | PIE | Instancing |
| --- | ---: | ---: | ---: |
| Scalar | 1.85 [1.82–1.94] | 1.84 [1.79–1.89] | 1.89 [1.81–2.21] |
| Nested | 2.19 [2.15–2.93] | 2.17 [2.12–2.95] | 2.23 [2.13–2.46] |
| Mixed 1 | 6.68 [6.51–7.51] | 6.66 [6.54–7.59] | 6.86 [6.60–7.45] |
| Mixed 48 | 6.66 [6.53–7.37] | 6.70 [6.52–7.31] | 6.74 [6.57–7.02] |
| Mixed 768 | 6.67 [6.53–7.27] | 6.80 [6.60–7.57] | 6.68 [6.55–7.22] |

Local files in `Build/Discovery0` use `key2*` for end-to-end runs,
`tkey*.stats` for phases and `akeygpu*.stats` for allocation traffic.
Rows contain copies, callbacks, requests, requested bytes, payload, capacity
and seven durations in table order (ns). Exclude the incomplete
`akeycore.stats` allocation probe. Temporary instrumentation was removed.

Win64 Debug passed CoreObjectTests, WorldTests, LevelMutationTests,
EditorHostToolTests, EditorOperationTests, MaterialGraphEditingTests,
MaterialEditingPersistenceTests, RoadSceneIntegrationTests and
RoadEditorIntegrationTests together. The road return-trip test exposed
generated meshes owned by the same PIE package outside the cell graph.
Those meshes remain shared. Weak references to a foreign World clear and
hard references fail. Cook remains a later integration gate.

### Stage 3: Remove duplicate lifecycle and editor bookkeeping

- [x] Finalize only actual copies after replay. Use the recorded dependencies
  for required component, Actor and Level ordering. Reverse discovery alone
  cannot establish every dependency. Keep validation for deferred PostLoad,
  stop callbacks on retirement and exclude prebound objects from callbacks
  and created-object output. Add a separate PostDuplicate hook only for a
  demonstrated responsibility that cannot use existing lifecycle code.
- [x] Share the same operation for sibling groups and single roots. Keep all
  group members as work items. A seed only substitutes an identity. Preserve
  independent destination names, reference cycles and atomic failure.
- [x] In [ActorMutations](../../../../Engine/Source/Editor/DurinEd/Private/Actors/ActorMutations.cpp)
  remove `GatherDuplicatePostLoad` and the second source-tree walk. Use the
  operation's ordered results for deferred callbacks. Remove property repair
  only where group remapping covers it. Verify external attachment transforms,
  registration, undo and failure rollback.

**Stage 3 results.** UE 5.8 `StaticDuplicateObjectEx` routes callbacks
from its serialized object list. Durin records depth with each entry and
groups validated copies by depth. This preserves component, Actor and
Level dependencies across branches without sorting or revisiting children.
UE uses `bSkipPostLoad` to suppress callbacks. Durin's `FDuplicatePostLoad`
output additionally pins deferred copies through editor preparation. It
runs once and skips retired roots independently. Immediate group failure
still rolls back the operation. No seed API or PostDuplicate hook was needed.

Removed `GatherDuplicatePostLoad` and the editor callback loop. Normal and
instancing copies now share PIE's rule that the Level leaves construction
to the Actor. Spline notifications defer to the same Actor PostLoad.
Authored package construction behavior is unchanged.

Win64 Debug passed the nine Stage 2 test targets and SplineTests together
(10/10). New checks cover interleaved depths, one-shot deferred callbacks,
retirement with another component pending, and construction counts and
attachments in Normal and Instancing. Stage 2 timings remain historical.

### Stage 4: Select persistent and spatial actors before PIE duplication

- [x] Move the existing [partition analysis](../../../../Engine/Source/Runtime/Engine/Private/WorldPartition/WorldPartitionCook.cpp)
  before World duplication. Compute groups once from the live editor state.
  Keep the result local to startup. Leave editor membership, dirty state,
  registration and selection intact on success, cancellation and failure.
- [x] Provide only persistent actors through [Level serialization](../../../../Engine/Source/Runtime/Engine/Private/Engine/Level.cpp).
  Prevent [ActorDescs](../../../../Engine/Source/Runtime/Engine/Public/WorldPartition/WorldPartition.h)
  and indirect component or attachment references from rediscovering excluded
  actors. Exercise both directions of cross-boundary references. Keep the
  existing [residency rules](../../../Runtime/World/LevelSystem.md#world-partition-actor-references).
- [x] Build each cell template from its group or fragment provider once.
  Preserve unsaved edits, component links inside a group, repeated streaming
  instances and independent reload. Keep generated fragments out of editor
  counterpart mappings. Verify the main copy contains zero spatial actor copies.
- [x] Delete the spatial copy set, descriptor clearing, actor erasure, mapping
  ancestry sweep and garbage marking of redundant copies in `PreparePlayWorld`.
  Compare plain, mounted and partitioned Worlds. Keep streaming teardown and
  failure cleanup for genuine runtime objects.

### Stage 5: Narrow reference collection and verify the result

- [x] Measure the remaining `BuildIndex` hard-reference walk separately.
  UE consumes actor descriptor references in `WorldPartitionStreamingGeneration.cpp`.
  Reuse existing field information to skip proven reference-free values if
  beneficial. Preserve custom serializers, nested types, editor-only filtering
  and Cook reachability. GC reachability alone cannot replace this walk.
  Keep the shared implementation if a replacement needs another graph or cache.
- [x] Run affected suites following the [build](../../../Agents/BuildAndRun.md) and
  [testing](../../../Agents/Testing.md) workflows. Cover changed API consumers across
  workspace projects, object duplication, material editing, actor operations,
  PIE startup and rollback, travel, partition streaming, Cook and fragment
  providers. Reuse passing results for unchanged relevant inputs.
- [x] Compare final results with Stage 0, investigate repeatable regressions
  and record peak memory costs of buffering the complete graph. Remove temporary
  instrumentation. Update the serialization, level and [PIE](../../../Editor/Architecture/LevelEditing/PlayInEditorArchitecture.md)
  contracts, record tested revisions and close only with evidence for each gate.

### Stage 4 and 5 results

The PIE owner runs the shared Cook grouping pass once before copying.
Detached values for `Actors` and `ActorDescs` preserve Level serialization
and editor state. The writer also checks the Outer chain, so a native
reference to a component cannot reintroduce a streamed actor. The main copy
contains zero spatial actors. The eight cell templates have separate identity
maps. No post-copy removal or counterpart sweep remains.

**Measurement decision.** The reference walk alone took 7.14 [6.81–8.73] ms
before filtering and 4.33 [4.22–4.75] ms after filtering on the test renderer
(`before.stats` and `after.stats`, last 22 walks, successful starts after
warmup). The first invocation also reported a separate test setup failure
because a primary camera was used as a spatial actor. The benchmark completed
all cycles. The corrected test uses an ordinary attached actor. Only fields
known to have no hard edges are skipped. The remaining traversal needs live
custom serialization and current edits. Reusing the existing descriptors
would require tracking changes to referenced components and native state.
Keep the shared traversal without a second dependency graph or cache.

**Win64 Debug DurinEditor.** Production sources at `0d2cb5aa1` compared
with that revision plus this change (source identities below). Same local
test renderer and headless Vulkan (GTX 1060 6 GB), one warmup then ten cycles
per map and backend. Each fixture has 64 root actors with scene components.
Child places a 16-actor map twice with an unsaved label. Partition assigns
32 actors to eight cells. A missing placement is unloaded for normal starts
and required for failed starts. Stop includes the host tick, GC includes
render drains. Times are median [min–max] ms. The two final runs bracket the
matched base run. Stop, rollback and GC below use the second final run.

| Map | Matched base start | First final start | Second final start | Stop | Failed start | GC |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| CPU plain | 13.46 [13.20–14.23] | 13.76 [13.13–14.40] | 13.51 [12.96–14.89] | 1.59 [1.53–1.73] | 15.41 [13.90–20.13] | 4.36 [4.23–5.04] |
| Vulkan plain | 13.91 [13.19–16.19] | 13.51 [12.74–14.88] | 14.17 [13.35–17.61] | 1.37 [1.30–1.73] | 15.68 [14.43–16.68] | 5.18 [4.82–6.13] |
| CPU child | 22.09 [20.90–23.44] | 21.59 [20.72–28.14] | 22.43 [22.10–26.43] | 2.47 [2.33–3.94] | 23.74 [21.87–27.03] | 6.25 [6.07–7.19] |
| Vulkan child | 22.11 [20.84–29.06] | 22.69 [21.33–29.76] | 22.51 [20.57–24.76] | 2.07 [1.94–2.64] | 24.23 [22.67–40.42] | 7.13 [6.68–8.70] |
| CPU partition | 31.74 [30.60–32.63] | 21.13 [20.67–22.64] | 22.25 [20.97–25.53] | 1.25 [1.16–3.98] | 22.79 [21.67–24.54] | 5.33 [5.03–7.16] |
| Vulkan partition | 31.73 [30.65–35.34] | 24.26 [21.99–32.35] | 24.04 [22.55–26.06] | 0.90 [0.88–1.25] | 25.39 [22.94–28.35] | 6.13 [5.70–6.98] |

The historical Stage 0 partition starts were 28.34 / 24.24 ms and child
starts were 20.46 / 20.36 ms (CPU / Vulkan). The original local fixture was
absent here. The reconstructed child has 133 + 2 × 34 objects versus
134 + 2 × 36 historically. Its higher absolute times also occur on the
matched base. Both final partition runs improve on the matched base.
Plain and child ranges overlap the base. The first Vulkan child rollback
median of 26.39 ms returned to 24.23 ms against 24.18 ms on the base.
Plain World Normal / Instancing controls took 14.74 / 15.21 ms on the base,
14.64 / 14.53 and 14.96 / 14.94 ms on the final runs. These are local
diagnostic comparisons without a cross-machine timing threshold.

Separate probe runs sum phases per successful start before taking medians.
Setup constructs roots and matches defaults. Write includes discovery and
construction of newly reached objects. Walk covers hard-reference traversal
and union operations only. Each copied object receives one PostLoad.

| Map | Setup | Write | Read | Ledger | Validate | PostLoad | Publish | Walk |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| CPU plain | 0.10 [0.08–0.25] | 7.29 [6.90–9.40] | 3.95 [3.86–5.23] | 0.16 [0.16–0.19] | 0.19 [0.18–0.27] | 0.80 [0.77–1.44] | 0.09 [0.08–0.15] | — |
| Vulkan plain | 0.10 [0.09–0.15] | 7.43 [6.91–8.52] | 4.04 [3.83–5.67] | 0.17 [0.16–0.18] | 0.20 [0.17–0.32] | 0.80 [0.78–0.91] | 0.09 [0.09–0.10] | — |
| CPU child | 0.28 [0.25–0.37] | 11.12 [10.66–13.19] | 7.04 [6.13–7.83] | 0.26 [0.26–0.33] | 0.32 [0.28–0.36] | 1.27 [1.23–1.64] | 0.09 [0.08–0.09] | — |
| Vulkan child | 0.27 [0.24–0.44] | 11.53 [10.95–13.33] | 6.73 [6.08–10.41] | 0.27 [0.26–0.36] | 0.32 [0.29–0.39] | 1.26 [1.24–1.70] | 0.09 [0.08–0.16] | — |
| CPU partition | 0.81 [0.73–1.25] | 7.35 [6.95–8.53] | 4.24 [4.07–4.45] | 0.19 [0.19–0.26] | 0.12 [0.11–0.16] | 0.91 [0.86–1.51] | 0.12 [0.11–0.24] | 4.45 [4.16–9.12] |
| Vulkan partition | 0.83 [0.76–1.08] | 7.69 [7.12–8.82] | 4.44 [4.15–4.86] | 0.20 [0.18–0.29] | 0.14 [0.13–0.17] | 0.95 [0.87–1.08] | 0.12 [0.11–0.15] | 4.50 [4.20–6.35] |

Debug CRT allocation probes count normal allocation and reallocation requests
on the duplication thread. Both backends agree. Payload and capacity are bytes.
The peak is the largest single operation's buffer, excluding objects and maps.

| Map | Copies and callbacks | Requests | Requested bytes | Total payload | Largest payload | Peak capacity |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Plain | 131 | 8,803 | 543,030 | 12,565 | 12,565 | 12,921 |
| Child | 133 + 2 × 34 | 13,673 | 835,332 | 19,175 | 12,865 | 12,921 |
| Partition | 68 + 8 × 8 | 9,280 | 557,967 | 12,345 | 6,434 | 8,614 |

Whole-graph buffering costs more peak capacity than Stage 0's per-object
757 / 1,702 bytes. No measured cycle retained additional live Worlds, attached
Scenes, objects, RHI live bytes or pending retirements after GC. Vulkan stayed
at 8,396,880 live bytes and zero pending. Consecutive pre-start normal heap
deltas had median zero with no sustained growth.

Raw data in ignored `Build/PIE5/` uses `head-*` for the base, `end-*` and
`end2-*` for uninstrumented runs, `time-*.stats` for phases and
`alloc-*.stats` for traffic. CSV durations and probe phases are ns.
`summary.py` reproduces ranges. The temporary fixture, dependencies and
probes were removed before native suite validation.

**Validation.** Win64 Debug passed CoreObjectTests, WorldTests,
LevelMutationTests, EditorOperationTests, MaterialGraphEditingTests,
MaterialEditingPersistenceTests, RoadSceneIntegrationTests,
RoadEditorIntegrationTests, SplineTests, AssetCookTests, CookFunctionalTests
and SandboxGameplayTests together. EditorHostToolTests passed in full after
loading Engine in the new reload test to register the streaming subsystem.
Only that test source changed after the combined run. The same runtime
sources were used for both uninstrumented measurements and suite validation.
The other twelve targets retain their original passing results.

Tested Git blobs relative to `0d2cb5aa1` in the commit completing this plan:

- `Archive.cpp` — `15d5d866370d`
- `WorldPartitionCook.cpp` — `263dccfc5410`
- `ObjectGroupDuplication.h` — `e38ca7eb31f5`
- `WorldPartitionCook.h` — `5a1d681524c1`
- `EditorEngine.cpp` — `33b0ce50473a`
- `ReflectionTypeTests.cpp` — `f6028a11b972`
- `LevelAssetEditorTests.cpp` — `35fc9a9a29f6`

## Measurement and acceptance

Use the [previous comparison](ReflectedPropertySerializationAndDuplication.md#stage-3-results)
and the local Win64 Debug investigation at `9c70fe681` as context. The Vulkan
fixture copied 134 objects plus two 36-object placements, or 133 objects plus
eight groups of eight for 32 spatial actors. These are historical observations,
not required object counts. Raw samples are local under `Build/PIELog/`
(`PIEStartupBreakdown.csv` and `cost*.csv`). Recreate missing samples in Stage 0.

Use one warmup and ten measured cycles per map and backend, with the same
64 root actors, twice-placed 16-actor child and unsaved edit, or the 32 spatial
actors. Compare test renderer and Vulkan separately. Separate successful start,
failed start, stop and GC. Report medians and ranges, World and cell copy
counts, discovery, construction, write/read, validation, PostLoad, hard-reference
walk, allocation traffic and peak payload storage. Keep probe timings separate
from end-to-end runs. Check ordinary duplication and instancing for regressions.

Require correct identities and callback counts, no duplicate spatial construction
in the persistent copy, no leaked editor references, and recovery of live World,
Scene, object and RHI counts after teardown and GC. Check consecutive pre-start
heap samples for sustained growth. Store raw results under ignored `Build/` or
in CI and summarize the tested inputs and remaining limitations here.

# Unified Package Loading Architecture Plan

Summary: Unify synchronous, asynchronous and imported package loading through a shared event graph and qualify interactive level opening on Bistro.

Last reviewed: 2026-12-28

Status: Active
Completed:

## Current Status

Stages 1 through 8 passed. Stage 9 is in progress. The completed
[World reuse plan](Archive/2026-12/EditorWorldReuseAndLevelActivation.md) supplies the initial
Bistro evidence. Preserve its save decision and activation invariants.

The [UE 5.8 package loading plan](UE58PackageLoadingArchitecture.md) owns
the replacement scheduler, transitional path removal and final evidence
collection. The present plan retains its Stage 9 acceptance protocol.
Use the same qualifying runs for both plans. Do not extend the current
component driver as a parallel migration. The design below records the
Stages 1–8 implementation boundary. The successor plan replaces Engine
ownership of generic scheduling as its Stage 3 lands.

The [startup and scene activation plan](RuntimeStartupAndSceneActivation.md)
owns host pacing, candidate scenes, readiness, commit and recovery. Its Stage 6
consumes package loading evidence from this plan. Integrate with the current
scene operation in Stage 8. Report missing prerequisites before changing
either plan's ownership or introducing a second activation path.

### Stage 1 evidence

Win64-Debug-DurinEditor on base c9c5fcdc7 plus this stage's source and
fixture changes passed AssetPackageTests, PackageLinkerContractTests,
EditorHostToolTests and SandboxGameplayTests. See
`Build/UnifiedStage1Unified.log` and
`Build/.agent-state/logs/20261227-222931-532704-63376-ctest.log`.
The shared dependency test injects a PostLoad failure, drains both importers,
retries and forces GC between direct publication and importer application.
The new size test checks fresh sync and async rejection and recovery.
Trace instrumentation is in place. Live performance qualification remains
in Stage 9.

The first unified prefetch run exposed eleven failures in tests that
overwrote files outside the catalog or assumed speculative targets stayed
writable during PostLoad. Retire the demand-only sync contract. Refresh
catalog metadata for rewritten schema fixtures and verify obsolete imports
remain uninstantiated and release their leases after completion. Both modes
now share bounded prediction. Stage 2 still needs to replace recursive
application. Stage 3 removes the root-wide read barrier.

### Stage 2 evidence

Win64-Debug-DurinEditor on base 9949b4c37 plus the Stage 2 sources and
fixtures passed AssetPackageTests, PackageLinkerContractTests,
AssetPackageReloadTests, AssetRuntimeLifecycleTests, MaterialPackageTests,
PrimaryAssetTests, EditorHostToolTests, EditorShellTests,
ContentBrowserWorkflowTests, WorldTests and SandboxGameplayTests. See
`Build/UnifiedStage2Final.log` and
`Build/.agent-state/logs/20261227-225559-900554-43668-ctest.log`.

Coverage includes an iterative 16,384-vertex cycle, 96 real packages with a
self-reference, a zero-budget yield followed by GC and targeted flush, a
diamond, shared cancellation, missing imports before and after rescan,
and three-package restore and PostLoad failure with immediate retry.
A catalog change during PostLoad rejects stale publication.

The native hard-reference fixup test failed when discovery used reflected
fields alone. DAST cannot distinguish a top-level native tag consumed by
Serialize from a retired reflected field at this point. Supersede the
Stage 1 assumption about obsolete targets. Schedule available linker imports
and defer missing authored name errors until consumption. A retired tag
cannot assign the field. Its available target may load. See the
[package event graph](../Runtime/Assets/Packages/ObjectLoading.md#package-event-graph).
Application can yield between summaries and components. Individual SCCs
still execute on GameThread and Stage 3 owns the captured-read barrier.
Bistro performance qualification remains in Stage 9.

### Stage 3 evidence

Win64-Debug-DurinEditor on 6ad3fa19f plus this stage passed all 13 selected
targets. See `Build/UnifiedStage3Final.log` and
`Build/.agent-state/logs/20261227-231528-779534-2708-ctest.log`.
Coverage included AssetPackageTests, PackageLinkerContractTests,
AssetPackageReloadTests, AssetRuntimeLifecycleTests, MaterialPackageTests,
PrimaryAssetTests, EditorHostToolTests, EditorShellTests,
ContentBrowserWorkflowTests, WorldTests, SandboxGameplayTests,
PackagePersistenceTests and AssetBulkContainerTests.

The previous traversal waited for captured inputs and registration ran
the bulk scan on the owner. Replace those barriers with a bounded preparation
pipeline, ready parents and a leased validation result. Mark all cycle
members published before waking external parents to avoid stale ready entries.
Worker gates prove a ready sibling publishes during another read, a canceled
peer leaves one read, and unused hints can retire independently. Replacing
bulk after validation rejects the generation, a corrupt retry fails, and
restoring the file succeeds. The registration path consumes the validated
token directly. A one-byte background limit rejects before reading and
a fresh synchronous flush succeeds. See the
[budget policy](../Runtime/Assets/Packages/AssetStreaming.md#pump-and-backend-limits)
and [generation checks](../Runtime/Assets/Packages/ObjectLoading.md).
Live object work stays on GameThread pending Stage 4. Bistro timing remains
in Stage 9.

### Stage 4 evidence

Win64-Debug-DurinEditor on ba74e421a plus the Stage 4 code, DHT and test
updates passed the all build and 16 native targets. The Stage 3 selection
was extended with CoreObjectTests, CoreObjectReplacementTests and
CoreTransactionContractTests. The final GC callback test also passed in
AssetPackageTests. See `Build/UnifiedStage4FinalBuild.log`,
`Build/UnifiedStage4c.log`,
`Build/.agent-state/logs/20261227-234141-633869-23260-ctest.log` and
`Build/UnifiedStage4Purge.log`. DHT passed 834 tests with two Windows
symlink privilege skips in `Build/UnifiedStage4DhtTools.log`. Refresh the
editor root fixture to match the four existing entries in Engine.dproject.
No module selection changed.

UE 5.8 AsyncLoading2 keeps provisional objects out of ordinary lookup
and FGCScopeGuard coordinates with collection. Durin uses the existing
private graph filter and owner-managed slot indexes. The first run exposed
two assumptions about private packages. Retirement must follow registration
ownership, and saving a loading root must still report InUse. A subsequent
name-index test exposed a third assumption. A private loading root owns
its public name while an unregistered replacement does not. All three
regressions are covered. See [loading access](../Runtime/ObjectSystem/GarbageCollection.md#loading-access-and-collection).

Eight competing threads exercise exclusive component claims. Test-only
class capabilities exercise native construction, owner registration and
real archive restoration on either side of GC. A running restore rejects
nonblocking GC. A queued constructor cannot start during purge and succeeds
afterward. Cancellation and exceptions release pins, and cyclic PostLoad
can collect without exposing peers. DHT emits independent per-class flags.
Production classes remain owner-only until Stage 5. Bistro remains in Stage 9.

### Stage 5 evidence

Win64-Debug-DurinEditor on 41f5b5ab6 plus Stage 5 passed the all build and
17 native targets covering package loading, reload, persistence, bulk,
lifecycle, primary assets, material packages, import data, editor tools,
shell, browser, World, Sandbox and CoreDObject. Local logs are
`Build/UnifiedStage5f.log` and `Build/UnifiedStage5All.log`.

The mixed graph test compares forced owner execution with a scheduled
load of the same assets. It verifies identity, reference edges, the scalar
constant and 256 source records per import-data export. Two worker threads
synchronized before serialization. Relative to the request clock the primary
package's import-data restore ran from 134685 to 158268 us and the constant
package's from 134693 to 157963 us. The 23270 us overlap excludes barrier
waits. This controlled trace establishes concurrency only. The owner ran
the parent serializer and PostLoad. Missing redirect destinations produced
identical errors and no published alias on either path.

A 75-asset package yielded privately, survived collection and joined a flush.
Cancellation during a blocked restore released the request before the worker
and left no published package. A cyclic serializer collected after recursive
preload. Stale partial restores now retire additions only after reservation.
Import binding remains on the owner because it accesses live registry and
object state. Cycles and existing packages keep synchronous ownership.
See [Object loading](../Runtime/Assets/Packages/ObjectLoading.md) for the
class audit and scheduling boundaries. Bistro timing remains in Stage 9.

### Stage 6 evidence

Win64-Debug-DurinEditor on d749adbc0 plus Stage 6 passed the all build
and 25 native targets. See `Build/UnifiedStage6All.log` and
`Build/UnifiedStage6Final.log` for the inputs and selection. The Stage 5
selection was extended with TextureTests, StaticMeshTests,
AssetCompilingManagerTests, MaterialCompileShutdownTests,
MaterialCompileLifecycleTests, MaterialRuntimeTests,
DerivedDataTextureQualificationTests and StaticMeshBuildQualificationTests.
The DHT suite passed 834 tests with two Windows symlink privilege skips
(`Build/UnifiedStage6DhtTools.log`).

UE 5.8 checks thread safety along the Outer chain in
`Serialization/AsyncPackageLoader.cpp`, tests object readiness in
`Serialization/AsyncLoading2.cpp` and calls the parent's ConditionalPostLoad
in `Engine/Private/Materials/MaterialInstance.cpp`. Durin now separates
validation, private PostLoad and deferred notification. See the
[family audit](../Runtime/Assets/Packages/ObjectLoading.md#postload-and-deferred-work).
Reverse export order alone could initialize an instance before its parent.
A pending callback is now consumed once, including on nested requests.
Tests cover unsafe Outers, deferred readiness, nested loads, validation
errors on both lanes, exceptions, retry and cancellation during each borrow.
World activation and resource publication stay on the owner. Texture and
mesh qualification covers cold and warm builds separately.

The base package fixture lacks ShaderData and an empty mesh cannot exercise
resource compilation. The family test runs in AssetPackageReloadTests with
real rendering and build modules, a 2x2 texture, an imported triangle with
a material slot, a material and instance in one package and an independent
body. It restores twice and checks parent identity, worker eligibility and
installed CPU products after compilation. Use `DURIN_ASSET_BASELINE=trace`
and the test name
`FAssetPackageReloadTests.AssetFamilyPostLoadCompletesSamePackageParentAndDefersResourceSubmission`
to repeat the capture.

The final diagnostic capture is
`Build/Profiling/Tracy/AssetPackageReloadTests-postload-family-20261228-005455.tracy`
with an adjacent `.tracy.csv` export. Times in ms for the two restores:

| Zone | Lane | First | Second |
|---|---|---:|---:|
| StaticMesh validation event | Worker | 0.116 | 0.111 |
| BodySetup PostLoad callback | Worker | 0.021 | 0.019 |
| Texture2D PostLoad | Owner | 0.415 | 0.343 |
| StaticMesh PostLoad | Owner | 0.315 | 0.237 |
| MaterialInstanceConstant including parent | Owner | 6.848 | 6.193 |
| Parent Material nested in instance | Owner | 5.162 | 4.918 |
| Entire deferred component | Owner | 7.640 | 6.833 |

Each export was notified once per restore. The material interval is nested,
so adding the two material rows double counts the parent. These intervals
measure callbacks and submission. Detached compilation continues outside
them. This fixture does not establish a speedup or identify DDC outcomes
from timing. Bistro measurement remains in Stage 9.

### Stage 7 evidence

Starting from `4c981af8c`, aligned demand promotion and request-scoped
flush with UE 5.8 AsyncLoading2. Durin already tracks the required closure
per root, so promotion visits those nodes and raises shared queued reads
in place. New imports inherit demand. The owner schedules runnable events
and delegate delivery separately. See [streaming](../Runtime/Assets/Packages/AssetStreaming.md)
for fairness, capacity and budget rules and [object loading](../Runtime/Assets/Packages/ObjectLoading.md)
for the nested notification boundary.

- Win64 Debug passed all 18 selected native targets, including package,
  concurrency, lifecycle, editor and gameplay consumers. See
  `Build/UnifiedStage7Final.log` and
  `Build/.agent-state/logs/20261228-011353-677689-46012-ctest.log`.
- Gated reads verified queued import promotion and saturated admission.
  Sustained high priority traffic, single-worker nested PostLoad, cancellation,
  callback timing, cyclic loads and repeated shutdown/restart passed.
- The saturated admission rerun captured ten package reads for ten cold
  packages in `Build/Profiling/Tracy/AssetPackageTests-scheduling-20261228-011433.tracy`.
  A deliberate 0.001 ms budget recorded a 0.888 ms graph event and 0.955 ms
  pump overrun. CSV export repeated the text across subsequent zones, so
  this verifies instrumentation only. Bistro acceptance remains in Stage 9.

### Stage 8 evidence

Win64 Debug on `b1df0be98` plus the Stage 8 changes passed EditorHostToolTests,
EditorShellTests, ContentBrowserWorkflowTests, WorldTests, SandboxGameplayTests,
AssetPackageTests and AssetRuntimeLifecycleTests. See `Build/UnifiedStage8Final.log`
and `Build/.agent-state/logs/20261228-013004-745109-63364-ctest.log`.

The shared handler previously retired the source after preflight. A document
handoff now keeps it running during async loading and lets DurinEd initialize
the pinned asset before teardown. Browser and direct interactive requests
share the [workspace policy](../Editor/Architecture/Framework/WorkspaceFramework.md).
Script reload remains synchronous. The first Save As regression exposed an
initialized, retired World still resident after NewMap. Collecting incompatible
destinations before acquiring streamable interest restored fresh async reads.

Host tests covered dialog and mid-load cancellation, failed writes, Save As,
discard, supersession, late edits, undo, selection, active-level reuse, missing
files, candidate initialization failure, retry and one initialization and
publication. A loading-frame test ticked the source scene, built its viewport
view family and accepted selection and cancellation. No interactive handoff
calls a synchronous map load. The headless gate does not measure GPU presentation
or OS input latency. Stage 9 retains the real-window Bistro gate, including
owner costs for disk identity checks, initialization and collection.

### Stage 9 evidence

Pre-rebase Debug traces (Build/Stage9) exposed repeated export scans when
pairing defaults, hidden progress and an unnecessary tools window. Index
exports once, show cancellable progress in the status bar and give admitted
editor frames a 10 ms map-change budget. The Debug pilot and initial pair
precede integration with dev and do not qualify the rebased editor.
Repeat the paired protocol in Release on the common dev baseline.

On 2026-12-28 the scheduled linker retained the cooked platform and profile
from preparation through archive creation. Win64-Debug-DurinEditor on
`d9a0ece1f` with this fix and the Mona null renderer include passed
AssetPackageTests (including the Win64 Game load in
`CookedInlineOnlyProjectionLoadsWithoutBulkCompanion`), PackageLinkerContractTests,
AssetPackageReloadTests, AssetRuntimeLifecycleTests, EditorShellTests,
MonaViewportTests and ViewportTests. Local receipt in
`Build/PackageReviewHost.log`. Release Bistro and adapter removal remain open.

## Goal

Replace recursive package execution with a shared, dependency-driven loader.
Make waiting a caller policy. Allow independent work to overlap while keeping
partially restored objects private, limiting memory and preserving failure
isolation. Prefer coherent ownership and consumer migration over a small diff.
Keep loose package formats, DDC and storage backends independently evolvable.
IoStore, Zen and a new general-purpose task scheduler are outside this work.

## Design and boundaries

Use UE 5.8 CoreUObject as a behavioral reference. Under
`Runtime/CoreUObject/Private`, compare synchronous request and flush in
`UObject/UObjectGlobals.cpp` (`LoadPackageInternal`), shared identity,
priority inheritance and LinkerLoad events in `Serialization/AsyncLoading2.cpp`
(`FindOrInsertPackage`, `FAsyncPackage2`, `FlushLoading`), and PostLoad
eligibility in `Serialization/AsyncPackageLoader.cpp`. Verify each capability
against Durin's object model before enabling it.

- Core supplies task queues and file I/O. The object and package substrate
  owns managed identity, GC, serialization primitives, resource generations
  and leases. Keep this layer independent of Engine and Editor.
- Engine owns the shared loader, asset linker, graph, residency and publication.
  Requests hold consumer interest, priority and results. An in-flight package
  owns execution and transient resources. Published objects follow normal
  [residency](../Runtime/Assets/Packages/AssetResidency.md) and GC rules.
  Asset families declare capabilities. Editor owns interaction and activation.
- Use resolved package identity within a compatible catalog and resource
  generation. A stale generation cannot publish over a newer one. Registry
  predictions may schedule bounded reads. Linker imports determine required
  edges and errors. Keep package identity distinct from a requested export.
- Model Summary, ProcessDependencies, DependenciesReady, CreateExports,
  ResolveImports, PreloadExports, ExportsSerialized, PostLoad,
  DeferredPostLoad and publication as explicit milestones. Require only the
  earliest safe prerequisite per edge. Use strongly connected components
  (SCCs) to coordinate cyclic serialization, completion and rollback.
- Preserve observable [streaming contracts](../Runtime/Assets/Packages/AssetStreaming.md)
  through migration. Retire root-owned prefetch, whole-job completion and
  recursive application as their replacements land. Keep one authoritative
  path at every cutover. Update owning contracts with each change.

## Execution and risks

Before each stage, review the preceding gate and current code. Immediately
report any obstacle threatening design, scope or validation with evidence,
impact, recommended next step and any decision required. Record the affected
stage, unresolved gate and resolution here. Continue independent work. Obtain
needed decisions before adopting a workaround and record deviations first.
Watch especially for hidden synchronous loads, GC lock inversion, constructors
with global side effects, bulk validation memory spikes and candidate scene
capacity. Never relax integrity, visibility or rollback to meet a timing goal.

Use the [build](../Agents/BuildAndRun.md) and [test](../Agents/Testing.md)
workflows. For each stage run focused owner and consumer coverage, including
Engine and Sandbox for shared APIs. Start with AssetPackageTests and
PackageLinkerContractTests for loader changes. Add object lifetime, asset
family and editor tests as their paths change. Require a full build for
foundational object ABI changes whose consumers cannot be bounded. Record
tested inputs, selection, results and evidence paths with each passed gate.

## Implementation Stages

Stages depend on the preceding stage. Stage 1 starts from the existing loader.
Keep each intermediate revision runnable and independently testable.

### Stage 1: Unify requests and in-flight package identity

- [x] Introduce a single loader service with request IDs and a shared package
  table. Route sync, async, manager, bare and import lookups through it.
  Implement sync as elevated submission plus targeted flush. Retain a single
  owner-thread executor temporarily. Define interest release and shutdown.
- [x] Trace request, package, generation, phase, thread, wait cause and queue
  time separately. Correlate them with existing load and activation zones.
- [x] Prove two roots and a direct request share one dependency execution.
  Cover redirects, resident hits, stale generations, individual cancellation,
  isolated flush and deferred delegates. No unrelated callback may run inline.

### Stage 2: Replace recursive application with package events

- [x] Split linker operations into resumable events initially executed on the
  owner thread. Discover imports from summaries, schedule skeleton creation
  before binding and gate PostLoad on serialization readiness. Remove recursive
  dependency calls to ApplyPackage and the FinishJob application barrier.
- [x] Pin provisional objects privately. Publish each successful component
  once. Roll back failed provisional state and release identity for retry
  without invalidating shared successful dependencies.
- [x] Test a deep chain, diamond, self-reference and multi-package cycle.
  Inject missing imports and failures during restore and PostLoad. Verify
  ordering, bounded stack depth, hidden partial objects and retry without GC.

### Stage 3: Pipeline reads, decode and bulk validation

- [x] Replace FPackageLoadInputs with per-package reads, leases and immutable
  worker results. Overlap discovery, decode and generation validation with
  ready events. Recheck identity before owner-thread registration and publish.
- [x] Bound outstanding reads and retained bytes, accounting for shared
  buffers, decoded data and bulk scratch. Define oversized demand and flush
  progress under pressure. Preserve required hashes, padding and field checks.
- [x] Prove a slow sibling read cannot block ready independent work.
  Exercise corrupt bulk, replacement during read, speculative misses,
  exhausted budgets and cancellation. Verify no blocking main-file fallback
  on the background path and no leaked leases or duplicate validation.

### Stage 4: Establish loading-thread object and GC contracts

- [x] Audit allocation, names, Outer chains, reflection, constructors,
  serializer callbacks, lookup, pins and destruction. Define loading access,
  owner handoff, lock order, GC rendezvous and shutdown. Keep registration
  and unqualified live operations on their required owner thread.
- [x] Add checked access and opt-in capabilities for construction and restore.
  Stress GC at event boundaries, concurrent identity claims, cancellation,
  teardown and failure. Prove public lookup cannot see provisional objects
  and every pin is transferred or released before enabling live worker work.

Stage 4 substrate work, in dependency order:

1. Replace Engine-only pending names with atomic component claims in
   CoreDObject. Reserve private package roots before callbacks. Keep name
   occupancy, resource ownership and public visibility distinct.
2. Exclude loading callbacks from GC and shutdown. Keep object array mutation,
   reflection registration, default subobject creation and destruction on
   the owner. Never wait for queued work while collecting.
3. Split native construction from owner registration in the existing object
   creation path. Require exact class opt-in, a private Outer and explicit
   transfer of a strong reference. Gate restore independently at the archive.
4. Verify publication, rollback, cancellation, forced collection and pin
   accounting with test classes before opting in any production class.
   Keep scheduling and production capability audits in Stage 5.

### Stage 5: Schedule export creation, binding and preload safely

- [x] Assign CreateExports, ResolveImports and PreloadExports to eligible
  execution lanes using Stage 4 contracts. Keep affinity explicit for each
  operation. Partition large export sets at resumable private boundaries.
- [x] Migrate representative real asset types. Compare identity, references,
  serialized values and errors with owner-thread execution. Demonstrate
  overlapping independent preloads in traces, including a mixed-affinity
  graph. Exercise cycles and serializer reentry under GC pressure.

### Stage 6: Separate PostLoad and deferred owner work

- [x] Default PostLoad to owner execution. Check object, class, Outer and
  referenced state before dispatch. Audit Texture, StaticMesh, Material and
  MaterialInstance individually. Separate CPU preparation from render
  submission, global mutation and World or component registration.
- [x] Verify exactly-once execution and ordering for mixed eligibility,
  parent bindings, DDC hits and misses, nested loads and failed preparation.
  Trace worker and deferred costs by family. Confirm World activation stays
  on its owner and resources remain valid through cancellation and shutdown.

### Stage 7: Qualify scheduling, targeted flush and recovery

- [x] Propagate priority through shared dependencies, preserve equal-priority
  ordering and bound starvation. Budget owner work between safe events and
  report indivisible overruns. Separate graph progress from delegate delivery.
- [x] Restrict nested flush to required work. Handle a request back into an
  executing component by satisfying a legal milestone or returning a typed
  cycle error before waiting. Never expose a partial public result.
- [x] Stress priority inversion, single-worker execution, nested PostLoad,
  last-interest cancellation, stale callbacks, repeated drains and tools
  restart. Verify unrelated work stays isolated during flush, callback frame
  rules hold, and bounded queues make progress without deadlock.

### Stage 8: Integrate interactive level opening

- [x] Route Content Browser and direct level opens through the shared scene
  operation after dirty-document resolution. Report progress and support
  cancellation while pumping normal frames. Retain current document and
  candidate pins through the applicable commit boundary. Revalidate target,
  document changes and operation identity before handoff.
- [x] Verify save failure, Save As, dialog cancel, discard, active-level
  reuse, mid-load cancellation, superseded requests, failure and retry.
  Preserve undo and selection on aborted opens. Late completions must not
  activate a stale World. Prove one initialization and publication on success.
- [x] Run editor host, shell, browser workflow, World and Sandbox gameplay
  coverage. Verify responsive input and rendering while required work runs,
  with no whole-level synchronous flush in the interactive path.

### Stage 9: Measure Bistro and close acceptance

- [ ] Confirm final owner and consumer coverage, remove transitional adapters
  and obsolete execution paths, and update Runtime and Editor contracts.
  Run the real editor protocol below on final relevant inputs.
- [ ] Compare critical paths and memory with the control. Resolve regressions
  or report the blocking phase and keep the gate open. Record evidence,
  limitations and residual stalls before marking this plan complete.

## Bistro acceptance protocol

Use `G:\Workspace\DurinProjects\Bistro\Bistro.dproject`, Win64 Release
DurinEditor, startup diagnostics and Tracy. Open Game/Levels/BistroExterior
by double-click in the Content Browser. The previous original-project run
on `6c91938c2` measured 16.123 s root load, 13.428 s across 1,839 dependencies,
18.246 s blocking tick and about 18.234 s to first scene present. Local trace
`Build/BistroReuseFinal/open.tracy` is a historical sample. The separate
cancel/discard sample in `Build/BistroReuseCancel/` covers a different flow.

1. Compare the pre-migration revision and final loader on the same machine
   with matched project content, build settings, viewport (previously
   2856 x 1667), tracing, worker limits and warm DDC. Use at least three fresh
   processes per revision for normal opens. Record OS cache conditions, DDC
   hits, hardware and background load. Separate first-run and retry data.
2. Report sample values, median and range for dependency critical path,
   request-to-ready, accepted open to first scene present and longest UI
   tick. Distinguish estimated present from measured display time. Include
   frame gaps, input response, CPU overlap, read bytes and waits, phase
   exclusive CPU, peak retained bytes and process peak memory. Correlate by
   package and request IDs. Overlapping worker durations cannot be summed
   as elapsed time.
3. Verify scene content (previously 1,299 actors and 1,840 packages), explain
   count changes, and prove one root application, initialization and publish
   per fresh accepted open. In a disposable copy exercise dirty prompt cancel
   with undo/redo, discard, cancellation during loading and successful retry.
   Confirm no target work before approval, no stale activation, clean exit
   and unchanged original content.
4. Require reduced median request-to-ready time and longest UI tick against
   matched controls, responsive progress and cancellation, and no unexplained
   end-to-end or memory regression. If variance obscures the result, collect
   more samples before claiming improvement. Retain raw traces, logs and
   analysis under ignored `Build/` or retrievable CI storage. Commit the
   concise reproduction settings, revisions, results and remaining limits.

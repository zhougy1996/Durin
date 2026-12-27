# UE 5.8 Package Loading Architecture Plan

Summary: Replace root-owned package scheduling with a shared event graph, scoped object access and one linker execution model for Durin.

Last reviewed: 2026-12-28

Status: Active
Completed:

## Current Status

Planning baseline `0138c3fa8`. No implementation stage has passed. The
[unified loader](UnifiedPackageLoadingArchitecture.md#current-status) established
shared reads, targeted flush, private construction and interactive opening.
Its Stage 9 remains open. This plan owns the replacement, removal of transitional
paths and production of final loader evidence. The earlier plan owns the
[matched Bistro gate](UnifiedPackageLoadingArchitecture.md#bistro-acceptance-protocol).
Use one set of qualifying results and update both records together. Do not
wait for the old implementation to pass before starting. The
[scene plan](RuntimeStartupAndSceneActivation.md) retains activation and host
readiness. A package result never commits a World.

## Goal

A resolved package has one execution across callers. Each event becomes
runnable at its earliest safe prerequisite. A root can disappear without
destroying execution needed by another root. The loader can progress a cycle,
yield, flush or unwind without replaying object operations. Keep public
residency, identity, content integrity and failure guarantees. Replace internal
contracts that make publication, thread identity or request ownership stand in
for readiness.

### Why the previous design accumulated branches

Source anchors below refer to `Engine/Source/Runtime/Engine/Private/Asset`
at the planning baseline. Treat performance effects as hypotheses until traced.

| Evidence | Consequence | Required change |
| --- | --- | --- |
| `AssetAsyncLoad.cpp` gives each root job a schedule. `Flush` extracts that job. `PackageRead.h` shares flights but repeats nodes, reverse edges and applying lists per root. | Two roots can disagree about progress and need residency rechecks and joins. | One execution table and event graph. Requests subscribe to outcomes. |
| `PackageRead.cpp` decrements parent counts in `Publish`. `NextComponent` searches for runnable cycles when leaves run out. | A slow deferred callback delays even unrelated construction in an importer. | Wait on specific milestones. Coordinate cycles at the relevant barrier. |
| `AssetRuntime.cpp` stores application state on the first component member. `ApplyComponent` reconstructs work around that member. `AssetPackageLinkerLoader.cpp` uses a nullable import map to select a second recursive driver. | Suspension, rollback and dependency ownership change according to the caller. | Separate package execution, component commit and single-package serialization. Erase the recursive driver. |
| `ValidateLinker` filters retired fields, while `PrepareSummary` schedules resolvable imports. Native fields can still consume retired tags. `FLinkerLoadOptions` spans preparation and application. | Unused imports can become required. A late target could not repair the prepared archive before `3a7deb6f1`. | Freeze archive facts at admission and classify references once with their evidence. |
| CoreDObject `ObjectLoading.cpp` lends one entire batch via `bBorrowed`. `SetSuspended` participates in admission. Only fresh singletons get export lanes. | Parallel eligibility, legal reentry and budget become coupled. Cycles, partial packages and deferred work can monopolize a frame. | Separate access grants, execution readiness, visibility and commit. Give owner work resumable cursors too. |
| `PackageRead.cpp` decodes complete value trees before summary work and retains charges until publication or teardown. | Discovery can wait on unrelated payload work. Earlier construction can also increase memory pressure. | Separate dependency metadata, payload access and retention. Measure both charged and total memory. |

### Reference and ownership

Compare local UE 5.8.2 CL 56702186 under `Engine/Source/Runtime`. Use
`CoreUObject/Private/UObject/UObjectGlobals.cpp::LoadPackageInternal` and
`Engine/Private/StreamableManager.cpp` for caller boundaries. In
`CoreUObject/Private/Serialization/AsyncLoading2.cpp` follow
`FAsyncLoadingThread2::FindOrInsertPackage`, `FEventLoadNode2::DependsOn`,
`EventSpecs`, `WaitForAllDependenciesToReachState` and `FlushLoading`.
Trace the LinkerLoad branch through `ConditionalBeginProcessPackageExports`,
`ConditionalBeginResolveImports`, `Event_PreloadExports`,
`ConditionalBeginPostLoadPhase` and `Event_DeferredPostLoad`.
UE's extra import wait on ExportsSerialized at line 7411 applies to mixed
Zen and LinkerLoad imports. Durin has no corresponding mixed backend today.

- Core owns I/O, task execution, priorities, fences and wakeups. Extend these
  primitives where needed. Keep package identity and object policy above Core.
- CoreDObject owns the Engine-free package reader, archive and object lifetime.
  Put the reusable event scheduler, package execution, barrier algorithm and
  request-ID flush here, alongside the object loader. Use package paths,
  immutable input and narrow operations for resource acquisition, import
  resolution and publication integration. No dependency on Engine classes,
  registry globals, editor, asset families or renderer. Move the relevant
  tests with these responsibilities.
- Engine supplies catalog snapshots, redirects, cooked policy, DAST asset
  schema and linker operations, bulk resources and residency. Bind these
  operations once per loader lifetime. `FStreamableManager` retains paths,
  type checks, handles, cancellation, delivery and result retention. Launch
  supplies deadlines. Editor supplies progress, user decisions and activation.
- One logical loading coordinator owns transitions and ready queues. Use
  serialized tasks over Core workers and a GameThread queue. Allow inline
  execution of eligible tasks on cold start through the same event functions.
  A dedicated thread is justified only by measured starvation or affinity.
  Completion producers post results and wake the coordinator. Never hold a
  graph lock while invoking object code, waiting, or notifying clients.

### Event and visibility contract

One execution per canonical package in a compatible catalog snapshot and
resource generation. Bind a validated generation before consuming content.
Reject stale joins. Keep request IDs and requested exports separate from the
execution ID. One monotonic milestone per package, one cursor per active
operation and one terminal result. Outstanding I/O, borrow lifetime and consumer
interest are independent. Derive runnable state from unmet prerequisites and
queue ownership. Subscribe and observe completion atomically. Queue once on
the transition to ready. A timeout retains the cursor, a wait names its wake
source, and failure never retries a partially executed operation.

| Event | Release condition and result |
| --- | --- |
| ProcessSummary | Verify identity, versions, target and bounded metadata. Produce a linker and immutable import evidence. |
| ProcessDependencies → DependenciesReady | Resolve redirects, attach required executions and seal local edges. Traverse only the required closure for setup readiness. Predictions cannot block it. |
| CreateExports | Setup reached across dependencies. Reserve identities and create private skeletons with valid Outer and defaults. Complete local skeletons before waiting for peers. |
| ResolveImports | Referenced skeletons exist and are pinned. Bind through scoped access, including cycle peers. Never use public lookup for a private peer. |
| PreloadExports → ExportsSerialized | Bindings ready. Consume payload, native fields and mandatory external reads. A serializer requesting another export's values waits for that export or uses controlled linker preload. Detect impossible value cycles. |
| Validate → PostLoad | All required serialization complete. Validate the graph before callbacks. Coordinate cyclic validation success. Dispatch class-eligible private work, respecting parent and object ordering. |
| DeferredPostLoad | Owner finishes remaining private initialization exactly once. Stage irreversible notifications separately. |
| Publish → Complete | Outgoing required dependencies committed, no access outstanding, generations valid. Commit a cycle atomically, retire archive routes, transfer pins, then notify observers and resolve requests. |

For A importing B, hold B before deferred completion. A must be able to
construct, bind and serialize if its declared prerequisites permit. A cannot
become resident while B can still fail. For A ↔ B with B → C, allow both
skeletons before either binds. Never wait for an internal edge to publish.
Use cycle-aware readiness over sealed edges, with traversal state shared by
executions. Use the strongly connected component only for joint barriers,
claims and rollback. The group owns no export cursor. Release independent
groups as soon as their own prerequisites pass.

## Implementation Stages

Execute in order. Each stage depends on the preceding gate unless a task
explicitly names an earlier prerequisite. Keep one production driver at each
cutover. Land the replacement and remove displaced state, adapters and tests
of obsolete internals together. Update the owning contracts in that change.
Use the [build](../Agents/BuildAndRun.md) and [test](../Agents/Testing.md)
workflows, recording revision, configuration, inputs and results per gate.
Search Engine and Sandbox source and tests for every changed shared symbol.
Build and test all affected consumers. Require an all build for unbounded
CoreDObject ABI or graph changes.

### Stage 0: Establish the control and failure matrix

- [ ] Freeze the legacy pre-migration control required by Stage 9 and a
  separate working control at `0138c3fa8`. Record exact revisions, fixture
  hashes, machine, worker counts and cache state. Recreate the earlier
  control if needed. Keep the original gate open if it cannot be reproduced.
- [ ] Trace bare, streamable, cooked, reload, private restore and map loads.
  Inventory direct and indirect callers of `TaggedPackage::Load`,
  `ApplyLivePackageLinker`, `PreparePackageGraphs` and live-load guards.
  Audit serializers for implicit preload, access to peer values, side effects
  and native fields lacking reference declarations. Record affected classes.
- [ ] Add deterministic barriers and fault injection in fixtures for diamond
  roots, a cycle with an outside dependency, a deep chain, partial residency,
  retired fields, aliases, slow external reads and a failing PostLoad.
  Correlate request, execution, event, thread, wait reason and bytes. Measure
  admission to first export, queue delay, duplicated traversals, owner stalls
  and peak memory. Gate on a reproducible baseline and observed failure
  expectations, separating historical measurements from current samples.

### Stage 1: Give the linker a single contract

- [ ] Split immutable preparation facts from object destinations. Derive
  archive purpose, filtering, platform, profile and versions once for all
  phases. Keep reload and private restore destinations explicit. Remove
  mode inference through nullable callbacks and import pointers.
- [ ] Produce one import description used by discovery and binding. Distinguish
  cooked hard requirements, reflected live fields, native reads, discarded
  fields and speculative hints. Require native serializers to declare consumed
  references before sealing. For legacy ambiguous tags supply a checked
  discovery pass or migrate the schema. Never silently discard a possible
  hard read. Fail unsupported inputs before mutation with field context.
- [ ] Move byte-backed test loads onto the production event path or isolated
  linker fixtures according to intent. Delete the recursive live driver and
  its skeleton callbacks after migrating callers. Private restore uses the same
  operations with explicit sources, no implicit live resolution, separate
  admission and rollback. Preserve cook inspection without construction.
- [ ] Gate on AssetPackageTests, PackageLinkerContractTests and reload tests.
  Check Win64 Game target on sync and async load, authored defaults, unknown
  versions, redirect chains, retired imports absent or present but corrupt,
  native use of the same tag and required missing targets.

### Stage 2: Separate object access from publication

- [ ] Replace batch-wide borrowing and suspension-based admission in
  `CoreDObject/Private/DObject/ObjectLoading.cpp`. Keep owner claims and
  reservation. Issue scoped operation grants keyed by generation and target,
  with pinned Outer, peer and read sets. Exclude conflicting writes. Restrict
  undeclared access to the owner. Keep exact class and operation eligibility.
- [ ] Define cancellation, GC safepoints, strong references, write barriers
  and destruction ordering. Revoke new grants before draining active work.
  No public find, save, edit or unload may observe a private skeleton.
  Stage changes to partial residents privately, then apply an owner-controlled
  delta preserving existing identities. Reject unsupported mutation before
  writes until the corresponding restore contract is migrated.
- [ ] Gate on lifetime, collection, reload and package tests. Force GC and
  cancellation between grants. Show two disjoint operations can overlap,
  conflicting access cannot, and failed partial restore leaves the original
  hierarchy, bulk registrations and references intact.

### Stage 3: Move execution and flush to the shared scheduler

- [ ] Introduce one CoreDObject loader with an execution table, stable
  per-package event storage, reverse waiters and owner/worker queues. Absorb
  `FInFlightPackage`, linker progress and per-member application state into
  `FAsyncPackage`. Separate scheduler storage from the I/O budget. Move
  `FPackagePipeline` identity ownership out of the read service.
- [ ] Make sync and async submission return request IDs. Flush by stacked
  request context including newly discovered dependencies, propagate priority
  to queued work, and sleep only on a progress signal with a rechecked
  predicate. Replace job extraction and process-wide rejection counters with
  scoped execution and notification ancestry. Preserve isolated private loads.
- [ ] Detach cancellations per consumer. Track reachable demand from live
  roots so cycles cannot retain themselves. Discard unneeded predictions,
  retire running work without blocking the caller, share terminal errors
  until retirement and drain before module teardown. Preserve handle timing,
  delayed delegates, duplicate slots, partial results and manager independence.
- [ ] Cut over all callers. Remove root schedules, applying lists and the
  nested job pump. Run the existing component passes from the shared queue
  with conservative publication prerequisites until Stage 4. Transfer
  cycle discovery to the shared graph before removing per-root traversal.
  Gate on shared-read cancellation, single-worker nested flush,
  saturated queues, shutdown and retry. Two overlapping roots must issue
  one execution per shared package. Flushing one cannot run unrelated
  callbacks, advance the delegate clock or strand another consumer.

### Stage 4: Release imports at the correct milestone

- [ ] Implement the event table above. Replace unpublished parent counts,
  idle-time root searches and first-member state with execution-local
  dependencies and cycle-aware barrier release. Remove `FPackageLoadGraph`,
  `FPackageApplication` and `ApplyComponent` as execution drivers. Reuse a
  low-link algorithm only where needed for cyclic membership.
- [ ] Bind private peer references through Stage 2 grants. Replace arbitrary
  recursive package loads with exact export readiness. For synchronous native
  preload, fulfill known prerequisites before entry or perform guarded,
  same-owner export preload with in-progress detection. Never resume halfway
  through an ordinary C++ serializer or block a worker on its own queue.
- [ ] Gate on the A → B and A ↔ B → C traces above, shared cycles entered
  from opposite roots, long chains and independent siblings. Inject failure
  at each milestone. Fail dependent unpublished work with original cause,
  retain committed dependencies, detach annotations and reclaim claims,
  grants, pins, resources and charges. A fresh request must succeed.

### Stage 5: Make owner work resumable and commit explicit

- [ ] Propagate an absolute deadline through ready selection, discovery,
  construction, binding, preload, validation and both PostLoad phases.
  Check between safe operations for fresh, cyclic and partial loads. Replace
  `ExportsPerSlice` and singleton gating. Retain fairness and zero-budget
  progress. Trace the longest indivisible callback and deadline overrun.
- [ ] Split deferred callbacks into private preparation and visible effects.
  Audit material parent initialization, render resource submission, registry
  notifications and editor hooks. Move effects to post-commit delivery or
  provide rollback before enabling yields. Prepare all fallible work before
  the final non-yielding commit. Check catalog and file generations after
  reentrant work. An observer failure after commit cannot roll back residency.
- [ ] Gate on forced yield at every boundary, exactly-once callbacks, class
  fallback before execution, nested independent flush and circular notification
  rejection. A cancelled or stale group cannot emit visible effects. Verify
  progress, cancellation and retry with the source World still usable. Report
  indivisible work separately from scheduler delay.

### Stage 6: Decouple metadata and payload lifetime

- [ ] Start format investigation after Stage 1. In CoreDObject expose a
  verified summary, export ranges, bounded readers and independent lease
  lifetime. Engine supplies import evidence and asset bulk policy. Begin
  discovery before unrelated payload decode. Retire value trees and temporary
  storage after last use, including on cancellation.
- [ ] If DAST cannot represent safe ranges or native dependency metadata,
  version the reader, writer, cook output and compatibility policy together.
  Keep supported authored inputs readable through the same event pipeline.
  Regenerate incompatible cooked products with explicit diagnostics. Migrate
  inspection, reload, registry and tooling consumers. Preserve integrity
  checks before use and final publication, including external bulk.
- [ ] Account for buffers, decoded data, scratch and in-flight reads once
  per execution. Keep separate visibility into object retention and process
  memory. Bound predictions and reserve forward progress for demanded reads
  and flush. Detect impossible working sets with an actionable error.
- [ ] Gate on malformed offsets, truncation, overflow, stale resources,
  cross-version round trips, budget saturation, interrupted reads and
  measured first-export latency and peak memory on small and large packages.

### Stage 7: Remove obsolete contracts and qualify the result

- [ ] Search all consumers for the old drivers, first-member ownership,
  duplicate dependency rules, global guard counters, batch suspension queries,
  fixed export slicing and compatibility-only options. Delete dead adapters
  and migration switches. Reconcile [object loading](../Runtime/Assets/Packages/ObjectLoading.md),
  [streaming](../Runtime/Assets/Packages/AssetStreaming.md),
  [residency](../Runtime/Assets/Packages/AssetResidency.md),
  [persistence](../Runtime/ObjectSystem/PackagePersistence.md) and
  [host lifecycle](../Runtime/Application/RuntimeLifecycle.md). Replace
  implementation-specific tests with observable outcomes at the owning layer.
- [ ] Validate final Engine and Sandbox consumers. Cover CoreDObject
  serialization, loading and GC, AssetRuntimeLifecycleTests, AssetPackageTests,
  PackageLinkerContractTests, AssetPackageReloadTests, cooked material, mesh
  and texture loads, level opening and editor cancellation. Include a cooked
  Game build and load without editor data. Exercise startup without workers,
  one worker and normal parallelism. Run the full ordinary native suite for
  final acceptance because object visibility and GC affect unrelated clients.
- [ ] Run the earlier Stage 9 protocol on final inputs and compare against
  both controls. Include normal opens, dirty decisions, mid-load cancellation,
  retry and exit. Require the original median and longest-tick improvements,
  explain memory, end-to-end and content differences, and report remaining
  blocking events with traces. Keep the gate open on missing or inconclusive
  evidence. Record results in both plans and hand off to scene activation.

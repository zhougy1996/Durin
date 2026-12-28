# UE 5.8 Package Loading Architecture Plan

Summary: Replace root-owned package scheduling with a shared event graph, scoped object access and one linker execution model for Durin.

Last reviewed: 2026-12-28

Status: Active
Completed:

## Current Status

Stage 0 caller and contract review completed at `4ef33c80b`. Stage 1 passed
with the [v19 cutover](DASTv19AssetFormat.md#integration-results).
Next, implement Stage 2 shared scheduling. Stage 3 can consume the verified
export prerequisites after Stage 2 passes. See
[stage dependencies](#stage-dependencies). Architecture work proceeds
without a performance baseline. The
[unified loader](UnifiedPackageLoadingArchitecture.md#current-status) retains
its separate [Bistro gate](UnifiedPackageLoadingArchitecture.md#bistro-acceptance-protocol).
No timing claim or acceptance result follows from this change. The
[scene plan](RuntimeStartupAndSceneActivation.md) checks host behavior through
first presentation. Stage 5 here owns package work that can stall that path.

### Stage 0 findings

Searched Engine source and tests and Sandbox for direct calls, namespace
aliases, policy construction and guard users. Bare loads enter
`LoadRequests().LoadSync`. Streamable requests enter the same service through
`Request`, including `MapChangeHandler`. Cooked packages use the same
`PackageRead` preparation with a cooked target. None needs skeleton callbacks.
UE's `FindOrInsertPackage` and request-scoped flush are the comparison points.

At review time, seven tests in `Engine/Tests/Native/AssetTests/Private/PackageTests.cpp`
accounted for all 14 calls to `TaggedPackage::Load`. It was the sole caller of
`ApplyLivePackageLinker`. No production caller supplied a custom dependency
policy. Stage 1 removed both entries, `FAssetPackageDependencyLoadPolicy`,
the skeleton callbacks and the recursive package and object resolvers.

| Original test | Calls | Coverage after migration |
| --- | ---: | --- |
| `RemovedFieldsDoNotRelaxWireOrCookedConsumptionValidation` | 2 | The reader rejects damaged bytes. The cooked archive rejects the unconsumed retired field by name. |
| `TaggedPackagePreservesReferencesAndMetadataAcrossCookAndLoad` | 1 | Ordinary loading verifies saved values, target identity and root flags alongside existing metadata and Cook checks. |
| `GuardRejectsIgnoredConstructorAndPostLoadLiveReads` | 2 | `PreparedGraphsRejectIgnoredConstructorAndSerializerLiveReads` checks ignored reads during construction and serialization, isolation and retry. |
| `DependencyPolicyControlsBothResolversAndRollback` | 4 | Removed callback protocol assertions. `DiamondKeepsSharedLeafAcrossComponentFailureAndImmediateRetry` covers dependency survival and retry. |
| `PrivateDependencyCycleUsesOnlyCapturedSkeletons` | 1 | Removed the recursive fixture. `PreparedGraphsRestoreSavedBatchCyclesAndContainersWithoutPublishing` checks both private peer identities. |
| `LoadsOwnedBulkWithoutGlobalRegistrationOrSourceFiles` | 2 | Prepare before removing files, then recapture and read retained bytes. `PackageLoadBindingsAttachSnapshotWithoutUsingLiveBulkResource` covers the missing binding. |
| `CustomVersionsPersistAndValidateBeforeConstruction` | 2 | Ordinary loading checks version rejection, constructor suppression, PostLoad visibility and clearing. |

Reload calls `PreparePackageGraphs` for unpublished candidates. It validates
and rechecks storage before returning. `PrepareRuntimeProducts` calls
`ConditionalPostLoad` later, outside that guard. Keep private admission,
rollback and revalidation. Keep `FAssetLiveLoadGuard` on worker and private
operations until scoped rejection replaces global counters. Never add a
PostLoad to graph preparation to satisfy a retired callback test.

`IndependentPreloadsOverlapAndMatchOwnerInMixedGraph` checks two distinct
packages. Keep the mixed graph values and owner affinity. Separate the
two-thread timing assertion from correctness. Keep the running-export
cancellation barrier. Existing deep-chain, diamond, cycle failure, partial
reload and blocked-sibling fixtures cover distinct risks. Extend them at
the relevant cutover instead of adding a second fixture suite.

Serializer review found a native cooked typed parameter sequence in
`DMaterial` including texture values, version-dependent authored fields in
`DMaterial` and `DStaticMesh`, and parent `ConditionalPostLoad` in
`DMaterialInstance`. Preserve parent ordering. Audit texture cache, material
shader and primitive PSO work before changing callback eligibility. Native
field coverage remains a Stage 1 check before pruning ambiguous imports.

### Stage 1 progress

Split archive admission from the scheduled export destination. The component
supplies a reserved package, validated bulk and an optional resident object
set. Scheduled construction binds only the component import map. Private graph
preparation retains separate admission and cleanup. The DAST codec no longer
constructs packages. Searches across Engine and Sandbox found no remaining
old entry points or policy consumers.

On 2026-12-28, the source changes in `5b2f33d2a`
passed `AssetPackageTests`, `PackageLinkerContractTests` and
`AssetPackageReloadTests` together on Win64-Debug-DurinEditor (MSVC).

On 2026-12-28, the source changes in `8077ca549` passed the same
three targets together on Win64-Debug-DurinEditor. The load context now
owns shared archive facts. The linker selects exact imports during schema
inspection. The runtime resolves redirects and builds edges from those
imports without reinterpreting the tables. New cases cover a corrupt target
behind a removed nested reference and a native hard reference with its
target present and absent. The two `FTextureCookedBaseStateTests.*` cases
also passed under `TextureTests`. The [cutover results](DASTv19AssetFormat.md#integration-results)
cover the final field ownership rules and independent Game loads.

### DAST v19 assessment

The [DAST plan](DASTv19AssetFormat.md) completed the format and content
switch. The scheduler receives admitted imports. Verified export ranges are available for Stage 3.
It never infers native ownership from an absent reflected declaration.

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
at the review revision. Treat performance effects as hypotheses until traced.

| Evidence | Consequence | Required change |
| --- | --- | --- |
| `AssetAsyncLoad.cpp` gives each root job a schedule. `Flush` extracts that job. `PackageRead.h` shares flights but repeats nodes, reverse edges and applying lists per root. | Two roots can disagree about progress and need residency rechecks and joins. | One execution table and event graph. Requests subscribe to outcomes. |
| `PackageRead.cpp` decrements parent counts in `Publish`. `NextComponent` searches for runnable cycles when leaves run out. | A slow deferred callback delays even unrelated construction in an importer. | Wait on specific milestones. Coordinate cycles at the relevant barrier. |
| `AssetRuntime.cpp` stores application state on the first component member. `ApplyComponent` reconstructs work around that member. `AssetPackageLinkerLoader.cpp` previously used a nullable import map to select a second recursive driver. | Suspension, rollback and dependency ownership change according to the caller. | Separate package execution, component commit and single-package serialization. |
| `ValidateLinker` filters retired fields, while `PrepareSummary` schedules resolvable imports. Native fields have explicit ownership. The former `FLinkerLoadOptions` spanned preparation and application. | Admission must remain the only source of required imports. A late target could not repair the prepared archive before `3a7deb6f1`. | Freeze archive facts at admission and classify references once with their evidence. |
| CoreDObject `ObjectLoading.cpp` lends one entire batch via `bBorrowed`. `SetSuspended` participates in admission. Only fresh singletons get export lanes. | Parallel eligibility, legal reentry and budget become coupled. Cycles, partial packages and deferred work can monopolize a frame. | Keep object access independent of queue state and publication. Give owner work resumable cursors too. |
| `PackageRead.cpp` decodes complete value trees before summary work and retains charges until publication or teardown. | Discovery can wait on unrelated payload work. Earlier construction can also increase memory pressure. | Use verified v19 ranges and measure charged and total memory. |

### Reference and ownership

The design reference is UE 5.8.2 CL 56702186 under `Engine/Source/Runtime`.
The scheduler review also checked UE 5.8.0 CL 53629095. Record the version
used for each comparison. Prefer symbols over version-specific lines. Use
`CoreUObject/Private/UObject/UObjectGlobals.cpp::LoadPackageInternal` and
`Engine/Private/StreamableManager.cpp` for caller boundaries. In
`CoreUObject/Private/Serialization/AsyncLoading2.cpp` follow
`FAsyncLoadingThread2::FindOrInsertPackage`, `FEventLoadNode2::DependsOn`,
`EventSpecs`, `WaitForAllDependenciesToReachState` and `FlushLoading`.
Trace the LinkerLoad branch through `ConditionalBeginProcessPackageExports`,
`ConditionalBeginResolveImports`, `Event_PreloadExports`,
`ConditionalBeginPostLoadPhase` and `Event_DeferredPostLoad`.
UE's extra import wait on ExportsSerialized applies to mixed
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

## Contract and test decisions

Use UE's package execution and dependency barriers as the reference. Durin
also promises private visibility, stable resident identities, content integrity
and safe failure. Preserve those guarantees across every cutover. A private
helper, callback sequence or test fixture alone does not establish a contract.

| Decision | Behavior and test disposition | Cutover |
| --- | --- | --- |
| Keep | Sync and async callers share package identity. A diamond shares work. Cancelling one consumer leaves the others intact. Keep targeted and nested flush, duplicate slots, partial success and delegate timing. | Stage 2 |
| Keep | Preserve peer identity in cycles, serialization before dependent PostLoad, exactly-once object callbacks, loading invisibility, GC safety, cleanup, retry and unchanged partial residents on failure. | Stages 2–4 |
| Replace | Drop assertions about job extraction, first-member ownership, SCC traversal order and batch suspension. Block B in A → B and check A's permitted progress and publication boundary. | Stages 2–4 |
| Narrow | Keep error equivalence, retry and cancellation in worker tests. Remove fixed export counts per slice, mandatory worker placement for eligible work and required overlap of independent exports. Keep required owner affinity. Use forced lanes only in focused concurrency fixtures. | Stage 5 |

Check actual callers before removal. If a production consumer appears, migrate
its required behavior in the same cutover. Record any new requirement and
its owner before retaining an exception. Update the owning runtime contract
and replacement tests with each deletion. Never mark a stage complete solely
because its former tests were removed.

### Scope limits

- Consume the verified package view from the [format plan](DASTv19AssetFormat.md).
  CoreDObject owns bounds, integrity and the archive. Engine resolves
  redirects and supplies resources. The scheduler owns demand, deadlines,
  prerequisite release and retention. Keep all wire parsing and migration
  rules outside it. Preserve read budgets and forward progress.
- Start with one active object operation per package. Independent packages
  may progress concurrently under existing safety rules. Keep partial restore
  on the owner. Defer per-object grants, read/write sets, conflict tracking
  and concurrent exports within one package until a measured bottleneck and
  a concrete safety case justify them.
- Protect publication and object lifetime. A failed load cannot publish a
  candidate, replace a resident, deliver success or leave work touching a
  retired object. Independent cache entries may survive if valid without the
  candidate. Do not require a general rollback system for derived work.

## Stage dependencies

The [DAST stages](DASTv19AssetFormat.md#implementation-stages) use the
existing component loader. Format acceptance never waits for the replacement
scheduler. The following gates supersede strict numeric order for Stages 1–3.

| Loading work | Entry condition | Exit condition |
| --- | --- | --- |
| Stage 1 implementation | Stage 0 complete | Existing archive, import selection and driver removal checks passed at `8077ca549`. |
| Stage 2 shared scheduling | Stage 1 implementation and DAST Stage 1 interface freeze | Pass Stage 2 with conservative component barriers. Keep byte decoding inside CoreDObject. |
| Stage 1 final acceptance | DAST Stage 4 landed | Reuse applicable v19 results, verify the top-level retired and native cases and Win64 Game loads. |
| Stage 3 milestone release | Stage 2 and Stage 1 final acceptance both passed | Consume verified v19 prerequisites for authored and cooked execution. Pass dependency, cycle and failure tests on the integrated revision. |
| Stages 4–6 | Each preceding loading stage passed | Reuse unchanged coverage and qualify the integrated loader. |

If Stage 2 lands first, validate the v19 cutover against that scheduler.
If the format lands first, run Stage 2 against v19. Keep one writer per
checkout. Recheck shared inputs after either integration. No temporary
format adapter or dual scheduler is a prerequisite.

## Implementation Stages

Keep one production driver at each cutover. Land the replacement and remove displaced state, adapters and tests
of obsolete internals together. Update the owning contracts in that change.
Use the [build](../Agents/BuildAndRun.md) and [test](../Agents/Testing.md)
workflows, recording revision, configuration, inputs and results per gate.
Search Engine and Sandbox source and tests for every changed shared symbol.
Build and test all affected consumers. Require an all build for unbounded
CoreDObject ABI or graph changes.

### Stage 0: Audit package contracts and callers

- [x] Compare current callers, UE mechanisms and Durin guarantees. Identify
  obsolete policy assertions and the failure coverage to preserve.
- [x] Trace ordinary, streamable, cooked, map and reload entry points. Map
  all direct codec loads to replacement tests and identify live guard users.
- [x] Identify ordering and side-effect risks. Carry the remaining native
  field audit and fault injection into their owning implementation stages.

### Stage 1: Give the linker a single contract

- [x] Split immutable preparation facts from object destinations. Remove
  mode inference through nullable callbacks and import pointers.
- [x] Derive archive purpose, filtering, platform, profile and versions once for all
  phases. Keep reload and private restore destinations explicit. Audit native
  fields and implicit preload before reducing dependency edges.
- [x] Let the reader and linker derive required imports once from existing
  tables, schema and native reads. Give the scheduler resolved edges only.
  Preserve cooked dependencies and skip removed reflected uses.
  Native tags retain their own imports without a second serialization pass.
- [x] Move byte-backed test loads onto the production event path or isolated
  linker fixtures according to intent. Delete the recursive live driver and
  its skeleton callbacks after migrating callers. Private restore uses the same
  operations with explicit sources, no implicit live resolution, separate
  admission and rollback. Preserve cook inspection without construction.
- [x] After [DAST Stage 4](DASTv19AssetFormat.md#stage-4-switch-the-repository-and-retire-v18),
  record applicable AssetPackageTests, PackageLinkerContractTests, reload
  and Win64 Game sync and async evidence. Verify defaults, unknown versions,
  redirects and missing required targets. A retired reflected reference
  cannot require an absent or corrupt target. A native reference of the
  same spelling must bind or fail. Replace the old ambiguous-tag test with
  these distinct cases. Reuse matching results from the format plan.

### Stage 2: Move execution and flush to the shared scheduler

Start after the [interface freeze](DASTv19AssetFormat.md#stage-1-prove-the-v19-reader-and-writer-contract)
and Stage 1 implementation. Final format qualification is independent.

- [ ] Before cutover, verify existing claims, reservations, pins, GC barriers
  and owner-thread rules still protect every operation. Keep private objects
  hidden from lookup, save, edit and unload. Drain work before reclaiming
  its storage. Retain the current safe execution restrictions until Stage 4.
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
  with conservative publication prerequisites until Stage 3. Transfer
  cycle discovery to the shared graph before removing per-root traversal.
  Gate on shared-read cancellation, single-worker nested flush,
  saturated queues, shutdown and retry. Two overlapping roots must issue
  one execution per shared package. Flushing one cannot run unrelated
  callbacks, advance the delegate clock or strand another consumer.

### Stage 3: Release imports at the correct milestone

Requires Stage 2 and Stage 1 final acceptance on v19.

- [ ] Consume the admitted export prerequisites directly. Map identity uses
  to creation readiness and value reads to serialization readiness. Respect
  Outer and class prerequisites. Keep registry predictions separate. Verify
  that a removed field cannot block the importer and a required native read
  cannot observe an unfinished target. Enforce range lifetime across yields.

- [ ] Implement the event table above. Replace unpublished parent counts,
  idle-time root searches and first-member state with execution-local
  dependencies and cycle-aware barrier release. Remove `FPackageLoadGraph`,
  `FPackageApplication` and `ApplyComponent` as execution drivers. Reuse a
  low-link algorithm only where needed for cyclic membership.
- [ ] Bind pinned private peers in the existing loading context. Replace arbitrary
  recursive package loads with exact export readiness. For synchronous native
  preload, fulfill known prerequisites before entry or perform guarded,
  same-owner export preload with in-progress detection. Never resume halfway
  through an ordinary C++ serializer or block a worker on its own queue.
- [ ] Gate on the A → B and A ↔ B → C traces above, shared cycles entered
  from opposite roots, long chains and independent siblings. Inject failure
  at each milestone. Fail dependent unpublished work with original cause,
  retain committed dependencies, detach annotations and reclaim claims,
  pins, resources and charges. A fresh request must succeed.

### Stage 4: Simplify object access and lifetime

- [ ] Keep ownership, visibility and GC rules in CoreDObject. Make scoped
  loading access depend on the active operation and pinned objects. Remove
  suspension as an admission test and retire batch-wide borrowing when its
  users migrate. Preserve class eligibility and owner-only operations.
- [ ] Keep partial restore on the owner and preserve resident identities.
  Check the original main and bulk generations before mutation. Reject
  unsupported changes before writes. Do not introduce a general delta layer.
- [ ] Force GC and cancellation at safe boundaries. Verify a failed restore
  leaves the original hierarchy, references and bulk registrations intact.
  Check that claims and pins survive yields and are released after draining.
  Run lifetime, collection, reload and package tests.

### Stage 5: Budget owner work and isolate publication effects

- [ ] Separate detached immutable decode and validation from live linker
  application in startup traces. Use worker lanes where safe and beneficial.
  Preserve affinity for reflection registration, construction, serializers
  and publication. Split long publication steps only while unpublished and
  pinned, preserving cyclic group completion, rollback and same-path retry
  with GC deferred. Report owner time separately from World registration.
- [ ] Trace owner stalls before changing scheduling. Pass the host deadline
  through dispatch and check it between safe operations, including cyclic
  and partial loads. Remove fixed export slicing. Preserve forward progress
  and fairness. Report indivisible callbacks separately from queue delay.
  Require measured benefit before adding another execution path.
- [ ] Audit texture caching, material initialization, PSO precaching,
  render submissions and editor hooks. Keep candidate-dependent work pinned
  until safe or cancel and drain it. Deliver visible publication notifications
  only after commit. Allow independent valid cache work to finish.
- [ ] Recheck generations after reentrant work. Finish fallible preparation
  before the non-yielding commit. Observer failure cannot undo residency.
  Test stale and cancelled groups, safe yields, exactly-once callbacks,
  nested flush, circular notification rejection and retry with the source
  World still usable. Check for leaked candidate references and premature
  success notifications instead of requiring empty caches.

### Stage 6: Remove obsolete contracts and qualify the result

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
- [ ] Hand off validated loading behavior to scene activation. Keep Bistro
  performance qualification in the earlier plan.

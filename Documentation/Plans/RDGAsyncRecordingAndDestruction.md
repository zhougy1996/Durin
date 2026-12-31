# RDG Asynchronous Recording and Destruction Plan

Summary: Allow audited pass recorders to outlive Execute while retaining pool entries, ordered RHI replay and safe graph destruction.

Last reviewed: 2026-12-31

Status: Active
Completed:

## Current Status

Stage 0 is complete. Start Stage 1 with the recording and destruction
ownership audit. Recording still joins before Execute returns and graph
destruction remains synchronous. No performance gain has been established.

Stage 0 evidence on Windows at base `4bf0c1fb67` with the pool changes in
this plan's Stage 0 commit: `RendererRDGAllocatorTests` passed on
`Win64-Debug-DurinEditor` using the CPU test RHI. The test target covers
extraction, alias fallback, budget pressure and recording references that
outlive pool release. No GPU execution policy changed.

Stage 0 follow-up at base `b4607bf002` with the intrusive ownership changes:
the Win64 Debug editor preset built `all`. CoreConcurrencyTests,
DerivedDataCacheTests, RHICommandListTests, RenderContractTests,
RendererRDGAllocatorTests and SandboxGameplayTests passed. The RHI target
passed again after making a test's raw pointer conversion explicit.
The other five selections had unchanged inputs. Native Metal and timing
qualification remain open.

Stage 0 pool migration at base `87bb660539` with this change moved
allocation scheduling into RenderCore. On `Win64-Debug-DurinEditor`,
RendererRDGAllocatorTests, RenderContractTests, EditorGridVulkanTests,
VolumetricCloudVulkanTests and GBufferQualificationTests passed. The
allocator fixture now links without Renderer. The GPU runs establish
correctness only. Metal and timing comparisons remain open.

## Goal

Overlap CPU recording and graph disposal with subsequent render work.
Keep the single setup barrier from [RDG Dependency Simplification](RDGDependencySimplification.md)
and the pass interfaces from [Render Pass Authoring Refactor](RenderPassAuthoringRefactor.md).
Those plans retain their own backend gates. Keep queue selection, shader
output, validation, frame lag and the GPU lifetime model fixed for comparison.
Measure small-pass grouping separately after isolating these changes.

## Design and ownership

UE 5.8 reference points are `RenderCore/Private/RenderGraphBuilder.cpp`
(`SetupParallelExecute`, pass task selection, `FAsyncDeleter` and builder
destruction), `RenderGraphResourcePool.cpp`, `RenderTargetPool.cpp` and
`Renderer/Private/RendererScene.cpp` (scene teardown). Adopt the separation
between awaited tasks, asynchronous tasks and ordered destruction. Keep
Durin's single owner for graph storage.

| Boundary | Required guarantee | Owner |
| --- | --- | --- |
| Setup ends | Sizes, pass inputs and graph topology are frozen before recording | RenderCore and input producers |
| Execute returns | Immediate work and all callbacks with observable CPU results have completed. Extractions and queries are usable | RenderCore |
| A list becomes ready | Its writer finished or cancelled. Consumers observe readiness in submission order | RHI |
| Recording ends | Every writer, child recorder and cleanup touching graph bindings has finished | RenderCore |
| Builder leaves scope | Synchronous observers have finished. Remaining storage has one owner until the last reader exits | RenderCore |
| Destruction ends | Callback captures, blackboard and arena objects have actually been released | RenderCore |
| GPU retires | Recorded resources survive replay and device use independently of graph storage | RHI and backend |

Use three effective modes. Inline records on the caller. Await uses workers
and joins before return. Async permits only proven independent recorders to
continue. A mixed group inherits its strictest member. Queue eligibility,
an owned list and an invocable callback signature alone cannot establish
that a callback may escape. No caller-supplied workload estimates.

Use a completion event per escaping graph. Seal it once all producers have
registered, including cancellation paths. Graph B may finish recording
before A. Delete B depends on recording B and delete A, without ordering
their recording bodies. A ready-first pipe alone cannot enforce that order.
Keep the tail in RenderCore with one render-thread publisher. Use explicit
task prerequisites and release storage inside the task before completion.
Never wait under a lock or let a worker require the blocked render thread.

## Implementation Stages

### Stage 0: Give recording scopes ownership of pooled resources

- [x] Replace pool borrower pointers and destructor scans with counted
  texture and buffer entries. Keep pool mutation on the render thread.
- [x] Use Core's thread-safe `FRefCountedObject` and `TRefCountPtr` for pool
  entries. Restrict the uniqueness check to the render-thread acquisition
  path and keep recording completion independent of the count.
- [x] Move the pool to RenderCore. Schedule pooled and aliased intervals
  with one rule and discard scheduling state before returning. Protect
  entries during budget eviction without persistent graph identifiers.
- [x] Distinguish graph reservation from RHI references. Permit reuse in
  one batch only for compatible ordered intervals. Protect active entries
  from eviction and remove extracted entries from future lookup.
- [x] Exercise overlapping scopes, worker release, reuse while an old RHI
  handle lives, and final release after the allocator has gone away.
  Record the contract in [renderer resource lifetimes](../Runtime/Rendering/Pipeline/RendererFramePreparation.md#resource-lifetime-classes).

### Stage 1: Establish recording and destruction eligibility

Depends on Stage 0. Keep end-of-Execute behavior unchanged in this stage.

- [ ] Inventory scene, hit proxy, environment lighting and test graphs.
  Classify captured views, scene references, timing queries, CPU readbacks,
  upload payloads, uniform references, callbacks, blackboard and arena
  destructors by last use and thread affinity. Include culled passes.
- [ ] Resolve the first eligible pass family from this inventory. Prefer
  a screen draw with value-owned arguments. Record the decision and the
  exact reason each other family must await. Audit all custom allocators
  before allowing their reservations to escape.
- [ ] Separate the permission to record after return from permission to
  destroy on a worker. Make unaudited external callbacks await. Keep
  thread-affine cleanup on its owner. Reject an escaping recorder if it
  could need such cleanup before completion.
- [ ] Cover inline, missing workers, abandoned builders, whole-view timing,
  partial launch and capture. Verify current CPU results, reverse arena
  destruction and exactly-once capture release before enabling overlap.

### Stage 2: Introduce ordered graph destruction with awaited recording

Depends on Stage 1. Isolate destruction cost before changing return timing.

- [ ] Move eligible `FState` from the builder destructor after final queries.
  Retain `CloudPasses.Finish`, `IsPassCulled` and `Capture` after Execute.
  Leave abandoned graphs synchronous and join setup before releasing them.
- [ ] Introduce one ordered delete tail. Initially recording is already
  complete. Reset the captured owner inside the task. Keep borrowed inputs
  valid until that reset, or move dependent cleanup earlier.
- [ ] Drain before the earliest invalidation in scene release, device
  resource release, rendering-thread shutdown and module unloading. Audit
  flush callers and wait only where the lifetime requires it. Stop new
  submissions before the final drain and flush deferred RHI deletes after it.
- [ ] Force delayed destruction and verify teardown, scheduler fallback,
  cleanup completion and bounded retention. Compare Await with synchronous
  and asynchronous disposal. Keep synchronous disposal available for
  awaited graphs if the comparison shows no benefit.

### Stage 3: Preserve bindings and hand unfinished lists to RHI

Depends on Stage 2. Establish lifetime safety with delayed test writers first.

- [ ] Split `RDGExecution.cpp` cleanup into immediate publication and
  recording-dependent release. Move the allocation scope and any borrowed
  transition or binding storage out of stack locals before allowing escape.
  Keep resource pointers, views, uniforms and alias roots stable until
  the last reader. Release pool reservations promptly after recording.
- [ ] Audit `RecordOwnedPassCommands`, nested raster ranges, graph tracing
  and diagnostics for stack or builder captures. Keep graph end markers
  ordered after their final pass. Publish extraction handles on return
  without clearing bindings still used by workers.
- [ ] Reuse `CreateRecording`, owner/writer pairing, `DispatchEvent` and
  `QueueCommandList(FOwner)`. Verify finish, cancel, discard and nested
  failure paths all resolve readiness once. Prevent early replay and
  preserve commands before and after a delayed list.
- [ ] Test two graphs completing out of order, an occupied pool under
  pressure, and builder destruction before writer completion. Verify
  replay after cleanup and that a waiting consumer cannot starve the writer.

### Stage 4: Enable selective asynchronous recording

Depends on Stage 3. Start with the audited family selected in Stage 1.

- [ ] Partition worker tasks into awaited and escaping sets. Retain the
  existing join guard until ownership transfers successfully. Register
  nested work before sealing completion. Do not join the escaping set on
  normal return or serialize independent graphs through a global wait.
- [ ] Keep HZB validity publication, visibility statistics, upload finalizers
  and callbacks writing caller memory awaited until independently proven
  safe. Check mixed immediate and owned lists, culling and queue transitions.
- [ ] Connect each graph completion to Stage 2 disposal. Bound outstanding
  graph storage with backpressure on the oldest outstanding work. Select
  the limit from measured retention and worker progress under load.
- [ ] Use a controlled gate to prove Execute returns with a writer active,
  a later graph progresses, and cleanup never overtakes recording. Verify
  stable extraction, capture and shutdown during scene replacement.

### Stage 5: Qualify correctness and choose production defaults

Depends on Stage 4. Keep evidence for each independent change.

- [ ] Follow the [build](../Agents/BuildAndRun.md) and [test](../Agents/Testing.md)
  workflows. Cover RenderCore recording, RHI ordering, renderer allocation
  and affected consumers. Compare Vulkan and Metal results for raster,
  compute, readback, aliasing and split views because both backends consume
  delayed lists. Record missing native coverage explicitly.
- [ ] Compare the same revision and scene with Inline, Await, Await plus
  worker disposal, and selective Async. Keep viewport, driver, worker count,
  validation and warmup fixed. Alternate runs using headless Tracy capture
  with a visible Sandbox viewport. Check Debug responsiveness and Release
  overhead. Include static, moving camera and resource-pressure workloads.
- [ ] Record frame median and P95, render-thread joins, time to first replay,
  recording tail, destruction cost, outstanding graphs, retained pool bytes,
  misses and teardown latency. Check unchanged images and readbacks. Require
  repeatable improvement beyond baseline variation before enabling each
  optional policy by default. Fall back to Await if progress or retention
  regresses. Drain in-flight work before changing mode.
- [ ] Record tested revisions, commands, conditions and artifact locations.
  Apply [performance guidance](../Development/Build/RenderingPerformanceBaseline.md)
  and [result reuse](../Agents/Testing.md#choose-execution). Update
  [graph execution](../Runtime/Rendering/Pipeline/RenderGraphExecution.md),
  [authoring](../Runtime/Rendering/Pipeline/RenderGraph.md) and
  [RHI execution](../Runtime/Rendering/RHI/RHICommandExecution.md) as
  each contract lands. Remove temporary probes before closing the plan.

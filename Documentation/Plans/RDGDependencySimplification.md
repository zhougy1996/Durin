# RDG Dependency Simplification Plan

Summary: Remove CPU recording dependencies by validating HZB results after graph execution, move scene and mesh preparation to their owners, and retain one RDG setup barrier before compilation.

Last reviewed: 2026-12-30

Status: Active
Completed:

## Current Status

Stages 1 through 4 are complete. Stage 5 has Windows Vulkan correctness
coverage and diagnostic performance comparisons. Native Metal execution
and exclusive-host timing acceptance remain open. This plan
supersedes the CPU recording edge introduced by
[Render Pass Authoring Refactor](RenderPassAuthoringRefactor.md).
Keep that plan's historical evidence and outstanding backend gates separate.

### Windows correctness refresh (2026-12-30)

Tested `9a4e0ed962` plus the fixture and Renderer export changes in this
commit on GTX 1060 6 GB, driver 582.66, Vulkan 1.4.312. Performance
acceptance was deferred. Native Metal still requires a Mac.

- `Win64-Debug-DurinEditor` built `all` (`Build/rdg-all.log`). With
  `DURIN_MESH_DRAW_RECORDING=auto`, 28 of 29 targets passed in
  `Build/rdg-auto.xml`. The selection was the 27 targets in
  [Stage 6](RenderPassAuthoringRefactor.md#stage-6-evidence-2026-12-30)
  plus `RHICommandListTests` and `VulkanRHIIntegrationTests`.
  The GBuffer fixture attempted to restart asset compilation after terminal
  shutdown. Only that fixture changed before its passing rerun
  (`Build/rdg-gbuffer.xml`), so the other 28 results still apply.
- Both `serial` and `parallel` passed the eight Stage 6 override targets plus
  `EditorRenderingTests` and `GBufferQualificationTests`
  (`Build/rdg-serial.xml`, `Build/rdg-parallel.xml`). These are target-level
  results. Queue coverage depends on the device and selected Vulkan policy.
- `Win64-Release-DurinEditor` with Tracy off and auto recording passed
  `GBufferQualificationTests` and `GrayboxSceneQualificationTests`
  (`Build/rdg-release.xml`).
- The fixture shares one scene lifetime across attachment, HZB and lighting
  checks. With consecutive submissions, the stationary camera reuses a
  completed result and the moved camera rejects it. A separate missing
  submission tests the sequence gap. The fixture no longer blocks draw
  recording on a later pass, which could deadlock inline fallback.
  Stage 1 retains the overlap observation.

### Stage 1 evidence (2026-12-30)

Validated the changes on parent `b5a547ecd` with Engine tree
`01c84e199cfbb23cbb69cc6cc5bd9f903adde49b`. On
`Win64-Debug-DurinEditor`, `RenderContractTests`, `GBufferQualificationTests`,
`SceneRenderQualificationTests` and `RHICommandListTests` passed together.

- A temporary assertion confirmed the parallel branch ran on this host.
  The copy entered flight while a task event held the draw ranges. The
  16×16 depth case produced an occluded result on the next view only
  after successful publication and GPU completion.
- The same path discarded empty, incomplete and failed view or family
  results. Pending and abandoned requests, invalidation, a sequence gap,
  camera movement, three occupied slots and reuse after cancellation
  were exercised. Only the test forces GPU completion.
- Without a scheduler the buffer helper preserved transfer access, offset
  and size and surfaced backend failure. Production HZB no longer uses
  `AddRecordingDependency`. Stage 2 removes the remaining RDG mechanism.

### Stage 2 evidence (2026-12-30)

Validated parent `a56653b82` plus Engine tree
`ae29d5ceebfb1d9b5056020d10ef8e83a3385a5f` on `Win64-Debug-DurinEditor`.

- `RenderContractTests`, `RDGQualificationTests` and
  `GBufferQualificationTests` passed together. The dispatch test gates
  preparation with a task event and checks results after execution. It
  covers reversed range completion, serial replay, empty ranges and
  rejection of a parallel group. Explicit edge validation and retention
  remain covered by the ordinary pass dependency tests.
- Reran `GBufferQualificationTests` successfully after changing only its
  fixture to use transient depth. The readback chain retained the draw,
  culled an unrelated pass and preserved the Stage 1 visibility checks.
- Audited Engine and Sandbox sources and tests plus runtime documentation.
  No cross-pass CPU recording API, producer list, mesh producer handle
  or declaration-based writer lookup remains. The recorder retains task
  handles for capacity control and lifetime joins.

### Stage 3 evidence (2026-12-30)

Validated parent `f76a91ce8` plus Engine tree
`32070cc87adb0ce079ee9bd6e628adf70bfd0b17` on `Win64-Debug-DurinEditor`.
All nine targets passed in one run. They were `RendererSceneContractTests`,
`RendererSceneTests`, `StaticMeshRenderPreparationVulkanTests`,
`SceneRenderQualificationTests`, `DirectionalShadowBaselineVulkanTests`,
`WaterBodiesDemoSceneTests`, `SkyBoxIntegrationTests`,
`EditorRenderingTests` and `GBufferQualificationTests`.

- An independent recorder observed the pending mesh setup and its draw
  bound before releasing generation. The pass set drained the chain on
  normal execution and destruction without execution.
- Two 320×360 views produced byte-identical results in five attachments
  with direct IDs and serial, auto and parallel indirect-enabled runs.
  A temporary capture assertion confirmed the GBuffer GPU culling pass
  appeared only with indirect draws enabled on this host.
- Audited Engine and Sandbox callers, including split views, cascades,
  water, capture and picking. Renderer has no RDG setup registrations.
  Direct uploads consume the task before sizing. Deferred batches retain
  it through the first merge read. Remaining pass tasks drain before
  GPUScene registration or owner release.
- Stage 5 used a separate checkout of the verified baseline commit
  `0fbc07420e3f1c57a2b7de1886683f0a10b509ca`. See the Stage 5 receipt below.

### Stage 4 evidence (2026-12-30)

Validated parent `f6b20d871` plus Engine tree
`8827591d40fb83a926edb563514900ee02b2ac05` on `Win64-Debug-DurinEditor`.
`RenderContractTests`, `RDGQualificationTests`, `RendererRDGAllocatorTests`
and `GBufferQualificationTests` passed together. A separate `all` build
passed for the workspace, including editor and Sandbox consumers.

- The builder stores one setup list. Compilation drains it before reading
  inputs. Destruction drains an abandoned builder before storage release.
  The Engine, Sandbox and runtime documentation audit found no remaining
  phase selection, per-phase lists or replacement global setup waits.
  Writer joins and declaration-order finalization are unchanged.
- `RDGTests.cpp` covers pipe order with discarded handles, prerequisite
  and inline behavior, mutation rejection, upload bytes and retained,
  culled and zero-group compute work. `RDGBufferTests.cpp` checks local
  capacity resolution, view ranges and abandoned graph storage lifetime.
  Capacity, payload and deferred count callbacks own their task results.

### Stage 5 evidence (2026-12-30)

Verified parent `e85f3b51b` plus Engine tree
`622131f16e8a084e6919f4035fba073cea89dca7`. The GBuffer fixture now
shares native backend selection with Graybox. The Vulkan-specific shadow
fixtures retain their existing platform selection. No timing probes remain
in tracked code.

- `Win64-Debug-DurinEditor` built `all`. Auto recording passed all 17
  targets in `Build/dep5/debug-auto.xml`. This includes the Stage 1–4
  target union, both Vulkan queue qualifications, Graybox and
  `VulkanRHIIntegrationTests`. The same nine scene, shadow, water,
  editor, capture and GBuffer targets passed under serial and parallel
  policy overrides (`debug-serial.xml` and `debug-parallel.xml`).
  `EditorGridVulkanTests` and `WaterZoneTests` also passed under all
  three policies (`overlay-*.xml`), for 19 distinct Debug targets.
  The GBuffer fixture also changes policy internally. The contract suite
  covers inline setup, range cancellation and abandoned graphs.
- After probe removal, Release passed both `GBufferQualificationTests`
  and `GrayboxSceneQualificationTests` (`Build/dep5/release-clean.xml`).
  The final diff and symbol audit across Engine, Sandbox, tests,
  diagnostics and runtime contracts found no retired API or substitute
  barrier. Historical documents retain the migration record.
- The [Vulkan comparison](../Development/Build/RenderingPerformanceBaselineReceipt20261230RDG.md)
  covers ten pairs of Release runs. It confirms recorder overlap and
  measures the extra copies on incomplete draws. Busy-host variance,
  especially under unpaced slot pressure, precludes a performance gate.
  Repeat on an exclusive lane with submission-to-poll timing.
- This host has no macOS runner. On macOS, build `all` and run the
  native GBuffer and Graybox fixtures plus `MetalShaderQualificationTests`.
  Confirm HZB readback, ordered mesh recording, culling and resource
  lifetime through real Metal command submission. Keep this plan active
  until these gates are supported by results.

## Goal

Let declared resource uses order GPU work. Let the owner of each CPU result
decide when it can be consumed and when its storage can be released. Preserve
conservative visibility, ordered mesh recording and safe graph abandonment.
Migrate Engine and Sandbox source, tests, diagnostics and active examples in
the stage that changes each interface. Delete displaced declarations, aliases,
forwarders and fallback switches in that stage. No compatibility layer.

## Design decisions

| Responsibility | Owner and boundary |
| --- | --- |
| Copy visibility results | RenderCore declares a retained buffer copy. RHI records the copy and owns its in-flight request state. |
| Trust a result | Renderer publishes a view's submission after recording and GPUScene registration. ViewState checks readiness, sequence and reuse eligibility on later frames. |
| Build cached mesh commands | Scene owns construction, ordered publication and the completion handle. |
| Sort and prepare instances | MeshPass owns the task chain. Direct ID construction and deferred batch merging wait at their respective first reads. |
| Prepare graph inputs | RDG joins graph-owned setup before compilation and drains abandoned work before storage release. |
| Record and submit | RDG retains normal pass and resource dependencies, range prerequisites, writer joins and ordered insertion. |

UE 5.8's traditional HZB tester enqueues a copy of the test output and checks
frame identity during visibility processing. Durin keeps its nonblocking
three-slot history and explicit protection against incomplete depth. UE has
both Compile and Execute joins. Durin can remove Execute after migrating its
current producers. No general CPU task scheduler, new post-execute callback
system, HZB algorithm change or RHI queue redesign is in scope.

## Implementation Stages

### Stage 1: Publish HZB validity after graph execution

**Dependency and outcome.** Start from the current mesh draw status and
view finalization path. Readback recording can overlap GBuffer recording.
A copied result becomes eligible only after the view proves its depth valid.

**Interface design**

```cpp
// RenderCore, RDGBufferTransfer.h
FRDGPassHandle AddEnqueueCopyPass(FRDGBuilder& Graph, FRHIEventNameView Name,
    FRHIGPUBufferReadback& Readback, FRDGBufferRef Source,
    uint32 NumBytes, uint32 Offset = 0);

// Renderer, SceneOcclusion.h
auto FHZBOcclusionTester::Submit(FRDGBuilder& Graph,
    FRHICommandListImmediate& Commands, const FGBufferGraphOutput& GBuffer,
    std::shared_ptr<FHZBBoundsBatch> Batch) -> std::shared_ptr<FOcclusionFeedback>;
```

**Migration**

- [x] In `RDGBufferTransfer.h` and `RDG.cpp`, accept `FRHICommandList&` in
  `EnqueueRDGBufferReadback`. Implement the buffer overload alongside the
  texture helper. Declare `RDGCopySource` and `Copy | NeverCull`. Preserve
  declared-access, byte interval, alignment and source-usage checks.
  Verify owned-list recording, request initialization and cancellation
  through the existing RHI command path. Keep mapping and polling on their
  supported threads.
- [x] In `SceneOcclusion.h/.cpp`, delete `AddOcclusionReadbackPass` and
  remove the MeshPass argument and producer check. Keep depth and candidate
  eligibility checks. Check limits and kernel readiness before reserving a
  slot. Return an empty submission when preparation fails. Once scheduled,
  copy the results without reading any other recorder's CPU state.
- [x] In `ViewInfo.h`, `SceneRenderer.cpp` and `SceneRenderPipeline.cpp`,
  hold the exact submitted request through recording. Initialize
  `FOcclusionFeedback::bValid` to false. Publish on the render thread after
  successful graph execution and GPUScene registration, before the next
  visibility snapshot. Require view success and `EMeshDrawStatus::Complete`.
  Never revalidate an invalidated or superseded submission. Clear the
  per-view pending reference on success and abandonment.
- [x] Keep the slot owner alive through GPU completion. An invalid in-flight
  slot remains occupied. A missing or invalid sequence breaks history reuse.
  Preserve camera, age, primitive-ID, intervening-batch and readback-size
  checks in `MapResults`. A valid result must still be ready before mapping.
  Accept an extra copy on an empty or incomplete draw discovered after setup.
- [x] Update [occlusion history](../Runtime/Rendering/Scene/PersistentViewState.md#main-view-occlusion-history)
  and [GBuffer](../Runtime/Rendering/Pipeline/GBuffer.md) with the new
  publication boundary.

**Acceptance**

- [x] Run `RenderContractTests`, `GBufferQualificationTests` and
  `SceneRenderQualificationTests`. Replace the old expectation that an
  incomplete draw prevents the copy. Delay a GBuffer range with a task
  event and demonstrate that the independent copy can record first when
  workers are available. Check ordered GPU results and inline fallback.
- [x] Verify complete depth can occlude once ready. Pending, empty,
  incomplete, abandoned, failed and invalidated submissions must never hide
  a primitive. Exercise three busy slots, a sequence gap, camera changes
  and reclamation after completion. No render-thread GPU wait is introduced.

### Stage 2: Delete cross-pass CPU recording dependencies

**Dependency and outcome.** Stage 1 removes the last production consumer.
The recorder can schedule independent lists without resolving writer IDs.

**Interface design.** Delete `FRDGBuilder::AddRecordingDependency`. Keep
`AddPassDependency` for graph ordering and retention. Pass declarations
supply GPU hazards. `FRDGDispatchPassBuilder::AddPrerequisite` continues to
gate range tasks. None of these APIs substitutes for the removed CPU edge.

**Migration**

- [x] Remove `RecordingProducers` from `RDGPass.h`, its initialization and
  registration in `RDG.cpp`, and its recursive retention in `RDGCompile.cpp`.
  Keep handle validation for ordinary explicit dependencies.
- [x] In `RDGExecution.cpp`, remove `FindInputs`, `WaitForInputs`, task
  lookup by declaration and the corresponding launch prerequisites. Store
  task handles directly where the declaration ID served only that lookup.
  Keep writer limits, joins, cancellation cleanup and ordered submission.
- [x] Delete `FParallelMeshDrawCommandPass::Producer` and its assignment in
  `AddPreparedMeshPass`. Keep the returned RDG handle and mesh-owned draw
  status. Migrate tests and [graph execution](../Runtime/Rendering/Pipeline/RenderGraphExecution.md#compilation-and-ordering)
  plus [parallel recording](../Runtime/Rendering/Pipeline/RenderGraph.md#parallel-raster-recording)
  examples. Use explicit test task gates for genuine task inputs.

**Acceptance**

- [x] Audit both projects and active documentation for removed symbols and
  equivalent replacement edges. The HZB resource chain alone retains the
  required producers. Unrelated dead passes are culled.
- [x] Run `RenderContractTests`, `RDGQualificationTests` and
  `GBufferQualificationTests`. Cover reversed worker completion, empty
  ranges, rejected parallel groups, serial replay and unchanged ordinary
  dependency validation. Preserve the Stage 1 visibility guarantees.

### Stage 3: Move scene and mesh setup to the data owners

**Dependency and outcome.** After Stage 2, Scene and MeshPass own their
task chains. Independent recording can proceed while unrelated setup runs.
Take the Stage 5 baseline before changing the relevant code, or use the
recorded baseline revision in a separate checkout.

**Interface design**

| Owner | Entry point and first consumer |
| --- | --- |
| `FScene` | Launch the cache build through `Tasks::Launch`, return its completion handle and retain `WaitForCacheMeshDrawCommandsTask()` for readers, mutation and teardown. |
| `FParallelMeshDrawCommandPass` | Chain `DispatchInstanceSetup` after sorting and generation. Keep the final handle on the pass. `GetMaxNumDraws()` must remain nonblocking. |
| `FInstanceCullingContext` | Direct IDs wait before upload sizing. Deferred batches carry the setup handle to `MergeBatches()` before it reads sizes, offsets or bytes. |
| `FMeshDrawCommandPassSet` | Provide `WaitForPendingSetupTasks()` for outstanding work at owner teardown and early exits. Drain before releasing any borrowed inputs. |

**Migration**

- [x] In `StaticMeshRenderer.cpp`, `Scene.cpp`, cached-command publication
  and visibility tasks, remove graph registration and graph arguments used
  only for scheduling. Keep parallel range construction followed by ordered
  slot and relevance publication on the same completion chain.
- [x] In `MeshDrawCommandInstancing.cpp`, `MeshPassProcessor.h` and the pass
  set, replace `Graph.AddSetupTask` with an owner-held task depending on the
  prior setup handle. Retain graph identity checks for culling resources,
  single-build validation and synchronous fallback without a scheduler.
- [x] Audit `InstanceCulling.cpp`, `MeshDrawCommandSubmission.cpp` and
  `SceneRenderPipeline.cpp`. Preserve local waits at the first actual data
  reads. The parent dispatch reads compacted counts and bucket boundaries
  before launching children. A range prerequisite alone cannot protect
  those reads. Keep them behind completed setup. Leave speculative range
  splitting outside this plan.
- [x] Cover main and split views, cascades, water, six-face environment
  capture and HitProxy. Drain outstanding tasks before GPUScene registration
  or release can invalidate borrowed submission data, collectors, cached
  commands or graph storage. Cover skipped passes and all early returns.
  Prefer scoped ownership and destruction order over repeated manual joins.
  Do not introduce a family-wide wait before recording.
- [x] Update [frame preparation](../Runtime/Rendering/Pipeline/RendererFramePreparation.md)
  and [instance culling](../Runtime/Rendering/Scene/GPUScene.md#instance-culling-contexts).

**Acceptance**

- [x] No Renderer production task uses a graph wait point for cache or
  mesh work. With an unused setup task held by an event, an independent
  pass records before the event is released. Dependent upload and draw
  readers see finalized inputs. Prove teardown drains even on abandonment.
- [x] Run `RendererSceneContractTests`, `RendererSceneTests`,
  `StaticMeshRenderPreparationVulkanTests`, `SceneRenderQualificationTests`,
  `DirectionalShadowBaselineVulkanTests`, `WaterBodiesDemoSceneTests`,
  `SkyBoxIntegrationTests` and `EditorRenderingTests`. Verify direct and
  deferred IDs, compaction, fallback, ordered draws, cache invalidation,
  picking IDs and multi-view resource lifetimes.

### Stage 4: Collapse RDG setup to a single compile barrier

**Dependency and outcome.** Stage 3 proves resource and execution consumers
have local synchronization. Graph setup now has one completion deadline.
Recheck the workspace for new producers before removing either phase.

**Interface design**

```cpp
// Canonical overload. Convenience forms omit the pipe or prerequisites.
Tasks::FTask AddSetupTask(TMoveOnlyFunction<void()> Task, Tasks::FPipe* Pipe,
    std::span<const Tasks::FTask> Prerequisites,
    Tasks::ETaskPriority Priority = Tasks::ETaskPriority::Normal,
    bool bCondition = true);

// Private builder operation.
void WaitForSetupTasks();
```

**Migration**

- [x] Remove `ERDGSetupTaskWaitPoint` and every wait-point parameter from
  `RDG.h` and `RDG.cpp`. Keep move-only callbacks, pipes, priorities,
  prerequisites, the setup mutation guard and inline execution semantics.
  Replace the three task arrays in `RDGBuilderInternal.h` with `SetupTasks`.
- [x] Join once before compilation reads inputs in `RDGCompile.cpp`.
  Remove the Resources join before buffer finalizers and the Execute join
  in `RDGExecution.cpp`. Drain abandoned work in the builder destructor
  in `RDGParameters.cpp` before the blackboard and arena are destroyed.
- [x] Migrate dynamic capacity, upload, execution and deferred compute tests
  in `RDGTests.cpp`. Use graph setup for compile inputs. For truly local
  data, let the capacity or upload owner retain and wait on its own task.
  Keep finalizers ordered and evaluate deferred group counts only for
  retained passes. Update [CPU setup tasks](../Runtime/Rendering/Pipeline/RenderGraph.md#cpu-setup-tasks)
  and [graph execution](../Runtime/Rendering/Pipeline/RenderGraphExecution.md).

**Acceptance**

- [x] Run `RenderContractTests`, `RDGQualificationTests`,
  `RendererRDGAllocatorTests` and `GBufferQualificationTests`. Verify
  prerequisite and pipe order, disabled scheduling, forbidden graph mutation,
  discarded handles, abandoned graphs, buffer sizes, upload bytes and
  zero-group dispatch. No graph-wide join occurs between compilation and
  recording. Writer joins remain intact.
- [x] Audit Engine, Sandbox and active documentation for the enum, overloads,
  phase arrays, old waits and substitute global barriers. No user-selectable
  compatibility mode remains.

### Stage 5: Qualify scheduling and rendering across backends

**Dependency and outcome.** Stages 1 through 4 are integrated. Establish
correctness and measure where waiting now occurs on the final code.

**Observation interface.** Use existing task, RDG, Renderer and RHI traces,
pass captures, checked readbacks and the `DURIN_MESH_DRAW_RECORDING` modes.
Keep temporary timing probes and generated reports outside shipped APIs.

**Migration and evidence**

- [x] Follow the [build](../Agents/BuildAndRun.md) and
  [test](../Agents/Testing.md) workflows. The public RenderCore header and
  exported signature changes affect consumers beyond the test binaries.
  Cover the editor, LevelEditor and Sandbox with an `all` build. Combine
  affected native targets separately. Reuse applicable stage results under
  the [result reuse policy](../Agents/Testing.md#choose-execution).
- [x] On Win64 Vulkan, cover the preceding targets plus
  `VulkanQueueQualificationTests`, `VulkanAsyncComputeQualificationTests`
  and `GrayboxSceneQualificationTests`. Exercise the changed RDG copy path.
- [ ] On macOS, build the affected consumers and run native Metal
  buffer readback, mesh recording and
  culling coverage, including applicable `MetalShaderQualificationTests`.
  Exercise the changed RDG copy path on Metal. A shader-only result
  cannot establish command-list lifetime correctness. Record unavailable
  host coverage as pending.
- [x] Compare `0fbc07420` and the final revision with identical hardware,
  preset, scheduler width, scene, resolution, camera path, warmup and sample
  count. Include a stable occlusion-heavy view, rapid camera changes and
  split views. Record median and tail render-thread time, setup and merge
  waits, independent recorder overlap, copies from invalid submissions and
  slot pressure. Store raw samples under ignored `Build/` or retrievable CI
  artifacts. Record sample locations, settings, variation and conclusions
  here. Investigate repeatable regressions before closing the stage.

**Acceptance**

- [ ] Compare serial, auto and supported parallel recording on empty,
  compacted and multi-range scenes. Verify GBuffer attachments, visibility,
  sky depth, transparency, shadows, water, picking and capture results.
  Exercise inline fallback and cancellation. No stale occlusion, premature
  resource reuse or lost draw order is permitted.
- [x] Traces show no GBuffer-to-readback CPU join and no Resources or
  Execute setup barrier. Attribute remaining waits to compilation, actual
  data consumers or teardown. Report observed performance without assuming
  a speedup.

## Final acceptance

- [ ] All five stages have evidence for the final relevant inputs. Record
  tested revisions, target selections, settings, reused evidence and
  outstanding exceptions in Current Status. Keep the plan active while
  required backend or correctness gates remain open.
- [x] Review the full diff and repeat the retired-symbol and call-site
  audit across both projects, tests, diagnostics and active contracts.
  Preserve historical records. Confirm runtime documentation owns the
  resulting behavior and validate the documents through the
  [documentation workflow](../Agents/Documentation.md).
- [ ] Complete the [plan lifecycle](AGENTS.md#archive-workflow) only after
  all required evidence is available.

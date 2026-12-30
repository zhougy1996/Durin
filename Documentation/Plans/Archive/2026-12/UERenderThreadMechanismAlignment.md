# UE Render Thread Mechanism Alignment Plan

Summary: Qualify CPU costs, occlusion, backend behavior and ordered submission across Renderer ownership changes.

Last reviewed: 2026-12-30
Status: Archived
Completed: 2026-12-30

## Current Status

View ownership superseded the original implementation plan. The owner
canceled the remaining timing, integration, backend and validation work in
this plan. Existing evidence covers only the recorded configurations.
The [renderer roadmap](../../../Roadmaps/UE58RendererArchitecture.md#milestones)
retains its independent P8 checks.

### Historical status and scope

Unchecked items below record work withdrawn at closure.

[Renderer view ownership](UE58RendererViewOwnership.md) owns preparation,
dependencies and remaining Stage 4 recording implementation. This plan retains
Stages 0–3 measurements, P17 controls, native backend qualification and Stage 5
integration budgets. Use the final producer and consumer boundaries. Do not
preserve a join, cache or instrumentation API for comparison. Shared correctness
results may be reused for unchanged inputs.

The disjoint-view cache probe at `c162daf5f` is a historical control.

The supplied Debug Editor capture `1.tracy` (SHA-256 prefix `36f50fb52ea09995`)
contains 563 complete ticks. In 557 the first frame fence took longer
than the second. RenderingThread.cpp waits for RenderThread first and RHI
second. The 60.79 ms outlier included a 52.73 ms second wait overlapping
Vulkan frame-slot backpressure. Separate that case from ordinary recording
costs. The capture has no GPU zones and cannot establish Release gains.

Implemented contracts:

- [Frame preparation and scene cache ownership](../../../Runtime/Rendering/Pipeline/RendererFramePreparation.md),
  [retained mesh publication](../../../Runtime/Rendering/Scene/StaticMeshBatchPublication.md),
  and [directional-shadow caster preparation](../../../Runtime/Rendering/Features/DirectionalShadows.md#fitting-and-caster-preparation).
- [Persistent view occlusion history](../../../Runtime/Rendering/Scene/PersistentViewState.md#main-view-occlusion-history)
  and [GPUScene storage](../../../Runtime/Rendering/Scene/GPUScene.md).
- [CPU task dependencies and wait policy](../../../Runtime/Core/TaskSystem.md#dependencies-waiting-and-cpu-policy),
  [RDG execution](../../../Runtime/Rendering/Pipeline/RenderGraph.md), and
  [RHI command lists, submission and completion](../../../Runtime/Rendering/RHI/RHICommandExecution.md).

## Dependencies and scope

- [GPUScene storage](../../../Runtime/Rendering/Scene/GPUScene.md) defines persistent
  scene data, command identity, and grouping. The
  [UE-Aligned GPU Scene plan](UEAlignedGPUScene.md) records the earlier implementation
  and qualification results.
- [Shadow Preparation Optimization](ShadowPreparationOptimization.md) owns
  receiver/cascade reuse and projection. Use its fixtures and shared results.
- [RHI Creation Contract Tightening](RHICreationContractTightening.md) owns
  PSO readiness and terminal submission outcomes.
- Preserve direct, CPU-instanced, indirect, and serial/inline routes.
  GPU async compute, multiple physical GPU queues, Nanite, bindless rendering,
  shadow-map content caching, and presentation policy are outside this plan.
- Checked `D:/Programs/UE_5.8`, UE 5.8.2 CL 56702186. Compare
  `DispatchDraw` in MeshDrawCommands.cpp, `FParallelCommandListSet::Dispatch`
  in SceneRendering.cpp, dispatch prerequisites in RenderGraphBuilder.cpp
  and `RHIGetParallelCommandContext` in VulkanSubmission.cpp and MetalRHI.cpp.

## Implementation Stages

### Stage 0: Establish attribution, UE contracts and acceptance budgets

Depends on the recording prerequisite `345a2fc30`. Use the
[rendering baseline protocol](../../../Development/Build/RenderingPerformanceBaseline.md).

- [ ] Freeze workloads and camera sequences. Use the five-box and high-overlap
  shadow controls, and add a small no-shadow control. Use disjoint A/B views
  exceeding the old 512-entry working set, delayed revisits, unique
  sections and materials, repeated instances with instancing on/off,
  dynamic/Spline updates, and high/low occlusion with motion and cuts.
- [ ] Record quiet Release timing with Tracy off and separate diagnostic traces.
  Add windowed end-to-end attribution for GT/RT active CPU and waits, worker
  scheduling/joins, RHI pressure, native translation/submission, GPU
  retirement, acquire and Present. The existing offscreen receipt supplies
  attribution for one fixture.
- [ ] Capture frame median/p95 and A/A noise alongside cache churn,
  primitive/section visits, task occupancy and joins, allocation and upload
  bytes, native draws, translation time, and peak/retained memory.
- [ ] Freeze workload-specific latency, p95, and memory budgets. The primary
  lane is Windows Vulkan on RTX 3090 (recorded driver 616.64, device API
  1.4.351, loader 1.4.357). Cover threaded and inline Vulkan correctness,
  and native Metal correctness when its backend code or execution contracts
  change. Keep raw samples retrievable.

### Stage 1: Make preparation-cache retention stable across views

- [ ] Compare disjoint-view behavior and memory against the frozen control.
  Attribute retained data to its current owner and report deleted tables.

### Stage 2: Build a dependency-driven preparation pipeline

- [ ] Qualify active CPU and waits on three cascades, transform changes and
  mixed workloads using the current dependencies. Report overlap separately.

### Stage 3: Reject occluded work conservatively

- [ ] Qualify the current previous-render feedback policy on the frozen
  high/low occlusion controls in an exclusive GPU window. Include readback wait
  (`Renderer.Occlusion.WaitForFeedback`), CPU visits and preparation, GPU cost,
  visibility latency, and the frustum-only pixel/draw-ID oracle. Previous
  timing receipts predate this wait policy.

The GBuffer feedback dispatch and result publication follow
[the persistent-view contract](../../../Runtime/Rendering/Scene/PersistentViewState.md#main-view-occlusion-history)
and [RHI readback completion](../../../Runtime/Rendering/RHI/RHICommandExecution.md#flush-and-synchronous-operations).

### Stage 4: Separate asynchronous recording, native translation and submission

Use Stage 0 attribution and Stage 3 visibility cases for qualification.

- [x] [P2](RDGDispatchPassAndRecordingLifetime.md) handed
  GBuffer recording and deferred observation to RDG. GBufferRendering.cpp
  still selects `AddParallelRasterPass` for eligible work.
- [x] VulkanContext.cpp obtains a secondary context per child, transfers
  allocations on finalization and keeps attachment execution on the parent.
  VulkanPublicRHIConformanceTests.cpp exercises `SecondaryDraws`.
- [x] [P17](RHIParallelTranslation.md) and [P18](RDGParallelPassSets.md)
  cover eligible primary translation and raster grouping. RHICommandList.cpp
  schedules `RHI.TranslateJob` and collects through the ordered submit pipe.
  Reuse the failure, cancellation, PSO and retirement controls for unchanged paths.
- [x] Keep Metal on the default serial capability in DynamicRHI.h.
  Native qualification remains subject to Stage 5 for changed contracts.
The [frame integration audit](UE58RendererViewOwnership.md#stage-4-close-frame-ownership-and-verify-consumers)
owns delayed recording, ordered output and failure drains.

- [ ] Recheck affected P17 controls, capture scopes, indirect fallback,
  translucent continuation and queue pressure. Measure critical-path waits
  against Stage 0 before promoting any automatic policy.

### Stage 5: Integrate, qualify and publish lasting contracts

Depends on Stages 0–4 and their applicable receipts.

- [ ] Compare final and baseline workloads with matching fixtures, cache state,
  instrumentation, and alternating run order. Report RT active CPU and waits,
  RHI/GPU costs, median/p95, A/A noise, and memory.
- [ ] Exercise combined multi-view histories, dynamic content and cascades,
  cache pressure with asynchronous submission, replacement, failure, and
  shutdown. Close the cache-default and occlusion performance gates.
- [ ] Validate owners and consumers across `Durin.dworkspace`. Require one final
  workspace `all` build covering the final command-list/context layout and
  build graph. Reuse an applicable build through documentation-only changes.
- [ ] Complete changed-backend correctness, including native Metal where its
  code or contracts change. Keep unavailable required lanes open.
- [ ] Publish changed contracts in their Runtime owners and record exact
  revisions, selections, settings, artifacts, and remaining limits here.
  Complete the plan once all required gates have applicable evidence.

## Validation records

Reuse correctness only where relevant inputs and environment still match the
[test workflow](../../../Agents/Testing.md). Historical timing locators below were
recorded in the plan at `de335e8bf`. The dated artifacts are absent in this
checkout. Retrieve them or rerun the pinned inputs before using their numbers
for a gate.

### Build and correctness

| Tested inputs | Passed coverage | Reuse limit |
| --- | --- | --- |
| `345a2fc30` main-pass recording prerequisite, Win64-Debug-DurinEditor | Workspace `all`, 155 RHI tests, 177 renderer contracts, 256 Core concurrency tests, two forced-parallel Vulkan pixel/culling regressions | Prerequisite only. |
| Stage 1 at `aa9c239ad` plus cache changes, Win64-Release-DurinEditor, RTX 3090 Vulkan | Disjoint-view cache qualification, four renderer contracts and three focused Vulkan cases for invalidation, retained state and resource replacement | Functional cache evidence. The same run's timings used the cache census on a shared host. |
| Stage 2 at `2934ba6e3` plus tests, then `e2ef02cee`, Win64-Release-DurinEditor, RTX 3090 Vulkan | `SchedulerShutdownDrainsAdmittedMeshPreparation` and `QualifiesIndependentMultiBatchGeometryAndFactory` cover accepted work and source teardown. The later run passed 28 static-mesh cases, 178 renderer scene contracts and directional-shadow behavior regression. | Functional and lifetime evidence. |
| Stage 3 previous-render wait, follow-up based on `067f2c9c5`, Win64-Release-DurinEditor, RTX 3090 Vulkan | 163 RHI command-list contracts, 180 renderer scene contracts, 28 Vulkan static-mesh cases, 15 Sandbox tests and 2 RoadWeaver viewport tests. Pending-copy, frame-gap, first-frame pixel and draw-ID regression passed. | The Release workspace build hit MSVC `C1083` on three generated ContentBrowserAssetDataSource object paths. Metal and exclusive timing remain open. |
| `249ffd425` render-thread teardown, Win64-Debug-DurinEditor | Workspace `all`, 651 focused native tests, bounded editor startup/exit with threaded and inline RHI, and RoadWeaver viewport and material qualification target builds | Teardown/build evidence for this revision. Stage 5 requires coverage of the final execution changes. |

The `249ffd425` test selections were `RenderContractTests`,
`RendererSceneContractTests`, `MaterialRuntimeTests`, `MaterialCookTests`,
`EditorRenderingTests`, `StaticMeshThumbnailTests`, and `SandboxGameplayTests`.
The startup case was `BoundedTickExitUsesNormalApplicationShutdown` in
`LaunchStartupCharacterizationTests`. The workspace build log is
`Build/.agent-state/logs/20261122-235443-334756-28316-cmake.log`, with the
two startup logs under the same directory at `20261122-235505-910487-23928-ctest.log`
and `20261122-235524-643972-34980-ctest.log`.

### Performance controls and diagnostics

On 2026-11-23, windowed Sandbox `/Game/Levels/GrayboxStage15` reproduced the
reported difference at the saved viewport camera on RTX 3090 Vulkan. The
`0b7130de1` stock Debug/Tracy pair measured on/off frame-interval medians
of 9.469/6.252 ms. An intermediate capture with early dispatch and polling
showed 3.625 ms median from result publication to RT return. After making the
wait follow publication, that span was 0.040 ms, and the wait itself went
from 5.663/8.437 to 2.221/4.581 ms p50/p95 on waiting frames. Neither
steady-state trace saw a native fence wait inside the readback fallback.
The final uncapped toggle pair measured 16.798/21.402 ms on and
14.036/17.296 ms off for frame interval p50/p95. These were Debug diagnostics
with uncontrolled focus and host load. Repeat in a fixed-focus exclusive
Release lane for end-to-end acceptance. Traces and sampling/analysis scripts
are under `Build/Diagnostics/OcclusionGraybox/`. Use `before-{on,off}.tracy`,
`isolated-after-on.tracy`, and `final-{on,off}.tracy` from this checkout.

The 2026-11-19 baseline and cache runs used `Win64-Release-DurinEditor`,
MSVC 14.44.35207, RTX 3090, Tracy off, and Vulkan validation off. The offscreen
and cache comparison runs used threaded RHI. The disjoint-view commands below
refer to the frozen probe. Retain work with
`DURIN_TEST_KEEP_WORK=1` and run
`.\DevTool.bat test StaticMeshRenderPreparationQualificationTests --preset Win64-Release-DurinEditor --test-jobs 1 --report`.

| Control | Reproduction and recorded result |
| --- | --- |
| Mixed geometry, `ffe2f169a` plus sample retention | 64 primitives and 256 draws, three runs of 30 warm-up and 120 measured samples. Preparation call median 255.55–259.05 µs, p95 293.40–327.60 µs. Historical reports and samples under `Build/Qualification/UERenderThreadMechanismAlignment/20261119/`. |
| Offscreen A/B attribution, probe revision `2956bdd8f` | `RecordsDisjointViewCacheChurnBaseline`, `DURIN_TEST_DISJOINT_VIEW_ATTRIBUTION=0` for timing and `1` for instrumentation. Alternating RT medians 16.30–17.22 ms, p95 17.88–18.15 ms. Draw-recording join 4.49–4.62 ms in the detailed lane. Reports under `20261119/frame-attribution/` in the same root. |
| Maintained cache control and Stage 1 candidate | Use the same case with `DURIN_TEST_DISJOINT_VIEW_MEMORY=0` for timing and `1` for census. Control rebuilt 1,024 descriptions per alternating frame. Candidate reused all 1,024 across 360 alternating and six revisit frames. Accounted retention peaked at 2,299,904 bytes vs. 1,162,240 for the control. Timing-only control A/A p95 ranged 19.74–36.23 ms. Reports under `20261119/cache-retention/` and `20261119/stage-1/`. |
| Stage 2 three-cascade attribution | Use `DirectionalShadowBaselineVulkanTests` with the five-box, 128 and 512-object controls. The retained probes use `DURIN_PREP_SAMPLE_FILE` and the receipt's `timing.patch`. At `6d377fc2a`, combined C2 queue residence added 129.1 µs on paired slow frames. At `ad3a93461` there was spare worker capacity. At `760de3322`, total RT preparation p50/p95 was 1364/1898 µs at 512 objects. Historical samples and exclusions are in `20261121/stage-2/` and `20261122/stage-2-c2-queue/`, `20261122/stage-2-c2-occupancy/`, and `20261122/stage-2-default-collection/` in the same root. |
| Stage 3 high/low occlusion, `f4c9972a63` and indexed follow-up based on `23ad86143` | `ProfilesOccludedAndExposedMainViews`, Win64 Release Vulkan on RTX 3090 (616.64). Two 1080p scenes of 512 quads, 30 warm-up and 120 measured frames per block. Use `DURIN_OCCLUSION_CSV` and `DURIN_OCCLUSION_REVERSE=1` for reverse order. Indexed follow-up CPU medians off/on were 1324/174 µs high and 1328/1416 µs low, with concurrent browser GPU activity. Historical samples in `Build/Qualification/Stage3-20261122/stage3-samples.zip` and `Build/Qualification/Stage3-20261122-Bounds/stage3-samples.zip`. |

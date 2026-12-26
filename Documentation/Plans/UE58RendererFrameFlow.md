# UE 5.8 Renderer Frame Flow Replacement Plan

Summary: Replace per-view mesh preparation with scene-owned static commands, pass-local dynamic builds and dependency-driven frame execution across all Renderer consumers.

Last reviewed: 2026-12-26

Status: Active
Completed:

## Current Status

Stages 0–6 completed on 2026-12-23. Stage 7 remains open.
The [production replay](#stage-7-production-shadow-range-replay) supports
keeping the current RDG declaration and instance admission boundary.
The [Stage 0 reconciliation](#stage-7-reconciliation-against-stage-0)
tracks remaining traversals, allocations and waits. Follow the
[mesh pipeline state audit](#stage-7-mesh-pipeline-state-audit) for
implementation order. [P0-1 and P0-2](#stage-7-pipeline-selection-results)
establish state identity and ownership and select stages once per candidate.
[P0-3](#stage-7-minimal-pipeline-lookup-results) acquires fixed references
only on insertion. The [P1 audit](#stage-7-pipeline-id-ownership-and-migration)
and [P1-1](#stage-7-pipeline-construction-results) are complete. Dynamic
passes assign local IDs. [P1-2](#stage-7-static-pipeline-ownership-results)
establishes static owners and verifies recording retirement. [P1-3a](#stage-7-static-source-contracts-and-allocation-baseline)
pins source identity, live indices and addresses. [P1-3b.1](#stage-7-paged-sparse-storage-results)
provides tested Core storage. [P1-3b.2](#stage-7-per-pass-static-storage-results)
moved source records to primitives and both destinations into pass-local
lists. [P1-3c](#stage-7-borrowed-pipeline-id-results) established the
recording lifetime. The [pipeline state audit](Archive/2026-12/UE58MeshDrawPipelineState.md#stage-4-architecture-audit)
replaced borrowed pointers with pass-relative local IDs and per-source
persistent references. [P2](#stage-7-recording-width-and-consumer-results)
qualified recording width after compaction and measured the remaining waits.
The [Release frame traces](#stage-7-release-recording-and-uniform-admission)
isolated contention in Vulkan uniform admission. The [matched instance
matrix](#stage-7-matched-instance-matrix) isolates preparation costs for
Masked and inactive rows and records a coplanar color discrepancy.
The [run collection follow-up](#stage-7-masked-and-sparse-instance-runs)
removes repeated per-row builds for both workloads. [Dense ISM
draws](#stage-7-dense-scene-instance-counts) fetch counts from the scene
and allocate explicit runs only for subsets. [Sparse winding storage](#stage-7-sparse-winding-storage)
now uses one exact-size run array per nonempty subset publication.
[Instance updates](#stage-7-sparse-layout-reuse) retain it when active
rows and winding signs stay in the same relative positions.
[Transform deltas](#stage-7-instance-transform-deltas) now skip sorting
and packing unchanged instances during sparse edits.
[Block classification](#stage-7-instance-run-blocks) rebuilds changed
selections without rereading the full instance range.
[Immutable run pages](#stage-7-immutable-instance-run-pages) share
unchanged regions across fragmented snapshots.
[Culling input preparation](#stage-7-instance-culling-inputs) now uses
inclusive endpoints and published counts across views and cascades.
The [instance culling load balancer](#stage-7-instance-culling-load-balancer)
now assigns workgroups independently during each view's setup.
[Generic and UnCulled bins](#stage-7-generic-and-unculled-bins)
build and dispatch separate streams within the same mesh pass.
[Wrapped dispatch](#stage-7-wrapped-dispatch) keeps compatible views
together across the X group limit. The [large dispatch replay](#stage-7-large-dispatch-replay)
verified both bins with 66,049 groups at production stride.
[Segmented item uploads](#stage-7-segmented-item-uploads) remove the
intermediate merged CPU item arrays.
[Vulkan staging reuse](#stage-7-vulkan-staging-reuse) removes recurring
large upload allocations in the warm replay.
[RDG upload fill](#stage-7-rdg-upload-fill) generates UnCulled items
from compact IDs directly in the backend mapping.
On 2026-12-26 the five-target Metal draw passed in inline and threaded
mode on Apple M4, MacOS-arm64-Debug-DurinEditor, at `29b588c4b` with the
headless test updates. RecordedTriangleDrawFillsColorTargetInBothExecutionModes
verified all 8 × 8 pixels of the fifth attachment and the other four outputs
with validation on and off (`Build/MetalHeadless-{on,off}.xml`).
On 2026-12-26 the rebased Metal changes at `985af0911` with the cooked
replay test adjustment passed all 16 scene recording cases on Apple M4
in MacOS-arm64-Debug-DurinEditor. Metal and Vulkan ran inline and threaded
with RHI validation on and off. The six selected targets passed 74 tests
per mode (`Build/MetalRegression-on.xml`, `Build/MetalRegression-off.xml`).
Exclusive-host performance acceptance remains open.

## Goal

Align the production frame with UE 5.8 from scene update through recording and
submission. A warm static section should cost a view a relevance decision, a
command reference and the view-dependent work its passes need. Adding another
view must not require rebuilding geometry descriptions, bindings or persistent
instance ownership. Eliminate the generic collected, prepared and resolved
geometry pipeline, including its use as a bridge for auxiliary consumers.

Use the UE 5.8 conventional mesh drawing path as the reference. Match who owns
each decision, when data becomes valid, who consumes it and when it expires.
New rendering features such as Nanite and virtual shadow maps are outside this
migration. Record specific differences required by Durin's supported backends,
asset readiness or view clients alongside the corresponding stage.

## Active work ownership

| Owner | Stage 0 decision |
|---|---|
| [Static selection](UEStaticMeshCommandSelection.md) | Retired as implementation authority. Retains Stage 4 water recording attribution and Stage 5 reload profiling, split-view and frozen performance gates. This plan owns hit cleanup, contract updates, water, reload, split-view and Metal correctness. |
| [Render thread](UERenderThreadMechanismAlignment.md) | Retains Stage 0 controls, Stages 1–3 cost and occlusion qualification, P17 checks and Stage 5 integration and backend gates. This plan owns Stage 4 recording implementation, delayed work and failure-drain proof. |
| [Renderer roadmap](../Roadmaps/UE58RendererArchitecture.md#milestones) | This plan owns P5, P7 and the structural P8 audit including the [RHI handoff](../Roadmaps/RHICommandRecordingAndTranslation.md). Recheck changed P6 consumers. Independent performance gates remain open at roadmap level. |

[Metal load preparation](MetalCookedLibrariesAndLoadPreparation.md),
[scene activation](RuntimeStartupAndSceneActivation.md),
[sky rendering](Archive/2026-12/UESkyRenderingAlignment.md) and
[local lights](ViewLocalLightResources.md) remain consumer contracts. Preserve
their readiness and rendering outcomes. They do not require a geometry replica.
Do not mark unresolved work complete or archive it as passed. Record the
disposition of each open gate in its owner before dropping or transferring it.
Architecture acceptance here uses source and behavior evidence. Timing work
stays separately tracked and cannot justify keeping a superseded path.

## Selected design

| Producer | Output and lifetime | Consumer |
|---|---|---|
| Scene update | Publish primitive bounds, static LOD ranges, pass-indexed command references, stable bindings and GPUScene ranges until invalidation. | Visibility and shadow readers borrow one protected scene revision. |
| View relevance | Select LOD and passes. Emit visible cached commands or explicit build requests for uncached work. | Each mesh pass owns its visible list, sorting and instancing. |
| Dynamic gather | Collect view-dependent mesh batches and allocate dynamic instance ranges for this submission. | Pass processors build commands into pass-owned storage. |
| Pass setup | Produce visible commands, runs, instance offsets and culling inputs. Keep cascade bias and view bindings local. | Direct, instanced and indirect recording consume the same pass results. |
| RDG and RHI | Track setup prerequisites, resource access, recording completion, ordered translation and submission. | The first dependent operation observes readiness. Output publication observes all required errors. |

Change the [frame contract](../Runtime/Rendering/Pipeline/RendererFramePreparation.md)
as each consumer switches. Retire these implementation requirements explicitly.

- Replace mandatory private snapshots with read-only scene access protected
  through the last reader. Keep mutable proxy callbacks on their owning thread.
  Complete publication before reading command slots. Drain readers before
  replacement, destruction or index reuse, including abort and shutdown.
- Remove the family-wide prepared section table and stable `ResolvedIndex`.
  Pass-local indices may address actual pass data. Diagnostics may attach
  optional provenance. Neither may reconstruct a source draw table.
- Separate resource readiness, pass eligibility and output success. A pending
  eligible slot stays with its publication owner. Never rebuild it through the
  dynamic path to hide a miss. Preserve supported uncached providers and
  independent pass eligibility, including water depth and shading.
- Share resource identity, requests, invalidation and readiness between
  [load preparation](../Runtime/Rendering/Pipeline/LoadPreparation.md) and
  interactive rendering. Remove the requirement to execute identical geometry
  stages. Keep native PSO completion distinct from command availability.

Switch each consumer and remove its old branch in the same change. Migrate
coupled stages together if splitting would require an adapter. No comparison
switch, dual write, fallback to the old pipeline, synthetic prepared draw,
renamed mirror structure or permanent test-only implementation. A stage may
leave the old producer serving only named, still-unmigrated consumers.

## Implementation Stages

### Stage 0: Reconcile ownership and map the deletion boundary

- [x] Reconcile the two active implementation owners and both roadmap handoffs.
  Keep open qualifications in the table above.
- [x] Trace cached, dynamic and shadow paths against installed UE source.
- [x] Inventory workspace producers, consumers, waits, errors and test fixtures.
  The following deletion boundary controls Stages 1–7.

#### Reference and three production traces

Static source inspection on 2026-12-23. UE locations below are relative to
`E:/Programs/Epic Games/UE_5.8/Engine/Source/Runtime/Renderer/Private` unless
qualified. `Engine/Build/Build.version` reports 5.8.0 CL 53629095. The
[older comparison](UEStaticMeshCommandSelection.md#ue-58-contract-comparison)
used 5.8.2 CL 56702186. No patch-level equivalence is assumed. Durin locations
are relative to `Engine/Source/Runtime/Renderer/Private/Renderers`.

1. **Warm opaque receiver.** UE `RendererScene.cpp:5475,6545` orders material
   publication and schedules caching after static meshes are added.
   `PrimitiveSceneInfo.cpp:583,1587,1694` separates command publication and
   instance allocation. `SceneVisibility.cpp:1269–1326,1803` reads the ranked
   pass slot, selects a state bucket or list entry and emits a visible command
   with primitive identity, sort and culling data. A cacheable absent slot emits
   nothing. The uncached branch enqueues a mesh and flags. Durin
   `SceneRenderPipeline.cpp:220` starts publication, but
   `SceneVisibility.cpp:253–296,523–537` emits and merges mesh indices.
   `StaticMeshRenderPreparation.cpp:575,824,1220` consumes those references,
   collects descriptions and sorts. `SceneRenderPreparation.cpp:326` collects
   IDs. Only then does `StaticMeshRenderer.cpp:456–515` check material, binding,
   scene owner and instance membership and select the cached command.
   Move selection to published relevance and keep invalidation with the writer.
2. **Dynamic batch.** UE `SceneVisibility.cpp:4282,4916,5042–5068` gathers
   proxies using view masks, joins dynamic collection, submits its buffers and
   launches pass setup. `SceneRendering.cpp:5025,5102` dispatches each pass.
   `MeshDrawCommands.cpp:1087,1373` combines dynamic elements and uncached
   static requests with visible commands. Durin
   `StaticMeshRenderPreparation.cpp:325–385,523,824` feeds provider output
   back through generic static collection. `StaticMeshRenderer.cpp:519–547`
   emits per-pass requests and `MeshDrawCommandInstancing.cpp:402,433–444`
   maps failures and order back to source indices. Keep worker-safe gather,
   owner-thread callbacks, element masks and shader-map lifetime. Feed batches
   directly to pass processors. Preserve whole-batch withholding where required.
3. **Directional caster.** UE `ShadowSetup.cpp:1262–1314,1933,2637,2724`
   selects a cached shadow command or adds a build request per projection.
   `ShadowDepthRendering.cpp:1255` builds the pass arguments. Durin
   `DirectionalShadowView.cpp:645–690` shares projection bases across cascades.
   `SceneRenderPreparation.cpp:119–136,277–337` fans out packets, waits twice
   and recollects instances. `SceneRenderPipeline.cpp:125–142` admits and
   dispatches each cascade. Preserve off-camera casters and shared bounds work.
   Select directly per projection with its own LOD, bias and instance runs.

#### Execution and synchronization

UE `DeferredShadingRenderer.cpp:2113,2208,2232,2259,2384` begins views,
finishes dynamic gather, uploads view dynamics, begins deferred culling and
ends view initialization. `GPUScene.cpp:1587,1783,1800` separates dynamic upload
from scene updates. `MeshDrawCommands.cpp:1491–1508,1643–1659` defers dynamic
offset binding until upload. `BasePassRendering.cpp:1636` requests pass arguments.
`InstanceCulling/InstanceCullingContext.cpp:718–732` batches into an open
deferred context or synchronizes inline. UE retains explicit completion points.

| Durin boundary | Disposition and safe consumer |
|---|---|
| `SceneRenderPipeline.cpp:180,229–234,322` | Stage 3 gates slot reads on publication. Stage 6 moves light and view waits to their consumers. Keep publication completion before conflicting slot resize, mutation or abort. |
| `SceneRenderPreparation.cpp:286,314` and `SceneRenderPipeline.cpp:243–275` | Stages 2–5 delete both family mesh joins. Allocate dynamic ranges before use. Join actual buffer writers before upload. Preserve ordered material updates for newly discovered proxies. |
| `SceneRenderer.cpp:131`, `InstanceCulling.cpp:364–378`, `MeshDrawCommandInstancing.cpp:478,525–540` | Stage 6 removes the all-batch setup drain before base pass authoring. Resolve counts, direct IDs and indirect arguments when consumed. Preserve the immediate path and empty batches. |
| `RenderCore/Private/RDG/RDGExecution.cpp:517–589,746–781` | Stage 6 replaces fixed set reuse waits and final blanket dispatch joins. Retain list order, attachment scopes, bounded outstanding work, last-reader and unwind drains. |
| `SceneRenderPipeline.cpp:296,341,350` and `SceneOcclusion.cpp:329` | Keep optional counters off the mandatory path. Keep graph-use retirement and require successful GBuffer recording and complete geometry before publishing feedback. |

UE `RenderCore/Private/RenderGraphBuilder.cpp:3012–3122` distinguishes parallel
sets and dispatch prerequisites. `RHI/Private/RHICommandList.cpp:1528–1582`
orders translation chains and gates parallelism by capability. Preserve Durin
RHI queue ordering, serial backend support and pending PSO replay prerequisites.
Stage 6 replaces scheduling policy above them. Durin's explicit resource retry,
partial availability and transactional output remain local responsibilities.

#### Deletion and consumer ledger

Search covered Engine and Sandbox in `Durin.dworkspace`. Direct internal
geometry dependencies are in Engine Renderer and native tests. Sandbox is a
cooked consumer. Re-run symbol and include searches at each switch.

| Stage | Delete at the final use | New owner or retained behavior |
|---|---|---|
| 1 | `ResolvedIndex`, `SourceDrawIndex` as a join key, `SourceCommandIndices`, `GetVisibleForSource`, `GetVisibleMeshDrawCommand`, `FResolvedMeshDrawRecord` lookup and source-contiguity merge tests | `MeshPassProcessor` and `MeshDrawCommandInstancing` own ordered pass commands, compatible runs, element failures and logical counts. Preserve translucent depth and stable ties. |
| 1 | `SetupSources`, prepared `FMeshDrawCommandCullingPayload` arrays, `GBufferSourceFamilies` scan and `InstanceCulling` batches borrowing a resolved view | Emit culling facts with commands. `MeshDrawCommandStats`, `GBufferRendering` and `SceneRenderTelemetry` consume optional pass observations. `SceneOcclusion` consumes GBuffer success. |
| 1, 4 | `ExecutePreparedDraw_RenderThread` and source loops in `BaseSceneRendering`, `SceneColorRendering`, water eligibility scans and `DirectionalShadowRenderer` view wrappers | Switch recording in Stage 1. Stage 4 removes the remaining producer arguments. Keep water snapshot resources and independent depth/shading decisions. |
| 2, 4 | Persistent `ResolvePersistentInstances` traversal and `Collect(Prepared,...)` in `GPUSceneRendering.h` and `StaticMeshRenderPreparation.cpp` | Scene ranges serve static commands. Dynamic collector owns only new allocations. Migrate capture and picking direct IDs with the same change if needed. |
| 3 | `StaticReferences`, first/count rebasing, retained receiver capture and late static lookup in `PrepareDrawCommands_RenderThread` | Visibility emits pass selections. Preserve actual visibility maps, LOD fallback, material validity and cache publication checks. |
| 4 | Prepared face pairs in `Resources/EnvironmentLightingResources.cpp:115–166`, prepared primitives in `HitProxyRenderer.cpp:86–135` and per-cascade packet destinations | Use face-local passes and picking-specific bindings. Keep all-face success, alpha masking, explicit picking IDs and independent caster relevance. |
| 5 | `FScene::FindMeshPreparation`, description eviction tables, `FStaticMeshSectionFacts` copies, `FCollectedStaticMeshView`, resolved batches, `FPreparedStaticMeshPrimitive`, chunk/work/merge types and `AdmitStaticMeshDraws` | Remove `StaticMeshRenderPreparation.{h,cpp}` after moving genuine gather, allocation and draw functions. Keep published scene facts, resource retention and pass-local rejection. |
| 5 | Receiver geometry wrappers, cascade mesh arrays, `ViewInfo` pending work, `FinishViewCollection` and generic resolve helpers | Strip geometry from `SceneRenderPlan`. Keep lighting, cloud, output and shadow target data. Clean includes in `MeshRenderPreparationCommon`, `MeshRendererShared`, `MeshRenderingCommon` and `SceneRenderGraphTypes`. Retain real command state, bindings and feature inputs. |

Stage 6 removes the dedicated `AddParallelRasterPass` entry and mode from
`RDG.h`, `RDGBuilder.inl`, `RDGPass.h`, `RDGCompile.cpp` and `RDGExecution.cpp`
when GBuffer switches. Audit `RDGInternal.h` and `RDGParameters.cpp` for
dispatch ownership. Keep shared RHI parallel render pass support, validation
and serial capabilities. Replace dedicated route tests in `RDGTests` with
dispatch lifetime and attachment assertions. Retain `RHICommandListTests`,
`RHIPipelineCacheTests` and `VulkanPublicRHIConformanceTests` for ordered
submission, readiness and secondary context behavior.

#### Test disposition

- Stages 1–2 migrate `MeshDrawCommandTestSupport`, `MeshPassProcessorTests`,
  `GPUSceneTests` and `MeshPassSceneVulkanTests` to command, instance and output
  assertions. Test noncontiguous sources, mixed element failures, stale slots,
  merged counts and direct/indirect equivalence.
- Stages 3–5 replace `ReusesDrawDescriptionsAcrossDisjointViews` with stable
  command identity across disjoint views. Retire `RecordsMixedGeometryPreparationBaseline`
  with its subsystem. Keep mixed-geometry output and worker shutdown coverage.
  Move inline, cancellation and material revision cases from `StaticMeshPreparationTests`
  to actual owners. Remove dead registrations in `SceneAndEditorTests.cmake`.
- Stages 3–7 migrate `RendererSceneContractTests`, `RendererSceneViewTests`,
  `RendererSceneVulkanTests` and `StaticMeshRenderPreparationVulkanTests`.
  Preserve view cuts, delayed feedback, unsupported variants, retries and pixels.
  Update `PreDisplayReadbackTestSupport` and `SceneRenderQualification` without
  recreating deleted intermediates.
- Stages 4–7 retain `DirectionalShadowBaselineVulkanTests`, `WaterZoneVulkanTests`,
  `CookedWaterBodiesDemoVulkanTests`, `MaterialRenderingVulkanTests` and
  `ComponentPSOPrecacheVulkanTests` for casts, water, reload and readiness.
  Check direct family draws, thumbnails, editor picking and capture failure.
  `Engine/Tests/Native/SceneViewWarmup.h:9–30` submits a real family with
  cleared state. Preserve its pending-resource result and measured history.
  No separate prepare-only geometry path was found.

### Stage 1: Make mesh passes independent of prepared draw identity

After Stage 0, start at the consumers in `MeshPassProcessor.cpp`,
`StaticMeshRenderer.cpp`, `GBufferRendering.cpp` and `MeshDrawCommandInstancing.cpp`.

- [x] Make recording traverse pass commands directly. Move build failures,
  ordering, bucket ranges and optional statistics to the owning pass. Remove
  reverse lookups through `GetVisibleForSource` and cross-pass `ResolvedIndex`.
- [x] Produce culling inputs from command selection and pass setup. Delete the
  `BuildMeshDrawCommandCullingPayloads` scan over prepared sections and the
  dependency on prepared geometry in instance ID assembly.
- [x] Prove that recording and culling consume pass results without a prepared
  view. Exercise failed builds, mixed pass masks, stats on/off, direct draws,
  merged instances and indirect draws. Check ordering and instance identity.

UE 5.8 `MeshDrawCommands.cpp` sorts the pass list before culling
(1163–1176) and records that list (1732). `InstanceCullingContext.cpp`
1453–1564 processes compatible runs in that order. Durin restores the
producer's pass selection order after cached and dynamic work meet. The
sort policy remains producer-owned until relevance moves in Stage 3.
Only admitted elements enter the final instance ranges. A rejected
element leaves no boundary between compatible neighbors.

Static publication keys use mesh location, proxy and pipeline. Dynamic
requests own masked geometry references. Temporary links to batch
admission expire before producer buckets move. Pass setup, ID assembly,
statistics and recording use commands and pass inputs. GPUScene records
still require submission lifetime. Stages 2–5 own the remaining prepared
producers, material groups and batch admission.

Win64-Debug-DurinEditor, 2026-12-23, Stage 1 changes on `1b65eb9dd`.
RendererSceneContractTests, RendererSceneVulkanTests, EditorRenderingTests,
StaticMeshRenderPreparationVulkanTests and WaterSurfaceRenderingVulkanTests
passed. Local evidence in
`Build/.agent-state/logs/20261223-165525-780580-27104-ctest.log`.
`PassCompactionUsesAdmittedSourcesAndPreservesInstanceIds` checks the
direct stream across a rejection. `WaterBuildFailurePreservesOnlyTheSurvivingPass`
checks partial failure. GPUScene tests cover independent statistics requests,
indirect dispatch and allocation fallback. Source scans found no retired
indices, reverse lookups or prepared payload builder in code or tests.

### Stage 2: Publish static commands and persistent instance ranges once

After Stage 1, change scene publication and its readers together.

- [x] Audit [static publication](../Runtime/Rendering/Scene/StaticMeshBatchPublication.md)
  and [GPUScene](../Runtime/Rendering/Scene/GPUScene.md). Reuse published
  command slots and primitive ranges. Validate the scene revision at the
  read boundary. Remove per-view persistent record reconstruction.
- [x] Restrict dynamic collection to frame allocations. Reserve disjoint
  ranges and join counts only where allocation or upload requires them.
  Preserve dirty updates, retirement and ordered material uniform changes.
- [x] Exercise two views with different LODs, transform-only updates, material
  layout replacement, removal and index reuse while readers are in flight.
  Verify unchanged static ranges incur no repeated collection or dirty upload.

UE 5.8 `PrimitiveSceneInfo.cpp` 1587–1640 and 1694–1719 publish
static meshes and allocate instance slots on the scene. `GPUScene.cpp`
225–252 and 311–320 allocate upload data on the first dynamic addition
and commit it once. `InstanceCullingContext.cpp` 393–404 and 1638–1689
apply relative runs to the published base. Durin keeps its dirty command
publication task and scene-owned slots. A static submission now requires
scene primitive identity. Stable geometry alone does not select persistent
shader data for a dynamic provider.

`FGPUSceneView` binds a submission revision and dynamic interval. Chunks
emit only frame payloads. Each accepted span reserves disjoint slots.
Dynamic reservations leave the persistent revision unchanged. Readers
check membership generation and publication identity. Passes copy IDs and
retain relative runs. Picking emits its own direct stream. Capture faces
and shadow cascades use the same binding contract. The prepared collector,
record array, persistent resolution scan and maximum ID demand are gone.
Stage 3 still owns the receiver's geometry preparation and late selection.

Win64-Debug-DurinEditor, 2026-12-23, Stage 2 changes on `09f702e14`.
RendererSceneContractTests, RendererSceneVulkanTests, EditorRenderingTests,
StaticMeshRenderPreparationVulkanTests, WaterSurfaceRenderingVulkanTests,
GPUSceneVulkanTests, MaterialRenderingVulkanTests and
DirectionalShadowBaselineVulkanTests passed. 312 cases passed. The exclusive
occlusion timing case skipped because `DURIN_OCCLUSION_CSV` was unset.
Local evidence in
`Build/.agent-state/logs/20261223-171349-862184-24512-ctest.log`.

- `HiddenStaticMeshPublishesReadyLODsBeforeVisibility` selects LODs 0 and
  1 from one publication, checks stable command slots and a shared instance
  base, and gates publication readers and material replacement.
- `StaticViewsReusePublishedRangeWithoutDynamicCollectionOrUpload` checks
  unchanged rows. GPUScene tests cover sparse transform updates, failed
  reservations, stale revisions and slot reuse before GPU completion.
- Vulkan tests cover sparse ISM winding groups, shader map replacement,
  ordered sampler changes, picking and shadows. Platform gates remain in
  Stage 7.

### Stage 3: Select receiver commands during relevance

- [x] Select cached commands by mesh and pass in relevance. Emit uncached
  requests only for genuinely view-dependent or unsupported cached variants.
  Merge worker outputs deterministically. Keep translucent ordering per view.
- [x] Remove the receiver's static capture, section description, chunk merge,
  material regrouping, prepared sorting and late selection in
  `StaticMeshRenderPreparation.cpp` and `StaticMeshRenderer.cpp`.
- [x] Show the production call chain for an all-hit frame. It must create zero
  prepared draws and perform zero dynamic builds for eligible hits. Exercise
  pending shaders, hot reload, partial availability and mixed static/dynamic
  sections. Verify exact pass membership with no lost or duplicate draws.

UE 5.8 `SceneVisibility.cpp` 1269–1326 and 1738 onward select cached
commands from relevance packets. A missing eligible slot does not trigger a
dynamic build. See also `MeshDrawCommands.cpp` 1163–1176 for pass setup.

Durin publishes pass and instance facts with the scene commands. Frustum
classification and LOD selection can overlap publication. `ComputeRelevance`
reads published entries and emits per-pass references in each range.
An all-hit receiver has no `BuildRequests`, so collection skips
`BeginStaticMeshView_RenderThread`. `AppendStaticCommands` validates the
borrow and merges in range order. With zero prepared sections the main
pipeline skips `PrepareDrawCommands_RenderThread`. Pass setup orders the
combined inputs before compaction. Only dynamic providers and explicit
uncached variants still require frame preparation on this path.

Win64-Debug-DurinEditor, 2026-12-23, Stage 3 changes on `26b56f6bf`.
The eight Stage 2 regression targets passed (312 cases, one opt-in occlusion
timing case skipped, `20261223-174157-656439-37996-ctest.log`).
MaterialRenderingVulkanTests crashed once without a stack trace in
`20261223-173809-738469-14388-ctest.log`. It passed in isolation
(`20261223-174118-301719-18736-ctest.log`) and in the combined rerun.
The cause remains unknown.
The filtered StaticMeshRenderPreparationQualificationTests
case `SelectsCachedCommandsAcrossDisjointAndMixedViews` also passed
(`20261223-173730-328624-41932-ctest.log`). It observes zero prepared draws,
description builds or reuses and dynamic builds on all-hit frames, and one
frame draw and build for the mixed view's dynamic provider.
`HiddenStaticMeshPublishesReadyLODsBeforeVisibility` checks publication
ordering and GBuffer-only command identity across views. Material, water
and shader replacement cases cover resource changes and pass availability.
Shadow camera assertions inspect pass instance IDs directly.

### Stage 4: Switch shadows and every remaining view client

- [x] Select shadow commands per caster and cascade. Keep shared projection
  work, independent LOD, culling, raster bias and instance runs. Delete
  per-cascade reconstruction of static batches and prepared geometry.
- [x] Migrate forward, water, translucency, sky capture, hit proxies,
  visualization, thumbnails, direct draws and warmup. Route uncached static
  requests and dynamic providers through pass processors. Keep thread-bound
  gather, spline deformation and explicit instances correct.
- [x] Verify cascades, mixed views, six-face capture, picking, water depth and
  shading, cold startup, retry and resource replacement. Check native readiness
  and confirm warmup draws preserve the measured view's history.

UE 5.8 `ShadowSetup.cpp:1262–1313` emits cached commands by pass or queues
uncached meshes. `ReflectionEnvironmentRealTimeCapture.cpp:788–804` filters
sky meshes and uses a capture processor. `SceneHitProxyRendering.cpp:398–443,
876,996–997` uses dedicated hit-proxy passes. Durin reuses scene Sky commands
per face. Picking remains uncached because each request supplies the ID
uniform. Its owner retains those ranges until recording completes.

`SelectStaticCommands` handles main relevance, fitted caster LODs, capture
faces and picking. `BuildAuxiliaryPass` appends references and sends uncached
elements to a pass processor. The shadow plan holds projections, with no
geometry destinations. The admitted batch table, shared shadow blocks, static
section tables, raw scene-list preparation entry point and late cache lookup
are gone. Only receiver frame work uses the chunk and prepared draw path in
production. Stage 5 owns the remaining frame descriptions, collector, receiver
join and low-level uncached fixtures.

Win64-Debug-DurinEditor, 2026-12-23, Stage 4 changes on `78b47f2a1`.
The eight Stage 2 targets plus SkyBoxVulkanIntegrationTests,
MeshPSOPrecacheVulkanTests, WaterZoneVulkanTests, MaterialThumbnailTests,
StaticMeshThumbnailTests and ThumbnailVulkanTests passed 363 cases. The opt-in
occlusion timing case skipped. Local evidence under `Build/.agent-state/logs`
includes `20261223-181241-191072-48824-ctest.log` and the water LOD rerun
`20261223-181534-800881-36068-ctest.log`. Vulkan tests exercise all six
capture faces, replacement and retry, masked picking, water depth and shading,
component native PSO readiness and direct draws. The occlusion fixture warms
a stateless family before each measured draw and checks first-frame visibility,
later feedback and independent shadow membership.

`SelectsCachedCommandsAcrossDisjointAndMixedViews` passed
(`20261223-181553-908424-52132-ctest.log`). With `DURIN_MESH_WORK_COUNTS=1`,
`ProfilesFrozenHighOverlapPreparationFixture` passed
(`20261223-181559-918157-36068-ctest.log`). The 512-primitive fixture
reported 1,536 shadow hits and no misses on three cascades. Warm frames
showed 2,048 hits including the receiver, zero uncached static meshes,
dynamic builds, material checks, shader selections, pipeline builds and bindings.
`HiddenStaticMeshPublishesReadyLODsBeforeVisibility` checks that matching
caster LODs share command identity while preserving distinct raster biases.

Win64-Debug-DurinGame built SandboxGameReceipt. After rebuilding DurinAssetTool
and SandboxPluginBuild for the editor, WaterBodiesDemo and DefaultMaterial
cooked successfully (16 packages). CookedWaterBodiesDemoVulkanTests passed
with that output (`20261223-182134-499838-46720-ctest.log`).

### Stage 5: Delete the generic geometry preparation pipeline

After Stage 4, every consumer must have switched.

- [x] Delete `FPreparedStaticMeshView`, `FPreparedStaticMeshDraw`,
  `FResolvedStaticMeshView`, `FStaticMeshPreparationInputs`,
  `FStaticMeshPreparationCache`, `FMeshDrawDescriptionCache` and their generic
  collect, resolve, chunk, merge and admission machinery. Remove geometry
  replicas from `FSceneRenderPlan`. Delete unused files and build entries.
- [x] Remove family mesh joins in `PrepareFamilyMeshes` and obsolete collection
  and submission wrappers. Move any remaining genuine feature inputs to their
  consumers. Audit source, tests and tooling for equivalent renamed storage.
- [x] Replace tests of snapshots, cache retention and intermediate indices
  with observable routing, ordering, failure and lifetime checks. Review
  `StaticMeshPreparationTests` and `StaticMeshRenderPreparationQualificationTests`
  explicitly. Record the fate of each removed guarantee and prove the retired
  symbols have no live consumers across the workspace.

UE 5.8 source comparison (CL 53629095). `MeshDrawCommands.cpp:625–684,1087`
routes dynamic and uncached batches through the pass processor.
`BasePassRendering.cpp:1929,2066,2083,2163` selects material and shader state.
`MeshPassProcessor.inl:50,130–204` shares command state and finalizes selected
elements. Durin builds from the batch and mask directly. The render thread
still owns deferred material updates, shader resources and pipeline resolution.
Stage 6 covers scheduling and remaining setup waits.

Removed `StaticMeshRenderPreparation.{h,cpp}`, both family mesh joins, the
preparation cache, copied descriptions, chunk merge, provisional admission
and source readiness. `FSceneRenderPlan` carries no geometry. Passes own the
commands and instance inputs. Dynamic batches and uniform ranges stay alive
for borrowed bindings. GPUScene allocates only new dynamic rows. Picking owns
its ID ranges. Each cascade consumes its own gather result and bias.

| Retired test guarantee | Stage 5 disposition |
|---|---|
| Preparation cache hits, eviction, retained snapshots and rebased indices | Deleted with the storage. Scene publication tests cover LOD readiness, replacement and invalidation. Pass tests check ordering, grouping, direct IDs and culling. |
| Material grouping and revision replay in `StaticMeshPreparationTests` | Removed grouping internals. Material rendering tests check updates, repeated frames and rendered output. Missing translucent shaders withhold the affected selection while valid GBuffer commands survive. |
| Chunk partitions, merge order, family task policy and shutdown | Deleted chunk fixtures. `ShadowGatherTests` exercises inline fallback and shutdown with a queued cascade. Renderer scene tests cover independent providers and packet lifetime. |
| One prepared record per element and pass admission | Sparse masks select elements 0 and 2. Invalid selected geometry fails before any command is published. Picking, shadow and water tests cover pass-specific eligibility. |
| `RecordsMixedGeometryPreparationBaseline` in `StaticMeshRenderPreparationQualificationTests` | Removed the retired pipeline benchmark. Retained `SelectsCachedCommandsAcrossDisjointAndMixedViews` for real view selection. |

Win64-Debug-DurinEditor, 2026-12-23, changes on `c64d9bb84`.
The workspace search covered Engine and Sandbox source, tests and tooling,
plus current runtime and development contracts. No references remain to
the retired view, draw, description, admission, cache or family join symbols.
The 512-primitive high-overlap fixture with `DURIN_MESH_WORK_COUNTS=1`
reported 151 samples of 2,048 static hits with zero uncached meshes, input
checks, builds, shader selections, bindings, layouts, pipelines or material
checks. These counters describe command work only. Timing gates remain open.

All 18 Editor targets passed (366 cases). The opt-in occlusion timing case
skipped without `DURIN_OCCLUSION_CSV`. Coverage included the 14 Stage 4
targets above plus ShadowGatherTests, EditorGridVulkanTests,
SceneImportVulkanTests and StaticMeshRenderPreparationQualificationTests.
Local evidence is in `Build/.agent-state/logs/20261223-191035-770644-42432-ctest.log`
and the Editor CTest `Testing/Temporary/LastTest.log` for per-frame counts.

Win64-Debug-DurinGame built SandboxGameReceipt and passed
CookedWaterBodiesDemoVulkanTests with the existing Stage 4 cook at
`Build/Stage4Views/GameCook` (`20261223-191515-837204-44512-ctest.log`).
No content or cook contract changed.

### Stage 6: Align InitViews, graph recording and submission dependencies

After Stage 5, audit `SceneRenderPipeline.cpp`, `SceneRenderer.cpp`,
`InstanceCulling.cpp`, RDG execution and the RHI handoff.

- [x] Launch independent visibility, light, shadow and mesh pass work from
  actual prerequisites. Delay culling setup consumption to the first operation
  requiring counts, IDs or arguments. Preserve shared allocation barriers
  only where a documented producer requires complete inputs.
- [x] Replace fixed recording waves and the dedicated parallel raster route
  from P7 with completion dependencies. Preserve ordered translation,
  resource lifetime, queue synchronization and inline execution.
- [x] Use deterministic task gates to hold one cascade and demonstrate main
  view static setup progresses. Hold one recording and demonstrate unrelated
  work advances. Check abort, scheduler shutdown, failed output and reader
  release without sleeps or elapsed-time thresholds.

UE 5.8 source comparison (CL 53629095). The frame order in
`DeferredShadingRenderer.cpp:2113,2208,2232,2259,2384` and
`SceneVisibility.cpp:6173` separates dynamic gathering, upload and end-view
work. `MeshDrawCommands.cpp:1491–1508,1643–1659` defers dynamic offsets and
`InstanceCullingContext.cpp:718–732` consumes setup at argument construction.
`RenderGraphBuilder.cpp:692–716,2195–2199,3056–3115,3632–3711` separates
resource lifetimes, awaited recording and async readers. RHI dispatch chains
preserve list order and backend capability checks
(`RHICommandList.cpp:1528–1582`).

- Freeze feature level and material time before projecting casters. Launch
  lights before frustum ranges. Family light sorting consumes light visibility.
  Projection packets depend on scene publication and overlap receiver relevance.
  Receiver ordering starts before the first caster wait. Each completed cascade
  launches its own ordering. Family upload freezes shared dynamic ranges after
  their final writer. Instance setup depends on ordering and the uploaded scene.
- Build receiver ID and argument ranges at base-pass authoring and shadow ranges
  at lighting. Batch ready peers with matching pass and queue policy. A split
  view can use one or several buffers. Tests verify complete disjoint ranges.
- Remove the dedicated parallel raster entry and mode, fixed writer waves and
  graph-wide feedback wait. Independent owned writers refill available capacity.
  The parent queues lists, barriers and queue handoffs in compiled order.
  Ordinary raster declarations can transfer child lists with explicit attachment
  ownership. Feedback consumes its own pass. Split GBuffer and independent
  shadow recording can outlive `Execute`. Per-view telemetry reads their handles.
- Pool return follows compiled release events. Native backing references and
  lowered barrier masks live with the graph. The RHI continues to own ordered
  translation and GPU retirement.
- [x] Detach parallel graph storage from the builder. UE 5.8
  `RenderGraphBuilder.cpp:648–718,2070–2078,2923–2931` separates execution
  completion from ordered deletion. `RenderGraphPrivate.cpp:289,327` enables
  destruction offload even for awaited parallel graphs. Durin transfers
  the graph state to a task after its own readers and the previous delete.
  The builder lifetime still bounds GPUScene transactions. Recorded families
  join external view readers on both success and failure. See the
  [recording contract](../Runtime/Rendering/Pipeline/RenderGraph.md#dispatched-raster-recording).

Stage 6 verification (Win64 Debug, 2026-12-23). The Editor build of
`all` passed. The 21 native targets in `Build/stage6-suite5.log` passed
997 cases. The exclusive occlusion CSV timing case was skipped because
`DURIN_OCCLUSION_CSV` was unset. Gate tests hold one shadow packet while
main pass ordering and another packet proceed. RDG tests block a writer,
verify ordered replay and keep a native backing readable after pool return
and across `Execute`. Other cases cover early feedback, failed output,
abandoned graphs and lists, failed compilation and scheduler shutdown.

The Game build of `SandboxGameReceipt` and `CookedWaterBodiesDemoVulkanTests`
passed using the existing `Build/Stage4Views/GameCook` packages. Build and
test logs are `Build/stage6-editor-all.log`, `Build/stage6-receipt.log`
and `Build/stage6-game.log`.

Stage 6 ownership follow-up (Win64 Debug, 2026-12-23). Gate tests keep a
child and owned writers alive past builder destruction. The three-graph
case separates execution completion from ordered teardown, including a
graph with no outstanding reader. An owned list cannot launch an untracked
graph child. An unrelated native parent still inherits no graph bindings.
All 21 Editor targets passed 1,008 cases (`Build/stage6-ownership.log`).
The Editor `all` and Game `SandboxGameReceipt` builds passed. The previous
Cook had an incompatible shader header. A fresh Cook of WaterBodiesDemo
and DefaultMaterial produced 16 packages under `Build/Stage6Detached/GameCook`.
`CookedWaterBodiesDemoVulkanTests` passed with those packages. See
`Build/stage6-ownership-{all,receipt,cook,game}.log`.

### Stage 7: Verify the final frame and close the migration

After Stage 6, apply the [build](../Agents/BuildAndRun.md) and
[test](../Agents/Testing.md) workflows with [result reuse](../Agents/Testing.md#choose-execution).

- [x] Reconcile producer, task and consumer source paths against Stage 0.
  [Inventory traversals, draw storage and waits](#stage-7-reconciliation-against-stage-0)
  by owner and reason. Check the deletion ledger and auxiliary callers.
- [x] Audit fixed state, minimal pipeline IDs and recording against UE 5.8.0.
  Track implementation separately in the [ordered checklist](#stage-7-mesh-pipeline-state-audit).
- [x] Measure Release list width, overlap, publication and draw-count reads,
  uniform allocation frequency and executor backlog on the static and ISM
  replays. Repeat the deletion check after the final implementation changes.
- [x] Complete the [matched instance matrix](#stage-7-matched-instance-matrix)
  and record allocation, recording and output differences.
- [x] Publish [masked and sparse instance runs](#stage-7-masked-and-sparse-instance-runs)
  before mesh collection. Verify grouped and expanded output and shadow ID writes.
- [x] Fetch [dense scene counts](#stage-7-dense-scene-instance-counts)
  at submission binding. Verify count changes, direct IDs and sparse promotion.
- [x] Pack [sparse winding storage](#stage-7-sparse-winding-storage)
  into one array. Compare capacity, refresh cost and output on replacement.
- [x] Verify [sparse layout reuse](#stage-7-sparse-layout-reuse) during
  motion and invalidate it when holes or winding signs move.
- [x] Publish [instance transform deltas](#stage-7-instance-transform-deltas)
  by stable ID. Compare work and output against full replacements.
- [x] Evaluate [instance run blocks](#stage-7-instance-run-blocks) on
  winding flips and holes. Verify cross-block joins and old snapshots.
- [x] Publish [immutable run pages](#stage-7-immutable-instance-run-pages)
  and compare localized edits, scattered flips and direct submission.
- [x] Compare [per-context encoding and shared inputs](#stage-7-instance-culling-inputs)
  across two receivers and six directional cascades.
- [x] Build [64-lane batches](#stage-7-instance-culling-load-balancer)
  during setup and verify mixed items, partial batches and merged views.
- [x] Verify [separate processing bins](#stage-7-generic-and-unculled-bins),
  mixed budget fallback and single-instance output across views.
- [x] Verify [wrapped dispatch](#stage-7-wrapped-dispatch) across row and
  layer boundaries, including per-bin padding and merge limits.
- [x] Run the [large dispatch replay](#stage-7-large-dispatch-replay) with
  both dominant bins and compare the X-only, wrapped and native paths.
- [x] Transfer [load balancer item storage](#stage-7-segmented-item-uploads)
  through RDG and compare both large-bin workloads.
- [x] Check [Vulkan staging reuse](#stage-7-vulkan-staging-reuse) under
  lease retention, memory pressure and repeated large uploads.
- [x] Verify [RDG upload fill](#stage-7-rdg-upload-fill) across graph
  retirement and view boundaries with the existing GPU layout.
- [ ] Obtain quiet-lane timing with scheduler states and bounded application frames.
- [x] Validate Win64 Engine and Sandbox consumers with the Editor all build
  and ordinary native suite. Verify cooked Game water and activation
  separately, threaded and inline Vulkan output, translucent continuation,
  capture scopes, indirect fallback, queue pressure and frame-depth fences.
- [x] Verify Metal MRT creation, encoding and fifth-target readback in both modes.
- [x] Verify affected native scene recording paths on macOS. MetalSceneQualificationTests
  passed after completing HDR readbacks before inspection and matching shadow
  shaders by compiled identity. The replay includes culling, aliasing, temporal
  history and first-draw pipeline reuse.
- [x] Record tested revisions, selections, evidence locations and gaps here.
  Update [static rendering](../Runtime/Rendering/Scene/StaticMeshRendering.md),
  [resource lifecycle](../Runtime/Rendering/Pipeline/RenderResourceLifecycle.md)
  and other affected runtime owners. Reconcile roadmap and outstanding
  qualifications. Keep closure conditional on the remaining gates.

#### Stage 7 source audit

Reviewed Durin `40b58e2a0` on 2026-12-23 against installed UE 5.8.2
CL 56702186 under `D:/Programs/UE_5.8`. Stage 0 used 5.8.0. Line numbers
below refer to the reviewed revisions and use the Stage 0 module roots.
This is a source trace. It establishes dependencies but does not measure
stalls, allocation counts or frame time. No build or test result was added.

**Warm receiver.** `../Scene.cpp:577–638` consumes scene changes and publishes
dirty commands. Material changes scan primitive material users after prior
graph readers finish (533–548). Generation changes, global invalidation and
geometry changes can also visit every primitive (625–631,750–777). The
occlusion flag update resumes at the first unprepared entry (787).
`SceneVisibility.cpp:443–532,563–596` initializes per-view maps and tests
packed bounds. Publication gates static selection. The selected LOD emits
command references and instance data into range packets (318–375).
The merge checks storage and revision, reserves pass arrays and appends
the references (244–301). UE `SceneVisibility.cpp:1269–1326,1450` also
selects and merges packet commands. Keep the publication and borrow checks.

1. **Remove the second static visibility product first.** After relevance,
   `SceneVisibility.cpp:717–731,843–889` walks visible bits to populate
   `SceneInfos` and build requests, then walks the pointers and LOD sections
   again to set `StaticMeshVisibilityMap`. The main view clears the pointer
   list at `SceneRenderPreparation.cpp:210`. Across Engine and Sandbox only
   tests read the mesh map. UE marks it during relevance
   (`SceneVisibility.cpp:1817–1831`) and reads it in `ShadowSetup.cpp:2794`.
   Durin discovers casters independently. Fold counts and requests into
   the visible-bit walk, retire `FirstStaticMesh` and the unused mesh map,
   and restrict pointer materialization to callers that consume it.
   Replace map assertions with selected LOD and command checks. Preserve
   the conditional recovery of provisionally culled primitives (695–708)
   and the visibility-only path without receiver packets.
2. **Check the pass ordering invariant.** Cached draws append their instance
   immediately. Dynamic builds use the current array size, emit consecutive
   indices and append instances after success (`StaticMeshRenderer.cpp:453–461`,
   `MeshPassProcessor.cpp:639–650`). Yet `MeshDrawCommandInstancing.cpp:347–389`
   checks input ordering, conditionally sorts, copies every source even
   for identity mappings, then can sort again and allocate an ordered array.
   UE sorts before culling in `MeshDrawCommands.cpp:1163–1168`. Prove dense
   input across all producers and failure paths before removing the repair
   step. Keep contiguous grouped sources, translucent tie breaks and cascade
   order. Move sort policy out of `ReservePassInputs` (`MeshPassProcessor.h:212`).

**Dynamic and uncached draws.** UE can gather by primitive view mask
(`SceneVisibility.cpp:4661–4717`) and generate commands inside pass setup
(`MeshDrawCommands.cpp:1087,1470`). Durin gathers per view or projection,
allocating shared batch storage per gathered primitive
(`SceneVisibility.cpp:460–468,678–689,972–978`). Each relevance entry also
owns an uncached-index vector even when empty. Sky faces and picking use
the same visibility path (894–906). Picking owns separate ID uniforms and
ranges, while sky capture uses immediate setup.

3. **Separate resource access from command construction.**
   `StaticMeshRenderer.cpp:478–630` first stages dynamic rows for range
   allocation and then revisits requests for material, element, mask and
   pass selection. The render thread builds commands before dispatching
   ordering work (`SceneRenderPipeline.cpp:271–309`). Dynamic passes own
   command deque entries, per-command streams and pass-local pipeline IDs
   (`MeshPassProcessor.cpp:364–395,718–726`). Keep owner-only proxy callbacks,
   material updates, RHI resource creation and whole-mask validation there
   until worker-safe inputs are proven. Measure repeated provider calls in
   split views before sharing any view-dependent LOD or instance runs.

   One concrete duplication occurs before emission. For a valid element
   without a geometry record, `StaticMeshRenderer.cpp:535–540` calls
   `ValidateMeshGeometryInputs` in the Engine module
   (`Private/Rendering/MeshGeometryRecord.cpp:42–59`). This checks resource
   views and calls `Binding.ValidateInputs`. The command builder repeats
   that last call in `HasValidGeometry` (`MeshPassProcessor.cpp:378–386,627–634`).
   The outer input counter misses the inner call. Consolidate the shared
   check while preserving view matching, index bounds, alternate callers
   and rejection of the entire invalid mask before emitting any command.

**Directional casters.** `SceneRenderPreparation.cpp:32–92` calls
`DirectionalShadowView.cpp:630–699` synchronously for each valid light
and view. The scan shares projection work across cascades and retains
off-camera casters. Each cascade owns a pointer list, a relevance array
and its own selection (`SceneVisibility.cpp:981–1041`).

4. **Distinguish discovery from packet work.** UE can partition discovery
   by primitive range or node (`ShadowSetup.cpp:4950–5028,5398–5402`).
   Durin parallelizes selection after discovery. A slow first packet can
   hold later ready command builds behind the ordered wait at
   `SceneRenderPipeline.cpp:298`. Receiver ordering can already run.
   All dynamic rows must exist before the shared upload at 317. Test a
   delayed first cascade with a ready sibling and distinguish gather
   completion from command construction before changing submission order.

**Setup, recording and retirement.** Light visibility joins for family
sorting and directional selection, then each view drains its own relevance
before owner callbacks (`SceneRenderPipeline.cpp:172–185,235–248`,
`SceneVisibility.cpp:642–658,783–818`). Instance setup follows pass ordering
and scene upload. RDG joins setup at execution and limits outstanding
writers (`RenderCore/Private/RDG/RDGExecution.cpp:172,598–650`). Recording
children inherit setup prerequisites. Keep inline and unwind drains
(`MeshDrawCommandInstancing.cpp:37–38,80–105,167,319`), graph-use retirement
on failure, and base and shadow recording completion before output and
feedback publication (`SceneRenderPipeline.cpp:390–424`).

5. **Narrow the direct-ID dependency.** UE can register a deferred batch
   and return before waiting (`InstanceCulling/InstanceCullingContext.cpp:718–732`).
   Durin only coalesces ready peers (`InstanceCulling.cpp:362–385`), but
   the required receiver shares one direct-ID buffer across its passes.
   With a submission context, `MeshDrawCommandInstancing.cpp:434–457,480–495`
   waits on each populated pass before skipping indirect draws. This can
   gate base-pass authoring on later water or translucency work
   (`SceneRenderer.cpp:149–150`). Line 488 covers the no-context branch.
   Hold a later pass in the same view and observe base-pass progress.
   Compare deferred ID production with separate uploads, including extra
   buffers, offset stability, forced runs and direct fallback.

Workspace search of Engine and Sandbox outside third-party code found no
Stage 5 retired types, `PrepareFamilyMeshes`, `FinishViewCollection` or
`StaticMeshRenderPreparation.{h,cpp}`. The remaining visibility product
does not feed command selection. Keep the first gate open for the producer
invariant checks, remaining allocation and wait audit through native RHI
replay, and a final trace after any simplifications. Platform, behavior
and independent timing gates remain open.

#### Stage 7 visibility, ordering and geometry cleanup

Changes on `67183e609`, 2026-12-23. This addresses audit findings 1 and 2
and the duplicate binding check in finding 3. Moving dynamic command
construction onto workers remains separate.

- [x] Remove the second LOD section walk, `FirstStaticMesh` and
  `StaticMeshVisibilityMap`. Finalization counts surviving primitives and
  collects build requests in one packed walk. Only standalone visibility
  queries collect ordered scene pointers. See
  [frame preparation](../Runtime/Rendering/Pipeline/RendererFramePreparation.md).
- [x] Remove the input-order repair sort and source compaction. Cached
  commands append with their input. Successful dynamic masks append one
  input per emitted element in mask order. Setup checks that correspondence
  and applies the receiver permutation only when needed. Shadow depth keeps
  its original order. Reserving capacity no longer controls sorting. See
  [GPUScene](../Runtime/Rendering/Scene/GPUScene.md).
- [x] Remove the outer dynamic stream check and the private geometry
  validator. Unpublished masks use the Engine element and binding checks
  before command emission, including direct processor callers. Published
  elements use the binding checked by `Publish` or `WithBinding`. The
  input counter now observes the processor check.

Interface follow-up. `FMeshDrawCommandBuildInput` carries a typed binding
alongside a batch that already owns its binding. Consider deriving the
typed input once from the batch when revisiting worker-safe construction.
Keep picking offsets independent of instance inputs. The shared direct-ID
buffer and the waits in finding 5 were addressed in the next change.

Win64-Debug-DurinEditor verification on 2026-12-23. All 207 cases passed in
`RendererSceneContractTests`, `RendererSceneVulkanTests`,
`StaticMeshRenderPreparationVulkanTests`, `GPUSceneVulkanTests`,
`DirectionalShadowBaselineVulkanTests` and `ShadowGatherTests`.
Coverage includes packed visibility and HZB recovery, LOD and command reuse,
translucent ordering without reservation and whole-mask rejection of a bad
instance stream. See `Build/.agent-state/logs/20261223-221430-577124-30616-ctest.log`.
This selection leaves the final full-suite, cooked Game and platform gates open.

#### Stage 7 direct instance IDs

Changes on `91954f9d6`, 2026-12-23. Audit finding 5 concerned a wait on
unrelated passes within one view. UE 5.8.2 CL 56702186
`MeshDrawCommands.cpp:1643–1659` and
`InstanceCulling/InstanceCullingContext.cpp:718–732` let a mesh pass
register deferred culling or consume its own setup synchronously.
Durin's RDG upload requires an exact byte range during graph authoring.
Keep the existing deferred manager for compatible GPU work. Assemble
CPU IDs when the raster consumer needs them. This leaves a wait for that
consumer's own setup and can increase the number of small uploads in a
mixed view. No new scheduler, placeholder buffers or frame cache are needed.

- [x] Remove the receiver-wide direct buffer. Declare the stream in the
  consuming draw parameters. Preserve the shared forward and sky stream,
  separate water depth and shading, and retain picking's own ID selection.
- [x] Test only the registered mesh pass when coalescing ready views.
  Resource presence checks read admitted draw bounds without joining
  setup. Preserve direct IDs when a culling batch has no GPU output.
- [x] Keep capture uploads before the six-face timing query. Interleaving
  transfer lists with an active query failed the Vulkan sky capture case.
  Its focused rerun passed after moving uploads ahead of the query.
  See the [GPUScene contract](../Runtime/Rendering/Scene/GPUScene.md).

Win64-Debug-DurinEditor verification on 2026-12-23. All 306 cases passed
in `RendererSceneContractTests`, `RendererSceneVulkanTests`,
`StaticMeshRenderPreparationVulkanTests`, `GPUSceneVulkanTests`,
`DirectionalShadowBaselineVulkanTests`, `ShadowGatherTests`,
`MaterialRenderingVulkanTests`, `WaterSurfaceRenderingVulkanTests`,
`SkyBoxVulkanIntegrationTests` and `EditorRenderingTests`.
See `Build/.agent-state/logs/20261223-222952-049681-44112-ctest.log`.
A gate holds translucency setup while the same receiver's GBuffer batch
publishes direct IDs. Both streams start at zero. A second test checks
contiguous offsets for sky and forward in one raster pass. These checks
cover graph authoring. GPU overlap, upload cost, full-suite and remaining
platform gates are still open.

#### Stage 7 dynamic command generation

Changes on `4b7cfeaa1`, 2026-12-23. Finding 3 continued. In UE 5.8.2
CL 56702186, `MeshDrawCommands.cpp:1087–1168,1470` runs dynamic command
generation inside `FMeshDrawCommandPassSetupTask` before sorting and
instance setup. Durin still needs the uploaded scene for instance setup.

- [x] Capture material selection, collection ranges, geometry and element masks
  on the render thread. Generate dynamic and uncached commands in the same
  receiver or cascade task that orders cached commands. Keep picking and
  six-face capture generation synchronous. An empty build list skips capture.
- [x] Schedule instance setup with the existing task prerequisite, including
  single-element dynamic work. Keep pending draw bounds separate from final
  source counts. Read the exact GBuffer count for feedback during recording.
- [x] Reduce successful masks in source order after graph authoring, counting
  water depth and shading once for section totals. Views with local lights
  need receiver results earlier for lighting selection.

The existing task launch and RDG prerequisite APIs cover this dependency.
Measure the remaining local-light wait, serial capture and per-mask storage
against Stage 0. One large pass still has one command writer. No speedup
claim or platform closure follows from the scheduling change.

Win64-Debug-DurinEditor verification on 2026-12-23 passed all 307 cases in the ten targets
listed under [direct instance IDs](#stage-7-direct-instance-ids).
`FGPUSceneTests.DynamicGenerationPrecedesPassSortAndDoesNotBlockAnotherPass`
holds generation in one pass while a second pass finishes without admitting
any commands. It checks the pending bound, final count, sorted source IDs
and mixed cached and dynamic order. See
`Build/.agent-state/logs/20261223-225830-291348-31904-ctest.log`.

#### Stage 7 parallel shadow discovery

Changes on `e545af925`, 2026-12-23. Finding 4 compared with UE 5.8.2
CL 56702186, `ShadowSetup.cpp:5328–5378,5457–5474,5476–5580`.
Use the packed primitive path of `GatherShadowPrimitives`. The renderer has
contiguous scene arrays and needs no spatial index for this path.

- [x] Overlap discovery with receiver visibility. Classify ranges of 256
  primitives across the enabled cascades of a light, projecting each box
  once per distinct basis. Merge lists and callback offsets in range order.
  Keep one scene traversal per light and view, including off-camera casters.
- [x] Let each resolved cascade own its gather packet. Release it after
  pass input capture. Drain outstanding discovery and selection on abort.
  Read bias from the fitted projection and reduce build results from the
  pass set. See the [shadow contract](../Runtime/Rendering/Features/DirectionalShadows.md).

Discovery joins before thread-bound callbacks. Command construction still
consumes cascades in projection order for deterministic GPUScene allocation.
Measure that wait, range storage and the ordered merge against Stage 0 before
changing the submission order. Full-suite and platform gates remain open.

Win64-Debug-DurinEditor verification on 2026-12-23 passed all 308 cases
in the ten targets listed under [direct instance IDs](#stage-7-direct-instance-ids).
See `Build/.agent-state/logs/20261223-231037-534686-43704-ctest.log`.
The 513-primitive test checks ordered membership, thread-bound indices,
disabled cascades and totals across two full packets and a tail. The Vulkan
baseline adds 256 hidden casters between visible meshes. Color and atlas
depth match the small scene byte for byte, with equal draw counts in all
three cascades.

#### Stage 7 closing audit and diagnostic comparison

Reviewed `68c826c8b` on 2026-12-23 against installed UE 5.8.2 CL 56702186.
Stage 0 traced source paths. It did not time this revision pair. The Stage 4
and 5 comparison available here is command work. Every run below reproduced
151 reports of 2,048 static hits on the 512-primitive three-cascade workload,
including 1,536 shadow hits, zero misses and no warm material, pipeline,
binding or dynamic build work. This rules out repeated command construction
as the explanation for this fixture's preparation cost.

**Controlled comparison.** Win64-Debug-DurinEditor, RTX 3090 driver 616.64,
`DirectionalShadowPerformanceVulkanTests --report` with
`DURIN_MESH_WORK_COUNTS=1`. Each run used 30 warm-up and 120 measured frames
per configuration at 1920×1080. A used the checked-in implementation. B
forced the inline branch in `LaunchShadowGather` and the single range in
`PrepareDirectionalShadowCasterTable`. Both retained cascade selection
tasks, cache publication and recording. Five boxes already run inline.
The separate opt-in occlusion case was skipped. Local logs are under
`Build/Stage7Audit/<run>/LastTest.log`. Times are µs, median / p95, per
run for three cascades. The submission and GPU columns are medians in ms.

| Run | 512 discovery | 512 logical preparation | 5 discovery | 512 submission | 512 shadow GPU |
|---|---:|---:|---:|---:|---:|
| A1 | 830 / 1,225 | 2,255 / 2,959 | 37 / 51 | 46.73 | 45.54 |
| B1 | 1,002 / 1,575 | 1,891 / 2,857 | 27 / 58 | 51.50 | 50.60 |
| B2 | 946 / 1,328 | 1,725 / 2,449 | 29 / 51 | 40.54 | 40.34 |
| A2 | 630 / 825 | 1,469 / 1,952 | 32 / 62 | 210.51 | 202.34 |

Discovery medians favored A in both comparisons. Logical preparation
changed direction. Its accumulated timers include setup and pass input
capture but exclude the waits before those inputs are consumed. GPU usage
was 45% before the first run and 73% after A2. These are diagnostic results.
Do not infer frame speedup, regressions or a new scheduling threshold from
them. Rerun in a quiet optimized lane with identical instrumentation.

**Where the render thread spent time.** A separate paired run used temporary
thread-local nanosecond counters, removed after measurement. Time from entry
to `BeginInitViews` through return from `EndInitViews` includes the owner
work. Time an incomplete task from the readiness check through return from
`Wait`. The caller can execute prerequisites during that interval
(`Core/Private/Tasks/TaskPrivate.cpp:104–126,452–475`). Treat these as
elapsed dependency costs. They do not establish CPU idle time.

| Scope in µs, median / p95 | SerialProbe | ParallelProbe |
|---|---:|---:|
| InitViews, 5 boxes × 3 cascades | 813 / 1,080 | 711 / 924 |
| InitViews, 512 × 1 | 2,671 / 4,046 | 2,830 / 4,090 |
| InitViews, 512 × 3 | 6,214 / 7,639 | 5,303 / 6,413 |
| Discovery join, 512 × 3 | 0 / 0 (inline) | 916 / 1,166 |
| Sum of cascade readiness waits, 512 × 3 | 1,328 / 1,986 | 1,254 / 1,740 |
| Recording publication calls in FinishViews, 512 × 3 | 39 / 73 | 29 / 62 |

In ParallelProbe the discovery join and at least one cascade wait occurred
in all 120 measured 512 × 3 frames. Their per-frame sum was 2,156 / 2,722 µs,
with median share 40.3% of InitViews. The median number of incomplete
cascades encountered was two. The corresponding five-box joins cost zero
because that work ran inline. Direct-ID assembly encountered pending setup
in 4/120 frames (maximum 82 µs) and appended zero CPU IDs on 512 × 3.
An earlier instrumented run (`Probe`) encountered 12/120. This workload
exercises the GPU path. CPU fallback and mixed dynamic scenes need separate
measurements. The variation in the unchanged five-box control also limits
interpretation of the single paired run.

Local evidence uses the last 120 of 151 reports per block in
`Build/Stage7Audit/{SerialProbe,ParallelProbe}/LastTest.log`. Pair
`AuditInit` and `Stage7Audit` by ordinal. The latter records cascade count,
relevance, discovery, cascade, ID and publication times in ns, cascade and
ID wait counts, cascade relevance bytes, candidate pointer capacity in
bytes, direct ID count and the sizes of relevance, instance and visible
command records. Percentiles use nearest rank. Logging followed the timed
regions. The probe and serial control left no production switches.

**Priorities for the next changes.** Durin paths below use the Stage 0
renderer root. These items are open follow-ups, ordered by measured impact
or the strength of the source evidence.

1. **Remove the early shadow join where callbacks permit.**
   `SceneVisibility.cpp:761–789` classifies a single view below 1,024
   primitives inline. At 512, classification has already run when
   `SceneRenderPipeline.cpp:234–244` launches discovery. The latter starts
   a per-view task, runs a blocking range loop per light, merges the lists
   and starts selection per cascade. `SceneRenderPreparation.cpp:143–213`
   waits for the entire view even when there are no thread-bound callbacks.
   `SceneRenderPipeline.cpp:281–301` then waits in projection order.
   First try consuming discovery just before the material drain in
   `EndInitViews`. For scenes already known to need no owner callbacks,
   test deferral until after receiver setup dispatch. Do not add another
   scan to detect that case. Verify material publication order,
   callbacks on abort and stable GPUScene offsets. Preserve projection
   order until a delayed-first-cascade test proves a benefit to reordering.

2. **Reduce shadow list copies and repeated projection scans.**
   UE `ShadowSetup.cpp:4981,5137–5139,5246–5264,5368–5370,5460–5471`
   tests the relevant whole-scene shadows inside a primitive packet and
   finalizes packet outputs. Durin scans once per selected light per view.
   `DirectionalShadowView.cpp:645–742` allocates a full caster table per
   range, counts, reserves and copies candidate pointers into a second
   set of lists, then `SceneVisibility.cpp:941–978` revisits members.
   Preserve the shared basis calculation. For the measured 512 × 3 case,
   the merged lists alone reserved 12 KiB of pointers. The three relevance
   vectors held 120 KiB (1,536 × 80 B), even for fully cached subjects.
   The receiver adds 40 KiB. These are payload sizes, excluding allocator
   overhead and spare capacity. First use local relevance for cached-only
   subjects and retain stable entries only for uncached and dynamic work.
   Test collecting across lights in the existing range loop before adding
   any spatial structure. Keep the cascade's single packet owner and early
   release at pass capture.

3. **Stop reconstructing the build list from every visible primitive.**
   `SceneVisibility.cpp:437–493,565–572,685–741` initializes relevance
   for the full packed scene, gathers facts by range and walks the visible
   bits again for counts and requests. HZB invalidation can add a repair
   walk. The old parallel scene-pointer list is absent on production views.
   UE `SceneVisibility.cpp:1450–1477,2257–2274` reserves and merges pass
   lists including build requests. Collect requests and counts in existing
   range outputs, preserving HZB repair and the standalone query. Keep
   `AppendStaticCommands`' count pass over lists to reserve once.

4. **Simplify the dynamic handoff.** UE `MeshDrawCommands.cpp:606–698`
   and `1087–1168` consume batches and build requests before sorting and
   instance setup. Durin correctly shares generation and sorting, but
   `StaticMeshRenderer.cpp:376–401,479–511,599–681` stages GPU rows,
   revisits requests, keeps a deque per pass set plus per-pass pointer
   vectors and moves the original requests with nulled relevance into
   statistics. Water success relies on adjacent mesh/index pairs.
   `DynamicCommands` has one observed owner despite shared ownership.
   Keep pass-owned inputs and retained uniforms. Try a single owned
   context with explicit source ranges for reduction. Avoid retaining
   consumed relevance pointers. A visible local light currently joins
   every dynamic receiver setup for two lighting flags
   (`SceneRenderPipeline.cpp:310–312`). Test a delayed unrelated pass
   and failed lit shaders before narrowing that dependency. The warm
   static results give no estimate of dynamic savings.

5. **Keep the deferred culling boundary explicit.** UE
   `InstanceCulling/InstanceCullingContext.cpp:718–732,989–1057`
   can bind deferred output before processing batches. Durin's
   `InstanceCulling.cpp:365–414` searches and erases pending batches per
   consumer and copies ready entries. `MeshPassProcessor.cpp:1009–1023`
   builds a temporary ID vector. `MeshDrawCommandInstancing.cpp:431–457`
   joins setup even to discover a GPU-only stream. Exact byte sizing
   currently precedes RDG upload. Avoid another receiver-wide wait or
   placeholder buffer. Measure direct fallback before changing RDG.
   The pending draw bound in `MeshPassProcessor.h:196–203` can also cause
   speculative water resource preparation when all dynamic builds fail
   (`SingleLayerWaterRendering.cpp:182–201`). Test that case separately.

**Remaining boundaries.** Scene publication is dirty-list based
(`../Scene.cpp:577–636,745–793`, `../GPUScene.cpp:346–351`). Generation
changes, geometry edits and occlusion invalidation can revisit the scene.
Repeated cache waits usually check an empty handle after the first drain
(`MeshPassProcessor.h:293–298`). Retain mutation and standalone-reader
guards. A completed prerequisite check is not evidence of a stall.
Sorting can allocate another ordered source vector. The measured source
and visible records are 72 and 48 B respectively, or 240 KiB for 2,048
uncompacted entries before extra sort storage. Instance setup still needs
the uploaded scene. Recording uses per-range lists and shared result storage
(`MeshDrawCommandInstancing.cpp:51–111,340–428`).

RDG drains execute prerequisites and publishes per-pass recording results
(`RenderCore/Private/RDG/RDGExecution.cpp:172`, `RDGParameters.cpp:823–849`).
The RHI translates list slices with dependencies. The wait at
`RHI/Private/RHICommandList.cpp:1936` belongs to cancellation. Serial and
parallel replay at 2024–2070 retain replay storage. Vulkan creates a
secondary context and pending graphics/compute state per parallel context
(`VulkanRHI/Private/VulkanContext.cpp:183–208`). Native completion uses
timeline or fence waits (`VulkanQueue.cpp:364–384`). No per-draw GPU
stall follows from these sites. Allocation event counts, task execution
versus sleep, queue pressure, mixed-view timing, optimized acceptance and
Metal replay remain unmeasured. Keep the Stage 7 gates open.

After removing all temporary edits, a rebuild and rerun with work counts
unset passed the 128-primitive and five-box cases (384 and 10 shadow hits,
zero misses). See `Build/Stage7Audit/Restored/LastTest.log` and
`Build/.agent-state/logs/20261223-232558-624249-51856-ctest.log`.
Engine and Sandbox source and test searches found no remaining
`PrepareFamilyMeshes`, `FinishViewCollection`, `FFrameMeshCommandBuildContext`,
`Logical.Casters` or includes of `StaticMeshRenderPreparation.h`.

#### Stage 7 unified shadow gather

2026-12-23, `d11d28f44` plus this change. Followed UE 5.8.2
`ShadowSetup.cpp:5137–5139,5246–5264,5368–5370,5460–5471` for packed
primitive ranges, testing projections inside the primitive loop and
finalizing range outputs. Durin's scope is one view and its selected
directional lights. The receiver still has its own visibility pass.

- [x] Replace discovery and per-cascade readiness waits with one gather
  result per participating view. Publication precedes selection. The
  render thread consumes the result before deferred material updates
  and dynamic GPUScene writes because callbacks can introduce materials
  and workers can read existing instance rows. The range loop still
  joins inside the gather. Aborted submissions drain outstanding work.
- [x] Select commands in the same traversal across lights and cascades.
  Each cascade owns packed range outputs until pass capture. Removed
  candidate merging, callback index remapping, cascade tasks and full
  membership relevance arrays. On the cached 512 × 3 fixture this removes
  the old 12 KiB merged pointer payload and 120 KiB relevance payload.
  These are structural sizes. Range outputs, command storage and sparse
  dynamic or uncached build requests still allocate.

Win64-Debug-DurinEditor passed 308 cases across RendererSceneContractTests,
RendererSceneVulkanTests, StaticMeshRenderPreparationVulkanTests,
GPUSceneVulkanTests, DirectionalShadowBaselineVulkanTests, ShadowGatherTests,
MaterialRenderingVulkanTests, WaterSurfaceRenderingVulkanTests,
SkyBoxVulkanIntegrationTests and EditorRenderingTests. Coverage includes
publication ordering, inline and shutdown paths, multiple lights, disabled
cascades, packed order, callback affinity and cached command reuse.
See `Build/.agent-state/logs/20261223-234216-701728-49580-ctest.log`.

**Timing check.** Repeated the closing audit's Debug Vulkan report with
two scheduler workers, work counts enabled and the same last 120 frames
per block. Temporary `Stage7Unified` rows record InitViews and time inside
the gather result call in ns. The earlier ParallelProbe measured the sum
of both wait sites. These durations include any task execution during
the wait. All times below are median / p95 in µs (nearest rank).

| Local run under `Build/Stage7Audit` | InitViews 512 × 1 | InitViews 512 × 3 | Shadow joins 512 × 3 | InitViews 5 × 3 |
|---|---:|---:|---:|---:|
| ParallelProbe, before | 2,830 / 4,090 | 5,303 / 6,413 | 2,156 / 2,722 | 711 / 924 |
| UnifiedProbe, 256 per range | 3,282 / 5,136 | 6,261 / 7,797 | 3,206 / 3,870 | 694 / 986 |
| Unified128, 128 per range | 2,901 / 5,178 | 6,053 / 7,550 | 3,074 / 3,719 | 775 / 1,061 |
| UnifiedOverlap, receiver tasks at 512 | 2,246 / 3,439 | 5,475 / 6,909 | 2,387 / 3,244 | 875 / 1,089 |
| UnifiedOverlap2, repeat | 4,063 / 5,044 | 8,734 / 10,451 | 3,402 / 4,316 | 1,116 / 1,447 |

The retained configuration measured a longer critical path than the
earlier baseline. The single join includes command selection and leaves
less overlap with receiver pass setup. Smaller packets gave limited
relief. Changing receiver scheduling affected unrelated views and did
not reproduce a consistent gain. Kept UE's default packed size of 256
and Durin's existing single-view receiver threshold of 1,024. The control
also varied and shadow GPU medians ranged from 32 to 163 ms. Treat this
as a regression signal pending paired optimized runs on an idle host.

Each new `LastTest.log` contains 151 reports with 2,048 hits and no warm
builds on 512 × 3, including 1,536 shadow hits. The five-box case had
10 shadow hits. Both had zero misses. Removed all temporary probes.
The performance CSV now uses `gather_ns` because the measured interval
includes command selection and immutable providers. Older discovery-only
figures cannot be compared directly.

Final rebuild and rerun of the ten targets above plus
`DirectionalShadowPerformanceVulkanTests` passed 310 cases. The opt-in
occlusion timing case was skipped. With work counts unset the 128-primitive
and five-box runs reported 384 and 10 shadow hits with zero misses.
See `Build/.agent-state/logs/20261223-235004-562356-35436-ctest.log`.
The full Stage 7 acceptance matrix remains open.

#### Stage 7 receiver and shadow overlap

2026-12-24, `3d59e2aef` plus this change. UE 5.8.2 CL 56702186
`SceneVisibility.cpp:4932–4944` sets up mesh passes at receiver collection
completion. `DeferredShadingRenderer.cpp:2218,2760–2764` defers shadow
completion in deferred shading. Durin still needs cascade inputs before
freezing the family's shared GPUScene upload.

- [x] Launch parallel visibility immediately. Defer inline receiver work
  to `ProcessRenderThreadTasks` after shadow launch. Dispatch all receiver
  pass setups before joining each view's gather. Finish owner callbacks
  during range handoff. Preserve abort draining and the existing 256 and
  1,024 primitive thresholds for shadow packets and receiver scheduling.
- [x] Finish direct sky updates before borrowing packed scene arrays.
  Sky capture can publish scene changes. Scene publication supplies static
  commands. Receiver and post-process requests drain before receiver setup.
  Late shadow materials use the existing shader-map check and deferred
  uniform publication in `BuildMeshPasses` before pass inputs are retained.
- [x] Keep GPUScene row reads out of gathering. At pass capture the render
  thread checks activity with the same persistent ID lookup used for
  binding. Dynamic appends can relocate rows during gathering. The family
  still uploads once after the final cascade. No row snapshot is needed.

**Diagnostic comparison.** Win64-Debug-DurinEditor, Vulkan, two workers,
`DirectionalShadowPerformanceVulkanTests --report` with
`DURIN_MESH_WORK_COUNTS=1`. Timed the same InitViews and gather result
scopes as the preceding check. Each row is a separate run in execution
order. Local evidence is in `Build/Stage7Audit/<run>/LastTest.log`.
Use the last 120 of 151 `OverlapTiming` pairs per block, in ns, nearest
rank. The table shows median / p95 in µs.

| Run | InitViews 512 × 1 | InitViews 512 × 3 | Join 512 × 3 | InitViews 5 × 3 |
|---|---:|---:|---:|---:|
| BeforeOverlap | 2,366 / 3,658 | 4,100 / 6,681 | 1,947 / 3,597 | 848 / 1,530 |
| AfterOverlap | 1,696 / 2,963 | 2,874 / 4,030 | 611 / 1,233 | 557 / 804 |
| AfterOverlap2 | 1,897 / 2,812 | 3,162 / 4,632 | 700 / 2,097 | 536 / 836 |
| BeforeOverlap2 | 2,523 / 4,149 | 3,653 / 4,494 | 1,778 / 2,289 | 510 / 782 |

Both new runs reduced the median critical path and join time. The second
new run moved the inactive-row check from pass submission into persistent
ID resolution. The cached workload does not exercise that branch. Every
run retained 151 reports of 2,048 hits including 1,536 shadow hits with
zero misses or warm builds. GPU shadow medians were 22–24 ms. The control
and p95 varied. Optimized mixed-scene timing remains open.

Removed the probes and rebuilt the preceding eleven targets. All passed
(310 cases, one opt-in occlusion timing skip). Coverage includes inline
receiver collection with pending shadow publication, per-instance rejection
with a drawable sibling, picking, material and sky rendering. See
`Build/.agent-state/logs/20261224-032333-848477-54744-ctest.log`.

#### Stage 7 receiver relevance packets

2026-12-24, `542bd5b1c` plus this change. UE 5.8.2 CL 56702186
`SceneVisibility.cpp:1450–1477,2254–2284` gathers build requests in
packets and reserves the combined lists before finalization. Durin
keeps one request per primitive until pass selection expands its batches.

- [x] Count visible and draw-relevant primitives during classification.
  Emit dynamic and uncached requests in each existing range. Allocate
  static command storage on first use. If publication is pending, retain
  packed indices starting at the first unresolved static primitive so the
  continuation preserves order. The view still owns the relevance map.
- [x] Remove the visible-bit walk from `FinalizeRelevance`. Finish owner
  callbacks only in ranges that need them. Transfer the sole contributing
  vector or reserve once and append in range order. Only the standalone
  visibility query reconstructs the ordered scene pointer list.
- [x] On HZB batch rejection, recover only missing bits in affected ranges
  after relevance completion. Sort a range's requests only when recovery
  mixes new and existing requests. A two-view test checks provisional and
  restored masks, pending publication, uncached and dynamic request order,
  counts and definite visibility. The 1,025-primitive test checks sparse
  request ownership across three ranges with a delayed provider.

**Diagnostic comparison.** Win64-Debug-DurinEditor, Vulkan,
`DirectionalShadowPerformanceVulkanTests --report` with
`DURIN_MESH_WORK_COUNTS=1`. Temporary `FinalizeTiming` rows measured ns
after `Complete()` through the final count check and reported request count.
The table uses the last 120 of 151 rows per block in
`Build/Stage7Audit/<run>/LastTest.log`, nearest rank, median / p95 in µs.

| Run | 512 × 1 | 512 × 3 | Five boxes × 3 |
|---|---:|---:|---:|
| FinalizeBefore | 8.5 / 10.3 | 10.4 / 16.1 | 2.0 / 2.9 |
| FinalizeAfter | 1.7 / 2.4 | 2.7 / 4.5 | 1.4 / 2.2 |
| FinalizeAfter2 | 1.7 / 2.8 | 2.6 / 4.1 | 1.8 / 3.1 |

The repeat included lazy command storage and skipped owner scans for
worker-only ranges. All runs retained 151 reports of 2,048 cache hits on
512 × 3, including 1,536 shadow hits and zero warm builds. These timings
isolate the serial tail with empty request lists. They exclude classification,
waiting and the cost of merging nonempty ranges. Mixed-scene allocation
counts and optimized end-to-end timing remain open.

Removed the probe and finalized request storage transfer. The preceding
eleven targets plus WaterZoneVulkanTests passed 311 cases with one opt-in
occlusion timing skip. Rebuilt and reran DirectionalShadowBaselineVulkanTests
after adding the provisional mask assertion. See
`Build/.agent-state/logs/20261224-034355-196264-25124-ctest.log` and
`Build/.agent-state/logs/20261224-034509-259744-51768-ctest.log`.

#### Stage 7 dynamic pass handoff

2026-12-24, based on `f9907b7e0` plus this change. Compared UE 5.8.2
`MeshDrawCommands.cpp` lines 606–698 and 1087–1168 and `GPUScene.cpp`
lines 225–258. Durin keeps one contiguous allocation per view or cascade
within the family submission and passes original mesh batches to setup.

- [x] Count admitted dynamic batches during collection. Reserve by count
  and write batch payloads while consuming build requests. Remove the row
  copy and the preliminary walk over primitives and batches.
- [x] Move command inputs into each pass task. Release the ordered request
  array before dispatch. Reduce results by primitive range, counting a
  water mask once across independent depth and shading builds.
- [x] Verify partial write rollback, incomplete upload rejection and
  disjoint receiver and cascade intervals in a mixed instance scene.

The same twelve targets as the receiver packet change passed 311 cases
with one opt-in timing skip. See
`Build/.agent-state/logs/20261224-044952-685860-42480-ctest.log`.
The local-light receiver wait remains open. This run did not measure
optimized mixed-scene latency or allocation counts.

#### Stage 7 local-light relevance

2026-12-24, based on `787fc77bb` plus this change. UE 5.8.2 collects
shading model relevance in `SceneVisibility.cpp` lines 1408 and 2086.
Durin uses its existing pass mask because grid and volume consumers
depend on the selected mesh pass.

- [x] Merge lit cached selections and queued dynamic requests into
  `LitMeshPassMask`. Forward and sorted translucency require a grid.
  GBuffer follows the deferred split. Remove the receiver join from
  `EndInitViews` and drop the local receiver wrapper.
- [x] Reduce receiver and cascade results at telemetry publication after
  recording, only for statistics or an active sink. Move skipped GBuffer
  counts out of recording and reuse each pass's setup handle. Picking and
  capture retain synchronous failure reporting.
- [x] Check that a visible point light sees GBuffer relevance while
  dynamic results still await reduction. Check final build counts and
  direct versus GPU-culled output.

Requests rejected during material selection do not mark the pass.
A later generation failure can leave lighting resources unused.
No artificial task delay or optimized timing comparison was run.
The preceding twelve targets plus GBufferQualificationTests and
VolumetricCloudSceneVulkanTests passed 315 cases with one opt-in timing
skip. See `Build/.agent-state/logs/20261224-050651-822900-9480-ctest.log`.
Reran StaticMeshRenderPreparationVulkanTests with one point light and
opaque volumes. Missing translucent shaders produced zero grid bytes.
Admitted translucency produced one 64-byte record. See
`Build/.agent-state/logs/20261224-050924-268303-6708-ctest.log`.

#### Stage 7 final source review

2026-12-24, Durin `fefdbecac` against UE **5.8.0 CL 53629095**.
Earlier 5.8.2 comparisons retain their original scope. This source review
led to [one shadow packet walk and lazy diagnostic counts](#stage-7-shadow-and-instance-simplifications).
The [deferred culling audit](#stage-7-deferred-culling-audit) supersedes
the direct-ID flag and single-batch shortcut. The
[Stage 0 reconciliation](#stage-7-reconciliation-against-stage-0)
tracks the remaining work and synchronization decisions.

#### Stage 7 shadow and instance simplifications

2026-12-24, Durin `f93ac8625` plus this change.

- [x] Consume each shadow packet in one walk. `AppendToSelection` transfers
  cached commands, counts worker output and gathers missing render-thread
  providers while appending ordered requests. Cascade-local packets own
  the referenced items through `BuildMeshPasses`. Tests check mixed
  provider order across ranges, borrowed items and cached LOD selection.
- [x] Count source instances for admission diagnostics only on rejection.
  Keep the admitted run count, overflow checks and rollback in
  `FInstanceCullingContext::SetupDrawCommands`. No new flags or paths.

Win64-Debug-DurinEditor passed 211 cases across RendererSceneContractTests,
RendererSceneVulkanTests, ShadowGatherTests, StaticMeshRenderPreparationVulkanTests,
GPUSceneVulkanTests and DirectionalShadowBaselineVulkanTests. See
`Build/.agent-state/logs/20261224-112443-082556-31092-ctest.log` and
`Build/Win64-Debug-DurinEditor/Testing/Temporary/LastTest.log`.
This bounded run covers correctness only. Final platform gates remain open.

#### Stage 7 deferred culling audit

2026-12-24, same Durin inputs and UE 5.8.0 CL 53629095. Source trace only.
UE culling files below are under `Renderer/Private/InstanceCulling`.
Durin RDG files are under `RenderCore/Private/RDG`. This section records
prerequisites for moving the wait. No deferred resource API was added.

**UE producer to consumer**

1. `MeshDrawCommands.cpp:1168,1491–1508,1643–1660` separates pass setup
   from publishing dynamic instance offsets after GPUScene upload.
   `InstanceCullingContext.cpp:283–300` consumes the setup callback once.
   `DeferredShadingRenderer.cpp:2259,3821–3824` starts batching after view
   and scene updates and can start a new interval after GPUScene writes.
   `InstanceCullingManager.cpp:94–121` checks GPUScene, batching policy,
   immediate mode, registered views and instance availability.
2. For eligible normal passes, `InstanceCullingContext.cpp:717–734`
   binds shared graph handles and registers the actual output parameters.
   Synchronous consumers still wait locally. `InstanceCullingMergedContext.cpp:162–222`
   queues pending setups separately, bins by culling inputs and excludes
   empty work from totals. At merge (30–156) it joins pending prerequisites,
   reserves once, appends even a single batch, rebases indices and writes
   instance and argument byte offsets through each registered result.
3. `InstanceCullingContext.cpp:989–1019,1047–1067,1133–1151,1255–1260`
   shares one guarded merge across callbacks for element counts, upload
   pointers, byte sizes and dispatch groups. It also finalizes per-bin
   shader parameters and readback offsets. The merge closes registration.
4. UE `RenderCore/Public/RenderGraphBuilder.inl:87–96,411–419` retains
   size and upload callbacks. In `RenderCore/Private/RenderGraphBuilder.cpp:1852–1856,
   1896–1900,1983–1989,2758–2759,3580–3588` descriptor finalization precedes
   dependent uploads and pooled allocation. `RenderGraphResources.cpp:215–223`
   clamps physical element count to at least one and clears the callback.
   Logical work can still be empty.

**Durin before the migration.** `InstanceCulling.cpp:354–420` coalesces ready peers.
The required pass enters `AppendInstanceIds` before the manager reads
admission and runs (`MeshDrawCommandInstancing.cpp:431–456`). Even a
visible-only stream can join setup here. The merge captures group count
by value and fills slices (425–552). GBuffer and shadow passes copy those
results (`GBufferRendering.cpp:141,163–169`, `DirectionalShadowRendering.cpp:56`).
`MeshDrawCommandStats.h:65–86` snapshots expected arguments and registers
a readback root. Delaying only the manager's writes leaves stale consumers.
The next section owns the replacement design.

#### Stage 7 RDG buffer design

Architecture review, 2026-12-24, Durin `5d34518c6` and UE 5.8.0
CL 53629095. Source paths in this section use each engine's
`Runtime/RenderCore` unless qualified. This revises the previous design
before implementation. The [runtime contract](../Runtime/Rendering/Pipeline/RenderGraph.md#resource-contract)
describes the shipping behavior.

**Decision.** Separate logical graph dependencies from physical buffer
extent and binding ranges. Compile the dependency graph while independent
setup produces dimensions and data. Replace APIs and migrate their callers
where they conflate these responsibilities. Keep one logical resource,
one pass access state per buffer and one source for each final binding.
Do not require a fixed-range refactor or a global size wait as a first step.

**Evidence for the boundary**

- UE `Private/RenderGraphBuilder.cpp:2358–2373,2462–2512` collects buffer
  access and producer edges by identity and pipeline. `FinalizeDescs`
  (1852–1856) can overlap `Compile` (1902). Upload submission depends on
  descriptor completion (1896–1900), pooled buffer allocation waits at
  1983 and native views use the backing (4830–4875). The parallel path
  permits overlap even though inline execution can finish sizes first.
- Durin already combines access per buffer. `Private/RDG/RDGCompile.cpp:97–131`
  retains the prior producer on full and partial writes. A discard UAV
  normalizes to a logical write (309–330). The extent comparison at
  402–408 limits **physical discard**. It need not gate producer edges.
  Keep the input requirement for reads and combined read/write uses,
  including disjoint siblings. A sibling write cannot supply a read.
  Keep texture subresource and attachment rules intact.

**Target ownership and execution order**

| Owner | Inputs and output | First consumer that needs completion |
|---|---|---|
| Pass declaration | Fixed resource identities, access, read/write intent, view references, pipeline, roots and explicit order | Dependency analysis |
| Dependency compiler | Producer edges, retention and logical lifetimes from declared uses, including whole-parent exports | Physical scheduling |
| Setup producer | Final counts, upload storage, batch offsets and dispatch dimensions, published once for its consumers | The dependent allocation, upload, binding or dispatch |
| Resource finalization | Checked buffer descriptions and exact binding intervals from completed results | Physical discard, barriers, upload grouping, aliasing and allocation |
| Recording | Resolved views, uniforms, indirect slices, readback and dispatch arguments | Existing RHI submission and completion |

1. **Declare once.** Keep `SetupPassResources` responsible for ownership,
   usage, access compatibility, direct permissions and reference counts.
   Lower each binding to its parent and declared intent without reading
   size. Keep export as a logical terminal read. Derive producer
   requirements from access intent. Export construction and hazard
   analysis use buffer identity. Fixed-size declarations still validate
   ranges during authoring. No second lowering into a shadow graph,
   replay of `AddAccess` or list of per-field patches.
2. **Schedule independent work.** Start descriptor producers as soon as
   their inputs are sealed. Share one completion and immutable result
   among all outputs of a merge. Use existing setup prerequisites and
   graph ownership. Only work that determines logical declarations may
   block dependency compilation. Keep size producers out of the unconditional
   compile drain (`RDG.cpp:190–225`). Workers never add passes or mutate
   compiler state. Inline execution uses the same producer. A test that
   holds a size producer must observe dependency work progressing.
3. **Join at the physical boundary.** Keep lifetime collection and
   compatible read merging together. Both are size-independent.
   Finish range-dependent work before
   `PrepareBarriers` materializes extents and upload batch bytes, or
   allocation chooses compatible backing. Schedule independent resolution
   from actual prerequisites. Reuse completed results and never wait
   inside field enumeration. All declarations, including culled ones,
   must validate before publishing a compiled plan. Only retained uses
   acquire backing. No unresolved fields reach capture or recording.
4. **Use one binding contract.** Keep invariant descriptor properties
   available during authoring. The graph owns final byte capacity. Fixed
   and imported buffers already have it. A deferred element count uses
   checked multiplication by element width before narrowing to 32 bits.
   Raw or indirect element width can differ from stride. Replace public
   reads of provisional sizes and copied unresolved offsets with one
   checked range abstraction for views, uniforms, copy, indirect and
   readback. Represent whole-parent intent, literal intervals and slices
   of producer results. Resolve exact nonempty intervals once. Preserve
   early errors for known invalid inputs, all-build bounds checks, RHI
   alignment and format rules, and debug overlap checks between fixed
   and deferred siblings in either order. Capture and command authorization
   consume these same intervals (`RDGDiagnostics.cpp:14–64`,
   `RDGExecution.cpp:468–481,874–885`).
5. **Keep one upload path.** UE accepts separate count, data and size
   callbacks (`Public/RenderGraphBuilder.inl:84–98,411–427`). Durin can
   derive a complete upload's extent from the owned payload after an
   element divisibility check. Partial uploads retain independent parent
   capacity. Preserve the ordinary transfer declaration, exact destination,
   immutable `FRHIBufferUploadData` ownership through RHI use, batching
   limits and copy overlap checks. Only a sole discard write covering
   the final parent can discard its prior contents. Never infer full
   overwrite from several partial fields.

**Renderer migration and remaining blockers**

- Replace readiness-based peer scans with registration by compatible
  pass, queue, scene revision and culling inputs. Seal before the first
  dependent resource resolution. Register actual consumer outputs, as
  UE does in `InstanceCullingMergedContext.cpp:133–137`. Generate CPU IDs
  from final stream selection in pass setup. Keep overflow and unsupported
  draws in that same selection. Remove the separate render-thread ID walk,
  early count snapshots and manager-only offset copies when their users
  switch. Visibility statistics consume the final slice and expected
  arguments while retaining draw completion and cancellation.
- **Batch capacity.** Durin `Renderer/Private/Renderers/InstanceCulling.h:19–28`
  packs 16-bit indices local to a context. `InstanceCulling.cpp:439–463`
  and `Engine/Shaders/Slang/InstanceCulling.slang:62–99` add separate
  argument and output bases. Preserve the 65,536-candidate and 4 MiB
  admission limits per context. The same candidate ceiling on the sum
  at line 409 is a separate policy. Verify aggregate byte offsets,
  storage limits and `MaxComputeWorkGroupCount` before relaxing it.
  Prefer stable logical batches with dispatch dimensions derived from
  final group counts. The current shader indexes only `groupId.x`.
  Splitting a dispatch needs a proven group base or wrapped indexing.
  If resource identity must change, partition before declaration using
  supported limits. Never add graph nodes from a size callback.
- **Empty work.** UE clamps physical capacity to one element and can skip
  a zero-byte upload (`Private/RenderGraphResources.cpp:215–223`,
  `Private/RenderGraphBuilder.cpp:2756–2766`). Durin models uploads as
  producer passes. A skipped copy cannot establish initialized contents.
  Distinguish zero logical work from a valid nonempty binding. Prove
  that empty contexts contribute no draw, dispatch, readback or false
  producer. Any choice changing resource presence belongs before logical
  dependency construction. Resolve this before moving the last setup wait.
- **Failure and lifetime.** On compile failure, abandonment or shutdown,
  drain launched readers before releasing graph-owned results. Publish
  no partial extraction. `CompileForTesting` consumes the builder even on
  failure. Retry with a new graph. Preserve the same semantics in inline
  and threaded execution.

**Implementation and deletion gates**

1. [x] Separate logical dependencies and physical discard in RenderCore.
   See [fixed-input coverage](#stage-7-logical-buffer-dependencies).
2. [x] Migrate descriptor, range and upload consumers across Engine and
   Sandbox. See [deferred buffer resolution](#stage-7-deferred-buffer-resolution).
   Remove superseded fields and APIs in the same change.
   Combine steps if an intermediate state would require compatibility
   code. Compare fixed and delayed captures, aliasing, exact end, overflow,
   alignment, culled invalid uses, readback bounds, failure and teardown.
   Verify one producer execution and no new waits on fixed graphs.
3. [x] Switch instance setup, merging, graphics and observations together.
   See [merged instance culling](#stage-7-merged-instance-culling) for empty
   work, device limits, mixed draws, multiple views, cascades and readback.
   - [x] Measure dependency overlap, residual waits, allocation and total
     test frame time in [matched runs](#stage-7-production-shadow-range-replay).
     Final Stage 7 gates remain open.

#### Stage 7 logical buffer dependencies

2026-12-24, Durin `1c123a5d5` plus this change. Following the UE 5.8.0
comparison above, buffer access merging retains declared write intent.
Dependency analysis and export construction need no buffer extent.
Writes already end compatible read chains, so the existing lifetime
walk can merge reads without a separate discard boundary or another
traversal. `CanDiscardContents` consults the original parameter only
when a single buffer discard field survives merging and the transition
can discard. See [graph execution](../Runtime/Rendering/Pipeline/RenderGraphExecution.md#transition-and-execution-contract).

Win64-Debug-DurinEditor passed RenderContractTests (303),
RendererRDGAllocatorTests (8) and GPUSceneVulkanTests (1). The overwrite
tests now check identical producer retention and whole-buffer barriers
with different physical discard decisions, exact capture fields and
disjoint sibling writes. See
`Build/.agent-state/logs/20261224-114000-694082-48676-ctest.log` and
`Build/Win64-Debug-DurinEditor/Testing/Temporary/LastTest.log`.
No deferred producer or performance measurement was added.

#### Stage 7 deferred buffer resolution

2026-12-24, Durin `f0855e6c1` plus this change, compared with UE 5.8.0
CL 53629095. See the [declaration contract](../Runtime/Rendering/Pipeline/RenderGraph.md#resource-contract)
and [physical boundary](../Runtime/Rendering/Pipeline/RenderGraphExecution.md#compilation-and-ordering).

- UE `RenderGraphBuilder.h:119–143` takes typed view descriptions. Its
  instance culling code passes whole parents directly. Durin now accepts
  `CreateSRV(Buffer)` and `CreateUAV(Buffer)`. The shared binding for
  slices carries byte offset and byte count. UE's SRV slice constructor
  takes byte offset and element count (`RenderGraphResources.h:1133`).
  Keeping bytes here preserves the same interval for copy, uniform and
  shader binding, indirect commands, readback and capture. The old
  positional offset and size overloads and public provisional fields are gone.
- Use one `Resources` setup task per independent producer with its real
  prerequisites. Workers produce graph-owned inputs. After retention,
  compatible read merging and lifetime collection, the compiler joins those
  tasks and evaluates short projections in declaration order. The projections
  themselves run on the compiler thread. Keep merge work in setup. No
  worker changes graph declarations. Fixed graphs launch no resource task.
  Pending passes validate original buffer fields, including culled uses,
  without adding accesses again. A complete structured upload derives
  capacity from owned bytes. Partial uploads preserve the parent capacity.
- A temporary two-second producer hold in
  `FScheduledRDGBufferTests.SharedSetupFeedsCountSliceViewsAndCopyOnce`
  observed two retained passes and one inferred dependency while the
  resource task was incomplete immediately before its join. The focused run
  passed (`Build/.agent-state/logs/20261224-120400-413570-29676-ctest.log`).
  The probe and timed hold were removed. The permanent test checks shared
  production, element width distinct from stride, exact-end views and copy.
- The renderer still declares fixed culling outputs. Step 3 must settle
  resource presence for empty work before hazard construction and prove
  aggregate limits before removing setup waits. A deferred count or upload
  of zero remains invalid. No renderer-specific allocation path was added.

Win64-Debug-DurinEditor built `all` including Sandbox
(`Build/.agent-state/logs/20261224-120909-117533-45400-cmake.log`).
The same preset passed 620 cases across RenderContractTests (308),
RendererSceneContractTests (162), VulkanRHIIntegrationTests (137),
RendererRDGAllocatorTests (8), RendererResourceReloadVulkanTests (2),
RDGQualificationTests (2) and GPUSceneVulkanTests (1). See
`Build/.agent-state/logs/20261224-120754-749087-38796-ctest.log` and
`Build/Win64-Debug-DurinEditor/Testing/Temporary/LastTest.log`.
The compile baseline is diagnostic. Final frame timing, the full native
suite, cooked Game and Metal gates remain open.

#### Stage 7 merged instance culling

UE 5.8.0 CL 53629095 separates contexts with pending callbacks from those
already finalized. It uses setup completion, empty context rejection and per-context bases in
`Renderer/Private/InstanceCulling/InstanceCullingMergedContext.cpp:30–38,126–214`.
`InstanceCullingContext.cpp:989–1019,1133,1255` supplies deferred buffer
inputs and wrapped dispatch. Durin keeps its X-only shader and partitions
before declaring resources. It keeps the 65,536-slot and 4 MiB limits local.
64-bit totals check all storage ranges and the sum of per-view workgroups.
A rejected group stays direct. Empty work declares no GPU producer.
Nonempty unculled-only work retains the shader's required argument UAV
without exposing an indirect draw or observation.

Pass setup builds direct IDs while counting the final commands, including
unsorted shadow inputs. Sky and forward share a stream with pass-local
offsets. The manager consumes GBuffer and ShadowDepth registrations once
per phase. It no longer polls peers or rebuilds a single context separately.
A graph-owned merge task packs compatible inputs in registration order.
RDG resolves owned uploads, visible-ID SRVs and indirect slices after the
Resources join. Graphics and optional readback use the same argument range.
Expected arguments are captured when the completed draw can be observed.
See [GPUScene](../Runtime/Rendering/Scene/GPUScene.md).

**Remaining synchronization.** Admission determines whether a stream or
producer exists and whether a new batch is required. Logical dependencies
need those answers at declaration. A late view can therefore hold up earlier
views in its phase. Shadow setup does not gate GBuffer. Packing can overlap
logical compilation. The [follow-up audit](#stage-7-cross-view-admission-audit)
separates late logical decisions from physical sizing and supersedes the
assumption that a general conditional dependency mechanism is required.

**Vulkan evidence, 2026-12-24.** The Debug and Release
`MaterialRenderingVulkanTests` case
`FMaterialCustomDataVulkanTests.StableInstancesMatchDynamicMaterialsAcrossPassesAndGPUGrouping`
checks pixel parity against expanded draws and visibility-disabled rendering,
one shared argument buffer and two disjoint graphics ID and argument ranges.
With 1,024 instances per view, Release without Tracy recorded one indirect
draw per view throughout 120 samples after 30 warmups. CPU view-family
submission median/P95 was 0.620/0.804 ms and InitViews was 0.065/0.100 ms.
The capture check runs outside those samples. This is a diagnostic without
a matched before run or GPU frame timing. Local evidence is in
`Build/.agent-state/stage7-family-merge.csv` and
`Build/.agent-state/logs/20261224-130733-308309-46288-ctest.log`.

All 212 Debug cases passed across RendererSceneContractTests,
RendererSceneVulkanTests, ShadowGatherTests, StaticMeshRenderPreparationVulkanTests,
GPUSceneVulkanTests and DirectionalShadowBaselineVulkanTests. Contract tests
merge two 32,769-slot contexts across an empty registration and split the
next context at independently forced storage and dispatch limits. They also
cover empty graphs, cancellation, allocation failure, unsorted shadow IDs
and the shared sky/forward base. See
`Build/.agent-state/logs/20261224-130832-041506-29116-ctest.log`.

#### Stage 7 cross-view admission audit

2026-12-24. Durin `932c33b91` and UE 5.8.0 CL 53629095. Source inspection
only. UE paths below are relative to Renderer/Private unless qualified.
Culling sources are in InstanceCulling. Durin paths use Renderer/Private/Renderers
and RenderCore/Private/RDG. This updates the [earlier audit](#stage-7-deferred-culling-audit).

**Where UE waits**

1. `MeshDrawCommands.h:174` tests an upper bound. In
   `MeshDrawCommands.cpp:54–58,1491–1508,1521–1529,1643–1661` the default
   `r.DeferredMeshPassSetupTaskSync=1` leaves a one-shot prerequisite
   on the context. It waits for the pass task and reads the uploaded
   dynamic collector offsets. Disabling the setting forces that join at
   build. Synchronous and non-normal paths also wait locally
   (`InstanceCullingContext.cpp:283–300,717–741`).
2. `InstanceCullingManager.cpp:17–20,94–122` flushes registered views
   and creates shared resources when GPUScene and batching are enabled,
   execution is deferred and views and scene instances exist. Scope follows
   the scene inputs. Shadow setup can introduce new dynamic primitives and
   views. Occlusion policy or post-opaque GPU writes can start another scope
   (`ShadowDepthRendering.cpp:1849–1857,2129–2132`,
   `DeferredShadingRenderer.cpp:2259,3821–3824`). Starting a scope does
   not itself join the preceding scope's mesh tasks.
3. Base and shadow passes register actual parameter storage
   (`BasePassRendering.cpp:1636,1720`, `ShadowDepthRendering.cpp:1255`).
   The buffer handles and uniform are known before admission. RDG sees
   buffer accesses while offsets remain draw constants
   (`Renderer/Public/InstanceCulling/InstanceCullingContext.h:33–40`).
   Both direct and indirect commands can address the shared instance data.
   Submission selects the argument record per draw
   (`InstanceCullingContext.cpp:94–109,723–729,1766–1786`).
4. `InstanceCullingMergedContext.cpp:162–222,30–55,130–137` bins by
   previous HZB and separates contexts by pending callback, without polling
   task readiness. Already finalized contexts contribute immediately.
   Merge visits pending callbacks in order, admits nonempty results, then
   packs the combined list and writes offsets. An unfinished view delays
   packing for **all bins in that context**. Tasks can run concurrently.
   There is no independent early dispatch of the first ready view.
5. The first count callback normally runs the guarded merge. Data, size
   and dispatch callbacks reuse it. Optional statistics associate one
   shared readback with per-pass argument offsets
   (`InstanceCullingContext.cpp:989–1019,1047–1067,1133–1151,1255–1260,1344–1349`).
   In RenderCore, `Private/RenderGraphBuilder.cpp:1816,1848–1856,1896–1902,1983–1997,3580–3588`
   runs one descriptor loop. Upload submission depends on it and allocation
   waits for it. With parallel compilation enabled and over 32 buffers it
   can overlap graph compilation. Otherwise it can run inline before
   `Compile()` (`Public/RenderGraphBuilder.inl:585–614`). A blocked callback
   can thus delay unrelated descriptors too. UE moves the join out of
   ordinary view registration. It does not eliminate cross-view waits.

**What Durin must know and when**

| Boundary | Information and consequence |
| --- | --- |
| Family upload and registration | The frozen scene, phase, queue, policy, observation request and pass task are available (`SceneRenderPipeline.cpp:99–139,311–329`, `MeshDrawCommandInstancing.cpp:414–475`). The draw bound cannot predict runs, pipeline compatibility or fallback. |
| First logical consumer | `SceneRenderer.cpp:138,159` drains registrations before the first base or lighting loop. `InstanceCulling.cpp:458–493` calls `MeshPassProcessor.cpp:1011–1033` even without a GPU context. It joins each setup and publishes direct uploads. A slow second receiver currently blocks even view zero's pre-render hook and light grid. A late cascade can block lighting but does not gate GBuffer. |
| Admission | Final commands select CPU IDs, GPU IDs, indirect arguments or a mixture. Rejection can introduce a real transfer pass (`GPUSceneRendering.cpp:61–68,89–91`). Exact totals decide storage splits. Visibility can add copy usage and a rooted readback. Raster parameters copy bindings by value (`GBufferRendering.cpp:141,163–171`, `DirectionalShadowRendering.cpp:56`). Updating the manager's output later cannot repair these copies. |
| Logical compilation | `RDG.cpp:809–818` lowers parameters on pass addition. Use counts, hazards and retention consume those identities (`RDGCompile.cpp:392–424,1251–1270,1299–1311`). A Compile task alone is already too late for lowering. |
| Physical resolution | Existing graph tasks support prerequisites. Each batch launches packing in `DeclareBatch` (`InstanceCulling.cpp:497–505`). The Resources join precedes range validation and barriers (`RDG.cpp:203–241`, `RDGCompile.cpp:1366–1379`). It can resolve sizes and slices, never producer existence, buffer identity or pass ordering. |

**Decisions and implementation gates**

- [x] **Measure the first blocking consumer.** See the
  [cross-view isolation results](#stage-7-cross-view-isolation-results).
  The remaining changes below are conditional on the measured boundary.
- **Keep one admission decision.** Existing pass setup owns stream selection,
  partition counts and errors. Preserve registration order, scene revision,
  extension order and producer-before-consumer order. Keep readiness scans
  and waits out of RDG callbacks.
- **Limits on earlier declaration.** A context contributes at
  most 1,024 X groups (65,536 slots divided by 64). Two such bounds
  exceed a 1,026-group test device even though two actual 32,769-slot
  contexts fit exactly. Use upper bounds to prove fit, never to force
  avoidable splits or reserve worst-case buffers. A proven fit still
  says nothing about empty streams. Reuse existing deferred ranges when
  producers and bindings are fixed. For variable membership
  the missing capability is to finalize logical bindings and their producers
  together before the first lowering of affected parameters. If measured
  stalls justify it, design that boundary in the ordinary builder with one
  ordered lowering per pass, stable consumer storage and forward dependencies.
  Include direct transfers, split buffers, uniform references, copy usage,
  readback roots, capture and budget checks. Keep the phase join where this
  cannot be proved. Avoid worker graph mutation, a second graph,
  declaration replay and a general conditional-pass API.
- **Empty work.** UE clamps physical
  counts, skips empty upload copies and guards zero dispatch
  (RenderCore `Private/RenderGraphResources.cpp:215–223`,
  `Private/RenderGraphBuilder.cpp:2756–2766`, `Public/RenderGraphUtils.h:591–596`).
  Durin's upload is an initializing pass (`RDG.cpp:498–512,548–557,648–675`).
  An absent stream must omit its producers, reads and observation without
  suppressing raster clears. Preserve the required UAV for real unculled
  work. Neither dummy storage nor a zero-byte write proves initialization.
- **Treat dispatch and storage separately.** UE wraps groups into Y/Z
  (`InstanceCullingLoadBalancer.cpp:37–39`, RenderCore
  `Public/RenderGraphUtils.h:388–412`). Durin indexes X directly
  (`Engine/Shaders/Slang/InstanceCulling.slang:73–75`). Retain checked
  pre-declaration splits. Only pursue wrapping with matching shader
  linearization, padded-group rejection and device checks if X alone
  frequently forces extra batches. Storage limits and 32-bit byte ranges still apply.
- [ ] If declaration changes, verify delayed and inline execution, reversed
  completion order, empty and mixed views, unsupported hardware, exact
  limits and one-over splits.
  Compare pixels, disjoint slices, draw and upload counts, observation
  cancellation, graph abandonment and allocation failure. Require progress
  before releasing the held task at every boundary claimed independent.
  Reuse the [merged tests](#stage-7-merged-instance-culling). Keep final
  Stage 7 acceptance open.

#### Stage 7 cross-view isolation results

2026-12-24. The tested tree at `78c00233c` differs from `932c33b91` only
in this plan. Local diagnostic evidence under `Build/.agent-state/admission/`
uses the [two-view Vulkan case](#stage-7-merged-instance-culling), Win64
Release Editor, Tracy off, GTX 1060 6 GB, 384 × 192, 1,024 opaque indexed
ISM instances, 30 warmups and 120 samples per run. Temporary probes are
absent from shipped code. Timing is diagnostic. No exclusive GPU lane or
Stage 7 performance acceptance is claimed.

**Controlled task events.** Add a prerequisite to the real instance setup
after preserving the pass task. Alternate view 1 GBuffer and view 1's
last cascade, using a nominal 6 ms release thread. Validate by timestamps,
not the requested delay. The original layout reached only four populated
cascades. Discard that pilot. Distribute rows over three depths and select
the last cascade by view and cascade index. All six cascades and both
receivers then took the asynchronous path. The following counts use
`gates.csv.trace` after warmup.

- All 60 receiver holds reached the wait before release. View 0's pre-render
  hook site, light grid and base pass were downstream. Median time from
  entering that wait to release was 7.015 ms. The held setup body itself
  took 0.176 ms median after release.
- In 50 of 60 shadow trials the first base pass finished and the shadow
  phase reached the held task before release. Lighting followed completion.
  Median pre-release wait was 5.732 ms and setup took 0.128 ms. Exclude
  seven releases earlier in the shadow loop and three before phase entry.
  These holds prove ordering only. They are excluded from natural timing.

**No injected delay.** Median/P95 in microseconds. The two cascade runs
use the same views, camera, light and three populated cascades per view.
Grouping changes the receiver source count from 1,024 to one per view.
Both paths retain one indirect GBuffer draw per view. The reference uses
the original view family without active cascades.

| CPU interval | Reference | Grouped cascades | Expanded cascades |
| --- | ---: | ---: | ---: |
| GBuffer setup joins | 0/41.4 | 6.0/8.2 | 240.4/350.3 |
| ShadowDepth setup joins | 0/0 | 2189/2623 | 2118/4639 |
| Sum of merge task bodies | 2.2/4.8 | 6.6/8.5 | 6.9/10.1 |
| Graph authoring | 233/335 | 2503/2988 | 2684/5208 |
| Hazards through lifetimes | 18/28 | 25/28 | 26/29 |
| Resources join | 0.4/0.8 | 0.8/1.1 | 0.9/1.1 |
| RDG compile including join | 72/110 | 101/116 | 101/118 |
| RDG execution | 261/404 | 477/687 | 130315/181585 |
| Family submission | 712/1026 | 14985/16756 | 199834/212961 |
| CPU test frame including begin/end submission | 726/1048 | 15021/16795 | 199876/213000 |

`reference.csv`, `grouped.csv` and `expanded.csv` have matching `.trace`
and `.rdg` files. Declared buffer totals were 10 / 435,512 bytes for
reference and 15 / 462,556 bytes for both cascade runs, including imports.
These are logical descriptors, not physical allocation peaks. All grouped
merges and 119/120 expanded shadow merges finished before hazard traversal.
The expanded CPU execution cost is outside admission. A separate expanded
whole-graph GPU query run (`gpu.csv.gpu`) recorded 1.377/4.647 ms. Enabling
that query changes RHI dispatch timing. Do not mix those CPU samples with
the table or equate graph GPU time with presentation latency.

**Attribution.** A task wait can execute prerequisites. Separate runs
(`attribution`, `stress`, `breakdown.py`) timed retraction and progress
waiting in `Core/Private/Tasks/TaskPrivate.cpp:461–479`. Grouped shadow
medians were 338 µs helping and 1,720 µs waiting for progress. Expanded
medians were 388 and 1,753 µs. GBuffer progress waiting had zero median
in both runs. These are elapsed intervals including scheduler overhead,
not CPU idle counters. Logging perturbs short waits. Only about 208 µs
median elapsed from first lighting entry to resource resolution in the
grouped run. Moving the join there would still leave the producer cost.

In `order.csv.order`, 236 of 720 cascade generators were unfinished at
shadow phase entry. The final generator ended 2,323 µs later at the median.
Per-cascade generation took 2,505 µs median, subsequent ordering 4.6 µs
and instance setup 90 µs. Generator spans overlap. Do not sum them as
frame latency. The expanded repeat (`order2`) found 306 unfinished and
2,028 µs to final generation. See `order.py` and `analyze.py`.

**Shadow range experiment.** UE 5.8.0 CL 53629095 sets the ISM count on
the mesh element (`Engine/Private/InstancedStaticMesh.cpp:1659–1660`),
dispatches ordinary shadow setup (`Renderer/Private/ShadowSetup.cpp:2721–2728`)
and sets up culling commands in the mesh task (`MeshDrawCommands.cpp:1166–1174`).
Its deferred join still waits for outstanding tasks. See the
[registration audit](#stage-7-cross-view-admission-audit).

The pre-migration baseline passed false for shadow ranges on both collection paths
(`SceneVisibility.cpp:930,946`). Eligible receivers can use stable winding
runs. Shadows emitted individual rows
(`Engine/Private/Rendering/InstancedStaticMeshSceneProxy.cpp:148–194`),
built commands per input (`StaticMeshRenderer.cpp:665–681`) and only
then grouped them. The held cascade had a draw bound of 1,024.

Two alternating pairs used the same binary and shifted the second camera
by 0.02. The temporary experiment changed only the two shadow range
permissions, reusing existing proxy guards, mesh processing and RDG.
Measured median/P95 in milliseconds, except the generator median in µs.

| Run | Per-cascade generation | Shadow joins | CPU test frame |
| --- | ---: | ---: | ---: |
| `baseA` | 3884 | 3.766/4.997 | 21.902/25.976 |
| `rangeA` | 4.4 | 0/0.060 | 1.210/1.919 |
| `baseB` | 2292 | 2.146/2.709 | 15.117/16.452 |
| `rangeB` | 3.6 | 0/0.030 | 1.014/1.248 |

Both range runs still encountered pending shadow tasks in some frames
(43 and 16 of 120). All four runs declared 15 buffers. Total bytes rose
by 100, consistent with six indirect records replacing one unused record.
`compare.py` verified identical 294,912-byte family color and both
786,432-byte depth atlases across all four runs. The views differed from
each other. Capture the shared target after writes three and six
(zero-based versions 2 and 5) in the final warmup. Discard the pilot that
captured only the first version. This is pixel evidence for this workload
only. The test probes and range permission change were removed.

**Retained coverage.** `GPUSceneTests.cpp` uses completion events to
verify that registration can return with the second receiver pending and
GBuffer can publish direct bindings with a cascade still pending. The
existing translucency hold covers an unrelated later pass. These tests
protect independent progress without requiring a future implementation
to retain the current early joins. With all temporary edits removed,
164 Debug `RendererSceneContractTests` cases and the focused Release
`MaterialRenderingVulkanTests` case passed. See
`Build/.agent-state/logs/20261224-154309-973823-36752-ctest.log` and
`Build/.agent-state/logs/20261224-154555-987246-51136-ctest.log`.
The local evidence directory contains the probe snapshots, analysis
scripts and a README mapping each run to the inputs.

**Refactoring boundary**

- [x] Keep RenderCore's present split. The ordinary builder owns logical
  identities, access flags, producers and roots at pass addition. The
  Resources join owns positive capacities, exact slices and data. A later
  join cannot remove upstream command generation. Leave
  `SetupPassResources`, compile ordering and the upload contract intact.
  Do not add conditional passes, mutable graph handles, empty producers,
  speculative allocations or a separate shadow uploader.
- [x] Resolve the repeated work in Renderer and Engine first. Share one
  eligibility decision across receiver and shadow collection, including
  parallel and render-thread providers. Keep LOD, caster selection, depth
  bias, winding, custom data, material and per-instance stream restrictions.
  Prove the existing direct ID expansion handles unavailable GPU preparation,
  budget overflow and unsupported indirect drawing. Preserve inactive-row
  exclusion and the dynamic-instancing option. Do not copy the prototype's
  unconditional opt-in into production.
- [x] Repeat the holds, natural timings and atlas comparison for the
  [two-view opaque WPO workload](#stage-7-production-shadow-range-replay).
  Check recording policies, native draws, spill, allocation and total cost.
- [x] Extend the [matched performance runs](#stage-7-matched-instance-matrix) to mixed winding, masked
  materials, inactive and updated instances, different LODs, empty
  cascades and direct fallback. Reopen logical declaration only if residual waits
  still block measured independent work after this change. A proposal must
  show which stream identities can remain stable, which producers really
  vary and how a single lowering preserves forward edges and cancellation.

#### Stage 7 shadow instance ranges

UE 5.8.0 keeps ISM counts on mesh elements and uses `UnCulled` setup
for ordinary non-VSM shadows. See the [source comparison](#stage-7-cross-view-isolation-results).
Durin now freezes the deferred dynamic-instancing decision in
`FViewInfo::Logical` before visibility launch. Receiver frustum tasks,
`FShadowCasterPacket::AddPrimitive` (parallel providers) and
`AppendToSelection` (render-thread providers, including ISM) consume it.
The existing [GPUScene collection rules](../Runtime/Rendering/Scene/GPUScene.md)
own eligibility. No RDG, RHI, shader or proxy changes were needed.

- Selection still uses caster projection, LOD fallback and per-cascade
  bias. Parallel-provider coverage checks the range flag and selected
  LOD. The inactive-row test now gathers a shadow packet with a selected
  LOD. The [follow-up](#stage-7-masked-and-sparse-instance-runs) verifies
  the active run and rejects an inactive ID and a foreign run.
- The Vulkan custom-data test compares ten reverse-ordered opaque WPO
  instances with alternating winding against expanded submission. Two
  sources replace ten per selected cascade. Final atlas and color bytes
  match with GPU visibility disabled. Prepared triangles count represented
  instances while dynamic builds count generated commands. Before the
  follow-up, masked WPO retained all 64 sources and matched the reference shadow.
- Unsupported indirect drawing and unavailable preparation both leave
  the setup context null in `SceneRenderPipeline.cpp`. The contract test
  exercises that shared outcome and a storage-limit rejection with a
  context. Both yield a direct three-instance shadow command and uploaded
  IDs at offsets 2, 3, 0. The rejection reports three overflow candidates.
  This checks command setup and RDG upload on the test RHI. It does not
  simulate a device losing capabilities mid-frame.

All seven affected Debug targets passed. The focused Vulkan case also
passed with `DURIN_SHADOW_RECORDING=serial` and `immediate`. See
`Build/.agent-state/logs/20261224-160151-835163-49624-ctest.log`,
`20261224-160258-500498-41136-ctest.log` and
`20261224-160306-619316-41440-ctest.log`.

The earlier timings belong to the prototype. The production replay follows.

#### Stage 7 production shadow range replay

2026-12-24. **Keep the RDG declaration boundary.** The two pass-level
joins still order views, but the long natural wait disappeared when
shadow collection stopped expanding eligible ISMs. No new resource
identity, conditional pass, per-view dispatch or wait API is justified
by this workload. Keep exact slices, uploads and physical resolution
on the existing path. Reopen only with repeatable evidence that a
pending view delays useful independent work on a representative frame.

**Method.** Durin `c6c63f43e`, Win64 Release Editor, Tracy off, Vulkan
GTX 1060 6 GB. Repeat the [isolation workload](#stage-7-cross-view-isolation-results)
in `FMaterialCustomDataVulkanTests.StableInstancesMatchDynamicMaterialsAcrossPassesAndGPUGrouping`.
Two views offset by 0.02, 384 × 192 family, 1,024 opaque indexed WPO
instances distributed over three depths, three populated cascades per
view. Dynamic instancing and GBuffer visibility enabled. Each process
warms up for 30 frames then measures 120. Values are median / nearest-rank
P95 per run. Separate runtime traces, allocation diagnostics, GPU queries
and clean-runtime CPU samples. CPU frame covers the test's begin/end
submission, excluding presentation. The machine was not isolated.

**Instrumented intervals in µs.** All three default runs scheduled two
receiver and six shadow setups asynchronously. Phase waits time calls
that observed unfinished tasks. The Resources join waits for the graph's
resource prerequisites after hazard and lifetime analysis.

| Run | GBuffer wait | Shadow wait | Merge bodies, sum | Resources join | CPU test frame |
| --- | ---: | ---: | ---: | ---: | ---: |
| naturalA | 4.6 / 34.8 | 0 / 49.9 | 8.1 / 12.8 | 0.9 / 12.2 | 1446 / 1911 |
| naturalB | 0 / 21.7 | 0 / 34.5 | 5.5 / 10.9 | 0.6 / 7.2 | 1067 / 1622 |
| naturalC | 0 / 27.6 | 0 / 49.3 | 5.2 / 6.6 | 0.6 / 6.3 | 967 / 1394 |

Shadow waits occurred in 44, 31 and 24 frames respectively. Per-cascade
generation medians were 5.1, 4.0 and 3.6 µs, versus 3,884 and 2,292 µs
in the historical expanded shadow controls. Both setup waits together
consumed 1.84%, 1.18% and 1.48% of summed CPU frame time. At Resources
entry a merge was still pending in 28, 10 and 8 frames. No join above
5 µs occurred with both merges already done. The join consumed 0.10–0.21%
of summed frame time. These intervals include scheduling and overlap
other work. They do not predict savings from moving a wait.

**Ordering.** With a nominal 6 ms prerequisite on view 1, all 60 receiver
trials reached the wait before release and delayed view 0's pre-render
hook. All 60 last-cascade trials reached it after the first base pass
and before lighting. Median wait until release was 7.172 and 6.980 ms
respectively. Exclude these artificial stalls from natural timing.
`SceneRenderer.cpp:138–165` builds GBuffer then shadow batches in separate
phases. `UploadInstanceIds` joins setup before choosing direct uploads
and indirect producers. UE 5.8.0 CL 53629095 can declare shared buffers
earlier, but `InstanceCullingContext.cpp:989–997,1133–1145` still calls
`MergeBatches`, which waits for pending contexts before packing
(`InstanceCullingMergedContext.cpp:30–42`). RenderCore waits for counts
before pool allocation (`RenderGraphBuilder.cpp:1852–1856,1983–1987`).
See the [contract differences](#stage-7-cross-view-admission-audit).

**Allocation and draws.** Default and serial diagnostic runs agreed in
all 240 measured frames. Each view recorded one GBuffer indirect draw,
three shadow command builds and three native shadow submissions covering
3,072 prepared triangles. Neither pass reported direct spill or overflow
candidates. Of 15 logical buffers (462,656 bytes including imports),
ten graph-created culling buffers used ten distinct backing IDs per
frame, 36,192 bytes total. Two five-buffer sets served two receivers
and six cascades. Each run recorded 1,200 buffer reuse hits, 2,880
whole-pool hits including textures, zero new misses and zero evictions.
The allocator reported 2,199,672 peak active bytes and 3,550,344
retained bytes. These are descriptor-based pool counters
(`RendererRDGAllocator.cpp:280,395–410`), not driver VRAM residency.

**Production runtime, test harness only.** Rebuild after removing all
runtime probes. CPU times in ms. The two auto runs bracket serial and
immediate shadow recording. Host variation prevents ranking policies
or deriving a speedup from the historical controls.

| Run | Family submission | CPU test frame |
| --- | ---: | ---: |
| releaseA (auto) | 2.178 / 4.267 | 2.224 / 4.329 |
| releaseSerial | 2.037 / 4.736 | 2.078 / 4.801 |
| releaseImmediate | 1.589 / 2.426 | 1.628 / 2.467 |
| releaseB (auto) | 1.775 / 2.375 | 1.819 / 2.422 |

All four runs matched `baseA` byte for byte on the last warmup:
294,912 bytes of color and two distinct 786,432-byte depth atlases
after writes three and six. This validates the sampled frame only.
The separate `gpuOnly` run measured 0.410 / 0.418 ms across the
whole graph after warmup. Do not add it to the CPU intervals.

Discard the first GPU probe. It stopped after 29 frames with
`InvalidCommandList` when the test requested synchronous depth readback
inside a still-open whole-graph query. See `SceneRenderPipeline.cpp:541–549`,
`GeometryDepthCaptureTestSupport.h:112,120–128` and
`RHICommandList.cpp:3726–3739,3935–3941`. Measure queries without
in-graph readback. No production synchronization change is needed.

**Local evidence.** `Build/.agent-state/admission/formal/` retains
the probe snapshots, CSV files, `check.py` and `summarize.py`.
Use the parent directory's `analyze.py` and `order.py` on
`formal/naturalA`, `formal/naturalB`, `formal/naturalC` and
`formal/gates`. Exclude warmups and post-sample verification renders.
The allocator and draw counters are in `alloc` and `allocSerial`.
After restoring every temporary edit, the original focused Release
case passed (`Build/.agent-state/logs/20261224-174906-625035-34512-ctest.log`).
These samples qualify this workload only. Keep the broader Stage 7
acceptance matrix open.

#### Stage 7 reconciliation against Stage 0

2026-12-24. Durin `6c7c43648` after the branch merge, installed UE
5.8.0 CL 53629095. Paths use the [Stage 0 roots](#reference-and-three-production-traces).
Scope covers scene publication through mesh recording, including auxiliary
views. This is a source audit. The [measured replay](#stage-7-production-shadow-range-replay)
belongs to `c6c63f43e`. Do not infer heap counts, contention or time saved
from a call site.

**Deletion check.** Searched Engine and Sandbox source and tests from
`Durin.dworkspace` for the [retired symbols](#deletion-and-consumer-ledger).
The old preparation files, source-index joins, persistent instance resolve,
static reference lists, prepared geometry and dedicated parallel raster entry
are absent. The only `StaticReferences` matches belong to CoreDObject
reflection tests. Followed all three production routes and auxiliary
callers below. `PrepareSceneVisibility` still materializes pointers for
explicit callers (`SceneVisibility.cpp:852–875`). No production caller
uses that convenience function. The name of a native test target alone
does not indicate a surviving pipeline.

**Traversal ledger**

| Owner and frequency | Work and disposition |
| --- | --- |
| Scene updates, once per publication | `../Scene.cpp:577–640` consumes removals, transforms, additions and dirty static meshes. `StaticMeshRenderer.cpp:136–231,251–308` captures the dirty span, builds variants and publishes in order. A clean frame skips the build. UE `RendererScene.cpp:5297,6547` also separates scene changes and caching. Keep writer-side validation. |
| Conditional scene-wide work | `../Scene.cpp:533–550,625–631,750–774` scans material users, marks all for invalidation or generation changes, or finds users of changed geometry. Default material changes can affect every primitive. Destruction and clear walk ownership at 278–280 and 942–955. Keep these separate from warm visibility. Count edit bursts before adding any user index. |
| GPUScene rows | `../GPUScene.cpp:351–366,411–442,515–517` refreshes queued changes, sorts and coalesces dirty indices, copies full storage on rebuild and marks all on resource loss. `GPUSceneRendering.cpp:80–100,160–181` tracks upload retirement and checks selected runs. Persistent rows no longer require a view-wide collection. UE `GPUScene.cpp:769,902,1587–1650` also separates scene and dynamic inputs. |
| Receiver, per view | `SceneVisibility.cpp:429–528,552–565` initializes packed maps and dense relevance, classifies each packed primitive once and selects the projected LOD. Visible entries are reset again. Preserve clearing for a partially classified range retried at 643–657. UE `SceneVisibility.cpp:3938–3939` also zeroes dense relevance. Measure sparse views before changing layout. |
| Occlusion, when enabled | `SceneRenderPipeline.cpp:158–174` calls the flag updater per eligible view. `../Scene.cpp:722–723,777–796` resumes at the first unprepared entry. Only invalidation resets the entire prefix. `SceneOcclusion.cpp:225–248` validates ranges, totals hits and packs bounded tests. `SceneVisibility.cpp:659–705` restores only provisionally hidden bits if feedback cannot be built. Keep recovery and ordering. |
| Static and dynamic relevance | `SceneVisibility.cpp:240–385,459–477,677–722` visits selected meshes, counts packet slots for reservation, then transfers commands. Pending publication replays only the queued suffix. Owner callbacks scan requests only in ranges containing thread-bound providers. `StaticMeshRenderer.cpp:494–521,630–684` builds only requested inputs. Preserve slot absence, revision checks and the lifetime of borrowed batches. UE `SceneVisibility.cpp:1269–1326,4699–4717` separates cached selection and owner work. |
| Casters, per shadowed view | `SceneRenderPreparation.cpp:126–143` and `DirectionalShadowView.cpp:620–756` share one packed scan across lights and projections, reuse projection bases and retain off-camera casters. Membership still requires projection-specific selection, bias and LOD. `SceneVisibility.cpp:913–949` consumes each packet once. Keep independent of receiver visibility. UE `ShadowSetup.cpp:5490–5599` also processes caster packets. |
| Light lists | `SceneVisibility.cpp:83–185` tests lights per view, gathers the family union, sorts, counts locals and ranks directional lights. `ForwardLighting.cpp:203–276` filters visible locals once for projected bounds and again for packing after grid sizing. Statistics can enumerate them again. Profile many lights before fusing work that would require retaining extra records. |
| Capture and picking | `../Resources/EnvironmentLightingResources.cpp:107–163` publishes once for capture and gathers each face. `HitProxyRenderer.cpp:96–117,192–193` gathers requested scene geometry with picking IDs. Both use `GatherAuxiliaryView` and the common builder. Distinct projections, material rules and output identities justify independent classification. |

**Draw storage and repeated work**

| Lifetime | Finding and boundary |
| --- | --- |
| Dirty static commands | `MeshPassProcessor.cpp:153–180,216–234,321–331` owns cache entries, state buckets and direct records. Workers now [retain private values](#stage-7-minimal-pipeline-lookup-results). `StaticMeshRenderer.cpp:255–284` canonicalizes on ordered publication with a neighboring-state shortcut. Warm hits append references and instance facts. Keep generation and live-owner checks. |
| Range, primitive and pass | `SceneVisibility.cpp:329,360,465,906,923` grows packet and uncached lists and allocates dynamic results per gathered primitive. `StaticMeshRenderer.cpp:392–415,510–521,597–626,644–679` retains batches, uniforms and per-mask results through setup. Cached then dynamic reservation can relocate both pass arrays. Measure dense cached plus one dynamic element before changing address stability. |
| Generated batch | The [pipeline audit](#stage-7-mesh-pipeline-state-audit) covers repeated shader selection, temporary fixed states and identity lifetime. |
| Generated element | `MeshPassProcessor.cpp:362–385,598–647` validates the whole mask, then copies the shared command into stable dynamic storage per emitted element and grows vertex streams. Nonempty parameter and static binding vectors can allocate on copy (`SurfaceMaterial.h:132–146`). UE also copies dynamic initializers but provides inline shader and stream storage (`Renderer/Public/MeshPassProcessor.h:1102–1159,1863–1868`, `RenderCore/Public/VertexFactory.h:123`). Measure distributions before increasing every command's footprint. |
| Ordering, admission and IDs | `MeshDrawCommandInstancing.cpp:341–455` reorders instances only when sorting changes order. `InstanceCulling.cpp:178–318` allocates run, admission and argument tables per context. It tests a run, counts instances, emits ranges and compacts leaders. Keep whole-run rollback, direct tails and fallback order. `MeshPassProcessor.cpp:1011–1032` moves the first direct list and concatenates others. `GPUSceneRendering.cpp:61–68` then snapshots bytes through `RDG.cpp:635–646`. Owned uploads take byte storage. A borrowed span into the temporary ID vector would dangle. |
| Recording | `MeshPassProcessor.cpp:28–59,404–455` reuses state per uninterrupted span. Static slots are read twice, first to reject missing bindings before changing the cache. Preserve the precheck before mutating binding state. Changed parameters are copied into RHI command storage and retained for replay (`RHI/Private/RHICommandList.cpp:1494–1526,3502–3514`). This does not establish a heap allocation per draw. |

**Blocking points against the Stage 0 synchronization ledger**

| Boundary | First consumer and decision |
| --- | --- |
| Publication and mutation | `../Scene.cpp:537,581,613,625,735–755` protects prior readers and slot mutation. `MeshPassProcessor.h:296–301` clears the cache task after waiting. Repeated guards on the same publication are cheap checks. Keep independently callable mutation paths. Sky capture waits at `../Resources/EnvironmentLightingResources.cpp:108` before synchronous face setup. Device release drains execute and delete at `../Resources/RendererResources.cpp:79–80`. |
| Light and receiver visibility | `SceneVisibility.cpp:552–610,626–657,739–817` schedules ranges, reduction and publication prerequisites. `SceneRenderPipeline.cpp:174–182,240–251` joins lights for the family sort and consumes receivers in view order. `Drain` is idempotent and partial launches need uncovered tails. UE `SceneVisibility.cpp:4971–5028` also synchronizes publication and lights. Test overlap for one view below 1,024 primitives with at least 256 lights. Advancing inline classification could delay shadow launch. |
| Caster collection and upload | `SceneRenderPipeline.cpp:258–325,352–354,369–374` dispatches receiver builds before reading each view's shadow result. Ordered material updates include newly discovered providers. Freeze the shared upload after all dynamic rows exist. Pass setup can still run. The two old family geometry joins are gone. Keep abort drains for borrowed scene data. |
| Command and instance setup | `SceneRenderer.cpp:138–165`, `InstanceCulling.cpp:450–469` and `MeshPassProcessor.cpp:1011–1032` join registered passes at GBuffer and shadow authoring. Direct IDs and producer existence require final admission. UE also waits within merged contexts. Keep the [measured boundary](#stage-7-production-shadow-range-replay). Forward and sky, hybrid sky, water and translucency join at their own ID consumers (`BaseSceneRendering.cpp:124,139`, `SingleLayerWaterRendering.cpp:224,238`, `SceneColorRendering.cpp:34`). |
| RDG and recording | `RDGCompile.cpp:1253,1367` gates compile and physical resolution. `RDGExecution.cpp:173–204,653–672,750–757` drains execute prerequisites and publishes synchronous results. `RDGParameters.cpp:738–781,820–863` retains readers, async publication, abandonment and ordered deletion. UE `RenderGraphBuilder.cpp:1811,1983,2037` also has distinct joins. No old fixed-set reuse fence remains. |
| Recording results and feedback | `MeshDrawCommandInstancing.cpp:72–97,142–188` still joins child results for synchronous bucket recording. Manual GBuffer recording can defer reduction. `SceneOcclusion.cpp:329–333` and `MeshPassProcessor.cpp:966–970` require successful complete GBuffer results. `SceneRenderPipeline.cpp:389–421` retires graph use then waits for base and cascade readers even without statistics. Views are borrowed through callbacks. Repeated publication checks see drained readers. |
| Statistics and RHI | `StaticMeshRenderer.cpp:690–697` joins generation before optional reduction. Single-view statistics bracket the invocation at `SceneRenderPipeline.cpp:343–344,399–400`. Pending child counts can block the first read (`RHICommandList.cpp:383,2590–2596`). Multi-view counters exclude work outside the view scope. Measure a delayed preceding child before changing accounting. Translation cancellation at 1936–1946 is failure-only. Retain ordered replay and PSO readiness. Queue pressure and frame-depth waits still need runtime traces. |

#### Stage 7 mesh pipeline state audit

2026-12-24, Durin `5c0123208` against UE **5.8.0 CL 53629095**.
The audit locates allocations and synchronization. The [selection replay](#stage-7-pipeline-selection-results)
counts operations. Wall time and recording width still need traces.

**UE ownership from state creation to submission**

1. `RenderCore/Public/RHIStaticStates.h:18–49,84–129` gives each static
   specialization a global render resource with RHI initialization and
   release. Passes select existing rasterizer, depth and blend references.
   `Renderer/Public/MeshPassProcessor.inl:50–106,138–163,204` builds the
   shared initializer and shader bindings before emitting elements.
   Base and shadow processors own shader choice (`BasePassRendering.cpp:1950–2066`,
   `ShadowDepthRendering.cpp:2228–2262`).
2. `Renderer/Public/MeshPassProcessor.h:477–521,614–654,713–715,1325,1368`
   compares vertex declaration, shader resources and indices, fixed-state
   pointers, topology and flags. A local set interns dynamic states.
   `FGraphicsMinimalPipelineStateId` packs index, scope and validity.
   A local index needs its pass set. Instancing hashes and compares the ID.
3. `MeshPassProcessor.cpp:433–480,504–582,1975` rechecks persistent misses
   under the write lock and counts cached references. Freezing can defer
   removal. `PrimitiveSceneInfo.cpp:787,800–825` releases each cached
   reference even when other entries still use the same command bucket.
4. `MeshPassProcessor.cpp:1230–1266` checks the command-list state cache,
   resolves the ID on change, expands the initializer and applies cached
   render targets. Minimal identity alone cannot select a native PSO.

**Durin boundaries at the audited revision**

- **Fixed state and lookup.** `RHI/Public/RHIResources.h:1279–1313` already
  supplies immutable shared states. `RHI/Private/DynamicRHI.cpp:16–77`
  shares defaults and searches a locked weak list for other values.
  `MeshPipelineDescription.cpp:61–83` allocates three temporary shared
  objects per successful pipeline preparation, including pass-set hits.
  Warm cached draws skip preparation. `MeshPassProcessor.cpp:69–125`
  hashes shaders and topology, then compares full values. Insertion
  reacquires canonical states, under the persistent mutex for global
  misses. Eager factory calls would put non-default locks on hits.
  Layout lookup has its own lock (`RHI/Private/RHIPipelineLayout.cpp:123–136`).
- **Selection and publication.** `MeshPassProcessor.cpp:542–591,651–725,921–949`
  repeats selection in shader preparation, pipeline resolution and command
  building. Dynamic raster inputs are final. Static preparation chooses
  shaders before filling raster state (`StaticMeshRenderer.cpp:345–368,431–451`).
  Shadow fallback can change shader material while retaining requested
  raster state. Precache enumerates variants with explicit attachments.
  Cache workers create provisional owning IDs. Ordered publication checks
  generation, live owner, revision and bindings before persistent reuse
  (`StaticMeshRenderer.cpp:239–285`). Preserve the adjacent-state shortcut.
- **Identity and lifetime.** `MeshPassShaderBindings.h:10–56` holds an
  owning shared ID and a separate pass and factory selection. The pass
  set owns local states. The persistent weak index cannot keep states
  alive. Direct commands and shared buckets have different removal paths
  (`MeshPassProcessor.cpp:165–204,278–336`). Instancing accepts equal
  effective states across cached and dynamic commands, including distinct
  but equivalent declarations (`MeshDrawCommandInstancing.cpp:217–259`).
  Two table indices alone can falsely merge unrelated passes or split
  equivalent draws. Keep selection, geometry, bindings, offsets and
  dynamic bias checks at their respective consumers.
- **Recording and PSO readiness.** `MeshPassProcessor.cpp:395–455` reuses
  effective state within a recording span. Expansion copies layout vectors
  on changes or validation (`MeshPipelineDescription.cpp:47–54`).
  `RHI/Private/PipelineStateCache.cpp:26–63,92–116,248–268` keys front
  lookup by object identities, layout value, samples and attachments.
  Backend validation uses structural values and excludes dynamic bias
  amounts (`RHIResources.cpp:792–816`). Keep dispatch prerequisites and
  retained PSO requests (`RHICommandList.cpp:3093–3123`). A minimal-state
  hit guarantees neither compatible attachments nor completed compilation.
  See [draw ownership](../Runtime/Rendering/Scene/GPUScene.md) and the
  [graphics PSO contract](../Runtime/Rendering/RHI/GraphicsStateAndBindings.md#graphics-pipeline-contract).

**Implementation order**

1. [x] **P0-1. Define equivalence and owners.** Pin instancing, immutable
   publication and lifetime in contract tests. Record work counts in the
   [selection replay](#stage-7-pipeline-selection-results).
2. [x] **P0-2. Select stages once per candidate.** Share admission across
   draw generation and precache. Keep raster variants, shader-map ownership,
   factory permutations, rejection and lazy device creation.
3. [x] **P0-3. Probe by value before acquiring fixed states.** Use the
   same comparison for local lookup, persistent publication and instancing.
   [Verify hit, collision and concurrent miss behavior](#stage-7-minimal-pipeline-lookup-results).
4. [x] **P1. Move ownership before shrinking the ID.** Completed the
   [ownership and migration gates](#stage-7-pipeline-id-ownership-and-migration)
   and measured the pass nodes, stored draws and commands.
5. [x] **P2. Qualify recording width.** UE schedules from a bound while
   setup can run and computes actual worker slices (`MeshDrawCommands.cpp:1395,1619–1630,1704,1806`).
   Keep pending bounds. Use final counts where already available without
   adding a wait or depending on today's ID upload join. Check both
   `GBufferRendering.cpp:148` and `MeshDrawCommandInstancing.cpp:101–127,148`.
   At 64 draws per task, 1,024 sources compacted to one could schedule
   eight lists. The replay used one source per receiver. Test rejection,
   0/1/64/65 draws, compaction, budgets, forced policies, clears, ordered
   publication and logical feedback counts.
6. [x] **P2. Finish independent cleanup and measurements.** Remove the
   attempted-count self-comparison (`StaticMeshRenderer.cpp:41–52,763–768`).
   Preserve successful plus rejected counts and independent GBuffer checks.
   Fold HZB hits into the capped range loop (`SceneOcclusion.cpp:225–240`).
   Test both water builds rejecting, depth-only and shading-only work and
   empty sorted translucency at existing consumers (`SceneRenderer.cpp:310–315`,
   `SceneColorRendering.cpp:25–79`). Preserve loads, clears, timing roots,
   hybrid statistics and captures. Measure sparse relevance, light overlap
   and statistics waits before changing joins.

#### Stage 7 pipeline selection results

2026-12-24, `866dd8596` plus this change, Win64 Debug. UE 5.8.0
`BasePassRendering.cpp:1950–2066` and `MeshPassProcessor.inl:50–106`
pass selected shaders to command construction. Durin now shares
[stage admission](../Runtime/Rendering/Materials/MaterialShaderStages.md#atomic-admission)
between static publication, dynamic requests, picking and precache.
[Command ownership](../Runtime/Rendering/Scene/GPUScene.md#cpu-dynamic-instancing)
and minimal ID representation stay unchanged.

**Work counts.** Temporary event probes in `RendererSceneContractTests`
and `StaticMeshRenderPreparationVulkanTests` captured the same windows
before and after selection changes. Raw local logs are `Build/P0-before.log`
and `Build/P0-after.log`. The table counts a fixed-state triplet as three
temporary shared objects. Locks count acquisitions, including unrelated
family work in the cold window. These counts do not measure contention,
heap bytes or frame time.

| Window | Candidate probes plus stage selections, before → after | Temporary fixed objects | Layout / non-default fixed locks | Table hits / lookups | Emitted elements |
| --- | --- | --- | --- | --- | --- |
| Cold hidden two-LOD publication through hidden redraw | 6 + 18 → 0 + 6 | 18 | 6 / 7 | 0 / 3 persistent | 6 |
| Dirty rebuild through first reader | 6 + 18 → 0 + 6 | 18 | 6 / 4 | 0 / 3 persistent | 6 |
| Warm visible selection | 0 → 0 | 0 | 0 / 0 | 0 / 0 | 0 |
| Eight equivalent local preparations | 8 → 0 | 24 | 8 / 0 | 7 / 8 local | 0 |
| Eight distinct line widths | 8 → 0 | 24 | 8 / 8 | 0 / 8 local | 0 |

`HiddenStaticMeshPublishesReadyLODsBeforeVisibility` borrows cached
commands in the warm window. `MeshPassDefersDeviceShadersUntilPipelineConstruction`
starts the local windows with stages already selected and stops before
emission. No native graphics creation requests occurred in these windows.
Across the entire 13-case static mesh Vulkan target both runs emitted
598 elements and issued 76 native graphics creation requests. That target
includes extra rejection checks in the second run. Compare selection
counts only in the matched windows above.

The temporary probes were removed. The Win64 Debug dynamic request
measured 272 bytes, including 104 bytes for the retained selection per
mask. A proxy alone cannot identify its pass and factory. Measure dynamic
queue memory and setup time before considering a different representation.

**Regression checks.** A resident stage with a mismatched compiled entry
initially admitted an invalid translucent draw. Both map queries now use
the same slot validation. The failing multi-batch Vulkan case passed on
rerun. Additional tests cover swapped slots, equal factory keys with
different permutations, wrong-pass reuse, hash collisions, equivalent
declarations, fixed state differences, cross-table instancing, pass teardown
and weak persistent entries. Existing checks cover layout, alpha, bias,
attachments, static invalidation, shader replacement and aborted publication.

**Validation without probes.** Win64-Debug-DurinEditor passed 711 cases
in `RendererSceneContractTests`, `StaticMeshRenderPreparationVulkanTests`,
`RendererSceneVulkanTests`, `EditorGridVulkanTests`, `MeshPSOPrecacheVulkanTests`,
`MaterialRenderingVulkanTests`, `MaterialCompilerTests`, `RenderShaderContractTests`,
`RHICommandListTests` and `MaterialCookTests`
(`20261224-193102-361019-30100-ctest.log`). Win64-Debug-DurinGame
passed all nine `MaterialCookGameDrawTests` cases using the same run's
`DURIN_MATERIAL_GAME_CORPUS_DIR` at `Build/Stage7P0CookReplay`
(`20261224-193422-001393-40096-ctest.log`). Final Release timing and
platform gates remain open.

#### Stage 7 minimal pipeline lookup results

2026-12-24, `1105276f7` plus this change. UE 5.8.0 retrieves existing
static RHI references in `MeshPassProcessor.inl:100–106` and interns
states in the pass set or persistent table. Durin keeps its existing
[effective equality and ownership](../Runtime/Rendering/Scene/GPUScene.md#cpu-dynamic-instancing)
across both scopes. A miss constructs one immutable state. The persistent
mutex still covers insertion and acquisition of non-default fixed states.
The RHI factories only inspect their own lists and do not call the Renderer.
No lock or wait was added. Precache still builds full PSOs for declared targets.

**Matched Win64 Debug counts.** Compare `Build/P0-after.log` from the
[selection replay](#stage-7-pipeline-selection-results) with `Build/P0-fixed.log`
using the same temporary event probes and window boundaries. Each old
preparation allocated three shared objects. The new initializer stores
plain fixed values. The last three columns were unchanged across runs.

| Window | Temporary fixed objects | Table insertions | Layout locks | Non-default factory locks |
| --- | --- | --- | --- | --- |
| Cold publication | 18 → 0 | 3 | 6 | 7 |
| Dirty rebuild | 18 → 0 | 3 | 6 | 4 |
| Warm visible reuse | 0 → 0 | 0 | 0 | 0 |
| Eight equivalent local requests | 24 → 0 | 1 | 8 | 0 |
| Eight distinct line widths | 24 → 0 | 8 | 8 | 8 |

Across all 13 `StaticMeshRenderPreparationVulkanTests` cases, 598
preparations eliminated 1,794 temporary fixed objects and 373 private
pipeline ID allocations. The replay recorded 184 local and 107 persistent
misses with exactly 291 resolved states. Both runs emitted 598 elements,
issued 76 native graphics creation requests and recorded 799 non-default
factory locks and 623 layout locks. The private initializer occupies 160
bytes inline per staged entry. The construction binding occupies 280 bytes
and the immutable state 96 bytes. These counts establish neither peak
memory savings nor a frame time improvement.

**Contract tests.** The test RHI counts factory entries including defaults.
A local miss requests three states. Repeated hits, a non-default hit after
collisions, a detached persistent hit and private static preparation request
none. Sixteen tasks released together for two colliding values share two
persistent IDs and issue six factory requests. The temporary probes were
removed before final validation.

**Validation.** Win64-Debug-DurinEditor passed 483 cases in
`RendererSceneContractTests`, `StaticMeshRenderPreparationVulkanTests`,
`RendererSceneVulkanTests`, `EditorGridVulkanTests`, `MeshPSOPrecacheVulkanTests`,
`MaterialRenderingVulkanTests` and `RHICommandListTests`
(`20261224-195853-594473-32756-ctest.log`). Win64-Debug-DurinGame passed
nine `MaterialCookGameDrawTests` cases (`20261224-200049-424726-7740-ctest.log`).
The runtime-only change leaves the previous `Build/Stage7P0CookReplay`
material corpus applicable. Release timing and platform gates remain open.

#### Stage 7 pipeline ID ownership and migration

The [mesh draw pipeline migration](Archive/2026-12/UE58MeshDrawPipelineState.md#stage-4-store-commands-directly-and-qualify-the-migration-9d)
supersedes the pointer decision below. Current draws carry packed IDs.
Each destination pass supplies its own local set. Each published source
holds one persistent table reference, including sources sharing a bucket.
The recording join and resource lifetime boundaries still apply.

2026-12-24, Durin `227b09fee` against UE **5.8.0 CL 53629095**.
P1-1 makes the initializer reusable across destinations. Commands still
hold strong references. P1-2 establishes the owners for P1-3 to replace
those references with borrows scoped to recording.
Several draws can use one live set. Separate sets need separate lookups.

**What UE keeps together**

- `Renderer/Public/MeshPassProcessor.h:1847-1882` accepts a shared
  initializer and interns it in the destination draw-list context at
  finalization. `MeshPassProcessor.inl:339-351,382-413` keeps storage,
  visible commands and the local set together on the stack or in one
  graph allocation. View overrides copy commands, resolve the source
  with the supplied set and finalize the changed state in that set
  (`MeshPassProcessor.cpp:1647-1674`). A copy alone cannot extend a set's life.
- `MeshPassProcessor.h:633-659,707-724,1325` packs a 30-bit index,
  scope and validity, compares packed IDs for instancing and checks a
  debug salt for persistent access. Local lookup requires the matching
  set. The persistent table rechecks insertion under the write lock and
  counts references. Freeze can defer removal. Each cached source releases
  a reference, including shared bucket users (`MeshPassProcessor.cpp:433-480,504-581`,
  `PrimitiveSceneInfo.cpp:799-825`).
- `MeshDrawCommands.cpp:1572,1715-1721,1756-1767,1819` passes the set
  to child and serial recording. `MeshPassProcessor.cpp:1230-1236`
  resolves before expanding on a bind change. View and shadow cleanup
  depends on outstanding work in async mode or waits in immediate mode
  (`SceneRenderBuilder.cpp:703-752`). `MeshDrawCommands.cpp:1532-1557`
  clears the command storage and set together.

**First correct the scope**

At the audited revision, preparation chose local, pending or persistent
state before the destination was known (`MeshPassProcessor.cpp:692-707`,
`MeshPassShaderBindings.h:49-72`). A pass enum cannot identify a pass
instance. The two cases below motivated P1-1.

| Evidence | Required contract |
| --- | --- |
| `StaticMeshRenderPreparationVulkanTests.cpp:2506-2523,2598-2615,2683-2699,2722-2746` prepares without a context, then uses the binding for two shadow lists and a non-indexed draw. The source lists survive graph execution. | Reuse selected stages and the initializer. Resolve once in each destination. Preserve independent geometry, bias and effective PSO reuse. |
| `GPUSceneTests.cpp:474-518` copies a local owning ID, destroys the pass, compares the detached command and expects expiry on reset. `MeshPassProcessorTests.cpp:386,772` takes IDs from temporaries. | Test cross-scope matching while both owners live. Test teardown by observing owner release. Rebuild a later draw from retained inputs in a new pass. Never read a destroyed local state. |

**Final representation**

Use a non-owning `const FGraphicsMinimalPipelineState*` for
`FGraphicsMinimalPipelineStateId` in the command and recording cache.
Null means unassigned. Require one pointer and trivial copying. Keep
ownership explicit in the existing pass set and static storage. No
address serialization, ordering by address or lookup after release.
This follows UE's scoped lifetime. Its packed number would require
indexable storage, persistent slot retirement and set propagation through
every independent submission path here. Durin already has stable state
objects and requires effective equality across tables. A new resolver,
global registry, per-draw reference increment or generation table would
duplicate existing storage responsibilities.

| Owner | Transfer and last reader |
| --- | --- |
| Preparation | `FMeshPassShaderBindings` carries selected material stages, selection metadata and one owned value initializer. Remove the optional pending state and implicit context-free persistent lookup. Preserve failed-output atomicity, declared attachments for precache and lazy device shader creation. Independent callers retain values or the actual published owner. |
| Dynamic and picking | The destination pass owns immutable states by value in its existing node-based set. Construct in place on miss. Rehash preserves element addresses. Forbid erasure while readers exist. Intern once per validated homogeneous mask before the element loop. Finalize every element with that local ID. No second lookup on submission. |
| Static and detached | Keep the persistent index weak. Keep a strong reference in the publication key through replacement and in each surviving `FStoredDraw` for direct storage or a shared bucket. Reuse its selection field as part of the owning key. Assign the borrow from the actual stored owner. Release on direct removal or last bucket release. Dropped generations and duplicates retain no extra owner. A detached consumer retains the owned inputs or key, never a local ID alone. |
| Visibility and recording | Visibility packets and visible lists already borrow the stored command. Preserve scene, revision and removal-serial checks and the read phase. State caches borrow for one uninterrupted span inside those owners. Reset on list, pass, owner lifetime or foreign-state boundaries. No CPU minimal ID reaches RHI replay. |

Static publication still validates generation, live primitive, list,
revision and binding before using the neighboring state or weak index
(`StaticMeshRenderer.cpp:240-286`). Keep exact persistent identity and
selection in cache validation. A bucket hit keeps its original owner
(`MeshPassProcessor.cpp:163-235,278-333`). `FCachedMeshDrawCommandInfo`
contains phase-local indices. Equal indices can recur after replacement
or across scenes (`MeshRenderPreparationCommon.h:37-45`,
`GPUSceneTests.cpp:2222-2264`). Reject stale packets before dereference
using the existing storage and serial checks (`SceneVisibility.cpp:245-250,355-360`).
Reacquire from the live owner after mutation. No pointer comparison can
detect reuse of a freed address.

**Equality and last use**

- Keep the pointer fast path followed by P0-3 full value matching.
  Hash shaders and topology consistently for equivalent values. Preserve
  declaration elements, layout, fixed state and alpha checks plus geometry,
  offsets, bindings and bias (`MeshDrawCommandInstancing.cpp:217-259`).
  Distinct equal states can merge and skip a repeated bind. Static bucket
  selection remains stricter. Preserve direct and indirect culling, water
  and picking (`InstanceCulling.cpp:210,568-604`,
  `SingleLayerWaterRendering.cpp:230-257`, `HitProxyRenderer.cpp:207-233`).
- Pass destruction joins setup only (`MeshPassProcessor.h:194-196,243-254`,
  `MeshDrawCommandPassSet.h:139-141`). Child ranges capture the pass by
  address. Synchronous dispatch and unsubmitted groups drain locally.
  Manual GBuffer insertion transfers completion tracking to RDG
  (`MeshDrawCommandInstancing.cpp:34-97,101-188`, `GBufferRendering.cpp:79-85,149`).
  Cascades borrow their own pass sets (`DirectionalShadowRendering.cpp:60-69`).
  Keep `FinishViews` joins for base and cascade handles even without stats
  (`SceneRenderPipeline.cpp:389-417`). GPUScene retirement alone cannot
  release these CPU owners.
- RDG publishes after readers, drains abandoned recordings and orders
  graph deletion (`RDGExecution.cpp:195-211`, `RDGBuilderInternal.h:21-29`,
  `RDGParameters.cpp:733-781,828-846`). Graph storage cannot extend an
  externally borrowed view. RHI owns the compiled request and pipeline
  after recording (`RHICommandList.cpp:955-976,3094-3123`). Keep readiness
  prerequisites without extending the mesh lifetime to GPU completion.

**Implementation gates**

1. [x] **P1-1. Bind identity to the destination.** Preparation now owns
   one initializer and selection. Removed synthetic binding constructors,
   pending state and implicit persistent lookup. Dynamic setup validates
   the destination pass and complete mask before one local lookup. Static
   publication still resolves after source validation. Commands retained
   owning IDs in [P1-1](#stage-7-pipeline-construction-results).
2. [x] **P1-2. Prove retirement before borrowing.** Move the publication
   key to each direct draw or shared bucket. [Verify last release, stale
   packets and delayed recording](#stage-7-static-pipeline-ownership-results).
3. [x] **P1-3a. Pin the source and draw contracts.** Recorded the
   [allocation baseline and reader boundaries](#stage-7-static-source-contracts-and-allocation-baseline).
   Removed bare-index reads and tested growth, reuse and mixed eligibility.
4. [x] **P1-3b. Provide stable storage and migrate by pass.** Migrated
   publication, selection and removal together. Retained owning command
   IDs and reran the P1-2 lifetime and rendering checks.
5. [x] **P1-3c. Switch all command and recording readers together.**
   Separated the strong publication key from borrowed IDs. Verified
   rehash stability, cross-scope collisions, bind counts, retirement,
   compaction, fallback and pixels. Recorded allocation and Release
   diagnostics without adding a wait or compatibility lookup.

#### Stage 7 pipeline construction results

UE assigns local IDs in `FDynamicPassMeshDrawListContext::FinalizeCommand`.
Durin resolves the destination once per validated homogeneous mask in
`FMeshPassProcessor::BuildMeshDrawCommands`. The destination pass owns
the set and rejects lookup after setup closes. This keeps one lookup for
several elements. Preparation can outlive a destination and feed another.
Local command copies stay within their owner's recording phase.

The contract tests cover preparation without fixed-state requests, equal
declarations, collisions, pass teardown with a second live destination,
and rebuilding from retained inputs. Vulkan coverage uses real shadow
destinations for indexed and non-indexed draws, a rejected mask, wrong
pass, static publication and equivalent-state bind reuse. Editor grid
validation resolves its retained values in a local set. No new wait,
persistent fallback or ID representation was introduced.

**Validation.** Win64-Debug-DurinEditor passed 238 cases in
`RendererSceneContractTests`, `StaticMeshRenderPreparationVulkanTests`,
`RendererSceneVulkanTests`, `EditorGridVulkanTests`, `MeshPSOPrecacheVulkanTests`
and `MaterialRenderingVulkanTests` (`20261224-202009-334041-49160-ctest.log`).
Win64-Debug-DurinGame passed nine `MaterialCookGameDrawTests` cases using
`Build/Stage7P0CookReplay` (`20261224-202216-272804-49916-ctest.log`).

#### Stage 7 static pipeline ownership results

**Storage boundary.** UE 5.8.0 stores direct commands in a sparse array
per pass (`MeshPassProcessor.h:1963-1974`). Each scene has separate
`CachedDrawLists` and `CachedMeshDrawCommandStateBuckets` arrays
(`ScenePrivate.h:1580-1581`). A source uses a direct index or a bucket ID.
Finalization acquires a persistent reference per source. Removing that
source releases it even when the bucket survives
(`MeshPassProcessor.cpp:1975,2131-2158`, `PrimitiveSceneInfo.cpp:799-825`).

Durin's `FScene::CachedDrawLists` points to one scene storage. Its
`CommandIndex` identifies the source entry even for bucket users. That
entry retains material resources and validates the input binding. The
existing `FStoredDraw` pairs a command with its key in either destination.
`Publish` moves the key into the draw and sets the ID from that key.
The command dies before the key. A bucket hit keeps the original draw
and increments only the source count. Static matching requires identical
keys. Cross-table instancing still accepts equal effective states.

Adding a per-pass list alongside this storage would duplicate indexing.
The [planned replacement](#stage-7-per-pass-static-storage-audit) must preserve source material lifetime, pass lookup,
address stability and stale-packet rejection. Measure the allocations for
direct draws, entries and buckets separately before changing that layout.
The deferred context builds and publishes commands. It owns no live list.

**Retirement checks.** With transient keys gone, subtracting the one
remaining command reference leaves one owner per stored draw. Tests
cover duplicate sources, replacement in the same slot, bucket-to-direct
and direct-to-bucket changes, detach, reset, RHI release and shader map
replacement. The Vulkan visibility test rejects a packet captured before
removal with the same GPUScene revision. The removal serial protects the
borrow even when indices recur.

With statistics disabled, a mixed static and dynamic pass gates child
recording and publication separately. The existing pass join covers both.
Both minimal states expire before delayed RHI replay draws the two commands.
A failed group discards successful siblings. An exception unwinding an
unsubmitted group drains its reader before pass destruction. This tests
the recording group's cleanup. The public RDG execute boundary is
`noexcept` and treats callback exceptions as fatal. No recovery path or
production wait was added. [P1-3c](#stage-7-borrowed-pipeline-id-results)
repeated these checks with the stored key as sole owner.

**Validation.** Win64-Debug-DurinEditor passed 762 cases in
`RendererSceneContractTests`, `StaticMeshRenderPreparationVulkanTests`,
`RendererSceneVulkanTests`, `RenderContractTests` and `RHICommandListTests`
(`20261224-202912-714470-8580-ctest.log`). Win64-Debug-DurinGame passed
nine `MaterialCookGameDrawTests` cases using `Build/Stage7P0CookReplay`
(`20261224-203126-479788-43660-ctest.log`). Release measurements remain open.

#### Stage 7 per-pass static storage audit

Durin `f4b305681` against UE **5.8.0 CL 53629095**. Design only.
**Replace the global source slots before borrowing pipeline IDs.** Keep
`FCachedMeshDrawCommandStorage` as the single scene owner and ordered writer.
Keep `FStoredDraw` as an inline pair of owning key and command. Remove its
separate allocation and the extra scene lookup.

**What UE actually guarantees**

| Path | UE 5.8.0 | Consequence for Durin |
| --- | --- | --- |
| Source | `PrimitiveSceneInfo.cpp:612-727` compacts per-mesh pass masks and prefix offsets into primitive-owned command infos. `MeshPassProcessor.h:1939-1956` names the pass and either a direct index or a bucket ID. | Keep the existing mask and popcount calculation. Store the source record at that offset instead of an integer pointing into a second source table. |
| Direct | `ScenePrivate.h:1580-1581` partitions both destinations by pass. `FCachedPassMeshDrawList` contains a sparse command array and a lowest-free search hint (`MeshPassProcessor.h:1963-1974`). Removal lowers that hint (`PrimitiveSceneInfo.cpp:819-828`). | Live indices must survive unrelated erase and growth. Lowest-index allocation order has no draw semantics here. Reuse holes without shifting live slots. |
| Shared | `MeshPassProcessor.h:1323-1353,1976-2011` keys `FStateBucketMap` by command hash and full instancing equality, including pipeline identity. Its value counts sources. `RobinHoodHashTable.h:345-377,485-487,857-865` separates element indices and reusable key/value slots from the lookup table. | A bucket ID addresses the canonical draw, never a hash position. Rehash must preserve IDs. UE's growable arrays do not promise permanent addresses. |
| Build | `MeshPassProcessor.cpp:1921-1925,1975,2094-2162` chooses bucketing with GPUScene, acquires the persistent ID before deferred hashing and replaces temporary indices at merge. `PrimitiveSceneInfo.cpp:735-764` joins parallel builders before ordered publication. | Preserve Durin's single writer, plain source count and deferred ID lookup. No immediate writer, atomic bucket counts or additional waits. |
| Read and retire | `SceneVisibility.cpp:1293-1315` resolves pass and destination once. `PrimitiveSceneInfo.cpp:795-840` removes the direct draw or decrements the bucket and releases a persistent reference per source. | Reuse the P1-2 ownership rule. The last source destroys the canonical draw and its key. Each source releases its own material resources independently. |

**Target layout and ownership**

Today the path is primitive offset, global source slot, heap entry, then
heap draw or bucket (`SceneInfo.h:37-54,118`, `MeshPassProcessor.h:338-372`).
The target is primitive offset, inline source record, then one pass-local
destination. Visibility borrows that command directly through recording.

- Replace the integers in `FPrimitiveSceneInfo::StaticMeshCommandInfos`
  with source records containing `FCachedMeshDrawCommandInfo`, binding
  identities, validated input and retained `FMeshMaterialUniforms`.
  Move the current source fields from `FEntry` there. Use a lightweight
  shared header for the info and uniform value types now in `MeshRenderPreparationCommon.h:38-45` and
  `MeshDrawCommandPassSet.h:113-117`. Avoid a dependency from `SceneInfo.h`
  on the pass implementation. Preserve the existing mesh-list, owner and revision checks.
  The source is located by primitive, current list, mesh and pass.
  Two sources sharing a bucket can have identical draw infos.
- Use one fixed array indexed by `EMeshPipelinePass` under the scene owner.
  Each partition contains a direct list of `FStoredDraw` and a bucket table
  of `{Draw, Hash, Num}`. Only bucket lookup needs the hash index. Keep one
  scene-wide publication task, source registry for detach/reset, serial and
  live source count. `Num()` still counts published sources, excluding holes.
  Delete global `Entries`, `FreeIndices`, and global bucket storage in the same cutover. No translation or mirror table.
- A valid info has a valid pass and exactly one nonnegative destination
  index. An unpublished or rejected slot has neither index.
  Reject inconsistent or out-of-range handles before indexing. Keep
  `CommandIndex` for direct draws and `StateBucketId` for shared draws.
  Validate membership through the live primitive. Selecting a
  source already returns the command. A surviving bucket cannot answer
  whether another primitive still references it.
- Retain `FStoredDraw` because both destinations need the same canonical
  key and destruction order. Keep the key first so it outlives the command.
  Before changing the ID alias, give the key an explicit owning state
  reference (`MeshPassShaderBindings.h:10-31`). Otherwise changing the
  alias also silently removes the static owner's reference.
  Moving it into every source repeats selection and strong references on
  bucket hits. Moving it into every command penalizes dynamic draws. Keep
  source uniforms outside the shared draw. `FRHIUniformBufferRange` can
  retain a resource owner while the draw's shader parameters borrow raw
  resources (`RHIResources.h:947-953`, `SurfaceMaterial.h:131-148`,
  `MeshDrawCommandPassSet.h:113-117`). Two equivalent bindings need not
  have interchangeable owners. On removal release the destination before
  clearing that source's retained inputs.

- [x] **P1-3b.1. Stable storage in Core**

Provide one paged sparse array for direct draws and bucket values.
Allocate pages on demand, grow only the page directory geometrically
and recycle holes in constant time without separate nodes. Support
in-place construction of immovable values, checked index limits, invalid
slot rejection, immediate destruction on erase and full release on reset.
Test page boundaries, failed construction, reuse, alignment and allocation
counts against page count. Measure unused capacity for small passes.
`IndirectArray.h:12,53-55` allocates per element. A vector of inline
values would relocate live commands during growth.

- [x] **P1-3b.2. Renderer cutover**

Keep the bucket hash index separate from payload addresses. Rehash only
the lookup metadata. Measure hash node costs independently and use one
hash-to-slot index with full collision checks. No mirror or second cache.

Move sources and both destinations together using the Core storage above.
Preserve live indices and addresses on unrelated insertion, growth, rehash
and erasure. This address guarantee is a Durin storage choice. Readers
still reacquire after mutation. Removal invalidates pending packets before
dereference. Already appended visible lists require an immutable read phase
through recording. Keep the existing publication and retirement boundaries.

**Publication and sharing constraints**

1. Keep generation, live handle, list, revision and binding checks ahead
   of persistent lookup (`StaticMeshRenderer.cpp:94-111,251-285`). Size
   source storage once from relevance masks. Leave rejected offsets empty.
   Use the same install operation for a single-source change. Replace a
   live destination exactly once, including direct/bucket transitions.
   Preserve adjacent pipeline reuse. Resolve the source offset once for
   duplicate validation and insertion. The current `FindCachedCommand`
   followed by `Publish` repeats that lookup after `BeginPublication`
   has normally cleared the primitive (`MeshPassProcessor.cpp:202-215,254-321`).
   Keep the numeric-edit reuse checks and explicit replacement semantics.
   Never skip a changed draw based only on equal pipeline and binding keys.
2. Keep storage sharing separate from view instancing. Durin can mix
   direct and shared draws within a pass. Multi-instance draws and
   instance-rate streams stay direct. Translucent ordering restricts
   run merging even when static storage can be shared. Preserve depth
   bias, binding, geometry, declaration and layout checks. Test nonzero
   `FirstInstance` on direct and indirect paths before changing eligibility.
   `GeometryWithoutInstanceOffset` masks it for grouping while static-slot
   submission can preserve it (`MeshDrawCommandInstancing.cpp:209-225,362-375`, `MeshPassProcessor.cpp:455-460`). Never merge distinct
   geometry stream offsets merely because bucket numbers match.
   Bucket IDs only sort opaque candidates within a pass. Changing reuse
   order can change run adjacency. Check draw counts and pixel results
   without imposing a global index order.
3. Keep hashing in ordered publication for the first cutover. Workers
   have no ID and today's command hash skips the pipeline component
   when it is null (`MeshDrawCommandInstancing.cpp:226-249`). If profiling
   warrants UE-style prehashing, use the same hash function with the
   initializer's shader/topology inputs and prove parity with published
   commands. Never acquire persistent IDs early or hash the command twice.
   Always resolve collisions by exact key and full draw comparison.

**Acceptance before P1-3c**

- Exercise identical integers across passes and scenes, collisions,
  rehash and growth, holes, same-slot reuse, repeated replacement,
  invalid indices, partial publication and last release. Reject stale
  packets after removal and preserve live addresses on growth. Reacquire by source
  after mutation. Verify water's two passes, shadow bias, translucency,
  picking exclusion, instance streams, fallback and material reload.
- Preserve mask ordering, owner revision and destination on numeric edits.
  Do not require global numbering, distinct infos for shared sources or
  one specific free slot.
- Compare the P1-2 baseline and both cutovers on cold publication,
  unchanged frames and repeated dirty updates. Count live sources, direct
  draws, unique buckets, hash nodes, capacity, holes, allocation calls,
  retained and peak bytes per pass. Include source vectors, material
  collections and command payloads. Measure Release publication, selection
  and recording on the two-view 1024-instance three-cascade replay plus
  direct-heavy and heavily shared scenes. Verify identical draw results,
  P0-3 factory counts and the P1-2 retirement tests. No savings claimed
  from layout alone.

#### Stage 7 static source contracts and allocation baseline

P1-3a checked Durin `062a56bc6` against UE 5.8.0 CL 53629095.
UE resolves primitive membership by relevance offset before choosing a
pass-local direct index or bucket (`SceneVisibility.cpp:1293-1315`,
`MeshPassProcessor.h:1939-1956`). Durin now has one read path,
`SelectStaticCommand`. Removed the bare-info lookup and its helper.
Reject invalid passes before mask arithmetic. Global storage and owning
IDs remain until their respective cutovers.

Tests now resolve the current owner, list, mesh and pass, check optional
input identity and preserve direct instance-stream offsets 17 and 23.
Numeric edits preserve owner revision and destination. Tests compare
reacquired live addresses across growth and hole reuse without reading
an expired pointer. They allow identical destinations for shared sources.
Sky capture precedes publication. Receiver and cascade tasks depend on
publication. Abort cleanup and `FinishViews` retire recording readers even
with statistics disabled (`SceneRenderPipeline.cpp:218-241,348-371,404-417`,
`SceneVisibility.cpp:453-466,573-594`). No new wait is needed.

**Win64 MSVC Debug CPU allocation baseline**

`FGPUSceneTests.StaticSourcesSurviveGrowthHolesAndRepeatedPublication`
publishes 256 Forward sources, one mesh per primitive, one pre-interned
pipeline, one vertex stream (24 B), one fragment parameter (40 B) and one
collection range (24 B) per input. Direct draws use two instances.
Single-instance draws group by first vertex, either eight keys or 256.
Mixed uses odd direct sources and four even keys. Each cell below gives
allocation calls, requested bytes, retained bytes and peak live bytes,
in that order. Retained and peak include surviving earlier requests.

| Layout | Direct / buckets | Cold publish | Each refill of 86 sources |
| --- | ---: | ---: | ---: |
| Direct | 256 / 0 | 7697 / 249327 / 173583 / 173855 | 2408 / 75680 / 173959 / 174231 |
| Shared | 0 / 8 | 6223 / 150583 / 58839 / 59175 | 1892 / 41280 / 59215 / 59551 |
| Unique | 0 / 256 | 7970 / 274398 / 192542 / 192814 | 2494 / 78432 / 193294 / 193566 |
| Mixed | 128 / 4 | 6961 / 199935 / 116207 / 116479 | 2150 / 58480 / 116583 / 116855 |

Source capacity was 316 throughout. Bucket capacities in table order were
0, 9, 316 and 4, with one hash node per bucket and 8, 8, 512 and 8 bins.
Entry, stored draw, bucket and command sizes were 104, 320, 328 and 280 B.
Both dirty rounds removed every third source starting at zero, leaving
170 sources. Only Unique lost buckets (86). Free lists took 12 calls and
1136 B on first removal (24 and 2272 B for Unique), zero on second removal.
Each refill closed all holes. All twelve 256-source read scans allocated
nothing. Focus on publication and storage before adding any lookup work.

Two independent runs matched all 32 phase records. Temporary render-thread
`_CrtSetAllocHook` instrumentation tracked request IDs and frees, including
draw construction and publication, excluding fixture setup, resource
initialization, assertions, CRT internals and allocator headers. No reallocs
occurred and all tracked allocations drained at teardown. Probes were
removed. Debug iterator overhead is included. This isolated workload
does not measure whole-frame allocations, GPU memory or Release timings.

After probe removal the six Win64 Debug Editor targets passed 242 tests
(scene contracts, static preparation, scene rendering, editor grid, mesh
PSO precache and material rendering). Game passed all nine
`MaterialCookGameDrawTests` using the P0 cooked corpus.

#### Stage 7 paged sparse storage results

P1-3b.1 on Durin `c749ba24c` plus this change. Win64 MSVC Debug Editor
`CoreUtilityTests` passed all 125 tests. The three new cases cover stable
addresses across 32 pages, over-aligned immovable values, allocation and
construction failures, immediate destruction, reset, invalid indices and
reuse after signed index exhaustion. Erasing and refilling 128 of 256 slots
made no additional allocation requests.

A temporary counting resource measured the default eight-slot pages with
8-byte-aligned stand-ins sized from the P1-3a baseline. Bytes include live
pages and directory storage above the empty container. Calls are cumulative.

| Live values | Unused slots | Calls | 320 B draw | 328 B bucket |
| ---: | ---: | ---: | ---: | ---: |
| 1 | 7 | 2 | 2632 B | 2696 B |
| 4 | 4 | 2 | 2632 B | 2696 B |
| 8 | 0 | 2 | 2632 B | 2696 B |
| 9 | 7 | 4 | 5264 B | 5392 B |
| 256 | 0 | 42 | 84304 B | 86352 B |

Eight slots limit first-page slack to seven values while keeping 256
values in 32 pages with ten directory allocations on this toolchain.
The probe was removed. See the renderer measurements below.

#### Stage 7 per-pass static storage results

P1-3b.2 on `6b64f0be5` plus this change. Checked the installed UE 5.8.2
implementation in `D:/Programs/UE_5.8` at `PrimitiveSceneInfo.cpp:671-716,797-821`,
`ScenePrivate.h:1651-1652` and `SceneVisibility.cpp:1296-1304`. Primitive
membership now selects one pass-local destination. The scene owns both
paged lists per pass and one hash index over bucket IDs. Empty passes
construct no containers. Removed the global source and destination tables,
free lists, per-entry heap objects and duplicate lookup at ordered merge.
Workers reject a second candidate for the same mask bit. A single update
acquires its destination before releasing the previous one. The stored key
and command both retained pipeline references at this stage.

The instancing hash masks `FirstInstance`. Stored draws now compare the
complete arguments as well as the pipeline and instancing state. Two
otherwise identical indexed draws starting at 17 and 23 exercise the
collision in one pass. This keeps the canonical draw exact without changing
view instancing eligibility. Tests also cover equal indices in different
passes, a rejected middle offset, direct and bucket transitions, shared
draws with independent uniform owners, invalid destinations and last release.

**Win64 Debug allocation comparison**

Repeated the [P1-3a workload](#stage-7-static-source-contracts-and-allocation-baseline)
twice with the same counting boundaries. Each cell lists calls, requested
bytes, retained bytes and peak live bytes. Both runs matched throughout.

| Layout | Direct / buckets | Cold publish | Each refill of 86 sources |
| --- | ---: | ---: | ---: |
| Direct | 256 / 0 | 7474 / 246015 / 170583 / 170871 | 2322 / 40592 / 170583 / 170871 |
| Shared | 0 / 8 | 6202 / 144079 / 53455 / 53807 | 1892 / 33712 / 53455 / 53807 |
| Unique | 0 / 256 | 7732 / 263470 / 186886 / 187174 | 2408 / 42656 / 186886 / 187174 |
| Mixed | 128 / 4 | 6842 / 196343 / 113351 / 113639 | 2107 / 37152 / 113351 / 113639 |

Each Forward source vector has one slot. Removing every third primitive
leaves 170 live sources. Direct retains 256 slots with 86 holes. Unique
retains 256 bucket slots with 86 holes. Shared retains all eight buckets.
Mixed retains 128 direct slots with 43 holes and four live buckets in eight
slots. Each live bucket has one hash node. Unique refill requests 86 more
allocations and 2064 more bytes than Direct, consistent with one 24 B
node per new bucket. Removals and all twelve selection scans allocated
nothing. Each refill returned to cold retained bytes. All tracked requests
drained at teardown. No reallocation or tracking collisions occurred.
Raw records are in `Build/Stage7P13b-alloc{1,2}.txt`. Keep eight slots
per page for now. The mixed case leaves four unused bucket slots.
This fixture excludes empty scene construction and GPU memory.

**Win64 Release Vulkan diagnostic**

Compared the pre-cutover renderer in `6b64f0be5` with this change on
RTX 3090, Tracy disabled. Adapted
`FMaterialCustomDataVulkanTests.StableInstancesMatchDynamicMaterialsAcrossPassesAndGPUGrouping`
temporarily. Two 192 × 192 views offset by 0.02, three depths (0.2, 3.7,
7.2), six populated shadow cascades. The 1024-instance ISM uses dynamic
collection, so it exercises recording but no static selection. Added a
separate scene of 256 ordinary proxies using one tinted parameter material.
Forced direct storage in one control by disabling sharing at publication.
The other kept normal sharing. Each static run alternates unchanged frames
and invalidating 86 primitives before submission. Omit 30 warmups and
the final readback. Sum CPU scope durations across workers for ordered
merge, static relevance selection and draw recording. These can overlap.

| Layout and version | Dirty publish | Unchanged select | Dirty select | Unchanged record | Dirty record |
| --- | ---: | ---: | ---: | ---: | ---: |
| Direct before | 242.05 | 473.15 | 512.50 | 170.15 | 208.90 |
| Direct after | 57.00 | 102.25 | 114.85 | 72.70 | 70.15 |
| Shared before | 271.75 | 404.15 | 485.50 | 159.75 | 194.90 |
| Shared after | 100.55 | 96.60 | 103.85 | 67.60 | 68.85 |

Medians in µs over 60 frames per column. Unchanged frames did no
publication. ISM recording medians over 120 frames were 123.6 and 112.7 µs
before and after. The machine was not isolated and even unchanged work
varied substantially between runs. **Do not infer a speedup.** Repeat
under matched quiet conditions for performance acceptance.

All 151 frame counter records matched per workload, including six nonempty
shadow recordings and eight draw recordings per family. Final readbacks
matched byte for byte. The direct and shared images also matched each
other (63 colors). ISM produced 204 colors. Raw CSV and RGBA files in
`Build/Stage7P13b/` use `prior-` and `color-` for the static comparison,
`base-ism` and `new-ism` for the dynamic control. Discard the other static
pilots because instance custom color was absent on ordinary proxies.
Temporary probes and the forced storage override were removed.

**Validation.** After probe removal, Win64 Release Editor passed the
original unmodified Vulkan case (`20261224-224954-759654-11408-ctest.log`).
Win64 Debug Editor passed 799 cases in `RendererSceneContractTests`,
`StaticMeshRenderPreparationVulkanTests`, `RendererSceneVulkanTests`,
`EditorGridVulkanTests`, `MeshPSOPrecacheVulkanTests`,
`MaterialRenderingVulkanTests`, `RenderContractTests` and
`RHICommandListTests` (`20261224-225134-548801-56272-ctest.log`), including
the fixed-state factory and recording retirement contracts. Seven
`MaterialCookTests` cases regenerated `Build/Stage7P13bCook`. Win64 Debug
Game passed all nine `MaterialCookGameDrawTests` with this corpus
(`20261224-222523-518066-36960-ctest.log`). The final Stage 7 cross-platform
and whole-workspace gates remain open.

#### Stage 7 borrowed pipeline ID results

Historical measurements for the pointer implementation. For current
ownership see [CPU dynamic instancing](../Runtime/Rendering/Scene/GPUScene.md#cpu-dynamic-instancing).

P1-3c on `9a6fcf2c4` plus this change. Rechecked UE 5.8.2
`MeshPassProcessor.h:619-670` and `MeshPassProcessor.cpp:433-504,2007`.
UE resolves packed IDs in local or persistent storage. Durin uses the
[planned pointer representation](#stage-7-pipeline-id-ownership-and-migration)
with the same owner boundaries. A local miss constructs the immutable
state in the destination pass node. The persistent index remains weak.
A stored key owns one reference per canonical draw. Ordered merge retains
one neighboring reference per active pass because processing a later range
can first retire an earlier source. Commands and recording caches own none.

Forced a pass-set rehash after capturing a command. The original ID still
matched, including after collisions. A distinct layout wrapper isolated the
local lifetime in delayed and abandoned recordings. The static key and
local node each retained their resource until recording publication,
then released it before native replay. The existing joins cover this
boundary with statistics disabled. Independently retained draws use
explicit owners. Reusing an initializer in another pass creates a local
identity there. Equivalent states still share runs and avoid redundant
pipeline binds.

**Win64 MSVC Debug allocation comparison**

Temporary render-thread CRT instrumentation on
`FGPUSceneTests.StaticSourcesSurviveGrowthHolesAndRepeatedPublication`.
The command shrank from 280 to 272 B and the recording cache from 256
to 248 B. The 40 B key plus command occupies 312 B per stored draw
(previously 320 B). A bucket occupies 320 B (previously 328 B).
The 96 B state now lives inside a 120 B node. Previously each 40 B
node also required a 112 B shared allocation.

| Workload | Calls before / after | Peak requested live bytes before / after |
| --- | ---: | ---: |
| 256 local states | 785 / 529 | 62470 / 54278 |
| Direct | 7474 / 7474 | 170871 / 168823 |
| Shared | 6202 / 6202 | 53807 / 53743 |
| Unique | 7732 / 7732 | 187174 / 185126 |
| Mixed | 6842 / 6842 | 113639 / 112551 |

Local insertion used 256 colliding line widths. The second lookup sweep
allocated nothing. Both runs retained 15319 B of tracked requests after
pass teardown, including allocations outside the pass in the test RHI.
Static workloads follow the [P1-3b.2 boundaries](#stage-7-per-pass-static-storage-results).
Peak reduction tracks allocated slots including page slack. No static
requests survived teardown. Raw records are in `Build/Stage7P13c-before.txt`
and `Build/Stage7P13c-after.txt`.

**Release replay and validation**

Win64 Release Editor, Tracy off, RTX 3090. Reused the
[P1-3b.2 workload](#stage-7-per-pass-static-storage-results) with identical
timing probes and controls. Each block ran three processes per scene,
30 warmups and 120 samples per process. Within each block the second
round reversed scene order. The table gives ranges of run medians in
µs for InitViews and summed draw recording scopes. Static samples mix
unchanged frames and updates to every third primitive.

| Scene | Borrowed first | Owning control | Borrowed repeat |
| --- | ---: | ---: | ---: |
| ISM InitViews | 67.2–71.0 | 67.5–73.0 | 66.2–69.35 |
| ISM recording | 109.35–120.0 | 104.4–115.55 | 106.5–116.7 |
| Direct InitViews | 582.1–1683.25 | 555.65–569.55 | 515.15–588.9 |
| Direct recording | 83.5–158.5 | 74.35–77.1 | 61.7–77.9 |
| Shared InitViews | 618.1–726.35 | 612.0–649.15 | 556.65–648.15 |
| Shared recording | 70.75–101.65 | 69.1–79.65 | 73.85–78.6 |

The initial direct recording increase did not persist on repeat. Keep
the slow run in the comparison. The machine was not isolated, so these
samples cannot establish a speedup or bound a regression. All 27 runs
matched their scene's counter sequence over 151 frames and final RGBA
readback. Raw files in `Build/Stage7P13c/` use `borrowed`, `repeat1`,
`repeat2`, then `owning`, `owning1`, `owning2`, then `return`, `return1`,
`return2`. The temporary probes and direct override were removed.

Win64 Debug Editor passed all 799 cases in the same eight targets as
P1-3b.2 (`20261224-225937-005003-46576-ctest.log`), including P0-3
fixed-state requests, cross-table grouping and bind counts, compaction,
fallback, material reload and owner retirement. Win64 Debug Game passed
nine `MaterialCookGameDrawTests` (`20261224-230113-114275-46488-ctest.log`).
The change affects CPU state ownership only, so the P1-3b.2 cooked corpus
still applies. The original Release Vulkan case passed after probe removal
(`20261224-231308-353001-51664-ctest.log`).

#### Stage 7 recording width and consumer results

2026-12-24, `8ab531d28` plus this change. Rechecked UE 5.8.2
`MeshDrawCommands.cpp:1395,1619–1630,1704,1806`. GBuffer decides RDG
pass ownership at declaration. Full-pass dispatch samples the command
count again immediately before allocating children. Pending setup exposes
the cached plus dynamic upper bound and gates the workers. Each worker
slices the actual list after setup and finishes even an empty slice.
Completed setup publishes the visible command count through the task's
acquire read. Inline setup uses the same list. Neither scheduling read
waits or requires ID upload. Already scheduled children are never resized.

`CompletePassSizesRecordingAtDispatchAfterRejectionAndCompaction` replayed
a manual raster pass after setup. At 64 commands per list, all rejected,
one group and 64 groups recorded inline with one clear. 65 groups recorded
two lists. Each nonempty case consumed 1,024 sources, reported 1,024
successes and replayed one native draw per group in order. The test also
caps width at one and at three with a one-command grain. The gated setup
case covers early dispatch, empty child retirement and deferred publication.
Material Vulkan tests compare forced serial and parallel output.

Removed the tautological attempted-count check and kept the successful
plus rejected invariant and independent GBuffer accounting. HZB reduction
counts hits across all ranges even after the candidate cap. Water resource
preparation can still speculate. Both existing water ID uploads now precede
texture creation within the water consumer, bringing the shading join
forward across snapshot and depth graph declaration. Vulkan tests with
independently withheld fragment variants verified double rejection skips
water textures and passes, while depth alone or shading alone retains the
chain. Empty sorted translucency preserves color and depth loads, stores,
hybrid statistics and the optional timing root.

**Scheduling measurements.** Win64 Debug Editor, temporary probes removed.
One view, 4,096 proxies, 512 point lights, five warmups and 51 samples per
case in `RendererSceneVulkanTests`. Times in microseconds from launch
through `ProcessRenderThreadTasks` include light completion. Each column
reports its own distribution. Sparse used perspective culling and dense
disabled frustum culling.

| Visible | Launch median | FinishLightVisibility median / p95 | Total median / p95 |
| ---: | ---: | ---: | ---: |
| 32 | 853.1 | 0.4 / 0.9 | 1,921.3 / 2,570.6 |
| 4,096 | 685.9 | 0.5 / 1.4 | 11,640.1 / 20,443.1 |

Frustum reduction was still pending after light completion in all 102
samples. The first probe incorrectly checked the auxiliary `SceneInfos`
array. The reported run verified `Counts.VisiblePrimitives` instead.
In `PendingChildPublishesAfterSubmitAndParentSuffixWaits`, delaying the
second child with a requested 5 ms sleep produced first count reads of
15,996 and 14,663 µs and repeat reads of 1.0 and 1.2 µs, all returning two.
These two injected waits include OS scheduling. The probes establish
where blocking occurs. They cannot estimate production speedup. Keep
the dense relevance layout, light join and statistics scope pending
representative Release traces.

Win64 Debug Editor passed 233 cases across RendererSceneContractTests,
StaticMeshRenderPreparationVulkanTests, RendererSceneVulkanTests,
MaterialRenderingVulkanTests and WaterSurfaceRenderingVulkanTests
(`20261224-233637-090002-43468-ctest.log`). After probe removal,
RHICommandListTests passed 247 cases and RendererSceneVulkanTests
passed 29 again (`20261224-233850-498471-57296-ctest.log` and
`20261224-233942-116673-35720-ctest.log`).
Win64 Debug Game passed all nine MaterialCookGameDrawTests against the
unchanged P1-3b.2 cooked corpus (`20261224-234031-881044-19304-ctest.log`).

#### Stage 7 Release recording and uniform admission

2026-12-25. Compared `6e471e3cb` (renderer at `cb410fa8e`) with the
Vulkan admission change in this commit. Win64 Release Editor, Tracy
off, RTX 3090, eight scheduler workers. Temporary probes adapted
`FMaterialCustomDataVulkanTests.StableInstancesMatchDynamicMaterialsAcrossPassesAndGPUGrouping`.
One 384 × 192 view or two 192 × 192 views, three populated cascades per
view, the [same layout](#stage-7-per-pass-static-storage-results) with
256 static proxies or 1,024 instances. The static replay invalidated
every third proxy on alternate frames. Expanded runs disabled dynamic
instancing. The expanded ISM also disabled GPU culling. Omit 30 warmups
and the final readback from 151 frames per run. Times below are median
and p95 in µs. No exclusive GPU lane was established. Treat these as
diagnostics only.

**Scheduling.** UE 5.8.2 `MeshDrawCommands.cpp:1395,1621–1623,1704–1719`
uses the setup bound then slices the published work. Durin's sampled
dispatches all saw completed setup. No result here removes the need for
the gated pending-setup test. Overlap is the sum of child recording spans
divided by the interval from first start to last end, per family. It
includes preemption and lock waits. A span covers the child draw loop
before `FinishRecording`. Delay measures queueing to that loop.

| Final workload | GBuffer commands / children | Median overlap | GBuffer publication | Family submission |
| --- | ---: | ---: | ---: | ---: |
| Static merged | 1 / 0 | — | 0 / 0.1 | 732 / 1,161 |
| Static expanded | 256 / 4 | 3.21 | 121 / 222 | 1,021 / 1,432 |
| Static expanded repeat | 256 / 4 | 3.24 | 110 / 225 | 1,027 / 1,476 |
| Static expanded serial | 256 / 0 | — | 0.1 / 0.1 | 1,052 / 1,643 |
| Static expanded inline RHI | 256 / 4 | 3.00 | 78 / 167 | 1,044 / 1,569 |
| Static expanded without per-view statistics | 256 / 4 | 3.29 | 106 / 207 | 1,012 / 1,505 |
| Two static views expanded | 512 / 8 | 2.89 | 5 / 21 | 1,729 / 2,310 |
| ISM merged indirect | 1 / 0 | — | 0 / 0.1 | 306 / 580 |
| ISM expanded direct | 1,024 / 8 | 5.56 | 597 / 1,502 | 9,830 / 12,525 |
| ISM expanded direct repeat | 1,024 / 8 | 6.23 | 992 / 2,543 | 9,768 / 13,965 |
| ISM expanded direct serial | 1,024 / 0 | — | 0.1 / 0.3 | 9,640 / 11,609 |

All 480 static and 960 direct ISM child lists in the first single-view
runs were nonempty with 64 and 128 commands respectively. Median launch
delay was 11.4 and 15.9 µs. Serial work happens before publication.
The table measures the RenderThread call, including waits, without
presentation or GPU completion. Keep the worker cap and grain unchanged.

**Attribution.** `ExecuteFamily` read single-view invocation counts before
and after submission. A temporary try-read fell through to the blocking
read only on a pending group. No sampled natural read saw one. Static
expanded p95 was 0.1 / 0.4 µs for entry / exit, direct ISM 0.3 / 1.2 µs.
Two expanded views used scoped counters (0.2 µs p95 summed per family).
Telemetry remained enabled even in the statistics-off control.
In a separate Release RHI test, both delayed-child try-reads saw pending
work. A requested 5 ms sleep produced first reads of 14,459.7 and
14,963.3 µs and repeats of 0.5 and 0.7 µs, always two draws. These include
OS scheduling. Preserve the invocation boundary and the independent
recording lifetime join in `FinishViews`.

**Vulkan.** UE sets the dynamic offset in `MeshPassProcessor.cpp:1338`
and allocates short-lived uniform data from aligned temporary blocks
in `VulkanUniformBuffer.cpp:39–46`. Durin's static-slot path creates
a 16-byte uniform range per offset. A separate pass timed view setup,
uniform creation and shader parameter binding. Static merged, expanded
and direct ISM issued 4, 649 and 4,096 uniform requests per family across
GBuffer and shadows. For 649 requests the original median sums across
workers were 248, 19,988 and 167 µs. The reservation lock protected a
walk of every preceding live slot for every packed append.

The pool now consumes ordered free ranges, including the free tail,
and coalesces on the last reservation release. Keep original alignment,
first fit, growth, mapped flush serialization and exact retirement. A
frame reset would reuse slots while payloads can still reference them.
With the same probes, summed uniform creation fell to 948 µs for 649
requests and from 562,344 to 7,057 µs for 4,096. Without per-draw timers,
static expanded GBuffer publication changed from 3,149 / 5,567 to
121 / 222 µs and direct ISM from 23,693 / 75,470 to 597 / 1,502 µs.
The measurements do not separate mutex sleep from useful work.

**Evidence.** Local `Build/Stage7Final/` contains CSVs, RGBA readbacks,
`summary.csv`, probe sources, `measure.py`, `verify.py` and `delayed.log`.
`new-` identifies the free-range runs and `-slots` the per-draw probes.
All 15 paired runs matched per-frame counts, capacities, slice widths
and final pixels. The harness submits begin/end frames on RenderThread
without the GameThread frame fence. Peak sampled pending batches reached
2,793 for two expanded views. Executor wait-duration counters stayed
zero. Pending batches include queued and in-progress work and cannot
measure frames ahead. Use the separate frame-sync tests for that bound.

#### Stage 7 matched instance matrix

2026-12-25, `f26f55ca7`. Reused the [Release fixture](#stage-7-release-recording-and-uniform-admission)
with threaded Vulkan, eight workers and statistics for both views. One
process per cell, 30 warmups, 120 measured submissions and a separate
readback frame. All times are median / nearest-rank p95 in µs. These
are shared-host diagnostics. No presentation or frame pacing.

**Inputs.** Repeat the fixture's 8 × 8 grid to 1,024 stable IDs. For
zero-based instance index i set Z to 0.2 + 3.5 × (floor(i / 8) mod 3).
Use two 192 × 192 views and three cascades each. Change only the named
inputs from the opaque WPO baseline.

- Mixed mirrors X at odd indices. Move the triangle
  tip to X = −0.6 so a reversed transform changes coverage. The no-visibility
  control disables GPU culling. It still produces two indirect draws per eye
  because explicit runs force instance processing. Expanded also disables
  dynamic instancing and produces 1,024 direct GBuffer draws per eye.
- Masked clears custom slot 31 every fourth ID starting at ID 1.
  Inactive uses the same subset with scale (1e−40, 1e20, 1e20), invertible
  on CPU with an inverse outside float range. This exercises GPUScene
  rejection without removing IDs.
- LOD scales XY translations by 0.6, sets thresholds to 1 and 0 and
  narrows the second triangle. Force LOD0 on the first view and use
  automatic selection on the second. Seven accepted sources used LOD0
  and one used LOD1 per frame. Flat sets all Z to 0.2, leaving two of
  six cascade draw loops empty.
- Patch sends 16 contiguous custom-data updates before every frame.
  Change WPO and alternate blue intensity between 1 and 0.3. Replace
  republishes all 1,024 transforms with X offsets alternating between
  +0.08 and +0.04 on the first 16. Both use the scene update API from
  the game thread. Submission excludes constructing and applying the
  update command before the family call.

**Production runtime.** Removed runtime probes. Auto uses width 8 and
grain 64. Serial disables parallel GBuffer and shadow recording.
Immediate changes only shadows. Each submission column measures the
render-thread family call. InitViews is nested in auto submission.

| Workload | Auto InitViews | Auto submit | Serial submit | Immediate submit |
| --- | ---: | ---: | ---: | ---: |
| Opaque | 72 / 127 | 366 / 541 | 390 / 606 | 335 / 402 |
| Mixed | 94 / 148 | 453 / 643 | 490 / 817 | 436 / 644 |
| Masked | 8,189 / 10,585 | 10,935 / 13,877 | 10,031 / 12,972 | 9,270 / 12,205 |
| Inactive | 6,410 / 8,092 | 8,157 / 10,151 | 8,094 / 10,652 | 8,910 / 10,956 |
| LOD | 72 / 120 | 374 / 543 | 342 / 426 | 338 / 415 |
| Patch | 79 / 118 | 407 / 560 | 393 / 552 | 359 / 578 |
| Replace | 386 / 582 | 762 / 1,112 | 682 / 885 | 651 / 785 |
| Flat | 67 / 133 | 363 / 658 | 346 / 616 | 311 / 372 |
| Mixed, no visibility | 85 / 125 | 421 / 618 | 396 / 478 | 381 / 520 |
| Mixed, expanded | 8,096 / 10,012 | 22,541 / 26,111 | 20,186 / 22,307 | 18,594 / 23,842 |

A second expanded auto run took 24,352 / 28,481 µs. Serial shadows with
auto GBuffer took 18,890 / 22,728 µs. Median pending batches were 54
in both auto runs, 27 with serial shadows and 702 with immediate
shadows. Submission excludes executor drain. Do not rank throughput
from these samples.

**Recording probes.** Counts cover the family. Capacity sums the visible
command and instance input vectors at setup entry. Ranges count calls to
`CreateUniformBufferRange` in `ApplyGraphicsStaticSlots` for 16-byte
draw offsets. The interval sums those calls across threads, including
stalls. Neither metric counts native allocations. Peak is the frame's
maximum simultaneous shadow draw loops. Shadow wait sums the six
`WaitForPassRecording` calls before telemetry publication.

| Auto | Inputs → final commands | Capacity B | Ranges | Range µs | Shadow peak | Shadow wait µs |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Opaque | 8 → 8 | 960 | 8 | 5.7 / 8.9 | 2 / 3 | 0.8 / 1.1 |
| Mixed | 16 → 16 | 1,920 | 16 | 10.7 / 19.2 | 2 / 3 | 0.9 / 2.6 |
| Masked | 8,192 → 8 | 983,040 | 8 | 10.4 / 14.2 | 3 / 3 | 0.9 / 1.9 |
| Inactive | 6,144 → 8 | 737,280 | 8 | 9.1 / 11.9 | 3 / 3 | 1.0 / 1.4 |
| LOD | 8 → 8 | 960 | 8 | 5.3 / 8.9 | 2 / 3 | 0.8 / 1.7 |
| Patch | 8 → 8 | 960 | 8 | 6.9 / 12.1 | 2 / 3 | 0.9 / 3.0 |
| Replace | 8 → 8 | 960 | 8 | 6.3 / 8.7 | 3 / 3 | 0.8 / 1.4 |
| Flat | 6 → 6 | 720 | 6 | 4.2 / 6.5 | 2 / 3 | 0.8 / 2.2 |
| Mixed, no visibility | 16 → 16 | 1,920 | 16 | 19.2 / 35.8 | 2 / 3 | 1.1 / 2.1 |
| Mixed, expanded | 8,192 → 8,192 | 983,040 | 8,192 | 15,936 / 30,117 | 6 / 6 | 5,400 / 9,385 |

Only expanded created GBuffer children. Its 16 lists each recorded 128
draws. Setup was ready each time. Median / p95 peak concurrency was
6 / 8. Summed loop duration divided by first-start to last-end time
was 3.00 / 6.78 for GBuffer and 5.36 / 5.67 for shadows. No sampled
GBuffer loop overlapped a shadow loop. These are elapsed spans including
preemption. GBuffer publication took 32.9 / 62.9 µs, versus at most
0.2 µs p95 in the grouped runs. Reading the scoped draw counters took
at most 0.2 µs p95 across auto cells.

Keeping GBuffer auto and recording shadows immediately brought expanded
shadow wait to 0.2 / 0.8 µs and summed range time to 4,903 / 7,837 µs.
Median pending executor payload at return rose from 3.34 to 84.03 MB.
Serializing both paths gave 0.2 / 0.7 µs and 3,797 / 5,648 µs respectively.
Moving work before the publication point changes the backlog. A shorter
wait alone cannot justify changing the default.

**Resource checks.** GPUScene and its CPU mirror each held 426,384
bytes with zero warm rebuilds. Patch uploaded 2,048 bytes in one range
with 16 CPU update visits. Replace uploaded 5,008 bytes in two ranges
with one visit. Other rows had zero scene uploads. Only Masked recorded
separate direct ID uploads, six writes totaling 24,576 bytes per frame.
These are graph writes, independent of backing reuse.

A separate auto graph capture recorded 3,000 whole-pool reuse hits in
Masked and 2,880 per other cell over 120 frames. Every cell had zero
additional misses and evictions. Peak active bytes ranged from 2,187,264
to 2,199,792 and retained bytes from 3,541,336 to 3,616,032. RDG created
17 uniform buffers per frame, 15 for Flat. These are allocator counters,
independent of driver residency and the per-draw ranges above.

**Output and limits.** Compare SHA-256 of family RGBA and both complete
depth atlases after the last cascade of each view. In 54 primary runs
and 13 follow-ups, both atlases matched within every input layout.
All mixed variants matched each other. Masked and Inactive removed
the same visible subset and also matched each other.

Replace had two color results. Of nine visibility-enabled coplanar
runs, two immediate and one serial differed from the other six in
207 of 73,728 pixels, maximum channel delta 45. Keep this discrepancy
in the record. With visibility disabled all three policies matched the
majority output. Moving only the first 16 rows 0.05 closer in Z while
keeping visibility enabled gave identical output across two runs per
policy. The first separated auto, serial and immediate submissions
took 681 / 799, 689 / 866 and 640 / 778 µs. Upload counts stayed fixed.

This is consistent with equal-depth competition among shifted and
unshifted copies. `InstanceCulling.slang:64–68` assigns visible slots
by atomic arrival. With visibility disabled it writes by candidate
index. Stable source IDs alone cannot guarantee equal-depth ordering.
UE 5.8.2 `InstanceCullingContext.cpp:1530–1533,1627–1629` explicitly
handles order preservation. Use separated layers as the parity control.
Do not infer a shadow recording defect or enable global sorting from
the coplanar sample.

**Decision.** Keep scheduling from published work when ready and the
pending-setup bound otherwise. Compare UE 5.8.2 `MeshDrawCommands.cpp:1704–1719`
and `InstanceCullingContext.cpp:393,1638` for dispatch and run expansion.
Masked and Inactive spend most of submission in InitViews even though
their published work fits one command per pass. Investigate generating
eligible runs before per-instance mesh collection. Keep ownership in
the proxy and scene, with one eligibility test shared by both passes.
Require stable ID holes, winding, LOD, material fallback, WPO, mask
coverage and direct expansion to survive the change. UE
`ShadowDepthRendering.cpp:475` retains material shaders for masking
and WPO. Do not substitute opaque depth. The trace does not establish that
changing logical graph declaration would expose independent work.

Local evidence in `Build/Stage7Matrix/Stage7Matrix.zip` includes the
temporary harness and probe patches, policy runner, CSV records and
output hashes. Restored all sources and reran the original Release
Vulkan case with Tracy off (`20261225-003651-296432-24524-ctest.log`).
Restored the Tracy configuration to AUTO.

#### Stage 7 masked and sparse instance runs

2026-12-25. Follow-up to the [matched instance matrix](#stage-7-matched-instance-matrix)
at `3c0ca6c8a` (runtime `f26f55ca7`). The earlier individual-source
observations describe the pre-change implementation.

**UE comparison.** UE 5.8.2 `InstancedStaticMesh.cpp:1564,1631–1662,1705–1721`
uses common setup for the material and shadow mesh elements. Regular
ISM can provide a count or fetch it from the scene. Masked materials
do not require per-instance elements. `GPUScene.cpp:1323` uploads instance
visibility. `InstanceCullingContext.cpp:393,1636–1644` handles explicit
runs separately from fetching a count. Durin needs the exact valid
subset even on CPU fallback because a failed transform pack leaves a
zero record. This revision represented a dense winding with one contiguous
run. The [scene-count follow-up](#stage-7-dense-scene-instance-counts)
removes that allocation. Runs store first and count,
where UE's explicit pairs use inclusive endpoints.

**Ownership.** The packing pass constructs both winding groups in
stable-ID order. The scene info publishes one immutable owner. Each
batch aliases its group's storage. Each projection applies the same
[ISM eligibility rules](../Runtime/Rendering/Scene/GPUScene.md#instance-culling-contexts)
to the selected LOD and current material before constructing batches.
No per-view activity scan or cross-frame material cache is needed.
The pipeline still compiles masked depth. Empty fragment parameter
tables are valid when the shader reads the mask from instance data.
The first replay still recorded six direct ID uploads for this case.
Accepting that layout in shadow setup removed them.

**Release replay.** Same Win64 Vulkan fixture, eight workers, Tracy off,
30 warmups and 120 measured families per cell, separate final readback.
The table gives median / p95 µs for the production runtime with only
the test harness changed. The host was shared. Compare work and output
across revisions. These intervals omit presentation, frame pacing and
executor drain.

| Workload | InitViews | Family submission | Receiver + shadow builds | Shadow triangles |
| --- | ---: | ---: | ---: | ---: |
| Opaque | 68.8 / 92.8 | 349 / 511 | 2 + 6 | 6,144 |
| Masked | 67.6 / 96.7 | 351 / 502 | 2 + 6 | 6,144 |
| Masked repeat | 142 / 255 | 717 / 1,682 | 2 + 6 | 6,144 |
| Masked serial | 70.2 / 88.7 | 368 / 511 | 2 + 6 | 6,144 |
| Masked expanded direct | 8,416 / 13,368 | 19,526 / 26,644 | 2,048 + 6,144 | 6,144 |
| Inactive | 67.8 / 82.6 | 343 / 444 | 2 + 6 | 4,608 |
| Inactive repeat | 150 / 183 | 791 / 1,032 | 2 + 6 | 4,608 |
| Inactive serial | 72.7 / 102.9 | 377 / 477 | 2 + 6 | 4,608 |
| Inactive expanded direct | 6,961 / 9,968 | 11,409 / 14,735 | 1,536 + 4,608 | 4,608 |

The original auto InitViews medians were 8,189 and 6,410 µs for Masked
and Inactive. Setup now receives one command per receiver and populated
cascade. Each grouped GBuffer fits the existing single-list threshold.
Keep the independent cascade tasks. No recorder width change is needed.
Both repeats slowed down while counts and output stayed fixed.

**Allocation and correctness.** Six unculled shadow commands per grouped
family, zero separate ID uploads and zero warm scene buffer rebuilds.
Separate pool captures reported 2,880 hits per case with no new misses
or evictions. Masked peak active bytes increased from 2,187,264 to
2,199,672 while its direct ID writes fell from 24,576 bytes to zero.
Inactive peak active bytes increased from 2,193,408 to 2,193,528.
The pool measures graph backing, not CPU mesh storage.

All 16 final runs matched the corresponding prior RGBA and both atlas
hashes. Include mixed winding, two LODs, payload patches, separated
replacement, empty cascades and the two pool captures in that count.
The [coplanar limitation](#stage-7-matched-instance-matrix) still applies.
Local `Build/Stage7Runs/Stage7Runs.zip` contains the temporary harness
patch, runner, per-frame CSVs and SHA-256 values. No runtime probes
or new recording policies were added.

**Validation.** After restoring the fixture, Win64 Release Editor
passed RendererSceneContractTests, RendererSceneVulkanTests,
MaterialRenderingVulkanTests, StaticMeshRenderPreparationVulkanTests,
ShadowGatherTests and SkyBoxVulkanIntegrationTests
(`20261225-005400-638324-55952-ctest.log`). The combined sparse masked
test checks 48 active rows across both windings against expanded color,
GBuffer and depth. Contract coverage checks stable offsets, replacement
and the lifetime of the previous publication. The Editor all build
covered Engine and Sandbox (`20261225-005411-638207-52784-cmake.log`).

#### Stage 7 dense scene instance counts

2026-12-25. Follow-up to [masked and sparse runs](#stage-7-masked-and-sparse-instance-runs)
at `db758f130`. UE 5.8.2 `InstancedStaticMesh.cpp:210–214,1631–1662`
defaults to fetching the scene count. In `InstanceCullingContext.cpp:1636–1647`
explicit runs describe a subset. The ordinary ISM path reads the count
from primitive scene info. Durin now marks the batch and resolves the
count with the base offset in `FGPUSceneView::GetPersistentInstance`.
This is the submission revision check before asynchronous setup. The
worker gets a value snapshot, with no scene-info pointer or cached
command count to invalidate. See [GPUScene](../Runtime/Rendering/Scene/GPUScene.md#instance-culling-contexts).

**Storage.** The packing loop tracks one winding until a hole or
winding change requires an explicit subset. It then emits the prefix
once and continues without a second traversal. An ordinary dense refresh
no longer creates a shared group owner and a one-element vector. This
saves allocations on creation and transform replacement. Unchanged frames
and payload-only patches already reused the old publication. Sparse
batches keep shared ownership. The direct ID path expands successive IDs
for a dense selection and repeats a single ID for an authored repeated
draw. The GPU dispatch still encodes a contiguous range in its input.

**Release replay.** Same [matrix](#stage-7-matched-instance-matrix)
on Win64 Vulkan with Tracy off. One ISM, 1,024 stable IDs, two views,
three cascades, eight workers. Each run omits 30 warmups and a final
readback. Times in µs are median / nearest-rank p95 of 120 samples.
Run storage sums CPU vector capacity in bytes. The owner count excludes
the inline shared pointer. The test harness observed each publication
outside the timed submission interval.

| Auto | Owners | Runs | Run storage | InitViews | Family submission |
| --- | ---: | ---: | ---: | ---: | ---: |
| Opaque | 0 | 0 | 0 | 67.1 / 89.4 | 345 / 427 |
| Masked | 0 | 0 | 0 | 70.7 / 105 | 371 / 594 |
| Payload patch | 0 | 0 | 0 | 73.8 / 123 | 378 / 531 |
| Separated replacement | 0 | 0 | 0 | 372 / 452 | 683 / 835 |
| Every fourth row inactive | 1 | 256 | 2,528 | 69.7 / 111 | 359 / 549 |
| Alternating winding | 1 | 1,024 | 11,376 | 86.5 / 108 | 420 / 534 |

A group object measured 64 bytes before vector storage and allocator
overhead. The resolved instance data occupied 24 bytes including the
new count. Every dense frame, including both replacement runs, had zero
group owners. Grouped opaque and masked families retained two receiver
and six shadow builds with no direct ID uploads. Separate pool captures
each recorded 2,880 reuse hits, zero new misses or evictions and
2,199,672 peak active bytes. These shared-host samples establish storage
and output behavior. They do not establish a frame-time improvement.

All 16 RGBA and paired atlas comparisons matched the previous matrix,
including serial, expanded direct, LOD and empty-cascade controls.
Local `Build/Stage7Dense/Stage7Dense.zip` contains the temporary test patch,
runner, analysis, CSVs and hashes. The separated depth control avoids
the previously documented coplanar ambiguity.

**Validation.** The six Release Editor targets from the previous step
passed after restoring the fixture (`20261225-010722-905456-46692-ctest.log`).
Coverage includes nonzero offsets, a reused batch across count changes,
both winding signs, late sparse promotion, dynamic allocation rollback,
direct ID order and Vulkan output at 1, 3 and 65 instances. The Win64
Release Editor all build passed for Engine and Sandbox
(`20261225-010759-737485-53820-cmake.log`). Restored Tracy to AUTO.

#### Stage 7 sparse winding storage

2026-12-25. Compared with `c63a545a6`. UE 5.8.2
`LumenSceneCardCapture.cpp:785,904–931` reserves an array and binds
subranges to commands. `InstanceCullingContext.cpp:393–405` consumes a
pointer and run count. Durin uses the same stable slice model with
its existing eight-byte first/count records. The two winding groups
are a Durin choice. See [GPUScene](../Runtime/Rendering/Scene/GPUScene.md#instance-culling-contexts).

Counting run starts during packing trades a second sparse scan for
exact allocation. This avoids a staging buffer and leaves dense meshes
on the scene-count path. Reserving half the rows per winding would
still allocate 8,192 bytes in the inactive case. The group object
shrinks from 64 to 56 bytes. Its shared ownership allocation remains
separate from the array. Batch and resolved draw data stay at 512 and
24 bytes. Unchanged frames and payload patches already reuse the owner.

| 1,024 rows | Runs | Array bytes before → after | Array allocations per replacement |
| --- | ---: | ---: | ---: |
| Alternating winding | 1,024 | 11,376 → 8,192 | 34 → 1 |
| Every fourth row inactive | 256 | 2,528 → 2,048 | 15 → 1 |
| Dense opaque | 0 | 0 → 0 | 0 → 0 |

Bytes use measured vector capacities or array lengths, excluding
allocator overhead. Allocation counts are derived from MSVC growth
on append, checked against final capacities of 711 per sign and 316
for the single active sign. Exact reservation of two separate vectors
would save the same payload bytes but require two allocations for
mixed winding. A single short run has no capacity saving.

**Refresh CPU.** Win64 Release Editor Vulkan, Tracy off, threaded RHI,
auto recording. Each frame replaces the entire ISM with identical
rows in the [two-view matrix](#stage-7-matched-instance-matrix).
Each cell gives median / p95 µs for 120 frames after 30 warmups.
The timer covers GPUScene refresh from source lookup through publication,
excluding file output. The final readback frame is omitted.

| Case | Before 1 | Before 2 | Packed 1 | Packed 2 |
| --- | ---: | ---: | ---: | ---: |
| Alternating | 317.2 / 481.3 | 311.0 / 399.9 | 309.4 / 393.7 | 310.0 / 460.7 |
| Inactive | 284.9 / 428.4 | 276.4 / 306.5 | 275.4 / 297.2 | 271.1 / 294.4 |
| Dense | 301.4 / 376.1 | 295.9 / 368.4 | 293.9 / 311.7 | 290.4 / 331.1 |

The dense control also shifted and the alternating tail varied.
These shared-host samples support the storage decision only. All 12
color and paired atlas hashes matched the CPU references. Receiver
and shadow builds stayed at 4 and 12 for alternating winding and
2 and 6 otherwise. Local `Build/Stage7Sparse/Stage7Sparse.zip` holds
the temporary patches, runner, CSVs, timings, hashes and analysis.

**Validation.** Restored both instrumented files and widened the array
size calculation before final validation. All six Release Editor targets
from the previous step passed (`20261225-012702-963593-46440-ctest.log`).
Tests cover adjacent slices, all rows inactive, replacement lifetime,
foreign runs and 4,096 alternating rows in reverse authored order.
The Win64 Release Editor all build passed for Engine and Sandbox
(`20261225-012713-383787-58276-cmake.log`). Restored Tracy to AUTO.

#### Stage 7 sparse layout reuse

2026-12-25. Baseline `db9679d8d`. UE 5.8.2
`InstancedStaticMesh/ISMInstanceDataSceneProxy.cpp:96–109,149–171`
applies separate attribute and transform deltas. Durin already
patches custom data independently. For full replacements and transform
refreshes, Durin now compares relative rows during packing and keeps
the old winding groups when every row matches. This is a Durin
optimization for the [GPUScene](../Runtime/Rendering/Scene/GPUScene.md#instance-culling-contexts)
publication. It adds no persistent keys or scratch arrays.

**Moving instances.** Same Win64 Release Vulkan settings as the
[storage comparison](#stage-7-sparse-winding-storage). Replace 1,024
rows each frame and translate by 0.04 on odd frames. The flip control
also reverses every winding on odd frames. Count group constructions
inside GPUScene refresh. Each timing is median / p95 µs over 120 frames
after 30 warmups. Each repeat is a separate process.

| Layout | Builds per 120 frames before → after | Before 1 | After 1 | Before 2 | After 2 |
| --- | ---: | ---: | ---: | ---: | ---: |
| Alternating | 120 → 0 | 310.8 / 378.4 | 316.1 / 478.6 | 313.2 / 453.6 | 313.9 / 409.3 |
| Every fourth inactive | 120 → 0 | 279.2 / 314.3 | 277.3 / 305.7 | 276.4 / 304.7 | 273.1 / 320.1 |
| Dense | 0 → 0 | 293.9 / 334.8 | 299.8 / 347.3 | 304.2 / 439.3 | 297.4 / 347.3 |
| Alternating with flips | 120 → 120 | 300.7 / 347.7 | 304.7 / 341.5 | — | — |

Each stable sparse run avoids 120 owner and 120 array allocations,
plus 122,880 visits in the fill pass. That saves 960 KiB of cumulative
array requests for alternating signs and 240 KiB for inactive rows.
Retained capacity is unchanged. Checking the prior row still costs
work during packing. Alternating medians rose slightly and inactive
medians fell slightly. The shared host shows no consistent CPU gain.
All 14 final color and paired depth readbacks matched the CPU matrix.
The readback frame has the original transforms. Unit tests separately
check changed layouts and snapshots. Local `Build/Stage7Reuse/Stage7Reuse.zip`
contains both temporary patches, runner, CSVs, timings, hashes and analysis.

**Validation.** After removing instrumentation all six Release Editor
targets passed (`20261225-013528-397837-1112-ctest.log`). Coverage includes
stable ID replacement, nonzero offsets, empty group reuse and moving
holes and mirrors with unchanged totals. The Win64 Release Editor all
build passed for Engine and Sandbox (`20261225-013539-411887-52348-cmake.log`).
Restored Tracy to AUTO.

#### Stage 7 instance transform deltas

2026-12-25. UE 5.8.2 `ISMInstanceDataSceneProxy.cpp:149–171,206–212`
applies transform deltas through an index remap. Durin uses a
[component change set](../Runtime/Rendering/Materials/MaterialCustomData.md#stable-staticmesh-instances)
with separate transform and custom-data lists. The proxy maps stable
IDs to relative rows. [GPUScene](../Runtime/Rendering/Scene/GPUScene.md#instance-transform-deltas)
keeps its sorted index and packs only the affected instances. A parent
transform change or structural replacement still refreshes all rows.

**Release comparison.** Same Win64 Vulkan conditions as the
[layout replay](#stage-7-sparse-layout-reuse). In the same binary,
compare full scene packets and deltas for 1,024 instances. Move authored
rows starting at index 1 by 0.04 on odd frames. The flip case also
reverses those windings. Report median / p95 µs over 120 frames after
30 warmups. Refresh covers GPUScene CPU packing and selection. It
excludes packet construction, proxy updates and file writes. The
outer InitViews timing includes the temporary timing log write.

| Scene | Packs per frame | Full refresh | Delta refresh | Full InitViews | Delta InitViews |
| --- | ---: | ---: | ---: | ---: | ---: |
| Mixed, one edit | 1,024 → 1 | 312.6 / 459.6 | 2.2 / 3.0 | 573.1 / 1044.1 | 243.9 / 387.3 |
| Mixed, 16 edits | 1,024 → 16 | 307.6 / 327.9 | 6.6 / 8.1 | 545.3 / 684.6 | 221.9 / 378.1 |
| Mixed, repeat | 1,024 → 16 | 319.0 / 465.5 | 6.9 / 9.9 | 678.0 / 1177.3 | 250.6 / 411.3 |
| Inactive, 16 edits | 1,024 → 16 | 279.6 / 347.6 | 6.3 / 6.9 | 523.2 / 797.7 | 218.3 / 307.6 |
| Opaque, 16 edits | 1,024 → 16 | 313.5 / 463.0 | 6.3 / 6.7 | 588.1 / 1008.4 | 209.4 / 267.9 |
| Mixed, 16 flips | 1,024 → 16 | 316.5 / 452.7 | 17.6 / 32.1 | 561.1 / 833.9 | 249.2 / 482.4 |

The extra flip work includes reclassifying the layout and filling runs.
Every paired frame matched upload bytes, run counts, receiver and shadow
builds, draw counts and shadow triangles. Full refresh already deduplicated
unchanged writes. The one-row pair uploaded 288 bytes each. All 12 final
color and paired atlas hashes matched the original CPU matrix at the
restored pose. These are shared-host diagnostics. Local
`Build/Stage7Transform/Stage7Transform.zip` contains the temporary patch,
runner, timings, CSVs, hashes and analysis.

**Validation.** Twelve of thirteen Release Editor targets passed on
the first run (`20261225-014638-655451-40612-ctest.log`). The new
contract test left its mesh proxy attached past the lifetime of local
render data. Removing it with a pending transform also tests stale
queue handling. RendererSceneContractTests passed on rerun
(`20261225-014739-292244-28692-ctest.log`). Coverage includes component
coalescing, atomic snapshot validation, block shrinkage, invalid IDs,
inactive rows, replacement precedence and Vulkan readback after retry.
The Win64 Release Editor all build passed for Engine and Sandbox
(`20261225-014740-939259-47712-cmake.log`). Restored Tracy to AUTO.

#### Stage 7 instance run blocks

2026-12-25. Baseline `a5c28df54`. UE 5.8.2
`InstanceAttributeTracker.h:89–91,198–205` packs change flags into
words and `ISMInstanceDataSceneProxy.cpp:671–672` iterates transform
deltas. Durin uses its own two-mask encoding for persistent winding
and activity. [GPUScene](../Runtime/Rendering/Scene/GPUScene.md#instance-culling-contexts)
owns the mutable blocks. The immutable contiguous run format, batch
aliases and shader ABI are unchanged.

**Cost.** Each entry gains one owning pointer. Sparse classification
adds 16 bytes per 64 relative IDs, or 256 bytes at 1,024 rows and
1 KiB at the 4,096 limit, excluding allocator overhead. Dense meshes
need no mask allocation. Alternating between dense and sparse pays
for allocating and releasing the blocks. A stable delta updates only
the edited rows. A changed layout counts starts across all mask words
and emits a fresh array in O(blocks + runs). Alternating signs can
still require one output record per instance.

**Win64 Release Vulkan.** Same [delta replay](#stage-7-instance-transform-deltas)
with Tracy off. Each process uses 1,024 rows, 30 warmups and 120 timed
frames. Edits start at authored index 1. Odd frames flip winding or
make transforms fail float packing. Even frames restore them. Values
are median / p95 GPUScene CPU refresh µs, excluding logging.

| Case | Before | Blocks |
| --- | ---: | ---: |
| Alternating, one flip | 16.9 / 34.9 | 6.8 / 7.4 |
| Alternating, 16 flips | 19.5 / 35.6 | 11.6 / 14.2 |
| Alternating, 16 flips repeat | 19.6 / 37.2 | 20.9 / 28.4 |
| Every fourth inactive, 16 flips | 22.1 / 45.7 | 7.9 / 8.5 |
| Dense, 16 flips | 14.9 / 22.9 | 7.0 / 7.6 |
| Dense, one hole | 12.1 / 22.3 | 2.5 / 3.7 |
| Alternating, 16 holes | 19.2 / 41.6 | 14.0 / 18.9 |
| Alternating, 16 translations | 6.9 / 10.4 | 13.4 / 17.3 |
| Alternating, full replacement | 315.2 / 455.8 | 325.6 / 472.3 |

The repeat of 16 flips and the translation control slowed together.
An additional pass measured 7.0 / 8.6 for translations, 13.4 / 21.3
for flips and 11.3 / 15.0 for holes on alternating rows. Full refresh
still processes every row. The timings do not show a reliable gain for
full replacement or unchanged layouts.

All 21 final color and paired atlas readbacks matched the CPU references
at the restored pose. Each frame matched the baseline for run counts,
upload bytes, build counts, draws and shadow triangles. The flip and
hole cases packed only the edited rows in both versions. These timings
come from a shared host and cover CPU refresh only. The local
`Build/Stage7Blocks/Stage7Blocks.zip` includes the old and final temporary
patches, runner, frame samples, timings, analysis and hashes.

**Validation.** Eight Win64 Release Editor targets passed after removing
the probes (`20261225-020140-149438-55052-ctest.log`). The new test uses
193 rows in reverse authored order at a nonzero base. It checks full
words, a one-row tail, cross-word splits and joins, dense recovery and
retained snapshots. A separate arithmetic check reconstructed 5,000
generated masks up to 4,096 bits. Restored Tracy to AUTO.

#### Stage 7 immutable instance run pages

2026-12-25. Baseline `7910b43e9`. UE 5.8.2
`InstanceCullingContext.cpp:393–405,1638` consumes contiguous run pairs
by pointer and count. Durin keeps contiguous slices and uses a private
[page directory](../Runtime/Rendering/Scene/GPUScene.md#instance-culling-contexts)
to share them. This is a Durin storage choice. A page owns each run
starting in its range, including its full length across later pages.
Readers see the same ordered runs without constructing a temporary array.

**Tradeoff.** Up to 256 runs stay flat. Above this threshold, two mask
words per winding cover 128 relative rows per page. This bounds a local
rewrite to 1 KiB of run data per rebuilt page. The 1,024-row alternating
case uses eight pages. Its initial publication allocates eight payloads
and one snapshot. On Win64 the two winding views take 48 bytes and
the eight page entries take 192 bytes, compared with the old 56-byte
owner. These sizes exclude shared pointer control blocks and allocator
overhead. Steady-state run payload stays at eight bytes per record.

An initial prototype allocated a separate directory and rebuilt eight
pages when all were touched. The final version coallocates the directory
and views with room for 1, 8, 16 or 32 entries. A localized flip now
builds one payload and one snapshot. Edits touching every page return
to a single payload. A later localized edit must then establish the
directory again. A layout change still counts starts over all mask words.

**Win64 Release Vulkan.** Same [block replay](#stage-7-instance-run-blocks)
with Tracy off. Each process replaces or updates 1,024 rows for 30
warmups, 120 measured frames and a verification frame. Timings are
median / p95 µs in GPUScene CPU refresh, excluding the log write.
Written counts are records generated per measured frame. Spread flips
are 64 authored rows apart.

| 1,024 rows | Records before → after | Baseline µs | Paged policy µs |
| --- | ---: | ---: | ---: |
| Alternating, one flip | 1,022–1,024 → 126–128 | 6.9 / 7.7 | 7.9 / 11.7 |
| Alternating, 16 flips | 1,022–1,024 → 126–128 | 11.5 / 15.9 | 15.4 / 20.1 |
| Same, second process | 1,022–1,024 → 126–128 | 19.9 / 31.2 | 8.5 / 9.5 |
| Same, third process | 1,022–1,024 → 126–128 | 13.7 / 20.8 | 8.6 / 12.7 |
| Alternating, 16 holes | 1,008–1,024 → 112–128 | 19.4 / 25.9 | 8.0 / 13.0 |
| Alternating, 16 spread flips | 992–1,024 → 992–1,024 | 22.9 / 32.0 | 12.1 / 16.8 |
| Alternating, one flip, direct | 1,022–1,024 → 126–128 | 7.2 / 9.5 | 3.5 / 4.4 |
| Alternating, 16 translations | 0 → 0 | 13.8 / 16.7 | 7.0 / 8.6 |

All 24 final color and paired atlas readbacks matched the CPU matrix
at the restored pose. Every paired frame agreed on run counts, upload
bytes, builds, shadow triangles and draw counts. The translation
control and repeated flip timings varied substantially. These shared
host runs establish the reduction in output work. They do not isolate
the timing effect of page reuse.

**Paired publication.** In a separate process per scene, alternate
flat and paged construction 16 times each per frame on the same masks.
Compare exact ordered runs for each sign once per frame. Time construction
after counting starts, excluding destruction, then time an arithmetic
traversal of both winding views. These hot-cache tests measure the
representation in isolation. Times are medians in µs over 120 frames.

| Alternating layout | Flat build | Paged build | Flat read | Paged read |
| --- | ---: | ---: | ---: | ---: |
| One flip | 4.197 | 0.650 | 0.344 | 0.475 |
| 16 local flips | 4.331 | 0.669 | 0.350 | 0.481 |
| 16 holes | 4.228 | 0.625 | 0.344 | 0.481 |
| 16 spread flips, forced paging | 4.119 | 4.322 | 0.338 | 0.487 |

The paged representation saves 896 record writes or 7 KiB of requested
run payload per localized edit in this matrix. Its extra traversal cost
can accumulate across views and passes. The spread control supports
the flat fallback. The timing comparison uses the new code in both
modes and does not measure whole-frame throughput. The two local
archives `Build/Stage7Pages/Stage7Pages.zip` and
`Build/Stage7Pages/Paired.zip` contain the temporary patches, runner,
samples and analysis.

**Validation.** Eight Win64 Release Editor targets passed after
removing instrumentation (`20261225-021919-820322-4656-ctest.log`).
Tests verify page identity, snapshot retirement, extended runs across
multiple pages, holes, return to a single array and maximum fragmentation.
An independent randomized check compared 13,992 reuse decisions against
scalar reconstruction. Engine and Sandbox passed the Release Editor
all build (`20261225-021933-580622-44160-cmake.log`). Restored Tracy to AUTO.

#### Stage 7 instance culling inputs

2026-12-25. Baseline `d589a9dfa`. In UE 5.8.2 ordinary ISM requests
the scene count (`InstancedStaticMesh.cpp:1659,1691`). Explicit subsets
supply a pointer to consecutive inclusive pairs and a count
(`HierarchicalInstancedStaticMesh.cpp:1344–1345,1437–1441`).
`InstanceCullingContext.cpp:393–405,1638` accumulates offsets within
the draw. `InstanceCullingMergedContext.cpp:30–58` waits for setup and
sizes the merged arrays. Durin follows this division of work. Each
[immutable page](../Runtime/Rendering/Scene/GPUScene.md#instance-culling-contexts)
supplies a contiguous slice to the same per-draw encoder. Page boundaries
do not reset the candidate offset or split a contiguous physical range.

**Decision.** A discarded family-level cache keyed on ordered selections,
scene bases and argument boundaries reduced the alternating case from
8,192 to 1,024 CPU records and from 64 to 16 KiB of merged run uploads.
It introduced lookup synchronization, a wait for first encoding and
special handling for budget rejection, direct tails and batch splits.
Median/p95 family submission went from 399.1/508.8 to 498.2/787.9 µs
on a shared host. These samples do not isolate synchronization costs.
Keep independent per-context encoding and reuse only published facts.
The two winding views now occupy 64 bytes together on Win64, up from
48. No extra allocation is needed for their first rows and run counts.

**Replay.** Win64 Release Editor Vulkan, Tracy off, threaded RHI,
1,024 rows, two views with three cascades each. Ignore 30 warmup frames,
measure 120 and compare final color plus both views' shadow readbacks.
Temporary counters report the sum of context run vector capacities
in records and actual merged run upload bytes. The page counter covers
encoding only. It excludes the grouping and admission checks, which
now compare the resolved allocation extent against the available range
before considering a page walk.

| Scene | Encoding page visits | Capacity before → after | Run upload bytes | Submit median/p95 µs before → after |
|---|---:|---:|---:|---:|
| Alternating | 128 | 8,528 → 8,192 | 65,536 | 399.1/508.8 → 424.1/647.1 |
| 16 winding flips | 128 | 8,528 → 8,176 or 8,192 | 65,408 or 65,536 | 433.9/548.3 → 448.1/566.8 |
| Every fourth row inactive | 8 | 2,528 → 2,048 | 16,384 | 363.7/467.7 → 371.6/462.4 |
| Dense opaque | 0 | 8 → 8 | 64 | 357.9/478.9 → 367.6/455.4 |

The page visits during encoding and uploaded bytes match the baseline
in each case. All twelve final readbacks match by SHA-256. Sparse
contexts in these cases reserve their full input once. The capacity
figures exclude allocator bookkeeping. Every submission median increased,
including the dense control. No frame-time win is established. Repeat
with scheduler traces on the exclusive lane before claiming one.
Local evidence under `Build/Stage7Encoding/` includes `Run.ps1`,
`old.patch`, `final.patch` (discarded cache), `ue.patch` (retained path),
CSV samples, readbacks, `stats.py` and `compare.py`.

**Validation.** After removing probes, eight Win64 Release Editor
targets passed (`20261225-024625-188393-52404-ctest.log`), including
inclusive endpoint validation, page-spanning runs, argument boundaries,
independent receiver and shadow outputs and partial budget fallback.
The Engine and Sandbox all build passed
(`20261225-024638-913190-48544-cmake.log`). Restored Tracy to AUTO.

#### Stage 7 instance culling load balancer

2026-12-25. Base `5636fb416`. UE 5.8.2
`InstanceCullingLoadBalancer.h` packs a batch in one word and an item in
two, splitting ranges at 64 instances. `InstanceCullingLoadBalancer.ush`
uses direct indexing for 64 singletons, a short search for fewer than
four items and a group-shared prefix maximum otherwise. Durin follows
these paths and adds a uniform one-item shortcut. A shared include
defines the CPU and Slang bit widths.

Each [context](../Runtime/Rendering/Scene/GPUScene.md#instance-culling-contexts)
builds its own packed items and local batch headers during parallel setup.
Adjacent physical rows with equal arguments can coalesce within a batch.
The last header is always current, including after budget rollback.
Merge adds a view index to each header and rebases its item offset.
This replaces a second scan of the item stream. The two modes continue
to share a dispatch layout. Durin retains the existing one-dimensional
dispatch limit and splits submissions before overflow. There is no
cross-view cache, lock or new dependency.

**Release replay.** Win64 Editor Vulkan, Tracy off, threaded RHI,
two receivers and six cascades. Each case uses 1,024 source rows,
30 warmup frames and 120 measured frames. Input counts include items
and merged batch headers only. The previous format uses the recorded
run counts and 16 bytes per group. Setup and merge figures sum elapsed
time inside each function per frame, in µs, median/p95. Setup tasks
can overlap. These observations come from a shared host. They cannot establish
frame latency or a timing improvement over the earlier RHI revision.

| Scene | Items / batches | Previous → current input bytes | Setup µs | Merge µs |
|---|---:|---:|---:|---:|
| Alternating | 8,192 / 128 | 67,584 → 66,560 | 63.05/83.7 | 6.9/20.8 |
| 16 flips | 8,176 or 8,192 / 128 | 67,456–67,584 → 66,432–66,560 | 70.05/91.6 | 9.0/21.7 |
| Every fourth inactive | 2,112 / 96 | 17,920 → 17,664 | 18.85/30.2 | 3.7/9.4 |
| Dense opaque | 128 / 128 | 2,112 → 2,048 | 5.2/9.4 | 2.4/3.9 |

All four cases fill every scheduled lane, as the previous grouping did.
This ratio describes input packing only. It does not measure hardware
occupancy. Splitting the dense range into 16 items per context consumes
most of the header savings. Fragmented input construction remains the
largest measured setup cost. The twelve final color and shadow readbacks
match the preceding matrix by SHA-256.

With 1,021 source rows, inline RHI used 8,168/8,192 lanes for alternating
and dense draws and 6,120/6,144 for inactive rows. All nine final
readbacks match threaded direct submission. A separate scalar comparison
checked 1,048,576 lanes in 16,384 layouts with one to 64 items. Local
evidence under `Build/Stage7Balancer/` includes `Run.ps1`, `timed.patch`,
CSV samples, readbacks and `timed.py`. The comparison reads the
previous matrix from `Build/Stage7Encoding/`.

**Validation.** Eight Win64 Release Editor targets passed after
removing instrumentation (`20261225-042524-649188-4528-ctest.log`).
Coverage includes checkpoint recovery, packed offsets, dense and mixed
ranges, argument budgets, graph capture and Vulkan readbacks. Tracy
was restored to AUTO. Metal and exclusive-host qualification remain open.

#### Stage 7 Generic and UnCulled bins

2026-12-26. Base `359ffa741`. UE 5.8.2
`InstanceCullingContext.cpp:315–336,393–405,875–890,1204–1248` routes
eligible singletons to their processing mode, forces explicit runs
through Generic and dispatches populated bins independently.
Durin retains the [mesh pass ownership model](../Runtime/Rendering/Scene/GPUScene.md#instance-culling-contexts).
One setup task fills two graph-owned load balancers. No extra view
join, cache or CPU task is needed. Native ranges retain their indirect
arguments even when visibility tests are disabled. Each UnCulled source
has one item and one output lane.

**Shader binding.** A shared Slang module exposed unwanted bindings to
the single-instance kernel. Separate modules and global shader sets
give each entry its own resource layout. Both use the same packed ABI.
UnCulled reads two buffers and writes the shared visible ID buffer.
Its batch header holds the absolute output base. A pure UnCulled
submission needs no scene read, view table or dummy indirect argument
for compute. Existing graphics bindings remain unchanged.

**Tradeoff.** Singletons no longer coalesce consecutive IDs. For 64
consecutive singletons the item array grows from 8 to 512 bytes.
The single-instance shader avoids group-shared storage and barriers.
A mixed submission dispatches twice and rounds each bin separately.
Both bins share one visible output allocation and a combined budget.
A view contributes once to dispatch telemetry. These checks establish
the resource layout and correctness. They do not establish a speedup.

**Validation.** Win64 Release Editor Vulkan, threaded RHI, eight targets
passed (`20261226-110118-478379-34932-ctest.log`). Contract tests cover
separate partial batches and direct fallback one byte below budget.
The two-view sparse replay checks ten Generic items and one UnCulled
item per view, two headers per view, 88 visible bytes in total and
equal rendered pixels with visibility testing enabled and disabled.

Inline RHI passed the material family case with
`DURIN_GPUSCENE_FAMILY_1024=1` (`20261226-110059-628891-8832-ctest.log`).
Expanding 1,024 rows per view with visibility disabled produced 16 KiB
of singleton items across two views, no Generic inputs or indirect
arguments and identical pixels to the dense path. Local
`Build/Stage7DualBins.csv` records 120 dense-path samples. The additional
bin checks run on the verification frame. Metal and exclusive-host
timing remain open.

#### Stage 7 wrapped dispatch

2026-12-26. Base `94feefba4`. UE 5.8.2 `RenderGraphUtils.h:376–410`
and `ComputeShaderUtils.ush:12–15` use a stride of 128 groups.
`InstanceCullingLoadBalancer.ush` guards the linear batch index before
loading the header. Each group still contains 64 threads.
Durin applies the [same mapping](../Runtime/Rendering/Scene/GPUScene.md#instance-culling-contexts)
independently to Generic and UnCulled. Each populated bin issues one
dispatch per merged context. No extra view join or padded upload is needed.

**Limits.** With X capped at 1,026, two 513-group contexts and a final
one-group context now share a buffer. The last context still splits
when Y only allows eight rows or visible storage is exhausted.
Contract tests also cover the 65,535-group boundary, the first Z layer,
asymmetric limits and 32-bit index exhaustion.

**Validation.** Win64 Release Editor Vulkan passed eight targets
(`20261226-111729-609739-30648-ctest.log`). An inline RHI probe temporarily used stride 2,
limits (2, 2, 65535) and 1,025 instances per view. Both the dense and
singleton paths exercised 34 batches in a 2 × 2 × 9 dispatch. The two
padding groups required no uploaded headers. The probe and the same
input at production stride produced byte-identical RGBA readbacks
(`20261226-111628-395932-35900-ctest.log`,
`20261226-111703-170638-5020-ctest.log`). All overrides were removed.
This verifies indexing on a reduced grid. See the [full-scale replay](#stage-7-large-dispatch-replay) below. The Metal fixture now submits 129 batches across two
rows and still needs native qualification.

#### Stage 7 large dispatch replay

2026-12-26. Base `5ab32e5b4`. Win64 Release Editor, Vulkan 1.4.351,
RTX 3090, inline RHI. The device exposes X = 2,147,483,647. UE's
`GetGroupCountWrapped` keeps this workload linear on that device.
Only the test manager snapshot uses X = 65,535 for the two portable
comparisons. Device capabilities, shaders, 64 lanes and stride 128 stay
unchanged. The native control uses the actual limits.

**Workload.** Seed the production load balancers with overlapping windows
of 65,600 resident GPUScene IDs. The first 64 views process 65,536 rows
each and the last processes 32,771, for 4,227,075 instance visits.
Every view contains one Generic draw and an ordered UnCulled tail.
Generic processes either all but one row or just two rows. Six inward
planes retain every Generic candidate. The dominant bin has 66,049
groups, the other 65. The linear baseline splits after 63 views, at
64,512 groups. Wrapped dispatch uses 128 × 517 groups with 127 padding
groups, plus one flat dispatch for the smaller bin.

**Correctness.** Verification frames extract both outputs and check every
visible ID, per-view indirect count and range size. Only the atomically
compacted prefix can reorder. RDG captures and timed query counts confirm
four dispatches become two. Logical culling buffers drop from 14 to 7.
Generated bytes stay at 17,967,424 for Generic dominance and 51,254,592
for UnCulled dominance, excluding view tables and dispatch constants.
These are logical resources. Physical allocations depend on pool reuse.

**Diagnostic timing.** Each of two runs rotates the order of three modes,
warms each three times, verifies once and records 36 samples per mode
and series. Values are pooled median / nearest-rank p95 in microseconds
(72 samples per cell). CPU covers phase sealing through graph execution.
GPU graph includes uploads. Kernel totals sum per-dispatch GPU timestamps
in a separate series. Timed graphs omit capture and output readback.
Completion waits are outside the intervals. Input construction, scene
upload, mesh collection and rasterization are outside this replay.

| Dominant bin | Interval | X-only split | Wrapped | Native linear |
|---|---|---:|---:|---:|
| Generic | CPU | 449 / 775 | 418 / 745 | 402 / 729 |
| Generic | GPU graph | 471 / 515 | 433 / 487 | 431 / 482 |
| Generic | GPU kernels | 371.6 / 374.9 | 360.1 / 363.6 | 360.2 / 363.3 |
| UnCulled | CPU | 11178 / 14430 | 11202 / 14924 | 11427 / 14939 |
| UnCulled | GPU graph | 2462 / 23897 | 2660 / 30908 | 2207 / 29849 |
| UnCulled | GPU kernels | 90.1 / 117.1 | 79.5 / 104.6 | 79.6 / 101.1 |

Wrapped kernel medians fell 3.1% and 11.8% against the split baseline.
Generic GPU graph median fell 8.1%. UnCulled GPU graph median rose 8.0%
with a 30.9 ms p95. Host and GPU contention prevent performance acceptance.
Repeat on a quiet host and isolate singleton packing and upload time before
drawing conclusions about end-to-end gains. Native linear already uses
two dispatches here.

**Replay.** Set `DURIN_RHI_EXECUTION=inline` and
`DURIN_WRAPPED_DISPATCH_CSV` to a writable file path, then run
`DevTool.bat test MaterialRenderingVulkanTests FInstanceDispatchVulkanTests.WrappedDispatchAcrossViews --preset Win64-Release-DurinEditor --test-jobs 1`.
Modes 0, 1 and 2 select split, wrapped and native. Use profile 0 for
CPU and graph time, profile 1 for kernel sums. Local evidence is in
`Build/Stage7DispatchA.csv` and `Build/Stage7DispatchB.csv`
(`20261226-114409-691842-60796-ctest.log`,
`20261226-114436-912603-31872-ctest.log`).
Eight ordinary Win64 Release targets passed with threaded RHI
(`20261226-114538-002271-50156-ctest.log`).

#### Stage 7 segmented item uploads

2026-12-26. Base `355aefd3d`. UE 5.8.2
`InstanceCullingMergedContext.cpp:44,115–124` reserves the totals,
records bin offsets and appends batches and items. The load balancer
uses retained storage for no-copy uploads in
`InstanceCullingLoadBalancer.h:174–196`. Durin keeps the ordering and
packed ABI. It defers the item concatenation to the backend copy into
mapped storage. This differs from UE's CPU array append. The
[ownership contract](../Runtime/Rendering/Scene/GPUScene.md#instance-culling-contexts)
requires no per-view upload command, extra setup join or persistent cache.

The [large replay](#stage-7-large-dispatch-replay) uses 4,227,075 instance
visits. For UnCulled dominance the two bins contain 4,226,945 singletons
and 65 Generic items. Removing the intermediate item arrays avoids
33,816,080 bytes of live CPU payload and one copy of those bytes.
For Generic dominance the corresponding reduction is 528,912 bytes.
These are logical item sizes calculated from the packed counts. Segment
metadata, allocation slack and backend staging are separate. GPU upload
volume and the number of item buffers are unchanged.

**Diagnostic replay.** The control used the original Renderer merge from
`355aefd3d` with the same updated RHI and retirement code as the segmented
path. Order was segmented, control, control, segmented. Each path used
the preceding replay protocol, with 72 samples per cell. Compilation logs
confirmed a Renderer rebuild at every switch. A preliminary comparison
with stale object files was discarded. The table shows median / p95 in
microseconds for the 65,535 X limit with wrapping enabled. Recording ends
after graph execution. The additional `completion_ns` interval starts at
phase sealing and ends after the existing GPU idle and RHI flush, before
query collection. It includes replay and waiting. No wait was added to
production rendering.

| Dominant bin | Interval | Merged CPU array | Segmented |
|---|---|---:|---:|
| Generic | Recording | 343 / 412 | 334 / 596 |
| Generic | Through completion | 979 / 1258 | 1017 / 1839 |
| Generic | GPU graph | 408 / 448 | 413 / 457 |
| UnCulled | Recording | 8203 / 11348 | 509 / 873 |
| UnCulled | Through completion | 17940 / 27036 | 10160 / 13715 |
| UnCulled | GPU graph | 1982 / 9622 | 1887 / 3208 |

UnCulled recording fell 93.8% and time through completion fell 43.4%.
The native X limit showed the same direction (8,344 to 524 µs recording,
17,528 to 10,107 µs through completion). Generic completion rose 3.9%.
The shaders are unchanged. High host load and variable GPU timings
preclude a kernel speedup claim or an exclusive-host performance gate.
All runs checked visible IDs, indirect arguments, logical buffer sizes
and dispatch counts. Local evidence is `Build/Stage7DispatchStreamA.csv`,
`Build/Stage7DispatchLinearA.csv`, `Build/Stage7DispatchLinearB.csv`
and `Build/Stage7DispatchStreamB.csv`, in that order. CTest logs are
`20261226-123523-936767-2416-ctest.log`,
`20261226-123611-454965-9152-ctest.log`,
`20261226-123630-619356-41432-ctest.log` and
`20261226-123705-432586-56436-ctest.log`.

**Validation.** RHI tests cover capacity, cancellation and ordered writes.
RDG tests verify a single resolved interval after setup and replay beyond
graph retirement. A renderer test checks storage identity and retained
counts. The full run exposed a mapped-write fixture copy and an inline
Vulkan shutdown stall. The fixture now observes the mapped range directly.
Temporary tracing identified an outstanding `Vulkan.EndOfPipe` task waiting
for a marker only the inline owner could poll. [Inline retirement](../Runtime/Rendering/RHI/VulkanMemoryAndGPUCompletion.md#payload-resource-ownership)
now runs on that owner. The tracing code was removed. Win64 Release Editor
`build all` and all 139 ordinary native targets passed
(`20261226-123732-109245-58116-cmake.log`,
`20261226-123801-569880-58028-ctest.log`).
Native Metal validation remains open.

#### Stage 7 Vulkan staging reuse

2026-12-26. Base `9c339244b`. UE 5.8.2 `VulkanBuffer.cpp:435` acquires
mapped transfer storage. `VulkanMemory.cpp:1402–1415,4421–4455,4576–4614`
gates flush by coherence, matches free buffers by size and memory flags
and ages completed entries. Durin keeps [transfer arenas](../Runtime/Rendering/RHI/VulkanMemoryAndGPUCompletion.md#transfer-arenas)
for small writes. Whole upload pages above 8 MiB now reuse the exact
size and queue after lease release. The 96 MiB idle limit is local policy
to bound replay without frame ends. Regular uploads try free space before
polling. Single-region buffer copies use stack storage. The segmented
writer still fills the mapped range directly and records the copy on
the current command list.

**Win64 Release inline replay.** Two control runs followed by two updated
runs of the [65-view workload](#stage-7-large-dispatch-replay), 432 rows
per file. Snapshots outside timing count graphics timeline increments
(submit infos, not native API calls) and memory deltas. Every measured
sample had one graphics submit info and zero arena waits. Both versions
uploaded 34,355,652 bytes for UnCulled and 1,068,484 for Generic in six
writes (twelve for split). All 432 updated UnCulled samples reused every
range. Each control sample allocated one transfer buffer, 33,815,568
bytes for wrapped/native or 33,029,136 for split. Generic allocated none.

The table gives median / p95 microseconds, 72 samples per cell without
kernel probes. Completion includes recording, replay, idle and flush.

| Workload | Control recording | Reuse recording | Control completion | Reuse completion |
|---|---:|---:|---:|---:|
| Generic wrapped | 312 / 366 | 312 / 378 | 945 / 1136 | 923 / 1164 |
| UnCulled split | 469 / 579 | 455 / 555 | 6711 / 8511 | 6437 / 8314 |
| UnCulled wrapped | 445 / 579 | 453 / 578 | 8493 / 10342 | 6449 / 7718 |
| UnCulled native | 451 / 589 | 442 / 509 | 8698 / 10457 | 6427 / 8034 |

Wrapped UnCulled completion fell 24.1%. GPU graph median moved from
1,633 to 1,642 µs. High CPU load and sequential run order limit timing
to diagnostic evidence. No kernel or isolated transfer speedup is claimed.
The updated arena reported 92,010,520 logical bytes during UnCulled replay,
including setup and both dispatch sizes. The old 8 MiB counter excluded
dedicated pages. This is not a comparable resident-memory delta.

Evidence under `Build/` uses `Stage7DispatchStagingBase{A,B}.csv` and
`Stage7DispatchStagingNew{A,B}.csv`. CTest logs in `.agent-state/logs/`
are `20261226-131034-238120-42480-ctest.log`,
`20261226-131051-981443-4248-ctest.log`,
`20261226-131415-713952-29656-ctest.log` and
`20261226-131432-040583-34788-ctest.log`.
Release Vulkan RHI integration, material rendering, GPUScene and texture
cook integration passed (`20261226-131454-319448-52996-ctest.log`). Coverage includes retained leases,
mapping identity, size mismatch, budget eviction and idle expiry.

#### Stage 7 RDG upload fill

2026-12-26. Base `4b1a84983`. UE 5.8.2 `RenderGraphBuilder.cpp:2745,2814`
invokes the data fill callback on locked storage. The ordinary data
path still copies at lines 2769 and 2829. UE's load balancer passes
packed arrays with `NoCopy` in `InstanceCullingLoadBalancer.h:183,196`.
Durin adopts the fill contract and specializes the UnCulled producer.
Its compact source representation is a local optimization.

**Ownership.** [RDG resolution](../Runtime/Rendering/Pipeline/RenderGraphExecution.md)
moves per-view ID vectors into the existing immutable upload command.
The [callback](../Runtime/Rendering/RHI/RHIResourceViewsAndTransfers.md)
only receives source and destination spans during backend replay. No
view, graph allocation or mapped pointer is captured. Each segment
restarts its prefix. Generic still uploads packed items. No additional
join, submission, shader change or per-view upload is needed.

**Cost.** For 4,226,945 singletons the retained logical input falls
from 33,815,560 to 16,907,780 bytes. The count also replaces 66,049
local four-byte batch headers. The merged headers remain. The full
packed array copy disappears, but encoding still reads IDs and writes
33,815,560 bytes to staging. Total UnCulled-dominant upload stays
34,355,652 bytes. All measured inline samples reused staging with zero
arena waits and one graphics submit info. GPU readback checked every
visible ID and the indirect arguments during warmup.

**Release replay.** Two runs each of packed, scalar and block fill
on the [65-view workload](#stage-7-large-dispatch-replay). Scalar fill
regressed wrapped completion to 20,092 µs median. The x64 implementation
now interleaves four items per iteration with unaligned SSE2 stores.
Short tails and other architectures retain the scalar implementation.
Median / p95 in µs below use 72 samples per cell without kernel probes.
Recording starts at sealing, after view setup. Completion includes replay
and waiting. Host load was high and run order sequential.

| Workload | Packed recording | Block recording | Packed completion | Block completion |
|---|---:|---:|---:|---:|
| Generic wrapped | 311 / 346 | 315 / 450 | 939 / 1093 | 950 / 1328 |
| UnCulled split | 451 / 523 | 451 / 583 | 6456 / 8544 | 5621 / 7282 |
| UnCulled wrapped | 444 / 533 | 452 / 541 | 6459 / 8099 | 5157 / 6563 |
| UnCulled native | 445 / 544 | 443 / 513 | 6450 / 7844 | 5203 / 6947 |

Wrapped UnCulled completion fell 20.1%. Recording rose 1.8%. Generic
wrapped completion rose 1.1% with a higher tail. GPU graph median for
wrapped UnCulled moved from 1,646 to 1,621 µs. These runs do not isolate
CPU fill duration or demonstrate a kernel speedup. Quiet-host and native
Metal results remain open.

**Evidence.** Under `Build/`, `Stage7Dispatch{Packed,Fill,Block}{A,B}.csv`
contain 432 rows each. CTest logs under `.agent-state/logs/` in run order
are `20261226-131849-884092-62384-ctest.log`,
`20261226-131904-816971-48580-ctest.log`,
`20261226-132605-289156-48700-ctest.log`,
`20261226-132620-133864-54188-ctest.log`,
`20261226-133011-757249-47504-ctest.log` and
`20261226-133023-544579-25612-ctest.log`.

**Validation.** The first focused suite saw persistent GPUScene buffer
references fall from four to two between snapshots. The direct-ID case
passed in isolation. An RHI flush alone does not retire parallel RDG
storage. The fixture now awaits async graph deletion before both counts.
The generated upload test also waits for graph deletion before replay.
Production code adds no waits. Win64 Release Editor `build all` and all 139
ordinary native targets passed (`20261226-133052-720231-53260-cmake.log`,
`20261226-133606-836738-53992-ctest.log`).

Two threaded runs bracketing an additional inline check also passed
readback and the same upload and allocation checks (432 rows each).
Wrapped UnCulled completion medians varied from 18,473 to 6,128 to
5,969 µs in that order. The first threaded run also took 2,497 µs for
Generic versus 1,105 µs on repeat. These diagnostics are separate from
the inline table. The timeline counter is unavailable in threaded
mode. See `Stage7DispatchBlock{Threaded,Check,ThreadedB}.csv` and
`20261226-133730-806540-62496-ctest.log`,
`20261226-133804-788914-25308-ctest.log` and
`20261226-133816-471337-31324-ctest.log`.

#### Stage 7 workspace acceptance

2026-12-25, Win64. Repeated the Stage 0 deletion ledger across Engine
source and tests and Sandbox after removing the probes. No renderer
references remain to the retired source-index joins, prepared geometry
tables, static preparation header, family collection wrappers or
`AddParallelRasterPass`. The only `StaticReferences` matches belong to
CoreDObject reflection fixtures. The original Stage 7 source inventory
describes its recorded revision.

- The first Debug Editor suite passed 138 of 139 targets. Two assertions
  in AssetDetailCustomizationTests omitted the three sampler properties
  added by `21c55034a`. Commit `6e471e3cb` checks suppression of all nine
  controls and the resource status row. Targeted rerun passed.
- With probes removed, Release Editor Vulkan passed RHICommandListTests
  (247), MaterialRenderingVulkanTests (16) and VulkanRHIIntegrationTests
  (137). Inline RHI also passed all 16 material cases. Logs under
  `Build/.agent-state/logs/` are `20261225-000811-663958-56916-ctest.log`
  and `20261225-000859-210339-22200-ctest.log`. Restored the Release
  preset's Tracy setting to AUTO. Allocation tests cover exact fits,
  bridge coalescing, retained readers and 16 concurrent nonoverlapping
  reservations across two pages.
- Final Debug Editor `build all` and `test all` passed all 139 ordinary
  targets including SandboxGameplayTests, RenderContractTests,
  RHIThreadTests, Vulkan integration, scene and material consumers.
  GoogleTest summaries reported 6,303 passes and nine skips in editor
  operations, DDC, deployment bootstrap, filesystem and viewport tests.
  See `20261225-000921-268407-19916-cmake.log` and
  `20261225-001143-737400-37152-ctest.log`. The RHI queue test counts
  running and queued work. The EndFrame hold verifies frame N waits for
  RHI submission N−2 while RenderThread keeps submitting.
- Debug Game built SandboxGameReceipt. A fresh Sandbox Cook under
  `Build/Stage7Final/GameCook` included GrayboxStage15, WaterBodiesDemo
  and DefaultMaterial (16 packages). CookedWaterBodiesDemoVulkanTests
  passed threaded and inline (`20261225-001452-541102-53632-ctest.log`,
  `20261225-001629-368845-18952-ctest.log`). MaterialCookGameDrawTests
  passed nine cases with the separate P1-3b.2 material corpus
  (`20261225-001505-251226-45240-ctest.log`).
- The first source Game launch rejected a stale Water plugin inventory.
  Rebuilt DurinLauncher and SandboxPluginBuild. Both threaded and inline
  Game then loaded GrayboxStage15 from that Cook, committed BeginPlay and
  exited successfully after 120 ticks. See
  `20261225-001547-843865-9540-DurinGame.log` and
  `20261225-001558-224002-54568-DurinGame.log`. These logs establish
  activation without a separate timestamp for first presentation.
- **Open.** Repeat the [matched instance
  matrix](#stage-7-matched-instance-matrix) with separated depth layers
  for byte comparisons. Rerun representative workloads with scheduler tracing
  and application frame pacing on an exclusive host before performance
  acceptance. Keep P7 and P8 open.

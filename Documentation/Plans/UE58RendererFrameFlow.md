# UE 5.8 Renderer Frame Flow Replacement Plan

Summary: Replace per-view mesh preparation with scene-owned static commands, pass-local dynamic builds and dependency-driven frame execution across all Renderer consumers.

Last reviewed: 2026-12-23

Status: Active
Completed:

## Current Status

Stages 0–6 complete on 2026-12-23. Stage 7 is next. Scene publication
owns static commands and persistent instance ranges. Receivers, cascades
and auxiliary views select from that publication. Pass processors consume
dynamic and uncached batches directly. Pass setup, culling and recording
follow producer dependencies. Parallel RDG storage now survives builder
destruction until the ordered delete task runs. Timing and final platform
gates remain open.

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
[sky rendering](UESkyRenderingAlignment.md) and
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

- [ ] Compare final producer, task and consumer traces against Stage 0. Account
  for every surviving full-scene traversal, per-draw allocation and blocking
  wait by owner and reason. Confirm the old pipeline is unreachable and absent.
- [ ] Validate changed consumers across all workspace projects. Require a final
  Win64 Editor all build and native test suite because shared scene lifetimes,
  recording and deleted interfaces affect independently built clients. Verify
  cooked Game water and activation separately for cooked shader availability.
  Cover threaded and inline execution, Vulkan output, Metal MRT creation,
  encoding and fifth-target readback in both modes, plus affected native
  recording paths. Leave unavailable gates open. Verify translucent continuation,
  capture scopes, indirect fallback, queue pressure and bounded frame depth.
- [ ] Record tested revisions, selections, evidence locations and gaps here.
  Update [static rendering](../Runtime/Rendering/Scene/StaticMeshRendering.md),
  [resource lifecycle](../Runtime/Rendering/Pipeline/RenderResourceLifecycle.md)
  and other affected runtime owners. Reconcile roadmap and outstanding
  qualifications. Close only after behavior and deletion evidence agree.

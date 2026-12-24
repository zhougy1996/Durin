# UE 5.8 Renderer Frame Flow Replacement Plan

Summary: Replace per-view mesh preparation with scene-owned static commands, pass-local dynamic builds and dependency-driven frame execution across all Renderer consumers.

Last reviewed: 2026-12-24

Status: Active
Completed:

## Current Status

Stages 0–6 complete on 2026-12-23. Stage 7 is in progress. The
[source audit](#stage-7-source-audit) led to a
[first cleanup](#stage-7-visibility-ordering-and-geometry-cleanup),
[pass-local ID uploads](#stage-7-direct-instance-ids),
[dynamic command generation in pass setup](#stage-7-dynamic-command-generation)
and [parallel shadow discovery](#stage-7-parallel-shadow-discovery).
The [closing audit](#stage-7-closing-audit-and-diagnostic-comparison)
identified two shadow joins and redundant caster storage. The
[unified shadow gather](#stage-7-unified-shadow-gather) addresses both.
[Receiver and shadow overlap](#stage-7-receiver-and-shadow-overlap)
moves the remaining join to cascade consumption.
[Receiver relevance packets](#stage-7-receiver-relevance-packets) now
produce the ordered build list. [Dynamic pass handoff](#stage-7-dynamic-pass-handoff)
consumes it once and writes reserved GPUScene rows directly.
[Local-light relevance](#stage-7-local-light-relevance) allows lighting
setup to proceed before receiver command generation finishes.
Scene publication
owns static commands and persistent instance ranges. Receivers, cascades
and auxiliary views select from that publication. Pass processors consume
dynamic and uncached batches directly. Pass setup, culling and recording
follow producer dependencies. Parallel RDG storage now survives builder
destruction until the ordered delete task runs. The
[final source review](#stage-7-final-source-review) led to
[one shadow packet walk and lazy diagnostic counts](#stage-7-shadow-and-instance-simplifications).
The [deferred culling audit](#stage-7-deferred-culling-audit) supersedes
the proposed direct-ID flag and single-batch shortcut. The
[RDG buffer design](#stage-7-rdg-buffer-design) separates logical
dependencies from physical range resolution so setup can overlap compilation.
RenderCore now [resolves physical discard at barrier emission](#stage-7-logical-buffer-dependencies).
[Deferred buffer resolution](#stage-7-deferred-buffer-resolution) now
covers views, owned uploads and exact slices.
[Merged instance culling](#stage-7-merged-instance-culling) uses that path for
GBuffer and shadow depth. [Cross-view isolation](#stage-7-cross-view-isolation-results)
locates the long shadow wait upstream of RDG. Keep logical resource
declaration unchanged. [Shadow instance ranges](#stage-7-shadow-instance-ranges)
now share receiver eligibility and direct fallback. The
[production replay](#stage-7-production-shadow-range-replay) confirms
that the remaining joins do not warrant a declaration change on this
workload. Next reconcile the Stage 0 traversal and wait inventory.
Final timing and platform gates remain open.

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

2026-12-24, Durin `fefdbecac` against installed UE **5.8.0 CL 53629095**
(Stage 0 version). Earlier 5.8.2 comparisons retain their original scope.
References use the Stage 0 module roots. This review establishes control
flow only. It adds no timings, allocation measurements or platform results.

**Repeated work, in suggested implementation order**

1. **Combine shadow packet consumption.** `SceneVisibility.cpp:912–945`
   retains uncached static requests and worker-collected dynamic batches
   alongside render-thread providers. `SceneRenderPipeline.cpp:294–305`
   calls `GatherThreadBound` over every build and immediately walks them
   again for pointers. Complete only missing provider work while appending
   those pointers in packet order. Keep the packets alive through
   `BuildMeshPasses` and preserve the dynamic row count. The receiver
   already skips owner collection for worker-only ranges (visibility
   lines 694–713). UE separates owner work at `SceneVisibility.cpp:4707–4715`
   and presizes shadow output at `ShadowSetup.cpp:5587–5596`.
2. **Remove redundant instance work.** In `InstanceCulling.cpp:162–247`
   admission counts every source for diagnostics, then admitted runs count
   the same sources again before emitting ranges. Evaluate diagnostic
   counts only on rejection. Retain the run budget check and rollback.
   A direct draw can still use GPU-generated IDs. Review the separate
   scan in `MeshDrawCommandInstancing.cpp:431–456` with the merge contract.
3. **Keep one batch path.** `InstanceCulling.cpp:425–503`
   copies runs and arguments into merged vectors even for one context.
   `RenderCore/Private/RDG/RDG.cpp:562–577` copies the bytes again.
   The deferred culling audit below explains why a separate single-batch
   upload path is out of scope.
4. **Measure mixed passes and sparse views.** Cached inputs reserve and
   fill both arrays before dynamic counts are available. A second reserve
   can relocate both arrays (`SceneVisibility.cpp:248–294`,
   `StaticMeshRenderer.cpp:494–501,659–667`, `MeshPassProcessor.h:215–220`).
   UE also reserves cached and combined counts at separate stages
   (`SceneVisibility.cpp:2363–2365`, `MeshDrawCommands.cpp:1395,1459–1460`).
   Durin initializes a full relevance map per view and resets visible
   entries again (visibility lines 432–433,565). Preserve retry cleanup
   and stable request addresses. Compare dense static plus one dynamic
   draw with mostly culled split views before changing storage.

**Synchronization and ownership**

- Publication normally consumes dirty entries. Material edits can wait
  for previous graph readers and scan users. Global invalidation can
  revisit all primitives (`../Scene.cpp:533–548,610–638,750–796`).
  Retain mutation guards. Each view classifies packed bounds once and
  each shadowed view scans casters once across projections
  (`DirectionalShadowView.cpp:620–755`). Off-camera casters prevent
  substitution of the receiver list.
- `SceneRenderPipeline.cpp:174–183,240–251,270–321` joins all light
  tasks before family sorting. The sort reads all views. Inline receiver
  classification also starts after light selection. Profile a single
  view below 1,024 primitives with at least 256 lights, where lights can
  run asynchronously but classification runs inline. Test overlap against
  delayed shadow launch. UE waits after processing local tasks
  (`SceneVisibility.cpp:4648–4652,5024–5028`). Retain the per-view caster
  join before reading packets and the shared upload after all row writes.
- **Earliest pass wait worth measuring.** During graph construction
  `SceneRenderer.cpp:149,166` reaches `InstanceCulling.cpp:365–396`,
  `MeshPassProcessor.cpp:1009–1023` and `AppendInstanceIds`. Only the
  requested batch may block. Other batches must already be ready.
  Skipping an ID scan does **not** release this dependency. Admission,
  run lengths and upload sizes still require setup. UE defers eligible
  batches through RDG callbacks and otherwise waits
  (`InstanceCulling/InstanceCullingContext.cpp:717–734,989–996,1133–1148`).
  Measure unfinished tasks and elapsed waits before extending RDG.
- Water can allocate snapshot resources while both pass bounds are
  speculative (`MeshPassProcessor.h:198–201`,
  `SingleLayerWaterRendering.cpp:177–238`). UE also uses a draw bound
  (`SingleLayerWaterRendering.cpp:252–258`, `MeshDrawCommands.h:174`).
  Test both builds rejecting after admission. Recheck actual emptiness
  at the existing ID consumption point before creating snapshot passes.
  Avoid an earlier wait and preserve depth-only or shading-only work.
- **Statistics only.** Single-view draw totals bracket the family with
  two command-list reads (`SceneRenderPipeline.cpp:349,405`). Pending
  child counts can block the first read on earlier work
  (`RHI/Private/RHICommandList.cpp:381–384,2562–2568,2838`). Compare
  statistics off and on with a delayed preceding child. A view counter
  alone excludes family extensions (`SceneRenderer.cpp:115–116,133–135,
  178–180`). Preserve the invocation scope.
- Keep execute and abandonment drains and recording publication while
  callbacks borrow view state (`RDGExecution.cpp:171–204`,
  `RDGParameters.cpp:736–781,831–850`). Feedback and `FinishViews` can
  look up the same recording again. Publication clears readers and
  callbacks, so a second lookup alone proves no second stall. UE also
  drains execute setup in `RenderGraphBuilder.cpp:2037`. RHI translation
  cancellation and Vulkan completion waits remain separate from normal
  draw setup. Queue pressure and frame depth require runtime traces.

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
- [ ] Extend the matched performance runs to mixed winding, masked
  materials, inactive and updated instances, different LODs, empty
  cascades and direct fallback. Correctness tests cover only part of
  this matrix. Reopen logical declaration only if residual waits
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
  LOD and verifies that only the active individual ID resolves.
- The Vulkan custom-data test compares ten reverse-ordered opaque WPO
  instances with alternating winding against expanded submission. Two
  sources replace ten per selected cascade. Final atlas and color bytes
  match with GPU visibility disabled. Prepared triangles count represented
  instances while dynamic builds count generated commands. Masked WPO
  retains all 64 sources and matches the reference shadow.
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
  Retain the phase join until that proof exists.

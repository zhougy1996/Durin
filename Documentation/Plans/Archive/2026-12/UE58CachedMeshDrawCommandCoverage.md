# UE 5.8 Cached Mesh Draw Command Coverage Plan

Summary: Extend scene-owned mesh draw commands to stable ISM, spline and picking draws while keeping view selection and instance addressing outside the cache.

Last reviewed: 2026-12-30

Status: Archived
Completed: 2026-12-30

## Current Status

The functional migration and workload checks passed through Stage 7.
The owner withdrew the exclusive GPU rerun, shadow variance review and
budget approval. The diagnostic samples establish no time or memory budget.

### Historical status and scope

Unchecked items below record work withdrawn at closure.

Stage 0A source inventory is complete at Durin `f36798ddc31103ab8f04bf4c63a7ca477648d1e5`.
Stage 0B Release coverage and diagnostic sampling passed on 2026-12-26.
The [measurement receipt](#0b-release-measurement-receipt) records the
instrumentation delta and limits. Exclusive timing qualification remains
open. [Stage 0C architecture decisions](#0c-architecture-decisions) are
recorded against Durin `c23fb541a` and local UE 5.8.2 CL 56702186. The
original comparison used 5.8.0 CL 53629095. [Stage 1](#stage-1-separate-static-publication-from-view-relevance)
through [Stage 6](#stage-6-cache-eligible-editor-hit-proxy-commands)
passed functional validation on 2026-12-26. The [Stage 7 architecture audit](#stage-7-architecture-audit)
and [matched workload checks](#stage-7-workload-results) passed on the same
date. Both Win64 Release builds, 20 Editor targets and the cooked Game
target passed. Retain component-level picking, direct auxiliary streams,
ordered row fallbacks and GBuffer-only GPU visibility. Renderer owns the
remaining Stage 0 and Stage 7 qualification on an exclusive GPU, including
review of shadow timing variance and acceptance of time and memory budgets.
The plan remains active until that gate passes.
Retain the pre-migration inputs for that run. No diagnostic latency is a budget.

Baseline correction (2026-12-25). The original `4f8d3d6ff` resolves to no
object in this non-shallow checkout (`git rev-parse --disambiguate=4f8d3d6ff`).
The plan already cited it when introduced by `58a8d03b4`, which also landed
the scoped IDs and cached buckets. There is no verified equivalence to that
missing revision. The later `db51bcaec` changed mesh pipeline preparation
before the reviewed HEAD. Keep historical samples separate.

The [pipeline state migration](UE58MeshDrawPipelineState.md#stage-4-architecture-audit)
established packed IDs, direct command storage and per-source ownership.
The bucket implementation in `58a8d03b4` supersedes that audit's account
of unbucketed merging. The [current grouping contract](../../../Runtime/Rendering/Scene/GPUScene.md#cpu-dynamic-instancing)
requires a valid per-pass bucket. Keep that boundary.

The [view ownership plan](UE58RendererViewOwnership.md)
owns frame integration and changed consumer checks. This plan owns
cache eligibility, publication, selection, invalidation and the resulting
changes in command construction and submission counts. Preserve historical
measurements at their original revisions.

## Goal

**UE 5.8 architectural alignment takes priority over minimizing changes.**
Move stable work to scene publication. Let each view select a command and
provide current instance data. Change shared APIs, tests and contracts
together when they encode the old architecture. Remove superseded paths
once their consumers migrate.

| Owner | Responsibility |
| --- | --- |
| Engine scene proxy | Publish stable LOD and section batches through `DrawStaticElements`. Describe view relevance and provide genuinely dynamic batches when required. Keep Renderer storage types out of Engine. |
| Renderer scene and pass processors | Determine cache eligibility, select shaders, build immutable commands, own per-pass destinations and retire one persistent reference per source. |
| Visibility and mesh pass setup | Select LOD, pass, raster variant and current instance selection. Borrow cached commands or issue explicit build requests. Dynamic builds use the destination pass's local pipeline set. |
| GPUScene and instance culling | Resolve live scene offsets, counts and subsets against the current publication. Produce direct IDs or indirect arguments and preserve native instance ranges. |
| Editor and Renderer picking | Define stable picking identity and its lifetime. Keep request-specific mappings and readback outside persistent draw storage. |

Cache coverage, automatic instancing and native instancing are separate
decisions. A direct cached command can save a build without sharing a bucket.
A single ISM draw can cover many instances with automatic merging disabled.
Never introduce cross-pass local IDs, per-frame full command comparisons,
or a second cache keyed by proxy type or view.

Keep temporary geometry, view-dependent bindings, debug overrides and
unsupported custom providers dynamic. Existing eligible Local static meshes,
including sorted translucency, sky and water, are regression controls.
Native PSO cache redesign, new rendering features and unrelated editor
overlays are outside scope.

## Source comparison

UE locations start at `Engine/Source/Runtime` in the reference checkout.
Durin locations below start at the same relative root. These are review
anchors for the starting revisions. Recheck the relevant implementation
before changing each boundary.

| Area | UE 5.8 reference | Durin starting point |
| --- | --- | --- |
| Eligibility | `Engine/Private/PrimitiveSceneProxy.cpp:159–193` checks a single element, view independence, factory support and external texture constraints. `Renderer/Private/SceneVisibility.cpp:1284–1337,1712` also checks pass and view eligibility. | `Renderer/Private/Scene.cpp:463–485` accepts only primitive addressing. `Renderer/Private/Renderers/SceneVisibility.cpp:324–354` assumes the first row and skips inactive allocations. |
| Relevance | `Engine/Private/StaticMeshSceneProxy.cpp:1397–1577,2438–2492` publishes stable batches and separately decides view relevance. | `SceneVisibility.cpp:431–463,917–930` derives the path from static-list presence for receivers and shadows. `StaticMeshRenderer.cpp:585–608` consumes either gathered batches or uncached static requests. |
| ISM | `Engine/Private/InstancedStaticMesh.cpp:210–214,937,1659,1716–1724` enables caching and scene counts. `Renderer/Private/InstanceCulling/InstanceCullingContext.cpp:1523–1531,1640–1651` reads current counts. | `Engine/Private/Rendering/InstancedStaticMeshSceneProxy.cpp:161–234` publishes no static draws. `SceneRenderPipeline.cpp:225` couples ranges to deferred rendering and automatic instancing. `GPUSceneRendering.cpp:156–195` already resolves dense and sparse data. |
| Spline | `Engine/Public/SplineMeshSceneProxy.h:141`, `Engine/Private/Components/SplineMeshComponent.cpp:189` and `Engine/Private/SplineMeshSceneProxy.cpp:82–108,179–241` reuse static mesh publication and update deformation data. | `MeshVertexFactory.cpp:23` excludes splines. `StaticMeshRenderer.cpp:329,401–414` handles orientation differently in the two build paths. `Engine/Private/Rendering/SplineMeshSceneProxy.cpp:67–119` updates a uniform and clears binding records. |
| Picking | `Renderer/Private/SceneHitProxyRendering.cpp:203–223,851–878,996–999` supports cached passes and resolves batch or primitive identities. | `HitProxyRenderer.cpp:112,272` builds a request map and registers no cache support. `StaticMeshRenderer.cpp:425–437` allocates per-draw ID uniforms. |

Short Durin renderer filenames in this table refer to
`Renderer/Private/Renderers`. Sparse winding selection and the picking map
are Durin design constraints. Verify their semantics independently of UE's
implementation details.

## Implementation Stages

### Stage 0: Establish coverage and resolve migration decisions

Start at the revision in Current Status. Record decisions and evidence here
before implementing dependent stages. Report blockers with the affected
path, observed consequence and proposed resolution as soon as found.

- [x] **0A.** Trace one receiver, one directional shadow cascade and one picking
  request from proxy publication through submission. Inventory Engine and
  Sandbox producers, overrides, pass registrations, consumers, tests and
  contracts, including providers that replace persistent rows with dynamic data.
- [x] **0B.** Establish a reproducible Release work-count and memory baseline. Separate cold publication,
  warmed views and mutation frames. Count eligible sources, hits, explicit
  bypasses by reason, pending or missing destinations, dynamic builds,
  shader selections, pipeline lookups, bucket reuse, direct and indirect
  submissions, visible instances, retained bytes and transient culling bytes.
  Split by proxy, pass and LOD. Distinguish logical sources from physical draws.
- [x] **0B.** Reproduce the 64-row ISM in Forward and deferred modes with automatic
  merging and GPU visibility independently toggled. Include two independent
  proxies, a dense range plus 64 dynamic rows, mirrored and inactive rows,
  masked WPO, a deforming spline, two views, shadows and repeated picking.
  Keep ordinary cached draws and an intentionally dynamic provider as controls.
- [x] **0C.** Map the UE and Durin owners, call sites, data lifetimes and
  migration order for the four requirements in Stages 1–5. Record justified
  deviations and the tests that protect each boundary. Decide how each
  source names a stable winding variant, when the current GPUScene snapshot
  can be read safely, and which mutations require republishing. Compare
  separate sections with unified shadow geometry. Decide how picking IDs
  survive request remapping and how editor-only resources are excluded from game builds.
- [x] **0C.** Set structural storage and work-count limits from 0B. Identify
  obsolete assertions and preserve independent correctness controls.
- [ ] **0C.** Repeat the 0B timing selection on an exclusive quiet GPU before
  accepting workload-specific time and memory budgets. Record hardware,
  preset, configuration, warm-up, sample spread, counter definitions,
  source revision and raw evidence locations.

Exit with a per-path eligibility and invalidation matrix, repeatable
measurements and concrete decisions for the first migration. Keep unresolved
feature-specific issues visible and block only the affected work.

#### 0A. Source inventory and call chains

These are source observations, not measured counts. Paths follow the source
comparison above. UE 5.8.2 anchors are under `D:/Programs/UE_5.8/Engine/Source/Runtime`.

**Publication and ownership.** Engine components create Local, ISM and
spline proxies in `StaticMeshComponent.cpp:146`, `InstancedStaticMeshComponent.cpp:110`
and `SplineMeshComponent.cpp:381`. Sandbox uses `DStaticMeshComponent`
(`PlayerPawn.cpp:33,55`). Its source and tests define no proxy or batch
overrides. Keep Sandbox on the component contract.

1. `Scene.cpp:105,833,599–655` routes registration through `AddPrimitive`,
   `AddPrimitiveProxy` and render-thread `UpdateAllPrimitiveSceneInfos`.
   New primitives call `AddStaticMeshes` → proxy `DrawStaticElements` →
   PDI `DrawMesh` **before** attachment and GPUScene allocation. The scene
   updates CPU data, drains dirty sources and schedules `CacheMeshDrawCommands`
   in the graph overload. Publication cannot capture a final row address.
2. `StaticMeshRenderer.cpp:115–340` captures material inputs and bindings,
   builds relevance and visits enabled registered cached processors.
   `ProcessStaticMeshBatch` checks purpose, streams, layout, factory support,
   participation, material, shaders, uniforms and pipeline before building.
   Deferred finalization rechecks GPUScene, handle, primitive ID, list,
   command revision and binding identity. A registered
   pass alone guarantees neither a destination nor a successful command.
3. `CachedMeshDrawCommands.cpp:129–210` stores one persistent pipeline
   reference per populated source/pass. Single-instance geometry without
   instance-rate inputs can share a per-pass bucket. Other commands use
   direct storage. Both can hit. Removal releases each source reference.
   Only compatible sources with valid matching buckets may auto-merge.

**Receiver.** Follow a visible Local opaque section in a deferred view.

1. `SceneRenderPipeline.cpp:220–269` passes the publication task to
   `FVisibilityTaskData`. In `SceneVisibility.cpp:423–465,672–698,734–766`,
   frustum work gathers projected bounds and LOD. Static-list presence
   selects static relevance exclusively. Pending relevance waits for
   publication. Without a list, only `FParallelMeshBatchProvider` can gather
   on workers. Thread-bound collection captures LOD and gathers on the
   render thread.
2. `SelectStaticCommands` (`SceneVisibility.cpp:305–381`) filters the
   selected LOD and material sections. `SelectMeshPassForView` chooses
   GBuffer here. `SelectStaticCommand` borrows the pass destination and
   records the first scene row. An eligible empty slot is withheld. Explicit
   bypasses enqueue indices. Dynamic gathering calls `CollectMeshBatches`
   with current groups, dense winding and view facts (876–907).
3. `BuildMeshPasses` (`StaticMeshRenderer.cpp:453–621`) first calls
   `AppendStaticCommands` (`SceneVisibility.cpp:241–265`), checking persistent
   revision, GPUScene identity and removal serial for retained work. It binds
   the submission, then consumes **either** gathered batches **or** uncached
   indices per request. Persistent builds use `GetPersistentInstance`.
   Dynamic shader data uses `WriteDynamicPrimitive` in the submission
   (`GPUSceneRendering.cpp:13–62,156–195`). Frame builds select materials
   and shaders and use the destination pass's local pipeline set.
4. `DispatchPassSetup` orders inputs. `SceneRenderPipeline.cpp:94–136`
   supplies culling contexts for GBuffer and ShadowDepth when available.
   Only GBuffer requests GPU visibility here. `DispatchInstanceSetup`
   groups compatible sources, prepares ordered direct IDs or uses
   `FInstanceCullingContext::SetupDrawCommands` and indirect arguments
   (`MeshDrawCommandInstancing.cpp:200–280,337–425`,
   `InstanceCulling.cpp:167–290,571–601`). GBuffer recording dispatches
   parallel ranges or draws inline (`GBufferRendering.cpp:78–87`). Both reach
   `FParallelMeshDrawCommandPass::Draw` → optional `SubmitDrawCommands` →
   `Visible.SubmitDraw` → RHI direct or indirect draw
   (`MeshPassProcessor.cpp:234–242`).

**One directional cascade.** `LaunchShadowGather` receives the publication
task. `DirectionalShadowView.cpp:571–604` admits casters for the fitted
view. `FShadowCasterPacket::AddPrimitive` selects caster LOD, shadow sections
and ShadowDepth destinations or gathers a parallel provider.
`AppendToSelection` completes thread-bound gathering
(`SceneVisibility.cpp:910–945`). Each cascade calls `BuildMeshPasses` with
its own view and bias (`SceneRenderPipeline.cpp:283–301`). Shadow instance
setup and `RecordShadow` (`DirectionalShadowRendering.cpp:64`,
`StaticMeshRenderer.cpp:39–47`) use the shared submission path. Preserve caster
order and count each cascade independently of receiver visibility.

**One editor pick.** `ViewportPickingService.cpp:94–105,141–245` can sample
an existing map. On a map miss, `Pick` assigns target tokens and calls
`GetHitProxyMap` → `RenderHitProxies` (`HitProxyRenderer.cpp:86–118`).
Scene geometry uses the CPU-only scene update overload, then
`GatherAuxiliaryView(HitProxy)` and `BuildMeshPasses`. The request maps
primitive IDs to tokens. `StaticMeshRenderer.cpp:425–437` rejects range
overrides, creates per-draw ID uniforms and appends direct row IDs.
`HitProxyRenderer.cpp:192–236` uploads IDs, submits visible commands,
draws overlays separately and reads pixels into `FHitProxyMap`.
The service samples, resolves and validates the live target. No per-row
editor identity follows from a GPUScene row ID.

#### 0A. Eligibility and invalidation matrix

All nine registrations use the Deferred registry, including Forward.
`BaseSceneRendering.cpp` registers Forward, Sky, HybridSky,
SortedTranslucency, SingleLayerWater and SingleLayerWaterDepth with
`CachedMeshCommands`. `GBufferMeshPass.cpp` and `DirectionalShadowRendering.cpp`
do the same for GBuffer and ShadowDepth. `HitProxyRenderer.cpp:272` uses
`None`. Routing is in `MeshDrawCommandPassSet.h:22–33`. The cached mask
checks registration flags only (`MeshPassProcessor.cpp:532–540`).
Publication additionally requires `bForward` for Forward and Sky,
`bHybrid` for the remaining cached receiver passes, and no settings gate
for ShadowDepth. Check the enabled configuration before classifying a
missing destination, especially Sky for auxiliary capture.

| Source and view | Current path and eligibility | Change or failure boundary |
| --- | --- | --- |
| Local, solid receiver | Ready LOD sections publish one segment each. PDI requires primitive-scene ID mode. Cache requires one element, cacheable factory and primitive addressing. Forward or deferred GBuffer for ordinary opaque/masked draws. | Visibility and same-winding transforms reuse commands. Parent winding changes invalidate commands. Zero rows or any inactive row withholds cached selection today. |
| Local, translucent / sky / water | Forward uses Forward for non-sky. Deferred selects SortedTranslucency, HybridSky or both water destinations. Forward sky and auxiliary sky capture use Sky. Capture waits for publication and filters sky (`EnvironmentLightingResources.cpp:105–106,142–144`). | Sort depth stays per view. Water color and depth have independent slots but selection ORs their success into one hit. Count both destinations separately. |
| Local, shadow | `StaticMeshSceneProxy.cpp:76–89,113–151` publishes one shadow-only record when present and every section satisfies stable opaque depth, material, sidedness and shader usage checks. Clears section shadow flags in that case. Otherwise uses casting sections. | Re-evaluate unified eligibility on material or geometry changes. Never count unified and section shadows together. Preserve masked and WPO silhouettes. |
| Published bypass | Full-view non-solid raster, unsupported cache source or unregistered cache capability requests a frame build from the published index. | No proxy recollection for that index. A missing eligible command is not a bypass. Stale packets fail validation. |
| ISM receiver / cascade | Empty static publication. Dynamic collection uses dense scene count or nonempty winding groups only with deferred scene color, automatic merging, valid bounds, prepared LOD and eligible geometry. Every section must be indexed, single-instance, free of instance streams and opaque/masked non-water. Otherwise collects rows (`InstancedStaticMeshSceneProxy.cpp:161–232`). | Payload and transform deltas queue GPUScene updates. Replacement rows dirty instance data (`Scene.cpp:920–952`). Resolve current dense sign, run ownership or explicit ID. Scene ranges supply counts and cannot auto-merge (`MeshPassProcessor.cpp:38–62`). |
| Spline receiver / cascade | Inherits the empty primitive publication. Factory refuses caching. Dynamic build folds scale signs, zeros and orientation changes into raster state (`StaticMeshRenderer.cpp:401–414`). | Deformation updates uniform and bounds, clears geometry bindings (`SplineMeshSceneProxy.cpp:67–119`, `Scene.cpp:689–699`). Cached build currently uses batch winding alone. |
| Picking | Published geometry explicitly bypasses. ISM and spline gather dynamically with auxiliary ranges off. Overlays have separate resources. | Token remapping, target retirement and frame-dependent materials affect map reuse. A map hit exercises no command selection. |
| Custom / temporary | No published list gathers provider data. Persistent rows and submission-owned shader data may originate from the same proxy class. | Never infer lifetime from proxy type. Preserve submission ownership, thread restrictions and collection order. |

Shared invalidation in `Scene.cpp:528–582,644–655,677–687,770–817` includes
detach, material resubmission (default material changes affect all), dirty
list processing, global reset and geometry replacement. Distinguish
re-enumerating batches from rebuilding commands and updating GPUScene data.
No cache should retain a view, request token, transient uniform or run page
after its readers finish.

#### 0A. UE comparison and remaining decisions

- UE `PrimitiveSceneProxy.cpp:160–193` checks single element, view-independent
  arguments, factory and external texture restrictions. `StaticMeshSceneProxy.cpp:1402,2476–2488`,
  `SceneVisibility.cpp:1269–1290` and `ShadowSetup.cpp:1264` separate
  publication, relevance and pass selection. For 0C, specify disjoint
  per-section/pass ownership across receiver and caster requests. Changing
  the relevance flags alone leaves the exclusive build consumer in place.
- UE `InstancedStaticMesh.cpp:937,1659,1691` and
  `InstanceCullingContext.cpp:1523–1531,1640` carry scene-count intent into
  submission. Decide how to pin Durin's current winding subsets, support
  mixed-eligibility LODs and distinguish empty selection from missing
  publication. GPU visibility off can still leave an indirect context
  for required ranges. Measure transport separately from visibility.
- UE `SplineMeshSceneProxy.h:141`, `SplineMeshComponent.cpp:189` and
  `SplineMeshSceneProxy.cpp:82` share static publication and update
  parameters. Resolve binding stability and a common raster rule before
  enabling the factory.
- UE `SceneHitProxyRendering.cpp:862–873,1007–1010` supports batch or
  primitive identity and cached picking passes. Durin also needs an owner
  for cold publication on a pick before the first frame, remapping and
  retirement. Exercise forced map misses separately from reusable maps.

**Controls for 0B.** Use the validation table below plus
`ShadowGatherTests.cpp`, `SkyBoxVulkanTests.cpp`, `ViewportPickingContractTests.cpp`
and the [editor picking contract](../../../Editor/Architecture/LevelEditing/ViewportEditing.md#semantic-picking-contract).
Keep `GeometrySubmissionTestSupport.h:122–161` and the parallel/thread-bound
providers in `RendererSceneVulkanTests.cpp:819–917` as gathering controls.
Preserve empty publication and shadow-only overrides in
`StaticMeshRenderPreparationVulkanTests.cpp:1688–1811`, qualification and
water tests. In `MaterialRenderingVulkanTests.cpp:1191–1234`,
`FIndependentBindingProxy` replaces the binding and can force fresh dynamic
rows. Keep this separate from ordinary ISM. Revisit old 64-draw expectations
at 1014–1065 only after recording the baseline. Preserve pixel, depth,
ordering, token and lifetime assertions.

#### 0B. Release measurement receipt

**Reproduction.** The rendering behavior is based on `f36798ddc`.
`47c16fb70` changed only this plan. The tested tree adds the probes and
fixture changes in this receipt's commit. Git blob prefixes in file order
are `1136bf5d` (MeshPassProcessor), `8acc1489` (SceneVisibility),
`0f036adb` (StaticMeshRenderer), `093aab02` (MaterialRenderingVulkanTests)
and `dac274e8` (StaticMeshRenderPreparationVulkanTests). Do not attribute
these samples to an uninstrumented historical binary.

Win64-Release-DurinEditor, MSVC, Core i7-14700KF, RTX 3090, driver 616.64,
Vulkan 1.4.351, two fixture workers. Follow the
[Release workflow](../../../Development/Build/RenderingPerformanceBaseline.md#selection)
with `DURIN_ENABLE_TRACY=OFF` (verified `NDEBUG`, `DURIN_WITH_TRACY=0`).
Set `DISABLE_VULKAN_OBS_CAPTURE=1` and `DISABLE_LAYER_NV_GR2608_1=1`.
Use the named material case in the validation table. Evidence below is
local under ignored `Build/CachedCoverage0B/`. Supply absolute output paths.

- Counts only. Set `DURIN_MESH_WORK_COUNTS=1`, `DURIN_MESH_SELECTION_TRACE=1`
  and `DURIN_MESH_COVERAGE_FILE` to `pass.csv`. Keep timing variables unset.
  See `probe-full.log` and `probe.xml`. The 46 rows match the earlier
  counts-only `matrix.csv` byte for byte. Use the same trace flags without
  CSV for the two focused preparation cases below.
- Timing only. Unset all three probes. Set `DURIN_GPUSCENE_SAMPLE_PROFILE=release`,
  `DURIN_GPUSCENE_SAMPLE_FILE` to `sceneN.csv` and
  `DURIN_GPUSCENE_FAMILY_SAMPLE_FILE` to `familyN.csv` for consecutive runs
  N = 3, 4. See `runN.xml`, `runN-full.log` and `summary.csv`. Earlier runs
  precede the final traces. Exclude `baseline.xml` (Tracy enabled) and
  `timing.xml` (pending timestamps). The fixture now checks configuration
  before allocating resources and polls pending queries against a deadline
  outside recording. Each measured timestamp must still be ready.
- Correctness without probes. `verify.xml` and `verify-full.log` cover all
  59 cases in MaterialRenderingVulkanTests, StaticMeshRenderPreparationVulkanTests
  and RendererSceneVulkanTests (16, 13 and 30 respectively).

**64-row masked WPO, LOD 0, one section, 192 × 192.** Each entry counts
successful dynamic builds and native submissions in the same pass. D and I
denote direct and indirect transport. Forward uses the Unlit control with
no shadow work. The visibility option only requests GBuffer culling.

| View | Merge | GPU visibility option | Receiver | Shadow | Family shader selections / pipeline preparations |
| --- | --- | --- | --- | --- | --- |
| Forward | off or on | off or on | 64 D | inactive | 64 / 64 |
| Deferred | off | off | 64 D | 64 D | 128 / 128 |
| Deferred | off | on | 64 I | 64 D | 128 / 128 |
| Deferred | on | off | 1 I | 1 I | 2 / 2 |
| Deferred | on | on | 1 I | 1 I | 2 / 2 |

- ISM had no published batches or hits. With merging enabled, first,
  warm, resized (63 rows) and repeated deferred views each rebuilt once
  per active pass. Two independent proxies emitted two ranges for 67 rows.
  A dense range plus 64 dynamic rows produced 65 builds per pass and 128
  GBuffer candidates. Sixteen inactive rows left 48 candidates in two
  winding runs. Visibility readback confirmed 64, 32 and zero instances
  for the corresponding frustum controls. Candidates alone do not prove visibility.
- The 64 Local material controls populated 64 eligible slots in each of
  Forward, GBuffer and ShadowDepth. Each pass had 64 bucket references to
  64 distinct commands (zero shared hits within the pass). First publication
  took 192 shader selections and pipeline preparations each. Warm views
  hit 64 commands per active pass with zero builds, selections or preparations.
  Unique command objects occupied 14,336 bytes per pass, computed from
  distinct addresses times `sizeof(FMeshDrawCommand)`. This excludes allocator
  slack, referenced resources and pipeline tables. Keep this definition
  separate from retained GPUScene capacity.
- `SplineMirrorsMatchStaticTransformsInPixelsAndNormalMapping` recorded
  16 Forward and 30 GBuffer spline builds (`spline-full.log`). An in-place
  scale change altered depth and restoring it recovered color, normals and
  depth. `HitProxyIdsRespectDepthBackgroundAndVisibility` forced repeated
  renderer requests (`picking-full.log`). The case recorded 35 published
  picking bypasses, two spline builds and one explicit row, totaling 38
  builds, shader selections and pipeline preparations each. These totals
  include request variants and retries.
- No empty destination or unresolved cached-row event occurred in these
  focused traces. Publication completes before selection, so this does not
  measure time spent pending. `PersistentCommandMisses` also counts frame
  builds. Use the reason traces for bypasses and empty destinations. Count
  `select_shaders` and `prepare_pipeline` by pass, never as native PSO creation.
  Family columns repeat across the two CSV rows. GBuffer reports completed
  indirect draws. Shadow indirect counts are inferred from argument count
  in successful single-cascade draws. Direct counts are the remaining calls.

**Timing diagnostics only.** Each run used 30 warm-ups and 120 samples per
workload, mode and view, excluding readback. Both runs covered 18 groups
and 120 additional two-eye families. Ordered modes 0/1/2 mean merge off
and visibility off, merge on and visibility off, then both on. The fixture
alternates traversal order. Median / nearest-rank p95 in microseconds for
`multi-view` view 0 follow. CPU measures the render-family recording span.
GPU measures the GBuffer pass only.

| Mode | CPU run 3 | CPU run 4 | GPU run 3 | GPU run 4 | GBuffer culling bytes |
| --- | --- | --- | --- | --- | --- |
| 0 | 1259.8 / 1661.7 | 1179.7 / 1645.6 | 11.8 / 13.3 | 9.0 / 10.1 | 272 |
| 1 | 775.0 / 1099.0 | 754.2 / 1111.0 | 8.7 / 10.1 | 7.0 / 8.5 | 292 |
| 2 | 769.6 / 976.9 | 727.2 / 1089.3 | 8.6 / 10.3 | 7.0 / 8.4 | 292 |

Both runs agreed on submission counts, culling bytes and capacities.
GPUScene retained 315,392 GPU bytes and 172,224 mirror bytes for this
view. The two-eye family recorded one source batch and one indirect draw
per eye throughout. The 256-row mutation workload uploaded data on 120
frames per run. Three configured cascades produced 128 versus two shadow
submissions across admitted casters. Pre-run GPU utilization was 66% and
13%. Exclusive ownership was unverified. Do not accept latency thresholds
or infer a speedup from these samples.

#### 0C. Architecture decisions

These are migration decisions for the classic mesh path. The 0A inventory
describes the starting implementation. Paths below use the same Runtime
roots. The sequence is relevance → publication eligibility and addressing
→ submission policy → ISM → spline. Picking can start after Stage 2, but
its range coverage requires Stages 3–5. Change implemented contracts with
their owners as each stage lands.

| Boundary | UE 5.8.2 evidence | Durin decision and first proof |
| --- | --- | --- |
| Primitive relevance (1) | `Engine/Public/PrimitiveSceneProxy.h:436,493,542`, `Renderer/Private/SceneVisibility.cpp:1611–1631,2011–2035`, `ShadowSetup.cpp:2328–2380` | Engine answers participation for the view. Renderer partitions work. Exercise simultaneous paths, two views and a shadow-only caster in RendererSceneVulkanTests and ShadowGatherTests. |
| Cache admission (2) | `Engine/Private/PrimitiveSceneProxy.cpp:160–193`, `Renderer/Private/PrimitiveSceneInfo.cpp:142,583–664,791–821`, `SceneVisibility.cpp:1284–1337` | One publication decision per batch, then independent pass and view checks. Test each rejection, empty slots and direct storage in RendererSceneContractTests and StaticMeshRenderPreparationVulkanTests. |
| Instance submission (2–3) | `Renderer/Private/MeshDrawCommands.cpp:1168,1491,1625–1659`, `InstanceCulling/InstanceCullingContext.cpp:1453,1523–1535,1638–1689,1727` | Scene owns persistent rows. Instance Culling owns transport, grouping and visibility. Verify IDs and geometry offsets in GPUSceneVulkanTests and rerun the 0B matrix. |
| Shared publication (4–5) | `Engine/Public/StaticMeshSceneProxy.h:54–57,152–154`, `Engine/Private/InstancedStaticMesh.cpp:1631–1659,1705–1724`, `SplineMeshSceneProxy.cpp:192–244` | One static enumeration with virtual element builders. Compare mixed sections, unified casters, mirrored parents and live spline updates in the material, preparation and directional shadow tests. |

**Relevance and work ownership.** Add
`FPrimitiveSceneProxy::GetViewRelevance(const FSceneView&) const` returning
an Engine `FPrimitiveViewRelevance` value. Move only the five participation
bits out of `Renderer/Private/Renderers/SceneVisibility.h:96–115`.
Renderer keeps projection, prepared LOD, published build requests and
gathered batches in a separate per-view record. Use the same query for a
receiver, sky face, fitted caster view and picking view. Respect scene
visibility and pass filters. A shadow decision does not require main-view
visibility. A viewless classification query uses compact scene facts only.

- The base provider defaults to dynamic participation. Static mesh proxies
  request static participation for stable geometry. Migrate dynamic-only
  subclasses that suppress publication to declare dynamic relevance
  explicitly, including test doubles. An empty list cannot switch paths.
  Queries read immutable proxy/view facts. Keep render-thread-only provider
  access on that thread and preserve range order when joining collection.
- Replace the `Item.Dynamic` versus `UncachedMeshes` choice in
  `BuildMeshPasses`. A published build request names list revision, mesh
  index and destination pass. Consume it only for that pass, including
  separate water color and depth requests. Dynamic collection emits only
  additional geometry or explicitly delegated sections. A published
  section needing row expansion stays a published build request. It does
  not trigger full proxy collection. Preserve row order for per-row work
  and recompute per-view sort depth for ordered translucency.
- For each view and selected LOD, assign each section/pass/instance subset
  exactly once to a borrowed command, a published build or a provider.
  Cull empty subsets. Withhold a missing eligible destination and report
  it to publication. A stale packet fails the submission. Do not retry
  either through another path. UE can suppress dynamic casters after
  drawing static subjects. Durin applies exclusion to the covered subset
  so an unrelated dynamic section survives in the same cascade.

**Shared publication interface.** Keep the Engine PDI boundary and
`DrawStaticElements` override for custom providers. In
`FStaticMeshSceneProxy` promote the private element builders to protected
exported virtual functions with these target signatures.

```cpp
virtual auto GetMeshElement(uint32 LODIndex, uint32 SectionIndex, FMeshBatch& Out) const -> bool;
virtual auto GetShadowMeshElement(uint32 LODIndex, FMeshBatch& Out) const -> bool;
```

The base walks ready LODs, assigns sections, resolves material slots and
submits geometry. Derived implementations call the base and decorate both
outputs with factory bindings and stable addressing intent. Set
`bFetchInstanceCountFromScene` for eligible ISM even when empty. Never
publish an instance ID or `InstanceRuns` borrowed from the current rows.
Spline inherits render data, materials
and LOD capture and retains its own kind, bounds, uniform and deformation
resources. Check scene reference pairing and geometry notifications at
`Scene.cpp:517,545,795–815` when spline becomes a static mesh subclass.
Discard derived records tied to replaced geometry before re-enumerating.

Use the unified shadow record only if every participating section passes
the existing depth/material checks and shares compatible addressing,
deformation, raster and shadow participation. A successfully submitted
unified batch owns shadow coverage exclusively. Otherwise publish casting
sections individually. An unsupported optimization must preserve a valid
section and its fallback. A missing required resource is a publication
failure, never a successful empty section. Do not apply ISM's current
whole-LOD range test to receiver sections.

**Eligibility and identity.** Put `SupportsCachingMeshDrawCommands` at the
Renderer PDI/capture boundary because Durin's factory registry lives in
Renderer. Engine supplies stable batch facts without importing Renderer.
Compute once from the captured element, factory capability, view dependence,
addressing support and retained binding/material lifetime. Reject temporary
or externally changing bindings without a reliable invalidation owner.
Reuse the stored result in relevance and cache construction. Check pass
registration, enabled configuration and processor applicability separately.
The view can explicitly bypass a valid source for an override. Keep pending
publication distinct from unsupported work and from zero visible rows.

- Use the existing scene owner, immutable list and mesh index as source
  identity. For eligible ISM publish a bounded pair of signed mesh entries
  per logical section or unified caster, each with its own mesh index and
  existing pass mask. Preserve logical section identity. Each index/pass
  still has at most one command. Publish both signs before enabling mixed
  winding so a new sign never requires a first-use build. Expand unsupported
  sections once from their unsplit logical source. Per-view bypass of signed
  entries consumes only the matching subset. If a pass requires global row
  order, expand once in source order before sign partitioning and skip both
  signed destinations for that pass. Never expand all rows twice.
- `InstancedStaticMeshSceneProxy.cpp:43–49` computes world winding including
  the parent. Match the dense sign or nonempty run sign directly. Override
  the unconditional parent winding assignment in `Scene.cpp:413–420` for
  signed entries. Zero winding contributes no active row. Do not collapse
  opposite signs just because culling is disabled. Front-face orientation
  still affects shading. Exclude row addresses, counts and run pages from
  command and bucket identity. Preserve one persistent reference per
  populated destination even when buckets share storage.

**Instance data lifetime.** Use one resolver for cached and frame-built
sources. The producer describes primitive, explicit persistent row, scene
range or submission-owned dynamic data. Only stable primitive and range
intent enter the initial cache rollout. Keep explicit rows on the resolver
through frame builds until a stable row identity contract is proven.

1. The render thread drains scene changes and `GPUScene::UpdateCPUData`
   before freezing view inputs. New static batches precede allocation
   (`Scene.cpp:599–655`). Cache tasks capture immutable inputs and publish
   only to the same live owner, list, binding and command revision.
2. Relevance waits for publication before borrowing commands. Select LOD,
   pass and sign from one persistent revision. Carry the owner handle,
   revision and immutable subset with the packet. Do not expose mutable
   proxy row arrays to workers. Dense count, current allocation and sparse
   runs belong to the same revision (`GPUScene.cpp:172–286`).
3. In `BuildMeshPasses`, validate scene identity, handle, revision and
   removal serial before dereference or dynamic reservation. Move
   `FGPUSceneView::Bind` ahead of cached instance materialization in
   `AppendStaticCommands`. Extend `GetPersistentInstance` to consume the same
   addressing description from either path. Resolve once on the render
   thread into frame-owned `FMeshDrawInstance` data. Reserve and write fresh
   dynamic rows only through the bound `FGPUSceneDynamicContext`. Reject
   stale work before recording, including after relocation or handle reuse.
   Return distinct outcomes for resolved, empty and stale selections.
   A failed bind or partial reservation aborts the owning submission.
4. Freeze dynamic writes at upload. Instance Culling consumes the resolved
   sources after ranges are assigned. Run one policy for Forward, GBuffer
   and casters, including the direct-only backend path. Preserve ordering,
   first index, vertex offset and base instance. Decide grouping only for
   compatible valid buckets. Never merge a native range into another source.
   A visibility-disabled range may use indirect arguments. Unsupported
   compute, indirect capability or budget selects ordered direct IDs.
   Keep the direct path independent of allocating a GPU culling context.
   Route `DispatchInstanceSetup` through the same Instance Culling policy
   in both cases and remove the parallel policy in pass setup.
5. Pin run pages and borrowed commands through the last setup/recording
   reader. Join conflicting readers before mutation, on success and abort.
   `RegisterGraphUse` and `CompleteUpdate` commit only the owning recorded
   graph and matching resource generation (`GPUSceneRendering.cpp:72–103`,
   `GPUScene.cpp:710–734`). Failed uploads keep dirty state. Release dynamic
   ranges with their submission and retain GPU resources through existing
   RDG/RHI retirement. No selection survives into another family.

**Invalidation decisions.** Follow UE's separate command removal and
recache operations (`PrimitiveSceneInfo.cpp:791–821,2135–2169`). The scene
owns dirty queues, revision changes and source release. Rebuild commands
from retained batches when their enumeration and bindings are still valid.
Republish means replacing the affected batch list and retiring its old
destinations. Join readers first and release each old reference once.

| Mutation | Required action |
| --- | --- |
| View, visibility, chosen LOD, cascade bias, wireframe or picking token | Reselect or explicitly bypass. Keep stable commands. A change in LOD readiness is a resource event below. |
| Same-winding transform, bounds or numeric custom data | Update affected GPUScene rows, bounds and occlusion state as applicable. No command rebuild. |
| ISM add, delete, reorder, resize, relocation, inactive rows, parent mirror or sign change | Refresh allocation, world transforms and winding groups. Reject old packets. Select prepublished signs. Empty to nonempty reuses the same list. |
| Local winding or spline effective raster change | Rebuild affected raster commands from retained geometry. Use one raster calculation for both builders, including parent sign, spline start signs and zero or crossing scales. Preserve the current no-cull rule for changing orientation. |
| Spline deformation with unchanged raster state | Validate first. Update parameters, bounds and GPUScene together. Keep the binding and same-layout RHI uniform alive. Remove the unconditional binding clear and stale copied parameter dependency. A new RHI object, layout or geometry binding requires republication. |
| Material slot, fallback, shader map, compilation, borrowed uniform replacement or changed material eligibility | Refresh dependent inputs and republish affected lists to reevaluate unified shadows. Include users of the changed default. A pending shader is retried by its publication notification. |
| LOD readiness, layout, geometry, streams, factory or resource release | Retire affected batches and derived bindings, then republish ready geometry. Preserve unavailable-LOD selection fallback. |
| Forward/Hybrid configuration or global shader reset | Invalidate affected scene commands before relevance. Re-enumerate if batch eligibility or shadow geometry changed. A picking-only toggle changes only picking destinations. |
| Proxy replacement, removal, teardown or cancellation | Invalidate old selections and join readers. Detach releases slots, scene references and allocation ownership. Cancellation discards unpublished work without retiring unrelated live owners. |

For spline updates, compare the effective raster state and the actual RHI
binding. `RenderCore/Private/UniformBuffer.cpp:12–26` can replace the RHI
buffer while preserving the wrapper. Sequence same-layout updates after
conflicting readers. Test delayed recording, sign crossings and restoration.

**Picking identity (6).** UE resolves batch or primitive identity and also
supports factory instance IDs (`SceneHitProxyRendering.cpp:206–229,862–873`).
Durin uses request tokens. Keep the scene's generation-checked primitive
handle and component ID with the source, never in a shared bucket key.
Retire the handle on detach. The editor owns the request's target snapshot
and revalidates it after readback. Resolve tokens at pass setup using the
live source. Preserve zero for unmapped geometry and the current depth and
overlay semantics. Do not invent instance identity from a row offset.

Use a late-bound draw parameter slot shared by cached and frame-built
picking draws. Prepare ID and view-origin ranges in request storage before
recording. Bind by visible source without mutating the command or retaining
the range in persistent shader bindings. Keep incompatible overrides dynamic.
This replaces the current cached-input rejection and per-build allocation
dependency in `MeshPassProcessor.cpp:334–374` and `StaticMeshRenderer.cpp:425–437`.
Reevaluate frame-dependent map reuse on hits too. For a pick before the
first view, create the graph before gathering and run the normal graph
publication path, including its dependency. Require editor-enabled material
maps and picking settings. Exclude picking registration, shader resources
and token storage from game builds without an Engine dependency on Editor.
Test cold picks, reused maps, forced redraws, remapping and stale targets.

**Regression gates.** Apply these structural checks independently of
machine load. Stage 0B showed that merge-off draw counts and raw miss totals
encode the old path. Replace those expectations during migration, retaining
the explicit dynamic provider and independent pixel, depth and ID checks.

- In the 64-row eligible case, expect one range per active pass and view
  in Stage 3 and zero warm dynamic builds for that source in Stage 4.
  Keep the 64 Local material controls at zero warm selections and pipeline
  preparations. Require two nonempty runs for the 48-row winding control
  and 64 fresh dynamic rows alongside the separate dense source.
- Bound populated slots by the sum over ready logical sections and unified
  casters of applicable passes times raster variants (one ordinary, at most
  two signed). Distinct retained commands cannot exceed populated slots.
  At fixed geometry, growing 64 rows to 256 must not increase command
  object bytes. Equal-peak churn must plateau after reader retirement.
  After teardown, require zero outstanding source references and pinned
  run pages. Track allocator and GPUScene capacity separately.
- GPU work was already at 100% in three consecutive preflight samples on
  2026-12-26. No timing run was admitted for 0C. Repeat the 0B workloads
  twice consecutively with probes off on the pre-migration build. Compare
  per-mode median and p95 for recording, GBuffer, culling and shadow GPU
  spans separately. Record capacity and transient byte peaks for each
  transport. Reconcile differences in selected IDs and submissions before
  setting budgets. Preserve raw runs and record accepted limits here.

### Stage 1: Separate static publication from view relevance

Uses the Stage 0 inventory, structural baseline and architecture decisions.
The project owner requested this stage before exclusive timing qualification.
Keep that gate open against the original baseline.

- [x] Introduce `FPrimitiveSceneProxy::GetViewRelevance` for per-view draw,
  static, dynamic, main-pass and shadow participation. Allow simultaneous
  static and dynamic relevance. Keep pass and section cache decisions in
  Renderer. Replace the static-list switch in both visibility and caster
  gathering and the exclusive request consumer in `BuildMeshPasses`.
  Distinguish selecting a cached destination, rebuilding a published batch
  for a view, and gathering new dynamic geometry. Allow different sections
  or passes of one primitive to take different paths.
- [x] Apply the same decision to receivers, sky capture, directional shadows
  and picking. Preserve the thread restrictions of each provider and the
  ordering of parallel and render-thread collection.
- [x] Separate an intentional bypass from a missing or stale cached command.
  Preserve publication ownership of pending slots. Never silently rebuild a
  failed publication or emit both cached and dynamic copies of one source.

Exit when mixed-path fixtures show exactly the expected source coverage
per view, pass, LOD and section, including wireframe and shadow overrides.
Exercise one proxy with unchanged publication and different relevance in
two views, including both paths in one view. Require no duplicate or lost
sections and preserve Local cache hits and provider thread affinity.

#### Stage 1 implementation and verification

Compared with local UE 5.8.2 CL 56702186, `Engine/Public/PrimitiveSceneProxy.h:542`
and `Renderer/Private/SceneVisibility.cpp:1611–1631,2011–2027`. UE evaluates
static geometry before its dynamic gather branch. In
`Renderer/Private/ShadowSetup.cpp:2328–2380`, drawing a static subject can
suppress dynamic fallback. Durin keeps the shadow gate per fitted view and
allows a separate dynamic section to survive. The mixed proxy owns the
partition of sections. Renderer owns cache selection within each pass.

- The [frame preparation contract](../../../Runtime/Rendering/Pipeline/RendererFramePreparation.md)
  separates the five Engine participation flags from Renderer view work.
  Receiver and caster packets share LOD preparation, command selection and
  thread-bound collection. Bounds-only caster fixtures now explicitly
  request dynamic participation. Nonpublishing ISM remains dynamic until
  its publication stage.
- The [publication contract](../../../Runtime/Rendering/Scene/StaticMeshBatchPublication.md)
  tracks the mesh index, destination mask and command revision. A failed
  eligible lookup stays empty. A changed revision rejects a published
  rebuild. Existing removal serial checks protect borrowed commands.
- `SelectsPublishedAndGatheredSectionsIndependentlyPerView` publishes
  section 0 once. Two views finish in reverse order with the same revision.
  Both hit the static command and only the forced-LOD view gathers section 1.
  Solid and supported wireframe draws check opaque and masked counts,
  prepared primitive count, cache hits and frame builds. A shadow-disabled
  view contributes no member. An uncached shadow view requests only the
  shadow pass for section 0 and gathers section 1 on the rendering thread.

Validation on 2026-12-26 used the Stage 1 changes over `a83a7b945`.
Both Win64 Release presets built `all`. Reports under
`Build/CachedCoverage1/` are checkout-local.

- DurinEditor passed 11 targets (`editor4.xml`), covering renderer scene
  contracts and Vulkan, shadow gather and directional baseline, mesh
  preparation Vulkan and qualification, materials, sky, water surface,
  water zone and Sandbox gameplay.
- DurinGame passed `CookedWaterBodiesDemoVulkanTests` (`game2.xml`).
  The older cook failed at shader and manifest load. The current Release
  editor cooked 16 Sandbox packages into `Build/CachedCoverage1/Cook`
  using roots `/Game/Levels/WaterBodiesDemo` and
  `/Engine/Materials/DefaultMaterial`. Set `DURIN_WATER_DEMO_COOK_DIR`
  to that absolute directory for replay.

### Stage 2: Separate cached commands from live instance selection

Depends on Stage 1. Establish one addressing contract for both build paths.

- [x] Centralize batch eligibility in one `SupportsCachingMeshDrawCommands`
  rule for element count, view independence, stable resources (including
  external bindings), factory support and addressing capability. Remove
  proxy-specific copies. Keep pass registration and enablement, view
  bypass, destination availability and merging separate. Enable each addressing
  mode only when its consumer can resolve it. Preserve the one-command
  per published destination invariant.
- [x] Keep stable addressing intent in published metadata. Resolve scene
  offsets, current counts, row IDs and immutable run snapshots at the
  appropriate view or submission boundary. Reuse the GPUScene resolver.
  Distinguish persistent rows from submission-owned dynamic allocations.
- [x] Cover dense-to-sparse transitions, zero active instances, relocation,
  stale packets, cancellation and parallel recording. Pin selected data
  through the last reader. Keep bucket identity independent of current
  instance addresses and preserve original geometry offsets.

Exit when a cached fixture survives count and allocation changes without
reading stale rows or rebuilding stable commands. Direct and indirect paths
must produce the same selected instance IDs and preserve required order.
Exercise each rejection independently and verify its reason. Distinguish
an ineligible batch, disabled pass, intentional view bypass and an eligible
empty destination. An unbucketed command must still be reusable.

#### Stage 2 implementation and verification

The implementation follows UE 5.8.2 CL 56702186
`Engine/Private/PrimitiveSceneProxy.cpp:160–190` for single-element,
view-independent, factory-supported batches and the external binding
exclusion. `Renderer/Private/PrimitiveSceneInfo.cpp:142,622,1164` records
eligibility and relies on one command per destination. In
`Renderer/Private/InstanceCulling/InstanceCullingContext.cpp:1523–1531,1640–1649`,
a scene-count flag survives into submission and resolves against the current
scene owner. Durin resolves after binding the submission so the CPU direct
path and Instance Culling both receive the same immutable data.

- Renderer owns `SupportsCachingMeshDrawCommands` at the static draw
  interface. Engine owns immutable geometry and producer declarations.
  Durin uses an explicit external binding flag for resources outside
  invalidation ownership. It has no UE external texture expression set.
  The stored structural result and captured material classification feed
  the same `CanCache` query during construction and relevance. Individual
  rows and provider runs remain frame work. Pass availability, overrides,
  publication failures and state buckets remain independent.
- A signed range preserves winding through capture. A valid empty group
  contributes no request or cache miss. Stale packets fail before
  dynamic reservation. The resolver distinguishes `Empty`, `Stale` and
  `InvalidAddress`. Valid work binds once and resolves through
  `FGPUSceneView::GetPersistentInstance`. A range retains the allocation
  extent and optional shared run pages through recording. The ISM collector
  no longer supplies a representative row ID alongside a range. A native
  range keeps its own argument even when another source shares its bucket.
- `CachedRangesFollowLiveRowsAndRejectStaleViews` uses a test-only signed
  publisher. It checks structural rejection reasons, unchanged command
  pointers and revision, relocation, noncontiguous positive rows, a mirrored
  row, inactive and empty selections, stale receiver and shadow work, and
  retained runs after replacement. Production ISM publication stays in
  Stage 4. The Stage 3 transport policy remains open.
- `PersistentRunsPreserveDrawOrderWithoutDynamicAllocation` compares direct
  ID buffer bytes with the decoded indirect input order and checks direct
  fallback under a constrained budget. The contract suite also exercises
  unbucketed slots, geometry offsets, slot reuse, failed dynamic writes,
  graph cancellation and parallel recording. See the
  [publication rules](../../../Runtime/Rendering/Scene/StaticMeshBatchPublication.md)
  and [GPUScene lifetime](../../../Runtime/Rendering/Scene/GPUScene.md).

Validation on 2026-12-26 used the Stage 2 changes over `d821a82c9`.
Both Win64 Release presets built `all`. DurinEditor passed the same 11
targets listed in Stage 1 with no skips. DurinGame passed
`CookedWaterBodiesDemoVulkanTests` using the Stage 1 Sandbox cook.
Checkout-local reports are `Build/CachedCoverage2/editor5.xml` and
`Build/CachedCoverage2/game.xml`. This checks functional behavior.
Exclusive performance qualification remains open.

### Stage 3: Decouple native instance ranges from automatic merging

Depends on Stage 2. Establish range behavior before switching ISM ownership.

- [x] Remove the dependency of native range selection on
  `bEnableDynamicInstancing`. Select range support by geometry, material,
  pass and available instance transport. Cover Forward and deferred receivers
  and the corresponding shadow paths.
- [x] Give Instance Culling one submission policy for live count and run
  resolution via GPUScene, grouping, ordered IDs and indirect arguments.
  Keep GPU visibility optional. Allow indirect transport with visibility
  off when required by ranges. Preserve a direct path without compute,
  indirect support or sufficient budget. Avoid separate decisions in proxies
  and individual passes.
- [x] Keep incompatible instance streams, per-row material or ordering
  requirements and view-dependent selection on explicit fallback paths.
  Preserve the valid-bucket rule for automatic merging.

Exit when the eligible single-section, single-winding 64-row fixture uses
one native range per applicable pass with merging on or off. Verify all
64 rows, two independent views and the separate unbucketed control.
Record visibility, merging and actual transport independently. Compare
direct and indirect IDs, order, geometry offsets and output with visibility
off. Check sparse fallback and visibility-on results against the reference.

#### Stage 3 implementation and verification

Local UE 5.8.2 CL 56702186 sorts before calling Instance Culling in
`Renderer/Private/MeshDrawCommands.cpp:1168`. In
`Renderer/Private/InstanceCulling/InstanceCullingContext.cpp:1523–1537,1638–1649`,
scene counts and instance runs can request indirect draws independently
of identical-command compaction. `Renderer/Private/BasePassRendering.cpp:1512–1534`
builds separate SkyPass parameters. Durin retains its sky-first order.

- `BeginInitViews` permits native provider ranges on both scene color
  routes and their directional casters. `bEnableInstanceRanges` controls
  the provider reference path. `bEnableDynamicInstancing` controls only
  compatible command grouping, including indirect grouping. Missing
  buckets, winding groups and native ranges retain separate submissions.
- `FInstanceCullingSetup` borrows the family inputs once. Registered
  view IDs identify the receiver and each cascade. The pass supplies
  its draw set, destination and counters. GPUScene supplies the resolved
  rows. `FInstanceCullingContext::PrepareSubmission` owns grouping and
  ordered direct IDs including admission failures. `SetupDrawCommands`
  budgets the indirect arguments and selects the ID stream. The same
  setup runs without a GPU context when indirect draws are disabled
  or unavailable. Only GBuffer requests per-instance visibility.
- Forward and Sky previously shared an upload and byte offset. Sky now
  gets its own raster pass only when present. Forward and GBuffer use
  the selected receiver's parameters. ShadowDepth has per-cascade outputs.
  The scene color timing interval still includes sky. See
  [GPUScene](../../../Runtime/Rendering/Scene/GPUScene.md#instance-culling-contexts).

The 64-row single-section fixture uses one dynamic build and one native
submission per active pass, with merging on or off. These are the
visibility-off results for either merge setting. Counts come from
recorded draws. Each cell gives direct / indirect submissions.

| Transport allowed | Forward | GBuffer | ShadowDepth (lit) |
| --- | --- | --- | --- |
| Direct only | 1 / 0 | 1 / 0 | 1 / 0 |
| Indirect available | 0 / 1 | 0 / 1 | 0 / 1 |

The expanded reference still draws 64 rows. Both transports match its
color, GBuffer and shadow readbacks where applicable. With visibility
enabled GBuffer processes 64 candidates. Two views each keep one source
and argument with merging off and on. Unbucketed controls stay separate.
The sparse 48-row fixture retains two winding groups and matches expanded
output with direct fallback and GPU visibility. The shadow contract compares
ordered sparse IDs under absent and insufficient GPU resources with the
indirect input and checks nonzero first index and signed vertex offset.
Warm Local controls require no new shader selections or pipeline preparation.
Production ISM still builds dynamically until Stage 4.

Validation on 2026-12-26 used the Stage 3 changes over `31e4f7a7e`.
Both Win64 Release presets built `all`. DurinEditor passed the 11 Stage 1
targets plus `GPUSceneVulkanTests` and `GBufferQualificationTests`.
DurinGame passed `CookedWaterBodiesDemoVulkanTests` with the Stage 1
Sandbox cook. See checkout-local `Build/CachedCoverage3/editor2.xml`,
`game.xml` and `coverage.csv` (62 data rows with work counters enabled).
The Stage 0 quiet-lane performance gate remains open.

### Stage 4: Cache instanced static mesh commands

Depends on Stages 1–3. Land dense support before sparse and mixed winding.

- [x] Make `FStaticMeshSceneProxy` own one LOD, section, material and unified
  shadow enumeration for Local, ISM and spline. Provide mesh and shadow
  element customization for bindings and instance intent. Remove the empty
  ISM publication override. Publish stable
  geometry, material and factory bindings for receiver and shadow commands.
  Fetch dense counts from the current primitive. Verify empty, growing,
  shrinking and relocated allocations without republishing unchanged state.
- [x] Extend selection to sparse runs and both winding signs. Derive raster
  state from the selected winding, including mirrored parents. Select only
  nonempty variants and exclude inactive rows. Avoid multiplying commands
  by instance count or retaining the previous frame's run pages.
- [x] Validate transform and custom-data patches, material changes, LOD
  streaming, proxy replacement, visibility changes and shadow-only geometry.
  Retire obsolete variants after readers finish. Preserve masked and WPO
  behavior and ordered fallback for unsupported sections.

Exit when warmed eligible ISM views and cascades perform zero dynamic
command builds for covered sources. Demonstrate bounded storage by LOD,
section, pass and required raster variants. Verify image, depth, shadow,
instance selection and logical draw feedback against the reference path.
Verify mixed eligible and fallback sections in one LOD, with both unified
and section shadows where applicable. No ISM-specific command store or
duplicate enumeration may remain.

#### Stage 4 implementation and verification

The local UE 5.8.2 CL 56702186 comparison used
`Engine/Private/StaticMeshSceneProxy.cpp:1402,1542,1582` for shared LOD,
unified caster and section publication. ISM decorates both element builders
and requests a live count in `InstancedStaticMesh.cpp:1659,1691,1705–1724`.
Spline decorates both in `SplineMeshSceneProxy.cpp:214–236`.

- Durin's `FStaticMeshSceneProxy::EnumerateLOD` serves publication and
  explicit dynamic collection. It assigns each section a material and
  makes unified and section shadow coverage mutually exclusive. Dynamic
  extensions use a collector ID per section and row, separate from the
  persistent instance ID. Spline inherits the asset, materials, streaming
  notifications and LOD selection. Its factory still builds frame commands.
  A deformation update refreshes the copied binding through deferred
  resubmission until Stage 5 stabilizes that binding.
- Each ISM source publishes a pair of world-winding mesh indices independent
  of row count. Existing per-pass command slots and state buckets hold the
  commands. A parent mirror reselects the other sign. Empty and inactive
  groups contribute no draw. Neither current offsets nor run pages enter
  the retained batch. See the [publication contract](../../../Runtime/Rendering/Scene/StaticMeshBatchPublication.md).
- Unsupported sections, picking and the per-row reference use one request
  per logical source. Expansion follows authored order and resolves each
  stable ID against the current GPUScene after submission binding. Wireframe
  can bypass the cached raster state and still use a range. Custom dynamic
  providers continue to supply fresh rows.

The single-section fixture populated two commands per applicable pass.
The counter measures command objects only (448 bytes per pass here).
It excludes bucket storage, binding allocations and GPUScene data.
The following counts are per pass for warmed GBuffer and ShadowDepth.

| Fixture | Hits | Dynamic builds | Native draws | GBuffer visibility candidates when enabled |
| --- | ---: | ---: | ---: | ---: |
| Dense 64 rows | 1 | 0 | 1 | 64 |
| Sparse 48 active rows, both signs | 2 | 0 | 2 | 48 |
| Dense plus 64 fresh dynamic rows | 1 | 64 | 65 | 128 |

Forward also selected one warm dense command. Merge and transport controls
preserved the reference readbacks. Warm dense and sparse families recorded
zero shader selections and pipeline preparations. The first dense family
prepared six destinations across Forward, GBuffer and depth.

`CachedRangesFollowLiveRowsAndRejectStaleViews` now uses the production
proxy. Four mixed sections retain eight signed entries with one ordered
translucent fallback. Four compatible opaque sections retain eight receiver
entries and two unified depth entries. The test checks slot exclusivity,
allocation movement, inactive and empty rows, pinned old runs, parent
mirroring, proxy replacement, visibility reuse, material invalidation and
LOD removal and restoration. The material and shadow suites cover numeric
edits, masked and WPO output, independent views and cascades.

Validation on 2026-12-26 covered the Stage 4 changes over `88def4c9d`
including the test-only Vulkan submission synchronization fix in `f3c02794e`.
Both Win64 Release presets built `all`. DurinEditor passed all 17 targets
with no skips (the Stage 3 set plus `SplineTests`, `MaterialShaderReloadTests`,
`MaterialRuntimeTests` and `RendererResourceReloadVulkanTests`). DurinGame
passed `CookedWaterBodiesDemoVulkanTests` using the Stage 1 Sandbox cook.
Local evidence under `Build/CachedCoverage4/` includes `editor4.xml`,
`game.xml`, `reload2.xml` for the isolated resource reload rerun and
`coverage.csv` with 62 diagnostic rows. The Stage 0 quiet-lane gate remains open.

### Stage 5: Cache spline mesh commands and narrow invalidation

Depends on Stages 1–2 and the shared publication work in Stage 4.

- [x] Derive `FSplineMeshSceneProxy` from `FStaticMeshSceneProxy` and reuse
  shared publication with spline bindings. Completed in Stage 4.
- [x] Enable factory caching only for stable resources.
  Use the same orientation and culling decision for cached and dynamic builds.
- [x] Update deformation parameters, bounds and GPUScene data coherently.
  Keep stable bindings alive across ordinary deformation. Invalidate affected
  commands on binding replacement or a raster-state transition, including
  sign changes, zero scale and orientation changes along the spline.
- [x] Exercise receiver, shadow, material reload, LOD changes, delayed
  recording and removal. Preserve dynamic fallback for unsupported overrides.

Exit when repeated deformation with unchanged bindings and raster state
causes no command rebuild. Verify transitions against the dynamic reference
for culling, winding, bounds, silhouettes and shadows.
Trace all three proxies through one publication implementation. Require
matching LOD and section coverage and no duplicate shadow emission.

#### Stage 5 implementation and verification

Local UE 5.8.2 CL 56702186 enables command caching in
`Engine/Private/Components/SplineMeshComponent.cpp:157–189`. Its proxy
updates packed instance data or a loose uniform in
`Engine/Private/SplineMeshSceneProxy.cpp:82–108` and folds start-scale
parity into both mesh paths at lines 200 and 211. Durin uses a multi-frame
uniform for deformation and GPUScene for bounds and primitive data. It
also keeps its existing no-cull policy at zero or across a scale crossing.

- Local, ISM and Spline enter `FStaticMeshSceneProxy::EnumerateLOD`.
  The Spline factory qualifies the published binding itself. Each capture
  holds the exact RHI uniform and copies the current raster decision.
  Ordered RHI uploads carry the parameter bytes. Workers never read mutable
  proxy values or query a uniform wrapper for a later generation.
- `ComputeDeformationRaster` classifies shader precision scales for the
  component and proxy. Both command builders use `MeshRasterOptions`.
  A changed front face or cull policy invalidates that primitive's commands
  while retaining the batch list. PSO collection already covers both front
  faces. Only a cull policy change needs a new deformation PSO request.
  Component readiness transitions retain the normal proxy creation policy.
- Parameters and bounds update together after validation. Stable deformation
  keeps the list, command revision and uniform. A new RHI buffer or changed
  geometry requires publication. Material invalidation also republishes
  affected lists because the unified shadow decision may change.

`SplineCommandsFollowRasterAndRetainTheirUniformAcrossDeformation` compares
one section with an explicit dynamic spline in the same view configuration.
Solid GBuffer and ShadowDepth each selected one command with zero frame
builds. The reference built one per pass. Color, depth and shadow readbacks
matched through narrowing, mirroring, a zero endpoint, crossing and
restoration. Deformation changed both depth and shadow coverage. The test
also checks material invalidation, LOD removal and restoration, replacement
of the underlying uniform and delayed command construction after removal.
The detached result cannot publish. The mirror suite independently checks
Forward, normals and parent winding against transformed Local geometry.

Wireframe selected a dynamic Forward receiver and a cached caster. The
test reads `Scene.Depth` directly because Forward has no GBuffer callback.
Component tests verify PSO request reuse and refresh. The scene membership
test rejects non-finite scale without changing bounds or accepted data.

Validation on 2026-12-26 over `6026502a1` built `all` for both Win64 Release
presets. DurinEditor passed the Stage 4 set plus `MeshPSOPrecacheVulkanTests`
and `EditorGridVulkanTests` with no skips. Of 19 targets, 18 passed in
`Build/CachedCoverage5/editor.xml`. After the wireframe readback correction,
the remaining `StaticMeshRenderPreparationVulkanTests` passed in
`Build/CachedCoverage5/spline3.xml`. DurinGame passed
`CookedWaterBodiesDemoVulkanTests` with the Stage 1 Sandbox cook
(`Build/CachedCoverage5/game.xml`). Stage 0 timing qualification remains open.

### Stage 6: Cache eligible editor hit-proxy commands

Depends on Stages 1–2 and the Stage 0 identity decision. Validate range
transport and migrated ISM and spline selection after Stages 3–5.

- [x] Give stable primitive or batch identity an explicit owner and retirement
  point. Resolve request-local IDs without retaining transient uniform ranges
  or stale editor objects in a scene command.
- [x] Enable cached picking for eligible static geometry. Preserve selection
  filters, masked surfaces, instance identity where supported, request-specific
  overrides, material-dependent refresh and genuinely dynamic overlays.
- [x] Test repeated picks, changed mappings, ID reuse, hidden and removed
  primitives, multiple views and scene teardown. Check editor and game
  consumers when shared declarations or build dependencies change.

Exit when repeated eligible picks reuse commands and return the expected
current IDs. A stale request must never select a replacement object.

#### Stage 6 implementation and verification

UE 5.8 `SceneHitProxyRendering.cpp:206–230,862–889,962,1007–1010` resolves
mesh or primitive IDs, supports per-instance selection and registers cached
hit-proxy passes. Durin registers the editor pass for cached commands and
keeps the existing component-level contract. ISM preserves native ranges.
The scene retires its generation-checked source on detach. The viewport
owns weak targets per map and revalidates membership and component identity
on readback. Shared commands own neither targets nor tokens.

A cold pick schedules graph publication before relevance. Cached and
dynamic geometry use the same reflected late uniform slot. After Instance
Culling sets up direct draws without cross-source merging, the request
resolves each visible component to a uniform range. Missing mappings write
zero and depth. Recording borrows the range. Each pick checks material view
usage and current texture references. Overlays remain request geometry.
A picking-only setting change rebuilds just that pass. Compact index changes
transfer unaffected command references without releasing their pipelines.

The diagnostic run in `Build/CachedCoverage6/pick2-trace.log` recorded 50
HitProxy cached selections and one intentional dynamic provider. Vulkan
coverage checks cold and repeated picking, same-frame remapping and token
reuse, unmapped occlusion, hidden and removed geometry, ISM, spline,
time-dependent masking, overlays and map lifetime after teardown. Viewport
tests cover independent maps and stale targets. The two-LOD toggle test
checks that disabling picking releases only two entries and re-enabling it
keeps the original Forward command.

Validation on 2026-12-26 over `80cab2afd` built `all` for both Win64 Release
presets. DurinEditor passed all 20 targets (the Stage 5 set plus
`ViewportTests`) in `Build/CachedCoverage6/editor3.xml`. DurinGame passed
`CookedWaterBodiesDemoVulkanTests` with the Stage 1 Sandbox cook in
`Build/CachedCoverage6/game.xml`. Neither run skipped a target. The picking
shader entry strings matched only the Editor renderer DLL. Stage 0 timing
qualification remains open.

### Stage 7: Audit UE alignment and qualify the migration

Depends on Stages 1–6. Compare the final revision with the UE references
and Stage 0 matrix.

- [x] Audit the four Stage 0C mappings against final types, call sites and
  lifetimes. Verify proxy relevance, one batch eligibility rule, shared
  static publication and one Instance Culling submission policy. Require
  evidence for each boundary before closing the migration.
- [x] Trace each migrated and retained dynamic path. Record source locations,
  ownership, fallback reasons, invalidation triggers and evidence for each
  remaining UE difference. Remove duplicate builders, obsolete routing flags
  and temporary probes. Preserve an independent correctness reference in tests.
- [x] Repeat matched workloads. Require zero warm dynamic builds for eligible
  sources, correct cache retirement, stable storage under equal-peak churn,
  exact source and instance coverage, expected submission counts and visual
  parity. Investigate threshold violations and document their disposition.
  Report CPU costs separately from GPU timings and memory.
- [x] Reconcile the owning runtime and editor contracts as each change lands.
- [ ] Complete the Stage 0 exclusive measurements and budget review.
  Close this plan only after recording final test results, measurements,
  accepted differences and any follow-up ownership in Current Status.

#### Stage 7 architecture audit

Reviewed the Stage 0C references again against local UE 5.8.2 CL 56702186
and the working tree over `13dfa0b38`. Paths below are relative to the
runtime Engine and Renderer modules. The Stage 0A matrix describes historical
behavior. The following decisions supersede its migration gaps.

| Boundary and UE reference | Final ownership and evidence |
| --- | --- |
| Relevance, `SceneVisibility.cpp:1611–1631,2011–2035` and `ShadowSetup.cpp:2328–2380` | Engine `StaticMeshSceneProxy.h::GetViewRelevance` and the base proxy answer independent participation bits. Renderer `SceneVisibility.cpp::PrepareMeshWork`, `SelectMeshWork` and `FShadowCasterPacket::AddPrimitive` carry per-view LOD and collection policy. Thread-bound collection consumes the same record. Both publication and dynamic collection can contribute. Stage 1 mixed-view and shadow tests remain in the regression set. |
| Eligibility, `PrimitiveSceneProxy.cpp:160–193` and `PrimitiveSceneInfo.cpp:142,622–664` | Renderer `Scene.cpp::AddStaticMeshes` stores one `SupportsCachingMeshDrawCommands` result. Durin additionally requires a stable geometry record, matching binding and persistent address. `StaticMeshRenderer.cpp::Build` resolves material-dependent row requirements once. Publication and selection share `FStaticMeshBatchRelevance::CanCache`. Empty eligible destinations wait for publication. Legal direct storage does not require a bucket. The range and bucket fixtures exercise these cases. |
| Publication, `StaticMeshSceneProxy.cpp:1402`, `InstancedStaticMesh.cpp:1716–1724`, `SplineMeshSceneProxy.cpp:226–244` | Engine `StaticMeshSceneProxy.cpp::EnumerateLOD` calls the same virtual section and shadow builders for static and dynamic providers. ISM publishes winding variants. Spline binds the retained deformation resource. Renderer owns pass slots, borrowed draws and stale-work rejection. Mixed-section, unified-caster, spline deformation and mirror readbacks cover the split. |
| Submission, `InstanceCullingContext.cpp:1453,1523–1537,1638–1689` | Renderer `InstanceCulling.cpp::SetupPass` admits a family context. `PrepareSubmission` handles direct IDs and delegates GPU groups to `SetupDrawCommands`. `MeshDrawCommandInstancing.cpp::DispatchInstanceSetup` orders this after pass setup for every route. Generation records a source index only. The GPUScene suite checks offsets, indirect arguments, fallback ordering and source coverage. |

**Retained differences and invalidation.**

- `MeshGeometryRecord.cpp::SupportsSceneInstanceRangeFor` supplies one rule
  to dynamic ISM and static publication. Unsupported geometry, sorted
  translucency and water use ordered rows. `bEnableInstanceRanges` retains
  an independent per-row reference for tests. Wireframe, unsupported passes
  and uncached batches build from published sections. View-only providers,
  transient shader data and editor overlays stay dynamic. Changing a view
  or request token never republishes the source.
- `SceneVisibility.cpp::GatherAuxiliaryView` takes the publication task for
  both sky capture and picking. Both use direct IDs and preserve native
  ranges. A second-world sky capture places the camera inside only the
  second instance and checks irradiance. Durin keeps separate sky streams,
  GBuffer-only GPU visibility and ordered fallback for capability or budget
  failures. The two-stage helper for synthetic draws lives in test support.
- `HitProxyRenderer.cpp::FHitProxyDrawBindings` uses the component-level
  map lifetime recorded in Stage 6. UE per-instance selection would require
  an Editor target contract. Row positions cannot provide that identity.
  `RendererModule.cpp` invalidates picking separately. The Stage 0C
  invalidation table remains authoritative for geometry, material and
  factory replacement. GPUScene row edits and compatible spline updates
  retain command references. Renderer owns these lifetime rules.
- `CachedRangesFollowLiveRowsAndRejectStaleViews` alternates 64 and 256
  mixed-winding rows twice, forces four material rebuilds and streams the
  LOD out and in. It compares the set of live command addresses at every
  step, checks reader and snapshot retirement with weak references, removes
  the primitive and resets scene storage under zero-reference assertions.
  This bounds command slots independently of GPUScene buffer capacity.
- The temporary selection trace was removed after recording
  `Build/CachedCoverage7/probe-full.log` and `trace-full.log` on
  `13dfa0b38`. Existing opt-in family work counters serve material,
  directional shadow and cooked workload tests. Keep them off for timing.

#### Stage 7 workload results

On 2026-12-26 the Win64 Release DurinEditor material case from Stage 0B
ran separately with counts and with timestamps. Evidence is under
`Build/CachedCoverage7/`. `final.csv` matches all 62 rows of `pass.csv`
before cleanup byte for byte. Each active pass of the warm 64-row ISM
selected one cached source with one submission. The sparse winding case
selected two for 48 active rows. All 64 Local controls hit their slots.
These families recorded zero dynamic builds, shader selections and
pipeline preparations. The dynamic control added 64 builds for 128
instances alongside the cached range. The Unlit shadow control stayed
empty. Direct and indirect controls kept the same coverage. Two signed
commands for the single-section fixture occupied 448 command-object bytes
per populated pass, excluding allocations behind the objects.

With Tracy, counts and tracing disabled, the same fixture ran twice on
the Stage 0B host with 30 warm-ups and 120 samples per group. Both
`scene3.csv` and `scene4.csv` contain 18 complete groups. Each additional
`familyN.csv` contains 120 two-eye submissions with one source and one
indirect draw per eye. Mode 0 now explicitly requests the per-row reference.
Modes 1 and 2 enable ranges with GPU visibility off and on respectively.
The old merge-off control also expanded rows. These modes cannot isolate
the cost of automatic merging. The table shows median / nearest-rank p95
in microseconds for `multi-view` view 0. See `summary.csv` for all groups.

| Run / mode | CPU family recording | GPU GBuffer | GPU culling | GPU shadow |
| --- | ---: | ---: | ---: | ---: |
| 3 / 0 | 751.4 / 1276.3 | 13.0 / 14.5 | 5.7 / 6.5 | 20.2 / 123.5 |
| 3 / 1 | 506.8 / 727.0 | 9.6 / 10.9 | 5.7 / 6.4 | 17.2 / 110.6 |
| 3 / 2 | 501.8 / 720.1 | 9.6 / 11.0 | 5.7 / 6.4 | 17.0 / 110.6 |
| 4 / 0 | 729.1 / 1336.1 | 13.9 / 14.9 | 6.4 / 6.9 | 22.1 / 22.9 |
| 4 / 1 | 460.1 / 802.0 | 10.6 / 11.5 | 6.3 / 6.9 | 18.6 / 19.7 |
| 4 / 2 | 459.6 / 785.4 | 10.7 / 11.6 | 6.4 / 6.8 | 18.5 / 19.7 |

Both runs match Stage 0B by group for receiver and shadow submission
counts and reported memory. Peaks in bytes were 315,392 GPUScene GPU,
172,224 CPU mirror, 1,108 transient culling and 50,331,648 shadow targets.
The shadow-heavy control recorded 128 versus two caster draws. Each run
reported 120 attribute updates. No structural threshold failed.

**Timing remains diagnostic.** The display-active RTX 3090 reported 15%
and 8% GPU load before the runs. In run 3, shadow times above 80 µs in
the displayed group occurred at samples 0–7 in all three modes. Run 4
had none. No samples were removed. Stable submission counts do not explain
the spike. Repeat both revisions on an exclusive GPU before attributing
latency changes or approving budgets.

Final validation built `all` for Win64 Release DurinEditor and DurinGame.
All 20 Stage 6 Editor targets passed in `editorFinal.xml`. The cooked
Game target passed in `game.xml` using the Stage 1 Sandbox cook. No target
was skipped. The material case also passed in `counts.xml`, `run3.xml`
and `run4.xml`.

## Validation and handoff

Follow the [build workflow](../../../Agents/BuildAndRun.md),
[test selection and reuse policy](../../../Agents/Testing.md#choose-execution)
and [documentation workflow](../../../Agents/Documentation.md). Select affected
targets at each stage. Preserve passing evidence for unchanged inputs.

| Risk | Starting coverage |
| --- | --- |
| Relevance, cache lookup, stale work, ownership and bucket boundaries | `RendererSceneContractTests`, `RendererSceneVulkanTests` |
| Static preparation, LOD, spline state, shader invalidation and picking | `StaticMeshRenderPreparationVulkanTests`, `MaterialShaderReloadTests` and affected editor picking consumers |
| Native ranges, dynamic rows, visibility and material data | `GPUSceneVulkanTests`, `MaterialRenderingVulkanTests`, especially `StableInstancesMatchDynamicMaterialsAcrossPassesAndGPUGrouping` |
| Cascades, raster variants and independent passes | `DirectionalShadowBaselineVulkanTests` and affected GBuffer, water and editor regression targets |

Adjust tests that assume dynamic construction, fixed old draw counts or
an exclusive relevance path. Retain checks for pixels, IDs, ordering,
resource lifetime and failure handling. Keep raw samples under the ignored
`Build/` tree or in CI artifacts. Update the [publication contract](../../../Runtime/Rendering/Scene/StaticMeshBatchPublication.md#static-command-relevance),
[instance contract](../../../Runtime/Rendering/Scene/GPUScene.md#cpu-dynamic-instancing)
and [frame contract](../../../Runtime/Rendering/Pipeline/RendererFramePreparation.md#required-recording-and-invalidation-contracts)
with their implementations.

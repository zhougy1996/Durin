# UE Static Mesh Command Selection Plan

Summary: Qualify static command reuse, split-view and water costs and preserve historical receiver evidence.

Last reviewed: 2026-12-30

Status: Archived
Completed: 2026-12-30

## Current Status

View ownership superseded the original selection path and covered split
views, water, reload and hit proxies. The owner withdrew the separate water
and reload profiles, frozen budgets and final evidence reconciliation.
No replacement timing result is claimed.

### Historical status and scope

Unchecked items below record work withdrawn at closure.

Implementation moved to frame flow on 2026-12-23 and then to
[view ownership](UE58RendererViewOwnership.md) on 2026-12-28.
This plan remains active for qualification only. The original design, ordering,
switches and preparation structures below describe earlier revisions. They
impose no implementation requirements on the replacement. Do not revive
removed probes or preparation paths to reproduce a baseline.

The view ownership plan covers changed Metal paths, hit proxies, split views,
reload, water and mixed-provider correctness. This plan retains Stage 4
water recording attribution and Stage 5 reload profiling, frozen performance
budgets and evidence reconciliation. Close only after matching receipts or
an explicit disposition of each outstanding gate.

### Prior implementation

[UE Texture Samplers and Material Uniform Updates](UETextureSamplersAndMaterialUniformUpdates.md)
owns default resource borrowing, sampler ownership and texture-driven
Uniform recaching. The Stage 2 proxy results below describe the baseline
before that migration. P5 retains command selection and reuse coverage.

[Mesh Draw Command Resource Ownership](MeshDrawCommandResourceOwnership.md)
owns the transition from retained buffer address checks to stable compatible
bindings. Follow its [test decisions](MeshDrawCommandResourceOwnership.md#which-old-tests-define-the-new-contract)
for ordered material updates and stale binding rejection.

The direct migration supersedes the original consumer switch gate. Stage 2
now borrows finalized scene commands after uniform preparation. Stage 3 uses the
same path for directional cascades. The former comparison modes and
command-local section cache have been removed. The Stage 2 follow-up uses
a pass mask and ranked indices to skip pipeline description construction
on hits. Receivers and cascades now collect material requests while
computing relevance. Earlier switches and packet descriptions document historical
experiments only.

The [P1 producer](SceneStaticMeshCommandPublication.md#stage-4-qualify-the-producer-and-hand-off-to-relevance)
publishes LOD section ranges, GPUScene demand
and a compact command array per primitive. P3 supplies pass inputs.
P4 selects mesh indices during relevance. P5 ranks variants in scene storage
by mesh pass. Preserve
the [split-view case](UE58VisibilityAndInitViews.md#stage-6-qualification-2026-12-19)
when measuring the remaining per-view capture and binding costs.
The late lookup below describes the intermediate implementation.

Source review at `3384ede11` found water depth and shading recording from
prepared mesh passes. The comparison switches are gone. A smaller selection
trace remains. [Shadow preparation](ShadowPreparationOptimization.md#stage-2-reduce-command-hit-validation-and-batch-materialization)
owns the shared-caster proof. Stage 2 receiver implementation and Win64
qualification are complete. One platform check remains open for Metal MRT
readback on macOS. Stage 3 has adopted common lookup. Stage 4 timing remains open.
At `1c47fdbfc`, warmup and interactive rendering use the same family entry.
Water depth and shading use independent pass admission under the
[GBuffer contract](../../../Runtime/Rendering/Pipeline/GBuffer.md). The Win64
Stage 4 correctness checks below passed, including the dynamic path.

Stages 0 and 1 are complete. See the [Release baseline and budgets](#release-baseline-and-budgets),
[UE comparison](#ue-58-contract-comparison) and [selection evidence](#stage-1-validation).
Stage 2 now uses a fixed five-target GBuffer and reversed-Z scene depth.
Each eligible mesh publishes at most one command per pass. The Metal headless test
still needs a macOS run. Stage 4 retains the water-specific image and update checks. The original water demo Debug editor capture
`2.tracy` (SHA-256
`08429DA159A953E52332B28F08BF337A7E641DB18B07BE898557E2A7D1766236`)
has no GPU zones. Use the new work counts to assess redundant preparation
and keep end-to-end performance qualification separate.

## Goal

Evaluate the replacement using applicable controls below. Keep timing and
memory comparisons separate from structural acceptance. Document unavailable
or obsolete measurements and the reason for each change of metric.

## Selected design

Historical reference only. [View ownership](UE58RendererViewOwnership.md#selected-design)
governs current implementation and removal of earlier storage assumptions.

Use UE 5.8 `Engine/Source/Runtime/Renderer/Private` as a behavioral reference.
Keep Durin's existing scene storage, processor registrations and pass owners.

| Reference | Durin decision |
| --- | --- |
| `PrimitiveSceneInfo.cpp` and `RendererScene.cpp` | Publish registered static pass commands on scene updates. Invalidate affected sources before slot reuse. |
| `StaticMeshBatch.cpp` and `SceneVisibility.cpp` | Give `FStaticMeshBatchRelevance` a pass-indexed equivalent of `GetStaticMeshCommandInfoIndex`. Use the responsibility of `FDrawCommandRelevancePacket::AddCommandsForMesh` to separate retained selections from frame builds. |
| `ShadowSetup.cpp` | Share selection with the equivalent of `FProjectedShadowInfo::AddCachedMeshDrawCommandsForPass`. Keep caster admission, LOD, instance ranges and bias per cascade. |
| `SingleLayerWaterRendering.cpp` | Select eligible depth and shading commands independently. Supply current scene textures through pass parameters and resolve binding locations before recording. |

The logical plan carries only frame-local source and selection facts. Use the
current submitted list identity, mesh index and pass. Resolve the selection
against the owning primitive before borrowing a
command. Keep independent source metadata even when state buckets are shared.
Preserve the [cache read phase](../../../Runtime/Rendering/Scene/GPUScene.md#cpu-dynamic-instancing)
before compaction through recording. Complete permitted cache writes before
that phase and release readers on success and failure. Never retain RDG handles
in scene commands.

## Stage 0 findings

### Identity and invalidation

Use `FStaticMeshBatchRelevance::CommandInfosMask` and its packed command indices.
Select by source handle, current list identity, submitted mesh index and
`EMeshPipelinePass`. Carry the candidate's existing source info
identity in frame-local resolution storage. A numeric slot alone is unsafe.
Keep the logical plan free of resource owners. No second index table is needed.

| Dependency | Existing writer and invalidation | Required check on consumption |
| --- | --- | --- |
| Owner, list, LOD, input | `FPrimitiveSceneInfo::AddStaticMeshes` retires old commands before replacing the list. Geometry notifications and instance replacement rebuild it. Detach drops the owner's entries. | Resolve the live scene handle and compare the current list, selected index, geometry owner and input. Keep provider-only batches on their existing path. |
| Entry and bucket | `FCachedMeshDrawCommandStorage::Publish` replaces source info even at the same slot. `RemoveEntry` invalidates the old info before index reuse. Buckets can outlive individual sources. | Match the current info and storage, reject retired indices and enter `BeginRecording` after publication. A shared canonical command cannot establish source validity. |
| Pipeline and route | `SetTransform` invalidates validity and winding changes. `SetPreparationSettings_GameThread` flags a full update for Forward or Hybrid changes. `GetCachedMeshDrawCommands` resets changed generations. | Apply these updates before selection. Use the published input and pass variant. Route receiver wireframe to frame construction. Skip absent eligible variants. |
| Material and shaders | `UpdateMaterialBinding`, proxy shader map, properties, compiling state, stable-depth changes and RHI release invalidate affected sources through deferred updates or scene references. | Keep current program readiness and ordered material updates. Recheck source identity after a resubmission. |
| Uniform and collection resources | Compatible material edits preserve the logical uniform buffer. Layout changes or explicit teardown can replace it. Collections bind separately. | Validate the current binding before recording. Preserve same-buffer updates, collection ranges and current texture targets. |
| Per-view data | GPUScene, view and pass preparation supply instance IDs, lighting, texture views and cascade bias. | Validate current scene membership and ranges. Rebind per submission and preserve the non-GPUScene primitive uniform path. |

### Admission and retries

| Observation | Resource check and interactive draw |
| --- | --- |
| Processor rejects this pass | Omit only the rejected pass. Determine this from relevance independently of slot presence. |
| Eligible matching slot | Validate the source and current resources. Warmup submits the same draw as interactive rendering. Command admission cannot certify native completion. |
| Missing ordinary variant | Skip that pass for cacheable meshes. Scene and material updates drive republication. |
| Stale selection | Discard it and re-resolve against the current source. Reject a removed source. Fail recording on invalid retained metadata and release readers before mutation. |
| Dynamic or view-only provider | Build frame-local commands without publishing scene entries. |
| Pending shader or native PSO | Keep the request pending. Shader publication invalidates affected static lists and the pipeline owner polls accepted PSOs. Interactive admission keeps only ready draws. |
| Terminal resource error or exhaustion | Propagate the existing typed failure through the owning batch. Do not retry as a cache miss or mark the request ready. |

### Work-count probe

Use `DURIN_MESH_WORK_COUNTS=1` in a separate non-Shipping run. Per-family
`MeshWork` records include static receiver captures, resolved section arrays
and calls to the full material selector. The counters include non-shadow
auxiliary submissions. Isolate the intended view. A shared array counts
once when created. Two water passes can hit the same source. Neither the
number of hits nor the number of arrays measures native draw calls.

`DURIN_MESH_SELECTION_TRACE=1` still emits `receiver`, `cascade`, `groups`,
`static_publish`, `static_hit` and `dynamic_build`. Pass numbers follow
`EMeshPipelinePass`. The older check/bind and validation events below
belong to historical builds. A dynamic build can be an intentional provider
request. Do not infer static misses from it. Disable both probes for timing.

### UE 5.8 contract comparison

Inspected local UE 5.8.2 CL 56702186 under `D:/Programs/UE_5.8/Engine/Source/Runtime`.
Paths below are relative to `Renderer/Private` unless noted. P5 can adopt
the selection order. The following differences explain why copying only
the lookup branch would change output.

UE `StaticMeshBatch.cpp:73` counts present passes below the requested
pass. Durin `SceneInfo.h` uses population count over the lower variant
bits. Both address a compact array. The remaining difference is where
the renderer consumes that index. Durin `SceneVisibility.cpp` emits
references. `StaticMeshRenderPreparation.cpp` still calls
`GetAdmittedStaticBatch` and `ResolveCollectedStaticMeshView_RenderThread`
before `StaticMeshRenderer.cpp::QueueDrawPasses_RenderThread` selects
the command. UE selects inside relevance.

| Contract | UE behavior | Durin constraint and route to alignment |
| --- | --- | --- |
| Publication and ownership | `SceneVisibility.cpp:3826,4504` orders relevance after cache publication. `PrimitiveSceneInfo.cpp:791` retires an owner's entries and decrements shared bucket references. | Already aligned. Keep the prerequisite, live owner and list checks and the recording lifetime. A shared bucket can survive the source that first published it. Reuse the packed index rather than adding a per-view ownership table. |
| Cache eligibility | `Engine/Private/PrimitiveSceneProxy.cpp:160–193` checks element count, view dependence and factory capability. | The static draw interface records the single-element and factory decision. Durin has no separate view-dependent arguments flag. An opt-in factory must guarantee stable arguments. Spline still resolves deformation and winding during frame preparation. The current publisher only builds local transforms. |
| Missing pass | `FDrawCommandRelevancePacket::AddCommandsForMesh` in `SceneVisibility.cpp:1286–1323` queues a dynamic build when caching is ineligible. In the eligible branch a negative index adds no draw. | Check eligibility before lookup. Omit absent commands and reject stale sources. Only ineligible work takes the frame path. |
| Variant policy | UE ranks commands by pass. `MeshDrawCommands.cpp:827` applies view overrides for reverse culling, two-sided rendering and depth access. | Durin ranks by pass alone. Scene depth is reversed-Z and the GBuffer has five targets. Mirrored winding remains independent. |
| Source versus frame data | UE reads the cached command or state bucket directly at relevance. `Engine/Private/Materials/MaterialRenderProxy.cpp:606` updates an existing uniform buffer when reusable. | The selector needs the live owner, list, index, pass and binding. The caller still derives pass policy from prepared sections and compares the proxy and submitted buffer after ordered uniform updates. Stage 2 must supply these inputs without reconstructing each hit. |
| Pipeline readiness | `MeshPassProcessor.cpp:56,1291` makes skipping draws during active PSO precaching conditional and defaults it off. | Durin warmup submits an ordinary family and reports pending CPU work through its preparation scope. Native PSO completion belongs to RHI submission. A command hit cannot certify native PSO completion. |
| Water and shadows | `SingleLayerWaterRendering.cpp:1247,1999` consumes separate depth and shading passes. `ShadowSetup.cpp:1264` selects cached commands for shadow passes. | Keep independent pass eligibility. Share the source lookup without retaining scene textures, per-view instance IDs or cascade bias in the cached command. P6 owns projection reuse. |

The avoidable work is the dependency of selection on already reconstructed
draw descriptions. No backend limitation requires that ordering. The checks
for source validity, layout, frame bindings and readiness survive the move.

### Diagnostic evidence

The tested inputs are base `87415a8ea` plus the Stage 0 probe changes in
this commit. Logs, reports and derived counts are under `Build/MeshSelection/`
in the worker checkout. Each Debug Editor selection below ran directly as a
native Vulkan test with tracing enabled. The editor application was not run.

| Test and evidence stem | Observed work |
| --- | --- |
| `WaterZoneVulkanTests`, `SharedTilesMatchWorldQueriesAtFixedTime` | 16 resource checks and 16 binds. Each water pass had 151 hits and 10 misses in checks. Each had 161 section requests, 161 static hits, 161 validated sources and 16 pass binding allocations in binds. |
| `WaterSurfaceRenderingVulkanTests`, `SingleLayerWaterSnapshotsAndKeepsNearestDepth` | Each water pass had 24 section requests, 24 hits and 24 validated sources during binding. |
| `StaticMeshRenderPreparationVulkanTests`, `CachedCommandsInvalidateResourceChangesAndReuseNumericUpdates` | Forward provider binds had 20 hits, 6 misses and 26 validated sources. Counting validations as lookup hits would hide the misses. |

All three passed. See each stem's `.raw.log`, `.raw.csv` and `.xml`.
`DWaterZoneTileComponent::CreateSceneProxy` uses `FWaterTileSceneProxy`, a
static mesh proxy with wave lanes in instance custom data and shadow casting
disabled. The tile fixture exercises both retained water passes. For Stage 2,
compare bind to bind, preserve validated source counts and eliminate repeated
static resolution on warm hits. Do not combine preparation and draw totals.

The Debug Game `CookedWaterBodiesDemoVulkanTests` qualification passed
`LoadsAndDrawsTheSandboxWaterBodies` with the same trace. The Sandbox Game
receipt and command-line Cook selected `/Game/Levels/WaterBodiesDemo` and
`/Engine/Materials/DefaultMaterial` (16 packages, zero failures). Set
`DURIN_WATER_DEMO_COOK_DIR` to the absolute `Build/MeshSelection/Cook` path.
In the 257x257 offscreen captures each water pass had 387 hits and 15 misses
during checks. During binding each had 402 section requests, 402 static hits,
zero misses and 402 validated sources. A request can reuse a section within a
submission. These counts do not measure pipeline creation or GPU execution.
Use the test name as the evidence stem. Its multiple LOD, time and readback
cases are correctness coverage, separate from a fixed-camera timing run.

For the fixed camera use the same test with `DURIN_WATER_DEMO_TIMINGS=1`,
`DURIN_TEST_KEEP_WORK=1` and selection tracing disabled. After the initial
capture the test reuses one target and the same ForceLOD0 view at 0.75 s.
It measures render-thread wall time inside `RenderViewFamily_RenderThread`
without capture or readback. The Debug Game smoke passed and produced 120
nonzero samples after 30 warm-up frames in `waterTiming.csv` (median 9.18 ms,
P95 13.66 ms). The separate trace run repeated the counts above with timing
disabled. Neither run represents full editor frame time.

Release Editor native tests used MSVC 14.44.35207, Tracy off, probes off,
GTX 1060 6GB, driver 582.66 and Vulkan 1.4.312. Concurrent desktop GPU
clients prevent timing qualification. The following diagnostic ranges span
three runs with 30 warm-up and 120 measured frames per configuration.

| Fixture | Median range (us) | P95 range (us) | Evidence |
| --- | --- | --- | --- |
| 1920x1080 three-cascade shadow resource preparation, 128 overlapping primitives | 355.6–362.3 | 417.1–559.1 | `run1-overlap.csv` through `run3-overlap.csv`, 384 hits and zero misses in each final observation |
| Same measurement, five boxes | 45.4–55.3 | 82.1–109.9 | `run1-boxes.csv` through `run3-boxes.csv`, 10 hits and zero misses |
| Mixed static/spline logical preparation, 64 primitives | 659.0–667.1 | 808.6–902.2 | `control.csv` contains 360 raw samples, peak owned capacity 83,808 bytes |

The shadow runs selected `FDirectionalShadowBaselineVulkanTests.ProfilesF*`.
The mixed control selected `RecordsMixedGeometryPreparationBaseline`.
All passed. Keep the test work with `DURIN_TEST_KEEP_WORK=1`. Copy the
printed CSV paths and the CTest log and XML after each run. The two shadow
fixtures write separate directories after teardown. All 1,440 samples
were checked for unique cascade/sample pairs within each file. Recomputed
logical and three-cascade resource medians and P95s matched `final1.raw.log`
through `final3.raw.log` using sorted indices 60 and 113. These observations
cannot establish a regression threshold or a speedup.

The same offscreen Game test passed on `3538d8607` with
`Win64-Release-DurinGame`, Tracy disabled and 16 packages cooked against
the Release Sandbox receipt. `release-trace.raw.log` reproduced the Debug
counts for both water passes. Three separate untraced runs produced 360
samples in `release-1.csv` through `release-3.csv` with matching XML and
logs. Median/P95 in microseconds were 500.05/660.5, 496.6/662.6 and
487.1/620.4. Other GPU clients were active during preflight. Use these
as diagnostic references only.

### Release baseline and budgets

2026-12-19, base `2e3cfb25a`. Stage 0 adds opt-in counters only. No
selection, admission or rendering behavior changed. Win64 Release
DurinGame and DurinEditor, RTX 3090, driver 616.64, Vulkan 1.4.351,
threaded RHI, two scheduler workers, default mesh scheduling and one
test job. Both builds verified `DURIN_WITH_TRACY=0`. No validation
override. The operator confirmed exclusive use. Final pre-run GPU
samples ranged from 5 to 21%. Both preset caches returned to AUTO.

Local evidence under `Build/P5S0/` includes `measure.ps1`, `verify.ps1`,
`repeat.ps1`, `stats.py`, `final.py`, all CSVs, per-launch GPU snapshots,
CTest logs and XML. Retain work with `DURIN_TEST_KEEP_WORK=1`. Runs 1–3
precede the counter extension. Runs 4–6 repeat the measurements with
the extension compiled and both count and trace probes disabled.

- Game used `SandboxGameReceipt`, Release Sandbox Cook roots
  `/Game/Levels/WaterBodiesDemo` and `/Engine/Materials/DefaultMaterial`.
  All 16 packages succeeded. Point `DURIN_WATER_DEMO_COOK_DIR` at
  `Build/P5S0/Cooked` and set `DURIN_WATER_DEMO_TIMINGS=1` for
  `CookedWaterBodiesDemoVulkanTests`. The 257 × 257 ForceLOD0 camera at
  0.75 s measures the render-thread family call without readback.
- Editor used `DirectionalShadowBaselineVulkanTests` filtered to
  `FDirectionalShadowBaselineVulkanTests.ProfilesF*`. Preserve both layouts.
  The table uses the 1920 × 1080 three-cascade rows for five boxes and
  128 overlapping quads. Submission includes the end-frame submission.
- Editor `StaticMeshRenderPreparationQualificationTests` filtered to
  `*.RecordsMixedGeometryPreparationBaseline` runs three blocks in one
  process. `mixedFinal-samples.csv` covers 32 static and 32 spline inputs,
  including 128 opaque, 64 masked and 64 translucent draws. Peak reported
  container capacity was 90,096 bytes.

Each run uses 30 warm-ups and 120 samples. Values are median/p95 in µs,
using the average of the central pair and nearest-rank p95. Spread is
maximum minus minimum across runs. Rows have different scopes.

| CPU scope | Run 4 | Run 5 | Run 6 | Spread |
| --- | ---: | ---: | ---: | ---: |
| Water family | 351.80/516.80 | 339.55/545.30 | 351.85/506.80 | 12.30/38.50 |
| Boxes submission | 457.65/652.10 | 449.25/579.00 | 458.00/629.50 | 8.75/73.10 |
| Boxes logical shadow | 34.80/47.40 | 34.65/46.80 | 35.50/47.80 | 0.85/1.00 |
| Boxes shadow resources | 3.80/5.50 | 3.30/4.90 | 3.40/5.00 | 0.50/0.60 |
| Overlap submission | 5693.05/6438.30 | 5658.85/6267.20 | 5800.20/6593.10 | 141.35/325.90 |
| Overlap logical shadow | 712.40/1152.20 | 323.20/1077.60 | 651.65/1049.60 | 389.20/102.60 |
| Overlap shadow resources | 89.80/122.50 | 43.45/152.90 | 83.20/130.00 | 46.35/30.40 |
| Mixed preparation | 305.45/350.90 | 299.85/398.50 | 298.60/367.20 | 6.85/47.60 |

Runs 1–3 already showed a 560.65 µs spread in overlap logical medians.
The repeated spread rules out treating that phase as a stable pass/fail
signal. Use the submission interval for its CPU budget. Also retain the
[P4 split-view control](UE58VisibilityAndInitViews.md#release-results)
at the same production revision. Its three warm InitViews medians ranged
from 9656.65 to 11056.50 µs. Reproduce both views for final comparisons.

#### Work-count acceptance

In `waterCounts-CTest.log`, every fixed-camera frame 32–151 had 15
receiver captures, 15 section arrays, zero full material selections,
30 static hits and zero dynamic builds, shader selections or binding
builds. The initial cold sample had 15 full material selections.
`counts-CTest.log` separately traced 624 hits each for shading and depth
across the entire test. Do not combine these totals with the timing loop.
`shadowCounts-CTest.log` uses 512 quads by fixture design. Warm three-cascade
families recorded 512 receiver captures and arrays, 2048 family hits and
zero dynamic builds. The boxes recorded 5 captures, 5 arrays and 15 hits.

For eligible warmed receivers reduce both captures and arrays by 100%
to zero. Keep full material selections, dynamic builds, shader selections
and binding builds at zero on the all-hit path. Preserve pass membership,
current uniform updates and source validity. On mixed inputs attribute
provider builds separately. Zero missing or duplicate draws are permitted.
These are work targets for Stage 2. Full material selection is already
absent in the measured warm water path.

#### CPU comparison rules

Freeze these project-local budgets before changing selection. Collect
at least three alternating matched pairs using the final protocol below.
Recompute the reference spread per metric in the same window.

1. Target at least 5% lower water family median and 5% lower warm static
   InitViews median on the P4 1024-quad control. Require the paired
   reduction to exceed the reference spread in at least two of three
   pairs for each claimed improvement.
2. Guard water, boxes and overlap submission, mixed preparation, and
   static and split-view InitViews. Investigate median increases above
   5% or p95 increases above 10% in two pairs. Repeat noisy comparisons
   before deciding. A repeated overrun beyond reference spread blocks
   acceptance until resolved. If spread masks an overrun, collect more
   pairs and report the result as inconclusive until resolved.
3. Check scene publication, recording and RHI replay for displaced work.
   GPU duration remains diagnostic. The baseline alone establishes no gain.

Verification with probes off passed 215 cases across
`RendererSceneContractTests`, `StaticMeshRenderPreparationVulkanTests`,
`StaticMeshRenderPreparationQualificationTests`,
`DirectionalShadowBaselineVulkanTests`, `WaterSurfaceRenderingVulkanTests`
and `WaterZoneVulkanTests` (`verify.xml`, `DURIN_OCCLUSION_CSV` set).
Game and the focused Editor runs passed separately.

## Implementation Stages

### Stage 0: Establish validity rules and baseline

Entry requires only the current implementation. Resolve these questions before
removing any consumer checks.

- [x] Trace `MakeKey`, `FindEntry`, `Publish`, source retirement and all writers of
  pipeline, material and input identity. Record which publisher invalidates each
  dependency, how stale list or slot reuse is rejected and which checks must
  remain. Choose the smallest representation using existing command slots.
- [x] Define how relevance distinguishes an ineligible pass, a missing variant,
  a stale source, pending shader or PSO work and a terminal error. Map each to
  [load preparation](../../../Runtime/Rendering/Pipeline/LoadPreparation.md) and
  interactive admission, including partial success and retry ownership.
- [x] Instrument eligible draws, selected and validated hits, fallback reasons,
  section resolves, material group work, command builds and allocations by
  pass and view. Separate dynamic work and frame bindings from static work.
  Identify the actual water provider and coverage. Include an eligible static
  fixture if the demo uses dynamic geometry.
- [x] Record baseline fixtures, raw evidence, run variance and numerical
  improvement and regression budgets before changing behavior. Close this
  stage when the dependency matrix, expected counters and budgets are recorded.

### Stage 1: Select commands by source and variant

Comparison depends on the Stage 0 identity audit and count probes.
Historical comparison runs below precede the direct Stage 2 migration.

Decision for the Stage 1 closeout. Follow UE 5.8's factory capability and
single-element publication rule. Remove concrete binding RTTI gates and the
copied variant mask that expanded exclusions into fake hits. Resolve selected
LOD indices behind the publication dependency. Rank the requested variant
once against live scene metadata when pass policy and layout are known.
The Stage 2 follow-up supersedes cold-slot frame builds. Keep uniform
and PSO validation. Stage 2 owns bypassing prepared sections on hits.

- [x] Add a Renderer-private relevance lookup independent of resolved pipelines
  and material buffers. Reuse the scene's command indices. Preserve the full
  identity checks at publication and in diagnostic comparisons.
- [x] Consolidate static slot reads after independent comparison. Route receiver,
  water and cascade decisions through the shared storage selector.
  Preserve scene-owned retries and separate provider build requests.
- [x] Compare opt-in pipeline reuse with the default path on the same build.
  Keep the ordered uniform update, PSO requests and full command lookup.
  Reject retired sources, foreign storage and generation changes.
- [x] Compare GBuffer reuse and direct static entry validation with the
  reference lookup. The original four/five-target comparison preceded the
  fixed layout in Stage 2. Enforce
  Clear Coat requirements and recheck the exact submitted material range.
- [x] Reuse a live source without searching the variant list a second time.
  Check stale, foreign and republished entries and verify the fallback counts.
- [x] Remove `CandidateSources`, `TraceCandidate` and the parallel selected-command map.
- [x] Close gaps in producer invalidation before trusting early hits. Exercise
  list replacement with the same numeric index, removal of one shared bucket
  owner, LOD readiness, mirrored winding, vertex input, shader, buffer, layout,
  route and generation changes. Verify same-layout numeric and texture target
  updates retain identity and expose current values.
- [x] Compare source, variant and draw membership against recorded reference
  outcomes across multiple views, reversed depth and both original GBuffer layouts.
  Reject stale selections before dereference, including failed frames.

#### Stage 1 validation

Win64 Release Editor on `cf5eec445` plus the Stage 1 changes, Tracy off,
2026-12-19. See `Build/P5S1Final.xml`, `Build/P5S1Inline.xml`,
`Build/P5S1Counts.xml` and the matching `-CTest.log` files. All 389 cases
across 15 threaded targets passed. Inline RHI and mesh preparation passed
16 cases across static preparation and GBuffer. Two counter cases passed.

- Static preparation checked factory opt-in, mismatched inputs and lists,
  same-index replacement, LOD readiness, mirrored draws, shader and buffer
  replacement, generation reset and abandoned publication. The two-view
  fixture consumed LOD 0 in reverse view order with inline and parallel
  visibility. Forward and reversed depth selected distinct slots. The
  per-LOD matrix checked both GBuffer layouts, Forward and ShadowDepth.
- Scene and GPUScene contracts exercised shared-bucket removal and stale
  scene handles. Material Vulkan tests checked current values and retained
  buffer, slot and revision across compatible edits. Material runtime,
  compile lifecycle, shader reload, resource reload, PSO, water, collection,
  GBuffer and Road viewport tests covered the affected consumers.
- All 604 ordered `MeshWork` lines matched `Build/P5S0/shadowCounts-CTest.log`.
  The 512-quad warm frames kept 1024 or 2048 hits and zero frame builds.
  They still captured 512 receiver batches and allocated 512 section arrays.
  These counts establish parity. Timing and the warm bypass remain open.

#### Read-only comparison evidence

Tested base `275ebe961` with this stage's code. The comparison derives the
variant from the pass processor description, draw state and view layout
without reading the resolved pipeline or uniform. The first comparison ran
next to the existing lookup only when tracing. A candidate carries source metadata,
never authorization to draw. `candidate_rejected` means the old lookup
rejected an occupied slot. `candidate_mismatch` means an existing hit did
not select the same source. Keep the two search implementations independent
until parity is established, then consolidate the slot search.

Release Game repeated the cooked demo with Tracy and timing disabled and
`DURIN_MESH_SELECTION_TRACE=1`. Both water passes matched all 402
binding hits and 387 check hits each, and agreed on 15 absent slots each.
See `Build/MeshSelection/comparison-trace.raw.log` and its XML and CSV.
The timing runs above precede this code and make no claim about a speedup.

Win64 Release Editor native tests passed without launching the application.
The 188 scene contracts and focused Vulkan cases covered source lookup,
material invalidation, family packing, split views, mirrored winding, resource
replacement, nearest water depth and the five-box shadow fixture. The
case `ClassifiesResolvedSectionsAndRecomputesPerViewFacts` directly checks
independent section indices, depth variants, four and five color attachments,
foreign storage, stale list identity and republishing into the same index.
Changing only the binding key demonstrates why a matching candidate can
still require rejection. See `selection.raw.log`, `parity-*.raw.log` and
matching XML under the same evidence directory.

Across both presets, 6,075 traced static hits matched the source info and
40 misses had no candidate. No mismatch or rejected candidate occurred in
those traces. This tests slots reached by the existing consumer only. The
dynamic provider checks, synthetic binding rejection and tests with no
static draws do not count as additional static matches.

#### Comparison before section resolution

On top of `f86317cd3`, trace receiver, water depth and cascade candidates
before resolving the section. For an isolated GBuffer pass requested on a
Forward receiver, sample before the additional GBuffer pipeline lookup.
Keep only source info in the resolved view and clear it on reuse. Count a
missing observation separately as `candidate_unobserved`. The existing
consumer still validates the current pipeline, input and material resources.

Release repeated the fixtures above, including the 188 scene contracts,
and added hidden LOD and route changes, shared preparation invalidation
and material collection snapshots. The classification test now rejects a
different vertex binding and verifies generation reset retires the held
source. The material publication contract now checks that explicit buffer
recreation retires only dependent commands and value invalidation preserves
them. All 200 tests passed offscreen across both presets.

The `Build/MeshSelection/early-*.raw.log` runs matched 4,497 static hits
and found 10 absent slots. In `earlyGame-trace.raw.log` each cooked water
pass matched 789 hits with 15 absent slots and 402 validated sources.
Per pass and run, all static hits matched and all misses lacked a candidate.
No mismatch, rejected candidate or missing observation was recorded.
These comparisons cover only draws reaching the current lookup. Keep the
remaining Stage 1 gates open for implicit buffer replacement and recovery
after a failed frame. No section or material work was skipped in this run.

#### Common selection entry point

After the independent comparison on `43fbb1f50`, both reads use
`FindStaticEntry` for ownership, list, index and variant validation. The
comparison now tests timing and variant derivation with a shared slot reader.
Durin returns a storage slot where UE returns a primitive-local info index.
Keep that distinction private to the storage. The per-view packet classifies
hits, provider builds and static publication retries. Reuse statistics live
on the existing resolved record. Selection still follows material updates.

The original classification fixture published two scalar representations
through one expression cache. Different retained Vulkan buffers led to a miss
and republication. The old pass then failed to begin recording and the new
pass recorded successfully. These observations describe the original update
policy. Resource ownership Stage 2 now checks a retained scalar hit, explicit
teardown and a larger constant layout. Current selection rejects a mismatched
binding before adding it to the pass. Retry succeeds after republication.
End-to-end failure recovery with early consumption still needs coverage.

Release repeated all 200 cases above with tracing enabled. The 12 reports
and raw logs are under `Build/MeshSelection/packet-*` and `packetGame-trace.*`.
All 6,075 static hits matched, all 40 misses lacked a candidate and no
observation was missing. Compared with the `early*` runs, the only change
in per-pass event totals was one extra Forward publication in the expanded
classification test. Both water passes retained 789 matches and 15 misses each.

#### Pipeline reuse experiment

The historical experiment compared an opt-in early lookup, ordinary
resolution and disabled persistence. Those modes have been retired.
The first experiment used existing retained local mesh eligibility
checks and excluded GBuffer. Verify current source and storage, generation,
input, pass description, declaration, factory, layout and shader map identity.
Hold the immutable pipeline independently of the slot. Keep processor
eligibility, material readiness, native PSO requests, surface preparation,
ordered group updates and the final full command lookup in both modes.

With `DURIN_MESH_SELECTION_TRACE=1`, `section` counts requests. After
submission-local reuse, non-GBuffer requests entering section preparation
report `retained_pipeline` or `section_fallback`. These count path choices
before readiness checks. They do not measure PSO creation or draw success.
Compare their sum with the reference fallback count and compare all other
pass totals separately. A section context hit can serve multiple cascades.

The initial pointer-only declaration check reused 39 of 789 hits in each
cooked water pass (`retainGame-trace.raw.log`). In `layoutGame-trace.raw.log`
the other 750 had distinct RHI declarations with equal elements. Use the
same `MatchesVertexDeclaration` function in both paths and still check
the exact collected input for the source. `equivalent_declaration` counts
equal layouts at distinct addresses during early lookup.

On base `b1b941521` with this experiment, the same Release selection
passed in both modes (200 cases each, no editor launch). Compare the 12
paired XML reports and logs in `Build/MeshSelection/` with stems
`shared-*` and `sharedGame-trace` against `reference-*` and
`referenceGame-trace`. The classification case also checks changed
stride, missing declaration, foreign storage, retirement and generation.
For each fixture and pass, the two path counts summed to the default
fallback count. All other event totals except the declaration probe
matched, including 6,075 static hits and 40 misses per run.

The opt-in path selected 2,341 retained pipelines. In the cooked demo
each water pass chose 789 retained pipelines and 15 fallbacks from 804
requests. Of those 789, 750 used equivalent declarations. The five-box
shadow fixture had 2,265 section requests, 301 retained choices and one
fallback after submission-local reuse. These are work counts. The trial
does not qualify timing, bypass material group preparation or establish
full command admission before section preparation.

#### Direct static lookup and GBuffer

On base `473ac0573`, use the same non-shipping switch to select GBuffer
pipelines at the final view layout, including an isolated pass on Forward
receivers. Check the same local geometry, factory layout, material identity,
declaration, device attachment limit and Clear Coat requirement. Keep
native precache failure visible to the caller. A missing candidate takes
the existing GBuffer resolution path.

In the per-view packet, `static_direct` visits the current static slot
without constructing an owning `FKey`. Compare with `static_key` in the
default run. Both validate the current input, pipeline identity, uniform
expression cache and submitted buffer or representation. Scene publication
and provider lookups still use keys. Both modes skip the payload comparison
for an up-to-date representation, still check collection targets and visit
the requested material passes once when preparing missing uniforms.

Release repeated the preceding selection plus
`FEditorGridVulkanTests.GBufferTargetsCreateAndRecreateAcrossInvalidation`
without starting the editor. All 201 cases passed per mode. The 13 paired
reports and traces under `Build/MeshSelection/` use `direct-*` and
`directGame-trace` versus `keyed-*` and `keyedGame-trace`. All 6,115
per-view static key builds became direct lookups (6,075 hits, 40 misses).
GBuffer chose 1,745 retained pipelines and resolved 6,817 of the original
8,562 requests. Across passes the trial chose 4,086 retained pipelines.
In each cooked water pass, 804 direct lookups yielded 789 hits and 15 misses.
After accounting for pipeline and lookup path probes, every per-pass total
matched. The 12 preceding default traces also matched after excluding the
new key counter. These checks cover work counts and fixture assertions.
That revision still searched the current slot after group updates.

#### Retaining the selected source

The resolved pass now holds its pipeline, source info and optional validated
command in one entry. The source survives prepare-only checks. The command
is consumed by the visitor and selected again for binding. An empty provider
build result must still fail validation. A section context hit shares only
its pipeline and keeps the current primitive's source.

After group updates the early packet checks storage, live list, source info
identity, the specific mesh relevance and pass variant. Relevance addresses
are compared only while entries are live. Scene resubmission retires entries
before resizing the array. Invalid owners, lists or indices and missing
collected bindings return a miss before lookup. For eligible draws, a
missing or retired source or a different location triggers
`static_reselect` and the normal variant search. Binding
mismatches on a current entry still miss. The source alone never authorizes
drawing.

Win64 Release on base `c162daf5f` passed 202 tests per mode across 13
paired reports in `Build/MeshSelection` (`source-*`, `lookup-*`,
`sourceGameFresh-trace` and `lookupGameFresh-trace`). The fresh water Cook
produced 16 packages. Each water pass recorded 789 hits and 15 misses per
mode. The untraced early water run also passed (`untracedSource`).

Outside the classification fixture, early selection matched all 6,075
static hits and had 40 absent candidates that missed before variant search.
No draw repeated the search. The classification fixture exercised eight
searches per mode through direct calls, including stale and mismatched
sources. These counters establish lookup behavior only. Timing remains open.

#### Material update context

UE 5.8 collects changed material interfaces in `MaterialShared.h` and can
refresh affected draw lists in `MaterialShared.cpp`. Its render proxy
requires coordinated render-state updates when replacing uniform buffers.
Durin's `FMaterialUpdateContext` registers explicit interface roots and
queries loaded dependencies once. Parent-first publications carry shader
map, properties, parameters and compilation state. The render command
resolves current scene membership. Each scene receives its proxies in one
call to `FScene::UpdateStaticDrawListsForMaterials` before buffer release.
The existing primitive dirty queue handles later rebuilds.

- [x] Verify parent and instance batching, detach and stable
  parameter edits. Preserve independent RHI release and submitted ranges.
- [x] Verify explicit registration, independent scopes, default recreation,
  component reregistration and retained uniform updates across compatible edits and recreation.
Stage 5 retains the editor traversal profile alongside the other performance
measurements. It measures update cost independently of selection correctness.

The explicit implementation on base `7716caabf` passed the Win64 Release
`all` build and 341 test executions. Reports under `Build/MeshSelection` include `uectx-*`
for material runtime, compile shutdown, renderer scene contracts, static
mesh classification, nearest water depth and both cooked Game paths using
`SourceCook`. Use `uefinal-*` for compile lifecycle, shader reload and
the object query cache qualification case.
The inactive backend left render states attached. Duplicate roots and a
shared child produced one publication per interface. An exclusive buffer
kept its identity while a retained range preserved the old publication.

The cancellation test again observed a zero replacement ID. Its worker
barrier used a wait that could activate standby workers. Both cancellation
fixtures now disable compensation only inside their blocking tasks.
All 41 lifecycle tests and three isolated repetitions passed. The reload
fixture still logs a busy texture service for `WaterSurfaceDetailNormal`,
also present in the earlier run. Neither cooked Game run logged that error.

The earlier implicit implementation on base `40d34a3ee` passed 104 Win64
Release material runtime tests, 41
compile lifecycle tests, shader reload, compile shutdown and 189 renderer
scene tests. A parent depth policy edit changed both configured proxies
and advanced the scene revision once. Nested updates advanced it once.
The scalar edit and detached proxy update left it unchanged. The early
static mesh classification and nearest water depth cases also passed.
Both default and early Release Game paths passed the cooked water demo
with tracing off, reusing the 16 packages in `Build/MeshSelection/SourceCook`.
Reports are under `Build/MeshSelection/ctx2-*`. On the first lifecycle
run the shared cancellation test observed a zero replacement ID. The
full rerun and three isolated runs passed without changes to the compiler
or lifecycle test. The cause remains unconfirmed.

### Stage 2: Consume retained receiver commands

Depth decision (2026-12-19). Follow UE 5.8 CameraStackTypes.cpp,
RHIDefinitions.h and StaticMeshBatch.cpp. All camera projections map near
to one and far to zero. Remove the view switch, secondary cache slots and
depth permutations from precaching. Keep mirroring independent. Directional
shadow maps own their forward projection, depth test and clear independently
of scene depth, as in ShadowDepthRendering.cpp. Retain Durin's strict
shadow comparison pending a separate shadow bias and equality review.

- [x] Migrate view construction, clears, comparisons, visibility, history,
  debug rendering, shader consumers and tests to fixed reversed scene depth.
- [x] Rank command entries by pass alone. Verify three common commands per
  opaque LOD and remove the redundant PSO variants. Keep shadow coverage.

Win64 Release Editor, 2026-12-19, base d0b9d4fbf, Tracy off. The all
build and all 24 threaded test targets passed (Build/P5Z.xml). The two
views share a command slot. A typical opaque LOD now has three commands
instead of five. Mesh PSO collection still covers both windings and
optional wireframe. Tests include scene and shadow depth readback, near
clipping, occlusion history, contact shadows, water, clouds, editor picking
and material reconstruction. The occlusion reduction now writes one minimum
float per 16×16 tile instead of a minimum/maximum pair. These checks do not
establish a frame-time improvement or complete the warm-hit bypass.

Win64 Release Game passed CookedWaterBodiesDemoVulkanTests (Build/P5ZGame.xml)
after rebuilding SandboxGameReceipt and cooking all 16 packages into
Build/P5ZCook with no cache hits.

Remove layout discovery from receiver preparation. UE 5.8
`RenderCore/Private/GBufferInfo.cpp:330–392` reserves GBufferD in the
traditional desktop layout independently of visible materials. Use the
same five color targets for precache and rendering. Preserve Durin's
existing output order. Per the revised scope, drop the four-target layout
entirely. Disable hybrid rendering on devices below five targets while
leaving forward rendering available. The macOS Metal limit
of four was hard-coded in capability publication, pipeline creation and
render pass encoding. Use the RHI limit of eight as in UE's Metal backend
and check the fifth output in the Metal headless fixture.
The fifth RGBA8 attachment costs four bytes per pixel on capable devices.

- [x] Replace per-view layout selection and mixed-layout family tracking
  with one five-target layout. Check writer load actions and byte accounting.
- [x] Remove the layout bit from static commands and PSO enumeration.
  Verify one command per eligible pass,
  ClearCoat and ordinary rendering, and the five-target capability boundary.

Metal creation, encoding and fifth-target readback in both execution modes
were recorded in `2ca325e4a:Documentation/Plans/UE58RendererFrameFlow.md` under Stage 7.

Win64 Release Editor on `3a7c34619` plus the fixed-layout changes,
2026-12-19, Tracy off. All 417 cases in 16 threaded targets passed
(`Build/P5Layout.xml`). Inline RHI and mesh preparation passed 33 cases
in static preparation, GBuffer, material rendering and mesh PSO precache
(`Build/P5LayoutInline.xml`). Matching `-CTest.log` files contain the
telemetry. Tracy configuration was restored to AUTO.

The split-view fixture checked shared MRT4 identity and first-writer
clear versus subsequent load in both camera orders. Before the reversed-Z migration the ordinary opaque
LOD fixture published five commands instead of seven. The component
precache fixture with wireframe support collects 22 pipelines instead of
30. At 1920×1080 the GBuffer records occupy 33,177,600 bytes, an increase
of 8,294,400 bytes for formerly default-only views. SceneColor and depth
are separate. No frame-time improvement is inferred from these counts.
The capability predicate was tested at four, five and eight targets.
This Windows run did not exercise Metal or a four-target device.

The direct migration covers ordinary solid local static meshes. The
Stage 1 source and pass checks remain in the submission path.

The initial 2026-12-16 migration selected retained bindings before
pipeline resolution and validated source indices after uniform updates.
The direct borrowing follow-up below supersedes that two-step contract.
Scene cache acquisition checks the
resource generation before selection. Teardown releases the scene cache.
No per-section epoch or cross-device survival contract is required.

The [InitViews receipt](UE58VisibilityAndInitViews.md#stage-0-static-command-follow-up-2026-12-16)
covers all 720 static samples and a mixed control. The initial migration at
`5b5dd3ec9` passed 234 cases. Its uninstrumented
Win64 Release Editor build covered renderer scene contracts,
static mesh preparation, renderer resource reload, water surface and zone,
editor grid, and three directional shadow cases (high overlap, five boxes
and ready main-view occlusion). The source validation tests cover a wrong
mesh, incompatible pipeline, retired list and replaced material buffer.
The water pass ordering test checks that only the depth pass keeps its
selected source when the shading pass requires a frame build. Metal and
full image qualification remain unverified.

The 2026-12-16 index follow-up on `36107152b` uses UE 5.8
`StaticMeshBatch.cpp` and `SceneVisibility.cpp` as references. Durin ranks
published passes by counting lower set bits. The subsequent layout and
depth changes removed the two additional slot dimensions. Pipeline descriptions remain part of command
construction. Only misses need processor batch construction during selection.

Three instrumented Win64 Release Editor Vulkan runs used 512 static meshes.
The render thread counted `DescribeMeshDraw` calls in the base, GBuffer
and directional shadow processors inside InitViews, plus admitted receiver
and shadow hits. Each run recorded 120 measured families per configuration
after the first family and 30 warmups. All 720 measured families had zero
description calls, 512 receiver hits and either 512 or 1,536 shadow hits.
The first family exercised all three counters. These are work counts only.
Local evidence under `Build/IndexVerify/` includes `sample1–3` CSV, CTest,
XML, `run.ps1`, `probe.py`, `test.patch` and `verify.py`.

The subsequent sky capture check exposed a stale generation rejection
after device-resource invalidation. A capture may precede main scene
update. It now acquires scene storage once before preparing its six faces.
Removing the whole-view rejection also removes the coordinator dependency
from `FStaticMeshRenderer`. Both unmodified sky integration cases passed.
The count sample predates this lifecycle fix. Its main-view selection and
publication paths are unchanged and the fixture never invalidates resources.

The final uninstrumented Win64 Release Editor run passed 237 cases across
renderer scene contracts, static mesh preparation, sky, resource reload,
water surface and zone, editor grid, and the same three shadow cases.
`StaticCommandMaskRanksOnlyPublishedVariants` covers out-of-order publication,
missing slots, replacement, fixed-depth passes and independent water depth.

The 2026-12-16 borrowing follow-up on `ed75a1056` follows UE 5.8
`SceneVisibility.cpp` for direct and state-bucket commands. Finish uniform
updates before looking up the published variant. Check the submitted input
and material buffer there, then pass the immutable command pointer directly
to the visible pass. Only a miss constructs shader bindings. The scene
keeps command storage stable through the last parallel recording join.
No per-view owner or second source lookup is needed.

The same 237 Win64 Release Editor cases passed without instrumentation.
Coverage includes borrowed pointer identity, pipeline ownership counts,
list replacement with index reuse and material buffer replacement.
Three Vulkan runs repeated the 512-mesh count experiment above. All 720
measured families had zero description calls, 512 receiver hits and 512
or 1,536 shadow hits. A temporary assertion checked the cached pipeline's
owner count immediately before and after each visible command insertion.
It stayed unchanged. Local evidence is in `Build/BorrowVerify/`. This
measures work and retained ownership, not elapsed time.

The [group request measurements](UE58VisibilityAndInitViews.md#stage-0-material-group-follow-up-2026-12-16)
compare the combined traversal against `d9e71be74`. Like UE 5.8
`FRelevancePacket::ComputeRelevance`, the renderer produces dependent work
while deciding passes. Durin still resolves requested uniform groups in
order before borrowing scene commands. A bad collection rejects all draws
in that group during binding. Other groups remain eligible. All 239 stock
Win64 Release Editor cases passed, including the previous 237 and two
scene import tests. Collection tests check attempted, successful and
rejected counts for one and two draws sharing a failed group.

- [x] Mark material groups while computing pass masks. Account for successes
  during binding and remove per-failure scans of the draw list.
- [x] Borrow finalized scene commands for receivers and directional cascades
  without copying `FMeshPassShaderBindings` or retaining a pipeline per hit.
- [x] Rank the submitted mesh's published variants with a mask and population
  count. Return the source and borrowed command together. Keep draw state
  validation in command construction and live slot checks at submission.
- [x] Split retained selections from dynamic build requests after relevance.
  Resolve current ownership and frame bindings without reconstructing
  `Record.Pipelines` and `SelectedCachedCommands` for validated hits. Preserve
  resolved indices, final admission, instance mapping and culling.
- [x] Move selection ahead of shader and layout resolution in pass preparation. Keep
  variant derivation private and pass frame bindings to recording separately.
  Remove `MakeKey` from the eligible static hit path only after proving current
  input, program and exact submission buffer identity without resolving a PSO.
- [x] Share readiness checks between real-draw warmup and interactive paths.
  Preserve native PSO completion, current uniform updates and GPUScene upload
  ordering. Test cold, pending, failed, retried and warm submissions. Verify that shader
  publication restores previously unavailable commands.
- [x] In a warmed all-hit fixture require zero per-hit section pipeline
  resolutions, static material binding rebuilds and dynamic command builds.
  Verify mixed hits and misses, wireframe, spline, instanced and dynamic
  providers against the reference for draw membership, pixels and failures.

- [x] For an eligible warm receiver, verify zero batch recaptures, resolved
  section allocations and full material resolutions. Select after visibility,
  LOD and pass policy. Validate publication identity and instance mapping
  before borrowing. Route dynamic or unsupported variants through explicit
  build requests and retain missing-resource failure and recovery behavior.
  Remove migrated intermediate arrays and late lookup together.

#### Stage 2 receiver verification (2026-12-19)

Win64 Release on 1a15c7f30 plus the receiver changes, Tracy off. See
[frame preparation](../../../Runtime/Rendering/Pipeline/RendererFramePreparation.md)
and [static publication](../../../Runtime/Rendering/Scene/StaticMeshBatchPublication.md).
The selected segment now uses the cached description and current proxy values.
The receiver no longer materializes a batch, a resolved batch slot or a
section array on this path. Only misses advance the resolved batch cursor.
Material groups are assigned once in final draw order by live proxy identity.
A mixed four-section test expires the second input and verifies exactly one
capture and one resolved batch, identical draw descriptions, section order,
material groups and translucent depth. The all-hit repeat has neither allocation.

UE 5.8 SceneVisibility.cpp lines 1269–1323 reads command indices during
relevance. Durin can still be publishing commands at that point. Collection
uses immutable section facts, then the family joins publication before reading
slots. After uniform updates and GPUScene mapping validation there is one
selection per requested pass and no second lookup during recording. The
renderer rejects retired lists. The follow-up below supersedes the original dynamic
repair of missing slots. Wireframe, splines and dynamic providers keep
their frame paths. Shadow admission still captures batches independently.

The old prepare-only interface has been removed. SceneViewWarmup.h calls
RenderViewFamily_RenderThread with disposable history and reports pending CPU
dependencies. UE defaults r.SkipDrawOnPSOPrecaching to zero. Durin also leaves
native completion to the recorded RHI dependency. No CPU wait was added.
Resource creation and reload tests cover pending dependencies, failure,
retry and generation changes. Mesh tests cover cold shader publication,
replacement, mirrored and spline images, provider geometry and wireframe.

The work-count probe checks each measured frame. The 512-quad fixture
checks 120 frames per shadow configuration after 30 warmups. Single-map
and three-cascade families had 1,024 and 2,048 hits respectively. Receiver
captures and section arrays fell from 512 each to zero. The remaining 512
captures belong to shadow admission. Release SandboxGameReceipt and the
matching Editor host cooked 16 packages in Build/P5S2Cook. With
DURIN_MESH_WORK_COUNTS=1 and DURIN_WATER_DEMO_TIMINGS=1 the cooked water
fixture checked 120 measured frames after 30 warmups. All had 30 hits and
zero receiver captures and arrays, down from 15 each. Neither fixture ran
full receiver material selection, pipeline preparation, shader selection,
binding construction or dynamic builds in the measured frames. See
Build/P5S2Game.xml and Build/P5S2Game-CTest.log. These are work counts.
Stage 5 owns paired timings.

The Release Editor all build passed. All 20 threaded targets in
Build/P5S2All.xml passed. StaticMeshRenderPreparationVulkanTests,
WaterSurfaceRenderingVulkanTests and DirectionalShadowBaselineVulkanTests
also passed with the work probe enabled under both forced tasks with
threaded RHI and inline preparation with inline RHI. Reports and full logs
are Build/P5S2Tasks.xml, Build/P5S2Inline.xml and their matching
-CTest.log files. No case filters or isolated runs were used. Both Release
presets were restored to Tracy AUTO after qualification.

#### Stage 2 follow-up: Cache eligibility and publication

Decision (2026-12-19). Supersede the earlier missing-slot compensation
before Stage 3. Follow UE 5.8 SceneVisibility.cpp:1286 and ShadowSetup.cpp:1278.
Only ineligible meshes, passes or view overrides may request frame builds.
A missing eligible slot emits no draw. Keep resource recovery in publication.

- [x] Remove exclusion bits and missing-slot dynamic builds for receivers and shadows.
- [x] Verify fallback, invalidation and republication without per-view repair.

UE 5.8 BasePassRendering.cpp:1936 and ShadowDepthRendering.cpp:2343 walk
material proxies when adding batches. ShaderCompiler.cpp:2418 propagates
material changes to primitives. Durin retains its single feature-level default
and pass compatibility checks. UE 5.8 MaterialRenderProxy.cpp:865 requires
a valid fallback. Durin initializes the complete default before creating
the world and returns a material reference with its parameter proxy.
A missing shader waits for material publication. A missing command never
schedules work. Material changes invalidate affected lists before selection.

- [x] Require a usable default at fallback and remove nullable material results.
- [x] Drain deferred expressions once as in UE 5.8 MaterialRenderProxy.cpp:925.
  Remove failure flags, automatic requeue and recovery-driven list invalidation.
  The material update test verifies that a new invalidation during
  publication survives the drain.

The cube fixture removes commands across two frames and verifies explicit republication.

Initial Win64 Release Vulkan validation on 2026-12-19 passed the Editor all build,
21 threaded targets, three inline work-count targets and the cooked
Sandbox Game water demo. Reports are Build/P5Slots.xml, Build/P5SlotsInline.xml
and Build/P5SlotsGame.xml. Game MeshWork records showed zero dynamic
builds. Some frames still performed pipeline preparation. Both presets
returned to Tracy AUTO. Metal and full image comparison remain unverified.

Default material follow-up validation (2026-12-19). Win64 Release Vulkan
passed the Editor all build, 21 threaded targets and four inline targets.
The two edited rendering suites passed again alongside MaterialCookTests.
Cooked Game passed the water demo and all eight material draw cases.
The overlap fixture now puts the foreground at greater device depth under
reversed Z and keeps its original pixel checks. Reports are Build/P5Default.xml,
Build/P5DefaultInline.xml, Build/P5DefaultCookEditor.xml, Build/P5DefaultGame.xml
and Build/P5DefaultCookGame.xml. Both presets returned to Tracy AUTO.

#### Stage 2 follow-up: Uniform publication

UE 5.8 MaterialRenderProxy.cpp:544 and :606 validate the buffer and issue
creation or updates directly. MaterialUniformExpressions.cpp:1712 and :1765
select typed defaults for unavailable or incompatible textures.

- [x] Make surface publication, expression cache updates and RenderCore
  uniform updates return void. Remove failure branches from primitive,
  spline and collection consumers. Keep validation of material data and
  authored spline bounds before submission.
- [x] Use compiled compact indices for texture bindings. Select a compatible
  fallback for dimension mismatch. Check pixels and binding identity instead of return values.

Durin keeps layout identity checks in all builds. The shader map must match
the evaluated payload. A change to the actual RHI layout replaces the
logical buffer's RHI resource. The texture reference follow-up below removes the
original per-member fallback resources.

Win64 Release Vulkan validation (2026-12-19). The Editor all build,
23 threaded Editor targets, four inline targets and both cooked Game
targets passed. The dimension mismatch case releases the test cube on
the render thread after readback. The full material suite passed in one
process after that fix. Reports are Build/P5Uniform.xml,
Build/P5UniformInline.xml and Build/P5UniformGame.xml. Both presets returned
to Tracy AUTO. Metal was reviewed in source only.

#### Stage 2 follow-up: Texture reference defaults

UE 5.8 GlobalRenderResources.cpp:248 supplies a black texture.
DynamicRHI.cpp:573 and :586 select it at reference creation and update.
MaterialUniformExpressions.cpp:1712 and :1765 select the typed material
default when a texture cannot supply the required resource.

- [x] Remove explicit clear, per-member fallback indices, hashing, validation
  and extra texture slots. Use one texture and one sampler per field.
- [x] Resolve references once at recording. Keep material defaults for
  unavailable or incompatible inputs. Require published cloud densities.
  Verify replacement, release, retained draws and resource reload.
- [x] Publish pending scene commands before capturing sky meshes. The sky
  integration test requires first lighting without a main view or world tick.

The lifetime follow-up below supersedes the early reference allocation and
RHI cube default used in this validation.

Win64 Release Vulkan validation (2026-12-19). Editor all and Sandbox Game
built successfully. All 27 threaded Editor targets, five inline targets and
both cooked Game targets passed, including headless texture updates and sky
capture without a main view. Reports are Build/P5Refs.xml,
Build/P5RefsInline.xml and Build/P5RefsGame.xml. Both presets returned to
Tracy AUTO. Metal was not run.

#### Stage 2 follow-up: Texture reference lifetime

UE 5.8 Engine/Private/Texture.cpp:205 starts reference initialization for
renderable non-template textures. RenderCore/Private/RenderResource.cpp:493
queues initialization and release. InitRHI creates the RHI reference.
Engine/Private/TextureCube.cpp:513 clears a cube through the ordinary RHI
path. Engine/Private/Materials/MaterialUniformExpressions.cpp:1765 binds a
valid cube reference or the white cube.

- [x] Create the RHI handle in InitRHI against one device black 2D texture.
  Preserve the handle through allocation changes and drop it in ReleaseRHI.
  CPU-only imports and material authoring require no device references.
- [x] Remove per-reference fallback inputs and RHI cube state. Keep typed
  cube defaults in Renderer.
- [x] Exercise asset and external reference switching on Vulkan. Release
  test material owners before their device shuts down. Remove headless
  assertions that required device handles or compared two empty handles.

Durin uses an active device and render queue to admit initialization.
Textures created before startup can initialize on their first upload.
GameThread snapshots copy counted handles before queuing work, so their
first read can wait for reference creation independently of the upload.
A snapshot taken without rendering has no handle and needs republication.

Win64 Release Vulkan validation (2026-12-19). Editor all and Sandbox Game
built successfully. All 27 threaded Editor targets, five inline targets and
two cooked Game targets passed. Reports are Build/P5Life.xml,
Build/P5LifeInline.xml and Build/P5LifeGame.xml. Both presets returned to
Tracy AUTO. Metal was not run.

#### Stage 2 follow-up: Shared material texture binding

UE 5.8 MaterialUniformExpressions.cpp:1712 and :1765 publish references for
resident 2D and cube fields. Texture.cpp:300 and :330 release and replace
the allocation. MaterialRenderProxy.cpp:695 preserves the logical Uniform
during parameter invalidation unless the layout requires recreation.

- [x] Bind both resident texture types through TextureReference. Select a
  typed material default only when evaluating a missing or incompatible input.
- [x] Remove the per-cube allocation binding and the render resource scan
  from retirement and upload. Explicit release ends use until replacement
  or rebinding. Keep ordinary release, cleanup and retained command coverage.
- [x] Replace the draw during explicit release with a changed-pixel test
  under the same reference, logical Uniform, command slot and primitive revision.
  Keep the previous GPU allocation during asynchronous property rebuilds.

Win64 Release Vulkan validation (2026-12-19). All 13 threaded Editor
targets, five inline targets and both cooked Game targets passed. The
cube replacement changed mip 1 from cyan to red. Sandbox Game built and
16 packages cooked. Reports are Build/P5CubeRef.xml, Build/P5CubeRefInline.xml
and Build/P5CubeRefGame.xml. Both presets returned to Tracy AUTO.
Metal was not run.

#### Stage 2 follow-up: Shared asynchronous texture proxies

UE 5.8 Texture2D.cpp:234 and :1085 select a texture by usage.
Rendering/Texture2DResource.cpp:100 and TextureCube.cpp:447 point the
owner reference at a shared resource. TextureCompiler.cpp:236 replaces
it on completion and :587 recaches affected materials.

- [x] Publish a shared 2D or cube proxy for an admitted first asynchronous
  load. Preserve existing allocations during rebuilds. Cover both authored
  compilation and asynchronous cooked reads. Release proxies at device teardown.
- [x] Keep the material's stable reference and sampler throughout loading.
  Remove the need for a material edit to observe the first real allocation.
  Verify that release of one owner leaves a shared proxy valid for others.
- [x] Draw a pending cube and its completed contents through the same
  logical Uniform, cached command slot and primitive revision.

The resource object follow-up below supersedes direct publication. At
this baseline the material supplies the sampler independently. Texture
replacement alone therefore requires no sampler refresh. The separate
sampler plan supersedes that assumption when ownership moves to textures.
Missing assets, unavailable devices and evaluation before load admission
retain the ordinary material fallback rules.

Win64 Release Vulkan validation (2026-12-19). Editor all and Sandbox
Game built. All 14 threaded Editor targets, six inline targets and both
cooked Game targets passed. The cooked 2D test verified shared allocation
and independent release. The authored cube test verified the Uniform
resource table before completion and red pixels after upload. Reports
are Build/P5Proxy.xml, Build/P5ProxyInline.xml and Build/P5ProxyGame.xml.
Both presets returned to Tracy AUTO. Metal was not run.

#### Stage 2 follow-up: Texture resource objects during loading

UE 5.8 TextureResource.h:112 defines IsProxy. Texture2DResource.h:44 and
TextureCube.cpp:549 expose it on the same resource types as real uploads.

- [x] Return an asset-owned proxy from GetResource during admitted asynchronous
  loads with rendering available. Share only the GPU allocation. Keep existing
  real resources visible during rebuilds.
- [x] Use UpdateResource, CreateResource, InitRHI and the existing publication
  and retirement sequence for both cases. Remove the asset proxy flag and the
  separate render commands for publishing and clearing loading textures.
- [x] Check IsProxy in thumbnail, preview, diagnostic and reload consumers.
  Verify independent 2D objects and release, shared GPU allocation, and
  replacement of the cube proxy without rebuilding the material binding.

At the P5 handoff, proxies borrowed a RenderCore allocation. The
[texture sampler plan](UETextureSamplersAndMaterialUniformUpdates.md)
supersedes that implementation for both authored and cooked asynchronous
loads.

Win64 Release Vulkan validation (2026-12-19). Editor all and Sandbox Game
built. All 16 threaded Editor targets, nine targets under the inline preset
settings and two cooked Game targets passed. TextureTests also passed after
removing CPU-only assumptions about pending render resources. Reports are
Build/P5Real.xml, Build/P5RealInline.xml, Build/P5RealGame.xml and
Build/P5RealTexture.xml. Both presets returned to Tracy AUTO. Metal was
not run.

### Stage 3: Reuse commands across directional cascades

Depends on Stage 2. Use the same selection and fallback decisions for shadows.

- [x] Route eligible shadow draws through the common lookup. Preserve unified
  shadow batches, masked casters, per-cascade visibility, bias and LOD.
  Keep separate source validation and current frame data for each pass.

The [shadow plan](ShadowPreparationOptimization.md#stage-4-final-acceptance-and-handoff)
owns mixed-LOD reuse, invalidation, image and overlap acceptance. Link its
results here before closing Stage 5.

### Stage 4: Separate material and water pass bindings

Depends on Stages 2 and 3. Preserve ordered updates for every submission.

- [x] SingleLayerWaterRendering.cpp replaced `DrawWaterSurfaces` with
  prepared depth and shading command passes. RDG supplies current view,
  instance, base pass and water inputs before the draw loops.
- [x] Check current material collection, texture, custom data and time changes
  with retained commands. Rebuild only affected sources on structural changes.
  Verify water depth, coverage, shading and reflection with multiple views,
  reflections disabled and dynamic fallback. Compare images and pass counts.
- [x] Confirm recording consumes prepared layouts and current view bindings.
- [ ] Report water recording time separately from preparation and identify
  remaining dynamic costs.

**Stage 4 correctness (2026-12-21)**

On `1c47fdbfc` plus this change, Win64-Debug-DurinEditor, Windows MSVC,
RTX 3090 Vulkan, the default run passed 300 cases in
`Build/p56-final.xml`. RendererSceneContractTests (190) covers loss of
either water variant followed by loss of both. The first failure preserves
the sibling pass and the second withholds the draw once. Recording keeps
the existing per-draw skip policy. Shader layout selection occurs in
MeshPassProcessor.cpp during preparation. Water records only the selected
commands with RDG instance and view parameters.

WaterSurfaceRenderingVulkanTests (4) and WaterZoneVulkanTests (1) cover
depth, masked coverage, reflection on/off and time-dependent displacement.
Two views swap material times across consecutive frames. Both halves match
their distinct single-view references pixel for pixel, with one depth and
one shading pass per view. A proxy with no static publication repeats the
same check and matches the retained result. MaterialRenderingVulkanTests
(12) covers parameter collection changes, custom data, time, textures,
samplers and material replacement. StaticMeshRenderPreparationVulkanTests
(14), StaticMeshPreparationTests (3) and EditorRenderingTests (76) cover
publication, resource replacement, admission and editor consumers.
See the [cascade verification](ShadowPreparationOptimization.md#stage-2-reduce-command-hit-validation-and-batch-materialization)
for the shared workload. This receipt makes no Release timing claim.

### Stage 5: Qualify and retire superseded preparation

Depends on Stages 0–4. Close only with evidence for the final relevant inputs.

- [x] Retire `SelectStaticPipeline` tracing and the comparison switches.
- [ ] Profile scene traversal during multi-material compile completion and
  shader reload on a quiet host. Record update cost separately from warm frames.
- Cleanup, dynamic behavior and failure drains transferred to the replacement.
- [ ] Meet the frozen budgets and correctness checks below. Record tested
  revisions, selections, raw artifact locations, results and any coverage gaps.
  Leave unmet gates open. Link shared evidence in the owning plans.
- Runtime contract updates transferred with each consumer. Link their final
  evidence before closing qualification.

## Verification and evidence

Follow [build selection](../../../Agents/BuildAndRun.md) and
[test selection and result reuse](../../../Agents/Testing.md#choose-execution).
Validate Renderer and affected consumers. For shared API edits inventory every
workspace project. Select scene contracts and static mesh preparation Vulkan
cases for Stages 1–2, directional shadow baselines for Stage 3, and material
animation, collection, custom data and water rendering cases for Stage 4.
Cover GPUScene, resource replacement and dynamic fallback at each affected
boundary. Record exact filters and any isolated runs.

Use the [rendering performance baseline](../../../Development/Build/RenderingPerformanceBaseline.md)
for paired Release measurements on an exclusive lane. Alternate reference and
candidate for at least three warmed pairs per fixture. Include the fixed-camera
offscreen water demo, small and high-overlap static scenes and a mixed dynamic control.
Freeze resolution, projection, scene state, cache state, instrumentation
and device settings. Report median and P95 render-thread wall time, preparation
phases, frame intervals, waits and work counts separately. Avoid adding nested
zones or overlapping threads. Check that improvements do not shift work into
scene updates, recording or RHI replay. Use Debug Tracy for attribution only.
Keep raw samples, logs, images and XML under `Build/` or retrievable CI storage.

# Renderer visibility and directional shadow scheduling

**Status:** Open

**Last reviewed:** 2026-12-28

## Scope And Verdict

[P8](../Roadmaps/UE58RendererArchitecture.md#milestones) found a scheduling
discontinuity in [frame preparation](../Runtime/Rendering/Pipeline/RendererFramePreparation.md)
and a separate difference in [shadow](../Runtime/Rendering/Features/DirectionalShadows.md)
eligibility. Timing is diagnostic. The workload and worker count matter.

## Verified Findings

### 1. Receiver work delays shadow gathering

[SceneVisibility.cpp](../../Engine/Source/Runtime/Renderer/Private/Renderers/SceneVisibility.cpp)
launches parallel receiver work for multiple views or 1024 primitives.
At 1024, two 512-primitive ranges can both run before shadow gathering.
For published static meshes, classification includes relevance and command
selection. Below the threshold the render thread starts receiver work
after dispatching shadows. [DirectionalShadowView.cpp](../../Engine/Source/Runtime/Renderer/Private/Renderers/DirectionalShadowView.cpp)
schedules one gather with four 256-primitive ranges at 1024. It uses a
nested parallel loop. [EndInitViews](../../Engine/Source/Runtime/Renderer/Private/Renderers/SceneRenderPipeline.cpp)
consumes that result after preparing receivers, before GPUScene upload.

Three cascades, microseconds, warm median / p95. Start delay spans gather
submission to entry. Join measures elapsed time around `GetResult`, which
can include useful work through task retraction. Family covers the body of
`ExecuteFamily` before local destruction and excludes frame submission.

| Control | Start delay | Gather wall time | Join | Family |
| --- | ---: | ---: | ---: | ---: |
| 1024, two workers, B3 | 163 / 268 | 397 / 605 | 274 / 405 | 1341 / 1744 |
| 1023, two workers | 10 / 26 | 384 / 568 | 0.2 / 91 | 1099 / 1427 |
| 1024, inline visibility, two workers | 11 / 82 | 392 / 588 | 0.2 / 166 | 1182 / 1607 |
| 1024, four workers | 14 / 53 | 403 / 627 | 63 / 158 | 1176 / 1666 |
| 1024, two workers, B4 | 171 / 286 | 430 / 756 | 275 / 394 | 1362 / 1739 |

The same-count inline control increases receiver time but grows median
overlap between gathering and receiver processing from 110 to 387 us.
A second probe timed both classification bodies. Publication was already
complete in all 240 two-worker samples. Median concurrent coverage of the
dispatch delay by both ranges was 177 and 166 us across two runs. Four workers
reduced median delay to 18 us. These are elapsed intervals, without per-core
residency or OS runnable traces. Shared scheduling capacity and launch order
explain the cliff better than an expensive light join (0.2 us in B3),
cache publication or recording. Serial shadow recording alone left a
284 us median gather join. One cascade also reproduced the cliff.

UE 5.8.0 CL 53629095 paths below are under `Runtime/Renderer/Private`.
`SceneVisibility.cpp:3662–3805` chooses parallel or render-thread execution
and derives separate culling and relevance granularity from workers and
input size. Lines 6072–6128 try early shadow setup before and after render
thread visibility work. `DeferredShadingRenderer.cpp:1345–1374` guards
both attempts. Early scheduling does not guarantee simultaneous execution.
`ShadowSetup.cpp:5490–5555` gates preparation on compute relevance, light
visibility, scene interactions, command publication and related setup.
Lines 5325–5406 cap child tasks by workers and packet count, then link
finalization to completion. The default uses intersecting octree nodes.
Uniform 256-primitive packets are the alternative at lines 5423–5486.

A candidate experiment would distribute independent receiver and shadow work with
a shared worker budget, leaving some receiver work on the render thread
when the pool is small. Test around 256, 512 and 1024, across worker counts,
multiple views and sparse scenes. Moving one threshold would move the cliff.
The dense fixture gives no evidence for adopting an octree.

### 2. Caster eligibility uses a different view

UE whole-scene directional shadows select `DependentView` in
`ShadowSetup.cpp:2252–2258`. Lines 2286–2344 read its relevance entry.
For uninitialized entries they check applicable distance, HLOD and view
filters, then evaluate the proxy using that view. Shadow relevance governs
admission. An offscreen primitive may cast onto a visible receiver.
Lines 1822–1849 reuse a valid LOD mask subject to shadow overrides.

Durin calls `GetViewRelevance` on each fitted caster view in
`FShadowCasterPacket::AddPrimitive`. The current
[base proxy](../../Engine/Source/Runtime/Engine/Public/Rendering/PrimitiveSceneProxy.h)
uses participation flags and the [static proxy](../../Engine/Source/Runtime/Engine/Public/Rendering/StaticMeshSceneProxy.h)
changes static/dynamic relevance. No current camera-dependent shadow defect
was demonstrated. A future view-dependent proxy could disagree across cascades.

Prefer the dependent camera for eligibility. Evaluate once on first eligible
intersection per primitive and view, reuse flags across cascades, and retain
per-projection bounds, mesh work and raster state. Reuse receiver flags only
when published with explicit validity. An unvisited or occluded entry cannot
mean rejection. Concurrent receiver writes and mutable mesh work make direct
sharing of the current relevance array unsafe. Keep fitted shadow LOD as a
separate image-quality decision. Test offscreen casters, camera-sensitive
proxies, two cameras, shadow-only primitives and cascade boundaries.

### 3. Recording lifetime and remaining duplication

Stage 3 (`248235ea3`, A1/A2) and Stage 4 (`fe138ceee`, B1/B2/B3/B4)
showed the same gather stall. Across their three-cascade runs, median time from graph
execution start through the final family counter read was 343–360 us and 346–369 us respectively.
The last shadow recording timestamp followed the return of
`ExecuteGraph_RenderThread` in 11/240 A samples and 0/480 B
samples. GPUScene registration took 0.1–0.2 us at the median. No consistent
family speedup or regression is established. UE `SceneRenderBuilder.cpp:720–753`
also protects cleanup with outstanding recording. Preserve the lifetime edge.

- `FShadowCasterPacket::AppendToSelection` moves packets into a temporary
  full `FSceneVisibilityResult` per projection. The receiver bitmaps stay
  empty. Narrow the mesh builder to the shared command inputs if revisiting
  this path. Preserve provider completion and GPUScene revision checks.
- `FSceneRenderer` forwards its own sorted lights to its member helpers.
  Remove that forwarding when touching lighting. Keep family route validation,
  shared textures and per-view outputs with their existing owners.
- Cache-publication waits clear their handle. Setup getters check completion.
  Visibility drains protect partial launches. Single-view draw-count barriers
  require requested statistics. None of these call counts measures blocking.
  GBuffer feedback still needs a producer boundary before CPU readback.
  The current HZB mapper polls ready slots in [SceneOcclusion.cpp](../../Engine/Source/Runtime/Renderer/Private/Renderers/SceneOcclusion.cpp).
  Recheck the older render-thread plan's wait assumption before reusing it.

## Evidence And Limits

Win64 Release DurinEditor, MSVC 14.44.35207, Tracy off, GTX 1060 6 GB,
driver 582.66, Vulkan 1.4.312, SDK 1.3.296.0, threaded RHI. No validation
override, effective layer state unverified. Browser processes and nonzero
background GPU activity prevented exclusive admission. Use the
[performance protocol](../Development/Build/RenderingPerformanceBaseline.md)
before setting budgets. The current tree `3d75da011` equals `fe138ceee`
(tree `fb0cfd22a5d75391c5f8eee2ccd90bfeb20a8902`).

Local `Build/P8/` holds raw logs, XML, timestamps, probe scripts and
`summary.csv`. The controlled probe used the five-box directional fixture
with repeated positions, one view, 1920 × 1080, 30 warmup and 120 sampled
frames per cascade count, telemetry on and the GPU shadow query off.
The query selects immediate recording. Ignore the probe's GPU placeholder.
B1/B2, A1/A2, then B3/B4 bracketed controls. Only Renderer sources varied
between revisions, with matching probes. D runs add range timestamps.
The aggregate samples reflect warmed persistent commands. The first call
also includes preparation and cannot isolate cold publication.

Standard runs in `base0` through `base4` covered static/mixed selection,
material collections, shadow preparation, GBuffer and scene routing.
The production hybrid GPU interval was 2.102 / 2.418 ms. For 128 overlapping
quads the three-cascade shadow GPU median was 15.783 ms versus 0.048 ms
for five boxes. Geometry and coverage differ. These timings cannot isolate
CPU scheduling. The exclusive occlusion case skipped. After refreshing mixed
runtime DLLs with Release `all`, Sandbox editor completed two 150-tick runs
with 14 workers. Last 120 completed-tick intervals were 16.6 / 31.2 ms and
16.7 / 17.2 ms. These include pacing. After restoring all probes, Release
`all`, 150 ticks and ten scene and shadow tests passed (`verified.log`).

P8 stays open for exclusive matched runs, native translation and scheduler
traces, cold publication, multi-view, water, reload and independent platform
gates. No UE binary timing comparison was made.

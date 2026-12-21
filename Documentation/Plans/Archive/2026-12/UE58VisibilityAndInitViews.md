# UE 5.8 Visibility and InitViews Parallelization Plan

Summary: Give each view indexed visibility and relevance, launch work from scene update, and connect range tasks to mesh pass setup without per-range RenderThread joins.

Last reviewed: 2026-12-19

Status: Archived
Completed: 2026-12-19

## Current Status

P4 completed on Win64. [Stage 6 qualification](#stage-6-qualification-2026-12-19)
confirmed overlap and no mandatory range joins. Retain the cache prerequisite
and the measured first-use and multi-view costs in the P5/P6 baseline.
The results support the scheduling contract. Performance varies by workload.

Stage 0 has a [dependency audit](#stage-0-dependency-audit-2026-12-16)
and [diagnostic measurements](#stage-0-after-combined-command-preparation-2026-12-16).
On base `d1dc667b1` with the vertex layout change, Win64 Debug DurinEditor
passed all 186 RendererSceneContractTests. The new slot test covers distinct
sets at the same binding index, missing optional factory input, conflicting
ownership and changing draw offsets. Shader acceptance now owns the layout.
The command builder reads it without constructing or filtering metadata.
StaticMeshRenderPreparationVulkanTests passed all 33 cases twice in succession
on the GTX 1060 after a debugger run also passed. Two earlier suite runs
exited with an access violation. The verbose run stopped during
`QualifiesIndependentMultiBatchGeometryAndFactory`, which passed in isolation.
The cause remains open. No source changes separated these runs.

This structural check does not measure a speedup. [P0](UE58ShaderArchitectureAlignment.md)
has moved layout creation into constructors and gates P1 scheduling.
Recheck work counts with the final P3 inputs. P1 owns static
publication, P2 recording lifetime and P3 pass setup and instance demand.
[Post-P3 measurements](#post-p3-pass-identity-and-admission-2026-12-17)
cover dynamic admission waits and pass-local pipeline identities.
The shared ID table was a small part of the measured build cost.
The host was busy. Stage 6 repeats the baseline on an exclusive lane.
Keep small single views inline.
Earlier host timings describe the measured revision only.

[Stage 1](#stage-1-make-visibility-and-relevance-view-owned) is complete
on Win64. Views own visibility, relevance and receiver mesh selection.
[Stage 2](#stage-2-launch-visibility-from-scene-update) passed the Win64
structural and deterministic correctness checks. The family launches
visibility after scene update and consumes frustum results per view.
[Stage 3](#stage-3-decouple-occlusion-history-from-gpu-batches) moved
occlusion into visibility ranges. Stage 4 completed receiver relevance and
dynamic gathering on Win64. Stage 5 integrated independent cascade packets
and family mesh prerequisites. Stage 6 completed the exclusive comparison
and consumer handoff.

## Goal

Launch visibility as soon as scene indices and view inputs are stable. Let
frustum work overlap command caching. Consume published commands in relevance,
collect dynamic elements on their permitted threads and feed existing pass
setup tasks. Remove intermediate ownership, repeated filtering and immediate
joins as each consumer migrates. Change APIs and tests that encode obsolete
representations together. Preserve output, deterministic ordering, resource
recovery and the ability to run the same algorithm inline.

## Reference and ownership

Local reference `D:/Programs/UE_5.8`, 5.8.2 CL 56702186 from
`Engine/Build/Build.version`. Paths below are relative to
`Engine/Source/Runtime/Renderer/Private` in each checkout.

| UE source anchor | Durin decision |
| --- | --- |
| `SceneRendering.cpp`, `OnRenderBegin` / `PostStaticMeshUpdate` / `LaunchVisibilityTasks` | Split stable scene input readiness from command publication in `Scene.cpp`. Pass both dependencies to the family renderer. |
| `SceneVisibility.h`, `IVisibilityTaskData` and `SceneVisibility.cpp`, `FVisibilityViewPacket` | Use one family task owner and one packet per view. Expose named completion events to real consumers. Keep the implementation private. |
| `SceneVisibility.cpp`, `FrustumCull`, occlusion command pipe and `FPrimitiveOcclusionHistoryKey` | Stream disjoint primitive ranges. Use packed indices within one stable scene revision and component identity across frames. |
| `SceneVisibility.cpp`, `GetViewRelevance`, `FDrawCommandRelevancePacket::AddCommandsForMesh` | Compute view participation once. Emit cached command references and dynamic build requests by pass. |
| `ProcessRenderThreadTasks`, `FinishGatherDynamicMeshElements`, `SetupMeshPasses`, `Finish` | Service owner-thread work, submit completed dynamic data, schedule setup, then retire borrowed storage at last use. UE also waits at real consumers. |

P1 owns the single [command publisher](SceneStaticMeshCommandPublication.md).
P2 and P3 own recording joins and pass setup. P4 supplies their inputs. P5 owns
[receiver command consumption](../../UEStaticMeshCommandSelection.md) and P6 owns
remaining pass migration, including [cascade reuse](../../ShadowPreparationOptimization.md).
P4 changes scheduling and relevance for those consumers without adding a
second static selector, recording mechanism or command cache.

## Target dependencies

```text
Scene update + immutable view inputs
  |-- stable bounds and flags -> FrustumCull[view, range]
  |-- previous feedback -> mapped results or conservative visibility
  |-- dirty static meshes -> published commands
  |-- light inputs -> LightVisibility -> light selection -> independent caster ranges

FrustumCull + feedback -> OcclusionCull[view, range]
OcclusionCull + published commands -> ComputeRelevance[view, surviving range]
ComputeRelevance -> static selections + dynamic indices -> gather dynamic elements
FinalizeRelevance + gathered elements + required resource publication -> P3 pass setup
Pass setup -> recording prerequisites -> last CPU use -> release
```

Each relevance range needs its own occlusion result and command readiness.
Only command readers depend on publication. Lights use view requirements
independently. Preserve family light sorting before directional selection.
RenderThread owns mutable proxies, deferred material publication, RHI mapping
and GPUScene upload. Complete dynamic contributions before freezing the
shared upload. Workers consume immutable inputs and publish disjoint results.
Never wait on a worker that needs an unserviced RenderThread callback.

## Implementation Stages

### Stage 0: Establish the dependency and wait baseline

Entry is the reviewed checkout. Repeat affected observations after P3.

- [x] Move vertex factory slot selection and surface layout construction to
  shader acceptance. Check optional spline inputs, material and pass slots,
  invalid ownership and per-draw resource changes. Keep timing qualification
  separate from this change.
- [x] Trace `BeginInitViews` through `EndInitViews` in
  `Renderers/SceneRenderPipeline.cpp`, including early exits. Record producer,
  first reader, thread affinity, mutation and last use for every shared input.
  Identify P1 publication and P3 setup dependencies.
- [x] Check pass-local dynamic pipeline state against UE and compare
  shared ID contention with cross-pass admission waits.
- [x] After P3, confirm publication and a pass setup reader can be chained
  without a blocking getter in the delayed static publication fixture.
- [x] Repeat affected baseline measurements on a quiet host.
- [x] Capture the sites below per family, view, light and cascade. Separate
  ready checks, queue delay, task execution on the waiting thread, actual
  blocked time, GPU wait and total critical path. Count submitted work and
  repeated validation. A call to `Wait` alone measures no stall.
- [x] Freeze representative inputs, selection IDs, LODs, pass order, pixels,
  counters and timing distributions under the qualification matrix below.
  Record comparison noise and the regression criterion before changing code.

| Reviewed site | Current trigger | Required disposition |
| --- | --- | --- |
| `SceneVisibility.cpp` / `LaunchVisibilityTasks` | Multiple views or 1024 scene primitives | Stage 2 removed the immediate join. Stage 3 gathers only survivors. Stage 4 streams them to relevance. |
| `FShadowCasterPacket` | Auto at 256 casters per projection | Stage 5 selects LOD in each packet. Auxiliary calls evaluate their own projection inline. |
| Dynamic stream validation | Per gathered batch | Stage 4 removed the standalone `ResolveMeshInputFacts` join. Published geometry retains checked inputs. |
| `StartStaticMeshPreparation` / `PrepareFamilyMeshes` | Auto at 256 collected primitives | Finalizers publish directly to view plans. GPUScene reads all counts after one family join. |
| `SceneOcclusion.cpp` / `MapResults` | Previous readback pending | Stage 3 selects compatible completed feedback without waiting. |
| `MeshDrawCommandInstancing.cpp` / parallel recording | Multiple recording tasks | Verify P2/P3 handoff. Keep recording waits distinct from visibility costs. |

Exit with a reproducible baseline, agreed dependency edges and a list of
tests whose old assertions must change. Report actual threshold crossings.
Single-LOD shortcuts and cached facts can skip entire groups.

#### Post-P3 pass identity and admission, 2026-12-17

Baseline `28f6f8d57`. Compare pass-local dynamic state with the shared
ID table using matched high-overlap families. Separate admission joins,
render-thread task execution, event parks and contended ID acquisition.
Preserve ordered draw membership, grouping across cached and dynamic
sources and the RHI's canonical fixed states. Persistent scene publication
retains its longer lifetime. The quiet comparison gate still applies.

**Contract changes.** Local UE 5.8.2 CL 56702186 gives each setup context
a `MinimalPipelineStatePassSet` in `Renderer/Private/MeshDrawCommands.h`
(87). Dynamic finalization in `Renderer/Public/MeshPassProcessor.h`
(1864–1892) calls GetPipelineStateId. The implementation in
`Renderer/Private/MeshPassProcessor.cpp` (560–583) interns by value in
the pass set. GetPersistentId has a separate lifetime. Durin uses the
same split while retaining existing immutable shared handles. An ID
comparison alone cannot reject equivalent commands across tables.
[GPUScene](../../../Runtime/Rendering/Scene/GPUScene.md) defines the matching
and lifetime contract. Pipeline binding still applies the current targets.

**Dependency check.** UE SceneVisibility.cpp (3826, 4504) feeds the scene
cache task into relevance. The Durin cache producer already returns a task
and a dependent setup reader can select the published command directly.
The production scene update drops the handle and ExecuteFamily explicitly
joins publication before EndInitViews. The current publication finalizer
also reads the GPUScene slot table, so any change must order dynamic slot
allocation after publication and preserve early-exit cleanup. FindCachedMeshDrawCommands remains
a synchronous fallback. Stage 2 retains the publication join. Stage 4 must
route command-reading relevance through the cache prerequisite before
removing that join. The separate cross-pass admission reader joins dynamic builds before
erasing any borrowed draw span. The table change does not relax that rule.

**Diagnostic receipt.** Win64 Release DurinEditor, MSVC 19.44.35228.0,
Tracy off, two workers, threaded RHI, RTX 3090, driver 616.64, Vulkan
1.4.351, no validation override. Exclusive GPU use and layer state were
not certified. Keep the performance gate open. The local evidence under
`Build/P4Pass/` contains the temporary patch, raw CSV, XML, CTest logs,
adapter samples and report.py. Use the frozen high-overlap profile with
one test job at 1920×1080. Run 1,024 static quads or replace the first
320 with dynamic providers. Preserve the disk cache. Per configuration
and cascade count skip one preparation family and 30 warmups, then measure
120 families. The same instrumented executable switches table selection
in alternating pairs. The original shared-only smoke run is separate.
The local probe.patch applies to 28f6f8d57. Set P4_FILE to a unique
absolute CSV path per run. Define P4_SHARED only for the reference and
P4_DYN only for mixed input. Neither switch ships in the renderer.

Measure admission wall time around valid dynamic task joins. Task bodies
executed on the waiting thread and EventCount park intervals are separate
observations. Worker lock delay sums acquisition intervals after failed
try_lock calls, excluding uncontended calls and time holding the lock.
It cannot be subtracted from render-thread wall time. The probe checks
source-index order and pass membership before compaction. The Vulkan
suite separately checks grouping, bindings and render output.

Four mixed pairs and three static pairs ran in alternating order. The
fourth mixed pair repeated a noisy run without discarding it. Values are
the median of run medians / median of nearest-rank p95s. Admission figures
are per family in microseconds. The lock delay is summed across workers.

| Cascades / table | Admission | Task body on render thread | Event park | ID lock delay | InitViews ms |
| --- | ---: | ---: | ---: | ---: | ---: |
| 1 shared | 754 / 1,106 | 0 / 0 | 738 / 1,096 | 0.45 / 2.25 | 5.574 / 7.577 |
| 1 local | 689 / 1,071 | 0 / 0 | 678 / 1,063 | 0 / 0 | 5.383 / 6.926 |
| 3 shared | 928 / 1,167 | 904 / 1,163 | 0 / 668 | 6.95 / 27.05 | 8.849 / 11.229 |
| 3 local | 846 / 1,135 | 811 / 1,128 | 0 / 792 | 0 / 0 | 8.674 / 12.191 |

The first try_lock found the shared mutex busy on 2,124 of 307,200 attempts with
one cascade and 15,433 of 614,400 with three. The local path made zero
dynamic calls to this mutex, with two or four pass-local insertions per
family. Fixed-state creation still uses the normal RHI caches. With three
cascades 1,429 / 1,920 shared and 1,435 / 1,920 local tasks were ready at
admission. Render-thread task execution dominates the median join there.
With one cascade the ready fraction was 480 / 960 for both paths and the
render thread usually parked. Do not attribute the whole join to locking.

Each path retained identical pre-compaction order hashes within a fixture
and 2,048 / 4,096 command references. Three-cascade shadow membership
was 3,072 with 2,112 hits and 960 misses for mixed inputs. Static runs
had 3,072 hits, zero dynamic joins and zero dynamic table accesses.
Static InitViews (shared to local, ms) was 3.749 / 4.571 to 3.557 / 4.331
with one cascade and 5.112 / 7.191 to 5.277 / 8.953 with three.

Pre-run GPU utilization ranged from 27% to 99%. The third mixed shared
three-cascade run reached 31.664 / 57.992 ms, compared with 6.709 / 7.790
in the repeat. Three-cascade static p95 also moved outside the reference
range in two pairs despite zero dynamic lookups. Repeat that control and
the mixed cases on the quiet lane before accepting any timing change.
Keep the local table for ownership and elimination of dynamic shared-lock
traffic. This receipt establishes neither a speedup nor a regression.

**Uninstrumented validation.** After removing the probes and retaining
the pass-local implementation, Win64 Debug passed StaticMeshRenderPreparationVulkanTests (36 parallel
and 36 serial with inline RHI), WaterSurfaceRenderingVulkanTests (4),
SkyBoxVulkanIntegrationTests (2), EditorGridVulkanTests (7),
RendererSceneContractTests (186), MaterialRuntimeTests (108) and
StaticMeshTests (197). Coverage includes first read after cache publication
via a task prerequisite, sparse element requests, pass-local reuse and
cross-table instancing without a redundant PSO bind. Win64 Release
qualification passed the original DirectionalShadowBaselineVulkanTests
case FDirectionalShadowBaselineVulkanTests.ProfilesFrozenHighOverlapPreparationFixture
after rebuilding without probes (Build/P4Pass/stock.xml).

#### Stage 0 dependency audit, 2026-12-16

Source at `c3868f550`. RT denotes RenderThread. The measurement boundary
is the existing `SceneInitViews` interval in `ExecuteFamily`, before graph
authoring, execution, draw recording and `FinishViews`.

| Producer and mutable owner | First consumer and last use | Required sequencing |
| --- | --- | --- |
| RT `InitFamilyLayout` fits the copied family views | `PrepareFamilyLights` builds per-view requirements. Passes retain their own view inputs through graph execution. | Validate every rectangle and reject duplicate persistent states before callbacks. Freeze matrices before worker launch. |
| RT `UpdateAllPrimitiveSceneInfos` updates uniforms, dense arrays and static batches | Bounds and compact flags feed classification and caster discovery. Published commands can first be read during mesh collection. | Stabilize dense storage through the last reader. Move lazy `UpdatePrimitiveOcclusion_RenderThread` writes before concurrent flag reads. Guard slot reuse, dirty material and nested capture updates. |
| Family light visibility and sorted lights | Per-view local counts and directional selection precede caster discovery. Lighting later consumes the sorted set. | Parallelize view-local writes. Finalize the shared order once before selecting lights. |
| RT `BeginViewSubmission_RenderThread` and view-state transaction | Occlusion maps previous feedback before collection. Current feedback references GBuffer depth and draw observations through graph execution. | Retain slots through readback. Release acquired view states on every return via `FViewSubmissions`. No shared history between eyes. |
| Classification workers borrow bounds/flags and write indexed classes | RT compacts into family scratch, then occlusion edits pointers. Receiver collection consumes them before scratch reuse. | Current helper captures caller storage. Removing its wait alone permits dangling references and concurrent mutation. Give packets ownership first. |
| RT collection owns proxy calls, static publications, per-view preparation cache and command submission scope | LOD output drives batch selection. Validation writes captured elements before factory queries. Frozen inputs feed chunk workers. | Start receiver work before caster discovery. Each cascade borrows its own candidate list only through capture. Keep mutable caches on RT or publish immutable data. |
| Mesh workers own disjoint chunks and one merge continuation | Receiver joins before `PrepareView_RenderThread` returns. Cascade work survives in `PendingShadowCascades` until `FinishViewCollection` in EndInitViews. | Views collect sequentially. A later view can overlap earlier cascade work. Destruction rechecks completion and children. Keep partial-launch cleanup. |
| RT collects GPUScene records for receivers and cascades across all views | Deferred material publication follows dynamic and post-process discovery. Sky update precedes environment resolution. Upload precedes scene uniforms, view resolution, admission and pass setup. | Preserve one family upload. Start temporal state only after successful setup. Retain graph inputs through execution and register upload use even on failure. |

Layout, collection, resource resolution, upload and setup errors short-circuit
later steps. Failed families clear statistics and skip successful publication.
Drain owned tasks before freeing inputs, including failed graph authoring.
A callback may change observation policy for the next view. Snapshot that
policy at the existing boundary.

P1 publishes static commands, exclusion masks and ranked indices inside
the scene cache setup task. Read immutable LOD ranges during collection.
Use the task as a prerequisite for every relevance packet that reads the
primitive command array or pass exclusions.
The family currently joins after collection, before resolution or abort.
When moving the dependency to relevance, keep dynamic GPUScene range
allocation ordered after the finalizer's persistent slot lookup.
`SetupMeshDrawCommands` still returns immediate success or failure. Connect P3 setup to
finalized relevance, dynamic elements and required bindings. Use the existing
RDG setup prerequisite mechanism. Prove the edges with delayed producers
after P3. A worker must never call a getter that waits on RT publication.

Migrate `VisibilityClassifiesOnceAndKeepsFallbacksVisible` and
`VisibilityPolicyAndSequentialViewsAreIndependent` from scratch records
and pointer lists to set bits, optional reasons and conserved counts. Split
pre-occlusion visibility in the CSV and public statistics. In
`ConsumesReadyMainViewOcclusionAndKeepsShadowCasters`, retain pixel equality
and independent caster membership. Require culling only after verified
readiness and test pending feedback separately. Keep strict tile-depth and
near-clip tests unchanged.

#### Stage 0 measurement receipt

Diagnostic only. Win64-Release-DurinEditor, MSVC 19.44.35228.0, Tracy off
(`DURIN_WITH_TRACY=0`), threaded RHI, two scheduler workers, RTX 3090,
driver 616.64, Vulkan 1.4.351, SDK 1.4.357.0. No explicit validation
override. GPU utilization was already 64–84% before testing. GPU exclusivity
and layer state were not independently certified. Apply the
[comparison protocol](../../../Development/Build/RenderingPerformanceBaseline.md#authority-and-comparison)
before making any budget decision.

Local evidence at `Build/VisibilityStage0/` includes temporary instrumentation
(`probe.patch` for static, mixed and small1, `expanded.patch` for subsequent
fixtures, each relative to the clean revision), per-run CSV, XML, logs,
`report.py`, `summary.py` and `results.json`. Patches were removed from source.
Both patches passed reverse or forward applicability checks. The restored
Release target passed `ProfilesFiveBoxesWithPersistentDrawCommands` and
`ConsumesReadyMainViewOcclusionAndKeepsShadowCasters` without probes.
Use `DirectionalShadowBaselineVulkanTests` in qualification mode, one test
job, report and retained work. Set `P4_FILE` to a fresh absolute CSV per run.
The following modes use `FDirectionalShadowBaselineVulkanTests.Profiles*`.

- `FiveBoxesWithPersistentDrawCommands` uses five static boxes.
  `FrozenHighOverlapPreparationFixture` with `P4_BIG=1` uses 1,024 quads.
  Add `P4_DYN=1` to gather IDs 1–320 dynamically and `P4_TWO=1` for two
  960×1080 eyes. Set only `P4_SPLINE=1` for 320 spline proxies with dynamic
  instancing off. Each uses one light, single then three cascades and
  disabled main frustum rejection. The classifier still dispatches but this
  does not measure full plane testing. Preserve first preparation separately
  from the warmed samples. No disk cache purge was performed.
- `OccludedAndExposedMainViews` uses `DURIN_OCCLUSION_CSV` and 512 quads,
  normal visibility, one persistent view, no shadows. Each scene alternates
  history off/on/on/off/off/on. An eight-frame pixel replay per policy includes
  discard and 65-degree rotation. Keep replay outside measured blocks.
- Exclude `two1` and `occ1`. The original single-view query count rejected
  300 results for 150 stereo frames. The expanded fixture validates two
  results per frame and sums their durations. The original occlusion timing
  scope crossed `QueueCommandList` with an active immediate query. The
  expanded probe omits that query and records GPU duration as `NA`.
  Stage 1 moved the stock benchmark to a GBuffer-only query.

CSV columns are family sequence, site, view, light, cascade, inputs, tasks
(or selection hash), ready at entry, start, elapsed, task body, parked,
sum and maximum launch-to-entry latency in ns. Zero light/cascade denotes
receiver work. Use family totals for recording, whose labels inherit the
last setup context. Task body counts execution on the caller inside the
wait. Parked counts `ParkingLot::WaitUntil` spans with `bDidWait` including
wake latency. Neither estimates pure OS descheduling. Dispatch latency
includes launch overhead. The GPU metric covers the readiness check and
readback wait on RT. It does not measure GPU execution. Output hashing
and timers add overhead. Compare only equally instrumented runs.

#### Diagnostic findings

Each value is median / nearest-rank p95 in milliseconds, taking the median
of each statistic across three successful runs. Each 1920×1080 block has
30 warmups and 120 measured frames. Pool the three matching blocks per
occlusion policy within each run. CPU joins sum classification, LOD,
validation and mesh finish spans per family. Body and park columns are
independent medians inside those spans. They exclude recording and readback.

| Fixture | InitViews | CPU joins | Body median | Park median |
| --- | ---: | ---: | ---: | ---: |
| Boxes, three cascades | 0.197 / 0.374 | 0 / 0 | 0 | 0 |
| Static, single | 16.030 / 20.891 | 0.246 / 0.424 | 0.001 | 0.239 |
| Static, three | 23.259 / 31.499 | 0.103 / 0.432 | 0.002 | 0.096 |
| Mixed, single | 24.027 / 32.384 | 0.327 / 0.564 | 0.028 | 0.291 |
| Mixed, three | 39.830 / 50.523 | 0.222 / 0.573 | 0.090 | 0.108 |
| Mixed stereo, single | 47.520 / 61.764 | 0.213 / 0.380 | 0.057 | 0.133 |
| Mixed stereo, three | 63.236 / 81.304 | 0.189 / 0.460 | 0.146 | 0.007 |
| Splines, single | 11.984 / 14.069 | 0.248 / 0.423 | 0.065 | 0.162 |
| Splines, three | 27.556 / 32.641 | 0.323 / 0.469 | 0.138 | 0.147 |

Per three-cascade family the five boxes submit no parallel preparation.
The 1,024 static case launches two classification tasks and four groups
of eight chunk workers, each with a merge. Single-LOD static hits bypass
view LOD and snapshot validation. Classification was ready on entry only
4/360 times, yet median join was 5 µs with zero median park. Mesh finishes
were ready 1,196/1,440 times. The last reader and the slowest producer
matter more than the number of wait calls.

Mixed adds four groups of three LOD tasks per eye, each with 320 inputs.
No validation groups ran. Across 1,440 single-eye LOD joins none was ready
at entry. Per family 114.8 µs elapsed, 88.4 µs executed task bodies and
3.5 µs parked at median. Stereo mesh finishes were ready 2,847/2,880 times.
The median of group maximum launch-to-entry latencies was 6.5 µs for mixed
classification, 20.75 µs for LOD and 175.25 µs for mesh workers.

Splines trigger 1,280 LOD inputs and 1,280 snapshot validations per family,
in four groups of three and four groups of eight tasks respectively. Median
maximum validation dispatch latency was 18.75 µs. The four validation joins
cost 98.2 µs combined at median, including 70.85 µs executing tasks and
10.45 µs parked. With merging disabled the 320 GBuffer commands split into
two recorders. The separate recording join measured 3.666 / 6.993 ms
(3.526 ms median parked, 0/360 groups ready). Keep this under P2/P3.
The merged fixtures emitted one receiver command per eye. No split occurred.

| Depth distribution | History off InitViews | History on InitViews | RT feedback wait | Culled / tested candidates |
| --- | ---: | ---: | ---: | ---: |
| High overlap | 8.178 / 10.952 | 1.214 / 8.542 | 1.002 / 8.294 | 511 / 512 |
| Exposed | 8.222 / 10.660 | 9.222 / 15.254 | 0.589 / 7.516 | 0 / 512 |

All 2,160 enabled samples found feedback pending at the first check.
A blanket skip whenever pending risks discarding all useful history here.
In Stage 3 measure reuse and extra draws alongside waits. Test bounded
older completed slots with explicit identity and depth validity before
accepting a change to feedback age. Keep conservative visibility on doubt.

The ordered setup signatures matched across all measured frames for each
fixture and policy. For each eye expect GBuffer then ascending shadow setup.
Hash prepared primitives in order with unsigned 64-bit
`h = (h * 131 + componentId) * 31 + selectedLOD`, starting at zero.
Signatures match IDs 1 through N at LOD 0 in every populated shadow and
receiver list, except high overlap with history retains only ID 1. The third
box cascade is empty. This records setup order, not final GPU execution.
All 48 paired replay comparisons were byte-identical. Pixel hashes and
4,320 measured depth rows are in `occ2` through `occ4` logs and CSVs.

The first static single-map preparation ranged from 121.9 to 293.1 ms.
Warm mixed three-cascade run medians ranged from 39.622 to 92.743 ms.
The measured CPU joins explain only a fraction of total InitViews wall time.
Before tuning, split remaining time among scene update, capture, resolution,
upload and pass setup. Do not assign the residual to task stalls.

For a quiet comparison collect three matched alternating reference/candidate
pairs. For each fixture and metric use the reference run range as the noise
band. Investigate a candidate median or p95 increase beyond that band in
at least two pairs. Repeat unstable runs before a decision. Any unexplained
output or work-count change requires investigation regardless of timing.
These busy-host ranges cannot define an acceptance budget.

#### Stage 0 follow-up on InitViews costs, 2026-12-16

At `abf008270` the first static preparation spends most of its time building
the scene command cache. Warm static frames instead spend most of InitViews
resolving GBuffer pipelines before looking up cached commands. Dynamic
providers also pay per-cascade section and command construction costs.
The following probes isolate these paths. No runtime change is part of P4.

**Measurement boundary.** Use the previous Release Vulkan configuration,
fixture, 30 warmups and 120 samples per shadow configuration. Sample RT
wall time between successive markers from entry to `BeginInitViews` through
return from `EndInitViews`. Flush rows after that interval. Sum non-overlapping
intervals per family before computing median and nearest-rank p95. Report
the median of each statistic across the three runs of a given comparison.
Independent medians need not sum. Nested function timers identify work
within an interval and must never be added to its wall time. The counters
sample `GCommandListExecutor.GetStats()`. Zero measured executor fence time
does not exclude preemption, backend contention or a separate readback wait.

The machine remained busy. Initial GPU utilization was 76%. Use work counts
and code dependencies to choose targets. Timing comparisons are diagnostic
only. The runs below use separate matched groups. Do not compare absolute
times across groups or extrapolate to FPS.

**Cold versus warm.** In the 512-static default control (`std1–3`) the first
preparation took 66.268 ms at median. Command capture took 0.358 ms,
range construction 50.246 ms and publication 4.809 ms. The build issued
1,536 shader queries for 512 primitives across three passes. It prepared
shaders outside the depth/MRT variant loops. First preparation includes dirty
scene publication with an existing disk cache. It is not cold shader compilation.

| Warm three-cascade interval, 512 static | Median ms | What is included |
| --- | ---: | --- |
| Scene update | 0.0043 | Early deferred materials, scene uniforms, packed changes and static cache |
| Mesh collection | 1.331 | Inputs, LOD, batch collection and input validation |
| Resolve inputs and materials | 0.646 | Frozen transforms and sections, material selection, later deferred materials and uniform groups |
| Mesh launch and finish | 0.169 | RT dispatch, inline work or completion consumption |
| GPUScene record collection | 0.177 | Receiver and caster primitive records |
| GPUScene upload | 0.0005 | Freeze, dirty check and RDG upload requests, excluding GPU execution |
| Receiver and shadow sections | 0.224 | Geometry and per-section resource admission |
| GBuffer pipeline preparation | 8.291 | Factory eligibility, shader lookup, layout and pipeline identity |
| Command selection and binding | 0.482 | Static command lookup and dynamic command builds |
| Pass setup | 0.173 | Admission, culling payloads, sorting, grouping, direct IDs and their upload |
| Other | 0.309 | Layout, lights, classification, caster discovery, features, view cleanup and temporal work |
| Complete InitViews | 12.105 | p95 14.179 ms |

The material/input interval is an upper bound for the material work inside
it. In the same fixture `ResolveMaterial` ran 1,024 times for 0.028 ms
combined at median. The uniform group interval cost 0.017 ms. These values
exclude the later shader selection and layout construction.

**GBuffer call chain.** In `StaticMeshRenderer.cpp`,
`PrepareGBufferPipelines_RenderThread` calls `ResolveGBufferPipeline` on
a retained pipeline miss. `MeshPassProcessor.cpp` then calls
`PrepareShaders` and `PreparePipeline`. Only later does
`PrepareUniforms_RenderThread` invoke `AddCommandsForMesh`. A final command
hit therefore does not prove the earlier shader work was skipped.

- In `RenderCore/Private/Shader/ShaderMap.cpp` the default
  `FShaderCompileOptions` constructor passes an eagerly evaluated fallback
  to `GetActiveRHIBackend().value_or(...)`. The fallback reads
  `DURIN_RHI_BACKEND` even with an active backend. Within GBuffer, option
  construction took 3.645 ms including 3.583 ms for 512 environment reads.
  Backend parsing after the reads cost 0.016 ms.
- `FMaterialShaderMap::TryGetShaders` took 3.599 ms including 3.387 ms for
  512 calls to `BuildPipelineLayoutFromShaders`. Applying parameter overrides
  and staging reflection took 0.784 ms, merging by set and binding took
  2.241 ms. The enclosing layout timer also includes temporary destruction.
  Subsequent `PreparePipeline` cost 0.480 ms including 0.086 ms in
  `GetPipelineStateId`. These are CPU operations. The counts do not imply
  512 native PSO creations.
- The temporary lazy control (`lazy1–3`) returned the active backend first
  and preserved the original fallback when absent. It kept 512 GBuffer
  resolutions and 512 layout builds, reduced these environment reads to zero,
  and measured 0.022 ms constructing options. GBuffer medians fell in all
  three pairs (8.291/7.794/8.471 to 3.959/3.715/5.937 ms). Total InitViews
  medians were 12.215/11.379/12.105 versus 7.568/7.766/13.502 ms. The last
  pair regressed in total time despite the local reduction. No end-to-end
  gain is accepted. The same fallback ran 1,536 times in the initial static
  build for 9.205 ms in the default group.

**Existing retained-pipeline control.** With `DURIN_MESH_DRAW_CACHE=early`,
the non-shipping path tries `SelectStaticPipeline` before resolving shaders.
Counts below held in every measured frame. Times cover only GBuffer pipeline
preparation in the three-cascade runs. They exclude later command selection.

| Input | Default resolutions → early | Early retained | Default → early median ms |
| --- | ---: | ---: | ---: |
| 512 static | 512 → 0 | 512 | 20.937 → 0.303 |
| 1,024 static | 1,024 → 0 | 1,024 | 17.717 → 0.653 |
| 704 static + 320 dynamic | 1,024 → 320 | 704 | 32.620 → 9.774 |

The 512 and 1,024 groups ran under different loads. The ordering of their
times cannot establish scaling. In the mixed group the same 320 providers
still require 960 shadow shader queries across three cascades. The default
also resolves one shared static shadow section. Final shadow telemetry
remained 2,112 hits and 960 misses for either policy. Default median section
preparation took 20.993 ms, pass binding 16.330 ms, mesh collection 11.121 ms
and final pass setup 0.990 ms. The selection probe did not remove dynamic
work. Across these shadow fixtures all measured warm executor fence deltas
were zero.

Two additional single-run checks locate different costs. With 320 splines,
section preparation took 22.181 ms and pass binding 16.121 ms. In the
high-overlap depth replay, occlusion processing took 0.783 ms of 1.059 ms
InitViews with history active and one surviving receiver. The previous
feedback analysis still applies. Neither check sets a performance gate.

**Implementation order from the evidence.**

1. Resolved separately in `d207fbea0`. Explicit compile targets and
   initialized shader data supersede the proposed lazy default. Runtime
   queries no longer take compile options. Authored startup uses the
   configured target before RHI initialization and follows the active
   device afterwards. Cooked data retains its packaged target.
2. In P1 keep the dirty build separate from ordered publication. In P4/P5
   select the validated cached command and its retained bindings after the
   target layout is known, before per-section shader lookup. Preserve
   generation, layout, declaration, material and readiness checks. Keep the
   [static selection gates](../../UEStaticMeshCommandSelection.md) for stale and
   missing variants. Do not turn the diagnostic switch into a default.
3. For misses, measure reuse of immutable shader selection and merged layout
   by exact shader stages, permutations and parameter overrides. Keep dynamic
   transforms, resources and per-pass command data separate. Recheck shadow
   and spline binding work with P3/P6. GPUScene upload and sort/group work
   are lower priorities for these unchanged scenes. Dirty uploads and
   large instance buffers need their own samples before generalizing.

**Local receipt.** `Build/VisibilityBreakdown/` contains CSV rows and
`.csv.inner` inclusive timers, CTest logs, XML, the replay scripts and
`result.json`. Each patch applies independently to `abf008270`. Use the
same qualification target and environment as Stage 0. Set `P4_BIG` to the
actual count in this probe. Each run uses a fresh absolute `P4_FILE`.
All 27 instrumented cases passed. After restoring the sources and rebuilding
Release, `ProfilesFrozenHighOverlapPreparationFixture` and
`ConsumesReadyMainViewOcclusionAndKeepsShadowCasters` passed. The policy
comparisons establish work counts and fixture assertions only. They do
not qualify the experimental policies for general pixel or backend parity.

| Patch | Runs and variation |
| --- | --- |
| `initial.patch` | `static1` outer timers only, 1,024 static |
| `detail.patch` | `base1`, `early1`, `mix1`, `mixearly1` add shader, layout and command probes |
| `fine.patch` | Second 1,024 group, three 512 `half` / `halfearly` pairs, `spline1` and `occ1`. Split options, binding and pass choice. |
| `lazy.patch` | Third 1,024 group with original fallback, three 512 `std` / `lazy` pairs. Only the latter uses `P4_SKIP_ENV=1`. |

Keep comparisons paired within an instrumentation version. The extra
markers change absolute costs. The 512 pairs ran A/B, B/A, A/B. The
1,024 groups share outer markers and work counters across three probe
versions. For a fresh replay, apply one matching patch at a time and use
`replay.ps1 -Probe <patch stem>` from the checkout root with the host
launcher. It writes to `Build/VisibilityReplay/`. Run `stats.py`,
`verify.py` and `table.py main fine cold mat`
inside the evidence directory. Times there are microseconds. Recheck on
a quiet host with one fixed probe before accepting performance.

#### Stage 0 shader contract remeasurement, 2026-12-16

**Decision.** Prioritize retained static commands. For dynamic or dirty
work, separate shader selection from layout preparation. The new target
contract removed the environment lookup. The remaining repeated layout
work is on the CPU before pipeline or draw command cache hits.

**Matched inputs.** Reran the 512-static high-overlap fixture with Engine
sources and tests from `96f0bcca8` (before) and `d207fbea0` (after), using
the same Stage 0 outer markers, nested timers and a new tuple counter.
Each policy ran three times in separate processes, 30 warmups and 120
measured families per cascade configuration. The table gives median /
nearest-rank p95 in ms, taking the median of each statistic across runs.
Cold values below are medians of the first family of each run. Wall
times are inclusive. Do not sum nested or independently aggregated spans.

| 512 static, warm | InitViews 1 cascade | GBuffer 1 cascade | InitViews 3 cascades | GBuffer 3 cascades |
| --- | ---: | ---: | ---: | ---: |
| Before | 7.242 / 7.800 | 5.541 / 5.984 | 8.194 / 12.242 | 5.735 / 8.006 |
| After | 4.425 / 5.105 | 2.912 / 3.301 | 5.244 / 11.353 | 2.904 / 5.913 |
| After, reuse layout | 1.973 / 2.700 | 0.654 / 0.802 | 5.473 / 12.625 | 1.168 / 2.339 |
| After, early static selection | 1.588 / 2.055 | 0.130 / 0.160 | 5.973 / 12.703 | 0.274 / 0.513 |

The three-cascade default median fell by 2.950 ms (36.0%) in InitViews
and 2.831 ms (49.4%) in GBuffer. The old GBuffer path spent 2.666 ms
constructing options including 2.621 ms in 512 backend environment reads.
The new query signature removes that construction site. Each default
still issued 512 GBuffer queries and built 512 layouts for **one** ordered
shader tuple per frame. One separate shadow section brought the family
total to 513. All static cases reported 1,536 shadow command hits, zero
misses, 512 unique casters and 1,536 memberships.

| Three-cascade GBuffer, nested ms | Before | After |
| --- | ---: | ---: |
| Material shader query | 2.422 / 3.277 | 2.299 / 4.646 |
| Layout construction | 2.285 / 3.071 | 2.175 / 4.406 |
| Reflection copies and binding overrides | 0.537 / 0.783 | 0.490 / 1.011 |
| Binding and push range merge | 1.470 / 2.018 | 1.454 / 2.924 |
| Subsequent pipeline preparation | 0.304 / 0.436 | 0.310 / 0.639 |

Layout construction accounts for about 75% of the new GBuffer median
and 41% of InitViews by ratio of medians. Temporary destruction is inside
the layout timer. Other new default medians were 0.004 ms for scene
update, 0.855 for collection, 0.445 for material inputs, 0.137 for GPUScene
collection, 0.0004 for upload and 0.101 for pass setup. Warm executor
fence deltas were zero. This says nothing about other waits or dirty uploads.

**Controls.** Count distinct exact shader object pointers in frequency
slots within each RT marker interval, resetting between intervals. The
reuse probe copies a previously built descriptor for equal tuples in the
same interval. It preserves all shader queries, including fixed-stage
lookup. It assumes stable shader lifetimes during that interval. The first query of each
interval clears the previous entries before comparing keys. The probe is unsuitable
as a persistent cache. The default also pays for tuple counting and
saving the first descriptor. Each reused warm static GBuffer interval
built one layout and copied 511 (0.095 ms for copies at three cascades).
The separate early selection control retained all 512 bindings and made
zero GBuffer queries. These savings overlap.

Cold InitViews measured 55.349 → 46.545 ms before and after. Static range
construction measured 40.318 → 32.963 ms. Both issued 1,536 queries for
three distinct tuples. Layout construction within the new range cost
7.724 ms. The reuse control built three layouts there in 0.027 ms and
range construction measured 23.614 ms. Early static selection still has
to populate the cold cache.

**Dynamic check.** With 704 static and 320 dynamic providers, both
policies selected static bindings early. Every three-cascade frame still
queried 320 dynamic GBuffer combinations and 320 shadow combinations per
cascade. Reuse reduced 1,280 builds to four, one per measured interval,
with 1,276 descriptor copies. This does not establish four globally
distinct tuples. Shadow telemetry stayed at 2,112 hits, 960 misses,
1,024 unique casters and 3,072 memberships.

| Mixed, 3 cascades, ms | Early static | Early static plus layout reuse |
| --- | ---: | ---: |
| Layout builds across family | 2.718 / 5.495 | 0.028 / 0.043 |
| GBuffer preparation | 2.013 / 4.333 | 0.665 / 0.801 |
| Section preparation | 3.157 / 8.659 | 1.665 / 2.524 |
| Command selection and binding | 5.361 / 12.995 | 5.205 / 6.612 |
| InitViews | 16.162 / 43.127 | 12.217 / 22.428 |

**Limits.** The two revisions ran in blocks. GPU utilization sampled
before launches ranged from 5% to 100%. The new default three-cascade
InitViews run medians ranged from 5.229 to 7.122 ms and p95 from 6.086
to 13.790 ms. Both static controls reduced GBuffer work but their
three-cascade total medians exceeded the new default. Mixed reuse lost
the second pair in total time. Treat timings as diagnostic. Work counts
are the stronger evidence. No FPS, tail improvement, pixel equivalence or
performance acceptance follows from these probes.

**Why the layout repeats.** In Durin, `PrepareGBufferPipelines_RenderThread`
can resolve a section before selecting its final cached command.
`ResolveGBufferPipeline` reaches `FMeshPassProcessor::PrepareShaders` and
`FMaterialShaderMap::TryGetShaders`. The latter collects stage owners and
shader pointers, then always builds a value-owned layout in the new
`FMaterialShaderSelection`. `RenderCore/Private/Shader/ShaderMap.cpp`
copies each reflection and resolves binding-type overrides by set and
binding. `ShaderPipelineLayout.cpp` merges matching slots, checks type,
array length, shape and constant layout, combines visibility, validates
push ranges and sorts the result. `MakeMinimalInitializer` copies the
layout before pipeline state interning. Neither a later pipeline ID hit
nor a command hit removes the earlier CPU work. The general shader map's
merged layout cannot substitute for a selected subset. Material maps use
`InitializeContent` and a fixed vertex stage can come from a different map.

**Local UE 5.8 comparison.** Paths below are relative to
`D:/Programs/UE_5.8/Engine/Source/Runtime`.

- `Renderer/Private/SceneVisibility.cpp:1269`, `AddCommandsForMesh`,
  resolves eligible static command indices to state buckets or draw lists
  and writes visible references. The uncached branch records build requests.
- `Engine/Private/Materials/MaterialShared.cpp:3956`, `TryGetShaders`,
  selects the material or vertex factory map, a pipeline or individual
  type/permutation entries, and fills shader references. It does no
  cross-stage descriptor merge.
- `RenderCore/Private/Shader.cpp:801` builds `ParameterMapInfo`.
  `Renderer/Public/MeshDrawShaderBindings.h:20` references that shader-owned
  data. `Renderer/Private/MeshPassProcessor.cpp:610` sizes per-frequency
  bindings. This still costs per-command work.
- `VulkanRHI/Private/VulkanPipeline.cpp:2506,2822,2409` finalizes descriptor
  bindings during pipeline processing and uses `FindOrAddLayout` to reuse
  compatible device layouts. This does not guarantee a free PSO lookup.

**Proposed contract and order.** Keep P4 production work behind P1–P3.

1. For static hits, select the exact retained variant once target count and
   depth state are known. Carry the command reference into visibility and
   binding. Check generation, source, declaration, factory, material map,
   readiness and render state before reuse. Preserve explicit missing,
   pending, failed and stale outcomes. Avoid a second lookup or shader
   query for a validated hit.
2. The separate shader contract change implemented the pipeline preparation
   boundary described in the [follow-up](#stage-0-pipeline-layout-follow-up-2026-12-16).
   Recheck it when changing P3 setup concurrency and P4 command selection.
3. Compare visible IDs, order, pixels, memory and p95 before promoting
   early selection. A static hit should need zero layout lookups. Dynamic
   merges should scale with distinct live combinations per ownership
   scope, independent of primitive count.

**Local receipt.** All 18 instrumented cases passed on the Stage 0
Release Vulkan configuration with two scheduler workers and threaded RHI.
`Build/LayoutStage0/` holds both patches relative to clean `d207fbea0`,
the scripts, raw CSV pairs, XML, CTest logs, adapter samples and
`result.json`. Apply only one patch at a time. `pre.patch` includes the
Engine reversal. From the checkout root use `run.ps1` in that directory
with its comma-separated list argument. Run `pre1,pre2,pre3` on the old
patch. On `post.patch` run `post1,reuse1,early1,reuse2,early2,post2,early3,post3,reuse3`.
Use `mixed.ps1` on the same patch for
`mixearly1,mixearlyreuse1,mixearlyreuse2,mixearly2,mixearly3,mixearlyreuse3`.
Use fresh output names or a fresh evidence directory. Run `stats.py`
before `compare.py` and `comparemix.py` there. `audit.py` checks per-frame
counts and execution settings across 4,320 warm families. Summary times
are in microseconds. After removing all probes, the stock Release
`ProfilesFrozenHighOverlapPreparationFixture` and
`ConsumesReadyMainViewOcclusionAndKeepsShadowCasters` cases passed.

#### Stage 0 pipeline layout follow-up, 2026-12-16

The [material shader contract](../../../Runtime/Rendering/Materials/MaterialShaderStages.md#atomic-admission)
now separates stage lookup from graphics pipeline preparation. Shader-owned
CPU binding data supplies identity and lifetime for layout reuse. This
supersedes the proposed explicit device-generation tracking. The descriptor
owns no device handles. Ordinary RHI teardown remains in scope. Recovery
from device loss is outside the shader contract. That measurement preceded the static command migration.

The same 512-static fixture ran three times with the default command policy.
A temporary RT counter measured requests and cache misses at
`FRHIShaderBindingLayout::GetGraphicsPipelineLayout`. The first family
merged three pairs during static cache construction. All 720 measured
families (120 per cascade configuration per run) requested 512 GBuffer
layouts and one shadow layout, with **zero merges**. Each run retained
1,536 shadow hits, zero misses, 512 unique casters and 1,536 memberships.
This is the pre-migration reference for static hits.

| Warm diagnostic, median / p95 ms | InitViews | GBuffer preparation |
| --- | ---: | ---: |
| One cascade | 1.715 / 2.292 | 0.392 / 0.472 |
| Three cascades | 6.186 / 11.699 | 0.879 / 1.679 |

Use the previous aggregation method. Three-cascade InitViews run medians
ranged from 2.664 to 6.767 ms. The counters replace the earlier nested
timers, and host load varied. Compare work counts with the earlier
baseline. These timings do not qualify an end-to-end gain.

Local receipt at `Build/LayoutVerify/` includes `verify1–3` CSV,
CTest and XML files, `probe.py`, `run.ps1` and `report.py`. The probe uses
`Build/VisibilityBreakdown/initial.patch` for outer markers. The final two
CSV fields count RT layout requests and merges within each interval.
No probe or diagnostic cache policy ships with this change. After probe
removal the stock Release high-overlap case passed. The Release build,
shader and material suites, renderer scene contracts, RHI pipeline
creation and Vulkan integration tests passed. Focused Vulkan cases
covered map replacement during recording, fixed vertex permutations,
PSO precache and feature-level selection. Metal execution remains unverified.

#### Stage 0 static command follow-up, 2026-12-16

The [static command migration](../../UEStaticMeshCommandSelection.md#stage-2-consume-retained-receiver-commands)
changes command consumption on top of `f0952aa9f`. The same Release Vulkan
fixture ran three times with 512 static meshes. Temporary render-thread
counters covered `FMaterialShaderMap::TryGetShaders` and
`FRHIShaderBindingLayout::GetGraphicsPipelineLayout` inside InitViews.
Each first family made 1,536 shader queries in static command publication.
Every measured family made **zero shader queries and zero layout requests**,
including shadow preparation. Each three-cascade run reported 1,536 shadow
hits, zero misses and 512 unique casters across 1,536 memberships.

| Warm diagnostic, median / p95 ms | InitViews | GBuffer preparation |
| --- | ---: | ---: |
| One cascade | 1.674 / 2.304 | 0.110 / 0.184 |
| Three cascades | 2.435 / 2.955 | 0.112 / 0.142 |

Values are medians of three run statistics. Each configuration discarded
the initial family and 30 warmups before measuring 120 families per run.
Use counts for comparison. Variable host load precludes budget acceptance.

A mixed control before the final submission cleanup retained 704 static
meshes and built 320 dynamic draws per pass. All 240 warm families made
320 GBuffer requests of each kind and 320 more per shadow cascade. Three
cascades yielded 2,112 shadow hits and 960 misses across 3,072 memberships.

Local evidence in `Build/StaticVerify/` includes `final1–3` and `mix1` CSV,
CTest and XML files. `report.py` summarizes per-family counts and timings.
The final CSV columns count layout requests and shader queries respectively.
Instrumentation was removed before stock validation.

#### Stage 0 material group follow-up, 2026-12-16

Compared `d9e71be74` with combined group collection using identical timers
around BeginInitViews through EndInitViews and each receiver and cascade
call to `PrepareDrawCommands_RenderThread`. The latter includes pass
relevance, uniform resolution and command binding. Sum calls per family
before computing combined statistics. File output follows the timers.

Win64 Release Editor, Vulkan, RTX 3090, 512 static meshes, frozen high
overlap. Three runs before, then three after. Each configuration discarded
the first family and 30 warmups and measured 120 families per run. Report
the median of run medians and the median of nearest-rank p95 values in ms.
Every three-cascade run reported 1,536 shadow hits, zero misses, 512 unique
casters and 1,536 memberships.

| Cascades | Group collection | InitViews | Receiver | Shadow sum | Combined commands |
| ---: | --- | ---: | ---: | ---: | ---: |
| 1 | Separate | 1.524 / 1.836 | 0.067 / 0.081 | 0.074 / 0.091 | 0.1414 / 0.1716 |
| 1 | Combined | 1.464 / 1.958 | 0.065 / 0.080 | 0.070 / 0.104 | 0.1350 / 0.1823 |
| 3 | Separate | 2.154 / 5.357 | 0.074 / 0.137 | 0.159 / 0.328 | 0.2354 / 0.4712 |
| 3 | Combined | 2.086 / 3.232 | 0.073 / 0.119 | 0.155 / 0.285 | 0.2272 / 0.4016 |

Combined command medians fell by 6.45 and 8.20 microseconds. The change
removes the separate request walk and readiness count plus a draw scan per
failed group. The warm fixture exercises the first two savings only.
InitViews medians moved by 60 and 68 microseconds. Most of that difference
lies outside the command timers. One-cascade p95 increased. Three-cascade
baseline p95 ranged from 2.819 to 9.908 ms. Host load and run order limit
attribution. Keep the quiet-lane acceptance check open.

Historical InitViews medians for one / three cascades were 7.242 / 8.194 ms
before the shader options change, 4.425 / 5.244 after it, 1.715 / 6.186
after layout reuse and 1.674 / 2.435 after initial static selection.
Earlier probes measured different substeps and ran under different load.
Index selection and direct borrowing are included together in the new
baseline. Their earlier probes measured counts only.

Local evidence in `Build/GroupStage0/` includes `before1–3` and `after1–3`
CSV (InitViews, receiver, shadow sum in ns), CTest and XML, adapter samples,
`summary.py`, `probe.py`, `test.patch` and `run.ps1`. Removed the instrumentation
before stock validation.

#### Stage 0 after combined command preparation, 2026-12-16

Base `67142474b`, after the static command changes were rebased onto
`b8838cd59`. The largest warm static cost is creating and resolving
per-view mesh inputs on the RenderThread. With dynamic providers the
largest cost moves to vertex binding during command construction. First
publication has a separate cost profile. Keep the Stage 0 gate open until
P3 and a quiet run are available.

**Method.** Used the same Win64 Release Editor Vulkan high-overlap fixture
on an RTX 3090. Three runs per input with 120 measured families per cascade
count after one initial family and 30 warmups. Each cell is the median of
run medians in ms. The final column uses the median of run p95s. First
publication is family zero of the one-cascade run only. Markers partition
BeginInitViews through EndInitViews on the RenderThread. Worker durations
are never added to this wall clock. Separate component medians need not
sum to the total.

| Warm input | Cascades | Scene update | Visibility and lights | Mesh collection and resolution | Task joins | GPUScene collection | Upload entry | Command preparation | Pass setup | InitViews | p95 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 512 static | 1 | 0.002 | 0.063 | 0.965 | 0.147 | 0.060 | 0.0003 | 0.137 | 0.045 | 1.440 | 2.313 |
| 512 static | 3 | 0.003 | 0.092 | 1.431 | 0.064 | 0.135 | 0.0003 | 0.228 | 0.086 | 2.074 | 3.606 |
| 1,024 static | 1 | 0.003 | 0.110 | 2.023 | 0.229 | 0.117 | 0.0003 | 0.290 | 0.082 | 2.914 | 3.451 |
| 1,024 static | 3 | 0.003 | 0.156 | 2.830 | 0.111 | 0.260 | 0.0004 | 0.493 | 0.163 | 4.061 | 6.127 |
| 704 static + 320 dynamic | 1 | 0.003 | 0.115 | 2.333 | 0.298 | 0.124 | 0.0004 | 3.308 | 0.137 | 6.403 | 7.304 |
| 704 static + 320 dynamic | 3 | 0.003 | 0.139 | 3.422 | 0.188 | 0.268 | 0.0004 | 6.396 | 0.260 | 10.743 | 14.027 |

Visibility includes caster discovery. Mesh time includes launches, finish
bookkeeping and view cleanup. Range cleanup after joins, deferred materials,
sky, remaining features and temporal work are included in totals only.
The 512-static totals agree closely with the previous 1.464 / 2.086 ms
medians. The mixed three-cascade run medians were 10.632, 21.349 and
10.743 ms. GPU utilization reached 100% in launcher samples. Use these
data to prioritize work, not to infer a speedup or a stable tail budget.

**Scene update and GPUScene.** First publication of 512 primitives took
26.620 of 29.379 ms in InitViews. CPU scene edits took 1.209 ms. Deferred
command capture, serial range builds and publication took 0.343, 21.646
and 3.178 ms. Dirty GPUScene update scheduling took 0.106 ms. This measures
CPU submission only. No warm family in the table rebuilt the static list
or submitted a dirty GPUScene update. The dynamic control changes the mesh
provider while retaining scene primitive IDs. It does not measure streaming
or transform churn.

In a separate 512-static three-cascade split, the factory and instance
count walk took 0.063 ms, persistent record resolution 0.071 ms and commit
0.003 ms. `CollectGPUScenePrimitives` calls `FindMeshVertexFactory` per
draw before walking primitives. Carry GPUScene support from the admitted
factory and compute the required instance range when emitting draws.
Preserve per-view dynamic offsets, persistent ID validation and the
freeze boundary. The upload early return offers negligible savings.

**Static collection.** With three cascades, 1.431 ms is about 69% of
InitViews. Input gathering took 0.109 ms, batch collection 0.728 ms,
resolution 0.406 ms, launching mesh work 0.052 ms and the receiver return
and view cleanup interval 0.109 ms. For one cascade batch collection and
resolution took 0.455 and 0.314 ms. An independent count run verified
the following for every measured 512-static three-cascade family.

- Receiver and cascades made 2,048 admission visits and 2,048 static fact
  hits. The receiver still captured, validated and allocated 512 snapshots
  through `GetAdmittedStaticBatch`. Cascades reused those admissions.
- The receiver and first cascade found 1,024 stable section entries but
  created 1,024 view-family resolved section arrays and called
  `ResolveMaterial` 1,024 times. This counts lookups, not distinct materials.
  Cascades two and three reused 1,024 resolved shadow batches in total.
- The retained command path still follows these steps. Moving stable
  admission and pass facts to publication can avoid the intermediate
  snapshots and section arrays for ordinary static hits. Preserve current
  owner/list, LOD, purpose, material identity and uniform readiness.
  Invalidate on publication changes. Read current transforms, bounds,
  instance data and bias separately. Keep actual dynamic input validation.

**Synchronization.** The join timer includes completion checks, task
execution by the caller and parking. The parked interval measures
`ParkingLot::WaitUntil` when `bDidWait` is true. It includes wake latency.
The execution counter covers task bodies invoked on the RenderThread.
Do not infer worker queue delay from either number.

| Warm input, three cascades | Join wall median / p95 µs | Parked median µs | Caller task bodies median µs | Range waits per family |
| --- | ---: | ---: | ---: | ---: |
| 512 static | 63.5 / 175.0 | 59.0 | 0.0 | 0 |
| 1,024 static | 111.4 / 263.1 | 101.8 | 1.2 | 1 visibility |
| Mixed | 188.3 / 386.5 | 104.4 | 68.5 | 1 visibility + 4 LOD |
| 320 splines, one diagnostic run | 233.0 / 406.6 | 101.5 | 103.8 | 4 LOD + 4 validation |

Of 1,440 explicit mesh completion waits in the 512-static three-cascade
sample, 1,090 were already ready, six entered incomplete on cascade two
and 344 on cascade three. All 7,200 destructor checks were ready and cost
about 2 µs per family combined. With one cascade, 357 of 360 shadow joins
entered incomplete and two receiver joins entered incomplete. Parking
rose to 144.3 µs. Later cascades provide overlap even though they add work.
Forcing only mesh chunk preparation inline changed InitViews medians from
1.440 to 1.692 ms and 2.074 to 2.505 ms. Keep parallel chunks. Move joins
to actual consumers and remove redundant successful-path drains only
with cancellation and partial-launch cleanup covered.

Mixed geometry records bypassed snapshot validation. The spline control
confirmed the separate validation threshold. No warm sample in the main
table entered the occlusion readback wait or increased synchronous RHI
operations or executor wait time. This fixture cannot clear pending-history
risk. Retain the separate readback qualification in Stage 3.

**Pass setup and dynamic work.** For 512 static meshes and three cascades
the 0.086 ms setup interval includes 0.013 ms admission, 0.026 ms payload
generation, 0.014 ms sorting and 0.020 ms grouping. Receiver and cascade
command preparation occur earlier and took 0.072 and 0.154 ms. In the
mixed case each family had 2,112 shadow hits and 960 expected misses.
Including the receiver, 1,280 dynamic builds were required. Separate
nested timing runs measured the following three-cascade medians. Each
row has its own instrumentation overhead. Do not add rows together.

| Scope | Components in ms |
| --- | --- |
| Dynamic misses | Vertex declaration 0.046, pipeline resolution 1.005, command build including checks 4.903 |
| Command construction | Selection and validation 0.174, geometry 0.466, vertex bindings 3.972, fragment bindings 0.196, finalization 0.048 |
| Vertex bindings | Factory preparation 0.424, filtering 0.421, surface binding layout construction 2.449, material application 0.307 |

`PrepareMeshVertexMaterial` copies accepted bindings, removes factory
resources and constructs `FCompiledSurfaceBindingLayout(Remaining)`.
The vertex probe recorded 1,280 such constructions per mixed warm family
with three cascades. A separate static run recorded 3,584 constructions
during first publication (8.432 ms in that run) and none in warm frames.
This is shader parameter metadata, distinct from the RHI pipeline layout.

**Follow-up ownership.** The [renderer roadmap](../../../Roadmaps/UE58RendererArchitecture.md#milestones)
owns sequencing. Recheck the mixed and cold work counts after vertex layout
preparation changes. Compare persistent and dynamic instance mapping under
dirty transforms, partial failures and low shadow overlap after P3. Measure
worker queue delay separately from RenderThread waits. Preserve the inline
control and failure and cancellation drains.

**Receipt.** Local `Build/PostInit/` contains the CSV, CTest, XML and
adapter logs, probe sources, instrumented snapshots and analysis scripts.
`report.py` and `audit.py` use `base1–3`, `baseinline1–3`, `large1–3` and
`mix2–4`. Exclude `mix1`, whose static-only assertion rejected the expected
dynamic misses. Subsequent mixed runs checked exact hits and misses at both
cascade counts. `spline1` checks wait sites only with instancing disabled.
`hot.py` checks section counts and dynamic costs in `basehot1–3`,
`mixhot1–3` and `mixpiece1–3`. `vert.py` uses `basevert1` and `mixvert1–3`
with a timed copy of the vertex helper. The detailed runs are separate
from the baseline. All probes were removed and the original high-overlap,
five-box and ready-occlusion directional qualification cases passed.

### Stage 1: Make visibility and relevance view-owned

Depends on Stage 0 and P1–P3. Establish inline semantics first.

- [x] Move the frustum mask, counts and candidates from shared scratch
  into `FViewInfo::Logical.Visibility`. Reset on every classification.
- [x] Allocate post-occlusion `PrimitiveVisibilityMap`, definite visibility
  bits and `PrimitiveViewRelevanceMap` for the stable packed scene range. Allocate
  static mesh visibility by mesh index where consumed. Reset on view reuse.
- [x] Scene.cpp maintains packed bounds and compact visibility flags on
  insertion, swap removal and updates. It also publishes occlusion eligibility.
- [x] Extend those flags with stable participation facts. Derive draw,
  static, dynamic, main and shadow relevance from existing providers. Keep
  policy per view and preserve hidden, disabled culling and invalid input rules.
- [x] Write whole words and range-local counts. Materialize candidate pointers
  by iterating set bits. Main views, HitProxy and environment captures use
  the same classifier. Per-primitive classifications are diagnostic only.
- [x] Distinguish frustum survivors, occlusion rejects, visible and draw-relevant
  primitives. Migrate public statistics, overlays and benchmark consumers
  together. Check count conservation before pass expansion.

#### Stage 1 completion, 2026-12-19

On base `6abd945fb`, Win64 Release DurinEditor `all` passed. The packed
order test compares the inline classifier, selected scene pointers and
the same ID oracle used before this change at 1,025 and 1,024 entries.
It includes empty input, a partial word, alternate views and swap removal.
Proxy replacement covers shadow-only and main-only relevance. Vulkan
coverage checks dynamic providers, the four-section static mask, delayed
feedback and reordered IDs. No legacy selection switch remains.

Threaded RHI passed 398 cases across RendererSceneContractTests,
StaticMeshRenderPreparationVulkanTests, DirectionalShadowBaselineVulkanTests,
MaterialRenderingVulkanTests, StaticMeshRenderPreparationQualificationTests,
ViewportTests, RoadViewportQualificationTests, SkyBoxVulkanIntegrationTests
and EngineViewportHeaderTests. The first three passed 206 cases with
inline RHI and inline mesh preparation. Reports and CTest logs are under
`Build/P4Threaded*` and `Build/P4Inline*`. See `Build/P4Stage1All.log`.

The opt-in occlusion benchmark hit the existing open-query assertion at
`QueueCommandList`. Its CSV now reports `gbuffer_gpu_ns` from the pass
sample channel. Whole-view GPU times are not comparable. Drain all
queries outside measured frames. With `DURIN_OCCLUSION_CSV` set, the
two CSVs agree on all 1,440 rows of visibility, preparation and section
counts. For 512 frustum survivors, history retained one receiver at high
overlap and 512 at low overlap. Both controls retained 512. Pixel replay
passed in both modes. These are correctness checks on a shared host.
The quiet timing gate remains open.

#### Frustum mask implementation and checks, 2026-12-19

On base `4c850a85b`, the view owns the pre-occlusion mask as in the
per-view storage model of UE 5.8.2 SceneRendering.h. Durin still filters
a compact pointer list for HZB. Preserve the mask for independent counts.
Classification keeps the 1,024-primitive task threshold and eight-task
limit. A retried range overwrites its words and counters.

Win64 Release DurinEditor, RTX 3090. RendererSceneContractTests passed
185 cases, including the new 1,025-entry test with two views, a partial
word, empty input and swap removal down to 1,024. All 14
StaticMeshRenderPreparationVulkanTests passed. DirectionalShadowBaselineVulkanTests
passed the five-box, frozen overlap and ready-occlusion caster cases.
The two profiles retained 10 and 384 command hits respectively with no
misses. The opt-in occluded/exposed benchmark skipped on the baseline.

Diagnostic only. Each profile used 30 warmups and 120 samples per
configuration. High-overlap three-cascade logical p95 was 0.387 ms
before and 1.200, 1.416 and 1.387 ms after. The timer starts after
main visibility and includes cascade completion. The increase also
appears in static/spline preparation. Three additional reference runs
followed by three restored candidate runs gave p95 values of
0.341/0.992/1.028 and 0.344/0.686/0.843 ms respectively. Their medians
were 0.297–0.301 and 0.294–0.298 ms. Both versions varied. The increase
did not reproduce consistently. Quiet alternating runs remain open.
Local `Build/` reports and CTest logs use prefixes `P4Before`, `P4ViewTests`,
`P4After`, `P4Repeat2–3`, `P4Control1–3` and `P4Final1–3`.

### Stage 2: Launch visibility from scene update

Depends on Stage 1.

- [x] Add `LaunchVisibilityTasks` and family-owned `FVisibilityTaskData`.
  Stabilize scene arrays and view matrices before dispatch. Retain inputs
  until all readers finish. Remove stack captures and shared mutable scratch.
- [x] Launch light visibility and word-aligned frustum ranges for all views
  before consuming any one view. Chain range continuations with existing task
  prerequisites. Reduce private counts in stable order. Signal empty ranges,
  failures and inline execution through the same completion contract.
- [x] Replace the immediate classification join. Keep the legacy whole-batch
  occlusion consumer as the only temporary whole-view boundary until Stage 3.
  Route owner-thread work through `ProcessRenderThreadTasks`. Drain work on
  cancellation, graph abandonment, failed view submission and teardown.

Exit with a deterministic barrier test delaying command publication while
frustum work and another view advance. No command reader may see unpublished
data. Verify no writes to shared bit words and no leaked work on early exit.

#### Stage 2 completion, 2026-12-19

UE 5.8.2 CL 56702186 separates launch, render-thread processing and finish
in `Renderer/Private/SceneVisibility.cpp`. Durin uses those boundaries in
`BeginInitViews`. The family waits for lights before sorting and gathers
ordered candidates only when each view reaches the legacy HZB consumer.
Scope exit drains outstanding readers even when collection stops early.

The two-view publication test completed both frustum continuations while
the cache gate held a dependent command reader. Releasing the gate let
the reader observe the published command. Contract tests compared inline
and scheduled results in reverse view order across 1,025 primitives,
including a partial final word, empty input and abandoned work.

Win64 Release DurinEditor on RTX 3090 Vulkan passed 224 cases across eight
threaded RHI targets and 206 cases across three inline RHI targets with
inline mesh preparation. See local `Build/P4S2Final`, `P4S2Scene` and
`P4S2Inline` CTest logs. Against `P4S2Before` at `6fb5a6a1b`, both modes
matched all 1,440 CSV rows for submitted, frustum-visible, culled, visible,
draw-relevant and prepared primitives and section counts. This single-view
fixture has 512 primitives and takes the inline frustum path. The shared
host had 26% GPU utilization before the baseline. Timing remains unqualified.

### Stage 3: Decouple occlusion history from GPU batches

Depends on Stage 2. Replace the batch boundary before streaming relevance.

- [x] Key history by view state and stable primitive identity. Store producing
  frame, bounds validity and test index with the producing slot. Retire removed
  identities and expire stale entries. A new frustum member starts visible.
  Remove `SameMembers`, `CandidateOrder` and whole-set remapping.
- [x] Separate eligibility to be occluded from depth contribution and depth
  stability. Exclude non-main-pass objects before main depth testing. Keep
  independent shadow eligibility. Retain global invalidation when a changed
  occluder can expose other objects. Narrow it only with proven coverage.
  Untrusted depth writers still invalidate affected feedback unless isolated.
- [x] Map completed previous-view feedback once on RenderThread and expose
  immutable results to ranges. Pending, unavailable, stale or over-budget
  results leave untested objects visible. Keep in-flight slots alive. Publish
  only complete successful depth draws. Remove the normal `Readback.Wait`
  and list erase. Preserve cut, rebase, generation and projection resets.
- [x] Test camera motion, reordered and changing membership, moving walls,
  mixed unsupported geometry, material depth changes, slot exhaustion, failed
  draws and delayed readback. Track history hits and additional draws so that
  dropping every result cannot pass as an optimization.

Exit when unchanged eligible members retain valid history across frustum
churn, unsafe history fails open, and a pending copy cannot block InitViews.
Keep the current depth tiles for this migration. Multi-mip HZB and GPU
instance occlusion are separate follow-ups after CPU qualification.

#### Stage 3 completion, 2026-12-19

UE 5.8.2 uses `FPrimitiveOcclusionHistoryKey` and a producing HZB test
index in `Renderer/Private/SceneVisibility.cpp`. Its `SceneOcclusion.cpp`
can block in `FHZBOcclusionTester::MapResults` or wait on the tail of the
feedback ring. Durin snapshots one ready result before range launch.
Each view owns a bounded history of ID mappings through its three slots.
Ranges write survivor and definite masks directly and build the next
tests, including bounds of previously occluded receivers. Collection
still waits for the reduced view before gathering survivors for Stage 4.

The first threaded replay at base `19d2df4cc` with the initial Stage 3
changes accepted only the preceding submission. All 717 produced copies
in enabled blocks became ready after two or three frames. History hits
were zero. The final policy allows a static camera to cross pending
copies within the ring only for continuously tested IDs and compatible
view and scene keys. A moving camera still requires the preceding
submission. A gap, failed copy or unsafe depth forces conservative
visibility. See [persistent view state](../../../Runtime/Rendering/Scene/PersistentViewState.md#main-view-occlusion-history).

Deterministic tests cover reordered, disappearing and returning IDs,
static and moving cameras, independent views, invalid projections,
generation changes, delayed and failed copies, ring exhaustion, the
4096-test budget, unsafe depth writers and incomplete draws. The Vulkan
replay retains pixel comparisons, caster independence, moving walls,
material and instance updates, cuts and rebases. The opt-in CSV records
`history_hits` and requires actual culling in every enabled high-overlap block.

Win64 Release DurinEditor on RTX 3090 Vulkan passed 225 tests across
eight threaded RHI targets and 207 across three inline RHI targets
with inline mesh preparation. Local reports use the `Build/P4S3Final`
and `Build/P4S3Inline` prefixes. Each CSV contains 1,440 measured frames.
Each row below aggregates 360 frames with occlusion enabled.

| RHI and overlap | Frames with hits | Primitive hits | Culled | Prepared sections | Extra sections vs Stage 2 |
| --- | ---: | ---: | ---: | ---: | ---: |
| Threaded high | 349 | 178,688 | 178,339 | 5,981 | 5,621 |
| Threaded low | 351 | 179,712 | 0 | 184,320 | 0 |
| Inline high | 360 | 184,320 | 183,960 | 360 | 0 |
| Inline low | 360 | 184,320 | 0 | 184,320 | 0 |

Stage 2 waited for feedback and prepared one section per high-overlap
frame. The threaded replay drew 511 additional receivers on each of
11 frames without usable results. Disabled blocks prepared 184,320
sections each. These work counts do not establish a frame-time improvement.

### Stage 4: Stream relevance and dynamic gathering into pass setup

Depends on Stage 3 and the published command and pass interfaces.

- [x] Feed surviving ranges directly to `ComputeRelevance`. Select LOD once
  per applicable view and primitive. Reuse published geometry and vertex
  factory facts. Keep view-dependent material and dynamic input checks.
  Replace the standalone LOD and input validation joins at migrated callers.
- [x] Emit per-pass static references or explicit build requests. Separate
  common geometry validity from actual pass support. Remove the Forward
  prerequisite from collection, processor admission and matching PSO
  selection together. Test a GBuffer-only factory and unsupported variants.
- [x] Check the [layout work counts](#stage-0-shader-contract-remeasurement-2026-12-16)
  when integrating cached references and build requests. Verify static
  hits bypass shader selection and measure dynamic layout reuse separately
  from command binding. Coordinate ownership with P1 and P3.
- [x] Repeat the [post-refactor counters](#stage-0-after-combined-command-preparation-2026-12-16)
  for batch capture, validation, resolved sections and vertex surface layouts.
  Preserve independent dynamic, spline and material replacement controls.
- [x] Gather dynamic indices in packet-local buffers with view membership.
  Dispatch immutable providers on workers and service thread-bound callbacks
  on RenderThread. Merge in deterministic order. Use `FinalizeRelevance`
  and `FinishGatherDynamicMeshElements` to feed P3 directly. Preserve late
  material discovery and the family GPUScene upload dependency.
- [x] Remove duplicate participation checks, repeated element support queries
  and intermediate copies made obsolete by this switch. Keep P5/P6 resource
  admission where those consumers still need it. Document each remaining
  adapter with its removal owner.

Exit when a completed range can advance while an unrelated range is delayed,
and setup cannot run before its own inputs. Verify static hits, dynamic
requests, unsupported passes, fallback and ordering against the baseline.

#### Stage 4 completion, 2026-12-19

On base `d65d8ed57`, receiver ranges compute relevance, projection and LOD
from the surviving bits. The local UE 5.8.2 reference was
`Renderer/Private/SceneVisibility.cpp`, especially
`FRelevancePacket::ComputeRelevance`, `GatherDynamicMeshElements` and
`FinishGatherDynamicMeshElements`. Durin uses a per-view range and explicit
`FParallelMeshBatchProvider` opt-in. The procedural fixture exercises worker
collection. Spline and explicit instance callbacks remain on RenderThread.
The 1,025-primitive test holds range two while range zero finishes. A
separate publication gate lets two views finish classification while their
static references still wait for the cache.

Each reference carries the selected mesh index and published variant mask.
Late material discovery, uniform identity and the family GPUScene upload
still precede P3 command setup. P3 owns binding-aware cache selection and
dynamic builds. P1 owns shader layout reuse. GBuffer-only factories now
prepare lit draws independently of Forward, with wireframe and shadow
rejection covered alongside PSO selection and material replacement.

Win64 Release DurinEditor, threaded Vulkan, RTX 3090. Representative warm
families from `Build/P4S4Counts-CTest.log` used `DURIN_MESH_WORK_COUNTS=1`.
This diagnostic selects 512 primitives for the high-overlap shadow fixture.
Layouts count distinct vertex layout addresses used by bindings per family.

| Family | Captures / validations | Dynamic input checks | Static fact hits | Resolved sections | Cached draws | Builds | Shader selections | Bindings | Layouts |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Static, three cascades | 512 / 512 | 0 | 2,048 | 1,024 | 2,048 | 0 | 0 | 0 | 0 |
| Mixed GBuffer and spline | 3 / 3 | 0 | 6 | 5 | 5 | 2 | 2 | 2 | 1 |
| Independent dynamic geometry | 0 / 0 | 4 | 0 | 0 | 0 | 4 | 4 | 4 | 4 |

Static hits bypass shader selection. The mixed family binds one layout
twice. Static snapshot and resolved section counts match Stage 0. P5/P6
still consume those adapters for resource admission. Stage 5 owns the
remaining cascade LOD path, per-view completion and publication drain
before GPUScene slot changes or early exit. Work counts do not establish
frame-time improvements.

Win64 Release DurinEditor passed 550 tests across 14 threaded RHI targets
and 217 across five inline targets with inline mesh preparation. Reports
use `Build/P4S4Final`, `P4S4Check` (RenderContract and RDG), `P4S4Inline`
and the separate final `P4S4GBuffer` and `P4S4GBufferInline` reruns.
Win64 Debug DurinGame passed eight material draw replays using the exported
Editor corpus (`Build/P4S4Game.xml`).

GBuffer qualification reads transient AO through a staging copy and queries
device properties on the RHI owner. An enclosing view timing query keeps RDG
recording on the opening list. GPU budgets in this target emit observations.
The half/full GTAO median ratios were 68.13% threaded and 67.21% inline
against the 65% reference. Pixel, memory, route and sample validity checks
remain mandatory. Quiet-host performance qualification remains open.

### Stage 5: Integrate cascades and retire redundant waits

Depends on Stage 4.

- [x] `PrepareDirectionalShadowCasterTable` in DirectionalShadowView.cpp
  traverses scene primitives once per light, independently of the receiver list.
  RendererSceneContractTests.cpp covers off-camera casters and cascade masks
  in `DirectionalShadowCandidatesStartFromSceneAndKeepRelevantOffCameraCasters`
  and `DirectionalShadowCasterTableBuildsZeroThroughAllCascadeMasksOnce`.
- [x] Filter stable cast intent before projection. Preserve per-cascade LOD.
  Schedule independent caster packets without serial LOD or input-validation
  joins inside the cascade loop. Measure overlap with receiver preparation
  on small and large scenes using the shared shadow fixtures.
- [x] Replace per-view receiver and pending cascade finish loops with consumer
  prerequisites. Eliminate repeated waits on completed children when a
  continuation covers them. Drain partially launched groups on failure.
  Delete `RunPreparationRanges` when the last caller moves. Keep one inline
  execution policy for small inputs and scheduler-off operation.
- [x] Make `Finish` the lifetime boundary for outstanding visibility work.
  Transfer recording inputs to P2/P3 before releasing packets. Move diagnostic
  reductions off the critical path where no readiness decision depends on them.

Exit when a delayed cascade cannot prevent independent collection, an
occluded receiver can still cast, and no migrated view or cascade waits per
range on RenderThread. List each residual join and its first required reader.

#### Stage 5 completion, 2026-12-19

Base `1a952e149`. The local UE 5.8.2 reference was
`Renderer/Private/ShadowSetup.cpp`, particularly
`BeginGatherShadowPrimitives`, `FinishGatherShadowPrimitives` and
`FilterDynamicShadows`. Durin keeps a single traversal per light. The
traversal skips non-casters before projection and records callback indices
for the render thread. Each fitted cascade owns an ordered candidate list.
Its worker selects static LOD and gathers immutable providers. The owner
gathers the remaining providers in deterministic order. Cast intent and
camera visibility are independent.

The default scheduling threshold is 256 inputs for both caster packets
and mesh preparation. Small inputs and scheduler-off runs use the same
inline implementation. `RunPreparationRanges` and `PrepareMeshViewFacts`
were removed. Draw construction applies cascade bias. Finalizers write to
stable view-plan slots, and telemetry publication reduces the preparation
counters only for observed families.

| Remaining synchronization | First required reader |
| --- | --- |
| Light visibility | Family light sorting and shadow selection |
| Per-view relevance event covering reduction and published references | Render-thread callbacks, conservative depth fallback and ordered receiver collection |
| Scene command cache retirement | GPUScene slot reuse or aborted submission cleanup |
| Outstanding caster packets across the family | Ordered render-thread admission into shared static, material and transform caches |
| Outstanding mesh finalizers across the family | GPUScene record counts and allocation before one upload |
| P3 command setup and P2 recording prerequisites | Command admission and recording consumers retain their own lifetimes |

`FVisibilityTaskData::Finish` releases range readers once collection has
transferred its inputs. Aborted launches drain uncovered workers. A completed
continuation covers its children. Auxiliary and HitProxy calls retain the
synchronous standalone result adapter. No migrated range has an individual
render-thread wait on the successful path.

Win64 Release DurinEditor, Vulkan on RTX 3090. Threaded RHI passed 239
tests across 12 targets (`Build/P4S5Verified.xml`). Inline RHI and inline
mesh preparation passed 211 tests across four targets
(`Build/P4S5Serial.xml`). Coverage includes a blocked first cascade while
the second finishes, cast-only and non-casting proxies, per-projection LOD
fallback, partial launch cleanup, scheduler shutdown and direct output
without a scheduler. Occlusion replay and shadow atlas checks passed.

The shared directional-shadow fixtures used `DURIN_SHADOW_OVERLAP=1`,
1920 × 1080, 30 warm-up frames and 120 measured frames per configuration.
The table reports per-packet medians in microseconds. Overlap measures the
intersection of packet gathering with receiver collection, resolution and
task launch. Three cascades yield 360 samples including empty packets.
Local logs are `Build/P4S5Large-CTest.log` and `Build/P4S5Serial-CTest.log`.

| RHI / mesh scheduling | Scene | Cascades | Overlapping packets | Gather µs | Overlap µs |
| --- | --- | ---: | ---: | ---: | ---: |
| Threaded / auto | Five boxes | 1 | 0 / 120 | 1.40 | 0 |
| Threaded / auto | Five boxes | 3 | 0 / 360 | 0.70 | 0 |
| Threaded / auto | 512 quads | 1 | 120 / 120 | 62.00 | 62.00 |
| Threaded / auto | 512 quads | 3 | 360 / 360 | 53.60 | 52.65 |
| Inline / inline | Five boxes | 1 | 0 / 120 | 1.20 | 0 |
| Inline / inline | Five boxes | 3 | 0 / 360 | 0.70 | 0 |
| Inline / inline | 512 quads | 1 | 0 / 120 | 48.40 | 0 |
| Inline / inline | 512 quads | 3 | 0 / 360 | 41.80 | 0 |

The small scene stayed inline. The large scene demonstrated concurrent
gathering. Multiple cascades can overlap the same receiver interval.
These instrumented runs changed both execution policies and cannot establish
frame-time savings. Stage 6 retains the quiet-host comparison.

### Stage 6: Qualify and hand off

Depends on Stage 5.

- [x] Run the qualification matrix. Compare with the applicable Stage 0
  baseline. Resolve regressions and verify actual overlap in traces.
- [x] Audit all workspace callers for obsolete helpers, flags and duplicated
  paths. Update [scene representation](../../../Runtime/Rendering/Scene/SceneRepresentation.md),
  [persistent view state](../../../Runtime/Rendering/Scene/PersistentViewState.md),
  [frame preparation](../../../Runtime/Rendering/Pipeline/RendererFramePreparation.md)
  and [static mesh rendering](../../../Runtime/Rendering/Scene/StaticMeshRendering.md).
- [x] Record evidence, remaining P5/P6 consumers and the P4 outcome in the
  roadmap. Close only after the required gates pass.

## Qualification matrix

Follow [build selection](../../../Agents/BuildAndRun.md), [test selection](../../../Agents/Testing.md)
and the [performance protocol](../../../Development/Build/RenderingPerformanceBaseline.md).
Search all projects declared by `Durin.dworkspace` for changed contracts.
Validate owners and affected consumers. Reuse passing results for unchanged
inputs. Record revision, settings, selection, raw artifact location and
remaining gates here. Keep traces and raw samples under ignored `Build/`.

| Coverage | Required evidence |
| --- | --- |
| Scene contracts | Extend `RendererSceneContractTests` for word boundaries, swap removal, hidden/invalid inputs, concurrent views and deterministic task barriers. Exercise inline, threaded and scheduler-off execution. |
| Mesh and depth | Extend `StaticMeshRenderPreparationVulkanTests` and `DirectionalShadowBaselineVulkanTests`. Compare primitive IDs, LOD, passes, pixels and draw counts for direct, merged and indirect paths, shadow-only objects and both supported shadow layouts. Explain conservative extra draws separately. |
| Integration | Exercise interactive, prepare-only, HitProxy and capture views, immediate and threaded RHI, resource replacement, cancellation and shutdown. Verify no stale reads, duplicate publications or lost output transactions. |
| Performance | Compare matched cold and warm static, dynamic, multi-view and camera-motion runs. Report median and p95 InitViews wall time, RT blocked time, worker overlap, GPU readback delay, history reuse, work counts and frame time. Require evidence of overlap, zero mandatory per-range RT joins and no unexplained regression beyond the recorded noise criterion. |

The original four-cascade entry assumed a layout Durin cannot submit.
`EDirectionalShadowCandidate` exposes one map or three cascades. Exercise
both on Vulkan and verify isolation across three projections plus a separate
single map. A fourth split in one atlas would change the shadow format and
shader contract outside P4.

### Stage 6 qualification, 2026-12-19

Local UE 5.8.2 CL 56702186 uses `FRelevancePacket::ComputeRelevance` and
`FinishGatherDynamicMeshElements` before `SetupMeshPasses` in
`SceneVisibility.cpp`. `ShadowSetup.cpp` separates `BeginInitDynamicShadows`
from `FinishGatherShadowPrimitives`. Durin preserves these producer/consumer
boundaries with per-view relevance and a family join for caster admission.
The Stage 5 wait table still applies. Normal collection has zero required
per-range render-thread waits. Only an incomplete launch drains uncovered
children individually.

The Engine, Sandbox and RoadWeaver source and test audit found no remaining
`RunPreparationRanges`, `PrepareMeshViewFacts`, `ResolveMeshInputFacts` or
`PendingShadowCascades` callers. The frustum and relevance task accessors
support deterministic barrier tests. Recording controls still select RHI
paths independently of mesh scheduling. Receiver and caster gathering now
share one dynamic collection and validation helper. P5 owns the remaining
static batch capture, section resolution and material work. P6 owns reuse
across shadow projections and the forward, water, translucent and auxiliary
pass consumers.

#### Comparison protocol

The historical Stage 0 host was busy. Rebuild the last pre-Stage 1 tree
`4c850a85b` (A) and compare against `287374151` with Stage 6 changes (C).
The first diagnostic series A1–B3 had Tracy enabled by AUTO and showed
multi-view pressure. In the candidate, automatically scheduled family
outputs up to eight 128-primitive chunks use one task to write the view
slot directly. This avoids a second allocation and move of the prepared
primitive array per output. Larger views retain parallel chunks and a merge.
The explicit tasks policy still exercises the chunk implementation.

Series A4–C6 showed why a shorter park is insufficient. Warm static
median parking dropped from 345 to 2 µs, yet the mixed split view took
10.70 rather than 9.58 ms in InitViews. First split-view preparation
parked for 11.62 ms versus 1.43 ms. The dependency on published masks
blocked collection even though the masks only prune later command lookups.
Experiment D delayed the lookup until binding and kept all variants eligible
during publication. This weakened the relevance prerequisite. Reject that
change. UE `SceneVisibility.cpp` lines 3826 and 4504 require cache completion
for relevance, line 4861 waits in the serial path, and `ShadowSetup.cpp`
line 5495 includes the same prerequisite. Durin can project bounds and
select immutable mesh indices earlier. It still orders reference resolution
after publication.

Keep D's contiguous shadow references and reserved batch storage. For E,
follow the per-context command reservation in UE `PrimitiveSceneInfo.cpp`
(`CacheMeshDrawCommands`). Size the estimate for Durin's depth and layout
variants. During ordered publication, reuse the last persistent pipeline
ID for a variant only after comparing the full initializer.

Use `Build/P4S6/probe.py` and the identical generated fixture fragments
`Afrag` and `Bfrag` in the two checkouts. Run
`FDirectionalShadowBaselineVulkanTests.ProfilesP4Matrix` in
`DirectionalShadowBaselineVulkanTests` with one test job, threaded RHI,
two scheduler workers and `P6_CSV` per process. The fixtures use 1920 × 1080
with frustum rejection disabled. Five boxes use a single map. The other
fixtures use three cascades. Static and moving views use 1024 quads. Mixed
replaces 320 of those with dynamic providers. The split view renders that
mix twice at 960 × 1080. Motion translates the view by 8 sin(0.05 × frame).
The last fixture uses 320 splines with dynamic instancing disabled.

First means initial preparation of a new scene with normal disk caches.
The first wall sample includes qualification preparation and any retries.
InitViews and parking describe its last invocation. Warm samples time CPU
frame submission from begin through end submission after 30 warm-up frames.
They exclude presentation and do not measure displayed FPS. Parking counts
only actual render-thread event-count parks inside InitViews. It excludes
task execution while waiting, spinning and other synchronization mechanisms.

#### Release results

Win64-Release-DurinEditor on RTX 3090, driver 616.64, Vulkan 1.4.351,
SDK 1.4.357.0. Both trees compiled with `DURIN_WITH_TRACY=0`. No validation
layer was requested. The operator confirmed an exclusive window. Pre-run
GPU samples ranged from 4 to 25% after the inter-run pause. Preserve
`Build/P4S6/{E,A}{10,11,12}` CSV, XML, GPU snapshots and CTest logs.
The two fixture fragments have identical SHA-256. The local probe scripts
and patches are excluded from production sources.

The following values are median/p95 in µs. First uses three new scenes
(p95 is the maximum). Warm uses the median of the three run medians and
the median of their nearest-rank p95s, each over 120 frames. Each pair
ran E then A. Compare within the same row.

| Scene | Sample | Init A | Init E | Park A | Park E | CPU A | CPU E |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Five boxes | first | 1153.2/1175.2 | 1392.6/1618.4 | 259.3/270.4 | 430.4/485.6 | 2439.3/2601.5 | 3057.8/3177.3 |
| Five boxes | warm | 63.5/104.6 | 74.0/135.6 | 0.0/0.0 | 0.0/0.0 | 279.9/413.9 | 292.2/415.3 |
| Static | first | 22956.7/23419.4 | 24898.4/27425.9 | 11328.3/12018.7 | 16060.1/17303.5 | 25237.6/25747.9 | 26805.7/28929.2 |
| Static | warm | 3597.8/4033.1 | 3421.4/4173.0 | 339.9/448.7 | 3.0/48.3 | 4383.0/4907.4 | 4107.8/4967.2 |
| Mixed | first | 19287.7/20050.0 | 19757.1/20075.5 | 7057.5/8396.7 | 11292.4/11740.0 | 21187.6/21877.7 | 21875.3/22502.3 |
| Mixed | warm | 4721.9/5779.5 | 5028.1/5682.7 | 198.6/377.8 | 12.4/391.3 | 5503.8/6728.1 | 5763.0/6477.9 |
| Split | first | 20892.7/21398.9 | 24391.9/25757.3 | 2695.4/3120.8 | 10280.8/10593.5 | 24461.8/27126.4 | 28472.9/29208.9 |
| Split | warm | 8716.1/9242.8 | 9798.5/10847.3 | 453.1/628.0 | 345.3/731.7 | 10396.7/11190.4 | 11786.5/12956.1 |
| Motion | first | 23547.6/23852.2 | 22475.3/22998.5 | 11987.4/13321.9 | 14643.2/14687.3 | 25184.8/25552.5 | 24391.6/25442.7 |
| Motion | warm | 3101.9/3743.3 | 3261.3/4397.5 | 217.7/341.3 | 2.5/261.9 | 3665.5/4339.5 | 3851.6/5071.2 |
| Spline | first | 5430.4/5734.6 | 5901.5/7399.1 | 163.2/189.3 | 216.2/348.2 | 14994.1/17592.5 | 14167.4/16741.5 |
| Spline | warm | 3139.7/3844.5 | 3293.4/4050.7 | 161.0/373.1 | 39.2/189.5 | 17114.4/26083.7 | 16633.3/25944.9 |

#### Work and overlap

In a separate E run, enable both `DURIN_SHADOW_OVERLAP=1` and
`DURIN_MESH_WORK_COUNTS=1`. `Trace1-CTest.log` records start times and
durations. `accept.py trace` verifies each interval intersection and
writes `overlap.json` with logical packet lanes. The table reports
warm packet overlap in µs and the last family's counts. Multiple packets
can overlap the same receiver interval. Splines still use owner callbacks.

| Scene | Overlapping packets | Median/p95 | Static captures / validations | Cached command hits | Dynamic builds |
| --- | ---: | ---: | ---: | ---: | ---: |
| Five boxes | 0/120 | 0/0 | 5/5 | 10 | 0 |
| Static | 360/360 | 75.3/85.0 | 1024/1024 | 4096 | 0 |
| Mixed | 360/360 | 63.8/79.3 | 704/704 | 2816 | 1280 |
| Split | 717/720 | 55.6/67.8 | 1408/1408 | 5632 | 2560 |
| Motion | 360/360 | 75.0/84.9 | 1024/1024 | 4096 | 0 |
| Spline | 181/360 | 3.6/12.8 | 0/0 | 0 | 1280 |

Warm shadow membership and persistent hits matched A on every measured
frame. The last view reported 5/5 for boxes, 3072/3072 for static and
motion, 3072/2112 for mixed and split, and 960/0 for splines. The split
view's family counts include both views. These workloads show scope for
P5 and P6 even where the pipeline finds a cached command.

#### Regression review

Apply the Stage 0 rule separately to median and p95. Two or more
paired increases larger than the corresponding A range flagged boxes
(InitViews and CPU tail), split views (InitViews, park tail and CPU)
and motion (InitViews and CPU tails). The reduction in parking alone
would hide the split-view cost.

Repeat in reverse order A13/E13 with matching timestamps at BeginInitViews
return, completion of family collection, GPUScene upload, view resolution
and InitViews return. The probe logs after each measurement. Keep those
samples separate from the primary series. `phases.py`, `show.py` and
the CTest logs are under the same local directory.

| Scene | Repeat InitViews A → E, median/p95 µs | Begin median A → E | Remaining collection A → E |
| --- | ---: | ---: | ---: |
| Five boxes | 63.5/116.0 → 68.1/108.2 | 44.3 → 36.6 | 1.3 → 14.8 |
| Static | 3652/4699 → 3190/3810 | 2536 → 1106 | 494 → 1572 |
| Mixed | 4719/5253 → 4989/5513 | 3212 → 2123 | 293 → 1611 |
| Split | 9360/11502 → 9761/10426 | 6678 → 4311 | 411 → 3143 |
| Motion | 3057/3589 → 3172/3855 | 2197 → 1105 | 327 → 1551 |
| Spline | 3396/3782 → 3290/3834 | 2223 → 1544 | 165 → 703 |

The reference admitted each view's cascades while preparing that view.
E gathers packets concurrently and defers ordered admission and consumption
to the family. The cost moved into the collection tail. The repeat still
shows a net cost on boxes, mixed, motion and split views. Split-view
resolution and final setup fell from 1085 and 1161 µs to 1052 and 1094 µs.
The remaining collection work grows from 1611 to 3143 µs when rendering
two mixed views. Each has its own validation, material and binding inputs.
The small fixture runs inline and pays packet setup without overlap.
The split and small p95 increases did not reproduce in the repeat. First
preparation exposes the publication dependency, particularly in the split
case. Keep the dependency for correct command selection. These results
qualify the scheduling change with a measured tradeoff. They do not show
a general frame-rate improvement.

#### Occlusion replay

`ProfilesOccludedAndExposedMainViews` produced 360 enabled samples per
scene per revision. A's obsolete whole-view GPU query crossed submission
boundaries and asserted in OccA1. OccA2 removes that query locally.
Compare feedback only with OccE1. The old revision lacks a history-hit
counter. GPU duration is diagnostic and the two scopes are incomparable.

| Scene | Ready age A → E, median/p95 frames | E history hits median/p95 | Culled A → E median | Prepared A → E median |
| --- | ---: | ---: | ---: | ---: |
| High occlusion | 2/2 → 3/3 | 512/512 | 511 → 511 | 1 → 1 |
| Exposed | 2/2 → 2/2 | 512/512 | 0 → 0 | 512 → 512 |

Age excludes unavailable readbacks. High-occlusion E blocks 1 (frames
0–2) and 2 (frame 0) had zero usable history. All 512 candidates stayed
visible in those four frames. This accounts for the extra 2044 prepared
primitives. No pending readback blocked submission.

#### Final verification

On `287374151` plus the Stage 6 source and tests, restore the temporary
instrumentation byte-for-byte before correctness runs. Win64 Release
DurinEditor, Tracy off, Vulkan. Set `DURIN_OCCLUSION_CSV` for both runs.
CTest XML and matching `-CTest.log` files live under `Build/`.

- `P4S6Inline.xml` passed 498 cases with inline RHI and mesh preparation.
  Targets were `RendererSceneContractTests`, `StaticMeshPreparationTests`,
  `StaticMeshRenderPreparationVulkanTests`, `DirectionalShadowBaselineVulkanTests`,
  `ViewportTests`, `RendererResourceReloadVulkanTests`, `ThumbnailVulkanTests`,
  `EditorRenderingTests` and `WaterSurfaceRenderingVulkanTests`.
- `P4S6Final.xml` passed 526 cases with threaded RHI and automatic mesh
  scheduling. It covered the same nine targets plus `MaterialRenderingVulkanTests`,
  `StaticMeshRenderPreparationQualificationTests`, `SkyBoxVulkanIntegrationTests`,
  `RoadViewportQualificationTests`, `VolumetricCloudSceneVulkanTests`,
  `MeshPSOPrecacheVulkanTests`, `MaterialCollectionRenderQualificationTests`
  and `GBufferQualificationTests`.

The suites cover packed-word boundaries and removal, hidden and invalid
inputs, delayed publication, scheduler shutdown, packet destruction,
replacement and cancellation. Direct view output and reordered chunks
agree with serial preparation. Both shadow layouts check classification
counts, membership and command hits. The additional projection selects
only the fourth caster without altering the first three projections.
HitProxy, capture, prepare-only, interactive, indirect and pixel comparisons
passed. No remaining P4 gate. Restore the local Release Tracy setting to
AUTO after qualification.

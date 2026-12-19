# UE Static Mesh Command Selection Plan

Summary: Select retained static mesh draw commands during pass relevance and bypass redundant resource preparation for receiver and directional shadow hits.

Last reviewed: 2026-12-19

Status: Active
Completed:

## Current Status

[Mesh Draw Command Resource Ownership](Archive/2026-12/MeshDrawCommandResourceOwnership.md)
owns the transition from retained buffer address checks to stable compatible
bindings. Follow its [test decisions](Archive/2026-12/MeshDrawCommandResourceOwnership.md#which-old-tests-define-the-new-contract)
for ordered material updates and stale binding rejection.

The direct migration supersedes the original consumer switch gate. Stage 2
now borrows finalized scene commands after uniform preparation. Stage 3 uses the
same path for directional cascades. The former comparison modes and
command-local section cache have been removed. The Stage 2 follow-up uses
a variant mask and ranked indices to skip pipeline description construction
on hits. Receivers and cascades now collect material requests while
computing relevance. Earlier switches and packet descriptions document historical
experiments only.

The [P1 producer](Archive/2026-12/SceneStaticMeshCommandPublication.md#stage-4-qualify-the-producer-and-hand-off-to-relevance)
publishes LOD section ranges, GPUScene demand, explicit pass exclusions
and a compact command array per primitive. P3 supplies pass inputs.
P4 selects mesh indices and command variants during relevance. Preserve
the [split-view case](UE58VisibilityAndInitViews.md#stage-6-qualification-2026-12-19)
when measuring the remaining per-view capture and binding costs.
The late lookup below describes the intermediate implementation.

Source review at `3384ede11` found water depth and shading recording from
prepared mesh passes. The old selection trace and comparison switches
are gone. [Shadow preparation](ShadowPreparationOptimization.md#stage-2-reduce-command-hit-validation-and-batch-materialization)
owns the shared-caster proof. Keep the receiver fast path open while
StaticMeshRenderPreparation.cpp still collects and resolves view inputs
and the warm-hit counters have yet to establish the bypass.

Stage 0's quiet GPU baseline and remaining parity, failure recovery
and image checks stay open. The original water demo Debug editor capture
`2.tracy` (SHA-256
`08429DA159A953E52332B28F08BF337A7E641DB18B07BE898557E2A7D1766236`)
has no GPU zones. Use the new work counts to assess redundant preparation
and keep end-to-end performance qualification separate.

## Goal

For an unchanged eligible static section, select the scene command after LOD,
pass and variant selection without resolving the pipeline or reconstructing
material bindings to discover the hit. Preserve visible output, readiness,
failure reporting and source lifetime. Keep dynamic providers, unsupported
variants and frame-specific data on their existing paths.

This plan owns early selection and its consumption. Coordinate changes to
shared preparation with [Shadow Preparation Optimization](ShadowPreparationOptimization.md)
Stages 2 and 4. Reuse matching evidence and leave its outstanding validation
and batch-materialization work tracked there. [UE Render Thread Mechanism
Alignment](UERenderThreadMechanismAlignment.md) owns task scheduling, thread
overlap and end-to-end budgets. No changes to frame lag, native translation,
descriptor lifetime, shader appearance or shadow quality are in scope.

## Selected design

Use UE 5.8 `Engine/Source/Runtime/Renderer/Private` as a behavioral reference.
Keep Durin's existing scene storage, processor registrations and pass owners.

| Reference | Durin decision |
| --- | --- |
| `PrimitiveSceneInfo.cpp` and `RendererScene.cpp` | Publish registered static pass commands on scene updates. Invalidate affected sources before slot reuse. |
| `StaticMeshBatch.cpp` and `SceneVisibility.cpp` | Give `FStaticMeshBatchRelevance` a variant-aware equivalent of `GetStaticMeshCommandInfoIndex`. Use the responsibility of `FDrawCommandRelevancePacket::AddCommandsForMesh` to separate retained selections from frame builds. |
| `ShadowSetup.cpp` | Share selection with the equivalent of `FProjectedShadowInfo::AddCachedMeshDrawCommandsForPass`. Keep caster admission, LOD, instance ranges and bias per cascade. |
| `SingleLayerWaterRendering.cpp` | Select eligible depth and shading commands independently. Supply current scene textures through pass parameters and resolve binding locations before recording. |

The logical plan carries only frame-local source and selection facts. Use the
current submitted list identity, mesh index and variant (pass, view depth direction
and GBuffer model data). Defer GBuffer selection until the view layout is
known. Resolve the selection against the owning primitive before borrowing a
command. Keep independent source metadata even when state buckets are shared.
Preserve the [cache read phase](../Runtime/Rendering/Scene/GPUScene.md#cpu-dynamic-instancing)
before compaction through recording. Complete permitted cache writes before
that phase and release readers on success and failure. Never retain RDG handles
in scene commands.

## Stage 0 findings

### Identity and invalidation

Use `FStaticMeshBatchRelevance::CommandInfosMask` and its packed command indices.
Select by source handle, current list identity, submitted mesh index and
`FStaticMeshCommandVariant`. Carry the candidate's existing source info
identity in frame-local resolution storage. A numeric slot alone is unsafe.
Keep the logical plan free of resource owners. No second index table is needed.

| Dependency | Existing writer and invalidation | Required check on consumption |
| --- | --- | --- |
| Owner, list, LOD, input | `FPrimitiveSceneInfo::AddStaticMeshes` retires old commands before replacing the list. Geometry notifications and instance replacement rebuild it. Detach drops the owner's entries. | Resolve the live scene handle and compare the current list, selected index, geometry owner and input. Keep provider-only batches on their existing path. |
| Entry and bucket | `FCachedMeshDrawCommandStorage::Publish` replaces source info even at the same slot. `RemoveEntry` invalidates the old info before index reuse. Buckets can outlive individual sources. | Match the current info and storage, reject retired indices and enter `BeginRecording` after publication. A shared canonical command cannot establish source validity. |
| Pipeline and route | `SetTransform` invalidates validity and winding changes. `SetPreparationSettings_GameThread` flags a full update for Forward or Hybrid changes. `GetCachedMeshDrawCommands` resets changed generations. | Apply these updates before selection. Use the published input and pass variant. Route receiver wireframe and missing variants to frame construction. |
| Material and shaders | `UpdateMaterialBinding`, proxy shader map, properties, compiling state, stable-depth changes and RHI release invalidate affected sources through deferred updates or scene references. | Keep current program readiness and ordered material updates. Recheck source identity after a resubmission. |
| Uniform and collection resources | Compatible material edits preserve the logical uniform buffer. Layout changes or explicit teardown can replace it. Collections bind separately. | Validate the current binding before recording. Preserve same-buffer updates, collection ranges and current texture targets. |
| Per-view data | GPUScene, view and pass preparation supply instance IDs, lighting, texture views and cascade bias. | Validate current scene membership and ranges. Rebind per submission and preserve the non-GPUScene primitive uniform path. |

### Admission and retries

| Observation | Resource check and interactive draw |
| --- | --- |
| Processor rejects this pass | Omit only the rejected pass. Determine this from relevance independently of slot presence. |
| Eligible matching slot | Validate the source and current resources. Honor the existing preparation handle and native PSO completion before reporting ready. |
| Missing ordinary variant | Use the current frame build path if ready. Only scene changes schedule republication. Never infer pass rejection from absence. |
| Stale selection | Discard it and re-resolve against the current source. Reject a removed source. Fail recording on invalid retained metadata and release readers before mutation. |
| Dynamic or view-only provider | Build frame-local commands without publishing scene entries. |
| Pending shader or native PSO | Keep the request pending. The scene retries pending static work, shader preparation tracks dependencies and the pipeline owner polls accepted PSOs. Interactive admission keeps only ready draws. |
| Terminal resource error or exhaustion | Propagate the existing typed failure through the owning batch. Do not retry as a cache miss or mark the request ready. |

### Work-count probe

Set `DURIN_MESH_SELECTION_TRACE=1` before launching a non-Shipping process.
Use ordered `MeshSelection` log records only for attribution. Split submissions
at `receiver` or `cascade` for the same frame and view token. Addresses can
repeat. Separate `check` from `bind`. Scene publications have a null view.
Pass numbers follow `EMeshPipelinePass`. Count eligible lookups as hits plus
misses separately for static and provider sources. `section` counts requests
before intra-view reuse, `gbuffer_resolve` counts pipeline queries and
`validated` counts retained sources entering recording before compaction.
Group counts and dynamic storage are view-wide. Binding allocations are per
pass group. Allocation events count explicit owner constructions only, not
allocator bytes. Disable tracing for all timing comparisons.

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

For performance qualification, collect quiet runs under the linked performance policy. Use
a fixed offscreen water view (the Game test's initial ForceLOD0 projection,
time 0.75, no readback in the measured interval), small and overlap shadows
and mixed control. Record noise and agree on improvement and regression
budgets for the measured phases before accepting any speedup.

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
  [load preparation](../Runtime/Rendering/Pipeline/LoadPreparation.md) and
  interactive admission, including partial success and retry ownership.
- [x] Instrument eligible draws, selected and validated hits, fallback reasons,
  section resolves, material group work, command builds and allocations by
  pass and view. Separate dynamic work and frame bindings from static work.
  Identify the actual water provider and coverage. Include an eligible static
  fixture if the demo uses dynamic geometry.
- [ ] Record baseline fixtures, raw evidence, run variance and numerical
  improvement and regression budgets before changing behavior. Close this
  stage when the dependency matrix, expected counters and budgets are recorded.

### Stage 1: Select commands by source and variant

Comparison depends on the Stage 0 identity audit and count probes.
Historical comparison runs below precede the direct Stage 2 migration.

- [x] Add a Renderer-private relevance lookup independent of resolved pipelines
  and material buffers. Reuse the scene's command indices. Preserve the full
  identity checks at publication and in diagnostic comparisons.
- [x] Consolidate static slot reads after independent comparison. Route receiver,
  water and cascade decisions through `FDrawCommandRelevancePacket::AddCommandsForMesh`.
  Preserve scene-owned retries and separate provider build requests.
- [x] Compare opt-in pipeline reuse with the default path on the same build.
  Keep the ordered uniform update, PSO requests and full command lookup.
  Reject retired sources, foreign storage and generation changes.
- [x] Compare GBuffer reuse and direct static entry validation with the
  reference lookup. Keep four and five attachments distinct, enforce
  Clear Coat requirements and recheck the exact submitted material range.
- [x] Reuse a live source without searching the variant list a second time.
  Check stale, foreign and republished entries and verify the fallback counts.
- [x] Remove `CandidateSources`, `TraceCandidate` and the parallel selected-command map.
- [ ] Close gaps in producer invalidation before trusting early hits. Exercise
  list replacement with the same numeric index, removal of one shared bucket
  owner, LOD readiness, mirrored winding, vertex input, shader, buffer, layout,
  route and generation changes. Verify same-layout numeric and texture target
  updates retain identity and expose current values.
- [ ] Compare source, variant and draw membership against recorded reference
  outcomes across multiple views, reversed depth and both GBuffer layouts.
  Reject stale selections before dereference, including failed frames.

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
- [ ] Profile scene traversal cost during multi-material compile completion
  and shader reload on a quiet host.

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

The direct migration covers ordinary solid local static meshes. Track
remaining Stage 1 parity checks separately.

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
published variants by counting lower set bits. The slot identity comes
from the pass, depth direction and GBuffer model-data flag. The shading
pass for water, sky and shadow depth each publish once per mesh. Water
depth keeps both directions. Pipeline descriptions remain part of command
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
- [ ] Share readiness checks between prepare-only and interactive paths.
  Preserve native PSO completion, current uniform updates and GPUScene upload
  ordering. Test cold, pending, failed, retried and warm submissions. A missing
  slot alone must never silently discard a required draw.
- [ ] In a warmed all-hit fixture require zero per-hit section pipeline
  resolutions, static material binding rebuilds and dynamic command builds.
  Verify mixed hits and misses, wireframe, spline, instanced and dynamic
  providers against the reference for draw membership, pixels and failures.

- [ ] For an eligible warm receiver, verify zero batch recaptures, resolved
  section allocations and full material resolutions. Select after visibility,
  LOD and pass policy. Validate publication identity and instance mapping
  before borrowing. Route dynamic or unsupported variants through explicit
  build requests and retain missing-resource failure and recovery behavior.
  Remove migrated intermediate arrays and late lookup together.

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
- [ ] Check current material collection, texture, custom data and time changes
  with retained commands. Rebuild only affected sources on structural changes.
  Verify water depth, coverage, shading and reflection with multiple views,
  reflections disabled and dynamic fallback. Compare images and pass counts.
- [ ] Confirm recording performs no layout discovery and cached commands
  contain no previous-frame bindings. Report water recording time separately
  from preparation and identify any remaining dynamic costs.

### Stage 5: Qualify and retire superseded preparation

Depends on Stages 0–4. Close only with evidence for the final relevant inputs.

- [x] Retire `SelectStaticPipeline` tracing and the comparison switches.
- [ ] Remove remaining temporary probes and redundant hit-only scans and
  containers as Stage 2 migrates the receiver. Preserve the frame build
  path and verify clean error exits and read-scope release after cleanup.
- [ ] Meet the frozen budgets and correctness checks below. Record tested
  revisions, selections, raw artifact locations, results and any coverage gaps.
  Leave unmet gates open. Link shared evidence in the owning plans.
- [ ] Update [frame preparation](../Runtime/Rendering/Pipeline/RendererFramePreparation.md),
  [static publication](../Runtime/Rendering/Scene/StaticMeshBatchPublication.md),
  [resource lifetime](../Runtime/Rendering/Pipeline/RenderResourceLifecycle.md),
  GPUScene and load preparation where behavior changed. Validate documentation
  and complete the plan only after implementation and evidence agree.

## Verification and evidence

Follow [build selection](../Agents/BuildAndRun.md) and
[test selection and result reuse](../Agents/Testing.md#choose-execution).
Validate Renderer and affected consumers. For shared API edits inventory every
workspace project. Select scene contracts and static mesh preparation Vulkan
cases for Stages 1–2, directional shadow baselines for Stage 3, and material
animation, collection, custom data and water rendering cases for Stage 4.
Cover GPUScene, resource replacement and dynamic fallback at each affected
boundary. Record exact filters and any isolated runs.

Use the [rendering performance baseline](../Development/Build/RenderingPerformanceBaseline.md)
for paired Release measurements on an exclusive lane. Alternate reference and
candidate for at least three warmed pairs per fixture. Include the fixed-camera
offscreen water demo, small and high-overlap static scenes and a mixed dynamic control.
Freeze resolution, projection, scene state, cache state, instrumentation
and device settings. Report median and P95 render-thread wall time, preparation
phases, frame intervals, waits and work counts separately. Avoid adding nested
zones or overlapping threads. Check that improvements do not shift work into
scene updates, recording or RHI replay. Use Debug Tracy for attribution only.
Keep raw samples, logs, images and XML under `Build/` or retrievable CI storage.

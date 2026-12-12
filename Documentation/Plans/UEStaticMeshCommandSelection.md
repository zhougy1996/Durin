# UE Static Mesh Command Selection Plan

Summary: Select retained static mesh draw commands during pass relevance and bypass redundant resource preparation for receiver and directional shadow hits.

Last reviewed: 2026-12-12

Status: Active
Completed:

## Current Status

Stage 0 is open. Source review found that Durin already publishes commands for
dirty static meshes and shares admitted batches across views. Selection in
`StaticMeshRenderer.cpp` still calls `MakeKey` with a resolved pipeline and
material uniform after section and group preparation. The water demo Debug
editor capture `2.tracy` (SHA-256
`08429DA159A953E52332B28F08BF337A7E641DB18B07BE898557E2A7D1766236`)
motivates this investigation. Zero observed uniform uploads do not establish
command hits. The capture has no GPU zones and cannot qualify a speedup.
The source audit, admission rules and opt-in counts are complete. The next
gate is a quiet Release baseline and numerical budgets. Keep the existing
consumer checks until Stage 1 proves equivalence. Use standalone native
tests and offscreen rendering. No editor launch is needed.

The Release Game reference is recorded below. Desktop GPU activity still
prevents budget acceptance. Allow Stage 1's read-only lookup and opt-in
comparison to proceed while this gate is open. It provides source parity
evidence without changing admission or using a candidate for drawing.
Keep the production cutover gated on the quiet baseline.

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
current submitted list identity, mesh index and variant (pass, depth comparison
and color attachment count). Defer GBuffer selection until the view layout is
known. Resolve the selection against the owning primitive before borrowing a
command. Keep independent source metadata even when state buckets are shared.
Preserve the [cache read phase](../Runtime/Rendering/Scene/GPUScene.md#cpu-dynamic-instancing)
before compaction through recording. Complete permitted cache writes before
that phase and release readers on success and failure. Never retain RDG handles
in scene commands.

## Stage 0 findings

### Identity and invalidation

Reuse `FStaticMeshBatchRelevance::CommandInfos` on the submitted mesh.
Select by source handle, current list identity, submitted mesh index and
`FStaticMeshCommandVariant`. Carry the candidate's existing source info
identity in frame-local resolution storage. A numeric slot alone is unsafe.
Keep the logical plan free of resource owners. No second index table is needed.

| Dependency | Existing writer and invalidation | Required check on consumption |
| --- | --- | --- |
| Owner, list, LOD, input | `FPrimitiveSceneInfo::AddStaticMeshes` retires old commands before replacing the list. Geometry notifications and instance replacement rebuild it. Detach drops the owner's entries. | Resolve the live scene handle and compare the current list, selected index, geometry owner and input. Keep provider-only batches on their existing path. |
| Entry and bucket | `FCachedMeshDrawCommandStorage::Publish` replaces source info even at the same slot. `RemoveEntry` invalidates the old info before index reuse. Buckets can outlive individual sources. | Match the current info and storage, reject retired indices and enter `BeginRecording` after publication. A shared canonical command cannot establish source validity. |
| Pipeline and route | `SetTransform` invalidates validity and winding changes. `SetPreparationSettings_GameThread` flags a full update for Forward or Hybrid changes. `GetCachedMeshDrawCommands` resets changed generations. | Apply these updates before selection. Require solid eligibility, current factory and pass, depth comparison and final attachment count. Retain the full pipeline comparison for unproven variants. |
| Material and shaders | `UpdateMaterialBinding`, proxy shader map, properties, compiling state, stable-depth changes and RHI release invalidate affected sources through deferred updates or scene references. | Keep current program readiness and ordered material updates. Recheck source identity after a resubmission. |
| Uniform and collection resources | `FUniformExpressionCache::UpdateUniformBuffer` can replace the buffer on a changed publication. Explicit recreation releases it. Parameter or collection updates need not invalidate every draw slot. | Compare the effective cache and buffer identity after updates until replacement reliably retires affected entries. Preserve same-buffer value updates, collection ranges and current texture targets. |
| Per-view data | GPUScene, view and pass preparation supply instance IDs, lighting, texture views and cascade bias. | Validate current scene membership and ranges. Rebind per submission and preserve the non-GPUScene primitive uniform path. |

### Admission and retries

| Observation | Resource check and interactive draw |
| --- | --- |
| Processor rejects this pass | Omit only the rejected pass. Determine this from relevance independently of slot presence. |
| Eligible matching slot | Validate the source and current resources. Honor the existing preparation handle and native PSO completion before reporting ready. |
| Missing ordinary variant | Use the current frame build path if ready. Request a later static update for eligible solid draws with a retained uniform. Never infer pass rejection from absence. |
| Stale selection | Discard it and re-resolve against the current source. Reject a removed source. Fail recording on invalid retained metadata and release readers before mutation. |
| Dynamic or view-only provider | Keep dynamic construction and the existing same-submission cache build for eligible providers. A newly published command can validate without a lookup hit. |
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

Before changing draw admission, collect quiet runs under the linked performance policy. Use
a fixed offscreen water view (the Game test's initial ForceLOD0 projection,
time 0.75, no readback in the measured interval), small and overlap shadows
and mixed control. Record noise and agree on improvement and regression
budgets for the measured phases before making any change to selection.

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

Read-only comparison depends on the Stage 0 identity audit and count probes.
Keep the existing consumer authoritative until the remaining baseline gate passes.

- [ ] Add a Renderer-private relevance lookup independent of resolved pipelines
  and material buffers. Reuse the scene's command indices. Preserve the full
  identity checks at publication and in diagnostic comparisons.
- [ ] Close gaps in producer invalidation before trusting early hits. Exercise
  list replacement with the same numeric index, removal of one shared bucket
  owner, LOD readiness, mirrored winding, vertex input, shader, buffer, layout,
  route and generation changes. Verify same-layout numeric and texture target
  updates retain identity and expose current values.
- [ ] Require agreement with the old selection on eligible sources, variants
  and resulting commands across multiple views, reversed depth and both GBuffer
  layouts. Reject stale selections before dereference, including failed frames.

### Stage 2: Consume retained receiver commands

Depends on Stage 1 parity. Start with ordinary solid local static meshes.

- [ ] Split retained selections from dynamic build requests after relevance.
  Resolve current ownership and frame bindings without reconstructing
  `Record.Pipelines` and `SelectedCachedCommands` for validated hits. Preserve
  resolved indices, final admission, instance mapping and culling.
- [ ] Share readiness checks between prepare-only and interactive paths.
  Preserve native PSO completion, current uniform updates and GPUScene upload
  ordering. Test cold, pending, failed, retried and warm submissions. A missing
  slot alone must never silently discard a required draw.
- [ ] In a warmed all-hit fixture require zero per-hit section pipeline
  resolutions, static material binding rebuilds and dynamic command builds.
  Verify mixed hits and misses, wireframe, spline, instanced and dynamic
  providers against the reference for draw membership, pixels and failures.

### Stage 3: Reuse commands across directional cascades

Depends on Stage 2. Use the same selection and fallback decisions for shadows.

- [ ] Route eligible shadow draws through the common lookup. Preserve unified
  shadow batches, masked casters, per-cascade visibility, bias and LOD.
  Keep separate source validation and current frame data for each pass.
- [ ] Prove that a shared eligible caster uses the same command across
  compatible cascades without repeated static resolution. Compare changed,
  removed and restored casters and mixed LODs. Pass directional shadow image
  and metric checks and the applicable overlap fixtures from the shadow plan.

### Stage 4: Separate material and water pass bindings

Depends on Stages 2 and 3. Preserve ordered updates for every submission.

- [ ] Move stable layout lookup out of `DrawWaterSurfaces`. Use existing pass
  binding groups for view, lighting, instance and water inputs. Bind exact RDG
  views for the current graph. Avoid per-recording name maps and reflection.
- [ ] Check current material collection, texture, custom data and time changes
  with retained commands. Rebuild only affected sources on structural changes.
  Verify water depth, coverage, shading and reflection with multiple views,
  reflections disabled and dynamic fallback. Compare images and pass counts.
- [ ] Confirm recording performs no layout discovery and cached commands
  contain no previous-frame bindings. Report water recording time separately
  from preparation and identify any remaining dynamic costs.

### Stage 5: Qualify and retire superseded preparation

Depends on Stages 0–4. Close only with evidence for the final relevant inputs.

- [ ] Remove comparison switches, temporary probes and redundant hit-only
  scans and containers. Retain the required frame build path. Verify clean
  error exits and read-scope release. Repeat affected checks after cleanup.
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

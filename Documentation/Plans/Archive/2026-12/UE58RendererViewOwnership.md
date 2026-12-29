# UE 5.8 Renderer View Ownership Plan

Summary: Remove the per-view preparation and resolution layers and give each renderer feature one owner from visibility to recording.

Last reviewed: 2026-12-28

Status: Archived
Completed: 2026-12-28

## Current Status

P7 completed on 2026-12-28. The family owns shared scene uniforms,
sky lighting and reflection captures. Each feature builds its pass inputs.
RDG finishes borrowed recordings before the renderer releases view state.
[Stage 4](#stage-4-close-frame-ownership-and-verify-consumers) records the
final Windows coverage and the remaining P8 qualification work.

This plan replaces the withdrawn `UE58RendererFrameFlow.md` for
[Renderer P7 and P8](../../../Roadmaps/UE58RendererArchitecture.md#milestones).
The former Stage 7 checklist, ordering and internal representations have no
authority over this work. Its evidence is available at
`2ca325e4a:Documentation/Plans/UE58RendererFrameFlow.md`. Withdrawal does
not certify its outstanding timing work. Independent cache, platform and
RHI qualification remain with their owners.

## Goal

Make it possible to trace a draw from the scene through one view or shadow
projection to the pass that records it. A feature should be removable without
editing a parallel preparation schema, a resolution schema and a telemetry
copy of both. Keep changes inside Renderer unless a real consumer requires
a boundary change. Engine supplies scene and view inputs. RenderCore owns
graph execution and RHI owns submission and device retirement.

Delete obsolete interfaces and migrate all callers in the same change.
An old internal test, document, profiler label or type name alone cannot
justify storage, a synchronization point or a second path. When an existing
document conflicts with the chosen architecture, identify the behavior it
protected and update the document with the implementation. Preserve visible
results, resource safety and caller-visible failure behavior. Report a real
conflict before introducing a workaround.

## Source comparison

Reference inspected locally at `E:/Programs/Epic Games/UE_5.8/Engine`,
UE 5.8.0 CL 53629095. UE paths below are relative to
`Source/Runtime/Renderer/Private`. Durin paths are relative to
`Engine/Source/Runtime/Renderer/Private/Renderers`. Line numbers describe
the revisions above.

| UE source and behavior | Durin evidence and decision |
| --- | --- |
| `SceneRendering.h:1249–1404` puts view state access, visibility maps, visible lights, dynamic elements and mesh passes on the view. | `ViewInfo.h:37–139` already owns lights and uniforms directly. Give visibility and receiver passes equally direct ownership. `FResolved` has only one member. |
| `SceneRendering.h:2983`, `SceneVisibility.cpp:4910–4916,6028,6173` and `SceneRendering.cpp:5025` separate initialization tasks and command handoff from the view's mesh passes. | `SceneRenderPipeline.cpp:205–317` mixes persistent view outputs with launch handles and temporary selections. Bound task ownership to initialization and consume scratch at mesh setup. |
| `SceneRendering.h:287–299`, `ShadowRendering.h:336–360` and `ShadowSetup.cpp:2724,3696` associate projections with lights and set up depth work on the projection. | `SceneRenderPreparation.cpp:31–141,209–240`, `SceneRenderer.cpp:218–267` and `SceneRenderTelemetry.cpp:184–187` zip separate light arrays. Give each light one projection set and each cascade its own work. Durin fits cascades per view. Sharing projections across eyes requires evidence of identical fits. |
| `SceneVisibility.cpp:2787,2904` consumes view-state HZB results. `VolumetricCloudRendering.cpp:311,352` reads scene cloud data and view-state history. | `SceneRenderPlan.h:14–38` groups unrelated feedback, config, shadows and clouds under one optional. Move each to its actual consumer. Keep persistent history in `FSceneViewState`. |
| `DeferredShadingRenderer.cpp:1811,2208` orchestrates graph work and the visibility handoff. | `SceneRenderPipeline.cpp:329–426` owns family execution, abort cleanup and recording results. Preserve these lifetime boundaries while removing phase-wide data transfers. |

## Selected design

| Current storage | Destination and last reader |
| --- | --- |
| `Logical.MainViewCulling`, `bAllowInstanceRanges`, `Visibility`, `EditorAssistance` | Read common options from the family at launch. Carry frozen values only where a worker needs them. Keep per-view visibility for relevance and downstream counts. Release command scratch after setup. Overlay preparation belongs to the editor pass. |
| `PreparedView.PreparationConfig`, `PipelineState` | Validate the shared feature level and capabilities at family initialization. Keep wireframe eligibility and route choices per view where they differ. Resolve AO and contact eligibility once at their consumers. Preserve any genuine per-view policy sampling. |
| `Logical.ShadowGather` | Initialization owns the task until consumption or abort. The task borrows stable scene and projection storage. No view-wide readiness flag. |
| `PreparedView.DirectionalShadows` and `Resolved.Scene.DirectionalShadows` | One collection per view keyed by light identity. Each light owns its atlas and cascades. Each cascade owns fitted projection, temporary casters, depth pass and recording completion. Use the existing selected light identity for forward shading. Deferred shading visits all eligible lights. |
| `OcclusionFeedback`, `OcclusionHistoryHits` | Move pending feedback from visibility into HZB submission after usable depth. Count history hits at observation. The tester retains outstanding requests. |
| Cloud parameters, textures, resolved weather and sampler, prepared passes, history key | Cloud code chooses inputs and defaults once. Graph imports and pass parameters live through their consumers. Only the history transaction crosses frame boundaries. |
| `Resolved.Scene.Receiver`, `Lighting`, `SceneUniformBuffer` | The view owns its receiver mesh passes and lighting values. Bind the shared GPUScene uniform from the family graph once. Mesh passes own setup and draw resources. |
| AO, contact, post process, water snapshot, water reflection and reflection captures | Their render features own preparation and bindings. Transfer or retain references until the last recorded reader. Pass only the data used by base, GBuffer, water and scene color code. |
| `Transaction`, `Observation`, `GraphResources`, scene outputs | Keep the submission guard and temporal commit point. Collect observations from completed work. Pass graph textures and bindings through producer outputs or graph parameters. Remove residual grouping when it adds no lifetime or behavior. |

Do not replace either aggregate with a generic context, a property facade,
a new pass registry, a mirrored structure or a bag of optional fields.
Use existing feature types. Keep an intermediate value only when a named
producer and consumer need it across a real task, pass or lifetime boundary.

## Implementation Stages

### Stage 0: Remove the view wrappers and isolate setup work

- [x] Remove `FViewInfo::FLogical`, `FViewInfo::FResolved` and their members.
  Move visibility and receiver ownership first. Access remaining payloads
  directly during migration without aliases or forwarding getters. Move
  gather handles to the initialization scope that spans both InitViews calls.
- [x] Check the lifetime of scene arrays across sky capture, primitive
  publication, visibility and caster reads. Drain started work on every
  exit before storage or view-state borrowing ends. Preserve overlap between
  receiver setup and caster gathering.
- [x] Migrate `SceneVisibility.cpp`, the pipeline and all test consumers.
  Delete synthetic view injection that only checks storage shape. Verify
  independent eyes, hidden primitives, pending publication and aborted setup.
  Exit when no wrapper access remains and no new whole-family wait was added.

Verification on `a5806d573` plus this stage, Win64 Debug DurinEditor,
2026-12-28. Engine and Sandbox searches found no retired view paths.
Receiver setup still starts for all views before the first per-view gather
result is consumed. The initialization guard handles unfinished readers on
failure. Coverage included independent eyes, abandoned visibility, hidden
mesh publication, aborted cache setup and pending gather shutdown. The
early-return ordering was also checked in source.

- Passed `RendererSceneTests`, `RendererSceneContractTests`, `ShadowGatherTests`,
  `StaticMeshRenderPreparationVulkanTests`, `MaterialRenderingVulkanTests`,
  `VolumetricCloudSceneVulkanTests`, `WaterZoneTests`, `EditorRenderingTests`
  and `SkyBoxIntegrationTests`. Local receipt under `Build/.agent-state/logs/`
  in `20261228-135038-375181-16312-ctest.log`.
- Built `DirectionalShadowBaselineVulkanTests`, `DirectionalShadowPerformanceVulkanTests`,
  `SceneRenderQualificationTests` and `WaterBodiesDemoSceneTests` without
  running qualification. Cooked Game and Metal remain unverified for this stage.

### Stage 1: Give each projected shadow one owner

Depends on Stage 0.

- [x] Consolidate the fitted light, atlas and cascade work in the existing
  directional shadow implementation. Finalize storage before launching
  gather. Workers write only their assigned outputs. Release caster packets
  when consumed. Preserve shared traversal where it serves multiple projections.
- [x] Migrate gather, mesh setup, target allocation, trimming, shadow depth,
  forward lighting, contact and cloud visibility, deferred lighting and
  telemetry together. Remove index joins and first-element assumptions.
- [x] Verify a non-shadowing main light with a shadowing secondary, an
  off-camera caster, cascade changes, split views, depth parity and failed
  allocation. Exit when one traversal of the owning objects suffices for
  both setup and inspection without a second shadow array.

Evidence on 2026-12-28 from `12df6b38f` plus Stage 1, Win64-Debug-DurinEditor:

- `FViewInfo::DirectionalShadows` holds the fitted lights. Each projection
  owns its caster packets, mesh passes and graph handle. The atlas cache
  matches light ID and layout dimensions. Forward and deferred uniforms
  take the light and layout from the same owner.
- All 11 native targets passed, including Vulkan directional shadow baseline
  and scene qualification. The two-light case checks that a non-casting
  main light has zero cascades while the secondary still projects shadows.
  An oversized atlas request verified unshadowed lighting on layout failure.
  Texture, view and sampler allocation failures were reviewed in code only.
  No GPU memory exhaustion was forced. Metal was not exercised.
- `DirectionalShadowPerformanceVulkanTests` and `WaterBodiesDemoSceneTests`
  built without execution. Logs under `Build/.agent-state/logs/` are
  `20261228-141431-522436-29284-ctest.log` and
  `20261228-141600-666720-6964-cmake.log`.

### Stage 2: Remove PreparedView and the scene render plan

Depends on Stage 1.

- [x] Move capability checks to initialization and consume HZB feedback at
  the base pass. Keep view-state history independent of optional statistics.
  Move cloud preparation and fallback selection into cloud code.
- [x] Delete `PreparedView`, `FSceneRenderPlan` and `SceneRenderPlan.h`.
  Collapse `CollectViewForSubmission` and `PrepareView_RenderThread` where only
  forwarding remains.
- [x] Update `DirectionalShadowPerformanceVulkanTests.cpp`,
  `RendererSceneContractTests.cpp`, cloud fixtures and shared includes.
  Retire probes that would require reconstructing a plan. Verify missing
  cloud textures, camera cuts, disabled history and failure after history
  preparation. Exit when rendering without telemetry has the same output.

Evidence on 2026-12-28 from `22e58695b` plus Stage 2, Win64-Debug-DurinEditor:

- Removed the plan and the two forwarding functions. Cloud code now prepares
  both routes and imports density and weather once. The HZB tester acquires
  a slot only after usable GBuffer output. The occlusion CSV keeps
  `history_hits` from telemetry and drops `produced` and `ready_age_frames`.
- All 12 native targets passed, including Vulkan HZB enable/disable, missing
  cloud density, temporal reprojection and scene qualification. Contract
  tests covered camera cuts and abort after history publication. No backend
  failure was injected. Both cloud scene targets passed again with checks
  for identical pixels and history publication without telemetry.
- Built the directional shadow performance, cloud qualification and water
  demo targets without running them. Metal and timing runs remain unverified.
  Logs under `Build/.agent-state/logs/` are
  `20261228-142742-495774-22672-ctest.log`,
  `20261228-142935-570099-4692-ctest.log` and
  `20261228-143005-538208-28068-cmake.log`.

### Stage 3: Remove the shared resolved resource bundle

Depends on Stage 2. Migrate one feature and all its consumers together.

- [x] Replace `FResolvedSceneResources&` in base scene, GBuffer, scene color
  and single-layer water code with actual pass inputs. Remove duplicate
  scene uniforms, route decisions and redundant graph resource caches.
  Keep independently useful family routing and typed pass outputs.
- [x] Delete `FResolvedSceneResources`. Fold the work of
  `ResolveViewForSubmission`, `ResolveSceneRenderResources_RenderThread`
  and `PrepareFeatureResources_RenderThread` into their owners. Keep
  resource admission ahead of irreversible history writes. Check deferred
  materials and dynamic providers before consuming their resources.
- [x] Migrate material, static mesh, water, editor and auxiliary view
  callers. Verify hit proxies, material reload, mixed providers, forward,
  deferred, translucent, water, post process,
  offscreen and presentation paths with feature toggles and failed setup.
  Exit when no pass requests the entire resolved view for convenience.

Evidence on 2026-12-28 from `26138b1d7` plus Stage 3, Win64-Debug-DurinEditor:

- UE 5.8 `DeferredShadingRenderer.cpp:3049,3457,3775,4193` passes scene
  textures and feature inputs to the consuming stages. Water copies its
  background in `SingleLayerWaterRendering.cpp:1785`. Durin now builds
  water, AO, contact, cloud, output and overlay resources at their uses.
  The family uniform comes from the existing graph-aware scene buffer.
- Removed the shared bundle, per-view feature plan, generic graph cache
  and three resource forwarding functions. Cloud history publication stays
  in the recording pass. Submission cleanup aborts pending history when
  required resources prevent execution.
- All 18 native targets passed, including Vulkan scene qualification,
  material reload, mixed providers, hit proxies, AO, post processing,
  water surface and the Sandbox WaterBodies scene. The editor grid suite
  passed after the independent Mona error-color correction in `26138b1d7`.
  See `Build/.agent-state/logs/20261228-144515-681982-22916-ctest.log`.
- GBuffer and cloud qualification, directional shadow performance and
  material cook game draw targets built without execution. See
  `Build/.agent-state/logs/20261228-144710-132989-31448-cmake.log`.
  Metal and comparative timings remain unverified.

### Stage 4: Close frame ownership and verify consumers

Depends on Stage 3.

- [x] Audit `ExecuteFamily`, `FinishViews` and temporal commit or rejection.
  Confirm delayed recording cannot outlive borrowed data. Distinguish waits
  for observation from waits needed to publish results. Preserve cleanup
  after partial launch, failed graph authoring and GPUScene registration
  failure. Verify ordered output with recording delayed.
- [x] Search all Engine and Sandbox source and tests declared in
  `Durin.dworkspace` for retired symbols, old includes, alternate paths,
  duplicated owners and tests pinning packet sizes, pass names or task order.
  Review surviving feature inputs against their actual readers.
- [x] Record tested revisions, results, unresolved risks and any justified
  divergence from UE. Update [frame preparation](../../../Runtime/Rendering/Pipeline/RendererFramePreparation.md)
  and affected feature documents. Close P7 and hand off P8 evidence to the
  roadmap. Independent qualification stays open until verified.

Evidence on 2026-12-28, base `248235ea3` plus this stage's code and tests:

- UE 5.8.0 CL 53629095 `SceneRenderBuilder.cpp:720–753,929–945` orders
  cleanup after outstanding recording and deletion after cleanup. Durin
  constructs one temporary renderer per family. Parallel GBuffer children
  and shadow workers borrow mesh storage through RDG's default execution
  boundary. This trades possible overlap with GPUScene bookkeeping for a
  single lifetime without a separate renderer deletion queue.
- Partial launches drain gathers and cache publication. Setup and authoring
  failures still finalize the GPUScene upload. A registration failure skips
  observation. The renderer releases reserved states and discards unfinished
  cloud candidates on every exit. Cloud publication remains pass-local.
  These failure edges were reviewed in code. No new fault injection was added.
- Engine and Sandbox searches found no remaining retired owners or includes.
  Removed observation and transaction wrappers, frame-age copies and a
  write-only post-process alias flag. Capture tests still identify outputs
  by pass and resource names. No compatibility path was added for them.
- Win64 Debug DurinEditor passed 19 native targets (588 tests). The
  delayed mesh publication test checks owner liveness and ordered replay
  without statistics. Vulkan covers inline and threaded scene replay,
  direct and indirect output, instancing, shadow depth and cloud history.
  See `Build/.agent-state/logs/20261228-145844-372442-3368-ctest.log`.
  GBuffer and cloud qualification, shadow performance and material cook
  game draw targets built only. See `Build/.agent-state/logs/20261228-150043-240089-7920-cmake.log`.
- P8 should measure the recording tail and GPUScene overlap with matched
  scheduler and application inputs. No comparative timing or Metal run
  was performed here. Shared backend interfaces did not change.

## Validation and risks

Follow the [build](../../../Agents/BuildAndRun.md) and
[test](../../../Agents/Testing.md) workflows. Batch compatible changes at a
coherent migration boundary. Reuse unchanged results. Start with
`RendererSceneTests`, `ShadowGatherTests` and `RendererSceneContractTests`
where relevant. Select affected material, static mesh, cloud, editor and
water consumers. Check shadow depth, scene output and temporal history on
the actual backend when those paths change. Include direct, instanced and
indirect draws, threaded and inline execution for changed recording paths.
Recheck Metal for changed shared backend inputs. Use final broad coverage
only where shared headers or ABI changes defeat bounded selection.

Two risks determine sequencing. Gather borrows a span of fitted
lights. Keep the collection stable from dispatch until all workers finish. Graph recording
can continue after authoring returns. Keep graph-backed work alive through
recording, including failures, without moving persistent history into RDG.

Measure matched Renderer rebuilds and representative frame timings as
diagnostics when comparable inputs exist. Record configuration and raw log
locations. Quiet-lane timing remains an independent roadmap qualification.
Do not retain obsolete production paths to reproduce a measurement.

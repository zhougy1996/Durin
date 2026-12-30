# Render Pass Authoring Refactor Plan

Summary: Unify RDG pass declarations, move compute dispatch into RenderCore, and give Renderer dedicated screen and mesh drawing interfaces with RDG-owned parallel recording.

Last reviewed: 2026-12-30

Status: Active
Completed:

## Current Status

Stages 1 through 6 are complete on Windows. Native Metal qualification
remains pending, so the plan stays active. The design review compared Durin
`fc9d384cd` with UE 5.8.2. RDG now owns GBuffer raster recording.
Queue resolution now serves both recording and capture
directly from the immutable declaration, eliminating the scheduled queue copy.

The [Windows correctness refresh](RDGDependencySimplification.md#windows-correctness-refresh-2026-12-30)
revalidated the Stage 6 targets after the scene visibility changes. The
GBuffer fixture compares five attachments and checks that the second view
preserves the first. It no longer matches capture field paths or pass names.
RenderCore tests cover attachment actions. Mesh range tests supply widths
directly so Auto policy tuning stays internal to Renderer.

### Stage 6 evidence (2026-12-30)

- Tested `1f5b99619` plus Stage 6, Engine tree
  `a680986099bfecaf74d22d950ae7ea17a0e84c3d`, on `Win64-Debug-DurinEditor`
  with GeForce RTX 3090 and Vulkan. The `all` build including LevelEditor
  and 27 native targets passed.
- GBuffer compared five color attachments byte for byte under serial, auto
  and parallel policies with instancing disabled for the split views. Capture
  checked depth attachment actions, without depth pixel readback. Range tests
  checked empty and compacted work, exact coverage and the sorted tail.
  Picking checked overlapping priorities, stable ties and preserved scene IDs.
- The Engine, Sandbox and active contract audit found no retired entry points.
  Remaining feature callbacks handle custom geometry, per-view clears,
  transfers and readback. See [mesh submission](../Runtime/Rendering/Pipeline/RendererFramePreparation.md#mesh-pass-submission).
- Native Metal queue and recording tests and platform consumers require a
  supported Mac. Defer archival until that evidence is available.

Passed native targets

RenderContractTests GBufferQualificationTests RendererRDGAllocatorTests
EditorGridVulkanTests VulkanAsyncComputeQualificationTests RDGQualificationTests
RendererSceneTests RendererSceneContractTests PostProcessTests
MaterialSceneTexturesVulkanTests VolumetricCloudVulkanTests
VolumetricCloudSceneVulkanTests MaterialRenderingVulkanTests EditorRenderingTests
DirectionalShadowBaselineVulkanTests VolumetricCloudSceneContractTests
RendererResourceReloadVulkanTests RenderShaderContractTests WaterBodiesDemoSceneTests
SceneRenderQualificationTests StaticMeshRenderPreparationVulkanTests
VulkanQueueQualificationTests GrayboxSceneQualificationTests SkyBoxIntegrationTests
WaterZoneTests ShaderDrawQualificationTests ViewportTests

Also passed separately with `DURIN_MESH_DRAW_RECORDING` set to `serial` and
`parallel`

StaticMeshRenderPreparationVulkanTests SceneRenderQualificationTests
GrayboxSceneQualificationTests EditorGridVulkanTests WaterBodiesDemoSceneTests
SkyBoxIntegrationTests WaterZoneTests DirectionalShadowBaselineVulkanTests

### Stage 6 implementation decisions

- Use the view rectangle directly so atlas cascades need no synthetic view.
  Separate preparation from registration for paired water passes. Both direct
  ID streams must be valid before snapshot allocation. Ordinary callers use
  the combined helper. Keep deferred GPU batches asynchronous.
- Use the transient pass set for picking, with an optional static binding per
  finalized command. Load the scene ID and depth attachments for the ordered
  overlay draw. Grid, gizmo and simple-element geometry has no mesh batches.
  Record these together on one owned list with retained geometry and the
  existing depth and alpha order.

### Stage 5 evidence (2026-12-30)

- Tested `8036f4c48` plus Stage 5, Engine tree
  `116859146ef3a884214148c42a6cccabaeace929`, on `Win64-Debug-DurinEditor`
  with GeForce RTX 3090 and Vulkan. The `all` build and 22 native test
  targets passed. Native Metal remains a final backend gate.
- [RDG dispatch](../Runtime/Rendering/Pipeline/RenderGraph.md#parallel-raster-recording)
  owns the complete pass. Engine and Sandbox have no remaining
  `GetRenderPassInfo` callers or manual GBuffer boundaries. Only the
  in-pass StaticMesh path still creates a `FParallelCommandListSet`.
- `RenderContractTests` covered delayed inputs, reversed range completion,
  launch-order replay, static uniforms, graph storage, cancellation, inline
  fallback, empty and culled dispatches, invalid declarations, CPU retention
  and an independent writer that cannot finish until the consumer runs.
- `GBufferQualificationTests` compared five color attachments byte for byte
  after each of two views under serial and parallel recording policies.
  Capture checked load and store actions for all six attachments, including
  depth. The second view preserved the first. Delayed synthetic mesh ranges
  exercised the production reduction and occlusion copy. Only complete,
  nonempty work produced a ready readback.
- `VulkanAsyncComputeQualificationTests` moved its GPU query outside the
  native raster boundary using the RDG pass breadcrumb. Other passing targets
  were `VulkanQueueQualificationTests`, `RDGQualificationTests`,
  `SceneRenderQualificationTests`, `StaticMeshRenderPreparationVulkanTests`,
  `RendererRDGAllocatorTests`, `EditorGridVulkanTests`, `RendererSceneTests`,
  `RendererSceneContractTests`, `PostProcessTests`, `MaterialSceneTexturesVulkanTests`,
  `VolumetricCloudVulkanTests`, `VolumetricCloudSceneVulkanTests`,
  `MaterialRenderingVulkanTests`, `EditorRenderingTests`,
  `DirectionalShadowBaselineVulkanTests`, `VolumetricCloudSceneContractTests`,
  `RendererResourceReloadVulkanTests`, `RenderShaderContractTests` and
  `WaterBodiesDemoSceneTests`.

### Stage 4 evidence (2026-12-30)

- Tested `e47275781` plus Stage 4, Engine tree
  `e1ec0df39eb627725d32328f30729d8119788382`, on `Win64-Debug-DurinEditor`
  with GeForce RTX 3090 and Vulkan 1.4.351. All 16 targets below passed.
  Repeated the cloud test after adjusting teardown. Built
  `DirectionalShadowPerformanceVulkanTests` for shared fixture coverage.
  Native Metal remains a final backend gate.
- `PostProcessTests`, `MaterialSceneTexturesVulkanTests`,
  `MaterialRenderingVulkanTests`, `RendererSceneTests`, `EditorRenderingTests`,
  `EditorGridVulkanTests` and `WaterBodiesDemoSceneTests` covered display,
  material, lighting and overlay consumers. [Screen draws](../Runtime/Rendering/Pipeline/RenderGraph.md#screen-draws)
  documents the two remaining direct recordings. No retired screen factories
  or geometry overloads remain in Engine or Sandbox.
- `GBufferQualificationTests` checked identical readbacks for forced compute
  and fragment contact shadows and the disabled route. Also passed
  `DirectionalShadowBaselineVulkanTests`, `RendererSceneContractTests`,
  `RendererResourceReloadVulkanTests`, `RenderContractTests` and `RenderShaderContractTests`.
- `VolumetricCloudVulkanTests` checked first-frame rejection, reuse, camera-cut
  rejection and culled versus recorded full-resolution history clears.
  Temporal writes survived without a composite consumer. Failed reload retained
  the published pipelines and shader shutdown produced no warmup requests.
  `VolumetricCloudSceneVulkanTests` and `VolumetricCloudSceneContractTests` passed.

### Stage 3 evidence (2026-12-30)

- Tested `cef2db1a6` plus Stage 3, Engine tree
  `08abc57a08b10dc72f7e58993fcbf14714d99790`, on `Win64-Debug-DurinEditor`.
  GeForce RTX 3090, Vulkan 1.4.351, driver `0x9a100000`. The `all` build
  and 16 native targets passed. Native Metal remains a final backend gate.
- The [screen draw path](../Runtime/Rendering/Pipeline/RenderGraph.md#screen-draws)
  now covers GTAO, Bloom, both Water draws and buffer visualization.
  No retired fullscreen APIs remain in Engine or Sandbox. Custom binding
  consumers and their preparation policies remain scheduled for Stage 4.
- `PostProcessTests` checked Copy and FXAA, half/quarter Bloom and two
  disjoint odd-width views against single-view readbacks, including the
  preserved first view and gaps. `EditorRenderingTests` checked independent
  rectangles, UV clipping and odd-origin reduction. `EditorGridVulkanTests`
  exercised full and half GTAO at 65 by 33 and read back two array slices
  at mip 1. The latter exposed an external import losing its default clear.
  RHI now retains the creation clear value and RDG copies it on import.
  Both the default and explicit override passed on rerun.
- `RenderContractTests` verified cached PSO attachment state for four-sample
  resolve and read-only depth. `RHICommandListTests`,
  `RHIResourceViewValidationTests`, `RHIResourceTransitionValidationTests`
  and `VulkanRHIIntegrationTests` covered command and resource behavior.
- Scene coverage passed in `RendererSceneTests`, `RendererSceneContractTests`,
  `GBufferQualificationTests`, `WaterBodiesDemoSceneTests`,
  `MaterialRenderingVulkanTests`, `MaterialSceneTexturesVulkanTests`,
  `VolumetricCloudSceneVulkanTests` and `VolumetricCloudVulkanTests`.

### Stage 2 evidence (2026-12-30)

- Tested `521cc3145` plus Stage 2, Engine tree
  `16cd8d773f0bcd00372c1f5e2ce0e8395d89e0d2`, on `Win64-Debug-DurinEditor`.
  The Engine and Sandbox audit found no legacy compute helpers or remaining
  Renderer dispatch calls. Migration also covered cloud spatial and shadow
  rendering. Sandbox had no affected callers.
- `RenderContractTests` passed after fixing the ready-kernel fixture to wait
  for cache warmup in the test only. It covers pruning, delayed and culled
  work, zero work, feedback, optional kernels, indirect reads and invalid
  offsets. Reused the other ten passing targets from the combined run
  because only that fixture changed.
- `RenderShaderContractTests`, `RHICommandListTests`, `RendererSceneContractTests`,
  `RendererSceneTests`, `EditorRenderingTests`, `VulkanRHIIntegrationTests`,
  `GBufferQualificationTests`, `VolumetricCloudSceneContractTests`,
  `VolumetricCloudSceneVulkanTests` and `VolumetricCloudVulkanTests` passed.
  These cover shader submission, indirect argument validation, wrapped
  counts, feature fallback and rendered output.
- A temporary GPU-culling run of `GBufferQualificationTests` compared four
  RGBA readbacks byte for byte. All matched. Graph capture showed GBuffer
  and shadow depth bins on graphics (0,0) with compute disabled and on
  compute (2,0) with dedicated compute enabled. Repeated the comparison on
  the final implementation and removed the temporary probes. No timing or overlap claim.

### Stage 1 evidence (2026-12-30)

- Tested `34724c18e` plus the Stage 1 changes, Engine tree
  `c73d5dd1357fd2aa5d2f88860de88624d1d7b1f7`, on `Win64-Debug-DurinEditor`.
  The source and test audit found no retired interfaces in Engine or Sandbox.
  Sandbox had no affected callers.
- Ten targets passed together. `RenderContractTests`, `RenderShaderContractTests`
  and `RendererRDGAllocatorTests` cover registration, invalid flags, lifetime,
  culling, transfers and resource use. The queue-mode fixture verifies requested
  and resolved capture fields with and without independent queues. LevelEditor
  built and its diagram and details bindings were reviewed in source.
- `VulkanRHIIntegrationTests`, `VulkanQueueQualificationTests`,
  `EditorGridVulkanTests`, `MaterialSceneTexturesVulkanTests`,
  `RendererResourceReloadVulkanTests`, `RendererSceneTests` and `PostProcessTests`
  passed. GeForce RTX 3090, Vulkan 1.4.351, driver `0x9a100000`. Logs show
  graphics (0,0), compute (0,0), (0,1) and (2,0), including fence fallback
  on the shared queue.
- `RDGQualificationTests` and `VulkanAsyncComputeQualificationTests` were
  compiled only. No timing or overlap claim. The Metal stencil test was
  migrated and reviewed on Windows. Native Metal validation remains part
  of final backend acceptance.

## Goal

Feature code declares inputs, outputs, shader or mesh work, and deliberate
render state. Common code owns the recording details. A conventional compute,
screen or mesh pass needs no feature-authored recording lambda. Keep explicit
callbacks for genuinely variable work such as material binding. Judge success
by which facts a caller must maintain and where their lifetime is guaranteed.

### Ownership and cutover

| Owner | Decisions it makes |
| --- | --- |
| RenderCore RDG | Validate declarations, track dependencies, resolve queues, own attachment boundaries, schedule recording and retain command lists until safe publication. |
| RenderCore shader utilities | Trim bindings, bind the selected compute shader and dispatch direct, deferred or indirect work. |
| Renderer ScreenPass | Map viewports, select shared geometry and default graphics state, bind screen shaders and issue draws. |
| Renderer MeshPass | Select commands, prepare instance culling, partition work, preserve draw order and interpret recording results. |
| RHI | Cache and bind PSOs, implement native command lists, attachment inheritance and submission. |

RenderCore must build without Renderer types. Keep readiness, optional effect
fallback and history publication with the feature that chooses the outcome.
Reuse the existing RHI pipeline cache and command primitives. Change RHI only
for a demonstrated missing capability. Queue scheduling algorithms, transient
aliasing, shader-map identity and mesh cache admission remain separate work.

Each stage replaces its owned API and migrates **all** consumers in the same
cutover. No compatibility overloads, aliases, deprecated forwarding headers,
dual implementations or runtime switches between old and new APIs. An API
scheduled for a later stage remains in production use until that stage removes
it. Keep every landed stage buildable. Search source and test roots for every
project in `Durin.dworkspace` (currently Engine and Sandbox), including editor
panels, fixtures, platform-specific tests and generated-code inputs. The named
callers below are starting points for that search.

### Execution and evidence

Follow [build](../Agents/BuildAndRun.md) and [test](../Agents/Testing.md)
workflows. At each stage validate the owner and affected consumers, build
uncovered artifacts and run the named suites plus affected cases identified
in the migration. Keep existing fixture tolerances. Where no oracle exists,
record a pre-change reference on the same scene, backend and settings before
replacing the path. Compare outputs and execution order where observable.
Use [test admission rules](../Development/Standards/CodeQuality.md#test-observable-behavior)
for retained coverage.

Record revision, preset, backend, selection, results and remaining gates in
Current Status. Preserve applicable results under the [reuse policy](../Agents/Testing.md#choose-execution).
Record design changes here before implementing them. Update the relevant
runtime documentation and remove stale examples with each cutover.

## Implementation Stages

### Stage 1: Declare pass behavior at registration

**Outcome.** A single registration describes the command domain, queue
eligibility, culling policy and attachment ownership. No prerequisites.

```cpp
Graph.AddPass(Name, Parameters, ERDGPassFlags::Raster, Record);
Graph.AddPass(Name, Parameters, ERDGPassFlags::AsyncCompute, Record);
Graph.AddPass(Name, Parameters, ERDGPassFlags::Copy | ERDGPassFlags::NeverCull, Record);
```

- [x] Replace the type-first overload and `AddRasterPass` with the above
  typed interface returning `FRDGPassHandle`. Require exactly one of
  `Raster`, `Compute`, `AsyncCompute`, `Copy`. Allow `NeverCull` for explicit
  side effects and `SkipRenderPass` only with Raster for work outside an
  automatic native pass. Preserve explicit pass dependencies and extraction roots.
- [x] Normalize flags once at registration. Map both compute choices to the
  same shader access domain. AsyncCompute permits graphics fallback. Separate
  shader access domain from scheduling flags in parameter traits, macros,
  validation and diagnostics. Remove `ERDGPassType`, `MarkPassRoot` and
  `SetPassAsyncComputeEligible`. Keep requested and resolved queues distinct.
- [x] Preserve typed injection of `const TParameters&` and command-only
  callbacks. Use one record descriptor for invocation and recording mode.
  Keep CPU worker safety independent of GPU queue selection. Store the
  callback with its pass in graph storage, honoring alignment and destruction.
  Make copy/upload metadata available to recording, batching and capture
  through one graph-owned declaration without a second transfer capture.
- [x] Move color and depth/stencil clear values into attachment bindings.
  Preserve slot indices, load/store, resolve, depth access, subresource and
  merge rules. Remove `FRDGRasterPassOptions` including `bManualRenderPass`.
  For the existing caller-managed GBuffer path use Raster with SkipRenderPass
  and declared attachments until Stage 5. Keep it outside merged intervals.
  The cloud history rejection callback needs no native pass.
- [x] Migrate RenderCore transfers, capture and diagnostic code, Renderer
  helpers and features including cloud history and occlusion readback,
  LevelEditor diagnostics, RDG fixtures and Vulkan/Metal consumers. Update
  [graph authoring](../Runtime/Rendering/Pipeline/RenderGraph.md) and
  [capture semantics](../Runtime/Rendering/Pipeline/RenderGraphDiagnostics.md).

**Acceptance**

- [x] `RenderContractTests`, `RenderShaderContractTests` and
  `RendererRDGAllocatorTests` pass. Reject invalid flag combinations before
  recording. Verify retained roots, unused producer culling, transfer ranges,
  attachment clear/load/store, callback lifetime and graphics fallback.
- [x] Build migrated runtime and editor consumers. Verify diagnostic views
  distinguish requested async work from actual queue selection. No retired
  Stage 1 declarations or callers remain.

### Stage 2: Centralize compute dispatch in RenderCore

**Depends on Stage 1.** A feature supplies the shader, parameters and work
size. RenderCore handles the complete ordinary dispatch.

```cpp
FComputeShaderUtils::AddPass(Graph, Name, Shader, P, Groups);
FComputeShaderUtils::AddPass(Graph, Name, Flags, Shader, P, GetGroups);
FComputeShaderUtils::AddPass(Graph, Name, Shader, P, IndirectArgs, Offset);
```

- [x] Keep group arithmetic in `ComputeShaderUtils.h`. Put graph-dependent
  overloads in RenderCore public `RenderGraphUtils.h`. Return a pass handle.
  Default to Compute and allow explicit compute flags for all three forms.
  Share trimming, PSO binding, typed parameter submission and dispatch.
- [x] Accept a fixed count or graph-lifetime callable evaluated once for
  retained work after setup prerequisites. Skip zero work. Validate device
  limits and wrapped dimensions. For indirect work declare the argument
  buffer as an RDG indirect read, keep it through shader trimming and check
  usage, alignment and bounds before dispatch.
- [x] Resolve ordinary PSOs from the selected shader via RHI. For features
  requiring admission before registration, prepare a shader-bound ready
  kernel with matching identity. Keep the fallback decision at the caller.
  Allow a typed late binder for CPU constants such as culling's dispatch
  range. It cannot change resource declarations or bypass parameter identity.
- [x] Migrate ForwardLighting, EnvironmentLightingResources, SceneOcclusion,
  InstanceCulling and ContactShadow compute. Preserve delayed bin sizes and
  actual execution feedback. Delete Renderer `ComputePass.h` and its helpers.
  Update [shader parameters](../Runtime/Rendering/Shaders/ShaderParameters.md).

**Acceptance**

- [x] `RenderContractTests` and `RenderShaderContractTests` cover trimming,
  delayed, zero and indirect work including invalid arguments. A culled pass
  never invokes its work callback. No eager setup wait is added.
- [x] Verify equivalent dispatch outputs on graphics fallback and supported
  async compute, including wrapped culling counts and unavailable optional
  pipelines. Run affected `RendererSceneTests` and backend compute cases.

### Stage 3: Establish the screen drawing model

**Depends on Stage 1.** Common screen draws specify rectangles, a pixel
shader and parameters. The feature supplies only exceptional state.

```cpp
P->RenderTargets[0] = Output.GetRenderTargetBinding();
AddDrawScreenPass(Graph, Name, View, OutputViewport, InputViewport, PixelShader, P);
AddDrawScreenPass(Graph, Name, View, OutputViewport, InputViewport, State, P, Bind);
```

- [x] In Renderer unify `FScreenPassTexture` (texture and active rectangle),
  `FScreenPassRenderTarget` (output binding and load policy),
  `FScreenPassTextureViewport` (extent and rectangle) and
  `FScreenPassViewInfo` (immutable recording inputs). Share scale, offset,
  clipping and pixel-to-UV math. Derive output bindings once and preserve
  selected mip, slice and clear values. Keep input and output rectangles independent.
- [x] Implement `FScreenPassPipelineState` with shader references and
  fixed-function overrides. Resolve shared geometry and vertex declaration
  to retained handles on the render thread. At recording use
  `ApplyCachedRenderTargets` to complete a local PSO initializer from the
  active pass. Centralize viewport, scissor, binding and full-screen draw.
- [x] Provide default, explicit vertex/pixel and fixed-state, and custom
  binding forms over one `DrawScreenPass`. Use the same active shader for
  trimming and binding in the single-stage form. Custom binding receives
  commands and typed parameters. Stage 4 covers its complex consumers.
- [x] Migrate GTAO, Bloom, Water snapshot/reflection and buffer visualization.
  Migrate every remaining `AddFullscreenPass` and `TPreparedFullscreenPass`
  consumer now and delete both. Remove redundant geometry arguments and
  per-effect layout builders. Preserve feature-level shader readiness checks.

**Acceptance**

- [x] `PostProcessTests` and affected `RendererSceneTests` pass. Compare
  full/half resolution, odd extents, non-zero origins, split views and
  load-preserved pixels outside the output rectangle. Verify the bound PSO
  matches active attachments including resolves and depth access.
- [x] Ordinary screen callers neither assemble PSO initializers nor fetch
  geometry during worker recording. No retired fullscreen API remains.

### Stage 4: Migrate custom screen binding and readiness

**Depends on Stages 2 and 3.** Special effects reuse the common draw while
retaining their shader selection, failure behavior and history semantics.

- [x] Use the explicit state form for deferred fullscreen composition,
  directional lighting and contact-shadow fragment draws. Keep light volumes
  on their geometry path. Share readiness and PSO identity with
  [load preparation](../Runtime/Rendering/Pipeline/LoadPreparation.md).
- [x] Migrate PostProcessMaterial, display mapping, cloud composition/history
  and remaining custom screen work. Declare every selectable resource before
  registration. For multiple stages trim only bindings proven unused by all
  consumers. Keep fixed-function reads and runtime input candidates.
- [x] Replace command-only route wrappers with typed binding or completion
  callbacks. Publish route/history only when the corresponding work records.
  Remove redundant parameter captures, custom fullscreen pipeline factories
  and replaced geometry overloads. Update [display mapping](../Runtime/Rendering/Pipeline/HDRSceneColorAndDisplayMapping.md).

**Acceptance**

- [x] Run `PostProcessTests`, affected `MaterialRenderingVulkanTests` and
  `RendererSceneTests`. Check Copy/FXAA with Bloom on/off, material chains,
  additive lighting, contact-shadow compute/fragment/fallback and accepted
  versus rejected cloud history. No missing bindings or false publications.
- [x] Verify unavailable shaders or PSOs preserve the intended fallback
  before output publication. Document any remaining direct screen recordings
  by the distinct draw behavior they require.

### Stage 5: Give RDG ownership of parallel raster recording

**Depends on Stage 1.** A dispatch pass describes independent CPU recording
tasks for one raster pass. GPU compute queue selection remains orthogonal.

```cpp
Graph.AddDispatchPass(Name, P, ERDGPassFlags::Raster,
    [Pass](FRDGDispatchPassBuilder& Builder, const FParameters& Params)
    {
        Pass->Dispatch(Builder, Params.InstanceCulling);
    });
```

- [x] Add typed `AddDispatchPass` returning a pass handle. Require managed
  raster attachments. Reject SkipRenderPass and non-raster domains. Treat
  dispatch as a merge boundary. Schedule only retained passes.
- [x] Give `FRDGDispatchPassBuilder` an `AddPrerequisite(Task)` operation and
  `Launch(Record)` that creates one RDG-owned child list per ordered range.
  Pass its writer exclusively to the worker. Keep list creation, finishing,
  trace linkage, binding inheritance, join and insertion private to RDG.
  Derive resolved native bindings in the parent scope before launching work.
  Retain pass storage, native resources and tasks until the last writer exits.
- [x] Let Renderer choose ranges and viewport setup. Use the same range
  recorder for inline fallback when workers or backend support are unavailable.
  Preserve order by launch index even when tasks finish out of order. Begin
  and end attachments exactly once, including zero draws. Drain outstanding
  tasks on failure and never submit unfinished lists or publish false success.
- [x] Move GBuffer to this API and remove `FRDGBuilder::GetRenderPassInfo`.
  Remove the complete-pass branch from `FParallelCommandListSet`. Retain
  only its existing in-pass users until Stage 6. Disallow SkipRenderPass
  with graph-managed attachments after migrating the last manual owner.
- [x] Add `Graph.AddRecordingDependency(Producer, Consumer)` for CPU results.
  Validate same-graph handles and forward order. Ensure retention and wait before
  that consumer records, without a graph-wide join or GPU wait. Renderer
  owns an optional graph-lifetime `FMeshPassRecordingResult` with
  `bHasDraws` and `bAllDrawsRecorded`. Reduce per-range outcomes once.
  Gate SceneOcclusion readback on both fields. Update
  [execution](../Runtime/Rendering/Pipeline/RenderGraphExecution.md) and
  [GBuffer](../Runtime/Rendering/Pipeline/GBuffer.md).

**Acceptance**

- [x] `RenderContractTests` cover prerequisites, out-of-order completion,
  inline fallback, cancellation, resource lifetime, inherited static uniforms
  and empty passes. Verify no early join of unrelated work and no child
  recording for culled passes.
- [x] Run `GBufferQualificationTests` on Vulkan. Compare serial and parallel
  attachment outputs, load/store and clear behavior. Force delayed, empty
  and incomplete draws. Verify readback occurs only after successful nonempty
  recording. No Renderer code begins a graph-owned GBuffer pass.

### Stage 6: Unify mesh submission and retire legacy recording

**Depends on Stage 5.** Conventional mesh features submit prepared work
through Renderer. Renderer owns mesh selection and RDG owns every child list.

```cpp
auto Result = AddMeshPass(Graph, Name, MeshPass, View.ViewRect, P, Recording);
auto SimpleResult = AddSimpleMeshPass(Graph, Name, Type, View.ViewRect, P, Dynamic, CollectMeshBatches);
```

- [x] Return a setup error or registered pass handle from `AddMeshPass`.
  Accept an optional recording result only for consumers that need one.
  Prepare instance culling exactly once before registering the draw, preserve
  deferred setup and scene uniforms, and propagate failure without registering
  an invalid draw. Share prepared data across ranges of the same mesh pass.
- [x] Implement `Auto`, `Serial` and `Parallel` policies over one ordered
  range recorder. Use estimated counts for scheduling and clamp ranges after
  setup. Preserve serial sorted translucency, HybridSky far-depth viewport,
  draw overrides, and bucket boundaries. Auto uses measured workload inputs
  and existing worker limits. Forced parallel still honors backend constraints.
- [x] Migrate GBuffer, BaseSceneRendering, SceneColorRendering, directional
  shadows, water depth/shading and environment capture. For mixed in-pass
  work preserve draw order through ordered dispatch ranges or a single
  serial recorder. Preserve attachment contents across any explicit split.
- [x] Implement `AddSimpleMeshPass` for transient batch collection with
  graph-owned command storage and the same culling/submission path. Migrate
  applicable editor assistance and HitProxy work. Group overlay pipelines,
  order and IDs in a dedicated draw object. Keep non-mesh overlays ordered
  after scene picking and propagate failures before readback.
- [x] Delete `FParallelCommandListSet`, `DispatchDraw`, displaced
  `ExecutePass_RenderThread` entry points and feature-local child management.
  Update [frame preparation](../Runtime/Rendering/Pipeline/RendererFramePreparation.md).

**Acceptance**

- [x] Run `RendererSceneContractTests`, `RendererSceneTests` and
  `EditorRenderingTests`. Compare serial, automatic and supported parallel
  recording for empty, small and multi-range views. Check sorted translucency,
  sky depth, shadows, water, split views, selection IDs and overlay priority.
- [x] Run `SceneRenderQualificationTests` and confirm Stage 5 GBuffer
  evidence still covers the final submission path. Verify no duplicate
  culling builds, dropped or reordered ranges, or early setup waits.

## Final acceptance

- [x] All six stages pass. Search the workspace again for every retired
  declaration, call, forwarder and obsolete example. Check active contracts,
  shader macros, diagnostics, tests and both project trees. Keep historical
  records intact. Review remaining raw callbacks for genuinely custom work.
- [x] Verify Windows owner and consumer targets, including LevelEditor.
  Run `RDGQualificationTests` and affected Vulkan queue and recording cases.
- [ ] Verify macOS consumers and Metal queue and recording cases for
  the changed execution paths. Record unavailable required backend
  coverage as pending. Use broad builds only where the shared header or ABI
  change leaves consumer coverage uncertain.
- [x] Confirm the final rendering evidence covers the same inputs and
  configuration as the landed changes. Link existing qualification records
  where applicable. Keep separate shader ownership, mesh cache and render
  thread plans responsible for their own acceptance gates.
- [x] Validate updated documentation, record outstanding exceptions or
  changed decisions, and follow the [plan lifecycle](AGENTS.md#archive-workflow)
  only after all required evidence is available.

# UE 5.8 Renderer Architecture Roadmap

Summary: Align scene publication, visibility, mesh pass setup and RDG recording with UE 5.8 through one production rendering path.

Last reviewed: 2026-12-22

Status: Active
Completed:

## Current Status

P0 [Shader Architecture Alignment](../Plans/Archive/2026-12/UE58ShaderArchitectureAlignment.md)
has completed constructor migration, type separation, VF-scoped shader map
content, per-element binding and whole-material fallback. Stage 6 removed
the fixed owner and Cook requests. Stage 7 moved identity to the selected
map and linked the uniform cache to that publication. [Material Resource Architecture Alignment](../Plans/Archive/2026-12/MaterialResourceArchitectureAlignment.md)
completed P0b. Draws and PSO collection use material resources, and proxies
own uniform caches. P0c completed resource-owned PSO collection and
source-free first-draw qualification. Shader Stage 8 passed with stable
variant counts and smaller Cook outputs. P1 completed static command
publication and relevance indices. P2 moved complete GBuffer recording
lifetime into RDG. P3 moved dynamic command construction, element
masks, ordering, compaction and recording prerequisites into mesh passes.
P4 measured admission and ID lock contention and moved dynamic pipeline
IDs into pass-local tables. Command reference resolution depends on scene
cache publication. Bounds tests and immutable LOD selection can start earlier.
P4 Stage 1 completed per-view frustum and occlusion masks, primitive
relevance and static mesh visibility. Stage 2 launched visibility after
scene update and deferred frustum waits to per-view collection. Stage 3
moved occlusion decisions into visibility ranges using completed feedback
by component ID. Stage 4 computes receiver relevance and gathers immutable
dynamic providers in those ranges. Stage 5 gathers independent shadow
packets alongside receiver preparation and publishes mesh results directly
to view plans. [Stage 6](../Plans/Archive/2026-12/UE58VisibilityAndInitViews.md#stage-6-qualification-2026-12-19)
verified overlap and closed P4. Warm static preparation improved on the
qualification host. First publication and ordered multi-view collection
remain costly. P5 still owns receiver qualification, including the split-view
and water recording budgets. [P6 acceptance](../Plans/Archive/2026-12/ShadowPreparationOptimization.md#stage-4-final-acceptance-and-handoff)
verified shared caster inputs, per-pass bindings, hit proxies and resource
recovery against the current receiver implementation. Its Release comparison
passed with a single shadow draw scan. P5's separate gates remain open.
P7 owns the remaining RDG recording waits. This incorporates the renderer
work from RHI P21 without a separate scheduling experiment.

The current reference is `D:/Programs/UE_5.8`, version 5.8.2 CL 56702186.
P0c, Shader Stage 8, P3 and P4 Stage 0 used this version.
P0c, Shader Stage 8, P3 and P4 Stage 0 used `D:/Programs/UE_5.8`, version 5.8.2 CL 56702186.
Earlier plans retain their original reference versions and evidence.

## Outcome

Scene updates own stable geometry, material and command identity. Visibility
selects cached commands and emits dynamic build requests. A mesh pass owns
setup, instance data and recording inputs. RDG carries task dependencies and
retains pass data through its last CPU consumer. RHI owns ordered translation,
submission and GPU retirement. RenderThread publishes mutable state and waits
only where a consumer needs it.

Follow the ownership and dependency boundaries in UE's `RendererScene.cpp`,
`PrimitiveSceneInfo.cpp`, `SceneVisibility.cpp`, `MeshDrawCommands.cpp`,
`BasePassRendering.cpp` and `RenderGraphBuilder.cpp`. Change shared contracts
and migrate callers together when existing APIs force earlier waits.

## Program decisions

- Each migrated operation has one production owner. Inline execution uses the
  same work and publication rules. Dynamic providers, unsupported variants and
  backend capability fallbacks remain explicit supported cases.
- A comparison path needs a named removal stage in its owning plan. Remove it
  when that consumer switches. P8 audits removal across projects. Avoid adding
  asynchronous copies of the collected, prepared and resolved view pipeline.
- Separate command readiness and terminal failures from optional observations.
  Preserve output transactions, cache invalidation, resource retry, deterministic
  draw order and shutdown safety through every migration.
- Keep existing acceptance gates. The [static selection plan](../Plans/UEStaticMeshCommandSelection.md)
  owns retained hit admission and consumption, [shadow preparation](../Plans/Archive/2026-12/ShadowPreparationOptimization.md)
  owns caster reuse and projection, and [render thread alignment](../Plans/UERenderThreadMechanismAlignment.md)
  owns recording handoff, backend qualification and end-to-end budgets. Reconcile
  changes in the owning plan before replacing a decision. Reuse P17 and
  P18 evidence from the [RHI roadmap](RHICommandRecordingAndTranslation.md).

## Milestones

- [x] P0: [Shader Architecture Alignment](../Plans/Archive/2026-12/UE58ShaderArchitectureAlignment.md).
  [Stage 8](../Plans/Archive/2026-12/UE58ShaderArchitectureAlignment.md#stage-8-qualify-shader-ownership)
  records final counts, memory accounting, compilation and Cook sizes.
  Fallback, reload, device reset, retained drawing and source-free Game passed.
- [x] P0b: [Material Resource Architecture Alignment](../Plans/Archive/2026-12/MaterialResourceArchitectureAlignment.md).
  Removed aggregate render data and verified delayed work across map
  replacement and teardown.
- [x] P0c: [PSO Precache Architecture Alignment](../Plans/Archive/2026-12/PSOPrecacheArchitectureAlignment.md).
  Qualified resource-owned requests and game-thread collection without
  PSO revisions, including cooked Game first use.
- [x] P1: [Scene Static Mesh Command Publication](../Plans/Archive/2026-12/SceneStaticMeshCommandPublication.md).
  [Resource ownership](../Plans/Archive/2026-12/MeshDrawCommandResourceOwnership.md) and
  [shader publication](../Plans/Archive/2026-12/ShaderMapResourcePublication.md) are complete.
  [Stage 4](../Plans/Archive/2026-12/SceneStaticMeshCommandPublication.md#stage-4-implementation-and-measurements)
  verified one producer, stable LOD ranges and pass decisions, compact
  command indices and matching inline and threaded membership.
- [x] P2: [RDG Dispatch Pass and Recording Lifetime](../Plans/Archive/2026-12/RDGDispatchPassAndRecordingLifetime.md).
  Complete raster callbacks can return with pending child lists. RHI orders
  their replay and RDG drains CPU borrows through success and unwind.
  Render thread alignment Stage 4 retains native qualification.
- [x] P3: [Parallel Mesh Draw Command Pass Setup](../Plans/Archive/2026-12/ParallelMeshDrawCommandPassSetup.md). After P1 and P2, move dynamic
  command construction, sorting, instancing and CPU culling preparation into
  pass tasks. Accept visible command references and explicit build requests.
  Preserve element masks for compatible multi-element batches so one shared
  command supplies common bindings and each element supplies factory inputs.
  Keep a single-element path through the same processor.
  Accumulate GPUScene instance demand as draws are emitted, preserving persistent
  ID validation and dynamic allocation. Exit when recording can depend on setup
  directly and migrated callers require neither a synchronous setup loop nor
  a second section walk to rediscover factory support.
  The render thread still joins dynamic construction before cross-pass
  batch admission. Recording depends on the subsequent ordering and culling
  task. The P4 qualification includes that reader in InitViews timing.
  Spline instance payload extensions can proceed independently of P1.
  Preserve proxy-owned bindings until the GPUScene capability path replaces
  them for eligible platforms.
- [x] P4: [Visibility and Relevance Tasks](../Plans/Archive/2026-12/UE58VisibilityAndInitViews.md).
  Bounds classification can overlap command caching. Exit when
  relevance selects published commands by index, dynamic gathering feeds pass setup,
  and multi-view visibility has no mandatory per-range joins on RenderThread.
- [ ] P5: [Receiver Command Consumption](../Plans/UEStaticMeshCommandSelection.md).
  Integrate P4 with the static selection baseline gates. Exit when eligible warm hits require no batch
  recapture, resolved section arrays or full material resolution. Verify dynamic
  requests and use one selection path across interactive and prepare-only views.
- [x] P6: [Shadow and Remaining Mesh Passes](../Plans/Archive/2026-12/ShadowPreparationOptimization.md).
  After P5, migrate directional cascades, forward, water, translucency
  and auxiliary consumers. Exit when
  each uses the common pass contract with its own relevance and bindings,
  including verified caster reuse, hit proxies and resource recovery.
- [ ] P7: [Frame Lifecycle and Recording Integration](../Plans/UERenderThreadMechanismAlignment.md#stage-4-separate-asynchronous-recording-native-translation-and-submission).
  After P6, align scene update, init views, dynamic gathering,
  GPUScene publication, graph execution
  and final observation. Exit when the final consumers use completion events,
  the dedicated parallel raster route and fixed recording-wave joins are
  retired, and required output decisions still observe errors in time.
- [ ] P8: Renderer Migration Acceptance. After P7, audit every workspace
  consumer for duplicate caches, view intermediates, source mappings, switches
  and legacy task drains. Exit after obsolete paths are gone, retained state
  has a documented owner, and linked correctness and performance gates pass.

## Acceptance across plans

Follow [build](../Agents/BuildAndRun.md) and [test](../Agents/Testing.md)
selection. Preserve direct, instanced and indirect output across supported
thread modes. Include cold updates, warm static scenes, multi-view families,
cascades, material changes and resource replacement. Use the
[performance protocol](../Development/Build/RenderingPerformanceBaseline.md)
to separate dispatch delay, runnable time, actual overlap, consumer waits,
translation and frame time. Task counts alone cannot establish improvement.
Publish lasting contracts under Runtime Rendering as each owner changes.

# UE 5.8 Renderer Architecture Roadmap

Summary: Align scene publication, visibility, mesh pass setup and RDG recording with UE 5.8 through one production rendering path.

Last reviewed: 2026-12-28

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
remain costly. [P6 acceptance](../Plans/Archive/2026-12/ShadowPreparationOptimization.md#stage-4-final-acceptance-and-handoff)
covered the earlier cascade and auxiliary paths. Recheck changed consumers.
The earlier frame flow work delivered P5 and consumer-side recording publication.
On 2026-12-28 [view ownership](../Plans/Archive/2026-12/UE58RendererViewOwnership.md)
closed P7. The [final audit](../Plans/Archive/2026-12/UE58RendererViewOwnership.md#stage-4-close-frame-ownership-and-verify-consumers)
covers delayed recording and Vulkan replay in both RHI modes.
The [P8 investigation](../Investigations/RendererVisibilityAndShadowScheduling.md)
records Release application frames and the 1024-primitive scheduling cliff.
Stage 3 and Stage 4 both show delayed shadow gathering on two workers.
Exclusive timing, translation traces and independent qualifications remain open.
Stage 0 used UE 5.8.0 CL 53629095. Earlier 5.8.2 CL 56702186 evidence
remains scoped to its recorded inputs.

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
- Switch each consumer and delete its old path together. Merge dependent
  changes when splitting requires a compatibility layer. P8 audits the result.
- Separate command readiness and terminal failures from optional observations.
  Preserve output transactions, cache invalidation, resource retry, deterministic
  draw order and shutdown safety through every migration.
- [Static selection qualification](../Plans/UEStaticMeshCommandSelection.md)
  retains split-view, water and reload costs. [Render thread qualification](../Plans/UERenderThreadMechanismAlignment.md)
  retains occlusion, backend and end-to-end gates. Preserve applicable P17
  and P18 evidence from the [RHI roadmap](RHICommandRecordingAndTranslation.md).
  Performance gates remain open independently of the structural migration.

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
- [x] P5: Receiver command consumption (frame flow history at `2ca325e4a`).
  After P4, select commands during relevance and consume scene instance ranges
  directly. Exit when no warm receiver enters generic geometry preparation.
- [x] P6: [Shadow and Remaining Mesh Passes](../Plans/Archive/2026-12/ShadowPreparationOptimization.md).
  After P5, migrate directional cascades, forward, water, translucency
  and auxiliary consumers. Exit when
  each uses the common pass contract with its own relevance and bindings,
  including verified caster reuse, hit proxies and resource recovery.
- [x] P7: [View ownership and frame integration](../Plans/Archive/2026-12/UE58RendererViewOwnership.md).
  After P5 and P6, remove duplicate view preparation and resolution storage.
  Exit when each feature owns its work through consumption, changed paths
  preserve output and failures drain borrowed work safely.
- [ ] P8: After P7, verify the [workspace audit](../Plans/Archive/2026-12/UE58RendererViewOwnership.md#stage-4-close-frame-ownership-and-verify-consumers)
  and quiet-lane timings with scheduler states and bounded application frames.
  Close the roadmap when independent qualification gates also pass.

## Acceptance across plans

Follow [build](../Agents/BuildAndRun.md) and [test](../Agents/Testing.md)
selection. Preserve direct, instanced and indirect output across supported
thread modes. Include cold updates, warm static scenes, multi-view families,
cascades, material changes and resource replacement. Use the
[performance protocol](../Development/Build/RenderingPerformanceBaseline.md)
to separate dispatch delay, runnable time, actual overlap, consumer waits,
translation and frame time. Task counts alone cannot establish improvement.
Publish lasting contracts under Runtime Rendering as each owner changes.

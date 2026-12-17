# Parallel Mesh Draw Command Pass Setup Plan

Summary: Give mesh passes ownership of setup, compacted source ranges and recording dependencies.

Last reviewed: 2026-12-17

Status: Archived
Completed: 2026-12-17

## Current Status

Stage 1 is complete on [P2](RDGDispatchPassAndRecordingLifetime.md) at `dbae88d17`.
A pass owns its task, ordered commands, source lookup, ranges and instance
culling data. Full-pass recording depends on setup. Material selection and
batch admission precede final ordering. Stage 2 on `e8093de53` moves
dynamic command generation and minimal pipeline preparation into pass
setup. Both stages passed. Final Win64 Debug validation covered 468 test
executions across six targets, including the static mesh Vulkan suite
in both recording modes. The only subsequent edits were documentation.
The [visibility plan](../../UE58VisibilityAndInitViews.md) owns the post-P3
quiet baseline and publication dependency check.

The direct ID stream is shared across passes of one resolved view. Its exact
size and deferred culling batches are CPU consumers of compaction. The
family queues dynamic construction for all views before admission and
dispatches final setup before resolving these consumers. Sky capture
queues all faces before admitting them and uploading each face's IDs. See the [GPUScene contract](../../../Runtime/Rendering/Scene/GPUScene.md)
and [recording contract](../../../Runtime/Rendering/RHI/RHICommandExecution.md).

## Goal

Follow local UE 5.8.2 CL 56702186, Renderer/Private/MeshDrawCommands.cpp.
`DispatchPassSetup` (1373–1494) owns the task, `WaitForSetupTask` (1521)
serves synchronous readers, and `Dispatch` (1798 onward) schedules estimated
ranges with a prerequisite and reads actual counts on workers.
Use the existing recording group, instance culling manager and RDG uploads.
Keep deterministic order and the serial path. See [testing](../../../Agents/Testing.md)
and [build](../../../Agents/BuildAndRun.md).

## UE comparison

- UE 5.8.2 `SceneRendering.h` (1939, 2799) gives each view a
  `FGPUScenePrimitiveCollector` and the renderer a `FGPUSceneDynamicContext`.
  `GPUScene.cpp` (225, 311, 2066, 2199) separates Add and Commit from
  submission storage and release. Keep both roles. The P2 baseline split
  the view between a temporary collector and a passive collection.
  The view now owns one collector with committed records. The family context
  retains allocation and upload lifetime.
  Durin receives prepared primitives instead of UE mesh element callbacks
  and uses paired slots for dynamic primitives. Keep the existing allocator.
- UE `MeshDrawCommands.cpp` (1168, 1491–1508, 1658) sets up commands in
  the task and defers instance offsets until the collector can be consumed.
  Durin needs exact CPU ID lists for RDG upload and CPU culling batches.
  Dispatch every family pass before joining those readers. Recording can
  depend directly on unfinished setup when no prior reader needs its output.
- UE builds dynamic commands during setup. The original render-thread
  construction path and the Stage 2 migration are compared below.

## Stage 2 comparison and admission contract

- UE 5.8.2 `Renderer/Private/MeshDrawCommands.cpp` (606–698, 1087, 1168)
  feeds visible dynamic meshes and uncached static requests into a local
  pass processor before ordering and instance setup. Durin's render thread
  previously constructed one command for every miss. Queue misses beside
  cached references and use the pass setup task for construction.
- UE `Renderer/Public/MeshPassProcessor.inl` (59–206) initializes one
  command for shared material bindings and applies a 64-bit batch element
  mask before factory bindings and geometry. The Stage 1 baseline flattened batches
  before sorting and lost element positions. Retain the original position through
  sorting. Split incompatible material, pipeline and primitive inputs and
  separate mask windows. Keep the same binding code for a single element.
- UE builds minimal state in `MeshPassProcessor.inl` (90–120). The local
  pass set interns it in `MeshPassProcessor.cpp` (560). With on-demand
  shader creation disabled, `MeshDrawCommands.cpp` (1207–1226, 1467–1477)
  chains render-local shader initialization after setup. The decision tests
  the runtime setting and RHI support at lines 1512–1519. Draw submission
  applies render targets and binds the full PSO (1262–1297 in
  `MeshPassProcessor.cpp`).
- Durin's original `ResolvePipeline` checked the rendering thread even though
  static cache workers already use PrepareShaders and PreparePipeline.
  ShaderMap.cpp publishes lazy RHI shader slots atomically. DynamicRHI.cpp
  and GetPipelineStateId synchronize fixed states and shared identities.
  Capture the installed material map and uniform group before dispatch.
  Resolve minimal state in setup once per compatible request. Preserve
  Durin's shared identity table and on-demand shader path. Hit proxies
  retain immediate picking inputs and each cached segment has one element.
- Durin withholds a failed batch across passes. Before admission can erase
  prepared draws, join pass construction and reduce failures on the render
  thread. Retain independent water passes. The pass then owns final setup
  and its recording prerequisite. UE does not need this CPU admission join.

## Stage 1 verification

Win64 Debug on the P2 baseline plus Stage 1. The delayed recording fixture
holds setup behind an event until dispatch returns, compacts 513 estimated
draws to three commands and verifies replay order, one rejection and five
successful source draws. This isolates the dependency from scheduler timing.
The normal setup path also verifies completion at the direct ID reader.
Passed with `DevTool test` on 2026-12-17.

- RendererSceneContractTests 186 and StaticMeshTests 197.
- `DURIN_MESH_DRAW_RECORDING=parallel` passed StaticMeshRenderPreparationVulkanTests
  36, WaterSurfaceRenderingVulkanTests 4 and SkyBoxVulkanIntegrationTests 2.
- `DURIN_MESH_DRAW_RECORDING=serial` with `DURIN_RHI_EXECUTION=inline`
  passed StaticMeshRenderPreparationVulkanTests 36.

No Metal or performance qualification is claimed.

## Stage 2 verification

The shadow processor fixture uses a sparse mask with bit 63 and a masked
invalid element. It verifies source order and different raster biases with
identical stable bindings. A second request selects the invalid element
after a valid one, exercises asynchronous rollback and verifies that no
partial batch survives admission. A successful asynchronous request with
the retained shader map must match the direct processor's source order,
pipeline identity and both shader stages' bindings. The fixture also checks
material changes, mask window boundaries and a zero mask.

Win64 Debug, `e8093de53` with the Stage 2 changes, 2026-12-17.
Forced parallel recording passed StaticMeshRenderPreparationVulkanTests
36, WaterSurfaceRenderingVulkanTests 4, SkyBoxVulkanIntegrationTests 2
and EditorGridVulkanTests 7. Serial recording with inline RHI passed the
same 36 static mesh Vulkan cases, RendererSceneContractTests 186 and
StaticMeshTests 197. The deliberate invalid geometry case logs a command
build failure and verifies rollback.

The Vulkan suite compares static and dynamic materials, split-view cold
and warm upload ranges, grouped instance ID bytes, hit proxy IDs and pixel
references. Both recording configurations run the same assertions. This
is a correctness check without a performance or Metal result.

## Implementation Stages

### Stage 1: Own pass setup and recording dependencies

- [x] Accumulate GPUScene demand during emission. Preserve persistent validation,
  dynamic allocation and the standalone hit proxy path.
- [x] Move admitted sorting, compaction, source indices, pass ranges and CPU
  culling into pass-owned setup. Dispatch the family before consuming outputs.
- [x] Depend on setup in recording. Keep synchronous readers and teardown safe.
  Verify delayed setup, reduced ranges, ordered replay, culling and fallback
  with Renderer contracts and Vulkan integration.
- [x] Update the roadmap and runtime contracts.

### Stage 2: Consume dynamic build requests and element masks

- [x] Move dynamic command creation behind explicit build requests alongside
  cached references. Preserve admission and failed-batch withholding.
- [x] Preserve element masks, shared bindings and per-element factory inputs
  through one processor for compatible single and multi-element batches.
- [x] Qualify migrated callers, eliminate obsolete preparation paths and
  compare ordered membership, uploads and render output in both modes.

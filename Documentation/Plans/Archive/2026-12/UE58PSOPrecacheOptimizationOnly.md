# UE 5.8 PSO Precaching as a Performance Optimization Plan

Summary: Make material preparation and drawing independent of PSO precaching. Delay proxies only for outstanding required work.

Last reviewed: 2026-12-26

Status: Archived
Completed: 2026-12-26

## Current Status

Completed on Durin `11932e346` plus this change against local UE 5.8.2
CL 56702186. Supersedes the success and retry gates in the
[completion migration](UE58MaterialPSOCompletion.md). Engine, plugin and
Sandbox searches found no remaining consumers of the withdrawn APIs.

- **A and B.** Zero skips an input. Material callers append unique IDs.
  Only pending required work delays proxies. Completion says nothing about
  native success. The RHI owns failure evidence and draw acquisition.
  Existing joining and replay coverage plus a failed retained graphics
  warmup followed by a successful draw cover both demand paths. Tests also
  cover duplicate acquisitions, mixed failures, priority and invalidation.
- **C.** PostLoad still prepares the default program. The original component
  path started missing scene permutations only when warming was enabled.
  Moving demand into every proxy lookup also compiled detached snapshots.
  `SceneBindingRequestsTheInheritedPermutation` exposed that extra demand.
  Mesh and water now bind through `GetRenderProxyForScene`. The shader owner
  handles first scene use, including nondefault quality and feature level.
  Manual edits and failed attempts stay with the compiler. Disabling warming
  still prepares the low feature level. A broken parent falls back and
  recovers in both modes without a new request over eight idle ticks.
- **D and E.** A single binding lookup uses the structural material closure
  before redraw callbacks. The old parent ID can remain valid across child
  depth overrides. World coalesces dirty primitives and applies them before
  view submission. Static edits may recreate primitive proxies while retaining
  material proxies. Numeric edits preserve both. Direct scene inspections
  bypassing view submission must drain World updates each frame. Pumping
  only PSO completions left one of two primitives waiting after settings
  changes. The Vulkan fixture now follows the normal frame boundary.
  Thumbnail readiness still checks requested content. Nested collection
  covers replacement before delivery, duplicate IDs and out-of-order wakes.

Win64-Debug-DurinEditor passed all 20 native targets on the implementation.
MaterialSceneVulkanTests and MeshPSOPrecacheVulkanTests passed again after
the last test-only edits.

- RHIPipelineCreationTests, RHICommandListTests, RendererSceneContractTests,
  MeshPSOPrecacheVulkanTests, StaticMeshRenderPreparationVulkanTests,
  RendererResourceReloadVulkanTests, WorldTests, WaterSurfaceRenderingVulkanTests
- MaterialRuntimeTests, MaterialSceneVulkanTests, StaticMeshSceneVulkanTests,
  StaticMeshTests, SceneImportVulkanTests, ThumbnailVulkanTests, ThumbnailTests,
  MaterialThumbnailTests, TextureThumbnailTests, StaticMeshThumbnailTests,
  EditorShellTests, ContentBrowserWorkflowTests

Win64-Debug-DurinGame passed MaterialGamePreparationTests. Build-only coverage
includes Game MaterialCookGameDrawTests and Editor VolumetricCloudVulkanTests
and MeshPSOPrecacheVulkanQualificationTests. The external cooked draw corpus
and GPU qualification runs were outside this gate. DocTool checked changed
documents and the plan catalog including archives.

## Goal

With precaching disabled, the same material configurations must load, fall
back, recover and draw. Precaching may change latency and proxy timing.
Materials own shader preparation and fallback. Engine aggregates pending
work. World owns proxy recreation. RHI enforces actual draw requirements.

UE references under `Engine/Source/Runtime` include
`Engine/Private/Materials/MaterialShared.cpp:3315` (skip unavailable inputs),
`Engine/Private/PSOPrecacheMaterial.cpp:798` (wait for completion),
`Engine/Private/ShaderCompiler/ShaderCompiler.cpp:2418` (batch propagation)
and `RHI/Private/PipelineStateCache.cpp:709` (draw failures).

## Implementation Stages

### Stage 0: Resolve ownership and failure boundaries

- [x] Trace Engine and Sandbox callers. Record the first material demand for
  PostLoad, runtime creation and scene quality changes. Reproduce missing
  programs with precaching off. Identify render submissions that bypass
  World updates. Resolve the following obstacles before dependent edits.

| Obstacle | Required resolution |
| --- | --- |
| [Proxy acquisition](../../../../Engine/Source/Runtime/Engine/Private/Materials/MaterialProgramPreparation.cpp#L293) can install a missing resource without starting compilation. | Establish material-owned demand for each feature level and quality before deleting component retries. Respect manual compilation and cooked data. |
| A draw may join an in-flight precompile or need a fresh attempt after failure. | Test both paths. Preserve required draw failure handling and release every cached acquisition exactly once. |
| A child can change drawing resources while its parent ID remains valid. | Propagate binding changes independently of ID retirement. Include withheld components and protect unaffected siblings. |

### Stage 1: A — Remove transactional admission

- [x] Replace `FMaterialPSOAdmission` and component rejection with valid IDs
  appended per eligible input. Skip unsupported factories and unavailable
  maps. Keep internal misuse checks and diagnostics. Verify mixed inputs
  retain valid work, empty sets complete inline and shutdown admits nothing.

### Stage 2: B — Wait for completion only

- [x] After A, count only active Required attempts. Failure ends that wait.
  Other pending dependencies still count. Optional work never delays a proxy.
  Remove material success gates. Preserve RHI failure evidence and cached
  release accounting. Verify shared peers, partial failure, duplicate IDs,
  graphics demand after failed warming and one completion for the current set.

### Stage 3: C — Move shader demand to materials

- [x] After B, implement the Stage 0 demand path. Remove whole-set readiness
  checks, `bPSOPrecacheSubmissionPending` and per-tick resubmission. Verify
  fallback while compiling, after failure and on recovery with precaching
  both enabled and disabled. Verify no repeated compile requests on idle ticks.

### Stage 4: D — Batch material changes before drawing

- [x] After C, remove component discovery from PSO release and delete
  `RefreshStalePSOPrecache`. Reuse the affected material closure. Query
  bindings at most once per relevant batch and mark each affected primitive
  dirty once. Verify overlapping roots, reparenting, depth overrides and
  value-only edits. Check current bindings before the next draw, including
  paused and preview worlds. Drop immediate proxy removal assertions.

### Stage 5: E — Simplify consumers and verify parity

- [x] After D, consolidate proxy gating around pending work and strategy.
  AlwaysCreate skips waiting. Remove redundant state, diagnostics and tests
  for synthetic rejection. Keep thumbnail content checks in thumbnail code.
  Verify replacement, unregister, late completion and Renderer shutdown.
  Avoid persistent observers, global per-frame scans and device generations.
- [x] Update [load preparation](../../../Runtime/Rendering/Pipeline/LoadPreparation.md),
  material and test contracts. Record tested revision, presets, results and
  gaps under Current Status using the [build](../../../Agents/BuildAndRun.md) and
  [test](../../../Agents/Testing.md) workflows.

Cover RHI and Engine with `RHIPipelineCreationTests`, `RendererSceneContractTests`,
`MaterialRuntimeTests` and `WorldTests`. Verify actual rendering with
`MeshPSOPrecacheVulkanTests`, `StaticMeshRenderPreparationVulkanTests`,
`RendererResourceReloadVulkanTests` and `ThumbnailVulkanTests`. Check cooked
demand with Game `MaterialGamePreparationTests` and build affected qualification
consumers. Validate changed documents and the plan catalog including archives.

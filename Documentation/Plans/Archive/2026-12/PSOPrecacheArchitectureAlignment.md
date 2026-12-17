# PSO Precache Architecture Alignment Plan

Summary: Align material PSO request lifetime and collection with UE 5.8 before Shader Stage 8.

Last reviewed: 2026-12-16

Status: Archived
Completed: 2026-12-16

## Current Status

All stages passed. P0c on the
[renderer roadmap](../../../Roadmaps/UE58RendererArchitecture.md) is complete.
[Shader Stage 8](UE58ShaderArchitectureAlignment.md#stage-8-qualify-shader-ownership)
passed the final ownership checks using this lifecycle baseline.

## Goal

Use the accepted game-thread material for PSO collection. Remove both
PSO revision counters, asset observer ownership and collection dependencies
on proxy publication. Keep the existing pipeline cache and drawing policy.

## Resource lifetime

| Event | FMaterialResource and PSO ownership |
| --- | --- |
| Numeric edit or repeat publication | Keep the resource and its reusable requests. |
| Child switches parent or starts using its own permutation | Resolve the new drawing resource. Refresh affected component bindings. Keep the former parent available to other users. |
| Recompile for the same configuration | Reuse the resource. If scheduling clears the program, release at that point. Reject admission until an accepted map exists. Replacement in place ends old coverage even if the proxy remains live. |
| Configuration removed, resource rebuilt or asset destroyed | Detach the resource and release its requests before deferred destruction. Create a resource on the next configuration demand. A retained old draw can finish using its installed map. |
| Renderer or device reset | Retire renderer-wide work at the existing lifecycle boundary. Ordinary material edits never flush the global manager. |

UE separates shader map assignment from resource deletion. Durin also allows
explicit editor requests against mutable resources. Releasing obsolete requests in place preserves the
resource across edits. Removing an override can immediately repopulate a
local editor compilation resource while drawing rejoins the parent.

## Implementation Stages

### Stage 0: Trace material and request ownership

- [x] Trace local UE 5.8 under Engine/Source/Runtime/Engine. In
  Private/Materials/Material.cpp, FindOrCreateMaterialResource reuses a
  matching configuration. MaterialInstance.cpp updates static permutations
  and defers deletion of discarded resources. MaterialShared.cpp assigns
  shader maps separately from CollectPSOs and PrepareDestroy_GameThread.
  The latter releases registered requests before deferred destruction.
- [x] Distinguish shared request keys and global clear in Private/PSOPrecacheMaterial.cpp
  from component recreation. Private/PSOPrecache.cpp excludes editor hosts
  from automatic component and resource precaching. Durin defaults to Game
  and also supports explicit requests during editing.
- [x] Trace Durin's ScheduleMaterialEdit, accepted map publication, dependent
  resources, detachment and delayed collection. Scheduling can clear the
  accepted program before compilation. A policy edit can reuse its map.
  A retained render proxy can outlive the asset.

### Stage 1: Bind PSO requests to material resources

- [x] Register shared work once per resolved FMaterial. Remove the asset
  observer wrapper, unconditional update-context invalidation and material
  revision from request identity. Preserve independent caller cancellation.
- [x] Release work when an accepted program is cleared, replaced or detached.
  A policy change on a live Durin resource must also retire affected work
  because explicit precaching can run during editing. Preserve unchanged
  publications and numeric parameters. Never invalidate a shared parent
  simply because one child changes its binding.
- [x] Verify delayed retirement, independent resources sharing a map,
  completion, cancellation and Vulkan component readiness.

Win64 Debug on 2026-12-16, base `4ebf09abb` plus the Stage 1 changes.
RendererSceneContractTests passed 189 cases, StaticMeshRenderPreparationVulkanTests
passed 33, and StaticMeshTests passed
`FObjectCacheContextTests.ReusesTypedCandidatesForMeshesAndEffectiveMaterialBindings`.
The Vulkan component case switches parents with a visible and a withheld
proxy. The contract test checks release before reentrant notification.
The shared Engine header also selected unrelated editor and asset suites.
Validation focused on the request manager, component bindings and query changes.

### Stage 2: Collect from the game-thread shader map

UE 5.8 uses the game-thread map in Engine/Private/PSOPrecacheMaterial.cpp
and creates collectors in Materials/MaterialShader.cpp. Renderer/Private/ShadowDepthRendering.cpp
selects the default resource directly while computing culling from the original
material. Durin uses synchronous collection to keep mutable editor resources
on the game thread. Only native pipeline compilation runs asynchronously.

- [x] After Stage 1 move selection and initializer construction to the game
  thread at admission. Use GameThreadShaderMap and the matching default
  resource, share pass policy with drawing and preserve shadow raster state.
  Submit through the existing pipeline cache and keep native compilation asynchronous.
- [x] Delete PSORevision and RenderingThreadPSORevision together with
  publication arguments, implicit publication from FromMaterial, RT readiness
  polling and retained collector preparation. No substitute version, snapshot
  key, secondary queue or compatibility overload. Verify RHI input ownership
  and device invalidation during collection.

Win64 Debug DurinEditor on 2026-12-16, base `d34a8fad2` plus Stage 2.
DevTool test targets RendererSceneContractTests (186),
StaticMeshRenderPreparationVulkanTests (33) and EditorGridVulkanTests (7)
passed. Coverage includes RHI input retention, manager invalidation from a
second thread during collection, reentrant configuration changes, a resource
without an installed map, admission while the render thread is blocked and
draw parity. Cached pipelines can make a rebound proxy immediately eligible.
The shared material and test headers broadened affected selection beyond
direct consumers. Validation focused on these three targets. Engine, Sandbox
and RoadWeaver source and tests contain no obsolete installation counters
or collector preparation APIs.

### Stage 3: Qualify lifecycle and hand off to Shader Stage 8

- [x] With Stage 2 complete, verify parent changes, static permutation
  removal, reload, failure, shutdown, default shadows, first draw and
  source-free Game replay. Audit Engine, Sandbox and RoadWeaver for obsolete
  symbols. Keep renderer configuration and device resets scoped to their owners.
- [x] Confirm the [runtime contract](../../../Runtime/Rendering/Pipeline/LoadPreparation.md)
  and release Shader Stage 8 using [build](../../../Agents/BuildAndRun.md) and
  [test](../../../Agents/Testing.md) evidence.

#### Stage 3 evidence, 2026-12-16

Local UE 5.8.2 CL 56702186 at `D:/Programs/UE_5.8` releases request IDs in
`FMaterial::PrepareDestroy_GameThread` before deferred deletion. The instance
path updates static permutations separately. In Renderer/Private/MeshPassProcessor.cpp
the draw path checks the full graphics initializer. Durin checks the first
submitted mesh PSO through the same validation path used by later draws.

Windows MSVC x64, Debug, Vulkan RTX 3090, base `132f92be8` plus Stage 3.
DevTool Editor targets passed RendererSceneContractTests (186),
StaticMeshRenderPreparationVulkanTests (36), MaterialShaderReloadTests (1),
MaterialCompileShutdownTests (1) and MaterialCookTests (6). Cases cover
parent rebinding, static permutation removal with a retained old resource,
default shadow shaders with requested culling, failed collection, renderer
shutdown and independent device, shader and configuration invalidation.
The shared procedural geometry header also built MaterialCollectionRenderQualificationTests.
Timing qualification and unrelated Renderer module selections were outside this gate.

[Cook and Game replay](../../../Runtime/Rendering/Materials/MaterialSystem.md) used
a fresh `Build/PSOStage3-Final-132f92be8` corpus. Win64-Debug-DurinGame
MaterialCookGameDrawTests passed all eight cases in qualification mode.
Replay exposed two gaps. Cook excludes HitProxy while renderer settings may
enable it. The collector now honors the accepted map's editor-pass flag.
Procedural draws use interleaved vertices, so the fixture shares their actual
declaration with precache. Six valid snapshots verified full PSO hits, zero
misses, late, failed or untracked uses and pixel readback. Two broken
libraries rejected admission. ShaderBuild stayed unloaded.
Engine, Sandbox and RoadWeaver source and tests contain no retired asset
request owner, installation counters or retained preparation interfaces.

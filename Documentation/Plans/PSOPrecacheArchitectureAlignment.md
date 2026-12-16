# PSO Precache Architecture Alignment Plan

Summary: Align material PSO request lifetime and collection with UE 5.8 before Shader Stage 8.

Last reviewed: 2026-12-16

Status: Active
Completed:

## Current Status

Stages 0 and 1 are complete for P0c on the
[renderer roadmap](../Roadmaps/UE58RendererArchitecture.md).
[Shader Stage 8](UE58ShaderArchitectureAlignment.md#stage-8-qualify-shader-ownership)
requires completion of this plan. Stage 2 removes the remaining installation
counters when collection stops reading render-thread state.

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
explicit editor requests against mutable resources. Revisit in-place release
when qualifying editor admission. Do not rebuild every resource on each edit
or add an identity object to simulate a rebuild.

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

- [ ] After Stage 1 move selection and initializer construction to the game
  thread at admission. Use GameThreadShaderMap and the matching default
  resource, share pass policy with drawing and preserve shadow raster state.
  Submit through the existing pipeline cache and keep native compilation asynchronous.
- [ ] Delete PSORevision and RenderingThreadPSORevision together with
  publication arguments, implicit publication from FromMaterial, RT readiness
  polling and retained collector preparation. No substitute version, snapshot
  key, secondary queue or compatibility overload. Verify RHI input ownership
  and device invalidation during collection.

### Stage 3: Qualify lifecycle and hand off to Shader Stage 8

- [ ] With Stage 2 complete, verify parent changes, static permutation
  removal, reload, failure, shutdown, default shadows, first draw and
  source-free Game replay. Audit Engine, Sandbox and RoadWeaver for obsolete
  symbols. Keep renderer configuration and device resets scoped to their owners.
- [ ] Confirm the [runtime contract](../Runtime/Rendering/Pipeline/LoadPreparation.md)
  and release Shader Stage 8 using [build](../Agents/BuildAndRun.md) and
  [test](../Agents/Testing.md) evidence.

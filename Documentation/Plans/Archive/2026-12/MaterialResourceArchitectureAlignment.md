# Material Resource Architecture Alignment Plan

Summary: Align material resource ownership, proxy selection and draw and PSO consumers with local UE 5.8.

Last reviewed: 2026-12-16

Status: Archived
Completed: 2026-12-16

## Current Status

Stages 0 through 6 are complete. Win64 Debug verified Editor reload,
retained drawing, asynchronous teardown and source-free Game replay on
[final inputs](#stage-6-remove-aggregate-material-render-data).
P0b is complete on the [renderer roadmap](../../../Roadmaps/UE58RendererArchitecture.md).
[Shader Stage 8](../../UE58ShaderArchitectureAlignment.md#stage-8-qualify-shader-ownership)
still gates [P1 Stage 3](../../SceneStaticMeshCommandPublication.md#stage-3-schedule-dirty-builds-and-publish-at-first-use).

## Goal

Use FMaterial for material behavior and installed maps, FMaterialResource for
the concrete material or instance and FMaterialRenderProxy for parameter
access, uniform caching and fallback selection. Migrate consumers directly.
Remove obsolete APIs without adapters, new snapshots or parallel lookup paths.

Follow local UE 5.8 Engine/Source/Runtime/Engine, particularly Public/MaterialShared.h,
Private/Materials/MaterialInstance.cpp, Private/Materials/MaterialRenderProxy.cpp
and Private/PSOPrecacheMaterial.cpp. Durin supports a per-instance depth-write
policy that does not change compiled shaders. Resource ownership must reflect
that policy while preserving shader sharing. See the [material contract](../../../Runtime/Rendering/Materials/MaterialSystem.md#renderer-boundary).

## Implementation Stages

Each stage depends on the preceding stage. Use the [build](../../../Agents/BuildAndRun.md)
and [test](../../../Agents/Testing.md) workflows for changed owners and consumers.

### Stage 0: Separate material resource and shader ownership

- [x] Select the nearest effective render resource independently of the static
  permutation owner. Parameter-only instances inherit the resource.
- [x] Give effective depth overrides a local resource with the shared map,
  without a second Cook payload or rendering compile request. Check inheritance,
  edits and configuration-specific publication in native tests.

Validation on 485e2475d plus the Stage 0 changes used Win64 Debug.
All 16 Editor targets in `@material` passed, including edits that change
the nearest drawing owner without submitting shader work. All eight Game
`MaterialCookGameDrawTests` qualification cases passed against the fresh
`DURIN_MATERIAL_GAME_CORPUS_DIR=Build/MaterialResourceStage0Replay` corpus.
Low quality lookup stayed allocation-free until preparation. The depth
override received a distinct resource and the identical map. The material
selection covers the changed Engine and DurinEd callers. Sandbox and
RoadWeaver have no direct callers. Full workspace and Metal tests were outside
this selection.

### Stage 1: Expose effective properties through FMaterial

- [x] Implement blend, shading, culling, depth and sky queries on the concrete
  resource. Remove the external DrawingMaterial argument. Verify an edit during
  compilation cannot mix new compile properties with an old map.

The resource reads compiled fields from the installed map and refreshes
compatible sky and depth policies on installation and structural updates.
Proxy, PSO and thumbnail consumers use that resource. The old asset accessors
and external drawing argument are gone from Engine, Sandbox and RoadWeaver.
Stage 5 removes the remaining PSO property copies.

Win64 Debug on 7334e35f6 plus Stage 1 passed the Editor all build, `@material`
(659 cases), RendererSceneContractTests (186), StaticMeshRenderPreparationVulkanTests
(33) and all eight Game MaterialCookGameDrawTests against the fresh
`Build/MaterialResourceStage1Replay` corpus. Coverage includes superseded
background compilation, map reuse after policy edits, and cooked resource
queries against the published draw state. The shared test helper triggered
workspace-wide selection. Validation focused on material, drawing and PSO
consumers because the helper only changed how it reads material properties.
Full workspace tests and Metal remain untested.

### Stage 2: Publish rendering thread maps on FMaterial

- [x] Move map installation, completeness and retirement from proxies to resources.
  Verify pending, cancellation, reload, parent replacement and destruction with
  queued work, including resource lifetime after asset detachment.

The local UE 5.8 reference is FMaterial::SetRenderingThreadShaderMap and
FMaterial::PrepareDestroy_GameThread in Private/Materials/MaterialShared.cpp.
Durin batches installations by resource and defers final deletion when the
last reference drops outside the active render thread. Clearing the render
map on asset detachment broke retained duplicate proxies. Detachment now drops
game-thread state while queued users retain their installation. The lifetime
test verifies publication without a proxy, access across GC and final release.

Win64 Debug on 17e884ed7 plus Stage 2 passed the Editor all build, `@material`
(660 cases including pending work, cancellation, reload and parent changes),
RendererSceneContractTests (186), StaticMeshRenderPreparationVulkanTests (33)
and all eight Game MaterialCookGameDrawTests against the fresh
`Build/MaterialResourceStage2Replay` corpus. DirectionalShadowBaselineVulkanTests
compiled after fixture migration. No timing qualification ran. The shared
fixture triggered workspace-wide selection. Tests focused on the changed
material and draw paths. Full workspace tests and Metal were outside this run.

### Stage 3: Return materials from render proxies

- [x] Resolve the selected FMaterial and fallback proxy using UE's selection
  contract. Remove proxy copies of properties and compilation state.
  Verify inherited parameters and fallback uniform bindings together.

The local UE 5.8 references are Public/Materials/MaterialRenderProxy.h,
Private/Materials/MaterialRenderProxy.cpp and Private/Materials/MaterialInstance.cpp.
Selection returns the resource and identifies the proxy for parameter lookup.
Durin always sets the output proxy, including direct hits, and rejects invalid
parameter bindings during selection. FMaterial publishes properties and
compilation state with its map. Proxies retain instance bindings and build
temporary draw data for consumers scheduled for Stage 4.

Win64 Debug on efa557daa plus Stage 3 passed the Editor all build, `@material`
(660 cases), RendererSceneContractTests (186), StaticMeshRenderPreparationVulkanTests
(33), TextureCookIntegrationTests (4) and Game MaterialCookGameDrawTests (8)
using `Build/MaterialResourceStage3Replay`. Coverage includes inherited scalar
overrides with distinct caches, feature-level fallback bindings, missing-map
diagnostics and targeted invalidation on first resource assignment. The shared
test fixture selected the workspace. Execution focused on affected consumers.
DirectionalShadowBaselineVulkanTests and MaterialCollectionRenderQualificationTests
compiled only. Full workspace tests, timing qualification and Metal were outside
this run.

### Stage 4: Migrate draw consumers

- [x] Use material and proxy references in pass selection, static commands and
  worker inputs. Verify depth, shadow, base and fallback passes preserve the
  correct raster state and invalidate stale commands.

Local UE 5.8 references include `Engine/Public/MeshBatch.h`,
`Renderer/Private/BasePassRendering.cpp` and
`Renderer/Private/ShadowDepthRendering.cpp`. Mesh batches retain proxies.
Draw descriptions and static build inputs retain the selected resource and
proxy. Workers read installed render-thread state within the preparation
boundary. Shadow passes can substitute the default shader and its bindings
while using the requested cull mode. Uniform groups use the selected proxy.
Aggregate render data remains for uniform publication, diagnostics and
post-processing pending Stage 6.

Win64 Debug on 72d20915a plus Stage 4 passed the Editor all build, `@material`
(660 cases), RendererSceneContractTests (186), EditorRenderingTests (82),
StaticMeshRenderPreparationVulkanTests (33), EditorGridVulkanTests (7) and
Game MaterialCookGameDrawTests (8) using `Build/MaterialResourceStage4Replay`.
Checks include an instance sharing the default resource while base and shadow
passes use different proxies, two-sided shadow substitution, pass-specific
shader misses, depth policy and cache rejection on resource or proxy changes.
Affected selection included unrelated asset and editor suites, so execution
focused on drawing and material consumers. MaterialCollectionRenderQualificationTests
compiled only. Full workspace tests, timing qualification and Metal were outside
this run.

### Stage 5: Migrate PSO precaching

- [x] Retain resources through delayed collection, invalidate superseded work
  and remove copied property keys. Verify deduplication, cancellation, teardown
  and parity with actual draw state across shared maps.

Local UE 5.8 uses material identity in `Engine/Public/PSOPrecache.h`,
keeps the owner alive during collection in `Engine/Private/PSOPrecacheMaterial.cpp`
and passes the material to collectors in `Renderer/Public/MeshPassProcessor.h`.
Durin retains the configuration resource through pending work and keeps only
weak identity on completion. The resource revision distinguishes a pending
render-thread installation from a superseded request, including depth changes
that reuse the same map. Collection uses the draw pass selector and preserves
the requested shadow raster state when substituting default shaders.

Win64 Debug on 4c8f258b8 plus Stage 5 passed the Editor all build,
RendererSceneContractTests (188 cases), StaticMeshRenderPreparationVulkanTests
(33), EditorGridVulkanTests (7), `@material` (660) and Game MaterialCookGameDrawTests
(8) using `Build/MaterialResourceStage5Replay`. Coverage includes delayed
collection, last-observer cancellation, shared-map depth overrides, policy
changes before collection, draw initializer parity and shutdown. Shared headers
and fixtures selected the whole workspace. Execution focused on affected
rendering and material paths. Full workspace tests, Metal and timing
qualification were outside this run.

### Stage 6: Remove aggregate material render data

- [x] Move remaining representation validation to parameter and uniform cache
  updates. Remove FMaterialRenderData and redundant resolution caches across
  all workspace projects. Verify Editor reload, source-free cooked Game,
  retained drawing and asynchronous teardown on final inputs before releasing P1.

Local UE 5.8 references include `Engine/Public/Materials/MaterialRenderProxy.h`
and `Engine/Private/Materials/MaterialRenderProxy.cpp`. The configured proxy
owns one uniform cache. Parameter evaluation validates the packed data there.
Only a successful buffer update publishes the map. Record zero indicates no
evaluated data, so a parameter-only update on a proxy without a map leaves
static commands intact. Post-processing retains the selected map for deferred
texture binding. Engine, Sandbox and RoadWeaver have no remaining consumers
of the aggregate or its query API.

Win64 Debug on c6f6aa774 plus Stage 6 passed the Editor all build,
RendererSceneContractTests (188 cases), StaticMeshRenderPreparationVulkanTests
(33), EditorRenderingTests (82), EditorGridVulkanTests (7), StaticMeshTests
(197), `@material` (659) and MaterialCookGameDrawTests (8) with
`Build/MaterialResourceStage6Replay`. An earlier Vulkan run exited with
0xC0000005. All 33 cases passed separately and together on retry, and the
suite passed again on final inputs. The cause was not established.
The obsolete aggregate copy test was removed. Proxy tests verify independent
uniform caches when sharing a material resource.
MaterialQualificationTests and DirectionalShadowBaselineVulkanTests compiled
only. Shared fixtures selected the whole workspace. Execution focused on
material and rendering consumers. Full workspace tests, timing qualification
and Metal were outside this run.

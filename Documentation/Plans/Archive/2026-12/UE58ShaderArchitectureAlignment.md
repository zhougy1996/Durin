# UE 5.8 Shader Architecture Alignment Plan

Summary: Unify shader construction and material map ownership, remove fixed stages and consolidate material shader map identity before static command scheduling.

Last reviewed: 2026-12-17

Status: Archived
Completed: 2026-12-16

## Current Status

All stages passed. P0 of the [renderer roadmap](../../../Roadmaps/UE58RendererArchitecture.md)
is complete. A single publication supplies the selected stages. With
[material resources](MaterialResourceArchitectureAlignment.md)
and [PSO alignment](PSOPrecacheArchitectureAlignment.md) qualified,
[P1 Stage 3](SceneStaticMeshCommandPublication.md#stage-3-schedule-dirty-builds-and-publish-before-first-use)
can proceed. See [Stage 8](#stage-8-qualify-shader-ownership) for footprint limits.
Preserve the earlier publication evidence in [ShaderMap Resource Publication](ShaderMapResourcePublication.md).

## Goal

Construct fully bound shaders once. Select mesh permutations from one material
map by vertex factory (VF). Route fallback through complete material maps.
Retire the fixed material stage owner and its requests. Migrate callers and
tests when each contract changes. Do not retain old overloads, adapters,
dual lookup modes or Cook readers for superseded formats.

A missing VF partition, stage or permutation fails selection. Never fill
gaps from fixed requests or a second map. Resolve any fallback as a whole
material before selecting stages. Document missing prerequisites and their
owners here before adding complexity to the shared path.

## Reference and scope

Local UE 5.8.0 CL 53629095 under `E:/Programs/Epic Games/UE_5.8/Engine/Source/Runtime`.

| Source | Decision |
| --- | --- |
| `RenderCore/Public/Shader.h` 1219, 1616 and `Renderer/Private/ShaderBaseClasses.cpp` 103, 459 | Separate type categories from instance inheritance. Pass the parsed parameter map and specialized construction data to constructors. |
| `Engine/Private/Materials/MeshMaterialShader.cpp` 153 and `MaterialShader.cpp` 2961, 3258 | Check complete bindings before insertion. Enumerate permitted type, VF and permutation combinations. |
| `Engine/Public/MaterialShared.h` 1535 and `Engine/Private/Materials/MaterialShared.cpp` 3944 | Mesh content belongs to a material map. Select one domain and retain its owner. |
| `Engine/Private/Materials/MaterialRenderProxy.cpp` 865 and `Renderer/Private/ShadowDepthRendering.cpp` 624, 2307 | Resolve a complete fallback. Apply pass-specific material substitutions only when geometry and coverage allow. |
| `RenderCore/Private/ShaderMap.cpp` 341 | Keep code sharing and lazy device creation. Durin can reconstruct typed content from cooked reflection without adopting UE memory images. |

## Implementation Stages

### Stage 0: Inventory shader owners and establish baseline

- [x] Inventory registration, creation, material admission, lookup, fallback,
  cooked loads, invalidation and retirement across Engine, Sandbox and RoadWeaver.
- [x] Record reproducible contract, reload, cooked and drawing checks. Identify
  obsolete test assumptions and retain the underlying correctness checks.

At `11ea3b50d` a line-start declaration macro scan across Engine source/tests
and both projects found 20 ordinary, 64 global, 9 material and 5 mesh material
sites, including test declarations. These counts describe source sites only.
RenderCore creates instances and then binds them. Engine adds accepted
material entries after generic map creation. Renderer builds surface and
vertex layouts through callbacks. The RDG pruning fixture mutates bindings
after construction. Replace these paths together. Reject malformed input
before publication and test failure through the creation result.

Local and spline use generated stages with a program. Error and procedural
draws can have no program. An independent VF can combine a fixed vertex stage
with a generated fragment. `MeshPassProcessor.cpp` builds both request forms.
`MaterialShader.cpp` owns the fixed cache, pending jobs and dependent proxy
notifications. Global shutdown and preparation invalidation retire the cache.
The custom geometry fixture repeats admission. Migrate it to constructor-owned
parameters. Retain pending coalescing, cancellation, stale completion rejection,
PSO parity and ready-first-lookup checks when removing the fixed owner.

Win64 Debug DurinEditor on Windows MSVC x64 passed RenderShaderContractTests
(91), RenderShaderCookIntegrationTests (1) and MaterialShaderReloadTests (1).
Reuse the same revision's [scene and Vulkan receipt](../../UE58VisibilityAndInitViews.md#current-status)
for RendererSceneContractTests (186) and StaticMeshRenderPreparationVulkanTests
(33, GTX 1060, including independent geometry and PSO). Two earlier access
violations remain unexplained. No timing or Metal claim. Use the
[test workflow](../../../Agents/Testing.md) for all selections.

### Stage 1: Construct shaders from admitted parameter maps

Depends on Stage 0.

- [x] Replace the factory signature and registration macros. Admit one
  parameter map per instance. Supply resource index, type, permutation, VF,
  reflection and domain data at construction. Keep material types out of RenderCore.
- [x] Build typed bindings, RHI layout, material state, VF parameters and
  surface layouts before insertion. Cover generated and fixed, authored and
  cooked sources. Reject invalid ownership without publishing partial maps.
- [x] Delete post-construction setters, bind hooks and fixture mutations.
  Verify relocated slots, invalid input, typed factory construction, Cook,
  reload, RDG and mesh drawing. Build all because Shader.h and the factory
  ABI affect every module and separately compiled registration site.

#### Stage 1 evidence, 2026-12-16

Tested base `ff6156237` with Stage 1 changes on Windows MSVC x64,
Win64 Debug DurinEditor. The workspace `all` build and 758 cases passed.
The selection covers the changed shader ABI and entry points rather than
unrelated Engine consumers selected by module ownership.

| Target | Passed | Coverage |
| --- | ---: | --- |
| RenderShaderContractTests | 91 | Ordinary, global, material, reflection replay, invalid products and fixed publication |
| RenderContractTests | 310 | RDG pruning, rendering and resource contracts |
| RendererSceneContractTests | 186 | Typed spline construction, missing VF, wrong owner, relocation and retained old slots |
| RenderShaderCookIntegrationTests | 1 | Deterministic Game inventory and source-free shader selection |
| MaterialShaderReloadTests | 1 | Generation replacement |
| StaticMeshRenderPreparationVulkanTests | 33 | GTX 1060, custom geometry, spline, draw and PSO coverage |
| MaterialCompilerTests | 134 | Generated schema and material permutations |
| MaterialSceneTexturesVulkanTests | 1 | Dynamic material inputs |
| PostProcessVulkanTests | 1 | Non-mesh material pipeline |

The Cook fixture originally used a generic map to obtain bare material code.
It now compiles through the manager and exercises material requests through
typed selection. This fixture-only change left earlier contract inputs
unchanged. No old setter, deferred bind hook or legacy constructor remains
in the three projects. Metal execution and performance were outside this
stage. See [shader parameters](../../../Runtime/Rendering/Shaders/ShaderParameters.md#detached-semantic-schemas-and-allocation-candidates)
and [material binding](../../../Runtime/Rendering/Materials/MaterialShaderStages.md#logical-bindings-and-runtime-projection).

### Stage 2: Separate shader type categories

Depends on Stage 1. Follow the sibling descriptors in UE
`Engine/Public/MaterialShaderType.h` and `MeshMaterialShaderType.h`, the
instance hierarchy in `Renderer/Public/MeshMaterialShader.h` and both
base-pass frequencies in `Renderer/Private/BasePassRendering.h` 212, 532.

- [x] Give Global, Material and MeshMaterial distinct descriptors directly
  under FShaderType. Use the category for construction and lookup. Both
  material descriptors compose FMaterialShaderPolicy for registration,
  permutation filtering and compilation environment changes.
- [x] Remove FCompiledSurfaceMaterialShader and FCompiledMeshVertexShader.
  FMaterialShader owns the material layout. Renderer resolves pass metadata
  at construction. FMeshMaterialShader creates VF fields. Draws reuse both
  through typed selections, including independent factory implementations.
- [x] Register mesh pass fragments as MeshMaterial. Require a VF for mesh
  selection and reject it for post-process. A generated fragment without
  VF fields has one shared entry. A factory-qualified entry uses its exact
  key. No lookup retries an unqualified key after a factory miss.
- [x] Verify category separation, misplaced queries, owner and slot errors,
  Cook, PSO, post-process, mesh and pass coverage. Build all because the
  FShaderType ABI and declaration macros cross project and module boundaries.

On 2026-12-16 the Win64 Debug Editor all build passed from the Stage 1
baseline `ec8357b89` with these changes. The nine Stage 1 targets passed
758 tests. EditorGridVulkanTests passed 7 and WaterSurfaceRenderingVulkanTests
passed 4. The material admission test now takes its factory from a vertex
entry in the same map and checks that a fragment-only query without a factory
fails. All 17 malformed input cases remain. This run covered Editor Cook and
Vulkan. Standalone cooked Game and Metal execution were outside this stage.

### Stage 3: Partition material shader map content by vertex factory

- [x] Enumerate eligible factories for each mesh type and permutation in the
  layout. Build one content partition per VF under the material map. Select
  the partition once. Reject missing factories on fragment-only queries too.
- [x] Bind distinct shader instances to a shared resource index. Verify Local
  and Spline return the same Vulkan shader and a Local-only program rejects
  Spline. Compare logical entries, unique code, jobs and Cook sizes.

The local UE reference is `Engine/Private/Materials/MaterialShader.cpp`
3260–3286 for layout enumeration, `MaterialShared.cpp` 3969–3972 for domain
selection and `RenderCore/Private/ShaderMap.cpp` 662–666 and 968–979 for
resource lookup and finalization. Durin keeps its ordered code variants
for compilation and Cook. Each variant lists the factories that may use its
resource slot. Cooked loading reconstructs these references after validating
the inventory. The root holds only non-mesh stages. No factory miss retries
the root. Independent vertex providers declare their fragment passes.

The 2026-12-16 Win64 Debug Vulkan comparison uses `9e9776c94` as control.
The default material case in `MaterialCompilerTests` uses an empty stage
cache. The static switch and texture override case in `MaterialCookTests`
measures the library after incremental hits and stored program bulk sizes.

| Metric | Stage 2 | Stage 3 |
| --- | ---: | ---: |
| Default logical shader instances | 6 | 10 |
| Default compiled variants | 6 | 6 |
| Distinct default code hashes | 6 | 6 |
| Cold stage compilations | 6 | 6 |
| Cooked shader library bytes | 1,205,051 | 1,205,051 |
| Distinct stored program sizes in bytes, excluding empty records | 63,706 / 63,898 / 63,994 | 63,706 / 63,898 / 63,994 |

The four additional instances are the second factory's fragment bindings.
These counts measure layout membership. Heap usage and frame time require
separate measurements. All 22 bulk size observations matched in order.

The Editor all build and 825 tests across 16 targets passed. Coverage
includes the Stage 2 selections, MaterialCompileLifecycleTests (40),
MaterialCookTests (6), WaterZoneVulkanTests (1),
MaterialCollectionRenderQualificationTests (1) and a fresh Editor corpus
replayed by MaterialCookGameDrawTests (8) under Win64 Debug Game. The
directional shadow baseline target compiled. No timing capture or Metal run
was performed.

### Stage 4: Move element binding to vertex factories

- [x] Register VF parameters per frequency. Resolve their fields once during
  shader construction and apply the resulting runtime types to the effective
  RHI layout alongside common fields. Keep input streams in the batch.
- [x] Route vertex and fragment element binding through the selected mesh
  shader and VF. Remove per-query binding wrappers and factory resolution.
- [x] Register independent vertex types, permutations, entry sources and
  supported passes through the material compiler. Require exact partition
  membership and reject mixed generated and fixed selection.
- [x] Exercise Local, Spline, independent geometry, mixed sections, missing
  stages, repeated bindings, shadow and PSO parity in Vulkan.

UE 5.8 `RenderCore/Public/VertexFactory.h` 171–233 and 379–381 defines the
parameter traits, construction and element dispatch. See also
`Renderer/Private/ShaderBaseClasses.cpp` 459–462 and 479–500 and
`Engine/Private/LocalVertexFactory.cpp` 212 and 661. Durin specializes
traits using the concrete batch binding type and frequency. The registered
parameter class supplies typed offsets and per-element values. Local uses
GPU Scene pass data and requires no element parameters. Durin retains
streams in the immutable geometry snapshot. There is no separate runtime
parameter policy or per-query resolver.

The pipeline layout must account for dynamic buffers from both host
structures. The raw reflection retains its compiler types. The independent
test factory contributes its own material entry and two permutations to
the selected VF partition. PSO capability fixtures also declare their
vertex stages. Their contributions change the test executable's inventory,
so stage-count checks use the requested partition.

The Win64 Debug Editor all build and 825 tests across 16 targets passed.
The 817 Editor checks included repeated element binding with distinct
buffer offsets, rejection of a mismatched VF, dynamic layout validation
and Vulkan draw coverage. All eight Game draw checks ran against fresh
Stage 4 Cook output.

### Stage 5: Publish complete fallback material maps

- [x] Require complete default maps for supported target and VF combinations.
  Route diagnostic and procedural draws through material owners. Exercise
  missing assets, compilation failure, recovery and proxy invalidation.
- [x] Align depth and shadow substitution with cache policy. Preserve masked
  coverage, displacement, spline deformation, culling and pass-specific state.
  Verify images and compatible shadow reuse before retiring fixed requests.

UE 5.8 `Engine/Private/Materials/MaterialRenderProxy.cpp` 865 checks
completeness before following a fallback proxy. `MaterialShared.cpp` 3150
and 3227 treat missing or failed default shader maps as fatal.
`Renderer/Private/ShadowDepthRendering.cpp` 625, 2307 and 2373 share the
coverage and position rule between rendering and PSO collection.

Durin roots the authored default on `DMaterial` and publishes its proxies
together after checking the required permutations at each supported feature
level up to the device limit at the active quality. Cook supplies the same
configuration records.
The scene retains its level's proxy for cached command invalidation.
The diagnostic error record has no draw path. Procedural geometry must
supply a complete material or use the same default as mesh components.

The shadow pass preserves source raster state and factory deformation.
Only opaque, non-displacing, non-sky and non-water surfaces can use default
shadow shaders. Unsupported masked or displaced casters cannot substitute
solid coverage. Durin has no general standalone depth prepass. Water depth
keeps its dedicated material and the occlusion path keeps its stable-depth
test. A changed default invalidates all static commands in dependent scenes
because any slot can consume it. This avoids a second reverse index.

Win64 Debug validation covered the Editor all build and 818 distinct
cases across 15 targets. The 795 ordinary Editor cases exercised material
compilation, lifecycle, runtime, reload, scene contracts, static meshes,
PSOs, material previews, viewports, sky and thumbnails. Vulkan coverage
included geometry deformation, masked draws, default shadow ownership and
two-sided culling. Eight Game draws used a fresh Cook corpus including the
default package. Material collection rendering and a bounded empty-level
Editor launch each passed.

The 13 material qualification cases are correctness evidence only. The
first run passed ten. Four focused cases passed after correcting the three
failed workload assumptions and rechecking the proxy baseline. Background
translation uses the normal completion pump. Fresh consumers check resident
hits and current owners check unchanged request identity. No performance
threshold was evaluated. Full workspace test execution and Metal remain
outside this Windows run.

### Stage 6: Remove FFixedMaterialShader

- [x] After Stage 5 delete FFixedMaterialShader, FixedStages, FixedMutex,
  GetFixedShader, ReleaseFixedShaders, fixed stage queries, request names,
  split selection owners and the generated-versus-fixed VF switch. Remove
  corresponding reload and shutdown hooks. Keep unrelated global shaders.
- [x] Retire old material Cook requests and fixtures. Invalidate incompatible
  inventories and rebuild packages. Verify source-free loading, late completion,
  single material publication, teardown and first-use lookup without retries.

UE 5.8 uses one map and frequency-indexed pointers in
`Engine/Public/MaterialShaderType.h` 216. See also
`Engine/Private/Materials/MaterialShader.cpp` 3695 and 3849 for map
retirement and serialization. Durin keeps one shared content reference
per selection so recorded draws can outlive publication. Typed references
retain the content and shader directly. A miss returns a diagnostic and
clears the output. It cannot queue compilation, retain proxies or retry.
PSO collection and hit proxies no longer track per-stage work.

Library schema 10 invalidates earlier inventories. Material code remains in
the shared code table. Typed runtime requests reject both material categories.
The standalone geometry source no longer exports error fragments. Independent
factories register their shader types before layout enumeration. The limited
PSO fixtures previously relied on Cook registration to instantiate those types.

Stage 6 retained `FMeshMaterialShaderMapIdentity` for serialized entry and
draw consistency checks. UE uses `FMaterialShaderMapId` and a factory partition
(`Engine/Public/MaterialShared.h` 1303, 1535, 1789). Stage 7 removed the redundant
key after moving its checks to the owning resources. Typed references no longer carry that key.

Win64 Debug validation passed the Editor all build and 1,019 cases
across 14 Editor targets. Coverage included shader contracts, compilation,
Cook, reload, late completion, shutdown, first-use lookup, Vulkan PSO
collection, retained recording, post processing and viewport picking.
The fresh Stage 6 corpus passed all eight MaterialCookGameDrawTests
in Game without ShaderBuild, including missing and corrupt code. The
Enabled library measured 980,027 bytes. See Stage 8 for the controlled
comparison. This selection excludes the full workspace suite and Metal.

### Stage 7: Consolidate material ShaderMap identity

After Stage 6, remove `FMeshMaterialShaderMapIdentity` across compilation,
Cook, lookup and drawing. Migrate each caller with its contract. Do not add a
replacement identity wrapper, parallel lookup path or legacy format reader.

Local UE 5.8 references under `Engine/Source/Runtime`

| Source | Decision |
| --- | --- |
| `Engine/Private/Materials/MaterialRenderProxy.cpp` 637, 724 and `Renderer/Private/ShaderBaseClasses.cpp` 159, 338 | Track the map used to evaluate uniforms. Check the feature level and buffer at binding. UE skips the extra debug layout comparison for cooked maps. |
| `Engine/Private/Materials/MaterialShader.cpp` 1158, 3344, 3849 and `RenderCore/Private/ShaderMap.cpp` 283 | Serialize identity at map scope. Verify required permutations, content and code resources at their owning boundaries. |
| `Engine/Private/Materials/MaterialShared.cpp` 3944 and `Engine/Public/MaterialShaderType.h` 216 | Select a partition on the chosen map and retain the map with the shader pointers. |
| `Engine/Public/MaterialShared.h` 2415, 2486, 2490, 2520 and `Renderer/Private/BasePassRendering.cpp` 2166 | Read pass properties from the selected material. Durin captures them for worker and PSO use. |
| `Renderer/Public/MeshPassProcessor.h` 1323 | Compare pipeline, bindings and geometry when deciding draw compatibility. |

- [x] 7.1 Associate the uniform expression cache with the evaluated map.
  Invalidate it on replacement and teardown. Check map ownership, feature
  level, parameter freshness and buffer validity before binding. Test two
  maps with identical layouts and changed values on the same map. Preserve
  resources already retained by recorded draws.
- [x] 7.2 Keep `FMaterialShaderMapId` on the map, the render layout in
  `FUniformExpressionSet` and canonical shader properties in compilation
  output. Remove the five repeated fields from entry construction, ordering,
  hashing and serialization. Derive binding digests from the actual variant,
  schema, code and reflected bindings. Validate layout, expected entries,
  target and resource integrity before publication. Bump affected format and
  cache versions with this change. Reject stale, mismatched and corrupt data.
- [x] 7.3 Remove `FMaterialShaderQuery` and the selection's `GetIdentity()`.
  Query the selected map by type, permutation and optional factory. Keep
  ownership through recording and clear results on a miss. Test wrong
  partitions, missing permutations and same-ID map replacement. Eliminate
  duplicate selection metadata where the shaders already supply it.
- [x] 7.4 Remove the composite key from pass planning, PSO collection and
  sorting. Replace `FMaterialPlanningPassIdentity` with the existing effective
  static properties and remove the duplicate material in the pipeline key. Read blend mode and shading model from material state. Keep mask
  threshold normalization at compilation. Preserve effective raster, sky
  and depth policies, including instance depth overrides sharing a parent
  map. Verify PSO parity, masked shadows, hit proxies and draw grouping.
- [x] 7.5 Delete `FMeshMaterialShaderMapIdentity` and unused key wrappers.
  Audit all workspace projects. Rebuild cooked packages and replay Game
  without shader sources. Verify stale cache rejection, fallback, reload,
  retained draws and the absence of per-stage material identity copies.

The runtime selection retains one content owner and the selected shader
pointers. Constructed shaders expose their permutation. The selection keeps
one aggregate material-view flag for hit proxy invalidation. The uniform
cache records the map that actually supplied the layout and the parameter
record used for the last successful upload. Replacing a map with another
of the same ID and layout still invalidates that cache.

The proxy and PSO request capture `FMaterialStaticProperties` directly.
Draw commands check content ownership. Precache work retains the map ID
after releasing its map reference so unrelated programs cannot coalesce.
Shadow substitution uses the selected program's blend and shading model
with the original raster and depth overrides. The pipeline sort array
shrinks from 35 to 21 words. The pipeline key no longer copies material
properties.

Material program format 33, binding schema 4 and cooked map schema 4
retire the previous records. Typed stage keys and binding digests omit
the repeated map ID, uniform layout ID, blend mode, shading model and
mask threshold. The complete payload checksum and the independent code
and reflection checks remain in force.

Win64 Debug validation passed the Editor all build and 688 tests in
13 targets. These cover shader contracts and Cook, scene and mesh PSO
selection, material compilation, runtime publication, editor interaction,
reload, shutdown, post processing and Vulkan drawing. A fresh Cook replay
passed all eight Game cases without ShaderBuild, including missing and
corrupt stages. An audit of Engine, Sandbox and RoadWeaver source and tests
found no remaining composite key, pass identity, enum wrappers or query
wrapper. The full workspace test suite and Metal were outside this run.

In the Enabled replay sample, Base.dasset changed from 66,543 to 65,283
bytes and Instance.dasset from 66,414 to 65,154 bytes against Stage 6.
The shader library stayed at 980,027 bytes. Stage 8 compares the incremental
result against Stage 3.

### Stage 8: Qualify shader ownership

- [x] After Stage 7 and P0c audit all workspace projects for surviving fixed material
  paths and post-construction mutation. Compare final permutation inventory,
  memory, compilation and Cook footprint to the Stage 3 control. Explain growth.
- [x] Repeat applicable Stage 0 selections on final inputs. Include cooked Game,
  Editor reload, fallback, PSO, device reset and retained draw coverage.
  Update runtime contracts and [P1](SceneStaticMeshCommandPublication.md).
  Close the shader gate only when no pass or build product depends on the fixed owner
  or the retired composite identity.

#### Final ownership and footprint

Win64 Debug Vulkan, 2026-12-16, runtime revision `089b4ea15`. Local UE
5.8.2 CL 56702186 under `D:/Programs/UE_5.8/Engine/Source/Runtime` selects
one thread-appropriate map and VF domain in
`Engine/Private/Materials/MaterialShared.cpp` 3956-3985. Its
`MaterialShader.cpp` 3562-3578 and 3799-3802 include mesh content in
the inventory. `RenderCore/Private/ShaderMap.cpp` 662-666 accesses the
device shader by resource index. Durin checks the same boundaries at
[admission and selection](../../../Runtime/Rendering/Materials/MaterialShaderStages.md#atomic-admission).

Repeating the Stage 0 line-start macro scan in Engine source and tests,
Sandbox and RoadWeaver found 16 ordinary, 64 global, 2 material and 13
mesh material sites. Mesh fragments now participate in VF lookup. These
counts include fixtures. The source audit found no fixed owner, split
query, composite map key or late binding setter. `InitializeContent`
supplies the owner, resource index and parameters at construction.
`FinalizeContent` builds all keys before publication. The runtime Cook
inventory rejects both material categories.

| Same fixture and observation point | Stage 3 record | Stage 8 |
| --- | ---: | ---: |
| Default Editor logical instances | 10 | 10 |
| Compiled variants / distinct hashes | 6 / 6 | 6 / 6 |
| Cold stage compilations | 6 | 6 |
| Library after incremental hits, bytes | 1,205,051 | 1,121,179 |
| Nonempty program bulk sizes, bytes | 63,706 / 63,898 / 63,994 | 62,446 / 62,638 / 62,734 |

`MaterialCompilerTests` logs `[StageProducts]` from an empty stage cache.
Each published partition holds one vertex and four fragments. The root
is empty. Both partitions point to the same four fragment slots. The
Game selection has five variants and Local forward has two. Warm replay
compiled zero stages and a pixel edit compiled two.

The six products hold 165,132 bytes with the same retained capacity.
The map cache charge of 196,680 bytes includes that capacity. Across
the original and edited maps, the summed capacity of 330,344 bytes
includes 25,740 bytes of shared vertex storage twice. Removing that
overlap gives an upper bound of 304,604 bytes for the pair's code.
Stage 3 recorded membership only. The unchanged slot and instance counts
bound the structural comparison. Historical heap growth is unknown.
These measurements exclude device memory and process peak usage.

`MaterialCookTests` logs `[MaterialCook]` in the static switch and texture
override case. The SingleSided library shrank by 83,872 bytes (6.96%).
It contains 592,516 bytes of material code across 11 hashes. Stage 6
removed fixed requests from the inventory. The historical aggregate
cannot isolate their exact contribution. Across the original 22 probes,
each distinct nonempty size fell by 1,260 bytes, consistent with Stage 7
removing repeated entry identity. The later default surface adds a
separate 54,202-byte observation. The Enabled library remains 980,027
bytes as in Stages 6 and 7.

All 453 Editor cases passed in MaterialCompilerTests (134),
MaterialCookTests (6), RenderShaderContractTests (89),
RenderShaderCookIntegrationTests (1), MaterialShaderReloadTests (1),
RendererSceneContractTests (186) and StaticMeshRenderPreparationVulkanTests
(36). These include whole-map fallback, PSO selection, reload, device
reset and retained draws. Set `DURIN_MATERIAL_GAME_CORPUS_DIR` to the
same fresh directory for MaterialCookTests and Win64 Debug DurinGame
MaterialCookGameDrawTests in qualification mode. All eight source-free
Game cases passed, including missing and corrupt stages. This run covers
the selected targets only. It makes no Metal or timing claim.

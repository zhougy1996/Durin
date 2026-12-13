# Material System

Summary: Define the ownership, compilation, publication, and rendering contracts for materials.

Modules: Engine, Renderer, RenderCore

Last reviewed: 2026-12-13

Engine owns authored material assets, resolves instances and prepares render
resources. RenderCore defines shader and binding contracts. Renderer consumes
accepted shader stages and render-safe parameter snapshots. Authored materials
compile through the editor. Packages requiring a compiled material currently
fail Cook preparation.

| Task | Contract |
| --- | --- |
| Edit graphs, function signatures, connections, defaults, or clipboard contents | [Graph operations](../../../Editor/Architecture/Materials/MaterialGraphOperations.md) |
| Work with the editor canvas, previews, or Compile / Apply / Save | [Canvas](../../../Editor/Architecture/Materials/MaterialGraphCanvas.md) and [editor lifecycle](../../../Editor/Architecture/Materials/MaterialEditorLifecycle.md) |
| Add an expression or change traversal, function expansion, or MIR input capture | [Expression building](MaterialExpressionBuilding.md) |
| Change shader entries, vertex factories, or parameter bindings | [Shader stage selection and sharing](MaterialShaderStages.md) |
| Read scene inputs, evaluate WPO, or vary material data per object | [Scene inputs](MaterialSceneInputs.md), [vertex evaluation](MaterialVertexEvaluation.md), and [primitive and instance data](MaterialCustomData.md) |
| Discover loaded material dependents or handle reentrant notifications | [Scoped material queries](MaterialQueries.md) |
| Inspect authored-file compatibility | [Material package versions](../../ObjectSystem/Versioning.md#material-package-versions) |

## Authored assets and parameters

`DMaterialInterface` is the asset and component-facing interface. A base
`DMaterial` owns its domain, static properties, and typed root inputs and
expressions through its authored fields and editor-only data. Expressions
retain the material as their Outer. Per-property and packed Material Attributes
connections are stored independently. The selected mode supplies the roots for
compilation, while inactive connections and defaults remain available for editing.

Concrete parameter expressions own their defaults and declaration metadata.
`DMaterial::GetParameterDefinitions()` projects those expressions into a read-only
schema. Nodes can share a parameter GUID when their definitions agree. Distinct
parameters have case-insensitively unique names. The GUID supports editor rename
tracking, and `FMaterialParameterInfo` identifies overrides by name, association,
and index. Borrowed declaration views expire when their owner changes.

Graph replacement validates the complete candidate before installing it.
Parameter defaults and display metadata stay outside shader identity. Editing a
shared default updates all declarations for that parameter. The accepted
layout contains only declarations reachable in the selected configuration.
Editor controls use the [reachable parameter view](../../../Editor/Architecture/Materials/MaterialEditorLifecycle.md#reachable-parameter-views).
Unused or incompatible overrides remain available for inspection and removal.

### Material instances

`DMaterialInstanceConstant` is the persistent concrete instance. It stores an
authored parent, typed local overrides, static switches, and independent
property override flags. Values resolve through the bounded parent chain to
the base declaration. A compatible named override can survive a change of
parent, and an editor rename can preserve an override through its declaration
GUID. Unmatched or retyped overrides are excluded from the active render values.

`DMaterialInstanceDynamic::Create` creates a transient instance with a fixed
non-dynamic parent. Retain it through a reflected reference or an explicit GC
root. Its Outer supplies naming context. It inherits the parent's selected
accepted shader map and binds compatible local parameter values. It has no
authored editor data or independent compilation. Its parent may be unprepared
at creation. A Set requires a compatible active declaration, while Clear can
remove a stored override that has since become orphaned.

`ApplyDynamicParameterUpdates` validates every Set/Clear record before
publishing. Duplicate selectors or invalid values reject the batch. A changed
batch publishes and notifies once, and a no-op leaves the render revision
unchanged. Dynamic edits leave packages clean and reuse the shader map. A
counted external texture reference is a transient dynamic value.

### Mesh component materials

`DMeshComponent::GetMaterial` resolves a slot's component override, then its
mesh default. An empty slot returns null. The [render binding](../Scene/StaticMeshRendering.md#material-binding-contract)
supplies the Engine fallback. Replacing the mesh preserves overrides at
dormant indices. `SetMaterial` accepts an unchanged valid slot and clears an
override on null. `ResetMaterial` returns true only when it clears a current
slot's override. `ClearMaterialOverrides` also clears dormant entries.

On the game thread, `CreateDynamicMaterialInstance` uses the explicit source
if supplied, otherwise the resolved slot material. It reuses an existing
dynamic instance (MID) or creates one with the component as Outer. Invalid
slots, absent sources and creation failures return null without replacing
the binding. Separate creations from a shared constant parent give independent
overrides. Explicitly sharing a MID makes its edits visible to all users.

`SetScalarParameterValueOnMaterials` updates matching scalar parameters.
`SetVectorParameterValueOnMaterials` writes RGB with alpha 1, while
`SetColorParameterValueOnMaterials` preserves linear RGBA. Each slot is
updated independently. Empty slots and missing or mismatched declarations
are skipped. A new MID is bound only after the parameter write succeeds.
For numeric variation while sharing a material, use
[primitive or instance data](MaterialCustomData.md) when the graph reads those channels.

### World-scoped parameter collections

`DMaterialParameterCollection` owns numeric declarations, stable member GUIDs, and
defaults. Each world has its own `DMaterialParameterCollectionSubsystem`.
World updates resolve names to member IDs and publish one validated immutable
payload for the batch. Members without overrides use the asset defaults, and
renaming a member preserves the override associated with its GUID.

Collection layout changes invalidate dependent material configurations. Default
and per-world value changes update the collection buffers without rebuilding
shader maps, PSOs, or material proxies. Requests capture a detached collection
layout. At installation the requesting resource resolves the live asset and
checks layout compatibility. Renderer binds the accepted layout with the scene
snapshot, using compatible defaults when world values are absent.

### Configuration and invalidation

| Change | Effect |
| --- | --- |
| Selected expression behavior, function dependency, effective static switch, domain, blend, shading model, two-sidedness, or masked threshold | Invalidate affected resources and prepare a new shader map through the compile lifecycle |
| Parameter default, compatible instance override, sampler, or texture value | Refresh values against the accepted layout and publish through the stable proxy |
| Depth-write policy | Update effective pipeline properties while retaining a compatible shader map |
| Collection schema or collection values | Recompile for a changed schema, or refresh world bindings for value-only changes |
| Node positions, labels, or canvas state | Update editor presentation outside the compiler input |

`SetMaterialConfiguration` validates and publishes the domain, model, and blend
combination together. Shader-affecting changes advance the authored generation
and invalidate dependent resources. Root values and parameter identities
survive changes in activation. Static, quality, and feature-level switches
select branches before normalization, so only selected reachable expressions
contribute requirements.

Engine follows canonical parent and function dependencies for invalidation.
Loaded dependent discovery and notification reentrancy follow the
[material query contract](MaterialQueries.md). Editor searches that include
unloaded assets use the asset catalog. Changing a component's assigned material
updates scene bindings. It does not invalidate the material itself.

### Reusable functions

`DMaterialFunctionInterface` supplies the typed signature and dependency
contract. The concrete function owns its authored body. Calls bind by port
GUID, so renaming and reordering preserve compatible links. Removed or
incompatible ports produce diagnostics. Functions receive material values from
their callers. They do not own root material parameter declarations.

See [standard function authoring](../../../Editor/Architecture/Materials/MaterialGraphOperations.md#standard-function-authoring)
for the Engine library and authoring recipes, and
[expression building](MaterialExpressionBuilding.md#traversal-and-invocation-state)
for expansion and invocation.

## Compile Lifecycle

Compiler preparation is per `FMaterialResource`, keyed by Backend, FeatureLevel,
and Quality. A preview selection chooses an existing configuration or requests
that configuration. It leaves other resource keys and their proxies intact.
Unqualified rendering queries use the active RHI and scalability quality. A
material preview scene supplies its feature level and quality for mesh bindings,
post process proxies, and component PSO preparation. Compiling a configuration
does not select it for another scene.
An explicit preview returns its local configuration resource. The caller queries,
finishes, or cancels compilation on that resource. Asset compile queries report
local requests and authored edit state. Code that needs draw readiness queries
the resource returned by the render lookup, including inherited resources.

1. The game thread captures effective properties, typed expressions, dependency
   fingerprints, and source locations. Worker input is detached from mutable
   authoring objects.
2. Authored requests can look up a resident `FMaterialShaderMap` by shader-map
   ID before translation. The authored ID accounts for base material state,
   effective static overrides, referenced function and collection schema state,
   and shader configuration and dependencies. Detached compiler requests can
   join or reuse a map after deriving their program identity from normalized
   input.
3. On a miss, material translation runs in memory. It normalizes the selected
   roots, derives requirements and the uniform expression layout, and generates
   evaluation source. ShaderBuild compiles or reuses the required stage products.
   The [shader cache contract](../Shaders/ShaderCache.md) owns persisted compiled
   stage data and repair after cache corruption.
4. `FShaderCompilingManager` assembles the complete map and makes it available
   to compatible consumers. A resident hit and a new result use the same
   resource validation and publication rules. The game thread checks the
   current request association and binds the owner's collections and parameters
   before installing the result. The proxy publication is ordered on the render
   command stream.

The manager owns compilation, shared in-flight work, and completion delivery.
The material lifecycle owns scheduling and installation. Subscribers keep their
own request associations, cancellation, and diagnostic locations. Detaching
one requester can leave a shared producer running for others. Selected asset
finish resolves current work for that asset. Global finish and shutdown also
drain detached work before task-system teardown. See
[asset compilation](../../Assets/Build/AssetCompilation.md) for aggregate
finish, cancellation, and shutdown.

An installed map can serve the same configuration during a compatible
replacement. Structural edits that invalidate the installed contract clear
incompatible resources and detach obsolete requests. An obsolete or canceled
result cannot replace installed data. A current failure retires only its
affected layer. A different configuration cannot inherit readiness from the
previous selection. Shader reload refreshes demanded resources, while cold
resources prepare again on demand.

`CacheResourceShadersForRendering` supports `None`, `Background`, and
`Synchronous`. A resident hit can install on the game thread even in background
mode. Synchronous preparation finishes the selected resource before returning.
The [editor lifecycle](../../../Editor/Architecture/Materials/MaterialEditorLifecycle.md#compile-apply-and-save)
owns working-copy scheduling and Compile / Apply / Save.
[Load preparation](../Pipeline/LoadPreparation.md) owns scene and PSO readiness.

### Results and diagnostics

Check the result's outcome before using its payload. Empty output may be
valid, while an incomplete result may carry diagnostic context. A failed
candidate cannot publish a partial map. Cancellation, compiler failure, and
installation failure remain distinguishable in the request lifecycle.

Diagnostics retain typed node, input, and function origins where available.
Editor navigation uses the request generation to reject obsolete locations.
See [expression validation and publication](MaterialExpressionBuilding.md#validation-and-publication)
for location contracts. `GetMaterialCompileDebugInfo` exposes request state,
and `GetMaterialProgramStatistics` and `GetLoadedMaterialFamilyStatistics`
observe accepted programs and loaded owners without submitting compilation.

### Cook and compatibility

Authored serialization stores typed expressions, links, and overrides under the
[material package version domains](../../ObjectSystem/Versioning.md#material-package-versions).
The version table and its linked declarations are the source of truth for
accepted authored versions.
[`MaterialProgramFormatVersion`](../../../../Engine/Source/Runtime/Engine/Public/Materials/MaterialProgramCompiler.h)
versions canonical MIR, program identities, and shader pass contracts together.
Bump it when a change in any of those contracts invalidates compiled material reuse.
[`CurrentMaterialRenderLayoutVersion`](../../../../Engine/Source/Runtime/RenderCore/Public/Shader/MaterialShaderIdentity.h)
versions the render layout independently.
The packed render representation is transient.

Cook builds a Game shader map for each supported feature level and quality of a
base material or constant instance with enabled local static switches or base
property overrides that change the effective shader properties relative to its
immediate parent. The effective two-sided value controls culling and back-face
shading and contributes to shader map identity. A leaf that restores the root
value owns a resource and can reuse the root map when all shader inputs match.
An override of depth-write policy alone shares the parent map. An instance that inherits
its map stores no shader bytecode. Its render proxy resolves parameter values
and textures along the instance chain. Each map stores its identity, required
variants, stage code hashes and binding layouts in the owning package. The shared
shader library stores each distinct material stage bytecode once across all packages
and configurations. Game resolves these hashes before validating the map.
Game selects the active configuration, validates the stored contracts and installs
the map on the material resource. Runtime lookup uses shader type, permutation ID
and vertex factory. Cook excludes editor passes such as HitProxy.
See [declared shader usages](MaterialShaderStages.md#declared-usages) for the
entry policy and [asset cooking](../../Assets/Build/Cooking.md) for package
publication.

To cook the instance chain and replay it in a separate Win64 Game process, run
both commands in the same PowerShell session. Editor cooks the same output as
base properties and static switch overrides change. Edits confined to disabled
switch records preserve the compiled inputs and schedule no shader work. Game
loads only the texture-override leaf in each snapshot. It checks shader identity
and resource sharing, then verifies texture sampling and back-face culling by
pixel readback.

```powershell
$env:DURIN_MATERIAL_GAME_CORPUS_DIR = Join-Path $PWD 'Build/MaterialCookGameReplay'
.\DevTool.bat test MaterialCookTests
.\DevTool.bat test --preset Win64-Debug-DurinGame MaterialCookGameDrawTests --mode qualification
```

## Renderer Boundary

The scene's feature level selects the material configuration for primitive
proxies, views, and PSO requests. The device bounds the supported feature level.
Pass selection remains a separate renderer decision. The explicit resource,
shader-map, and proxy getters select prepared state. Preparation is a separate
request.

Material construction selects a default configuration without allocating a
compilation resource. In cooked Game, an inheriting instance keeps its local
resource list empty through loading, proxy publication, and drawing.

- `FMaterialShaderMap` owns accepted stages, compilation output, and the shared
  `FUniformExpressionSet`. It carries exact stage requirements and bindings.
  Identical stage code can share storage across maps.
- `FMaterialResource` owns the installed map and the current request association
  for the asset's configuration. It retains effective properties and resolved
  collection bindings. Asset properties can describe a newer authored revision.
- Each material interface owns its render proxies. A configuration-specific proxy
  can be acquired before shader preparation and receives the resolved owner's
  map when published. Looking up a proxy allocates no compilation resource.
- `FMaterialRenderProxy` evaluates the drawing instance's parameters against the accepted
  layout on the game thread and publishes render-safe values. The snapshot
  retains counted texture references, sampler state, and fallback policy.
- Renderer selects a pass and vertex factory, admits the required shader
  set, prepares the pipeline, and binds the selected snapshot. Reflection
  determines physical binding locations. Shader/vertex factory metadata
  determines the logical parameter policy. Renderer consumes compiled contracts
  without traversing authored graphs.

Register edited objects with `FMaterialUpdateContext::AddMaterial`,
`AddMaterialInstance` or `AddMaterialInterface` on the game thread.
`GetUpdatedMaterials` exposes the explicit roots. Finish the scope before GC.
Each context is independent. A single loaded-object query expands the roots
to affected instances. Parents publish before children. Proxies receive
render-safe snapshots in one command. Each affected scene retires cached
commands in one traversal before obsolete buffers are released. Standalone
proxy setters retain their normal ordering even inside a context.

The default scope detaches registered primitive render states, synchronizes
with rendering and restores those states on exit. `ReregisterComponents`
uses the component registration lifecycle instead. Use `0` for targeted
draw-list updates without a flush. Compilation completion and shader reload
select `SkipRecacheStaticPermutations` because those paths already manage
shader requests. `SkipUpdateStaticDrawLists` requires detached proxies.
The optional platform filter uses Durin's active `ERHIBackend`.

Value-only edits with stable pass eligibility use the parameter path.
An exclusively owned uniform buffer can update in place for the same layout.
When another command or range retains a previous publication, changed bytes
or resources can require a replacement. Validate the resulting binding
before reusing a cached draw. Direct RHI teardown remains synchronous on
the render thread.

The accepted shader map and effective pipeline properties suffice for PSO
collection. Draws retain their map, immutable render representation, and
uniform-expression cache through submission. Layout or binding validation
rejects an incompatible packet before it can be drawn. Native uniform resources
are evaluated lazily and reused while the selected publication permits it.
Eviction of a cached map or pipeline releases the cache's ownership while
prepared draws retain their own references. See
[stage and binding admission](MaterialShaderStages.md#atomic-admission) and
[frame preparation](../Pipeline/RendererFramePreparation.md#ownership-boundary).

[Mesh material slots](../Scene/StaticMeshRendering.md#material-binding-contract)
resolve the positional component override, mesh default, and Engine default.
Unassigned slots remain empty in authored data. Mesh assignment and scene
publication preserve the current slot binding without modifying shared material
assets.

### Default and Error Surfaces

`FDefaultMaterialService` retains the authored
`/Engine/Materials/DefaultMaterial` and its proxy after content mounts and before
scene creation. Scene and preview consumers release it before Engine shutdown.

`QueryMaterial_RenderThread` exposes the requested publication, including
pending work. `GetMaterialNoFallback` requires a usable requested map.
`GetMaterialWithFallback` can select the ready default surface while the
requested map is pending. Pass-specific admission checks exact stage and
factory support, using the fallback's own map and parameter bindings if
selected. An excluded pass ends the attempt.

An invalid or failed material and an unavailable default can select the
resource-free `GetErrorMaterialRenderData()` terminal. Its fixed shaders draw
opaque magenta without material texture or environment bindings. Missing
textures on a valid material use its declared white, black, or flat-normal
fallback. They do not replace the surface with the error terminal.

## Surface evaluation

The registry defines surface attributes and defaults. The generator evaluates
the selected per-property or packed roots through the common surface evaluator.
Unlit output uses Emissive. Base Color is bounded reflectance, and Emissive
carries HDR light. Opaque/masked passes apply emission once. Pixels of opaque
shadow fragments use no material resources, while a generated vertex shader may
still need resources for WPO.

ClearCoat supports opaque and masked surfaces. Its active weight and roughness
add a dielectric coat to the base lighting. DefaultLit Specular sets dielectric
F0 through `0.08 * saturate(Specular)`, with the default of `0.5` yielding
`0.04`. Fully metallic surfaces derive F0 from Base Color. The
[GBuffer contract](../Pipeline/GBuffer.md#record-encoding) owns the per-view
outputs and transport for these attributes.

Normal texture RGB decodes RG into a tangent-space normal. RGBA and scalar
channels retain encoded data. Function recipes and graph sampling commands are
covered by [standard function authoring](../../../Editor/Architecture/Materials/MaterialGraphOperations.md#standard-function-authoring)
and [compact input and texture authoring](../../../Editor/Architecture/Materials/MaterialGraphOperations.md#compact-input-and-texture-authoring).

### Single Layer Water

Opaque and masked Surface materials can select Single Layer Water. Its terminal
owns scattering, absorption, PhaseG, and color scale behind water as a separate
group of MIR roots. The water color entry consumes the group, while depth and
ordinary surface entries select their own requirements. Opacity controls the
surface/volume contribution, and Opacity Mask controls coverage.

Author RGB scattering and absorption coefficients in inverse meters (1/m)
and Refraction Depth Bias in meters. Each light path uses
`exp(-(scattering + absorption) * distanceMeters)` for transmission.
To preserve the appearance of centimeter-based materials, multiply both
coefficients by 100 and divide the depth bias by 100. Loading a material
leaves its stored values unchanged.

[Single Layer Water rendering](../Pipeline/GBuffer.md#single-layer-water)
owns depth, refraction inputs, shading, and sky reflection. The
[Water surface contract](../../World/WaterSurfaces.md) describes the plugin's
mesh and authored material integration.

### Environment Lighting

Forward and deferred surface paths consume a compatible irradiance, prefilter,
and BRDF LUT set. Missing eligible inputs use the black environment fallback.
Environment changes are scene-owned bindings and do not change authored shader
identity. [Sky Lighting](../Features/SkyLighting.md) owns capture, filtering,
and generation lifetime.

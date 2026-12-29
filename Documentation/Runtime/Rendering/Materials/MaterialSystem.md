# Material System

Summary: Define the ownership, compilation, publication, and rendering contracts for materials.

Modules: Engine, Renderer, RenderCore

Last reviewed: 2026-12-28

Engine owns authored material assets, resolves instances and prepares render
resources. RenderCore defines shader and binding contracts. Renderer consumes
accepted shader stages and render-safe parameter snapshots. Editor builds
compile authored materials and cook Game shader maps. Game loads the
[cooked products](#cook-and-compatibility).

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
uniform expression set contains only declarations reachable in the selected configuration.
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
at creation.

Cooked instances and dynamic instances use the same input lookup. A Set
requires the full parameter selector and a compatible type, including
texture dimension, in at least one prepared map for the current backend.
Unscoped edits, copy, interpolation and orphan detection include pinned
qualities and feature levels. Scoped reads and publication use only the
selected map's inputs. Lookup neither prepares nor readmits maps. Clear
can remove a local override even when no map is ready. Editor cooked
replay uses the admitted pass policy, including for default materials.

`ApplyDynamicParameterUpdates` validates every Set/Clear record before
publishing. Duplicate selectors or invalid values reject the batch. A changed
batch publishes and notifies once, and a no-op sends no notification.
Dynamic edits leave packages clean and reuse the shader map. A
counted external texture reference is a transient dynamic value.

On the game thread, `ClearParameterValues` removes local overrides.
`CopyInterpParameters` copies active local overrides from an instance,
including texture bindings. `CopyScalarAndVectorParameters` copies
effective numeric values through the source's inheritance chain.
`InterpolateMaterialInstanceParams(A, B, Alpha)` resolves numeric values
from two sources with the same base as the destination. Alpha is in
[0, 1]. Either source may be the destination. Numeric operations leave
texture choices intact and use the destination's accepted program.

Each operation commits one validated batch. Failed interpolation leaves
the preceding result intact. A single game-thread change notification
can still correspond to multiple proxy input updates on the render thread.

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
defaults. `BuildLayout` orders declarations by member GUID once and uses
that order for both the field table and the default payload. Loading,
world updates and binding use these runtime declarations directly.
Each world has its own `DMaterialParameterCollectionSubsystem`.
World updates resolve names to member IDs and validate the entire batch before
changing overrides. Game-thread reads see the new values immediately. Members
without overrides use asset defaults. Renaming a member on the same asset
preserves the override associated with its GUID. Replacing the asset object
starts the world instance from the replacement's defaults and discards pending
writes to the old object.

At [world publication](../../../../Engine/Source/Runtime/Engine/Private/Engine/WorldCore.cpp),
`SendAllEndOfFrameUpdates` packs each dirty collection once for the target
scene. Override changes and refreshed defaults set the same pending flag.
Empty, unchanged and rejected batches leave it untouched. Repeated writes
before publication share one immutable render payload.
Direct scene readers must publish first. Waiting for queued commands alone
does not publish world changes. World teardown discards unpublished values.

Collection layout changes invalidate dependent material configurations. Default
and per-world value changes update the collection buffers without rebuilding
shader maps, PSOs, or material proxies. Cook uses the request's captured
defaults. Authored rendering resolves collections through the owning graph,
including resident map hits without a new capture. Cooked loading uses
each serialized asset path and verifies the loaded collection ID and layout
before registering the map. An unrelated loaded object cannot supply a
missing binding. Renderer binds the accepted layout with the scene
snapshot, using compatible defaults when world values are absent.

The render thread publishes dirty world buffers during scene update, including
hit-proxy preparation. Compatible value updates reuse their buffer. A change
of binding source or schema retires affected static commands and advances
their owner revision before the old buffer is released. Missing overrides
select the default. Incompatible or unpublished overrides reject the draw.
The collection publishes its own default resource on load or edit. A render
thread lookup by collection ID validates the schema and returns a retained
range. Before replacing or removing a default binding, the render thread
notifies populated scenes. Scenes with an override for that collection
ignore the change. Other scenes check captured material layouts and the
default material because pass selection may fall back during command build.
Removing an older definition cannot unregister a newer owner.
Device initialization restores the live defaults. Shader maps provide the
ordered collection IDs and schemas. The Cook request retains captured values
until encoding. Material resources keep no copies of collection defaults.
Cooked materials retain loaded assets through reflected references because
the editor expression graph is absent.

Collection tests compile a material that reads a collection through a
function. They check shader reuse after a default edit and recompilation
after a schema edit. Vulkan readback checks that a changed default reaches
the world without an override while the other world keeps its color.
Game replay reads the cooked default by name before and after an override.

Vertex and pixel shaders bind collection ranges directly. Material uniform
resource tables contain one texture and one sampler per texture field. Mesh,
hit-proxy and post-process preparation share the same collection lookup.
Build and frame readers retain the resolved resources without borrowing
the scene map. Persistent mesh commands borrow the buffers from their owners.

### Configuration and invalidation

| Change | Effect |
| --- | --- |
| Selected expression behavior, function dependency, effective static switch, domain, blend, shading model, two-sidedness, or masked threshold | Invalidate affected resources and prepare a new shader map through the compile lifecycle |
| Direct parameter value edit, compatible instance override, sampler, or texture value | Refresh values against the accepted layout and publish through the stable proxy |
| Depth-write policy | Update effective pipeline properties while retaining a compatible shader map |
| Collection schema or collection values | Recompile for a changed schema, or refresh world bindings for value-only changes |
| Node positions, labels, or canvas state | Update editor presentation outside the compiler input |

`SetMaterialConfiguration` validates and publishes the domain, model, and blend
combination together. Shader-affecting changes advance the authored generation
and invalidate dependent resources. Root values and parameter identities
survive changes in activation. Static, quality, and feature-level switches
select branches before entry analysis, so only selected reachable expressions
contribute requirements.

Replacing the expression graph or committing an expression edit advances the
material state ID and invalidates dependent shader maps. This also covers edits
to branches used by other quality levels, feature levels, or static overrides.
An equivalent replacement can trigger a refresh. Direct parameter value changes
and presentation edits have separate notification paths. The authored map ID includes the base
state ID, selected configuration, producer versions and source dependencies.
It also keys weak capture sharing among concurrent requests on the same
expression summary. No graph walk is needed to construct a second key.
[Expression construction](MaterialExpressionBuilding.md#validation-and-publication)
validates MIR before publication. A shader-affecting edit advances the owner state
even when the resulting stage requests can hit ShaderBuild's caches.
Node GUIDs locate editor diagnostics. Function ports, static declarations and
collection parameters retain their binding identities.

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

Engine owns both reflected asset identity and the compiler. Keep expression
and function classes registered in both variants. Guard graph storage with
`DURIN_WITH_EDITORONLY_DATA`. Guard expression Build methods, MIR types,
translation, compiler jobs, cache access and Cook writers with
`DURIN_WITH_EDITOR`, including their declarations and includes. This lets
headless Editor tools produce maps without loading MaterialEditor UI.

Game uses the same Engine product types for map admission, shared code,
Preshader execution and PSO preparation. Missing or rejected data goes
through resource diagnostics and fallback. Game never requests compilation.
Material resource preparation selects the cooked reader from the asset
payload policy. Editor can replay cooked packages without starting authored
work. Global shader sets use the independently initialized shader data
domain. Both material paths install accepted maps through the same resource
and proxy publication code.
Use the [binary audit](../../../Development/Build/BuildSystem.md#material-boundary-audit)
to verify capability changes across variants. Pair it with a fresh
`MaterialCookTests` export and separate Editor and Game runs of
`MaterialCookGameDrawTests` using the same `DURIN_MATERIAL_GAME_CORPUS_DIR`.

Expression and compiler tests apply expressions to a material and request synchronous
preparation through `DMaterialInterface::CacheResourceShadersForRendering`.
They query the installed program for named parameters, available passes
and vertex displacement after changes to the authored material. Engine
owns key generation, cache lookup and compilation scheduling.

A parameter override must reuse the immutable program and ShaderMap while
changing the rendered result.

Material selection, generated jobs, reload subscriptions, map validation and
PSO preparation share the full `FShaderTargetIdentity`. Platform, backend,
intermediate and output formats and the immutable settings digest must match
a supported profile. `GetMaterialTargetLabel` and `ParseMaterialTargetLabel`
preserve the existing key and archive labels for Vulkan SPIR-V, Metal source
and Metal libraries. Unknown labels and inconsistent profiles fail validation.
Cooked stages must match the map target and the requested platform.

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

1. The game thread resolves the shader-map ID from base material state,
   effective static overrides, referenced functions and collection schemas,
   shader configuration and dependencies. Authored requests check installed,
   pending and registered maps before capturing expression IR.
2. A miss captures detached graph values and declarations. The manager
   rechecks the registered map and attaches to matching in-flight work
   under the same lock used for publication.
3. On a miss, material translation runs in memory. It follows each entry's roots
   in the captured module, validates stage use, lowers the selected uniform
   expressions into one Preshader and generates the remaining shader source.
   ShaderBuild compiles or reuses the required stage products.
   The [shader cache contract](../Shaders/ShaderCache.md) owns persisted compiled
   stage data and repair after cache corruption.
4. `FMaterialShaderMap::ProcessCompilationResults` validates the stage records
   and assembles the map. A resident hit and a new result use the same
   resource validation and publication rules. The game thread checks shader
   dependencies and verifies the owner's collection schemas and parameters
   before installing the result. The proxy publication is ordered on the render
   command stream.

The manager uses `FMaterialShaderMapId` to find work with matching content.
It assigns a nonzero `CompilingId` to a writable `FMaterialShaderMap`. The
map tracks its material dependencies, cancellation, job handle, diagnostics
and request owner. Joining the map reuses its compile ID. The translation
task captures the graph, environment and layout. Each job returns one shader.
The manager aggregates results in request order. Finalization pairs each
result with its entry and validates the entire group before publication.
Cooked loading derives the expected entries from the registered permutations
and applies the same contract checks to the serialized stages.
The game thread installs complete resident maps immediately. Authored and
cooked callers reuse a single registered map for an ID. Neither the graph
nor its evaluation plan survives on that map. The editor can
[reconstruct source on demand](MaterialShaderStages.md#independent-stage-products).
A hit consumes no compile ID or delivery budget and emits no asset compilation
notification. Cancellation cannot undo an installed map.

Rendering, offline preparation and Cook register dependencies only when
starting or joining compilation. Each resource retains its compile ID,
graph capture and layout until delivery or cancellation. Offline preparation
finishes its resource synchronously. Cook owns a separate resource per
configuration and polls only resources with a nonzero compile ID.
The encoder selects captured collections in installed map order and verifies
their schemas. Cook skips proxy updates, reload tracking and asset notifications.
The Cook batch validates the captured inputs before reuse.

The last consumer to detach cancels unfinished work. Cook waits only for
tasks that lost their last consumer. A canceled task can drain while
a replacement runs under the same content key with a different compile ID.
The manager removes the content lookup at publication and keeps the ID
registered until worker completion and release of all dependencies.

A published shader map contains only finalized content. The shader map ID
is the sole cache key for installed, in-flight and resident shader maps.
Rendering and Cook build it from the same resolved inputs. Layouts share
permutation selection, graph roots, macros and source paths across matching
configurations. Each compile environment supplies current source hashes.
A full reload clears the layout cache before resolving IDs again.

`FMaterial::BeginCacheShaders` reuses a matching live request or installed map.
Edits detach obsolete consumers before scheduling replacement work.
Failed, canceled and discarded requests can be retried.

On success, the compiling map moves its validated `FMaterialShaderMapContent`
into a read-only snapshot for registration. A resident hit reuses the existing
snapshot. Failure and cancellation publish nothing. The manager queues the
compile ID once for remaining consumers. Diagnostics stay on the compiling
map until delivery. Slang generation reads the collection schemas from the
compilation output. Collection values come from the scene or collection asset.
Delivery budgets count individual materials.
Finishing a selected resource removes only that resource from the task's
dependency list. Each resource receives program diagnostics. A resident hit
counts only after successful installation. Submission failure returns
`false` and leaves diagnostics on the resource.
Editor tracks the request through delivery. `HasPendingCompilation` checks
all local configurations when an Editor operation needs to drain work.
Selected asset finish resolves current work for that asset. Global finish and
shutdown also drain detached work before task-system teardown. See
[asset compilation](../../Assets/Build/AssetCompilation.md) for aggregate
finish, cancellation, and shutdown.

Scheduling a shader-affecting edit detaches obsolete requests and reload
subscriptions, clears the affected resources and updates their proxies.
Manual and deferred edits can therefore show fallback before submission.
Dynamic parameter updates keep their existing bindings. A recompile without a
graph edit can use its installed map while pending. Capture, entry analysis
or compilation failure retires the affected program and keeps diagnostics.
Obsolete and canceled completions cannot retire a newer map.
Changed shader sources refresh pending or actively
bound resources. A full reload checks the complete shader map ID of prepared
resources, including the compiler and permutation environment, even when
source hashes match.

`RequestMaterialRecompile` selects the default configuration and configurations
bound by scenes or persistent viewport post-process settings on the active
backend. An instance that inherits its program contributes demand to the
program owner. Queued commands and detached view snapshots can retain a
proxy without requesting compilation. All selected configurations use the
same resource cache checks.
The return value covers all selected configurations. Asynchronous failures
are reported per resource. Proxy publication alone never requests compilation.

Mesh and water scene bindings call `GetRenderProxyForScene`. The shader owner
starts a missing feature-level and quality configuration before acquiring the
proxy. The same entry handles authored and cooked programs with automatic PSO
warming enabled or disabled. Scene binding skips pending and failed resources
and unsubmitted edits. An explicit request can retry a failed resource. Plain `GetRenderProxy`
lookups remain passive. A missing program uses normal material fallback until
publication. Thumbnail content checks still require the requested material.

Each persistent viewport slot contributes one binding, including repeated
entries. Copying a client adds its bindings. Replacing or clearing slots
removes their demand. Copying settings or submitting a view adds no demand.
The viewport adapter retains its selected asset. The
[per-view submission](MaterialSceneInputs.md#per-view-slot-and-preview)
borrows proxies in render command order.

`CacheResourceShadersForRendering` supports `None`, `Background`, and
`Synchronous`. A resident hit installs on the game thread even in background
mode. Synchronous preparation finishes the selected resource before returning.
The [editor lifecycle](../../../Editor/Architecture/Materials/MaterialEditorLifecycle.md#compile-apply-and-save)
owns working-copy scheduling and Compile / Apply / Save.
[Load preparation](../Pipeline/LoadPreparation.md) owns scene and PSO readiness.

### Results and diagnostics

On the game thread, `GetMaterialResourceStatus` and
`GetMaterialResourceDiagnostics` select the same resource as
`GetMaterialResource`, including inherited programs. These queries never
create a resource or begin preparation. A preview or Cook handle exposes
`GetResourceStatus` and `GetResourceDiagnostics` directly.

- `Unrequested` means no current map or active request. A canceled Editor
  request returns here unless an installed map remains current.
- `Preparing` covers Editor work through game-thread delivery.
- `Ready` means the selected map has been installed. Render-thread publication
  follows command order. PSO completion and texture residency are independent.
- `Failed` carries a failure category. Missing, unreadable and rejected
  payloads are distinct. Game loads cooked programs synchronously, falls
  back on failure and never submits source jobs. Successful installation
  clears the failure. A failed candidate cannot publish a partial map.

Diagnostics are borrowed until the next edit, request, result or release.
Game retains messages. Editor also records available expression node IDs,
function asset paths and output attribute GUIDs for navigation.
See [expression validation and publication](MaterialExpressionBuilding.md#validation-and-publication)
for location contracts. `GetMaterialProgramStatistics` reads the installed map
without submitting jobs.

### Cook and compatibility

Authored serialization stores typed expressions, links, and overrides under the
[material package version domains](../../ObjectSystem/Versioning.md#material-package-versions).
The version table and its linked declarations are the source of truth for
accepted authored versions.
MIR lives only in memory. The
[material build revisions](../../../../Engine/Source/Runtime/Engine/Private/Materials/MaterialBuildVersion.h)
track compiler semantics and Slang generation in the builder identity, with a
separate adapter version for request and result changes. The compiler writes
these revisions and the current pass version directly into the authored
shader map key. Callers supply the target and configuration. ShaderBuild
provides the producer identity and source fingerprints. The Cook reader
checks the stored pass version before publishing a map.
[`MaterialPassContractVersion`](../../../../Engine/Source/Runtime/Engine/Public/Materials/MaterialProgramTypes.h)
versions the pass contract shared by the compiler, shader maps and renderer.
[`CurrentMaterialRenderLayoutVersion`](../../../../Engine/Source/Runtime/RenderCore/Public/Shader/MaterialShaderIdentity.h)
versions the render layout independently.
The packed render representation is transient. Cooked shader maps store
the ShaderMap ID. Rebuild packages when the
[cooked map schema](MaterialShaderStages.md) changes. The loader verifies the payload checksum, layout, required variants,
target, code and reflected bindings before publication.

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
and configurations.

Editor owns the material Cook hooks, dependency recipe, configuration
production and encoder. Editor and Game share the package fields and
bounded map reader. Opening the bulk data verifies the checksum, target,
schema and ordered section table before decoding a map. A render request
decodes only its feature level and quality. Uniform admission occurs once
per decoded map. Validation checks the pass policy, required entries,
physical descriptors and portable bindings before finalizing shared stage
references. All referenced hashes must exist in the shader library. Package
and collection compatibility precede registration. Actual shader bytes
are read on demand.

Editor can transfer an existing cooked package to the same platform.
Transfer opens the payload once, admits every section and collects code
from the finalized resource by hash. It verifies the bytes against each
stage's metadata before including them in the destination library. It
does not need a graph or a source compiler.

Runtime lookup uses shader type, permutation ID
and vertex factory. Cook excludes editor passes such as HitProxy.
See [declared shader usages](MaterialShaderStages.md#declared-usages) for the
entry policy and [asset cooking](../../Assets/Build/Cooking.md) for package
publication.

To cook the instance chain and nested function material, then replay both
in Win64 Editor and Game, run the commands in one PowerShell session. Editor cooks the same output as
base properties and static switch overrides change. Edits confined to disabled
switch records preserve the compiled inputs and schedule no shader work. Game
loads the texture-override leaf in each snapshot and checks effective material
properties, texture addressing, collection defaults, High and Low parameter
resolution, dynamic instance overrides and exclusion of editor hit proxies.
The exporter uses the base package’s published shader hashes to produce
missing and corrupt libraries. Missing code prevents preparation. Corrupt
code fails on first use. Restoring the library lets the same assets prepare
and render again. The nested material
loads at both qualities without its source functions. Editor replay also
checks same-platform transfer. Neither replay loads ShaderBuild.

```powershell
$env:DURIN_MATERIAL_GAME_CORPUS_DIR = Join-Path $PWD 'Build/MaterialCookGameReplay'
.\DevTool.bat test MaterialCookTests
.\DevTool.bat test MaterialCookGameDrawTests
.\DevTool.bat test --preset Win64-Debug-DurinGame MaterialCookGameDrawTests
```

## Renderer Boundary

The scene's feature level selects the material configuration for primitive
proxies, views, and PSO requests. The device bounds the supported feature level.
Pass selection remains a separate renderer decision. The explicit resource,
shader-map, and proxy getters select prepared state. Preparation is a separate
request.

Material construction selects a default configuration without allocating a
compilation resource. Shader preparation and Cook follow the nearest static
permutation owner. Drawing selects the nearest resource with a static
permutation or a depth-write override that differs from its immediate parent.
In cooked Game, a parameter-only instance inherits that resource and keeps
its own proxy. An effective depth-only override gets a local resource on
publication for each prepared configuration. It shares the permutation owner's
map. A redundant override inherits the parent resource.
Until a map is available, queries expose the permutation owner's pending work
or failure diagnostics. Missing configurations stay unallocated on lookup.

- `FMaterialShaderMap` owns accepted stages, compilation output, and the shared
  `FUniformExpressionSet`. It carries exact stage requirements and bindings.
  Identical stage code can share storage across maps.
- `FMaterial` owns the game-thread map, effective properties and pending
  shader layout. It installs the render-thread map and
  computes completeness when that map changes. Use `GetRenderingThreadShaderMap`
  and `IsRenderingThreadShaderMapComplete` only on the render thread. `GetShaderMapId` computes the
  authored identity or reads the installed cooked identity. `BeginCacheShaders`
  starts or joins preparation. `FinishCompilation` waits for existing work.
- `FMaterialResource` derives from `FMaterial` and binds one weak asset owner.
  It resolves the base material through the current parent chain, identifies
  an optional instance and captures the selected graph. Game-thread consumers
  query `GetBlendMode`, `GetShadingModel`, `IsTwoSided`, `GetDepthWritePolicy`
  and `IsSky` through `FMaterial`. `GetEffectiveProperties()` borrows the same
  resource state until its next update. It uses the same thread selection as
  `GetShaderMapToUse()` and `TryGetShaders()`. The game thread sees accepted
  state. The render thread and mesh workers joined before the next render
  publication see the render installation. Compiler tasks use captured inputs.
  Queries never traverse the asset chain.
  The map supplies compiled properties. Installation and structural updates
  apply sky and depth policy only when the owner's shader inputs match that
  map, even when proxy publication waits for a batch. An instance
  can therefore share its parent's map with a distinct depth policy. Properties
  alone do not indicate readiness. Check the map before admitting a draw.
- Each material interface creates proxies on demand. The default proxy follows
  the current configuration on the next lookup or publication. Explicit
  feature level and quality requests pin a separate proxy for that backend,
  even when they match the current default. Both use the same publication
  path and retain the selected resource on the render thread. Looking up a
  proxy allocates no compilation resource.
  Asset detachment cancels preparation and drops game-thread state. Pending
  commands and retained proxies keep the resource and its last render-thread
  map alive. Final destruction runs on the render thread while it is active.
- The game thread resolves the drawing instance's effective parameters into
  typed numeric and texture inputs. On the render thread, `FMaterialRenderProxy`
  evaluates these inputs through the installed map's `FUniformExpressionSet`.
  The resulting immutable record retains the packed bytes, counted texture
  references, sampler state and fallback policy.
- Renderer selects a pass and vertex factory, admits the required shader
  set, prepares the pipeline and binds the selected proxy's uniform cache.
  [Mesh draw inputs](../Scene/StaticMeshBatchPublication.md) retain the resource
  and proxy through parallel preparation. Reflection
  determines physical binding locations. Shader/vertex factory metadata
  determines the logical parameter policy. Renderer consumes compiled contracts
  without traversing authored graphs.

Register structural edits with `FMaterialUpdateContext::AddMaterialInterface`
on the game thread. Finish the scope before GC. Explicit roots participate
even when their loading package excludes them from discovery. A structural
edit collects program invalidation and synchronous results in the same
scope. Later compilation results publish independently.
Each context is independent. A single loaded-object query expands the roots
to affected instances. Parents publish before children. One render command
retires cached commands in each affected scene, installs each resource's map,
effective properties and compilation state once, then updates proxy resource
references and parameter bindings.
Prepared configurations on the active backend participate even without proxies.
Direct and batched installations compare the incoming map, rendering
properties and compiling state before changing any shared resource.
Switching between equivalent resources preserves cached draws when the
old resource also stays compatible. Republishing the same resource
retires draws because its map may already have changed in place.
Scene notifications are combined per batch. Standalone proxy setters
retain command order even inside a context.

The update context expands structural roots once. Before publishing, it
queries registered primitives using the entire closure, including descendants
and withheld components, and marks each match dirty once. World applies the
latest bindings before drawing. Components stay registered and the old proxy
may remain until the end-of-frame update. Reparenting or changing a depth
override refreshes the child even when its previous parent's PSO ID survives.
Resource retirement never discovers components. Static switch and property
edits schedule compilation through the material owner before publication.
Compile completion and shader reload can submit the resulting state
without scheduling another permutation.

Resolve each edit against the active declarations of each published
configuration. The game thread resolves inheritance, including clears,
and queues only the changed inputs in one command per proxy. The command
retains its admitted program. The render thread discards writes for other
programs, skips equal packed values and commits all changes between depth
checks. A dynamic instance has no children and skips discovery. Ordinary
writes leave compilation resources alone.
First use and a default configuration switch install the complete current
state. A missing program picks up intervening edits on installation.
Declaration repair and asset replacement explicitly rebuild bindings.
An incompatible declaration invalidates the accepted program.

Numeric and texture declarations have separate index spaces. Each queued
edit carries the input identity and type so a changed index cannot redirect
an override. Resolve the input again after rebinding. Texture declarations
select a resource slot whose dimension belongs to the GPU layout. Sampler
source and fallback come from the resolved value. Collection members retain
their own GUID-based layout.

### Preshader evaluation

Editor MIR lowering builds `FUniformExpressionData` directly. It allocates
output lanes, emits bytecode and derives the physical layout and identity.
The cooked reader decodes bounded fields directly into owned
`FUniformExpressionData`. It preserves stored widths, payload size and
identity for verification. The writer visits the immutable product in
the same field order without cloning the map or the uniform program.

The compiler and cooked reader move their candidates into
`FUniformProgramAdmission::Admit` inside Engine. Admission validates each
candidate against device limits and publishes a read-only
`FUniformExpressionSet`. A missing program cannot execute. An admitted
empty program produces the reserved header. The fallback snapshot has no
program and uses the empty layout. Collection schemas belong to the
compilation output and remain independent of executable storage.

Translation, the ShaderMap and retained CPU snapshots share the admitted
program. CPU evaluation can precede GPU readiness. A ShaderMap is
noncopyable. Compilation transfers completed content to a new map for
publication. Map inspection, resident reuse and owner binding do not
repeat program validation.

`MaterialCompilerTests` compiles authored expressions to exercise concurrent
evaluation, arithmetic failure, texture rebinding and recovery after missing
inputs. Vulkan pixel readback checks numeric results. `MaterialCookGameDrawTests`
replays the materials exported by `MaterialCookTests` in Game. It changes a
dynamic parameter on a cooked instance and checks that the same render
proxy rejects an overflowing result and accepts the corrected value.

Each `FMaterialUniformInputs` set belongs to one admitted program, including
empty programs. Publication checks the typed identity and converts each
numeric value to four float lanes with unused components zeroed. Only
finite values may be published. An unwritten first lane holds infinity
until the first successful write decrements the missing count. This keeps
zero distinct from absence without scanning inputs on each evaluation.
Texture values occupy their own optional slots. Invalid deltas leave the
previous values intact.

The program's numeric loads read the packed lanes by index. A physical range specifies a float offset
and a width of one to four lanes within a single float4. Output offsets
start after the 16-byte reserved header. The occupied prefix of each
output slot determines which lanes must be initialized. Padding stays
zero. Only the header and padded outputs reach the RHI.

Direct loads can select contiguous input lanes and write the final output
without instructions or scratch. Outputs remain live for the entire
evaluation. Higher offsets address private scratch. Loads and constants
precede instructions. Each instruction gathers its operands before writing
its result, so it may reuse the space of a last read. A read must fit
within one initialized value, including when it selects a narrower view.
Arithmetic uses finite float1–4 values, with scalar broadcasts expressed
as swizzles or scalar interpolation weights.

MIR describes folding and uniform eligibility separately. Lowering and
admission share the arithmetic shape for each executable opcode. After
gathering the operands, the interpreter dispatches once on that opcode
and uses the admitted widths. Lerp selects the scalar weight or the
corresponding vector lane. Dot and cross use the same numeric kernels as
literal folding. The interpreter never translates back to a MIR operator.

| Operation | Shape and numerical rule |
| --- | --- |
| Load, constant, make, swizzle | Select finite lanes, construct a vector from scalars or select components. Repeated lanes implement splats. |
| Negate, one-minus, absolute, saturate | Preserve width. Saturate clamps each component to [0, 1]. |
| Add, subtract, multiply, minimum, maximum | Componentwise on equal widths after explicit broadcast. |
| Lerp | Equal endpoints by width. Compute A + weight × (B − A) with scalar or matching weight. |
| Dot, cross | Dot accumulates matching vectors in lane order into one scalar. Cross takes two float3 values and returns float3. |

Non-finite inputs and arithmetic results fail the evaluation. No partial
uniform range is published. A corrected edit retries. Texture samples,
collection values, time, geometry, view and scene inputs stay on the GPU.
The compiler may extract supported operands of an unsupported operation.

The program admits at most 128 material inputs including textures, 1,024
constants and 4,096 temporary float4 slots. The 64 KiB envelope includes
a 10-byte header, one byte per output slot, six per load, 19 per constant
and 18 per instruction. This bounds the instruction count at 3,640 before
accounting for other records. Cook checks counts, total size and remaining
bytes before allocating record arrays. A 16 KiB uniform ceiling includes
the reserved header and padding. Device limits can lower it.

Only admission tracks lane ownership. Each write to scratch retires any
overlapping value in full. A read may select a contiguous view of one
current value. All reads precede a result write. Scratch slots can be
unused and values may die unread. The MIR allocator proves last use.
Output writes cannot overlap and must fill exactly the occupied prefixes.
Unused operands, unused swizzle bits and constant padding stay zero.

Evaluation requires the same program and complete numeric inputs. The
interpreter checks span capacities, then writes directly into the zeroed
snapshot after the header. Physical range checks are development assertions.
Arithmetic must remain finite. Only successful evaluation publishes a
snapshot. Resource refresh can rebind textures without rewriting the bytes.

Scratch requires no initialization because admission proves every read
follows a write. Empty programs and direct loads use zero scratch slots.
Up to 32 slots fit in 512 bytes of local storage. Larger programs use one
temporary array sized to the admitted slot count, at most 64 KiB. Scratch
is private to one evaluation and never retained with the output.
Admission separately tracks the live writer of each lane to prove
initialization and safe reuse. Those tables are discarded before the
program enters a ShaderMap. Retained program bytes cover declarations,
records and layout. Per-proxy storage includes the packed inputs,
output snapshot and texture bindings. An independently retained snapshot
keeps its program alive without copying the records.

The physical layout identifies the byte size and ordered texture dimensions.
Two maps may share this layout while loading different inputs. Compile and
Cook admission check input uniqueness, load coverage, destinations, resource
bindings, device limits and layout identity. An absent numeric input fails
evaluation. A missing texture retains its declared dimension and fallback.

Sparse writes compare and update the same typed input. After opaque
depth validation, a finite numeric edit can preserve occlusion history
when the program uses only direct loads. Computed expressions can overflow
even with finite inputs. Scene depth checks can demand immediate evaluation
for these edits. Full replacements and uncertain coverage invalidate history. A depth eligibility change also
retires cached draws. Materials with world position offset cannot qualify
for stable opaque depth.

Scene registration and first use request a uniform expression update.
The render thread drains the set of dirty proxies before static mesh
addition and again after view collection for late dynamic and post-process
materials. Hit-proxy preparation uses the same producer. A drain takes the
current requests, leaving new invalidations queued for the next drain.
Pending programs defer publication until a shader map arrives. Retirement
cancels the request and device recovery requests fresh bindings.

Each proxy owns one logical material uniform buffer. Compatible scalar,
vector and texture changes preserve its identity regardless of retained
ranges or cached draws. Give independently authored simultaneous values
separate expression caches. A retained range keeps the binding alive and
observes updates ordered before its use.

Publish changes on the render thread through the immediate command list
outside render passes. Finish earlier recording readers before publishing.
Recording resolves texture and sampler members and retains those resources.
RHI replay selects the physical constant allocation in submission order.
Keep both observations in the same update interval. See
[uniform update ordering](../RHI/RHIResourceViewsAndTransfers.md).
Incompatible layouts and RHI teardown require a new binding. Validate the
current binding before admitting a cached command to a pass.

Mesh pass processors read installed properties. PSO collection reads effective
properties from the accepted game-thread resource. The
[request manager](../Pipeline/LoadPreparation.md#material-requests) shares
work by resolved material resource and request inputs. Distinct resources
can share a shader map while requiring different depth states. Pass processors validate
layout and binding compatibility before publishing commands. Mesh and
post-process bindings read published ranges and address texture and sampler
table members by index. Frame-local passes share material and collection
ranges by effective proxy within each view. Scene publication retains
resources for cached draws. Commands keep native pipeline state through
submission and borrow geometry and parameters from their owners. See
[stage and binding admission](MaterialShaderStages.md#atomic-admission) and
[frame preparation](../Pipeline/RendererFramePreparation.md#ownership-boundary).

[Mesh material slots](../Scene/StaticMeshRendering.md#material-binding-contract)
resolve the positional component override, mesh default, and Engine default.
Unassigned slots remain empty in authored data. Mesh assignment and scene
publication preserve the current slot binding without modifying shared material
assets.

### Default surface and diagnostics

`DMaterial::InitDefaultMaterials` loads and roots the authored
`/Engine/Materials/DefaultMaterial` before world creation. Its opaque,
non-displacing surface must have a finalized map for the runtime target and
the registered factory permutations at each supported feature level up to
the device limit. Initialization fails if the
asset or map is unavailable. Shutdown releases the proxy and root.

`GetMaterialNoFallback(Level)` returns the assigned `FMaterial` when a map
exists for that configuration. Callers must check completeness before drawing.
`GetMaterialWithFallback(Level, OutProxy)` returns a complete `FMaterial` and
sets OutProxy to the proxy providing its parameters. An instance can use its
parent's resource while retaining its own proxy. Both queries are read-only
on the render thread and its joined mesh workers. Missing or incomplete
maps select the feature-level default through `GetFallback`. Uniform
evaluation and publication stay on the render thread. Rejected writes leave the
installed inputs intact. Incomplete numeric inputs or computed overflow
prevent binding until corrected.
An installed map stays drawable until retirement or replacement. Mesh drawing routes
missing proxies to the same default. The default must be available when
needed. Exhausting the chain is a contract violation. Shader publication
invalidates affected static draw lists.

Each deferred request is consumed once. Publication takes validated input.
Surface, expression cache and RenderCore uniform updates return no status.
A mismatched shader layout or invalid recording scope violates the contract.
The RHI owns allocation errors. Material and collection updates never queue
a retry in response to an upload.

Each proxy owns one `FUniformExpressionCache`. An immutable numeric
snapshot retains the admitted program and obtains its layout from that
program. The cache tracks the evaluated ShaderMap weakly. Reuse requires
both the same live map and the same program. Replacing the material owner
can preserve a result only when the same map stays installed with unchanged
render state and resolved inputs. Separate proxies never share mutable
cache state.

Numeric changes discard the snapshot. A program without texture slots
needs no resource set. Otherwise an immutable binding set must be present
before the CPU result is ready. Texture changes discard only those
bindings and reuse numeric bytes. Depth checks can demand synchronous
evaluation. A later deferred drain can publish that result without
running the numeric program again.

Invalidation hides the published range from new draws. Retained draws
keep their references. New range acquisition checks the selected map,
CPU readiness and RHI publication together. Failed evaluation exposes
no partial result. Corrected inputs can retry. Only a successful uniform
update marks the result published. Program installation compares the
incoming layout with `PublishedLayout` even after the CPU result has been
discarded. This permits reuse of a compatible logical buffer. Incompatible
installation and RHI teardown release the binding explicitly.

CPU evaluation can run before a map is complete for drawing. The deferred drain selects
a complete map once and uses it for evaluation and publication outside
render passes. A current GPU binding needs no further work.
Failure prevents publication and selects fallback during mesh drawing.
An absent map is separate from invalid parameter data. Missing textures use
the declared white, black or flat-normal values. A resolved texture of the
wrong dimension uses the declared fallback for the field's texture type.
A reference still pointing to the device default also selects the typed
material default. Resident 2D and cube fields both retain the stable
texture reference. Recording resolves the current allocation once per
binding. On texture publication the game thread uses a [scoped lookup](MaterialQueries.md)
to deduplicate affected interfaces. Each initialized proxy requests a
resource refresh after texture initialization. Changing the asset itself,
including package reload, also refreshes parameter bindings.
A full parameter refresh with a valid, unchanged program updates values
without reinstalling the program. Equal inputs skip invalidation.
A compatible refresh keeps the logical Uniform buffer
and retained commands even when it arrives before the next draw.

CPU readers can retain an immutable snapshot across an update. Mesh preparation
compares layout identity, uniform bytes and texture bindings. Sorting compares
uniform bytes only. Uniform upload requires evaluation against the selected
ShaderMap. Equal GPU layouts alone cannot establish program identity.
Material publication can invalidate [viewport picks](../../../Editor/Architecture/LevelEditing/ViewportEditing.md#semantic-picking-contract).

Material parameters carry a borrowed [hard pointer](../../ObjectSystem/GarbageCollection.md#pointer-and-handle-semantics)
or an external RHI reference. Uniform evaluation reads the current resource
and stable texture reference directly on the render thread. An empty
parameter or unavailable resource selects the typed fallback. Evaluated
bindings retain only counted RHI references to the texture and sampler.

Parameter publication and CPU-only evaluation leave the proxy unregistered.
It registers for device teardown when evaluation retains a texture or
sampler or when deferred Uniform publication needs the resource.
Device teardown can release the cache while leaving the owner live.
A drain without a map consumes the queue entry and preserves demand.
A later installation queues the proxy again. Invalidation during publication
queues work for the next drain. A live proxy can therefore be outside
both the resource list and the queue while waiting for its first map.

When GC clears hard references, [marking](../../ObjectSystem/GarbageCollection.md)
reports changed owners before sweep. Materials follow the existing parent
index to reachable descendants, including private graphs. Each affected
owner republishes effective parameters once per proxy, including configured
proxies. A surviving override or external reference remains authoritative.
An empty texture value retains the field's dimension and fallback. This path
requires neither shader readiness on the render thread nor a prior draw.

GC and named replacement set `BeginDestroyed` before material destruction.
This closes game-thread acquisition and publication before compiler
callbacks. The material transfers all default and pinned entries to one
ordered render command, or releases them locally when rendering is stopped.
Only the owner ends asset access. Retirement rejects later updates and
evaluation, drops borrowed parameters and cancels outstanding Uniform
demand. It clears the evaluated layout even for CPU-only proxies and
detaches the installed material after resource release. A rebuilt mesh selects
its current slot or fallback. Post-process skips the stale slot. Device
release alone preserves the installation so a live proxy can request work again.

Both `DMaterialInterface::GetRenderProxy` overloads return borrowed pointers.
The material owns its default and pinned entries. A lookup does not extend
their lifetime across destruction or named replacement. Structural updates
finish collection before GC and private parameter changes enter the same
queue before owner retirement. Their commands borrow those entries until
RT apply. Rooted default slots borrow through the ordered clear queued
before unrooting. With rendering stopped, shutdown clears the slots locally.

Each entry owns a single proxy through `FMaterialRenderProxyOwner`.
Standalone fixtures use the same scoped owner. Destroying the owner on
GT hands retirement to RT while rendering runs. Before owner retirement,
component removal waits for scene cache readers and withdraws cached
commands. Recording must finish before device release. Scene slot counts and viewport
demand govern notifications and compilation only. They cannot delay
deletion. A CPU-only proxy cancels pending Uniform work directly.
Initialized proxies cancel through `ReleaseRHI`. RenderCore's deferred
deletion keeps canceled entries safe during a detached Uniform drain.
Do not enqueue new work through an old address after ownership ends.

Captured mesh inputs and prepared descriptions retain the selected material
independently. Uniform resolution still needs a current proxy cache. A
resolved draw retains its Uniform range, including the texture and sampler
table, through recording. The RHI command list retains bound resources for
replay. Cached scene commands are withdrawn before the proxy releases its
device data. See [static mesh publication](../Scene/StaticMeshBatchPublication.md).

The deferred update preserves compatible
logical buffers and retained draw commands. Each field publishes a stable
texture reference and a counted sampler together. The renderer copies this
pair into the Uniform resource table. It uses a linear repeat sampler for
an empty binding alongside the dimension-correct default texture.

| Sampler source | Evaluated sampler |
| --- | --- |
| FromTextureAsset (default) | The current texture resource, including its proxy during first load |
| SharedWrap | Cached linear mip filtering with repeat on all axes |
| SharedClamp | Cached linear mip filtering with clamp on all axes |

An external reference has no texture asset. Its implicit source resolves
to SharedWrap. Explicit shared selections apply to external references too.
Texture parameters and instance overrides store the source. Connected
function inputs use the supplied texture parameter. An unbound texture input
fails when requested. A bound parameter with a missing asset still uses its
typed fallback. Changing the source refreshes bindings without changing the
shader map.

Old authored fields without a source use FromTextureAsset. For custom
legacy sampling, transfer filter and axis settings to the asset before
resaving, using separate assets for incompatible uses. Shared modes cover
linear mip filtering with uniform repeat or clamp. Reimport glTF from the
original scene for [texture variants](../../Assets/Families/TextureSystem.md).
Rebuild derived programs and recook packages after migration.

Explicit release ends use of the allocation. Before drawing again, queue
a compatible upload or change the material parameter to select another
texture or its typed default. The generic RHI reset target is a 2D image
and cannot supply a cube sampler.

Post-process blending resolves inherited numeric inputs before updating
the destination MID. Its Preshader evaluates the blended inputs. For example,
fading both amount and red tint from zero to one at half weight produces
a red offset of 0.25. Combining nodes requires compatible post-process
ShaderMap IDs. Shared ShaderBuild products alone do not establish compatibility.

The cache reuses a compatible logical uniform buffer. It marks the binding
published after recording the RHI update. A replacement map requires evaluation even if
its layout identity matches. Draws retain the uniform range for ordered
execution. Post-processing skips unavailable materials and keeps the selected
map for deferred scene texture binding. Procedural producers supply proxies
per section.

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

Forward and deferred surfaces share the renderer's BRDF LUT and sampler.
An absent sky contributes zero diffuse and specular radiance. Water can still
sample the LUT. Scene environment changes preserve authored shader identity. [Sky Lighting](../Features/SkyLighting.md) owns capture, filtering,
and generation lifetime.

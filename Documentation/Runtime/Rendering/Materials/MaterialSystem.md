# Material System

Summary: Define the ownership, compilation, publication, and rendering contracts for materials.

Modules: Engine, Renderer, RenderCore

Last reviewed: 2027-01-01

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
| Discover loaded material dependents | [Scoped material queries](MaterialQueries.md) |
| Inspect authored-file compatibility | [Material package versions](../../ObjectSystem/Versioning.md#material-package-versions) |

## Authored assets and parameters

`DMaterialInterface` is the asset and component-facing interface. A base
`DMaterial` owns its domain, static properties, and typed root inputs and
expressions through its authored fields and editor-only data. Expressions
retain the material as their Outer. Per-property and packed Material Attributes
connections are stored independently. The selected mode supplies the roots for
compilation, while inactive connections and defaults remain available for editing.
Editor graph notifications distinguish layout edits from graph edits. The editor
rebuilds pins and connections from current expression objects and material inputs.
The runtime keeps no previous graph for editor comparison.

Instances store parameter overrides. Uniform evaluation consumes values resolved
for the selected shader map. Static switches select shader permutations. Only
scalar, four-lane vector and texture values accept dynamic writes. Short vectors
remain available for literals and collections.

Expression types describe graph values and shader stages. Compiled layouts
identify inputs by key, type and texture dimension. They carry neither editor
graph presentation nor live texture references.

`FMaterialCachedExpressionData` owns the declarations exposed by
`DMaterial::GetParameterDefinitions()`. One builder collects dynamic parameters,
named static switches, source paths and dependencies from the material and
transitive function bodies, including unused branches. Graph replacement
validates a candidate before publishing it. Load and transaction replay use
the same builder. Cook serializes dynamic records and the names and defaults
of static switches from this cache. Game validates the typed records before
publication and uses them to resolve the same resource owner as the editor.

A typed name contributes one declaration across local and function nodes.
The material takes precedence, then functions in depth-first expression order.
The first occurrence supplies the default, presentation and rename GUID.
A different default produces a warning.

A selector pairs `EMaterialParameterType` with `FMaterialParameterInfo`
(name, association and index). Only global selectors are supported. Scalar,
Vector4, Texture and StaticSwitch may use the same name independently, including across
function calls. A GUID cannot identify distinct selectors. Texture dimension
must agree within a selector, so a 2D and a cube texture cannot share a name.
Material vectors store four lanes. Promoting a shorter literal or writing
through a two- or three-component setter fills unused lanes with zero.
Expression widths and collection member types remain independent.

Typed lookup applies to declarations, instance overrides, MIR binding and
render updates. Writes infer the type from the value. A single clear names
the type explicitly and leaves other types with the same name intact.
Borrowed declaration views expire when their owner changes.

Graph replacement validates the complete candidate before installing it.
Parameter defaults and display metadata stay outside shader identity. Editing a
shared default updates its references within the edited owner. The accepted
uniform expression set contains only declarations reachable in the selected configuration.
Editor controls use the [parameter views](../../../Editor/Architecture/Materials/MaterialEditorLifecycle.md#parameter-views).

### Material instances

`DMaterialInstanceConstant` is the persistent concrete instance. It stores an
authored parent, typed local overrides, static switches, and independent
property override flags. `FMaterialInheritanceChain` gathers instances from
leaf to root and detects repeated instances. A cycle invalidates effective
queries. Shader ownership and parameter queries share this traversal.

`GetLocalParameterValueByInfo` reads one instance's storage.
`ResolveParameterValueByInfo` returns the nearest compatible override and
its source, falling back to the base declaration. A stored numeric value
remains readable without a declaration. Texture lookup requires a declared
dimension and skips incompatible overrides. Only dynamic instances expose
parameter writes in game builds. Constant instance setters are editor-only
and require a compatible declaration even before shader preparation.

`FMaterialInheritanceChain::VisitParameters` enumerates declared keys in
cache order and supplies both the default metadata and the effective result.
The parameter panel and static compiler inputs share this operation. Unused
declarations remain visible to enumeration. Stored overrides without a
matching declaration add no entries. Resetting one panel row preserves
unrelated overrides.

Editor loads and structural edits repair names by matching the declaration GUID
within the parameter type, then refresh GUIDs by typed name. Both steps
respect texture dimensions. A surviving
rename takes precedence over a stale record using its new name. Unmatched
values may remain in storage. Only compatible inputs affect uniforms.
Static switch edits and loads discard disabled records before resource selection.
A switch without a matching declaration remains available for repair only.
It contributes neither an effective value nor a local shader resource.

`DMaterialInstanceDynamic::Create` creates a transient instance with a fixed
non-dynamic parent. Retain it through a reflected reference or an explicit GC
root. Its Outer supplies naming context. It inherits the parent's selected
accepted shader map and binds compatible local parameter values. It has no
authored editor data or independent compilation. Its parent may be unprepared
at creation.

Dynamic scalar and vector setters update a typed local entry by name even
without a declaration or compiled program. Uniform evaluation uses only
the selected program's inputs. Texture writes require a compatible declared dimension.
A counted external reference is valid only on a dynamic instance.
Clearing a local entry requires no declaration. A changed entry updates the
proxy without dirtying the package or requesting shader compilation.

On the game thread, `ClearParameterValues` removes local overrides.
`CopyInterpParameters` copies active local overrides from an instance,
including texture bindings. `CopyScalarAndVectorParameters` copies
effective numeric values through the source's inheritance chain.
`InterpolateMaterialInstanceParams(A, B, Alpha)` resolves numeric values
from two sources with the same base as the destination. Alpha is in
[0, 1]. Either source may be the destination. Numeric operations leave
texture choices intact. Copy and interpolation apply individual writes. Interpolation validates the
blended values first so a rejected source preserves the accumulated result.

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
shader maps, PSOs, or material proxies. Authored rendering and Cook resolve
each active collection from the requesting asset. Cook writes its path and
defaults. Cooked loading verifies the loaded collection ID and layout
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
ordered collection IDs and schemas. Material resources keep no copies of collection defaults.
Cooked materials retain loaded assets through reflected references because
the editor expression graph is absent.

Vertex and pixel shaders bind collection ranges directly. Material uniform
resource tables contain one texture and one sampler per texture field. Mesh,
hit-proxy and post-process preparation share the same collection lookup.
Build and frame readers retain the resolved resources without borrowing
the scene map. Persistent mesh commands borrow the buffers from their owners.

### Configuration and invalidation

| Change | Effect |
| --- | --- |
| Expression code, function dependency, static switch, domain or shader properties | Resolve the target shader map ID for each affected configuration |
| Direct base material parameter value edit, compatible instance override, sampler, or texture value | Refresh values against the accepted layout and publish through the stable proxy |
| Depth-write policy | Update effective pipeline properties while retaining a compatible shader map |
| Collection schema or collection values | Recompile for a changed schema, or refresh world bindings for value-only changes |
| Node positions, labels, or canvas state | Update editor presentation outside the compiler input |

`SetMaterialConfiguration` validates and publishes the domain, model, and blend
combination together. Each shader owner contributes its effective properties
and static switches to the map ID. Editing an opaque parent's mask threshold
can require a new shader for a masked child even when the parent keeps its map.
Root values and parameter identities
survive changes in activation. Static, quality, and feature-level switches
select branches before entry analysis, so only selected reachable expressions
contribute requirements.

Replacing the expression graph or committing a code edit advances the
material state ID. This also covers edits
to branches used by other quality levels, feature levels, or static overrides.
An equivalent replacement can trigger a refresh. Value edits update proxy
inputs. Presentation edits affect editor rows. Domain and property edits use
the layout hash without changing the graph ID. The authored map ID includes
that hash, the graph ID, static switches, configuration, producer versions and
source dependencies. Content revisions track edits for Cook and previews.
The registry holds weak references to finalized maps. On a miss, the shader
compiling manager uses the same ID to join an active batch or create a private
map before building the selected graph. The registry never tracks pending
requests. Cooked loading and successful compilation share resident maps.
[Expression construction](MaterialExpressionBuilding.md#validation-and-publication)
validates MIR before publication. A shader-affecting edit advances the owner state
even when the resulting stage requests can hit ShaderBuild's caches.
Node GUIDs locate editor diagnostics. Function ports, static declarations and
collection parameters retain their binding identities.

Engine follows canonical parent and function dependencies for invalidation.
Loaded dependent discovery follows the
[material query contract](MaterialQueries.md). Editor searches that include
unloaded assets use the asset catalog. Changing a component's assigned material
updates scene bindings. It does not invalidate the material itself.

### Reusable functions

`DMaterialFunctionInterface` supplies the typed signature and dependency
contract. The concrete function owns its authored body. Calls bind by port
GUID, so renaming and reordering preserve compatible links. Removed or
incompatible ports produce diagnostics. A function may own scalar, vector,
texture and static switch parameters independently of its ports. Material default setters
only edit locally declared parameters. Edit a function default at its source
or override the declared parameter on a material instance.

The dependency walk visits each function once per cache build, including
a transient preview's source. It rejects recursive calls. Inactive declarations
do not consume shader inputs. Repeated calls retain independent
bindings and compilation. An unbound call contributes no declarations.
Full dependency validation rejects it, and compiling a preview diagnoses
it when the selected output needs the call. MaterialEditor permits local parameter expressions in
both graph kinds. The cache records the source path for
parameters contributed by functions.

A function publishes independently of loaded callers. Each affected material
refreshes its own cache. A conflict clears stale definitions and fails
compilation and Cook for that caller until repaired. Other callers continue
updating. Every committed function body edit invalidates the cached signature
and assigns a new `StateId`. This ID identifies the function in shader dependencies.
This includes default values, display metadata and whole-body replacements.
Direct layout commands preserve the ID. Undo and Redo can refresh the full
function body when a recorded expression is restored. Loading restores the saved ID. Asset
relocation and reload notify dependents without assigning a new function ID.

Engine finds direct callers through live function-call expressions and refreshes
bindings in each owner's current collection. It updates wrapper IDs before
submitting dependent shaders. Only changed bindings require an authored edit
to the caller. The cached function list identifies transitive material callers,
including previews. After rebuilding their expression caches, the roots share
one family query and one parent-first update. Remapped material roots notify
graph listeners directly after the update. The shader map key includes
the dependency hash of referenced function IDs and collection layouts.
Instance overrides keep precedence over inherited defaults.

Explicitly replacing the function on an owned call publishes the change
through the call itself.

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

Engine owns compilation, scheduling and reuse. Dynamic parameter overrides
affect subsequent draws without requiring shader compilation. Callers select
a configuration and query its readiness, available passes and parameter
bindings. Shader map addresses and stage ordering are internal details.

Material selection, generated jobs, reload subscriptions, map validation and
PSO preparation share the full `FShaderTargetIdentity`. Platform, backend,
intermediate and output formats and the immutable settings digest must match
a supported profile. `GetMaterialTargetLabel` identifies the target in keys.
The shared ShaderMap archive stores the target once for all resources.
Cooked stages must match the map target and the requested platform.

Compiler preparation is per `FMaterialResource`, keyed by Backend, FeatureLevel,
and Quality. Compilation and Cook can prepare multiple qualities. Every
scene renders at the global material quality. Each view selects a feature
level within device limits. A global quality change prepares missing maps for
levels used at the previous quality and republishes affected proxies. Components using affected materials
refresh through the ordinary structural update.
Asset compile queries report submitted work. Preview timers belong to the editor.
Code that needs draw readiness queries
the resource returned by the render lookup, including inherited resources.

Rendering and Cook resolve effective static overrides, referenced functions,
collection schemas, target configuration and shader dependencies. Reuse is
valid only while those inputs match. The [shader cache](../Shaders/ShaderCache.md)
owns persisted stage data and recovery from cache corruption. The editor can
[reconstruct source on demand](MaterialShaderStages.md#independent-stage-products).

Workers translate detached inputs into the private map and compile shared
stages in parallel. The game thread finalizes that map once. The map's editor
pass selection determines whether to check source freshness before registration.
Each consumer must still match its request and any preview input at installation. Cooked loading validates
the inventory, asset properties and input declarations at admission. Offline
preparation finishes synchronously. Cook skips render proxy updates.

Canceling a request leaves installed results and other consumers intact.
Failed, canceled and discarded requests can be retried. Submission failure
returns `false` and leaves diagnostics on the resource.
Editor tracks the request through delivery. `HasPendingCompilation` checks
all configurations of the effective shader owner. Finishing compilation for an
inheriting asset drains that owner's work. Cancellation only detaches local
work so destroying a child cannot cancel preparation for its siblings.
Global finish and shutdown also drain detached work before task-system teardown. See
[asset compilation](../../Assets/Build/AssetCompilation.md) for aggregate
finish, cancellation, and shutdown.

Resource preparation keeps an installed map or pending request with the
target ID. A different ID detaches obsolete work. A resident hit replaces the
installed map directly. A miss retires the old map while the new one builds.
Structural edits check inactive configurations and working copies for reuse
without starting work for them. A graph, stage or binding failure clears the
affected configuration and leaves diagnostics. Canceled or obsolete
completions cannot retire a newer map.

ShaderBuild tracks file dependencies. Reload compares subscribed source
roots for installed maps and pending requests. Draw and readiness queries
read the installed state without checking source hashes.

Authored packages can load and ordinary instances can change parents without
ShaderBuild. In that environment, instance loading skips shader preparation and
`RequestMaterialRecompile` returns false before selecting a rendering backend.
Cooked packages still load their shader resources.

With ShaderBuild available, `RequestMaterialRecompile` selects the default
configuration and previously allocated resources at the current backend
and quality. Changed shader reloads refresh affected active resources,
pending requests and default materials. They invalidate other affected
configurations until explicit preparation or a quality switch. Full reloads
check all allocated resources. Asynchronous failures are reported per resource.

Loading, edits, preview configuration, quality switches and reloads drive
shader preparation. Call `CacheResourceShadersForRendering` explicitly for a
new feature level or to retry failed work. Mesh, water and post-process draws
use `GetRenderProxy` without creating compile requests. A missing map selects
surface fallback or skips the effect. Thumbnail preparation waits for the
requested material and its textures.

Persistent viewport settings carry weak material nodes. The
[per-view submission](MaterialSceneInputs.md#per-view-slot-and-preview)
borrows proxies in render command order. Copying viewport settings has no
effect on shader preparation.

`CacheResourceShadersForRendering` supports `None`, `Background`, and
`Synchronous`. A resident hit installs on the game thread even in background
mode. Synchronous preparation finishes the selected resource before returning.
The [editor lifecycle](../../../Editor/Architecture/Materials/MaterialEditorLifecycle.md#compile-apply-and-save)
owns working-copy scheduling and Compile / Apply / Save.
[Load preparation](../Pipeline/LoadPreparation.md) owns scene and PSO readiness.

### Results and diagnostics

`HasPendingCompilation` reports outstanding work independently of the installed
map. Every installed map covers the selected configuration. Use
`TryGetShaders` to select the pass and vertex factory. Apply and import wait for
compilation and check the installed map. Diagnostics describe the last attempt
and never control retries.

Diagnostics are borrowed until the next edit, request, result or release.
Game retains messages. Editor also records available expression node IDs,
function asset paths and output attribute GUIDs for navigation.
See [expression validation and publication](MaterialExpressionBuilding.md#validation-and-publication)
for location contracts.

### Cook and compatibility

Authored serialization stores typed expressions, links, and overrides under the
[material package version domains](../../ObjectSystem/Versioning.md#material-package-versions).
The version table and its linked declarations are the source of truth for
accepted authored versions. Stored overrides require a global name, unique
within their type. A GUID alone cannot address a value. Editor cooked replay
uses the admitted pass policy, including for default materials.
MIR lives only in memory. The
[material build revisions](../../../../Engine/Source/Runtime/Engine/Private/Materials/MaterialBuildVersion.h)
track compiler semantics and Slang generation in the builder identity, with a
separate adapter version for request and result changes. The compiler writes
these revisions and the current pass version directly into the authored
shader map key. Callers supply the target and configuration. ShaderBuild
provides the producer identity and source fingerprints. The Cook reader
checks the stored pass version before publishing a map.
The [material pass version](../../../../Engine/Source/Runtime/Engine/Public/Materials/MaterialShaderMap.h)
is shared by the compiler and Cook reader.
[`CurrentMaterialRenderLayoutVersion`](../../../../Engine/Source/Runtime/RenderCore/Public/Shader/MaterialShaderIdentity.h)
versions the render layout independently.
The packed render representation is transient. Cooked shader maps store
the ShaderMap ID. Rebuild packages when the
[cooked map schema](MaterialShaderStages.md) changes. The loader verifies the payload checksum, layout, required variants,
target, code and reflected bindings before publication.

Cook builds a Game shader map for each supported feature level and quality of a
base material or constant instance with declared, enabled local switches or base
property overrides that change the effective shader properties relative to its
immediate parent. The effective two-sided value controls culling and back-face
shading and contributes to shader map identity. A leaf that restores the root
value owns a resource and can reuse the root map when all shader inputs match.
A depth-only override shares the parent resource. An instance that inherits
its map stores no shader bytecode. Its render proxy resolves parameter values
and textures along the instance chain. Each map stores its identity, required
variants, a resource hash and binding layouts in the owning package. The shared
shader library deduplicates whole resource sets and individual binaries across
packages and configurations. Preparation keeps the resource metadata and a
reference to the compiled resource. Saving the owning export registers both
with the active library under the virtual package path.

The base material reports textures from its effective defaults as runtime
references during [Cook discovery](../../Assets/Build/Cooking.md#dependency-discovery-and-reuse).
This retains textures reached solely through functions while the authored
function packages remain transitive build inputs. The typed records on the
base store the selected defaults for Game.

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
Transfer verifies the envelope and reads each section’s resource hash.
At save time the library imports the referenced metadata and binaries directly, checking
the stage interfaces and code. Uniform and typed ShaderMap construction
remain on the runtime decode path.

Runtime lookup uses shader type, permutation ID
and vertex factory. Cook excludes editor passes such as HitProxy.
See [declared shader usages](MaterialShaderStages.md#declared-usages) for the
entry policy and [asset cooking](../../Assets/Build/Cooking.md) for package
publication.

For changes to cooked material data or runtime loading, export a fresh
corpus before starting either replay. Both processes use the same files.
Replay checks cooked materials without authored dependencies, including
failure and recovery when shader code is missing.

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

Creating an empty material leaves shader preparation unrequested. Shader-affecting changes to ordinary assets request replacement maps immediately.
The editor explicitly requests maps for transient preview materials. Explicit preparation, Cook and drawing all select the nearest
static permutation owner on a valid chain. A query gathers instances from the
leaf to the root, then applies property overrides from the root down. The
result includes the root, effective properties, canonical shader properties
and shader owner. Only the editor requests per-field source keys. A cutoff
set on an opaque parent still applies if a child enables masking.

A base material owns its program.
A declared, enabled switch override selects the instance even when the value
matches its parent. Equal effective inputs can reuse a shader map ID. Changes
to a parent switch masked by a local override leave the child's map intact.
A change to canonical shader properties also selects a local resource.
Depth-only and dynamic-parameter-only children share
the owner's resource and diagnostics for each configuration. They
keep their own proxies. A game-thread lookup returns only configurations
registered for preparation. Creating a proxy neither allocates a material
resource nor requests compilation.

Losing a permutation cancels its pending dependencies,
then detaches local resources. Queued updates and proxies retain the old
render installation until their reads finish. Reparenting uses the same
ID comparison as other structural edits. Broken chains
can report a local failure but cannot expose a previously accepted map.

- `MaterialInterface.h` exposes the asset API. The drawing interface resolves
  inheritance, selects a resource for the requested configuration, and exposes explicit shader preparation.
- Include `MaterialShared.h` when accessing the resource itself. `FMaterial`
  manages compilation and shader maps for one configuration. `FMaterialResource`
  links it to a weak asset owner. Compiler tasks use captured inputs.
- `FMaterialShaderMap` owns immutable stages, compilation output, and uniform
  expressions. The render thread receives maps in command order. Draws query
  the shaders they need independently of pending compilation.
- Proxy publication and PSO collection check the selected map against the
  interface's current canonical shader properties. A mismatch leaves the
  feature level unavailable and skips that PSO request. Surface draws use
  the default material until a compatible program is ready.
  Each proxy publishes one depth and sky policy for its installed maps.
  `FMaterialDrawPolicy::Apply` overlays these fields on compiled properties.
- Proxies sharing a shader owner query the same render resource table by scene
  feature level. Each proxy keeps its own draw policy, parameters and uniform
  caches. Render workers use the published state until the next ordered update.
  Asset detachment cancels preparation and drops game-thread state. Pending
  commands and retained proxies keep the resource and its last render-thread
  map alive. Final destruction runs on the render thread while it is active.
- Each proxy publishes base defaults or local overrides and a link to its
  parent's parameter data. Ancestors need no draw binding. On a cache miss,
  `FMaterialRenderProxy` resolves the installed map's inputs through this
  chain and evaluates its `FUniformExpressionSet` on the render thread.
  The resulting immutable record retains the packed bytes, counted texture
  references, sampler state and fallback policy.
- Renderer selects a pass and vertex factory, admits the required shader
  set, prepares the pipeline and binds the proxy's feature-level uniform cache.
  [Mesh draw inputs](../Scene/StaticMeshBatchPublication.md) retain the resource
  and proxy through parallel preparation. Reflection
  determines physical binding locations. Shader/vertex factory metadata
  determines the logical parameter policy. Renderer consumes compiled contracts
  without traversing authored graphs.

`FMaterialUpdateContext::Update` discovers the affected family once through a
[scoped query](MaterialQueries.md) and processes parents before children.
The explicit root participates even when its package is private. Graph,
function, domain and parent changes refresh bindings and invalidate dependent
programs. Instance transaction replay without a named property can restore
the parent and overrides together, so it follows the same path. Ordinary
value edits bypass this structural update, including binding repair,
shader preparation and component discovery.

Structural changes can rebuild primitive render state. Changing a component
slot or replacing its bound proxy requires that rebuild. A depth override or
reparenting can change a child's draw even if the old parent's PSO survives.

The game thread seeds the owner's table from compatible installed maps when
publishing a new configuration or canonical shader properties. After publication
only the render thread changes the slots and proxy membership. Installing or
clearing a map updates the matching slot in command order. A missing slot
selects surface fallback. Existing users see the first installation without
another proxy request. The owner invalidates its users' uniform caches locally. Installation
queues publication for users with scene references.

Structural edits and quality switches include immediate cache hits and
failures in the component PSO refresh for the entire batch. Explicit recompiles
group configurations by owner. The compiler combines reload hits and completed
maps in one delivery and groups resources requested by a multi-object wait.
Hosts without automatic PSO precaching skip component discovery.
An inactive quality can finish compilation without disturbing active draws.

The render thread withdraws cached draws before releasing borrowed uniform
buffers. The scene invalidates occlusion history when it updates static draw
lists for changed materials. Recorded draws keep their own references. See
[static mesh publication](../Scene/StaticMeshBatchPublication.md#static-command-relevance).

A scalar, vector or texture setter publishes its typed key and stored
value to the writer's proxy. Clearing one override erases that key.
Clearing all overrides replaces the local table. Game-thread reads follow
current parent values immediately. Existing descendant uniform caches may
retain earlier values until the editor commits the change.

After a batch of direct writes on a material or constant instance, call
`CommitParameterEdits()` once to invalidate existing descendant uniform
caches. Direct setters already updated the writer. Reflected edits publish
the writer's local table and defer descendant invalidation until commit.
Descendants keep their overrides and parent links. Evaluation reads the
current value through that chain. Dynamic instances have no children and
need no commit. Static switches follow the structural update path.

An explicit empty texture shadows its parent. Clearing the record restores
inheritance.
Parameter changes invalidate affected caches and queue publication for
scene users. CPU evaluation, including depth eligibility checks, never
requests GPU publication.

First use checks for cycles and creates missing ancestor proxies in
parent-first order. Structural publication replaces local data and parent links in
render command order. Declaration changes invalidate the program at the edit
boundary. Parameter rebinding and proxy publication use the accepted program
without rescanning its inputs against authored declarations.

Numeric and texture declarations have separate index spaces. The evaluating
proxy builds temporary inputs from its current map, visiting the nearest
matching local value first.
Mesh workers read only the published cache. Texture declarations
select a resource slot whose dimension belongs to the GPU layout. Sampler
source and fallback come from the resolved value. Collection members retain
their own GUID-based layout.

### Preshader evaluation

Editor MIR lowering builds `FUniformExpressionData` from the union of live
values across selected entries. Each interned numeric parameter occupies
the same position as its Preshader load. Each texture occupies its resource
slot. The generator reads packed ranges and texture slots by MIR value.
Only the runtime binding tables retain parameter names. Lowering allocates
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

Published versions share the admitted uniform program. CPU evaluation
can precede GPU readiness. Map reuse does not repeat program validation.

`MaterialRuntimeTests` exercises ordinary instance overrides, dependencies,
parameter collections and lighting math without starting ShaderBuild.
`MaterialResourceTests` starts ShaderBuild for dynamic instances, component
bindings and render resource publication.

`MaterialCompilerTests` compiles authored expressions to exercise concurrent
evaluation, arithmetic failure, texture rebinding and recovery after missing
inputs. Vulkan pixel readback checks numeric results.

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

Texture capacity follows the resource layout and device limits. Numeric
loads share the Preshader byte budget with up to 1,024 constants and the
instruction stream. Scratch holds at most 4,096 temporary float4 slots.
The 64 KiB envelope includes a 10-byte header, one byte per output slot,
four per load, 19 per constant and 18 per instruction. This bounds the
instruction count at 3,640 before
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

Ordinary parameter writes dirty uniform caches. Successful updates preserve
the current binding, cached draws and occlusion history. Finite inputs can
overflow during evaluation. On entry into failure the deferred drain withdraws
draws that borrow the last good buffer. On recovery it requests fresh commands.
Both transitions invalidate scene occlusion history and depth eligibility.
Repeated failures leave them unchanged.

The first reference in a scene requests publication for the proxy.
Removing the last scene reference cancels pending work. Post-process and
buffer visualization materials request publication during view collection.
These requests skip current caches. Each drain also checks the default
surface so fallback works before the first scene reference.

The render thread drains one entry per requested proxy before static mesh
addition and again after view collection. Hit-proxy preparation uses the
same producer. Each drain consumes its requests even when a map is missing.
New requests during publication remain queued for the next drain.

Each feature level's expression cache holds a counted `FRHIUniformBuffer`
reference directly. The material layout consists of constant bytes and
texture/sampler pairs. When both sizes match, the render thread updates
the existing multi-frame buffer so cached draws keep the same binding.
Use separate expression caches for simultaneous independent values.
A retained range keeps the binding alive and observes updates ordered
before its use.

Publish changes on the render thread through the immediate command list
outside render passes. Finish earlier recording readers before publishing.
Recording resolves texture and sampler members and retains those resources.
RHI replay selects the physical constant allocation in submission order.
Keep both observations in the same update interval. See
[uniform update ordering](../RHI/RHIResourceViewsAndTransfers.md).
Incompatible layouts and RHI teardown require a new binding. Validate the
current binding before admitting a cached command to a pass.

Mesh pass processors consume a complete `FMaterialDrawBinding`. PSO
collection applies the captured policy to the accepted game-thread map. The
[request manager](../Pipeline/LoadPreparation.md#material-requests) shares
work by resolved material resource, draw policy and request inputs.
Forward rendering honors the depth override. GBuffer, hit proxies, water
and shadow passes retain their pass-specific depth rules. Pass processors validate
layout and binding compatibility before publishing commands. Mesh and
post-process bindings read published ranges and address texture and sampler
table members by index. Frame-local passes share material and collection
ranges by effective binding within each view. Scene publication retains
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
the registered factory permutations for both qualities at each supported
feature level up to the device limit. Initialization fails if the
asset or map is unavailable. Shutdown releases the proxy and root.

A draw binding pairs the installed map with its effective policy and
uniform cache. Each mesh pass queries the shader types it needs. Missing
permutations can use the matching feature-level and quality default.
An instance can share its parent's map while retaining its own proxy.
Render workers only read published bindings. Uniform evaluation and
publication stay on the render thread. Rejected writes leave the
installed inputs intact. Incomplete numeric inputs or computed overflow
prevent binding until corrected.
Missing mesh proxies use the same default. Replacing a map invalidates
affected static draw lists.

Each deferred request is consumed once. Publication takes validated input.
Surface, expression cache and RenderCore uniform updates return no status.
A mismatched shader layout or invalid recording scope violates the contract.
The RHI owns allocation errors. Material and collection updates never queue
a retry in response to an upload.

Each feature level has its own `FUniformExpressionCache`. One immutable snapshot
holds the program, packed numeric bytes and texture bindings. The cache
tracks the evaluated ShaderMap weakly. Reuse requires the same live map
and unchanged inputs. One deferred request evaluates the installed feature levels.

Numeric edits, texture edits and texture refreshes discard the entire
snapshot. Evaluation runs the Preshader and binds textures together.
Depth checks can demand synchronous evaluation. A later deferred drain
can publish that result without evaluating it again.

Invalidation hides the published range from new draws. Retained draws
keep their references. New range acquisition checks the selected map,
CPU readiness and RHI publication together. Failed evaluation exposes
no partial result. Corrected inputs can retry. Only a successful uniform
update marks the result published. Structural changes discard the affected
cache and its reference to the uniform buffer after withdrawing cached
draws. Retained ranges hold their own RHI references.

The deferred drain uses one installed map for evaluation and publication
outside render passes. A current GPU binding needs no further work.
Evaluation failure prevents publication. A draw requiring the unavailable
uniform range is skipped.
An absent map is separate from invalid parameter data. Missing textures use
the declared white, black or flat-normal values. A resolved texture of the
wrong dimension uses the declared fallback for the field's texture type.
A reference still pointing to the device default also selects the typed
material default. Resident 2D and cube fields both retain the stable
texture reference. Recording resolves the current allocation once per
binding. On texture publication the game thread uses a [scoped lookup](MaterialQueries.md)
to deduplicate affected interfaces. Each initialized binding requests a
resource refresh after texture initialization. Changing the asset itself,
including package reload, also refreshes parameter bindings.
A full parameter refresh with a valid, unchanged program invalidates
the cache without reinstalling the program. A parameter refresh keeps the
logical Uniform buffer while evaluation succeeds.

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

A proxy registers for device teardown when evaluation retains a texture
or sampler or when deferred Uniform publication needs the resource.
Before RHI release, scenes must withdraw cached draws and detach all
references to the proxy. Proxy release cancels pending publication and
clears each level's evaluated values and RHI reference. A later scene
attachment or view submission can request publication again.

When GC clears hard references, [marking](../../ObjectSystem/GarbageCollection.md)
reports changed owners before sweep. Materials follow the existing parent
index to reachable descendants, including private graphs. Each affected
proxy refreshes its local data and invalidates its bindings. A surviving
override or external reference remains authoritative.
An empty texture value retains the field's dimension and fallback. This path
requires neither shader readiness on the render thread nor a prior draw.

GC and named replacement set `BeginDestroyed` before material destruction.
This closes game-thread acquisition and publication before compiler
callbacks. The material transfers its proxy and all bindings to one
ordered render command, or releases them locally when rendering is stopped.
Only the owner ends asset access. Retirement rejects later updates and
evaluation, drops borrowed parameters and cancels queued Uniform
work. It clears the evaluated layout even for CPU-only proxies and
detaches the installed material after resource release. A rebuilt mesh selects
its current slot or fallback. Post-process nodes resolve their weak owner
at submission. Named reconstruction can preserve the key and select the new
proxy. The submitting view supplies the feature level.

The material owns its proxy through `FMaterialRenderProxyOwner`.
`GetRenderProxy` returns a borrowed pointer.
Render commands borrow the proxy through ordered retirement. The render
thread owns feature-level cache updates and device
release. The game thread finishes structural collection before GC and
queues parameter changes before retirement. Rooted default bindings remain
valid through the ordered clear before unrooting. With rendering stopped,
shutdown clears the slots locally. Component removal waits for scene cache
readers and detaches the proxy before owner retirement. Recording must
finish before device release. Uninitialized proxies cancel pending Uniform
work directly. Initialized proxies cancel through `ReleaseRHI`. RenderCore's deferred
deletion keeps canceled entries safe during a detached Uniform drain.
Do not enqueue new work through an old address after ownership ends.

Captured mesh inputs and prepared descriptions retain the selected material
independently. Uniform resolution still needs a current proxy cache. A
resolved draw retains its Uniform range, including the texture and sampler
table, through recording. The RHI command list retains bound resources for
replay. Cached scene commands are withdrawn before the proxy releases its
device data. See [static mesh publication](../Scene/StaticMeshBatchPublication.md).

Each texture field publishes a stable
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

The cache marks the binding published after recording the RHI update.
A replacement map requires evaluation even if its layout identity matches. Draws retain the uniform range for ordered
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

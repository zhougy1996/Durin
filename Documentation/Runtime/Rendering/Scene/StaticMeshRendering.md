# Static Mesh Rendering

Summary: Define static-mesh render data, scene proxies, materials, draw preparation, and pass participation.

Modules: Engine, Renderer, RenderCore

Last reviewed: 2026-12-25

SplineMesh is a distinct primitive/deformation domain that borrows these
StaticMesh LOD resources and uses the same material/pass/LOD/lighting policy.

This document defines the implemented static-mesh render-resource ownership,
per-LOD lifecycle, vertex-factory boundary, and shader input contract.

Engine keeps one `DStaticMesh` contract while separating its implementation by
responsibility: `StaticMesh.cpp` owns lifecycle and publication,
`StaticMeshCook.cpp` owns authored/Cooked transitions,
`StaticMeshCollision.cpp` owns collision state, and `StaticMeshRenderResources.cpp` owns
vertex/index/RHI resource mechanics. These are implementation partitions, not
additional owners or forwarding layers.

Cook serializes the same schema-5 render value used by DDC into the lazy
`RenderData` BulkData field and BodySetup collision into `CollisionData`.
Cooked metadata load attaches both fields without range reads. Render and
physics publication independently lock, decode, validate, and transactionally
publish only the required field; cooked runtime has no authored or DDC fallback.

## Resource Ownership

`FStaticMeshRenderData` owns parallel per-LOD arrays. `LODResources` owns
geometry and CPU metadata; `LODVertexFactories` owns the vertex-fetch policy
that reads those buffers:

```text
FStaticMeshRenderData
  LODResources[LODIndex]       -> FStaticMeshLODResources
  LODVertexFactories[LODIndex] -> FStaticMeshVertexFactories
```

`FStaticMeshLODResources` owns `FStaticMeshVertexBuffers`,
`FRawStaticIndexBuffer`, `Sections`, `LocalBounds`, `ScreenSize`, `NumTexCoords`, and
`bHasColorVertexData`. It exposes no raw RHI references and no writable legacy
vector fields.

Each renderable LOD set owns one validated transition policy. `ScreenSize` is
finite and normalized to `[0, 1]`; values are strictly descending from LOD 0,
and the final LOD is exactly zero. The first threshold satisfying
`projectedSize >= ScreenSize` wins, so equality selects the higher-detail LOD.
Builders without authored values generate `2^-(LODIndex + 1)` and force the
final value to zero; a single-LOD mesh therefore uses `[0]`. Invalid policies
are rejected before render-data publication rather than clamped per view.
Engine validation returns `std::expected<void, FStaticMeshLODPolicyError>`, owning the failed LOD
index/count and current/previous thresholds, including NaN or signed zero. It has
no diagnostic-output overload. Prepared render publication returns
`std::expected<void, FStaticMeshBuildFailure>`, carrying a diagnostic stage and
bounded message for render validation or resource initialization failures. Collision
has independent readiness and cannot relabel successful render publication.
Failed preparation leaves the live product unchanged. Authored application
propagates the same failure; cooked loading retains its own residency result.

The UE-named buffer resources have these responsibilities:

| Type | Responsibility |
| --- | --- |
| `FPositionVertexBuffer` | Position CPU storage and vertex-buffer RHI allocation. |
| `FStaticMeshVertexBuffer` | Semantic aggregate of tangent-basis and texture-coordinate storage. |
| `FStaticMeshVertexBuffer::FTangentsVertexBuffer` | Independently bindable packed tangent-basis stream. |
| `FStaticMeshVertexBuffer::FTexcoordVertexBuffer` | Independently bindable texture-coordinate stream. |
| `FColorVertexBuffer` | Vertex-color CPU storage and RHI allocation. |
| `FStaticMeshVertexBuffers` | Aggregate of position, static-mesh attribute, and color buffers. |
| `FRawStaticIndexBuffer` | uint32 index storage and index-buffer RHI allocation. |
| `FVertexFactory` | RenderCore base for declaration lifetime and draw-facing streams. |
| `FLocalVertexFactory` | Local-space vertex-fetch policy, declaration, and shader module identity. |
| `FStaticMeshVertexFactories` | Per-LOD container of static-mesh vertex factories. |

## Per-LOD Lifecycle

Initialization is render-thread-only and follows a fixed order:

1. Validate every LOD's geometry, index ranges, sections, and material-slot
   references.
2. Initialize position, tangent, texcoord, color, then index buffers for every
   LOD.
3. Initialize each LOD's `FLocalVertexFactory` after its buffers are ready.
4. Publish a validated immutable per-LOD geometry record, as defined by the
   [frame preparation contract](../Pipeline/RendererFramePreparation.md#ownership-boundary).

Release runs in reverse order: all vertex factories first, then each LOD's
index buffer and vertex buffers; current geometry publications are withdrawn.
Prepared consumers retain their owned RHI inputs until retirement. Initialization
is idempotent, including the record ID of an unchanged ready LOD, and any partial
failure releases all resources already initialized so a later retry starts
clean.

Editor viewport picking uses the renderer's HitProxy pass and GPU readback.
Relevance selects persistent commands for eligible geometry. The processor
keeps the material and opacity mask bindings stable. The request owns the ID
uniforms and direct instance offsets through recording. An unmapped primitive
writes zero while still occluding geometry behind it.
LOD resources retain no dedicated CPU picking hierarchy. Collision acceleration
belongs to PhysicsCore geometry resources published through BodySetup. See
[Viewport Editing Architecture](../../../Editor/Architecture/LevelEditing/ViewportEditing.md)
for picking behavior.

`IsReadyForRendering()` requires the selected LOD's vertex buffers, index
buffer, and vertex factory to be ready and the same geometry validation to
pass. A populated RHI reference cannot make a malformed LOD renderable.

High-level replacement, proxy borrows, and destruction fences follow the
[asset lifecycle](#asset-lifecycle) below. The linked lifecycle plan preserves
historical implementation evidence.

## Asset Lifecycle

`DStaticMesh` uniquely owns its current `FStaticMeshRenderData`. Detached
builders own unpublished candidates, and synchronous replacement temporarily
owns the displaced render data in a local `std::unique_ptr`. No scene proxy,
vertex factory, render command, or material/thumbnail consumer owns concrete
render data.

`DStaticMesh::Build` and `BuildFromSource` finalize render data before publication
and retain the previous mesh on render failure. Publication clears old
derived collision and schedules independent collision work. Import follows this
same completion contract; collision failure does not roll back the new render state. Collision errors remain separate; status checks
never depend on diagnostic text.
`RenameMaterialSlot` returns `std::expected<void, FStaticMeshSlotRenameError>`, owning the rejected
name, index/count, conflicting slot index and object key. Failure changes no slot
or dirty state; same-name success is a no-op. Successful changes still update the
live render slot, notify compilation and dirty the package.

Blocking cooked CPU loading returns `std::expected<void, FCookedMeshLoadError>`.
The error contains a stable category and owned diagnostic text, so callers can
retain a failure across retry and asset retirement. The mesh separately retains
its last error for nonblocking observers. Synchronous and asynchronous updates
share detached decoding and GameThread publication. Cancelled or superseded
updates cannot publish; explicit blocking retries clear the previous failure.
See [cooked mesh residency](../../Assets/Packages/AssetDataLifecycle.md#cooked-mesh-runtime-residency)
for update ownership, scheduling and destruction.

Replacement follows one ordered protocol:

1. Build and CPU-validate a detached candidate.
2. Initialize the candidate and wait on its targeted fence before publication.
3. Remove component render state through
   `FStaticMeshRenderStateRecreateContext`.
4. Publish the candidate and release the local old render data in reverse
   child-resource order.
5. Wait on the targeted release fence before destroying old C++ storage.
6. Recreate component render state against the new current data.

Scene proxies retain only const, non-owning render-data borrows between
component render-state creation and removal. The renderer does not lazily
initialize StaticMesh resources during scene preparation; components request
asset initialization before proxy creation.

Simple runtime collision is separate from this render lifecycle.
`DStaticMesh::BodySetup` owns reusable authored geometry, while each colliding
component owns its own `FBodyInstance`; render visibility, proxy readiness, LOD
selection, and editor picking never enable collision or become its geometry
authority. See [Runtime Collision](../../Physics/Collision.md).

Scene registration and resource lifetime tests use the Vulkan rendering
fixture. The RHI is available before the render thread starts and remains
available until that thread stops. CPU-only asset tests can retire unpublished
mesh data without starting either subsystem.

For meshes that requested render resources, `BeginDestroy()` queues release
after ordered primitive removal and starts the
asset's one destruction fence. `IsReadyForFinishDestroy()` remains false until
that fence and the normal `DObject` lifecycle are complete; `FinishDestroy()`
then destroys the aggregate. Engine termination drains ordinary DObject and
render-command ownership while the asset keeps this same release contract鈥攏o
StaticMesh-specific shutdown registry or global render flush is required.

## Editor Thumbnail Contract

StaticMesh exposes nonblocking render-resource status, a nonzero resource
revision, and validated LOD 0 local bounds to the editor thumbnail provider.
Provider ownership, framing, material resolution, revision revalidation,
persistence, failure, and shutdown behavior are owned by
[Asset Thumbnails](../../../Editor/Architecture/Assets/AssetThumbnails.md).

## Vertex Streams and Declaration

`FLocalVertexFactory::FDataType` describes the four physical streams. The
declaration and stream indices are private to the factory; renderer call sites
do not reconstruct them.

| Stream | Data | Format | Stride | Attribute locations |
| --- | --- | --- | --- | --- |
| 0 | Position | `Float3` | 12 | 0 |
| 1 | Packed normal and tangent basis | `Short4N` x2 | 16 | 1, 2 |
| 2 | Four UV channels | `Float2` x4 | 32 | 3-6 |
| 3 | Vertex color | `UByte4N` | 4 | 7 |

Import generates missing normals and tangents deterministically. Each imported
node-mesh instance becomes a section with contiguous indices and a stable source
material slot; import does not automatically create source material assets.

Missing UV channels are zero-filled and missing colors are linear white,
materialized CPU-side before upload. The tangent stream stores normal and
tangent `xyz` plus handedness in `w`; the bitangent is reconstructed in the
shader as `cross(N, T) * sign`.

`FLocalVertexFactory::SetData()` validates matching vertex counts and stores
buffer references. `InitRHI()` builds the declaration from the data and binds
all four streams. `BindStreams()` binds the complete vertex-factory set,
`BindPositionStream()` binds stream 0 alone for position-only passes, and
`GetDeclaration()` supplies the PSO declaration.

The static-mesh renderer selects `FRawStaticIndexBuffer` independently with
`BindIndexBuffer` and uses the factory declaration and streams for every
static-mesh draw. It contains no static-mesh vertex declaration construction
and no hard-coded static-mesh stream selection.

## Shader Module Boundary

`StaticMeshBasePass.slang` imports `VertexFactory.LocalVertexFactory` and
`Lighting.PBRLighting`. The vertex factory module owns:

- `FLocalVertexFactoryInput`, the pass-facing vertex input structure;
- `FLocalVertexFactoryIntermediates`, pass-neutral decoded vertex data;
- `GetLocalVertexFactoryIntermediates()`, the decode entry function.

Decode helpers are module-internal. `StaticMeshBasePass.slang` retains geometry
transform, vertex entry points, and the material-resource-free opaque-shadow
fragment. A material's accepted generated module owns forward, GBuffer, and
masked-shadow fragment entry points and imports the same surface, specular-AA,
directional-shadow, forward-lighting, and PBR helpers. `Lighting.PBRLighting` owns the pass-independent
Cook-Torrance GGX direct-light and split-sum environment-light evaluations.
The direct GGX distribution relies on the canonical minimum perceptual
roughness of `0.045` for finite evaluation. This floor is local to the direct BRDF.
Flat surfaces with zero roughness can sample mip zero of the environment.
The distribution uses
`(1 - NoH^2) + NoH^2 * alpha^2` for its denominator term. It does not apply a
separate denominator floor that would reshape low-roughness highlights;
the shared surface material module instead derives a bounded normal variance
from screen derivatives of the final world-space shading normal and folds it
into effective perceptual roughness. Opaque and masked StaticMesh and SplineMesh
records publish that value through the existing
GBuffer roughness channel; retained Lit forward surfaces use the same value for
directional, local, and environment lighting. Unlit and shadow/depth-only
paths do not evaluate the filter. Authored roughness and material identities
remain unchanged, and the default-enabled per-view switch is a development A/B
seam rather than an editor or material setting.
Vulkan vertex fetch expands the normalized integer tangent and color streams to
floats before the vertex-factory module receives them.

`FLocalVertexFactory::GetShaderModuleName()` returns the stable import name
`VertexFactory.LocalVertexFactory`. The shader compiler links imported module
dependencies before code generation and fingerprints imported modules so a
change invalidates every dependent shader artifact.

### SplineMesh vertex deformation domain

Local and Spline bindings select distinct vertex factory types and shader-map
partitions. Pipeline identity includes the selected shaders, vertex declaration
and topology. Local/Spline labels remain available for diagnostics and ordering.
`FSplineMeshSceneProxy` supplies the
same selected LOD buffers, indices, declaration, sections, material proxies,
and world transform as StaticMesh plus one multi-frame deformation uniform.
There is no per-component position, tangent, UV, color, or index-buffer copy.

`VertexFactory.SplineMeshVertexFactory` translates the normalized CPU Hermite,
attribute interpolation, forward-axis mapping, frame fallback, roll, scale, and
offset equations. `StaticMeshBasePass.slang` selects it only for the Spline
domain; UV/color/material behavior, masked discard, tangent-space normal
mapping, winding, front face, Lit/Unlit behavior, prepared lights, and
environment lighting remain common. The proxy updates the uniform contents and bounds in FIFO order. Each
geometry record holds the actual RHI buffer. The proxy computes the front
face from the parity of the two starting scale signs. A zero endpoint or
sign crossing on either axis disables culling for the segment. A transition
between zero and crossing with the same front face can reuse the command.
Component PSO collection already requests both front faces. A deformation
edit only changes that request set when the cull policy changes.

Vulkan qualification renders opaque, masked, and translucent sections, checks
straight identity pixels against StaticMesh, and checks curved Spline shader
pixels against a StaticMesh built from CPU-deformed positions and tangent bases.
The two curved images are byte-identical on the qualified adapter.

## View-Local Base-Pass Preparation

`FSceneViewSettings` defaults to authored visibility plus conservative frustum
culling and automatic projected-size LOD selection. The explicit
`FrustumCullingDisabled` and `ForceLOD0` settings remain comparison and
diagnostic policies carried by the immutable submitted view; disabling frustum
culling never overrides an authored-hidden primitive.

`FitSceneViewToOutput` fits the view before classification. Each visibility
range owns whole 64-bit words. Every live primitive receives exactly one hidden, outside, inside,
intersecting, invalid-bounds fallback, invalid-view fallback, or
culling-disabled classification. Only typed visible family lists feed feature
preparation. Invalid bounds or frustum inputs stay conservatively visible and
increment their named fallback counters; finite fully outside bounds never
reach mesh command selection or a base-pass draw.

The selected LOD addresses the [published section ranges](StaticMeshBatchPublication.md#publication-boundary).
A section's geometry, factory and cached pass variants
are stable until invalidation. Shadow bias and current instance IDs remain view decisions.

The view owns visibility, LOD and pass decisions. The scene owns published
geometry until invalidation. Readers must retain resources or protect their
borrow through use. Each cascade selects from the same publication using its
own caster LOD. Frame construction accepts explicit build requests only.

Each `FViewInfo` owns its visibility and relevance maps. After publication,
`ComputeRelevance` selects commands for the chosen LOD into range-local pass
lists. The receiver merges those lists in packed range order. Only explicit
uncached meshes and dynamic providers need frame construction. Providers
requiring the render thread finish gathering there. Shadow packets select LOD
from their own projection and can include casters with no receiver relevance.

For each `FSceneView`, Renderer walks the visible mesh candidates and projects
their authoritative world-AABB corners into the fitted content viewport. It
supplies scalar projection/LOD policy through `FMeshCollectionContext`. Engine
providers select the first transition threshold satisfied by the normalized
diameter and validate readiness independently for the requested LOD. A missing requested LOD searches toward lower detail first,
then higher detail; invalid projection or bounds math conservatively requests
LOD 0. `FSceneViewSettings::Mode.LODMode` selects automatic behavior or the qualified
forced-LOD-0 comparison path without process-global state.

The view records requested and selected LOD in primitive relevance. A cached
mesh contributes a visible command to each eligible pass. Visibility selects
the uncached pass mask from published static relevance. Frame construction
reuses the material classification. Expanded rows receive individual scene
addresses. Dynamic batches select their pass mask once per batch.
Water shading and depth can share a source. Dynamic and uncached elements enter
`FMeshPassProcessor::AddMeshBatch` with their original batch and element mask. Workers read the batch proxy after
uniform publication. HitProxy and sky capture use the same pass setup and
instance ordering as the main view. Each draws available geometry, so missing
batches contribute neither picking depth nor sky radiance. Cache miss counts
are diagnostic and do not veto a capture. Invalid scene ownership, GPUScene
allocation or upload failures and render graph execution failures still
invalidate the affected work. Instance setup assigns ID offsets after ordering.
Recording borrows the final draws.
The pass set retains dynamic streams. Proxies and scenes own uniform buffers through recording.
Scene publication owns retained static streams.

Recording width follows the visible command count once setup has published
it. A pending pass exposes an upper bound, so every scheduled worker must
partition the final range after setup and finish even an empty sublist.
Logical draw feedback counts the original admitted sources. See
[command recording](../RHI/RHICommandExecution.md) for RDG pass ownership.

Mesh vertex factories read [GPUScene](GPUScene.md) records for view-independent
transforms, bounds, determinant parity and split high/low origins.
Pass set 0 contains camera/cascade
projection, translated view matrices, camera origin, viewport, and material
time. `Material.MeshUniforms` reconstructs translated primitive coordinates in
the shader by subtracting high origin parts before adding low parts. The
scene record has no `LocalToClip` matrix. Camera movement and cascade
selection therefore do not invalidate primitive uploads.

The render-thread `FMeshDrawCommand` cache retains command memory and borrowed
RHI binding values and persistent minimal pipeline states. Dynamic passes
intern their own states. Equivalent state from different tables can share
an instanced run and reuse a pipeline binding. Source wrappers can expire.

The [scene cache](GPUScene.md#cpu-dynamic-instancing) resolves each
primitive's source record to a pass-local direct draw or shared bucket.
Binding layout changes retire affected commands before replacing the
layout. Same-layout material
resource changes update the stable Uniform table. Numeric material updates reuse logical Uniform buffers; scene transforms patch
persistent scene records. Pass resources remain frame-local. The implementation and
required lifetime/recording boundaries are specified in
[Renderer Frame Preparation](../Pipeline/RendererFramePreparation.md#required-recording-and-invalidation-contracts).
Spline receivers and casters use the [static publication rules](StaticMeshBatchPublication.md#static-command-relevance).
Parameter collections can use cached
commands while their source buffers remain stable. Compatible Local opaque/masked commands can share cached state buckets and
consecutive CPU-instanced submissions; see [GPUScene dynamic instancing](GPUScene.md#cpu-dynamic-instancing).
Storage sharing leaves sorted translucent submissions separate. Staggered cascade
updates remain outside this contract.

Visibility counts a primitive once when it selects cached work or requests
frame-local construction, including primitives that use both paths. Selection
counts sections and triangles by base-pass bucket before shader selection.
Water depth and shading share one logical section. Dynamic builds count requests
per pass, including requests that emit no commands. Persistent command hits
and misses cover only cache lookups. Draw execution reports actual attempts,
successes and rejections separately. Renderer publishes a detailed snapshot
for each successfully submitted view when a telemetry sink is registered.

Receiver pass setup orders Opaque and Masked commands by base-pass bucket,
then state bucket and original input order. Grouping stays within each
base-pass bucket. Both passes use blending disabled, depth test `Less`,
and automatic depth writes enabled. Translucent executes last with straight-alpha
color factors `SrcAlpha`/`OneMinusSrcAlpha`, alpha factors
`One`/`OneMinusSrcAlpha`, and automatic depth writes disabled. Explicit Enabled
or Disabled depth-write policy overrides the blend-mode default.

Masked coverage uses the material graph's Opacity Mask output. The threshold
discards strictly lower values, so equality is covered. The graph selects the
sample and channel, including base-color alpha when wired by the import recipe.
One-sided materials cull back faces, two-sided materials cull none, and negative
local-to-world determinant parity changes the effective front face from
clockwise to counter-clockwise. Solid/Wireframe and Lit/Unlit remain orthogonal
pipeline/shader choices.

Translucent commands sort back to front within each view. The view selects
signed depth or squared distance. Projection mode uses depth for orthographic
views and distance for perspective views. The sort point is the transformed
section center when valid and the world bounds center otherwise. Primitive ID,
section ID and input order break ties. Intersecting geometry has no
per-triangle ordering guarantee.

## Material Binding Contract

A vertex factory registers parameter classes by shader frequency through
`TVertexFactoryParameterTraits`. During construction `FMeshMaterialShader`
asks the factory to bind its own draw fields from the parsed parameter map.
Common shader fields and factory fields use the same stage reflection.
Each set of offsets is relative to its own host structure.

For each batch element, `GetElementShaderBindings` dispatches through the
selected factory and frequency. Spline supplies its deformation buffer.
Local has no draw fields and consumes GPU Scene data through the pass.
The stream snapshot, material ranges, collections and pass slots have
separate owners. Selection retains the typed shaders. No extra binding object
is created on lookup. Shader replacement builds a new layout.

`ValidateStaticMeshMaterialOverrides` returns `std::expected<void, FStaticMeshMaterialOverrideError>`.
Slot-limit errors retain actual/maximum counts; incompatible-object errors own
the failing index, object path and type. Validation does not mutate overrides.
`FormatStaticMeshMaterialOverrideError` accepts the consumer name only at the
presentation boundary; both StaticMesh and SplineMesh components use this contract.

Each StaticMesh section carries one stable positional material-slot index and
resolves that slot's material proxy snapshot. Asset import preserves matched
indices, retains removed positions, appends new slots, and maps imported
sections explicitly. Component resolution at the same index is override, mesh
default, then the shared Engine `DefaultMaterial` proxy; no slot GUID or source
metadata crosses the render boundary. An empty slot is normal and emits no
warning. A missing proxy records a diagnostic and selects the default. The
snapshot carries an Engine-owned `FMaterialRenderRepresentation` and a
separate static shader/pipeline identity. The compiled material determines
the required uniform values, texture bindings and samplers.

Changing a slot's default material schedules [proxy recreation](SceneRepresentation.md#deferred-primitive-recreation)
only for registered mesh components that inherit the slot. The new proxy
resolves all slots together under the component's PSO policy. Spline
components retain their applied deformation, collision and pending edits.

The draw path does not perform parameter GUID or `FName` lookup and does not
read reflected material objects or legacy fixed material fields. Dynamic
uniform/resource bytes are not part of shader-map or pipeline cache keys, so
dynamic edits reuse the existing identity while static-property edits select
the corresponding cached shader/pipeline pair. The normalized program digest
is part of shader-map, pipeline, diagnostic, and draw-sort identity; identical
programs may reuse a candidate while distinct programs cannot alias. The effective pipeline key also
contains polygon, cull, front-face, depth, and color-blend values, so mirrored
winding, render mode, and every visible material policy select compatible PSOs.

StaticMesh and SplineMesh select a Local or Spline partition from the material
shader map. The pass chooses vertex and fragment types and permutation IDs
within it. A fragment-only request follows the same rule. The shader selection
retains both typed references and their owner. Different partitions can share
compiled code and device objects. [Pipeline preparation](../Materials/MaterialShaderStages.md#atomic-admission)
combines the selected layouts. Draws consume the retained bindings directly.
Texture resources use role-specific white, black, or flat-normal fallbacks;
environment irradiance, prefilter, and BRDF-LUT resources are shared by the
scene renderer and fall back together to black.

After selecting the family pipeline and geometry streams, mesh passes bind
selected GPUScene IDs and any factory-specific deformation uniforms.
The shared executor
preserves pipeline/vertex-before-fragment ordering; pass-local overrides select
direct, ordered CPU-instanced or indirect arguments:
opaque shadow takes the zero-material fast path, masked shadow binds only the
canonical role-7 packet, and forward binds the complete surface packet.
GBuffer uses the same Local geometry shader and scene bindings for direct and
indirect rendering, with its own fragment/attachment contract. Scene-ID bindings
and graph-local arguments never become persistent cached geometry state.
`FMeshDrawCommandOverrideArgs` supplies graph-local resources/ranges at submission;
`FMeshDrawCommandSceneArgs` lowers them without temporary command/binding copies.
CPU-instance ID buffer selection likewise belongs to the visible entry. Renderer entry points assert the
render thread, owning render-pass state, and prepared phase symmetrically.

Invalid publications use the complete default material. Without a usable
map the pass emits no command. A scene tracks its default proxy so a change
retires cached commands even when a component lists only authored slots.
Shadow commands retain the source culling and winding when sharing default
shaders. Spline deformation stays in the spline factory partition.

## Source and Payload Compatibility

StaticMesh builds publish a complete detached render and collision products
on the owner thread. Render consumers retain the accepted mesh until publication;
bounds queries and scene preparation do not finish authored work. Source ownership,
payload validation, cancellation, and schema compatibility are defined in
[Static mesh source and building](../../Assets/Families/StaticMeshBuilding.md).

## Related Documentation

- [Material System](../Materials/MaterialSystem.md)
- [Shader Cache](../Shaders/ShaderCache.md)
- [Viewport Rendering](../Pipeline/ViewportRendering.md)
- [Static Mesh Render-Data Lifecycle Plan](../../../Plans/Archive/2026-08/StaticMeshRenderDataLifecycle.md)
- [Static Mesh LOD Resources Refactor Plan](../../../Plans/Archive/2026-08/StaticMeshLODResourcesRefactor.md)

## Related Code

- `Engine/Source/Runtime/Engine/Public/StaticMesh/StaticMeshResources.h`
- `Engine/Source/Runtime/Engine/Public/StaticMesh/LocalVertexFactory.h`
- `Engine/Source/Runtime/Engine/Private/StaticMesh/LocalVertexFactory.cpp`
- `Engine/Source/Runtime/Engine/Private/StaticMesh/StaticMesh.cpp`
- `Engine/Source/Runtime/RenderCore/Public/VertexFactory.h`
- `Engine/Source/Runtime/RenderCore/Public/RenderResource.h`
- `Engine/Source/Runtime/Renderer/Private/Renderers/StaticMeshRenderer.cpp`
- `Engine/Shaders/Slang/StaticMeshBasePass.slang`
- `Engine/Shaders/Slang/Lighting/PBRLighting.slang`
- `Engine/Shaders/Slang/VertexFactory/LocalVertexFactory.slang`

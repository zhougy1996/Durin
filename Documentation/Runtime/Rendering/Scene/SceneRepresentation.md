# Renderer Scene Representation

Summary: Define engine-to-renderer scene publication, proxies, infos, mutation, and frame visibility.

Modules: Engine, RenderCore, Renderer

Last reviewed: 2026-12-29

Durin represents renderable world residents with Engine-created SceneProxy
values and Renderer-owned scene entries. Components call only the public
component-level `FSceneInterface::Add*`/`Remove*` operations; the render thread never
retains or reads the originating component, actor, reflected asset, or other
game-thread object. The concrete `FScene` declaration and its proxy-mutation
seam are Renderer-private.

## Ownership Model

Creating a concrete `FScene` requires an active RHI. Keep the device alive
until queued scene deletion has completed. Scene submission reads capabilities
from that device. CPU asset processing and mock `FSceneInterface` endpoints
can run without a device.

Scene tests that register components use `FRenderSceneHarness` to host a game
world. Material and static mesh preview tests use `FPreviewSceneHarness` to
start the renderer and observe the editor preview worlds owned by the tools.
The asset scene suite finishes compilation and collects standalone assets
before releasing the device.
GPUScene and viewport recording tests install their own RHI implementations.

A [rendered World](../../World/WorldSubsystems.md) owns its scene handle.
Cleanup clears the reverse link and calls `Release()` once on the game
thread. The active count falls when release is queued. The render thread
clears scene resources and proxies before the handle's queued deletion runs.
A render fence after deletion covers those commands. GPU retirement also
requires backend completion and deferred resource processing.

| Family | Detached proxy | Renderer scene entry |
| --- | --- | --- |
| Primitive | `FPrimitiveSceneProxy`, specialized by `FStaticMeshSceneProxy` and its ISM and Spline subclasses | `FPrimitiveSceneInfo` in one authoritative generic primitive list |
| Light | `FLightSceneProxy`, specialized by directional, point, and spot proxies | `FLightSceneInfo` with authoritative typed family views |
| Volumetric cloud | `FVolumetricCloudSceneProxy` | `FVolumetricCloudSceneInfo` |

The game thread passes the registered component to `FScene` for proxy creation.
The component retains a non-owning publication token. A null proxy leaves it
unpublished. Primitive updates use the component ID to find the current proxy.

The game thread creates the primitive proxy and its owning
`FPrimitiveSceneInfo` together. The render command takes ownership, applies
the initial transform, binds borrowed assets and creates proxy resources.
On removal the renderer drops cached draws and borrowed asset references and
calls the proxy's resource destruction hook. The scene info can still occupy a
packed slot until the next scene update.

Frame build requests borrow scene info and view relevance through pass construction.
Unpublished inputs use dynamic collector records. Scene storage stays stable
while visibility and shadow workers read primitive and batch data. Scene
release clears candidate membership before its owning map. Light typed views
retain their existing ownership rules. StaticMesh render data remains a non-owning borrow
bounded by the component render-state and asset-release fence protocol.
SplineMesh retains copied normalized deformation values and bounds while
borrowing the source StaticMesh render data under the same retirement fence. Material proxies retain counted references.

## Deferred primitive recreation

A registered primitive marks its proxy dirty when a material slot or render
participation changes. The owning World queues the component once until
`SendAllEndOfFrameUpdates()`. Publication recreates dirty proxies before
sending instance changes. Rebuilding an ISM consumes the current rows and
cancels their queued patches. Destroying the render state, including during
unregistration, cancels pending recreation.

[Reference elimination](../../ObjectSystem/GarbageCollection.md) can clear
a component override or a mesh default without calling a setter. The World
listener marks attached components dirty, including users of a changed
mesh. Compatible overwrite preserves the address, so it checks current
component assignments before the old object begins destruction.

Before the first asset release, Worlds detach already dirty proxies and
leave their components queued for recreation. This covers a material
change followed immediately by collection. Dying primitives detach without
recreation regardless of sweep order. The normal publication boundary
then rebuilds surviving components from current overrides and mesh defaults.
This split keeps proxy creation outside GC and named reconstruction.

Creation checks PSO readiness against the final slots. GameThread tasks
resume withheld proxies after required compilation. A queued structural update
takes precedence and rebuilds from current bindings. Mesh source changes and render data replacement use
explicit lifecycle calls so old proxies cannot outlive borrowed geometry.
Transform and visibility updates retain their independent commands.

## Deferred instance publication

Each World keeps one non-owning set of dirty ISM components on the game
thread. The first change schedules the registered component. Unregistering
cancels membership before detaching. Proxy creation consumes current authored
rows and cancels pending changes. Components without a scene only update
their authored data.

Before queuing a reader, resolve the target scene's `GetWorld()` on the game
thread and call `DWorld::SendAllEndOfFrameUpdates()` if it has an owner.
This works independently of the editor's active World. View family submission,
sky lighting and picking already do this. Direct render-thread captures and
proxy inspections must publish on the game thread first.
Publication queues [owned changes](../Materials/MaterialCustomData.md#stable-staticmesh-instances)
and returns without waiting. A later edit belongs to the next publication,
even within the same frame.

`FlushRenderingCommands()` waits for submitted work. It neither publishes
component edits nor changes the order of previously queued reads. To inspect
a proxy synchronously, publish, enqueue the read, then wait. GPU upload still
occurs at the next GPUScene update.

## Proxy and SceneInfo Responsibilities

SceneInfo also registers persistent Primitive/Instance allocations with its
scene-owned GPUScene. Storage, source snapshots, dirty updates and GPU-safe slot
retirement follow [Persistent GPU scene storage](GPUScene.md). Built-in Local/Spline mesh shaders read these records through validated scene
IDs. Transform, bounds, custom-data and published instance changes request
ordered updates even when offscreen. Removing membership retires ranges behind
the terminal completion of every using graph; CPU handle generations alone do
not authorize reuse of IDs already recorded on the GPU.

`FPrimitiveSceneInfo` owns stable identity, primitive kind,
visibility, transform, local bounds, derived world bounds, and generic primitive
membership. Kind is diagnostic and does not gate mesh-pass admission.
The static mesh family shares render-data registration, material slots and
LOD selection. ISM supplies instance buffers. Spline supplies deformation
bindings. `GetSplineMeshProxy` remains for dynamic mutation and diagnostics.
World bounds are rebuilt from the eight local AABB
corners whenever a finite transform is attached or updated; an invalid local
box remains invalid and is not used for culling. SplineMesh dynamic updates transfer owned deformation values on GameThread
in the same FIFO command stream as proxy add/remove. Each valid update changes
the normalized parameters and local/world bounds together, marks GPUScene
bounds dirty and advances the occlusion revision. Invalid parameters, invalid
bounds and updates without membership leave the previous state intact. Updates are
not detached results and must not be retained for asynchronous replay.

`FLightSceneInfo` owns explicit family, conservative local influence bounds,
and a dense scene index that can change on swap removal. `FLightSceneProxyDesc` copies the stable light identity;
directional, point, and spot proxies own copied family values.
`DLightComponent` centralizes registration,
visibility, transform, authored-property, and retirement publication; the
renderer never calls a component getter. Bounded per-view selection and the
shared GPU contract are defined by [Forward Lighting](../Features/ForwardLighting.md).

Authored sky meshes publish through the primitive list. A surface material
marked `Is Sky` routes its mesh section to the sky pass.

## Ordering and Typed Access

Ordinary scene mutation has one game-thread producer and uses FIFO
render-command order. Light and VolumetricCloud registries key membership by
the exact proxy pointer.
Rebuild submits Remove for the old token
before Add for the newly constructed proxy, so immediate Add/Remove and repeated
dirty rebuilds need no tombstone or universal publication revision. Work that
has an independently ordered boundary retains a feature-specific generation;
the cloud proxy carries a unique immutable history key for temporal invalidation.

Renderer-private `FScene` uses `FLightSceneRegistry` and
`FVolumetricCloudSceneRegistry` for family-specific membership and selection.

## Primitive scene updates

`FScenePrimitiveUpdates` collects additions, deletions and transforms by
`FPrimitiveSceneInfo`. Rebuilding a proxy creates a separate entry under the
same component ID. The delete command owns the old scene info through the
update. Systems walking packed arrays before publication can check the queue
for pending deletions even after the renderer has released asset references.

`FScene::Update` waits for outstanding
[static command publication](StaticMeshBatchPublication.md#publication-boundary)
before changing membership. `ApplySceneUpdates` removes old members, applies
the latest transform to surviving proxies, adds new members and applies
pending level visibility before refreshing GPUScene CPU data. A proxy created
and removed between updates skips scene attachment. Scene shutdown drains
both kinds of updates through this same path.

For [levels requiring full visibility](../../World/LevelSystem.md#incremental-streaming-work),
Engine supplies a runtime `FObjectKey` and the current level visibility
when creating each scene info. A null key leaves the level input enabled.
`FScene` indexes attached scene infos by this key. The reverse index stays
valid independently of packed slots, component IDs and persistent GPUScene indices.
Removal repairs the swapped member's index and drops empty entries.

`FSceneInterface::UpdateLevelVisibility` supplies the desired visibility
for one runtime instance. The render thread keeps the last value per key
between publications, applies it to final membership including replacements,
then clears the pending values. This also runs for level-only updates.
Each publication, including picking and environment capture, can observe a
different transition within one frame. `FPrimitiveSceneInfo` combines
primitive and level visibility. A change to the result refreshes compact
flags and invalidates occlusion history.

The scene info owns one compact array of command indices for all retained
sections. Relevance masks and base offsets become readable together with
the commands. Removal retires these indices before another owner can reuse
the slot.

Visibility indexes bounds, compact flags and scene infos by the same packed
slot. Swap removal changes that slot for the moved primitive. Rebuild each
view's maps from the published arrays and match persistent feedback by
component ID. Range workers may use the arrays until family collection drains
their tasks, including on an aborted submission.

View families, sky capture and scene picking apply pending changes before
collection. A render-command fence alone does not publish packed membership.

## Scene consumers

Light visibility and sorting share a scene light array.
The renderer identifies each light type through its scene info. Render-thread selection, counts, and SceneInfo
access remain concrete `FScene` operations and are not part of the publication
interface. Each visibility result owns separate static and spline geometry
statistics. Cached sections contribute during relevance selection. A primitive
that also needs a frame build counts once with its build request. Each
section contributes its instance-weighted triangles once across passes.

A mesh proxy receives its complete material list at creation. Slot assignment
uses [deferred recreation](#deferred-primitive-recreation). Reload discovers
[affected users](../Materials/MaterialQueries.md#component-queries) before
reference replacement and recreates direct users of replaced material
proxies after commit. Changes within a surviving material proxy, including
shader delivery, reparenting and quality selection, keep the same primitive.
[Automatic PSO refresh](../Pipeline/LoadPreparation.md#automatic-component-collection-and-proxy-publication)
can also resume a component that is still waiting for its first proxy.

Scene attachment and batch republication snapshot main-pass and shadow
intent from the proxy and record whether it published static batches.
These flags follow the packed bounds through swap removal. Visibility
updates change the visible bit independently. Main views, hit proxies and
sky capture reject hidden members before frustum classification. Directional
shadow gathering checks the same bit and requires shadow participation,
including for primitives excluded from the main pass. Occlusion eligibility
is populated separately when history is requested.

The family populates occlusion eligibility and depth stability before
dispatch because these bits share storage with flags read by frustum tasks.
Main-pass participation controls potential depth contribution independently
of shadow eligibility. Classification borrows
stable packed bounds and flags until all readers finish. Multiple views
or at least 1,024 primitives allow up to eight tasks per view with whole-word
ownership. Smaller single views and scheduler-off views classify inline.
See [frame preparation](../Pipeline/RendererFramePreparation.md) for
the view maps, ordered candidate gathering and retry contract.
Candidate and diagnostic pointers still borrow scene storage and must be consumed
before mutation. This is not permission to mutate the scene concurrently.

## Sky Meshes

A view draws the visible sky mesh sections in its scene. To render a separate
cube background for a capture, place a sky mesh in the capture scene and assign
a sky material instance. The mesh supplies the transform and the material
supplies the texture, tint and intensity. See [Sky Rendering](../../Assets/Families/CubeTextures.md#sky-rendering).

## Editor Hit Proxies

The render-thread scene supplies visibility and mesh batches to the
on-demand Hit Proxy pass. `FHitProxyRenderRequest` carries request-local numeric
IDs and detached overlay triangles. Scene membership owns the primitive
reference until detach. The visible source supplies the component ID even
when several primitives share one command. ISM rows share a component token.
The editor retains weak Actor/component references for each map and checks
registration, level, visibility, selectability and component ID on the game
thread before accepting a readback.
The viewport owns reuse and invalidation. See the
[semantic picking contract](../../../Editor/Architecture/LevelEditing/ViewportEditing.md#semantic-picking-contract).

## Failure and Thread Contracts

- A null primitive proxy is a valid result. Render commands require a running
  queue and capture data independent of game-thread object lifetimes.
- Components assign their proxy token only after Add admission and clear it
  only after Remove admission. They never dereference an accepted proxy token.
- Render-thread queries and SceneInfo mutation assert rendering-thread ownership.
- Typed SceneInfo access asserts that the explicit primitive kind matches the
  requested proxy family.
- Asset-release fences protect borrowed resources independently of packed
  membership. A pending deletion can still have a packed index.
- `FScene` follows `Active -> Releasing -> Released`. `Release()` is a required,
  one-shot game-thread operation that queues Registry clearing. `FScenePtr`
  deletion is queued behind that command, occurs only on the render thread,
  and requires empty Registries. Engine and preview owners first detach their
  World/components, then call `Release()`, then reset the pointer. Renderer
  shutdown rejects active owners and verifies that all allocated scenes have
  been deleted after its final flush.

## Related Documentation

- [Renderer Frame Preparation and Render Graph Execution](../Pipeline/RendererFramePreparation.md)
- [Viewport Rendering](../Pipeline/ViewportRendering.md)
- [Static Mesh Rendering](StaticMeshRendering.md)
- [Cube Textures](../../Assets/Families/CubeTextures.md)
- [Asset Thumbnails](../../../Editor/Architecture/Assets/AssetThumbnails.md)
- [RHI Command Execution](../RHI/RHICommandExecution.md)
- [Rendering Capability Expansion Roadmap](../../../Roadmaps/Archive/2026-08/RenderingCapabilityExpansion.md)

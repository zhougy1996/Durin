# Load Preparation

Summary: Define ownership, readiness and invalidation for material programs, draw-time resource resolution and component PSO precaching.

Modules: Engine, RenderCore, Renderer, DurinEd, LevelEditor

Last reviewed: 2026-12-30

## Object and program readiness

Asset completion means object readiness, not completed Shader/PSO work. Cooked
materials request `CacheResourceShadersForRendering` in PostLoad.
The nearest shader permutation owner supplies the resource for the requested
backend, feature level and quality. Program getters neither submit work nor
wait. Cooked preparation admits existing shader data. Game cannot compile
missing stages. Stale owner, content or configuration results cannot publish.
Full program validation happens at admission, not again for each draw or cascade.
See [material program lifecycle](../Materials/MaterialSystem.md).

Mesh components request residency on registration. Cooked textures use their
normal asynchronous cache/upload path and stable texture reference; offline
callers use `FinishCachePlatformData`. See the
[texture cache contract](../../Assets/Families/TextureSystem.md#derived-platform-data).

MapChange neither scans component PSOs nor renders a candidate offscreen view.
Components own proxy readiness. The viewport submits the committed scene for drawing.
Startup keeps its generation-scoped output/presentation gates. Shader or PSO
failure remains with its resource owner rather than changing asset-load success.

## Scene resource readiness

The viewport submits one view family. After layout validation the renderer
collects visible primitives and resolves resources for the selected passes.
A missing resource can withhold an individual draw or disable an optional
feature. The family result reports the outcome of that submission. No viewport
request tracks readiness across frames.

Native Shaders are created lazily by `FShaderMapResource`. Component precaching uses
`PipelineStateCache::Precache*PipelineState`; required draw acquisition uses
`GetAndOrCreate*PipelineState` with a command list. Renderer payloads retain cached
`FGraphicsPipelineStateRef` / `FComputePipelineStateRef` before native completion.
Drawing records the handle, boosts pending demand and attaches its execution
dependency. The RHI executor gates replay at closed command scopes. There is no
general frame quota or render-thread compile wait. See
[RHI command execution](../RHI/RHICommandExecution.md) and
[resource recovery](RendererResourceRecovery.md).

The shader compiling manager handles authored requests. Startup and tools
may compile synchronously off the render thread. A preview or scene using a
different feature level must prepare its materials before submission. Drawing
and thumbnail capture consume installed maps without starting compilation.
See [shader cache and delivery](../Shaders/ShaderCache.md).

## Activation and uncovered work

Tests that need a stable capture can call `Durin::Tests::WarmupView` with a
disposable view family and retry pending CPU resources within a bounded loop.
Warmup records a real draw, including GPUScene uploads. It clears the view state
IDs to preserve the measured views' temporal histories. Attach readbacks and
timing observers to the measured draw only.

Scene thumbnail renderers wait for preview mesh and material resources before
submitting a regular view family. They check the preview proxy and actual
material content independently of PSO outcomes. Once an image
renderer has submitted valid drawing and readback, native PSO dependencies belong
to that submission; a Pending observation must not restart capture. Missing CPU
resources or an absent output can still defer submission.

## Screen pass preparation

`TryPrepareScreenPass` checks shared geometry and resident global shader
stages before a feature offers a draw. The feature selects its fallback if
preparation fails. Material draws retain the selected native shader pair.
Optional warmup uses `GetPrecacheInitializer` with the expected target format,
load action and sample count. [Recording](RenderGraph.md#screen-draws) uses
the same shader and fixed-function state and takes the attachment layout
from the active raster scope. Warmup status does not gate a required draw.

## Material and component PSO requests

### Renderer preparation configuration

`GetSceneRenderPreparationConfig(FeatureLevel)` returns the Renderer-owned
`FSceneRenderPreparationConfig`: scene FeatureLevel, supported routes, captured
device capabilities and configuration version. FeatureLevel selects material
programs; it does not force a render path. Collectors and view planning consume
the same snapshot.

`SetPreparationSettings` publishes on GameThread and applies through ordered
render commands. Equal settings preserve the version. Changed settings make old
requests non-current and retire obsolete collection work and view
history. Newly admitted requests collect immediately with the game-thread
configuration, even while an earlier render command uses the previous one.
Configuration identity governs coverage; equal native PSOs can still share the
device cache across policy changes.

### Material requests

Engine owns one `FMaterialPSORequestManager`. Renderer opens it with its
initial nonzero configuration version and closes it before RHI shutdown.
`DMaterialInterface::PrecachePSOs` reads the host Renderer's preparation
configuration once per material submission and calls the Engine manager
directly for each Vertex Factory. On a cache miss the manager calls
`FMaterialShaderMap::CollectPSOPrecacheData` on the accepted game-thread map.
Components select the scene feature level and global material quality.
Preparing another shader quality does not select it for component PSO requests.
Without a host Renderer or a supported configuration the call returns no
events and leaves existing request IDs intact.

The material keeps the accepted resource alive through
collection and submission. It appends unique nonzero IDs and returns the
compile events collected during submission. A shared pending request
contributes its outstanding RHI compile events. Skipped inputs and settled cache hits
contribute no event. IDs and events need not have matching indices.
Skip unavailable programs, unsupported factories and unavailable backends
independently. Earlier contributions remain valid.
Include `PSOPrecache.h` for initializer and parameter values and
`PSOPrecacheMaterial.h` for request admission and collectors.

The game thread admits work through `FMaterialPSORequestManager` using the
resolved material resource, effective depth-write and sky policy, feature
level, Vertex Factory data, participation, shader generation and Renderer
configuration. `FMaterialPSOPrecacheParams::FromMaterial` captures policy
from the drawing interface. Collectors use `GetDrawProperties()` for pass
decisions and the accepted map for shader selection. Zero means the input was
skipped. Equal keys share a numeric `FMaterialPSOPrecacheRequestID`, priority
and completion state. Dropping component IDs
preserves pending compilation and completed coverage. Each material registers
only IDs. The manager indexes live entries by key and ID. IDs increase
across clears. A missing ID, changed shader generation or obsolete configuration
invalidates the request. Native compilation owns its RHI inputs and never
pins the material.

Clearing or replacing the accepted program or detaching its resource
unlinks that resource's requests. A depth or sky edit selects a different
request key. Other instances can still reuse the previous key. Retirement
releases acquisitions immediately. Components already waiting on RHI tasks keep
those dependencies until publication. Structural edits refresh automatic PSO requests for the affected family.
Shader delivery refreshes requests for components using changed active
permutations. Both preserve attached scene proxies. Inactive quality delivery
leaves current component requests alone.
Numeric edits and unchanged publication preserve the requests.
The previous parent's requests remain available to other users.

For each new request the manager registers shared work before calling collectors
on the game thread. The accepted game-thread map and effective properties
suffice even when no proxy exists or an older map is installed for drawing.
The requesting interface supplies its effective draw policy. Parameter-only
children can share the owner's PSO request. A different depth policy selects
a separate request while retaining the same shader resource.
Collection needs no Scene, live vertex buffer or draw submission.
[Mesh pass selection](../Materials/MaterialShaderStages.md#atomic-admission)
is shared with drawing.

The shader map enumerates registered `IPSOCollector` factories. Each pass
appends owned `FPSOPrecacheData` descriptions through a void interface.
An inapplicable pass or unavailable shader contributes nothing. A mesh pass
logs declaration or pipeline layout failures locally. Other passes continue
and previously appended descriptions remain valid. The shader map calls
each available collector once and returns the array as appended.

Renderer registers collectors once at module startup. Each shading path has
64 slots assigned in order. During collection the registry is read-only and
readers take no locks. Registration
and removal must be serialized with each other and with all readers. Stop
using factories and their instances before module removal. Unregistration
clears the slot without reusing its index or shrinking the enumeration range.
Tests use the same static registration lifetime.

Renderer uses `TRegisterMeshPassProcessor` for passes that precache PSOs.
It registers the Engine collector first, then stores the allocated index
in the Renderer pass entry. Draw and precache requests create independent
processors through that entry and share its index regardless of validation
settings. The collector factory takes no arguments. Feature level comes
from the material request during collection. Standalone collectors can
register with Engine without a mesh pass.

`FPSOPrecacheVertexFactoryData` resolves and validates the default vertex
elements once at construction. Mesh material slots, the request key and
mesh passes use the same canonical CPU layout. A missing layout skips the
request. Manual vertex fetch can use an explicit empty layout. Reduced
streams come from the factory on demand, even with a custom default layout.
Local/Spline fixed layouts share the drawing layout provider. Custom layouts
must match the draw. Each graphics description retains its RHI shaders and
vertex declaration through submission. HitProxy registers only a draw
processor. Picking creates its pipeline on demand.

Collectors run outside the manager lock. Before submission the manager
looks up the original request ID and checks shader generation and configuration
under the lock shared with Renderer invalidation. A late result cannot
restore retired work.
Shader reload advances the shader generation. Renderer shutdown closes
admission and retires all remaining requests.

`SubmitMaterialPSOs` in Engine submits graphics and compute descriptions
in two passes, required first. Validation uses original description indices.
Each required admission uses the higher of description and caller priority.
Optional work always uses Low and contributes no wait. Skip invalid
descriptions. A failed native attempt ends only its own wait. Empty required
coverage completes inline. Synchronous collection creates no task. Each
distinct pending required compile contributes its RHI publication task
directly. Callers use those tasks for readiness.
Repeated acquisitions of the same task still count separately for retention.
The manager drops settled results when revisiting a request. Later priority
increases promote only pending work.

Descriptions default to `Uncached`. Only required material descriptions
honor `EPSOPrecacheInMemoryMode::Cached`. Optional work and
standalone `PrecachePSO` warmups always use `Uncached`. Standalone callers
receive an observation or an empty result on rejection.

The manager records every acquired reference, including duplicate IDs, under
the [RHI retention rules](RendererResourceRecovery.md#pipeline-cache-and-binding).
A required cached upgrade can replace an earlier
observation under the same ID. Rejoining a material request adds no references.
Keep every acquired reference until material replacement, destruction,
invalidation or manager close, including references to failed attempts.
Native outcomes and validation retain failure evidence. A draw may join
work in flight or acquire a fresh pipeline after failed warming. Required
draw failures still follow the RHI execution contract.

The manager lock serializes submission, retirement and changes to
the material's ID list. The game thread retires requests before giving up
the asset's resource reference, so render-thread invalidation can remove
registrations under that same lock. RHI release only updates counts and
queues cleanup. Release all affected IDs before unlocking. Asset destruction silently drains its own registrations.
Proxies and queued updates can defer final resource deletion to the render
thread. The destructor checks that the registration list is empty.

Material request IDs and pipeline cache identities have no
artificial admission quotas. The device queue retains ordinary backpressure
and serialized native compilation. Readiness comes from the shared task.
A successful precache records preparation without guaranteeing permanent
native residency. Drawing acquires a separate
[runtime state](RendererResourceRecovery.md#pipeline-cache-and-binding) and records
execution dependencies even after native cache eviction.

The build switches `PSO_PRECACHING_VALIDATE` and `MESH_DRAW_COMMAND_DEBUG_DATA`
are independent. Both default to enabled in Debug and Release and disabled in
Shipping. Overrides must be consistent across the target. Precache collection
and pipeline binding remain available in every configuration.

`MESH_DRAW_COMMAND_DEBUG_DATA` adds the collector index and vertex factory type
to mesh commands. With `PSO_PRECACHING_VALIDATE`, each collector can record
its index and vertex factory type on the descriptions it produces. Unknown
sources retain `INDEX_NONE` or a null factory. Both fields are compiled out
of `FPSOPrecacheData` when validation is disabled.
Without command debug data, validation records uses with `INDEX_NONE`
and a null factory. Covered identities still use their collection metadata.
Uncovered draws without a collector are counted as untracked.

When validation is active, collection registers all descriptions before
submission. Unsubmitted descriptions withdraw their coverage. Shared
outcome observations outlive their observer without retaining native resources.
`Check` is read-only. `RecordUse` counts submitted draws once per full identity.
Invalidation clears capture identities. Validation never controls readiness or
adds a scheduling budget.

Draw preparation, command ownership, pass registration and cache invalidation
follow [renderer frame preparation](RendererFramePreparation.md), not a second
precache execution path.

## Automatic component collection and proxy publication

`IsComponentPSOPrecachingEnabled` follows the host. Game hosts warm
automatically. Editor hosts, including PIE and previews, skip automatic
warming. Before Engine initialization the build default applies. Explicit
material requests and scene demand remain independent of this policy.
`DPrimitiveComponent` can warm on PostLoad without subscribing. Registration
selects the actual scene settings. Structural mesh, material or participation
edits collect a fresh set.

Components supply the scene feature level, material, vertex factory and
current winding. ISM submits both signs because instance ranges can change
without a new material request. Spline combines component winding with
the deformation sign and disables back-face culling when orientation can
change along the curve. Changes to either deformation property refresh
coverage. Ordinary transforms and instance numeric updates do not request
new PSOs. A subsequent draw can create a missing pipeline on demand.

Each eligible mesh pass builds the required solid state for the requested
winding using its draw rules. Main passes use reversed-Z. Shadow uses the
requested raster policy even when substituting default shaders. Wireframe
is a view setting and does not enter the material request key. Excluded
components emit no requests. Global and GPU-culling PSOs remain outside
component coverage.

Default `DelayUntilPSOPrecached` delays creation only for outstanding
required work. `AlwaysCreate` never waits. A skipped input, a failed attempt
or an already retired ID adds no new dependency.
`FPSOPrecacheComponentData` keeps IDs for priority boosts. It compares
the current and completed job sets locally. `IsPSOPrecaching` describes
the component wait, so unregistered and AlwaysCreate components report
false even when shared compilation continues. Already published proxies also
remain available while their new requests compile. Collection never starts
shader compilation or retries missing inputs on idle ticks. Binding changes and
material publication can update affected primitives.

Only registered components delaying a proxy launch a GameThread task with
the pending RHI compile events as prerequisites. Empty, settled and AlwaysCreate
sets need no callback. The task captures a weak component and the local job
set. Reset, unregister or replacement invalidates old callbacks without
canceling shared work. The ordinary [task executor](../../Core/TaskSystem.md)
delivers completion independently of Renderer frames and World updates.

On the GameThread, skip exit and stale sets. Mark the current set complete
before attempting proxy creation. Skip dead scenes and existing proxies.
A queued structural update owns replacement. Otherwise `CreateRenderState`
resumes the withheld proxy using its current requests. Replacing a pending
set with an empty or completed set resumes creation immediately since the
old callback can no longer wake it. During GC or reconstruction, creation
waits for World publication. Shutdown lets RHI
publication settle dependencies before task system drain.

Renderer invalidation and settings changes retire obsolete requests without
enumerating components, recollecting their sets or rebuilding published
proxies. A subsequent draw may compile a cold pipeline. Renderer draw-cache
invalidation remains independent of automatic warming.

`CheckPSOPrecachingAndBoostPriority` submits the current IDs in one batch
only when the component is waiting and its priority increases. Proxy creation
requests Highest when [the component and its owner allow rendering](../Scene/StaticMeshBatchPublication.md#capture-and-update-rules)
and High otherwise. Optional warming uses Low. The native queue selects the most urgent queued task with
FIFO order within each ready priority queue. Promoted work joins the
destination tail. An executing driver call is never preempted.

## Related contracts

- [Shader cache and cooked delivery](../Shaders/ShaderCache.md)
- [Material program lifecycle](../Materials/MaterialSystem.md)
- [Renderer frame preparation](RendererFramePreparation.md)
- [Renderer resource recovery](RendererResourceRecovery.md)

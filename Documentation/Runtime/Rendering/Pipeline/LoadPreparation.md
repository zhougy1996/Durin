# Load Preparation

Summary: Define ownership, readiness and invalidation for material programs, draw-time resource resolution and component PSO precaching.

Modules: Engine, RenderCore, Renderer, DurinEd, LevelEditor

Last reviewed: 2026-12-26

## Object and program readiness

Asset completion means object readiness, not completed Shader/PSO work. Cooked
materials start `CacheResourceShadersForRendering` in PostLoad; consumers inspect
`IsCompiling`, `IsComplete`, compile status and diagnostics. Program getters do
not submit work or wait. The shader compiler manager owns asynchronous decode,
admission and publication; stale owner/content/configuration results cannot publish.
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

Authored Shader demand uses asynchronous `FShaderCompilingManager` requests.
`InitializeShaderMapFromTypes` never compiles inline or waits. Explicit synchronous
compiler/map entrypoints are for startup/offline callers and reject render-thread
use. `FPreparedShaderMapScope` restricts capture to completed outputs; resource
resolution can opt into asynchronous demand. Pending slots retain typed compiler
dependencies only until publication, reset, failure or invalidation. Published
ShaderMaps retain their own code; the shader-build output cache owns completed
compiler products. See [shader cache and delivery](../Shaders/ShaderCache.md).

## Activation and uncovered work

Tests that need a stable capture can call `Durin::Tests::WarmupView` with a
disposable view family and retry pending CPU resources within a bounded loop.
Warmup records a real draw, including GPUScene uploads. It clears the view state
IDs to preserve the measured views' temporal histories. Attach readbacks and
timing observers to the measured draw only.

Scene thumbnail renderers wait for preview mesh and material resources before
submitting a regular view family. Component gates use `IsReadyForProxyCreation` because unrelated
optional PSOs must not delay capture. Once an image
renderer has submitted valid drawing and readback, native PSO dependencies belong
to that submission; a Pending observation must not restart capture. Missing CPU
resources or an absent output can still defer submission.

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
initial configuration, supplies collectors, pumps it on the render thread
and closes it before RHI shutdown. Admission is closed without Renderer.
`DMaterialInterface::PrecachePSOs` keeps the accepted resource alive through
collection and submission. Rejection preserves the caller's output array.
Include `PSOPrecache.h` for initializer and parameter values and
`PSOPrecacheMaterial.h` for request admission and collectors.

The game thread admits work through `FMaterialPSORequestManager` using the
resolved material resource, feature level, Vertex Factory data, participation,
shader generation and Renderer configuration. An admission returns a numeric
`FMaterialPSOPrecacheRequestID` or an explicit error. Equal keys share a
manager entry, priority, status and diagnostics. Dropping component IDs
preserves pending compilation and completed coverage. Each material registers
only IDs. The manager indexes live entries by key and ID. IDs increase
across clears. A reentrant collector must still find its original ID before
publishing. A missing ID, changed shader generation or obsolete configuration
reads as stale. Copy any needed diagnostic before retirement. Native
compilation owns its RHI inputs and never pins the material.

Clearing or replacing the accepted program, detaching its resource or changing
effective depth or sky policy unlinks that resource's requests before refreshing
affected primitives. Numeric edits and unchanged publication preserve the requests. Rebinding
an instance refreshes affected component bindings, including withheld proxies.
The previous parent's requests remain available to other users.

For each new request the manager registers shared work before calling collectors
on the game thread. The accepted game-thread map and effective properties
suffice even when no proxy exists or an older map is installed for drawing.
Collection needs no Scene, live vertex buffer or draw submission.
[Mesh pass selection](../Materials/MaterialShaderStages.md#atomic-admission)
is shared with drawing.

Each registered collector appends owned `FPSOPrecacheData` descriptions in
one call. An inapplicable pass appends nothing. A collection error discards
the entire batch. Registration uses shading path and stable collector index
at module startup. Removal requires quiescent users. Local/Spline fixed
vertex-fetch layouts share the drawing layout provider. Each graphics
description retains its RHI shaders and vertex declaration through submission.
Custom vertex layouts must supply the same elements as the draw. A cooked
map that excludes editor passes contributes no HitProxy descriptions even
when picking is enabled in the renderer configuration.

Collectors run outside the manager lock with locally owned inputs. Cache
admission rechecks material, shader and configuration validity and serializes
with renderer invalidation. A late collector cannot restore retired work.
Shader reload advances the shader generation. Renderer shutdown closes
admission and retires all remaining requests. Failed
diagnostics remain available, but `IsCurrent` independently prevents reuse.

`SubmitMaterialPSOs` in Engine submits graphics and compute descriptions
in two passes, required first. Validation uses original description indices.
Each required admission uses the higher of description and caller priority.
Optional work always uses Low and contributes no wait. Admission reports
required rejection even when other descriptions were admitted. Empty
required coverage is immediately ready. The render-thread pump observes
one completion per unique required native attempt and never collects or
retries. Only a priority increase promotes active waits. Promotion during
collection sets the priority used for submission.

Descriptions default to `Uncached`. Only required material descriptions
honor `EPSOPrecacheInMemoryMode::Cached`. Optional work and
standalone `PrecachePSO` warmups always use `Uncached`. Standalone callers
receive an observation or an empty result on rejection.

The manager records every acquired reference, including duplicate IDs, under
the [RHI retention rules](RendererResourceRecovery.md#pipeline-cache-and-binding).
Only waits are unique. A required cached upgrade can replace an earlier
observation under the same ID. Rejoining a material request adds no references.
Failed admission or compilation releases all acquisitions. Success keeps them
until material replacement, destruction, invalidation or manager close.

The manager lock serializes submission, polling, retirement and changes to
the material's ID list. The game thread retires requests before giving up
the asset's resource reference, so render-thread invalidation can remove
registrations under that same lock. RHI release only updates counts and
queues cleanup. Release all affected IDs before unlocking. Asset destruction silently drains its own registrations.
Proxies and queued updates can defer final resource deletion to the render
thread. The destructor checks that the registration list is empty.

Material request IDs and pipeline cache identities have no
artificial admission quotas. The device queue retains ordinary backpressure
and serialized native compilation. Terminal work drops its wait observations.
A successful precache records preparation without guaranteeing permanent
native residency. Drawing acquires a separate
[runtime state](RendererResourceRecovery.md#pipeline-cache-and-binding) and records
execution dependencies even after native cache eviction.

The build switches `PSO_PRECACHING_VALIDATE` and `MESH_DRAW_COMMAND_DEBUG_DATA`
are independent. Both default to enabled in Debug and Release and disabled in
Shipping. Overrides must be consistent across the target. Precache collection
and pipeline binding remain available in every configuration.

`MESH_DRAW_COMMAND_DEBUG_DATA` adds the collector index and vertex factory type
to mesh commands. `PSO_PRECACHING_VALIDATE` compiles the optional validation
observer. Without command debug data, validation records uses with `INDEX_NONE`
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

`DPrimitiveComponent` owns automatic requests, controlled by
`IsComponentPSOPrecachingEnabled`. Registration/PostLoad and structural
mesh/material/participation changes collect a fresh set. Disabling automatic
requests drains those owners without disabling explicit material requests or
normal drawing preparation. Custom scenes without a PSO Renderer keep their
existing publication contract.

Components snapshot their Scene's FeatureLevel and material/Vertex Factory facts.
Renderer owns Forward/Hybrid/shadow/GBuffer/translucency/HitProxy eligibility and
raster variants. Main passes use fixed reversed-Z. The active raster variants and both
shadow winding variants are required. Other warming variants and HitProxy are optional. Excluded
components emit no requests. Ordinary transforms and instance numeric data do not
recreate the PSO set. Shadow PSOs use the same material substitution as drawing. Global and
GPU-culling PSOs remain outside component coverage.

Default `DelayUntilPSOPrecached` withholds a proxy until every required request is
ready. Failed or stale required work never authorizes publication. Optional
failure remains diagnostic. `AlwaysCreate` allows drawing during preparation.
Submission readiness is checked for the entire collection before any prefix can
authorize a proxy; lower-level capacity pressure remains with its accepted owner.

`FPSOPrecacheComponentData` stores IDs or a terminal admission error.
Only unsubmitted demand for Renderer, RHI or unfinished programs retries
on subsequent ticks. Rejection discards the entire component set, including
any admitted prefix. A material edit can trigger another attempt.

The manager registers a weak component key once per unique pending ID
under the same lock that publishes terminal state. Empty and settled sets
resolve inline. AlwaysCreate skips registration. The last dependency queues
one key for game-thread processing. Reset removes pending and queued interest
before replacement, unregister or destruction. The game thread resolves the
key and checks the current set before creating a withheld proxy. Shared
compilation continues for peers. No completed entry retains a listener.

World and host ticks process completion and unsubmitted demand, including
paused and preview worlds. Global Renderer invalidation and settings changes
wake automatic owners once. Per-material changes use affected bindings.
Manager shutdown discards completions before device release.

`CheckPSOPrecachingAndBoostPriority` promotes shared work monotonically. Visible
components use Highest, hidden components High; optional warming uses Low priority. The native queue selects the most urgent queued task with
FIFO order within each ready priority queue. Promoted work joins the
destination tail. An executing driver call is never preempted.

## Related contracts

- [Shader cache and cooked delivery](../Shaders/ShaderCache.md)
- [Material program lifecycle](../Materials/MaterialSystem.md)
- [Renderer frame preparation](RendererFramePreparation.md)
- [Renderer resource recovery](RendererResourceRecovery.md)

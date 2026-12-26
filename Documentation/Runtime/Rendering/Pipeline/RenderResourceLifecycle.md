# Render Resource Lifecycle

Summary: Define RenderCore resource state, deferred C++ cleanup, producer teardown, and shutdown auditing.

Modules: RenderCore, Engine, Renderer, MonaImGui

Last reviewed: 2026-12-25

Scene-owned Primitive/Instance buffer mirrors, upload transactions and native
recovery follow [Persistent GPU scene storage](../Scene/GPUScene.md).

`FRenderResource` owns registry membership and the rendering-thread
initialization, update, and release state machine. This contract covers generic
RenderCore lifetime; asset-specific publication and RHI command execution stay
with their owning systems.

## Resource State

Producer-side begin operations enqueue lifecycle work. Render-thread operations
assert affinity and reject invalid double initialization or release.
Game-thread owners queue transitions through
`FRenderResource::BeginInit_GameThread()`,
`BeginUpdateRHI_GameThread()`, and `BeginRelease_GameThread()`. These entry
points assert the caller thread and preserve command ordering; actual
`InitResource`, `UpdateRHI`, and `ReleaseResource` work remains
rendering-thread only.

## Deferred C++ Cleanup

GPU completion and allocation reuse follow the owning
[RHI sync-point contract](../RHI/RHICommandExecution.md). Retaining or releasing a
`FRHIGPUSyncPointRef` affects metadata lifetime only; it never cancels executable
work or proves that an allocation's other queue uses have retired. Canceled
detached work may permit retirement, but cannot make its output ready.

Released concrete C++ storage is transferred to
`FDeferredRenderResourceCleanup`. Its ordered rendering-thread flush destroys
storage only after every earlier command that could use the non-owning pointer
has finished. Producers must stop publication, enqueue release, and preserve
their storage until that cleanup boundary; releasing an RHI reference alone
does not authorize immediate C++ destruction.

With an active RHI, RenderCore queues creation of a single black 2D
texture before reference initialization and releases it before the final
RHI flush. `FTextureReference::Init_GameThread` publishes a counted handle
without reading that texture. `InitRHI` binds the default target in command
order, creating the handle there for standalone render resources.
Consumers can copy an asset handle immediately and resolve its target
on the render thread after initialization. `ReleaseRHI` resets the target
and drops the owner's handle. Renderer owns the typed material defaults,
including the white and black cubes.

Engine strongly retains transient Texture2D and TextureCube defaults for
the device lifetime. Each default installs immutable platform data before
`UpdateResource`, so it cannot recursively request a proxy. Its initialization
precedes the first borrower. Proxies borrow the typed resource pointer and
retain the RHI texture and sampler during initialization. Fixed-input readers
check `IsProxy()` before consuming a completed resource.

The main loop releases default resources and drops the strong pointers
before object shutdown, while the render queue still accepts work. Tests
that own a rendering environment perform that cleanup in their fixture.
`DTexture` records the final release on the game thread before submitting
commands. Later garbage collection waits on the same fence. The render
thread may still hold the RHI handle during this interval. Using that
handle to decide whether to submit another release would race the queue.
RenderCore caches sampler states by the complete RHI
description on the render thread and clears the cache before the last
RHI flush. Shader reload does not invalidate the cache. Material evaluation
uses the current resource sampler or a cached shared sampler. The Uniform
publisher consumes the selected sampler directly. Recording resolves the stable
texture reference to a concrete allocation. Each recorded draw retains
that allocation and its sampler across later resource replacements.
Subsequent draws use the updated Uniform table without a renderer scan
for texture users.

Texture assets apply this rule to their stable `FTextureReference` and concrete
`FTextureResource` ownership. Their publication, replacement, invalidation, and
asset diagnostics are defined by [Texture System](../../Assets/Families/TextureSystem.md).
Texture release transfers the concrete resource into a render command.
It clears the asset's render-thread pointer, releases the resource and
deletes it on that thread. Final release also releases the embedded
texture reference and places a render command fence. During GC the first
readiness poll orders that fence after all material owner releases in the
batch. Even a texture without a GPU allocation survives through the fence.
A GPU idle wait is unnecessary.

Saved package reload builds each candidate texture against its own unpublished
`FTextureReference`. The coordinator completes selected compilation and CPU cache
work through existing interfaces. With an active RHI, a generic render-command
fence waits for pending uploads before resource validation and object publication;
rejection therefore leaves the live texture and its resource intact. There is no
texture-specific reload completion interface.
Headless CPU validation accepts the prepared platform product but is not GPU
qualification evidence. After reference commit, cloud and material consumers
refresh their native texture-reference caches, and displaced resources follow the
ordinary deferred cleanup boundary.

## Source-owned draw resources

`CreateRenderResource<T>()` pairs shared source ownership with
`DeleteRenderResource`. While the rendering thread is active, it releases RHI
state on that thread and queues ordered C++ cleanup. With rendering stopped,
only uninitialized storage can be deleted directly. Producers release their
initialized resources before requesting render shutdown.
`VisitInitializedRenderResources` is a
render-thread-only registry visitor; callbacks must not change registry membership.
Bulk release collects matching resources before releasing them. Deferred cleanup
removes storage from its queue under the queue lock, then destroys it outside that
lock: source destructors may release child resources and reenter cleanup.

Material proxies own `FUniformExpressionCache` and its real `FUniformBuffer`.
[Material installation](../Materials/MaterialSystem.md#renderer-boundary)
retires affected scene commands before replacing an incompatible binding.
Ordinary invalidation waits for recording readers and preserves the binding.
Layout compatibility is checked against the last published layout even
after the CPU record has been discarded.
Standalone material representations own an expression cache too. Scene owns live
collection buffers. Renderer surface resources own [shared collection defaults](../Materials/MaterialSystem.md#world-scoped-parameter-collections).
GPUScene owns the attribute buffers. Cached commands borrow those resources.
Vertex-factory input bindings own deformation
buffers. Cached HitProxy draws retain material and collection resources and
describe a late uniform slot. The request owns token ranges, overlay data
and fallback pipelines through recording. Each pick checks material view
usage and live texture references for frame-dependent results. Cached
`FMeshDrawCommand` values borrow these resources directly and
store non-owning `FMeshDrawShaderBindings`. Each pass owns its dynamic commands by value.
The [scene cache](../Scene/GPUScene.md#cpu-dynamic-instancing) owns direct
draws and shared buckets by pass. `FPrimitiveSceneInfo` owns each source's
retained inputs. Removing a source releases its direct draw or drops its
bucket reference before releasing those inputs. The last bucket reference
retires the shared draw. Cache-wide RHI invalidation drains publication
and removes all sources before releasing pages. After static command updates, the view family
borrows scene commands through graph execution, including joined parallel tasks.
Resource preparation and sky capture use the same published commands.
The render thread completes these reads before another update can publish,
retire or reset commands. Passes hold only borrowed pointers to cached commands.

A minimal pipeline ID identifies a slot in a pipeline table. The destination
pass owns local states. A worker holds one persistent reference per pending
static command until publication transfers it to the source. Sources sharing a
bucket release their references independently. Command copies and recording
caches cannot extend either lifetime. Scope a cache to one uninterrupted recording span inside all
contributing owners. Reset it when switching command lists or render passes,
after foreign state changes and before any owner retires. Slot reuse
cannot detect stale IDs. Base and shadow recording must finish even when
statistics are disabled. Recorded RHI work retains the graphics request
and resources needed for replay independently of these CPU states.

Scene membership exclusively owns SceneInfo. Frame references resolve its persistent
index/generation on the render thread and cannot extend its lifetime. Dynamic
collectors retain immutable upload records and GPUScene leases independently;
they never retain SceneInfo storage.

Renderer device-resource release retires preparations and clears command metadata,
then releases registered scene cache storages, material proxies and uniform resources.
The instance-culling manager releases compute slots and view contexts through
explicit resource release. GPUScene rebuilds native
attributes from current mirrors; graph-local ID lists and indirect arguments
remain submission-owned. This filtered traversal leaves independently owned
asset resources untouched.
`ReleaseResource` unregisters surviving source objects; they initialize lazily on
next use, preserving the shutdown requirement of an empty registry.

### Required lifetime boundaries

- Pass-local visible commands and dynamic draw storage belong to one render
  frame. Scene-owned cached commands survive frames until invalidation.
- CPU preparation and parallel recording must finish before a borrowed
  source changes or retires. RDG execution can return with recording in
  flight. The renderer publishes GBuffer and shadow results at their view
  consumer even with statistics disabled. Abandonment and failure must
  drain readers before releasing their owners. A statistics read cannot
  serve as the lifetime fence.
- Uniform updates and draws preserve command order. Persistent buffers retain
  current contents only; view/pass data uses separate frame buffers. RHI commands
  own copied update bytes and binding payloads until replay, and native allocation
  retirement follows GPU completion. Renderer does not retain historical Uniform
  snapshots or reference-counted binding packets.
- Resident 2D and cube material fields retain stable texture references.
  Recording resolves the current allocation. Queue a compatible replacement
  before the next draw using an existing binding. Same-layout
  resource-table updates preserve cached draw bindings. Invalidating the
  CPU record leaves the published buffer layout available for the next
  compatibility check. Layout or shader changes
  retire affected primitive slots through their owning Scene before replacement.
  No global invalidation delegate or per-frame subscription participates.

These boundaries distinguish source ownership, CPU recording lifetime and GPU
retirement without adding another owner registry. Preparation and cache rules are
specified in [Renderer Frame Preparation](RendererFramePreparation.md).

## Cooked mesh readiness

StaticMesh CPU residency is independent of render-resource readiness.
`GetRenderData()` observes residency, `HasPendingRenderDataLoad()` observes the
asset's current update, and `GetRenderDataLoadError()` returns its last owned
failure. The asset holds one concrete pending update; that update owns reads,
detached decoding, publication and cancellation. The manager schedules updates
with limits on concurrent updates and completions per pump; it does not own
execution phases, candidate products or load errors. Completion limits defer
publication without rejecting decoded products by size.
`EnsureRenderDataLoadedBlocking()` returns `std::expected<void, FCookedMeshLoadError>`
and waits for CPU residency only. It does not request GPU initialization. Call `InitResources()` explicitly, then query
`GetRenderResourceStatus()` to distinguish queued, ready, and invalid-CPU-data resources.
`HasPendingRenderResourceInitialization()` is a nonblocking convenience query
that returns true only while GPU initialization is queued. False does not imply
readiness: CPU loading, absent, invalid-data, and released resources also return false.
An explicit `EnsureRenderDataLoadedBlocking()` call also retries a previous CPU
failure/cancellation, draining an already cancelled update before starting its
retry. A combined request cannot join cancelled work while it drains.
`InitResources()` initializes resident CPU data without
performing package I/O; native creation failure terminates through RHI. Neither
operation repeats completed work or duplicates an in-flight initialization.

`RequestRenderDataAndResources()` retains its nonblocking combined contract and
does not retry CPU failures/cancellations or invalid CPU geometry. Components
and per-frame editor previews use this entry point to avoid repeated failed work.
Its current cooked CPU candidate is published on GameThread and queues resource
initialization immediately. A CPU-only blocking call can finish previously
requested combined work, and registered rendering consumers may still request
GPU initialization when CPU publication recreates their render state. The asset
reports the queued state before the rendering thread executes that command.
Resource revision identifies publication/init/release admission, and does not
advance merely because the render command completes.

A StaticMesh or SplineMesh SceneProxy may be created from valid
CPU data while GPU initialization is queued. Render and collision publication
share one recreate scope, so consumers refresh once after both are installed.
Renderer preparation still checks
the selected LOD's actual resources and rejects or falls back until they are
ready. Because CPU publication recreates registered component render state, the
queued-to-ready transition needs no warm-up getter, second asset assignment, or
external render-state mutation.

Invalid CPU geometry reports `InvalidData` and never exposes a partially
initialized LOD. Correct/rebuild the asset data before requesting it again.
There is no recoverable native GPU initialization failure or GPU retry state. Replacement, unload, and destruction first
invalidate component state, then enqueue release and retain displaced RenderData
until the deferred C++ cleanup boundary.

## Producer Teardown

An unloadable producer stops admission and flushes accepted render commands
while its native code and the RHI backend remain mapped. MonaImGui first flushes
previously accepted draw or upload work that can retain non-owning viewport or
backend pointers. It then destroys platform and renderer viewport data,
releases backend RHI ownership, and flushes newly queued release work before
module shutdown returns.

Process-level consumer detachment and module ordering are defined by
[Runtime Lifecycle](../../Application/RuntimeLifecycle.md). Module-owned callable and DLL
retirement rules are defined by
[Modular Features And Module Retirement](../../Core/ModularFeaturesAndModuleRetirement.md).

## Shutdown Audit

Final rendering-thread shutdown requires an empty render-resource registry and
deferred C++ cleanup queue. A live resource reports its type and, in Debug
builds, its asset owner; pending cleanup reports whether rendering-thread
release completed. Shutdown never clears unexplained entries to make the audit
pass. Debug builds reject live resources and pending cleanup at their owning
boundary, while non-Debug builds execute the same drains and shutdown calls.
Control-flow side effects never belong inside `check` or `checkf`.

Render-command submission and the final render/RHI drain are defined by
[RHI Command Execution](../RHI/RHICommandExecution.md).

## Related Documentation

- [Runtime Lifecycle](../../Application/RuntimeLifecycle.md)
- [RHI Command Execution](../RHI/RHICommandExecution.md)
- [Texture System](../../Assets/Families/TextureSystem.md)
- [Renderer Resource Recovery](RendererResourceRecovery.md)

## Related Code

- `Engine/Source/Runtime/RenderCore/Public/RenderResource.h`
- `Engine/Source/Runtime/RenderCore/Private/RenderResource.cpp`

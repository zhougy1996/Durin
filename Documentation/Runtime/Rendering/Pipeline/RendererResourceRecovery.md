# Renderer Resource Recovery

Summary: Define asynchronous Renderer readiness, resource ownership, retry events and required-success native creation.

Modules: RenderCore, Renderer, RHI, VulkanRHI, TextureEditor

Last reviewed: 2026-12-28

## Required-Success Native Construction

Ordinary texture/buffer/shader/view factories require complete non-null resources.
Known PSO compilation failure may return null and produces an accepted Failed
pipeline result. OOM, device loss and unexpected failures remain terminal through
the [RHI creation boundary](../RHI/RHICommandExecution.md#required-success-resource-creation).
Renderer features own preparation status, diagnostics and retry policy.
Source/content errors and asynchronous admission remain distinct outcomes.

A successful `RHICreateGraphicsPipelineState` need not produce a distinct object.
Vulkan reuses live graphics objects by normalized key. Debug names and
creation purpose do not affect equality. A live graphics object owns its
reconstruction inputs. Its current Vulkan handle can change. A live compute
object owns one fixed pipeline. Both borrow their layout from the manager.

Vertex declarations copy immutable CPU descriptions on the caller. Vulkan native
result codes feed the terminal RHI diagnostic; they are not transported as asset
errors. Texture views of external images retain ordered synchronization because
swapchain backing can change during replay.

Native graphics/compute PSO creation retains input copies and shader/declaration
references. The Vulkan manager serializes PSO and layout misses under the same
creator lock. Ready lookup, reference acquisition, LRU and publication use the
cache/statistics lock. Driver calls run outside that lock. Synchronous misses
use the native manager directly. Ready hits require no replay submission.

Vulkan derives its structural cache key from the compiled stages. The key
covers ordered sets, binding types, native descriptor types, stage masks
and array sizes. Each immutable `FVulkanLayout` owns a native pipeline layout
and borrows its stable map key for binding. Under the creator lock,
`FindOrAddLayout` constructs the
layout in the manager's `LayoutMap` before PSO compilation. A rejected shader
leaves the layout available for retry. References remain stable across map
growth. Graphics reconstruction reuses the object's reference directly.
After command buffers release their recorded uses, manager destruction queues
native pipeline layouts for deferred deletion before descriptor set teardown.

Vulkan's graphics index is non-owning. Lookup takes a reference only while
the count is positive. Deferred destruction removes the matching pointer
under the index lock so an older object cannot unlink a replacement.
The index survives the manager while deferred RHI destructors drain.

`FVulkanDevice::GetPipelineStateCache()` returns the device's
`FVulkanPipelineStateCacheManager`. The graphics index is the only
graphics key lookup. The manager holds resident PSOs in a recency list
and each resident PSO points back to its node. The manager also owns the
[driver cache](../RHI/GraphicsStateAndBindings.md#vulkan-driver-pipeline-cache).

`ComputePipelineEntries` indexes live objects by complete compute key.
It holds no strong reference. Under the cache lock, lookup uses `TryAddRef`
to exclude objects awaiting destruction. Publication can replace a zero-count
entry. A deferred destructor removes its entry only if the manager still
exists and the pointer matches. Runtime wrappers, retained requests and
direct callers decide how long the object lives. A completed `Uncached`
request alone does not guarantee native reuse on first dispatch.

The graphics LRU holds rendered pipeline residency. An `Uncached` request
can reuse a live graphics object even after eviction detached its handle.
An object miss compiles against the driver cache and immediately releases
the unused handle. A `Cached` creation requires a native handle
and can restore it outside the LRU.
Precache lookups do not change render recency. Runtime acquisition or bind
promotes a retained handle, touches a resident entry or rebuilds from owned
inputs after eviction. Every bind checks residency, including RHI runtime
cache hits. A required bind that cannot recreate the pipeline is terminal.

At the graphics capacity limit the serialized creator reserves the least
recent entry while compiling. Other hits can move to the front. A failed
compilation cancels the reservation without changing the victim's position.
Graphics eviction detaches the handle and drops the list reference.
Frame cleanup keeps the newest 64 cache-only graphics objects in addition
to externally owned entries within the capacity limit.

Each command buffer registers each bound graphics or compute handle once.
Graphics registration happens under the cache lock.
Compute registers while the caller owns the immutable pipeline. Both
register before the Vulkan bind. Invalidating recorded state, sealing a payload or
rebuilding the same PSO cannot end an earlier recording's use.

The deferred deletion queue counts command buffers by native handle.
A deletion request for a recorded handle stays pending outside the
deletion batch. Discard and GPU completion release uses before returning
the buffer to its pool. Failed submissions keep their uses until device
stop. Only after the final release can the old handle enter a normal
end-of-pipe deletion batch. A marker inserted before submission cannot
establish completion of a sealed recording.

Native PSO construction can run away from replay. Published RHI objects still
retire through the RHI deletion owner: final reference release appends an
intrusive node already reserved in the resource, without allocation or scheduler
admission. Gathering reserves deletion-batch storage before removing queue
ownership. PSO destructors notify owner-thread context caches. Published handles
use GPU-completion-aware deletion, so a background final release never
destroys those handles directly. Native graphics/compute creation uses the basic
Vulkan result-code interface. Unpublished native pipelines use scoped cleanup.
Recognized shader rejection returns null without constructing an RHI PSO.
Other native failures remain terminal.
Input descriptions with raw resource fields require a live
caller-owned reference until the factory has copied and retained them.

Texture assets use the owned update protocol in [Texture System](../../Assets/Families/TextureSystem.md).
`UpdateResource()` uploads installed immutable input in render-command order.
Explicit release/update invalidates the old allocation; source/build failure
before that boundary can preserve accepted content. Native allocation failure
terminates, so there is no per-texture GPU-failure fallback or retry state.
Thumbnail readiness remains separate from CPU compilation completion.

## Non-Pipeline Creation Domains

The following Vulkan native factories execute on the calling thread, with no
replay submission: shader, sampler, buffer allocation, local texture allocation,
buffer view, and stable local texture view. Vertex declarations remain CPU-only.
The caller must hold the device lifetime and input references until return;
shutdown must join such callers before destroying the device. This is not
permission to concurrently record into one command list or mutate image backing.

| Resource | Native readiness at return | Data and batch contract |
| --- | --- | --- |
| Shader | Complete module, owned entry-point string, immutable reflection | Code/name inputs are borrowed only during the call; an ordered caller batch retains successful modules until its consumer transaction commits |
| Sampler / declaration | Complete immutable state | Independent calls; no command-context work or replay waits |
| Buffer | Complete VMA allocation and handle | Initial bytes are copied into the caller-owned command list; upload, host flush, barriers and visibility occur in recorded order |
| Local texture | Complete VMA allocation and image | Storage initialization is a recorded transition; texture uploads remain separate owned commands, and allocation success does not imply defined contents |
| Buffer / local texture view | Complete view retaining its source resource | The caller retains stable backing during creation. RDG owners retain reusable views for their resource lifetime |

These categories use ordered ordinary calls rather than a second asynchronous
service. Normal-return native results are complete. Renderer features and RDG retain
transactional publication for logical preparation and validation.
Buffer/texture initial-data commands may already own an unpublished candidate
after a later batch failure; their references retire in command order. No batch
failure rewinds submitted GPU work or publishes a partially initialized aggregate.

VMA runs with internal synchronization enabled. Allocation handles and initial
state trackers are object-local until publication; allocation statistics and
heap snapshots use their existing mutex. Naming counters are atomic. Persistent
mapping does not grant concurrent access to the same byte range: mapped writes,
normalization/flush/invalidation, transfer arenas, state trackers and reclaim
remain governed by the existing recording/replay owner protocols. Construction
ownership remains ordered through successful creation and publication. Native
creation failures terminate; no per-resource native rollback/retry result is
exposed to Renderer.

Retained synchronous entries have explicit reasons: external/swapchain texture
views follow mutable replay-owned backing; viewport creation/resize follows
game-thread presentation ownership and replay ordering; GPU timing queries use
owner-managed pools; completed-resource collection polls retirement on its owner;
frame preparation follows owner ordering. Native command-buffer integration,
reads and idle waits need ordered context access. These entries are not arbitrary-thread factories. The
universal create-and-wait wrapper remains removed.

## Internal Pipeline Compilation

During device initialization, a backend publishes its capabilities and supplies
native creation callbacks. Hosts running the Core task scheduler at this point
create one compilation cache and queue for the device. Core owns the worker
threads and stays running until RHI exit completes. Vulkan owns the native pipeline manager
and driver cache. Cache acquisition and precaching
copy immutable descriptions, names, and strong shader/declaration references
before returning. Public drawing and preparation do not submit raw creation
requests. Backend hooks supply native lookup and creation callbacks through
`FRHIPipelineCompileBackend`; creation callbacks call the native manager directly,
never the public cache or a synchronous compatibility factory.

After pipeline producers stop, RHI exit closes the cache. Cache shutdown
cancels queued compilation and joins active creators and backend lookups.
Concurrent shutdown callers share one join. Owners release their PSO
references and accepted command lists drain before the backend destroys the
device. CPU outcome observations and immutable key descriptions can outlive RHI
exit. Completed compilation outcomes remain stable. A replacement device starts
with a fresh cache and capability snapshot.

The device cache owns `FPendingPipelineCompilations`. It registers one job
per validated executable key, comparing kind and full identity within a
hash range. Registration precedes backend lookup. The admitting caller
publishes the wrapper and unlocks before lookup, so a concurrent caller can
join and boost that job even if lookup completes synchronously. A hit
publishes directly. A miss copies owned inputs and rechecks closure before
enqueue. The backend rechecks native residency under creator serialization.

The pending table keeps jobs alive independently of caller handles.
`FPipelineCompileQueue` borrows entries and runs one Core drain at a time.
The worker takes the oldest ready job in the highest nonempty priority
bucket. A backend miss joins the tail when lookup finishes. A successful
boost moves waiting work to the destination tail. An earlier registration
cannot jump ahead of jobs that were already ready at that priority.
Equal or lower requests keep the position. Boosts during lookup set the
initial bucket, and active work is never preempted. Handles reach the
buckets through a weak reference. The pending table and buckets share
one lock. Shutdown detaches all buckets before notifying subscribers.
There is no per-caller cancellation or artificial admission limit on
requests, observations, description size or metadata.

The lock order is wrapper cache, pending table (also protects scheduling),
then individual compilation state. The worker and publication paths never
acquire the wrapper lock. Backend lookup and creation run outside these
locks. Publication stores the outcome, detaches the event and removes the
job in one pending-table critical section. Waiter notification, inline
continuations and job destruction follow after unlocking. Shutdown closes
admission before detaching queued jobs and waits outside the cache locks.
A lookup or creation returning after close publishes Canceled and releases
any late native result. No completed handle points back to the device owner.

Ordinary tasks admit requests directly on the calling thread without waiting for
compilation or scheduler capacity. Launching the device-owned Worker drain does
not add a completion dependency to the calling task.
Pending native waits reject Core workers, RHI replay, and the creator itself.
Core is never started implicitly.

Internal completion edges observe terminal notification and carry no native
resource references. Accepted compilation completes Ready or Failed, or is canceled
by its owner/lifetime. Native allocation/device errors terminate from the creator.
Ready records successful compilation. A graphics object may have no
resident handle until bind. Unavailable precache acquisition returns empty.
Required acquisition or required compilation failure is fatal.

RHI interns canonical vertex-input and blend descriptions in
weak CPU-only indexes without a live-description cap. Shared metadata accounting
charges dynamic container capacities once, plus conservative object/node overhead.
Keys retain immutable shared descriptions; the last strong
description owner releases its accounting lease. Descriptions contain no device or
shader resources and may survive backend shutdown.

The weak indexes above contain CPU descriptions only. The device owns
history and both runtime generations strongly. `RHIGetPipelineCreationStatistics`
counts history records and runtime entries by kind under the cache lock.
Runtime counts exclude wrappers kept alive solely by callers or commands.
Unfinished description bytes leave the pending counter at publication.
The retiring job can still own inputs while notifying continuations.

Vulkan tracks RHI metadata and native pipeline and dependency metadata
separately. Neither counter rejects creation.
Graphics residency defaults to 2,048 entries. Structural layout occupancy
counts unique descriptions for the device lifetime. Capacity and evictions
stay zero. Statistics reset preserves occupancy.
Graphics occupancy counts LRU entries. Compute occupancy counts indexed
keys until removal or replacement, including entries awaiting destruction.
Compute capacity and eviction counts stay zero. Native creation counts
include warm-ups and reconstruction.
Descriptor-set layouts and render passes are interned until device teardown,
without artificial live-object count limits. Accounting is logical CPU metadata,
not an allocator/driver memory measurement.

`RHIExit` broadcasts resource release and flushes accepted draws before closing
the PSO cache and joining compilation. After the RHI thread is joined, it
destroys the cache and drains deferred resource deletion in inline mode before
backend shutdown. Release explicit native PSO references before device teardown.

## Pipeline Cache And Binding

Each device owns separate graphics and compute precache histories and
runtime caches. Names are diagnostic. The precache tables compare validated
executable keys. Runtime graphics lookup preserves shader, declaration and
fixed-state handle identity and compatible pass state. Runtime compute
lookup uses the shader pointer. Each entry keeps its key resources alive
through retirement. Distinct wrappers can join the same pending job.

`Precache*PipelineState` returns an empty result on invalid or unavailable
admission. An accepted `FPSOPrecacheRequestResult` contains a request ID
(kind and index), a CPU-only observation and `AsyncCompileEvent`. The task
shares dispatch publication and can be empty for a terminal result. RHI
signals outside its locks after publishing Ready, Failed or Canceled.
Holding the task does not retain the native pipeline. A native wait can
observe the outcome before dependent tasks run. Use the ID only with the
issuing cache during its [device lifetime](../RHI/RHICapabilitiesAndVulkanStartup.md#device-and-queue-publication).
Query, boost and release reject a closed cache, an out-of-range index or a
kind mismatch. Copies of the observation can report completion after shutdown.
Priority changes affect active work only.
`Wait()` on observations or runtime states can return Pending on workers,
during RHI execution or in a creator. Completion describes compilation only.

The device keeps precache history until shutdown. `EPSOPrecacheInMemoryMode`
controls ownership of the compiled result independently of runtime use.

- `Uncached` is the default. It acquires no reference and leaves existing
  owners unaffected. A repeat returns the recorded outcome even after
  backend eviction.
- `Cached` increments the request's reference count when
  `RequiresRelease()` is true. The admitting owner calls
  `ReleasePrecachedPSO(RequestID)` once per such admission. Copies do
  not acquire references. Release fails when the count is already zero.
  RHI cannot distinguish owners sharing an ID. The
  [material request manager](LoadPreparation.md#material-requests) records
  each acquisition and releases it when the owner fails or retires.
  Final release schedules cleanup even if compilation is still pending.
  Reacquisition before cleanup preserves the result. After cleanup a new
  `Cached` request can start another acquisition under the same ID. Existing
  observations continue to report their own attempt.

`GetAndOrCreate*PipelineState` requires a valid runtime state and records
its dispatch prerequisite. `TryGetOrCreate*PipelineState` lets optional
renderers poll before recording a bind. Runtime hits promote previous-frame
entries without consulting history. A miss takes a retained ready result,
joins equivalent pending work or acquires through the backend. Drawing
and dispatching leave the precache reference count unchanged.
A failed warmup remains observable. The required runtime attempt must
succeed. Replay rejects failure before dependent draw or dispatch commands.

The RHI begin-frame command rotates current entries into the previous
generation and retires unused previous entries. Pending jobs survive
rotation. The same boundary drops released precache ownership once terminal.
Release occurs outside the cache lock. Recorded commands and external
runtime references keep their own states alive. The immediate recorder
keeps the active graphics and compute bindings across flushes and frame
rotation until replacement, a pipeline switch or teardown. Typed runtime states expose nullable
native pipelines. Native PSOs retain their shaders for binding.
Dropping an observer or state never cancels shared work. See
[internal pipeline compilation](#internal-pipeline-compilation) for shutdown.

At frame begin, Vulkan walks each PSO cache from newest to oldest once.
It keeps externally retained entries and the newest 64 cache-only entries
per type. Older cache-only entries use the same unlink and release path as
capacity eviction. This needs no temporary candidate array or sort.
Maintenance skips an active creator rather than waiting for native compilation.
Evicted PSOs can be recreated using the persistent driver pipeline cache; this
retention policy trades CPU/driver memory for possible future creation latency.

Drawing binds an explicit typed pipeline state through the command-list overload,
which records its internal compilation dependency. Command-list overloads accept
typed cache references or complete native RHI objects. Recording never waits for
native compilation. There is no scheduler-dependent synchronous fallback. Without
Core, precache returns empty and required acquisition is fatal; startup tools use
the explicit native creation factories.

## Resource Publication And Readiness

Shader queries distinguish Pending, Ready, Failed and Canceled. Callers polling
an on-demand lookup keep the previous query result alive until the next lookup.
It retains pending and failed requests while the shared table stores weak
references. Registered program sets have their own explicit preparation owner.
Capture-only lookups consume existing work without submitting new jobs.

Component precaching returns an observation. Drawing acquires a separate
runtime state. Both can join one pending job for the same executable key.
The runtime state may be published before compilation finishes.
Recording a draw attaches the dependency to the command list. The RHI executor
waits before replaying the commands that consume it. See
[load preparation](LoadPreparation.md#scene-resource-readiness).

Recorded command lists retain typed cache identities and their internal creation
dependencies. Pending identities expose shader identities and state, never
unfinished native handles.
[RHI dispatch](../RHI/RHICommandExecution.md#submission-and-completion)
gates the dependent immediate segment or finite list on publication. Earlier
immediate commands can execute inside an open pass. A required PSO that
cannot supply its native pipeline is fatal. Optional precompile requests can
still be canceled when the cache closes.
Neither creator work nor its dependencies may depend on replay. Compute stage
and binding validation remains active; a pipeline becoming Ready does not make
missing bindings valid.

`FRHICommandListFence` tracks one accepted CPU submission within the current
RHI lifecycle. Render fences capture the serial on the rendering thread.
`IsComplete()` compares it with the executor's completed serial, and `Wait()`
blocks until that serial is reached. Completed submissions remain observable
through device shutdown regardless of how many later submissions execute.
GPU completion uses separate backend synchronization. Queue payload
accounting includes the retained compilation handles. Each PSO publishes its
native result before storing the terminal outcome and notifying waiters. An
atomic wait that starts after publication returns immediately.

The directional shadow renderer caches one atlas allocation attempt per light
index, resolution and cascade count. A failed attempt remains empty until
eviction or manual retry. Texture Editor previews reuse complete resources
for the same published shader map and target format. They suppress repeated
diagnostics for the same failure and report recovery on success.

Fixed non-Material shader compilation and typed lookup are centralized in
Engine's [Global Shader](../Shaders/GlobalShaders.md) map. Renderer feature
payloads retain typed shader references from the published map for
pipeline creation and parameter binding. Graphics and compute initializers identify
PSOs through the RHI cache. StaticMesh, Shadow and GBuffer use the same mesh
pass initializer for drawing and precaching. Commands retain native pipeline state.
Scene and pass owners keep binding resources alive through recording. Material and vertex-factory/mesh combinations use
`TMaterialShaderRef` over the selected stages. Shader lookup uses the
published content directly. Scene updates join cached command work before
mutation. Deferred publication checks primitive identity, mesh list and
command revision.

`FSimpleElementRenderer` follows the same contract. Its line and sprite Global
Shader references come from the same publication. An unavailable class skips only
dependent batches. Prepared batches retain their typed shader references and supply their output,
depth, blend, and shader state to the PSO cache. Persistent vertex and index upload
buffers grow to bounded power-of-two capacities through required-success
native factories. Renderer shutdown releases pipelines, declarations,
atlas resources and upload buffers.

Each consuming feature chooses its fallback. Material-data
validation selects the complete default publication before draw planning.
Renderer resource failure does not combine an earlier PSO with current material
bindings. Unavailable draw resources prevent that draw from becoming Ready;
optional effects follow their explicit skip or neutral-resource policy, and required
frame resources keep their failure boundary. Pending replacements participate in
preparation waits without turning deferred creation into a failure diagnostic.
Editor installation may retain an accepted version only through its own explicit
transaction, such as the texture update protocol above. Device loss and RHI
executor failure remain terminal.

Engine render data retains the [finalized material map](../Materials/MaterialShaderStages.md#atomic-admission).
Each material resource owns its collection bindings. Passes reuse both stages from one factory partition of the selected map. Renderer invalidation drops pass bindings and PSOs
while the active RHI retains its shader modules. Rebuilding the pass does not
require reading the material graph or recompiling generated code. Recorded
consumers retain their resource references.

Frame-transient targets use the Renderer-private RDG allocator described by
[Renderer Frame Preparation and Render Graph Execution](RendererFramePreparation.md).
Each graph-created resource is acquired at its first recording boundary. The pool
protects active borrows and pending GPU retirement, evicts idle resources before
a miss, and warns on retained-byte budget overruns. An incompatible or missing
backing terminates execution at acquisition. Extractions publish after recording.

Qualification policy leaves the prepared plan intact. A Renderer-private
scoped policy may add feature-bounded target
requirements for one test/tool submission, but those targets follow the same
pool transaction and invalidation rules as production and supported debug
views.

## Invalidation And Commands

Renderer route-policy changes use the separate configuration version described
in [Load preparation](LoadPreparation.md#renderer-preparation-configuration).
They retire obsolete readiness observations while preserving shader versions
and exact native PSO cache entries.

Renderer exposes resource retry in both targets. Shader reload is an Editor command with two modes.

- `renderer.reload-shaders changed` advances shader generation and uses changed dependencies
  to find affected materials and shader entries.
- `renderer.reload-shaders all` advances shader generation and refreshes all loaded
  compilable materials. Both modes can reuse resident maps and cached stage bytecode.
- `renderer.retry-resources` clears directional shadow targets so the next
  view can retry allocation. Native device faults remain terminal.

`FRendererResourceCoordinator` admits commands and queues them on the render
thread. For each request, `FRendererModule` invalidates mesh preparation,
waits for cached mesh command publication and schedules one full static mesh
update per affected scene. It invalidates HZB feedback on live view states.
In Editor the coordinator retires pending shader preparations. Only shader
reloads advance the generation and notify materials. Global shader sets are
then refreshed from the active data domain. Game retries use the cooked
library. Recorded work keeps its references.

Shutdown stops admission, unregisters development commands and waits for
asynchronous RDG execution before releasing renderer resources on the render
thread. Explicit release empties the RDG texture and buffer pools. The allocator
does not consult the coordinator on acquisition. The module flushes queued
commands before destroying its state. Texture Editor releases its preview
resources through its own ordered shutdown. Installed maps have no reuse guarantee
across RHI exit.

## Creation Measurement Boundaries

The opt-in Vulkan creation qualifiers measure public calls and frame workloads
from the test side. Shared compilation admission, first-consumer waits, and an
independent replay marker have separate measurements. Sequential caller
observation of Ready is not the publication timestamp. These measurements do
not isolate native driver time or creator queue latency. Resident pipeline
caches start empty for each device lifetime; the persisted driver cache uses
the normal runtime path and is not reset by a test-only override.

The selected background configuration has one native creator. Concurrent
producers can share one normalized key while replay progresses, but background
execution does not promise lower native driver latency or eliminate first use
waits. Compare median and p95 using identical input bytes, cache policy, host
configuration, and process lifecycle order. Process private peaks include driver
and allocator retention across device lifetimes; RHI metadata accounting
does not bound them. Preserve absolute timing differences and measurement
uncertainty instead of treating microsecond percentage drift as a functional gate.

## Related Documentation

- [Historical PSO cache decisions and differences from UE 5.8](../../../Plans/Archive/2026-12/PSOPrecacheThroughput.md#differences-retained-at-archival)
- [Viewport Rendering](ViewportRendering.md)
- [HDR Scene Color and Display Mapping](HDRSceneColorAndDisplayMapping.md)
- [Renderer Frame Preparation and Render Graph Execution](RendererFramePreparation.md)
- [Runtime Lifecycle](../../Application/RuntimeLifecycle.md)

Independent procedural capture and transient environment generations follow
[Sky Lighting](../Features/SkyLighting.md).

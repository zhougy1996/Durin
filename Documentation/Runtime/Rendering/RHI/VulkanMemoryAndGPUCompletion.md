# Vulkan Memory and GPU Completion

Summary: Define stable RHI memory statistics and Vulkan allocation, transfer,
GPU-completion, reuse, destruction, and shutdown contracts.

Modules: RHI, VulkanRHI

GPUScene can reuse logical Primitive and Instance indices once their owners
finish recording. The graphics epilogue joins compute readers, and Vulkan
buffer transitions order subsequent transfer writes to reused ranges.
Physical resource retirement still depends on GPU completion.
See [GPUScene retirement](../Scene/GPUScene.md#retirement-and-recovery).

## Completion Domains

Context `Finalize()` seals recording and returns a uniquely owned payload; it
does not submit native work. `FVulkanSubmissionCoordinator` is the single
native submission entry on the existing RHI thread. Explicit flush, frame end,
presentation, readback and bounded allocator pressure use that entry. Contexts
never submit one another directly. Each payload owns a logical producer, recorded
storage and timing-query references. Logical signals bind to that producer
even when several contexts interleave on one queue. Payloads retain every coalesced logical object;
callers keep their original references without resolving another handle.
Discarding an unsubmitted payload cancels its sync point and returns its command buffers for reuse; ambiguous native
submission failure transfers ownership to quarantine instead of this path.

The coordinator owns sealed, pending payloads between submission scopes.
All queue contexts expose the device coordinator as their submission owner.
Local serial seals and independent primary batches append payloads to the
same sequence without assigning timeline values. Queue changes may also
seal the outgoing encoder. A local seal leaves every other queue untouched.
Explicit submission, presentation and readback collect pending payloads
and participating tails into a detached batch. Submitting that batch consumes
only its contents. Dropping it cancels its unsubmitted reservations. Cancellation and device shutdown
discard queued recordings while their context command pools still exist.
These submission paths seal all participating contexts before submitting a batch.
The coordinator validates dependency authority and success state. It links
each payload to its preceding payload on the same physical queue in enqueue
order, placing sealed work before the new tail. Pending waits resolve by
producer identity, including aliases. A missing producer or dependency cycle
rejects the entire batch before any physical values are assigned. Unrelated
open recordings impose no ordering. Allocation pressure follows the same
dependency and FIFO edges and leaves unrelated suffixes pending.

Native submission still requires accepted producers. If a native call fails after
earlier payloads were accepted, earlier submissions on other queues retain their normal completion ownership.
The failed queue closes admission and quarantines both its accepted prefix and
the ambiguous call until teardown; remaining unsubmitted payloads are discarded.
Retained metadata stays Failed/DeviceLost rather than becoming successful. Batch validation does not roll back replayed
resource-state metadata or GPU work already accepted by a previous batch.

Vulkan resolves public submission scopes to the requested provisioned physical
queue. When independent queues exist, scope end seals the producer into the
coordinator; a later graphics join cannot be merged into that producer's payload.
Cross-queue waits retain the producer sync point for batch ordering and native
timeline lowering. Same-queue scopes retain the coalescing path on single-queue
devices. Diagnostic and timing intervals must close before changing physical
queues, including the return from a compute scope to the default graphics context.

The executor completion event signals after CPU replay and release of executor
storage ownership. Native resources remain in use until their Vulkan queue
completion requirements are satisfied.

The default Vulkan topology has one ordered graphics/present queue; diagnostic
provisioning can add an independent compute queue. Recording leaves the physical
value at zero. After topological ordering, the queue assigns increasing
tokens as it constructs native submit infos. Successful `vkQueueSubmit` associates
a consecutive group on one physical queue with one pooled fence. A new
native semaphore or cross-queue wait starts another group. Same-queue
dependencies are satisfied by the validated FIFO order without splitting the group. Each payload keeps its
own submit info, timeline signal and reservation. All reservations in the
group become Submitted on acceptance and share quarantine on ambiguous
failure. Waiting for an interior token uses the first fence whose final
token covers it. Polling or an exact wait processes all timing results in
that group before publishing each reservation in order and
advancing a contiguous completed-token watermark; it cannot skip an older
unsignaled submission. Submission failure publishes no completion and remains
terminal. Each physical `FVulkanQueue` owns its completion tracker; queue roles
may alias the same queue but cannot create a second authority for it. Device
generation is allocated once per device and shared by its queue timelines.
Exact waits route by queue ID and verify sync point ownership, including rejection
of a foreign timeline claiming identical device/queue coordinates. Polling and
device teardown enumerate physical queues once. Native payloads may submit only
through their owning queue. When supported, each queue additionally owns a
timeline semaphore and signals its private reservation value at native
submission. Cross-queue payload waits require accepted producer sync points
from this device; every success
dependency is validated before native waits are reduced to one maximum per
producer queue. Binary WSI waits/signals remain distinct and use zero values in
the mixed timeline submit descriptor. Native queue waits do not substitute for
resource access/layout barriers or exclusive-family ownership transfers.

Submitted payloads, [GPU resource leases](RHICommandExecution.md#ownership-through-replay), command buffers, and fences stay
owned by the completion tracker until their sync point retires. Native buffers,
images, views, samplers,
pipelines, layouts, framebuffers, descriptor objects, and other deferred
handles retain queue-qualified retirement prerequisites. Native deletion
captures each queue's last outstanding assigned signal and every unassigned
producer in one snapshot per queue. The assigned signal covers its FIFO prefix.
Creation order provides no such guarantee for unassigned producers. The numeric graphics token is
retained for graphics-only transfer/timing policy and diagnostic lag, not as a cross-queue
comparison. Frame number, CPU serial, cache age, and object age are
not GPU-lifetime evidence. Present fences and semaphores remain owned by each
viewport's frame resources because presentation completion is a distinct WSI
contract.

Ordinary maintenance polls without blocking. Blocking is limited to a
synchronous result, reuse after a declared bound is exhausted, frame pacing
that targets an exact token, or orderly shutdown. These waits are counted; a
whole-device idle wait is not an ordinary recycling mechanism.

## Logical Uniform Allocations

`FVulkanUniformBuffer` owns its current `FVulkanUniformAllocation`, including
the mapped page buffer, offset, padded size and interval reservation. Creation
uploads initial constants before publication. Ordered RHI replay uploads updates
into new allocations. Each published allocation is immutable. Pages support
concurrent sharing across provisioned queue families and start in combined
graphics and compute uniform-read state. Binding requires no range transition
or shared state tracker mutation.

Uniform pools use 4 MiB normal pages, grow on demand, and use dedicated larger
pages when needed. Offsets and padded sizes respect binding and noncoherent
atom alignment. Pool growth never submits an active render pass. Native
allocation failure is terminal. Native page capacity stays charged through
teardown. Ordinary structured and byte-address buffers use native allocations
and ordered uploads; there is no separate Storage binding pool or CPU shadow.

`FVulkanUniformBufferAdmission` owns thread-safe interval reservations; each
reservation contains one slot. `FVulkanUniformBufferPool` synchronizes page
creation, mapped writes and flushes for concurrent creators and ordered updates.
`FVulkanUniformBufferBindings` resolves each binding to a page and absolute
offset while retaining its allocation. Reservation probes are private Vulkan test helpers and are
not part of the portable RHI interface.

Uniform shader-parameter binding captures the selected physical allocation and view.
Rebinding reads the resource's current allocation; draw/dispatch performs no
uniform generation polling. Existing bindings and older submissions keep their
original contents. Each consuming payload retains its resolved binding, which
owns the immutable allocation and its single reservation, through completion,
cancellation, or failure quarantine. Reservations are reusable only after all
resource, binding, and submission owners release them; frame age plays no role. Host writes are flushed before submission,
and immutable read-to-read pipeline changes need no write dependency.

Payload allocation owners use a hash set keyed by retained pointer identity.
Physical buffers use counted deletion and queue-qualified retirement. Native
buffer/view downcasts enforce native resource types; shader bindings must resolve
logical resources before producing native descriptors. Logical range offsets
never expose native page placement. Dynamic descriptors name the page at offset
zero and select the allocation through their dynamic offset.

`DynamicUpload` arena gauges include materialized binding pages and allocation
ranges. Recorded uniform updates, graph sources, native buffer
writes/uploads, and packed texture command arrays share observational CPU byte
accounting described in
[resource views](RHIResourceViewsAndTransfers.md#uniform-and-storage-buffers).

## Allocation Classes

The public RHI describes resource intent while Vulkan keeps VMA policy private.
Four stable statistics classes describe the selected intent:

| Class | Vulkan policy |
| --- | --- |
| `DeviceLocal` | Static buffers and images use automatic placement with a device-local preference. Initialization does not make them host-visible. |
| `DynamicUpload` | Dynamic and uniform storage requires host-visible memory, persistent mapping, and sequential host write access. |
| `TransferUpload` | Upload pages require host-visible, persistently mapped sequential-write memory and transfer-source usage. |
| `TransferReadback` | Readback pages require host-visible, persistently mapped random host access and transfer-destination usage. |

Successful host classes validate both the selected host-visible property and a
non-null persistent mapping. Candidate failure publishes no partial resource
and reports class, requested bytes, native result, and the current heap budget
snapshot. VMA heap usage and budget are diagnostic pressure evidence, not a
portable promise that a later allocation will succeed.

Flush and invalidate use one mapped-range normalizer. It aligns the start down
and end up to `nonCoherentAtomSize`, clamps the tail to the allocation, and
preserves the requested observable byte range. Readback always waits before
invalidate and copies into caller-owned CPU storage before releasing its range.
The VMA result from each flush or invalidate is checked at this memory-manager
boundary. Failure reports the allocation class, requested and normalized
ranges, and native result, then terminates the current execution path; upload
or readback cannot continue with stale mapped data.

## Transfer Arenas

The device owns two bounded, persistently mapped arenas:

| Arena | Normal pages | Oversize rule |
| --- | --- | --- |
| Upload | 8 MiB each, at most four pages / 32 MiB | A request larger than 8 MiB receives one tracked allocation. |
| Readback | 4 MiB each, at most two pages / 8 MiB | A request larger than 4 MiB receives one tracked allocation. |

Suballocations align to at least 16 bytes, the noncoherent atom size, the
required copy-offset alignment, and the texture block size where applicable.
Free intervals split and coalesce. Each live range exposes an allocation lease
retained by both the CPU range and its recording payload. Retiring or destroying
the CPU range cannot free an interval while a payload still retains it. Reuse
requires lease expiration, including after unsubmitted payload cancellation;
failed submissions keep their leases in quarantine. Each page has physical-queue affinity;
fully free pages may be replaced for another queue within the capacity bound.
At upload capacity, CPU retirement order selects a retired range. If its
queue-qualified sync point is pending, the upload context passes the producer
to the Vulkan submission coordinator's `SubmitPendingContexts` entry. The coordinator waits
for the completion points of payloads retaining that allocation. Once the lease
expires, allocation retries under the same page limit.
Normal pressure does not wait for unrelated device work. Arena teardown
drains submitted queues before destroying native pages.

Arena acquisition retains explicit configured-capacity pressure and retirement
waits. Acquisition returns a mapped range or the retirement owner/sync point
needed for a capacity wait. It has no artificial per-allocation limit or synthetic
Vulkan error result. Actual native page allocation errors,
including host/device OOM, terminate through the common RHI failure boundary.
Readback may reject logical admission without converting a native allocation
failure into a recoverable request result.

Static device-local buffer writes and texture updates use upload ranges while
retaining the public transition/copy authority. Scoped texture readback uses a
readback range, submits its producing payload through the coordinator, waits its exact sync point,
invalidates the range, copies exact packed bytes, and then retires the range.
Repeated operations therefore reuse native pages without overwriting in-flight
bytes or allocating one Vulkan buffer per operation.

## Uniform, Descriptor, Command, and Fence Reuse

### Dynamic vertex and index discard writes

Vulkan buffers explicitly created with `Dynamic | CPUWriteDiscard` and only
vertex/index usage share a device-owned mapped page pool. A discard lock reserves
the prefix ending at `Offset + Size`, rounded to at least the device's
non-coherent atom size and 16-byte alignment. Independent slices never share a
flush atom. The original allocation remains the temporary-upload fallback;
buffers no longer preallocate three complete physical versions. ImGui keeps
its outer two-frame buffer ring and existing growth policy for that fallback.

The initial shared page is 64 KiB. Backend growth doubles page capacity, rounded
to 64 KiB and raised for larger requests, with at most four pages and 4 MiB of
retained page storage. Recording-thread misses coalesce a growth request;
fallback replay rechecks reclaimed space before allocating a page. Creation
may also provision the initial page. Lock never performs native allocation,
fence polling, or a GPU wait. Allocation pressure, oversized requests and pool
exhaustion retain temporary uploads. Adjacent retired free spans coalesce;
failed GPU uses remain unavailable until device teardown.

Logical buffer size, stride and access tracking remain independent of physical
page storage. CPU-only slice objects retain the page, offset and populated
prefix; binds and every barrier path add that offset. Whole-buffer transitions
still update logical state, while native barriers intersect the populated
prefix to protect neighboring slices. Ordinary patches within the prefix write
there directly. An extending patch materializes the prior prefix in the
original backing, restores its access states and refreshes existing bindings
before applying the patch. Undefined tail bytes remain undefined.

This separation follows UE's backend-managed physical allocation model. UE's
Vulkan changes explicitly replaced the fixed three-buffer scheme with an
allocation array whose availability is managed by fences; see the
[UE 5.3 RHI release notes](https://dev.epicgames.com/documentation/en-us/unreal-engine/unreal-engine-5.3-release-notes?application_version=5.3).
Durin's page sizes, capacity limits and temporary-upload fallback are its own
policy, rather than a claim to reproduce a particular UE backend version.

Recording-thread acquisition checks counted range ownership and thread-safe
GPU completion metadata, without native fence polling, native allocation or
GPU waits. Unlock retains the range in a recorded commit. RHI replay flushes
the exact written bytes and records `HostWrite -> TransferWrite`; the caller's
existing transitions select vertex/index read access. Each transition, bind
and command-buffer binding restoration adds its payload's exact sync point
and retains the physical range. For discard-capable buffers the
[split transition](RHIResourceTransitions.md#split-transition-contract)
records a full barrier at End and retains the current range there.
Cross-queue ownership transfers still capture and retain the same physical
version through both operations. Reuse requires both released CPU/recording/
active-binding ownership and retirement of every GPU use. Pool exhaustion
uses the prior temporary-memory upload path and its existing synchronization.

`Vulkan.Buffer.TryMappedWrite` and `Vulkan.Buffer.CommitMappedWrite` expose
mapping acquisition and replay flush/barrier work in Tracy. This path removes
the intermediate CPU byte allocation and replay memcpy when a mapped range
is available; it does not remove the copy from ImGui's draw-list storage.

Frame end submits both provisioned command contexts, but records only the
graphics context end-frame sync point for the two-slot pacing policy. Reusing
a frame waits that point and its explicit GPU dependencies; unrelated compute
work does not become a frame-wide CPU wait. Frame slots do not authorize resource
recycling: payload completion and allocation leases retain their complete
queue-qualified prerequisites. Upload allocations do not use those slots: retained allocation and binding
admission and exact payload ownership govern their reuse.

`Vulkan.BeginFrame.FrameSlotWait` includes completion processing as well as any
GPU wait. Nested `Vulkan.Completion.Poll`, `WaitForSyncPoint`, `WaitFenceNative`,
`ObserveThrough`, `ResolveResults`, and `ReleaseCompleted` zones distinguish
native fence blocking from CPU result processing and recycling. `WaitForSyncPoint`
attaches the physical queue index and target token while Tracy is connected.
Public uniform/storage ranges remain resource/offset/size values, and
native backing offsets stay private.

Descriptor allocation rotates between at most two pool batches. Every graphics
or compute descriptor bind, including cache hits, retains the active batch's
allocation lease in its payload. Frame retirement drops the allocator's active
lease; a batch can reset only after all recording and in-flight owners release
it. Discarding an unsubmitted payload returns its lease; normal GPU completion
returns submitted leases, and failed submissions keep them quarantined.
The pool stores no sync point set or completion watermark. If both batches remain
busy, the coordinator finds the actual submissions holding the oldest retired
batch and waits their queue-qualified sync points. Unsubmitted external owners are
rejected as a pressure wait target. This lookup is limited to pressure and
diagnostics, not ordinary binds. The legacy test token array derives its graphics
projection from payload ownership and never controls reuse.
Pool retirement increments an allocation generation. Before each graphics draw
or compute dispatch, the context invalidates descriptor snapshots from a previous
generation while preserving pending resource bindings and dynamic offsets. This
also covers pre-recorded command chunks replayed after retirement without an
intervening `BeginFrame`; an old cache hit must never bind a retired native set
or retain the next batch's unrelated allocation lease. Device teardown destroys
both the pool and its context caches.
Command-context descriptor snapshots remain bounded
and frame-local as binding caches, but clearing a snapshot never authorizes an
in-flight native pool reset.

Render passes and framebuffers use separate device-wide caches. Concurrent
recorders share read access. On a miss the recorder takes the exclusive lock
and checks again before creating a native object. Image and view invalidation
and teardown take the framebuffer write lock. Recording releases cache locks
before encoding commands. The recording context routes both pass boundaries
through `FVulkanRenderPassManager`. Its `BeginRenderPass` and `EndRenderPass`
use the command buffer of that context. Replay leases retain the attachments across the
worker join, and native deletion follows the queue retirement prerequisites.

Each physical queue owns command pools segregated by command-buffer level.
A recording context borrows a pool exclusively on first use and returns the
lease when the context closes. The pool can serve a new context while older
buffers remain in flight. Completion or discard publishes retired buffers
to a synchronized free list without calling Vulkan on that pool. The next
borrower resets a retired buffer before beginning a new recording. A
secondary remains retained by its parent payload until completion or
discard. Submission fences return to their pool at completion.

Live descriptor snapshot and retained-value occupancy belong to the command
context and change in the same operation that commits insertion, eviction,
frame clear, or context reset. Graphics pipeline deletion releases its pending
parameters; context-owned compatible set snapshots survive until bounded eviction
or clear. Failed candidates and cache
hits are occupancy-neutral. Statistics reset preserves these exact live totals
while clearing accumulated counters; production cache mutations do not derive
them by traversing every pipeline state.

## Statistics and Reset

`FDynamicRHI::RHIGetMemoryStatistics` returns a non-waiting,
backend-neutral `FRHIMemoryStatistics` snapshot. Per allocation class it
reports live allocation count/bytes, peak live bytes, allocation count/bytes,
failures, dedicated allocations, largest allocation, arena capacity/live/high-
water bytes, reuse, overflow, oversize, and exact-wait counts. The snapshot also
contains VMA heap usage/budget, upload/readback operations and bytes, GPU wait
count/time, and native retirement pending/high-water/released/token-lag values.

`RHIResetMemoryStatistics` clears interval counters without changing ordering
or freeing resources. It preserves live allocation gauges, arena capacity/live
bytes, descriptor live occupancy, retirement pending depth, and the current
heap snapshot. Reset peaks restart from their corresponding live value.

The consolidated `FRHIDiagnosticSnapshot` composes this value unchanged and
mirrors its retirement fields into the Completion section for attribution. Its
single reset boundary delegates back to this authority; it does not maintain a
second memory counter store. See
[RHI Diagnostics and Conformance](RHIDiagnosticsAndConformance.md).

## Shutdown and Failure

Queue submission prepares its tracker entry, payload vector and fence ownership
before calling Vulkan. The successful commit allocates no ownership storage.
If the native call fails, its payloads and fence remain quarantined; neither
the signal value nor normal retirement is published. Device teardown stops
native work (or observes device loss), then destroys quarantined fences without
reset/reuse and detaches payloads before destroying their command pools.
Outstanding sync point metadata becomes terminal failure, never synthetic success.

Shutdown stops new work through the existing executor contract, drains CPU
replay, waits all published completion tokens, destroys command contexts and
completion-aware arenas/pools, clears deferred native resources, then destroys
VMA, queues, fences, and the device in dependency order. No completion callback
or reusable page outlives its device.

Allocation, transfer-page, descriptor-pool, and structural-cache candidate
failures publish nothing and leave earlier candidates usable. Submission,
state-contract, presentation, and device-loss failures retain their established
terminal behavior.

## Related Documentation

- [RHI command execution](RHICommandExecution.md)
- [RHI resource transitions](RHIResourceTransitions.md)
- [RHI resource views and transfers](RHIResourceViewsAndTransfers.md)
- [Graphics state and bindings](GraphicsStateAndBindings.md)
- [Viewport rendering](../Pipeline/ViewportRendering.md)
- [RHI diagnostics and conformance](RHIDiagnosticsAndConformance.md)
- [RHI and Vulkan backend evolution roadmap](../../../Roadmaps/Archive/2026-08/RHIAndVulkanEvolution.md)

## Related Code

- `Engine/Source/Runtime/RHI/Public/DynamicRHI.h`
- `Engine/Source/Runtime/VulkanRHI/Private/VulkanCompletion.h`
- `Engine/Source/Runtime/VulkanRHI/Private/VulkanCompletion.cpp`
- `Engine/Source/Runtime/VulkanRHI/Private/VulkanMemory.h`
- `Engine/Source/Runtime/VulkanRHI/Private/VulkanMemory.cpp`
- `Engine/Source/Runtime/VulkanRHI/Private/VulkanTransferArena.h`
- `Engine/Source/Runtime/VulkanRHI/Private/VulkanTransferArena.cpp`
- `Engine/Source/Runtime/VulkanRHI/Private/VulkanDescriptorSets.cpp`
- `Engine/Source/Runtime/VulkanRHI/Private/VulkanBuffer.cpp`
- `Engine/Source/Runtime/VulkanRHI/Private/VulkanDevice.cpp`
- `Engine/Source/Runtime/VulkanRHI/Private/VulkanDiagnostics.cpp`

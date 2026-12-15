# Vulkan Memory and GPU Completion

Summary: Define stable RHI memory statistics and Vulkan allocation, transfer,
GPU-completion, reuse, destruction, and shutdown contracts.

Modules: RHI, VulkanRHI

Scene-data owners register a successful graph's terminal GPU completion before
retiring Primitive/Instance allocations. Reuse waits for actual drawing and
culling reads, including every using queue, rather than only upload completion
or a CPU generation check. Abandoned or failed graphs supply no successful join.
See [GPUScene retirement](../Scene/GPUScene.md#retirement-and-recovery).

## Completion Domains

Context `Finalize()` seals recording and returns a uniquely owned payload; it
does not submit native work. `FVulkanSubmissionCoordinator` is the single
native submission entry on the existing RHI thread. Explicit flush, frame end,
presentation, readback and bounded allocator pressure use that entry. Contexts
never submit one another directly. Payloads carry their own reserved sync point,
recorded storage and timing-query references, so a later reservation cannot
change an earlier payload's completion identity. Logical submission sync points
bind once to the recording payload's private reservation, never the queue's latest reservation, including when multiple
contexts interleave on one queue. Payloads retain every coalesced logical object;
callers keep their original references without resolving another handle.
Discarding an unsubmitted payload cancels its sync point and resets its command buffers; ambiguous native
submission failure transfers ownership to quarantine instead of this path.

The coordinator owns sealed, pending payloads between submission scopes.
Enqueueing a context seals its current recording without submitting native work.
Explicit submission, presentation, and readback drain these
payloads together with participating contexts. Cancellation and device shutdown
discard queued recordings while their context command pools still exist.
These submission paths seal all participating contexts before submitting a batch.
It validates dependency authority and success state, includes implicit queue-local
reservation order, and constructs a deterministic topological order before native
submission. Each physical timeline also preflights its ordered pending prefix;
an earlier pending reservation outside the batch rejects the entire batch before
any queue submits, including independent work on other queues. Submitted and
canceled reservations do not create missing-work failures. RHI
`CanSubmitBatch` only observes admission; it never marks sync points submitted.
Pending producers must belong to the same batch; missing producers
and dependency cycles reject the batch and discard its unsubmitted payloads.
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

CPU executor serial completion and Vulkan queue completion are different
proofs. An executor serial proves replay and release of executor storage ownership;
it never proves that the GPU has stopped referencing native resources.

The default Vulkan topology has one ordered graphics/present queue; diagnostic
provisioning can add an independent compute queue. Backend payload creation
reserves a monotonically increasing completion token; logical signal creation
during command recording reserves none. Successful `vkQueueSubmit` associates
a consecutive group on one physical queue with one pooled fence. A new
semaphore or completion wait starts another group. Each payload keeps its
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
conservatively captures the last reserved sync point from every physical queue;
the default topology contains one queue. The numeric graphics token is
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

`FVulkanUniformBuffer` directly owns its current `FVulkanUniformAllocation`:
a mapped page buffer, offset, padded size, typed interval reservation, and
native-resource references. Initialization is lazy on first binding; subsequent updates replace
the allocation during ordered RHI replay and release the command's CPU bytes.
An allocation is immutable after publication. Uniform pages use concurrent
sharing across provisioned queue families, so every consuming queue reads the
same allocation without per-queue copies or ownership transfers.

Uniform pools use 4 MiB normal pages, grow on demand, and use dedicated larger
pages when needed. Offsets and padded sizes respect binding and noncoherent
atom alignment. Pool growth never submits an active render pass. Native
allocation failure is terminal. Native page capacity stays charged through
teardown. Ordinary structured and byte-address buffers use native allocations
and ordered uploads; there is no separate Storage binding pool or CPU shadow.

`FVulkanUniformBufferAdmission` owns thread-safe interval reservations; each
reservation contains one slot. `FVulkanUniformBufferPool` materializes native
pages on the RHI lane. `FVulkanUniformBufferBindings` resolves captured allocations
into descriptors. Reservation probes are private Vulkan test helpers and are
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
ranges. Pending uniform uploads, graph sources, native buffer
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
and retains the physical range. Split barriers and cross-queue ownership
transfers capture and retain the same physical version through their paired
operations. Reuse requires both released CPU/recording/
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
in-flight native pool reset. Command buffers and submission fences return to
their pools directly from completion-tracker retirement, not from a frame-age
path.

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

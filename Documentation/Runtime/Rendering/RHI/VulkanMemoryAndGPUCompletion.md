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
submission entry for the RHI owner. Explicit flush, frame end,
presentation and readback use that entry. Contexts
never submit one another directly. Each payload holds a recording sync point,
the additional sync points supplied at replay, recorded storage and timing
queries. All its points receive the same accepted value. Discarding an
unsubmitted payload returns command buffers and descriptor pools, drops
allocation owners, then cancels its signals under one submission lock. Ambiguous native
submission failure transfers ownership to quarantine instead of this path.

One context owns one open payload. Within an explicit GPU submission,
recording advances through Wait, Acquire, Execute, Release and Signal.
An acquire prefix collects the waits of consecutive resource handoffs.
Native waits apply before the first acquire barrier. A new dependency
after ordinary work seals the prefix, even inside the same submission.
A covered wait needs no extra boundary and cannot reopen the prefix.

Consecutive resource releases share a pinned producer point. Ordinary
work after a release seals the payload. An explicit execution signal
closes the release suffix so a later release cannot delay that signal.
Outside explicit scopes each handoff uses ordinary execution and an
individual release signal. Sealing enqueues work without flushing the
device or closing the caller's logical submission. Recording storage and
logical completion tokens attach without advancing the phase. Wait-only
and signal-only payloads need no command buffer or graphics state restore.

Payload waits are private to the backend. Recorded submission scopes
select the queue and publish completion. Transition Begin and End provide
the GPU dependency, including when the producer is still pending.

An [execution-only transition](RHIResourceTransitions.md#split-transition-contract)
captures the producer payload's exact sync point at Begin. End adds that
point as a dependency of the first dependent payload. Multiple transitions
may share a producer and still own separate validation fences. Queue-local
participation uses an all-commands execution barrier with no memory accesses.
No resource ownership transfer or event is needed for this path.

The coordinator owns sealed, pending payloads between submission scopes.
The executor collects independent primary results in translation order,
preceded by the serial prefix. Queue changes may seal the outgoing encoder.
Explicit submission, presentation and readback hand off the participating
tails through the same device coordinator. Platform batches remain internal
to translation and submission. A caller cannot keep a finalized prefix
across a deletion boundary. Discarded recordings release their owners
while their context command pools still exist.

Like UE 5.8's ProcessSubmissionQueue and SubmitQueuedPayloads, the
submission owner routes payloads to physical queues, then visits those
queues in device order. Each queue drains consecutive ready heads and
submits that group before the next queue checks its dependencies.
Logical roles sharing a physical queue share a FIFO.

A wait on another queue requires driver acceptance of its producer.
A local wait can also use an earlier signal or alias from the same
group. The queue checks signal uniqueness within the group and rejects
forward waits on its own FIFO. No producer index spans requests.

Queue readiness determines the launch order even when replay order
would take the same number of native calls. For a graphics fork with
independent raster work, the first graphics submit can include that
work before compute launches. A raster wait on compute instead stops
the graphics queue until the compute producer is ready.

After progress or a new request each blocked head resumes at its
first unresolved wait. A cross-queue cycle and a missing producer
both leave blocked work at the acceptance boundary. The boundary
fails and the RHI owner cancels unsubmitted work outside the inbox
lock. Accepted prefixes remain with their queues and retire normally.

### Submission thread

On a dedicated RHI thread with timeline semaphores, the coordinator
starts one device-local `RHISubmissionThread`. Set
`DURIN_VULKAN_SUBMISSION_THREAD=off` before device creation to execute
the same queue loop on the RHI owner. Inline replay, fence fallback
and worker creation failure also use that path. Interrupt processing
has a separate switch. Neither device thread gains RHI replay privileges.

The RHI owner validates recorded access and appends requests to one
device FIFO. As in UE 5.8, admission has no fixed request count limit.
The first request in an empty FIFO wakes the worker. The worker keeps
the active request at the front while processing its payloads outside
the lock. Replay can append requests without waiting for driver calls.
A slow driver can therefore increase queued memory within a frame.

An unresolved cross-queue wait parks the head and its suffix while
other queues can submit. The worker keeps consuming later requests
until an acceptance boundary closes the prefix.

[Submission telemetry](../../../Development/Build/RenderingPerformanceBaseline.md#cross-batch-submission)
counts a stall only when a blocked head survives a full sweep. Additional
payloads increase the reported depth without restarting the timer. A
successful recheck ends the interval before native acceptance. The next
wait on the same head can open another interval. Failure closes remaining
stalls as abandoned. Request depth includes the active request. Observer
callbacks run outside the FIFO lock.

The worker builds native submit infos, calls the driver, publishes
accepted points and hands the payloads to interrupt processing.
The [executor boundary](RHICommandExecution.md#submission-and-completion)
covers CPU handoff. A point that remains pending at CPU fence
completion has no published timeline value. A later request can supply a missing
cross-queue producer while the RHI owner can still enqueue work.

Only the RHI owner enqueues. It records the last point handed off to each
physical queue, including requests still in the worker FIFO. A wait for
acceptance stops at its target. The worker wakes waiters after each native
group so a later driver call within the same request cannot hold up an
earlier point. If the FIFO empties with the requested point still parked,
the owner cannot supply another producer while waiting. It rejects the
unresolved suffixes and restores each tail to the last accepted point.
Waiting for an independent queue leaves those parked heads alone.

Observer replacement and worker shutdown drain the whole FIFO and check
all queues for unresolved heads. Inline submission checks for unresolved
heads before returning. Portable validation checks logical dependencies
at its own boundaries.

End-of-pipe markers use ordinary queue scheduling. A blocked head
keeps its marker behind it while other physical queues can advance.
Enqueueing the markers does not join the submission thread. Their
completion events and the preceding task govern retirement. Device idle
hands off the serial tail, waits for completion of each physical queue's
existing tail, then joins end-of-pipe tasks on healthy queues. UE 5.8
inserts a signal per queue in RHIBlockUntilGPUIdle. Durin reuses the
existing points because each payload already carries one.

Asynchronous copies retain their pending point and range without a local
join during replay. A synchronous readback waits on its own point. When
the driver accepts work, the producer links its payloads for interrupt
processing before publishing the queue's submitted value. An infinite
wait for that value therefore covers the handoff even without an interrupt
thread. Finite waits never join the worker.

Polling keeps pending and submitted ranges charged to the readback
budget. Completion permits publication. Canceling the result does
not release an in-flight allocation. An internal infinite wait for a
pending point first joins acceptance. After native handoff the executor
can detach encoder bindings, release its translation state and start
another replay. Each payload retains its own
[recorded dependencies](#payload-resource-ownership). Native deletion follows end-of-pipe markers ordered after the handoff.

Present waits for graphics queue acceptance before accessing the shared
native queue. The presentation engine waits on the rendering-done
semaphore. Resize and target release wait for maintenance1 present fences
and graphics completion, or use native queue idle when fences are unavailable.
`ErrorOutOfDateKHR` can leave queue operations pending even though the
presentation serial did not advance. The graphics timeline covers unpresented
acquisitions but cannot establish presentation completion by itself. Finite exact
waits can report Pending before acceptance. A worker exception stops
consumption and wakes the waiting owner. The next enqueue or wait
that joins the worker reports the error and returns unaccepted work
to the RHI owner for cancellation outside the lock. Already accepted
payloads remain with the physical queues.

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

Attach and detach the optional device submission observer on the RHI
owner. Dequeue, ordinary scheduling and native submit callbacks run on
the queue producer. Host wait callbacks run on the RHI owner and can
overlap native callbacks on other queues. Read a sample only after all
covered submissions finish.
Each ready queue group reports its payload count and CPU scheduling
interval before its first native call. A successful native submit reports the physical queue, first assigned value,
borrowed submit infos and host call interval. Values advance once per submit
info. The observer must never retain these views, allocate, throw or reenter
the submission path. Device idle measures the combined queue waits and
can overlap individual wait measurements. The observer also receives native queue wait and
interrupt publication wait intervals. Interrupt-thread work itself is outside
this trace. With no observer, submission and device idle take no extra clock
samples.

A resolved Vulkan timestamp interval carries the submission value of its end
query. A release can precede the logical batch signal when recording moves
from signal back to execution or from execution back to wait. Correlate wait
coverage with the actual producer payload. Keep the logical signal for the
full batch completion test. See the [submission measurement protocol](../../../Development/Build/RenderingPerformanceBaseline.md#vulkan-submission-measurements).

The executor completion event signals after CPU replay and release of executor
storage ownership. Native resources remain in use until their Vulkan queue
completion requirements are satisfied.

The default Vulkan topology has one ordered graphics/present queue; diagnostic
provisioning can add an independent compute queue. Recording leaves the physical
value at zero. After collecting a ready group, the queue assigns increasing
tokens as it constructs native submit infos. Consecutive
payloads on the same timeline-enabled queue can share one `vkQueueSubmit`.
The queue builds one submission plan per native call after validating the
dependency order. The default policy groups compatible command buffers into
a single submit info. In non-shipping builds set
`DURIN_VULKAN_MINIMAL_SUBMITS=off` before device creation to retain one info
per payload and restrict wait reduction to that payload. The reference mode
still batches consecutive infos into one call. Without timeline support each
payload retains its own submit and pooled fence.

On a driver reporting `VK_DRIVER_ID_MOLTENVK`, a timeline-enabled
end-of-pipe marker closes the native call and owns its pooled fence.
Ordinary payloads keep their timeline batching. The marker may follow
earlier infos in the same call. No later work can delay its fence.
The queue requires both the marker value and its fence before publishing
that marker. [MoltenVK queue submission](https://github.com/KhronosGroup/MoltenVK/blob/main/MoltenVK/MoltenVK/GPUObjects/MVKQueue.mm)
can encode semaphore signals on the GPU and signal the submission fence
from the Metal command buffer completion handler. The GPU value alone can
precede release of native references held for validation. This stronger
boundary protects every deferred handle type without a device idle.

The planner tracks the highest required value per physical producer within
one call. Only backend-owned timelines waited at ALL_COMMANDS participate.
A signal on the same timeline includes earlier producer work and an earlier
wait covers later consumer commands in submission order. Equal or lower
values need no second wait. A higher value or another producer starts a
new info at the first dependent payload. Every original dependency is
validated, including a wait removed by coverage. See the Vulkan rules for
[queue submission](https://docs.vulkan.org/spec/latest/chapters/cmdbuffers.html#vkQueueSubmit)
and [semaphore waits](https://docs.vulkan.org/spec/latest/chapters/synchronization.html#synchronization-semaphores-waiting).

Binary semaphores and commandless payloads keep separate infos. A transition
signal, logical submission signal, frame pacing point, readback or timing end
closes its group. No later command buffer can delay that signal. A group may
absorb a payload with a closing signal when no new wait is needed. This keeps
the first dependent command and the last signaling command in place.
Command buffers remain in recording order. Native storage and signal aliases
are prepared before submission. Each accepted info signals a consecutive
queue value shared by its member payloads and their logical signals.

Each payload embeds its queue link, token and optional fence. Successful submission
transfers ownership only after command buffer submission and timestamp
registration. An ambiguous native failure quarantines the entire attempted
group. Each queue publishes only its contiguous completed prefix. Only the last payload in a group publishes its value, after
all member command buffers and retained owners have retired and all timing
results have resolved. Later work blocked by a semaphore
can remain pending while earlier payloads retire. Diagnostic
`PendingSubmissions` counts queued payloads, including those
sharing a native call. Submission failure publishes no completion and is
terminal. Each physical `FVulkanQueue` owns its timeline, PendingInterrupt
FIFO and publication state directly. Aliased roles share the same queue
and the same completion authority. Queue IDs route exact waits.
Timeline object identity verifies ownership even when two timelines
have identical queue indices and values. The queue retains no numeric
device generation. Polling and
device teardown enumerate physical queues once. Native payloads may submit only
through their owning queue. When supported, each queue additionally owns a
timeline semaphore and signals a consecutive value at native submission.
Only accepted submissions bind those values to shared sync points. Cross-queue payload waits require accepted producer sync points
from this device; every success
dependency is validated before native waits are reduced to one maximum per
producer queue. Binary WSI waits/signals remain distinct and use zero values in
the mixed timeline submit descriptor. Native queue waits do not substitute for
resource access/layout barriers or exclusive-family ownership transfers.

A synchronous wait completes after queue publication. In inline mode the
waiting thread drives retirement. If a native wait returns before the counter
or query results become observable, the thread processes the queue again
within the original timeout. A zero timeout polls once. An infinite wait
does not report a timeout after the first wake. The
`SynchronousReadbackWaitsForPublishedCompletion` case in
`VulkanQueueQualificationTests` verifies 64 changing texture payloads per
execution mode without an intervening device idle.

In threaded timeline mode the device interrupt thread calls
`FVulkanQueue::ProcessInterruptQueue` on each physical queue. That method
retires the completed prefix and returns the next pending value, a borrowed
head fence when its value has passed, or an empty result when idle.
The thread combines those values into a device wait set. Submission wakes the
consumer at most once per batch when any empty queue gains a head.
Appending behind an existing head cannot change the active wait set.
The consumer drains completed prefixes, then waits on the remaining
heads using Vulkan 1.2 or KHR timeline operations. Multiple physical
queues also use a CPU timeline semaphore so a new queue head can
interrupt an existing wait. Single-queue devices omit that semaphore.
With no work the thread sleeps on the host wake counter. The snapshot precedes the queue scan so a concurrent commit
cannot be missed. The 10 ms native wait bound permits shutdown even when
device loss prevents signaling. A pending native fence takes priority over
already satisfied timeline values. The interrupt consumer waits for any
such fence, then rescans all heads. With multiple queues this wait is
bounded to 1 ms because a semaphore wake cannot interrupt a fence wait.
Inline waits keep the caller's deadline and use the same pending fence.
Only the retirement consumer borrows a fence until its next poll.

The native submission owner is the sole FIFO producer. It reserves a reusable node
before each native submit, links that group's payloads, then publishes
the group with a release increment of the pending count. The consumer
acquires the count before following links and decrements it on pop.
An append racing the last pop either observes zero and requests a wake
or leaves a positive count for the next peek. A drained node serves as
the sentinel until the consumer advances its tail again. Only the producer
recycles nodes. Teardown requires exclusive access.

Submission and publication have separate locks. Submission serializes
acceptance and discard. Publication serializes completion
against failure and the blocking waiter. Only terminal failure needs both.
Upload reuse depends on lease expiration.
The completion token advances after release. The RHI executor is the only blocking waiter. Exact backend
waits observe publication through a condition variable and synchronize with
payload release. The same completion value serves sync point queries,
waits and diagnostics. Publication follows timing resolution, command
buffer return and payload destruction. Inline execution, disabled
interrupt processing and fence fallback keep polling and native waits on
the RHI executor. No queue has two publishers.

### Payload resource ownership

UE 5.8 separates two lifetimes. `FVulkanQueue::ProcessInterruptQueue`
in `VulkanQueue.cpp` destroys completed payloads.
`FDeferredDeletionQueue2::ReleaseResources` in `VulkanMemory.cpp` uses
`EnqueueEndOfPipeTask` for deferred native destruction, joining queue
sync points. Durin follows this split through its submission coordinator. A wrapper reference count alone cannot authorize native
destruction.

A primary payload used to keep a second strong-reference table for
ordinary wrappers, including descriptor slots and restored buffer bindings.
That held wrappers until GPU completion. Their destructors then captured
all outstanding queues for each native handle, potentially including work
recorded after the original use. The replay owner and validation records
already cover CPU translation. Pending bindings retain their own resource
views. Native deletion protects handles after wrappers die.

`FVulkanCommandListContext::GetPayload` still captures the command's shared
owners after phase rollover. An event transition can destroy its event
directly, a timing reservation can cancel recording, and an attachment
owner can cover an entire pass. Mapped write ranges, transfer and uniform
slices, queries, descriptor pools and secondary results need independent
retention because their storage can be recycled while its native handle
remains valid. Restored bindings register mapped ranges on the new signal.
The secondary's recorded ownership pointers require its translation
lease through collection. Manual opaque leases also remain supported.

### Native deletion batches

1. Final `FRHIResource::Release` queues a wrapper. Ordered RHI deletion
   gathers and destroys wrappers until the queue is empty. Vulkan
   destructors enqueue handles and optional allocations in producer order.
2. `RHIProcessDeleteQueue` detaches the incoming vector under the deletion
   mutex. It collects one end-of-pipe boundary for that entire batch
   outside the mutex. A concurrent enqueue belongs to the next batch.
   The replay owner transfers the batch to the submission coordinator.
3. `FVulkanSubmissionCoordinator::EnqueueEndOfPipeTask` creates one empty
   signal payload per physical queue, independent of recording count.
   It installs the continuation before dispatch so rejection closes the
   events and preserves ownership. A single request routes the markers
   through the same physical queue FIFOs in threaded and inline modes.
   Cancellation of any marker makes the task report failure.
4. Each marker closes a task event after payload release and publication.
   With an RHI thread the deletion task depends on all events and the
   preceding task. A worker destroys native handles outside the queue locks.
   Inline replay can outlive the task scheduler. Its coordinator retains
   callbacks in FIFO order and drains the ready prefix after queue polling
   or device idle. An incomplete marker stops the poll without waiting.
   Both paths preserve the completion order across physical queues.
5. On queue failure, keep native handles for teardown. Stop consumers,
   release quarantined payloads and drain pending retirements before clearing
   remaining handles and destroying the allocator.

UE 5.8 gathers normal wrapper deletions at submission and can drain
recursively on a flush. `Submit_Close` calls `RHIProcessDeleteQueue`.
The base hook is empty. UE Vulkan processes its deferred queue in the
end-frame path in `VulkanRHI.cpp` after an optional frame delay. Durin
uses the hook to include handles created by the current destructor pass
and does not delay eligibility by frame number.
Both implementations order destruction through the previous task and
fresh queue signals. Explicit `RHICollectCompletedResources` closes the
executor submission and hands off any replayed serial tail through the
decorated context before flushing wrappers. It leaves undispatched commands
on the recorder and does not wait for GPU idle.

`OneMarkerPerDeletionBatchIgnoresUnboundSignalIdentities` checks that an
unused signal cannot stall a deletion batch and an empty pass adds no
marker. `DeletionOrdersSharedBufferAfterSerialTail` checks the queue order
for both explicit collection and a normal deletion close.
`SubmissionPublishesTokenAndRetirementWaitsForItsFence` checks that a
buffer wrapper can die before its native allocation becomes eligible.

Submitted payloads, [GPU resource leases](RHICommandExecution.md#ownership-through-replay), command buffers, and fences stay
owned by their physical queue until their sync point retires. Native buffers,
images, views, samplers,
pipelines, layouts, framebuffers, descriptor objects, and other deferred
handles retire through the ordered task chain. The numeric graphics token is
retained for graphics-only transfer/timing policy and diagnostic lag, not as a cross-queue
comparison. Frame number, CPU serial, cache age, and object age are
not GPU-lifetime evidence. Present fences and semaphores remain owned by each
viewport's frame resources because presentation completion is a distinct WSI
contract.

Ordinary maintenance requests no GPU wait. Blocking is limited to a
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

`FVulkanUniformBufferAdmission` owns thread-safe interval reservations.
Each page stores ordered, disjoint free ranges. First fit advances the
start of a range or consumes it exactly. Consecutive allocations from a
packed page only visit its free tail. Fragmentation can still require a
scan of the holes. The last shared owner releases one aligned slot and
merges it with either or both adjacent holes under the admission lock.
Frame boundaries and command-list completion alone cannot free a slot
retained by an older submission. `FVulkanUniformBufferPool` synchronizes page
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

Host-coherent writes skip explicit flush. Other flushes and invalidations
use one mapped-range normalizer. It aligns the start down
and end up to `nonCoherentAtomSize`, clamps the tail to the allocation, and
preserves the requested observable byte range. Readback always waits before
invalidate and copies into caller-owned CPU storage before releasing its range.
The VMA result from each flush or invalidate is checked at this memory-manager
boundary. Failure reports the allocation class, requested and normalized
ranges, and native result, then terminates the current execution path; upload
or readback cannot continue with stale mapped data.

## Transfer Arenas

The device owns two persistently mapped arenas:

| Arena | Normal pages | Oversize rule |
| --- | --- | --- |
| Upload | 8 MiB each, four cached pages / 32 MiB after idle collection | Reuse a whole mapped page of the same size on the same physical queue. Cache up to 96 MiB idle. |
| Readback | 4 MiB each, at most two pages / 8 MiB | A request larger than 4 MiB receives one tracked allocation. |

Suballocations align to at least 16 bytes, the noncoherent atom size, the
required copy-offset alignment, and the texture block size where applicable.
Free intervals split and coalesce. Each live range exposes an allocation lease
retained by both the CPU range and its recording payload. Retiring or destroying
the CPU range cannot free an interval while a payload still retains it. Reuse
requires lease expiration, including after unsubmitted payload cancellation;
failed submissions keep their leases in quarantine. Each page has physical-queue affinity;
fully free pages may be replaced for another queue.

The upload arena tries available storage before polling queues. On a miss
it polls, reclaims expired leases and retries before growing. Allocation
never submits work or waits for a producer. Free intervals merge with
adjacent neighbors in place. Each extra regular page increments the
overflow counter. Collection trims free regular pages above four.

Like UE 5.8's FStagingManager, the oversized upload path matches the
exact size within one memory class and retains completed mappings for
two more frames. The upload arena advances its age at frame-end collection.
A cache hit starts a new lease. A later retirement gets a new age.
Durin also evicts the oldest free mappings above the idle byte budget,
even during frameless replay. Larger requests still work and release
their pages on reclamation. Unleased cancellations release dedicated
pages immediately. Active pages are outside idle limits. Native destruction
follows deferred deletion.

Upload arena capacity counts logical page sizes including in-flight and
cached dedicated pages. Oversize counts requests, including hits. Use the
transfer upload allocation count to distinguish new backing allocations.

Dynamic bindings retain their own multiple-use tracking. Explicit byte
budgets remain hard limits. Arena teardown drains submitted queues
before destroying native pages. Actual native page allocation errors,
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
the full logical capacity, aligned to at least the device's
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
page storage. Each slice retains the page, offset and full logical size.
Only the locked bytes become defined. Vulkan refreshes active bindings
on replacement and retains older slices through their last GPU use.
A patch copies from staging at the destination slice offset after ordering
prior users. A pool miss uses the original allocation with the same GPU
copy ordering. Neither case needs a CPU prefix copy or interval restore.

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
and retains the physical range. For discard-capable buffers the local
[split transition](RHIResourceTransitions.md#split-transition-contract)
records a full barrier at End and retains the current range there.
Cross-queue transitions pin the physical version at the first Begin.
The release payload and the acquire payload each register a GPU use of
that version even if the logical buffer has since been renamed. Reuse requires both released CPU/recording/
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
GPU wait. `Vulkan.Completion.WaitNative` measures native timeline or
fence waiting. `Vulkan.Completion.WaitInterrupt` measures waiting for the
completion thread. The legacy internal FrameFenceWait counters cover these
paths and feed GPUWaitCount and GPUWaitNanoseconds. `WaitForSyncPoint`
attaches the physical queue index and target token while Tracy is connected.
Public uniform/storage ranges remain resource/offset/size values, and
native backing offsets stay private.

Descriptor pools are grouped by the number of sets and the complete counts
of core Vulkan descriptor types for one allocation. Layout creation
interns exact requirements into backend-local 32-bit usage IDs, separately
for individual sets and the full layout. Hash collisions compare full
keys. A context caches typed pool pointers by ID. The container owns
the typed pools and the context clears its borrowed pointers on handoff.
A group starts with
32 allocations, then grows by 64 and thereafter by 128 allocations per pool.
An allocation may span several sets. Only the current pool is tried on
the hot path. Exhaustion advances the cursor. An allocation failure in
a fresh pool is terminal. Callers supply the handle storage.

Each container has a ceiling of 2,097,152 native sets, derived from the
former 32 pools times the maximum 65,536 sets per pool. Unused tails and
inactive groups are released on eligible reset. Each command context acquires
an exclusive container from the device descriptor pools manager on the
first allocation. Graphics and compute recorded together use that container.
Other contexts and concurrent workers acquire separate containers.

Sealing a primary moves its container to the payload and clears the current
graphics set array without visiting inactive PSOs. Logical parameters and dynamic offsets
survive. A secondary transfers its container through the render pass child
to the parent payload. A new recording can allocate immediately, including
before another `BeginFrame`. No descriptor lease lookup or GPU wait occurs
at a bind or frame boundary.

The physical queue retires submitted payloads after their queue
prerequisites complete. Payload destruction returns containers after
successful retirement or cancellation of unsubmitted commands. Failed
submissions keep containers unavailable through device teardown. The
manager resets pools before publishing the container for reuse. End-frame
collection selects at most one unused container when more than two
collection cycles have elapsed since acquisition. Age never makes an
in-flight container eligible. A background task destroys the detached
container outside the lock. Collection defers a new deletion while that
task runs. Manager teardown joins it before destroying the device.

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
water bytes, reuse, overflow and oversize counts. Vulkan leaves the
arena wait counter at zero. The snapshot also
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

Queue submission prepares the payload links and optional fence ownership
before calling Vulkan. Handoff allocates no ownership storage.
If the native call fails, its payloads and any fallback fence remain quarantined; neither
the signal value nor normal retirement is published. Device teardown stops
native work (or observes device loss), then destroys quarantined fences without
reset/reuse and detaches payloads before destroying their command pools.
Failure wakes publication waiters. Outstanding sync points report failure or device loss
and cannot authorize reuse.

Shutdown stops new work through the existing executor contract, drains CPU
replay, stops the submission thread and waits for native device idle and
payload retirement before joining the interrupt thread and
destroying command contexts and completion-aware arenas/pools. It clears deferred native resources, then destroys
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
- `Engine/Source/Runtime/VulkanRHI/Private/VulkanQueue.h`
- `Engine/Source/Runtime/VulkanRHI/Private/VulkanQueue.cpp`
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

# RHI Resource Views Plan

Summary: Adopt the UE SRV and UAV resource hierarchy for buffers and textures and preserve binding intent from shader reflection through validation and native execution.

Last reviewed: 2026-12-26

Status: Archived
Completed: 2026-12-26

## Current Status

Vulkan Stages 6 through 23 and renderer Stage 24 are complete.
Stages 2 and 5 passed on macOS on 2026-12-26. The typed SRV/UAV access
contract is ready for [validation replay](../../RHIValidationArchitecture.md#stage-6-replay-cross-queue-dependencies).

### Metal qualification for Stages 2 and 5

Tested `a7299e722` plus Apple test changes on Apple M4, macOS 27.0.1,
`MacOS-arm64-Debug-DurinEditor`, outside the sandbox. Separate processes
used `DURIN_RHI_VALIDATION=on` and `off` with existing workspace caches.
No cache purge or performance qualification was required.

- Reused the Stage 8 build and passing targets in
  `Build/ValidationMac8-{on,off}.xml` for MetalBindingPlanTests,
  MetalSceneQualificationTests, MetalSkyLightingTests, RHIResourceViewValidationTests,
  RHICommandListTests, RHIResourceTransitionValidationTests, RHITransferValidationTests,
  RenderContractTests, RendererRDGAllocatorTests and RendererSceneContractTests.
  Their runtime, fixtures and settings match this revision. Only Metal test
  inputs changed. The unrelated ViewportTests failures remain recorded in
  the validation plan. Scene tests compare attachments, culling counts and
  fallback in inline and threaded Metal and Vulkan runs. Sky tests compare
  captured and specified lighting. The Windows directional shadow baseline
  below owns scene occlusion readback. CPU negatives cover view roles,
  ranges, aspects and binding mismatches independently of native validation.
- MetalShaderCookIntegrationTests and MetalShaderQualificationTests passed
  in `Build/ViewsFinal-on.xml` and `Build/ViewsDevice-off.xml`. The former
  report also contains a superseded headless failure from using a whole-resource
  transition for one mip. Material tests now select the compiled surface
  entries and check current GBuffer channels, unlit emission and mask discard.
  The culling fixture stages both shader includes and checks visible IDs and
  indirect counts. The cooked library loads without its producer.
- MetalRHIHeadlessTests passed in `Build/ViewsDevice-{on,off}.xml` after the
  range correction. A 16-byte buffer offset, storage write followed by sampling
  on one texture, attachment clears and independent transfer readbacks passed.
  The delayed native blit checks equivalent cache lookups, distinct mip widths,
  replacement while blocked, exact bytes after cache release and eventual
  release of the original view and parent.
- The sole subsequent change added FMetalRHIViewTests.RejectsUnsupportedShaderViews.
  It passed separately in `Build/ViewsNegative-{on,off}.xml`. Both formatted
  buffer roles terminate at the Metal boundary. Sampled cube arrays, storage
  volumes and multisampled textures fail capability checks. No unsupported
  hardware path is counted as a successful draw.

### Renderer cache lifetime

Stage 24 builds on 0117bfa2d. UE 5.8 RenderCore/Private/RenderResource.cpp
uses explicit resource initialization and release. RenderTargetPool.cpp:650
empties pooled targets and deferred deletes in FRenderTargetPool::ReleaseRHI.

- Removed the renderer device generation, device invalidation command path,
  startup recreation callbacks and per-slot device checks. Shader reload
  and manual retry remain independent. Both invalidate preparation and
  request global shader compilation. The Texture Editor retains ownership
  of its preview slot.
- The RDG allocator no longer takes a coordinator or checks versions at
  acquisition. Release_RenderThread explicitly empties both pools after
  asynchronous execution drains. Descriptor matching and GPU retirement
  still gate reuse. The allocator regression test verifies reuse across
  executions and fresh allocation after explicit release.
- Scene uniform updates follow dirty collection changes. Spline resources
  initialize on primitive insertion. Removed device-only view history
  discontinuities. Camera cuts, manual invalidation, shader changes,
  resize and normal teardown keep their existing responsibilities.
- Durin keeps its renderer-owned shutdown sequence and development retry
  commands. It has no runtime device rebuild path. Native device loss
  remains terminal. GPU completion and resource retirement are unchanged.

#### Stage 24 correctness and builds

Win64 Debug passed 704 cases across 16 targets (89.42 s). Coverage included
resource creation, RDG pooling, shader reload, manual retry, spline meshes,
material collections, GPUScene, editor preview and grid, shadows and clouds.
The first combined run reported an access violation in
RendererResourceReloadVulkanTests after shader reload and thread exit
messages. No dump was available. Three independent reruns and the complete
16-target rerun passed without source changes. The cause remains unknown.
Win64 Debug all and Win64 Shipping Renderer built.

#### Stage 24 separate rendering measurements

Win64 Release MaterialCollectionRenderQualificationTests measured CPU time
in RenderViewFamily_RenderThread at 192 x 108 with 30 warm-up frames and
120 samples per run. Each revision ran in its own process.

| CPU time (microseconds) | Run 1 | Run 2 | Run 3 |
| --- | ---: | ---: | ---: |
| Before median | 259.7 | 347.8 | 405.2 |
| After median | 239.1 | 229.5 | 280.5 |
| Before p95 | 439.7 | 654.8 | 674.7 |
| After p95 | 394.9 | 371.7 | 404.7 |

The baseline varied considerably. This whole-view measurement cannot
isolate the removed cache checks or establish a sustained speedup.

### Payload sync points and one completion value

Stage 23 builds on 889cdf35a. UE 5.8 VulkanSubmission.h defines the
intrusive FVulkanSyncPoint. VulkanSubmission.cpp:853-857 dispatches the
events held by Payload->SyncPoints. VulkanQueue.cpp:508-553 checks the
queue counter and retires the ready prefix.

- Removed FRHIGPUReservationState, its per-submission shared allocation,
  the association mutex and the Attach/GetReservation interface. The
  recording owner registers each original signal once. The existing
  recording lease excludes discard during replay. Readers acquire the
  published queue binding without taking a signal lock.
- Vulkan keeps one recording point for uploads and implicit work plus
  the logical points added to the payload. The submission planner indexes
  all points by identity. This preserves same-payload dependencies, exact
  pressure targets and cross-queue waits before values exist. Acceptance
  gives every point on a payload the same value. Discard cancels them all.
  Metal registers the incoming signal directly, keeping its ordered
  submission checks and out-of-order callback handling.
- The device timeline counter is sampled for native readiness. After
  timing resolution and payload release the consumer advances one
  software completion value. Waits, queries and retirement now agree.
  Removed the second Vulkan completion counter and one publication lock
  acquisition per payload. No queue lock spans destruction.
- Unlike UE's GraphEvent dispatch, Durin uses the queue watermark for
  metadata queries, finite waits and retained signal outcomes. One shared
  state per physical queue preserves authority across device replacement
  and records failure without walking accepted payloads. The unassigned
  recording map still protects deferred release. No native handle is
  retained by a sync point. Public RDG submission calls remain unchanged.
- Removed DeviceGeneration from queue capabilities and completion
  coordinates, along with its global allocator. Queue IDs route operations.
  Timeline identity establishes ownership and stays unique while a signal
  exists. Retirement keeps exact points even across equal coordinates.
  Renderer resource-cache versions are independent and unchanged.

#### Stage 23 correctness and builds

The Stage 22 set plus RenderContractTests, RendererSceneContractTests and
RendererRDGAllocatorTests passed with 925 cases each under Win64 Debug
defaults (81.29 s) and RHI validation off (67.71 s). Tests cover signal
identity at replay, shared accepted values, independent queue authority,
shutdown, reference release and publication after owner destruction.
Win64 Debug all and Win64 Shipping VulkanRHI built. Metal registration
and ownership checks were migrated by source inspection only. This
Windows host cannot build or run the Apple backend.

The interrupt-off run passed 137 cases (25.18 s). An intermediate
revision reported one VulkanQueueQualificationTests process crash
during scheduler restart. Its isolated rerun passed. The final revision
passed the combined run and three further isolated runs with interrupt
processing disabled. The cause of the earlier crash remains unknown.
Forced fence fallback passed 152 cases and skipped the 13 independent
queue cases (28.63 s).

#### Stage 23 separate handoff measurements

Release InterruptHandoff followed the Stage 22 protocol with the worker
active and Vulkan validation layer disabled. The three process medians
were 4.837, 4.944 and 5.596 ms CPU per 1,024 empty submissions. The final
drain medians were 1.2, 0.6 and 0.5 microseconds. The median across
processes decreased from 5.122 ms to 4.944 ms (3.5%). The third process
included two bursts above 8 ms. The runs overlap the previous range
and do not establish a sustained improvement or frame-time gain.

### Independent Vulkan submission and interrupt progress

Stage 22 builds on 49e5fa73c. UE 5.8 Core/Public/Containers/SpscQueue.h
uses a producer head, consumer tail and reusable nodes. VulkanQueue.cpp
assigns consecutive values at submission (lines 444-458), enqueues accepted
payloads (475) and retires the FIFO against a separate completion value
(508-553).

- Durin's private FPayloadQueue follows Enqueue/Peek/Pop with one reusable
  node per native submit. Reserve grows storage before the native call.
  The existing payload links stay within one batch. The atomic pending
  count publishes the batch and decides whether to wake the interrupt
  thread. The consumer advances its sentinel before recycling can occur.
  Storage stays at its high-water mark until queue destruction.
- Vulkan no longer uses the shared RHI Pending deque, preassigns public
  values or scans outstanding submissions. Only accepted work gets a
  value via MarkSubmittedInOrder. ObserveCompletedInOrder checks the
  next consecutive value. Unsubmitted cancellations cannot create holes.
  The general reservation path remains available to Metal and to
  callers that need out-of-order observations.
- Logical aliases, exact retirement prerequisites and queries surviving
  device destruction require shared signal metadata. The recording map
  also protects deferred deletion before acceptance. Terminal failure
  is visible through retained timeline state without a second list of
  in-flight work.
- QueueMutex is gone. Submission snapshots and completion publication
  use independent locks. Only failure takes both. The consumer still
  synchronizes with timed waits. Durin publishes the completed token
  after payload release, while UE can expose the native counter earlier.
  Serial fence lookup and post-stop quarantine cleanup remain exclusive.
  No public RHI call changed.

#### Stage 22 correctness and builds

The Stage 21 set of 12 Win64 Debug targets passed under default settings
(453 cases, 122.81 s) and with RHI validation off (453 cases, 73.16 s).
The new RHI test rejects skipped values and premature retirement, checks
unassigned cancellation and preserves completed signals across device loss.
The interrupt test drains eight successive bursts and checks both queue
progress values at each boundary. Both Vulkan targets passed with interrupt
processing disabled by default (25.45 s). Fence fallback passed 152 cases
and skipped 13 independent-queue cases (32.69 s). Win64 Shipping VulkanRHI
built. Metal device gates remain unverified on this Windows host.

#### Stage 22 separate handoff measurements

Release InterruptHandoff followed the Stage 21 protocol, with the
interrupt thread active and Vulkan validation layer disabled. The three
process medians were 5.463, 5.060 and 5.122 ms CPU per 1,024 empty
submissions. Final drain medians were 3.6, 3.4 and 3.3 microseconds.
The median across runs fell from 5.584 to 5.122 ms (8.3%). These short
runs measure submission overhead only. They do not establish frame-time
gains or isolate the cost of the old lock.

### Physical queue ownership

Stage 21 builds on d11e45c4e. UE 5.8 VulkanQueue.h:91-107,174 and
VulkanQueue.cpp:475,501-564 place timeline progress, PendingInterrupt
and interrupt processing on FVulkanQueue. Durin now follows that ownership
directly. The separate FVulkanCompletionTracker, its allocation, the device
and queue forwarding accessors and the extra device-generation copy are
gone. VulkanCompletion now contains only the device interrupt thread.

- Each physical queue owns submission, sync point authority, ordered
  interrupt retirement, timestamp resolution, waiter notification and
  quarantine. Aliased roles share one queue. The device coordinates
  wait-any, fallback polling and shutdown. Its idle wait already joins
  publication, so teardown no longer waits again before quarantine cleanup.
- GetLastSubmittedTimelineSemaphoreValue and GetCompletedTimelineSemaphoreValue
  follow UE naming. Durin reports logical progress even in fence mode.
  The completed value covers owner release. Diagnostics select graphics
  explicitly and clamp lag when publication precedes payload destruction.
  Retirement still checks the exact queue-qualified sync points.
- UE ProcessInterruptQueue takes a timeout and returns a payload count.
  Durin returns the next wait value in the same pass to avoid a second
  synchronized peek. WaitForSyncPoint owns targeted timeouts and failure
  results. The queue lock still protects the shared RHI timeline and
  intrusive FIFO. No public RHI or Metal contract changed.

#### Stage 21 correctness and builds

The Stage 20 set of 12 Win64 Debug targets passed under default settings
(452 cases, 80.49 s) and with RHI validation off (89.55 s). Both Vulkan
targets passed with interrupt processing disabled by default (27.02 s).
Fence fallback passed 152 cases and skipped the 13 independent-queue cases
(31.11 s). Win64 Shipping VulkanRHI built. An isolated test queue shares
graphics coordinates but has a distinct timeline. The live queue rejects
its signal. The isolated queue verifies timeout, failure and device loss
without submitting native work or forcing physical device loss.

#### Stage 21 separate handoff measurements

Release InterruptHandoff used the Stage 20 protocol with interrupt
processing enabled and the Vulkan validation layer disabled. The three
process medians were 5.567, 5.584 and 5.715 ms CPU per 1,024 submissions.
The corresponding final drain medians were 3.9, 0.6 and 3.9 microseconds.
These measurements fall within the Stage 20 CPU range and do not establish
a sustained performance improvement.

### Transfer allocation sync points

Stage 20 builds on 0e84b0604. UE 5.8 VulkanMemory.cpp:4503,4576
groups pending staging buffers by context sync point and checks that
point before reuse. Its temporary allocation blocks can retain multiple
sync points (4918,4940,5042). Durin's bounded staging arena tracks
intervals within pages. Each upload interval already has the sync point
of the recording payload. Pressure now uses this association directly.

- Removed GetAllocationUses, AppendAllocationUses and RetirementMutex.
  The interrupt thread never takes a lock for allocation lookup. The
  remaining queue lock serializes timeline mutation and FIFO links.
- A sealed producer and its exact prerequisites use the same submission
  ordering code as an ordinary batch. This removes a separate nested
  search for allocation owners and wait producers. The planner still
  indexes sealed recordings. An open producer or dependency requires
  normal context finalization.
- The wait covers payload release. External CPU leases still prevent
  reuse, failed payloads remain quarantined and shared dynamic bindings
  keep their own use sets. Public RHI and Metal contracts are unchanged.
- The arena still checks retired intervals for free space. Inline
  timeline waits use the token directly. Fence fallback can still search
  for an intermediate native fence by token. RHI sync points store no
  backend handle. The tail fence is directly accessible.

#### Stage 20 correctness and builds

The same 12 Win64 Debug targets passed under default settings
(452 cases, 70.06 s) and with RHI validation off (70.97 s).
VulkanRHIIntegrationTests and VulkanQueueQualificationTests passed with
interrupt processing disabled by default (24.24 s). Forced fence fallback
passed 152 cases and skipped the 13 independent-queue cases (28.44 s).
Win64 Shipping VulkanRHI built. Tests exercise full-page pressure, an
unrelated sealed suffix waiting on an open compute recording, reuse after
release, cancellation and retention by an external CPU lease.

#### Stage 20 separate pressure measurements

A temporary Release probe on the Stage 19 build kept submitted payloads
queued by disabling interrupt processing and avoiding polls. It compared
finding the only owner in the last payload and reading its coordinate
with reading the saved recording coordinate directly. Values are median
ns per lookup over seven measured repetitions of 4,096 lookups following
one warmup. These timings exclude native waits, submission and page reuse.

| Queued payloads | Owner search | Saved point |
| ---: | ---: | ---: |
| 1 | 270 | 51 |
| 64 | 719 | 60 |
| 512 | 4022 | 51 |

#### Stage 20 separate handoff measurements

Release InterruptHandoff on the final build used the Stage 19 protocol
with no probes. The first three process medians were 11.341, 12.791 and
13.455 ms per 1,024 submissions. A host check found 100% CPU utilization
and 16 build processes. After the build process count reached zero the
three repeat medians were 6.174, 6.265 and 5.435 ms. The Stage 19 reference
of 5.815 ms lies within that range. The empty submission test exercises
retirement without arena pressure and does not establish a throughput gain.

### Pending interrupt handoff at Stage 19

Stage 19 builds on d5d8c7204. UE 5.8 VulkanQueue.h:143 and
VulkanQueue.cpp:475,516,553 use a single-producer, single-consumer
PendingInterrupt queue. VulkanSubmission.cpp:217,379,385 handles wake
and waiting. Durin now transfers the same payload objects from a span of
owners to a per-queue FIFO. The interrupt thread alone pops successful
work in threaded mode. Shutdown owns any quarantined remainder after join.

The handoff removes several redundant steps while retaining RHI contracts.

- The payload carries its link, token and optional fence. This removes
  FSubmission, its submitted flag, the separate prepared tail, the temporary
  native pointer array and the empty-array failure sentinel. Native failure
  transfers ownership to a closed queue without allocating after submit.
- One queue lock protects value assignment per group, handoff and ordered
  timeline mutation. Driver queries, timing, pool reset and destruction
  occur outside it. Core lacks UE's TSpscQueue and the RHI timeline has
  shared ordered state. The intrusive FIFO reuses the timeline lock. A
  separate retirement lock protected rare allocation scans until Stage 20.
- The queue head changes on first enqueue. Only batches introducing a
  head need a kick. Unlike UE, single-queue devices can omit the CPU
  timeline semaphore because a new tail cannot change the native wait.
  Multiple queues retain the semaphore to interrupt a blocked wait.
- WaitForToken duplicated native waiting and was removed. UE sync point
  Wait uses a task event. Durin keeps bounded waits at the RHI boundary
  shared with Metal. The RHI executor is the sole blocking waiter and
  uses the same notification for release and failure. Failure must wake
  indefinite waits without granting reuse.

#### Stage 19 correctness and builds

The Stage 18 set of 12 Win64 Debug targets passed under default settings
(452 cases, 74.83 s) and with RHI validation off (68.97 s). The interrupt
progress test now also submits 128 consecutive payloads and checks that
waiting for the tail releases the entire prefix. The two Vulkan targets
passed with the interrupt thread disabled by default (25.79 s). Forced
fence fallback passed 152 cases and skipped the 13 independent-queue cases
(29.77 s). Win64 Shipping VulkanRHI built successfully. Failure coverage
uses the isolated tracker from Stage 18, without inducing hardware loss.

#### Stage 19 submission measurements

The separate Release InterruptHandoff test submits 1,024 empty payloads
individually on a single graphics queue and drains at the end. Temporary
RHI-thread probes measured lock acquisition (including uncontended cost)
and kick duration. Medians exclude the first of eight bursts per build.
The probes were removed for normal runs.

| Per burst | Stage 18 | Stage 19 |
| --- | ---: | ---: |
| Submission CPU ms | 10.578 | 5.901 |
| Queue lock acquisitions | 3072 | 2048 |
| Queue lock acquisition ms | 0.416 | 0.171 |
| Host wake calls | 1024 | 1004 |
| Native CPU semaphore signals | 1024 | 0 |
| Kick ms | 4.045 | 0.199 |
| Final drain ms | 0.0004 | 0.0031 |

The main saving in this workload is avoiding a driver signal. Empty
submissions exaggerate the effect compared with draw and dispatch work.

The final build without probes measured 5.815 ms CPU and 0.0045 ms drain.

#### Separate Stage 19 binding measurements

The Stage 18 Release binding protocol was repeated with probes removed.
Each entry is the median of five process medians in ms per 1024 commands.
Off and on select the interrupt thread. CPU excludes the final drain.

| Pipeline | Scenario | CPU off | CPU on | Drain off | Drain on |
| --- | --- | ---: | ---: | ---: | ---: |
| Graphics | Unchanged | 1.400 | 1.439 | 0.152 | 0.133 |
| Graphics | Partial change | 1.726 | 1.793 | 0.218 | 0.211 |
| Graphics | Pipeline reset | 1.884 | 1.988 | 0.189 | 0.181 |
| Compute | Unchanged | 2.475 | 2.568 | 0.271 | 0.255 |
| Compute | Partial change | 2.442 | 2.598 | 0.267 | 0.245 |
| Compute | Pipeline reset | 3.221 | 3.322 | 0.337 | 0.341 |

CPU medians remained higher with interrupts enabled. The unchanged
compute gap was 3.8% versus 8.7% in Stage 18. Five drain medians fell.
These short measurements overlap in range and include a drain per sample.
They cannot isolate scheduling effects or establish sustained frame gains.

### Dedicated Vulkan interrupt processing at Stage 18

Stage 18 builds on ff9eed5fc. UE 5.8 VulkanSubmission.cpp:154,217,385,644
and VulkanQueue.cpp:505 provide the reference for startup, wake, queue
draining and payload retirement. A single device thread processes physical
queues in threaded timeline mode. It sleeps when idle and waits for any
queue head or a CPU timeline signal while work is pending. The submitter
wakes it once per batch. Inline, fence and disabled modes retain RHI-side
completion. Set `DURIN_VULKAN_INTERRUPT_THREAD=off` before startup to compare.

- Submission remains on the RHI executor. The interrupt thread can own a
  payload only after native submission, command buffer state changes and
  timing registration. It resolves each query generation once, publishes
  the queue prefix and returns command buffers, pool containers and leases.
  Command buffer reset still requires exclusive access by the pool borrower.
  Shutdown waits for publication and joins before destroying native owners.
- Durin reuses the per-queue tracker for UE's PendingInterrupt role.
  A queue mutex and condition variable support exact timeouts, failure
  notification and allocation-owner release. This preserves preallocated
  quarantine on ambiguous native failure and CPU-side sync point observers.
  GPU completion can precede the return from a CPU flush. Tests requiring
  a live lease must sample before submission or hold GPU work explicitly.
- Durin uses its threaded RHI mode instead of UE's TaskGraph worker
  threshold. Core rejects non-default thread priority, so the interrupt
  thread uses normal priority. UE's separate submission thread is outside
  Stage 18. Public RHI and the 64-bit resource identity contract are unchanged.

#### Stage 18 correctness and build evidence

Win64-Debug-DurinEditor passed the same 12 correctness targets as Stage 17
with default RHI validation (69.13 s) and validation disabled (68.58 s).
VulkanRHIIntegrationTests and VulkanQueueQualificationTests also passed
with interrupt processing disabled by default (25.15 s). The focused test
explicitly selects both modes. It checks progress without RHI polling,
timestamp readiness, lease release, pool reuse and shutdown with a final
submission. An isolated tracker injects failed and device-lost states
during a timed wait and checks that neither grants retirement. Physical
device loss was not induced.

Forced fence fallback passed 152 cases across VulkanRHIIntegrationTests,
RendererSceneVulkanTests and EditorGridVulkanTests (28.91 s). The 13
independent-queue cases require timeline semaphores and skipped in this
configuration. Win64-Shipping-DurinGame built VulkanRHI.

#### Separate Stage 18 performance observations

Win64 Release, GTX 1060 6 GB, threaded RHI, Vulkan validation layer off.
Five short BindingUpdateAndSubmission invocations per mode alternated
pair order. Each cell is the median of five process medians in ms per
1024 commands, combining direct and indirect runs. CPU ends at the RHI
flush. Drain measures the following RHIBlockUntilGPUIdle call separately,
including scheduling, remaining GPU work and completion processing.

| Pipeline | Scenario | CPU off | CPU on | Drain off | Drain on |
| --- | --- | ---: | ---: | ---: | ---: |
| Graphics | Unchanged | 1.442 | 1.468 | 0.159 | 0.125 |
| Graphics | Partial change | 1.724 | 1.866 | 0.226 | 0.207 |
| Graphics | Pipeline reset | 1.924 | 1.975 | 0.206 | 0.176 |
| Compute | Unchanged | 2.434 | 2.645 | 0.274 | 0.240 |
| Compute | Partial change | 2.587 | 2.723 | 0.292 | 0.246 |
| Compute | Pipeline reset | 3.311 | 3.386 | 0.337 | 0.319 |

All six drain medians fell and all six CPU medians rose. Unchanged
compute CPU rose 8.7%. Its process medians ranged from 2.410 to 4.453 ms
off and 2.437 to 2.872 ms on. These short runs include an idle wait
after every sample and cannot establish sustained frame throughput or
attribute the CPU difference to a particular synchronization operation.

### Typed pool lookup, collection and payload completion

Stages 15 through 17 build on d5b5df791. Public RHI signatures and
64-bit resource identities were unchanged. At the end of Stage 17,
the RHI execution thread owned polling, timestamp resolution and publication.

- UE 5.8 VulkanDescriptorSets.cpp:193 and VulkanContext.cpp:699 assign
  TypesUsageID and cache typed pools per context. Durin registers full
  descriptor counts plus set count under a lock and assigns 32-bit IDs.
  Equal requirements share an ID even across layout objects. Full keys
  distinguish collisions, sparse compute layouts and single-set graphics
  allocations. The registry lasts for the backend module lifetime. Only
  integer IDs and borrowed typed pool pointers are used on the hot path.
  Primary and secondary handoff both clear the context cache.
- Following VulkanPendingState.cpp:289, collection uses the acquisition
  frame and a strict age greater than two. Only returned containers
  qualify. Durin counts end-frame collections and dispatches at most one
  background deletion at a time. If the previous task is busy, collection
  defers to another frame instead of blocking the RHI thread. Manager
  teardown joins the last task before device destruction.
- Following VulkanQueue.cpp:425,505, each payload signals its own timeline
  value even in a shared queue submission. Host polling queries the queue
  counter. A wait targets the requested payload. Without timeline support
  each payload uses its own submit and pooled fence. Force this mode with
  `DURIN_VULKAN_TIMELINE_SEMAPHORES=off` in non-shipping builds. Independent
  compute queues still require timeline semaphores. Presentation keeps
  its existing synchronization.
- The tracker reserves all payload records before submission and retains
  an ambiguous failure as a group. PendingSubmissions counts outstanding
  payloads. Queue ownership, ordered retirement, cancellation and timing
  before publication remain required. Descriptor GC cannot grant GPU
  completion. Bindless descriptors and asynchronous interrupt processing
  are outside these stages.

#### Correctness and build evidence

Win64-Debug-DurinEditor passed all 12 targets with default validation
(66.59 s) and `DURIN_RHI_VALIDATION=off` (64.91 s). They comprise the
nine Stage 14 targets plus RHIThreadTests, RHIInitializationTests and
RHITransferValidationTests. Win64-Shipping-DurinGame built VulkanRHI.
Tests cover concurrent registration, distinct type and set counts,
idle age, busy exclusion, cancellation and reuse. On both same-family
and dedicated compute queues, the first graphics payload completed
and returned its pool and owner while the second payload in the same
native submit remained blocked on compute.

With timeline semaphores forced off, VulkanRHIIntegrationTests,
RendererSceneVulkanTests and EditorGridVulkanTests passed 151 cases
(28.92 s). The 13 independent-queue cases skipped in this mode ran
with timelines enabled. The Vulkan 1.1 KHR-only path and actual device
loss were not exercised on this host.

#### Separate Stage 17 binding observations

The short Release protocol below compares d5b5df791 with the candidate
on the same GPU. Each layer-off entry is the median of three independent
short runs. Layer-on entries and the forced fence run use one run each.
Values are combined CPU ms per 1024 commands. The Vulkan layer and RHI
validation are separate controls.

| Pipeline | Scenario | Off before | Off after | On before | On after | Off, forced fence |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| Graphics | Unchanged | 1.457 | 1.417 | 4.021 | 4.139 | 1.389 |
| Graphics | Partial change | 1.836 | 1.782 | 11.926 | 11.700 | 1.717 |
| Graphics | Pipeline reset | 1.933 | 1.910 | 4.547 | 4.517 | 1.850 |
| Compute | Unchanged | 2.559 | 2.438 | 15.156 | 14.611 | 2.386 |
| Compute | Partial change | 2.517 | 2.616 | 14.668 | 14.743 | 2.323 |
| Compute | Pipeline reset | 3.420 | 3.344 | 15.293 | 15.865 | 3.352 |

A separate instrumented run measured 50 ns per pool lookup, 148 ns
per allocation, 149 ns per preparation, 86 ns per update and 103 ns per
bind for unchanged direct compute (20,480 calls per phase including
warm-ups). Partial compute updates were slower in the layer-off median.
The short runs vary and do not isolate GC latency, GPU retirement or
multi-payload queue pressure. They establish no performance threshold.

### Context-owned descriptor pools at d5b5df791

Stage 14 builds on 283feafa7. The public RHI API is unchanged. The Vulkan
device now owns FVulkanDescriptorPoolsManager. A context acquires an
exclusive container lazily and transfers it at Finalize. Joined secondary
command buffers contribute their containers to the same parent payload.
This follows UE 5.8 VulkanContext.cpp:676, VulkanPendingState.cpp:264
and VulkanSubmission.cpp:651. Sealing clears the active native set array and
its occupancy without visiting the PSO map. The next recording rebuilds
native sets from the preserved logical bindings.

UE clears TypedDescriptorPoolSets on sealing and forces allocation on
first lookup (VulkanContext.cpp:678,706). It also resets the selected
writer when switching pipelines or binding the first pipeline on a new
command buffer (VulkanCommands.cpp:610, VulkanPendingState.cpp:1236,
VulkanPipelineState.h:314). Durin stores typed groups in the container.
There is no second lookup map in the context. It restores the pipeline
directly on a new command buffer, so it clears the one native set array
at sealing and on PSO changes. Switching from A to B and back to A
allocates fresh sets. Repeating A alone still reuses unchanged sets.

At Stage 14 the completion tracker retired payloads using queue
prerequisites. Payload destruction returns containers after completion or
unsubmitted cancellation. Failed submissions remain quarantined. No
per-bind descriptor leases, two-batch wait or frame generation remain.
The container count can grow with outstanding work. Each retains the
existing native set limit. UE schedules idle destruction on a background
worker. Durin destroys at most one idle container per end frame outside
the manager lock after more than three collection cycles. The delay
only controls spare capacity.

Win64-Debug-DurinEditor passed nine correctness targets with default
RHI validation (75.63 s) and `DURIN_RHI_VALIDATION=off` (65.94 s).
These were RHICommandListTests, RHIResourceViewValidationTests and
the seven Vulkan execution targets listed in Stage 0. Checks include
delayed compute on same-family and separate-family queues, independent
graphics reuse, sealed cancellation, sparse PSO reselection, repeated
binding, pixel readback and renderer consumers. Win64-Shipping-DurinGame
built VulkanRHI.

#### Separate Stage 14 binding observations

Using the short Release protocol below, compare 283feafa7 with Stage 14.
Values are combined CPU ms per 1024 commands. Off and on refer to the
Vulkan validation layer. Pipeline reset reselects the same pipeline.
The test does not measure alternating PSOs or isolate sealing time.

| Pipeline | Scenario | Off before | Off after | On before | On after |
| --- | --- | ---: | ---: | ---: | ---: |
| Graphics | Unchanged | 1.470 | 1.457 | 4.079 | 4.021 |
| Graphics | Partial change | 1.799 | 1.836 | 13.277 | 11.926 |
| Graphics | Pipeline reset | 1.983 | 1.964 | 4.848 | 4.547 |
| Compute | Unchanged | 2.468 | 2.593 | 16.453 | 15.156 |
| Compute | Partial change | 2.551 | 2.679 | 16.419 | 14.668 |
| Compute | Pipeline reset | 3.403 | 3.420 | 16.759 | 15.293 |

Two additional layer-off runs gave 2.370 and 2.559 ms for unchanged
compute and 2.465 and 2.517 ms for partial change. The first run was
about 5% slower for both cases. The short runs do not establish a stable
regression or gain.

### Typed pools and prepared descriptor writers at 283feafa7

Stages 11 through 13 build on 8c4149669. The public RHI API is unchanged.
UE 5.8 desktop Vulkan groups pools by type usage (VulkanContext.cpp),
grows them by 32, 64 and then 128 allocations (VulkanPendingState.cpp)
and prepares descriptor writes in VulkanPipelineState.cpp. Durin groups
by exact core descriptor counts plus set count and caps each container
at 2,097,152 native sets. Each writer updates dense slots and their owners
in place. Graphics retains clean sets. Compute still allocates and writes
fresh sets for every dispatch, including unchanged bindings.

UE hands the context's pool container to the signal payload. After the
queue observes timeline semaphore or fence completion (VulkanQueue.cpp),
CompletePayload releases the container (VulkanSubmission.cpp).
Before Stage 14, Durin's independent encoders transferred their
containers to payloads. Serial graphics and compute shared one batch
across submissions. Its last recording or in-flight owner had to
release the lease before reset.

Durin keeps sparse multi-set compute layouts, 64-bit allocation and view
identities, uniform backing captured at bind, and linked view refresh after
rename. This work covers conventional descriptors only. RHI validation
caches complete slot coverage until insertion or reset and checks
immutable texture descriptors at binding. Access checks still run per use.

The growth fixture allocates 97 times across the first two pool boundaries.
The discard fixture now checks ten native sets for six dispatches, including
two three-set dispatches with an empty middle set and reversed array updates.

Win64-Debug-DurinEditor passed all 25 functional targets with default
validation (73.78 s) and `DURIN_RHI_VALIDATION=off` (68.51 s). Neither
run included performance tests. Win64-Shipping-DurinGame built RHI and
VulkanRHI. Windows coverage excludes Metal device execution.

#### Separate Release binding observations

Run `.\DevTool.bat test VulkanCreationQualificationTests FVulkanCreationQualificationTests.BindingUpdateAndSubmission --report --preset Win64-Release-DurinEditor`
with `DURIN_BINDING_SHORT=1` and `DURIN_BINDING_VALIDATION=off` or `on`.
The latter controls the Vulkan layer independently of RHI validation.
On a GTX 1060 6GB (Vulkan 1.4.312), compare 8c4149669 with the same test
switches to the candidate. Each cell reports the median of four combined
CPU medians in ms per 1024 commands (direct and indirect, two runs each,
two warm-ups and eight samples per run).

| Pipeline | Scenario | Off before | Off after | On before | On after |
| --- | --- | ---: | ---: | ---: | ---: |
| Graphics | Unchanged | 1.502 | 1.470 | 4.128 | 4.079 |
| Graphics | Partial change | 2.360 | 1.799 | 14.229 | 13.277 |
| Graphics | Pipeline reset | 1.974 | 1.983 | 4.673 | 4.848 |
| Compute | Unchanged | 3.593 | 2.468 | 17.669 | 16.453 |
| Compute | Partial change | 3.341 | 2.551 | 17.748 | 16.419 |
| Compute | Pipeline reset | 4.299 | 3.403 | 18.745 | 16.759 |

Separate runs with `DURIN_DESCRIPTOR_TIMING=1` measured unchanged direct
compute on the serial RHI thread. Mean ns per call (layer off / on,
20,480 calls per phase including warm-ups) were 61 / 91 for pool lookup,
128 / 2860 for allocation, 134 / 166 for preparation, 78 / 4013 for
update and 87 / 1733 for bind. Timers add overhead. Graphics pipeline
reset was slightly slower in both short runs. These observations do
not establish a performance gate. Unset the short and timing switches
for the standard 30 warm-ups, 120 samples and six runs without timers.

### Desktop Vulkan qualification at 8c4149669

Stages 9 and 10 build on 46f0c042f. Win64-Debug-DurinEditor passed the
all build and all 25 functional targets with default validation (79.65 s
of test execution) and `DURIN_RHI_VALIDATION=off` (77.53 s). Both runs
excluded performance targets. Win64-Shipping-DurinGame built RHI, VulkanRHI,
RenderCore and Renderer. Metal factories and tests were migrated in source.
The macOS build and device checks remain unverified on this Windows host.

The discard fixture checks unsubmitted
view release, deferred registration, SRV/UAV unlink, allocation changes,
typed readback and six fresh sets for six dispatches. Sparse graphics
sets survive dynamic offset changes, isolate compatible PSOs and handle pool
retirement with new allocations. The conformance fixture checks that
repeated sampler updates retain one set without LRU eviction.

#### Separate binding observations

Ran only FVulkanCreationQualificationTests.BindingUpdateAndSubmission
before and after the change on Win64-Debug-DurinEditor with Vulkan validation,
GTX 1060 6GB, Vulkan 1.4.312. Temporarily used two warm-ups and eight
measured frames for each of two runs per scenario. Restored the fixture's
30/120/6 defaults. Each entry below is the median of the four combined
CPU medians (direct and indirect, two runs each), in ms per 1024 commands.
GPU idle waits and pixel checks are outside the interval.

| Pipeline | Scenario | Before | Desktop writers |
| --- | --- | ---: | ---: |
| Graphics | Unchanged | 27.20 | 26.21 |
| Graphics | Partial change | 42.15 | 50.67 |
| Graphics | Pipeline reset | 41.10 | 38.29 |
| Compute | Unchanged | 34.78 | 64.31 |
| Compute | Partial change | 71.05 | 64.95 |
| Compute | Pipeline reset | 60.97 | 87.46 |

Unchanged compute and repeated compute pipeline selection cost more in
this sample. Each dispatch now allocates and writes new sets. Alternating
graphics materials also lose historical reuse. These short observations
lack an exclusive host and noise qualification. Do not use them to change
thresholds or infer shipping performance.

### Linked views and native descriptor keys at 46f0c042f

Stage 8 builds on 4879b634b. On Win64-Debug-DurinEditor all 25 functional
targets passed with default validation (80.12 s of test execution) and
with `DURIN_RHI_VALIDATION=off` (79.04 s). Win64-Shipping-DurinGame built
VulkanRHI. Both functional runs excluded performance targets.

The compute discard test now inspects
native handle IDs, byte offsets and ranges after replay. It removes an
intermediate link and checks the surviving structured SRV and UAV
against the same allocation. Typed SRVs and UAVs receive independent
view IDs. Pixel readback covers changes without a parameter rebind and
the graphics test exercises selection across passes. The old logical
allocation version and separate version snapshot have been removed.

### Vulkan extension qualification at 4879b634b

On Win64-Debug-DurinEditor with existing caches, GTX 1060 6GB and Vulkan
1.4.312, all 25 functional targets passed with default validation (82.45 s
of test execution) and with `DURIN_RHI_VALIDATION=off` (77.98 s).
The Debug all build passed. Win64-Shipping-DurinGame built RHI, VulkanRHI,
RenderCore and Renderer with validation compiled out. Performance targets
were excluded from both functional runs.

- `DiscardUpdatesBoundBuffersAndTypedWritesSurviveReadback` verifies
  compute reuse across discard, structured and raw offsets, normalized
  reads and typed UAV writes consumed through a typed SRV.
- `GraphicsCacheFollowsRenamedTexelBufferAcrossPasses` checks graphics
  reuse across passes and the copy source after a discard.
- `TexelBindingsPreserveFormatAndRejectUnformattedViews` and
  `TexelBindingsRequireMatchingRoleAndNumericClass` check RDG and RHI
  rejection paths. Reflection and cache tests cover Slang buffer shapes
  and both serializers.

### Initial migration at fa80eed3e

Stages 1 through 4 are implemented on top of 679019d7c. Stage 5 is
open for platform qualification. Following UE 5.8 RHIResources.h:5309
and RHICommandList.h:181, render passes and copies use range values.
Commands retain textures, including separate resolve targets. Vulkan
caches native attachment handles on their texture. Metal uses encoder
levels and slices. The public shader roles are SRV and UAV.

Windows Win64-Debug-DurinEditor, GTX 1060 6GB, Vulkan 1.4.312, existing
workspace caches. The Debug all build passed. Win64-Shipping-DurinGame built
RHI, VulkanRHI, RenderCore and Renderer with validation compiled out.
All 25 functional Windows targets passed with default validation and
with `DURIN_RHI_VALIDATION=off`. The two affected targets were rerun
after separating measurements. VulkanRHIIntegrationTests and
DirectionalShadowBaselineVulkanTests together took 40.24 s with default
validation and 31.25 s with validation disabled. The new shadow performance
executable built separately. No timing result is used for acceptance.
The functional matrix excludes timing, memory and scale benchmarks.
Keep RDGQualificationTests, VulkanCreationQualificationTests and
DirectionalShadowPerformanceVulkanTests in separate performance runs.
Coverage includes the following.

- RHIResourceViewValidationTests covers normalized identity, parent
  retirement, invalid ranges, typed roles, physical cube layers and MSAA.
  RHICommandListTests checks reflected slots, opposite roles on writable
  parents and a compute UAV followed by compute and graphics SRVs.
- RenderShaderCacheTests covers both serializers, arrays, the reserved
  binding value and stale payload rejection. ShaderBuild and cook tests
  exercise cold and warm fixture lookups.
- RenderContractTests checks RDG attachment ranges and layout mismatches.
  VulkanRHIIntegrationTests checks dynamic descriptor reuse, selected
  pixels, untouched mips, deferred readback and swapchain fallback.
  RendererSceneContractTests covers instance culling ranges and offsets.
- VulkanRHIIntegrationTests owns bounded creation, async marker and
  direct/indirect binding readback checks. Submit(None) dispatches a
  marker without closing a submission. The test waits for the callback.
  DirectionalShadowBaselineVulkanTests owns shadow and occlusion
  correctness. Its three profiling cases moved to a separate executable.

UE 5.8 local headers informed the builders and role-specific factories.
Stage 9 adds the recording list to both role-specific factories.

### Vulkan alignment with UE 5.8

- VulkanBuffer.cpp:454 updates linked views after a queued allocation
  change. Durin commits a mapped page slice at replay of WriteOnlyDiscard.
  The existing bounded pool can fall back to a staged upload. Ordinary
  patches preserve other bytes. Static, uniform and CPU readback allocations
  keep their existing paths.
- UE VulkanSRV.cpp:54 and VulkanUAV.cpp:53 enqueue LinkHead and
  UpdateView with an RHI thread fence. Durin forwards FRHICommandListBase
  through validation, view caches and range helpers. All renameable buffer
  SRVs and UAVs register through EnqueueLambda with EThreadFence::Enabled.
  The command holds a counted reference. Deferred deletion handles unlink
  and a canceled list may release a view that never joined the list.
  No per-buffer mutex is required. Submit creation before dependent lists.
- Fixed buffers and textures have no mutable backing links in Durin.
  Creating these views directly preserves independent recording. A serial
  command would disqualify an entire list from parallel translation.
  External images resolve against the acquired image as before. Metal
  accepts the list and keeps its synchronous view initialization.
- UE VulkanRHI.cpp:52 uses 64-bit counters with 32-bit view fields in
  VulkanResources.h:459. Durin retains 64-bit HandleId and ViewId fields.
  Page slices share a native handle ID and differ by absolute offset.
- UE VulkanRHIPrivate.h:643 limits the device descriptor cache to ES3.1
  and below. Follow the desktop branches of VulkanPipelineState.cpp:271,542.
  Graphics compares native writer values per set. Durin also checks IDs
  and retains clean sets for the active PSO within one recording. A changed set is
  rewritten in full. Direct and indirect compute use fresh sets. There is
  no cross-PSO LRU or compute snapshot lookup. Capacity counters are zero.
  Native pools transfer from the recording context to its payload
  until completion or cancellation. Bindless publication remains outside the backend.
- UE VulkanView.cpp:107 clamps the texel range to the device limit.
  Durin rejects oversize requests to preserve exact range semantics.
  Use SetType(Typed), SetFormat, SetOffsetInBytes and SetNumElements.
  The new wire tags 8 and 9 and numeric shapes are additive. Previously
  accepted tags keep their meaning. Pre-extension compilers rejected texel
  declarations. Metal still rejects them at compilation and creation.

## Goal

Match the public shader view model in UE 5.8.2 `RHIResources.h`
(`FRHIViewDesc`, `FRHIView` and its two subclasses), the creation paths in
`DynamicRHI.h` and the SRV/UAV checks in `RHIValidation.cpp`.
Implement the full hierarchy across both backends. A binding enum change
alone cannot satisfy this plan.

| Resource | Read-only view | Writable view |
| --- | --- | --- |
| `FRHIBuffer` | `FRHIShaderResourceView` with `BufferSRV` | `FRHIUnorderedAccessView` with `BufferUAV` |
| `FRHITexture` | `FRHIShaderResourceView` with `TextureSRV` | `FRHIUnorderedAccessView` with `TextureUAV` |

Each view retains one resource and an immutable description. Shader reflection
specifies the expected kind. The bound view must agree. Allocation flags gate
creation. RDG still distinguishes write from read/write for dependencies.
An RW declaration requires a UAV even when a shader path only reads.
Preserve whole-buffer state and Vulkan ownership, exact view byte bounds,
texture subresource tracking and the existing queue synchronization model.

## Stage 0 decisions and evidence

### Public API and validation identity

Use UE 5.8.2 `RHI/Public/RHIResources.h:2713-3377` for the four tagged
initializers, resolved `FViewInfo`, counted ownership and checked accessors.
Use the two typed factories in `DynamicRHI.h:506-507` with command-list
forwarding. Reuse Durin's existing `FRHIViewableResource`. Derive both native
roles from the corresponding public type and share backend payload helpers.
Keep one immutable description per view. Derive role from its tag and check
against the reflected slot, with no independent writable flag.

UE `RHI/Private/RHIResources.cpp:176` resolves resource-dependent defaults.
Expose the four builders and one canonical resolution path per kind. Validate
before narrowing, multiplying or adding. Use resolved values for equality
and hashing. Preserve explicit nonempty Durin ranges. Only builder defaults
may denote the whole resource. A nonzero start requires an explicit count.
Keep 64-bit byte offsets and sizes. Reject unrepresentable legacy 32-bit
parameter ranges during migration. Reject null parents and empty views.

Follow UE `RHIValidation.cpp:229` for view identity. A buffer view supplies
stride and bounds while validation tracks the entire current generation.
A texture view selects exact mips, physical layers and one shader aspect.
Resolve generation when recording the actual operation and retain it through
submission. Never create an access tracker per view.

Durin `DynamicRHI.cpp:203`, `VulkanTexture.cpp:416` and
`MetalDynamicRHI.cpp:467` terminate on invalid creation. Keep recoverable
description checks separate from mandatory creation. Check capabilities
before calling a factory. Preserve native failure handling and diagnostic
tests. The earlier assumption of recoverable factory failure was incorrect.

### Capability matrix

The following limits apply to shader views. Keep native format, usage,
alignment and size checks in addition to portable validation. Reject each
unsupported request explicitly, including when validation is disabled.

| UE selection | Durin decision | Backend boundary or additional work |
| --- | --- | --- |
| Structured and raw SRV/UAV | Resolve stride from the parent or a matching explicit stride. Raw elements are four bytes. Require exact divisibility. Keep the current structured or UAV usage rule and byte-address flag for raw. Require UAV capability for writes. | Vulkan storage descriptors and Metal buffer slots serve both roles. Preserve device offset and range limits. A writable allocation may supply an SRV. |
| Typed buffer | Use formatted SRVs and UAVs with explicit format, aligned byte offset and element count. Preserve reflected numeric class. | Vulkan binds uniform and storage texel descriptors. Metal rejects both. |
| Acceleration structure, append, counter, bindless | Reject unsupported selections. Expose an invalid default handle for the UE-style accessor. | No new ray tracing, counter allocation or descriptor indexing subsystem. Reject hidden counter requirements during compilation. |
| Format and plane | Inherit the parent format or require equality. Default sampled depth to depth. Allow color or depth SRVs and stencil only with a matching native aspect path. Reject mixed shader aspects, metadata planes, reinterpretation and sRGB override. | Vulkan checks image aspects and format features. Metal's current texture builder cannot select a stencil plane. Reject it there. Attachment depth/stencil masks remain independent. |
| 2D, arrays and cubes | SRVs support 2D, one selected face or slice, 2D arrays, full cubes and aligned cube arrays on compatible parents. Convert cube units to six physical faces once. Convert legacy face ranges with alignment checks. | Vulkan uses face layers. Convert back to cube units for Metal cube views. Keep Metal creation restrictions including its current cube-array shader-resource exclusion even though the native view helper has that dimension. |
| Mips, volume and UAV | SRVs select a valid mip range. A UAV selects one color mip, default zero. Use 2D for a single array slice or cube face. Reject multi-layer UAVs. A 3D mip covers the volume, with one logical layer. | Vulkan accepts supported 2D and 3D storage. Metal accepts 2D storage views only. Both support sampled 3D within device limits. Replace the old all-mip default for storage and reject explicit multi-mip UAVs. |
| MSAA | Match sample count and reflected shape. Require mip zero only. Reject MSAA UAVs. | Vulkan sampled MSAA requires supported parent usage, format and sample count. Metal advertises one sample. Keep resolve targets separate. |

Evidence includes `RHIResources.cpp:1271-1455`, `RDG.cpp:416`,
`VulkanTexture.cpp:124,416`, `MetalDynamicRHI.cpp:348,467` and
`MetalResourceDescriptors.cpp:171`. Use the Slang leaf resource shape and
access to distinguish structured, byte-address and true texel buffers.
The binding category alone cannot identify a texel buffer.

### Consumer and ownership matrix

Searched Engine and Sandbox source and tests from `Durin.dworkspace` for the
old classes, aliases, factories, cache, storage ranges, macros and binding
types. Sandbox has no direct view migration. Recheck symbol coverage at
cutover. Each row includes the corresponding test doubles and fixtures.

| Existing path | Replacement and lifetime |
| --- | --- |
| `RHIFwd.h`, `RHIResources.h`, `DynamicRHI`, validation device and test factories | Replace generic shader views, tags, refs and creation overrides together. Share descriptor resolution with CPU-only RDG execution. Keep temporary adapters private to migration. |
| `RHICommandList`, `RHIShaderBufferBinding`, `RHIValidationContext`, RenderCore shader metadata and batches | Structured and byte ranges become counted buffer SRV/UAVs. Explicit sampled views become SRVs and storage images require UAVs. Retain ordinary sampled textures with default SRV identity. Resolve texture references at the existing binding boundary. Preserve array indices and partial updates. |
| Uniform views, static slots, `GPUSceneParameters`, `InstanceCullingDrawParams`, `SurfaceMaterial` | Use counted uniform ranges with 16-byte and device checks, preserving dynamic offsets outside descriptor identity. Replace storage table members and static native storage ranges with typed SRVs for instance IDs. Retain logical Uniform owners and update snapshots. |
| `RDGShaderParameterStruct`, `RDGParameters`, `RDGCompile`, `RDGExecution`, pass resources and recording scope | Carry graph SRV/UAV intent through metadata, declared getters and native references. Prepare once before parallel recording. Execution backings own buffer views. Extraction publishes the parent and final access only. Never export graph-local handles. |
| Forward and deferred lighting, instance culling, occlusion, volumetric clouds | Map read inputs to SRVs and RW outputs to UAVs. Keep RDG write versus read/write declarations. Convert `TestDepthTiles` to SRV. Verify indirect arguments transition from UAV to indirect read. |
| `FRHITextureViewCache`, `RendererRDGAllocator`, external imports, directional shadows and environment cubes | Backing or pool entry owns the cache, outside the retained texture. Key shader entries by parent and canonical role/range. Keep native attachment views private to the backend. Keep shadow depth sampling distinct from depth writes and cube-face rendering. Drop entries on backing replacement. |
| Render pass info, `VulkanFramebuffer`, Metal encoders, transfer views | Use value ranges with aspect, one mip and layer, default zero. Derive format from the retained texture, following the UE 5.8 render pass and copy model. Retain resolve destination independently. Keep copy regions and transfer aspect/range selectors with counted parents. No shader binding or shader usage requirement for these paths. |
| `VulkanView`, pending state, context and viewport, Metal textures and command context | Resolve allocation offset and generation at replay, retain the selected native backing through GPU retirement and invalidate stale descriptors after rename or alias reuse. Resolve external Vulkan proxies against the acquired image. Borrow default attachment handles without destroying them. Preserve Metal drawable snapshots. |
| ShaderBuild, ShaderFormat, RenderCore, material cook and editor diagnostics | Split logical buffer roles, retain texture versus storage-image slots, reject conflicting pipeline slots, update enum bounds, display labels and serializers. Invalidate old outputs together. |

Two migration details require explicit tests.

- Preserve the aligned descriptor base and per-draw shader element offset
  in `RHICommandList.cpp:3487`. Validate the logical SRV range before
  alignment. Reuse one descriptor across draws and keep any leading padding
  out of the logical view. Test a nonzero base and a final valid element.
- UE can select cube faces through a 2D-array view. Durin currently requires
  a 2D-array parent for that dimension. Keep single-face 2D selection and
  reject cross-dimension multi-face ranges until both backends support them.
  Test cube index one against physical layers six through eleven.

### Cache migration and test ownership

Stage 3 must invalidate ambiguous entries at both lookup and decode. Reserve
the old storage value against accidental reinterpretation. Update the following
owners together and verify rejection with old fixtures.

| Owner at baseline | Required change |
| --- | --- |
| ShaderBuild `GShaderVariantKeyVersion` v9 and `ShaderCompileOutputSchemaVersion` 9 | Advance both. Update `ShaderSharedOutput` reader, writer and output identity. Keep source dependency discovery independent. |
| RenderCore `PayloadSchemaVersion` 8 and `ShaderCookedLibrarySchemaVersion` 10 | Advance payload and library versions. Include role in schema, parameter, layout and PSO identities. Verify cold and warm lookups. |
| ShaderFormat `MetalShaderMetadata.cpp` wire version 1 | Advance writer and reader together. Include role in Metal binding plans and reject stale metadata. |
| Engine `MaterialBindingSchemaVersion` 4 and `MaterialProgramFormatVersion` 35 | Advance binding schema and program contract. Update `MaterialShader` and `MaterialCookedProgram` checks and rebuild affected cooked programs. |

Select registered targets by changed path and platform using the workflows
below. These are planned gates for implementation, not Stage 0 test results.

| Coverage | Targets |
| --- | --- |
| Factories, identity, failures, uploads and bindings | RHIResourceViewValidationTests, RHIResourceTransitionValidationTests, RHICommandListTests, RHITransferValidationTests, RHIPipelineCreationTests, RHIInitializationTests |
| Graph, pool and consumer migration | RenderContractTests, RendererRDGAllocatorTests, RendererSceneContractTests, MaterialCompilerTests, MaterialCookTests |
| Reflection, cache, cook and native mapping | ShaderFormatTests, RenderShaderContractTests, RenderShaderBuilderTests, RenderShaderCacheTests, RenderShaderCookedLibraryTests, RenderShaderCookIntegrationTests, MetalBindingPlanTests, MetalShaderCookIntegrationTests |
| Vulkan creation, execution and reuse | VulkanRHIIntegrationTests, DirectionalShadowBaselineVulkanTests, VulkanQueueQualificationTests, RendererSceneVulkanTests, EditorGridVulkanTests, MaterialRenderingVulkanTests, RendererResourceReloadVulkanTests |
| Metal device and scene | MetalRHIHeadlessTests, MetalShaderQualificationTests, MetalSceneQualificationTests, MetalSkyLightingTests |

The workspace build covers indirect Sandbox compilation. Add SandboxGameplayTests
if a Sandbox consumer changes. Exercise unsupported cases on CPU and track native
qualification separately for each supported platform.

## Implementation Stages

### Stage 0: Map the public contract and migration boundaries

- [x] Inventory creation, caches, descriptors, parameter tables, direct binds,
  RDG extraction, attachment and transfer uses in Engine and Sandbox source
  and tests. Map each use of the two old view classes to its replacement.
- [x] Compare UE initializers, resolved view information and validation
  identity with Durin. Record support and explicit rejection for typed,
  structured, raw and acceleration structure buffers, counters, append,
  formats, planes, mip and slice selection, arrays, cubes, 3D and MSAA.
  Document capability gaps including bindless handles before implementation.
- [x] Specify how uniform ranges, render targets, depth/stencil, resolves and
  transfers keep their own range and lifetime contracts outside shader views.
  Preserve the ordinary texture binding with its default sampled identity.
  Map cache owners and backing changes for pools, renames and swapchain images.
- [x] **Exit** Record a consumer matrix, backend capabilities, cache version
  owners and test targets here. Resolve incompatible cases before Stage 1.

### Stage 1: Introduce the complete view hierarchy and creation API

- [x] After Stage 0, add `FRHIView : FRHIResource` with a counted
  `FRHIViewableResource`, checked resource accessors and immutable
  `FRHIViewDesc`. Add distinct SRV and UAV subclasses, resource tags,
  forward declarations and counted reference types.
- [x] Provide the four descriptor initializers, predicates and resolved view
  information. Share normalization, range, format and usage checks across
  factories, validation and backend translation. Preserve 64-bit byte ranges.
- [x] Add typed creation entry points through command lists, dynamic RHI,
  validation decorator, Vulkan, Metal and test devices. Preserve recoverable
  preflight checks and mandatory creation. Keep old callers operational during migration.
- [x] **Exit** CPU tests create all four kinds, check typed access, resource
  retention and release, and reject mismatched resource, role, unsupported
  capability, overflow and invalid subresource selections before native use.

### Stage 2: Implement native views and backing lifetime

- [x] Use Stage 1 descriptors for Vulkan and Metal buffer and texture views.
  Share native storage buffer encoding where legal. Validate writable usage
  and preserve format-specific native view requirements and image layouts.
- [x] Key logical caches by resource and normalized description including role.
  Resolve backing generations at the existing replay boundary. Invalidate
  stale native entries on rename, alias reuse or recreation. Avoid resource
  and view ownership cycles and retain submitted native objects until safe.
- [x] Separate attachment and transfer selection from shader view caches.
  Preserve acquired image selection, framebuffer keys and pooled texture reuse.
- [x] **Exit** Exercise both roles on one allocation, disjoint texture views,
  nonzero buffer offsets, cache hits, replacement and release during pending
  work. Verify attachment and transfer behavior independently of shader binds.

### Stage 3: Preserve shader binding intent through compilation and binding

- [x] With Stage 2 available, split `ERHIBindingType::StorageBuffer` into
  `BufferSRV` and `BufferUAV`. Preserve Slang mutable versus read-only
  reflection. Map sampled and storage textures to the correct view roles.
  Keep logical type distinct from native descriptor encoding.
- [x] Migrate parameter metadata, shader macros, arrays, uniform resource
  tables and static slots, layout merging, pipeline keys and backend binding
  paths together. Reject conflicting roles at a shared set and binding.
- [x] Update schema checks, serialization, shared shader outputs, derived
  cache keys and Metal metadata. Invalidate ambiguous old artifacts. Migrate
  affected RDG declarations and direct callers in the same buildable change.
- [x] **Exit** Round-trip all four kinds, reject stale payloads, verify cold
  and warm shader builds and fail mismatched layouts, arrays and parameters.
  Prove that a native descriptor cache hit cannot hide a role change.

### Stage 4: Migrate consumers and remove access inference

- [x] Finish migration to typed views across RDG, Renderer, direct RHI,
  editor, Sandbox and tests. Resolve graph handles to the declared view.
  Change `TestDepthTiles` to `Read` and `CreateSRV`. Audit other RW declarations.
- [x] Use view identity for validation and derive required access from role
  and pipeline. Remove `GraphicsStorage`, optional access inference and
  allocation-based role selection. Preserve independent range checks.
- [x] Retire generic buffer and texture shader view APIs, compatibility
  adapters and raw storage paths that bypass typed validation. Keep uniform
  ranges and attachment or copy selectors independent.
- [x] **Exit** Test a UAV producer followed by compute and graphics SRV
  consumers on the same buffer. Reject both reversed roles and wrong
  transitions. Cover texture mip isolation, partial parameter updates,
  static slots, indirect consumers and parallel replay. Confirm the workspace
  has no remaining ambiguous shader bindings.

### Stage 5: Qualify the migration and publish the contract

- [x] Follow the [build](../../../Agents/BuildAndRun.md) and
  [test](../../../Agents/Testing.md) workflows. Build all for public RHI hierarchy
  and ABI changes. Cover affected Engine and Sandbox tests from Stage 0.
  Exercise Vulkan on Windows with validation enabled and disabled.
  Compile with validation excluded to catch type dependencies.
- [x] Exercise Metal on macOS with validation enabled and disabled,
  including the five Apple-only targets listed in the matrix.
- [x] Compare deterministic readbacks for buffer and texture writes followed
  by reads, scene occlusion, instance culling and lighting. Include negative
  CPU cases without native validation. Record revision, presets, backend,
  cache state, results and unsupported hardware paths.
- [x] Update [resource views](../../../Runtime/Rendering/RHI/RHIResourceViewsAndTransfers.md),
  [graphics bindings](../../../Runtime/Rendering/RHI/GraphicsStateAndBindings.md),
  [shader parameters](../../../Runtime/Rendering/Shaders/ShaderParameters.md) and
  [RDG](../../../Runtime/Rendering/Pipeline/RenderGraph.md).
- [x] **Exit** Close the Stage 0 matrix with evidence for each supported path
  and explicit rejection tests for unsupported cases. Hand the typed access
  contract to RHI Validation Architecture Stage 6.

### Stage 6: Rename Vulkan shader buffers and update linked views

- [x] Extend the mapped discard pool to support shader buffer usage and
  device alignment. Keep ordinary writes, fallback and GPU retirement safe.
- [x] Track allocation changes in compute and graphics caches, including
  previously selected sets. Refresh linked native views at replay without
  a resource ownership cycle. Use the existing command queue for ordering.
- [x] **Exit** Prove that a retained shader view reads new data after a
  discard while earlier work still reads the original bytes.

### Stage 7: Bind Vulkan typed buffer views

- [x] Preserve texel SRV and UAV intent through reflection, serialization,
  layout, shader parameter validation and native descriptor updates.
  Keep typed views separate from structured and raw storage slots.
- [x] Test nonzero ranges, format interpretation, typed writes followed by
  reads, renaming and invalid requests. Document UE differences and backend
  restrictions. Keep Metal unsupported requests explicit.
- [x] **Exit** Run the Windows functional matrix with validation on and off,
  build all and check Shipping compilation. Do not select timing targets.

### Stage 8: Link Vulkan buffer views and key descriptors by native identity

- [x] Link structured, raw and typed SRVs and UAVs to their Vulkan buffer.
  Refresh the complete binding state on rename and retire old native views.
- [x] Use handle ID, absolute offset and range for buffer descriptors and
  view ID for texel descriptors. Remove allocation versions. Check selected
  graphics sets and compute snapshots even without an explicit rebind.
- [x] **Exit** Verify reuse and invalidation on Vulkan with validation on
  and off, check Shipping compilation and document remaining differences.
  Exclude performance targets from functional runs.

### Stage 9: Order Vulkan view creation on command lists

- [x] Pass the recording list through SRV/UAV factories and validation.
  Order linked buffer initialization with rename and retirement. Preserve
  independent recording and safety if the creating list is discarded.
- [x] **Exit** Cover deferred use, release and threaded execution. Retain
  64-bit native identities and document any remaining synchronization.

### Stage 10: Use desktop Vulkan descriptor writers

- [x] Replace cross-PSO LRU snapshots with current per-PSO graphics
  writers. Detect changes to individual bindings including renames.
  Write fresh compute sets per dispatch. Preserve GPU pool leases.
- [x] Update occupancy, lifetime and reuse contracts and tests.
- [x] **Exit** Run Windows correctness with validation on and off, build
  consumers and Shipping, and observe binding costs in separate runs.

### Stage 11: Allocate Vulkan descriptor sets from typed pools

- [x] Group complete descriptor requirements per context or leased batch.
  Use current pool cursors, prepared requirements and caller-owned outputs.
- [x] **Exit** Exercise capacity growth, type separation, reuse and delayed
  retirement. Keep independent and serial encoders isolated.

### Stage 12: Prepare Vulkan descriptor writers and update dense slots

- [x] Prebuild writer destinations and address sparse sets, bindings and
  array elements through dense slots. Update owners incrementally and
  refresh mutable views even without a new parameter command.
- [x] **Exit** Preserve dynamic offsets, aliases, multi-set compute and
  one fresh set sequence per dispatch without per-dispatch sorting.

### Stage 13: Streamline validation and measure Vulkan descriptor costs

- [x] Remove redundant structure checks, preserve dynamic safety and reduce
  statistics synchronization. Add opt-in allocation, update and bind timing.
- [x] **Exit** Run correctness independently from binding measurements.
  Compare Release with Vulkan validation disabled and enabled. Document
  contracts, UE differences, evidence and limits.

### Stage 14: Transfer Vulkan descriptor pools through submission payloads

- [x] Acquire one exclusive container lazily per recording context. Transfer
  it on sealing and invalidate native sets while retaining logical bindings.
  Avoid a walk over inactive PSOs and verify reselection after a switch.
- [x] Replace serial leases, frame rotation and generation checks with
  device pool manager reuse after completion or unsubmitted cancellation.
- [x] **Exit** Exercise delayed compute, concurrent graphics, discard, reuse,
  and draws across submissions. Run correctness and timing separately.

### Stage 15: Cache Vulkan typed pools by layout usage ID

- [x] Intern exact per-set and aggregate requirements during layout creation.
  Cache borrowed typed pools in each recording context until handoff.
- [x] **Exit** Check equal usage, distinct type and set counts, concurrent
  registration, growth and reacquisition after sealing.

### Stage 16: Retire idle Vulkan descriptor containers asynchronously

- [x] Track the last acquisition frame. Remove at most one eligible idle
  container per collection and drain background destruction before teardown.
- [x] **Exit** Check idle age, busy exclusion, reuse and shutdown.

### Stage 17: Retire Vulkan payloads by timeline semaphore

- [x] Prefer per-queue timeline counters and exact waits. Fall back to one
  pooled fence and submit per payload. Preserve failure quarantine and
  publish timing results before exposing completion.
- [x] **Exit** Exercise both modes, intermediate waits, cancellation, queue
  dependencies and resource retirement. Measure performance separately.

### Stage 18: Process Vulkan completion on a dedicated interrupt thread

- [x] Give one device interrupt thread exclusive completion publication
  in threaded timeline mode. Wait on queue heads and a CPU wake semaphore.
  Retain RHI execution for inline, explicitly disabled and fence modes.
- [x] Hand off ownership after submission and timestamp registration.
  Serialize timestamp state, return command buffers and descriptor pools,
  notify waiters on failure and join before native teardown.
- [x] **Exit** Validate both threading paths under submission pressure,
  device failure and shutdown. Measure waits and CPU costs separately.

### Stage 19: Streamline Vulkan pending interrupt handoff

- [x] Compare UE desktop Vulkan's PendingInterrupt with the Stage 18 tracker.
  Measure submission lock acquisition and CPU wake cost separately.
- [x] Transfer accepted payloads in queue order, keep retirement work out
  of the submission lock and avoid redundant wakes. Preserve fallback,
  allocation scans, failed submission quarantine and shutdown.
- [x] **Exit** Validate correctness independently and compare Release
  submission bursts and binding measurements. Record remaining differences.

### Stage 20: Wait on Vulkan transfer allocation sync points

- [x] Link upload pressure to the exact recording sync point and preserve
  bounded reuse, CPU leases, cancellation and failure quarantine.
- [x] Remove interrupt FIFO ownership searches and retirement locking.
  Preserve sealed dependencies and avoid submitting unrelated suffixes.
- [x] **Exit** Validate threaded, inline and fence paths independently
  from Release performance. Record UE differences and remaining scans.

### Stage 21: Move Vulkan interrupt processing into the physical queue

- [x] Move PendingInterrupt, timeline state, waits and retirement into
  FVulkanQueue. Remove FVulkanCompletionTracker and forwarding accessors.
- [x] Route physical queue users, diagnostics, failure and teardown directly.
  Preserve a single publisher and queue-qualified sync point ownership.
- [x] **Exit** Validate threaded, inline and fence paths separately from
  Release handoff measurements. Document UE alignment and differences.

### Stage 22: Decouple Vulkan submission and interrupt timelines

- [x] Replace the shared interrupt list lock with a single-producer,
  single-consumer FIFO. Reserve storage before native submission.
- [x] Separate submission bookkeeping from ordered completion and release
  publication. Preserve failure, exact waits, idle wake and fence fallback.
- [x] **Exit** Verify correctness and Shipping separately from Release
  handoff measurements. Record backend contract changes and UE differences.

### Stage 23: Publish GPU completion directly through payload sync points

- [x] Remove per-submission reservation objects and alias attachment.
  Give each sync point one queue identity and derive completion from progress.
- [x] Resolve Vulkan dependencies through payload sync points. Migrate
  Metal, recording and consumer tests without weakening failure or cancellation.
- [x] **Exit** Verify correctness and builds separately from Release handoff
  measurements. Document UE differences and unavailable platform checks.

### Stage 24: Remove renderer device generations and rebuild paths

- [x] Remove the device counter and invalidation route. Preserve shader
  reload, manual retries and explicit renderer shutdown.
- [x] Decouple the RDG pool from the coordinator. Remove device-only scene,
  preview and view recovery code and migrate the tests and contracts.
- [x] **Exit** Validate renderer and editor correctness and builds separately
  from the Release material collection rendering baseline.

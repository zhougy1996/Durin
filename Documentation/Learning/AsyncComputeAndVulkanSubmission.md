# From RDG shared reads to Vulkan resource retirement

Summary: Follow one texture through the frame to see which waits can disappear, which dependencies must survive, and how to tell whether an optimization helped.

Last reviewed: 2026-12-25

## 1. Start with the optimization goal

Suppose a graphics pass writes a texture. A raster pass samples it for shading,
and a compute pass samples it to build a different output. The next writer
needs the texture back. How soon can that writer start?

Our goal is to shorten the time to the next required result while keeping
every read correct and every allocation alive until its last use. On the GPU,
the expensive part might be two readers unnecessarily running in sequence.
On the CPU, it might be the RHI thread waiting in the driver when it could
already be encoding more work. They need different measurements.

Imagine a controlled example with a 2 ms producer, a 4 ms raster reader,
a 3 ms compute reader and a 1 ms final write. Assume fixed durations, no
other dependencies and enough hardware to run both readers together.

```text
One queue                          0    2         6       9  10 ms
Graphics                           | P  |    R    |   C   | W |

Two independent queues             0    2       5 6  7 ms
Graphics                           | P  |    R    | W |
Compute                                 |   C   |
                                        ^ fork    ^ join
```

The serial cost is `2 + 4 + 3 + 1 = 10 ms`. The ideal parallel cost is
`2 + max(4, 3) + 1 = 7 ms`. The shorter reader gives us at most 3 ms
to save under these assumptions. If contention stretches raster to 6 ms
and handoffs add 1 ms on the critical path, the result is back at 10 ms.
Both readers can overlap and the frame can still take just as long.

This example is arithmetic. The [measurements below](#6-read-the-measurements)
come from actual runs. Keep three questions separate throughout the tutorial.

| Question | Evidence to look for |
| --- | --- |
| May the readers run together? | Resource access, queue mapping and the compiled dependency graph |
| Did they run together? | Intersection of device timestamp intervals on a common clock |
| Did the application benefit? | Time to the required output, whole-frame distribution and CPU stalls |

## 2. Draw the dependency graph before choosing a queue

The **Render Dependency Graph (RDG)** compiles declared resource uses into
passes, transitions and submissions. The **Render Hardware Interface (RHI)**
records and replays commands. Vulkan translates those commands into native
work and eventually reports completion. Each layer knows something different.

Use mip 0 of texture T throughout this example. All passes are live. R and C
write different outputs, and no other resource or explicit dependency connects
them. W updates T while preserving the contents it needs.

| Pass | Pipeline | Access to T | Must follow |
| --- | --- | --- | --- |
| P | Graphics | Writes a color attachment | Earlier use of that storage |
| R | Graphics | Samples T | P |
| C | Async compute | Samples T | P |
| W | Graphics | Writes T again | R and C |

```text
                R ─────┐
              ↗        ↓
             P         W
              ↘        ↑
                C ─────┘
```

An implementation that remembers only the previous user can accidentally
construct `P → R → C → W`. That makes C wait for a read that produces
nothing it needs. Simply deleting the R-to-C edge is unsafe if W then waits
for only one reader. We need to remember the last relevant reader **on
each queue**.

### What a shared read changes

1. Resolve the physical queues. A logical async pass may execute on graphics.
   Check device capabilities, the allocator and imported buffer restrictions.
   The scene setting `FSceneViewRenderOptions::bEnableAsyncCompute` defaults
   to false. A graph can opt in and still fall back to graphics.
2. Check the whole proposed access union and ownership domain. Two sampled
   reads can share a compatible shader-read state. A write, incompatible
   state or exclusive transfer across queue families ends that interval.
   Two distinct queues in one family still need execution synchronization.
3. Fork after P. Make P's writes visible to both readers. The remote queue
   waits before its first use. R can proceed on graphics without waiting
   for C.
4. Join before W. Use a queue-local dependency for R and a cross-queue
   wait for C. Submission order alone cannot prevent overlapping pipeline
   stages. Apply the required memory and layout transitions as well.
   A queue wait alone does not describe the image layout.
5. If W disappears, check the epilogue. Extraction or pool return can make
   another owner reuse the memory. A terminal shared interval still joins
   before publication or reuse.

**Try changing one assumption.** Suppose C writes a buffer that R consumes.
The reads of T remain compatible, but the buffer adds `C → R`. Removing that
wait based on T alone would corrupt the frame. This is why capture analysis
must identify the cause of each edge.

Follow `FSharedReadInterval` and `IsRHISharedReadAccess` in
[RDGCompile.cpp](../../Engine/Source/Runtime/RenderCore/Private/RDG/RDGCompile.cpp).
The [queue policy](../Runtime/Rendering/Pipeline/RenderGraphExecution.md#execution-plan-and-queue-policy)
and [split transition contract](../Runtime/Rendering/RHI/RHIResourceTransitions.md#split-transition-contract)
cover the complete eligibility rules.

## 3. Follow the graph into a native submit

A pass name rarely maps to a single driver call. When comparing captures,
first identify what each counter counts.

| Unit | What it represents |
| --- | --- |
| RDG submission batch | Graph work grouped under a logical queue and dependencies |
| RHI executor submission | CPU work closed by the executor, possibly spanning multiple dispatches |
| Vulkan payload | One queue's recorded commands, waits, signals and lifetime obligations |
| Submit info | One native group of waits, command buffers and signals |
| Driver call | A host call to submit one or more infos to a physical queue |
| Sync point | A logical completion identity that can exist before a native value is assigned |

A transition has two sides. The producer records **Begin** after its work,
and the consumer records **End** before the protected use. The Vulkan
backend can group adjacent handoffs as long as no wait moves ahead of
independent work and no signal moves behind work its consumer could avoid.

```text
One payload advances through
Wait → Acquire → Execute → Release → Signal
```

Consider three graphics operations. A is ready now. B must wait for compute.
D also needs the same compute result. Adding that wait to the beginning of
A's payload would stall A. Instead, seal A and place the wait before B.
D can share the covered wait if the dependency and stage requirements allow.
In the opposite direction, once a release promises an early signal, unrelated
later work must leave that signal in place.

**Sealing** ends a recording. The coordinator can keep it pending, combine
it with other ready work or hand it off later. Sealing alone neither calls
the driver nor completes a GPU operation.

### Read a real trace

In the [transition batching inspection](../Development/Build/RenderingPerformanceBaselineReceipt20261224Transitions.md#submission-structure),
G and C identify different physical queue timelines. These values belong
to one capture and have no numerical ordering across queues.

```text
Graphics   producer G2 ─── raster G3 ─── join G4 ─── final timestamp G5
                    │                       ↑
Compute             └── wait G2 → work C1 ──┘
```

Read the incoming edges at G3 and G4. G3 has no compute wait. G4 waits
on C1. Moving that wait to G3 would lose the opportunity for overlap.
Removing it from G4 would break the join. In this Shared run the number
of native calls stayed at three, submit infos fell from eight to six,
and timeline waits fell from three to two. Counting only driver calls
would miss the change.

See [VulkanContext.cpp](../../Engine/Source/Runtime/VulkanRHI/Private/VulkanContext.cpp)
for `GetPayload` and `RecordHandoff`, then
[VulkanSubmission.cpp](../../Engine/Source/Runtime/VulkanRHI/Private/VulkanSubmission.cpp)
for the queue plan.

## 4. Let each physical queue make progress

The graph describes what can run. The CPU still has to feed the queues in
time. If the RHI thread spends the next millisecond inside a driver call,
it cannot spend that millisecond encoding the next pass. Durin can move
planning and native submission onto one device-local `RHISubmissionThread`
when dedicated RHI replay and timeline semaphores are available. The same
planner also supports execution on the RHI owner.

### Work an example by hand

Consider a separate backend scheduling exercise. Both requests belong
to one open replay interval. Letters denote payloads in queue order.

```text
                Request 1                         Request 2
Graphics        A → B (needs point y) → D
Compute         X                                 Y (produces y)
```

1. A and X can issue. B reaches the head of the graphics queue and
   parks on y. D must stay behind B even if D touches unrelated data.
2. Request 2 arrives. Compute can schedule Y. If Y itself had a pending
   wait, merely discovering Y would leave B parked.
3. Scheduling Y in the simulated plan wakes B at its saved wait. B and
   then D can enter the plan. Before the driver receives the graphics
   wait, the compute submission must have succeeded and supplied a
   timeline value. The GPU can satisfy that wait later.

Blocking the entire worker at B would prevent it from discovering Y.
Skipping B to submit D would violate queue order. This explains both the
per-queue FIFO and the index from a producer point to the heads waiting
for it. Logical roles that share a physical queue share one FIFO.

The open interval matters. At an executor marker, all earlier requests
must be accounted for. If y is still missing, a later executor submission
cannot rescue the interval. A cycle has no legal first producer either.
This example exercises backend scheduling. RDG should still declare its
dependencies up front.

### Where backpressure goes

The RHI owner places requests in an eight-slot inbox. The worker swaps
out the available block under the lock and processes it outside the lock.
It can take one request immediately. Taking eight at once frees all eight
slots before the first driver call. The producer can now fill another block.

That bounds the two blocks to sixteen request slots. A request can contain
many payloads, and parked suffixes survive a block change. Counting slots
alone tells us very little about live bytes. A hard cap on all parked work
can even prevent the missing producer from entering.

Each request keeps its own failure boundary. On worker failure, untouched
requests in both blocks and unsubmitted parked work return to the RHI owner
for cancellation. Accepted work requires completion tracking. An ambiguous
driver failure requires quarantine. Those distinctions become important
when a payload is the last user of a texture.

For the detailed algorithm see [submission thread](../Runtime/Rendering/RHI/VulkanMemoryAndGPUCompletion.md#submission-thread)
and the [queue progress experiment](../Development/Build/RenderingPerformanceBaselineReceipt20261225QueueProgress.md).

## 5. Separate replay, acceptance and completion

Return to the texture. Suppose the application now wants a CPU snapshot
before replacing its contents. Record an asynchronous readback in one
executor submission and an update in the next. The copy must be recorded
before the update. The CPU can encode the update while the driver is still
accepting earlier work. Access to the copied bytes has a later deadline.

| Observation | What we know | What may still be pending |
| --- | --- | --- |
| Inbox admission | The worker has responsibility for a request | Planning and the driver call |
| Replay released | The next replay may use the encoder | Acceptance of earlier requests |
| Successful acceptance | The covered native submits succeeded and their points were published | GPU execution |
| Ordered CPU retirement | The executor can publish the serial and complete its CPU fence | GPU work and readback availability |
| GPU completion of the copy | The copy point has passed and the result can be published | Other queues using the original texture |

The table describes guarantees. Several observations can occur in a
different wall-clock order. A fast driver can finish acceptance before
the RHI thread releases replay.

### What the executor keeps

An asynchronous copy takes a `ReplayBoundary` handoff. It seals the copy
and records the pending point and destination range. Even a first
`SubmitFence(None)` can therefore have backend work to account for.
A following `SubmitFence(SubmitToGPU).Wait()` waits for ordered CPU
completion. Check the readback itself before reading the bytes. Canceling
interest in the result cannot free the destination under a running copy.

`SealReplay` joins nested replay work, detaches encoder state and leaves
a compact `FRetirement` with the information needed for ordered completion.
`RHI.ReplayReleased` allows the next replay to proceed. A backend ticket's
`Ready` event tells the executor when it can examine the result. Retirement
also needs the previous serial to retire.

Try reversing two ticket completions in a test backend. Resolve the second
ticket first. Both CPU fences stay pending. Resolve the first successfully
and both can retire in order. Holding the entire translation state until
this moment would unnecessarily extend its lifetime. Publishing the second
serial early would let a caller infer that the first submission succeeded.

An executor marker occupies no inbox slot and emits no GPU work. It covers
the earlier requests even when the worker already detached the block.
Synchronous operations such as presentation and device idle still join
admitted work. Inline replay can finish acceptance directly.

Follow [submission and completion](../Runtime/Rendering/RHI/RHICommandExecution.md#submission-and-completion)
into [RHICommandList.cpp](../../Engine/Source/Runtime/RHI/Private/RHICommandList.cpp)
and [RHIThread.cpp](../../Engine/Source/Runtime/RHI/Private/RHIThread.cpp).

## 6. Read the measurements

Use three questions when reading a trace. Which dependency changed?
Did the intended intervals overlap? Did the time to the required result
improve? The following experiments answer different parts of that sequence.
All timings below are historical diagnostics in microseconds.

### Could the GPU run both readers at once?

The [async compute experiment](../Development/Build/RenderingPerformanceBaselineReceipt20261224Async.md#diagnostic-observations)
compared a single queue (Serial), two same-family queues with an explicit
compute-to-raster edge (Ordered), the same topology with independent reads
(Shared), and separate families with exclusive ownership (Dedicated).
Comparing Ordered and Shared holds queue topology constant.

For each sample, take both reader intervals on a common GPU time axis.

```text
overlap = max(0, min(endR, endC) - max(startR, startC))
gap     = max(0, max(startR, startC) - min(endR, endC))
```

A zero overlap can mean adjacent work or a long idle gap between readers.
Measure both. The table reports the median of three run medians and counts
positive intersections across all three runs of 120 samples each.

| Size and mode | Positive overlap | Overlap | Gap | GPU frame |
| --- | ---: | ---: | ---: | ---: |
| 1024² Shared | 0 / 360 | 0.0 | 147.4 | 916.9 |
| 2048² Ordered | 0 / 360 | 0.0 | 240.3 | 2792.6 |
| 2048² Shared | 353 / 360 | 1412.3 | 0.0 | 3169.5 |

At 1024² a legal fork still left a gap. Check when the CPU supplied each
queue and how long the readers ran. At 2048² the fork often produced real
overlap, yet the Shared frame median exceeded Ordered by 376.9 µs. Both
reader intervals grew. Shared hardware resources can stretch concurrent
work, and this capture also had competing GPU load. The trace cannot
isolate the cause. Reconstruct the critical path per sample before taking
percentiles. Subtracting separately aggregated medians cannot recover it.

### Did taking the inbox in blocks save time?

In the [sixteen-request forward dependency case](../Development/Build/RenderingPerformanceBaselineReceipt20261225Inbox.md#sixteen-requests-with-a-forward-dependency),
compare Before 1 and After 1. Graphics was parked while fifteen independent
compute calls could issue.

| Median host interval | Before | After |
| --- | ---: | ---: |
| Producer waiting for an inbox slot | 35.9 | 2.9 |
| Blocking acceptance join | 56.6 | 87.7 |
| First handoff through acceptance | 96.5 | 93.6 |

The producer reached the join sooner. It had no useful work left to do
there. Looking only at the first row would suggest a large win. The last
row measures the whole operation directly. The obvious next experiment
is to put useful replay work between the handoff and the join.

### Can the RHI thread use the time it got back?

The [cross-submission experiment](../Development/Build/RenderingPerformanceBaselineReceipt20261225CrossSubmission.md)
used the same binary for immediate drain after a copy and deferred
acceptance. The second replay had eight uploads in the rows below.
Each cell with a pair reports median / p95 over 360 samples per arm.

| Repetition | Immediate CPU fence | Deferred CPU fence | Deferred second replay overlapping first driver call |
| --- | ---: | ---: | ---: |
| A | 111.4 / 146.8 | 70.0 / 111.5 | 358 / 360 |
| B | 108.4 / 172.6 | 71.4 / 133.6 | 358 / 360 |

Immediate controls had zero intersections. Deferred replay overlapped the
driver in 716 of 720 samples. CPU fence medians fell by 37.2% and 34.1%.
A zero blocking join on the RHI thread can coexist with a pending ticket
on the CPU fence. This is a host-side result for a controlled workload.
It gives no direct estimate of GPU overlap or game FPS. Also inspect the
32-upload rows in the report. Repetition A's p95 rose from 160.1 to 263.4.

For a new comparison, follow the [GPU protocol](../Development/Build/RenderingPerformanceBaseline.md#rdg-async-compute)
and [replay protocol](../Development/Build/RenderingPerformanceBaseline.md#readback-acceptance-and-replay).
Keep queue topology, inputs and validation settings fixed within each pair.
Record the output check, sample count, median and tail together.

## 7. Follow the last reference all the way to destruction

The join before W protects the contents of the texture. W itself can still
be in flight when the caller drops the final reference. We now have three
different questions. Can the CPU wrapper die? Can the allocator overwrite
a particular range? Can the device destroy the image and release its memory?

### Why limiting outstanding submissions missed the problem

Consider throttling replay at four submissions or 8 MiB of recorded data.
By the time acceptance was pending, `TranslateSlice` had already destroyed
the translated command lists. Their recorded byte count described past
work. It could neither measure live backing memory nor tell us which
native handles were safe to destroy. A window could also stall replay
before useful work like the eight uploads above.

The executor can drop translation state at handoff and keep small ordered
retirement records. At normal frame end, `FFrameSync::Sync` keeps one
Render fence and two RHI fences. This limits frame lead but leaves the
number of submissions within a frame unbounded. Use
`RHIGetRetirementStats` to distinguish a growing backlog from a transient
peak. Its pending count includes ready tickets waiting behind earlier ones.
Track outstanding retirement records, charged allocator ranges and pending
native deletes separately. A budget for readback memory should follow the
actual reserved ranges through pending and submitted work.

### What UE 5.8 separates

| Responsibility | UE reference path | Durin path |
| --- | --- | --- |
| Collect CPU wrappers | Submission gathers deletes and a flush can drain recursively. `Submit_Close` calls `RHIProcessDeleteQueue`. | Ordered RHI deletion drains cascading releases and invokes the backend hook. |
| Recycle completed payloads | `FVulkanQueue::ProcessInterruptQueue` in `VulkanQueue.cpp` processes completed payloads. | Each physical queue publishes its contiguous completed prefix after payload cleanup. |
| Destroy deferred native objects | Vulkan end-frame processing reaches `FDeferredDeletionQueue2::ReleaseResources` in `VulkanMemory.cpp`. `EnqueueEndOfPipeTask` joins fresh queue signals and the previous task. | The hook seals a batch against existing queue tails and outstanding recordings. Maintenance drains eligible batches in order. |

The important difference is a sealed recording that has left the encoder
but has no native timeline value yet. A fresh queue signal could get ahead
of that recording in Durin. Taking account of pending recordings lets us
cover this gap without submitting empty work or guessing a frame delay.

### Walk through a deletion batch

1. The final `FRHIResource::Release` queues a wrapper for ordered CPU
   deletion. Destroying a view may release the last reference to its
   texture. The RHI drain follows those cascading releases. Vulkan
   destructors enqueue native handles and associated allocations.
2. `RHIProcessDeleteQueue` detaches the incoming list under a mutex.
   Handles arriving afterward go into the next batch. Outside the lock,
   one end-of-pipe boundary covers the whole detached list.
3. For each physical queue, capture the assigned tail and outstanding
   recordings that still lack assigned values. The snapshot is conservative.
   It can include unrelated work already present on that queue.
4. At maintenance, check the oldest batch. Its captured work must have
   completed or been safely canceled before submission. Drain eligible
   batches in FIFO order. An empty pump leaves existing boundaries fixed.
   GPU progress enables destruction. The owner still has to run the pump.

Suppose graphics has an assigned tail of 42. Compute has completed its
assigned work but still holds recording K. Seal the deletion batch, then
record L. When graphics reaches 42, K still protects the image. If K is
accepted, wait for its completion. If K is discarded before submission,
its cancellation resolves that obligation. L entered after the snapshot
and cannot extend it. An ambiguous submit failure cannot prove cancellation.
A failed queue blocks normal release until teardown.

### Which leases can disappear?

Earlier payloads held a second table of strong references to ordinary
wrappers. When those references finally dropped on GPU completion, each
destructor could pick up still more unrelated work. The table duplicated
CPU ownership during replay and postponed the start of native deletion.

| Object | Why its lifetime ends where it does |
| --- | --- |
| Ordinary texture, buffer or view wrapper | Replay owners, validation and pending bindings cover CPU use. Native deletion covers the handle after wrapper destruction. The extra primary payload table can go. |
| Mapped slice, upload range or uniform range | A live buffer handle does not prevent a later write to the same bytes. Preserve the range until its consumer finishes. |
| Descriptor pool, query or event | Reset, reuse or direct destruction can invalidate recorded commands. Preserve the corresponding owner or reservation. |
| Secondary recording result | Collection still reads its recorded ownership data. Keep its translation lease through collection. |

A useful review question is what could be overwritten, reset or destroyed
if this reference disappeared right now. A precise answer identifies the
owner and the event that releases it.

See [payload ownership](../Runtime/Rendering/RHI/VulkanMemoryAndGPUCompletion.md#payload-resource-ownership)
and [native deletion batches](../Runtime/Rendering/RHI/VulkanMemoryAndGPUCompletion.md#native-deletion-batches).
Read [VulkanDevice.cpp](../../Engine/Source/Runtime/VulkanRHI/Private/VulkanDevice.cpp)
alongside [VulkanQueue.cpp](../../Engine/Source/Runtime/VulkanRHI/Private/VulkanQueue.cpp)
to follow the handoff between queue publication and deletion.

## 8. Test your understanding in the debugger

Start with a prediction. Stop at the point where the prediction could
first become false. These tests isolate different parts of the same story.

| Question | Test to open | What to look for |
| --- | --- | --- |
| Did both readers get the same fork and join? | [RDGTransitionTests.cpp](../../Engine/Tests/Native/RenderCoreTests/Private/RDGTransitionTests.cpp) · `SharedTransitionParticipantsReplayOneObjectPerForkAndJoin` | Compare transition identity across participants and count the joins. |
| Can a later replay run while an earlier fence is pending? | [RHICommandListTests.cpp](../../Engine/Tests/Native/RHITests/Private/RHICommandListTests.cpp) · `ReplayAdvancesWhileAcceptanceAndSerialRetirementStayOrdered` | Resolve tickets out of order and check the published serial. |
| Can a readback overlap useful work? | [VulkanMemoryPolicyTests.cpp](../../Engine/Tests/Native/VulkanRHITests/Private/VulkanMemoryPolicyTests.cpp) · `ReadbackCopiesOverlapReplayButHoldTheExecutorFence` | Distinguish entry into the next replay from completion of its fence. |
| Can a wrapper die before the last native use? | In the same file, `SubmittedPrefixCanDropWrappersWhileASealedSuffixStillProtectsNativeDeletes` | Compare wrapper destruction with native allocation release. |
| Can a new recording prolong an old deletion batch? | In the same file, `DeleteBatchesCaptureOnlyRecordingsPresentAtTheirCut` | Cancel recordings on either side of the snapshot separately. |

For a frame that still looks slow, start at the first consumer that was
late. Walk backward to the last producer it needed. If the graph forced
an order, check access declarations and ownership. If the graph allowed
overlap, inspect the first dependent submit info and the host time at which
it reached the driver. If both readers actually overlapped, compare their
durations and the final join against the serial control. If the symptom is
memory growth, follow one allocation through section 7 and find the oldest
outstanding obligation. Each path leads to a different change and a
specific measurement that can disprove it.

Continue with [One frame from CPU input to GPU presentation](FramePipeline.md)
to see how these submissions fit into the game loop and where a slow
queue can stall a later frame.

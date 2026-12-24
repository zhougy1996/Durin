# One frame from CPU input to GPU presentation

Summary: Trace a camera movement through Durin and UE 5.8, find where each CPU thread hands work to the next, and distinguish frame pacing, GPU completion and visible output.

Last reviewed: 2026-12-25

For a first reading, start with the camera example below. To investigate
a capture, jump to [presentation](#6-why-present-can-happen-before-endframe),
[frame pacing](#7-work-through-three-frames-of-pacing) or the
[profiler guide](#8-read-a-slow-frame-backwards). UE source paths in
this chapter are relative to `Engine/Source/Runtime`.

## 1. What are we optimizing?

Move the camera a little to the right. Which image will show the change?
When can the engine sample the next input? When can it safely overwrite
the memory that described the old camera? Those are three different times.

Two goals drive the design.

- **Throughput** measures how often we finish another frame once the
  pipeline is full. Preparing the next view while the GPU draws the
  previous view can increase throughput.
- **Latency** measures how long this input takes to affect visible pixels.
  Preparing too many frames ahead can leave a newer camera pose waiting
  behind several older ones.

Start with a toy model. Give game work 3 ms, rendering 4 ms, RHI replay
2 ms, submission 1 ms and GPU execution 6 ms. Assume independent stages,
a whole-frame handoff at each boundary, no contention, no pacing and
immediate access to a free image. Exclude display time.

| Stage | Frame A | Frame B | Frame C |
| --- | ---: | ---: | ---: |
| Game | 0–3 | 3–6 | 6–9 |
| Render | 3–7 | 7–11 | 11–15 |
| RHI | 7–9 | 11–13 | 15–17 |
| Submission | 9–10 | 13–14 | 17–18 |
| GPU | 10–16 | 16–22 | 22–28 |

All times are milliseconds from the same origin. Frame A takes 16 ms.
The GPU then finishes a frame every 6 ms. Frame C's input at 6 ms reaches
GPU completion at 28 ms, a latency of 22 ms. Its submission finished at
18 ms, leaving 4 ms in the GPU queue. Continuing this schedule indefinitely
would grow the backlog. This is why a fast game thread sometimes **should**
wait. In a real frame, smaller handoffs can overlap even within A, and
competing CPU threads can slow each other down.

The rest of this chapter follows a successful, window-backed Durin scene
with a dedicated Render Thread, a dedicated RHI Thread and Vulkan timeline
semaphores. UE references use the **5.8** source tree. The diagrams are
teaching examples. The [previous chapter](AsyncComputeAndVulkanSubmission.md)
contains measured experiments on individual parts of this path.

## 2. Draw the lanes and the arrows

The CPU runs all four named threads below, along with worker tasks and
completion processing. In profiler conversations, “CPU” sometimes means
only the Game Thread. Check which interval a number actually covers.

```text
Game Thread          tick → publish view → pace on older CPU fences
                                ↓
Render Thread             build graph → record RHI commands
                                             ↓
RHI Thread                           translate → hand off payloads
                                                        ↓
Submission Thread                                plan → submit
                                                           ├→ CPU acceptance
                                                           ↓
GPU queues                                             execute → signal
                                                                   ↓
Interrupt processing                              retire and publish point
```

Follow the arrows as dependencies. CPU acceptance feeds ordered executor
retirement. Published GPU points enable resource reuse. These paths can
affect different frames. The RHI owner can wait for a reusable slot, which in
turn can delay an older CPU fence at the Game Thread. Presentation adds
another branch from rendering to the window system, detailed in section 6.

| Owner | Input | Product handed onward |
| --- | --- | --- |
| Game Thread | Input, world state, window layout | Ordered scene updates, a sealed view family and output callbacks |
| Render Thread | Published scene data and views | Passes, dependencies and recorded RHI commands |
| RHI Thread and eligible translation tasks | Recorded commands and bindings | Backend command buffers, waits, signals and retained storage |
| Submission Thread | Requests containing sealed payloads | Native queue submissions and accepted sync points |
| GPU | Command buffers and synchronization | Written images, buffers and queue signals |
| Interrupt processing | Completed queue prefixes | Published completion, released payload ownership and resolved timings |
| Presentation system | Image and rendering-done wait | An image eligible for display under the selected presentation policy |

Two different kinds of parallelism are easy to confuse. Moving driver
calls onto another CPU thread can free the RHI owner even with a single
graphics queue. A compute queue can overlap GPU work only if dependency
and hardware conditions allow it. Count CPU threads and physical queues
separately.

## 3. Game Thread to Render Thread

### Follow the camera

In [EngineLoop.cpp](../../Engine/Source/Runtime/Launch/Private/EngineLoop.cpp)
the normal ready host ticks the engine. Assume this tick consumes our
input and updates the camera. When all windows are minimized, the loop
can skip `RenderEngineFrame`. A logic tick therefore need not produce an
image.

Open [EngineFrame.cpp](../../Engine/Source/Runtime/Launch/Private/EngineFrame.cpp)
and follow `RenderFrame` on the Game Thread.

1. Capture the logic and render counters by value. Enqueue `BeginFrame`.
   Its Render Thread body installs the captured counters, selects graphics,
   dispatches RHI begin and invokes the renderer's begin hook.
2. Build the Mona UI and prepare surfaces. This determines viewport sizes
   and visibility. A camera projection built with the previous window
   size could be wrong even with a perfectly synchronized GPU.
3. Call `RedrawViewports`. The view family carries the camera parameters
   for the scene we want to render.
4. Submit UI work and surfaces. An offscreen scene may feed a later UI
   composition. A window-backed view can finish its own window draw.
5. Enqueue `EndFrame`, run `FFrameSync::Sync(EndFrame)` and advance
   `GRenderFrameCounter`. Section 7 works out which older work this waits for.

An enqueue has two useful timestamps. The first is when the producer
posts the command. The second is when the consumer starts its body.
A 30 µs enqueue followed by a 2 ms delay before execution points us
toward earlier Render Thread work or scheduling. Charging the 2 ms to
the camera update would send us looking in the wrong place.

### What crosses the thread boundary?

In [SceneViewport.cpp](../../Engine/Source/Runtime/Engine/Private/Client/SceneViewport.cpp),
`BeginRenderingViewport` chooses the output and captures a receipt and
generation. In [SceneViewFamily.cpp](../../Engine/Source/Runtime/Engine/Private/SceneViewFamily.cpp),
`IRendererModule::BeginRenderingViewFamily` sets up view extensions, sends
outstanding world updates and calls `SealForRenderQueue`. It moves the
family and output into the `RenderViewFamily` command.

Imagine the next tick changes the camera before this command runs.
A lambda that looked up the current camera on execution could combine
the next pose with the current frame's scene updates. The sealed family
gives the consumer the intended view. Shared scene objects still need
their own publication and lifetime rules. Moving the family does not
deep-copy the world.

### Compare the outer loop with UE

Read `FEngineLoop::Tick` in UE's `Launch/Private/LaunchEngineLoop.cpp`.
The following sequences show selected host calls in source order.
Enqueue positions say when a command enters the stream.

```text
UE 5.8   enqueue BeginFrame → engine tick and view work → scene end work
         → FFrameEndSync::Sync → later enqueue of final EndFrame

Durin    engine tick → enqueue BeginFrame → UI layout → scene → UI submit
         → enqueue EndFrame → FFrameSync::Sync
```

In UE, distinguish the per-scene `FScene_EndFrame` command from the
later `EndFrameRenderThread` command. A fence inserted between them
cannot prove that the latter has run. In Durin the final command already
precedes the frame fences. The normal pacing policy can still wait on
older fences. Always locate both the fence insertion and the fence being
consumed before comparing two traces.

## 4. Render Thread to RHI Thread

### Turn a view into commands

`SubmitFamily_RenderThread` obtains the target, calls
`RenderViewFamily_RenderThread` when it has one and runs the output
callback. A direct window output records `BeginDrawingViewport` and
obtains a back-buffer wrapper. The distinction between that wrapper
and a particular swapchain image will matter shortly.

Follow [RendererModule.cpp](../../Engine/Source/Runtime/Renderer/Private/RendererModule.cpp)
into the [scene pipeline](../../Engine/Source/Runtime/Renderer/Private/Renderers/SceneRenderPipeline.cpp).
The renderer prepares inputs and declares passes in the Render Dependency
Graph (RDG). A simplified example for our camera is as follows.

```text
view constants → depth → opaque shading → output transform → overlay
                   └────→ optional independent reader ─────→ join at reuse
```

The actual [frame schedule](../Runtime/Rendering/Pipeline/RendererFramePreparation.md#render-graph-frame-schedule)
depends on enabled features. RDG sees declared reads and writes, can
discard unused work, determines transitions and chooses eligible queues.
A pass that only records a draw can finish on the CPU before its vertex
shader has ever run. `Graph.Execute` drives recording through the Render
Hardware Interface (RHI). The CPU time in that call includes work needed
to produce commands and any waits encountered there.

UE's counterpart starts at `FRendererModule::BeginRenderingViewFamilies`
in `Renderer/Private/SceneRendering.cpp`. Look for
`FSceneRenderBuilder`, linked scene renderers and `AddRenderer`.
The builder can collect work for several views and captures. Counting
view families, graphs, presents and engine frames will produce different
totals in a multi-window editor.

### Why an immediate command list can still be asynchronous

Think of a draw at three points in time.

1. The Render Thread records a pipeline, bindings and draw arguments.
   A uniform update copies its data into command-owned storage.
2. Replay interprets these commands in order. The backend binds the
   version of the uniform allocation visible at this draw and encodes
   native commands. A later update can install another version.
3. The GPU reads the earlier bytes. The original CPU command may already
   be gone. The range must survive until its consumer completes.

The immediate list gives ordered access to the executor. The executor
can dispatch ready work before closing the whole submission. Eligible
translation tasks can record independently, while mutations such as
present require the proper ordering. A later list finishing translation
first does not give it permission to present ahead of the draw.

In [RHICommandList.cpp](../../Engine/Source/Runtime/RHI/Private/RHICommandList.cpp)
compare `TranslateSlice`, `SubmitCommands`, `SealReplay` and `SubmitFence`.
UE's `RHI/Private/RHICommandList.cpp` groups translation jobs in
`FRHICommandListExecutor::FSubmitState`. Follow the finalized platform
lists through `Submit_SubmitToGPU` and the closing work in `Submit_Close`.
These are useful places to separate time spent translating commands
from time spent handing them to the backend.

## 5. RHI Thread to Submission Thread to GPU

### Where the driver call runs

During replay, a Vulkan context builds a **payload** containing work for
one physical queue. A payload can carry command buffers, waits, signals
and storage owners. Sealing freezes its contents. A coordinator can
collect several sealed payloads into one request. Each physical queue
assigns its own timeline values when preparing native submissions.

In [VulkanSubmission.cpp](../../Engine/Source/Runtime/VulkanRHI/Private/VulkanSubmission.cpp)
the RHI owner can pass requests to `RHISubmissionThread`. The worker
takes the available inbox block, plans the work and enters the driver.
A queue head waiting for an unresolved producer blocks its own suffix.
Another queue can make progress. Several native submit infos can share
a driver call while retaining their individual waits.

UE's `VulkanRHI/Private/VulkanSubmission.cpp` gives a useful comparison.
`RHISubmitCommandLists` enqueues platform lists and kicks submission.
`ProcessSubmissionQueue` distributes the payloads to each queue's
`PendingSubmission`, visits queues through `SubmitQueuedPayloads` and
wakes interrupt processing. Compare the responsibilities before comparing
data structures. Durin's bounded inbox, dependency index and executor
acceptance tickets are local implementation choices.

Both engines support configurations in which the work runs without a
separate submission worker. In UE inspect `r.Vulkan.Submission.UseSubmissionThread`
and `r.Vulkan.Submission.UseInterruptThread`. In Durin inspect the
[submission thread conditions](../Runtime/Rendering/RHI/VulkanMemoryAndGPUCompletion.md#submission-thread).
For example, `DURIN_VULKAN_SUBMISSION_THREAD=off` at device creation
puts native planning and submission on the RHI owner. A missing profiler
lane can be expected in that configuration.

### Which work can leave the RHI thread early?

Imagine an asynchronous copy of the camera image followed by uploads
for another view. The first driver call is slow. In an eligible deferred
path the following ordering is possible.

```text
RHI owner      encode copy → hand off → release replay → encode uploads
Submission                       └→ enter driver ───────────→ accepted
CPU retirement                                                └→ fence
GPU                                     submitted work → copy completes
```

There are three separate decisions here.

- **Admission** transfers a request to the worker. A request can still
  be waiting for a dependency or fail during submission.
- **Replay release** lets the next eligible replay use the encoder.
  A pending ticket can keep the earlier CPU completion unresolved.
- **Acceptance** establishes the native submission result. Ordered
  retirement also waits for earlier serials. Durin's executor CPU fence
  includes this guarantee for the covered submissions.

The actual GPU can start work while a driver call is still in progress.
The host observes acceptance and device progress through different
mechanisms. A user waiting for the copied pixels must check readback
completion. A user waiting to recycle the encoder can proceed much earlier.

The overlap above is conditional. Frame begin waits for prior closure.
Present joins admitted submissions. A synchronous readback can create
a device wait. A capture full of these boundaries will have fewer places
to hide driver time. See the [executor contract](../Runtime/Rendering/RHI/RHICommandExecution.md#submission-and-completion).

### How completion comes back

On the device, a graphics queue can signal a point after producing depth.
Compute may wait on that point before reading depth. Independent graphics
work can proceed until it needs the compute result. The eventual join
protects that consumer. A semaphore expresses queue synchronization.
Image layouts and access transitions still need the appropriate barriers.

In threaded timeline mode, [VulkanCompletion.cpp](../../Engine/Source/Runtime/VulkanRHI/Private/VulkanCompletion.cpp)
runs `RHIInterruptThread`. Follow `ProcessInterruptQueue` in
[VulkanQueue.cpp](../../Engine/Source/Runtime/VulkanRHI/Private/VulkanQueue.cpp).
The consumer retires completed payloads in queue order and publishes the
completed prefix. A native value shared by multiple payloads is published
after the group has finished cleanup. UE has the corresponding queue
method in `VulkanRHI/Private/VulkanQueue.cpp`.

This gives us two useful timestamps even after the GPU finishes. The
device signals a value, then host processing makes completion observable
to engine consumers. A delayed host notification can extend a CPU wait
without lengthening the shader. Check both when investigating a late
readback or a large pool of pending command buffers.

## 6. Why Present can happen before EndFrame

Follow one successful window image. This is where the straight line
from Game Thread to GPU branches into rendering, presentation and reuse.

```text
Window system   acquire image i                              present image i
                       │                                            ↑
Graphics queue         └→ wait available → draw → signal finished ──┘
                                             │
CPU replay      prepare output → submit draw → join acceptance → queue present
                                                                  │
                                              later frame end ←───┘
```

The upper arrows describe device dependencies. The lower row describes
CPU calls. The CPU can queue a present whose rendering-done semaphore
has yet to signal.

1. **Choose the output.** The Render Thread obtains a back-buffer wrapper.
   In [VulkanViewport.cpp](../../Engine/Source/Runtime/VulkanRHI/Private/VulkanViewport.cpp)
   getting the wrapper enqueues a lambda. At replay,
   `FVulkanBackBuffer::OnGetBackBufferImage` acquires the concrete image
   when needed and restores its tracked state. Holding the wrapper on
   the Render Thread does not grant immediate access to an image.
2. **Protect the first use.** The context adds the acquisition semaphore
   wait at color attachment output for this path. The CPU can record work
   while the device still owes that wait. The swapchain chooses image i.
3. **Finish the draw.** The renderer finishes output and any overlay.
   `EndDrawingViewport` records a command. During replay with present
   enabled, it calls `RHIFinalizeForPresent`. `PreparePresent` commits
   image state, checks per-image resource reuse and adds the rendering-done
   semaphore signal. The executor submits the finalized batch.
4. **Queue the presentation.** In [VulkanContext.cpp](../../Engine/Source/Runtime/VulkanRHI/Private/VulkanContext.cpp),
   `RHIEndDrawingViewport` calls `DrainSubmissions` before viewport
   `Present`. The RHI owner needs the relevant work submitted. The
   presentation operation waits for the rendering-done semaphore.
   UE's `FVulkanViewport::Present` in `VulkanRHI/Private/VulkanViewport.cpp`
   similarly uses `FlushCommands(EVulkanFlushFlags::WaitForSubmission)`
   before the standard native present path. UE also has delayed acquire,
   custom presentation and platform-specific pacing paths.
5. **Observe the result.** [ViewportPresentation.cpp](../../Engine/Source/Runtime/MonaCore/Private/Rendering/ViewportPresentation.cpp)
   samples a presentation serial before and after the command. An advance
   lets it record the consumed generation as presented. This distinguishes
   a produced scene from an output consumed by a successful presentation.
   Measuring the moment a pixel lights up requires further display evidence.

An offscreen camera can produce a texture without presenting anything.
Several offscreen views may be composited into one window. A second
window may present separately. This is why Durin submits the final draw
at the viewport boundary even though more work can arrive before the
engine's frame end.

## 7. Work through three frames of pacing

### First separate the counters

| Identity | Who advances or chooses it | Example use |
| --- | --- | --- |
| `GFrameCounter` | Game loop | Identify the logic tick that sampled the camera |
| `GRenderFrameCounter` | Render-frame producer on the Game Thread | Label the render work enqueued for that tick |
| Executor `FrameNumber` | RHI executor after successful replay of backend end | Select a pacing slot on the next begin |
| Swapchain image index | Image acquisition | Select the concrete image and its presentation resources |
| Queue point | Owning physical queue | Prove completion of a particular prefix |

The Render Thread also receives copies of the first two counters.
Matching values in a simple run are convenient. They do not make the
counters interchangeable. A minimized window, a second viewport and a
frame that submits several batches each break a different one-to-one
assumption.

### Limit how far the Game Thread can lead

Read `FRenderCommandFence::BeginFence`, `Wait` and `FFrameSync::Sync`
together in [RenderingThread.cpp](../../Engine/Source/Runtime/RenderCore/Private/RenderingThread.cpp).
A Render fence posts an ordered signal. An RHI fence first runs a render
command that captures `SubmitFence` from the executor. With an initialized
backend that includes `SubmitToGPU`. A waiter first needs the render
command to have installed the fence, then needs that CPU fence to finish.

Let R0 mean the Render fence for frame 0 and H0 its RHI CPU fence.
Start with empty queues and normal end-of-frame pacing. Entries below
are the fences consumed at each step. A completed fence costs no blocking
time even when policy requires checking it.

| At end of | Insert Render fence, then consume | Insert RHI fence, then consume | Entries retained after sync |
| --- | --- | --- | --- |
| 0 | R0, none | H0, none | R0 and H0 |
| 1 | R1, R0 | H1, none | R1 and H0 H1 |
| 2 | R2, R1 | H2, H0 | R2 and H1 H2 |
| 3 | R3, R2 | H3, H1 | R3 and H2 H3 |

At the end of frame 2, hold H0 unresolved. The Game Thread can already
have enqueued frame 2. The Render Thread can continue dispatching while
the Game Thread waits. Release H0 and the Game Thread can return even
with H1 still pending, provided R1 is done. This is the origin of the
N−1 Render and N−2 RHI rules. The engine retains fence entries regardless
of how far the consumers actually got.

`FFrameSync::Sync(Threads)` reduces both retained counts to zero. It
joins the captured CPU work. Device idle is a separate operation. Forcing
a full sync on every camera change would remove the very overlap the
pipeline was designed to allow.

### Compare UE 5.8 pacing modes

In `RenderCore/Private/RenderingThread.cpp` inspect `FFrameEndSync::Sync`
and `FRenderCommandFence::BeginFence`. With normal frame overlap enabled,
UE retains one Render fence and selects a second depth as follows.

| UE setting | Second fence target | Frames of overlap at that depth |
| --- | --- | ---: |
| `r.GTSyncType = 0` | RHI Thread | 2 |
| `r.GTSyncType < 0` | RHI Thread | 2 plus the absolute value |
| `r.GTSyncType = 1` | RHI Thread | 1 |
| `r.GTSyncType >= 2` | Swapchain, falling back to RHI Thread with VSync off | 1 |

UE's swapchain branch requests a flip event for the preceding present.
Disabling `r.OneFrameThreadLag` forces full synchronization. Durin's
normal counts resemble UE's zero mode. The exact command covered and
the backend acceptance guarantee still depend on each implementation.
The switches in this table apply to UE only.

### Limit GPU lead independently

Now follow **executor** frames 0, 1 and 2. The current
[FrameInFlight constant](../../Engine/Source/Runtime/RHI/Public/RHIDefinitions.h)
is two. [VulkanDynamicRHI.cpp](../../Engine/Source/Runtime/VulkanRHI/Private/VulkanDynamicRHI.cpp)
selects `FrameNumber % FrameInFlight` at begin, polls queues and calls
`FVulkanFrame::Prepare`. The slot holds its previous graphics completion
requirement.

| Executor frame | Pacing slot | Begin checks | End installs |
| --- | ---: | --- | --- |
| 0 | 0 | Initially empty | Graphics point A |
| 1 | 1 | Initially empty | Graphics point B |
| 2 | 0 | A must have completed | Graphics point C |

At frame end, `SubmitEndFrame` dispatches ordered end and resource
deletion work. `RHIFinalizeForEndFrame` captures the graphics point
before sealing. Submission and `RHIEndFrame` install the requirement
on the current slot. On its next use, `Prepare` waits for that exact
requirement. An early Render Thread return from `SubmitBeginFrame`
can coexist with a long RHI wait in `Vulkan.BeginFrame.FrameSlotWait`.

**Try the two waits together.** Suppose H0 has completed but graphics
point A is pending. The Game Thread can pass its H0 check. The RHI owner
can still stall on slot 0. If the stall persists, H2 can be late, which
the Game Thread may observe at the end of frame 4. The wait shows up
several frames away from the work that caused it.

A pacing slot, an acquired image and a reusable allocation each have
different prerequisites. With swapchain maintenance support, a pending
per-image present fence may require `Vulkan.Presentation.WaitPresentFence`.
An independent compute payload may still own memory after graphics point
A completes. Follow the [resource lifetime example](AsyncComputeAndVulkanSubmission.md#7-follow-the-last-reference-all-the-way-to-destruction)
before using any frame index as permission to free memory.

## 8. Read a slow frame backwards

Suppose the Game Thread spends 5 ms in `EngineLoop.RenderSyncWait`
at the end of frame 104. Resist the temptation to optimize the code
inside the wait. Find the work that could have released it earlier.

1. Identify the fence. Under the normal policy, look for Render 103 and
   RHI 102. Separate time waiting for the Render Thread signal from time
   waiting for the captured executor fence. The RHI fence also has a
   Render Thread insertion step.
2. If Render 103 is late, follow the queued view family. Compare the
   enqueue time with the start of its body, graph preparation, recording
   and dispatch. Check whether the render owner was waiting on another
   producer before attributing all of the gap to pass recording.
3. If RHI 102 is late, locate its last unfinished prerequisite. A wait
   at begin can point back to executor frame 100 when the numbering
   aligns. A wait at present can lead to native acceptance or per-image
   reuse. Resolve the actual slot and image before drawing conclusions.
4. Follow a late native request through the worker. A long driver call
   means host time in the driver. Use GPU timestamps for device duration
   and queue waits for dependencies. Correlate clocks before subtracting
   CPU and GPU timestamps.
5. Recheck the camera result. Compare delivery cadence, high-percentile
   frame time and input age at the latest observable milestone. Label
   that milestone explicitly if display timing is unavailable.

### Profiler landmarks in Durin

| Observed scope | Next question |
| --- | --- |
| `EngineLoop.SceneSubmission` | Was the Game Thread expensive to run, or did the Render Thread start its queued command late? |
| `RHI.BeginFrame.Dispatch` and `RHI.BeginFrame.Replay` | How long did the dispatched work wait to run? |
| `Vulkan.BeginFrame.FrameSlotWait` | Which earlier graphics point owns this slot? |
| `RHI.Commands.Replay` and `RHI.SealReplay` | Is the owner translating, closing a replay or waiting on a prerequisite? |
| `Vulkan.Submission.Backpressure` | Could the producer enter the inbox? |
| `Vulkan.Submission.BuildOrder` and `Vulkan.Submission.QueueSubmit` | How much CPU time went into scheduling and how much into the driver? |
| `Vulkan.Submission.WaitForAcceptance` | Which operation required a blocking join? Deferred ticket latency can appear elsewhere. |
| `VulkanViewport.Present` and `Vulkan.Presentation.WaitPresentFence` | Is time spent presenting this image or preparing to reuse resources from an earlier present? |
| `Vulkan.Completion.WaitInterrupt` | Which queue point was the caller expecting the host to publish? |

Intervals can overlap across threads and nest on one thread. Adding
every scope above double-counts time. For example, if the Game Thread
waits from 10 to 15 ms while a required driver call runs from 11 to
14 ms, those two intervals occupy 5 ms of wall time together. Removing
the call could save less than 3 ms if another prerequisite finishes
at 14.5 ms. The last required event determines when the waiter can run.

### Three experiments to read in the tests

- In [RenderResourceLifecycleTests.cpp](../../Engine/Tests/Native/RenderCoreTests/Private/RenderResourceLifecycleTests.cpp),
  find `EndFrameWaitsForRHIFrameNMinusTwoWhileRenderThreadKeepsSubmitting`.
  Predict whether the third render command can run while the first RHI
  command is blocked. Then inspect which event releases the Game Thread.
- In [RHICommandListTests.cpp](../../Engine/Tests/Native/RHITests/Private/RHICommandListTests.cpp),
  follow `PresentSubmitsTheFinalDrawBeforeFrameRetirement` and
  `ExecutorOwnsFrameNumberAcrossEmptyFrames`. Mark the point where the
  drawing commands leave the executor and the point where its frame
  number advances.
- In [VulkanMemoryPolicyTests.cpp](../../Engine/Tests/Native/VulkanRHITests/Private/VulkanMemoryPolicyTests.cpp),
  inspect `ReadbackCopiesOverlapReplayButHoldTheExecutorFence`. Identify
  the evidence for useful CPU overlap and the separate proof needed to
  access the result.

Return to the original camera movement. The sealed family identifies
which pose was used. The viewport receipt identifies which output reached
presentation. The executor fence identifies how far CPU submission got.
The queue points establish when storage can be reused. Display timing
answers when the player saw it. Choosing the right observation for each
question is the first step toward a useful optimization.

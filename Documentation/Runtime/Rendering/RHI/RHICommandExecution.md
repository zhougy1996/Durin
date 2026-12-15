# RHI Command Execution

Summary: Define recorded GPU command ownership, submission, synchronization, and RHI-thread execution.

Modules: RHI, RenderCore

Durin's renderer records backend-neutral RHI commands into owned command-list
storage and replays them through one executor. The normal runtime uses one
dedicated RHI thread; setting `DURIN_RHI_EXECUTION=inline` keeps the same
executor contract but replays on the rendering thread for focused diagnostics.
`Immediate` identifies the primary timeline and coordination surface, not a
direct backend-call path.

Backends share `IsInRHIExecutionThread()` and `CheckRHIExecutionThread()` from
`RHIThread.h` for execution affinity. When `GRHIThread` exists, only that exact
owner is accepted. Without an RHI thread, execution belongs to the rendering
thread. The registered game thread is accepted only when no rendering thread
exists, so initialization, shutdown, and synchronous single-threaded operation
use the same fallback. A live rendering thread never grants game-thread backend
execution permission. Unknown, worker, and IO threads remain rejected.

`RHIInit`, `RHIInitWithBackendForTests`, and `RHIExit` require the registered game
thread and no live rendering thread. Initialization precedes rendering-thread
launch and shutdown follows rendering-thread stop and join. Threaded RHI
requires a running Core task scheduler. The host starts the scheduler before
`FRHIThread::Start()` and stops it only after `FRHIThread::Stop()` joins the
owner. Starting without a scheduler returns false before creating the thread.
Inline execution does not install a dedicated RHI owner. These entry preconditions
are checked in every build configuration. Actual ordering comes from the managed
thread lifecycle, command queues, fences, and joins. Affinity checks do not acquire
locks or temporary execution permissions; there is no rendering-loop ownership
scope. Thread publication/removal must be synchronized with callers, as with the
rest of the RHI lifecycle. `IsInRHIThread()` retains its thread-role meaning;
`IsExecutingRHICommands()` describes replay scope.

Metal checks lifecycle, command-context mutation and uniform allocation through
the same execution-affinity API, retaining its uniform command-replay checks.
Thread-safe creation factories, pipeline compiler tasks, synchronized snapshots,
and driver completion callbacks retain their own concurrency contracts.

Platform presentation targets are prepared on the game thread. In inline mode,
Mona dispatches viewport creation and resize to the rendering thread and waits
for completion before publishing their result. Vulkan also dispatches native
viewport creation when its game-thread entrypoint is used directly; rendering
execution can create or resize inline without another dispatch. Metal's inline
viewport mutations use the same execution-affinity check. These runtime paths
do not grant game-thread access while a rendering thread is running.

## Results and diagnostics

Detailed resource, transfer, transition, indirect-command, and shader-binding
validation belongs to `Backend/RHIValidation.h`. RHI recording and backend
execution own the checks and diagnostics; ordinary consumers do not receive
operation-specific validation errors. Attachment selection may query
`IsTextureViewDescValid` without consuming diagnostic details. Optional pipeline
precaching returns empty for an invalid description; required acquisition is fatal.
`ToString` formats at presentation boundaries; semantic tests assert codes and
context, never classify by text. Formatting lives in `RHIErrorStrings.cpp`.

`RHICreateTexture`/`RHICreateBuffer` return complete resources; native failures
terminate through the required-success boundary below. Thread work
callbacks return `void`; the queue does not catch execution exceptions. An
exception escaping the RHI worker terminates the process; inline execution
propagates it to the caller. There is no external-failure injection protocol or
failed-serial state machine. Enqueue transfers ownership of the work and returns its nonzero submission
serial. Submission to a closed queue, invalid work, self-enqueue, impossible
frame counts, and serial overflow are fatal. Synchronous enqueue returns after
execution and capture retirement.
Backend `Init` owns partial-state cleanup before propagating its original
exception to the initialization operation's handler. The RHI owner
then destroys the failed backend and releases its module; it does not call
runtime `Shutdown` on a partially initialized backend. Device/invariant failures
stay terminal.
Vulkan startup propagates original enumeration and initialization exceptions
to that initialization boundary. Ordinary native resource factories use the
required-success contract below. Unpublished buffer, image, and view candidates
retain scope ownership. Vulkan startup and swapchain configuration may use local
human-readable reasons; swapchain status handling follows `vk::Result`.

## Command-List Roles

`FRHICommandListBase` owns the common recording surface. All concrete list
types always use the same typed command representation:

- `FRHICommandListImmediate` is the executor-owned primary timeline. It adds
  flush, frame, synchronous-result, and regular-list insertion operations.
- `FRHICommandList` is a movable finite recorder. `FinishRecording()` validates
  and changes it from recording to finished without executing or submitting
  anything. A finished list can be admitted exactly once. A caller may also
  reserve its position with `QueueAsyncCommandList` and transfer the task
  that publishes the finished list. The executor exclusively consumes that result.
- `FRHISubCommandList` records graphics inside one specific parent render-pass
  invocation. It inherits pass placement, but no pipeline/binding state. It
  cannot begin or end a render pass, change pipeline domain, or be submitted as
  an independent list. `FinishRecording()` seals its locally balanced scopes.
  `InsertParallelRenderPass()` transfers ownership of children to their parent in
  array order, including command storage, resource ownership, pipeline creation
  dependencies and draw counts. It preserves the parent's single clear,
  load/store, diagnostic and timing scopes without a flush or GPU submission.
- `FRHIIndependentSubCommandList` exposes draws, vertex/index buffers, dynamic
  raster state, a ready native graphics pipeline and prepared graphics shader
  bindings. Recording checks backend support for the canonical bindings before
  appending a binding command. `InsertIndependentRenderPass()` takes ownership
  of these restricted children and can start native translation after the first
  child publishes. A worker may finish its recorder after insertion and must
  make `FinishRecording()` its last access. The parent executes native results
  in insertion order even when later children publish first.

Renderer mesh passes use `FParallelMeshDrawCommandPass::DispatchDraw` with an
optional `FParallelCommandListSet`. A null set, unavailable scheduler or small
draw range uses `Draw`. Larger ranges are partitioned in final visible-command
order, after dynamic instancing and instance-culling compaction. Each recorder
sets its viewport/scissor and owns a fresh draw-state cache and optional local
statistics. `NewParallelCommandList` prepares the child on the calling thread and
schedules recording with the group's prerequisites. A child of the executing RDG
command list receives the pass declarations and static uniform-buffer defaults.
RDG installs the declared `View`, `Scene`, `BasePass` and `SingleLayerWater` uniform
buffers on each recording list. Mesh draws preserve the pass's `View` binding.
The mesh shader bindings map these slots to stage-specific descriptors.
Each child starts with zero draw offsets. A child of a native parent records outside
RDG even if created inside a graph callback. The rendering thread can service
render-local tasks while joining recorders. For a complete mesh pass the set inserts the children in visible-range order,
then joins recording and merges observations in that same order. Prepared
scene data may be borrowed until the call returns. RHI inspects all published
children before choosing native parallel translation. Actual recorded commands,
including canonical shader bindings and cold pipeline validation, determine whether
the whole pass qualifies. Serial replay and native child submission both consume
the original child order. Inside an already open pass, the set joins all children
before insertion and discards the group if any child failed to finish.
GBuffer and opaque/masked forward paths use this mechanism;
sorted translucency retains serial ordered submission. Native RHI translation
and submission retain the existing executor policy.
`DURIN_MESH_DRAW_RECORDING=serial|parallel|auto` selects the diagnostic recording
policy before tasks launch. Auto uses up to eight recorders, bounded by the
scheduler's worker count, with UE's 64-command default target grain; parallel
permits smaller ranges, while a singleton remains serial.

`QueueCommandList` transfers a finished list to the executor and seals any
earlier immediate segment first. `QueueAsyncCommandList` reserves the same
position with a recording task. Each `FBatch` owns the whole list or the task
that publishes it. The executor consumes the result after publication.
`Submit` takes flags and dispatches the queued lists in order.

Sealing moves the immediate recorder's command list into the batch. The next
recording segment continues the logical state, including open scopes,
bindings and pending draw counts. The execution thread carries only the active
interfaces and submission state across segments. Neither thread accesses
the other thread's mutable recorder.

`FRHICommandListImmediate::DispatchToRHIThread()` explicitly dispatches the
pending ordered prefix and returns its executor serial. It requests neither a
completion wait nor native GPU submission. This dispatch consumes zero frame slots. Inline executors replay on the caller. `IsRHIThreadEnabled()`
queries the owning executor mode without collecting statistics.
`CanDispatchToRHIThread()` checks for open render passes, diagnostic/timing
scopes, buffer locks, and GPU submissions before an opportunistic dispatch. Queueing a
regular list alone does not dispatch it.

There is no bypass path. Normal rendering, immediate lists, and regular lists
all record before executor replay.

## Ownership Through Replay

Each recorded command owns the data needed after its caller returns. Raw byte
payloads, attachment values, parameter arrays, and upload rows are copied into
command storage. Replay saves the next link before calling `ExecuteAndDestruct`.
Each typed record destroys its payload before the next command executes.
If execution throws, storage still owns the failing record and the unexecuted
suffix. Discard destroys all remaining records without executing them.
After each batch translates and publishes late counts, the executor releases
its recording handle and linear blocks. This can happen before the next
segment is ready. A lambda capture guarantees CPU replay lifetime only.
A lambda that emits native work
must arrange backend retention for every dependency of that work.

Before replay, `RHISetReplayStorageOwner` gives GPU contexts an opaque lease
on a resource set. The translator populates it before each native use.
It holds references to buffers, textures, views, shaders, native pipeline
wrappers, attachment owners, transitions, transfers, viewports and timing
reservations. Command nodes, parameter arrays, compile requests, lambdas and
recording tasks stay outside this set. Each parallel translation job has
one writer and one lease shared by its lists. A complete parallel pass
contributes one begin command and one end command in addition to the child
commands. Inserting children inside an already open pass adds no pass commands.
Each segment contributes its own command count to the chain budget. Submission
statistics include attached segments and count late publications once.

Every touched backend payload retains its lease, including intermediate
upload/readback submissions and work recorded without `SubmitToGPU`.
All serial segments in the group share the set, so the last retaining
payload bounds resource release. Backends copy borrowed spans while encoding
and independently own staging allocations, mapped ranges and readback requests.
Clearing active context leases leaves pending and in-flight leases intact.
CPU-only contexts need no GPU retention.

Backend pending shader bindings also retain their resource views independently
of command storage. A partial parameter update preserves unchanged bindings.
When rebuilding the pending owner snapshot, acquire the new references before
releasing the old snapshot; an unchanged explicit view may have no other owner.
Descriptor cache or in-flight submission ownership must not be required to keep
an undispatched pending binding alive.

Explicit GPU submission replay uses `RHIGetQueueContext` on the active
operation context for the ordered queue handoff. Pipeline and non-pipeline
commands use the selected context until
the matching end restores the default context. Pipeline switches change the
command domain without changing the selected physical queue. Each newly
selected context receives the group's resource lease before its first command;
normal completion and exception unwinding detach active owners from every
touched context. Their retained GPU leases remain independent. Single-context
backends keep the default resolver and validate their supported queue at begin.

The recorder never obtains an `IRHICommandContext` or native Vulkan command
buffer. Only executor replay resolves the active context and invokes it. This
keeps an immutable batch movable to another CPU thread without changing its
payload or resource-lifetime contract.

Recorded diagnostic regions and GPU timing begin/end commands follow the same
ownership and replay rules. Region names and timing queries are retained by the
command batch. Diagnostic regions may cross render-pass and same-queue
submission boundaries; regular lists close their own unbalanced regions when
finished. Timing intervals retain their stricter pairing and admission rules.
Timing result reads are nonblocking observations, not
synchronous-result operations. See
[RHI Diagnostics and Conformance](RHIDiagnosticsAndConformance.md).

Regular recorder states are `Recording -> Finished -> Admitted`. Recording
after finish, admission before finish, double admission, an unbalanced render
pass, or an open buffer lock fails at the closest CPU boundary. Moving a list
transfers its exact state and storage and leaves the source inert.

## Submission And Completion

The executor groups pending immediate segments and admitted regular lists. In
threaded mode the FIFO queue assigns each accepted group a monotonically
increasing nonzero serial while holding the queue lock; empty flushes and fences
capture that same queue-owned last-accepted serial. Inline mode preserves the
same serial and completion behavior locally. Empty work without an ordered
event does not manufacture a serial or backend submission.

An unfinished finite recording gates dispatch of its translation and the ordered
suffix. A ready prefix can execute under the same serial. The RHI queue runs
`FRHIThreadWork::Translate` until it returns a dependency or completes. A
dependency schedules the next step on the named RHI thread. Independent
named tasks can run in the meantime. Subsequent submissions remain ordered
behind the current entry. Once ready, the owner invokes `Execute` to submit
and retire the entry. Inline mode waits at the caller boundary for the same
dependencies. The fence covers the whole group, including its trailing frame and submission events.

A parent moves its recorded prefix into `AttachedCmdLists`, followed by the
children in insertion order. Its continuation owns the flat sequence, including
earlier segments from previous insertions. For a complete pass, the prefix ends
with the begin command and the continuation starts with the end command.
An existing pass keeps its caller's begin and end commands. The continuation
resumes the prefix's graphics encoder and GPU submission scope.

`FTranslationExecutor::Dispatch` consumes the attached lists before their root.
Changing execution mode or crossing a parent/child boundary closes the chain.
The parent begins the native pass before child translation. The continuation
that ends the pass depends on all child close tasks. A pending child recording
leaves the current pipe open and gates further dispatch. Both main and local
RHI tasks can run before that recording publishes.
Disabling parallel translation removes
the budget limit. Otherwise the next list starts a new chain if it would
exceed the 256-command budget. An oversized list stays intact. Zero combines
compatible lists and a negative budget splits every list.

Serial and independent chains use the same `FTranslateState::Translate` and
`CloseChain`. Serial translation runs inline on the replay owner. Closing a
serial chain publishes the immediate pipeline and submission state to the
next chain. Serial children borrow the parent encoder. Independent chains
run through an ordered task pipe and detach their resource lease once at
close, before native finalization. After the close dependencies complete,
`FTranslationExecutor::Submit` consumes the results in input order. GPU submission
remains a separate operation controlled by the submission flags.

A worker drains ready replay and finalize operations together. Before yielding
to a child recording gate, the owner dispatches the ready prefix. Later work
can append to a running pipe or resume after its last task if the worker has
drained it. The task that replays the first list in a job acquires its context.
Later lists reuse that context across recording gates, even when the pipe
resumes on another worker. A render-pass child
calls `RHIGetParallelCommandContext` with the native pass retained by the
parent through the join. Context acquisition, worker translation and
finalization are non-throwing boundaries. An escaping exception
is terminal.

A ready finite list can dispatch on its own when the scheduler has at least
two workers and the backend accepts it. All compatible ready primary jobs
are scheduled together. The scheduler controls concurrency. Each independent primary job acquires one native context
and finalizes one result after the last list. Retirement still counts every
source list. Recording gates and serial work bound primary jobs. Cached graphics pipeline
bindings retain the compilation request and resolve the native object during
replay. Publication and required validation still precede use.

Threaded dispatch gates the following serial range or final submit on the
pipe completions of the preceding translation wave. The RHI thread can service
independent named work during this gap. The continuation enqueues results
in order and retires the corresponding CPU storage before immediate replay.
It shares the original admission, resource leases and completion serial.
Inline execution joins locally. A worker dispatch alone does not imply two
lists overlapped.

Vulkan accepts buffer copies and single graphics passes with independently
replayable bindings and unchanged tracked attachment access. Within an open
GPU submission only a stable graphics pass on the graphics queue qualifies.
Waits stay on the owner's earlier payload and the signal follows the ordered
primary on that same queue. External attachments, queue operations, explicit
barriers, diagnostic and timing scopes, readbacks, lambdas and unsupported
bindings stay serial. Serial Graphics lists record directly into the default
context. A finite list has its own active pipeline, while native binding state
belongs to the shared encoder. Each list must establish the bindings it needs.
[RDG](../Pipeline/RenderGraph.md) can queue adjacent owned raster lists
after a common prologue. Barriers stay on the owner and translation still
joins before the next serial segment. Worker participation alone does not
prove overlapping replay.

The owner checks attachment stability and prepares shared uniform ranges.
The worker calls `RHIGetCommandContext(Pipeline)` for independent translation.
Vulkan selects the physical queue without reading or modifying the parent
encoder. When the results join,
the owner seals any open prefix before appending the first translated batch.
Each independent primary creates its logical producer on first payload use. At `RHIBeginRenderPass`,
the recording worker validates initial access and resolves the render pass
and framebuffer through the same caches as serial replay. Stable passes
leave the shared texture tracker unchanged. Secondary jobs inherit the
native pass from the enclosing primary. Queue order follows ordered enqueue
after the jobs join.

Lists share the primary command buffer, descriptor pools and
resource lease within the job. Full compatible private descriptor pools grow from 32 to 64
and then 128 sets. Successful results retain native descriptor pools
through GPU completion. All jobs join before ordered enqueue or following serial work.
The translation probe can force serial execution or observe entry to each
ordinary list by its index in the wave. Install and clear the probe only with replay drained.

Each command list executes its own nodes through `FRHICommandListBase::Execute`.
Worker jobs reference the admitted list until the join. Serial and parallel
render-pass children execute on their own lists with inherited pass placement.
Each ordinary finite list starts with no active pipeline. A translation chain moves
its cached contexts into the list and takes them back after replay. Activation
acquires a missing context for that pipeline. Render-pass children
start with inherited Graphics activation. Selecting `None` clears the active
interfaces and leaves both cache entries available for later activation.
An async-only list creates no graphics encoder. CPU callbacks alone neither
acquire nor finalize encoders.

Nonempty buffer and texture copies require Graphics. RDG activates Graphics
for copy passes. Barriers require an active compute interface on either pipeline.
Queue operations, uploads and diagnostics can still request
an encoder directly for their physical queue. Replay routes ownership releases
to the source queue and acquires to the destination.

Vulkan's `RHIGetDefaultContext()` always returns the device immediate context.
Serial AsyncCompute uses the device's separate compute queue context. Both
device contexts keep their descriptor caches and pending readbacks across
list boundaries. Serial list completion does not finalize either context.
A chain with acquired contexts calls `RHIFinalizeContexts` once. It returns
one batch per nonempty pipeline, or a render-pass child for a parallel pass.
The owner enqueues primary results in job order through
`RHIEnqueuePrimaryTranslation`. Queue handoffs can seal earlier prefixes
during replay. Enqueue adds work to the coordinator without GPU submission.
The immediate stream retains its pipeline selection. The executor schedules
ordinary lists and handles explicit submits. During replay Vulkan may also
submit pending native work to make a readback available or reclaim upload
space. These backend submissions run on the replay owner within the current
executor serial. Both paths finalize pending contexts and submit the ordered
batch through the Vulkan submission coordinator.

Ready normal-priority RHI tasks enter the same main FIFO as replay callbacks.
High-priority tasks may run ahead of queued submissions. A serial covers
accepted submissions through that serial. A CPU task waiting on an external
prerequisite can become ready after a later submission completes. Named waits
on the owner can claim CPU tasks. Only the outer consumer loop advances
ordered replay. Independent jobs acquire and close their own contexts.

RHI queue admission is independent of frame pacing. Entry count, batch count
and owned payload bytes are tracked for peak diagnostics. Producers outside
the game frame loop can accumulate queued work and retained payloads.
Vulkan's two-slot GPU pacing operates independently. Admission is explicit
`Stopped -> Running -> Draining -> Stopped`. Once stopped, a thread object
cannot start again. A new RHI lifecycle creates a fresh thread and serial space.
Submitting after admission closes reports a fatal lifecycle error. The RHI
thread owns immediate replay, graphics and present queue submission, frame
state and ordered backend deletion. Each Vulkan recording context borrows
an exclusive pool from its physical queue on first command-buffer use.
Independent primary and secondary jobs allocate or reuse buffers and begin
recording on the worker. Secondary contexts inherit the parent's render
pass, framebuffer and logical signal. Both kinds of job return the pool
lease during finalization. The parent payload retains secondary command
buffers and descriptor pools until retirement.

Required graphics and compute acquisition and direct cached binds promote
pending compilation to Highest priority. Consumers share a lazy publication
event. Ready PSOs need no event. The compiler publishes the outcome before
signaling, including failure and cancellation. Replay validates the terminal
outcome in order, even for an acquisition without a bind. A failed or canceled
required compilation is fatal.

An immediate list seals its preceding commands before a pending dependency.
This prefix can replay inside an open GPU submission or render pass. The next
segment resumes on the same context without a GPU flush. An independent finite
list gates translation as a unit before acquiring its primary context. A late
recorder publishes its prerequisites with its result. Ordinary render-pass
children contribute prerequisites at the group insertion point. Restricted
independent children retain their individual early translation path.

Threaded dispatch defers FIFO insertion of the dependent suffix, leaving the
RHI thread available for independent named tasks. Inline dispatch resolves
each dependency before entering replay. A Core worker cannot synchronously
wait for pending dispatch work. All segments share one serial and GPU resource
set. Later submissions, trailing events and fence completion remain ordered.

Ordered events execute in this sequence:

1. replay each batch, destroying each CPU command as it completes;
2. optionally submit backend commands;
3. optionally end the frame and, only after successful backend `RHIEndFrame`,
   advance the executor-owned `FrameNumber` once;
4. release the executor's GPU resource lease, preserving backend leases;
5. optionally drain deferred RHI deletion;
6. publish the completed serial.

At the render-thread fence command, the immediate list’s owning executor seals the current prefix with `SubmitFence`. The returned CPU fence targets the serial from that submission, including its ordered trailing actions. An empty submission with no ordered action captures the already admitted prefix. CPU completion means replay
and the ordered executor events above have finished; it does not imply GPU idle.
Vulkan submission tokens and their pooled fences represent queue completion.

`FRHIGPUSyncPoint` is a noncopyable one-shot metadata object; owning
`FRHIGPUSyncPointRef` copies retain the same identity from recording through
completion. It uses RHI intrusive reference counting with immediate metadata
destruction, not GPU-resource deferred deletion. `IsComplete()` is a thread-safe
metadata read and is true only after successful native completion and required
result processing. `GetState()` distinguishes Pending, Submitted, Complete,
Canceled, Failed and DeviceLost; an empty reference reports Invalid. Observers
survive backend teardown without holding a native fence or backend pointer.

Backend replay attaches each logical signal once to its payload's producer.
Multiple signals may share that producer. A producer identifies its device
generation and physical queue immediately. Its value stays zero until ordered
submission, so pending dependencies use producer identity, never coordinate
equality. Queue roles can share one physical queue. Foreign or replacement
devices reject queries even if retained metadata reports completion.

Only the submission owner calls `AssignTimelineValue` in physical queue order.
`FRHIGPUQueueTimeline::CanSubmitBatch` checks the resulting assigned prefix
without mutating it. Unassigned recordings occupy no position in that prefix.
Native acceptance precedes each `MarkSubmitted` call.

`FRHIRetirementPrerequisites` retains exact deduplicated logical uses, including
unassociated recordings. Adding a use may prune already retireable entries.
Cancellation remains distinct from successful content production. An assigned
canceled signal waits for its earlier queue prefix to retire. A recording
canceled before assignment has no earlier physical prefix to wait for.
Failure and device loss never authorize ordinary retirement. Success dependencies
retain every producer and never replace failed/canceled output with a later value.

`RHIGetCompletionStatus` reads published metadata without dispatch or GPU waits.
`RHIWaitForCompletion` waits an exact submitted sync point with a GPU timeout and
returns separate pending, timeout, cancellation, failure and device-loss
outcomes. CPU dispatch latency is outside that GPU timeout. The wait does not
submit pending GPU work or infer completion from another device generation.
`WaitForRHIGPUSyncPoint` first observes terminal metadata and is safe after
backend shutdown. Pending recordings return Pending without dispatching replay
or blocking the backend thread on its own work; submitted signals route through
the active backend. Observer destruction never cancels executable work.

`FRHICommandListImmediate::EndDrawingViewport` records viewport end at the
current position in the immediate stream. A present lets the graphics context seal the native work that produces
the image. The executor submits that batch before the backend presents, so
presentation receipts observe the result in replay order. Closing a viewport
without presenting skips this submission. Multiple windows can present within
one frame.

`SubmitBeginFrame` and `SubmitEndFrame` dispatch ordered CPU work. At frame end
the executor submits the frame’s sealed native batch before invoking the backend
end hook and draining deferred deletion. Vulkan captures the graphics completion
point before sealing and installs it on the current pacing slot after submission.

The executor `FrameNumber` starts at zero and advances only after a successful
replayed `RHIEndFrame`; callers do not supply it. Ordered `BeginFrame` passes the
current number to the backend. Present uses the ordered active-frame state and
has no independent frame-counter argument. Vulkan frame pacing, binding-version
reuse, descriptor-pool reuse, and native retirement use exact GPU
completion tokens rather than deriving safety from that frame number.

## Flush And Synchronous Operations

Immediate flush behavior is explicit:

- `WaitForOutstandingTasksOnly` does not seal or submit RHI work.
- `DispatchToRHIThread` seals and dispatches through the configured executor.
  Inline mode completes before it returns but does not count as a caller wait.
- `FlushRHIThread` dispatches and waits for the resulting executor fence.
- `FlushRHIThreadFlushResources` also performs ordered deferred deletion after
  preceding batch references have been released.

Buffer and texture uploads are recorded and own their source bytes.
`WriteBuffer` leaves the written range in `TransferWrite` for an explicit
caller transition or a graph-managed next barrier. Texture updates follow the
same contract for their affected mip/slice. Neither restores canonical access.
Texture uploads use immutable packed payloads; graph recording retains the same
allocation without another CPU copy. Updates are recorded directly on the
command list, with no DynamicRHI forwarding layer. Write-only buffer locks allocate CPU temporary storage and transfer it
into `WriteBuffer` at unlock without copying the bytes; they do not provide
native mappings. Uniform resources use `UpdateUniformBuffer`; ordinary buffers
use ordered `WriteBuffer` commands. Operations
that must return a completed result—texture readback,
GPU-idle waits, resource creation, viewport resize,
and backend-dependent allocation—use declared synchronous executor operations.
They first complete required earlier recorded work and execute backend mutation
on the RHI thread. The normal `ExecuteSynchronousOperation` surface is terminal:
a threaded caller waits for its operation’s own queue serial, even if later work
has already been admitted. Operations that request a prefix flush dispatch the
pending command lists first. Diagnostics that omit this flush leave recorded
commands pending. Inline operations finish on the caller without adding a queue
entry or a CPU wait. Vulkan viewport creation on the game thread in inline mode
waits for the rendering callback that creates the viewport. Creation leaves the
immediate prefix pending, while resize dispatches it before swapchain mutation.

`FRHIGPUBufferReadback::Wait` uses the executor that recorded the copy. Ready
results return immediately. In threaded mode, publication of the copy result
can wake the waiter while later RHI work is still queued. An ordered fallback
on the executor can resolve a pending copy using its Vulkan queue completion
point or Metal submission callback. A fallback left in the queue after the
wait returns cannot inspect a later copy on the same facade. Inline mode
resolves the copy on the caller. An unavailable or unsuccessful copy returns
false.

Recorded commands retain their bound resources and explicit views until replay.
RDG records graph-boundary attachments in attachment access and inserts the
transitions required by later consumers. See [binding and attachment ownership](RHIResourceViewsAndTransfers.md#binding-and-attachment-ownership).

The Vulkan swapchain selects the acquired image's native view during RHI
replay. Its lifetime and surface-loss behavior are described in
[Viewport Rendering](../Pipeline/ViewportRendering.md).

### Required-Success Resource Creation

Ordinary native buffer, texture, shader, sampler, view and vertex-declaration
factories return complete non-null resources on normal return. Graphics/compute
pipeline factories may return null for a recognized compilation failure. Native
OOM, device loss and unknown driver errors are never compilation failure results.
Validate external asset inputs and select supported capabilities before creation.
Cache misses and pre-admission rejection remain separate from compilation.

Native factories (including cached view creation) and the asynchronous creator
execution boundary are `noexcept`. Unexpected C++ exceptions reach the existing
process terminate policy; they cannot become ordinary task/asset failures.
A known nullable PSO result publishes Failed for accepted optional async work.
Empty precache acquisition has no compilation to poll. Required drawing failure
is fatal at acquisition or when replay reaches the required PSO. Compilation stores one native pipeline alternative and
one authoritative outcome; typed accessors replace the generic result snapshot.
Failed pipeline identities are shared while retained and Renderer resource slots
suppress another attempt until the relevant content/generation changes.

Returned fatal errors use `RHITerminateOnFailure`: bounded diagnostics go directly
to stderr, then `std::terminate` invokes Launch's existing process crash handler.
Returned native OOM codes and explicit host OOM checks use
`RHITerminateOnOutOfMemory`, with the same bounded
diagnostic and Windows `TerminateProcess` or POSIX `std::_Exit(EXIT_FAILURE)`.
This immediate-exit path does not require crash capture or normal teardown.
Allocator exceptions that reach `noexcept` use the process terminate policy,
without requiring a catch at each factory. Neither terminal path permits device
recovery or upper-layer retry.

Synchronous native PSO creation uses the backend native manager directly, without
optional precache admission or worker waits. Equal native keys still share ready
pipelines. Optional async requests retain their count/payload/64 MiB metadata
budgets; actual allocator exhaustion remains terminal. Native cache accounting is
separate from admission budgets. PSO/layout retention caps bound cache entries,
not live resources: eviction drops a cache reference even if external owners
remain. Prefer unused PSOs when selecting a victim. Interned descriptor-set-layout
and render-pass handles remain device-owned and grow with unique descriptions.

This nullable PSO compilation contract follows
[UE's public graphics PSO contract](https://dev.epicgames.com/documentation/en-us/unreal-engine/API/Runtime/RHI/FDynamicRHI/RHICreateGraphicsPipelineState).
Backends may still treat unsupported runtime compilation as fatal; this is not
a promise that every native driver error is recoverable. Vulkan recognizes
`VK_ERROR_INVALID_SHADER_NV`; other unsuccessful native pipeline results remain
fatal. Metal recognizes `CompileFailure` from `MTLLibraryErrorDomain`. Other
native pipeline failures are fatal. Both backends classify errors by native
domain and code where available.

Shader source compilation, asset I/O/decoding, validation, stale candidates,
Pending PSO work, closure and cancellation retain their owning result contracts.
Unsupported optional features are selected before native creation. There is no
general TryCreate family or recoverable-native-result policy. GPU timing query
creation on supported devices grows storage as needed; unsupported timestamps
are handled through capabilities and measurement readiness remains asynchronous.

These readiness postconditions apply to all native buffer factories, including
structured and byte-address buffers. `CreateUniformBuffer` returns a dedicated
layout-defined resource with owned initial contents; its native backing is
resolved during consuming replay. It enforces input preconditions and allocates
pending contents and backend placement on demand. Uniform native allocation
failure during consuming replay follows terminal replay failure rather than a
recoverable native-factory result. See
[resource views](RHIResourceViewsAndTransfers.md#uniform-and-storage-buffers).

Graphics-pipeline initialization owns complete portable rasterizer,
multisample, depth/stencil, per-active-attachment blend/write-mask, structural
vertex-input, topology, shader, reflected-layout, and render-target state.
`BuildGraphicsPipelineStateKey` validates and canonicalizes every field before
required-success backend creation, so normal return yields a compatible complete
PSO. Non-indexed and indexed command records carry exact instance,
first-location, and base-vertex arguments. See
[Graphics State and Bindings](GraphicsStateAndBindings.md).

Single-command indirect operations retain their GPU-authored argument buffer
and copied byte offset through replay. `DrawIndirect`,
`DrawIndexedIndirect`, and `DispatchIndirect` return void and reject invalid
recording through enforced preconditions: a null or Storage buffer,
missing `DrawIndirect` usage, non-four-byte alignment,
an undersized record range, unsupported capability, wrong pipeline/render-pass
domain, missing PSO, or dependency-admission failure before recording. Invalid
usage is an invariant failure; callers select a supported rendering path from
published capabilities before recording. No argument bytes are mapped or copied
and no hidden CPU command loop exists.

Compute pipeline selection, reflected binding, and direct or indirect dispatch use the same
recorded ownership and executor rules without creating another queue. See
[Synchronous Compute Pipelines](SynchronousComputePipelines.md).

Executor admission, serial wait, replay-context, queue, device-loss, and
already-recorded command failures do not become a fallible result. Startup
instance, device, and allocator creation also stays outside this surface: it
aborts `RHIInit()`, rolls back the unpublished backend, and publishes one owned
initialization diagnostic. Frame-critical staging, upload, readback, submission,
presentation, and admitted native-backing allocation remain terminal unless their own
public contract explicitly permits failure.

At `BeginFrame`, Vulkan polls completion, waits the exact prerequisites of its
selected pacing slot, and prepares a completion-eligible descriptor pool batch.
The render thread dispatches this boundary asynchronously through
`DispatchToRHIThread`; it can prepare later frames while the RHI lane waits.
The `RHI.BeginFrame.Dispatch` scope measures dispatch.
Uniform objects own pending initial bytes and a backend allocation; updates
copy payloads into commands and replace the allocation on ordered replay.
Storage retains a mutable CPU copy for partial updates and directly owns its
current backend allocation. Commands own only their patch bytes. Native pages are
materialized on the RHI thread.
There is no render-thread mapped producer, frame-slot reset, or synchronous
upload overflow allocation. The old dynamic allocation APIs and untyped uniform
update overload have been removed.

`CreateUniformBufferRange` is a convenience for recording-only consumers. It
creates a typed uniform resource and returns a logical range with counted
ownership, so preparation state can outlive the creating list. Callers needing
a separately typed resource use `CreateUniformBuffer`. Both require valid
input and allocate contents on demand without caller-managed upload quotas.
Shader recording retains logical resources, and backend bindings retain captured
allocations through GPU completion. Storage ranges must not enter explicit
native-buffer state transitions. See
[resource contracts](RHIResourceViewsAndTransfers.md#uniform-and-storage-buffers).

Ordinary end-of-frame dispatch is not a GPU-idle boundary. `SubmitToGPU`,
`EndFrame`, present-related context work, and `DeleteResources` remain ordered
relative to recorded commands without adding a device-wide wait.

Vulkan assigns a queue token when building the ordered native submit info
and publishes Submitted only after successful submission. CPU replay completion can release command-list storage,
but backend resource leases, submitted payloads, command buffers, fences, native dependencies, transfer
ranges, uniform pages, and descriptor pools remain retained until their exact
token completes. See [Vulkan memory and GPU completion](VulkanMemoryAndGPUCompletion.md).

## Recorded GPU Submissions

`BeginGPUSubmission` copies a physical queue ID and owning dependency sync points
into the recording and returns a pending `FRHIGPUSyncPointRef`.
`EndGPUSubmission` closes the scope; scopes cannot nest or cross a render-pass
boundary. A regular recorder must close the scope before `FinishRecording`.
The immediate recorder may replay or submit a CPU segment inside a scope.
Both recorded boundary commands and the open scope share its cancellation
lease, so retiring an early native payload cannot cancel the later signal.
Discarding all executable owners cancels an unassociated signal.

Backend replay binds each signal once to backend reservation metadata and the
payload retains that same object. Callers never resolve a second handle. The
recording lease's final detach cannot cancel a bound signal; its native owner
now decides completion or failure. Canceling an unassociated recording never
cancels already-submitted native work. Sync points certify covered GPU work,
not the success of a graph callback.

Vulkan accepts provisioned physical queues. Dependencies must identify live or
completed work owned by this device. Same-queue waits lower to FIFO ordering
and resource barriers; consecutive logical batches on a single-queue device can
share one native reservation. Their boundaries do not finalize command buffers or
interrupt surrounding diagnostic and GPU-timing scopes. Existing explicit
submission, frame pacing and upload-pressure boundaries still submit payloads.
Cross-queue dependencies lower to native timeline semaphore waits and preserve
release/acquire ownership barriers; no per-pass CPU wait is introduced.

Explicit `ReleaseQueueOwnership` and `AcquireQueueOwnership` commands retain
shared transfer pairs through replay and route each side by its physical queue
identity. Acquire can record after release without an intermediate native submit;
the coordinator validates and orders their sealed payloads. Their lifetime and placement rules are defined in
[RHI resource transitions](RHIResourceTransitions.md). This explicit protocol
does not change GPU submission scope routing or enable production async compute.

## Runtime Drain And Diagnostics

`EnqueueRenderCommand` runs inline on the rendering thread.
`EnqueueRenderCommandDeferred` preserves FIFO ordering even from that thread.
Producers must finish submitting before the GameThread requests render shutdown.
The rendering thread drains accepted commands and any cleanup they enqueue,
releases command captures, checks the render-resource registry and deferred C++
cleanup, and drains outstanding RHI work and deferred deletes before exiting.
See [runtime shutdown](../../Application/RuntimeLifecycle.md).

`FFrameSync::Sync(EndFrame)` limits GameThread lead over the rendering thread to
one frame and lead over RHI CPU submission to two frames. Each frame inserts
a render fence and an RHI fence. The game thread waits for the render fence
from frame N-1 and the RHI fence from frame N-2. After successful RHI initialization,
the RHI fence covers submission of pending native commands. Before initialization
it fences CPU command replay only. `Threads` and `FlushRenderingCommands()` synchronize accepted work
through the exact RHI serial captured on the rendering thread.
Final render shutdown also drains cleanup queued behind the fence.
`FlushRenderingCommands()` is a GameThread no-op when the rendering thread is
stopped. A queued fence retains its completion state independently of the fence
object and of the task scheduler.

`RHIExit()` broadcasts resource release and flushes recorded commands on the current
executor while PSO compilation remains available. It then closes the cache and joins compilation. In threaded mode, stopping the FIFO
closes admission and joins the consumer after accepted
work releases its captures. The executor then switches to inline mode.
With both rendering threads stopped, the game thread destroys the pipeline cache,
drains deferred RHI resources (including deletes produced by destructors), and
shuts down the backend. Backends drain resources released by their own teardown
before destroying the corresponding native device objects.

`FRHICommandListExecutor::GetStats()` exposes CPU-side queue and replay counters
for diagnosing stalls and backpressure. GPU timing uses separate measurements.

## Related Documentation

- [RHI public API stability](RHIPublicAPIStability.md)
- [Runtime lifecycle](../../Application/RuntimeLifecycle.md)
- [Render resource lifecycle](../Pipeline/RenderResourceLifecycle.md)
- [Viewport rendering](../Pipeline/ViewportRendering.md)
- [RHI capabilities and Vulkan startup](RHICapabilitiesAndVulkanStartup.md)
- [Vulkan memory and GPU completion](VulkanMemoryAndGPUCompletion.md)
- [RHI diagnostics and conformance](RHIDiagnosticsAndConformance.md)
- [Dedicated RHI Thread plan](../../../Plans/Archive/2026-08/DedicatedRHIThread.md)
- [Build and run](../../../Development/Build/BuildAndRun.md)

## Related Code

- `Engine/Source/Runtime/RHI/Public/RHICommandList.h`
- `Engine/Source/Runtime/RHI/Private/RHICommandList.cpp`
- `Engine/Source/Runtime/RHI/Public/RHIContext.h`
- `Engine/Source/Runtime/RenderCore/Private/RenderingThread.cpp`
- `Engine/Source/Runtime/VulkanRHI/Private/VulkanContext.cpp`

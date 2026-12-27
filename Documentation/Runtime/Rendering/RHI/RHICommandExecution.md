# RHI Command Execution

Summary: Define recorded GPU command ownership, submission, synchronization, and RHI-thread execution.

Modules: RHI, RenderCore, MetalRHI

Last reviewed: 2026-12-27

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
Vulkan's [submission thread](VulkanMemoryAndGPUCompletion.md#submission-thread)
plans and submits detached batches for its own device. It cannot replay RHI
commands. The device interrupt thread also has no RHI execution privileges. It may
resolve submitted timestamps and return completed command buffers and
descriptor pools. Native command buffer reset stays with the pool borrower.

`RHIInit`, `RHIInitWithBackendForTests`, and `RHIExit` require the registered game
thread and no live rendering thread. Initialization precedes rendering-thread
launch and shutdown follows rendering-thread stop and join. Threaded RHI
requires a running Core task scheduler. The host starts the scheduler before
`FRHIThread::Start()` and stops it only after `FRHIThread::Stop()` joins the
owner. Without a scheduler, `FRHIThread::Start()` returns false before creating
the thread and threaded RHI initialization terminates the process.
Inline execution does not install a dedicated RHI owner. These entry preconditions
are checked in every build configuration. Actual ordering comes from the managed
thread lifecycle, command queues, fences, and joins. Affinity checks do not acquire
locks or temporary execution permissions; there is no rendering-loop ownership
scope. Thread publication/removal must be synchronized with callers, as with the
rest of the RHI lifecycle. `IsInRHIThread()` retains its thread-role meaning;
`IsExecutingRHICommands()` describes replay scope.

Metal creates uniform allocations on the calling thread. Lifecycle operations,
command-context mutation and uniform updates retain execution-affinity checks.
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
During threaded startup the synchronous initialization command transfers
backend exceptions to the game thread. Both execution modes report startup
failures to standard error, attempt to flush the logger and immediately exit
with a nonzero status. Ordinary native resource factories use the
required-success contract below. Unpublished buffer, image, and view candidates
retain scope ownership. Vulkan startup and swapchain configuration may use local
human-readable reasons; swapchain status handling follows `vk::Result`.

## Command-List Roles

`FRHICommandListBase` owns the common recording surface. All concrete list
types always use the same typed command representation:

- `FRHICommandListImmediate` is the executor-owned primary timeline. It adds
  flush, frame, synchronous-result, and regular-list insertion operations.
- `FRHICommandList` records a finite stream. A finished value can move into
  the queue. For concurrent recording, `CreateRecording()` returns a stable
  list owner and one move-only writer. Move the writer into the producer
  and use `Writer.Get()` to record. Transfer the owner before or after finish.
  A [split transition](RHIResourceTransitions.md#split-transition-contract)
  may span lists and dispatches on the same executor. Queue the producer first.
  A ready producer may replay while its consumer is still recording. Dispatch
  treats both as ordinary lists. Serial replay checks object identity and order.
  The executor counts each open transition once, from its first Begin
  through its last End, and requires zero at frame end and teardown.
- `FRHISubCommandList` records graphics inside one specific parent render-pass
  invocation. It inherits pass placement, but no pipeline/binding state. It
  cannot begin or end a render pass, change pipeline domain, or be submitted as
  an independent list. `FinishRecording()` seals its locally balanced scopes.
  `InsertParallelRenderPass()` transfers ownership of children to their parent in
  array order, including command storage, resource ownership, pipeline creation
  dependencies and draw counts. It preserves the parent's single clear,
  load/store, diagnostic and timing scopes without a flush or GPU submission.
- `FRHIIndependentSubCommandList` exposes draws, vertex/index buffers, dynamic
  raster state, a ready native graphics pipeline and graphics-stage
  `SetShaderParameters`. Recording checks backend support for the canonical bindings before
  appending a binding command. `InsertIndependentRenderPass()` takes ownership
  of these restricted children and can start native translation after the first
  child publishes. A worker may finish its recorder after insertion and must
  make `FinishRecording()` its last access. The parent executes native results
  in insertion order even when later children publish first.

Renderer mesh passes partition work through `FParallelCommandListSet` when eligible. A null set, unavailable scheduler or small
draw range uses `Draw`. GBuffer chooses RDG pass ownership at declaration.
Full-pass dispatch partitions the finalized command list. Pending instance
setup joins during culling resource resolution, before recording starts.
Logical feedback still counts every admitted source. A manual pass that
drops below two tasks records inline, including attachment loads and clears
for zero commands. Each recorder
sets its viewport/scissor and owns a fresh draw-state cache and optional local
statistics. `NewParallelCommandList` prepares the child on the calling thread and
schedules recording through RDG. A child of the executing RDG
command list receives the pass declarations and static uniform-buffer defaults.
RDG installs the declared `View`, `Scene`, `BasePass` and `SingleLayerWater` uniform
buffers on each recording list. Mesh draws preserve the pass's `View` binding.
The mesh shader bindings map these slots to stage-specific descriptors.
Each child starts with zero draw offsets. A child of a native parent records outside
RDG even if created inside a graph callback. The rendering thread can service
render-local tasks while joining recorders. For a complete GBuffer pass,
`Dispatch` inserts pending children in visible-range order. RDG owns the
[recording borrow and observation boundary](../Pipeline/RenderGraph.md#dispatched-raster-recording).
The synchronous `DispatchDraw` path returns merged results to its caller. RHI uses the group recording result to decide
whether the pass can translate in parallel. Actual recorded commands,
including canonical shader bindings and cold pipeline validation, determine whether
the whole pass qualifies. Draw submission requests required pipelines at bind
time without a separate render-thread traversal of the visible list. Serial replay and native child submission both consume
the original child order. Inside an already open pass, the set joins all children
before insertion and discards the group if any child failed to finish.
GBuffer and opaque/masked forward paths use this mechanism;
sorted translucency retains serial ordered submission. Native RHI translation
and submission retain the existing executor policy.
`DURIN_MESH_DRAW_RECORDING=serial|parallel|auto` selects the diagnostic recording
policy before tasks launch. Auto uses up to eight recorders, bounded by the
scheduler's worker count, with UE's 64-command default target grain; parallel
permits smaller ranges, while a singleton remains serial.

For a pending child, call `AcquireWriter()` before launching the producer
and transferring the child to the parent. The writer preserves the child's
static interface. For either role, `FinishRecording()` validates scopes
and publishes once as the producer's final access. Inline continuations
can destroy the list immediately. Dropping an unfinished writer cancels
recording. A required canceled stream fails before replay. Dropping a root
owner before publication abandons that recording. The owner remembers this
decision through deferred release, including children attached after the
owner was dropped. A standalone parent still drains its children.

`QueueCommandList` seals the earlier immediate segment and transfers a
finished value or a stable owner. Each `FBatch` owns its list at registration.
`Submit` dispatches in queue order. Dispatch snapshots whether local counts
are ready. Unpublished local commands and bytes are charged at retirement
along with late child groups. Polling never reads a live writer's storage.
A writer signals `DispatchEvent` as its final list access. A finished root
uses its recorded dispatch prerequisites directly. Only a root still being
recorded at submission needs an inline continuation. After the writer
signals, that continuation reads the final child groups and PSO dependencies.
Its completion gates ordered dispatch. A separate `PendingRecordings` handle
covers the writer and child groups for discard without waiting for PSOs.
Discard before submission rechecks for children once the root writer finishes.

An asynchronous child saves command, byte and draw totals, independent
translation eligibility and a PSO gate in one `FRHIChildPublication`.
Insertion consumes the snapshot if ready. Otherwise the late group keeps
it until all writers publish, even if a ready child has already translated
and retired. The group publishes counts before waiting for PSOs. Restricted
children can translate on their own recording events. The continuation
of their parent waits for final group counts.

Sealing moves the immediate recorder's command list into the batch. The next
recording segment continues the logical state, including open scopes,
bindings and pending draw counts. The execution thread carries only the active
interfaces and submission state across segments. Neither thread accesses
the other thread's mutable recorder.

`FRHICommandListImmediate::DispatchToRHIThread()` explicitly dispatches the
pending ordered prefix and returns the shared CPU completion event. It requests neither a
completion wait nor native GPU submission. This dispatch consumes zero frame slots. Inline executors replay on the caller. `IsRHIThreadEnabled()`
queries the owning executor mode without collecting statistics.
`CanDispatchToRHIThread()` checks for open render passes, GPU timing
queries, buffer locks and GPU submissions before an opportunistic dispatch.
Diagnostic regions can span dispatch. Their nesting survives segmentation
and enclosed ordinary lists stay serial. Queueing a regular list alone does
not dispatch it.

There is no bypass path. Normal rendering, immediate lists, and regular lists
all record before executor replay.

## Ownership Through Replay

Each recorded command owns the data needed after its caller returns. Raw byte
payloads, attachment values, parameter arrays, and upload rows are copied into
command storage. Replay saves the next link before calling `ExecuteAndDestruct`.
Each typed record destroys its payload before the next command executes.
If execution throws, storage still owns the failing record and the unexecuted
suffix. Discard destroys all remaining records without executing them.

Ordered dispatch moves each attached prefix, child and root into its own
entry. Each translation consumes one owner. After saving any continuation
state, it destroys that list and its linear blocks before the next
list or chain close. This includes sealed immediate segments. The reusable
immediate recorder keeps its logical recording state. A detached child with
an outstanding writer defers destruction through its recording event.

On inline failure, unwinding destroys the current list. Unconsumed entries
remain owned through cancellation and outstanding borrowers. A lambda
capture guarantees CPU replay lifetime only. Native work must retain its
own GPU dependencies. Queue byte charges track admission and late publication
through ordered retirement independently of live block capacity.

Before replay, `RHISetReplayResourceView` installs a recording owner and a
borrowed view on each context. The translator appends references before
native use. `FRHIReplayResourceView` exposes only the current command's
shared owners, such as event transitions and timing reservations. A retain
can reallocate the span. Read it synchronously and discard the view at
detach. Command boundaries reset the span. Validation forwards both
arguments. The default implementation delegates to
`RHISetReplayStorageOwner` for contexts that consume an opaque lease.

A shader parameter command holds a shader reference and one reference
per non-null resolved slot, including repeated bindings. Execution moves
the shader and adopts the slot references into `FRHIReplayResources`
before calling the backend. The binding span still describes every slot.
If transfer stops partway, the command destructor releases only the
remaining suffix. A backend exception after transfer leaves the adopted
references with the replay owner. Discard before execution releases the
entire command.

The recording owner keeps buffers, textures, views, shaders, pipeline
wrappers, attachments, transitions, transfers, viewports and timing
reservations alive during translation. Command nodes, parameter arrays,
compile requests, lambdas and recording tasks stay outside this set.
Each parallel translation job has one writer. A complete parallel pass
contributes one begin command and one end command in addition to the child
commands. Inserting children inside an already open pass adds no pass commands.
Each segment contributes its own command count to the chain budget. Submission
statistics include attached segments and count late publications once.

Only the recorder owner reads list counts. `TryGetNumRecordedCommands`
covers the current storage and attached segments. `TryGetNumRecordedDrawCommands`
counts non-empty graphics draws across immediate seals. The storage and
recorder reference the same late groups because sealing resets command
totals but preserves draw totals. Both queries return an empty
optional while a contributing group is unpublished. The last recorder publishes
counts before PSO readiness or replay is required. Exact scope deltas use
`WaitAndGetNumRecordedCommands` or `WaitAndGetNumRecordedDrawCommands` only
where recording can finish independently. Disabled draw counters skip both reads.

Each payload must own the dependencies it needs, including intermediate
uploads, readbacks and pending work without `SubmitToGPU`. Serial segments
share a recording owner. [Vulkan primary payloads](VulkanMemoryAndGPUCompletion.md#payload-resource-ownership)
capture these special owners. Ordinary wrappers can retire after CPU use.
The Vulkan deletion queue protects deferred native handles. Opaque backends
can retain the recording owner through their final use. Backends copy
borrowed spans while encoding and independently own staging allocations,
mapped ranges and readback requests. Detaching the recording view leaves
pending and in-flight references intact.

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
selected context receives the group's replay binding before its first command.
Normal completion and exception unwinding detach active owners from every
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

Regular recorders follow `Recording -> Finished -> Admitted` or
`Recording -> Canceled`. Queue ownership can transfer during recording.
Admission for execution requires successful publication. Only value lists
can move their storage. Published identities stay at a stable address.

Finishing a nonempty ordinary list commits the caller to submit it. Transfer
the finished value or recording owner to the executor and dispatch the queue.
Destroying a finished list without submission is a contract error, including
when a queue still holds it at normal teardown. An empty list has no such
obligation. Abandon a recording before publication if its result is optional.
Render-pass children remain subject to group acceptance. Exception unwinding
and interrupted replay still destroy unplayed commands and release their GPU
reservations without executing them.

## Submission And Completion

A single ordered close joins nested replay tasks, accounts for late
publication, performs requested backend handoffs and releases executor
storage. Its completion event gates both the CPU fence and subsequent
replay. A CPU fence can complete while the driver still has work to
accept. Each platform payload independently retains the objects needed
through submission and GPU execution.

This follows UE 5.8. In RHICommandList.cpp, Submit_SubmitToGPU transfers
platform lists and Submit_Close handles resource deletion and frame
closure. Vulkan's RHISubmitCommandLists enqueues the lists and wakes
the worker. Operations that need accepted submissions synchronize in
the backend. Readback availability and safe native reuse require GPU
completion.

UE 5.8 limits frame lead at `FFrameEndSync::Sync` in
`RenderCore/Private/RenderingThread.cpp`. Durin's `FFrameSync::Sync`
already keeps one Render fence and two RHI fences at normal frame end.
A full thread sync drains both. GPU pacing limits device lead. Vulkan admission
has no fixed request limit. Readback has an allocation budget and upload
pages can grow beyond the cache size during a burst. Recorded bytes include commands already
destroyed during replay. They cannot measure resident memory or justify
a second replay throttle. Producers outside the frame loop and individual
frames with many submissions still have no hard CPU queue bound.

`Submit(None)` seals the immediate segment and publishes ready work immediately.
The executor keeps one `FSubmitState` across dispatches. It owns the dispatch
and translation pipes, mutation dependencies, replay resources and a CPU
completion event. A later compatible primary can reuse the open chain's
context and remaining command budget. A recording prerequisite gates the
ordered suffix while a ready prefix can already translate.

`Submit` returns a `Tasks::FTask` for this event. Repeated dispatches share
its identity. Close the submission before waiting on that event. A GPU submit,
an ordered frame or resource action, and a CPU flush close the current work.
BeginFrame starts a fresh submission. `SubmitFence` dispatches pending work and
closes it. `CreateFence` only closes work already dispatched. An empty dispatch
opens or reuses the event without creating a queue entry.

`FSubmitState::CloseDispatch` finishes the open primary and joins the submit
pipe. The threaded executor queues retirement with that prerequisite.
Only closed submissions receive queue serials. Queue statistics and direct
native work use these serials. Executor fences hold the completion event and
can outlive the executor. Close dispatched work through the executor before
mixing in direct native work or draining the RHI thread. A raw queue flush
covers only work already enqueued.

Each insertion appends the parent prefix and children to the root's flat
`AttachedCmdLists` sequence in recording order. The following segment owns
one `FRHIAttachedPass` through `Resume`. The prefix borrows that record through
`Suspend`. A segment can resume one split and suspend another, even when both
use the same immutable pass description.

The executor and each split use the same `FEncoderState` for serial bindings.
An ordinary finite list inherits the submission and its pipeline constraint
but starts without an active pipeline. Immediate segments and parent
continuations restore the active interface and reattach the replay lease
without selecting a queue again.

A prefix saves its bindings in the split record. Each serial child slice
uses the saved graphics interface as its override and leaves the parent
bindings unchanged. An unsplit immediate segment updates the local copy.
The executor commits that copy only after the serial run succeeds. If an
inline callback throws, synchronous operations still use the last committed
queue. This does not undo commands already executed by the backend.

For a complete pass the prefix ends with begin. The continuation starts
with end and consumes the ordered native results once. Inside an already
open pass the caller retains begin and end. Neither path reads a translated
prefix to resume. The prefix can be destroyed before the first child runs.

Closing a threaded submission reserves its FIFO position alongside native queue work.
Each nonempty dispatch moves its original batch array into one FIFO item on
the submission's `DispatchPipe` outside the admission lock. The item waits
for the first publication, then publishes the contiguous ready prefix.
At the next unfinished recording or pipeline prerequisite, `ExtendTask`
resumes the same item at the first unconsumed batch. Later dispatches keep
their FIFO positions. The final dispatch joins `SubmitPipe.Close()`.

RHI's `FTaskPipe` reserves order at enqueue. A single producer can append
work to a running chain. The consumer executes consecutive ready items in
one Core task. An unfinished prerequisite defers the remaining chain to
another task and extends the original completion through `Tasks::AddNested`.
`Close` seals the chain and returns its completion. Subsequent enqueues
start a new chain ordered after that completion. Inline submission uses the
same pipe with a caller target. The caller drains the ready prefix before
waiting for a later recording. An exception can unwind without waiting for
a recording that depends on the caller returning.

`FTranslationExecutor::Dispatch` places attached lists before their root.
`DispatchChains` groups compatible lists by execution mode and parent/child
type. Publication schedules serial and worker translation, including native close, without
waiting for owner replay. Workers depend on the previous queue entry's close,
frame start when present, and the most recent serial mutation. The owner
reaches each such boundary in FIFO order, so its completion subsumes earlier
dependencies. A serial list always follows earlier jobs. Later independent
translation can overlap serial replay until a resource dependency requires it
to wait.

`RecordMutation` marks commands that change shared state during CPU replay.
These include tracked access and ownership changes, uploads, mapped writes,
readback transitions and presentation. Graph-local barriers and split Begin/End record
without publishing. Manual transitions include an ordered `SetTrackedAccess`.
Manual split callers publish explicitly after End when needed. RDG publishes
the final used ranges together, even without an epilogue barrier. Reusing the
same backing within a graph publishes the previous lifetime before reuse.
Vulkan resolves [discard-capable split batches](RHIResourceTransitions.md#split-transition-contract)
against the backing visible at End, after earlier writes replay.
GPU-only aliasing barriers and split begins remain ordered on the owner
without fencing later translation. Ordinary `EnqueueLambda`
callbacks run on the owner and carry no mutation fence by default. Callers
that change resources visible to workers must use `EThreadFence::Enabled`,
as uniform updates and Vulkan back-buffer acquisition do.

Each new mutation moves the fence to the end of that command. Dispatch only
needs the last mutation across contiguous serial lists. Replay signals it
after the command and its captures are destroyed, before executing the
remaining owner-only commands. This orders worker access independently of
GPU completion and the submission's CPU fence. Parent begin has a separate
dependency scoped to the children of that pass.

Recording retains the first reason a list requires ordered replay.
Immediate segments, split parents, incompatible bindings and commands
that depend on the owning context cannot regain parallel eligibility.
The command list snapshots parameter values and retains the resolved resources.
Independent children reject incompatible bindings during recording.

Ordinary lists track whether they contain a raster pass, buffer copy or
independent barrier. Mixing copies and raster work requires ordered replay.
Barriers can surround copies or separate complete passes. Finishing a list
publishes it without reclassifying its contents. At dispatch,
`AllowParallelTranslate` checks the recorded restriction, executor policy,
presence of work, submission scope and backend support. A pipeline switch
alone supplies no work. Barrier-only lists follow the copy scope rules.
RenderTracing reports the decision and derives the legacy work tag for
diagnostics.

Ordered dispatch resolves parallel translation once per ordinary list or
child group. Both paths require a backend, at least two scheduler workers
and no forced serial override. A complete pass needs at least two eligible
children and `RHISupportsParallelRenderPasses`. Restricted groups guarantee
eligibility during recording. Other groups wait for published results.
Children inserted into an open pass replay serially. The parent's submission
scope restricts ordinary primaries only. Dispatch stores the decision on
the finished root or the attached pass. It groups adjacent lists by child
role and that decision without writing to a live child recorder.

The dispatch pipe appends one stable buffer of list owners per ready prefix
to the submission. Tasks borrow slices of that buffer. Roots have already
published, so only child groups need a second scan for pending writers.
A child slice starts at its own recording gate and includes ready siblings
that follow it. The parent continuation waits for late child totals.

The parent begins the native pass before child translation. The continuation
that ends the pass depends on all child close tasks. A pending child recording
leaves the current chain open and gates translation of its siblings. Both main and local
RHI tasks can run before that recording publishes.
Disabling parallel translation removes
the budget limit. Otherwise the next list starts a new chain if it would
exceed the 256-command budget. An oversized list stays intact. Zero combines
compatible lists and a negative budget splits every list.

`TranslateSlice` consumes each list and retires it before advancing to the
next one. The serial caller selects the `Translate` overload that takes an
`FEncoderState` reference. The parallel caller selects the overload that
imports and exports the chain's pipeline contexts. Both call `Execute` for
child activation, tracing and command replay. The parallel task closes
the chain after the final slice, even when that slice contains no lists.

`FSerialState` retains only the submission resource lease, optional mutation
and parent gates, and a trace ID in non-shipping builds. Serial bindings
stay local to replay. Only `FTranslateState` owns a worker `TranslatePipe`,
translation event, command budget count, native context slots and finalized
results. Only parallel work calls `CloseChain` and uses an `FRun` for
ordered collection.

Serial slices use `SingleTranslatePipe` on the RHI thread when parallel
translation is enabled and `SubmitPipe` otherwise. Closing a serial run preserves nested
dependencies before the next handoff. Serial replay resumes only
after earlier primary handoffs. Serial children borrow the
parent encoder. Independent chains detach their resource lease once at
close, before native finalization.

`SubmitPipe` collects each run in input order. It hands off every ready
primary and extends the current work item at the first incomplete translation
with `ExtendTask`. The cursor resumes at that chain. Child collection waits
for the last child publication and uses the same cursor to collect all
results before the parent continuation. Ordered retirement consumes late
list and child totals once, then releases translation states and owner
buffers. An inline drain defers retirement while a primary is open.
On inline failure the executor closes the open translation pipe, releases
serial gates and joins published work. Pending child tasks retain the
submission and check cancellation when recording completes.
GPU submission remains a separate operation controlled by the submission flags.

A worker translates a contiguous slice of ready lists and closes the chain
when its boundary is known. A late child recording publishes the next slice
after its siblings in recording order. An extension depends on the previous
tail and reuses the context even if another worker executes it. A budget
split can close the preceding chain without replaying another list.
The first translation acquires the context. A render-pass child
calls `RHIGetParallelCommandContext` with the native pass retained by the
parent through the join. Context acquisition, worker translation and
finalization are non-throwing boundaries. An escaping exception
is terminal.

A ready finite list can dispatch on its own when the scheduler has at least
two workers and the backend accepts it. The scheduler can start independent
chains while the owner is busy. Each independent primary job acquires one native context
and finalizes one result after the last list. Retirement still counts every
source list. Serial work and command budgets bound primary jobs. Cached graphics pipeline
bindings retain the compilation request and resolve the native object during
replay. Publication and required validation still precede use.

In threaded mode the RHI thread can service independent named work while the
next chain is pending. A later chain may finish early but cannot overtake it.
The next serial range and final submit wait for the full ordered handoff.
The completion event covers ordered retirement. An open chain can reuse its
context after all lists translated so far have been destroyed.
Inline execution follows the same order and waits
on the calling thread. A worker dispatch alone does not imply overlapping replay.

The immediate recorder captures diagnostic, timing and submission scopes when
queueing a finite list, including asynchronous recordings. Dispatch queries
`FDynamicRHI::RHISupportsParallelTranslate` as a backend capability. The recorder
identifies mutable external targets while retaining the pass resources. Dispatch
does not inspect attachments or the live texture tracker.
Vulkan accepts sequences of complete graphics passes with independently
replayable bindings. Outside an open GPU submission it also accepts buffer
copies and barrier-only lists on the graphics queue. Buffer transitions
require stable backing and preserved contents. Local images may discard
contents using the explicit producer scope or a conservative scope for a
discard source. Tracked, unknown or present access keeps the entire list
ordered. Within an open GPU submission only raster lists on the graphics
queue qualify.
Waits stay on the owner's earlier payload and the signal follows the ordered
primary on that same queue. External attachments, queue operations, manual
transitions, split and alias barriers, diagnostic and timing scopes, readbacks, lambdas and unsupported
bindings stay serial. Serial Graphics lists record directly into the default
context. A finite list has its own active pipeline, while native binding state
belongs to the shared encoder. Each list must establish the bindings it needs.
[RDG](../Pipeline/RenderGraph.md) can queue adjacent owned raster lists
after a common prologue. Barrier placement remains an RDG decision.
Translation joins before the next serial segment. In the
[RenderTracing fixture](../../../Development/Build/Profiling.md#rendertracing),
distinguish the previous replay dependency from a mutation fence. The
barrier list can differ from the prerequisite owner. Compare overlapping
replay intervals and whole-call time separately.

Workers record [resource use checks](RHIResourceTransitions.md#vulkan-state-authority)
without consulting shared access trackers. Finalization seals operations
before releasing the encoder. A validation batch owns those operations
and an optional native batch. The ordered submit task collects a contiguous
ready prefix and submits it once, even when a gap delays the next chain.
Validation replays the prefix before handing native batches to the backend.
Results with checks alone survive finalization without allocating a GPU
signal. Physical ownership checks remain active when RHI validation is
off. The parent preflights all sibling ranges before consuming children
in execution order and executing secondary commands. It drops the CPU
range records while retaining secondary command buffers, resource leases
and descriptor pools until GPU retirement. Cancellation drops unconsumed operations.
GPU leases remain independent of these short-lived CPU references.
Primary and child workers capture
published uniform allocations at binding time without an owner preparation pass.
The worker calls `RHIGetCommandContext(Pipeline)` for independent translation.
Vulkan selects the physical queue without reading or modifying the parent
encoder. The owner seals any open prefix before appending the first translated
batch, even if later workers are still recording.
Each independent primary creates its logical producer on first payload use. At `RHIBeginRenderPass`,
the recording worker records the initial access check and resolves the render pass
and framebuffer through the same caches as serial replay. Stable passes
leave the shared texture tracker unchanged. Secondary jobs inherit the
native pass from the enclosing primary. Queue order follows the order of the recorded lists.

Lists share the primary command buffer, descriptor pools and
resource lease within the job. Typed pools grow from 32 to 64
and then 128 allocations per pool. Successful results retain native descriptor pools
through GPU completion. Enqueuing a completed batch does not advance the
submission fence or trigger an extra GPU submit.
The translation probe can force serial execution or observe entry to each
ordinary list by its index in the wave. Install and clear the probe only with replay drained.

Each command list executes its own nodes through `FRHICommandListBase::Execute`.
Each job releases the list after translating it. Serial and parallel
render-pass children execute on their own lists with inherited pass placement.
Each ordinary finite list starts with no active pipeline. Before parallel
replay the translation chain copies its Graphics and AsyncCompute pointers
into the list's own slots. The list acquires a missing context on first use.
After execution the chain checks that existing pointers stayed unchanged
and adopts only newly populated slots. It owns the contexts until finalization
or cancellation. Render-pass children start with inherited Graphics activation.

One active context supplies the compute interface on either pipeline and
the graphics interface only on Graphics. Selecting `None` clears that binding
and leaves both slots intact. Immediate segments and pass continuations
restore the saved binding without acquiring another context.
An async-only list creates no graphics encoder. CPU callbacks alone neither
acquire nor finalize encoders.

Nonempty buffer and texture copies require Graphics. RDG activates Graphics
for copy passes. Barriers require an active compute interface on either pipeline.
Queue operations, uploads and diagnostics can still request
an encoder directly for their physical queue. Replay routes ownership releases
to the source queue and acquires to the destination.

### Validation and native submission

With validation enabled the device factory installs `FValidationRHI`
before initialization. The native device owns capabilities and the pipeline
cache. Native extensions use `CastDynamicRHI` or `GetDynamicRHI` to access
the platform device. Portable work uses the published device. Disabling
validation returns the original device and native execution contexts.

Each `FValidationContext` borrows one encoder. The device caches a wrapper
per serial encoder on first lookup, including physical queue aliases.
Shutdown removes these links before native teardown. An executor with an
external override reuses an existing wrapper or scopes one to that executor.
The external owner must outlive the executor. Both layers follow the
executing pipeline. Native helpers use `GetHighestLevelContext` for public
commands such as staging copies. That lookup never allocates.

For independent primaries and pass children the translation chain owns an
`FRecordingContext` per active pipeline from first use. Its `Get()` selects
the execution interface. Serial contexts share a recorder in execution
order. Independent contexts record privately. A parent appends child
operations in execution order after the backend accepts the children.
Finalization seals the list and unlinks
the decorator before native context consumption. A nonempty validation
list requires a result even without native commands. Cancellation destroys
the decorator before the encoder and drops unpublished operations.

The decorator retains the bound RHI pipelines, streams and descriptor
resources in its own [binding state](GraphicsStateAndBindings.md#validation-at-draw-and-dispatch).
It checks completeness at execution and records resource uses for ordered
replay. Replacing a binding can release its slot reference while a recorded
operation still owns the captured generation. The backend independently
retains native objects through GPU retirement.

Vulkan's default context targets the device immediate encoder.
Serial AsyncCompute uses the device's separate compute queue context.
Outside an explicit GPU submission, leaving AsyncCompute hands pending work
back to Graphics even when the next pipeline is `None`. Both
device contexts keep their descriptor caches and pending readbacks across
list boundaries. Serial list completion does not finalize either context.
A chain with acquired contexts calls `RHIFinalizeContexts` once. It returns
one batch per nonempty pipeline, or a render-pass child for a parallel pass.
The replay owner resolves `IRHICommandSubmission` from the bound submission
context once at the first nonempty primary result of a run. The owner
seals preceding serial work once with `RHIFinalizeLocalCommands`. Vulkan
includes earlier pending queue work so waits keep their producers.
The logical GPU submission can remain open. Each ready prefix starts
with any sealed serial work, then Graphics and AsyncCompute results in
chain order. Children join the parent pass separately. Empty runs leave
the encoder untouched.

`IRHICommandSubmission::Submit` consumes a span of complete batches.
`FValidationSubmission` submits each list to [queue replay](#queue-dependency-validation)
and removes validation-only entries. A validation-only prefix can leave a
queue blocked at a wait. If any native batches remain, replay checks for
missing producers and cycles before forwarding those batches in order.
A gap suspends
collection after submitting the ready prefix. Resumption starts at the
first missing chain. As in UE's eager parallel translation path, closed
chains can reach the GPU before an explicit `SubmitToGPU`. This flag
closes the submission and drains the tail. It does not wait for GPU completion.

The executor owns independent context acquisition, finalization and
submission. Only the translation jobs and their validation decorators
can produce independent platform batches. The ordered collector consumes
each ready prefix before the deletion close. Serial replay can call
`RHISubmitCommands()` to hand off the complete pending prefix in one
operation. Viewport and frame commands seal and hand off their specialized
prefixes at the same replay boundary. Context overrides provide their own
backend owner.
The immediate stream retains its pipeline selection. The executor schedules
ordinary lists and handles explicit submits. During replay Vulkan may also
submit pending native work to make a readback available. Asynchronous readback copies seal their commands at the copy site.
The CPU fence covers handoff, allowing [later replay to overlap submission](../../../Development/Build/RenderingPerformanceBaseline.md#readback-acceptance-and-replay).
Synchronous reads join before returning. Upload allocation never triggers submission.
All paths use the Vulkan submission coordinator.

Ready normal-priority RHI tasks and native queue commands share the main
FIFO. Native work follows prior queue publication. It can take its FIFO
position while the preceding native command executes. Translation follows
the preceding ordered close. High-priority tasks may run ahead of queued submissions.
Independent named tasks waiting on external prerequisites can become ready
after a later submission completes. Only the outer consumer loop executes
the final retirement command. A serial covers accepted submissions through that
serial, including nested dependencies of their translation tasks.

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
wait for pending dispatch work. All segments share one submission completion event. Replay order and retirement order are each FIFO.

Each submission follows this order.

1. Replay each batch, destroying each CPU command as it completes.
2. Optionally submit backend commands.
3. Optionally end the frame and advance the executor-owned `FrameNumber`
   once after successful backend `RHIEndFrame`.
4. Release encoder bindings and executor leases. Backend leases follow
   the work through native submission and completion.
5. A `DeleteResources` close requires `SubmitToGPU`. CPU-only fences do
   not authorize destruction. Drain the intrusive RHI delete queue, including
   references released by destructors. Invoke `RHIProcessDeleteQueue` on
   the backend after that drain or at frame end. This hook runs on the RHI
   owner and may seal native work for later deletion without a GPU wait.
6. Update queue statistics and signal the CPU completion event.

At the render-thread fence command, the immediate list’s owning executor seals the current prefix with `SubmitFence`. The returned CPU fence covers that submission and its ordered trailing actions.
A fence created with no open work captures the last submission event. GPU work may still be in flight.
Vulkan observes queue completion through timeline semaphore values shared
by compatible payloads or individual fallback fences. A shared value retires
only after every payload in that native submit info has released its owners.

`FRHIGPUSyncPoint` is a noncopyable one-shot metadata object; owning
`FRHIGPUSyncPointRef` copies retain the same identity from recording through
completion. It uses RHI intrusive reference counting with immediate metadata
destruction, not GPU-resource deferred deletion. `IsComplete()` is a thread-safe
metadata read and is true only after successful native completion and required
result processing. `GetState()` distinguishes Pending, Submitted, Complete,
Canceled, Failed and DeviceLost; an empty reference reports Invalid. Observers
survive backend teardown without holding a native fence or backend pointer.

The recording lease has one writer. Replay registers the original signal
once with its physical queue. Final discard can cancel an unregistered
signal only after replay is no longer possible. Registration publishes
the immutable queue timeline before readers can observe the binding.
Every signal holds its own value. A single queue watermark and failure
state determine the outcome of submitted signals, including after device
shutdown. An already completed prefix remains successful on later failure.
The payload can own many distinct signals. Pending dependencies use signal
identity because their values are still zero. Queue roles can share one
physical queue. Foreign or replacement devices reject queries even if
retained metadata reports completion.

The general timeline supports assigned reservations and out-of-order
observations. Only the submission owner calls `AssignTimelineValue` in
physical queue order. `FRHIGPUQueueTimeline::CanSubmitBatch` checks the
assigned prefix without mutating it. Native acceptance precedes
`MarkSubmitted`.

Vulkan uses the FIFO pair exclusively. Native submission uses private
consecutive values. On success `MarkSubmittedInOrder` binds each value
to every sync point on that payload. No assigned reservation deque is
needed. One consumer calls `ObserveCompletedInOrder` in accepted order.
Failure excludes both writers. Retained submitted signals observe
failure through the shared timeline even after leaving the recording map.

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
submit pending GPU work or infer completion from another queue timeline.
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

The render thread calls `QueueViewportRelease` after recording the last draw.
The next `DeleteResources` submission takes those references when it closes.
An older in-flight submission cannot take them. After GPU submission the
execution thread calls `ReleasePresentationTarget`, drops the batch references
and drains deferred deletion. The native host waits for that submission before
destroying or reusing its handle. Other references can postpone object deletion
without keeping a presentation target alive.

[Vulkan](VulkanMemoryAndGPUCompletion.md#submission-thread) detaches retained
back buffers to their generation's fallback texture before swapchain
destruction. Metal waits for the last presentation
command buffer on its serial queue before dropping the layer. Neither boundary
measures display scanout.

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

- `WaitForOutstandingTasksOnly` waits for dispatched recorders, including
  attached children of late lists, and their dispatch prerequisites such as
  required PSOs. Restricted siblings can still translate individually.
  The wait excludes queued but undispatched lists, leaves the current
  recorder and submission open, and does not require replay or GPU completion.
- `ImmediateFlush(DispatchToRHIThread)` includes `SubmitToGPU` and closes
  the submission without a caller wait. Direct `DispatchToRHIThread()` keeps
  it open.
- `FlushRHIThread` also waits for CPU completion.
- `FlushRHIThreadFlushResources` also performs ordered deferred deletion after
  preceding batch references have been released.

EndFrame uses a single `RHIFinalizeForEndFrame` call for the submission.
The default finalizes pending commands. Empty batches skip backend submission. Vulkan attaches the frame retirement
signal before finalizing the same prefix.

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
a threaded caller waits for its operation’s own completion event, even if later work
has already been admitted. Operations that request a prefix flush dispatch the
pending command lists first. Diagnostics that omit this flush leave recorded
commands pending. Inline operations finish on the caller without adding a queue
entry or a CPU wait. Vulkan viewport creation on the game thread in inline mode
waits for the rendering callback that creates the viewport. Creation leaves the
immediate prefix pending, while resize dispatches it before swapchain mutation.
For a Vulkan resize dispatched from the game thread, the caller waits for
the render command to finish in both execution modes. This covers the RHI
resize attempt and propagates exceptions. An unavailable surface may still
require a later retry.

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
Failed pipeline identities are shared while retained. Each consumer owns
the retry policy for its preparation requests.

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
optional precache admission or worker waits. Vulkan graphics objects remain
discoverable across native eviction. Only graphics uses a residency LRU.
The compute index reuses live objects without retaining them. Both bind
paths protect the recorded handle until discard, GPU completion or device
stop after failure. The manager keeps pipeline layouts alive across recordings.
See [Vulkan pipeline ownership](../Pipeline/RendererResourceRecovery.md)
for admission, accounting and reconstruction. Interned descriptor-set-layout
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
layout-defined resource. Vulkan and Metal allocate and populate constant data
before creation returns. Resource-only tables need no native constant range.
Invalid inputs and native uniform allocation failures are terminal. See
[resource views](RHIResourceViewsAndTransfers.md#uniform-and-storage-buffers).

Graphics-pipeline initialization owns complete portable rasterizer,
multisample, depth/stencil, per-active-attachment blend/write-mask, structural
vertex-input, topology, shader, and render-target state.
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
already-recorded command failures do not become a fallible result. Instance,
device and allocator creation failures during startup terminate the process
through the [RHI initialization path](RHICapabilitiesAndVulkanStartup.md#startup-presentation-ownership).
Frame-critical staging, upload, readback, submission,
presentation, and admitted native-backing allocation remain terminal unless their own
public contract explicitly permits failure.

At `BeginFrame`, Vulkan polls completion and waits the exact prerequisites of
its selected pacing slot. Descriptor pools follow recording and submission
lifetimes independently of frame pacing.
The render thread dispatches this boundary asynchronously through
`DispatchToRHIThread`; it can prepare later frames while the RHI lane waits.
The `RHI.BeginFrame.Dispatch` scope measures dispatch.

Uniform updates copy their payloads into commands. Serial replay replaces the
allocation after prior translation chains finish. Earlier bindings retain their
captured allocation. Later bindings see the replacement. Storage upload commands
own their patch bytes. Uniform pool growth requires no synchronous RHI dispatch.

`CreateUniformBufferRange` is a convenience for recording-only consumers. It
creates a typed uniform resource and returns a logical range with counted
ownership, so preparation state can outlive the creating list. Callers needing
a separately typed resource use `CreateUniformBuffer`. Both require valid
input and manage backing storage without caller-provided upload quotas.
Shader recording retains logical resources, and backend bindings retain captured
allocations through GPU completion. Storage ranges must not enter explicit
native-buffer state transitions. See
[resource contracts](RHIResourceViewsAndTransfers.md#uniform-and-storage-buffers).

Ordinary end-of-frame dispatch is not a GPU-idle boundary. `SubmitToGPU`,
`EndFrame`, present-related context work, and `DeleteResources` remain ordered
relative to recorded commands without adding a device-wide wait.

Vulkan assigns a queue token when building the ordered native submit info
and publishes Submitted only after successful submission. Backend resource
leases, submitted payloads, command buffers, fences, native dependencies, transfer
ranges, uniform pages, and descriptor pools remain retained until their exact
token completes. See [Vulkan memory and GPU completion](VulkanMemoryAndGPUCompletion.md).

## Recorded GPU Submissions

`BeginGPUSubmission` records the physical queue ID from `FRHIGPUSubmissionDesc`
and returns a pending `FRHIGPUSyncPointRef`. Callers may observe that point
repeatedly for completion or retirement.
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

Both direct callers and [RDG](../Pipeline/RenderGraphExecution.md#execution-plan-and-queue-policy)
use [transitions](RHIResourceTransitions.md#split-transition-contract) to
declare dependencies. Record Begin before closing the producer scope and
End before dependent work. Include resource ranges for an ownership
handoff. An empty edge orders execution alone. A completion point cannot
retroactively add a dependency to a closed producer.

Metal creates its default context with the device submission state. That
state owns the native queue and both staging pools. The context keeps
the same state and diagnostic configuration throughout its lifetime.
Metal uses one recording path for explicit scopes and implicit render passes.
The context selects the encoder when a command needs it. Within a command
buffer, consecutive dispatches reuse the compute encoder and consecutive
transfers reuse the blit encoder. Switching kinds closes the previous
encoder. Selecting a compute PSO or changing parameters emits no commands
until dispatch. A render encoder spans exactly one render pass.

Transitions (including same-access UAV barriers), alias handoffs, render
pass entry, timing samples and submission sealing end any open compute or
blit encoder. A timing sample uses a dedicated blit encoder. Presentation
ends its own copy before scheduling the drawable. Diagnostic groups follow
encoder changes without forcing a split.

A recording backed by a replay resource owner uses a Metal command
buffer with unretained references. The payload keeps one strong reference
per distinct replay owner, even when translation reattaches that owner
across slices. Each in-flight command buffer keeps its own references.
The replay owners preserve attachments, pipelines, views, samplers and
buffers after CPU command blocks retire. The submission owns upload staging,
uniform allocation versions, readback leases and timing samples. Standalone
commands and direct contexts without a replay owner use Metal's retained
references, including the presentation copy across a viewport resize.

Sealing moves the command buffer and its dependencies into the pending
batch. Standalone copies and presentation use the same pending submission
type without reserving a timeline signal. The context ends encoding and
flushes validation. The submission moves its dependencies into the Metal
handler, which also holds the queue state. No command buffer belongs to
the handler payload. Blocking reads keep the lease on the calling stack
and skip callback registration when diagnostics are disabled.

Before taking the timeline lock, the handler resolves readbacks and timing,
returns successful uploads in one batch and clears the payload, including
replay references. Metal may still hold the handler after this point.
Only then can the queue publish completion and notify waiters.

Normal RHI exit flushes replay to the GPU. Metal drains submitted work
before destroying its context. If a context still owns unsubmitted work,
its destruction closes the encoder and releases active bindings and replay
pins before the sealed batch is destroyed. A discarded batch abandons
requests and releases its commands and dependencies before changing its
pending signals to `Canceled`. This applies only to unsubmitted work.
Neither path holds the timeline lock while returning staging. Failed and abandoned uploads bypass reuse.
Deferred RHI deletion can release the wrappers. See [binding lifetime](GraphicsStateAndBindings.md)
and [readback limits](RHIResourceViewsAndTransfers.md).

Vulkan can coalesce consecutive scopes on one queue without interrupting
diagnostic or GPU-timing scopes. Transition participants order cross-queue
payloads through private timeline waits and release/acquire barriers.
The coordinator can order sealed payloads without an intervening CPU wait.

### Queue dependency validation

The recorder seals consecutive operations for the same physical queue
together. Each device or executor keeps one FIFO and replay cursor per
physical queue in use. Logical roles sharing a queue share its cursor.
Distinct queues retain waits even in the same ownership domain.

The [transition participant model](RHIResourceTransitions.md#split-transition-contract)
uses a one-shot validation fence for each distinct source and destination
queue pair in unequal effective masks. With graphics and async compute
there is at most one such pair. Local participants need no fence. Begin
records the resource operation before the signal. End records the wait
before the resource operation. An empty resource list retains both fence
operations. Detached streams hold the fence independently of the transition.

Signal replay assigns the next sequence on the source queue. Only the
matching wait on the destination queue can consume that fence, once, in
the same replay domain. Each destination retains its maximum awaited
sequence per source across segments. A higher maximum cannot discharge
another wait. Native submission, completion and shared timeline values
cannot satisfy a transition fence. An explicit empty cross-pipeline edge
uses these operations even when neither side records a resource barrier.

The first default context request after native initialization binds
graphics and compute to fixed physical queues for the device lifetime.
Collapsed roles share one FIFO. Signal counters and maximum
awaited values survive submission, frame boundaries and idle drains.
Abandonment releases blocked operations and fences, then permanently
closes that device's replay. Recreating a device requires fresh resources.
A detached list always replays through its owning device or test executor.

Each [backing generation](RHIResourceTransitions.md#validation-identity-and-subresources)
tracks the last completed transition per pipeline and subresource.
An End or complete local transition records the executing queue's current
signal sequence. Begin, ordinary assertions, rename checks and tracked
access publication do not stamp fences. When a handoff or join drops a
remote pipeline, its matching wait must have advanced the destination's
maximum awaited value strictly beyond that pipeline's last transition.
Check every entry before committing the acquire.

A signal later than the last transition need not cover every read.
Consequently a previous wait never grants permission to omit a resource
participant. A shared reader must begin its join after its final read.
Only [RDG coverage](../Pipeline/RenderGraphExecution.md#transition-and-execution-contract)
can omit an empty edge, using both ordered streams before recording.
The proof also applies with validation disabled.

Submission End records a status reference before the backend can detach
the payload. If replay stalls, a drain checks the blocked suffix for
failure or device loss and abandons invalid work. Cancellation leaves
missing producers diagnosable. No submission status advances a fence.

A partial flush accepts the recorded prefix. An unresolved wait holds
its queue at the first unconsumed operation while other queues advance.
A transition signal resumes the matching consumer. Resource edges use
the same logical fence as pure execution edges. Its first Begin captures
the backing and exact ranges for every participant. Each acquire checks
the corresponding pipeline states after the wait. A native completion observation
cannot satisfy that wait. See [Vulkan handoffs](RHIResourceTransitions.md#boundary-and-follow-ups).

A sealed native submission checks for missing producers and cycles.
An idle or shutdown drain also checks for unconsumed transition signals
and missing acquires. Polls and
targeted allocation waits do not drain unrelated queues. Device failure
releases blocked validation references without publishing completion.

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
through the exact RHI completion event captured on the rendering thread.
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

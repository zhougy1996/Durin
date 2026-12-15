# CPU Task System

Summary: Define accepted CPU work, typed ownership, dependencies, cancellation, waiting, and scheduler lifetime.

Modules: Core

Last reviewed: 2026-12-13

## Construction And Acceptance

`Tasks/Task.h` defines the ordinary API in `Durin::Tasks`.
`Tasks::Launch(Name, Callable)` returns `TTask<T>` directly,
including `TTask<void>` for a void callable. `Tasks::FTask` is the public generic
completion handle, an alias of `Tasks::Private::FTaskHandle`, and can observe any
task or event without a typed result accessor. An empty `FTask` also supports
`Handle.Launch(Name, Callable[, Prerequisites])`. It registers prerequisites and
sets the handle before enabling execution, so even an inline body can observe its own handle.
Callables accept no arguments.
Cancellation tokens and input handles are captured explicitly. Dependent bodies capture the input handles
they need and inspect their states before accessing results.
Use a descriptive name or `DURIN_SOURCE_LOCATION` (the call site's file and line).
`Tasks::Launch` defaults to a Worker task. Tasks participate in the process scheduler
lifetime. Ordinary resource owners keep
their task handles and completion events, stop their own producer admission,
then cancel/wait the accepted work before releasing captures or resource state.
There is no general task-group or group-join facade.
Ordinary, member and pipe launches take `ETaskPriority` followed by `EExtendedTaskPriority` after the callable or prerequisites. The extended priority defaults to `None`. Worker lanes in priority order are `High`, `Normal` (the default),
`BackgroundHigh`, `BackgroundNormal` and `BackgroundLow`. `Inherit` resolves at
construction from the active low-level task, falling back to `Normal` outside one.

Game, Render and RHI tasks require the specified owner for both main and local
queues. A missing owner fails the task construction check even when prerequisites
are pending. Callers supporting several execution modes must select the target
explicitly before launch. Admission rechecks that the same owner is installed
and accepting tasks. A draining owner rejects new tasks. CPU tasks share the physical
owner with ordered commands. Only RHI submissions advance the submission serial.
`Inline` executes on the thread releasing the
final prerequisite, or during launch when already ready. All schedules preserve
typed results and nested completion. Core resolves the schedule once at launch.
Concurrency limiters use the Worker task priorities. The file I/O pool and generic thread pool
use `EQueuedWorkPriority` from `Threading/QueuedWorkPriority.h`.

`ETaskThread` identifies an execution target. Its low two bits identify Worker,
Game, Render or RHI. Bit `0x04` selects a named thread's local queue. Worker
has no local queue. Named `EExtendedTaskPriority` values use the same target
bits and add `0x08` for high priority. Use the named enumerators in launch
calls. `None` and `Inline` are separate modes. `TaskEvent` and `Count` are
invalid launch arguments. The encoding has gaps, so iterating up to `Count`
does not enumerate valid schedules.

Use the [asynchronous file interface](FileIO.md#async-file-reads) for file range reads. File I/O callers can trigger a task event on completion to release dependent tasks. Use `GameThreadNormalPri`
for main-thread publication, including AssetRegistry query events and the
MainFrame audit's worker-dependent terminal update. These callbacks may run
during a Game main wait or a frame pump. Game, Render and RHI each attach one
Core `FNamedTaskThread` with independent main/local queues and wait subscriptions.
Each main and local queue supports High and Normal. On Game, Render and RHI, `ProcessThreadUntilIdle` services the selected attached owner's main or local task queue, taking High before Normal and preserving FIFO order within a lane. The returned `uint64` counts entries removed from the selected queue, including tasks previously claimed by a waiter. Ordered Render and RHI commands remain under host-loop control. Main and local have independent processing guards. Explicitly pumping a queue already on the current processing stack is a contract violation. The host installs the Game owner with `InitializeGameThreadTaskExecutor`. Each frame calls `ProcessThreadUntilIdle(GameThread)` (the default queue). It processes ready entries, including work enqueued during callbacks, until a dequeue finds the queue empty. Work that becomes ready later waits for another pump. Select `GameThread_Local` explicitly to service local work. Producers can sample admission with `IsGameThreadAcceptingTasks`. The scheduler rechecks admission when accepting the task.
Ordinary and pipe launches select local queues with `GameThreadNormalPriLocalQueue`,
`GameThreadHiPriLocalQueue`, `RenderThreadNormalPriLocalQueue`, `RenderThreadHiPriLocalQueue`,
`RHIThreadNormalPriLocalQueue` or `RHIThreadHiPriLocalQueue`. Each requires its
corresponding owner at construction. A normal frame's Game main pump leaves Game local work pending.
Domain queues own their admission policy. Accepted producer and publication tasks
retain their scheduler participation through ordinary terminal publication.
Asset compilation uses explicit operation completion dependencies as
defined in [Derived Data Build](../Assets/Build/DerivedDataBuild.md).
Launching a child with `Tasks::Launch` does not add a
parent completion dependency. Use `AddNested` when parent completion must include
that child.
Children use the same `Tasks::Launch` API as roots. Capture the same cancellation token by reference
when cancellation should be shared; the caller must keep it alive until all captures retire. `AddNested` affects
completion only and does not forward cancellation. There is no context or
child-launch facade.

A valid submission while its scheduler admission is open is accepted.
Busy executors queue work. The number of tracked nodes does not limit admission
of ordinary roots, dependent tasks or children. Callers do not need to retry or
wait for capacity. Queue pressure never forces inline execution. Acceptance does
not promise execution success.

Ordinary callers do not declare scheduler capture/result byte budgets. Actual domain payload limits
and producer throttling belong to resource owners; see
[Asset Compilation](../Assets/Build/AssetCompilation.md).

Invalid dependencies, unsupported executors and submission after closure trigger
an always-enabled Core contract diagnostic at the point of detection. Dependency
diagnostics identify the affected task when available. Internal pipe launch
options, activation and dependency bookkeeping use development checks. Shipping
retains the admission and direct self-dependency guards. Allocation failure and an
exception escaping a task body are fatal. The executor logs the task name and the
exception message when available. Operations return recoverable errors in their results.

`Tasks/Task.h` exposes the common task handle and wait operations.
`Tasks/TaskScheduler.h` owns scheduler lifecycle, queue pumping and diagnostics.
Cancellation-only users can include `Tasks/CancellationToken.h`.

A node completes when its close phase reaches Closed.

## Storage And Execution Limits

Accepted waiting/ready nodes remain in scheduler lifetime tracking.
Worker ready queues and named queues own their callable storage until
execution. Cancellation requests do not release
waiting or ready nodes. There is no untracked overflow queue.
Pending storage can grow with accepted work; this is not an unlimited-memory
guarantee. The scheduler does not inspect allocations behind containers or
pointers captured by a callable.

CPU tasks use the low-level Worker scheduler. Explicit limits on a
selected set of Worker tasks belong to `FTaskConcurrencyLimiter` below.

Core does not merge or replace queued tasks by key. Request freshness and request
coalescing belong to the domain owner: use serial checks in publication bodies,
or retain the latest payload behind one owner-managed publication task when
queue reduction is needed. Domains may skip obsolete work or report business
cancellation; Core has no supersession terminal reason. Core provides no task generation source/token or
automatic generation-expiry outcome. Game queue depth does not limit admission.
Domain payload budgets remain with their resource owners. Game shutdown and
selected module drain see the entire accepted queue.

`GetTrackedTaskCount(Target)` samples the current node count for one executor.
`GetWorkerQueueDepth()` counts
physical worker deliveries, including entries already claimed by waiters.
The counters are sampled independently. Nodes count from admission through terminal
accounting, including time spent waiting for prerequisites or dispatch. Events alone
do not register scheduler work.

Game queue diagnostics report installation and admission state and the combined
number of physical task entries in the main and local queues. Tasks waiting for
prerequisites and internal return requests do not contribute to depth. A task
claimed by a waiter still contributes until the pump removes its entry. In that case,
the pump counts its skipped entry even when nested completion is pending.
Requesting cancellation keeps a pending callback in its original position so
it can observe the request. Use the Tracy zone `Task.ProcessThreadUntilIdle`
to measure a pump and nested `Task.Execute` zones to inspect individual callbacks.
Terminal publication removes scheduler tracking exactly once; retained
terminal handles/results have separate lifetimes.

External integration uses Core-private registered result nodes for composition
and audited typed save adapters. Data-only delivery uses standalone futures;
result-free ordering uses events. Register accepted consumers and producer
retirement obligations before external work starts so shutdown requires no new
submission. Event/future creation alone does not register work for drain.

## Concurrency Limiter

`Tasks/TaskConcurrencyLimiter.h` provides `Tasks::FTaskConcurrencyLimiter`.
Construct it with `MaxConcurrency` and an optional priority, then call
`Push(Name, Callable)` and `Wait(TimeoutSeconds)`. The callable receives a slot
index in `[0, MaxConcurrency)`, unique among active tasks. Capture cancellation
tokens explicitly, as for ordinary tasks. Cancellation remains cooperative and
an exception escaping a body terminates the process.

Each push creates a low-level work item. The limiter owns pending items in FIFO
order. Once a slot is available it publishes a reference for waiters, releases
the limiter lock and submits the delivery. A waiter can execute the published
item before submission or compete with a worker for its single execution claim.
Returning from the callable releases the slot before capture retirement.
Limited callbacks have no graph-task identity or parent for `AddNested`.
Launch an ordinary task when the work needs graph dependencies. Graph-task
diagnostics count ordinary tasks. Scheduler shutdown also drains limiter
callbacks and their captures.
A callable must stop using its slot's scratch storage before returning and
must not wait for work queued behind its own slot.

Stop producers before calling `Wait`. Any waiting thread scans the scheduled slots
and helps execute bodies until the outstanding count reaches zero. This includes
`Wait(0)`. The timeout applies only to the final wait on the completion event,
so a running body can hold up even a zero-timeout wait. An empty limiter returns
immediately. The first wait with outstanding work installs a shared manual-reset
event. Completion signals it and it stays signaled for the limiter's lifetime.
Use a fresh limiter for each independently waited batch.

Waiting while the current stack holds a slot in the same limiter deadlocks.
After a callable returns and releases its slot, its capture destructor may drain
remaining bodies. On RenderThread the wait leaves
the render-local queue to its owner loop. Arrange independent progress for any
render work that a running body synchronously requires.
Timeouts do not interrupt an executing callable. Destroying the
limiter does not cancel accepted work: bodies retain its state through capture
retirement, and
scheduler shutdown still drains all pending tasks. Completed tasks are not
retained by the limiter.

## Shared Task Results

`Tasks::MakeCompletedTask(Value)` creates a valid completed typed task from an
already available value without submitting work or requiring a running scheduler.
It uses the same node-owned result lifetime as an executed task; domain failures
may therefore use the ordinary typed result channel even during shutdown.

`TTask<T>` owns a `Tasks::FTask` handle and converts to it by value;
`FTaskEvent` derives from `Tasks::Private::FTaskHandle`, exposed publicly as
`Tasks::FTask`. Typed tasks expose no writable generic base subobject, so generic
handle assignment cannot replace their execution node independently of result storage.
All task handles are copyable and movable. Copies
share one execution node and result; the result type itself may be move-only.
The node retains successful result storage until its final reference is released,
including generic `FTask` references. Releasing a
typed handle does not discard a result still retained by another handle.
Each non-void task uses a concrete `TTaskWithResult<T>` node. Its result member
has the alignment of `T` and is constructed directly from the callable. Handles, execution queues and scheduler tracking share the node's
atomic intrusive reference count. A blocking wait pins its original node while
helping can execute user callbacks. The final strong reference destroys the typed node and its constructed result.
Ordinary launches store the concrete callable in a `TExecutableTaskBase` node.
The node destroys the callable after invocation and result construction, before
waiting for nested work. Limiter slots pass to the next task before capture
destruction. The module defining the concrete node must remain loaded through
its final release, including for void tasks.
Result storage, the task body and the node kind are
bound during construction for executable tasks and events. The node's result-storage binding and kind cannot change afterward.
Ordinary dependencies accept task/event objects directly. Constructing or assigning
a generic `FTask` from an lvalue task/event copies observation; an rvalue transfers
the execution handle and leaves the source invalid. Moving a complete typed task
transfers its single node reference.
Empty handles report `IsCompleted() == true` and wait successfully. Use `IsValid()`
to distinguish an empty handle. Typed result access requires a valid handle.

A valid task enters its only terminal state, `Completed`, after its body and nested work retire.
`GetResult()` waits for completion and returns a mutable reference to the published value.
Both explicit retraction and result access observe the task held on entry, even
if a callback reassigns the calling handle. To use the returned reference after
such a reassignment, retain another handle to the original task for the duration
of the borrow.
Callers synchronize mutation. Explicit `std::move(Task.GetResult())` moves the
stored value and leaves a moved-from value visible to every alias. There is no
separate shared task type, sharing conversion, or framework consuming accessor.
Handle a rejected wait before accessing the result. The value carries recoverable errors and cancellation.
Callers that share a value beyond the task lifetime return an owning value such as
`std::shared_ptr<const T>` and copy it from `GetResult()` after success.
Void tasks compose without a value argument and allocate no result state. They expose no `GetResult()`; use
`Wait()` and inspect its outcome. Nested completion does not alias child
result storage; retain a child handle or copy an owning value when the value
must outlive its producer.

The producer constructs its result before recording BodyFinished under the node mutex.
A successful wait observes Closed under that same mutex, including when a nested
child closes the parent on another thread. The result remains until the node is released. Captures and results are destroyed outside task, scheduler and
executor queue locks. Before a task exposes terminal state or completes a wait,
its callable has been released. This
does not release results or shared captures still owned by callers.
Executor entries retain task state rather than user callables. `Tasks::FCancellationToken`
matches UE's lightweight cooperative interface: one atomic flag, `Cancel()` and
`IsCanceled()`. It is neither copyable nor movable and has no reset, registration,
callback, allocation or waiting mechanism. The caller owns its lifetime and
captures it explicitly. Capture the same instance by reference, or retain it
through an owning operation, when multiple tasks should observe one request.
A new request creates a new token after earlier users have drained.

`Tasks::FCancellationTokenScope` binds a borrowed token to the current thread.
`GetCurrentCancellationToken()` returns its pointer, or null outside a binding.
`IsCurrentWorkCanceled()` reads the bound token and returns false when none is bound.
Nested scopes with the same token or a null pointer preserve the outer binding.
Binding a different non-null token inside an active scope violates the contract.
The scope that installed the token clears it on exit. Inline work on the same
thread sees the binding. Work on another thread must establish its own scope.

The scheduler does not know about these tokens. There is no task-handle cancellation,
launch-time cancellation option, or injected token argument. Tasks still wait for
prerequisites and execute. A body can observe cancellation and return early.
A normal return publishes its value, including a business cancellation result.
Business operations embed the same token in their operation owner.
Tasks retain that owner, or borrow its token only when the owner drains them before
destruction. Business contexts
expose read-only cancellation predicates; external predicates are evaluated and
latched by the owning operation, outside manager/lifecycle locks. DDC cancellation
views query their request and request owner directly. An asset operation owns both
its CPU token and DDC request owner, signals each when canceled, and drains them
before release. Cancellation coordination belongs to that operation, not the token.
Publication follows body exit and callable destruction. Destructors may query task state, but must
not wait for their own task's completion. A terminal handle does not retain a
runnable callback.

## Composition

Task graphs use ordinary scheduled tasks and explicit completion dependencies,
following [UE task composition](https://dev.epicgames.com/documentation/en-us/unreal-engine/tasks-system-references-in-unreal-engine).
There are no Tasks Then, ThenCompleted or WhenAll helpers, or private continuation
submission paths. Standalone Future continuations are described below.

`Tasks::Launch(Name, Callable, Dependency)` accepts a task, event,
or generic `FTask` directly, or a vector, array, or span of these types.
`Prerequisites(A, B, ...)` creates an owning array of `FTask` handles for mixed
typed tasks, generic handles, and events. `Tasks::Launch` and `FPipe::Launch`
register these dependencies before returning. Results remain available through
the original handles.
Task and event handles expose `IsAwaitable()`. It returns false for an invalid handle
or a task whose body is on the calling thread’s execution stack, including an outer
body suspended by inline execution or retraction. A valid completed task and a
pending event are awaitable. The query neither traverses dependencies nor helps
execute tasks. Wait-time dependency-cycle checks still apply.

Task and event handles expose `Wait()`. `Wait(Collection)` accepts the same collections
and returns whether every input is completed. `WaitAny(Collection)` returns a
completed input's index, or `INDEX_NONE` for an empty collection or unsuccessful wait.
Waiting preserves results. An empty collection has no dependencies and waits successfully.
`Any(Collection)` returns an `FTask` that completes when the first input completes.
An empty collection returns an invalid handle. An invalid or already completed input
satisfies a nonempty collection immediately. The handle can be used as a prerequisite
without waiting or starting a worker. Other inputs continue independently.

For deferred submission, retain the handles in an owning collection and pass it at launch.

Owners combine known work with task prerequisites, `AddNested`, and task events.
Completion of a resource's business record does not prove its worker callable
has retired: retain its task handle until terminal publication. Pipeline drain
tasks form a dependency chain so the last handle covers every earlier drain;
Material compilation retains workers independently of its result mailbox, and
CookedMesh completion records retire only after their worker task is terminal.
The RHI device queue captures a weak scheduler identity and rejects reuse after
a scheduler restart; this read-only binding creates no task node.

For known work, launch the next task with explicit prerequisites, capture any
input handles it needs, and return its own result. The callable runs after all
inputs complete. Inspect the input values to decide whether to continue. To gather
results, launch an ordinary task behind the input collection and explicitly
construct the domain result. No framework failure-priority or result-aggregation
policy is implied. Empty collections follow ordinary task scheduling rules.

For children selected inside a running body, call `AddNested(Child)` to extend
parent completion without blocking its worker. Nested completion does not
forward child results or failure. Retain the child handle or an
owning domain result explicitly; share a cancellation token only when
cancellation should be shared. There is no automatic task-flattening API.

A callable may return a task handle as an ordinary value, producing
`TTask<TTask<T>>`. The returned handle shares its inner node and result lifetime;
it adds no implicit prerequisite, nested completion, cancellation or failure
propagation. Waiting on the outer task waits only for that task. GetResult returns
the handle, which can be inspected or waited on separately. Explicitly call
`AddNested(Inner)` in the outer body when its completion must include the inner
task; the result remains a handle and is never automatically flattened.

Launch and pipe launch construct the task body before reading prerequisites.
They accept a single handle or a range with a known size. Registration visits
each position once, including for noncontiguous and single-pass ranges of typed
handles. Keep the input valid through synchronous registration. An exception
from traversal or conversion after admission is a fatal task contract violation. Ordinary submission counts every input position up front. Empty handles satisfy
their positions during registration. Repeated handles register one unlock per occurrence. An input already
closed at registration satisfies that position immediately. The dependent becomes
ready once all positions are satisfied and the launch lock is released.
Copying a task handle retains the same result and lifetime diagnostics.
Requesting cancellation through a dependent's token does not suppress its body or signal other tokens; mandatory
cleanup remains an owner lifecycle responsibility. Completion-edge insertion is
private to the runtime; callers compose through event prerequisites and `AddNested`.

Task results are produced by ordinary task bodies; there is no externally
settled task-result source or external scheduler node. External data delivery
uses independent promises/futures, while task graphs use `FTaskEvent` for readiness
and real producer tasks or explicit domain joins for retirement. An event alone
does not register work for scheduler drain. Readiness alone never proves producer/capture retirement.

There is no public completion source or detached data-only task constructor.
Ready data uses MakeReadyFuture; scheduled work that returns a constant is an
ordinary Tasks::Launch with normal scheduler lifetime and dependency rules. No
observation-only MakeReadyTask helper is exposed.

## Standalone Futures

`Threading/Future.h` supplies `Durin::TPromise<T>`, move-only `TFuture<T>` and
copyable `TSharedFuture<T>`. These use independent result storage, mutexes and
condition variables: no task node, executor, admission, dependency conversion,
helping, or GameThread pumping. Unresolved futures do not delay scheduler drain;
they remain usable before startup, after shutdown, and across restarts.

GetFuture retrieves one consumer. Share or construction of `TSharedFuture<T>`
from `TFuture<T>&&` transfers it to a shared consumer; transferring an invalid
future produces an invalid shared future. Consume invalidates the unshared
consumer before waiting or transferring the value, including when access throws. Get waits and
returns a repeatable const reference; unshared GetMutable permits caller-managed
mutable access. Void supports Get/GetMutable/Consume without a value. Reference
results preserve the referenced object's identity and mutability; their owner
must outlive every access, including through a shared future or result view. Ready construction
uses MakeReadyFuture, explicitly Share it for copyable delivery. Invalid access
throws logic_error. Get on failed/canceled completion throws, rethrowing a stored
producer exception when available. Failed state distinguishes Exception and
Abandoned; domain errors remain ordinary successful values.

TrySetValue/TrySetFailure/TrySetCanceled settle once; checked setters reject
repeated publication. Promise destruction or replacement fails an unresolved
state with Abandoned and wakes waiters. Cancellation acknowledgement is a
producer outcome, separate from any domain cancellation request. WaitFor accepts
chrono durations; WaitUntil accepts chrono clock time points. Both return readiness,
including for terminal failure/cancellation and already-ready inputs after a deadline.
A wait never progresses its producer;
domain APIs must prohibit waits on threads required for that producer's progress.

`TFuture<T>::Then(Callable)` transfers and invalidates the source consumer and
returns `TFuture<R>` for the callable's result. The callable receives `TFuture<T>`
and can inspect any terminal outcome, consume its input, or recover from failure.
`Next(Callable)` consumes a successful input and passes the value to the callable;
void inputs call it with no arguments. Move-only values and captures are supported.
Then preserves a reference return type; Next uses ordinary value return deduction.
Returning a future stores that future as a result; there is no automatic flattening.
These ownership and value semantics follow UE 5.8.2 (CL 56702186), `Async/Future.h`.
Shared futures expose neither Then/Next nor Reset, as in UE.

The state owns one continuation, independently of the returned consumer's lifetime.
It runs outside the state mutex on the publishing thread, or synchronously on the
registering thread when the input is already ready. Source readiness precedes the
callback; downstream readiness does not prove callback/capture retirement.
There is no scheduler submission, thread switch, or GameThread pumping. Exceptions
from a continuation fail its result future. Durin's additional terminal outcomes
are preserved by Next without calling value code: failure retains its original
failure/exception, cancellation stays Canceled, and abandonment stays Abandoned.
Then receives these outcomes directly and chooses its own result.

Reset invalidates an unshared consumer and removes an unclaimed continuation from
that state; an already claimed callback may finish. Resetting or dropping the result
of Then/Next does not detach the upstream continuation or cancel its producer.
Promise abandonment still settles the chain and releases retained captures.

Subscribe returns FFutureSubscription. Notifications run outside state locks,
possibly inline on subscription or publication; exceptions are contained. Reset
or destruction prevents unpinned callbacks, while an in-flight call may finish.
Owners must synchronize in-flight provider callbacks before unloading code.
FFutureReadiness/ObserveReady use Core-owned marker code for detachable host
observation. Reentrant reads/subscriptions are supported; notification callbacks
must not wait for another callback in the same publication pass.

Shared GetResultShared is a nonblocking immutable owning view, empty until
success. WithLifetime attaches a pin to the state, retained by all consumer
handles and result views through result destruction. Pins do not automatically
install a module-unload protocol. A ready result is not a producer retirement
join; domains retain their accepted producer task, command or explicit owner
drain separately. Futures are not a second task scheduler and perform no implicit
task scheduling.

## Serial Pipes

`Tasks/Pipe.h` provides noncopyable, nonmovable `Tasks::FPipe`.
`Launch(Name, Callable[, Prerequisites][, Priority[, ExtendedPriority]])` returns the same
typed task and preserves ordinary result and cooperative cancellation
semantics. Each pipe item chooses its own schedule. Its successor waits for its full completion even when the execution target changes.
Construction allocates no task or queue; the pipe owns its current tail and tracks the count
of all outstanding tasks, including tasks still waiting on prerequisites. A closing task publishes completion and unlocks its successors (or queues their unlocks
at the recursion limit), then clears the tail if it still owns it and decrements the count.
A task handle can report completion while the pipe still has work. After stopping producers,
use `WaitUntilEmpty()` before destroying the pipe.

As in [UE pipes](https://dev.epicgames.com/documentation/en-us/unreal-engine/API/Runtime/Core/FPipe),
prerequisites resolve **before** tasks enter the serial chain. An earlier launch
with unmet prerequisites cannot block later ready work. Ready tasks execute in
pipe-entry order regardless of priority; sequential prerequisite-free launches
therefore execute FIFO. Concurrent launches and prerequisite completion races
have no guaranteed order. Different pipes can execute concurrently.
Each task waits for its pipe predecessor's full completion, including nested
tasks and result publication. Pipe edges participate in dependency retraction,
wait-time dependency checks and thread restrictions. A task must allow its
pipe successors to progress by completing before they run.

`IsInContext()` identifies the innermost pipe executing on the calling thread.
An ordinary task executed inline inherits the surrounding pipe context.
`HasWork()` includes all accepted unfinished work.
`WaitUntilEmpty(TimeoutSeconds)` is a blocking drain without dependency helping
or executor pumping. Stop producers before draining and ensure prerequisites can
progress independently. Any thread can drain the pipe. A timeout returns false. A zero-time poll reports whether the pipe is empty.
Callers must not block on a pipe active on their execution stack, including an
outer pipe suspended during targeted execution. If a prerequisite needs
the waiting thread's queue, advance that dependency before starting the drain.
The pipe must outlive every task it launches; destruction checks that it is empty.
Completed task handles and result aliases may outlive the pipe.

## Dependencies, Waiting And CPU Policy

`Tasks::AddNested(Task)` adds a completion dependency to the currently executing
task. It must be called from a running, non-independent task body, accepts typed
tasks, events, or a generic `Tasks::FTask`, and rejects direct self-dependencies and foreign
schedulers. Callers must keep the dependency graph acyclic. The parent publishes its result and terminal state only after its
body and all registered children finish. Its worker is available after the body
returns. Canceling a captured token leaves both tasks scheduled. The child retains its own result.

`Tasks::FTaskEvent(DebugName)` is a shared, explicit one-shot signal with no worker
body or result storage. Events can be supplied directly as execution prerequisites
or nested completion dependencies. A generic `Tasks::FTask` can retain
observation separately. `AddPrerequisites` accepts task/event facades
or sized collections of those handles. A nonempty batch reserves its positions
before traversal and visits each input once. Callers must finish registration
before triggering the same event. Prerequisites may complete during registration.
Prerequisite traversal must return normally and must not reenter prerequisite-list operations
on the same node, including retraction. An exception during registration is a fatal contract violation.
After `Trigger()`, the event completes when all registered prerequisites have closed. Copies share one
signal and repeated `Trigger()` calls are harmless, including on a moved-from empty
event. Trigger state, synchronization and pending-completion ownership belong to
the node; the event facade has only the common handle. The node must be completed
before its final reference is released. Generic handles retain this lifetime check
after the last event facade is released. Cancellation does not trigger an event. External producers must signal
after their callbacks and captures have retired. Any thread can wait on the
event. Producers must be able to reach their signal while the caller waits.

Events have no scheduler owner or admission reservation. They can be created before
startup, triggered after shutdown, and used across scheduler restarts. Drain and
Cancel do not settle an event; an accepted task waiting on one still belongs to
the scheduler and Drain waits for its signal. A triggered event retains its pending
completion until all prerequisites finish, even after its event facades are released.
Event waits and explicit retraction can execute eligible scheduled prerequisites.
AddNested expresses an explicit parent completion dependency; events do not
collect work on behalf of an owner.

Empty handles and completed nodes satisfy prerequisites immediately.
Standalone futures are not task prerequisites or nested work. Ordinary launch
prerequisites are completion dependencies: the body becomes runnable once every
prerequisite finishes. Consumers inspect the predecessor's business result when they need usable data.
Registration racing node closure either joins the open dependent list or observes
the closed outcome; it never waits for terminal callbacks and cannot lose or
duplicate dependent release. A task id is process-unique and nonzero; parent
and prerequisite identities are distinct.

Nodes move through Open, BodyFinished, Closing and Closed phases independently
of the returned value. BodyFinished records callable retirement; nested work can still keep the
node open. Ordinary tasks, events and external producers all use
the same Close path once the body has finished and no nested work remains.
Close publishes the task body and nested work with a release store to the subsequent list’s
closed flag. A successful `IsCompleted()` poll acquires that publication without taking a lock.
Closure releases waiters and graph dependents.
Synchronous close propagation is limited to 128 levels. Deeper closures retain
their nodes in a thread-local worklist, drained iteratively by the outermost close
on that same thread. This covers nested parent notifications and dependency
cascades without requiring scheduler work or unbounded native recursion.

An atomic lock count gates execution before the body and completion afterwards. The last
prerequisite unlock makes a task eligible for dispatch. An executor or retractor claims the
body with a compare-exchange from zero to the execution flag plus one body lock. The body
and its nested tasks release their locks with acquire-release decrements; the final release
publishes completion.
Open prerequisites and nested children share one collection of owning references. The first
reference fits inline. Adding a second moves both references into a growable array.
Taking the collection transfers its inline reference or heap buffer and leaves it empty.
The prerequisite and subsequent lists each own a one-byte Core `FMutex`. Uncontended unlock
only clears the lock bit. When waiters may be present, unlock uses Core’s address-keyed
`ParkingLot::WakeOne`. Event counts broadcast with `WakeAll` and recheck the generation
after a wake, using the original deadline. ParkingLot reuses one waiter and event per thread.
Wake operations detach waiters under the bucket lock and signal them after releasing it.
A timed-out thread whose waiter is already detached waits for that signal before reusing the node. Retraction takes the whole collection and visits it after unlocking.
The pre-execution pass checks the atomic lock count under the collection lock so it can leave
nested work to the retractor that executes the body.
Execution and close each take the entries currently in the list. Consuming a reference leaves the
registered subsequent in place to deliver its unlock.
One subsequent list carries both execution-ready and nested-complete notifications. It shares
Core’s `TInlineArray<T, 1>` storage with the prerequisite list. Close takes its entries in registration
order under the subsequent list lock, then unlocks each entry outside the lock.
Ordinary entries borrow their task node. Executable nodes start with two references reserved for
the initial handle and the executor. Creation owns the node exclusively through initialization
so failure destroys its captures before admission. A Worker uses the executor reference for delivery.
The final prerequisite or pipe unlock exposes the body to waiters and transfers that reference
to the embedded low-level task. The thread that claims execution takes a separate reference through Close,
including any wait for nested tasks. Other executors retain their initial internal reference through Close.
An event must have an owner until Trigger, then holds itself while waiting
for outstanding unlocks. Close pins each recipient for the duration of Unlock.
Registration appends to the open subsequent list under the prerequisite's subsequent list lock.
After successful registration the dependent retains the prerequisite under its
prerequisite collection lock. The launch lock, executing body or untriggered event keeps the dependent
open across those steps. Pipe registration transfers the predecessor reference to
the successor's collection. If insertion races execution or close, the reference
can remain until the successor node is destroyed.
Unfinished prerequisites hold their nodes and results alive after outside handles
are released. Already-completed inputs do not acquire persistent dependency pins.
Nested pins are released when the parent closes; cancellation requests retain dependency pins.
Closing makes completion visible before retiring those pins, allowing child-result
destructors to observe their parent's completed state.
A retraction attempt consumes the corresponding execution/nested pins as its
local traversal takes ownership, even if the target cannot finish in that pass.
Pins are detached under the collection lock and destroyed outside it, so result
destructors may reenter scheduler diagnostics without taking a held node lock.
Retraction consumes each batch of owning prerequisite links once.

The target signals its state change event when it becomes ready, registers
new event prerequisites, links a pipe predecessor or closes. Adding nested work
and finishing the body with children still pending do not wake waiters. On close,
completion becomes visible first. The task unlocks its successors (or defers
their unlocks at the recursion limit), clears its pipe entry if present,
releases its remaining dependency references, then notifies waiters.
An inline successor must not depend on a blocked waiter returning from a wait
on its predecessor. Progress deeper in an already-consumed branch relies on its executor.

`Task.Wait()` normally returns true after terminal publication and also returns true for an empty handle. Single-task and collection waits return false when the deadline expires before completion.
A blocking wait diagnoses a detected self-wait, dependency cycle or host-thread restriction even with a finite deadline.
A zero-time poll only observes completion.
`Tasks::Wait(Collection)` attaches its inputs to a private join event before helping.
It triggers the join and waits with a shared deadline. A later input can release an earlier input while helping.
Collection wait accepts a sized iterable, including sized single-pass ranges.
A completed range returns before allocating a join.

Single-task and collection waits capture their dependencies before executing callbacks.
A callback can rebind the original handle or replace the input container during the wait.

`Tasks::WaitAny(Collection)` returns the first already-completed input in collection
order. It requires a sized collection with indexed access for the initial scan
and subsequent publisher registration. Empty handles count
as completed, and duplicate input positions are preserved. Otherwise it waits for any public completion and returns
an observed completed index. Concurrent completions have no temporal ordering
guarantee. Empty collections and timeouts return `INDEX_NONE` (-1). These completion
and index semantics follow UE 5.8.2 (CL 56702186), `Tasks/Task.h`.
On the pending path each registered position gets its own inline publisher, including repeated handles.
Registration and terminal publication share the subsequent list lock, so a completion racing
registration is observed on either path. Each publisher stores its position and signals the event.
The waiter reads the published index directly. A repeated handle can therefore return
any of its registered positions when it completes after the initial scan.
The wait is passive, including on named threads. The caller must allow at least
one input to complete for an indefinite wait to return. If every input depends
on the suspended caller or its queue, a timed wait expires. A zero-time poll
only inspects completion. After timeout, registered publishers still share the
event and result until the last publisher releases them.
Publishers hold no input handles or task results.

All wait APIs accept an optional timeout in seconds; omission waits indefinitely.
Timeout does not request cancellation or consume results. Except for concurrency limiter waits, nonpositive timeouts
only inspect completion, without executing user code or requiring blocking authority; for those same APIs, positive
timeouts stop starting work after the deadline. Executed callables cannot be
interrupted, so a helping wait may exceed its timeout. NaN is treated as zero.

During retraction each unfinished node checks the executing physical thread.
Core diagnoses the current body or a suspended same-thread task when encountered during the attempt.
A GameThread wait may claim a ready Game dependency on its bound queue. Other executors and external events can make independent
progress. Callers express cross-thread order with prerequisites and avoid mutual
synchronous waits.

Render-local work selects a lane at launch, for example
`Tasks::Launch(Name, Body, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::RenderThreadNormalPriLocalQueue)`.
RenderCore services the high-priority lane first and takes the oldest entry in
each lane. The owning render thread can
also claim a ready local task by identity during targeted retraction. Main render
commands share the Render main normal FIFO with ready normal tasks. Ready high
tasks run first. The main loop services a bounded batch and then offers the
local queue a turn. Only the main loop executes queued commands. A Render main
wait can claim a named task by identity or service eligible main tasks, including
when an ordered command is pending. Render local waits service local tasks.
An ordered render fence covers normal work enqueued before its command. A task
still waiting on prerequisites enters the FIFO only when ready.
During a queue-aware `WaitImpl` call, eligible arrivals signal the target's
state change event. The wait retries targeted execution after waking or
servicing a queue entry. It restores the previous queue subscription before
returning, including on timeout.
The render main loop has its own wake signal for main commands and local arrivals.
Before stopping Render or beginning RHI drain, producers stop submitting work,
release external prerequisites and wait for their named main/local tasks. Closing
admission checks that those tasks have published completion. A pending task is
reported with its name and ID. Render shutdown fences ordered commands, then
joins the consumer. RHI drain retires accepted replay entries on the RHI thread.
Closing either owner leaves unrelated tasks on the caller's queues for their
normal service points. The global Game shutdown protocol is described below.
Timed waits, including an explicit infinite timeout,
and collection waits execute only eligible tasks in the target graph. An untimed
single-task wait first attempts targeted retraction. If the target remains
incomplete, a wait may service the caller's idle main queue when the task
is bound to that same physical Game, Render or RHI owner (main or local). The target registers a completion subsequent that enqueues a return request in the main queue's Normal lane. After registering the subsequent, the wait pumps only the selected main queue until it executes the return request. If a local target becomes ready after initial retraction, its owner must explicitly service or claim it. An already completed or successfully retracted target returns immediately. Timed task waits use the deadline path and do not enqueue a return request.
Worker, I/O, event and foreign-owner targets use targeted retraction only. Targeted retraction may still claim a local dependency from its actual
queue. An explicit local wait services local arrivals. Nested named callbacks
may retract their dependencies. A wait may drive unrelated work only on a selected queue outside the current processing stack. Directly claiming a task does not enter its queue loop. A host command can pump ready tasks while later ordered commands remain queued.
Render command fences use an explicit infinite timeout to wait for their ordered
signal while leaving Game main tasks queued.
Retraction in Wait helps only the waited task and its
transitive execution and nested dependencies. Each Worker node embeds its one-shot low-level delivery. The last prerequisite
unlock makes its body claimable, including before queue insertion and after dequeue.
The worker and waiter compete for the same execution flag. The delivery retains
its own reference through consumption even when a waiter completes the body.
Queue depth counts physical deliveries, and shutdown joins the workers after drain. A named queue also allows its owner to
claim the published body while the queue retains its reference until service.
Ordinary callbacks release their callable and discard storage
outside the queue lock. Retraction never runs unrelated queue entries. Recursive retraction stops at depth 200, matching UE 5.8. Ordinary callers can execute eligible Worker bodies on their own thread. Consumers
must release locks needed by the target graph before waiting and must not assume
that Worker bodies always run on a pool thread.


Each attempt consumes available prerequisites before claiming the target.
If this caller executes its body, it then consumes newly registered nested work.
A task claimed by another thread leaves its nested work to that executor.
Deep chains and previously consumed branches may need independent executor
capacity. A deadline stops new attempts, while a started body runs to completion.

`Task.TryRetractAndExecute()` explicitly attempts the target and its execution
and nested dependencies on the caller, without sleeping for work owned
by another thread. It returns whether the target is complete; an empty handle
returns true. It uses the same eligible Worker execution path as ordinary waits,
without waiting for progress. The same thread and dependency restrictions apply. Callables may run arbitrarily long, and unrelated queued tasks
are not executed. A false return does not cancel or fail the target.

Each wait iteration reads the state change event's generation before trying
to execute the target. It rechecks completion and the deadline, then sleeps
only if the generation is unchanged and there is no eligible queue entry.
Task events use the same signal and keep no waiting-scheduler list.
Waiting uses no worker polling slice. During shutdown both Game queues signal
the same event as the executor and limiter counters. After the one-time long-wait
warning, shutdown waits for that event without a polling timeout.

Construction initializes the executable node’s name, identity, target and priority.
Launch binds its optional pipe before admission. Admission verifies the selected named owner, if any, commits the node to the running scheduler
and increments the outstanding count. The host quiesces external submission before closing admission. Shutdown drains
accepted nodes and can pump Game work while an inline launch executes on another thread.
Allocation failures are fatal. Launch and event registration
lock the prerequisite list on the first accepted input and append directly until traversal ends.
Concurrent retraction takes the list before or after those appends. After traversal, registration
subtracts the empty and already-closed positions. Releasing the launch lock then
enables dispatch. Standalone completions
and events are constructed active without scheduler admission. The body is retired
before terminal publication. Task handles retain the
node's result storage beyond execution without retaining retired callback
captures. Queue-node membership is
one-shot; an executed or discarded node cannot be admitted again.

Ordinary Worker priority is fixed at launch.
Foreground Workers take the first two lanes. Background Workers can take all five,
including foreground work when its group is busy. Each group has its own wake
and standby budget. By default the foreground count is one or two, leaving at
least one background Worker. Explicit group counts select the exact base sizes.
The single-count overload distributes that total and uses one background Worker
for a total of one so every lane can run. A foreground-only configuration rejects background-priority submissions at admission.

A Worker that parks on an engine event, task, future or pipe can activate a
standby in its own group. The group capacity is its base count multiplied by
`OversubscriptionRatio`, rounded up. The default ratio is two. A ratio of one
keeps capacity fixed. Standbys are created on demand and park again when blocking
ends. For an external blocking call, `LowLevelTasks::FOversubscriptionScope`
brackets the blocking region. Mutex contention and scheduler idle waits do not
request compensation. Polls and already-signaled events return directly.

The Worker scheduler uses bounded local priority queues for Workers and Game-thread submissions.
A full local lane spills to a segmented global FIFO at the same priority. Workers can steal from each other.
When an executing Worker closes a task, the first ready Worker successor can stay local
and later ready successors are offered globally. Events wake workers for ready successors.
DDC CPU work takes its request priority when launched. Game queue order uses the priority at insertion.
This API retirement does not move existing Worker filesystem workloads to I/O.

The caller and available workers share batches. A positive `MinBatchSize` controls
how much parallelism is useful. Nested calls can also use workers.
Parallel workers use `High` for Game, Render and RHI callers and otherwise inherit the active priority.
`EParallelForFlags::BackgroundPriority` selects `BackgroundNormal`.
Pass `EParallelForFlags::ForceSingleThread` after the body to execute on the caller
for either overload. An empty range returns immediately.

The body takes a single index. A successful return joins all chunks and visits each
index once. Callers implementing cooperative cancellation check their own cancellation
state in the body and decide whether to publish the result after the join. An unhandled
callback exception is fatal under the ordinary task contract on both caller and worker.

ParallelFor uses low-level deliveries and a shared completion signal. Workers
do not contribute graph nodes to scheduler diagnostics. The caller can expedite
queued deliveries and releases the loop body on return even if a queue entry
still awaits retirement. The loop joins only its batches and creates no graph
parent for `AddNested`. Caller-side iterations retain any enclosing task context.
Worker iterations without a current graph task reject `AddNested`. Register
asynchronous children explicitly in the enclosing task outside the loop.
Pass `EParallelForFlags::PumpRenderingThread` to let a waiting render owner service
its local task queue. The queue's reentry guard applies. Combining the flag with
`ForceSingleThread` runs the loop on the caller without a join. The loop owns the callable
until all submitted chunks have joined.

## Owner And Module Lifetime

Owners stop submission, cancel or wait their own accepted work, and release
callbacks, results and resource state before shutdown completes. The Task
kernel does not collect module tasks or track module retirement. Module
shutdown owns this policy; see [module retirement](ModularFeaturesAndModuleRetirement.md#asynchronous-operation-boundary).

The GameThread owns mutable Worlds, DObjects, registry/editor state and resource
publication. Workers use detached values, immutable snapshots or synchronized
mailboxes. Weak object references cross threads only as opaque identity.
Render/RHI commands retain their existing rendering-thread ownership; task
migration does not unify those command queues.

ContentBrowser and source-reference builds retain generation, navigation and
registry checks. Asset Compatibility Audit streams serial-tagged value records
and publishes its shared terminal summary through a serial/admission/weak-lifetime
checked GameThread task. A stale or closed publication returns without updating
the model and completes normally; CancelAndDrain still owns worker retirement.
Texture, material and mesh managers retain owner polling, reservations and
GameThread result delivery. Source-image thumbnails retain visibility priority,
four decodes, two uploads per frame, the cache budget and serial checks. The
owner reaps every decode task once, including decode errors, cancellation and
stale results, before moving successful pixels to the render upload boundary.
Pending requests not yet launched remain in the owner queue.

## Shutdown And Diagnostics

Engine startup/exit placement is defined by [Runtime Lifecycle](../Application/RuntimeLifecycle.md).
The process owns one permanent task scheduler. Only the registered GameThread
may start or stop it, including in hosts that use workers without installing
Game queues. The native test host registers its main thread before running tests.
Initialization validates the
configuration before starting workers. Failure to create a worker thread,
including an on-demand standby, is fatal. Shutdown drains accepted work and
joins the workers before another run can start. Before shutdown the host stops and joins
external callers that submit tasks, trigger dependencies or help execute work.
Their calls must have returned, including any delivery following early execution.
A dedicated RHI owner requires a running scheduler through its final join.
`ShutdownTaskSystem()` rejects shutdown while `GRHIThread` is installed,
including during drain, because accepted translations can schedule more tasks.

Graph tasks and limiter items carry no scheduler ownership. Closing admission
still permits dispatch of accepted work. Each executor's node count and the
limiter item count notify shutdown waiters independently when they reach zero.
After admission closes, dispatch uses the existing counts, so once a counter
reaches zero it stays there through shutdown.
Task events remain independent of admission and terminal accounting. Each start resets the counters.

`ShutdownTaskScheduler()` forwards to `ShutdownTaskSystem()`. Shutdown closes
submission and retains internal dispatch. It drains the graph and limiter items,
pumping both Game queues when installed. It then joins workers, retires remaining
queue entries and detaches the Game owner. Owners request cancellation through their
own tokens before shutdown; shutdown cannot cancel captured user tokens. Accepted tasks can still signal their dependencies, queued bodies still execute, and queued Game work must
still be pumped on GameThread. A closed executor rejects new work during construction. Accepted work runs before its executor closes. Owners reap producers and publications even when their results report a business error.
The Game owner retains internal dispatch until the accepted graph is
terminal, including completion publications from accepted tasks and capture
destructors during shutdown. Only then is its queue closed and uninstalled. Game queue diagnostics return
default values while uninstalled. Reinstalling starts fresh counters and reopens the queue for submissions.
Recursive shutdown and shutdown from a Game callback are rejected. Queue depth and
tracked task counts are zero at successful shutdown.

`GetTrackedTaskCount()` sums the executor node counts on demand, excluding
limiter items. Concurrent admissions and completions can change the counts
between reads, so the total is a diagnostic estimate while submissions are open.
Shutdown also checks limiter work awaiting capture retirement. Each named-thread owner counts accepted tasks across its main and local
lanes until completion publication. Publication and admission closure synchronize on the owner mutex, so a successful
wait on the last owner task permits immediate closure even while the task is still retiring its subsequents.
`GetTaskSchedulerConfig()` returns the effective worker counts, oversubscription
ratio while running or draining. It returns an empty
optional after shutdown, when the live counters also read zero.
A task remains counted until its terminal accounting runs after completion publication.
If global shutdown waits at least 100 ms with work outstanding, it logs one snapshot of
remaining graph tasks by executor and outstanding limiter items.
Completed handles keep their nodes and results alive across scheduler shutdown
until the final reference is released.

Routine task acceptance and queued-work start/finish do not emit text logs.
Use scheduler counters and Tracy execution zones to inspect
normal activity. Text logs retain executor lifecycle summaries, rejected/invalid
operations and exceptions. Tracy zones `Task.Wait` and
`Task.WaitWithNamedThreadSupport` cover the wait, including any work the waiter
executes to help the target complete. Completed tasks and immediate polls skip these zones.

See [CPU Profiling](../../Development/Build/Profiling.md).

## Related Code

- `Engine/Source/Runtime/Core/Public/Tasks/TaskScheduler.h`
- `Engine/Source/Runtime/Core/Public/Tasks/Pipe.h`
- `Engine/Source/Runtime/Core/Public/Tasks/Task.h`
- `Engine/Source/Runtime/Core/Private/Tasks/Task.cpp` (ordinary API adapters)
- `Engine/Source/Runtime/Core/Private/Tasks/TaskPrivate.cpp` (task graph, retraction, execution and waits)
- `Engine/Source/Runtime/Core/Private/Tasks/TaskSchedulerInternal.h` (private scheduler declaration and counters)
- `Engine/Source/Runtime/Core/Private/Tasks/TaskScheduler.cpp` (scheduler lifecycle, admission and diagnostics)
- `Engine/Source/Runtime/Core/Private/Tasks/TaskRuntime.h` (execution context, deadlines and worker interfaces)
- `Engine/Source/Runtime/Core/Private/Tasks/Pipe.cpp` (serial task chaining and draining)
- `Engine/Source/Runtime/Core/Private/Tasks/NamedTaskThread.cpp` (queue ownership, dispatch and return tasks)
- `Engine/Source/Runtime/Core/Private/Tasks/NamedTaskThreadInternal.h` (queue routing and scoped waiters)
- `Engine/Source/Runtime/Core/Private/Tasks/ParallelFor.cpp` (batch dispatch and synchronous join)
- `Engine/Source/Runtime/Core/Private/Tasks/TaskConcurrencyLimiter.cpp` (slot handoff and draining)
- `Engine/Source/Runtime/Launch/Private/EngineLoop.cpp`

CoreConcurrencyTests groups ordinary task API coverage in TaskTests.cpp,
scheduler/diagnostic/Game execution in TaskSchedulerTests.cpp, and primitive
thread/event/pool behavior in ThreadingTests.cpp. Pipe, concurrency limiter and
lifecycle/retirement coverage have separate files. Their existing test suite/case
names are preserved; moving a test does not change its filter or behavioral contract.

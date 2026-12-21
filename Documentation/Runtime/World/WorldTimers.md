# World Timers

Summary: Define World timers, gameplay time, object bindings, and callback mutation behavior.

Modules: Engine

Last reviewed: 2026-12-21

## Ownership And Time

Every `DWorld` directly owns one `FTimerManager`, available through
`GetTimerManager()`. All manager operations, including queries, are confined to
the game thread. Timers are transient native state, excluded from serialization
and PIE duplication. A live World accepts timers before and during startup.
Teardown closes registration. Failed registration returns a handle with zero
generation.

The gameplay clock starts advancing on unpaused World ticks after the World
enters BeginPlay. A timer registered earlier keeps its full delay until then.
Timers can run in `WaitingForBeginPlay`, so a timer can start Actors on a
later frame. Editor and Preview Worlds advance timers during explicit play.

`DWorld::CleanupWorld` clears timers and resets accumulated game time, including
when startup failed or play never began. Handles from a retired World cannot
operate on timers in its replacement.

`DWorld::SetTimeScale` accepts finite nonnegative values, defaults to one, and
leaves the old value unchanged on rejection. World Tick captures the multiplier
at entry, before input or user callbacks. The same scaled float
delta feeds gameplay subsystems, Actor/Component Tick, and the manager's double
accumulator. Non-gameplay Editor/Preview subsystem ticks retain the host delta.
Negative/nonfinite input deltas or a scaled delta outside float range reject
the entire Tick without consuming a single-step request.

World pause suppresses gameplay frame admission and time advancement. A single
step admits one frame with that call's scaled delta. Scale zero is distinct:
it admits frames with zero elapsed gameplay time, so next-frame and zero-delay
callbacks may execute while positive-duration timers remain pending.

## API And Scheduling

```cpp
auto& Timers = World.GetTimerManager();
auto Delayed = Timers.SetTimer(2.0, [] { /* once after two game seconds */ });
auto Repeating = Timers.SetTimer(0.5, [] { /* periodic check */ }, 0.5);
auto NextFrame = Timers.SetTimerForNextTick([] { /* next admitted game frame */ });
Timers.ClearTimer(Repeating);
```

Delay must be finite and nonnegative. Interval zero means one-shot; a looping
interval must be positive and finite. Invalid callbacks and unrepresentable
deadlines are rejected. Zero delay is asynchronous, never an inline invocation.
Changing an existing timer means clearing its handle and registering a new one.

World admits pending timers and advances time before input preparation. Timers
registered or resumed after that admission, including during any Tick group or
timer callback, wait until at least the next admitted gameplay frame. Timers
registered between frames become eligible in the next one. Positive delays
start at the current gameplay clock; a long next frame may already reach them.

Dispatch runs after all PostPhysics Actor/Component callbacks, inside the
[World Tick](LevelSystem.md#world-operation-boundaries). Eligible
callbacks are ordered by deadline, then original registration sequence.
Next-frame callbacks use their registration time as the ordering deadline.
This is a frame-tail callback boundary, not a new Tick group or prerequisite.

A looping timer executes at most once per admitted frame. Missed periods are
coalesced: after an overdue callback, the next deadline is the first future
point on its original cadence. No unbounded catch-up execution occurs. Precision
exhaustion advances to the next representable time; a nonfinite future deadline
retires the timer. Timers are unsuitable for numerical integration requiring
every fixed step.

## Cancellation, Pause, And Mutation

Handles contain World identity, slot, and generation. Cancellation never revives
an old handle when storage is reused. `ClearTimer` returns true only when it
actually retires an active timer; repeated clears are harmless and return false.
`IsTimerActive` includes individually paused timers. `GetTimerRemaining` returns
empty for inactive handles, zero for next-frame timers, and nonnegative remaining
game seconds otherwise.

`PauseTimer` freezes the remaining duration. `UnpauseTimer` restores that duration
relative to the current gameplay clock and defers eligibility until a later
frame. Both return false when the handle is invalid or already in the requested
state. A looping callback observes its next deadline, so pausing itself retains
the next period's remainder. Pausing a one-shot already executing cannot undo
its invocation or turn it into a repeating timer.

Cancellation immediately prevents an unstarted callback, including one already
in the due batch. It does not interrupt an executing callback. Callables execute
from independent storage: self-cancellation, bulk cancellation, registration
growth, and slot reuse cannot destroy the active callable underneath its stack.
Pause/resume revisions invalidate stale queue entries. User exceptions cancel
the offending timer and propagate. Tick registry cleanup still runs,
and untouched due entries can run on a later admitted frame.

Closing admission stops timer dispatch after the current callback returns.
Recursive World Tick remains rejected. A timer can request host shutdown or
PIE stop. The host ends play and releases resources after Tick returns.
Physical collection waits for an owner-established GC safe point.

## Object Bindings

`SetTimerForObject` and `SetTimerForObjectNextTick` accept an owner and a callback
taking `DObject&`. They retain only a generation-checked `FWeakObjectPtr`, resolve
it immediately before invocation, and never report it as a GC root. Ordinary
lambda captures are opaque to the collector; use the supplied callback argument
instead of capturing an unguarded object pointer.

A valid object can bind before BeginPlay or from another World. The manager
that creates the timer owns its handle and supplies its clock. A callback can
run after Actor or Component EndPlay, while a component is unregistered, or
while its level is hidden. To limit work to a play interval, cancel it in
the owner's EndPlay.

Registration rejects null or garbage owners. Dispatch drops a due timer when
its weak owner no longer resolves. A looping timer whose owner is destroyed
by the callback is retired on return.

Use `ClearTimer` or `ClearAllTimersForObject` to cancel work at an earlier
boundary. The latter clears exact owner bindings, including paused timers.
Paused timers can retain captures until cleared, resumed and processed, or
reset during World cleanup. Cancellation releases captures immediately except for
a currently executing callback, which keeps its captures until it returns.

## Storage

Reusable slots hold stable timer records. A deadline min-heap avoids scanning
all active timers every frame; next-frame candidates and pending admissions use
separate queues. Queue records snapshot revisions and deadlines, allowing stale
entries to be rejected without mutating a callback's active storage. Stale heap
and pending records are periodically compacted relative to allocated slot
capacity. Due callbacks require deterministic sorting; bulk owner cancellation
scans slots and is intended for lifecycle boundaries.

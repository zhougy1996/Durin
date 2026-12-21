# World Timers

Summary: Define World timers, gameplay time, object bindings, and callback mutation behavior.

Modules: Engine

Last reviewed: 2026-12-21

## Ownership And Time

Every `DWorld` directly owns one `FTimerManager`, available through
`GetTimerManager()`. All manager operations, including queries, are confined to
the game thread. Timers are transient native state, excluded from serialization
and PIE duplication. A live World accepts timers before and during startup.
Teardown closes registration. Failed registration returns an invalid handle.

Each unpaused World tick advances the timer clock, including before BeginPlay
and in Editor and EditorPreview Worlds. A World that the host does not tick
accumulates no time. Starting play preserves elapsed time and pending timers.
A timer can start Actors while the World waits in `WaitingForBeginPlay`.

`DWorld::CleanupWorld` clears timers and resets accumulated game time, including
when startup failed or play never began. Handles from a retired World cannot
operate on timers in its replacement.

`DWorld::SetTimeScale` accepts finite nonnegative values, defaults to one, and
leaves the old value unchanged on rejection. World Tick captures the multiplier
at entry, before input or user callbacks. The same scaled float
delta feeds gameplay subsystems, Actor/Component Tick, and the manager's double
accumulator, including for Editor and EditorPreview World timers.
Negative/nonfinite input deltas or a scaled delta outside float range reject
the entire Tick without consuming a single-step request.

World pause stops the timer clock and dispatch. A single step advances one
frame with that call's scaled delta, even before play. At zero time scale,
unpaused ticks still dispatch next-frame and zero-delay timers while
positive-duration timers remain pending.

## API And Scheduling

```cpp
auto& Timers = World.GetTimerManager();
auto Delayed = Timers.SetTimer(2.0, [] { /* once after two game seconds */ });
auto Repeating = Timers.SetTimer(0.5, [] { /* periodic check */ }, 0.5);
auto NextFrame = Timers.SetTimerForNextTick([] { /* next unpaused World tick */ });
Timers.ClearTimer(Repeating);
```

Delay must be finite and nonnegative. Interval zero means one-shot; a looping
interval must be positive and finite. Invalid callbacks and unrepresentable
deadlines are rejected. Zero delay is asynchronous, never an inline invocation.
Changing an existing timer means clearing its handle and registering a new one.

World admits pending timers and advances time before input preparation. Timers
registered or resumed after that admission, including during any Tick group or
timer callback, wait until at least the next unpaused World tick. Timers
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

An `FTimerHandle` packs a 24-bit slot index and a 40-bit serial number into
one 64-bit value. All World managers share the game-thread serial counter.
Lookup checks the full handle so a reused slot or another World cannot match
an old serial. `IsValid()` tests whether a handle is nonzero. Expiration leaves
copies unchanged. `ClearTimer` invalidates the supplied handle even if the
timer has already expired.

`IsTimerActive` excludes paused timers. `GetTimerRemaining` returns empty for
stale handles, the frozen duration for paused timers, and nonnegative
remaining game seconds otherwise.

`PauseTimer` freezes the remaining duration. `UnpauseTimer` restores that duration
relative to the current gameplay clock and defers eligibility until a later
frame. Both return false when the handle is invalid or already in the requested
state. A looping callback observes its next deadline, so pausing itself retains
the next period's remainder. Pausing a one-shot already executing cannot undo
its invocation or turn it into a repeating timer.

Cancellation prevents any later invocation. A callback runs outside the slot
array. After it returns, the manager looks up the original handle again because
the callback may have grown the array, cleared itself or reused its slot.
Exceptions retire the throwing timer and propagate. Other due timers remain
in the heap for the next unpaused tick.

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

Reusable slots own the timer records. The pending set and active deadline
min-heap store handles. Frame start moves pending handles into the heap.
Dispatch pops one due timer at a time. Pausing removes its handle from
scheduling and stores the remaining time in place of its deadline. Resuming
queues it for the next frame.

Clearing an active timer releases its callback and marks the slot for removal.
The heap still needs its deadline for ordering, so dispatch frees the slot
when it reaches the top. Clearing a pending, executing or paused timer frees
its slot immediately. Bulk cancellation by owner scans the slots.

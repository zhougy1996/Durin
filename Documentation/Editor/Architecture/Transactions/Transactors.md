# Editor Transactor Core

Summary: Define UE-shaped native recording, synchronous Undo/Redo, package dirty state, history notifications, and collector ownership.

Modules: Core, CoreDObject, Engine, DurinEd

Last reviewed: 2026-12-14

## Service Ownership

The process has one active `DEditorEngine`, published during activation rather
than object construction. It owns one transient `DTransBuffer` in `Trans`.
Windows, documents, tools and script sessions share this ordered history.
`DEngine` exposes BeginTransaction, EndTransaction, CancelTransaction and
CanTransact; the editor implements them through its transactor.

Core defines the game-thread recording pointer `GUndo` and the
[runtime capture interface](../../../Runtime/ObjectSystem/Transactions.md).
Outermost Begin publishes its transaction there. While it is published, another
buffer cannot start recording. Object edits capture through virtual `Modify`.
Commands submit already-applied changes through `StoreUndo`. Host callbacks
request GC and the host collects after the operation returns.

A baseline serialization failure terminates at SaveObject with the transaction ID, target path and capture error, including during nested edits. A final capture failure terminates during Finalize with the record index.

## Transactions And Scoped Recording

Commands use `bShouldTransact` to request a transaction when needed.
`ResolveEditorTransactor(false)` returns the active editor recorder during an
enclosing transaction and null outside one. Objects modified by a nested
command participate in the enclosing history entry. Ordinary property and material commands also apply valid edits when a recording is unavailable. Long-lived edit sessions retain their original host.

Recording and replay run synchronously on GameThread. `Begin(Context,
Description)` returns the previous active-action count: zero for the outermost
scope, one for its first nested scope. Unavailable Begin returns -1. `End()`
returns the count before closing one action, or zero without an active recording.
Only outermost End captures final object values and commits one history entry.
Nested contexts keep the outer context. `SetPrimaryUndoObject` addresses the entry
immediately before the history cursor, including after recording ends. The first
live transactional object outside PIE and compiled-in C++ packages becomes its
primary object for presentation and retention. A cursor at zero has no entry to update.

The outermost End synchronously broadcasts the `PreTransactionFinalized` state event with the
current transaction context while the recording depth is one and GUndo still points to
the recording. Listeners may call Modify and open nested transactions. Each listener
must leave the enclosing recording active and close the nested scopes it opens before
returning. Those edits join the outer entry. A nested End returns its previous depth.
After listeners return, End decrements the depth and finalizes the current recording
at zero. Listener exceptions follow the recording failure contract.

`Cancel(StartIndex)` cancels the entire recording, including from an inner
scope. Applied edits remain. The start index is a nesting depth. The baseline
for these semantics is [UE 5.8.0, CL 53629095](../../../Plans/Archive/2026-10/UE58TransactionArchitecture.md#reference-identity-and-reproduction).

A scoped recording keeps its Begin index, transactor identity, and operation ID
until Cancel or destruction. A disabled scope leaves the enclosing recording
available. After external cancellation or Reset, stale scopes cannot end or cancel
a replacement recording. `IsRecording()` reports whether the scoped operation
is still active. Scopes are noncopyable and nonmovable. Gesture owners remain
responsible for restoring any preview values.

Ordinary commands open a local scope and call `Modify()` before writing.
A disabled or unavailable scope leaves the command result to the edit itself.
Editor commands reject writes during history replay and editor shutdown.
Interactive sessions can additionally require their original transactor at commit.

### Property sessions and nesting

A synchronous `FPropertyEditSession` uses the recording already open on the
current editor when it begins. Both values of `bShouldTransact` participate
in that batch. The session tracks its identity with `FTransactionToken`
and leaves the nesting depth unchanged. Commit and preview cancellation
leave the enclosing recording open. Finish the session inside the batch.

| State at Begin | Session lifetime |
| --- | --- |
| Idle, history requested | Bind the host. Construct an in-place `FScopedTransaction` at the first valid update if the host is still idle. Only this session can discard its own recording after successful preview restoration. |
| Idle, no history requested | Edit without recording. Reject a recording started later. |
| Current editor batch | Join the existing operation. Late writes and closure cannot affect a replacement. |
| TransactionStarted or PreTransactionFinalized listener | Access expires when the synchronous broadcast returns. |
| Independent widget or another property drag | A queued widget cannot start inside an unrelated recording. A new session or unrelated direct setter cannot enter a property drag between updates. Retry after release. |

A property write checks its session before publication and again after
`Modify()`. A callback may cancel or replace history. A rejected write leaves
the replacement alone. Earlier published changes and package dirty flags
can survive external cancellation.

UE 5.8 also groups nested scoped transactions and cancels the entire
recording on inner transaction cancellation. Durin additionally verifies
the weak transactor and operation identity. Property preview cancellation
restores a value locally. Calling `FScopedTransaction::Cancel()` on a nested
scope would discard the entire batch.

### Everyday Object Editing

```cpp
FScopedTransaction Transaction("Move Actor");
Actor->Modify();
Actor->SetActorTransform(NewTransform);
```

`DObject::Modify(bool bAlwaysMarkDirty = true)` returns whether the object
was admitted to capture. False does not veto an edit. Capture requires
an eligible live object with `EObjectFlags::Transactional`. Editor actor/component
creation establishes the flag, children inherit it from their Outer, and known
saved package activation flags its loaded graph. Explicit low-level callers may
set or clear it. Templates are excluded from ordinary editor property/script
editing; native default-graph transactions have explicit
[runtime admission](../../../Runtime/ObjectSystem/Transactions.md#coredobject-boundary).

`FTransaction` captures one initial whole-object baseline per object across
nested scopes. Outermost End captures the final state. Both captures use virtual
`Serialize`. Save traversals also serve schema checks and inverse capture, so
serializers must keep them free of domain mutations. See
[snapshot filtering](TransactionRecords.md#transaction-snapshot-filtering) and
[whole-object records](TransactionRecords.md#whole-object-records).

`AActor::Modify` also captures its native root component. Failure to capture
either eligible object invalidates the recording. Construction rebuilds
generated roots. Automatic capture excludes direct references to Generated
objects. Replay hooks rebuild derived membership, reverse attachment lists and
world-transform caches.

## Structural History And Barriers

`DTransactor::GetQueueLength()` reports the visible queue length, including the active recording. `FindTransactionIndex(Id)` returns the zero-based index across both the Undo and Redo portions of that queue, or `INDEX_NONE` for an absent or temporarily displaced ID. `GetTransaction(Index)` reads an entry in that history.
`DTransBuffer::GetUndoCount()` counts retained transactions after the cursor,
including expired entries crossed by Undo. `GetQueueLength() - GetUndoCount()`
counts entries before the cursor. Redo moves entries across the cursor.
Outermost Begin sets aside the Redo suffix and places the active entry before the cursor.
Cancel and transient End restore the displaced entries and cursor. IDs remain monotonic across
Reset. `Undo(bool bCanRedo = true)` and `Redo()` start at the current history
head in their respective direction. `Undo(false)` discards the redo suffix.
`CanUndo`/`CanRedo` can explain unavailability;
Reset retains a caller-supplied reason. GetUndoContext/GetRedoContext return
owned context values for the adjacent queue entry, including an expired entry. GetUndoContext() is empty
when Undo is unavailable. GetUndoContext(false) returns the entry before the cursor, which is the active transaction during
recording. The current recording exposes its context through `GUndo`. GetRedoContext() is empty when Redo is unavailable. Workspace label
adapters derive owned strings from these contexts, so labels survive history
replacement/reset.

Only custom changes can report expiry. A nonempty entry expires when all its records
report expiry. In a partially expired entry, snapshots and live commands replay, and
all recorded package dirty checkpoints participate, including those belonging only
to skipped commands. The buffer advances past expired
entries without publishing Undo or Redo events and applies the next eligible
entry within the undo barrier. Each candidate crosses the cursor before its
expiry check. During Apply, GetUndoCount and GetUndoContext(false) see that
position; checked contexts and nested replay are unavailable. Undo(false)
drops the Redo suffix after each candidate, including each expired entry. The
cursor and undo barriers reflect the shortened queue before command destructors
or buffer-change listeners run.
Crossing an expired entry leaves its objects, package checkpoints and next
application direction untouched. Each successful application flips the entry's
direction. Custom commands check expiry again when invoked.

`FTransaction::GetDescription()` reads custom change descriptions on demand
and joins them in record order, one per line. It returns the transaction title
when no custom change supplies text.
Use `GetTransactionDescription(Index)` for buffer-owned history. It returns an
owned string, or an empty string for an invalid index. The buffer protects the queue
while callbacks run. Description callbacks provide text without re-entering
transaction queries or modifying transaction state. Reference collection callbacks
visit owned references through the collector and keep transaction operations
outside collection.

IsActive() reports whether this buffer's recording depth is positive. The buffer identifies its recording by matching GUndo to its history tail, including
during finalization after the nesting depth reaches zero.
CanTransact() checks history write access and active recorder ownership.
Callers own the lifetime of outstanding scopes across suspension.
The pre-finalization listener can still open and close nested edits.

Undo and Redo share the same replay admission check: the buffer must be idle,
GUndo must be clear, and the host must permit replay. The requested direction
selects the history head and completion delegate. Object events use UndoRedo in either direction. Both directions
guard the buffer against reentrant edits and replay. Cleanup publishes the surviving queue, cursor and remapped barriers before
destroying removed transactions. Destructors can inspect entries by index or ID
and read the adjacent Undo/Redo contexts. Attempts to change history or replay
from a destructor are rejected at the buffer. Destructors may inspect the
surviving history and must leave the retiring transaction alone.

Budget measurement can call custom change code. A traversal scope protects the
history queue until measurement finishes. Object replacement starts with idle
history, and its collector callbacks follow the reference collection contract.
Cancel, replay failure and queue-change delegates protect the history
queue against nested operations. Listeners can still record edits through a
published recorder. Cancel discards those records along with the enclosing edit.
Recording-start listeners may cancel the new recording.

During package reload, the history participant acquires a read-only scope in
`Commit()`. Other participants can inspect the pre-reload Undo/Redo queue
while `Begin`, replay and `Reset` are blocked. In
`PostCommit()` the participant clears history, notifies queue observers, then
releases its scope. A batch that stops before publication preserves history.

Throughout replay, `GIsTransacting` prevents new edits, history mutations and
nested replay, including during expiry checks and Redo suffix removal. Between
applied entries, queries can inspect availability at the physical cursor.
While an entry is being applied or its delegates are running, `CurrentTransaction`
disables both directions.

Reset cancels the complete active recording and purges history, barriers and per-entry package records without reverting applied edits or clearing package
dirty flags. Its destructors see an empty queue, cleared barriers and the new reset reason.
A reset requested during replay is refused.

The editor engine resets the whole buffer when loading, replacing or closing the
current map. Save As prepares and saves a duplicate World and runs the teardown
notification and activation checks before resetting history, immediately before
adopting the duplicate. If preparation fails or the transition is vetoed, the
old World keeps both history branches. Saving in place and releasing the Level
Editor view preserve the buffer.

### Undo Barriers And PIE References

SetUndoBarrier pushes the committed cursor, RemoveUndoBarrier pops one bound,
and ClearUndoBarriers removes all bounds. Only the top bound restricts Undo;
Redo is unrestricted. GetCurrentUndoBarrier returns `-1` without a
barrier. CanUndo, Undo and checked context queries all honor the
same bound. Controls require Idle with no global recording, preventing replay
callbacks from changing admission. Reset clears the stack. Prefix eviction and
branch removal remap every
bound by the removed queue positions; a bound never points beyond retained data.
Ordinary instance replacement visits the current history with the barrier stack intact.
CanTransact, CanUndo and CanRedo all reject another buffer's live GUndo;
unavailable history queries return a nonempty explanation.

PIE membership comes from the package's session flag. `ContainsPieObjects()`
examines the visible queue, including its active tail.
For each record it resolves the target and the entries in both whole-object
snapshot reference tables. It checks each resolved object's current outermost
package. This includes captured weak fields and live inverses captured during
replay. A command contributes its record target. Primary context, command
bindings, annotations, intermediate snapshots and package dirty checkpoints
are outside the query. The buffer conservatively returns true during replay or
while protected history operations are in progress.

Outermost End discards recordings that retain PIE references and preserves the
existing Redo branch. Undo and Redo can capture a live PIE reference in the
inverse. An explicit buffer query sees that reference on either side of the
cursor. Play pushes a barrier at the current cursor. At teardown the editor resets history only if this query detects a PIE reference. Otherwise it removes the session barrier and keeps both history branches.

Record `CaptureAfter()` and transaction `Finalize()` return `void`. Each whole
record marks itself finalized before capturing its terminal state. A capture
fault reports the transaction ID, Finalize phase, original record index and cause.
After Finalize returns, a subsequent direct call on an idle transaction can
deliver the stored primary delta again. Only the first capture supplies the
terminal annotation. Callbacks during final capture and object notification
must leave transaction operations to the caller, including subsequent Finalize,
End, Cancel and Reset.

Required capture or synchronous lifecycle faults
during finalization terminate with the transaction ID, phase and original cause.

### Synchronous Object Events

`PostTransacted` receives Finalized before the recording operation closes and
`GUndo` clears. Finalize selects the first record for each object. Replay calls PreEditUndo on
first encounter in replay order and selects the last visited record for each
object. After all loads, each object's PostEditUndo immediately precedes its
UndoRedo notifications. Both finalization and replay visit components first,
preserving encounter order within each group. Events carry the
transaction ID, live operation ID, recorded delta, original identity and
current annotation. The primary event has source `TransactionRecord`. An annotation
can report changes for additional objects at Snapshot, Finalized and UndoRedo.
Those recipients receive `TransactionAnnotation` events after the primary event,
with the same operation and transaction IDs and an empty annotation. Finalization
merges supplemental changes since the initial capture and the last snapshot.
The primary Finalized event includes the net field changes and any observed
fields that changed again after the last snapshot. The snapshot filter applies
to that incremental comparison. A snapshot-only difference can produce a final
notification while the buffer discards the no-op edit and restores its redo branch.
During a multi-frame edit, the property editor delivers interactive updates and its
terminal property notification. An explicit `SnapshotObject` also delivers interim transaction events.

No-op records without annotations or outstanding snapshot differences, canceled recordings and custom-only commands
produce no serialized object event. A failed record stops further record application. Synchronous notifications already delivered remain observable.
During baseline and snapshot capture, serializers, annotation factories and
snapshot observers must leave object edits and transaction operations to the
caller. Call `Modify()` for dependent objects from the editing operation,
outside capture. Later saves reuse the recorded baseline. Finalization and
replay close record admission. The last state notification that admits additional records is
`PreTransactionFinalized`. Finalize closes admission before capturing terminal
state. During `TransactionFinalized`, listeners can inspect the published recorder.
`Modify` returns false even for existing records, `SnapshotObject` skips capture,
and `StoreUndo` rejects the command. By `PostTransactionFinalized` the buffer has
released the recorder.

For a [mixed snapshot and command](../../../Runtime/ObjectSystem/Transactions.md#participant-ownership),
Undo reverts the command before loading the snapshot. Redo loads the snapshot
before applying the command. During its first pass, replay keeps the last record
visited for each object and its incoming annotation for `PostEditUndo`. In this
mixed case Undo selects the snapshot annotation and Redo calls the overload
without an annotation. If the command also writes a snapshotted field, it
must restore explicit endpoints.

Finalize uses the first recorded entry for each object's event data. Undo and Redo
use the last entry visited in their respective traversal. With a snapshot followed
by one command, Finalize and Undo use the snapshot. Redo selects the command and
runs the completion hook without a field-diff event. Command-only participants
receive one pre- and post-undo hook per replay in either direction.

Open the owning scope before a synchronous domain edit. After applying the edit,
`GUndo->StoreUndo(Target, Change)` appends the command to that transaction. The
void operation throws on an invalid target, missing command or closed recording.
The tool that owns the scope handles failed submission and its preview writes. Viewport transforms
record from press and capture before preview writes. Interactive material
parameters record at preview commit.

The editor host admits replay while its editor World is open, stopped and
outside Play. Standalone buffers have no host World. Domain owners define the
participants of structural edits and rebuild derived state on completion.
See [Actor structure commands](../LevelEditing/ViewportEditing.md#actor-structure-commands)
and [component structure history](../LevelEditing/LevelEditorDetails.md#component-structure-history).

### Replay Outcomes

Property replay restores owned historical payloads directly after structural,
type, and exact-identity checks. It bypasses new-edit proposal validation and
normalization. Distinct target objects receive balanced PreEditUndo/PostEditUndo
around the complete replay. Whole-object loads restore values silently. At completion,
spline, mesh, rendering, collision, material and road consumers synchronize
derived state from the restored objects at completion. Listeners invoked by a
completion hook can read the restored fields of other participants. Their own
completion hooks may still be pending. See
[reflected property editing](../PropertyEditing/ReflectedPropertyEditing.md#object-notification-contract).

The buffer and the Gizmo cancellation provider both call `FTransaction::Apply()`.
Replay callbacks keep replay and operation changes outside the callback.
`GIsTransacting` blocks new records and snapshots during both history replay
and direct Apply on an active recording.
The buffer owns the operation ID and skips expired entries before publishing
`UndoRedoStarted`. Apply uses the entry's own direction, starting with Undo.
It exchanges package dirty checkpoints, finalizes any unfinished records and
applies their recorded lifecycle transitions. It captures all whole-object
inverses before loading the first record. Each load validates its recorded
identity and annotation. A missing required target faults at the affected record.

Once execution begins, a required callback exception or a failed inverse,
record application, completion, notification or publication is a programming or
execution fault. The native diagnostic includes transaction ID, direction, cause
and the record index when available, then terminates the process. Completion
hooks run only on the normal path. Failure triggers no extra PostEditUndo,
package dirtying, history clearing or branch restoration. Successful replay
publishes the live inverse for the opposite direction. Undo(false) discards the Redo suffix.

Subscribe before editing. Recording observers use `OnTransactionStateChanged`.
Replay observers bind to `OnUndo` or `OnRedo` and receive the transaction
context and success flag synchronously. On success, the cursor has moved and
the operation ID is live. The buffer sets `CurrentTransaction` before beginning
the replay operation and clears it after ending the operation. Throughout this
interval, including the completion delegates, `CanUndo()` and `CanRedo()` return
false. Observers can look up the replayed entry with `FindTransactionIndex` and
`GetTransaction` using the ID in their event context. `UndoRedoStarted` precedes application and
`UndoRedoFinalized` follows the directional delegate. An unavailable head or exhaustion of expired entries reports false with an empty context. A
reentrant request during notification returns false without a nested broadcast.
When all candidates expire, the failure notification runs after replay ends.
Its local guard prevents a listener from consuming an adjacent entry or recursively
broadcasting failure.
Undo and Redo notifications use the transaction title and replay result.
Queue observers use `OnUndoBufferChanged`.

## Package Dirty State

The transaction records each affected asset package's dirty bit and save count
at first capture. `StoreUndo` registers the target object's package before
appending the record. For a cross-package command, record each affected owner
in the same scope. Whole-object records also track the packages in historical
snapshots. Commit preserves each package's live dirty bit. Persistent edit commands
mark the package dirty when they change its contents.

`Modify()` marks the package dirty before recording the target object. During
recording, a change to an eligible asset package's dirty bit first records the
package itself. Dirty-state listeners therefore see the package checkpoint
before the first capture of the edited object. A change to the dirty bit alone
creates no undo step. The checkpoint participates when the transaction has an
effective edit, including an edit to another package.

`Modify(false)` requests object capture without marking the package dirty.
`SetDirtyFlag` records either direction of a dirty-bit transition.
`ClearDirty` directly clears the bit after saving. Repeated `MarkDirty` calls
continue to notify observers when the package is already dirty.

During buffer Undo/Redo, `GIsTransacting` suppresses `DObject::MarkPackageDirty()`
through expiry checks, object callbacks and successful completion notifications.
Outside replay, a transient object or transient Outer cannot dirty its package through this entry point. Ordinary component removal leaves callback edits free to mark other packages dirty.
Apply updates recorded packages directly before object callbacks. It restores the
captured dirty bit if the save count still matches. Crossing a persistent save
keeps the package dirty. The bit and count at the start of Apply become the
checkpoint for the opposite direction. A save performed by a completion callback
takes effect immediately and advances the fence for the next application.

The transaction module counts persistent saves and resident package deletions
by package object identity. It subscribes to the package lifecycle events
on first use and drops expired identities after collection on the next lookup.
Persistent saves clear Dirty before notifying subscribers only when the
captured modification revision still matches and the save permits clearing.
Repeated edits and checkpoint replay advance the modification revision
independently of the transaction module's save count.
Editing an already dirty package does not advance the count. Editors do not
register saves or document activation with the transactor.

## Bounds And Accounting

The default soft budget is 64 MiB of transaction payload. `FTransaction::DataSize()`
sums the primary serialized byte buffer of each whole-object record and the
`FChange::GetSize()` result of each command. The secondary copy, incremental
snapshots, reference tables, annotations and container overhead are outside this
budget. `GetUndoSize()` measures the visible queue in order. Size callbacks
report a stable size during preflight and keep recursive
queries, recording and history mutations outside the callback. An empty queue
reports zero. Arithmetic overflow reports `SIZE_MAX`.

Outermost Begin preflights the soft budget when the cursor is at the end of history.
It measures the queue, then remeasures and subtracts entries starting at the
oldest until the retained suffix fits strictly below the budget. A zero budget
sets aside all old entries. A Redo suffix takes precedence over budget eviction. Only the
positive-budget preflight measures bytes. Overflow or a throwing size callback
rejects Begin before recording starts. End and replay do not measure history.

| Transition | Queue visible to synchronous listeners |
| --- | --- |
| Outermost Begin | The buffer sets aside the Redo suffix or over-budget prefix, remaps barriers, appends the recording and moves the cursor to the end. Listeners receive `TransactionStarted` followed by `OnUndoBufferChanged`. Replay remains disabled. |
| Nested Begin / End | Scopes share the active tail. Queue membership and the cursor stay fixed. |
| Effective outermost End | After `PreTransactionFinalized` and `TransactionFinalized`, the buffer releases displaced entries and keeps the recorded tail. `PostTransactionFinalized` carries the committed ID. There is no second queue-change event. |
| Transient End | After finalization, the buffer removes the ineffective tail, restores the previous queue, cursor and barriers, and broadcasts `OnUndoBufferChanged` before `PostTransactionFinalized`. |
| Cancel | `TransactionCanceled` sees the active context. The buffer removes the active tail, restores the previous queue, cursor and barriers, and broadcasts `OnUndoBufferChanged`. |

Reset retains the caller's unavailability reason.

## Collector And Shutdown Contract

The reachable buffer enumerates the visible queue and temporarily displaced entries, including their
primary objects, targets, capture participants, package transitions, tracked
package states, and domain-declared hard dependencies. Persistent references use
exact object generations. Undo and Redo records retain explicitly reported
hard references across GC even after a participant is marked garbage. Its
garbage flag still controls ordinary access. Whole-object snapshots also retain the targets of weak fields. Soft paths remain non-owning. See [transaction records](TransactionRecords.md).

Cancellation, branch replacement, eviction, Reset, destruction,
and editor shutdown erase the corresponding record data and collector edges.
Stopping LevelEditor while the editor is running resets the whole buffer and releases
Gizmo commands before its services retire. Active recording or replay blocks the stop.
Normal editor exit releases history through buffer destruction. Stopping MaterialEditor,
AssetTools or MainFrame preserves both history branches and Undo barriers.

## Related Documentation

- [Transaction records](TransactionRecords.md)
- [Reflected property editing](../PropertyEditing/ReflectedPropertyEditing.md)
- [Editor function actions](../PropertyEditing/EditorFunctionActions.md)
- [Editor tools](../Tools/EditorTools.md)

# Runtime Transaction Contracts

Summary: Define runtime-neutral transaction capture, custom changes, exact object references, and object notification boundaries.

Modules: Core, CoreDObject

Last reviewed: 2026-12-31

## Core Boundary

`Misc/ITransaction.h` defines the runtime capture interface published as `GUndo`.
`Modify()` checks object eligibility and calls `SaveObject()` on the same recorder
after dirty notifications. The recorder returns true for a new or existing
baseline and false after finalization. `ContainsObject` queries participation.
Baseline and final snapshot serialization faults terminate at the failing capture.
Core forward-declares object and reflected-property types; it does not include
CoreDObject or an editor module to define a transaction or custom change.
The editor owns the active recorder and application history, as described in
[Transactors](../../Editor/Architecture/Transactions/Transactors.md).

`Misc/Transaction.h` owns `FChange`, its `FCommandChange` and `FSwapChange`
specializations, transaction context and operation identity allocation.
`ITransaction::Apply()` restores records. Only buffer Undo/Redo sets `GIsTransacting`.
Applying a pending recording before cancellation reuses its operation ID.
Undo calls `Revert(Target)` and Redo calls `Apply(Target)` on command changes.
Both directions call `Execute(Target)` on swap changes and replace the stored
change with its non-null swap inverse. An execution fault terminates replay with
the transaction and record diagnostic.
`ITransaction::StoreUndo` takes ownership of an `FChange`. A change can supply
a diagnostic description with `ToString()`. This query leaves the change,
edited objects, and history untouched.
Object listeners receive `ETransactionObjectEventType::UndoRedo` for both directions.
A custom change implements HasExpired when its target or dependencies can
become unavailable. Replay skips that command. A nonempty entry is skipped only when every record reports expiry.
`StoreUndo` requires a live `DObject* Target` and rejects null
before appending a command. `Apply` and `Revert` receive a validated pointer.
`HasExpired` receives the retained target, including one marked as garbage,
or null when the recorded generation is unavailable. Commands that require a
live target check its validity here.
See [participant ownership](#participant-ownership) for capture order and
collector dependencies.

`FTransactionContext` owns context/description strings. Its primary-object pointer
is borrowed and must not outlive the retaining transaction or be dereferenced
after explicit object destruction. CoreDObject-aware owners retain an exact
identity and resolve it when returning context; Core does not implement GC
ownership. A primary object is presentation context, not an implicit modified
participant or affected package.

Transaction IDs remain stable for a history entry. Each buffer recording or replay
operation obtains a fresh nonzero process-wide operation ID. BeginOperation
rejects an already active operation; EndOperation rejects an inactive one.
Allocation never wraps into a reused identity; zero reports exhaustion.

Call `SnapshotObject` after a live edit to compare a whole-object record with
its previous observation or recorded baseline. It reports reflected property
changes through a synchronous `Snapshot` object event during recording.
Objects recorded only through custom changes are skipped.
Snapshot capture serializes the selected reflected properties. Comparison uses
only fields present in both observations. Expanding the selection establishes an
initial observation for newly included fields. Optional top-level properties
accumulate across calls. An empty list selects all
properties for the rest of the record. Each whole-object record releases its
last observation and property filter when it finalizes.
The original undo baseline remains available for
finalization and replay. The default `PostTransacted` hook broadcasts the event
through `OnObjectTransacted()`.

Runtime types are declared directly in `Durin`; editor namespace compatibility
aliases are removed. `DPackage::IsPlayInEditor` identifies a session package
explicitly, without inferring it from a world type. The editor recorder implements
PIE inspection and transient-entry policy as part of the
[transactor contract](../../Editor/Architecture/Transactions/Transactors.md#undo-barriers-and-pie-references).

Array edits call `Modify()` on the owner before mutation. Its transaction snapshot
covers the array and other transactional fields changed in the same action.
See [array edits](../../Editor/Architecture/Transactions/TransactionRecords.md#array-edits).

## CoreDObject Boundary

`DObject/TransactionObjectReference.h` owns `FPersistentObjectRef` and its
deduplicating reference set. Ordinary references preserve exact slot/generation
identity. `Get()` resolves a retained garbage root until destruction begins.
`Resolve()` requires a live object of the recorded generation;
`FromKey` always selects this exact category. Like UE, a published CDO or a
default-subobject ancestor instead selects a stable root and an Outer/name chain.
Each step checks exact Class and CDO/default-subobject category; CDOs must be the
class's current published default. Ordinary same-name objects and slot reuse
cannot substitute for those categories. Stored references retain nothing by
themselves. A managed owner must enumerate their hard edges. Protected
undo references can retain marked allocations without incrementing the
[native strong count](GarbageCollection.md#object-registry-and-outer-index).
Each independent `FPropertyValueSnapshot` owns one pin per distinct hard
reference. Replacement participants account for those owners separately
from transaction traversal.

Collector traversal visits the root, recorded step classes and cached leaf
without doing name lookup.
A replacement root invalidates the leaf cache. The next lookup walks the recorded
steps under the new root, even when the replacement map contained no child entries.
A missing step returns null and subsequent lookups can retry.
Editor object records and domain commands use this same runtime identity.

`DObject/TransactionSerialization.h` owns the shared transaction-purpose virtual
`Serialize` transfer. `FSerializedObject` stores immutable `SerializedData` with signed 32-bit indices into
`ReferencedObjects`, the deduplicated table for hard and weak fields. An index of -1 represents null.
`FSerializedObjectInfo` composes capture-time `FTransactionObjectId`, persistent
target/class/Outer/package references and supported flags. The ID owns original
Name and path text without mixing identity with change flags.
`FTransactionSerializationContext` owns the ordered descriptors of the top-level
fields actually serialized, versions, frozen field exclusions and archive-recorded
reference offsets. Replay checks each descriptor before reading its value and
requires all descriptors and payload bytes to be consumed. The descriptors
include native field versions and interned property types. Type handles stay
in memory. Transactions do not walk the reflected class separately or detect
changes inside a same-named Struct with an unchanged type version.
Capture uses `FObjectArchive`, includes reflected and native
serialized fields, and records soft references as paths. A weak field resolves its exact generation
against the object registry at capture, including objects marked garbage. A destroyed
generation writes a null index. These helpers never acquire annotations.

`CanTransactObject` admits ordinary objects and Transactional nodes of a current
published class-default graph. Native callers explicitly opt template nodes in
with that flag and use the ordinary Modify/SaveObject path. The const-only default
getter, script/reflected mutation rejection, package persistence exclusions and
template construction guards remain intact. Logical subobject references resolve
through the published graph. Loading preserves their current Name and Outer.
Templates must still be admitted and retain their construction-time transient
state. Actor/component template completion leaves runtime registration alone.

Ordinary replay captures the inverse, then loads the record. The reader
checks the target and class, resolves an ordinary object's historical Outer once,
and checks for a cycle on a change of Outer before displacing any occupant.
Each hard-reference field checks its index and resolves its value when read.
An invalid external hard reference faults that field before assignment. Earlier
writes remain applied. Weak fields accept an unresolved slot as null. Both field types reject an invalid index.
Editor replay reports the transaction ID, direction and record index, then terminates.
Renaming with `NAME_None` assigns an available name. A move to another Outer keeps
the current name when available. Undo and Redo load the recorded names and Outers
on the original object key, including the generated name.
Construction flags and physical destruction are irreversible. A whole-object record
captures `bIsPendingKill`. When that bit changes during an edit, the transactor
can resolve the retained generation during replay and apply `ClearGarbage()` or
`MarkAsGarbage()` before loading fields. Failure to resolve a required target faults the affected record.
When either the Name or the Outer changes, replay looks up the occupant at the
recorded position. An ordinary occupant keeps its Outer and receives a unique
name based on the recorded name before the original object moves back. Both
object keys survive. Replay uses `LowLevelRename` for the occupant and the
restored object. Public `Rename` uses the same operation to update package
registration and path caches. The low-level operation leaves dirty state intact.
Published root packages reclaim their full logical package names through the same
displacement rule. Template identities are fixed. A template collision faults
the load before either object moves. Replay restores only `Transient`, updating top-level export membership.
`Public`, `Standalone` and `Transactional` keep their current values. Changes to
those bits alone produce no history entry. Events expose the full flags captured
at the start of the reported change through `OriginalFlags`. Templates still
require transaction admission and retain their construction identity.

Recordable ordinary objects have an Outer. Detached graph expressions and rejected
editor Actor spawns move to the transient package before garbage notification.
Undoing a recorded deletion restores liveness directly. An ordinary named child
retains its occupied name and exact key across garbage marking and compatible same-name reconstruction.
Once liveness changes begin, a required load or application fault is terminal.
The [serialization contract](Serialization.md) owns archive filtering and
detached parent-baseline requirements.

`DObject/TransactionObjectAnnotation.h` declares supplemental reconstruction data,
collector traversal, reference rebinding and owned allocation accounting. `DObject/TransactionObjectEvent.h` declares owned
identity/change summaries, Snapshot, Finalized and UndoRedo event kinds, record or annotation origins and shared annotation
ownership. These contracts contain no editor history or presentation service.

DObject supplies no annotation by default and broadcasts transaction events from
`PostTransacted`. Both default `PostEditUndo` overloads call `PostEditChange`
for valid objects. The annotation overload calls the base parameterless
implementation directly. The editor record captures annotations before virtual Serialize at initial,
final and inverse capture. Records own
immutable supplemental snapshots, enumerate their hard references and check
allocation addition for overflow. Editor no-op pruning retains annotated records
even when serialized bytes match.
History holds the annotation in memory and passes it directly to the object's
completion hook on replay. Ordinary instance replacement rebinds its retained references. Engine types own native reconstruction and reconciliation.

Each call to `CaptureSerializedObject` returns one `FDiffableObject` containing
identity, tagged field ranges, transfer context, immutable bytes and its own
reference table. Load and `DiffUtil::GenerateObjectDiff` borrow
this snapshot by const reference. An enclosing collector owner retains the
targets in that table while the snapshot is reachable.

Observations use the ordinary virtual `Serialize` path and its frozen field policy.
Field comparison resolves local indices to object identities across the two captures.

`FDiffableObject::TryGetAllocatedSize` accounts its actual retained identity,
payload, reference table, serialization context and tagged-range capacity.
The enclosing record accounts for its annotation.

During GC the undo buffer disables elimination while enumerating its
records. A history reference can retain a garbage allocation for replay
even when ordinary writable properties pointing to it are cleared. Replay
preserves the garbage flag. Eviction ends that retention. See
[GC traversal](GarbageCollection.md#pointer-and-handle-semantics).

GC, package-dependency inspection and ordinary instance replacement share the history owner's
`AddReferencedObjects` traversal. The replacement collector writes non-null
destinations to matching slots. Diff validates the stored reference layout while
normalizing indices. Loading checks each index and hard reference as it is read.
`FObjectReplacementMap::BuildFromObjects` accepts an explicit native old-to-new
map without discovering or publishing packages. It validates unique source and
destination identities, mapped Class and Outer, and template categories before
replacing the previous map. Callers own graph lifetimes and other reference owners;
package graph replacement continues to use its existing package-pair builder.

History rebinds metadata and updates each snapshot’s reference slots in place.
PIE queries inspect record targets and entries of both replay snapshots, including
targets originating from weak fields. They do not invoke collector callbacks.

Transaction commands and annotations enumerate writable references through
`AddReferencedObjects(FReferenceCollector&)`. During reinstancing the collector
writes replacement objects into those slots. An exact persistent reference records
the new object key; logical references retain their subobject resolution rules.
Actor annotations visit their cached component and attachment slots in place. The editor owns history fixup for ordinary replacement and the batch reset for [instance replacement and package reload](../../Editor/Architecture/Transactions/TransactionRecords.md#controlled-reinstancing).

Ordinary diffing requires the same exact target, class and matching field descriptors and versions. It
reports actual changed reflected member names and compares the remaining native
stream, including unnamed bytes. Reflected lengths may change without inventing
native changes; overlapping or out-of-bounds ranges fail. Full diff compares Name,
flags, direct Outer and package metadata; owned ancestor path text remains capture
context.

Resurrection reports the historical identity and compares the live tagged and
native data with its template in the owning native default graph. References to
corresponding graph nodes compare equal. If the owning graph cannot be matched, the object uses its published
class default. An object without a template compares against empty data.
Template observation is read-only and requires no transactional flag.

Replay loads historical fields before delivering the annotation to `PostEditUndo`.
Actor reconstruction checks component instance data and root ownership before
destroying the previous generated components. It resolves attachment endpoints
against the reconstructed hierarchy before restoring links. A restore fault propagates to the active replay;
ordinary construction retains its own failure result. Ordinary captures obtain
a fresh immutable snapshot.
`CreateSnapshot` refreshes live supplemental values from an existing annotation;
the default calls the object factory. Specialized annotations preserve recovery
participant scope across refreshes, even when construction removes the original
root or attachment. This refresh never mutates the original snapshot.

## Participant Ownership

Editor recording retains each command's explicit target by exact generation.
Membership, object summaries, replay hooks and the
[package checkpoint](../../Editor/Architecture/Transactions/Transactors.md#package-dirty-state)
use this target. Collector-only dependencies remain eligible for ordinary
capture. Retention alone does not trigger completion hooks. Applying a command with an unavailable required target raises a record fault.
Logical default-graph resolution does not grant an opaque native command access
to a recreated participant. Such commands require explicit checked replacement;
otherwise their frozen participant expires before native replay.

Commands and whole-object snapshots retain their recording order.
`ContainsObject(Object)` reports membership for both whole-object records and explicit command targets. A command recorded first
suppresses later `Modify()` capture for that target. To also capture a baseline,
call `Modify()` before the first write. Domains submit already-applied commands
through the active `ITransaction::StoreUndo(Target, Change)` and restore their own canceled previews.

`CoreTransactionContractTests` links only Core/CoreDObject and is registered in
both editor and non-editor variants. It covers the runtime boundary independently
of editor history tests and their heavier module closure.

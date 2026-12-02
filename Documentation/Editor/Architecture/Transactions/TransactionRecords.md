# Transaction Record Foundation

Summary: Define whole-object and custom records, collector ownership, and replay failure handling.

Modules: CoreDObject, DurinEd

Last reviewed: 2026-11-29

## Scope

CoreDObject supplies `FPersistentObjectRef` identity categories and transaction
serialization. DurinEd's protected `FTransaction::FObjectRecord` coordinates whole-object
before/after payloads, observations and annotations in the same Undo/Redo order
as executable custom changes. Capture precedes the first mutation; later captures
of that object preserve its initial baseline. Editor Actor and instance-component creation and deletion record the owning
membership and participants. The retained object can be published again by replay.

All capture, resolution, collector traversal, and detached restore operations
run on the game thread under CoreDObject's synchronous collection contract.

## Custom Replay Results

Each custom record retains one explicit target by exact identity. On replay,
command changes receive that target in `Revert` or `Apply`. Swap changes
receive it in `Execute` and replace the stored change with the returned inverse.
The inverse supplies its own references, expiry, description and allocation size.
Replay skips an expired change and continues with the remaining records. An execution failure
follows the buffer's [terminal fault contract](Transactors.md#replay-outcomes).

Commands report their hard dependencies and owned native allocations. See
[runtime participant ownership](../../../Runtime/ObjectSystem/Transactions.md#participant-ownership)
and [package dirty state](Transactors.md#package-dirty-state).

## Exact Participant Identity

`FPersistentObjectRef::EReferenceType` follows UE's RootObject/SubObject split.
Ordinary root references and `FromKey` preserve exact slot/generation identity.
Historical access through `Get()` includes retained garbage roots until
destruction begins. Published CDO/default-subobject chains instead retain an exact
root and checked Outer/name steps, as defined by the
[runtime reference contract](../../../Runtime/ObjectSystem/Transactions.md#coredobject-boundary).

A missing logical whole-object target contributes an empty inverse during replay.
Its load consumes no object data and the record still swaps sides. Other records
in the transaction replay normally. If the child appears before the opposite
operation, that empty slot leaves its current fields intact. External hard
references read from a present object's payload retain their normal validation.

An ordinary root reference never falls back to object path, name, Outer path, class lookup,
or a newly allocated object in a reused slot. Rename and reparent therefore
preserve identity, while physical removal invalidates it. Live access through
`Resolve()` rejects objects marked as garbage.

Merely storing a persistent reference has no retention effect.
`AddReferencedObjects(FReferenceCollector&)` reports retained root/cached identities only when
a reachable managed owner explicitly enumerates the reference. While enumerating pending and retained records, the undo buffer disables reference elimination on the collector. A reported allocation can survive GC with its garbage flag set. Ordinary resolution continues to reject it. Removing the last retaining entry permits collection on the next sweep.

## Retention-Neutral Property Payload

`FPropertyValueSnapshotPayload` is the shared property snapshot wire payload.
It owns encoded bytes plus a deduplicated table of exact handles for hard object
references. Weak references remain generation handles encoded in the bytes;
soft references remain asset paths. The payload never calls `AddToRoot`.

`FPropertyValueSnapshot` remains a general detached-value adapter for callers
outside transaction history. Domain commands use the root-free property payload
with collector traversal. Whole-object records use serialized object payloads.

Payload restore validates the requested reflected property shape and resolves
every hard handle. External hard references must resolve to live objects when loaded. A stale generation or a physically removed target fails validation. Weak references decode
their original handle and naturally remain invalid when the target is gone.
Weak-reference byte offsets accompany the payload for explicit replacement; they
never become hard edges. `CreateReplacement` prepares independent hard tables and
weak slots through the checked map, without scanning arbitrary bytes.

## Transaction Snapshot Filtering

Whole-object transaction capture selects the runtime Transaction archive purpose.
It includes Transient fields and excludes NonTransactional/Deprecated fields
inside reflected struct payloads as well as object members. The payload retains
this mode for restore. Ordinary property snapshots keep their existing persistence
filtering; the two policies do not share an exclusion flag. A transaction snapshot
retains only hard identities actually serialized by that transaction archive.

## Whole-Object Records

Whole-object recording captures virtual Serialize, metadata and
supplemental annotation before an edit. Each transaction owns an `ObjectRecordsMap` keyed by persistent object identity.
Membership covers whole-object and custom records. The optional record index locates
the whole-object baseline. The map survives finalization, operation end and replay,
and is destroyed with its transaction. Reference replacement rebuilds the map
from the updated record targets when a key changes. The ordered records determine
Undo/Redo order and enumerate the retained references.
Property edits capture through virtual `Modify`. Interactive drafts belong to
the property editor.

The record's private editor `FSerializedObject` owns an `FDiffableObject` and
annotation. This is distinct from CoreDObject's byte payload of the same name,
following UE's editor/runtime ownership split. The load and flip slots each retain one identity, immutable payload,
compatibility context and set of tags from one Serialize call. Whole-object replay reads
indices into the capture's single object reference table. Diff compares the
referenced identities across captures, since each capture assigns its own indices. Load and diff borrow the stored snapshot.
CoreDObject accounts transfer allocations and observation tags at their owner;
the record adds annotation allocations once. Collector traversal follows the same
observation and annotation ownership.

Finalize compares the initial and final captures. An edit that returns to its initial
value contributes no field difference. Events carry the original capture identity and
the live transaction and operation IDs.
Ordinary replay events use the stored finalized delta. Resurrection also compares
the live object after completion with its native archetype.
Each whole-object record delivers its event to its own target. Actor annotations supply
component and attachment state for
[native construction](../../../Runtime/World/NativeConstruction.md#transaction-reconstruction).

Material and function owners restore their ordered expression collection by
recorded object reference. A different current member with the same authored GUID
can be displaced by that load. The GUID never redirects an expression record.

Ordinary rename and Outer changes preserve the current identity on a sibling
name collision. During GC a reachable child must leave a destroyed Outer.
If the root namespace already contains its name, forced detachment assigns
an available name and preserves the child's object identity.

Historical load bypasses new-edit proposal validation and normalization.
Reflected member notifications follow the complete load and precede object
completion; native data does not invent reflected members. Whole-object capture
and admission validation return the original diagnostic on rejection.

Ordinary Undo and Redo save each whole-object inverse once under its original
capture policy. The inverse supplies the live schema check and the before side
of change notifications. All saves finish before the first load. Each record then
loads its destination once in replay order. Commands execute in the load pass.
Admission checks retained targets, references, lifecycle and annotations without
serializing live objects.
The first Modify fills only the load slot. Finalize writes the end state into
the flip slot. After replay admission, inverse capture replaces the flip slot
with live state while preserving the recorded lifecycle transition. Each
whole-object load immediately swaps the slots, before PostEditUndo. The loaded
annotation remains available in the flip slot for completion callbacks.
Record-level `CaptureInverse` and `Apply` return `void`. A fault in either reports
the transaction ID, replay direction, original record index and cause, then
terminates.

After finalization the buffer calls `ITransaction::IsTransient()` to decide whether to publish the complete transaction. This read-only query returns true for a PIE reference or a transaction with no changes. It preserves the recorded baselines and the current Redo branch when publication is skipped.
If any record or annotation retains an edit, unchanged SaveObject baselines stay
in that ordered transaction too. They can be needed to restore serialized fields
around an opaque native command even when initial and final bytes compare equal.
Only a wholly unchanged transaction is discarded; unrecorded dirtiness is not
implicitly cleared.

Initial, final and inverse captures acquire immutable annotations before virtual
Serialize; schema checks do not acquire another annotation. Replay delivers the
restored side's annotation through annotation-aware PostEditUndo. Completion annotations stay
collector-visible through callbacks and are released at operation end. An
annotation alone retains a record despite equal serialized bytes.

The selected record supplies the completion annotation. An empty annotation invokes ordinary PostEditUndo. Standalone component records
capture authored fields. Actor completion uses normal Level activation after reconstruction. See
[native construction](../../../Runtime/World/NativeConstruction.md#transaction-reconstruction).

Each retained payload enumerates its exact hard edges through the enclosing
record's collector callback. Whole-object captures retain weak-field targets in their
object table. Detached property payloads retain only hard targets. Removing
records removes those hard edges without manual per-record roots. Material graph
commands own property payloads for their structural/domain operations and use
CoreDObject property capture/restore directly; they do not use a parallel generic
transaction snapshot abstraction.

## Array Edits

Call `Modify()` on the owning object before changing a transactional array.
The first snapshot covers membership, order, element values and the owner's
other serialized fields. Call `Modify()` on referenced objects whose own
fields also change. Replay reports changed top-level members through
`ValueSet` and invokes the owner's reconstruction hooks. Domain operations
with specialized replay requirements can supply an object-bound `FChange`.

## Controlled Reinstancing

A publisher of ordinary replacement instances broadcasts `OnObjectsReinstanced`
with the old-to-new map on the game thread, between history operations, while
both generations are alive. Transaction buffers subscribe directly.

Whole-object records rebind their target and both serialized slots in place.
The buffer visits active and temporarily removed history through `AddReferencedObjects`.
Each snapshot owns one deduplicated object table. The collector updates their slots
in place, independently for the load and flip snapshots.
Entries originating from weak fields also follow instance replacements. Commands and ordinary
annotations expose writable references through `AddReferencedObjects`; the
buffer retains their instances. Actor annotations expose the Actor target, typed component data, historical root and
attachment endpoints to the same collector. Both snapshots retain their values and
derived data instances. Component reconstruction matches generated sources by
owner, construction key and exact class.

Explicit instance maps update mapped references on both sides of the cursor.
Rebinding uses the recorded reference tables for each snapshot, including when
the record target changes. The publisher supplies instances that can replay the
recorded payload. Rebinding performs zero object saves and loads.

Only a non-null replacement changes a slot. Missing entries and null destinations
preserve the original hard and weak identities. Reinstancing preserves entry order,
the cursor, Undo barriers and package dirty checkpoints. It emits no
`UndoBufferChanged` notification. Custom changes enumerate writable slots or
handle expiry locally. Reference collector callbacks must complete without throwing.

Editor package reload and asset discard use `DEditorEngine::PreparePackageReload`
to coordinate open toolkits and the current transaction buffer. Prepared assets
retain transactional admission. The buffer accounts for its native references
until the entire batch publishes. Its publication callback resets all Undo and
Redo entries and barriers once, while the old objects are still pinned, before
toolkits receive their reload callbacks. Preparation failure, cancellation and
commit rejection leave the original history intact.
CDO/default-subobject transactions use
the native admission and logical reference categories above; arbitrary archetypes
and script template mutation remain unsupported.

## Hierarchy Boundary

Transaction references follow the ordinary CoreDObject reachability rules. A
directly referenced child keeps its complete Outer chain alive. Referencing an
Outer does not retain children or siblings. Record ownership changes on the owner and call `Modify()` on the child before marking it as garbage. Replay applies recorded lifecycle transitions before loading fields and references. Revival restores liveness directly. Loading a changed historical Name or Outer gives a conflicting sibling a unique name. [Component structure history](../LevelEditing/LevelEditorDetails.md#component-structure-history)
uses owner and participant snapshots. History enumerates recorded targets, serialized references and annotation dependencies. Unreferenced children with only an Outer relationship can be collected while history survives. Completion reconciles attachment and registration with restored ownership.

Record callbacks request GC; the owner collects after application and native completion. A custom replay exception terminates execution with the transaction, direction and record diagnostic.

## Related Documentation

- [Editor Transactor Core](Transactors.md)
- [Garbage Collection](../../../Runtime/ObjectSystem/GarbageCollection.md)
- [Reflected Property Editing](../PropertyEditing/ReflectedPropertyEditing.md)

# Garbage Collection

Summary: Define managed-object reachability, collection, rooting, and destruction contracts.

Modules: CoreDObject, Engine, Launch

Last reviewed: 2026-12-23

Durin uses a non-moving mark-sweep collector with optional incremental reachability for `DObject` instances. The game thread drives collection without scanning the native stack. Workers can trace reflected references and scan slot flags. The game thread runs destructors and releases object storage. Object hierarchy and object lifetime are related in one direction only: a reachable child keeps its Outer chain alive, while a reachable Outer does not keep its children alive.

## Object Registry And Outer Index

`GDObjectArray` is the runtime object registry. It contains:

- index-and-generation identities for weak pointers and keys
- a dense array of live objects used for traversal
- a non-owning `Outer -> Direct Children` query index
- a non-owning hash index of objects by exact `(Outer, FName)`
- a non-owning index of instances by exact reflected class
- the current count of objects marked as garbage

Each `DObject` starts with an invalid private `InternalIndex`. Registration
binds it to a slot. Membership and key capture check the index bounds and
verify that the slot points back to the object. `IsValid(Object)` checks
registration and liveness in one lookup. Weak resolution checks the public
serial and tests liveness on that same slot. Both paths honor the closed
mark during incremental gather, before every unreachable flag is written.

`FChunkedFixedDObjectArray` allocates 65,536 slots per chunk on demand. One
allocation contains two contiguous arrays and a root candidate bitmap, all
addressed by the same slot index. On 64-bit hosts the arrays use 48 bytes
per slot. The bitmap adds one bit per slot (8 KiB per chunk).

| Record | Bytes | Contents and access |
| --- | ---: | --- |
| `FDObjectItem` | 24 | Object pointer, atomic flags and pin count, public serial and mark binding version. Marking, weak resolution and gather use this array. |
| `FDObjectIndexData` | 24 | Dense, Outer and class positions, two name links and original allocation alignment. The game thread maintains these during registry mutations. |

The lock-free atomic `uint64` stores internal flags in the high 32 bits and
the native strong-reference count in the low 32 bits. A single load samples
both manual root ownership and native pins. Flag updates preserve concurrent
increments and releases.

The fixed directory spans the 32-bit index space, with the maximum index
reserved for unregistered objects. The game thread initializes each chunk
before publishing the new element count with release ordering. Readers
acquire that count before indexing. Existing chunks remain at fixed addresses.
The published count covers slot storage, including free slots. Object
registration, key resolution and reuse remain game-thread operations.

The dense list, direct-child buckets and exact-class buckets share the same
contiguous pointer storage. Each bucket holds its first pointer inline and
grows on demand. Swap removal repairs the moved object's position in that
bucket. Keys and counts stay with their original slots. Internal child views
borrow this storage only until the next membership change. Public queries
return snapshots.

A strong owner stores one `const DObject*`. The allocation stays at a fixed address
while pinned, even when the slot array grows. Acquisition, copy and release
use `InternalIndex` and verify the slot points back to the object before
changing its count. Increment requires room in the counter and release
requires a positive count. Both detachment and registration require zero
owners. Overwrite refuses a pinned object. Terminal exit retires outstanding
pins before shutdown collection.

Resolve a key with `Key.ResolveObjectPtr()` before acquiring a pin.
Stale keys report zero owners. `Get()` reads the held pointer directly.
`FObjectKey(Owner.Get())` captures its current identity on the game thread,
even after logical retirement. Capture the key before passing identity
to a worker or releasing the last pin.

Detachment clears the packed word and slot pointer, then invalidates the
object's index before native destruction. Internal flags read as `None` before
registration. A detached purge candidate continues to report `Unreachable`,
`BeginDestroyed` and `FinishDestroyed` until just before its destructor runs. This prevents
native registries from exposing it as live between slices. The destructor
itself sees `None` and an invalid key. Mutations require a registered object.
Successful overwrite rebinds the reserved slot without changing its serial
and restores only `RootSet` before export registration and post-initialization. Final removal or a failed native overwrite advances the
serial before the slot becomes reusable. A failure after registration follows
normal garbage retirement.

While the object is registered, `OuterIndexOrAlignment` caches its Outer slot.
An unregistered native host has no slot. Registration fills in the cache for
children registered by the parent constructor. Reparenting refreshes it.
Gather checks the slot occupant against the stored Outer address before
following an edge, without dereferencing a possibly expired native host.
After detachment the same field carries the original allocation alignment
for overwritten storage.

`DObject::OuterPrivate` is the only source of truth for the hierarchy. Registration, `SetOuterPrivate(...)`, detachment, and physical removal update the Outer index in the same operation. Root packages are indexed under `nullptr`, and reparenting rejects any change that would create an Outer cycle.

`GetTransientPackage()` supplies the process-wide rooted package `/Engine/Transient`. Its children use normal GC ownership. It has no asset exports or package dirty checkpoints. Omitting the Outer in `NewObject<T>()` selects this package. Only a root `DPackage` with an explicit name accepts a null construction Outer. Callers creating independent temporary objects omit the Outer or pass the transient package. Passing `NAME_None` requests an available class-based name before the native constructor runs. Use an explicit name for intentional same-name reconstruction. Typed callers use `NewObject<T>(Outer, Name, Flags)`. Native construction that propagates a special purpose supplies it after the flags.

Ordinary objects with a non-null Outer and an explicit name occupy that name under their Outer until they become unreachable, including transient objects and objects explicitly marked as garbage. A rename, reparent or retirement by GC releases the old name. Construction, rename and reparent use the same occupancy lookup for these objects. A native strong owner blocks overwrite before any destruction notification. An unpinned compatible occupant, including retained garbage, completes native destruction and is reconstructed at its original address and object-array slot. The slot keeps its serial number. Incompatible classes cause a construction fault. Hiding a package export alone does not free its name. Prepared packages use their own Outer for their children.

The name index stores a power-of-two array of 32-bit bucket heads. Each
registered slot carries two 32-bit links. Registration grows the array and
rebuilds the chains when the number of objects would exceed the bucket
count. No name-index node is allocated per object. Rename, reparenting and
package publication relink the slot without growing the name index. Unlinking
uses the slot's neighbors even when several objects share the same identity
during retirement or publication.

`FindObjectWithOuter(Outer, Name, Scope)` walks one chain and checks both
the Outer pointer and the full `FName`, including its numeric suffix, before
applying the visibility filter. Scoped lookup applies the same
visibility and garbage filters as `GetObjectsWithOuter(Outer, Scope)`.
Even `IncludeUnpublished` excludes garbage here. Construction and rename use
the overload without a scope to check name occupancy, which can include
retained garbage and templates.

`GetObjectsWithOuter(Outer, Scope, bIncludeGarbage)` returns direct children.
`GetObjectHierarchy(Root, Scope, bIncludeGarbage)` snapshots the registered
root and its descendants with parents before children. A null or unregistered
root gives an empty snapshot. Both queries omit garbage by default. Pass
`true` to include objects awaiting physical removal. The hierarchy query
applies visibility and garbage filters per object. A filtered parent can
still have visible descendants. Use direct child queries when an excluded
parent must exclude the entire branch or traversal needs a custom order.

`GetObjectsOfClass(Class, Scope, bIncludeDerivedClasses)` returns an unordered
snapshot of borrowed pointers. An exact query looks up one class directly.
The default includes derived classes by checking the ancestry of each class
with registered instances. Published queries skip pending destruction.
`IncludeUnpublished` also exposes retiring objects until slot detachment.

Use `GetObjectsOfClass<T>(Scope)` when the reflected class is known at compile
time. The returned range owns the pointer snapshot and yields `T*` without a
second allocation. Use `GetAll(Scope)` for type-independent traversal, including
checks that must observe pending destruction. For the total number of registered
objects including unpublished graphs, `GetNum()` avoids copying the array.

Each object belongs to one class bucket. Registration inserts the object and
detachment removes it before slot reuse, including same-name reconstruction
as a compatible base class. Swap removal updates the moved object's slot.
Both the Outer and class indexes borrow membership and create no GC roots.

`EObjectQueryScope::IncludeUnpublished` is reserved for lifecycle and controlled
replacement traversal. It includes templates and private package graphs in the
same object array. Ordinary `LiveOnly` and `IncludeTemplates` queries exclude
private graphs. Visibility changes never redirect an object key to another generation. Registration, removal, reparenting, garbage marking and successful revival
advance the array revision. Changes to export eligibility flags and setting
a destruction flag that invalidates a live object also advance it. Prepared
operations use this revision to detect stale membership. The separate name
revision includes changes in display case that can affect asset ordering.

## Loading access and collection

The object owner is the game thread, or the object runtime initialization
thread before game thread identity is available. It owns slot registration,
name occupancy, Outer and class indexes, construction of default subobjects,
reflection registration, PostInitProperties, publication and destruction.
The loader resolves and retains exact class metadata on the owner before
dispatch. Name interning does not confer permission to mutate object names.

The owner claims package paths under one mutex. Claims reserve identities
without granting object access. Release that mutex before accessing objects, pinning,
taking the GC admission mutex, issuing work or calling observers. Reserve
private roots on the owner. Public path lookup and ordinary enumeration omit
these roots. Internal graph traversal can include them. Identity handles
and raw pointers already entrusted to internal code are not discovery APIs.

Worker access is scoped to the active operation, exact class and pinned
target in a fresh private graph. Construction, restore, read-only
graph validation and PostLoad require separate exact class permissions.
For validation and PostLoad the owner also checks object readiness and each
pending non-package Outer. An implementation requiring another object's
state must prove that state is stable in its readiness query. The event pins its target on the
owner. An issued event waiting in a queue does not block collection. A worker
enters under the admission mutex, releases the mutex and runs the authorized
operation once. Return and exception both clear thread-local access and
decrement the active count. Never wait for owner work or request synchronous
loads inside the borrow. Join before releasing the event or changing the
graph. Cancellation before entry destroys the event on the owner. After
entry, drain it before rollback.

Every collection, reachability continuation, unhash and purge slice closes
admission and waits for running borrows. The wait releases the mutex.
`TryCollectGarbage` declines immediately if a worker is active. No borrow
can start while incremental marking is pending. Issue new events only with
no pending purge. Shutdown closes admission permanently and drains active
borrows before releasing defaults or entering exit purge.

## Controlled Graph Replacement

`ObjectGraphReplacement.h` supplies disk-independent package replacement on the
game thread. `CreatePreparedPackage` assigns a private candidate a unique object name under
`/Temp/` and records the intended logical package path. The live generation
keeps the formal object name and registry entry throughout preparation.
Commit transfers both to the candidate and gives its temporary name to the
retiring generation. Aborting preparation leaves the original identity intact. The caller must keep
the candidate alive during construction. A successful `FObjectGraphReplacement::Prepare`
accepts ownership, pins live objects needed for validation, maps package-relative
Outer/name paths, and prepares writable reference slots and detached container
copies. Failure leaves candidate ownership with the caller. Preparation and commit return
`std::expected<void, FObjectReplacementError>` with a typed code/reason, owned object/property routes,
reference budgets, ownership counts, participant indices and nested Map/property
copy/container-operation causes. `ToString` owns the prose;
participant callbacks return the same typed result. The caller must
quiesce editing and resource work; these primitives do not implement an editor
lease or asset-family admission.

`GetLiveAssetPackages` enumerates the existing package registry without retaining
packages, excluding private and garbage graphs. AssetRegistry consumes owner-thread
change notifications to
publish value-only discovery metadata and lifecycle changes; CoreDObject has no
AssetRegistry dependency or second package owner.

The registry contains packages only. Active import operations coordinate
their destinations in DurinEd. Package dirtiness records unsaved work.

Every replacement pair requires a live `Current`. For new paths the caller
retains private candidates and calls `PublishNewPackages` on the game thread.
It validates candidate hierarchies and reserves names in the package registry.
Rejection releases the entire prefix and leaves cleanup to the caller. Success
marks the batch Dirty and NewlyCreated, publishes all roots and invalidates soft
caches before notifying listeners by path. There is no old identity to remap,
global reference scan or retirement step. Callers own dependency validation,
destination file checks and subsequent persistence.

`TryCommit` rechecks identities, package dirty flags, object membership,
reference slots, container contents, and native participants before consuming
the plan in the same call. Its internal nonthrowing commit switches existing
package registry entries, writes references, swaps detached containers, and
invalidates soft caches. It does not notify observers. Map keys are rebuilt and
checked for collisions before commit; GC's temporary collector pointers are
never retained as writable slots. Container copying uses the shared reflected
value lifecycle described in [Property reflection](PropertyReflection.md#container-properties).

Native collector owners require an `IObjectReplacementParticipant`. Additional
native strong handles require exact ownership claims. Each previous slot's
count must equal one operation pin plus the participant claims. Retirement
requires exactly the operation pin through marking. Deletion audits exclude
each distinct supplied owner of the target once, even if listed twice.

Participants prepare all fallible work and retain their storage and module
until retirement. Commit and abort
callbacks must not allocate, throw, broadcast, reenter GC/replacement, or perform
fallible resource work. Unenumerated native pointers cannot be discovered by
reflection and remain the owner's admission responsibility. Explicitly rooted
old objects, unhandled native ownership, unsupported container capabilities,
incompatible types, and referenced objects without a replacement are rejected.
Already retired members of the current package are excluded from its live source
graph, including construction components awaiting physical GC. Invalid members
of a candidate graph still reject preparation. This does not make expired exact
references remappable.

After commit, the operation keeps the old graph private and alive until `Retire`
accepts all participant receipts and verifies no external hard references remain.
Only then does it mark old objects as garbage and release its pins; physical
destruction follows normal deferred GC readiness. Keep the operation alive until
retirement succeeds. Before commit, `Abort` marks the accepted candidates instead.
Ordinary live weak handles are never rebound; they become invalid with their old
generation. Explicitly admitted serialized snapshots can prepare stored weak
keys through the same map and publication protocol, as described in
[runtime transaction contracts](Transactions.md#coredobject-boundary). This does
not redirect an already expired key or change ordinary weak-handle resolution.
The current primitive bounds package/object/reference counts; saved-file and
resource-memory budgets belong to the Engine preparation layer.

## Object Initialization

`StaticConstructObject` passes fresh or reused storage to the class constructor
once. The derived constructor can read its class, name, Outer, purpose and
initial flags. It can create children using the live parent as Outer. Each
child can complete registration first. The parent itself has no array entry,
class or name lookup, resolvable key or weak pointer until construction succeeds.
This keeps incomplete objects out of queries and package notifications.
See [reflection registration](ReflectionSystem.md#runtime-type-data) for metadata.

After native construction, overwrite restores the prior root flag. Array
insertion publishes the identity to indexes subject to query scope. Eligible
top-level assets then invalidate the package’s ordered export view. The runtime calls virtual
`DObject::PostInitProperties` once before returning the object to its creator
or loading graph values. Loaded and duplicated objects also
receive this hook at allocation; `PostLoad` remains the later graph-completion
notification. The default hook does nothing. The hook may request GC, but must not execute collection or reenter a host safe
point. Construction and its failure cleanup finish before the host services GC.

If the native constructor throws, unwind has ended the object lifetime.
Detach registered children by address before retiring their graphs. Release
any reserved slot, retire its serial and free raw storage once using its
original alignment. If `PostInitProperties` throws, unroot the registered object, mark its
hierarchy as garbage and rethrow. Ordinary handles stop resolving while
garbage. Compatible same-name reconstruction before physical removal can
restore resolution with the same serial. After slot release the old handles
stay invalid. This hook does not register render/physics state or begin play.

## Lifecycle API

The public lifecycle operations are:

- `AddToRoot(DObject*)` and `RemoveFromRoot(DObject*)` set and clear one
  manual root flag on the game thread. Repeated adds require only one removal.
  Templates and retired objects cannot acquire a manual root. Remove manual
  roots before marking any affected object or hierarchy as garbage.
- `TStrongObjectPtr<T>` owns one copyable, collector-visible native strong
  reference to an exact object generation.
- `MarkAsGarbage(DObject*)` requests destruction of one object and immediately makes it logically invalid without physically removing it.
- `MarkObjectHierarchyAsGarbage(DObject*)` iteratively applies the same request to the root and every current structural descendant found through the Outer index.
- `ReleaseClassDefaultObjects()` clears all class-default ownership derived-first before the host's shutdown collection. Shutdown and module unload share the reverse of the class-default construction order. Releasing a batch retires its template hierarchies and leaves physical destruction to GC.
- `ReleaseClassDefaultObjectsForModule(FName)` releases one module's class-default batch and returns false while destruction remains pending.
- `IsValid(...)` rejects garbage and begin-destroyed objects.
- `CollectGarbage(KeepFlags, bPerformFullPurge)` starts a cycle at an owner-established
  safe point. A full collection completes synchronously. A partial collection
  can return with marking or destruction pending. Collector reentry is diagnosed.
- `TryCollectGarbage(KeepFlags, bPerformFullPurge)` refuses collector reentry and returns true
  when a cycle was admitted. Query pending work separately.
- `RequestGarbageCollection(bForcePurge)` is the Engine-free request extension; normal
  Engine callbacks use `DEngine::ForceGarbageCollection()`.
- `DObject::BeginDestroy()`, `IsReadyForFinishDestroy()`, and `FinishDestroy()` define the GC-controlled destruction phases.

`MarkAsGarbage()` resolves the object slot once. The first transition sets
`Garbage`, increments the garbage count and advances the array revision
before withdrawing the export and notifying observers. Repeated requests
have no effect. Generic internal flag setters cannot change `Garbage`.
Detaching a marked slot removes it from the count even during named overwrite.

`ClearGarbage()` can revive a registered object before it becomes unreachable
or starts destruction. Replay can change its Outer, name or transient flag
while it is hidden. The same rules used at construction determine whether
its current identity requires a top-level export. A registration conflict
leaves the object marked. On success, the object becomes live, the count
decreases and the revision advances before package observers run.

Marking leaves the Outer index, allocation and slot binding intact. Registry
queries that include garbage and `GDObjectArray.Resolve(Key)` can inspect the
allocation until detachment. Ordinary slot release advances the serial so an
old key cannot resolve to a later occupant.

There is no public immediate-destruction API. Systems that retire an independent object remove it from their own active data structures and call `MarkAsGarbage()`. Systems whose lifecycle contract owns a complete structural tree use `MarkObjectHierarchyAsGarbage()` instead of relying on sweep to infer descendants. Package failure rollback and deletion, transient World and Level retirement, PIE teardown, duplication rollback, and engine exit follow this rule. [Checked package unloading](../Assets/Packages/AssetResidency.md#checked-unloading)
temporarily clears `Standalone` on selected objects. After reachability analysis
it restores that flag on each survivor before purge.

Hierarchy marking is an explicit system request, not a GC reachability rule or ownership edge. It marks the current Outer tree, including unpublished and already-garbage descendants, using the stable Outer index and sibling back-pointers without allocating temporary storage or recursing. This keeps candidate rollback usable after allocation failure. Invalidation observers must leave the Outer index stable. An object that must outlive a Package, World, PIE session, or other parent must be reparented before that hierarchy is marked; reparenting it afterward cannot reverse its garbage state.

Permanent reflected metadata objects are never swept. This includes intrinsic objects and registered reflected type metadata such as `DClass`, `DStruct`, and `DEnum` instances.

Class defaults and default subobjects remain registered but are templates, not
ordinary live instances. A ready `DClass` reports its default through
`AddReferencedObjects(...)`, so normal GC retains the complete reflected and
Outer-linked template graph. Templates cannot be manually rooted, renamed,
reparented, package-dirtied, saved, duplicated as ordinary graphs, or selected
by ordinary garbage requests. Only the class-default release transaction may
clear ownership and mark the template hierarchy.

## Strong Reference Sources

The mark phase starts from root-set and permanent objects, then follows only these strong edges:

- reflected `TObjectPtr` properties
- `TObjectPtr` elements reached through supported arrays, maps, and nested reflected structs
- native strong owners with a nonzero slot count, including owners of marked allocations
- explicit native strong references reported by `DObject::AddReferencedObjects(...)`
- exact live transaction identities reported by a reachable owner's native record traversal
- the current object's `Child -> Outer` reference
- the ready `DClass -> class default` native ownership edge

When marking clears an eliminable garbage reference, the collector records
the object being traversed once. After traversal and before sweep,
`OnObjectReferencesEliminated()` broadcasts the nonempty batch so consumers
can correct derived state. The span is valid only during the callback.
Protected references that retain garbage do not trigger this event.

`OnObjectsPendingDestruction()` broadcasts borrowed spans after the collector
marks all sweep candidates as garbage. Each candidate is reported exactly once.
Budgeted passes send up to 256 objects per span. All spans precede the first
`BeginDestroy()`. Compatible named reconstruction broadcasts the old object
alone before beginning destruction, without a reachability pass. Consumers
may detach external bindings. They must not retain the span, change
reachability or rely on the order of the objects within the batch.

The base `DObject::AddReferencedObjects(...)` implementation visits the object's
linked member schema. A derived type can call the base implementation and
report additional native references to the same `FReferenceCollector`.

[Reflection linking](ReflectionSystem.md#runtime-type-data) publishes an immutable
schema after the superclass and embedded struct layouts are complete. A class
that contributes no reference operations shares its superclass schema. Otherwise
the parent operations precede the declared fields in one contiguous buffer.

During linking, each property contributes operations through `EmitReferenceInfo`.
The schema owns the buffer. Each record borrows its linked property and stores
a visitor function and the length of its subtree in records, including itself.
Collection calls the stored visitor directly. Array elements follow
their container immediately. Map keys precede values, with the key subtree
length identifying the split. Either side can be empty. A traversal advances
by the whole subtree after visiting a field, so nested operations run only
through their container helpers. Copying an inherited prefix needs no pointer
fixups or per-operation ownership.

Wrapped object pointers, reference-bearing containers and structs with reference operations or
native collectors participate. Raw reflected `DObject*` members are observers.
An unresolved embedded type or missing mutable container helper fails linking.

Collection reads the published schema through property value accessors and
generated container helpers. A fieldless native class can use the nearest
linked ancestor. Visiting an unlinked type with declared fields fails instead
of compiling or repairing metadata during collection.

`FindObjectReferencers` counts edges and identifies their source during the
owner's `AddReferencedObjects` call. The base traversal scopes
`GetReferencingProperty()` to the current top-level member, including fixed
arrays, nested containers and struct callbacks. The collector records each
matching member once and counts every matching edge. Leaving a member restores
the previous context. Direct native references count without a synthetic
property. A custom callback that skips the base traversal contributes only the
references it reports. Package export ownership remains separate from strong
references.

Owned function parameter buffers reuse a separate schema compiled at successful
`DFunction::Link`, covering only local parameter and return fields. Its raw object
slots, including container elements, are strong; weak and soft slots remain
non-owning. Cached struct operations use the current ordinary struct schema and
native collector, so later completion of provisional registration is visible.
The buffer root pass executes cached operations without recompiling properties.
See [Function Reflection](FunctionReflection.md#parameter-storage) for aggregate
lifetime, borrowed-call safe-point restrictions and parameter-specific reference policy.

The collector does not follow:

- the Outer index from `Outer -> Child`
- reflected raw `DObject*` properties
- `TWeakObjectPtr`
- `TSoftObjectPtr`
- arbitrary pointers on the native stack

An untraced `TObjectPtr` borrows the allocation. It neither roots the object
nor clears itself after purge. End the borrow before deletion. Use a weak
pointer for delayed access or an independent strong owner for retention.

`TStrongObjectPtr<T>` stores a single `const DObject*` and pins one allocation
until release or terminal exit. Use `TStrongObjectPtr<DObject>` for an untyped owner.
Construct explicitly from a live pointer or call `Reset(ptr)` on the game thread.
Raw acquisition uses the same live slot lookup as `IsValid(Object)` and
increments that slot only after checking the thread, collection state and
overwrite reservation. A failed reset to a different object releases the
previous owner and leaves the pointer empty. Only the transition from zero
to one pin registers a root candidate. During tracing that transition also
adds the object and its Outer chain to the current worklist. The collector visits its
outgoing references before closing reachability. A release after the root
snapshot can leave the allocation alive until the next collection.

Independent owners may be copied, moved and released across threads,
including after logical retirement. Publish the source with synchronization
and keep it stable during a copy. An existing pin guarantees a positive
count, so worker copies never create a new root. Copies and releases update
the corresponding item without acquiring a directory lock.
Calling `Reset` with the same pointer preserves its pin. A move transfers
the pin. Destruction or `Reset()` releases it.

After `MarkAsGarbage`, weak reads and ordinary key resolution fail immediately.
Strong `Get()`, `IsValid()` and boolean conversion still report the held
allocation. Use `Durin::IsValid(Owner.Get())` before performing live operations
after a callback. The final release permits a later collection to destroy
the object once other protected edges, including undo history, are gone.

Release self-references and child pins in an explicit shutdown or completion
path. Waiting for the pinned object's destructor can keep the entire chain
alive. Replacement retains its final pin through invalidation notifications.

## Collector-Enumerated Transaction Records

DurinEd's [transaction record foundation](../../Editor/Architecture/Transactions/TransactionRecords.md)
uses the same native-reference boundary without adding a new GC root source.
CoreDObject's `FPersistentObjectRef` reports references only when its reachable
owner explicitly traverses the non-reflected record. Ordinary references preserve
exact generations and never resurrect removed objects. CDO/default-subobject
references enumerate their stable root and cached leaf without name lookup in
the collector. Logical resolution outside collection follows the checked
[runtime transaction categories](Transactions.md#coredobject-boundary).

Focused transaction payloads store hard references as deduplicated exact
handles. A record enumerates its target and distinct hard values; weak handles
and soft paths remain outside collector traversal. Evicting the record removes
all of its strong edges. A referenced child still retains its Outer chain by
the ordinary mark rule, while a referenced Outer still does not retain children
or siblings.

The reachable editor `DTransBuffer` also enumerates pending and retained custom
participants, transaction package transitions, and tracked package-revision
state. Redo replacement, eviction, Reset, and
editor shutdown erase the corresponding native storage before its collector
edge disappears; none of these paths installs a transaction-specific manual
root.

`FPropertyValueSnapshot` is a retaining adapter over the shared
retention-neutral payload. Each copy owns `TStrongObjectPtr` references for its
hard object table; transaction records continue to use collector enumeration
instead of adding independent roots.

## Outer Reachability Rules

Outer has UE-style one-way lifetime semantics:

| Situation | Result |
| --- | --- |
| Rooted Outer with an otherwise unreferenced child | The child is collected. |
| Rooted child | The live Outer chain remains reachable. A forcibly marked Outer can be detached. |
| Native strong owner of a child | The child and its entire Outer chain remain allocated, including marked ancestors. |
| Rooted child with an unreferenced sibling | The sibling is collected. |
| Rooted package with a `TObjectPtr` main asset | The explicit asset reference keeps the main asset alive; Outer alone does not retain arbitrary descendants. |

These rules keep structural containment separate from ownership. Systems that require an object to remain alive must store a real strong reference or report an explicit native reference.

## Mark Phase

The game thread records candidate slot indices in a dense vector. A bit in
the owning chunk prevents duplicate entries. Bootstrap registration, permanent
metadata, intrinsic and Standalone flags, manual rooting and the first native
pin can admit a slot. A worker can copy an existing pin or drop the last pin.
It only updates the packed word and never touches the object after decrementing.

Manual rooting, direct internal flag updates and root restoration after a
named overwrite share the same `RootSet` transition. The atomic update reports
which bits changed. Only a newly set root bit registers a candidate and
runs the write barrier on the resolved slot during active or suspended
tracing. Removing the root leaves native pins and the current mark intact.

Root removal, release and detachment leave the index in the vector until
the next collection. The mark pass samples the current occupant and its
packed ownership word once per candidate, including after slot reuse.
It clears stale membership bits and compacts the vector in place. A Standalone
object remains a candidate even when the current keep policy omits that flag.

The collector marks pinned slots directly and walks their Outer chains,
including garbage. During seeding a shared ancestor already marked by a pin
ends that walk. Ordinary roots wait at the front of the candidate vector
until all pin chains are complete. The collector then adds function parameters
and ordinary roots without allocating snapshot arrays. A first pin acquired
later must walk the full chain because an ordinary mark can precede it.

After the previous purge drains, the collector swaps the meaning of two mark
bits. Newly bound slots have neither bit. Marking replaces the old bit and
exposes only the current one as `Reachable`. This avoids a dedicated pass to
clear marks while preserving post-reachability queries.

Normal game and editor collections seed roots from the index. Other keep flags
require a fallback scan. Gather still visits the slots to select destruction
candidates.

Root indices and newly registered objects supply their slots directly.
A registered reference supplies its internal index. For an Outer edge the
collector uses the child's cached Outer index and compares the occupant to
the Outer pointer before following it. Native hosts can lack a slot.
Only queued work carries a binding version across callbacks or slices.

Draining the worklist follows live Outers and calls `AddReferencedObjects`
to traverse class schemas and explicit native references. References
from a pinned object still use ordinary elimination rules.

The marker never queries direct children. Both ordinary reference graphs and deep Outer chains are therefore processed without recursive calls or native stack growth.

Ordinary roots exclude garbage. The collector clears each eliminable edge
to an explicitly marked object during traversal. Reflected accessors and
native collectors must write changes back to the owning slot. Reference-bearing
arrays require mutable element traversal and maps require mutable value traversal.
Map keys stay const. When a struct key loses a reference, copy that key and
remove its entry after traversal so the remaining keys keep valid hashes.
A protected history edge retains
the target without preserving unrelated ordinary edges, regardless of
traversal order. See [Transactions](Transactions.md#coredobject-boundary).

## Sweep And Destruction

Sweep selects unreachable non-permanent objects. A reachable child retains
its ordinary Outer chain. A forcibly marked Outer can still be removed
and its surviving children detached.

Every selected object is first marked as garbage. GC then advances it through these phases:

1. Set `BeginDestroyed` and call `BeginDestroy()` exactly once.
2. Keep the object registered while `IsReadyForFinishDestroy()` returns false.
3. Call `FinishDestroy()` exactly once after readiness is reported.
4. Wait for the entire batch to finish, then detach all slots and invalidate their keys.
5. Run virtual destructors on the game thread and complete all storage releases.

Garbage marking removes visible package exports. The finalizer checks the
Begin and Finish flags. It never polls readiness again after Finish may have
released the resources used by that query. The object array detaches the
indexes and releases every slot before the first native destructor. A slot can
already contain a new object when the prior occupant is destroyed. A fresh allocation
uses virtual deletion. Overwritten storage uses virtual destruction followed
by deallocation with the original alignment, even after repeated replacement
by a base class.

Named overwrite uses the same Begin and Finish transitions but waits for
readiness synchronously. It removes any still-live export, detaches the
indexes and destroys the old object while reserving its slot, serial and
storage. Children keep their Outer address across successful reconstruction.
Incremental GC retains its [bounded retry policy](#pending-destruction).

Gather walks the Outer chain iteratively to put parents before their
independently selected children. BeginDestroy follows this order. Physical
deletion reverses it so children leave the index before their Outer.

A forcibly garbage Outer can still have reachable children. Each purge step
moves the last remaining child in the Outer index or releases the empty
Outer's slot. The collector chooses an available name in the transient
package and calls `LowLevelRename` while the old Outer is still indexed.
The child retains its key and the move leaves package dirty state intact.
The next step reads current membership from the index. No child snapshot
or iterator survives a rename callback or a slice boundary, so a child
reparented elsewhere between steps stays with its new Outer.

## Pointer And Handle Semantics

Non-null raw inputs to registry membership, `IsValid`, root operations,
destruction requests and key capture require readable object storage.
An object under construction can be readable before registration. A lookup
by a freed address could match an unrelated object after address reuse.
Capture `FObjectKey` while the intended object is registered, before a
collection, callback or queued operation can invalidate the borrow.
Resolve it at use. For lifetime diagnostics and retained garbage,
`GDObjectArray.Resolve(Key)` checks the exact registered generation even
after garbage marking. Its result carries no ownership.

`FObjectPtr` stores a direct local `DObject*`. Reading `TObjectPtr<T>`
requires no registry lookup, lock or generation check. Only use `IsValid()`
while the allocation is live. `FWeakObjectPtr` and `TWeakObjectPtr` store
object-key identity. `FObjectKey`/`TObjectKey<T>` are
non-owning eight-byte process-local identity values for comparison, ordering and
hashing. Capture from a pointer and explicit `ResolveObjectPtr()` run on the game
thread; resolution rejects pending destruction. Null and stale identities remain
distinct, and equality/hash/order never resolve a pointer. Independent copies
may be compared or hashed on workers; concurrent mutation of one value is not
supported. Typed wrappers adjust base pointers when the type is complete.
Conversions with only a forward declaration require a zero-offset `DObject` base.

Keys retain slot/generation identity after destruction and never redirect to a
replacement graph. The object array remains the sole slot authority. Existing
32-bit generation wrap skips zero; an ancient identity can alias after
2^32-1 reuses of the same slot. Keys and weak identities must not be persisted
as asset/package identities. In-memory weak snapshots preserve stale identity
without rooting targets. Use `FWeakObjectPtr(Key)` explicitly for deferred access
and `TStrongObjectPtr<DObject>(Key.ResolveObjectPtr())` only when independent retention is intended.

- Reflected `TObjectPtr` fields are GC strong references.
- Raw `DObject*` fields are not automatically traversed and must not be retained across collection unless another strong reference guarantees lifetime.
- `TWeakObjectPtr` is non-owning and becomes invalid as soon as its target is pending kill.
- `TSoftObjectPtr` retains an exact authored `FSoftObjectPath` plus an epoch-qualified weak loaded-object cache. It never keeps the target alive; collection invalidates the weak handle, while unload, identity mutation, catalog changes, and runtime shutdown invalidate populated caches globally without changing authored identity.
- Workers may carry independent weak handles and strong owners. Resolve weak handles, acquire from raw pointers and access object state on the game thread.

Reflected `TWeakObjectPtr<T>` can be persistent or transient, including
fixed arrays, Array values, Map values, and nested Structs.
GC schema compilation deliberately ignores every such leaf, so neither direct
nor container values retain a target. Property snapshots copy the generation
handle without rooting its target. Weak Map keys are prohibited. `TSoftObjectPtr`
serializes or snapshots only its authored path identity; its weak cache and
cache epoch are runtime-only. Its observable states are `Null`, `Pending`,
`Valid`, and `Stale`, and `Get()` never initiates lookup or loading.

Render commands may borrow textures only under the ordered retirement
rules in [Material System](../Rendering/Materials/MaterialSystem.md).
A strong owner protects allocation lifetime. It does not synchronize object state.

## Automatic Collection

The engine checks the garbage-collection scheduler after end-of-frame render synchronization. Collection may be triggered by:

- elapsed collection interval
- pending-kill object pressure
- live-object growth pressure

The elapsed interval starts at `IntervalSeconds`. A collection with no sweep candidates backs it off by `IntervalBackoffMultiplier`, capped by `MaxIntervalSeconds`; finding any candidate restores the base interval. The cap is the correctness fallback for garbage created only by removing a strong reference, because reference removal alone does not otherwise trigger collection. Pending-kill and object-growth pressure continue to trigger during backoff. Pending-kill pressure discounts garbage allocations retained at the last collection so the same history entries cannot trigger a sweep every frame.

`DEngine::ForceGarbageCollection(bForcePurge)` records a request. The Core-only
extension is `RequestGarbageCollection(bForcePurge)`. Requests share one process-wide
slot; full-purge intent is sticky until a full collection services it. Requests
express explicit cleanup policy. Package loads and streamable-handle release,
destruction or cancellation leave scheduling to the host. Failed loads mark
incomplete objects as garbage and withdraw failed package registrations.
The scheduler accounts for that garbage through normal pending-kill pressure.
Explicit asset deletion may request a collection. Checked package unloading
runs collection synchronously.
Requests never carry KeepFlags. Execution takes explicit `EObjectFlags KeepFlags` and
`bool bPerformFullPurge = true`, matching the UE argument shape. Tools and tests
choose their retention policy explicitly; the Engine uses Standalone in editor
mode and NoFlags otherwise. Loading a package adds no permanent root.
References retain their target exports, and each export retains its Outer.

`TryCollectGarbage(KeepFlags, bPerformFullPurge)` returns false on collector reentry.
It does not detect arbitrary business-stack safety. Both collection entries
consume only serviced request intent before running lifecycle callbacks; requests
created by those callbacks survive. Partial collection preserves a pending full
request. Purge-only work never consumes a request or selects allocations made
after the mark closed.

`DEngine::ConditionalCollectGarbage()` owns frame-end policy, including frames
without a World. Each Engine records its last checked frame even if no collection
was needed. Core independently records the actual collection serial, frame, time,
and resulting object count. Explicit collection changes Core telemetry, not the
Engine's checked frame. Engine also consults the actual frame to avoid redundant
collection across replacement hosts in one frame. Refused collector reentry does
not consume a check. Hosts advance `GFrameCounter` for each admitted frame.

Engine reads `CoreDObject.GC` when it initializes the scheduler. Its `FGarbageCollectionSettings`
and `ConfigureAutomaticGarbageCollection` control automatic triggers, adaptive
intervals and pressure thresholds. Engine observes completed collections before
evaluating this policy and chooses when to start or resume work.

CoreDObject owns execution. On the object thread,
`ConfigureGarbageCollection(FGarbageCollectionOptions)` replaces the complete
configuration for future cycles and returns the previous options. Negative
time limits become zero. Each cycle takes one snapshot after draining prior
work and before seeding roots. That snapshot governs all mark slices, parallel
tracing and gather, the gather budget and incremental BeginDestroy. Changes
between frames or from lifecycle callbacks apply to the next cycle. Standalone
tools can configure execution without an Engine scheduler.

### Incremental Reachability

Core defaults to synchronous marking. A positive `ReachabilityTimeLimit` in
seconds enables incremental marking for partial collections. The game and
editor templates enable `CoreDObject.GC.AllowIncrementalReachability`. When
enabled, Engine uses `IncrementalReachabilityTimeLimit` with a default of
0.005 seconds. Otherwise it supplies zero.

An incremental cycle takes one root snapshot. It retains its worklist and
marks across frames. `IsGarbageCollecting()` is false between slices while
`IsIncrementalReachabilityAnalysisPending()` remains true. Engine schedules
one marking slice per frame across hosts, even if automatic triggers are
disabled after the cycle starts. A full request takes precedence at the next
safe point. Standalone hosts resume with
`PerformIncrementalReachabilityAnalysis()` using the captured budget.
`FinalizeIncrementalReachabilityAnalysis()` explicitly finishes marking and
starts the purge without changing the next cycle's configuration.
Starting another collection completes any previous mark and purge first.
Checked package unload runs its post-reachability callback synchronously.

Publish graph changes on the game thread. During a pending mark, constructing,
copying or assigning an `FObjectPtr` or `TObjectPtr` marks and queues the target.
The collector traces its outgoing edges before sweep, even if the owner has
already been visited. New allocations, Outer changes, manual roots, retention
flags and first native pins also participate. Dropping a reference can leave
the old target alive until the next cycle. Suspended work identifies a slot and its
current binding version. Detachment advances that version even when named
overwrite preserves the address and public key. Queues skip stale entries on
consumption, so replacement does not search pending work or inherit a prior
owner's elimination notification.

For native storage, call `MarkAsReachable()` on each newly published target
when a write bypasses the pointer wrapper. This includes moving or swapping
whole containers without element assignments. Mutable native owners such as
the transaction buffer can call `Collector.RequestFinalReferenceScan()` in
`AddReferencedObjects` to have the collector revisit them at closure. A
revisited owner remembers whether it has already queued an elimination
notification. Multiple clears across slices produce one notification per
binding. Live function parameter frames are checked again as well. Worker copies of borrowed
pointers cannot publish graph changes or extend lifetime.

Each slice consumes at least one queued entry or parallel batch when work
is available, even if root seeding used the budget. Once the queues drain,
a resumed slice rechecks live parameter frames and only those native owners
registered before the slice began. Newly discovered targets use the same
queues and remaining budget. If the slice yields, the collector reviews
native writes again when the queues next drain. Synchronous finalization follows the
same steps without a time limit.

Root seeding, individual callbacks, parallel batches and final native scans
can exceed the budget. Gather and destruction have their own budget.
When marking closes, `FGarbageCollectionStats` advances
`CollectionSerial` and records `CollectionFrame`. After any immediate purge work,
Core records `CollectionTime` and `ObjectCountAfterCollection`. Later purge
steps leave these four fields unchanged.

### Pending Destruction

Core follows UE 5.8 with `AllowIncrementalGather` disabled by default,
`IncrementalGatherTimeLimit` set to zero and `IncrementalBeginDestroyEnabled`
enabled. The game and editor templates enable incremental gather under
`CoreDObject.GC`. A full purge or disabling incremental BeginDestroy forces
synchronous gather and BeginDestroy.

With both incremental settings enabled, a partial collection defers gather
until the next purge step. Closing the mark immediately excludes unreachable
objects from normal weak resolution, new strong pins, rooting, reparenting,
reconstruction and package export queries. They cannot be restored with
`ClearGarbage()`. The allocation remains registered for lifecycle inspection.
The explicit garbage counter and invalidation notifications advance as the
collector retires each object. Code must release borrowed pointers at the
safe point even if BeginDestroy has not run yet.

Mark closure advances the object array’s reachability epoch. A package with
a cached export view can remove unreachable entries in name order on its
first query during gather or unhash. Later retirement callbacks reuse that
view. Retirement invalidates an older view before any object can detach.
A replacement with the same name has its own identity and remains visible.

The collector captures the slot high-water mark once and resumes by slot
index. It derives `Unreachable` from the closed mark until it has stored the
flag on every candidate. Allocations made during gather receive the current
mark, including reuse of a slot below the high-water mark. They remain
eligible for the next cycle. Gather also suspends while ordering deep Outer
chains. All candidates are retired before the pending-destruction broadcast.
All pending-destruction notifications complete before GC routes BeginDestroy.
Objects that already began destruction during shutdown skip that callback.
Readiness polling starts only after the entire batch has begun destruction.
Unready objects rotate to the back of the queue. A limited slice retries
only entries that were waiting when it started, at most once each. Synchronous
purge yields between retry passes until all objects are ready. The collector
retains every allocation until the last FinishDestroy completes and detaches
all slots before running the first destructor.

`IsIncrementalUnhashPending()` covers gather through BeginDestroy.
After marking closes, `UnhashUnreachableObjects(false)` completes those phases
without waiting for readiness or running destructors. A host holding a render
gate can use this boundary to ensure release commands are queued before opening
the gate. The time-limited variant returns true while unhash work remains.
`IsIncrementalPurgePending()` also covers waiting, FinishDestroy, slot detachment,
native destruction and storage release.
Engine advances at most one scheduled GC step per frame across hosts, including
when automatic triggers are disabled. `IncrementalPurgeGarbage(true, TimeLimit)`
shares a 0.002 second default budget across the phases. Discovery and
retirement share the smaller of the slice budget and any positive gather
limit. Later phases use the remaining slice time. A zero purge budget still
permits progress. Individual callbacks and the pending-destruction broadcast can
exceed a slice budget.

During gather, `CandidateObjectCount` and `RetainedGarbageCount` accumulate
destruction candidates and garbage retained by live references, respectively.
Use the pending queries to detect completion. After physical deletion, the GC
log reports total active time and the longest slice for each phase, excluding
time between frames.

#### Parallel reachability

Marking samples `CoreDObject.GC.AllowParallelGC` at cycle start. With a live
scheduler and at least 128 queued objects, the game thread participates in
`Tasks::ParallelFor` alongside workers. The scheduler distributes blocks of 32
objects. Each dispatch processes up to 512 objects in a budgeted slice or
4,096 during an unbounded drain. Smaller queues and exit purge run serially.

Serial marking and parallel blocks share one reference collector. It follows
live Outers, marks ordinary references and clears garbage references unless
the caller disabled elimination. The slot tests garbage and reachability
from the same atomic word. Garbage takes precedence for eliminable edges,
even when a native pin has already marked the target. The first thread
to set the current mark queues the target locally. The atomic update
preserves pin counts and unrelated flags. The game thread joins all blocks
and merges their queues before checking the time budget. A large object or
a slow block can exceed the remaining budget. No task spans frames.

Member schema compilation inherits the superclass traversal restriction and
propagates it through nested structs, arrays and map values. Native struct
collectors and reference-bearing map keys require a game-thread walk. The
collector must discard an eliminated key before tracing its mapped value.

Workers check the published schema flag and the instance's exact native type.
Only types inheriting `DObject::AddReferencedObjects` qualify. An absent schema
or a custom object callback defers the object to the game thread. Reflected
object reads and container traversal must be safe on independent instances
while the game thread freezes the graph.
Workers record each slot to clear by property, container and fixed-array
index. After all workers join, the game thread clears those slots through
their property writers before any callback or slice boundary can invalidate
the borrowed storage. Clearing several slots reports their owner once and
requires no second traversal. The temporary storage scales with the number
of slots cleared in a dispatch. Only unvisited owners requiring game-thread
traversal and newly discovered targets can remain queued across slices.
Each block compacts unvisited handles into its own input range. After the
join, the game thread collects these handles into one serial queue and drains
it before dispatching more parallel work.

#### Parallel gather and storage release

`CoreDObject.GC.AllowParallelGC` defaults to true. It controls both marking and
gather. Each scan window covers up to 8,192 slots and fits within one chunk.
Gather resolves the chunk once and shares a read-only span of `FDObjectItem`
records with the workers. A full window spans 192 KiB on 64-bit hosts and
does not read the index array or root candidate bitmap. With a running scheduler
and at least 32 words, `Tasks::ParallelFor` reads the slots and writes one
disjoint mask and retained count per 64 slots. The game thread joins the
window before returning to the host. Smaller windows, terminal exit and
hosts without workers use the serial path. The budget can be exceeded by a
single window or its join.

The game thread sums retained counts at the join. Only the 128 candidate
masks (1 KiB) persist across slices. The slot cursor selects the current
mask and stays on it until the last candidate's Outer chain is ordered.
The first visit sets the slot's unreachable flag. A shared ancestor can
therefore enter the output only once, even across scan windows.

Ordering follows validated Outer links and reverses each chain in place.
The collector checks the budget between batches of up to 64 ordering steps.
Long reversals swap up to 64 pairs at a time and resume from both ends of
the unfinished range. No separate chain stack is needed. The same array
drives notification, BeginDestroy, the first readiness pass, detachment and
destruction. Only unready objects enter the retry queue.

As in UE 5.8's `FObjectPurge::DestroyObjects`, the game thread releases every
index in the batch before invoking the first destructor. Each deletion step
runs the native destructor and releases its storage synchronously. A timed
purge may yield between objects.

`IncrementalPurgeGarbage(false)` drains existing candidates fully and waits for
readiness. `CollectGarbage(KeepFlags, true)` also drains all candidates discovered
by its new scan. A new scan always finishes an older pending purge first; Engine
normally advances the pending purge instead of starting another scan. A full-purge
request instead drains the previous cycle and runs a full collection at that same
safe point. Full drains
require readiness to progress independently of the blocked caller. A caller-owned
fence must be released before entering a full drain. During process exit the
render and RHI executors stay alive for object-owned fences. Finish all worker
operations on strong owners before object shutdown. The exit flag cannot
protect an operation that has already read the object address. After class
defaults are released, terminal exit closes acquisition and clears
all native pins. From then on, outstanding owners may only be reset or destroyed.
Release skips the stored address, which may already be freed. A full collection
drains object destruction, then a second scan collects newly retired objects.
Module-default release remains a nonblocking
readiness operation that can return false for a later retry.

Only the game thread may enter the collector, and recursive entry is forbidden. Incremental purge
only advances destruction after reachability has been determined.

## Safe-Point And Lifetime Contract

Business callbacks (construction, initialization, registration, serialization,
transaction replay, reflection, World, toolkit and material notifications) may
request GC. They must not start or advance collection, pump another host
frame or invoke `ConditionalCollectGarbage`. Operations and exception compensation
must finish, including native destructors and borrowed views, before the owner
services requests. Operation exit does not collect. No business deferral counter
or automatic refusal guarantee exists.

Synchronous collection remains a caller-owned boundary: normal frame end after
render synchronization, shutdown after consumer detachment, offline maintenance,
explicit package unload/removal, and standalone test hosts. Package unload/removal
and module-default drains are themselves collecting operations; callers must not
invoke them from callbacks with borrowed object storage. Initial default-building
failure cleanup marks objects and requests collection instead of collecting from
inside registration. GC callbacks can request a later pass; recursive Try returns
false and recursive Collect fails before consuming that request.

Objects retained across these boundaries require collector-visible ownership:
reflected references, `AddReferencedObjects`, or native strong handles. A raw
pointer, Outer relationship, borrowed parameter buffer, query view or operation
stack is not ownership. Subsystem collections and transaction history continue
reporting their references; editor sessions retain their existing strong owners.
Material query contexts own snapshots of keys, not the referenced objects; consume
borrowed results before collection and resolve retained keys again afterwards.

Logical retirement is independent of physical storage lifetime. Explicit garbage
marking is not overridden by a strong handle. After callbacks, retain existing
state/validity checks, frozen iteration sets, weak-handle resolution and deferred
host teardown. World, transaction and editor admission guards remain responsible
for business reentry; they are not GC locks. Game-thread checks, collector
non-reentrancy and finish-destroy readiness remain enforced. Durin does not emulate
UE's concurrent GC lock or AutoRTFM transaction machinery.

## Required Invariants

- `OuterPrivate` and the Outer index must always agree.
- The Outer hierarchy must remain acyclic.
- The Outer index must never act as ownership or a GC strong reference.
- Normal Outer queries must filter garbage; lifecycle internals may include it explicitly.
- A native pin retains its complete Outer chain. Ordinary traversal stops at a marked Outer.
- Marking and hierarchy destruction must remain iterative for deep chains.
- `MarkAsGarbage()` may notify invalidation observers. It must leave the slot and Outer index intact.
- `MarkObjectHierarchyAsGarbage()` must use the Outer index iteratively and mark only the tree that exists when the request is made.
- Objects crossing a hierarchy lifetime boundary must be explicitly reparented before the old hierarchy is marked.
- `BeginDestroy()` and `FinishDestroy()` must each run at most once.
- Only GC may invoke the private physical finalizer, and only after Finish has completed.

## Validation

Lifecycle and GC changes must cover:

- registration, rename, reparent, detachment, garbage filtering, and physical removal in the Outer index
- rooted Outer collecting an unreferenced child
- rooted child retaining the complete Outer chain
- rooted child not retaining a sibling
- reflected `TObjectPtr`, supported containers, and explicit native strong references
- copied, moved, reset, stale, and explicitly garbage `TStrongObjectPtr` references
- idempotent repeated `AddToRoot` followed by one `RemoveFromRoot`
- rejection of garbage marking while manually rooted and of overwrite while pinned
- logical invalidation before physical removal
- hierarchy-wide logical invalidation and explicit reparent escape
- package unload, World retirement, PIE stop, and engine exit using hierarchy requests
- delayed finish readiness across purge passes without repeated callbacks
- immediate weak invalidation, export hiding and same-name allocation during gather
- suspended Outer ordering, whole-batch finish and child-first physical deletion
- registry and Outer-index visibility between `MarkAsGarbage()` and physical removal
- automatic GC physically removing an already marked hierarchy
- deep Outer chains without recursive stack growth
- key invalidation and slot reuse before native destruction
- configuration changes during marking that first affect the next cycle
- parallel tracing of shared targets, incremental writes, elimination and serial parity
- parallel gather across slot windows and synchronous deallocation in the destructor step

CoreObjectTests validates collector execution and pending destruction independently.
EngineGarbageCollectionTests exercises the Engine Force/Conditional entries,
including request admission, private scheduling policy, automatic pressure, and frame accounting.
Run them through the repository build driver:

```powershell
.\DevTool.bat test CoreObjectTests
.\DevTool.bat test EngineGarbageCollectionTests
```

For changes that affect runtime behavior or public lifecycle contracts, also build the complete registered profile:

```powershell
.\DevTool.bat build all --color never
```

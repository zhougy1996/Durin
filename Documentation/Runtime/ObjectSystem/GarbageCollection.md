# Garbage Collection

Summary: Define managed-object reachability, collection, rooting, and destruction contracts.

Modules: CoreDObject, Engine, Launch

Last reviewed: 2026-12-23

Durin uses a synchronous, stop-the-world, non-moving mark-sweep collector for `DObject` instances. Collection runs on the game thread and does not scan the native stack. Object hierarchy and object lifetime are related in one direction only: a reachable child keeps its Outer chain alive, while a reachable Outer does not keep its children alive.

## Object Registry And Outer Index

`GDObjectArray` is the runtime object registry. It contains:

- index-and-generation identities for weak pointers and keys. Slot addresses may move on growth
- a dense array of live objects used for traversal
- a non-owning `Outer -> Direct Children` query index
- a non-owning hash index of objects by exact `(Outer, FName)`
- a non-owning index of instances by exact reflected class
- the current count of objects marked as garbage

Each `DObject` starts with an invalid private `InternalIndex`. Registration
binds it to a slot. Membership and key capture check the index bounds and
verify that the slot points back to the object. Each `FDObjectItem` owns
its serial number and one lock-free atomic `uint64`. Internal flags occupy the
high 32 bits and the native strong-reference count occupies the low 32 bits.
Clearing the previous reachability mark samples the pin count in the same
atomic operation. Flag updates preserve concurrent increments and releases.

`FChunkedFixedDObjectArray` allocates 65,536 items per chunk on demand.
The fixed directory spans the 32-bit index space, with the maximum index
reserved for unregistered objects. The game thread initializes each chunk
before publishing the new element count with release ordering. Readers
acquire that count before indexing. Existing chunks remain at fixed addresses.
The published count covers slot storage, including free slots. Object
registration, key resolution and reuse remain game-thread operations.
Swapping entries in dense, class or Outer buckets changes only their bucket
positions. Keys and counts stay with the original slots.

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
object's index before native destruction. Internal flags read as `None` in
native constructors and destructors. Mutations require a registered object.
Successful overwrite rebinds the reserved slot without changing its serial
and restores only `RootSet` before export registration and post-initialization. Final removal or a failed native overwrite advances the
serial before the slot becomes reusable. A failure after registration follows
normal garbage retirement.

`DObject::OuterPrivate` is the only source of truth for the hierarchy. Registration, `SetOuterPrivate(...)`, detachment, and physical removal update the Outer index in the same operation. Root packages are indexed under `nullptr`, and reparenting rejects any change that would create an Outer cycle.

`GetTransientPackage()` supplies the process-wide rooted package `/Engine/Transient`. Its children use normal GC ownership. It has no asset exports or package dirty checkpoints. Omitting the Outer in `NewObject<T>()` selects this package. Only a root `DPackage` with an explicit name accepts a null construction Outer. Callers creating independent temporary objects omit the Outer or pass the transient package. Passing `NAME_None` requests an available class-based name before the native constructor runs. Use an explicit name for intentional same-name reconstruction. Typed callers use `NewObject<T>(Outer, Name, Flags)`. Native construction that propagates a special purpose supplies it after the flags.

Ordinary objects with a non-null Outer and an explicit name occupy that name under their Outer while registered, including transient objects and objects marked as garbage. A rename, reparent or physical removal releases the old name. Construction, rename and reparent use the same occupancy lookup for these objects. A native strong owner blocks overwrite before any destruction notification. An unpinned compatible occupant, including retained garbage, completes native destruction and is reconstructed at its original address and object-array slot. The slot keeps its serial number. Incompatible classes cause a construction fault. An asset package’s top-level asset list tracks visible exports, so unregistering an export alone does not free its name. Prepared packages use their own Outer for their children.

`FindObjectWithOuter(Outer, Name, Scope)` probes the name index and returns
the first matching object visible in that scope. Lookups compare the full
`FName`, including its numeric suffix, without converting to strings. Rename,
reparent and package publication rekey the existing index entry. Detaching
an object for overwrite or destruction removes only that object's entry.
Scoped lookup applies the same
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
`IncludeUnpublished` also exposes retiring objects until physical removal.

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
private graphs. Visibility changes never redirect an object key to another generation. The array revision changes on registration,
removal, reparenting, and garbage marking so prepared operations can reject stale
membership.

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
packages, excluding private and garbage graphs. `GetAssetPackageRevision` changes
when live membership, identity or eligibility changes, including garbage marking
before physical destruction. AssetRegistry consumes this owner-thread revision to
publish value-only discovery metadata and lifecycle changes; CoreDObject has no
AssetRegistry dependency or second package owner.

A pair with null `Current` adds a new package. Prepare reserves its path without
making it visible through `FindPackage`; ordinary creation cannot claim that
reservation. Abort releases it. The nonthrowing commit publishes new and replaced
packages together. Graph application has no persistence callback; higher-level
owners request ordinary saving after the live graph is applied.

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
top-level assets then join the package export list. The runtime calls virtual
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

- `AddToRoot(DObject*)` and `RemoveFromRoot(DObject*)` idempotently set and clear
  one UE-style manual root flag; repeated adds do not create independently owned
  root references. Remove manual roots before marking any affected object or hierarchy. Adding a root to a retired object has no effect.
- `TStrongObjectPtr<T>` owns one copyable, collector-visible native strong
  reference to an exact object generation.
- `MarkAsGarbage(DObject*)` requests destruction of one object and immediately makes it logically invalid without physically removing it.
- `MarkObjectHierarchyAsGarbage(DObject*)` iteratively applies the same request to the root and every current structural descendant found through the Outer index.
- `ReleaseClassDefaultObjects()` clears all class-default ownership derived-first before the host's shutdown collection.
- `ReleaseClassDefaultObjectsForModule(FName)` releases one module's class-default batch and returns false while destruction remains pending.
- `IsValid(...)` rejects garbage and begin-destroyed objects.
- `CollectGarbage(KeepFlags, bPerformFullPurge)` synchronously performs mark-sweep at an owner-established
  safe point. Collector reentry is diagnosed; arbitrary business-stack safety is
  a caller precondition, not dynamically detected.
- `TryCollectGarbage(KeepFlags, bPerformFullPurge)` refuses collector reentry and returns true
  after execution; only partial collection can leave pending destruction.
- `RequestGarbageCollection(bForcePurge)` is the Engine-free request extension; normal
  Engine callbacks use `DEngine::ForceGarbageCollection()`.
- `DObject::BeginDestroy()`, `IsReadyForFinishDestroy()`, and `FinishDestroy()` define the GC-controlled destruction phases.

`MarkAsGarbage()` sets the garbage state, updates the garbage count, withdraws visible exports and notifies invalidation observers. It does not invoke lifecycle callbacks, unregister the object, alter the Outer index, run a destructor, or release memory. The object therefore remains discoverable through registry APIs that explicitly include garbage, and `GDObjectArray.Resolve(Key)` can inspect the allocation until physical removal. Physical removal invalidates the slot generation so an old key cannot resolve to a later object that reuses the slot.

There is no public immediate-destruction API. Systems that retire an independent object remove it from their own active data structures and call `MarkAsGarbage()`. Systems whose lifecycle contract owns a complete structural tree use `MarkObjectHierarchyAsGarbage()` instead of relying on sweep to infer descendants. Package failure rollback and deletion, transient World and Level retirement, PIE teardown, duplication rollback, and engine exit follow this rule. Ordinary Package unload is different: it temporarily clears the Package's `Standalone` residency and lets reachability decide whether the graph can be collected, restoring residency when a live strong reference prevents unload.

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

`OnObjectsPendingDestruction()` broadcasts a borrowed span once after
the collector marks all sweep candidates as garbage and before the first
`BeginDestroy()`. Compatible named reconstruction broadcasts the old object
alone before beginning destruction, without a reachability pass. Consumers
may detach external bindings. They must not retain the span, change
reachability or rely on the order of the objects within the batch.

The base `DObject::AddReferencedObjects(...)` implementation executes the object's precompiled GC reference schema through `ForEachObjectReference(...)`. A derived type may override it, call the base implementation, and pass additional native object references to `FReferenceCollector`.

`ConstructDClass(...)` and `ConstructDStruct(...)` assemble immutable typed reference schemas after attaching all generated properties. Schemas contain only strong-reference operations: wrapped object pointers, reference-bearing arrays and maps, and nested structs whose own schemas contain references. Raw reflected `DObject*` properties and all non-reference properties emit no operation. Struct schemas are relative to a struct value and are reused from object fields and container elements; class schemas reuse the superclass operations before appending directly declared properties. If generated registration exposed provisional superclass metadata before its properties were finalized, superclass finalization rebuilds already assembled descendant schemas so the flattened inherited operations remain complete.

Schema execution continues to use property value accessors and generated container helpers. A reference-bearing container without its required helper, or a struct property without resolved `DStruct` metadata, fails during schema assembly instead of being silently omitted during collection. Reflection layouts are immutable after construction; the current system does not invalidate or rebuild schemas at runtime.

Owned function parameter buffers reuse a separate schema compiled at successful
`DFunction::Link`, covering only local parameter and return fields. Its raw object
slots, including container elements, are strong; weak and soft slots remain
non-owning. Cached struct operations use the current ordinary struct schema and
native collector, so later completion of provisional registration is visible.
The buffer root pass executes cached operations without compiling property trees.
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
`DObject::AddRef` and `ReleaseRef` adjust the slot count via `InternalIndex`.
New raw acquisitions fail for retired objects, overwrite reservations, workers,
and collection outside active tracing. The first pin during tracing adds the
object and its Outer chain to the current worklist. The collector visits its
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

`CollectGarbage(KeepFlags, bPerformFullPurge)` clears transient `Reachable`
flags while scanning the registered objects for positive slot counts.
The marker sets `Reachable` on enqueue so shared paths enter the worklist
once. After clearing the old marks it expands these pins through all their
Outers, including garbage. It then adds function parameters, live manual
roots, permanent objects, KeepFlags matches and package residency.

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
4. Invoke the private GC-only `DestroyObject()` finalizer.

Garbage marking removes visible package exports. The finalizer checks the
Begin and Finish flags. It never polls readiness again after Finish may have
released the resources used by that query. The object array detaches the
indexes and releases the slot before native destruction. A fresh allocation
uses virtual deletion. Overwritten storage uses virtual destruction followed
by deallocation with the original alignment, even after repeated replacement
by a base class.

Named overwrite uses the same Begin and Finish transitions but waits for
readiness synchronously. It removes any still-live export, detaches the
indexes and destroys the old object while reserving its slot, serial and
storage. Children keep their Outer address across successful reconstruction.
Incremental GC retains its [bounded retry policy](#pending-destruction).

The Outer index is used only to order independently selected candidates so children are physically removed before their Outer. If a forcibly garbage Outer has a reachable child, GC chooses an available name in the transient package and calls `LowLevelRename` while the old Outer is still indexed. The child retains its key and the move leaves package dirty state intact. This preserves the rule that hierarchy is not ownership.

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

Reflected `TWeakObjectPtr<T>` is supported only as explicit `Transient` runtime
state, including fixed arrays, Array values, Map values, and nested Structs.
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
express explicit cleanup policy. Successful
package loading and streamable-handle release, destruction or cancellation do
not request GC; unowned objects remain eligible for a later policy-driven pass,
as in UE 5.8's `StreamableManager.cpp`. Failed-graph rollback and explicit asset
deletion may request collection after retiring their objects. Checked package
unloading still establishes a synchronous collection boundary.
Requests never carry KeepFlags. Execution takes explicit `EObjectFlags KeepFlags` and
`bool bPerformFullPurge = true`, matching the UE argument shape. Tools and tests
choose their retention policy explicitly; the Engine uses Standalone in editor
mode and NoFlags otherwise. Explicit asset-package residency is a native root
independent of KeepFlags, and explicit garbage marking still overrides it.

`TryCollectGarbage(KeepFlags, bPerformFullPurge)` returns false on collector reentry.
It does not detect arbitrary business-stack safety. Both synchronous entries
consume only serviced request intent before running lifecycle callbacks; requests
created by those callbacks survive. Partial collection preserves a pending full
request. Purge-only work never consumes a request or scans newly allocated objects.

`DEngine::ConditionalCollectGarbage()` owns frame-end policy, including frames
without a World. Each Engine records its last checked frame even if no collection
was needed. Core independently records the actual collection serial, frame, time,
and resulting object count. Explicit collection changes Core telemetry, not the
Engine's checked frame. Engine also consults the actual frame to avoid redundant
collection across replacement hosts in one frame. Refused collector reentry does
not consume a check. Hosts advance `GFrameCounter` for each admitted frame.

Scheduling settings, adaptive intervals, pressure thresholds, and trigger logging
belong to Engine. `Engine/GarbageCollectionSettings.h` provides configuration;
policy types and evaluation live in Engine's private implementation. Engine reads
the existing `CoreDObject.GC` configuration key for compatibility. Core exposes
only collection telemetry and an internal full-request query; it does not call
Engine or own wall-clock scheduling. Engine observes completed collections before
policy evaluation. Standalone tools need no Engine scheduler or running loop.

### Pending Destruction

Reachability and BeginDestroy remain synchronous. A partial collection enqueues
unreachable objects and makes one bounded destruction pass. Later frames call
`IncrementalPurgeGarbage(true, TimeLimit)` even with automatic collection disabled.
The budget is cooperative between callbacks, not a deadline imposed on callbacks.
Objects waiting on readiness are retried without repeating BeginDestroy or
FinishDestroy. `IsIncrementalPurgePending()` describes outstanding destruction,
not whether another reachability pass was requested.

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
and struct defaults are released, terminal exit closes acquisition and clears
all native pins. From then on, outstanding owners may only be reset or destroyed.
Release skips the stored address, which may already be freed. A full collection
drains object destruction, then a second scan collects newly retired objects.
Module-default release remains a nonblocking
readiness operation that can return false for a later retry.

The collector remains single-entry and game-thread-only. Marking runs
synchronously with a first-pin barrier for native strong owners. Ordinary
field assignments have no write barrier. Incremental purge only
advances destruction after reachability has been determined.

## Safe-Point And Lifetime Contract

Business callbacks (construction, initialization, registration, serialization,
transaction replay, reflection, World, toolkit and material notifications) may
request GC. They must not call either synchronous collector, pump another host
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
UE's concurrent GC lock, incremental reachability or AutoRTFM transaction machinery.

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
- registry and Outer-index visibility between `MarkAsGarbage()` and physical removal
- automatic GC physically removing an already marked hierarchy
- deep Outer chains without recursive stack growth
- key invalidation after removal and slot reuse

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

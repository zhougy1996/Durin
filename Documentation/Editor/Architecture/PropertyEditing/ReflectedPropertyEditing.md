# Reflected Property Editing

Summary: Define detached property validation, stable edit targets, notifications, edit sessions, and history submission.

Modules: DurinEd, CoreDObject

Last reviewed: 2026-12-26

## Scope And Ownership

Editor-originated reflected-property changes follow one pipeline: resolve a
stable member-to-leaf target, validate a detached draft, publish the canonical
value, notify the object, and finalize one logical edit. Runtime assignments
still use their own setters; `DObject` does not own editor history.

`FPropertyEditController` owns explicit assignments, detached drafts and the
continuous edit session. Use it for commands that have no ImGui frame.
`FPropertyView` extends the controller with ImGui item observation, handoff
and feedback. Retained controls can submit typed values directly through
property handles.

| Concern | Owner |
| --- | --- |
| Widgets, shared layouts, custom controls, and host view lifetime | [Property Details views](PropertyDetailsViews.md) |
| Actor/Component targets and aggregation | [Level Editor Details](../LevelEditing/LevelEditorDetails.md) |
| Payload encoding, exact object identity, and record retention | [Transaction records](../Transactions/TransactionRecords.md) |
| Scoped recording, Undo/Redo ordering, and package dirty state | [Transactors](../Transactions/Transactors.md) |
| Property kinds, metadata, and value operations | [Property reflection](../../../Runtime/ObjectSystem/PropertyReflection.md) |

Details and material graph parameter controls retain a property handle for the
active gesture. The control pins its target until the gesture ends. The editor
transactor owns committed history and its collector edges.

## Object Notification Contract

`DObject::PreEditChangeProperty(FPropertyEditProposal&)` returns
`std::expected<void, FObjectValidationError>` for synchronous validation and
normalization. The proposal contains the complete mutable detached snapshot root,
the edited member, the write flags, and the leaf when it resolves. The post-change
event carries the path, change type, and origin.
Failure rejects the candidate before live storage changes. Errors own the
object/property identity, reason, and any module-owned typed cause.
The write path formats the original failure for the caller.

Map removal and key rename may have no leaf in the candidate; in that case the
leaf container is null and the full draft root remains available.

`DObject::PostEditChangeProperty(const FPropertyChangedEvent&)` is the common
notification hook. Its default implementation calls `NotifyObjectPropertyChanged`,
which invalidates edit permissions before broadcasting `OnObjectPropertyChanged`.
Call the base implementation from overrides. Producers outside this hook use
`NotifyObjectPropertyChanged` to preserve ordering.

Undo/Redo calls `PreEditUndo()` once per distinct resolved participant before
loading records. Once all records have been applied, components receive completion
before other objects. Each participant receives `PostEditUndo()`, whose default
calls `PostEditChange()` with no member or leaf when the object is valid. Eligible object records then
deliver their transaction change summary through `PostTransacted(UndoRedo)`.
Overrides can rebuild state using the restored fields of all participants.

Scene components remember their pre-replay attachment parent without retaining
it. During replay they defer reflected transform updates; completion removes the
old parent's child entry, restores unique membership in the current parent,
notifies the Outliner when root reparenting changes the Actor hierarchy, and recalculates world
transforms through the normal render/physics notification path. Children and
world transforms remain derived state rather than transaction snapshots.

Actor visibility follows the UE setter split: `SetHidden()` only assigns
`bHidden`, while `SetActorHiddenInGame()` synchronizes owned components and marks
the package dirty. Actor property edits and full-object completion notifications
refresh component visibility from canonical storage after native reconstruction;
they never overwrite a primitive component's independent `bVisible` state.

`FPropertyChangedEvent::ChangeType` reports `ValueSet` for assignment, including
a map key rename. Container insertions and removals use `ArrayAdd` and
`ArrayRemove` for both arrays and maps. Reordering reports `ArrayMove` on
the array itself. Interactive scalar writes report
`Interactive`; interactive structural writes combine that bit with the container
operation. `Origin` identifies direct editing, Undo, or Redo.

The event carries both:

- `MemberProperty`, the top-level reflected field owned by the object; and
- `LeafProperty`, the exact scalar, struct, object, array, or map node edited.

`Path` connects the member to the leaf. Its selectors distinguish fixed-array
indices, dynamic-array indices, and map keys. Map entries use serialized key
data instead of iteration indices because rehashing can reorder entries.
Path spans and key bytes are valid only for the synchronous callback.

Objects use the post hook to refresh derived runtime state from canonical
storage. Validation and normalization belong in the pre hook, including
cross-field checks against the full detached root; post hooks handle hierarchy,
cache, and render reactions.

## Property Snapshots

Edits capture one stable object-owned property root, normally the top-level
member. Nested Array/Map operations may invalidate leaf addresses but cannot
invalidate the member payload used by history. Capture or restore fails on an
unsupported or incompatible property shape.

Sessions and records use `FPropertyValueSnapshotPayload`. Encoding, exact hard
handles, soft/weak semantics, and collector retention follow
[Transaction records](../Transactions/TransactionRecords.md#retention-neutral-property-payload).
The detached `FPropertyValueSnapshot` adapter is available outside history;
committed property records use collector enumeration rather than manual roots.

## Property Node Lifetime

[Property nodes](../../../../Engine/Source/Editor/DurinEd/Private/PropertyEditor/PropertyNode.cpp)
belong to DurinEd. A Details layout owns a list of object roots. Pass the
parent layout to a child builder before applying its customizations and
calling `AddChildLayout()`. Embedded and external rows for the same live owner
then share one root. Independent layouts have separate root lists. Multi-object
handles compose per-owner bindings in selection order.

Each object root references its object weakly and owns its item nodes.
Parents own their lazily created children. Parent links and view handle
bindings are weak. Identity includes the reflected path, selectors, storage
leaf and any projected channel. Roll, Pitch and Yaw have separate nodes even
though they write the same quaternion. Each property node keeps its path for fresh resolution against the current owner.

`MakePropertyHandle()` creates a standalone tree. Its descendant handles can
outlive the original handle. `BuildVisiblePropertyRows()` also returns
independent bindings that survive a temporary layout. Layout lookups and
`BuildVisibleDetailRows()` or `BuildCommonDetailRows()` bindings expire with
their view even if independent rows retain the same root. Finish active edits
before releasing a view or its roots.

Array and map adapters borrow node bindings. The container node tracks
structural notifications, replay and observed count changes. It owns the
current elements and drops them on invalidation. A bound target checks its
weak container node and revision before resolving an element. Dropping an
adapter does not retire an element. A successful map rename gives the writer
a private path so peer handles cannot follow its gesture.

## Read Addresses And Validation

`FItemPropertyNode::GetReadAddress()` can reuse the resolved property,
containing storage and physical index for an inline field on a live object.
Each root supplies one address. `FObjectPropertyNode::GetReadAddressUncached()`
resolves a miss. A hit still checks the root, class and object generation
before reading the current value. Multi-object handles compare live values
across roots. Stable addresses carry no equality or write-permission guarantee.

`EPropertyNodeFlags::RequiresValidation` propagates through dynamic ancestors.
Array and map paths, logical rows, unverified external storage and arbitrary
accessors stay on live resolution. Intrinsic vector axes use stable inline
storage. The presentation model keeps comparison samples and obtains storage from
the node. Reinstancing retires the old root. Undo and redo clear cached
addresses recursively. Writes and transaction drafts resolve live targets
independently of the passive read cache.

Call `IDetailLayoutBuilder::EnsureDataIsValid()` before passive refresh.
The root polls tracked containers and defers size-driven branch rebuilds
until traversal finishes. `ChildrenRebuilt` and `ArraySizeChanged` refresh
Mona rows. `PropertiesChanged` and `ObjectInvalid` require a new layout.
Mona defers row replacement during a captured map-key edit. The immediate
Details view discards an invalid cached layout. Continue to notify structural
changes even when the element count stays the same.

`FPropertyReadScope` spans root validation and passive display reads. A single-owner
array row can skip its second size read when the node verified the count in this
pass and the binding revision still matches. Nested traversal, publication, edits
and notifications retire the sample. The next tick always polls the live count.
Map intersections, mixed owners, selectors and write targets keep their live checks.
A direct collection member uses the owner's edit-state epoch for permission only.
Element addresses and permissions through dynamic selectors stay uncached.

## Edit Targets

`FPropertyEditTarget` describes:

- the owning object;
- member and leaf properties;
- the stable snapshot property and container;
- the owned member-to-leaf path; and
- the mutation kind.

`ForMember()`, `ForStructMember()`, `ForArrayElement()`, and `ForMapEntry()`
build targets without making panels reconstruct path rules themselves. Targets
contain no resolved leaf address. Draft construction resolves temporary draft
storage internally, while sessions and transactions retain only the stable
snapshot root and owned path.

For an object-owned array of records, `BindArrayRow()` retains two identity
fields by value. Material overrides bind the stored `ParameterInfo` and
`ParameterId`. The handle looks up the current index before a write, preview
restore or final notification. A different ID at the same name fails the
lookup. Identical name and ID denote the same logical row, even across a
reallocation. The event names the array member and the record's `Value`
field. The preview baseline covers only that field.

Target validation and path resolution return `FPropertyEditPathError` with
owned location and nested failure context. Failed resolution leaves its output
unchanged. `FPropertyValueDraft` returns `FPropertyValueDraftError`, preserving
initialization, storage, snapshot, and path causes without formatting. Invalid
drafts keep their initialization cause; failed restore remains retryable and
never publishes to the live object. Successful retries do not alter errors
already returned to callers.

## Generic Mutation

Typed setters pass their prepared draft directly to the shared write path.
Applying a proposed snapshot initializes a draft from the supplied value.
The shared write compares the normalized draft with the live
value captured for this write. A synchronous listener can close the recording or preview during
`Modify()`. Shutdown requests block new edit sessions and handle writes. A pending write can finish
while its target remains live. Retiring the target in a proposal or dirty notification
rejects publication.
Canceling the recording discards its undo entry. A request to finish a gesture
during a property write is settled after publication. A failed write returns its
diagnostic. Same-target nested writes from a proposal hook are rejected.
Subsequent writes compare against live storage, including corrections made by
post-edit hooks.

Texture2D corrects invalid usage, compression quality, alpha mip mode, and
alpha coverage threshold to their build defaults after a reflected write.
Interactive updates defer the build. A final settings notification schedules
one build, and a direct usage change selects its default sRGB setting.
Undo and Redo rebuild once from the complete restored object, including its
recorded sRGB override. Explicit build and import requests validate their input
at admission.

With an active `FScopedEditorScriptCall`, interactive publication
rechecks target admission and authoritative editability after proposal hooks,
before restoring the normalized draft into live storage. The native seam has no
Python dependency; the Python adapter owns conversion and exception mapping.

## Multiple objects

Pass the selected objects to `MakePropertyHandle` to bind a shared member.
The factory removes duplicate owners and requires the same field descriptor.
Struct children, rotation channels and fixed slots preserve the selection.
`GetValue` leaves its output unchanged on `MultipleValues` or `Fail`. A failed
read takes precedence over a difference. All owners must permit a write.

A typed write prepares each owner's draft from its own live root. Validation
and normalization finish for the whole selection before publication. Nested
metadata bounds apply to the leaf resolved after the owner normalizes the draft. Each
changed owner participates in the same transaction. Post-change notifications
follow publication so listeners can read the complete selection. A reset
resolves each owner's own default. A preview retains every owner and captures
each original leaf before the first update. Cancellation restores those leaves
through the same batch and checks them before discarding the recording.

`BuildCommonDetailRows` intersects the filtered, customized layouts in primary
order by field, static index, owner role and group identifiers. Ambiguous
placements are omitted. [Dynamic arrays](#container-edits) expose shared indices when lengths agree.
Maps expose their common keys. [Custom rows](PropertyDetailsViews.md#object-view-customization)
require explicit opt-in. Whole-root snapshot assignment remains a single-object operation.

## Edit Session Lifecycle

`IPropertyHandle` resolves the reflected member or nested path on the bound
object generation. Typed setters and `SetValueFromSnapshot` publish a single
change synchronously. The snapshot setter accepts complete detached values,
including structures and containers. Access and validation failures carry
diagnostics for the caller.

A host owns one `FPropertyEditSession` per continuous edit. `Begin(Handle)`
retains the handle and target owners without recording or notifying. Call
`Update(Value)` for each proposal, then `Commit()` on release. No view or
ImGui context is required. A successful update can be a no-op. Each update uses
`InteractiveChange | NotTransactable` inside the gesture transaction. On
release, the handle sends one final `ValueSet` if an interactive change was
published. It can finish with the same value as the last frame. Further
identical writes are silent. Escape, a hidden control and owner changes end
ordinary drags at the last published value. Undo reverses the whole drag.

MonaImGui reads the last item, aggregates compound controls and tracks popup
boundaries. The view adapts these observations to session calls. The session
and transaction APIs have no ImGui dependencies.

Ordinary widgets, custom `EditItem` and `ColorPicker` calls and Map key
renames share one `TPropertyControlFrame` per view. At frame end the view
applies the outgoing final value and closes its gesture before applying the
last eligible incoming assignment, independent of row order. Failed or
reentrant settlement blocks the incoming write. The widget ID, popup boundary
and target path together identify the gesture. The frame keeps the ImGui row ID stable
during a rename. The property handle owns the current key.

`SubmitPropertyValueEdit` settles queued widget input before an explicit
command. Continuous explicit submissions use the target path and logical
identity and publish synchronously. They have no widget ID. An empty draw
frame leaves an explicit edit open until the caller finishes it or hands
off to another edit. A later `EndInteractionFrame` still reports changes
and failures from widget input flushed early by the command.

Map key edits use the same frame and gesture as other continuous widgets.
Settlement resolves the old key by snapshot in a fresh draft, so a change in
iteration order cannot redirect a rename. A missing key fails the write.
A duplicate leaves the last published key in place and the active input can
continue. `FPropertyValueDraft::AssignLeaf` records the proposed key on
the draft. Only a successful publication advances the handle. Replacing a
whole Map snapshot does not imply a rename. Matching checks the exact key
so a sibling can reuse the original name. Undo and Redo replay the whole
gesture.

For a bound array row or a keyed Map path, the handle compares the live container
with its pre-hook snapshot before publishing. A hook that changes the
container invalidates the draft. The edit fails without overwriting the
hook's changes.

Passing `bPreview = true` to `Begin` enables restoration.
The session captures only the target value immediately before the first
update. Ordinary edits keep no baseline. Cancelling before the first update
leaves the target untouched. `Commit()` accepts the last published value.

For a preview, `Cancel()` resolves the path in a fresh draft of the current
root and restores only the edited value. This preserves sibling changes.
The handle validates and publishes the draft. The session reads the live
value back before discarding its own recording. A failed restoration reports
a diagnostic and ends owned history normally so outstanding changes remain
undoable where recording is available. Borrowed history stays open.

The color picker uses one preview across all drags in its popup. Normal
dismissal and handoff with a context flush queued observations before
acceptance. Escape drops pending input and accepts the last published value.
Explicit cancellation, disappearance, a change of owner, a read-only
transition or a failed write request restoration.

The session checks its [recording identity](../Transactions/Transactors.md#property-sessions-and-nesting)
before writing or finishing. Late input retires a stale session without
writing to or closing a replacement recording. A reentrant `Commit()` or
`Cancel()` during input queues completion until the outermost update returns.
The host can use `Finish` to distinguish deferred completion from closure.
Outside an update, finishing during a protected transaction operation is invalid.

## Retained Property Rows

DurinEd's [BuildRetainedPropertyRows](../../../../Engine/Source/Editor/DurinEd/Private/PropertyEditor/RetainedPropertyLayout.cpp) walks inherited fields once per form build, base first. It binds bool, enum, name, string, float, double, all signed and unsigned integer widths and hard, soft or weak object fields directly, inside editable structs or in fixed arrays, dynamic arrays and maps. It skips arbitrary accessors. Intrinsic vector axes use reflected accessors. Both persistent and transient weak references with Edit support inspection, assignment and clearing. Other transient fields stay hidden. Explicit rows precede default rows and claim their reflected members. Each remaining handle must resolve to the enumerated member. Labels can repeat.

[Struct traversal](../../../../Engine/Source/Editor/DurinEd/Private/PropertyEditor/StructPropertyChildren.h) requires complete field descriptors. Follow editable children and the intrinsic fields of transforms, vectors and linear colors. For a quaternion use its [angle children](#quaternion-editing). A matching group admits its subtree. A matching leaf keeps its ancestors. Resolve each path with `GetChildHandle` so reset, validation and history retain the root member and the selected leaf.

Group by full category path in first-seen order and retain reflection order within each group. Empty categories use General. Retain the tooltip and use DisplayName with a fallback to the reflected name. The layout carries no controls or draw callbacks.

For a customized Details view, `BuildVisibleDetailRows` interleaves reflected rows and custom widget declarations in the [visible row traversal](PropertyDetailsViews.md#layout-cache-and-search). It takes group paths and labels from the layout and uses the same scalar bindings as the standalone form. A supported component member can expand into typed leaf controls. Suppressed members stay absent. Each projected row keeps a weak reference to its actual owner. `BuildVisiblePropertyRows` selects just the reflected bindings for property-only consumers.

Each [retained row](../../../../Engine/Source/Editor/DurinEd/Public/PropertyEditor/RetainedPropertyLayout.h) holds one typed binding. Resolve object and enum descriptors before binding booleans or numbers. Unsupported fields produce no default row. Keep option values, control indices and display labels separate. Enum writes require the exact DEnum and a declared uint64 representation, including sign extension for negative values. Unknown stored values remain visible without a write. Duplicate captions do not merge options.

Boolean activation, enum selection and reference assignment each use one typed handle write. Hard references use `FObjectKey`, soft references use the authored `FSoftObjectPath` and weak references use `FWeakObjectPtr`. Clear submits the empty value of the same type. Direct weak snapshots compare the stored keys so clearing an expired reference is observable. Ordinary object comparison still treats two unresolved weak values as equal. Undo can restore a weak target only while it remains available. Preserve owner validation and any enclosing transaction. Selection highlights and dismissed choices do not publish. Register each binding under its owner in `FRetainedPropertyRefresh`. Notifications identify pending rows and history replay requests a full read. For silent writes, sample the specified live owner in a single-object form or call `RefreshVisibleOwners` on a validated aggregate layout. An expired owner requires rebuilding the results.

Each retained binding has a [presentation model](../../../../Engine/Source/Editor/DurinEd/Private/PropertyEditor/Presentation/PropertyEditor/PropertyEditor.cpp). For a single stable field it compares scalar bits, case-sensitive names or reference identity and availability before reading the display value. A fixed array summary has no element address. It reads the collection size. Direct setters and Gizmo movement remain visible on the next refresh. Dynamic rows and mixed selections keep live reads.

Loaded references show the object's short name or the Actor's editor label. Moving a target to a different Outer does not change this label. Copy and Browse resolve the object key when invoked. Soft references preserve the exact authored path for actions and inspect availability without loading. Unloaded references show the last segment and state. Actor labels can change independently of the object name. These rows require no global name or path revision.

Display callbacks must stay passive. Clear the registry before discarding the form. No immediate property view participates in this lifecycle.

Bindings separate typed reads from edit permission. A locked field can display its current value. Keep unsuccessful reads subscribed so recovery can replace the unavailable label. Passive sampling checks the edit state even for unchanged values. Hidden rows keep watching their conditions. A change in availability or permission requests a rebuild after traversal.

## Quaternion editing

Use `GetValue(FQuat&)` and `SetValue(const FQuat&)` on a quaternion handle. Request `Roll`, `Pitch` and `Yaw` with `GetChildHandle` on the same parent to work in degrees. These double-valued children rotate about forward X, right Y and up Z respectively. The [editor projection](../../../../Engine/Source/Editor/DurinEd/Public/PropertyEditor/PropertyRotation.h) supplies the display fields, search terms and numeric metadata. Stored quaternion coefficients remain private to the value.

`GetProperty()` describes the displayed field. Use `GetStorageProperty()` to match change notifications. Each angle writes the normalized quaternion through its [property handle](../../../../Engine/Source/Editor/DurinEd/Private/PropertyEditor/PropertyHandle.cpp). Validation, access checks and transaction snapshots use the real owner path. Reset changes only the chosen angle. Cancellation restores the quaternion captured at the start of the gesture.

Sibling handles share the last accepted angles and a separate preview. A passive traversal samples a stable quaternion once for its three channels. Nested refresh, notification, publication and traversal exit retire that sample. Action-time reads remain live. An external orientation change or a new form can display a different equivalent representation. At pitch ±90° the [math conversion](../../../../Engine/Source/Runtime/Core/Public/Math/Operations.h) chooses zero yaw when deriving angles from storage. Assets store only the quaternion.

## Edit conditions and defaults

Stable item nodes cache the full display state, including hidden and disabled conditions, against `GetPropertyEditStateEpoch()`. This game-thread epoch covers cross-object dependencies such as a volume and its box. A reflected notification, undo/redo or object graph replacement invalidates permissions. A silent setter that changes an input to `CanEditChange` or an edit condition must call `InvalidatePropertyEditState()` before observers run. Ordinary value changes that cannot affect permissions need no such call. Owner lifetime and dynamic paths are checked independently.

`FPropertyEditTarget::GetEditState` checks the reflected path, read-only flags and the owner's `CanEditChange`. The two property views, handle writes and session completion share this policy. Publication rechecks access after proposal callbacks. The [expression evaluator](../../../../Engine/Source/Editor/DurinEd/Private/PropertyEditor/EditCondition.cpp) caches parsed syntax by expression text and reads sibling fields from the current object or enclosing struct on every evaluation.

- Use boolean fields, `true`, `false`, `!`, parentheses, `&&` and `||`. As in UE 5.8, negation binds first, comparisons next and both logical operators last. Equal-precedence operators associate to the right. Write parentheses for mixed logic. For example, `A && B || C` means `A && (B || C)`.
- Compare booleans and same-type enums with `==` or `!=`. An enum field accepts another field of the same type or a named constant such as `ESkyLightSourceMode::CapturedSky`. The type may include its namespace. The sky light uses `MetaData = "EditCondition=bAutomaticRefresh && SourceMode == ESkyLightSourceMode::CapturedSky"` for its refresh interval.
- Numeric fields and literals accept `==`, `!=`, `<`, `<=`, `>` and `>=`. Use decimal or scientific notation without type suffixes. Integral comparisons preserve all 64 bits. Non-finite operands are invalid.
- A false condition keeps the value visible unless `EditConditionHides` is set. Both operands must be valid even when one decides the logical result. Missing fields, self references, unknown enumerators, incompatible types and unsupported syntax leave the row read-only. Conditions do not call functions or evaluate arithmetic.

`IPropertyHandle::CanResetToDefault` compares the live leaf with the corresponding class default through `FDefaultObjectGraphMap`. Native components use the owning Actor's default subobject. Instance components use their own class defaults. A missing template or an unsupported comparison suppresses reset. The operation covers supported scalar and reference leaves through fixed member and struct paths. Dynamic containers and whole structs need separate reset policies.

`ResetToDefault` resolves the target again, maps template references to live instances and submits a typed reference or a fresh draft of the live root. Restoring one coordinate preserves its siblings. The normal validation, notification and transaction paths handle the result. Unchanged values create no history.

## Retained Numeric Properties

The [numeric binding](../../../../Engine/Source/Editor/DurinEd/Private/PropertyEditor/NumericPropertyEdit.cpp) reads the declared numeric type through the property handle. Signed and unsigned integer fields use exact values through 64 bits for bounds, step, display, refresh and history. Each proposal must fit the declared storage type. Reject non-finite numbers, overflow and fractional integer proposals before typed writes. Read back the value accepted by the owner after validation.

Ordinary floats and doubles default to step 0.05 and precision 3. Integers default to step 1 and precision 0. Intrinsic vector axes default to step 0.1 and read units, precision, step and bounds from the immediate vector field. Publication validates constrained vectors even inside larger snapshots. Projected rotation channels keep their own degree metadata. Other nested fields use their own declarations.

Each missing `UIMin` or `UIMax` falls back to the corresponding hard bound. Slider previews let an existing outlying value move back gradually. `NoSpinbox` set to `true` disables dragging and arrow steps. The retained adapter maps PreviewText to Preview and drag or arrow input to PreviewSlider. Direct proposals bypass slider guidance. Local text undo stays inside the control.

One gesture uses one edit session. Request cancellation on abandonment, including binding destruction. If the owner revokes edit permission, end the gesture and report the denial. Restoration requires write access, so the accepted preview remains undoable when recorded. Finish once on release and skip history for a return to the original typed value. An idle binding does not pin the object.

## History Submission

Call `Begin(Handle)` inside an existing editor transaction to group synchronous
changes. No parent parameter is needed. Finish before the enclosing operation
ends. `Begin(Handle, false)` skips opening new history and still joins an
existing batch. NonTransactional metadata excludes that member from history.

When idle, the first update with a valid target opens history if requested.
A rejected or identical proposal alone creates no Undo entry. Input queued
by a widget cannot start a gesture in a recording active at delivery.
Commands issued during another view's property drag must wait for release.

A normalized change calls `Modify()` before publication, or marks the package
directly for an excluded property. Rejected and identical proposals leave the
package alone. Returning to the original value during a gesture can leave its
package dirty. Ordinary targets are enrolled with the Transactional flag.
The first recorded write captures the object and subsequent writes reuse that
record. The gesture finishes its own transaction after the final notification.

`FTransaction::FObjectRecord` reconstructs the target from its exact object identity,
whole-object serialized payloads and annotations. Undo/Redo check structural/type/identity validity and restore historical
payloads directly, bypassing new-edit proposal validators and normalization.
New edits use detached validation. Replay publishes object-level completion and transaction events. Record identity and payload
rules belong to [Transaction records](../Transactions/TransactionRecords.md);
ordering and history failure handling belong to [Transactors](../Transactions/Transactors.md#structural-history-and-barriers).

Editor object creation supplies `EObjectFlags::Transactional` for automatic
whole-object capture. A snapshot member marked
`EPropertyFlags::NonTransactional` disables session history rather than selecting
a different history backend. Object eligibility and property exclusion are distinct.

The package dirty-state contract is defined in
[Package dirty state](../Transactions/Transactors.md#package-dirty-state).
Persistent changes outside history mark the package dirty. Reflected property edits do not request asset-registry scans.

## Container Edits

For a fixed array, `MakePropertyHandle(Object, Member)` addresses the group.
Pass an explicit index, including zero, to address a storage slot. For a
nested member, call `GetChildHandle()` on its enclosing struct. Use
`AsFixedArray()` to enumerate visible slots with `GetElement()`. The ordinal
can differ from the storage index returned by `GetIndexInArray()` when
`ArrayIndexEnum` omits values. A root slot owns its indexed snapshot. A
nested slot uses the enclosing snapshot and carries its index in the path.
Only `IResizablePropertyHandleCollection` exposes add and delete operations.

Call `AsArray()` on a reflected dynamic array handle. The
[collection handle](../../../../Engine/Source/Editor/DurinEd/Private/PropertyEditor/PropertyHandleContainer.cpp)
resolves counts and indexed children against every live owner. `GetSize()`
returns the minimum and maximum lengths, or no value if any owner is
unavailable. `GetNumElements()` returns a count only when all lengths agree.
Equal lengths allow indexed operations and typed child handles. Use
`GetElement()` followed by `GetChildHandle()` for a field inside a record.
Unequal lengths allow appending at each owner's own tail and clearing the
selection. They expose no indexed children, even for the common prefix.
Reacquire indexed children after an array mutation or replay of the owning
member. Unannounced size changes also retire the current rows on refresh.
Code that reorders storage directly must publish a structural notification.
Use `BindArrayRow()` for custom workflows that follow a known record identity.

`AddItem()`, `Insert()`, `DeleteItem()`, `MoveElementTo()` and `EmptyArray()`
prepare a separate draft per owner and publish through the same validation
and transaction path as scalar writes. A structural notification from any
owner retires the shared rows. Clear sends `ArrayClear` to changed owners.
Clearing arrays that are already empty leaves history untouched. Insert
moves a default tail into the requested slot. Deletion
moves the item to the tail before shrinking. The move destination is the final
index. A same-index move is a successful no-op. An unavailable operation or
invalid index leaves the live array untouched.

Call `AsMap()` on a reflected map. `GetElement(index)` returns the mapped
value handle. Call `GetKeyHandle()` on that handle to edit its key. The
collection captures keys once per layout and resolves each path by key
lookup. A rehash cannot redirect an indexed action. Structural changes and
history replay retire old rows. The writing key handle follows its own
successful rename during a gesture. Reacquire the mapped value after a rename.

For a selection, the map count and indices describe keys present in every
owner, in primary traversal order. Resolve each key against each owner's
own storage. Each bound entry checks its owner's structural revision and
size. A successful rename updates the writing handles only after the batch
publishes. Notifications still describe the original key. Replaying history
or changing a peer's structure invalidates the combined row.

`AddItem()` uses the default key or the first declared enum value unused by every owner.
The overload taking snapshots publishes an explicit key and value together.
`DeleteItem(index)` and `DeleteEntry(key)` remove by captured key. Both
views publish detached drafts through the same transaction and validation
path. Duplicate insertion or rename leaves the last published value and
history intact. Assign a key as a whole, including during preview cancellation.
See [Container controls](PropertyDetailsViews.md#container-controls).

## Related Code

- `Engine/Source/Runtime/CoreDObject/Public/DObject/PropertyChange.h`
- `Engine/Source/Runtime/CoreDObject/Public/DObject/Object.h`
- `Engine/Source/Editor/DurinEd/Public/PropertyEditor/PropertyEditing.h`
- `Engine/Source/Editor/DurinEd/Public/Transactions/TransactionObjectRecord.h`

# Reflected Property Editing

Summary: Define detached property validation, stable edit targets, notifications, edit sessions, and history submission.

Modules: DurinEd, CoreDObject

Last reviewed: 2026-12-25

## Scope And Ownership

Editor-originated reflected-property changes follow one pipeline: resolve a
stable member-to-leaf target, validate a detached draft, publish the canonical
value, notify the object, and finalize one logical edit. Runtime assignments
still use their own setters; `DObject` does not own editor history.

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
notification hook. Its default implementation is a no-op.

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
`ArrayRemove` for both arrays and maps. Interactive scalar writes report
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

## Edit Session Lifecycle

`IPropertyHandle` resolves the reflected member or nested path on the bound
object generation. Typed setters and `SetValueFromSnapshot` publish a single
change synchronously. The snapshot setter accepts complete detached values,
including structures and containers. Access and validation failures carry
diagnostics for the caller.

A host owns one `FPropertyEditSession` per continuous edit. `Begin(Handle)`
retains the handle and target owner without recording or notifying. Call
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
continue. `FPropertyValueDraft::RenameMapKey` records the proposed key on
the draft. Only a successful publication advances the handle. Replacing a
whole Map snapshot does not imply a rename. Matching checks the exact key
so a sibling can reuse the original name. Undo and Redo replay the whole
gesture.

For a bound array row or Map key, the handle compares the live container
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

DurinEd's [BuildRetainedPropertyRows](../../../../Engine/Source/Editor/DurinEd/Private/PropertyEditor/RetainedPropertyLayout.cpp) walks inherited fields once per form build, base first. It accepts direct Edit bool, enum, float, double, int32 and hard, soft or weak object members. It skips arrays and accessor-backed values. Both persistent and transient weak references with Edit support inspection, assignment and clearing. Other transient fields stay hidden. Explicit rows precede default rows and claim their reflected members. Each remaining handle must resolve to the enumerated member. Labels can repeat.

Group by full category path in first-seen order and retain reflection order within each group. Empty categories use General. Retain the tooltip and use DisplayName with a fallback to the reflected name. The layout carries no controls or draw callbacks.

For a customized Details view, `BuildVisiblePropertyRows` consumes the [visible property traversal](PropertyDetailsViews.md#layout-cache-and-search). It takes group paths and labels from the layout and uses the same scalar bindings as the standalone form. A supported component member can expand into typed leaf controls. Suppressed members stay absent. Each projected row keeps a weak reference to its actual owner.

Each [retained row](../../../../Engine/Source/Editor/DurinEd/Public/PropertyEditor/RetainedPropertyLayout.h) holds one typed binding. Resolve object and enum descriptors before binding booleans or numbers. Unsupported fields produce no default row. Keep option values, control indices and display labels separate. Enum writes require the exact DEnum and a declared uint64 representation, including sign extension for negative values. Unknown stored values remain visible without a write. Duplicate captions do not merge options.

Boolean activation, enum selection and reference assignment each use one typed handle write. Hard references use `FObjectKey`, soft references use the authored `FSoftObjectPath` and weak references use `FWeakObjectPtr`. Clear submits the empty value of the same type. Direct weak snapshots compare the stored keys so clearing an expired reference is observable. Ordinary object comparison still treats two unresolved weak values as equal. Undo can restore a weak target only while it remains available. Preserve owner validation and any enclosing transaction. Selection highlights and dismissed choices do not publish. Register each binding under its owner in `FRetainedPropertyRefresh`. Notifications identify pending rows and history replay requests a full read. For silent writes, sample the specified live owner in a single-object form or call `RefreshVisibleOwners` on a validated aggregate layout. An expired owner requires rebuilding the results. Display callbacks must stay passive. Clear the registry before discarding the form. No immediate property view participates in this lifecycle.

Bindings separate typed reads from edit permission. A locked field can display its current value. Keep unsuccessful reads subscribed so recovery can replace the unavailable label. During passive sampling the resolved owner checks CanEditChange even for unchanged values. A change in availability or permission requests a rebuild after traversal. The write path still checks the handle.

## Retained Numeric Properties

The [numeric binding](../../../../Engine/Source/Editor/DurinEd/Private/PropertyEditor/NumericPropertyEdit.cpp) takes units, precision, step and hard bounds from metadata. Ordinary floats and doubles default to step 0.05 and precision 3. Integers default to step 1 and precision 0. Slider previews respect UI bounds while allowing an existing outlying value to move back gradually. Direct proposals bypass slider guidance. The retained adapter maps PreviewText to Preview and drag or arrow input to PreviewSlider. Both use a single edit session per changed gesture. Local text undo stays inside the control. Reject non-finite numbers, overflow and fractional integer proposals before typed writes. Read back the value accepted by the owner after validation.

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

Arrays distinguish assignment, add, remove, and resize. Maps distinguish value
assignment, insertion, removal, and key rename. Structural operations preserve
removed or resized-away values in their stable root snapshots. Key rename rejects
collisions before notification. Draft insertion and traversal invalidation rules
belong to [Container controls](PropertyDetailsViews.md#container-controls).

## Related Code

- `Engine/Source/Runtime/CoreDObject/Public/DObject/PropertyChange.h`
- `Engine/Source/Runtime/CoreDObject/Public/DObject/Object.h`
- `Engine/Source/Editor/DurinEd/Public/PropertyEditor/PropertyEditing.h`
- `Engine/Source/Editor/DurinEd/Public/Transactions/TransactionObjectRecord.h`

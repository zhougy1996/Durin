# Property Details Views

Summary: Define Details composition, layout cache invalidation, and property view ownership.

Modules: DurinEd, MonaImGui, CoreDObject

Last reviewed: 2026-12-14

## View Ownership And Submission

A host creates `IDetailsView`, binds an object with `SetObject()`, and draws it
each frame. `IDetailsView` owns the weak selection, layout, and property
interaction state. Hosts embedding individual controls may own an `FPropertyView`
and call `EditProperty()` directly.

Keep the presented owner separate from an edited object so Actor Details can
edit a component through the same view. Reconcile owner and read-only state
before drawing controls. The Details panel settles its own rows. Hosts with
separate headers can call `PrepareToDraw()` and must still call
`EndInteractionFrame()` when they skip the table.

Use `UpdatePropertyValueEdit()` for continuous custom widgets. Supply a stable
nonzero ImGui ID and observe the widget even on release without a new value.
Capture proposed values and row identities by value. The assignment runs on
resolved draft storage and may outlive the draw call. A successful observation
only means the view accepted the input. For an embedded view, call
`EndInteractionFrame()` once after all rows. Check its return for success and
pass a change flag initialized to false for refresh decisions. The view ORs
changes into that flag, including widget writes flushed by an earlier command.

Use `SubmitPropertyValueEdit()` for explicit synchronous edits. Check its
result before performing a dependent action.

## Host Transitions And Teardown

When hiding or replacing a panel without another frame, finish the edit while
the target and error callback are still available. Before saving or invoking
an editor function, require successful settlement. Pass `false` to
`IDetailsView::FinishActiveEdit(Context, bCancel)` to commit or `true` to
abandon a preview. Embedded views use `FPropertyView::FinishActiveEdit` with
the context pointer and `EEditEndReason::Commit` or `Cancel` respectively.

Report failures through `ReportPropertyError`. A failed finish may already
have closed the gesture. Check `IsEditing()` separately when needed.
Destruction only finalizes previously published input. It cannot flush queued
values or infer that the host intended to restore a preview.
Session, notification, validation and history rules live in
[Reflected Property Editing](ReflectedPropertyEditing.md).

## Object View Customization

Dispatch registered `CustomizeDetails()` handlers base-to-derived, then run
`FinalizeDetails()` before adding default rows. Unregister scoped
customizations before unloading their module. The host context is borrowed
during layout construction. Retained rows and callbacks need dependencies
whose lifetime covers the cached layout.

- Use `EditCategory()` with paths such as `Rendering|Shadows`. Categories sort
  among siblings, show direct rows first, and can hide a whole subtree.
- Use category `AddProperty(GetProperty(Name))` for the inspected object and
  `AddExternalObjectProperty(Object, Name)` for a different object. The latter
  adds the source object's name and class to search. `GetProperty(Name, Index)`
  selects one fixed-array element. An unindexed handle addresses the whole member.
- Explicit placement and `HideProperty(Handle)` suppress default rows by
  object, property, and fixed-array index. Hidden or filtered explicit rows
  stay suppressed. The concrete builder's descriptor overload can suppress
  a property across objects during composition.
- Custom drawers return a property-change `bool`. Button invocation and
  deferred execution are covered in [Editor Function Actions](EditorFunctionActions.md).

## Layout Cache And Search

Stable hosts opt in with `FDetailPanelOptions::bCacheLayout`. Call
`InvalidateLayoutCache()` for changes to declarations or external dependencies,
including customization registration changes. The next draw rebuilds without
ending the active edit. Validate references before reusing a cached layout.
[Level Editor Details](../LevelEditing/LevelEditorDetails.md) owns the Actor and
component dependency checks.

Changing search filters the completed layout and its children. Dynamic
keyword changes invalidate the filter independently of layout topology.
Property rows search their reflected names, labels, typed category and
tooltip, and supplied keywords. Category matches include descendants.
Search temporarily opens matching branches and restores normal collapse
state when cleared.

## Typed Metadata Presentation

Read `FProperty::GetTypedMetadata()` for presentation. Runtime authoring rules
and hard bounds live in
[Property Reflection](../../../Runtime/ObjectSystem/PropertyReflection.md#typed-authoring-metadata).

## Container Controls

Stop traversing a container after structural edits invalidate its elements.
Map insertion drafts the key and value until confirmation. Key rename queues
owned snapshots of the current and proposed keys. The row keeps its widget ID
across successful renames. The frame reports the change after publication.
See the
[property editing pipeline](ReflectedPropertyEditing.md#container-edits).

## Reference Controls

Weak rows display and clear a weak reference. Soft asset pickers use
`InspectSoftObject()` for inspection and `LoadSoftObject()` when loading is needed.
The storage and retention rules live in
[Property Reflection](../../../Runtime/ObjectSystem/PropertyReflection.md#soft-and-weak-references).

## Related Code

- `Engine/Source/Editor/DurinEd/Private/PropertyEditor/DetailPanel.cpp`
- `Engine/Source/Editor/DurinEd/Private/PropertyEditor/DetailLayoutBuilder.cpp`
- `Engine/Source/Editor/DurinEd/Public/PropertyEditor/DetailCustomization.h`
- `Engine/Source/Editor/DurinEd/Public/PropertyEditor/PropertyView.h`
- `Engine/Tests/Native/EngineTests/Private/Editor/DetailCustomizationTests.cpp`

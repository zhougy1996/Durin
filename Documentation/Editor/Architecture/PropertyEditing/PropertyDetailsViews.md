# Property Details Views

Summary: Define Details composition, layout cache invalidation, and property view ownership.

Modules: DurinEd, MonaImGui, CoreDObject

Last reviewed: 2026-12-09

## View Ownership And Submission

A host creates `IDetailsView`, binds an object with `SetObject()`, and draws it
each frame. `IDetailsView` owns the weak selection, layout, and property
interaction state. Hosts embedding individual controls may own an `FPropertyView`
and call `EditProperty()` directly.

Keep the presented owner separate from an edited object so Actor Details can
edit a component through the same view. Reconcile owner and read-only state
before drawing controls. Hosts with separate headers can call `PrepareToDraw()`
and use `EndInteractionFrame()` when no table is drawn. Check
`FinishActiveEdit()` before transitions that require committing or cancelling
a preview, and report a failed terminal operation before abandoning it.

Use `SubmitPropertyValueEdit()` for a custom control backed by a reflected
edit target. Its callback writes only to resolved draft storage. Session,
notification, validation, and history rules live in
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
Map insertion drafts the key and value until confirmation. Key rename uses a
detached proposal and a stable snapshot root. See the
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

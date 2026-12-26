# Property Details Views

Summary: Define Details composition, layout cache invalidation, and property view ownership.

Modules: DurinEd, Mona, EditorStyle, MonaImGui, CoreDObject

Last reviewed: 2026-12-27

## View Ownership And Submission

### Mona view

Create a standalone view with `CreateDetailView({})`, call `SetObject` or
`SetObjects`, mount `AsWidget()` and drive `Tick()` while the panel is open.
The view retains weak targets in selection order and ignores duplicates.
A selection change or `ForceRefresh()` retires callbacks immediately and
rebuilds on the next tick. Use `FDetailsViewArgs` to supply an optional header,
reference actions, selection checks, write handoff or layout context.
`CustomizeLayout` can add local rows after registered class customizations.
The layout selects default fields. An explicit `AddProperty` placement can
expose a field without the default `Edit` flag. Numeric bindings check type
support and leave field visibility to the layout. Edit conditions and
read-only checks still apply. Use `AddDetailTextRows` for a searchable group
of read-only facts shared by both presentations. Give each field a unique stable label within the group. Mona uses the property columns and offers Copy for the original value. An individual match filters the fields, while a category match reveals the whole group. Pre-search expansion survives filtering. A collapsed group skips ordinary reads. Active searches track value changes even for groups without a current match. Supply `DetailTextChanges` with the metadata that controls expensive formatting. Keep bulk acquisition and rendering out of these readers.

Default rows include transient properties and editor actions. Level Editor
filters transient properties. The view observes the editor transactor when
available. Keep any supplied workspace commands alive until close.

`MDetailsView` builds the
property maps. `MDetailsViewBase` owns the widget tree, search, expansion,
subscriptions, row bindings and active numeric gesture. DurinEd uses EditorStyle
privately for group arrows and reset icons.

The view drains deferred actions in order before checking live targets. Nested
ticks cannot traverse a partially updated form. Layout invalidation requests
one rebuild. A tick checks the host, registration and layout dependencies, then
validates each root list including embedded owners. Structural changes rebuild
the affected presentation after traversal. During a captured map-key edit,
defer validation of the retired element until release.

Passive custom refresh checks the row generation, owners, edit condition
and row-specific dependencies. `IsRowCurrent` is valid only within that pass.
Commands and pickers use `IsCurrent` to check the selection and layout again.
`PrepareWrite` rechecks after settling an active edit and after host handoff.
`Close` cancels any remaining preview, drops deferred actions, removes listeners
and retires the row generation. Repeated close calls are safe.

### Immediate view

An ImGui host creates `IDetailsView`, binds an object with `SetObject()`, and draws it
each frame. `IDetailsView` owns the weak selection, layout, and property
interaction state. Hosts embedding individual controls may own an `FPropertyView`
and call `EditProperty()` directly.

Keep the presented owner separate from an edited object so Actor Details can
edit a component through the same view. Reconcile owner and read-only state
before drawing controls. The Details panel settles its own rows. Hosts with
separate headers can call `PrepareToDraw()` and must still call
`EndInteractionFrame()` when they skip the table.

For a custom float or int32 item, report the result immediately after drawing
it, including release frames with no new value. Use the same handle across
frames. The color helper draws its own row in the property table.

```cpp
float Value = 0.f;
if (Speed->GetValue(Value) != PropertyEditor::FPropertyAccess::Success) return;
const bool Changed = ImGui::DragFloat("Speed", &Value, 0.1f);
View.EditItem(Context, Speed, Changed, Value);
View.ColorPicker(Context, "Tint", Tint);
```

Compound controls can use `UpdatePropertyValueEdit()` with the interaction
supplied by MonaImGui. Report a held item or release without a new value by
omitting the assignment. Bind moving rows on the target before submission.
The widget supplies no path refresh callback. Material widgets report
typed values to the panel model, which prepares the reflected assignment.
Capture proposed values and row identities by value. The assignment runs on
resolved draft storage and may outlive the draw call. A successful observation
only means the view accepted the input. For an embedded view, call
`EndInteractionFrame()` once after all rows. Check its return for success and
pass a change flag initialized to false for refresh decisions. The view ORs
changes into that flag, including widget writes flushed by an earlier command.
A failed early flush also fails that frame so dependent actions stay blocked.

The view applies the outgoing item's final value before starting the last
incoming edit proposed in that frame. Reusing an ImGui ID for a different
target starts a separate edit. Earlier incoming proposals have no effect.

Use `SubmitPropertyValueEdit()` for explicit synchronous assignments that
must finish pending work in this view first. Check its result before
performing a dependent action. Standalone typed commands can call
`IPropertyHandle::SetValue()` directly.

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
- `AddCustomRow` returns a [widget row](../../../../Engine/Source/Editor/DurinEd/Public/PropertyEditor/DetailWidgetRow.h)
  owned by the layout. Use `WholeRowContent` for a complete widget tree or
  `ValueContent` for a value beside a label. The optional immediate drawer
  returns a property-change `bool`. Both presentations share the declaration,
  filter keywords, placement and `IsEnabled` predicate. Function requests
  follow [Editor Function Actions](EditorFunctionActions.md).

The retained factory runs only for a matching row. Create fresh widgets for
each form and copy the context callbacks that the widgets need. Use `Text`
for a live diagnostic and `Button` for a discrete action. Custom controls
must respect `bReadOnly` and call `PrepareWrite` before submitting an edit
through the existing handle or feature command. The host checks the owner,
selection and form generation across handoff. A refresh callback updates
passive values in place and returns false to request new controls. Recheck
domain identities such as slot indices before writing.

Use `MultiObjectContent` to register a separate factory for a selection.
Give it a stable operation identifier and the actual target of the row.
A counterpart must appear exactly once per visible layout in the same group
and owner role. Targets must be distinct, live and of the same class.
The primary factory receives their weak references in `Context.Objects`.
Every target's enable predicate participates in command admission, including
after handoff. Bind a shared handle for a batch edit. Use `ObjectText` for
a per-object diagnostic. Single-object factories never run for a selection.

## Layout Cache And Search

Stable hosts opt in with `FDetailPanelOptions::bCacheLayout`. The retained host checks
`AreCustomizationsCurrent()` before reuse and input dispatch. Immediate hosts
call `InvalidateLayoutCache()` for registration changes and other external dependencies. The next draw rebuilds without
ending the active edit. Validate references before reusing a cached layout.
[Level Editor Details](../LevelEditing/LevelEditorDetails.md) owns the Actor and
component dependency checks.

Changing search filters the completed layout and its children. Dynamic
keyword changes invalidate the filter independently of layout topology.
Property rows search their reflected names, labels, typed category and
tooltip, and supplied keywords. Category matches include descendants.
Search temporarily opens matching branches and restores normal collapse
state when cleared.

Use `CreateDetailLayoutBuilder` for a root and `IDetailLayoutBuilder::CreateChildLayout`
for an embedded object. Each layout owns its host services and shares the parent’s
property roots. The immediate panel borrows host services only during construction.
Both `CustomizeDetails` and `FinalizeDetails` receive `IDetailLayoutBuilder&`.

`FDetailLayoutBuilderImpl` owns stable `FDetailCategoryImpl` and `FDetailItemNode`
instances. A property item stores its `FDetailPropertyRow` with a view-bound
member handle and a separate fixed slot index. Search updates filtered child
lists. Reacquire the spans from `GetRootTreeNodes` and `GetChildren` after a
filter change. Expansion belongs to the host and leaves property nodes intact.

`WalkDetailTree` supplies the same order and child traversal to `DrawRows` and
the retained projection. ImGui can skip a collapsed subtree. Mona collects
group identifiers, captions and initial collapse state along the path, and
uses `IDetailTreeNode::GetRow` or `GetWidgetRow` for each placement. Immediate-only
callbacks stay outside the retained projection. Reflected `CallInEditor`
buttons use shared action validation and one transaction across common targets.
Only compatible action groups appear in a multi-selection.

For `FLinearColor`, Mona shows an sRGB swatch, palette and hex field alongside
the linear channels. RGB choices preserve alpha. Eight-digit RGBA input is
available only when alpha is visible. Edit individual channels for HDR values
or mixed colors.

## Typed Metadata Presentation

Read `FProperty::GetTypedMetadata()` for presentation. Runtime authoring rules
and hard bounds live in
[Property Reflection](../../../Runtime/ObjectSystem/PropertyReflection.md#typed-authoring-metadata).

## Container Controls

Mona groups fixed arrays under the member label. The count covers all
slots exposed by `ArrayIndexEnum` or the full extent without a resolved enum.
Search and custom placement narrow the displayed rows while preserving
their storage indices and labels. Each slot uses the usual typed editor
and reset action where supported. The group has no structural actions.

Stop traversing a container after structural edits invalidate its elements.
Mona groups dynamic arrays by property, including empty arrays. Add appends
a default item. Insert places it before the selected index. Up, Down and
Remove operate on that index. Search retains matching element fields and
their enclosing groups. Structural changes rebuild the rows on refresh.
Both views submit array and map mutations through shared collection handles.

Mona shows the map count and Add action even for an empty map.
For a selection, **Common keys** counts the intersection. A key used by
even one target blocks insertion or a conflicting rename. Each entry
has a Remove action and separate typed key and value rows for supported
fields. A numeric key gesture defers row refresh until settlement. ImGui
drafts the key and value together until insertion is confirmed. Its key
widget keeps its ID across successful renames. Both views report collisions
without replacing an existing entry.
See the
[property editing pipeline](ReflectedPropertyEditing.md#container-edits).

## Reference Controls

ImGui and Mona share [AssetPicker](../../../../Engine/Source/Editor/DurinEd/Public/Asset/AssetPicker.h)
search sessions. An open picker filters catalog paths by class and text and
tracks catalog changes. `AssetPicker::Commit` rechecks catalog membership,
exact or derived class, path prefix and optional host predicate on confirmation
or drop. An explicit clear respects the binding policy. Cancellation skips
the owner callback. Soft references retain the top-level asset path without
loading. Property and material-slot reveal callbacks preserve the export name
even when a package contains multiple assets.
Mona loads a hard or weak selection, checks its class and pins it only for
the property handle write. Undo history can independently retain a replay
target. The weak field itself provides no GC ownership or guaranteed import
on ordinary save. See the
[package reference model](../../../Runtime/Assets/Packages/AssetPackages.md#reference-model).

For Actor classes the [reference picker](../../../../Engine/Source/Editor/DurinEd/Private/PropertyEditor/ReferencePicker.cpp)
searches the inspected Actor's world by label and object path. It retains
keys, rechecks world membership on confirmation and requires a valid
soft path for soft Actor properties. Picking a target leaves editor selection
unchanged. A rejected choice leaves the picker open for correction.

The Mona reference menu accepts the primary selected Actor or the first
compatible selected Content Browser asset in display order. Drops accept a
single Actor or asset. Hover checks eligibility without loading. Selection,
paste and drop use the same picker checks and typed property handle as search.
The [host callbacks](../../../../Engine/Source/Editor/DurinEd/Public/PropertyEditor/ReferenceActions.h)
provide selection, navigation and clipboard access.

Copy and paste also respond to Ctrl+C and Ctrl+V outside search.
Use Durin object paths for Actors and top-level asset paths for assets.
Copy preserves authored soft paths. Only the literal `None` clears on paste.
Expired weak references cannot be copied. Browse focuses an Actor in the
viewport or reveals the asset in the Content Browser.

The [reference helpers](../../../../Engine/Source/Editor/DurinEd/Public/PropertyEditor/PropertyReference.h)
inspect typed values and reflected storage for both views. Soft selection
stores the authored path. Only an explicit Load action resolves it to a
resident object. A redirect leaves the authored path intact. Weak rows
display a live name, Null or Expired and can replace or clear a nonempty key in Mona.
Refresh the display when residency or liveness changes even if the
stored path or key is unchanged.
The storage and retention rules live in
[Property Reflection](../../../Runtime/ObjectSystem/PropertyReflection.md#soft-and-weak-references).

## Related Code

- `Engine/Source/Editor/DurinEd/Public/PropertyEditor/MonaDetailsView.h`
- `Engine/Source/Editor/DurinEd/Private/PropertyEditor/MDetailsViewBase.cpp`
- `Engine/Source/Editor/DurinEd/Private/PropertyEditor/MDetailsView.cpp`
- `Engine/Source/Editor/DurinEd/Private/PropertyEditor/DetailPanel.cpp`
- `Engine/Source/Editor/DurinEd/Private/PropertyEditor/DetailLayoutBuilder.cpp`
- `Engine/Source/Editor/DurinEd/Public/PropertyEditor/DetailCustomization.h`
- `Engine/Source/Editor/DurinEd/Public/PropertyEditor/PropertyView.h`
- `Engine/Tests/Native/EngineTests/Private/Editor/DetailCustomizationTests.cpp`

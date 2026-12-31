# Property Details Views

Summary: Define Details composition, layout cache invalidation, and property view ownership.

Modules: DurinEd, MonaCore, Mona, EditorStyle, CoreDObject

Last reviewed: 2026-12-30

## View Ownership And Submission

### Mona view

Create a standalone view with `CreateDetailView({})`, call `SetObject` or
`SetObjects`, and mount `AsWidget()`. The Mona root ticks the view while its branch
is visible. Collapsed branches retain pending refreshes until expansion.
Headless hosts call `FMonaWidgetRoot::TickWidgets()` before `Update()`.
The view retains weak targets in selection order and ignores duplicates.

`FDetailLayoutData` coordinates the selected objects' builders. Search selects
ordered references to existing nodes. Multi-object selection matches occurrences
by property, fixed index, owner and path before the item combines handles.
Adjacent fixed slots share a heading. Read the [node interface](../../../../Engine/Source/Editor/DurinEd/Public/PropertyEditor/IDetailTreeNode.h)
for model inspection without mounting a widget.

A filtered node owns its display children and has a weak parent. A rebuilt
collection branch gets fresh identities even when indices repeat. Inline axes
and collection actions share their heading's row. Empty groups disappear.
Custom declarations determine eligibility without invoking a widget factory.
A collapsed branch creates no controls. Row release retires its callbacks.

The [view](../../../../Engine/Source/Editor/DurinEd/Private/PropertyEditor/MDetailsTree.cpp)
binds one nonselectable [measured tree](../../../Runtime/Application/MonaWidgets.md#tree-views)
to the active node revision. Mona supplies depth, scrolling and live expansion.
The view stores ordinary expansion preferences by group path. Search expands
matching branches temporarily. The item chooses a table row when it enters
the realized range. Category and single-item rows share a binding lifetime.

`MDetailColumns` arranges existing cells at the row's available width, preserving
mounted controls and drafts across reflow. A captured value drag defers
reflow until capture ends. The next tick resumes layout even if the host
width stays unchanged. The view owns one column preference
shared by scalar and diagnostic rows.
Dragging previews the split without changing property history. Losing capture
restores the previous split. Narrow layouts constrain or stack the cells without
changing the preference. A new selection starts at the top with the same split.
Closing the view discards the preference.

Right-click an unfiltered top-level category to expand or collapse all top-level
categories. Nested expansion stays independent. Tab moves from search into the
results. Escape cancels a draft or clears an unchanged committed query. The
clear button returns focus to search.

The **…** button next to search opens **View Options**. Its three checked
actions share state with the filter strip. Expand and collapse actions
reuse the category menu commands when categories can be toggled.
Each Mona view keeps its filter switches across selection changes. Favorites
and Modified intersect with each other and with text search. These filters
temporarily open matching branches. Advanced includes fields marked
`AdvancedDisplay=true` in the normal view. Search, Favorites and Modified
already include matching advanced fields. Edit conditions still apply.
Directional light marks AtmosphereSunLightIndex, CloudShadowStrength and
CloudShadowOnSurfaceStrength as advanced.

Right-click a property to change its favorite status. An inline vector or
rotation uses one favorite for the group and all axes. Views share the
qualified class and reflected property paths in `DetailsFavorites.txt` under
the launch configuration directory. Fixed array slots have stable keys.
Dynamic entries and collection controls have no favorite key.

Modified compares supported values with their mapped defaults, including
read-only values. A difference on any selected object qualifies. Reset
still requires write access. The view watches excluded values for direct
changes too. Custom text rows and containers without comparable defaults
do not qualify as modified.

[Detail row menus](../../../../Engine/Source/Editor/DurinEd/Private/PropertyEditor/DetailRowMenu.cpp)
use the application menu stack. Opening a menu preserves the live search text
before transferring focus. Removing the invoking control retires the menu. Up and Down move between enabled actions. Escape
dismisses the menu. Numeric, boolean, enum, string and name fields support
text transfer. Numeric copy uses the stored precision. The menu checks the
clipboard on open and again on paste, then uses the existing write guard and
binding. Mixed values cannot be copied as a single value. References keep
their picker actions. Diagnostic rows offer value and display-name copy.

A selection change or `ForceRefresh()` retires callbacks immediately and
rebuilds on the next tick. Use `FDetailsViewArgs` to supply an optional header,
reference actions, selection checks, write handoff or layout context.
`CustomizeLayout` can add local rows after registered class customizations.
The layout selects default fields. An explicit `AddProperty` placement can
expose a field without the default `Edit` flag. Numeric bindings check type
support and leave field visibility to the layout. Edit conditions and
read-only checks still apply. Use `AddDetailTextRows` for a searchable group
of read-only facts in the same category. Give each field a unique stable label within the group. Mona uses the property columns and offers Copy for the original value. An individual match filters the fields, while a category match reveals the whole group. Pre-search expansion survives filtering. A collapsed group skips ordinary reads. Active searches track value changes even for groups without a current match. Supply `DetailTextChanges` with the metadata that controls expensive formatting. Keep bulk acquisition and rendering out of these readers.

Default rows include transient properties and editor actions. Level Editor
filters transient properties. Keep any supplied workspace commands alive until close.

`MDetailsView` builds the
property maps. `MDetailsViewBase` owns the widget tree, search, expansion,
subscriptions and the active numeric gesture. DurinEd uses EditorStyle
privately for group arrows and reset icons.

The private [property editor factory](../../../../Engine/Source/Editor/DurinEd/Private/PropertyEditor/PropertyEditorFactory.cpp)
selects a value editor from the node's typed binding. It supplies the
read-only presentation and reset action. Inline axes share a reset button for
the entire struct. A collection occupies the whole row. A color can add a
swatch and hex editor before its first channel.

The numeric, text, choice, object and collection factories build Mona controls
without retaining the view or the factory. Discrete edits go through the row's
`PrepareWrite` callback. Numeric gestures use the view's generation-checked edit
callback so switching rows or closing the view can settle the active transaction.
Keep type-specific control construction in these factories and row composition in
`FDetailTreeNode::GenerateWidgetForTableView` when adding a new editor.

The view drains deferred actions in order before checking live targets. Nested
ticks cannot traverse a partially updated form. Layout invalidation requests
one rebuild. A tick checks the host, registration and layout dependencies, then
validates each root list including embedded owners. Changes to the selected
objects, layout dependencies or customization registry rebuild the property maps.
Call `IDetailTreeNode::RequestRebuildChildren` to mark a branch for the next
validation pass. Multiple requests coalesce. A structure change checks collection
counts and revisions, including nested containers and changes on secondary
owners. A captured map-key edit defers validation until release.

Search and filter changes publish a new tree revision and restore the scroll
anchor after projection. A surviving visible editor keeps focus, drafts and
pending notifications. Inline axes share one reset and retire together.
Table rows generate editors on demand. Detach settles focus
and cancels a captured drag before `OnRowReleased` invalidates callbacks
and removes the editor's subscriptions. A later mount reads current values
and binds fresh callbacks to the new row.
`ForceRefresh` retires the entire generation.

The view checks edit permissions when the property edit epoch changes.
Each watched node supplies the same permission result to filtering and row
presentation. A changed permission retires the affected row, including the
shared heading for inline controls. Write operations still validate live targets.
Hidden properties remain observable. Modified predicates track owner changes
and undo even for excluded rows. Scrolling only updates mounted subscriptions.

Property notifications queue the affected member on every matching row. A
whole-object notification or transaction replay queues the affected owner's rows.
Each multi-selection binding tracks all participating owners. Repeated changes
coalesce before the next tick. `FDetailBindingSet::Observe` publishes an
initial typed snapshot and refreshes it on invalidation. Transform and reference
rows also sample live state because changes can bypass property notifications.
Mona attributes read the snapshot without walking the selected objects.

Numeric, boolean, enum, name and string controls switch between mixed and common
values in place. A mixed number accepts typed input with the original storage
type. A mixed string displays a separate hint so it can be distinguished from
a common empty string. Availability or edit permission changes can replace the
row. The widgets own paint and layout invalidation.

Commands and pickers use `IsCurrent` to check the selection and layout again.
`PrepareWrite` rechecks after settling an active edit and after host handoff.
`Close` cancels any remaining preview, drops deferred actions, removes listeners
and retires the row generation. Repeated close calls are safe.

## Host Transitions And Teardown

When hiding or replacing a panel without another frame, finish the edit while
the target and error callback are still available. Before saving or invoking
an editor function, require successful settlement. Call
`IMonaDetailsView::FinishActiveEdit(true)` to commit or pass `false` to
abandon a preview. Explicit commands use `FPropertyEditController::FinishActiveEdit`
with the context pointer and an `EEditEndReason`.

Report property failures through `ReportPropertyError`. A failed finish may
already have closed the gesture. Check `IsEditing()` separately when needed.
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
  `ValueContent` for a value beside a label. Use the optional search callback
  for dynamic keywords. The layout owns placement and filtering. Function requests
  follow [Editor Function Actions](EditorFunctionActions.md).

A matching factory returns its widget directly. Bind display values through
[Mona attributes](../../../Runtime/Application/MonaWidgets.md#bound-attributes).
Use `Context.ObjectText` for object diagnostics and `Context.Button` for a discrete action.
Command controls bind their enabled or collapsed state to the action. Object
diagnostics bind the property edit epoch and format values only when it changes.
The widget member declares invalidation. Dynamic groups can replace their local
content when the source structure changes. Check `bReadOnly` and `PrepareWrite`
before editing. Recheck domain identities such as slot indices after handoff.

Use `MultiObjectContent` to register a separate factory for a selection.
Give it a stable operation identifier and the actual target of the row.
A counterpart must appear exactly once per visible layout in the same group
and owner role. Targets must be distinct, live and of the same class.
The primary factory receives their weak references in `Context.Objects`.
The host rechecks every target after handoff. Bind a shared handle for a batch edit. Use `ObjectText` for
a per-object diagnostic. Single-object factories never run for a selection.

## Layout Cache And Search

The view checks `AreCustomizationsCurrent()` before reuse and input dispatch.
Validate references before reusing a cached layout.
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
property roots.
Both `CustomizeDetails` and `FinalizeDetails` receive `IDetailLayoutBuilder&`.

`FDetailLayoutBuilderImpl` owns stable `FDetailCategoryImpl` and `FDetailItemNode`
instances. A property item stores its `FDetailPropertyRow` with a view-bound
member handle and a separate fixed slot index. Search updates filtered child
lists. Read `GetFilteredRootTreeNodes` after a filter change. Both overloads of
`GetChildren` append to the supplied list. Pass true to inspect unfiltered children.

`WalkDetailTree` indexes layout placements for multi-selection. It stops at
items because their generated descendants belong to the previous selection.
`GetRow` and `GetWidgetRow` expose the original declaration. After generation,
`CreatePropertyHandle` resolves a property leaf. Reacquire generated children
after refreshing their branch.
Filtering out an item retires mounted controls. The layout can retain generated
nodes for a later match. Replacing a collection invalidates its old children.

Reflected `CallInEditor`
buttons use shared action validation and one transaction across common targets.
Only compatible action groups appear in a multi-selection.

A single `FLinearColor` uses one Details row with a color block and the shared
reset slot. [Mona's color picker](../../../../Engine/Source/Runtime/Mona/Public/Widgets/MColorPicker.h)
shows the original and proposed colors, a saturation/value plane, a hue strip,
linear fields and sRGB hex. Use the linear fields for HDR values. Six-digit
input preserves alpha. `HideAlpha` hides the alpha field and rejects eight-digit
input. Multi-selection keeps separate channels to preserve differing values.

DurinEd previews through the property handle. OK commits one interactive
change across gestures. Cancel or popup dismissal restores the original
without adding an undo entry.

## Typed Metadata Presentation

Read labels, categories and tooltips through `FField::GetMetaData()`.
Numeric controls use `FProperty::GetNumericMetadata()` when present and
apply their own defaults otherwise. Runtime authoring rules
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
their enclosing groups. Structural changes rebuild the affected collection branch on refresh.
Both views submit array and map mutations through shared collection handles.

Mona shows the map count and Add action even for an empty map.
For a selection, **Common keys** counts the intersection. A key used by
even one target blocks insertion or a conflicting rename. Each entry
has a Remove action and separate typed key and value rows for supported
fields. A numeric key gesture defers row refresh until settlement. Report collisions
without replacing an existing entry.
See the
[property editing pipeline](ReflectedPropertyEditing.md#container-edits).

## Reference Controls

Mona reference controls use [AssetPicker](../../../../Engine/Source/Editor/DurinEd/Public/Asset/AssetPicker.h)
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

The [reference popup](../../../../Engine/Source/Editor/DurinEd/Private/PropertyEditor/MReferencePopup.cpp)
owns the search session and its results outside the property layout. It
focuses search on open. Arrow keys move the highlight, Enter or a click
commits one result, and Escape cancels. Visible asset previews use the
[shared thumbnail pool](../Assets/AssetThumbnails.md). The display name
and path are separate from the identity used for assignment.

The Mona reference field accepts the primary selected Actor or the first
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
- `Engine/Source/Editor/DurinEd/Private/PropertyEditor/MDetailsTree.cpp`
- `Engine/Source/Editor/DurinEd/Private/PropertyEditor/DetailLayoutBuilder.cpp`
- `Engine/Source/Editor/DurinEd/Public/PropertyEditor/DetailCustomization.h`
- `Engine/Source/Editor/DurinEd/Public/PropertyEditor/DetailTreeNode.h`
- `Engine/Tests/Native/EngineTests/Private/Editor/DetailCustomizationTests.cpp`

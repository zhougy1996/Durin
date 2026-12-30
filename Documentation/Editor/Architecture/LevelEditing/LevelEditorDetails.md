# Level Editor Details

Summary: Define Actor/Component inspection targets, component aggregation, generated-component admission, and material-slot editing.

Modules: LevelEditor, DurinEd, Engine, Mona

Last reviewed: 2026-12-30

## Host Ownership

Level Editor owns selection, search, and identity controls. Its shared
`IMonaDetailsView` owns property interaction state. `FLevelDetailHostContext`
supplies scene services and per-layout `ComponentDetailsTargets` during
[layout construction](../PropertyEditing/PropertyDetailsViews.md#object-view-customization).

## Retained component pilot

The **Reset to default** arrow appears beside an editable value that differs from its resolved
default. The [shared property policy](../PropertyEditing/ReflectedPropertyEditing.md#edit-conditions-and-defaults)
distinguishes read-only, disabled and hidden fields. Generated components
and read-only worlds retain inspection and search. Their Mona Details
panels omit editing controls and history commands.

Choose **Lock** in the header or **Lock Details** in a reference row's **…** menu to keep inspecting
the current owner while selecting another Actor. Component switches stay
local while locked. **Use Selected** reads the primary Actor from the live
selection. Click **Locked** to resume following selection. Losing the
inspected target releases the lock. **Browse to Target** frames an Actor
or opens the Content Browser and scrolls to the referenced asset.

The panel binds the shared editor style source. Standalone tests can install a local publisher. The selection summary and top-level categories use Heading. The form reflows the existing name, value and reset widgets at the [panel breakpoints](../../Design/MonaEditorStyle.md#level-panels). The retained property layout marks intrinsic vectors and the rotation adapter as component groups. Each coordinate keeps its own handle and edit session. The trailing reset button uses the parent property handle to restore all axes in one transaction. Right-click a changed coordinate to restore just that axis. A width change updates grid slots in place and requests a reveal for the current focus. It preserves expansion, filtering and popup ownership. Field controls inherit their [typed surface roles](../../../Runtime/Application/MonaWidgets.md#typed-styles-and-surface-themes). Replacing a palette preserves the current binding, selection, drag preview and transaction. Presentation changes must never publish a property notification or append history. The [headless drag regression](../../../../Engine/Tests/Native/EngineTests/Private/Viewport/DetailsSelectionTests.cpp) swaps the pressed brush during a captured preview and checks both guarantees before cancelling the edit.

**Window → Details** opens or focuses the [Details panel](../../../../Engine/Source/Editor/LevelEditor/Private/Panels/MonaDetails.cpp). Select an Actor in the Outliner or viewport. Double-click the Actor title or focus it and press F2 to rename a single Actor. Enter submits through the same workspace rename command as the Outliner. Escape cancels the draft. Undo restores the previous label.

The first row represents the Actor and shows a muted **Self** caption when space permits. The tree nests scene components under their attachment parents within this Actor. Other live components appear directly under the Actor. Expand or collapse branches and use the arrow keys to navigate. The tree initially fits one to five rows according to the available height. Selecting the Actor clears the explicit component, even when it has a scene root. A single Actor exposes its aggregate layout. Selecting a component shows its own layout. Generated components and read-only worlds block editing.

Drag the horizontal divider below the tree to adjust its height. Escape or
capture loss cancels the drag. Releasing the divider saves the height as a fraction
of the Details panel in the Level Editor workspace. Double-click the divider
to restore automatic sizing. Both modes survive editor restarts. The dock limits the visible height to leave room for
property controls. An independent table scroll bar appears on overflow.

Use the magnifier beside the Actor title or **Search Components** in the compact actions menu to toggle the component search field. Closing the field clears its query.

**Search Components** matches a substring in the component name or displayed
class name, ignoring ASCII case. Matching paths open temporarily. Direct
matches highlight the substring in the name or, for a class-only match, in
a temporary type caption. Ancestors remain unmarked. Clear the query
to recover the prior branches and scroll anchor. The property search below
the divider remains independent. Filtering leaves the inspected selection
intact. Commands acting on a selected group require the whole group to be
visible during search. Switching Actors or adding a component clears the
query so that the new target is visible.

While Details is open, each Actor retains its collapsed branches and first
visible component, including the offset within its row. Rebuilding resolves
these keys against the new tree. If the top component disappears, the tree
clamps the old offset to the remaining rows. Returning through the Outliner
keeps the reading position. Selecting a hidden component reveals its path.
Collapsing a branch hides its highlights and preserves the inspected objects.

For commands issued from this tree, Details associates the selection before
and after a component edit with its transaction ID. Successful undo restores
the previous selection and scroll anchor. Redo selects the resulting objects.
Both restore the primary component when still valid. Replay
only updates a panel inspecting the same single Actor. A locked panel keeps
its selection local. Closing Details clears these snapshots. They use object
keys and never match a new component by name or row number.

Use **+ Add** on a single editable Actor to search registered, constructible
component classes. Camera, Collision, Gameplay, Lights, Rendering and Scene
group available types by ancestry. Search matches both category and type
names. Empty groups disappear. Selecting a result reveals the new instance
and selects its default name for inline editing. Enter accepts the name.
Escape or moving focus away keeps the new component with its default name.
Undo removes the component in one step and redo restores its accepted name.
A later F2 rename is a separate edit. Paste and Duplicate keep their group
selection without starting a rename. Scene components attach to the inspected scene component or the Actor root.
The first scene component on a rootless Actor becomes its root.

Right-click **(Self)** to add or paste a component, including on an empty
editable Actor. Component rows offer **Add Component**, **Rename**, **Copy**,
**Paste**, **Duplicate**, **Make Root**, **Detach (Keep World)** and **Delete**
as applicable. Right-clicking a selected row targets the group for Copy,
Duplicate, Detach and Delete. Right-clicking outside the group targets that
row alone. Deletion requires an instance. Duplication
also excludes the root. Camera, light and mesh rows have class icons.

The component tree uses the same [row, menu and selection controls](../../../Runtime/Application/MonaWidgets.md#owner-controlled-selection) as the Outliner. The view keeps its range anchor when the inspector rebuilds for another component in the same hierarchy. It reports selection on release or before dragging. Ctrl-click toggles a component. Shift-click adds a visible range. Shift navigation replaces the range. Ctrl+A selects visible editable rows.
The inspector shows common properties, retaining one primary component for
the level selection or panel lock. Selecting **(Self)** clears the group.
Generated components remain individually inspectable. Rename and Make Root
require a single target.

With tree focus, Ctrl+D duplicates exactly the selected instances and selects
their copies. A child follows its parent's duplicate when both are selected.
Other copies retain the original parent or detached state. The operation
remaps references within the selection and leaves the clipboard intact.
Delete or Backspace removes only the selected instances. Surviving direct
children detach in world space. A group containing an ineligible member
is rejected as a whole. Each batch takes one undo step.

With tree focus, Ctrl+C takes one snapshot of the selected components and
their editable descendants on the same Actor, including collapsed branches.
Overlapping branches appear once. Ctrl+V pastes under the primary scene
component or the Actor root. Menu paste targets the clicked row. On an empty
Actor the first pasted scene component becomes the root. The editor clipboard
supports other Actors in the same Level. Copy records no history.

Snapshot creation and paste each duplicate all components and owned objects
in one identity map. Serialized object references between branches resolve
to their new counterparts. Parent indices restore internal attachments in
parent-first order with the original relative transforms. Paste assigns
unique names, selects the pasted group and records one undoable edit.

**Root** marks the scene component supplying the Actor transform. Choose
**Make Root** on an eligible scene component to promote it. The previous
root becomes its child. Both retain their world transforms and the new
root inherits the Actor's external attachment. Dragging a single component onto the root
offers **Make Root** and, when it changes the parent, **Attach to Root**.
The drag tooltip explains the proposed operation or why a drop is invalid.

Drag selected non-root scene components onto another scene component of
the same Actor to change parents, or onto **(Self)** to detach. Both preserve
world transforms and move only the outermost selected branches. Dropping
a group on the root attaches those branches directly. The tooltip counts
branches whose parent would change. Preview and submission share
`DEditorActorSubsystem::GetReparentRoots` and validate every member. Cycles, self-attachment,
generated targets and cross-Actor moves are rejected. See
[component structure history](#component-structure-history) for replay.

Press **F2** on a single editable component or choose **Rename** from its
context menu. The name is selected in place. The icon, indentation and root
badge stay visible. Enter commits through the workspace's
[component rename transaction](#component-structure-history). An empty
or whitespace-only name keeps the field open for correction. Escape or
moving focus away discards the draft, as in the Outliner. Enter and Escape
return focus to the tree. Refreshing the same Actor preserves keyboard focus
if the tree owned it, including during undo and redo. Recycling a row or
replacing its component never redirects the draft to a different object.

The Outliner and Details share `MLevelRenameEntry`. The component tree binds
its own `FUICommandList` under the workspace history actions. Copy, Paste,
Duplicate and Delete reuse Level Editor command handles. The Components
binding context owns Rename, Backspace, Add, Detach, Make Root and Select All.
The tree reads the active Select All chord through Mona's selection behavior.
Menu entries show the active shortcuts and use the same command bindings and
eligibility checks as the keyboard, with a captured row target. The focused
name field handles clipboard and text history locally.

With several Actors selected, Mona shows their count and the [common property rows](../PropertyEditing/ReflectedPropertyEditing.md#multiple-objects) from their registered layouts. A shared root transform edits each Actor's own component. The component tree returns with single selection. Search and locking cover the full selection. Replacing any selected Actor retires the previous controls, even when the primary Actor stays selected.

[Dynamic array rows](../PropertyEditing/ReflectedPropertyEditing.md#container-edits) show the length range for a mixed selection. **Add** appends one default item per owner. **Clear** empties all selected arrays. When lengths agree, edit a common index or use **Insert**, **Remove**, **Up** and **Down**. Each command creates at most one history entry. Changing any owner's structure invalidates old controls, including after a same-length move.

Maps show only keys present in all targets. Editing a value, renaming a key, adding an entry or removing a common entry updates the selection in one transaction. Sky light, cloud and spline mesh diagnostics identify each target. **Clear All Overrides** clears the selected mesh components together, including dormant overrides. Individual material pickers, spline editing and sky light recapture require a single target.

Different values display a dash in the checkbox or **Multiple Values**. Activating a mixed checkbox requests unchecked for all targets. Undo restores the distinct values. Type an absolute number to replace the selected values. Multi-object numeric rows disable dragging even when all values agree. A field hidden on any target stays hidden. A disabled or read-only target prevents a batch write.

[DetailsPanelTargeting](../../../../Engine/Source/Editor/LevelEditor/Private/Panels/DetailsPanelTargeting.cpp) resolves the primary Actor, component ownership and write access for both panels from the workspace selection set. Drawing or reopening a panel preserves an explicit component choice. The panel keeps object keys for the displayed choices, settles active edits and checks the target again after handoff. A stale tree cannot select a replacement by index. Switching targets cancels outstanding previews before rebuilding the form. Selection alone creates no property transaction.

`FMonaDetails` supplies the selection, lock, component tree, workspace commands and `FLevelDetailHostContext` to the [DurinEd view](../PropertyEditing/PropertyDetailsViews.md#mona-view). The view caches each object's layout with its registered customizations and default properties. [Actor aggregation](#actor-and-component-targets) determines the root transform and child layouts. The Mona tree reads the filtered nodes directly. DurinEd binds [property controls](../PropertyEditing/ReflectedPropertyEditing.md#retained-property-rows) when a row mounts. Component, category and member groups form nested branches. Each panel remembers expansion by inspected class and group identifiers until close. Categories start with their declared collapse state. Search opens matching paths temporarily and leaves saved expansion unchanged. Relative location, rotation, scale and camera settings expand through shared struct child handles. Rotation displays X (Roll), Y (Pitch) and Z (Yaw) in degrees. Tooltips retain the angle names. Each angle uses the [quaternion projection](../PropertyEditing/ReflectedPropertyEditing.md#quaternion-editing) for preview, reset and history.

LevelEditor supplies Mona widgets for all of its custom rows. The shared [custom row declarations](../PropertyEditing/PropertyDetailsViews.md#object-view-customization) supply sky light diagnostics and recapture, cloud status, spline point controls, spline mesh output and material slots. Spline edits check the evaluation snapshot and selected points before dispatching an existing spline command. Numeric spline drafts commit on acceptance. Material pickers use the shared reference control and material slot model. Clear resets the selected override to the inherited material. A mesh swap, slot change or history replay that changes the displayed bindings retires the old commands.

Actor layouts and the component tree track the Actor's component revision and the object array's membership and name revisions. A changed revision triggers comparison of the relevant component identities, names and order before reuse. Unrelated object churn can trigger a check without rebuilding the form. The aggregate layout also checks the root directly and excludes generated components. The tree includes live generated components. It checks the Actor label and attachment parents independently because reattaching a component can preserve membership.

The fixed search box applies its draft to the [shared filter](../PropertyEditing/PropertyDetailsViews.md#layout-cache-and-search). Only the scrollable results change during typing. Escape restores the committed query. The panel checks layout dependencies before refreshing or accepting edits. Each result reads and writes its actual owner, so editing a child through the Actor leaves workspace selection intact.

Both Details paths use the same [unit and step helpers](../../../../Engine/Source/Editor/DurinEd/Private/PropertyEditor/PropertyNumberMetadata.h). The [value-widget factory](../../../../Engine/Source/Editor/DurinEd/Private/PropertyEditor/PropertyEditorFactory.cpp) visits the resolved binding once per row. It creates an MNumericDrag, MCheckBox, MComboBox or a shared [MObjectReference](../../../../Engine/Source/Editor/DurinEd/Public/PropertyEditor/MObjectReference.h). Open a hard, soft or weak reference to search for compatible assets. Actor fields search the inspected world. See [reference controls](../PropertyEditing/PropertyDetailsViews.md#reference-controls) for validation and lifetime rules. Soft references offer a separate Load action. Refine the query when more than 64 results match. Clear submits an empty reference. Numeric values keep a separate units slot. Axis captions stay inside the spin control. Scalar and read-only values share the same name column. Reference controls give the current target a full row above the action buttons. A pointer hit can resolve to a descendant, so identify the field by walking its parent path. Numeric input uses the existing [preview session](../PropertyEditing/ReflectedPropertyEditing.md#edit-session-lifecycle). A location proposal updates one coordinate in a fresh detached vector. The handle targets the reflected coordinate so cancelling restores just that axis. Display precision never defines the undo boundary. A typed draft stays in the widget until acceptance. Begin rechecks the target and original value, then PreviewText requests a direct numeric write. Drag and arrow previews use slider guidance.

A checkbox activation and a confirmed enum choice each request one typed write. Both controls use composed children and a shared press policy. Widget enablement governs input. The adapter still checks the current selection, edit permission and generation at submission. A rejected request leaves the accepted value and history intact. Combo options use the [root popup layer](../../../Runtime/Application/MonaWidgets.md#common-controls) and leave surrounding rows in place. Move the highlight with the arrow keys, confirm with Enter or Space, and dismiss with Escape. Moving focus away or losing capture discards the highlight. The adapter maps indices back to the current binding's option records. A silent display update never invokes a submission callback.

On release the accepted net change joins the current transaction or creates one independent record. Escape, capture loss, deactivation and panel close cancel the preview. The level toolkit settles edits before component deletion and map teardown. Saving the current level requests commit on a still-current target. The panel's buttons and unhandled Ctrl+Z and Ctrl+Y shortcuts share the owning toolkit's history commands. Numeric text keeps local undo and redo even when its history is exhausted. A captured slider blocks workspace replay from the form.

The toolkit updates [Details](../PropertyEditing/PropertyDetailsViews.md#mona-view) after viewport finalization and active-world synchronization. Passive updates never append a transaction.

Direct setters such as viewport gizmo writes can bypass property notifications.
[Retained rows](../PropertyEditing/ReflectedPropertyEditing.md#retained-property-rows) update controls silently. Readable locked fields use passive labels. Changes in availability or permission replace the displayed rows while preserving the property maps.
Moving a parent alone leaves the child's relative coordinates unchanged. Gizmo history restores world transforms, so replay after a parent move can change the relative coordinates shown by Details.

## Actor And Component Targets

Enable **Advanced** or search for **Tags** or **Tick** to edit Actor
markers or inspect the read-only tick group. **Is Spatially Loaded** appears only when
the Actor's world has a World Partition. Changing that state invalidates
the cached Actor layout.

Transform stays first. Lights put intensity and color before shadow settings.
Sky lights put intensity and source before capture. Cameras put projection
and view distance before post processing. Volumetric clouds put activation
and layer settings before density inputs.

Actor `FinalizeDetails()` aggregates child layouts after customization target
declarations. `ComponentDetailsTargets` chooses authored components, and an
empty list disables aggregation. Omit the list to include all authored
components. Drop foreign, duplicate, and generated targets. Show the root
transform once and wrap groups in component labels only when there are multiple
groups. Child layouts preserve component customizations and skip transient default
rows. Edits target the component through the same view and history.

Validate the root and ordered component identities, names, and classes before
reusing an Actor layout, including after Undo/Redo. Matching a component name
or class exposes its whole group. Changes to material slot names or binding
sources invalidate search results independently of the layout.

Actor selection displays aggregated Details even without a root. Explicit
component selection uses a separate page, with generated components read-only.
Fall back to the Actor when the inspected component is no longer owned and
reconcile the current edit through owner-context handling.

## Component Structure History

The component tree routes component addition, deletion, duplication, renaming,
pasting, root promotion and reparenting through the host's `DEditorActorSubsystem` and application transactor.
Each operation joins one application scope, with package dirty-state tracking and
preflight rejection before writes. Generated components, read-only targets,
and actors participating in play are rejected. Deletion and duplication require
instance membership; duplication also rejects the root component.

Removal unregisters and uninitializes the component, routes its destruction
notification, removes authored/owned/instance membership, and clears its root
role when applicable. Scene children detach with their world transforms intact.
The record retains the exact component and captured references; absent objects are transient and excluded from package capture.
Undo restores membership order, root role, parent/child attachments and relative
transforms before restoring the previous registration state. Older property
records therefore continue to resolve the same object. Discarding history lets
an absent component be collected normally.

The owner and component are captured before the membership write. The new
component already has the Instance creation method when captured. GC follows the recorded references. Outer-only children may expire. If a callback removes the component or retires its owner, the
subsystem reports that publication failed. Replay suppresses incidental package dirty marks
so rejected operations preserve the original dirty bit.

Duplication uses the ordinary object-graph duplication pipeline, including owned
subobject remapping and `PostLoad` derived-state rebuilding. Copied fields and
attachment state are prepared before the first creation/registration callbacks.
An unattached source stays unattached with its authored world transform. These
operations share the lifecycle-preserving `AActor::SetInstanceComponentPresence`
primitive; ordinary runtime destruction retains its terminal garbage semantics.

For the first name after Add, DurinEd identifies the standalone creation
record by history ID, transaction ID and component key. The editor closes
the recording before the user types. When the original component still has
its default name and creation is the latest undoable entry with no redo
branch, the component's whole-object record captures the accepted name as
the inverse during undo. Intervening edits or a different history cause a
normal rename transaction instead. No other operation joins an open Add
transaction while the user edits the draft.

Rename uses the shared whole-object record and metadata replay. Initial name
allocation avoids all live siblings, including inactive components retained by
history. Replay restores the recorded component name and Outer. A live sibling occupying
that name receives a unique name in the same Outer.
Live native components, including the root, can be renamed; template objects
cannot. Name changes preserve root/ownership roles and render registration.
Ordinary historical fields may restore on a retained absent owner, without
reactivating it or rerunning new-edit admission. An unpublished Actor reconciles its restored instance list and native ownership while its tick and components remain inactive.

Reparenting opens a scope and captures the moved component before preserving its
world transform under the destination. Actor attachment captures the moved roots
after validating the batch. Undo restores the saved parent and relative transform
even after an external edit. Replay checks the destination graph for cycles and
reconciles reverse links during completion.
The Actor completion hook validates native instance membership after ordered replay.
No-op renames and reparenting create no history entry. Both commands participate
in package saved revisions without manual saved-state invalidation.

Actor Label uses transactional string storage and the ordinary
Modify/set/property-notification flow. Label-only edits refresh the Outliner
without reconstruction. Creation and duplication use `SetInitialActorLabel`
before publication; internal Name and display Label remain independent. See
[Level naming](../../../Runtime/World/LevelSystem.md) and the
[business-consumer history audit](../Transactions/Transactors.md#structural-history-and-barriers).

## Generated Components

Generated components are inspection-only derived state. Selecting one keeps its
tree row visible but presents a read-only Details view; rename, duplication,
deletion, reordering, reparenting, drag/drop, and direct property proposals are
disabled. Domain owners may expose a redirect action instead. `ASplineMeshActor`
uses `Edit Owning Spline`, returning selection and editing authority to its
persistent Spline root while the generated segment remains non-transactional
and non-serializable.

## Material Slots

The static-mesh customization hides the raw positional `OverrideMaterials`
collection. It emits exactly one fixed row per current mesh-owned slot, labeled
by stable index and user-facing slot name, with resolved source, a material-
interface picker, Reset when an override exists, and Clear All when any visible
or dormant entry is stored. Structural array controls and dormant rows are not
exposed; StaticMesh slot orphans do not exist.

Slot assignment, replacement, and reset snapshot the reflected collection root,
locate the positional entry in draft storage, and use the fixed-width slot index
as the logical transaction identity. Clear All edits the same root as a whole.
Storage validation, dormant entries, and canonical material binding are owned by
[Material system](../../../Runtime/Rendering/Materials/MaterialSystem.md#renderer-boundary).

## Related Documentation

- [Spline authoring and index selection](../../../Runtime/World/SplineSystem.md#level-editor-authoring)
- [Viewport editing](ViewportEditing.md)

## Related Code

- `Engine/Source/Editor/LevelEditor/Public/LevelDetailCustomization.h`
- `Engine/Source/Editor/LevelEditor/Private/Panels/MonaDetails.cpp`
- `Engine/Source/Editor/LevelEditor/Private/Customizations/SplineEditorCustomizations.cpp`

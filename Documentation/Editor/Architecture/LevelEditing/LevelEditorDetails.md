# Level Editor Details

Summary: Define Actor/Component inspection targets, component aggregation, generated-component admission, and material-slot editing.

Modules: LevelEditor, DurinEd, Engine, Mona

Last reviewed: 2026-12-26

## Host Ownership

Level Editor owns selection, search, and identity controls. Its shared
`IDetailsView` owns property interaction state. `FLevelDetailHostContext`
supplies scene services and per-layout `ComponentDetailsTargets` during
[layout construction](../PropertyEditing/PropertyDetailsViews.md#object-view-customization).

## Retained component pilot

The **Reset to default** arrow appears beside an editable value that differs from its resolved
default. The [shared property policy](../PropertyEditing/ReflectedPropertyEditing.md#edit-conditions-and-defaults)
distinguishes read-only, disabled and hidden fields. Generated components
and read-only worlds retain inspection and search. Their Mona Details
panels omit editing controls and history commands.

Choose **Lock Details** in a reference row's **…** menu to keep inspecting
the current owner while selecting another Actor. Component switches stay
local while locked. **Use Selected** reads the primary Actor from the live
selection. **Unlock Details** resumes following selection. Losing the
inspected target releases the lock. **Browse to Target** frames an Actor
or opens the Content Browser and scrolls to the referenced asset.

The companion binds the shared editor style source. Standalone tests can install a local publisher. The title and top-level categories use Heading. The form reflows the existing name, value and reset widgets at the [panel breakpoints](../../Design/MonaEditorStyle.md#level-panels). The retained property layout marks intrinsic vectors and the rotation adapter as component groups. Each coordinate keeps its own handle, edit session and reset action. A width change updates grid slots in place and requests a reveal for the current focus. It preserves expansion, filtering and popup ownership. Field controls inherit their [typed surface roles](../../../Runtime/Application/MonaWidgets.md#typed-styles-and-surface-themes). Replacing a palette preserves the current binding, selection, drag preview and transaction. Presentation changes must never publish a property notification or append history. The [headless drag regression](../../../../Engine/Tests/Native/EngineTests/Private/Viewport/DetailsSelectionTests.cpp) swaps the pressed brush during a captured preview and checks both guarantees before cancelling the edit.

In the Windows Level Editor, **Window → Panels → Mona Details** opens or focuses a [native companion](../../../../Engine/Source/Editor/LevelEditor/Private/Panels/MonaDetails.cpp) owned by the main editor window. The existing Details panel remains the default. Select an Actor in the Outliner or viewport. The companion displays its label and offers **Inspect** for switching between the Actor and its live components. Selecting the Actor clears the explicit component, even when it has a scene root. A single Actor exposes its aggregate layout. Selecting a component shows its own layout. Generated components and read-only worlds block editing.

For an editable component, choose **Rename** beside **Inspect** or press
**F2** with the picker focused. The Mona workspace selects the current name.
Enter or **Rename** submits the draft. Escape cancels it. The Level Editor
checks the original level, owner, component and name before calling the
[component rename transaction](#component-structure-history). A removed or
replaced component cannot redirect a rename to its owner or another component.
The immediate component tree opens the same form.

With several Actors selected, Mona shows their count and the [common property rows](../PropertyEditing/ReflectedPropertyEditing.md#multiple-objects) from their registered layouts. A shared root transform edits each Actor's own component. The component picker returns with single selection. Search and locking cover the full selection. Replacing any selected Actor retires the previous controls, even when the primary Actor stays selected.

[Dynamic array rows](../PropertyEditing/ReflectedPropertyEditing.md#container-edits) show the length range for a mixed selection. **Add** appends one default item per owner. **Clear** empties all selected arrays. When lengths agree, edit a common index or use **Insert**, **Remove**, **Up** and **Down**. Each command creates at most one history entry. Changing any owner's structure invalidates old controls, including after a same-length move.

Maps show only keys present in all targets. Editing a value, renaming a key, adding an entry or removing a common entry updates the selection in one transaction. Sky light, cloud and spline mesh diagnostics identify each target. **Clear All Overrides** clears the selected mesh components together, including dormant overrides. Individual material pickers, spline editing and sky light recapture require a single target.

Different values display a dash in the checkbox or **Multiple Values**. Activating a mixed checkbox requests unchecked for all targets. Undo restores the distinct values. Type an absolute number to replace the selected values. Multi-object numeric rows disable dragging even when all values agree. A field hidden on any target stays hidden. A disabled or read-only target prevents a batch write. The ImGui volume switches use the same typed batch setter.

[DetailsPanelTargeting](../../../../Engine/Source/Editor/LevelEditor/Private/Panels/DetailsPanelTargeting.cpp) resolves the primary Actor, component ownership and write access for both panels from the workspace selection set. Drawing or reopening a panel preserves an explicit component choice. The companion keeps object keys for the displayed choices, settles active edits and checks the target again after handoff. A stale menu cannot select a replacement by index. Switching targets cancels outstanding previews before rebuilding the form. Selection alone creates no property transaction.

`FMonaDetails` supplies the selection, lock, component picker, workspace commands and `FLevelDetailHostContext` to the [DurinEd view](../PropertyEditing/PropertyDetailsViews.md#mona-view). The view caches each object's layout with its registered customizations and default properties. [Actor aggregation](#actor-and-component-targets) determines the root transform and child layouts. DurinEd projects [supported retained rows](../PropertyEditing/ReflectedPropertyEditing.md#retained-property-rows) from the visible layout. Component, category and member groups form nested branches. Each panel remembers expansion by inspected class and group identifiers until close. Categories start with their declared collapse state. Search opens matching paths temporarily and leaves saved expansion unchanged. Relative location, rotation, scale and camera settings expand through shared struct child handles. Rotation shows Roll, Pitch and Yaw in degrees. Each angle uses the [quaternion projection](../PropertyEditing/ReflectedPropertyEditing.md#quaternion-editing) for preview, reset and history.

The shared [custom row declarations](../PropertyEditing/PropertyDetailsViews.md#object-view-customization) supply sky light diagnostics and recapture, cloud status, spline point controls, spline mesh output and material slots. Spline edits check the evaluation snapshot and selected points before dispatching an existing spline command. Numeric spline drafts commit on acceptance. Material pickers use the shared reference control and material slot model. Clear resets the selected override to the inherited material. A mesh swap, slot change or history replay that changes the displayed bindings retires the old commands.

Actor layouts and the component picker track the Actor's component revision and the object array's membership and name revisions. A changed revision triggers comparison of the relevant component identities, names and order before reuse. Unrelated object churn can trigger a check without rebuilding the form. The aggregate layout also checks the root directly and excludes generated components. The picker includes live generated components and checks the Actor label independently.

The fixed search box applies its draft to the [shared filter](../PropertyEditing/PropertyDetailsViews.md#layout-cache-and-search). Only the scrollable results change during typing. Escape restores the committed query. The companion checks layout dependencies before refreshing or accepting edits. Each result reads and writes its actual owner, so editing a child through the Actor leaves workspace selection intact.

Both Details paths use the same [unit and step helpers](../../../../Engine/Source/Editor/DurinEd/Private/PropertyEditor/PropertyNumberMetadata.h). The [value-widget factory](../../../../Engine/Source/Editor/DurinEd/Private/PropertyEditor/MDetailsViewBase.cpp) visits the resolved binding once per row. It creates an MNumericDrag, MCheckBox, MComboBox or a shared [MObjectReference](../../../../Engine/Source/Editor/DurinEd/Public/PropertyEditor/MObjectReference.h). Open a hard, soft or weak reference to search for compatible assets. Actor fields search the inspected world. See [reference controls](../PropertyEditing/PropertyDetailsViews.md#reference-controls) for validation and lifetime rules. Soft references offer a separate Load action. Refine the query when more than 64 results match. Clear submits an empty reference. Numeric values keep a separate units slot. Axis captions stay inside the spin control. Scalar and read-only values share the same name column. Reference controls give the current target a full row above the action buttons. A pointer hit can resolve to a descendant, so identify the field by walking its parent path. Numeric input uses the existing [preview session](../PropertyEditing/ReflectedPropertyEditing.md#edit-session-lifecycle). A location proposal updates one coordinate in a fresh detached vector. The handle targets the reflected coordinate so cancelling restores just that axis. Display precision never defines the undo boundary. A typed draft stays in the widget until acceptance. Begin rechecks the target and original value, then PreviewText requests a direct numeric write. Drag and arrow previews use slider guidance.

A checkbox activation and a confirmed enum choice each request one typed write. Both controls use composed children and a shared press policy. Widget enablement governs input. The adapter still checks the current selection, edit permission and generation at submission. A rejected request leaves the accepted value and history intact. Combo options use the [root popup layer](../../../Runtime/Application/MonaWidgets.md#common-controls) and leave surrounding rows in place. Move the highlight with the arrow keys, confirm with Enter or Space, and dismiss with Escape. Moving focus away or losing capture discards the highlight. The adapter maps indices back to the current binding's option records. A silent display update never invokes a submission callback.

The DurinEd view forwards object changes and history replay to `FRetainedPropertyRefresh`. Each registered callback may only display a value. Editing or rebuilding inside that callback would invalidate the ongoing refresh. Clear pending updates and bindings when replacing the form, and remove listeners on close. A generation check rejects callbacks from retired rows.

On release the accepted net change joins the current transaction or creates one independent record. Escape, capture loss, deactivation and companion close cancel the preview. The level toolkit settles edits before component deletion and map teardown. Saving the current level requests commit on a still-current target. The companion's buttons and unhandled Ctrl+Z and Ctrl+Y shortcuts share the owning toolkit's history commands. Numeric text keeps local undo and redo even when its history is exhausted. A captured slider blocks workspace replay from the form.

The toolkit refreshes the companion after viewport finalization and immediate property edits. When the workspace tab is hidden, an open companion still follows active-world synchronization. Passive refresh never appends a transaction.

Direct setters such as viewport gizmo writes can bypass property notifications.
[Retained rows](../PropertyEditing/ReflectedPropertyEditing.md#retained-property-rows) sample their handles directly and update controls silently. Readable locked fields use passive labels. A change in availability or permission requests a form rebuild after refresh. If an owner revokes write permission during preview, the session reports the loss and retains the published change for undo.
Moving a parent alone leaves the child's relative coordinates unchanged. Gizmo history restores world transforms, so replay after a parent move can change the relative coordinates shown by Details.

## Actor And Component Targets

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
and reparenting through the host's `DEditorActorSubsystem` and application transactor.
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
- `Engine/Source/Editor/LevelEditor/Private/Panels/DetailsPanel.cpp`
- `Engine/Source/Editor/LevelEditor/Private/Customizations/SplineEditorCustomizations.cpp`

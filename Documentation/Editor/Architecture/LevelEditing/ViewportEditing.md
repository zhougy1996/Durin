# Viewport Editing Architecture

Summary: Define editor viewport ownership, selection, gizmos, interaction, and scene mutation.

Modules: LevelEditor, DurinEd, Engine

The Level Editor separates shared camera navigation from contextual content
editing. Each host’s asset editor subsystem owns the mode registry. Its mode manager
owns the active instance. Each Scene Viewport
owns its selection view and transform interaction.
The ordinary C++ types described below are owned by
`Durin::LevelEditor`; Actors, Components, Worlds, and other reflected
runtime types retain their `Durin` identities.

## Ownership

```text
Reflected DEdMode subclasses
  publish mode information on their class default objects
            |
            v
FSceneViewportPanel (one workspace viewport)
  uses host-owned FEditorModeTools
  owns FLevelEditorViewportClient and DCombinedTransformGizmo
  owns FViewportPickingService through its viewport client
            |
            +--> active DEdMode instance
            +--> shared FLevelEditorContext selection
            +--> shared FLevelEditorContext picking scene index
```

Each concrete `DEdMode` supplies its stable ID, display name, and priority through
`GetModeInfo()` on its class default object. After the EditorReady modules load and before workspaces open, the host
`DAssetEditorSubsystem` indexes the reflected mode classes by ID using weak references. It skips classes without a published
default object, unavailable providers, and empty or duplicate identities.
`GetAvailableModes()` evaluates `CanActivate` against the current editor and sorts
by descending priority and then by ID. Activation looks up the registered class
by ID and checks availability again. Synchronization checks the active class against the registered mode.

Each editor host owns one `FEditorModeTools`, shared by its viewport and file
utilities through `GLevelEditorModeTools(Editor)`. Select is the default mode.
The asset editor subsystem creates a fresh mode by ID. The manager holds it with
`TStrongObjectPtr` until replacement or deactivation.
Before calling the outgoing mode's `Exit()`, the manager asks its editor host to
finish the viewport drag. A mode switch commits a valid drag. Deactivation
requests rollback and keeps the mode active while restoration is pending.
`GLevelEditorModeTools(Editor)` is the shared access point and does not require an
open toolkit. `DeactivateAllModes()` exits active modes
and clears their context; loading calls it explicitly. Ordinary toolkit switching
retains modes. Toolkit closure deactivates modes before destroying panels, without changing
the engine World. The empty manager survives until its editor host is destroyed.

## Shared Selection

`FLevelEditorContext` is the authority for selected Actors, the selected
component, and component-owned sub-elements. Details, visualization, and edit
modes read and update the same state.

A selected component must belong to the primary selected Actor. A sub-element
must belong to that component and is identified by a typed handle containing an
element kind and index. Current kinds are point, segment,
arrive tangent, and leave tangent.

Changing world or level clears the entire selection. Actor changes and
component invalidation clear descendants. Component changes clear sub-elements.
Spline selection uses the current point or segment indices. Out-of-range
entries are discarded. Point insertion and deletion record the ordered selection
in the same transaction as the spline. Panels share the context's selection.

Native-construction `Generated` components remain visible in the Details
component tree for diagnostics, but the tree labels them read-only and disables
rename, duplicate, delete, reorder, reparent, drag/drop, and reflected property
editing. Their owning Actor remains the authoring authority. `ASplineMeshActor`
Details reports the generated-segment count and construction diagnostic and its
**Edit Spline** action selects the native spline root and explicitly activates
Spline mode. Viewport curve edits therefore mutate persistent spline points;
the generated segment set is reconciled synchronously by segment index.

### World Outliner hierarchy and selection

The immediate panel and Mona tree adapter use the same [hierarchy source](../../../../Engine/Source/Editor/LevelEditor/Private/Panels/WorldOutlinerHierarchy.cpp) with independent state per view. A game-thread `ActorHierarchyChanged` event names the affected level and carries an added, removed, moved, updated or full-refresh change. The actor pointer is borrowed for the callback. Queue object keys and resolve final membership at refresh. No callback mutates the tree being traversed.

Refresh after synchronizing the editor world. Changing the level retires its rows and pending changes. IDs are local to the source, nonzero and never recycled. Dense indices last only until the next publication. Same-level attachments take priority over folders. The model sorts folders first and breaks equal actor labels by ID. Search preserves ancestors and overrides expansion temporarily.

The editor publishes `ActorFolderChanged` for creation, rename, reparenting and deletion by stable folder GUID. Promoted folders report moves. For actor folder assignments only unattached roots need a projected move. Detachment already publishes its own move. The view coalesces actor keys and folder GUIDs separately and resolves final state at drain time. It cuts all affected edges before compacting removed rows, registers additions and inserts changed siblings in sort order. A folder created and deleted before publication leaves no row.

When level history restores the same actor membership in the same order, a `Restored` event asks views to compare folder records against their existing nodes. Individual actor restore notifications still apply. An actor removed by its own snapshot leaves a vacant slot in the pre-undo list so the level detects the membership change. Changed membership during level replay, more than 256 pending items, missing dependencies and unsafe incremental edits can require a full collection before another reader observes the model.

The immediate panel reads the model directly. Mona binds the level root to the same per-view model. The hierarchy owns the provider and supplies ordered direct children from the existing sibling lists. The tree keeps visible row metadata and an index without copying the complete hierarchy. Level and folder entries are excluded from actor ranges.

After draining changes and setting the filter, call the hierarchy's `RequestTreeRefresh` once for the view. With an unfiltered binding, a batch without removals that keeps every changed actor or folder in the same parent and sibling slot returns `Presentation`. Refresh the affected labels and styles directly. The binding and list index remain valid. Structural changes, search and level replacement revoke the previous binding. Destruction also revokes access. Unfiltered restoration reads the root, folder defaults and actor expansion overrides. When overrides cover the node count, walk the nodes and submit only open branches. Keep leaf overrides in the model so future attachments inherit expansion. Search records matching ancestor branches during filtering and restores only those paths. Forward the view's expansion callback to `RecordExpansion`. Only changes from the current unfiltered tree update durable expansion. Search opens matching paths temporarily. Reconcile selection after the [queued tree refresh](../../../Runtime/Application/MonaWidgets.md#tree-views) finishes.

The [tree selection adapter](../../../../Engine/Source/Editor/LevelEditor/Private/Panels/WorldOutlinerTreeSelection.h) accepts explicit gestures against the current binding. Never turn tree membership notifications into actor commands. The last acted-on actor anchors Shift even after a Ctrl deselection. The editor selection set owns membership and primary actor. Reconcile from that set after context pruning, which can occur without a gesture. An external pick may reveal its path once. Filtering and collapsing can hide highlights without clearing editor selection or issuing another reveal.

Use `FWorldOutlinerTreeSelection::Bind` for [owner-controlled selection](../../../Runtime/Application/MonaWidgets.md#owner-controlled-selection). Keep the bridge alive for the view and release it before the workspace context or hierarchy. It owns selection intent, projection and expansion callbacks. Call `SynchronizeIfNeeded` on panel refresh. Every applied Actor selection invalidates the projected count, including replacements and primary changes with equal membership size. Silent pruning can only shrink membership. Input and tree publication synchronize directly even when selection size stays fixed. Programmatic projection updates cursor, visible Actor membership and the local level or folder highlight together.

- Press an actor to replace selection. Ctrl toggles and Shift takes precedence for a visible range. An unmodified press on one member of a group defers replacement until release, even when the remaining actors are hidden. Drag detection cancels that replacement.
- Press a folder or level to clear shared selection and highlight the local row. Blank space clears both. Local highlights remain outside actor navigation and ranges. An external actor selection clears the local highlight.
- Expanders consume their own press. Search keeps its paths open and rejects individual expansion input. Re-expansion restores visible highlights from shared selection without reissuing commands.

### Retained World Outliner window

On Windows, **Window → Panels → Mona World Outliner** opens or focuses a [native companion](../../../../Engine/Source/Editor/LevelEditor/Private/Panels/MonaWorldOutliner.cpp). For automated startup set `DURIN_MONA_OUTLINER=1` before launching the editor. The immediate Outliner stays available and default. The companion shares editor selection, visibility, rename and [Actor edits](#outliner-actor-edits). It shows actor and selection counts, a read-only indicator when unavailable and an empty message for missing or filtered content. Both panels support [folder management](#outliner-folder-management). Both accept [hierarchy drops](#world-outliner-drag-commands) within their own UI host.

To return to ImGui, commit or cancel any draft, close the Mona companion and enable **Window → Panels → World Outliner** if hidden. Leave `DURIN_MONA_OUTLINER` unset on the next launch to avoid reopening the companion. Within the current editor session, check the same world, selected Actor, Details and undo history. Search, expansion and folder highlights belong to each view. Reopening Mona creates a fresh view.

Double-clicking the primary actor row runs Focus Selection. A folder row toggles expansion through the existing filtered tree policy. Rows act on release so a drag can cancel the gesture. The level viewport instead records the second press in a single input sample for picking and spline editing.

Type in Search to preview the current draft. Clear removes the filter. Expand all and Collapse all change the durable state restored after search. The search box keeps text input priority. The toolkit checks whether pending Details edits can settle before changing selection.

The [Level Editor toolkit](../../../../Engine/Source/Editor/LevelEditor/Private/FLevelEditorToolkit.cpp) owns the window controller. It refreshes after world and play synchronization, including when its own tab is hidden. Each opening has one retained root with its own hierarchy, selection bridge and search field. The tree sits inside `MTableView` for scrolling. Layout consumes queued projections. The projection callback reconciles selection before row realization, including when the visible order stays unchanged. A recycled row resolves its current ID, name, type, icon and visibility. Displayed rows check live visibility even without a hierarchy event. Closing drops the view bindings before the widget tree and native window, so reopening starts with a fresh model.

Activation focuses the tree by default. With default bindings Ctrl+F focuses search. Enter commits the filter and Escape cancels the draft. The next refresh returns focus to the tree if the field still has focus. Losing native focus cancels an uncommitted draft. With tree focus, a non-repeating plain F requests reveal of the primary Actor and invokes the viewport focus command without moving keyboard focus or clearing a filter.

Each toolkit owns one [FLevelEditorCommands](../../../../Engine/Source/Editor/LevelEditor/Private/Workspace/LevelEditorCommands.h) set. The LevelEditor context registers framing and Actor clipboard, duplicate and delete operations. Its Outliner child registers search, selection, toolbar, visibility and rename commands. Both Outliners and the scene viewport read the same active framing chord. Immediate menu hints come from these handles. The immediate context menu still frames the clicked row, which can differ from the primary selection. The viewport retains its own input sequence for component visualizers.

The retained tree has a [command list](../../../Runtime/Application/MonaWidgets.md#command-lists) with the panel as its enclosing scope. Search and toolbar commands belong to the panel. Only the focused tree imports framing, rename, visibility and Actor edit shortcuts. Framing checks the projection and requests reveal. Text entry keeps priority.

The panel inherits the owning toolkit's [history commands](../../../../Engine/Source/Editor/DurinEd/Public/Editor/EditorHistoryCommands.h). Ctrl+Z and Ctrl+Y invoke the same workspace undo and redo actions as the main menu and ImGui shortcuts. A focused text editor consumes its own history keys even with an empty text history. Active drag operations suppress workspace shortcuts.

Check `IsCurrentLevel` at input time, including after Details settles an edit. A PIE transition or level switch can invalidate the displayed world before the toolkit refreshes. External picks update highlights without writing selection back or clearing the selected component. If removal silently retires the cursor, use the surviving primary Actor.

### Outliner visibility

The Mona eye cell applies the inverse of the clicked Actor's visibility on pointer down. Clicking a selected Actor applies that state to the entire selection, including filtered Actors. Clicking an unselected Actor affects only that Actor and preserves the current selection. The cell leaves keyboard focus with the tree and holds no capture across recycling. The command validates the Actor key and level membership after settling Details.

The toolkit's [Outliner command list](../../../../Engine/Source/Editor/LevelEditor/Private/Workspace/LevelEditorCommands.cpp) owns ToggleVisibility and ShowAll for both panels. With tree focus, H hides a mixed or visible selection and shows an entirely hidden selection. Ctrl+H shows every Actor in the active level. The immediate context menus and Mona footer use the same commands. The footer returns focus to the tree. A filter limits presentation only.

Resolve against the workspace selection or level, independent of mounted rows. Check current world and edit capability at execution. Settle pending Details edits before starting history and abandon the command if the level or selected targets change. Ignore unchanged Actors. Record one transaction per effective batch using Modify and SetActorHiddenInGame so component visibility, package state and undo follow the Actor. Keep selection and hierarchy order unchanged. Read-only worlds cannot execute either command.

### Outliner rename

F2 targets the primary Actor or the locally selected folder or level root. The ImGui context menu targets the clicked row. Mona's Rename button uses the same selection as F2. Its panel-owned field selects the current name, survives row recycling and accepts Enter. Escape or focus transfer cancels. Rejection keeps the draft and reports the error. The ImGui modal retains its Rename and Cancel controls.

Both views capture the level key and an Actor object key or folder GUID. Only an explicitly empty GUID denotes the level root. A retired Actor key can never become a level rename. [CommitRename](../../../../Engine/Source/Editor/LevelEditor/Private/Workspace/LevelEditorCommands.cpp) checks the live target and edit capability, skips unchanged names, settles Details and rechecks the target before dispatch. Actor labels and folder names use the Actor subsystem's validation and transactions. Level names go through [RenameCurrentLevel](../../../../Engine/Source/Editor/LevelEditor/Private/FLevelEditorToolkit.cpp) and asset relocation. This requires a saved editable level. Neither view opens a second transaction.

### Outliner Actor edits

Right-click the level in Mona to search constructible Actor types or paste. ImGui lists the same types under Add Actors. Selection of a type rechecks the level and class, spawns at the identity transform and selects the result. Right-clicking a selected Actor keeps the group, including filtered members. Right-clicking another Actor replaces the selection. Ctrl+C, Ctrl+V and Ctrl+D use the [shared Actor clipboard](../../../../Engine/Source/Editor/DurinEd/Private/Actors/ActorCopy.cpp) and duplication paths. Only paste and duplicate select copies. Both views use the subsystem transaction for each mutation.

Delete opens a panel confirmation with the count and up to five names. Mona initially focuses Cancel. The [shared commands](../../../../Engine/Source/Editor/LevelEditor/Private/Workspace/LevelEditorCommands.cpp) compare the captured level and ordered Actor keys with current membership before confirmation and again after settling Details. Losing any target, changing the selection or entering read-only mode cancels the whole request. Successful deletion clears selection. The scene viewport keeps its own shortcut routing.

### Outliner folder management

Right-click a level or folder and choose New Folder. On an Actor, Create Folder from Selection uses the clicked Actor's effective folder, even when the primary Actor is elsewhere. All selected Actors participate, including filtered members. The [Actor subsystem](../../../../Engine/Source/Editor/DurinEd/Private/Actors/EditorActorSubsystem.cpp) moves their subtrees and preserves attachments. Creation and the move share one history entry.

The [shared commands](../../../../Engine/Source/Editor/LevelEditor/Private/Workspace/LevelEditorCommands.cpp) check the level, target and selection again after settling Details. Creation expands the parent, selects the new folder locally and starts [rename](#outliner-rename) by GUID. Escape keeps the generated name. A committed name change has its own undo step.

Delete Folder or Delete with a folder selected immediately removes that folder. The subsystem promotes its Actors and child folders to its parent and resolves sibling name conflicts. Undo restores the original structure. A stale folder action cannot fall through to Actor deletion. Actor deletion keeps its separate confirmation.

### World Outliner drag commands

The opt-in [drag adapter](../../../../Engine/Source/Editor/LevelEditor/Private/Panels/WorldOutlinerTreeDragDrop.h) maps [tree gestures](../../../Runtime/Application/MonaWidgets.md#tree-drag-and-reparenting) to [actor structure commands](#actor-structure-commands). Keep the binding alive for the editing view and release it before the hierarchy or workspace context. Both the tree registration and active gestures hold weak references to the adapter. The companion enables both drag initiation and drop reception in editable workspaces. The optional `SourceOnly` binding omits the receiver.

[Editor operations](../../../../Engine/Source/Editor/DurinEd/Public/Actors/SceneOutlinerDragDrop.h) carry the level key and immutable business identities. `FActorDragDropOp` captures the ordered object keys of all selected actors, including hidden actors. The pressed actor must belong to that selection. `FActorFolderDragDropOp` carries a folder GUID without changing actor selection. Neither uses tree row IDs as portable identity.

Both the immediate and retained adapters use [the hierarchy target](../../../../Engine/Source/Editor/LevelEditor/Private/Workspace/ActorHierarchyDropTarget.h). The sorted Outliner treats the full row as an onto target. The retained adapter checks its projection and resolves row IDs to Actor keys or folder GUIDs. Valid hover highlights the row, expands a collapsed branch after half a second and scrolls near the viewport edges. The immediate adapter captures an [in-process snapshot](../../../../Engine/Source/Editor/LevelEditor/Private/Panels/WorldOutlinerDragSnapshot.h) once per gesture, including the level, member count and original ordered selection or folder. It decodes the snapshot on delivery. The two hosts keep separate input transports.

Implement [ISceneOutlinerDropTarget](../../../../Engine/Source/Editor/DurinEd/Public/Actors/SceneOutlinerDropTarget.h) for a destination that consumes scene items. Bind the destination independently of the source. Both `Preview` and `Drop` resolve live objects and folder membership into a synchronous `FSceneOutlinerDragDropPayload`. Keep its references inside the callback. `ValidateDrop` returns a compatibility result without editing the model. `Drop` calls `OnDrop` only after a fresh successful check. No caller can submit a cached approval. A failed command reports `CommandFailed` and retains the command's diagnostic.

The hierarchy policy checks current level, edit access, selection order and subsystem eligibility. The receiver supplies transform rules. `FSceneOutlinerDragValidationInfo` maps outcomes to messages independently of command execution. A rejected retained row may show a reason while the event continues bubbling. An accepting ancestor takes precedence. Both adapters call Deliver at release. It settles pending Details edits, calls Drop for fresh validation and execution, reports errors through the workspace callback and expands the destination after success. Hierarchy notifications publish the resulting structure.

In Mona use the Attach and Detach selectors below Search. In ImGui use the link button. Each panel starts with Keep World and owns its choices independently. Attach also offers Keep Relative and Snap to Target. Detach applies to the level root and also offers Keep Relative. Dropping on a folder always preserves world transforms.

| Payload | Destination | Editor command |
| --- | --- | --- |
| Actors | Actor | `FAttachActors` with selection roots and the receiver's attachment rule |
| Actors | Folder or level | `FMoveActorsToFolder` with Keep World for folders or the detachment rule for the level |
| Folder | Folder or level | `FMoveActorFolder` with the destination GUID or an invalid root GUID |

The actor subsystem checks edit access and structural eligibility during preview and validates commands inside the edit scope. An empty set of eligible attachment roots rejects preview even though the direct command permits an empty operation. A successful drop leaves the old projection in place until the hierarchy drains notifications and requests a refresh. Undo and redo follow the same route.

## Semantic Picking Contract

Each `FLevelEditorViewportClient` owns one `FViewportPickingService`. A mode
calls `PickViewport` with an immutable `FViewportPickRequest` in the prepared
`FSceneView` output pixel rectangle and consumes the result in that input event.
Empty space is `Completed` with no hit; invalid input or ownership is `Invalid`,
and rendering failure is `Failed`. There are no pending tickets, polling,
cancellation, callbacks, or deferred selection state.

The public result is semantic and backend-independent. It retains hit kind,
weak Actor and exact component identity, optional typed sub-element,
non-negative world distance,
and `FPrimitiveComponentId` for scene primitives. Ordinary geometry clicks still
select the Actor; visualization clicks select their exact component or
sub-element. `FLevelEditorContext`, not the service or backend, performs those
mutations.

The service captures a table per rendered map mapping nonzero `FHitProxyId` values
to weak Actor/component identity and optional typed
sub-element. Zero identifies background. The Renderer receives only numeric
primitive IDs, view values, and detached overlay geometry; reflected objects
remain on the game thread. The immediate result verifies weak identity,
ownership, registration cycle, visibility, and primitive identity before a mode
applies selection. The backend accepts
only a render-scene pointer and numeric `FHitProxyRenderRequest` values, returning
the complete immutable CPU map. Pixel sampling, ID/distance decoding, and weak
identity resolution belong to the picking service; no weak identity table or
mouse position crosses the backend boundary.

`IRendererModule::RenderHitProxies` renders an on-demand integer ID/depth pass
using the renderer's current scene visibility, selected LOD, mesh vertex
factories, transforms, spline deformation, and material culling. Masked materials
apply their opacity mask; translucent surfaces are treated as solid selectable
surfaces. The pass excludes lighting, post-processing, and antialiasing.
Unmapped visible surfaces still occlude and write background ID. There is no
Level-owned picking observer, editor scene spatial index, or physics dependency.
StaticMesh, InstancedStaticMesh and SplineMesh picks resolve component IDs.
Instances of one component share its token. A new map can reuse a numeric
ID for another target. Always resolve it against the snapshot for that map.
[Cached draw selection](../../../Runtime/Rendering/Scene/StaticMeshRendering.md)
does not extend the lifetime of the snapshot or its targets. Restoring
Terrain or SkeletalMesh requires their renderer mesh-batch/vertex-factory path;
the Hit Proxy framework does not restore removed geometry modules. Unsupported
renderer resources fail the request explicitly.

`FHitProxyPixel` defines the `RG32_UINT` ID/distance layout shared by CPU sampling
and renderer target creation. The second integer word preserves the IEEE 754
float distance bits; callers consume typed ID and distance fields. `FHitProxyMap`
can only be created through its validating factory, which checks nonzero extent,
dimension/pixel limits, and exact byte count before exposing immutable pixels.
Pixel reads only check coordinates. Invalid readback payloads never enter the
cache. Overlay priority and foreground policy remain render inputs rather than
returned hit metadata. Picking uses reversed-Z scene depth. The viewport submits an ordered
render command and flushes it before returning. On a cache miss,
`ReadTexture2D` synchronously copies the complete target and waits for that copy's
GPU completion. The limit is 8,388,608 pixels / 64 MiB, with dimensions no larger
than 8192; requests exceeding it fail.
The game-thread picking service stores one immutable pixel map with the exact
weak target table that assigned its IDs. After draining pending world updates,
another pixel query with the same camera, rectangle, layers and visibility
settings can skip target enumeration, overlay collection, rendering and readback.
Hover and picking share interaction geometry until the view or its targets change. Only successful results are reusable.
Play, discarded history, live material time dependencies and writable texture
inputs bypass reuse. The renderer draws every request it receives.

Component changes invalidate viewports displaying the affected level. Selection
changes invalidate the local viewport. Property edits, transaction completion
or cancellation, undo/redo, asset compilation and shared material or texture
publication can invalidate all viewports. Invalidation clears the map and table
together and cancels in-flight reads. Multiple changes require only one new draw
on the next pick. Level replacement clears stale IDs before input can reuse them.
Region-only copies and box-selection UI are not implemented.

Visualization lines become screen-expanded quads, and icons/boxes include their
pixel hit padding. World overlays depth-test against scene geometry. Foreground
overlays render afterward without depth testing, in ascending semantic priority,
so the highest priority wins overlapping handles. Equal-priority overlays use
collector order. Selection uses this GPU result; the existing CPU visualization
hit test remains available for immediate hover feedback.

Transform gizmos retain immediate analytic handle tests and ray/axis/plane drag
constraints. Their active interaction consumes input before scene selection.
These interaction rules are independent of scene-mesh selection; the shared
Hit Proxy overlay API is available for tools requiring rendered handle IDs.

## Visualization And Hit Identity

Actor and component visualizers are stateless draw producers. Their primitives may carry
the exact Actor, component, and optional typed sub-element handle. Hover and
hit-testing preserve that identity through viewport presentation and mode
dispatch.

Render visualization is submitted through the Engine-owned
`FPrimitiveDrawInterface`. Visualizers copy lines, translucent lines, points,
and sprites into their viewport's bounded submission and retain no interface or
submission pointer after the traversal. Built-in camera, light, player-start,
spline, selection-bound, and collision visuals use the same
contract. Their icon meaning is resolved to atlas UVs before submission, and
XRay+Visible helpers emit an explicit translucent `Foreground` primitive
followed by its `World` primitive. Submission seals the queued family's list
after all producers have had an opportunity to append.

Picking remains a separate prepared visualization contract: render PDI values
do not carry Actor/component identity and are not retained for hit testing.
Solid transform Gizmos remain in their specialized mesh and interaction path;
wire boxes and eligible debug geometry are emitted as PDI lines.

Select mode may use a visualization hit to select the owning Actor and exact
component/element, but a normal visualization click never activates a
contextual mode. Spline mode accepts hits only from its selected spline
component, preventing an actor with multiple spline components from editing the
wrong target.

## Mode Lifecycle

Activation is explicit through the viewport mode selector or a domain Details
action. The manager checks the registered mode’s availability and requests an instance
from the asset editor subsystem. Once creation succeeds, it exits the previous
mode and enters the new one.

Before every tick, synchronization checks that the registered class still matches
the active instance and that its default object accepts the current context. Invalid, unregistered, or
read-only targets force `Exit(..., true)` and fall back to Select. Manager
shutdown uses the same forced-exit path. Document/world replacement and PIE
read-only transitions therefore cannot retain a contextual tool from the prior
editable document.

An edit mode must cancel active manipulation during forced exit before it
releases transient selection or targets. Active mode identity is workspace
state only and is never serialized into a level. A new document and a return
from read-only/PIE synchronize to Select unless a valid mode is explicitly
activated again.

## Input Arbitration

The Scene Viewport resolves input in this order:

1. shared camera navigation and viewport focus;
2. the active mode's transform gizmo and domain interaction; and
3. Select-mode Actor/component picking when Select is active.

Toolbar and popup interaction does not become scene selection. A hovered or
dragged gizmo consumes the relevant pointer input. Text entry and open popups
suppress workspace and viewport shortcuts.

The [workspace command set](../../../../Engine/Source/Editor/LevelEditor/Private/Workspace/LevelEditorCommands.h)
registers PlayWorld, LevelEditor, Viewport and ComponentVisualizer in parent-to-child
order. Outliner is a sibling of Viewport. Register shared commands such as
Duplicate and Delete once in LevelEditor. The workspace handles
[play controls](PlayInEditorArchitecture.md#editor-integration) before world
synchronization completes. During a gizmo drag the toolkit suppresses play
shortcuts and the viewport keeps cancellation available.

The scene panel binds the workspace to the viewport client. In Select mode
the active component gets the first opportunity to handle Insert, Duplicate
and Delete. Return true from `HandleCommand` when the component owns a command,
including a rejected edit. Returning false allows the shared Actor action
when one exists. Selection framing targets component elements or their Actor
once. Gizmo buttons and shortcuts use the same client actions. The default
W, E and R chords switch tools only with exact modifiers. Held camera motion
keys remain separate. Alt navigation and mouse navigation suppress tool keys.

The default Escape command cancels a drag first, then a pending buffer capture
or the active element selection on subsequent presses. Camera navigation remains outside mode ownership so switching tools does
not replace the established fly, orbit, pan, dolly, or focus path.

## Transform Gizmo Targets

The viewport sets up and shuts down its `DCombinedTransformGizmo` through the
`DInteractiveGizmo` lifecycle. The base registers input behaviors and ranks
hits. The combined gizmo assembles axis, plane, angle and uniform-scale handles
for the selected mode. Each handle supplies its overlay geometry, hit test and
drag parameter. The viewport processes mode shortcuts. Edit modes supply the
targets, and tools can bind an existing selection proxy through
`SetActiveTarget()`. The selection mode registers Actor roots with `AddComponent()` and enables component snapshots. Spline
points and tangent handles register with `AddComponentCustom()`, supplying
a transform getter, a boolean setter and element-specific history checks.
The bound component owns the transaction snapshot. A failed setter requests
restoration of the whole drag.

The gizmo binds a `DTransformProxy` to the selection and fixes each target's
transform relative to its shared frame. On press it reuses the proxy while the
frame still reproduces the live transforms. A new selection or a changed
relative transform (for example after clamping) gets a new proxy. Cancellation
reconstructs starting world transforms from the starting frame and the proxy's
relative transforms. A target keeps a separate world transform only when the
mapping cannot reproduce its exact starting value. Spline setters write the
owning component's transactional `SplineCurve`. If a recording is lost, the proxy
restores the point's local transform or the handle's authored tangent through
its regular start transform storage. It retains an exact local override when
the world transform cannot supply that value directly. Switching to Manual
Aligned first cancels any active drag, then copies Leave into Arrive in a
separate mode-switch transaction. Selecting Manual Aligned again applies the
same edit to an existing unequal pair. Loading leaves authored tangents and
curve evaluation intact. Equal tangents restore from one starting value.
For an older unequal pair, the Spline editor's tangent binding retains the
opposite value for restoration. A mode change requires the drag to finish restoring
and other recordings to close.
The fallback preserves fields the gesture did not write and
uses the original local values even if another transaction moved the component.

`DTransformGizmoStateTarget::BeginUpdate()` opens the gesture through
`FTransformGizmoTransactionProvider::BeginUndoTransaction()`. A component
visualizer receives `TrackingStarted()` inside this scope. Each nonzero snapped
delta goes to `HandleInputDelta()` once. Returning true consumes the delta.
Returning false passes the possibly adjusted delta to the proxy. The first
proxy write starts its edit sequence. If a consumed step moved or replaced the
targets, the next proxy write binds to their current transforms. All writes
share the gesture transaction. The provider checks that its
recording still belongs to the gesture. `FTransformProxyChangeSource`
starts and ends the proxy sequence when the gesture needs a proxy command.
The change source retains the initial frame at the start.
Each preview write calls `Modify()` when the
binding enables it. Actor roots and spline targets replay their component snapshots.

On release, `EndUpdate()` closes the edit sequence. Pivot edits and selections
with command-backed targets record a proxy change with both frames. For an
ordinary drag, the command follows the object snapshots. During visualizer
tracking, a proxy command enters the transaction at its first write, before
another input callback can add edits. On Undo it captures the live target
values at that point in the replay order for Redo.
The command drives its original bindings with the recorded frame on
Undo and Redo, even after a selection change. While that selection is active,
replay also restores the command's proxy as the handle target. Changing
selection detaches the old proxies from the viewport. Replacing the proxy, a
bound component or its bound root owner expires the gesture command because
its setters capture the original binding. Undo and Redo skip those setters
even while the old objects are alive. Valid object snapshots in the same
transaction still replay. This expiry preserves the history cursor and barriers.
The document controller owns save admission for both commands and direct calls:
saving and save-producing rename require an idle transactor and no active gesture
or unfinished restore.
The gizmo validates the selection around each call to the proxy's `SetTransform()`.
Custom setters return `void`. Switching modes ends an established drag like releasing the mouse. Target invalidation, mode deactivation during level unload, and failed writes cancel the gesture.
Transaction admission, change submission and recording ownership checks return
explicit results. The gizmo uses the cancellation path if the transaction is
rejected or a callback interrupts the gesture before commit. Exceptions from
editor callbacks are handled where the gesture invokes those callbacks.
An Actor drag with no writes leaves history unchanged. An empty command-backed drag records one proxy command and leaves the scene
package's dirty flag unchanged. A spline drag with no state changes leaves no
history entry.
A fully clamped write still marks its package dirty. Cancel restores transforms. Applying a recorded drag also exchanges its package dirty checkpoints. History-free previews and discarded
PIE recordings also mark the asset package on each preview write. Target capability masks prevent unsupported operations before mutation.

On Escape, the Gizmo transaction provider applies its pending transaction and then
cancels the owning scope. Plain transaction cancellation only discards the recording. This leaves the Undo/Redo cursor and the existing Redo entries
in place. Cancellation replays the records already in the transaction and
discards any staged proxy change. Gesture snapshots restore surviving targets
whose values remain unrestored after replay. Bindings compare the current authored value with the value saved at gesture start.
Aligned spline tangent handles include the opposite tangent in that comparison.
The gesture also restores history-free previews and surviving targets when its
recording was lost or its bindings became invalid. The fallback waits for
any other recorder to release `GUndo` before writing initial values.
A busy gizmo declines new capture. If shutdown occurs after the gesture
lost its recording and restoration is still blocked, the viewport releases
capture with a warning. The last preview remains in place. No restore is
written into the replacement recording or retried through a destroyed viewport.

The Actor adapter preserves translation, rotation, scale, shared-pivot,
hierarchy filtering, local/world axes, snapping, Undo/Redo, and dirty-state
behavior. Spline adapters convert between component-local and world coordinates
and resolve live edits by index in the current topology. A tangent selection exposes one
translation target. A point multi-selection exposes one translation, rotation,
and scale target per selected point. The selected-point overlay samples the
runtime transform on incident segments and draws Up and Right lines outside the
hit-test pass.

## Asset Placement

The viewport submits one `FAssetPlacementInfo` per dragged asset, with its `FAssetData`,
target level, edit context and world transform. A Content Browser multi-selection
uses the captured drag order and the same cursor location for each asset.
Native callers can supply a different transform per request.

`DPlacementSubsystem::PlaceAsset` forwards one request to `PlaceAssets`.
The subsystem resolves each successfully loaded asset path once per batch.
Scene placement resolves referenced override materials once per output.
The StaticMesh factory validates overrides against the loaded mesh before spawning.
The subsystem dispatches each request to the first factory that accepts its
`FAssetData`. Each factory returns zero or more weak actor handles. The viewport
selects the live results and one Undo reverses the batch. Unsupported assets are
skipped. Callers can request diagnostics for failed items while collecting
successful placements in request order.

Editor modules register a factory with `RegisterModularFeature` and retain the
registration until shutdown. Use `FActorFactory` to spawn a single actor through
`DEditorActorSubsystem` and configure it before component registration.
The Level Editor supplies the StaticMesh factory.

## Actor Structure Commands

DurinEd's `DEditorActorSubsystem` owns editor Actor addition, batch deletion,
duplication, copy/paste, renaming and attachment/detachment. Outliner commands and Select-mode
shortcuts resolve this boundary through their document's editor host;
StaticMesh asset placement assigns the mesh, any per-instance material
overrides and the final transform before registration and history capture.
The component owns overrides. Redo restores them without changing the mesh. Actor structural edits use one application history entry per
command. The transactor records package dirty state.

Pass a borrowed [hierarchy command](../../../../Engine/Source/Editor/DurinEd/Public/Actors/ActorHierarchyCommand.h) to `ValidateHierarchyCommand` for preview and `ExecuteHierarchyCommand` for delivery. Both call the [same structural checks](../../../../Engine/Source/Editor/DurinEd/Private/Actors/EditorActorSubsystem.cpp) after edit admission. Delivery repeats the checks inside the edit guard before opening a transaction. Use `FActorHierarchyResult::Issue` for branching and `GetText()` for user feedback. Actor spans and resolved destinations are valid only for the synchronous call.

Explicit attachment batches validate every child. Selection drops keep independent roots, preserving nested relationships and skipping the target branch. A same-parent snap can still change a relative transform. Folder moves check ancestry, parent identity and case-insensitive sibling name conflicts. Moving actors can still detach a selected root or repair descendant folders when the selected actors already have the requested folder. The editor checks selected roots for detachment and walks only their subtrees to detect descendant differences.

[ActorHierarchy](../../../../Engine/Source/Editor/DurinEd/Public/Actors/ActorHierarchyQuery.h) resolves same-level attachment parents for both commands and the Outliner. The projection preserves an unresolved parent link for later reconciliation. Folder inheritance and folder creation use the top attachment ancestor's valid folder. Selection drops and gizmos share input-ordered root extraction, memoizing common unselected ancestors per query.

Subtree traversal follows reverse links on owned scene components and admits only the child owner's root in the active level. Visitors may stop early and must keep topology stable. Preview stops at the first difference. Execution collects changed folder IDs and weak detachment targets before mutation, writes folders first and detaches independent roots in selection order. Attachment execution rechecks cycles per mutation because callbacks can change the next target. Script snapshots retain level order.

The legacy boolean commands preserve successful no-ops for a blocked selection, an unchanged folder parent or an unchanged actor folder move. A structured preview rejects each with a distinct reason. Live callbacks can retire a later actor or introduce a cycle after approval. Delivery rechecks each attachment and retains earlier successful changes in the same transaction.

Level and Actor snapshots retain exact Actor identities and referenced participants across
absence. Removal unregisters components and Tick functions, detaches boundary
attachments with world transforms intact, and excludes absent graphs from package
capture through the Actor's transient flag. Restoration preserves Level ordering,
authored attachments and descendant transforms, and
the previous component registration state. Terminal runtime destruction remains
separate: reversible editor removal does not route `OnActorDestroyed`, EndPlay,
or garbage marking. Inactive graphs become collectible when history releases them.

The Outliner and Select mode use the host's Actor clipboard. Copy stores
authored values and immutable override snapshots for the current Level
without creating history. Editing the originals does not change a later
paste. Duplicate imports a local export and leaves that clipboard intact. Paste can run with
no selection. Each successful import selects its admitted Actors in the UI
and records one edit. Selection remains transient and drops absent Actors
when the workspace synchronizes after Undo.

Import allocates Actors before resolving references. It matches constructor
children by owner, name and class, restores instance membership and overrides,
and runs construction once before registration. The source may be collected.
Required external Actors must still belong to the Level and shared assets must
resolve by path with the expected class. A hard link into another Actor's
subobject rejects export. Cross-Actor attachments are separate. After admission
the child's root attaches to the copied parent or the live unselected parent
while preserving world space. Missing parents and external non-root links
leave the copied component detached. Internal links retain relative transforms.

Rename retains identity and exact before/after names; initial name
allocation includes inactive history-owned siblings. No-op renames create no entry.
Replay restores camera selection from the Level snapshot and restores the historical object name, assigning a unique name to a live occupant when needed. Scene components load their recorded parent references first. After all records load, each component establishes its attachment using the normal attachment rules. If the parent cannot accept the attachment, the component stays detached and replay completes.
Play transitions and read-only commands are rejected. Prepared objects from
rejected initial commands retire without reserving names for later edits.

## Built-In Modes

`Select` is always available. It owns Actor picking, Ctrl toggling, component
visualization selection, and Actor transform targets.
It routes Actor copy, paste, duplicate and delete shortcuts through the
structure command boundary. Domain modes retain their own shortcuts.

`Spline` is available only when the selected component is an editable
`DSplineComponent`. It seeds the first point when entered without a point
selection, owns point/tangent/segment hits, Ctrl point multi-selection, blank
click clearing, selected-target focus, structural point shortcuts, segment
insertion, and spline translation targets. Structural actions and continuous
transforms both record complete spline component state.

## Registration Contract

A concrete mode derives from `DEdMode` and participates in its module's
reflection manifest. Its constructor supplies the mode ID, display name, and
priority. Class defaults must be eligible for construction. Implement
`CanActivate` for workspace-dependent availability and keep gesture and
selection state on the active instance. The owning manager finishes the
viewport drag before calling the mode's `Exit()`.

Tests cover discovery, independent instances, activation filtering, input
priority, target invalidation, cancellation, and provider shutdown.

## Related Code

```text
Engine/Source/Editor/LevelEditor/Public/LevelEditorSelection.h
Engine/Source/Editor/DurinEd/Public/EditorModeManager.h
Engine/Source/Editor/LevelEditor/Public/LevelEditorTransformTargets.h
Engine/Source/Editor/LevelEditor/Public/LevelEditorViewportPicking.h
Engine/Source/Editor/LevelEditor/Private/Viewport/LevelEditorViewportEditing.cpp
Engine/Source/Editor/LevelEditor/Private/Viewport/ViewportPickingService.cpp
Engine/Source/Editor/LevelEditor/Private/Viewport/CombinedTransformGizmo.cpp
Engine/Source/Editor/LevelEditor/Private/Workspace/LevelEditorContext.h
Engine/Source/Editor/LevelEditor/Private/Panels/SceneViewportPanel.cpp
```

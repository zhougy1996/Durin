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

The service captures a request-local table mapping nonzero `FHitProxyId` values
to weak Actor/component identity, registration generation, and optional typed
sub-element. Zero identifies background. The Renderer receives only numeric
primitive IDs, view values, and detached overlay geometry; reflected objects
remain on the game thread. The immediate result verifies weak identity,
ownership, registration cycle, visibility, and primitive identity before a mode
applies selection. The identity table is local to the call. The backend accepts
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
Currently implemented mesh factories cover StaticMesh and SplineMesh. Restoring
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
Each viewport backend retains one full-map cache. Ordered render-thread lookup
checks view/projection and pixel extent, scene publication revision, accepted
visible material record identities and their actual native textures, renderer
generation, numeric ID mapping, and overlay geometry/priority. Native texture
leases prevent address reuse while a cache entry is retained; unrelated material
or texture publications do not invalidate it. A valid map shares an immutable CPU
pixel allocation; another query does not render or read back that map again.
Only successful reads enter the cache, and failed requests can be retried.
Scene changes retire the reusable map without altering previously returned CPU
snapshots. Cache lookup, publication, and invalidation are render-thread operations;
the key, map, and frame-dependence policy form one private entry. Statistics are
read-only snapshots and remain cumulative across invalidation. Viewport reset or
Level replacement invalidates the entry before the next map lookup. Live
view-dependent material programs conservatively expire each render frame unless
material time is frozen; render-target texture inputs expire each frame.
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
dragged gizmo consumes the relevant pointer input. Text entry suppresses
viewport shortcuts. `W`, `E`, and `R` choose transform operations inside the
current edit mode; they do not select edit modes.

Escape is progressive for contextual editing: it cancels an active drag first,
then clears spline sub-element selection, then exits Spline mode on a later
press. Camera navigation remains outside mode ownership so switching tools does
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
StaticMesh asset placement prepares its mesh and final transform before first
registration. Actor structural edits use one application history entry per
command. The transactor records package dirty state.

Level and Actor snapshots retain exact Actor identities and referenced participants across
absence. Removal unregisters components and Tick functions, detaches boundary
attachments with world transforms intact, and excludes absent graphs from package
capture through the Actor's transient flag. Restoration preserves Level ordering,
primary camera selection, authored attachments and descendant transforms, and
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

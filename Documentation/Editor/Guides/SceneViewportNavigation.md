# Scene Viewport Navigation

The Scene Viewport is used to inspect and navigate a level while editing. Its view is independent of the Camera Actors in the level, so you can move freely without changing the game camera or level content.

## Getting Started

After opening or creating a level, move the pointer over the Scene Viewport. Some keyboard controls require the viewport to have focus. If a shortcut does not respond, click inside the viewport first.

Editor navigation uses its own viewport transform.

## Right-Click Menu

Right-click an Actor to frame, copy, duplicate, hide, or delete it. Right-clicking a member of a multi-selection keeps the group selected. Right-clicking another Actor selects it alone. Review the Actor names before confirming deletion.

Right-click empty space to search for an Actor type, paste Actors, or show all hidden Actors. Adding an Actor here uses the level origin. Press `Esc` to dismiss the menu. If the search text has changed, the first press cancels the edit.

The menu opens on release. Dragging, using movement keys, or scrolling while holding the right button keeps the gesture in navigation mode.

## Free-Fly Navigation

Hold the right mouse button to enter free-fly navigation:

| Input | Action |
| --- | --- |
| Right-drag | Rotate the view |
| `W` / `S` | Move forward / backward |
| `A` / `D` | Move left / right |
| `Q` / `E` | Move down / up |
| `Shift` + movement key | Move faster |
| Mouse wheel while holding right mouse | Adjust the free-fly speed |

Movement keys can be combined. For example, holding `W` and `D` moves the view forward and to the right.

The current speed appears at the bottom of the viewport while free-fly navigation is active. Open the viewport settings menu at the left side of the toolbar to enter an exact speed or choose a preset. The selected speed is restored in later editor sessions.

For large coordinate changes, the editor Console also provides:

| Command | Action |
| --- | --- |
| `viewport.camera.speed [unitsPerSecond]` | Query or set the free-fly speed. |
| `viewport.camera.move <forward> [right] [up]` | Move by local camera-axis distances. |
| `viewport.camera.position [x y z]` | Query or set the absolute world position. |

Starting a right-drag in the Scene Viewport also dismisses an open popup menu and returns focus to the viewport, so camera navigation continues with the same gesture.

## Orbit, Pan, And Dolly

| Input | Action |
| --- | --- |
| `Alt` + left-drag | Orbit around the current focal point |
| Middle-drag | Pan along the current view plane |
| Mouse wheel | Move forward or backward along the view direction |
| `Alt` + right-drag | Drag up to move toward the focal point or down to move away |

Orbit and `Alt` + right-drag use the current focal point. The drag stops short of that point when moving toward it. The mouse wheel can move past it.

## Focusing The Selected Actor

Select an Actor in the World Outliner, move the pointer over the Scene Viewport, and press `F`. The editor moves the view to the Actor and makes it the new focal point.

The current version focuses on the position of the Actor's root component at a fixed distance. This distance may not be ideal for especially large or small objects; use the mouse wheel to adjust it afterward.

Pressing `F` does nothing when no Actor is selected or the selected Actor has no root component.

## Viewport Editing Modes

The editing-mode selector in the viewport toolbar is separate from the render
mode and the `W`/`E`/`R` transform controls. Every document starts in Select
mode. Contextual modes appear only when their target is selected and editable.

Select mode owns normal Actor and component picking. Clicking a spline drawing
in Select mode selects its Actor/component but does not silently enter Spline
mode. Select the spline component in Details, then choose **Spline** from the
viewport editing-mode selector or click **Edit Spline** in Spline Details.

Entering Play In Editor or another read-only state exits a contextual mode and
cancels an active edit. Returning to editing uses Select mode until another mode
is explicitly activated.

## Copying Actors

In Select mode, focus the Scene Viewport or the World Outliner. Use `Ctrl+C`
to copy selected Actors and `Ctrl+V` to paste them into the same level at
their original positions. You can paste repeatedly, even after deleting
the originals. `Ctrl+D` duplicates the selection without replacing the
copied Actors. The Actor clipboard lasts for the editor session and is
separate from the system clipboard.

## Transform Gizmo

Selecting Actors displays a 3D transform gizmo at the average world position of the visible selection roots. Selected descendants follow their selected ancestor.

| Input | Action |
| --- | --- |
| `W` | Translation gizmo |
| `E` | Rotation gizmo |
| `R` | Scale gizmo |
| Left-drag a handle | Apply the selected transform |
| `Ctrl` while dragging | Temporarily enable snapping |
| `Esc` while dragging | Cancel the drag and revert recorded transforms |
| `Ctrl+Z` / `Ctrl+Y` | Undo / redo the completed drag |

Drag inside a translation square to move along two axes. Turn the camera
if the square appears edge-on. Drag the center scale box up or down for
uniform scaling. While dragging a handle, wheel and mouse navigation stay
paused through the release or cancellation.

Use the viewport toolbar to switch between World and Local axes. Left-click the
Snap button to toggle snapping; right-click it, or choose Snap Settings in the
overflow menu, to open Settings > Editor > Viewport and Controls. Configure
translation, rotation, and scale increments there. Gizmo mode, coordinate space,
and snapping settings are stored in the editor session settings.

For multiple selected Actors, translation affects the group uniformly while rotation and scale operate around the shared pivot. When both a parent and its attached child are selected, the parent is transformed directly and the child follows through the attachment hierarchy, avoiding a double transform.

## Editing Splines

Spline mode displays the selected component's curve, control points as solid
box markers, and smaller box markers for manual tangent handles. Marker size and
click targets remain stable on screen as the camera moves. Insertion and
duplication select the new point. Undo and Redo restore the recorded curve
and point selection together.

| Input | Action |
| --- | --- |
| Click a point | Select only that point |
| `Ctrl` + click a point | Add or remove that point from the selection |
| Click a manual tangent handle | Select that handle |
| Click blank viewport space | Clear point/tangent selection |
| Double-click a curve segment | Insert and select a point without changing the segment shape |
| Left-drag the translation handle | Move selected points or the selected manual tangent |
| `E` / `R` | Rotate or scale the selected points with the gizmo |
| `F` | Focus the selected points/tangent; fall back to the spline Actor |
| `Delete` | Delete the selected points |
| `Ctrl+D` | Duplicate the primary selected point |
| `Insert` | Append a point |
| `Esc` during a drag | Cancel the drag and revert recorded edits |
| `Ctrl+Z` / `Ctrl+Y` | Undo / redo the completed edit |

Selected points share a pivot at their average position. The last selected
point sets the local axes. A selected tangent handle supports translation.
The viewport shows sampled Up and Right axes on segments adjoining selected points.
Their orientation and cross-section size come from the runtime rotation and
scale curves. World/Local axes and temporary
Ctrl snapping use the same toolbar settings and gizmo behavior as Actor
transforms.

Manual-aligned tangents keep both tangent directions collinear while retaining
their authored magnitudes. Manual-broken tangents move independently. Automatic
tangent modes have no draggable handles; switch the selected point's tangent
mode in Details before authoring a handle.

Details shows component settings plus the selected point or points. Multi-point
position edits apply a shared delta and show a mixed-value state when values
differ. Rotation and scale fields apply the entered value to each selected
point. Select one point to edit its Input Key. A closed curve exposes a Loop Key
after the last point. Both fields enforce the spline's key ordering. Details
also provides append, duplicate, delete, reorder, open/close loop, outgoing
interpolation, and tangent-mode actions.

Escape is progressive in Spline mode. The first press cancels an active drag.
With no drag, it clears the point/tangent selection. A later press exits Spline
mode and returns to Select. Deleting the target component, changing documents,
or entering read-only mode performs the same safe cancellation and exit.

## Authoring a SplineMesh Path

Place **Spline Mesh Actor** from the Actor placement list, select the Actor row
in Details, and assign a StaticMesh whose LOD 0 has a finite extent along the
chosen forward axis. Configure the optional material, scale, roll, offset,
frame up direction, interpolation, visibility, and collision policies. The
**Path Output** row reports the generated segment count or an actionable native
construction error.

Use `/Engine/Models/SplineBox` for a built-in X-forward authoring sample. Its
normalized rectangular prism has 16 longitudinal sections so curved paths are
visibly deformed; the ordinary `/Engine/Models/Box` has no intermediate
sections and therefore cannot display smooth bending. New splines start as a
straight five-world-unit segment.

Choose **Edit Spline** to select the Actor's native spline root and enter Spline
mode. Each non-constant outgoing segment creates one read-only SplineMesh
component, including the last-to-first segment of a closed loop. Construction rebuilds generated segments by index.
Edit the Actor or spline to change the generated output. Save/reload, duplicate, Undo/Redo, Cancel, and PIE
regenerate the same derived path without saving generated child objects.

Collision is opt-in. Enabling the path collision policy publishes QueryOnly
deformed LOD 0 triangle bodies for all segments. Leave it disabled while
authoring when collision queries are unnecessary.

## Editor View Versus Game Camera

The editor view is used only for editing the scene:

- Moving the editor view does not move or rotate a Camera Actor.
- View navigation does not mark the level as modified.
- The editor view is not stored when the level is saved.
- The player controller selects the game view target.

To change the view used by the game, select a Camera Actor in the World Outliner and edit its Transform or camera properties in the Details panel.

## Mouse Capture During Play

Embedded Play starts with the cursor available for editor controls. Click the
rendered game image, outside the viewport toolbar or an open popup, to capture
and hide the cursor for continuous mouse look. The viewport badge indicates
when a click is required.

Press `Escape` to release the cursor while leaving Play active. The Play
toolbar is then available, and another click in the game image is required to
capture again. New-window Play follows the same click-to-capture and
`Escape`-to-release interaction. Pausing, switching focus to another window,
closing the Play window, stopping Play, or shutting down the editor always
releases the cursor; resuming or returning focus never captures automatically.

## Troubleshooting

### Keyboard movement does not respond

Make sure the pointer is over the Scene Viewport and click inside it to give it focus. The viewport does not process movement shortcuts while a text field is being edited.

### The mouse wheel changes speed instead of moving the view

During right-button free-fly navigation, the mouse wheel adjusts flight speed. Release the right mouse button to move forward or backward with the wheel.

### The view changes after switching levels

Switching levels can reset the editor viewport. This does not change the player's view target.

### Moving the editor view does not change the game view

The editor view and game camera use separate state. Edit the active view target's camera component to change the game view.

### Spline mode is not listed

Select the exact Spline component in Details and make sure the document is
editable. Spline mode is contextual and is hidden for an Actor-only selection,
another component type, and read-only/PIE state.

### A spline tangent handle is not visible

Only manual-aligned and manual-broken points expose tangent handles. Select the
point and change its tangent mode in Details.

### Rotation or scale gizmo is unavailable

Select a control point and use `E` or `R`. A manual tangent handle uses the
translation gizmo (`W`).

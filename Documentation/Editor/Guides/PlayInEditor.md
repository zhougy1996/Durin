# Play In Editor

The Level Editor can run the current in-memory level without modifying its asset.
Use the **Play** menu or these shortcuts:

- `F5`: start Play with the toolbar's selected start location, destination, and
  physics setting, or stop the active session
- `Ctrl+F5`: start from the level start in a separate window for this session,
  or stop the active session
- `F6`: pause or resume
- `F7`: advance one frame while paused

The Play menu also offers **Play From Camera**, the equivalent start modes in a
separate game window, and a physics toggle. Play From Start normally follows the pawn.
To start with a placed camera, enable `bAutoActivateForPlayer` on a Camera Actor
in the persistent level. Play From Camera creates a transient camera at the
current editor view and never adds that camera to the editor level.

Play creates a transient copy of the current level, switches to the play
view and begins the world/actor/component runtime
lifecycle. Unsaved editor changes are included in the copy. Runtime changes are
discarded when Play stops.

The World Outliner switches to the runtime world during Play. Actor and component
selection remains available, while structural operations and Details values are
read-only. Content and level document operations remain disabled. Focus the scene
viewport to route keyboard and mouse input to gameplay. In new-window mode, input
is enabled only while the game window is active; closing that window stops Play.

## Debugging rendering during Play

The Scene Viewport render menu remains available during Play and Pause. Release
captured gameplay input with `Escape`, then use the menu to change Lit/Unlit,
Solid/Wireframe, directional-shadow quality or debug views, contact shadows,
FXAA, and runtime collision drawing. Editor camera, grid, transform, snapping,
and edit-mode controls remain locked.

Embedded Play applies these settings to the gameplay camera in the Scene
Viewport. The selected settings remain on that viewport after Stop, which makes
before/after comparison direct. During new-window Play, the same menu is labeled
`Target: Play Window`; changes affect only that Play window and are discarded
when it closes. Pausing with `F6` and stepping with `F7` do not change the active
diagnostic target.

## Applying runtime changes

**Apply Selected Runtime Changes** and **Apply All Runtime Changes** explicitly
copy reflected `Edit` properties from actors that originated in the editor level.
Internal runtime references are mapped back to their editor counterparts. Actor
ownership arrays, transient values, runtime-spawned actors, and the temporary Play
From Camera actor are excluded. An empty selection changes nothing. Each command
that changes values marks the editor package dirty and creates one **Keep Simulation
Changes** entry. After Stop, Undo and Redo replay the whole batch, including changes
to components on different actors. Earlier edits remain in history.

## Console commands

- `editor.pie/play`
- `editor.pie/stop`
- `editor.pie/pause --paused true|false`
- `pie.step`
- `pie.physics <on|off>`
- `pie.apply all` applies changes from all editor-backed actors.
- `editor.pie/status`

The stop command requests an exit. Check `editor.pie/status` after the editor
ticks and wait for `stopped` before starting another session.

The reflected `Physics Component` supplies the current built-in physics baseline:
linear velocity, gravity, restitution, and collision with a configurable horizontal
ground plane. It runs in PIE and standalone game worlds and obeys the world physics
toggle. Arbitrary mesh collision, constraints, angular dynamics, and a third-party
physics backend remain future work.

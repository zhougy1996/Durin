# Play In Editor Architecture

Summary: Define editor-to-runtime world duplication, session ownership, input, ticking, and teardown.

Modules: DurinEd, LevelEditor, Engine, Launch

This document defines the ownership, isolation, input, and restoration contracts
for Play In Editor (PIE). User-facing controls are documented in
`Documentation/Editor/Guides/PlayInEditor.md`.

## World Isolation

`DEditorEngine` keeps the persistent editor world separate from a transient PIE
world. Starting Play duplicates the editor World with its PersistentLevel and authored
actors. References to external assets remain shared. Each World initializes its own services.

PIE duplication runs component, Actor and Level `PostLoad` to restore ownership,
attachments and transforms. Actors reuse their copied construction results by
default. An Actor with copied generated components rebuilds their construction
keys. Actor classes whose construction also initializes native state outside
the copied graph override `RequiresConstructionOnPIEDuplicate()`. The Actor
performs the required rebuild during its own `PostLoad`, before the Level
restores the final attachment hierarchy.

For a partitioned World, PIE builds session-owned cell templates from the current
editor objects before activating the play level. It uses the Cook cell grid,
dependency groups and fragment providers, so unsaved road edits reach streamed
fragments. The play PersistentLevel retains the non-spatial actors. Streaming
sources activate and evict cell instances through the usual World lifecycle.
Generated fragments have no editor actor mapping for Keep Simulation Changes.

The editor suspends its World through `DeactivatePersistentLevel()`, detaching
visible placements and then the persistent level. The editor World keeps its
own persistent level throughout play. Restoration calls `ActivatePersistentLevel()`
before remounting placements. A retired play World retains its level until
the render fence permits release.
When a selected placement hides, the current Level falls back to the editor
root before the hidden notification. Restoration mounts the source and
registers its components before selecting it again. Code observing the shown
event must wait for the editor selection step before using the placement as
the current editing target.
PIE starts from the parent map even when a child is the editing target.
Stopping PIE or rolling back startup after detachment remounts the previously
visible editor placements and restores the selected placement. Multiple placements
of the same source retain their distinct transforms. The editor keeps the source
objects and their unsaved edits. Gameplay streams independent level instances.
After duplication, PIE reads the same Engine-owned project `Game` settings as
standalone startup, loads the optional native module, and resolves only the
configured fully qualified `AGameMode`. It then starts the duplicate with an
explicit World play request. A configured resolution or bootstrap failure
retires the duplicate and restores the editor world, viewport, input, and
source/runtime object maps without publishing Playing. The editor can restore editing while a render fence
protects the retiring graph. Once history cleanup and scene removal finish,
the editor marks the transient PIE hierarchy as garbage through the Outer index.
Objects intended to survive the
session must be explicitly reparented before retirement.

## Session State

All ordinary stop sources use `DEditorEngine::RequestStopPlaySession()`.
Repeated requests set one flag. The current World update continues, including
remaining callbacks. A request during successful startup survives publication.
The editor consumes the flag after `DEngine::Tick` when host consumers are idle.
A request arriving later waits for the next editor Tick. Hosts without a loop
must advance the editor to observe completion.

The editor retains the selected play World through `EndPlayInEditor` and
blocks new sessions through restoration. Startup failure rolls back immediately.
During shutdown `PreExit()` owns teardown and skips editor level restoration.
A request during simulation writeback leaves the active visit intact and
prevents another visit until the session ends.

Native and Console automation uses LevelEditor's `editor.pie` Toolset through the
per-editor invocation service. See [Console Toolset integration](../Tools/ConsoleTools.md)
for canonical calls, explicit pause state, and queued invocation.

PIE supports Playing and Paused states plus single-frame stepping. Runtime
changes are discarded with the transient world and do not dirty the editor
level package unless the user explicitly applies reflected editable values
through the session's source/runtime object map.

Structural ownership and runtime-only objects are excluded from Apply. During
Play, Outliner and Details bind to the runtime world in read-only mode.

Native play publishes one local player controller, its possessed pawn, and a
controller-owned view target. Level Start uses the newly possessed pawn as the
default view target. Play From Camera creates the existing transient
`PIE_EditorCamera` and passes it as an explicit bootstrap view-target override.
Rendering can target the embedded scene viewport or a dedicated Mona window;
the engine retains and restores the editor viewport across the latter session.
Destroying the target clears it immediately, after which normal camera fallback
applies.

PIE read-only authority applies to editor content and camera mutation, not to
viewport render inspection. Embedded Play combines the active gameplay camera
with the existing Level Editor viewport's `FSceneViewSettings`. New-window Play
owns a lightweight viewport client initialized from the previous editor
viewport, so its diagnostic changes remain independent and are discarded on
Stop. The window-backed viewport releases its raw client reference before the
session-owned client is destroyed. Paused and single-step sessions use the same
render-policy target as Playing.

## Physics And Input

`DPhysicsComponent` is the initial runtime physics layer. It integrates linear
velocity and gravity and resolves a horizontal ground plane. `DWorld` owns the
simulation enable flag so pause, single-step, PIE, standalone games, and console
control all share the same lifecycle. This is a foundation rather than a
general collision backend.

`FGameInputState` remains the Engine-owned raw key, mouse-button,
mouse-position, mouse-delta, and wheel snapshot. Only the local
`APlayerController` evaluates that snapshot through its session-owned action
contexts; a derived controller translates the logical action snapshot into
`FPawnControlIntent`. Pawn and movement code never read raw key identities.
UI capture blocks action eligibility without dropping physical release events.
The [input action contract](../../../Runtime/Gameplay/InputActions.md) defines
priority, consumption, cancellation, and held-source suppression.
Standalone games receive the native window input stream. PIE enables that
stream only while its embedded scene viewport is focused. Focus loss, input
disable, pause, stop, and session replacement clear raw or pending semantic
state at their ownership boundaries. A paused frame produces no intent;
single-step admits one current input snapshot and consumes its transitions
once.

The World owns pause, single-step, native restart, possession teardown, and
runtime Actor cleanup. PIE owns only host isolation and restoration. Repeated
sessions therefore load the same settings and bootstrap path but receive fresh
runtime roles and no retained controller, pawn, view target, or semantic input.

## Editor Integration

The active workspace receives Save, Undo, and Redo commands from the host.
`DurinEd` provides `FPlayWorldCommands` for the shared toolbar and shortcut
actions. The scene viewport owns its command instance and start preferences,
and prepares the Play request with the current level and optional editor camera.
The Level Editor toolkit routes shortcuts when the workspace has focus and
supplies the Details editing check that runs before starting Play.

Starting Play pushes an undo barrier at the committed cursor. The host disables
history replay while the Play world is active. Stopping Play removes the session
barrier and preserves both history branches. If the buffer contains PIE references,
teardown resets it before the retired world is marked for garbage collection.
A busy transaction defers this check and retains the world until history is idle.
A failed start releases any barrier it installed through the same cleanup path.

The Level Editor's Keep Simulation Changes command records one transaction for the
selected PIE actors or for all editor-backed actors when explicitly requested.
An empty selection or a repeated writeback with identical values leaves history
intact. The command compares editable values after remapping references, skips
values that still reference PIE objects, and calls `Modify(false)` on each changed
editor object before its first write. After Stop, one Undo reverts the batch and
one Redo restores it. Earlier edits remain reachable.

The Level Editor toolbar resolves editor-interaction and render-settings targets
separately. Transform, edit-mode, snapping, grid, drag/drop, and editor-camera
controls remain disabled during PIE. Shading, rasterization, directional-shadow
quality and diagnostics, contact shadows, FXAA, and transient Play-World
collision drawing remain available. When new-window PIE is active, the popup
labels its target as `Play Window`.

## Related Documentation

- `Documentation/Editor/Guides/PlayInEditor.md`
- `Documentation/Editor/Architecture/PropertyEditing/ReflectedPropertyEditing.md`
- `Documentation/Runtime/Application/RuntimeLifecycle.md`
- `Documentation/Runtime/Rendering/Pipeline/ViewportRendering.md`

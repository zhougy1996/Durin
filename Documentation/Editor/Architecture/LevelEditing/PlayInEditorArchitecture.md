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

Before copying a partitioned World, PIE computes the
[residency groups](../../../Runtime/World/LevelSystem.md#world-partition-actor-references)
once from live editor state. The writer sees only persistent actors in the
Level and an empty partition descriptor array. The editor keeps its original
arrays, registration and selection throughout startup and rollback.

Each cell gets a session-owned template built from its actors, including
unsaved edits. Streaming creates independent instances from that template
on each load. Cell actors have no editor counterpart for Keep Simulation
Changes.

PIE starts from the parent map even when a child is the editing target.
The editor World keeps its persistent level, visible placements, current
level, unsaved transforms, registered components, collision bodies and
render scene. Starting, stopping or failing to start PIE emits no editor
placement notifications. Gameplay streams separate instances, including
when two placements reference the same source.

The active World supplies the default viewport scene. Each switch resets
temporal history and replaces the output receipt without advancing the map
generation. Late draws and failures belong to the receipt captured at
submission. A viewport bound explicitly to a scene keeps that binding and
receipt. Picking follows the level editor context, which changes its target
and clears selection when the World or current level changes.

Editor tools continue ticking. From startup through teardown,
`GetCapabilities().bEditWorld` denies ordinary editing. Actor and level
operations, script access and history replay must respect the session
boundary even though the editor objects remain registered. Keep Simulation
Changes uses its existing explicit mapping back to those objects.

After duplication, PIE reads the same Engine-owned project `Game` settings as
standalone startup, loads the optional native module, and resolves only the
configured fully qualified `AGameMode`. It calls `TryStartPlay` on the duplicate
with the resolved class. A configured resolution or bootstrap failure
retires the duplicate, clears the object mappings and returns viewport and
input routing to the editor without publishing Playing.

Normal stop and rollback after duplication share the same retirement path.
Each record keeps its World reachable by GC together with the fence queued
after scene cleanup. The editor can resume editing immediately. Once history
cleanup permits collection and that fence has completed, the editor marks
the transient PIE hierarchy as garbage through the Outer index. Only host
shutdown waits for unfinished play fences. Objects intended to survive the
session must be explicitly reparented before retirement.

## Session State

All ordinary stop sources use `DEditorEngine::RequestStopPlaySession()`.
Repeated requests set one flag. The current World update continues, including
remaining callbacks. A request during successful startup survives publication.
The editor consumes the flag after `DEngine::Tick` when host consumers are idle.
A request arriving later waits for the next editor Tick. Hosts without a loop
must advance the editor to observe completion.

The editor retains the selected play World through `EndPlayInEditor` and
blocks new sessions through teardown. Startup failure rolls back immediately.
During shutdown `PreExit()` owns teardown and cleans both Worlds without reselecting the editor.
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

The default game mode starts one local player with a possessed pawn. Level
Start follows the pawn unless a persistent camera opts into automatic
activation. Play From Camera creates a transient `PIE_EditorCamera`. After
`TryStartPlay` succeeds, the editor sets the local controller's
view target to that camera if both still exist. Gameplay sees its own view
target during BeginPlay. Without a controller, the editor uses the transient camera as a preview target.
Rendering can target the embedded scene viewport or a dedicated Mona window;
the engine retains and restores the editor viewport across the latter session.
If the target disappears, the controller returns to its pawn or its own eyes.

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
Standalone games receive the native window input stream. PIE targets either
the embedded scene viewport or its dedicated play window. Gameplay capture
and editor play commands have independent lifetimes. Focus loss, input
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

The workspace registers `FPlayWorldBindings` in the PlayWorld parent context.
F5 toggles play using the configured options. Ctrl+F5 requests a new window
from the level start, or stops an active session. F6 toggles pause and F7
steps a paused world. The workspace checks active chords and handles at most one transition per
frame in that order. Editor text input, popups and active transform drags
suppress workspace shortcuts. Toolbar hints follow rebinding.
[Viewport routing](ViewportEditing.md) keeps editing commands out of PIE.

### Dedicated play window

The editor owns one [session command list](../../../../Engine/Source/Editor/DurinEd/Private/Editor/PlayWorldCommands.cpp).
A workspace launch supplies its live play bindings. A direct engine launch uses
session defaults. The toolbar, workspace shortcuts and dedicated window share
Stop, Pause or Resume, and Step actions. Start and request preparation remain
with the workspace. Stop still requests teardown at the safe editor tick.

Bind the native window before showing it with
[`BindGameWindowInput`](../../../Runtime/Application/MonaWidgets.md#native-surfaces).
The focused window offers a fresh press to session commands before gameplay,
even with the mouse released or the world paused. A disabled command falls
through, including Step while running. The host consumes the repeats and
release of a claimed key. Escape normally reaches the existing mouse release
policy. Characters are independent game input. This window keeps ordinary game
keys and play shortcuts separate from the editor widget tree.

Teardown drops the list before retiring the viewport. The window retains
only a weak reference. A queued close revokes command dispatch immediately.

### Embedded play viewport

The scene panel resolves the native host, viewport focus and a left click
outside toolbars and popups. During capture Mona offers fresh key presses to
the same session actions as the dedicated window. The game receives other
presses, characters, motion, buttons and wheel events exclusively. Editor
capture flags cannot block gameplay during this interval. The opening click
and modifiers held before capture still release to the editor.

Escape, pause, focus loss and host replacement release gameplay capture.
The engine disables raw input and cancels player actions. Mona suppresses
the remaining repeats and releases of cancelled presses, including the key
that triggered pause. Fresh input returns to workspace routing on a shared
host. A dedicated window keeps its session actions. Neither window resumes
mouse capture on activation alone. GLFW can report Win32 capture loss on
ordinary button up, so this signal alone does not end relative cursor mode.

### History and restoration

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

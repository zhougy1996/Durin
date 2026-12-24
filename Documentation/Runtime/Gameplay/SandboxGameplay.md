# Sandbox Gameplay

Summary: Define the first Sandbox-owned playable graybox pawn, controls,
movement limits, camera composition, and native bootstrap.

Modules: Sandbox

## Startup and ownership

`Sandbox/Configs/Project.yaml` selects native module `Sandbox` and exact game
mode `Durin::Sandbox::ADefaultGameMode`. The game mode selects
`ADefaultPlayerController` and `APlayerPawn`. It spawns the pawn at the
first authored `APlayerStart` in stable Actor
order. `ThirdPersonTest` contains one intentional start at world location
`(-14, 0, 0)`.

The pawn owns exactly one `DSimpleGroundMovementComponent`, one independent
`DCapsuleComponent`, one collision-free `DStaticMeshComponent`, and one
`DCameraComponent`. To respawn after pawn destruction, call
`World->GetGameMode()->RestartPlayer(Controller)` on the active game mode.
The new pawn begins play before possession. A controller that still possesses
a pawn keeps it. Stop ends play for all actors. The host retires the entire
play World and creates a fresh one for the next session.

## Controls

`ADefaultPlayerController` registers the `Sandbox.Gameplay` mapping context.
`BuildControlIntent` reads its logical `Move`, `Look`, and `Jump` actions:

| Input | Semantic result |
| --- | --- |
| W / S | forward / backward movement |
| A / D | left / right movement |
| Space | jump held, pressed, and released state |
| Mouse X | pawn yaw |
| Mouse Y | camera pitch, with upward motion looking up |
| E | `Interact` button state, available to gameplay consumers |

`Interact` does not yet perform target selection or interaction. Binding slots
are `MoveForward`, `MoveBackward`, `MoveLeft`, `MoveRight`, `LookX`, `LookY`,
`Jump`, and `Interact`. `RebindControl` and `ResetControlBindings` validate and
atomically persist user overrides in `Saved/Configs/SandboxInput.bindings` below
the runtime launch directory; the next controller loads them at BeginPlay.
Escape remains reserved for the host capture policy. There is no controls editor
UI in this slice. See [input actions](InputActions.md) for contexts, consumption,
failure behavior, and the cancellation contract.

In editor Play, click the rendered game surface to capture the mouse before
using mouse look. Press `Escape` to release it without stopping Play; click the
game surface again to resume mouse input. Embedded and new-window Play use the
same rule. Standalone DurinGame captures its main window at startup and uses
the same `Escape` release and left-click recapture behavior. Focus loss, pause,
stop, or closing the gameplay window also releases the cursor and clears held
gameplay input.

Opposing digital inputs cancel. Digital movement scale is `1.0`; mouse delta
uses `0.1` intent units per pixel and is admitted through the Engine's bounded
one-sample control seam. Focus loss, pause, single-step, restart, and stop use
the shared Engine action cancellation and one-use semantics. Interrupted held
actions require release and a fresh press before resuming. Sandbox keeps no
duplicate input cache.

## Standalone Mona pilot

For Windows non-Shipping cooked Sandbox, clear `DURIN_MONA_SAMPLE` and set
`DURIN_MONA_GAME=1` before launch. Clear the latter variable and relaunch
to restore the default path. Use a cook containing the `Mona.Surface` program.
The [Sandbox layer](../../../Sandbox/Source/Runtime/Sandbox/Private/SandboxGameLayer.cpp)
shows the current local pawn's world position. It displays a waiting message
during respawn. Only the pause menu takes input.

The layer uses [Mona layout slots](../Application/MonaWidgets.md#layout-and-publication).
An overlay places the HUD below a full-surface shade and the scrolling menu.
Only the game chooses the outer inset, five percent of the shorter dimension
capped at 24 logical units. Size boxes request 350 units for the top-left HUD
and 360 for the centered menu. Both fit the available inset area.

- Press F10 or Start to pause. The pilot reserves F10 before gameplay bindings.
- The menu starts on Resume and wraps between Resume and Hide/Show HUD.
  Tab, Down and Right advance. Shift+Tab, Up and Left go back. D-pad up/down
  use the same previous and next commands. Focus stays inside the menu.
  Confirm with Enter, Space or A. Click a button to activate it. Scroll over
  the menu if the window is too short.
- Escape, Back and B cancel an active edit or popup first. An unhandled
  Back dismisses the menu. F10 and Start toggle it directly. Outside the menu
  Escape still releases the pointer. A game already paused stays paused.
- The first mapped GLFW gamepad is sampled while focused. Reconnect with
  buttons released. Keyboard and pointer remain available without a pad.
  Focus loss cancels a pressed button. Resume restores prior mouse capture
  only in a focused window. After a world change click to recapture if needed.

When the game layer detaches, the host releases its last HUD paint list even
if there is no replacement world. Consumers that already hold a snapshot can
finish using it. The detached host accepts no further menu input.

## Movement and camera tuning

The fixed first-slice tune is:

| Setting | Value |
| --- | ---: |
| Capsule radius / half height | `0.4 / 1.0 units` |
| Maximum horizontal speed | `6 units/s` |
| Horizontal acceleration | `24 units/s²` |
| Horizontal deceleration | `32 units/s²` |
| Gravity | `-20 units/s²` |
| Jump impulse | `8 units/s` |
| Maximum simulated delta | `0.05 s` |
| Maximum step height | `0.45 units` |
| Walkable floor normal Z | `0.7` |
| Look scale | `4°` per intent unit |
| Camera pitch range | `-80°` to `80°` |
| Camera offset | `(-6, 0, 3)` |

Movement input is interpreted in pawn-yaw space. Horizontal acceleration uses
an analytic constant-rate step so the focused 30/60/120 Hz matrix reaches the
same result. Gravity and jump use one vertical velocity; a press edge can jump
only while a downward Capsule query finds a walkable floor and is consumed
once. Movement uses a bounded set of Capsule sweeps, initial-overlap recovery,
surface sliding, floor snapping, and step-up/move/step-down attempts.
Non-finite, zero, or negative delta does not advance the solver, and positive
delta is capped at the documented maximum.

The pawn applies yaw to its root and pitch to its camera. Level Start therefore
uses the possessed pawn's discoverable camera through the generic controller
view target. Play From Camera remains an explicit host override and does not
change Sandbox camera ownership.

## Visual and limitations

The default `ThirdPersonTest` level is an open-air, UE-style graybox arena built
entirely from `/Engine/Models/Box`. A floor and four perimeter walls enclose the
play space without a ceiling. Its interior contains a broad raised platform, a
rotated-box ramp, return stairs, shoulder-height cover, a slalom lane, low cover,
and four tall corner landmarks for movement and camera checks.

The pawn loads Sandbox-owned `/Game/Models/GrayboxPawn`. Its persisted unit-box
geometry is scaled to `(0.5, 0.5, 1.0)` and offset to `(0, 0, 1)` so its base
rests on the ground plane. If the asset cannot load, the pawn logs the exact
path and asset error; possession, Capsule movement, and camera operation remain
valid.

`DSimpleGroundMovementComponent` collides only against supported simple World
bodies. The current Box-authored arena therefore supplies its floor, walls,
platform, rotated ramp, and stairs through `/Engine/Models/Box` collision.
Without collidable floor geometry the pawn falls; there is no global `Z = 0`
fallback. Moving platforms, dynamic rigid bodies, arbitrary triangle meshes,
and a production rigid-body backend remain unsupported. `DPhysicsComponent`
is intentionally absent so the pawn has one velocity and transform authority.

See [Runtime Collision](../Physics/Collision.md) for body, query, filtering,
and debug contracts.

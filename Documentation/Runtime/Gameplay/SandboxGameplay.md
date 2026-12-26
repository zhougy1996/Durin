# Sandbox Gameplay

Summary: Define the first Sandbox-owned playable graybox pawn, controls,
movement limits, camera composition, and native bootstrap.

Modules: Sandbox

## Startup and ownership

`Sandbox/Configs/Project.yaml` selects native module `Sandbox` and exact game
mode `Durin::Sandbox::ADefaultGameMode`. The game mode selects
`ADefaultPlayerController` and `APlayerPawn`. It spawns the pawn at the
first authored `APlayerStart` in stable Actor
order. The default level is `/Game/Levels/GrayboxStage15`.

`APlayerPawn` inherits its capsule root and movement component from
[Engine Character](CharacterMovement.md). Sandbox adds a collision-free
`DStaticMeshComponent` and a `DCameraComponent`. To respawn after pawn destruction, call
`World->GetGameMode()->RestartPlayer(Controller)` on the active game mode.
The new pawn begins play before possession. A controller that still possesses
a pawn keeps it. Stop ends play for all actors. The host retires the entire
play World and creates a fresh one for the next session.

## Riding the graybox platforms

From the default spawn, face forward and use the following routes. Each deck
is an authored mesh actor with a [moving platform component](CharacterMovement.md#moving-platforms-and-movement-bases).

| Route | Platform | What to try |
| --- | --- | --- |
| W + A | Lift | Approach as it descends. Step on at the bottom and ride 2.4 units up and back. |
| W | Turntable | Stop off-center. The deck carries the pawn and turns its view 36 degrees per second. |
| W + D | Shuttle | Intercept the deck near the middle of its route. Ride 5.4 units between endpoints. |

The lift and shuttle reverse every three seconds. Release movement keys to
ride, then press Space with a movement key to jump clear. The floor surrounds
all three platforms so the player can walk back for another attempt.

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
| E | Use the first visible interaction target in reach |
| Q | Focus for 3 seconds |
| R | Mend while focused |

Binding slots are `MoveForward`, `MoveBackward`, `MoveLeft`, `MoveRight`, `LookX`, `LookY`,
`Jump`, `Interact`, `Focus` and `Mend`. `RebindControl` and `ResetControlBindings` validate and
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
uses `0.015` intent units per pixel and is admitted through the Engine's bounded
one-sample control seam. Focus loss, pause, single-step, restart, and stop use
the shared Engine action cancellation and one-use semantics. Interrupted held
actions require release and a fresh press before resuming. Sandbox keeps no
duplicate input cache.

## Interaction and respawn

The GameMode builds one vocabulary per session. Use `ConfigureInteraction`
on a native interaction component attached to an Actor with blocking collision.
The existing graybox map has no authored pickups. The native tests spawn
targets at runtime and remove spent blockers as the scenario progresses.

A fresh, uncancelled Interact press uses the Pawn pose before movement.
The eye starts 1.6 units above the feet and reaches 3 units along gameplay
aim. Camera offsets have no effect. A brass key grants `Item.Key.Brass`.
A switch requires a live user with an `Item.Key` descendant and latches
on first use. A reusable hazard inflicts 40 environmental damage per use.
A health pickup restores up to 25 and remains available at full health.

Health starts at 100. On death the GameMode waits 0.25 seconds of World
game time and checks the original possession pair before retiring the Pawn.
`RestartPlayer` preserves the controller, player identity, score and roster.
The replacement starts with fresh health and facts. A missing start leaves
the controller unpossessed and logs the failure. Retry explicitly after
restoring a start. EndPlay cancels the pending timer.
See [Gameplay actions](GameplayActions.md) for the component contract.

## Abilities

Each new Pawn starts with 100 energy. Focus costs 20, grants
`State.Focused` for 3 seconds and has a 5-second cooldown. Mend costs 30
and samples `Attribute.MendPower` at commit, with a 1-second cooldown.
Its base is 25 and both power and energy have bounds of 0 to 100. Full health or missing
Focus prevents spending. Energy resets on respawn. There is no passive refill
or HUD indicator.

The Pawn registers two optional [effects](GameplayAbilities.md#effect-definitions-and-stacks).
Native scenarios apply them explicitly through ApplyEffect. The default map
does not start either effect.

| Effect | Behavior |
| --- | --- |
| `Effect.MendBonus` | Add 5 healing power per stack for 2 seconds, up to two stacks. Removing a stack leaves previously restored health intact. |
| `Effect.EnergyRecovery` | Restore up to 10 energy every second for 3.5 seconds. With timely dispatch the three pulses restore up to 30 total. |

A fresh admitted sample processes Interact, Focus and Mend in that order.
Possession change or lethal damage stops later actions. Holding a button
cannot repeat a cast. A living Pawn keeps effects across possession changes.
Death clears its [ability session](GameplayAbilities.md) before the existing
GameMode schedules restart.

An older profile can already bind Q or R to another action. Explicit saved
mappings win. For a conflicting new default the controller selects the first
available key from F, G, H, J, K, L, Z, X, C and V in that order. Startup
leaves the file alone. Saving persists the selected alternatives and reset
restores all defaults.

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

Sandbox supplies these settings.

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
| Look scale | `8°` per intent unit |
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

Sandbox reads actual root yaw after platform transport, applies camera
pitch and requests any additional root yaw from Engine movement. Level Start therefore
uses the possessed pawn's discoverable camera through the generic controller
view target. Play From Camera remains an explicit host override and does not
change Sandbox camera ownership.

## Visual and limitations

The pawn resolves its mesh through the configured `DefaultData` asset.
It scales the mesh to the capsule diameter and height relative to the
normalized mesh size and offsets the visual by one half height. If the asset cannot load, the pawn logs the exact
path and asset error; possession, Capsule movement, and camera operation remain
valid.

`DCharacterMovementComponent` collides only against supported simple World
bodies. Use simple collision for floors, walls, ramps and steps.
Without collidable floor geometry the pawn falls; there is no global `Z = 0`
fallback. The player inherits [moving platform support](CharacterMovement.md#moving-platforms-and-movement-bases)
from Character. Fully simulated rigid-body interaction remains outside the
capsule solver. `DPhysicsComponent`
is intentionally absent so the pawn has one velocity and transform authority.

See [Runtime Collision](../Physics/Collision.md) for body, query, filtering,
and debug contracts.

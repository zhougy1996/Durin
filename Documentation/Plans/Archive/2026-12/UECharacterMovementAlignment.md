# UE Character Movement Alignment Plan

Summary: Move Sandbox capsule locomotion into a reusable Engine Character, preserve existing play behavior and qualify walking, falling, flying and custom movement against UE 5.8.4 responsibilities.

Last reviewed: 2026-12-27

Status: Archived
Completed: 2026-12-27

## Current Status

Stages 0–5 passed on macOS arm64 with the changes in this commit on
base `dcc508e0e`. Compared against the local UE 5.8.4 release in `UESource`, including
`SetMovementMode`, `StartNewPhysics`, `ProcessLanded`, `IsValidLandingSpot`,
`StepUp`, `TwoWallAdjust`, `PhysFlying` and `PhysCustom`.
See the [runtime contract](../../../Runtime/Gameplay/CharacterMovement.md).

### Evidence

- Both projects were searched for the old type, component names, public
  accessors and serialized references. Only Sandbox C++ needed migration.
  Construction creates the capsule before attachments. Possession clears
  stale samples on detach. Pawn tick consumes one sample. Accepted primitive
  moves queue overlap transitions for World delivery. Destruction detaches
  controllers and retires components.
- Baseline on `MacOS-arm64-Debug-DurinEditor` passed full
  `SandboxGameplayTests`, `WorldTests`, `PhysicsSceneTests` and
  `InputActionTests`. Additional legacy cases for invalid delta, ledge
  departure and steep geometry passed. Raw receipts and temporary trace
  captures are under ignored `Build/Character/`.
- Before and after migration, holding W for two seconds at 30, 60 and
  120 Hz ended at X 11.250000625849, Y 0 and Z 0.001. Reference,
  Production and Compare agreed at 60 Hz within 1e-8 per axis. W plus
  Space and a first-frame mouse delta of (1000, -1000) at 60 Hz reached
  Z 1.6 on frame 24, landed on frame 48 and retained yaw and pitch of 8°.
  At frame 121 velocity was (5.94161, 0.835039, 0). Two intermediate
  horizontal samples differed in the last printed digit. The thin trigger
  sequence remained `+A-a`.
- Step-down now requires walkable support. A capsule contact on a rounded
  lip can use a verified tread on the same component inside its footprint.
  This avoids a second lift through the overhead trigger at height 0.44.
  All three query policies passed the focused traversal matrix.

- Final `MacOS-arm64-Debug-DurinEditor` run passed the same four complete
  targets, including 36 Character cases (15 individual and seven across
  three policies). See `Build/Character/final.xml`. Input and collision
  assertions were retained. The airborne jump, apex, landing and camera
  checks now include fixed-frame assertions.
- Built `SandboxGameReceipt` and `SandboxPluginBuild` on
  `MacOS-arm64-Debug-DurinGame`. Refreshed the stale Editor plugin inventory
  and cooked 11 packages to `Build/Character/Cook`. The standalone Metal
  smoke used the default GrayboxStage15 level. An initial synthetic input
  on the first application sample missed jump and look while the pawn was
  above the floor. Repeated after 30 neutral 60 Hz ticks with support
  confirmed at Z 0.001. W, Space and mouse delta (100, -100) over 90 ticks
  produced apex 1.601, yaw/pitch 8° and a grounded end at
  (8.169712, 1.148178, 0.001). Destruction and restart restored possession
  and camera on a new pawn. The temporary automated command used synthetic
  game input, so physical device capture was outside this check. Removed
  the command, rebuilt Game and confirmed five ticks and clean shutdown
  (`Build/Character/scripted2.log`, `Build/Character/finalStandalone.log`).

## Goal

An Engine-only character can move, jump, land and traverse obstacles without
a Sandbox module, mesh, camera or local player. Sandbox keeps its reflected
`APlayerPawn` identity, controls, foot-relative spawn position, visuals and
tuning. Ordinary Pawns retain their current dispatch and velocity semantics.

Use [gameplay roles](../../../Runtime/World/LevelSystem.md#gameplay-roles-and-player-restart),
[Sandbox movement](../../../Runtime/Gameplay/SandboxGameplay.md#movement-and-camera-tuning)
and [component overlaps](../../../Runtime/Physics/Collision.md#component-overlap-events)
as migration constraints. This plan moves reusable rules out of the game
module while leaving selection of a movement policy to each Pawn.

## UE 5.8.4 source comparison

Reviewed the release identified by `Engine/Build/Build.version`. Paths below
are relative to `Engine/Source/Runtime/Engine/`. Use these behaviors to design
Durin-native code and tests. Numerical parity with UE is outside scope.

| Source and symbols | Durin application |
| --- | --- |
| `Private/Character.cpp` constructor, `CheckJumpInput`, `Landed`, `OnMovementModeChanged` | Character owns the capsule and movement component and exposes gameplay callbacks. A mesh is optional. |
| `Classes/GameFramework/{MovementComponent,NavMovementComponent,PawnMovementComponent,CharacterMovementComponent}.h` and `Private/Components/PawnMovementComponent.cpp` | UE layers navigation below Pawn movement. Keep Durin's existing `DPawnMovementComponent` base and validate the owning character and root. Defer intermediate bases until another consumer needs them. |
| `Private/Components/MovementComponent.cpp` — `SafeMoveUpdatedComponent`, `ResolvePenetrationImpl`, `SlideAlongSurface`, `TwoWallAdjust` | Use existing swept primitive movement for accepted poses. Bound recovery, sliding and corner retries in the solver. |

The remaining references are in `Private/Components/CharacterMovementComponent.cpp`.

| UE functions | Behavior to qualify |
| --- | --- |
| `PerformMovement`, `StartNewPhysics`, `GetSimulationTimeStep`, `SetMovementMode` | Dispatch by mode and carry unused time across transitions under a single iteration budget. Preserve the Durin frame cap. |
| `FindFloor`, `ComputeFloorDist`, `IsWalkable`, `IsValidLandingSpot` | Distinguish a blocking contact from valid support. Share the slope rule and check landing geometry. |
| `PhysWalking`, `MoveAlongFloor`, `StepUp` | Follow ramps and validate the complete step. UE can revert scoped moves. Durin must probe first because published movement can already have emitted overlaps. |
| `DoJump`, `PhysFalling`, `ProcessLanded`, `SetPostLandedPhysics` | Notify landing with impact velocity while falling. Recheck ownership and mode after user code before applying the default transition. |
| `PhysFlying`, `PhysCustom` | Provide gravity-free swept travel and a bounded native extension point independently of ground movement. |

## Ownership and parallel work

- Engine owns `ACharacter : APawn` and
  `DCharacterMovementComponent : DPawnMovementComponent`. Use the inherited
  velocity and the capsule root as the sole movement authority. Keep solver
  helpers private. Physics owns query results and overlap publication.
- Sandbox owns player look, camera pitch, meshes, bindings and the values
  passed to Engine movement settings. Keep `SandboxGameLayer`, Mona and
  Editor UI unchanged. Use native test worlds with primitive geometry.
- Do not change Renderer, RHI, shaders, mesh import, asset formats, Cook,
  maps or generated content. No changes to startup, World tick scheduling
  or physics backends. Check shared Pawn, component, reflection and test
  files against concurrent work before editing. Defer overlapping changes
  until integrated and record the dependency here.
- Moving bases, crouch, swimming, arbitrary gravity, animation, root motion,
  navigation, replication, prediction and replay are separate work. No
  placeholder modules or unused mode entries for them.

## Implementation Stages

### Stage 0: Establish the Sandbox movement baseline

- [x] Trace construction, possession, tick, overlap and teardown through
  Engine and Sandbox. Search both projects in `Durin.dworkspace` for public
  types, default component names, reflected references and serialized uses
  before changing inheritance or retiring the Sandbox component.
- [x] Run `SandboxGameplayTests` and the affected native gameplay and
  collision suites on macOS. Record revision, preset, cases and outcomes.
  Keep raw traces under ignored `Build/`. Capture position, velocity, jump
  apex, landing time, camera angles and trigger order for scripted inputs.
- [x] Pin the two-second 30/60/120 Hz forward test (adjacent X differences
  at most `1e-4`) and 60 Hz Reference/Production/Compare position differences
  at most `1e-8` per axis. Record existing failures separately. Add missing
  characterization for invalid delta, ledge departure and steep step tops.

Exit when the migration has reproducible comparisons and intentional changes
are distinguished from regressions. Preserve current behavior for ambiguous
cases until a focused test documents the selected rule.

### Stage 1: Establish Character ownership and movement dispatch

Depends on Stage 0. Keep the existing Sandbox pawn playable during this stage.

- [x] Construct a reflected Character with one Pawn-profile capsule root and
  one registered movement component. Preserve the foot origin by offsetting
  the local capsule center by half height. Verify spawn, duplicate, restart,
  possession transfer and teardown without a mesh or camera.
- [x] Retain the Pawn tick as the only movement dispatch. Allow Character to
  opt into neutral intent on an advancing tick with no submission. Keep
  ordinary Pawns intent-driven. Verify unpossessed dispatch advances,
  pause suppresses updates, single-step advances once and transferred input
  never replays. No second component tick.
- [x] Define a character hook that converts admitted intent into world-space
  movement and desired facing once per update. The solver commits root yaw.
  Consume jump edges once across all slices. Ignore non-finite or nonpositive
  delta before invoking look or movement. Cap simulated time at 0.05 seconds.

Exit with Engine-only lifecycle and dispatch tests, including an ordinary
Pawn control case and rejection of a foreign or destroyed movement target.

### Stage 2: Implement walking, falling and landing

Depends on Stage 1. Extract the existing analytic acceleration and gravity
integration into Engine. Retain the old solver only until Sandbox migration.

- [x] Implement Disabled, Walking and Falling with a single mode transition
  path. Disabled clears movement. Probe initial support without a spurious
  landing. Track hit, distance and walkability together. Refresh support
  after displacement, teleport and geometry changes.
- [x] Preserve Sandbox speed 6, acceleration 24, braking 32, gravity -20
  and jump speed 8 in Durin units. Make air control configurable with the
  existing horizontal response as the Sandbox baseline. Reject airborne
  presses, clear upward velocity on ceilings and verify unpossessed falling.
- [x] Consume only elapsed time on impact. Pass remaining time into the
  next mode without restarting the frame budget. Bound zero-time retries,
  sweeps and transitions. Test a large delta and several contacts in one tick.
- [x] Deliver one landing callback per valid airborne landing, then change
  to Walking if still applicable. Notify actual mode changes once. Revalidate
  handles after callbacks and overlap dispatch. Test destruction, disabling
  movement and a callback-selected mode without overwriting that decision.

Exit with tests for jump, apex, ceiling, ledge, landing and callback order,
including no second jump or duplicate landing during a split frame.

### Stage 3: Qualify capsule contact and obstacle traversal

Depends on Stage 2. Use Engine fixtures without project assets.

- [x] Cover bounded initial penetration recovery, glancing slide, inside
  corners, ramp ascent and descent, floor snap and steep-slope rejection.
  Exercise both sides of the normal-Z threshold 0.7 and step limit 0.45.
- [x] Replace the current step-down positive-Z test with validated support.
  Probe up, forward and down before committing. Reject blocked headroom,
  excessive rise, unsupported edges and unwalkable tops. Stop if the actual
  committed path diverges or a callback invalidates the mover.
- [x] Assert rejected probes produce no touch events. Check accepted
  segments and thin triggers for ordered begin/end events with no duplicate
  publication. Run the same cases across supported scene query policies.

Exit with stable resting height, bounded work in corners and no traversal
through blocking geometry. Record any deliberate change from Stage 0.

### Stage 4: Migrate Sandbox and retire the project solver

Depends on Stage 3. Keep `APlayerPawn` as the project-facing type.

- [x] Derive it from `ACharacter`. Preserve capsule radius 0.4, half height
  1.0, attachments, yaw-relative movement, camera limits and project tuning.
  Remove the friend dependency and project-specific cast from movement.
- [x] Migrate consumers and reflected component references together. Remove
  `DSimpleGroundMovementComponent`, redundant storage and duplicate helpers.
  Verify the existing GameMode, player defaults and restart path without
  changing asset data. Resolve any persisted type dependency before removal.
- [x] Compare Stage 0 traces and run affected Engine and Sandbox suites.
  Exercise a second Engine-only character with different dimensions and
  speed to prove the solver has no project-specific constants.

Exit with one implementation, unchanged input and camera behavior, and the
existing Sandbox movement and collision assertions passing without relaxation.

### Stage 5: Add flying and native custom movement

Depends on Stage 4. Keep these capabilities independent of Sandbox bindings.

- [x] Support a three-axis native movement request for Flying with bounded
  acceleration, braking and collision. Verify no gravity or floor snap and
  correct support selection when returning to ground movement.
- [x] Dispatch Custom by a project-defined identifier through a native hook.
  Require the same capsule authority and time budget. Test a short dash,
  missing handler, zero progress, blocked exit and transition back to Falling.
- [x] Run the final affected Engine and Sandbox tests on macOS arm64. Smoke
  test standalone Sandbox movement, jumping, camera and respawn. Record
  revision, preset, input conditions, results and remaining limitations.
- [x] Publish the reusable contract in Runtime/Gameplay, update the World
  and Sandbox ownership descriptions, and validate the completed plan.

Exit when all supported modes have executable coverage and the game project
can extend movement without copying the ground solver.

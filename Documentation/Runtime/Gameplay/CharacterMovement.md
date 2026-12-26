# Character Movement

Summary: Define capsule ownership, input conversion, simulation time, support and native movement extensions.

Modules: Engine

Last reviewed: 2026-12-27

## Ownership and dispatch

Use `ACharacter` when a Pawn needs swept capsule locomotion. Its
`CollisionCapsule` root has the Pawn profile and a local center one half
height above the actor origin. Pass radius and half height to the protected
constructor for a different footprint. Attach optional visuals and cameras
relative to the feet. `GetCharacterMovement()` resolves the single selected
`DCharacterMovementComponent`. It inherits velocity from
`DPawnMovementComponent` and requires the registered, live capsule of its
own Character as the root.

[Pawn tick](../World/LevelSystem.md#gameplay-roles-and-player-restart)
consumes one pending sample. A Character also advances with neutral input
when unpossessed. Pause and single-step follow World scheduling. Invalid or
nonpositive deltas discard the sample before look or movement. Positive time
is capped at 0.05 seconds per update.

Override `BuildMovementRequest` to transform the admitted sample once.
The default maps forward to world X and right to Y. Return a world direction
and optional yaw in degrees. The solver bounds input magnitude to one and
commits yaw to the root. Only Flying uses the vertical input axis.

## Ground and contact

Configure `Settings` in the character constructor. Speeds use world units
per second, acceleration and braking use units per second squared, and gravity
acts along Z. Air control scales horizontal acceleration and braking. Walking
requires downward support at or above the configured normal-Z threshold.
`IsGrounded()` probes the current pose, including after teleports or geometry
changes. A supported jump press is consumed once. Falling integrates through
the apex and clears upward speed at a ceiling.

The same iteration budget covers impacts, recovery, slides and mode changes.
A blocking sweep consumes its elapsed fraction. The next slice uses the
remaining time and impact velocity. Walking projects travel along ramps.
A step needs clear upward and forward sweeps and a walkable downward result.
At a rounded lip the solver can confirm the tread inside the capsule footprint
on the same component. Only accepted segments use `MoveComponent`, preserving
[ordered overlap publication](../Physics/Collision.md#component-overlap-events).

## Moving platforms and movement bases

Add `DMovingPlatformComponent` to an actor with a blocking primitive root
to drive an elevator, ferry or turntable. Set `LinearVelocity` in world units
per second and `AngularVelocityDegrees` as a world axis times degrees per
second. A positive `OneWaySeconds` reverses linear travel at that interval,
preserving overshoot across frames. Its default of zero keeps linear travel
continuous. Rotation always continues around the actor origin. A static primitive root is promoted
to Kinematic during play and restored on EndPlay. The driver prescribes
motion without sweeping the platform itself. It does not simulate forces,
crushing or push objects that are standing beside it.

Characters can also ride primitives moved by game code. The walkable floor
selects the exact primitive exposed by `GetMovementBase()`. A Static body
supports walking but cannot carry a rider. Kinematic and Dynamic bodies
carry riders independently of collision channel. Use `SetPhysicsBodyMotionType`
to distinguish relocation of static geometry from continuous platform
motion. A body marked Dynamic does not acquire a physics solver.

The character keeps a generation-checked component key and the last accepted
world poses. Its feet follow the rigid change of the base transform. Walking
changes the point carried next frame. The capsule stays upright. Yaw follows
the base unless `bIgnoreBaseRotation` is enabled. A scale change or external
relocation of the rider invalidates the old offset. Removing the base or
changing mode releases the relationship without attaching scene components.

Transport uses a swept capsule move. Only the supporting body is excluded
for that move. Rails on the same actor, walls and triggers still participate.
A blocked rider keeps the accepted pose and receives
`OnUnableToFollowBaseMove`. Support is checked again before further walking.

[Tick prerequisites](../World/TickScheduling.md#ordering) allow the base
actor and its eligible components to move first, even in a different active
level. A Physics-phase driver defers transport until PostPhysics. This
one-shot update does not consume input, integrate gravity or accelerate again.
Drive platforms in PrePhysics or Physics. PostPhysics and timer callbacks
are too late to guarantee same-frame transport.

Jumping or walking off adds the base velocity once on transition from
Walking to Falling. `GetImpartedMovementBaseVelocity()` combines translation
with angular velocity crossed with the world offset from pivot to feet.
The solver measures both from successive poses over the actual tick duration.
Rotation uses the shortest arc, so keep rotation below 180° per update.
Disable `bImpartBaseAngularVelocity` to omit the tangential term or use
`bImpartBaseVelocityX`, `bImpartBaseVelocityY` and `bImpartBaseVelocityZ`
to select the final axes. These options leave grounded transport unchanged.

## Modes and callbacks

Call `SetMovementMode` to change modes. Disabled clears velocity. Walking
checks support on the next update and switches to Falling over empty space.
Flying accelerates and brakes in three dimensions without gravity or snap.
`OnMovementModeChanged` receives the previous mode and custom ID only on
an actual change. `Landed` sees the impact velocity while still Falling.
The default transition to Walking requires a live mover, unchanged Falling
mode and confirmed support after the callback.

For a native dash, select Custom with a project ID and override
`GetCustomMovement(Id, AvailableSeconds)`. Return a velocity, positive
duration and next mode. Track any multi-frame duration in the project.
The component limits each segment to the time available and sweeps it.
A missing handler, invalid segment or block clears velocity and returns to
Falling. A handler can select a different mode directly, which discards
its proposed segment. Keep movement and overlap publication in the solver.

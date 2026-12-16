# World Publication and Startup Levels Plan

Summary: Publish Game and PIE Worlds before gameplay and prepare explicitly required placements before committing travel.

Last reviewed: 2026-12-16

Status: Archived
Completed: 2026-12-16

## Current Status

Stage 3 completed. P4 is ready for planning.
This is P3 of [Level System UE Alignment](../../../Roadmaps/Archive/2026-12/LevelSystemUEAlignment.md).

Stage 0 on 7751c921b plus characterization passed WorldTests and
EditorHostToolTests on Win64-Debug-DurinEditor. The legacy Game test
observed candidate BeginPlay before departing EndPlay, with cancellation
still possible. PIE already publishes before play and leaves Visible entries
unloaded at return. UE sets the current World at UnrealEngine.cpp:16508
before BeginPlay at 16661. Durin keeps precommit cancellation.

Stage 1 on 69f257b8a plus publication changes passed 259 WorldTests and
39 FLevelMapLifecycleTests on Win64-Debug-DurinEditor. Explicit mode classes
are validated before commit. Ready allows cancellation after registration.
Publishing closes cancellation and replaces the parallel publication flag.
BeginPlay returns a diagnostic on rejection or exception. Tests observed the
departing and incoming Worlds during their respective callbacks, cleanup
after an injected exception, and editor restoration after a missing start.

Stage 2 on b7239240b plus startup readiness passed 260 WorldTests and
40 FLevelMapLifecycleTests on Win64-Debug-DurinEditor. Both Game and PIE
used the only PlayerStart in the required child. Game preserved its previous
World on missing assets, cancellation during loading and demand withdrawal
after Ready. PIE observed the published context from subsystem BeginPlay
and restored the editor on a deferred stop. Tests also covered round trips,
unloading after startup and ordinary Visible placements remaining unloaded.

Stage 3 on 79ab852c8 passed build all on Win64-Debug-DurinEditor.
The affected selection against 7751c921b included 84 targets. Validation
focused on startup and streaming consumers. The final Stage 2 WorldTests
result applies unchanged. LevelMutationTests (83), EditorHostToolTests (81),
AssetCookTests (39), CookFunctionalTests (47), SandboxGameplayTests (15),
both road-scene integration targets and RoadGraphContractTests (14) passed.
Other platforms, GPU qualification and interactive play were not exercised.

The [runtime lifecycle](../../../Runtime/Application/RuntimeLifecycle.md) and
[startup levels](../../../Runtime/World/LevelSystem.md#startup-levels) own the
published contracts. P4 must preserve required readiness when individual
activation steps span more than one update.

## Goal

Follow UE 5.8.2 UEngine::LoadMap in Private/UnrealEngine.cpp for departing
World teardown and SetCurrentWorld before BeginPlay. Use the distinction
between always-loaded readiness and ordinary streaming in Private/World.cpp.
Keep Durin's reversible preparation and separate candidate scene for Game.
An initialized candidate may have a context. Only the published World may
start gameplay. Late cancellation cannot undo publication.

Append VisibleAtStartup to the serialized initial target without renumbering
existing values. It requires visibility at startup and permits later unloading.
Keep Visible asynchronous. Reuse P2 entry transitions and exclude generated
cells. Game advances on frame boundaries. PIE prepares synchronously and
restores the editor on failure. Leave incremental activation and spatial
priority for P4 and P5.

## Implementation Stages

### Stage 0: Characterize publication and ordinary streaming

- [x] Trace Game, PIE and UE against P2. Pin the legacy callback ordering
  and ordinary Visible behavior with passing World and editor tests.

### Stage 1: Publish gameplay Worlds before BeginPlay

- [x] After Stage 0 validate mode selection before commit, move gameplay
  after publication and retire the previous World in its own context.
  Replace cancellation from BeginPlay with preparation cancellation.
- [x] Verify callback order, late cancellation and diagnostic teardown on
  rejected or throwing startup in Game and editor restoration in PIE.

### Stage 2: Prepare explicitly required startup levels

- [x] After Stage 1 extend placement defaults and reuse streaming for
  cancellable Game preparation and synchronous PIE preparation. Fail closed
  on missing sources or interrupted activation before replacing the host.
- [x] Verify required level readiness at gameplay start, cancellation,
  failure, ordinary asynchronous visibility and serialized defaults.

### Stage 3: Validate consumers and publish startup contracts

- [x] After Stage 2 follow [build](../../../Agents/BuildAndRun.md) and
  [test](../../../Agents/Testing.md) guidance. Build all for the shared reflected
  target and World API. Exercise World, editor, Cook, Sandbox and RoadWeaver.
- [x] Update runtime lifecycle and level contracts, record coverage limits,
  validate documentation and hand off to P4.

# World Exit and Deferred Cleanup Plan

Summary: Separate admission closure from cleanup, drain callback requests once and guarantee gameplay rollback after user callback faults.

Last reviewed: 2026-12-16

Status: Archived
Completed: 2026-12-16

## Current Status

Stage 4 completed. R1 and R2 can be planned independently.
This is R0 of [Level Lifecycle and Runtime Contracts](../../../Roadmaps/LevelLifecycleAndRuntimeContracts.md).

Stage 0 on 5676c693b plus the exit probe passed 264 WorldTests on
Win64-Debug-DurinEditor. The probe saw live resources in EndPlay and
detached levels and deinitialized services immediately after it returned,
before the owner's CleanupWorld call. The travel reason reached Actor and
component once. Subsystem, timer and input callbacks depend on deferred
cleanup. Host initialization can close before context registration.

Stage 1 on 4ec067cdb plus the exit changes passed 265 WorldTests and
40 FLevelMapLifecycleTests. BeginTearingDown kept the level and services
through EndPlay. Explicit cleanup during EndPlay waited for remaining
Actors. Registered host consumers stayed live until PreExit. Unpublished
initialization handled host cancellation locally. The World no longer
re-enters public stop and cleanup operations from its scope destructor.

Stage 2 on adec74bfa plus reverse dispatch passed 267 WorldTests.
Faults before the Actor base call, during component exit, in travel and
during a deferred stop completed cleanup. Replay succeeded. An initial
GC probe observed RemovedFromWorld because pending-kill Actors bypass
live dispatch. Final removal now uses Quit during shutdown. Streaming
withdrawal still reports RemovedFromWorld and preserves fault diagnostics.

Stage 3 on 60398e9e4 plus bootstrap rollback passed 268 WorldTests
and 40 FLevelMapLifecycleTests. Player-start selection and possession
faults preserved authored membership. A second fault while detaching
the pawn did not replace the possession error. A subsequent session
started and stopped on the same World.

Stage 4 on 09609a231 passed the Win64-Debug-DurinEditor all build.
The affected query from 5676c693b selected 82 targets. Validation focused
on lifecycle consumers and reused the unchanged Stage 3 WorldTests (268).
LevelMutationTests (83), EditorHostToolTests (81), AssetCookTests (39),
CookFunctionalTests (47), SandboxGameplayTests (15), both road-scene
integration targets, RoadGraphContractTests (14), GameExportContractTests
(31), EngineGarbageCollectionTests (10), EditorOperationTests (409) and
AssetRuntimeLifecycleTests (2) passed. The editor suite includes the 40
focused cases. This covers injected gameplay exceptions on Win64 Debug.
It excludes other platforms, GPU qualification and arbitrary failures in
unregistration or destruction extensions.

See [World Operation Boundaries](../../../Runtime/World/LevelSystem.md#world-operation-boundaries)
for the caller contract. PIE session scheduling remains R1 work.

## Goal

Use UE 5.8.2 CL 56702186 Private/World.cpp:6138-6223 and
Private/UnrealEngine.cpp:16183-16302 for owner-driven teardown. Keep
Durin's replayable EndPlay for live Worlds, first accepted stop reason,
reverse callbacks, GC safety and subsystem notification batches. A callback
fault must not strand the World in EndingPlay or escape an operation
destructor. Keep PIE session scheduling in R1 and GameMode policy in R3.

## Implementation Stages

### Stage 0: Characterize stop and teardown boundaries

- [x] Trace host, callback and GC callers. Capture selection and resource
  lifetime through EndPlay, second cleanup and stop reason. Run WorldTests.

### Stage 1: Separate admission closure from deferred cleanup

- [x] After Stage 0 make BeginTearingDown close admission only. Drain explicit
  cleanup and stop requests once after active work. Preserve first reason,
  initialization cancellation, owner order and idempotence. Migrate consumers
  and check World, map travel and editor lifecycle tests.

### Stage 2: Finish reverse dispatch after callback faults

- [x] After Stage 1 ensure Actor and component faults cannot skip siblings,
  gameplay release or subsystem shutdown. Cover direct and deferred exits,
  GC, travel and replay. Remove redundant phase checks.

### Stage 3: Roll back interrupted gameplay bootstrap

- [x] After Stage 2 share one rollback path for rejected and throwing startup
  before session publication. Verify actor membership, stop and retry.

### Stage 4: Validate consumers and publish exit contracts

- [x] After Stage 3 follow [build](../../../Agents/BuildAndRun.md) and
  [test](../../../Agents/Testing.md) guidance. Build all for the shared World
  changes. Verify World, editor, Cook, Sandbox and RoadWeaver. Record
  limitations and update lifecycle contracts and roadmap.

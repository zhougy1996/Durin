# Ordinary Map Travel Plan

Summary: Retire the old Game World before loading and publishing its replacement, with one scene owner and explicit failure boundaries.

Last reviewed: 2026-12-16

Status: Archived
Completed: 2026-12-16

## Current Status

Stage 3 completed. P5 is ready for planning.
This is P3.1 of [Level System UE Alignment](../../../Roadmaps/Archive/2026-12/LevelSystemUEAlignment.md).

Stage 0 on a7131516c with the scene probe passed all 261 WorldTests on
Win64-Debug-DurinEditor. Destination scene creation still sees the old
World and scene. UE UnrealEngine.cpp:16259-16302 retires and clears the
previous World before LoadPackage at 16410. SetCurrentWorld at 16508
precedes InitWorld at 16530. Launch still ticks a running host during
travel, so the published destination must wait for required levels.

Stage 1 on 855b1335f plus ownership changes passed 261 WorldTests and
40 FLevelMapLifecycleTests on Win64-Debug-DurinEditor. Scene creation saw
no old scene or context. Subsystem initialization and component registration
saw the selected World. Required-level, initialization and BeginPlay failures
cleared the destination. Late cancellation did not restore the old World.
Ordinary host ticks did not advance optional placements during startup.

Stage 2 on 294b7a257 plus load ordering changes passed 262 WorldTests
and 40 FLevelMapLifecycleTests on Win64-Debug-DurinEditor. Canceling
preflight preserved a reusable caller preload. Invalid metadata and mode
overrides left play intact. During loading the previous World was collectible
and shutdown dropped completion. Redirect and revisit tests passed.

Stage 3 on b79f43710 passed the Win64-Debug-DurinEditor all build.
The affected query from a7131516c returned 79 targets. Validation focused
on travel consumers and reused the unchanged Stage 2 WorldTests result.
LevelMutationTests (83), EditorHostToolTests (81), AssetCookTests (39),
CookFunctionalTests (47), SandboxGameplayTests (15), both road-scene
integration targets, RoadGraphContractTests (14) and ViewportTests (172)
passed. The viewport filter excluded FSceneViewportResourceTests due to
the pipeline assertion reproduced in [P1](PersistentLevelWorldActivation.md).
This run excludes GPU qualification and other platforms.

Ordinary travel requests frame-end collection when replacing a World.
It does not guarantee a full purge before loading. Explicit caller preload
can precede teardown. Nonresident serialized modes can fail after teardown.
Runtime duplication still isolates source assets across visits.

## Goal

Follow local UE 5.8.2 UEngine::LoadMap in Private/UnrealEngine.cpp. Keep
ordinary Game travel asynchronous. Validate the request before teardown.
End play and clear the previous World and scene before constructing the
destination. Publish before subsystem setup, level registration and gameplay.
After teardown a failure leaves no active gameplay World and reports a
diagnostic. Do not recreate the old session.

Keep typed object and package paths, redirects, preload ownership, completion
delivery, P3 startup levels and P4 work limits. Retain runtime duplication
for asset isolation until P6. Editor document replacement and PIE restoration
remain separate. Do not add seamless travel, a transition map or a fallback map.

## Implementation Stages

### Stage 0: Characterize ordinary travel ownership

- [x] Trace Engine, Game, Launch, editor and project consumers against UE.
  Measure old scene and World ownership at scene creation and startup.
  Exit with passing travel and cancellation tests.

### Stage 1: Publish one runtime World before initialization

- [x] After Stage 0 remove candidate World and scene storage, Ready and
  repeated readiness checks. Close cancellation before retiring the old
  session and publish before initialization. Gate ordinary simulation during
  preparation and clean up the destination on failure.
- [x] Verify ordering, callbacks, required level failures, late cancellation,
  startup and retry. Preserve editor and PIE behavior.

### Stage 2: Move package loading behind the travel boundary

- [x] After Stage 1 narrow preflight to request and available metadata,
  resident validation and caller preload. Start async destination loading
  after release. Preserve package redirects, primary preload and GC roots.
- [x] Verify early cancellation, failure before and after teardown, empty
  context during loading, shutdown and retry. Run World and editor tests.

### Stage 3: Validate travel consumers and publish contracts

- [x] After Stage 2 follow [build](../../../Agents/BuildAndRun.md) and
  [test](../../../Agents/Testing.md) guidance. Build all for the public phase and
  Engine changes. Check startup, editor, Cook, Sandbox and RoadWeaver callers.
- [x] Publish lifecycle and recovery contracts, record limits, validate
  documentation and return the roadmap to P5.

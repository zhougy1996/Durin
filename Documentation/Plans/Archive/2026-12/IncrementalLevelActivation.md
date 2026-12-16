# Incremental Level Activation Plan

Summary: Bound streaming registration, gameplay admission and reverse work while preserving ownership, rollback and startup readiness.

Last reviewed: 2026-12-16

Status: Archived
Completed: 2026-12-16

## Current Status

Stage 3 completed. P5 is ready for planning.
This is P4 of [Level System UE Alignment](../../../Roadmaps/Archive/2026-12/LevelSystemUEAlignment.md).

Stage 0 on 2446f8d26 plus the fixture passed both FWorldStreamingTests
on Win64-Debug-DurinEditor. One 64-actor PIE cell with two components per
actor took 8,320 actor-array probes in one activation update. The separate
in-memory instance update took 30,185 us in this sample, including duplication
and transform setup. No I/O or registration occurred in that interval.
UE World.cpp:3886 and 3947 separate component registration and actor routing.
Durin currently does both in one call, including on startup and editor mounts.

Stage 1 on 44b4fa387 plus slot hints passed 261 WorldTests and 40
FLevelMapLifecycleTests on Win64-Debug-DurinEditor. The same activation
used 256 array probes. Instance update was 30,543 us in this sample.
The array remains authoritative after editor replay, detachment and cook.
The registration loop checks owner and the existing owned-component bit.

Stage 2 on cd22d838a plus resumable work passed 261 WorldTests and 40
FLevelMapLifecycleTests on Win64-Debug-DurinEditor. Eight slots per update
produced 24 registration updates, eight gameplay updates and 24 reverse
updates. The fixture recorded 257 probes including one explicit query,
and 37,956 us for the separate instance update. These single debug samples
are observations, not performance thresholds.
Tests exercised GC, reversal during all three steps, scene replacement,
EndPlay, pending-kill cleanup and startup with zero ordinary work.
RoadWeaver's admission qualification isolates its cell count limit by
temporarily disabling the independent work limit.

Stage 3 on bf8509429 passed build all on Win64-Debug-DurinEditor.
Affected analysis against 2446f8d26 selected 83 targets. Coverage focused
on streaming consumers. The Stage 2 WorldTests result applies unchanged.
LevelMutationTests (83), PhysicsSceneTests (88), EditorHostToolTests (81),
AssetCookTests (39), CookFunctionalTests (47), SandboxGameplayTests (15),
both road-scene integration targets and RoadGraphContractTests (14) passed.
RoadViewportQualificationTests compiled. GPU qualification, interactive
play and other platforms were not exercised.

[Level System](../../../Runtime/World/LevelSystem.md#incremental-streaming-work)
owns the budget and partial visibility rules. P5 can change cell selection
without changing the work cursor. The default 256 slots is a policy choice.
The debug samples do not establish a production time budget for P6.

## Goal

Follow local UE 5.8.2 Private/World.cpp AddToWorld and RemoveFromWorld,
IncrementalUpdateComponents, RouteActorInitialize and incremental unregister.
Use one shared work allowance per ordinary streaming update. Count actor
and component operations deterministically. Do not split user callbacks,
package duplication, persistent root setup or editor transactions. Keep the
cell admission limit independent of work already underway.

A bound level participates in World queries during registration. Render and
collision resources follow component registration. Gameplay begins after
registration, ticks require play admission. Remove membership before reverse
work. Only completed visibility changes emit shown or hidden. A reversal
finishes cleanup before restarting. Mandatory drains use the same operations.
Keep spatial ordering and package instancing outside this plan.

## Implementation Stages

### Stage 0: Measure single cell activation

- [x] Inspect UE and trace Game, PIE, startup, editor and teardown callers.
  Measure actor membership probes and the duplicate-only update independently
  of registration on one cell. Exit with passing baseline coverage.

### Stage 1: Bound membership validation

- [x] After Stage 0 replace hot linear checks with validated membership
  hints and component ownership checks. Preserve mutation safety, serialized
  order and editor replay. Compare probes on the same fixture and run World tests.

### Stage 2: Resume level activation and removal

- [x] After Stage 1 share budgeted registration, actor play and reverse
  operations across updates. Preserve authored order, startup readiness,
  editor and teardown drains, callbacks and rollback.
- [x] Verify bounded progress for one large cell, cancellation during each
  phase, partial visibility, re-entry, GC and required startup. Run World
  and editor lifecycle coverage before consumer validation.

### Stage 3: Validate consumers and document boundaries

- [x] After Stage 2 follow [build](../../../Agents/BuildAndRun.md) and
  [test](../../../Agents/Testing.md) guidance. Build all for shared Actor, Level
  and World layouts. Check World, editor, physics, Cook, Sandbox and RoadWeaver.
- [x] Document partial membership, budget semantics, measurements and
  exclusions. Validate documentation and hand off spatial policy to P5.

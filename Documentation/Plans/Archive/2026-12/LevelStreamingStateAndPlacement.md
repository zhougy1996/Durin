# Level Streaming State and Placement Plan

Summary: Give each streaming entry one request and transition path and protect authored placement identity, source and transforms.

Last reviewed: 2026-12-16

Status: Archived
Completed: 2026-12-16

## Current Status

Stage 3 completed. P3 is ready for planning.
This is P2 of [Level System UE Alignment](../../../Roadmaps/Archive/2026-12/LevelSystemUEAlignment.md).

Stage 0 on 6797cb4d8 plus baseline coverage passed WorldTests on
Win64-Debug-DurinEditor. Canceling East while West loads the same map emits
no East completion. Visibility survives withdrawal. Loaded, shown, hidden
and unloaded callbacks observe committed states. Cook writes deterministic
cell IDs, the editor mounts source Worlds and RoadWeaver reads cell paths.
Sandbox has no direct placement fields to migrate.

Stage 1 on 8b4425bcf plus state migration passed five WorldTests
(FWorldStreamingTests and FLevelAssetTests) and 38 FLevelMapLifecycleTests
on Win64-Debug-DurinEditor. One retained instance World supplies the loaded
level. Editor and runtime use the same publication and withdrawal operations.

Stage 2 on def0e27e2 plus placement changes passed five WorldTests and 39
FLevelMapLifecycleTests on Win64-Debug-DurinEditor. Coverage includes duplicate
IDs, map round trips, canceled shared requests followed by a different source,
failure recovery, live transform undo and redo, and undo after mounting a
replacement. Generated cells retain the source used for their deterministic ID.
All direct placement writers migrated except the cook's ID initialization.

Stage 3 on db0a734b1 passed build all on Win64-Debug-DurinEditor.
The affected selection against 6797cb4d8 spanned 86 targets. Validation
covered the streaming consumers rather than the entire Engine dependency
set. Both @world targets, EditorHostToolTests (80), AssetCookTests (39),
CookFunctionalTests (47), SandboxGameplayTests (15), both @road-scene
integration targets and RoadGraphContractTests (14) passed.
RoadViewportQualificationTests compiled. GPU qualification and other
platforms were not run. No GPU behavior changed.

Durin retains one duplicated World for each runtime placement and derives
its Level from that owner. Editor mounts share the authored source. Source
replacement requires release first, avoiding a pending old Level alongside
a new request. P3 can use effective demand while defining a separate startup
requirement for publication. Ordinary visibility remains asynchronous.

## Goal

Follow UE 5.8.2 Private/LevelStreaming.cpp DetermineTargetState,
UpdateStreamingState, RequestLevel, SetLoadedLevel and SetWorldAsset.
DWorld schedules work, owns scene membership and orders editor mounts.
DLevelStreaming owns the request, instance, state, error and events. Reuse
ELevelPlacementTarget for effective demand. Load withdrawal dominates visibility
without erasing independent visibility intent. Keep hidden preloading and
one asynchronous step per update. Only the current handle can publish.

Keep serialized field names, generated cell identity, local transforms,
authored iteration and the single-source editor rule. Reject source changes
while loading or resident. A valid different source clears a failed state.
Transform edits update mounted editor content and replay through history.
Do not add nested streaming, startup barriers, incremental mounting or spatial
scheduling in this plan.

## Implementation Stages

### Stage 0: Characterize streaming boundaries

- [x] Inventory Engine, Sandbox and RoadWeaver placement readers and writers.
  Trace Game, PIE, partition cells and editor source mounting against UE.
- [x] Verify withdrawal while loading, visibility intent, retry and event order
  alongside existing shared-source and teardown tests. Exit with a passing baseline.

### Stage 1: Move streaming transitions to the entry

- [x] After Stage 0 move request, polling, instancing, state changes, failure
  recovery and release from World to LevelStreaming. Derive the loaded level
  from the retained World. Preserve P0 rollback and notification order.
- [x] Use one effective target for dispatch, registration admission and cell
  budget. Exit when World and editor tests pass without a second state machine.

### Stage 2: Enforce placement mutation contracts

- [x] After Stage 1 encapsulate reflected fields, migrate all callers and
  retain deterministic generated IDs. Validate source paths, replacement,
  failed retry, transforms, editor replay and save/reload.
- [x] Test stale completions and reversal across phases, duplicate placement
  rejection and live editor transforms. Exit with passing focused tests and
  no external direct placement writes.

### Stage 3: Validate consumers and publish contracts

- [x] After Stage 2 follow the [build](../../../Agents/BuildAndRun.md) and
  [test](../../../Agents/Testing.md) workflows. Validate affected World, editor,
  Cook, Sandbox and RoadWeaver consumers. Build all for the reflected layout
  change and shared World API. Record platform and optional coverage limits.
- [x] Update [Level System](../../../Runtime/World/LevelSystem.md), roadmap and
  final evidence. Exit with validated documentation and P3 handoff.

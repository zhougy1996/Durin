# World Partition Demand and Scheduling Plan

Summary: Query source demand through the existing XY grid and schedule pending cells independently of authored level order.

Last reviewed: 2026-12-16

Status: Archived
Completed: 2026-12-16

## Current Status

Stage 3 completed. Required roadmap work is complete.
This is P5 of [Level System UE Alignment](../../../Roadmaps/Archive/2026-12/LevelSystemUEAlignment.md).

Stage 0 on 2aa5c87e6 plus the baseline probe passed 263 WorldTests
on Win64-Debug-DurinEditor. At a one-start limit the authored first
cell 40 units away beat the cell one unit away. Movement across a wide
cell retained visibility. Removing activation left preload residency.
The old loop copied every placement and advanced even unloaded idle cells.

Stage 1 on 3b5c783e1 plus the runtime index passed 263 WorldTests.
A scan oracle compared 68 cells over 41 moving source pairs and two
extreme input sets. The test covered seams, multiple sources, a wide group,
changed grid settings, a very large radius and invalid sources. The index
uses runtime placement indices shared by PIE and Cook. The stage retained
authored admission order to isolate query correctness.

Stage 2 on d11613c16 plus scheduling passed 263 WorldTests. Near won
both load completion for in-memory sources and admission despite competing
preload. Equal distances retained placement order. Zero starts, repeated
updates, partial reversal, cleanup and a direct placement appended after
indexing passed. In the 68-cell sparse case the point source tested two
bounds and advanced two cells. Stable hidden demand advanced zero cells.
Withdrawal advanced two and the following empty update tested and advanced
zero. These counters measure policy work, excluding debug overlays, level
membership insertion, package duplication and other host work.

Stage 3 on c1d18c0e8 passed the Win64-Debug-DurinEditor all build.
The affected query from 2aa5c87e6 returned 82 targets. Validation focused
on level and partition consumers, reusing the unchanged 263 WorldTests.
LevelMutationTests (83), EditorHostToolTests (81), AssetCookTests (39),
CookFunctionalTests (47), SandboxGameplayTests (15), both road-scene
integration targets, RoadGraphContractTests (14) and GameExportContractTests
(31) passed. This does not qualify other platforms, GPU behavior or
production frame times. The roadmap records the P6 and P7 deferrals.

## Goal

Follow local UE 5.8.2 Runtime/Engine/Private/WorldPartition.
WorldPartitionRuntimeSpatialHash.cpp:1870 queries by source.
WorldPartitionStreamingPolicy.cpp:424 and 703 collect targets and withdraw
old cells. WorldPartitionSubsystem.cpp:1328-1336 sorts pending work by
importance. Keep Durin's single XY grid, disk against content bounds,
Loaded and Activated targets, P4 work allowance and tick admission limit.
Reuse the existing level state machine. Keep placement iteration stable.
Exclude hierarchical grids, new asset formats, async policy workers and P6.

## Implementation Stages

### Stage 0: Characterize source demand and admission

- [x] Trace PIE, Cook, controller and provider paths. Exercise movement,
  overlapping sources, withdrawal and authored-order admission with real
  streaming entries. Establish a passing baseline before changing policy.

### Stage 1: Index content bounds and collect demand

- [x] After Stage 0 move source evaluation to World Partition. Index full
  content bounds including cross-grid groups. Compare exact targets against
  brute force for boundaries, invalid inputs, oversized ranges and movement.
  Remove the per-cell source scan API and preserve non-spatial placements.

### Stage 2: Schedule pending cells by relevance

- [x] After Stage 1 prioritize nearby demand with stable ties. Retire withdrawn
  work and continue incremental transitions. Skip unrelated idle entries.
  Verify sparse probe counts, load and visibility ordering, budget behavior,
  append and cleanup. Keep authored level membership order.

### Stage 3: Validate consumers and publish contracts

- [x] After Stage 2 follow [build](../../../Agents/BuildAndRun.md) and
  [test](../../../Agents/Testing.md) guidance. Build all for public header changes.
  Verify World, editor, Cook, Sandbox and RoadWeaver. Document scheduling,
  limits and evidence. Reassess conditional roadmap items.

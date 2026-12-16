# Level System UE Alignment Roadmap

Summary: Align World ownership, level activation, map startup and streaming with UE while removing duplicate lifecycle paths.

Last reviewed: 2026-12-16

Status: Archived
Completed: 2026-12-16

## Current Status

P0 passed in [Level Lifecycle and Ownership](../../../Plans/Archive/2026-12/LevelLifecycleAndOwnership.md).
[P1](../../../Plans/Archive/2026-12/PersistentLevelWorldActivation.md) completed with four independently
reproduced baseline failures recorded in its validation evidence.
[P2](../../../Plans/Archive/2026-12/LevelStreamingStateAndPlacement.md) completed with one streaming
state machine and checked placement edits.
[P3](../../../Plans/Archive/2026-12/WorldPublicationAndStartupLevels.md) completed with publication
before gameplay and explicit startup readiness in Game and PIE.
[P4](../../../Plans/Archive/2026-12/IncrementalLevelActivation.md) completed with shared incremental
work and checked actor membership.
[P3.1](../../../Plans/Archive/2026-12/OrdinaryMapTravel.md) completed with teardown before map
loading and selection before World initialization.
[P5](../../../Plans/Archive/2026-12/WorldPartitionDemandAndScheduling.md) completed with indexed
demand, distance-based scheduling and stable level iteration. All required
milestones passed. P6 and P7 were evaluated and deferred.

## Outcome

A map has one persistent level. A World controls scene membership through
one activation and removal path. A streaming entry owns its instance and
state transitions. Partition policy selects demand. Gameplay can rely on a
published World and a defined set of startup levels.

The baseline is UE 5.8.2 CL 56702186 under `Engine/Source/Runtime/Engine`.
Use `Private/World.cpp` (AddToWorld, RemoveFromWorld, GetCurrentLevel),
`Private/Level.cpp` (RouteActorInitialize, RouteActorEndPlayForRemoveFromWorld),
`Private/LevelStreaming.cpp` (DetermineTargetState, RequestLevel, SetLoadedLevel),
`Private/UnrealEngine.cpp` (LoadMap) and
`Private/WorldPartition/WorldPartitionStreamingPolicy.cpp` as behavioral references.
Check the relevant World type and transition before adopting a UE invariant.
For example, UE binds an initially loaded level to its World and can clear
that binding on game-world removal. Hidden state alone cannot establish membership.

## Contract changes

| Existing obligation | Selected direction | Owner |
|---|---|---|
| Removing membership clears every departing gameplay owner | Preserve live relationships within a hidden instance. Cut edges across the departing boundary. | P0 |
| World-wide destruction name with root-only behavior | Remove the World wrapper. Select a Level explicitly. | P0 |
| Separate root and streaming registration and cleanup loops | Share lifecycle operations. Keep resource ownership and gameplay recovery outside them. | P0 |
| Independently replaceable RootLevel, destruction flag and deferred replacement queue | Use PersistentLevel and explicit World activation. Replace actual map travel through the World context. | P1 |
| Writable placement identity and source during an outstanding request | Stabilize identity and mediate source changes. Derive one target from independent load and visibility intent. | P2 |
| Candidate BeginPlay before publication and implicit first-tick startup | Publish before initialization. Only preflight can preserve the old Game session. Declare required startup levels explicitly. | P3, P3.1 |
| Whole-level activation and per-component linear membership checks | Use resumable work and cheap membership validation. | P4 |
| Authored order determines both iteration and streaming urgency | Keep deterministic iteration independent of spatial priority. | P5 |

Retain source asset isolation, local placement transforms, PIE recovery,
editor source editing and per-instance residency. Keep the existing serialized
map shape unless a child plan supplies migration and round-trip coverage.
Do not import networking, replication or UE editor infrastructure solely for parity.

## Milestones

- [x] P0: **Level Lifecycle and Ownership**. No prerequisite. Exit when root,
  editor placement and runtime streaming use the same membership operations,
  owner lifetime and notification order pass regression tests, and failed
  activation leaves no partial registrations.
- [x] P1: **Persistent Level and World Activation**. Requires P0. Retire
  `RootLevel`, `SetRootLevel`, `bDestroyPreviousOwnedLevel` and the
  `RequestLevelTransition` queue after migrating consumers. The initial search
  found queue callers in tests only. Recheck all projects. Transfer mutation,
  GC and shutdown coverage to real lifecycle boundaries. Exit when preview,
  empty editor, PIE restore, travel, Sandbox and RoadWeaver fixtures work
  without substituting a foreign root or retaining a compatibility queue.
- [x] P2: **Level Streaming State and Placement**. Requires P1. Move request,
  failure, retry and target transitions to DLevelStreaming. Keep DWorld as
  scheduler. Reject source changes while resident or loading, reset failures
  on valid replacement and validate editor replay. Exit when target reversal,
  duplicate placements, stale completions, transform edits and save/reload
  pass with one state machine.
- [x] P3: **World Publication and Startup Levels**. Requires P1 and P2.
  Prepare and validate the candidate, including explicitly required levels,
  before retiring the old World. Publish the new context before BeginPlay.
  Keep ordinary Visible placements asynchronous. Exit when cancellation leaves
  the old World playable before commit, callbacks observe the correct context,
  required-load failure prevents commit and postcommit startup failure closes
  the failed session with a diagnostic. Cover standalone and PIE.
- [x] P4: **Incremental Level Activation**. Requires P2 and P3. Budget component
  registration, actor initialization and reverse work across ticks. Define
  query, render, collision and tick visibility for partially mounted levels.
  Exit when a large single cell spans ticks under a fixed work limit,
  cancellation at every phase unwinds cleanly and startup can drain required
  work. Record membership probe counts and isolate duplication time.
- [x] P3.1: **Ordinary Map Travel**. Requires P3 and P4. Supersede P3's
  reversible candidate preparation for Game. Retire the old session before
  loading, publish before initialization and close failed travel without
  rolling back gameplay. Preserve PIE restoration and required startup.
- [x] P5: **World Partition Demand and Scheduling**. Requires P4 and P3.1. Move spatial
  decisions out of DWorld, query candidates in the existing grid and prioritize
  pending work by source relevance with stable ties. Exit when results match
  a full-scan oracle for movement, overlapping sources and withdrawal, nearby
  cells win under load and unrelated idle cells avoid per-frame advancement.
- [x] P6 (conditional): **Map Package Instancing**. Deferred after P4.
  P4 measured a Debug fixture. No recorded project budget establishes a
  duplication or source retention overrun. Keep isolated copies. Reopen
  with representative measurements against an agreed budget and require
  object remapping, isolation, GC, PIE and cooked parity.
- [x] P7 (conditional): **Nested Level Instances**. Deferred after P5.
  No current project requires nested placement. Keep direct placements to
  avoid introducing ancestry, cycle checks and composed instance identity
  without an authoring use case. Reopen with a concrete workflow and verify
  transform composition, editor persistence and cooked lifetime.

## Completion

Each child owns its implementation evidence and updates the
[Level System](../../../Runtime/World/LevelSystem.md) and affected domain contracts
when behavior ships. Follow the [build](../../../Agents/BuildAndRun.md) and
[test](../../../Agents/Testing.md) workflows. Close after P0 through P5 pass and
both conditional plans have a recorded disposition. Data Layers, HLOD and
additional spatial indexes need separate product requirements.

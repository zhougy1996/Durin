# Persistent Level and World Activation Plan

Summary: Use a single World-owned persistent level and retire arbitrary root replacement and queued level swaps.

Last reviewed: 2026-12-16

Status: Archived
Completed: 2026-12-16

## Current Status

Stage 3 completed. P2 is ready for planning. Four baseline failures remain outside P1.
This is P1 of [Level System UE Alignment](../../../Roadmaps/Archive/2026-12/LevelSystemUEAlignment.md).

Stage 0 on 91cd1daab with the new GC suspension test passed WorldTests
on Win64-Debug-DurinEditor. Queue requests occur only in six World test
sources. EditorEngine, PreviewScene and MapChangeHandler attach levels.
Tests include standalone package levels, transient levels, duplicated play
levels and World assets. Migrate these by ownership rather than by name.

Stage 1 on e1af81b88 plus queue removal passed 259 WorldTests on
Win64-Debug-DurinEditor. No queue references remain in C++ sources.
Callbacks now exercise real stop requests, shutdown, rejection of synchronous
detach and GC retention through active World ownership.

Stage 2 on 7b639f684 with migration changes passed @world and all 79
EditorHostToolTests on Win64-Debug-DurinEditor. Activation creates a missing
persistent level for transient hosts. Persistent identity survives suspension,
retry and GC. The editor and retired PIE Worlds retain their own levels.
World duplication requires a valid destination Outer. Tests now use the
transient package and verify the copied persistent level. Workspace C++ search
found no old root accessors, destruction flags or level replacement requests.

Stage 3 on `a598a1224`, Windows MSVC x64, Win64-Debug-DurinEditor.
The all build passed. Affected selection from `91cd1daab` passed 80 of 85
targets including WorldTests, LevelMutationTests, EditorHostToolTests,
SandboxGameplayTests and both RoadWeaver integration targets. ContentBrowserDataTests
failed its empty-folder assertion in the batch and passed all 81 on rerun.
ViewportTests passed all 172 cases outside FSceneViewportResourceTests.

The other four targets reproduced the same failures with modified sources
temporarily returned to `91cd1daab` under the same preset. ViewportTests hit
the active pipeline assertion, StaticMeshTests required a submission context,
TextureCookIntegrationTests stopped the scheduler with an RHI thread, and
SkyBoxVulkanIntegrationTests failed the initial lighting and scene lease
checks. These remain unresolved. They also prevent claiming full coverage
of the aborted binaries. The comparison left the new unused test header in
place. Restored sources matched `a598a1224`, the all build passed again and
the five comparison binaries were rebuilt. Logs are under Build/.agent-state/logs
(batch 20261216-003933-703582-27332-ctest.log, baseline 004919 through 005044).

AssetPackageReloadVulkanTests, DirectionalShadowBaselineVulkanTests,
SplineQualificationTests and RoadViewportQualificationTests compiled without
opt-in execution. Metal sky lighting and cooked water demo tests were excluded
by this configuration. The ownership and activation gates passed. P2 can now
use persistent membership for streaming admission.

## Goal

Follow UE 5.8.2 World.cpp InitializeNewWorld and InitWorld for structural
ownership and scene activation. Keep unloaded assets inert and support an
empty editor host. InitializePersistentLevel creates a stable owned object.
ActivatePersistentLevel attaches only that object. DeactivatePersistentLevel
withdraws its scene membership without destroying authored data. Both commands
require a stopped idle host and reject reentry. Subsystems survive suspension.
GetCurrentLevel resolves the editing target or the active persistent level.
Use active membership for gameplay admission and the persistent pointer for
map identity. Preserve P0 registration rollback and hidden placement semantics.

Map replacement uses the existing map change and editor World paths. Remove
the deferred swap queue without a compatibility adapter. Keep EndPlay intent,
shutdown priority and operation guards. Preserve the LevelTransition reason
for actual map travel. Map publication timing belongs to P3.

## Implementation Stages

### Stage 0: Establish ownership and activation baselines

- [x] Inventory consumers across Engine, Sandbox and RoadWeaver. Distinguish
  empty hosts, detached assets, borrowed test levels and real World changes.
- [x] Exercise stopped suspension, registration, identity, GC and reactivation
  in WorldTests. Exit with a passing baseline and a migration inventory.

### Stage 1: Retire deferred level replacement

- [x] After Stage 0 remove the queue, collector references, Tick processing
  and admission branches from World.h, World.cpp and WorldCore.cpp.
- [x] Migrate callback tests to real stop, shutdown, reentry and GC boundaries.
  Exit when no queue callers remain and WorldTests passes.

### Stage 2: Make persistent ownership exclusive

- [x] After Stage 1 remove the root field, getter, arbitrary setter and
  destruction flag. Use P0 membership and teardown for explicit activation.
- [x] Migrate runtime, preview, editor, PIE and all workspace test consumers.
  Prefer World duplication for play and owned maps for package fixtures.
- [x] Exercise empty, inactive, active, interrupted and retired states. Exit
  when the removed symbols are absent and World and editor lifecycle tests pass.

### Stage 3: Validate consumers and publish the contract

- [x] After Stage 2 validate all three projects. The reflected World layout
  and widespread fixture changes require an all build to catch missed modules.
  Exercise changed consumer tests following [build](../../../Agents/BuildAndRun.md)
  and [testing](../../../Agents/Testing.md) guidance. Record GPU exclusions separately.
- [x] Update [Level System](../../../Runtime/World/LevelSystem.md), related contracts
  and roadmap. Exit with final evidence, document validation and P2 handoff.

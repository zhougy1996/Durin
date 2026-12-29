# UE 5.8 Level Scene Integration Plan

Summary: Move World Partition cell primitive visibility into Renderer scene updates, then align streaming transitions with UE 5.8 independently.

Last reviewed: 2026-12-29

Status: Active
Completed:

## Current Status

Ready for Stage 0. Revision `102a789ee` introduced independent level hiding
and a game-thread scan that sends primitive IDs. Revision `5ebc3074c` moved
scene info creation to the game thread and unified primitive additions,
deletions and transforms in `FScenePrimitiveUpdates`. The latter passed the
Win64 Debug editor build and nine native targets. These are baseline results.
Level commands, renderer membership and streaming changes remain open.

## Goal

Let World publish level transitions and Renderer find affected primitives.
Remove the whole-level component scan from activation and withdrawal. Keep
the rendering policy limited to World Partition cell primitives. Direct
placements, persistent levels, lights, collision and PSO preparation retain
their existing behavior.

Use the [primitive scene update](../Runtime/Rendering/Scene/SceneRepresentation.md#primitive-scene-updates)
and [incremental streaming](../Runtime/World/LevelSystem.md#incremental-streaming-work)
boundaries. Stages 1–3 leave gameplay and streaming progression alone. Stage 4
can ship separately. Batch component registration, lighting scenarios and new
shadow caches are outside this plan.

## Implementation Stages

### Stage 0: Resolve level command ordering

Start from the baseline above. Record the chosen ordering and any departure
from UE here before implementing the renderer changes.

- [ ] Trace local UE 5.8 under `Engine/Source/Runtime`. Follow
  `Engine/Private/LevelStreaming.cpp` and `World.cpp` into
  `Renderer/Private/RendererScene.cpp` (`FScene::Update` and
  `ProcessLevelCommands`). Check `PrimitiveSceneInfo.cpp` membership changes
  and `Engine/Private/PrimitiveSceneProxy.cpp` initial hiding.
- [ ] Compare the interval between consecutive scene updates in Durin,
  including sky capture, picking and multiple views. Trace show → hide with
  partial unregistration, hide → show with a replacement proxy, and an
  intervening scene update. Distinguish the level becoming invisible from
  completion of gameplay removal.
- [ ] Establish whether opposite commands for one live level can reach a
  single update with surviving members. Prefer UE's early Remove and late
  Add phases. If a stale Add can reveal survivors, resolve the final intent
  per level within that update while preserving required removal work.
  Include newly attached proxies that missed the early Remove. Do not delay
  streaming or require a rendered frame to separate transitions.

Exit when each sequence has a defined observable result for retained, new
and deleted proxies without a second persistent visibility authority.

### Stage 1: Index level membership in Renderer

After Stage 0, build membership alongside the existing visibility path.

- [ ] Capture a process-local `FObjectKey` for the runtime level instance
  when its primitives require complete visibility. Capture identity even
  when the level is already visible. Keep initial `bForceHidden` derived from
  the current level state. Compare keys on the render thread without
  resolving game objects.
- [ ] Maintain scene-local arrays of non-owning `FPrimitiveSceneInfo*` by
  level key. Use a reverse index and swap removal as in UE. Keep this index
  independent of packed slots, GPUScene handles and component IDs.
- [ ] Join and leave through `AddPrimitiveToScene` and
  `RemovePrimitiveFromScene`. Drop empty entries and skip pending deletions
  before accessing released resources. Use the existing shutdown path.

Exit when unpublished additions can disappear, an old and a replacement
proxy can share a component ID, and scene release can drain outstanding
changes without retaining stale members. Avoid a separate level registration
protocol or test-only membership queries.

### Stage 2: Publish level transitions through scene updates

After Stage 1, switch producers and consumers together.

- [ ] Introduce `OnLevelAddedToWorld` and `OnLevelRemovedFromWorld` at
  `FSceneInterface`. Publish the instance key on completed association and
  at the beginning of withdrawal. Cover forced cleanup and preserve editor
  hit-proxy invalidation. Do not use the later Hidden callback as the trigger.
- [ ] Collect `LevelCommands` on the render thread and consume them in the
  shared scene update according to Stage 0. Keep the queue scoped to the
  scene and drain it during shutdown, including updates with no primitive
  additions or deletions.
- [ ] Update `bForceHidden` independently of actor and component intent.
  Reuse compact visibility and occlusion invalidation. Check whether any
  other current consumer stores visibility before adding invalidations.
- [ ] Remove the `DLevel::SetVisible` component scan and the ID batch API.
  Migrate Engine, Sandbox and test callers. Replace the Vulkan test's
  synthetic ID batch with behavior exercised through actual level ownership.

Exit when a cell transition needs only the level identity and operation,
and late or recreated proxies use current visibility without replaying old
commands. No game-thread component walk or per-view cell lookup remains.

### Stage 3: Verify renderer integration

After Stage 2, qualify the renderer independently of any streaming rewrite.

- [ ] Reuse existing world and rendering fixtures. Observe partial activation,
  withdrawal with survivors, rapid reversal, proxy recreation and actor
  visibility changes while hidden. Check an unaffected level or second
  instance for isolation. Avoid assertions on frame counts, array layout,
  command counts and intermediate images that no view requested.
- [ ] Cover the main view, directional shadows, picking and environment
  capture through their existing scene publication paths. Exercise release
  before the next view. Record which cases were verified by execution and
  which by inspection.
- [ ] Select relevant targets from `WorldTests`,
  `WorldPartitionLifecycleQualificationTests`, `RendererSceneTests`,
  `StaticMeshRenderPreparationVulkanTests` and `ViewportTests`. Include
  affected consumers discovered during migration. Build `all` for the shared
  scene interface ABI change across editor, runtime and Sandbox.
- [ ] Update [scene representation](../Runtime/Rendering/Scene/SceneRepresentation.md),
  [static mesh publication](../Runtime/Rendering/Scene/StaticMeshBatchPublication.md)
  and [level behavior](../Runtime/World/LevelSystem.md). Record the tested
  revision, results and remaining gaps here.

Exit when the renderer works with existing streaming progression and the
old ID batch path has no remaining consumers.

### Stage 4: Align streaming state progression independently

Use Stage 3 as the rendering baseline. Keep changes in a separate commit.

- [ ] Compare UE's target recomputation and update-again loop with
  `DLevelStreaming::DetermineTargetState`, `UpdateStreamingState` and the
  partition scheduler. Identify the actual start of World association
  before introducing any cancellation branch.
- [ ] Replace the special Show → Hide continuation with common target
  reevaluation after progress. Stop when blocked, out of budget or unable
  to advance. Preserve activation accounting and handle callback changes
  without spinning or repeatedly admitting a cell.
- [ ] Allow withdrawal before association starts where that interval exists.
  Finish work already underway before reversing normal demand. Keep fault
  and shutdown cleanup distinct. Preserve events for completed boundaries
  without promising a same-frame transition or minimum visible duration.
- [ ] Revisit fixed event sequences in `WorldLifetimeTests`. Verify
  cancellation, reactivation, direct placements, partial teardown and
  gameplay cleanup through observable outcomes. Reuse Stage 3 coverage
  where applicable and rerun affected integration paths.

Exit when progression is independent of render cadence, completed lifecycle
events remain coherent, and the level documentation reflects the resulting
behavior. Record final validation and close the plan.

## Validation

Follow the [build](../Agents/BuildAndRun.md), [test](../Agents/Testing.md)
and [documentation](../Agents/Documentation.md) workflows. Reuse evidence
for unchanged inputs. Record any revised decision before proceeding and
keep implementation details in the owning runtime documents.

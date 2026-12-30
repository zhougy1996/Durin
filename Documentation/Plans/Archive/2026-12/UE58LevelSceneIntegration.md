# UE 5.8 Level Scene Integration Plan

Summary: Move World Partition cell primitive visibility into Renderer scene updates, then align streaming transitions with UE 5.8 independently.

Last reviewed: 2026-12-29

Status: Archived
Completed: 2026-12-29

## Current Status

The [World Partition object model plan](../../UE58WorldPartitionObjectModel.md)
continues the streaming work after Stage 4. It changes ownership of generated
cells while preserving the renderer publication boundary verified here.

All stages are complete. World sends runtime level keys and
Renderer applies the final transition to attached members at publication.
The ID batch and component scan have been removed. Streaming entries
reevaluate demand independently of rendering. The partition policy admits
new loads and activations while World owns incremental work.

Final validation used `46e4772d2` plus the Stage 4 changes on
Win64-Debug-DurinEditor. `build all`, `WorldTests`, `EditorHostToolTests`,
`WorldPartitionLifecycleQualificationTests`, `ViewportTests`,
`StaticMeshRenderPreparationVulkanTests` and
`DirectionalShadowBaselineVulkanTests` passed. Stage 4 changed no renderer
interfaces or consumers. Earlier interface migration and renderer checks
remain applicable. The capture coverage limit is recorded in Stage 3.

Revision `102a789ee` introduced independent level hiding
and a game-thread scan that sends primitive IDs. Revision `5ebc3074c` moved
scene info creation to the game thread and unified primitive additions,
deletions and transforms in `FScenePrimitiveUpdates`. The latter passed the
Win64 Debug editor build and nine native targets. These are baseline results.
Stage 0 used source inspection at `6290245a9` against UE 5.8.2 (CL 56702186).

## Goal

Let World publish level transitions and Renderer find affected primitives.
Remove the whole-level component scan from activation and withdrawal. Keep
the rendering policy limited to World Partition cell primitives. Direct
placements, persistent levels, lights, collision and PSO preparation retain
their existing behavior.

Use the [primitive scene update](../../../Runtime/Rendering/Scene/SceneRepresentation.md#primitive-scene-updates)
and [incremental streaming](../../../Runtime/World/LevelSystem.md#incremental-streaming-work)
boundaries. Stages 1–3 leave gameplay and streaming progression alone. Stage 4
can ship separately. Batch component registration, lighting scenarios and new
shadow caches are outside this plan.

## Implementation Stages

### Stage 0: Resolve level command ordering

- [x] Trace UE under `Engine/Source/Runtime`. In `Engine/Private`,
  `LevelStreaming.cpp` notifies the scene after association and when
  `World.cpp` clears visibility for levels requiring full visibility.
  `PrimitiveSceneProxy.cpp` initializes hiding and notification eligibility.
  In `Renderer/Private`, `PrimitiveSceneInfo.cpp` indexes subscribers by
  package name and `RendererScene.cpp` processes Remove before primitive
  changes and Add afterwards.
- [x] Identify the ordering hazard. Durin's `DLevelStreaming::UpdateStreamingState`
  can call `Hide` immediately after a shown callback changes demand.
  `DWorld::RemoveFromWorld` clears visibility before incremental unregistration
  finishes. Processing every Add last could reveal surviving primitives.
- [x] Define the publication boundary. Main views in a family share one
  update in `BeginInitViews`. Hit proxy rendering and environment capture
  can each publish independently. Both overloads of
  `UpdateAllPrimitiveSceneInfos` share the same update body, including the
  path used by `Clear_RenderThread`.

Within each scene update, keep only the latest visibility operation received
on the render thread per runtime level instance. Apply it to final membership.
Only rendering visibility coalesces. Preserve primitive teardown, World
events and editor invalidations independently. Never wait for a rendered frame.

| Operation sequence | Result for retained and newly attached members |
|---|---|
| None | Retained proxies keep their state. New proxies use their creation snapshot. |
| Last operation is Add (including Remove → Add) | Clear level hiding, including on a replacement proxy. |
| Last operation is Remove (including Add → Remove) | Force hidden, including additions queued before withdrawal. |
| Add → publication → Remove | Clear level hiding at the first publication and restore it at the next. |

Deleted proxies never participate. Actor and component intent still applies
when level hiding clears. Discard pending operations after publication even
if a level has no members. World remains the sole authority for later proxies.

### Stage 1: Index level membership in Renderer

After Stage 0, build the index without adding a second visibility writer.

- [x] Have Engine derive an optional runtime level `FObjectKey` and initial
  `bForceHidden` together from the level's full-visibility policy and current
  state at proxy creation. Include the key even when visible. Runtime
  duplicates of one source map need distinct identities. Renderer consumes
  the snapshot without classifying placements or resolving objects on the
  render thread.
- [x] Maintain scene-local arrays of non-owning `FPrimitiveSceneInfo*` by
  level key. Use a reverse index and swap removal as in UE. Keep this index
  independent of packed slots, GPUScene handles and component IDs.
- [x] Join and leave through `AddPrimitiveToScene` and
  `RemovePrimitiveFromScene`. Drop empty entries and skip pending deletions
  before accessing released resources. Use the existing shutdown path.

Exit when unpublished additions can disappear, an old and a replacement
proxy can share a component ID, and scene release can drain outstanding
changes without retaining stale members. Avoid a separate level registration
protocol or test-only membership queries.

Stage 1 validation on 2026-12-29 used `f82deec51` plus the Stage 1 changes
on Win64-Debug-DurinEditor. `WorldTests`, `RendererSceneTests`,
`RendererSceneContractTests` and `StaticMeshRenderPreparationVulkanTests`
passed. World coverage checks partial activation, visible snapshots, instance
replacement and direct placements. The Vulkan case publishes two cell
members, replaces one twice between updates and releases the scene with
another replacement pending. Removal uses only scene info identity and
indices after resource release.

### Stage 2: Publish level transitions through scene updates

After Stage 1, switch producers and consumers together.

- [x] Introduce `OnLevelAddedToWorld` and `OnLevelRemovedFromWorld` at
  `FSceneInterface`. Publish the instance key on completed association and
  at the beginning of withdrawal. Cover forced cleanup and preserve editor
  hit-proxy invalidation. Do not use the later Hidden callback as the trigger.
- [x] Let `FScene` own pending `LevelCommands` alongside
  `FScenePrimitiveUpdates`. Keep the latter dedicated to primitive lifetime
  and transforms. Rename the shared private `ApplyPrimitiveUpdates` body to
  `ApplySceneUpdates`. Preserve the wait for outstanding mesh command work.
- [x] Remove old members, apply transforms, attach surviving additions,
  apply Stage 0 visibility to final members, update GPUScene CPU data and
  clear both queues. Use this path for level-only updates and shutdown.
  No separate level flush or persistent visibility map is needed.
- [x] Update `bForceHidden` independently of actor and component intent.
  Reuse compact visibility and occlusion invalidation. Check whether any
  other current consumer stores visibility before adding invalidations.
- [x] Delete the `DLevel::SetVisible` component scan and
  `UpdatePrimitiveLevelVisibility` in the same change that migrates all
  Engine and Sandbox implementations, callers and test doubles. Keep no
  compatibility overload, adapter or fallback. Replace the Vulkan test's
  synthetic ID batch with behavior exercised through actual level ownership.

Exit when a cell transition needs only the level identity and operation,
and late or recreated proxies use current visibility without replaying old
commands. No game-thread component walk or per-view cell lookup remains.

Stage 2 validation on 2026-12-29 used `66fea0ae0` plus the Stage 2 changes
on Win64-Debug-DurinEditor. `build all` including Sandbox passed, as did
`WorldTests`, `RendererSceneTests`, `RendererSceneContractTests`,
`StaticMeshRenderPreparationVulkanTests`, `CookedMeshLoadingTests`,
`LevelMutationTests` and `EditorHostToolTests`. The Vulkan cases exercised
opposite transitions, partial withdrawal with a replacement and a retained
member, and rendered a real cell before and after association. World tests
covered forced cleanup.

### Stage 3: Verify renderer integration

After Stage 2, qualify the renderer independently of any streaming rewrite.

- [x] Reuse existing world and rendering fixtures. Observe partial activation,
  withdrawal with survivors, rapid reversal, proxy recreation and actor
  visibility changes while hidden. Check an unaffected level or second
  instance for isolation. Avoid assertions on frame counts, array layout,
  command counts and intermediate images that no view requested.
- [x] Exercise Add → Remove without publication between them. Keep an old
  member through partial unregistration and queue a new proxy while visible.
  Both must be hidden at publication. Cover Remove → Add with a replacement
  sharing the deleted proxy's component ID, a level-only update and an
  intervening publication that observes the first transition.
- [x] Cover the main view, directional shadows, picking and environment
  capture through their existing scene publication paths. Exercise release
  before the next view. Record which cases were verified by execution and
  which by inspection.
- [x] Select relevant targets from `WorldTests`,
  `WorldPartitionLifecycleQualificationTests`, `RendererSceneTests`,
  `StaticMeshRenderPreparationVulkanTests` and `ViewportTests`. Include
  affected consumers discovered during migration. Build `all` for the shared
  scene interface ABI change across editor, runtime and Sandbox.
- [x] Update [scene representation](../../../Runtime/Rendering/Scene/SceneRepresentation.md),
  [static mesh publication](../../../Runtime/Rendering/Scene/StaticMeshBatchPublication.md)
  and [level behavior](../../../Runtime/World/LevelSystem.md). Record the tested
  revision, results and remaining gaps here.

Exit when the renderer works with existing streaming progression and the
old ID batch path has no remaining consumers.

Stage 3 validation on 2026-12-29 used `431c85074` plus the Stage 3 tests
on Win64-Debug-DurinEditor (Vulkan, RTX 3090). The following passed.

- `StaticMeshRenderPreparationVulkanTests` checked main-view pixels, two
  instances of one source, both reversal orders, retained and replacement
  proxies, and release with pending changes. Hit-proxy readback missed the
  hidden cell and picked it after association before another main view.
  Environment updates alone completed a captured-sky request and published
  the reattached primitive as visible.
- `DirectionalShadowBaselineVulkanTests` compared receiver pixels with a
  shadow-only cell caster before, during and after association. Partial
  registration and removal matched the empty baseline. Only the visible
  cell darkened the receiver.
- `WorldPartitionLifecycleQualificationTests` and `ViewportTests` passed.
  Reuse Stage 2's `build all` and remaining test results. Only the two
  rerun Vulkan test sources and documentation changed. Runtime, other
  fixtures, toolchain and runtime settings are unchanged.

Inspection confirmed that sky capture classifies each face through shared
visibility before selecting sky materials. The capture test checks
publication and completion, without comparing irradiance pixels. Engine and
Sandbox source and test searches found no remaining ID batch consumers.

### Stage 4: Align streaming state progression independently

Use Stage 3 as the rendering baseline. Keep changes in a separate commit.

- [x] Give `DLevelStreaming` responsibility for transitions, target
  recomputation and lifecycle events. Replace the special Show → Hide
  continuation with reevaluation after progress, including callback changes.
  Stop on blocked work, exhausted budget, loss of host liveness or lack of
  progress. Defer cyclic callback requests instead of spinning.
- [x] Keep association, removal and shared elapsed-time budgets in `DWorld`.
  Keep priority, concurrent load slots and activation admission in
  `DWorldPartitionStreamingPolicy`. Yield to the scheduler whenever the next
  step needs fresh permission. Charge each admitted activation once and
  resume partial work without charging again.
- [x] Allow withdrawal before association starts where that interval exists.
  UE checks `IsLevelMakingVisible` in `DetermineTargetState`. Durin currently
  enters `MakingVisible` and immediately calls `AddToWorld`, which establishes
  membership on entry. Do not manufacture a waiting state for cancellation.
  Finish work already underway before reversing normal demand. Keep fault
  and shutdown cleanup distinct. Preserve events for completed boundaries
  without promising a same-frame transition or minimum visible duration.
- [x] Complete a load with the activation allowance exhausted. The cell must
  stay loaded and hidden until admitted, even if the target is already
  visible. Verify that callback-driven reactivation respects the same gate.
- [x] Revisit fixed event sequences in `WorldLifetimeTests`. Verify
  cancellation, reactivation, direct placements, partial teardown and
  gameplay cleanup through observable outcomes. Reuse Stage 3 coverage
  where applicable and rerun affected integration paths.

Exit when progression is independent of render cadence, completed lifecycle
events remain coherent, and the level documentation reflects the resulting
behavior. Record final validation and close the plan.

UE 5.8.2 recomputes targets in the World update-again loop. Durin keeps
that loop in the entry so direct placements, startup and partition work
share one progression rule. Tests exercised cancellation from the loaded
callback, renewed demand during removal, cyclic direct placement callbacks,
completed loads with activation paused, and continued registration after
new admissions were disabled. A separate priority check verified that
reactivation cannot inherit removal priority. The editor test observes
instance replacement without requiring an intermediate Loading frame.

## Validation

Follow the [build](../../../Agents/BuildAndRun.md), [test](../../../Agents/Testing.md)
and [documentation](../../../Agents/Documentation.md) workflows. Reuse evidence
for unchanged inputs. Record any revised decision before proceeding and
keep implementation details in the owning runtime documents.

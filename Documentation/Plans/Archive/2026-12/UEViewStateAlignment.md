# UE ViewState Alignment Plan

Summary: Unify per-view ownership in Renderer and replace per-draw ID lookup with lifetime-safe direct access to persistent view state.

Last reviewed: 2026-12-22

Status: Archived
Completed: 2026-12-22

## Current Status

Stage 0 completed against 4bdb97cff on Windows, Win64 Debug DurinEditor.
RendererSceneContractTests, RendererSceneVulkanTests, SkyBoxVulkanIntegrationTests,
VolumetricCloudVulkanTests and MaterialSceneVulkanTests passed (Build/vsbase.log
and Build/vsgpubase.log). UE 5.8 uses an interface borrow, pool cursor reset
and queued deletion. Durin follows that bounded borrow contract.

| Path | Owner and last access |
| --- | --- |
| Engine main, auxiliary, PIE, travel | Viewport reference. Clear the MID pool on world exit. Build settings on GT and seal proxies before enqueue. |
| Offscreen, thumbnail, preview, capture | Stateless unless explicitly allocated. A command may drop the last viewport on RT, so release on GT before the last handoff. |
| Family copy, extension, replay | Borrow only through submission. Never replay after owner retirement. Missing output and cancellation acquire no reservation. |
| Sky, grid, shadow, scene qualification, volume replay | Fixture owns the reference. Direct RT work borrows the interface until graph completion. Cloud-only unit fixtures use local history. |
| Invalidation, unload and restart | Renderer instance checks provenance. Detach outstanding GT owners before draining RT destruction. Detached references can outlive unload. Sandbox uses Engine paths. |

Revised lifetime decision per user direction. Match UE 5.8 raw borrows without a shared
control block. Keep the owner live through enqueue or synchronous RT use.
Never submit retained copies after retirement, even on address reuse. Remove
the stale sky replay and exercise explicit stateless fallback. Live foreign
states fall back to stateless. Detach outstanding owners by back-pointer.

GT allocate -> RT publication -> enqueue draw -> GT detach and clear MIDs
-> RT complete or abort prior draws -> queued deletion -> flush before unload.
Overlap preserves the first reservation. Reject duplicate family state.
ViewStateIdentityIsOpaqueUniqueAndMoveOwned and registry insertion/removal
check token mechanics. Preserve move release counts, ViewStateOwnerCanBeReleasedAfterRendererShutdown,
ViewStateTransactionsPreserveLastSuccessfulFittedMetadata, camera cuts on abort,
failed preparation, stateless sky draws and independent views. Add bounded-copy,
no-output, replacement and restart cases.

Stages 1 and 2 share the lifetime prerequisite. On 2a03943ca plus this
change, RendererSceneContractTests and MaterialSceneVulkanTests passed on
Win64 Debug editor Vulkan (Build/vsraw.log). The RT registry temporarily owns
the allocation during queued retirement. The GT owner is unique, moves repair
its back-pointer, and shutdown detaches before flushing. Engine releases the
last registration on GT. Three ordered replacement cycles and two shutdown
cycles passed.

Stages 3 and 4 migrated views and direct consumers together to keep the
single State field buildable. On 2baf21b40 plus this change, Win64 Debug
editor Vulkan passed RendererSceneContractTests, SkyBoxVulkanIntegrationTests,
VolumetricCloudSceneVulkanTests and MaterialRenderingVulkanTests (vs34b).
A CPU fixture initially tried to switch graphics pipelines without an RHI.
Moved that cancellation check to sky Vulkan and retained the queued CPU
borrow test. Unchanged MaterialSceneVulkanTests, RendererSceneVulkanTests,
EditorGridVulkanTests, DirectionalShadowBaselineVulkanTests and
VolumetricCloudVulkanTests passed in vs34. No performance conclusions.
Direct resolution checks renderer provenance without draw allocation or
lookup. Scoped cleanup covers graph abort.

Stages 4 and 5 passed on 5dfaed860 plus this change. Engine and Sandbox
source and test searches found no legacy ID, route, registry or second factory.
The one allocation path is AllocateViewState. Destroy detaches the reference,
clears the pool and queues deletion. No shared control block, per-draw lookup
or global lock remains. GT and RT sets cover shutdown and bulk invalidation
respectively. RenderCore lost both token files and gained no Engine dependency.

Win64 Debug DurinEditor on Windows, GTX 1060 6GB, Vulkan 1.4.312.
The final selection in Build/vsfinal.log passed 21 of 22 targets on first run.
MaterialRenderingVulkanTests exited with a segmentation fault after the second
device initialization. No stack or failing case was reported. Without input
changes the animation suite and InspectionGraphsReadOneDeferredViewIndependently
passed, followed by the full target (Build/vsfocused.log and Build/vsretry.log).
Cause unresolved. Treat timing samples as diagnostic only. The selection covered these targets.

- RendererSceneContractTests, RenderContractTests, EngineViewportHeaderTests,
  ViewportTests, EditorHostToolTests, WorldTests and SandboxGameplayTests.
- MaterialRuntimeTests, MaterialCookTests, MaterialRenderingVulkanTests,
  MaterialSceneVulkanTests, PostProcessVulkanTests and TextureCookIntegrationTests.
- RendererSceneVulkanTests, SkyBoxVulkanIntegrationTests, EditorGridVulkanTests,
  DirectionalShadowBaselineVulkanTests, VolumetricCloudVulkanTests,
  VolumetricCloudSceneVulkanTests, VolumetricCloudQualificationTests,
  StaticMeshRenderPreparationVulkanTests and AssetPackageReloadVulkanTests.

Three replacement cycles each retire two states and end with no owner.
Move replacement released each of two allocations once. Two restart cycles
each shut down with one intentionally outstanding owner and leave it null.
Shutdown requires zero RT states after queued removal. Three PIE worlds
released all three observed MIDs after GC and flush. Isolated invalidation,
bulk reset after retirement, foreign resources, device reset and camera cuts
passed. Cloud publish and abort, HZB motion and gaps, split views, resize
and volume pixel checks retain their behavioral expectations. No Metal
execution on this Windows host.

Stage 6 accepted the same final code and fixture inputs. The Win64 Debug
DurinEditor all build and Win64 Debug DurinGame MaterialCookGameDrawTests
passed (Build/vsall.log and Build/vsgame.log). MaterialCookTests and game
replay shared DURIN_MATERIAL_GAME_CORPUS_DIR set to the absolute path of
Build/VolumeReplay. A second full MaterialRenderingVulkanTests rerun also
passed (Build/vsrepeat.log). Only documentation changed after validation.
The [persistent view contract](../../../Runtime/Rendering/Scene/PersistentViewState.md)
and [material composition rules](../../../Runtime/Rendering/Materials/MaterialSceneInputs.md#volume-and-camera-composition)
record the final behavior. Durin explicitly detaches outstanding owners on
module shutdown and checks live renderer provenance. No multi-view origin
sharing or post-retirement replay support was added.

## Goal

Give each persistent logical view one Renderer implementation of
`FSceneViewStateInterface`. Let admitted draws access its concrete state
directly. Remove global release routing, per-draw ID resolution and the
second public history-only creation path. Keep stateless views cheap and
preserve safe retirement across queued work, world changes and shutdown.

### Target ownership

| Boundary | Responsibility |
| --- | --- |
| Engine | `FSceneViewStateReference` owns allocation and initiates destruction. View construction borrows the interface. |
| Renderer game thread | `FSceneViewState` owns the reusable MID pool, accepts submissions and begins retirement. |
| Renderer render thread | The same logical state owns cloud history, HZB occlusion and submission reservations. Release GPU resources and finish destruction after prior work. |
| RenderCore | Remain independent of Engine material objects and feature-specific history. |

Keep a Renderer-local collection of live states only where bulk invalidation,
diagnostics or shutdown require enumeration. Ordinary draws must not search
it. Preserve the existing [material composition rules](../../../Runtime/Rendering/Materials/MaterialSceneInputs.md#volume-and-camera-composition).
Changes to shader compatibility, stateless material previews, temporal
algorithms, multi-view origin sharing and new rendering features are outside
this migration.

### Reference and constraints

Compare UE 5.8 under `Engine/Source/Runtime`. Inspect
`Engine/Public/SceneManagement.h` for the interface,
`Engine/Private/SceneView.cpp` for allocation and destruction,
`Renderer/Private/SceneViewState.h` for concrete access and pool reset,
`Renderer/Private/SceneViewState.cpp` for MID reuse and
`Renderer/Private/SceneOcclusion.cpp` for deferred destruction.

Durin currently keeps `FRendererViewState` on the game thread and stores
`FSceneViewState` by value in a render-thread registry. Engine owns the
interface through a unique pointer. Simply returning the address of a
registry entry or immediately deleting the combined object on reference
reset would violate the other thread's lifetime. Keep one destruction
authority throughout migration. Do not retain both a default deleting
owner and a queued delete for the same object.

## Implementation Stages

Execute in order. Keep each stage buildable. Update Current Status with
the decision, changed callers, tested revision, results and remaining
risks. Follow the [build](../../../Agents/BuildAndRun.md) and
[test](../../../Agents/Testing.md) workflows. Apply the
[result reuse policy](../../../Agents/Testing.md#choose-execution) to final inputs.

### Stage 0: Freeze lifetime and compatibility contracts

- [x] Trace allocation, view and family copies, enqueue, cancellation,
  replay, direct render-thread calls, invalidation and release across
  Engine and Sandbox source and test roots. Include offscreen views,
  thumbnails, PIE, captures and renderer restart. Record the owner and
  last safe access for each path.
- [x] Characterize the current behavior in `RendererSceneContractTests`,
  including `ViewStateOwnerCanBeReleasedAfterRendererShutdown`, missing
  and foreign IDs, stale submissions, duplicate use, failed preparation
  and history invalidation. Identify tests that assert token mechanics
  separately from tests that protect observable behavior.
- [x] Decide how an unsubmitted copy loses access on retirement and how
  already accepted work keeps access. Compare a bounded submission borrow
  with a revocable lifetime reference for retained copies. Specify the
  admission point, thread, cancellation path and behavior on address
  reuse. Never check validity by dereferencing a potentially freed object.
- [x] Decide how outstanding references are detached before module unload,
  including late reference destruction after Renderer shutdown. Cover
  multiple renderer instances and restart. Choose a safe stateless fallback
  or explicit rejection for each invalid use and document any intentional
  change from the previous contract before changing tests.
- [x] Exit with a caller matrix, lifetime diagram, baseline results and
  named regression cases. Resolve the ownership decisions before Stage 1.

### Stage 1: Unify the concrete state and its ownership

- [x] Implement the Engine interface on Renderer鈥檚 `FSceneViewState`.
  Move the MID pool and world tracking from `FRendererViewState` into
  that owner. Keep thread-specific data separate and explicitly initialize
  and retire render resources on the render thread.
- [x] Route `AllocateViewState` through the new owner. During migration,
  let legacy ID access resolve to the same state through a temporary
  non-owning adapter. Establish safe deferred lifetime before sharing
  any object between threads. Keep the existing path until that is proven.
- [x] Verify one state per stream, distinct main and auxiliary states,
  allocation failure, reuse across empty frames, parent or program changes,
  explicit pool clearing and world exit without another frame. Require
  passing renderer contract and material lifetime tests before proceeding.

### Stage 2: Establish direct access and ordered destruction

- [x] Add UE-style `GetConcreteViewState()` and `Destroy()` semantics.
  Explicit destruction, owner replacement and scope exit must all follow
  the same idempotent retirement path. Stop new submissions first, release
  strong MID references on the game thread and retire GPU history after
  the last admitted draw. Preserve queued proxy lifetimes.
- [x] Implement the Stage 0 protection for retained copies and module
  shutdown. Ensure cancellation releases its claim even if no draw runs.
  A queue fence alone cannot protect a view copied before retirement
  and submitted after it.
- [x] Test destruction before first draw, draw then destroy before flush,
  repeated reset, bounded replay before retirement, cancellation and renderer teardown.
  Require exactly one final release, no access after retirement and no
  render-thread destruction of live material references.

### Stage 3: Migrate view submission and rendering

- [x] Pass one optional state through `FSceneViewInitOptions`, view
  families and render submission. Resolve the concrete state at the
  approved boundary. Remove the per-view `ViewStates.Find` in
  `SceneRenderPipeline.cpp` and migrate duplicate detection and camera cuts.
- [x] Preserve the reservation from visibility collection through graph
  completion, including aborts. An overlapping submission must leave the
  first view's HZB and cloud history intact. Keep stateless views free of
  implicit allocation.
- [x] Verify two views in one frame, duplicate and interleaved submissions,
  invalid owners, fitted rectangles, camera cuts and failed frames.
  Inspect the production path for ID searches, global locks and new
  per-draw allocations. Record any remaining ownership cost.

### Stage 4: Migrate direct callers, invalidation and shutdown

- [x] Migrate history-only consumers, test doubles and direct rendering
  fixtures to the unified allocation contract. Cover `SceneRenderQualification`,
  sky, grid, directional shadow, cloud and material replay fixtures.
  Keep explicit offscreen stateless use available.
- [x] Replace per-ID and bulk invalidation operations. Exercise camera,
  device and manual resets with active, retiring and unrelated views.
  Preserve distinct [cloud and HZB reset rules](../../../Runtime/Rendering/Scene/PersistentViewState.md#feature-publication-and-reset-rules).
- [x] Drain accepted work and detach references before releasing Renderer
  resources. Exercise shutdown, late owner destruction, restart and
  world travel with queued views. Prove a new renderer cannot inherit
  a previous renderer's history. Require zero surviving states after
  normal shutdown and deterministic diagnostics for outstanding owners.

### Stage 5: Remove transitional identity and routing

- [x] After all callers and lifetime tests pass, remove the adapter,
  `FSceneViewStateId`, `FSceneViewStateOwner`, the ID registry,
  `GNextViewStateId`, `GViewStateRoutes`, its mutex and the separate
  history-only factory. Remove unused exports, includes and test helpers.
- [x] Search all workspace projects for remaining consumers. Keep any
  diagnostic serial independent of state access. Verify that bulk traversal
  cannot become a replacement draw lookup and that RenderCore acquired
  no Engine dependency.
- [x] Review the final diff for duplicate ownership, redundant release
  guards and bypass paths. Record the surviving public API and confirm
  one allocation and retirement path for persistent views.

### Stage 6: Qualify final behavior and publish the contract

- [x] Run a Win64 Debug editor-configuration all build for the shared
  Engine, RenderCore and Renderer ABI changes. Cover affected native
  targets separately, including renderer contracts, viewport headers,
  viewport and editor consumers, world travel, Sandbox gameplay and
  material tests. Include affected RenderCore lifecycle tests.
- [x] On Vulkan, compare cloud publication and abort, HZB visibility,
  inactive gaps, motion, resize, cuts and device invalidation against
  Stage 0. Exercise the migrated direct fixtures, concurrent independent
  views and the existing post-process pixel track. Run the cooked game
  replay to cover the editor-free interface and queued retirement.
- [x] Repeat creation, world replacement, GC, release and shutdown cycles.
  Record counts before and after queue drain, host, backend, tested
  revisions, selections and platform gaps. Keep raw reports under
  `Build/`. Make performance claims only with comparable measurements.
- [x] Update the owning persistent view and material documentation.
  Record deviations from UE, evidence and final acceptance in Current
  Status. Close using the [plan lifecycle](../../AGENTS.md#status-maintenance)
  only after the final inputs satisfy the gates.

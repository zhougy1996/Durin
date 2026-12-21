# World, Scene and PIE Lifecycle Plan

Summary: Give each rendered World its own scene so Play In Editor can switch views without dismantling editor levels.

Last reviewed: 2026-12-20

Status: Archived
Completed: 2026-12-20

## Current Status

Stages 0–4 are complete. Each rendered World owns its scene and publishes
its own deferred instance changes. PIE leaves editor levels registered.
The [final comparison](#stage-4-verify-retirement-and-close-the-migration)
covers `35a11c210` plus Stage 4, MSVC Win64 Debug Editor, embedded child
and partition sessions, the test renderer and Vulkan proxy replay.
After GC all 40 cycles returned to one editor scene and no play Worlds.
Vulkan stop medians fell while start and rollback medians rose. See
`Build/PIE4/` for local profiles and validation logs. The [follow-up measurement](#pie-follow-up-after-object-construction-changes)
confirms the construction fix removed the attributed heap growth. Startup
latency and the three known viewport failures remain open.

## Stage 0 findings

### Removal boundary

**Remove the PIE-specific suspend and remount path as a unit.** No production
listener found requires editor level hide/show on play transitions. Detachment
does real work, much of it destructive to editor state. It remains necessary
for actual level removal. Do not run the same work through new callbacks when
the editor remains mounted. The primary benefit is preserving identity and
avoiding registration churn. Startup still duplicates objects and prepares
streaming levels, so the entire startup time is not recoverable.

| When | Delete or simplify | Keep |
| --- | --- | --- |
| Stage 1, with exclusive binding | Remove the engine-owned scene slot and scene argument from host adoption. Delete both `SetRenderScene` calls from selection. Remove the per-component reregister walk if all production scenes bind at initialization. | Host validation, map teardown, input and camera changes, generation publication and view-history reset. |
| Stage 1, after migrating injected scenes | Remove `RenderSceneChanged` dispatch and scene-swap overrides if in-place scene replacement has no caller. The two production overrides republish [material collections](../../../../Engine/Source/Runtime/Engine/Private/Materials/MaterialParameterCollection.cpp) and invalidate [water](../../../../Engine/Plugins/Water/Source/Water/Private/WaterSubsystem.cpp). | Initial publication and deinitialization while the owning scene is valid. Test identical collection IDs with different values in both Worlds. |
| Stage 2, once editor registration survives PIE | Delete the visible-placement scan, `FEditorPlacementBeforePlay`, `EditorPlacementsBeforePlay`, editor deactivation and its failure branch, and the activation/remount loop in `RestoreEditorLevelsAfterPlay`. Select the preserved editor World on stop unless shutting down. | `EditedSublevelWorlds` retains unsaved source assets. Keep normal mount/unmount, explicit level changes, partition preparation and play object mappings. |
| Stage 3 | Move the pending ISM set to its World and remove scene friendship. | One publication per dirty component, explicit reader ordering and cancellation at real detach. |

There is no safe standalone deletion of the deactivation call while both
Worlds still share one scene. Simply removing it would also cause today's
`SetWorld` to reregister the still-attached editor components. Today the editor
has **already** detached by that point and the play scene pointer already
matches. The measured churn comes from suspension and restoration.

### What editor deactivation does

[WorldCore.cpp](../../../../Engine/Source/Runtime/Engine/Private/Engine/WorldCore.cpp)
requires an idle stopped World. It resets timers, retires streaming entries in
reverse activation order, then removes the persistent level.

| Path | Non-rendering effects | Decision for PIE |
| --- | --- | --- |
| [Streaming retirement](../../../../Engine/Source/Runtime/Engine/Private/Engine/LevelStreaming.cpp) | Hide removes membership, then notifies hidden. Unload clears the instance transform, cancels residency, removes the loaded World, notifies unloaded and clears requests/errors. Only one placement of an authored source can be mounted for editing at once. | Leave the current placement and transform intact. Two placements of one source still produce separate gameplay instances. Do not manufacture hide/show events. |
| `RemoveLevelMembership` and `RemoveFromWorld` | Clear the departing editing target and cross-level gameplay owner links. Repair controller possession/view targets, route EndPlay, unregister ticks, clear object timers and reset the level tick registry. | Preserve editor relationships. [Actor](../../../../Engine/Source/Runtime/Engine/Private/Engine/Actor.cpp) and [component](../../../../Engine/Source/Runtime/Engine/Private/Components/ActorComponent.cpp) EndPlay already skip never-started objects. Keep real play teardown and removal order. |
| Component unregister | Removes [physics bodies and refreshes overlaps](../../../../Engine/Source/Runtime/Engine/Private/Components/PrimitiveComponent.cpp), clears PSO requests, unregisters [water bodies](../../../../Engine/Plugins/Water/Source/Water/Private/WaterBodyComponent.cpp), drops render state and broadcasts hit-map invalidation. | Keep editor query bodies in their own physics scene. Verify no cross-World overlaps. Invalidate picking at view switches even when registration is stable. |
| Subsystem detach | Clears the [collision debug hit](../../../../Engine/Source/Runtime/Engine/Private/Collision/CollisionDebugSubsystem.cpp) for the departing level before clearing its World pointer. RoadWeaver listens for gameplay cell visibility and unload. | Leave editor debug state local. Keep gameplay cell events. No synthetic level-detached notification. |
| [Editor context](../../../../Engine/Source/Editor/LevelEditor/Private/Workspace/LevelEditorContext.cpp) | Changes the active World and level, renews script edit policy and clears selection when either changes. | Keep the context switch, edit lock, outliner, picking cache and [Keep Simulation Changes](../../../../Engine/Source/Editor/LevelEditor/Private/KeepSimulationChanges.cpp) transaction. An editing target and an actor selection have different lifetimes. |

### Tick policy

UE 5.8 `Editor/UnrealEd/Private/EditorEngine.cpp` gates the editor World tick
by viewport visibility and immersive play, uses viewport-only or time-only
ticks, and skips editor streaming previs during play. Durin can use a smaller
rule based on whether a view actually consumes the editor scene.

- Keep [editor Tick](../../../../Engine/Source/Editor/DurinEd/Private/Editor/EditorEngine.cpp)
  running editor objects, tools, scripts, retirement, window-close checks and
  deferred stop at host idle. Keep the existing single worldless dispatch after
  World work. Keep the active play tick, pause, single step and input in
  `DEngine::Tick`. A separate play window alone does not imply an editor draw.
- While PIE owns the views, skip the extra background `EditorWorld->Tick`
  when no editor scene view needs it. If an editor view is rendered, keep
  its existing viewport-only tick. Use the existing view route, without a
  second scheduler. Resume on return. Verify hidden editor PSO completion
  can wait until the next editor tick and a visible water zone still refreshes.
- [World Tick](../../../../Engine/Source/Runtime/Engine/Private/Engine/World.cpp)
  already gates actor/component tick groups, physics, overlap dispatch and
  gameplay timers on play state. Runtime streaming accepts Game and PIE only.
  [Tickable objects](../../../../Engine/Source/Runtime/Engine/Private/Tickable.cpp)
  filter by World and editor opt-in. Water opts in. Sky updates and
  [PSO processing](../../../../Engine/Source/Runtime/Engine/Private/Components/PrimitiveComponentPSOPrecache.cpp)
  can still run without gameplay. The current background editor tick loses
  its scene during PIE. Keeping both scenes bound without the view guard
  would allow a second sky request. Test per-World counts with both destinations.

### Ownership and failure inventory

| Boundary | Current owner and exit paths | Stage 1 gate |
| --- | --- | --- |
| [Engine](../../../../Engine/Source/Runtime/Engine/Private/Engine/Engine.cpp) and [World](../../../../Engine/Source/Runtime/Engine/Private/Engine/WorldCore.cpp) | Renderer startup creates `MainScene` before the initial World. The World borrows it before subsystem initialization. Admission rejection leaves the host in charge. Exceptions and retirement request World cleanup. The unpublished guard cleans the initial object graph. Scene-free tests initialize without a renderer. | Bind before callbacks, release once on aborted initialization and leave headless, package and template Worlds scene-free. Keep weak World contexts separate from ownership. |
| [Travel](../../../../Engine/Source/Runtime/Engine/Private/Engine/MapChangeHandler.cpp) | Cancel is preflight-only. Preflight failure preserves the current map. Travel retires the source, duplicates the destination, creates a scene, explicitly releases on shutdown, transfers residency and adopts before initialization. Later failure or caught exception calls `ReleaseSceneWorld`. | Keep cancellation, publication generation and residency behavior. Cover exceptions between acquisition and handoff, and failure after adoption. |
| [Editor maps](../../../../Engine/Source/Editor/DurinEd/Private/Editor/EditorEngine.cpp) | Load and New can retire the old map before constructing a candidate. Save As writes first, then prepares a candidate while the source remains live. A veto or busy transaction can reject it after activation. `FUnpublishedEditorWorld` cleans the World only. A local active scene can reach its deleter on rejection or unwind without `Release()`. | Prioritize this failure path. Give the World the handle before fallible callbacks. Keep saved-file status separate from map adoption. Preserve real map teardown and its existing synchronization. |
| [Preview](../../../../Engine/Source/Editor/DurinEd/Private/Preview/PreviewScene.cpp) | The wrapper allocates first, roots the World, lends the scene and owns release/reset before unrooting. Initialization exceptions call `ReleaseResources`. Activation is outside that catch. A throwing constructor cannot rely on the wrapper destructor. | Cover rejected creation, activation failure and unwind, feature level and explicit viewport override. |
| PIE before selection | A transient package owns the duplicated graph. Duplication failure clears mappings. Partition preparation, initialization, mode resolution and startup levels can fail before `PlayWorld` is set. The early cleanup branch retires with an empty fence even after possible registrations. | Retire any queued scene work before collecting sources regardless of `PlayWorld` assignment. Do not add a synchronous wait. |
| PIE after selection | Camera, new-window creation, transaction admission or BeginPlay failure use normal session teardown. Stop cleans play, fences queued removal, restores viewport/input and defers graph collection until history and fence permit it. | Keep the shared failure/stop path and undo barrier. Cancel early without touching editor levels. |
| Shutdown | Host admission closes, idle teardown stops play and previews, cleans Worlds and releases view states. Base `BeginDestroy` queues scene release and starts a fence checked by `IsReadyForFinishDestroy`. Editor then calls `ReleaseRetiredPlaySessions(true)`. | Starting a fence does not imply completion. Verify the forced retirement branch keeps every queued source alive through actual completion. Skip editor restoration during shutdown. |

**Caller audit.** Searched the six Stage 0 symbols in Engine source, plugins
and tests, Sandbox and RoadWeaver. Local results are in `Build/PIE0/callers.txt`.
Production changes concentrate in the Engine/World, travel, editor, preview and
renderer boundaries above. No direct Sandbox match.

- Host slot writers include AssetPackageReloadVulkanTests, SceneRenderQualification,
  MaterialTestSupport, SkyBoxTestSupport, VolumetricCloudSceneContractTests,
  SceneViewportResourceTests and RoadWeaver's RoadViewportQualificationTests.
  Migrate these before deleting the slot. The viewport fixture also adopts a World.
- Direct scene attachment covers WorldLifetime, ComponentMutation, cooked mesh
  and water, PSO precaching, directional shadows, material rendering, renderer
  contracts, SkyBox editor and Vulkan, static mesh preparation, WaterZone and
  MetalSkyLighting. WorldSubsystem and editor helpers also exercise selection
  without a scene. Keep renderer-only factories for isolated scene, grid,
  post-process, texture, HDR and Metal preparation tests.

### Stage 0 measurements

MSVC `Win64-Debug-DurinEditor`, one warmup then five measured cycles in one
fresh process per workload and configuration. Temporary
[editor fixture](../../../../Engine/Tests/Native/EngineTests/Private/Editor/LevelAssetEditorTests.cpp)
`FLevelMapLifecycleTests.StageZeroPIE` explicitly installed a scene because
the default fixture only installs a renderer. Each cycle starts embedded
play with no GameMode, requests stop and ticks the host once at zero delta,
then starts with `AGameMode` and no PlayerStart to force BeginPlay failure
after selection. Check the original current level after both returns.
Measure each call on the game thread, excluding subsequent instrumentation,
render drain and GC. Times below are medians in ms with ranges in brackets.

| Configuration | Start | Stop including tick | Failed start including rollback |
| --- | ---: | ---: | ---: |
| Mounted child, test renderer | 27.558 [26.240–27.982] | 1.556 [1.516–1.920] | 29.178 [28.051–29.737] |
| Partition, test renderer | 33.812 [32.868–35.192] | 0.866 [0.826–1.074] | 34.131 [33.551–34.819] |
| Mounted child, Vulkan proxy replay | 27.651 [26.937–29.964] | 2.549 [2.335–2.617] | 29.024 [28.730–29.416] |
| Partition, Vulkan proxy replay | 33.763 [33.394–34.524] | 1.624 [1.392–1.709] | 35.000 [34.955–36.105] |

- **Mounted child.** 64 root static mesh actors and a saved 16-actor child
  placed twice at X = 0 and 40. Both request startup visibility in PIE.
  Make the second placement current in the editor and add an unsaved camera.
  Only that placement is mounted for editing. The play duplicate registers
  96 primitives while 80 editor primitives remain registered in the same
  scene. Peak 176. Start removes 80 editor primitives and hides one placement.
  Stop removes 96 play primitives, adds 80 editor primitives and shows one
  placement. Failed start repeats all four counts and the hide/show pair.
- **Partition.** 64 root static mesh actors, last 32 spatial with local X
  spaced by 10 across eight 40-unit cells. PIE prepares eight templates
  and registers 32 persistent primitives. No streaming source traverses cells.
  Peak 96 on one scene. Each normal or failed cycle of play removes and
  restores 64 editor primitives and adds and removes 32 play primitives.
  No editor placement visibility events.
- One shared game-thread scene in both cases. Count add/remove calls at the
  component boundary, including the overlap before deactivation. The GPU
  samples below occur after each operation. They do not upload that transient
  peak. The stop tick requested one sky update in each workload.

### Memory and retirement

The Vulkan probe mirrors registration events into an actual renderer test
scene using one synthetic static mesh proxy per component. It submits an
RDG GPUScene update at each checkpoint, ends the RHI frame, waits for GPU
idle and flushes outside timed calls. A second experiment leaves editor
proxies in place and routes play proxies to a temporary second renderer
scene. This isolates the storage cost without changing World selection.
It does not measure full viewport rendering, geometry, lighting, extra view
targets or production peak VRAM. Repeat with real views before closing Stage 2.

| Warm measurements, bytes | Mounted child | Partition |
| --- | ---: | ---: |
| Shared GPUScene buffer capacity | 104,448 | 52,224 |
| Shared CPU mirror capacity | 115,056 | 76,704 |
| Two scenes, combined GPUScene capacity | 208,896 | 78,336 |
| Two scenes, combined CPU mirror capacity | 191,760 | 110,976 |
| Vulkan live bytes before → two active → released | 8,493,568 → 8,598,016 → 8,493,568 | 8,441,344 → 8,467,456 → 8,441,344 |
| Shared Debug CRT normal heap delta at start / after failure, median | +365,508 / +690,720 | +351,000 / +761,560 |
| Shared Debug CRT normal heap delta after cleanup and GC, median per cycle | +98,280 | +105,240 |

The two-scene replay peaks at two renderer scenes and returns to one.
After a further host tick and GC, no live PIE World remained, live object
counts returned to 554 and 516 respectively, and Vulkan pending deletions
were zero. An earlier run without end-frame processing accumulated six
deferred deletions per iteration. [Vulkan end frame](../../../../Engine/Source/Runtime/VulkanRHI/Private/VulkanDynamicRHI.cpp)
polls and releases them. A render fence alone cannot establish GPU retirement.
No fixed PIE memory ceiling was found in the reviewed contracts. The measured
extra GPUScene storage of 102 KiB and 25.5 KiB does not block Stage 1. Measure
real representative maps and device headroom before deciding retention is safe.

**Independent heap finding.** Across five measured cycles the CRT normal heap grew
by 491,784 bytes on the mounted map and 526,584 bytes on the partition map,
with identical growth in the shared and two-scene replays.
A separate test-renderer allocation trace of the last start/stop plus failure
cycle found 417 and 447 groups of six surviving allocations (232 bytes per
group in this Debug build), totaling 96,744 and 103,704 bytes. Their stacks
include [StaticAllocateObject](../../../../Engine/Source/Runtime/CoreDObject/Private/DObject/DObjectGlobals.cpp)
constructing a preliminary `DObject` with container members, followed by
[placement construction](../../../../Engine/Source/Runtime/CoreDObject/Public/DObject/ObjectMacros.h)
of the requested class over the same storage. Investigate removing the
preliminary construction separately with constructor, overwrite and failure
tests. Attribution covers captured allocations only. Do not hide growth by
subtracting it or attribute the whole heap delta to scene retention.

**Preconstruction comparison.** In UE 5.8, `UObjectGlobals.cpp` constructs
only `UObjectBase` in the allocation. Its constructor registers the object
and the subsequent class construction preserves that header through the
no-init path in `UObjectBase.h`. Durin constructs a full `DObject`, including
its containers, then runs the class constructor and registers the object
afterward. Audit reads of the provisional header before changing allocation.
This is independent of scene ownership.

### Reproduction and validation

Local ignored `Build/PIE0/` contains `probe.cpp` and `child.csv` / `cells.csv`
for the test renderer, `gpu.cmake` and `framegpu.cpp` for `fChild.csv` /
`fCells.csv`, and `framedual.cpp` for `twoChild.csv` / `twoCells.csv`.
Set `PIE0_PARTITION=1` only for the partition run. Exclude iteration -1.
The stack diagnostic uses `heapfull.cpp` and `heapChild.txt` / `heapCells.txt`.
Its timing is excluded. All temporary source and CMake edits were restored.
Whole `EditorHostToolTests` and `WorldTests` passed together on the original
sources (`regression.log`). The measurements cover embedded play. New-window
and exception paths were traced in source and remain implementation gates.

## Goal

- Each rendered World owns one scene during its render lifetime. Each bound
  scene identifies exactly one World on the game thread. A World can run
  without rendering. Renderer-only scenes can exist without a World.
- The Engine selects a World for gameplay, input and default views. Changing
  that selection leaves a live World's scene and component registrations intact.
  Explicit preview viewports continue to choose their own scene.
- Start, stop and failed PIE preserve the editor scene, mounted levels,
  current editing target, unsaved data and proxy identities. Keep the existing
  single PIE session, embedded and new-window destinations, pause, stepping,
  Keep Simulation Changes and shutdown behavior.
- Keep the existing renderer factory, unique scene handle, render command
  queue and retirement fences. Avoid a scene registry, shared ownership,
  a parallel session state machine or an extra synchronous flush per switch.

## Evidence and decisions

### UE 5.8 reference

Paths are relative to UE `Engine/Source`. Use the ownership and ordering
rules below. Durin already has its own rendering and object lifetime APIs.

| Source | Relevant behavior | Durin decision |
| --- | --- | --- |
| `Runtime/Engine/Private/World.cpp`, `UWorld::InitWorld`, `ReleaseScene`, `FinishDestroy` | World initialization requests a scene for that World. Resource release and logical cleanup have distinct paths. | Give the World responsibility for the game-thread handle and keep physical deletion on the render thread. |
| `Runtime/Renderer/Private/RendererScene.cpp`, `AllocateScene`, `FScene::FScene`, `Release`, and `ScenePrivate.h`, `GetWorld` | The renderer constructs the scene with its World, sets the forward link and exposes a reverse lookup. | Bind both directions together. Use nullable scenes for Durin's non-rendering hosts. |
| `Runtime/Engine/Private/GameInstance.cpp`, PIE initialization, and `Editor/UnrealEd/Private/PlayLevel.cpp`, `CreatePIEWorldByDuplication`, `PostCreatePIEWorld`, `TeardownPlaySession` | PIE has a separate context and initializes the duplicated World. Teardown cleans the play World and restores editor viewport context. | Keep the source editor World resident. Route views and input explicitly. |
| `Runtime/Renderer/Private/SceneRendering.cpp`, view family submission, and `Runtime/Engine/Private/LevelTick.cpp`, `SendAllEndOfFrameUpdates` | The scene supplies the World whose pending component changes must be published. | Move the existing ISM dirty set to that World once the binding is exclusive. |

### Durin ownership and deletion targets

| Current path | Consequence | Target |
| --- | --- | --- |
| [Engine startup and selection](../../../../Engine/Source/Runtime/Engine/Private/Engine/Engine.cpp) creates `MainScene` before the World. `SetWorld` detaches the previous World and attaches the new one. | [SetRenderScene](../../../../Engine/Source/Runtime/Engine/Private/Engine/WorldCore.cpp) can reregister every component. | Derive `GetMainScene()` from the selected World. Keep camera, input and view-history changes in selection. Remove scene rebinding from it. |
| [PIE startup and stop](../../../../Engine/Source/Editor/DurinEd/Private/Editor/EditorEngine.cpp) pass `GetMainScene()` into the duplicate, save placements, deactivate the editor level and later remount each source. | Failure handling can touch editor registration and selection. Restoration depends on placement order and source availability. | Allocate separately before play activation. Delete `FEditorPlacementBeforePlay`, `EditorPlacementsBeforePlay` and `RestoreEditorLevelsAfterPlay` once retention passes. |
| [Travel](../../../../Engine/Source/Runtime/Engine/Private/Engine/MapChangeHandler.cpp) adopts before initialization. Editor load, New and Save As initialize before adoption. [Previews](../../../../Engine/Source/Editor/DurinEd/Private/Preview/PreviewScene.cpp) hold a separate handle. | Creation, cleanup and unpublished failures have several owners. | Transfer ownership exactly once during World initialization. Keep publication, residency and failed-map policies specific to each host. |
| [RenderCore ownership](../../../../Engine/Source/Runtime/RenderCore/Public/SceneOwnership.h) routes deletion to [FScene](../../../../Engine/Source/Runtime/Renderer/Private/Scene.cpp). The deleter requires an earlier `Release()`. | Dropping an active local handle on an early return violates the contract. | Close admission, unregister, detach, release once and reset. Keep the existing deferred deletion and source-lifetime fence. |
| [ISM publication](../../../Runtime/Rendering/Scene/SceneRepresentation.md#deferred-instance-publication) uses the scene as the game-thread queue owner because Worlds overlap. | The scene tracks live component pointers. | Let the World own the set. Render code sees only detached changes. |

### Lifetime rules

1. **Creation.** Make `DWorld` the sole owner of a production `FScenePtr`.
   Request the appropriate renderer and feature level through the host before
   subsystem initialization. Only rendered Worlds opt in. Keep ownership,
   reverse pointers and pending changes outside serialization, PIE duplication
   and undo. A map asset or partition source does not acquire a renderer merely
   because it is a World.
2. **Binding.** The World exposes a borrowed `GetRenderScene()`. A bound
   `FSceneInterface::GetWorld()` returns the same World on the game thread.
   Clear the reverse link before release. Reject a second binding before
   mutating either owner. Never resolve a World from queued render work.
   Migrate stack-owned test doubles to fixture-owned factories or a narrow
   test seam. Avoid two production ownership modes.
3. **Selection.** Keep `FWorldContext` as host bookkeeping. Select a ready
   play World without destroying the editor World. Map replacement still
   retires the old map. A failed candidate cannot displace a valid source.
   Preserve explicit viewport scene overrides and prevent stale presentation,
   picking, occlusion or history data from crossing a switch.
4. **Retirement.** Stop new submissions, drain lifecycle callbacks at the
   existing safe point, unregister components while the scene is valid, cancel
   pending updates and deinitialize scene-dependent subsystems. Detach both
   links, enqueue release and destruction, then fence the last queued use
   before allowing source objects to be collected. The undo barrier and
   history references can extend that lifetime independently. Apply the same
   ordering to partially started sessions and host shutdown.

## Implementation Stages

### Stage 0: Trace ownership and establish the PIE baseline

- [x] Trace initial startup, travel, editor map load/New/Save As, previews,
  headless hosts, PIE and shutdown. Record who owns the scene on every return
  path, including initialization rejection, cancellation and exceptions.
  Search `MainScene`, `SetWorld`, `SetRenderScene`, `AdoptSceneWorld`,
  `FWorldInitializationValues` and `CreateScene` across Engine, Sandbox and
  RoadWeaver sources and tests. Identify direct scene injection in fixtures.
- [x] Trace the two World ticks in `DEditorEngine::Tick` and
  [DWorld::Tick](../../../../Engine/Source/Runtime/Engine/Private/Engine/World.cpp).
  Identify editor services that must continue during play, including tools,
  streaming and worldless tickables. Check listeners relying on editor
  level hide/show, component detach, physics removal or selection reset.
  Record the smallest policy that preserves required service work without
  ticking editor simulation or submitting duplicate sky captures.
- [x] Reproduce the overlap with the existing editor test renderer. On the
  same representative map record start/stop and failed-start wall times,
  component add/remove and level show/hide counts, peak live scenes, CPU/GPU
  memory and retained resources after fences. Include a mounted dirty child
  level, repeated placements and a partitioned workload. Use the same build,
  backend, warmup and sample count for the final comparison.
- [x] Exit with a caller inventory, lifecycle trace, tick decision and measured
  baseline. Identify any resource budget that would preclude retaining the
  editor scene. Resolve that risk before removing level suspension.

### Stage 1: Separate active World selection from scene ownership

Requires the [Stage 0 findings](#stage-0-findings). Land the ownership transfer and independent PIE creation
together so no intermediate build binds one scene to two Worlds.

- [x] Centralize rendered World initialization and release in `DWorld`. Set
  both links before subsystem callbacks. Preserve preview feature levels and
  scene-free operation. Cover initialization failure, late cleanup, duplicate
  cleanup, cleanup requested inside a callback and rejected cross-binding.
- [x] Remove the owning `DEngine::MainScene` and host-level release pairs.
  Cover unpublished editor failures and preview exceptions before removing
  old guards. Retire scene-swap callbacks once all bindings are immutable.
  Migrate startup, runtime travel, editor map operations, preview scenes and
  direct test owners. Replace scene adoption with World selection and map
  generation publication. Preserve travel failure behavior and the old map's
  teardown boundary. Keep `GetMainScene()` only as a derived query where used.
- [x] Initialize the play duplicate with a fresh scene before registration.
  Share immutable assets and renderer services. Keep the existing editor
  suspension temporarily to isolate ownership changes from tick changes.
  Ensure failed startup after registration uses the same release and fence
  order as a normal stop, including failures before `PlayWorld` is assigned.
- [x] Exit when each live rendered World round-trips to itself, switching the
  active World causes zero scene rebindings, and each acquired scene has
  exactly one release followed by one deferred destruction. Verify editor,
  play, preview and standalone renderer fixtures can coexist.

**Stage 1 results (2026-12-20).** The host supplies a renderer to
`InitWorld`. A travel destination has a weak context during scene creation
and becomes active only after initialization. Switching Worlds leaves both
bindings intact. The World unregisters components and deinitializes services
before clearing the scene's World pointer, releasing the endpoint and
resetting the handle. The renderer-provided deleter defers destruction.
The scene setter, reregistration pass and scene-change notifications are gone.

UE 5.8 cleans the play World in `TeardownPlaySession` and uses its object
destruction pipeline for final release. Durin's `RetirePlayWorld` shares the
existing editor retirement queue between startup failure and normal stop.
A pending history operation needs resolvable objects, and World GC readiness
only checks the operation gate. Stop keeps the existing nonblocking fence.
Editor shutdown waits for outstanding play fences before marking the graphs
as garbage. No extra scene owner or per-World fence was added.

**Validation.** Debug Editor full build and affected native targets on
Windows. World and editor tests cover cleanup during initialization, rejected
binding, map veto, preview exceptions, travel publication, PIE rollback,
independent collection snapshots and stable registration across selection.
The renderer test blocks the render thread through World cleanup, observes
queued work and verifies proxy destruction on the render thread. Vulkan
coverage includes two World feature levels, sky lighting and RoadWeaver
viewport rendering. Sandbox gameplay, RoadWeaver scene and editor integration
and thumbnail tests passed. The targeted viewport redraw case passed.
Debug Game passed `CookedWaterBodiesDemoVulkanTests` after a fresh
16-package Sandbox Cook. The old local manifest was incompatible.
Metal execution requires a Mac.

### Stage 2: Keep editor levels registered across play sessions

Requires Stage 1. This stage removes the suspension and restoration machinery.

- [x] Apply the [Stage 0 tick policy](#tick-policy). Preserve the existing stop-at-idle
  boundary and run gameplay, player input, simulation and stepping only in
  the play World. Keep the editor locked against unintended mutations.
  Verify Keep Simulation Changes still targets the original editor objects.
- [x] Replace editor deactivation and remounting with a switch of World,
  camera, input and viewport routing. Delete the placement snapshot, restoration
  loop and suspension-specific rollback branches. Retain play duplication,
  partition preparation, object mappings, history cleanup and retirement fences.
  Keep window close and shutdown safe at every startup boundary.
- [x] Compare live renderer memory with both views on representative maps.
  Verify frame retirement, water, material collections and editor collision
  queries independently of the CoreDObject heap finding.
- [x] Verify embedded and new-window play, pause, step, repeated start/stop,
  cancellation, window failure, failed BeginPlay and stop inside a streaming
  callback. Check default and explicit viewports, hit maps, pending presentation
  receipts and temporal history. Preserve the map-operation generation contract.
  Reject late results from the previous view without inventing an extra
  generation counter if the existing viewport mechanism suffices.
- [x] Update [editor lifecycle tests](../../../../Engine/Tests/Native/EngineTests/Private/Editor/LevelAssetEditorTests.cpp)
  that currently expect an inactive editor level. Assert stable editor scene,
  proxy and placement identities, current level and unsaved edits, with zero
  play-induced editor unregister/register or hide/show pairs. Verify a play-only
  primitive never appears in editor drawing, picking, lighting or GPUScene.

**Stage 2 results (2026-12-20).** The editor root, placement membership,
component registration and query bodies survive PIE. No suspension snapshot
or remount runs, including on failed startup. See [play isolation](../../../Editor/Architecture/LevelEditing/PlayInEditorArchitecture.md#world-isolation),
[dispatch](../../../Runtime/Engine/TickableObjects.md#dispatch-and-mutation) and
[viewport ownership](../../../Runtime/Rendering/Pipeline/ViewportRendering.md#ownership).
The host still pumps global PSO completions. A hidden editor scene receives
no extra World Tick. An explicit editor view opts in through the preceding
redraw's display demand. The map generation stays fixed across PIE, while
each default view gets a new output receipt on the direct World switch.

**Comparison.** Replayed the [Stage 0 workloads](#stage-0-measurements)
using the same two Vulkan proxy monitors on the starting tree `5fe986c9f`
and the Stage 2 sources. The monitors follow actual add and remove calls,
including editor removals. These samples measure GPUScene storage and
retirement. Full view rendering and picking were checked separately.
Debug Editor, MSVC, one warmup and five measured embedded sessions each.
Median [min–max] in ms, with host Tick included in stop.

| Map and revision | Start | Stop | Failed start |
| --- | ---: | ---: | ---: |
| Child, Stage 1 | 69.800 [67.228–72.770] | 7.160 [6.332–9.122] | 78.112 [66.887–88.335] |
| Child, Stage 2 | 74.707 [57.090–78.813] | 5.338 [3.868–5.580] | 76.002 [68.119–81.672] |
| Partition, Stage 1 | 85.440 [81.360–90.730] | 3.751 [2.365–5.395] | 89.458 [78.046–97.585] |
| Partition, Stage 2 | 104.836 [89.777–108.599] | 3.284 [1.922–3.734] | 100.926 [68.769–121.350] |

- Child and partition editor unregister/register pairs fell from 80 and 64
  per cycle to zero. The child hide/show pair also disappeared. All failed
  starts kept editor membership intact. Live editor/play primitive counts
  were 80/96 and 64/32. Play GPUScene capacity added 102 and 25.5 KiB,
  respectively, matching Stage 0's dual-scene estimate. After release and
  GC both workloads returned to the original live RHI bytes, zero pending
  retirements and zero live PIE Worlds. Debug normal-block heap deltas were
  +491,800 and +527,808 bytes. Keep that separate construction issue open.
- Stop medians fell. Start medians rose 7% and 23%, and failed partition
  startup also slowed. Earlier Stage 2 startup medians were 42.582 and
  49.187 ms. The sequential runs show substantial variation. No end-to-end
  speedup is established. Repeat interleaved samples under controlled load
  and profile duplication and partition preparation in Stage 4.
- Local ignored `Build/PIE2/ref/` and `Build/PIE2/measured/` contain
  `probe.cpp`, `twoChild.csv`, `twoCells.csv`, `child.log` and `cells.log`.
  Earlier exploratory samples are in the parent directory. Use the Stage 0
  GPU fixture dependencies and filter `FLevelMapLifecycleTests.StageTwoPIE`,
  setting `PIE0_PARTITION=1` for the second run. Temporary instrumentation
  and build changes were restored.

**Validation.** Windows Debug Editor full build. World, EditorHostTool,
LevelMutation, EditorOperation, EditorShell, MonaViewport, SandboxGameplay,
MeshPSOPrecacheVulkan, WaterZoneVulkan, SkyBoxVulkanIntegration and
RoadViewportQualification test targets passed. The RoadWeaver plane and
sphere tests render a green play road in front of a red editor road in
separate Worlds and pick the editor road. The native window test uses a
test RHI for failure and close. The complete ViewportTests run passed
174/177. The same three [known viewport cases](InstanceDataPipeline.md#stage-4-validation)
failed on the starting sources. See `ref/view.log`, `final.log` and
`focused.log` for the baseline, combined and targeted selections.

### Stage 3: Publish deferred component changes through the owning World

Requires Stage 2. Reuse the [ISM change set](InstanceDataPipeline.md).

- [x] Move the existing pending ISM set and `SendAllEndOfFrameUpdates` to
  `DWorld`. Resolve the owning World from the target scene before view family,
  sky capture, picking and explicit proxy reads. Skip worldless scenes. Remove
  scene-owned component membership and obsolete friendship. Keep exactly one
  queue and no global scan. Leave unrelated component policies unchanged.
- [x] Test two dirty Worlds, render only one, then publish the other. Verify
  correct scene isolation, cancellation on teardown and one owning change set
  per dirty component. Preserve 100 writes to one ID as one patch and 100
  distinct writes as one batch. A render wait alone still publishes nothing.
- [x] Exit when the renderer holds no deferred component pointers and all
  consumption paths use the targeted World, including an inactive editor
  viewport or a preview while another World is selected.

Stage 3 evidence (Win64 Debug, 2026-12-20)

- View families, sky lighting and picking resolve the target scene's owner on
  the game thread. Standalone scenes skip publication. No active World lookup,
  per-frame scan or render wait is needed. See the [publication contract](../../../Runtime/Rendering/Scene/SceneRepresentation.md#deferred-instance-publication).
- `FInstancedLevelTests` edits the same ID in two registered Worlds. A view
  family publishes 9 in the first proxy while the second still reads 0.
  Sky lighting then publishes 5 in the second. A wait alone still leaves
  the previous proxy value intact.
- `WorldTests` checks one patch for 100 writes to one ID, one batch for 100
  distinct IDs, structural replacement and cleanup cancellation. Teardown
  checks that unregistering components emptied the World set.
- Passed `build all` and the combined `WorldTests`, `RendererSceneContractTests`,
  `StaticMeshRenderPreparationVulkanTests`, `EditorHostToolTests`,
  `SkyBoxVulkanIntegrationTests`, `RoadViewportQualificationTests`,
  `SandboxGameplayTests` and `GPUSceneVulkanTests` run. The separate
  `ViewportTests` run covered `FViewportPickingContractTests.*` and
  `FSceneViewportResourceTests.MainOffscreenRedrawUsesTheWidgetsTargetOncePerVisibleFrame`.

### Stage 4: Verify retirement and close the migration

Requires Stage 3.

- [x] Repeat Stage 0 workloads. Report timing distributions, memory increase
  while both scenes are live, and scene count after fences and GC. Repeated
  sessions must return to baseline without stale proxies, retained worlds,
  pending scene work or a new blocking render flush. Document any regression.
- [x] Remove remaining transitional ownership APIs and stale test helpers.
  Preserve the renderer's single-use release checks and deferred destruction.
  Update [PIE architecture](../../../Editor/Architecture/LevelEditing/PlayInEditorArchitecture.md),
  [level lifecycle](../../../Runtime/World/LevelSystem.md), [World subsystems](../../../Runtime/World/WorldSubsystems.md)
  and [scene representation](../../../Runtime/Rendering/Scene/SceneRepresentation.md).
- [x] Close only after the acceptance matrix passes and the status records
  revision, preset, backend, workload, results, local evidence and limitations.

**Stage 4 measurements (2026-12-20).** MSVC `Win64-Debug-DurinEditor`,
`35a11c210` plus this stage. Reused the [Stage 0 workloads](#stage-0-measurements)
and the Stage 2 split proxy replay. Each map/backend pair ran in two fresh
processes with reversed map order, one warmup and five measured cycles per
process. Each cycle includes embedded start, stop with a host tick, then a
separate failed BeginPlay and rollback. Drain and GC are outside those calls.
Times are medians [min–max] in ms across ten cycles per row.

| Configuration | Start | Stop | Failed start |
| --- | ---: | ---: | ---: |
| Child, test renderer | 38.017 [36.891–41.136] | 1.760 [1.440–2.701] | 39.631 [30.052–47.344] |
| Partition, test renderer | 46.252 [41.837–52.828] | 0.939 [0.764–1.520] | 47.074 [42.535–48.098] |
| Child, Vulkan proxy replay | 38.140 [33.121–47.011] | 2.142 [1.429–2.849] | 42.039 [33.662–50.547] |
| Partition, Vulkan proxy replay | 50.059 [42.273–58.490] | 0.896 [0.687–2.006] | 47.644 [43.690–60.336] |

Against the original Stage 0 shared-scene Vulkan rows, median stop fell
16% and 45%. Start rose 38% and 48%, and failed start rose 45% and 36%.
Test-renderer stops also rose 13% and 8%. Neither configuration touched
editor registration or visibility during any cycle. On Vulkan, duplication
took 24.149 and 24.159 ms. Startup levels took 12.967 ms on the child map
and partition preparation took 23.098 ms on the partition map. These nested
medians identify the major costs. They cannot attribute a regression to
scene ownership. The original revision ran separately, machine load varied,
and only the final map order was interleaved. No overall speedup is claimed.

| Vulkan replay | Child | Partition |
| --- | ---: | ---: |
| Editor / play proxy count | 80 / 96 | 64 / 32 |
| Additional GPUScene capacity / CPU mirror, bytes | 104,448 / 115,056 | 26,112 / 34,272 |
| Live RHI bytes before → playing → released | 8,493,568 → 8,598,016 → 8,493,568 | 8,441,344 → 8,467,456 → 8,441,344 |
| Median Debug CRT normal heap delta at start / after GC, bytes | +597,263 / +98,280 | +463,563 / +105,240 |

Both workloads returned from two scenes to one. After frame-end GPU
processing, another host tick and GC, every sample had zero pending RHI
retirements, no play proxies or live PIE Worlds, and the original editor
proxy and live object counts (554 and 516 objects). The extra GPU capacity
matches the Stage 0 estimate. The per-cycle CRT growth matches the
[separate construction finding](#memory-and-retirement) and remains tracked
in the [object construction plan](DObjectBaseAndConstruction.md). These
measurements exclude full view targets, real geometry and lighting. They
cannot establish peak VRAM or headroom for larger maps.

Local ignored `Build/PIE4/` contains the `timed*` fixture, CMake and editor
sources, CSVs and `report.py`. Runs 1–2 precede retirement cleanup. Runs
3–4 cover the final code. Run `FLevelMapLifecycleTests.StageFourPIE` with
`PIE4_RUN` set to the run number, `PIE0_PARTITION=1` only for partition,
and `PIE4_CPU=1` only for the test renderer. Temporary profiling code and
build changes were removed before validation.

**Cleanup.** A single record pairs each GC reference with its render fence.
Stop and rollback use the same nonblocking path. Only shutdown waits.
Viewport submission resolves its target once. Rendered test Worlds now use
renderer creation directly. Only stack-owned mocks need the single-scene
test factory. The renderer still checks single release and ordered deletion.

**Validation.** Win64 Debug Editor `build all` and 13 native targets passed
(`Build/PIE4/all.log` and `suite.log`). World and editor tests covered travel,
rollback and undo barriers. Renderer scene contracts covered release ordering
with a blocked render thread. Thumbnail and ThumbnailVulkan covered previews.
RoadViewportQualification covered two Vulkan Worlds with distinct road
geometry and editor picking. SandboxGameplay, StaticMeshRenderPreparationVulkan,
GPUSceneVulkan, MaterialRenderingVulkan, SkyBoxVulkanIntegration,
DirectionalShadowBaselineVulkan and WaterZoneVulkan covered consumers.

The full ViewportTests result was 175/178 (`view.log`). The same two resource
count failures and projection mismatch were reproduced on the starting
sources in `Build/PIE2/ref/view.log`. See the [known cases](InstanceDataPipeline.md#stage-4-validation).
No new failures. The new embedded stop test blocks render execution, runs
GC while the World is still needed, then drains, ticks and collects it.
The focused picking, embedded stop, offscreen redraw and new-window
failure/close cases passed (`focused.log`, test RHI). The
`Win64-Debug-DurinGame` CookedWaterBodiesDemoVulkanTests target passed
with the Stage 1 Sandbox Cook (`game.log`).

## PIE follow-up after object construction changes

On 2026-12-20 the Stage 4 fixture ran on `3c801c1d9` and then `22f6a9be6`
(the five [object construction commits](DObjectBaseAndConstruction.md)).
Same MSVC Win64 Debug Editor workloads and cadence as Stage 4. Each row
covers ten measured cycles per revision. Cells report median start / stop /
failed start in ms and median Debug CRT normal heap growth after GC in bytes.

| Map and backend | Historical Stage 4 | Before | After |
| --- | ---: | ---: | ---: |
| Child, test renderer | 38.017 / 1.760 / 39.631 / 98,440 | 36.136 / 1.746 / 37.498 / 98,440 | 34.204 / 1.648 / 36.921 / 1,696 |
| Partition, test renderer | 46.252 / 0.939 / 47.074 / 105,400 | 38.557 / 0.796 / 38.929 / 105,400 | 43.416 / 1.046 / 42.837 / 1,696 |
| Child, Vulkan replay | 38.140 / 2.142 / 42.039 / 98,280 | 37.214 / 1.841 / 39.689 / 98,280 | 37.053 / 1.920 / 38.023 / 1,536 |
| Partition, Vulkan replay | 50.059 / 0.896 / 47.644 / 105,240 | 42.537 / 0.992 / 43.845 / 105,240 | 44.313 / 0.913 / 45.921 / 1,536 |

Savings exactly match 417 and 447 groups of 232 bytes. Measuring between
consecutive pre-start checkpoints gives +1,632 bytes per cycle in all four
configurations, consistent with the [log records](DObjectBaseAndConstruction.md#allocation-comparison)
in the independent allocation trace. Vulkan start heap deltas fell from
597,263 to 549,007 bytes and 463,563 to 411,827 bytes. Both maps retained
the same GPUScene capacity and returned to their original RHI bytes, editor
membership and live object counts with no pending retirements or PIE Worlds.

The startup regression relative to Stage 0 persists. Vulkan start ranges
overlap before and after on both maps. Runs were sequential and the original
Stage 4 measurements came from a different session. The paired workloads
show no consistent improvement in latency.

A separate five-cycle Vulkan diagnostic timed [DuplicateRoots](../../../../Engine/Source/Runtime/CoreDObject/Private/DObject/Archive.cpp)
inside each startup phase. Median write plus read loop times were 19.54 of
22.27 ms for the child World and 15.54 of 17.54 ms for the partition World.
The corresponding construction loops took 1.34 and 0.97 ms. The two child
instances processed 72 objects. Eight cell groups processed 32 roots and
64 objects before the [partition preparation code](../../../../Engine/Source/Runtime/Engine/Private/WorldPartition/WorldPartitionCook.cpp)
discarded the spatial actors in the initial World copy. Profile reflected
field handling across both maps first. Then evaluate excluding those actors
from the initial copy while preserving references and editor mappings.

Local evidence in `Build/PIEObject/` includes `summary.py`, `summary.txt`,
`diagnose.py` and the CSVs. Use the Stage 4 fixture with its output path
redirected here. Runs 1–2 precede the change, 3–4 follow it and run 5
uses the separate `diag*.cpp` instrumentation. The diagnostic is excluded
from the timing comparison. Restored sources passed `EditorHostToolTests`
and `WorldTests` together (`restored.log`).

## Acceptance matrix

Follow the [build](../../../Agents/BuildAndRun.md) and [test](../../../Agents/Testing.md)
workflows. Resolve exact cases from the current registry. Run focused gates
as their owners change and [reuse applicable results](../../../Agents/Testing.md#choose-execution).

| Risk | Required evidence |
| --- | --- |
| Ownership, GC and travel | WorldTests and map-change cases for scene-free and rendered Worlds, host rejection, cleanup in callbacks, failed initialization, travel cancellation and host shutdown. |
| Editor isolation and recovery | EditorHostToolTests including map lifecycle, PIE tools, undo barriers and failure injection. Exercise both viewport destinations and stop with work in flight. |
| Rendering and resource isolation | RendererSceneContractTests, targeted ViewportTests, preview/thumbnail coverage and a real Vulkan two-scene draw with distinct geometry, picking and delayed retirement. Use the ISM registered-component and GPUScene tests for Stage 3. |
| Consumer migration | Build affected Engine, Sandbox and RoadWeaver consumers. Exercise Sandbox gameplay startup and RoadWeaver scene/editor integration. Migrate [RoadViewportQualificationTests](../../../../RoadWeaver/Tests/Native/Private/RoadViewportQualificationTests.cpp) where the fixture owns `MainScene` directly. |
| Outstanding baseline | [ISM Stage 4](InstanceDataPipeline.md#stage-4-validation) recorded three pre-existing viewport failures. Recheck relevant failures against the starting revision and isolate any new regression. |

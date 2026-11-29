# Multi-Level Worlds Plan

Summary: Keep explicit Level Instances for reusable maps and qualify World Partition cell streaming with a continuous RoadWeaver road.

Last reviewed: 2026-11-29

Status: Active
Completed:

## Current Status

Stage 0 inventoried consumers across the three workspace projects. Stage 1 added
streaming descriptions, active level membership and spawn destination selection. The [World map asset cutover](WorldMapAssets.md)
established `DPackage → DWorld → PersistentLevel → AActor`. Existing maps can participate
as either the host or a streamed source. A missing list of sublevels means an empty
list. The four checked-in maps need no conversion.

Root replacement still resets World timers. Streaming detaches one instance at a
time. Play routing and tick groups now visit the visible levels so a streamed
sibling continues playing during unload. Actor iteration, name lookup and player
restart selection remain integration work for Stage 4. The current
contracts are documented in [Level System](../Runtime/World/LevelSystem.md),
[Tick Scheduling](../Runtime/World/TickScheduling.md) and [PIE](../Editor/Architecture/LevelEditing/PlayInEditorArchitecture.md).

### Single-level assumption inventory

| Scope | Consumers and assumption | Contract to use |
| --- | --- | --- |
| Travel and host lifecycle | Engine, MapChangeHandler, WorldCore, WorldSubsystem, TimerManager and preview hosts attach one root. Replacing it resets timers, registers the scene and delivers whole-level notifications. | Keep SetCurrentLevel and RequestLevelTransition for root replacement. Stream children independently, notify attach/detach per child, and retire only that child's registrations. |
| Gameplay and world traversal | World play/tick/restart, ActorIterator, GameMode player starts, Controller possession, PlayerController cameras and World queries consult CurrentLevel or its actor array. | Traverse GetLevels in host order. Destroy via Actor.GetLevel, qualify names per level, and keep bootstrap actors in the root. World timers and subsystems execute once per frame. |
| Level-local | Level actor names, primary camera, membership, reconstruction and tick registry all refer to a particular level. ActorConstruction still checks CurrentLevel when finishing a component. | Keep storage, names and tick registration level-local. Check active membership for live construction. |
| Placement and selection | DurinEd actor validation, ActorFactory, PlacementSubsystem, script bindings, viewport, outliner and picking use the editor's current map. CreateTestScene, AddWaterSurface and CreateSingleLayerWaterDemo use the editor placement path. | Author ordinary spatial actors in the host map. Scene discovery and picking may visit every visible level. Asset previews keep their own root. |
| Save, undo and PIE | EditorEngine, LevelDocumentController, Transactor and KeepSimulationChanges use one open map, one source level and one duplicated World for play. | Save placements on the host and actor edits on the owning map. Qualify PIE mappings by instance. Keep transactions attached to the actual edited objects. |
| Projects, plugins and tests | SandboxGameplayTests creates a transient root for its player start. RoadSceneIntegrationTests reads authored actors from one map. RoadViewportQualificationTests places its preview actor into a named level. Engine world, editor and viewport fixtures also use explicit roots. | Preserve level-local and preview entry points. Existing plugin and project gameplay callers require no spawn signature change. |

The Stage 1 spawn tests admit two levels through the membership primitive to
exercise precedence and retirement without a streaming loader. The package
fixtures author a camera and a point light under the same actor name in separate
maps. Stage 2 exercises the same placement model with real asynchronous package reads and scene registration.

Stage 0/1 validation on the changes to base `182c32554`, Windows MSVC
`Win64-Debug-DurinEditor`: WorldTests passed all 244 cases, including initial map
registration, gameplay and PIE. EditorHostToolTests passed
`FLevelMapLifecycleTests.SaveThenReloadReadsSavedEdits`. SandboxGameplayTests passed
15 cases and RoadSceneIntegrationTests passed five. RoadViewportQualificationTests
compiled as a public API consumer. GPU execution belongs to later scene activation work.

Stage 2 passed on the changes to base `413230f32` under Win64-Debug-DurinEditor.
The same Room package was loaded at two transforms. Hiding and collecting one
instance preserved the sibling actor, light, physics body and timer. Regression
coverage passed WorldTests (245), PhysicsSceneTests (86), SandboxGameplayTests
(15) and RoadSceneIntegrationTests (5). RoadViewportQualificationTests built.

## Goal

World Partition is the large-world authoring and streaming direction. Edit one
host map. At Cook, spatial bounds and dependencies determine independently
loadable cell payloads. A small manifest resolves cell coordinates to packages.
Runtime streaming sources choose cells. The authored map and full road network
must stay out of a cell's runtime dependency closure.

Keep Level Instances for intentional reuse of a complete map with independent
state and placement. Reuse the asynchronous loader and activation lifecycle where
applicable. A partition cell loads generated local content directly. Actor Outer
and gameplay Owner continue to describe lifetime; moving across a cell boundary
does not implicitly reparent a spawned gameplay actor.


Keep one persistent level active for the lifetime of an initialized host map.
Allow several additional levels to load, become visible, hide and unload independently.
Here, **mounted** means the level has joined the host's active scene and gameplay
lifecycle. A loaded, hidden instance retains its objects without participating in
world queries, rendering, physics or ticking. UE exposes separate streaming load
and visibility controls and associates a level with its World through AddToWorld.
The instance state machine and editor write rules below are Durin design decisions.
[UE level streaming](https://dev.epicgames.com/documentation/unreal-engine/API/Runtime/Engine/ULevelStreaming)
and [UWorld::AddToWorld](https://dev.epicgames.com/documentation/unreal-engine/API/Runtime/Engine/UWorld/AddToWorld).

### Asset and instance ownership

- The host World saves one descriptor per authored placement: a stable instance ID,
  a soft reference to the exact source **World asset**, a placement transform, and
  initial load and visibility targets. Two placements may reference the same map.
  Moving or renaming a source updates its reference through existing asset tools.
  Cook follows descriptor references even for initially unloaded placements.
- A runtime entry owns its request generation, load handle, isolated object graph,
  level pointer and lifecycle state. Duplicate the source World and its owned tree
  into transient instance storage so internal references remap and external assets
  stay shared. Its persistent level keeps that structural Outer. On mount,
  `DLevel::GetWorld()` becomes the **host World**. Only the host owns a live world
  context, subsystems, timers, physics scene and game session. Release the whole
  instance graph by handle. A source asset path alone cannot identify a placement.
- Expose the persistent level, loaded instances, active levels, and explicit instance editing separately. Active traversal starts with the persistent level, then follows
  descriptor order regardless of async completion. Append dynamic placements in
  request order. Level-local APIs continue to traverse just that level.
- First delivery supports direct children. Reject self-reference and nested streaming
  configurations with the offending descriptor path before activation. World Partition cell selection follows in Stage 3. Replication and cross-level actor moves remain separate.

### Mount, hide and unload

| Request | Transition | Completion condition |
| --- | --- | --- |
| Load hidden | Unloaded → Loading → LoadedHidden | Resolve the map, validate its persistent level, create an isolated instance, retain the source handle. No component or gameplay registration has occurred. |
| Mount | LoadedHidden → Mounting → Visible | Bind host and placement, register components, render/physics state and level ticks, route play if the host is playing, then publish the ready event. A mount from Unloaded chains the load first. |
| Hide | Visible → Unmounting → LoadedHidden | Close spawn admission, remove the instance from active traversal, end play for actors that entered play, unregister its components and ticks, clear its active-world link. Retain the instance graph. |
| Unload | Visible → Unmounting → LoadedHidden → Unloaded | After detachment, release instance ownership and source residency, invalidate the handle generation and complete the request. A hidden instance skips detachment. |

Apply transitions on the game thread at the host's structural mutation boundary.
Calls from construction, BeginPlay, Tick, EndPlay or a subsystem callback queue
the desired state. A request issued during a tick group takes effect after the
world frame. Use a snapshot for lifecycle iteration and check membership after
callbacks. Track registrations and actors that actually entered play so a failed
mount unwinds its own work in reverse order. Emit readiness only after success.
If the world begins play after several levels are visible, route play once to each.
Hiding and showing a retained instance starts a new activation interval for those
same actors; unloading and reloading creates new actors from the source map.

Coalesce duplicate requests per instance and let the latest target state win.
Reject stale completions by generation. An unload during load must never publish
a late instance. An unload during mount must finish or unwind entered callbacks
before releasing storage. A failed load leaves a diagnosable, retryable entry.
Travel and shutdown close admission for all entries, cancel requests, detach
children in reverse activation order, then retire the persistent level.
Ordinary streaming cannot unload the persistent level.

Apply the placement once at the level boundary. Keep source actor transforms
level-local. Convert editor world-space placement to that local frame. Hiding
and remounting must reproduce the same world pose. Detachment releases only
that instance's timers bound to its actors/components, tick registrations,
collision bodies and render proxies. World timers and other instances keep
running. Reuse the existing render retirement/fence path where needed.
External references may delay GC; host membership and handle validity end
at logical unload. Persist cross-map actor references as resolvable instance
identity plus actor path where required; first delivery rejects authored hard
references and component attachments that cross level ownership.

### Which level receives a new actor?

Resolve the destination **before** allocating or publishing the actor. Its
`Outer` is the selected level, it belongs to that level's actor list, and its
name is unique within that level. Gameplay Owner, component attachment and
instigator are distinct relationships. UE documents explicit OverrideLevel,
then the owner's level, then the persistent level for gameplay spawning.
[UE spawning actors](https://dev.epicgames.com/documentation/unreal-engine/spawning-actors-in-unreal-engine)
and [FActorSpawnParameters](https://dev.epicgames.com/documentation/unreal-engine/API/Runtime/Engine/FActorSpawnParameters).

| Call or context | Destination in Durin |
| --- | --- |
| World spawn with an explicit level | Use that exact active instance. An explicit level takes precedence even when a valid gameplay owner belongs to another active level in the same World. |
| World spawn with an owner and no explicit level | Use the owner's actual level. Validate that the owner is live and belongs to this host. |
| World spawn with neither | Use the host's persistent level. Spawning from code executing in a sublevel has no implicit effect on this choice. |
| Editor viewport placement, paste or actor creation | Author ordinary spatial actors in the host map. Cook assigns cell coverage. An explicit Level Instance edit targets its source document. |
| Level-local authoring or spawn | The receiver is the destination. Allow offline construction of an authored level. Route live instances through the same admission and publication checks as World spawn. |

Reject a foreign owner, stale instance, hidden/detaching destination or locked
editor target with a diagnostic and zero actor-list changes. Never retry a rejected
explicit destination in the persistent level. Synchronous public spawns targeting
a partially mounted level fail immediately. Lifecycle code processing
that level may spawn into it through a scoped activation context; record those
actors in the same activation so each receives BeginPlay once and rollback covers them.
Revalidate deferred spawns before publication if the destination has retired.
Keep the existing World spawn overload as the no-owner/no-override case.

For example, if Room is mounted twice as East and West, a projectile spawned
with an East actor as owner joins East. A reward explicitly spawned into the
persistent level survives East unloading. Editing the Room source document changes the authored content for both placements.
Actor position, camera location,
instigator and matching names in East and West do not select a level.

## Implementation Stages

### Stage 0: Identify single-level assumptions

- [x] Audit Engine, Sandbox and RoadWeaver source, tests, plugins and scripts for
  GetCurrentLevel, SetCurrentLevel, RequestLevelTransition, GetActors, SpawnActor,
  SpawnActorDeferredPlay, level membership checks, timer reset, PIE duplication and
  save/undo routing. Classify each caller as world-wide, level-local, travel or
  editor placement. Record the chosen replacement for each public contract.
- [x] Gate: define two small test maps with identically named actors and distinct
  observable components. Capture single-level startup, save/reopen and PIE behavior.

### Stage 1: Represent placements and resolve spawn destinations

- [x] Add serialized descriptors and transient instance records. Give the persistent
  level one entry in active traversal. Preserve empty-descriptor maps. Introduce
  spawn parameters and one destination resolver shared by typed/untyped, direct and
  deferred runtime spawn. Add the minimal live gameplay-owner relationship needed
  by that resolver; clear invalid owner links on destruction or unload.
- [x] Gate: table-test all precedence rows, conflicting explicit/owner levels,
  invalid owner, duplicate names across instances and deferred publication after
  unload. Assert Outer, membership, name collision behavior and zero partial spawns.

### Stage 2: Implement instance loading and lifecycle transitions

- [x] Reuse asynchronous asset loading, duplication and game-thread lifecycle
  guards. Implement hidden load, mount, hide and unload with per-instance residency.
  Keep map travel on FMapChangeHandler. Move component registration, level tick
  setup and level notifications out of whole-world replacement as needed.
- [x] Gate: mount two transformed instances of one source, hide/show one, then
  unload/reload it. Check transforms, source immutability, play counts, renderer
  and physics removal, timers, GC and uninterrupted operation of the sibling.
  Inject load/registration failures, unload from callbacks and cancel during travel.

### Stage 3: Prove independent RoadWeaver cell residency

- [x] Slice one continuous RoadWeaver road at spatial grid boundaries. Cook the
  local road fragments into separate packages. Preserve road and lane identity,
  boundary connectivity and the shared position at each cut.
- [x] Move a streaming source along the road. Cold-load only cells in range,
  preload the next cell at a seam, release and collect the departed payload, then
  reverse direction. Check the surviving cell's identity and queryable geometry,
  and confirm the complete source network stays unloaded.
- Verified by `RoadSceneIntegration.ContinuousRoadCellsStreamIndependentlyInCookedRuntime` on Win64. The test cooks a 100 m straight two-lane road into three packages, checks ten residency sets on a forward and return trip, and samples both endpoints of each resident fragment after every step.
- Use this data-only corridor prototype to choose the production manifest,
  dependency and eviction contracts. Extend coverage to curved roads, junctions,
  transformed networks, negative coordinates and multiple sources before
  promoting the generator to the project Cook pipeline.

### Stage 4: Integrate World Partition into authoring, Cook and play

- [ ] Keep the persistent World as the authoring document. Index spatial actors
  by stable IDs and bounds. Record always-loaded content, cell dependencies and
  explicit Level Instances. Defer the traditional Levels panel.
- [ ] Integrate deterministic cell generation with project Cook, incremental
  invalidation, manifest publication and stale-cell removal. Load generated
  payloads directly; verify independent residency in a staged game after removing
  access to the authored map packages.
- [ ] Drive cell demand from gameplay streaming sources. Define overlap,
  cancellation, activation budgets and seam handoff. Reuse Stage 2 registration,
  rollback and retirement for cell actors. Keep runtime spawn ownership explicit.
- [ ] Cover world-wide actor queries, camera/possession fallback and persistent
  player lifetime across cell eviction. Exercise unsaved PIE edits, two Level
  Instances of one map, map travel and a legacy single-level map.
- [ ] Gate: drive the staged RoadWeaver corridor forward and backward, retain
  traversable road and lane connections at each boundary, and verify that the
  working set follows the streaming sources as distant cells retire.

# World Map Assets Plan

Summary: Make DWorld the map asset, persist its primary DLevel, rebuild existing maps, and define how additional levels can join a running world.

Last reviewed: 2026-11-29

Status: Archived
Completed: 2026-11-29

## Current Status

The four checked-in maps now use DWorld roots. Streaming remains a future feature.
Stage 0 inventory completed against cf56cc6c5 and was recorded in 034eaaffb. At the inventory baseline a packaged
`DLevel` owns the map identity and actors. `FMapChangeHandler` loads it by class,
creates a candidate `DWorld`, and registers the level before publishing the world.
The editor saves a level tree and duplicates a level into a new world for PIE.
The existing contracts are in [Level System](../../../Runtime/World/LevelSystem.md) and
[Play In Editor Architecture](../../../Editor/Architecture/LevelEditing/PlayInEditorArchitecture.md).

The old identity-audit reader inspected all 14 RoadWeaver and 28 Sandbox
mounted packages, including shared mounts. Both reference scans completed.
A separate scan of the 33 checked-in asset files found the same four DLevel
packages. Each has one top-level object. No scanned serialized reference
targets a map or map subobject. Project.yaml selects GrayboxStage15 and
L_RoadNet by package. The RoadWeaver integration test uses the exact object
path, whose leaf is NewLevel. Keep this spelling.

| Package under /Game/Levels | Top-level object | Child exports | Outgoing reference edges | Reconstruction and check |
| --- | --- | ---: | ---: | --- |
| L_RoadNet | NewLevel | 5 | 2 | Preserve road graph, scene root, sky and SplineBox reference. Run checked-in road integration case. |
| GrayboxStage15 | GrayboxStage15 | 20 | 10 | Preserve six mesh actors, lighting, player start and cloud texture references. Open Sandbox default. |
| SingleLayerWaterDemo | SingleLayerWaterDemo | 22 | 9 | Preserve water actor, waves/material, meshes and camera. Check water probe and save/reopen. |
| NewLevel | NewLevel | 0 | 0 | Rebuild as an empty persistent level. |

The four maps were converted once from their detached export tables. This
retained authored property values, project-specific road data and external
imports while adding the World root. The updated assets are the source of truth.
Existing scene creation scripts remain available for new content. Before/after
inspection reports belong under `Build/WorldMapAssets/`. The source audit
identified game/startup resolution, the primary-asset and cook fixtures,
editor new/open/save-as/PIE, document identity and rename, default-map
pickers, water authoring probes and RoadWeaver integration as direct consumers.

### Cutover evidence

Windows x64 Debug validation used the change based on 034eaaffb. Both projects
opened their configured defaults in DurinEditor. The Sandbox script observed
ten actors in GrayboxStage15 and loaded all three map assets as DWorld.
RoadWeaver opened L_RoadNet.NewLevel and observed RoadNetPreview and StudioSkyLight.
The water map opened with eleven actors, including Water with a water surface
root component. The fixture also ran the existing Python creation script
against a fresh World and saved and reopened the eleven-actor result. The checked-in road integration case loaded, collected,
resaved and unloaded the map while retaining its embedded road definition.

Asset inspection matched all 51 original export identities after inserting the
PersistentLevel path segment. All 21 outgoing reference edges retained their
source, property route, kind and target. The editor build passed, as did 242
WorldTests, 22 editor map lifecycle cases, ten default-map reference-store
cases, 28 primary asset cases and the primary-map Cook round trip. WorldTests
covered same-map restart, A → B → A, candidate failure, play isolation and
malformed level ownership. The startup observation, active World rename and Content Browser creation
cases passed. Sandbox Cook included all three maps. Separate Debug exports
of Sandbox and RoadWeaver each completed bounded cooked-game startup
verification. Receipts and before/after inventories are under
`Build/WorldMapAssets/` and the corresponding DevTool logs.

## Goal

Save each map as `DPackage → DWorld → DLevel PersistentLevel → AActor → components`.
Keep the existing map package path, top-level object name, and `Map` primary asset
type wherever the map is rebuilt. The World has a reflected persistent strong
reference to its level. The level has the World as its structural Outer. Actors
remain owned by their level. This follows the [UE World](https://dev.epicgames.com/documentation/unreal-engine/API/Runtime/Engine/UWorld)
and [UE Level](https://dev.epicgames.com/documentation/unreal-engine/API/Runtime/Engine/ULevel) ownership model.

Opening a map for editing activates its authored World. PIE duplicates the
unsaved editor World into an isolated play package. Game travel prepares a
candidate World instance from the requested asset. Reopening the same map must
also start a fresh game instance. Render and physics scenes, subsystems, timers,
play state, tick registration and residency handles belong to each activation.
Loading or inspecting an asset alone must have no gameplay side effects.

### Boundary for additional levels

This delivery activates one persistent level per map. Give callers explicit
operations for accessing the persistent level, choosing a spawn/edit destination,
and iterating actors in the active world. Initially each operation can use the
same level. Keep level-local iteration available, including for editor commands.
World travel replaces the world. Future level attachment changes membership
within the same world and preserves its timers, subsystems and persistent actors.

In a subsequent streaming feature, the map can persist soft references and
placement information for additional map assets. Each runtime instance supplies
a level to an ordered, transient loaded-level collection containing the persistent
level exactly once. Track the active owning world independently of source package
identity, including when two instances use the same source map. World queries and
tick dispatch traverse active levels, while spawning targets a specified level
or defaults to the persistent one. Attachment registers components and routes
play once. Detachment ends play and unregisters ticks, physics and rendering
before releasing the instance. The persistent level lasts until world retirement.
Streaming requests, multiple concurrent levels and World Partition are follow-up work.

## Implementation Stages

### Stage 0: Inventory consumers and capture map inputs

- [x] Search source, tests, scripts and config in Engine, Sandbox and RoadWeaver
  for map class filters, package resolution, typed map references, cook roots,
  actor paths, save operations and assumptions about single-level iteration.
  Include the RoadWeaver road scene integration test that casts the loaded asset to DLevel.
- [x] Enumerate maps by top-level class across project and plugin content roots.
  Record package/object identities, sibling exports, authored actors/components,
  external references, startup settings and a recreation method for each map.
  Start with Sandbox's GrayboxStage15, NewLevel and SingleLayerWaterDemo, and
  RoadWeaver's L_RoadNet. Inspect representative content on the old reader
  before changing the root schema. Store generated inventories under Build/.
- [x] Gate: identify a generator, a captured input, or an explicit replacement
  fixture for each map. Record the expected water/road scene behavior and the
  default-map smoke checks that will establish equivalence after rebuilding.

### Stage 1: Persist the World and separate activation

- [x] Move Map primary identity and package resolution from DLevel to DWorld.
  Require exactly one top-level map World in a map package. Preserve unrelated
  sibling assets. Provide a shared new-map construction path creating exactly
  one named PersistentLevel. Loading and duplication must reuse the serialized
  child. Diagnose missing, incorrectly owned or ambiguous map roots.
- [x] Introduce GetPersistentLevel and retain GetCurrentLevel for callers that
  need the current edit/spawn target. Split structural ownership from component
  registration in SetCurrentLevel and teardown. Migrate RequestLevelTransition
  callers according to whether they request map travel or local level activation.
  Keep preview worlds and unit fixtures constructible without a disk package.
- [x] Gate: round-trip and duplicate a map with actors, component attachments,
  an internal object reference and a shared external asset. Verify identity,
  Outers, structural World ownership, the active-world link and isolated transient state. Verify
  asset inspection, activation, deactivation and destruction separately.

### Stage 2: Load and travel by World identity

- [x] Update GameEngine, editor startup, default-map resolution and
  FMapChangeHandler to request DWorld. Prepare the candidate and its level,
  register components, initialize services and enter play in the existing
  lifecycle order. Transfer load residency at commit and release it at retirement.
  Preserve the commit/cancel boundary in the
  [startup plan](../../RuntimeStartupAndSceneActivation.md).
- [x] Gate: test initial launch, A → B → A, same-map restart, malformed map,
  cancellation and initialization failure. A failed candidate leaves the old
  world playable and releases candidate registrations, services and handles.

### Stage 3: Edit, save and play a World document

- [x] Route new/open/save/save-as, map package classification, Level Editor asset
  registration, picker filters, default settings and rename/move handling through
  the World asset. Actor tools can keep accepting DLevel. Bind save, dirty state,
  undo and reload to the edited map package. Save As duplicates the authored
  World graph and preserves references to external assets.
- [x] Duplicate the editor World for PIE and retain editor-to-play object mapping
  through actors and components. Initialize play-only services on the copy.
  Restore the editor document, selection and viewport on stop or failed start.
- [x] Gate: create, edit, save, reopen, rename and Save As a map. Start PIE with
  an unsaved edit, mutate the play copy, stop and repeat. Check that the edit
  appears in play, the play mutation stays isolated and the editor can undo and save.

### Stage 4: Regenerate existing maps and qualify the cutover

- [x] Replace the four inventoried level assets in place with World-root map
  packages. Preserve their object names, actor graphs and external references.
  Keep the existing water scene authoring script and its World-aware fixture.
- [x] Update serialized and scripted references that expect a top-level DLevel.
  Remap actor/component subpaths through PersistentLevel. Validate hard imports,
  soft paths, map primary IDs, sibling exports, catalog projection and cook
  reachability. Preserve project DefaultLevel package settings when the path
  survives. Diagnose old top-level DLevel packages with a regeneration hint.
  Ship the World-root map format.
- [x] Gate: compare the old and new semantic inventories. Open both configured project defaults, run the road and water
  scene checks, cook the maps and launch a cooked default. Verify all rebuilt
  maps resolve through the asset registry with zero dangling authored references.
- [x] Build affected owners and consumers across the three workspace projects
  using the [build](../../../Agents/BuildAndRun.md) and [test workflows](../../../Agents/Testing.md).
  Record tested revision, coverage and remaining gates here. Update Level System,
  PIE, map settings and primary asset documentation to the implemented contract.

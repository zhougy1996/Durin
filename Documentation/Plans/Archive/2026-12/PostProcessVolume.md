# Post Process Volume Plan

Summary: Bring UE 5.8 world post-process volumes, distance-based material instance blending and editable scene-wide effects to Durin game and editor views.

Last reviewed: 2026-12-22

Status: Archived
Completed: 2026-12-22

## Current Status

All stages are complete through a8767c745. The Win64 Debug build, native
tests, Vulkan readbacks and cooked game replay passed. On 2026-12-22 the
user waived the remaining Stage 3 and Stage 6 visual editor checks.
No further interactive run was performed.

Stage 1 moved the continuous exposure
field and interpolation forward from Stage 2 so headless tests observe
real world contributions without adding a test sink to the production API.
This plan precedes [Buffer Visualization](BufferVisualization.md)
and builds on [material alignment](UEPostProcessMaterialAlignment.md#stage-6-evidence).

### Stage 3 headless follow-up

On `644a6c722` plus this change, Win64-Debug-DurinEditor,
`EditorShellTests`, `ViewportTests`, `EditorPropertyTests`,
`LevelMutationTests` and `MaterialPackageTests` passed. New catalog
entries carry the effective domain. Keep untagged legacy entries visible
to avoid eager loads and validate resolved parents again on assignment.
An empty reference has no effect. Hard references cannot recover a lost
path after elimination. A volume-only selection reports mixed Enabled
and Unbound flags and can apply either in one transaction. Other fields
retain the host's primary-object policy.

Per the request to avoid launching the editor, continue with headless
coverage and the previous walkthrough. The remaining visual checks were later waived.

### Stage 4 implementation

Win64 Debug Vulkan on 1702d6f04 plus this change. MaterialSceneVulkanTests
and MaterialRenderingVulkanTests passed (42 tests, Build/.agent-state/logs/20261222-125826-939298-45392-ctest.log).
The first run exposed a mismatch between the active proxy and the view's
default feature level. Use the active program for unpinned proxies.
MaterialPackageTests, MaterialEditingPersistenceTests, ViewportTests and
WorldTests passed in the preceding run. Version 9 defaults new materials
to blendable and preserves independent draws on v7/v8 post-process assets.
Pending or incompatible programs stay separate. After the post-completion
fix, a rejected batch preserves the first direct node and leaves later
sources available for processing. The GPU test compares against measured input
while holding the projection fixed. Separate view states were exercised
on the game thread, without a simultaneous two-camera GPU submission.

### Stage 5 qualification

Tested 4368273b3 plus the fixture changes on Win64 Debug Vulkan. The
map-only cold cook of /MaterialTests/Volumes produced exactly four
packages including /MaterialTests/Fade, FadeRed and FadeGreen. The warm
run hit all four. The subsequent combined inspection corpus lives under
Build/VolumeReplay/Cooked. Set DURIN_MATERIAL_GAME_CORPUS_DIR to the
absolute Build/VolumeReplay directory for both commands in
[material replay](../../../Runtime/Rendering/Materials/MaterialSystem.md).
The cooked game loaded the map and shared the red instance with the
camera. ShaderBuild remained unloaded. No cross-platform run.

Logs under Build/.agent-state/logs (20261222, time prefixes):

- 130031 MaterialCookTests and 130514 MaterialCookGameDrawTests passed.
- 130425 WorldTests, SandboxGameplayTests, ViewportTests, LevelMutationTests,
  EditorPropertyTests, EditorShellTests, MaterialEditingPersistenceTests,
  MaterialPackageTests, MaterialRenderingVulkanTests and MaterialSceneVulkanTests
  passed. 130526 editor all build passed.
- 130643 WorldTests and MaterialSceneVulkanTests passed with streamed
  placements, three registration and GC cycles and a program change.
  Retirement cleared the weak MID keys and resolved nodes after queued
  proxy reads. Two cameras in a single render frame retained independent
  results even when both owners reset before the flush. The editor-only
  opt-out check observed two draws. The prior Stage 4 single-camera
  limitation is superseded.
- 130751 WorldTests also verified the pre-volume GPUInstanceCulling64
  camera defaults during map travel. The earlier level reopen test
  checks transforms and GUIDs. Editor duplication and undo tests run
  separately from queued draws. The user waived interactive restart.

### Stage 4 ordering follow-up

MaterialSceneVulkanTests passed on 7804611cf plus this test (130908).
The final camera child inherits Amount 1 from its parent and overrides
Tint to blue at 0.5. Reversing red and green volume priorities kept
Amount at 0.8125 and changed RGB from (0.0625, 0.25, 0.5) to
(0.125, 0.1875, 0.5).

### Stage 6 handoff

Through f0728a6d2, the [authoring guide](../../../Editor/Guides/PostProcessVolumes.md)
and [composition contract](../../../Runtime/Rendering/Materials/MaterialSceneInputs.md#volume-and-camera-composition)
describe the supported workflow. The original Stage 3 walkthrough covers
the global effect. The waiver covers camera preview, save and reopen,
deletion and overlapping local volumes in the editor. See the Stage 5 restart follow-up for queued proxy lifetime coverage.

The 64 by 64 Vulkan track uses overlapping unit boxes, a radius of 100,
EV 0, bloom and FXAA off, fixed matrices and changing view origins.
Editor and cooked tests compared the center RGBA16F sample against
the measured scene input plus the following linear deltas. Both passed
within 0.002 per channel, including unchanged blue and alpha.

| Control or X coordinate | Expected red, green delta | Observed material passes |
| --- | --- | --- |
| No contributions | 0, 0 | 0 |
| Red camera only | 0.0625, 0 | 1 |
| 0, 1 and re-entry at 0 | 0.078125, 0.3125 | 1 |
| 51 twice | 0.0322265625, 0.0859375 | 1 |
| 101 and 102 | 0, 0 | 0 |
| Editor opt-out at 0 (original run) | 1, 1 | 2 |

Post-completion correction (2026-12-22, Vulkan run 141032). Disabling
grouping now preserves per-instance weight. The two independent draws
added (0.0625, 0.25) at X = 0 and (0.015625, 0.0625) at X = 51.
At X = 101 there were no material draws. A rejected parameter batch
also preserved the later source at weight 0.5 and the next valid view
merged the pair again.

The sweep also sampled 26 and 76. Each view recorded one GBuffer pass.
Buffer Visualization can use the fixed pre-display inputs. Six independent
draws read the same deferred view and left production output byte-identical.
World then camera then explicit nodes precede material scheduling.
GBuffer, AO, isolated lighting, shadow/contact and cloud diagnostic views
bypass production effects. No inspection registry or UI was introduced.
Logs and corpus are listed above. Pixel checks are in-memory assertions,
without saved image captures.

### Stage 5 restart follow-up

MaterialSceneVulkanTests passed on 1e4fd52ff plus this test (131148).
Three successive PIE worlds reuse a viewport blend state. While paused,
each queues a resolved proxy read, replaces the actor, checks the new
0.75 scalar and shuts down without an explicit flush between worlds.
All three MID keys expired after reset and collection. This complements
the separate two-camera Vulkan draw test. It does not launch a PIE UI.

### Stage 3 progress

Tested on `4d5870662` plus Stage 3, Windows MSVC Win64-Debug-DurinEditor
and Vulkan. The full editor build passed. In Sandbox, open
`/Game/Levels/GrayboxStage15`, right-click the level in World Outliner
and choose Add Actors > Post Process Volume. Check Infinite Extent
(Unbound), expand Settings, add a Post Process Materials element and
select `/Engine/BufferVisualization/M_PP_BaseColor` at weight 1.
The stationary lit view changed from a shaded courtyard and cloudy sky
to gray geometry on black. Play from Level Start showed the same effect.
After Stop, undoing assignment restored lighting without moving the view.
Exited without saving the Sandbox map. The user waived UI deletion.

The picker validates effective domain on assignment and marks invalid
loaded values. At this revision it still listed other domains because existing registry
entries lack domain tags. The headless follow-up addressed filtering, mixed flag selection and
empty entries. The remaining camera-preview and
save/reopen UI steps were waived. Stage 4 grouping is implemented.

`ViewportTests` checks rotated falloff samples and unbound picking.
`LevelMutationTests` exercises editor placement, duplicate GUIDs,
deletion and undo/redo. `WorldTests` saves and reopens two volumes and
a camera in an isolated package, checking bounds, keys and overrides.
These three targets and `EditorPropertyTests` passed again after the
read-only and last-element removal fixes. The earlier build and UI run
preceded those fixes. `MaterialSceneVulkanTests` and
`MaterialRenderingVulkanTests` passed during Stage 3.

### Stage 1 evidence

On `d96dead7b` plus Stage 1, Windows MSVC Win64-Debug-DurinEditor,
`WorldTests` and `MaterialSceneVulkanTests` passed. Checked local UE 5.8
`PostProcessVolumeLess`, `DoPostProcessVolume` and actor hooks. Durin
uses box registration and ignores invisible levels during incremental
removal. `FWorldActorTests.PostProcessVolume*` covers a headless world
before play, face and corner distances, radius boundaries, invalid input,
rotation, signed scale, teleport, cached size, GUID and priority ordering,
re-registration, destruction and PIE duplication into a second world.
The synthetic child level detaches before box teardown. Actual streaming
IO, undo, package round trips and world travel were covered in later stages.

### Stage 2 evidence

On `4032e301f` plus Stage 2, Win64-Debug-DurinEditor MSVC,
`ViewportTests`, `WorldTests`, `MaterialRenderingVulkanTests`,
`MaterialSceneVulkanTests` and `MaterialSceneTexturesVulkanTests` passed.
The constructor consumes explicit init-only context and moves original
nodes after world and camera contributions. Extension setup, queue sealing
and final display remain at their existing boundaries. Game and camera
preview returned EV 1.5, camera weight zero retained EV 1 and two views
in one family returned 1 and 0. Deletion restored EV 0. The Vulkan
BaseColor fixture now uses a real unbound actor. Stationary submissions
produced 0/1/1/0 passes and restored identical bytes. The focused
rerun confirmed a stable shader map and no pending compilation on each
submission. See Stage 3 for the editor walkthrough.
The current camera API only constructs perspective projections. Evaluation
uses ViewLocation independently of projection.

### Stage 0 findings

- In `Engine.cpp`, `GetWorldCamera` prefers the local controller's view
  target and falls back to a level primary camera. Both use
  `SetCameraViewOptions`. Game viewport fallback has the main world and
  viewport history ID. Standalone `BuildWorldSceneView` has the supplied
  world and no persistent ID. A family scene alone cannot identify all cases.
- `FViewportClient::CalcSceneViewFamily` supplies the viewport ID and
  copies client settings **after** calculating camera options. The Level
  Editor free view uses the editor world and transform. Copying an actor
  pose leaves it a free view. Camera preview has its own auxiliary viewport,
  uses the selected component's world and resets history on selection change.
  Material preview uses an isolated preview scene and rebuilds explicit
  pinned nodes. Thumbnails, environment captures and direct offscreen
  views can have neither world nor persistent state.
- Compose in the `FSceneView` constructor after moving view parameters,
  before extension setup. Pass borrowed world and camera context only
  through init options on game-thread paths. Keep matrix-only queries
  and direct render-thread construction free of object lookups (see
  `WaterRenderingTestSupport.h`). Preserve explicit nodes separately.
  `BeginRenderingViewFamily` runs extensions and world updates before
  `SealForRenderQueue` resolves proxies. Do not compose again there.
- `DLevel::FinishActorPublication` and incremental activation reach
  `AActor::IncrementalRegisterComponents` with membership and world
  checked before root registration. Use a dedicated box after superclass
  registration, validate ownership for direct registration and remember
  the weak registering world. Remove before superclass unregistration
  even if detached. On failed activation unwind through component
  unregistration. Streaming removal calls `UnregisterAllComponents`.
  Transaction restore unregisters absent actors but can retain a registered
  root on reconstruction, so refresh keys after transform restoration.
  Normal duplication regenerates ActorGuid. Load fills missing keys only.
- `Archive.cpp` handles nested struct, array and object properties.
  Camera settings contain an ordered reflected array with strong material
  references. `PropertyView.cpp` traverses elements and supports tail resize
  and object selection. Reordering and effective-domain filtering need
  dedicated editing. The API updates by identity but authored arrays can
  contain repeats. Engine and Sandbox source search found explicit repeated
  chain tests and six separate inspection assets. Preserve those direct
  submissions. For pre-flag materials default missing blendability to false
  on legacy load, including recook, and true on new graphs. Preserve array
  order and references. Test old packages with repeated instances before
  enabling grouping. Binary package contents were not exhaustively audited.

### Stage 0 evidence

Windows MSVC `Win64-Debug-DurinEditor`, Vulkan. `MaterialRenderingVulkanTests`
and `MaterialSceneTexturesVulkanTests` passed on the base revision.
`MaterialSceneVulkanTests.DefaultProxyFollowsQualityWithoutRetargetingPinnedPreview`
lost its borrowed proxy across GC and crashed. Retaining the source in the
fixture fixed the lifetime error. The expired-owner case still checks
invalidation. Both changed targets passed in full after edits.

- `InspectionGraphsReadOneDeferredViewIndependently` uses the 64x64
  deferred plane at the origin, EV 0, bloom, FXAA and AO off. BaseColor
  off/on/off produced 0/1/0 production material passes, different enabled
  pixels and byte-identical restored output. Six independent inspection
  draws still leave production color unchanged.
- `PostProcessFadeSourcesPreserveCameraOrder` finishes parent compilation
  before creating two dynamic instances. The graph adds Amount times Tint
  to linear Input0 RGB. Zero defaults are neutral. Unit amounts and red
  then green at 0.25 and 0.5 currently produce two ordered proxies.
  Stage 4 should yield Amount 0.625 and Tint (0.125, 0.5, 0). For linear
  input (0.125, 0.25, 0.5), expect (0.203125, 0.5625, 0.5) before display.
  The track verifies this delta against sampled input.

## Goal

An artist places a Post Process Volume in the Level Editor, enables
**Infinite Extent (Unbound)**, assigns a PostProcess material and sees
the result in the ordinary lit viewport without starting play. Turning
off Unbound and moving the camera through a box fades a parameterized
instance smoothly. Camera preview and the running game agree at the same
location with the same camera settings. Disabling or deleting the last
volume restores the previous view on the next submission.

Deliver volume placement, overlap, material blending and the existing
manual exposure control. Keep the existing renderer's bloom, FXAA and
resolution switches under their current owners. Full UE color grading,
auto exposure, arbitrary BSP brushes, a generic volume hierarchy,
reflection captures, gameplay overlap events and visualization menus
are outside this delivery.

## Reference and ownership

Reference source is the local promoted UE 5.8.0 build
(`++UE5+Release-5.8`, CL 53629095). Paths below are relative to UE
`Engine/Source/`. Recheck these functions when changing semantics.

| UE source and behavior | Durin integration |
| --- | --- |
| `Runtime/Engine/Classes/Interfaces/Interface_PostProcessVolume.h` defines the property snapshot and distance query | Engine owns `FPostProcessVolumeProperties` and `IInterface_PostProcessVolume` |
| `Runtime/Engine/Classes/Engine/PostProcessVolume.h` and `Private/PostProcessVolume.cpp` under Runtime/Engine define the actor, defaults and registration lifetime | `APostProcessVolume` owns settings and a non-colliding `DBoxComponent` root. Use the existing [actor lifecycle](../../../Runtime/World/LevelSystem.md) |
| `Runtime/Engine/Private/World.cpp` implements `PostProcessVolumeLess`, insertion, removal, `DoPostProcessVolume` and `AddPostProcessingSettings` | `DWorld` owns a sorted weak registry and applies contributions on the game thread |
| `Runtime/Engine/Private/SceneView.cpp`, `Runtime/Engine/Private/LocalPlayer.cpp` and `Editor/UnrealEd/Private/EditorViewportClient.cpp` finalize world settings before camera overrides | Share one Engine path across `Engine.cpp`, `LevelEditorViewportClient.cpp` and `CameraPreviewViewportClient.cpp` |
| `Runtime/Engine/Private/Materials/Material.cpp` and `MaterialInstance.cpp` implement `OverrideBlendableSettings` and `FindExistingBlendablePostProcessNode` | Extend existing `PostProcessSettings.cpp` and `DMaterialInstanceDynamic` support. Keep the [material submission contract](../../../Runtime/Rendering/Materials/MaterialSceneInputs.md#per-view-slot-and-preview) |
| UE brush bounds, persistent volume GUID and reusable view-state MIDs | Use an analytic oriented box, persisted actor GUID and Engine-owned per-view dynamic material instances (MIDs). RenderCore keeps its opaque view-state identity |

## Selected contracts

### Actor and world

- Expose `Settings`, `Priority = 0`, `BlendRadius = 100` world units,
  `BlendWeight = 1`, `bEnabled = true` and `bUnbound = false`. Use the UE
  display label for Unbound. Forward `AddOrUpdateBlendable` and
  `RemoveBlendable` to the same settings API as `DCameraComponent`.
- Provide `GetProperties() const` with `bIsEnabled`, `bIsUnbound`,
  `Priority`, `BlendRadius`, `BlendWeight`, borrowed `Settings`, `Size`
  and `VolumeGuid`. Consume the settings pointer synchronously. Provide
  `EncompassesPoint(Point, SphereRadius, OutDistanceToPoint)` with an
  optional distance result. Use Durin vector and scalar precision.
- Use `DWorld::AddPostProcessVolume`, `RemovePostProcessVolume` and
  `AddPostProcessingSettings(ViewLocation, SceneView)`. One registration
  per live owner. Resolve weak object identity before dispatching to the
  interface. Keep entries local to the owning world. Avoid per-view actor
  scans, render-thread object access and global registries.
- Sort by ascending priority, then unbound first, then descending world
  axis-aligned bounds volume, then ascending GUID. Cache the size at
  insertion as UE does. Reinsert on priority or unbound edits and editor
  bounds changes, including undo. Runtime motion changes distance immediately
  and retains its tie order until reinsertion. A high priority contribution
  applies later. Unrelated material effects can coexist.
- For a bounded box rotate the world point into the box axes relative to
  its center. Multiply local half extents by absolute world scale. The
  length of the positive components of `abs(point) - extents` is the
  exterior distance in world units. Inside and boundary return zero.
  Compare against the query sphere radius for intersection. Use radius
  zero for view weighting. No physics body, trace, blocking or overlap
  event is required. Reject invalid bounded transforms and non-finite
  inputs safely. Unbound evaluation skips geometry entirely.
- Skip disabled entries. Clamp finite weight to [0, 1] and radius to
  nonnegative. Reject failed distance queries and distances beyond the
  radius. For radius at least 1 multiply weight by `1 - distance / radius`.
  Preserve UE 5.8's sub-unit rule: a radius in [0, 1) applies full local
  weight through that radius. A zero radius therefore has a hard boundary.
  Only positive results call `OverridePostProcessSettings`.

### View and material semantics

- Start from the configured view defaults for every submission. Apply
  volumes in world order, camera overrides with `PostProcessBlendWeight`
  (default 1), then explicit editor or view overrides. Preserve existing
  extension ordering and resolve proxies once before enqueue. A camera
  weight of zero suppresses camera overrides only.
- Introduce `bOverride_ExposureEV` and `ExposureEV` in the shared settings
  as a first continuous field. Use sequential interpolation from the
  current EV at the effective weight. Preserve Durin's existing manual EV
  convention and final clamp. This is a Durin field mapping, without UE
  eye adaptation. Default overrides are off on existing assets.
- Material contribution weight is the clamped source weight times the
  clamped entry weight. Keep volume priority separate from material
  `BlendablePriority` and `BlendableLocation`. Continue to use the existing
  renderer's chain sorting, supported locations and replacement selection.
- Match blendable nodes by base material identity, effective location and
  material priority. For a partially weighted first instance start with
  the base's neutral scalar and vector defaults. For a full first instance
  copy its effective values. Interpolate each subsequent matching instance
  into the accumulated values in source order. Keep the first node's
  position. Repeated bare base contributions do not add another pass.
  A bare graph with no neutral parameters can still produce its full
  effect at any positive weight. Explain this in the editor guide.
- Honor `bIsBlendable` (UE default true). Opted-out entries remain
  separate draws at positive weight. Preserve the first contributing
  parent's texture and static choices within a merged group. Never
  interpolate texture handles, static switches or final scene pixels.
  Use instance parameter updates and the existing material draw. Keep
  explicitly submitted independent inspection draws outside grouping.
- Persist authored actors, references and settings only. Keep evaluated
  values, MIDs, registries and proxy IDs transient. Use the existing
  dynamic parameter batch API. Each view owns its own mutable state.
  Never mutate a source asset or share mutable work across concurrent
  views. Preserve pinned quality and feature level and the existing
  direct preview path when there is no persistent view state.

## Implementation Stages

Follow the [build](../../../Agents/BuildAndRun.md) and [test](../../../Agents/Testing.md)
workflows throughout. Each stage depends on the preceding stage. Record
revision, selections, observations and remaining differences in Current
Status. Use the [workspace module map](../../../Workspace/CodeModules.md) and
search every workspace project's sources and tests when changing shared
interfaces. Keep a working scene and reusable assertions across stages.

### Stage 0: Freeze reference cases and migration boundaries

- [x] Trace actual game, free viewport, controlled camera, camera preview,
  asset preview and direct offscreen construction through submission. Record
  the world and view-state lifetime available at each call site. Identify
  the single game-thread point where world and camera settings can be
  applied without carrying object pointers into the queued view family.
- [x] Map actor activation, incremental level registration, removal and
  editor transactions. Verify that a dedicated box root can register its
  owning actor via `OnRegister` and `OnUnregister`. If actor identity or
  world ownership is incomplete there, use the existing fully registered
  actor boundary. Record the chosen hook and rollback path before Stage 1.
- [x] Inventory repeated material tests and assets. Capture existing camera
  order, material preview, pass count and empty-view output. Separate
  intentional independent draws from blendable instances. Specify the
  migration for older packages containing repeated references before
  adopting UE's default grouping. Check how nested settings, arrays and
  material object references serialize and appear in Details.
- [x] Establish a deterministic lit scene with a fixed exposure and camera.
  Use `/Engine/BufferVisualization/M_PP_BaseColor` for the binary smoke
  check. Prepare a separate test graph with neutral scalar and vector
  defaults, two instances and a known linear input for fade measurements.
  Identify the owning native test targets and record a passing baseline
  or isolate pre-existing failures. No renderer behavior changes yet.

### Stage 1: Register volume actors and evaluate world contributions

- [x] Add the Engine interface, snapshot, actor, non-blocking box root and
  world registry from the selected contracts. Follow existing actor
  construction and reflected subobject conventions. Use the actor GUID
  when valid and ensure independent duplicates get unique persisted keys.
  Exclude templates, unregistered actors and preview copies in other worlds.
- [x] Implement ordered insertion, duplicate suppression, safe stale-entry
  removal and explicit refresh on sort-key changes. Pair registration with
  teardown during destruction, streamed level removal, play-world cloning
  and world replacement. Keep an empty world allocation-free on evaluation.
- [x] Implement distance and effective weight once in Engine. Exercise the
  real world API with a recording contribution sink or observable view
  state. Test disabled and invalid inputs, box interiors, faces, corners,
  rotation, nonuniform and negative scale, teleport and unbound behavior.
- [x] Prove distances 0, 25, 100 and 101 at radius 100 and weight 0.8
  yield 0.8, 0.6, 0 and 0. Cover radii 0, 0.5 and 1, equal-priority
  size and GUID ties, opposite registration orders, re-registration,
  removal during lifecycle transitions and two simultaneous worlds.
  Registration must work before BeginPlay with no renderer or physics step.

### Stage 2: Compose world and camera settings once per view

- [x] Implement the equivalents of `FSceneView::StartFinalPostprocessSettings`,
  `OverridePostProcessSettings` and `EndFinalPostprocessSettings`. Move the
  constructor's camera-only override into the shared ordering. Preserve
  existing explicit view nodes without copying the previous frame's
  accumulated list. Keep lookup context game-thread-only.
- [x] Route the [game and editor viewports](../../../Runtime/Rendering/Pipeline/ViewportRendering.md)
  through the same composition path. Use the actual view origin for
  perspective and orthographic views. Use each preview's own world.
  Keep asset studios, thumbnails, isolated diagnostics and explicit
  scene-less test views independent of the edited level.
- [x] Add the camera weight and manual EV override. Apply the same settings
  API to both sources. Verify world EV 0 to 2 at 0.5 followed by camera
  EV 3 at 0.25 yields 1.5. Vary camera weight without suppressing volumes.
  Verify view extensions, proxy resolution and final display run once.
- [x] With an unbound actor created by a fixture, verify a single full-weight
  BaseColor pass, identical settings at equal origins, two different views
  in one family and exact baseline restoration after disable or removal.
  Check stationary resubmission for duplicate nodes and stale compile
  demand. At this point material fades still use positive-weight admission.

### Stage 3: Make volumes editable and visible in the Level Editor

- [x] Register Post Process Volume in the Level Editor's existing placement
  workflow. Support selection, transform, duplication, deletion, component
  reconstruction and undo/redo. Draw oriented bounds and blend falloff
  using editor-only primitives. Keep the unbound actor selectable without
  drawing an infinite box or affecting scene depth.
- [x] Expose the volume controls, exposure override and Post Process
  Materials through [Level Editor Details](../../../Editor/Architecture/LevelEditing/LevelEditorDetails.md).
  Share weighted-entry editing with camera settings. Support add, remove,
  reorder, reset, weight editing, material and instance selection, clearing
  and missing references. Filter by effective PostProcess domain and
  diagnose invalid assignments after load or asset changes.
- [x] Use property notifications and transactions for sort refresh, redraw,
  compile completion and reference changes. Show radius and bounds as
  inactive when unbound, retaining authored values. Exercise multi-select
  and mixed values. Avoid writing evaluated settings back to the level.
- [x] Record the BaseColor walkthrough and automated editor coverage.
  The user waived the remaining visual checks.

### Stage 4: Blend material instances across overlapping sources

- [x] Add the material blendability flag to authoring, effective properties,
  duplication, migration, serialization and cooked metadata. Default to UE
  behavior for new graphs. Carry out the Stage 0 migration for intentional
  repeats and verify independent draws still work. Avoid shader permutations
  for scheduling-only metadata.
- [x] Implement shared node matching and ordered scalar/vector accumulation.
  Resolve inherited parameter values by full parameter identity. A dynamic
  source cannot parent another Durin MID. Use its compatible non-dynamic
  parent and snapshot effective overrides, including initial texture
  bindings. Reject incompatible programs safely and document the fallback.
- [x] Use strong game-thread ownership for reusable per-view MIDs. A
  `FSceneViewStateId` alone does not retain an object. Bound reuse to live
  views and compatible source generations. Reset neutral values each frame,
  clear disappeared overrides and publish changed values through one
  `ApplyDynamicParameterUpdates` batch per result. Handle view destruction,
  world switches, hot reload, pending shaders and queued draws without
  retaining old owners. Keep Engine material objects out of RenderCore.
- [x] Demonstrate the neutral value 0 reaches 0.25 with source 1 at weight
  0.25 and then 0.625 with a second instance at 1 and weight 0.5. Repeat
  with distinct vectors, inherited defaults, camera overrides, nested
  weight multiplication and reversed source priorities. Verify one pass
  for matching blendables and two for opted-out instances. Confirm a raw
  BaseColor graph does not gain an artificial opacity fade.
- [x] Sweep from inside to outside the radius and compare pre-display
  RGBA16F samples to the analytic fixture within 0.002 per normalized
  channel. Test two cameras in one frame, pause, re-entry and view
  retirement. Verify zero weight removes the node, alpha follows the
  existing pass contract and no extra full-screen blend pass is added.

### Stage 5: Qualify persistence, cooking and lifecycle

- [x] Round-trip a level with two volumes, shared and distinct material
  instances, a camera and disabled overrides. Verify stable sort keys,
  settings, transform and references on load. Check an older level and
  camera without volume fields. Verify duplicate GUID handling and that
  temporary instances never enter packages or undo records.
- [x] Cook from the map's reachable references without explicitly rooting
  the test materials. Check cold and warm results, replay in a cooked
  development game without editor data or runtime shader compilation and
  compare the same camera track with editor readbacks. Verify unused
  inspection assets remain optional.
- [x] Exercise streamed activation and removal, actor replacement, preview
  shutdown, GC, material recompilation, missing assets and play restart
  while prior views are queued. Count live registrations and MID owners
  after retirement. Require stable counts on repeated cycles, one
  geometry submission per view and no additional passes in empty worlds.
- [x] Cover affected Engine world, camera, material, serialization and
  rendering tests, editor placement and property tests, cook and game
  replay, plus discovered Sandbox consumers. Use a broad build if shared
  World or SceneView header changes prevent bounded consumer coverage.
  Record host, backend and any platform gaps. Apply the
  [result reuse policy](../../../Agents/Testing.md#choose-execution).

### Stage 6: Publish the workflow and hand off

- [x] Record the neutral-parent overlap track, no-volume and camera-only
  controls, settings, package paths, samples, pass counts and artifacts.
  The user waived repeating this workflow in the editor.
- [x] Publish world ownership, sorting, bounds, migration and authoring
  rules in the owning runtime and editor documentation. Explain why a
  constant effect can switch abruptly and how to author a neutral parent.
  Document supported fields and the remaining differences from UE.
- [x] Confirm the six independent inspection passes still see fixed
  pre-display inputs and never modify production color. Give Buffer
  Visualization the tested view composition order and diagnostic bypass
  cases. Leave its registry and UI to its own plan.
- [x] Record final validation evidence and the visual acceptance waiver
  in Current Status and follow the
  [plan lifecycle](../../AGENTS.md#status-maintenance).

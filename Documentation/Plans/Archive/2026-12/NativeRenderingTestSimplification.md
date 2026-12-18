# Native Rendering Test Simplification Plan

Summary: Simplify C++ rendering test fixtures by sharing stable services, keeping mutable state local and removing redundant lifecycle checks.

Last reviewed: 2026-12-19

Status: Archived
Completed: 2026-12-18

## Current Status

All stages and final acceptance complete. Execution order was
**0 → 1 → 2 → 7 → 3 → 4 → 5 → 6**.

Baseline at `2a060576d`, Win64-Debug-DurinEditor, RTX 3090, ordinary order.
The earlier `bf2cca285` object was unavailable here. All 12 targets passed
without skips. Counts below are from CTest output, counting RenderingThread
starts and Vulkan device initializations in each target process.

| Target | Cases | Starts | Devices |
| --- | ---: | ---: | ---: |
| RendererSceneContractTests | 185 | 80 | 0 |
| RendererRDGAllocatorTests | 8 | 8 | 0 |
| MaterialRuntimeTests | 108 | 81 | 0 |
| VolumetricCloudSceneContractTests | 7 | 3 | 0 |
| RHIInitializationTests | 10 | 0 | 0 |
| VulkanRHIIntegrationTests | 124 | 3 | 66 |
| EditorGridVulkanTests | 7 | 1 | 1 |
| MaterialRenderingVulkanTests | 10 | 4 | 4 |
| MeshPSOPrecacheVulkanTests | 7 | 2 | 2 |
| WaterSurfaceRenderingVulkanTests | 4 | 1 | 1 |
| SceneImportVulkanTests | 2 | 1 | 1 |
| ThumbnailVulkanTests | 25 | 1 | 1 |

Source inventory and exceptions

- The 38 scene scopes include eight compiled separately by
  `RendererRDGAllocatorTests`. Mesh pass has seven and GPUScene creates
  one per fixture instance. Material instances have five direct sites plus
  helper-owned queues. Clouds have three. Keep the stopped admission death
  test independent. GPUScene restores its changed frame inside the command.
- Vulkan integration has 40 suites and 14 explicit local device sites.
  Preserve inline/threaded comparisons, custom validation and descriptor
  settings, same-family queues, cold pipeline and descriptor caches, window
  lifetime and explicit multi-frame submission, retirement and readback tests.
- Renderer shutdown clears registrations, PSO validation and renderer-owned
  resources. There is no general per-case cache reset. Keep the component
  PSO stale-request shutdown observable. Pilot `FMaterialAnimationVulkanTests`
  separately before sharing other renderer state.
- Engine owns ordinary consumers and Vulkan qualification for creation,
  queues, reload, shadow, GBuffer, HDR, materials, static meshes and clouds.
  RoadWeaver uses the environment in `RoadViewportQualificationTests`.
  Sandbox has no callers. Separate presets cover Metal headless, sky,
  cooked scenes and scene qualification, plus Windows cooked water and
  material game draws. No active external filters reference the admission
  case or the default statistics snapshot.

Stages 1, 2 and 7 on top of `2a060576d` (same preset and GPU)

- The render thread joins before device exit. RHI exit resets the pipeline
  after shader release callbacks and checks module unload. The callbacks
  release shader references without consuming the active pipeline. Retain
  the GPU drain and restore the frame counter before window destruction.
  Nested initialization still checks the original device and execution mode.
- Suite ownership keeps `FStoppedRenderQueueTests.ComponentPublicationRequiresCommandAdmission`
  independent of the live queue. Other CPU filters are unchanged. Scene
  release must finish before borrowed mesh data expires. Shuffling exposed
  a stale immediate-list context after GPUScene and published mounts in
  material tests. Detach the pipeline before destroying the recording
  context and restore case-owned mounts.
- Starts fell from 80 to 2 for scene contracts, 8 to 1 for RDG, 81 to 52
  for material runtime and 3 to 1 for clouds. None opened a device.
  Only `ViewStatisticsDefaultToAnEmptyBoundedSummary` was removed (185 to
  184 scene cases). It copied field initializers. `ViewStatisticsPreserveStableMetricSemantics`
  checks populated counters and routes. Visibility, LOD, async scheduling
  and empty proxy collection behavior remain covered.
- Ordinary and shuffled (42137) runs passed 525 cases across 22 targets
  in each order with no skips. Reused unaffected results after focused fixes.
  The 12 targets above retained device counts, including 124 Vulkan cases
  across 40 suites. Additional ordinary consumers and passing case counts
  were StaticMeshRenderPreparationVulkanTests (14), TextureCookIntegrationTests
  (4), VolumetricCloudSceneVulkanTests, SkyBoxVulkanIntegrationTests and
  RendererResourceReloadVulkanTests (2 each), plus GPUSceneVulkanTests,
  MaterialSceneTexturesVulkanTests, PostProcessVulkanTests, WaterZoneVulkanTests
  and VolumetricCloudVulkanTests (1 each).
- Isolated checks passed for stopped admission, directional shadow candidates,
  spline updates, GPUScene graph uniforms, material override round-trip and
  nested device rejection. All 11 listed Windows editor qualification consumers
  compiled only. Metal and cooked game presets remain unverified.

Stage 3 on top of `529a09b09` (same preset and GPU)

- `VulkanRHIIntegrationTests` passed all 124 cases in ordinary and shuffled
  order (42137), with no skips. The case names matched the baseline.
  Suites fell from 40 to 33. Device starts fell from 66 to 64 (28 to 26
  inline, 38 threaded). The same four expected negative-path errors appeared.
  All 13 cases selected for isolated execution also passed.
- `FInlineVulkanMemoryTest` shares one device for allocation classes,
  transfer arenas and logical submissions. Every case drains its frame
  before checking retirement and live arena bytes. Uniform overflow keeps
  a cold device for exact allocation counts. Pipeline cache, multi-mode
  comparisons and windowed fixtures keep their original boundaries.
- Descriptor reuse and dual-use texture cases now use `FVulkanValidationTests`
  with fresh validated devices. Timing pools and same-family queue selection
  moved to `FVulkanDiagnosticsIntegrationTests`, and the threaded factory
  case to `FVulkanResourceIntegrationTests`. Ten cases changed suite prefixes.
  No active callers of the retired filters were found.

Stage 4 on top of `9eaf950c9` (same preset and GPU)

- The two `FMaterialAnimationVulkanTests` cases passed two ordinary and
  two shuffled iterations including reversed order. Pixel changes, cached
  draw reuse and warm PSO creation counts held with one renderer per suite.
- Like EditorGrid, `FVulkanRenderingTest` now flushes case work and retains
  the lazy renderer. This covers all four material suites, mesh and component
  PSO precaching, static mesh preparation, water, scene import and thumbnails.
  Device-only cases do not start a renderer. The component stale-request
  test still shuts it down explicitly. Cold shader publication releases it
  before dropping device resources across all shader maps.
- Shuffle exposed disabled forward, hybrid and hit-proxy settings after the
  feature-level test. Its existing cleanup now restores the saved settings.
  The hit-proxy test uses `FReleaseMesh` so early returns release resources
  after scene destruction. An injected failure after adding both proxies
  left the next hidden-mesh test runnable. The probe was removed.
- Ordinary and repeated shuffled execution (42137 and 42138) passed all 62
  cases per order with no skips, leaked view states or registration errors.
  Counts were material rendering 10, mesh PSO 7, static mesh preparation 14,
  water 4, import 2 and thumbnails 25. Each order retained 13 device starts.
  The expected invalid geometry diagnostic remained. Reused the other five
  targets after the static mesh fix. Eleven isolated cases passed across
  static meshes, component PSOs, material animation and thumbnails.
  No new cache reset was needed.

Stage 5 on top of `7c84a9cde` (same preset and GPU)

- Public draw conformance and dual-use texture validation now use
  `RunVulkanTestFrame`. Five transition and texture cases also drop local
  references on callback return and rely on the helper's GPU drain and
  resource flush. Kept replay waits before state checks, explicit submission
  and retirement tests, and the inline native compute frame whose mapped
  readback and raw Vulkan destruction follow GPU completion.
- EditorGrid creates each capture target in the first preparation frame,
  retains it across retries and waits for each attempt before consuming
  pixels. Only draw-count checks wait for the recorded draw count.
- Scene destruction precedes mesh release on the render queue. The spline
  case uses `FReleaseMesh` even on early return. Water grid release and
  startup renderer shutdown already flush queued scene destruction. Package
  reload keeps one flush after garbage collection.
- Normal and shuffled (42137) runs each passed 150 cases with zero skips
  and 71 device starts. Vulkan RHI integration ran 124, static mesh 14,
  EditorGrid 7, water 4 and package reload 1. Frame progression, readbacks,
  submission and retirement checks passed. Both orders logged the same
  five expected negative-test errors and no assertions or unfinished work.
  Seven Vulkan cases and the EditorGrid capture case passed in isolation.

Stage 6 on top of `b84d9af61` (same preset and GPU)

- Thumbnail cases guard the previous engine and track frame admission
  separately. Preview paths are validated before opening a frame. Teardown
  checks unloading for newly resident preview packages and always reaches
  the base render flush on assertion failure.
- Shader reload and cold generation need independent observations. Keep
  preview resources case-local and shut down only defaults initialized by
  the case. Explicit fixture GC passes fell from five to two. One collects
  retired renderers after compilation and the other follows default material
  release. Renderer lifetime checks inside individual tests remain intact.
- A temporary setup failure cleared the engine pointer after frame admission.
  Only the injected case failed. In the same process, the editor reopening
  case verified the previous non-null engine had been restored and passed.
  Removed the probe before final testing.
- `ThumbnailVulkanTests` passed all 25 cases in normal order and both
  shuffled iterations (42137, 42138). Each iteration started one render
  thread and one device with no skips or errors. Five isolated cases passed
  covering cold and warm generation, unloaded package browsing, scene
  lifetime, manager shutdown and editor reopening.

Stage 6 acceptance at `c701f1a07`

- Reused the results above for `529a09b09`, `9eaf950c9`, `7c84a9cde`
  and `b84d9af61` outside the targets retested by subsequent stages.
  Stage 6 changed only the thumbnail test translation unit and docs.
  Windows editor qualification coverage remains compile-only where noted.
  Metal and cooked game presets remain unverified.
- Ordinary tests delegate queue, device and renderer lifetimes to fixtures.
  No fixture variants or device starts were added overall. The only case
  removed was the redundant statistics snapshot. No failures became skips.

### Follow-up cleanup

From `8d8775805` through `b993c1419`, the remaining work focused on
service ownership and isolation between cases.

- `FEngineTestEnvironment` restores the previous `GEngine` and shuts down
  only the default materials it initialized. `FRenderSceneHarness` releases
  the scene, waits for rendering and collects garbage while its engine is
  still alive. Its destructor replaced 41 explicit shutdown calls.
- `FRenderingThreadEnvironment` owns the target's queue and flushes it
  after each case. Material tests use plain `TEST` cases. The preview
  harness and `ReadMaterialProxy` reuse the queue. Explicit waits remain
  where commands borrow local data or tests check ordering. Mixed targets
  keep suite ownership so stopped-queue cases can run.
- Material compilation, editing and qualification targets share
  `FMaterialCompileTestEnvironments`. The compiler registers once and
  drains before queue shutdown. Material cook cases share the renderer
  and queue while releasing cooked package references between runs.
  Four static mesh targets use shared task, asset, compiler and queue
  environments. Sixteen targets use `FAssetForgeBuiltinsEnvironment`.
- Cached thumbnail assets restore their mount in a fresh registry, covered
  by `CachedAssetsResolveInFreshMountRegistry`. The audit fixture drains
  mount notifications before measuring publication by the audit.
- Shuffle seed `42143` exposed a scene import dependency. The provider
  shutdown test left `AssetForgeBuiltins` in `StoppedMapped`, so a later
  glTF import could not load it again in that process. The shutdown
  assertions now run in a child process. The module manager is unchanged.

### Final regression

On `Win64-Debug-DurinEditor`, **44 targets passed all 1,803 cases with
zero skips**. The ordinary run at `cb54acd3a` covered 27 targets without
device initialization (1,595 cases) and 17 Vulkan targets (208 cases).
Only `SceneImportTests` changed at `b993c1419`. The total uses the 43
unchanged results and the fresh 48-case ordinary run. The failing pair
in shutdown-first order and all 48 cases shuffled with seed `42143`
also passed after the fix.

| Ordinary run metric | Baseline at `2a060576d` | Final |
| --- | ---: | ---: |
| RendererSceneContractTests thread starts | 80 | 2 |
| RendererRDGAllocatorTests thread starts | 8 | 1 |
| MaterialRuntimeTests thread starts | 81 | 1 |
| VolumetricCloudSceneContractTests thread starts | 3 | 1 |
| VulkanRHIIntegrationTests device initializations | 66 | 64 |

Additional isolation checks passed separately from the total above.
Five material targets ran 328 cases twice with seeds `42137` and `42138`
at `9a952bf69`. All six cook cases passed with both seeds at `59a617243`.
At `cb54acd3a`, three audit targets passed 119 cases in ordinary and
shuffled order (seed `42137`), and 13 audit cases passed 100 shuffled
iterations. Metal and cooked game presets remain unverified.

## Goal

Keep scheduler, render queue, device and renderer ownership out of ordinary
test bodies. Share each service for the longest scope compatible with its
configuration and isolation requirements. Cases own scenes, resources,
requests, callbacks and changes to globals.

Limit changes to native tests, test support and their authoring guidance.
Preserve production behavior, inline and threaded coverage, window lifetime,
GPU completion, and tests of actual startup, shutdown and failure behavior.
Keep local RAII when a case changes configurations or observes shutdown.
Avoid a fixture registry, ownership negotiation, new configuration matrices
and general cleanup stacks. Reject a migration that only moves a few lines
into an equally specialized abstraction.

Use the [build workflow](../../../Agents/BuildAndRun.md) and
[test workflow](../../../Agents/Testing.md) for target selection and result reuse.
For each change to shared state, run affected ordinary targets in one process
per target in normal and shuffled order. Record the seed and verify case
counts, skips and relevant log output. Exercise affected cases individually
when setup might depend on a preceding case. Keep logs under `Build/`.

## Implementation Stages

### Stage 0: Establish ownership and coverage

- [x] Confirm the baseline revision and identify affected targets, current
  suite filters and callers of shared headers across workspace projects.
  Distinguish ordinary, qualification and platform-specific consumers.
- [x] Classify cases that require a stopped queue, a cold device, custom
  validation, explicit frame control or an observable renderer shutdown.
  Check whether the CPU scene cases can tolerate a live queue and whether
  renderer caches have a supported reset boundary. Record exceptions here.
- [x] Capture comparable thread starts and device initializations from the
  affected targets. Use existing evidence where inputs match. Record source
  counts separately from observed runtime counts.

### Stage 1: Remove redundant lifecycle checks

Depends on Stage 0. Keep one owner for each teardown action.

- [x] Compare `NativeRenderingEnvironment.h` with `ShutdownRenderingThread`
  and `RHIExit`. Remove duplicate checks and pipeline resets only where the
  production path guarantees the same state at the required point. Check
  release callbacks that run before the pipeline reset.
- [x] Review the extra frame snapshot in `EditorGridVulkanTests`, per-case
  module unload assertions and the sole test-only use of `IsCurrent()`.
  Preserve rejection of a nested device, restoration of host settings and
  the order of render thread join, device exit and window destruction.
- [x] Verify `RHIInitializationTests`, `VulkanRHIIntegrationTests` and
  `EditorGridVulkanTests` plus affected shared-header consumers. Confirm
  early returns still leave the original owner usable.

### Stage 2: Share CPU rendering threads

Depends on Stage 0. Remove repeated thread creation where cases only need
command admission.

- [x] Start with `RendererSceneContractTests`. Its target already owns a
  scheduler. Review the 38 local thread scopes in the scene source, seven
  in `MeshPassProcessorTests.cpp` and one in `GPUSceneTests.cpp`.
  Prefer one target owner when compatible, otherwise use suite ownership.
- [x] Preserve the stopped-queue precondition of
  `ComponentPublicationRequiresCommandAdmission` if retained. Check death
  tests, frame counters and pending commands before widening ownership.
  Apply the same review to material instances and cloud scene contracts.
- [x] Verify fewer thread starts, completion of work before case-owned data
  expires, no additional device requirement and no order-dependent failures.

### Stage 3: Reduce Vulkan fixture variants

Depends on Stage 1. Keep sharing visible without proliferating suite names.

- [x] Audit `TVulkanRHITest`, `FVulkanIntegrationTest`,
  `TFreshVulkanRHITest` and viewport fixtures. Collapse single-case types
  that only hide one constructor when a local scope is simpler. Retain
  meaningful validation, queue, window and cold-cache boundaries.
- [x] Keep multi-mode comparisons together. Preserve existing case filters
  where practical and migrate active callers of renamed suites.
- [x] Verify `VulkanRHIIntegrationTests` in both orders. Compare suite and
  device counts with Stage 0. Explain any increase and confirm the same
  execution modes and cache assertions still run.

### Stage 4: Share the renderer where safe

Depends on Stages 1 and 3. Establish whether ordinary suites can retain a
renderer for the device lifetime.

- [x] Pilot one multi-case material rendering suite. Keep scene teardown
  and command completion per case. Check registrations, default materials,
  PSO requests and cached draw state before extending the change.
- [x] Compare with `EditorGridVulkanTests`. Extend successful sharing to
  compatible mesh, water, import and thumbnail suites. Keep explicit
  renderer shutdown for the component PSO test that observes stale requests.
  Retain lazy renderer creation for device-only cases.
- [x] Verify representative pixel outputs, cache behavior and shutdown
  assertions under normal, shuffled and repeated execution. Record which
  suites share a renderer. If sharing requires new cache-reset machinery,
  keep case-local ownership for those suites and document the reason.

### Stage 5: Remove redundant frame and synchronization work

Depends on Stage 4. Review synchronization against the chosen lifetimes.

- [x] Trace each candidate flush to the producer, consumer and last use of
  captured data. Delete waits already covered by an equivalent boundary.
  Distinguish command admission, CPU replay, GPU completion and retirement.
- [x] Reuse `RunVulkanTestFrame` for compatible single-frame cases.
  Preserve explicit multi-frame tests, inline rendering-thread identity
  and cleanup on failure. Keep GPU drains unless equivalent completion
  and reclamation are demonstrated.
- [x] Verify frame progression, readbacks, submission ordering and retirement
  in affected targets. Check for assertion failures or unfinished work
  when the next case starts on the same device.

### Stage 6: Simplify thumbnail and editor cleanup

Depends on Stages 4 and 5. Ensure required cleanup survives partial setup.

- [x] In `ThumbnailVulkanTests`, remove cleanup paths where a global pointer
  check or fatal assertion can bypass ending an opened frame, restoring
  `GEngine` or releasing acquired resources. Restore only acquired state.
- [x] Audit default materials, preview assets and repeated GC passes.
  Share immutable resources only when unloading, cold generation and
  renderer destruction remain observable. Preserve asset compilation and
  render command completion before their dependencies disappear.
- [x] Verify thumbnail cold and warm paths, package unloading, preview
  cleanup and editor reopening. Exercise a controlled partial setup failure
  and confirm a subsequent case starts cleanly. Remove temporary fault injection.

### Stage 7: Remove low-value contract tests

Depends on Stage 0. Review candidate deletions alongside Stage 2.

- [x] Start with `ViewStatisticsDefaultToAnEmptyBoundedSummary` and adjacent
  default-value tests in `RendererSceneContractTests.cpp`. Remove mechanical
  field snapshots and tests specific to deleted fixture internals.
- [x] Preserve user-visible defaults, safety-sensitive scheduling choices,
  lifetime errors and independent failure paths. For each removed case,
  record the redundant assertion or remaining behavioral coverage.
- [x] Verify affected targets and reconcile the case-count delta. Do not
  remove a case solely because sharing exposed a failure.

## Final Acceptance

- [x] Record tested revisions, presets, target results, shuffle seeds,
  count changes and remaining platform gaps in Current Status. Reuse
  applicable results and cover final changes to shared dependencies.
- [x] Check that ordinary cases need fewer manual lifecycle steps and that
  fixture variants or device starts have not grown without justification.
  Verify no failures were converted to skips.
- [x] Update [rendering fixture guidance](../../../Development/Build/NativeTestAuthoring.md#rendering-and-editor-fixtures)
  for lasting changes. Validate documentation and close the plan under the
  [plan lifecycle rules](../../AGENTS.md).

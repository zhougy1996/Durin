# macOS Vulkan Retirement Plan

Summary: Make Metal the sole macOS RHI, move Vulkan qualification to Windows and remove macOS Vulkan dependencies from development through Game delivery.

Last reviewed: 2026-12-30

Status: Active
Completed:

## Current Status

Stages 0–2 and [Stage 4](#stage-4-evidence) are implemented. macOS now selects Metal for Editor, Game and
headless devices. Win64 retains Vulkan. Interactive Cocoa and fresh Win64
acceptance remain outstanding. Stage 3 source changes are in place.
Migration of shared machine settings and clean delivery verification are deferred.
The Windows gate uses material rendering checks after retirement of the timing fixture.

The [Stage 7J baseline](Archive/2026-12/MetalRHIArchitectureAlignment.md#stage-7j-swiftshader-baseline)
reproduced the same SwiftShader failures before and after the shared RHI
change. Software line facing, cube filtering and indirect draw support
make that driver unsuitable as a general Metal reference. MoltenVK passed
those scene comparisons but lacks the native split barrier gate. This plan
owns retirement independently of MetalRHI architecture work.

## Goal

Ship one macOS path for Editor, Game, headless tests and presentation.
Metal device admission still applies. A device outside the supported
profile receives an explicit diagnostic. No fallback, optional Vulkan
build, alternate ICD, hidden test backend or compatibility stub remains.

| Owner | Final responsibility |
| --- | --- |
| RHI and module descriptors | Select the platform backend once. Bind MacOS to MetalRHI and Win64 to VulkanRHI. Keep shared submission, capability and resource contracts independent of platform implementations. |
| ApplicationCore | Own Cocoa windows and the native Metal layer on macOS. Keep Vulkan window integration confined to platforms that use it. |
| Renderer and RenderCore | Select rendering paths by published capabilities. Share observable output and lifetime requirements across native backends. |
| ShaderBuild and TargetPlatform | Compile and cook the selected target. Retain Metal's pinned SPIRV-Cross dependency and any necessary intermediate SPIR-V. Shader formats do not imply a host Vulkan device. |
| DevTool, CMake and Game export | Derive discovery, linkage, test registration and delivery from the supported platform graph. A macOS host needs no Vulkan SDK, loader, ICD, VMA or Vulkan environment script. |

Preserve Windows Vulkan, its SDK requirements and native test coverage.
Keep valid cross-target asset and shader identities. Do not expand Metal
hardware support, change rendering algorithms or redesign the shared RHI
while removing a host backend.

## Implementation Stages

Execute in order. Keep each stage buildable and record its evidence here.
Change tests and owners together when a contract changes. Remove obsolete
paths in the same change that removes their last consumer.

### Stage 0: Inventory consumers and assign replacement coverage

- [x] Trace Engine and Sandbox from `Durin.dworkspace` through module
  descriptors, generated targets, test metadata, plugins, launch, Cook and
  Game export. Inspect Debug and Release Editor and Game on macOS and Win64.
- [x] Classify each Vulkan reference as native device execution, portable
  behavior, shader or data format, or obsolete macOS integration. Record
  the owner and destination of each live test before removing it.
- [x] Capture current backend selection, Metal device requirements, runtime
  dependencies and package manifests. Identify hardware or workflows that
  rely on explicit Vulkan selection. Document the loss of this option.
- [x] Establish the Windows Vulkan baseline for queue events, transfers,
  aliasing, indirect drawing and scene output. Record unavailable hardware
  coverage explicitly. A software ICD cannot close a hardware gate.

Exit when every affected consumer has a destination and each behavior has
an observable acceptance criterion. Use the existing test registry and
build outputs for the inventory. Keep generated lists out of source control.

#### Stage 0 evidence

At `8a1145553`, the four saved macOS registries under `Build/MacOSVulkanRetirement/`
listed Vulkan on 34 Editor and three Game targets in each configuration.
Application tests were off. Source review included their guarded targets.
The following destinations cover those registrations and the supporting
libraries. The same owner applies in Debug and Release.

| Consumer at baseline | Destination and observable contract |
| --- | --- |
| Metal headless authored draws, Metal scene and sky comparisons | EngineTests owns ShaderDraw, SceneRender and SkyLighting qualification. Compare pixels, exact pick data, lighting, telemetry and retirement per native device. Metal owns malformed libraries, binary creation statistics, prepared draws and first-flush Placement. |
| RendererScene, MaterialScene, StaticMeshScene, SceneImport, SkyBox and SkyBox integration | Host renderer fixtures own publication, preview, asset reload, draw and texture output. Keep GPU-backed destruction and rejection cases. |
| PostProcess, GPUScene uploads, AssetPackageReload, both MeshPSOPrecache suites, MaterialCollectionRender and StaticMeshRenderPreparation qualification | Host fixtures check publication, mirror bytes, reload output, PSO identity, cache reuse and draw selection. Retain the CPU-only suites separately. |
| Graybox, WaterBodiesDemo, WaterSurfaceRendering, WaterZone, cooked WaterBodiesDemo | Sandbox map and Water plugin tests share the host renderer. Check picking, CPU water queries, coverage and the matching Game cook. |
| VulkanRHI integration, creation, queue, async compute and submission, VulkanRHITestSupport, RendererResourceReload | Win64 owns admission and negative cases, native events, queue order, transfers, readback, aliasing, memory and reload. Preserve the unsupported draw-parameters test. Retire the MoltenVK policy case with its production policy in Stage 4. |
| StaticMeshRenderPreparationVulkan, MaterialRenderingVulkan, MaterialSceneTexturesVulkan, ThumbnailVulkan, TextureCookIntegration | Keep Win64-specific shader maps, cooked data, in-submission synchronous probes and rendered baselines on Windows. Shared scene output uses completed attachment readbacks. |
| DirectionalShadow baseline and performance, GBuffer, HDRDisplayMapping, VolumetricCloud and MaterialCreation qualification | Keep Windows device identities, reference captures, creation statistics and measurement gates. No timing equivalence inferred from Metal. |
| EditorGridVulkan, VolumetricCloudVulkan and VolumetricCloudSceneVulkan | Retain Windows window, presentation and resize checks. The shared offscreen indirect case runs once per replay mode outside the window fixture. |
| ShaderFormat, material compiler, ShaderBuild, Cook and MetalShaderQualificationTests | Retain foreign-format rejection, explicit Win64 targets, SPIR-V reflection and SPIRV-Cross translation. The material fixture compiles intermediate SPIR-V and native Metal libraries without creating a Vulkan device. Audit authored target selection through the environment in Stage 2. |

`Durin.dworkspace` selects Engine and Sandbox. Engine indexes both RHI
modules. Neither Sandbox source/tests nor Engine plugins require a Vulkan
device directly. `RHI.dmodule` selects VulkanRHI on Win64 and both modules
on macOS. `RHIGlobals.cpp` chooses Metal by default on macOS. Explicit
`DURIN_RHI_BACKEND=vulkan` also influences ShaderBuild startup. Removing
it ends MoltenVK and SwiftShader device runs on Mac, including machines
outside the macOS 27 / Apple GPU family 9 minimum. The operator must use
supported hardware. No new fallback is planned.

TargetPlatform already maps MacOS to Metal source and library targets.
DevTool SDK preflight, CMake Vulkan discovery, ApplicationCore's GLFW
headers, loader link and Metal surface creation are separate dependencies.
Both existing Debug and Release Sandbox Game receipts include MetalRHI,
VulkanRHI, `libvulkan.1.dylib` and `Licenses/VulkanLoader.txt` through
the runtime graph and `Engine/CMake/ThirdParty/vulkan/MacOSGame.cmake`.
These remain Stage 2–4 work.

Windows evidence is historical. The [Win64 Debug queue report](Archive/2026-10/RdgRhiMultiQueueExecution.md)
records GTX 1060 Vulkan integration 107/107 including native resource
reuse. The [Win64 Release scene report](Archive/2026-12/InstanceCullingArchitectureRefactor.md#final-verification)
records 20 Editor targets, Game water replay and 62 matched work rows,
including direct and indirect counts. No Win64 host, current Windows
registries or new hardware results were available here. Recheck Debug
and Release Editor and Game, including native split events, pitched
transfers and aliasing, before closing platform qualification.

### Stage 1: Separate native qualification from shared rendering contracts

- [x] Remove Vulkan execution and linkage from `MetalRHIHeadlessTests`,
  `MetalSceneQualificationTests` and `MetalSkyLightingTests`. Replace
  same-process backend comparisons for ImGui, hit proxies, lighting and
  scene rendering with shared expected outputs or independent references.
  Preserve semantic checks and tolerances, inline and threaded execution,
  and Metal-specific resource and pipeline assertions.
- [x] Put portable cases in their owning RHI, RenderCore or renderer
  fixtures. Run the same checks on Metal on macOS and Vulkan on Windows.
  Keep CPU-only format and rejection cases that never initialize Vulkan.
  Audit `MetalShaderQualificationTests` separately for compiler inputs.
- [x] Separate indirect-draw qualification from direct fallback checks.
  Require actual indirect commands, visibility and counts on the capable
  lane. Verify direct output and unsupported telemetry independently.
  Isolate scene cleanup from fatal assertions. Preserve cube edge energy,
  two-sided lighting and original Placement assertions.
- [x] Move Vulkan device and queue coverage to the Windows native suites,
  including `VulkanQueueQualificationTests`. Remove macOS Vulkan fixtures,
  backend metadata, registration and the Apple-specific qualification
  exception in `EngineTests/CMakeLists.txt`. Audit all EngineTests fragments
  and native test support libraries. Use existing source accounting for
  platform exclusions. Do not create skip-only targets.

Exit when macOS test discovery schedules no Vulkan device and the Metal
targets run without a Vulkan reference device. Verify Windows replacements
by behavior, including the original negative cases. Preserve distinct
platform baselines wherever byte equality is meaningful.

#### Stage 1 evidence

The host selects the device. Shared fixtures no longer accept a backend
argument or rewrite the backend environment. The temporary Stage 1 guard against a conflicting backend request was
removed in Stage 2.
Windows-only declarations account for excluded sources before target
creation. No alias, second process or skip target replaces a retired name.

- `ShaderDrawQualificationTests` checks submission completion, ImGui
  scissor coverage and color (R/G within one code value, B/A exact),
  hit IDs and distance bits per pixel. Metal also checks that binary
  input avoids source compilation. Headless Metal retains malformed and
  foreign shader rejection.
- `SceneRenderQualificationTests` separates direct rendering, indirect
  draws and aliasing in both replay modes. The indirect case requires
  capable hardware and checks attachments, visibility and draw counts.
  The direct case checks unsupported telemetry on incapable hardware.
  `RendererSceneContractTests` exercises that policy with controlled
  capabilities. Metal retains first-draw creation and Placement checks.
- `SkyLightingQualificationTests` uses independent energy, SH9 and pixel
  expectations in both modes. Scene and world owners clean up on fatal
  assertions. The native shader fixture binds writable Metal buffers
  after API validation exposed invalid inline bytes. Its intermediate
  SPIR-V input remains independent of Vulkan device startup.
- SkyBox integration queues attachment readback inside the submission
  and consumes it after completion. Release scene import exposed unequal
  repeated LOD 0 captures. The fixture now uses the preview scene's
  primitive and studio-light readiness check before drawing. Both full
  image comparisons and all seven section counts remain exact.

The refreshed macOS registries list 159 Editor and 73 Game targets per
configuration. All four have zero Vulkan registrations, no Vulkan test
support library and no native test directly linking VulkanRHI. The saved
Editor registries each had 172 targets. The older Game snapshots had 74
Debug and 71 Release targets and lacked MetalTypedGraphicsTests. Release
also lacked three gameplay targets. Compare identities rather than raw
deltas. Each former non-Vulkan target survives, including the renamed
`CookedWaterBodiesDemoTests`.

On Apple M4, macOS 27, the final Debug and Release Editor selections
each passed 25 targets (359 cases). Debug also passed the separate
`MeshPSOPrecacheQualificationTests` run. Both Game presets built
`SandboxGameReceipt`, cooked 16 packages from scratch and passed five
targets (104 cases each), including typed graphics and water replay.
Debug enabled Metal API validation and RHI validation and diagnostics.
Release disabled them. Local reports under `Build/MacOSVulkanRetirement/`
are `verified-debug.xml`, `verified-release.xml`, `remaining-debug.xml`,
`game-Debug.xml` and `game-Release.xml`. No cases were skipped.

Fresh Windows builds and execution, windowed application coverage and
the unsupported indirect path on real hardware remain unverified. Run
the shared suites on Win64 alongside Vulkan integration, queue and
resource tests, including native events and rejection cases. Historical
coverage does not close those gates. No performance claim is made.

### Stage 2: Close backend selection and presentation contracts

- [x] Align `RHI.dmodule`, `RHIGlobals.cpp`, startup callers and
  `RHIInitializationTests`. Resolve the macOS default and an explicit
  `metal` to the same backend. Reject unsupported requests, including
  `DURIN_RHI_BACKEND=vulkan`, before module loading. Use the ordinary
  unsupported-backend diagnostic. Never silently redirect a request.
- [x] Remove Vulkan surface creation from the macOS GLFW window, extension
  discovery and layer setup. Eliminate Vulkan requirements from generic
  window contracts where only Windows needs them. Migrate native Windows
  callers without introducing a dummy macOS implementation.
- [x] Preserve main-thread ownership of `CAMetalLayer`, viewport recreation,
  presentation, shutdown and window-free headless startup. Keep authored
  and cooked Metal target selection consistent with the active device.
- [x] Update the [startup contract](../Runtime/Rendering/RHI/RHICapabilitiesAndVulkanStartup.md#startup-presentation-ownership)
  and launch guidance as selection changes. Retire obsolete backend
  overrides from scripts, presets and active workflows.

Exit when Editor, Game and headless startup have one macOS backend,
unsupported selection fails deterministically, and native Metal presentation
and Windows Vulkan surface startup retain their existing behavior.

#### Stage 2 evidence

- RHI checks the optional exact name before loading its single host
  module. The public multi-backend resolver and fixture preflight are
  gone. `RHIInitializationTests` exercises the real failure path in child
  processes. Metal headless tests start both the default and explicit
  `metal` device and check shutdown.
- ShaderBuild and Game use the host target identity. Offline shader Cook
  passes the target enum directly, including Win64 compilation on Mac.
  No Editor or Cook fixture mutates backend selection to set a format.
- ApplicationCore installs the Cocoa layer on the main thread and returns
  the typed presentation target. The GLFW extension query, Vulkan window
  virtual, Mac surface ABI and layer settings were deleted. On Win64,
  VulkanRHI requires the base surface extension and adds Win32 only for
  windowed startup. It validates the registered HWND, creates the native
  surface and still validates queue support per viewport.
- The platform source test now verifies module source membership for both
  hosts and the native presentation units. The old Win64 digest covered
  456 files. The preflight found 1,034 current C++ units after migration.
  The CMake script passed with the new ownership checks.

Debug Editor and Game generated module maps contain MetalRHI and omit
VulkanRHI. The Sandbox Game receipt lists no Vulkan module, product or
prerequisite. The global project index still names VulkanRHI. The
`GameVulkanLoader` copy target remains and the incremental output directory
still contains old libraries. Stage 3 must check fresh and upgraded outputs.
Stage 4 still owns device portability and submission cleanup.

On Apple M4, macOS 27, Debug Editor and Game both built `all`.
Nine Editor and five Game targets passed, including Metal viewport
presentation, resize, recreation and release in headless fixtures.
The first Game Cook rejected a stale Editor compatibility fingerprint.
Rebuilding the host aligned both binaries with the Game receipt. A fresh
16-package water Cook and cooked replay passed. After the final Win32
edits, both full builds, Cook, five Editor and two Game targets passed.
Reports are `s2debug.xml`, `s2game-Debug.xml`, `s2final-editor.xml` and
`s2final-game.xml` in `Build/MacOSVulkanRetirement/`. No Release rerun
was performed in this stage.

The window lifecycle, application host and startup targets compiled.
LaunchServices returned `-10827` during `NativeTestApplicationExecutionTests`
discovery despite a matching arm64 executable and bundle entry. No Cocoa
window case or product smoke ran. The application option was restored to
off. Verify interactive startup, presentation and shutdown in an authorized
session. Win64 compilation, missing-extension rejection and native surface
creation still require Windows validation.

### Stage 3: Remove SDK, build and delivery dependencies

- [x] Exclude VulkanRHI from macOS module generation and the build graph,
  including transitive runtime edges. Preserve its global project identity
  for Win64. Check generated module manifests and the test registry,
  not just `RHI.dmodule`.
- [ ] Remove macOS `GLFW_INCLUDE_VULKAN` and `ApplicationCore` linkage to
  `Vulkan::Vulkan`. Restrict Vulkan discovery in `CMake/Config/Toolchains.cmake`
  to supported consumers. Remove remaining include, PCH and link leakage.
- [x] Delete the Apple Game loader staging include and `MacOSGame.cmake`,
  its thinning and copy rules, loader-specific export declarations and
  unreferenced license payload. Preserve general export and third-party
  licensing rules.
- [ ] Verify fresh packages and upgrades from old outputs.
- [x] Remove macOS Vulkan checks and SDK script discovery in DevTool
  bootstrap, local configuration defaults and setup tests. Keep Windows
  preflight intact. Migrate any required tools in `metal_routes.py` to
  project-owned dependencies or delete unused probes.
- [ ] Update README,
  setup, worktree and build guidance in this stage.

The Stage 2 Debug module maps and registries established the platform
split. Stage 3 limits SDK discovery to Windows, removes the Game loader
and license declarations and deletes the unused shader probe. DevTool
bootstrap and toolchain tests passed 66 cases on macOS. Visual Studio
discovery requires Windows. The CMake toolchain script passed with
Vulkan package discovery disabled.

Full SDK-free setup, builds, Cook, export and stale output cleanup remain
pending. The shared local configuration still names the SDK setup script.
Leave it unchanged until migration is coordinated across worktrees.

Exit with fresh macOS setup, worktree preparation, configure, builds,
shader compilation, Cook and Game export on a host without Vulkan installed.
Check generated commands, runtime manifests, recursive Mach-O dependencies
and staged files. Clearing environment variables on a machine that still
discovers an SDK is insufficient evidence.

### Stage 4: Delete obsolete backend code and compatibility policy

- [x] Delete `VulkanMacOSPresentationSupport.cpp`, Apple drawable handling,
  MoltenVK layer settings, device exceptions, portability branches and
  platform-specific submission handling whose only consumer was macOS.
  Trace `bFenceEndOfPipe` through device, queue, retirement and tests.
  Preserve independently required Vulkan fence fallback and failure safety.
- [x] Remove dead platform source rules, fixtures, tooling settings, ICD
  overrides and CI jobs. Eliminate unused abstractions and parameters
  exposed by deletion. Keep one platform decision at each owning boundary.
- [x] Reconcile active plans, qualification instructions, runtime contracts
  and package documentation. Preserve historical receipts as evidence.
  Audit remaining Vulkan references reachable on macOS and justify each
  retained cross-target or intermediate-format use.

Exit when no macOS Vulkan implementation, toggle, loader, test-only route
or compatibility shim remains. A local Vulkan SDK installation must not
change the macOS graph or backend selection.

#### Stage 4 evidence

On 2026-12-28 at base `16250bca8`, the backend audit traced the removed
macOS presentation path from Stage 2 through device selection and retirement.
Win64 owns Vulkan surface creation. Headless devices still omit surface
extensions. The missing draw parameters case now uses the startup
candidate fixture instead of constructing a second device profile in the
queue suite. Device selection no longer queries driver identity for queue
policy or negotiates portability features. Native split barriers still
require synchronization2 and explicit opt-in.

The interrupt thread waits only on timelines. A queue without a timeline
submits one payload per pooled fence and retires on the RHI execution
thread. Failed submissions retain their resources until device stop.
The shared viewport begin hook had no remaining implementation. Present
and frame retirement retain their distinct submission boundaries.

The source, test, tooling and CI audit found no remaining macOS Vulkan
route or ICD override in tracked configuration. `Engine.dproject` catalogs
modules across platforms. Win64 shader targets remain available for offline
cooking. Metal uses SPIR-V and SPIRV-Cross during shader translation.
None of these inputs selects a Vulkan device on macOS. Win64 integration
tests share `PublicComputePipeline.slang` with Metal. Creation tests use
only their own data directory.

Apple M4, macOS 27, Debug Editor, Metal with RHI validation and Metal
debug layer enabled passed `RHICommandListTests`,
`RHIResourceTransitionValidationTests`, `RHIThreadTests`,
`MetalRHIHeadlessTests` and `SceneRenderQualificationTests`.
The Debug Editor `all` build passed with the shared context vtable change.
The Stage 3 setup, shared settings and delivery checks remain deferred.

This host excludes VulkanRHI. Stage 5 still requires Win64 compilation,
`VulkanRHIIntegrationTests`, `VulkanQueueQualificationTests` (including
forced fence readback in both execution modes),
`VulkanAsyncComputeQualificationTests`, `VulkanCreationQualificationTests`
and `MaterialRenderingVulkanTests` on native hardware.

### Stage 5: Qualify the final platform matrix

- [ ] Exercise clean and incremental macOS builds with the SDK absent,
  then check discovery with a stale Vulkan environment. Verify Debug and
  Release Editor and Game artifacts, Engine and Sandbox, and exported
  Game startup on a clean host. Inspect loaded libraries as well as files.
- [ ] Run the native Metal and shared suites selected in Stage 1, including
  validation on and off, inline and threaded replay, first-flush Placement
  recovery, shader compilation, cooked material loading, lighting,
  readback and scene output. Verify visible presentation, resize and
  shutdown in the authorized application environment.
- [ ] Run Windows Vulkan startup, native queue, resource lifetime, renderer
  and package checks. Require native split events and indirect execution
  on suitable hardware. Track unavailable Windows or application gates as
  open until verified.
- [ ] Validate documentation and review the final diff and dependency
  inventory. Close the plan only after both platform owners have evidence.

The module graph and public window changes require full non-test builds
for affected presets to expose hidden links. Select tests separately by
the Stage 0 inventory and compare discovered coverage before and after.
Follow the [build](../Agents/BuildAndRun.md), [test](../Agents/Testing.md)
and [documentation](../Agents/Documentation.md) workflows. Record revision,
preset, host, backend, selection, results and remaining gaps per stage.
Keep raw logs and manifests under ignored `Build/MacOSVulkanRetirement/`
or retrievable CI artifacts.

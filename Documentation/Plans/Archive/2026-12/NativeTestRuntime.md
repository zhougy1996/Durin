# NativeTestRuntime Plan

Summary: Let native tests select the smallest suitable environment while preserving case isolation and explicit lifecycle tests.

Last reviewed: 2026-12-17

Status: Archived
Completed: 2026-12-17

## Current Status

Stages 0–6.5 are complete. The legacy Engine bootstrap is gone.
Windows Debug passed 140/140 Editor and 63/63 Game registrations,
11 isolated cases and all affected qualification builds.
See [Stage 6.5](#stage-65-retire-the-legacy-engine-bootstrap) for evidence
and [native test authoring](../../../Development/Build/NativeTestAuthoring.md#asset-and-world-initialization)
for environment selection.
[Native macOS qualification](#deferred-macos-qualification) is deferred until
a suitable host is available and does not block completion.

## Goal

An ordinary test selects an environment and exercises behavior. It must
pass alone in a clean process and after compatible siblings. Preserve
GoogleTest, DevTool selection, existing host boundaries and production APIs.
Keep failure coverage reachable through normal inputs, configuration and
API ordering.

## Environment selection

Use a target-wide GoogleTest environment only when every suite has compatible
requirements. For mixed targets, use a fixture or a scoped helper. Compose
typed C++ scopes with RAII and existing GoogleTest hooks. Extend CMake
`ENVIRONMENTS` only for proven target-wide uses. The names below describe
capabilities. See the authoring guide for the supported CMake keywords.

| Environment | What the test gets |
| --- | --- |
| Core | Existing host, registered game thread and work directory. No additional services. |
| Task | Core plus a scheduler with explicit worker configuration. Attach the game-thread executor only on request. |
| Object | Core plus names, object system and class registration. Pure object tests need no Engine dependency. |
| Asset | Object capabilities with asset runtime initialized in the required bootstrap order. Add Task only when needed. |
| AssetBuild | Asset and Task with the required builders and compilation lifetime. Select DDC and authored shaders according to actual dependencies. |
| RHI | Core and a device with explicit backend, mode and admission requirements. Threaded RHI requires Task. Preserve scheduler-free inline paths where supported. |
| Rendering | RHI for hardware rendering, plus rendering thread and required renderer services. Keep CPU-only RDG tests on lighter environments. |
| Editor | Compose only the asset, rendering, editor and host services the workflow uses. |
| Manual lifecycle | The test owns the service transitions under test. Keep unrelated prerequisites explicit and use a fresh process for irreversible changes. |

These choices describe capabilities, not a class hierarchy. Keep composition
local to the fixtures. Avoid a service container, dependency graph resolver
or reference-counted lease system.

## Initialization paths and owners

| Entry and source | Startup, dependency and exit behavior |
| --- | --- |
| [Test main](../../../../Engine/Tests/NativeTestSupport/NativeTestMain.cpp) and [RunNativeTests](../../../../Engine/Tests/NativeTestSupport/Private/NativeTestSupport.cpp) | Register the game thread, establish profiling and work paths, parse GoogleTest flags and optionally load DDC outside discovery. After the run, shut down the selected DDC module if loaded only. Task owners join workers before GoogleTest returns. Preserve discovery, sandbox and death-child handling. |
| [Task environment](../../../../Engine/Tests/NativeTestSupport/Public/NativeTaskEnvironment.h) and [Core scheduler](../../../../Engine/Source/Runtime/Core/Private/Tasks/TaskScheduler.cpp) | Scoped, suite and target adapters reuse a running scheduler without comparing worker policies. Core ignores duplicate initialization. Only the starter can attach an optional game executor during environment setup and join workers at teardown. |
| [Object bootstrap](../../../../Engine/Tests/NativeTestSupport/Public/NativeDObjectTestSupport.h), [asset bootstrap](../../../../Engine/Tests/NativeTestSupport/Public/NativeAssetRuntimeTestSupport.h) and [package cleanup](../../../../Engine/Tests/NativeTestSupport/Public/NativeAssetTestSupport.h) | The object helper refreshes thread identity even after a death-test fork, then initializes names, objects and classes once. The asset helper initializes names and asset runtime once before invoking the object helper. Fixture cleanup uses the sandbox-checked package removal helpers. Cases own collision debug registration. Asset configuration tests can restart the runtime separately. |
| [Static mesh environment](../../../../Engine/Tests/Native/EngineTests/Private/StaticMesh/StaticMeshTestEnvironment.h) and [authored shaders](../../../../Engine/Tests/NativeTestSupport/Public/NativeAuthoredShaderEnvironment.h) | Static mesh adds asset compilation, builder modules and a rendering thread to Engine setup, flushes and joins rendering before stopping compilation. The shader environment owns ShaderBuild startup and shutdown. A rendering thread alone does not imply a hardware device. |
| [RHI lifecycle](../../../../Engine/Source/Runtime/RHI/Private/RHIGlobals.cpp) and [RHI thread](../../../../Engine/Source/Runtime/RHI/Private/RHIThread.cpp) | Lifecycle entry requires the registered game thread and a stopped rendering thread. Threaded execution starts an RHI thread requiring scheduler workers. Inline skips that start. Exit broadcasts release, flushes, shuts down caches, stops the RHI thread, drains deferred resources and destroys the backend before unloading its owned module. |
| [Vulkan device](../../../../Engine/Tests/Native/VulkanRHITests/Private/VulkanRHITestEnvironment.cpp) and [transfer arena suite](../../../../Engine/Tests/Native/VulkanRHITests/Private/VulkanMemoryPolicyTests.cpp) | The target owns Task. The [RHI environment](../../../../Engine/Tests/NativeTestSupport/Public/NativeRHIEnvironment.h) scopes execution and device ownership. On Windows the transfer arena and logical submission suites each share one inline headless device. The viewport case owns its window. |
| [Editor grid](../../../../Engine/Tests/Native/EngineTests/Private/EditorGridVulkanTests.cpp) | The [Rendering environment](../../../../Engine/Tests/NativeTestSupport/Public/NativeRenderingEnvironment.h) scopes Task, RHI and the render thread per case. Only tests that request a renderer start one. The presentation case owns ApplicationCore and the window through device exit. |
| [Editor services](../../../../Engine/Tests/Native/EngineTests/Private/Editor/EditorTestEnvironment.h) | Tool and subsystem cases initialize objects and start editor hosts on demand with assets. They release hosts and collect garbage without opening a window or starting RHI. |
| [Metal headless](../../../../Engine/Tests/Native/MetalRHITests/Private/MetalRHIHeadlessTests.cpp) and [RHI initialization](../../../../Engine/Tests/Native/RHITests/Private/RHIInitializationTests.cpp) | Metal retains platform-specific overrides and shutdown assertions. CPU initialization tests use the RHI environment for scoped lifecycle checks and direct calls for exclusive entry contracts. |
| [Sandbox gameplay](../../../../Sandbox/Tests/Native/Private/SandboxGameplayTests.cpp) | Cases request assets and construct gameplay state. A global environment shuts down modules at exit. Keep that shutdown under a single owner. |
| RoadWeaver [scene](../../../../RoadWeaver/Tests/Native/Private/RoadSceneIntegrationTests.cpp), [editor](../../../../RoadWeaver/Tests/Native/Private/RoadEditorIntegrationTests.cpp) and [viewport](../../../../RoadWeaver/Tests/Native/Private/RoadViewportQualificationTests.cpp) | Editor builds use AssetBuild for scene and editor paths. Game scene tests use Asset alone. The viewport target owns Task with the game executor, Asset and compilation until process teardown. Each case drains compilation and releases its World and Rendering environment before the next case. |

## Sharing and isolation policy

Keep the base runner independent of RHI, RenderCore and Engine. Never pool
across targets. Start fresh and expand sharing one service at a time only
after the checks below pass.

| Maximum reuse | Context | Admission and reset |
| --- | --- | --- |
| Process | Host, logging, work root, registered game thread, immutable name/class registrations | Preserve child identity refresh and unique writable case paths. Keep optional DDC and module startup restricted to declaring targets. |
| Process in uniform targets, otherwise suite | Scheduler, stable asset bootstrap, fixed builder modules | Let one owner select the worker configuration and keep services stable. Keep game executor attachment explicit. No borrowing across restart, module unload or configuration tests. |
| Suite by opt-in | RHI device and its internal RHI thread, stable admission window | Match actual backend, execution mode, shader source/library, admission kind, platform target lifetime, device flags and scheduler. Keep the window alive through device shutdown. Reject unexpected backend or presentation fallback. |
| Case initially | Rendering thread, renderer, asset compilation requests | Join and drain before releasing dependencies. Promote the rendering thread only after proving queue, frame and callback isolation. Keep renderer state local until its reset is independently verified. |
| Always case | Worlds, test subsystem registrations, scenes, packages, temporary files, arenas, GPU references, delegates, probes, overrides and mutable display state | Restore previous values, remove owned registrations, drain outstanding work and check against pre-case state. Never reuse a dirty context. |
| Exclusive lifecycle or fresh process | Scheduler policy and shutdown, backend selection, failed init, device loss, cold caches, resize/present, module restart, death tests and timing qualification | Let the test own the transition. Use a fresh process for irreversible globals or a required cold start. Preserve existing host, locks and qualification conditions. |

Acquire on the registered thread. Check required services before borrowing.
Reject a missing requested game executor before mutation. Track successful acquisitions and
unwind only those owned, including partial setup, skipped cases and fatal
assertions. A failed initialization must remain visible as a failure.

At case end stop producers, complete pending tasks while their executors are
alive, detach callbacks safely, release scene and render resources on the owning
threads, finish frames, wait for required GPU completion and flush deferred
releases. Compare live handles, pending work, overrides and registrations with
the baseline. Fail and retire a contaminated scope before another case runs.
At suite exit join rendering before RHI exit, release the admission window
after the device and stop owned workers after all consumers. Never simulate
device shutdown by broadcasting global release hooks between cases.

## Implementation Stages

### Stage 0: Clean up coverage before migration

- [x] 0.1–0.9 Reviewed Engine, Sandbox, RoadWeaver and supporting tools.
  Removed invasive fault controls and redundant cases. Preserved distinct
  backend, lifecycle, compile and real input failure coverage. From
  `bf2355671` to `d176ee883` the net reduction was 191 literal native test
  declarations and 35 Python tests. Per-batch evidence is in the plan at
  `d176ee883`.
- [x] Windows MSVC x64 `Win64-Debug-DurinEditor` at cleanup close.
  Full build passed. Default direct run with 14 slots passed 135/135 entries
  (133 ordinary targets plus discovery and closure), 6,004 cases passed and
  seven symlink skips. See `Build/NativeTestResults/Stage0Final.xml`.
  DevTool, DurinHeaderTool and GameExport passed 1,387 Python tests with five
  POSIX or symlink skips. Qualification, characterization, application hosting
  and the standalone plugin sample were outside this run. macOS review was static.

### Stage 0.10: Simplify test selection and review framework responsibilities

- [x] Removed `test affected`, its Git base option, include scan, graph
  fingerprint and special dispatch. Source ownership still checks exclusions.
- [x] Reviewed framework responsibilities and unified discovery, set builds
  and exact execution in [the registry](../../../../Tools/DurinDevTool/durin_dev_tool/build/native_test_registry.py).
  Each caller resolves at its original phase. Exact runs check the host
  after building. Discovery stays read-only.

| Priority | Candidate and constraint |
| --- | --- |
| Stage 5 | Remove unconditional scheduler shutdown from `RunNativeTests` once all owners join workers before logging stops. Keep game-thread registration and death-child refresh in the host. |
| Stage 2 | CMake infers DDC startup from the transitive runtime closure. Keep closure-based startup outside discovery. Texture and static mesh builds request DDC indirectly. An explicit opt-in needs to cover those paths first. |
| Keep | Editor mode helpers serve Engine and RoadWeaver, and package notification helpers serve three test directories. Keep shared helpers until their consumers narrow. |

Windows MSVC `Win64-Debug-DurinEditor`, `d176ee883` plus 0.10. DevTool pytest
passed 707 with three POSIX skips. The regenerated registry retained 159
targets without the fingerprint. `@viewport` explanation succeeded, the old
selector and base option failed, and LaunchArgumentTests passed 20/20 with
XML and timing output. The registry metadata change leaves build edges and
the native host unchanged. No full native rerun or macOS execution.

Selection follow-up on `a0ef58af4` plus this change, same Windows preset.
Registry and build action tests passed 137/137. Direct LaunchArgumentTests
passed `FLaunchArgumentsTests.RejectsUnsupportedWindowAndDiagnosticOptions`.
The six targets explained for `@domain=launch,kind=contract` passed through
CTest (42 cases, `Build/NativeTestResults/Stage010Selection.xml`).

### Stage 0.11: Simplify native test selection and execution

- [x] Simplified [selection and execution](../../../Development/Build/NativeTests.md)
  to read-only listing, names, one domain and ordinary all. Removed compound
  selectors, preview flags, modes, stress scheduling and the kind-based
  fast aggregate. Kept CMake metadata used by search, host routing and locks.
- [x] Exact names select special registrations. Qualification uses whole
  targets and characterization uses individual cases. Diagnostic isolation
  requires an ordinary name. Updated current commands and reproduction steps.

Windows MSVC `Win64-Debug-DurinEditor`, `098a8241a` plus 0.11. DevTool pytest
passed 677 with three POSIX skips. The ordinary list matched 133 registry
names and excluded all 26 special targets. LaunchArgumentTests passed
`FLaunchArgumentsTests.RejectsUnsupportedWindowAndDiagnosticOptions` directly
and isolated. `@launch` passed 7 targets (46 cases). DynamicDllUnloadQualificationTests
passed the filtered failed-startup cleanup case. NativeTestIsolationCharacterizationTests
passed both probes with a unique control directory and two slots. See
`Build/NativeTestResults/Stage011*.xml`. No full native, GPU or macOS run.
Runtime ownership remains unchanged.

### Stage 0.12: Simplify native test work directories

- [x] Give the runner one cleanup decision after service teardown, including
  discovery. Retain failed runs and honor `DURIN_TEST_KEEP_WORK=1`. Stop
  scanning sibling runs. Residual directories belong to external maintenance.
- [x] Keep unique process and death-child roots, contained fixture operations
  and concurrent isolation checks. Retire marker/PID recovery and synthetic
  nonce tests with their private hooks. Remove the completed sky baseline's
  optional capture loop so artifact retention cannot change the workload.
- [x] Check success, retention, failure, discovery and parallel probes. Run
  ordinary coverage because every native harness shares the new cleanup path.

Windows MSVC `Win64-Debug-DurinEditor`, `4b8c05cf8` plus 0.12. The
concurrent probe and keep-work control passed. All four Windows sandbox
cases passed. Discovery and normal success removed their own directories.
At 14 slots, 134/135 entries passed. ContentBrowserWorkflowTests timed out
waiting five seconds for scan start in
`CatalogChangesValidateInFlightScopeWithoutGlobalCancellation`. The whole
target passed alone (178 passed, two link privilege skips). The successful
retry left the failed directory intact. No test timeout or assertion changed.

With four slots the same ordinary selection passed 135/135 entries,
including SkyBoxVulkanIntegrationTests, with 6,002 cases passed and seven
link-related skips. The first timeout remains unexplained. Reports are
`Build/NativeTestResults/Stage012{Sandbox,All,Browser,Final}.xml`.
No macOS, qualification or application-hosted run.

### Stage 0.13: Simplify native timing and reports

- [x] Remove the listener, scoped phase timers, RHI timing wrappers, TSV
  collector, JSON sidecar and collector-only tests. No workspace consumer
  needs these samples. Keep phase analysis in dedicated qualification or
  profiling runs.
- [x] Document [XML results and durations](../../../Development/Build/NativeTests.md#execution-and-reports)
  per GoogleTest case or CTest registration. Diagnose interrupted runs from
  process status and logs.
- [x] Verify both report paths, including failure, skip and interruption.

Windows MSVC `Win64-Debug-DurinEditor`, `fd5efd771` plus 0.13. All 135
ordinary CTest registrations passed with four slots. After removing two
remaining forwarding helpers, StaticMeshRenderPreparationVulkanTests passed
36/36. StaticMeshRenderPreparationQualificationTests built only. No macOS run.

GoogleTest and isolated CTest XML each recorded one pass and one symlink
privilege skip in ContentBrowserWorkflowTests. Both captured the expected
missing-control failure of the isolation probe. The configured concurrent
probe passed. See `Build/NativeTestResults/Stage013*.xml`. Simulated command
interruptions propagated without synthetic results. DevTool passed 673 tests
with three POSIX skips.

### Stage 0.14: Narrow shared test helpers

- [x] Replace registration on header inclusion with explicit
  [environment selection](../../../Development/Build/NativeTestAuthoring.md#add-a-test-target).
  At Stage 0.14, fourteen targets selected `asset-build`. Seventeen use their own setup
  and teardown, including the macOS async qualification. Remove repeated
  module loads and the always-successful texture setup assertion.
- [x] Move submission, memory and queue probes into VulkanRHIIntegrationTests.
  Share device support only with the renderer reload and two creation
  targets. Keep the cross-project editor, package, asset and RHI helpers.
  Retain smoke and isolation cases that exercise reload, resource lifetime
  or concurrent work directories.
- [x] Verify discovery, module boundaries and affected target builds.

Windows MSVC `Win64-Debug-DurinEditor`, `811ccdaab` plus 0.14. Checked the
159 registered executable link rules against the declarations. Only the 14
opt-ins link the asset environment and only four targets link Vulkan test
support. NativeTestSupport has no Vulkan dependency. The final four-slot
run passed all 135 ordinary registrations, including discovery policy,
runtime closure, Sandbox and RoadWeaver. The selection matches 0.13.
See `Build/NativeTestResults/Stage014Final.xml`. Nine affected Windows
qualification targets compiled without execution. No macOS or Game run.

### Stage 1: Introduce Core and Task environments

Use the existing host as Core and GoogleTest hooks for Task. Ordinary
suites select `FTaskTest` and leave scheduler details inside the environment.
Share one scoped owner across the adapters. A nested scope uses the running
scheduler without changing its worker policy. It cannot install a missing game
executor because Core can only detach it by closing the task system.
Stage 1 temporarily kept automatic Engine startup and runner cleanup.
Stage 5 retired both after migrating the remaining owners.

- [x] After Stage 0, keep Core as the default and use a pure Core case as
  the control. Migrate representative RDG guards to demonstrate Task
  selection in uniform and mixed targets. Remove redundant setup from the migrated tests.
- [x] Give Task one ownership rule across scoped, suite and target use.
  Separate renewable acquisition from one-time Engine registration. Preserve
  host thread identity and death-child refresh. Keep the runner fallback
  until the remaining owners are verified in Stage 5.
- [x] Verify a filtered Core case starts no extra services. Check one and
  two workers, nested borrowing with different worker counts, executor
  opt-in, failed setup and restart. A borrower must leave its owner running.
  Keep scheduler policy and shutdown tests manual.

Windows MSVC `Win64-Debug-DurinEditor`, `03d8d4459` plus Stage 1.
The four-slot ordinary selection passed 135/135 registrations, including
the Engine texture update cases that close and reacquire workers. After
the final fixture and header changes, all eight affected ordinary targets
passed again (1,137 cases). Other ordinary targets retained the same
inputs. The filtered Core control saw no workers or game executor. All
16 `FScheduledRDGTests` and two scheduler-free controls passed separately
and within RenderContractTests. Twelve affected Windows qualification
targets compiled without execution. No macOS, Metal or Game runs. See `Build/NativeTestResults/Stage1*.xml`.

### Stage 2: Introduce Object, Asset and AssetBuild environments

The three `object` targets use CoreDObject without Engine or DDC. AssetPackageTests
and SandboxGameplayTests compose `FAssetEnvironment` with their own worker
or module lifetime. Nine `asset-build` targets share Task, authored assets,
builders and compiler teardown. Seven `asset-build-modules` targets keep
control of compiler startup. In particular, MaterialRuntimeTests requires
synchronous publication for material edits. Starting all compilers there
changed the snapshots observed by render proxies and instances.

Removed the implicit texture environment, the preview-only mesh compiler
registration and the source-index case's global shutdown. Keep DDC closure
startup for indirect texture and mesh requests. World subsystem registration
stays local to its consumers.

- [x] Build on Stage 1. Migrate representative object, package and authored
  texture or mesh tests. Keep CoreDObject independent of Engine. Preserve
  asset bootstrap before class default object creation and keep World
  registration separate from renewable worker setup.
- [x] Reuse the explicit Stage 0.14 builder setup. Give compilation one
  teardown owner and drain work before workers stop. Check indirect DDC
  consumers before changing startup. Keep deployment and discovery intact.
- [x] Verify object-only runs need no asset services. Run asset cases alone
  and together, checking mounts, packages, callbacks and pending compilation.
  Keep runtime restart, cold cache and compiler shutdown tests manual.
  Remove replaced bootstrap helpers after checking all consumers.

Windows MSVC `Win64-Debug-DurinEditor`, `7fb09c62f` plus Stage 2.
The first ordinary run passed 132/135 registrations. After narrowing
MaterialRuntimeTests to builder modules and removing residual setup,
all eight revised targets passed (407 cases). Six filtered cases also
passed alone, covering reflection, package retry, async shutdown, mesh
rebuild, thumbnail cancellation and source-index refresh. Built
AssetPackageReloadVulkanTests. Checked the generated executable link rules.

Two Vulkan executables built before Stage 2 crashed during the ordinary
run. Neither links the new environments. VulkanRHIIntegrationTests passed
all 126 cases on retry. StaticMeshRenderPreparationVulkanTests reproduced
`0xC0000005` on two standalone runs. Cause unresolved. Preserve this
failure for separate investigation before changing device lifetime.

### Stage 2.1: Split static mesh Vulkan coverage by test responsibility

- [x] Move CPU cache and worker-drain checks off Vulkan. Remove the
  subprocess wrapper, fixed partition counts and repeated diagnostics loop.
- [x] Separate mesh preparation, material rendering, mesh PSO and GPU Scene
  executables. Share depth readback shaders only between mesh and material tests.
  Register custom vertex factories only in mesh tests.
  Preserve GPU locks and real resource, pixel and lifecycle assertions.
- [x] Verify normal and isolated execution, discovery and ownership. Record
  access violations separately from assertion failures. Leave device sharing
  and Stage 3 untouched.

| Target | Cases | Scope |
| --- | ---: | --- |
| `StaticMeshPreparationTests` | 2 | CPU cache identity, invalidation and drain on scheduler shutdown |
| `StaticMeshRenderPreparationVulkanTests` | 14 | Mesh residency, view preparation, geometry, scene and resource lifetime |
| `MaterialRenderingVulkanTests` | 10 | Material animation, lighting, post processing, depth and pixel checks |
| `MeshPSOPrecacheVulkanTests` | 7 | Mesh and component PSO coverage, ownership and shader reload |
| `GPUSceneVulkanTests` | 1 | GPU buffer uploads, patches, growth and recovery |

The runtime does not require restarting a live device. Removed the repeated
initialization diagnostic and the synthetic device invalidation step from
PSO coverage. Shader reload now waits for the queued render command before
checking stale requests. Folded the null material check into cache coverage.

Win64 Debug MSVC `Win64-Debug-DurinEditor`, `8827be25c` plus Stage 2.1,
GeForce GTX 1060. All 34 cases passed both by target and in separate
processes (`--isolate --test-jobs 1`). Verified matching case sets, unique
source ownership and both GPU locks on each Vulkan target. CPU runs loaded
neither VulkanRHI nor ShaderBuild. The previous access violation remains
unexplained. The original 36 cases also passed on a later run before the split.

### Stage 2.2: Remove device restart and synthetic recovery coverage

- [x] Remove simulated device invalidation from renderer and GPU scenarios.
  Preserve normal release, shader reload, manual retry and pixel checks.
- [x] Drop restart-only expectations in owner shutdown tests. Keep drain,
  late release, wrong-owner rejection and failure safety. Exercise Metal
  ownership once per configuration without a device recreation requirement.
- [x] Verify affected targets on available hosts and record platform gaps.
  Leave runtime APIs, cold-start measurements and device sharing untouched.

Removed the device-only slot and queued recovery cases. Shader reload,
manual retry and camera cuts still exercise real invalidation paths. GPU Scene
checks growth, patches and reuse without forcing a release between frames.
Render and RHI owners can stop without being restarted for fixture teardown.
Metal buffer, view, pipeline and layer ownership run once per mode. Cooked
Metal preparation uses one threaded device after retiring the compiler.

Win64 Debug MSVC `Win64-Debug-DurinEditor`, `7d49d2135` plus Stage 2.2,
GeForce GTX 1060. All 596 cases in ten affected ordinary targets passed
with no skips. Verified unique registration of 351 sources in the Windows
configuration. Built `DirectionalShadowBaselineVulkanTests` without running
GPU qualification. Reviewed the Metal changes and shared scene header on
Windows. Native macOS compilation and execution remain unverified.

### Stage 2.3: Remove historical implementation constraints

- [x] Replace former capacity limits, fixed page counts and hard-coded
  translation partitions with observable growth, reuse and boundary checks.
- [x] Review duplicate internal termination and diagnostic probes. Preserve
  supported error behavior and tests driven by ordinary inputs.

Pipeline tests check key identity, shared pending requests and live byte
accounting with small inputs. Translation tests set an explicit budget and
check exact fits, oversized lists and replay order. Vulkan timing tests cross
the capacity reported by the public snapshot and verify slot reuse. Removed
duplicate synthetic termination probes while retaining the RHI failure
policies and invalid pipeline input coverage.

Win64 Debug MSVC `Win64-Debug-DurinEditor`, `ff748777d` plus Stage 2.3.
All 342 cases passed with no skips across `RHIPipelineCreationTests` (20),
`RHICommandListTests` (199) and `VulkanRHIIntegrationTests` (123).

### Stage 2.4: Simplify execution variants and backend teardown

- [x] Keep inline and threaded variants for synchronization, thread affinity
  and representative parity. Consolidate redundant rendering matrices.
- [x] Remove duplicate backend unload and shutdown operations after verifying
  ownership and failure rollback. Leave shared devices for Stage 3.

Run format, copy, sampling and descriptor variants on threaded execution.
Keep both modes for representative draws, replay synchronization and lifetime
checks. Vulkan compute compares modes on the default queue and exercises each
queue override once. Qualification matrices across backends remain intact.

The scoped Vulkan device owns exit and execution-mode restoration. The fixture
checks module unload without retrying it. RHI owns module release on exit and
failed initialization. Metal uses its exit guards at scope end and keeps early
exit where assertions or platform cleanup depend on it. No new device sharing.

Win64 Debug MSVC `Win64-Debug-DurinEditor`, `2633ad4fe` plus Stage 2.4.
Both direct targets ran once in default order without filters. All 123
`VulkanRHIIntegrationTests` cases (inline and threaded) and nine CPU
`RHIInitializationTests` cases passed without skips. Reviewed Metal changes
statically. Building and running `MetalRHIHeadlessTests` requires macOS.

### Stage 3: Introduce the RHI environment and verify device reuse

- [x] Use Stage 1 Task support where required. Keep device-only tests
  independent of Stage 2 asset services. Extract isolated acquisition and
  rollback from the scoped Vulkan helper. Keep backend and presentation
  admission in adapters. Verify inline and threaded operation, partial
  startup, early return, teardown order and restoration in the next case.
- [x] Only after isolated runs pass, reproduce the transfer arena suite's
  single device lifetime across its two cases. Compare with fresh devices,
  then migrate one compatible pair previously using separate devices.
  Keep backend selection and supported failure paths isolated. Device
  restart within a running application is outside the runtime contract.
- [x] Run each pair alone, together, reversed and repeated in one process.
  Require unchanged assertions, one device lifetime per compatible
  suite iteration, clean release at suite exit and zero residual owned work. Reject incompatible
  requests before mutation. Keep unverified configurations isolated.

The scoped owner acquires Task for threaded execution, restores the prior
execution override and releases the device before owned workers. Nested
acquisition fails before startup. The Vulkan adapter checks the selected
backend. Only the viewport test acquires a presentation window and restores
the previous application after RHI exit. Production startup is unchanged.

Windows sharing is restricted to two fixed inline, headless suites without
shader inputs. Each suite iteration owns its own device. A failed case
retires the scope. Waiting for idle alone left two queued deletions and a
64-byte upload range. After frame completion and reference release, reclaim
completed ranges and collect deferred deletes. Require completed submissions,
zero pending retirement and no live arena bytes before reuse.

Win64 Debug MSVC `Win64-Debug-DurinEditor`, GeForce GTX 1060, direct host,
`e09f03f85` plus Stage 3. Fresh devices passed the full 123-case Vulkan
target before enabling reuse. Final default-order runs passed all 11 CPU
`RHIInitializationTests` and 123 `VulkanRHIIntegrationTests` cases once
without skips, covering inline and threaded execution. Each case in
`FVulkanTransferArenaIntegrationTests.*` and `FVulkanLogicalSubmissionTests.*`
also passed individually and each suite passed alone. Both suites passed
together in one process with GoogleTest shuffle seed 7 and repeat 3. Logs
confirmed both orders for each pair. Other hosts retain per-case ownership.
Native macOS compilation and execution remain unverified.

### Stage 3.1: Decouple Vulkan device selection from the startup surface

- [x] Select the device and graphics queue using platform presentation
  support without a surface. Keep headless selection independent of WSI
  queries and retain Vulkan on macOS, including MoltenVK.
- [x] Preserve real surface validation after selection and at swapchain
  creation. Keep startup failure rollback and viewport adoption intact.
  Exercise candidate selection, headless and windowed Vulkan, and bounded
  application startup and shutdown. Record unavailable host coverage.

Windows queries Win32 support before a surface exists. macOS uses the
Vulkan WSI guarantee for Metal layers. The selected queue must still pass
the real surface check before capability publication. An incompatible
surface fails startup without a second device selection. The startup
candidate remains until Stage 3.3 can propagate viewport failure.

Win64 Debug MSVC `Win64-Debug-DurinEditor`, GeForce GTX 1060,
`16cfe5e20` plus Stage 3.1. All 123 `VulkanRHIIntegrationTests` cases
passed once in default order on the direct host, including inline
presentation and headless execution. The isolated threaded Vulkan
`FLaunchStartupCharacterizationTests.BoundedTickExitUsesNormalApplicationShutdown`
case passed once with normal module shutdown and unload. No skips.
Reviewed macOS Vulkan statically. Native macOS build and presentation
validation remain outstanding.

### Stage 3.2: Move Metal layer ownership to viewports

- [x] Create the Metal device and queue independently of the startup window.
  Acquire and validate the layer when creating the viewport. Keep AppKit
  layer installation on the main thread and share the platform target with
  Vulkan. Remove Metal startup layer and window identity state.
- [x] Preserve explicit backend selection and cooked shader library constraints.

Metal now obtains a typed layer only during viewport creation. The Cocoa
window installs one presentation layer for Metal and Vulkan. Metal viewport
tests initialize the device before creating the layer and retain invalid
target, resize, recreation and release coverage.

Win64 Debug MSVC `Win64-Debug-DurinEditor`, `e4ce343bf` plus Stage 3.2.
All 123 direct `VulkanRHIIntegrationTests` cases passed in default order
once (inline and threaded). The isolated threaded Vulkan
`FLaunchStartupCharacterizationTests.BoundedTickExitUsesNormalApplicationShutdown`
passed once. Reviewed both macOS paths statically. Native Metal and macOS
Vulkan build, presentation, resize and shutdown remain unverified.

### Stage 3.3: Unify viewport creation and propagate presentation failures

- [x] Create the first and later Vulkan surfaces through the same viewport
  path. Validate the provisioned queue against each surface. Distinguish a
  permanent rejection from a temporarily unavailable drawable or extent.
- [x] Propagate primary viewport failure through Mona to Launch. Avoid
  registering a failed viewport or disturbing existing views. Remove the
  startup candidate and adoption flags. Do not restart a live device or
  switch backends after device publication.

Each Vulkan viewport creates its own surface. Mona publishes a viewport only
after successful creation. Launch receives primary failures. A threaded
two-window test rejects an unregistered target, then creates the detached
view on the existing device and checks that the primary view still works.

### Stage 3.4: Simplify RHI startup and migrate callers

- [x] Remove concrete window arguments from device startup across RHI,
  Launch, backends and tests. Retain the platform extension requirements
  for windowed Vulkan and a window-independent headless path. Keep automatic
  macOS editor fallback confined to device initialization.
- [x] Migrate all workspace consumers, remove obsolete setup and update
  contracts. Validate the shared API build, CPU lifecycle, headless,
  primary and detached viewports, and normal application shutdown on Win64.

`RHIInit()` defaults to windowed startup before window creation. Headless
callers select `ERHIInitializationMode::Headless` without a hidden window.
Stages 3.3 and 3.4 migrated the shared API and its consumers together.

Win64 Debug MSVC `Win64-Debug-DurinEditor`, GTX 1060, `8ed1ff4bd` plus
Stages 3.3 and 3.4. The `all` build and 139 ordinary test targets passed
once in default order with four test jobs. After the final presentation
error handling and dual-window changes, the build and direct runs passed
once in default order, covering 124 `VulkanRHIIntegrationTests` cases
(inline and threaded), seven `EditorGridVulkanTests` cases and the isolated
threaded `FLaunchStartupCharacterizationTests.BoundedTickExitUsesNormalApplicationShutdown`.
Eleven additional targets including RoadWeaver compiled without running
qualification workloads. At `8a762f97f`, `Win64-Debug-DurinGame` also
built both Game-only consumers, `MaterialCookGameDrawTests` and
`CookedWaterBodiesDemoVulkanTests`. Neither cooked workload was run.

### Stage 4: Introduce Rendering and Editor environments

- [x] Compose Stages 1–3 as required. Migrate a rendering fixture and an
  editor workflow. Keep non-rendering editor cases GPU-free. Preserve
  application-host admission and separate resize and presentation tests.
- [x] Keep rendering threads, renderer instances and mutable scene state
  local to each case initially. Drain commands and GPU work, release
  resources and join rendering before releasing the device. Remove local
  setup now covered by the environments.
- [x] Verify filtered, reordered and repeated runs restore frame, queue,
  callback and editor state. Check RoadWeaver executor ownership, Sandbox
  module teardown and Metal mode switching on the applicable hosts.
  Preserve qualification isolation.

Rendering flushes scene work, shuts down the optional renderer, drains GPU
work and deferred resources, joins the render thread and restores the render
frame counter before device exit. EditorGrid checks frame, application and
callback state at teardown. RoadWeaver checks executor availability between
cases and shutdown after the terminal compiler shutdown. Editor tool and
subsystem fixtures share host ownership code and check `GEditor` at both
boundaries. Startup and destruction tests still control those transitions.

Win64 Debug MSVC `Win64-Debug-DurinEditor`, GTX 1060, `078120796` plus Stage 4.
Direct default-order runs passed `EditorOperationTests` (371),
`RoadEditorIntegrationTests` (10) and `SandboxGameplayTests` (15) once.
Sandbox logs confirm Engine, Sandbox and DDC shutdown. The following
selections passed three shuffled iterations in one process per target,
starting at GoogleTest seed 7. Both hardware targets used threaded Vulkan.

- Direct `EditorOperationTests` with `FEditorToolTests.*:FEditorSubsystemTests.*`
  (73 per iteration, no device initialization).
- Direct `EditorGridVulkanTests` (seven per iteration).
- Whole-target CTest qualification `RoadViewportQualificationTests` (two
  per iteration with the original resource locks).

Fresh direct processes also passed each of these filters once in default
order. The two rendering cases used inline Vulkan.

- `FEditorGridVulkanTests.WindowBackedPresentPreservesDisplaySettingsAcrossResizeAndToggles`
- `FEditorGridVulkanTests.ReversedZGridRemainsStableAcrossCoplanarRotatedViews`
- `FEditorToolTests.ServiceOnlyHostStartsReadyAndKeepsToolsAvailableDuringPlay`
- `FEditorSubsystemTests.ConstructionCannotReplaceActiveEditorAndActivationIsExclusive`

Reports are under `Build/NativeTestResults/Stage4*.xml`. Native Metal mode
switching was reviewed statically and remains in the deferred host checks.

### Stage 5: Finish migration and retire superseded helpers

- [x] After Stages 1–4, reconcile the inventory with current Engine, Sandbox
  and RoadWeaver registrations. Record each remaining target's environment
  or reason for manual isolation. Migrate compatible consumers and remove
  unused helpers after checking all three projects.
- [x] Remove the runner's fallback scheduler shutdown only after every
  owner joins workers before logging stops. Verify normal exit, skipped
  cases, failed setup and death-test children. Confirm pure Core targets
  still acquire no optional services.
- [x] Compare the same surviving selection before and after migration.
  Record costs only with retrievable samples. Verify discovery, explicit
  selection, consumer builds and changed lifecycle paths across supported
  hosts. Record outstanding platform gates and keep unverified paths isolated.
  Document proven choices and isolation rules in
  [native test authoring](../../../Development/Build/NativeTestAuthoring.md).

Task ownership moved from implicit Engine startup and runner shutdown to
target registrations, suite fixtures and case scopes. Object-only targets
use the object registration. CPU queues and hardware rendering have
separate scopes. One scoped variable override replaces both editor and
backend helpers. The renderer owner also replaces geometry cleanup guards.
No production hooks or new execution modes were introduced.

During exit validation, the texture-reference fixture left workers running.
Its CPU queue now owns them. Starting workers for every EditorOperation
child interfered with two import shutdown contracts, so these children stay
scheduler-free. AssetPackage retains shared assets but separates load workers
from saves with a game executor. Texture yields its target workers to the
offline cooked suite. Both preserve real failure and shutdown checks.

Windows MSVC Debug, `d98169291` plus Stage 5, GTX 1060. The Editor
baseline and final `test all --test-jobs 4` both passed the same 139
CTest registrations once in default order (137 ordinary targets plus
discovery policy and runtime closure). Compared sorted registration names
in `Build/NativeTestResults/Stage5Before.xml` and `Stage5Final.xml`.
CTest wall times were 260.68 s and 268.40 s respectively, excluding build.
These are single observations, insufficient to establish a performance
change. The corresponding logs under `Build/.agent-state/logs` are
`20261217-185910-839313-37528-ctest.log` and
`20261217-193903-568702-35312-ctest.log`.

A temporary CoreConcurrency fixture acquired workers and then either
skipped or requested zero workers in setup. The latter produced the
expected setup exception. Both teardowns and a following case observed
a stopped scheduler (`Stage5Probe.xml`). Removed the probe and the
temporary exit diagnostic. Direct EditorOperation (371) and RenderContract
(305) runs passed with the diagnostic, including import shutdown children.
Direct AssetPackage (265), Texture (155) and TextureCookIntegration (4)
runs passed after separating their worker lifetimes.

Direct CoreUtility passed 123 cases without optional service startup.
Isolated package cases passed for scheduler-free async load failure, file
reads after shutdown and async save capture (`Stage5Isolate.xml`). Direct
Texture cooked-base and resource-lifetime suites passed two shuffled
iterations of four cases starting at seed 7. RoadViewport passed as a
whole-target Vulkan qualification (`Stage5Road.xml`). No timing
qualification was run.

Game compilation exposed editor-only inputs. Compatibility audit,
offline mesh authoring and the GPU Scene material compilation check
now require Editor. WaterSurfaceRenderingVulkan uses authored material
compilation in all four cases, so the declaration excludes Game instead
of registering an empty executable. Package cook preparation needs the
Editor target platform and ShaderBuild. Keep the shared object checks in
Game while limiting cook steps and editor-only registration to Editor.
The Game material case selects cooked shader data in an empty fixture
directory to exercise a missing program. The launch wait test supplies
valid source Game roots before testing an invalid process wait.

Win64 Debug Game `test all --test-jobs 4` passed all 63 registrations
once in default order (`Stage5Game.xml`), including both framework gates,
Sandbox and RoadWeaver. Built all qualification and characterization
targets separately (26 Editor and 13 Game). After the Game corrections,
reused the unchanged Editor results and reran AssetPackage (265),
RendererSceneContract (185), WaterSurfaceRenderingVulkan (4) and
LaunchProcessBoundary (4) directly in default order. All passed. The
265 Editor package case names matched before and after the Game guards.
The three isolated package cases passed again. See `Stage5Recheck*.xml`
and `Stage5IsolatedRecheckAssetPackageTests.xml` under `Build/NativeTestResults`.

### Stage 6.1: Decouple World service registration

- [x] Starting from Stage 5, remove process-wide collision debug registration
  from Engine bootstrap and ordinary World creation. Register the subsystem
  before initializing the Worlds in the five cases that observe it.
- [x] Retire the shared registration helper. Check affected World, physics,
  spline and property targets together and the debug cases individually.
  Preserve production subsystem registration and asset initialization.

The five local registrations cover preview lifetime, PIE isolation, World
subsystem state, physics snapshots and spline mesh queries. The reflected
property case only needs the property metadata. Win64 Debug Editor, MSVC,
`208ecf3b5` plus 6.1: all six cases passed in separate processes. The
same four targets passed in full with 6.2. The three World cases passed
together twice in shuffled order starting at seed 7.

### Stage 6.2: Remove redundant initialization from existing environments

- [x] After 6.1, remove repeated bootstrap from cases already covered by
  AssetBuild or a verified target or suite owner. Check shared fixtures across
  all consumers. Preserve explicit restarts, child setup and cooked transitions.
- [x] Check isolated selection, repeated execution and affected consumer builds.
  Exercise the ordinary Editor selection because the common Engine header
  reaches unrelated targets through shared fixtures. Check Game consumers
  separately where the environment differs. Keep macOS qualification deferred.

The Engine helper now delegates to the asset bootstrap. Direct call sites
fell from 920 to 721 across Engine test sources and headers. Five owners
call the asset bootstrap explicitly. The texture shutdown child retains
object thread identity refresh. Removed repeated module loads and compiler
startup checks where the environment already provides them. Shared material
and thumbnail helpers still used by mixed targets retain their required
setup. No transaction or reflection suite was reclassified.

MSVC Win64 Debug, `208ecf3b5` plus 6.1–6.2. The Editor ordinary run
passed the same 139 registrations as Stage 5, once in default order with
four slots. Ten isolated cases passed across ContentBrowserWorkflow,
Texture, StaticMesh, MaterialPackage, SceneImport, SkyBox,
MaterialCompileLifecycle and Thumbnail. Two content browser and four
texture cases also passed two shuffled iterations starting at seed 7.
Reports are under `Build/NativeTestResults/Stage6*.xml`. Repeat logs
under `Build/.agent-state/logs` start with `20261217-201434`,
`20261217-201437` and `20261217-201440`.

Win64 Debug Game passed direct default-order runs of AssetCompilingManager
(1), CookedMeshLoading (11), RendererSceneContract (184) and
VolumetricCloudSceneContract (7). Built the affected qualification targets
(10 Editor and two Game). No timing or native macOS runs were performed.

### Stage 6.3: Verify object-only transaction and reflection fixtures

- [x] After 6.2, start with transaction records, object events and arrays.
  Verify class defaults, undo and property edits without asset startup.
  Keep mixed hosts and asset-dependent siblings separate.
- [x] Run candidates alone and with siblings before adopting Object more broadly.

The 24 record, object event and array cases passed together and in separate
processes. Expanded `EditorObjectTests` to 159 transaction cases and 104
reflection, editor action and property cases. The shared World fixture no
longer starts Asset. Component lifecycle tests retain that setup in their
mixed World host. The soft reference save, unload and redirect case moved
to `FSoftObjectPropertyViewTests` in `EditorPropertyTests`. The two original
targets retain 212 operation and 12 property cases, preserving all 487.

The first 228-case run revealed automatic DDC startup through Engine.
The generated main now skips it only for `ENVIRONMENTS object` alone.
Deployment and other selections are unchanged. AssetEditorDataTests,
AssetImportDataTests and EngineGarbageCollectionTests passed directly
without automatic DDC. A temporary teardown check confirmed that the
263-case target ended with Asset uninitialized and workers stopped.
Removed the check before isolation and shuffle runs.

MSVC Win64 Debug Editor, `03ccb8b2e` plus 6.3. All 263 cases passed in
separate processes and in two shared-process iterations (seeds 7 and 8).
See `Build/NativeTestResults/Stage63*.xml` and the repeat log starting
with `20261217-203154` under `Build/.agent-state/logs`.
Ordinary runs with four slots passed 140/140 Editor and 63/63 Game
registrations. The new Editor-only target brings the source total to 179
and the Win64 Debug registries to 164 Editor and 74 Game targets.
Generated mains skip automatic DDC in all 11 Editor and 9 Game Object-only
targets. Native macOS validation remains deferred.

### Stage 6.4: Select Asset for uniform test targets

- [x] After 6.3, expose the existing Asset environment as `ENVIRONMENTS asset`.
  Reject conflicting bootstrap choices and keep worker policy explicit.
- [x] Migrate compatible authored consumers. Verify initialization before
  class defaults, release order, discovery and both Editor and Game builds.

Asset uses the existing `FAssetEnvironment` to initialize names and the
authored loader before class defaults. The declaration rejects Object with
Asset and duplicate owners with AssetBuild. Each combination registers
Task, Asset and optional builder modules in one translation unit, in that
order. GoogleTest reverses it for teardown. MaterialRuntime retains
synchronous publication without automatic compiler startup.

35 Engine targets select Asset, including three Metal-only declarations.
24 request shared default workers. The other 11 retain local workers or
need none. RoadSceneIntegrationTests selects Asset in Game and AssetBuild
in Editor. Removed 521 direct bootstrap calls from migrated cases and
fixtures. Keep custom host teardown, runtime switches, mixed headers and
process-specific setup separate until 6.5.

MSVC Win64 Debug, `bda0e55c9` plus 6.4. Default-order ordinary runs
with four slots passed 140/140 Editor and 63/63 Game registrations,
including discovery, runtime closure and ordinary Vulkan integration.
Checked generated links for both presets and the loader-before-classes
sequence in `FAssetEnvironment`. Built all eight affected Windows Editor
qualification targets and Game SplineQualificationTests. No qualification
execution or native macOS build was performed.

Four Editor cases passed individually in fresh processes, one per
registration variant. The filters were
`FPackageAssetTests.RedirectorsRoundTripAndResolveWithoutLoading`,
`FSoftObjectPropertyViewTests.SoftObjectStateInspectionDoesNotLoadUntilRequested`,
`FTextureCubeDetailsTests.ReadsTextureCubeDetailsFromRegistryWithoutPackage`
and `FMaterialDependencyTests.ScopedResultsSurviveLaterQueriesAndFilterRetiredMaterials`.
Reports are under `Build/NativeTestResults/Stage64*.xml`. Logs starting
with `20261217-205726` and `20261217-205733` under `Build/.agent-state/logs`
show Asset stopping before the shared scheduler. Suite-local workers
retain their own scope.

### Stage 6.5: Retire the legacy Engine bootstrap

- [x] After 6.4, resolve remaining shared header, mixed suite and child
  dependencies. Remove `InitializeDObjectSystem()` after checking all projects.
- [x] Verify ordinary selections, isolated lifecycle cases and conditional
  consumer builds. Update the authoring guide and record outstanding host gates.

Removed the Engine wrapper and checked Engine, Sandbox and RoadWeaver.
Shared material expressions, scene and preview harnesses and thumbnail
data builders now use their caller's environment. CookedMeshLoading,
TextureThumbnail and TextureCookIntegration select Asset. Texture cook
retains local worker lifetimes. Mesh shader, directional shadow and
GBuffer environments pair Asset setup with teardown after compilation.
The mesh cook case retains its explicit runtime switch.

Texture file import starts assets only for import and save paths.
Material shader reload binds scratch paths before asset startup. The
texture editor exit child refreshes thread identity and shuts assets
down before stopping workers and calling `std::_Exit`.

MSVC Win64 Debug, `af95c9bb8` plus 6.5, direct host. Editor discovery
timed out during parallel linking at 18 jobs. The incremental build
passed at four jobs without changing the timeout. The default-order
Editor run passed 140/140 registrations with four test slots, including
Vulkan mesh preparation, material rendering and mesh PSO precaching.
Built the ten affected Editor qualification targets.
Game passed 63/63 registrations in one default-order run with four slots.
Both Game qualification consumers, CookedWaterBodiesDemoVulkanTests and
SplineQualificationTests, built successfully. Reports are under
`Build/NativeTestResults/Stage65*.xml`. Qualification execution and
native macOS validation were outside this Windows run.

Eleven Editor cases passed once each in separate processes with one slot
and no skips. Filters within each target were

- TextureThumbnailTests — `FTextureEditorPreExitDeathTest.RetiresImportActionsBeforeModuleShutdown`
  and `FTextureAssetEditorTests.DefinitionCreatesAndReusesRealTextureEditorsWithSeparateViewIdentity`.
- TextureCookIntegrationTests — all four cases.
- TextureImportWorkflowTests — `FTextureImportQueueTests.ShutdownDrainsRetryAfterWriteFailure`
  and `FTextureFileImportTests.GrayscalePngAndJpegPreserveSourceSamplesAcrossSaveAndLoad`.
- CookedMeshLoadingTests — `FCookedMeshLoadManagerTests.BlockingRetryRetiresCancelledQueuedAndReadingUpdates`
  and `FCookedMeshLoadManagerTests.StoppedSchedulerTerminatesUpdateWithoutRetry`.
- ThumbnailTests — `FAssetThumbnailFixtureTests.CreatesVersionedRenderedAssetFixtures`.

## Validation and evidence

Follow [build ownership](../../../Agents/BuildAndRun.md) and
[test selection and result reuse](../../../Agents/Testing.md#choose-execution).
Use CPU doubles for rollback and ownership first. Select actual GPU integration
for changed device behavior. Preserve explicit application-host and qualification
gates. A shared runner or registration change with unbounded impact requires
broader coverage because it can break discovery or startup in unrelated targets.

For each batch record revision, platform, configuration, target and filters,
host, backend, execution mode, order, repetitions, results and unresolved gates.
Keep raw inventories, phase samples and logs under ignored `Build/` or in CI.
Reuse results only when relevant inputs still match the final state.

## Deferred macOS qualification

Only static review was possible on Windows. Keep unverified configurations
isolated under the existing sharing policy. When a Mac is available, use the
[application host workflow](../../../Development/Build/NativeTests.md) in a graphical
login session with `DURIN_ENABLE_APPLICATION_TESTS=ON`.

- [ ] Build and run `MetalRHIHeadlessTests`, `MacOSWindowLifecycleTests` and
  `VulkanRHIIntegrationTests`. Verify headless startup for Metal and Vulkan
  and the inline/threaded transition in
  `FMetalRHIHeadlessTests.DeviceAndSingleQueueInitializeInBothExecutionModes`.
- [ ] Verify primary and detached window presentation, resize and shutdown
  with both backends on macOS. Include real Cocoa windows because standalone
  layer tests cannot verify window integration.
- [ ] Rebuild the Apple-only async pilot and Metal qualification targets.
  Exercise the scoped backend and execution overrides, pending readback
  shutdown, cooked scene preparation, sky lighting and scene rendering.

## Stage 5 target inventory

This Stage 5 snapshot supersedes the Stage 0 batch table. It covers
all 178 distinct `durin_add_native_test` declarations, including conditional
and qualification targets (Engine 173, Sandbox 1, RoadWeaver 4). The
Win64 Debug Editor and Game registries contain 163 and 74 targets with
166 distinct names. The remaining declarations depend on platform, host or
Python configuration. CTest discovery and closure checks are separate gates.

Each row gives the primary environment or isolation reason. Optional DDC,
authored shaders and host admission still follow the target declaration.
A target in a mixed row need not start every service in every case.

| Environment or isolation | Targets |
| --- | --- |
| Object (child processes refresh identity locally) | AssetEditorDataTests, AssetImportDataTests, AssetMetadataQueryTests, CoreObjectReplacementTests, CoreObjectTests, CorePropertyValueSnapshotTests, CoreTransactionContractTests, EngineGarbageCollectionTests, PackageLinkerContractTests, PackageRegistryContractTests |
| AssetBuild (RoadScene uses Asset in Game) | AssetEditorFamilyTests, ContentBrowserWorkflowTests, EditorRenderingTests, MaterialEditorInteractionTests, MaterialThumbnailTests, PhysicsSceneTests, RoadEditorIntegrationTests, RoadSceneIntegrationTests, SkyBoxTests, SplineTests, StaticMeshThumbnailTests |
| Task with Engine or Editor services, selective builders and CPU queues | AssetCompilingManagerTests, AssetDetailCustomizationTests, CookedMeshLoadingTests, DerivedDataTextureQualificationTests, EditorPropertyTests, MaterialCompileLifecycleTests, MaterialCompileShutdownTests, MaterialCompilerTests, MaterialCookTests, MaterialEditingPersistenceTests, MaterialFunctionTests, MaterialGraphEditingTests, MaterialQualificationTests, MaterialRuntimeTests, MaterialShaderReloadTests, SplineQualificationTests, TextureCompressionQualificationTests, TextureThumbnailTests, ThumbnailTests, ViewportTests, VolumetricCloudSceneContractTests, WorldTests |
| Asset and scoped cooked configuration or module teardown | AssetCookTests, AssetReferenceStoreTests, MaterialGamePreparationTests, SandboxGameplayTests |
| Asset runtime restart, catalog or publication isolation | AssetRuntimeLifecycleTests, PackageBulkQualificationTests, PrimaryAssetTests |
| Task, scoped or suite, with optional Asset or compiler | AssetCompatibilityAuditQualificationTests, AssetPackageReloadTests, AsyncTaskPilotQualificationTests, CookFunctionalTests, DerivedDataCacheTests, MaterialPackageTests, RenderShaderBuilderTests, RenderShaderCacheTests, SceneImportTests, ShaderBuildQualificationTests, StaticMeshBuildQualificationTests, StaticMeshMaterialTests, StaticMeshPreparationTests, StaticMeshTests, TextureImportWorkflowTests |
| Mixed Asset and Task, separate offline or shutdown cases | AssetPackageTests, TextureTests |
| Manual worker policy, shutdown, persistence or unload | AsyncTaskPilotLifecycleTests, CoreConcurrencyQualificationTests, CoreConcurrencyTests, DerivedDataBuildTests, DynamicDllUnloadFailureQualificationTests, DynamicDllUnloadQualificationTests, PackagePersistenceTests |
| CPU render queue or doubles, local worker and shutdown checks | RHICommandListTests, RHIPipelineCreationTests, RHIThreadTests, RenderContractTests, RendererSceneContractTests |
| RHI entry, queue or device lifetime, exclusive except qualified suites | MetalRHIHeadlessTests, RHIInitializationTests, VulkanCreationQualificationTests, VulkanQueueQualificationTests, VulkanRHIIntegrationTests |
| Rendering with explicit Task owner | DirectionalShadowBaselineVulkanTests, MaterialCollectionRenderQualificationTests, MaterialCreationQualificationTests, RoadViewportQualificationTests, WaterSurfaceRenderingVulkanTests, WaterZoneVulkanTests |
| Rendering with separate device, queue and Task transitions | TextureCookIntegrationTests |
| Scoped Rendering and case-local scene or presentation | AssetPackageReloadVulkanTests, CookedWaterBodiesDemoVulkanTests, EditorGridVulkanTests, GBufferQualificationTests, GPUSceneVulkanTests, HDRDisplayMappingQualificationTests, MaterialCookGameDrawTests, MaterialRenderingVulkanTests, MaterialSceneTexturesVulkanTests, MeshPSOPrecacheVulkanTests, MetalCookedScenePreparationTests, MetalSceneQualificationTests, MetalSkyLightingTests, PostProcessVulkanTests, RendererResourceReloadVulkanTests, SceneImportVulkanTests, SkyBoxVulkanIntegrationTests, StaticMeshRenderPreparationQualificationTests, StaticMeshRenderPreparationVulkanTests, ThumbnailVulkanTests, VolumetricCloudQualificationTests, VolumetricCloudSceneVulkanTests, VolumetricCloudVulkanTests |
| Editor, Asset and local host or child process as needed | ContentBrowserDataTests, EditorAssetWorkflowTests, EditorHostToolTests, EditorOperationTests, EditorShellTests, LevelMutationTests, MCPIntegrationTests, MCPPythonJobTests, PythonReflectionIntegrationTests, PythonRuntimeUnavailableTests, PythonScriptPanelTests, PythonToolIntegrationTests |
| Dedicated process, host, window or runner protocol | DeploymentBootstrapTests, LaunchProcessBoundaryTests, LaunchStartupCharacterizationTests, MacOSProcessCrashHandlerTests, MacOSWindowLifecycleTests, NativeTestApplicationExecutionTests, NativeTestApplicationHostTests, NativeTestIsolationCharacterizationTests, NativeTestIsolationProbeTests, NativeWindowModalLoopTests, PlatformProcessContractTests, WindowsProcessCrashPolicyTests |
| Native Metal device for compiler checks without engine RHI | MetalShaderQualificationTests |
| Shader modules, library or cook only | MetalShaderCookIntegrationTests, RenderShaderContractTests, RenderShaderCookIntegrationTests, RenderShaderCookedLibraryTests, ShaderFormatTests |
| Core host and local module fixtures | AssetBulkContainerTests, AssetImportTests, AssetSaveReadinessTests, CoreFileSystemTests, CorePropertyChangeTests, CoreToolTests, CoreUtilityTests, EditorHierarchyTests, EngineFrameTimingTests, EngineViewportHeaderTests, ExternalToolTests, FileDialogContractTests, GameExportContractTests, HTTPServerLifecycleTests, ImageCodecTests, InputActionTests, LaunchArgumentTests, LaunchStorageTests, MCPCodecTests, MetalBindingPlanTests, MonaCoreBoundaryTests, MonaViewportTests, PackageWriterContractTests, PhysicsQualificationTests, PlatformLibraryContractTests, PluginResolutionTests, RDGQualificationTests, RHIResourceTransitionValidationTests, RHIResourceViewValidationTests, RHITransferValidationTests, RendererRDGAllocatorTests, RoadGraphContractTests, SlowTaskTests, TargetPlatformTests |

### Retained test access

| Access | Consumer and reason |
| --- | --- |
| AsyncFileTestSupport, LockForTests, WithLockedAsyncFile | FileHelperTests holds a real file mutex while coordinating cancellation. |
| ModuleTestSupport and FModuleTestHarness | ModularFeatureTests installs and retires a started module with actual registrations. |
| MountPathTestSupport, FScopedMountRegistryFixture, RegisterMountPointForTests | AssetMetadataQueryTests, PackageRegistryTests and package fixtures isolate writable roots and mount ownership. Cache overrides use the public FPaths::SetDerivedDataCacheDir. |
| ReleaseClassDefaultObjectForTests, SetAsyncSaveLimitsForTests | ReflectionTypeTests and viewport modes retire a class default object. PackagePersistenceTests checks operation and byte limits. |
| ResetCacheDiagnosticsForTests, ResetServiceForTests, ResetShaderCompilerForTests, ResetShaderRuntimeInventoryForTesting | DerivedDataBuildTests, MaterialCompileLifecycleTests and RenderShaderCookedLibraryTests isolate counters, compiler state, module caches and runtime libraries. |
| RHIInitWithBackendForTests, CompileForTesting, FRDGBuilderTestAccessor | RHIInitializationTests supplies a CPU backend. RDG and GPUScene tests inspect compilation, retirement and resource usage without requiring presentation. |
| SetAsyncCacheForTests, SetStaticMeshAsyncCacheForTests, SetTextureAsyncCacheForTests | Physics cooking, StaticMeshTests and AsyncTaskPilotLifecycleTests control cache ownership, latency and shutdown. |
| SetStaticMeshCompilationHooksForTests, SetTexture2DCompilationPhaseHookForTests, GetTexture2DCompilationDiagnosticForTests | StaticMeshTests, TextureTests and AsyncTaskPilotLifecycleTests observe and synchronize build, cache and publication phases. |
| SetMaterialCompileStartHookForTests, ClearCachedExpressionSourcesForTests, IsSourcePathIndexedForTests | Material compile, package and reload cases coordinate real compilation and inspect invalidation. Rendering tests compare fallback counter snapshots. |
| SetEntryStatusQueryForTesting, GetAssetReferenceCountForTesting | ContentBrowserModelTests counts visits, gates asynchronous scans and observes reference release. Production capture forwards the query to file discovery. |
| GetTrackedTaskCountForTesting, WaitForTasksForTesting | SourceImageThumbnailTests and AssetThumbnailContractTests observe and drain outstanding work. |
| SetPickingBackendForTesting, SetBackendForTesting | SplineViewportTests and ViewportTests route synchronous hit maps through the viewport client to picking. |
| Physics scene, static mesh, texture cook and world friends | PhysicsSceneTests and PhysicsQualificationTests read bounds, counters and sizes. CookedMeshLoadingTests, TextureCookTests and ComponentMutationTests inspect pending work, cooked data and level membership. |
| Rendering and material friends | MeshPassProcessorTests, GPUSceneTests, RendererSceneContractTests and AssetPackageReloadVulkanTests check draw input, culling, readback, scene state and uniform data. MaterialProxyTestAccess submits invalid IR through the normal compiler. |
| Gameplay and host friends | NativeGameplayCoreTests, InputActionTests and SandboxGameplayTests inspect engine, controller and action state. EditorToolTests, ConsoleToolAdapterTests, EditorHostToolTests, MCPIntegrationTests and PythonScriptPanelTests observe host, window, map, transaction and endpoint state. |
| Editor model and toolkit friends | ContentBrowserDataTests and panel tests inspect source and selection state. Material editing, preview, function, graph and asset editor family cases inspect documents and toolkit lifetimes. ThumbnailTests manages scoped renderer registrations. |

Keep explicit error values passed to error aggregation APIs, negative cache
records, queue completion states and public cancellation requests as protocol
inputs. Retain setup failures and assertion guards that diagnose a broken
fixture. These require no production switch.

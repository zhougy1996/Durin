# NativeTestRuntime Plan

Summary: Complete repository-wide test cleanup before introducing shared native runtime ownership and verified case isolation.

Last reviewed: 2026-12-17

Status: Active
Completed:

## Current Status

Stage 0 is complete. All nine batches passed the Windows cleanup gate.
Stage 1 is ready and has not started. Use the
[final inventory](#stage-0-target-inventory) for migration and the
[audit results](#batch-09-evidence) for coverage. The initialization survey
records the earlier tree at `8ddfe2b2d`. Preserve failures reachable through
ordinary inputs, configuration or API ordering. Keep production error handling
independent of test controls.

### Batch 0.1 evidence

Baseline `bf2355671`, Windows MSVC x64, `Win64-Debug-DurinEditor`, direct
host, default order, one whole-target run per revision. Compare GoogleTest
XML names and completed results under `Build/NativeTestResults/` using
`Init`, `Command` and `NativeRuntime` with `Before.xml` and `After.xml`.
Count successful scheduler startups from `Task scheduler initialized:` in
the corresponding process logs under `Build/.agent-state/logs/`.

- Keep `EngineViewportHeaderTests` (viewport, Core and Engine). Its sole case
  passed. The [declaration](../../CMake/Project/NativeTestDeclaration.cmake)
  has no compile-only selection preserving discovery and affected ownership.
- The [RHI registrations](../../Engine/Tests/Native/RHITests/CMakeLists.txt)
  use Core and RHI. `RHIInitializationTests` passed 13 before and 9 after.
  Drop forced thread-launch failure, ordinary and unknown injected backend
  exceptions and simulated rollback failure. Presentation now succeeds,
  exits and checks target identity. Keep invalid overrides and thread misuse.
  `RHICommandListTests` passed the same 213 names including its pipeline
  cache consumer. Scheduler starts stayed at one and two respectively.
  `RHIThreadTests` passed 14 after the change. These are CPU contract runs.
- The changed test-only initialization signature has exactly two source
  consumers across Engine, Sandbox and RoadWeaver. The affected query expands
  to 78 targets through module labels and header inclusion. The two callers,
  thread tests and rendering contracts bound the changed behavior. No device,
  platform ABI layout, backend selection or real failure handling changed.
  No GPU, application-host or qualification execution was selected.
- Tested inputs are `ef02d7130` plus RDGTests.cpp blob `75bfb5edd`.
  The combined run preceded the two commits. Only this plan changed after
  that run. [RenderContractTests](../../Engine/Tests/Native/RenderCoreTests/CMakeLists.txt)
  links Core, RHI, RenderCore and Engine. It passed 316 before and 306 after.
  Logs show 67 then 63 scheduler starts. The single-case filter
  `FRDGTests.BufferUploadSeparatesOwnedRecordingGroups` passed both times
  with one start each. The viewport header case passed again with no scheduler.
- Retire ten RDG cases built around synthetic setup and dispatch throws,
  allocator failure or deliberately missing or incompatible backing, callback
  exceptions, three throwing recording variants and release failure. This
  explicitly drops their injected-path assertions, including drain and
  publication checks. Keep ordinary graph budget failures, missing allocator
  input, invalid ranges, normal dispatch completion and resource lifetimes.
  Replace `FRDGTests.ParameterizedCallbacksStayAtomicWhenCulledOrUnavailable`
  with `FRDGTests.CulledPassCapturesParametersWithoutExecutingCallback` for
  the surviving culling assertions. Nine local scheduler guards now use
  the existing scoped helper with a stopped-state precondition.
- XML comparison found only the fourteen retirements and one rename.
  Repository search found no active caller of the retired or renamed filters.
  Target names, domains and registrations stay unchanged. RDGTests.cpp alone
  resolves to RenderContractTests. Command list cases served as consumer
  regression coverage only. Review their injected replay failures in 0.3.
  The remaining candidates below retain their own gates.

### Batch 0.2 evidence

Baseline `8d741535b`, Windows MSVC Debug Editor, direct-host XML and timings
in `Build/NativeTestResults/S0{Before,After}<Target>.xml` and adjacent timing
files. The same receipt convention applies to subsequent Windows batches.
CoreConcurrencyTests passed 370 then 356 (245 then 241 scheduler starts),
CoreUtilityTests 124 then 123, SlowTaskTests 16 then 15 and
PlatformProcessContractTests 10 then 9 (zero starts in each). The renamed
`FTaskCompositionTests.DependentWorkRemainsPendingUntilGateOpens` passed alone.
Both DLL qualification targets passed, with two then one failure cases and
two unchanged normal cases. The registration text edit expands affected
selection globally but changes no graph edge. All changed owners ran.

Retired 18 synthetic callback, iterator, move, allocation and module exception
cases. Kept nested access, normal scope exit, gated tasks and actual retained
results or running workers. Four mixed cases were renamed. No external
selectors referenced the changed names. Preserve real cancellation, exhausted
capacity, invalid input and shutdown order. FileHelper uses a locked file for
pending reads, asset fixtures use mount and cache roots for isolation. These
seams control timing or paths without forcing failure. Worker counts and
stopped-state assertions remain independent pending Stage 1.

### Batch 0.3 evidence

Baseline `921b1e851`. All four Windows affected targets passed before and
after. RHICommandListTests 213 to 199, RHIThreadTests 14 to 13,
RHIPipelineCreationTests 25 to 23, VulkanRHIIntegrationTests 127 to 126.
Scheduler starts respectively 2/2, 2/2, 24/22 and 1/1. Vulkan device pairs
109 to 108. `FRHICommandListTests.AlignedCommandsRetireOnceOnReplayAndDiscard`
also passed alone. The three renamed cases keep normal replay/discard,
upload ownership and shared compilation. Retire synthetic throws, forced
null compilation, failed handoff and worker exceptions. The historical
`PrimaryWorkerExceptionsAreTerminal` and rejected-handoff observations in
RHIParallelTranslation no longer describe active coverage. Keep timeline
state inputs, validation errors and real shader or device configuration.

Windows excludes MetalRHIHeadlessTests. Source review removed three
synthetic cases (fake unavailable module, queue unwind, fabricated completion)
and drawable failure toggles. Keep real presentation, policy and layer
ownership. No backend implementation changed. macOS Metal qualification
was unavailable and remains an unverified platform check.

### Batch 0.4 evidence

Baseline `8a484bb31`. All affected Windows owners passed.
RendererSceneContractTests 186 to 185, RendererRDGAllocatorTests 9 to 8,
RenderShaderBuilderTests 43 unchanged. Scheduler starts stayed at 1, 1
and 4. `FShaderBuilderTests.ConcurrentGeneratedRequestsCompileOnce` passed
alone. Remove forced buffer growth and allocator failures. Three renamed
cases check actual serial/parallel results, graph authoring and concurrent
compilation. Exercise abandoned work by leaving scope. Keep cancellation,
invalid shader entry points, real cache path failures and bounded waits.
Shader cache reset and compilation coordination still isolate warm/cold
data and observe concurrency. Keep independent backend and profiling
selectors identified in the inventory. No runtime or qualification changes.

### Batch 0.5 evidence

Baseline `36f73ae6c`. Whole affected owners, case counts before/after and
scheduler starts before/after in parentheses. CoreObjectTests 187/181 (0/0),
CoreTransactionContractTests 25/23 (0/0), CorePropertyValueSnapshotTests
30/29 (0/0), DerivedDataBuildTests 104/95 (13/13), DerivedDataCacheTests
94/93 (7/6), AssetPackageTests 274/266 (5/5), AssetPackageReloadTests
20/18 (1/1), AsyncTaskPilotLifecycleTests 1/1 (1/1), StaticMeshTests
196/194 (2/2). No failures. Both cache runs skipped SymlinkEntriesAreNeverRead
and RefusesLinksBeforeDeletingAnyContent because Windows denied symlink
creation. `FPackageAssetTests.ExplicitLoadScopeRetainsIndependentDependenciesUntilRelease`
passed alone with a normal load and unload.

Retire 31 synthetic cases covering construction, reflected calls, serialization,
callback exceptions, artificial cache responses, reload and mesh failures.
Ten renamed mixed cases retain valid subpaths. Preserve missing resources,
corrupt bytes, unsupported versions, capacity, cancellation, actual policy
rejection and real cache misses. No external selector change was needed.
Keep async admission limits, cache root isolation, read locks and phase
coordination for pending work. Editor-specific asset tests follow in 0.7.

### Batch 0.6 evidence

Baseline `fddfbca1c`. Whole owners before/after, with scheduler starts in
parentheses. HTTPServerLifecycleTests 13/11 (0/0), TextureTests 157/155 (6/6),
WorldTests 272/254 (1/1), StaticMeshTests 194/194 (2/2), PhysicsSceneTests
88/86 (1/1). All passed. Focused FWorldStreamingTests repeated placements and
FPhysicsQueryDiagnosticsTests.ReconcilesRejectedQueriesAndOptionalTiming
each ran once and passed. No external filters depended on the five renamed cases.

Remove 24 artificial cases and mixed exception, dispatch and allocation
branches. Delete the physics fault enum, mutable switch, traversal and hit
corruption paths and diagnostic writes. Keep read-only spatial layout and
bounds probes, randomized parity, invalid shapes, rejected threads, real HTTP
limits, bad payloads and streaming ownership. Query-only cases use a local
scene. Keep full worlds for lifecycle, registration and placement. Shared
object-state flags still used by transactions are removed with 0.7. Rebuild
all consumers of the changed scene layout with the 0.9 shared-runner gate.

### Batch 0.7 evidence

Editor baselines taken during 0.6 before the physics layout change, runner and
tool baselines at `33c261084`. Whole Windows targets before/after, with
post-edit scheduler starts in parentheses. EditorOperationTests 409/378 (1),
LevelMutationTests 83/83 (0), EditorHostToolTests 82/73 (38),
EditorPropertyTests 117/116 (1), ContentBrowserDataTests 81/80 (80),
ContentBrowserWorkflowTests 184/180 (1), ViewportTests 179/175 (1),
PythonToolIntegrationTests 38/37 (0), PythonReflectionIntegrationTests 48/48
(0), NativeTestIsolationProbeTests 7/6 (0), GameExportContractTests 31/31 (0).
All passed except the same two reparse-point skips in both browser runs.
FLevelViewportEditModeTests.KeepsInstancesPerManagerAndRepairsUnavailableModes
also passed alone after clearing its observer before collection. Earlier
per-target logs rotated. Use the final run for shared-runner comparisons.

Remove forced transaction, provider, editor, viewport and interpreter faults,
the actor error tag, the path-status override and the last two World fixture
switches. Keep valid vetoes, stale objects, real locks, malformed values,
headless viewport adapters, synchronization and successful notifications.
Keep isolated startup, module registration and interpreter restart. Review of
Mona, Application, Launch, MCP, program fixtures and CMake found no need for
a shared engine to test argument parsing or protocol contracts.

Remove runner crash and cleanup flags, the controlled assertion, plugin
startup throw modes and scaffolding write injection. Keep successful sandbox
retention and concurrent CTest processes (NativeTestIsolationProbeCharacterization
passed), invalid roots, abandoned directories and real non-executable tool
paths. PlatformProcessFixture returns a chosen status to check parent exit
reporting. Its export dependency is gone. The unregistered plugin sample was
source-reviewed, not deployed. Catalog tests now include WaterEditor in the
editor variant only. DevTool, DurinHeaderTool and GameExport pytest combined
went from 1424 passed, three stale Water expectations failing and five skipped
to 1387 passed and the same five OS/symlink skips. Retain bad descriptor
rollback, partial timing files, actual invalid configuration, CLI interruption,
subprocess status and input fixtures. No external case filters required edits.

### Batch 0.8 evidence

Baseline `2469c85bd` (0.7 inputs). Removed the unreferenced reflected
ACrossModuleGameModeFixture and descriptor entry. SandboxGameplayTests passed
15/15 before and after, zero direct scheduler starts. The focused case
FSandboxGameplayReflectionTests.ResolvesExactConcreteRolesAcrossTheProjectModule
checks the shipped ADefaultGameMode and concrete roles and passed independently.
RoadGraphContractTests 14, RoadSceneIntegrationTests 9 and RoadEditorIntegrationTests
10 passed with 0, 1 and 1 scheduler starts respectively. RecreationFailureCleanupRecoveryAndDetach
passed alone using an unsupported transform and a missing mesh. No project
selector or test changes. Keep per-case worlds, placement, input, transaction
and streaming state. RoadViewportQualificationTests still owns its headless
backend, two-worker scheduler and rendering thread. Its pixel check is optional
and unchanged. No project-wide injection hook remains.

### Batch 0.9 evidence

Audit baseline `2867db96e`, with the additional asset and editor baselines
from 0.7 and 0.8. The [target inventory](#stage-0-target-inventory) maps
every target, exclusion and supporting suite. No injection-only path remained
in the reviewed production controls or fixtures. Across Stage 0 the net
reduction from `bf2355671` is 191 literal native test declarations including
eight macOS-only declarations, plus 35 Python test functions. This counts
source declarations before parameter expansion. Renames have zero net effect.
Search of retired names found only historical plan evidence.

The final pass caught short failure flags, factory modes, callback errors and
launch options outside the first scan. Remove artificial read errors, a
swapped mesh builder, false cook completions, synthetic property and
thumbnail failures, producer errors, manufactured factory products, transaction
callback failures and a forced readback outcome. Retain bad field types,
invalid indices, malformed payloads, real cache misses, cancellation, late
texture retirement, reentrancy, protected assets and missing import paths.
Final whole-target comparisons (before/after) were AssetPackageTests 266/265,
CookFunctionalTests 46/43, PackagePersistenceTests 43/41, CookedMeshLoadingTests
11/11, StaticMeshTests 194/193, TextureTests 155/155, RendererSceneContractTests
185/185, EditorOperationTests 378/371, EditorPropertyTests 116/116,
ThumbnailTests 58/57 and DerivedDataBuildTests 95/94.

Remove the process-entry crash fixtures, forced collision, faulting writer,
dump suppression and test root overrides on both platforms. Keep real crash
capture and reporting. LaunchArgumentTests 21/20 passed, including a separate
run of RejectsUnsupportedWindowAndDiagnosticOptions. All three Windows policy
cases passed both under the previous characterization filter and the new
WindowsProcessCrashPolicyTests contract. Remove MacOSNativeCrashCharacterizationTests
and retain MacOSProcessCrashHandlerTests for lifecycle and path checks.
No external execution selector depended on the removed targets.

Windows MSVC x64, Win64-Debug-DurinEditor. `build all` succeeded. One
`test all` run with default ordering and 14 scheduling slots passed 135/135
CTest entries. The 133 ordinary targets all appear in the report alongside
NativeTestDiscoveryPolicy and NativeTestRuntimeClosure. Direct execution,
including Vulkan integration, reported 6,004 passed and seven skipped. Windows
denied symlink creation in CoreFileSystemTests, DerivedDataCacheTests and
ContentBrowserWorkflowTests. Reports are under ignored
`Build/NativeTestResults/Stage0Final.xml` and its timing sidecar. The final
DevTool, DurinHeaderTool and GameExport pytest run passed 1,387 with five
POSIX or symlink skips. Qualification (24 targets), characterization (two
targets), opt-in application hosting, macOS and the standalone plugin sample
are outside this ordinary run. macOS code received source review only.
No runtime migration is part of this gate.

## Goal

Keep GoogleTest, DevTool selection, existing host boundaries and production
lifecycle APIs. Reduce the number of expensive tests first. Make a surviving
test request only the services it consumes. A single filtered case must work
from a clean process and produce the same result after any compatible sibling.
Keep pure contracts free of new runtime dependencies.

## Initialization inventory

The three projects in `Durin.dworkspace` each declare `Tests/Native`.
The scan also includes `Engine/Tests/NativeTestSupport`. Counts are literal
word-boundary matches of each spelling immediately followed by `(` in
`.cpp`, `.h` and `.mm` files, including definitions and helper bodies.
They locate maintenance work. Wrappers nest, branches vary by platform and
one helper can run many times. Differences between columns do not prove leaks.

| Entry | Matches / files | Exit | Matches / files |
| --- | ---: | --- | ---: |
| `InitializeTaskScheduler` | 380 / 67 | `ShutdownTaskScheduler` | 172 / 48 |
| `RHIInit` | 71 / 18 | `RHIExit` | 70 / 18 |
| `InitializeTestRHI` | 55 / 17 | `ExitTestRHI` | 39 / 16 |
| `InitRenderingThread` | 125 / 57 | `ShutdownRenderingThread` | 108 / 53 |

Other entry points include `AddGlobalTestEnvironment` (16 files),
`RHIInitWithBackendForTests` (2), `InitializeDObjectSystem` (124),
`InitializeDObjectSystemForTests` (39) and `InitializeAssetSystemForTests` (27).
Of the direct scheduler matches, five are in RoadWeaver. Sandbox uses the
asset helper without directly starting the scheduler.

### Paths and owners at initial review

| Entry and source | Startup, dependency and exit behavior |
| --- | --- |
| [Generated main](../../Engine/Tests/NativeTestSupport/Private/NativeTestMain.cpp.in) and [RunNativeTests](../../Engine/Tests/NativeTestSupport/Private/NativeTestSupport.cpp) | Register the game thread, establish profiling and work paths, parse GoogleTest flags and optionally load DDC outside discovery. After the run, shut down the selected DDC module if loaded and stop remaining scheduler workers. The host comment suggests scheduler startup, but the body leaves startup to callers. Preserve discovery, sandbox, timing and death-child handling. |
| [Scheduler helpers](../../Engine/Tests/NativeTestSupport/Public/NativeTaskScheduler.h) and [Core scheduler](../../Engine/Source/Runtime/Core/Private/Tasks/TaskScheduler.cpp) | The scoped helper borrows any running scheduler. The global environment starts two workers and stops them at teardown. The suite template requires a stopped scheduler. Core returns success on duplicate initialization without applying a new configuration. The game-thread executor is a separate opt-in requiring a running scheduler. |
| [Object bootstrap](../../Engine/Tests/NativeTestSupport/Public/NativeDObjectTestSupport.h), [asset bootstrap](../../Engine/Tests/NativeTestSupport/Public/NativeAssetRuntimeTestSupport.h) and [Engine helper](../../Engine/Tests/Native/EngineTests/Private/EngineTestSupport.h) | The object helper refreshes thread identity even after a death-test fork, then initializes names, objects and classes once. The asset helper initializes names and asset runtime once before invoking the object helper. Engine's similarly named helper also starts two workers and registers World services once. Its static guard cannot reestablish a subsequently stopped scheduler. Asset configuration tests can restart the runtime separately. |
| [Static mesh environment](../../Engine/Tests/Native/EngineTests/Private/StaticMesh/StaticMeshTestEnvironment.h) and [authored shaders](../../Engine/Tests/NativeTestSupport/Private/AuthoredShaderTestEnvironment.cpp) | Static mesh adds asset compilation, builder modules and a rendering thread to Engine setup, flushes and joins rendering before stopping compilation. The shader environment owns ShaderBuild startup and shutdown. A rendering thread alone does not imply a hardware device. |
| [RHI lifecycle](../../Engine/Source/Runtime/RHI/Private/RHIGlobals.cpp), [RHI thread](../../Engine/Source/Runtime/RHI/Private/RHIThread.cpp) and [timing wrappers](../../Engine/Tests/NativeTestSupport/Public/NativeRHITestTiming.h) | Lifecycle entry requires the registered game thread and a stopped rendering thread. Threaded execution starts an RHI thread requiring scheduler workers. Inline skips that start. Exit broadcasts release, flushes, shuts down caches, stops the RHI thread, drains deferred resources and destroys the backend before unloading its owned module. Timing wrappers only measure these calls. |
| [Vulkan device](../../Engine/Tests/Native/VulkanRHITests/Private/VulkanRHITestEnvironment.cpp) and [transfer arena suite](../../Engine/Tests/Native/VulkanRHITests/Private/VulkanMemoryPolicyTests.cpp) | A global scheduler surrounds scoped devices. The device saves execution mode. Two transfer arena cases already share one inline device. Each variant brackets a frame, waits for GPU idle and flushes resources. Arenas and leases stay local. Other cases still create fresh devices. |
| [Engine Vulkan admission](../../Engine/Tests/Native/EngineTests/Private/VulkanEngineTestSupport.h) and [editor grid](../../Engine/Tests/Native/EngineTests/Private/EditorGridVulkanTests.cpp) | Windows uses a static ApplicationCore lease, hidden window and GApp with a headless fallback. Other platforms request headless here. The suite loads assets, Engine and ShaderBuild, conditionally starts workers per case and has seven timed init sites including an explicit resize/present path. The target declares an application host. |
| [Metal headless](../../Engine/Tests/Native/MetalRHITests/Private/MetalRHIHeadlessTests.cpp) and [RHI initialization](../../Engine/Tests/Native/RHITests/Private/RHIInitializationTests.cpp) | Global scheduler environments coexist with deliberate device cycles, backend overrides, injected failures and shutdown assertions. Several cases test the transitions themselves. |
| [Sandbox gameplay](../../Sandbox/Tests/Native/Private/SandboxGameplayTests.cpp) | Cases request assets and construct gameplay state. A global environment shuts down modules at exit. Keep that shutdown under a single owner. |
| RoadWeaver [scene](../../RoadWeaver/Tests/Native/Private/RoadSceneIntegrationTests.cpp), [editor](../../RoadWeaver/Tests/Native/Private/RoadEditorIntegrationTests.cpp) and [viewport](../../RoadWeaver/Tests/Native/Private/RoadViewportQualificationTests.cpp) | Scene and editor paths call asset and scheduler helpers. Viewport also attaches the game executor, admits asset compilation and creates World, renderer and device state. It shuts down its renderer lifecycle, rendering thread and RHI. Scheduler cleanup can reach the host fallback. |

## Coverage decisions before migration

For each candidate record the observable failure, inputs, assertions, required
backend, mode, host, target dependencies and any CI or plan selector. Compare
those facts before comparing setup code. Record the surviving case or the
retired production contract and the evidence for removal in the stage receipt.

| Candidate | First disposition and proof needed |
| --- | --- |
| [EngineViewportHeaderTests](../../Engine/Tests/Native/EngineTests/Private/Viewport/EngineViewportHeaderTests.cpp) | Candidate to drop the runtime invocation. Its only check is a static assertion. Preserve the standalone include and Core/Engine dependency boundary from [registration](../../Engine/Tests/Native/EngineTests/CMake/WorldPhysicsAndViewportTests.cmake) in a build check selected by the same gates. Retain the target if that cannot be guaranteed. |
| [RDG tests](../../Engine/Tests/Native/RenderCoreTests/Private/RDGTests.cpp), including `BufferUploadSeparatesOwnedRecordingGroups` | Consolidate repeated two-worker guards. Keep distinct upload, ordering and allocator failures independently selectable. Move deterministic checks down to recording contexts when they do not depend on a real device. |
| [Vulkan scene routes](../../Engine/Tests/Native/EngineTests/Private/VolumetricCloudSceneVulkanTests.cpp) and [Metal scene routes](../../Engine/Tests/Native/MetalRHITests/Private/MetalSceneQualificationTests.cpp) | Both invoke `QualifySceneRenderRoutes(false, true)`. Preserve both backend witnesses. Identical bodies alone would produce a false duplicate here. |
| [Shadow baseline](../../Engine/Tests/Native/EngineTests/Private/DirectionalShadowBaselineVulkanTests.cpp) | Separate profiling selectors from correctness assertions in the inventory. Preserve the two preparation workloads and cold/warm assumptions. Remove a profile only after checking its consumers and replacement evidence. |
| Core task lifecycle, RHI shutdown, death and host probes | Retain direct control for real transitions and input errors. A process exit, compilation boundary or child failure can be the assertion. Keep negative paths independent of fixture startup. |

Retire injection-only scenarios without replacing the injection. Delete other
obsolete contracts or strictly subsumed cases only after verifying the
survivor catches the same regression. Parameterize genuinely identical behavior
with named inputs and stable failure attribution. Keep uncertain cases pending
review. Avoid migrating a case slated for deletion.

## Sharing and isolation policy

Start with explicit, typed scopes in optional support layers. Compose existing
helpers and GoogleTest suite hooks. Keep the base runner independent of RHI,
RenderCore and Engine. No cross-target pooling. Default to fresh state and
promote one service at a time.

| Maximum reuse | Context | Admission and reset |
| --- | --- | --- |
| Process | Host, logging, work root, registered game thread, immutable name/class registrations | Preserve child identity refresh and unique writable case paths. Keep optional DDC and module startup restricted to declaring targets. |
| Process in uniform targets, otherwise suite | Scheduler, stable asset bootstrap, World service registration, fixed builder modules | Require one owner, matching full worker configuration and unchanged service configuration. Keep game executor attachment explicit. No borrowing across restart, module unload or configuration tests. |
| Suite by opt-in | RHI device and its internal RHI thread, stable admission window | Match actual backend, execution mode, shader source/library, admission kind, platform target lifetime, device flags and scheduler. Keep the window alive through device shutdown. Reject unexpected backend or presentation fallback. |
| Case initially | Rendering thread, renderer, asset compilation requests | Join and drain before releasing dependencies. Promote the rendering thread only after proving queue, frame and callback isolation. Keep renderer state local until its reset is independently verified. |
| Always case | Worlds, scenes, packages, temporary files, arenas, GPU references, delegates, probes, overrides and mutable display state | Restore previous values, remove owned registrations, drain outstanding work and check against pre-case state. Never reuse a dirty context. |
| Exclusive lifecycle or fresh process | Scheduler policy and shutdown, backend selection, failed init, device loss, cold caches, resize/present, module restart, death tests and timing qualification | Let the test own the transition. Use a fresh process for irreversible globals or a required cold start. Preserve existing host, locks and qualification conditions. |

Acquire on the registered thread. Check live configuration before borrowing.
Reject incompatible owners before mutation. Track successful acquisitions and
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

Inventory all first-party tests and support code in the checkout. Start with
the native roots in every project in `Durin.dworkspace`. Reconcile tracked
files with registrations, CI jobs and developer selectors, including tests
excluded on the current host, standalone probes, build tests and tool suites.
Assign each suite to one batch by behavior. Split mixed targets by suite and
record shared fixtures once with all consumers. Track new or unclassified
tests through 0.9. Keep generated output and third-party suites out of scope.

#### Review required for each batch

1. Record the starting revision, targets, dependencies, case inventory,
   filters and outcomes. Identify external selectors and platform gates.
2. Remove artificial failure injection and its exclusive runtime hooks.
   Keep failures driven by ordinary inputs, real resource limits, configuration
   or API order. Check production callers before removing a branch, global,
   probe or exported interface. Preserve genuine error handling.
3. Compare observable assertions and environments. Delete obsolete or
   subsumed coverage with a recorded reason or named equivalent. Consolidate
   duplicates and reduce unnecessary initialization where existing facilities
   suffice. Record any remaining setup needs for Stage 1. Defer new runtime
   abstractions and shared lifetimes until the repository review closes.
4. Update affected selection, filters and owning documentation with each
   change. Check discovery deltas, a focused selection and whole affected
   targets or equivalent tool suites. Record retained exceptions and evidence
   for unchanged batches. Close a batch only
   when each removal, rename and retained test-only seam is accounted for.

#### Batches and exit criteria

- [x] 0.1 RDG and RHI initialization. See [first batch evidence](#batch-01-evidence).
  Retain the viewport header contract.
- [x] 0.2 Core, task scheduler and concurrency. Review worker configuration,
  queues, pipes, task shutdown, cancellation and forced scheduling failures.
  Identify contracts that require a stopped scheduler or a particular worker count.
- [x] 0.3 Remaining RHI, command lists, Vulkan and Metal. Start with replay
  and translation failures. Review device selection, cache, submission and
  presentation coverage separately for each backend and execution mode.
- [x] 0.4 Remaining RenderCore, Renderer and shaders. Include shader formats,
  compilation, cooked libraries and Metal qualification. Separate CPU checks
  from genuine device, image and performance observations.
- [x] 0.5 CoreDObject, assets, metadata, registry, packages, cooking and DDC.
  Review malformed inputs, persistence, object lifetime and real resource
  limits separately from forced I/O, compiler or cache failures.
- [x] 0.6 Engine, World and gameplay. Include physics, components and scene
  activation. Identify cases that can avoid full World or Engine startup.
- [x] 0.7 Editor, Mona, Application, Launch and infrastructure. Cover plugin
  resolution, host and isolation probes, NativeTestSupport, CMake tests,
  DevTool, Engine programs and developer tools. Trace intentional child exits
  to the host contract they verify and check CI discovery and reporting.
- [x] 0.8 Sandbox and RoadWeaver. Review gameplay, scene, editor and viewport
  tests, project-specific helpers and consumers of changed Engine interfaces.
- [x] 0.9 After 0.1 through 0.8, reconcile the final repository inventory
  against every batch. Require zero unassigned suites and no outstanding
  injection-only paths. Audit remaining test-only production interfaces,
  branches and globals across all projects, remove orphaned hooks and
  document the surviving consumer and purpose of each retained seam.
  Verify final discovery, selector changes and affected consumer coverage.
  Confirm all required platform gates with matching evidence and record
  optional gaps explicitly. Publish the surviving targets, service needs
  and regression results for Stage 1. Stage 0 does not require scheduler
  or RHI startup measurements.

Stage 0 closes only after all nine checks pass. An unavailable required
environment leaves the corresponding gate open. Do not start scheduler
ownership work or migrate fixtures to NativeTestRuntime while Stage 0 is open.

### Stage 1: Establish scheduler ownership

- [ ] Use the accepted 0.9 inventory to unify scoped, environment and suite ownership checks.
  Separate one-time Engine registration from renewable scheduler acquisition.
  Reuse the host's thread registration and preserve death-child refresh.
- [ ] Pilot surviving RDG guards. Verify nested borrowing, one versus two
  workers, mismatched configurations, executor opt-in, failed setup and
  restart after shutdown. Prove a pure Core case starts no extra services.

### Stage 2: Centralize isolated device lifetime

- [ ] With Stage 1 ownership established, extract device acquisition and
  rollback from the scoped Vulkan helper while keeping presentation and
  backend-specific behavior in adapters. Retain phase timing and overrides.
- [ ] Test inline and threaded paths, partial startup, early return and teardown
  order. Verify the next isolated case sees the original environment and no
  live device. Keep low-level lifecycle tests independent as controls.

### Stage 3: Verify bounded suite reuse

- [ ] After Stage 2 reproduce the existing transfer arena suite's one device
  lifetime for two cases. Compare against fresh-device runs. Add a compatible
  pair previously using separate devices only after checking each invariant.
- [ ] Run each case alone, together, reversed and repeated in one process.
  Exercise incompatible configurations through normal requests and verify
  the next case cannot inherit dirty state.
  Require unchanged assertions, zero residual owned work and one successful
  init/exit pair per compatible suite iteration. Keep incompatible cases fresh.

### Stage 4: Migrate surviving consumers and close

- [ ] After Stage 3 migrate compatible Engine rendering and asset fixtures.
  Keep editor resize/present separate. Check Sandbox module teardown and
  RoadWeaver executor ownership. Preserve Metal mode switching and qualification
  isolation. Remove superseded helpers only after searching all three projects.
- [ ] Compare the same surviving selection before and after reuse. Report
  startup counts separately from savings due to deletion. Record costs only
  with retrievable timing samples. Document supported fixture choices and
  isolation rules in [native test authoring](../Development/Build/NativeTestAuthoring.md).
- [ ] Close after verifying discovery, affected selection, representative
  consumer builds and the changed lifecycle paths across supported hosts.
  Record remaining platform gates explicitly. Keep unverified paths isolated.

## Validation and evidence

Follow [build ownership](../Agents/BuildAndRun.md) and
[test selection and result reuse](../Agents/Testing.md#choose-execution).
Use CPU doubles for rollback and ownership first. Select actual GPU integration
for changed device behavior. Preserve explicit application-host and qualification
gates. A shared runner or registration change with unbounded impact requires
broader coverage because it can break discovery or startup in unrelated targets.

For each batch record revision, platform, configuration, target and filters,
host, backend, execution mode, order, repetitions, results and unresolved gates.
Keep raw inventories, phase samples and logs under ignored `Build/` or in CI.
Reuse results only when relevant inputs still match the final state.

## Stage 0 target inventory

The Windows Debug Editor registry contains 159 targets and 412 distinct
sources, including shared implementation files. All 334 configured native
test sources and 18 explicitly excluded sources have owners. A scan found
6,088 configured and 108 excluded literal GoogleTest declarations before
parameter expansion. No duplicate literal suite/case pair or unassigned
native test file remains. Registration determines execution. The three
application declarations (EditorGridVulkanTests, VolumetricCloudSceneVulkanTests
and VolumetricCloudVulkanTests) resolve to direct execution here.

The table assigns each target to one primary review batch. Startup references
come from registered test sources and recursively included test headers with
unique basenames. They indicate where to inspect ownership. A helper may be
unused or hide a dependency in another translation unit. Check suite setup,
runtime logs and the [sharing rules](#sharing-and-isolation-policy) before
borrowing any service. GPU, qualification and characterization come from
the registry. RHI includes test backends. All GPU entries here select Vulkan
or allow it alongside Metal.

| Batch | Startup references and selection | Target |
| --- | --- | --- |
| 0.1 | scheduler, RHI | RHIInitializationTests |
| 0.1 | scheduler, game executor, render thread | RenderContractTests |
| 0.2 | No direct match | CoreFileSystemTests, CoreToolTests, CoreUtilityTests, ExternalToolTests, FileDialogContractTests, PlatformLibraryContractTests, PlatformProcessContractTests, SlowTaskTests |
| 0.2 | scheduler, game executor | CoreConcurrencyTests |
| 0.2 | scheduler, game executor, qualification | CoreConcurrencyQualificationTests, DynamicDllUnloadFailureQualificationTests, DynamicDllUnloadQualificationTests |
| 0.3 | No direct match | MetalBindingPlanTests, RHIResourceTransitionValidationTests, RHIResourceViewValidationTests, RHITransferValidationTests |
| 0.3 | scheduler | RHIPipelineCreationTests, RHIThreadTests |
| 0.3 | scheduler, RHI | RHICommandListTests |
| 0.3 | scheduler, RHI, GPU, qualification | VulkanCreationQualificationTests, VulkanQueueQualificationTests |
| 0.3 | scheduler, render thread, RHI, GPU | VulkanRHIIntegrationTests |
| 0.4 | No direct match | RenderShaderCookIntegrationTests, RenderShaderCookedLibraryTests, RendererRDGAllocatorTests, ShaderFormatTests |
| 0.4 | qualification | RDGQualificationTests |
| 0.4 | scheduler | RenderShaderBuilderTests, RenderShaderCacheTests, RenderShaderContractTests |
| 0.4 | scheduler, game executor, objects, assets, render thread, RHI, GPU | SkyBoxVulkanIntegrationTests, VolumetricCloudSceneVulkanTests |
| 0.4 | scheduler, objects, assets | MaterialCompileShutdownTests, MaterialShaderReloadTests |
| 0.4 | scheduler, objects, assets, render thread | MaterialCompileLifecycleTests, MaterialCompilerTests, MaterialRuntimeTests, RendererSceneContractTests, SkyBoxTests, VolumetricCloudSceneContractTests |
| 0.4 | scheduler, objects, assets, render thread, RHI, GPU | StaticMeshRenderPreparationVulkanTests, WaterSurfaceRenderingVulkanTests, WaterZoneVulkanTests |
| 0.4 | scheduler, objects, assets, render thread, RHI, GPU, qualification | DirectionalShadowBaselineVulkanTests, GBufferQualificationTests, MaterialCollectionRenderQualificationTests, StaticMeshRenderPreparationQualificationTests |
| 0.4 | scheduler, objects, assets, render thread, qualification | MaterialQualificationTests |
| 0.4 | scheduler, qualification | ShaderBuildQualificationTests |
| 0.4 | scheduler, render thread, RHI, GPU | MaterialSceneTexturesVulkanTests, PostProcessVulkanTests, RendererResourceReloadVulkanTests, VolumetricCloudVulkanTests |
| 0.4 | scheduler, render thread, RHI, GPU, qualification | HDRDisplayMappingQualificationTests, VolumetricCloudQualificationTests |
| 0.5 | No direct match | AssetBulkContainerTests, AssetImportTests, AssetSaveReadinessTests, CorePropertyChangeTests, PackageWriterContractTests |
| 0.5 | objects | AssetImportDataTests, CoreObjectReplacementTests, CoreObjectTests, CorePropertyValueSnapshotTests, CoreTransactionContractTests, PackageLinkerContractTests, PackageRegistryContractTests |
| 0.5 | objects, assets | AssetCookTests, AssetReferenceStoreTests, AssetRuntimeLifecycleTests |
| 0.5 | scheduler | DerivedDataBuildTests, DerivedDataCacheTests |
| 0.5 | scheduler, game executor, objects | AssetMetadataQueryTests, PackagePersistenceTests |
| 0.5 | scheduler, game executor, objects, assets | AsyncTaskPilotLifecycleTests |
| 0.5 | scheduler, game executor, objects, assets, render thread | AssetPackageTests, CookFunctionalTests, SceneImportTests |
| 0.5 | scheduler, game executor, objects, assets, render thread, RHI, GPU | SceneImportVulkanTests |
| 0.5 | scheduler, game executor, objects, assets, render thread, RHI, GPU, qualification | AssetPackageReloadVulkanTests |
| 0.5 | scheduler, objects, assets | AssetCompilingManagerTests, CookedMeshLoadingTests, PrimaryAssetTests |
| 0.5 | scheduler, objects, assets, qualification | DerivedDataTextureQualificationTests, PackageBulkQualificationTests |
| 0.5 | scheduler, objects, assets, render thread | AssetPackageReloadTests, MaterialCookTests, MaterialFunctionTests, MaterialPackageTests, StaticMeshTests |
| 0.5 | scheduler, objects, assets, render thread, RHI, GPU, qualification | MaterialCreationQualificationTests |
| 0.5 | scheduler, objects, assets, render thread, qualification | StaticMeshBuildQualificationTests |
| 0.6 | No direct match | HTTPServerLifecycleTests, ImageCodecTests, TargetPlatformTests |
| 0.6 | objects | EngineGarbageCollectionTests |
| 0.6 | qualification | PhysicsQualificationTests |
| 0.6 | scheduler, game executor, objects, assets, render thread | TextureTests |
| 0.6 | scheduler, game executor, objects, assets, render thread, RHI, GPU | TextureCookIntegrationTests |
| 0.6 | scheduler, objects, assets | PhysicsSceneTests, SplineTests, WorldTests |
| 0.6 | scheduler, objects, assets, qualification | SplineQualificationTests, TextureCompressionQualificationTests |
| 0.6 | scheduler, objects, assets, render thread | StaticMeshMaterialTests |
| 0.7 | No direct match | DeploymentBootstrapTests, EditorHierarchyTests, EngineFrameTimingTests, EngineViewportHeaderTests, GameExportContractTests, InputActionTests, LaunchArgumentTests, LaunchProcessBoundaryTests, LaunchStorageTests, MCPCodecTests, MonaCoreBoundaryTests, MonaViewportTests, NativeTestIsolationProbeTests, NativeWindowModalLoopTests, PluginResolutionTests, WindowsProcessCrashPolicyTests |
| 0.7 | characterization | LaunchStartupCharacterizationTests, NativeTestIsolationCharacterizationTests |
| 0.7 | objects | AssetEditorDataTests |
| 0.7 | objects, assets | LevelMutationTests, MCPIntegrationTests, MCPPythonJobTests, PythonReflectionIntegrationTests, PythonScriptPanelTests, PythonToolIntegrationTests |
| 0.7 | scheduler, game executor, objects, assets | ContentBrowserDataTests, EditorAssetWorkflowTests, EditorHostToolTests, EditorShellTests, TextureImportWorkflowTests |
| 0.7 | scheduler, game executor, objects, assets, render thread, RHI, GPU | ThumbnailVulkanTests |
| 0.7 | scheduler, game executor, qualification | AssetCompatibilityAuditQualificationTests |
| 0.7 | scheduler, objects, assets | AssetDetailCustomizationTests, AssetEditorFamilyTests, ContentBrowserWorkflowTests, EditorOperationTests, EditorPropertyTests, TextureThumbnailTests, ThumbnailTests |
| 0.7 | scheduler, objects, assets, render thread | EditorRenderingTests, MaterialEditingPersistenceTests, MaterialEditorInteractionTests, MaterialGraphEditingTests, MaterialThumbnailTests, StaticMeshThumbnailTests, ViewportTests |
| 0.7 | scheduler, objects, assets, render thread, RHI, GPU | EditorGridVulkanTests |
| 0.8 | No direct match | RoadGraphContractTests |
| 0.8 | objects, assets | SandboxGameplayTests |
| 0.8 | scheduler, game executor, objects, assets, render thread, RHI, GPU, qualification | RoadViewportQualificationTests |
| 0.8 | scheduler, objects, assets | RoadEditorIntegrationTests, RoadSceneIntegrationTests |

The 18 exclusions cover async qualification (0.5), cooked water and game
materials (0.4), macOS handlers, windows, Python availability and application
hosting (0.7), Metal headless and resources (0.3), Metal scene, sky and
shader work (0.4). Keep the two shadow preparation profiles and the Vulkan
and Metal scene route witnesses separate. A common helper does not establish
equivalent backend behavior. CMake configuration probes use genuine invalid
declarations, platform paths and dependency boundaries. The tooling suites,
fixture generators, MCP clients, timing summaries and unregistered plugin
sample belong to 0.7. Dynamic unload and platform process children belong
to 0.2. Generated and third-party code are outside this inventory.

### Retained test access

| Access | Consumer and reason |
| --- | --- |
| AsyncFileTestSupport, LockForTests, WithLockedAsyncFile | FileHelperTests holds a real file mutex while coordinating cancellation. |
| ModuleTestSupport and FModuleTestHarness | ModularFeatureTests installs and retires a started module with actual registrations. |
| MountPathTestSupport, FScopedMountRegistryFixture, RegisterMountPointForTests, SetDerivedDataCacheDirForTests | AssetMetadataQueryTests, PackageRegistryTests and package fixtures isolate writable roots and mount ownership. |
| ReleaseClassDefaultObjectForTests, SetAsyncSaveLimitsForTests | ReflectionTypeTests and viewport modes retire a class default object. PackagePersistenceTests checks operation and byte limits. |
| ResetCacheDiagnosticsForTests, ResetServiceForTests, ResetShaderCompilerForTests, ResetShaderRuntimeInventoryForTesting | DerivedDataBuildTests, MaterialCompileLifecycleTests and RenderShaderCookedLibraryTests isolate counters, compiler state, module caches and runtime libraries. |
| RHIInitWithBackendForTests, CompileForTesting, FRDGBuilderTestAccessor | RHIInitializationTests supplies a CPU backend. RDG and GPUScene tests inspect compilation, retirement and resource usage without requiring presentation. |
| SetAsyncCacheForTests, SetStaticMeshAsyncCacheForTests, SetTextureAsyncCacheForTests | Physics cooking, StaticMeshTests and AsyncTaskPilotLifecycleTests control cache ownership, latency and shutdown. |
| SetStaticMeshCompilationHooksForTests, SetTexture2DCompilationPhaseHookForTests, GetTexture2DCompilationDiagnosticForTests | StaticMeshTests, TextureTests and AsyncTaskPilotLifecycleTests observe and synchronize build, cache and publication phases. |
| SetMaterialCompileStartHookForTests, ClearCachedExpressionSourcesForTests, IsSourcePathIndexedForTests, ResetMaterialFallbackDiagnosticsForTests | Material compile, package, reload and representation cases coordinate real compilation and inspect invalidation and fallback reporting. |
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

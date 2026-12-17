# NativeTestRuntime Plan

Summary: Complete repository-wide test cleanup before introducing shared native runtime ownership and verified case isolation.

Last reviewed: 2026-12-17

Status: Active
Completed:

## Current Status

Stage 0.14 is complete. Stage 1 has not started. Use the
[target inventory](#stage-0-target-inventory) for migration. Keep failures
reachable through ordinary inputs, configuration and API ordering.

## Goal

Keep GoogleTest, DevTool selection, existing host boundaries and production
lifecycle APIs. Reduce the number of expensive tests first. Make a surviving
test request only the services it consumes. A single filtered case must work
from a clean process and produce the same result after any compatible sibling.
Keep pure contracts free of new runtime dependencies.

## Initialization paths and owners

| Entry and source | Startup, dependency and exit behavior |
| --- | --- |
| [Generated main](../../Engine/Tests/NativeTestSupport/Private/NativeTestMain.cpp.in) and [RunNativeTests](../../Engine/Tests/NativeTestSupport/Private/NativeTestSupport.cpp) | Register the game thread, establish profiling and work paths, parse GoogleTest flags and optionally load DDC outside discovery. After the run, shut down the selected DDC module if loaded and stop remaining scheduler workers. Callers start workers. Preserve discovery, sandbox and death-child handling. |
| [Scheduler helpers](../../Engine/Tests/NativeTestSupport/Public/NativeTaskScheduler.h) and [Core scheduler](../../Engine/Source/Runtime/Core/Private/Tasks/TaskScheduler.cpp) | The scoped helper borrows any running scheduler. The global environment starts two workers and stops them at teardown. The suite template requires a stopped scheduler. Core returns success on duplicate initialization without applying a new configuration. The game-thread executor is a separate opt-in requiring a running scheduler. |
| [Object bootstrap](../../Engine/Tests/NativeTestSupport/Public/NativeDObjectTestSupport.h), [asset bootstrap](../../Engine/Tests/NativeTestSupport/Public/NativeAssetRuntimeTestSupport.h) and [Engine helper](../../Engine/Tests/Native/EngineTests/Private/EngineTestSupport.h) | The object helper refreshes thread identity even after a death-test fork, then initializes names, objects and classes once. The asset helper initializes names and asset runtime once before invoking the object helper. Engine's similarly named helper also starts two workers and registers World services once. Its static guard cannot reestablish a subsequently stopped scheduler. Asset configuration tests can restart the runtime separately. |
| [Static mesh environment](../../Engine/Tests/Native/EngineTests/Private/StaticMesh/StaticMeshTestEnvironment.h) and [authored shaders](../../Engine/Tests/NativeTestSupport/Private/AuthoredShaderTestEnvironment.cpp) | Static mesh adds asset compilation, builder modules and a rendering thread to Engine setup, flushes and joins rendering before stopping compilation. The shader environment owns ShaderBuild startup and shutdown. A rendering thread alone does not imply a hardware device. |
| [RHI lifecycle](../../Engine/Source/Runtime/RHI/Private/RHIGlobals.cpp) and [RHI thread](../../Engine/Source/Runtime/RHI/Private/RHIThread.cpp) | Lifecycle entry requires the registered game thread and a stopped rendering thread. Threaded execution starts an RHI thread requiring scheduler workers. Inline skips that start. Exit broadcasts release, flushes, shuts down caches, stops the RHI thread, drains deferred resources and destroys the backend before unloading its owned module. |
| [Vulkan device](../../Engine/Tests/Native/VulkanRHITests/Private/VulkanRHITestEnvironment.cpp) and [transfer arena suite](../../Engine/Tests/Native/VulkanRHITests/Private/VulkanMemoryPolicyTests.cpp) | A global scheduler surrounds scoped devices. The device saves execution mode. Two transfer arena cases already share one inline device. Each variant brackets a frame, waits for GPU idle and flushes resources. Arenas and leases stay local. Other cases still create fresh devices. |
| [Engine Vulkan admission](../../Engine/Tests/Native/EngineTests/Private/VulkanEngineTestSupport.h) and [editor grid](../../Engine/Tests/Native/EngineTests/Private/EditorGridVulkanTests.cpp) | Windows uses a static ApplicationCore lease, hidden window and GApp with a headless fallback. Other platforms request headless here. The suite loads assets, Engine and ShaderBuild, conditionally starts workers per case and has seven init sites including an explicit resize/present path. The target declares an application host. |
| [Metal headless](../../Engine/Tests/Native/MetalRHITests/Private/MetalRHIHeadlessTests.cpp) and [RHI initialization](../../Engine/Tests/Native/RHITests/Private/RHIInitializationTests.cpp) | Global scheduler environments coexist with deliberate device cycles, backend overrides and shutdown assertions. Several cases test the transitions themselves. |
| [Sandbox gameplay](../../Sandbox/Tests/Native/Private/SandboxGameplayTests.cpp) | Cases request assets and construct gameplay state. A global environment shuts down modules at exit. Keep that shutdown under a single owner. |
| RoadWeaver [scene](../../RoadWeaver/Tests/Native/Private/RoadSceneIntegrationTests.cpp), [editor](../../RoadWeaver/Tests/Native/Private/RoadEditorIntegrationTests.cpp) and [viewport](../../RoadWeaver/Tests/Native/Private/RoadViewportQualificationTests.cpp) | Scene and editor paths call asset and scheduler helpers. Viewport also attaches the game executor, admits asset compilation and creates World, renderer and device state. It shuts down its renderer lifecycle, rendering thread and RHI. Scheduler cleanup can reach the host fallback. |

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
  and exact execution in [the registry](../../Tools/DurinDevTool/durin_dev_tool/build/native_test_registry.py).
  Each caller resolves at its original phase. Exact runs check the host
  after building. Discovery stays read-only.

| Priority | Candidate and constraint |
| --- | --- |
| Stage 1 | Remove unconditional scheduler shutdown from `RunNativeTests` once all owners join workers before logging stops. Keep game-thread registration and death-child refresh in the host. |
| Later | CMake infers DDC startup from the transitive runtime closure. Separate availability from opt-in startup after checking indirect asset consumers and discovery. Keep dependency staging in CMake. |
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

- [x] Simplified [selection and execution](../Development/Build/NativeTests.md)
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
- [x] Document [XML results and durations](../Development/Build/NativeTests.md#execution-and-reports)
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
  [environment selection](../Development/Build/NativeTestAuthoring.md#add-a-test-target).
  Fourteen targets select `asset-build`. Seventeen use their own setup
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
  backend-specific behavior in adapters. Retain lifecycle overrides.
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
- [ ] Compare the same surviving selection before and after reuse. Record costs only
  with retrievable timing samples. Document supported fixture choices and
  isolation rules in [native test authoring](../Development/Build/NativeTestAuthoring.md).
- [ ] Close after verifying discovery, explicit selection, representative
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

The 0.9 Windows Debug Editor snapshot contained 159 targets and 412 distinct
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

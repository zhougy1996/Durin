# Native Test Authoring

Last reviewed: 2026-12-29

This document defines native-test source ownership, target declarations,
deployment, writable sandboxes, lifecycle isolation, and resource policy.
Selection, execution modes, aggregate behavior, and failure diagnosis are
defined by [Native Test Execution](NativeTests.md).

## Source Layout

- Native test targets: `Engine/Tests/Native/<TargetName>/`
- Target-owned checked-in inputs: `Engine/Tests/Native/<TargetName>/Data/`
- Checked-in inputs shared by multiple targets: `Engine/Tests/Data/<FixtureName>/`

A large target composition may keep shared data lists in the owning
`CMakeLists.txt` and include domain-oriented fragments from a target-local
`CMake/` directory. The owning root includes those fragments exactly once in
registry/discovery order; each complete target declaration, including links,
runtime dependencies, execution properties, finalization, and discovery,
stays together in one fragment.

Keep target-owned inputs beside the target that owns them. Promote an input to
the shared data directory only when multiple test targets depend on the same
fixture.

## Output Layout

- Test executables: `Engine/Binaries/<Platform>/<Config>/Tests/<Profile>/Bin/`
- Deployed read-only inputs: `<TestRoot>/Data/`
- Per-target sandbox parent: `<TestRoot>/Work/`
- Per-process writable sandbox: `<TestRoot>/Work/Runs/run-p<PID>-<nonce>/`

Test executables and their runtime DLLs share `Bin/`. Deployment helpers create
one build target per engine DLL or external runtime file, so every destination
has one writer even when many native-test targets require it. Do not add
target-owned `POST_BUILD` copies into the shared directory.
Unchanged shared deployments remain incremental. Two external files with the
same destination filename are rejected during configuration unless they resolve
to the same source file.

On macOS, test executables and Engine/project modules place `@loader_path`
before build-tree rpaths. Linked dependencies and module-manager loads then use
the same deployed dylib images in `Bin/`, sharing module startup state and shader
mount registries instead of loading a second copy from the runtime directory.
The harness parses flags in a private argument-pointer array, preserving the
process's original `argv` for lazy macOS Foundation initialization.

`durin_add_native_test(...)` records the links visible through `LINK_LIBRARIES`
and `INTERFACE_LINK_LIBRARIES` at declaration time. At workspace finalization,
DBT computes each test's runtime closure and checks external file destinations.
CMake attaches the selected copies as build dependencies so binaries are ready
for discovery. DBT can group tests with identical deployment inputs in the
same Bin directory. Each test still builds and runs independently and keeps
its own Data and Work directories. Shared and module libraries contribute
their binaries. DBT follows static, object and interface targets without
copying them.
Imported targets contribute files published through
`DURIN_RUNTIME_DEPLOY_FILES`, so the target which introduces Assimp, Slang, or
another external runtime owns its deployment metadata. Test declarations do
not repeat ordinary transitive DLL or external-file lists.

`Data` is input-only. Never create, update, rename, or delete files there.
`Work` is only a parent managed by the test harness; tests must not write
directly beneath it. Every process receives a canonical unique directory under
`Work/Runs`, returned by `Durin::Testing::GetTestWorkDirectory()`. Logical
fixture names may repeat across processes because they resolve below different
sandboxes.

After GoogleTest returns and services shut down, the runner removes only
its own sandbox on success. Discovery uses the same cleanup path. Failed
runs and runs with `DURIN_TEST_KEEP_WORK=1` print and retain their directory.
Use the startup path to find artifacts after a crash. Cleanup errors leave a
diagnostic. Later runs never scan or delete older directories. Remove unwanted
residue separately after checking that no running test owns it.

GoogleTest death-test children allocate a unique nested directory below their
parent run. A successful parent removes those child directories; a failed
parent retains the complete tree with the ordinary diagnostic sandbox.

Create a clean named fixture and perform recursive cleanup through the support
library:

```cpp
const std::filesystem::path Root =
    Durin::Testing::CreateTestFixtureDirectory("PackageRoundTrip");

// Use Root for every generated file.

Durin::Testing::RemoveTestWorkDirectory(Root);
```

`CreateTestWorkSubdirectory` preserves existing contents.
`CreateTestFixtureDirectory` recreates the directory empty. Both reject
absolute paths and traversal outside the current process sandbox.
`RemoveTestWorkDirectory` rejects the sandbox root,
checked-in `Data`, shared `Work`, and every other outside path. Do not call
`std::filesystem::remove_all` in native-test code. Use `RemoveTestWorkDirectory`
for recursive cleanup. Treat `DURIN_TEST_DATA_DIR` as read-only and copy any
inputs that a test needs to modify into its process sandbox first.

## Add A Test Target

Group tests by feature or lifecycle when they share setup and dependencies.
Configuration checks source file ownership. Different targets may use the
same GoogleTest suite name.

### Target Classification

Omit `KIND` for ordinary regression tests. Choose a kind by how the target
must run. Describe coverage with `DOMAINS`, `MODULES`, and `BACKENDS`.

| Kind | Selection | Execution |
|---|---|---|
| `ordinary` (default) | `all`, matching domains or explicit names | Whole target, or individual cases with `--isolate` |
| `qualification` | Explicit names only | Whole target for performance, scale, memory or hardware baselines |
| `characterization` | Explicit names only | Separate processes for individual cases |

CMake generates one `kind-<kind>` label per registration. `native-test-case`
marks discovered cases and `native-test-target` marks whole-target entries.
Only ordinary and characterization targets discover cases. Qualification
targets register just the whole executable and retain its launcher and locks.

Minimal pattern:

```cmake
durin_add_native_test(PackageRoundTripTests
    DOMAINS asset-package
    MODULES engine
    SOURCES Private/AssetImportTests.cpp
    LIBRARIES Engine
)
```

`durin_add_native_test(...)` is the public declaration boundary. Declare sources,
links, runtime-only dependencies, data and execution properties in that call;
it creates the target and finalizes registration only after setup is complete.
`DOMAINS` must contain at least one stable selection slice. Optional `MODULES` and
`BACKENDS` aid discovery but never replace real dependencies,
locks, or timeouts.

Use `LIBRARIES`, `INCLUDE_DIRECTORIES`, `COMPILE_DEFINITIONS`, and `DEPENDENCIES`
for explicit target requirements. `DATA_DIRECTORIES` and `DATA_FILES` deploy
checked-in inputs. Use `RESOURCE_LOCKS` for shared resources.
`PRIVATE_SOURCES` follows the ownership rules below;
any required owner export definition must be explicit in `COMPILE_DEFINITIONS`.

Use `EDITOR_ONLY` for editor services and `WIN64_ONLY` for Win64 dependencies
such as a native Vulkan device. On excluded configurations the same `SOURCES`
list is registered as a configuration exclusion before dependency or data setup;
no duplicate source list is needed. Other platform admission guards remain
explicit at the call site.

Register process-wide GoogleTest environments in one C++ source per executable.
For multi-source targets, list `Private/<TargetName>/TestEnvironment.cpp` in
`SOURCES` and keep all global registrations there.
Single-source targets can keep registration in the test source.
Include the corresponding environment headers and
[NativeTestEnvironments.h](../../../Engine/Tests/NativeTestSupport/Public/NativeTestEnvironments.h).
For example, a target that builds assets with authored shaders can register
the standard build environment with a shader provider.

```cpp
#include "NativeAssetBuildEnvironment.h"
#include "NativeAuthoredShaderEnvironment.h"
#include "NativeTaskEnvironment.h"

namespace Durin::Testing
{
    static TAssetBuildTestEnvironments<FTaskEnvironment, FAuthoredShaderEnvironment> Environments;
}
```

GoogleTest sets up in declaration order and tears down in reverse. Put workers
before assets and modules last so compilation stops before asset and worker
shutdown. Register custom options with `testing::AddGlobalTestEnvironment`
in the same file, in the required order.

- `FTaskEnvironment` starts two workers without a game-thread executor.
- `FObjectEnvironment` initializes names and CoreDObject for reflection.
- `FAssetEnvironment` initializes names, the authored loader and CoreDObject
  classes. Link Engine. Omit the separate object owner. Keep mounts, packages,
  callbacks and World services local to their owners.
- Editor-only `TAssetBuildTestEnvironments<>` registers DDC, default workers,
  assets, build modules, any listed providers, and `FAssetCompilingEnvironment`
  in that order. Compilation drains before providers shut down. Use
  `FGameThreadTaskEnvironment` as the first argument when tasks need the
  game-thread executor.
- For synchronous paths such as material proxy publication, register
  `FAssetBuildModuleEnvironment` with the required workers and assets.
  It loads MeshBuilder and TextureCompressor without starting compilation.
- `FAuthoredShaderEnvironment` starts and stops ShaderBuild. Link
  `NativeShaderTestDependencies` and guard registration with `DURIN_WITH_EDITOR`
  when the target also builds without editor support.

For cache I/O outside the standard build environment, include
`NativeDerivedDataCacheEnvironment.h` and register `FDerivedDataCacheEnvironment`
before cache users. This includes indirect texture, mesh and shader builds.
DDC owns its own I/O pool. Linking a module only makes it available.
Discovery and reflection-only tests require no cache startup or opt-out.

For custom teardown ordering, derive from `Durin::Testing::FAssetEnvironment`
and omit the separate asset owner. Tests of runtime restart or compiler
shutdown retain control over that lifecycle. Use
`LoadAssetBuildModulesForTests()` directly when the target owns compiler
teardown. Including a support header never selects an environment.

Use the command list executor to submit recorded GPU work. After the replay
fence returns, `Testing::WaitForGPUCompletion` in `NativeGPUCompletion.h` waits
for publication and completion of the requested RHI point within one second.
It does not submit work or wait for the entire device.

Targets are case-parallel by default. Add `SERIAL` only when cases from the
same target cannot overlap. Use `TIMEOUT <seconds>` to override the
300-second default. Use `PROCESSORS <slots>` to reserve CTest scheduling
capacity for a resource-intensive target without blocking unrelated tests.

`EXECUTION_HOST` on `durin_add_native_test(...)` declares the process
lifecycle required by the target and is independent of serialization, labels,
and locks. Omit it for the `direct` default; use
`EXECUTION_HOST application` when a target initializes Cocoa, AppKit, a GLFW
Cocoa window, a Metal layer, or native presentation. On macOS, CMake resolves
`application` to the repository LaunchServices host and uses `TEST_LAUNCHER`
for execution and any `PRE_TEST` GoogleTest discovery. Platforms where an
ordinary process already owns the required application lifecycle may resolve
the same declaration to direct execution. Do not create target-local `.app`
wrappers or call `open` manually.

Repository declarations that resolve to the macOS application host must be
guarded by `DURIN_ENABLE_APPLICATION_TESTS`. The option defaults to `OFF`; an
unguarded application declaration is a configuration error rather than being
silently executed as a direct process.

The macOS controller preserves the exact GoogleTest arguments and environment,
publishes stdout/stderr and the signal-derived child result, and cleans only
the retained Host and child PIDs for its invocation. Successful control
directories are removed; failed, crashed, timed-out, cancelled, or malformed
invocations retain bounded evidence below the owning test's
`Work/ApplicationHost` directory. When explicitly enabled, each
application-hosted target keeps its executable and deployment closure in its
own `Bin` directory beside `Data` and `Work`; Host, Controller, and Probe
infrastructure remains in the ordinary build tree. No application-test output
is redirected to `/private/tmp`. An unauthorized external-volume checkout is
expected to fail LaunchServices admission until the user approves it. Direct
targets retain the ordinary output layout below.

Metadata values are lowercase slugs matching
`[a-z][a-z0-9]*(-[a-z0-9]+)*`; duplicate values are errors and emitted values
are sorted. Domain, module and backend values appear only in the registry.
When compiling production-private sources directly, declare the owning target
with `PRIVATE_SOURCE_OWNER`. CMake checks every such file against that target's
`Private` directory. `MODULES` is optional discovery metadata. Feature and
integration targets should normally link the production boundary instead.
Do not aggregate unrelated production logic into a library solely to make it
test-linkable. A small module-owned test target may compile the specific
private implementation it exercises when exporting a DLL symbol or inventing
a production component would distort the production architecture.

During configuration, CMake passes the enabled test declarations to Python
in one batch. Python validates the kind, normalizes and checks the domains,
modules and backends, then atomically publishes
`<BuildDir>/DurinNativeTestRegistry.json` for DevTool selection and listing.
Schema 10 identifies the source directory, binary directory and
preset. Each target records its name, effective kind, domains, modules,
backends, resource locks and private source owner. DevTool rejects a missing,
unsupported or mismatched registry.

CMake watches the native source tree for membership changes. During configuration,
Python checks source ownership and explicit exclusions before publishing the registry.
Source paths, project descriptors and exclusion lists stay out of the registry.
CMake resolves the execution host when registering tests with CTest.

Keep the complete target setup in `durin_add_native_test(...)`. Registration
freezes the dependency inputs for that test and sets its execution and
discovery policy. Configuration
fails when a target-bearing link expression cannot be resolved for the active
preset, a referenced runtime target is missing, or two external files claim the
same destination name from different sources.

Register a test target only in configurations that provide every capability it
exercises. In particular, targets that link editor-only modules or consume
editor-only offline build services must be guarded by `DURIN_WITH_EDITOR`.
When a mixed-capability integration target remains useful in runtime-only
builds, keep its runtime cases registered and explicitly skip only the case
whose documented prerequisite is unavailable.
Guard that case's editor-only headers, helper implementations, and link edges
with the same capability condition so the runtime target does not acquire an
authoring or Build dependency merely to compile a skipped case.

Use `EDITOR_ONLY` for prerequisites such as source decoding or offline
cooking, including when no editor-module link edge represents that requirement.

The source-ownership validator also covers excluded `.cpp` and `.mm` files.
In the unavailable branch, pass exact paths to
`durin_exclude_native_test_sources(Private/ExampleTests.cpp ...)`.
Directory and pattern exclusions are unsupported.

Use `RUNTIME_ONLY_TARGETS VulkanRHI` for a module loaded dynamically without
a CMake link edge. DBT rejects targets already in the link closure.
Publish external runtime files on the dependency via `DURIN_RUNTIME_DEPLOY_FILES`.
Use `DATA_FILES` for test inputs.

List target-local module names in `MODULE_FIXTURES`. CMake uses the output
filename of a matching binary target and reserves an in-memory record for a
name without a target. Declare deployment separately through `LIBRARIES` or
`RUNTIME_ONLY_TARGETS`. CMake links the generated read-only `DurinModulePaths`
table into that executable. Use characterization cases for irreversible
module shutdown so each process can use the same module name.

The declaration links `NativeTestSupport`, compiles the shared harness entry point,
and provides `DURIN_TEST_DATA_DIR`. Use the declaration for GoogleTest
discovery so execution and resource policies apply.

Every ordinary target receives one whole-target CTest registration and
must reset mutable process-global state between tests and release owned
resources at its target boundary. If suites cannot safely share those
lifecycles, split them into cohesive targets instead of selecting routine case
execution. Checked-in data is read-only; generated assets, caches, databases,
and external-tool outputs must resolve below the current process sandbox.
Intentional multi-process, crash, and abrupt-exit characterization belongs in
a separately registered characterization target with a concrete rationale.
Performance, scale, memory, and hardware-baseline measurements belong in a
separately registered qualification target. Keep a bounded correctness case in
the ordinary owning target, and run the qualification target explicitly. A
physical-resource lock such as `durin-gpu` or `durin-rhi-lifecycle` describes
lifecycle ownership; it does not make a correctness target a performance test.

Repeated Vulkan creation qualifiers on Windows must follow the
[validation DLL lifetime policy](NativeTestQualification.md#vulkan-creation-qualification-memory).
Keep that process-lifetime reference in the owning fixture; do not move this
measurement policy into engine shutdown or weaken validation to reduce memory.

Case-level parallel safety is the default for explicit case diagnostic mode. If
a target cannot run cases concurrently, add `SERIAL` to its registration. Explicit
shared resources must come from the lock registry in
[NativeTestRegistration.cmake](../../../CMake/Testing/NativeTestRegistration.cmake).

- `durin-gpu`: exclusive ownership of the physical GPU/device lifecycle.
- `durin-rhi-lifecycle`: exclusive ownership of real RHI backend startup,
  shutdown, or dynamic module replacement.

Use `RESOURCE_LOCKS durin-gpu` only when a target owns that physical
resource. Add `durin-rhi-lifecycle` when it initializes or shuts down a real RHI
backend. These locks still allow unrelated CPU-only tests to run concurrently.
Do not invent lock names.

`SERIAL` does not create a quiet machine lane: it only prevents discovered
cases from the same target from overlapping. Named CTest resource locks also
cannot coordinate independent CTest invocations, other worktrees, or external
applications.

`PROCESSORS` is a scheduling weight, not CPU affinity or an internal thread
limit. Prefer it when unrestricted parallel load substantially extends a GPU or
driver test's critical path but full global isolation would unnecessarily block
CPU-only work.

Tests should avoid editor startup or real window creation unless that behavior
is under test. When it is, keep the target scoped to that lifecycle and declare
resource ownership explicitly.

## Core and Task environments

The default Core host registers the game thread and prepares the work
directory. Ordinary Core tests need no fixture to opt out of scheduling.
Include [NativeTaskEnvironment.h](../../../Engine/Tests/NativeTestSupport/Public/NativeTaskEnvironment.h)
when a test needs workers. Share a target-wide scheduler when all suites can
use the same configuration, even if some cases do not use workers.

| Scope | GoogleTest integration |
| --- | --- |
| Entire executable | Register `FTaskEnvironment`. For a custom worker policy or game executor, register one `Durin::Testing::FTaskEnvironment` in a source file instead. |
| Suite in a mixed target | Use `Durin::Testing::FTaskTest`. Use `TTaskTest<1>` for a single background worker or `TTaskTest<2, true>` for the game-thread executor. |
| Part of one case | Declare `Durin::Testing::FScopedTaskEnvironment` before its consumers so they finish before worker shutdown. |

The default is two workers with no automatic game-thread executor.
Set `FTaskEnvironmentOptions::bGameThreadExecutor` on the owning scope or
target environment when required. Only the starter chooses the worker count
and shuts down the scheduler. Inner scopes reuse the running scheduler and
check only that a requested game-thread executor is accepting tasks.
Reserve worker-count assertions for scheduler policy tests. Renderer correctness
tests check observable results across execution modes without requiring a task
to remain pending or a particular number of command lists. Put measurements
in a separate qualification executable. Register `FProductionTaskEnvironment` before
the first consumer, or pass `{.Workers = 0}` to the owning environment. This
uses Core's production sizing policy. A nested scope cannot resize a running pool.

Keep scheduler policy, shutdown and restart tests outside shared Task
lifetimes. Do not stop or replace a scheduler inside a borrowing scope.

The runner never starts or stops workers.
A death-test child that calls `std::_Exit` must release its own resources
first. Keep children scheduler-free when the operation allows it.
If a suite exercises offline behavior, give it exclusive ownership. For
example, `AssetPackageTests` shares Asset while its async load and save
suites choose separate workers and executor policies.

## Asset and World initialization

Keep shared data builders and rendering harnesses free of implicit startup.
Choose `FObjectEnvironment` for reflection alone or `FAssetEnvironment`
when the authored loader must be available before class defaults. Reuse
the existing owner when starting an editor with initialized assets.

For custom ordering, call `FAssetEnvironment::SetUp()` after starting any
required workers. Stop compilation before `FAssetEnvironment::TearDown()`
and release owned workers last. In mixed targets, call
`Testing::InitializeAssetSystemForTests()` only on paths that need the
process-wide authored runtime, after binding any custom runtime paths.
Keep restarts and cooked configuration changes local to their cases.
A death-test child with initialized assets can refresh thread identity
with `Testing::InitializeDObjectSystemForTests()`.

Register a required World subsystem with a local `FWorldSubsystemRegistration`
after object initialization and before initializing the first affected World.
Keep the registration alive through World cleanup. Ordinary World and
physics tests do not require collision debug registration. Avoid registering
a subsystem twice when its production module already owns the registration.

## Rendering and editor fixtures

- Use `FScopedRenderingThread` from `NativeRenderingThreadEnvironment.h`
  for a CPU command queue with shared or default workers. It joins the queue and
  restores the render frame counter. A CPU double needs no device.
  In EngineTests, register `FRenderingThreadEnvironment` from `RenderingThreadTest.h`
  after task and shader environments when the whole target can share a queue.
  Use plain `TEST` cases in these targets. The environment registers a GoogleTest
  listener that flushes the shared queue after each case, including fixture teardown.
  In mixed targets, use `FRenderingThreadTest` to start and stop a queue per
  suite and flush it after each case. Keep stopped-queue cases separate.
  Finish commands that borrow stack data before the data expires. Fixture
  teardown and the listener run after test-body locals are destroyed.
  Clear any immediate-list pipeline bound to a case-local recording context
  and flush while that context is still alive.
- Use `FScopedRHIEnvironment` from `NativeRHIEnvironment.h` for an
  exclusive device. Hardware tests use Metal on macOS and Vulkan on Windows.
  A conflicting backend override fails before startup. Pass the initialization
  mode to inherit execution settings or select the execution mode explicitly.
  Reserve the startup callback for custom initialization. Both modes reuse a running scheduler
  or start one for the device lifetime. For custom workers, declare a task
  scope before the device or rendering environment.
- Material PSO tests using a Renderer share its Engine request manager.
  Bind the test engine to that Renderer for material submissions and leave
  opening and closing to Renderer. Isolated manager tests open the service
  with a nonzero version matching their preparation configuration and close
  it before their RHI double goes away. Use scoped pass registration and a
  dedicated vertex factory for test-only pipelines. Run submission benchmarks
  through the ordinary shader map and report the starting backlog because
  optional compiles may overlap batches. For lifecycle coverage, detach the asset while a
  resource reference survives and verify retirement before final deletion.
  Check skipped inputs alongside valid requests. Verify native failure at the
  RHI and check that remaining required work still delays proxy creation.
  Verify that material submissions return the pending RHI tasks directly.
  Use controlled task events to test component delivery order independently
  of synchronous collection. Native completion can precede GameThread delivery. Hosts that
  delay proxies install `FGameThreadTaskEnvironment` or enable
  `bGameThreadExecutor` and service the ordinary GameThread queue. Use World
  updates for structural changes. Verify retirement releases acquisitions
  without forcing dependencies to finish or replacing published proxies.
  Exercise fallback and recovery in separate Game and Editor host fixtures.
- Sequential RHI environments simulate separate application runs. Each
  fixture must release device resources and discard device-local IDs before
  teardown. Never pass a previous environment's IDs to a new one or require
  distinct ID values across runs. Tests may verify persistent data such as
  a driver cache on disk across these [device lifetimes](../../Runtime/Rendering/RHI/RHICapabilitiesAndVulkanStartup.md#device-and-queue-publication).
- For headless Vulkan RHI cases with fixed settings, use `TVulkanRHITest`
  and `RunVulkanTestFrame` to share a device and drain each frame. Let local
  RHI references fall out of scope when the callback returns. The helper
  ends the frame, waits for GPU completion and flushes released resources.
  Wait inside the callback when a check depends on replay or completion.
  Raw Vulkan handles must survive their last GPU use.
  Use a local environment when switching device settings within a case or
  controlling the rendering thread lifecycle. Use `FVulkanValidationTests`
  for a fresh threaded device with validation forced on in every build.
- Use `FScopedRenderingEnvironment` from `NativeRenderingEnvironment.h`
  for hardware drawing. Request `GetRenderer()` only for scenes that need it.
  In EngineTests, `FRenderingTest` keeps the renderer for the suite
  and flushes queued scene releases after each case. Restore any changed
  preparation settings before the next case. Call `ReleaseRenderer()` to
  observe shutdown with a live device or before a test releases device
  resources shared by all shader maps. The next `GetRenderer()` starts a
  fresh renderer. Release scenes before the environment drains the GPU and
  joins rendering.
- In EngineTests, declare `Testing::FEngineTestEnvironment` from
  `EngineTestEnvironment.h` after the renderer and before case-owned scenes.
  Once engine content is mounted, use `ASSERT_TRUE(EngineEnv.InitForRendering(Renderer))`
  to bind a test engine and prepare default materials. The host follows the
  build's automatic component PSO policy. Pass an explicit world type when
  testing a different host. Select it before creating components and keep
  it fixed until teardown.
- For a custom host, pass its pointer to the environment constructor.
  Pass `nullptr` to temporarily clear `GEngine`. Call `InitDefaultMaterials()`
  separately only when needed. Scope exit restores the previous engine and
  releases only defaults initialized by that environment. Use `Reset()`
  before an earlier package unload or renderer shutdown.
- Keep the render queue running across material publication and inspection.
  `ReadMaterialProxy` submits the read and waits for its result. For CPU
  scenes and previews, `EngineEnv.InitForMaterialTests()` loads default
  materials only when their content is mounted. Release scenes and shut
  down preview renderers before resetting the environment.
- Keep host windows alive through device exit. Keep mutable scenes, editor
  hosts, callbacks and globals local to each case. Use `EditorTestEnvironment.h`
  for editor tools and subsystems. Select rendering separately for previews.
  Keep native presentation and irreversible shutdown cases isolated.
- In thumbnail tests, guard the previous `GEngine` value and track frame
  admission independently. Teardown must end an admitted frame even after
  partial setup. Finish compilation and collect retired renderers before
  unloading case-owned packages. Use nonfatal checks so cleanup continues
  through frame completion, global restoration and the final render flush.
- Use `FScopedEnvironmentVariable` from `NativeTestEnvironmentVariable.h`
  for case-local overrides. It restores the prior value or absence.

## Related Docs

- [Native Test Execution](NativeTests.md)
- [Agent Testing Workflow](../../Agents/Testing.md)
- [Build System](BuildSystem.md)
- [Third-Party Bootstrap](ThirdPartyBootstrap.md)

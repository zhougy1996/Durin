# Native Test Authoring

Last reviewed: 2026-12-17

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

`durin_add_native_test(...)` derives each test's deployable runtime closure during
its internal registration
from the final `LINK_LIBRARIES` and `INTERFACE_LINK_LIBRARIES` target graph before
it registers GoogleTest discovery. Shared and module libraries contribute their
binaries; static, object, and interface targets are traversed without a copy.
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
`std::filesystem::remove_all` in native-test code; repository configuration
checks enforce use of the contained cleanup API.

## Add A Test Target

Create a feature/lifecycle target, not a target that mirrors a production
module. A target should own suites that share a coherent setup and dependency
stack. Every `.cpp` and every GoogleTest suite has exactly one target owner;
configuration rejects unowned sources, duplicate source or suite registration,
and the retired module-wide catch-all target names.

### Target Classification

Test kinds describe behavior, not expected duration:

- `contract`: API, representation, validation, and state-machine boundaries.
- `feature`: one coherent user-facing or runtime capability.
- `infrastructure`: native-test discovery, isolation, deployment, or execution.
- `integration`: real multi-system, runtime-lifecycle, backend, process, or
  hardware composition.
- `characterization`: explicitly admitted observation of exceptional or legacy
  behavior.
- `qualification`: explicitly admitted performance, scale, memory, or hardware
  baselines.

Minimal pattern:

```cmake
durin_add_native_test(PackageRoundTripTests
    KIND feature
    DOMAINS asset-package
    MODULES engine
    SOURCES Private/AssetImportTests.cpp
    LIBRARIES Engine
)
```

`durin_add_native_test(...)` is the public declaration boundary. Declare sources,
links, runtime-only dependencies, data and execution properties in that call;
it creates the target and finalizes registration only after setup is complete.
The lower-level `add_durin_test` and `durin_register_native_test` functions are
build-system primitives, rejected in repository native-test declarations.
`KIND` is exactly one of the six classifications above; `DOMAINS` contains at
least one stable selection slice. Optional `MODULES`, `BACKENDS`, and `STACKS`
aid discovery but never replace real dependencies, locks, or timeouts.

Use `LIBRARIES`, `INCLUDE_DIRECTORIES`, `COMPILE_DEFINITIONS`, and `DEPENDENCIES`
for explicit target requirements. `DATA_DIRECTORIES` and `DATA_FILES` deploy
checked-in inputs. `RESOURCE_LOCKS`, `HEAVY_RUNTIME_RATIONALE`, and
`TARGET_LOCK_RATIONALE` set the corresponding validated execution properties.
`PRIVATE_SOURCES` uses the same private-source owner/rationale policy as below;
any required owner export definition must be explicit in `COMPILE_DEFINITIONS`.

Use `REQUIRES editor` with a concrete `REQUIREMENT_RATIONALE` when a target
requires editor services. In runtime-only configurations the same `SOURCES`
list is registered as a configuration exclusion before dependency or data setup;
no duplicate source list is needed. Other platform admission guards remain
explicit at the call site. Unknown requirements and environments are errors.

Use `ENVIRONMENTS` for services needed by the whole executable. Each
registration variant is compiled once. Runtime-only builds support `task`,
`object` and `asset`.

- `task` owns two workers without a game-thread executor. Omit it when
  selecting `asset-build`, which already owns workers.
- `object` initializes names and CoreDObject. Select it alone for in-memory
  transaction and reflection tests that need no asset loader or workers.
  The generated main skips automatic DDC startup for this selection even
  when Engine is linked for reflected types. Other selections retain the
  automatic DDC startup inferred from their runtime dependencies.
- `asset` initializes names, the authored asset loader and then CoreDObject
  classes. Link Engine. Use `ENVIRONMENTS asset` for a shared loader without
  workers or `ENVIRONMENTS task asset` for shared default workers. Omit
  `object` and remove case-level asset initialization. Keep mounts, packages,
  callbacks and World service registration local to their owners.
- `asset-build` owns default Task workers, authored Asset setup, MeshBuilder,
  TextureCompressor and asynchronous asset compilation. It drains compilation
  and shuts down the manager before releasing assets and workers.
- `asset-build-modules` loads the builders and provides final compiler
  shutdown. Mixed targets start compilation only where required. Use this
  for cases requiring synchronous publication or manual worker lifetimes.
- `authored-shaders` starts and stops ShaderBuild and adds its dependencies.
  It can be combined with either builder configuration.

For synchronous editing with builder modules, select
`ENVIRONMENTS task asset asset-build-modules`. Registration order is fixed
regardless of list order. GoogleTest starts Task, Asset and then the modules,
and shuts down the compiler before Asset and the workers. Do not combine
`asset-build` with `task`, `object`, `asset` or `asset-build-modules`.
When a custom host must interleave module teardown with the asset lifetime,
derive its environment from `Durin::Testing::FAssetEnvironment` and omit
`asset` from the declaration.
Tests of runtime restart or compiler shutdown retain control over that lifecycle.
Use `LoadAssetBuildModulesForTests()` directly when the target already owns
compiler teardown. Including a support header never selects an environment.

Link `VulkanRHITestSupport` only for the device, timing identity or compute
gate helpers in `VulkanDeviceTestSupport.h`. Submission, queue and memory
probes in `VulkanTestSupport.h` are private to VulkanRHIIntegrationTests.

Targets are case-parallel by default. Add `SERIAL` only when cases from the
same target cannot overlap, together with a concrete
`TARGET_LOCK_RATIONALE`. Use `TIMEOUT <seconds>` to override the
300-second default. Use `PROCESSORS <slots>` to reserve CTest scheduling
capacity for a resource-intensive target without blocking unrelated tests.
Characterization kind automatically suppresses the direct whole-target
lifecycle registration.

`EXECUTION_HOST` on `durin_add_native_test(...)` declares the process
lifecycle required by the target and is independent of serialization, labels,
and locks. Omit it for the `direct` default; use
`EXECUTION_HOST application` when a target initializes Cocoa, AppKit, a GLFW
Cocoa window, a Metal layer, or native presentation. On macOS, CMake resolves
`application` to the repository LaunchServices host and uses `TEST_LAUNCHER`
for both `PRE_TEST` GoogleTest discovery and execution. Platforms where an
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
are sorted. The label prefixes `kind-`, `domain-`, `module-`, `backend-`, and
`stack-` are reserved for generated metadata. Do not add them through
`DURIN_TEST_LABELS`. Structured declarations cannot compile a production
`Private/*.cpp` directly unless the owning module is named by both
`PRIVATE_SOURCE_OWNER` and `MODULES` and a reviewed
`PRIVATE_SOURCE_RATIONALE` explains the same-owner white-box seam. Feature and
integration targets should normally link the production boundary instead.
Do not aggregate unrelated production logic into a library solely to make it
test-linkable. A small module-owned test target may compile the specific
private implementation it exercises when exporting a DLL symbol or inventing
a production component would distort the production architecture.

Configuration writes the deterministic registry to
`<BuildDir>/DurinNativeTestRegistry.json`. Its schema version and
source/binary/preset/configuration identity belong to CMake. DurinDevTool
rejects a missing, unsupported, or identity-mismatched registry and asks for a
fresh configure rather than selecting from stale metadata.
The registry also emits sorted, unique workspace-relative `sources` for declared
non-generated `.cpp` and `.mm` inputs, including explicitly compiled production-private
sources. Generated harness/environment files and headers are excluded. Schema 6
exports the current configuration's explicit source exclusions in the sorted
`excludedSources` array. Both lists come from existing CMake declarations.

Keep the complete target setup in `durin_add_native_test(...)`. Its internal
registration is the runtime-closure
finalization point as well as the test-policy and discovery point. Configuration
fails when a target-bearing link expression cannot be resolved for the active
preset, a referenced runtime target is missing, two external files claim the
same destination name from different sources, or a manual deployment repeats
an ordinary derived dependency.

Register a test target only in configurations that provide every capability it
exercises. In particular, targets that link editor-only modules or consume
editor-only offline build services must be guarded by `DURIN_WITH_EDITOR`.
When a mixed-capability integration target remains useful in runtime-only
builds, keep its runtime cases registered and explicitly skip only the case
whose documented prerequisite is unavailable.
Guard that case's editor-only headers, helper implementations, and link edges
with the same capability condition so the runtime target does not acquire an
authoring or Build dependency merely to compile a skipped case.

Use `REQUIRES editor` for prerequisites such as source decoding or offline
cooking, including when no editor-module link edge represents that requirement.

The source-ownership validator still covers configuration-excluded `.cpp`
files. In the unavailable branch, register each exact source through
`durin_exclude_native_test_sources(RATIONALE ... SOURCES ...)`; directory or
pattern exclusions are unsupported, and the rationale must name the missing
configuration capability.

Use a runtime-only exception only for a plugin, delay-loaded module, or file
selected without a CMake link edge. Within the declaration, use:

```cmake
    RUNTIME_ONLY_TARGETS VulkanRHI
    RUNTIME_ONLY_RATIONALE "RHIInit selects Vulkan dynamically at runtime."
```

`RUNTIME_ONLY_FILES` covers genuinely unlinked files. Registration rejects a
target already present in the ordinary link closure; correct the link edge
instead. Do not append runtime dependencies after declaration or add manual
copies for derived dependencies. Target-owned `POST_BUILD` runtime copies are
rejected.

The declaration links `NativeTestSupport`, generates the harness entry point,
and provides `DURIN_TEST_DATA_DIR`. Direct `gtest_discover_tests(...)` calls
bypass repository policy and are rejected.

Every ordinary target receives one direct target-lifecycle registration and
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
a target cannot run cases concurrently, add `SERIAL` to its registration and
provide a concrete reviewed `TARGET_LOCK_RATIONALE`. Broad
`durin-test-target-*` locks without that rationale are rejected. Explicit
shared resources must come from the central registry in
`CMake/Project/ProjectTargets.cmake`:

- `durin-gpu`: exclusive ownership of the physical GPU/device lifecycle.
- `durin-rhi-lifecycle`: exclusive ownership of real RHI backend startup,
  shutdown, or dynamic module replacement.

Use `RESOURCE_LOCKS durin-gpu` only when a target owns that physical
resource. Add `durin-rhi-lifecycle` when it initializes or shuts down a real RHI
backend. These locks still allow unrelated CPU-only tests to run concurrently.
Do not invent lock names. Targets that directly link `Renderer`,
`VulkanRHI`, `DurinEd`, `Mona`, or `MonaImGui` must also provide a
`HEAVY_RUNTIME_RATIONALE`; this keeps feature targets narrow and
makes their dependency cost reviewable.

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
the corresponding rationale and resource ownership explicitly.

## Core and Task environments

The default Core host registers the game thread and prepares the work
directory. Ordinary Core tests need no fixture to opt out of scheduling.
Include [NativeTaskEnvironment.h](../../../Engine/Tests/NativeTestSupport/Public/NativeTaskEnvironment.h)
when a test needs workers. Use the smallest lifetime that can safely share
a configuration.

| Scope | GoogleTest integration |
| --- | --- |
| Entire executable | Select `ENVIRONMENTS task`. For a custom worker policy or game executor, register one `Durin::Testing::FTaskEnvironment` in a source file instead. |
| Suite in a mixed target | Use `Durin::Testing::FTaskTest`. Use `TTaskTest<1>` for a single background worker or `TTaskTest<2, true>` for the game-thread executor. |
| Part of one case | Declare `Durin::Testing::FScopedTaskEnvironment` before its consumers so they finish before worker shutdown. |

The default is two workers with no automatic game-thread executor.
Set `FTaskEnvironmentOptions::bGameThreadExecutor` on the owning scope or
target environment when required. An inner scope can use a running scheduler
only if its foreground and background counts and oversubscription ratio
match, and any requested executor is already accepting tasks. A mismatch
fails setup without reconfiguring the owner. Only the starter shuts down.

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
Choose `ENVIRONMENTS object` for reflection alone or `ENVIRONMENTS asset`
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
  for a CPU command queue with default workers. It joins the queue and
  restores the render frame counter. A CPU double needs no device.
- Use `FScopedRHIEnvironment` from `NativeRHIEnvironment.h` for an
  exclusive device. The initialization-mode constructor respects the
  configured execution mode. Use the startup callback for backend or
  presentation admission. Only threaded RHI requires workers here.
- Use `FScopedRenderingEnvironment` from `NativeRenderingEnvironment.h`
  for hardware drawing. It owns workers even for inline RHI. Pass matching
  task options if an outer fixture selected a custom policy. Request
  `GetRenderer()` only for scenes that need it. Release scene resources
  before the environment drains the GPU and joins rendering. Call
  `ReleaseRenderer()` only to observe renderer shutdown with a live device.
- Keep host windows alive through device exit. Keep mutable scenes, editor
  hosts, callbacks and globals local to each case. Use `EditorTestEnvironment.h`
  for editor tools and subsystems. Select rendering separately for previews.
  Keep native presentation and irreversible shutdown cases isolated.
- Use `FScopedEnvironmentVariable` from `NativeTestEnvironmentVariable.h`
  for case-local overrides. It restores the prior value or absence.

## Related Docs

- [Native Test Execution](NativeTests.md)
- [Agent Testing Workflow](../../Agents/Testing.md)
- [Build System](BuildSystem.md)
- [Third-Party Bootstrap](ThirdPartyBootstrap.md)

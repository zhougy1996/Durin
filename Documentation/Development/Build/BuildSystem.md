# Build System

This document explains where Durin's CMake entrypoints live, how generated metadata flows through the build, and where module output naming is defined.

## Overview

The repository configures from the root `CMakeLists.txt`. `add_durin_workspace()`
loads the ordered project descriptors in `Durin.dworkspace`. One DHT invocation
loads the workspace configuration and prepares each project's metadata under its
existing output locks. CMake then enters the project CMake entrypoints, beginning
with Engine. Most engine and editor
code is built as loadable modules rather than a monolithic executable.

The main build entrypoints are:

- `CMake/DurinWorkspaceSetup.cmake`
- `CMake/DurinBuildApi.cmake`
- `CMake/Project/ProjectSetup.cmake`
- `CMake/Project/ProjectTargets.cmake`

The root loads test declarations only when `BUILD_TESTING` is enabled.
[NativeTestGraph.cmake](../../../CMake/Testing/NativeTestGraph.cmake)
captures direct links and runtime inputs in the declaring directory before
GoogleTest discovery is registered.
The root loads runtime file helpers and project registration functions from
`CMake/Deployment/` before adding projects. Once all targets exist, it uses
the returned project list for Cook compatibility and generates plugin inventories,
Game receipts and the Editor export component for the applicable variant.

[NativeTestDeclaration.cmake](../../../CMake/Testing/NativeTestDeclaration.cmake)
creates test executables and normalizes declaration arguments.
[NativeTestRegistration.cmake](../../../CMake/Testing/NativeTestRegistration.cmake)
owns execution hosts, resource locks and CTest registration.
[NativeTestRegistry.cmake](../../../CMake/Testing/NativeTestRegistry.cmake)
collects configured test declarations, source inventories and exclusions.
At configure time, CMake passes these records to DurinBuildTool's
[`native-test-registry` command](../../../Engine/Source/Programs/DurinBuildTool/durin_build_tool/native_test_registry.py).
In the same batch that validates source ownership, test kinds and metadata,
DBT resolves each declaration's dependency graph and
[plans shared copies](../../../Engine/Source/Programs/DurinBuildTool/durin_build_tool/native_test_deployment.py).
Each writer identifies its source and destination. When two or more tests use
the same complete set of at least two writers, DBT gives them one shared
dependency group. Other tests depend directly on their writers. Partial
overlap never expands a test's inputs.
[NativeTestDeployment.cmake](../../../CMake/Testing/NativeTestDeployment.cmake)
checks references and destinations before creating copy rules, command-free
group targets and per-test dependencies. Groups depend only on writers.
The deployment plan is private to configuration. DevTool
continues to read the test registry. Changes to the registry, graph or planner
implementation trigger reconfiguration.

## DurinBuildTool

[DurinBuildTool](../../../Engine/Source/Programs/DurinBuildTool/durin_build_tool/cli.py)
is an internal Python CLI. From `Engine/Source/Programs/DurinBuildTool`, run
`python -m durin_build_tool --help` to list commands or
`python -m durin_build_tool info` to inspect the loaded package and interpreter.
The CLI writes command results to stdout and diagnostics to stderr.
Keep dispatch and error handling in `cli.py`. Each domain under
`durin_build_tool/commands/` exposes `register(commands)` and imports its
business implementation inside the selected handler.

[DurinBuildTool.cmake](../../../CMake/DurinBuildTool.cmake) defines
`DURIN_DBT_COMMAND` after Python discovery. Use `COMMAND ${DURIN_DBT_COMMAND} info`
in either `execute_process` or `add_custom_command`. In that file,
`_durin_declare_dbt_inputs` combines the common entry files with DBT modules
(`MODULES`), DurinBuild modules (`SHARED`) and schema filenames (`SCHEMAS`).
List the domain registration module and its implementation under `MODULES`
without `.py`, for example `MODULES commands/cook cook_compatibility`.
Commands that write depfiles include `build_depfile` under `SHARED`.
Consumers track the resulting `DURIN_DBT_<name>_INPUTS` with
`CMAKE_CONFIGURE_DEPENDS` for configure-time commands or `DEPENDS` for build rules.
Build rules still declare their generated depfile with CMake's `DEPFILE` argument.
Register configure dependencies only when the command runs. Plugin and Game
receipt planners need at least one registered project for their respective
outputs. A content-only plugin qualifies. CMake continues watching registered
catalogs so the first or last plugin can change the set of active commands.

At configure time, CMake runs `workspace-projects --root <workspace>` to get
the ordered absolute project paths as a UTF-8 CMake list. DurinBuild validates
the complete membership before DBT writes any paths. CMake watches the manifest,
listed descriptors and loader inputs for changes.

## Build Configurations

Durin keeps the standard public configuration names `Debug`, `Release`, and
`Shipping`. They have distinct product contracts rather than merely selecting
compiler optimization flags:

- `Debug` favors diagnostics and enables ordinary and expensive Debug-only
  assertions.
- `Release` is an optimized development configuration. It keeps ordinary
  assertions enabled and is not the packaged distribution configuration.
- `Shipping` is the diagnostic-culling distribution configuration. Ordinary
  and Debug-only assertions are compiled out.

`CMakePresets.json` selects one of those existing values through
`CMAKE_BUILD_TYPE`; runtime variants and profiling roles remain independent of
the configuration name. Configuration definitions are applied through
`durin_target_apply_runtime_variant_definitions(...)` to modules, programs,
native tests, generated targets, and shared-PCH targets. Every supported target
therefore receives exactly one active `DURIN_BUILD_DEBUG`,
`DURIN_BUILD_RELEASE`, or `DURIN_BUILD_SHIPPING` value and derives `DO_CHECK`
as `1` for Debug and Release or `0` for Shipping. Boolean build switches are
always tested by value (`#if DO_CHECK`), never by macro presence.

The assertion evaluation contract owned by these configurations is documented
in [C++ Coding Standards](../Standards/CodingStandards.md#assertions).

Important helper APIs:

- `add_durin_project(...)`
- `add_durin_module(...)`
- `durin_add_native_test(...)`

### Material boundary audit

Use `.\DevTool.bat build MaterialBoundaryAudit` from the default Win64
Debug Editor preset after building the matching Editor and Game variants
from the same checkout. Build Debug Editor and Debug Game `all`, include
Sandbox, SandboxPluginBuild and DurinAssetTool on Editor, then build Debug
and Release Game `SandboxGameReceipt` and Shipping Game `all`. The explicit
target inspects these existing builds without running nested builds.

[MSVC evidence collection](../../../Engine/Scripts/Build/msvc_evidence.py)
reads the CMake cache, compile database and Ninja link inputs. It checks
input timestamps and COFF tables. Active compiler flags and forced includes
drive public header probes with PCH use disabled. Missing inputs, wrong
variants and incomplete symbol evidence fail the audit. Before enabling
LTO, add equivalent link map or debug evidence.

[Material policy](../../../Engine/Scripts/Build/verify_material_boundary.py)
checks generated registration, definitions, unresolved references, imports
and exports against [material capabilities](../../Runtime/Rendering/Materials/MaterialSystem.md#compile-lifecycle).
Editor provides positive controls. Game checks every linked DurinGame
module, including ShaderFormat and runtime plugins. Debug and Release
recompute complete Sandbox receipts in temporary output, including product
and input hashes and plugin selection. Only deployed modules and products
determine runtime dependencies. Build fingerprints can include build tools.
Shipping evidence ends at the linked images. Rendering requires separate
execution of the Cook and replay suites.

## Windows Process Manifests

`durin_target_enable_windows_long_paths(...)` applies the repository-owned
Windows manifest to process images. `DurinLauncher` calls it directly, and
`durin_add_native_test(...)` applies it to every native-test executable. Module DLLs do
not carry this process capability.

CMake attaches `CMake/Windows/DurinLongPathAware.manifest` as a target source so
the MSVC manifest tool merges it into the final executable. A post-link check
extracts the embedded resource and requires exactly one
`longPathAware=true` declaration. Host policy is a separate prerequisite
enforced by Setup and DurinDevTool; see
[Build and Run](BuildAndRun.md).

## Generated Metadata Flow

`add_durin_workspace()` invokes DurinHeaderTool (DHT) to discover reflected
headers across enabled modules before emitting project and module metadata.
Standalone projects use the same discovery phase. `add_durin_project(...)`
imports project metadata before adding module subdirectories. Metadata lives under
`<Project>/Intermediate/Build/<Platform>/<RuntimeVariant>/`. Debug, Release
and Shipping share DHT files within a worktree for the same platform and
runtime variant. DurinEditor and DurinGame use separate directories.

Each CMake tree owns `DHTDiscovery.json`. Preparation saves enabled module
directories and a digest of candidate paths in `DHTDiscovery.inputs`.
Incremental checks reuse those directories without loading project or plugin
descriptors. The digest refreshes the depfile when an ordinary header joins
or leaves the tree. Ninja checks the reflection manifest as a configure input
before building targets. A depfile tracks edits to candidate headers, including
ordinary headers. Export and reflection commands also record their header
inputs in depfiles. Keeping those paths out of explicit Ninja inputs lets
CMake's source globs trigger reconfiguration after a deletion or rename.
Discovery reuses file size and modification time for unchanged candidates
within the same tool, platform and parser configuration. Missing or obsolete
discovery inputs trigger reconfiguration. During normal edits only membership
changes update the manifest timestamp, so editing a reflected declaration
leaves the graph intact. Both generation commands read
the same manifest. When the last reflected header disappears, preparation
retires the module's generated DHT directory under the module lock.

After discovery, preparation publishes `DHTContext.json` beside the manifest.
It records project descriptor paths and module directories, plugin ownership and the resolved
export dependencies of each reflected module. CMake metadata and the snapshot
share the same resolved dependency list. Export and Reflection check the
platform, runtime variant, tool fingerprint and manifest digest before loading
this context. CMake watches the context for regeneration. Module metadata
and individual export files still determine which commands run. Standalone
generation without `--discovery` loads descriptors and discovers headers directly.

Ninja schedules two single-process commands per reflected module under the
global job limit. Reflection waits for the module's Export and required
dependency exports. Independent modules can run concurrently. DHT locks
conflicting writers by platform, runtime variant, project and module and
replaces individual files atomically.

| Phase | Public files in `<Module>/DHT/` | Private state in `<Module>/DHTState/` |
| --- | --- | --- |
| Export | `<Module>.export` | `export-state.json` holds source declarations |
| Reflection | Generated C++ headers and sources | `reflection-state.json` holds generated text, digests and cleanup ownership |

CMake tracks command stamps and public byproducts. DHT preserves timestamps
when public content is unchanged. Each phase owns its checksummed JSON
bundle. Reflection reads its own module's source records on demand. Missing,
stale or invalid records trigger a local read without writing Export state.
Standalone Reflection still needs the public exports.

- Reuse requires a matching cache fingerprint, schema, module, platform,
  runtime variant and phase context, including the API macro and active flags.
  Header size and timestamp guard content hashing. Touching identical bytes
  preserves source identity.
- A warm Export checks input fingerprints, record coverage and the public
  digest without decoding individual declarations. Projection validates
  records as it uses them and rebuilds damaged entries independently.
- A changed set or digest of tracked exports, including the module's own,
  rebinds all reflected headers in the module. A new name can shadow an
  earlier lookup. With stable exports, a local edit only rebinds that header.
- A corrupt bundle causes a cache miss. On Reflection schema changes only
  validated output ownership and pending cleanup names survive for the same
  module. Rerun after interruption to reconstruct outputs and retry cleanup.

`clean` and `rebuild` may remove public files while leaving private state
available for reconstruction. Project `purge` removes the runtime variant's
intermediate root, forcing cold generation.

Set `DURIN_DHT_LOG_LEVEL` to `DEBUG` for per-header timings and cache misses
or `WARNING` to suppress normal progress. Direct invocations accept `--quiet`.
See [Reflection Generation](../Tooling/ReflectionGeneration.md) for the
declaration grammar and public symbol contract.

### Module integration

Project entry scripts such as `Engine/CMake/EngineSetup.cmake` and `Sandbox/CMake/SandboxSetup.cmake` run before `add_durin_project(...)` and may perform project-specific setup such as third-party registration.

`add_durin_module(...)` imports generated per-module CMake metadata, wires reflection-generated sources and export files, applies shared PCH settings, and builds the resulting shared or static library.

Selected source plugins use this same module pipeline with separate plugin and
project ownership. CMake tracks descriptor discovery/enablement and publishes a
configuration-specific native closure through `<Project>PluginBuild`.
DHT passes plugin presence and ordered module declarations directly to
[CMake registration](../../../CMake/Deployment/PluginBuild.cmake). Only the owning
project supplies source and metadata paths. CMake assigns each module a build
directory under `Plugins/<Project>/<Plugin>/<Module>` in the build tree.
`durin_register_plugin_catalog` watches the catalog in both modes. Standalone
callers supplying only a project and catalog path read registration data from
the catalog. Game receipts and Editor exports use the registered runtime roots.
Once workspace targets exist, CMake collects each module's link closure and
target types. Export depends on the inventory targets registered at creation,
including inventories for content-only plugins. Projects without plugin inputs
have no inventory target.
DBT's [`plugin-inventory-inputs`](../../../Engine/Source/Programs/DurinBuildTool/durin_build_tool/plugin_inventory_inputs.py)
selects the native binaries, groups dependencies by module and returns the
inventory template and build target names. CMake resolves file paths and
tracks build dependencies. DBT's
[`plugin-inventory`](../../../Engine/Source/Programs/DurinBuildTool/durin_build_tool/plugin_inventory.py)
command stages the binaries and publishes `PluginBuild.json`. Its depfile lets
Ninja restore missing staged copies. Generated
state, exports, inventory identity, and the fixture contract are defined in
[Plugin source build integration](../../Workspace/Plugins.md#source-build-integration).

When `BUILD_TESTING` is enabled, `add_durin_project(...)` registers native tests
from the project's `.dproject` `Tests.Native.Root` declaration, exposed as
`DURIN_PROJECT_TESTS_DIR`. Omission declares no test root. All projects share
the Engine test binary deployment root; project tests need no output-path
lookup through another test target. Test subdirectories and GoogleTest are excluded from
CMake's default `all` target. `DurinNativeTests` explicitly aggregates every
native-test executable for whole-suite builds.

Ordinary module sources under `Public` and `Private` are discovered by per-module
CMake `GLOB_RECURSE CONFIGURE_DEPENDS` rules. Adding or removing a supported C/C++
source or header therefore updates the Ninja graph during a normal build. DHT
metadata only describes module configuration, reflection inputs, and generated
outputs; it does not freeze the ordinary source list at configure time.

Headers under `Public` stay in the owning module's source list for IDEs.
Consumers inherit the public include directories and the selected compilation
units under `Public`. They do not inherit headers through `INTERFACE_SOURCES`.
Compiler dependencies track header changes for incremental builds.

Source discovery classifies `Windows`, `MacOS`, and `Linux` subtrees as
platform-owned. Each module target compiles common sources plus exactly the
subtree selected by `DURIN_TARGET_PLATFORM`; foreign implementation sources are
excluded. Foreign headers remain `HEADER_FILE_ONLY` sources for IDE visibility.
An unknown target platform fails configuration before a partial module graph is
created.

DHT and DevTool validate each `.dproject` against the schema and pass the result
to DurinBuild's `ProjectDescriptor`. It resolves module paths, applies root module
defaults and checks native test directories. DevTool keeps the original text for
scaffolding edits.
The project parser owns `PluginDependencies` and preserves declaration order.
The plugin resolver uses the same field reader. Both use DurinBuild's identifier
checks, so workspace loading can validate projects without importing the resolver.

DurinBuild's `WorkspaceIndex` preserves project order and indexes ordinary module
ownership from `ModuleDirs` alone. Project and module lookups ignore case within
their respective namespaces. Conflicts report both paths. Module paths retain
the registered spelling, which DHT requires for CMake target references.
Building the index never reads a `.dmodule`. DHT loads ordinary modules on demand
unless plugin enumeration needs the full graph. Plugin modules stay separate
from ordinary project registrations.

DurinBuild's `ModuleDescriptor.dependencies_for(platform)` groups required,
optional and dynamic dependencies. Dynamic dependencies include `All` followed
by the target platform. DevTool checks references across all declared platforms
through `ModuleDescriptor.dependencies`. DHT follows required and dynamic edges
to enable modules. Reflection follows required edges and independently enabled
optional edges. Plugin resolution applies its own eligibility, host, phase and
cycle checks to the same groups. Reflection commands can restore their inputs
without loading descriptors.

Each DHT configuration load shares one DurinBuild `DescriptorContext` across
projects and plugin resolution. The context reads each resolved path once and
uses a fixed schema directory. `load_project()` caches validated models by path
and preserves the original text. `load_module()` also keys on the owning project.
Reading raw JSON first never skips validation when a model is requested.
Each plugin catalog tracks its own inputs using fingerprints of the original bytes.

Workspace discovery shares a context within each operation. DevTool starts a
fresh one after scaffolding writes so final validation sees the updated files.
DBT workspace membership loads only projects. Changes to the context invalidate
membership, while module and plugin resolver changes leave it untouched.

During configuration, CMake hashes the DHT Python package, DurinBuild workspace
index, descriptor context, schemas,
shared JSON and identifier validators, package initializer, project and module parsers, plugin
resolver, runtime variant definitions and `requirements.txt` into `DHT.fingerprint`.
Those files are configure dependencies. Discovery, Export and Reflection
commands depend on the full fingerprint. DHT also checks it when loading
`DHTContext.json`.

CMake derives `--cache-fingerprint` from the same file hashes. It covers DHT
generation and cache code plus shared runtime variant definitions. Changes to
bootstrap, output locking, CMake emitters, requirements or depfile formatting
rerun the commands while allowing cached work to be reused. Configured module
inputs and dependency export digests still govern reuse after graph changes.
Discovery and both phase bundles use this narrower identity. The bundles
retain the `ToolFingerprint` field. Standalone commands that omit the cache
fingerprint use the tool fingerprint as before.

## Game deployment declarations and completed receipts

Module descriptors keep linking and dynamic loading separate. Public/private
(and enabled optional) dependencies remain linker inputs. `DynamicDependencies`
contains `All`, `Win64` and `MacOS` module-name arrays. DHT enables their build
closure without linking them. Engine declares Renderer; RHI declares the platform
backend. Engine's ordinary root is DurinLauncher, whose closure reaches these
modules. Project roots such as Sandbox continue to come from BaseModules.
Dynamic cycles back through linked modules are valid; linked dependency cycles
remain errors. Receipt aggregate targets build dynamic products without adding
cyclic per-library build edges.

`RuntimeFiles` declares non-module runtime products relative to the module:

```json
{
  "RuntimeFiles": [
    {"Source": "Resources/runtime.bin", "Destination": "Resources/runtime.bin", "Kind": "RuntimeData"}
  ]
}
```

Sources must stay inside the module. Kinds are NativeLibrary, RuntimeData and
License. DHT and DBT share the deployment destination checks in
[`deployment_paths.py`](../../../Engine/Source/Programs/DurinBuild/durin_build/deployment_paths.py).
Use paths relative to the deployment root with forward slashes and no empty,
`.` or `..` segments. DHT passes each field separately to CMake, so a module's
`Provenance` can contain a literal `|`.

Package CMake integrations use `DURIN_DECLARED_RUNTIME_FILES` entries of
`source|destination|kind|license|provenance` and set `DURIN_DEPLOY_LICENSE` plus
`DURIN_DEPLOY_PROVENANCE` on redistributed third-party native targets. Tracy
publishes its DLL and license this way. The five fields reserve `|` as a separator.
CMake converts these entries to the same TSV columns as module declarations
and tracks source files separately as build dependencies. Native module products retain their
existing owning project/plugin; imported/link-interface targets retain graph
identity without inventing a DLL product.

For Win64 MSVC and macOS arm64 Debug/Release Game builds, `<Project>GameReceipt` builds the
ordinary and available plugin closure, then publishes
`Build/<preset>/TargetReceipts/<Project>/<Configuration>/TargetReceipt.json`.
It participates in `all`; an individual library build does not publish a complete
receipt. During configuration CMake records target properties and graph edges
in a per-project `Targets.tsv`. DBT's
[`game-receipt-inputs`](../../../Engine/Source/Programs/DurinBuildTool/durin_build_tool/game_receipt_inputs.py)
command classifies products, validates redistribution metadata and assembles
the receipt specification. CMake resolves target paths into `Build.inputs`.
After the products are built, DBT's
[`target-receipt`](../../../Engine/Source/Programs/DurinBuildTool/durin_build_tool/target_receipt.py)
command publishes the receipt and writes `Build.d` for incremental updates.
Planner changes trigger configuration. Publisher changes only rerun publication.

```powershell
.\DevTool.bat build SandboxGameReceipt --preset Win64-Debug-DurinGame
```

The publisher hashes completed products, source/build inputs and the generated
build specification. Inputs cover target source/header/generated files, descriptors,
CMakeCache settings, imported artifacts and build rules; startup-only Plugins.json is excluded.
CMake discovers `.cpp`, `.cc`, `.cxx`, `.h`, `.hpp` and `.inl` files for module
targets and CookCompatibility. Game receipts follow the selected targets'
sources, including explicitly added files. Cook covers every workspace
project's Runtime and Developer trees across platforms and runtime variants.
For plugins, DHT supplies the discovered declarations before host and platform
selection. Cook includes each plugin descriptor and scans the declared module
directories under Public and Private. Prebuilt component bundles use the same
discovery rules to copy plugin and module descriptors without native sources.
Engine plugins come from `BuiltinPlugins.json`. Project discovery stops at
the first plugin descriptor in each directory branch.

CMake tracks file membership at configure time. During the build,
DBT's [`cook-compatibility`](../../../Engine/Source/Programs/DurinBuildTool/durin_build_tool/cook_compatibility.py)
command hashes runtime/provider sources, plugin declarations, DHT generation
code, descriptor logic and project/module/plugin schemas. Changes to tool
requirements, output locks, CMake emitters, cache bookkeeping, deployment paths
or depfile formatting still invalidate the DHT fingerprint. They leave Cook compatibility
unchanged. DBT implementation changes can rerun the command. It updates the
digest and generated header only when their contents change. A depfile
tracks edits without making ordinary sources CMake configuration inputs.
Only PluginCook.cpp includes the generated digest header. Completed receipts
and ExportComponent read the same digest file. See [Cook input ownership](../../Runtime/Assets/Build/Cooking.md#coordinator-and-input-ownership)
for its compatibility boundary and host/target admission.
The receipt also retains catalog BuildInputs and plugin module Binary/Phase
bindings, so export does not need PluginBuild.json. Existing source admission
continues to consume its own inventory. The receipt binds target/ABI, module
owners, linked/dynamic edges, runtime-file
categories, destinations, prerequisites and hashes. MSVC CRT minimum version comes
from the actual compiler toolset directory. A failed receipt publication retires
its previous success marker. Source stage verifies recorded native inputs and
selected product bytes, so changing sources or artifacts requires rebuilding.

Available receipts are build inventories. GameExport derives the selected receipt
for the frozen Cook selection without rebuilding or republishing availability.
See [Game deployment](../../Runtime/Application/GameDeployment.md#native-receipt-selection)
for selection and publication. Other platforms/configurations do not gain receipt
or export capabilities merely because they share the descriptor fields.

The tool-host configure step runs DBT's
[`export-backend`](../../../Engine/Source/Programs/DurinBuildTool/durin_build_tool/export_backend.py)
to generate `ExportBackend.json`. The component publisher has a separate
implementation so changing publication alone does not rerun configuration.
Both `export-backend` and `bundle-export-component` use
DurinBuild's [workspace reader](../../../Engine/Source/Programs/DurinBuild/durin_build/workspace.py)
to validate project membership in declaration order. Bundling checks that
the selected project descriptor matches the receipt before creating the
destination. DBT and DevTool share DurinBuild's
[preset resolver](../../../Engine/Source/Programs/DurinBuild/durin_build/cmake_presets.py)
for inherited cache values and `binaryDir`. The generated Games
records carry preset name, platform, project, configuration and exact receipt/
artifact/dependency paths. The same records serve DevTool Cook/Stage and the
published standalone export component. These are declared product sets, not
completed-build evidence; missing/stale receipts still require a GameReceipt build.
DHT registers Game roots using the Game variant even in an Editor tool build.
The tool component follows link/dynamic edges plus explicitly declared Cook and
Runtime project/plugin providers instead of traversing every shared-library target.
DBT's [`export-component-inputs`](../../../Engine/Source/Programs/DurinBuildTool/durin_build_tool/export_component_inputs.py)
selects binaries from that closure and produces both the recipe template and
its file dependencies. CMake expands target paths and Windows runtime DLL lists
when generating `ExportComponent.inputs` and the Ninja publication rule.
The rule runs [`export-component`](../../../Engine/Source/Programs/DurinBuildTool/durin_build_tool/export_component.py)
to publish the component, backend, platform policy and contract schemas.

## Build Output Isolation

After loading DHT's project metadata, `add_durin_project` calls
[`durin_set_project_output_paths`](../../../CMake/Project/ProjectOutputs.cmake)
before entering module and test directories. Runtime binaries, libraries and
symbols use the project's binary root. All projects share the Engine test
output root. Plugin modules override their runtime, library and symbol paths
within the module scope.

Each worktree owns its `Build/`, `Binaries/`, and `Intermediate/` trees. Use
separate worktrees when workflows need concurrent writers. Within one worktree,
presets have distinct CMake `binaryDir` values, while final outputs are derived
from the CMake configuration. Tracy uses the ordinary Debug and Release runtime
directories; there is no separate profiling configuration. Third-party runtime
DLLs are deployed beneath `Binaries/<Platform>/<CMakeConfig>/ThirdParty/`.

A preset's `binaryDir` isolates CMake, object, and Ninja state only—not DHT
metadata. All presets in a worktree must still follow the single-writer workflow
in `BuildAndRun.md`.

## Module Output Naming

Shared module naming is part of the runtime contract. Current outputs follow
`<RuntimeVariant>-<ModuleName>`, for example:

- `DurinEditor-Core.dll`
- `DurinEditor-RenderCore.dll`
- `DurinEditor-DerivedDataCache.dll`
- `DurinEditor-TextureCompressor.dll`
- `DurinEditor-MeshBuilder.dll`
- `DurinGame-Core.dll`

CMake generates `Modules/ModulePaths.gen.h` from the ordinary shared library
targets of the configured runtime variant. Each entry pairs the module name
with CMake's `TARGET_FILE_NAME`. Core embeds the table so binaries can move
between build and deployment directories. Plugin paths come from
[plugin startup selection](../../Workspace/Plugins.md).
Developer recipe modules are emitted only for selected authoring targets;
their absence from the `DurinGame` target and deployment closure is enforced
during configuration.

## Optional Profiling Linkage

`DURIN_ENABLE_TRACY` defaults to `OFF`. Disabled targets receive
`DURIN_WITH_TRACY=0` and the build does not inspect, compile, link, or deploy
Tracy. Profiling presets set `DURIN_WITH_TRACY=1` and link repository targets to
one shared `Tracy::TracyClient` runtime placed beside the selected profiling
launcher. Shipping rejects the option.

## DurinDevTool Command Interface

DurinDevTool is organized by dependency direction rather than by command size.
Files under `durin_dev_tool/commands/*_specs.py` own declarative grammar and
Python dependency metadata only. Command-family `handler.py` modules translate parsed
namespaces and repository I/O into typed requests. Application services such as
`build/core.py`, `bootstrap/application.py`, and `worktree/application.py`
coordinate use cases; they do not own parser declarations. Domain state lives
in each family's `models.py` or typed request modules, while infrastructure
details stay in focused owners such as `build/process.py`, `build/locking.py`,
`bootstrap/manifests.py`, `bootstrap/installer.py`, `worktree/git.py`, and
`worktree/links.py`.

Extend an existing command by changing its specification, adapter, and owning
service separately. Add reusable behavior to the narrow owner module instead
of re-exporting it through `build.core` or another compatibility facade. Tests
should import and patch that same owner module. Lightweight architecture tests
enforce the main adapter-to-service-to-model/infrastructure boundaries.

DurinDevTool's direct parser and interactive shell share one command specification
for command names, slash aliases, accepted options, defaults, summaries, and
help. Lowercase named syntax is canonical; interactive slash prefixes remain a
compatibility form.

`build` and `rebuild` default to target `all`, while `test` requires an explicit
target, `@domain`, or `all`. Named targets accept a case filter. In the shell
and on the command line, `test list [query]` inspects the
configured CMake registry without building. An option belongs only to commands that consume it: toolchain and job
overrides are not accepted by artifact-only commands such as `purge`, `run`,
`path`, or `open`, and child-output selection is not accepted by discovery or
external-opening commands. The direct `presets`, `status`, `path`, and `open`
actions use the same display and context paths as their interactive counterparts.
Commands that need third-party Python packages declare those modules directly;
pure discovery and standard-library commands run in the bootstrap interpreter.

`presets` is list-only. Explicit `preset <number-or-full-name>` selection uses
one resolver in direct and interactive entry paths. Bare `worktree` defaults to
the side-effect-free `list` leaf, and nested help such as `help worktree add` is
generated from the same command specification as `worktree add --help`.

Interactive shell startup resolves only repository configuration, the host build
profile, registered presets, and the selected preset. CMake discovery, job-count
resolution, environment setup, compiler validation, and required-command checks
are deferred until the first configure, build, clean, rebuild, or test request.
The resolved toolchain environment is cached by the shell and reused across
preset switches; operation locking remains scoped to command execution, so an
idle shell does not own the checkout lock. Status output distinguishes unresolved
session defaults from a validated toolchain context.

## Module Scaffolding Kinds

Module scaffolding accepts runtime, editor, and developer kinds. Developer
modules default to `Source/Developer/<ModuleName>` and the `DurinEditor` root;
generated descriptors and the project's `ModuleDirs`/root lists remain the
only build classification. Custom `--path` and explicit `--enable` values take
precedence, and no `DurinDeveloper` runtime variant exists.

## Related Docs

- `Documentation/Runtime/ObjectSystem/Versioning.md`
- `Documentation/Runtime/ObjectSystem/ReflectionSystem.md`
- `Documentation/Runtime/ObjectSystem/GarbageCollection.md`
- `Documentation/Development/Build/BuildAndRun.md`
- `Documentation/Development/Build/RuntimeVariants.md`
- `Documentation/Development/Build/Profiling.md`
- `Documentation/Runtime/Application/RuntimeLifecycle.md`
- `Documentation/Runtime/Core/FileIO.md`

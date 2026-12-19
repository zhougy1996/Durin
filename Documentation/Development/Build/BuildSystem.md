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

[NativeTestDeclaration.cmake](../../../CMake/Project/NativeTestDeclaration.cmake)
creates test executables and normalizes declaration arguments.
[NativeTestRegistration.cmake](../../../CMake/Project/NativeTestRegistration.cmake)
owns execution hosts, resource locks and CTest registration.
[NativeTestRegistry.cmake](../../../CMake/Project/NativeTestRegistry.cmake)
checks source ownership and emits the target inventory used by DevTool.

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

`add_durin_project(...)` invokes DurinHeaderTool, imports generated project
metadata from
`Engine/Intermediate/Build/<Platform>/<RuntimeVariant>/...`,
resolves active runtime-variant values, and then adds module subdirectories for
the current project.

DHT uses atomic replacement and cross-process locks scoped by platform, runtime
variant, project, and module. Conflicting writers serialize while independent
modules remain parallel. Presets in one worktree intentionally share
configuration-independent metadata.

Reflected modules also keep two persistent phase-state bundles under
`<Project>/Intermediate/Build/<Platform>/<RuntimeVariant>/<Module>/DHTState/`:
`export-state.json` and `reflection-state.json`. They are separate, versioned,
checksummed canonical JSON records. Their
identity includes the DHT SHA-256 fingerprint, platform, runtime
variant, module, normalized logical header, current header content, and the
module API macro, active DHT flags and phase-specific settings.

Export state v6 stores immutable source declarations per header. Export
alone writes this bundle. It projects declarations into public symbols and
resolves them against current dependency exports. A warm Export verifies
the bundle checksum, context, header set and fingerprints, dependency digests
and public export digest. It skips reconstructing typed declarations and
parsing the public export. During projection it validates each reused source
record and preserves its serialized value. The private JSON arrays follow
named tuple field order. Incompatible changes require a source version bump.

When Reflection needs semantic work, it reads matching records from its own
module's bundle.
Missing, stale or incompatible records use the same reader locally.
Standalone Reflection still requires the public exports. It never repairs
or publishes the private Export bundle.

Reflection state v4 stores export
file digests once per module. Each header record holds generated text and
counts. On a schema mismatch, DHT retains only the module identity and the
validated lists of generated and pending output names. These lists remain
available for stale-file cleanup. Ordinary included-header
contents are intentionally absent because DHT parses each reflected header
using its own source snapshot and exported-symbol model.

The phase state is reconstruction data, not a generated compiler input. CMake
owns the public export, generated source, generated header, and command-stamp
outputs, but does not list `DHTState` as an output, byproduct, or dependency. Consequently,
`clean` and `rebuild` may delete every generated DHT output while retaining
valid bundle records; DHT rematerializes missing outputs without reparsing
headers. DurinDevTool project `purge` owns the enclosing runtime-variant
intermediate root and removes the cache, so the next generation is deliberately
cold.

Ninja schedules each module's Export and Reflection commands alongside
compiler jobs under the global `-j` limit. Each command occupies one job slot
and processes headers in module declaration order in a single Python process.
Independent module phases can run concurrently once their dependencies are
ready. Reflection waits for the module's own export and required dependency
exports.

Export reports how many headers it parsed. Reflection reports how many
headers it resolved, parsed locally and rematerialized from generated text.
Per-header timings and cache failures appear at DEBUG level. Invalid bundles
cause cache misses. When the enclosing checksum remains valid, the next
Export projection rebuilds only the malformed records. Rerunning the build after an
interrupted publication reconstructs missing data and retries pending stale
output cleanup. Set `DURIN_DHT_LOG_LEVEL` to `DEBUG` for
per-header diagnostics or `WARNING` for Ninja-only progress unless DHT reports
a problem. Direct DHT invocations may pass `--quiet` to override `--log` and
retain only warnings and errors.

Generated metadata is part of the source of truth. If a module appears
incomplete, inspect its `Engine/Intermediate/Build/...` metadata
and DHT output before assuming source files are missing.

Project entry scripts such as `Engine/CMake/EngineSetup.cmake` and `Sandbox/CMake/SandboxSetup.cmake` run before that helper and may perform project-specific setup such as third-party registration.

`add_durin_module(...)` imports generated per-module CMake metadata, wires reflection-generated sources and export files, applies shared PCH settings, and builds the resulting shared or static library.

Selected source plugins use this same module pipeline with separate plugin and
project ownership. CMake tracks descriptor discovery/enablement and publishes a
configuration-specific native closure through `<Project>PluginBuild`. Generated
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

Source discovery classifies `Windows`, `MacOS`, and `Linux` subtrees as
platform-owned. Each module target compiles common sources plus exactly the
subtree selected by `DURIN_TARGET_PLATFORM`; foreign implementation sources are
excluded. Foreign headers remain `HEADER_FILE_ONLY` sources for IDE visibility.
An unknown target platform fails configuration before a partial module graph is
created.

During configuration, CMake hashes the tracked DHT Python package together with
`requirements.txt` into `DHT.fingerprint`. Those files are configure dependencies,
and export/reflection build commands depend on the resulting fingerprint. The
fingerprint is also passed into DHT's persistent phase bundles,
so a tool implementation change invalidates both CMake's build edge and DHT's
internal cache. Both phases use the same tool fingerprint. Changes to schema,
parser/generator context, platform, runtime variant and header content cause cache misses
deterministically. A change to the set or digest of any tracked export,
including the module's own export, invalidates semantic results for every
reflected header in that module while preserving source records. A newly exported name can shadow an earlier unqualified lookup even
when the previous target is unchanged. With stable exports and generation
context, an isolated header edit only requires parsing that header.

Export and Reflection use the same platform-independent source reader.
DHT flags select editor and editor-only data for the runtime variant.
Platform conditions cannot select reflection markers. The target platform
still participates in module selection, output paths and cache identity.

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
License; destinations are relative to deployment root. Package CMake integrations
use `DURIN_DECLARED_RUNTIME_FILES` entries of
`source|destination|kind|license|provenance` and set `DURIN_DEPLOY_LICENSE` plus
`DURIN_DEPLOY_PROVENANCE` on redistributed third-party native targets. Tracy
publishes its DLL and license this way. Native module products retain their
existing owning project/plugin; imported/link-interface targets retain graph
identity without inventing a DLL product.

For Win64 MSVC Debug/Release Game builds, `<Project>GameReceipt` builds the
ordinary and available plugin closure, then publishes
`Build/<preset>/TargetReceipts/<Project>/<Configuration>/TargetReceipt.json`.
It participates in `all`; an individual library build does not publish a complete
receipt. Configure emits only Build.inputs, never a success receipt.

```powershell
.\DevTool.bat build SandboxGameReceipt --preset Win64-Debug-DurinGame
```

The publisher hashes completed products, source/build inputs and the generated
build specification. Inputs cover target source/header/generated files, descriptors,
CMakeCache settings, imported artifacts and build rules; startup-only Plugins.json is excluded.
Configure also computes a configuration-independent CookCompatibility digest over
runtime/provider source and DHT/schema inputs, embeds it in Projects, and records it
in completed receipts. See [Cook input ownership](../../Runtime/Assets/Build/Cooking.md#coordinator-and-input-ownership)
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

The tool-host configure step also generates ExportBackend.json. The existing
preset loader resolves inherited cache values and binaryDir; the generated Games
records carry preset name, platform, project, configuration and exact receipt/
artifact/dependency paths. The same records serve DevTool Cook/Stage and the
published standalone export component. These are declared product sets, not
completed-build evidence; missing/stale receipts still require a GameReceipt build.
DHT registers Game roots using the Game variant even in an Editor tool build.
The tool component follows link/dynamic edges plus explicitly declared Cook and
Runtime project/plugin providers instead of traversing every shared-library target.

## Build Output Isolation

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

The runtime module loader expects that naming convention.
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

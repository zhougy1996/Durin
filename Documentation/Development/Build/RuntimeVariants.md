# Runtime Variants

Summary: Define how build presets select independent runtime module closures and outputs.

Last reviewed: 2026-12-26

This document explains runtime variants, how presets select them, which compile
definitions they expose, and what must be updated when adding one.

For workspace, project, module, and runtime-variant boundaries, also read
`Documentation/Workspace/WorkspaceProjects.md`.

## Overview

Durin separates three concepts:

- project
- runtime variant
- CMake target

A runtime variant is the workspace-wide host mode used for the current build.
Current built-in runtime variants are:

- `DurinEditor`
- `DurinGame`

Runtime-variant definitions live in
`Engine/Source/Programs/DurinHeaderTool/durin_header_tool/config/runtime_variant_config.py`.

## Presets And Generated Metadata

`CMakePresets.json` is the source of truth. Each main preset selects:

- `CMAKE_BUILD_TYPE`
- `DURIN_RUNTIME_VARIANT`
- a dedicated CMake build directory

Testing and PCH options are preset behavior, not runtime-variant semantics.
Every registered build preset enables native-test configuration, and tests are
built on demand rather than by the default `all` target. Multiple presets can
map to the same runtime variant and final-output directories; their operational
roles are documented in `Documentation/Development/Build/BuildAndRun.md`.

Tracy instrumentation is enabled by default in Debug and Release for both
runtime variants and excluded from Game Shipping. There are no separate
profiling presets. See
`Documentation/Development/Build/Profiling.md`.

DurinHeaderTool emits configuration-independent metadata under
`Engine/Intermediate/Build/<Platform>/<RuntimeVariant>/`. Debug, Release, and
Shipping presets for the same runtime variant intentionally share this
metadata within a worktree, including each module's persistent `DHTState`.
Phase-state records still validate their platform, runtime variant, DHT fingerprint,
schema, parser/generator context and semantic inputs before reuse.
Preset sharing therefore reuses only compatible entries,
and all presets remain subject to the checkout/module single-writer locks.

## Derived Build Behavior

Runtime variants determine:

- module output naming such as `DurinEditor-Core.dll`
- launcher output naming such as `DurinEditor.exe`
- runtime output directories such as
  `Engine/Binaries/<Platform>/<Config>/Runtime/<RuntimeVariant>/`
- semantic compile definitions including `DURIN_WITH_EDITOR` and
  `DURIN_WITH_EDITORONLY_DATA`

Prefer `DURIN_WITH_EDITOR` for code-level branching. Use the runtime variant for
output naming and runtime module filename construction.

## Editor Behavior And Data

Both feature macros are explicit numeric `0`/`1` definitions, derived from the
runtime-variant configuration and supplied consistently to module compilation,
shared PCHs, standalone programs, and HeaderTool's hermetic parser:

- `DURIN_WITH_EDITOR` selects editor behavior and editor-service dependencies.
- `DURIN_WITH_EDITORONLY_DATA` selects authored source, import provenance,
  graph/presentation, and reconciliation members in native asset layouts.

Use `#if`, not `#ifdef`: both macros are defined in Game builds too.
Editor requires editor-only data. A future headless authoring variant may retain
data without editor behavior, but no such additional variant is currently defined.
DurinEditor uses `1/1`; DurinGame uses `0/0`. `Misc/Build.h` validates the contract.

Keep `DPROPERTY(EditorOnly)` inside the data guard: the annotation strips fields
from cooked serialization, whereas the macro removes their C++ storage and Game
reflection registration. HeaderTool generates separate metadata for each variant;
never mix generated reflection files, PCHs, or binaries across variants.
Cooked runtime properties and payload readers remain available without source
data. Authored publication/build paths reject use when source data is absent.

The macOS profile includes `MacOS-arm64-Debug-DurinGame` and
`MacOS-arm64-Release-DurinGame` alongside its Editor presets. Both Game
presets publish project receipts for [Game export](../../Editor/Guides/ExportingGames.md).

## Module Selection

Each `.dproject` file defines `BaseModules` plus optional per-runtime-variant
`ExtraModules.<RuntimeVariant>.Modules`.

DurinHeaderTool treats those entries as the root module set for the active
runtime variant and resolves transitive dependencies from there.

UI backends follow the same closure rule. `MonaCore` supplies reusable
contracts, `Mona` supplies application/window/presentation services, and neither
selects a concrete backend. Launch composes MonaImGui only in an editor build;
the dependency remains optional so a DurinGame closure contains Mona and
MonaCore but no MonaImGui module metadata or runtime binary. Adding a future
game UI backend requires selecting that backend as its own module rather than
adding MonaImGui to the generic Mona dependency graph.

The `developer` module-creation kind is not a runtime variant. It defaults a
new module to the `DurinEditor` root and `Source/Developer`, while the project
descriptor roots and dependency closure still decide whether that module is
present. Developer modules required by headless programs are selected
explicitly by those programs; `DurinGame` does not gain a Developer branch.
The Engine editor currently selects `DerivedDataCache`, `ShaderBuild`, `TextureCompressor`,
and `MeshBuilder`. Package audit, storage inventory, and
canonical-resave dry-run select no Developer module. Canonical-resave apply
explicitly loads `MeshBuilder`, `TextureCompressor`, and
`AssetForgeBuiltins` so uncooked PostLoad
recovery can reach family-owned readiness before the canonical save.

`ShaderBuild` privately owns Slang and Shader DDC orchestration and is selected
only for DurinEditor and Cook-capable tools. RenderCore owns the compiler-free
cooked library reader and has no DerivedDataCache or Slang edge. DurinGame
therefore gains none of `ShaderBuild`, `DerivedDataCache`, compiler binaries,
Shader sources, local dependency manifests, asset recipe modules, or editor
modules. Its non-Material Shader authority is the Cook output
`Shaders/ShaderLibrary.dslb`; Material programs remain package-local.

## Adding A New Runtime Variant

Minimum steps:

1. Add the built-in runtime-variant entry in
   `Engine/Source/Programs/DurinHeaderTool/durin_header_tool/config/runtime_variant_config.py`.
2. Add or update matching `ExtraModules.<RuntimeVariant>.Modules` entries in the
   relevant `.dproject` files when the module set should differ.
3. Add matching presets in `CMakePresets.json`.
4. Verify generated output under
   `Engine/Intermediate/Build/<Platform>/<RuntimeVariant>/`.
5. Decide both editor behavior and editor-only data values and verify launcher
   naming, module naming, config file naming, and variant-specific reflection.

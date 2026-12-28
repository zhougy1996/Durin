# Workspace And Projects

This document explains the boundary between the workspace, projects, modules,
and runtime variants in the current Durin architecture.

## Overview

Use this mental model:

- workspace = the repository root
- project = a top-level code or content owner inside the workspace
- module = a build and runtime loading unit inside a project
- runtime variant = the workspace-wide host mode selected for one configure or build tree

## Workspace

The workspace is the repository root, opened as the top-level CMake source directory for normal development.

Typical workspace contents:

- `Engine/`
- game projects such as `Sandbox/`
- root `CMakeLists.txt`
- root `CMakePresets.json`

## Projects And Modules

Runtime ordinary-project descriptors and current-project management belong to
Projects, alongside plugin selection. Core retains physical paths and generic
module/mount mechanisms. The principal API and pending-versus-active edit rules
are defined by [Project metadata and management](Plugins.md#ordinary-project-management).

Editor automatic restore uses the separately persisted `RestoreProjectFile` and
`AutoRestoreEnabled` policy in `ProjectHistory.yaml`, rather than assuming the
first recent entry is the restore target. Legacy histories initialize that target
from their first entry once. Removing the target leaves Browser startup instead
of silently selecting another recent project. Explicit project arguments take
precedence; an unavailable requested target is an admission failure. Automated
bounded-tick and startup-command launches do not record interactive project
history. Interactive history is recorded after workspace admission succeeds.

Projects are top-level owners such as `Engine` or `Sandbox`. They typically own `.dproject`, `Source/`, `Configs/`, `Intermediate/`, and `Binaries/`.

At runtime, launch a specific project with
`DurinDevTool run --project <path-to-project.dproject>`. DurinDevTool accepts a
workspace-relative or absolute existing descriptor and forwards its normalized
absolute path through the launcher's `--project=<path>` contract. The project
root is the descriptor's parent directory, so projects may live outside the
engine workspace. `ProjectName` is display/build identity; the selected
project root plus its explicit `Content` path publishes the fixed logical
`/Game/` mount. The engine root plus `Content` publishes `/Engine/`.

`Durin.dworkspace` declares build membership in an ordered `Projects` array of
workspace-relative `.dproject` paths. `Engine/Engine.dproject` comes first;
other projects follow their initialization dependencies. Paths must remain
inside the workspace, project roots cannot overlap, and project names are
unique without regard to case. Descriptor filenames match `ProjectName`.
Project entry CMake files retain custom initialization. Unlisted directories
are not implicitly discovered as build projects.

DevTool and DurinBuildTool use the same
[DurinBuild workspace loader](../../Engine/Source/Programs/DurinBuild/durin_build/workspace.py).
CMake gets the ordered `.dproject` paths from DurinBuildTool and passes them
to DurinHeaderTool for cross-project dependency resolution.

Projects declare native tests through `Tests.Native.Root`, for example
`"Tests": {"Native": {"Root": "Tests/Native"}}`. The root is a relative,
contained subdirectory of the project; omission declares no native-test root.
A declared directory may not exist yet, so empty projects retain ownership
when their first tests are added. Target sources and link dependencies remain
in the test directory's CMake files. Those files own project tests only;
shared test infrastructure belongs in the workspace's shared build/support
directories. Project descriptors define test roots. CMake declarations assign
sources to targets and identify the modules each target covers.

### Descriptor Schemas And Validation

The repository-owned structural contracts are
[`durin-project.schema.json`](../../Engine/Source/Programs/DurinBuild/schemas/durin-project.schema.json)
and
[`durin-module.schema.json`](../../Engine/Source/Programs/DurinBuild/schemas/durin-module.schema.json).
Both use JSON Schema Draft 2020-12. DurinBuild owns these schemas alongside
the workspace and plugin schemas. DurinHeaderTool and DurinDevTool share
[JSON decoding and validation](../../Engine/Source/Programs/DurinBuild/durin_build/json_contract.py)
before constructing project and module descriptors.
The VS Code settings template associates `*.dproject` and `*.dmodule` files
with them for completion and inline diagnostics. A descriptor may include a
non-empty `$schema` string for another editor, but it is optional and does not
select the runtime validator.

`ProjectName` and `ModuleName` are the only required construction fields.
Omitted project maps/lists are empty, except that omitting `BaseModules`
enables every `ModuleDirs` entry as a base root. Omitted module dependency and
reflection-header lists are empty, `LinkType` defaults to `Shared`, and `PCH`
defaults to `Self`. The supported link types are exactly `Shared` and `Static`.
The project schema covers the complete descriptor, including the runtime-owned
`Mounts` section described below, even though DHT retains only build fields in
its project model.

Descriptor loading is strict and does not coerce values. Unknown root or
nested fields, wrong scalar/container/element types, typed fields set to
`null`, empty required names/paths, exact duplicate list items, duplicate JSON
object members, and unsupported closed-set values fail configuration. Errors
identify the descriptor and JSON property path; malformed JSON additionally
reports its line and column. This makes misspellings such as
`PrivateDependecies` fail before generated CMake metadata is published instead
of silently selecting an empty dependency list.

Schemas own structural validation only. Case-insensitive project/module
uniqueness, project ownership, dependency graph validity, runtime-variant
references, filesystem existence, relative-path containment, canonical mount
overlap, and mount dependency rules remain explicit semantic checks in the
owning tool or runtime because they require workspace or filesystem context.

## Mounted Content And Source Files

A logical mount has one owner `Root`, one configurable relative `ContentPath`,
and one effective physical directory returned by `GetContentDir()`.
Extensionless `FPackagePath` package identities resolve relative to that
directory. Import source files instead use normalized explicitly based
physical filenames; they do not acquire package identities or resolve through
the mount registry:

```text
/Game/Textures/T_Stone
  -> <project>/Content/Textures/T_Stone.dasset

/Game/Art/Stone.png
  -> <project>/Content/Art/Stone.png
```

The engine publishes `/Engine/`; the selected project publishes `/Game/` and
may reference `/Engine/`. Registry publication is immutable for the active
project lifetime.

An active project may declare plugin-shaped or manually scanned external
mounts:

```json
{
    "Mounts": [
        {
            "VirtualRoot": "/Plugins/PCG/",
            "Owner": "Extension",
            "Root": "Plugins/PCG",
            "ContentPath": "Content",
            "AutoScan": true,
            "ContentWritable": false,
            "Dependencies": ["/Engine/"]
        },
        {
            "VirtualRoot": "/Libraries/StudioArt/",
            "Owner": "ExternalSources",
            "Root": "Libraries/StudioArt",
            "ContentPath": ".",
            "AutoScan": false,
            "ContentWritable": false,
            "Dependencies": ["/Engine/"]
        }
    ]
}
```

Every entry requires exactly `VirtualRoot`, `Owner`, `Root`, `ContentPath`,
`AutoScan`, `ContentWritable`, and `Dependencies`. Only `Extension` and
`ExternalSources` owners are accepted. `Root` is descriptor-relative;
`ContentPath` is relative to that root. Neither may traverse or be absolute,
and custom mounts cannot override `/Engine/` or `/Game/`. `AutoScan` controls
recursive `.dasset` discovery only: a manual-scan mount still admits valid
asset and source identities and direct package loading. The active `/Game/`
mount automatically depends on every additional mount; each additional mount
declares its own outgoing dependencies.

`ContentWritable` is the canonical descriptor key. The runtime loader accepts
legacy `AuthoringWritable` only as an input migration path for unversioned
project descriptors and rejects entries containing both spellings. Schemas,
checked-in descriptors, examples, and generated output use only the canonical
key.

An editor process acquires project edit ownership before workspace mutation and
holds it until engine shutdown. The public API and diagnostics use project-edit
vocabulary. The internal `DurinProjectAuthoring` mutex and lock-file literals
remain unchanged only because they are stable cross-process identity strings;
they are not C++ API vocabulary or descriptor keys.

A declared root may be a directory, junction, or symbolic link. Canonical
containment requires the effective content directory to remain beneath `Root`
and rejects a nested link that escapes it. Effective content directories may
not canonically overlap, although distinct mounts may share an owner root when
their content subdirectories are disjoint. A missing content directory remains
registered as unavailable so packages can load from valid derived
data and report a repairable diagnostic; it never falls back to another
physical directory. Workstation-specific absolute paths do not belong in
committed descriptors.

Modules are the compilation and runtime loading units. They belong to a project, but their dependencies can cross project boundaries.

## Project Game Settings

Engine owns the gameplay projection of `<project>/Configs/Project.yaml` under
one `Game` section:

```yaml
Game:
  DefaultLevel: /Game/Levels/NewLevel
  NativeModule: Sandbox
  GameModeClass: Durin::Sandbox::ADefaultGameMode
  DefaultData: /Game/Gameplay/PlayerPawnDefaults.PlayerPawnDefaults
```

`DGameMapsSettings` exposes the editor startup and game default map selections.
It reads `Editor.StartupMap` and `Game.DefaultLevel` from the existing project
configuration. The Maps page can apply both changes in one atomic update.
`FProjectGameSettingsStore` reads the Game section for standalone startup, PIE,
Cook and editor asset operations. AssetTools reads the active project file
directly for `Game.DefaultLevel`, `Game.DefaultData` and `Editor.StartupMap`.
Fix Up resolves map packages and exact data exports from the active settings,
checks the original file bytes and atomically updates the affected keys.
Alias removal waits for a successful settings reload. An invalid startup
selection retains its diagnostic and survives unrelated edits. Runtime and
Cook use the admitted configuration with its merged layers.
`DefaultLevel` is optional. `NativeModule` and `GameModeClass`
must either both be absent/empty for no project GameMode default or both be non-empty
scalars. Updates to the default level preserve the native pair and unrelated
YAML settings; the obsolete `Editor.DefaultLevel` route is not read as an
alias. `DefaultLevel` names a package, not an exact object path. The package may
contain other top-level asset types but must contain exactly one top-level
`DWorld`; startup and editor activation reject packages with zero or multiple
matching Worlds. Resolution uses the registered object name, which may differ from the package leaf.

Optional `DefaultData` names a top-level `DPrimaryDataAsset` by exact object path.
Gameplay consumes the project-specific data type; Cook retains that package and
its ordinary asset references, using the same project setting. It is not a directory
or additional asset list. The settings reader accepts a scalar before mount setup.
The runtime projection and Cook validate the top-level path after mounts are
available. Cook checks the resolved export and type in the catalog. Default-level updates preserve
this field. After Fix Up, reopening the project reads the repaired paths from
disk. Game Cook reads the admitted project settings.
Only the game keys contribute project roots. See [Cook input ownership](../Runtime/Assets/Build/Cooking.md#coordinator-and-input-ownership).

Game and Editor ensure that `NativeModule` is active during project startup,
after Providers and before EngineReady. A project root already loaded by
Providers needs no further loading. Changing the module requires a restart.
Reloading settings, starting PIE and changing Worlds never load gameplay modules.

`GameModeClass` names a registered, constructible `AGameMode` class by exact
qualified reflection identity. An explicit play override wins over the map
default, which wins over the project default. A failed lookup or an invalid
selected class stops play without trying a lower priority choice.

Most new gameplay or editor work should start as a module, not a new project.

Use `DurinDevTool create module` to create and register one. By default the command
writes runtime, editor, and developer modules beneath `Source/Runtime`,
`Source/Editor`, and `Source/Developer`, respectively. Runtime defaults to a
base root; editor and developer default to the `DurinEditor` root. These are
generator and root-selection conventions rather than architectural
categories: `--path <ProjectRelativePath>` may place a module anywhere inside
its owning project, for example `Source/Game/Combat`,
`Source/Features/Inventory`, or `Source/Tools/WorldTools`.

`ModuleDirs` is the authoritative mapping from module name to project-relative
module root. `BaseModules` and `ExtraModules.<RuntimeVariant>.Modules`, not the physical
directory name, determine where the module is enabled. Within each module root,
ordinary source discovery still uses its recursive `Public/` and `Private/`
trees as the visibility boundary.

Developer is not a third runtime variant and a `Source/Developer` path does
not make a module editor-only by itself. Programs such as Cook explicitly
select the Developer modules they require, while a game root that does not
select them never receives them through directory discovery. For asset
authoring, editor roots select `DerivedDataCache` and the needed
`TextureCompressor`/`MeshBuilder` recipes explicitly; package audit,
canonical-resave, and game roots select none of them.

Creation adds the selected relative directory to `ModuleDirs` and appends the
selected enablement roots without reordering existing entries. Module names and
CMake targets are case-insensitively unique across the workspace; module roots
must not overlap, and dependencies may cross project boundaries but must already
exist. The full command syntax and defaults are documented in
`Documentation/Development/Build/BuildAndRun.md`.

When a separate top-level owner is required, use
`DurinDevTool create project <Name> --path <Path>`. In the current workflow the
path must be a new direct child of the workspace root. The command creates the
project descriptor and CMake entrypoints, `Configs/` and `Content/`, and a
same-named runtime module enabled in `BaseModules`; it also adds the explicit
`Durin.dworkspace` project entry in the same transaction. Workspace
project and initial module names remain case-insensitively unique. External,
installed-engine, and nested project creation remain outside this workflow.

## Runtime Variants

Current runtime variants are `DurinEditor` and `DurinGame`.

Important rule: `DURIN_RUNTIME_VARIANT` is workspace-global. One configure or
build tree selects a single active runtime variant, and all projects in that
tree build against it.

Examples:

- `Win64-Debug-DurinEditor` builds both `Engine` and `Sandbox` in `DurinEditor` mode
- `Win64-Debug-DurinGame` builds both `Engine` and `Sandbox` in `DurinGame` mode

Because runtime variants are workspace-global today, game projects should
continue using shared runtime-variant names such as `DurinEditor` and
`DurinGame` rather than project-specific names.

## Workflow Note

For normal development, open the workspace root rather than a single project subdirectory. Build targets from `Engine` and game projects inside the same workspace.

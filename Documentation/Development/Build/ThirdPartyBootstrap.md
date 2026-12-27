# Third-Party Dependency Preparation

This document covers dependency preparation, shared external layout, and worktree sharing.

## Entry Points

DurinDevTool owns dependency preparation, manifest validation, setup, and
linked-worktree preparation.

Common commands:

```powershell
.\DevTool.bat dependency prepare --all --with-tests
.\DevTool.bat dependency prepare --all --with-development
.\DevTool.bat dependency prepare tracy tracy-tools
.\DevTool.bat dependency prepare glm spdlog --config debug
.\DevTool.bat dependency validate
```

`dependency prepare NAME...` selects explicit dependencies. Names may be
separated by options, and duplicates are prepared once in first-mentioned
order. Use `--all` instead of names for the default set; mixing both or supplying
neither is an error. `--config debug|release|all` selects the build configuration
and defaults to `all`.

On macOS, use the same command surface through the POSIX launcher:

```bash
./DevTool dependency prepare --all --with-tests
./DevTool dependency prepare --all --with-development
./DevTool dependency validate
```

For a fresh clone, use `.\DevTool.bat setup` on Windows or `./DevTool setup` on
macOS. It creates `.venv`, installs
`requirements.txt`, and records the selected toolchain. The first configure or
build prepares the dependencies required by its selected preset through the
same dependency service.

## Worktree Sharing

- `DevTool worktree prepare` links a linked worktree's `Engine/External` and `.venv` to a prepared dependency worktree.
- Dependency preparation is serialized through a lock inside the resolved shared
  `Engine/External` store, so first-time configures in linked worktrees cannot
  publish the same package concurrently.
- The same command links the complete `.agents` directory from that dependency worktree, so machine-local configuration and helper changes are shared immediately.
- Preparation refuses an existing non-empty real directory at any shared path; move or remove it explicitly before retrying.
- On Windows, all four shared directories use directory junctions by default; `.agents/DevTool.user.json` remains a regular file in the source worktree and is reached through that shared directory.
- Preview the operation with `DevTool worktree prepare --dry-run`.
- By default, linked Git worktrees pull those links from the main worktree root.
- Use `--source` when the prepared dependency worktree is not the main worktree root.
- `DevTool setup` initializes only the main checkout and reports an error when invoked from a linked worktree.
- `DevTool worktree add` creates and prepares a linked worktree.
- `DevTool worktree remove` is the required Windows removal path. It refuses the
  main worktree, locked worktrees, and unexpected directory links, then detaches
  the three shared junctions before invoking Git. Direct recursive deletion can
  follow a junction and remove the shared source directory outside the target
  worktree.

Keep `Build/`, `Engine/Intermediate/`, and `Engine/Binaries/` local to each worktree; never junction or share them. Build ownership and IDE rules are documented in `BuildAndRun.md`.

`Templates/DurinDevTool/DevTool.user.json` is the starter template for optional
machine-local build overrides. Repository paths, enabled command groups, and the
Agent Build Profile manifest location belong in the tracked
`Tools/DurinDevTool/DevTool.json` configuration instead.

## Directory Layout

- Direct source: `Engine/External/Source/<Library>`
- Prebuilt packages: `Engine/External/Packages/<Library>`
- Versioned development tools:
  `Engine/External/Packages/<Tool>/<Version>/<Platform>`
- Shared install: `Engine/External/Install/<Platform>/<Config>/<Library>`
- Shared third-party build tree: `Build/ThirdParty/<Platform>-<Config>-<Library>`
- Runtime deployment: `Engine/Binaries/<Platform>/<Config>/ThirdParty/`

`Shipping` main-project builds import shared-install third-party packages from the `Release` install tree.

## Dependency Models

### Prebuilt SDK

Current example: `slang`

- Source location: `Engine/External/Packages/<Library>`
- Build or install behavior: bootstrap downloads or extracts a prepared package
- Runtime implications: consuming modules deploy required runtime DLLs or
  dylibs into `Engine/Binaries/...`

The macOS Slang package is the pinned official arm64 archive. Bootstrap verifies
its SHA-256 digest, required headers/tools/libraries, arm64 identities, and
dylib layout before publishing it. A separate Homebrew Slang installation is
not part of Durin's dependency contract.

### Direct Source

Current examples: `glm`, `bc7enc_rdo`, `bcdec`, `ufbx`, `googletest`, `tracy`

- Source location: `Engine/External/Source/<Library>`
- Build or install behavior: bootstrap clones source for the main project to consume directly
- Runtime implications: no shared install tree is produced

`ufbx` 0.21.2 is a private FBX decoder for AssetForgeBuiltins. Existing
checkouts can run `DevTool dependency prepare ufbx`. The manifest pins the
upstream commit. The editor builds the source as C++ and links it statically.

`bcdec` is a private Core dependency. Existing checkouts can prepare it with
`DevTool dependency prepare bcdec`. Only the DDS decoder includes its header.
When updating the manifest pin, qualify the decoder, refresh the SHA-256
check in Core CMake and verify the MIT notice embedded in the binary.

`bc7enc_rdo` has no release tags, so its manifest pins an exact upstream commit.
Git sources may define exactly one `tag` or `commit`; commit-pinned sources are
fetched shallowly and checked out detached for reproducible bootstrap results.
Preparation updates a clean existing Git source directory when its checked-out
revision differs from the manifest. Local source changes stop the update rather
than being overwritten.

### Tool Package

Current example: `tracy-tools`

- Tool packages contain development executables and are not linkable engine
  dependencies.
- Tracy `v0.14.1` tools are installed beneath
  `Engine/External/Packages/tracy-tools/0.14.1/<Platform>/` on Windows and
  macOS. The macOS package retains its `.app` bundle layout and executable
  permissions.
- A former manual copy beneath `Build/Tools/Tracy-0.13.1/` is obsolete after
  managed preparation. Bootstrap does not search, migrate, or delete that
  disposable build-tree location.
- Archive platform entries may pin a SHA-256 digest. Bootstrap verifies it
  after download and before extraction, and reports the expected and actual
  digests without publishing a package directory on mismatch.
- A tool package may explicitly allow unsupported host platforms. Such a
  package is skipped with a status message while the remaining selected
  dependencies continue.
- The editor profiling status UI reports Tracy platform support, resolved
  paths, required and missing files, preparation state, version, and the
  focused repair command from the manifests.

### Shared Install

Current examples: `spdlog`, `glfw`, `rapidyaml`, `assimp`

- Source location: `Engine/External/Source/<Library>`
- Build or install behavior: bootstrap clones source, configures it, and installs it into the shared install tree
- Runtime implications: the main project imports the installed targets from `Engine/External/Install/...`

## Runtime Library Notes

- Use `Engine/Binaries/<Platform>/<Config>/ThirdParty/` for shared third-party
  runtime DLLs. Preset roles such as Profiling share this directory with the
  matching ordinary CMake configuration.
- If a library is delay-loaded or path-sensitive on Windows, also copy it beside the consuming runtime binary.
- `RenderCore` currently depends on Slang DLL deployment, and those DLLs may need to exist in both the shared third-party directory and the active runtime directory.
- On macOS, shared libraries retain `@rpath` install names. RenderCore deploys
  `libslang.dylib` beside the active runtime closure, and configured development
  rpaths must resolve it without a shell-only loader override.

## Manifest Model

Third-party manifests live under
`Tools/DurinDevTool/durin_dev_tool/bootstrap/thirdparty/*.json` and declare:

- library identity
- dependency kind
- source acquisition details
- source directory
- wrapper CMake directory when needed
- required-file checks
- per-config install validation for shared-install packages
- optional `test_only` and `development_only` selection flags
- optional archive-platform `sha256` integrity pins
- optional `allow_unsupported_platform` behavior for host-specific tools
- optional tool `version` and `repair_command` status metadata

Before preparing selected dependencies, bootstrap validates required archive
platform entries as one set. If a host lacks required metadata, the diagnostic
enumerates every missing `source.platforms.<Platform>` and prebuilt-SDK
`required_files_by_platform.<Platform>` entry before any acquisition starts.
Such entries must not be added until the native archive URL, hash,
architecture, install names, and runtime behavior have been verified.

## Notes

- `--all` skips test-only dependencies unless `--with-tests` is supplied.
- `--all` skips development-only dependencies unless `--with-development` is
  supplied. Explicit `dependency prepare <name>` selection remains available.
- `DevTool setup` does not acquire repository-managed third-party dependencies.
  The first configure for a preset prepares ordinary dependencies only for its
  effective Debug or Release configuration and includes test dependencies when
  `BUILD_TESTING` is enabled. Shipping maps to the Release install tree.
- `googletest` is test-only.
- Tracy `v0.14.1` source and matching Windows/macOS host tools are development-only and
  licensed under BSD-3-Clause. Profiling presets prepare only the Tracy client
  source before their first configure. Use
  `DevTool dependency prepare tracy tracy-tools` to prepare or repair the
  client and tools together. Unsupported host platforms are skipped without
  blocking ordinary dependency preparation.
  The upstream binary archive does not include its license file; the prepared
  Tracy source retains `Engine/External/Source/tracy/LICENSE`, and repository
  documentation accompanying the managed download retains the license and
  copyright reference required for binary redistribution.
- Vulkan Memory Allocator is supplied by the Vulkan SDK rather than this
  bootstrap. On macOS, preflight also validates the selected arm64 Vulkan loader
  and MoltenVK libraries. See `BuildAndRun.md` for the host-specific SDK layout
  and the Windows older-SDK fallback.
- Main project configure and build still start from `CMakePresets.json`.

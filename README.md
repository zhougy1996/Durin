# [Durin](https://github.com/zhougy1996/Durin)

Durin is a game engine built with C++, CMake, and Vulkan. Windows x64 is the
fully supported development environment. Apple Silicon (arm64) macOS has a
qualified native setup and Debug Editor build path while broader runtime and
product qualification remains in progress. Use the repository-root
`DevTool.bat` entrypoint on Windows or `DevTool` launcher on macOS for setup,
dependencies, worktrees, builds, tests, running, and cleanup.

## Prerequisites

Both platforms require Git, CMake 3.24 or newer, Python 3.10 or newer with
`venv`, the LunarG Vulkan SDK, network access to the Python Package Index during
setup, and GitHub access when the first build prepares third-party dependencies.

### Windows

- Windows 10 version 1607 or newer, or Windows 11, with Win32 long paths enabled
- Visual Studio 2022 17.14 or newer with MSVC Build Tools 14.44+, the
  **Desktop development with C++** workload, an x64 Windows SDK, and the English
  language pack
- LunarG Vulkan SDK with `Include/vulkan/vulkan.h`,
  `Include/vma/vk_mem_alloc.h`, and `Lib/vulkan-1.lib`

DurinDevTool discovers the Visual Studio environment automatically and normally
uses the Ninja bundled with Visual Studio. A separate Ninja installation is not
usually needed.

### macOS

- Apple Silicon (arm64) Mac with full Xcode selected through `xcode-select`
- Arm64 CMake, Ninja, Python, and Git; Homebrew installations are supported
- LunarG Vulkan SDK with the Vulkan SDK core and MoltenVK components

Source the Vulkan SDK's `setup-env.sh` before the initial setup so
`VULKAN_SDK` points to its `macOS` directory. DurinDevTool validates Xcode,
Apple Clang, the macOS SDK, and the arm64 Vulkan/MoltenVK libraries before
recording the environment. See [Build and Run](Documentation/Development/Build/BuildAndRun.md#macos-prerequisites)
for the qualified tool versions and full SDK layout.

## First-Time Setup

On Windows, run these commands from PowerShell or Command Prompt:

```powershell
git clone https://github.com/zhougy1996/Durin.git Durin
cd Durin
.\DevTool.bat setup
```

On macOS, run:

```bash
git clone https://github.com/zhougy1996/Durin.git Durin
cd Durin
source /path/to/VulkanSDK/setup-env.sh
./DevTool setup
```

Setup checks the prerequisites, confirms the detected CMake and host toolchain,
creates the repository-local `.venv`, and installs the pinned Python packages.
Third-party dependencies are prepared lazily for the selected configuration by
the first configure or build. Setup also creates missing machine-local
configuration from the tracked templates:

- `.agents/DevTool.user.json` for toolchain and build-profile overrides;
- `.vscode/settings.json`, `.vscode/extensions.json`, and a generated
  `.vscode/launch.json` for local editor integration.

Existing local configuration is preserved. Setup is idempotent, so after fixing
a prerequisite or interrupted Python-package installation, rerun the same
command. Scripts and CI can use `setup --non-interactive` after valid settings
are already available or can be detected automatically.

## Build and Run

For the first editor launch, build the complete runtime, then run it on Windows:

```powershell
.\DevTool.bat build all
.\DevTool.bat run
```

On macOS, use the extensionless launcher. Debug remains the default; select
`MacOS-arm64-Release-DurinEditor` explicitly for optimized Editor builds:

```bash
./DevTool status
./DevTool build all
```

Select the Release preset only when optimized behavior or an explicit gate needs
it. After the first complete runtime build, use the smallest target covering the
changed module and affected consumers; include any newly required runtime modules.
See the [routine coverage policy](Documentation/Development/Build/BuildAndRun.md#routine-coverage).

For the current macOS qualification scope and known runtime limitations, see
the detailed [macOS workflow](Documentation/Development/Build/BuildAndRun.md#macos-workflow).

Useful commands below are alternatives, not a validation sequence:

```powershell
.\DevTool.bat presets
.\DevTool.bat status
.\DevTool.bat build LevelEditor
.\DevTool.bat test CoreConcurrencyTests
.\DevTool.bat test list "@viewport"
```

`build` configures automatically when needed and defaults to target `all`.
Native-test targets are excluded from that default; `test` requires an explicit
selection, and `test all` builds and runs all ordinary registered native tests.
Choose coverage by behavior and follow the
[testing workflow](Documentation/Agents/Testing.md) for broad coverage gates.
Cleaning, fresh configuration, rebuilding, and purging are recovery or diagnosed
maintenance actions; an incremental `all` build does not clean existing objects.
Run `.\DevTool.bat --help` or `.\DevTool.bat <command> --help` to discover the
complete command set and options. On macOS, substitute `./DevTool` for
`.\DevTool.bat` in the examples above.

Use `--color never` to disable styling. The default `--color auto` selects plain
output for non-interactive streams and when `NO_COLOR` is set; `--color always`
forces ANSI styling. Complete child-process logs are retained under
`Build/.agent-state/logs/`. Log presentation, output directories, result formats,
and color policy are defined in the
[command output contract](Documentation/Development/Tooling/DurinDevTool.md#command-output-and-logs).

Commands with preview support execute by default; add `--dry-run` to preview
their primary change. The supported commands and incidental-write boundaries
are defined in [preview and execution](Documentation/Development/Tooling/DurinDevTool.md#preview-and-execution).

## Interactive Shell

Run DurinDevTool without arguments, or use `shell`, to keep a preset and
toolchain session open across commands:

```powershell
.\DevTool.bat
.\DevTool.bat shell
```

On macOS, use `./DevTool` or `./DevTool shell`.

Shell commands do not need a leading slash. Use commands such as `presets`,
`preset`, `build`, `rebuild`, `test`, `run`, `status`, `help`, and `exit`:

```text
DurinDevTool> presets
DurinDevTool> preset 3
DurinDevTool> build all
DurinDevTool> run
DurinDevTool> help test
DurinDevTool> exit
```

The selected preset is session-local. Shell commands accept the same named
options as their direct command forms. The interactive shell provides command
history and context-aware Tab completion for commands, subcommands, options,
and fixed option values on Windows and macOS.

## Interrupted Operations

Do not start another build while an earlier CMake, Ninja, compiler, or linker
process may still be running. After a build operation is cancelled or loses its
controlling DurinDevTool process, wait for that process tree to exit and inspect
the affected preset:

```powershell
.\DevTool.bat status
```

Use `./DevTool status` on macOS.

Only run the recovery command reported by `status`. A `recover required` state
uses `.\DevTool.bat recover` to resume the recorded target incrementally. A
`rebuild required` state reports the appropriate rebuild command. Ordinary
compiler, linker, configuration, test, and runtime failures do not require a
rebuild; fix the reported cause and rerun the same command.

## Git Worktrees

After setup succeeds in the main checkout, use DurinDevTool for the complete
linked-worktree lifecycle:

```powershell
.\DevTool.bat worktree add ..\Durin-feature -b feature-branch
.\DevTool.bat worktree prepare ..\Durin-feature
.\DevTool.bat worktree list
.\DevTool.bat worktree remove ..\Durin-feature
```

The same commands are available on macOS through `./DevTool`, using POSIX
paths. To open one terminal tab per worktree, run
`python Tools/OpenWorktrees.py` on Windows or `python3 Tools/OpenWorktrees.py`
on macOS. Add `--dry-run` to preview the layout.

`add` creates and prepares a worktree. `prepare` initializes or repairs an
existing one by linking `.agents`, `.vscode`, `.venv`, and `Engine/External`
from the prepared source worktree. Build and binary directories remain local to
each worktree.

Always use `DevTool worktree remove` for prepared worktrees on Windows. It
validates and detaches the shared NTFS junctions before asking Git to remove the
directory. Direct recursive deletion can follow those junctions into the main
worktree. Use `--dry-run` to preview an operation, and `--force` only when local
changes may be discarded intentionally.

## Documentation

- [Troubleshooting](Documentation/Development/Build/Troubleshooting.md) provides
  symptom-first fixes for common setup, build, worktree, and runtime problems.
- [Build and Run](Documentation/Development/Build/BuildAndRun.md) defines the
  complete development workflow and recovery contract.
- [Third-Party Bootstrap](Documentation/Development/Build/ThirdPartyBootstrap.md)
  covers dependency ownership and preparation.
- [Native Tests](Documentation/Development/Build/NativeTests.md) covers native
  test discovery, filtering, isolation, and lifecycle rules.
- [Documentation index](Documentation/README.md) routes other repository topics.

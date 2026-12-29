# Build And Run

This is the complete operational guide for configuring, building, testing, and
debugging Durin locally. Agents performing routine task validation should first
use the short [Agent Build And Run Workflow](../../Agents/BuildAndRun.md). For
symptom-first fixes to common environment and command failures, see
[Troubleshooting Setup, Builds, And Runs](Troubleshooting.md).

## Setup

Install the prerequisites for the host, then run the host launcher once in the
main checkout: `.\DevTool.bat setup` on Windows or `./DevTool setup` on macOS.
Create linked worktrees with `DevTool worktree add`, or initialize an existing
linked worktree with `DevTool worktree prepare`.

### Windows prerequisites

- Python 3.10 or newer, including `venv`.
- Windows 10 version 1607 or newer with **Enable Win32 long paths** enabled under
  `Computer Configuration > Administrative Templates > System > Filesystem`.
  This policy sets
  `HKLM\SYSTEM\CurrentControlSet\Control\FileSystem\LongPathsEnabled` to
  `REG_DWORD 1`; restart Windows after changing it. Setup and DurinDevTool report a
  missing policy but never change machine state.
- Visual Studio 2022 or newer with the **Desktop development with C++** workload, x64 MSVC tools, a Windows SDK, and the English language pack.
- MSVC Build Tools 14.44 or newer (Visual Studio 2022 17.14). Durin builds in C++23 mode; CMake selects the compiler's corresponding standard flag. Standard-library features used by Durin include `std::format_string`, `std::format`, and `std::source_location`.
- Git and CMake 3.24 or newer. Windows setup or the first build operation
  installs [Ninja 1.13.2](https://github.com/ninja-build/ninja/releases/tag/v1.13.2)
  in `%USERPROFILE%\AppData\Local\Durin\Tools\Ninja\1.13.2`. Worktrees share this verified
  per-user cache. A missing or damaged executable requires access to GitHub.
  Setup checks stay read-only. DevTool selects the executable explicitly
  without changing the system PATH or Visual Studio.
  If a preset still caches another Ninja, wait for that checkout to be idle,
  then run `.\DevTool.bat configure --fresh --preset <preset>` there. Reapply
  any custom cache definitions. This can trigger recompilation.
- The LunarG Vulkan SDK. `VULKAN_SDK` must name an installation containing `Include/vulkan/vulkan.h`, `Include/vma/vk_mem_alloc.h`, and `Lib/vulkan-1.lib`. Current SDK releases include VMA. For an older SDK, either update it or download `vk_mem_alloc.h` from VulkanMemoryAllocator and place it under that SDK's `Include/vma` directory; Durin does not bootstrap a second VMA copy.

### macOS prerequisites

The current M1 qualification baseline is Apple Silicon arm64 with macOS 26.6.1,
Xcode 26.6, Apple Clang 21, CMake 4.4.2, Ninja 1.13.2, Python 3.12, Git 2.55,
and LunarG Vulkan SDK 1.4.357. These are the qualified candidate versions, not
yet a declared minimum-version support matrix.

- Install full Xcode and select it with `xcode-select`; Command Line Tools alone
  are not the qualified compiler/SDK environment.
- Install arm64 CMake, Ninja, Python 3.10 or newer with `venv`, and Git. Homebrew
  is acceptable, but DevTool does not install packages or edit shell startup
  files.
- Install the LunarG Vulkan SDK with its Vulkan SDK core and
  KosmicKrisp/MoltenVK components. `VULKAN_SDK` must name the SDK's `macOS`
  directory and contain Vulkan headers, VMA, an arm64 Vulkan loader, and arm64
  MoltenVK libraries. Source the SDK's `setup-env.sh` before setup, or record
  that script as the optional machine-local environment override.
- Do not install Slang separately for Durin. The first configure or build
  downloads and validates the pinned official macOS arm64 Slang package in
  `Engine/External/Packages`.

Durin's macOS setup preflight validates native arm64 execution, selected Xcode,
Apple Clang and SDK discovery, CMake, Ninja, Python, Git, and the Vulkan SDK
layout before mutating repository state. It inherits the caller environment by
default and never installs Homebrew packages, changes `xcode-select`, or edits
shell profiles.

In a normal checkout, `DevTool setup` runs a non-mutating prerequisite check,
then creates `.agents/DevTool.user.json` from
`Templates/DurinDevTool/DevTool.user.json` when the
local file is missing. It also copies missing VS Code `settings.json` and
`extensions.json` files from `Templates/VSCode` into the ignored local
`.vscode` directory. When `launch.json` is missing, Setup generates one entry
for every preset registered to the selected Agent Build Profile, deriving each
runtime executable from the resolved CMake preset. Existing local configuration
files are never replaced; only the confirmed toolchain fields may be updated.
If preflight reports a tool that automatic detection cannot find, edit the
configuration and rerun `DevTool setup`.
Preflight reports all detected prerequisite problems together so an old
toolchain, incomplete Vulkan SDK, or missing command does not first appear
halfway through bootstrap or during the main build. DurinDevTool separately
validates the Visual Studio English language pack when it first initializes
MSVC. Setup
initializes only the main checkout; a linked worktree exits with an error
directing the caller to `DevTool worktree prepare`.
Local toolchain configuration is the primary setup interface for people and AI
assistants. Follow [DevTool setup configuration](../Tooling/DevToolSetup.md) to
edit `.agents/DevTool.user.json` and initialize the main checkout directly with
`DevTool setup --non-interactive`. Use `DevTool setup --check` as an optional
inspection without initialization; both commands share the same preparation stage.
Windows setup automatically uses a single validated candidate for each missing
component; only multiple usable candidates require a numbered choice in a
terminal. Failed components retain text-path fallback and independent retries.
Non-interactive ambiguity or invalid explicit configuration fails with the field
to edit. No file browsing windows are opened.
On macOS, setup automatically selects the `macos-xcode-arm64` profile and normally
persists an inherited environment; `toolchain.environmentScript` is needed only
for a repeatable local SDK script override.
Because Setup must install DurinDevTool's Python packages, its terminal styling
uses a standard-library-only fallback until the prepared environment is ready.
`setup --color never` and `NO_COLOR` disable that styling as usual.

In a normal checkout, `DevTool setup` creates `.venv` and installs the pinned
Python dependencies from `requirements.txt`. DHT reads source directly and
requires no LLVM installation. Setup then installs the pinned Tracy
profiler and capture tool package on supported platforms (currently Windows).
Existing matching tools are reused; unsupported platforms report a skip. Use
`DevTool setup --non-interactive --skip-development-tools` for CI or build-only
environments that do not need these tools. Downloads use the same verified,
locked shared dependency store as explicit dependency preparation, so linked
worktrees reuse the main checkout's installation.

Setup does not download or compile engine third-party libraries. The first
command that must configure a CMake tree prepares the ordinary and test
dependencies required by that preset, and builds shared-install packages only
for its effective Debug or Release configuration. Shipping reuses Release
packages. Tracy-enabled builds also prepare the pinned client source;
configure and build never require the profiler or capture tools.

The confirmed Windows Visual Studio environment or validated macOS inherited
environment is passed to every lazy third-party CMake configure and build
subprocess; explicit `DevTool dependency prepare` calls recreate the saved
selection. Both flows are idempotent and can be rerun after an interrupted
download or build. `DevTool worktree prepare` owns linked-worktree
preparation: it links `.agents`, `.vscode`, `Engine/External`, and `.venv` from
the prepared source worktree before running preflight. Preparation refuses a
linked worktree that already has a non-empty local directory at any shared
path; move or remove that directory explicitly before retrying.

Dependency-backed DurinDevTool commands intentionally require `.venv`; they ask
for `DevTool setup` in the main checkout or `DevTool worktree prepare` in a
linked worktree rather than silently using a different system Python.

Machine-specific CMake, build-profile, environment, or job overrides belong in
`.agents/DevTool.user.json`. Normally, leave them empty and let the build driver
select the host profile, environment, and parallelism. Setup's preflight honors
both `cmake.command` and `toolchain.environmentScript`; the third-party
bootstrap also uses `cmake.command`, and `CMAKE_COMMAND` still takes precedence
during Setup. The file uses schema version 1; `null` means no path or profile
override, while `build.parallelJobs: "auto"` selects detected parallelism.
The generated file references
`Tools/DurinDevTool/DevTool.user.schema.json` for editor completion and field
documentation.

Tracked DurinDevTool repository structure lives in
`Tools/DurinDevTool/DevTool.json`. Its paths are repository-relative and are
validated to stay inside the checkout. `DevTool.schema.json` beside it documents
the supported fields. Module and project scaffolding assets live under
`Templates/Scaffolding`; the `paths.scaffoldingTemplates` setting selects that
root so the templates remain repository-owned assets independent of the Python
package layout. Do not place machine-local tool paths in this tracked
configuration.

## macOS Workflow

Use the extensionless root launcher. The qualified native build target is the
Debug Editor preset on Apple Silicon. For initial setup and a first editor launch:

```bash
./DevTool setup
./DevTool status
./DevTool build all
```

For later edits, pass affected modules and consumers together in one command
such as `build Core RHI`. Skip targets already covered by a test build.
Build commands configure automatically; fresh configuration and rebuilding are
reserved for the diagnosed cases in [recovery](#recovery).

`setup` is idempotent. Once `.venv` and `.agents/DevTool.user.json` exist, later
commands use `.venv/bin/python` and the saved `macos-xcode-arm64` profile. If
the local configuration names the Vulkan SDK `setup-env.sh`, DevTool evaluates
it for each dependency/configure/build invocation; otherwise the current shell
must already expose the validated Vulkan environment.

The default `MacOS-arm64-Debug-DurinEditor` preset omits all native tests that
require LaunchServices application hosting. Run
`./DevTool configure -DDURIN_ENABLE_APPLICATION_TESTS=ON` in the main or
other designated validation checkout when those tests are required. This
reuses the ordinary build directory; a later `./DevTool configure` reapplies
the preset's explicit `OFF` value. External-volume checkouts may enable the
option after the one-time interactive macOS permission is approved; unattended
validation should prefer an already authorized checkout.

The same LaunchServices boundary applies to `DevTool run` and normal-window
application smoke tests. Do not run application smoke tests in a Codex
sandbox by default; build the target and report execution as not run. Run one
only when explicitly requested in an already authorized context. A restricted
sandbox may stall before the first tick, where `--exit-after-ticks` cannot help.
A successful smoke run is evidenced by DurinDevTool's zero exit receipt.

macOS launches use Metal. Leave `DURIN_RHI_BACKEND` unset. An explicit
`vulkan` request fails before backend module loading. See the
[startup contract](../../Runtime/Rendering/RHI/RHICapabilitiesAndVulkanStartup.md#startup-presentation-ownership).

The current native baseline qualifies setup, dependency preparation, fresh
configuration, and the complete Debug Editor link closure. The generated
executables and dylibs are arm64, and shared libraries retain `@rpath` install
names. The ordinary Sandbox and Project Browser paths have also passed bounded
startup, rendering, and clean-shutdown smoke tests (historically run with
window display suppressed).

This does not yet declare complete macOS product support. Visible Editor-window
input and close behavior, multi-monitor and multi-viewport interaction, `.app` bundles,
signing, notarization, and distribution remain under qualification. Track the
current boundary in the [macOS Platform Enablement Roadmap](../../Roadmaps/Archive/2026-08/MacOSPlatformEnablement.md).

### macOS editor bundle

After building, use `./DevTool run --project Sandbox/Sandbox.dproject` for a
visible editor, or `./DevTool run` for the usual project selection. DevTool
prepares a development bundle on the first run and prints its absolute path.
For desktop automation, select that path to distinguish windows with the
same project title.

- The bundle lives at `<runtime>/DurinEditor-<key>.app`, where
  `./DevTool path runtime` reports the preset's runtime directory.
- The bundle identifier is `org.durin.editor.<key>`. The key uses the first
  16 hexadecimal digits of SHA-256 over the canonical checkout path. Worktrees
  with identical directory names have distinct identities. Branch changes
  preserve the identity. Moving the checkout changes it.
- DevTool directly runs `Contents/MacOS/DurinEditor` and waits for the process.
  This relative symbolic link follows the current build. The engine resolves
  the original binary for module discovery, settings, logs and crash reports.
  Keep the bundle beside its binary. It depends on this checkout.
- Keep using DevTool for project arguments, relaunch, logs, exit status and
  checkout locking. Close the editor before rebuilding. Different worktrees
  still need separate writable project files for concurrent editing.

If a generated bundle has unexpected contents, move that bundle aside while
the editor is closed and run the same command again. DevTool leaves the
existing runtime and its `Saved` directory in place. Game, tool and native
test launches keep their existing entry points.

## macOS Worktree Terminals

Install iTerm2 in Applications, then run `python3 Tools/OpenWorktrees.py` to open all
registered worktrees in a new iTerm2 window with one tab per worktree. Each tab
uses the default iTerm2 profile, enters its worktree directory, and uses the
directory name as its session title. macOS may request permission for the calling
terminal to control iTerm2; allow it under System Settings > Privacy & Security >
Automation. `python3 Tools/OpenWorktrees.py --dry-run` lists the worktrees without
launching iTerm2. Windows environment setup scripts are not used on macOS.

## Windows Workflow

A checkout has one source/build writer at a time. An Agent may own the current checkout; a separate worktree is needed only for concurrent Agents, branches, or human editing/build workflows. An IDE may observe and debug an Agent-owned checkout, but it must not build it.

Use the DurinDevTool worktree commands to create, prepare, inspect, and remove
linked worktrees:

```powershell
.\DevTool.bat worktree add ..\Durin-feature -b feature-branch
.\DevTool.bat worktree prepare ..\Durin-feature
.\DevTool.bat worktree list
.\DevTool.bat worktree remove ..\Durin-feature
```

`python Tools/OpenWorktrees.py` opens all registered worktrees in a maximized
Windows Terminal window, with one tab per worktree titled with its directory
name. Add `--dry-run` to preview the layout without launching Windows Terminal.

`add` creates and prepares a worktree. `prepare` is idempotent and can initialize
manually created worktrees or repair their shared links; omit its path to target
the current checkout, pass `--source` for a non-default prepared worktree, or
pass `--dry-run` to preview the operation. `remove` is the required deletion
path for prepared Windows worktrees because it validates and detaches the shared
`.agents`, `.vscode`, `.venv`, and `Engine/External` directory junctions before
invoking Git. Do not recursively delete a prepared worktree or call
`git worktree remove` directly: a deletion implementation that follows an NTFS
junction can erase the corresponding directory in the main worktree. Use
`remove --dry-run` to inspect the operation, and pass `--force` only to discard
modified or untracked files. `DevTool worktree` without a leaf command uses the
safe `list` default.

Use the root wrapper for routine builds and tests. These examples are
alternatives, not a sequence; use the smallest sufficient target or selection:

```powershell
.\DevTool.bat build LevelEditor
.\DevTool.bat run
.\DevTool.bat test CoreConcurrencyTests FTaskSchedulerTests.*
.\DevTool.bat presets
.\DevTool.bat status
.\DevTool.bat path build
.\DevTool.bat path bin
.\DevTool.bat open runtime
.\DevTool.bat open configs
.\DevTool.bat open runtime-logs
.\DevTool.bat open logs # DurinDevTool command logs
.\DevTool.bat stop
```

Run the affected Python test files explicitly through pytest, for example:

```powershell
.\.venv\Scripts\python.exe -m pytest Tools\DurinDevTool\tests\test_build_registry.py
```

Expand to the owning suite (`Tools/DurinDevTool/tests` or
`Engine/Source/Programs/DurinHeaderTool/tests`) when shared mechanisms or uncertain
impact require it. Run both suites only for changes affecting both tools or an
explicit gate; unrelated C++ or documentation edits do not require Python tests.

Use `configure` for explicit cache changes or setup diagnosis. Use `--fresh`,
`clean`, `rebuild`, or `purge` only for a diagnosed need, following
[clean and purge guidance](#clean-and-purge) and [recovery](#recovery).
Broad test selection follows the [agent testing workflow](../../Agents/Testing.md).

Commands are case-insensitive for compatibility, but lowercase is canonical.
`build` and executable `test` selections configure automatically when needed,
so an explicit first
`configure` is optional. For build commands, omit `--jobs` to use configured
parallelism; pass `--jobs <count>` only when a local build limit is required.
`test` uses configured build concurrency and accepts `--test-jobs <count>` for
CTest scheduling only; see the [test parameter contract](NativeTests.md#parameter-contract).
Automatic builds share a Ninja jobserver across worktrees. Windows uses a
named semaphore per login session. macOS and Linux use a private FIFO per
user under `/tmp` with Ninja 1.13 or newer. Older or unrecognized system
Ninja versions keep local parallelism. Run `DevTool status` to check the
selected Ninja and available slots.

The first client sets the budget to the logical CPU
count minus two (minimum one, maximum 256). Each build reserves one slot
before starting Ninja. Other slots are available to any active Ninja client.
This includes the build phase of tests. CTest execution remains independent.
An explicit `--jobs`, `DURIN_AGENT_JOBS` or numeric `build.parallelJobs` uses a
separate fixed limit outside the pool.

Waiting for a slot is cancellable and times out after ten minutes. After
one minute DevTool prints a one-time hint. A long wait can also mean all
slots are busy. If builds stall after forced termination, pause new builds
across worktrees, cancel queued builds and let active builds finish. Once
all clients exit, the next build recreates the pool.

From another batch file,
use `call DevTool.bat <arguments>`.

`build` and `rebuild` default to target `all`; native-test executables and their
test-only dependencies are excluded from that default target even when the
selected preset enables `BUILD_TESTING`. `recover` resumes the target recorded
by an interrupted operation. `test all` builds the `DurinNativeTests` aggregate and runs every
ordinary CTest-registered test. The interactive shell accepts the same forms.
An `all` build remains incremental; it does not discard existing objects.
Executable test selections build their targets and dependencies before running,
so a separate equivalent build is unnecessary unless another gate or artifact
requires it. An `all` runtime build and a test build cover different target sets.
`presets`, `status`, `path`, and `open` are also available
directly, so preset discovery, context inspection, path capture, and artifact
directory access do not require entering the interactive shell.

An ordinary `configure` preserves the existing CMake cache. Pass `--fresh` to
discard it explicitly, or repeat `-DNAME=VALUE` to override CMake cache
values for that configuration. DevTool checks the cached build rule version
before invoking Ninja. An unversioned or mismatched graph, or one older than
its cache, gets an ordinary configure first. Increment the root CMake
`DURIN_BUILD_RULES_VERSION` and DevTool's `BUILD_RULES_VERSION` together only
when the previous graph cannot regenerate itself. Ordinary rule edits use
Ninja's incremental regeneration. Rebuilds and recovery from an unusable
cache still use a fresh configuration.

For output modes, command logs, and heartbeats, see
[Command output and logs](../Tooling/DurinDevTool.md#command-output-and-logs).
Use `--log-mode full` for complete streamed diagnostics; `--color never` disables styling.
macOS application-hosted tests use the ordinary `test` commands and require the
[application-test admission workflow](NativeTests.md#application-hosted-tests).

On Windows, the first toolchain-backed command captures and validates the Visual Studio environment. DurinDevTool caches that environment delta under `Build/.agent-state/` so later invocations avoid rerunning `VsDevCmd.bat` and the compiler language probe. The cache refreshes automatically when the setup script, its arguments, or `cl.exe` changes, while caller-provided environment values and `PATH` changes remain live.

The registered Windows build environment defaults to
`Win64-Debug-DurinEditor`. Every registered runtime and profiling preset enables
native-test configuration, while test executables remain excluded from the
default `all` build target. The same preset and build tree therefore support
ordinary runtime builds and on-demand `test` commands. Use the corresponding
Release or Shipping runtime preset when configuration-parity qualification is
required; no separate test preset is needed.

```powershell
.\DevTool.bat build all
.\DevTool.bat run
.\DevTool.bat run --project Sandbox\Sandbox.dproject
```

`run` launches the existing runtime executable selected by the preset, such as
`DurinEditor.exe` or `DurinGame.exe`; it does not build implicitly. When switching projects under DurinDevTool,
the editor hands its next launch arguments back to the tool. The tool starts
the next instance after the current one exits. When the last instance exits, `run` releases the
checkout lock and leaves external applications such as script editors running.

When the selected runtime is `DurinGame` and no project selector is supplied,
DurinDevTool launches `Sandbox\Sandbox.dproject`. DurinGame does not use recent
project history for this development-time default. Pass `--project` explicitly
to launch another project. DurinEditor and direct executable launches retain
their existing project-selection behavior.

Use `--project <descriptor>` to select an existing `.dproject` explicitly. A
relative descriptor is resolved from the workspace root; an absolute path is
also accepted, including projects outside the workspace. DurinDevTool rejects a
missing file or another extension, normalizes the path to an absolute path, and
passes one `--project=<absolute-path>` argument to the launcher. This validation
does not initialize CMake, Visual Studio, or the compiler toolchain.

Pass other runtime arguments after the `--` separator. The typed project
argument is always forwarded before them:

```powershell
.\DevTool.bat run --preset Win64-Debug-DurinGame --project Sandbox\Sandbox.dproject -- --exit-after-ticks=3
```

Launch accepts only its documented option grammar. Unknown options, repeated
flags or scalar options, mixed `--project` spellings, empty values, malformed or
overflowing positive integers, incompatible startup-command modes, and
diagnostic options unavailable in the selected build are rejected before
engine startup. These command-line contract failures print one diagnostic to
stderr and return status `2`; bootstrap/runtime failures return `1`. Only
`--startup-command-arg=<value>` is repeatable. Both `--project=<path>` and
`--project <path>` remain accepted, but a process may supply exactly one of
them.

Do not repeat `--project` or `--project=...` after `--` when the typed
`--project` option is present; DurinDevTool rejects the two project selectors as
ambiguous. Raw project selection after `--` is allowed when the typed option
is absent.

For bounded lifecycle smoke tests, use normal window startup:

```powershell
.\DevTool.bat run --project Sandbox\Sandbox.dproject -- --exit-after-ticks=3
```

`--exit-after-ticks=<positive-count>` counts completed engine ticks after
startup completion and exits through `FEngineLoop::Exit`. Automated runners need an
external wall-clock timeout to bound initialization failures. Smoke tests and
startup commands use the normal visible-window rendering path, including the
editor's default-document and actual primary-scene presentation checks. Without a
scene, automation waits for the current main window's first presentation. Editor
service initialization itself does not wait for presentation.

Launch rejects `--hidden-window`, `--headless`, and dedicated lifecycle/runtime
smoke options. Use the native test registry for qualification targets.
[RHI Headless initialization](../../Runtime/Rendering/RHI/RHICapabilitiesAndVulkanStartup.md#device-and-queue-publication)
remains available for GPU tests without a presentation target.

An interactive `DurinDevTool run` can be stopped with Ctrl+C; DurinDevTool
stops the current runtime instance and its process tree.

## Preset Selection

### Routine Coverage

Do not configure or build every registered preset in every worktree. An
ordinary feature worktree maintains only the selected host profile's default
preset and uses the smallest build target and native-test selection that cover
the change. The current defaults are `Win64-Debug-DurinEditor` on Windows and
`MacOS-arm64-Debug-DurinEditor` on macOS. Editor handoff coverage follows the
risk-based rules in the [agent workflow](../../Agents/BuildAndRun.md); user
visibility alone does not require an `all` build.

Add another preset only when it is registered for the selected host profile and
the changed behavior needs its distinct configuration or runtime graph:

| Change or gate | Additional preset coverage |
| --- | --- |
| A concrete optimization-sensitive or Debug/Release difference in changed behavior, or an explicit merge/release qualification gate | Corresponding Release Editor preset, limited to affected targets unless the gate requires more |
| Game startup, cooked runtime behavior, runtime-only modules, or an Editor/Game dependency boundary | Corresponding Debug or Release Game preset |
| Shipping-only macros, logging removal, packaging behavior, or release qualification | Corresponding Shipping Game preset |
| Profiling integration or instrumentation | Corresponding ordinary Release preset; Shipping when changing exclusion rules |

A Release Editor preset is therefore a periodic or risk-triggered lane, not a
mandatory companion to every Debug Editor build. Identify the concrete
optimization or configuration risk before adding it; concurrency, memory-layout,
or undefined-behavior concerns warrant this lane when the changed behavior needs
verification under optimization, rather than merely because C++ is involved.
Broad runtime and configuration matrices belong in a designated integration or qualification
checkout after the changes under test coexist. Feature worktrees should not
retain non-default build trees merely because the presets are registered.

### Selecting a Non-Default Preset

Select another registered configure preset explicitly when the default profile
is not the intended target:

```powershell
.\DevTool.bat build --preset Win64-Release-DurinEditor <Target>
.\DevTool.bat build --preset Win64-Shipping-DurinGame <Target>
./DevTool build --preset MacOS-arm64-Release-DurinEditor <Target>
```

`CMakePresets.json` remains the configuration source of truth.
`Tools/DurinDevTool/DevTool.json` selects it together with the tracked
`AgentBuildProfiles.json` ownership manifest. The IDE-only
`Win64-Debug-DurinEditor-FastConfigure` preset is excluded from build ownership;
its generated targets reject DHT, compilation, and linking and exist only for
IDE indexing.

## Asset Maintenance

`asset` uses the configured game project and defaults to read-only `check`.
Override the project with `--project <descriptor>`; add `--format json` for automation.

| Command | Purpose |
| --- | --- |
| `asset check` | Report schema, canonicalization, and corruption findings without writes |
| `asset identity-audit` | Write a JSON inventory of objects and hard/soft/redirect references without loading or changing assets |
| `asset resave <scope>...` or `asset resave --all` | Write canonical rewrites; `--dry-run` previews without saving authored assets |

For scope selection, command examples, and safe rewrite procedures, use
[Canonical Resave](../../Editor/Guides/CanonicalResave.md). Compatibility belongs
to [Asset Packages](../../Runtime/Assets/Packages/AssetPackages.md).
The lower-level `DurinAssetTool storage-inventory --project=<project.dproject>`
reports current DAST package and `.dbulk` storage; it does not select a new format.

## DurinDevTool Command Reference

Interactive-shell behavior, repository path discovery, documentation lifecycle
commands, and module/project scaffolding are defined by
[DurinDevTool Command Interface](../Tooling/DurinDevTool.md). Build, run, clean,
recovery, and build-output ownership remain in this document.

## Clean And Purge

`clean` invokes the CMake clean target for the selected preset. It removes outputs known to that generated build graph, but keeps the configured CMake tree and may leave copied runtime files or generated metadata that CMake does not own.

In particular, clean removes CMake-owned DHT exports, generated sources/headers,
and stamps, but preserves each module's versioned phase state under
`<Project>/Intermediate/Build/<Platform>/<RuntimeVariant>/<Module>/DHTState/`. An
unchanged `rebuild all` can therefore reconstruct those outputs from
validated state records without reparsing headers. DHT's INFO summaries report
parsed and rematerialized header counts; an unchanged warm reconstruction should
report zero parses.

`purge` removes the selected preset's configured build and install trees plus its project output and generated-metadata roots:

```powershell
.\DevTool.bat purge --preset Win64-Release-DurinEditor
.\DevTool.bat purge --preset Win64-Release-DurinEditor --yes
```

Inside the interactive shell:

```text
DurinDevTool> purge
DurinDevTool> purge --yes
DurinDevTool> purge --all-presets
```

Purge asks for explicit confirmation unless `--yes` is supplied: enter `PURGE` for the current preset or `PURGE ALL` for the all-presets scope. Use `--all-presets` to remove artifacts for every preset registered to the selected Agent host profile:

```powershell
.\DevTool.bat purge --all-presets
.\DevTool.bat purge --all-presets --yes
```

Preset build trees are isolated, third-party runtime DLLs are shared by
platform/configuration, and DHT metadata is shared by platform/runtime variant.
Purging one preset therefore also invalidates those shared artifacts for other
presets using the same configuration or runtime variant. A subsequent build
regenerates them normally.

Purge only removes registered preset trees under `Build/` and `Install/`,
project `Binaries/<Platform>/<OutputConfig>/` roots, shared
`Binaries/<Platform>/<CMakeConfig>/ThirdParty/` roots, and project
`Intermediate/Build/<Platform>/<RuntimeVariant>/` roots. It also removes legacy
`Binaries/<Platform>/ThirdParty/<CMakeConfig>/` runtime roots left by the former
output layout. It intentionally preserves bootstrapped dependencies such as
`Build/ThirdParty` and `Engine/External`.

Because each `DHTState` directory is inside its registered module's
runtime-variant intermediate directory, purge removes it. The next DHT
generation must therefore take the cold path and reseed phase state. Do not
delete individual state files as a routine recovery action: invalid or
interrupted records fall back to parsing and are atomically replaced by an
ordinary build rerun.

On non-Windows hosts, invoke
`.venv/bin/python Tools/DurinDevTool/durin_dev_tool/__main__.py <arguments>`
directly after preparing an equivalent virtual environment. Windows callers
must use `DevTool.bat`. DurinDevTool enforces `VSLANG=1033`
after Visual Studio environment setup and verifies that MSVC actually emits
English diagnostics. This keeps CMake's `/showIncludes` dependency prefix
stable for both interactive terminals and Agent output pipes. If validation
reports a localized prefix, add the English language pack through Visual Studio
Installer. The next `configure`, `build`, or `test` refreshes any existing
Ninja tree that does not already contain the English dependency prefix.

## IDE Code Model And Debugging

Use Visual Studio Code or CLion only for the code model, editing, and debugging.
Keep DurinDevTool as the checkout's only build owner. The complete setup for both
editors is documented in `Documentation/Development/Tooling/IDECodeModel.md`.

## Recovery

For Agent-driven commands, follow the long-running execution and continuation
rules in the [agent workflow](../../Agents/BuildAndRun.md). A runner yield,
quiet output, or elapsed UI window alone does not mean that DurinDevTool
stopped and must not trigger a second build or recovery-state inspection.

The recovery marker covers only operations that mutate configured or compiled build state. A normal compiler, linker, configuration, or clean failure removes the in-progress marker; fix the reported error and rerun the same command. For `test`, the marker is cleared as soon as its target finishes building, before the test executable starts. Failed assertions, test-process crashes, test timeouts, interrupted tests, and application exits therefore never require a rebuild.

Do not start a second build while an earlier CMake, Ninja, compiler, or linker process tree may still be running. If such a process is cancelled, externally terminated, or loses its controlling DurinDevTool process, wait for the process tree to exit and check `DurinDevTool status`. Only when its recovery state is not `clean`, run the accompanying recovery command. DurinDevTool records a resumable interrupted target as `Recovery state: recover required` and normally reports:

```powershell
.\DevTool.bat recover
```

`recover` reuses the existing CMake/Ninja tree and incrementally builds the recorded target. It does not clean first, so completed object files and unrelated outputs remain available. If configuration is missing or unusable, the normal build path configures it before continuing. The recovery marker is cleared only after the incremental build succeeds; another interruption or an ordinary build failure preserves it so recovery can be retried.

DurinDevTool reports `Recovery state: rebuild required` and `rebuild all` instead when the marker is damaged, from an unsupported older format, or otherwise lacks enough information to resume safely. An explicit `rebuild` remains available as the conservative fallback: rebuilding the recorded target or `all` may clear a valid marker, while an unrelated target may not. Because native-test targets are excluded from `all`, an interrupted test-target build must be resumed with `recover` or rebuilt with its recorded target; `rebuild all` intentionally does not claim to recover that test build.

When the interrupted operation used a non-default preset, run `status --preset <affected-preset>`, then add `--preset <affected-preset>` to its reported recovery command or select that preset in the interactive shell before recovering.

Use the same recovery after an accidental IDE build. IDE outputs share the final binary directory, and their timestamps can make an incremental Agent build incorrectly report that everything is current. The driver also blocks ordinary `build` and the build phase of `test` for the affected preset after a detected build-state interruption until `recover` or `rebuild` succeeds.

DurinDevTool serializes all registered presets with one checkout-level ownership lock because different CMake trees can still share final outputs and generated metadata. Do not mix direct CMake build operations with `DurinDevTool` ownership of the same checkout.

The checkout lock file normally remains on disk after DurinDevTool exits; the OS byte
lock, not the file's presence or its recorded PID, determines ownership. DurinDevTool
overwrites metadata when it acquires an unowned file, without resetting ACLs or
replacing inaccessible lock files. Lock contention reports the owning operation;
other lock I/O failures do not imply ownership. Access-denied errors cannot alone
distinguish file permissions from execution-environment restrictions. First check
sandbox access to the reported lock directory, especially for shared dependency
locks outside the current worktree, and request access before retrying. If access
also fails in an authorized normal shell, inspect file and directory permissions
and ownership. ACL resets and lock deletion are not generic recovery steps.

## Output Layout

- Editor: `Engine/Binaries/Win64/Debug/Runtime/DurinEditor/DurinEditor.exe`
- Runtime launcher and modules: `Engine/Binaries/<Platform>/<Config>/Runtime/<RuntimeVariant>/`
- Immutable runtime configuration template: `Engine/Binaries/<Platform>/<Config>/Runtime/<RuntimeVariant>/Templates/TP_<RuntimeVariant>.yaml`
- Runtime configuration and writable state: `Engine/Binaries/<Platform>/<Config>/Runtime/<RuntimeVariant>/Saved/Configs/`
- Runtime logs: `Engine/Binaries/<Platform>/<Config>/Runtime/<RuntimeVariant>/Saved/Logs/`
- Complete native crash artifacts: `Engine/Binaries/<Platform>/<Config>/Runtime/<RuntimeVariant>/Saved/Crashes/<CrashId>/`
- Pre-initialization fallback crash artifacts: `Engine/Binaries/<Platform>/<Config>/Runtime/<RuntimeVariant>/Crashes/<CrashId>/`
- Third-party runtime DLLs: `Engine/Binaries/<Platform>/<Config>/ThirdParty/`
- Native tests: `Engine/Binaries/<Platform>/<Config>/Tests/<RuntimeVariant>/Bin/`

The launcher target is `DurinLauncher`, while the executable name follows the
active runtime variant. Runtime path discovery assumes the executable remains in
this repository-relative layout. If editor startup reports a missing DLL, check
the active runtime directory and the shared configuration-specific `ThirdParty`
directory. Runtime defaults come from the immutable template. To override a
setting, put only the changed keys in `Saved/Configs/<RuntimeVariant>.yaml`.
Launch leaves missing files absent and preserves existing files. If a previous
version copied the full template, remove unchanged entries to inherit future
defaults and project settings.

## Native crash analysis

For Apple incidents, dSYM retention and exported Game diagnostics, see
[macOS native crash analysis](MacOSCrashAnalysis.md).

After an abnormal exit, `DevTool run` reports the exit status and locates
crash artifacts by runtime variant, process ID and launch interval. It prints
the matching directory, completion state, context and available dump path.
It never starts a debugger. Known Windows exception codes are shown in hex
with their names even when no crash directory was found.

For offline analysis, pass the reported directory or context file to
[CrashTool](../../../Tools/CrashTool/). Run from the checkout root with
Python 3.10 or later.

```powershell
python Tools/CrashTool "<CrashDirectory>" --context-only
python Tools/CrashTool "<CrashDirectory>"
python Tools/CrashTool "<CopiedCrashDirectory>" --symbols "<OriginalRuntimeDirectory>"
```

`--context-only` displays the reason, faulting thread and paths without CDB.
For Windows minidumps the tool looks for `DURIN_CDB_PATH` or the x64 Windows
SDK debugger. It uses the runtime directory above `Saved/Crashes` or `Crashes`
for local symbols. Supply `--symbols` for copied artifacts. CrashTool prints a
bounded excerpt and retains the latest 40 debugger logs in `Build/CrashAnalysis`.
Missing dumps or debuggers leave context details visible and return a nonzero
analysis status. A missing debugger also prints the manual CDB command.

Do not replace adjacent PDBs with a later build. A module-offset-only trace is
not a source-symbolized result. Crash directories are local sensitive data: a
normal minidump can contain stack memory, project paths, identifiers, and
project fragments. Retention keeps 16 complete directories for 30 days and
eligible partial directories for 7 days, and runs only on later healthy startup.

DHT intermediate paths are described in `Documentation/Development/Build/BuildSystem.md` and
`Documentation/Development/Build/RuntimeVariants.md`.
The opt-in Release profiling workflow is documented in
`Documentation/Development/Build/Profiling.md`.

## Related Docs

- `Documentation/Agents/BuildAndRun.md`
- `Documentation/Development/Build/ThirdPartyBootstrap.md`
- `Documentation/Development/Build/NativeTests.md`
- `Documentation/Development/Build/NativeTestAuthoring.md`
- `Documentation/Development/Tooling/IDECodeModel.md`
- `Documentation/Development/Tooling/DurinDevTool.md`
- `Documentation/Development/Build/BuildSystem.md`
- `Documentation/Development/Build/RuntimeVariants.md`
- `Documentation/Development/Build/Profiling.md`
- `Documentation/Runtime/Application/RuntimeLifecycle.md`

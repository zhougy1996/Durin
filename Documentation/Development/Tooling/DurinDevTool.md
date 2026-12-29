# DurinDevTool Command Interface

Summary: Define command output, the interactive shell, repository path discovery, and workspace scaffolding.

Last reviewed: 2026-12-30

For documentation and lifecycle commands, see [DocTool](DocTool.md).

## Command Discovery

`help` groups commands by purpose and includes common examples. Run
`help <command>` or `<command> --help` for the full interface. Command help
separates routine options from advanced toolchain and display overrides.
Bare command groups without a safe default, such as `create` and `dependency`,
show the same help in direct invocations and the shell. `help <command-path>`
supports Tab completion in the shell.

`build [TARGET ...]` and `rebuild [TARGET ...]` pass the selected targets to
one CMake build, defaulting to `all`. Keep `all` and `clean` separate from named
batches. A rebuild cleans and configures once for the entire selection.

Pass application arguments after `run --`. Options before
the separator select DevTool context, and everything after it reaches the
application unchanged. On macOS, `./DevTool run` launches DurinEditor through
its [worktree-specific application bundle](../Build/BuildAndRun.md#macos-editor-bundle)
by default and prints the bundle path.

Options may appear between multiple positional selections, for example
`asset resave /Game/A --dry-run /Game/B`. Values belonging to an option still
follow that option. `run` retains its explicit `--` boundary: application
arguments after it are forwarded unchanged and are not parsed as DevTool options.

Dependency preparation follows the same positional selection style:
`dependency prepare tracy tracy-tools --config debug`, or `dependency prepare
--all`. Configuration values are lowercase (`debug`, `release`, `all`); see
[Third-Party Dependency Preparation](../Build/ThirdPartyBootstrap.md#entry-points).

`mcp sdk-test [--profile PROFILE] [--preset PRESET]` runs the explicit official
Python SDK interoperability gate against a native CPU editor host, separately
from ordinary native-test selections. See [SDK acceptance](../../Editor/Guides/LocalMCP.md#reproduce-sdk-acceptance)
for pinned dependency installation, supported host launchers, and evidence.

## Preview And Execution

Action commands execute by default. Commands with preview support accept
`--dry-run` to skip their primary change.
This rule is identical in direct invocations and the interactive shell.

| Commands | Default action | With `--dry-run` |
| --- | --- | --- |
| `asset resave`, `asset material-template`, `asset material-functions` | Save selected packages, create a template, or initialize missing DefaultMaterial | Inspect and report without saving authored assets |
| `asset material-foundation` | Recreate DefaultMaterial and UVTransform/SampleNormal/SampleORM from current typed recipes at their Engine paths | List the four assets without writing |
| `asset material-rust --project Sandbox/Sandbox.dproject` | Recreate the four-map Sandbox metal sample at its existing path with current attributes and canonical parameter IDs | Report the fixed destination without writing |
| `create module`, `create project` | Create and register the requested item | Validate and show the creation plan |
| `worktree prepare`, `worktree remove` | Prepare links or remove the selected worktree | Show the operation without modifying the worktree |
| `cook` | Publish a Cook generation | Prepare and report without publishing a generation |

Preview is a per-command capability, not a global switch. Commands without that
capability reject `--dry-run`; test discovery uses the read-only `test list`
interface. Read-only discovery commands need no preview flag, and bare `asset`
still selects read-only `check`. `--yes` answers purge confirmation and `--force`
permits discarding worktree changes; neither selects preview or execution.

Preview skips the primary change, not all incidental writes. Native asset and
Cook processes can write diagnostic logs and runtime/cache state; Cook writes
its DDC and logs under the selected output directory even during a dry run.
See the owning command contract for the exact boundary.

## Command output and logs

Output options have separate meanings:

| Option | Purpose and supported commands |
| --- | --- |
| `--log-mode auto\|compact\|progress\|full` | Child-process log presentation for configure, build, clean, recover, rebuild, test, and run |
| `--output-dir PATH` | Cook output directory; independent of stdout format |
| `--format terminal\|json` | Cook and asset check/resave result format |
| `--color auto\|always\|never` | Styled build, setup/dependency, scaffolding, and location output |

Long options must be spelled in full. `test --report [PATH]` selects the XML
report file; it does not select stdout format or log presentation. Commands that
only emit one format, such as `asset identity-audit`, keep that fixed format.

`--color auto` is the default: it enables ANSI styling for terminals unless
`NO_COLOR` is set or `TERM=dumb`. Explicit `always` and `never` override automatic
detection and `NO_COLOR`. Forcing color does not enable progress output on a
redirected stream; log presentation still uses actual terminal detection.
JSON and Markdown result renderers never add ANSI styling.

Output separates resolved context, execution stages, child-process output, and
results. Pass `--color never` to disable ANSI styling:

```powershell
.\DevTool.bat build <Target> --color never
```

Child-process output has four modes, selected with
`--log-mode auto|compact|progress|full`. The default `auto` mode selects progress
output in an interactive terminal and compact output when stdout is redirected
or consumed by an Agent. Progress mode updates routine Ninja `[n/total]` status
in place and hides DHT DEBUG/INFO lines from the terminal while preserving DHT
warnings, other child output, compiler diagnostics, and the complete command
log. Empty child-output records do not finalize an active Ninja progress line.
Use `--log-mode full` when routine DHT diagnostics must also be streamed.
When explicitly requested without an interactive terminal, progress mode falls
back to compact output.
Compact mode keeps stage boundaries, command lines, heartbeats, and final
results, but suppresses routine CMake, Ninja, and successful GoogleTest lines.
It writes the complete raw output under `Build/.agent-state/logs/`, reports the
log path before each child command starts, and prints a bounded diagnostic
excerpt plus the log path when a child fails. The newest 40 command logs are
retained. Use `--log-mode full` to stream every child-output line, or
`--log-mode compact` to suppress routine child output in an interactive terminal:

```powershell
.\DevTool.bat build <Target> --log-mode progress
.\DevTool.bat build <Target> --log-mode compact
.\DevTool.bat test CoreConcurrencyTests --log-mode full
```

Compact native-test runs also enable GoogleTest's brief output mode. Test
failures and the final test summary remain in the captured output and failure
excerpt; application or library messages are always preserved in the full log.
In styled terminal output, GoogleTest and CTest running, passed, skipped, and
failed statuses are colored consistently even when the child process disables
its own terminal colors.
`--color` controls styling independently and does not select an output volume.

Compact mode emits a short heartbeat every 30 seconds while a child command
remains alive. It reports elapsed time and the latest CMake/Ninja status when
available, including Ninja's completed count and action. Logs are flushed as
lines arrive so they can be read during execution. Non-interactive callers need
no extra flags. Use `--color never`
and `--log-mode compact` to request the same display explicitly in a terminal.
Progress and full output modes stream child output without default heartbeats.

## Interactive Shell

Running `DevTool.bat` without arguments, or passing `shell`, starts the
interactive shell. Direct invocation and interactive commands use the same
parser and execution pipeline; the shell adds session-local preset selection,
readable terminal output, history, and completion.

Opening the shell loads repository configuration. The first command that
needs the compiler toolchain resolves it. Later build commands can reuse it.

Run `presets` to list full CMake preset names and their numbers in profile
order. Use `preset` to inspect the current selection and `preset <selector>`
to change it for the rest of the session. A selector can be a full name
(case-insensitive) or a displayed number. In direct commands, `--preset`
selects a preset for one invocation. Prefer full names in scripts.

Tab completes command and `help` paths, options and fixed option values from
the command registry, including forms such as `--log-mode=c`. Enter profile
names, preset selectors and module dependencies manually. Completion reads no
workspace files and stops at `--` so application arguments pass through unchanged.

A bare group with a safe read-only default executes that default; groups without
one show help. `exit` and `quit` leave the shell.
`worktree` defaults to `list` in both direct invocations and the shell.
`asset` defaults to read-only `check`.

Representative commands are alternatives, not a sequence:

```powershell
.\DevTool.bat presets
.\DevTool.bat status
.\DevTool.bat build <Target>
.\DevTool.bat test CoreConcurrencyTests FTaskSchedulerTests.*
.\DevTool.bat test list CoreConcurrencyTests
.\DevTool.bat asset
.\DevTool.bat asset resave /Game/Characters
.\DevTool.bat asset resave /Game/Characters --dry-run
.\DevTool.bat cook --output-dir Saved/Cooked
./DevTool cook --output-dir Saved/Cooked
.\DevTool.bat path runtime
.\DevTool.bat open logs
```

If Ctrl+C is not forwarded by the terminal or wrapper, run `DevTool.bat stop`
from a second process. It stops the active DurinDevTool operation and its CMake/
Ninja child process tree for this checkout; the foreground shell cannot accept
`stop` while waiting for its own operation.

Build, run, clean, recovery, output, and ownership behavior is defined by
[Build and Run](../Build/BuildAndRun.md). Native-test selection and execution
are defined by [Native Test Execution](../Build/NativeTests.md); target
construction is defined by [Native Test Authoring](../Build/NativeTestAuthoring.md).
Use `test list [query]` to inspect targets and `test list "@viewport"` to
preview ordinary targets in one domain.
Asset checking and current-format canonical resave are defined by
[Build and Run](../Build/BuildAndRun.md#asset-maintenance).

## Project Cook

`cook` runs the synchronous offline project Cook through `DurinAssetTool`
without opening an application loop:

```powershell
.\DevTool.bat cook --output-dir Saved/Cooked
.\DevTool.bat cook --output-dir Saved/Cooked --root /Game/Levels/Entry --dry-run
.\DevTool.bat cook --output-dir Saved/Cooked --no-incremental --format json
```

`--project` selects a registered project; omission uses the configured default.
`--root` is repeatable and augments the project's configured default Level.
`--output-dir` resolves relative to the checkout and is passed to the native host as
an absolute path. `--profile` continues to select the host build profile, while
`--target` optionally selects `win64` or `macos`; omission derives it from the
selected host build profile's platform. An unsupported platform requires an
explicit target. Cook uses the `game` runtime profile.

Cook defaults to the host configuration. Select a different Game configuration
with `--configuration`. No product catalog or Game build is required.
`--content-only` explicitly requires a configuration and excludes a receipt.
`--target-receipt <path>` selects the configuration from a completed receipt
and checks target identity before discovery. All paths produce a workspace
that Stage can reuse once matching native products are available.
The host never loads Game DLLs. For example, a Debug host can cook for Release:

```powershell
.\DevTool.bat cook --preset Win64-Debug-DurinEditor --configuration Release --project Sandbox/Sandbox.dproject --output-dir Build/Exports/ReleaseCook
```

`export` dispatches the engine-owned pipeline and takes a fresh invocation output
path. It supports target configuration, auto/reuse Build and Cook policies, optional
Cook input, preview, startup verification and archive. It adds no product-selection
or publication policy in Python; see [Game export](../../Runtime/Application/GameExport.md).
For example:

```powershell
.\DevTool.bat export --project Sandbox/Sandbox.dproject --output-dir Build/Exports/Sandbox/Run1 --configuration Release --verify --archive
```

Sandbox's Game.DefaultData asset references GrayboxPawn; normal Cook follows this
reference and needs no caller-supplied pawn root. `--dry-run` performs
discovery and preparation without opening a store transaction.

To inspect the current inputs against a previous generation, point the query at
that generation's output directory:

```powershell
.\DevTool.bat cook --project Sandbox/Sandbox.dproject --output-dir Saved/Cooked --dry-run --explain-package /Game/Models/GrayboxPawn
```

The query observes one package without adding a root. Its optional JSON
`explanation` records one root-to-package witness, the field or management
edge at each step, an observed exclusion or required-rule conflict, and the
incremental decision. Changed inputs identify added, removed, or modified
kind/name pairs from the prior CookState. A first run has no baseline.
Unreachable packages have no witness; early failures can leave selection or
reuse unevaluated. Request the explanation during the publishing run to capture
the reasons for that generation; a later dry run compares against the new baseline.

Cook reports use JSON schema version 2 and `packages[].serializer` to identify
the package writer; the retired contributor field/report version has no fallback.
Reports distinguish `captured`, `cook-hit` and `omitted` package outcomes.
Editor-only or target-excluded roots are omitted successfully; an all-omitted run
publishes an empty package manifest/state. Mixed result lists are sorted by
package path. Package rows use `status` for their outcome. Failure and cancellation
are run-level outcomes. The report exposes `peakRetainedBytes` for retained memory.
`reusedSourceProjections` counts source packages that skipped Linker decoding
during dependency discovery. A package can reuse that projection and still need
new output when an external dependency or a redirect changes.

Each invocation starts one dedicated Cook process and exits when it finishes.
Save intended edits and finish imports before launch. Keep participating packages,
companions, external files, shader sources, configuration and native build code
stable until the process exits. Unsaved editor objects are excluded. Editing,
synchronizing or checking out inputs during Cook is unsupported; discard those
outputs and rerun from stable inputs. Cook does not prevent or diagnose such edits.

Output must be outside mounted content, shader, source and configuration trees;
existing filesystem aliases are resolved before accepting it. Cook writes DDC
and shader intermediates under `<output>/DerivedDataCache` and logs under
`<output>/Logs`, including dry runs. Reports use stdout. Cook never resaves or
repairs authored packages. These writable destinations must remain outside inputs.

Human output summarizes package counts, validated Cook hits, failures, changed
bytes, and reused bytes. `--format json` validates and emits the version-2 Cook
run schema with packages in canonical virtual-path order. Native failure reports
are preserved even when the child exits nonzero; cancellation returns 130,
ordinary Cook failure returns 1, and success returns 0. The child process uses
the standard heartbeat, interruption, and command-log policy.

## Game Staging

`stage` publishes a complete Win64 Game from an existing Cook generation and
matching completed Game receipt, without implicitly building or cooking:

```powershell
.\DevTool.bat stage --project Sandbox/Sandbox.dproject --cook-dir Saved/Cooked --output-dir Build/StagedGame
```

`--project`, `--cook-dir` and `--output-dir` are required; relative paths resolve
from the checkout. The selected profile/preset locates the existing
`DurinExportTool`; DevTool forwards the CMake-generated backend file and a protocol
v1 request. Cook/Stage share that generated product-set reader; neither infers
Game receipt locations or emits a temporary backend catalog. The engine service owns Cook preflight, receipt-based Game-product selection,
native closure and publication. Build `<Project>GameReceipt` in the selected Game
preset to produce missing/stale receipts; this builds the declared dynamic closure
without a manual list of library targets. `--configuration Debug|Release` selects the Game
configuration (default: host configuration); `--game-preset` supplies an explicit
configured product set when necessary. `--preview` checks configuration and reports planned phases without admitting
Cook/native products or publishing. `--format json` returns the worker's versioned terminal result and
optional content fingerprint (null for preview). No build or Cook is implicit.

Run the generated `RunGame.bat` or `Binaries/Win64/<ProjectName>.exe` directly.
Direct launch resolves `../../Runtime.json`; `--runtime-manifest=<absolute-Runtime.json>`
can select it explicitly. The whole output directory can move together. Startup uses
its frozen runtime/Cook inventories and rejects missing or modified required
files; source directories and development caches are unnecessary. A changed
selection requires recooking before staging, while compatible native build
inventories can be reused. Stage requires a fresh output directory and writes
ExportComplete.json last. Failures retain unmarked partial files; retry uses a
new directory. Existing directories are never replaced.
See [cooked plugin deployment](../../Workspace/Plugins.md#cooked-game-deployment)
for inventory, dependency and configuration ownership.
See [Game deployment](../../Runtime/Application/GameDeployment.md) for direct
worker/backend inputs, stable delivery layout, per-user data/migration arguments,
source Game launch arguments and current migration limits.

## Offline Local Cache Maintenance

Build `DurinCacheTool` with `build DurinCacheTool`, then run an explicit-root command:

```powershell
.\DevTool.bat cache inspect --root Build/ExampleDDC
.\DevTool.bat cache verify --root Build/ExampleDDC --format json
.\DevTool.bat cache clear --root Build/ExampleDDC
```

All three commands refuse roots held by a cache user or another maintenance process.
Inspection may create the persistent ownership file; clear requires that marker and
executes immediately, deleting only `records/` and `values/`. Unknown root siblings
are retained. There is no background cleanup, remote cache configuration, selective
orphan reclaim, or `--dry-run` option. Run inspect before deciding to clear.

Limits are `--max-entries` (default 100000, maximum 1000000), `--max-file-bytes`
(default 256 MiB), `--max-read-bytes` (1 GiB total), and `--max-working-bytes`
(512 MiB retained payload/codec workspace). Counts, byte sizes, verification
failures, unsupported files, and bounded diagnostics use version-1 JSON reports.
A complete, valid report returns 0; corruption/missing/unsupported content, active
ownership, limits, or incomplete operations return nonzero. Native report failures
are retained in JSON output; invalid options/process failures use normal DevTool
errors. Ctrl-C stops the current process; OS locks recover without deleting a lock
file. See [cache storage](../../Runtime/Assets/Build/DerivedDataCacheStorage.md#offline-ownership-and-maintenance)
for containment, clearing order, cancellation, and verification contracts.

## Repository Locations

`path <location>` writes one absolute native path without a label. `path --all
--color never` writes stable tab-separated `name<TAB>path` records. Names are
case-insensitive:

| Location | Resolved directory |
| --- | --- |
| `root` | Current checkout root |
| `build` | Selected preset's CMake binary directory |
| `binaries` or `bin` | Runtime-binaries root |
| `output` | Selected platform/configuration output |
| `runtime` | Selected runtime variant |
| `tests` | Selected runtime variant's native-test binaries |
| `logs` | DurinDevTool command logs |

`path` reports registered locations before they exist. `open` requires an
existing directory and reports the command expected to create it when absent.
Neither command initializes the toolchain or acquires the checkout build lock;
only `open` launches an external process. Arbitrary filesystem paths are not
accepted.

## Create A Module

Create a module with one command. The project descriptor may be relative to the
workspace root or absolute:

```powershell
.\DevTool.bat create module Gameplay --project Sandbox\Sandbox.dproject --deps Core Engine
.\DevTool.bat create module SceneEditor --project Sandbox\Sandbox.dproject --kind editor --deps DurinEd
.\DevTool.bat create module AssetRecipes --project Sandbox\Sandbox.dproject --kind developer --deps Core
```

Without `--path`, runtime modules use `Source/Runtime/<Name>` and `BaseModules`;
editor modules use `Source/Editor/<Name>` and the DurinEditor extra-module set;
developer modules use `Source/Developer/<Name>` and the same default host set.
`--kind` selects scaffolding and default enablement, not a permanent build-system
classification. `--path` may select another nonoverlapping location inside the
owning project.

Use `--enable none`, `--enable base`, or repeated `--enable <RuntimeVariant>` to
replace default enablement. `--deps Core Engine` selects private dependencies;
use `--public-deps`, `--optional-deps`, or `--optional-public-deps` for the other
visibility/optionality combinations. Each accepts multiple names and may be
repeated. Put the module name before these lists; the next option ends a list.
Shared linkage and a self PCH are default; `--link static` and `--pch <Name>`
select alternatives.

Preview without creating files or changing descriptors:

```powershell
.\DevTool.bat create module Gameplay --project Sandbox\Sandbox.dproject --deps Core --dry-run --color never
```

Creation validates names, dependencies, variants, paths, and CMake collisions
before writing. It tracks new paths and backs up the descriptor so failure
restores prior bytes and removes only paths created by that invocation. Module
files come from `Templates/Scaffolding/module`.

## Create A Workspace Project

Create and register a workspace-local project with:

```powershell
.\DevTool.bat create project MyGame --path MyGame
```

The path must be a new direct child of the workspace root. Names are valid C++
identifiers and case-insensitively unique among projects, modules, and CMake
targets. The command creates the project descriptor, CMake setup, `Configs` and
`Content`, a same-named runtime module, and the `Durin.dworkspace` project entry.

Use `--dry-run --color never` to preview. Project-tree creation and the workspace manifest edit
form one transaction: failure restores the manifest byte-for-byte and removes
only paths created by the invocation. Installed-engine projects, external roots,
and nested workspace project paths are not supported. Project files come from
`Templates/Scaffolding/project`; the initial module uses the module templates.

Workspace ownership and descriptor semantics are defined by
[Workspace And Projects](../../Workspace/WorkspaceProjects.md).

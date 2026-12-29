# Logging Simplification Plan

Summary: Remove spdlog from Durin, simplify asynchronous delivery and make editor history optional while preserving actionable failure diagnostics.

Last reviewed: 2026-12-29

Status: Active
Completed:

## Current Status

Stages 1 through 4 are integrated. Stage 5 remains open. The change
removes spdlog and structured categories. [Logging](../Runtime/Core/Logging.md)
owns the delivery, file retention and shutdown contracts. No performance gain
is claimed.

The reviewed branch revisions were `48fe9be48`, `24e886f4d`, `ddc87e575` and
`48e4a37f4e`. The integrated logging change is `532953c9e7`. All six worktrees
reached `ba50c96054`. Core's public and private logging sources were unchanged
from the isolated build. The integrated Debug editor build graph and tracked
sources had no spdlog dependency. Shared source and Win64 Debug and Release
installs were removed. Old generated build trees can regenerate on next use.

Stage 5 used `48e4a37f4e` on Windows with `windows-msvc-x64` and
`Win64-Debug-DurinEditor`. DevTool validated all 15 dependency manifests.
The build-process, cook, crash-diagnostics and three bootstrap pytest files
passed all 138 cases. Both the incremental and isolated build graphs were
free of spdlog references in compile commands, Ninja rules, dependency
records and CMake caches. No performance gain is claimed.

The isolated snapshot under `Build/LS5` omitted spdlog source and installs.
DurinLauncher, DurinAssetTool, the four native targets below and the
StaticMeshBuild, DerivedDataTexture and ShaderBuild qualification targets
built successfully there. Qualification binaries were only compiled.

The incremental build succeeded. CoreUtilityTests passed. The other three
targets each had one failure. The task exception, process crash context,
console and asset warning cases passed. The address-wake case passed on
individual rerun. The asset notification and Save All cancellation cases
initially failed. Commit `ba50c96054` changed their synchronization and
assertions. Both AssetPackageTests and EditorHostToolTests passed in the
12:55 Windows CTest run on December 29 before the commit. Post-merge
validation remains separate.

Stage 4 removed structured categories at the user's request. Module is the
source label. Topics are optional message prefixes. Static review covered
Engine, Sandbox, tools, bootstrap manifests and active build documentation.
Exclusive segment creation replaces rename-based rotation. Stage 4 left existing installs and legacy logs alone.

Stage 3 traced TaskRuntime and RHICommandList termination, startup failure,
both Launch crash writers and the offline parser. Reviewed FIFO markers,
drop accounting, session isolation and shutdown against paused-consumer
cases. Engine and Sandbox call sites were checked for synchronous reads.

Stage 2 traced startup config for both Launch variants and DurinAssetTool,
including the shared editor defaults. Only editor Launch opts into history.
MainFrame releases its console during engine exit before logger shutdown.
Static review covered Engine and Sandbox consumers, producer filtering,
history ownership and the new Core and editor test cases.

Stage 1 reviewed Engine, Sandbox and DevTool call sites, checked YAML
conversion boundaries and traced both AssetTool startup paths. DevTool
previously merged diagnostics into its report, including on failure. Captured
tools now write stdout directly to the command log and stream stderr separately.
Ordinary build commands keep merged output. No window policy changed.

The Stage 0 review used `9c3fc2af7`. [Core Contract Cleanup](Archive/2026-12/CoreContractCleanup.md) Stage 2
provides the current queue and record interface. This plan owns subsequent
logging changes and supersedes its earlier delivery assumptions as implemented.
Coordinate overlapping edits to Core tests and headers with that plan.

## Goal

Keep one bounded queue, one dispatch thread, two fixed outputs and optional
owned history. Remove per-error completion waits, redundant filtering, false
durability claims and the external logging dependency. Keep the ordinary
logging macros, source module, thread and file provenance,
session ordering, bounded memory policies and explicit shutdown drain.

Break source APIs, config and diagnostic schemas where required. Migrate
all producers, readers, tests, scripts and documentation with each change.
Delete superseded paths in the same commit. No forwarding APIs, legacy keys,
alternate backend switch, dual output formats or new logging dependency.
Do not introduce a sink registry, generic event bus, second writer thread,
custom formatter language or parallel logging framework.

## Decision and reference

Durin already owns record construction, ordering, overload policy, history,
crash publication and lifecycle. Before Stage 4, only Core's
`Private/Logging/Logger.cpp` used spdlog for terminal presentation and
rotating file output. Those policies now live in Core.
The tradeoff is owning file errors, platform text handling and rotation.
Stage 5 tracks execution of output and retention fixtures.
No throughput improvement is assumed.

The local UE 5.8 review used these paths under `Engine/Source/Runtime/Core`.

| Reference | Decision for Durin |
| --- | --- |
| `Public/Logging/LogMacros.h` and `Private/Logging/LogMacros.cpp` | Keep compile-time suppression and separate emergency reporting from ordinary verbosity. Preserve caller-owned termination. |
| `Private/Misc/OutputDeviceRedirector.cpp`, especially `SerializeRecord`, `EnableBacklog` and `Panic` | Make history opt-in and keep failure reporting independent of ordinary queue progress. Durin has fixed outputs and needs no dynamic redirector. |
| `Private/Misc/OutputDeviceFile.cpp` and `Public/Misc/OutputDeviceFile.h` | Separate buffered writes from explicit flush. UE can force a flush per line. Durin will use its existing dispatcher for periodic and requested flushes. |

## Execution and evidence

Before each shared change search the source and test roots of every project
in [Durin.dworkspace](../../Durin.dworkspace), including Engine and Sandbox.
Check macros, shipping builds, tool output parsers, generated build inputs,
platform branches and subprocess tests. Core owns logging and portable output
policy. MainFrame owns presentation, Launch owns process and crash integration,
and programs select their output policy at startup.

Update [Logging](../Runtime/Core/Logging.md), public comments and each affected
consumer contract as behavior lands. Follow [Code Quality](../Development/Standards/CodeQuality.md#test-observable-behavior),
[Testing](../Agents/Testing.md), [Build and Run](../Agents/BuildAndRun.md)
and [documentation validation](../Agents/Documentation.md#validate-changes).
Use incremental owner and affected consumer targets, batching compatible
selections. Reuse applicable evidence. No routine all-target build or test.
Record revision, preset, environment, selections, results and open gates here.
Keep isolated build outputs and raw measurements under Build or in CI.

## Implementation Stages

### Stage 0: Establish ownership and removal scope

- [x] Trace the current output paths, queue, history, crash readers, startup
  failure, fatal callers and asset tool output policy. Compare the UE mechanisms
  above and select the fixed-output design.
- [x] Inventory tracked dependency edges. Core privately links a static import.
  The third-party root configures it unconditionally. DevTool supplies its
  manifest and help examples. No separate runtime DLL deployment was found.

### Stage 1: Give each output one filtering policy

Depends on Stage 0. Exit when configuration and filtering have one owner.

- [x] Remove the currently constant-true `ShouldLog` API, redundant atomic
  copies of settings and the public test-only `StringToLogLevel` wrapper.
  Parse actual settings through one implementation. Validate limits once with
  checked conversion from YAML. Keep invalid-value diagnostics and shipping
  macro suppression. Cover skipped macro arguments in a dedicated translation unit.
- [x] Select console and file thresholds at initialization. Apply each once.
  Eliminate `SetConsoleLogLevel` and migrate both DurinAssetTool startup paths,
  including early diagnostics before project config, cook and JSON output.
  Reserve stdout for results and route tool diagnostics to stderr only.
  Avoid loading project config twice.
- [x] Add CoreUtilityTests coverage for levels, aliases, defaults and source
  labels. Stage 4 retired the category-specific assertions. Cover DevTool capture on both exit paths with
  separate diagnostics. Review the stream routing statically.

### Stage 2: Make history an editor choice

Depends on Stage 1. Exit when game and tool sessions pay no history storage
or copy cost by default.

- [x] Make zero history capacity disable retention. Explicitly enable bounded
  history for DurinEditor before MainFrame loads. Update session defaults,
  config files, fixtures and [Runtime Lifecycle](../Runtime/Application/RuntimeLifecycle.md).
  Preserve early editor records. The history consumer sees every accepted
  record regardless of sink thresholds.
- [x] When history is disabled, discard levels with no enabled destination
  before formatting. Keep emergency and pre-initialization stderr paths.
  Keep one source of truth for enabled destinations and ensure concurrent
  logging cannot access destroyed settings or sinks during shutdown.
- [x] Keep bounded owned reads, eviction gaps and cursor continuation. Bind
  MainFrame's cursor to its session lifetime. Remove sequence-regression
  guessing after checking session ownership. Reset the cursor and counters
  on explicit session attachment if a reader survives reinitialization.
  Keep combined command and log presentation in MainFrame.
- [x] Add or review coverage for disabled history, early filtering, owned reads,
  session isolation, concurrent production and console replay. Check game and
  tool startup settings statically. Execution remains open in Stage 5.

### Stage 3: Bound flush work and separate emergency reporting

Depends on Stage 2. Exit when normal producers never wait for sink completion
and ongoing production cannot extend an earlier flush indefinitely.

- [x] Keep FIFO for accepted records and contiguous session sequences. Drop
  Trace and Debug on saturation. Give Info and Warn a bounded admission wait.
  Error waits for capacity while admission is open and returns after enqueue.
  Close wakes blocked producers. Preserve fallback for rejected errors and
  isolate old waiters from new sessions. Remove per-record completion waits.
- [x] Give Fatal a bounded direct stderr diagnostic independent of the queue,
  logger locks and worker progress. Allow best-effort ordinary recording
  without waiting. Audit TaskRuntime, RHICommandList and startup failure before
  removing synchronous behavior. Keep termination at each existing caller.
  Avoid duplicate startup diagnostics. Native crash handlers must never enter
  the logger, flush or join threads.
- [x] Make explicit flush capture a fixed accepted prefix and pending drops
  under admission synchronization. The dispatcher completes output attempts
  and flushes before acknowledging that request. Later arrivals cannot move
  its target. Handle empty queues, simultaneous callers and shutdown. Keep
  actual file and terminal operations outside the queue lock.
- [x] Keep overload counters in the queue. Build a coalesced warning outside
  the admission lock and order it with other records. Ensure pending drops
  remain reportable on recovery, flush and close, including a full queue.
  Move crash-state publication out of the queue while preserving monotonic
  updates at acceptance and processing. Remove `LastDurableLogSequence`, its
  publisher, tests and both Windows and macOS report fields together. Update
  [Native Crash Diagnostics](../Runtime/Core/NativeCrashDiagnostics.md).
  Processed means output attempts finished. Flush makes no power-loss promise.
- [x] Add paused-consumer and producer handoff cases for admission, prefix
  flush, ordered drops, close, restart and drain. Replace synchronous Error
  and durability assertions. Add subprocess coverage for direct Fatal and
  task exception reporting. Execution remains open in Stage 5.

### Stage 4: Replace fixed outputs and remove spdlog

Depends on Stage 3. Land output replacement and dependency removal together.

- [x] Remove the Category field, macros, search branch and dual-label tests.
  Migrate producers to module-only records and optional message prefixes.
- [x] Format each destination with existing Core and standard facilities.
  Write plain UTF-8 to redirected streams. Use existing platform support for
  interactive Unicode consoles and best-effort color where available. Never
  emit terminal escapes into files or captured tool output. Preserve readable
  level, time, module and file provenance. Migrate real parsers
  before changing text layout. Keep fallback non-recursive and independent
  of file output.
- [x] Use a dispatcher-owned buffered file and native filesystem paths.
  Keep the active path accurate across open, rotation and failure. Rotate
  by encoded bytes between records. Allow a single oversized record in an
  empty segment. Bound segments per session and retained sessions. Avoid
  collisions on rapid restart and concurrent processes. Enumerate once,
  group only files matching the complete owned naming grammar and protect
  active sessions and unrelated files. Do not follow links for cleanup.
- [x] Handle short writes, failed flush, open, rotation and disk failures
  without recursive logging or stranded waiters. Preserve the staged startup
  failure policy and ordinary fallback. Drain, flush and close before shutdown
  returns. Cover Unicode paths, redirected output, rotation, retention,
  unrelated neighbors and failure recovery with deterministic fixtures.
- [x] Remove all spdlog includes, mappings and link edges from Core. Remove
  the unconditional subdirectory from `Engine/CMake/ThirdParty/CMakeLists.txt`,
  its `spdlog/CMakeLists.txt`, the DevTool `bootstrap/thirdparty/spdlog.json`
  manifest, stale `Engine/Source/ThirdParty/.gitignore` entry and examples in
  `bootstrap_specs.py` and [Third Party Bootstrap](../Development/Build/ThirdPartyBootstrap.md).
  Check transitive headers, compile definitions, link inputs, package notices
  and dependency inventories. Leave unrelated user caches and installs intact.
- [x] Review dependency references and output fixtures statically. Move the
  isolated build and execution checks to Stage 5.

### Stage 5: Verify the final dependency and behavior boundaries

Depends on Stage 4. Close only with evidence for final relevant inputs.

- [x] Run CoreUtilityTests and DevTool process and cook tests.
- [ ] Exercise real DurinAssetTool JSON success and report-producing failure with diagnostics
  enabled, including cook. Verify stdout parses as one result on each path.
- [x] Run CoreUtilityTests for disabled history,
  filtering, bounded reads, retained batches after shutdown, session isolation
  and concurrent production. Exercise console startup replay, gap reporting,
  search and copy in EditorHostToolTests and the asset loading warning test.
- [ ] Check game and tool startup settings without a full application suite.
- [x] Run CoreUtilityTests and affected
  CoreConcurrencyTests, including controlled Fatal and task subprocess exits.
- [ ] Verify startup failure diagnostics, Windows and macOS Launch reports and
  offline crash parsing with fixtures without invoking a live crash.
- [x] Run dependency validation and affected DevTool tests.
- [x] Configure and build the selected Windows editor targets without spdlog.
- [ ] Verify Core, Launch, DurinAssetTool and affected editor, qualification and
  asset tests without an installed, vendored or transitive copy. Exercise
  redirected streams, native paths, rotation, retention and failure handling.
- [x] Audit tracked runtime, tests, tooling and active build documentation for
  retired symbols and dependency references. Inspect generated editor compile
  and link inputs for hidden dependencies.
- [ ] Inspect final package output for hidden dependencies.
- [ ] Reuse passing stage coverage. Check Windows and macOS console, file and
  crash-report paths on their hosts or CI. Cover one shipping game selection
  for compiled-out levels and disabled history, and one editor selection for
  retained startup records. Record unavailable host checks as open gates.
- [ ] Compare representative editor bursts and tool output against the baseline
  on the same host if claiming performance gains. Review producer blocking,
  retained memory, output loss and shutdown progress. Validate documentation
  and move any remaining durable decisions to their owning contracts.

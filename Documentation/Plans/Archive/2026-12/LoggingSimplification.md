# Logging Simplification Plan

Summary: Remove spdlog from Durin, simplify asynchronous delivery and make editor history optional while preserving actionable failure diagnostics.

Last reviewed: 2026-12-30

Status: Archived
Completed: 2026-12-30

## Current Status

Stages 0 through 5 are complete. Windows and macOS acceptance passed.
[Logging](../../../Runtime/Core/Logging.md) owns runtime behavior and the
[console guide](../../../Editor/Guides/Console.md) covers editor history.

After integration in `532953c9e7`, `cf62873e5` replaced cursor reads with a
single transfer to MainFrame so Core need not retain a second history. It
also removed capacity waits and explicit flush markers to keep admission
independent of dispatch progress. The Stage 2 and 3 checks below reflect
that decision. Earlier tests of the superseded behavior are excluded.

### macOS acceptance on 2026-12-30

Tested `c1f947219` on macOS 27.0.1 (26A434, arm64) with
`macos-xcode-arm64` and `MacOS-arm64-Debug-DurinEditor`. The Windows
results below still apply to the unchanged Core logging implementation,
Launch crash writers and tool logging policy.

- A temporary pseudo-terminal fixture verified UTF-8 warning output with
  `NO_COLOR=1` and the yellow warning prefix with `NO_COLOR` unset.
- A temporary fixture called Launch's `WriteCrashArtifacts` with a synthetic
  event. The completed report contained the published Unicode `ActiveLogPath`,
  `LastAcceptedLogSequence=7` and `LastProcessedLogSequence=6`. No signal
  was raised and the native fault test stayed disabled.
- After removing both fixtures, CoreUtilityTests (123) and
  MacOSProcessCrashHandlerTests (2) passed again, including redirected
  console output, Unicode paths, rotation, retention and file failures.

### Windows acceptance on 2026-12-29

Tested `6290245a9` with `windows-msvc-x64` and `Win64-Debug-DurinEditor`.
The subsequent export change `68ae55b6e` changes only prerequisite
classification and its contract test. Staging used the updated policy.

- All nine targets passed both in the working checkout and in a fresh
  `Build/LS5` snapshot excluding spdlog source and installs. The selections
  were CoreUtilityTests, CoreConcurrencyTests, AssetPackageTests,
  EditorHostToolTests, WindowsProcessCrashPolicyTests, LaunchProcessBoundaryTests,
  StaticMeshBuildQualificationTests, DerivedDataTextureQualificationTests and
  ShaderBuildQualificationTests. Both builds included DurinLauncher and
  DurinAssetTool. The shared store still contained spdlog and was left intact.
- The Sandbox `check --json` command passed in both trees with the project
  module and plugin inventory built. With the `Win64-Debug-DurinGame`
  SandboxGameReceipt, real Cook published the default project and failed
  with `input-failed` for `/Game/Levels/NoSuchLevelLS5` (exit 0 and 1,
  respectively). Each stdout parsed as one JSON value. Debug diagnostics
  appeared on stderr and neither stream contained escape sequences.
- A child calling `ExitOnStartupFailure` before logger initialization exited
  with status 1, empty stdout and exactly `Fixture initialization failed: no logger`
  plus a newline on stderr. Reviewed both Launch writers against the active
  path and accepted/processed sequences in the synthetic crash contexts.
  Windows policy and offline parser fixtures ran without a live crash.
- DevTool validated 15 manifests. All 139 tests in the build-process, cook,
  crash-diagnostics and three bootstrap pytest files passed.
- Debug Sandbox staging initially rejected ApplicationCore's IMM32 and
  Mona's ICU imports. Regenerating ExportComponent with both named Windows
  prerequisites allowed publication to `Build/LogChecks/Staged`. The 51
  files contained no spdlog names or ASCII/UTF-16LE references. None of
  the declared Windows system libraries were bundled. All 105 GameExport
  pytest cases passed with the final policy.
- The native Windows console buffer received Sandbox check diagnostics
  with stdout captured as JSON. The focused VulkanRHIIntegrationTests case
  `FVulkanValidationTests.DebugMessengerRoutesBoundedMessagesToEngineLog`
  passed on a GeForce RTX 3090.
- `Win64-Shipping-DurinGame` built DurinLauncher. EngineLoop compiled with
  `DURIN_BUILD_SHIPPING=1` and `DURIN_WITH_EDITOR=0`. Launch selects 0
  pending records for Game and 5000 for Editor. DurinAssetTool selects 0.
  CoreUtilityTests verified Shipping Trace and Debug skip their arguments.
  EditorHostToolTests verified startup delivery and overflow reporting.
- Neither editor tree nor either Game tree referenced spdlog in compile
  commands, Ninja rules, dependency records or CMake caches.
- The queue and unread buffer bound record counts. Overload can lose
  ordinary records and evict unread history. A direct stderr write can
  block and shutdown waits for sink attempts. Concurrent shutdown, full
  queue, overflow, failed rotation and retention fixtures passed. No
  performance improvement is claimed, so no timing comparison was run.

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
| `Private/Misc/OutputDeviceFile.cpp` and `Public/Misc/OutputDeviceFile.h` | Separate buffered writes from explicit flush. UE can force a flush per line. Durin uses periodic and shutdown flushing. |

## Execution and evidence

Before each shared change search the source and test roots of every project
in [Durin.dworkspace](../../../../Durin.dworkspace), including Engine and Sandbox.
Check macros, shipping builds, tool output parsers, generated build inputs,
platform branches and subprocess tests. Core owns logging and portable output
policy. MainFrame owns presentation, Launch owns process and crash integration,
and programs select their output policy at startup.

Update [Logging](../../../Runtime/Core/Logging.md), public comments and each affected
consumer contract as behavior lands. Follow [Code Quality](../../../Development/Standards/CodeQuality.md#test-observable-behavior),
[Testing](../../../Agents/Testing.md), [Build and Run](../../../Agents/BuildAndRun.md)
and [documentation validation](../../../Agents/Documentation.md#validate-changes).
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
  config files, fixtures and [Runtime Lifecycle](../../../Runtime/Application/RuntimeLifecycle.md).
  Collect early editor records independently of sink thresholds, subject
  to bounded eviction.
- [x] When history is disabled, discard levels with no enabled destination
  before formatting. Keep emergency and pre-initialization stderr paths.
  Keep one source of truth for enabled destinations and ensure concurrent
  logging cannot access destroyed settings or sinks during shutdown.
- [x] Transfer unread records and their overflow count once per drain.
  Keep combined command and log history in MainFrame. Discard unread
  records on shutdown and leave transferred records with their consumer.
- [x] Cover disabled delivery, filtering, startup records, overflow and
  console remounts. Check game and tool settings in Stage 5.

### Stage 3: Bound flush work and separate emergency reporting

Depends on Stage 2. Exit when admission never waits for queue space or
sink completion and shutdown drains accepted records.

- [x] Keep FIFO and contiguous sequences for accepted records. On saturation
  count drops through Warn and route Error to stderr without a sequence.
- [x] Give Fatal a bounded direct stderr diagnostic independent of the queue,
  logger locks and worker progress. Allow best-effort ordinary recording
  without waiting. Audit TaskRuntime, RHICommandList and startup failure before
  removing synchronous behavior. Keep termination at each existing caller.
  Avoid duplicate startup diagnostics. Native crash handlers must never enter
  the logger, flush or join threads.
- [x] Flush periodically and at shutdown. Report coalesced drops directly
  to stderr outside the admission lock. Remove explicit flush requests.
- [x] Publish accepted and processed sequences for crash diagnostics.
  Remove the durability field from both Launch writers and update
  [Native Crash Diagnostics](../../../Runtime/Core/NativeCrashDiagnostics.md).
- [x] Cover saturation, fallback, concurrent shutdown, direct Fatal and
  task exception reporting.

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
  `bootstrap_specs.py` and [Third Party Bootstrap](../../../Development/Build/ThirdPartyBootstrap.md).
  Check transitive headers, compile definitions, link inputs, package notices
  and dependency inventories. Leave unrelated user caches and installs intact.
- [x] Review dependency references and output fixtures statically. Move the
  isolated build and execution checks to Stage 5.

### Stage 5: Verify the final dependency and behavior boundaries

Depends on Stage 4. Close only with evidence for final relevant inputs.

- [x] Run CoreUtilityTests and DevTool process and cook tests.
- [x] Exercise real DurinAssetTool JSON success and report-producing failure with diagnostics
  enabled, including cook. Verify stdout parses as one result on each path.
- [x] Run CoreUtilityTests for disabled history,
  filtering, bounded drains, transferred batches after shutdown, unread cleanup
  and concurrent production. Exercise console startup replay, gap reporting,
  search and copy in EditorHostToolTests and the asset loading warning test.
- [x] Check game and tool startup settings without a full application suite.
- [x] Run CoreUtilityTests and affected
  CoreConcurrencyTests, including controlled Fatal and task subprocess exits.
- [x] Verify startup failure diagnostics, Windows Launch report fields and
  offline crash parsing with fixtures without invoking a live crash.
- [x] Run dependency validation and affected DevTool tests.
- [x] Configure and build the selected Windows editor targets without spdlog.
- [x] Verify Core, Launch, DurinAssetTool and affected editor, qualification and
  asset tests without an installed, vendored or transitive copy. Exercise
  redirected streams, native paths, rotation, retention and failure handling.
- [x] Audit tracked runtime, tests, tooling and active build documentation for
  retired symbols and dependency references. Inspect generated editor compile
  and link inputs for hidden dependencies.
- [x] Inspect final package output for hidden dependencies.
- [x] Check Windows console, file and crash-report paths. Cover one Shipping
  game selection for compiled-out levels and disabled history, and one
  editor selection for retained startup records.
- [x] Review producer blocking, retained memory, output loss and shutdown
  progress. Compare editor bursts and tool output against a same-host
  baseline only if claiming performance gains. Validate documentation and
  keep durable decisions in their owning contracts.
- [x] On macOS or macOS CI, check native console and file output and verify
  Launch crash-report fields with fixtures without a live crash. Record
  the host, revision, preset and results before completing the plan.

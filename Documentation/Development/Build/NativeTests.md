# Native Test Execution

Summary: Define native-test discovery, target selection, execution granularity, reports, and failure diagnosis.

Last reviewed: 2026-12-17

Routine validation decisions belong to [Agent Testing Workflow](../../Agents/Testing.md).
Target registration, classification, deployment, and resource-lock declarations
belong to [Native Test Authoring](NativeTestAuthoring.md). Hardware, timing, and
memory measurement policy belongs to [Native Test Qualification](NativeTestQualification.md).
Read only the section needed for the current execution or diagnosis.

## Discover and Select

Use `test list` for read-only discovery against the configured preset.
Refresh configuration after registration changes. A text query searches
target names and metadata. An exact name, `@domain` or `all` lists the native
targets for that selection. `list private-sources` shows production-private
source ownership. Listing does not build, enumerate cases or start a host.

```powershell
.\DevTool.bat test list
.\DevTool.bat test list material
.\DevTool.bat test list "@viewport"
```

| Selection | Coverage |
| --- | --- |
| `<Target> [GoogleTestFilter]` | One registered target, optionally filtered |
| `<TargetA> <TargetB> ...` | Build distinct named targets together and schedule them in one CTest run |
| `@viewport` | All ordinary targets in that domain |
| `all` | Build `DurinNativeTests` and run ordinary CTest registrations |

Use a single lowercase domain. Unknown or empty selections fail. To narrow
coverage by backend or kind, find matching names with `list` and pass the
desired names together. Only an exact name admits characterization or
qualification. Check hardware and host requirements before execution.
The isolation characterization probe also needs its paired control directory
and concurrent cases. Use the `NativeTestIsolationProbeCharacterization`
build target to supply that fixture.
Classification meanings are in [Target Classification](NativeTestAuthoring.md#target-classification).
Full startup regression selection follows the
[startup validation policy](../../Agents/Testing.md#full-application-startup);
explicit characterization admission does not imply running every startup case.
Native-test executables and GoogleTest are excluded from CMake's default `all`
build target even when `BUILD_TESTING` is enabled.

## Parameter Contract

For each run, DevTool holds the checkout lock while it prepares the build tree,
resolves the selection once, builds the selected targets and invokes CTest.
An existing Ninja tree refreshes its build graph before DevTool reads the
registry. A new tree is configured first. CTest runs every selection, including
one named target with a positional GoogleTest filter.
CMake declarations own `RESOURCE_LOCKS`, `PROCESSORS`, and per-registration
`TIMEOUT`; these are not additional DevTool CLI flags. DevTool does not pass
arbitrary CTest arguments through to the scheduler.

| Parameter | Scope and meaning |
| --- | --- |
| `<selection>` | One or more exact target names, one `@domain` or `all` |
| `[GoogleTestFilter]` | One named target only |
| `--isolate` | One process per case for an ordinary named target |
| `--test-jobs N` | CTest scheduling slots, 1–256; independent of isolation and build concurrency |
| `--report [PATH]` | Write CTest JUnit XML for the selected registrations |
| `--timeout SECONDS` | Execution timeout policy described below; does not limit the build |

Discovery rejects execution options such as reports, isolation, scheduling and timeouts.

## Execution and Reports

```powershell
.\DevTool.bat test CoreUtilityTests FJsonDocumentTests.ParseObjectFromString
.\DevTool.bat test CoreUtilityTests CoreFileSystemTests --test-jobs 2 --report
.\DevTool.bat test CoreUtilityTests --isolate --test-jobs 4 --report
.\DevTool.bat test "@viewport" --report
.\DevTool.bat test LaunchStartupCharacterizationTests FLaunchStartupCharacterizationTests.AutomatedLaunchPreservesInteractiveHistory
```

| Execution | Process and scheduling contract |
| --- | --- |
| Ordinary target | CTest starts one process that runs cases sequentially |
| Application-hosted target | CTest preserves the platform launcher |
| Explicit batch | CTest schedules whole targets and individually registered characterization cases. Filters and isolation require a single target. |
| Domain or `all` | CTest schedules whole targets |
| Qualification | CTest runs the named whole-target registration with its resource locks |
| Characterization or `--isolate` | CTest schedules individual cases. Use `--test-jobs 1` for serial execution |

Default build and CTest concurrency use `build.parallelJobs`, or automatic
parallelism when unset. `--test-jobs N` overrides only CTest scheduling slots,
for whole-target and isolated runs alike. It does not change execution granularity
or build concurrency. `test` does
not accept the build command's `--jobs` option. Resource locks remain
authoritative; their scope and declaration rules are in
[Native Test Authoring](NativeTestAuthoring.md#add-a-test-target).
Whole-target execution detects shared-state cleanup failures; isolated execution
can expose missing per-case setup.

A positional GoogleTest filter supports `*`, `?`, colon-separated alternatives,
and exclusions after `-`. Use `--isolate` with an optional filter,
`--test-jobs` and `--report` for diagnostics on an ordinary target.

`--timeout <seconds>` sets the CTest default per registration after the build.
It defaults to 300 seconds. A registered CMake `TIMEOUT` takes precedence.
`--timeout 0` omits the CLI default and leaves registered timeouts in force.
Change the owning declaration for a longer diagnostic run.

`--report` writes `Build/NativeTestResults/<Preset>/<Selection>.xml`.
Explicit batches use `batch-<hash>.xml` derived from the ordered target names.
Use `--report <path>` to override the destination. Reporting preserves the
selected execution granularity.

CTest JUnit records each registration. One whole-target entry can contain
multiple GoogleTest cases, including skipped cases. Use `--isolate` on one
ordinary target for case-level results. Characterization already runs by case.

Check the exit status and process log before reading XML. A crash or
interruption can leave a missing, partial or stale report. For phase costs,
use dedicated profiling or qualification runs. Ordinary runs produce no
separate timing files.

Scheduled/nightly validation owns the ordinary aggregate. Release qualification
adds explicit qualification and its required platform/backend matrix. Local
handoffs follow the risk and result-reuse rules in
[Agent Testing Workflow](../../Agents/Testing.md#select-validation), without
inheriting the scheduled matrix. Preserve resolved target names in the handoff
or CI log.

## Failure Diagnosis

For a failure named `Durin.NativeTestDirect.<Target>`, rerun `<Target>` with a
narrow case filter. Use `--isolate --test-jobs 1`
when process isolation is needed. Failed assertions, crashes, timeouts, or test
interruptions do not require `rebuild`: DevTool clears build recovery state before
test execution. Build failures and lost build-process ownership follow
[Build And Run](BuildAndRun.md).

On Windows, registered test executables reside under
`Engine/Binaries/Win64/Debug/Tests/DurinEditor/Bin/`; CTest state is under
`Build/Win64-Debug-DurinEditor`. Adapt these paths to the selected profile.
Whole-target and isolated runs use the same sandbox harness.
Set `DURIN_TEST_KEEP_WORK=1` for the process to retain successful work.
Failures retain their sandbox automatically. Output and cleanup contracts are in
[Output Layout](NativeTestAuthoring.md#output-layout).
See [Native Crash Diagnostics](../../Runtime/Core/NativeCrashDiagnostics.md)
for crash policy tests and artifact handling.

## Application-Hosted Tests

Application validation is opt-in only when requested by the user, selected plan
gate, or active CI job. The default macOS editor preset sets
`DURIN_ENABLE_APPLICATION_TESTS=OFF`, omitting LaunchServices tests and their Host
and Controller infrastructure from its registry and build graph.

Use `configure -DDURIN_ENABLE_APPLICATION_TESTS=ON` through the host launcher in
the selected checkout, then `test NativeTestApplicationExecutionTests`.
`-DNAME=VALUE` or `--define NAME=VALUE` is repeatable. Ordinary `configure` restores
the preset's explicit `OFF` default. An external-volume checkout requires the
interactive LaunchServices permission already granted; an internal-volume main
checkout is preferred for unattended validation.

On macOS, always use DevTool's target, filter, isolation, report, or
qualification path; direct execution bypasses LaunchServices admission. Inspect
the retained control directory printed on launcher failure. A locked or missing
graphical login session is a bounded failure, not a skip. If the sandbox or session
cannot use LaunchServices, compilation may be checked but report execution as not
run. Do not escape the sandbox, change macOS authorization, relocate artifacts,
or use the product application to satisfy optional coverage.

The internal LaunchServices host keeps binaries and dependencies under the
owning test's output root. Admission, test, crash, timeout, cancellation, and
cleanup failures retain bounded evidence in `Work/ApplicationHost` and print
its path. Do not assemble a bundle or invoke `open` manually; product packaging,
signing, and installation are separate workflows.

## Material Test Selection

Use `test list material` and run the named feature targets for focused regression.
`@material` also includes thumbnail Vulkan integration; shader resource reload
coverage belongs to `RendererResourceReloadVulkanTests`.
CPU material tests and thumbnail resource-lifetime integration do not establish
final material pixel correctness; the former screenshot/pixel comparisons were
removed. For material timing and payload measurements, use
[performance qualification](NativeTestQualification.md#performance-qualification-and-concurrent-agents).

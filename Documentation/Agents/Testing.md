# Agent Testing Workflow

## Select Validation

Choose validation by semantic risk. Low-risk text or mechanical edits need diff
review and compilation when useful; behavior changes need relevant test coverage.
Honor explicit acceptance gates and report validation performed or omitted.
Documentation-only changes need document validation and diff review, without
native builds or tests unless executable behavior or an explicit gate requires them.

Use temporary tests, reproducers, and diagnostics as needed during development.
Remove your temporary changes before handoff. Apply the
[test admission rules](../Development/Standards/CodeQuality.md#test-observable-behavior)
to anything you keep as permanent test coverage or infrastructure.

Choose the smallest selection covering the changed behavior and its consumers.
Use `test list` to inspect a domain before running it.

```powershell
.\DevTool.bat test <Target> [Suite.Case]
.\DevTool.bat test <TargetA> <TargetB> [<TargetC> ...]
.\DevTool.bat test "@<domain>"
```

### Full Application Startup

Full executable startup is integration and lifecycle regression coverage, not a
default routine correctness check. Do not run the entire
`LaunchStartupCharacterizationTests` suite merely because Launch, Engine, Editor,
or startup-test files changed. Select coverage by the behavior changed:

- Use contract and feature tests for local logic and mechanical cleanup.
- When normal startup or shutdown changes, use one relevant bounded startup smoke.
- For project admission, default-Level opening, startup commands, or history
  policy, select the corresponding startup case instead of the whole suite.

Run the whole suite only for an explicit user, plan, or CI gate, or when a broad
lifecycle change cannot be covered reliably by selected cases; state that reason
before running it. Characterization remains excluded from ordinary selections.

## Choose Execution

An ordinary named target runs sequential cases in one
process; use a positional case filter for focused validation. Read
[execution and reports](../Development/Build/NativeTests.md#execution-and-reports)
only when case isolation, scheduling, reports, or timeouts are needed. Parallelism
does not authorize GPU or application-hosted coverage.

When the target name is not already known, query the configured test registry
instead of inferring it from the source tree:

```powershell
.\DevTool.bat test list <query>
.\DevTool.bat test list "@<domain>"
```

- Iterate and diagnose with a named target or case. Batch exact target names
  for the same preset and environment in one invocation. Use a domain when
  its ordinary targets match the desired coverage. Let CTest honor resource
  locks and configured parallelism. Use `--test-jobs N` to adjust scheduling.
  Qualification and characterization require exact target names.
- Reuse passing results for the final code when relevant inputs and environment
  are unchanged and recorded coverage satisfies the task and gates. Record the
  tested revision, selection, configuration, and environment; confirm that later
  changes leave relevant source, fixtures, generated/package inputs, toolchain,
  and runtime settings unchanged. A new commit identifier or documentation-only
  edit does not itself invalidate runtime evidence. Rerun affected coverage when
  relevant inputs change; explicit clean-build, package, backend, hardware, and
  timing conditions still apply to any reused receipt.
- Use `test all` for an explicit gate or when shared
  runtime/test infrastructure changes or other evidence make bounded coverage
  insufficient; state the uncovered risk. A shared-file edit alone is not a
  reason to run every native test; tool-only changes may need focused Python
  tests and a representative native invocation instead.

Application-hosted tests are never implicit validation. Leave
`DURIN_ENABLE_APPLICATION_TESTS` off unless the user, selected plan gate, or
active CI job requires that coverage. When required, first read
[application-host execution](../Development/Build/NativeTests.md#application-hosted-tests).
On macOS, keep routine `ViewportTests` and `EditorShellTests` in the sandbox.
Use `EditorShellDesktopTests` for native menus, monitor transfers and floating
windows under the application-host policy above. If application test
discovery reports `-10827`, follow the
[LaunchServices checks](../Development/Build/NativeTests.md#macos-launchservices-error--10827)
before changing the host bundle or retrying in a desktop session.

Run GPU qualification only for changed GPU behavior or explicit user, plan, or
CI requirements. CPU-only fixture changes may need
compilation of the qualification target, but not GPU execution.
Ordinary GPU integration targets can still appear in ordinary selections;
qualification exclusion does not make the selection CPU-only. Apply the same
coverage reasoning before executing those targets and preserve explicit GPU gates.

If GPU access is unavailable, retain diagnostics, report execution as not run,
and retry only when access changes. Optional coverage cannot block completion or
downstream plans; explicit GPU gates remain outstanding. Keep tests registered
and never convert initialization failures into passes.

Before macOS GPU execution, read
[GPU environment guidance](../Development/Build/NativeTestQualification.md#gpu-qualification-environments).
Before timing qualification, read
[performance qualification](../Development/Build/NativeTestQualification.md#performance-qualification-and-concurrent-agents).
Timing acceptance requires an exclusive quiet GPU lane;
correctness runs may proceed under the ordinary build ownership rules.

Use positional selections; whole-target execution is the default. Test execution
and transitive builds follow [Build And Run](BuildAndRun.md) timeout and recovery
rules. Read-only discovery does not need a long-running execution budget.

## Read Task-Relevant Sections

This workflow is the routine entrypoint. Follow only the link matching the task;
locate the needed heading before reading, rather than loading every test guide.

| Task | Reference section |
| --- | --- |
| Unknown target or selector | [Discover and select](../Development/Build/NativeTests.md#discover-and-select) |
| Flags, case filters, or explicit execution modes | [Parameter contract](../Development/Build/NativeTests.md#parameter-contract) |
| Failure diagnosis | [Failure diagnosis](../Development/Build/NativeTests.md#failure-diagnosis) |
| Generated fixtures or writable test output | [Output layout](../Development/Build/NativeTestAuthoring.md#output-layout) |
| Adding or changing test registration, classification, dependencies, or locks | [Add a test target](../Development/Build/NativeTestAuthoring.md#add-a-test-target) |

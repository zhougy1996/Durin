# Native Rendering Test Simplification Plan

Summary: Simplify C++ rendering test fixtures by sharing stable services, keeping mutable state local and removing redundant lifecycle checks.

Last reviewed: 2026-12-18

Status: Active
Completed:

## Current Status

Planning only. Start with Stage 0. Stage numbers match the P6 items.
Work in the order **0 → 1 → 2 → 7 → 3 → 4 → 5 → 6**. Stages 1, 2 and 7
can share a validation run. Evaluate renderer sharing separately so a failure
can be attributed to the lifetime change.

At `bf2cca285`, the preceding Windows Debug Vulkan integration runs passed
124 cases in both ordinary and shuffled order with 66 device initializations.
The target had 40 suites and 14 explicit environment construction sites.
These are comparison points. They do not establish acceptance for later changes.

## Goal

Keep scheduler, render queue, device and renderer ownership out of ordinary
test bodies. Share each service for the longest scope compatible with its
configuration and isolation requirements. Cases own scenes, resources,
requests, callbacks and changes to globals.

Limit changes to native tests, test support and their authoring guidance.
Preserve production behavior, inline and threaded coverage, window lifetime,
GPU completion, and tests of actual startup, shutdown and failure behavior.
Keep local RAII when a case changes configurations or observes shutdown.
Avoid a fixture registry, ownership negotiation, new configuration matrices
and general cleanup stacks. Reject a migration that only moves a few lines
into an equally specialized abstraction.

Use the [build workflow](../Agents/BuildAndRun.md) and
[test workflow](../Agents/Testing.md) for target selection and result reuse.
For each change to shared state, run affected ordinary targets in one process
per target in normal and shuffled order. Record the seed and verify case
counts, skips and relevant log output. Exercise affected cases individually
when setup might depend on a preceding case. Keep logs under `Build/`.

## Implementation Stages

### Stage 0: Establish ownership and coverage

- [ ] Confirm the baseline revision and identify affected targets, current
  suite filters and callers of shared headers across workspace projects.
  Distinguish ordinary, qualification and platform-specific consumers.
- [ ] Classify cases that require a stopped queue, a cold device, custom
  validation, explicit frame control or an observable renderer shutdown.
  Check whether the CPU scene cases can tolerate a live queue and whether
  renderer caches have a supported reset boundary. Record exceptions here.
- [ ] Capture comparable thread starts and device initializations from the
  affected targets. Use existing evidence where inputs match. Record source
  counts separately from observed runtime counts.

### Stage 1: Remove redundant lifecycle checks

Depends on Stage 0. Keep one owner for each teardown action.

- [ ] Compare `NativeRenderingEnvironment.h` with `ShutdownRenderingThread`
  and `RHIExit`. Remove duplicate checks and pipeline resets only where the
  production path guarantees the same state at the required point. Check
  release callbacks that run before the pipeline reset.
- [ ] Review the extra frame snapshot in `EditorGridVulkanTests`, per-case
  module unload assertions and the sole test-only use of `IsCurrent()`.
  Preserve rejection of a nested device, restoration of host settings and
  the order of render thread join, device exit and window destruction.
- [ ] Verify `RHIInitializationTests`, `VulkanRHIIntegrationTests` and
  `EditorGridVulkanTests` plus affected shared-header consumers. Confirm
  early returns still leave the original owner usable.

### Stage 2: Share CPU rendering threads

Depends on Stage 0. Remove repeated thread creation where cases only need
command admission.

- [ ] Start with `RendererSceneContractTests`. Its target already owns a
  scheduler. Review the 38 local thread scopes in the scene source, seven
  in `MeshPassProcessorTests.cpp` and one in `GPUSceneTests.cpp`.
  Prefer one target owner when compatible, otherwise use suite ownership.
- [ ] Preserve the stopped-queue precondition of
  `ComponentPublicationRequiresCommandAdmission` if retained. Check death
  tests, frame counters and pending commands before widening ownership.
  Apply the same review to material instances and cloud scene contracts.
- [ ] Verify fewer thread starts, completion of work before case-owned data
  expires, no additional device requirement and no order-dependent failures.

### Stage 3: Reduce Vulkan fixture variants

Depends on Stage 1. Keep sharing visible without proliferating suite names.

- [ ] Audit `TVulkanRHITest`, `FVulkanIntegrationTest`,
  `TFreshVulkanRHITest` and viewport fixtures. Collapse single-case types
  that only hide one constructor when a local scope is simpler. Retain
  meaningful validation, queue, window and cold-cache boundaries.
- [ ] Keep multi-mode comparisons together. Preserve existing case filters
  where practical and migrate active callers of renamed suites.
- [ ] Verify `VulkanRHIIntegrationTests` in both orders. Compare suite and
  device counts with Stage 0. Explain any increase and confirm the same
  execution modes and cache assertions still run.

### Stage 4: Share the renderer where safe

Depends on Stages 1 and 3. Establish whether ordinary suites can retain a
renderer for the device lifetime.

- [ ] Pilot one multi-case material rendering suite. Keep scene teardown
  and command completion per case. Check registrations, default materials,
  PSO requests and cached draw state before extending the change.
- [ ] Compare with `EditorGridVulkanTests`. Extend successful sharing to
  compatible mesh, water, import and thumbnail suites. Keep explicit
  renderer shutdown for the component PSO test that observes stale requests.
  Retain lazy renderer creation for device-only cases.
- [ ] Verify representative pixel outputs, cache behavior and shutdown
  assertions under normal, shuffled and repeated execution. Record which
  suites share a renderer. If sharing requires new cache-reset machinery,
  keep case-local ownership for those suites and document the reason.

### Stage 5: Remove redundant frame and synchronization work

Depends on Stage 4. Review synchronization against the chosen lifetimes.

- [ ] Trace each candidate flush to the producer, consumer and last use of
  captured data. Delete waits already covered by an equivalent boundary.
  Distinguish command admission, CPU replay, GPU completion and retirement.
- [ ] Reuse `RunVulkanTestFrame` for compatible single-frame cases.
  Preserve explicit multi-frame tests, inline rendering-thread identity
  and cleanup on failure. Keep GPU drains unless equivalent completion
  and reclamation are demonstrated.
- [ ] Verify frame progression, readbacks, submission ordering and retirement
  in affected targets. Check for assertion failures or unfinished work
  when the next case starts on the same device.

### Stage 6: Simplify thumbnail and editor cleanup

Depends on Stages 4 and 5. Ensure required cleanup survives partial setup.

- [ ] In `ThumbnailVulkanTests`, remove cleanup paths where a global pointer
  check or fatal assertion can bypass ending an opened frame, restoring
  `GEngine` or releasing acquired resources. Restore only acquired state.
- [ ] Audit default materials, preview assets and repeated GC passes.
  Share immutable resources only when unloading, cold generation and
  renderer destruction remain observable. Preserve asset compilation and
  render command completion before their dependencies disappear.
- [ ] Verify thumbnail cold and warm paths, package unloading, preview
  cleanup and editor reopening. Exercise a controlled partial setup failure
  and confirm a subsequent case starts cleanly. Remove temporary fault injection.

### Stage 7: Remove low-value contract tests

Depends on Stage 0. Review candidate deletions alongside Stage 2.

- [ ] Start with `ViewStatisticsDefaultToAnEmptyBoundedSummary` and adjacent
  default-value tests in `RendererSceneContractTests.cpp`. Remove mechanical
  field snapshots and tests specific to deleted fixture internals.
- [ ] Preserve user-visible defaults, safety-sensitive scheduling choices,
  lifetime errors and independent failure paths. For each removed case,
  record the redundant assertion or remaining behavioral coverage.
- [ ] Verify affected targets and reconcile the case-count delta. Do not
  remove a case solely because sharing exposed a failure.

## Final Acceptance

- [ ] Record tested revisions, presets, target results, shuffle seeds,
  count changes and remaining platform gaps in Current Status. Reuse
  applicable results and cover final changes to shared dependencies.
- [ ] Check that ordinary cases need fewer manual lifecycle steps and that
  fixture variants or device starts have not grown without justification.
  Verify no failures were converted to skips.
- [ ] Update [rendering fixture guidance](../Development/Build/NativeTestAuthoring.md#rendering-and-editor-fixtures)
  for lasting changes. Validate documentation and close the plan under the
  [plan lifecycle rules](AGENTS.md).

# RHI Command Payloads Plan

Summary: Record ordinary shader parameters and push constants directly into command-list storage.

Last reviewed: 2026-12-14

Status: Archived
Completed: 2026-12-14

## Current Status

Both stages passed after [command storage P0](RHICommandStorage.md) for
[recording and translation P1](../../../Roadmaps/RHICommandRecordingAndTranslation.md).
On 68ef2ae09 plus RepeatedBindingsOwnArenaSnapshots, Win64-Debug-DurinEditor
reported 6,155 allocation or reallocation calls. A temporary MSVC debug CRT
hook counted non-CRT blocks on the recording thread only around the loop,
after pipeline selection and before submission. This includes debug library
overhead. The case passed with and without the probe.

The same probe on b89dba574 plus the Stage 1 storage change counted 13 calls.
The subsequent recording-state guards add no allocation on this valid path.
The counts apply only to this Debug workload. They do not measure frame time.

With the probe removed, b89dba574 plus the final source and test changes
passed RHICommandListTests (189) and RHIThreadTests (13) on Windows MSVC x64,
Win64-Debug-DurinEditor. Only documentation changed afterward. These targets
exercise the private recording representation, backend storage leases, child
translation and queue accounting. Public APIs and native submission behavior
are unchanged. GPU integration and timing were not run.

## Goal

Copy trivially copyable inputs into the existing stable linear blocks.
Canonicalize a writable parameter span once, then retain each resolved
resource through command destruction. Preserve explicit nulls, repeated slots,
child binding eligibility and the [replay lifetime](../../../Runtime/Rendering/RHI/RHICommandExecution.md#ownership-through-replay).
Charge the stored bytes once for queue admission. Keep prepared batches
independently shareable and upload allocations under their existing owners.

## Implementation Stages

### Stage 0: Measure repeated shader bindings

- [x] Count recording allocations for 1,024 calls with the same two bindings.
  Verify snapshots survive input mutation and block rollover.

### Stage 1: Record variable payloads in linear storage

- [x] After Stage 0, replace temporary and command-owned vectors on ordinary
  bindings and reuse the copy helper for push constants. Demonstrate fewer
  allocations with the same inputs.
- [x] Verify null, duplicate and partial updates, resource release, prepared
  reuse, child translation, payload accounting and threaded replay through
  RHICommandListTests and RHIThreadTests. Follow the repository
  [build](../../../Agents/BuildAndRun.md) and [test](../../../Agents/Testing.md) workflows.

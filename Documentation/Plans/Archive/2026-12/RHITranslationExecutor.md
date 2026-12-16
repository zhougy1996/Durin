# RHI Translation Executor Plan

Summary: Share ordered dispatch, translation chains and finalized work handoff across ordinary lists and pass children.

Last reviewed: 2026-12-15

Status: Archived
Completed: 2026-12-15

## Current Status

Stage 0 completed [P4](../../../Roadmaps/RHICommandRecordingAndTranslation.md)
after [command consumption](RHIExecuteAndDestruct.md).

Windows MSVC x64, Win64-Debug-DurinEditor, ea2031ecc plus the final P4
changes passed the full build and all 19 affected targets (770 cases).
The 195 command-list cases cover ready prefixes, draining, fences, reversed
child completion between two finite primaries, and failure on the second
context acquisition. The mixed test observes one explicit submit in both
inline and threaded modes. Native Metal and frame timing were not measured.
Nonempty Vulkan primary results now allocate a batch and payload vector.
Measure this cost before changing storage or pooling policy in P6.

## Goal

Follow UE 5.8's dispatch, translate, close and ordered handoff in
`Private/RHICommandList.cpp`. Keep finite primaries serial until P5 isolates
Vulkan queue state. Preserve explicit submission, early prefixes, recording
publication, CPU fences, late counts and resource leases.

## Architecture

The [execution contract](../../../Runtime/Rendering/RHI/RHICommandExecution.md#submission-and-completion)
describes the shared scheduler. `DispatchRanges` emits the ready prefix and
each gated suffix. Top-level ranges enter the existing RHI FIFO under one
serial. A parent pass consumes nested ranges on its owner while servicing
only the local queue. This replaces per-child dispatch continuations.

`FTranslateState` executes and closes chains on the owner or via ordered
worker tasks. Children finalize into stable slots consumed by the parent.
Failure joins workers before the owner discards contexts and results.
Finite primaries close individually. A null primary uses the parent encoder.

For P5, `RHIFinalizePrimaryTranslation` transfers an optional sealed batch
to the executor. Only the owner calls `RHIEnqueuePrimaryTranslation`.
Vulkan preserves the other-queue then current-queue order. Primary acquisition,
intermediate flushes, descriptor caches and device queue tracking still touch
shared state. Isolate those before enabling ordinary worker translation.

## Implementation Stages

### Stage 0: Unify translation dispatch and ordered handoff

- [x] Use one executor for ordinary lists, serial children and independent
  children. Remove pass-specific dispatch tasks and preserve local queue progress.
- [x] Separate primary finalization from ordered enqueue without forcing GPU
  submission. Test mixed lists, reversed completion and failure cleanup.
- [x] Run affected tests and build all targets for the shared context ABI
  following the [build](../../../Agents/BuildAndRun.md) and [test](../../../Agents/Testing.md)
  workflows.

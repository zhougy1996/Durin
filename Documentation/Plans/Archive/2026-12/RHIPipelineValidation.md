# RHI Per-Pipeline Validation Plan

Summary: Move split progress, access and UAV decay into independent pipeline states for each backing subresource.

Last reviewed: 2026-12-24

Status: Archived
Completed: 2026-12-24

## Current Status

Completed on Windows from `ab8e23e68` with the changes in this commit.
The six Stage 1 and 2 targets passed on Win64-Debug-DurinEditor with
`DURIN_RHI_VALIDATION=on` and `off` (426 cases per run, no reported skips).
Validation-specific assertions run only when enabled. The new
`WholeForkAndPartialJoinKeepIndependentPipelineRanges` case also passed
alone with validation enabled. Local receipts are in
`Build/PipelineValidation-{on,off}-results.log` and
`Build/PipelineValidationCase.log`. Only documentation changed after testing.

MSVC 14.44 syntax-only probes against the Debug and Release editor headers
confirmed 40 bytes per pipeline, 96 per subresource, 128 per buffer state
and 184/176 per texture state respectively. Compared with the original
layout, fixed storage grows by 32/40 bytes per generation plus 64 per
expanded slot, excluding allocator costs and removed split capacity.
These are layout measurements, not scene memory or timing samples.
Engine and Sandbox sources and tests contain no remaining split list
references. The command protocol, backend barriers and queue scheduler
are unchanged.

## Goal

Follow UE 5.8 `RHIValidationCommon.h` and `RHIValidation.cpp` for independent
pipeline state, replication on Begin and End and delayed texture expansion.
Preserve the [resource contract](../../../Runtime/Rendering/RHI/RHIResourceTransitions.md)
and [queue history](../../../Runtime/Rendering/RHI/RHICommandExecution.md).
Keep Durin's exact split matching, generation capture and atomic batch failure.

### Representation and tradeoffs

Use the declared access as the barrier and publication source. A UAV write
consumes only the executing pipeline's binding permission. During a split
retain the source and destination states, discard intent and original texture
range in the pipeline slot. An independently captured End must match by value.
This rejects a partial End even when every addressed mip has the right target.
An opaque ID alone would require changing capture or retaining another table.
Budget 96 bytes per subresource on Win64 including both fence values, up
from 32. Removing the vector saves 32 bytes per Debug generation and 24
per Release generation before dynamic capacity. Check the actual layout.

For a single source, replicate Begin to the other slot. Each destination
ends independently. A join can begin on one reader while its peer still
awaits the fork. An exclusive End verifies all required slots before
replicating the completed state. Never replicate fence history. Preserve
the remote wait proof and reject an implicit loss of a reader.

## Implementation Stages

### Stage 0: Audit ownership and matching

- [x] Trace `FTracker::SplitTransition`, generation capture, queue replay,
  lifetime preflight, UAV writes and direct test capture across both projects.
- [x] Identify differences from UE. Keep range equality, batch preflight,
  discard rename isolation and strict remote fence comparison.

### Stage 1: Move validation into pipeline states

- [x] Replace shared access and split lists with pipeline state methods.
  Remove range-list queries from bindings, transitions and transient reuse.
- [x] Use the same state operations for buffers and texture ranges. Keep
  whole-resource storage, expand on partial mutation and preserve fence
  maxima when returning to one state. Never fold away another open slot.
- [x] Preflight every entry and overlapping generation before applying a
  batch. Verify fork and join in both directions, wrong ranges, reader
  corruption, publication, UAV decay, alias reuse and failed batch retry
  in RHICommandListTests and RHIResourceTransitionValidationTests.

### Stage 2: Verify integration and document the contract

- [x] Exercise the final inputs with validation on and off in the RHI
  command, state, view and transfer tests, VulkanRHIIntegrationTests and
  RendererRDGAllocatorTests. Cover generation changes, queue ordering and
  alias retirement. Record failures or skips and measure the final layout.
- [x] Update the runtime contract, check for residual list references in
  source and tests, review the diff and validate documentation.

Use the [build](../../../Agents/BuildAndRun.md) and [test](../../../Agents/Testing.md)
workflows. Reuse unchanged passing inputs. This work adds no backend
capability, UAV overlap mode or new pipeline mask.

# RHI Execute and Destruct Plan

Summary: Consume typed command records in one pass and keep exact-once cleanup for interrupted or discarded lists.

Last reviewed: 2026-12-15

Status: Archived
Completed: 2026-12-15

## Current Status

Stage 0 completed [P3.5](../../../Roadmaps/RHICommandRecordingAndTranslation.md)
after [command retirement](RHICommandRetirement.md).

The [execution contract](../../../Runtime/Rendering/RHI/RHICommandExecution.md#ownership-through-replay)
now separates command destruction from block release. The Win64 command
header shrank from 24 to 16 bytes. A compile-time check enforces two pointer
widths. Logical payload statistics exclude the header and alignment padding.

On Windows MSVC x64, Win64-Debug-DurinEditor, 53eeb7594 plus the P3.5
changes passed all 10 affected targets (691 cases) and the full build.
The 193 command-list cases include inline and threaded capture release before
the next command, retained GPU references, discard and failure cleanup.
Native Metal execution, frame time and peak memory were not measured.

## Goal

Follow UE 5.8's intrusive next link and virtual `ExecuteAndDestruct` dispatch.
A typed wrapper contains each existing command or callable. A virtual destructor
supports discard without a second callback pointer per record. Link constructed
records only. Save the next pointer before execution and advance the live suffix
only on success. Preserve linear block lifetime, logical byte counts and P3 leases.

## Implementation Stages

### Stage 0: Execute and destruct typed command records

- [x] Replace the two callbacks and separate destruction walk on successful
  replay. Check the two-pointer header and typed alignment.
- [x] Verify destruction before the next command, exception cleanup, discard,
  parallel translation, payload counts and retained resources.
- [x] Validate affected native tests and build all targets. The inline lambda
  recorder calls changed exported allocation and commit functions across
  module boundaries, including consumers outside the test selection. Follow
  the [build](../../../Agents/BuildAndRun.md) and [test](../../../Agents/Testing.md) workflows.

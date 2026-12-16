# Vulkan Independent Translation Plan

Summary: Translate adjacent independent ordinary lists concurrently and enqueue sealed Vulkan work in recording order.

Last reviewed: 2026-12-15

Status: Archived
Completed: 2026-12-15

## Current Status

Stage 0 completed [P5](../../../Roadmaps/RHICommandRecordingAndTranslation.md)
after the [shared executor](RHITranslationExecutor.md).

Windows MSVC x64, Win64-Debug-DurinEditor, 279a9dfdf plus the final P5
changes passed all 19 affected targets (772 cases) and the full build.
The 197 command-list cases include reverse primary completion, failed
finalization with no partial enqueue, unsupported backends, pipeline
restoration and a compute wait on a graphics signal across the group.

The 117 Vulkan integration cases include simultaneous entry on two distinct
threads in inline and threaded modes. Two ordinary passes draw red then green.
Readback verifies green wins. The copy matrix verifies two independent primary
entries between serial barriers and compares every byte. Existing queue
ownership and timeline tests also passed. Native Metal, frame time, peak
memory and the frequency of eligible groups in production were not measured.

## Goal

Use UE 5.8's per-list parallel eligibility, exclusive contexts and ordered
chain completion. Keep queue reservation, mutable state and submission on
the replay owner. Unsupported lists and backends keep serial translation.

## Architecture

The [execution contract](../../../Runtime/Rendering/RHI/RHICommandExecution.md#submission-and-completion)
defines the dispatch and lifetime boundaries. Recording defaults to serial
access. The executor considers adjacent buffer-copy lists and single graphics
passes with compatible bindings. Vulkan checks the final access of each
attachment against the tracker, excluding external images. An explicit queue
scope, state change, compute dispatch or unknown command forces serial replay.

One finite list owns each independent primary. A group is bounded by the
scheduler worker count. The owner reserves queue points and prepares shared
objects in order. Worker tasks use private descriptor pools, command buffers
and leases. They never exchange the parent's binding cache or register their
contexts on the device. Results join before the owner enqueues any of them.
Only native pools and resource leases follow pending GPU work.

The first copy probe observed zero parallel entries even with correct bytes.
A synthetic pipeline restore between finite lists split the ready range.
Moving restoration to parent-context fallback preserves list adjacency for
both synchronous and asynchronously published recordings.

## Implementation Stages

### Stage 0: Isolate Vulkan primary translation chains

- [x] Classify finite streams conservatively and dispatch ready groups
  through the existing translation executor. Join before serial boundaries.
- [x] Isolate Vulkan command pools, descriptors, resource leases and results.
  Verify worker overlap, ordering, failure cleanup and fallback.
- [x] Validate mixed queues and real Vulkan output with affected tests.
  Build all consumers of the changed shared headers following the
  [build](../../../Agents/BuildAndRun.md) and [test](../../../Agents/Testing.md) workflows.

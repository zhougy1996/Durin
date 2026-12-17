# RDG Dispatch Pass and Recording Lifetime Plan

Summary: Carry complete raster recording through ordered RHI insertion and retire graph borrows before extraction.

Last reviewed: 2026-12-17

Status: Archived
Completed: 2026-12-17

## Current Status

P2 completed on top of P1 at `b96df0dba`. The split GBuffer pass hands child lists
to RHI in range order. RDG retains the same task handles for CPU lifetime
and publishes observations before feedback or at graph completion.
See [dispatch recording](../../../Runtime/Rendering/Pipeline/RenderGraph.md#dispatched-raster-recording)
and [resource scheduling](../../../Runtime/Rendering/Pipeline/RenderGraphExecution.md).
The render thread can still wait for explicit multi-view counters. An early
feedback read joins outstanding dispatches in that graph. Per-pass waits
would need evidence that unrelated work is blocking a reader.

The first implementation tracked borrowed IDs and pending releases again at
record time. A callback can consume one batch and start another of the same
size. Counting tasks cannot identify the new readers. Use the compiler's
existing release schedule instead. Complete raster declarations extend CPU
borrows to the epilogue, including when a callback completes inline. Logical
GPU uses, alias barriers and extraction remain unchanged. Ordinary raster
passes keep their last-use releases.

## Goal

Follow UE 5.8.2 CL 56702186 at `D:/Programs/UE_5.8`.
`RenderGraphPass.cpp` (119–212) separates ordered list handoff from recording.
`RenderGraphBuilder.cpp` (2123–2127) waits for list availability.
`MeshDrawCommands.cpp` (1771 onward) dispatches ranges with prerequisites.
Use the existing parallel raster callback, recording tasks and RHI child
publication gates. Keep graph execution synchronous at its outer boundary.
Keep translation policy and native backend qualification in
[render thread Stage 4](../../UERenderThreadMechanismAlignment.md#stage-4-separate-asynchronous-recording-native-translation-and-submission).

## Implementation Stages

### Stage 1: Dispatch raster recording and retire graph borrows

- [x] Track child tasks in the executing graph. Preserve declared resources
  through delayed recording, including later last use, and drain on unwind.
- [x] Insert complete GBuffer children in order and publish reduced observations
  on the execution thread before feedback or graph completion. Keep serial
  and open-pass callers synchronous.
- [x] Gate a recorder across a later pass and verify release, publication,
  ordering, rejection and abandoned work. Run focused RenderCore, RHI,
  Renderer and Vulkan coverage following [testing](../../../Agents/Testing.md)
  and [build](../../../Agents/BuildAndRun.md).
- [x] Update the runtime contracts, roadmap and recording handoff.

## Acceptance

Win64 Debug DurinEditor, 2026-12-17, `b96df0dba` plus this Stage 1 change.
The affected selection also included unrelated editor and asset workflows
through shared headers. Focused [native tests](../../../Agents/Testing.md) covered
the changed producer, consumers, lifetime and replay paths.

- RenderContractTests passed 316. A gated child read its transient after a
  later callback started. The early reader case drained a prior batch and
  launched an equal number of new tasks, with last use in a later raster
  pass. The epilogue and explicit reader each published once. Injected
  callback failure drained readers without publishing. Compile failure and
  abandonment retained setup inputs. A throwing release was never retried.
- RendererSceneContractTests passed 186 and RendererRDGAllocatorTests passed 9.
  RHICommandListTests passed 208 including reversed completion, ordered replay
  and abandoned child ownership. Reused this last result after changes only to
  RenderCore, Renderer, RDG tests and documentation. RHI inputs were unchanged.
- StaticMeshRenderPreparationVulkanTests passed 36 with
  `DURIN_MESH_DRAW_RECORDING=parallel` and 36 with
  `DURIN_RHI_EXECUTION=inline` and `DURIN_MESH_DRAW_RECORDING=serial`.
  RendererResourceReloadVulkanTests passed 2 with parallel recording.
- No Metal, Release timing or full workspace qualification. This verifies
  recording lifetime and ordering. Native policy and performance budgets
  remain with render thread Stage 4.

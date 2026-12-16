# RDG Independent Raster Recording Plan

Summary: Give prepared raster passes owned command lists and measure ordinary replay overlap under the P7 scene contract.

Last reviewed: 2026-12-15

Status: Archived
Completed: 2026-12-15

## Current Status

Stage 0 completed P8 after [P7](RHIOrdinaryTranslationCoverage.md) on the
[command recording roadmap](../../../Roadmaps/RHICommandRecordingAndTranslation.md).
The [same-scene repeat](../../../Development/Build/RenderingPerformanceBaselineReceipt20261215P8.md)
measured ordinary replay overlap separately from worker dispatch.

## Goal

Use the callback argument to declare recording ownership. Keep queue
transfers, immediate callbacks, profiling intervals and resource dependencies
ordered. Measure overlapping ordinary replay bodies separately from recording,
worker dispatch, render-pass children and GPU submission.

## UE 5.8 comparison and remaining contracts

- `RenderCore/Public/RenderGraphPass.h` lines 643–651 select inline or
  deferred recording from the callback. Durin already distinguishes
  immediate and owned callbacks. Prepared fullscreen passes capture strong
  geometry buffers and immutable draw inputs. Cross-pass GTAO timing and
  final allocation telemetry retain immediate recording.
- `RenderCore/Private/RenderGraphBuilder.cpp` lines 3018–3063 and 3425
  record pass groups and their prologues. Durin's Vulkan translation still
  requires the owner to establish image state. RDG moves independent
  prologues together within an acquired wave, leaving producer edges,
  alias handoffs and touched resources ordered. Shadow and GTAO selection
  can translate together. Subsequent GTAO stages consume previous outputs.
- `VulkanRHI/Private/VulkanQueue.cpp` lines 230–249 submit ready payloads
  together. Durin groups consecutive same-queue payloads after validating
  reservation order. Each new wait starts a group and each reservation
  retains its signal. CPU completion can be delayed to the group fence.
- Next, have compilation expose compatible recording ranges and transition
  hazards once. Replace the bounded replay preparation scan and group short
  dependent passes when Vulkan can translate their local transitions.
  Move GTAO telemetry to an ordered reporting hook before converting the
  last stage. Measure descriptor churn before adding context pooling.

## Implementation Stages

### Stage 0: Record independent graphics passes and measure replay overlap

- [x] Compare UE 5.8 ownership rules and identify safe renderer callbacks.
- [x] Verify barrier ordering, recording lifetime and immediate fallback.
- [x] Repeat P7 sampling and document remaining contracts and costs.

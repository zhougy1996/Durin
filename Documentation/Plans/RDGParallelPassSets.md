# RDG Parallel Pass Sets Plan

Summary: Keep raster barriers with the consuming command list and group compatible passes through the existing RHI translator.

Last reviewed: 2026-12-17

Status: Active
Completed:

## Current Status

P18 of the [recording roadmap](../Roadmaps/RHICommandRecordingAndTranslation.md).
Stage 1 is complete on Win64 after [P17's measurements](RHIParallelTranslation.md#win64-build-and-translation-measurements).
P17 retains device and stability qualification. Keep the default translation
budget and the existing executor. Stage 2 grouping remains pending.

## Goal

Give each recording task a complete raster execution unit. Follow local
UE 5.8 RenderGraphBuilder.cpp (2993–3057, 3521–3525). Lower queue and
split dependencies before recording ordinary barriers. Preserve resource
lifetime, alias order and final publication. Grouping is a separate decision.

## Implementation Stages

### Stage 1: Record raster prologues on multi-pass capable primary lists

- [x] Admit repeated complete graphics passes on one primary. Allow local
  texture discard with a known or conservative source scope. Preserve
  restrictions on backing changes, unresolved access and external images.
- [x] Record ordinary raster transitions on the owning list before the
  pass. Remove speculative prologue movement and shared scratch.
- [x] Follow the [test workflow](../Agents/Testing.md). Verify pass order,
  GPU bytes, split and queue controls, lifetime and loss-free trace placement.
  Compare the [Release fixture](../Development/Build/Profiling.md#rendertracing)
  with P17 because the production workload mixes reads and attachment discard.

#### Win64 evidence

The worker reads a fixed mask of transfers and splits. Deferring worker
launch until each batch broke `GPUHazardsDoNotSerializeCPURecording`.
Freezing only the mask keeps the original wave launch and the producer's
resource lifetime. Immediate lists still handle aliases and final access.

The Vulkan dynamic-offset fixture splits the producer into two render
passes with a load on the second. The consumer discards its local target.
Publish final access before readback as RDG does. The resulting 256 bytes
match the single-pass baseline across translation orders.

Win64 Debug passed 314 RenderContract and 209 RHI command-list cases.
The primary worker death test now uses a named RHI thread because an
inline submit can retract pending translation onto the caller. The worker
identity and termination code checks remain in place. Vulkan integration
and nine queue qualification cases passed with RHI validation on and off.
All three RDG qualification cases passed.

The affected run passed 124 of 128 targets before the death-test adjustment.
RHICommandListTests then passed twice in Debug and once in Release. EditorOperationTests,
ContentBrowserWorkflowTests and WorldTests failed at ShaderData.cpp line
127 on both Stage 1 and the rebuilt 6fa64ecab runtime. The three failures
remain open outside this stage. Metal remains unverified.

The Release RenderTracing fixture completed 2,904 calls. The extra graph
matched all ten texture transitions to their five owning Shadow and AO
lists, including five discards. The reader also decoded both P16 and P17
state captures (14 rows each, including shared batches).

| Two graphs, default budget, median | P17 first capture | Stage 1 |
| --- | ---: | ---: |
| Primary lists | 10 | 10 |
| Primary chains | 8 | 3 |
| Replayed lists | 56 | 50 |
| Native submits | 7 | 7 |
| Primary overlap | 210 µs | 66 µs |

All 360 automatic calls had overlapping primary jobs. Across 360 alternating
pairs automatic translation cost 0.374 ms more at the median than forced
serial. Other CPU load averaged 17.6% and peaked at 31.6% during the paired
window. This sample establishes placement and reduced replay work. It
cannot establish a speedup across runs. Forcing one chain per list raised
median overlap to 191 µs in 12 controls. Keep the default budget unchanged.

### Stage 2: Group compatible raster passes by workload

Depends on Stage 1. Preserve submission boundaries, aliasing and early
prefix progress. Compare grouping against individual lists on the same
workload. Keep grouping only with pixel, order and timing evidence.

# RDG Parallel Pass Sets Plan

Summary: Keep raster barriers with the consuming command list and group compatible passes through the existing RHI translator.

Last reviewed: 2026-12-17

Status: Archived
Completed: 2026-12-17

## Current Status

P18 of the [recording roadmap](../../../Roadmaps/RHICommandRecordingAndTranslation.md).
Win64 completed both stages after [P17's measurements](../../RHIParallelTranslation.md#win64-build-and-translation-measurements).
Ordinary raster prologues now stay with their consumer. Parallel pass sets
reuse multi-pass primary lists and preserve submission boundaries. The
[Release comparison](#release-comparison) shows fewer recording tasks and
replays. Timing varied with background load. The RHI executor and translation
budget are unchanged. Device and stability qualification remain with P17.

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
- [x] Follow the [test workflow](../../../Agents/Testing.md). Verify pass order,
  GPU bytes, split and queue controls, lifetime and loss-free trace placement.
  Compare the [Release fixture](../../../Development/Build/Profiling.md#rendertracing)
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
127 on both Stage 1 and the rebuilt 6fa64ecab runtime. Commit 98cf51c9e
corrected the test environments and verified those three targets. Metal remains unverified.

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

- [x] Compile adjacent passes into [parallel pass sets](../../../Runtime/Rendering/Pipeline/RenderGraphExecution.md#transition-and-execution-contract).
  Match the workload and dispatch cuts in local UE 5.8 RenderGraphBuilder.cpp
  (2944–3057). Use a conservative default for unannotated callbacks because
  the workload ranges from 11 commands for a fullscreen draw to 143 for a
  shadow cascade. Cap each set at four estimated draws for this workload.
- [x] Preserve resource setup before workers, early prefix dispatch, ordered
  cancellation and last-use releases. Verify exact prologues, workload and
  dispatch cuts, dependent passes, split barriers and Vulkan alias reuse.
- [x] Compare grouping against one list per pass with matching pixel
  readbacks, graph order and CPU load samples.

Win64 Debug passed all 129 affected CTest entries, including the three
targets fixed after Stage 1. RenderContract passed 314 cases, RDG
qualification passed three, and Vulkan queue qualification passed nine
with RHI validation both enabled and disabled. Alias reuse covered
immediate and owned raster lists in inline and threaded execution.
The updated reader resolved the same ten texture intersections in P16,
P17, Stage 1 and Stage 2 state captures.

#### Release comparison

The normal Release trace completed 2,904 calls. A separate diagnostic graph
associated ten texture transitions with the five consuming passes on three
lists. Each pass retained its own barriers. The decoder checks the scheduled
pass within the list and preserves the older shared immediate batch audit.

Two additional captures each alternated 360 warmed pairs in the same
process. For this measurement only, both variants used automatic translation
and the normal RHI budget. The fixture selected a recording workload cap of
one or four before the timed render in the paired trial. This temporary
control was removed. The captures are local under
`Build/RenderTracing/p18s2/{grouped1,paired1,paired2}`. In the last two,
paired variant zero means one list per pass and variant one means grouped.

Across all 720 pairs, the two graphs kept both shadow lists independent.
Eight AO passes used three lists instead of eight. One graph grouped all
four draws and the other split after the third. Primary lists fell from
ten to five and AO commands from 88 to 83. The medians were three primary
chains and seven native submits for both variants. Median total replay
fell from 50 to 45 lists. The GBuffer and final pixel checks passed with
no dropped events.

| Win64 Release, paired window | First capture | Second capture |
| --- | ---: | ---: |
| Background CPU, mean / peak | 14.3% / 18.7% | 71.2% / 97.0% |
| Median paired saving, singleton minus grouped | +129 µs | −13 µs |
| Faster grouped calls | 194 / 360 | 179 / 360 |
| Median primary job overlap, singleton / grouped | 65 / 65 µs | 112 / 113 µs |
| Median primary overlap with recording, singleton / grouped | 76 / 69 µs | 135 / 131 µs |

Retain grouping for the observed reduction in recording tasks and replay
with comparable primary job overlap. The two loads do not establish a
repeatable end-to-end speedup. Do not raise the workload cap based on
these samples.

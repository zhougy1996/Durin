# Independent Raster Replay Diagnostic Receipt — 2026-12-15

Summary: Ordinary replay overlapped in 357 of 360 automatic samples, covering 13.51% of ordinary replay active time. No whole-call speedup was demonstrated.

Last reviewed: 2026-12-15

## Scope and method

Repeat the [P7 fixture](RenderingPerformanceBaselineReceipt20261215P7.md)
under the [rendering baseline](RenderingPerformanceBaseline.md). The P8
[implementation plan](../../Plans/Archive/2026-12/RDGIndependentRasterRecording.md) tracks
the ownership and dependency rules. Use Win64 Release DurinEditor, threaded
RHI, eight workers, Vulkan validation off, grouping fixture, Tracy compiled
in without capture. Run
`FMaterialCustomDataVulkanTests.StableInstancesMatchDynamicMaterialsAcrossPassesAndGPUGrouping`
in `StaticMeshRenderPreparationVulkanTests` with the P7 diagnostic loop.
Each invocation alternates forced serial and automatic translation with
a 256-command child budget for three runs, 30 warmups and 120 measured
calls per run and policy. Each call covers two views of the 192 × 192 lit
retained static mesh workload with 64 GBuffer draws. Pixel and GBuffer
comparisons passed. Counters were removed after sampling.

For the final invocation reserve a distinct timestamp slot on each ordinary
independent translation, immediately around `Storage.Replay`. Read the
steady-clock intervals after draining the call. Exclude children, context
creation, join and submit. Sort interval endpoints per call and sum elapsed
time with at least two active lists divided by total time with at least one
active list across calls. Include gaps only in the whole-call metric.
Intervals include thread preemption. Forced serial creates no independent
translation intervals. P7 measured peak concurrency only.

## Results

| Automatic policy | Lists per call | Calls with concurrent replay | Native submits per call |
| --- | ---: | ---: | ---: |
| P7 shadow only | 2 | 0/360 | 11 |
| Owned fullscreen inputs only | 10 | 0/360 | 27 |
| Shared independent prologues | 10 | 360/360 | 25 |
| Batched Vulkan submits | 10 | 360/360 | 7 |
| Final timestamp measurement | 10 | 357/360 | 7 |

The intermediate P8 runs counted entries into an already active ordinary
replay body. The final run measured 118, 120 and 119 calls with overlap
out of 120 each. All 3,600 ordinary lists ran on workers. 1,348 (37.44%)
intersected another ordinary list. Overlap totaled 78.8369 ms out of
583.7485 ms active time (13.51%), with median overlap of 200.8 µs per
automatic call. Forced serial dispatched zero independent lists.
The 5,760 native GBuffer children in automatic mode are separate.

| Final run, median / p95 in µs | Forced serial | Automatic |
| --- | ---: | ---: |
| Whole call including readbacks | 23392.95 / 43955.9 | 24612.75 / 45198.7 |
| GBuffer translation | 588.65 / 732.9 | 654.45 / 1030.6 |

Automatic median whole-call time increased 5.2% against the paired serial
policy. The earlier batched counter run measured 12198.65 / 16671.9 µs
serial and 12349.75 / 17165.6 µs automatic. Large timing variation across
invocations precludes attributing the difference to the change versus P7.
The serial control also uses P8 recording and submission. No production
frame-time conclusion follows.

Automatic descriptor pool creations rose from 8 to 24 per call and native
descriptor allocations from 269 to 282 versus P7. Ten primary contexts
were created per call, averaging 14.16 µs per creation in the final run.
The next experiment should group short dependent fullscreen stages and
compare these counters and whole-call times before adopting pooling.

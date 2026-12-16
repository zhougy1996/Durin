# Ordinary Vulkan Translation Diagnostic Receipt — 2026-12-15

Summary: Two isolated shadow lists per sample now execute on workers. Their serial neighbors still prevent simultaneous list replay.

Last reviewed: 2026-12-15

## Scope

Follow-up to the [P6 renderer sample](RenderingPerformanceBaselineReceipt20261215.md)
under the [rendering baseline](RenderingPerformanceBaseline.md). See the
[P7 plan](../../Plans/Archive/2026-12/RHIOrdinaryTranslationCoverage.md) for the local UE 5.8
comparison and outstanding contracts. This is a local diagnostic with output
readbacks, Tracy compiled in and no capture. It carries no frame-time gate.

Use the P6 Windows machine, Release preset, threaded RHI and eight workers.
The unchanged scene is the 192 × 192 lit retained static mesh fixture with
64 GBuffer draws. Each invocation alternates forced serial and automatic
translation at the 256-command child budget for three runs with 30 warmups
and 120 measured samples per policy per run. All three invocations passed the
GBuffer and final pixel checks against the serial recording reference.

## Why P6 had zero hits

A command trace identified two occurrences of `Scene.DirectionalShadow.Cascade0`
per measured call. Each finite list contains 141 commands including one
cached graphics pipeline bind, 65 parameter updates and 64 indexed draws.
The cached bind took the default serial classification even for a ready PSO.
The automatic policy also required two adjacent finite lists. These lists
were in different replay ranges, at positions 2 of 4 and 1 of 3 (zero based),
between immediate segments. Vulkan rejected even stable passes inside
explicit GPU submissions. The GBuffer children belong to a separate counter.

Removing only the count gate and dispatching immediately before a blocking
wait allowed the wait to execute the task on its caller. In one diagnostic
only 1 of 720 dispatched lists ran on a worker. P7 gives the next RHI range
a dependency on chain close, including for a single list. The graphics queue
reserves the wait prefix, primary and signal suffix in that order.
A separate experiment replayed part of the next immediate list early.
That experiment observed overlap in 359/360 and 360/360 samples, but violated
the UE serial dependency. Its interface and implementation were discarded.

## Results

Each invocation covers 360 automatic and 360 forced serial samples. The
worker check runs inside ordinary replay. Peak counts concurrently active
independent replay bodies, including child bodies.

| Automatic policy | P6 | Each P7 invocation |
| --- | ---: | ---: |
| Eligible ordinary lists | 0/720 | 720/720 |
| Dispatched ordinary lists | 0/720 | 720/720 |
| Ordinary lists executed on workers | 0/720 | 720/720 |
| Samples with peak above one | 0/360 | 0/360 |
| Native children | 5,760 | 5,760 |
| Native queue submits per sample | 11 | 11 |
| Descriptor pool creations per sample | 18 | 8 |
| Native descriptor set allocation calls per sample | 269 | 269 |

Forced serial dispatched zero ordinary lists. Each P7 automatic sample
created pools with combined capacity for 384 sets. P6 did not record total
capacity. The fixed eight-set policy created 34 pools after enabling ordinary
translation. Growing from eight reduced this to 16. Matching UE's 32, 64,
128 schedule reduced this to eight. These counts describe churn, not memory
usage or time saved.

Times below are median / nearest-rank p95 in microseconds. GBuffer translation
excludes shadow replay. The last column gives mean creation time per pool.

| Invocation | Serial whole call | Automatic whole call | Automatic GBuffer | Pool mean |
| --- | ---: | ---: | ---: | ---: |
| P6 | 5690.65 / 7894.0 | 5653.95 / 7824.6 | 254.5 / 323.7 | 1.37 |
| P7 first | 7050.55 / 29481.8 | 6959.45 / 31958.1 | 275.55 / 800.4 | 6.78 |
| P7 repeat | 16286.85 / 29803.9 | 17266.8 / 37612.5 | 650.45 / 897.0 | 10.84 |
| P7 third | 8363.7 / 11267.1 | 8575.9 / 11139.8 | 370.15 / 592.6 | 6.34 |

The serial control varied by more than 2× across invocations. Automatic
whole-call median was lower in one invocation and higher in two. These
observations establish worker coverage without establishing a speedup.
Keep context pooling deferred. Expose independent work at the RDG producer
before expecting simultaneous list replay.

## Reproduction

Local artifacts in `Build/P7` include `before.csv` from P6, `final`,
`final-repeat` and `final-third` logs, XML, CSV and summaries. `final.patch` applies
to `299d8c318` with the P6 diagnostic header in the RHI public include
directory. Use the [P6 procedure](RenderingPerformanceBaselineReceipt20261215.md#evidence)
for `StaticMeshRenderPreparationVulkanTests` and
`FMaterialCustomDataVulkanTests.StableInstancesMatchDynamicMaterialsAcrossPassesAndGPUGrouping`.
Run extraction and summarization separately for each invocation. The unused
raw eligible and parallel duration fields store integer worker counts and
new pool set capacities respectively. Sum the raw fields without converting
them to durations. The normal fixture also checks ordinary
dispatch during the warmed grouping run. Temporary probes are excluded from
the runtime.

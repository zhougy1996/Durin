# RHI cross-submission acceptance — 2026-12-25

Summary: A second executor submission replayed texture updates during the first submission's Vulkan driver call. CPU fences and native serials still retired in order.

Last reviewed: 2026-12-25

## Execution model

Revision `7cdb0d54cde5a11fdd2647e253f1c3c2c026111f` separates the
[replay and retirement dependencies](../../Runtime/Rendering/RHI/RHICommandExecution.md#submission-and-completion).
The UE 5.8 references are `RHICommandList.cpp` (dispatch closure and
completion event) and `VulkanSubmission.cpp` (worker admission and
explicit submission waits). Durin retains driver acceptance as a CPU
fence guarantee. The [earlier experiment](RenderingPerformanceBaselineReceipt20261225Acceptance.md)
covered overlap inside one submission.

A controlled RHI backend delayed a nested replay task before sealing,
then resolved the second ticket first. Both fences, the completed serial
and a later native queue entry stayed behind the first ticket. The Vulkan
fixture separately paused publication after driver return. A subsequent
buffer readback replayed with both fences pending. Both copies matched
after release. A missing producer rejected the sealed prefix.

## Reproduction

Run `.\DevTool.bat test VulkanAsyncComputeQualificationTests --preset Win64-Release-DurinEditor --test-jobs 1 --report`
twice with `DURIN_VULKAN_SUBMISSION_THREAD`, `DURIN_VULKAN_MINIMAL_SUBMITS`
and `DURIN_VULKAN_BATCH_TRANSITIONS` set to `on`. The local logs and JUnit
reports use stems `Build/cross-on` and `Build/cross-repeat-on`.
The RTX 3090 used driver 616.64, Vulkan 1.4.351 and SDK 1.4.357.0.
MSVC Release used /O2 with Tracy and both validation modes disabled.
External GPU exclusivity was unverified.

The [paired protocol](RenderingPerformanceBaseline.md#readback-acceptance-and-replay)
compares immediate drain with deferred acceptance in the same executable.
Both arms close the first submission without a final GPU submit and wait
on the second CPU fence. Each pass uses three rounds of 30 warm-up and
120 measured pairs per upload count. Recomputing all five metrics from
4,320 cross-submission and 4,320 single-submission samples reproduced
the per-round medians and p95s.

## Cross-submission results

Times are nearest-rank median / p95 in microseconds pooled across 360
samples per arm per row. Positive counts measure intersections between
the first driver call and second replay. All 2,160 immediate controls
had zero overlap. Deferred blocking join time was zero at both percentiles.
Ticket latency remains part of the CPU fence interval.

| Pass | Uploads | Fence immediate | Fence deferred | Blocking join immediate | Deferred overlap | Positive |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| A | 1 | 95.0 / 151.3 | 61.4 / 105.2 | 22.2 / 35.9 | 3.1 / 7.6 | 357 |
| A | 8 | 111.4 / 146.8 | 70.0 / 111.5 | 21.8 / 32.4 | 10.8 / 16.5 | 358 |
| A | 32 | 151.3 / 203.2 | 123.9 / 160.1 | 21.2 / 33.8 | 10.6 / 18.6 | 360 |
| B | 1 | 84.9 / 137.6 | 57.1 / 107.7 | 20.6 / 35.1 | 2.8 / 7.1 | 349 |
| B | 8 | 108.4 / 172.6 | 71.4 / 133.6 | 21.3 / 36.0 | 10.1 / 17.5 | 358 |
| B | 32 | 167.9 / 297.9 | 135.4 / 263.4 | 23.3 / 45.8 | 11.5 / 22.2 | 358 |

Eight uploads reduced median host time by 37.2% and 34.1% against
immediate drain. Driver and scheduling costs also vary between arms.
At 32 uploads the deferred p95 rose from 160.1 to 263.4 microseconds
between passes. These diagnostics establish overlap under this workload.
They do not isolate a historical revision delta, sustained backlog cost
or GPU frame-time improvement.

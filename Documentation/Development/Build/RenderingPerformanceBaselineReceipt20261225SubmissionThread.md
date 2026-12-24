# Vulkan submission thread — 2026-12-25

Summary: A dedicated queue producer overlapped RHI replay and preserved native ordering. The drained GPU workload shows a measurable dispatch cost and no consistent frame-time improvement.

Last reviewed: 2026-12-25

## Protocol

Revision `01d0690f2a5f6456ce96bbdb82ef5117b6d875be` uses the [submission thread](../../Runtime/Rendering/RHI/VulkanMemoryAndGPUCompletion.md#submission-thread)
and the [headless RDG fixture](RenderingPerformanceBaseline.md#vulkan-submission-measurements).
The timed workload ran before a test-only correction to the separate
texture-copy integration fixture. The runtime and timing executable
inputs remained unchanged.

Run `VulkanAsyncComputeQualificationTests` with Win64-Release-DurinEditor
and one test job. Keep threaded RHI replay, timeline semaphores, interrupt
processing, minimal submits and transition batching enabled. Set
`DURIN_VULKAN_SUBMISSION_THREAD` per process in on, off, off, on order.
The local log and JUnit stems under Build are `worker-on`, `worker-off`,
`worker-repeat-off` and `worker-repeat-on`. Each process passed five tests
with three rounds per variant and size, 30 warm-up frames and 120 measured
frames per round. Recomputing all 17 timing metrics from 17,280 frames
reproduced the round medians and p95 values.

The RTX 3090 used driver 616.64, Vulkan 1.4.351 and SDK 1.4.357.0.
The build used MSVC 14.44.35207 /O2 /Ob2 /DNDEBUG, Tracy off,
synchronization2 on, split barriers off and both validation modes off for
timing. Pipelines were warm and each frame drained before the next.

## Acceptance and retirement

Debug and Release passed 247 RHI command list, 150 Vulkan integration
and nine queue qualification tests. Release also passed the Vulkan suites
with the worker disabled. The overlap test explicitly selects each policy.
It holds publication after a successful native call until replay continues.
The CPU fence sees the assigned value even without a final GPU submit.
A separate failure test closes an isolated queue before dispatch, checks
exception delivery and verifies cancellation of the untouched tail.
No physical device loss was induced.

Every native call ran on the selected producer. Serial kept one call,
one info and zero waits. All asynchronous variants kept three calls, six
infos and two waits. The reader placement checks passed in all four runs.

## Diagnostics

Microseconds, median of three round medians per process. Join p95 uses
the median of round p95 values. Each cell shows the first pair followed
by the reverse-order pair. Launch runs from the end of scheduling to
the first driver entry, including submit-info preparation. Join measures
the RHI owner's wait for acceptance. Submit sums driver intervals.
Join overlaps driver time and must not be added to it. Frame uses the
GPU interval.

| Variant | Size | Launch off | Launch on | Join on | Join p95 on | Submit off | Submit on | Frame off | Frame on |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Serial | 8 | 0.6 / 0.4 | 5.4 / 5.3 | 27.0 / 26.6 | 45.2 / 41.2 | 28.6 / 19.7 | 18.3 / 17.6 | 35.7 / 31.9 | 35.1 / 34.8 |
| Serial | 1024 | 0.7 / 0.6 | 6.1 / 6.3 | 36.5 / 36.7 | 65.7 / 67.4 | 31.2 / 27.1 | 27.1 / 25.0 | 456.7 / 462.3 | 459.6 / 465.2 |
| Serial | 2048 | 0.8 / 0.8 | 6.7 / 7.3 | 43.3 / 46.8 | 87.3 / 102.3 | 36.9 / 36.3 | 32.4 / 35.5 | 1832.4 / 1842.8 | 1831.8 / 1849.4 |
| Ordered | 8 | 0.6 / 0.7 | 6.7 / 6.3 | 81.8 / 68.4 | 125.3 / 113.6 | 53.3 / 56.3 | 59.0 / 51.8 | 324.4 / 326.2 | 326.6 / 325.7 |
| Ordered | 1024 | 0.9 / 1.0 | 6.7 / 6.6 | 83.8 / 76.7 | 126.6 / 125.5 | 60.7 / 69.5 | 61.7 / 55.9 | 750.1 / 779.5 | 745.7 / 749.2 |
| Ordered | 2048 | 0.9 / 1.7 | 8.0 / 11.1 | 106.1 / 140.1 | 197.0 / 242.9 | 61.7 / 122.1 | 81.2 / 105.9 | 2130.7 / 2113.2 | 2131.4 / 2156.9 |
| Shared | 8 | 0.8 / 1.3 | 8.6 / 6.2 | 87.2 / 67.8 | 169.8 / 113.5 | 63.1 / 109.3 | 65.3 / 52.3 | 333.7 / 336.8 | 320.5 / 319.6 |
| Shared | 1024 | 0.8 / 1.2 | 7.1 / 7.4 | 81.3 / 84.8 | 152.7 / 124.2 | 61.7 / 105.8 | 61.5 / 65.0 | 742.2 / 756.9 | 738.6 / 747.6 |
| Shared | 2048 | 1.0 / 1.0 | 7.6 / 9.2 | 89.2 / 106.0 | 180.8 / 223.5 | 74.9 / 76.1 | 67.8 / 83.3 | 2361.6 / 2364.6 | 2346.9 / 2381.0 |
| Dedicated | 8 | 0.6 / 0.5 | 7.9 / 5.8 | 100.6 / 60.2 | 144.8 / 86.8 | 48.1 / 47.0 | 67.2 / 45.3 | 110.0 / 108.4 | 113.2 / 108.4 |
| Dedicated | 1024 | 0.5 / 0.6 | 9.5 / 6.8 | 100.9 / 73.7 | 173.8 / 125.5 | 49.5 / 51.0 | 82.8 / 55.3 | 536.0 / 538.2 | 535.7 / 536.9 |
| Dedicated | 2048 | 0.8 / 1.0 | 11.8 / 9.0 | 143.1 / 93.8 | 240.4 / 224.7 | 60.1 / 72.0 | 106.7 / 71.9 | 1928.0 / 1953.2 | 1908.5 / 1947.2 |

For Shared 2048, launch grew from 1.0 µs to 7.6 and 9.2 µs. Frame time
fell about 15 µs in the first pair and rose about 16 µs in the second.
The drained fixture joins almost immediately and cannot establish how much
submission latency a busy RHI stream can hide. Measure a multi-frame
workload with successive parallel primary collections before changing
queue depth or claiming a throughput gain.

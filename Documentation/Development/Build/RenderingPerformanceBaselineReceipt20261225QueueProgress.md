# Vulkan cross-batch queue progress — 2026-12-25

Summary: A blocked graphics FIFO allowed every independent compute call through. With 16 requests the RHI owner consistently encountered inbox backpressure. Shorter bursts rarely reached the driver before the producer entered the inbox.

Last reviewed: 2026-12-25

## Scope and reproduction

Revision `e62ec516e82b4a990e58b7491eaa94fc7de0a670` used the [cross-batch protocol](RenderingPerformanceBaseline.md#cross-batch-submission).
Run `VulkanAsyncComputeQualificationTests` twice with
`Win64-Release-DurinEditor`, one test job and reports enabled. Set
`DURIN_VULKAN_SUBMISSION_THREAD`, `DURIN_VULKAN_MINIMAL_SUBMITS` and
`DURIN_VULKAN_BATCH_TRANSITIONS` to `on`. Leave capture disabled.
Both runs passed six cases. Local CTest and JUnit copies use the stems
`Build/obs-first-on` and `Build/obs-second-on` with .log and .xml suffixes.
The earlier exploratory run had interleaved log output and is excluded.

RTX 3090, Vulkan 1.4.351, driver 616.64, SDK 1.4.357.0, MSVC Release
/O2 /Ob2 /DNDEBUG, Tracy off. These are host diagnostics. The processes ran
consecutively without other checkout builds. External GPU exclusivity
was unverified. Keep thresholds and production settings unchanged.

## Results

Each pass measured 3 × 120 bursts per row after 30 warm-ups per round.
The table pools each pass's 360 samples per row and shows nearest-rank
median / p95 in microseconds. Recomputing seven per-round summaries from
4,320 raw bursts reproduced all logged medians and p95 values.

| Arrival | N | Drain A | Drain B | Parked A | Parked B | Backpressure A | Backpressure B |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Ready | 1 | 21.7 / 35.5 | 20.9 / 33.0 | 0 | 0 | 0 | 0 |
| Forward | 1 | 21.9 / 34.6 | 21.1 / 34.6 | 8.8 / 10.9 | 8.8 / 13.3 | 0 | 0 |
| Ready | 4 | 41.2 / 54.1 | 40.8 / 52.6 | 0 | 0 | 0 | 0 |
| Forward | 4 | 41.2 / 53.1 | 41.0 / 50.6 | 20.3 / 28.1 | 20.7 / 24.9 | 0 | 0 |
| Ready | 15 | 93.8 / 120.6 | 94.1 / 118.3 | 0 | 0 | 34.0 / 45.4 | 33.3 / 45.1 |
| Forward | 15 | 93.6 / 117.6 | 95.0 / 125.9 | 61.6 / 77.8 | 63.1 / 80.5 | 34.4 / 47.8 | 34.2 / 47.6 |

Every forward burst parked once, reached graphics depth N, issued N
compute calls while parked and woke once. In the 720 forward bursts at
N = 15, every burst had driver returns before producer admission. Both
passes had median and p95 of seven such calls. At N = 1 only one burst
had an early return and at N = 4 none did. A producer can wait in the
inbox while the worker is draining earlier requests.

Both patterns hit capacity in all N = 15 bursts. For forward arrival,
median planning cost was 7.7 / 7.9 µs across passes and summed driver
time was 31.3 / 31.6 µs. Parking overlaps useful work and backpressure.
Forward minus ready median drain changed sign across passes. Both paths
run the current scheduler with the same queue order and native call count.
This comparison cannot estimate speedup over the old scheduler or GPU overlap.

## Structural checks

The [RenderTracing decoder](Profiling.md#rendertracing) read
`Build/obs-trace/submission.drt` with 29 depth events, peak 24, two
abandonments and one wake. Two native calls dispatched 25 payloads after
recovery. Capture ran separately from timing. The existing RDG fixture
kept its three-call, six-info, two-wait topology for all async policies
across both runs. Recomputed summaries matched 8,640 RDG frames.

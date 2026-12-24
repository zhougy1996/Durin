# Vulkan submission inbox handoff — 2026-12-25

Summary: Taking a block released the RHI producer earlier. For 16 requests the median number of full-inbox waits dropped from eight to one. The final acceptance join absorbed most of the difference.

Last reviewed: 2026-12-25

## Reproduction

Compare `0ca96053452e350799bed35cf9603b5a0e76f204` with
`11254ea0f7a440e3a01464213a5f7bbcbf2aeaf1` using the [cross-batch protocol](RenderingPerformanceBaseline.md#cross-batch-submission).
Run `VulkanAsyncComputeQualificationTests` twice per revision with
`Win64-Release-DurinEditor`, one test job and reports enabled. Set
`DURIN_VULKAN_SUBMISSION_THREAD`, `DURIN_VULKAN_MINIMAL_SUBMITS`
and `DURIN_VULKAN_BATCH_TRANSITIONS` to `on`. Both reference passes
preceded both candidate passes. The local CTest and JUnit copies use
`Build/bank-{before1,before2,after1,after2}-on` with .log and .xml
suffixes.

RTX 3090, Vulkan 1.4.351, driver 616.64, SDK 1.4.357.0, MSVC Release
/O2 /Ob2 /DNDEBUG, Tracy off. Each pass measured three rounds of 120
bursts after 30 warm-ups per pattern and size. Recomputing the logged
round summaries matched all 8,640 bursts. Values below are nearest-rank
median / p95 in microseconds over 360 bursts per cell. Timing is diagnostic.
Run order, the extra worker timestamp per block and unverified external
GPU exclusivity limit attribution.

## First handoff through acceptance

| Arrival | Requests | Before 1 | Before 2 | After 1 | After 2 |
| --- | ---: | ---: | ---: | ---: | ---: |
| Ready | 2 | 22.2 / 35.9 | 21.8 / 31.1 | 24.0 / 31.3 | 24.5 / 38.9 |
| Forward | 2 | 22.4 / 33.7 | 21.9 / 32.3 | 24.1 / 31.5 | 24.6 / 37.4 |
| Ready | 5 | 42.6 / 65.0 | 42.3 / 59.7 | 39.4 / 54.2 | 40.7 / 62.1 |
| Forward | 5 | 42.7 / 66.7 | 42.6 / 55.5 | 39.8 / 55.2 | 40.9 / 62.3 |
| Ready | 16 | 96.1 / 146.5 | 93.7 / 114.0 | 92.9 / 129.0 | 93.5 / 132.6 |
| Forward | 16 | 96.5 / 144.4 | 94.3 / 118.9 | 93.6 / 133.1 | 93.7 / 127.8 |

Two-request medians increased in both patterns. Five-request medians
fell. At sixteen requests the median improved slightly and p95 varied.
These samples do not establish a general frame-time gain.

## Sixteen requests with a forward dependency

| Host interval | Before 1 | Before 2 | After 1 | After 2 |
| --- | ---: | ---: | ---: | ---: |
| Full inbox | 35.9 / 61.7 | 35.0 / 46.8 | 2.9 / 3.4 | 2.9 / 3.4 |
| Acceptance join | 56.6 / 80.0 | 55.4 / 66.3 | 87.7 / 128.1 | 87.8 / 121.4 |
| Graphics parked | 63.6 / 99.2 | 62.7 / 78.9 | 61.5 / 80.9 | 61.5 / 83.1 |
| Driver calls | 31.7 / 46.7 | 31.5 / 35.7 | 31.8 / 44.4 | 31.9 / 42.2 |

All bursts at this size filled the inbox. The new worker took two
blocks at median and p95. Each forward burst still issued all 15
independent compute calls while graphics was parked. Earlier admission
of the final producer changed the median number of driver returns
before its admission from seven to zero. Only three of 720 candidate
bursts saw an early return. The benchmark immediately joins after
admission, leaving no useful replay to overlap with the worker.

The summed admission-to-start median increased from 432.9 and 424.8 µs
to 557.3 and 559.6 µs. The detached portion alone measured 257.8 and
260.4 µs at median. These intervals overlap across requests. Each
block preserves per-request planning, driver calls and failure boundaries.

## Correctness

Debug and Release each passed 153 Vulkan integration and nine queue
qualification cases. Release repeated both suites with the process
worker switch off. Worker-specific cases override that switch. A gated
test filled the inbox while eight requests were detached. A dependency
cycle in the detached block preserved four accepted requests, canceled
the remaining fourteen including the rejected admission and allowed
reuse. All four qualification processes passed six cases. Recomputed
summaries matched 17,280 RDG frames with unchanged submit topology.

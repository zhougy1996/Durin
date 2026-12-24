# Vulkan transition batching — 2026-12-24

Summary: Consecutive handoffs reduced command buffers, submit infos and some waits. Timing remains inconclusive under competing GPU load.

Last reviewed: 2026-12-24

## Reproduction

Revision `171f75bf83b6ba45b7adcab48f62dccdef954979` ran the
[submission comparison](RenderingPerformanceBaseline.md#vulkan-submission-measurements)
with `DURIN_VULKAN_MINIMAL_SUBMITS=on` and
`DURIN_VULKAN_BATCH_TRANSITIONS=on` then `off`. Both processes used
the same Win64-Release-DurinEditor executable, threaded replay, MSVC
14.44.35207 /O2 /Ob2 /DNDEBUG, synchronization2 on, split barriers off,
Tracy off and both validation modes off for timing. The RTX 3090 used
driver 616.64, Vulkan 1.4.351 and SDK 1.4.357.0.

Each setting passed 148 VulkanRHIIntegrationTests, nine
VulkanQueueQualificationTests and five VulkanAsyncComputeQualificationTests.
The handoff test checks adjacent releases, an intervening command, an
explicit execution signal and commands on both queues in inline and
threaded replay. It checks point identity and both texture readbacks.
Local qualification logs and JUnit reports use `Build/transition-on`
and `Build/transition-off` with extensions `.log` and `.xml`.

## Submission structure

Arrows compare off to on. Each size has an inspection frame. Command
buffer counts follow native call order. Every recorded frame retained
the listed calls, infos and waits with zero covered waits left.

| Variant | Calls | Command buffers by call | Submit infos | Timeline waits |
| --- | ---: | --- | --- | --- |
| Serial | 1 | 1 → 1 | 1 → 1 | 0 → 0 |
| Ordered | 3 | 2 / 3 / 4 → 2 / 1 / 3 | 7 → 6 | 2 → 2 |
| Shared | 3 | 2 / 3 / 4 → 2 / 1 / 3 | 8 → 6 | 3 → 2 |
| Dedicated | 3 | 2 / 3 / 3 → 2 / 1 / 3 | 7 → 6 | 3 → 2 |

In the first Shared inspection frame the compute reader ended at C1
under both policies. Batching moved the compute batch signal from C2 to
C1. Its single command buffer waited on G2. Raster still ended at G3
with no compute wait. The join now waits once on C1 at G4. The final
timestamp follows at G5. Ordered still waits before the raster reader.
A graphics clear separates the initial release from the producer release.
Combining those signals would delay the first release across real work.

## Diagnostic timing

Three rounds per size used 30 warm-up and 120 measured frames each,
warm pipelines and one frame in flight. Recomputing all 14 metrics from
8,640 frames reproduced the round medians and p95 values. Values below
are microseconds, using the median of three round medians or p95 values.
Submit sums native host calls, gap measures host time between calls and
frame measures the GPU interval.

| Variant | Size | Off submit | Off p95 | Off gap | Off frame | On submit | On p95 | On gap | On frame |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Serial | 8 | 34.5 | 64.9 | 0.0 | 45.2 | 35.2 | 75.7 | 0.0 | 38.0 |
| Serial | 1024 | 47.7 | 100.6 | 0.0 | 596.2 | 45.4 | 106.9 | 0.0 | 582.9 |
| Serial | 2048 | 63.4 | 126.2 | 0.0 | 4957.9 | 81.7 | 154.1 | 0.0 | 5035.6 |
| Ordered | 8 | 108.9 | 196.2 | 7.6 | 393.9 | 75.0 | 168.3 | 3.7 | 361.3 |
| Ordered | 1024 | 95.4 | 224.6 | 6.2 | 958.5 | 91.0 | 187.3 | 4.2 | 950.9 |
| Ordered | 2048 | 156.5 | 267.5 | 9.4 | 7333.0 | 118.9 | 225.5 | 5.0 | 6192.4 |
| Shared | 8 | 86.3 | 186.4 | 5.2 | 375.1 | 83.5 | 163.0 | 3.7 | 357.7 |
| Shared | 1024 | 122.9 | 207.9 | 5.6 | 1213.5 | 101.1 | 223.8 | 4.3 | 926.1 |
| Shared | 2048 | 151.2 | 283.6 | 7.4 | 6915.7 | 195.5 | 303.5 | 8.6 | 9469.8 |
| Dedicated | 8 | 66.5 | 146.0 | 3.6 | 124.1 | 119.2 | 234.3 | 6.3 | 149.4 |
| Dedicated | 1024 | 76.2 | 167.0 | 4.0 | 695.9 | 155.6 | 277.4 | 7.8 | 712.1 |
| Dedicated | 2048 | 106.8 | 212.0 | 5.4 | 6482.7 | 242.6 | 346.0 | 10.9 | 3967.3 |

Shared at 2048 rose from 6.92 to 9.47 ms while Dedicated at 2048 fell
from 6.48 to 3.97 ms. Dedicated host submission time increased at all
three sizes. The serial control also varied. GPU utilization was already
64% at 88 °C during setup and reached 93% at 90 °C during qualification.
Repeat on an idle device with alternating policy order before attributing
the differences to batching or updating a performance baseline.

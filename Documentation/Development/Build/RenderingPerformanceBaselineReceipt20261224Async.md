# RDG async compute on Vulkan — 2026-12-24

Summary: The largest shared workload showed overlapping reader windows. GPU contention prevented a performance decision. Keep async compute opt-in.

Last reviewed: 2026-12-24

## Reproduction

Revision `9dec79ca70823c3cde2935a62df638f2a6e14f7f` used
`Win64-Release-DurinEditor`, MSVC 14.44.35207, `/O2 /Ob2 /DNDEBUG`,
Tracy off, threaded replay and one frame in flight. The RTX 3090 used
driver 616.64, Vulkan 1.4.351 and SDK 1.4.357.0. Both validation layers
were off, synchronization2 was on and split barriers were off.

Follow the [RDG async compute protocol](RenderingPerformanceBaseline.md#rdg-async-compute).
The standalone `VulkanAsyncComputeQualificationTests` run passed five tests.
All variants used warm pipelines and checked output parity and CPU probes.
Each size and variant had three rounds of 30 warm-up and 120 recorded
frames. The separate `VulkanRHIIntegrationTests` run passed 144 tests.
The local full log is `Build/async-rdg-release.log`. JUnit is under
`Build/NativeTestResults/Win64-Release-DurinEditor/VulkanAsyncComputeQualificationTests.xml`.
Recomputing the six metrics from 4,320 recorded tuples reproduced every
reported median and p95.

## Diagnostic observations

Times are microseconds. Each column takes the median of three run medians
except frame p95, which takes the median of three nearest-rank p95 values.
Independent medians need not add up. Hits count frames with positive
intersection out of 360. Side is the square texture width in pixels.

| Side | Policy | Frame | Frame p95 | Raster | Compute | Intersection | Gap | Outside | Hits |
| ---: | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 8 | Serial | 47.1 | 48.9 | 20.9 | 13.7 | 0.0 | 3.6 | 12.6 | 0 |
| 8 | Ordered | 422.4 | 11008.2 | 14.3 | 13.4 | 0.0 | 196.5 | 393.1 | 0 |
| 8 | Shared | 409.9 | 879.0 | 12.5 | 11.9 | 0.0 | 150.5 | 383.1 | 0 |
| 8 | Dedicated | 156.3 | 642.8 | 12.4 | 11.9 | 0.0 | 50.5 | 131.7 | 0 |
| 1024 | Serial | 606.3 | 609.0 | 299.0 | 293.5 | 0.0 | 3.6 | 13.4 | 0 |
| 1024 | Ordered | 986.7 | 8812.1 | 294.3 | 292.6 | 0.0 | 186.0 | 397.3 | 0 |
| 1024 | Shared | 916.9 | 3262.4 | 271.6 | 267.3 | 0.0 | 147.4 | 382.2 | 0 |
| 1024 | Dedicated | 697.7 | 3306.9 | 270.4 | 265.2 | 0.0 | 70.6 | 163.3 | 0 |
| 2048 | Serial | 15470.0 | 27735.4 | 1861.5 | 2469.8 | 0.0 | 5.2 | 20.9 | 0 |
| 2048 | Ordered | 2792.6 | 13100.3 | 991.3 | 991.4 | 0.0 | 240.3 | 495.8 | 0 |
| 2048 | Shared | 3169.5 | 11603.9 | 1801.8 | 2522.9 | 1412.3 | 0.0 | 342.2 | 353 |
| 2048 | Dedicated | 2384.1 | 3161.2 | 1067.2 | 1045.6 | 0.0 | 104.4 | 219.3 | 0 |

Serial used queue 0 in family 0 and recorded three batches with seven
transitions. Ordered and Shared used queues 0 and 1 in family 0 with four
batches, seven transitions and one fork and join. Only Shared had no path
from compute to raster. Dedicated used compute queue 1 in family 2 with
four batches, eight transitions and an ordered ownership transfer.

The 8×8 Shared control spent 383.1 µs outside the two windows, compared
with 12.6 µs for Serial. This includes cross-queue scheduling and submission
gaps. At 1024² the independent readers still had a median gap of 147.4 µs.
At 2048² their windows intersected in 353 frames. Both reader windows
lengthened relative to Ordered. The frame median also increased.

## Limits and decision

GPU utilization was already 58–81% before qualification. The 2048² Serial
run medians ranged from 5.01 to 17.13 ms. Variants ran sequentially, so
changing background work can distort both the median and the tail.
Timestamp windows include waits and preemption. They cannot prove simultaneous
shader occupancy or isolate individual barrier cost. No speedup, regression
or threshold is established. Repeat on an exclusive GPU and profile a
representative renderer frame before changing queue policy.

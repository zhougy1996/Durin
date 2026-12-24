# Vulkan queue scheduling — 2026-12-25

Summary: The coordinator can combine interleaved ready work and preserve launch order at an equal call count. Competing GPU load limits timing comparisons.

Last reviewed: 2026-12-25

## Protocol

Compare `9581d84ec43ac635754a1546580ca0627ea1e51a` with
`9aa34a99534b43b2603f6cbcbb233e7a9408289a` using the
[headless submission fixture](RenderingPerformanceBaseline.md#vulkan-submission-measurements).
Both used `DURIN_VULKAN_MINIMAL_SUBMITS=on` and
`DURIN_VULKAN_BATCH_TRANSITIONS=on`. The final scheduling policy also ran
with both switches off. Local log and JUnit stems under Build are
`coord-before`, `coord-stable` and `coord-reference` respectively.
`coord-after` captures an intermediate experiment with unconditional
queue draining. Only the final code implements the replay tie break.

Win64-Release-DurinEditor used MSVC 14.44.35207 /O2 /Ob2 /DNDEBUG,
threaded replay, Tracy off, synchronization2 on, split barriers off,
both validation modes off for timing, driver 616.64, Vulkan 1.4.351 and
SDK 1.4.357.0 on an RTX 3090. Each size and variant ran three rounds of
30 warm-up and 120 recorded frames with warm pipelines and one frame in
flight. The final code passed 149 integration and nine queue tests plus
five async qualification cases under each pair of switches.

## Launch order

The inline and threaded interleaving test records G0 C0 G1 C1 G2.
C0 waits for G0, C1 waits for an alias of G1 and G2 waits for C1.
The resulting three native calls contain [G0 G1], [C0 C1] and [G2],
with five submit infos and all three waits. A cycle after a ready prefix
rejects the entire plan before the first native call.

The default async graph still needs three calls, six infos and two waits.
The serial control keeps one call, one info and zero waits. For Shared,
the initial graphics call signals G1 and G2. Compute waits for G2 and
signals C1. The return call records raster at G3 without a compute wait,
joins at G4 waiting on C1 and ends at G5. Ordered and Dedicated wait on
C1 before raster. The probe checks reader timestamp locations as well
as the logical batch signals.

Unconditional draining moved G3 into the first Shared call. It saved
no calls and exposed a risk of launching compute too late. In Shared
2048 the reader intervals intersected in 341 of 360 original frames,
62 of 360 with unconditional draining and 0 of 360 with the tie
break. The runs were sequential under changing GPU contention. These
counts describe the observed workload and cannot establish causality.

## Host and device timing

Values are microseconds, median of round medians or of round p95 values.
Submit sums driver calls, gap sums host intervals between calls and frame
is the GPU span. Plan measures the final coordinator on the CPU before
native submission. The original build lacks this probe. All 14 common
metrics were recomputed from 8,640 frames. The new plan metric was also
checked from raw tuples in both final configurations.

| Variant | Size | Old submit | Old p95 | Old gap | Old frame | New submit | New p95 | New gap | New frame | Plan | Plan p95 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Serial | 8 | 42.8 | 95.7 | 0.0 | 45.5 | 33.1 | 53.1 | 0.0 | 35.6 | 1.10 | 1.60 |
| Serial | 1024 | 57.4 | 116.0 | 0.0 | 606.8 | 67.9 | 115.4 | 0.0 | 466.9 | 2.00 | 3.30 |
| Serial | 2048 | 108.4 | 185.2 | 0.0 | 4982.4 | 127.0 | 213.4 | 0.0 | 1895.0 | 3.80 | 6.00 |
| Ordered | 8 | 130.0 | 313.0 | 6.3 | 413.4 | 121.2 | 175.0 | 6.3 | 355.3 | 4.10 | 5.50 |
| Ordered | 1024 | 203.1 | 402.3 | 8.9 | 906.6 | 156.1 | 274.1 | 7.2 | 842.9 | 5.80 | 8.80 |
| Ordered | 2048 | 330.9 | 537.5 | 17.2 | 2729.0 | 216.7 | 360.4 | 9.2 | 2301.4 | 8.70 | 13.30 |
| Shared | 8 | 136.3 | 308.5 | 6.2 | 391.1 | 124.9 | 211.9 | 6.3 | 354.8 | 4.40 | 6.70 |
| Shared | 1024 | 199.5 | 350.5 | 8.5 | 910.5 | 153.1 | 224.8 | 7.2 | 801.0 | 5.70 | 8.20 |
| Shared | 2048 | 320.2 | 471.2 | 13.1 | 3226.8 | 215.2 | 340.6 | 8.7 | 2266.3 | 7.90 | 11.80 |
| Dedicated | 8 | 123.5 | 256.8 | 6.5 | 155.6 | 111.0 | 135.9 | 5.7 | 116.9 | 3.70 | 5.10 |
| Dedicated | 1024 | 197.7 | 320.7 | 8.5 | 663.3 | 120.6 | 178.4 | 6.2 | 590.6 | 4.20 | 5.70 |
| Dedicated | 2048 | 224.8 | 347.9 | 9.9 | 5768.4 | 175.8 | 279.9 | 8.3 | 2102.2 | 6.50 | 8.90 |

The final default async plans handled six payloads once per frame.
Plan medians ranged from 3.7 to 8.7 microseconds. The serial 2048
control also shifted from 4.98 to 1.90 ms, showing the runs are not
directly comparable.

## Shared 2048 repeatability

The first zero-overlap run warranted a repeat with each batching switch
isolated. These are successive processes of the same final executable.
The switch columns refer to minimal submits and transition batching.
Overlap counts frames with strictly intersecting reader timestamp
intervals. Each process passed all five qualification cases.

| Local stem | Minimal | Transitions | Infos | Waits | Overlap / 360 | GPU frame µs |
| --- | --- | --- | ---: | ---: | ---: | ---: |
| coord-stable | on | on | 6 | 2 | 0 | 2266.3 |
| coord-reference | off | off | 9 | 4 | 353 | 2796.3 |
| coord-repeat | on | on | 6 | 2 | 348 | 2552.1 |
| coord-nom | off | on | 6 | 2 | 351 | 2590.8 |
| coord-not | on | off | 8 | 3 | 348 | 2697.2 |
| coord-repeat2 | on | on | 6 | 2 | 352 | 2629.1 |

The outlier had 228 raster-first and 132 compute-first disjoint intervals.
The same nominal launch order allowed overlap on both default repeats.
Neither switch alone reproduced the outlier. Timestamp intersection
alone cannot quantify simultaneous GPU unit use or frame savings.
The device was already at 74% utilization and 89 °C before the original
run. Repeat on an idle GPU, alternate build order and measure compute
launch delay before making a throughput claim or changing the baseline.

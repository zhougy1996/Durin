# Vulkan cross-queue submission and wait analysis — 2026-12-24

Summary: The shared raster reader has no compute timeline wait. The fork and join still generate multiple submit infos. Preserve synchronization and measure payload boundaries before changing policy.

Last reviewed: 2026-12-24

## Reproduction and authority

Revision `826fe54111ec13f60027f64b5ada4b52271e53af` ran
`VulkanAsyncComputeQualificationTests` alone with the
[submission protocol](RenderingPerformanceBaseline.md#vulkan-submission-measurements).
The Win64-Release-DurinEditor build used MSVC 14.44.35207, /O2 /Ob2 /DNDEBUG,
Tracy off, threaded RHI, both validation modes off, synchronization2 on and
split barriers off. The RTX 3090 used driver 616.64, Vulkan 1.4.351 and
SDK 1.4.357.0. Background GPU utilization reached 58% before testing.
This is a diagnostic run. No performance gate or policy change follows.

The local log is `Build/async-submit-release.log`. The JUnit file is
`Build/NativeTestResults/Win64-Release-DurinEditor/VulkanAsyncComputeQualificationTests.xml`.
All five cases passed. Recomputing medians and p95 for all 14 timing metrics
from 4,320 paired frames reproduced the log. Each of three rounds used 30
warm-up and 120 recorded frames per variant and size with warm pipelines.
Separate correctness runs passed 144 Vulkan integration and nine queue tests.
The split test now follows the same resource batch from producer epilogue
to consumer prologue and verifies its buffer handoff and copied bytes.

## Native queue evidence

Counts were constant across all recorded frames. The instrumented graph
includes two frame markers and a drain. Each native call can carry several
submit infos with individual semaphore dependencies.

| Policy | RDG batches | Native calls | Submit infos | Timeline waits | Numerically covered |
| --- | ---: | ---: | ---: | ---: | ---: |
| Serial | 3 | 1 | 1 | 0 | 0 |
| Ordered | 4 | 3 | 9 | 5 | 3 |
| Shared | 4 | 3 | 9 | 4 | 1 |
| Dedicated | 4 | 3 | 8 | 4 | 1 |

The first inspected Shared frame used graphics G and compute C in family 0.
Numbers denote queue-local timeline values. All four waits used ALL_COMMANDS.

| Call | Submit info signals | Opposite queue waits in order | Observed endpoints |
| --- | --- | --- | --- |
| Graphics | G1, G2 | none, none | Producer batch ends at G2 |
| Compute | C1, C2, C3 | G2, G1, none | Compute timestamps end at C2. The logical compute batch ends at C3 |
| Graphics | G3, G4, G5, G6 | none, C2, C3, none | Raster ends at G3. The epilogue ends at G5 |

Ordered adds a C3 wait to G3. Dedicated uses compute family 2. Its G3
waits for C2 and G4 waits for C3. Requiring G3 to wait for the entire
compute batch would misclassify a valid resource handoff. The timing query
end payload provides the missing link. The Shared reader can start before
compute finishes, even though the same native call includes the join.

## Timing observations

All entries are microseconds. Report the median of three round medians or
the median of three nearest-rank p95 values. Columns are independent.
G, C and G return are host call durations. Between is the sum of host gaps.
Idle is the explicit post-submit device drain. Pub is host publication wait.
The final three columns are GPU reader gap, intersection and graph span.

| Policy | Side | Submit | Submit p95 | G | C | G return | Between | Between p95 | Idle | Pub p95 | Gap | Overlap | Frame |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Serial | 8 | 18.3 | 31.1 | 18.3 | 0.0 | 0.0 | 0.0 | 0.0 | 99.1 | 0.0 | 3.4 | 0.0 | 35.0 |
| Serial | 1024 | 25.7 | 40.0 | 25.7 | 0.0 | 0.0 | 0.0 | 0.0 | 570.5 | 0.0 | 3.5 | 0.0 | 502.2 |
| Serial | 2048 | 33.9 | 64.2 | 33.9 | 0.0 | 0.0 | 0.0 | 0.0 | 2489.7 | 15.9 | 3.7 | 0.0 | 2347.4 |
| Ordered | 8 | 76.0 | 134.5 | 28.2 | 24.1 | 19.5 | 3.4 | 5.3 | 362.0 | 0.0 | 157.5 | 0.0 | 355.8 |
| Ordered | 1024 | 88.3 | 175.0 | 38.5 | 27.2 | 23.9 | 4.2 | 9.4 | 890.1 | 0.0 | 161.4 | 0.0 | 868.5 |
| Ordered | 2048 | 112.4 | 239.1 | 52.1 | 32.5 | 23.5 | 4.9 | 11.4 | 2786.5 | 27.6 | 182.7 | 0.0 | 2707.7 |
| Shared | 8 | 81.0 | 171.7 | 36.7 | 22.8 | 22.7 | 3.6 | 7.7 | 416.0 | 0.0 | 151.3 | 0.0 | 389.2 |
| Shared | 1024 | 106.8 | 243.2 | 52.5 | 28.5 | 24.8 | 4.4 | 10.7 | 1219.0 | 0.0 | 153.5 | 0.0 | 951.6 |
| Shared | 2048 | 153.7 | 263.2 | 77.2 | 37.9 | 27.6 | 5.6 | 12.9 | 11530.2 | 0.0 | 0.0 | 1919.6 | 10870.6 |
| Dedicated | 8 | 77.3 | 196.7 | 35.9 | 25.0 | 18.1 | 3.3 | 8.4 | 161.7 | 0.0 | 43.2 | 0.0 | 136.5 |
| Dedicated | 1024 | 116.6 | 190.7 | 48.8 | 30.8 | 26.9 | 5.4 | 9.4 | 721.1 | 0.0 | 47.4 | 0.0 | 690.9 |
| Dedicated | 2048 | 126.0 | 224.4 | 66.6 | 33.8 | 18.8 | 4.6 | 9.8 | 6203.1 | 0.0 | 60.7 | 0.0 | 6040.3 |

No observed device idle, direct queue wait or publication block preceded a
later submit in a measured frame. Direct queue wait time stayed zero. This
does not exclude blocking inside the driver. The RHI interrupt thread can
wait independently. The 1024² Shared host gap was 4.4 µs and its GPU gap
was 153.5 µs. Host submission cadence alone cannot explain GPU scheduling
from these two clocks. The probe does not align the host and GPU epochs or
measure driver queue residence. Device idle includes waiting for work already
submitted. Adding that time to the GPU span would double-count work.

## Architecture and next experiment

UE 5.8 VulkanRHI `ProcessSubmissionQueue` distributes payloads to queue FIFOs.
`SubmitQueuedPayloads` checks producer readiness and computes maximum timeline
wait values per source queue for profiling. Its optional minimal submits
path checks intervening waits, signals, timing and movable sync points before
moving command buffers. Durin validates the dependency graph before accepting
any producer, preserves FIFO and groups adjacent payloads by physical queue
in `SubmitNative`. It already reduces duplicate source timelines within
one submit info. The observed decreasing waits cross submit info boundaries.

Investigate phase changes in `FVulkanCommandListContext::GetPayload` first.
Moving back from Signal to Execute or Execute to Wait seals the prefix.
Trace which resource release and execution edge caused each seal. Compare
the C1 wait for G2 and the subsequent C2 wait for G1. Treat coverage as a
candidate only. Before coalescing, prove equivalent execution and memory
scopes, preserve ownership transfers and every externally visible signal,
and keep timing, retirement and failure publication attached to the correct
payload. Compare on an exclusive GPU with identical instrumentation.
Do not narrow the wait stage mask or enable async compute globally from
this observation.

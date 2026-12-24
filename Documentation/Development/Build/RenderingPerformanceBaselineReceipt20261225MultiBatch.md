# Vulkan multi-batch submission — 2026-12-25

Summary: The RHI owner admitted dependent requests ahead of native acceptance. Worker-side planning retained the original queue waits. The drained RDG fixture measures handoff costs only.

Last reviewed: 2026-12-25

## Submission boundaries

Revision `60dd80531cbb28117b4033c8bca735b70b47cd7a` uses the
[device submission inbox](../../Runtime/Rendering/RHI/VulkanMemoryAndGPUCompletion.md#submission-thread).
Debug and Release passed 151 Vulkan integration and nine queue qualification
tests. Release also passed both suites with the process worker switch off.
The concurrency cases explicitly override the switch where needed.

- The producer gate paused graphics acceptance after driver return. RHI
  replay admitted eight consumers before releasing the gate. Peak waiting
  depth reached eight. All nine plans ran on the worker. Each compute
  submit waited on the graphics timeline at the producer's accepted value.
  With direct submission the same test observed zero worker plans.
- A missing producer at close and a cross-batch cycle both failed without
  accepting the consumer. The same device then accepted 24 dependent
  graphics batches followed by a compute producer carrying the requested
  logical alias. One validated plan dispatched those 25 payloads in two
  native calls and completed the consumers in FIFO order.
- These cases exercise detached native batches. Portable validation keeps
  its existing rules for logical dependencies. The eight-entry inbox
  bounds waiting requests. The active set can grow behind a missing
  producer and hold back unrelated work until producer arrival or drain.

## Reproduction

Run `VulkanAsyncComputeQualificationTests` under Win64-Release-DurinEditor
with one test job and the [submission protocol](RenderingPerformanceBaseline.md#vulkan-submission-measurements).
Keep threaded RHI, interrupt processing, minimal submits and transition
batching enabled. Set `DURIN_VULKAN_SUBMISSION_THREAD` to on, off, off,
on in separate processes. Local log and JUnit stems under Build are
`multi-on`, `multi-off`, `multi-repeat-off` and `multi-repeat-on`.
Each process passed five cases. Each size and variant ran three rounds
of 30 warm-up and 120 measured frames. Recomputing 18 metrics from
17,280 frames reproduced the reported round medians and p95 values.

The RTX 3090 used driver 616.64, Vulkan 1.4.351 and SDK 1.4.357.0.
MSVC 14.44.35207 used /O2 /Ob2 /DNDEBUG. Tracy, split barriers and
both validation modes were off for timing. Synchronization2 was on.
Pipelines were warm with one frame in flight.

## Drained frame diagnostics

Each frame produced one plan. Worker runs recorded exactly one dequeue
and one worker plan. Direct runs recorded zero of each. Serial used one
native call and one info with no waits. All asynchronous variants used
three calls, six infos and two waits, with reader launch order preserved.

Values are microseconds. Each cell shows the median of round medians in
the first and reverse-order pair. Inbox p95 uses the median of round
p95 values. Inbox measures accepted enqueue to worker dequeue. Schedule
covers successful preflight and ordering. Launch covers plan completion
to first driver entry. Join includes overlapping worker time. Frame is
the GPU interval. The previous thread receipt used a different launch
boundary because scheduling took place before handoff.

| Variant | Size | Inbox | Inbox p95 | Schedule off | Schedule on | Launch on | Join on | Frame off | Frame on |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Serial | 8 | 5.1 / 5.4 | 6.3 / 8.5 | 0.4 / 0.5 | 0.7 / 1.4 | 0.6 / 0.9 | 28.8 / 33.4 | 34.9 / 35.3 | 35.2 / 35.4 |
| Serial | 1024 | 5.6 / 5.4 | 7.3 / 7.4 | 0.7 / 0.8 | 1.2 / 1.4 | 1.0 / 1.0 | 39.7 / 39.1 | 500.5 / 460.0 | 500.4 / 500.0 |
| Serial | 2048 | 9.6 / 7.4 | 16.8 / 18.2 | 1.2 / 1.1 | 2.2 / 2.2 | 1.7 / 1.5 | 70.3 / 59.0 | 1835.8 / 1857.8 | 1817.1 / 1861.6 |
| Ordered | 8 | 5.4 / 5.2 | 6.7 / 6.4 | 2.1 / 1.7 | 2.6 / 2.5 | 1.0 / 1.0 | 71.7 / 69.0 | 324.2 / 323.1 | 321.0 / 323.2 |
| Ordered | 1024 | 8.0 / 6.9 | 12.2 / 10.6 | 2.6 / 2.4 | 4.0 / 3.4 | 1.5 / 1.4 | 112.5 / 98.2 | 746.3 / 749.3 | 753.4 / 754.5 |
| Ordered | 2048 | 11.3 / 9.1 | 19.3 / 17.0 | 4.6 / 4.0 | 6.0 / 4.9 | 2.4 / 2.0 | 164.1 / 132.7 | 2140.2 / 2142.6 | 2128.1 / 2146.1 |
| Shared | 8 | 5.4 / 5.4 | 6.7 / 7.4 | 1.9 / 1.9 | 2.0 / 2.3 | 0.9 / 1.1 | 66.1 / 70.5 | 318.4 / 319.3 | 315.7 / 318.6 |
| Shared | 1024 | 6.3 / 6.7 | 9.3 / 10.6 | 2.4 / 2.6 | 2.7 / 3.2 | 1.2 / 1.6 | 83.2 / 98.9 | 743.6 / 750.7 | 739.1 / 746.0 |
| Shared | 2048 | 6.6 / 9.7 | 11.5 / 17.7 | 3.7 / 3.3 | 3.5 / 4.6 | 1.5 / 2.2 | 95.1 / 144.4 | 2377.4 / 2370.5 | 2346.0 / 2383.1 |
| Dedicated | 8 | 5.2 / 5.2 | 6.3 / 6.8 | 1.7 / 1.7 | 1.7 / 1.8 | 0.8 / 0.9 | 59.6 / 61.6 | 107.6 / 108.1 | 105.9 / 109.5 |
| Dedicated | 1024 | 6.3 / 5.9 | 8.5 / 10.3 | 2.1 / 2.2 | 2.4 / 2.9 | 1.0 / 1.5 | 74.1 / 76.6 | 541.2 / 541.0 | 533.0 / 538.9 |
| Dedicated | 2048 | 10.2 / 8.9 | 16.8 / 14.2 | 2.2 / 3.4 | 4.7 / 4.1 | 1.9 / 2.0 | 133.2 / 115.6 | 1929.0 / 1937.6 | 1920.5 / 1965.3 |

This workload drains after every frame. It cannot show the throughput
of multiple in-flight batches. Measure continuous replay with several
independent primary collections per frame and record backpressure,
time parked on missing producers and peak retained payload bytes before
changing capacity or making a frame-time claim.

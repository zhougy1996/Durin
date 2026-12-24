# Vulkan payload grouping — 2026-12-24

Summary: Grouping reduced native submit infos and timeline waits while preserving command buffer counts and reader ordering. GPU contention leaves latency open.

Last reviewed: 2026-12-24

## Reproduction

Revision `4f36c80f5864af5476bd298353fa96ed3d7ac900` ran
`VulkanAsyncComputeQualificationTests` with
`DURIN_VULKAN_MINIMAL_SUBMITS=on` then `off` in separate processes using
the [same executable and workload](RenderingPerformanceBaseline.md#vulkan-submission-measurements).
The Win64-Release-DurinEditor preset used MSVC 14.44.35207, /O2 /Ob2 /DNDEBUG,
Tracy off, threaded replay, synchronization2 on, split barriers off and
both validation modes off for timing. The RTX 3090 used driver 616.64,
Vulkan 1.4.351 and SDK 1.4.357.0. Each variant and size ran three rounds of
30 warm-up and 120 recorded frames with warm pipelines and one frame in flight.
Local logs and JUnit files are `Build/payload-on.log`, `Build/payload-on.xml`,
`Build/payload-off.log` and `Build/payload-off.xml`.

The five qualification cases passed in both runs. Recomputing the 14
metrics from 8,640 recorded frames reproduced the round medians and p95.
Separate runs of `VulkanRHIIntegrationTests` and `VulkanQueueQualificationTests`
passed 147 and nine cases respectively under both process settings. The
group retirement case explicitly exercises both policies in inline and
threaded replay. Failure coverage uses an isolated queue timeline with
aliased points. No physical device loss was induced.

## Structural results

Arrows compare reference to grouped. The number of native calls stayed
constant. All three inspection frames per variant kept the same command
buffer counts per call and the same reader ordering. Counts of infos and
waits were stable across all measured frames.

| Variant | Calls | Command buffers by call | Submit infos | Timeline waits | Covered waits left |
| --- | ---: | --- | --- | --- | --- |
| Serial | 1 | 1 | 1 → 1 | 0 → 0 | 0 → 0 |
| Ordered | 3 | 2 / 3 / 4 | 9 → 7 | 5 → 2 | 3 → 0 |
| Shared | 3 | 2 / 3 / 4 | 9 → 8 | 4 → 3 | 1 → 0 |
| Dedicated | 3 | 2 / 3 / 3 | 8 → 7 | 4 → 3 | 1 → 0 |

In Shared the first compute wait covers the later lower graphics value.
The two command buffers share one compute signal. The raster reader still
has no compute wait. The join waits first for the compute reader and then
for the later batch signal. Combining these two waits would bring a stronger
dependency forward. Ordered already waits for the batch signal before raster,
so it can omit both later waits.

The implementation follows UE 5.8 VulkanRHI's minimal submission boundary
checks. Durin keeps payload ownership and FIFO retirement separate from
native grouping. A single completion value publishes all group members
after the tail retires. The [completion contract](../../Runtime/Rendering/RHI/VulkanMemoryAndGPUCompletion.md#completion-domains)
describes the protected boundaries and wait coverage rules.

## Diagnostic timing

Microseconds, median of round medians or of round p95 values. Submit is
total host time inside native queue submissions, gap is host time between
calls, and frame is the GPU graph span. The observer and frame drain were
identical across policies.

| Variant | Side | Off submit | Off p95 | Off gap | Off frame | On submit | On p95 | On gap | On frame |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Serial | 8 | 22.4 | 41.9 | 0.0 | 39.1 | 29.8 | 57.3 | 0.0 | 38.4 |
| Serial | 1024 | 33.6 | 83.0 | 0.0 | 600.4 | 35.7 | 80.2 | 0.0 | 571.8 |
| Serial | 2048 | 58.9 | 121.2 | 0.0 | 4905.6 | 54.8 | 142.5 | 0.0 | 4843.0 |
| Ordered | 8 | 96.6 | 194.4 | 5.6 | 392.8 | 78.6 | 185.9 | 4.4 | 369.9 |
| Ordered | 1024 | 128.6 | 230.7 | 6.6 | 914.8 | 94.5 | 202.4 | 5.4 | 907.1 |
| Ordered | 2048 | 156.5 | 255.0 | 8.5 | 5745.8 | 115.3 | 219.9 | 6.4 | 6525.2 |
| Shared | 8 | 83.5 | 183.5 | 4.4 | 380.6 | 110.0 | 180.7 | 4.6 | 356.9 |
| Shared | 1024 | 105.1 | 232.1 | 4.7 | 931.8 | 126.3 | 219.4 | 6.8 | 896.2 |
| Shared | 2048 | 175.7 | 278.2 | 6.8 | 6548.8 | 172.2 | 288.9 | 8.2 | 10847.6 |
| Dedicated | 8 | 118.2 | 192.9 | 6.1 | 126.2 | 68.4 | 173.5 | 3.7 | 125.8 |
| Dedicated | 1024 | 194.7 | 319.9 | 8.0 | 739.7 | 79.3 | 184.7 | 4.0 | 689.8 |
| Dedicated | 2048 | 143.1 | 274.7 | 5.4 | 5692.4 | 118.7 | 244.5 | 5.5 | 6484.2 |

GPU utilization was 32% before the grouped run and 66% before the reference.
Both ran on a shared desktop. The 2048² Shared graph took 10.85 ms with
grouping and 6.55 ms without it. The 1024² comparison went the other way.
The structural reductions are reproducible in this fixture. A performance
decision requires an exclusive GPU, alternating order and renderer frames.
Async compute remains opt-in. The next experiment should separate queue
handoff and batch completion costs without weakening the join.

# PSO Precache Throughput Plan

Summary: Reduce Vulkan pipeline eviction and RHI scheduling costs under sustained material PSO requests while preserving shared compilation, draw priority and resource lifetime.

Last reviewed: 2026-12-25

Status: Active
Completed:

## Current Status

Stage 3A–3C shipped in `a683df327`. Start with Stage 0 on the target machine.
No Stage 4 implementation has landed. The previous timing probes and experimental
capacity override were removed. The restored `MeshPSOPrecacheVulkanTests` passed
8/8 on Windows. The logical cache, shared pending compilation and native cache
still have separate responsibilities.

The source machine used Win64 Debug Vulkan. The parent `12ba3bcf3` has the
same tree as `7acadd036`. These historical medians guide investigation only.
They are neither portable thresholds nor acceptance evidence for the next run.
Raw samples stay under the original checkout's ignored `Build/PSOProfile/`.

| Material requests | All work before Stage 3 (ms) | All work after Stage 3 (ms) | After, eviction (ms) | Dispatch (ms) | Native lookups (ms) | Vulkan API (ms) |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 64 | 199 | 192 | 129 | 2 | 5 | 4 |
| 256 | 788 | 782 | 517 | 21 | 22 | 16 |
| 1024 | 3027 | 3269 | 2018 | 270 | 86 | 66 |
| 4096 | 11979 | 16077 | 7880 | 4174 | 365 | 270 |

At 4096 requests, admission fell from 10.85 s to 7.23 s and repeat hits from
2.50 s to 40 ms. Peak queue depth grew from 1370 to 5990. The worker scanned
36.6 million queue entries for 12,288 native calls. A 512-slot diagnostic run
reduced eviction selection to 1.69 s and total time to 6.98 s, while native calls
increased to 12,356. Capacity changes also affect reuse and scheduling. Keep
the production graphics capacity at 2048 for all optimization comparisons.

## Goal

Reduce required-ready latency and time to finish all work at fixed capacity.
Preserve the Stage 3 admission and repeat-hit gains. VulkanRHI owns native
retention. RHI owns scheduling, shared work and completion. Keep material
collection, command-list prerequisites, concurrency and driver cache policy
unchanged for the first comparison. See [pipeline cache and binding](../Runtime/Rendering/Pipeline/RendererResourceRecovery.md#pipeline-cache-and-binding)
and [material requests](../Runtime/Rendering/Pipeline/LoadPreparation.md#material-requests).

## Implementation Stages

### Stage 0: Establish a local baseline

- [ ] Record revision, CPU, GPU, driver, preset, validation settings, cache
  capacity and driver cache state. Follow [build guidance](../Agents/BuildAndRun.md),
  [test selection](../Agents/Testing.md) and [timing isolation](../Development/Build/NativeTestQualification.md#performance-qualification-and-concurrent-agents).
  Mark runs without exclusive quiet GPU access as diagnostic.
- [ ] Measure the unoptimized Stage 3 tree first. Repeat on `12ba3bcf3` only
  when investigating Stage 3 itself. Use the same host, build and workload for
  both sides of each change. Retain the new raw samples and CPU log under
  `Build/` or in a retrievable CI artifact.
- [ ] Confirm which operation dominates at 1024 and 4096. Check a representative
  optimized build before generalizing Debug iterator costs to production.
  Record changed priorities here before proceeding if the ranking changes.

### Stage 1: Replace full-map victim selection (4A)

- [ ] In `VulkanRHI/Private/VulkanPipeline.cpp`, inspect `FindReadyPipeline`,
  `GetOrCreatePipeline`, trimming and shutdown. Maintain recency under the
  existing map lock for graphics and compute. Use stable nodes for constant-time
  touch and unlink. Avoid storing iterators invalidated by map growth.
- [ ] Search a bounded number of oldest candidates for a cache-only owner.
  Fall back to the oldest cache reference when the window is pinned. Document
  the changed preference versus exhaustive search and measure native recreations.
  Eviction must leave externally owned pipelines usable.
- [ ] Preserve the creator-lock recheck, capacity reservation, failure rollback
  including recency, metadata accounting and shutdown. Keep native creation
  outside the map lock. Cover hit promotion, pinned tails, all pinned, failed
  creation, trimming, rehash and concurrent same-key misses in
  `VulkanRHIIntegrationTests`.
- [ ] Repeat Stage 0 at 2048 slots. Verify bounded candidate visits as capacity
  grows and report eviction time per miss, hit rate, native calls, backlog,
  required-ready and total times. Explain any regression or revise the policy
  before moving on. Commit this change independently.

### Stage 2: Reassess queue scheduling after eviction changes (4B)

- [ ] Compare the 4A result to Stage 0. If queue selection is within run-to-run
  noise, record a deferral and retain the current queue. Otherwise optimize
  `FPipelineCompileQueue::FState::Drain` in `RHI/Private/RHIPipelineCreation.cpp`.
- [ ] If needed, use an indexed priority heap ordered by priority then original
  submission sequence. Update queued entries on promotion. Avoid a full rebuild
  on each boost and avoid comparing concurrently changing atomic priorities.
  Do not retain the device through completed handles.
- [ ] Verify monotonic boosts, original FIFO order after promotions, no active
  preemption, dropped-handle reattachment, single native creation, cancellation,
  shutdown and command-list dependencies in `RHIPipelineCreationTests` and
  `RHICommandListTests`. Compare dispatch time, lock waits and queue residence
  at unchanged worker count against 4A.

### Stage 3: Account for remaining backend work and close (4C)

- [ ] If the residual worker cost remains material, split dependency and layout
  acquisition, object setup, creator lock, insertion and resource release.
  Report the dominant remaining cost. Defer parallel driver creation or changes
  to shared compilation until supported by separate evidence.
- [ ] Run affected integration cases in `MeshPSOPrecacheVulkanTests`,
  `StaticMeshRenderPreparationVulkanTests` and `VulkanRHIIntegrationTests`.
  Verify identical collected coverage, required completion, optional behavior,
  repeat request identity and valid live pipelines. Reuse applicable
  [passing results](../Agents/Testing.md#choose-execution).
- [ ] Compare final and baseline distributions at all sizes. Investigate changes
  outside observed noise in small batches, repeat hits, native work and memory.
  Record the tested revisions, results, unresolved risks and raw artifact
  location. Remove temporary probes, rebuild the affected tests, verify normal
  capacity and update the owning runtime contracts before closing.

## Reproduction protocol

Create a temporary `FMeshPSOPrecacheVulkanTests.ChainScale` case in
`Engine/Tests/Native/EngineTests/Private/MeshPSOPrecacheVulkanTests.cpp`.
Run it in isolation using the single-case selection in the test workflow.
Use the same timing boundaries on both revisions. The case and probes are
absent from a normal checkout.

1. Prepare the accepted default material, local static mesh factory and renderer
   configuration outside the timer. Use a fresh material request manager for
   each batch and one device across the run. Start a layout counter at 1.
2. Run sizes 64, 256, 1024 and 4096, descending for warm-up and alternating
   ascending and descending for five measured rounds. Before each round require
   ten one-second CPU samples with mean ≤15% and maximum ≤25%. Log batch CPU too.
3. Increment the counter before each group of four inputs. Add four times
   `counter % 128` to the position stride and four times `counter / 128`
   (integer division) to both tangent stream strides. Toggle wireframe with
   bit 0 and shadow casting with bit 1. Keep all handles through a second pass.
4. Time manager admission through real `CollectPSOPrecacheData`, required
   readiness via `Pump`, then zero `UnfinishedRequests` including optional work.
   Poll at 1 ms. All three are cumulative from first admission. Measure repeat
   hits separately and verify matching IDs. The scope excludes asset loading,
   source shader compilation, draw submission and GPU execution.
5. Separate queue residence P50/P95, lock waits and selection plus dequeue.
   Count scanned entries, peak queue, backlog at admission end, native calls
   and evictions. Time both front-end and worker map lookups, victim selection
   plus extraction, and the exact `createGraphicsPipelines` call. Track worker
   creation residual separately. Producer and worker overlap. Never add their
   totals or sum individual queue waits to estimate wall time.
6. Report per-size median and nearest-rank P95 (maximum of five), plus raw
   counts and ranges. On the original configuration each request averaged
   11 descriptions. Investigate differences in supported passes or wireframe
   before comparing machines. A 512-slot run is optional sensitivity analysis.

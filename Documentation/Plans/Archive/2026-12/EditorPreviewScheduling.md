# Editor Preview Scheduling Plan

Summary: Remove rendering and GPU readback from package saving and schedule generated previews through the editor pool.

Last reviewed: 2026-12-27

Status: Archived
Completed: 2026-12-27

## Current Status

P2 of [Asset Production and Persistence](../../../Roadmaps/Archive/2026-12/AssetProductionAndPersistence.md)
is complete after [bounded package saving](BoundedPackageSaving.md).

## Goal

Keep authored thumbnails durable. Package capture must not require a renderer,
compilation completion, a render flush or preview readback. Preserve the v18
format and reuse the editor pool, cache and catalog change journal.

## Implementation Stages

### Stage 0: Decouple generated previews from saving

- [x] Retire synchronous thumbnail production and its save-only dirty tracking.
- [x] Regenerate missing and stale previews through the existing pool and
  verify custom images after editor save and reload.
- [x] Follow [build](../../../Agents/BuildAndRun.md) and [test](../../../Agents/Testing.md)
  guidance. Compare the ten-mesh Release workload to P0 and a fresh P1
  control, recording CPU and GPU load. Require zero preview submissions and
  readbacks by save, independent of elapsed time.

## Ownership and compatibility

UE 5.8 UnrealEd `AssetThumbnail.cpp` around lines 2112 and 2267 processes
requests in the pool and distinguishes loaded from unloaded assets.
`UnrealEdSrv.cpp` around line 481 can still call
`GenerateThumbnailForObjectToSaveToDisk`. Durin adopts the pool boundary
and deliberately removes this synchronous save behavior. The change applies
to single saves as well as bulk saving. No extra worker, writeback pass,
frame pump or package format is required.

The [shared editor pool](../../../Editor/Architecture/Assets/AssetThumbnails.md#persistence-corruption-and-shutdown)
uses its existing bounded admission, renderer polling and asynchronous
readback. A nonempty store root enables cache reuse. Use
`DerivedDataCache/AssetThumbnails` for rendered assets so ordinary source
images retain their own index. Visible requests and journal prefetch
both use this pool. Cache writes can be skipped at capacity. Missing images
regenerate on demand. A generated preview never marks a package dirty.

The v18 package image lacks origin metadata. Preserve all embedded bytes,
including legacy automatic images that may now be stale. Automatically
discarding those images could destroy custom thumbnails. Any future migration
requires an explicit replacement decision or reliable provenance.

## Measurements

Windows x64 MSVC, `Win64-Release-DurinEditor`, RTX 3090 Vulkan. Follow the
[profiling protocol](../../../Development/Build/Profiling.md#asset-production-baselines).
P0 used three disconnected runs. P1 at `c3da34002` and the P2 candidate used
five fresh processes each. Repeat P2 five times after observing higher CPU
load. No samples were discarded. All times are medians in milliseconds for
ten tetrahedra. Engine creates the files first. Cold and warm are consecutive
editor resaves. In P2 the pool prepares all ten display textures between
saves. The warm pass has ready previews in memory. In P0 and P1 the cold
save embedded the images and warm saves serialized those bytes again.

| Series | Engine | Cold editor | Warm editor | Separate pool | CPU % | GPU % | SM MHz |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| P0 | 166.82 | 420.27 | 148.00 | inside save | unknown | unknown | unknown |
| P1 control | 45.38 | 159.67 | 33.63 | inside save | 19.4 | 8.5 | 1,125 |
| P2 first five | 57.30 | 46.31 | 51.54 | 137.70 | 43.5 | 7 | 1,755 |
| P2 repeat | 52.92 | 34.62 | 35.28 | 131.00 | 21.65 | 13 | 1,140 |
| P2 all ten | 55.72 | 36.99 | 38.27 | 134.23 | | | |

P2 cold calls ranged from 32.92 to 68.73 ms. The warm median remained
above P1, especially in the busier first series. Rendering still takes time.
Cold savings compared with P0 include the P1 persistence changes. These
diagnostic samples do not establish GPU throughput or a frame-time bound.
System CPU comes from GetSystemTimes deltas, GPU utilization and SM clocks
from nvidia-smi at roughly 200 ms intervals. Use the median of each test's
samples, then the series median. Estimate each process window from the JUnit
file write time and test duration. Three to six samples per process describe
host load only. Individual saves are shorter than the sampling interval.

The independent Tracy evidence distinguishes scheduling from load. P0
`preview-trace-20261227-131640` contains ten generation zones, ten Vulkan
readback copies and ten publications inside the cold editor interval.
`p2-trace-20261227-143239` contains ten commits per editor interval and
zero readback copies or publications in either interval. The ten copies
and publications still occur during the separate pool pass. See ignored
`Build/AssetProductionBaselines/` and `Build/EditorPreviewScheduling/`
with `P1`, `P2` and `P2-repeat` logs, JUnit, load CSVs and separate traces.

## Validation

The Release batch passed ThumbnailTests, MaterialThumbnailTests,
TextureThumbnailTests, StaticMeshThumbnailTests, EditorOperationTests,
AssetPackageTests, ContentBrowserDataTests and EditorHostToolTests.
ThumbnailVulkanTests passed on rerun after correcting the fixture that
expected every optional cache write to succeed. The earlier run stored
nine files. Verify all ten display publications and readbacks, account for
skipped writes and reject failures. Existing material capture tests cover
lighting without a save-specific rendering path. The shared pool test
exercises a stalled renderer, post-save generation, property edits and
unchanged package timestamps. The custom image test unloads and reloads
the saved package and compares exact encoded bytes.

Receipts are under `Build/NativeTestResults/Win64-Release-DurinEditor/`
in `batch-a39e239c880f.xml` and `ThumbnailVulkanTests.xml`.

# Native Test Selection and Granularity

**Status:** Open

**Last reviewed:** 2026-12-17

## Scope And Verdict

Serialized GPU work still dominates warm RHI verification. The
[NativeTestRuntime plan](../Plans/NativeTestRuntime.md) covers fixture lifetime
and the removal of Git-based selection. The measurements below describe
historical workloads. Use explicit selections for new comparisons.

## Timing Follow-up

Use the [case timing report](../Development/Build/NativeTests.md#case-timings)
from the ordinary Vulkan integration selection. The
[GoogleTest listener](../../Engine/Tests/NativeTestSupport/Private/NativeTestSupport.cpp)
records host wall time and the [DevTool collector](../../Tools/DurinDevTool/durin_dev_tool/build/native_test_timing.py)
retains each case and separate suite samples. The same-process runs below
used Win64 Debug DurinEditor with the existing resource locks.

Two runs of `@backend=vulkan,kind=integration` passed the same 200 cases
in 14 targets. CTest wall times were 158.18 s and 152.52 s, excluding builds.
The second run added suite-level and finer import and rendering samples.
These observations do not establish a speedup.

The final report recorded 199 RHI initializations (20.74 s) and 199 exits
(16.26 s), including one shared pair for SkyBox. Of 143.93 s between case
callbacks, 64.09 s remained outside named phases. Keep that time separate
from suite and process costs. Times below are rounded host seconds.

| Target | Cases | Summed case time | RHI pairs | Init + exit | Other measured costs |
| --- | ---: | ---: | ---: | ---: | --- |
| VulkanRHIIntegrationTests | 117 | 27.70 | 111 | 20.48 | Dynamic offsets alone used 2.24 s in 12 pairs out of 2.55 s |
| StaticMeshRenderPreparationVulkanTests | 32 | 32.88 | 36 | 5.88 | 721 geometry view attempts took 15.02 s, 35 asset compilation waits took 2.86 s |
| ThumbnailVulkanTests | 25 | 20.64 | 25 | 4.09 | Fixture setup and teardown excluding RHI took 1.55 s and 1.29 s |
| VolumetricCloudSceneVulkanTests | 2 | 15.90 | 2 | 0.51 | 204 cloud view attempts took 13.73 s |
| SceneImportVulkanTests | 2 | 9.89 | 2 | 0.63 | Initial import took 1.77 s and the PBR baseline block took 3.13 s |

The six explicitly timed pending retries took 0.14 s across the measured
view loops. Completed attempts also include warmup, rendering and readbacks.
The static mesh custom data case spent 4.99 s of 6.05 s in 53 geometry
view attempts. The world snapshots case spent 1.86 s of 2.47 s in just
two asset compilation waits. The latter is a focused candidate for comparing
shader and asset reuse without changing any image comparisons.

### Interpretation

- [Public RHI conformance](../../Engine/Tests/Native/VulkanRHITests/Private/VulkanPublicRHIConformanceTests.cpp)
  checks two descriptor validation policies, three resource variants and two
  execution modes. All twelve combinations must retain coverage. Only the
  resource variant varies independently of the two process settings.
  The fixture now checks the descriptor creation delta per variant and
  keeps each policy and execution mode on its own device.
- [Static mesh preparation](../../Engine/Tests/Native/EngineTests/Private/StaticMeshRenderPreparationVulkanTests.cpp)
  deliberately cycles the device eight times in
  `RepeatedVulkanInitializationPreservesDiagnostics`. Its contract requires
  those repetitions. Separate this coverage from rendering and pixel checks
  when evaluating test granularity.
- [Thumbnail setup](../../Engine/Tests/Native/EngineTests/Private/ThumbnailVulkanTests.cpp)
  creates a fresh mount registry and renderer per case. Its cleanup collects
  garbage and unloads preview assets. A shared device would need evidence
  that stale resources cannot escape between cases.

### T3 Vulkan fixture measurements

Two direct Win64 Debug runs of `VulkanRHIIntegrationTests` on the same host
gave the following results. Wall time excludes the build. Single runs
include driver and scheduling variation.

| Run | Passed cases | RHI pairs | Init + exit | Wall time |
| --- | ---: | ---: | ---: | ---: |
| Before | 117 | 111 | 20.49 s | 28.28 s |
| After | 116 | 94 | 16.76 s | 24.37 s |

- Dynamic offsets use four devices for twelve combinations. Uniform bindings
  use two devices for eight combinations. Each resource variant runs in its
  own frame and drains GPU work and pending releases before the next one.
- The two transfer arena cases share one suite device and own separate arenas.
- `DisabledValidationPreservesCapabilitiesAndOptionalRegionsAcrossModes`
  replaces `DiagnosticSnapshotPublishesModeIndependentCapabilities` and
  `RegionsRemainOptionalAcrossSubmissions`. Both execution modes capture a
  snapshot before exercising malformed and nested labels across submissions.
  The two old filters no longer select individual cases.

## Historical workload comparison

Runs with the Win64 Debug DurinEditor registry at `776d1dd2b` reproduced the target
counts in local CTest logs from December 15. Times exclude builds.

| Change | Ordinary targets | GPU targets | CTest wall time |
| --- | ---: | ---: | ---: |
| Stage 1 · `ab5f62cf9` | 10 | 1 | 41.80 s |
| Stage 2.1 · `fbb918729` | 10 | 1 | 41.41 s |
| Stage 2.2 · `ee1cdb89e` | 75 | 14 | 206.14 s |
| Stage 2.3 · `776d1dd2b` (final pass) | 128 | 14 | 207.85 s |

### P1 — Shared GPU locks determine elapsed time

Fourteen targets share `durin-gpu` and `durin-rhi-lifecycle` locks. Their
individual CTest durations sum to 205.11 s in 2.2 and 206.86 s in the final
2.3 pass. These are elapsed target seconds, including setup and teardown.
Increasing CTest jobs cannot overlap targets sharing a lock.

| Final 2.3 target | Duration |
| --- | ---: |
| StaticMeshRenderPreparationVulkanTests | 81.58 s |
| VulkanRHIIntegrationTests | 30.92 s |
| ThumbnailVulkanTests | 20.96 s |
| VolumetricCloudSceneVulkanTests | 16.68 s |

The static mesh source contains 29 of 32 cases and 26 explicit `RHIInit` call
sites. Runtime counts and cost per call remain unknown. An intervening run
crashed in this target. All 32 cases passed in a separate target rerun and
the parallel retry passed. The failure remains unattributed.

### P2 — File and process boundaries hide case costs

[RDGTests.cpp](../../Engine/Tests/Native/RenderCoreTests/Private/RDGTests.cpp)
accounts for 216 of 302 RenderContract cases.
[RHICommandListTests.cpp](../../Engine/Tests/Native/RHITests/Private/RHICommandListTests.cpp)
accounts for 171 of 200 command list cases, with 29 completion cases elsewhere.
Both large files contain many death tests. Counts alone cannot identify slow cases.

A whitespace-normalized scan of conventional GoogleTest bodies found one
identical pair calling `QualifySceneRenderRoutes(false, true)` across Metal
and Vulkan. Each exercises a distinct backend. The apparent no-op in
[EngineViewportHeaderTests](../../Engine/Tests/Native/EngineTests/Private/Viewport/EngineViewportHeaderTests.cpp)
protects compile-time assertions. Neither finding justifies deletion.
The scan cannot detect all semantic duplication or macro-generated cases.

## Candidate Directions And Validation Gaps

- Evaluate sharing immutable prepared input data within an identical backend
  configuration. Preserve lifecycle resets, resource locks and same-process
  checks for leaked state. Compare case inventories and outputs before using
  any time difference to justify a change.
- For quick iteration, existing DevTool filters such as
  `./DevTool.bat test RHICommandListTests '*PipelineActivation*:*AsyncCompute*'`
  can give early feedback before broader validation. Evaluate independent
  RDG and completion targets by comparing case inventories, setup and ordering
  dependencies, incremental build time and repeated warm wall time. Splitting
  source files alone leaves target-level selection unchanged.
- Join CTest passed-target durations with registry resource locks. The local
  samples cover one machine and configuration. No alternate selection was
  executed and no case-level speedup has been measured.

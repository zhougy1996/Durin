# Native Test Selection and Granularity

**Status:** Open

**Last reviewed:** 2026-12-15

## Scope And Verdict

Recent RHI edits expose two different costs in the [native test workflow](../Development/Build/NativeTests.md#affected-selection).
Precise ownership could avoid substantial compilation. Shorter warm runs depend
primarily on the GPU targets that survive even a much narrower selection.
The [affected selector](../../Tools/DurinDevTool/durin_dev_tool/build/native_test_impact.py)
now combines module coverage, configuration exclusions and live include
consumers. GPU execution costs and case attribution remain open.

## Selection Follow-up

On Win64 Debug DurinEditor, schema 6 replay selected 10, 88, 97 and 88
ordinary targets respectively for the four diffs below. In the last diff,
43 former project fallback targets dropped out and three consumers in
Sandbox and RoadWeaver entered the selection. All 14 GPU targets remained.
The shared fixture alone selected one target. The two excluded Metal files
selected none on this host.

As a cross-check, local Ninja dependency records for 132 ordinary targets
identified 86, 86 and 80 readers of the changed header basenames for 2.1,
2.2 and 2.3 respectively. All were selected, including an allocator test
that includes another test translation unit. This check covers existing
local build records only. Apple configuration and elapsed time with the new
sets remain unmeasured.

## Verified Findings Before The Selection Change

Replaying each parent-to-commit diff through the [selector](../../Tools/DurinDevTool/durin_dev_tool/build/native_test_impact.py)
with the Win64 Debug DurinEditor registry at `776d1dd2b` reproduced the target
counts in local CTest logs from December 15. Times exclude builds.

| Change | Ordinary targets | GPU targets | CTest wall time |
| --- | ---: | ---: | ---: |
| Stage 1 · `ab5f62cf9` | 10 | 1 | 41.80 s |
| Stage 2.1 · `fbb918729` | 10 | 1 | 41.41 s |
| Stage 2.2 · `ee1cdb89e` | 75 | 14 | 206.14 s |
| Stage 2.3 · `776d1dd2b` (final pass) | 128 | 14 | 207.85 s |

### P1 — Module tags miss direct header consumers

Selecting only `Engine/Source/Runtime/RHI/Public/RHICommandList.h` yields ten
targets. Twenty ordinary targets have a declared source containing the quoted
include, sixteen outside those ten. One example is
[StaticMeshRenderPreparationVulkanTests](../../Engine/Tests/Native/EngineTests/Private/StaticMeshRenderPreparationVulkanTests.cpp).
This static check identifies dependencies to investigate. Conditional includes
and transitive dependencies prevent it from establishing exact impact.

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

### P2 — Three independent paths expand selection to 128 targets

Each of the following selects the entire ordinary Engine set on Windows.

- [SceneRenderQualification.h](../../Engine/Tests/Native/EngineTests/Private/SceneRenderQualification.h)
  is shared by Vulkan and Metal tests. The registry lacks fixture header ownership.
- `MetalRHIHeadlessTests.cpp` and `MetalRHIResourceTests.mm` each lack a
  configured owner. [Metal registration](../../Engine/Tests/Native/MetalRHITests/CMakeLists.txt)
  explicitly excludes both on non-Apple hosts, but the selector cannot see
  the [CMake exclusions](../../CMake/Project/ProjectTargets.cmake).

Omitting all three inputs in a diagnostic replay left 47 targets including
all 14 GPU targets. Of 406 C++ compilation events matched to selected test
targets in the 316.59 s test build, 284 belonged to the other 81 targets.
This does not predict wall time savings. Five of those 81, including
`StaticMeshTests` and `TextureTests`, directly include `RHICommandList.h`.
The 47-target set is unsafe as an acceptance rule.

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

- Compare configuration-specific selections against Apple compiler dependency
  records, especially Metal-only sources and shared fixture readers.
- Record per-case timing and the active case on failure in whole-target runs.
  Measure static mesh device setup, asset preparation and teardown separately.
  Investigate reuse of immutable inputs first. Preserve lifecycle resets,
  resource locks and same-process checks for leaked state.
- For quick iteration, existing DevTool filters such as
  `./DevTool.bat test RHICommandListTests '*PipelineActivation*:*AsyncCompute*'`
  can give early feedback before full affected validation. Evaluate independent
  RDG and completion targets by comparing case inventories, setup and ordering
  dependencies, incremental build time and repeated warm wall time. Splitting
  source files alone leaves target-level selection unchanged.
- Reproduce by passing each commit's changed paths to `analyze_affected_tests`
  against the same registry, then replay each expanding path separately.
  Join CTest passed-target durations with registry resource locks. The local
  samples cover one machine and configuration. No alternate selection was
  executed and no case-level speedup has been measured.

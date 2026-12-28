# Asset Workflow Qualification Plan

Summary: Check synthetic asset production, recovery and source-free restart against the P0 measurements.

Last reviewed: 2026-12-27

Status: Archived
Completed: 2026-12-27

## Current Status

P7 of [Asset Production and Persistence](../../../Roadmaps/Archive/2026-12/AssetProductionAndPersistence.md)
passed Stage 0 on Win64 Release DurinEditor using the [P0 gates](AssetProductionBaselines.md#follow-up-gates) and the
unchanged production code at `ebe5f89bb`. No large scene was imported.

## Goal

Verify editor and scene saving together through the public import, catalog,
load and compilation paths. Follow [build](../../../Agents/BuildAndRun.md) and
[test](../../../Agents/Testing.md). Keep timing runs separate from correctness runs.

## Implementation Stages

### Stage 0: Qualify asset production and persistence

- [x] Compare package sweeps, scene production and Vulkan preview work to P0.
- [x] Check committed results after cancellation and retry from a new process.
- [x] Confirm the P0 gates, reference contracts and focused native suites.

## Restart procedure

Use the Release DurinEditor preset. Run SceneImportTests with
`DURIN_TEST_KEEP_WORK=1`. The writer includes these FSceneImportTests
cases in one process. Keep the printed run directory until the reader exits.

| Writer | Scenario | Packages |
| --- | --- | ---: |
| PreparedOutputsKeepPreviewIdentitiesAndReportProgress | Combined glTF with automatic save | 3 |
| AsyncSessionReportsImportAndSaveResultsSeparately | Mesh file held for reading, then retry the dirty package | 5 |
| BatchCancellationDrainsSubmittedSavesAndPreservesUnsubmittedPackages | Drain submitted saves and retry only cancelled packages | 20 |
| FbxSplitSharesGeometryAndReloadsAuthoredSections | Two meshes and three materials | 5 |
| SharedParentAndSurfaceBindingsReloadWithoutSourceFiles | Packed glTF and FBX bindings | 7 + 9 |

Unset the keep flag. Set `DURIN_ASSET_REOPEN_ROOT` to the preserved run
directory in a new process and run only
`FSceneImportTests.ReopensSavedScenesFromPreviousProcess`. Use a case filter because the
reader and writer use the same virtual package names. This opt-in case
copies just the saved output trees into a fresh test mount. The on-disk
catalog must discover each group. Check clean loaded packages, mesh render
data and material slots, current shader resource owners, instance shader maps and parents and texture
sources. No scene source, live object or retry state crosses the boundary.
Unset the reader variable afterwards.

## Measurement conditions

Follow [asset production baselines](../../../Development/Build/Profiling.md#asset-production-baselines).
Raw logs, reports, per-run host CSVs and separate Tracy captures are under
`Build/AssetWorkflowQualification/`. Compare the three historical P0 runs
to five disconnected runs per workload after one scene and preview warm-up.
Save All has three independent runs. Keep every measured sample, including
the two extra batch runs after the initial three. No cache eviction or
exclusive CPU or GPU allocation. CPU busy time comes from GetSystemTimes
and GPU utilization from nvidia-smi roughly once per second from the CTest
log start through process exit, excluding build samples. Short cases can fall between samples.
P0 lacks matched load samples. Historical comparisons establish observed
medians only, with no isolated estimate of the code's effect.

### Scene and previews

| Median, ms unless noted | P0 | P7 |
| --- | ---: | ---: |
| Combined scene outputs | 3 | 3 |
| Submission to completion | 110.86 | 63.91 |
| Longest host tick | 17.24 | 16.26 |
| Ticks entered in compilation | 15.29 | 7.05 |
| Ten meshes, previews disabled | 166.82 | 75.59 |
| Cold editor save | 420.27 | 68.00 |
| Separate preview pool | Included in cold save | 161.63 |
| Cached editor save | 148.00 | 66.92 |

One mesh, one material and one texture remain the prepared scene workload.
Compilation can overlap other work. Neither the tick sum nor the single
compilation start zone (5.09 to 4.74 ms) measures shader worker time.
The scene traces show build work of 3.40 to 3.35 ms, materialization
of 0.64 to 0.57 ms and publication of 2.96 ms in one zone to 0.82 ms
across three. Global reference scans fell from three (2.25 ms) to zero.
Peak pending saves rose from one to three, with three retained slots
and 8,361 charged bytes in both cases.

The preview traces place all ten Vulkan readback submissions and publications
inside P0's cold save and between P7's saves. All ten previews reached display
readiness each run. Round three skipped one cache write with zero failures.
Preview CPU medians spanned 14–95% and GPU medians 1.5–18.5%.
Cold saves ranged from 62.71 to 170.55 ms. The slowest preview and scene
(149.20 ms) both occurred in round three. The GPU samples cannot resolve
the readback burst.

### Package saving

Synchronous caller stall in ms, medians. Mixed resaves use a 256 KiB
payload every hundred packages. Each row gives P0 and P7 respectively.

| Packages | First | Resave | Mixed |
| ---: | ---: | ---: | ---: |
| 10 | 99.41 / 77.46 | 89.65 / 66.29 | 82.24 / 67.46 |
| 100 | 1051.54 / 742.00 | 882.83 / 727.26 | 949.80 / 751.71 |
| 500 | 5094.50 / 3904.10 | 4619.32 / 3594.16 | 5068.83 / 3684.15 |
| 2,000 | 20654.61 / 15480.63 | 18698.76 / 18511.10 | 21583.73 / 18133.98 |

The slow listener at ten packages took 111.67 / 98.77 ms. The first-write
gate passed in the first three and all five runs at 129.2 packages/s
against P0's 96.8. Resave medians were close. The 2,000-package samples
below retain both slow runs. Times are seconds.

| Run | Median CPU | First | Resave | Mixed |
| --- | ---: | ---: | ---: | ---: |
| 1 | 35.5% | 25.51 | 20.80 | 15.69 |
| 2 | 26.2% | 15.14 | 18.51 | 18.13 |
| 3 | 27.3% | 15.48 | 14.68 | 19.05 |
| 4 | 22.7% | 15.01 | 14.49 | 14.16 |
| 5 | 92.5% | 30.98 | 33.39 | 34.14 |

The separate interactive Save All pump at 2,000 packages began in
0.47 ms median. Longest ticks were 49.52, 34.92 and 87.54 ms at
87.0%, 12.3% and 91.5% median host CPU. Median wall time was 27.12 s.
The pump excludes rendering and frame pacing. It can still miss frame
budgets. P0 measured only the synchronous caller.

Tracy ran outside the sandbox for PID and port visibility. Exclude all
connected runs from timing medians. The 2,000 first writes took 9.61 s
in that capture with 4.04 s preparation (227 ms capture and 37 ms encoding),
9.29 s staging, 4.75 s commit and 31 ms catalog time summed across
overlapping operations. Peak pending and retained counts were eight,
charged at 3,896 bytes for first writes and 266,065 for mixed saves.
P0 and P7 each delivered 2,000 broadcasts per pass.

## Acceptance evidence

The final writer (PID 45652) and reader (PID 30384) passed with the new
test fixture. The reader loaded all 49 packages. The four Release targets
AssetPackageTests, PackagePersistenceTests, SceneImportTests and
ThumbnailVulkanTests passed 407 cases together. The restart case skips
without a writer directory and passed separately (`suites.log`, `reader.log`).
A first attempt to run both roles in a single suite left reader packages
resident at the writer destinations. Separate invocations preserve the
restart boundary. Checking an instance's own compilation status also
misclassified the three FBX instances sharing parent permutations. Validate
the resolved shader owner and the shader map actually available to the instance.

The timed cases at `ebe5f89bb` remain applicable. Only test setup changed,
outside the measured intervals. The existing stalled-material test verifies
independent mesh publication. The [import](../../../Editor/Architecture/Assets/AssetImportFramework.md),
[save](../../../Editor/Architecture/Assets/AssetTools.md#saving-and-feedback) and
[persistence](../../../Runtime/ObjectSystem/PackagePersistence.md) contracts cover
partial publication, cancellation and ordinary dirty-package retry.
The [P6 validation](SurfaceTranslationAndMaterialReuse.md) still covers
unchanged placement and sampling code. No production fallback was added.

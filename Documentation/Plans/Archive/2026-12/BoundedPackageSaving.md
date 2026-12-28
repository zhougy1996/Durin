# Bounded Package Saving Plan

Summary: Share package capture, bounded file staging and per-package completion across scene import and editor saves.

Last reviewed: 2026-12-27

Status: Archived
Completed: 2026-12-27

## Current Status

Stages 0 and 1 are complete under [Asset Production and Persistence](../../../Roadmaps/Archive/2026-12/AssetProductionAndPersistence.md).
The control is [P0](AssetProductionBaselines.md) at `46a40dbe2`.

## Goal

Keep live capture, PreSave and completion on GameThread. Reuse CoreDObject's
file queue and writer for detached staging. Follow UE's separation of async
file transfer from concurrent serialization. Do not introduce a second pool,
serializer or publication mechanism. Generated preview policy remains in P2.

## UE comparison and ownership

In UE 5.8, CoreUObject `ObjectMacros.h` lines 106 and 110 distinguish
`SAVE_Async` (memory writer with asynchronous transfer) from
`SAVE_Concurrent` (thread-safe serialization and coordinated hooks).
UnrealEd `FileHelpers.cpp` around line 4564 saves one package per iteration.
Continue records failure, cancel leaves the loop and prior successes survive.
Durin adopts the first split and per-package decisions. MainFrame time
slicing and the eight-member window are Durin policies. Cancellation stops
admission and allows submitted writes to finish. A retry captures current
state for that member. UE 5.8 `SavePackage2.cpp` lines 4242–4329 likewise
keeps per-package contexts and results in `UPackage::SaveConcurrent`.
Durin keeps serialization on GameThread.

Core owns exclusive temporary files and directory creation. CoreDObject
owns admission, GameThread completion and detached file staging. A duplicate
single async request returns Busy immediately. The Engine batch waits for
the conflicting completion or yields to the host. DurinEd owns selection,
partial loads, thumbnails and prompting. The browser still has a blocking
command contract. Scene import and MainFrame advance by tick.

The 64-operation and 256 MiB limits cover admitted buffers. Encoding exposes
the exact size only at the end. One pending snapshot per batch and capture
scratch are additional. Stage 1 removes the input-order commit graph.
Scene import orders submissions. A failed new dependency may leave persisted
consumers with unresolved references until that dependency is saved. P4 owns
dependency scheduling.

## Implementation Stages

### Stage 0: Unify bounded package saving

- [x] Reclaim completed operations at admission across hosts. Distinguish
  temporary pressure from oversized snapshots. Check capacity before capture
  and exact bytes before submission. Capture scratch space remains separate.
- [x] Freeze batch membership and retain individual outcomes across failure,
  cancellation and retry. Migrate editor, browser and scene consumers together.
- [x] Time-slice interactive submission and keep a targeted blocking wait for
  synchronous callers. Protect post-capture edits, dependencies and shutdown.
- [x] Validate overlap, capacity beyond 64 writes, failures and recovery.
  Compare three Release runs with the P0 protocol and document remaining costs.
  Follow [build](../../../Agents/BuildAndRun.md) and [test](../../../Agents/Testing.md) guidance.

### Stage 1: Simplify batch ownership

- [x] Remove inferred commit dependencies and preserve per-package evidence.
- [x] Centralize byte admission, retire any completed task and keep retry decisions in DurinEd.
- [x] Distinguish cancellation from failure and validate with host load samples.

## Validation and comparison

### Stage 0 measurements

Windows x64 MSVC, `Win64-Release-DurinEditor`, same machine and checkout
as the [P0 samples](AssetProductionBaselines.md#measurements) taken earlier
on December 27. Compare that control with this stage on top of `46a40dbe2`.
Follow the [protocol](../../../Development/Build/Profiling.md#asset-production-baselines).
Local ignored artifacts under `Build/BoundedPackageSaving/` include
`batch-plain-N.log`, `batch-tick-N.log`, JUnit receipts and
`batch-finaltrace-20261227-135635` (Tracy and CSV).

Three fresh processes per mode, disconnected, no renderer. Synchronous
editor medians in ms with one catalog broadcast per package.

| Packages | First | Resave | Mixed resave | First packages/s |
| ---: | ---: | ---: | ---: | ---: |
| 10 | 47.65 | 40.51 | 37.67 | 209.9 |
| 100 | 470.90 | 399.41 | 400.07 | 212.4 |
| 500 | 2,448.18 | 4,021.24 | 2,501.98 | 204.2 |
| 2,000 | 13,295.67 | 16,094.04 | 13,393.31 | 150.4 |

At 2,000 the P0 medians were 20,654.61 / 18,698.76 / 21,583.73 ms and
96.8 first writes/s. P1 met the median stall and throughput gates. First
writes took 10.08 / 13.30 / 34.23 s. The slowest run exceeded the entire
P0 range. The runs lack simultaneous CPU counters. Five additional samples
during the separate trace showed 46–72% total CPU and G: queue depths 0–1.
The cause of the spread remains open. Pair each future sample with host
load and alternate control and candidate before estimating a stable gain.

Interactive Save All at 2,000 returned in 2.824 / 0.493 / 0.612 ms after
automatic confirmation. Each run's longest pump plus tick took 81.843 /
25.254 / 31.180 ms. Median wall time was 11.44 s. The 3 ms admission
budget cannot interrupt capture or limit completion callbacks dispatched
by the host. These tight-loop measurements exclude dialogs, frame pacing
and GPU previews.

Traced first write at 2,000 took 16.90 s versus P0's 28.45 s. Staging
summed to 10.90 s with two simultaneous transfers. Peak admitted work was
eight packages and 3,896 bytes (266,065 bytes for mixed resave). Preparation
summed to 7.23 s including 551 ms capture and 89 ms encoding. Commit took
7.96 s and catalog publication 98 ms. Overlapping and nested zones do not
add to wall time. Profile filesystem checks and GameThread commit callbacks
before changing serialization.

Whole targets passed across `batch-94bd6b2b933e.xml` (eight passing groups)
and the corrected `TextureImportWorkflowTests.xml` rerun in
`Build/NativeTestResults/Win64-Release-DurinEditor/`. The other groups were
`AssetPackageTests`, `PackagePersistenceTests`, `PackageWriterContractTests`,
`SceneImportTests`, `EditorOperationTests`, `ContentBrowserDataTests`,
`ThumbnailVulkanTests` and `EditorHostToolTests`. The texture test now
checks immediate rejection of a duplicate save and file cleanup. Package
tests cover waiting for the prior save, headless capacity reuse, edits,
cancellation and dependency failure in both orders.

### Stage 1 measurements

Same Windows host and Release preset. Use the historical P0 samples and the
Stage 0 samples at `1546a5122` above. The control logs lack per-run CPU
samples. Stage 1 alternated fresh synchronous and interactive processes.
Runs 1–3 are the planned comparison. Runs 4–5 are additional observations
after CPU utilization fell. No runs were discarded. No cache eviction,
thread affinity changes or renderer. Local artifacts are under
`Build/PackageSaveConvergence/` with per-process logs, receipts, timestamps
and `host.csv`. Match each log's work directory PID to CPU and G: physical
disk samples about every two seconds over the full process. CPU here means
system-wide utilization, including other work on the host.

Synchronous medians for 2,000 packages, seconds.

| Sample | First | Resave | Mixed | First packages/s |
| --- | ---: | ---: | ---: | ---: |
| P0 | 20.65 | 18.70 | 21.58 | 96.8 |
| P1 Stage 0 | 13.30 | 16.09 | 13.39 | 150.4 |
| Stage 1 runs 1–3 | 22.33 | 10.34 | 11.97 | 89.5 |
| Stage 1 runs 1–5 | 13.89 | 8.91 | 11.97 | 143.9 |

Per-process CPU (%) and disk queue medians. First, resave, mixed and wall
are seconds. Begin and longest pump plus tick are milliseconds. Each
interactive run uses automatic confirmation and no frame pacing.

| Run | Sync CPU | Queue | First | Resave | Mixed | Tick CPU | Queue | Begin | Longest | Wall |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 1 | 37 | 1 | 10.23 | 8.26 | 11.97 | 95.5 | 0 | 2.629 | 90.029 | 23.26 |
| 2 | 99 | 0 | 30.73 | 18.51 | 19.26 | 96 | 0 | 2.627 | 93.613 | 22.87 |
| 3 | 85 | 1 | 22.33 | 10.34 | 9.02 | 39.5 | 1 | 0.568 | 32.911 | 12.53 |
| 4 | 41 | 1 | 11.40 | 8.91 | 12.55 | 99 | 0 | 1.957 | 73.162 | 23.35 |
| 5 | 30 | 1 | 13.89 | 8.25 | 8.35 | 40 | 1 | 0.530 | 45.942 | 10.94 |

The planned three-run first-write throughput missed P0. Five-run first-write
throughput exceeded P0 and stayed below Stage 0. Resave and mixed medians
improved in both comparisons. Interactive five-run medians were 1.957 ms to
begin, 73.162 ms for the longest pump and 22.87 s to finish. At 39.5–40%
median CPU the two longest pumps were 32.91 and 45.94 ms. At 95.5–99%
they ranged from 73.16 to 93.61 ms. This correlation cannot isolate the
effect of the code changes. Use interleaved builds under matched host load
before claiming a stable throughput gain or a frame budget.

Separate trace `batch-trace-20261227-141819` recorded 27–100% CPU
(`trace-host.csv`). The 2,000-package first write took 18.10 s with two
overlapping staging workers and at most eight admitted packages. Peak
admitted bytes were 3,896 on first write and 266,065 on mixed resave.
Preparation summed to 7.65 s, including 96 ms encoding. Staging summed to
10.33 s and commit to 8.64 s. Keep trace and disconnected timing separate.

All nine Stage 0 test groups passed together in Release. The fresh receipt
replaces the previous JUnit file of the same name. See
`Build/.agent-state/logs/20261227-140910-803196-48916-ctest.log`.
Reference-order coverage now checks the native result of each write with an
existing target held for reading. Scene tests distinguish canceled output
from persistence errors. Prompt tests compare dirty state to actual files.

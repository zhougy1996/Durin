# Vulkan readback acceptance and RHI replay — 2026-12-25

Summary: Deferring driver acceptance to executor closure allowed later RHI uploads to overlap a readback submit. A CPU fence still waited for acceptance with no final GPU submit.

Last reviewed: 2026-12-25

## Boundaries

Revision `f189c85a21fd8ca25cd24ed64988d93f1701ddbb` uses the existing
[executor submission scope](../../Runtime/Rendering/RHI/RHICommandExecution.md#submission-and-completion).
UE 5.8 VulkanRHI separates queue admission in `RHISubmitCommandLists`
from explicit submission-event waits. Durin retains its stronger CPU
fence contract. Asynchronous readbacks seal at the copy site and borrow
the current executor's acceptance boundary. This leaves the rest of the
same submission available for replay.

| Caller | Earliest required join |
| --- | --- |
| Threaded asynchronous buffer, texture or snapshot copy | Executor closure or an intervening synchronous operation |
| Direct handoff without a replay owner | Before return, with closed-batch validation |
| Synchronous readback, upload pressure, presentation and idle | Before the operation relies on accepted work |
| Executor fence and deferred deletion | Before releasing replay storage or publishing CPU completion |

A gate held the first texture submit after driver return and before
publication. Buffer readback replay reached the following marker while
the fence stayed incomplete. Both copies matched their sources after
release. A separate direct context operation rejected a batch with a
missing producer and canceled its ready prefix. The design never carries
a pending acceptance obligation across executor submissions.

## Reproduction

Run `VulkanAsyncComputeQualificationTests` twice using
`Win64-Release-DurinEditor`, one test job and reports enabled. Set
`DURIN_VULKAN_SUBMISSION_THREAD`, `DURIN_VULKAN_MINIMAL_SUBMITS` and
`DURIN_VULKAN_BATCH_TRANSITIONS` to `on`. The
[paired protocol](RenderingPerformanceBaseline.md#readback-acceptance-and-replay)
uses the same binary for both arms. The join control drains inside the
first replay marker immediately after the readback. It does not reproduce
every instruction of a historical build. CTest logs and JUnit files are
under Build with stems `acc-on` and `acc-repeat-on`.

The RTX 3090 used Vulkan 1.4.351, driver 616.64, SDK 1.4.357.0 and
MSVC Release /O2 /Ob2 /DNDEBUG. Tracy was off. External GPU exclusivity
was unverified. Timing remains diagnostic.

## Results

Each pass had three rounds per size with 30 warm-up and 120 measured
pairs per round. Recomputing five metrics from 4,320 samples reproduced
each round's reported median and p95. Each time cell below pools 360
samples from one arm in one pass and reports nearest-rank median / p95
in microseconds. Overlap counts use positive intersection with the first
driver call. All 2,160 join controls had zero intersection.

| Pass | Uploads | Fence join | Fence deferred | Acceptance join | Acceptance deferred | Deferred overlap | Positive |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| A | 1 | 83.5 / 122.5 | 73.4 / 92.4 | 42.4 / 54.3 | 32.2 / 48.3 | 0.4 / 2.2 | 306 |
| B | 1 | 109.5 / 176.0 | 76.6 / 118.7 | 51.5 / 87.5 | 28.1 / 57.9 | 1.6 / 9.0 | 307 |
| A | 8 | 102.1 / 149.2 | 74.5 / 109.8 | 44.4 / 62.2 | 24.4 / 35.6 | 10.5 / 14.7 | 360 |
| B | 8 | 110.1 / 174.4 | 70.0 / 127.8 | 45.3 / 79.3 | 13.6 / 42.9 | 10.6 / 16.9 | 359 |
| A | 32 | 160.1 / 273.8 | 140.9 / 186.9 | 48.7 / 75.6 | 23.4 / 40.5 | 11.3 / 21.9 | 360 |
| B | 32 | 164.8 / 259.4 | 133.5 / 177.9 | 51.0 / 76.9 | 23.6 / 38.9 | 12.8 / 21.7 | 360 |

The deferred arm reduced median fence time at each tested size. The
fence interval includes scheduling and wakeup effects. Its difference
cannot be attributed entirely to driver overlap. This small headless
copy workload does not establish renderer frame-time gains. Readback
admission limits remain in force while acceptance is pending.

All seven qualification cases passed twice. Recomputed summaries also
matched 4,320 cross-batch bursts and 8,640 RDG frames.
Release passed 155 Vulkan integration, nine queue qualification and
four directional shadow cases. Debug and the Release process with the
worker switch off repeated the integration and queue suites. Cases
that require the submission thread explicitly enable it.

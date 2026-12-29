# RDG setup and HZB recording on Vulkan, 2026-12-30

Summary: Compare scene and mesh task ownership, HZB copy recording and render-thread time across two revisions on one Windows host.

Last reviewed: 2026-12-30

## Scope and reproduction

This [diagnostic comparison](RenderingPerformanceBaseline.md#authority-and-comparison)
uses baseline `0fbc07420e3f1c57a2b7de1886683f0a10b509ca` (B) and
candidate `e85f3b51b161b7f8252a9aaca82f318716e08e99` (C). The candidate
also uses the native GBuffer test registration from this change. Temporary
probes in both checkouts measured the same boundaries. No probe ships in
the renderer. Background GPU use was visible on this shared desktop.
An exclusive timing lane could not be established. Treat the times as
observations only and keep existing budgets unchanged.

- Intel Core i7-14700KF, 26 Core workers, RTX 3090, driver 616.64, Vulkan
  1.4.351, SDK 1.4.357.0. Both checkouts used `Win64-Release-DurinEditor`,
  `DURIN_WITH_TRACY=0`, threaded RHI, graphics and compute on queue (0,0),
  RHI validation off, default Release Vulkan diagnostics and auto mesh recording.
- A temporary GBuffer fixture rendered a 640×360 target with persistent
  view states, a lit platform, five boxes, one wall and 384 more boxes in
  four 16×6 layers. The stable camera stayed at the origin. The rapid
  camera alternated between Y = −4 and +4 each frame. Split views used
  adjacent 320×360 rectangles and Y = 0 and 1. All used the same projection,
  dynamic instancing and a 5 ms sleep before each frame outside the timer.
- Each process warmed the scene with a checked readback. Each scenario
  discarded 60 frames and measured 120. The invalid-draw probe used 12
  measured frames. Runs were sequential in B1, C1, C2, B2, B3, C3,
  C4, B4, B5, C5, C6, B6, B7, C7, C8, B8, C9, B9, B10, C10 order.
  After the first six runs, a four-second pause preceded each run to
  reduce carryover from the preceding pressure test.
  Each run launched one test process with one CTest job. The render-thread
  timer surrounded `RenderViewFamily_RenderThread` and excluded frame setup,
  polling, CSV output and the GPU drain after each scenario.
- Local artifacts under `Build/dep5/` use the run IDs above. Each has
  `.csv` samples (negative frames are warmup), `.xml` JUnit output,
  `.log` DevTool output, `.ctest` native output and `.host` pre-run readings.
  `summarize.py` takes all twenty IDs and recomputes `summary.json`. The temporary fixture and probes
  are preserved locally in `bench.inl`, `probe.py` and `timing.h`.


## Render-thread observations

Each cell reports the median and nearest-rank p95 in microseconds over
all measured frames. The final column counts pairs where C had a higher
run median. Each pair uses the same run number. The first three rows
measure normal rendering. The last two isolate failure and backlog.

| Scene | Frames per revision | B median / p95 | C median / p95 | Median change | C slower |
| --- | ---: | ---: | ---: | ---: | ---: |
| Stable | 1,200 | 699.85 / 2,231.8 | 670.90 / 1,939.2 | −4.1% | 5/10 |
| Rapid | 1,200 | 797.05 / 2,429.8 | 810.60 / 1,815.2 | +1.7% | 6/10 |
| Split | 1,200 | 994.40 / 2,661.9 | 943.60 / 2,434.4 | −5.1% | 2/10 |
| Forced incomplete | 120 | 785.25 / 2,346.1 | 1,001.85 / 2,203.1 | +27.6% | 7/10 |
| Stable without pacing | 1,200 | 635.80 / 1,198.4 | 667.65 / 1,167.6 | +5.0% | 7/10 |

Pre-run GPU readings ranged from 8% to 98%. Both revisions had slow
runs across all three normal workloads. Stable medians ranged from 575 to
2,236 µs on B and 567 to 1,938 µs on C. In C6 and B7, even the median
GBuffer recorder duration exceeded 50 µs on the stable workload, while
setup and merge p95 each remained below 1 µs. All samples are included.
The initial three-pair split median increase reversed over ten pairs.
Rapid-view p95 was higher on C in six pairs despite a lower pooled p95.
The variability prevents a reliable overall speedup or regression claim.

## Scheduling observations

The temporary probes timestamped CPU recording intervals by pass index,
matched each readback to the preceding GBuffer in graph order and summed
time inside wait calls per family. Intervals include task scheduling
and any time spent helping other tasks. They do not measure GPU execution.
Each duration below is median / p95 in microseconds.

| Scene | B recorder wait | B setup | C setup | B merge wait | C merge wait | C overlapping frames |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Stable | 2.4 / 34.1 | 0.1 / 0.2 | 0.2 / 0.4 | 0.1 / 0.3 | 0.1 / 0.3 | 1,006 / 1,200 |
| Rapid | 2.3 / 39.3 | 0.1 / 0.2 | 0.2 / 0.5 | 0.1 / 0.3 | 0.1 / 0.3 | 992 / 1,200 |
| Split | 1.0 / 32.0 | 0.1 / 0.3 | 0.4 / 0.7 | 0.2 / 0.4 | 0.2 / 0.4 | 864 / 1,200 |

B recorded zero overlapping frames. C began recording 1,022 stable,
997 rapid and 1,144 split readbacks before the corresponding GBuffer
recorder finished. Some readbacks finished before GBuffer recording began.
A split frame counts once if at least one pair overlapped.

B's recorder wait measures the explicit CPU edge. C removed that path.
Setup sums the nonempty graph task joins, direct upload task waits and
pass-set drain checks. On B the measured setup median came from the
execution join. On C it came from owner teardown. Neither revision needed
a graph compile or resource join for these warm scenes. The source audit
confirmed only the compile join and abandonment drain remain in C.
Merge waits include completed handles. The resolution of the clock and
probe overhead limit interpretation of sub-microsecond differences.

## Visibility, invalid input and pressure

- Stable frames tested 391 bounds and hid 377 on average on B and 376.7
  on C. Split views hid 729 combined on both. Rapid views hid 254.1 and
  249.1 respectively. Readiness can change which history is available.
  Neither build exhausted the three slots during the paced workloads.
- The failure probe recorded the draws and then forced the range result
  to incomplete. B skipped all 120 copies. C recorded all 120 and published
  none. Neither used any results to hide objects. The higher median on C
  is a risk for repeated failures. The experiment combines a different
  recorder path and an extra copy, so it cannot assign the full delta to
  copy cost.
- Removing the inter-frame sleep drove the CPU ahead of readback completion.
  Three busy slots prevented submission on 822 frames on B and 983 on C.
  The run counts ranged from 1 to 114 on both. B recorded 352 copies and
  C recorded 207. Another 26 and 10 frames respectively had no copy and
  no full-ring rejection. The probes did not identify their skip reason.
  B5, B6, B7 and C7 account for most of the variation. The median full-ring
  count was 111.5 on B and 112 on C. The next comparison
  should use an exclusive host and trace submission-to-poll latency at a
  fixed frame cadence before changing slot capacity or synchronization.

## Recording correctness

An additional candidate-only readback (`Build/dep5/Cmodes.csv`) compared
serial, auto and parallel policies on the same target. Empty views issued
zero ranges. With compaction, all three issued one draw in one range.
Without compaction, 391 draws used 1, 7 and 8 ranges respectively.
Final pixels matched byte for byte across modes and between compacted
and unmerged draws. The empty image differed. The regular GBuffer fixture
also checks five split-view attachments and actual HZB buffer readback.
Native Metal execution remains pending.

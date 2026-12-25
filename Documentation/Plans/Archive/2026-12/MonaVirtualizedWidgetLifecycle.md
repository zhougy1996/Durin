# Mona Virtualized Widget Lifecycle Plan

Summary: Measure virtual row turnover, text layout, invalidation and painting before selecting changes for small editor panels.

Last reviewed: 2026-12-25

Status: Archived
Completed: 2026-12-25

## Current Status

Completed the [editor roadmap](../../../Roadmaps/MonaRetainedEditorUI.md#milestones) lifecycle handoff on 2026-12-25. Keep bounded row reuse. Stages 2 and 3 are explicitly deferred by user decision. [Stage 4](#stage-4-evidence) rechecked the Release workloads. [P0](MonaRetainedWorldOutliner.md#p0-acceptance-record) closed after the owner assigned matched native performance measurements to [P2](../../../Roadmaps/MonaRetainedEditorUI.md#p2-window-acceptance). [P1 editing](MonaOutlinerEditing.md) closed on 2026-12-25. [P2 window acceptance](MonaEditorPanelAcceptance.md) closed on 2026-12-25 for the opt-in pilot.

## Goal

Use a standalone list and tree plus the [1k Outliner replay](MonaRetainedWorldOutliner.md#paired-panel-cpu-replay) to identify the cost of restoring a viewport after a collapse or a narrow filter. Preserve [virtual list identity](../../../Runtime/Application/MonaWidgets.md#virtual-list-identity-and-data-sources), input cancellation, selection and resource lifetime. Keep actor data and transactions outside Mona. Compare with UE 5.8 SListView item retention and row prepass. A cross-refresh pool is a separate decision.

## Stage 0 evidence

Measured on 2026-12-24 at 66c129851 plus the new fixture, Windows x64, i7-14700KF, MSVC Release. Use fresh absolute output paths for each capture. Without the environment variables the fixture runs two correctness cycles per view.

```powershell
$env:DURIN_MONA_LIFECYCLE = Join-Path $PWD 'Build/LifecycleClean03.csv'
$env:DURIN_OUTLINER_COMPARE = Join-Path $PWD 'Build/LifecycleHost03'
.\DevTool.bat test --preset Win64-Release-DurinEditor ViewportTests "MonaVirtualizedWidgetTests.*:Outliner/FOutlinerPanelComparison.Replay/1:Outliner/FOutlinerPanelComparison.Replay/2" --isolate --test-jobs 1
```

Each fixture capture alternates list/tree order across three runs with eight warmup and 40 measured cycles per run. The 480 × 560 surface fits 20 rows at 28 px. Time the action through root update with prebuilt 1,000-item and single-item sources. The four-way tree restores 250 expanded branches. The panel rows below use the Mona side of the paired replay, including its editor work. Both paths exclude native presentation and GPU time.

Two uninstrumented captures, nearest-rank median / p95 in µs per action. Local raw files are `Build/LifecycleClean0{1,2}.csv` and `Build/LifecycleHost0{1,2}-1000-{wide,nested}.csv`. Each filter prefix and clear has only 15 observations per capture, so its p95 is the maximum. Avoid tail decisions from those samples.

| Action | Samples per capture | First | Repeat |
| --- | ---: | ---: | ---: |
| List restore | 120 | 268.3 / 658.7 | 241.0 / 585.0 |
| Tree idle | 120 | 0.1 / 0.1 | 0.1 / 0.1 |
| Tree selection paint | 120 | 7.7 / 12.4 | 7.5 / 12.5 |
| Tree scroll five rows | 120 | 68.3 / 190.5 | 64.2 / 162.3 |
| Tree narrow | 120 | 24.5 / 58.5 | 22.4 / 54.0 |
| Tree restore | 120 | 306.3 / 674.3 | 273.5 / 679.0 |
| Tree collapse | 120 | 22.8 / 53.7 | 21.3 / 55.4 |
| Tree restore | 120 | 306.3 / 674.3 | 273.5 / 679.0 |
| Tree expand | 120 | 291.3 / 668.3 | 273.0 / 637.8 |
| Wide panel expand | 105 | 418.2 / 875.7 | 409.9 / 912.2 |
| Nested panel expand | 105 | 454.3 / 1162.0 | 421.2 / 976.4 |
| Nested panel filter to ca | 15 | 143.9 / 270.0 | 176.5 / 447.9 |
| Nested panel filter to camera | 15 | 28.7 / 119.2 | 29.2 / 123.2 |
| Nested panel clear | 15 | 371.4 / 560.7 | 429.5 / 1168.8 |

Separate Release diagnostic medians in µs from temporary scopes removed after capture. Measure includes backend text shaping and glyph work. Rows includes generation and binding. Tree covers projection and source publication. Grid covers hit-test rebuilds. Paint covers CPU snapshot work. Columns overlap and medians do not sum. The committed fixture records elapsed time and row counts only.

| Action | Total | Tree | Rows (generation) | Measure (text) | Arrange | Grid | Expander | Paint | Layout passes |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| List restore | 229.6 | 0 | 16.9 (13.5) | 195.5 (189.9) | 3.8 | 5.7 | 0 | 7.2 | 2 |
| Tree scroll | 66.0 | 0 | 4.7 (1.0) | 35.3 (33.6) | 8.1 | 1.5 | 6.9 | 6.9 | 2 |
| Tree expand | 274.8 | 13.9 | 21.2 (16.4) | 203.8 (197.1) | 9.2 | 7.2 | 7.2 | 8.7 | 3 |
| Nested expand | 433.8 | 34.3 | 26.5 (20.7) | 318.7 (309.5) | 11.7 | 8.8 | 7.9 | 11.5 | 3 |
| Nested clear | 362.3 | 33.1 | 23.2 (15.3) | 264.5 (257.0) | 13.0 | 2.7 | 8.9 | 10.4 | 3 |

Narrowing releases 19 fixture rows. Restoring creates 19 and shapes 57 labels. Scrolling recycles five and shapes only five names. Nested expansion creates 20 rows and shapes 60 labels. Clearing the filter creates 14, recycles five and shapes 49 labels. A separate text probe saw 20 marks, 20 types and 20 names per nested expansion (86.8, 200.6 and 263.1 µs respectively out of 554.7 µs shaping). Nested scrolling recycled 21 rows with no mark or type shaping. That probe ran slower. The proportions suggest an opportunity, not a predicted speedup.

**Decision.** First test preserving unchanged label layouts through bounded reuse within one view. Check the real row reset path and compare shape counts, median, p95 and retained memory. Allocation alone accounts for at most part of generation. Tree depth changes after layout coincide with a third pass, but the 19 new expanders still produce only 57 text shapes. Defer binding changes until remeasurement. Idle preserves the snapshot and selection repaints without measuring. Defer broader invalidation, grid and paint caches.

## Stage 1 evidence

The [list](../../../../Engine/Source/Runtime/MonaCore/Private/Widgets/MListView.cpp) keeps up to 32 detached table rows per stable-ID view after same-pass recycling. This covers the 20–21 rows in the replay. Reuse follows reverse release order without an ID map. The generator still binds every item. Unchanged text and expander depths can survive a round trip. See the [row lifecycle](../../../Runtime/Application/MonaWidgets.md#virtual-list-identity-and-data-sources).

Same Release workload and sample counts as Stage 0. Pair 1 ran afc00c1d8 then Stage 1. Pair 2 reversed the order, using a temporary zero capacity as the control. Repeat ran the final code again. Local raw captures use `Build/LifecycleClean` and `Build/LifecycleHost` with suffixes `Before1`, `After1`, `After2`, `Before2` and `After3`. Compare within each pair because host timings varied substantially. Values are CPU median / p95 in µs.

| Action | Pair 1 before | Pair 1 after | Pair 2 before | Pair 2 after | Repeat after |
| --- | ---: | ---: | ---: | ---: | ---: |
| List restore | 585.7 / 1017.3 | 37.8 / 61.6 | 237.6 / 557.3 | 23.0 / 44.5 | 26.3 / 46.3 |
| Tree expand | 586.2 / 1050.0 | 67.7 / 149.0 | 276.4 / 662.7 | 41.7 / 87.9 | 48.5 / 115.4 |
| Wide expand | 1070.7 / 1526.6 | 86.7 / 164.5 | 393.7 / 955.2 | 101.9 / 147.8 | 64.0 / 158.8 |
| Nested expand | 1068.7 / 2032.9 | 147.4 / 285.8 | 410.7 / 1029.4 | 83.6 / 192.3 | 78.7 / 211.4 |
| Nested clear | 937.0 / 1636.8 | 323.1 / 521.4 | 356.7 / 1043.2 | 160.3 / 383.8 | 123.7 / 265.2 |
| Nested filter to ca | 386.8 / 861.9 | 320.1 / 2967.3 | 126.0 / 353.4 | 188.2 / 344.9 | 129.7 / 425.8 |
| Nested scroll | 543.3 / 1087.5 | 495.2 / 1761.0 | 215.6 / 619.9 | 256.1 / 862.4 | 266.0 / 599.9 |

Separate temporary text probes (`Text01` and `TextAfter1`) show why repeated expansion benefits. All 105 nested expansions after the change reused 20 rows with zero shaping calls and two layout passes. Baseline medians were 60 calls and three passes. Tree expansion fell from 57 calls to zero. Nested clear fell from 49 to seven (one mark, one type and five names), with 19 recycled rows. Cold population and different text still require shaping. Repeated expansion now gives little reason to change binding order.

Nested scroll still shapes 21 names over two passes. Both pairs showed higher scroll p95, but the repeat fell back to 599.9 µs. Check scrolling during native review. Filter typing shows no consistent gain. Only 15 samples cover each prefix per capture.

The 40-row lifetime test verifies the 32-row bound, skips a held row and checks release on rebuild. The bound counts subtrees, not bytes. Row content determines retained memory. Release regression coverage includes binding reset, focus, capture and drag cancellation across ViewportTests, MonaCoreBoundaryTests and MonaViewportTests (389 passed, five opt-in skips). No profiling hooks remain.

## Stage 4 evidence

At e313f3894 plus the two-pass fixture, three Win64-Release-DurinEditor runs on the Stage 0 host each passed all six isolated cases. Use the [paired replay protocol](MonaRetainedWorldOutliner.md#paired-panel-cpu-replay) with a fresh prefix per run and the Stage 0 fixture environment variable. Each scenario below pools three fresh processes. First uses only the first pair's first traversal (105 samples per host). Steady uses the second traversal of every pair (315 samples per host). Values are median / nearest-rank p95 / maximum CPU µs. The first traversal measures content first use after idle warmup. It excludes application startup.

| Scene | ImGui first | Mona first | ImGui steady | Mona steady |
| --- | ---: | ---: | ---: | ---: |
| 1k wide | 254.0 / 341.7 / 572.7 | 241.8 / 622.4 / 1698.6 | 247.9 / 298.6 / 546.5 | 202.9 / 266.7 / 386.8 |
| 1k nested | 267.2 / 322.9 / 481.4 | 215.4 / 535.4 / 1261.5 | 266.5 / 346.7 / 957.0 | 204.4 / 266.9 / 496.8 |
| 10k wide | 2995.8 / 3697.3 / 4061.4 | 210.6 / 633.1 / 1362.7 | 3113.3 / 4727.3 / 10910.2 | 192.2 / 330.6 / 531.6 |
| 10k nested | 3604.1 / 4977.4 / 5634.1 | 201.6 / 557.3 / 683.0 | 3640.8 / 5301.9 / 8651.7 | 194.3 / 247.3 / 437.3 |

Keep per-pair checks separate from pooled descriptions. Of 36 pairs, all steady medians passed the diagnostic allowance. One steady p95 missed (1k nested, run 2 pair 2, 413.3 vs limit 373.5 µs). All six 1k process-first p95s missed. Six range p95s also missed (five 1k wide, one 1k nested). No other misses. Maximum is diagnostic only. Repeated 1k nested expansion took 72.1 / 78.5 µs median / p95. The standalone tree took 38.9 / 56.3 µs to expand and 59.2 / 89.0 µs to scroll five rows across 360 samples each.

The preceding eight captures per version at afc00c1d8 and e313f3894 showed no consistent scroll regression. Across 840 samples per version and shape, nested p95 went from 651.0 to 604.6 µs and wide from 665.1 to 676.8 µs under the original single-pass protocol. First encounters with the camera row coincided with text shaping spikes in both versions. The split replay supports a first-use cost but does not isolate a particular font cache. Revisit it if native interaction shows visible stalls.

Local files under `Build/` include `ScrollComparison.csv`, `LifecycleCleanStage4R{1,2,3}.csv`, `LifecycleHostStage4R{1,2,3}-<count>-<shape>.csv`, `LifecycleStage4Pairs.csv` and `LifecycleStage4Summary.csv`. Release ViewportTests, MonaCoreBoundaryTests and MonaViewportTests passed 389 cases with five opt-in skips. All ten MonaReview tests passed. The [row contract](../../../Runtime/Application/MonaWidgets.md#virtual-list-identity-and-data-sources) remains in force. No new runtime mechanism or editor default changed in Stage 4.

## Implementation Stages

### Stage 0: Establish the Release lifecycle baseline

- [x] Exercise fixed-height lists and trees without editor data. Record row creation, reuse, release, mounted count and elapsed time for idle, paint, scroll, narrow and restore, collapse and expand where applicable.
- [x] Separate tree projection, row work, measure, text shaping, arrangement, hit testing, expander changes and paint in a diagnostic run. Repeat on the real retained Outliner. Keep uninstrumented timings separate.
- [x] Record revision, host, raw samples, median and p95. Decide which experiments justify their complexity. Follow the [build](../../../Agents/BuildAndRun.md) and [test](../../../Agents/Testing.md) workflows.

### Stage 1: Evaluate row reuse across refreshes

- [x] Compare current reuse with a bounded list-local alternative. Check reset, capture, focus, drag, stale bindings and retained memory. Keep the simpler path if savings are small.

### Stage 2: Evaluate row binding before measurement

Deferred. Revisit only if changed depth still causes material extra passes after reuse. Recheck reparenting, filtering and hit geometry then.

### Stage 3: Evaluate layout and hit-test work

Deferred. Revisit layout and hit testing only with a measured residual cost. Preserve DPI, sibling geometry, popup and pointer routing.

### Stage 4: Verify and hand off to Outliner editing

- [x] Recheck the same Release workloads and applicable regression tests. Record retained changes, deferrals and remaining P0 evidence. Keep global pooling and subtree paint caching out of scope.

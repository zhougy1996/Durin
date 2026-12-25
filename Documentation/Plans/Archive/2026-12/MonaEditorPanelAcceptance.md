# Mona Editor Panel Acceptance Plan

Summary: Record the accepted World Outliner pilot, full-editor measurements and the checks required before workspace adoption.

Last reviewed: 2026-12-25

Status: Archived
Completed: 2026-12-25

## Current Status

[M0 P2](../../../Roadmaps/MonaRetainedEditorUI.md#p2-window-acceptance) closed on 2026-12-25 with owner approval. The owner accepted the existing performance evidence for the opt-in pilot after the successful physical retest at dc79da3fb. This supersedes the interim hold. M1 Details may begin. ImGui remains the docked default and fallback until M2 verifies the integrated workspace.

## Goal

Verify an editing session can move between the two Outliners without losing input, world state, selection or history. Measure the cost visible to the user with the viewport and Details active. Publish a reviewable pass or hold for starting M1. Keep the [feature freeze](../../../Roadmaps/MonaRetainedEditorUI.md#feature-freeze). Docking, changing defaults, retiring ImGui and speculative optimization are out of scope.

## Evidence boundaries

- Reuse the [P0 behavior matrix](MonaRetainedWorldOutliner.md#behavior-matrix), [P1 checks](MonaOutlinerEditing.md#stage-1-window-check) and [Release replay](MonaOutlinerEditing.md#release-browsing-replay). The latter timed panel CPU at c99262e4f. It omitted native delivery, presentation, full-frame work, memory and continuous drag. Its move timer started after mutation.
- Both views use the same editor model, commands and transaction owner. The temporary probes measured different host geometries. The results support the pilot decision only. Keep [Lifecycle Stages 2 and 3](MonaVirtualizedWidgetLifecycle.md#implementation-stages) deferred.

## Implementation Stages

### Stage 0: Verify the integrated workflow and fallback

- [x] Run the focused Release regression and a scripted full-editor interaction check. On 2026-12-25 at 0b92b7eda all 28 `FMonaWorldOutlinerTests.*` cases in ViewportTests passed. See Stage 3 for the separate window runs.
- [x] Restore native parent focus on approved foreground close and share toolkit history commands between the menu, ImGui and the retained Outliner. Keep text undo local. At b9e26cbbd plus this fix, full Debug and Release builds passed. Release runs of ViewportTests, MonaViewportTests, EditorShellTests, EditorHostToolTests, EditorOperationTests, AssetEditorFamilyTests and MaterialEditingPersistenceTests passed 816 cases with seven skips.
- [x] Owner reported a clean physical Windows retest after dc79da3fb. This covers tree undo and redo, local text history, title-bar close, immediate main-window undo and the return to Mona. The original focus and shortcut defects are closed.

The owner accepted the P1 functional checks, full-editor probes and targeted retest together. The longer uninterrupted scenario matrix was not repeated. Keep the [fallback procedure](../../../Editor/Architecture/LevelEditing/ViewportEditing.md#retained-world-outliner-window) available.

### Stage 1: Freeze a comparable setup and prove the measurements

- [x] Record the actual setups and limits in Stage 2. Strict comparison moves to M2, where docking will change host geometry. The following budgets remain the reference for that comparison.

#### Measurement contract

| Metric | Sample boundary | Allowance above matching ImGui |
| --- | --- | ---: |
| Panel CPU | Non-overlapping panel input, command, refresh and UI draw preparation intervals on the editor thread. Include each interval once. Separate shared editor work and render-thread costs in attribution. | Larger of 10% or 0.10 ms |
| Editor frame | Consecutive raw main editor frame intervals in ms, including waiting. Report action frames and all frames separately, with missed 60 Hz deadlines. | Larger of 5% or 0.50 ms |
| Input to first correct present | Native event receipt to the first successful present with the corresponding visible state on the affected window. Track viewport and Details separately where applicable. | Larger of 10% or 1.00 ms |
| Incremental private bytes | Process private bytes minus the median of its matched both-closed steady control. Sample at identical frame boundaries. Retain absolute bytes, signed delta, peak and post-close residual. | Larger of 15% or 4 MiB |

For each run, workload, phase and metric, compute nearest-rank median and p95 separately. Pass when Mona is at most ImGui plus the larger allowance at **both** ranks. Keep maxima as diagnostics. Report baseline drift and repeat negative or unstable memory deltas before drawing conclusions. Idle has no input latency. Never substitute zero for a missing sample.

The [ImGui Draw zone](../../../../Engine/Source/Editor/LevelEditor/Private/Panels/WorldOutlinerPanel.cpp) and [Mona refresh](../../../../Engine/Source/Editor/LevelEditor/Private/Panels/MonaWorldOutliner.cpp) have different boundaries. Account for input outside Draw and [surface preparation](../../../../Engine/Source/Runtime/Mona/Private/Application/MonaApplication.cpp) including root update and packet creation. Do not charge all windows to one panel or sum overlapping scopes.

Use [MonaReview](../../../../Engine/Source/Runtime/Mona/Private/Rendering/MonaReview.cpp) with a fresh absolute `DURIN_MONA_REVIEW` path per process and `DURIN_MONA_FRAMES_ONLY` unset for surface data. Check shutdown flush and reject capped or incomplete captures. The [frame counters](../../../../Engine/Source/Runtime/Launch/Private/EngineLoop.cpp) and surface CSV alone cannot prove event latency. Link monotonic timestamps, event ID, target window, expected state, frame or packet and present outcome. A reused stale snapshot, submission or unrelated main-window present cannot end the timer. Account for coalesced motion explicitly. Lost discrete inputs fail. Missing attribution stays open.

### Stage 2: Capture paired browse workloads

- [x] Review full-editor Release captures with default pacing and uncapped presentation. Keep first exposure, steady use and the repeated-scroll exception separate.

#### Release window diagnostic, 2026-12-25

Ran ahead of the walkthrough at the owner's request. Base 3f33c02a1, Win64-Release-DurinEditor, temporary LevelEditor probe (SHA256 prefix 9E6748A73EF4), Windows 10.0.26300, i7-14700KF, RTX 3090 driver 616.64, Vulkan default pacing. Three fresh process pairs per scene in AB/BA/AB order, normal caches. Main surface 3840 × 2064, focused 2916 × 1866 viewport with Details. A drew docked ImGui (tree height 482 px). B left that dock empty and opened the native 960 × 1440 Mona surface. This measures the shipped host shapes including the second window. Geometry is unequal.

Local raw captures are `Build/win[01][sn][1234].csv` (0 ImGui, 1 Mona, s Sandbox startup with 10 Actors, n same plus 990 in-memory four-way nested Actors). Logs, probe copies, `report.py` and `results.csv` are under `Build/windowprobe/`. Used 940 ticks, startup diagnostics and full MonaReview. Expand at 90, idle 121–420, then 15 filter/clear cycles (camera or Actor 000) and 15 collapse/expand cycles five frames per state. Nested scroll made three 60-frame round trips. State changes were scripted inside the running editor. No input-to-present, private memory, selection or edit scores.

The third small pair lost focus for 362 of 800 Mona frames. Kept both captures and repeated the pair as s4. Retained focused pacing outliers. In n2 Mona and n3 ImGui, 400 of 800 intervals exceeded 25 ms with over 20 ms in render sync each. RHI fence waits alternated with short frames. Average throughput obscures this and the evidence does not isolate the second swapchain. Check frame pacing with an empty native window before changing widgets.

Times in ms are medians of three run statistics. First project frame varied from 840 to 1372 across runs. Mona Open took 40–104 and the first native prepare took 21–54. These scopes overlap startup. The small scene's first empty-result filter took 5.14 across two UI builds on Mona versus 0.82 on ImGui. Exclude first actions from repeat columns. Sum action and next UI build for both hosts because Mona prepares before panel refresh. UI build covers the whole editor.

| Scene / host | Frame median / p95 (121–920) | Idle UI | Repeat scroll UI | Filter / clear / expand (two builds) |
| --- | ---: | ---: | ---: | ---: |
| 10 ImGui | 16.66 / 17.68 | 0.57 | — | 0.77 / 0.79 / 0.70 |
| 10 Mona | 16.66 / 18.44 | 0.72 | — | 1.09 / 1.07 / 0.91 |
| 1000 ImGui | 16.64 / 17.78 | 1.44 | 1.35 | 0.98 / 2.92 / 2.46 |
| 1000 Mona | 16.64 / 18.02 | 0.37 | 1.21 | 1.26 / 1.37 / 0.91 |

Mona reused all idle snapshots but prepared surface packets each frame. Nested repeated scroll spent 0.89 ms in native preparation. Relative scroll cost changed sign between runs. No optimization or migration decision follows from this pass.

#### Uncapped Release repeat, 2026-12-25

Base ba5208b69, LevelEditor probe SHA256 prefix 71342F54D413. Repeated the same fixtures, host order, geometry and frame ranges above with Release host settings `VSyncEnabled=0` and `FrameRateLimit=0`. Temporarily logged Vulkan swapchain selection at info level. All main and secondary windows used Immediate. All 12 runs stayed focused during sampling. Local CSVs, logs, `report.py`, `results.csv` and `pairs.py` are in `Build/unpaced/`. The cold column measures project first frame in a fresh process with normal caches. Other columns use the same steady UI and frame definitions as above, in ms.

| Scene / host | Cold | Frame mean / p95 | Idle UI | Repeat scroll UI | Filter / clear / expand (two builds) |
| --- | ---: | ---: | ---: | ---: | ---: |
| 10 ImGui | 653.2 | 2.596 / 3.404 | 0.159 | — | 0.330 / 0.339 / 0.337 |
| 10 Mona | 669.5 | 2.648 / 3.576 | 0.170 | — | 0.471 / 0.424 / 0.462 |
| 1000 ImGui | 681.5 | 2.595 / 3.373 | 0.535 | 0.491 | 0.503 / 1.202 / 1.151 |
| 1000 Mona | 715.3 | 2.643 / 3.661 | 0.194 | 0.866 | 0.751 / 0.784 / 0.541 |

Mona Open took 17.7–21.8 ms and first surface preparation 19.7–21.6 ms. Small first filter took 2.67 ms versus 0.45 for ImGui. In the 9,600 steady intervals only one exceeded 16.67 ms (17.51 ms, including 17.29 ms sync). The prior two affected runs alternated above 25 and below 5 ms for all 800 frames each. With Immediate even thresholds scaled to 1.5× and 0.5× each run's mean yielded at most four consecutive alternating frames. This implicates presentation pacing without isolating the precise wait or measuring display cadence.

Nested repeated scroll UI cost more on Mona in all pairs. Its median surface preparation rose from about 0.40 to 0.79–0.81 ms by the third traversal in two runs, staying near 0.41 in the other. Median draws and uploaded bytes stayed at 90 and 65,808. Scene submission time also rose in those two runs. The evidence does not isolate widget reuse. Keep the optimization hold.

#### Pair review before rescoring

On 2026-12-25 the raw-data audit at dc79da3fb checked 14 default-paced and 12 uncapped captures from the earlier revisions above. Local audit files are `Build/MonaP2/dc79da3fb/audit/{audit.py,runs.csv,pairs.csv}`. The run index retains input hashes and the excluded s3 pair. All six uncapped pairs stayed within the frame allowance at both ranks over frames 121–920. Grouping all actions hid the following observation.

| 1k nested repeat scroll, frames 801–920 | ImGui p95 ms | Mona p95 ms | Frame limit ms |
| --- | ---: | ---: | ---: |
| Pair 1 | 3.956 | 4.178 | 4.456 |
| Pair 2 | 3.432 | 4.260 | 3.932 |
| Pair 3 | 3.400 | 3.390 | 3.900 |

Treat pair 2 as unresolved. Recheck with equal geometry and the planned sample count before diagnosing it. Earlier hosts differed in size, the workload used internal state changes and the files lack event-to-present correlation and matched memory controls. These are diagnostics only. Keep first-exposure and repeat samples separate. Preserve paced runs as evidence of sensitivity to synchronization.

The extended 1k and 10k wide and nested comparison was not run in these native windows. Carry the representative workloads and the unresolved tail into the integrated workspace review.

### Stage 3: Exercise live edits and window lifetime

- [x] Exercise companion lifecycle and shared history with a temporary toolkit probe in the full Windows Release editor at 0b92b7eda. Local logs and frame captures are in `Build/P2walk/`. The first two drag attempts used logical coordinates where native input expects pixels. Corrected for 200% DPI in walk3 and walk4. No production change.

On Sandbox startup, walk3 and walk4 ran 30 and 10 unchanged-scene cycles respectively. Each reopened Mona, routed Ctrl+F, text and Escape through the application handler, switched focus both ways, requested a duplicate open, closed the companion and toggled the ImGui panel. Each close returned to one window, released the weak window and tree references and ended native surface submissions with no drag or pointer capture. Private memory fluctuated around 1124–1149 MiB in walk3. This does not establish leak freedom or isolate per-host memory.

Both runs then used two transient Actors, committed a filter, cancelled one drag with Escape without history and attached B to A on the next drag. After close, toolkit undo, redo and undo restored the expected parent each time. The restored build restarted with only the immediate surface. These runs did not exercise physical keyboard delivery.

Automatic focus return varied. Earlier runs regained main focus. In walk4 all 11 close checks found the main native window unfocused and no routed focus 25 ticks after close. Explicit main activation restored both every time. The owner reproduced this with the title-bar X.

After the fix, two Release runs with a temporary event probe in the full editor restored both native and routed main focus on all 22 close requests without explicit test reactivation. Both drove Ctrl+Z and Ctrl+Y after a drag in Mona. The second also dispatched undo, redo and undo to the main window immediately after close. The expected parent changed at each step. See local logs in `Build/P2history/`. The owner subsequently passed the physical retest in Stage 0.

The separate timed edit matrix, isolated per-host lifetime measurements and mixed-DPI coverage remain outside this pilot result.

### Stage 4: Decide and publish

- [x] Record the owner's final pass for the pilot. The uncapped mean frame difference was about 0.05 ms in both measured scenes. The focus and history fixes passed physical retest. No further Outliner tuning or standalone benchmark work is required for M1.
- [x] Transfer adoption checks to [M2 Editor Workspace](../../../Roadmaps/MonaRetainedEditorUI.md#p2-window-acceptance). Before switching defaults, compare equal usable panel sizes with the same viewport and a both-closed memory control. Measure the four metrics above, separate cold and steady use, and revisit repeated scroll, range selection, edits and drag under load. Verify focus, mixed DPI, PIE transitions, lifetime and rollback in the docked workspace. Preserve ImGui until the [retirement criteria](../../../Roadmaps/MonaRetainedEditorUI.md#panel-adoption-and-retirement) are met.

# Mona Retained World Outliner Plan

Summary: Deliver an opt-in virtualized World Outliner with search, shared actor selection and viewport focus in a separate retained window.

Last reviewed: 2026-12-25

Status: Archived
Completed: 2026-12-25

## Current Status

P0 closed on 2026-12-25 as an opt-in Windows pilot. The owner completed the functional review and the [virtualized widget lifecycle handoff](MonaVirtualizedWidgetLifecycle.md#stage-4-evidence) is complete. [P1 editing](MonaOutlinerEditing.md) closed on 2026-12-25. [P2 window acceptance](MonaEditorPanelAcceptance.md) closed on 2026-12-25 for the opt-in pilot. ImGui remains the default and fallback.

The owner moved both the immediate window baseline and the matched Mona performance run to [P2](../../../Roadmaps/MonaRetainedEditorUI.md#p2-window-acceptance) so they can compare equivalent editing workflows. No native performance pass is claimed. The [comparison protocol](#comparison-protocol), budgets and unresolved CPU observations carry forward.

### P0 acceptance record

The revised exit covers the [behavior matrix](#behavior-matrix), [window and teardown checks](#stage-2-window-evidence), automated coverage, functional review and panel CPU replay. The tested code at ac9b389dc is unchanged by this documentation handoff. The [editor contract](../../../Editor/Architecture/LevelEditing/ViewportEditing.md#retained-world-outliner-window) and [Mona row contract](../../../Runtime/Application/MonaWidgets.md#virtual-list-identity-and-data-sources) remain authoritative. See the [P1 handoff](MonaOutlinerEditing.md#integrated-review-and-handoff) for the subsequent editing scope.

On 2026-12-25 the owner confirmed completion of the [manual window review](#manual-window-review). No specific failures or per-case device details were supplied. P0 covers browsing, search, shared selection, framing and read-only inspection. Hierarchy edits and visibility commands belong to P1. The [Release handoff](MonaVirtualizedWidgetLifecycle.md#stage-4-evidence) records outstanding first-use, steady scroll and range-selection p95 outliers separately from native measurements.

On 2026-12-24, Win64-Debug-DurinEditor at `a6135fa34` plus the Stage 1 test changes passed the incremental `all` build and 450 cases across EditorHierarchyTests, ViewportTests, EditorShellTests, MonaCoreBoundaryTests and MonaViewportTests. One optional Details CSV capture skipped without `DURIN_MONA_ROWS`. No editor behavior or defaults changed.

The model tests move a matching child between identically named parents and remove the last match. The live tests verify empty results, direct level replacement, no level and idle refresh suppression. Two checks cover address reuse independently of allocator behavior. Removing and re-adding the same Actor at the same address must retire its row and expansion. Collecting an Actor and spawning a same-label replacement before draining events must invalidate the old key and snapshot. The latter does not require the allocator to return the same bytes.

With `DURIN_OUTLINER_TIMINGS=1`, EditorHierarchyTests ran alongside MonaViewportTests, then MonaCoreBoundaryTests ran separately. Local raw files under `Build/` are `Outliner-P0-a6135fa34-model.txt` (128 samples) and `Outliner-P0-a6135fa34-tree.txt` (64 pull and 128 publication samples). At 10k rows the single rename median / nearest-rank p95 was 27.7 / 52.3 µs wide and 16.9 / 31.7 µs nested. The ordinary mounted test recorded eight rows at both sizes in `Outliner-P0-a6135fa34-window.txt`. Projection / root update took 0.482 / 1.571 ms at 1k and 5.203 / 1.921 ms at 10k in single headless observations. These measurements exclude native input and first present.

**Baseline decision.** By user request, compare the current ImGui Outliner with Mona at the same revision, using the same hierarchy implementation, level and build settings. This isolates the view paths while including their actual refresh and selection costs. The historical pre-migration model timings below are background only. No historical checkout is required. Keep real-window interaction and first-present evidence separate from panel CPU measurements.

### Paired panel CPU replay

Use the [real panel fixture](../../../../Engine/Tests/Native/EngineTests/Private/Viewport/MonaWorldOutlinerTests.cpp) on Win64-Release-DurinEditor. The short 64-Actor case checks both paths in ordinary runs. Set `DURIN_OUTLINER_COMPARE` to a fresh absolute filename prefix under `Build/` for the test process only. Run `DevTool.bat test --preset Win64-Release-DurinEditor ViewportTests "Outliner/FOutlinerPanelComparison.Replay/*" --isolate --test-jobs 1`. Pass the four resulting CSV paths to [compare_outliner.py](../../../../Tools/MonaReview/compare_outliner.py). It validates completeness, host order and sample indices. Use `--legacy` for older single-pass traces only.

Each shape uses one real level and one editor selection set. Mount one panel at a time at 480 × 720, scale 1. Alternate ImGui first, Mona first, ImGui first. Each mount starts with 120 warmup frames and 600 idle samples. Replay 35 top-to-bottom-and-back positions twice, including the initial top position. `scroll_first` warms exactly the sampled viewports. Only pair 1 represents process-first content exposure. Later mounts can share warm resources. `scroll_steady` repeats the route immediately. Report both separately with median, nearest-rank p95 and maximum. Apply CPU allowances only to median and p95. Use isolated processes for fresh samples. The route skips intervening rows and does not simulate application startup.

Then replay 35 samples each for filter, expansion, range and move. Enter each prefix of `camera` and clear five times. Expand from collapsed. Select the full visible Actor range from the first row. Move the last Actor between the root and the first Actor, then restore its original parent before switching hosts. Exclude collapse, range anchor reset, level mutation and fixture setup from the measured update. Include the cost of processing the resulting hierarchy change.

The CPU timer covers the scripted action and one headless panel frame through ImGui Render or Mona Refresh and widget root Update. ImGui receives control state directly and applies pending ranges after drawing. Mona uses its search field, tree scroll offset, toolbar buttons and Shift+End. This measures action processing without waiting for a subsequent highlight repaint. The ImGui context uses its default font. The retained root uses the Mona application font backend. No native event queue, 60 Hz pacing, presentation, viewport, Details or private-byte sampling is included. Apply the CPU allowance as a diagnostic only. Keep the [window comparison](#comparison-protocol) open.

### Paired CPU results

On 2026-12-24 at `c892b2923` plus this fixture, all five isolated cases passed. The four local `Build/OutlinerCompare01-<count>-<shape>.csv` traces contain 18,600 samples. `Build/OutlinerPairedResults.csv` contains all 144 per-pair comparisons. LevelEditor built, ViewportTests passed 221 ordinary cases (four optional captures run separately and one Details capture skipped) and all ten MonaReview tests passed.

Each cell shows ImGui / Mona milliseconds, taking the middle of three run medians. Evaluate the limits on individual pairs, never on these summaries.

| Shape | Idle | Scroll | Filter | Expand | Range | Move |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 1k wide | 13.888 / 0.024 | 12.847 / 2.237 | 1.052 / 1.498 | 12.383 / 7.405 | 13.569 / 9.397 | 12.528 / 4.985 |
| 1k nested | 5.463 / 0.013 | 5.692 / 1.106 | 0.708 / 0.920 | 5.349 / 3.520 | 6.063 / 3.321 | 5.506 / 1.649 |
| 10k wide | 63.061 / 0.013 | 89.742 / 1.634 | 6.760 / 6.732 | 88.621 / 16.557 | 105.034 / 26.202 | 86.421 / 16.355 |
| 10k nested | 145.762 / 0.025 | 100.390 / 3.608 | 6.470 / 13.683 | 92.772 / 76.989 | 119.494 / 116.854 | 109.192 / 59.688 |

Twelve comparisons exceeded the diagnostic allowance. Filter medians missed in all six 1k pairs and in 10k nested pairs 1 and 2. All filter p95 values stayed within budget. The first letter of `camera` matches every Actor label. The second narrows the results to the camera path. On 1k wide, pooling the 15 samples per prefix for diagnosis, the median at `ca` was 1.310 / 2.370 ms while clearing took 11.929 / 5.119 ms. Profile the transition to a small result set separately from restoring the full tree.

The other four misses were expand and range median and p95 in 10k nested pair 2. Mona range medians were 116.854, 141.975 and 41.272 ms across the three pairs. ImGui idle medians also varied from 92.859 to 171.115 ms. Repeat on a quiet host and split selection processing from projection and row refresh before attributing the variation to a specific implementation. Idle, scroll and move stayed within the CPU allowance across all pairs.

### Release panel comparison and bottlenecks

On 2026-12-24, two uninstrumented [paired replays](#paired-panel-cpu-replay) at `8effc6eee` passed all five cases each with `--preset Win64-Release-DurinEditor`. Each invocation used a fresh prefix, `Build/OutlinerRelease01` or `Build/OutlinerRelease02`. The eight CSV files contain 37,200 samples. `Build/OutlinerReleaseResults.csv` retains the 288 individual comparisons. Use Release for optimization priorities. The original native window gates remain open.

Each cell shows milliseconds as median / p95, taking the median across six run statistics for each host. Miss counts apply the CPU allowance to each original pair separately. Scheduling varied substantially between captures. For example, 10k nested Mona range medians spanned 3.10–9.58 ms.

| Shape | Action | ImGui | Mona | Median / p95 misses out of six |
| --- | --- | ---: | ---: | ---: |
| 1k wide | Filter | 0.032 / 0.438 | 0.065 / 0.563 | 0 / 5 |
| 1k wide | Range | 0.444 / 0.899 | 0.489 / 1.486 | 3 / 6 |
| 1k wide | Expand | 0.303 / 0.755 | 0.508 / 1.208 | 5 / 6 |
| 1k nested | Filter | 0.045 / 0.729 | 0.102 / 1.053 | 1 / 4 |
| 1k nested | Range | 0.612 / 1.158 | 0.785 / 1.658 | 3 / 4 |
| 1k nested | Expand | 0.515 / 1.407 | 0.734 / 1.362 | 6 / 4 |
| 10k wide | Filter | 0.313 / 10.046 | 0.352 / 3.742 | 2 / 0 |
| 10k wide | Range | 7.706 / 15.471 | 3.273 / 8.645 | 0 / 0 |
| 10k wide | Expand | 6.219 / 12.042 | 1.189 / 3.587 | 0 / 0 |
| 10k nested | Filter | 0.312 / 12.922 | 0.332 / 4.110 | 1 / 0 |
| 10k nested | Range | 13.725 / 18.216 | 7.175 / 12.005 | 0 / 0 |
| 10k nested | Expand | 12.775 / 17.349 | 2.013 / 5.167 | 0 / 0 |

Of 54 misses, 51 came from 1k scenes, including four scroll p95 misses. The other three were 10k filter medians. No idle or move comparison missed.

Between clean captures, all five cases passed with temporary scoped timers and an alternating expansion experiment. The probes were removed before the second clean build. Local `Build/OutlinerPhases01-*.csv` and `Build/OutlinerReleasePhases.csv` hold raw samples and per-pair medians in microseconds. Timers overlap, particularly input with selection synchronization and synchronization with projection. The following diagnostic medians pool relevant action samples and do not enter the budget checks.

- **Range selection.** [Tree selection](../../../../Engine/Source/Editor/LevelEditor/Private/Panels/WorldOutlinerTreeSelection.h) synchronizes after input and again during [panel refresh](../../../../Engine/Source/Editor/LevelEditor/Private/Panels/MonaWorldOutliner.cpp). On 10k nested rows, gathering visible Actors took 2.01 ms, applying the range 2.10 ms and the two synchronizations together 4.27 ms. The next unchanged selected frame spent 1.33 of 1.34 ms synchronizing. Prioritize skipping unchanged projections while preserving silent pruning, external selection, hidden rows, cursor changes and source replacement. ImGui applied the range after drawing and took 36.91 ms on that next frame. Its per-row linear membership lookup deserves attention only if the legacy path remains a practical blocker.
- **Expansion.** The [hierarchy](../../../../Engine/Source/Editor/LevelEditor/Private/Panels/WorldOutlinerHierarchy.cpp) submits open leaf IDs that [MTreeView](../../../../Engine/Source/Runtime/MonaCore/Private/Widgets/MTreeView.cpp) resolves and discards. On alternating expand actions, scan current nodes for open Actor branches while preserving root and folder handling and the model's durable overrides. This reduced submitted IDs from 10,001 to 2,501 nested or one wide. Median 10k nested expansion fell from 2.736 to 1.690 ms. Each of twelve shape/pair comparisons improved, but 1k nested only fell from 0.430 to 0.420 ms. Consider this for dense expansion only. Avoid a full scan on sparse updates and verify formerly childless Actors still restore expansion after attachment.
- **Search.** In the clean 10k nested runs, Mona's pooled medians were 0.906 ms for `c`, 0.553 ms for `ca`, 0.212 ms for `camera` and 3.033 ms for clearing. Clearing restores the entire visible order. In the probe run, clearing spent under 0.001 ms setting the model filter, 0.354 ms preparing tree refresh and 1.974 ms updating the widget root. Reuse expansion work here before considering a new search index. Profile row construction separately on small scenes where branch pruning barely helped.

### Selection and expansion optimization

On 2026-12-24 at `7d7b7c0f1` plus this change, Win64-Release-DurinEditor built LevelEditor and passed 223 ViewportTests and 11 EditorHierarchyTests. Four optional captures ran separately and the unrelated Details CSV case skipped. New cases cover same-size replacement, primary changes, filtering and a former leaf gaining a child after expand-all. The [selection and expansion contract](../../../Editor/Architecture/LevelEditing/ViewportEditing.md#world-outliner-hierarchy-and-selection) keeps invalidation local to the retained view.

Two clean [paired replays](#paired-panel-cpu-replay) passed all five cases each. The eight `Build/OutlinerOptimized0{1,2}-*.csv` files contain 37,200 samples. `Build/OutlinerOptimizedResults.csv` has 48 of 288 comparisons over the ImGui allowance, down from 54. Of these, 45 were at 1k and three were 10k nested filter medians. Neither 10k expansion nor range missed. Absolute timings varied sharply. The 10k nested range median across six runs rose from 7.175 to 16.480 ms for Mona and from 13.725 to 30.134 ms for unchanged ImGui. The second capture took 196 seconds against 66 seconds for the first. Use a quiet repeat for absolute costs.

Between those captures, an isolated Release experiment alternated the original and optimized paths on consecutive actions, reversing parity in the second pair. It also measured one frame holding the full selection before resetting the anchor. All five cases passed. The temporary switches were removed before the second clean replay. Local `Build/OutlinerAB01-*.csv` and `Build/OutlinerAlternating.csv` preserve raw and per-pair results. Each cell below shows original / optimized Mona milliseconds, the median of three pair medians with 17 or 18 samples per variant per pair.

| Shape | Range | Hold selection | Expand |
| --- | ---: | ---: | ---: |
| 1k wide | 0.447 / 0.407 | 0.041 / 0.002 | 0.458 / 0.439 |
| 1k nested | 0.420 / 0.375 | 0.047 / 0.002 | 0.474 / 0.450 |
| 10k wide | 6.586 / 5.189 | 1.180 / 0.007 | 2.914 / 1.310 |
| 10k nested | 9.777 / 7.486 | 1.447 / 0.006 | 3.622 / 2.205 |

All twelve pairs improved the median of each targeted action. The largest repeatable saving was avoiding selection work on unchanged frames. Small-scene expansion improvements were modest and its p95 still exceeded the ImGui allowance in all twelve 1k runs. Profile row realization and layout before adding more state. These results leave the native window gates open.

### Manual window review

Run `DevTool.bat run --project Sandbox\Sandbox.dproject` on Windows, open GrayboxStage15 and choose **Window → Panels → Mona World Outliner**. Keep the viewport and immediate Details visible. Record revision, display scales, pass/fail and reproduction steps for each row. Use a disposable level for any edits. This functional pass can proceed independently of the timed comparison.

| Exercise | Expected result |
| --- | --- |
| Ctrl+F, compose Chinese with an IME, mix Latin text, commit, then search for `camera`. Cancel a new draft with Escape and clear the filter. | No dropped or repeated text. Text shortcuts stay in Search. Cancellation restores the committed filter. Clearing restores expansion. |
| Ctrl/Shift select across scrolled rows, press F with tree focus, then pick another Actor in the viewport. Hide it by filtering or collapsing. | Framing works. Viewport, tree and Details agree. Hiding a row preserves selection. Selection and framing leave undo history unchanged. |
| Move between different DPI displays, resize, switch focus during a draft and close/reopen during interaction. | Hit targets follow rendered rows. No stuck focus, capture or stale callbacks. An uncommitted draft cancels on focus loss. |
| Switch levels, then enter and leave PIE with F5. Inspect runtime Actors and attempt a hierarchy drop. | Only the current world responds. Inspection works, edits are unavailable and stopping restores the editor view. |
| Close Mona, use the immediate Outliner and reopen Mona. | The default panel remains usable. World, shared selection and undo history survive the switch. |

### Data and selection progress

The [Outliner contract](../../../Editor/Architecture/LevelEditing/ViewportEditing.md#world-outliner-hierarchy-and-selection) now covers the shared hierarchy source and native Mona projection. The concrete source fills the actor browsing role of UE 5.8 `ISceneOutlinerHierarchy`. Durin coalesces `PendingOperations` by object lifetime and resolves final state at drain time. It does not expose partially processed trees. The conservative full-refresh threshold is 256 distinct pending actors and folders combined. Level history with changed actor membership and unsafe branch removals can also rebuild. Both hosts use this model with independent view state.

On 2026-12-24 the Win64-Debug-DurinEditor run on `aec8dfce0` plus this change passed EditorHierarchyTests, ViewportTests, WorldTests, LevelMutationTests, SplineTests and EditorShellTests. The editor tests exercise a real level and Mona tree without a window, attachment, label coalescing, deletion, folder undo/redo, stale snapshots, external selection, hidden rows, range anchors and silent pruning. Bulk selection now deduplicates in input order with a temporary set.

The opt-in model fixture also timed a single rename with an empty filter. Local raw samples in `Build/OutlinerIncremental.csv` add a final rename column in microseconds. The 10k wide and nested median / p95 pairs in ms were 0.036 / 0.045 and 0.016 / 0.020. Rebuilds in the same run measured 158.870 / 208.118 and 130.924 / 161.250. The run shared the machine with ViewportTests. These exploratory samples cover only the model and exclude event collection, immutable forest creation and tree refresh. Measure these steps independently before tuning the batch cutoff.

### Stage 1 tree publication evidence

The UE 5.8 reference is `STreeView::RequestTreeRefresh` and the dirty linearization pass in `Runtime/Slate/Public/Widgets/Views/STreeView.h`. Mona consumes the latest queued snapshot before regenerating table rows. The [tree contract](../../../Runtime/Application/MonaWidgets.md#tree-views) covers synchronous callers, expansion restoration and reentrant requests. At `bfaf03379` the Outliner still constructed a complete immutable forest even for hidden changes. The measurements below describe that snapshot path.

On 2026-12-24, `c10dd0e9a` plus this change passed MonaCoreBoundaryTests, MonaViewportTests, ViewportTests and EditorHierarchyTests on Win64-Debug-DurinEditor (360 cases). The [headless fixture](../../../../Engine/Tests/Native/EngineTests/Private/Viewport/MonaRetainedTests.cpp) uses `DURIN_OUTLINER_TIMINGS=1` with that selection. Extract `[TreePublish]` lines from the CTest log. The two ignored files `Build/TreePublishInitial.csv` and `Build/TreePublishIndexed.csv` each contain 128 samples in microseconds, before and after the storage and traversal optimization, both with visible-order reuse. Each shape has one root and either direct children or four children per branch, consecutive IDs, four warmups and 32 samples. The following 10k values are median / nearest-rank p95 milliseconds.

| Phase | Wide initial | Wide indexed | Nested initial | Nested indexed |
| --- | --- | --- | --- | --- |
| Validate and construct forest | 33.119 / 38.903 | 5.850 / 7.281 | 39.493 / 47.089 | 12.197 / 19.448 |
| Construct collapsed tree | 0.048 / 0.062 | 0.037 / 0.054 | 0.049 / 0.065 | 0.043 / 0.089 |
| Recursive expand and project | 26.543 / 32.203 | 3.165 / 4.461 | 33.823 / 36.867 | 11.208 / 15.188 |
| First root update | 0.147 / 0.228 | 0.137 / 0.223 | 0.147 / 0.216 | 0.135 / 0.210 |
| Refresh identical order with prebuilt forest | 5.313 / 7.026 | 1.791 / 2.277 | 10.017 / 13.023 | 4.984 / 8.541 |

These are exploratory CPU timings with concurrent tests. The 480 × 720 headless root mounts 36 empty rows at 20 pixels, with no additional generation for identical order. The reuse measurement excludes forest creation. Sparse keys have correctness coverage but no timing claim. Windowed actor collection, populated rows, rendering and presentation are still open. Structural churn and sparse keys still need measurement.

### Stage 1 on-demand children

UE 5.8 `STreeView::PopulateLinearizedItems` requests children through `OnGetChildren`. Scene Outliner supplies direct children in `SSceneOutliner::OnGetChildrenForOutlinerTree`. Durin keeps ordering in the hierarchy model and supplies branch hints so projection can skip child queries on collapsed rows. The [binding contract](../../../Runtime/Application/MonaWidgets.md#tree-views) leaves snapshot moves available to owned forests. The owner-controlled drag path below uses this binding.

On 2026-12-24, Win64-Debug-DurinEditor passed 364 cases across MonaCoreBoundaryTests, MonaViewportTests, ViewportTests and EditorHierarchyTests. Coverage includes revoked bindings, reveal and keyboard navigation, and a 10k-deep filter path. For a synthetic 10k-item provider including one root, tests counted zero child queries when collapsed, one on root expansion and one per branch on recursive expansion (2,500 four-way or one wide).

| Median / p95 in ms | Four-way | Wide |
| --- | ---: | ---: |
| Bind existing provider | 0.013 / 0.018 | 0.009 / 0.014 |
| Construct collapsed tree | 0.034 / 0.048 | 0.026 / 0.039 |
| Expand root | 0.035 / 0.057 | 6.345 / 8.731 |
| Expand all in one pass | 10.724 / 13.079 | 5.894 / 7.093 |

Local `Build/TreePullSinglePass.csv` records 32 samples after four warmups per shape with `DURIN_OUTLINER_TIMINGS=1` and concurrent tests. The earlier two-pass recursive expansion in `Build/TreePull.csv` measured 15.854 / 20.052 and 10.214 / 13.554 ms respectively. These provider timings exclude real model construction, filtering, row mounting and rendering. A wide expanded root still projects all siblings. Measure real level refresh and window latency separately.

### Stage 1 drag ownership

At the user's request, prepare P1 drag commands headlessly while keeping the P0 window read-only. UE 5.8 `SceneOutliner/Private/ActorMode.cpp` separates `CreateDragDropOperation`, `ValidateDrop` and `OnDrop`. The [editor adapter](../../../Editor/Architecture/LevelEditing/ViewportEditing.md#world-outliner-drag-commands) registers separate source and receiver callbacks with Mona. Snapshot reparenting now uses the same gesture path. The Stage 3 target contract below handles delivery independently of tree views.

On 2026-12-24 the Win64-Debug-DurinEditor run passed 450 cases across MonaCoreBoundaryTests, MonaViewportTests, ViewportTests, EditorHierarchyTests and LevelMutationTests. One optional Windows row timing capture was skipped without `DURIN_MONA_ROWS`. Headless gestures exercise grouped attachment, pending edits, changed selection, hover expansion, policy and source invalidation, folder cycles and naming conflicts, moves to folders and the level root, undo and redo.

P1 still needs editable window integration and physical read-only transitions during active drags. Measure large-selection preview cost before caching any validation result. The host must synchronize editor selection before drag detection.

### Stage 2 window evidence

The [native window](../../../Editor/Architecture/LevelEditing/ViewportEditing.md#retained-world-outliner-window) follows UE 5.8 `SSceneOutliner` in composing a search field, a virtual tree and a status area. The two retained Level Editor pilots share native window creation. The Outliner keeps its own read-only view and forwards selection and focus only.

On 2026-12-24 the Win64-Debug-DurinEditor incremental build of all targets succeeded. MonaCoreBoundaryTests, MonaViewportTests, ViewportTests, EditorHierarchyTests and EditorShellTests passed 425 cases. One optional Details timing capture was skipped without `DURIN_MONA_ROWS`. [Mounted window tests](../../../../Engine/Tests/Native/EngineTests/Private/Viewport/MonaWorldOutlinerTests.cpp) cover toolbar actions, search drafts and cancellation, text focus, keyboard navigation, framing, external reveal, label and visibility changes, scrolling, filtering, resizing, level removal, close under capture and reopening.

The headless window used a real editor level with wide sibling lists and the Mona application font backend. At 480 × 360 and 480 × 720, the bound is the ceiling of body height divided by 28 logical units plus one possible partial row. There is no overscan. The final Debug run measured one expansion at 480 × 360 per size with concurrent tests. Projection includes the expansion callback and selection reconciliation. The subsequent root update includes row construction, measurement and layout.

| Actors | Mounted rows | Projection (ms) | Root update (ms) |
| ---: | ---: | ---: | ---: |
| 1,000 | 8 | 0.645 | 1.186 |
| 10,000 | 8 | 5.694 | 1.250 |

Standalone roots without an initialized Mona application created temporary font backends and measured 233–320 ms for the root update. Use the application lifecycle for this test. These single observations do not qualify the comparison budgets.

For a native smoke run, set `DURIN_MONA_OUTLINER=1` and `DURIN_MONA_REVIEW` to a fresh absolute CSV path, then run `.\DevTool.bat run --project Sandbox\Sandbox.dproject -- --exit-after-ticks=20`. The final run opened the ten-actor Sandbox level, recorded 21 native samples at 600 × 900 with 44 draws each in local `Build/MonaOutlinerStage2Final.csv` and exited normally. This checks rendering and teardown. Interactive cross-window focus, PIE and matched latency measurements remain open.

### Stage 3 command routing

UE 5.8 `SSceneOutliner::BindCommands` maps mode actions and appends the supplied list. `FUICommandList::ConditionalProcessCommandBindings` stops on a disabled or non-repeatable match. Durin uses [scoped command lists](../../../Runtime/Application/MonaWidgets.md#command-lists) with a single enclosing list. The tree inherits panel commands and explicitly forwards only framing to the toolkit. Both Outliners use the same primary-selection action. The default framing chord requires plain F, preventing Ctrl+F from accidentally framing. Multiple appended lists remain outside this pilot.

On 2026-12-24 the five Stage 2 targets passed 431 tests on Win64-Debug-DurinEditor at `09f2328f1` plus this change. One optional Details timing capture was skipped without `DURIN_MONA_ROWS`. [Command tests](../../../../Engine/Tests/Native/EngineTests/Private/Viewport/MonaRetainedTests.cpp) cover exact modifiers, repeat, disabled shadowing, duplicate mappings, direct execution, self-removal and parent expiry. Repeating the 20-tick Sandbox launch with `DURIN_MONA_REVIEW=Build/MonaOutlinerCommands.csv` opened 10 actors, recorded 21 native samples and exited normally. This launch only checks window startup, rendering and shutdown.

### Stage 3 binding contexts

UE 5.8 `TCommands` associates typed command sets with a named `FBindingContext`. `FInputBindingManager` registers commands, checks default chords across related contexts and tracks active bindings. Durin keeps [one command set per toolkit](../../../Editor/Architecture/LevelEditing/ViewportEditing.md#retained-world-outliner-window). The registry rejects parent and child chord conflicts during registration and live rebinding. Removing a context invalidates its handles. The command list hierarchy independently controls which actions a focused widget can execute.

Outliner shortcuts and menu hints now read live bindings. The viewport shares framing and Actor editing with the Outliner while preserving visualizer priority. The retained pilot stays read-only. Rebinding is in memory with one chord per command. Settings persistence, alternate chords and collision checks against held camera navigation remain open.

On 2026-12-24 the Win64-Debug-DurinEditor incremental build of all targets succeeded on `0cf2d9586` plus this change. The five Stage 2 targets passed 433 cases with one optional Details timing sample skipped without `DURIN_MONA_ROWS`. Automated coverage includes registration conflicts, retirement, live tree and ImGui rebinding, menu labels, remapped viewport duplication and exact Delete modifiers. The 20-tick Sandbox launch with `DURIN_MONA_OUTLINER=1` and `DURIN_MONA_REVIEW=Build/MonaOutlinerBindings.csv` opened 10 actors, recorded 21 native samples and exited normally. Physical keyboard interaction remains a Stage 4 check.

### Stage 3 viewport command priority

UE 5.8 `SLevelEditor` appends global play actions, `SEditorViewport` maps widget modes through a command list and `FLevelEditorViewportClient` gives the component visualizer an input opportunity. Durin registers PlayWorld above LevelEditor and nests ComponentVisualizer under Viewport. The Outliner is a sibling of Viewport. Shared Duplicate and Delete commands use the same handles for components and Actors. The [viewport route](../../../Editor/Architecture/LevelEditing/ViewportEditing.md) allows a component to consume a rejected operation. Toolbar and keyboard tool changes use the same client actions. The [PIE route](../../../Editor/Architecture/LevelEditing/PlayInEditorArchitecture.md#editor-integration) stays available when editor tools are suspended. Conflicts with shortcuts outside the workspace registry still need separate coverage.

On 2026-12-24 the Win64-Debug-DurinEditor incremental build of all targets succeeded on `ab51a6d1c` plus this change. The five Stage 2 targets passed 434 cases with one optional Details timing sample skipped without `DURIN_MONA_ROWS`. Automated tests cover conflicting parent chords, sibling isolation, remapped play and gizmo keys, text priority, remapped spline commands, blocked deletes and drag ownership. Starting Sandbox with `DURIN_MONA_OUTLINER=1`, `DURIN_MONA_REVIEW=Build/MonaViewportRouting.csv` and `--exit-after-ticks=20` opened 10 actors, recorded 21 native samples and exited normally. This startup check did not exercise physical keyboard input.

### Stage 3 incremental folder updates

UE 5.8 `FActorFolders` reports folder creation, deletion and moves. `SSceneOutliner` queues item operations. Durin [queues folder GUIDs alongside actor keys](../../../Editor/Architecture/LevelEditing/ViewportEditing.md#world-outliner-hierarchy-and-selection) and publishes one consistent result per drain. Folder renames that preserve order can reuse an unfiltered tree binding. Deletion promotes surviving children before the model retires their parent. History compares restored folder records when actor membership is unchanged. Record lookup can still scan the folder array. Filtered edits still recompute search visibility.

On 2026-12-24 the ten Win64-Debug-DurinEditor targets from the previous validation passed 901 cases on `fbdf22f51` plus this change. One optional Details timing sample was skipped. [Projection tests](../../../../Engine/Tests/Native/EngineTests/Private/Viewport/DetailsSelectionTests.cpp) cover coalesced renames, transient folders, promotion, filtered moves and undo/redo. [Attachment tests](../../../../Engine/Tests/Native/EngineTests/Private/Editor/EditorActorAttachmentTests.cpp) check root-only move notifications. The rootless actor undo regression also passed. A 20-tick Sandbox launch opened ten actors and captured 21 native samples at 600 × 900 in `Build/MonaFolderEvents.csv`. The launch checked startup, rendering and shutdown without physical drags.

### Stage 3 actor hierarchy queries

UE 5.8 `AActor::ForEachAttachedActors` follows reverse component links. `FActorFolders` keeps folder queries separate from attachment traversal. Durin shares [same-level actor queries](../../../Editor/Architecture/LevelEditing/ViewportEditing.md#actor-structure-commands) across the editor subsystem, Outliner and viewport gizmos. Selection roots reuse shared ancestor paths. Folder edits visit affected subtrees once per execution and can stop early during preview. Moving a folder indexes its level's folder records once per validation. No second attachment tree survives a query.

On 2026-12-24 the ten Win64-Debug-DurinEditor targets from the previous validation passed 899 cases on `47ef17d9e` plus this change. One optional Details timing sample was skipped. [Attachment tests](../../../../Engine/Tests/Native/EngineTests/Private/Editor/EditorActorAttachmentTests.cpp) cover a 32-link chain with 32 leaves, overlapping roots, early termination, component ownership, same-folder repair and undo/redo. A 20-tick Sandbox launch opened ten actors and captured 21 native samples at 600 × 900 in `Build/MonaHierarchyQuery.csv`. This checked startup and rendering. Physical dragging and large-subtree hover latency remain unmeasured.

### Stage 3 actor hierarchy validation

UE 5.8 `FActorMode::ValidateDrop` uses the editor's `CanParentActors` reason for attachment feedback. Durin shares [typed command validation](../../../Editor/Architecture/LevelEditing/ViewportEditing.md#actor-structure-commands) between previews and guarded execution. Transform rules participate in validation. Both Outliner adapters surface the subsystem's rejection text. The existing boolean APIs preserve their command-specific no-op behavior.

On 2026-12-24 the Win64-Debug-DurinEditor incremental build of all targets passed on `dc8c1910d` plus this change. The previous nine targets and PythonReflectionIntegrationTests passed 897 cases with the optional Details timing sample skipped. [Actor tests](../../../../Engine/Tests/Native/EngineTests/Private/Editor/EditorActorAttachmentTests.cpp) compare preview and execution issues, diagnostic text and history. They also cover retired destinations, same-folder detachment and same-parent snapping. [Drop tests](../../../../Engine/Tests/Native/EngineTests/Private/Viewport/DetailsSelectionTests.cpp) check error forwarding. A 20-tick Sandbox launch opened ten actors and captured 21 native samples at 600 × 900 in `Build/MonaHierarchyValidation.csv`. This checked startup, rendering and shutdown without physical drags.

### Stage 3 editor drop targets

UE 5.8 separates `ParseDragDrop`, `ValidateDrop`, `UpdateOperationDecorator` and `OnDrop` on `ISceneOutlinerMode`. Durin uses a narrower [drop target interface](../../../Editor/Architecture/LevelEditing/ViewportEditing.md#world-outliner-drag-commands). It resolves a transient payload on each preview and delivery. A typed validation result drives feedback and gates execution. Both Outliner adapters use the same hierarchy policy. The P0 native window remains source-only.

On 2026-12-24 the Win64-Debug-DurinEditor incremental build of all targets passed on `e621a5bf6` plus this change. The same nine targets passed 847 cases with the optional Details timing sample skipped. [Drop target tests](../../../../Engine/Tests/Native/EngineTests/Private/Viewport/DetailsSelectionTests.cpp) cover a receiver without a tree, permission changes between preview and release, stale sources, failed commands, selection and level changes, rejection feedback and immediate payload round trips. A 20-tick Sandbox launch opened ten actors and captured 21 native samples at 600 × 900 in `Build/MonaDropTargets.csv`. Physical drags were not exercised.

### Stage 3 typed editor drag payloads

UE 5.8 uses `FDecoratedDragDropOp` for default and temporary feedback, `FActorDragDropOp` for weak actor identities and `FSceneOutlinerDragDropOp` for Outliner-specific decoration. Durin exposes [actor and folder operations](../../../Editor/Architecture/LevelEditing/ViewportEditing.md#world-outliner-drag-commands) under a shared level-scoped base. [Tree receivers](../../../Runtime/Application/MonaWidgets.md#tree-drag-and-reparenting) validate their own targets. The P0 window can originate a drag while keeping hierarchy editing disabled. Mixed actor and folder selection, viewport receivers and external file exchange remain out of scope.

On 2026-12-24 the Win64-Debug-DurinEditor incremental build of all targets passed on `8fc2961f5` plus this change. The previous eight targets and LevelMutationTests passed 844 cases with one optional Details timing sample skipped. [Two independent views](../../../../Engine/Tests/Native/EngineTests/Private/Viewport/DetailsSelectionTests.cpp) exercise typed identities, source-only rejection, receiver feedback, expired bindings, attachment and undo. [Tree tests](../../../../Engine/Tests/Native/EngineTests/Private/Viewport/MonaRetainedTests.cpp) cover continuous hover and reject custom rows bypassing release validation. A 20-tick Sandbox launch opened ten actors and captured 21 native samples at 600 × 900 in `Build/MonaTypedDrag.csv`. The launch verified startup, rendering and shutdown. Typed drag input was simulated.

### Stage 3 desktop drag and drop

UE 5.8 stores the operation on `FSlateUser`. `FSlateApplication` routes enter, leave and drop against the current path. It removes the operation before invoking drop handlers and reports the result through `FDragDropOperation`.

[Mona](../../../Runtime/Application/MonaWidgets.md#drag-and-drop) shares the desktop user's gesture across retained roots. The original host keeps focus and native capture. The receiving root owns local target paths, preview and auto-scroll. A release can switch roots without an intervening move. Standalone roots keep local sessions. The viewport needs a receiver before it can consume editor operations.

On 2026-12-24 the Win64-Debug-DurinEditor incremental build of all targets passed on `d5ed95859` plus this change. Eight targets passed 759 cases with the optional Details timing sample skipped. The [desktop drag test](../../../../Engine/Tests/Native/EngineTests/Private/Viewport/ViewportDisplaySourceTests.cpp) injects native events into two simulated windows with different scales. It covers threshold crossing, stale capture loss, release-time transfer, rejection outside both windows, cancellation during leave, destination retirement and exactly-once completion. A 20-tick Sandbox launch opened the ten-actor Outliner and produced 21 native samples at 600 × 900 in `Build/MonaDesktopDrag.csv`. This verifies rendering and shutdown. Physical cross-monitor dragging remains unverified.

### Stage 3 desktop hit testing

UE 5.8 uses `SWindow::GetWindowGeometryInScreen` to relate window layout to the desktop. `FSlateApplication::LocateWindowUnderMouse` prefers the platform window under the cursor and can fall back to window order. `FHittestGrid` narrows candidates before reconstructing a widget path.

[Mona](../../../Runtime/Application/MonaWidgets.md#native-surfaces) separates the physical hit from the capture recipient. Each root indexes its existing arranged clips. GLFW supplies live hover only. Arbitrary points use registered window order and cannot account for external applications.

On 2026-12-24 the Win64-Debug-DurinEditor incremental build of all targets passed on `c2488c425` plus this change. Eight targets passed 758 cases with the optional Details timing sample skipped. [Surface tests](../../../../Engine/Tests/Native/EngineTests/Private/Viewport/ViewportDisplaySourceTests.cpp) simulate negative origins, differing DPI, overlap, capture, movement and retirement. [Root tests](../../../../Engine/Tests/Native/EngineTests/Private/Viewport/MonaRetainedTests.cpp) cover cell boundaries, rearrangement and rejection of a covered drop. A 20-tick Sandbox launch with `DURIN_MONA_OUTLINER=1` opened 10 actors and recorded 21 native samples at 600 × 900 in `Build/MonaDesktopHit.csv`. Physical drags across monitors remain unverified.

### Stage 3 path geometry

UE 5.8 pairs a widget with its geometry in `FArrangedWidget` and supports per-recipient pointer translation through `FWidgetAndPointer`. `FWeakWidgetPath::ToWidgetPath` can recover cached geometry or arrange children along the path. `FEventRouter::Route` translates the event for a recipient when required. `STableRow` converts drag positions to local space and `STableViewBase::Tick` obtains panel geometry before regenerating items.

Durin's [geometry contract](../../../Runtime/Application/MonaWidgets.md#input-and-cancellation) uses one layout table for hit testing, painting and path resolution. Weak paths resolve the current layout slot when pinned. The router binds each recipient’s geometry to the original surface event. A layout request preserves sibling geometry until the next arrangement. Detachment invalidates the slot immediately. Scrolling moves the full bounds independently of clipping. The current model handles axis-aligned layouts and uniform surface scale. Arbitrary render transforms and virtual pointer redirection remain open.

On 2026-12-24 the Win64-Debug-DurinEditor incremental build of all targets passed on `7fdf45a4c` plus this change. The same eight targets passed 756 cases with the optional Details timing sample skipped. The [geometry tests](../../../../Engine/Tests/Native/EngineTests/Private/Viewport/MonaRetainedTests.cpp) cover clipped origins, exclusive maximum edges, capture outside bounds, invalidation while bubbling, slot reuse, scaling during a stationary drag and two virtual lists sharing a layout pass. The multi-column header regression passed after preserving sibling geometry. A 20-tick Sandbox launch with `DURIN_MONA_OUTLINER=1` opened 10 actors and recorded 21 native samples in `Build/MonaPathGeometry.csv`. The launch checked startup and rendering. Physical multi-monitor DPI transitions were not exercised.

### Stage 3 widget paths and event routing

UE 5.8 uses `FWidgetPath` for current routing, `FWeakWidgetPath` between dispatches and `FEventRouter` for routing policies. [Mona](../../../Runtime/Application/MonaWidgets.md#input-and-cancellation) pins weak paths for one delivery and shares leaf-first bubbling across pointer input, keyboard input, navigation and drag targets. Focus and capture loss stay direct. Hover and drag share branch transitions. Mona uses root-local logical coordinates and live layout. It has no preview tunnel.

On 2026-12-24 the Win64-Debug-DurinEditor incremental build of all targets passed on `7e32256ec` plus this change. The eight targets below passed 754 cases with the optional Details timing sample skipped. The [retained tests](../../../../Engine/Tests/Native/EngineTests/Private/Viewport/MonaRetainedTests.cpp) include reparenting a captured and focused leaf during bubbling. The original handler finishes once, ownership is revoked and a subsequent event follows the new branch after refocus. A 20-tick Sandbox launch with `DURIN_MONA_OUTLINER=1` opened 10 actors and recorded 21 native samples in `Build/MonaWidgetPath.csv`. This was a startup and rendering check only.

### Stage 3 desktop focus and capture

UE 5.8 `FSlateApplication::SetUserFocus` checks the user's focus version across callbacks. `FSlateUser` holds weak focus and pointer capture paths. [Mona](../../../Runtime/Application/MonaWidgets.md#native-surfaces) follows the same ownership split for one desktop user. The application resolves the native leaf and the focused root owns widget paths. Game bindings retain press history and command references. They no longer maintain independent focus and capture flags. Multiple users and per-touch capture remain outside this stage.

On 2026-12-24 the Win64-Debug-DurinEditor incremental build of all targets passed on `46cfe4c78` plus this change. The eight targets listed below passed 753 cases with the optional Details timing sample skipped. Injected events cover child and root focus, redirecting a transfer during capture loss, inactive character input, minimization, delayed native events, pointer ownership and stale PIE release. The 20-tick Sandbox launch with `DURIN_MONA_OUTLINER=1` opened 10 actors, recorded 21 native samples in `Build/MonaDesktopUser.csv` and exited normally. This launch did not exercise physical window switching.

### Stage 3 play-window input

UE 5.8 wraps the PIE viewport in `SGlobalPlayWorldActions`. Its key handler offers input to `GlobalPlayWorldActions` and leaves unmatched keys unhandled. Durin installs a [dedicated input route](../../../Editor/Architecture/LevelEditing/PlayInEditorArchitecture.md#dedicated-play-window) on the native scene window. The session owns Stop, Pause or Resume, and Step. The toolbar and the play window invoke that same list. Only workspace code can start a session. The dedicated window does not enqueue a second copy of its input into editor ImGui. The embedded viewport joins the same route during capture.

UE 5.8 `FSceneViewport::AcquireFocusAndCapture` pairs focus and capture. `OnFocusLost` clears the key state and `UGameViewportClient::LostFocus` can flush player presses. Durin keeps click-to-capture on both destinations. A focus gain on another window can suspend gameplay before the old window reports loss. A press cancelled by pause or focus loss stays suppressed until release or a fresh press. The [embedded handoff](../../../Editor/Architecture/LevelEditing/PlayInEditorArchitecture.md#embedded-play-viewport) leaves the initiating click with the editor.

On 2026-12-24 the Win64-Debug-DurinEditor incremental build of all targets succeeded on `4e3086a96` plus this change. The five Stage 2 targets plus InputActionTests, WorldTests and SandboxGameplayTests passed 752 cases with one optional Details timing capture skipped without `DURIN_MONA_ROWS`. The [native PIE test](../../../../Engine/Tests/Native/EngineTests/Private/Viewport/SceneViewportResourceTests.cpp) uses native windows, a test RHI and injected application messages. It covers direct launch, rebinding after opening, disabled Step, repeat, key release, focus loss, late events, restart and deferred Stop. The 20-tick Sandbox launch with `DURIN_MONA_OUTLINER=1` and `DURIN_MONA_REVIEW=Build/MonaPIEActions.csv` opened the Outliner with 10 actors, recorded 21 native samples and exited normally. Physical keyboard and Alt+Tab verification remain open.

On 2026-12-24 the Win64-Debug-DurinEditor incremental build of all targets succeeded on `7df054380` plus the shared input change. The same eight targets passed 753 cases with the optional Details timing capture skipped. The embedded test uses simulated focused hosts and recording handlers to check editor ownership before capture, initiating click release, held keys and buttons across pause, focus ordering, host replacement and normal delivery after teardown. A 20-tick Sandbox launch with `DURIN_MONA_OUTLINER=1` recorded 21 native samples for 10 actors in `Build/MonaPIEInputOwnership.csv`. This startup check did not drive PIE. Physical keyboard, pointer capture and Alt+Tab checks across both destinations remain open.

### Stage 3 input ownership

UE 5.8 `STableRow` tracks presses through release and cancels deferred selection after drag detection. `SSceneOutliner::OnOutlinerTreeSelectionChanged` skips Direct changes and guards mode dispatch against reentry. Durin routes [selection intents](../../../Runtime/Application/MonaWidgets.md#owner-controlled-selection) before the list changes membership because only the editor knows about hidden actors. The [Outliner bridge](../../../Editor/Architecture/LevelEditing/ViewportEditing.md#world-outliner-hierarchy-and-selection) also owns local highlights and expansion input. Folder drag detection uses this same press decision.

On 2026-12-24 the Win64-Debug-DurinEditor incremental build of all targets succeeded. The scoped test run passed 368 cases across MonaCoreBoundaryTests, MonaViewportTests, ViewportTests and EditorHierarchyTests. One optional Windows row timing capture was skipped without `DURIN_MONA_ROWS`. Headless input covers modifier precedence, delayed release, grouped drag with a hidden actor, cursor movement, select-all, folder and level highlights, blank clicks, external selection, expander hit testing and search. The Stage 2 tests above add mounted search and reopen coverage. Stage 3 extends that coverage below.

UE 5.8 `SSceneOutliner::SetKeyboardFocus` targets the tree and `OnKeyDown` routes commands to the browsing mode. `FActorBrowsingMode` can scroll a selection into view while leaving framing to the viewport. Durin keeps native key events in the focused window and sends the primary Actor through a viewport callback. Ctrl+F is a local search shortcut. Selection reconciliation runs when Mona publishes the visible order, independently of expansion notifications.

On 2026-12-24 the Win64-Debug-DurinEditor incremental build of all targets succeeded on `0a6d0335c` plus this change. The five Stage 2 test targets passed 429 cases with one optional Details timing capture skipped without `DURIN_MONA_ROWS`. Two simulated platform windows exercise the application message handler, gain before loss, delayed keys, text priority and reactivation. [Viewport picking](../../../../Engine/Tests/Native/EngineTests/Private/Viewport/ViewportPickingContractTests.cpp) uses a test picking backend and checks Details component targeting, event counts and undo history. Mounted tests also cover primary removal, undo and stale input around PIE transitions.

The Stage 2 Sandbox startup procedure with `DURIN_MONA_OUTLINER=1`, `DURIN_MONA_REVIEW=Build/MonaOutlinerStage3.csv` and `--exit-after-ticks=20` opened 10 actors and exited normally. All 21 native samples at 600 x 900 recorded 44 draws and 20 reused data. Physical focus transfer, mixed-DPI interaction and latency comparison remain Stage 4 work.

### Behavior matrix

The [immediate panel](../../../../Engine/Source/Editor/LevelEditor/Private/Panels/WorldOutlinerPanel.cpp), [row selection](../../../../Engine/Source/Editor/LevelEditor/Private/Panels/WorldOutlinerRowSelection.h) and [range anchor](../../../../Engine/Source/Editor/LevelEditor/Private/Panels/WorldOutlinerRangeSelection.h) define these expectations. Visible order means the entire expanded, filtered traversal including offscreen rows.

| Input | Expected result |
| --- | --- |
| Blank hierarchy click, level or folder click | Clear shared selection. Blank clears the local row. Otherwise select just the local level or folder. Applying actor selection resets that row. Expansion toggles do not select. |
| Actor press and release | Select on press. Preserve an existing multi-selection on a member until unmodified release over it without a drag. Ctrl toggles membership and anchors on the clicked actor even when removed. |
| Shift or Ctrl+Shift | Shift wins. Replace with the inclusive visible actor range, skipping folders and level. The target becomes primary and the next anchor. A missing or hidden anchor falls back to the target alone. |
| Ctrl+A and F | Select all visible actors in order, or focus the primary actor through the viewport. Require panel focus and give text editing priority. |
| Search, collapse and clear | Match names and type labels case-insensitively. Include ancestors and force open during search. Ignore individual expansion changes while searching. Preserve explicit expand/collapse-all changes for after clearing. Keep shared selection even when hidden. |
| Viewport pick | Update highlights, anchor and Details without replaying a selection command. P0 adds reveal for a new external pick when it passes the filter. Never clear search or undo a user collapse on routine refresh. |
| PIE or level switch | Replace the projection and invalidate old callbacks. Allow inspection, selection and focus in read-only mode. P0 exposes no world mutations in either mode. |

### Refresh and lifetime decisions

UE 5.8.0 CL 53629095 uses `SSceneOutliner::OnHierarchyChangedEvent`, guarded selection synchronization and `FActorBrowsingMode::OnItemSelectionChanged`. Adopt the separation between collection, presentation and user intent. The 10k rebuild cost and explicit architecture priority justify typed operations now. Queue by object lifetime, reconcile final membership once per refresh and retain a full refresh for ambiguous structural changes. Share a concrete source across panel implementations before extracting a polymorphic hierarchy interface.

| Trigger | Owner and action |
| --- | --- |
| Open, reopen, native close, toolkit shutdown | [Toolkit](../../../../Engine/Source/Editor/LevelEditor/Private/FLevelEditorToolkit.cpp) owns the pilot. Follow [Mona Details](../../../../Engine/Source/Editor/LevelEditor/Private/Panels/MonaDetails.cpp) for main-window parenting, restore/focus, weak close handler, delegate removal and destruction before context release. Invalidate outstanding row callbacks on close. |
| World, current level or play transition | [Context](../../../../Engine/Source/Editor/LevelEditor/Private/Workspace/LevelEditorContext.cpp) synchronizes and clears selection on replacement. Refresh after the last `SynchronizeActiveWorld` including play shortcuts. The hidden toolkit returns early, so synchronize before that return while the child is active. Reject input against stale world and level identities. |
| Actor or folder structure, attachment, label, undo/redo | LevelEditor listens to `ActorHierarchyChanged` and `ActorFolderChanged` for the displayed level. Coalesce before publishing. Reuse the panel collector's same-level attachment precedence over folder membership. Reapply the current filter after rebuild. Reconcile restored folder records and prune missing folder selection. |
| Search or expansion | The existing model owns matching and persistent expansion per view. Reproject without enumerating the world. Share collection code, keep the windows' search and expansion independent. |
| Selection and component edits | [Selection set](../../../../Engine/Source/Editor/LevelEditor/Private/Workspace/LevelEditorSelectionSet.cpp) owns membership. Use `OnActorSelectionApplied` for the anchor, then read the actual set and primary. Reconcile after context synchronization because pruning can be silent. Guard programmatic tree updates to avoid clearing component selection. |
| Visibility or recycled row | Direct `SetActorHiddenInGame` calls need no hierarchy change. Compare displayed rows against live visibility on refresh and fully bind newly realized rows. Avoid full forest rebuilds for styling. |

### Comparison protocol

[P2 owns this protocol](../../../Roadmaps/MonaRetainedEditorUI.md#p2-window-acceptance) for both hosts. The original reference configuration and budgets below remain recorded for reproducibility. The paired headless Release results do not replace either native capture.

Use [GrayboxStage15](../../../../Sandbox/Content/Levels/GrayboxStage15.dmap) from the same checkout for both hosts for the real workflow. For synthetic levels mirror the [model fixture](../../../../Engine/Tests/Native/EngineTests/Private/Editor/WorldOutlinerHierarchyModelTests.cpp) with 1,000 and 10,000 zero-based actors named `Actor 00000` onward. Use independent roots or parent index `(i - 1) / 4` for every non-root, with a camera last. Exclude fixture construction. Start each workload fresh with all branches open except for expand-all.

Use the same i5-13400F, GTX 1060 6 GB, Win64-Debug-DurinEditor, 480 × 720 client content pixels, 100% DPI, fixed camera, 60 Hz pacing and unchanged viewport and Details. Record driver and actual dimensions. Run one Outliner at a time in a quiet lane. Warm up 120 frames, then capture three runs of 600 frames per case. Replay idle, scroll down and back, type and clear `camera`, expand from collapsed, Shift-select first through last and move the last actor between root and first actor. Alternate direction or reset outside timed actions. Tag at least 30 actions per active run and report per-run median and nearest-rank p95 separately for action frames.

Proposed acceptance limits relative to the matching immediate run, fixed before retained measurements. Apply each limit to both median and p95. Allow panel CPU +10% or 0.10 ms, frame time +5% or 0.5 ms, event-to-first-present latency +10% or 1 ms and incremental private bytes above the panel-closed baseline +15% or 4 MiB. Use the larger allowance in each pair. Require no lost input or stale presentation. Retain raw traces under `Build/`. Missing event or present correlation leaves latency open.

**Open evidence.** Use the existing `LevelEditor.WorldOutliner` CPU zone for the immediate panel. The [panel replay](#paired-panel-cpu-replay) exercises live levels in a test host. A matched window capture still needs equivalent fixtures in the editor, native input replay, frame and memory measurements and correlation to first present.

### Stage 0 model evidence

On 2026-12-24, `EditorHierarchyTests` passed all eight cases on `92da75457` plus the new test, with the CPU and preset above. Set `DURIN_OUTLINER_TIMINGS=1` for this target through the [test workflow](../../../Agents/Testing.md). Each shape uses four warmups and 32 samples. Save the `[Outliner]` lines from CTest's `Testing/Temporary/LastTest.log` before the next test. Local raw data in `Build/OutlinerModel.csv` contains 128 rows in microseconds. Values below are median / nearest-rank p95 in milliseconds.

| Shape | Rebuild sorted inputs | Set all expanded | Filter for camera |
| --- | --- | --- | --- |
| 1k wide | 8.968 / 11.613 | 0.306 / 0.395 | 0.711 / 0.972 |
| 1k nested | 9.391 / 10.048 | 0.315 / 0.490 | 0.723 / 0.908 |
| 10k wide | 104.871 / 111.940 | 3.260 / 3.503 | 7.183 / 7.918 |
| 10k nested | 108.661 / 122.108 | 3.366 / 4.054 | 7.430 / 8.251 |

These are warm Debug model operations on unchanged inputs. Set-all overwrites existing entries. Row virtualization cannot reduce this rebuild cost. Count rebuilds separately in Stage 1 and require zero during idle, scrolling and selection. Profile collection, sorting and tree publication independently before adopting UE-style incremental operations. Also isolate bulk selection because `SetSelectedActors` currently scans accumulated membership for each candidate.

## Goal

Open the retained window from LevelEditor, find an actor by label or type, select it, focus it in the viewport and inspect it in Details. Picking in the viewport must update the tree. Keep the immediate panel as the default and route world edits through existing tools until P1. Selection and camera focus must leave the level and undo stack unchanged.

## Implementation Stages

### Stage 0: Freeze behavior and comparison workloads

- [x] Trace the immediate panel, its row and range helpers and [shared selection](../../../Editor/Architecture/LevelEditing/ViewportEditing.md#shared-selection). Record the [behavior matrix](#behavior-matrix) and intentional changes before coding.
- [x] Pin a real level, exercise wide and nested model fixtures at 1k and 10k rows, and set the [comparison protocol](#comparison-protocol) and budgets.
- [x] Establish the same-revision ImGui panel CPU reference for the six workloads with live synthetic levels.
- [x] Transfer the immediate window baseline for all six workloads and raw traces to [P2](../../../Roadmaps/MonaRetainedEditorUI.md#p2-window-acceptance). Capture remains outstanding.
- [x] Identify the existing refresh signals and host window lifetime hooks. Record [owners](#refresh-and-lifetime-decisions) and unavailable window evidence.
- [x] Close Stage 0 with the behavior matrix, same-revision panel CPU baseline, budgets and refresh ownership.

### Stage 1: Project the existing hierarchy into Mona

- [x] Restore dense expansion from current branches while preserving leaf intent and the sparse path.

- [x] Independently of window capture, reuse [FWorldOutlinerHierarchyModel](../../../../Engine/Source/Editor/LevelEditor/Private/Panels/WorldOutlinerHierarchyModel.h) for order, matching, ancestors and durable expansion. Share input collection with the immediate panel. Publish a level root, folders and actors through [MTreeView](../../../../Engine/Source/Runtime/MonaCore/Public/Widgets/MTreeView.h).
- [x] Coalesce typed actor changes, patch sibling lists and retain stable IDs across moves and full refreshes. Reject commands against superseded snapshots.
- [x] Assign stable nonzero IDs per live identity within a world. Guard actor pointer reuse and stale callbacks with lifetime checks. Retire mappings on removal or world replacement. Keep filtered expansion temporary and restore surviving branches when search clears.
- [x] Coalesce tree requests, preserve the visible index when order and selectability match, and measure forest, projection and row costs independently.
- [x] Bind the existing hierarchy and query ordered children on demand. Verify branch query counts and revocation without a second forest.
- [x] Route owner-controlled drops through a headless editor adapter and await authoritative hierarchy changes. Keep editing disabled on the P0 surface.
- [x] Extend [hierarchy tests](../../../../Engine/Tests/Native/EngineTests/Private/Editor/WorldOutlinerHierarchyModelTests.cpp) and [live projection tests](../../../../Engine/Tests/Native/EngineTests/Private/Viewport/DetailsSelectionTests.cpp) with duplicate labels, moves, deletion, address reuse, no level, empty results and level replacement. Exit when visible order and expansion match the matrix and unchanged frames queue no tree refresh.

### Stage 2: Mount a searchable virtual tree

- [x] Use the [retained Details window](../../../Editor/Architecture/LevelEditing/LevelEditorDetails.md#retained-component-pilot) as a host reference. Add an opt-in LevelEditor action, a single retained root and deterministic close and reopen. Keep runtime read-only status, hidden actor styling, counts, empty states and expand or collapse all.
- [x] Bind search to the shared filter. Verify keyboard traversal, reveal, scrolling, text focus and cancellation. Rebind every recycled row's label, icon, state and callbacks. Keep mutation commands disabled in this pilot.
- [x] Exit when headless tests show live rows bounded by viewport capacity plus documented overscan at both fixture sizes. Check scroll to end and back, filter clearing, resize and close during input. Record projection cost independently of row creation.

### Stage 3: Synchronize editor selection and focus

- [x] Reconcile input and tree publication directly, skip unchanged frame projections and detect silent pruning.

- [x] Verify explicit actor gestures and guarded selection projection against a headless Mona tree. Preserve hidden editor selection, keep the last toggled range anchor and restore highlights after re-expansion.
- [x] Route table press, release and keyboard intents through the editor. Keep level and folder highlights local, protect hidden multi-selection and separate expander input from drag detection.
- [x] Bind the dedicated PIE window to session actions and verify that claimed keys, game input and retired window events stay separate.
- [x] Coalesce folder events and update surviving Outliner branches incrementally through folder edits and replay.
- [x] Share actor hierarchy queries and traverse selected subtrees for folder edits.
- [x] Report structured actor hierarchy issues from the same rules in preview and guarded execution.
- [x] Share hierarchy command validation and delivery across Outliner adapters and keep feedback independent of acceptance.
- [x] Separate typed actor and folder payloads from tree row gestures and validate commands in the receiving view.
- [x] Share one desktop drag operation across retained roots and cover path transfer, release, cancellation and reentrant completion.
- [x] Translate native pointer samples through desktop space, resolve window occlusion and project captured events across windows.
- [x] Resolve geometry per path node and verify clipped hits, captured coordinates, drag feedback and sibling layout stability.
- [x] Share widget paths and event routing for hits, focus, capture and drag targets, including reparenting during dispatch.
- [x] Resolve native focus and capture for a single desktop user and cover child activation, reentrant transfers, late loss and retirement.
- [x] Share the captured PIE route across both destinations and test held keys, mouse releases, pause, window changes and explicit recapture.
- [x] Resolve viewport chords through component, viewport and workspace contexts. Keep PIE controls available outside viewport editing and suppress conflicting actions during a transform.
- [x] Register toolkit and Outliner contexts once per workspace and share live command handles across the retained tree, ImGui menus and scene viewport.
- [x] Route search, toolbar and tree commands by focus scope. Share the toolkit framing action between the immediate and retained Outliners.
- [x] Integrate the selection bridge and verify focus transfer between the search field and tree. Keep text editing ahead of panel shortcuts.
- [x] In headless tests, match UE `SSceneOutliner`'s `AllowInvisibleItemSelection(true)` behavior at the editor boundary. [Mona trees](../../../Runtime/Application/MonaWidgets.md#tree-views) prune hidden rows. Preserve editor selection on collapse or filtering and restore highlights on reveal. Distinguish an external pick from a refresh so collapse stays collapsed. Preserve ordinary Mona tree defaults.
- [x] Exit when tests cover both directions with Details and viewport, offscreen picks, hidden selections, Ctrl/Shift ranges, F focus, external delete and undo, PIE entry and exit, stale callbacks and reopening. Assert one effective selection change per gesture and no edit history entry.

### Stage 4: Verify the pilot and publish the handoff

- [x] Compare [optimized Release paths](#selection-and-expansion-optimization) with the same-revision ImGui panel and the previous Mona behavior.

- [x] After Stage 3, follow the [build](../../../Agents/BuildAndRun.md) and [test](../../../Agents/Testing.md) workflows for affected editor hosts, hierarchy, selection and Mona consumers. Record revision, coverage and reproduction settings.
- [x] Replay both panels in the test host and record [CPU outliers](#paired-cpu-results) separately from native window evidence.
- [x] Hand off the matching retained window run and budget analysis to P2 together with the immediate baseline.
- [x] Record owner completion of the [functional window review](#manual-window-review) separately from headless coverage and timed window measurements.
- [x] Close the scoped pilot with [acceptance evidence](#p0-acceptance-record), bounded rows, safe teardown and published contracts. Carry the outstanding measurements and diagnostic budget misses into the roadmap. Keep defaults unchanged.

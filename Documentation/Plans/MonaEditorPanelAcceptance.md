# Mona Editor Panel Acceptance Plan

Summary: Decide whether the World Outliner pilot can advance to M1 using a real editor walkthrough, verified fallback and matched ImGui and Mona window measurements.

Last reviewed: 2026-12-25

Status: Active
Completed:

## Current Status

[M0 P2](../Roadmaps/MonaRetainedEditorUI.md#p2-window-acceptance) starts at Stage 0. The owner accepted P1 Stages 1–5. The [P1 handoff](MonaOutlinerEditing.md#integrated-review-and-handoff) leaves one continuous editor walkthrough, fallback and the native comparison open. No measured window result or approval exists yet. ImGui remains the default and Mona stays opt-in.

## Goal

Verify an editing session can move between the two Outliners without losing input, world state, selection or history. Measure the cost visible to the user with the viewport and Details active. Publish a reviewable pass or hold for starting M1. Keep the [feature freeze](../Roadmaps/MonaRetainedEditorUI.md#feature-freeze). Docking, changing defaults, retiring ImGui and speculative optimization are out of scope.

## Evidence boundaries

- Reuse the [P0 behavior matrix](MonaRetainedWorldOutliner.md#behavior-matrix), [P1 checks](MonaOutlinerEditing.md#stage-1-window-check) and [Release replay](MonaOutlinerEditing.md#release-browsing-replay). The latter timed panel CPU at c99262e4f. It omitted native delivery, presentation, full-frame work, memory and continuous drag. Its move timer started after mutation.
- Compare the current ImGui and Mona implementations on one revision. Both use the same editor model, commands and transaction owner. Test both together for interoperability and separately for timing. Leave [Lifecycle Stages 2 and 3](MonaVirtualizedWidgetLifecycle.md#implementation-stages) deferred.
- The owner checks the physical interaction and approves the decision. Engineering prepares disposable scenes, validates timing and event correlation, runs the paired captures and reports exceptions. Record the build and actual environment for every result. Follow [build](../Agents/BuildAndRun.md) and [test](../Agents/Testing.md) guidance. A defect fix requires rerunning affected cases and their paired controls.

## Implementation Stages

### Stage 0: Verify the integrated workflow and fallback

Use a disposable saved level with distinguishable transforms, a nested branch and two sibling folders. Keep the main viewport and ordinary Details visible. Open **Window → Panels → World Outliner** and **Mona World Outliner** on Windows. Use one session for the sequence. Record revision, display setup, outcome and any failed step. Reuse individual command coverage unless the combined run exposes a discrepancy.

- [ ] Pick in the viewport, filter in Mona and change a multi-selection in ImGui. Check highlights, primary Actor and Details. Frame the primary Actor. Verify filtering preserves hidden selections and browsing adds no undo record.
- [ ] With a pending Details change, toggle visibility, rename using Chinese and Latin IME input and switch focus during a second draft. Check commit, Escape, text shortcut ownership and no double dispatch. Copy across panels, paste and undo in the other host.
- [ ] Create a folder from selected parent and child Actors. Drag through a collapsed branch and both scroll edges. Verify a valid drop, a rejected cycle and one undo for the accepted move. Try Escape and actual focus or capture loss. Change the selection during delete confirmation and verify that no replacement is deleted.
- [ ] Switch levels with an open draft. Enter PIE during a gesture, inspect the runtime world and return. Check that stale operations disappear, play remains read-only and editor actions work again.
- [ ] Make a reversible edit in Mona. Follow the [fallback procedure](../Editor/Architecture/LevelEditing/ViewportEditing.md#retained-world-outliner-window). Check the same selection and Details, undo and redo in ImGui, reopen Mona and check the result. Restart with automatic opening disabled and verify access to ImGui. History is checked before restart.

Exit after the owner records a clean sequence or a successful retest. Stop timed acceptance on a failure. If a scenario is unavailable, record the gap. Keep the opt-in fallback available throughout.

### Stage 1: Freeze a comparable setup and prove the measurements

- [ ] Record one Windows revision, binary identity, CPU, GPU, driver, OS, renderer, fonts, display refresh, VSync, DPI, client rectangles and pacing. Use Win64-Release-DurinEditor as the proposed primary build following the owner's Release preference. The [original reference](MonaRetainedWorldOutliner.md#comparison-protocol) used Debug on i5-13400F and GTX 1060 6 GB. Record agreement on hardware and build changes before scoring. Never mix presets or machines within a pair.
- [ ] Target 480 × 720 usable panel pixels at 100% DPI and 60 Hz. Fix scene camera, rendering options, viewport pixels, Details state, selection and visible background panels. Match usable client area after chrome. Record tree body height and visible row count. Closing a docked panel can resize the viewport. Reserve the same space or restore dimensions before sampling. Keep the main editor visible and rendering with the tested panel focused. Record native window and surface count, focus, occlusion and throttling.
- [ ] Prepare a both-closed control, ImGui only and Mona only. Disable automatic companion opening for closed and ImGui runs. Explicitly hide ImGui for Mona runs. Verify only the intended Outliner draws and receives input. Include unavoidable host and swapchain costs in end-to-end results. Report any unmatched geometry or background work before treating a pair as comparable.
- [ ] Dry-run a native selection, scroll and drop per host. Trace the input sequence to a verified state change and the first successful present containing that change. Demonstrate detection of a missing event and a stale frame. Verify the closed control, clock alignment, sample counts and capture overhead. Block scoring for any metric without comparable evidence.

#### Measurement contract

| Metric | Sample boundary | Allowance above matching ImGui |
| --- | --- | ---: |
| Panel CPU | Non-overlapping panel input, command, refresh and UI draw preparation intervals on the editor thread. Include each interval once. Separate shared editor work and render-thread costs in attribution. | Larger of 10% or 0.10 ms |
| Editor frame | Consecutive raw main editor frame intervals in ms, including waiting. Report action frames and all frames separately, with missed 60 Hz deadlines. | Larger of 5% or 0.50 ms |
| Input to first correct present | Native event receipt to the first successful present with the corresponding visible state on the affected window. Track viewport and Details separately where applicable. | Larger of 10% or 1.00 ms |
| Incremental private bytes | Process private bytes minus the median of its matched both-closed steady control. Sample at identical frame boundaries. Retain absolute bytes, signed delta, peak and post-close residual. | Larger of 15% or 4 MiB |

For each run, workload, phase and metric, compute nearest-rank median and p95 separately. Pass when Mona is at most ImGui plus the larger allowance at **both** ranks. Keep maxima as diagnostics. Report baseline drift and repeat negative or unstable memory deltas before drawing conclusions. Idle has no input latency. Never substitute zero for a missing sample.

The [ImGui Draw zone](../../Engine/Source/Editor/LevelEditor/Private/Panels/WorldOutlinerPanel.cpp) and [Mona refresh](../../Engine/Source/Editor/LevelEditor/Private/Panels/MonaWorldOutliner.cpp) have different boundaries. Account for input outside Draw and [surface preparation](../../Engine/Source/Runtime/Mona/Private/Application/MonaApplication.cpp) including root update and packet creation. Do not charge all windows to one panel or sum overlapping scopes.

Use [MonaReview](../../Engine/Source/Runtime/Mona/Private/Rendering/MonaReview.cpp) with a fresh absolute `DURIN_MONA_REVIEW` path per process and `DURIN_MONA_FRAMES_ONLY` unset for surface data. Check shutdown flush and reject capped or incomplete captures. The [frame counters](../../Engine/Source/Runtime/Launch/Private/EngineLoop.cpp) and surface CSV alone cannot prove event latency. Link monotonic timestamps, event ID, target window, expected state, frame or packet and present outcome. A reused stale snapshot, submission or unrelated main-window present cannot end the timer. Account for coalesced motion explicitly. Lost discrete inputs fail. Missing attribution stays open.

### Stage 2: Capture paired browse workloads

- [ ] Use [GrayboxStage15](../../Sandbox/Content/Levels/GrayboxStage15.dmap) and four synthetic saved fixtures. Use 1,000 and 10,000 Actors named from `Actor 00000`, either independent roots or parent index `(i - 1) / 4` with integer division for each non-root. Use a camera last. Verify counts, labels, attachments and camera before starting. Exclude fixture construction. Save a matching initial snapshot for each workload.
- [ ] Run three independent pairs per scene and workload with host order ImGui first, Mona first, ImGui first. Start a fresh process per host and pair. Measure a matching closed control before opening. Keep loading and shader preparation outside browse timing. Record application launch and first panel open separately from content exposure.
- [ ] Warm the top view for 120 frames. Capture 600 frames per run with at least 30 tagged actions per active workload. Use the same event schedule and stable target identities. Reset outside the measured interval. Keep raw input paths and achieved outcomes. If a panel needs extra actions to reach the same state, report them.

| Workload | Replay and checks |
| --- | --- |
| Idle | No input. Inspect refresh, snapshot reuse, viewport pacing and background work. |
| Scroll | Traverse 35 top-to-bottom-and-back positions matching P1, then immediately repeat the route in a separate 600-frame block. Report first exposure and steady separately. Track first camera visibility and new text. |
| Search | Type each prefix of `camera` and clear five times. Separate narrowing, empty results if applicable and restoration. Preserve IME checks in Stage 0. |
| Expand | Reset to collapsed outside timing. Measure Expand all through correct visible branches. Record mounted rows and body height. |
| Range | Shift-select first to last from a reset anchor. Verify membership, primary, Details and visible highlight. Repeat 1k wide with all Actors hidden as a separate diagnostic. |
| Hierarchy move | Alternate a designated leaf between the level and first Actor. Restore the initial parent between hosts. Separate command, publication and first correct display. |

Use scene-specific equivalents in GrayboxStage15 and record the selected objects. If a fixture cannot exercise a case, use a disposable copy with the change documented. Retain noisy runs and the reason for any paired repeat. Report sensitivity separately. Never remove an outlier to pass. Exit with complete matched samples and a list of misses.

### Stage 3: Exercise live edits and window lifetime

- [ ] Repeat timed representative edits in disposable GrayboxStage15 and 10k nested copies using the Stage 2 pairing and action counts. Cover filtered visibility, rename, duplicate, paste, confirmed delete, folder creation and promotion, grouped undo and redo. Check selection, dirty state and transaction boundaries. Keep rejected actions and deliberate cancellations separate from successful timings.
- [ ] Replay continuous drag, hover expansion, edge scrolling, release and cancellation. Include a hidden selected member, overlapping subtrees and recycled source rows. Report pointer feedback and final commit separately. Compare world and relative transforms under all supported rules against the [drop contract](../Editor/Architecture/LevelEditing/ViewportEditing.md#world-outliner-drag-commands).
- [ ] With the owner, check both hosts near window edges, after resize, minimize and restore, and across displays with different DPI. Verify IME candidate placement, hit targets, pointer capture, readable menus, focus restoration and no stale preview. Record unavailable display combinations as open evidence.
- [ ] Repeat at least ten open, interact, close and settle cycles per host on an unchanged scene. Compare private bytes after equal settling intervals, live windows, surfaces, input bindings and retained resources. Investigate sustained growth separately from one-time cache warmup. Verify hidden panels stop receiving input.

Exit with no unexplained state divergence, lost input, stale presentation or leaked resources. Reuse the recorded Stage 0 walkthrough where configuration and behavior remain unchanged.

### Stage 4: Decide and publish

- [ ] Retain traces under `Build/MonaP2/<revision>/<scene>/<workload>/<pair>/<host>/` or a retrievable artifact store. Include the manifest, baseline, fixture identity, native event and present records, frame and memory series, failures and rerun reasons. Publish a concise result table here with revision, host order, counts, both ranks, allowances and trace locations.
- [ ] Classify each gap as invalid capture, repeatable regression, environment sensitivity or unresolved. Recheck paired runs after fixing invalid captures. Keep unexplained misses visible even if pooled results pass. Report first-use spikes, 1k range tails and 10k run variability against the P1 observations.
- [ ] Record the owner's explicit pass or hold. Pass requires the walkthrough, verified fallback, complete comparable metrics within the agreed limits and clean interaction and lifetime checks. Missing evidence, persistent misses or an unapproved result keep M0 on hold. Record the affected case, next investigation and retest owner.
- [ ] Update the [roadmap](../Roadmaps/MonaRetainedEditorUI.md#milestones). A pass permits starting M1 Details. Keep ImGui as the docked default until [adoption and retirement](../Roadmaps/MonaRetainedEditorUI.md#panel-adoption-and-retirement) are independently justified in the intended workspace.

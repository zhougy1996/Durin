# Mona Details Migration Plan

Summary: Migrate the existing Details workflow to Mona, starting with camera component editing and shared workspace history.

Last reviewed: 2026-12-25

Status: Active
Completed:

## Current Status

[M1](../Roadmaps/MonaRetainedEditorUI.md#milestones) is active after the [Outliner pilot](Archive/2026-12/MonaEditorPanelAcceptance.md#stage-4-decide-and-publish). Stages 0 and 1 passed focused correctness checks. Stage 2 is active. On 2026-12-25 the owner deferred live editor checks to Stage 3 because the development machine is busy. Use focused correctness tests for Stages 1 and 2 without launching the editor. Investigate obvious bottlenecks as they arise. Keep both ImGui defaults, the feature freeze and the Windows opt-in companion.

## Goal

Edit the same targets through either panel using the existing selection, property handles, validation and transactions. Preserve fallback without losing an edit or recording it twice. M2 owns docking and default adoption.

## Implementation Stages

### Stage 0: Verify camera bindings and workspace history

- [x] Use the [component layout](../../Engine/Source/Editor/DurinEd/Private/PropertyEditor/ComponentNumberEdit.cpp) for relative X/Y/Z and camera field of view. Check live setters and gizmo motion, cancellation, release before refresh, selection changes and stale control rejection. Keep passive reads out of history.
- [x] Route buttons and shortcuts through the toolkit history commands. Keep text history local. Verify preview, one transaction per committed drag, cancellation and cross-panel replay. Run focused ViewportTests and the four-row Release comparison under the [test workflow](../Agents/Testing.md).

On 2026-12-25 the Debug LevelEditor build and 82 Release ViewportTests passed (Details targeting, transform proxy, gizmo and Mona Outliner). The camera test moves the parent independently, then checks world-space gizmo replay and relative property replay against the live component.

The [camera row analyzer](../../Tools/MonaReview/review.py) verified three paired Release runs per workload with 180 warmup and 600 measured frames each. Per-run p95 CPU time for four rows in microseconds was:

| Workload | ImGui | Mona |
| --- | --- | --- |
| Idle | 4.4–4.6 | 0.2 |
| Continuous X drag | 9.9–11.3 | 14.4–16.9 |

These synthetic roots exclude window presentation. The drag cost warrants checking in the editor before considering optimization.

### Stage 1: Make selection independent of ImGui Details

- [x] Inventory [DetailsPanel](../../Engine/Source/Editor/LevelEditor/Private/Panels/DetailsPanel.cpp) behavior. Reuse selection and component targeting for Actor, component, empty, deleted and read-only targets. Test Outliner and viewport selection with ImGui Details absent, including edit settlement before switching targets.

The [Level Editor inspection contract](../Editor/Architecture/LevelEditing/LevelEditorDetails.md#retained-component-pilot) covers shared targeting. ImGui retains World Partition inspection without an Actor, primary Actor aggregation, volume multi-edit, component management and property search. Mona exposes Actor and component selection independently. Property parity remains in Stage 2.

On 2026-12-25, 16 Release ViewportTests passed on the Stage 1 changes over `48e429f51`. Coverage included Details targeting (excluding the camera benchmark), context selection, Outliner tree selection and `ViewportPickAndRetainedOutlinerShareDetailsSelectionWithoutReplay`. The latter drives the viewport, retained picker and Outliner without an ImGui Details panel. Live reopening remains in Stage 3.

### Stage 2: Migrate existing property workflows

- [ ] Move one existing workflow at a time through [Property Editor](../Editor/Architecture/PropertyEditing/PropertyDetailsViews.md). Cover scalar metadata, groups and search, references, containers, custom layouts and existing multi-selection behavior. Check validation, cancellation, refresh and history with each slice. Add a generic control only when the current workflow needs it.

### Stage 3: Accept the Details pilot

- [ ] In Sandbox open **Window → Panels → Mona Details**. With ImGui Details closed, select an authored camera component in Mona, then reopen ImGui Details and verify the component stays selected. Compare both panels during viewport motion, cancel a second drag, then undo and redo the first without reselecting. Check field of view text, selection handoff and closing during an edit.
- [ ] Verify selection with ImGui Details closed, then reopen it to check fallback. Compare external changes, PIE and close/reopen behavior.
- [ ] Check idle and continuous X control drag for visible stalls, lag or memory growth. Keep gizmo motion separate. Use the paired capture below to investigate suspected bottlenecks. M1 has no absolute timing target.
- [ ] Publish the owner decision and carry workspace integration into M2.

#### Live capture

On 2026-12-25, Release Sandbox at `ac6f5adf2` exited normally with `--exit-after-ticks=1000`. The [review tool](../../Tools/MonaReview/review.py) accepted `editor --start 360` on `Build/MonaDetailsStartup-ac6f5adf2.csv` (1,002 foreground frames and 1,002 ImGui samples). This verifies capture and shutdown only. Desktop automation timed out before panel interaction.

Set `DURIN_MONA_REVIEW` to a fresh absolute CSV path under `Build/` and leave `DURIN_MONA_FRAMES_ONLY` unset. In one foreground Release Sandbox session keep the viewport, ImGui host and Mona Details companion unchanged. Mark idle and continuous X control drag separately. Allow 180 warmup frames and 600 measured frames per interval. Close normally to flush the capture.

Run [compare_details.py](../../Tools/MonaReview/compare_details.py) with the CSV and `--idle I --drag D` using zero-based indices of the first measured frames among frame records. It reports raw frame intervals, counts frames over the 60 Hz budget and shows native snapshot reuse. Verify the gesture separately. Record event-to-correct-present latency and settled process private bytes independently of these counters.

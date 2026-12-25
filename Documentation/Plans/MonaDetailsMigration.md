# Mona Details Migration Plan

Summary: Migrate the existing Details workflow to Mona, starting with camera component editing and shared workspace history.

Last reviewed: 2026-12-25

Status: Active
Completed:

## Current Status

[M1](../Roadmaps/MonaRetainedEditorUI.md#milestones) is active after the [Outliner pilot](Archive/2026-12/MonaEditorPanelAcceptance.md#stage-4-decide-and-publish). Stage 0 passed automated checks. Live acceptance remains open for the [deferred camera check](Archive/2026-12/MonaPilotAcceptance.md#stage-1-verify-live-camera-editing). Keep both ImGui defaults, the feature freeze and the existing Windows opt-in companion. Hold expansion until live camera editing and timing are reviewed.

## Goal

Edit the same targets through either panel using the existing selection, property handles, validation and transactions. Preserve fallback without losing an edit or recording it twice. M2 owns docking and default adoption.

## Implementation Stages

### Stage 0: Verify camera bindings and workspace history

- [x] Use the [component layout](../../Engine/Source/Editor/DurinEd/Private/PropertyEditor/ComponentNumberEdit.cpp) for relative X/Y/Z and camera field of view. Check live setters and gizmo motion, cancellation, release before refresh, selection changes and stale control rejection. Keep passive reads out of history.
- [x] Route buttons and shortcuts through the toolkit history commands. Keep text history local. Verify preview, one transaction per committed drag, cancellation and cross-panel replay. Run focused ViewportTests and the four-row Release comparison under the [test workflow](../Agents/Testing.md).
- [ ] In Sandbox open **Window → Panels → Mona Details**. Select an authored camera component in ImGui Details. Compare both panels during viewport motion, cancel a second drag, then undo and redo the first without reselecting. Check field of view text, selection handoff and closing during an edit.
- [ ] Compare idle and continuous X control drag in separate matched windows. Record frame p95, input latency, stalls and settled memory. Keep control timing distinct from gizmo motion. Review the evidence before expanding targets.

On 2026-12-25 the Debug LevelEditor build and 82 Release ViewportTests passed (Details targeting, transform proxy, gizmo and Mona Outliner). The camera test moves the parent independently, then checks world-space gizmo replay and relative property replay against the live component.

The [camera row analyzer](../../Tools/MonaReview/review.py) verified three paired Release runs per workload with 180 warmup and 600 measured frames each. Per-run p95 CPU time for four rows in microseconds was:

| Workload | ImGui | Mona |
| --- | --- | --- |
| Idle | 4.4–4.6 | 0.2 |
| Continuous X drag | 9.9–11.3 | 14.4–16.9 |

These synthetic roots exclude window presentation. The drag cost warrants checking in the editor before considering optimization.

### Stage 1: Make selection independent of ImGui Details

- [ ] Inventory [DetailsPanel](../../Engine/Source/Editor/LevelEditor/Private/Panels/DetailsPanel.cpp) behavior. Reuse selection and component targeting for Actor, component, empty, deleted and read-only targets. With ImGui Details closed, follow Outliner and viewport selection and settle edits before switching. Reopen the old panel to verify fallback.

### Stage 2: Migrate existing property workflows

- [ ] Move one existing workflow at a time through [Property Editor](../Editor/Architecture/PropertyEditing/PropertyDetailsViews.md). Cover scalar metadata, groups and search, references, containers, custom layouts and existing multi-selection behavior. Check validation, cancellation, refresh and history with each slice. Add a generic control only when the current workflow needs it.

### Stage 3: Accept the Details pilot

- [ ] Compare editing and fallback in the complete editor, including external changes, PIE, close and reopen. Recheck representative performance with the [build workflow](../Agents/BuildAndRun.md). Publish the owner decision and carry workspace integration into M2.

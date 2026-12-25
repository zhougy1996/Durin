# Mona Outliner Editing Plan

Summary: Migrate existing World Outliner edits to Mona one operation at a time, sharing editor commands, selection and undo history with ImGui.

Last reviewed: 2026-12-25

Status: Archived
Completed: 2026-12-25

## Current Status

P1 closed on 2026-12-25 for editing parity in the opt-in Windows pilot. The owner accepted Stages 1–5. The [integrated review](#integrated-review-and-handoff) consolidates those runs with the [Release evidence](#stage-6-evidence) at c99262e4f. The default remains ImGui. [P2](MonaEditorPanelAcceptance.md) owns the continuous native walkthrough, fallback verification and matched full-editor measurements. No native performance or adoption approval is claimed.

## Goal

An editor can perform the existing ImGui Outliner operations in either view, undo in the other and switch back without losing the world, selection or history. Keep runtime inspection read-only. Preserve the [feature freeze](../../../Roadmaps/MonaRetainedEditorUI.md#feature-freeze). Defer docking, adoption, retirement and new editing features.

## Ownership and verification

- Take current behavior from [WorldOutlinerPanel.cpp](../../../../Engine/Source/Editor/LevelEditor/Private/Panels/WorldOutlinerPanel.cpp). Reuse [LevelEditor commands](../../../../Engine/Source/Editor/LevelEditor/Private/Workspace/LevelEditorCommands.h), the Actor editor and toolkit actions. Extract only behavior still owned by one panel. Both adapters must use the same validation and transaction owner for each migrated action.
- Keep [hierarchy and selection](../../../Editor/Architecture/LevelEditing/ViewportEditing.md#world-outliner-hierarchy-and-selection) authoritative. Each host owns search, expansion, focus, drafts and popup state. Resolve targets against the current level at execution. Never use a pooled row, label or visible index as identity. Release item subscriptions on reset. A stale target cannot become a command on a replacement object.
- [MonaWorldOutliner.cpp](../../../../Engine/Source/Editor/LevelEditor/Private/Panels/MonaWorldOutliner.cpp) owns retained presentation. Add a missing control only when the current operation needs it. Keep Actor policy outside Mona. Do not reopen deferred layout work without evidence.
- For each stage, run the same initial state and action through each host on reset fixtures. Compare world state, hierarchy, selected set and primary Actor, Details, dirty state and history before execution, after success, undo and redo as applicable. Check rejection, cancellation and read-only transitions for unintended mutations. Record view-only differences separately. Verify the visible interaction before starting the next feature.
- Follow the [build](../../../Agents/BuildAndRun.md) and [test](../../../Agents/Testing.md) workflows. Start with ViewportTests for both adapters. Add LevelMutationTests for changed edit rules, EditorHierarchyTests for hierarchy changes, EditorShellTests for command routing and MonaCoreBoundaryTests or MonaViewportTests for changed controls as applicable. Build uncovered editor hosts. Record revision, preset, results, manual checks and unresolved defects here.

## Stage 0 command inventory

Use the [P0 matrix](MonaRetainedWorldOutliner.md#behavior-matrix) for browse gestures. Opening the immediate Actor menu selects an unselected target. Opening it on an already selected Actor preserves the group. Focus from that menu uses the clicked row. Keyboard focus and rename use the primary Actor. Level and folder highlights are local. Text fields own typing and clipboard shortcuts. In PIE allow inspection and framing only.

| Entry and target | Commit owner and result | Cancellation and history |
| --- | --- | --- |
| H or Actor menu on the selected set, Ctrl+H or Show All from Actor or level menu | [Shared visibility commands](../../../../Engine/Source/Editor/LevelEditor/Private/Workspace/LevelEditorCommands.cpp) act on the entire selection or current level, including filtered rows. | One transaction per effective batch. Keep selection and primary. Reject a blocked Details commit, stale world or replaced target set. |
| F2 or Rename on Actor, folder or level | Actor editor SetActorLabel or RenameActorFolder by identity. Level uses toolkit RenameCurrentLevel and the asset move coordinator, which requires a saved editable level. | Hold the target through validation. Escape or lost targets cancel. Use existing Actor or folder history and preserve asset rename rules for levels. |
| Level menu Add Actor | Actor editor SpawnActor on a constructible class with default transform. Select the result. | Closing the picker or failed spawn changes nothing. Reuse spawn history. |
| Ctrl+C, Ctrl+V, Ctrl+D or corresponding menu on the set, also Paste on the level | [EditActorSelection](../../../../Engine/Source/Editor/LevelEditor/Private/Workspace/LevelEditorContext.cpp) delegates to the [Actor subsystem clipboard](../../../../Engine/Source/Editor/DurinEd/Private/Actors/ActorCopy.cpp). Paste and duplicate select the copies. | Copy creates no world history. Reject invalid paste. Preserve one subsystem operation for the copies. |
| Delete or Actor menu | Freeze the requested Actors when opening confirmation. DestroyActors clears selection on success. | Cancel discards pending actors. Revalidate the snapshot on confirmation, never delete a later selection. Reuse destruction history. |
| Level or folder New Folder, Actor menu Create Folder from Selection, folder Delete | CreateActorFolder uses the chosen parent or the clicked Actor's effective folder and optional selection. Select the new folder and start rename. DeleteActorFolder owns child promotion. | Cancelling the follow-up rename leaves the created folder. Folder deletion is distinct from Actor confirmation. Keep subsystem history. |
| Drop on Actor, folder or root | [Drop targets](../../../Editor/Architecture/LevelEditing/ViewportEditing.md#world-outliner-drag-commands) validate the captured identities, destination and transform rule on delivery. | Preview never edits. Reject cycles, name conflicts and invalid worlds. Use existing grouped hierarchy history. |

Before a mutation, the toolkit's RequestDeactivate settles retained Details and asks immediate Details to deactivate. Recheck world and targets after callbacks. The host owns text drafts, modal cancellation and restoring focus. Never carry a pending operation across a world replacement. Both views now share visibility execution, [rename commits](../../../Editor/Architecture/LevelEditing/ViewportEditing.md#outliner-rename) and [Actor edits](../../../Editor/Architecture/LevelEditing/ViewportEditing.md#outliner-actor-edits). Both panels use the same [folder commands](../../../Editor/Architecture/LevelEditing/ViewportEditing.md#outliner-folder-management).

Repeat with the [hierarchy model fixtures](../../../../Engine/Tests/Native/EngineTests/Private/Editor/WorldOutlinerHierarchyModelTests.cpp) for duplicate labels and nested attachments and [editor hierarchy tests](../../../../Engine/Tests/Native/EngineTests/Private/Viewport/DetailsSelectionTests.cpp) for folder moves and rollback. For sibling conflicts, create two root folders, give one a child named Props and try to move another Props into that parent. Expect rejection without history. For visibility select Alpha and hidden Bravo with Alpha primary, leave hidden Charlie unselected and filter to Alpha.

## Stage 1 evidence

On 2026-12-25 at 3a101fbdc plus the Stage 0–1 changes, Win64-Release-DurinEditor built LevelEditor and DurinLauncher. ViewportTests, EditorShellTests, EditorHierarchyTests and LevelMutationTests passed 381 cases with five opt-in captures skipped. The [panel tests](../../../../Engine/Tests/Native/EngineTests/Private/Viewport/MonaWorldOutlinerTests.cpp) drive the Mona selection button, ImGui H and Mona Show all against one mounted level asset. They check the selected set, filtered rows, recycled styling, one-step undo, redo and package dirty restoration. Additional cases cover empty selection, no-op Show all, active chords, text focus, Details refusal and retargeting, level loss and PIE. The [visibility contract](../../../Editor/Architecture/LevelEditing/ViewportEditing.md#outliner-visibility) uses selection actions in the footer to avoid per-row controls on recycled widgets.

### Stage 1 window check

- [x] Open both panels on a disposable level with visible geometry. Mix visible and hidden selected Actors, filter out one and use H or Hide selected. Check both panels, the viewport, Details and the primary Actor. Show selected must restore only the selection. Ctrl+H or Show all must include hidden unselected Actors outside the filter.
- [x] Undo and redo from the editor after switching panels. Expect one step per batch and unchanged selection. Enter h in Search, then use the buttons and check tree focus. Confirm a pending Details edit settles separately or blocks the operation.
- [x] Start PIE, try both commands and stop. Verify read-only controls, no runtime or editor mutation and normal availability after return. Check footer readability when resizing.

## Stage 2 evidence

On 2026-12-25, Win64-Release-DurinEditor at 1536cae0d plus Stage 2 built LevelEditor and DurinLauncher. ViewportTests, EditorShellTests, EditorHierarchyTests, LevelMutationTests and EditorHostToolTests passed 468 cases with five opt-in capture skips. The [panel tests](../../../../Engine/Tests/Native/EngineTests/Private/Viewport/MonaWorldOutlinerTests.cpp) drive the ImGui modal then the Mona field and undo both edits. They exercise selection, mixed-script characters, filtering, rejected drafts, no-op, Escape, focus transfer, deletion, close, folder conflicts, undo, redo and PIE entry during editing.

The level row test injects a toolkit callback to verify submission and retry. Separate [level asset tests](../../../../Engine/Tests/Native/EngineTests/Private/Editor/LevelAssetEditorTests.cpp) cover actual relocation, occupied and invalid destinations and transient rejection.

### Stage 2 window check

- [x] Keep both panels open. Select multiple Actors, use F2 on the tree and verify the primary label is selected. Commit a Chinese and Latin name using an IME. Check the viewport, Details and both lists. Rename through ImGui, then undo and redo across panels. Check a filter that stops matching.
- [x] Create sibling folders in ImGui. Select one in Mona, click Rename and try its sibling's name and a name containing a slash. Verify rejection keeps the draft, correct it, then check undo and redo. Verify Escape and switching focus cancel without history.
- [x] Use a disposable saved level. Select its root, submit an invalid or occupied name, then an unused valid name. Verify the asset path, both root labels and reopening at the new path. A transient level must reject rename. Do not assume Actor undo reverses asset moves.
- [x] Check that Search retains text shortcuts. Close the window, change levels or enter PIE with a draft. Verify no stale commit, read-only behavior during play and normal command availability after return.

## Stage 3 evidence

On 2026-12-25, Win64-Release-DurinEditor at c9881710a plus Stage 3 built LevelEditor and DurinLauncher. ViewportTests, EditorShellTests, EditorHierarchyTests, LevelMutationTests, EditorHostToolTests, MonaCoreBoundaryTests, MonaViewportTests and SandboxGameplayTests passed 655 cases with five opt-in capture skips.

The [panel tests](../../../../Engine/Tests/Native/EngineTests/Private/Viewport/MonaWorldOutlinerTests.cpp) cover a simulated native right press, type filtering and spawn, missing class, empty clipboard, Mona copy and ImGui paste, duplicate, grouped undo and redo, confirmation focus and cancellation. A changed selection, including one changed by the pending edit callback, or removal of a single target invalidates the entire deletion. The [modal layer](../../../Runtime/Application/MonaWidgets.md#common-controls) is local to the panel.

### Stage 3 window check

- [x] Open both Outliners on a disposable level. Right-click the Mona level row, filter for Camera and create one. Compare the default transform, primary selection, Details and dirty state with ImGui. Undo and redo across panels.
- [x] Select several Actors, filter one out and right-click a selected row. Copy in one view and paste in the other, including Paste from the level. Try Ctrl+D and paste again. Check the original clipboard, new selection and one history step per change. Right-click an unselected Actor and check replacement.
- [x] Check Delete by menu and keyboard. Verify the count and preview, Cancel, Escape, outside click and explicit confirmation. Change selection through the other panel with confirmation open. Ensure no replacement is deleted. Check undo and redo for the whole batch.
- [x] Check Search and rename text shortcuts, pending Details edits, menu placement near the window edges and focus return. Switch levels, close the window or enter PIE during confirmation. Expect no stale edits or runtime mutations.

## Stage 4 evidence

On 2026-12-25, Win64-Release-DurinEditor at 576cb7a5c plus Stage 4 built LevelEditor and DurinLauncher. ViewportTests, EditorShellTests, EditorHierarchyTests, LevelMutationTests and EditorHostToolTests passed 477 cases with five opt-in capture skips.

The [panel tests](../../../../Engine/Tests/Native/EngineTests/Private/Viewport/MonaWorldOutlinerTests.cpp) exercise root and nested creation, generated names, rename and cancellation, empty and populated deletion, promotion conflicts, filtered selections with attached Actors and undo and redo. They cover pending edit rejection, stale menu actions and undo across immediate creation and retained deletion. The immediate test drives the creation handler directly.

### Stage 4 window check

- [x] Open both Outliners. Create two folders at the level root and a nested folder under a collapsed parent. Check parent expansion, local selection, initial rename focus and unique names. Escape keeps the folder. Commit another name and undo rename and creation separately.
- [x] Multi-select Actors in different folders, including an attached parent and child. Filter out one member. Right-click a selected Actor other than the primary and choose Create Folder from Selection. Check the clicked Actor's effective parent, hidden members, attachments, Details and one undo step for the move and creation.
- [x] Delete an empty folder using Delete and a populated folder using Delete Folder. Give a child the same name as a folder at the destination. Check promotion, automatic conflict resolution, unchanged Actor count, dirty state and undo and redo from the other view.
- [x] While a folder menu is open, change the selection or level in the other view or enter PIE. Check that stale actions cannot edit Actors or create a root folder. Actor deletion must still ask for confirmation.

## Stage 5 evidence

On 2026-12-25, Win64-Release-DurinEditor at befc46c6e plus Stage 5 built LevelEditor and DurinLauncher. ViewportTests, EditorShellTests, EditorHierarchyTests, LevelMutationTests, EditorHostToolTests, MonaCoreBoundaryTests and MonaViewportTests passed 647 cases with five opt-in capture skips.

The [companion tests](../../../../Engine/Tests/Native/EngineTests/Private/Viewport/MonaWorldOutlinerTests.cpp) drive the rule selectors and drag actual rows. They check relative and world translations, level detachment, folder promotion and cycles, overlapping selection, undo and redo, hover expansion, edge scrolling through source recycling, cancellation, close and PIE. The [adapter tests](../../../../Engine/Tests/Native/EngineTests/Private/Viewport/DetailsSelectionTests.cpp) cover preview text, folder conflicts, stale selection, a foreign world and delivery of decoded ImGui snapshots after Details callbacks.

### Stage 5 window check

- [x] In each panel, use Actors with distinct positions, rotations and scales. Drag onto an Actor with Keep World, Keep Relative and Snap to Target. Drag to the level with both detach rules. Check Details, viewport, hierarchy and undo and redo in the other panel.
- [x] Move Actors to a folder with Detach set to Keep Relative. Expect world transforms to stay fixed. Move folders between parents and to the level. Try cycles, sibling name conflicts and a folder over an Actor. Check highlights, rejection text and unchanged history on failure.
- [x] Include a parent, its child and a filtered selection member. Hover a valid collapsed branch and scroll at both edges until the original row is recycled. Release and verify the captured group moves once, preserving nested attachments.
- [x] Cancel with Escape, focus or capture loss, window close and PIE entry. Switch levels or selection mid-drag. Verify no stale highlight, preview or unintended edit. Check pending Details edits and one undo step per accepted move.

## Stage 6 evidence

On 2026-12-25 at c99262e4f, Win64-Release-DurinEditor passed 647 cases in ViewportTests, EditorShellTests, EditorHierarchyTests, LevelMutationTests, EditorHostToolTests, MonaCoreBoundaryTests and MonaViewportTests. Five opt-in cases skipped. All ten MonaReview checks passed. The Stage 5 launcher build covers the same inputs. The owner accepted the five window checklists above. No implementation or timing code changed for this analysis.

### Release browsing replay

The [paired CPU protocol](MonaRetainedWorldOutliner.md#paired-panel-cpu-replay) ran alongside the [standalone control fixture](MonaVirtualizedWidgetLifecycle.md#stage-4-evidence) on the same i7-14700KF host. Each of four invocations passed six isolated cases, using one test slot. Compare current ImGui and Mona within each pair. The earlier Lifecycle Stage 4 three-run captures after P0 supply historical context. The replay workload is unchanged. Measurements include panel update and CPU drawing at 480 × 720. The 480 × 360 bounded-row check reported seven mounted rows for both actor counts, compared with eight in the original P0 check. The new controls reduce available tree height, so a faster scroll cannot establish cheaper per-row work.

First measures pair 1's first 35 positions after 120 warmup and 600 idle frames. Steady repeats those positions in all three pairs. Each scene and host has 140 first and 420 steady samples for P1, versus 105 and 315 for P0. Values below pool samples within a scene, in CPU microseconds, median / nearest-rank p95 / maximum. First use covers new content and excludes application launch and first present.

| Scene | Pass | P0 Mona | P1 Mona | P1 ImGui |
| --- | --- | ---: | ---: | ---: |
| 1k wide | First | 241.8 / 622.4 / 1698.6 | 197.0 / 606.9 / 1555.3 | 246.1 / 408.7 / 991.7 |
| 1k wide | Steady | 202.9 / 266.7 / 386.8 | 177.1 / 278.0 / 644.4 | 245.8 / 350.8 / 692.2 |
| 1k nested | First | 215.4 / 535.4 / 1261.5 | 196.7 / 510.3 / 2043.4 | 280.5 / 412.1 / 976.2 |
| 1k nested | Steady | 204.4 / 266.9 / 496.8 | 186.7 / 256.4 / 635.4 | 269.2 / 374.4 / 729.0 |
| 10k wide | First | 210.6 / 633.1 / 1362.7 | 309.4 / 810.1 / 2405.8 | 3395.8 / 6810.9 / 11083.9 |
| 10k wide | Steady | 192.2 / 330.6 / 531.6 | 184.4 / 394.6 / 730.1 | 3382.9 / 5496.4 / 14304.5 |
| 10k nested | First | 201.6 / 557.3 / 683.0 | 244.0 / 858.2 / 2443.1 | 4760.3 / 22531.4 / 27096.6 |
| 10k nested | Steady | 194.3 / 247.3 / 437.3 | 183.8 / 523.7 / 967.3 | 4476.2 / 19299.4 / 30190.7 |

Other actions use 7,200 idle or 420 active samples per P1 scene and host. Each cell below shows Mona median / p95 in CPU microseconds, P0 → P1. Filter mixes six prefixes and clear. Move times publication after a scripted hierarchy mutation. It excludes pointer routing, hover validation, live drop execution and undo. No drag runs during ordinary browsing.

| Scene | Filter | Expand | Range | Move |
| --- | ---: | ---: | ---: | ---: |
| 1k wide | 30.7 / 133.9 → 37.4 / 128.9 | 59.1 / 71.9 → 56.0 / 69.9 | 345.4 / 504.1 → 326.3 / 782.2 | 81.1 / 94.5 → 83.0 / 153.0 |
| 1k nested | 40.2 / 165.3 → 41.6 / 141.5 | 72.1 / 78.5 → 68.5 / 83.4 | 315.2 / 453.0 → 310.6 / 529.6 | 66.6 / 87.1 → 67.8 / 116.9 |
| 10k wide | 229.1 / 363.1 → 240.3 / 475.4 | 300.9 / 418.5 → 310.1 / 569.6 | 1686.4 / 2882.0 → 2006.7 / 4956.4 | 257.1 / 370.0 → 273.5 / 466.1 |
| 10k nested | 200.1 / 614.6 → 300.7 / 1901.8 | 483.6 / 554.4 → 492.4 / 4887.8 | 1711.1 / 2835.9 → 1893.8 / 20827.5 | 405.3 / 518.3 → 419.8 / 3360.6 |

### Interpretation and handoff risks

- Idle stayed at 1.0 µs median in all scenes. Standalone tree scroll and expand medians changed from 59.2 and 38.9 to 59.4 and 39.2 µs. All 48 steady scroll medians passed the per-pair ImGui allowance of the larger of 10% or 100 µs. Two steady p95s missed, both 1k wide. Six of eight 1k first-use p95s missed. In all four runs the 1k wide peak was sample 17 and the 1k nested peak sample 15. The same positions cost 198–245 µs on repeat versus 1226–2043 µs on first exposure. This repeats the earlier pattern without identifying a specific cache.
- Range p95 exceeded the allowance in 18 of 48 pairs, including 10 of 12 at 1k wide versus five of nine previously. The median of the 1k wide per-pair p95s rose from 493.2 to 606.4 µs. Current ImGui pooled p95 was 383.5 µs. Two range medians and two filter medians also missed. Other actions stayed within allowance. Check selection projection, refresh and repaint in the live window. The replay uses visible Actors, so the visibility caption can stop checking at the first visible member. Include an all-hidden selection in the native check.
- All four captures remain in the tables. Test times were 62.10, 31.22, 27.49 and 26.74 seconds. Both panels slowed during the first 10k nested case. Pooling runs 2–4 alone changes Mona range p95 from 20.83 to 3.95 ms and ImGui from 21.93 to 7.28 ms. Mona nested filter median falls to 215.0 µs and move median to 410.1 µs. First-use and large-selection tails warrant a quiet matched run. The historical comparison cannot attribute a change specifically to the new controls or the drag binding.
- For the final walkthrough keep ImGui open as fallback, switch between hosts after edits, and check text entry, viewport and Details synchronization, undo, world replacement and PIE. For P2, include the [five stage scenarios](#stage-1-window-check), especially active hover, scrolling, drop, cancel and first present. Keep the [window protocol](../../../Roadmaps/MonaRetainedEditorUI.md#p2-window-acceptance) separate. No tuning or default switch follows from this replay.

Local evidence under Build includes P1S6HostR1 through R4 with count and shape suffixes (77,760 panel samples), P1S6CleanR1 through R4, P1S6AllPairs.csv and P1S6AllSummary.csv. The [comparison tool](../../../../Tools/MonaReview/compare_outliner.py) verified order and completeness. The pairs file includes later first traversals for reproducibility. Use only pair 1 for first-use decisions.

### Integrated review and handoff

On 2026-12-25 the owner requested P1 closeout and a full-window P2 plan. Use the accepted stage checks together for functional coverage. Move the separate uninterrupted repeat of the same workflows to [P2 Stage 0](MonaEditorPanelAcceptance.md#stage-0-verify-the-integrated-workflow-and-fallback) so the walkthrough verifies the actual window configuration used for measurement. This repeat and live fallback remain required before timed acceptance. No additional physical run was performed at closeout.

| Check | Evidence accepted for P1 | Carry into P2 |
| --- | --- | --- |
| Browse and switch views | [P0](MonaRetainedWorldOutliner.md#p0-acceptance-record), mounted tree, native activation and bounded-row tests | Live window focus, capture, mixed DPI, resize and reopen |
| Visibility and naming | [Stage 1](#stage-1-window-check) and [Stage 2](#stage-2-window-check), cross-panel undo, draft rejection and target loss | IME composition with focus changes and pending Details edits |
| Create, copy, delete and folders | [Stage 3](#stage-3-window-check) and [Stage 4](#stage-4-window-check), shared history and stale command rejection | World, primary selection, dirty state and history after closing Mona |
| Hierarchy and transitions | [Stage 5](#stage-5-window-check), rule, cancellation, cross-world and PIE tests | Real hover, capture loss, first visible result and fallback after PIE |

At closeout the only changes since the tested revision were documentation. Rechecked the 16 panel traces with the comparison tool and verified the seven regression target summaries. The [window contract and fallback](../../../Editor/Architecture/LevelEditing/ViewportEditing.md#retained-world-outliner-window) and [control contracts](../../../Runtime/Application/MonaWidgets.md#common-controls) own ongoing behavior. Keep existing row reuse, defer Lifecycle Stages 2 and 3 and retain first-use and range tails for P2.

## Implementation Stages

### Stage 0: Pin command ownership and parity cases

- [x] Record the [command inventory](#stage-0-command-inventory) alongside the P0 behavior matrix, including clicked, primary, group, folder and level targets.
- [x] Trace pending Details edits, clipboard ownership, level rename, selection changes during dialogs and the transition into PIE. Record commit and cancellation owners.
- [x] Record repeatable fixtures for mixed visibility, duplicate labels, nested attachments, sibling folders and a filtered selection. Choose visibility as the first shared transaction.

### Stage 1: Share visibility transactions

- [x] Move visibility into the shared workspace commands. Hide mixed selections, show all-hidden selections and include filtered-out Actors in Show All.
- [x] Connect tree shortcuts and selection-dependent footer actions. Return focus to the tree and refresh hidden styling and edit availability.
- [x] Verify shared batch history, cancellation, stale targets, text focus, filtering and PIE in the automated replay.
- [x] Finish the [native interaction check](#stage-1-window-check).

### Stage 2: Rename Actors, folders and levels

- [x] Share Actor, folder and level commit logic. Preserve the ImGui dialog and use a panel-owned Mona field with explicit submission.
- [x] Preserve recoverable errors and draft text. Exercise conflicts, invalid separators, unchanged text, Escape, focus transfer and target removal.
- [x] Verify automated history, selection, filtering, toolkit delegation, world and PIE safety.
- [x] Complete the [Stage 2 window check](#stage-2-window-check) including native IME and saved-level persistence.

### Stage 3: Create, copy, paste, duplicate and delete Actors

- [x] Expose the existing searchable constructible Actor list from the level root. Reuse SpawnActor and match the initial transform, selection and error handling.
- [x] Route existing clipboard actions and Delete through the shared selection edit paths. Preserve search and rename text shortcuts. Match context selection, grouped operations and the immediate confirmation scope.
- [x] Test empty clipboard, unavailable classes, cancellation, stale pending deletion and selection changes before confirmation. Check spawned and removed rows and grouped history.
- [x] Complete the [Stage 3 window check](#stage-3-window-check) for both panels, including primary Actor, Details and history through undo and redo.

### Stage 4: Manage folders

- [x] Support root and nested creation, creation from selection, rename through Stage 2 and deletion through existing folder operations. Match the effective parent, generated name, selection and rename initiation.
- [x] Test empty and populated folders, child promotion, naming conflicts, mixed selected hierarchies and undo under filtering. Confirm a stale folder command cannot delete selected Actors.
- [x] Complete the [Stage 4 window check](#stage-4-window-check) on both panels.

### Stage 5: Enable validated hierarchy drops

- [x] Connect retained receivers to the existing [drag commands](../../../Editor/Architecture/LevelEditing/ViewportEditing.md#world-outliner-drag-commands). Preserve the drag snapshot and revalidate at delivery against the active world. Refresh from authoritative hierarchy events.
- [x] Match Actor attachment with Keep World, Keep Relative and Snap to Target. Match detachment with Keep World and Keep Relative. Cover folder moves, level-root drops, selected ancestors with descendants, hover expansion and edge scrolling.
- [x] Test parent, folder, world and relative transforms and grouped history. Reject cycles, conflicts, stale payloads and invalid cross-world drops. Exercise Escape, capture loss, source recycling, window close and PIE entry mid-drag with no stale preview or transaction.
- [x] Complete the [Stage 5 window check](#stage-5-window-check) in both hosts.

### Stage 6: Verify editing parity and hand off to P2

- [x] Consolidate the five owner window checks with regression evidence. Carry the continuous real-window repeat and fallback into the [P2 entry check](MonaEditorPanelAcceptance.md#stage-0-verify-the-integrated-workflow-and-fallback).
- [x] Verify P0 browsing and bounded rows with editing controls mounted in the panel fixture.
- [x] Run applicable regression suites and the [Release panel replay](MonaRetainedWorldOutliner.md#paired-panel-cpu-replay). Preserve first-use and steady results separately. Explain changes against the lifecycle evidence. Record live edit scenarios for the native run.
- [x] Close after both hosts agree on supported edits and failure paths. Publish the lasting editor and control contracts, tested revisions, fallback instructions and outstanding performance risks. Activate P2 for the matched window baseline and acceptance review. Leave the default unchanged.

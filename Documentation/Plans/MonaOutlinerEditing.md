# Mona Outliner Editing Plan

Summary: Migrate existing World Outliner edits to Mona one operation at a time, sharing editor commands, selection and undo history with ImGui.

Last reviewed: 2026-12-25

Status: Active
Completed:

## Current Status

P1 is active at Stage 0 of [M0](../Roadmaps/MonaRetainedEditorUI.md#milestones). The [P0 pilot](MonaRetainedWorldOutliner.md#p0-acceptance-record) and [widget lifecycle handoff](MonaVirtualizedWidgetLifecycle.md#stage-4-evidence) are complete. Editing has not started. The Windows companion remains opt-in and read-only until each command is enabled. The immediate Outliner stays available and default. P2 owns both sides of the [native performance comparison](../Roadmaps/MonaRetainedEditorUI.md#p2-window-acceptance).

## Goal

An editor can perform the existing ImGui Outliner operations in either view, undo in the other and switch back without losing the world, selection or history. Keep runtime inspection read-only. Preserve the [feature freeze](../Roadmaps/MonaRetainedEditorUI.md#feature-freeze). Defer docking, adoption, retirement and new editing features.

## Ownership and verification

- Take current behavior from [WorldOutlinerPanel.cpp](../../Engine/Source/Editor/LevelEditor/Private/Panels/WorldOutlinerPanel.cpp). Reuse [LevelEditor commands](../../Engine/Source/Editor/LevelEditor/Private/Workspace/LevelEditorCommands.h), the Actor editor and toolkit actions. Extract only behavior still owned by one panel. Both adapters must use the same validation and transaction owner for each migrated action.
- Keep [hierarchy and selection](../Editor/Architecture/LevelEditing/ViewportEditing.md#world-outliner-hierarchy-and-selection) authoritative. Each host owns search, expansion, focus, drafts and popup state. Resolve targets against the current level at execution. Never use a pooled row, label or visible index as identity. Release item subscriptions on reset. A stale target cannot become a command on a replacement object.
- [MonaWorldOutliner.cpp](../../Engine/Source/Editor/LevelEditor/Private/Panels/MonaWorldOutliner.cpp) owns retained presentation. Add a missing control only when the current operation needs it. Keep Actor policy outside Mona. Do not reopen deferred layout work without evidence.
- For each stage, run the same initial state and action through each host on reset fixtures. Compare world state, hierarchy, selected set and primary Actor, Details, dirty state and history before execution, after success, undo and redo as applicable. Check rejection, cancellation and read-only transitions for unintended mutations. Record view-only differences separately. Verify the visible interaction before starting the next feature.
- Follow the [build](../Agents/BuildAndRun.md) and [test](../Agents/Testing.md) workflows. Start with ViewportTests for both adapters. Add LevelMutationTests for changed edit rules, EditorHierarchyTests for hierarchy changes, EditorShellTests for command routing and MonaCoreBoundaryTests or MonaViewportTests for changed controls as applicable. Build uncovered editor hosts. Record revision, preset, results, manual checks and unresolved defects here.

## Implementation Stages

### Stage 0: Pin command ownership and parity cases

- [ ] Extend the [P0 behavior matrix](MonaRetainedWorldOutliner.md#behavior-matrix) with the immediate menu, shortcut, target, enabled state, commit, cancellation and history outcome for each edit below. Distinguish clicked Actor, primary selection, selected set, folder and level root.
- [ ] Trace pending Details edits, clipboard ownership, level rename, selection changes during dialogs and the transition into PIE. Record who commits or dismisses each pending operation. Resolve ambiguous behavior against the immediate path before changing it.
- [ ] Exit with repeatable fixtures for mixed visibility, duplicate labels, nested attachments, sibling folders and a filtered selection. Identify the first shared visibility command and its tests. Keep this stage scoped to inventory and baseline coverage.

### Stage 1: Share visibility transactions

- [ ] Move the immediate panel's visibility decision and transaction into the narrowest existing editor owner. Route both hosts through ToggleVisibility and ShowAll. Hide a mixed selection, show an all-hidden selection and include filtered-out Actors in Show All.
- [ ] Connect the retained shortcut and contextual action. Keep focus and selection stable when activating the control. Refresh hidden styling and viewport state in both views after execution and undo. Reflect actual edit availability in the companion status.
- [ ] Exit when one effective batch undoes in one step across hosts. Test empty or unchanged sets, hidden selected rows, recycled labels, a level switch and PIE. Verify a text field consuming the chord cannot also trigger the edit.

### Stage 2: Rename Actors, folders and levels

- [ ] Route Rename and contextual actions to the correct target. Reuse SetActorLabel, RenameActorFolder and the toolkit level rename path. Start with the existing dialog semantics. Keep draft text and IME composition local.
- [ ] Validate names through the owning operation, show actionable errors and retain the draft on recoverable failure. Check duplicate folder names, invalid separators, unchanged text, Escape, focus transfer and target removal during editing.
- [ ] Exit when each rename has matching persistence and history behavior. Verify search membership changes, selection continuity and cancellation on close, world replacement or PIE. Never redirect an invalid Actor or folder rename to the level.

### Stage 3: Create, copy, paste, duplicate and delete Actors

- [ ] Expose the existing searchable constructible Actor list from the level root. Reuse SpawnActor and match the initial transform, selection and error handling.
- [ ] Route existing clipboard actions and Delete through the shared selection edit paths. Preserve search and rename text shortcuts. Match context selection, grouped operations and the immediate confirmation scope.
- [ ] Exit after testing invalid clipboard data, unavailable classes, cancellation, stale pending deletion and selection changes before confirmation. Verify spawned and removed rows, primary Actor, Details and history through undo and redo.

### Stage 4: Manage folders

- [ ] Support root and nested creation, creation from selection, rename through Stage 2 and deletion through existing folder operations. Match the effective parent, generated name, selection and rename initiation.
- [ ] Exit with parity for empty and nonempty folders, child disposition on delete, naming conflicts, mixed selected hierarchies and undo under filtering. Confirm a folder command cannot delete selected Actors by mistake.

### Stage 5: Enable validated hierarchy drops

- [ ] Connect retained receivers to the existing [drag commands](../Editor/Architecture/LevelEditing/ViewportEditing.md#world-outliner-drag-commands). Preserve the drag snapshot and revalidate at delivery against the active world. Refresh from authoritative hierarchy events.
- [ ] Match Actor attachment with Keep World, Keep Relative and Snap to Target. Match detachment with Keep World and Keep Relative. Cover folder moves, level-root drops, selected ancestors with descendants, hover expansion and edge scrolling.
- [ ] Exit after comparing parent, folder, world and relative transforms and grouped history. Reject cycles, conflicts, stale payloads and invalid cross-world drops. Exercise Escape, capture loss, source recycling, window close and PIE entry mid-drag with no stale preview or transaction.

### Stage 6: Verify editing parity and hand off to P2

- [ ] Repeat the scoped matrix on real windows, including mixed-language input, viewport and Details synchronization, live undo across views, world replacement, PIE inspection and fallback. Verify P0 browsing and bounded rows with editing controls mounted.
- [ ] Run applicable regression suites and the [Release panel replay](MonaRetainedWorldOutliner.md#paired-panel-cpu-replay). Preserve first-use and steady results separately. Explain changes against the lifecycle evidence. Record live edit scenarios for the native run.
- [ ] Close after both hosts agree on supported edits and failure paths. Publish the lasting editor and control contracts, tested revisions, fallback instructions and outstanding performance risks. Activate P2 for the matched window baseline and acceptance review. Leave the default unchanged.

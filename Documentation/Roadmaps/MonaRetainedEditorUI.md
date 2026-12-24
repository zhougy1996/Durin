# Mona Retained Editor UI Roadmap

Summary: Prove Mona on the World Outliner, then use measured editor workflows to decide which panels and shell services to migrate.

Last reviewed: 2026-12-24

Status: Active
Completed:

## Current Status

P0 starts with the [Retained World Outliner](../Plans/MonaRetainedWorldOutliner.md). Mona already provides [virtual trees, rows and drag routing](../Runtime/Application/MonaWidgets.md#tree-views). The [first roadmap](MonaRetainedUI.md) closed with a hold. The [pilot acceptance decisions](../Plans/Archive/2026-12/MonaPilotAcceptance.md#deferred-acceptance) still govern Details and the game HUD. Keep the immediate Outliner available and default throughout the pilot.

## Outcome

An editor user can find, select, focus, organize and edit actors in a retained Outliner while using the existing viewport and Details. Switching back preserves the world, selection and undo history. End with a separate decision for each proposed expansion, backed by correctness, interaction and cost evidence.

## Milestones

- [ ] P0: [Retained World Outliner](../Plans/MonaRetainedWorldOutliner.md). Start from the existing hierarchy model and Mona tree. Exit with an opt-in native window supporting search, navigation, shared selection and focus on real levels, including runtime read-only inspection. Demonstrate bounded row creation and safe teardown.
- [ ] P1: Mona Outliner Editing. After P0, bring the existing command set to the retained surface. Cover visibility, actor creation and clipboard operations, folder management, rename, delete confirmation, attachment and detachment with transform rules. Exit when both views produce equivalent world, selection and history outcomes, including rejected drops, cancellation, undo, redo and read-only transitions. Add common controls only for demonstrated gaps.
- [ ] P2: Mona Editor Panel Acceptance. After P1, replay matched immediate and retained workloads against the P0 baseline. Include viewport picking, Details refresh, live edits, large hierarchies, native focus, IME composition, mixed DPI and world changes. Exit with a published adopt or hold decision, known regressions, fallback procedure and retrievable measurements. A hold keeps the pilot opt-in. Approval for a separate window alone cannot replace a docked default.

## UE alignment and ownership

Use UE 5.8.0 CL 53629095 as a local design reference. Compare observable behavior at each boundary. Keep Durin's existing model, typed controls and editor command ownership.

| UE reference under `Engine/Source` | Durin decision |
| --- | --- |
| `Runtime/Slate/Public/Widgets/Views/STreeView.h` and `SListView` | Keep virtualization, row reuse, navigation and expansion mechanics in Mona. Preserve the editor's selection when a row becomes invisible. |
| `Editor/SceneOutliner/Private/SSceneOutliner.cpp` and `ISceneOutlinerColumn` | Compose search, tree, columns and status in LevelEditor. Use existing named columns where needed. Introduce column registration only with an independent contributor. |
| `ISceneOutlinerHierarchy`, `FActorHierarchy` and pending tree operations | Bind the current hierarchy revision and project ordered children on demand. Coalesce pending edits before publication and measure refresh and projection separately. |
| `ISceneOutlinerMode` and `FActorBrowsingMode` | Keep selection synchronization, command availability and drop validation in editor code. Validate again at commit against the current world. Extract a mode interface when a second use case needs different policy. |

Keep one UI owner per native window. Reuse [shared selection](../Editor/Architecture/LevelEditing/ViewportEditing.md#shared-selection) and [actor structure commands](../Editor/Architecture/LevelEditing/ViewportEditing.md#actor-structure-commands). No actor, transaction or ImGui types enter MonaCore. Each pilot retains a working immediate fallback.

## Conditional work and closure

- **Mona Editor Workspace** requires P2 approval and resolution of applicable [Details acceptance](../Plans/Archive/2026-12/MonaPilotAcceptance.md#deferred-acceptance) gaps before expanding migration. Prove docking, tab restore, cross-window drag, focus and crash-safe layout fallback with Outliner and Details before proposing a default switch.
- **Mona Asset Browser** requires P2 approval and a measured second workload. Reuse the tree and table contracts for folder navigation and asset results. Assess thumbnail lifetime and asynchronous refresh separately.
- **Refresh optimization** requires a measured bottleneck. Compare breadth, depth, filter churn and live edits before choosing incremental hierarchy updates, finer invalidation or GPU reuse.

Game UI authoring and global ImGui removal stay outside this program. Close after P0–P2, publication of lasting editor and runtime contracts, and a recorded decision to start, defer or drop each conditional item. Follow the [build](../Agents/BuildAndRun.md) and [test](../Agents/Testing.md) workflows for each child plan.

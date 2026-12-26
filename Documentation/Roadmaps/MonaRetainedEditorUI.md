# Mona Retained Editor UI Roadmap

Summary: Migrate existing editor workflows to Mona one panel at a time, make the retained workspace the default and retire each superseded ImGui implementation.

Last reviewed: 2026-12-26

Status: Active
Completed:

## Current Status

The [virtualized widget lifecycle handoff](../Plans/Archive/2026-12/MonaVirtualizedWidgetLifecycle.md#stage-4-evidence) is complete. Keep bounded row reuse. Defer binding and layout changes. The split Release replay flags small-scene first-use scroll and range-selection p95, plus one steady scroll p95 miss.

M0 World Outliner closed as an opt-in pilot on 2026-12-25. The owner accepted the physical retest and the available [Release window evidence](../Plans/Archive/2026-12/MonaEditorPanelAcceptance.md#stage-2-capture-paired-browse-workloads). The owner accepted [M1 Details](../Plans/MonaDetailsMigration.md#stage-3-accept-the-details-pilot) as an opt-in pilot on 2026-12-26. [M2 Editor Workspace](../Plans/MonaEditorWorkspace.md) is open at Stage 7. The opt-in Windows host passed [Stage 1](../Plans/MonaEditorWorkspace.md#stage-1-prove-primary-and-legacy-window-ownership). [Stage 2](../Plans/MonaEditorWorkspace.md#stage-2-build-and-validate-the-dock-model) passed the Win64 dock model and recovery gate. [Stage 3](../Plans/MonaEditorWorkspace.md#stage-3-unify-command-routing-and-activation) passed the command routing and activation gate. [Stage 4](../Plans/MonaEditorWorkspace.md#stage-4-mount-the-level-shell-and-pilot-panels) mounted the Level shell, Outliner and Details. [Stage 5](../Plans/MonaEditorWorkspace.md#stage-5-present-the-level-viewport-and-support-floating-areas) passed the Level viewport, floating area and mixed-DPI checks. [Stage 6](../Plans/MonaEditorWorkspace.md#stage-6-verify-legacy-access-and-rollback) passed legacy access and live rollback. [M2.5 Editor Visual Foundation](../Plans/MonaEditorVisualFoundation.md) closed on 2026-12-26 after owner visual acceptance and current Release resource checks. On 2026-12-26 the owner approved Mona as the Windows project default ahead of the M2 Stage 7 comparison. ImGui remains available for legacy tools and rollback. Integrated performance qualification and retirement remain open.

[Mona surface rendering performance](../Plans/MonaSurfaceRenderingPerformance.md) is active after the Debug idle comparison. Finish the shared rendering work before collecting final M2 Stage 7 timings. Keep the Windows default, visual baseline, rollback and integrated Release budgets in force.

The [first roadmap](Archive/2026-12/MonaRetainedUI.md) closed with adoption on hold. The [deferred acceptance checks](../Plans/Archive/2026-12/MonaPilotAcceptance.md#deferred-acceptance) still govern Details qualification and game HUD adoption. Migration is the long-term editor goal. A hold keeps the affected surface opt-in and blocks dependent rollout until the owning plan records the fix and passing evidence.

## Outcome

Users can edit levels and assets in a retained workspace without an ImGui dependency on those workflows. During migration they can switch back to a supported immediate surface without losing the world, selection or undo history. Retire duplicate implementations as their replacements prove reliable.

## Feature freeze

The freeze applies throughout this program. Lift it for a workflow once its immediate implementation is retired. Shared shell changes remain subject to the freeze until their own migration is complete.

- Defer new editor-facing features on either UI, new ImGui panels, substantial legacy extensions and new ImGui framework work. Keep the existing workflow as the scope of each migration.
- Continue critical fixes, engine and editor domain work, shared command extraction, compatibility fixes and interaction changes needed for migration. Keep temporary diagnostics isolated from production workflows.
- Let the active panel demonstrate missing Mona capabilities. Implement reusable widget behavior in Mona and editor-specific controls in editor modules. Defer speculative controls, a common ImGui/Mona widget API and unrelated game UI authoring.
- M2.5 can change retained presentation and interaction feedback for existing workflows. Keep the immediate control available for comparison. Leave new domain commands, new legacy features and the default switch outside visual work.
- Concentrate implementation on one major panel at a time. Overlap only when integration requires another surface. A completed pilot may await its workspace while the next dependency migrates.

## Milestones

### M0 — World Outliner

Pilot complete. The retained companion shares selection, commands and transactions with the docked Outliner.

- [x] P0: [Retained World Outliner](../Plans/Archive/2026-12/MonaRetainedWorldOutliner.md). Completed 2026-12-25 with browsing, search, shared selection, focus, read-only PIE inspection, bounded rows, teardown, manual review and panel CPU evidence. Both native timing runs belong to P2.
- [x] Between P0 and P1: [Mona Virtualized Widget Lifecycle](../Plans/Archive/2026-12/MonaVirtualizedWidgetLifecycle.md). Completed 2026-12-25 with bounded row reuse, deferred Stages 2 and 3 and the Release regression handoff.
- [x] P1: [Mona Outliner Editing](../Plans/Archive/2026-12/MonaOutlinerEditing.md). Completed 2026-12-25 with shared edit commands, transactions, validated hierarchy drops, owner review and [Release replay](../Plans/Archive/2026-12/MonaOutlinerEditing.md#release-browsing-replay). The combined window repeat is the first P2 gate.
- [x] P2: [Mona Editor Panel Acceptance](../Plans/Archive/2026-12/MonaEditorPanelAcceptance.md). Completed 2026-12-25 after the owner confirmed the fixes for parent activation and shared history shortcuts. M1 may start.

### P2 window acceptance

The owner accepted pilot performance on the current hosts. The uncapped mean frame gap was about 2% in both measured scenes. One [repeated-scroll p95 observation](../Plans/Archive/2026-12/MonaEditorPanelAcceptance.md#pair-review-before-rescoring) remains unresolved. No further tuning is scheduled.

Before closing M2, validate the [comparison budgets](../Plans/Archive/2026-12/MonaEditorPanelAcceptance.md#measurement-contract) with matched geometry in the intended workspace. Check panel CPU, frame pacing, input to first correct present and incremental private bytes against a closed control. Separate first exposure from steady use, revisit scroll and range selection under load and verify lifetime and fallback. Follow the [panel lifecycle](#panel-adoption-and-retirement) for adoption and retirement.

### M1–M6 — Editor migration order

- [x] M1 — Details and Property Editor. The [Mona Details Migration plan](../Plans/MonaDetailsMigration.md) closed on 2026-12-26. Release Sandbox verified the menu, independent component selection, matching edits, cancellation, external refresh, undo/redo, PIE and ImGui fallback.
- [ ] M2 rendering prerequisite — [Mona Surface Rendering Performance](../Plans/MonaSurfaceRenderingPerformance.md). After M2.5, reduce Debug submission costs while preserving shared editor and game rendering. Exit with measured Debug results and verified clipping, input and resource lifetime before final M2 timing capture.
- [ ] M2 — [Editor Workspace](../Plans/MonaEditorWorkspace.md). Integrate Outliner, Details and the scene viewport with menus, toolbars, tabs, docking and floating windows. Prove cross-window drag, focus, command routing, PIE, mixed DPI, layout restore and safe recovery from invalid layouts. Compare Details in the integrated workspace and complete the [Outliner adoption checks](#p2-window-acceptance). Exit with docked Outliner, Details and viewport adopted as the default level workspace, tested rollback and a reachable path to every remaining legacy tool in separately owned windows.
- [x] M2.5 — [Editor Visual Foundation](../Plans/MonaEditorVisualFoundation.md). Applied independent styling, drawing, typography and icons to the Level shell and three panels. The owner accepted the visual baseline and requested no old build. Existing captures provide the visual comparison. Repeated Release runs establish current costs and resource lifetimes only. M2 Stage 7 owns the matched adoption comparison and decision.
- [ ] M3 — Content Browser. After M2 adoption, establish a measured asset browsing baseline and reuse the tree and table controls for folder navigation, search, filtering, asset selection and management. Verify virtualized results, thumbnail lifetime, asynchronous refresh and drag to other panels under measured workloads. Exit with the browser and existing picker workflows adopted in the workspace.
- [ ] M4 — Shared tools and asset editors. After M3, migrate console and utility panels, Texture Editor, Static Mesh Editor, settings and remaining simple tools in that order. Inventory MainFrame, LevelEditor, DurinEd and other editor contributors against actual menu and toolkit entry points. Exit when each in-scope tool opens, performs its existing workflow and reopens on Mona by default.
- [ ] M5 — Material Editor and complex tools. After M4, build graph controls against existing material editing needs. Verify node and connection editing, navigation, selection, history, previews, property changes and save/reopen. Exit when complex workflows are adopted and every production editor entry point has a retained destination.
- [ ] M6 — Legacy cleanup. After M5, close remaining retirement records, remove unused shell integration, switches and adapters, and audit consumers of MonaImGui. Exit when production editing runs without the immediate path and any remaining debug-only consumers have documented owners and scope.

## Panel adoption and retirement

Track each panel in its owning plan through the following states. Record the legacy entry point, shared model and commands, missing controls, comparison evidence and fallback. If a pilot closes before adoption, name the receiving workspace or integration plan in the handoff. That plan owns the remaining checks.

| State | Transition requirement |
| --- | --- |
| Legacy | Keep the existing default under the freeze. Inventory its commands, data, layout and callers before migration. |
| Migrating | Establish the behavior matrix and baseline. Share domain rules and transactions, then implement the retained view and its missing controls. |
| Pilot | Offer an opt-in surface with a working fallback. Verify behavior, failure paths and real-window interaction against the baseline. |
| Adopted | Require scoped parity, performance and lifecycle gates in the intended host. The owner approved an early Windows default for M2 while these checks continue. Verify rollback, layout recovery and access to dependent workflows. Record remaining fallback users and the retirement check in the owning plan. |
| Retired | Verify normal use and restart on the new default. Resolve blocking regressions and migrate remaining callers, saved layouts and fallback dependencies. Remove the old view, switch, obsolete adapters and redundant tests together. Retain shared behavior coverage and verify startup and layout recovery without the old path. |

Apply retirement per panel as soon as these conditions hold. Do not wait for M6. A legacy workspace that still needs the old panel counts as a fallback dependency. Preserve the fallback while that dependency exists.

## Evidence and closure

Use automated checks for edits, cancellation, lifetime and history during development. Capture matched real-window interaction and performance at the owning plan's baseline and acceptance points. Reuse valid evidence for unchanged inputs. Profile refresh, projection and presentation separately before further caching or GPU reuse. Follow the [build](../Agents/BuildAndRun.md) and [test](../Agents/Testing.md) workflows.

Close after M0–M6, including M2.5, pass, each production panel reaches Retired for its legacy implementation and lasting contracts are published in Editor Architecture and Runtime. Game HUD adoption, game UI authoring and global removal of ImGui remain outside this program.

## UE alignment and ownership

The original comparison used UE 5.8.0 CL 53629095. M2.5 uses local UE 5.8.2 CL 56702186 for Slate and EditorStyle. Compare observable behavior at each boundary. Keep Durin's existing model, typed controls and editor command ownership.

| UE reference under `Engine/Source` | Durin decision |
| --- | --- |
| `Runtime/Slate/Public/Widgets/Views/STreeView.h` and `SListView` | Keep virtualization, row reuse, navigation and expansion mechanics in Mona. Preserve the editor's selection when a row becomes invisible. |
| `Editor/SceneOutliner/Private/SSceneOutliner.cpp` and `ISceneOutlinerColumn` | Compose search, tree, columns and status in LevelEditor. Use existing named columns where needed. Introduce column registration only with an independent contributor. |
| `ISceneOutlinerHierarchy`, `FActorHierarchy` and pending tree operations | Bind the current hierarchy revision and project ordered children on demand. Coalesce pending edits before publication and measure refresh and projection separately. |
| `ISceneOutlinerMode` and `FActorBrowsingMode` | Keep selection synchronization, command availability and drop validation in editor code. Validate again at commit against the current world. Extract a mode interface when a second use case needs different policy. |

Keep one UI owner per native window. Reuse [shared selection](../Editor/Architecture/LevelEditing/ViewportEditing.md#shared-selection) and [actor structure commands](../Editor/Architecture/LevelEditing/ViewportEditing.md#actor-structure-commands). No actor, transaction or ImGui types enter MonaCore. Each pilot retains a working immediate fallback.

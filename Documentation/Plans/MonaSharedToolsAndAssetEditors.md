# Mona Shared Tools and Asset Editors Plan

Summary: Move existing utility panels, Texture Editor, Static Mesh Editor, settings and remaining simple tool workflows to Mona while preserving toolkit ownership and rollback.

Last reviewed: 2026-12-27

Status: Active
Completed:

## Current Status

[M4](../Roadmaps/MonaRetainedEditorUI.md#milestones) is active. Stage 0 is next. M3 adopted the [Content Browser](../Editor/Architecture/Assets/ContentBrowser.md#panel-and-presenter-lifetime) in the Windows Mona workspace. The roadmap tracks [deferred M3 qualification](../Roadmaps/MonaRetainedEditorUI.md#deferred-m3-qualification) separately. Keep both browser routes usable. The M2 and M3 deferrals do not change M4 acceptance.

Implementation has advanced ahead of acceptance. Reuse the toolkit host, Texture and Static Mesh work from `e91cd6683` and `2befac523`. The [UX handoff](MonaEditorUXPolish.md#m4-handoff) records partial evidence for Stages 0–4. Complete the entry matrix, Console trace, close paths and legacy budgets now. The [Stage 6 comparison](MonaSlateInvalidation.md#stage-6-evidence) cleared the rendering prerequisite for Console and Activity. The footer alone does not establish adoption.

## Goal

From the Level workspace, run a Console command, inspect its outcome, open a texture and mesh from the browser, change an existing preference, then close and reopen each tool on Mona. Preserve the existing command set, asset identity, edits, previews, errors and recovery. Each workflow reaches the retained default independently. Apply the [feature freeze](../Roadmaps/MonaRetainedEditorUI.md#feature-freeze). Leave material graphs, instance editor bodies and other demonstrated complex workflows to M5. Keep game UI, renderer redesign and global ImGui removal out of scope.

## Ownership and comparison

| Owner | Contract and starting points | Local UE 5.8.0 CL 53629095 comparison under Engine/Source |
| --- | --- | --- |
| MainFrame | [Workspace](../Editor/Architecture/Framework/WorkspaceFramework.md#mainframe-ownership) owns application commands, window choice, drawer arbitration, activation, focus restoration and dock persistence. Keep one active presenter per tool. | Compare the output log's input, message draining and follow behavior in `Developer/OutputLog/Private/SOutputLog.cpp`. |
| DurinEd | [Asset editors](../Editor/Architecture/Framework/AssetEditors.md) own definition dispatch, toolkit identity, edited objects, open method, command eligibility, close negotiation and restoration. Host widgets borrow that state. | Trace `FAssetEditorToolkit::InitAssetEditor` and tab registration in `Editor/UnrealEd/Private/Toolkits/AssetEditorToolkit.cpp`. |
| TextureEditor and StaticMeshEditor | Own per-resource state, preview lifetimes and panel content. Keep builders, render services and asset operations behind existing module contracts. | Compare panel composition and registration in `Editor/TextureEditor/Private/TextureEditorToolkit.cpp` and `Editor/StaticMeshEditor/Private/StaticMeshEditor.cpp`. |
| Settings contributors | [Settings registry](../Editor/Architecture/Framework/WorkspaceFramework.md#settings-window) owns page discovery and registration lifetime. Features own validation and persistence. | Compare selection, page visibility and editability in `Developer/SettingsEditor/Private/Widgets/SSettingsEditor.cpp`. |
| Mona and MonaCore | Reuse [common controls](../Runtime/Application/MonaWidgets.md#common-controls), docking, virtualized views and display sources. Add a reusable capability only when an existing workflow demonstrates the gap. Keep editor commands and asset types in editor modules. | Compare Slate interaction and invalidation for each observed gap. Preserve [Durin styling](../Editor/Design/MonaEditorStyle.md). |

## Implementation Stages

### Stage 0: Inventory entry points and capture baselines

- [ ] Trace [MainFrame commands](../../Engine/Source/Editor/MainFrame/Private/MainFrameModule.cpp), [Mona menus](../../Engine/Source/Editor/MainFrame/Private/Workspace/WorkspaceBars.cpp), status buttons, LevelEditor contributions, toolkit registration, settings pages and feature dialogs. Search Engine and Sandbox source and tests, including plug-in registrations, programmatic opens, restore and hidden ticks.
- [ ] Publish a matrix here with one row per workflow. Record entry points, owner, identity, live state, input and permission rules, async work, persistence, immediate dependencies, baseline fixture, target stage, fallback and retirement checks. Resolve every candidate in Stage 6 and name the receiving milestone for each exclusion.
- [ ] Trace a command from Console input through completion and a browser open through toolkit activation and close. Decide where utility drawers share space with the browser, how standalone and hosted asset editors mount, and how to select a per-tool fallback without changing unrelated panels. Record decisions before changing APIs.
- [ ] Capture repeatable legacy workflows on disposable fixtures. Record log load, filter and follow, asset sizes, preview readiness, active and background tabs, settings writes, cold open, warm reopen and repeated close. Set per-workflow comparison budgets using the [panel protocol](Archive/2026-12/MonaEditorPanelAcceptance.md#measurement-contract). Record host limitations and outstanding real-window runs.

Exit when every known entry has an owner and disposition, the two end-to-end traces identify shared seams, and fixtures can replay success, refusal and cancellation without editing user assets.

### Stage 1: Move Console and Activity History

The [Slate invalidation handoff](MonaSlateInvalidation.md#stage-6-evidence) passed on 2026-12-27. Use the Stage 0 workflow and legacy baselines to assess adoption. Keep [full rebuild](../Runtime/Application/MonaWidgets.md#native-surfaces) available for differential checks.

- [ ] Start with [ConsolePanel](../../Engine/Source/Editor/MainFrame/Private/Panels/ConsolePanel.cpp). Share command history, filtering and visible record selection around [ConsoleRecordModel](../../Engine/Source/Editor/MainFrame/Private/Panels/ConsoleRecordModel.h) and the [tool adapter](../Editor/Architecture/Tools/ConsoleTools.md). Preserve eviction gaps, completion, help, ambiguity, structured arguments, receipt polling and PIE policy. Drain once even when hidden.
- [ ] Route Console drawer and window through one session. Exercise switching to Content Drawer, keyboard capture, dismissal, follow versus manual scroll and reopening at the same record. Check bounded rows during a burst beyond the existing record limit.
- [ ] Migrate [Activity History](../../Engine/Source/Editor/MainFrame/Private/Widgets/EditorNotificationOverlay.cpp) after Console. Preserve notification identity, status, toasts and available actions. Verify expiry, cancellation and callback withdrawal with both surfaces active.

Exit when each command dispatches once, hidden work survives a presenter change, and both panels pass the adoption checks below. Start with EditorHostToolTests and EditorShellTests.

### Stage 2: Connect the retained asset editor host

- [ ] Follow the Stage 0 trace through [AssetEditorSubsystem](../../Engine/Source/Editor/DurinEd/Private/Subsystems/AssetEditorSubsystem.cpp), [ToolkitManager](../../Engine/Source/Editor/DurinEd/Private/Toolkits/ToolkitManager.cpp) and [AssetEditorToolkit](../../Engine/Source/Editor/DurinEd/Private/Toolkits/AssetEditorToolkit.cpp). Separate presentation from existing lifetime and transaction decisions. Exercise a test toolkit before connecting Texture Editor.
- [ ] Bind commands and panels to the active toolkit and registration generation. Preserve Edit/View, multiple resources, distinct window IDs, layout versions, menu extensions, restore and a usable legacy host for unmigrated tools.
- [ ] Test failed mount and rollback, pending close, Save/Discard/Cancel, draft handling, reload, stale callbacks, project switch and shutdown during preview work. Reject presentation changes that would lose a pending operation.

Exit when one toolkit can transfer or recover without duplicate asset ownership, command dispatch or close decisions. Check AssetEditorFamilyTests, EditorShellTests and existing Material Editor host coverage.

### Stage 3: Adopt Texture Editor

- [ ] Use the Stage 2 host for [2D textures](../../Engine/Source/Editor/TextureEditor/Private/FTextureEditorToolkit.cpp) and [volume textures](../../Engine/Source/Editor/TextureEditor/Private/TextureEditorVolume.cpp). Preserve per-asset zoom, channel, mip, axis and slice where supported. Verify switching resources, resizing and layout reset.
- [ ] Route build settings, save, discard, undo/redo, refresh, cancellation and failure through existing actions. Cover pending compilation, payload inspection, reimport, package replacement, stale completion and preview release after close. Keep cube-specific browser details with their registered contributor.

Exit when each supported type opens from both browser routes, presents the correct resource after change and reopens with the expected saved state. Compare pixels on a rendering host. Check AssetEditorFamilyTests, TextureTests and relevant import and property fixtures.

### Stage 4: Adopt Static Mesh Editor

- [ ] After Texture Editor, apply the same host contract to [Static Mesh Editor](../../Engine/Source/Editor/StaticMeshEditor/Private/FStaticMeshEditor.cpp). Keep [preview](../../Engine/Source/Editor/StaticMeshEditor/Private/Widgets/StaticMeshPreview.cpp) state per resource. Preserve camera controls, framing, wireframe, readiness, bounds, LOD, slot and payload inspection.
- [ ] Trace existing material assignment and reveal routes against the [M3 picker inventory](Archive/2026-12/MonaContentBrowser.md#picker-callers-and-migration-boundaries). Preserve read-only boundaries. Verify missing resources, rebuild, reload, narrow layout, tab changes and teardown with pending work.

Exit when the [inspector workflow](../Editor/Guides/StaticMeshInspector.md) survives close and reopen and preview ownership is bounded. Check StaticMeshMaterialTests, AssetEditorFamilyTests and targeted viewport coverage.

### Stage 5: Adopt editor and project settings

- [ ] Migrate the [settings window](../../Engine/Source/Editor/MainFrame/Private/Settings/EditorSettingsWindow.cpp) and its registered pages. Separate page metadata and operations from drawing callbacks. Support incremental conversion with scoped withdrawal and a working destination for each unmigrated page.
- [ ] Verify category search, exclusions, direct page opens, reset, invalid edits, failed persistence and restart. Cover Appearance, Display, Viewport and Controls, Content Browser, Material Editor preferences and [project startup](../../Engine/Source/Editor/MainFrame/Private/Settings/GameMapsSettingsPage.cpp), including exact World assignment, clear and reveal.

Exit when every inventoried page opens through its original route and restores only accepted settings. Test disposable stores with EditorHostToolTests, EditorPropertyTests and ProjectAssetReferencesTests.

### Stage 6: Migrate remaining simple tools

- [ ] Work through Stage 0 rows one at a time. Candidates include Python Scripts, Plugins, Project Asset Upgrade, Export Game, About, import dialogs, slow tasks, confirmation windows and feature-owned browser dialogs. Trace each actual host before assigning work. Keep platform file dialogs and existing service boundaries.
- [ ] Preserve progress, cancellation, modal ordering, validation, restart requirements and error recovery. Use disposable projects and fake endpoints for destructive, external or restart actions. Verify provider withdrawal, hidden-host servicing and late callbacks after close.

Exit when every in-scope row has a retained default and tested fallback. List any complex editor dependency with its entry point, evidence and M5 owner.

### Stage 7: Verify integrated adoption and hand off to M5

- [ ] Run the complete Console to browser to asset editor to settings workflow. Include a still-immediate material editor, restart, corrupt layout recovery, live rollback, exit cancellation and final shutdown. Check M2 Level and M3 browser routes independently, including forced ImGui.
- [ ] Reconcile the Stage 0 matrix with production entry points and the [retirement rules](../Roadmaps/MonaRetainedEditorUI.md#panel-adoption-and-retirement). Retire eligible views, record remaining users and blockers, publish lasting contracts and update the roadmap. Hand complex workflows to M5 with their shared dependencies and fixtures.

Exit when all M4 workflows open, perform their existing operations and reopen on Mona by default, with matched evidence and no unowned legacy entry.

## Adoption checks

Apply these checks per tool before switching its default. Stage 2 verifies infrastructure with a fixture and takes its first production acceptance in Stage 3.

- Follow the [build](../Agents/BuildAndRun.md) and [test](../Agents/Testing.md) workflows. Select the owner and affected consumers, including private test copies. Add missing cases to the owning target. Use an all-production build for shared host changes when bounded coverage cannot establish linkage across editor modules.
- Compare legacy, retained and closed controls with the same revision, data, geometry, DPI and foreground policy. Keep raw runs under `Build/MonaSharedToolsAndAssetEditors/<revision>/<tool>/`. Separate service waits, view CPU, first correct present, steady-state frame times, memory, live rows and preview residency. Report median and p95 where repeated samples apply.
- Check keyboard and pointer access, focus, multi-window DPI, failed saves, restart, rollback and resource release. Use headless tests during development. Verify native interaction and rendering on a suitable host before adoption. Keep unmeasured checks open and document any owner-approved change to scope.

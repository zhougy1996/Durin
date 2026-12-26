# Mona Editor Workspace Plan

Summary: Adopt a retained Level workspace with recoverable docking, one command route and independent windows for remaining ImGui tools.

Last reviewed: 2026-12-26

Status: Archived
Completed: 2026-12-26

## Current Status

The Windows Level workspace shipped as the project default with live and startup rollback. On 2026-12-26 the owner deferred integrated Release qualification and authorized [M3 Content Browser](MonaContentBrowser.md). Functional scope closed on the [Stage 7 evidence](#stage-7-measure-and-adopt-the-workspace) and [panel inventory](#panel-handoff). The [roadmap](../../../Roadmaps/MonaRetainedEditorUI.md#p2-window-acceptance) tracks the outstanding comparison. Keep ImGui available until retirement checks pass.

## Goal

Open a level with a docked viewport, World Outliner and Details. Users can rearrange, float, restore and reset them, run PIE and reach every existing tool. Preserve documents, selection, transactions and unsaved edits during a live fallback. Keep the [feature freeze](../../../Roadmaps/MonaRetainedEditorUI.md#feature-freeze). M3–M5 own conversion of the remaining tool bodies.

## Source review

Local reference is UE 5.8.2 CL 56702186 under `D:\Programs\UE_5.8\Engine\Source`. Paths below start there. The decisions in this plan describe proposed Durin behavior.

| Concern | UE evidence | Durin at `b420b0d01` and consequence |
| --- | --- | --- |
| Top-level windows | `Editor/MainFrame/Private/MainFrameModule.cpp` registers a hidden root before restoring content. `Runtime/Slate/Private/Framework/Application/SlateApplication.cpp` separates window registration, native children, activation and user focus. | [Launch](../../../../Engine/Source/Runtime/Launch/Private/EngineLoop.cpp) registers the hidden startup window before rendering initialization. [MainFrame](../../../../Engine/Source/Editor/MainFrame/Private/MainFrameModule.cpp) binds it to ImGui, creates the viewport and shows it. [Mona](../../../../Engine/Source/Runtime/Mona/Private/Application/MonaApplication.cpp) rejects an existing window in `AddNativeWindow`. Re-registering the primary would fail. |
| Ownership and layout | `Editor/LevelEditor/Private/LevelEditor.cpp` creates a manager under the owner tab. `SLevelEditor.cpp` registers spawners, loads a versioned layout and retries a default. Slate's `Framework/Docking/TabManager.cpp` restores areas, splitters and stacks. `LayoutService.cpp` handles configuration. | MainFrame and [LevelEditor](../../../../Engine/Source/Editor/LevelEditor/Private/FLevelEditorToolkit.cpp) each build an ImGui dock space. Durin's [FTabManager](../../../../Engine/Source/Editor/DurinEd/Public/Framework/TabManager.h) presents assets within a toolkit. Leave asset identity and document closing there. Give window topology its own model. |
| Moving a tab | Slate's `Framework/Docking/FDockingDragOperation.cpp`, `SDockingTabWell.cpp` and `SDockingArea.cpp` distinguish insertion, split targets and a new floating area. | [MonaPanelWindow](../../../../Engine/Source/Editor/LevelEditor/Private/Panels/MonaPanelWindow.cpp) gets its owner from the ImGui main viewport. Both pilots attach to whole windows. Extract mountable content before enabling a move. Reuse Mona's desktop drag session and [MSplitter](../../../../Engine/Source/Runtime/Mona/Public/Widgets/MSplitter.h). |
| Commands | Slate routes preview and bubbling keys on the focus path. `SLevelEditor::OnKeyDown` checks active toolkits and Level commands. `Framework/Commands/UICommandList.cpp` resolves chord contexts, availability and repeat policy. | MainFrame polls Save, drawer and history keys. Level polls play shortcuts. Pilot widgets call [FMonaUICommandList](../../../../Engine/Source/Runtime/MonaCore/Public/Application/MonaUICommandList.h). Its fixed parent chain shadows disabled bindings, but a false execution result also means no match. A second dispatch can run the wrong command. |
| Viewport | UE registers viewport content as a tool tab. | [SceneViewportPanel](../../../../Engine/Source/Editor/LevelEditor/Private/Panels/SceneViewportPanel.cpp) registers the primary scene viewport, draws immediate images and reads ImGui geometry. [MViewport](../../../../Engine/Source/Runtime/Mona/Public/Widgets/MViewport.h) already paints a retained display source. [Editor startup](../../../../Engine/Source/Editor/DurinEd/Private/Editor/EditorEngine.cpp) checks the scene generation against the startup window. A restored floating or hidden viewport can leave readiness pending. |

## Ownership decisions

- **MonaCore** owns input, focus paths, commands and a pure dock tree with deterministic edit operations. Keep editor identifiers opaque. No application, platform handles, file I/O or toolkit dependencies.
- **Mona** owns the live projection of that tree, generic tab wells, splitters, drop feedback, native surfaces, capture and DPI conversion. The application owns native destruction and presentation. A tab carries content supplied by a factory. A widget has one parent.
- **DurinEd** owns host-neutral workspace contributions, scoped registrations, activation and deactivation policy through the existing [editor framework](../../../Editor/Architecture/Framework/WorkspaceFramework.md). The asset editor subsystem and toolkit manager remain authoritative for sessions and close prompts. No concrete MainFrame dependency. Keep ImGui types out of new contracts.
- **MainFrame** composes the application shell, root layout, floating area hosts, application commands and legacy windows. One host update per frame runs even with Level hidden. MainFrame owns the storage adapter and recovery UI. It calls toolkit contributions through DurinEd.
- **LevelEditor** owns the Level layout profile, factories, selection, viewport controller, play policy and panel actions. Both presentations consume the same services. The Level session survives unmounting a view.
- **MonaImGui** owns only immediate backend bindings and rendering for legacy windows. Launch keeps frame ordering and backend lifetime. No widget abstraction shared between ImGui and Mona.

### Window and presentation contract

Keep the registered startup window as the primary. Add a narrow Mona operation to attach a retained surface to a registered, hidden, unbound window before viewport creation. Verify application membership, content mode and target ownership. Roll back partial attachment without destroying the caller's window. Preserve existing rejection of live native or scene targets. Use the ordinary creation path for new floating windows. Explicitly track logical owner, native parent where supported and presentation target separately.

A window has one presenter. For live fallback keep the primary retained shell available until the immediate Level workspace has presented in its own host. Transfer command ownership and visibility together, keeping a reachable way back. On a forced legacy restart use the original startup binding. No live operation needs to rebind an existing swapchain. Bind the ImGui main viewport to a separate legacy tool host in retained mode. Keep its platform windows in that family. Gate [main viewport submission](../../../../Engine/Source/Runtime/MonaImGui/Private/Backend/MonaImGuiBackend.cpp) and input when hidden. Never infer the legacy owner from the first registered window. Closing a tool host must not request editor exit. MainFrame alone coordinates application close, veto, dirty prompts, edit settlement, child teardown and root release.

Track the actual composition window of the primary scene display through the neutral host contract. [QueryPresentation](../../../../Engine/Source/Runtime/Engine/Private/Client/SceneViewport.cpp) must match that window, output and current scene generation. Reject stale receipts after moves. Restore a visible foreground viewport before startup admission when the saved viewport is hidden or unreachable. No-world startup still requires the primary shell present. Keep game startup and window-backed PIE independent.

For each frame, route platform events, drain validated workspace operations at a safe boundary, then run immediate callbacks. Apply edits and refresh visible retained content before Mona snapshots it. Defer structural changes requested during traversal until the next safe boundary. Preserve scene submission and render-thread release ordering. Reject a queued operation whose workspace or source tab has since closed.

### Layout and recovery contract

A versioned profile contains one primary area and zero or more floating areas. An area contains a split or a stack. Splits store orientation and positive finite shares. Stacks store ordered tab keys and one selected open tab. Scope keys by workspace and stable panel ID, adding a persistent instance key only for repeatable documents. Host stacks accept workspace roots. Level stacks accept registered Level panels. Reject cross-scope drops. Keep existing asset keys and ImGui identities out of the serialized tree.

Compute a candidate tree before changing live ownership. Validate scope, singleton uniqueness, active keys and minimum sizes. Reserve the destination, ask affected editors to settle, then transfer content at a safe dispatch boundary. Publish focus and geometry only on success. Collapse empty branches and retire empty floating areas afterwards. Cancellation, stale drag IDs, failed allocation or veto must leave the source usable. Layout edits never enter world undo.

Persist committed trees separately from `imgui.ini`, toolkit panel visibility, `EditorHostSettings.yaml` and Level camera settings. Use schema and profile versions, logical bounds and display identity, bounded parsing and atomic replacement after successful restore. Preserve unreadable or newer input for diagnosis. Prune missing optional providers, repair selection, normalize shares and clamp disconnected displays. Fall back to the affected default for invalid structure, duplicate singletons or missing required content. Reset Active Editor Layout changes only Level. Reset Editor Layout changes only host state.

### Command contract

Resolve one target per native event. Keep the origin window, owning workspace and focus generation stable across dispatch. Revalidate after callbacks. Menu opening preserves the initiating editor target. Focus on a floating Level panel activates that same toolkit through the subsystem. A rejected deactivation restores the old target.

| Input | Owner and expected result |
| --- | --- |
| Modal, drag, captured preview, PIE input | The owning mode consumes its reserved events first. Escape cancels one operation. Prevent editor shortcuts leaking into gameplay or a background host. |
| Text, navigation, local undo | Route through the focused widget path. Handled input, redirected focus or capture changes stop fallback. |
| Unhandled chord | Search panel, toolkit and application scopes once. Distinguish absent, blocked and executed. Only absence continues. Suppress prohibited repeats. |
| Menu, toolbar or context action | Resolve by stable command ID through the same action and availability checks. Recheck the live target on invocation. Disabled and stale targets do nothing. |
| Save, history, Delete, Play, Ctrl+Space | Save and history target the active toolkit. Delete requires the focused selection context. Play uses Level admission. The drawer remains application-owned. Verify one invocation across native and legacy focus changes. |

## Implementation Stages

Each stage depends on the preceding gate. Use the [build](../../../Agents/BuildAndRun.md) and [test](../../../Agents/Testing.md) workflows. For shared contracts audit Engine and Sandbox consumers before changing signatures. Record the tested revision, case selection and remaining risks here.

### Stage 0: Establish the migration boundary

- [x] Trace window registration, presentation, tab identity, commands and scene readiness against UE and Durin. Record dependencies, failure modes and ownership above.
- [x] Carry forward the M0 and M1 fallback obligations and define the adoption gates below. Preserve both legacy defaults during implementation.

### Stage 1: Prove primary and legacy window ownership

- [x] Capture the current Release startup and close behavior with and without a level. Inventory MainFrame menus, drawers, toolkit actions, modal prompts and shortcuts with their legacy destinations. Include project browser, custom title-bar hit testing, modal move and resize, and startup error paths.
- [x] Implement the hidden primary attachment and explicit legacy binding behind an opt-in host choice. First exercise a retained root with the existing Level viewport still presented by the legacy host. Report its actual composition window. Keep the normal startup path available without reading a retained layout. Validate that legacy-only backend initialization, input and rendering never claim the retained primary.
- [x] Prove one presenter per window, exactly one host update, current-generation first present and bounded startup. Test failed target creation, wrong-window receipts, hidden legacy host, close veto and teardown. Run MonaViewportTests and EditorShellTests plus focused startup coverage and Release Sandbox. Stop if the bridge needs two presenters on a window.

#### Stage 1 inventory and evidence

Stage 1 used `DURIN_MONA_WORKSPACE=1` for the Windows pilot. For current defaults see [Stage 7](#stage-7-measure-and-adopt-the-workspace). The [host implementation](../../../../Engine/Source/Editor/MainFrame/Private/EditorHostWindows.cpp) gives the retained primary a system frame and a single action to reveal Editor Tools. Registration follows size assignment. The first trial requested a zero-sized tool window and failed in GLFW. Mona now checks native creation before reading client geometry.

| Entry or operation | Destination during coexistence |
| --- | --- |
| File, Edit, Tools, Window, Help | [MainFrame](../../../../Engine/Source/Editor/MainFrame/Private/MainFrameModule.cpp) draws these on Editor Tools. Save Current (Ctrl+S), Undo and Redo use the active toolkit. Save All, export, plugins, preferences, project settings, asset upgrade and About stay with the shell. |
| Editors, panel toggles and resets | Window focuses toolkit roots and exposes global and workspace resets. [LevelEditor](../../../../Engine/Source/Editor/LevelEditor/Private/FLevelEditorToolkit.cpp) contributes project and Level actions, the viewport, rendering diagnostics, Outliner, Details and pilot windows. Asset tabs, menus and local commands stay with their owning toolkits. |
| Drawer, status and background work | Ctrl+Space and reveal requests target the Content Browser. Console, Python Scripts, Activity History, notifications and drawer docking stay on the existing host. The editor tick remains the single service update path. |
| Native frame and prompts | The tools window publishes custom title-bar hit regions. ApplicationCore retains native move and resize handling. Modal continuations do not tick services again. Loading, project browsing, startup errors, slow tasks, toolkit close and dirty package prompts use the immediate host. The primary owns exit. |
| Viewport input and play | The existing Level toolbar and play commands target the immediate viewport. The scene image reports its composition window. The editor keeps separate primary-shell and scene-output checks. |

On 2026-12-26, the Win64 Release `all` build over `e990ffbe6` passed. Before implementation, 100-tick Sandbox and project browser controls each exited normally with 102 immediate frames. Final 180-tick runs with `DURIN_MONA_REVIEW` under Build recorded the following complete counts. Every run reached readiness and exited normally.

| Local CSV | Host | Frame records | Immediate | Native |
| --- | --- | ---: | ---: | ---: |
| M2-check.csv | Default Sandbox | 182 | 182 | 0 |
| M2-checksplit.csv | Split Sandbox | 182 | 182 | 182 |
| M2-checkbrowser.csv | Split project browser | 181 | 181 | 181 |

In Release Sandbox on GrayboxStage15, closing Editor Tools during embedded PIE left the same window and runtime World active. Closing it again while paused preserved the paused state. Stop restored the editor World. Closing then hid the tools, **Show Editor Tools** revealed the same window, and primary close exited normally. The PIE capture hit its sample limit and was excluded from counts. A separate complete hide/reopen run (`M2-reopen.csv`) recorded 5,133 paired frames, 14,490 native-only frames and 3,242 paired frames before the final shutdown frame.

Win64 Debug MonaViewportTests, EditorShellTests, ViewportTests, EditorOperationTests and EditorObjectTests passed 982 cases with seven skips. Coverage includes [target creation failure and ownership](../../../../Engine/Tests/Native/EngineTests/Private/Viewport/ViewportDisplaySourceTests.cpp), hidden hover, [single host tick and stale scene receipts](../../../../Engine/Tests/Native/EngineTests/Private/Editor/EditorToolTests.cpp). Three focused LaunchStartupCharacterizationTests passed with the opt-in enabled for bounded browser shutdown, missing explicit project and empty default level. Detached PIE, cross-monitor movement and full legacy parity remain later gates.

### Stage 2: Build and validate the dock model

- [x] Add pure tree operations for open, focus, hide, reorder, split, move, float, close and reset. Separate spawner registration and runtime instances from saved intent. Support unregister and re-registration without dangling callbacks.
- [x] Implement the storage adapter and scoped defaults. Keep the Level viewport left, the right column at 24% and Outliner above Details at 35% of that column when space permits.
- [x] Gate on deterministic round trips, randomized valid moves, repeated open, corrupt and future versions, missing providers, tiny windows, monitor removal, interrupted writes and independent reset in MonaCoreBoundaryTests and EditorShellTests. Rejected edits preserve the previous tree.

On 2026-12-26 the Stage 2 changes over `938f3bd31` passed on Win64. Following the UE 5.8 tab manager and layout service split, the [value tree](../../../Runtime/Application/MonaWidgets.md#dock-layout-values) is independent of factories and live widgets. [MainFrame](../../../Editor/Architecture/Framework/WorkspaceFramework.md#retained-dock-profiles) restores two profiles only in the opt-in project host. Stable panel keys replace renderer IDs. Binary splits derive the second share. Level and immediate layout defaults share the same proportions.

- Debug passed MonaCoreBoundaryTests (61), EditorShellTests (61), NativeWindowModalLoopTests (10) and EditorHostToolTests (82). Coverage includes 1,000 seeded moves and splits, deterministic save/reload, factory replacement during creation, rejected edits, bounded recovery, simulated display loss and a forced Win64 replacement failure with the old bytes intact.
- Release `all` passed. Both 180-tick Sandbox runs reached readiness and exited normally. The default recorded 183 immediate-only frames. The opt-in host recorded 182 frames with one native and one immediate submission each.
- Live projection, drag transfer and physical monitor changes remain in Stages 4–5. Display identification uses the GLFW device name on Windows with a name/index fallback. Host reset and active Level reset have independent storage tests. The menu clicks were not replayed in this stage.

### Stage 3: Unify command routing and activation

- [x] Introduce a match result in the command resolver while preserving existing boolean callers. Reuse binding metadata and fixed parent scopes. Adapt immediate shortcuts and retained input at their entry points. Remove duplicate polling as each action moves.
- [x] Expose application menus, workspace contributions and toolbar actions by command ID. Preserve File, Edit, Tools, Window and Help ownership. Keep tool-specific actions scoped to their editor.
- [x] Exercise every row of the command table with focused and inactive windows, callback removal, disabled shadows, repeated keys, dirty editor veto and PIE. Require identical availability and exactly one action across shortcuts and buttons in EditorOperationTests, EditorShellTests and ViewportTests.

On 2026-12-26 the changes over `0fe12aa26` passed on Win64. Local UE 5.8 references were `FUICommandList::ConditionalProcessCommandBindings`, `SLevelEditor::OnKeyDown` and `FGlobalTabmanager::SetActiveTab`. Durin retains one fixed parent per list and revalidates the target after eligibility. See [command lists](../../../Runtime/Application/MonaWidgets.md#command-lists) and [application commands](../../../Editor/Architecture/Framework/WorkspaceFramework.md#application-commands).

- Debug passed 833 cases across EditorOperationTests (254), EditorShellTests (63), ViewportTests (262), MonaCoreBoundaryTests (62), MonaViewportTests (110) and EditorHostToolTests (82). Two directory symlink cases and five opt-in review captures skipped.
- The gate exercised local text and navigation, capture, drag, popup suppression, focus redirection, inactive windows, repeats, disabled shadows, same-ID replacement during eligibility, dirty deactivation veto and stale menu targets. Save, history, selection Delete, Play and the content drawer use shared handles. Two distinct chords in one immediate frame each executed once.
- The first PIE run exposed a disabled F7 regression. Only an executed session control owns a game press. A disabled control still reaches gameplay, while a disabled editor match blocks parent fallback. The original dedicated-window test passed unchanged.
- Release `all` passed. Three 180-tick Sandbox runs reached readiness and exited normally. Each recorded 183 frames with one immediate submission. The default had no native submissions, the opt-in host had one per frame, and the opt-in host with the ten-actor Outliner had two per frame. These runs checked startup and presentation. Input and veto coverage came from native tests. Physical menu and focus replay remains part of integrated workspace review.

### Stage 4: Mount the Level shell and pilot panels

- [x] Project stacks and splitters into a retained root. Add only the tab, menu, toolbar and focus behavior required by the existing shell. Preserve native caption controls, draggable regions and [title-bar hit tests](../../../Runtime/Application/WindowFrames.md) at each scale. Move refresh out of `FLevelEditorToolkit::OnDrawToolkit` into one host update before surface preparation.
- [x] Extract content and edit lifetime from [Outliner](../../../../Engine/Source/Editor/LevelEditor/Private/Panels/MonaWorldOutliner.cpp) and [Details](../../../../Engine/Source/Editor/LevelEditor/Private/Panels/MonaDetails.cpp). Use the same factories for docked and companion placement. Retain search, expansion, selection and history. Keep an actionable route to legacy tools while the scene still uses its legacy host.
- [x] Verify menu open and focus, hidden tabs, repeated mount, selection handoff, multi-object edits, cancellation, stale callbacks and undo with the immediate panels closed. Run ViewportTests, EditorPropertyTests and EditorShellTests. Require no duplicate subscriptions or panel refresh.

On 2026-12-26 the changes over `eb53a4a80` passed the Win64 Stage 4 gate. Local UE 5.8 references were `FTabManager::RestoreArea_Helper`, `RestoreSplitterContent` and the Level tab spawners in `SLevelEditor`. See [Level surface and panel lifetime](../../../Editor/Architecture/Framework/WorkspaceFramework.md#level-surface-and-panel-lifetime).

- Debug passed 599 cases across ViewportTests (263), EditorPropertyTests (17), EditorShellTests (65), MonaViewportTests (110), MonaCoreBoundaryTests (62) and EditorHostToolTests (82). Five opt-in captures skipped. Native tests covered detached and remounted controls, failed publication, focus, selection handoff, stale edits, cancellation, mixed values and undo without immediate panels. Caption hit tests covered 100%, 125%, 150% and 200%.
- Release `all` passed. In Sandbox, hiding Details survived restart. Window reopened Details in the compact stack. Reset and maximize restored the default split. Selecting DirectionalLight in Outliner updated Details. Show Scene Viewport raised Editor Tools.
- The first 800 × 500 run clipped Outliner rows. Compact projection fixed the split allocation. At 640 × 360 the control rows still crowded the tree, so the primary now uses smaller control padding. Stage 5 completed the interrupted visual check at that size.
- The final 16,700-tick run with `DURIN_MONA_WORKSPACE=1` and `DURIN_MONA_OUTLINER=1` reached project readiness and exited normally. All 16,703 recorded frames had one native and one immediate submission. The Outliner request reused the primary surface. This verifies presentation counts, not performance or mixed-DPI interaction.

### Stage 5: Present the Level viewport and support floating areas

- [x] Extract scene and camera preview ownership from immediate draw lifetime. Feed existing viewport input and gizmo logic from retained geometry. Include toolbar exclusion, overlays, pick coordinates, capture, keyboard focus, live resize and PIE transitions.
- [x] Transfer the single Level display between hosts with the existing viewport source. Implement tab insert, edge split, detach, redock and floating close. Distinguish desktop release from invalid drops and cancellation. Revalidate owner and DPI before commit.
- [x] Run MonaViewportTests and ViewportTests. In Release move each panel between mixed-DPI windows, cancel mid-drag, close a target, minimize, restart with a floating viewport and unplug or simulate removal of a display. Verify current output receipts, correct picking, undo and PIE start, pause, stop and focus return.

Win64 acceptance on 2026-12-26, starting from `e701a7a1e`

- Compared the local UE 5.8 Slate viewport input and focus handlers, `SDockingTabWell::OnDrop` and `FDockingDragOperation::OnDrop`. MainFrame owns native areas. LevelEditor keeps a single scene source and camera preview across changes of host.
- In Release Sandbox at 640 × 360, compact Outliner showed three selectable rows. Selection reached Details. Scene picking showed the gizmo. Play, pause and stop returned to the editor. Minimize and restart with a floating viewport also passed.
- Used **Float** to move Viewport, Details and Outliner from the 200% primary to the 150% secondary. Picking Graybox_Floor in the floating viewport selected it in the primary Outliner. Closing Details returned it to the primary with selection intact. Selecting Graybox_WallNorth in the floating Outliner updated primary Details.
- Injected pointer and key events through Mona on two real native surfaces at different scales. A normal release requested one move. Escape, deferred target close and target destruction before release produced no drop, cleared capture and preserved source focus and content. A close request now cancels a receiving drag immediately so a same-frame release cannot replace the pending redock. The dock profile test simulated monitor removal.
- Release restart restored Viewport (960 × 640 logical) and Outliner (480 × 640) at 150%. All 241 recorded frames had three retained surfaces and one immediate host. Default startup recorded only the immediate host for 242 frames. The profile hash stayed unchanged.
- Release `all` built. EditorShellTests, MonaViewportTests and ViewportTests passed 443 cases in Release with five optional captures skipped. Coverage includes current presentation receipts, picking, undo and embedded play input handoff. Debug added EditorHostToolTests, MonaCoreBoundaryTests and EditorOperationTests for 841 passes and seven skips in total.

### Stage 6: Verify legacy access and rollback

- [x] Walk the Stage 1 inventory from the retained workspace. Verify Content Browser reveal and drag, Console, Activity History, settings, notifications, asset editors, tools, document switching and dirty prompts. Preserve application-level drawer commands with separate legacy presentation. Record each entry, owner, result and remaining dependency.
- [x] Provide an explicit startup override and a live switch to the immediate workspace. Prepare the destination before releasing the source. On veto or failure retain the current workspace. Keep rollback available even when profile parsing fails.
- [x] Test both directions with unsaved documents, active previews, floating tools and play transitions. Settle or reject unsafe transitions. Prove selection, undo stack, world and open assets survive. Reopen after restart with a damaged layout. No unreachable legacy tool or silent data loss may pass.

Win64 acceptance on 2026-12-26, starting from `77da45e62`

The local UE 5.8 references were MainFrame's `RestoreFrom`, Slate's `FTabManager::CanCloseManager` and `SDockTab::ActivateInParent`. Durin keeps toolkit deactivation separate from closing documents. The [live switch](../../../Editor/Architecture/Framework/WorkspaceFramework.md#live-level-workspace-switch) changes the Level presenter without replacing either native window binding.

| Entry | Owner and check | Remaining dependency |
| --- | --- | --- |
| Content Drawer, Ctrl+Space | MainFrame restored hidden Editor Tools and kept the drawer open after tab focus settled. Retained and immediate tests dispatched the application chord once. Desktop Ctrl+Space injection did not reach Mona, although plain Space did. | ImGui drawer and platform key delivery. The toolbar and Tools menu remain accessible. |
| Asset reveal and drag | Details revealed Box under Engine/Models. Dragged from the drawer into empty tool space. Native tests covered external routing and single and multiple asset drops at 150%, toolbar exclusion, stale source and scene rejection. | Content Browser owns the drag snapshot. The retained drop used injected events. Physical cross-screen placement was not replayed. |
| Console, Activity History, notifications | Mona Tools opened the Console drawer and history in Editor Tools. Status and history showed the completed visibility edit. | MainFrame status, history and toast presenters. |
| File, Edit, Tools, Window, Help | Opened Editor Preferences and checked the Tools menu. Reviewed project settings, Python, upgrade, plugins, export, About and reset bindings against the Stage 1 inventory. | Legacy dialogs and toolkit menus. No upgrade, export or reset was executed. |
| Asset editors, document switching and dirty prompts | Opened the Box mesh preview alongside dirty GrayboxStage15. Both tabs survived the round trip. Primary close listed the dirty Level. The operator canceled and the preview stayed open. | Toolkit tabs and MainFrame confirmation UI in Editor Tools. |
| Viewport and play | Changed Graybox_WallNorth visibility in ImGui. Mona retained selection, the edit and both floating surfaces. Undo in Mona restored the wall. PIE disabled the switch and stopping returned to the editor. | LevelEditor shares the world, transactions and viewport client. |

- Release Sandbox logged two complete round trips during dirty document and preview checks. A final run repeated both directions after the drawer fix. No Level changes were saved.
- A temporary incompatible Host profile selected protected defaults. All 201 frames showed three retained surfaces and one immediate host. With both environment flags set, 202 frames showed only the immediate host. The test file remained intact through both launches and was removed afterwards. The Level profile hash did not change.
- Release `all` built. EditorShellTests and ViewportTests passed 336 cases with five skips in Release. Debug added MonaViewportTests, ContentBrowserWorkflowTests, EditorAssetWorkflowTests, EditorPropertyTests, EditorHostToolTests and EditorOperationTests for 951 passes and seven skips. Transition tests cover both directions, stale generation, timeout, refusal, failure and late receipt.

### Stage 7: Measure and adopt the workspace

**Default rollout after M2.5.** The owner moved the default switch ahead of performance qualification. Use the [accepted visual handoff](MonaEditorVisualFoundation.md#stage-7-accept-the-visual-baseline) and its 3200 × 1900 client split for the matched comparison below. Include the first selection and repeated changes separately. M2.5 measured current Release costs without rebuilding the earlier visual revision. Its idle and surface preparation times cannot score adoption. Preserve the original budgets and the owner decision.

- **Deferred.** Compare matched foreground Release runs on the intended docked geometry using the [P2 measurement contract](MonaEditorPanelAcceptance.md#measurement-contract). Use matched closed controls, separate first exposure and steady use, and preserve raw samples under Build. Score median and p95 for panel CPU, frame intervals, event to first correct present and incremental private bytes. Missing samples prevent performance qualification.
- **Deferred.** Repeat Outliner scroll and range selection under load. Measure Details idle, X drag and viewport gizmo separately. Include window lifetime, close residuals and the cost of the legacy host. Do not substitute companion timing for integrated results.
- [x] Obtain the owner decision, switch Windows projects to Mona by default and verify clean Level layout startup, upgrade, restart, live rollback and forced fallback.
- [x] Record functional evidence, remaining legacy users and retirement checks for each panel. Transfer the two deferred measurements to the roadmap.
- [x] Confirm [workspace ownership](../../../Editor/Architecture/Framework/WorkspaceFramework.md#live-level-workspace-switch), [Mona docking](../../../Runtime/Application/MonaWidgets.md#dock-layout-values) and [runtime startup](../../../Runtime/Application/RuntimeLifecycle.md#startup-responsibilities). Hand the Content Drawer and browser to [M3](MonaContentBrowser.md).

**Windows default (2026-12-26).** Over `4e5121bdd`, [DurinEd](../../../../Engine/Source/Editor/DurinEd/Private/Editor/EditorWindowPresentation.cpp) selects Mona for projects when the workspace variable is absent. The project browser stays single-window. MainFrame yields the loading window after Level mounts, using the same close vetoes as an explicit hide. The primary now supplies the maximized state. Use [Window to switch sessions or force ImGui at startup](../../../Editor/Architecture/Framework/WorkspaceFramework.md#live-level-workspace-switch). A hidden tools host can skip its immediate submission. Record host visibility separately in performance captures.

Release Sandbox reached readiness without a Level profile or environment override. In `Build/M25/host-default`, upgrade and restart each retained the original two floating areas on the 150% display with three native submissions per frame for 101 frames. Forced ImGui with an explicit Mona request and the legacy zero override each yielded 102 immediate-only frames. All four runs released their buffers. The 640 × 360 logical run in `Build/M25/default-live` committed both menu switches. Settings and dock hashes matched the originals. Debug EditorShellTests, ViewportTests and LaunchStartupCharacterizationTests passed 350 cases with five skips, including browser, empty-level and startup failure coverage.

**FPS parity after rollout.** The [viewport readout](../../../Editor/Architecture/LevelEditing/ViewportRenderingDiagnostics.md#statistics-and-inspection) shares a half-second engine frame sample with the legacy badge even when Editor Tools is hidden. The expanded diagnostics remain on the ImGui path. Debug ViewportTests passed 268 cases with five skips, including changed rates, disabled controls and unchanged image bounds at 200% and 150%. Release Sandbox at 640 × 360 logical showed changing four-digit rates beside Playing and Paused. See local `Build/M25/fps-live/`. With a temporary 60 FPS limit the display also showed 35 FPS under load. The raw intervals in `Build/M25/fps60/review.csv` include foreground stretches near both 35 and 60 FPS. The original settings and dock profile were restored.

#### Panel handoff

The following records cover the Windows default. [Stage 6](#stage-6-verify-legacy-access-and-rollback) lists the reachable tools and switch failures. The [rendering follow-up](MonaSurfaceRenderingPerformance.md#stage-4-evidence) covers later submission changes. Its diagnostic runs do not establish frame parity. No legacy panel is retired.

| Surface | Shared behavior and evidence | Remaining dependency and retirement check |
| --- | --- | --- |
| Level shell | MainFrame routes application commands and LevelEditor owns the docked session. Stages 2–3 covered recovery and routing. Stage 7 verified startup, restart and both fallback paths. | Editor Tools supplies drawers, dialogs and toolkit tabs. Migrate their callers in M3–M5, then verify dirty close, invalid profiles and restart without the immediate shell. |
| Outliner | LevelEditor selection and history survive switching. Stage 4 covered remount and selection. Stage 6 undid a legacy visibility edit in Mona. | The ImGui Level workspace needs its hierarchy. Repeat loaded scrolling and range selection, then verify hierarchy edits and focus after removing the fallback dependency. |
| Details | Shared property edits and transactions cover mixed values, stale targets and cancellation in Stage 4. Stage 6 checked asset reveal. | Immediate Level properties and editor-specific customizations still use legacy controls. Verify picker callers, drag cancellation, undo and reveal on the retained path before removing the old view. |
| Scene viewport | Both views share the viewport client and world. Stage 5 covered picking and PIE handoff. Stage 7 verified the live FPS display. | The immediate viewport supplies fallback and expanded diagnostics. Preserve diagnostic access and verify placement, capture, PIE and resize without that viewport before retirement. |

M3 inherits the physical Ctrl+Space and cross-screen drag checks from Stage 6. Keep the menu route available during migration.

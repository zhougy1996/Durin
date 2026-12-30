# Mona Menu Slate Alignment Plan

Summary: Adopt UE 5.8.4 Slate and ToolMenus names, interfaces and behavior for Durin dropdowns, context menus and Content Browser actions.

Last reviewed: 2026-12-30

Status: Active
Completed:

## Current Status

Stages 0–5 are implemented against UE 5.8.4 Release. Stage 6 cleanup, build and non-interactive checks passed. The remaining acceptance gate is native desktop replay on macOS and Win64. See the [migration record](#stage-0-migration-record) for the original inventory and baseline.

### Stage 6 evidence

- Tested `d5c49ffd3` plus the Stage 6 changes in this commit on `MacOS-arm64-Debug-DurinEditor`. The last anchored modal card was Render Options. It now uses a popup with nested combo lists. Selection closes only the list, Escape closes the current level and returning to the scene restores focus. Modal layers now center blocking dialogs.
- The all build passed after the shared control header change. The same 12 targets as Stage 2 passed 989 cases. MonaViewportTests passed 147 cases outside the sandbox. Reports and build log are `Build/MenuStage1/stage6owners.xml`, `stage6viewport.xml` and `stage6build.log`. Test output is under `Build/MenuStage6/`. The shared input and menu changes are covered by these targets. Provider contracts were unchanged.
- Final searches in Engine and Sandbox source and test roots found no retired application, menu, command or binding names, obsolete public includes or menu-only modal cards. The diff check against dev passed.
- Simulated surfaces cover point and anchor placement, inline and external layers, negative origins, scale changes, branch flips, stale closes, hover and key transitions, focus loss and actions opening new UI. The default preset has no EditorShellDesktopTests, PlayWindowDesktopTests, EditorGridVulkanTests, MonaTextInputTests or PythonScriptPanelTests. The desktop menu fixture calls `ShowWindow()`. The current session excludes OS popups and has no Win64 desktop. Replay the Stage 6 matrix in isolated desktop sessions on both platforms before closing this plan.
- Desktop fixture audit on `2e8904e56` plus this test change. The compact menu formerly asserted that the last highlighted row reached the client edge. A simulated 360 × 190 client reproduced the mismatch (0.853 vs 1.0 in normalized device coordinates). The assertion now checks the capped list bottom. A second case requests inline, native and inline point menus at the client edge, checks delayed dismissal, keyboard activation and focus loss, and expects a child window on Win64 or the current Cocoa inline fallback.
- Both menu cases passed with temporary simulated clients at 1× and 2×. After removing the temporary fixtures, EditorShellTests passed 54 cases. EditorShellDesktopTests compiled and linked with application tests enabled on macOS arm64 Debug. The default OFF setting was restored. See `Build/MenuDesktopAudit/{scale1,scale2,build,restore}.log` and `Build/MenuStage1/desktopclean.xml`. No application-hosted desktop case ran.

### Stage 5 evidence

- The Outliner and scene viewport share Actor creation. Component and property rows use the stack with live owner checks. Only confirmation retains the Actor modal layer. Graph menus revalidate revision, selection and pin handles. Searchable builders reuse the same menu panel for results.
- The short work-area fixture caps a property menu at 80 units, skips disabled actions, returns focus and dismisses on row removal. Search tests cover Enter, Escape, typed filtering, stale selection and insertion at an edge on material and material-function graphs. The simulated native Outliner test confirms the tree stays enabled and Escape restores its focus.
- macOS arm64 Debug validation passed 1,136 cases across the 12 targets listed for Stage 2 plus MonaViewportTests. Reports are `Build/MenuStage1/finalowners.xml` and `finalviewport.xml`. Verbose output is under `Build/MenuStage5/{owners,viewport}.log`.

### Stage 4 evidence

- Named menus now cover Add, Import, Actions, tree paths, favorites and item views. The grid and list fixture exercises release, drag cancellation, Ctrl+right-click, selection changes, blank space and folder-only copy. ContentBrowserWorkflowTests, EditorShellTests and EditorOperationTests passed on macOS arm64 Debug. See `Build/MenuStage1/stage4all.xml`.
- Repeated the Stage 0 fixture with 1,024 source packages and 2,048 edges. All three ordinary opens produced 16 actions and zero source rows (previously 1,039 actions including 1,024 source rows). The reference capture is inside the click callback. Each invocation produced 1,024 distinct source rows without loading the target package. The unmodified registry suffices. See `Build/MenuStage4/benchmark.log`. Retained tests cover the empty result.

### Stage 3 evidence

- The router tracks a weak press target per pointer. Tests cover retained modifiers, release once, move-away-and-back, wheel, capture loss, cancellation, tree recycling, Shift+F10 and a second right-click outside a live popup. The viewport owns its raw camera press and release.
- macOS arm64 Debug ViewportTests, EditorHierarchyTests, EditorPropertyTests, MaterialEditorInteractionTests, ContentBrowserWorkflowTests, EditorShellTests and MonaViewportTests passed. See `Build/MenuStage1/stage3.xml` and `stage3viewport.xml`. Stages 4 and 5 cover list and tile selection and graph search focus. Native replay remains pending.

### Stage 2 evidence

- Shared command handles, input bindings, builders and anchors migrated across Engine and Sandbox. The main frame builds its bar from command sections. Named menus live in DurinEd. The editor context surfaces migrate in Stages 4 and 5.
- On macOS arm64 Debug, EditorShellTests, EditorPropertyTests, EditorHierarchyTests, MaterialEditorInteractionTests, AssetEditorFamilyTests, SandboxGameplayTests, MonaCoreBoundaryTests, MonaHeadlessTests, ViewportTests, EditorHostToolTests, EditorOperationTests and ContentBrowserWorkflowTests passed together. MonaViewportTests passed separately outside the sandbox. Reports are under `Build/MenuStage1/stage2{all,viewport}.xml`.
- New EditorStyle tests exercise per-open targets, revoked registrations, deferred submenus, keep-open checks, command-created replacement menus and programmatic close with focus return. Stage 6 repeats the all build.

### Stage 1 evidence

Working tree over `ff8bcf706`, macOS arm64 Debug DurinEditor. Public names and headers migrated across the workspace. `FSlateApplication` inherits the menu overloads from the application base so headless and desktop hosts share validation. The host supplies presentation for hosted menus. Native popups already composite alpha. The existing event-driven host has no separate Slate throttle manager.

- The application ABI and widely included widget header changed. The all build passed. MonaViewportTests filter `*Menu*:*Popup*:*Combo*` passed 22 cases, including new desktop-coordinate, focus, hosted-content and dismissal coverage. Simulated work areas cover negative origins and scale changes.
- MonaCoreBoundaryTests, MonaHeadlessTests, ViewportTests, EditorHostToolTests, EditorOperationTests, ContentBrowserWorkflowTests, EditorShellTests and SandboxGameplayTests passed. Reports under `Build/MenuStage1/`. Revalidate after further shared API changes.
- Native macOS and Win64 interactive replay remains outstanding. No new desktop windows or permission prompts are authorized. Keep the final platform gate open. Rebased onto local dev at `03d4cfbb6` after the baseline. Details consumers passed after the rebase.

## Goal

Use one application menu stack for menu bars, combo buttons, pointer context menus and searchable graph popups. Let the caller supply commands, selection and content. Let Slate own placement, focus, dismissal and presentation. Ordinary menus must work outside a narrow dock when native windows are available and inside a constrained host otherwise. Preserve actual dialogs and explicit confirmation flows.

## Interface decisions

Use the UE type and method names directly in Durin. Match overload roles, parameter order, defaults, ownership, return values and event timing. Use the local equivalents for foundational widget, pointer, geometry, text and delegate types where required. Record each substitution in the [migration record](#stage-0-migration-record). Keep Durin's module boundaries and implement the behavior locally. Migrate existing owners in place, avoiding parallel applications, stacks, command registries or permanent forwarding aliases.

UE paths below are relative to `Engine/Source` in the 5.8.4 release. Consult the declarations alongside the corresponding implementations before changing each surface.

| Owner | Target interface and migration | UE reference |
|---|---|---|
| MonaCore | Replace `FMonaMenuStack` with `FMenuStack`. Use `IMenu`, `IMenuHost`, `EPopupMethod` and `FPopupTransitionEffect`. Keep menu identity and branch dismissal here. | `Runtime/Slate/Public/Framework/Application/{MenuStack,IMenu}.h`, `Runtime/SlateCore/Public/Input/PopupMethodReply.h` |
| Mona | Migrate `FMonaApplication` to `FSlateApplication`. Expose `PushMenu`, `PushHostedMenu`, `DismissMenu`, `DismissMenuByWidget` and `DismissAllMenus`. Keep native child windows and platform integration in Mona. | `Runtime/Slate/Public/Framework/Application/SlateApplication.h` |
| Mona | Migrate `MMenuAnchor` to `SMenuAnchor` with `OnGetMenuContent`, `OnMenuOpenChanged`, `SetIsOpen` and `IsOpen`. Use `SComboButton` for button-owned dropdowns. | `Runtime/Slate/Public/Widgets/Input/{SMenuAnchor,SComboButton}.h` |
| MonaCore and Mona | Reuse command bindings as `FUICommandList`, `FUICommandInfo` and `FUIAction`. Move menu construction to `FMenuBuilder` and `FMenuBarBuilder`, with `FMenuEntryBlock` and `SMenuEntryBlock` for model and row. | `Runtime/Slate/Public/Framework/{Commands/UICommandList,MultiBox/MultiBoxBuilder}.h`, `Runtime/Slate/Private/Framework/MultiBox/SMenuEntryBlock.cpp` |
| Editor shared menu service | Use `UToolMenus::RegisterMenu`, `ExtendMenu` and `GenerateWidget` with `UToolMenu`, `FToolMenuContext`, `FToolMenuSection` and `FToolMenuEntry` for named extensible menus. Feed the same builders from existing registered extensions. Keep editor dependencies out of Mona. | `Developer/ToolMenus/Public/{ToolMenus,ToolMenu,ToolMenuContext,ToolMenuSection,ToolMenuEntry}.h` |

The root overload of `FSlateApplication::PushMenu` returns a nullable `IMenu` handle. Its arguments are parent widget, owner path, content, screen summon location, transition effect, immediate focus (true), summon size (zero), optional method (unset), collapse by parent (true) and focus user index (unspecified). The child overload takes a parent menu in place of widget and path and inherits the method. `PushHostedMenu` takes an `IMenuHost` and returns wrapped content through its output argument. Keep hosted content distinct from the choice of native or current-window presentation. A rejected push leaves no visible or focused orphan.

## Stage 0 migration record

### API boundary and declaration map

Use the following declaration locations in the pinned UE release as the signature reference, including overloads and defaults. The paths extend the interface table above.

| Declaration | Local binding |
|---|---|
| `SlateApplication.h:463,478,493,507,530–544` | Keep the existing `Durin::Mona` namespace for `FSlateApplication` and its singleton. Move the public entry point to `Framework/Application/SlateApplication.h`. Resolve an empty owner path from the parent widget. Validate a supplied path against the same root. |
| `MenuStack.h:30–62,95,111,125,138,146,151` and `IMenu.h:19–34` | Put `FMenuStack`, `IMenu` and `IMenuHost` in MonaCore under `Framework/Application`. Use `Push`, `PushHosted`, `DismissFrom` and `DismissAll`. The root stack overload drops the parent widget and adds per-pixel transparency (false) before the focus user index. Hosted overloads take the host, content, wrapped-content output, effect, `EShouldThrottle` and collapse flag. Use the opaque menu ID for popup-window matching and native-close routing. |
| `SMenuAnchor.h:61–63,108–111`, `SComboButton.h:30,61–62,88` | `SetIsOpen(bool, bool = true, int32 = 0)` returns void. `IsOpen() const` returns bool. `OnGetMenuContent` returns a widget. `OnMenuOpenChanged` receives the actual open state. Move old entry factories into builders. Preserve value selection in combo and filter controls. |
| `UICommandList.h:96,140,148`, `MultiBoxBuilder.h:267,282,325,343–350,361,385` | Use `MapAction(command, action)`, `CanExecuteAction` and `TryExecuteAction` with shared const command info. Construct `FMenuBuilder` with close-on-selection and command list first. Keep command and direct-action overloads separate. Use `FNewMenuDelegate(FMenuBuilder&)` to populate children on demand. |
| `ToolMenus.h:161,169,177`, `ToolMenu.h:73,101,114` | DurinEd owns the editor service. `RegisterMenu(Name, Parent = NAME_None, Type = EMultiBoxType::Menu, bWarnIfAlreadyRegistered = true)` and `ExtendMenu(Name)` return borrowed `UToolMenu*`. `GenerateWidget(Name, const FToolMenuContext&)` returns shared widget content. `AddSection` and `FindOrAddSection` return section references. |

DurinEd is already a dependency of ContentBrowser, LevelEditor and MaterialEditor and consumes Mona. Keep the named definitions there as ordinary C++ objects with UE names. Per-open context belongs to the generated content. Existing browser extension registration remains the source for provider contributions. No runtime-to-editor dependency or second extension registry is required.

Use `MWidget` and `MWindow` for `SWidget` and `SWindow`. Use the existing arranged `FMonaWidgetPath` storage for public `FWidgetPath`, replacing the root's private shorthand. Retain weak attachment checks across queued edits. Use `std::shared_ptr` for shared handles with non-null checks at required-reference boundaries, `std::weak_ptr` for weak references and `std::optional` for `TOptional`. Use `FVector2d` for desktop input in place of the UE compatibility vector parameter and `FVector2f` for local layout. Resolve unspecified user index (-1) to the initiating user before converting to the local unsigned user ID. Use `FName` for menu keys, UTF-8 strings and `TAttribute` for labels, existing style brushes for icons, callable delegates and multicast dismissal notifications. Preserve the local headless application and shared application base as stack hosts. Keep tooltip placement separate from `FPopupTransitionEffect`.

### Workspace coverage

At `c4f45d63d` the source and test scan of both projects found 193 distinct candidate files, including broad control includes and non-menu callers. Groups overlap. Reproduce by searching both projects' Source and Tests trees for the identifiers below, their declaring includes and replacements. Cross-check object owners against the configured test graph and conditional CMake registrations. No competing declaration of the proposed menu owners was found.

| Order | Search and consumer scope | Validation owners |
|---|---|---|
| 1 | `MonaApplication.h`, `MonaApplicationBase.h`, `MonaHeadlessApplication.h`, `MonaMenuStack.h`, `GetMenuStack`, `ShowPopup`, `GetOpenPopup`, `DismissPopup`, `EMonaPopupType`, `CalculatePopupWindowPosition`. Move application and stack names atomically. Include Engine game and scene viewports, Launch loop/sample, MainFrame windows, DurinEd toolkit, drawer, tab well, LevelEditor, ContentBrowser, AssetForgeBuiltins, StaticMeshEditor, TextureEditor and the color and object pickers. | MonaCore, Mona, affected modules, MonaCoreBoundaryTests, MonaHeadlessTests, MonaViewportTests, ViewportTests, EditorHostToolTests, EditorOperationTests, ContentBrowserWorkflowTests. Check EditorShellDesktopTests, PlayWindowDesktopTests and EditorGridVulkanTests on their enabled profiles. |
| 2 | `MonaUICommandList.h`, `MonaInputBindingManager.h`, `FMonaUICommand*`, `FMonaUIAction*`, `FMonaInputChord`, `FMonaBindingContext`, `MonaMultiBoxBuilder.h`, `MMultiBoxWidget.h`, `MControls.h`, `FMonaMenu*`, `MMenuAnchor`, `MComboBox`, `MFilterButton`. Migrate command owners before builders and overflow. Include EditorStyle, workspace actions, status bar, play commands, graph commands, editor toolbars, SandboxGameLayer's control include and Sandbox gameplay combo tests. | Previous owners plus EditorShellTests, MaterialEditorInteractionTests, EditorPropertyTests, AssetEditorFamilyTests, Sandbox and SandboxGameplayTests. Check MonaTextInputTests where enabled. |
| 3–5 | `ContextMenu`, `RightUp`, `MTreeRow.h`, `MTreeMenu`, `MActorMenu`, `MDetailMenuList`, `MModalLayer`, `BuildMenu` and `ShowCard`. Separate gesture consumers from unrelated extension categories and confirmations. Include test-only modal, confirmation and drag hosts. | Reuse corresponding targets above, including PythonScriptPanelTests when Python extensions are enabled. Verify provider dispatch with ContentBrowserDataTests when provider contracts change. |

### Baseline evidence

macOS arm64 Debug DurinEditor, `c4f45d63d`. Temporary probes were removed. Local raw logs, probe patches, XML reports and `consumers.tsv` are under `Build/MenuStage0/`. These checks measure behavior and counts. They do not replace the native frame timing or full editor replay in the related plans.

- `EditorShellDesktopTests` passed `FEditorShellDesktopTests.CompactCommandPopupRoutesArrowsScrollAcceptAndEscape` via the application host. In the 360 × 190 native test window with a test renderer, 24 actions skipped disabled index 1 and accepted indices 2 and 23. A temporary two-heading variant switched right, opened a child, escaped from depth two to one, reopened and accepted the child, restoring focus to Edit. In a 260 × 190 split panel the browser-style 340 × 320 card shrank to 244 × 174, disabled the background and restored focus on Escape. This isolates the layout mechanism from the full editor. Application tests were restored to OFF.
- In `FContentBrowserPanelExtensionTests.RealMenuQueriesCapabilitiesWithoutLoadingSavedPackage`, save and unload `/BrowserMenuNoLoad/Asset`. Before constructing the panel, publish 1,024 synthetic `FPackageData` headers via `AssetsSaved`, named `/BrowserMenuNoLoad/Ref0` through `Ref1023`, each with one hard and one soft dependency on Asset. Navigate to the fixture root and select the sole on-disk asset. The publication contained 2,048 edges. Each of three `BuildMenu` calls yielded 1,039 actions including 1,024 distinct Reveal Referencer rows. The package stayed unloaded. The valid-path branch calls `CaptureAssetReferenceIndex` once per build and sorts all edges before filtering. Compare the builder count before adding presentation-only rows.
- Unmodified ContentBrowserWorkflowTests (97) and ViewportTests (276) passed, including multi-selection, stale targets and viewport release gating. MonaViewportTests passed 145/145 in the desktop environment. In the sandbox 144/145 passed. `FMonaSurfaceTests.RoutesOnlyToOwnerAndDropsStaleAndClosedFrames` also failed alone. A temporary router trace recorded a zero platform double-click interval despite a released matching target. Use the desktop baseline to distinguish a left-click regression in Stage 3. Keep the original assertion.

## Implementation Stages

### Stage 0: Revise contracts and map consumers

Start from the current split between [menu stack](../Runtime/Application/MonaWidgets.md#menu-stack), [popup windows](../Runtime/Application/MonaWidgets.md#popup-windows), [common controls](../Runtime/Application/MonaWidgets.md#common-controls) and [browser operations](../Editor/Architecture/Assets/ContentBrowserData.md#panel-boundary).

- [x] Adjust conflicting contracts before dependent code. Identify current behavior and migration targets explicitly. Allow a valid owner path and independent summon point without first focusing the owner. Reserve anchor minimum width for combo buttons. Separate ordinary menu dismissal from background-disabling dialogs. Define right press, right release and context invocation separately.
- [x] Inventory public symbols, includes, callers, tests and affected targets across Engine and Sandbox from `Durin.dworkspace`. Include non-menu users of the application and command APIs, overflow menus, color and object pickers, custom hosts and test fixtures. Record the exact UE declarations, local type substitutions, editor service owner and migration order. Resolve naming or dependency conflicts here.
- [x] Capture baseline desktop behavior for narrow docks, menu switching, nested popups, selection and focus return. Record a reproducible asset set, reference edge count and menu-open work for a heavily referenced asset. Coordinate existing native timing and editor replay work with [Mona Editor UX Polish](Archive/2026-12/MonaEditorUXPolish.md) and [editor refinement](MonaEditorUIRefinement.md).

Exit when contracts permit the migration, each replaced symbol has an owner and consumer coverage, and the baseline can be repeated.

### Stage 1: Implement FSlateApplication and FMenuStack placement

Depends on Stage 0. Use `Runtime/Slate/Private/Framework/Application/MenuStack.cpp` and `Widgets/Input/SMenuAnchor.cpp` under the same private root.

- [x] Migrate the application and stack APIs with their consumers. Replace the focused-anchor-only admission rule in [MonaMenuStack.cpp](../../Engine/Source/Runtime/MonaCore/Private/Application/MonaMenuStack.cpp). Validate owner path, live parent and attachment at dispatch and deferred mount. Implement `IMenu::Dismiss`, `GetOnMenuDismissed`, window and content accessors. Preserve branch IDs, child-first cleanup and one notification per dismissal.
- [x] Carry the summon rectangle and effect through [arrangement](../../Engine/Source/Runtime/MonaCore/Private/Widgets/MonaArrangement.cpp) and [work-area selection](../../Engine/Source/Runtime/Mona/Private/Application/MonaApplication.cpp). Select the monitor at the summon rectangle, convert once between screen and owner units and handle negative origins. Use `EPopupMethod::CreateNewWindow` or `UseCurrentWindow` throughout a branch.
- [x] Apply `FPopupTransitionEffect::TopMenu`, `ComboButton`, `ContextMenu`, `SubMenu` and `TypeInPopup` as appropriate. Measure content, cap menu height at 80% of work area or host client height in logical units, scroll overflow, flip and clamp at edges. Preserve tooltip independence and existing native window retirement.

Exit when point and anchor menus work in both modes, including cross-monitor scale changes, nested left flips, owner removal, rejected pushes and stale native close events. A delayed close must leave a replacement menu intact.

### Stage 2: Unify menu building and command execution

Depends on Stage 1. Use `MultiBoxBuilder.h` and `SMenuEntryBlock.cpp` from the interface table.

- [x] Migrate command and anchor consumers. Route menu bar, overflow, combo and context entries through shared presentation. Support `BeginSection`, `EndSection`, `AddMenuEntry`, `AddMenuSeparator`, `AddSubMenu` and `MakeWidget`. Build submenu contents on demand. Suppress empty sections and redundant separators.
- [x] Align check marks, icons, labels, rebound shortcut hints and submenu arrows. Handle disabled, hidden and checked state changes while open. Keep labels readable in narrow spaces. Preserve selected combo values, keyboard navigation, hover intent and independent level scrolling.
- [x] Implement the named menu APIs needed by the editor. Bind extension lifetime and per-open context without persisting selected objects in menu definitions. Recheck current command targets. Complete requested branch or stack dismissal before running an action that may open another menu, dialog or editor. Respect keep-open actions and checkboxes.

Exit when the same command has matching state and shortcut in the bar, overflow and context menu, unloaded extensions cannot execute, and a command-created popup survives old-stack cleanup.

### Stage 3: Align right-click gestures and focus

Depends on Stages 1 and 2. Follow `Runtime/Slate/Public/Widgets/Views/STableRow.h` and `Runtime/Slate/Private/Widgets/Views/STableViewBase.cpp`.

- [x] Split raw right-button down from menu invocation in [pointer routing](../../Engine/Source/Runtime/Mona/Private/Application/MonaApplication.cpp). Preserve modifiers on release. Invoke `OnContextMenuOpening` once on an eligible release. Cancel pending gestures on scrolling, dragging, capture loss, deactivation or recycled targets. Keep viewport camera capture and graph panning under their respective gesture owners.
- [x] Select an unselected hit, retain a selected multi-selection and resolve blank space separately. Define outside dismissal and a second right-click on a different target so no stale command fires. Keep keyboard invocation independent of pointer gestures.
- [x] Verify immediate focus, searchable content, arrow navigation, Enter, Escape, focus loss and restoration to a live invoker. Preserve a command's new focus after rename or dialog launch.

Exit when list, tile and tree fixtures distinguish click from drag and a desktop replay confirms no accidental menus during camera movement, scrolling or graph panning.

### Stage 4: Migrate Content Browser menus and defer reference queries

Depends on Stages 1–3. Follow `Editor/ContentBrowser/Private/SContentBrowser.cpp` (`GetItemContextMenu`, `MakeAddNewContextMenu`), `Menus/ContentBrowserMenus.cpp`, `AssetContextMenu.cpp` and `PathContextMenu.cpp`.

- [x] Replace the fixed menu card in [RetainedBrowser.cpp](../../Engine/Source/Editor/ContentBrowser/Private/Panels/RetainedBrowser.cpp). Share creation content between anchored Add, blank-space right-click and Ctrl+right-click in the asset view. Anchor the existing importer chooser to Import. Preserve import destination and unavailable states. Keep selection details and confirmation dialogs separate.
- [x] Split [BuildMenu](../../Engine/Source/Editor/ContentBrowser/Private/Panels/ContentBrowserActions.cpp) by context using `FAssetContextMenu` and `FPathContextMenu`. Share `ContentBrowser.FolderContextMenu` across paths, favorites and folder tiles. Give folders priority in mixed selections. Scope folder operations to the displayed folder targets and require one destination for creation. Prevent stale asset selection from receiving folder rename or delete.
- [x] Group asset-specific, common, explore and reference actions. Preserve provider capabilities, clipboard behavior, favorites, redirectors, reimport and multi-selection. Resolve shortcuts and menu execution against the same destination or omit a misleading hint. Validate navigation, selection, permissions and extension lifetime again at execution.
- [x] Replace eager referencer enumeration with a `Find Referencers…` action. Query only when requested and preserve reveal-by-source behavior, including empty results. Keep indexing in AssetRegistry. Measure before adding a new query API. A full Reference Viewer is outside this migration.

Exit when all invocation contexts choose the expected menu and destination, blank space has no Selection Details, and opening an ordinary asset menu performs zero full reference captures or per-referencer row builds. Compare with Stage 0 on the same data and verify actual reference results separately.

### Stage 5: Migrate editor context menu consumers

Depends on Stage 4 as the first integrated consumer. Follow UE `Editor/PropertyEditor/Private/SDetailTableRowBase.cpp`, `Editor/LevelEditor/Private/LevelEditorContextMenu.cpp` and `Editor/GraphEditor/Private/SGraphPanel.cpp`.

- [x] Migrate Outliner, component trees and viewport actor menus. Preserve asynchronous pick validation, selection snapshots, actor creation, deletion confirmation and focus return.
- [x] Migrate Details rows. Preserve active filters, draft and edit boundaries, read-only capabilities and property identity. Verify long menus in a short panel.
- [x] Migrate material node and pin commands and searchable creation content. Keep screen summon position separate from graph insertion coordinates. Focus search on open and reject stale graph revisions or pin handles.

Exit when each consumer opens through the shared stack and its command, cancel and stale-target paths work without a panel-local menu overlay. Retain modal layers for true dialogs.

### Stage 6: Retire legacy paths and verify parity

Depends on Stages 1–5.

- [x] Remove superseded menu-only cards, row builders, old names and adapters after workspace-wide consumer searches. Leave one owner for positioning, dismissal, shortcut display and gesture arbitration. Review the final diff against [code quality](../Development/Standards/CodeQuality.md#review-the-diff).
- [x] Validate affected owners and consumers using the [build](../Agents/BuildAndRun.md) and [test](../Agents/Testing.md) workflows. Include Engine and Sandbox. Expand to an all build if shared application or command header changes prevent bounded coverage. Decide test scope independently. Reuse passing evidence against unchanged inputs.
- [ ] Replay native desktop and current-window modes with edge placement, mixed DPI, small docks, rapid menu switching, keyboard-only operation, focus loss and menu-triggered dialogs. Cover macOS and Win64 native window behavior. Record tested revisions, targets, settings, artifact locations and remaining gaps here. Keep raw samples and screenshots under ignored build output.
- [x] Reconcile transitional text with implemented runtime and editor contracts. Validate the plan and documentation. Close only evidence-backed checks.

Exit when consumer searches show no obsolete menu path, acceptance evidence covers the final relevant inputs and no required platform or interaction gate remains open.

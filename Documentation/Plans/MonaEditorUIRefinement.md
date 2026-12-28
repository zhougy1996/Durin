# Mona Editor UI Refinement Plan

Summary: Recover working space in Level, make property and asset names distinguishable, and align editor controls using a macOS screenshot baseline and UE 5.8.4 implementation comparisons.

Last reviewed: 2026-12-28

Status: Active
Completed:

## Current Status

Stages 1 and 2 passed on macOS. The Outliner shows six complete actor rows plus the root. Details distinguishes both atmosphere fields and fits Transform in three rows at the same dock width. Shared search, property filters, saved favorites, object headers, component edits, root promotion, multi-selection, subtree paste, shared tree controls, batch component edits, inline rename, first-name undo, focus restoration, command bindings, view menu checks, component resizing, component filters and shared tree scroll restoration also passed. Stage 3 is next. Continue Stage 0 checks for each surface, including Console and browser activation. See [Outliner evidence](#stage-1-evidence) and [Details evidence](#stage-2-evidence).

The [migration roadmap](../Roadmaps/MonaRetainedEditorUI.md#panel-adoption-and-retirement) records Level retirement and M4 adoption. [UX Polish](MonaEditorUXPolish.md#implementation-stages) owns its outstanding native replay, host lifecycle and rendering checks. Reuse matching evidence and report new failures there. This review closes none of those checks. Follow the [feature freeze](../Roadmaps/MonaRetainedEditorUI.md#feature-freeze) for shared and unretired surfaces. Keep existing commands and editing semantics. M5 owns the material graph and instance migration. This plan supplies reusable presentation patterns without making every polish item an M5 prerequisite.

## Goal

Make common tasks possible at the existing window size with less scanning and fewer trips to tooltips. Preserve the current icon set, document model, command lists, transaction boundaries, retained widget identity and virtualization. Use UE to compare how responsibilities are divided. Keep Durin terminology, capabilities and artwork.

## Desktop evidence and reproduction

On 2026-12-28 the checkout was at `0d7cac84a` with a clean tracked tree. Used existing MacOS arm64 Debug DurinEditor binaries, Metal, Sandbox and GrayboxStage15. No fresh build or embedded revision check. The normal launcher reached Ready. For macOS window access, followed the [Mac fixture approach](Archive/2026-12/MonaMacOSWorkspace.md#stage-0-fixture) with a copy of the executable, linked libraries and a private copy of launch settings in DurinReview.app. The project stayed in place. The review process exited with code 0.

The log reported 1920 × 960 logical workspace and scale 1. The captured window is 3840 × 1920 pixels including title bar. Measurements below refer to this layout and exclude partially clipped rows. The local review bundle is `Build/MonaReview/index.html` with 17 original JPEGs in `captures/`, also packaged as `Build/MonaReview/MonaReview.zip`. IDs are filename prefixes. Build artifacts are local and disposable. Use the steps below when unavailable. These are visual observations, with no frame time or input latency conclusions.

| ID and route | Observed | Design consequence |
| --- | --- | --- |
| 01 Level startup | LevelEditor tab, menus, main toolbar, Viewport tab and viewport tools precede the scene. Save and transforms already have icons. The scene starts near pixel 352 including the title bar. | Preserve recognizable actions. Review the cost of a single document tab before adding more strips. |
| 01 Outliner above Details | The tab repeats its title inside the panel. Rename, expand/collapse, search and two rule selectors precede the tree. Below the level root only three of 13 actors fit completely. Eye and type icons already exist. | P1. Return height to the tree. Keep the visibility column and count. |
| 02 DirectionalLight, 03 two actors including Graybox_Floor | Two Atmosphere labels read “Atmosphere Sun Li…”. Mixed values and reset affordances exist. Rotation stacks while location and scale remain horizontal in 03. | P1. Make labels unique at rest and keep edits stable through legitimate reflow. Mixed values are meaningful. |
| 08 Lit / Solid | The trigger looks like a mode label. Render Options shows shading, rasterization, culling, buffers, post processing and shadows before the visible area ends. | P1. Expose camera and display choices directly, separate tuning from mode selection. |
| 09 Tools, 10 Edit, 11 Window, 12 Window → Rendering Diagnostics | Commands overlap with footer routes. Diagnostics shares the Details well and shows capture actions above Overview, Scene and Render Graph. | Keep alternate command routes. Make captured versus live scope explicit and preserve the ability to return to Details. |
| 04 Content Drawer → Game/Materials/Metal, 20 list | Four tiles share “Metal053C…” despite different images. A tooltip reveals the name. List identifies Color, Metalness, NormalDX and Roughness. Dock in Layout consumes a row. Bytes are unformatted. | P1. Preserve suffixes in grid. Use list as a control for item identity. |
| 18 open Metal053C_1K-JPG_NormalDX | Fit, 1:1, channel, data and display are present. Mip spans most of a second row. Several Build Settings labels clip. Resource Status and Source Information repeat Copy on every row. | Reuse the property fix. Group preview controls and reduce repeated action text. |
| 36 Game/Models → GrayboxPawn → Open | Visible mesh, 12 triangles, 24 vertices. Statistics explicitly leave rendered LOD unchanged. Read-only appears in tab and inspector. Advanced groups start closed. | Preserve framing and the distinction between statistics and geometry. Consolidate duplicate read-only text. |
| 13 Edit → Editor Preferences, 15 Project → Maps | Appearance uses full-width combos and a full-width page reset. Maps has two paths, Revert and Apply. Footer explains both save policies on both pages. | Surface the policy of the current page near its actions. Prevent reset from looking like a third field. |
| 05 Console, 06 Activity | Console has level, filter, follow, copy and command entry. Rows share a large light background in this capture. Activity opened as an independent window with an empty session. | Check selection state before changing colors. Capture real progress and recovery before redesigning populated rows. |
| 26 Editor Tools → M_MetalRust | The separate immediate editor shows preview, parameters and node graph. | Legacy reference only. Hand off workflow continuity to M5. |

The session changed focus and dock state during navigation. Do not infer a docking defect, additive selection bug or activation failure from these frames. The mesh opened via Open. Repeat double-click, Enter and Open with controlled focus. No live evidence here for populated Activity, import failure, volume textures, dirty close, PIE, Windows or mixed DPI.

## UE implementation comparison

Compared local `UnrealEngine-5.8.4-release/Engine/Source` code. Paths below are relative to that root. UE was not launched. The targets below are Durin design choices, independent of UE pixel sizes.

| UE source and mechanism | Application in Durin |
| --- | --- |
| `Editor/SceneOutliner/Private/SSceneOutliner.cpp` constructs SFilterSearchBox, optional filter bar and status area separately. | In [MonaWorldOutliner](../../Engine/Source/Editor/LevelEditor/Private/Panels/MonaWorldOutliner.cpp), compose a compact search and options strip. Keep filter state in the hierarchy and drag rules in the drag controller. |
| `Editor/PropertyEditor/Private/SDetailSingleItemRow.cpp` uses FDetailColumnSizeData for shared resizing and UpdateResetToDefault for availability. `UserInterface/PropertyEditor/SPropertyEditorNumeric.h` binds undetermined text and slider callbacks to SNumericEntryBox. | [DetailColumns](../../Engine/Source/Editor/DurinEd/Private/PropertyEditor/DetailColumns.h) shares a split per view, stacks labelled rows below 280 units and retains editors and transaction callbacks during reflow. |
| `Editor/ContentBrowser/Private/AssetViewWidgets.cpp` sets wrap width on the inline name widget. SAssetView owns tile sizing. | [RetainedBrowser](../../Engine/Source/Editor/ContentBrowser/Private/Panels/RetainedBrowser.cpp) uses an ellipsis label and recycled rows. Budget name space in tile metrics and update the displayed label on rebind. |
| `Editor/LevelEditor/Private/LevelEditorToolBar.cpp` groups Play commands. `SLevelViewport.cpp` registers transform and snapping sections separately from camera, view modes, Show and settings. | [WorkspaceBars](../../Engine/Source/Editor/MainFrame/Private/Workspace/WorkspaceBars.cpp) keeps global commands. [Viewport options](../../Engine/Source/Editor/LevelEditor/Private/Viewport/MViewportRenderOptions.cpp) groups existing per-view commands by intent. Do not add unsupported modes or snapping. |
| `Developer/SettingsEditor/Private/Widgets/SSettingsEditor.cpp` creates a PropertyEditor details view. | [EditorSettingsWindow](../../Engine/Source/Editor/MainFrame/Private/Settings/EditorSettingsWindow.cpp) can reuse field layout and numeric input while retaining its own save callbacks and project permission checks. |
| `Developer/OutputLog/Private/SOutputLog.cpp` separates filter menus and message styling. `Runtime/Slate/Private/Widgets/Notifications/SNotificationList.cpp` tracks completion and expiration. | Keep Console filtering distinct from command input. [Activity History](../../Engine/Source/Editor/MainFrame/Private/Panels/MActivityHistory.cpp) should retain actionable history after transient feedback expires. |
| `Editor/StaticMeshEditor/Private/SStaticMeshEditorViewport.cpp` registers viewport toolbar sections. `Editor/TextureEditor/Private/TextureEditorToolkit.cpp` maps channel buttons to format capabilities. | Keep shared document actions in the toolkit and format-dependent preview choices in [TextureWorkspace](../../Engine/Source/Editor/TextureEditor/Private/Workspace/TextureWorkspace.cpp). Retain the mesh inspector's read-only scope. |

## Implementation Stages

### Stage 0: Establish matched captures and guardrails

- [x] Capture the baseline, identify the active host for each surface and compare implementation ownership with UE.
- [ ] Before editing each surface, reproduce its row above with recorded binary provenance, window size, dock splits, theme, scale, focus and selection. Keep a second capture at 1280 × 720 logical and a narrow inspector around 280 units. Use copied settings.
- [ ] Record whether Console's background follows selection and whether the mesh activation sequence depends on focus. Route confirmed command or data loss separately with a minimal repro. Exit for each surface when its comparison state can be repeated.

### Stage 1: Recover Outliner space

Depends on the Level baseline. Use this panel to validate shared controls before expanding their use.

- [x] Replace three permanent rows with one search strip containing inline clear and an options menu. Keep an accessible search label, clear command, IME composition and Escape behavior. Put expand/collapse and Show All in the menu. Keep selection count and expose bulk visibility on selection.
- [x] Expose attachment and detachment rules independently in the menu. Indicate the active rule during drag before drop. Preserve current defaults and all rule choices. Support rename from keyboard and context menu in the target row. Bind drafts to object identity and cancel safely on deletion or recycling.
- [x] Use existing [EditorStyle roles](../Editor/Design/MonaEditorStyle.md). Mona owns generic focus, hit testing and overflow. LevelEditor owns hierarchy commands. Keep disabled, hovered, selected without focus and keyboard-focused rows distinguishable.
- [x] Exit at the same split as 01 with at least five complete actor rows plus the root, unchanged row hit height, and no horizontal clipping of required actions. Verify search clear, rename cancel/commit, multi-selection, visibility, both drag rules, invalid drop and undo.

#### Stage 1 evidence

- Tested the Stage 1 diff over `aee36959d` on MacOS arm64 Debug, Metal, dark theme at 100%. The original Sandbox capture 01 and final `verified-full.jpg` show GrayboxStage15 at 3840 × 1920 captured pixels with a 76/24 horizontal split and 35% Outliner share of the side column. No selection. Six complete actors fit below the root at the unchanged 28-unit row height. Open Options, select DirectionalLight, press F2 and cancel with Escape to reproduce the other final captures. WaterEditor loaded and the editor exited normally.
- Local evidence under `Build/MonaReview/stage1/` includes `compare.html`, `OutlinerReview.zip`, `verified.log` and `final.xml`. The final LevelEditor library SHA-1 was `959ffb1f99aa281080b9cd46fbb8bbab0fe89399`. Separately rebuilt the original module for `old-full.jpg` and the 1280 × 720 tab comparison. The project copy skipped plugins due to a duplicate project descriptor. Its filter, selection and compact captures predate only the context-menu target correction and are layout evidence. The desktop dock folds below its 320-unit minimum. Tested 280 units directly in the mounted panel fixture.
- ViewportTests and EditorHierarchyTests passed with macOS desktop access. The sandboxed run stalled in GLFW initialization in a window test. Coverage includes both rule submenus, receiver feedback, invalid drops, undo, filtered visibility, selection, clicked versus primary rename, stale edits and recycling. The optional Windows CSV and large comparison captures were skipped. Desktop IME composition, Windows and mixed-display replay remain outside this receipt.
- Compared UE 5.8.4 SceneOutliner filter controls and `ActorFolderTreeItem.cpp` inline editing. Durin keeps one editor per panel, attached only to the active name cell. See [Outliner rename](../Editor/Architecture/LevelEditing/ViewportEditing.md#outliner-rename).

### Stage 2: Make Details readable across selections

Depends on 02–03 and the search behavior from Stage 1.

- [x] Add view-level column sizing to MDetailsViewBase and feed existing FDetailColumns. Reserve reset and unit space. Retain narrow stacking with readable labels. Use distinct concise captions for colliding labels after confirming reflected meanings. Preserve full names for search, keyboard help and tooltips.
- [x] Keep axis order, signs, units and mixed-value state during resize. Avoid reconstructing active widgets. Check the component selector, category expansion, search clearing and scroll position after a selection change.
- [x] Exit when the two atmosphere properties can be identified without hover at baseline width. Test below, at and above the stack boundary, a draft during resize, one undo per drag, cancelled edit, mixed selection and read-only values. Recheck texture and mesh consumers.
- [x] Align inline vectors and rotations with UE component transform rows. Keep one parent reset per group and retain an individual coordinate action.
- [x] Refine category bands, search, row spacing and context actions. Preserve direct Tab traversal into results and the live query while menus are open.
- [x] Share Mona search with the Outliner. Combine favorites, default comparison and advanced display in Details. Check persistence and multi-selection.
- [x] Edit Actor labels, navigate the component tree, lock the displayed selection and expose shared filter and category actions in View Options.
- [x] Add a searchable component picker, row context actions and validated drag reparenting. Verify attachment undo and redo.
- [x] Identify the root, group component classes, explain drag targets, copy and paste component snapshots, and promote a scene component with undo and redo.
- [x] Select multiple components and paste their editable subtrees with internal references and attachments restored in one transaction.
- [x] Share multi-selection gestures, sorted rows, parent drop targets and context menus with the Stage 1 Outliner. Verify domain commands, selection projection and focus restoration.
- [x] Reparent, duplicate and delete a component selection in one undo step per command. Preserve keyboard focus across the tree rebuild.
- [x] Rename components in place and route the component menu and keyboard through Mona commands. Check focus, text history, command rebinding and stale targets.
- [x] Start inline rename after Add, undo creation and the accepted first name together and preserve tree focus across same-Actor refreshes.
- [x] Retain per-Actor expansion and scroll position across rebuilds. Restore the component selection, primary and range anchor on history replay.
- [x] Resize the component area, scroll it independently, search component paths and share tree scroll anchors with the Outliner.
- [x] Persist the component pane preference, double-click to fit rows, share divider gestures and highlight search results.
- [x] Share tree search matching and highlight Actor and folder labels and types in the Outliner.

#### Stage 2 evidence

- Compared `9b5e8aeec` with the Stage 2 diff on macOS arm64 Debug, Metal, dark theme at 100%. DurinEd SHA-1 after the change was `685bce84358d1ece1cf8e8a972d340956cf07f23`. Launched Sandbox with copied settings. WaterEditor loaded. Both final sessions exited normally.
- In GrayboxStage15 at 3840 × 1920 captured pixels, keep the 76/24 split and 35% Outliner share. Select DirectionalLight in Outliner. Both cascade labels fit and the Atmosphere group shows Sun Light and Sun Light Index without hover. Drag the divider beside Cascade Distribution Exponent to move both groups together. UE 5.8.4 `SDetailsViewBase.cpp` and `SDetailSingleItemRow.cpp` informed [view ownership](../Editor/Architecture/PropertyEditing/PropertyDetailsViews.md#mona-view). The split lasts for the view lifetime.
- Ctrl-select Graybox_Floor with the light and narrow the side dock by 128 logical units. Mixed axes retain order and degree units. At 1280 × 720 the dock becomes tabs. Select the light in Outliner and switch to Details. This compact capture is post-change only. Inspect NormalDX build settings and resource status, then GrayboxPawn read-only bounds and material slots. A double-click left the mesh selected in the drawer and Enter opened it. Repeat under controlled focus in Stage 3.
- Local `Build/MonaReview/stage2/` contains `compare.html`, `DetailsReview.zip`, `after.log`, `compact.log` and `final.xml`. ViewportTests, EditorPropertyTests and AssetEditorFamilyTests passed with desktop access (338 passed, five skipped). Tests cover widths 279/280/281, split cancellation, draft retention, reset alignment, mixed values, history, selection, scroll reset, full-name filtering and Escape. Windows and mixed DPI remain unchecked.

#### Stage 2 transform follow-up

- Compared UE 5.8.4 `Editor/DetailCustomizations/Private/ComponentTransformDetails.cpp` with the same GrayboxStage15 selections on `cbe5a3306` and the follow-up diff. DurinEd SHA-1 was `8bd6463a23e7b7c5af12a2ce188cba94073dbd67` on macOS arm64 Debug, Metal, dark theme at 100%. The single-selection transform occupies three rows instead of six. Mixed values also fit in three rows at the original split. At the narrow split, rotation stacks to keep its units visible. Right-click Location Y and press Escape to inspect the single-axis action without editing.
- See [component editing](../Editor/Architecture/LevelEditing/LevelEditorDetails.md#retained-component-pilot). ViewportTests, EditorPropertyTests and AssetEditorFamilyTests passed with desktop access (339 passed, five skipped). Coverage includes write guards, axis-only reset, whole-vector undo and redo, multi-object scale and quaternion reset, and unchanged defaults. Local evidence in `Build/MonaReview/stage2/` includes `vectors.html`, `TransformReview.zip`, `vectors.log` and `vectors2.xml`.

#### Stage 2 category and menu follow-up

- Compared UE 5.8.4 `SDetailsView.cpp`, `SDetailCategoryTableRow.cpp`, `DetailsViewStyle.cpp` and `SDetailSingleItemRow.cpp` against the [Mona view](../Editor/Architecture/PropertyEditing/PropertyDetailsViews.md#mona-view). Compared `7fdd0c6ce` with the follow-up diff on macOS arm64 Debug, Metal, dark theme at 100%. Final DurinEd SHA-1 was `eaa51cdff6e37192fc139221d006c235854d3820`. The Sandbox review instance loaded WaterEditor and exited normally.
- Repeat the DirectionalLight, Ctrl-selected Graybox_Floor and narrow split captures above at 3840 × 1920. Right-click Location Y, Cascade Distribution Exponent and Transform. Collapse all eight categories, expand them, search for Atmosphere, open the Sun Light Index menu and dismiss with Escape. All three matches remain. Clear returns focus to search. NormalDX CPU Status offers only copy actions. The texture view is a separate consumer check.
- Local `Build/MonaReview/stage2/` contains `details.html`, `DetailsPolish.zip`, `details-live.log` and `details-final.xml`. ViewportTests, EditorPropertyTests and AssetEditorFamilyTests passed with desktop access (340 passed, five skipped). An injected clipboard exercised invalidated input, denied writes, successful numeric paste, undo, internal-name copy and read-only navigation. Windows and mixed DPI remain unchecked.

#### Stage 2 filters and shared search

- Compared UE 5.8.4 PropertyEditor files `SDetailsView.cpp`, `DetailItemNode.cpp` and `DetailCategoryBuilderImpl.cpp` and directional light metadata. Mona exposes three switches under search. See [Mona view](../Editor/Architecture/PropertyEditing/PropertyDetailsViews.md#mona-view) for filter semantics.
- Compared `240d76416` with this diff on macOS arm64 Debug, Metal, dark theme at 100%, 3840 × 1920. DurinEd SHA-1 was `ecc3ce7696b0beb515d24b8ce4368263d2396814`. The isolated Sandbox instance loaded WaterEditor and exited normally.
- Favorite DirectionalLight Location from Y, restart, then remove and re-add via the group label. Modified shows Location and Rotation. Adding Favorites leaves Location alone. With Advanced off, search Atmosphere to recover Sun Light Index. Search Light in the Outliner, press Escape, Ctrl-select Graybox_Floor and narrow the dock by 128 logical units. The switches, mixed axes and units fit.
- Local `Build/MonaReview/stage2/` contains `filters.html`, `DetailsFilters.zip`, `filters-live.log` and `filters3.xml`. ViewportTests, MonaViewportTests, EditorHierarchyTests, EditorPropertyTests and AssetEditorFamilyTests passed with desktop access (479 passed, five skipped). Windows and mixed DPI remain unchecked.

#### Stage 2 object header follow-up

- Compared UE 5.8.4 `SActorDetails.cpp`, `SDetailNameArea.cpp` and `SDetailsView.cpp` with the [Level Editor Details panel](../Editor/Architecture/LevelEditing/LevelEditorDetails.md). Compared `09ff8a8b7` with this diff on macOS arm64 Debug, Metal, dark theme at 100%, 3840 × 1920. LevelEditor SHA-1 was `f0712f2763da0f5acaca5f62e55d0c3714fe9f86` and DurinEd SHA-1 was `190a9c80adec41d973f2903cef1a0880ef12945d`.
- In Sandbox select DirectionalLight, rename to SunKey, undo and open View Options. Lock the Actor and extend selection to Graybox_Floor. Inspect the light component locally. Unlock to see both Actors and their common transform. The first capture showed a stretched options button. The final capture shows a compact button beside the search input.
- Local `Build/MonaReview/stage2/` contains `objects.html`, `DetailsObjects.zip`, `object-final.log` and `object5.xml`. ViewportTests, MonaViewportTests, EditorHierarchyTests, EditorPropertyTests and AssetEditorFamilyTests passed with desktop access (480 passed, five skipped). Native tests cover attachment depth, stale selection, rename history, locked inspection, menu state and numeric dragging at 160 units high. Windows and mixed DPI remain unchecked.

#### Stage 2 component tree follow-up

- Compared UE 5.8.4 `SSubobjectEditor.cpp` context actions and attachment validation with [component structure history](../Editor/Architecture/LevelEditing/LevelEditorDetails.md#component-structure-history). Compared `9118188d7` with the follow-up on macOS arm64 Debug, Metal, dark theme at 100%, 3840 × 1920. LevelEditor SHA-1 was `d5bf89d3ebccb1dea7b85ddbb3eeab399b209611` and DurinEd SHA-1 was `0fa460a14379e25590c9ec2b5d474a2b6509762e`.
- Sandbox was open. The after captures used the same GrayboxStage15 content in an isolated TreeReview project with no game module. Water was unavailable for that project. Select DirectionalLight, search camera under **+ Add**, add a camera and duplicate it from the context menu. Drag the copy onto the original. Undo restores siblings and redo restores nesting. Undo all three edits and close without saving.
- Local `Build/MonaReview/stage2/` contains `components.html`, `DetailsComponents.zip`, `parts-final.log` and `parts4.xml`. ViewportTests, MonaViewportTests, EditorHierarchyTests, EditorPropertyTests, AssetEditorFamilyTests and LevelMutationTests passed (569 passed, five skipped). The pointer test covers refused handoff, cycles, world position, detach, duplicate, delete and history. Windows, mixed DPI and plug-in component classes remain unchecked.

#### Stage 2 root and clipboard follow-up

- Compared UE 5.8.4 `SSubobjectEditor.cpp` drop choices, validation and clipboard actions against [Level Editor Details](../Editor/Architecture/LevelEditing/LevelEditorDetails.md). Compared `d444dba29` with this diff on macOS arm64 Debug, Metal, dark theme at 100%, 3840 × 1920. Final LevelEditor SHA-1 was `b41c66c2256b51015c9185434b745d1519e9b172` and DurinEd SHA-1 was `3fe76e62a5b46777932d5add882e23a65fb445f7`.
- In the isolated TreeReview copy, select DirectionalLight, search Lights by category, add Camera Component and copy and paste it via the menu or Ctrl+C and Ctrl+V. Drag CameraComponent_2 onto the light, choose Make Root, undo and redo. Both sessions exited normally. The final map matched the original Sandbox map byte for byte.
- Local `Build/MonaReview/stage2/` contains `roots.html`, `DetailsRoots.zip`, `roots-live.log`, `roots-final.log` and `root4.xml`. ViewportTests, MonaViewportTests, EditorHierarchyTests, EditorPropertyTests, AssetEditorFamilyTests and LevelMutationTests passed (571 passed, five skipped). Pointer tests inspect live feedback for attach, detach, cycle rejection and root choices. Other checks cover empty Actors, cross-Actor paste after source deletion and external attachment replay. Water was unavailable for TreeReview. Windows and mixed DPI remain unchecked.

#### Stage 2 component multi-selection and subtree paste

- Compared UE 5.8.4 `SSubobjectEditor` and `SSubobjectInstanceEditor` selection and clipboard behavior with [Level Editor Details](../Editor/Architecture/LevelEditing/LevelEditorDetails.md). Compared `8a3cca517` with this diff on macOS arm64 Debug, Metal, dark theme at 100%, 3840 × 1920. Final LevelEditor SHA-1 was `9deb772fb72f6ff9f3ae31042435b6f92c936de9` and DurinEd SHA-1 was `5250c5d9fa834def3a42cebf3cb207436a9536ea`.
- In TreeReview, add Camera → Box → Sphere to DirectionalLight. Shift-click Camera from Sphere, Ctrl-click Box to remove it, right-click Camera and copy both selections. Select Graybox_Floor's mesh root and press Ctrl+V. Three components appeared exactly once in the source hierarchy. Ctrl+Z removed all three and Ctrl+Y restored the hierarchy. The editor exited normally and the map matched Sandbox byte for byte. Water was unavailable in this isolated project. Windows and mixed DPI remain unchecked.
- Local `Build/MonaReview/stage2/` contains `multi.html`, `DetailsSubtrees.zip`, `multi-final.log`, `multi4.xml` and `multi5.xml`. WorldTests, CoreObjectTests, ViewportTests, MonaViewportTests, EditorHierarchyTests, EditorPropertyTests, AssetEditorFamilyTests and LevelMutationTests passed outside the macOS sandbox (1,161 passed, five skipped). The final mouse-down modifier fix reran ViewportTests, MonaViewportTests and WorldTests. Other tested inputs were unchanged. Tests cover cross-branch reference cycles, repeated paste, failed deserialization without ownership leaks, native release without modifiers and undo/redo.

#### Stage 2 shared tree controls

- Compared UE 5.8.4 Slate `STableRow` and `SListView` pointer capture, deferred selection and ranges with [Mona tree controls](../Runtime/Application/MonaWidgets.md#owner-controlled-selection). Retained independent Actor and component editing commands. Ctrl+Shift now adds the visible range in both trees, consistent with Mona keyboard navigation.
- Tested the diff over `471e7d9c3` on macOS arm64 Debug, Metal, dark theme, 100%, 1920 × 960 logical, 3840 × 1920 capture. Final SHA-1 values were `ea2389e23a3c0d5c280292a834fd7316398ed202` for LevelEditor and `ed3bf2739a6841b7d6f16ac496f3c9033c10e072` for Mona. After reconfiguring stale discovery inputs, built DurinEditor and MainFrame to refresh the running editor dependencies. MonaCoreBoundaryTests, MonaViewportTests, ViewportTests, EditorHierarchyTests and EditorPropertyTests passed with desktop access (532 passed, five skipped).
- In the TreeReview copy of GrayboxStage15, Shift-select DirectionalLight through Graybox_WallEast, Ctrl-toggle Graybox_Floor off and inspect the context menu. Drop both selected Actors onto the floor and undo. Add Camera → Box → Sphere under DirectionalLight. Repeat the range, toggle and menu checks, then drag Sphere onto Camera and undo. The editor exited normally and the map matched Sandbox byte for byte. Water was unavailable for the isolated project. Windows and mixed DPI remain unchecked.
- Local `Build/MonaReview/stage2/` contains `trees.html`, `MonaTreeView.zip`, `trees-final.log`, `trees-editor.log` and `trees3.xml`. The previous component review provides the matching pre-change captures.

#### Stage 2 batch component edits

- Compared UE 5.8.4 `SSubobjectInstanceEditor` and `USubobjectDataSubsystem` with [Details component commands](../Editor/Architecture/LevelEditing/LevelEditorDetails.md). Duplicate uses explicit selection and remaps internal references. Copy still includes descendants. Drag moves outermost branches. Durin retains its instance and root restrictions and detaches surviving children in world space on deletion.
- Compared the multi-select menu from `76fd72059` with the final diff on macOS arm64 Debug, Metal, dark theme at 100%, 3840 × 1920. Final SHA-1 values were `6f67523251f413e32e893c1bfd752664c9175c68` for LevelEditor and `e83af366fca6f13eeb150f47dbf538d585271992` for DurinEd. In TreeReview add Camera, Box and Sphere as siblings under DirectionalLight. Shift-select Box and Sphere, inspect the menu and drag both onto Camera. The first run lost tree focus after the drop. After the fix Ctrl+D immediately selected two copies. Delete removed both copies. Three successive undo steps restored both copies, removed them and restored the sibling hierarchy. Undo the three additions and exit. The map matched Sandbox byte for byte. The isolated project excludes Water. Windows and mixed DPI remain unchecked.
- Local `Build/MonaReview/stage2/` contains `batch.html`, `MonaComponentBatch.zip`, `batch-final.log`, `batch2.xml` and `batch3.xml`. ViewportTests, MonaViewportTests, EditorHierarchyTests, EditorPropertyTests, AssetEditorFamilyTests and LevelMutationTests passed with desktop access (576 passed, five skipped). The final focus fix reran both viewport targets with direct focus assertions. Tests include busy history rejection before construction, overlapping selection, mixed eligibility, attachment cycles, clipboard independence and replay.

#### Stage 2 inline component rename and command bindings

- Compared UE 5.8.4 `SSubobject_RowWidget` inline editing and `SSubobjectEditor` command mapping with [Details component commands](../Editor/Architecture/LevelEditing/LevelEditorDetails.md). The two Level Editor trees share a name entry. Components use the active chords and enabled state from Mona commands, scoped to the tree or the clicked row. As in the Outliner, focus transfer discards the draft.
- Compared `7dad0fdba` with this diff in TreeReview on macOS arm64 Debug, Metal, dark theme at 100%, 3840 × 1920. LevelEditor SHA-1 changed from `6f67523251f413e32e893c1bfd752664c9175c68` to `2879382d0ca90c3bb3f91ce6c2be3c031dcb6393`. Select DirectionalLight and its root. The old separate button and centered dialog gave way to an inline field with the root badge visible. Click the F2 hint in the context menu, cancel with Escape, press F2, type KeyLight and press Enter. Ctrl+Z restored the original name, Ctrl+Y restored KeyLight and Ctrl+Z reverted the change. The selection became inactive after undo, with workspace redo still available. Both sessions exited normally. The map matched Sandbox byte for byte. Water was unavailable in the isolated project. Windows and mixed DPI remain unchecked.
- Local `Build/MonaReview/stage2/` contains `inline.html`, `MonaInlineRename.zip`, `inline-before.log`, `inline-final.log` and `inline2.xml`. ViewportTests, MonaViewportTests, EditorHierarchyTests and EditorPropertyTests passed with desktop access (457 passed, five skipped). Coverage includes remapping Rename to F3, local text undo, workspace history, blocked commits, target replacement and menu activation.

#### Stage 2 component creation and first name

- Compared UE 5.8.4 `SSubobjectEditor` deferred rename and `SSubobject_RowWidget::OnNameTextCommit` with [component structure history](../Editor/Architecture/LevelEditing/LevelEditorDetails.md#component-structure-history). Durin closes Add before text entry. The initial name uses the creation record's live inverse when its identity and position still match. A separate intervening edit leaves the rename independent.
- Compared `edec7807c` and this diff in TreeReview on macOS arm64 Debug, Metal, dark theme at 100%, 3840 × 1920. Final SHA-1 values were `848332bcd9c3e701ad738bc412075671699e7552` for LevelEditor and `ed34238af12d248434aa9efef526c98aa49eb41e` for DurinEd. Add Camera under DirectionalLight, type KeyCamera and press Enter. Previously F2 and two undo steps were necessary. Now the name is selected automatically. Ctrl+Z removed the camera and Ctrl+Y restored its name and attachment. Keyboard focus stayed on Self. Two Down presses reached KeyCamera. Add Box under it and press Escape to keep the default name. Undo both additions. Both sessions exited normally and the map matched Sandbox byte for byte. Water was unavailable in the isolated project. Windows and mixed DPI remain unchecked.
- Local `Build/MonaReview/stage2/` contains `create.html`, `MonaComponentCreation.zip`, `create-before.log`, `create-final.log` and `create3.xml`. ViewportTests, MonaViewportTests, LevelMutationTests, EditorHostToolTests, EditorObjectTests, EditorHierarchyTests and EditorPropertyTests passed with desktop access (945 passed, five skipped). The host test now checks inline rename and Escape, with modal transition guards exercised by the game mode dialog.

#### Stage 2 component tree state

- Compared UE 5.8.4 `SSubobjectEditor::GetCollapsedNodes` and `RestoreSelectionState` with [Details](../Editor/Architecture/LevelEditing/LevelEditorDetails.md#retained-component-pilot). Mona uses exact object keys for branches, scroll anchors and selection. An unrelated Actor or a same-name replacement cannot inherit the snapshot.
- Compared `833c5eb6f` and this diff in TreeReview on macOS arm64 Debug, Metal, dark theme at 100%, 3840 × 1920, default dock splits. LevelEditor SHA-1 changed from `15d9d8f169db267a80ed0a3c953e7300d93b1795` to `018b3fc10db565e3fb9d4ca87a3dfcd828ba5b08`. Add Camera under DirectionalLight, Box under Camera and Sphere under the root. Collapse Camera and pick the root. Only the old tree reopened Camera. Expand Camera, select Sphere and press Ctrl+D four times. Clicking the second visible row used to move it to the bottom. It now stays in place. Shift+Up, Backspace and Ctrl+Z restored both selected rows at the original offset with tree focus. Previously Self stayed selected. Ctrl+Y returned to Self in both runs. Both editors exited normally and the map matched Sandbox byte for byte. Water was unavailable in the isolated project. Windows and mixed DPI remain unchecked.
- Local `Build/MonaReview/stage2/` contains `state.html`, `MonaTreeState.zip`, `state-before.log`, `state-final.log` and `state4.xml`. ViewportTests, MonaViewportTests, EditorHostToolTests, EditorHierarchyTests, EditorPropertyTests and LevelMutationTests passed with desktop access (640 passed). Coverage includes half-visible rows, hierarchy edits above the viewport, switching Actors, locked inspection, multi-selection and Shift after undo.

#### Stage 2 component tree layout and search

- Compared UE 5.8.4 `SActorDetails` vertical splitter and `SSubobjectEditor::OnFilterTextChanged` with [Level Editor Details](../Editor/Architecture/LevelEditing/LevelEditorDetails.md#retained-component-pilot). Mona keeps automatic sizing until the first drag. Search expands matching paths and leaves the current inspection intact. Details and Outliner share [tree scroll anchors](../Runtime/Application/MonaWidgets.md#tree-views).
- Reused the `4457112c7` captures above and repeated the Camera, Box and Sphere setup in TreeReview on macOS arm64 Debug, Metal, dark theme at 100%, 3840 × 1920 with default dock splits. LevelEditor SHA-1 was `b9aa0a575bd5b52418653453a08af42dc0a614db` and MonaCore was `adb0dba3337825376cfdac89265c2129473d377c`. Duplicate Sphere four times, drag the thumb to the top, increase the tree from five rows to seven, collapse Camera and search for box. The matching path opened and boxz showed an empty result. Clear restored the collapsed branch. Shift+Down kept the new height and showed the count beside search. Shrink to three rows and press End to reveal the last row. The first run accepted typed text. The final automation run used paste after simulated letter keys produced no text. Undo all seven edits. The editor exited normally and the map matched Sandbox byte for byte. Water was unavailable in the isolated project. Windows and mixed DPI remain unchecked.
- Local `Build/MonaReview/stage2/` contains `resize.html`, `MonaComponentTree.zip`, `size-check.log`, `size4.xml`, `size-browser.xml` and `size-browser.csv`. MonaCoreBoundaryTests, ViewportTests, MonaViewportTests, EditorHostToolTests, EditorHierarchyTests, EditorPropertyTests and ContentBrowserWorkflowTests passed (743 tests plus the separately enabled browser qualification). Coverage includes sorted insertion above a partially visible Outliner row, filtered command targets, search tab order, resizing, Escape and scroll bar paging.

#### Stage 2 component layout preferences and matches

- Compared UE 5.8.4 `SActorDetails`, `SSplitter` and `SSubobjectEditor`. The shared [Mona handle](../Runtime/Application/MonaWidgets.md) delegates double-click sizing to the owner. Details returns to fitting one to five rows. The workspace saves the manual fraction separately from the automatic flag.
- Reused the `4b0d610db` TreeReview baseline above on macOS arm64 Debug with Metal. Drag from two to seven rows (230 screen pixels), select DirectionalLight and restart. The divider stayed at y=1325 with a saved ratio of 0.323391. Double-click returned it to y=1095 and automatic sizing survived restart. LevelEditor SHA-1 was `9272e18032c67752487ec7a780d33f2438e73d70`. Mona changed from `cae8e766fdfe1b39c0e942d9844142684a224d3f` to `9393d8e5a04fd5a33a909b7d8bfca756f71bde68` for a darker highlight. Repeat the Camera, Box and Sphere setup above. Paste box and append a space and component. The mark moved from the name to the type on the same row. Undo all seven edits and double-click the divider. The editor exited normally and the map matched Sandbox byte for byte.
- Local `Build/MonaReview/stage2/` contains `preferences.html`, `MonaPreferences.zip`, `pref-reopen.log` and `pref5.xml`. ViewportTests, MonaViewportTests, EditorHostToolTests, EditorShellTests, EditorPropertyTests, ContentBrowserWorkflowTests and AssetEditorFamilyTests passed 743 cases including browser qualification. One mixed-DPI case required a second display. Windows remains unchecked.

#### Stage 2 shared tree search

- Compared UE 5.8.4 SceneOutliner `ActorTreeItem`, `ActorFolderTreeItem` and `SceneOutlinerActorInfoColumn` filter highlights. [Outliner](../Editor/Architecture/LevelEditing/ViewportEditing.md) and Details share [Mona tree matching](../Runtime/Application/MonaWidgets.md) while each view owns its query and hierarchy.
- Captured `d153bc64e` and the updated TreeReview editor on macOS arm64 Debug with Metal at 3840 × 1920. LevelEditor SHA-1 changed from `9272e18032c67752487ec7a780d33f2438e73d70` to `e5f22197ebcae97e86386ddd6aee2909124b259e` and Mona from `9393d8e5a04fd5a33a909b7d8bfca756f71bde68` to `35decdaaf20e445749d1283e09c29dee3ff7d615`. Search wall and mesh to compare name and type hits. Search directional and append a space and light. Only the type remained marked. Select DirectionalLight and repeat the latter query in Details. Clearing Outliner kept selection and component highlights. Both sessions exited normally and the map matched Sandbox byte for byte.
- Local `Build/MonaReview/stage2/` contains `outliner.html`, `OutlinerSearch.zip`, `actor-before.log`, `actor-after.log` and `actor1.xml`. ViewportTests, MonaViewportTests, EditorHierarchyTests and MonaCoreBoundaryTests passed 503 cases. Windows and mixed DPI remain unchecked.

### Stage 3: Distinguish assets in grid and list

Depends on 04 and 20. Reuse the compact strip from Stage 1 where applicable.

- [ ] Move Dock in Layout into the drawer header. Bound the filter field and preserve search, breadcrumb, import, view switch and overflow at narrow width.
- [ ] Allow two stable lines for tile names with suffix-preserving truncation when necessary. Keep the full searchable and editable value intact. Use a readable size unit in list, retain exact bytes on demand and sort numerically.
- [ ] Exit when all four Metal textures can be distinguished by text alone at the captured zoom. Check selection and scroll anchors across grid/list, zoom, sort, rename, filtering, drawer/dock and a recycled row. Confirm Open, double-click and Enter resolve the same asset once. Escape returns focus to the invoking view.

### Stage 4: Separate scene tools from rendering diagnostics

Depends on 01, 08–12 and Stage 1 overflow behavior.

- [ ] Keep Save, Undo/Redo and Play grouped. Prioritize Stop while playing. Prototype removing redundant single-tab space only where document dragging, restore and dirty state remain reachable. Compare scene height with 01 before adopting it.
- [ ] Give Lit / Solid an explicit menu indicator. Provide direct mode, show/overlay and camera menus. Group post processing, shadows and clouds under rendering quality. Keep transforms and Frame visible. Route overflow through the same command and enabled-state bindings.
- [ ] Keep capture controls and frame identity beside diagnostic results. Verify switching Overview, Scene and Render Graph, docking, floating and returning to Details. Changing active viewport must dismiss or retarget stale menus safely.
- [ ] Exit with mode and camera choices reachable without scrolling through quality controls, no loss of scene height at baseline and no hidden essential action at compact width. Replay popup dismissal, keyboard traversal, PIE and disabled commands.

### Stage 5: Align settings and asset inspectors

Depends on Stage 2. Complete one consumer before moving to the next.

- [ ] Use common labelled rows for settings toggles, choices and numbers. Replace parallel numeric parsing only after matching range, integer and invalid-draft behavior. Keep immediate preferences separate from Maps Apply/Revert. Place reset in a page action area.
- [ ] Compact texture Mip and Checkerboard controls, preserving channel, source, build and retry states. Present Copy on row focus, hover or context menu with keyboard access. Retain full-value copying. Keep mesh read-only identity visible once and statistics explicit.
- [ ] Exit with 13, 15, 18 and 36 matched. Verify map revert and rejected paths on a disposable project, 2D and volume controls, failed rebuild recovery, two documents with equal short names, mesh camera framing and LOD statistics without geometry changes.

### Stage 6: Verify feedback and integrated workflows

Depends on the affected stages above. Keep evidence separate for each platform.

- [ ] Compare selected and unselected console rows. Distinguish timestamp, severity, category and message using text as well as color. Preserve Follow, filtering, copy and command history. Give empty Activity a short explanation. Capture running, failed, cancelled and completed tasks before changing progress and action placement.
- [ ] Rehearse select actor → edit → undo → find texture → open → return → open mesh → inspect diagnostics. Include failed import, picker cancel and dirty-close veto in a disposable fixture. Confirm feedback remains reachable with Editor Tools hidden and no duplicate command executes.
- [ ] Follow the [build](../Agents/BuildAndRun.md) and [test](../Agents/Testing.md) workflows. Select owning widget, panel and consumer tests per diff. Pair layout assertions with native captures for hit targets, text clipping and real preview pixels. Repeat affected cases on macOS and Windows, light/dark, 100% and 150% where supported, long mixed-script names and display transitions. Record exceptions explicitly.
- [ ] Exit with before/after IDs, revision, fixture, test receipts and unresolved gates recorded here. Publish durable roles and interaction contracts in their owning documents. Pass verified patterns to M5 and leave retirement decisions with the roadmap.

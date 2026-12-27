# Mona Editor UI Refinement Plan

Summary: Recover working space in Level, make property and asset names distinguishable, and align editor controls using a macOS screenshot baseline and UE 5.8.4 implementation comparisons.

Last reviewed: 2026-12-28

Status: Active
Completed:

## Current Status

Stage 1 passed on macOS. The same dock now shows six complete actor rows plus the level root, up from three. Stage 2 is next. Continue Stage 0 checks for each new surface and leave Console and browser focus probes open. See [Outliner evidence](#stage-1-evidence).

The [migration roadmap](../Roadmaps/MonaRetainedEditorUI.md#panel-adoption-and-retirement) records Level retirement and M4 adoption. [UX Polish](MonaEditorUXPolish.md#implementation-stages) owns its outstanding native replay, host lifecycle and rendering checks. Reuse matching evidence and report new failures there. This review closes none of those checks. Follow the [feature freeze](../Roadmaps/MonaRetainedEditorUI.md#feature-freeze) for shared and unretired surfaces. Keep existing commands and editing semantics. M5 owns the material graph and instance migration. This plan supplies reusable presentation patterns without making every polish item an M5 prerequisite.

## Goal

Make common tasks possible at the existing window size with less scanning and fewer trips to tooltips. Preserve the current icon set, document model, command lists, transaction boundaries, retained widget identity and virtualization. Use UE to compare how responsibilities are divided. Keep Durin terminology, capabilities and artwork.

## Desktop evidence and reproduction

On 2026-12-28 the checkout was at `0d7cac84a` with a clean tracked tree. Used existing MacOS arm64 Debug DurinEditor binaries, Metal, Sandbox and GrayboxStage15. No fresh build or embedded revision check. The normal launcher reached Ready. For macOS window access, followed the [Mac fixture approach](MonaMacOSWorkspace.md#stage-0-fixture) with a copy of the executable, linked libraries and a private copy of launch settings in DurinReview.app. The project stayed in place. The review process exited with code 0.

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
| `Editor/PropertyEditor/Private/SDetailSingleItemRow.cpp` uses FDetailColumnSizeData for shared resizing and UpdateResetToDefault for availability. `UserInterface/PropertyEditor/SPropertyEditorNumeric.h` binds undetermined text and slider callbacks to SNumericEntryBox. | [DetailColumns](../../Engine/Source/Editor/DurinEd/Private/PropertyEditor/DetailColumns.h) currently uses 1:2 fills and stacks labelled rows below 280 units. Share width preferences per view while preserving in-place arrangement and transaction callbacks. |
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

- [ ] Add view-level column sizing to MDetailsViewBase and feed existing FDetailColumns. Reserve reset and unit space. Retain narrow stacking with readable labels. Use distinct concise captions for colliding labels after confirming reflected meanings. Preserve full names for search, keyboard help and tooltips.
- [ ] Keep axis order, signs, units and mixed-value state during resize. Avoid reconstructing active widgets. Check the component selector, category expansion, search clearing and scroll position after a selection change.
- [ ] Exit when the two atmosphere properties can be identified without hover at baseline width. Test below, at and above the stack boundary, a draft during resize, one undo per drag, cancelled edit, mixed selection and read-only values. Recheck texture and mesh consumers.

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

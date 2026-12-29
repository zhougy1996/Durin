# Mona Content Browser Presentation Plan

Summary: Improve asset identification and space use in the retained drawer and dock by adopting existing Mona controls and extending text fitting where necessary.

Last reviewed: 2026-12-29

Status: Archived
Completed: 2026-12-28

## Current Status

Browser presentation accepted on 2026-12-28. The agreed final gate covers retained browser behavior and platform text fitting. The remaining real-window checks moved to [Mona Editor UX Polish Stage 4](../../MonaEditorUXPolish.md#stage-4-unify-editor-appearance-and-window-behavior) to keep native input and window lifecycle verification with MainFrame and avoid additional editor launches. These checks are still open there. Windows startup reached the Level workspace and exited normally. No Windows drawer or dock capture is claimed.

Stage 5 on Windows x64 MSVC Debug (base `085966766`, preset `Win64-Debug-DurinEditor`, plus the tests in this change)

- Ran `.\DevTool.bat test MonaViewportTests ContentBrowserWorkflowTests EditorShellTests`. EditorShellTests passed. The existing middle-fit assertion failed at all four scales with a fixed 48-unit allocation. It now allocates the measured width of the reference run and still compares pixels. Reran `.\DevTool.bat test MonaViewportTests` successfully. [MiddleEllipsisFitsWholeClustersAndDistinguishesAssetTails](../../../../Engine/Tests/Native/EngineTests/Private/Viewport/MonaEllipsisTests.cpp) compares DirectWrite masks against independently enumerated whole-cluster cuts for mixed CJK and combining marks at widths 1–130, surface scales 1/1.25/1.5/2 and font sizes 14/17.5. All four Metal names produced distinct masks at 88 units.
- Reran `.\DevTool.bat test ContentBrowserWorkflowTests` after adding the appearance matrix and converting logical hit probes to pixels. All 80 grid combinations passed across the five sizes, four surface scales, Dark/Light and 100%/125% UI. The test checks a visible row, restored preview size and selection through live changes and remounts. Two retained roots handled Ctrl+wheel once when unlocked and preserved size when locked. The suite also exercises activation, list transfers, drag, search, import and permission withdrawal in fixtures. No project assets were edited.
- CTest receipts under `Build/.agent-state/logs/` are `20261228-112255-565993-5636-ctest.log` (EditorShellTests only for acceptance), `20261228-112552-024755-29760-ctest.log` (MonaViewportTests) and `20261228-113010-932259-9008-ctest.log` (ContentBrowserWorkflowTests). Later test-only changes did not affect EditorShellTests. The macOS measurements below describe their recorded revisions. No new timing claim or macOS run is made.

Historical macOS arm64 Debug evidence follows. Stage 0 was recorded at `9179a0e74` (code `0d7cac84a`).

- Desktop captures in the review session show a 3840 × 1920 backing image for a 1920 × 960 Level workspace, Dark at 100%, Name ascending, saved tree ratio 0.24, unlocked 88-unit previews. The browser body below its chrome was about 1920 × 328 docked and 1920 × 386 in the drawer. Window > Content Browser and Tools > Content Drawer focused search. Game showed six folders, Models showed GrayboxPawn, StaticMesh and 1949 bytes, and four distinct maps in Materials / Metal showed the same `Metal053C...` prefix. Moving focus from M_MetalRust to search left both the inactive selection and Metal directory visible.
- MainFrame follow-up: bottom-button activation and drawer persistence during automated focus transfers were intermittent. One input sequence also lost the dock before Escape could be verified. MainFrame owns native activation follow-up. The shared retained harness checks editable focus, unchanged Escape bubbling, remount, selection and locked preference. Native locked-wheel replay in both hosts remains a verification item. Do not change global shortcuts or Level docking here.
- Temporary offscreen probe and reports under `Build/MonaContentBrowserPresentation/9179a0e74` with source in the parent folder. ContentBrowserWorkflowTests passed the probe and three focused cases. Used a deep mount with directory entries lacking file size, 256 invalid PNGs with a common mixed Chinese and combining-character prefix, asynchronous pending/failure, scrolling and empty text/type queries. No permanent benchmark target. Root.Pick used pixel coordinates at all four scales. The two strips used 56 logical units, footer 26. At 800 × 160 the grid realized two rows including overscan. At 800 × 420 it realized three. The regular 1920-wide grid started at 464.6, filter measured 587.7 and 13 columns fit.
- At 1920 × 328 and 1×, average panel plus root update over 20 iterations was 812 µs idle after warmup, 3275 µs scrolling and 1497 µs resizing. End-of-phase live thumbnail demand was 91/78/91 identities including prefetch, counted via pending plus failed references. This measures demand, not backend decode calls. Diagnostic timings vary with asynchronous work. Use the same temporary probe for comparison.
- Mona text fitting should reuse the existing UTF-8 caret stops. macOS maps Core Foundation composed-character ranges and Windows advances by DirectWrite HitTestTextPosition hit length. Verify cross-platform suffix fitting in Stage 2.

Stage 1 results on the same setup (base `1d2ce3c06`, Engine diff SHA-256 prefix `b0a39ba8a989`)

- The menu route verified search focus, no-match text and Escape restoration in both hosts. Selecting M_MetalRust, focusing search and docking the drawer kept Metal and the inactive asset selection visible. Redirectors alone produced no matches. The locked dock disabled zoom controls. The shared presenter probe exercised locked Ctrl+wheel. Native modified-wheel events in each host remain for MainFrame replay. Windows text boundaries were checked in source only.
- The temporary probe under ignored `Build/MonaContentBrowserPresentation` measured a 148-unit Filter across all 20 size and scale combinations. Grid x at 560, 800, 1200 and 1920 was approximately 117, 164, 244 and 244. The 1920 × 328 grid now fits 15 columns. The 800 × 160 case still realizes two rows. A separate 360-unit check reached the first parent via keyboard. Splitter checks covered cancellation, a small manual ratio, explicit 0.24 and return to automatic sizing.
- At 1920 × 328 and 1×, the same diagnostic measured 790 µs idle, 3509 µs scrolling and 1350 µs resizing with 91/90/91 live thumbnail identities. More columns were visible during scroll. Repeat under controlled load before drawing performance conclusions.
- Passed `./DevTool build all` and `./DevTool test ContentBrowserWorkflowTests EditorShellTests MonaViewportTests EditorPropertyTests ViewportTests` with desktop services available. Local reports and metrics are in `stage1` under the probe directory. Common Metal map prefixes remain indistinguishable pending Stage 2.

Stage 2 results on macOS arm64 Debug (base `f32c35919`, Engine diff SHA-256 prefix `14a0105e9762`)

- In the same 88-unit Metal grid at 100%, both drawer and dock showed `Metal0…Color`, `M…Metalness`, `M…NormalDX` and `…Roughness`. Right from NormalDX selected Roughness and the footer displayed `Metal053C_1K-JPG_Roughness`. Both hosts retained selection through docking. The first proportional fit had removed initial letters of long suffixes, so the browser now requests the last underscore-delimited segment.
- Live Dark and Light changes preserved the selected map and folder. At 125% in both themes the first build put text against the preview edge. The final dark replay at 125% confirmed separation after using the arranged caption to limit preview height. At larger fonts the four tails remain distinct at default zoom, but very narrow cards can share the same ending (Metalness and Roughness at 125% with 50–58 inner units). Use the full card hint or single-selection summary.
- Temporary Core Text mask comparisons swept widths 1–130 at four surface scales and 100% and 125% UI with CJK and combining marks. Output matched intact cluster cuts and stayed within bounds. Metal comparisons checked distinct runs at sampled widths of at least 50 times UI scale. The probe remains under ignored `Build/MonaContentBrowserPresentation/stage2`. No Windows environment was available for DirectWrite or native host replay. Keep both in Stage 5.
- Passed the Stage 1 five-target command plus MonaCoreBoundaryTests after removing the local probe. Repeated ContentBrowserWorkflowTests and EditorShellTests after the final caption spacing change, then passed `./DevTool build all`. Reports are in `stage2/final.xml` and `stage2/spacing.xml`.

Stage 3 results on macOS arm64 Debug (base `da71cbc45`, Engine diff SHA-256 prefix `39ccd4e5cf26`)

- In the Dark 100% Sandbox dock, Metal showed Material and Texture2D beneath the names. Game showed folder names without a duplicate type. The first pass had weak type contrast on blue. The final build uses Status on selection. Clicking the NormalDX type selected its card and Shift+Right extended to Roughness. The drawer retained both inactive selections while search held focus. Docking and clicking the caption restored the single-item summary.
- The temporary matrix under ignored `Build/MonaContentBrowserPresentation/stage3` covered 256 and 1,024 entries across five sizes and four surface scales. At 1× the 800 × 160 surface kept three columns and a full 56-unit compact row. At 800 × 420, 88-unit previews returned with six columns versus five at baseline. Regular rows grew from 126 to 155 units. At 1920 × 328 the initial grid realized 15 columns by two rows versus 13 by three at baseline, including partial rows. Both directories realized 30 initial slots with 60 live thumbnail identities including prefetch. Scroll averages were 3856 and 3216 µs respectively over 20 updates. These asynchronous diagnostics do not establish a speedup.
- Recycled card hints tracked item keys after scrolling and resizing. An unchanged hidden-file setting previously republished the order on zoom and lost the scroll anchor. The regression now covers an offscreen selection, zoom, column changes and keyboard movement through a partial row. The retained workflow suite also checks caption double-click, group drag cancellation and revoked image references.
- After removing the temporary probe, `./DevTool test ContentBrowserWorkflowTests EditorShellTests` and `./DevTool build DurinEditor` passed. See local `stage3/final.xml` and `stage3/build.log`. Desktop replay of this stage used macOS Dark 100%. Windows and the remaining theme and scale matrix stay open for Stage 5.

Stage 4 results on macOS arm64 Debug (base `aa9bd0de8`, Engine diff SHA-256 prefix `e2380bd9042f`)

- In the Dark 100% Sandbox dock, Models showed GrayboxPawn with a mesh icon, Static Mesh and 1.90 KiB. The first desktop pass exposed a centered Name heading far from its cells. The final header aligns labels with their columns and keeps the six-unit grip behind a one-unit idle divider. Trailing manual columns resize from the left so the pointer follows the moving edge.
- In Metal, Size ascending placed 2.82 KiB first and 2.37 MiB last. Return reversed the order. NormalDX stayed selected through sorting, drawer transfer, docking and switching to grid and back. The active header alone showed the direction.
- The local 128-file probe covered seven sizes at four scales. At widths 360, 480 and 560 the list exposed one, two and three columns respectively. A hidden Size sort was visible in the footer and keyboard selection switched back to Name. Checked capture rollback, pinned alignment on scroll, scrollbar removal, zero bytes and raw numeric order. The workflow fixture covers unknown size, manual width retention and column restoration. Local artifacts are under ignored `Build/MonaContentBrowserPresentation/stage4`.
- Passed `./DevTool build DurinEditor` and `./DevTool test ContentBrowserWorkflowTests EditorShellTests MonaViewportTests ViewportTests StaticMeshThumbnailTests` without the probe. See `stage4/build.log`, `stage4/final.xml` and `stage4/metrics.txt`. Windows and the remaining appearance matrix are open for Stage 5.

Stage 5 on macOS arm64 Debug (base `a6f62003f`, Engine source diff SHA-256 prefix `3599eb1d0e77`)

- The final layout supersedes the Stage 3 measurements. Regular rows measure 147 units at 100% and 157 at 125%. Folder-only and mixed directories now share square previews and a name baseline. The preview-to-name slot gap is six units after desktop review. The thumbnail key changed to regenerate the complete material silhouette. See the [grid contract](../../../Editor/Architecture/Assets/ContentBrowser.md#thumbnail-requests-and-refresh).
- Local evidence lives in `Build/MonaContentBrowserPresentation/a6f62003f/`. The temporary `ContentBrowserWorkflowTests` selection `*PresentationProbe:*LocalTableProbe:*LocalBrowserClusterSweep` passed all three cases (`themed.xml`, `themed-ctest.log`). Grid checks used the five matrix sizes, four surface scales, both themes and both UI scales for 256 and 1,024 entries. They checked the icon tint against the live label role, visible item hints after recycling, caption hits, layout transitions, locked Ctrl+wheel, filtering, navigation overflow and manual splitter rollback. The list replay used 128 entries, seven sizes and four surface scales at Dark 100% (`themed-table.txt`). The Core Text sweep repeated the Stage 2 width and cluster checks.
- `themed256.txt` and `themed1024.txt` separate first publication after fixture capture (800 × 420, 6,969 and 4,446 µs, 144 visits each) from settled updates. These are not cold process starts. The first pass included asynchronous completions after resetting scroll. After five quiet updates without pending work, all 160 combinations had zero paint visits during 20 idle updates. At 1920 × 328, Dark 100%, 1×, idle/scroll/resize means in µs were 521/3367/1556 and 526/3398/1556. Both counts had 30/45/45 realized slots, 0/4712/5180 total paint visits and 60/90/105 live thumbnail identities including prefetch. The latter measures demand, not backend decode calls. Work tracked the viewport. Width changes reuse measured clusters and reshape the fitted run when necessary. These diagnostics do not establish a speedup.
- At `a6f62003f`, matched desktop views showed six Game folders, Models with GrayboxPawn at 1.90 KiB and four distinguishable Metal tails. History returned to Metal. Escape from the NormalDX context menu followed by Right moved to Roughness. Clearing a no-match search restored the results. NormalDX and its directory survived dock close, drawer reopen and docking with search focus. `native.csv` captured 23,184 rows using the former pass counters, with zero live surface buffers at shutdown. Light revealed pale fixed tints in the tree, breadcrumb and search glyphs. The final change binds these and list icons to the Label foreground. Earlier navigation evidence applies to unchanged input and selection code.
- Removed temporary test includes and ran `./DevTool test ContentBrowserWorkflowTests EditorShellTests MonaCoreBoundaryTests MonaViewportTests ViewportTests MaterialThumbnailTests StaticMeshThumbnailTests` and `./DevTool build DurinEditor` (`verified.xml`, `verified.log`, `rebuild.log`). Seven targets passed, none skipped. Workflow fixtures cover activation count, group drag, keyboard search, remount, import routing and permission withdrawal in disposable mounts. No project assets were written.
- Matched desktop captures in the review session (`desktop.log`, 1920 × 960 Sandbox, automatic tree, 88-unit grid) cover Light and Dark at 100% and 125% in both drawer and dock. Search, tree folders and breadcrumb arrows stayed visible. NormalDX survived live theme and scale changes and grid/list transfers. The 125% grid elided more of the prefixes but retained distinct map endings. The 100% list showed all four full names. Keyboard selection of Redirectors showed No matching items. Clear restored five items with search focus. Returned to Dark 100% docked at Metal.
- Open at the macOS review: Windows desktop and DirectWrite matrix and native modified-wheel input in both hosts. One automated macOS click on Redirectors dismissed the popup with All still displayed. Keyboard Down and Return worked. Both pointer retries passed, including the same coordinates and default press duration. Track recurrence in MainFrame without assigning a cause. Native import and destructive operations were not exercised on project content.

Coordinate with [Mona Editor UX Polish Stage 4](../../MonaEditorUXPolish.md#stage-4-unify-editor-appearance-and-window-behavior). That plan owns cross-workspace appearance, native input, popup and lifecycle replay. This plan owns the browser layout and readability changes. Share matched evidence where inputs agree. Leave unrelated acceptance checks open.

## Goal

A user can distinguish related maps without opening them, locate the current folder after focus moves and reach the same commands in a shallow drawer and wide dock. Keep the existing dark and light themes, keyboard routes, stable item identity and bounded thumbnail work.

### Capability audit and ownership

| Area | Available today | Gap and owner |
| --- | --- | --- |
| Layout | [MonaCore](../../../../Engine/Source/Runtime/MonaCore/Public/Widgets/MWidget.h) has Auto, Stretch, StretchContent, limits, slot padding and MSizeBox. Mona adds MSplitter and [overflow](../../../../Engine/Source/Runtime/Mona/Public/Widgets/MClippingHorizontalBox.h). | [RetainedBrowser](../../../../Engine/Source/Editor/ContentBrowser/Private/Panels/RetainedBrowser.cpp) gives search and filter 2:1 fill. ContentBrowser should constrain short controls and decide what moves to overflow. |
| Theme and typography | [EditorStyle](../../../Editor/Design/MonaEditorStyle.md) publishes typed styles, spacing, text roles, selection, focus and artwork. MainFrame selects the theme. | [Grid paint](../../../../Engine/Source/Editor/ContentBrowser/Private/Panels/RetainedBrowserGrid.cpp) borrows MenuBar for the preview and embeds icon and status colors. EditorStyle owns reusable brushes and artwork. ContentBrowser chooses their meaning. |
| Text | [Common controls](../../../Runtime/Application/MonaWidgets.md#common-controls) support editable drafts, wrapped text and single-line end ellipsis. [Tooltips](../../../Runtime/Application/MonaWidgets.md#tooltips) support custom content. | End trimming removes distinguishing suffixes. Mona should support opt-in middle ellipsis at measured text boundaries. ContentBrowser decides which labels use it and supplies the full name. |
| Commands | MEditableText, MComboBox, MMenuAnchor, editor strips and checked tools cover search, filters, menus and mode choice. | Search is assembled locally and the view tools compete visually with Import. Compose these controls first. No dedicated search box, slider or segmented control is required for this pass. |
| Navigation and grid | [Keyed virtual lists and trees](../../../Runtime/Application/MonaWidgets.md#virtual-list-identity-and-data-sources) support recycling, owner selection, keyboard input and drag. [Browser grid](../../../../Engine/Source/Editor/ContentBrowser/Private/Panels/RetainedBrowserGrid.h) groups cards into virtual rows with 40/24-unit shallow layouts. | A row occupies the full tree width. Regular cards have one caption and no type line. Keep browser-specific geometry and item navigation local. Defer a general TileView until another consumer needs it. |
| Details list | [MHeaderRow and MMultiColumnTableRow](../../../Runtime/Application/MonaWidgets.md#header-and-multi-column-rows) already support manual grips, visibility, sorting and shared column snapshots. | Header buttons and cells repeat 3:2:1 weights. ContentBrowser should replace both with one column definition and format display values locally. |

Preserve the [single panel controller and host transfer](../../../Editor/Architecture/Assets/ContentBrowser.md#panel-and-presenter-lifetime), [provider operations](../../../Editor/Architecture/Assets/ContentBrowser.md#operations) and [thumbnail lifetime](../../../Editor/Architecture/Assets/ContentBrowser.md#thumbnail-requests-and-refresh). Keep resource types, package paths, commands and preferences out of Mona. Leave the ImGui presentation, discovery, preview generation, global docking, favorites, recursive search and animation outside this change. Check the fallback whenever shared settings or behavior change.

## Implementation Stages

### Stage 0: Establish reproducible browser baselines

Dependency: current workspace. Outcome: a repeatable comparison and a list of failures that predate this work.

- [x] Capture the dock through Window > Content Browser and the drawer after closing the dock. Record host bounds excluding tab chrome, theme, UI scale, display scale, focus, saved tree ratio, preview size and sort state. Record any unrelated change to Level docking separately.
- [x] Capture Game root folders, Models in list mode and Materials / Metal in grid mode. Add isolated fixtures for long common prefixes, mixed CJK and combining characters, a deep path, no results, missing size, pending and failed previews, and enough items to recycle rows. Avoid edits to Sandbox content.
- [x] Reproduce the size matrix below. Measure toolbar heights, tree and filter widths, visible rows, actual text fit and hit targets. Record idle, scrolling, resizing and thumbnail request counts with warm caches.
- [x] Check the existing search draft, Escape, locked zoom, selection and focus behavior in both hosts. Confirm which text boundaries the macOS and Windows backends provide before selecting a middle-fit implementation.

Exit when matched inputs and artifacts are recorded and any host or text-backend blockers have a named owner. The initial dock observation alone cannot close this stage.

### Stage 1: Correct toolbar proportions and navigation

Dependency: Stage 0. Outcome: the first visible improvement uses existing layout primitives.

- [x] Keep history and breadcrumbs together, with Import and grouped grid/list tools at the trailing edge. Use the last path component as the strongest label. Collapse intermediate segments into a path menu when needed. Preserve every parent destination.
- [x] Place a compact Filter next to search. Measure the widest option, caption, arrow and insets once per style or option change. Target 120–180 logical units at 100%. Keep width stable when changing options. Give search the remaining space with a visible scope hint for the actual query. Preserve draft, clear, focus and Escape behavior.
- [x] Distinguish a truly empty directory from zero matches under text or type filters, including Filter alone. Offer one action to clear both predicates without navigating away. Keep loading and provider diagnostics ahead of empty feedback and expose the result in the existing status area on shallow hosts.
- [x] Group Open, Actions and Info at the trailing edge. At narrow widths move secondary commands into an accessible overflow menu before sacrificing search or location. Keep command enablement and permission checks in the existing controller. Move grid zoom buttons to the existing browser footer, preserving lock and limits. Keep the global status bar unchanged.
- [x] Separate automatic tree sizing from explicit splitter preferences. At 100% target 240 units on wide hosts, shrinking toward 160 at 800, with room for results. Derive effective geometry from available width. Preserve [TreeWidth ratios](../../../../Engine/Source/Editor/ContentBrowser/Public/ContentBrowser/ContentBrowserTool.h) for manual mode, including legacy non-default values. Treat absent or indistinguishable legacy 0.24 as automatic and document that tradeoff. Persist an explicit mode on a committed drag so a new manual 0.24 survives. Never write transient clamps back on resize. Check settings round-trip, reset, cancellation and fallback.
- [x] Keep mount order and tree semantics. Use the existing active and inactive selection roles, aligned expanders and a subdued divider. Verify current location after focus enters search or results.

Exit when the wide default tree falls within 220–260 units, Filter stops growing with window width, and narrow hosts retain accessible actions without overlap. Test a saved custom ratio independently of the automatic default.

### Stage 2: Preserve distinguishing names and theme states

Dependency: Stage 0 text probes and Stage 1 available widths. Outcome: names remain useful without a hover or extra row.

- [x] Extend MEllipsisLabel with opt-in middle fitting. Preserve default end fitting, full text, desired size and existing callers. Fit both ends using cached advances and valid cluster boundaries, favoring the tail when space is tight. Define deterministic fallback for less than one cluster plus ellipsis. Check actual rendered width including ellipsis on macOS.
- [x] Apply this to constrained grid names. In Metal keep Color, Metalness, NormalDX and Roughness distinguishable at default size. For widths too small to show the suffix, prioritize the tail and expose the full name through the existing tooltip and keyboard selection summary. Rebind or dismiss hints when the item key changes.
- [x] Resolve preview, caption, hover, selection, inactive selection, focus and pending/error marks from the active style source. Reuse current roles where they carry the right meaning. Add only missing neutral roles with complete light and dark values, validation and theme-switch coverage. Keep asset artwork selection in editor code.

- [x] Replay the same rendered-width checks on Windows with DirectWrite (Stage 5 platform verification).

Exit when four distinct labels fit at default size, no broken clusters or stale hints appear on resize/recycle, ordinary columns keep end ellipsis and theme changes repaint without losing selection.

### Stage 3: Refine the asset grid

Dependency: Stages 1–2. Outcome: previews, labels and interaction states read as one item.

- [x] Use one layout calculation for preview bounds, text insets, row height, column count and hit testing. Start with 6-unit outer gaps and a 4-unit preview-to-name gap. Preserve aspect ratio and the stored 56–160 preview range with 88 as default. Give regular cards a muted Caption type line. Keep folders visually distinct without repeating Folder on every tile.
- [x] Keep the existing 40-unit compact mode with type and 24-unit name-only mode. Drop secondary text before shrinking a preview or hiding a filename. Reserve the same bounds in idle, hover, selected, inactive and keyboard-focused states. Keep marks off the image. Distinguish failure and pending by shape or text as well as tint.
- [x] Retain virtual rows and weak image references. Rebind by item key after filtering, zoom, width changes and late thumbnail completion. Preserve the visible anchor and cursor through reflow. Verify click on caption, double-click, Shift range, drag cancellation and keyboard traversal across a partial last row.

Exit when the 800 × 160 host exposes a usable row, returning to 800 × 420 restores the preferred extent, and recycled cards never display another item's label, image or hint. Compare visible density against Stage 0.

### Stage 4: Adopt the shared table in list mode

Dependency: Stage 1. Can proceed independently of grid work after shared files are stable. Outcome: one column model drives headers and rows.

- [x] Replace hand-built weighted rows and sort arrows with MTableView's pinned MHeaderRow and MMultiColumnTableRow. Use Name as Fill, Type and Size as manual columns starting around 160 and 96 units. Keep the sort indicator next to its label. On narrow hosts hide Size then Type, preserving a way to inspect and change the active sort.
- [x] Render a type-specific icon and readable label such as Static Mesh. Right-align sizes with explicit binary units, show 1949 bytes as 1.90 KiB and distinguish unknown from zero. Preserve raw byte sorting, stable keys, provider type IDs and original query matching.
- [x] Exercise grip drag, capture loss, keyboard sorting, scrollbar appearance, column hiding/restoration, scrolling and repeated grid/list switches. Preserve manual widths within the session. Remove duplicate column weights and obsolete header state.

Exit when headers and cells align throughout resizing, only one accepted sort is shown, numeric order is correct across units and selection survives view changes.

### Stage 5: Verify both hosts and publish the outcome

Dependency: Stages 1–4. Outcome: comparable evidence and maintained contracts.

- [x] Verify retained browser behavior on Windows using the final offscreen matrix and workflow fixtures. Cover selection across remounts, search and clear, activation, drag, import routing, permission loss and locked zoom. Transfer the real-window checks to the native host owner as recorded above.
- [x] Compare cold exposure separately from warm idle, scrolling and resize using the former Mona review counters. Investigate new idle rebuilds, full-dataset layout, repeated shaping on width-only changes or duplicate thumbnail requests before acceptance.
- [x] Record tested revisions, commands, matched captures, results, remaining platform gaps and applicability of reused evidence here. Update the [browser contract](../../../Editor/Architecture/Assets/ContentBrowser.md), [editor design](../../../Editor/Design/MonaEditorStyle.md) and changed [Mona contracts](../../../Runtime/Application/MonaWidgets.md). Refer shared findings to the existing polish plan.

Exit when the browser and text checks have evidence, unresolved browser regressions are cleared and native exclusions have an explicit owner.

## Verification matrix

All dimensions are logical units. Compare the same content and focus state before and after. Treat proposed measurements as starting targets at 100% UI scale. At larger scales preserve access and readability ahead of fixed widths.

| Case | Evidence |
| --- | --- |
| 800 × 160 and 800 × 420 retained surfaces | Extend [browser replay](../../../../Engine/Tests/Native/EngineTests/Private/Editor/ContentBrowserPanelExtensionTests.cpp) at 1, 1.25, 1.5 and 2 surface scales. Assert geometry, visible item keys, preview preference, hit targets and callbacks. |
| 560 × 320, 1200 × 420 and 1920-wide dock | Check overflow, deepest breadcrumb, longest filter, default and manual tree sizes, grid/list alignment, empty folder versus filtered results and one-step clearing. Test around each layout transition. |
| macOS and Windows desktop | See [Mona Editor UX Polish Stage 4](../../MonaEditorUXPolish.md#stage-4-unify-editor-appearance-and-window-behavior) for the transferred desktop matrix. Keep native results separate from offscreen coverage. |
| Large directory | Compare visible and recycled rows at two item counts with equal viewport size. Record live cards, paint visits, thumbnail requests and scroll timing. Visible work should stay bounded by the viewport and existing overscan. |

Follow [build](../../../Agents/BuildAndRun.md) and [test selection](../../../Agents/Testing.md#choose-execution). Use ContentBrowserWorkflowTests for each presenter change, EditorShellTests for host and style integration, and the owning MonaCoreBoundaryTests or MonaViewportTests for shared primitives as applicable. For public changes search every workspace project and cover affected consumers. Broaden builds only when shared ABI or dynamically loaded modules prevent bounded coverage. Keep raw artifacts under `Build/MonaContentBrowserPresentation/<revision>/`.

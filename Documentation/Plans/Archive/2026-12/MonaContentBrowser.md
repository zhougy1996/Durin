# Mona Content Browser Plan

Summary: Move the existing Content Browser drawer, docked view and asset picker workflows to Mona while sharing one browser session and the existing content services.

Last reviewed: 2026-12-26

Status: Archived
Completed: 2026-12-26

## Current Status

On 2026-12-26 the owner approved the [Windows Mona default](../../../Editor/Architecture/Assets/ContentBrowser.md#panel-and-presenter-lifetime) and moved all remaining real-host checks to [deferred M3 qualification](../../../Roadmaps/MonaRetainedEditorUI.md#deferred-m3-qualification). This decision supersedes the earlier pre-adoption gates. The automated checks below passed. The ImGui browser remains available and M4 can begin.

## Goal

From the Level workspace, reveal an asset from Details, browse its folder, switch between grid and details views, place it in the viewport and return to the same selection after docking or rollback. Existing creation, import, editing, picker and file workflows must remain reachable. Apply the [feature freeze](../../../Roadmaps/MonaRetainedEditorUI.md#feature-freeze). Leave asset editor bodies, Console and Activity History to their owning milestones.

## Ownership

| Owner | Migration boundary |
| --- | --- |
| MainFrame | Keep [application commands](../../../Editor/Architecture/Framework/WorkspaceFramework.md#application-commands), drawer visibility, dock placement, focus, reveal requests and Play policy. Present one browser body at a time. Keep feature-owned modal presenters serviced when the browser is hidden. |
| ContentBrowser | Share the [model and operations](../../../Editor/Architecture/Assets/ContentBrowser.md#content-model), navigation, query, selection, preferences and extension dispatch. Keep widget focus and row bindings local to each view. |
| ContentBrowserData and providers | Keep [source routing](../../../Editor/Architecture/Assets/ContentBrowserData.md), opaque item data, capability checks and updates. Preserve distinct top-level assets in one package. Never authorize a write from display metadata. |
| DurinEd and feature modules | DurinEd owns [picker policies](../../../../Engine/Source/Editor/DurinEd/Public/Asset/AssetPicker.h) and the [thumbnail pool](../../../Editor/Architecture/Assets/AssetThumbnails.md). Feature modules retain definitions, renderers, imports and modal state. LevelEditor validates viewport drops. |
| Mona | Reuse virtualized tree and table behavior and the [editor theme](../../../Editor/Design/MonaEditorStyle.md). Add generic controls only for demonstrated gaps. Keep package identities, provider operations and editor commands outside MonaCore. |

## Implementation Stages

Proceed in order. Follow the [build](../../../Agents/BuildAndRun.md) and [test](../../../Agents/Testing.md) workflows. Record revision, fixtures, run settings, results, exclusions and raw paths at each gate. Use disposable content for writes and preserve user settings and layouts.

### Stage 0: Inventory workflows and capture the baseline

- [x] Trace Ctrl+Space, Window > Content Browser, Dock in Layout, Details reveal and startup restore from MainFrame through [ContentBrowserTool](../../../../Engine/Source/Editor/ContentBrowser/Private/ContentBrowserTool.cpp) to the [panel view](../../../../Engine/Source/Editor/ContentBrowser/Private/Panels/ContentBrowserPanelView.cpp). Record each action, state owner, shortcut, disabled reason, failure and fallback in a parity matrix.
- [x] Audit picker callers in DurinEd, LevelEditor, MainFrame, AssetForgeBuiltins and MaterialEditor plus workspace projects. Separate retained callers, immediate-only hosts and feature dialogs. Compare local UE SContentBrowser, SAssetView and SPathView behavior for focus, navigation and reuse. Record gaps before proposing shared controls.
- [x] Establish repeatable small and large mixed catalogs with nested folders, ordinary images, multi-asset packages, redirectors, unsupported types and read-only mounts. Record item counts, visible rows, DPI, viewport, sort, filter and cache state. Replay the workloads below on ImGui and save the fixture recipe and diagnostic baseline before changing behavior. Flag noisy timing for matched recapture.

#### ImGui parity matrix

Source audit at `23178b787`. [MainFrame](../../../../Engine/Source/Editor/MainFrame/Private/MainFrameModule.cpp) owns the single tool returned by the factory. [Panel commands](../../../../Engine/Source/Editor/ContentBrowser/Private/Panels/ContentBrowserPanel.cpp) use the same model for both placements. Keep this ImGui route available if retained mounting fails. Rows describe current source behavior. The [M2 field checks](MonaEditorWorkspace.md#stage-6-verify-legacy-access-and-rollback) cover only a subset.

| Action and input | State owner and expected result | Guard, failure or recovery |
| --- | --- | --- |
| Project startup and layout reset | MainFrame loads presentation settings and binds Asset and File. Panel restores last directory, view, size, lock, split and hidden files. Dock placement is separate from the initially closed browser flag. | Warn on settings load errors. Try the first navigable mount for a missing directory. Missing providers fail initialization. Reset closes the docked tool. |
| Ctrl+Space, Window > Content Drawer, status button | MainFrame.ContentDrawer queues the tool, reveals Editor Tools, toggles the active drawer or focuses the docked browser search. | Preserve the request across a hidden or minimized frame. Use the menu if the OS intercepts the chord. Console shares the drawer slot. |
| Window > Content Browser, Dock in Layout, dismiss | MainFrame.Browser toggles the dock flag. Dock opens it and resets the drawer. Focus loss and drag leave dismiss the drawer. | Submit the body once. If hidden or collapsed, tick it once instead. Continue host presenters independently. |
| Details reveal and import destination | LevelEditor forwards to MainFrame. A successful asset reveal cancels rename, clears search, selects the item key and queues scrolling. MainFrame focuses the docked browser. | Reject invalid keys and stopped tools. Do not consume focus before visibility. Verify exact object identity for multi-export packages. |
| Back, forward, breadcrumbs, tree, Enter or double-click | Browser model owns navigation history. Panel opens one item through its provider or navigates a folder. | Disable exhausted history directions. Report provider refusal. Discard stale asynchronous snapshots after navigation. |
| Search, category, sort, hidden files, F5 | Model projects the current directory. Keep folders under type filters and hide redirectors by default. Refresh rechecks the mount. | Distinguish loading, empty and no matches. Suppress local shortcuts during text input. Recover to an available directory after removal. |
| Grid/details, Ctrl+wheel, preferences | Panel binds clipped rows, changes icon size over the grid and persists presentation settings. | Honor size lock and bounds. Failed preference save keeps the previous settings. Reuse matching previews and cancel obsolete work. |
| Click, Ctrl/Shift, drag | Panel tracks selected keys and anchor. Preserve a selected group on drag. Browser moves use providers. LevelEditor revalidates scene and placement. | Reject stale payloads and invalid destinations. Do not move files on viewport drops. Test physical cross-screen delivery separately. |
| Ctrl+Shift+N, F2, Escape, Delete | Create a temporary folder, rename a single eligible item or request deletion of the selection. Tree actions defer until traversal ends. | Cancel temporary names without writes. Check collisions, writable scope, confirmation and selection capabilities. Show provider failures. |
| Ctrl+C, Ctrl+V, Ctrl+D | Copy owned selection, paste into the target directory or duplicate one eligible item. Preserve save-on-paste policy. | Reject unrelated clipboard text and stale sources. Recheck write policy when queued operations execute. |
| Item, folder and background menus | Browser provides save/resave, redirector reveal and fix-up, path copying, Explorer and selection details. Feature registrations supply creation, import and context actions. Reimport uses its manager. | Honor capability, registration lifetime and current edit/transaction policy. During PIE allow browsing and opening. Keep dialogs visible but prevent writes. |

#### Picker callers and migration boundaries

Search covered Engine and Sandbox source and tests for `AssetPicker::`, `FAssetPickerConfig` and reference pickers. No direct Sandbox caller surfaced. Engine's `EditorWorkspaceTests.cpp` exercises picker behavior. Keep the public assignment policies in DurinEd.

| Host | Current use | Handoff |
| --- | --- | --- |
| DurinEd retained Details | [ReferencePicker](../../../../Engine/Source/Editor/DurinEd/Private/PropertyEditor/ReferencePicker.cpp) already searches, validates, loads and reveals. RetainedPropertyLayout formats references. Actor candidates come from the world. | Reuse the service and keep actor selection separate. Test clear, cancel, stale candidates and undo. |
| DurinEd PropertyView and LevelEditor StaticMeshMaterialSlotDetails | Immediate hard references load derived objects. Soft properties assign paths. Mesh slots accept derived material interfaces. | Keep these adapters for rollback. Verify exact export reveal alongside package-based callbacks. |
| MainFrame GameMapsSettingsPage | Immediate exact World path. | Preserve settings assignment through M4. |
| AssetForgeBuiltins SceneImportDialogState | Feature dialog requests an exact Material parent or derived MaterialInterface path. PBR parameter metadata describes a picker. | Keep feature-owned modal submission and PIE gating. |
| MaterialEditor FMaterialInstanceEditor and MaterialGraphInputDetails | Immediate parent and dimension-specific texture selectors. Graph creation filters classes and the catalog formats names. | Keep graph and instance hosts through M5. Share validation without moving editor bodies into M3. |

#### Local Slate comparison

UE 5.8.0 CL 53629095, `Engine/Source/Editor/ContentBrowser/Private`. `SContentBrowser::SyncTo` routes selection by source representation. `SAssetView::SyncToSelection` queues virtual paths separately from focus. Its refresh clears visible items and relevant thumbnails while retaining the shared pool. `SPathView::SetSelectedPaths` can clear a hiding search, expand ancestors and scroll to the closest folder.

Durin already has pending reveal, navigation revisions and a shared pool. Stage 1 should preserve pending identity and selection outside disposable widgets. Stage 2 must reconcile tree expansion with asynchronous children and separate search focus from result scrolling. Stage 3 should first try recycled rows of cards with the existing two-row prefetch on each side. Require a demonstrated gap before adding a generic grid control.

#### Diagnostic baseline

Win64 Debug at `23178b787` plus this stage's [test fixture](../../../../Engine/Tests/Native/EngineTests/Private/Editor/ContentBrowserPanelExtensionTests.cpp). Set `DURIN_BROWSER_REPLAY` to an absolute, unused CSV path in an existing Build subdirectory. Run `.\DevTool.bat test ContentBrowserWorkflowTests FContentBrowserPanelExtensionTests.ReplayMixedCatalog`. The filtered replay and the full target with capture enabled passed (108 tests in the full run). Each CSV contains 102 frames. See `Build/MonaContentBrowser/23178b787/replay/grid.csv` and `suite.csv` with corresponding logs. Exclude earlier development captures.

The fixture restores /Replay/ with 64 then 2,048 numbered .note files, Nested/Leaf/Preview.tga and one Pair package with two DObject exports without preview renderers and a hidden redirector. /Reference/ is read-only with one file. Fresh panel per size, shared ImGui context, default font, 1× scale, 1200 × 900 display, 1100 × 800 window, 88 px icons, 24% tree, ascending name, all types, hidden files off. Seven columns and 726 px at 152 px per row show four full rows and part of a fifth at the top. OS caches were uncontrolled. Image discovery passed by recursive search. Keep the image outside the drawn grid because the CPU fixture cannot enqueue GPU uploads.

| Default items | Sample1 matches | Idle median / p95 (ms) | Scroll median / p95 (ms) | Refresh dispatch (ms) |
| ---: | ---: | ---: | ---: | ---: |
| 67 | 11 | 5.82 / 10.66 | 5.52 / 6.03 | 14.79 |
| 2,051 | 1,111 | 7.17 / 11.08 | 8.21 / 9.35 | 46.69 |

Filtered run, nearest ranks over 10 idle and 30 scroll frames per size. Each step advances at most one row. The fixture selects 16 entries, searches and clears, refreshes then navigates to the read-only mount, returns, ticks hidden and reopens. Wall time covers the injected action and panel draw or hidden tick. It excludes fixture waits, ImGui rendering and presentation. Large refresh took 29.87 ms in the full suite versus 46.69 ms above. Profile discovery and projection separately before changing caching.

No editor window ran on the busy host. Before adoption recapture closed control, cold open, first thumbnail, actual close, outstanding jobs, residency, private bytes, frame intervals and event-to-present on a rendering host. Use the original [P2 allowances](MonaEditorPanelAcceptance.md#measurement-contract) at both ranks for matched panel CPU, frame, latency and memory. Score first thumbnail separately using the latency allowance. Never score against these diagnostic wall times.

### Stage 1: Share browser state and command execution

- [x] Trace [session](../../../../Engine/Source/Editor/ContentBrowser/Private/Panels/ContentBrowserSession.h), panel selection and model refresh. Extract only rules trapped in immediate drawing. Preserve history, selection anchor, pending reveal and saved view options across presenter changes. Keep one discovery pump and one dispatch per action.
- [x] Test stale asynchronous results after navigation, mount removal, hidden updates, extension replacement, failed preference writes and shutdown. Prove the existing ImGui behavior against Stage 0 before adding a retained host.

#### Stage 1 evidence

Local UE 5.8.0 binds command availability and execution in `SContentBrowser::BindCommands` and defers selection and focus in `SAssetView::SyncToSelection`. Durin keeps its model and shared tool. Replacing the ImGui presenter leaves the controller, data subscription and request lifetime intact. Stage 2 must route either the mounted or hidden update through the same controller once per host frame.

Win64 Debug at `579782ae4` plus the Stage 1 diff passed all 111 ContentBrowserWorkflowTests with the diagnostic replay enabled. The [panel tests](../../../../Engine/Tests/Native/EngineTests/Private/Editor/ContentBrowserPanelExtensionTests.cpp) verified remount, range anchor, pending reveal consumption, mount removal, stale clicks, extension replacement, policy changes, preference failure and shutdown. Holding Enter for 30 ImGui frames opened the selected item once. The existing model tests exercised asynchronous request replacement and cancellation.

Under `Build/MonaContentBrowser/`, all 102 rows of `579782ae4/stage1/final.csv` matched `23178b787/replay/suite.csv` on every field except elapsed time, which was excluded. See `579782ae4/stage1/final.log`. No editor window, system clipboard, GPU thumbnail upload or physical keyboard delivery was exercised. The replay establishes functional continuity for these fields only.

### Stage 2: Mount a read-only drawer and docked pilot

- [x] Add an opt-in retained presentation using the existing application commands and host dock scope. Transfer the singleton between drawer and dock. Restore focus on dismissal, keep pending reveal until the target is visible and preserve the last working presentation on failed mount.
- [x] Bind the folder tree, breadcrumbs, history, search, filters, details rows, multi-selection and open action. Preserve folders under type filters and selection across row reuse. Verify empty, loading, missing and stale results, keyboard navigation and compact layouts.
- Deferred to the roadmap with owner approval. Verify physical Ctrl+Space from Level and Editor Tools, menu and status routes, focus loss, reopen, restart and live fallback. Record OS interception separately.

#### Stage 2 implementation and evidence

Local UE 5.8.0 `FContentBrowserSingleton::CreateContentBrowserDrawer` reuses the drawer and routes focus to search. `SPathView` expands ancestors and `SAssetView::SyncToSelection` defers synchronization. Durin keeps one [browser body](../../../../Engine/Source/Editor/ContentBrowser/Private/Panels/RetainedBrowser.cpp) per admitted shell. [MainFrame](../../../../Engine/Source/Editor/MainFrame/Private/Workspace/WorkspaceShell.cpp) transfers it between the bottom overlay and a Host split. The existing dock transfer restores the previous tree if publishing fails. The pilot leaves Ctrl+Space to application commands in both lists.

Win64 Debug at `dc4a2dfde` plus Stage 2, default 14 jobs. See `Build/MonaContentBrowser/dc4a2dfde/stage2/`. The production build (`all.log`) and ContentBrowserWorkflowTests, EditorShellTests, MonaCoreBoundaryTests, MonaViewportTests and ViewportTests (`final.log`) passed. ContentBrowserWorkflowTests passed again after using the selection index for Open and checking realized rows and compact height (`review.log`). The ImGui replay in `final.csv` matched all 102 rows of `23178b787/replay/suite.csv` excluding wall time. This does not measure retained rendering performance.

The synthetic provider and disposable 48-file folder exercise focus, keyboard open, repeat suppression, range selection, scrolling, sorting, filtering, empty results and remount at 640 x 320 and 360 x 180 at scale 1. Model tests cover loading, stale publication and missing mounts. Shell tests cover command routing, separate profiles, split persistence and transfer rollback. No editor or GPU application test ran.

For the remaining field check, set `DURIN_MONA_CONTENT_BROWSER=1` on a Windows two-window host. Try Ctrl+Space in Level, Editor Tools, search, folder tree and results. Compare the menu and status action if the OS captures the key. Dismiss outside and explicitly, reveal from Details, dock, restart, close, reopen and switch to ImGui and back. Check one body, selection, search focus and return focus at each transition.

### Stage 3: Virtualize the grid and bind thumbnails

- [x] Reflow visible grid rows on icon size, DPI and width changes. Preserve the active item across grid/list switches. Reuse [thumbnail admission and cancellation](../../../Editor/Architecture/Assets/ContentBrowser.md#thumbnail-requests-and-refresh) for assets and ordinary images. Show fallback icons without loading unsupported assets.
- [x] Stress fast scroll, resize, filtering, refresh, reimport, close and late completion. Verify no recycled tile shows another item's image, no duplicate pool or unbounded live rows, and obsolete requests and surface references drain after teardown.

#### Stage 3 implementation and evidence

Local UE 5.8.0 `SAssetView::UpdateThumbnails` rebuilds relevance around visible items and reuses entries through `AddItemToNewThumbnailRelevancyMap`. The [Mona grid](../../../../Engine/Source/Editor/ContentBrowser/Private/Panels/RetainedBrowserGrid.cpp) recycles fixed-height rows and keeps selection in the browser controller. Both presenters use the same [two-row prefetch policy](../../../Editor/Architecture/Assets/ContentBrowser.md#thumbnail-requests-and-refresh). No new MonaCore control or thumbnail pool was needed.

Win64 Debug at `69b546d6e` plus Stage 3, 14 jobs. Run `./DevTool.bat test ContentBrowserWorkflowTests EditorShellTests ThumbnailTests StaticMeshThumbnailTests` with the Stage 0 capture variable. All four passed. See `Build/MonaContentBrowser/69b546d6e/stage3/final.log`. All 102 ImGui frames in `final.csv` matched `23178b787/replay/suite.csv` excluding wall time.

- The retained fixture uses 128 invalid PNGs, 20 offset jumps, 640 x 320 at 1x and 440 x 320 at 1.5x, and a change from 88 to 151 logical pixels. It checks at most four realized rows at the original size, at most two prefetch rows on either side, active selection through view switches, full refresh, filtering, close and reopen.
- Static mesh prefetch and visible requests shared one pool reference and released it on withdrawal. Source tests cover same-stamp replacement, cancellation and repeated decode generations. A fake RHI texture pair checks aspect ratio, replacement and weak paint references after unbinding.
- No editor or GPU application ran. On a rendering host inspect ready asset and ordinary-image previews, transparency, visual quality at mixed DPI, reimport during scroll and GPU resource release after close. Retained timing and residency remain part of the adoption gate.

### Stage 4: Restore management actions and extension workflows

- [x] Complete the Stage 0 matrix for background, tree and mixed-selection menus, creation, import, reimport, rename, move, deletion, details and contributed actions. Preserve temporary-item cancellation, confirmation, provider error reporting and existing save semantics.
- [x] Revalidate destination, registration and Play policy at execution. Test a dialog opened before PIE, stale menu dispatch, read-only targets, conflicts, failed operations and mixed folder/file updates. Verify rejected operations leave disk and selection consistent. Keep feature dialogs reachable through Editor Tools until their hosts migrate.

#### Stage 4 implementation and evidence

Local UE 5.8.0 binds rename and delete to command predicates in `SContentBrowser` and routes context actions by selection. Durin keeps [action construction, details and dispatch](../../../../Engine/Source/Editor/ContentBrowser/Private/Panels/ContentBrowserActions.cpp) in the shared controller. Tree operations resolve a folder in its parent. Providers own transfer results, save flags and delete confirmation. MainFrame supplies a move picker, live edit and transaction policy, and access to Editor Tools for feature dialogs.

Win64 Debug at `a45c13a77` plus Stage 4, 14 jobs. Run `./DevTool.bat test ContentBrowserWorkflowTests EditorShellTests ContentBrowserDataTests` with the Stage 0 capture variable. All three passed in `Build/MonaContentBrowser/a45c13a77/stage4/gate.log`. After restoring provider-based paste checks and extending the F2 test, the data and shell suites passed again in `final.log`. The new F2 test initially missed the subsystem update between creation and rename. After adding that publication step, ContentBrowserWorkflowTests passed in `publish.log`. All 102 ImGui frames in `publish.csv` matched `23178b787/replay/suite.csv` excluding wall time.

- [Browser tests](../../../../Engine/Tests/Native/EngineTests/Private/Editor/ContentBrowserPanelExtensionTests.cpp) use disposable mounts, an in-memory clipboard and a 640 x 320 Mona root at 1x. They exercise context dismissal, temporary names, Escape, F2, permission changes during naming and move, stale selection and registration, read-only roots, removed destinations and feature presenter activation.
- Registry and provider fixtures exercise submission after Play policy changes, conflicts, failed saves, mixed folder transfers, partial success and delete confirmation. The Play transition uses injected policy. No editor or GPU application ran. On a Windows host check drawer focus through menu dismissal, native picker cancellation, dialog stacking in Editor Tools and live PIE transitions before adoption.

### Stage 5: Connect pickers and cross-window drag

- [x] Share exact and derived class filters, loaded-object and path assignment, clear, cancel and reveal with existing picker callers. Verify invalid targets, multi-asset identity and property undo. Retain immediate adapters for legacy hosts and name their receiving milestones.
- [x] Preserve [browser move semantics](../../../Editor/Architecture/Assets/ContentBrowser.md#operations) separately from asset placement. Test toolbar exclusion, source removal, scene replacement, PIE rejection and undo. Verify one commit per accepted drop and none on cancellation.
- Deferred to the roadmap with owner approval. Test real cross-screen drags at mixed DPI and drawer dismissal. On Windows drag from the drawer across monitors to retained Details and back to the Level image. Repeat while docked. Check native capture, hover and pixel placement, Escape, explicit close and focus-loss dismissal after release. Verify one undo entry and no file move on accepted placement.

#### Stage 5 implementation and evidence

UE 5.8.0 `SAssetPicker` passes filters to the asset view and delegates activation. `SAssetView::OnDraggingAssetItem` builds an operation from selected items and routes folder hover through `DragDropHandler`. Durin keeps [assignment policy](../../../../Engine/Source/Editor/DurinEd/Private/Asset/AssetPicker.cpp) in DurinEd. Both presenters project a [provider selection](../../../../Engine/Source/Editor/ContentBrowser/Private/Panels/ContentBrowserDrag.h) to single or collection asset operations. Only the browser consumes the full selection for moves. MainFrame owns drawer lifetime. LevelEditor rechecks scene, Play and catalog at placement.

The immediate PropertyView and static mesh slot adapters remain for rollback through M3 qualification and M4 tool migration. M4 receives Game Maps settings and the AssetForge scene import dialog. M5 receives material instance and graph input pickers. M6 removes unused adapters after the host migrations. No Sandbox picker caller was found.

Win64 Debug at `0297fbe04` plus Stage 5, default 14 jobs. Logs and CSVs are under `Build/MonaContentBrowser/0297fbe04/stage5/`. No editor was launched.

- `./DevTool.bat test ContentBrowserWorkflowTests EditorShellTests EditorPropertyTests ViewportTests StaticMeshMaterialTests MonaCoreBoundaryTests` passed (`flows.log`). [Browser fixtures](../../../../Engine/Tests/Native/EngineTests/Private/Editor/ContentBrowserPanelExtensionTests.cpp) move two disposable files, cancel and revoke permission before dispatch. Shared Mona roots at 640 x 320 (1x) and 480 x 300 (1.5x) exercise collection transfer, cancellation and source detachment. [Viewport tests](../../../../Engine/Tests/Native/EngineTests/Private/Viewport/SceneViewportResourceTests.cpp) check image coordinates, toolbar exclusion, pending delivery, stale sources, Play and scene changes. Placement tests cover undo.
- After tightening source lifetime and clear handling, ContentBrowserWorkflowTests and EditorPropertyTests passed again (`review.log`). [Picker tests](../../../../Engine/Tests/Native/EngineTests/Private/EditorWorkspaceTests.cpp) cover exact exports in one package, class, prefix, predicate and catalog withdrawal. [Property tests](../../../../Engine/Tests/Native/EngineTests/Private/Editor/SoftObjectPropertyViewTests.cpp) cover stale rows, cancellation, soft paths, loaded weak references, reveal, clear and undo. `./DevTool.bat build all` passed (`all.log`).
- Using the Stage 0 capture variable, `review.csv` and the isolated ReplayMixedCatalog rerun (`replay.csv`) matched all 102 rows of `23178b787/replay/suite.csv` excluding wall time. Earlier `flows.csv` differed only in vertex counts on eight large-catalog frames after excluding time. The cause was not established. Recheck on the qualification host. These diagnostics do not measure retained rendering performance.

### Stage 6: Qualify and adopt the browser

- [x] Exercise presenter handoff, hidden services, controller reconstruction, corrupt profile recovery and shutdown without an editor. Compare the three hosts on the Stage 0 fixture and verify thumbnail withdrawal and bounded rows across repeated remounts.
- [x] Separate cold glyph insertion from repeated label measurement. Recreate the browser inside a warm application and compare with remounting a retained view.
- [x] Apply the owner's default decision, cover the launch policy and independent rollback profile, and publish the remaining field checks on the roadmap.
- [x] Update the browser and workspace contracts and hand remaining immediate callers to the owning milestones.

#### Adoption and handoff

Win64 Debug at `0773f0938` plus the default switch. Under `Build/MonaContentBrowser/0773f0938/adoption/`, `default.log` covers EditorShellTests, ContentBrowserWorkflowTests, EditorPropertyTests and ViewportTests. The [profile tests](../../../../Engine/Tests/Native/EngineTests/Private/DockProfileTests.cpp) check missing, enabled, disabled and invalid overrides, split admission and independent restart and recovery. The [workspace contract](../../../Editor/Architecture/Framework/WorkspaceFramework.md#live-level-workspace-switch) describes fallback. The host requires a browser body before mounting its retained profile.

`default-hosts.csv` captured 592 samples on one catalog revision. Concurrent ImGui replay differed from Stage 0 in six vertex counts after excluding time. Isolated `isolated.csv` matched all 102 rows excluding time. The variation remains unexplained. `all.log` covers production targets. No editor, GPU or physical window acceptance ran.

Keep the ImGui panel for the immediate workspace and the explicit browser override. The [picker inventory](#picker-callers-and-migration-boundaries) assigns settings, import dialogs and simple tool hosts to M4 and graph and instance editors to M5. Preserve feature-owned dialogs, legacy Details and mesh slot adapters until their hosts migrate. Before [retirement](../../../Roadmaps/MonaRetainedEditorUI.md#panel-adoption-and-retirement), complete the roadmap checks, verify no callers or saved layouts need the legacy host, then remove its presenter, switch and redundant coverage together.

#### Headless comparison, 2026-12-26

UE 5.8 `SContentBrowser::SaveSettings` delegates to source and view components using the browser instance name. Durin has one controller. Both views now restore the controller's tree ratio and revert rejected writes. MainFrame checks whether the active presenter can yield. [Tests](../../../../Engine/Tests/Native/EngineTests/Private/Editor/ContentBrowserPanelExtensionTests.cpp) move from ImGui to Mona and back while preserving search and selection, then reconstruct a controller from saved preferences. [Profile recovery](../../../../Engine/Tests/Native/EngineTests/Private/DockProfileTests.cpp) protects a malformed pilot file until Reset, verifies the rejected copy and reloads the split with the legacy file unchanged.

Win64 Debug at `28bb45f5b` plus Stage 6 changes. Under `Build/MonaContentBrowser/28bb45f5b/stage6/`, `reuse.log` covers ContentBrowserWorkflowTests, EditorShellTests and MonaViewportTests. `reuse.csv` matches all 102 Stage 0 rows except wall time. `all.log` covers the production build. To reproduce the [comparison](../../../../Engine/Tests/Native/EngineTests/Private/Editor/ContentBrowserQualification.cpp), set `DURIN_BROWSER_QUALIFICATION` to an unused absolute CSV path separate from `DURIN_BROWSER_REPLAY`. Run `.\DevTool.bat test ContentBrowserWorkflowTests FContentBrowserPanelExtensionTests.QualifyBrowserHosts`.

Each run captures 444 samples on one catalog revision. A hidden controller, ImGui and Mona run sequentially in one process. Each receives the same model actions. The closed control stays hidden throughout. Both visible views use a 1100 × 800 surface at 1× with seven columns. ImGui has 726 px at 152 px per row and Mona has 686 px at 126 px per row. The isolated run (`isolated-hosts.csv`) gives nearest-rank median / p95 wall milliseconds for ten idle frames, thirty scroll steps and five remounts. The last column gives median process private MiB while hidden after close.

| Items | Host | Idle | Scroll | Reopen | Hidden MiB |
| ---: | --- | ---: | ---: | ---: | ---: |
| 67 | Closed | 0.11 / 0.20 | 0.11 / 0.11 | — | 185.91 |
| 67 | ImGui | 5.15 / 6.62 | 5.99 / 7.21 | 5.62 / 6.80 | 186.26 |
| 67 | Mona | 2.11 / 3.25 | 2.90 / 4.22 | 0.99 / 1.79 | 187.20 |
| 2,051 | Closed | 0.11 / 0.13 | 0.11 / 0.12 | — | 193.36 |
| 2,051 | ImGui | 5.52 / 6.52 | 5.39 / 8.12 | 8.55 / 16.78 | 193.40 |
| 2,051 | Mona | 1.98 / 3.48 | 4.59 / 6.15 | 0.85 / 0.93 | 194.40 |

- Time includes actions, view update and draw-list construction. Mona resolves layout through a hit test. ImGui frame setup and fixture publication waits are outside the total. The CSV separates waits, which can include discovery and projection. No editor, GPU upload or presentation ran.
- Mona realized at most seven rows for 67 items and six for 2,051. Temporary detach keeps rows for the same order and releases images. Reopen preserved seven columns on the first frame. Both views reached zero queued jobs and pins while hidden. The shared pool kept two entries and zero GPU textures. Large-catalog hidden private bytes stayed constant over five cycles per host. The observed Mona increment over closed was 1.04 MiB including shared process effects.
- Recheck cold layout, search and refresh on the rendering host. At 2,051 items the first empty view update took 39.98 ms for Mona versus 2.26 ms for ImGui, search dispatch plus drawing took 18.49 versus 12.03 ms and refresh took 38.02 versus 34.40 ms. In the concurrent suite (`reuse-hosts.csv`) Mona first update took 120.53 ms and scroll p95 took 15.16 ms. These single transitions and variable wall times cannot score P2. Measure first correct present and first thumbnail separately.

#### Cold layout diagnosis, 2026-12-26

UE 5.8 SlateCore separates per-font measurement reuse in `FontMeasure.cpp` from glyph insertion in `FontCache.cpp`. Mona already retains each label's layout. [Ellipsis labels](../../../Runtime/Application/MonaWidgets.md#common-controls) now retain the cluster boundaries from the same shape operation. They can fit a prefix without measuring the original name twice. There is no browser-specific font cache or startup warmup.

The qualification replay now includes a fourth pass, `MonaWarm`. It destroys the first browser and constructs a new controller, root and view while keeping application services alive. Each catalog size starts a new Mona application. The original `reopen` phase reuses the same view. The 592-row CSV includes font service calls and elapsed microseconds (`shapes`, `shape_us`) and the subset spent on atlas insertion attempts (`glyph_misses`, `glyph_us`). These counters span update, layout and paint. Avoid adding them to the enclosing timings.

Win64 Debug at `92d0983e8` plus this change. See `Build/MonaContentBrowser/92d0983e8/cold/isolated-hosts.csv` for one run with a single catalog revision. Values below are wall milliseconds for individual transitions. Open measures the first empty update after view construction. Published measures the first result frame. Both exclude the fixture wait.

| Items | Application glyph atlas | Open layout and hit test | Open glyph insertion | Published view update | Published layout and hit test |
| ---: | --- | ---: | ---: | ---: | ---: |
| 67 | Cold | 20.62 | 18.51 | 2.45 | 21.84 |
| 67 | Warm | 1.29 | 0 | 3.11 | 5.87 |
| 2,051 | Cold | 20.45 | 17.92 | 27.14 | 26.76 |
| 2,051 | Warm | 1.27 | 0 | 26.67 | 6.29 |

- All four empty opens made 13 shape calls. The cold passes had 76 glyph misses each and the warm passes had none. The first large result frame still spent 26.67 ms updating a fresh view with a warm atlas. Profile order and selection synchronization separately from text before changing model ownership.
- Compared with the instrumented original (`before-hosts.csv`), first publication went from 144 to 111 shape calls at both sizes. Large scroll median fell from 28 to 21 calls. These counts describe the fixture. The second pass also shares other process caches. Neither the difference between passes nor the discarded batch raster experiment represents a production speedup.
- `final.log` covers ContentBrowserWorkflowTests, EditorShellTests, MonaViewportTests, ViewportTests and EditorPropertyTests. `all.log` covers the production build. Two idle vertex counts differed in the concurrent ImGui replay. The isolated `baseline.csv` matched all 102 Stage 0 rows excluding time. The cause of the variation remains unconfirmed. No editor or GPU qualification ran.

## Comparison and exit criteria

Use the same catalog revision, geometry, host visibility and foreground policy for closed, ImGui and retained runs. Separate cold open and first thumbnail from warm reopen, continuous scrolling, search changes, range selection, refresh during navigation and close. Save raw runs under `Build/MonaContentBrowser/<revision>/<case>/`. Capture input to first correct present, frame and panel CPU median and p95, incremental private bytes, live rows, pending requests and thumbnail residency. Separate discovery, projection and drawing costs.

Before implementation, record proposed budgets against the Stage 0 baseline using the [panel protocol](MonaEditorPanelAcceptance.md#measurement-contract) where applicable. Require visible work to scale with the viewport and bounded prefetch. Compare repeated close cycles against the warmed closed control, accounting for retained shared cache entries. If the machine cannot sustain a matched comparison, keep timing diagnostic and repeat on a stable host before adoption. The M2 deferral does not waive M3 qualification.

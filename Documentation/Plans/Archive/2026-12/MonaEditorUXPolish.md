# Mona Editor UX Polish Plan

Summary: Decouple Mona workspaces from ImGui drawing, restore everyday interactions, add a retained status bar and simplify Level, Content Browser, texture and static mesh workspaces before Material Editor adoption.

Last reviewed: 2026-12-30

Status: Archived
Completed: 2026-12-30

## Current Status

Stages 0–5 were implemented. The owner canceled the remaining desktop
replays, timing comparisons and final acceptance matrix in this plan.
The separate menu, docking and UI refinement plans retain their own checks.

### Historical status and scope

Unchecked items below record work withdrawn at closure.

Stage 0 closed at `9375dc91c` (editor code `17f6bffe4`). Stages 1–5 are implemented. I1 passed replay. Primary exit with independent asset windows passed automation and awaits desktop replay. Keep R1 independent and leave M4 adoption open.

Replay against the current renderer, including viewport retirement in `6096b94e8` and widget caching through `b2b9e8256`. Prior desktop timings predate these changes. Keep the menu timing replay, independent-window exit, mixed DPI and asset workflow checks open. Share native replay evidence with [M4.2 and M4.3](MonaMacOSWorkspace.md) before resuming asset editor adoption. [M4](MonaSharedToolsAndAssetEditors.md#current-status) tracks toolkit adoption separately.

### Stage 4 renderer contract follow-up

Based on `e8c827484`. Compared UE 5.8.2 `FSlateRenderer`, `FSlateNullRenderer`, `FSlateRHIRenderer` and `FSlateApplication::InitializeRenderer`. The [native surface contract](../../../Runtime/Application/MonaWidgets.md#native-surfaces) covers renderer selection and lifetime.

- [x] Require a renderer for retained mounts. Remove per-window callback submission and the static RHI retirement entry point.
- [x] Send retained host and popup packets through `DrawWindows`. Move shared resources and viewport buffers into the RHI renderer.
- [x] Use a null renderer for layout and a test renderer for packet inspection. Exercise shutdown with queued work.

Win64 Debug validation of the changes over `e8c827484` passed `build all` and all 12 ordinary targets selected in `Build/MonaEditorUXPolish/renderer-unified-final.log` with process-local MSVC `/bigobj`. The build receipt is `Build/MonaEditorUXPolish/renderer-unified-build.log`. Coverage includes missing renderer rejection, foreign handle rejection, ordered multi-window drawing, viewport rollback, queued shutdown, Sandbox and Vulkan integration. Desktop replay remains pending.

### Stage 4 viewport synchronization follow-up

Based on `130c8e4f4`. Compared UE 5.8.2 `FSlateApplication::PrivateDestroyWindow`, `FSlateRHIRenderer::OnWindowDestroyed`, `FSlateViewportInfo::ReleaseRHI` and Vulkan viewport construction and teardown. Keep synchronous creation and the existing Vulkan presentation waits. The [popup lifecycle](../../../Runtime/Application/MonaWidgets.md#popup-windows) defines the batch boundary.

- [x] Stage 0. Separate native setup, viewport dispatch, Vulkan initialization, idle waits and resource release in Trace.
- [x] Stage 1. Let the renderer complete queued releases once per window batch. Keep logical removal nonblocking for outstanding scene receipts.
- [x] Stage 2. Retire child branches before allocating replacement popups and finish remaining dismissals before scene submission.
- [x] Stage 3. Register `FMonaViewportInfo` as a private `FRenderResource` and use ordered RenderCore release and cleanup for window closure and renderer destruction.
- [x] Stage 4. Detach native presentation targets before handle reuse even if viewport and back buffer references survive the release batch.
- [ ] Repeat the desktop menu, submenu and tooltip replay with the new timing fields. Check whether earlier retirement changes first submission latency.

Win64 Debug validation on the changes over `130c8e4f4` passed `Launch` and `DurinEditor.exe` plus the ten menu targets and `VulkanRHIIntegrationTests` listed in `Build/MonaEditorUXPolish/viewport-sync-final.log`. The shutdown regression case also passed alone. That revision drained submissions from external callbacks. The renderer follow-up above supersedes that path. The nested window test checks child release before parent release. Vulkan integration emitted queue, surface, swapchain, idle and teardown timings. Desktop replay remains open.

Stage 3 compared UE 5.8.2 `FSlateViewportInfo`, `FSlateRHIRenderer::OnWindowDestroyed` and RenderCore resource registration and release. The changes over `06759650f` passed Win64 Debug `build all` and all 13 ordinary targets selected in `Build/MonaEditorUXPolish/viewport-resource-final.log` with process-local MSVC `/bigobj`. The build receipt is `Build/MonaEditorUXPolish/viewport-resource-build.log`. Tests check failed creation, duplicate registration, retirement before queued initialization executes, window replacement and renderer teardown. The [renderer contract](../../../Runtime/Application/MonaWidgets.md#native-surfaces) keeps RenderCore private. No desktop timing was collected.

Stage 4 compared UE 5.8.2 SlateRHIRenderer window destruction, D3D12 handle reuse and Vulkan back buffer detachment. Durin keeps one flush per native window batch and [retires presentation targets](../../../Runtime/Rendering/RHI/RHICommandExecution.md) independently of final reference deletion. Tests retain old references across reuse of the same native target, retire an unpresented acquisition and distinguish rejected presents from unqueued operations.

Changes over `2e7e090e3` passed Win64 Debug `build all` and 16 ordinary targets with process-local MSVC `/bigobj`. See `Build/MonaEditorUXPolish/viewport-retire-final.log` and `Build/MonaEditorUXPolish/viewport-retire-tests.log`. All 179 Vulkan tests passed on a maintenance1 device. Nine unrelated cases skipped for symlink permissions or opt-in diagnostics. Metal and the queue-idle fallback received source review only. Desktop replay remains open.

### Stage 4 popup and swapchain lifecycle follow-up

Based on `78cd5af34`. Compared UE 5.8 FMenuStack::PushNewWindow, FMenuInWindow::Dismiss, FSlateUser::GetOrCreateTooltipWindow, SWindow::ShowWindow, FSlateRHIRenderer and FVulkanViewport. The [popup lifecycle](../../../Runtime/Application/MonaWidgets.md#popup-windows) ties each native menu window to a single push. The Win32 native owner and Mona input route are fixed at creation, so tooltip windows are cached per host.

- [x] Stage 0. Correlate native popup, viewport, swapchain generation, resize flush and idle wait at Trace level. Keep recovery after a reported failure at Debug.
- [x] Stage 1. Separate the user's active hint from the menu chain and keep native input transparency fixed.
- [x] Stage 2. Centralize cache acquisition, descendant hiding, queued frame cancellation and retirement on native fallback.
- [x] Stage 3. Cancel intermediate resize requests when the latest size matches the submitted extent and reconcile retained framebuffers before drawing.
- [x] Stage 4. Match UE native menu lifetimes and synchronous viewport resize. Retire dismissed branches together, preserve the active parent and keep tooltips reusable.

Win64 Debug logs under `Build/MonaEditorUXPolish/`. The all build passed (`popup-life-build.log`). `popup-life-tests.log` passed the ten menu stack targets plus VulkanRHIIntegrationTests. Simulated windows cover ownership, reuse, failure, stale submission cancellation and resize reconciliation. Hidden Vulkan windows emitted generation, extent and idle wait diagnostics.

Desktop replay at `20f49ea5b` recorded 11 popup replacements, all with a size change. Median game-thread flush was 41.450 ms and median swapchain idle wait was 0.023 ms (`Build/MonaEditorUXPolish/popup-joint-resizes.csv`). Automated arrow input remained inconclusive.

Stage 4 compared UE 5.8 FMenuStack::QueryPopupMethod, PushNewWindow, FMenuInWindow::Dismiss, FSlateViewportInfo::ResizeViewport and FVulkanDynamicRHI::RHIResizeViewport. Native menu switches now create and retire viewports. True resizes still wait for earlier work. Repeat the desktop check measuring creation, retirement and resize costs together before drawing performance conclusions.

Stage 4 Win64 Debug validation under `Build/MonaEditorUXPolish/` passed the all build (`popup-ue4-build.log`). The ordinary suite with process-local MSVC `/bigobj` passed 138 of 139 targets (`popup-ue4-all.log`), including menu lifetime, native windows and Vulkan resize in both execution modes. The unrelated DeploymentBootstrapTests macOS path prefix assertion also failed in isolation (`popup-ue4-deployment.log`). No desktop replay for this revision.

### Stage 4 menu bar follow-up

Based on `8eef8af28`. Compared UE 5.8 SMultiBoxWidget, SMenuOwner, SMenuEntryBlock and SMenuAnchor. The main frame and Commands overflow share one [menu bar](../../../Runtime/Application/MonaWidgets.md#menu-stack). Direct clicks, hover and horizontal navigation switch within that bar. Native entry supplies the first pointer position and a late owner leave preserves the popup hover.

Win64 Debug logs under `Build/MonaEditorUXPolish/`. The all build passed (`menubar-build.log`). `menubar-tests.log` passed the same ten targets as the menu stack follow-up. MonaViewportTests passed again with independent selection assertions (`menubar-nav-tests.log`). Hidden HWND tests verify extended arrow messages through GLFW. Offscreen tests cover menu navigation, entry without motion, clipping and switching across three scales. Desktop verification of physical keys and native parent-to-popup event order remains open. The earlier desktop arrow failure has no confirmed cause.

### Stage 4 submenu hover follow-up

Based on `033269e91`. Compared UE 5.8 SMenuEntryBlock::OnMouseEnter, RequestSubMenuToggle, UpdateSubMenuState and MultiBoxConstants. The [menu stack](../../../Runtime/Application/MonaWidgets.md#menu-stack) now defers hover changes to the next update and protects an established child for 500 ms when crossing a sibling toward that child. Each focus root keeps one pending row. Click and keyboard activation bypass the delay.

Win64 Debug logs under `Build/MonaEditorUXPolish/`. The all build passed (`menu-intent-build.log`). `menu-intent-tests.log` passed the same ten targets as the menu stack follow-up. Deterministic tests cover both opening directions, rapid sweeps, zero horizontal motion, stationary expiry and cancellation on child entry, leave, keyboard input, clicks or model replacement. Desktop replay remains open.

### Stage 4 menu stack follow-up

Based on `b6849292d`. Compared UE 5.8 FMenuStack::PostPush, DismissFrom, DismissInternal and SMenuAnchor. The [menu stack](../../../Runtime/Application/MonaWidgets.md#menu-stack) owns the active branch per focus root. Native and inline menus share ancestor resolution, sibling replacement, reverse dismissal and keyboard navigation. Main frame Commands overflow preserves the top-level groups. Desktop review of pointer transitions across native windows remains open.

Win64 Debug logs under `Build/MonaEditorUXPolish/`. The all build passed (`menustack-final-build.log`). `menustack-final-tests.log` passed NativeWindowModalLoopTests, MonaCoreBoundaryTests, MonaViewportTests, EditorShellTests, ContentBrowserWorkflowTests, EditorPropertyTests, EditorHostToolTests, ViewportTests, InputActionTests and SandboxGameplayTests. Offscreen checks cover three levels, hover replacement, leftward placement, ancestor invalidation, focus, cancellation and leaf activation in the shared root.

### Stage 4 native popup follow-up

Based on `5276622d9`. Compared UE 5.8 FMenuStack, FSlateApplication::AddWindowAsNativeChild, CalculatePopupWindowPosition and LocateWindowUnderMouse. [Mona popup windows](../../../Runtime/Application/MonaWidgets.md#popup-windows) share placement and pointer routing for menus, combo lists and hints. Win32 native surfaces reuse a non-activating owned window per depth. Custom hosts and unsupported platforms keep the inline path. Interactive hints and a Cocoa native backend remain open.

Win64 Debug logs under `Build/MonaEditorUXPolish/`. The all build passed (`popup-final-build.log`). `popup-final-tests.log` passed NativeWindowModalLoopTests, MonaCoreBoundaryTests, MonaViewportTests, EditorShellTests, ContentBrowserWorkflowTests, EditorPropertyTests, EditorHostToolTests, ViewportTests, InputActionTests and SandboxGameplayTests. Hidden HWND tests check owner lifetime, activation policy, passthrough and monitor work areas. Offscreen tests exercise placement, selection outside the owner at four scales and hint fallback. Visible presentation and mixed-DPI desktop replay remain open.

### Stage 4 tooltip follow-up

Based on `dcc6e3d6e`. Compared UE 5.8 SWidget, IToolTip, FSlateApplication, FSlateUser and SToolTip. [Mona tooltips](../../../Runtime/Application/MonaWidgets.md#tooltips) now separate widget metadata and physical hit resolution from per-user timing and presentation. Editor tools expose their label and active shortcut. Clipped labels disclose the full string, and Details labels include reflected help where available. The subsequent native popup follow-up extends Win32 hints beyond the owner client.

Win64 Debug logs under `Build/MonaEditorUXPolish/`. The all build passed (`tooltip-recheck.log`). `tooltip-final.log` passed MonaCoreBoundaryTests, MonaViewportTests, EditorShellTests, ContentBrowserWorkflowTests, EditorPropertyTests, EditorHostToolTests, ViewportTests, InputActionTests and SandboxGameplayTests. Offscreen checks cover delay, motion, clipping, custom content, owner changes and input isolation. Desktop review and performance measurements remain open.

### Stage 4 Content Browser follow-up

See [browser Stage 5](MonaContentBrowserPresentation.md#current-status) for macOS desktop replay and Windows offscreen coverage. Browser-owned catalog icons now inherit foreground tint. Stage 4 owns the remaining native checks below. Browser-only measurements do not qualify whole-workspace timing.

Icon follow-up based on `2b5ea5fc2`. The grid enlarged a 16-unit folder glyph to approximately 63 logical units at default zoom. Folder tiles now use size-relative shapes. Navigation, view, zoom and action controls use shared editor tools. List rows, breadcrumb separators and sort directions use catalog artwork. Import keeps its caption.

Win64 Debug logs under `Build/MonaEditorUXPolish/`. `browserIcons.log` passed ContentBrowserWorkflowTests, EditorShellTests, ViewportTests and EditorPropertyTests. `browserIconsReplay.log` repeated ContentBrowserWorkflowTests with fixed logical tile extent at four scales and grid/list pointer activation. Offline catalog byte check passed. Native visual review remains open.

Based on `5d0a28487`. Compared UE 5.8 SContentBrowser navigation and breadcrumb controls and SAssetTileItem. Both retained hosts now share [navigation, search, Import and view controls](../../../Editor/Architecture/Assets/ContentBrowser.md), a sort indicator, a selection summary and shallow horizontal tiles. The current directory supplies the import destination and the controller still checks extension permissions. The user's IME accounts for Ctrl+Space. No shortcut change.

Win64 Debug ContentBrowserWorkflowTests and EditorShellTests passed (`Build/MonaEditorUXPolish/browserPolishFinal.log`). Offscreen checks at 800 × 160 hit the filename and toolbar actions. At 800 × 420 the focused selection and 120-unit preference survive. Desktop review of both hosts, text contrast and long paths remains open.

### Stage 1 primary exit follow-up

Closing the primary previously retired only its window hierarchy. Independent toolkits kept Mona's window list populated and prevented last-window exit. UE 5.8 MainFrameHandler queues QUIT_EDITOR after approval. Durin's [MainFrame exit state](../../../../Engine/Source/Editor/MainFrame/Private/MainFrameExit.h) now requests engine exit after approval and leaves toolkit teardown to PreExit.

Win64 Debug based on `6354cc3aa`. EditorHostToolTests, EditorShellTests, EditorOperationTests and MonaViewportTests passed (`Build/MonaEditorUXPolish/exitTests.log`). The new offscreen test routes primary close with a second independent window present, cancels, retries and approves. Both windows remain registered when the exit flag is set. Desktop replay deferred by request. Recheck primary X with mesh and texture windows open, then repeat with edits and cancel the prompt.

### Stage 2 native capture replay

UE 5.8 WindowsApplication tracks WM_CAPTURECHANGED separately from Slate widget capture. Mona now forwards native loss to a still-captured widget and preserves a completed first click after GLFW releases capture. Drag cancellation remains independent. The application test sent three down/up/loss sequences and observed zero double presses before the change and one matching press/release pair afterwards.

Win64 Debug Sandbox, 200%, based on `27a168ccf`. Double-click opened Sphere and Box in the dock grid, focused Sphere in the dock list, opened SplineBox, navigated into Textures and opened TEX_StoneHead in the drawer list. Drawer grid activation refocused the same texture without duplicating windows. See `Build/MonaEditorUXPolish/` logs i1red2, i1tests (six targets), i1launcher and i1run. Closing primary with independent windows still open did not promptly exit.

### Joint walkthrough of Stages 1–5

2026-12-27, `e8737b168`, Win64 Debug Vulkan, Sandbox GrayboxStage15, Mona workspace enabled, dark theme, 60 FPS cap. Used the existing Stage 5 build and native window input. Observed the 200% primary at 800 × 500 logical and maximized, plus floating Details at 150%. Session logs in `Build/MonaEditorUXPolish/joint{,-editor}.log` cover 02:45:20–02:54:53. Normal exit, test edits undone, original configuration restored.

1. **Host (H1, F1/F2)**. With Editor Tools hidden, mesh and texture windows rendered independently. Browse and Choose opened both system pickers. Escape returned focus to the source button and destination field respectively. Leaving text edit and dismissing import returned to the primary without revealing Tools. The Stage 0 stall did not recur.
2. **Activation (I1, P0)**. Double-click Sphere or Box in the docked Engine/Models grid, including an already selected item. Only selection changed. Open and Enter launched the editors. Docked list double-click failed to focus Sphere. Drawer list double-click failed on SplineBox, the Textures folder and TEX_StoneHead. Enter navigated and opened the texture. The same double-click input maximized and restored the title bar.
   - Suspected sequence, pending event trace. GLFW can release capture on normal button up. [OnMouseCaptureLost](../../../../Engine/Source/Runtime/Mona/Private/Application/MonaApplication.cpp) forwards the notification to [LoseCapture](../../../../Engine/Source/Runtime/MonaCore/Private/Widgets/MonaWidgetRoot.cpp), which clears the click record before checking for a captor. Test down → up → WM_CAPTURECHANGED → second click through the platform adapter. Distinguish expected release from interruption and retain true capture-loss and drag cancellation tests.
3. **Footer (S1–3)**. Grid/list selection survived switching. Ctrl+A counted both volumes. Docking retained the path and selection. Escape dismissed the drawer. The mesh footer revealed the primary browser. Activity from volume and Console from primary exposed their legacy tools. Component undo appeared in status and history.
   - **P1 to isolate**. With Console open the first drawer click only dismissed Console. A second opened the drawer. Clicking disabled Open with multiple items selected also dismissed the drawer. Check popup focus and outside-click routing.
4. **Level and windows**. Picking highlighted a wall and gizmo. Outliner → floor → StaticMeshComponent showed relative transforms. Editing Generate Overlap Events and undo restored the value. Play, Pause and Stop returned to edit mode. Floating Details on the second display (480 × 640 logical) reflected PlayerStart and redocked on close. **P1** at compact size the grid showed thumbnail tops without filenames. Import in Actions required scrolling without a visible cue.
5. **Asset editors**. Sphere and Box showed distinct previews and 528/323 and 12/24 triangles/vertices respectively. Wireframe changed pixels and Stats hid the selector and overlay. TEX_StoneHead rendered at 512 × 512. Toggling sRGB changed the format and dirty marker. After closing the asset window, primary Undo reported Edit bSRGB. Reimport From File cancellation left the clean asset unchanged. Switching the 128³ Voronoi volume from XY to XZ changed the displayed slice.
   - **P1 (D1/T1)**. At default mesh width four Payload Storage labels read `Source.Geometry…`. Copy exposes the value only. Long texture setting names also clip. Provide access to full field names. White preview text loses contrast on bright pixels.
   - **P2**. Volume shows Slice 0 and Slice 1 / 128 together, with editing hints over copy-only rows. Mesh repeats its read-only state. Custom axes repeat direction names. Texture replacement started in another checkout's last-used directory.

Still open: matched before/after captures, 100% and 125%, theme and minimize/restore, input edge cases and IME isolation, restored sessions, project switching, dirty veto, import/save failures, retry, reload and long-running work. No live writes to project assets, forced fallback, GPU suite or panel CPU comparison in this run. Retain the incomplete checklists below.

### Stage 5 evidence

- Win64 Debug based on `c0bff2fd7`. Compared UE 5.8 `SDetailsViewBase::FilterView`, `SDetailSingleItemRow`, `SStaticMeshEditorViewport::PopulateViewportOverlays`, `StaticMeshEditorViewportClient`, `FTextureEditorToolkit::PopulateQuickInfo`, `STextureEditorViewport` and the Interchange plugin's `SInterchangePipelineConfigurationDialog::OnKeyDown` and scroll layout.
- [M4 host](MonaSharedToolsAndAssetEditors.md#stage-2-connect-the-retained-asset-editor-host) and D1/D2. [Details](../../../Editor/Architecture/PropertyEditing/PropertyDetailsViews.md) shares responsive columns, filters individual diagnostic fields, copies full values and skips collapsed readers. The diagnostic reader test observes zero reads collapsed, one across two unchanged open refreshes and one more after a source change. The [shared viewport](../../../Editor/Architecture/Framework/AssetEditors.md#methods-close-policy-and-hosts) accepts input through overlay text on both hit paths.
- [M4 mesh](MonaSharedToolsAndAssetEditors.md#stage-4-adopt-static-mesh-editor) and M1–3. [Inspector](../../../Editor/Guides/StaticMeshInspector.md) tests switch between two documents with independent Stats and Wireframe. The [import form](../../../Editor/Architecture/Assets/AssetImportFramework.md) test exercises 560 × 340, invalid axes, Escape, duplicate submission, permission loss, save and reveal, retirement and a destination occupied after admission. A failed write keeps the original error and blocks another import. F1/F2 still need native picker and focus replay.
- [M4 texture](MonaSharedToolsAndAssetEditors.md#stage-3-adopt-texture-editor) and T1. Both texture types use structured source and payload diagnostics. Tests cover view policy, tab changes, undo, volume reload, build retry and keyboard dismissal of Source. Verify replacement file picker cancellation and build feedback in a real window.
- `Build/MonaEditorUXPolish/s5verified.log` passed 19 targets including the CPU-side MonaViewportTests, ViewportTests, MonaCoreBoundaryTests, InputActionTests, SandboxGameplayTests, NativeWindowModalLoopTests, EditorPropertyTests, StaticMeshTests, SceneImportTests, FileDialogContractTests and MaterialEditorInteractionTests. After the final texture change `s5texture.log` repeated the other eight successfully (AssetEditorFamilyTests, TextureTests, TextureImportWorkflowTests, AssetDetailCustomizationTests, EditorHostToolTests, EditorOperationTests, EditorShellTests and ContentBrowserWorkflowTests). `s5finalbuild.log` passed the incremental all build.
- Desktop verification followed in the joint walkthrough above. StaticMeshSceneVulkanTests, R1 investigation and matched panel CPU measurements remain open. No M5 readiness claim.

### Stage 4 evidence

- Win64 Debug, changes based on `80445b816`. The [document well](../../../../Engine/Source/Editor/DurinEd/Private/Widgets/DocumentTabWell.cpp) shares tab and close controls with docking. It pages around the active key and offers all paths and Copy active path in Documents. Close still goes through toolkit admission. No asset document becomes a dock-layout key.
- The [style inventory](../../../Editor/Design/MonaEditorStyle.md#workspace-and-docking) reuses Dock, Heading, Caption, Shortcut, Tool, CheckedTool, Separator, TableRow, Splitter and the existing close icon. Status, Alert and OverlayText complete the text roles. [Command overflow](../../../Runtime/Application/MonaWidgets.md#layout-and-publication) uses measured slots for Level menus and texture actions. The grid follows list active and inactive selection policy. [Window placement](../../../Editor/Architecture/Framework/AssetEditors.md#methods-close-policy-and-hosts) fits the focused display and keeps persisted layout data intact.
- Automated checks cover eight equal-name assets in one editor, keyboard selection and close by identity, Details search focus across repaging, compact overflow navigation, mixed-script ellipsis, icon fallback and independent close hits at 100%, 125%, 150% and 200%. A hidden native test queries minimum tracking sizes on available Windows displays.
- Final Win64 Debug coverage in `Build/MonaEditorUXPolish/`. `s4verified.log` passed EditorShellTests, AssetEditorFamilyTests, EditorOperationTests, EditorHostToolTests, ViewportTests, EditorPropertyTests, MonaCoreBoundaryTests, SceneImportTests, TextureImportWorkflowTests, SandboxGameplayTests, NativeWindowModalLoopTests, InputActionTests and AssetDetailCustomizationTests. The grid assertion counted the folder tree as well. After scoping it to the grid and asserting both brush counts, `s4grid.log` passed ContentBrowserWorkflowTests. `s4all.log` passed the incremental all build for shared styles and native window definitions.
- No editor launch, desktop interaction, new screenshots or performance measurements. The Stage 0 capture comparison, macOS behavior and full interactive matrix remain open. Review W2 and V2 before visual sign-off.

### Stage 3 evidence

- Win64 Debug, changes based on `6c6f251a8`. [MainFrame](../../../Editor/Architecture/Framework/WorkspaceFramework.md#editor-host-presentation) reserves the bottom row outside the browser overlay. The primary and [standalone toolkits](../../../Editor/Architecture/Framework/AssetEditors.md#methods-close-policy-and-hosts) use the same command bindings and host state. Standalone messages describe the current texture or mesh. Global tools still have one owner.
- The [drawer](../../../Editor/Architecture/Assets/ContentBrowser.md#panel-and-presenter-lifetime) defers dismissal during a drag, pending command or modal edit. Explicit close restores a live focus target. Switching tools and clicking outside preserve the new destination. Active status tasks survive replacement feedback without relying on history. Slow-task and notification cancellation revalidate their distinct targets.
- `Build/MonaEditorUXPolish/s3final.log` passed all 12 targets (EditorShellTests, EditorHostToolTests, EditorOperationTests, AssetEditorFamilyTests, ContentBrowserWorkflowTests, ViewportTests, EditorPropertyTests, InputActionTests, SandboxGameplayTests, MonaCoreBoundaryTests, TextureImportWorkflowTests and SceneImportTests). `s3build.log` passed the incremental all build for shared interface coverage.
- No launch, desktop replay or performance sample at the user's request. Replay the checklist below on Windows. At this checkpoint Console and Activity opened Editor Tools. [M4 Stage 1](MonaSharedToolsAndAssetEditors.md#stage-1-evidence) subsequently delivered both opt-in presenters.

### Stage 2 evidence

- Win64 Debug, changes based on `cd0bbe705`. GLFW supplies individual presses. The [window root](../../../Runtime/Application/MonaWidgets.md#input-and-cancellation) pairs them once. The [browser](../../../Editor/Architecture/Assets/ContentBrowser.md) checks item identity on release so a second-press drag can cancel Open. The [Outliner](../../../Editor/Architecture/LevelEditing/ViewportEditing.md#retained-world-outliner-window) handles actor focus and folder expansion. Viewport picking receives the flag on press.
- `Build/MonaEditorUXPolish/s2-retest.log` passed MonaCoreBoundaryTests, ViewportTests, InputActionTests, ContentBrowserWorkflowTests, EditorShellTests, AssetEditorFamilyTests, EditorPropertyTests and SandboxGameplayTests. `s2-build.log` passed the incremental all build for shared input ABI coverage.
- Automated navigation checks did not reproduce the arrow-key issue. Leave I3 open for interactive replay. No editor launch or desktop interaction this stage at the user's request. Native macOS behavior remains unverified.

### Stage 1 evidence

- Win64 Debug, changes based on `00a24b9eb`. The [editor tick](../../../Editor/Architecture/Framework/WorkspaceFramework.md#mainframe-ownership) advances retained panels, docking and native browser operations before rendering. The [asset subsystem](../../../Editor/Architecture/Framework/AssetEditors.md#methods-close-policy-and-hosts) resumes approved closes and updates native windows. Immediate rendering consumes only legacy presenters. Host permissions are checked again before saving.
- Final automated run under `Build/MonaEditorUXPolish/`. `s1ctests.log` passed all 11 targets (EditorOperationTests, EditorHostToolTests, EditorShellTests, AssetEditorFamilyTests, ContentBrowserWorkflowTests, StaticMeshTests, TextureTests, TextureImportWorkflowTests, SceneImportTests, MaterialEditorInteractionTests and FileDialogContractTests). `s1cbuild.log` passed the incremental all build for shared toolkit and extension ABI coverage. Tests exercise tick without drawing, suppression of native draws, close cancellation, failed save and discard, phase isolation, retired registration, permission loss and resumed import.
- Intermediate live run (`stage1-live.log`, Sandbox, Vulkan, 200%). With Tools hidden, restored TEX_StoneHead showed pixels and a Details change marked it dirty. Closing the tab preserved the dirty package. Browse source → Escape → Cancel closed the native mesh import on one click. Enter on GrayboxPawn opened the inspector with geometry visible before and after minimize/restore. No Tools window appeared. Primary exit listed the test package. Cancel returned to the workspace and a second exit without saving succeeded. Restored the four changed settings files byte-for-byte. Captures are `s1texture`, `s1main`, `s1import`, `s1picker`, `s1cancel`, `s1mesh`, `s1restore` and `s1prompt` JPEGs.
- After the walkthrough, hiding Tools was strengthened to detach its draw callback and reveal now reattaches it. Visibility requests moved ahead of backend sampling. Repeat H1 on the final build with Tools hidden, minimized and visible. Check explicit reveal, legacy prompts, PIE and project retirement with work pending. The live run above predates that change and does not prove zero callback dispatch. No timing or forced fallback qualification.

### Stage 0 walkthrough

Win64 Debug Vulkan, Sandbox, GrayboxStage15. Local evidence under `Build/MonaEditorUXPolish/` includes 39 JPEGs (stems below), logs and a disposable fixture. Evidence stays outside Git. Replay with the [editor workflow](../../../Agents/BuildAndRun.md) and disposable workspace settings.

- **Primary** (`primary.log`, 24000 tick cap). Start with Tools hidden at 200%, maximized, then restore to a 640 × 360 logical client. Dock the drawer at compact width and maximize again.
- **Fractional** (`fractional.log`, 13000 ticks). Start at 1600 × 1000 physical pixels. The local `fixture.py` probe supplied 1.5 in Mona window geometry only. This checks fractional layout, not an OS DPI transition. After world synchronization open GrayboxPawn, TEX_StoneHead and VT_Cloud_Base_Voronoi_128 through the asset subsystem. Also open an unsaved tetrahedron named `UX_MultiLOD_Collision_ReadOnly_Inspection_0123456789` under /Game/Models. Use four triangles at LOD0, one at LOD1, triangle collision from LOD0 and a completed build without derived-data persistence. Both runs exited successfully. Temporary LevelEditor and Mona changes were restored and rebuilt (`restored-build.log`). Saved settings were restored.
- **Fallback** (`legacy.log`, `control.log`). On restored code set `DURIN_FORCE_IMGUI=1` with Sphere and the three project assets restored. Compare the footer, Actor hierarchy and browser activation. See R1 before repeating.

| IDs and owner | Action and expected outcome | Observed result and remaining checks |
| --- | --- | --- |
| H1, S3, F2 · MainFrame, ContentBrowser, StaticMeshEditor | Actions → Import → Static Mesh. Browse source, Escape, hide Tools while leaving the form open, then Cancel once. Only the form should own the picker and cancellation should dismiss it. | Picker cancellation returned to the unchanged form (checked). Tools surfaced on open. After hiding Tools, Cancel left the focused form visible for seconds. Revealing Tools dismissed it without another click (`openimport`, `form`, `pickerreturn`, `cancel`, `resume2`). No write attempted. Failure, duplicate import, permission change and dirty close require isolated fixtures. |
| H1, I1–I2 · DurinEd, Mona, ContentBrowser | Double-click /Engine/Models/Sphere in drawer grid, press Enter, then double-click Box in docked Details list. Expect each activation to open or focus one matching asset. | Both double-clicks selected only. Enter opened Sphere and also exposed Tools (`double`, `enter`, `listdouble`). In fallback GrayboxPawn double-click brought its existing window forward. Reorder between clicks cannot establish wrong-target activation until a gesture exists. |
| I3 · ContentBrowser | Right-click GrayboxPawn, Escape, switch views, navigate and extend selection. | Context dismissal and selection retention checked. Ctrl+A then right-click preserved both items (`context`, `esc`, `switchlist`, `all`, `multiright`). Right/End and Up/Shift+Up showed no change (`end`, `shiftup`). Verify actual key delivery and focus with direct input before classifying. Rename, drag and history need dedicated sequences. |
| I4, D2, V2 · LevelEditor, PropertyEditor | Double-click Graybox_Floor, switch Inspect from Actor to DStaticMeshComponent. Expect discoverable focus and readable properties. | Selection and property switch checked. No visible camera change. Mona showed a selector where fallback showed a component tree and Add. Overlap label clipped (`actor`, `component`). Verify mode-specific focus and spline input separately. Editing and undo need a disposable transaction. |
| S1–S2, W2, V2 · MainFrame | Find the footer, open drawer, dock with Sphere selected, switch views and maximize. Expect one usable browser and recoverable layout. | Only top drawer action in Mona. Fallback had bottom controls. Selection survived transfer, compact grid cut thumbnails and list showed no usable row. Tabs stayed stacked after maximize (`main`, `drawer`, `compactdrawer`, `dock`, `list`, `docked`). Distinguish explicit dock persistence from automatic compaction before changing saved layout. Actions required scrolling past a clipped row (`actions`, `imports`). |
| W1–W2, D1–D2, M1–M3 · DurinEd, StaticMeshEditor | Compare GrayboxPawn and the fixture. Frame, select statistics LOD1 and toggle wireframe. Expect visible geometry and distinct statistics and collision sources. | First pixels and framing checked. GrayboxPawn showed 24 vertices, 12 triangles and 11 collision diagnostic lines despite no collision. Long identity repeated and clipped. LOD1 showed 3 vertices and 1 triangle while geometry stayed at LOD0 and collision retained 4 triangles. Wireframe worked with poor contrast (`gray`, `multi`, `lod1`, `lodwire`). Separate windows do not cover many tabs, duplicate names or per-tab restore. Capture loss, resize recovery, filtered expansion and idle reads need targeted tests. |
| T1, V2 · TextureEditor | Inspect 2D and volume at fractional scale. Expect readable controls matching displayed pixels. | Pixels checked for 512² / 10 mips and 128³ / 8 mips. Max Resolution clipped, path and readiness repeated, Slice 0 paired with 1/128 and informational text carried editing help (`texture`, `volume`). Check indexing conventions before changing values. |
| R1 · RHI investigation | In fallback select the floor, open the bottom browser and activate GrayboxPawn. Expect the restored session to stay usable. | One break after activation at `RHICommandList.cpp:269`, `ExecuteBeginGPUSubmission` on serial translation (0x80000003, `crash.txt`, crash ID `DurinEditor-20261226T163540.784Z-66072`). A separate 1800-tick no-input control passed. The stack establishes neither a UI cause nor repeatability. |

### M4 handoff

[Shared Tools and Asset Editors](MonaSharedToolsAndAssetEditors.md) retains its adoption gates. Use these results when updating that plan.

| M4 stage | Reusable evidence and outstanding work |
| --- | --- |
| 0 | The [M4 inventory and replay set](MonaSharedToolsAndAssetEditors.md#stage-0-replay-set) now cover command routing, close paths and comparison budgets. Use the [M4 adoption checks](MonaSharedToolsAndAssetEditors.md#adoption-checks) to select measurements. |
| 1 | UX owns footer and focus routing. M4.1 delivered both bodies. M4.3 owns default adoption and joint toast replay. |
| 2 | Reuse `FMonaAssetEditorToolkit`. The joint replay did not reproduce H1. Keep hidden-host servicing covered. M4 still needs rollback, generation, dirty veto, reload, project switch and teardown proof. |
| 3 | Both texture kinds displayed pixels. Verify both browser routes, async failure/retry, save, replacement and reopen. |
| 4 | Native inspector displayed collision and multiple statistics LODs. Verify material reveal, narrow layout, missing resources, reload and close with work pending. |

## Goal

A user can open a folder, inspect a texture or mesh, switch documents, find progress or errors and return to the same selection without hunting through another window. Common behavior belongs to reusable controls and the owning host. Asset types supply commands, data and preview behavior.

This plan covers polish and parity for existing workflows under the [feature freeze](../../../Roadmaps/MonaRetainedEditorUI.md#feature-freeze). It feeds M4 and precedes M5. Respect the current platform defaults, supported fallback routes, [deferred browser qualification](../../../Roadmaps/MonaRetainedEditorUI.md#deferred-m3-qualification) and existing retirement gates. Material graphs, new mesh editing features, forced render LOD, new asset operations and removal of legacy presenters are outside scope.

## Issue inventory

The original 19 findings and probes are joined by H1 and R1. Probe rows describe the remaining test scope. See the walkthrough above for partial results. Priority reflects the impact if reproduced. P0 blocks a common workflow or its only visible feedback. P1 affects efficiency, readability or recovery. P2 covers consistency after the workflow works.

| ID | Priority and evidence | Current behavior and consequence | Stage |
| --- | --- | --- | --- |
| H1 | P0 partial | Hidden Tools picker cancellation and asset open passed live. Remaining host states are listed in Stage 1. | 1 |
| R1 | P0 observed once | Forced fallback hit a GPU submission assertion. Blocks fallback qualification and retirement decisions. Investigate independently of H1. | Separate RHI investigation |
| I1 | P0 passed live | See Stage 2 native capture replay for grid, list, navigation and existing-window focus. | 2 |
| I2 | P0 automated | Publication changes clear the pressed key. Tests cover changed targets, sorting, selection loss and dragging. Check filtering, deletion and recycling during live use. | 2 |
| I3 | P1 partial | Check right-click target versus multi-selection, Enter, arrows, range selection, rename, Escape, drag cancellation, Back/Forward and keyboard focus after reveal. Include folder tree, search field and background. Existing handlers need parity checks. | 2 |
| I4 | P1 partial | Retained viewport samples now carry the second press. Outliner actor focus and folder expansion have automated coverage. Check live picking and component-tree behavior separately. | 2 |
| S1 | P0 automated | The [primary shell](../../../../Engine/Source/Editor/MainFrame/Private/Workspace/WorkspaceShell.cpp) reserves the footer. The [status bar](../../../../Engine/Source/Editor/DurinEd/Private/Widgets/StatusBar.cpp) exposes drawer commands, unread count, current work and cancellation. Check desktop layout and scaling. | 3 |
| S2 | P1 partial | The same browser moves between dock and drawer. Escape, popup focus, return target removal and compact overflow have automated coverage. Check native focus transitions in the live host. | 3 |
| S3 | P0 partial | Hide Editor Tools, start and fail a task, open a dirty document, request close and switch native windows. Trace where progress, errors, Save/Discard/Cancel and console focus land. Check lost prompts, duplicate notifications and an inaccessible owner. | 3 |
| W1 | P1 automated | [Shared toolkit](../../../../Engine/Source/Editor/DurinEd/Private/Toolkits/MonaAssetEditorToolkit.cpp) now owns the common tab well, toolbar surface and status strip. New native tools fit the focused display work area. | 3–4 |
| W2 | P1 partial | Equal names, overflow, key-based close and Details focus have automated coverage. Replay dirty and read-only presentation, splitter limits, reopen, reset, minimize, monitor changes and package replacement. | 4 |
| V1 | P2 partial | [EditorStyle](../../../../Engine/Source/Editor/EditorStyle/Private/EditorStyle.cpp) now supplies shared status, alert and overlay roles. Recheck dense rows and asset-specific spacing in the Stage 5 pass. | 4–5 |
| V2 | P1 probe | Check hover, selection versus keyboard focus, disabled/read-only contrast, error visibility, icon labels, clipped text, tooltip access, menu placement and hit bounds at different scales. Include Level toolbar, docking, splitters, Outliner and component tree. | 4 |
| D1 | P1 confirmed | [DetailTextRows](../../../../Engine/Source/Editor/DurinEd/Private/PropertyEditor/DetailTextRows.cpp) joins a category's label/value pairs into one multiline text block. Individual values lose column alignment and independent search targets. [MDetailsViewBase](../../../../Engine/Source/Editor/DurinEd/Private/PropertyEditor/MDetailsViewBase.cpp) already has columns, search, expansion and custom refresh. | 5 |
| D2 | P1 probe | Measure long paths, empty categories, category search and expansion restoration, oversized values, stale error text and scroll retention. Trace custom text readers while collapsed and idle before changing refresh policy. Include Actor and Component edits, undo and reference picking. | 5 |
| M1 | P1 confirmed | [Mesh toolbar](../../../../Engine/Source/Editor/StaticMeshEditor/Private/FStaticMeshEditor.cpp) repeats the full object path in [Details](../../../../Engine/Source/Editor/StaticMeshEditor/Private/StaticMeshDetails.cpp). A permanent mouse help line takes preview height. Statistics selection can be confused with switching rendered geometry. | 5 |
| M2 | P1 confirmed | Asset, LOD Statistics, Material Slots and Collision start expanded. A mesh without collision still shows zeros, BVH counts, bytes, cooker/schema and revision checks. Payload Storage already starts collapsed. The useful summary is hard to scan. | 5 |
| M3 | P1 probe | Verify framing, wireframe, orbit, pan, wheel, capture loss, error/retry, per-tab state and first real pixels after resize or restore. An earlier blank viewport was fixed in `17f6bffe4`. Input success alone cannot prove presentation. | 5 |
| T1 | P1 confirmed | [Texture toolbar](../../../../Engine/Source/Editor/TextureEditor/Private/Workspace/TextureWorkspace.cpp) puts Save, Refresh/Retry, Cancel Build, both reimport actions and an ellipsized build/path label in one row for 2D. A separate error label and preview caption compete for space. Verify long filenames and volume controls. | 5 |
| F1 | P1 confirmed | [Mesh import](../../../../Engine/Source/Editor/StaticMeshEditor/Private/Import/StaticMeshImportDialog.cpp) uses a separate non-modal native window, fixed initial size and one ellipsized status line. Host callbacks control import and save. Do not assume a browser-local overlay can own a long-running import. | 5 |
| F2 | P0 partial | Test the system picker, manual destination, invalid custom axes, path length, narrow window, duplicate invocation, Play transitions, host retirement and save failure. Confirm users can read the full reason and recover without a stale or duplicate write. | 5 |

## UE 5.8 comparisons and ownership

Paths below are relative to `Engine/Source` in the local UE 5.8 source tree. Use the named responsibilities when adapting to Durin. Keep the [module boundaries](../../../Workspace/CodeModules.md) and [workspace ownership](../../../Editor/Architecture/Framework/WorkspaceFramework.md).

| UE reference | Durin decision |
| --- | --- |
| `Runtime/Launch/Private/LaunchEngineLoop.cpp` `GEngine->Tick` and separate Slate tick phases, `Editor/UnrealEd/Private/Toolkits/SStandaloneAssetEditorToolkitHost.cpp` `BringToFront`, `AssetEditorToolkit.cpp` `OnRequestClose` | Drive editor operations from the editor tick. Use the owning host for focus and close requests. A separate tool window's paint callback must have no role in native workspace lifetime. |
| `Runtime/ApplicationCore/Private/Windows/WindowsApplication.cpp` mouse messages, `Runtime/Slate/Private/Framework/Application/SlateApplication.cpp` `ProcessMouseButtonDoubleClickEvent`, `Runtime/Slate/Public/Widgets/Views/STableRow.h` `OnMouseButtonDoubleClick` | ApplicationCore supplies device and platform policy. Mona normalizes native input once. MonaCore routes the event through existing hit, focus and capture paths. A row resolves its current item and may defer unhandled activation to tree expansion. No browser timer or asset reference in runtime. |
| `Editor/ContentBrowser/Private/SAssetView.cpp` `OnListMouseButtonDoubleClick` and the list, tile and column bindings | UE dispatches the clicked item after eligibility checks. ContentBrowser maps a stable item key to the existing selection intent and `EBrowserCommand::Open`. Preserve provider checks and the separate keyboard selection contract. |
| `Editor/SceneOutliner/Private/SSceneOutliner.cpp` and `ActorBrowsingMode.cpp` | The Outliner delegates actor focus to the editing mode. Reuse LevelEditor focus and tree expansion policy outside the generic row. |
| `Editor/StatusBar/Private/StatusBarSubsystem.cpp` `MakeStatusBarWidget`, `Editor/StatusBar/Private/SStatusBar.cpp` `RegisterDrawer`, `MakeProgressBar`, `DismissDrawer` | MainFrame owns active-window routing, notification and console adapters, drawer coordination and focus return. DurinEd owns reusable status presentation and host-facing contributions. Bind per window and release registrations on close. No MainFrame dependency from DurinEd. |
| `Developer/ToolWidgets/Private/SWidgetDrawer.cpp` `OnGlobalFocusChanging` and `UStatusBarSubsystem::OnContentBrowserDismissed` | Keep the menu anchor and active interaction in scope. Restore the previous weak target only on explicit dismissal without another destination. |
| `Editor/UnrealEd/Private/Toolkits/SStandaloneAssetEditorToolkitHost.cpp`, `AssetEditorToolkit.cpp` `GetStatusBarCreationOptions` and `RegenerateMenusAndToolbars` | The shared toolkit supplies named slots, commands, status options, active document and layout reset. Preserve subsystem activation, history and close admission. Asset modules contribute only supported content. |
| `Editor/EditorStyle/Private/StarshipStyle.cpp` `SetupViewportStyles` and `Editor/PropertyEditor/Private/SDetailsViewBase.cpp` `FilterView`, `SaveExpandedItems`, `RestoreExpandedItems` | Extend [typed editor roles](../../../Editor/Design/MonaEditorStyle.md) and existing Details filtering and expansion. Keep data validity, transaction lifetime and refresh in PropertyEditor. |
| `Runtime/Slate/Private/Widgets/Docking/SDockTab.cpp`, `Framework/Docking/SDockingTabWell.cpp` and `Runtime/SlateCore/Private/Styling/StarshipCoreStyle.cpp` | Share the foreground frame, active indicator and close artwork. Constrain uniform tab widths and keep ownership and drag behavior outside the base control. |
| `Runtime/Slate/Private/Framework/MultiBox/SClippingHorizontalBox.cpp` and `Runtime/SlateCore/Private/Widgets/SWindow.cpp` | Reserve measured overflow space before omitting lower-priority controls. Resolve the preferred work area before applying logical client limits. |
| `Editor/StaticMeshEditor/Private/SStaticMeshEditorViewport.cpp` `PopulateViewportOverlays`, `PopulateOverlayText`, `StaticMeshEditorViewportClient.cpp` LOD and triangle text, `Editor/TextureEditor/Private/TextureEditorToolkit.cpp` `PopulateQuickInfo`, `Widgets/STextureEditorViewport.cpp` `Construct` | DurinEd provides reusable viewport overlay and toolbar placement. Asset modules supply summaries, warnings and actions. Keep camera, upload, render resources, selection and compilation with their current owners. |

## Dependencies and risks

- **Event identity.** GLFW supplies button edges and grid indices can change between clicks. A browser-local time check could open the wrong object. Prove the runtime event contract and item-key check together before extending other surfaces.
- **H1 dispatch.** At Stage 0 the hidden Tools early return skipped both native toolkit and import updates. Keep the [browser phases](../../../Editor/Architecture/Assets/ContentBrowser.md#panel-and-presenter-lifetime) distinct during subsequent input and footer changes.
- **R1 isolation.** Compare empty and restored sessions with and without pointer activation, varying thumbnail and live preview load. Trace submission boundaries across translation. Preserve the dump and keep this independent of native host and input work.
- **Adoption order.** M4 Console and Activity integration depends on the invalidation handoff. Independent input fixes, style inventory and host contracts may proceed. Defer retained panel adoption to its owner and keep the existing command route usable in the meantime.

## Implementation Stages

### Stage 0: Reconcile ownership and capture the current experience

Entry requires the current Windows editor and the UE references above. Source comparison can proceed independently of rendering work.

- [x] Trace I1, S1, W1, D1 and M1–M2 to the owning paths. Record the existing command, drawer, style, preview and property infrastructure above.
- [x] Reconcile M4 Stages 0–4 with the current toolkit and [browser lifetime](../../../Editor/Architecture/Assets/ContentBrowser.md#panel-and-presenter-lifetime). Record which adoption gates still lack proof. Assign the shared footer here and Console/Activity bodies to M4. Keep [invalidation Stage 6](MonaSlateInvalidation.md#stage-6-verify-parity-and-release-the-m4-dependency) as the existing prerequisite for M4 panel migration.
- [x] Record a current-build walkthrough of the primary window with Editor Tools hidden, browser drawer and dock, Actor and Component Details, a texture, volume, GrayboxPawn, a mesh with several LODs and collision, and the import form. Compare the existing immediate presentation where available. Capture normal and compact widths, one fractional scale and a long asset name.
- [x] For each probe record steps, expected and actual behavior, impact, owner and a screenshot or trace when reproducible. Mark clean cases as checked. Triage additional issues against the same IDs or add explicit scope. Identify which host owns modal prompts and what happens when a picker steals focus.
- [x] Decide any remaining behavior that changes the existing workflow with the owner before implementation. Default to a non-modal import window with one owner, one browser session and explicit per-window footer capabilities. Record a blocker with evidence, impact, recommended resolution and the work that can proceed independently.

Exit when every probe has a disposition or an explicit reproduction blocker, M4 handoffs are recorded and the initial comparison set can be replayed.

### Stage 1: Decouple Mona workspaces from ImGui drawing

Depends on H1. The editor must be able to skip the entire ImGui draw callback while native workspaces and pending operations remain usable.

- [x] Trace `DEditorEngine` → `TickMainFrame` against Mona event dispatch, widget update, rendering and teardown. Establish one editor-thread service phase per frame before presentation. Document safe points for mounting, commands, completion and deferred removal, including reentrant picker and close callbacks.
- [x] In DurinEd separate toolkit advancement and focus from immediate presentation. Move native mount, edit finalization, visible refresh and minimized preview suspension out of `FMonaAssetEditorToolkit::OnDrawToolkit`. Keep registration, active toolkit, transactions and close admission with existing owners. MainFrame routes activation to the actual host. Only an immediate destination needs Tools revealed.
- [x] Split ContentBrowser host extension lifetime and advancement from ImGui presenter submission. Keep one registration per operation across drawer dismissal and dock changes. StaticMeshEditor consumes picker, cancel, completion and save requests once on the host tick. Revalidate owner, generation, project and mutation permission after a picker returns and before committing. Retire stale requests safely.
- [x] Route native close requests through the existing decision queue independently of drawing. Present required Save/Discard/Cancel decisions on a live owning surface, restore focus after dismissal and honor veto. Preserve legacy prompts for legacy owners. Keep non-modal import and reject duplicate requests. Do not move writes into input callbacks.
- [x] Only then remove unconditional Tools reveal from native opens. Preserve explicit Tools, legacy Material Editor and forced fallback. Audit all toolkit and browser extension consumers, update the owning contracts and remove duplicate advancement from draw paths.
- [ ] Run host, shell, asset family, browser and import tests with ImGui drawing omitted and enabled. Count mounts, dispatches, finishes, close decisions and releases. Replay H1 with Tools hidden, minimized and visible, including restored sessions, picker Escape, cancel, failure, PIE permission loss, project switch and shutdown. Verify native texture and mesh pixels, focus, Details refresh and minimized preview suspension.

Exit when native open, focus, update, cancel and close work with zero ImGui draw calls and no unsolicited Tools window. Showing Tools must neither flush a backlog nor duplicate work. Track R1 separately and leave fallback parity open until investigated.

### Stage 2: Restore pointer activation and predictable input

Depends on Stage 1 host dispatch and the Stage 0 input traces. Start with I1–I2. Handle I3–I4 only where reproduced.

- [x] Supply one double-click path for GLFW and direct tests. Use platform time and movement tolerances with a documented fallback, consistent coordinate units and injectable event time. Scope recognition to window, pointer and button. Clear stale state on focus loss, drag, capture cancellation and destruction. Avoid duplicate down, release and double-click delivery.
- [x] Preserve press, deferred selection and drag rules. Resolve the hit item by stable key across both clicks, including recycled rows. Route an eligible unmodified primary double-click to activation once in grid and list. Keep expanders, inline editors, modifiers, disabled items and context menus independent. Do not reinterpret a secondary click as Open.
- [x] Assert folder history and provider command counts and identity in grid and list. Exercise timing, distance, changed items, triples, modifiers, blocked items, drag, capture loss, selection changes and reordered publications.
- [x] Test Outliner focus and expansion, one-shot viewport input and gameplay input regressions.
- [ ] Replay folder navigation, texture and mesh opening, existing-editor focus, Enter and Open button consistency, blocked assets, empty space, different windows, filtered or deleted items and recycled rows in drawer and dock with both layouts.
- [ ] Recheck tree expansion, Details editing, viewport picking and gameplay pointer input interactively. Revisit keyboard focus and range selection from I3.

Exit when each eligible gesture reaches the right command exactly once and cancelled or ineligible gestures issue none. No per-panel click clock or new domain command remains.

### Stage 3: Restore a persistent footer and coordinate drawers

Depends on Stage 1 host dispatch and Stage 2 focus contracts. Build the footer separately from the M4 panel bodies.

- [x] Extract presentation-neutral status and action data from the existing notification, unread and task sources. Keep one consumer for streams and one command route for menu, keyboard and footer. Bind to the active host through a narrow registration lifetime.
- [x] Reserve a persistent bottom row below the primary dock area. Place the drawer above it. Show Content Drawer, Console, unread count, status/progress and Activity access with compact overflow. Remove redundant top-level shortcuts only after the corresponding entry is reachable. Reuse the current drawer projection, selection, history, focus and dock transfer.
- [x] Give standalone toolkit hosts an optional status area via DurinEd. Bind document messages locally and route global actions through the registered owner. Do not instantiate a second browser, notification manager or console. Preserve an explicit route to existing tools during migration.
- [x] Cover compact and regular footer commands, unchanged snapshot reuse, status task replacement and cancellation, popup and search Escape order, live and removed focus targets and document status placement in automation.
- [ ] Replay drawer switching, Escape, focus return, outside click, drag, picker and popup focus, dock/undock, float closure, PIE, workspace rollback, shutdown and a dirty close veto with the live footer. Verify both global routes from standalone windows. Reconcile Console and Activity with [M4.3](MonaMacOSWorkspace.md#stage-2-adopt-common-project-defaults) before claiming retained-only access.

Exit when the footer stays visible without covering content, each action targets one host, one task produces one status stream, and closing a drawer restores a live focus target. Record any temporary legacy destination as an open integration gate.

### Stage 4: Unify editor appearance and window behavior

Depends on the Stage 3 host slots. Apply shared changes to one representative surface first, then migrate affected callers.

- [ ] Complete the native Content Browser replay transferred from [browser Stage 5](MonaContentBrowserPresentation.md#current-status). On Windows capture the same Metal grid and list in drawer and dock, Dark and Light at 100% and 125%. Switch appearance live with a selection, dock, close and reopen. Check history, search and clear, filter clicks, menu Escape, keyboard focus return, drag and single activation. On Windows and macOS verify Ctrl+wheel with zoom locked and unlocked in both hosts, bottom-button activation and popup pointer selection including Redirectors. Use disposable content for import destination and permission loss. Record platform-specific results separately from retained input tests.

- [x] Inventory existing EditorStyle tokens and icons. Define only missing roles for document tabs, tool groups, separators, compact actions, status text, alerts, section headings and viewport overlays. Give hover, pressed, focus, active, dirty, disabled, read-only and error states distinct visual treatment and non-color cues.
- [x] Replace ad hoc tab markers with a shared document strip. Keep the active item visible, disambiguate equal names on demand and provide overflow and reachable close controls. Preserve subsystem keys, close veto and editable text focus. Reuse compatible dock behavior where lifetimes agree.
- [x] Establish responsive command groups, overflow priority, readable labels, full-value disclosure and keyboard help. Correct placement and minimum sizes against the work area without overwriting saved layouts.
- [ ] Review primary and floating Level surfaces, toolbar, Outliner, component tree, browser grid/list, Details and both toolkits against matched captures. Confirm selected rows remain legible when focus moves. Check theme changes, keyboard traversal and cross-monitor scaling without restarting. Verify long paths, mixed-script labels, disabled controls, dense rows, scaled hit targets and splitter behavior against the Stage 0 captures.

Exit when common controls consume the same typed roles, compact layouts retain all essential commands and the comparison set has no unexplained clipping, overlap or unreachable focus.

### Stage 5: Simplify asset editors and verify the complete workflow

Depends on Stages 1–4. Finish each asset type before starting another. Preserve the existing [import contract](../../../Editor/Architecture/Assets/AssetImportFramework.md).

- [x] Give diagnostic data structured label/value rows with stable identity, matching search terms, aligned values and full-value access. Preserve expansion across filtering and object changes where applicable. Keep existing edit and undo semantics. Bound expensive reads to relevant visible or searched data and invalidate on actual source changes.
- [x] **Static mesh.** Keep the name in the document strip and reveal the path on demand. Group frame, wireframe and statistics controls with the viewport. Show selected statistics LOD, triangles and vertices in a compact hideable overlay. Explicitly distinguish the statistics sample from rendered geometry. Move navigation help out of the permanent bottom row.
- [x] **Mesh Details.** Prioritize bounds, material slots and collision mode. Collapse empty collision into a short summary. Put resource revision, CPU residency, BVH, byte counts, cooker/schema, payload identity and build history behind searchable advanced sections. Surface actionable failures even when their section is closed. Keep the inspector read-only.
- [x] **Texture.** Group Save and source actions by context, keep live build/cancel/retry feedback visible and reserve preview controls for zoom, channels, mip, axis and slice. Remove repeated identity and status text.
- [ ] Replay the native workflow for 2D and volume, editable and view-only, retry, reimport cancellation, undo, tab changes and reload.
- [x] **Import.** Support compact sizes, custom axes, full errors, source and destination browsing, keyboard cancellation and focus return. Recheck permission at import and save. Test invalid input, duplicate requests, Play while compiling, successful save/reveal, failure and host retirement in an isolated mount.
- [x] Update the owning style, workspace, browser and import contracts and link automated evidence to the corresponding M4 gates.
- [ ] Finish the native acceptance matrix below, including system picker focus return and the Stage 1–4 deferred checks. Report remaining blockers before Material Editor work.

Exit when common workflows pass, advanced data remains discoverable, and each P0/P1 item is fixed, disproved or explicitly accepted with a named follow-up. Do not claim M5 readiness while M4 prerequisites remain open.

## Acceptance and evidence

Use [build guidance](../../../Agents/BuildAndRun.md) and [test selection and reuse](../../../Agents/Testing.md#choose-execution). Select affected targets per change. A change to shared input or style headers that cannot be bounded by consumer analysis requires a full build because both editor and game surfaces consume them. Retain passing evidence for unchanged inputs.

| Risk | Coverage and observable result |
| --- | --- |
| Pointer and focus | `MonaCoreBoundaryTests`, `ViewportTests`, `ContentBrowserWorkflowTests` and the affected game input consumers. Assert selected key, command count, focus and capture after each sequence. |
| Host and property lifetime | `EditorShellTests`, `EditorHostToolTests`, `AssetEditorFamilyTests`, `EditorPropertyTests`, `AssetDetailCustomizationTests`. Reopen, reload, undo, cancel and close across hosts without stale callbacks or selection leaks. |
| Asset and GPU output | `StaticMeshTests`, `StaticMeshSceneVulkanTests`, `MonaViewportTests` and affected texture/import tests. Observe actual native-window pixels for first show, tab switch, minimize/restore and resize. Hidden previews stop requesting frames. |
| Visual walkthrough | Compare the same project, assets, width, DPI and state before and after. Include 100%, 125%, 150% and 200% across the final set, compact and normal widths, keyboard and pointer. Include an unavailable resource, a long path and a failed task. Exercise fallback and return where supported, then layout recovery after retirement. |
| Idle and interaction cost | Use the [Mona evidence protocol](MonaSlateInvalidation.md#validation-and-evidence). Record panel CPU separately for Actor and Component Details, browser closed/open, idle footer and active preview. Compare matched runs with refresh, layout, paint and draw counters. Investigate repeatable increases. Verify idle status does not rebuild the dock tree or poll every asset. Keep live producer work separate. |

Record tested revision, environment, target selection, reproduction steps, before/after captures, trace locations, open decisions and exclusions in Current Status. Store raw artifacts under `Build/MonaEditorUXPolish/` or a retrievable CI artifact. Label CPU-only measurements and incomplete foreground or GPU qualification explicitly. No timing claim follows from screenshots or a passing functional test.

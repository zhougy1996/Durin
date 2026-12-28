# Mona macOS Workspace and First Retirements Plan

Summary: Enable the Mona project workspace on macOS, adopt common Windows and macOS defaults and remove the first redundant ImGui views.

Last reviewed: 2026-12-27

Status: Archived
Completed: 2026-12-27

## Current Status

[M4.2 and M4.3](../../../Roadmaps/MonaRetainedEditorUI.md#milestones) are complete. Windows and macOS projects start on Mona. [Stage 3](#stage-3-evidence) retired the ImGui Activity History view. The owner waived Windows acceptance for this plan and requested removal of forced ImGui startup. Resume [M4.4](MonaSharedToolsAndAssetEditors.md#stage-2-connect-the-retained-asset-editor-host). The [remaining panel checks](../../../Roadmaps/MonaRetainedEditorUI.md#remaining-panel-checks) precede those panels' retirement.

## Goal

Open the same disposable project on Windows and macOS without environment overrides. Edit a level, browse assets, run a command, act on a notification, open a remaining ImGui tool and restart without losing work. Remove duplicate views as soon as their consumers have moved. Keep project selection, game UI, Material Editor internals and global MonaImGui removal outside this plan.

DurinEd owns project root selection and native editor window placement. MainFrame owns workspace transitions, drawers and remaining Editor Tools routes. ApplicationCore owns platform events and window coordinates. Mona handles native surfaces and presentation through RHI. Keep Metal specifics in MetalRHI and platform policy out of MonaCore. Reuse [workspace ownership](../../../Editor/Architecture/Framework/WorkspaceFramework.md#mainframe-ownership) and [shared sessions](MonaSharedToolsAndAssetEditors.md#stage-1-evidence).

## Implementation Stages

### Stage 0: Trace platform gates and establish a Mac fixture

- [x] Trace project launch, root selection, host creation, surface shader preparation, viewport display, native dialogs and shutdown. Inventory Windows guards and classify each by capability. Map logical points, framebuffer pixels and input coordinates from the window to the Level image.
- [x] On a Mac record the OS, hardware, display scales, Metal device, preset and revision. Build the editor and open a disposable Sandbox project on the existing route. Record the matching Windows fixture and use the [Stage 0 replay set](MonaSharedToolsAndAssetEditors.md#stage-0-replay-set).
- [x] Confirm a legacy tool can open, cancel and exit on the Mac fixture.
- [x] Identify consumers of the full ImGui workspace separately from tools needing only Editor Tools. Include forced startup, live switches, failed mounts, saved profiles and project-less startup. Record the smallest safe removal order for Stage 3.

Exit with a reproducible Mac launch, the platform gate list and an owner for each observed blocker. Windows source review can start immediately. A real Mac is required to close this stage.

### Stage 1: Enable and verify the macOS pilot

- [x] After Stage 0, use the existing `DURIN_MONA_WORKSPACE=1` option for Mac project launches. Keep `DURIN_FORCE_IMGUI=1` precedence during the pilot. Check unset, explicit opt-out, conflicting options and no project. A failed mount must leave a usable host and intact saved layout.
- [x] Verify Metal first present, Retina text and picking, floating window restart and shutdown resource release.
- [x] Replay Outliner selection, Details edit and Command undo, Content Drawer search with paste and local undo, and PIE start and stop.
- [x] Verify system zoom and resize back, Window menu anchoring and dismissal, and independent Editor Tools open and close.
- [x] Minimize and restore the primary. Check mixed-language selection, copy and cut. Place a mesh from the Content Drawer and verify alignment and clipping at the viewport edge.
- [x] Check the right-edge Drawer menu, IME composition and cancellation, focus after cancelling the system picker, and dirty quit veto.
- [x] Accept the current Mac coverage with the [deferred checks](#native-interaction-replay) recorded for follow-up if issues surface.
- [x] Check Windows default and rollback after shared changes. See [Stage 1 evidence](#stage-1-evidence).

M4.2 exits with the accepted Mac pilot and restart evidence plus a verified recovery route on both platforms.

### Stage 2: Adopt common project defaults

- [x] Replay the [Console and Activity pilot](MonaSharedToolsAndAssetEditors.md#stage-1-evidence) on macOS. Switch drawers, transfer the draft, submit once, dismiss and return to the primary. Test hidden receipts, anchors after eviction and failed mounts.
- [x] Show an actionable toast and History together with Editor Tools hidden. Verify identity, invocation from either surface, cancellation once, expiry, callback withdrawal and progress after reopen.
- [x] Enable Mona project startup on macOS and adopt Console and Activity with independent opt-outs. Verify clean, existing and corrupt Mac profiles, independent windows, restart, legacy tool access and rollback.
- [x] Record the owner decision to skip Windows acceptance. Physical mixed-scale movement remains deferred with the panel checks.
- [x] Keep the Console control for the [targeted comparison](MonaSharedToolsAndAssetEditors.md#stage-0-replay-set). Preserve the visible Editor Tools toast presenter independently of History.

Stage 2 adopted shared defaults at `04860e93e`. Mac verification ran without startup overrides.

### Stage 3: Retire the first ImGui views

- [x] Apply the [retirement rules](../../../Roadmaps/MonaRetainedEditorUI.md#panel-adoption-and-retirement) per candidate. Migrate both Activity routes and preserve shared property editors, live notifications and dialogs.
- [x] Retain the affected M2 and M3 views pending qualification. Record callers, owners and next checks in the [roadmap](../../../Roadmaps/MonaRetainedEditorUI.md#remaining-panel-checks).
- [x] Remove the immediate History implementation, obsolete switches and adapters. Verify Mac startup, old settings, failed attachment, edit and undo, tool access, restart and shutdown. Publish [startup and recovery](../../../Editor/Architecture/Framework/WorkspaceFramework.md#startup-initialization).

M4.3 exits after common adoption and at least one verified legacy view removal. Record the disposition of every candidate and hand remaining dependencies to their named owners. Resume [M4.4 at Stage 2](MonaSharedToolsAndAssetEditors.md#stage-2-connect-the-retained-asset-editor-host). M6 owns the final integration audit.

## Evidence

Follow the [build](../../../Agents/BuildAndRun.md) and [test](../../../Agents/Testing.md) workflows. Start with EditorShellTests, EditorHostToolTests and ContentBrowserWorkflowTests. Select additional platform, rendering and editor consumers from the changed paths. Record revision, fixture, host, flags, results and open checks by stage. Keep raw captures under `Build/MonaMacOSWorkspace/<revision>/<platform>/`. Reuse valid [UX replay](../../MonaEditorUXPolish.md#m4-handoff) evidence and apply the [roadmap performance scope](../../../Roadmaps/MonaRetainedEditorUI.md#evidence-and-closure).

### Stage 3 evidence

The last working revision of ImGui Activity History and forced ImGui startup was `04860e93e`. With the Stage 3 changes on the [Mac fixture](#stage-0-fixture), receipts are under `Build/MonaMacOSWorkspace/04860e93e/macos/`. No Windows run was performed.

- **Retirement** · MainFrame owns the session window and both hosts invoke the same Activity command. The immediate history renderer, window handoff and activation flags are gone. Editor Tools still needs its live toast overlay. The owner requested removal of forced startup. Project admission alone now selects the split host on Windows and macOS. The live switch remains independent.
- **Startup** · A fresh profile, browser opt-out and restart mounted Mona. Standalone project browsing remained immediate. With `DURIN_FORCE_IMGUI=1`, `DURIN_MONA_WORKSPACE=0` and `DURIN_MONA_ACTIVITY=0` together, the obsolete ImGui History layout section did not reopen the old view. Corrupt Level and HostBrowser profiles used defaults and retained their hashes.
- **Failed mount** · A temporary one-shot refusal at native tool creation showed a warning. A second explicit Activity command opened the session with no extra record. No automatic retry or alternate History presenter is present. Removed the injection and rebuilt.
- **Desktop** · In the restored build, Turntable Location X changed from 5.000 to 6.300 and Command-Z restored 5.000. Activity showed exactly the edit and undo. The Console window opened and Escape from its command field closed it. After a live switch the Editor Tools status button opened the same retained history with both entries. Closing returned focus to Tools. Switching back to Mona and shutdown succeeded with zero live surface buffers.
- **Tests** · EditorShellTests, EditorHostToolTests and ContentBrowserWorkflowTests passed 299 cases with three skips. The shared notification, withdrawal, eviction and command tests remain in place.

### Stage 2 evidence

Base `121e45424` plus Stage 2 changes, [Stage 0 Mac host](#stage-0-fixture), Debug Metal and a fresh Sandbox copy. Receipts are under `Build/MonaMacOSWorkspace/121e45424/macos/`. The [Windows rollout](MonaEditorWorkspace.md#stage-7-measure-and-adopt-the-workspace) covered project selection. The [Windows pilot](MonaSharedToolsAndAssetEditors.md#stage-1-evidence) used explicit tool flags, so it cannot establish Stage 2 startup without overrides.

- **Defaults and recovery** · `clean.log` and `manual.log` used no Mona or forced ImGui variables. GrayboxStage15 opened on Mona. The final run pasted and submitted `help`, opened Activity History, switched to ImGui, opened Python Scripts and returned to Mona. Both switches committed and the process exited normally. Review-enabled restart passed. Two existing profile runs restored the 1040 × 1280 floating Details window with the 3840 × 1856 primary on the saved split. Corrupt HostBrowser and Level files produced two recovery warnings. Existing and corrupt file hashes were preserved.
- **Routes** · Workspace opt-out, forced ImGui with an explicit Mona request and standalone project browsing used the immediate host. Browser, Console and Activity opt-outs each admitted the Mona primary. With both utility overrides at zero each opened in Editor Tools. Temporarily refusing each utility mount before native window creation also revealed the correct immediate panel (`fault.log`). Removed the probes and rebuilt.
- **Interactions** · A typed Console draft survived switching to the Content Drawer and back. Window → Console retained it, Enter produced help output, and Escape returned to the primary. A temporary actionable notification appeared above the primary footer with Editor Tools hidden. The first run logged three callbacks for two intended activations. A separate source-tagged replay (`replay.log`) recorded one activation each from toast and History for ID 1 and a distinct dismissal. The extra activation was not reproduced. Reopening History after dismissal kept one entry.
- **Tests** · EditorHostToolTests, EditorShellTests and ContentBrowserWorkflowTests passed 299 cases with three skips (`acceptance-ctest.log`). Coverage includes hidden completion, bounded burst rows, manual anchors, shared toast priority, expiry, rechecking actions, and a progress completion between pointer press and release. The last case verifies that a pending Cancel press cannot execute the replacement action.
- **Stage 2 limitations** · Only one Mac display was available. The owner subsequently waived the Windows replay. Keep both controls for a quiet, matched Console comparison of burst, filter, manual scroll and follow against idle and hidden operation. Another worktree had an RHI test process during this session. No timing acceptance is claimed.

### Stage 1 evidence

Use the [Stage 0 Mac fixture](#stage-0-fixture) with isolated Sandbox copies at `d4e2155e3` plus the Stage 1 changes. Receipts are under `Build/MonaMacOSWorkspace/d4e2155e3/macos/`.

- **Startup and recovery** · With `DURIN_MONA_REVIEW` enabled, `DURIN_MONA_WORKSPACE=1` mounted Level on launch and restart. Unset, `0`, `1` with `DURIN_FORCE_IMGUI=1`, and `1` with `--project-browser` took the immediate route. All reached Ready and exited after 90 ticks. The restored primary measured 2240 × 1600 pixels with floating Details at 1040 × 1280. Both dock file hashes matched across restart.
- **Mount refusal** · A temporary failure before primary content installation in `FWorkspaceShell::Mount` triggered the Editor Tools fallback. The project reached Ready and exited cleanly with unchanged Level and HostBrowser dock hashes. Removed the injection and rebuilt MainFrame and DurinEditor.
- **Retina and input** · The 1430 × 800 point client rendered at 2860 × 1600 with a 2860 × 1248 Level image. Text was legible. Sampling the current cursor during a button callback selected the floor on a Turntable click. Using the matching AppKit event selected Turntable at the same position and highlighted its Outliner row. Selecting Graybox_Floor and dragging Location X changed 0.000 to 1.300. Command-Z restored 0.000. Play switched to Stop and back. Pasting Graybox in Drawer search, undoing locally and pressing Escape cleared the draft and closed the Drawer. Both interactive runs exited with zero live surface buffers.
- **Window management** · System zoom enlarged the window from 2860 × 1664 to 3840 × 1920 pixels. The Window menu opened directly below its label and Escape dismissed it. Editor Tools opened in a separate 2860 × 1600 window. Closing it returned focus to the primary, which zoomed back to its original size. The timed run exited with zero live surface buffers.
- **Regression** · NativeWindowModalLoopTests, EditorShellTests, EditorHostToolTests, ContentBrowserWorkflowTests, MonaViewportTests and ViewportTests passed with 702 cases passing and eight skipped (seven optional diagnostics and one mixed-scale display case). Only one display and no Windows host were available. Physical trackpad and IME checks remain open.

**Windows policy review** · The owner confirmed previous Windows coverage. The [Win64 Release rollout](MonaEditorWorkspace.md#stage-7-measure-and-adopt-the-workspace) over `4e5121bdd` verified clean Sandbox startup without overrides, upgrade, restart, both live switches and immediate-only runs with conflicting flags or explicit opt-out. Comparing [UseRetainedEditorRoot](../../../../Engine/Source/Editor/DurinEd/Private/Editor/EditorWindowPresentation.cpp) at `9118c1950` and `6e92eab98` confirms the same Windows decision for every input. A project is required, forced ImGui takes precedence, and an unset mode or exactly `1` enables Mona. MainFrame rollback code was unchanged by Stage 1. This reuses the Windows routing evidence only. No fresh Win64 run of the shared input changes was performed.

#### Native interaction replay

The operator accepted this round of Mac coverage and deferred further testing until an issue surfaces. Physical trackpad use, transitions between displays of different scales, and deactivation during a captured drag followed by reactivation without duplicate dispatch remain unverified.

At `6e92eab98`, repeat the same Metal pilot with the disposable Sandbox and `DURIN_MONA_WORKSPACE=1`. Receipts are under `Build/MonaMacOSWorkspace/6e92eab98/macos/`.

- **Clipboard** · In Content Drawer search, Command-A selected `Mona验收`. Copy, Right and paste produced exactly two copies. Two Shift-Left strokes selected the final two characters. Cut left `Mona验收Mona` and paste restored both copies.
- **Windows and placement** · After minimizing the primary, choosing Durin - Sandbox from the system Window menu restored the scene. In the 3840 × 1920 window, dragging the Game/Models cube to window pixel (36, 805) placed its gizmo at the pointer. The viewport clipped the mesh at the left edge. Escape dismissed the Drawer and one Command-Z removed the cube, enabled Redo and reported `Undid Place assets`.
- **Exit prompt** · In a separate run the right-side drop at (2500, 630) in a 2860 × 1664 window reported `Place assets`. Closing the primary prompted for GrayboxStage15. The process exited with zero live surface buffers. The later manual replay covered cancellation.
- **Manual replay** · The operator reported no issues with the requested Chinese input and Escape check, right-edge Drawer menu, Import picker cancellation and subsequent typing, or cancelling exit with an unsaved cube and undoing the placement. Trackpad scrolling was optional and device use was not confirmed. In `focus.csv` the focus flag fell at frame 12589 and returned at 12952. This does not establish capture loss during a drag. `focus.log` contains one `IMKCFRunLoopWakeUpReliable` Mach port diagnostic without a reported input failure. The editor exited with status 0 and zero live surface buffers.

### Stage 0 fixture

- **Mac** · `9118c1950`, macOS 27.0.1 (26A434), Mac16,10, 16 GiB, arm64, Apple M4 (10 GPU cores, default Metal device Apple M4). PHL 27E1N5900 at 60 Hz, 3840 × 2160, AppKit 1920 × 1080 points at 2×, visible frame (0, 90, 1920, 960). Single display. Profile `macos-xcode-arm64`, preset `MacOS-arm64-Debug-DurinEditor`.
- **Windows comparison** · Reuse the [M4 handoff](../../MonaEditorUXPolish.md#m4-handoff) Win64 Debug Vulkan Sandbox, GrayboxStage15, maximized 200% baseline. Use `DURIN_FORCE_IMGUI=1` for the corresponding immediate route and unset for the Mona control. The [replay set](MonaSharedToolsAndAssetEditors.md#stage-0-replay-set) records the Windows tool cases at `e8d95ee33` plus its Stage 0 changes. No fresh Windows run.

#### Reproduction and receipts

Use an authorized Mac desktop. Under `Build/MonaMacOSWorkspace/9118c1950/macos/`, `build.log`, `module.log` and `modules.log` cover these targets combined for replay.

```sh
./DevTool build DurinEditor Sandbox MetalRHI MainFrame LevelEditor ContentBrowser ContentBrowserAssetDataSource ContentBrowserFileDataSource AssetForgeBuiltins MaterialEditor StaticMeshEditor TextureEditor DurinPython DurinMCP Water
```

1. **Launcher smoke.** Copy Sandbox's descriptor, Source, Configs, Content and Binaries to a fresh directory. Back up launch Saved/Configs and restore it afterwards. With both workspace overrides unset, `./DevTool run --project <copy>/Sandbox.dproject -- --exit-after-ticks=12000` reached project Ready and returned zero (`replay.log`, `standalone.log`). Building just the launcher and Sandbox first left MetalRHI unloadable (`initial.log`). Include runtime modules in the build selection. The Projects resolver saw both Sandbox descriptors and skipped plugins. Exclude this run from plugin evidence.
2. **Isolated workspace.** Give the copy its own root with Durin.dworkspace, Sandbox and Engine. Copy Engine descriptor, BuiltinPlugins.json, Source, Plugins, Configs, Content and Shaders. Link the existing Engine binaries and cache. Real Content and Shaders paths keep mounts contained and shader identities consistent. For macOS window access, place the unchanged Debug executable in `ui/Debug/Tests/DurinStageZero.app/Contents/MacOS` with linked runtime libraries, a fresh Saved directory and `ui/Debug/ThirdParty` linked to Debug ThirdParty. The local `fixture.py` takes a fresh directory name. Run the bundled executable with `--project=<root>/Sandbox/Sandbox.dproject --exit-after-ticks=4800`, both overrides unset. `ui/editor.log` records Metal presentation, WaterEditor, Ready and clean automated exit. The 3840 × 1920 window capture showed GrayboxStage15, the grid, platforms and 13 actors. No timing claim.

The Mac passed all 11 registered targets from the linked replay set plus FileDialogContractTests and PythonRuntimeUnavailableTests. In `results.xml`, 12 targets passed and EditorShellTests timed out after 300 seconds with a LaunchServices notification error. The same target passed alone outside the sandbox (`shell.xml`, 2.77 seconds of CTest). This preset lacks DurinCPython, so PythonScriptPanelTests remains Windows-only evidence. Dialog contracts do not establish native picker behavior.

**Legacy interaction passed.** On relaunch with isolated history and a 1140 × 700 point client, the user confirmed Console opened from the footer and Escape dismissed it. The remaining fixture window closed normally. The launch log ending in `170342-5519.log` records worker shutdown and Engine exited at 17:10:07. Automated pointer motion alone had been inconclusive.

### Stage 0 platform trace

At `9118c1950`, [EngineLoop](../../../../Engine/Source/Runtime/Launch/Private/EngineLoop.cpp) admits an explicit project or restores history unless the browser was requested. [DurinEd](../../../../Engine/Source/Editor/DurinEd/Private/Editor/EditorWindowPresentation.cpp) caches the Windows decision after admission. A project defaults to Mona, `DURIN_FORCE_IMGUI=1` wins, and a set `DURIN_MONA_WORKSPACE` must equal `1`. Other platforms always return false. This is the project policy gate.

- **Host and shaders.** Launch creates the hidden startup window, requests custom chrome for immediate startup and initializes rendering and MonaImGui. [MainFrame](../../../../Engine/Source/Editor/MainFrame/Private/EditorHostWindows.cpp) binds the ImGui viewport to Tools. On the single-window route this is Primary. Otherwise Tools is a child and Primary gets a launch panel with Show Editor Tools. Mona attaches a native surface via `CreateSurfaceViewport`. DurinEd synchronously prepares the supplied types for `GetRuntimeShaderTarget()`. A failure here fails host initialization before Level fallback can run. Keep shader and device failures with Mona rendering and the RHI.
- **Platform services.** [GlfwWindow](../../../../Engine/Source/Runtime/ApplicationCore/Private/Window/GlfwWindow.cpp) isolates Win32 monitor identity, work area, click metrics, DPI hints, custom chrome and modal message pumping. macOS uses GLFW events, a Cocoa title bar bridge and a Metal presentation layer on the main thread. Check popup focus in Stage 1 because GLFW disables focus on show but only Windows sets native owner and no-activate styles here. MonaImGui's WndProc hooks are Windows-specific. Apple has modifier recovery and Mona has `ShapeMacOSText`. Console time formatting uses `localtime_r`. ApplicationCore's [file](../../../../Engine/Source/Runtime/ApplicationCore/Private/Dialogs/FileDialog.cpp) and [message](../../../../Engine/Source/Runtime/ApplicationCore/Private/Dialogs/MessageDialog.cpp) dialogs have main-thread AppleScript paths alongside Windows implementations. Test native cancellation independently of panel dismissal.
- **Lifetime.** MainFrame hides a separate Tools window by detaching its draw callback and restores it on reveal. Reset clears handlers and shuts down editor style. EngineLoop drains compilation, tears down MonaImGui before Mona, then releases asset/module services, rendering, workers and ApplicationCore.

#### Retina coordinates

GLFW window size, work area and cursor use points on macOS. Framebuffer size comes separately from `glfwGetFramebufferSize`. DurinEd placement, MainFrame dock environment and [MWindow](../../../../Engine/Source/Runtime/Mona/Private/Widgets/MWindow.cpp) apply monitor scale on Windows and use 1 on macOS. Keep Mac placement in points. Mona converts client to desktop and back for the target window, then dispatches surface input.

| Path | Level image | Input |
| --- | --- | --- |
| Immediate | MViewport multiplies desired size by backend framebuffer scale for PrepareDisplay and draws the texture at the original size. | SceneViewportPanel subtracts the ImGui item origin and pairs that position with the item extent. Buffer inspection scales by view extent / item extent. |
| Retained | [MonaElementBatcher](../../../../Engine/Source/Runtime/Mona/Private/Rendering/MonaElementBatcher.cpp) multiplies element bounds by framebuffer / logical extent. | [MLevelViewport](../../../../Engine/Source/Editor/LevelEditor/Private/Viewport/MLevelViewport.h) converts local position, extent, deltas and drops with widget PixelScale from the root, 1 on Mac at Stage 0. |

At 2× an 800 × 400 point image requests 1600 × 800 pixels. Its center enters retained input as (400, 200) against (800, 400). Normalized positions agree. Stage 1 should compare actual picking, drops and pixel deltas at the center and edges. Mona owns the surface conversion and LevelEditor owns mapping into the displayed view. Stage 1 supplies the backing scale to the root, so the same center now maps to (800, 400) against (1600, 800) in the viewport.

#### Consumers and removal order

At Stage 0, [MainFrameModule](../../../../Engine/Source/Editor/MainFrame/Private/MainFrameModule.cpp) separated three cases. See [Stage 2 evidence](#stage-2-evidence) for subsequent default changes.

1. Mac projects, forced or opted-out Windows projects need the full immediate Level workspace. Project-less startup also shares Primary with Tools but needs the project browser and startup errors. It has no Level requirement before admission.
2. Only split hosts create `MonaWorkspace/Level.dock` and `HostBrowser.dock` (default) or `Host.dock` (browser opt-out). Protected files survive default recovery. A failed initial Level mount reveals Tools with immediate Level. Live switches wait for safe editing state and presentation of the expected scene generation. A failed return mount refuses the switch. Preserve the previous presenter through rollback.
3. Retained Level still needs Tools for settings, Plugins, Export, immediate asset toolkits, close prompts and fallback drawers. Browser opt-out needs the immediate browser. Retained Console requires a browser session and `DURIN_MONA_CONSOLE=1`. Activity History has its own `DURIN_MONA_ACTIVITY` switch. Keep hidden ticks, notifications and shared sessions alive.

First route Console and Activity History requests from both hosts to surviving views, including fallback and restored windows. Then migrate browser opt-out and saved profiles. Replace forced startup, live rollback and mount recovery before removing immediate Level, Outliner and Details together. Keep Tools, shared property editors, toasts, dialogs and project selection until their own consumers move.

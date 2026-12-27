# Mona macOS Workspace and First Retirements Plan

Summary: Enable the Mona project workspace on macOS, adopt common Windows and macOS defaults and remove the first redundant ImGui views.

Last reviewed: 2026-12-27

Status: Active
Completed:

## Current Status

[Roadmap M4.2](../Roadmaps/MonaRetainedEditorUI.md#milestones) starts at Stage 0. [M4.1](MonaSharedToolsAndAssetEditors.md#stage-1-evidence) delivered opt-in Console and Activity History in `273116fa5`. Windows project startup already selects Mona by default. At that revision [UseRetainedEditorRoot](../../Engine/Source/Editor/DurinEd/Private/Editor/EditorWindowPresentation.cpp) returns false outside Windows. The same file applies monitor scale explicitly on Windows. Verify coordinate units before changing placement on macOS. No macOS runtime result is recorded yet.

## Goal

Open the same disposable project on Windows and macOS without environment overrides. Edit a level, browse assets, run a command, act on a notification, open a remaining ImGui tool and restart without losing work. Remove duplicate views as soon as their consumers have moved. Keep project selection, game UI, Material Editor internals and global MonaImGui removal outside this plan.

DurinEd owns project root selection and native editor window placement. MainFrame owns workspace transitions, drawers and remaining Editor Tools routes. ApplicationCore owns platform events and window coordinates. Mona handles native surfaces and presentation through RHI. Keep Metal specifics in MetalRHI and platform policy out of MonaCore. Reuse [workspace ownership](../Editor/Architecture/Framework/WorkspaceFramework.md#mainframe-ownership) and [shared sessions](MonaSharedToolsAndAssetEditors.md#stage-1-evidence).

## Implementation Stages

### Stage 0: Trace platform gates and establish a Mac fixture

- [ ] Trace project launch, root selection, host creation, surface shader preparation, viewport display, native dialogs and shutdown. Inventory Windows guards and classify each by capability. Map logical points, framebuffer pixels and input coordinates from the window to the Level image.
- [ ] On a Mac record the OS, hardware, display scales, Metal device, preset and revision. Build the editor and open a disposable Sandbox project on the existing route. Confirm a legacy tool can open, cancel and exit. Record the matching Windows fixture and use the [Stage 0 replay set](MonaSharedToolsAndAssetEditors.md#stage-0-replay-set).
- [ ] Identify consumers of the full ImGui workspace separately from tools needing only Editor Tools. Include forced startup, live switches, failed mounts, saved profiles and project-less startup. Record the smallest safe removal order for Stage 3.

Exit with a reproducible Mac launch, the platform gate list and an owner for each observed blocker. Windows source review can start immediately. A real Mac is required to close this stage.

### Stage 1: Enable and verify the macOS pilot

- [ ] After Stage 0, use the existing `DURIN_MONA_WORKSPACE=1` option for Mac project launches. Keep `DURIN_FORCE_IMGUI=1` precedence during the pilot. Check unset, explicit opt-out, conflicting options and no project. A failed mount must leave a usable host and intact saved layout.
- [ ] Verify Metal first present, viewport image and picking, resize, minimize, restore, monitor transitions and shutdown with floating windows. Check Retina text, clipping, cursor and drag alignment, popup anchors and resource release.
- [ ] Exercise Command shortcuts, text selection, clipboard, IME composition and cancellation, trackpad scrolling, capture loss, menu dismissal and focus after a system picker. Verify app deactivation, dirty quit veto and reactivation without duplicate dispatch.
- [ ] Replay Outliner selection, Details edit and undo, Content Drawer search and drag, PIE and an independent Editor Tools window. Check Windows default and rollback after shared changes.

M4.2 exits when Mac opt-in completes these native workflows and restart, with a working recovery route on both platforms.

### Stage 2: Adopt common project defaults

- [ ] After M4.2 replay the [Console and Activity pilot](MonaSharedToolsAndAssetEditors.md#stage-1-evidence) on both hosts. Switch drawers, move the draft to a window, submit once, dismiss and restore focus. Verify hidden receipts, manual anchors after eviction, cross-display movement and failed mounts. Run the [targeted Console comparison](MonaSharedToolsAndAssetEditors.md#stage-0-replay-set) before removing its control.
- [ ] Show an actionable toast and History together. Invoke from either surface, cancel once, withdraw the callback and expire the toast. Confirm history identity, action eligibility and progress after reopen with Editor Tools hidden. Resolve any remaining toast dependency before removing its presenter.
- [ ] Enable Mona project startup on macOS and adopt Console and Activity independently as their checks pass. Launch both platforms with all overrides unset. Check clean, existing and corrupt disposable profiles, independent windows, restart and access to unmigrated tools. Verify each supported fallback while it exists.

Exit with both platforms using the same project defaults, verified without flags. Record the last working fallback revision for each candidate before deletion.

### Stage 3: Retire the first ImGui views

- [ ] Apply the [retirement rules](../Roadmaps/MonaRetainedEditorUI.md#panel-adoption-and-retirement) per candidate. Start with Console and Activity History. Check the Level shell, World Outliner, Details and Content Browser against the Stage 0 consumer list. Move dependent routes together if the legacy workspace still instantiates a panel. Preserve shared property editors, toast delivery and dialogs needed by other tools.
- [ ] Resolve [M2 qualification](../Roadmaps/MonaRetainedEditorUI.md#p2-window-acceptance) and [M3 qualification](../Roadmaps/MonaRetainedEditorUI.md#deferred-m3-qualification) before deleting affected views. A blocked candidate stays supported. Record its caller, missing proof, owner and next check in the roadmap so unrelated removals can proceed.
- [ ] Remove eligible views, obsolete switches, adapters and duplicate tests together. Keep shared behavior tests. Verify both hosts after removal with old environment values, missing and stale layouts, failed attachment, edit and undo, remaining tool access, restart and shutdown. Publish startup and recovery behavior in the owning architecture documents.

M4.3 exits after common adoption and at least one verified legacy view removal. Record the disposition of every candidate and hand remaining dependencies to their named owners. Resume [M4.4 at Stage 2](MonaSharedToolsAndAssetEditors.md#stage-2-connect-the-retained-asset-editor-host). M6 owns the final integration audit.

## Evidence

Follow the [build](../Agents/BuildAndRun.md) and [test](../Agents/Testing.md) workflows. Start with EditorShellTests, EditorHostToolTests and ContentBrowserWorkflowTests. Select additional platform, rendering and editor consumers from the changed paths. Record revision, fixture, host, flags, results and open checks by stage. Keep raw captures under `Build/MonaMacOSWorkspace/<revision>/<platform>/`. Reuse valid [UX replay](MonaEditorUXPolish.md#m4-handoff) evidence and apply the [roadmap performance scope](../Roadmaps/MonaRetainedEditorUI.md#evidence-and-closure).

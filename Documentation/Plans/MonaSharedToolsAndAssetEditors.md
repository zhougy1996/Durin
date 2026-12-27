# Mona Shared Tools and Asset Editors Plan

Summary: Move existing utility panels, Texture Editor, Static Mesh Editor, settings and remaining simple tool workflows to Mona while preserving toolkit ownership and rollback.

Last reviewed: 2026-12-27

Status: Active
Completed:

## Current Status

[M4.1](../Roadmaps/MonaRetainedEditorUI.md#milestones) is complete through [Stage 1](#stage-1-evidence) in `273116fa5`. [M4.3](MonaMacOSWorkspace.md#stage-3-evidence) adopted common defaults and retired ImGui Activity History. M4.4 verified the [Stage 2 host](#stage-2-evidence), [Texture Editor](#stage-3-evidence) and [Static Mesh Editor](#stage-4-evidence) on macOS. Continue with [editor and project settings](#stage-5-adopt-editor-and-project-settings). [Remaining panel checks](../Roadmaps/MonaRetainedEditorUI.md#remaining-panel-checks) stay with their owners.

Implementation has advanced ahead of acceptance. Reuse the toolkit host, Texture and Static Mesh work from `e91cd6683` and `2befac523`. The [UX handoff](MonaEditorUXPolish.md#m4-handoff) records partial evidence for Stages 0–4. Use the existing native windows for Texture and Static Mesh. The [Stage 6 comparison](MonaSlateInvalidation.md#stage-6-evidence) cleared the rendering prerequisite for Console and Activity. The footer alone does not establish adoption.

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

- [x] Trace [MainFrame commands](../../Engine/Source/Editor/MainFrame/Private/MainFrameModule.cpp), [Mona menus](../../Engine/Source/Editor/MainFrame/Private/Workspace/WorkspaceBars.cpp), status buttons, LevelEditor contributions, toolkit registration, settings pages and feature dialogs. Search Engine and Sandbox source and tests, including plug-in registrations, programmatic opens, restore and hidden ticks.
- [x] Publish a matrix here with one row per workflow. Record entry points, owner, identity, live state, input and permission rules, async work, persistence, immediate dependencies, baseline fixture, target stage, fallback and retirement checks. Resolve every candidate in Stage 6 and name the receiving milestone for each exclusion.
- [x] Trace a command from Console input through completion and a browser open through toolkit activation and close. Decide where utility drawers share space with the browser, how standalone and hosted asset editors mount, and how to select a per-tool fallback without changing unrelated panels. Record decisions before changing APIs.
- [x] Capture repeatable legacy workflows on disposable fixtures. Record log load, filter and follow, asset sizes, preview readiness, active and background tabs, settings writes, cold open, warm reopen and repeated close. Set per-workflow comparison budgets using the [panel protocol](Archive/2026-12/MonaEditorPanelAcceptance.md#measurement-contract). Record host limitations and outstanding real-window runs.

Exit when every known entry has an owner and disposition, the two end-to-end traces identify shared seams, and fixtures can replay success, refusal and cancellation without editing user assets.

#### Stage 0 entry matrix

Audit at `e8d95ee33` plus these fixtures. [MainFrame](../../Engine/Source/Editor/MainFrame/Private/MainFrameModule.cpp) owns command admission and [WorkspaceBars](../../Engine/Source/Editor/MainFrame/Private/Workspace/WorkspaceBars.cpp) projects a subset. **Tools host** below means the immediate Editor Tools window, reachable from Window → Editor Tools in Mona. The Mona Tools menu itself exposes the drawer actions, Upgrade and Python. Export and Plugins still need the Tools host. Search covered Engine and Sandbox source and tests, including programmatic opens and plugin registrations. Water supplies a creation action and definition. Sandbox supplied no additional editor registrations.

Read the last column as target stage, current fallback and the specific proof needed before retirement. Each row also inherits the [adoption checks](#adoption-checks). Fixture names refer to the [replay set](#stage-0-replay-set). A native-only row needs recovery proof before adoption. The matrix does not authorize deleting a presenter.

| Entry and owner | Identity, input and live work | Persistence and replay | Stage, fallback and retirement check |
| --- | --- | --- | --- |
| Footer or Tools → Console, Tools host Window → Console · MainFrame | One panel per host. Drawer requests focus, window toggles. Tool policy gates each call. Poll receipts and logs while hidden. | Session input, filters, unread and history. Console burst. | 1 · ImGui drawer/window. Switch once, keep anchor and deliver each result once. |
| Footer or Window → Activity History · MainFrame / DurinEd | Manager notification ID. Reverse history, clear, action and cancel. Toast expiry and progress continue independently. | Session history and transaction feedback. Activity. | 1 · overlay and History. Expiry preserves history, withdrawn actions cannot fire. |
| Browser Open, Details links, direct calls and session restore · DurinEd | Definition, method, host, role and window ID. Activation may veto. Resume pending closes on tick. | Session paths, layout profile and version. Lifecycle. | 2 · existing host per family. Failed attach publishes nothing, cancel preserves ownership. |
| Texture 2D · TextureEditor | TextureEditor resource path. Source, zoom, channel, mip, build and Edit/View. Suspend preview on minimize. | Package and layout, transient preview per document. Families. | 3 · native only. Verify ready pixels, reimport, undo, stale builds and release. |
| Volume · TextureEditor | VolumeTextureEditor path. Axis, slice, channel and mip. Independent pending build and View guard. | Package and separate profile. Families. | 3 · native only. Restore both families together, retain slice through replacement. |
| Static mesh · StaticMeshEditor | Direct inspector per mesh. Read-only, frame, orbit, wireframe, stats, LOD, slots and reveal. Monitor render readiness. | Per-resource camera and switches, layout and session. Families and Mesh. | 4 · native only. Reject edits, verify two documents, missing payload and teardown. |
| Edit → Preferences, direct page requests · MainFrame / DurinEd | Registry page ID and scoped registration. Consume once, exclusions before positive search, project/local groups. | Session selection, contributor-owned reset. Settings. | 5 · Settings window. Handle duplicate, removed and unknown pages safely. |
| Appearance · MainFrame | `editor.appearance`, theme and scale. Apply after save. | EditorHostSettings, Settings. | 5 · page callback. Failed save leaves previous theme usable. |
| Display or diagnostics link · MainFrame | `editor.display`, VSync, foreground/background caps and profiling controls. | Local host settings, Settings. | 5 · page callback. Reopen and verify accepted limits only. |
| Viewport snap link or Preferences · LevelEditor | `editor.viewport.host.*`, per-editor control and snap values. Withdraw with toolkit. | Level workspace, Settings. | 5 · page callback. No routing to another host after close. |
| Browser gear or Browser Preferences · ContentBrowser | `editor.content-browser`, live view options and reset. | Local browser settings, Browser. | 5 · page callback. Both routes see saved changes. |
| Material preferences · MaterialEditor | `editor.material.*` from each presentation root, separate graph and instance registrations. | Local preferences, Families with two owners. | 5 · contributed callbacks. Close one editor without losing the other page. Graph bodies stay M5. |
| Edit → Project Settings · MainFrame | `project.maps`. Editor startup and game default World pickers, clear, reveal, Revert and Apply. Stop play before mutation. | Project map settings, Settings. | 5 · GameMapsSettingsPage. Reject wrong export and preserve unrelated keys. |
| Python Scripts or Run Python Script on a file · MainFrame / DurinPython | File and job ID. Trusted file, mutation and busy guards, poll hidden, cancel once. | Session job and result, Python. | 6 · PythonScriptPanel. Retire action on withdrawal, retry after cancel. |
| Edit → Plugins · MainFrame | Project startup selection, locked dependencies, Save, Cancel and restart request. | Project configuration, Plugins. | 6 · PluginManagementWindow. Reject stale writes and route restart through exit negotiation. |
| Project Asset Upgrade · MainFrame | Project audit, explicit resave confirmation and cancel between packages. Recheck edit permission on tick. | Selected project packages, Upgrade. | 6 · AssetCompatibilityWindow. Opening does no work, project change retires pending batch. |
| File → Export Game · MainFrame / GameExport | Per-window worker, preview, save consent, output, verification, archive, cancel and join. | Fresh output and completion marker, Export. | 6 · ExportWindow. Failure or cancellation never marks success. |
| Help → About · MainFrame | Local visibility, version and dismissal. No worker. | No write, shell open/close. | 6 · About dialog. Reopen and return focus. |
| Open Project or recent project · LevelEditor / MainFrame | Project path and pending transition. Revalidate recent entry, negotiate dirty exit before relaunch. | Project history, Exit. | 6 · ProjectBrowser and OS picker. Cancel keeps original workspace. |
| Save As, Close Level, unsaved map · LevelEditor | Current world and pending map action. Validate path and edit rights before commit. | Map package, Exit. | 6 · LevelSaveDialogs. Retry and cancel without replacing the live map. |
| Rename · LevelEditor | Target identity and draft. Validate before commit, Escape cancels. | Owner transaction, Exit. | 6 · EditorRenameDialog. Reject stale target and restore focus. |
| Save All, failed save, reload, delete, move and duplicate · MainFrame / DurinEd | Current package set, edit and transaction policy. Retry, skip, cancel and destination selection. | Disposable packages, Lifecycle and Browser. | 6 · current message and folder dialogs. Preserve refusal and partial-failure reporting. |
| Close document, window, switch or exit · DurinEd / MainFrame | Ordered request ID, dirty package and draft. Save, discard, cancel or await completion. | Session snapshot, Lifecycle and Exit. | 2 and 6 · native prompt or immediate modal. Resume once, veto keeps the editor. |
| Slow task and blocking feedback · DurinEd | Live task snapshot and modal ownership. Respect delay, input blocking and cancelability. | Transient progress, Activity. | 6 · SlowTaskWidget. Release input before next operation. |
| Create asset · ContentBrowser and providers | Directory, name and descriptor. Level, Material, Instance, Function, Parameter Collection and Water Waves. Recheck write permission. | New package and optional open, Browser. | 6 · AssetCreationDialog where still immediate. Cancel writes nothing, expired provider cannot dispatch. |
| Texture import and source reselection · TextureEditor / MainFrame | Browser file request, host lifetime, async file queue and notification. Pause on lost permission, cancel on expiry. | Destination packages and source metadata, Import. | 6 · platform picker and Draw-phase presenter. Verify hidden progress and no late publish. |
| Static mesh geometry import · StaticMeshEditor | Browser destination and scoped Tick presenter. Recheck permission after pick and before save. | Import settings and package, Mesh. | 6 · existing Mona form. Recheck hidden Tools, duplicate submit, Escape and save failure. |
| Scene Source (FBX) · LevelEditor | Active level toolkit, virtual directory, options, mutation guard and scene work. | Disposable scene, Import. | 6 · Draw-phase SceneImportDialog. Cancel or reject without partial editor changes. |
| glTF / GLB · AssetForgeBuiltins | Scoped browser host, selected inputs, options and import callbacks. Stop on host withdrawal. | Disposable outputs, Import. | 6 · Draw-phase GltfAssetImportDialog. Verify failed validation and teardown. |
| Generic assets including Water Waves · DurinEd / WaterEditor | Default definition, asset tabs, property draft, Edit/View boundary. | Package and session, Lifecycle. | 6 · GenericAssetEditor. Verify plugin withdrawal, read-only and close veto. |
| Material Parameter Collection · MaterialEditor | Dedicated Details toolkit, editable declarations, world overrides and reload. | Package and session, Families. | 6 · current ImGui property body. Discard must rebind replacement roots. |
| Material and function graphs · MaterialEditor | Browser or graph reference, document graph, links, history and preview compilation. | Graph package, Families. | M5 · Material Editor. Prove node/link editing, graph navigation and preview before retirement. |
| Material instance body · MaterialEditor | Parent reference, overrides and preview with independent editor identity. | Instance package, Families. | M5 · instance editor. Verify inheritance, save and preview recovery. |

M2 retains Level viewport, diagnostics, Outliner, Details, play and world commands. M3 retains browser browsing, picker projections and cube badge/details supplied by TextureEditor. Reuse those routes in Stage 7. Native OS pickers, external profiler processes and game UI stay with their service owners. Stage 6 covers their editor callers only. M6 owns final removal of shared ImGui infrastructure.

#### Stage 0 traces and decisions

**Console.** [Input](../../Engine/Source/Editor/MainFrame/Private/Panels/ConsolePanel.cpp) completes the first token with Tab, lists ambiguous matches and uses Up/Down for history. Enter ignores blank lines, echoes once and keeps 100 commands with adjacent duplicates suppressed. [ConsoleToolAdapter](../../Engine/Source/Editor/MainFrame/Private/Panels/ConsoleToolAdapter.cpp) combines legacy and structured descriptors for help and completion. Reject folded-name collisions and wrong-case tool addresses. Send legacy text unchanged. Parse structured arguments against the current version, then call now or queue once. In the queued pause fixture the admitting editor owns the PIE decision. Show the session/sequence receipt, poll queued/running entries until terminal or expired and append one result or error. MainFrame ticks the panel even when hidden. Read the logger from its next sequence, surface eviction gaps and count unread important records. Drawing consumes unread state. Clear uses a pending flag. Keep this session above both presenters.

**Drawer choice.** MainFrame should arbitrate one bottom drawer above the footer. Route a switch directly to the new tool, keeping browser selection and Console scroll position independently. Focus an existing dock or window instead of opening a second body. Restore the original focus on dismissal. Keep Activity History independent of toasts and of the drawer slot. Replay the [two-click dismissal report](MonaEditorUXPolish.md#joint-walkthrough-of-stages-15) in Stage 1.

**Browser through close.** [The asset data source](../../Engine/Source/Editor/ContentBrowserAssetDataSource/Private/Data/ContentBrowserAssetDataSource.cpp) resolves redirectors, prepares targets, loads them and checks that the source is still active. A handled activation ends dispatch. Otherwise the lifetime-checked host forwards path and class to [OpenAssets](../../Engine/Source/Editor/DurinEd/Private/Subsystems/AssetEditorOpen.cpp). Details, material references, OpenEditorForAsset and [session restore](../../Engine/Source/Editor/DurinEd/Private/Subsystems/AssetEditorLifecycle.cpp) can bypass browser UI. Validate method, mode, host, grouping and reentry. [Definition dispatch](../../Engine/Source/Editor/DurinEd/Private/AssetDefinition/AssetDefinition.cpp) focuses a matching editor or creates a reflected editor or direct toolkit. [ToolkitManager](../../Engine/Source/Editor/DurinEd/Private/Toolkits/ToolkitManager.cpp) retains registered instances. Prior deactivation may veto activation.

Document close targets one asset. Native window close requests toolkit close. MainFrame handles the next prompt through TickNativeClose or the immediate host. [ResolvePendingClose](../../Engine/Source/Editor/DurinEd/Private/Toolkits/AssetEditorToolkit.cpp) validates the request ID and allowed response. Cancel aborts continuation, failed save or discard can retry, and ready requests resume on the subsystem ticker. Final closure notifies the host, unregisters the toolkit and releases reflected ownership and associations. Preserve separate exit, project switch and forced teardown paths.

**Mount and rollback.** Keep [native asset toolkits](../../Engine/Source/Editor/DurinEd/Private/Toolkits/MonaAssetEditorToolkit.cpp) in independent windows. Inactive windows finish drafts and still refresh unless minimized. Hosted tools should borrow a slot from their existing host and command context. Keep non-window tests independent of UI. Choose a presenter by tool or settings page before mount. For a live switch, require a settled draft, no outstanding close, a valid registration and a recoverable previous view. Reject the switch if these conditions fail. Retire old callbacks only after successful attachment. This is a Stage 2 design decision. No new global switch or public API was introduced.

#### Stage 0 replay set

Win64 Debug, `e8d95ee33` plus Stage 0, process-local MSVC `/bigobj`. [Native test workflow](../Agents/Testing.md) with the targets in `Build/MonaSharedToolsAndAssetEditors/e8d95ee33/{tests,dialogs}.log`, raw output in `ctest.log` and `dialog-ctest.log`. Twelve targets passed with 929 cases passed. Two opt-in browser diagnostics were off and two asset deletion tests lacked Windows symlink privileges. The final Console scroll sampling and copy cleanup rebuilt MainFrame and passed EditorHostToolTests and EditorShellTests again in `panel.log`. Use test work directories, generated packages and fake services. Do not use a live project for save, upgrade, export or restart checks.

| Fixture | Repeatable baseline and boundaries |
| --- | --- |
| Console · EditorHostToolTests | [Burst](../../Engine/Tests/Native/EngineTests/Private/ConsoleRecordModelTests.cpp) inserts 6,000 messages, retaining sequences 1,001–6,000. Error plus TEXTURE matches 500. Non-log results ignore severity. At previous maximum 100, follow on change at 98, hold at 97 or with auto-scroll off. Explicit commands override for two frames. Exercise gap insertion, variable-height overscan and [queued pause, collision and malformed JSON](../../Engine/Tests/Native/EngineTests/Private/ConsoleToolAdapterTests.cpp). |
| Activity · EditorShellTests and EditorHostToolTests | Progress update, cancellation once, status action, toast dismissal with history retained and blocking slow-task dismissal. |
| Lifecycle · EditorOperationTests | [AssetEditorLifecycleTests](../../Engine/Tests/Native/EngineTests/Private/Editor/AssetEditorLifecycleTests.cpp) cover failed presentation, deactivation veto, ordered dirty close, retry, cancellation, ready continuation without drawing and host destruction. |
| Families · AssetEditorFamilyTests | [Repeated opens](../../Engine/Tests/Native/EngineTests/Private/Editor/AssetEditorFamilyTests.cpp) use PositiveX.png (128 × 128) and a four-vertex, four-triangle mesh. Three cycles each start without a toolkit, reuse exactly one on the second open and release the weak owner and association on close. Two-document tests preserve independent mesh switches and 2D edits. Check 2 × 2 RGBA8 and 2 × 2 × 2 R8 sources, complete compilation, reset volume without changing 2D, restore profiles and finish a new build after old editor retirement. Compilation readiness is separate from first correct pixels. |
| Mesh · StaticMeshTests | MultiSection.gltf close/reopen, deterministic camera, AsymmetricAxes.obj, refused mutation, import validation and save errors. |
| Settings · EditorHostToolTests and ProjectAssetReferencesTests | Route one-shot requests, search and scoped withdrawal. [Disposable YAML](../../Engine/Tests/Native/EngineTests/Private/Editor/ProjectGameSettingsTests.cpp) saves Old → New and preserves native keys and unrelated data. Malformed shapes leave the file intact. Repeat through the actual two-map Apply UI in Stage 5. |
| Browser and Import · ContentBrowserWorkflowTests, TextureImportWorkflowTests and SceneImportTests | Temporary names cancel without writing, expired hosts withdraw, selection and destination revalidate after picker return. Check import payloads separately from native dialog interaction. |
| Exit, Upgrade and Plugins · EditorHostToolTests and PluginResolutionTests | Cancel then approve primary close. Open upgrade without scanning, cancel before next package and change project. Reject stale startup edits and preserve locked providers. Simulate restart only. |
| Python and Export · PythonScriptPanelTests and GameExportContractTests | Reject admission, retire action, cancel then run next test job. In isolated output, fail verification or cancel copy and check absence of completion marker. |

**Comparison budgets.** From M4.2, apply the [risk-based scope](../Roadmaps/MonaRetainedEditorUI.md#evidence-and-closure) to the Stage 0 fixtures. For Console measure burst, filter, manual scroll and follow against idle and hidden operation. For asset previews separate first open, warm focus, background, minimize, preview change, close and reopen. Record service waits separately. Use the [panel contract](Archive/2026-12/MonaEditorPanelAcceptance.md#measurement-contract) for matched phases. Require bounded rows, no duplicate jobs and no retained closed toolkit. Check ordinary Activity actions, settings and dialogs functionally. Profile them if a regression appears. Never report test duration as UI latency.

**Outstanding measurements.** Stage 0 establishes behavior. The [UX replay](MonaEditorUXPolish.md#m4-handoff) supplies earlier visual observations. Both Texture and Static Mesh already use native-only toolkits. Forcing ImGui on the shell cannot restore their old bodies. In Stage 2 choose a known-good native revision and matching closed control for preview comparisons. Verify failed attach and reopen without reintroducing old presenters.

### Stage 1: Move Console and Activity History

The [Slate invalidation handoff](MonaSlateInvalidation.md#stage-6-evidence) passed on 2026-12-27. Use the Stage 0 workflow and legacy baselines to assess adoption. Keep [full rebuild](../Runtime/Application/MonaWidgets.md#native-surfaces) available for differential checks.

- [x] Start with [ConsolePanel](../../Engine/Source/Editor/MainFrame/Private/Panels/ConsolePanel.cpp). Share command history, filtering and visible record selection around [ConsoleRecordModel](../../Engine/Source/Editor/MainFrame/Private/Panels/ConsoleRecordModel.h) and the [tool adapter](../Editor/Architecture/Tools/ConsoleTools.md). Preserve eviction gaps, completion, help, ambiguity, structured arguments, receipt polling and PIE policy. Drain once even when hidden.
- [x] Route Console drawer and window through one session. Exercise switching to Content Drawer, keyboard capture, dismissal, follow versus manual scroll and reopening at the same record. Check bounded rows during a burst beyond the existing record limit.
- [x] Migrate [Activity History](../../Engine/Source/Editor/MainFrame/Private/Widgets/EditorNotificationOverlay.cpp) after Console. Preserve notification identity, status, toasts and available actions. Verify expiry, cancellation and callback withdrawal against the live manager and mounted history.
Native adoption moved to [M4.3](MonaMacOSWorkspace.md#stage-2-adopt-common-project-defaults) so both platforms can use one acceptance pass.

Stage 1 delivered one dispatch per command and preserved hidden work across presenter changes. Reuse EditorHostToolTests and EditorShellTests for regression coverage.

#### Stage 1 evidence

At the Stage 1 pilot revision, MainFrame owned one [Console session](../../Engine/Source/Editor/MainFrame/Private/Panels/ConsoleSession.cpp). In a Mona Level workspace with the retained browser, set `DURIN_MONA_CONSOLE=1` to use [MConsole](../../Engine/Source/Editor/MainFrame/Private/Panels/MConsole.cpp). The footer and Tools menu share the Content Drawer slot. Window → Console opens a separate window with the same body. Set `DURIN_MONA_ACTIVITY=1` independently for [Activity History](../../Engine/Source/Editor/MainFrame/Private/Panels/MActivityHistory.cpp). The notification manager still owns expiry, action admission and cancellation. Remove either variable and restart to use the corresponding ImGui presenter. A failed tool-window mount falls back to Editor Tools.

Win64 Debug on 2026-12-27, base `3c220c431` with Stage 1 changes. Local artifacts live under `Build/MonaSharedToolsAndAssetEditors/3c220c431/`.

- [Host tests](../../Engine/Tests/Native/EngineTests/Private/ConsoleToolAdapterTests.cpp) cover Tab, Enter and repeat, Up, focus transfer between roots at scales 1 and 1.5, one hidden completion and no duplicate call. A burst beyond 5,000 records realizes fewer than 32 rows at 900 × 400. Manual scroll survives remount and preserves the top record ID when a receipt evicts older rows. Activity checks toast expiry, disabled and withdrawn actions, and cancellation once. EditorHostToolTests, EditorShellTests and ContentBrowserWorkflowTests passed 297 cases in `verified-ctest.log`. The two opt-in browser CSV diagnostics were off.
- Sandbox at 3200 × 1900 and 192 DPI with both flags enabled. In `console/`, run `help`, switch directly to Content Drawer and back, dismiss with Escape, then open the empty Activity window. In `window/`, type `help` in Window → Console, close with Escape and submit the preserved draft from the footer drawer. Both runs reported zero live surface buffers after shutdown. These are interaction checks. The final input-boundary and legacy handoff changes were covered by the subsequent build and regression run only.
- See the [M4.3 handoff](MonaMacOSWorkspace.md#stage-3-evidence) for later checks and retirement decisions. The Windows checks above establish pilot behavior only.

### Stage 2: Connect the retained asset editor host

- [x] Follow the Stage 0 trace through [AssetEditorSubsystem](../../Engine/Source/Editor/DurinEd/Private/Subsystems/AssetEditorSubsystem.cpp), [ToolkitManager](../../Engine/Source/Editor/DurinEd/Private/Toolkits/ToolkitManager.cpp) and [AssetEditorToolkit](../../Engine/Source/Editor/DurinEd/Private/Toolkits/AssetEditorToolkit.cpp). Separate presentation from existing lifetime and transaction decisions. Exercise a test toolkit before connecting Texture Editor.
- [x] Bind commands and panels to the active toolkit and registration generation. Preserve Edit/View, multiple resources, distinct window IDs, layout versions, menu extensions, restore and a usable legacy host for unmigrated tools.
- [x] Test failed mount and rollback, pending close, Save/Discard/Cancel, draft handling, reload, stale callbacks, project switch and shutdown during preview work. Reject presentation changes that would lose a pending operation.

Exit when one toolkit can transfer or recover without duplicate asset ownership, command dispatch or close decisions. Check AssetEditorFamilyTests, EditorShellTests and existing Material Editor host coverage.

#### Stage 2 evidence

The [toolkit fixture](../../Engine/Tests/Native/EngineTests/Private/Editor/AssetEditorLifecycleTests.cpp) mounts an independent Mona window on a widget root. An occupied root rejects the first attachment. Explicit focus recovers the same toolkit, panel tree and two documents. Switching to a legacy editor withdraws native commands. Reactivation rejects a captured Save and executes a fresh Save once. Repeated close, Cancel, Save, Discard, a close during attachment and host shutdown during preview refresh exercise the same owner. The [project switch test](../../Engine/Tests/Native/EngineTests/Private/Editor/LevelAssetEditorTests.cpp) verifies that a pending close blocks relaunch and a fresh request after cancellation produces one project argument.

macOS arm64 Debug on 2026-12-27, base `990ee440c` with Stage 2 changes. EditorOperationTests, EditorHostToolTests, AssetEditorFamilyTests, EditorShellTests, MaterialEditorInteractionTests and MaterialEditingPersistenceTests passed 574 cases. The monitor transfer test requires two displays at different scales and skipped. See `Build/MonaSharedToolsAndAssetEditors/990ee440c/host/final-ctest.log`. Existing fixtures cover property draft cancellation, reload, View restrictions, extension replacement, layout restore and legacy Material Editor interaction.

Use `990ee440c` as the pre-change native reference for Stages 3 and 4. Replay the [Families inputs](#stage-0-replay-set) with the same project, viewport, scale and focus, first closed and then open. Measure first correct pixels, steady preview and release separately. The fixture establishes host behavior only. Production rendering and native interaction remain with each tool.

### Stage 3: Adopt Texture Editor

- [x] Use the Stage 2 host for [2D textures](../../Engine/Source/Editor/TextureEditor/Private/FTextureEditorToolkit.cpp) and [volume textures](../../Engine/Source/Editor/TextureEditor/Private/TextureEditorVolume.cpp). Preserve per-asset zoom, channel, mip, axis and slice where supported. Verify switching resources, resizing and layout reset.
- [x] Route build settings, save, discard, undo/redo, refresh, cancellation and failure through existing actions. Cover pending compilation, payload inspection, reimport, package replacement, stale completion and preview release after close. Keep cube-specific browser details with their registered contributor.

Exit when each supported type opens from every supported browser route, presents the correct resource after change and reopens with the expected saved state. Compare pixels on a rendering host. Check AssetEditorFamilyTests, TextureTests and relevant import and property fixtures.

#### Stage 3 evidence

macOS arm64 Debug, 2026-12-27, base `0228d3a33` with Stage 3 changes. Local artifacts are under `Build/MonaSharedToolsAndAssetEditors/0228d3a33/texture/`.

- `final-ctest.log` records 384 passing cases across AssetEditorFamilyTests, TextureTests, TextureImportWorkflowTests, EditorPropertyTests, AssetDetailCustomizationTests, ContentBrowserWorkflowTests and TextureThumbnailTests. Both browser diagnostics ran. Browser cases exercise grid/list activation and held Enter. [Family cases](../../Engine/Tests/Native/EngineTests/Private/Editor/AssetEditorFamilyTests.cpp) exercise three open, refocus and release cycles per family, stale zoom callbacks, sRGB undo, redo, save, reopen and discard against a reloaded package. Volume controls retain XZ, slice 1 and Red across three sizes at 1.5 scale. Reset restores XY, slice 0 and RGBA independently of 2D. Existing cases cover read-only inspection, reimport failures, cancellation, replacement and late compilation.
- `volume-ctest.log` records two passing [Vulkan readbacks](../../Engine/Tests/Native/EngineTests/Private/ThumbnailVulkanTests.cpp). The 2D test checks sRGB, raw channels, alpha and aspect fit. The retained volume test encodes XYZ as RGB in a 2 × 2 × 2 image, selects slice 1 on each plane and samples four corners for each channel before releasing the display.
- The isolated Sandbox restored TEX_StoneHead and VT_Cloud_Base_Voronoi_128 on Metal. The owner confirmed both previews, channel, mip, axis and slice changes, resize and minimize/restore. The owner also confirmed Content Browser window reuse and close/reopen on the rebuilt editor. `reopen.log` ended with zero live surface buffers and a clean exit. The first interactive run reached the sample limit and is excluded from timing.

The four 300-tick Metal runs used the same project and 2560 × 1640 texture surfaces. `summary.txt` groups samples from frame 60 onward by the frame focus flag. These are same-build observations. No historical binary comparison, time to first correct pixel or total GPU memory measurement is claimed.

| Open previews | Focused frames | Frame interval median / p95 (ms) | Frame build median / p95 (ms) |
| --- | ---: | ---: | ---: |
| None | 241 | 16.662 / 17.053 | 0.095 / 0.179 |
| 2D | 213 | 16.673 / 16.948 | 0.124 / 0.231 |
| Volume | 240 | 16.662 / 17.073 | 0.103 / 0.181 |
| Both | 153 | 16.683 / 17.005 | 0.116 / 0.224 |

With both windows open the 88 unfocused frames measured 34.358 / 34.578 ms. Mona reported up to 1,203,700 bytes of surface storage for 2D and 820,088 for volume. All four runs reported zero live surface buffers at shutdown. Keep first-pixel timing, warm focus, interactive preview changes, minimize and per-texture GPU residency separate from these steady-state samples.

### Stage 4: Adopt Static Mesh Editor

- [x] After Texture Editor, apply the same host contract to [Static Mesh Editor](../../Engine/Source/Editor/StaticMeshEditor/Private/FStaticMeshEditor.cpp). Keep [preview](../../Engine/Source/Editor/StaticMeshEditor/Private/Widgets/StaticMeshPreview.cpp) state per resource. Preserve camera controls, framing, wireframe, readiness, bounds, LOD, slot and payload inspection.
- [x] Trace existing material assignment and reveal routes against the [M3 picker inventory](Archive/2026-12/MonaContentBrowser.md#picker-callers-and-migration-boundaries). Preserve read-only boundaries. Verify missing resources, rebuild, reload, narrow layout, tab changes and teardown with pending work.

Exit when the [inspector workflow](../Editor/Guides/StaticMeshInspector.md) survives close and reopen and preview ownership is bounded. Check StaticMeshMaterialTests, AssetEditorFamilyTests and targeted viewport coverage.

#### Stage 4 evidence

macOS arm64 Debug, 2026-12-27, base `94b2e2379` with Stage 4 changes. Local artifacts are under `Build/MonaSharedToolsAndAssetEditors/94b2e2379/mesh/`.

- The owner confirmed preview, controls and close/reopen in the isolated Metal Sandbox with GrayboxPawn and Sphere. The interactive run preceded the invalid-bounds fix. It exited cleanly with zero live Mona surface buffers.
- `verified-ctest.log` records 640 passes across StaticMeshTests, StaticMeshMaterialTests, StaticMeshThumbnailTests, StaticMeshSceneVulkanTests, AssetEditorFamilyTests, MonaViewportTests and ViewportTests. Five optional row and Outliner diagnostics skipped. `render-ctest.log` adds four passing ThumbnailVulkanTests covering material publication, section readiness, concurrent captures and scene release.
- [Preview tests](../../Engine/Tests/Native/EngineTests/Private/Materials/StaticMeshUpdateTests.cpp) verify that missing data and point bounds remove stale geometry, valid data restores the preview in one world and late wheel input is ignored after teardown. [Toolkit tests](../../Engine/Tests/Native/EngineTests/Private/Editor/AssetEditorFamilyTests.cpp) cover tab changes, layout reset at 720 × 420 and 1.5 scale, read-only state and reopen. Existing coverage includes rebuild, cancellation and unsupported reload.
- The inspector displays slot names and material paths. [Level Editor component details](../../Engine/Source/Editor/LevelEditor/Private/Customizations/StaticMeshMaterialSlotDetails.cpp) retain the material-filtered object picker, transactional override and reset, and Content Browser reveal. No assignment action moved to the inspector.

Seven rebuilt Metal runs used the same project and 2560 × 1640 preview surfaces. Each 300-tick run yielded 241 focused samples from frame 60 onward. Values in `summary.txt` are median / p95 in milliseconds.

| Open previews | Frame interval | Frame build | Sync |
| --- | ---: | ---: | ---: |
| None A | 16.664 / 16.982 | 0.100 / 0.152 | 15.881 / 16.209 |
| GrayboxPawn | 16.665 / 16.852 | 0.113 / 0.127 | 15.963 / 16.145 |
| Sphere | 16.664 / 16.858 | 0.106 / 0.121 | 16.034 / 16.249 |
| Both A | 16.693 / 33.336 | 0.128 / 0.240 | 15.923 / 32.487 |
| Both B | 16.753 / 33.375 | 0.135 / 0.185 | 15.945 / 32.559 |
| None B | 16.671 / 16.972 | 0.112 / 0.197 | 15.866 / 16.195 |
| Both C | 16.683 / 33.230 | 0.118 / 0.177 | 15.977 / 32.459 |

**Open performance check.** Two visible previews repeatedly raised p95 frame interval to about 33 ms. Trace Metal presentation and synchronization before attributing the increase. Mona surface storage peaked at 731,192 bytes for GrayboxPawn and 735,192 for Sphere. All runs ended with zero live surface buffers. These same-build samples leave historical comparison against `990ee440c`, first correct pixels, warm focus, background, minimize, interactive updates and GPU residency unmeasured.

### Stage 5: Adopt editor and project settings

- [ ] Migrate the [settings window](../../Engine/Source/Editor/MainFrame/Private/Settings/EditorSettingsWindow.cpp) and its registered pages. Separate page metadata and operations from drawing callbacks. Support incremental conversion with scoped withdrawal and a working destination for each unmigrated page.
- [ ] Verify category search, exclusions, direct page opens, reset, invalid edits, failed persistence and restart. Cover Appearance, Display, Viewport and Controls, Content Browser, Material Editor preferences and [project startup](../../Engine/Source/Editor/MainFrame/Private/Settings/GameMapsSettingsPage.cpp), including exact World assignment, clear and reveal.

Exit when every inventoried page opens through its original route and restores only accepted settings. Test disposable stores with EditorHostToolTests, EditorPropertyTests and ProjectAssetReferencesTests.

### Stage 6: Migrate remaining simple tools

- [ ] Work through Stage 0 rows one at a time. Candidates include Python Scripts, Plugins, Project Asset Upgrade, Export Game, About, import dialogs, slow tasks, confirmation windows and feature-owned browser dialogs. Trace each actual host before assigning work. Keep platform file dialogs and existing service boundaries.
- [ ] Preserve progress, cancellation, modal ordering, validation, restart requirements and error recovery. Use disposable projects and fake endpoints for destructive, external or restart actions. Verify provider withdrawal, hidden-host servicing and late callbacks after close.

Exit when every in-scope row has a retained default and tested recovery. List any complex editor dependency with its entry point, evidence and M5 owner.

### Stage 7: Verify integrated adoption and hand off to M5

- [ ] Run the complete Console to browser to asset editor to settings workflow. Include a still-immediate material editor, restart, corrupt layout recovery, supported live switches, exit cancellation and final shutdown. Check M2 Level and M3 browser routes independently, including forced ImGui while supported. After retirement check recovery with obsolete settings.
- [ ] Reconcile the Stage 0 matrix with production entry points and the [retirement rules](../Roadmaps/MonaRetainedEditorUI.md#panel-adoption-and-retirement). Retire eligible views, record remaining users and blockers, publish lasting contracts and update the roadmap. Hand complex workflows to M5 with their shared dependencies and fixtures.

Exit when all M4 workflows open, perform their existing operations and reopen on Mona by default, with evidence for the applicable checks and no unowned legacy entry.

## Adoption checks

Apply these checks per tool before switching its default. Stage 2 verifies infrastructure with a fixture and takes its first production acceptance in Stage 3.

- Follow the [build](../Agents/BuildAndRun.md) and [test](../Agents/Testing.md) workflows. Select the owner and affected consumers, including private test copies. Add missing cases to the owning target. Use an all-production build for shared host changes when bounded coverage cannot establish linkage across editor modules.
- For the [targeted comparisons](#stage-0-replay-set), match data, geometry, DPI and foreground policy. Compare retained, closed and any available legacy view on the same revision. Document the reference revision for native-only comparisons. Keep raw runs under `Build/MonaSharedToolsAndAssetEditors/<revision>/<tool>/`. Separate service waits, view CPU, first correct present, steady-state frame times, memory, live rows and preview residency. Report median and p95 where repeated samples apply.
- Check keyboard and pointer access, focus, multi-window DPI, applicable save failures, restart, recovery and resource release. Use headless tests during development. Verify native interaction and rendering on a suitable host before adoption. Keep unmeasured checks open and document any owner-approved change to scope.

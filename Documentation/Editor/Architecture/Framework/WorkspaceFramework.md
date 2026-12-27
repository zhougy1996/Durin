# Editor Framework, Toolkits and Documents

Summary: Define editor toolkits, document ownership, tab presentation, panels, commands, layout, and host integration.

Modules: AssetMaintenance, DurinEd, LevelEditor, MainFrame, MaterialEditor, StaticMeshEditor, TextureEditor

This document defines editor-host ownership, persistent settings, application
commands, asset-editor integration, tab presentation, and document lifecycle contracts.

## C++ Ownership Boundary

Shared editor infrastructure lives directly in `Durin`: toolkits, documents,
tabs, transactions, property editing, Actor/Component edit contracts, asset
retention, import support, previews, thumbnails, notifications, and settings.
Consumers and forward declarations use the owning namespace without compatibility
aliases. Existing responsibility-specific groups such as `Durin::TabLayout`,
`Durin::DocumentUI`, `Durin::AssetPicker`, and `Durin::DocumentPrivate` remain.

Concrete feature ownership follows this mapping:

| Previous namespace | Owning namespace |
| --- | --- |
| `Durin::Editor::Level` | `Durin::LevelEditor` |
| `Durin::Editor::Material` | `Durin::MaterialEditor` |
| `Durin::Editor::Texture` | `Durin::TextureEditor` |
| `Durin::Editor::StaticMesh` | `Durin::StaticMeshEditor` |
| `Durin::Editor::MainFrame` | `Durin::MainFrame` |
| `Durin::Editor::ContentBrowser` | `Durin::ContentBrowser` |
| `Durin::Editor::Startup` | `Durin::EditorStartup` |
| `Durin::Editor::AssetPicker` | `Durin::AssetPicker` |
| `Durin::Editor` shared contracts | `Durin` |

Feature-local `Workspace`, `Helpers`, `Testing`, `GraphEditInternals`, and other
implementation groups remain under their owning feature. Shared thumbnail and
source-reference internals use `Durin::ThumbnailPrivate` and
`Durin::SourceReferencePrivate`, respectively. Editor feature names
include `Editor` where needed to distinguish them from runtime asset domains.
The existing root-owned module entry points and reflected runtime classes stay
in `Durin`. Editor-only reflected asset definitions, asset editors, and thumbnail
renderers follow their owning C++ namespace; they are discovered by reflected
class relationships and `StaticClass()`, not persisted namespace strings.
Module lookup strings, asset class paths, and persisted window/document/layout
identities remain independent of this C++ migration.

## MainFrame Ownership

`DurinEd` owns the implementation-neutral `Durin::IMainFrameModule` lifecycle
contract and the bootstrap states under `Durin::EditorStartup`. `DEditorEngine`
uses this interface to drive main-frame startup and shutdown. `MainFrame` depends on that contract and owns the editor
root window plus its concrete implementation under
`Durin::MainFrame`. `FMainFrameSettings` stores the native window size and
maximized state together with the global UI scale and color theme in the stable
`EditorHostSettings.yaml` file. The historical settings filename and dock/window
identities remain unchanged for compatibility; C++ APIs use MainFrame naming. When that file does not exist, the host uses
monitor-derived defaults and creates it when host display state is first
persisted. The reflected `DEditorEngine` remains in `Durin` and does not depend
on `MainFrame` headers.

`LevelEditor::FLevelEditorWorkspaceSettings` persists only Level workspace state
such as viewport cameras, gizmo preferences, and Details layout.
`ContentBrowserSettings.yaml` independently persists browser presentation.
When the new file is absent it starts from defaults and does not read retired
Level Editor browser keys.

## Retained dock profiles

In two-window project mode, MainFrame opens [dock settings](../../../../Engine/Source/Editor/MainFrame/Private/Settings/DockSettings.cpp) under the launch configuration directory. The immediate-only path skips these files. Each file carries a schema version, scope and profile version. The [host policy](../../../../Engine/Source/Editor/MainFrame/Public/Workspace/DockSettings.h) pairs the workspace roots with the selected browser. `MonaWorkspace/Level.dock` contains the [Level profile](../../../../Engine/Source/Editor/LevelEditor/Private/Workspace/LevelDockProfile.cpp). Its viewport occupies the left side. Outliner takes the top 35% of the 24% right column, above Details.

The [dock model](../../../Runtime/Application/MonaWidgets.md#dock-layout-values) uses scope, panel and optional document instance keys. Declare available panels before restore. Bind live factories separately through [FDockSpawners](../../../../Engine/Source/Editor/DurinEd/Public/Framework/DockSpawners.h). Keep the registration token for the provider lifetime. The projection holds live widgets. Releasing a token invalidates that factory and its weak instance cache, even during creation.

Reads are bounded to 512 KiB, 32 areas, 256 keys and 16 tree levels. Loading never rewrites input. Unreadable, incompatible or invalid layouts use that scope's default and block normal writes. An explicit reset first copies rejected input to the sibling `.rejected` file. A failed backup or atomic replacement leaves the committed model unchanged. Reset Editor Layout targets Host. Reset Active Editor Layout targets Level only while Level is active. Existing immediate presentation and toolkit settings remain independent.

### Level surface and panel lifetime

The [workspace shell](../../../../Engine/Source/Editor/MainFrame/Private/Workspace/WorkspaceShell.cpp) replaces the startup content once a Level session is available. MainFrame owns one projection per area, the command menus, toolbar and the route back to Editor Tools. The primary keeps its native caption. **Window** reveals a panel or resets the Level layout. **Float** moves a panel to a chosen display. Closing a floating window returns its panels to the primary.

[Workspace bars](../../../../Engine/Source/Editor/MainFrame/Private/Workspace/WorkspaceBars.cpp) use the same command handles in every native area. **File**, **Edit**, **Play**, **Tools**, **Window**, **Float** and **Help** query their entries when opened. Below 620 logical units the toolbar uses named icons for history and play. Below 480 units **Commands** combines the menus into one scrollable list. Below 330 units the toolbar collapses. The combined menu still includes the Level layout, monitor destinations and workspace switch. Use the wheel or Up and Down to reach offscreen commands. Escape returns to the anchor.

The optional [Rendering Diagnostics](../LevelEditing/ViewportRenderingDiagnostics.md#statistics-and-inspection)
panel reuses its existing tab when open. On first open, LevelEditor chooses a
stack separate from the scene using the layout fitted to the current window.
When the stacks collapse into a single viewport group, MainFrame opens a
floating area on the primary window’s display. Dock settings preview the open
and float together so a failed reservation cannot persist an intermediate tab.

The Level toolkit mounts [MLevelViewportPane](../../../../Engine/Source/Editor/LevelEditor/Private/Viewport/MLevelViewportPane.h) in the active stack. The scene panel keeps both image sources alive across transfers. The toolbar holds weak command lists for the viewport client's gizmo and the workspace's framing action. Each click restores image focus and dispatches the registered command directly, including after chord reassignment or removal. Read-only presentation disables the tools. The checked mode follows the gizmo.

[MLevelViewport](../../../../Engine/Source/Editor/LevelEditor/Private/Viewport/MLevelViewport.h) maps the arranged scene rectangle to pixel input for picking and gizmos. The toolbar occupies its own row. The camera header and image occupy a higher overlay slot, so clicks there never reach the scene. Play outlines paint inside the scene without changing its geometry or adding a hit target. Only the active host presents the scene. Embedded play input follows the hosting window.

The Level toolkit implements [IRetainedWorkspace](../../../../Engine/Source/Editor/DurinEd/Public/Framework/RetainedWorkspace.h). Each panel creates its content once per session and reuses it across tab changes. With no shell, the same factories supply companion windows. In the shell, **Window** and the pilot menu entries request docked content. Focus goes to the Outliner tree or Details search when available. Hiding a panel detaches its body. Closing the session releases the history and property subscriptions.

On the editor tick, MainFrame applies queued edits and reserves any new native surfaces hidden. It transfers panel bodies before showing new windows and retiring obsolete ones. The same tick refreshes mounted panels, command availability and the retained browser before rendering. Immediate input following that tick can queue work for the next tick. A compact presentation temporarily combines stacks when the available Level area cannot fit the panel controls. Expanding restores the stored splits. Only explicit layout edits publish settings.

### Live Level workspace switch

In the two-window host, choose **Window > Use ImGui Workspace** from Mona or Editor Tools. Choose **Window > Use Mona Workspace** in Editor Tools to return. The primary retains the **Editor Tools** entry and owns exit throughout. A live change lasts for the session.

MainFrame queues the application command and checks the Level session at the next frame boundary. Play, capture, drag, modal prompts, unfinished transactions and rejected deactivation prevent transfer. [FWorkspaceTransition](../../../../Engine/Source/Editor/MainFrame/Public/Workspace/WorkspaceTransition.h) retains the committed choice while LevelEditor prepares the other presentation. The old retained tree survives an ImGui trial with its scene collapsed. Returning to Mona mounts a candidate shell and focuses its viewport. The editor keeps the same toolkits, selection, history, world and scene source.

With a world open, LevelEditor waits for a fresh receipt from the destination composition window. Failure, a generation change, lost admission or three seconds without presentation restores the previous host. An empty Level workspace has no scene receipt to await. The switch never resets saved profiles. After an initial mount failure, Editor Tools remains available for retry.

The default Mona workspace uses `MonaWorkspace/HostBrowser.dock`
independently of `Host.dock`. A corrupt browser profile stays protected until explicit reset,
which saves the rejected file as `HostBrowser.dock.rejected`. Set
`DURIN_MONA_CONTENT_BROWSER=0` before launch to use the fallback profile and
ImGui browser. MainFrame checks browser handoff readiness before switching
workspaces and ticks the immediate controller when Tools is hidden.

**Tools > Content Drawer** opens the [default browser](../Assets/ContentBrowser.md#panel-and-presenter-lifetime) on the primary surface. The ImGui browser opens in Editor Tools. If the required retained view cannot mount, startup falls back to Editor Tools and a live switch keeps the existing workspace. Only immediate browser dialogs require Editor Tools. Native dialogs follow the [browser host phases](../Assets/ContentBrowser.md#panel-and-presenter-lifetime). The application owns drawer commands across both families. Reveal the host before consuming a pending request and allow reappearing tabs to acquire focus first. The drawer defers automatic focus-loss dismissal during its own drag. Explicit dismissal still detaches the source. A Content Browser drag carries asset identities across windows. The Level image validates the source and records the drop in image pixels. At refresh the panel checks the scene generation, editability and catalog entries before calling the same placement service used by ImGui. A pending placement is consumed once.

## Settings Window

[MainFrame](../../../../Engine/Source/Editor/MainFrame/Private/Settings/EditorSettingsWindow.cpp)
presents local and project settings in one native Mona tool window. The workspace
tick consumes each open request once, even when Editor Tools is hidden. Edit →
Editor Preferences opens Appearance. Edit → Project Settings opens Maps.
Direct requests clear the filter and focus the existing window. Search matches
category, setting keywords, description and scope. Exclusions prefixed with
`-` take precedence over comma-separated alternatives.

[DurinEd](../../../../Engine/Source/Editor/DurinEd/Public/Settings/EditorSettings.h)
owns the game-thread registry and scoped page registrations. A contributor
describes its current fields and operations through `ISettingsForm` and owns
validation and persistence. MainFrame supplies the controls and rejects callbacks
from an old form or registry revision. A replacement registration with the same
page ID initializes a new session. Changing unrelated registrations preserves
the current Maps draft.

Appearance publishes the saved theme and scale to the shared Mona style source
and updates the immediate host. Display applies VSync and frame limits after a
successful write. Viewport and Controls, Content Browser, Material Editor and
Material Instance Editor use their respective workspace or profile stores.
Failed changes show an error and restore accepted values.

Maps uses the retained object reference control with exact World matching.
The editor startup map is restricted to the project mount. Both fields support
clear and Browse to Target. Assignment changes the draft only. Revert reloads
disk state and Apply submits the changed paths together. Play disables edits.
Selecting or reopening the page initializes its draft from saved settings.

Restore page defaults resets only the preferences on that page. It preserves
window geometry, per-level cameras, browser navigation and pane widths, material
graph viewports, and unrelated settings. Project settings do not expose an
automatic reset action.

Low-frequency preference editing is centralized in this window. The browser's
view-options popup links to Content Browser preferences; the material Window
menu links to Material Editor preferences; rendering diagnostics reports VSync
read-only and links to Display. Right-clicking the viewport snap button or using
its overflow menu opens Viewport and Controls instead of a separate snap editor.
High-frequency contextual controls remain local: view switching, panel visibility,
camera speed, grid/statistics visibility, snap enablement, and Ctrl-wheel thumbnail
resizing. These controls continue to share the same state as their settings pages.

## Startup Initialization

`DEditorEngine::Init()` constructs MainFrame through
`IMainFrameModule::CreateDefaultMainFrame()`. Launch then calls
`DEditorEngine::Start()` to initialize project services and workspaces synchronously.
[MainFrame window ownership](../../../../Engine/Source/Editor/MainFrame/Private/EditorHostWindows.cpp)
uses Mona for Windows and macOS projects. Launch and MainFrame share the
[process startup decision](../../../../Engine/Source/Editor/DurinEd/Private/Editor/EditorWindowPresentation.cpp).
On Windows and macOS the primary also hosts the Mona Project Browser when
no project is active or startup fails. Editor Tools stays hidden in this mode.
Other platforms keep a single immediate workspace host. The live Level
workspace switch remains available for the current session.

Both windows start with the configured dimensions and maximized state.
The primary owns the persisted maximized state. It uses a system frame and
presents the Level workspace. Editor Tools hosts the ImGui viewport, loading
UI and legacy tools. After a successful Level mount with
Level or a native toolkit active, MainFrame requests that the loading window hide through the
normal close checks. **Editor Tools** reveals it again. Mount failure keeps
the immediate host available. A fresh installation needs no dock files.

`TickMainFrame` consumes queued workspace and visibility requests before
rendering. A separate Tools window can hide unless PIE, exit, pending close,
a modal, a drag or deactivation veto prevents it. The immediate presenter
reports modal and drag state after drawing. Hiding detaches its draw callback.
Explicit reveal and immediate destinations restore it before showing Tools.
MainFrame presents pending asset close and exit decisions on its tick through
Mona's `AddModalWindow`. Cancel has initial focus. The exit policy owns Save All,
discard and cancellation, including exit for a plugin restart.
After approval, MainFrame requests engine exit even when independent asset
windows remain open. Cancellation leaves the session intact. The engine loop
lets the current callback return before PreExit closes toolkits and releases
windows. Closing an individual asset window still uses its toolkit policy.
The [presentation checks](../../../Runtime/Application/RuntimeLifecycle.md#startup-responsibilities)
apply to automation and do not gate service initialization.

Project providers and roots start before the initial content scan. DurinEd
reconciles Editor subsystems after each module batch and before creating the
corresponding consumers. `IMainFrameModule::LoadWorkspaceModules()` starts
workspace providers; `InitializeWorkspaces(OutError)` creates their consumers,
clearing the diagnostic on success and preserving it on failure. Callback-driven
shutdown stops subsequent initialization. Project Browser skips project work.

Editor publishes Ready or Failed service readiness before `Init()` returns.
Expected project/workspace failures retain the interactive browser/error UI;
base host construction failures use the normal partial-startup unwind. Widget
callbacks only present state and never advance initialization. The runtime
[lifecycle contract](../../../Runtime/Application/RuntimeLifecycle.md) owns the
process result and shutdown ordering.

Once services are Ready, DurinEd attempts the editor startup map. Set
`Editor.StartupMap` in `Configs/Project.yaml` to choose an editor map independently
of `Game.DefaultLevel`. The MainFrame-owned Maps page in Project Settings edits
both selections through `DGameMapsSettings`. An empty or absent startup value
skips the load.
Startup keeps the initial empty world until the candidate map is ready to
publish. A failed load reports its reason through editor feedback and leaves
the workspace available. A successful load publishes through the normal map
change notification, document association and viewport restoration.

Normal editor ticks drain tools/scripts, update Worlds, then call
`IMainFrameModule::TickMainFrame` before rendering and ticking notifications.
MainFrame updates window settings, project upgrades, documents, Python snapshots,
Console receipts/logs and transaction feedback there. These services do not
require drawing and continue on minimized frames; modal continuations do not
reenter editor ticks. Python/MCP providers own service startup and shutdown.

Automation separately observes the ordinary initial request's outcome and its
current document association. A completed open is historical success even if its
document subsequently closes; that closure can fail automation's initial-document
requirement without changing the request result. Scene readiness then uses
`FSceneViewport::QueryPresentation` with the current generation and the exact
composition window supplied by Launch. Auxiliary windows, stale receipts and
replaced mappings cannot satisfy the gate. With no scene, automation waits for
the main window's successful presentation. These checks do not read profiling or
consume resize/presentation-policy requests.

Shutdown closes admission, invalidates document callbacks and retires workspace
consumers before MainFrame and presentation resources. Async document completion
remains owned by the ordinary frame; it cannot publish through a retired host.

## Application Commands

`MainFrame` owns the stable application menu structure. The shell keeps File,
Edit, Tools, Window, and Help as the compact top-level surface, including
application-owned commands such as About. The Help → About Durin window
shows the engine version and the active backend reported by RHI.

**File → Open Project** asks MainFrame to open the same Project Browser
in a separate Mona window. Enter or double-click opens a recent project.
**Open Other Project** uses the system file picker. Removing a recent entry
updates project history only. Escape, closing the window or choosing the
current project returns to the workspace. MainFrame checks the selected
descriptor before requesting a switch, waits for the normal document and
package exit decision, then checks the descriptor again before relaunch.
A pending asset close blocks a new switch. Cancellation preserves the session.

Registered workspaces may contribute File, Edit, and Window subcommands but
cannot add or replace top-level menus. Activating a document changes only the
target of Save, Undo, and Redo. Workspace-local actions belong in that editor's
toolbar or panels rather than replacing the application menu bar.

MainFrame registers application actions in the editor subsystem's application list. Toolkit initialization creates a child list for Save Current, Undo and Redo. The Level toolkit adds its Level and Play World commands after initialization. Panel lists inherit the owning workspace. Resolve a handle by context and command name, then use the same list for availability and invocation. For example, `MainFrame.ContentDrawer` drives Ctrl+Space, Window → Content Drawer and the status button. Window → Content Browser independently controls the docked panel.

[Activation](../../../../Engine/Source/Editor/DurinEd/Private/Subsystems/AssetEditorToolkits.cpp) belongs to the asset editor subsystem. Floating Outliner and Details windows request activation through their weak Level toolkit. A veto preserves the current toolkit. Nested activation during deactivation is rejected. Menu opening captures the toolkit, active document, activation version and native focus version. Closing or switching targets invalidates the command even if the same toolkit later regains focus. Extension withdrawal retires its handles before an ID can be reused.

[Command routing](../../../Runtime/Application/MonaWidgets.md#command-lists) gives local input priority. The immediate host checks unclaimed shortcuts after drawing focused tools. The retained shell, docked panels and companion windows use the same workspace list. PIE owns its session controls. A disabled session control on a game-owned press still goes to gameplay under the game input contract.

## Editor Host Presentation

The Level Editor internal layout is viewport-first: Scene Viewport occupies the
left side, while World Outliner and Details form the right column. It contains
no Content Browser, Console, Activity History, status bar, or bottom drawer.
Reset Active Editor Layout affects only that workspace's internal panels.

The retained primary reserves the bottom row outside the host dock and its drawer overlay. [FStatusBar](../../../../Engine/Source/Editor/DurinEd/Private/Widgets/StatusBar.cpp) uses the owning toolkit's command list and a weak reference to MainFrame's status state. Content Drawer stays visible. Below 500 logical units, More groups Console and Activity and the unread count remains on the strip. The Tools menu uses the same commands. In a Mona workspace the [Console](../../../../Engine/Source/Editor/MainFrame/Private/Panels/MConsole.cpp) shares the retained Content Drawer slot. **Window > Console** moves the same body to a separate window. The shared session retains the command draft and consumes results even while hidden. Opting out of the retained browser also routes Console to Editor Tools.

Both the Level footer and Editor Tools route [Activity History](../../../../Engine/Source/Editor/MainFrame/Private/Panels/MActivityHistory.cpp) to one Mona window owned by MainFrame for the editor session. Switching Level presentation leaves this window independent of the dock tree. A failed mount reports a warning without adding it to history. The next Activity command opens the same session history. A focused utility window returns focus to its previous visible window on close.

The primary presents up to five notifications while Editor Tools is hidden or minimized. Visible Editor Tools draws the immediate overlay. Both presenters prioritize active progress and use the [notification manager](EditorSubsystems.md#notifications) for dismissal, action eligibility, cancellation and expiry. Dismissal leaves the session history intact.

Set `DURIN_MONA_CONSOLE=0` before launch to route Console to Editor Tools. An unset variable or `1` selects the retained Console when the retained browser is available. A failed Console mount hands the pending request to Editor Tools.

MainFrame owns the singleton Content Browser and Console surfaces, Activity
History, notification toasts, the global status bar, and the selected bottom
Drawer tool. The ImGui drawer is anchored below the host dock space, retains the
existing focus-loss and drag-leave dismissal behavior, and submits each tool
body at most once per frame. Dock in Layout opens the selected tool as an
ordinary host-dockable window. Selecting a docked tool focuses it; selecting
the active drawer tool closes the drawer.

`Ctrl+Space`, the status-bar actions, Content Browser reveal requests, and the
application Window menu all route through MainFrame host state regardless of
the active workspace. Content Browser mutations are disabled during Play while
read-only navigation, search, reveal, and asset opening remain usable. The same
host policy reaches feature-owned import presenters, so a dialog opened before
Play cannot submit new work after Play starts. Console and Activity History
remain usable. Console polling, unread counts,
transaction feedback, notification aggregation, and toasts update once per host
frame even when the Level workspace root is hidden. Reset Editor Layout
restores global tool defaults without resetting any asset-editor layout.

## Asset Editor Integration

[Asset editors](AssetEditors.md) owns definition dispatch, toolkit ownership,
closing, hosts, and restoration. MainFrame enumerates ToolkitManager snapshots
for menus, drawing, close confirmation, and exit preparation. It owns presentation
hosts and closes toolkits after exit/save policy settles, before feature services
and rendering stop.

Level uses a specialized reflected editor and level controller. Startup,
scene activation and PIE remain with Engine/Level services. MainFrame owns
project switching through the application exit flow.
Feature modules register their own contributions and drain work before unloading;
weak browser contexts reject callbacks after their host stops.

## Toolkit Assets And Current Level

The Toolkit owns the edited asset or group of assets. The asset editor
subsystem indexes the current associations and owns pending close requests.
Immediate workspaces use `FEditorTabWindow` and `FTabManager`.
[FMonaAssetEditorToolkit](../../../../Engine/Source/Editor/DurinEd/Public/Toolkits/MonaAssetEditorToolkit.h)
owns a native Mona window, document tabs, a preview and Details splitter,
and a persistent `IMonaDetailsView` for each texture or static mesh toolkit.
Both presentations derive tabs from the toolkit's current collection and route
selection, close requests and history through the same editor services.
The Mona toolkit binds the active asset on activation and package replacement.
Each editor supplies its own toolbar, preview and Details customization.

The [static mesh editor](../../../../Engine/Source/Editor/StaticMeshEditor/Private/FStaticMeshEditor.cpp)
is read-only. Its `FAssetPreviewHost` presents an offscreen scene through
`MViewport`. Left drag orbits, middle drag pans and the wheel zooms. Each
document retains its camera and wireframe setting. Switching tabs or minimizing
suspends the previous preview. The LOD selector changes the statistics shown
in Details without forcing a render LOD.

The [texture workspace](../../../../Engine/Source/Editor/TextureEditor/Private/Workspace/TextureWorkspace.cpp)
uses the class customization for build settings and resource status. It adds
source, volume and payload diagnostics only to its own view. View mode allows
preview changes and disables asset writes.

The viewport presents the retained `FTexturePreview` output through
`IViewportDisplaySource`. The preview owns upload and display conversion.
The viewport owns clipping, pan and physical-pixel 1:1 mapping. Ctrl + wheel
zooms and middle drag pans. Fit clears the pan offset. Material graph previews
still use immediate backend registration.

`FAssetEditorSession` provides package save/discard and requesting-editor
transaction commands for editable property-based Toolkits. The Texture Editor
retains build cancellation and save admission, and the StaticMesh Inspector
keeps its read-only preview. MainFrame renders the subsystem's oldest pending
close request and submits Save, Discard, or Cancel to the subsystem.

The Level Toolkit uses its own dock space and reads the current level from the
editor world. It owns interactive level transitions, viewport state, and the
workspace context. The context tracks the displayed world and level. Changing
either clears the selection. Synchronizing the same world and level prunes
invalid selections.
Closing the Level Editor window preserves the current world. Close Level runs
the map-close workflow.

Interactive activation of the current level focuses its Toolkit and preserves
the world and undo history. When switching or closing levels, the Toolkit
presents Save, Discard and Cancel for unsaved changes. Switching also
includes dirty disk-backed map packages eligible for collection. The Toolkit
keeps one pending request while awaiting a decision. Cancellation and save
failure preserve the current level. An untitled level uses Save Level As.

The pending request owns the Mona form exposed through
`IRetainedWorkspace::GetDialog`. MainFrame presents it over the workspace,
blocks background commands and restores focus on dismissal. The alternate
workspace hosts the same form in a tool window. Input queues a choice for
the next Toolkit update, even when Editor Tools is hidden. Save Level As
validates the source level, edit access and destination before resuming
a pending close or switch. A rejected path stays editable in the form.

Editor startup uses the same map publication path once the startup map loads.
Scripting `DLevelEditorSubsystem::LoadLevel` calls
`DEditorLoadingAndSavingUtils::LoadMap`; true means the requested map is active.
The Level Toolkit reads the current level from the editor world. It opens
with or without a current level, and the host focuses its window directly.

The editor engine asks the active workspace to settle viewport edits through
`OnPrepareMapTeardown`. Mode exit ends gestures while their original targets
remain valid. A rejected preparation preserves the current world and transaction
history. Without a workspace binding, the engine deactivates its modes directly.
Ordinary toolkit `RequestDeactivate` settles Details editing and preserves the
viewport mode and selection. The engine handles load failure feedback and
blank-map recovery. Direct asset opening rejects never-saved level packages
and searches for the first valid level. The file utility and
scripting entrypoints load synchronously. `Handled` reports
asset-command dispatch, while the file utility bool and scripting World result
report actual loading success.

The editor engine owns map teardown and loading for both reopening and switching
levels. Once it validates the target and the workspace accepts teardown, it
resets transaction history, notifies views to release selection and viewport
bindings, and destroys the old world, including its timers, subsystems,
components and scene. `MapChanged` carries teardown and publication
notifications. The engine logs observer exceptions and continues the operation.
Map packages are collected before reading the target from disk. Remaining
external references reject loading with a diagnostic. After a destructive load
failure the engine creates a fresh editor world with an editable transient
level. The Toolkit displays a transient level as `Untitled` and lists a
persistent level as its edited asset. An empty editor world has no level to
save.

Save Level As writes a copy to a new package and then prepares to activate it.
If preparation fails, the current world and its history remain active and the
new package remains on disk. When activation succeeds, the Level Toolkit captures
the outgoing viewport state, restores the incoming state and updates the asset
association through the map notifications.

Close Level runs the unsaved-level workflow and detaches the map through the
editor engine. Cancellation preserves the current level and window. Closing
the Level Editor window saves viewport preferences and releases its view state
while the current map remains active. The Editor continues to include dirty
map packages in its application save workflow after the window closes.

MainFrame startup presents inline bootstrap/presentation progress and observes
the default thread-local feedback context for
[modal slow tasks](../../../Runtime/Core/SlowTasks.md#editor-presentation-and-execution)
on editor ticks independently of the Tools window. Editor map
loading is synchronous and has no cancelable modal or synthetic phase queue.
Save confirmation precedes interactive loading. Preflight rejection preserves the
previous document; an admitted load failure attempts a fresh untitled map, even
if the previous World survived. See [runtime lifecycle](../../../Runtime/Application/RuntimeLifecycle.md)
for the separate asynchronous runtime map-change contract.

Level, Material, Texture, and StaticMesh workspaces report loading failures
through editor feedback. The [asset loader](../../../Runtime/Assets/Packages/AssetPackages.md)
provides the failure cause. Detailed compatibility findings belong to Asset
Compatibility Audit. Each request captures package ownership
before loading so rejection or activation failure releases only packages
introduced by that request; packages that were already loaded remain owned by
their existing users.

Workspaces expose no save, discard, repair, open-without-saving, or data-loss
action for an incompatible package. Engine's ordinary-save guard remains the
final persistence boundary if another caller bypasses the workspace policy.

The `StaticMeshEditor` workspace is presented as **StaticMesh Inspector** and is
strictly read-only. Its definition creates toolkits with closable internal
documents. Each document owns an isolated preview world and viewport, supports
orbit, pan, zoom, framing, and solid/wireframe presentation, and releases its
mesh component before destroying the scene. Its active document never becomes
dirty and never enables global Save.

Project asset upgrades are an on-demand application flow rather than a
workspace document. MainFrame owns **Tools > Project Asset Upgrade...**, with an
explicit read-only check, recommendation preview, confirmed application, and
retained outcomes. Neither startup nor opening/drawing the window launches an
audit. **Check Project Assets** refreshes the registry and captures reflection
and package inputs; worker inspection remains asynchronous and cancellable.
The result list defaults to recommendations and issues, with unchanged assets
available on demand. Upgrade plans preserve revision, fingerprint, dirty-package,
and writable-mount checks in the Developer `AssetMaintenance` service shared
with offline `DurinAssetTool` commands.

Both Tools menus open one native Mona window. MainFrame settles close requests
before advancing the next package. The presenter retains the audit and outcomes
independently of the widget tree and checks write permission and catalog revision
again at confirmation. Closing defers the flow and requests cancellation before another package; a
project identity change drains the old audit and clears old plans. Each package
is atomically published, so already completed writes survive cancellation or
later failure. Results remain available on reopening, and a new check is explicit.
The window can reveal a package through the host-owned Content Browser. There
is no separate asset-maintenance Toolset or automatic startup scan/cache in this
flow. `DurinGame` does not select or link `AssetMaintenance`.

The Level workspace composition root constructs panels and level lifecycle services in
dependency order, while panel and dialog presenters remain module-private
implementation details.

Class-filtered asset selection uses the `DurinEd` asset picker. Mona carries
canonical asset paths. ImGui also carries a class hint. Both validate against
the live catalog before assignment. Hard references load and assign the
object. Soft references retain the canonical path without forcing a load. Incompatible,
malformed, disabled, or out-of-prefix drops do not mutate the property. Its
optional path prefix limits candidate enumeration without retaining a loaded
current selection.

## Related Documentation

- `Documentation/Editor/Architecture/LevelEditing/PlayInEditorArchitecture.md`
- [Property Details views](../PropertyEditing/PropertyDetailsViews.md)
- `Documentation/Editor/Design/UIStyle.md`
- `Documentation/Editor/Guides/StaticMeshInspector.md`
- `Documentation/Runtime/Application/RuntimeLifecycle.md`

`DLevelEditorSubsystem` belongs to LevelEditor. Core `Misc/FileHelper.h` owns
byte and text file I/O; DurinEd `FileHelpers.h` owns editor map/package loading
and saving. `FEditorModeTools` and its host-owned storage belong to DurinEd.
Unlike UE's declared UnrealEd/LevelEditor circular link dependency, this build
keeps linked dependencies acyclic: FileHelpers accesses the actual mode manager
directly through the UE-style accessor, with explicit host selection.

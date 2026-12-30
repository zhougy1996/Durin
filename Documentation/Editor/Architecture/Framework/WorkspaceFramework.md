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
aliases. Existing responsibility-specific groups such as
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

### Workspace ownership

MainFrame owns a [Mona docking session](../../../Runtime/Application/MonaWidgets.md#session-ownership-and-invocation)
bound to the primary window. It supplies decoration, edit guards and storage.
The session associates the Level child with the Host's pinned Level tab.
The shell looks up that child for Level commands and uses `InvokeTab` to
reveal the panel in its owning window. LevelEditor supplies panel content
and toolkit admission. Asset document keys and close decisions stay with
the respective toolkits.

The Level Major stays pinned. The global Host accepts tab wells and
floating windows. MainFrame adds the global Content Browser descriptor
to the [Level profile](../../../../Engine/Source/Editor/LevelEditor/Private/Workspace/LevelDockProfile.cpp)
and registers its provider only on Host. Local factories handle Level
panels. Window commands retain the full key and provider guard through
deferral. **Float Panel** uses the manager currently holding the tab.

### Current profile storage

[Dock settings](../../../../Engine/Source/Editor/MainFrame/Private/Settings/DockSettings.cpp)
store `MonaWorkspace/Workspace.dock` under the project's launch configuration
directory. A `MonaWorkspace 1` header precedes Host and Level `MonaDock 2`
records with explicit registration scopes. Reads allow at most 1 MiB for
the workspace. Each profile allows 32 areas, 256 keys and 16 tree levels.
The default Level viewport occupies the left side. Outliner takes the
top 35% of the 24% right column, above Details.

### Shared placement and recovery

Bind the main child and register providers before `LoadDockWorkspace`.
Mount Level before Host and keep restored foreground selections.
The root timer coalesces edits from both managers into one atomic
replacement. **Window > Reset Layout** offers **Main Workspace** for
Host, **Level Editor** for Level and **Asset Editor** for individual
standalone editors.

Only an absent workspace file permits [legacy import](../../../Plans/MonaDockingArchitecture.md#legacy-migration-cases).
Keep the schema-1 originals `HostBrowser.dock` and `Level.dock`. A visible Host split wraps the Level tree or joins
the Viewport stack at compact size. Preserve a background tab in the
Host well. A rejected legacy file blocks publication until its scope
resets, while a valid sibling can still load. A rejected workspace
requires a Host reset. Preserve rejected bytes in a `.rejected` backup
before replacement. Retry if backup or replacement fails.

Reset changes the chosen logical layout only. A browser in another scope
stays there. Resetting its current scope removes its placement and makes it
available through the drawer after admission. A veto leaves both layouts
unchanged. Independent asset editor settings stay outside the snapshot.

### Level surface and panel lifetime

The [workspace shell](../../../../Engine/Source/Editor/MainFrame/Private/Workspace/WorkspaceShell.cpp) replaces the startup content once a Level session is available. Mona creates floating windows on the selected display. MainFrame supplies a bound caption, activation handler and command source for each floating window. The floating frame contains only its docking area and insets. Panel-local controls travel with the panel. Opening **Window** queries the current displays. Each floating area manages its window through a weak reference. Host and Level share the active workspace edit policy. LevelEditor activates the toolkit and settles edits before live panel detachment. The shell restores focus by tab key on foreground notification. Each tab manager collects its layout from the mounted areas. The [browser presenter](../Assets/ContentBrowser.md#panel-and-presenter-lifetime) resolves live ownership across managers and restores the drawer on failed docking. Window resizing only changes the space allotted to each pane. The primary keeps its native caption. **Window** reveals a panel or resets the Level layout. **Window > Float Panel** moves a panel to a chosen display. Closing a floating window normally returns its panels to the primary.

[Workspace bars](../../../../Engine/Source/Editor/MainFrame/Private/Workspace/WorkspaceBars.cpp) belong to the primary window. MainFrame builds the application menu once above the Host and mounts the Level toolbar inside the Level Major. Floating windows inherit the workspace commands for shortcuts without rebuilding either bar. Below 620 logical units the toolbar uses compact icons for history and play. When space runs out, **Commands** lists only the top-level menus that no longer fit and **More** lists only the clipped toolbar actions. Both preserve the original order and omit hidden entries. The asset submenus capture targets on open and hold toolkits weakly. Use the wheel or Up and Down to reach offscreen commands. Escape returns to the anchor.

The optional [Rendering Diagnostics](../LevelEditing/ViewportRenderingDiagnostics.md#statistics-and-inspection)
panel opens in a separate 1280 × 800 logical window on the primary window's
display. Both entry points activate an existing tab in place, including an
explicitly docked tab. Closing a window containing only this panel hides it.
A failed window reservation leaves the primary layout unchanged.

The Level toolkit mounts [MLevelViewportPane](../../../../Engine/Source/Editor/LevelEditor/Private/Viewport/MLevelViewportPane.h) in the active stack. The scene panel keeps both image sources alive across transfers. The toolbar holds weak command lists for the viewport client's gizmo and the workspace's framing action. Each click restores image focus and dispatches the registered command directly, including after chord reassignment or removal. Read-only presentation disables the tools. The checked mode follows the gizmo.

[MLevelViewport](../../../../Engine/Source/Editor/LevelEditor/Private/Viewport/MLevelViewport.h) maps the arranged scene rectangle to pixel input for picking and gizmos. The toolbar occupies its own row. The camera header and image occupy a higher overlay slot, so clicks there never reach the scene. Play outlines paint inside the scene without changing its geometry or adding a hit target. Only the active host presents the scene. Embedded play input follows the hosting window.

The Level toolkit implements [IRetainedWorkspace](../../../../Engine/Source/Editor/DurinEd/Public/Framework/RetainedWorkspace.h). Each panel creates its content once per session and reuses it across tab changes. **Window** requests docked content. Focus goes to the Outliner tree or Details search when available. Hiding a panel detaches its body. Closing the session releases the history and property subscriptions.

Docking controls defer input to their tab manager outside widget traversal. MainFrame checks browser yield and toolkit guards. The Level toolkit rejects layout edits during play or pending operations. Mona keeps a new native surface hidden until the transfer commits. The shared save runs after 500 ms without further changes. Unmount collects the final floating placements and flushes pending changes. Failed writes retry after five seconds while the manager remains alive.

### Level workspace startup

MainFrame mounts the Mona shell during workspace initialization. The primary owns the Level scene, Outliner, Details and optional Rendering Diagnostics. A failed shell or required browser mount reports a startup error through the Project Browser.

**Edit > Level** offers **Edit Level**, **Root Map Game Mode** and **Enable World Partition**. The Level toolkit owns the current world, validates edits and settles pending Details edits. **Play** controls start location, destination, simulation physics and applying selected or all runtime changes.

The **Content Browser** status button routes through [browser reveal](../Assets/ContentBrowser.md#panel-and-presenter-lifetime). The application owns drawer commands. Browser extension dialogs run on the editor tick. The browser can veto dismissal during a drag, pending command or modal edit. A Content Browser drag carries asset identities across windows. The Level image validates the source and records the drop in image pixels. At refresh the panel checks the scene generation, editability and catalog entries before calling the placement service. A pending placement is consumed once.

## Settings Window

[MainFrame](../../../../Engine/Source/Editor/MainFrame/Private/Settings/EditorSettingsWindow.cpp)
presents local and project settings in one native Mona tool window. The workspace
tick consumes each open request once. Edit →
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

Appearance publishes the saved theme and scale to the shared Mona style source. Display applies VSync and frame limits after a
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
read-only and links to Display. Set snap increments in **Viewport and Controls**. Use **Edit > Viewport Editing Mode** to choose an available mode for the current level.
High-frequency contextual controls remain local: view switching, panel visibility,
camera speed, grid/statistics visibility, snap enablement, and Ctrl-wheel thumbnail
resizing. These controls continue to share the same state as their settings pages.

## Startup Initialization

`DEditorEngine::Init()` constructs MainFrame through
`IMainFrameModule::CreateDefaultMainFrame()`. Launch then calls
`DEditorEngine::Start()` to initialize project services and workspaces synchronously.
[MainFrame window ownership](../../../../Engine/Source/Editor/MainFrame/Private/EditorHostWindows.cpp)
uses the startup window as the primary Mona surface. It keeps its system frame,
applies the saved dimensions and maximized state, and shows a loading label
until MainFrame mounts the Level workspace or Project Browser. A missing
project or failed startup opens the Project Browser. Asset editors and
utility windows own separate native surfaces.

The host window listens for native maximize and restore events. Only normal
client sizes update the restored dimensions. Placement changes share one
delayed write and shutdown flushes pending changes. The Display settings page
owns VSync preferences. Temporary renderer overrides leave those preferences intact.

Tool commands open or close their windows through weak callbacks after input dispatch.
The settings registry signals open requests and registration changes. The settings
form coalesces rebuilds after searches and commits and binds edit permission to the active page.
The shell forwards modal cancellation, ticks the hosted toolkit and presents its current dialog.
The Level toolkit advances map operations, the active world, embedded play and viewport input.
Outliner, Details and rendering diagnostics advance with their own [mounted widgets](../../../Runtime/Application/MonaWidgets.md#layout-and-publication).
A hidden dock tab has no mounted body. A minimized surface skips widget ticks.
The scene viewport releases input and navigation on suspension even when its tab has detached.
MainFrame queues exit, plugin restart and project switch through Mona after
input dispatch. An active Save All task resumes the request on completion.
The asset editor subsystem settles edits and prompts once for unsaved documents
and packages. Cancel has initial focus.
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
Once the startup map attempt has returned, `DEditorEngine::Start` asks the
asset editor subsystem to reopen the project session. A missing startup map
does not prevent independent asset editors from opening.

Normal editor ticks dispatch editor tickables before draining tools and scripts.
The Python, export and upgrade presenters advance only while work is active.
They continue after a window closes to collect results or finish cancellation.
The editor then updates Worlds and calls `IMainFrameModule::TickMainFrame` for the
workspace and slow task presentation. The editor session owns the
[Save All task](../Assets/AssetTools.md#saving-and-feedback) and
[transaction notifications](EditorSubsystems.md#notifications).
Python/MCP providers own service startup and shutdown.

Automation separately observes the ordinary initial request's outcome and its
current document association. A completed open is historical success even if its
document subsequently closes; that closure can fail automation's initial-document
requirement without changing the request result. Scene readiness then uses
`FSceneViewport::QueryPresentation` with the current generation. The viewport
finds its window through its mounted Mona widget. Auxiliary windows, stale receipts and
replaced mappings cannot satisfy the gate. With no scene, automation waits for
the main window's successful presentation. These checks do not read profiling or
consume resize/presentation-policy requests.

Shutdown closes admission, invalidates document callbacks and retires workspace
consumers before MainFrame and presentation resources. Async document completion
remains owned by the ordinary frame; it cannot publish through a retired host.

## Application Commands

`MainFrame` owns the stable application menu structure. The shell keeps File,
Edit, Play, Tools, Window, and Help as the compact top-level surface, including
application-owned commands such as About. The Help → About Durin window
shows the engine version and the active backend reported by RHI.

**File → Open Project** asks MainFrame to open the same Project Browser
in a separate Mona window. Enter or double-click opens a recent project.
**Open Other Project** uses the system file picker. Removing a recent entry
updates project history only. Escape, closing the window or choosing the
current project returns to the workspace. MainFrame checks the selected
descriptor before requesting a switch, waits for the normal document and
package exit decision, then checks the descriptor again before relaunch.
Cancellation preserves the session.

Registered workspaces may contribute File, Edit, and Window subcommands but
cannot add or replace top-level menus. Activating a document changes only the
target of Save, Undo, and Redo. Workspace-local actions belong in that editor's
toolbar or panels rather than replacing the application menu bar.

MainFrame registers application actions in the editor subsystem's application list. Toolkit initialization creates a child list for Save Current, Undo and Redo. The Level toolkit adds its Level and Play World commands after initialization. Panel lists inherit the owning workspace. Resolve a handle by context and command name, then use the same list for availability and invocation. For example, `MainFrame.ContentDrawer` drives Ctrl+Space and the Browser status button. Window → Content Browser independently controls the docked panel.

[Activation](../../../../Engine/Source/Editor/DurinEd/Private/Subsystems/AssetEditorToolkits.cpp) belongs to the asset editor subsystem. Floating Outliner and Details windows request activation through their weak Level toolkit. A veto preserves the current toolkit. Nested activation during deactivation is rejected. Menu opening captures the toolkit, active document, activation version and native focus version. Closing or switching targets invalidates the command even if the same toolkit later regains focus. Extension withdrawal retires its handles before an ID can be reused.

[Command routing](../../../Runtime/Application/MonaWidgets.md#command-lists) gives local input priority. The immediate host checks unclaimed shortcuts after drawing focused tools. The retained shell, docked panels and companion windows use the same workspace list. PIE owns its session controls. A disabled session control on a game-owned press still goes to gameplay under the game input contract.

## Editor Host Presentation

The default Level layout is viewport-first. Scene Viewport occupies the
left side, while World Outliner and Details form the right column. A shared browser can join this local tree. Console, Activity Log, status
bar and drawers stay outside it. **Window > Reset Layout > Level Editor**
clears browser placement only when Level owns it.

The retained primary reserves the bottom row outside the host dock and its drawer overlay. [MDrawerArea](../../../../Engine/Source/Editor/DurinEd/Private/Widgets/MWidgetDrawer.cpp) hosts one drawer at a time above that row. The status bar and active drawer share a focus scope. Switching drawers keeps the original return target. Explicit dismissal restores focus when possible. Moving focus outside dismisses the drawer without reclaiming focus. [MStatusBar](../../../../Engine/Source/Editor/DurinEd/Private/Widgets/StatusBar.cpp) uses the owning toolkit's command list and a weak reference to MainFrame's status source. Mona attributes drive message text, actions, counts and compact layout. The modal presenter shares its visible slow task sample with the bar. Activation checks the live task or notification identity again. Content Browser, Console and Activity Log sit on the left. The active drawer has a top accent line. Status messages and task actions align to the right. Content Browser remains available as a folder icon below 340 logical units. Below 560 logical units, More groups Console and Activity Log and the unread count remains on the strip. Console counts unread important records. Activity Log counts live progress notifications on the status bar and in toasts, plus the visible slow task. History copies do not contribute. A standalone toolkit may supply its own center document status without changing the command targets. The [Console](../../../../Engine/Source/Editor/MainFrame/Private/Panels/MConsole.cpp) shares the retained drawer slot with Browser. **Window > Console** moves the same body to a separate window.

The Level footer and Window menu route [Activity Log](../../../../Engine/Source/Editor/MainFrame/Private/Panels/MActivityHistory.cpp) to one Mona window owned by MainFrame for the editor session. Switching Level presentation leaves this window independent of the dock tree. A failed mount reports a warning without adding it to history. The next Activity command opens the same session history. A focused utility window returns focus to its previous visible window on close.

The Level workspace prioritizes active progress and recent notifications. It excludes history-only entries and uses the [notification manager](EditorSubsystems.md#notifications) for dismissal, action eligibility, cancellation and expiry. Dismissal leaves the session history intact.

The Console action in either status bar toggles the Mona drawer or focuses
the existing Console window. Escape dismisses the drawer or requests window
close after the focused widget declines the key. A failed window mount posts
a warning and leaves the Console available through the drawer. The same Console
widget moves between surfaces with its command draft, recall and filters.
MainFrame continues collecting logs throughout the transfer.

`Ctrl+Space`, the status-bar actions, Content Browser reveal requests, and the
application Window menu all route through MainFrame host state regardless of
the active workspace. Content Browser mutations are disabled during Play while
read-only navigation, search, reveal, and asset opening remain usable. The same
host policy reaches feature-owned import presenters, so a dialog opened before
Play cannot submit new work after Play starts. Console and Activity Log
remain usable. MainFrame consumes pending logs and tool receipts even when
the Console is hidden. The status bar reads unread counts from Console history. The notification manager signals changes to the toast and
history views. Tool windows defer closure until input routing completes. **Window > Reset Layout > Main Workspace**
restores the host dock layout without resetting any asset-editor layout.

## Asset Editor Integration

[Asset editors](AssetEditors.md) describes definition dispatch, toolkit ownership,
closing, hosts, and restoration. MainFrame owns presentation hosts, validates
relaunch targets and requests shutdown after the asset editor subsystem approves
exit. PreExit releases toolkits before feature services and rendering stop.

Level uses a specialized reflected editor and level controller. Startup,
scene activation and PIE remain with Engine/Level services. MainFrame owns
project switching through the application exit flow.
Feature modules register their own contributions and drain work before unloading;
weak browser contexts reject callbacks after their host stops.

## Toolkit Assets And Current Level

The Toolkit owns the edited asset or group of assets. The asset editor
subsystem indexes the current associations and coordinates saving across toolkits.
[FMonaAssetEditorToolkit](../../../../Engine/Source/Editor/DurinEd/Public/Toolkits/MonaAssetEditorToolkit.h)
owns the native window, document tabs, splitter and status bar. The asset
subsystem ticks native hosts. Each toolkit
supplies its toolbar, main content and optional inspector. Texture and static
mesh editors use the persistent reflected Details view. Material and function
editors bind the [graph](../Materials/MaterialGraphCanvas.md) to a transient
working copy. Instance controls submit reflected changes to the source instance.
Activation and package replacement rebind the corresponding session.

Auxiliary offscreen viewports have no window present to submit pending GPU work.
[SceneViewport](../../../../Engine/Source/Runtime/Engine/Private/Client/SceneViewport.cpp)
dispatches each completed auxiliary family before recording more previews.
This bounds pending command buffers without waiting for GPU completion.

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
keeps its read-only preview. Private draft decisions belong to their toolkit.

The Level Toolkit uses its Mona layout and reads the current level from the
editor world. It owns interactive level transitions, viewport state, and the
workspace context. The context tracks the displayed world and level. Changing
either clears the selection. Synchronizing the same world and level prunes
invalid selections.
Closing the primary window requests editor exit. **Close Level** closes the map within the existing workspace.

Interactive activation of the current level focuses its Toolkit and preserves
the world and undo history. When switching or closing levels, the Toolkit
presents Save, Discard and Cancel for unsaved changes. Switching also
includes dirty disk-backed map packages eligible for collection. The Toolkit
keeps one pending request while awaiting a decision. Content Browser,
Recent Assets and `DLevelEditorSubsystem::RequestOpenLevel` share the asset
definition and toolkit. Canceling the prompt or failing to save leaves the
target unloaded. Save As replaces the source identity before resuming.

The toolkit submits the resolved World path to the engine map-change handler
and shows cancellable progress in the status bar. A later open can
supersede a loading operation, including by selecting the active level.
Each handoff and completion belongs to one request ID. Source replacement,
edits after Discard, newly dirty maps or an unfinished edit invalidate
handoff. Retrying obtains a fresh save decision. The renderer and editor
continue servicing the source scene during preparation.

The pending request owns the Mona form exposed through
`IRetainedWorkspace::GetDialog`. MainFrame presents it over the workspace,
blocks background commands and restores focus on dismissal. Input queues a choice for
the next Toolkit update. Save Level As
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
The editor retains a clean, fully loaded destination with a matching on-disk
image and a detached persistent level if it has never begun initialization.
Before loading, an incompatible resident destination must be collected
so the streamable request cannot pin a retired World. At handoff the editor
rechecks the target and initializes the pinned candidate while the source
is still active. The current map, edited children and discarded dirty maps
remain collection candidates at commit. Explicit reload reads the saved image. Remaining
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
on editor ticks independently of the Tools window.
See [runtime lifecycle](../../../Runtime/Application/RuntimeLifecycle.md)
for shared frame scheduling, document handoff and recovery.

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

Both Tools menus open one native Mona window. The presenter retains the audit and
outcomes independently of the widget tree. Audit changes and catalog notifications
invalidate the open view. Confirmation and each package write check permission and
catalog revision. Closing requests cancellation before the next package. Switching
projects restarts the editor and retires the presenter. Each package
is atomically published, so already completed writes survive cancellation or
later failure. Results remain available on reopening, and a new check is explicit.
The window can reveal a package through the host-owned Content Browser. There
is no separate asset-maintenance Toolset or automatic startup scan/cache in this
flow. `DurinGame` does not select or link `AssetMaintenance`.

The Level workspace composition root constructs panels and level lifecycle services in
dependency order, while panel and dialog presenters remain module-private
implementation details.

Class-filtered asset selection uses the `DurinEd` asset picker. Mona carries
canonical asset paths. The picker validates each path against the live
catalog before assignment. Hard references load and assign the
object. Soft references retain the canonical path without forcing a load. Incompatible,
malformed, disabled, or out-of-prefix drops do not mutate the property. Its
optional path prefix limits candidate enumeration without retaining a loaded
current selection.

## Related Documentation

- `Documentation/Editor/Architecture/LevelEditing/PlayInEditorArchitecture.md`
- [Property Details views](../PropertyEditing/PropertyDetailsViews.md)
- [Editor style](../../Design/MonaEditorStyle.md)
- `Documentation/Editor/Guides/StaticMeshInspector.md`
- `Documentation/Runtime/Application/RuntimeLifecycle.md`

`DLevelEditorSubsystem` belongs to LevelEditor. Core `Misc/FileHelper.h` owns
byte and text file I/O; DurinEd `FileHelpers.h` owns editor map/package loading
and saving. `FEditorModeTools` and its host-owned storage belong to DurinEd.
Unlike UE's declared UnrealEd/LevelEditor circular link dependency, this build
keeps linked dependencies acyclic: FileHelpers accesses the actual mode manager
directly through the UE-style accessor, with explicit host selection.

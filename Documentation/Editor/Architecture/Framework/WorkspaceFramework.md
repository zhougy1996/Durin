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

## Settings Window

`MainFrame::FEditorSettingsWindow` presents editor preferences and project
settings in one resizable window with a category sidebar and a content pane.
`Edit > Editor Preferences` selects Appearance; the Level Editor's
`Project Settings` command selects General and Startup. Search filters pages
by category, setting keywords, description, and scope, including comma-separated
alternatives and exclusions prefixed with `-`.

`DurinEd` owns the game-thread-only `FEditorSettingsRegistry` and scoped
`FEditorSettingsPageRegistration`. Feature widgets register stable page IDs,
labels, descriptions, drawing callbacks, and optional reset/open callbacks.
Registrations retire before their widgets' settings dependencies are destroyed;
MainFrame does not own feature configuration or persist feature state.

The built-in pages expose Appearance, Display (VSync), Viewport and Controls,
Content Browser, Material Editor, and project General and Startup. Preferences
apply and save immediately through their existing stores, with visible save
errors. The Content Browser save callback returns success so failed writes from
the preferences page do not change its active presentation. Project default-level
edits use Apply and Revert and are disabled during Play. Selecting or reopening
the project page initializes its draft from the saved default level.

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
`IMainFrameModule::CreateDefaultMainFrame()`, then initializes project services
and workspaces synchronously. MainFrame applies persisted maximized state while
the primary native window is hidden and creates its ordinary viewport. No shell
first-presentation gate, hidden-host bypass, startup-phase transition table, or
per-frame editor bootstrap pump exists.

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
Edit, Window, and Help as the compact top-level surface, including
application-owned commands such as About. The Help → About Durin window
shows the engine version and the active RHI backend reported by RHI, including
Vulkan after an automatic Metal startup fallback.

Registered workspaces may contribute File, Edit, and Window subcommands but
cannot add or replace top-level menus. Activating a document changes only the
target of Save, Undo, and Redo. Workspace-local actions belong in that editor's
toolbar or panels rather than replacing the application menu bar.

## Editor Host Presentation

The Level Editor internal layout is viewport-first: Scene Viewport occupies the
left side, while World Outliner and Details form the right column. It contains
no Content Browser, Console, Activity History, status bar, or bottom drawer.
Reset Active Editor Layout affects only that workspace's internal panels.

MainFrame owns the singleton Content Browser and Console surfaces, Activity
History, notification toasts, the global status bar, and the selected bottom
Drawer tool. The drawer is anchored below the host dock space, retains the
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
scene activation, PIE, and project switching remain with Engine/Level services.
Feature modules register their own contributions and drain work before unloading;
weak browser contexts reject callbacks after their host stops.

## Toolkit Assets And Current Level

The Toolkit owns the edited asset or group of assets. The asset editor
subsystem indexes the current associations and owns pending close requests.
`FEditorTabWindow` handles root-window presentation. `FTabManager` draws
internal asset tabs for grouped editors from their Toolkit's current asset
collection. Feature Toolkits own previews, panels, and layout state.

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
the default thread-local feedback context for generic slow tasks. Editor map
loading is synchronous and has no cancelable modal or synthetic phase queue.
Save confirmation precedes interactive loading. Preflight rejection preserves the
previous document; an admitted load failure attempts a fresh untitled map, even
if the previous World survived. See [runtime lifecycle](../../../Runtime/Application/RuntimeLifecycle.md)
for the separate asynchronous runtime map-change contract.

Level, Material, Texture, and StaticMesh workspaces apply the same compatibility
policy after loading and before document activation. A load report containing any
compatibility issue rejects the requested document and reports one error directing
the user to Asset
Compatibility Audit for full details. Each request captures package ownership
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

Host document-operation updates reconcile and advance work outside ImGui draw.
Closing defers the flow and requests cancellation before another package; a
project identity change drains the old audit and clears old plans. Each package
is atomically published, so already completed writes survive cancellation or
later failure. Results remain available on reopening, and a new check is explicit.
The window can reveal a package through the host-owned Content Browser. There
is no separate asset-maintenance Toolset or automatic startup scan/cache in this
flow. `DurinGame` does not select or link `AssetMaintenance`.

The Level workspace composition root constructs panels and level lifecycle services in
dependency order, while panel and dialog presenters remain module-private
implementation details.

Class-filtered asset selection uses the `DurinEd` asset picker. The shared
editor asset payload carries canonical path and reflected class identity from
asset views to picker targets. Compatible drops use the picker's normal
assignment callback: hard references load and assign the object, while soft
references retain the canonical path without forcing a load. Incompatible,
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

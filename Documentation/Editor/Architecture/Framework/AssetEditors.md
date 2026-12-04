# Asset Definitions And Editor Lifetimes

Summary: Define asset opening, toolkit ownership, host integration, and editor closing.

Modules: DurinEd, LevelEditor, TextureEditor, StaticMeshEditor, MaterialEditor, MainFrame, ContentBrowser

Last reviewed: 2026-11-18

## Definition Discovery And Dispatch

`DAssetDefinition` supplies immutable type metadata and opening policy. Metadata
queries never load packages or construct editors. The process registry resolves
exact class paths before nearest ancestors, rejects duplicates, and dispatches
only through active providers. CDO registration is automatic; scoped registrations
retain their definition across GC and remove only their own generation.

`DAssetEditorSubsystem::OpenAssets` receives the requesting subsystem, asset
metadata, method, mode, and optional host. It deduplicates input and dispatches an
ordered batch per definition. Invalid ordinary inputs make the aggregate result
false without suppressing valid inputs; an explicitly grouped selection rejects
atomically at metadata preflight. Definitions return `EAssetCommandResult`.
Unhandled commands do not fall back to a generic editor.

Content Browser editing performs activation inside the asset data source's
existing `EditItem` operation, without a separate public activation executor.
`FAssetActivateArgs` carries the activation method (DoubleClicked, Opened or
Previewed) and the editor-host context. Asset definitions return a filtered
selection from `PrepareToActivateAssets`; an empty selection stops the command.
Admitted assets are loaded before their `ActivateAssets` override is called;
Unhandled falls through to the ordinary host open callback. Recent Assets
performs preflight directly in its menu handler. The current browser editing API
is single-item and introduces no bulk or preview API. The subsystem's `OpenAssets`
does not perform activation preflight. Scripts, startup and material-reference
navigation retain direct opening semantics.

`GetAssetOpenSupport` is metadata-only. Required modes override preferences;
incompatible explicit hosts reject. Group requirements are combined before
execution. Admission combines definition and feature policy before constructing
a host. Direct toolkits are read-only: immutable inspectors may accept Edit or
View; otherwise editable toolkits must use View. Material graph editors accept
Edit only. View rejects mutation, Save, Undo, and Redo.

Default definitions share selection, loading, reuse, and grouping through
`ExecuteOpenAssets`; direct definitions use `OpenAssetsWithToolkit`. New-instance
focus belongs to subsystem admission; definition execution focuses reused
instances. Each effective open publishes one focus event.

Definition withdrawal prevents new dispatch. Existing toolkits retain their
provider until their last C++ lease is released. This object lifetime does not
authorize unloading provider machine code; module-unload preflight still applies.

## Editor Instance And Toolkit Ownership

`FToolkitManager` persistently owns every admitted `FAssetEditorToolkit`.
`GetToolkits` returns an activation-ordered strong snapshot, optionally scoped to
one subsystem, including the Level Toolkit when no level is active.

The ownership chain is:

- ToolkitManager strongly owns open toolkits.
- A toolkit owns its provider lease and strongly retains its optional reflected
  `DAssetEditor` while open. `GetEditingObjects()` supplies its source objects.
  Material sessions and the instance Toolkit own their source references. The
  shared Toolkit maintains the edited-object collection for grouped asset
  editors. The Level Toolkit reads the current level from the editor world.
- `DAssetEditor` supplies reflected identity, `CreateToolkit`, and instance
  forwarding; its toolkit back-reference is weak.
- Toolkits and host attachments reference each other weakly. MainFrame owns its
  presentation hosts; the subsystem owns non-window fallback hosts. Custom host
  factories must provide a presentation owner.
- `DAssetEditorSubsystem` coordinates opening, non-owning asset/instance indexes,
  weak active selection, and restoration. It owns no parallel toolkit collection.

Texture, Material, and Level use reflected editors. StaticMesh exposes its toolkit
directly as `IAssetEditorInstance`. Both use the same admission, drawing, transfer,
and close paths. Subsystem business queries `FindEditorForAsset`,
`FindEditorsForAsset`, and `GetAllOpenEditors` cover asset associations rather than
all toolkit roots.

Concrete controllers are private module implementations: `FMaterialEditor`,
`FTextureEditorToolkit`, `FStaticMeshEditor` and `FLevelEditorToolkit` live directly
under their owning modules' `Private/` roots. Cross-module callers use the public
module and toolkit interfaces. `FLevelEditorToolkit` names Durin's controller
role; UE's `SLevelEditor` is a Slate surface/host.

Materials and material functions share the `FMaterialEditor` implementation.
Material instances open a dedicated `FMaterialInstanceEditor`. 2D and volume
textures share `FTextureEditorToolkit`. Family factories select an explicit controller
mode while retaining their reflected editor classes and existing toolkit IDs.
Shared C++ implementations do not share mutable session state or collapse
family identities: `MaterialEditor`, `MaterialFunctionEditor`, `TextureEditor`
and `VolumeTextureEditor` retain their layout profiles, snapshot routing and
open-method policy. Restoring an existing snapshot selects the same family
factory and persistence keys without a data migration.
Material and function sessions isolate their unpublished working graphs; Apply and
Save publication follow the [material lifecycle](../Materials/MaterialEditorLifecycle.md#document-and-asset-lifecycle).

Admission publishes only after asset initialization and host attachment
succeed. `InitializeAssetEditor` also accepts a caller-configured reflected editor,
rejecting foreign outers and reused instances. Failure closes partial UI and
publishes no associations. A toolkit initializes once.

Each toolkit owns its method, role, activation time, and process-unique
`WindowId`. Asset-set identity ignores order and duplicates. Identical editors
require distinct stable roles. Reflected editor classes and direct toolkit IDs
identify separate editor families. Definition reuse and reflected/direct admission
share the same family/method/mode/role rules;
primary status and explicit host requirements additionally constrain reuse.
The subsystem forwards asset relocation to the owning Toolkit through
`OnResourceIdRemapped`. This preserves the window identity.
Explicit package reload and package-level Discard use the same subsystem participant
assembly. Affected Toolkits are selected through the asset association index.
Participants validate their source binding and commit replacement references.
On publication the subsystem refreshes Toolkit presentation and updates the
asset association indexes before broadcasting replacement associations.

## Methods, Close Policy, And Hosts

The Toolkit tab close button calls `RequestCloseWindow` and continues while any
confirmation is pending. `CloseWindow` reports whether the window is closed when
the call returns. Both ask permission through `OnRequestClose`, whose default
asks the Toolkit to close each edited asset. Dirty assets
request Save, Discard, or Cancel when the Toolkit requires a package decision.
Toolkits with private drafts and in-memory publication offer Apply and Close,
Discard Draft and Close, or Cancel. A veto or pending confirmation keeps the editor open.
`FToolkitManager::CloseToolkit` commits closing in this order:

1. Mark closed and invoke the Toolkit's asset and window close hooks.
2. Release edited-object roots, previews, and UI, then notify the host through
   `OnToolkitHostingFinished`. The default handler detaches the toolkit.
3. Remove manager ownership and release the reflected-editor reference.
4. Remove subsystem associations and publish the captured close identity.

A temporary close lease keeps callback arguments alive. Retained closed toolkits
reject drawing and commands without keeping their reflected editor alive.
`IsEditorOpen` requires initialization, manager membership, and an admitting
subsystem; `IsClosed` records committed closing independently of destruction or GC.
Failed initialization detaches a toolkit if the host accepted its attachment.

Host destruction commits closing for attached toolkits without a veto.
`IToolkitHost` notifies the manager from its base destructor; the manager compares
a non-owning identity without dereferencing the destroyed host. Cached toolkit
mode survives host destruction.

MainFrame supplies a shared world-centric host and independent standalone hosts.
Headless fallback hosts are reclaimed at the end of an admitted editor Tick when
no managed toolkit references them, after initialization and close callbacks settle.
`EToolkitMode` selects that host relationship, independently of initial tab
placement. `FAssetOpenArgs::OpenLocation` uses `EAssetEditorOpenLocation`:
`MainWindow` (the default) opens in the main dock space; `NewWindow` starts
undocked in a separate window. Both allow subsequent user docking and undocking.
Opening an existing editor focuses it without changing its placement or identity.
Session restoration always opens assets in `MainWindow`, independently of their
previous opening preference or manual moves. Internal panel layouts retain their
editor-type templates; asset root-window geometry is not restored.
The native-window close policy requests host closure and allows the native
window to close once the host reports completion. A pending confirmation keeps
the window open until the existing close flow resumes.
Closing one world-centric toolkit preserves other attachments. A grouped editor
has one root and internal asset tabs.

A host-wide close requests closure of attached toolkits in order. The host stays
available for presentation while it waits for confirmation and completes its
close when the last toolkit detaches. Cancellation or rejection ends the host
request and leaves the remaining toolkits and host available.

Each Toolkit owns its pending close, draws the confirmation independently of the
document view, and validates and executes the selected action. The asset editor
subsystem orders waiting Toolkits by arrival and routes the next tick to any
approved window close. MainFrame asks the first waiting Toolkit to draw its
confirmation even when the document view is not being drawn. Toolkits share the
default package prompt and can provide their own prompt and actions. A failed
Save, Apply, or Discard retains the same request. Cancellation withdraws the
request and cancels an enclosing MainFrame
exit or restart. A confirmed window close resumes through the Toolkit on the
next admitted Editor tick. Closing a grouped editor's last asset also retires
the Toolkit. Approved application exit routes through the Toolkit's close
policy after the workspace snapshot is saved. Forced host teardown releases
pending requests and source references before renderer shutdown.

PreExit settles active asset edits and commits editor closes before releasing
thumbnail previews and unloading rendering services. Feature `OnClose` releases
preview resources; preview draws hold local shared leases against reentrant
closing. Thumbnail resource release preserves renderer registrations for later
editor instances; final manager shutdown removes them. Cleanup must not depend
on a later GC pass.

`DrawToolkit` and command boundaries establish the requesting editor's transaction
context and retain active callback inputs. Nested contexts restore their caller
without changing `GEditor`. Callbacks may close another editor or withdraw a
subscription. They must not drive another frame, run PreExit or immediate GC,
change subsystem membership, or unload providers. Query callbacks must not mutate
their queried collections; asset operations must preserve borrowed inputs
across callbacks and revalidate Toolkit ownership before continuing. Owners perform teardown and GC after the callback
chain returns. See the [subsystem host contract](EditorSubsystems.md).

## Panels And Tool Extensions

Optional `CreateDefaultViewportPanel` and `CreateDefaultDetailsPanel` factories
supply default panels. `RegisterUIExtension` atomically registers unique panel
and command IDs; its scoped token withdraws only that generation. Commands require
the active toolkit, mutating commands reject View, and execution rechecks
membership after eligibility callbacks. Closing clears callbacks even if a caller
retains the toolkit.

Runtime window and dock IDs belong to each `WindowId`. Stable layout profiles use
`GetLayoutName`, `GetLayoutVersion`, and Edit/View method, excluding host mode,
instance role, asset paths, and group hashes. `SetPanelOpen` changes visibility
for the current window. Menu toggles, panel closes, and layout resets save the
affected preferences under `AssetEditorPanels/` by merging edited keys. Named
dock templates use ImGui settings, with only the active toolkit updating the
shared template.

Material preferences and graph viewports use version-3 files under
`MaterialEditor/Profiles/`, keyed by the same profile. Resource relocation rekeys
live and stored viewport records using Registry OnAssetRenamed with the exact old
object path and new FAssetData identity. Descendant suffixes and unrelated sibling
assets retain their own keys. Closing withdraws preference callbacks.

Content Browser reads definition metadata without loading assets. Import,
creation, thumbnails, and optional `RegisterAssetTypeExtras` contributions have
separate registrations. Queued browser actions and feature dialogs use weak host
context and cancel or drain when their owner stops.

## Lifecycle And Restoration

Lifecycle notifications carry a runtime `InstanceId`; the `Editor` field is an
optional reflected-object key, empty for direct toolkits. Scoped subscriptions
retain no editor. Requested precedes dispatch, Opened follows association
publication, AssetRemoved follows index removal, and Closed follows committed
closing. Subscriber snapshots permit withdrawal and closing other editors.

MainFrame saves version-2 restoration data under
`AssetEditorState/<project-path-hash>.yaml`, with an embedded project identity.
`OpenAssets` is a flat list of asset paths and Edit/View methods. Only top-level
assets present in the on-disk catalog are captured; unsaved assets are excluded,
including new assets in an otherwise saved package. Restoration resolves the
current asset type and redirects through the registry instead of caching class
names. The Recent list also stores only paths and resolves types on load.
Repeated instances of the same asset and method collapse to one entry, retaining
their most recent toolkit activation order. Restoration creates ordinary primary
editors through current definition/host policy; it does not recreate groups,
roles, secondary instances, previous host modes, or opening locations. Unsupported
session formats are ignored without restoring tabs. Internal panel templates are
independent of the session format. No pointers, live IDs, leases, or geometry are saved.

MainFrame requests restoration after workspace initialization and performs it once
on its first admitted Tick. Restore uses `OpenAssets` and reports missing
assets/providers or rejected methods. The ordinary open path requests focus for
the next toolkit-root draw; there is no separate restore-focus wait or later
focus override. Level opts out so configured startup-Level loading
retains precedence. Level activation synchronously requests map loading.
Startup checks the actual World and its presentation readiness.

The [workspace framework](WorkspaceFramework.md) owns startup and presentation
integration. Native real-window interaction remains unqualified; headless tests
do not establish manual interface acceptance.

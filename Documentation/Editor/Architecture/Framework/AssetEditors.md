# Asset Definitions And Editor Lifetimes

Summary: Define asset opening, toolkit ownership, host integration, and editor closing.

Modules: DurinEd, LevelEditor, TextureEditor, StaticMeshEditor, MaterialEditor, MainFrame, ContentBrowser

Last reviewed: 2026-12-28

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
By default the browser loads admitted assets before calling `ActivateAssets`.
Unhandled falls through to the host open callback. A definition that declares
`DefersActivationToOpen()` routes the admitted paths directly to that callback.
Its editor owns confirmation and loading. This lets the Level Toolkit wait
for a decision without blocking the UI or retaining activation arguments.
Recent Assets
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
Material instances open a dedicated `FMaterialInstanceEditor`. All three use native Mona windows and share the [material preview](../Materials/MaterialEditorLifecycle.md#preview-resources). 2D and volume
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
Discard Draft, or Cancel. MainFrame uses `ShowEditorDecision` and resolves
the response against the pending request ID. A veto or pending confirmation keeps the editor open.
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
`EToolkitMode` selects that host relationship. Native asset editors mount
independent windows. Opening an existing editor focuses its current window.
Session restoration creates primary editors without restoring window geometry.
The native-window close policy requests host closure and allows the native
window to close once the host reports completion. A pending confirmation keeps
the window open until the existing close flow resumes.
Closing one world-centric toolkit preserves other attachments. A grouped editor
has one root and internal asset tabs.

A host-wide close requests closure of attached toolkits in order. The host stays
available for presentation while it waits for confirmation and completes its
close when the last toolkit detaches. Cancellation or rejection ends the host
request and leaves the remaining toolkits and host available.

Each toolkit owns its pending close and validates the response against its request ID.
The subsystem orders waiting toolkits by arrival. MainFrame presents the first
request on the owning native window. Closing an ordinary
texture tab leaves dirty packages available for the separate exit decision. A failed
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

`DAssetEditorSubsystem::HandleTicker` resumes approved closes, then snapshots
registered toolkits. `UsesNativeWindow` selects independent window ownership
even before a native handle exists. The subsystem ticks only independent toolkits.
The workspace shell ticks the hosted Level toolkit after applying dock changes.
`FMonaAssetEditorToolkit::Tick` mounts the native window and maintains its document
tabs, status bar and default inspector. Editors that supply an inspector never
create the default Details view. Activation and deactivation settle edits when
ownership changes. Native focus targets that window directly.

A native window acquires activation, command and close handlers only after
mount succeeds and the registered toolkit still accepts the attachment.
A close that starts during mount retires the candidate window and keeps its
original request. A failed mount leaves the document and panel tree with the
toolkit. Explicit focus allows another attempt. Idle ticks do not retry.
Inactive windows can refresh previews, but commands, tab actions and edits
target the active toolkit. After callbacks that can retire a host or replace a
session, resolve the presented asset again before accessing document state.

Before a project relaunch, Level Editor calls `PrepareForExit` on the current
editor's toolkits after resolving the map request. An outstanding asset close
or a draft that cannot settle blocks the switch. The user can resolve the
operation and request the switch again.

[MDocumentTabWell](../../../../Engine/Source/Editor/DurinEd/Private/Widgets/DocumentTabWell.cpp)
retains tabs by object key. Editing-object notifications reconcile membership
and order, including package replacement. The bound active key changes the
foreground tab. Arrangement uses the allotted width to show the page containing
that tab and reserve space for the Documents menu. Only visible tabs bind their
name, dirty marker and read-only state. The window title binds independently.

The Documents menu builds entries on open. Its command guard expires when the
active host or document changes. Selection and close resolve an object key and
call `ActivateAsset` and `RequestCloseAsset`. Each tab has a separate close
target. Package edits and private working copies retain their respective close
policies.

`MountEditorWindow` centers the initial client on the focused window's display or the first available display. It fits the desired size and logical minimum to the work area before showing the window. This applies to standalone toolkits and the static mesh importer. It does not rewrite the Level dock profile or floating placements.

`FMonaAssetEditorToolkit::MakeViewportPanel` places preview controls above the canvas. The toolkit overlays a passive caption at the upper left. Asset editors supply the text and retain camera, data selection and resource ownership. The Documents menu exposes full paths on demand. Mesh statistics sample CPU data independently of rendering. Texture Save and the 2D Source menu act on the current document. A running build replaces Refresh or Retry Build with Cancel Build. View-only documents retain preview controls.

Texture preview controls resolve the captured object key against the active
toolkit and its current texture before updating a document. Zoom and channel
belong to each resource. Volume mip, axis and slice select the image to upload.
A channel change reuses that image and only changes the display pass. A source
or platform data change invalidates the upload. Resetting the layout resets
preview controls within that toolkit, independently of other windows.

Each Static Mesh document owns its orbit camera and wireframe state. The
preview attaches a new mesh or render revision only after it can frame the
LOD 0 bounds. Missing resources or unusable bounds detach the previous mesh
and disable the viewport. Material slots are read-only here. Level Editor
component details own material overrides and asset reveal actions.

Generic assets including Water Waves and Material Parameter Collections share
`FDetailsAssetToolkit`. Without a preview, Details occupies the full document.
The active tab supplies the object and edit permission. Reload rebinds the view
to the replacement object. MaterialEditor owns collection customization and
world overrides.

A native toolkit may supply `FAssetEditorPanels::DocumentStatus` below the
preview and Details splitter. Texture build state and mesh preview failures
belong to their document. `IToolkitHost::GetStatusBarSource` supplies a weak
binding for global actions and unread counts. A non-window host can omit it
and keep the document message. Each window uses its own guarded command list
to reach the [shared tools](WorkspaceFramework.md#editor-host-presentation).
Closing the window releases its status bar without closing the shared tools.

Toolkit ticks and command boundaries establish the requesting editor's transaction
context and retain active callback inputs. Nested contexts restore their caller
without changing `GEditor`. Callbacks may close another editor or withdraw a
subscription. They must not drive another frame, run PreExit or immediate GC,
change subsystem membership, or unload providers. Query callbacks must not mutate
their queried collections; asset operations must preserve borrowed inputs
across callbacks and revalidate Toolkit ownership before continuing. Owners perform teardown and GC after the callback
chain returns. See the [subsystem host contract](EditorSubsystems.md).

## Native Panels And Layout Profiles

Concrete asset editors supply their panels through `CreatePanels`. A toolkit
that needs to observe asynchronous work overrides `Tick`, calls the base first
and queries `GetPresentedAsset`. Detached and minimized workspaces have no
presented asset. The native host never iterates panels to refresh them.

Texture controls invalidate the preview on input. Authored build revisions and
platform data replacement cover asynchronous changes. Mesh controls apply
changes directly and resource readiness drives preview attachment. Material
function edits invalidate output configuration. Material statistics sample
loaded owners once per second while idle, with immediate updates on local
compile state transitions and explicit measurement. Inspector structure depends
on the selected object, layout inputs and relevant data revisions.
Window command lists guard the active document and reject edits in View mode.
The asset editor subsystem owns activation and close decisions.

Runtime window identity belongs to each `WindowId`. Stable layout profiles use
`GetLayoutName`, `GetLayoutVersion`, and Edit/View method, excluding host mode,
instance role, asset paths, and group hashes.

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
roles, secondary instances, or previous host modes. Unsupported
session formats are ignored without restoring tabs. No pointers, live IDs, leases, or geometry are saved.

MainFrame requests restoration after workspace initialization and performs it once
on its first admitted Tick. Restore uses `OpenAssets` and reports missing
assets/providers or rejected methods. The ordinary open path requests focus through the toolkit.
Restoration never overrides focus on later ticks. Level opts out so configured startup-Level loading
retains precedence. Interactive level activation submits a
workspace request. Acceptance can precede a save decision and asynchronous
loading.
Startup checks the actual World and its presentation readiness.

The [workspace framework](WorkspaceFramework.md) owns startup and presentation
integration. Native real-window interaction remains unqualified; headless tests
do not establish manual interface acceptance.

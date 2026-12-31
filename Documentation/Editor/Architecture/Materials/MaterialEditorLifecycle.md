# Material Editor Lifecycle

Summary: Define material preview resources, compilation controls, Apply and Save, working-copy and asset lifetime, and instance parameter overrides.

Modules: MaterialEditor, Engine, DurinEd

Last reviewed: 2026-12-30

Expression ownership and command publication are defined in
[Material Graph Operations](MaterialGraphOperations.md#ownership). Panels and
diagnostic navigation are defined in [Material Graph Canvas](MaterialGraphCanvas.md).

`FMaterialEditor` is the private controller for both material and material-function
sessions. Each factory selects the session type before the toolkit opens an asset.
Each toolkit owns its document model, profiles, errors and preview state. It holds
one active draft of the selected type and releases it on close. Materials and
material functions edit isolated transient working graphs. Function Apply
validates and publishes the selected graph to the original function; Save applies
before persisting its source package. Function preview materials remain transient
shader-compilation consumers. A preview rebuild validates detached expressions,
dependent functions and output bindings before publishing its new graph.
Closing the document cancels its pending compilation and retires the preview.
Family toolkit IDs,
layout versions (material 4, function 5), profile hashes and existing settings
files remain stable across the controller consolidation.

## Preview Resources

Material Preview acquires shared `/Engine/Models/Sphere` and
`/Engine/Models/Box` StaticMesh assets through the canonical
editor retention service. Multiple documents coalesce by virtual asset identity;
preview creation performs no transient OBJ import, and retained handles provide
the GC lifetime edge. The editor session also owns this fixed pair and prepares
their CPU and GPU resources before opening the shell, so closing every material
document does not evict them. Startup preparation and retirement follow the
[shared preview-mesh lifetime](../Assets/AssetThumbnails.md#identity-and-output-size).

Material, instance and function windows share the DurinEd orbit viewport. Like
Slate's SMaterialEditorViewport, each window moves its camera around the
preview bounds. Left-drag orbits, middle-drag pans and the wheel changes the
distance between 0.4 and 4 times the fitted distance. **Frame**, **F** with
viewport focus and mesh changes restore the initial view. The bounding
sphere fills 80% of the narrower axis. The water surface and bed stay fixed.
The toolbar also controls mesh, feature level and Bloom settings.
Bloom resolution is editable when Bloom is enabled.

### Interactive parameter preview

The material inspector and enabled instance overrides preview scalar and
Vector4 drags through a transient dynamic instance. The inspector coalesces
pointer movement into one update per visible refresh. Only parameters active
in an accepted shader map can affect the image. Uncompiled or disconnected
parameters keep their normal editing and commit behavior. Each inspector
generation owns its own preview and guards its parent identity.

Releasing a changed value submits one ordinary graph or instance edit.
Escape, capture loss or replacing the inspector drops the temporary value.
The preview leaves the parent and its history unchanged.
Runtime vector storage uses float precision while the editor keeps the
authored value.

### Preview compilation

Preview rendering follows [Material System](../../../Runtime/Rendering/Materials/MaterialSystem.md).
Each preview document selects a supported feature level up to the device
limit. All previews follow global material quality. The preview requests
background compilation through `CacheResourceShadersForRendering`.
Changing the feature level recreates the preview scene and leaves the
asset and device capability unchanged. Preview, Apply and Save use the
same compiler lifecycle and accepted-program rules.
Thumbnail sessions and texture-node images follow the shared
[texture preview contract](../Assets/AssetThumbnails.md#identity-and-output-size). Texture
nodes sample published built allocations for every usage, including normals;
missing or pending allocations show a placeholder instead of source thumbnails.

## Compile, Apply, and Save

The editing session requests the first preview after creating the working graph.
**Auto Compile** in Settings > Editor > Material Editor is on by default.
The document observes shader-affecting edits and dependency changes on tick.
After 400 ms without another change it requests a preview, even if the preview
panel is hidden. Manual mode clears the timer. Enabling Auto Compile requests
the current preview immediately.

**Compile** requests the working material directly. **Cancel Compile** clears
the document timer and detaches the working material from outstanding jobs.
Closing the document also detaches those jobs. A shader-affecting edit retires
obsolete maps immediately. A preview may use fallback until compilation succeeds.

**Apply** publishes a structurally valid graph without submitting or waiting for
an ordinary preview. The editor asks before applying a preview with known compile
errors. The engine default material must compile a complete fallback surface for the active configuration before replacement.
`TMaterialDraft` observes the source graph from the time the session opens. An external
graph or layout edit blocks Apply until the user discards or reopens the draft.
A successful Apply accepts the source state at the end of the write, including
synchronous source changes made by listeners. Other documents keep their own
conflict flags. Relocation and sibling asset edits leave the subscription intact.
Publication updates the existing source through material mutation boundaries and
submits its changed root and loaded dependent variants together. Scene references
keep their identity. A failed source compilation leaves diagnostics and uses fallback.
Apply does not save the package to disk. Layout-only Apply copies positions and
labels onto the current source expressions and preserves their identity. It does
not request a compile or change the shader dependency ID.

Both sessions track edits since opening or applying the draft. A graph edit
keeps the entire draft pending even if later edits only change layout. Undo
and Redo count as edits, including when they restore the applied values or a
clean package flag. Apply clears pending changes only if the working graph
stayed unchanged during publication. A listener that edits the draft leaves
it pending for the next Apply. Material and
function working copies preserve their stored function call bindings. Duplication
validates the complete authored graph before `PostLoad` restores derived state.
Ordinary asset loading still submits its
initial compilation from `PostLoad`.
A domain-only edit also publishes a source graph change.
Apply validates domain/model/blend admission, copies the current
graph, configuration and root position before notifying source observers, and
compiles the resulting source generation. Save then persists that source. Reopening reconstructs
the same domain, model, retained roots and selected shader contract. Preview and
source do not share mutable expression children.


Save uses the same Apply path and then saves the source package. Unapplied changes,
preview compilation status, and source disk dirtiness are separate states. Both
toolbars indicate when the draft needs Apply and when the source package needs
Save. The document unsaved marker and the application exit flow include either
condition. Graph validation and dynamic parameter updates remain immediate on the
working copy; they reach the source and its scene dependents only through Apply.

## Parameter views

Instance Parameters lists typed declarations, including disconnected nodes
and inactive branches. Parent changes, undo and redo refresh inherited values from the
authored declarations even when the material has no compiled shader map.
Instance rows show the declaration path for function graphs separately from
value inheritance. Rows use authored ordering within groups. The material and
function inspectors list only locally declared parameters, including disconnected
nodes. Details edits the selected expression. Numeric inline edits and Details update the same
node-owned default through parameter commands/sessions. Dynamic value changes do
not request shader compilation.

The instance inspector checks the identities and package revisions of the
instance and its ancestors. A change, reload or material function edit
requests a widget refresh. The panel reads current definitions and inherited
values when rebuilding its rows. Rows come from current declarations.
Toggling an override drops stale entries in the edited typed array as part of
the same undoable edit. Changing the selected output alone leaves the override intact.

Parameter controls use the shared
[property view and submission API](../PropertyEditing/PropertyDetailsViews.md#view-ownership-and-submission).
Edits snapshot the reflected definition/override collection root and resolve the
entry by GUID in detached storage. The parameter GUID is also the logical
transaction identity, preventing two entries in the same root from coalescing
into one continuous edit. Specialized widgets remain host-owned; submission,
sessions, and history use the shared property pipeline.

## Document and asset lifecycle

MaterialEditor also registers the exact `DMaterialParameterCollection` asset type
with Content Browser creation and a dedicated Material Parameter Collection
workspace. Its bounded reflected declaration list uses the shared property-edit
session and transaction stack, so declaration/default edits, Undo/Redo,
Save/Discard, package reload, relocation and deletion follow the same workspace
lifecycle as other assets. The diagnostics view exposes collection identity,
schema/default revisions and deterministic packed layout without compiling or
creating renderer resources.

Material and function graph creation menus enumerate loaded collection
declarations and create a configured collection expression in one graph command.
The command validates the selected asset/declaration and retains stable GUID
identity; compile diagnostics navigate back to the expression when a dependency is
missing or incompatible.

Each base material or material function opens one `FMaterialEditor` Toolkit
with its own editing session, graph canvas, and preview. A material instance
opens a dedicated `FMaterialInstanceEditor` Toolkit for its live parameter and
rendering overrides. The instance editor links to its parent for graph editing.
Ordinary multi-selection opens one Toolkit per asset. Requests to group more
than one asset from these families are rejected before opening any editor.
`FMaterialEditingSession` strongly owns a duplicate of the source material in a
unique transient working package under the source mount. Material and function
sessions share working-package creation. The transient material is not a
top-level asset export. That package supplies isolated transaction revisions;
the source asset supplies the Toolkit's resource identity. Successful Apply
clears the working package dirty bit
and leaves the source dirty until Save. A draft edited during Apply remains
dirty. Closing or resetting the editor retires the working copy and cancels its
compile jobs.

Each `FMaterialFunctionEditingSession` owns a transient duplicate of the source
function and its working package, canvas, and derived preview. The session
also retains the source while it is open. Graph,
port and layout edits affect only the draft; ordinary source-package saves and
dependent materials cannot observe them. The session tracks pending edits independently of the working package dirty flag.
The function preview controller owns its output selection, transient material
package, refresh requests, and viewport. It keeps the selected output while its
GUID remains in the draft signature, including after Undo/Redo. If that output
is removed, it selects the first output by display order, with ties resolved
in signature order. An empty output list clears the preview presentation and
diagnostics. On the owning thread the compiler captures the selected output
directly from the working function's expressions. Preview configuration checks
the selected port. Compilation reports missing calls reached from that output,
so an unfinished call on a separate output can remain in the draft.
The function owns its expressions throughout capture, and workers consume the
detached compiler input. The controller coalesces output changes and edits to the working function
or its dependencies, including parameter defaults and display metadata.
It cancels obsolete preview work and reconfigures the selected output before
requesting compilation. Layout edits and unrelated functions leave the preview
alone. Closing the document retires the preview and cancels its work.

Function Apply uses the same source subscription as material Apply.
Layout-only Apply updates presentation through the layout setter.
Semantic Apply validates the prospective dependency closure, including recursion
through the original source identity, then publishes expressions and their
presentation through the expression setter. Semantic publication preserves
source identity and notifies dependents. Each caller handles its own projection
errors independently of the function document. Reflected function-expression drags notify
dependencies on release. A working function reaches source callers on Apply.
Base assets and static permutations request replacement shaders immediately. Parameter-only and depth-only instances
use the nearest shader permutation owner's resource. Preview requests and
diagnostics follow that owner for the selected configuration.
Clearing the last permutation override detaches obsolete local requests.
Local parameter overrides remain on the instance proxy.
Both paths leave the source package
dirty until Save. Apply clears
the working package dirty bit only if notification callbacks did not edit the draft
again. Save applies first and then persists the source. Function Apply is
synchronous; shader compilation stays on the derived transient preview material
and consuming materials. Compiler worker snapshots remain independent of this
editor session state.

Undo and Redo use the same graph subscriptions as direct edits. Object
callbacks refresh derived data even when no toolkit is open. History can
trigger multiple refreshes and leave a full graph edit pending.
Dependent graphs receive function changes through their existing subscriptions.
See [graph transactions](MaterialGraphOperations.md#transactions-and-gestures)
for command recording and gesture completion.

Undo/Redo restores the draft and refreshes its graph for the affected current
working package, including when another toolkit initiates the replay. Apply again to publish the restored draft to the source and its dependents.

The toolbar, Save, and Apply and Close share the toolkit's Apply
entry point. Save persists the source package after Apply succeeds. Apply and
Close publishes to the in-memory source and closes the editor, leaving the
source package dirty. A failed Apply cancels closing and preserves the draft.
The close confirmation is driven by unapplied draft changes and offers Apply and
Close, Discard Draft, and Cancel.
Discard Draft in the close dialog releases the working copy and preserves any already-applied
source changes in memory. The toolbar and application exit still offer Save.

Discard Draft rebuilds either editor's draft from the current in-memory source.
Applied changes stay in
memory and the source package remains available to Save. Reload from Disk uses
package reload to restore the saved source after the user confirms any unsaved
package changes. Dirty packages open a synchronous
[Mona modal window](../../../Runtime/Application/MonaWidgets.md#synchronous-modal-windows)
focused on Cancel. The toolbar action checks approval before returning.
No workspace tick holds a pending reload. Approval requires the same open, writable toolkit, active session, source and package
identities and package path. Temporary subscriptions detect source or draft
edits during confirmation. Clean packages reload directly. The reload participant
requires a clean, idle draft and observes both the draft and incoming source
until commit. It transfers the incoming subscription with the replacement.
The Toolkit rebuilds the draft against the committed replacement.
Relocation preserves the draft and its subscription to the same source object.

Publication and drawing keep the session alive across synchronous callbacks, and
publication also retains its source. The toolkit blocks conflicting commands
during confirmation and Apply. The draft rejects recursive writes and reload
while applying changes. Forced Toolkit
close releases the session and retires
preview presentation immediately. An executing callback can finish safely but
cannot perform a late Save or resume rendering a retired session. The session releases its working copy and package. Closing or rebuilding a draft
preserves the global history, cursor and Undo barriers. History references keep
old draft objects alive across GC. Replay targets those original objects, and
only a transaction affecting the current working package refreshes the open
editor's graph.

Deletion and module shutdown
release the working copy with its canvas and preview. Material-instance Toolkits
continue editing their own overrides live and see base edits only after Apply.

A graph session owns its selection and canvas state. Preview names derive from
the Toolkit window ID. User-scoped profiles retain panel preferences and graph pan/zoom
by resource path. Same-profile windows merge resource edits rather than overwriting
each other's cached settings. Relocation updates live and stored viewport keys;
layout-profile identity remains independent of resource names. Window IDs are
runtime-only. Persistence and the intentional removal of old layout namespaces
follow [asset editor layout profiles](../Framework/AssetEditors.md#native-panels-and-layout-profiles).

The asset editor subsystem observes Engine relocation and notifies the owning
Toolkit. Material Toolkit callbacks update stored viewport keys. Presentation
reads the current source name.
A module-scoped observer separately updates stored profile viewport records and
unregisters when the module retires. There is no local
asset catalog mirror. Deletion is observed through the existing object handle;
before drawing, a missing source closes the Toolkit and releases canvas and
preview state. Active graph gestures are canceled before switch, discard,
close, deletion cleanup, module unload, or shutdown.

## Instance Rendering Configuration

MaterialEditor exposes independent blend, shading, mask-threshold, two-sided and
depth-write override flags and values. Clearing a flag resumes inheritance while
preserving its authored inactive value. Effective supplying-owner labels come
from the bounded runtime resolver. Edits use the shared reflected whole-member
transaction path, so Undo/Redo and direct setters trigger the same owner revision
and variant rules. Recompile, diagnostics, compile status and thumbnail
readiness follow the selected shader owner. Cancel Compile clears the edited
instance's own requests across configurations. It cannot cancel a parent request
shared by other instances. Graph navigation still belongs
to the root material Toolkit.

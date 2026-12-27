# Material Editor Lifecycle

Summary: Define material preview resources, compilation controls, Apply and Save, working-copy and asset lifetime, and instance parameter overrides.

Modules: MaterialEditor, Engine, DurinEd

Last reviewed: 2026-12-28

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
The toolbar also controls mesh, quality, feature level and Bloom settings.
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
The preview does not modify the parent, its history or its compile policy.
Runtime vector storage uses float precision while the editor keeps the
authored value.

### Preview compilation

Preview rendering follows [Material System](../../../Runtime/Rendering/Materials/MaterialSystem.md).
Each preview document owns explicit Low/High quality and ES3_1/SM5/SM6 feature
selectors. Changing either requests the matching ordinary material variant and
does not alter the asset, global game quality, or RHI capability. Unsupported
feature choices are clamped to the active device capability. Preview, Apply, and
Save continue to use the same compiler lifecycle and accepted-program rules;
there is no editor-only selector evaluator.
Preview selection holds an `FMaterialResource` with an immutable backend,
feature level and quality key. Switching selectors preserves the other resources
and their proxies. `FinishCompilation` waits for the selected request, including
installation. Canceling a preview detaches that subscriber. Another preview
can still receive the shared result and its program diagnostics.
Thumbnail sessions and texture-node images follow the shared
[texture preview contract](../Assets/AssetThumbnails.md#identity-and-output-size). Texture
nodes sample published built allocations for every usage, including normals;
missing or pending allocations show a placeholder instead of source thumbnails.

## Compile, Apply, and Save

The toolbar exposes Compile and Apply. The user-scoped Auto Compile preference
is edited in Settings > Editor > Material Editor, reached directly through the
material toolbar, and is enabled by default. Opening a base material applies the preference to its working
copy's Engine edit policy. With Auto Compile enabled, a committed graph command
submits the preview when it changes the shader revision. Root-input drags commit
on release and connections commit after validation. Reflected material properties
and expression inputs publish their shader changes on the property's final
notification. Automatic dependency updates retain the Engine's 400 ms quiet period. Switching to manual clears the deadline.
Enabling Auto Compile submits pending edits. Withdrawing an edit deadline
does not deregister a FeatureLevel preparation already in progress. Semantic edits immediately detach obsolete default and FeatureLevel compile
associations and retire outdated maps. The preview can fall back until the
current draft compiles. A failed analysis leaves the fallback in place.
Compile submits the
working material through ordinary cache reuse. Running indicators derive from
live resource associations rather than a stored execution enum. Cancel Compile cancels its pending
work without blocking for worker retirement. Engine pumps automatic deadlines even for hidden
documents. Closing the document cancels compilation and retires the working copy.
Reopening or package replacement creates a fresh working copy with the preference.

For semantic material edits, Apply submits compilation if needed and waits for
the current draft's pending compilation before publishing. This includes a
pending attempt when the installed program is already current. The wait is
limited to the current draft. Apply requires a successful result for that draft.
After compilation, Apply checks the captured draft revision again. If an edit
landed during compilation, the user can apply the newer draft explicitly.
Apply checks the source material's authored publication revision for conflicts.
Package relocation and edits to sibling assets leave that revision unchanged.
Publication updates the existing source through material mutation boundaries and
submits its changed root and loaded dependent variants together. Scene references
keep their identity and runtime compilation retains its last-good failure policy.
Apply does not save the package to disk. Layout-only Apply copies positions and
labels onto the current source expressions and preserves their identity. It does
not request a compile or advance the material or function semantic revision.

Both sessions compare authored fields and presentation against the last applied
draft state. They classify in-place edits and history replay as unchanged,
layout-only, or semantic. This comparison uses the applied draft as its baseline
even when the working package is clean or the live source changed. Publication
checks the live source revision separately. Material and
function working copies preserve their stored function call bindings. Duplication
validates the complete authored graph before `PostLoad` restores derived state.
The material session submits the first preview compile after it sets the compile
mode and prepares the editing graph. Ordinary asset loading still submits its
initial compilation from `PostLoad`.
A domain-only change also advances the source revision when published.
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

## Reachable parameter views

The Diagnostics panel includes a Statistics section derived from Engine snapshots.
Engine returns statistics only for a current installed map. The panel shows
numeric inputs, texture-sampler pairs, Preshader instruction count,
temporary bytes, output float4 count, total uniform bytes, shader bytes,
dependencies and compilation time. Inputs count numeric declarations.
Loads and constants precede arithmetic and do not count as instructions.
A direct load can write an output with zero instructions and zero scratch.
Output slots include padding and exclude the reserved header. Uniform
bytes include that header. Scratch is the temporary float4 capacity of
one execution. It excludes retained program and proxy bytes, local
allocator overhead and the admission-only lane tracking tables.
See [runtime ownership](../../../Runtime/Rendering/Materials/MaterialSystem.md#preshader-evaluation).
A live MIR count appears only when the map provides it. Family counts include
pending and failed owners even when the current program is unavailable.

Refreshing the panel is read-only. **Measure source size** checks the displayed
map ID, rebuilds the current request and generates whole-material Slang on
demand. Stale or unavailable inputs produce no measurement. Inspection submits
no ShaderBuild jobs. For the shared projection path, see
[Material Shader Stage Selection and Sharing](../../../Runtime/Rendering/Materials/MaterialShaderStages.md).

Instance Parameters reads `GetAuthoredParameterReachability` once per
refresh. This query works before a shader map exists. Base Parameters lists
all parameter definitions, including disconnected owners, for shared metadata
editing. Base Details edits the selected owner. Numeric inline edits and Details update the same
node-owned default through parameter commands/sessions. Dynamic value changes do
not request shader compilation. Resource-only combined-node outputs contribute the
resource dependency without traversing the unused sampling UV branch.

Parameter panels subscribe to the current material's owning-thread parameter
invalidation event. Engine propagates definition, value, parent-chain and function
dependency edits to loaded descendants; reflected edits and history replay use the
same mutation boundaries. Package replacement invalidates retained row snapshots.
Stable frames do not traverse parent chains or compare package/render versions.
Position edits and compilation alone do not invalidate parameter rows.
A notified refresh rebuilds rows from the current definitions and resolved
values. The root material shares successful reachability analysis across
instances for the lifetime of its cached expression data. Failed analysis
reports diagnostics and remains retryable. A local override which becomes unreachable moves
to a removal row and remains removable; it is not rendered or
presented as active. Reconnecting the same GUID restores the preserved base
value and makes that override eligible again.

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
dependent materials cannot observe them. The same applied draft comparison
detects outstanding edits after Undo restores a clean working package.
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
detached compiler input. Semantic edits and output changes cancel obsolete
preview requests. Closing the document retires the preview and cancels its work.

Function Apply checks source function and graph revisions for external
conflicts. Layout-only Apply updates presentation through the layout setter.
Semantic Apply validates the prospective dependency closure, including recursion
through the original source identity, then publishes expressions and their
presentation through the expression setter. Semantic publication preserves
source identity and notifies dependents. Reflected function-expression drags notify
dependencies on release. A working function reaches source callers on Apply.
Base materials and static permutations follow their compile policy, including
the automatic 400 ms delay. Parameter-only instances retire obsolete local editor
requests and refresh their proxies from the nearest parent resource. An explicit
preview request on an instance returns a resource with its own status and
cancellation. Query that handle to observe preview work. The asset's
`GetMaterialResourceStatus` follows the drawing resource.
Drawing follows the nearest effective static permutation throughout that request,
including after cancellation and immediately after a static override is cleared.
Both paths leave the source package
dirty until Save. Apply clears
the working package dirty bit only if notification callbacks did not edit the draft
again. Save applies first and then persists the source. Function Apply is
synchronous; shader compilation stays on the derived transient preview material
and consuming materials. Compiler worker snapshots remain independent of this
editor session state.

The material toolkit handles successful history events for its working package.
It relinks existing graph pins after the owner and
expression callbacks have restored membership and published authored changes.
Dependent graphs receive function changes through their existing subscriptions.
See [graph transactions](MaterialGraphOperations.md#transactions-and-gestures)
for command recording and gesture completion.

Undo/Redo restores the draft and refreshes its graph for the affected current
working package, including when another toolkit initiates the replay. A restored
draft that differs from the last applied version needs a new Apply to reach the
source and its dependents.

The toolbar, Save, and Apply and Close share the toolkit's Apply
entry point. Save persists the source package after Apply succeeds. Apply and
Close publishes to the in-memory source and closes the editor, leaving the
source package dirty. A failed Apply keeps the draft and close confirmation open.
The close confirmation is driven by unapplied draft changes and offers Apply and
Close, Discard Draft and Close, and Cancel.
Discard Draft and Close releases the working copy and preserves any already-applied
source changes in memory. The toolbar and application exit still offer Save.

Discard Draft rebuilds either editor's draft from the current in-memory source.
Applied changes stay in
memory and the source package remains available to Save. Reload from Disk uses
package reload to restore the saved source after the user confirms any unsaved
package changes. Dirty packages open a synchronous
[Mona modal window](../../../Runtime/Application/MonaWidgets.md#synchronous-modal-windows)
focused on Cancel. The toolbar action checks approval before returning.
No workspace tick holds a pending reload. Approval requires the same open, writable toolkit, active session, source and package
identities, package path and unchanged source and draft revisions. Clean
packages reload directly. Both sessions expose the same reload operations for checking a
clean, idle draft and accepting a replacement source. The participant validates
the captured draft and replacement revisions before committing. The Toolkit
rebuilds the draft against the committed replacement.
Relocation preserves the draft and remaps its resource identity and source token.

Publication and drawing keep the session alive across synchronous callbacks, and
publication also retains its source. A single scoped publication guard rejects
reentrant Apply, Discard, normal close and toolkit history commands. Forced Toolkit
close releases the session, unregisters history notifications and retires
preview presentation immediately. An executing callback can finish safely but
cannot perform a late Save or resume rendering a retired session. The session releases its working copy and package. Closing or rebuilding a draft
preserves the global history, cursor and Undo barriers. History references keep
old draft objects alive across GC. Replay targets those original objects, and
only a transaction affecting the current working package refreshes the open
editor's graph.

Deletion and module shutdown
release the working copy with its canvas and preview. Material-instance Toolkits
continue editing their own overrides live and see base edits only after Apply.
Material callbacks remain synchronous. Runtime discovery is sealed before
notifications, and edits performed by listeners use fresh batches; see
[scoped material queries](../../../Runtime/Rendering/Materials/MaterialQueries.md#external-notifications-and-reentrancy).

A graph session owns its selection and canvas state. Preview names derive from
the Toolkit window ID. User-scoped profiles retain panel preferences and graph pan/zoom
by resource path. Same-profile windows merge resource edits rather than overwriting
each other's cached settings. Relocation updates live and stored viewport keys;
layout-profile identity remains independent of resource names. Window IDs are
runtime-only. Persistence and the intentional removal of old layout namespaces
follow [asset editor layout profiles](../Framework/AssetEditors.md#native-panels-and-layout-profiles).

The asset editor subsystem observes Engine relocation and notifies the owning
Toolkit. Material Toolkit callbacks update stored viewport keys and source
revision state, and presentation reads the current source name.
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
and variant rules. Toolbar cancellation/recompile, diagnostics, current compile
status and thumbnail readiness refer to the instance owner. Submitted work stays
queued in the manager until execution; it never requires an editor capacity retry. Graph navigation still belongs
to the root material Toolkit.

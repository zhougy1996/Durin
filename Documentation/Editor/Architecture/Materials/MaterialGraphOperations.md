# Material Graph Operations

Summary: Define material and function graph ownership, commands, transaction recording, and clipboard semantics.

Modules: MaterialEditor, Engine, DurinEd

Last reviewed: 2026-12-28

## Task routing

| Task | Read |
| --- | --- |
| Find the authored owner of a node, root input, or function port | [Ownership](#ownership) |
| Create, replace, connect, or remove nodes | [Inspection and commands](#inspection-and-commands) |
| Edit inline defaults, texture samples, or parameters | [Compact input and texture authoring](#compact-input-and-texture-authoring) |
| Observe published edits or replay them through history | [Change observation](#change-observation) and [transactions](#transactions-and-gestures) |
| Copy, cut, paste, duplicate, or lay out a selection | [Clipboard and layout](#clipboard-and-layout) |
| Author with the Engine function library or import recipes | [Standard function authoring](#standard-function-authoring) |
| Work with panels, search, pin visibility, or diagnostic navigation | [Material graph canvas](MaterialGraphCanvas.md) |
| Prepare a preview or manage Compile, Apply, Save, Discard, and reload | [Material editor lifecycle](MaterialEditorLifecycle.md) |

## Ownership

Editor Engine owns expression creation metadata and pin semantics.
MaterialEditor consumes them for palette entries, search and commands.
Game retains reflected class identity without graph editing methods.
Headless Cook uses Engine directly without the palette or graph UI.

In authored assets, `DMaterial` and `DMaterialFunction` own concrete expression children. Material
editor data owns the expression collection and typed root inputs. The material
stores the root position and Material Attributes mode. Expressions store their
positions and labels in `EditorLayout`. Each expression has a stable node GUID.
Its connections store an upstream expression reference and a signed output index.
Function and attribute connections also preserve their stable port or property
identity. Material instances edit inherited parameter and rendering overrides.

`DMaterialGraph` is a synchronized projection with a weak asset owner.
`FMaterialSchema` and `FMaterialFunctionSchema` supply graph-kind policy,
including creation eligibility, connection admission, and which nodes the graph
can own or remove. Canvas and Details act through the same graph and commands.
Base materials and functions have isolated working copies in their editors.
The [working-copy lifecycle](MaterialEditorLifecycle.md#document-and-asset-lifecycle)
defines source publication, dirty state, and reload. A graph command edits the
owner it was given.

A base material projects one protected output node, even with an empty body.
Root commands address an `EMaterialProperty`, including the packed
`MP_MaterialAttributes` connection. Both packed and individual connections stay
stored across mode and domain changes. The selected configuration determines
which inputs are active. `CaptureRootInputs()` provides a detached value for
bulk assignments, and `GetExpressionInputDescription()` inspects an individual
stored input including its inactive state.

### Functions and ports

A function terminal owns its `FMaterialFunctionPort` definition.
`GetFunctionSignature()` derives a read-only projection of those terminals.
Port editing keeps the GUID across rename and reorder. Creating a port creates
its terminal in the same edit. Function-call pins follow the live signature,
and call bindings use port GUIDs so compatible wires survive interface changes.
Connecting a newly used function output adds its call binding with the same
edit. Explicit replacement with a different callee matches compatible ports by
name.

A call may be inserted before its required inputs are connected. Editing
validation checks ownership, structure, and dependency recursion. Compilation
and package validation apply their stricter requirements. Removing an authored
terminal or expression updates affected bindings through the normal graph
publication boundary. Use the [preview lifecycle](MaterialEditorLifecycle.md#preview-resources)
for transient function wrappers and output selection, and
[expression building](../../../Runtime/Rendering/Materials/MaterialExpressionBuilding.md#traversal-and-invocation-state)
for compiler expansion.

## Inspection and commands

Node views carry display data, pin views expose connections and defaults, and
the authored objects retain the editable fields. `GetInputPin` and
`GetOutputPin` take display ordinals. `SourceIndex` identifies the authored
slot, with a negative slot for a function port awaiting its call binding.
A live pin is borrowed until reconstruction or removal. Handles resolve a
node and pin identity again after synchronization. Matching slots and named
ports retain pin IDs through local reconstruction.

### Creation and replacement

`FMaterialGraphCreationAction::PerformAction` resolves its graph and optional
live source before creating a node. Single-node creation returns the created
node pointer, or null on failure. Catalog actions use a registered expression
class. Function, port, and collection actions carry their typed context.
`CanCreate` filters available actions, and execution validates the actual
candidate, including the owner's `IsAllowedIn` policy. Creation with a source
records the node and new connection together. Function insertion uses the
first compatible signature input. [Expression descriptions](../../../Runtime/Rendering/Materials/MaterialExpressionBuilding.md#class-associated-authoring-descriptions)
own names, aliases, and type constraints.

New expressions receive fresh node GUIDs. Same-class replacement validates
the draft and updates the original object's fields. A class change replaces
the object while preserving the node GUID and its surviving layout. Type
changes can leave incompatible retained links for compiler diagnostics.
`RemoveNodes` clears every stored reference to a removed expression, including
inactive root inputs. Removing a Surface override restores the selected
attribute from the base Surface. Undo restores the recorded objects and links.

### Connections

`CanCreateConnection` checks live membership in the same graph, direction,
type compatibility, occupancy, and cycles. `TryCreateConnection` additionally
requires explicit replacement for an occupied input. It returns true only for
a changed connection. Repeating the same link returns false and leaves history
intact. `BreakPinLinks` returns void and clears one
input or all consumers of an output, including retained inactive connections.
A dynamic Set Material Attributes input uses the same admission rules when
adding its binding.

Commands write typed property slots or expression inputs and preserve each
valid output selector. Scalar broadcast and operand-dependent widths follow
the [numeric input contract](../../../Runtime/Rendering/Materials/MaterialExpressionBuilding.md#numeric-input-ownership).
Lower-level structural edits may preserve incomplete wiring for diagnostics.
Interactive connection admission still checks the live pins.

`SetUseMaterialAttributes` changes the active root mode in one edit.
Connecting, breaking, promoting, and pasting inputs leave the selected mode
and the other connection set intact. An open packed root uses the material's
attribute defaults. `MaterialEditing::SetConfiguration` validates and publishes
the domain and static properties together. Replay restores both together and
retains authored expression and parameter identities. A domain-only change
can also refresh the root interface.

### Command results

`FMaterialGraphCommandResult::Status` distinguishes `Succeeded`, `NoChange`,
and `Rejected`. An unavailable owner also yields `Rejected`. `Message` owns the text from
the rejection boundary, and `Diagnostics` preserves typed validation evidence
and source locations. `FormatMaterialGraphCommandResult` supplies the display
text for commands that return a typed result.
Use `DidChange()` when a caller needs to refresh after an actual edit. Movement
commands report failure through their optional error output.

Preparation validates the proposed edit before recording participants and
publishing. A rejected or no-op candidate leaves authored state, package
dirtiness, and history intact. A semantic change advances the owner's state
and lets the [material compile lifecycle](../../../Runtime/Rendering/Materials/MaterialSystem.md#compile-lifecycle)
handle invalidation and scheduling. Presentation-only commands publish layout
changes through their own path.

## Compact input and texture authoring

### Defaults and parameter commands

`PinDefaultValueChanged` and `SetPinUseConstant` address the authored input.
An explicit literal enables the constant even when its value equals the
inherited default. Reset clears the flag while retaining the literal and any
connection. Breaking or deleting a source exposes the enabled literal or the
definition fallback.

Function calls store connections by port GUID. **Connect constant** creates a
constant expression for a numeric input. Disconnecting restores the function's
declared default or leaves a required input unbound.

`ExtractInputDefault` creates an editable expression and retains the literal
fallback. `InlineInputNode` copies a compatible constant into the input and
removes its source only after the last consumer is gone. Commands that would
change the effective input by losing its required width or representation
reject. Parameters remain explicit graph owners. The individual Normal root
uses a flat tangent-space default, and its node value cannot be inlined as an
ordinary numeric default.

Promote-to-Parameter derives a typed parameter from the selected input,
inserting a channel mask when required. Constant conversion preserves the
node GUID and compatible links. Shared parameter commands resolve case-insensitive
names and types. A compatible existing name reuses the destination declaration's
GUID, default, and metadata. An unused name creates a declaration. A conflicting
type rejects. Renaming the shared declaration updates every reference without
changing parameter identity. Rebinding a node changes only that node's
declaration. Deleting one reference leaves other owners intact.

### Texture and UV commands

Texture Object Parameter owns a resource. Texture Sample Parameter also has
sampling inputs. Commands and the compiler use the stable
[`EMaterialSampleOutput` selectors](../../../../Engine/Source/Runtime/Engine/Public/Materials/MaterialProgramTypes.h)
and [expression pin definitions](../../../../Engine/Source/Runtime/Engine/Public/Materials/MaterialExpressionPins.h).
The parameter sample's resource output bypasses that node's UV calculation and
sampling. Normal textures decode through the RGB output, while RGBA and scalar
channels retain encoded values. See [surface evaluation](../../../Runtime/Rendering/Materials/MaterialSystem.md#surface-evaluation)
for the rendering contract.

`TextureCoordinates` selects a mesh UV channel and emits Float2. A disconnected
2D sample uses mesh UV0 unless an explicit coordinate default is enabled.
Connected scalars can broadcast to both coordinates. UV transforms and shared
coordinate flow are explicit expressions or function calls.

The surface Add Texture command creates a compact parameter sample and connects
the property's channel in one edit, replacing its occupied link. Normal selects
normal usage and a flat-normal fallback. The shortcut uses implicit derivatives,
so WPO uses an explicitly authored vertex-compatible source. Changing an
assigned texture or sampler is undoable. Updating shared parameter metadata
preserves each reference node's local sampling inputs. The
[canvas contract](MaterialGraphCanvas.md#canvas-and-diagnostics) owns which pins
and previews to show.

## Change observation

`DMaterial` and `DMaterialFunction` publish owning-thread changes via
`FMaterialGraphChangeSource`. A change set identifies changed nodes by GUID and
signals membership, content, interfaces, inputs, or position. Graph-wide flags
cover reset and root input or position changes. These flags tell observers what
to reread from the owner.

Commands and history replay use `FScopedMaterialGraphChange` to publish the
settled state. Repeated changes to one node coalesce, removal supersedes local
edits, and reset supersedes node-level hints. Reentrant changes wait for the
current dispatch to finish. Unsubscribing suppresses callbacks that are still in
the dispatch snapshot.

The editor graph watches its owner and directly referenced functions. It updates
positions in place, reconciles membership, and rebuilds affected pins and
downstream views when their type or interface changes. Call sites refresh when
function signatures change. A published command or history replay leaves the
graph ready for inspection. [Canvas refresh](MaterialGraphCanvas.md#canvas-and-diagnostics)
owns the drawing cache. Compilation and render-state publication run through
their separate lifecycle.

## Transactions and gestures

A graph command requests a scoped transaction by default. Nested commands
share the outer recording. Graph commands do not settle another tool's
gesture. Capture remains best effort for objects that cannot be recorded.
`bShouldTransact = false` skips opening a transaction. An active outer recording
can still capture its edits. Commands also support standalone use where the
caller has no editor transactor. Inspection, copy, and layout calculation
operate without recording history.

- **Field edits.** Validate input and binding changes before recording the
  material or expressions whose reflected fields will change. Record each
  participant before its first write. Changed connections, new call bindings,
  and shared declaration edits publish together. Downstream inferred pin types
  are refreshed from the settled state.
- **Structural edits.** Prepare the candidate membership, root links, and
  detached expressions before recording. Record the asset's ordered collection,
  changed expressions, and children being retired. Native object history owns
  those records and retains the required participants across GC.
- **Replay.** Restore recorded members and liveness before notifying graph
  observers. Replay targets the recorded objects even if a later insertion uses
  the same node GUID. An unrecorded lifetime change can make a replay target
  unavailable. See [structural history](../Transactions/Transactors.md#structural-history-and-barriers)
  and [exact participant identity](../Transactions/TransactionRecords.md#exact-participant-identity).
- **History publication.** Validation failure adds no entry. If history
  publication fails after the graph write, the transactor reports it and the
  published edit remains applied. Canceling recording from a graph notification
  discards its undo record while leaving the write in place.

The canvas settles controls once per frame. Completing a pointer gesture
or closing a menu clears only the pointer interaction. Apply and Compile call
`CommitPendingEdits()` before using the working copy. This flushes queued
parameter and root input changes, commits valid text, literal and port drafts,
and stops the dependent action on command failure. Deactivation and Discard
use `CancelPendingEdits()` to drop unsubmitted drafts and restore previews.
Unreleased node moves remain local and are discarded on either transition.

A parameter gesture records its transactional preview object and the shared
declarations it updates. The preview carries the draft across frames. The
material consumes the final value when the edit settles. Release, Escape, or
hiding a scalar/vector control commits the current valid drag value. A graph
color picker can commit on control release while the popup stays open, and
explicit picker cancellation restores its original color. Returning to the
original value leaves no gesture history. A stale binding rejects publication.
See [reflected property edit sessions](../PropertyEditing/ReflectedPropertyEditing.md#edit-session-lifecycle)
for control settlement and the [editor lifecycle](MaterialEditorLifecycle.md#document-and-asset-lifecycle)
for working-copy dirty state and history.

The canvas drag interaction captures the selected positions, semantic revision,
and transactor at the start. Drag samples validate detached coordinates for
drawing. On release the canvas submits the draft once through `MoveSelection()`
using the original transaction service. A busy service leaves the draft pending
for retry. Escape or a changed semantic revision discards the draft. Undo restores the
recorded positions or the prior displayed placement when a node had no
authored position. [Canvas interaction](MaterialGraphCanvas.md#canvas-and-diagnostics)
owns input handling and document transitions.

## Clipboard and layout

### Copy, cut, paste, and duplicate

`FMaterialGraphClipboardPayload` holds independently cloned expressions,
presentation labels, relative positions, a weak source-owner identity, and an
optional copied aggregate Surface binding. Its strong expression roots retain
referenced textures and functions even if the source asset is unloaded. See the
[clipboard definition](../../../../Engine/Source/Editor/MaterialEditor/Public/MaterialGraphOperations.h)
for the payload fields and the
[graph bounds](../../../../Engine/Source/Runtime/Engine/Public/Materials/MaterialProgramTypes.h)
for the node limit.

Copy returns an optional payload. It orders copied expressions
by GUID, requires authored positions, and omits the material output terminal.
Cut returns the copied payload only after removing the selected expressions in one validated command.
The canvas replaces its clipboard only when copy or cut returns a payload.
Duplicate uses copy and paste with the requested offset and records one edit.
Paste and duplicate return the new node GUIDs in clipboard order. An empty list
indicates failure. The canvas updates selection and paste offsets only after success.

Paste validates the aggregate graph count, relative placement,
expression eligibility, and dependencies before publication. It clones the
clipboard again, assigns fresh node GUIDs, and remaps selected links while
preserving their output selectors. Paste leaves the payload reusable.
Uncopied inputs survive a same-owner paste only if their exact source objects
are still members of that graph. A foreign external connection rejects even
if a node GUID matches.

- **Parameters.** Reuse a compatible destination name and type, including
  its current default and metadata. An unused name receives a fresh
  declaration GUID. Multiple copied references to the same declaration stay
  shared. Conflicting declarations reject atomically. Function graphs reject
  root parameter owners.
- **Functions.** Pasted terminals get fresh port GUIDs and unique names in
  the destination signature. Copied port-default references are remapped.
  A foreign payload must contain a referenced default input. Call nodes keep
  the callee's port identities, and recursive function dependencies reject.
- **Material output.** If the selection includes the source of the stored
  packed Surface connection, paste can reconnect that remapped source in a
  destination material. It leaves the destination's selected root mode
  intact and creates no additional output terminal.

Membership, links, declarations, and placement publish and replay together.
Rejected paste preserves the destination and its history. The shared editor
clipboard releases its retained expressions before editor module shutdown.

### Layout

`CalculateLayout` returns detached presentation data for the requested graph or
selection. It uses stored links, including inactive root inputs, and stable
ordering for repeatable placement. A selection-only layout accounts for
unselected nodes as occupied space. An invalid selection or a bounded placement
failure leaves the owner untouched.

`Layout` applies the completed positions as one presentation edit.
`MoveSelection` accepts node addresses and coordinates. A material root address
resolves against the receiving graph. A no-op
position command creates no history. Layout preserves expression membership,
links, labels, and shader identity. Opening or framing a graph uses displayed
fallback positions where needed. Only explicit presentation edits persist
positions. Fresh materials start with an empty body and a material root
with its initial position.

## Standard function authoring

`AssetForgeBuiltins` owns PBR recipe roles, stable parameter identities, and the
interfaces for the Engine's `UVTransform`, `SampleNormal`, and `SampleORM`
functions under `/Engine/Materials/Functions`. The loader checks the shipped
signatures and preserves compatible implementation edits. A missing or
incompatible function reports failure through the import or authoring caller.

Recipes publish independently owned concrete expression graphs using the same
typed root and function contracts as ordinary editing. Scene import creates
structural parents with source-required branches. See the
[scene import contract](../Assets/AssetImportFramework.md#scene-import) for
the importer and the [editor lifecycle](MaterialEditorLifecycle.md) for
editing and applying a library function.

## Related documentation

- [Material System](../../../Runtime/Rendering/Materials/MaterialSystem.md)
- [Material Graph Canvas](MaterialGraphCanvas.md)
- [Material Editor Lifecycle](MaterialEditorLifecycle.md)
- [Workspace Framework](../Framework/WorkspaceFramework.md)
- [Asset Catalog and Mutation](../../../Runtime/Assets/Packages/AssetCatalogAndMutation.md)

## Native validation

`MaterialGraphEditingTests` owns graph commands and history,
`MaterialEditorInteractionTests` owns canvas and preview interaction, and
`MaterialEditingPersistenceTests` owns editing sessions and package round trips.
Select the affected target using the [native test workflow](../../../Agents/Testing.md#select-validation).

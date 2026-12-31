# Material Graph Canvas

Summary: Define material editor panels, canvas geometry, semantic zoom, node creation menus, and diagnostic navigation.

Modules: MaterialEditor, Engine, DurinEd

Last reviewed: 2026-12-30

Commands, ownership, transactions, and clipboard semantics are defined in
[Material Graph Operations](MaterialGraphOperations.md). Preview resources and
Compile/Apply/Save behavior are defined in
[Material Editor Lifecycle](MaterialEditorLifecycle.md).

## Editor panels

The [Mona workspace](../../../../Engine/Source/Editor/MaterialEditor/Private/FMaterialEditor.cpp)
owns one graph per working copy. A vertical splitter on the right separates the
live preview from the scrolling inspector. The inspector follows the current
selection. Deselect nodes to edit the material configuration. Function documents
provide an output selector and input defaults. The instance editor places a
parent picker, rendering overrides and grouped parameter controls beside its preview.
The inspector retains separate sections for output selection, node details and
parameters. Selecting a node preserves parameter controls. Instance parameter
edits preserve the rendering controls while their resolved values and sources
remain unchanged. Hidden sections collapse in place. Detached controls reject
writes, and active controls recheck the current draft before committing.

Old docking records are ignored. Graph zoom and pan still use the material profile.

## Canvas and diagnostics

[MMaterialGraph](../../../../Engine/Source/Editor/MaterialEditor/Private/Graph/MMaterialGraph.cpp)
paints graph geometry and routes Mona input. The document canvas owns selection,
cached geometry and clipboard commands. Schema operations validate links and
graph edits. The graph slot holds a weak reference to the draft so controls
cannot extend a replaced session. Compile errors appear above Details.
Diagnostics with a location can frame a node or open the referenced function.

After a graph edit the canvas resolves the selection against the rebuilt graph,
drops missing nodes and rebuilds cached geometry on demand. A layout edit updates
positions while preserving the pin layout. Drag feedback stays on the canvas
until the move commits or the graph rebuilds. Synchronization invalidates
open menu actions immediately and requests a repaint. Menu commands also
resolve the current selection and pin before executing.

- Right-click empty space to search at the pointer or use Add node for the
  viewport center. The menu focuses search, ranks matches and remembers recent
  actions per document. Click a result or use Up, Down and Enter. The graph
  position is independent of the menu's placement near the window edge.
- Right-click a node to act on the selection. Right-click a pin to break links,
  promote an eligible input or access surface actions. Paste here uses the
  background click position.
- With the graph focused, numeric keys 1 through 4 create constants at the pointer. A, M, L, U, S, V and T
  select the existing creation shortcuts. Drop a function or a 2D texture
  from Content Browser to create a reference or a texture sample parameter.
- Click or drag to select. Command or Control toggles membership. Shift adds
  a marquee. Move selected nodes with the primary button and release to commit.
  Escape cancels the drag. Middle drag pans, the wheel zooms around the pointer
  and F frames the selection or all nodes.
- Drag between pins to connect. Start at an occupied input to reconnect, or
  hold Shift to replace it from an output. Drop either end on empty space to
  search compatible actions. Escape or a click elsewhere on the canvas dismisses
  the menu without changing links. An edit to the graph invalidates pending
  actions. Option or Alt click breaks links.
  Use the inspector to edit literals, constants and parameters. Apply publishes
  the working copy and Save also persists the package.

### Selected expression details

[Node details](../../../../Engine/Source/Editor/MaterialEditor/Private/Widgets/MaterialNodeDetails.cpp)
builds controls from the selected expression. The document checks the working
copy and current selection before submitting a command. Graph synchronization
invalidates the section until the inspector refreshes its selection. Edits
run on a detached expression and commit through the graph's replacement path.
A change to a shared parameter definition is distinct from changing the binding
on one node.

- Parameter nodes expose binding, display name, group, sort order, default
  value and type-specific presentation. Scalar ranges are optional. A texture
  object can switch between 2D and Cube. Sample parameters keep their dimension.
- Sampling modes change which mip and derivative pins are active. Connected
  unused pins retain their links and expose navigation and disconnect actions.
  Scene Texture uses the engine's scene input table. Selecting a point-only
  input disables linear filtering in the same edit.
- Get Material Attributes toggles output pins by attribute ID. Set Material
  Attributes lists compatible source pins and can restore the inherited value.
  Source choices resolve node and pin IDs again when selected.
- A new Static Switch without a condition gets an editable Static Bool
  literal. Use Static Bool Parameter for a named override. Editing a named
  parameter preserves its declaration ID. Existing custom data reads
  expose the starting index and component count. Function calls and collection
  parameters use asset pickers. Changing collection keeps the declaration ID
  when possible and otherwise selects the first declaration. Empty collections
  are rejected.

### Inline node thumbnails

Like Slate's `SGraphNodeMaterialBase` preview viewport, the Mona graph clips
preview tiles to the visible graph. Texture object and sample parameters use
an 88-unit square below the input rows. Output labels stay to its right.
Float3 and Float4 parameter captions include a clamped RGB swatch and keep
the original numeric values. Overview omits both kinds of preview.

Paint records visible top-level texture paths. The next editor refresh acquires
one `FAssetThumbnail` per distinct path from the shared DurinEd pool. The
Texture Editor renderers supply 2D and cube images. Empty, pending and failed
tiles show a placeholder. A changed texture replaces the immutable Mona
display source and invalidates paint. Leaving the visible set releases the
reference on refresh. Closing or replacing the draft releases all references
before the host resets the pool. These images represent texture assets.
They do not evaluate arbitrary expression outputs.

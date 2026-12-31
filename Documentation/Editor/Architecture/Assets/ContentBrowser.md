# Content Browser

Summary: Define browser item commands, capability queries, update notifications, UI synchronization, thumbnails, and permanent deletion.

Modules: ContentBrowser, ContentBrowserData, ContentBrowserAssetDataSource, ContentBrowserFileDataSource, MainFrame, AssetTools, DurinEd, AssetRegistry, Engine, TextureEditor, StaticMeshEditor, LevelEditor

The Content Browser presents the contents of automatically scanned mounted
content roots. It combines registered engine assets and ordinary files in one
directory-oriented view while preserving their different identities and
operations.

Its concrete models, panel body and source-thumbnail caches
are owned by the `ContentBrowser` module under
`Durin::ContentBrowser::Private`. MainFrame owns the singleton tool
instance and its docked/drawer presentation. Shared asset
registries, picker contracts, and thumbnail services remain in the flat
`Durin` boundary or their runtime modules.

Create, Import, Details, and Context Menu entries are deterministic scoped
extensions ordered by `(Order, Id)`. LevelEditor contributes Level creation.
MaterialEditor contributes Material, Material Instance, Material Function and
Material Parameter Collection. WaterEditor contributes Water Waves.

`RegisterAssetCreation` opens a synchronous [Mona naming dialog](../../../../Engine/Source/Editor/ContentBrowser/Private/Panels/AssetCreationDialog.cpp)
in the chosen directory in the workspace. The name field shares
selection and keyboard handling with Rename and New Folder. The registration
owns the creation callback. Retiring it or its requesting browser cancels the
prompt. Submission rechecks current write access, the directory mapping, name
and package occupancy. A failed attempt keeps the draft and displays the error.
Only the provider creates and saves the package. After the modal closes, the
browser reveals the result and optionally requests its editor. An editor-open
failure leaves the created asset intact.

TextureEditor, StaticMeshEditor, and LevelEditor contribute the existing Import
workflows and own their concrete modal state. ContentBrowser captures the live
Import snapshot for a selected virtual directory; MainFrame neither enumerates
nor dispatches concrete import families. Reimport remains capability-driven
through `FReimportManager` rather than this presentation registry.

MainFrame contributes **Run Python Script** for a single ordinary `.py` file.
It opens the host's Python Scripts presenter and submits the physical file through
the existing runtime session. The action declares `MutatesContent`, follows Play
mutation gating, and is retired with its presenter. Python-specific execution,
job state and errors remain owned by MainFrame/DurinPython rather than the browser.

Releasing a feature handle removes it from future snapshots. The host stops
dispatch and releases captured descriptors before unloading feature code. An import feature binds an active operation to the invoking editor with
`FScopedHostPresentation`. Completion, host retirement and module shutdown
release the binding. Active operations run in the owning editor's transaction
context and recheck destination permissions before submitting changes.
Commands explicitly declare `ReadOnly`
or `MutatesContent`, independently of their menu category; registration rejects
unspecified policies. Mutating commands are disabled while Play denies content
mutation, and dispatch checks the current policy again. An already-open presenter
still draws with submission disabled. Queued commands retain owned context and
registration identity rather than provider callbacks; unregistering or replacing
an entry prevents an old queued click from invoking it.

Asset definitions supply display names, icons, colors and category paths by full
qualified class identity. The browser resolves those values without loading an
asset. The legacy type-presentation registration table and fixed category enum
are removed. Dynamic category filters use path prefixes; persisted built-in filter
shortcuts resolve the same `Level`, `Meshes`, `Material` and `Texture` roots.
Filtering never infers type from display labels or class-name substrings.
Unknown types use their class leaf, generic icon and OtherAssets.

`RegisterAssetTypeExtras` independently supplies exact-class read-only details and
thumbnail badges. Removing extras preserves definition metadata; removing a
definition preserves applicable extras without inventing display metadata or
category membership. Definition and extras revisions invalidate browser
projections. Opening uses the asset-editor subsystem; thumbnail rendering and
Reimport retain independent feature registrations.

Production item, directory-tree, and background menus consume applicable Context
Menu extensions through the same presenter used by Create and Import. Context owns
the mixed selection (assets, redirectors, ordinary files, and directories), the
primary clicked item, current location, target physical/virtual directories, and
catalog revision. Right-clicking an unselected item replaces the selection;
right-clicking a selected item preserves multi-selection. A directory-tree target
supplies that directory as the selection and destination; a background menu has
an empty selection and targets the current directory. A physical directory need
not have a virtual mount.

Details extensions use `Details` instead of `Invoke` and must declare `ReadOnly`.
The selection panel prepares owned label/value rows, then draws them without
retaining provider callbacks. For a single asset it first asks the exact-class
details provider, then appends applicable Details extensions in `(Order, Id)`
order. Multi-selection details come from extensions that explicitly accept that
context; the browser does not arbitrarily invoke the first asset's type provider.

Presentation state lives in `ContentBrowserSettings.yaml`. When the file is
absent, the browser uses defaults and writes the new file; the retired Level
Editor browser keys are intentionally neither read nor migrated.

Settings > Editor > Content Browser owns hidden-file visibility, thumbnail size,
and Ctrl-wheel resize locking. The browser view-options popup links to that page
and keeps contextual type/redirector filters. Grid/list switching, selection
details, and unlocked Ctrl-wheel thumbnail resizing remain local browser controls.

## Panel and presenter lifetime

The editor advances pending scans and active imports even when the browser is hidden.
The controller schedules a single Mona update for model publications and user changes.
Mounting reads the current state. Arrangement handles responsive widths and visible rows.

The [panel controller](../../../../Engine/Source/Editor/ContentBrowser/Private/Panels/ContentBrowserPanel.h)
owns the query, model, selected item keys, pending reveal, preferences and thumbnail
references. Its [Mona view](../../../../Engine/Source/Editor/ContentBrowser/Private/Panels/RetainedBrowser.cpp)
owns input, drag and modal state. Reopening preserves history and query state.
A reveal is consumed once after the target projection settles. Removing the
active mount clears both published ranges and the selection.

The bottom **Content Browser** button and Ctrl+Space toggle the drawer
when undocked. With a live tab they reveal it in its actual window.
[MainFrame](../../../../Engine/Source/Editor/MainFrame/Private/Workspace/BrowserDock.cpp)
queries the global registration independently of foreground selection.
The [shared workspace](../Framework/WorkspaceFramework.md#shared-placement-and-recovery)
stores placement under the Host key even in a Level stack. The current
presenter reuses the retained view. Callers can rely on continuous state
and one live location per key, independent of widget identity.

| Location under shared registration | Reveal or Ctrl+Space | Window > Content Browser |
| --- | --- | --- |
| Closed or drawer | Open or reuse the primary drawer and focus search | Dock as for **Dock in Layout** |
| Background tab | Select it, expose its owning Major and focus search | Close that tab |
| Foreground tab | Focus search in its owner | Close the tab |
| Floating, including minimized | Restore and activate the actual window, select the tab and focus search | Close the tab and retire the area if empty |

Dock into the active Major's child. Prefer its last surviving local slot
in this session, then a lower split around the local root. Use a stack when space is limited.
If there is no eligible child, keep the drawer available. On dismissal or
activation veto preserve the original location and focus. On failed docking
restore the drawer and its focus. After a successful close the next reveal
can open the drawer. Preserve history, selection, query, pending operations
and a single set of subscriptions across transfers.

Use the left and right arrows for history. Choose
the grid or list icon beside **Import**. Use Ctrl+wheel or the size buttons to resize unlocked
tiles. When the result pane cannot fit a full tile row, it places names beside
small previews and keeps the preferred size for taller panes. The browser footer shows size buttons
in the regular grid at widths of at least 480 logical units. In narrow panels
Import keeps its icon and the search and filter controls wrap together. The current folder remains visible beside the parent menu when
the full path cannot fit.

The retained browser sizes the tree automatically until the user commits a
splitter change. Only a manual ratio survives resizing and host transfer as
a preference. Reset restores automatic sizing. Settings with no explicit
`ManualTreeWidth` flag interpret the legacy 0.24 as automatic and preserve
other valid ratios as manual.

The retained tree footer toggles a favorite for the current folder, reveals
that folder, or collapses all branches without changing the directory.
Folder context menus also toggle favorites. The collapsible Favorites group
appears only when it has entries. Preferences store virtual folder paths,
so a moved or unavailable folder can still be removed from the group by
right-clicking its shortcut. With the tree focused, typing a name prefix
selects a folder in the expanded tree, including rows outside the viewport.
Repeating a single letter cycles through matches.

Search includes descendants. The search field clears only its text. In the
filter menu, **All content** removes the type filter and **Clear search and filters** clears the search
text, type and category in one projection, preserving the directory and sort.
An empty filtered result reports no matches. Loading and enumeration errors
take precedence over this message.

The drawer presents the browser above the footer. An active drag,
a pending command or a modal edit delays automatic focus-loss dismissal.
Escape goes to the open popup or changed search draft first. Otherwise it
closes the drawer and restores the previous live focus target, falling back
to the preferred panel. Clicking outside or switching to another tool leaves
focus with the new target. A docked browser does not consume drawer dismissal.

Choose **Import** on the navigation bar to see importers for the current
directory regardless of the selected item. The menu displays its destination.
Right-click a tree folder, item or background, or choose the three-dot
**Actions** button for the current selection. **+ Add**, Ctrl+right-click
and empty space share creation actions for the current directory. Empty
space clears the selection. Folder tiles, tree paths and favorites use
the folder menu. In a mixed selection, only folders receive operations.
Creation requires one destination. Asset menus include **Selection Details**.
Choose **Find Referencers…** to query the registry and reveal a source
package from the resulting list. Opening the asset menu skips that query.
Ctrl+Shift+N starts a temporary folder. Use F2 to rename, Enter to confirm
and Escape to cancel. **Move To...** and **Duplicate To...** open a folder
picker inside the retained browser. Enter a folder to choose it. **Up** from
a mount root lists writable content roots. Cancel or Escape leaves the
browser location and selection intact. Approval rechecks the selection,
the writable mount and the provider's permission.
Drag from the
grid or list to a folder, a retained reference field or the Level image.
See [reference controls](../PropertyEditing/PropertyDetailsViews.md#reference-controls)
for picker assignment and undo.

The controller admits one presenter at a time. The controller stores the manual tree ratio. A failed save restores the last accepted split. Pending commands,
rename, folder creation, active drag and retained modals prevent creation of a second presenter.
Temporary detach keeps the grid rows for the same published order, withdraws
thumbnail requests and releases card images. Remount reuses the column count
until arrangement supplies a width. Retiring the view releases the grid.

Mona defers browser commands until input routing finishes.
A failed transfer restores the previous projection. Search takes keyboard focus
on explicit open. A pending reveal waits for publication and list geometry.
Directory publication and invalidation notify the presenter of the affected path.
The controller keeps source-aware selection across filters and view switches.
Check selected keys against the unfiltered record index after moves and removals.
Only the active list or grid translates user selection into keys. Restore visible
members with a single Direct operation. Each view owns its cursor and range
anchor. Rows retain shared item references across sorting and filtering.

Grid and list share the same double-click handler. Both presses must resolve
to the same `FContentBrowserItemKey` in one publication. The item must be
the sole selection when the second press arrives. The typed double-click
callback opens the item on that press. The handler invokes the existing
`EBrowserCommand::Open` route once, so current provider permissions still
apply. Enter keeps its selection-based behavior.

Both views consume [controller actions](../../../../Engine/Source/Editor/ContentBrowser/Private/Panels/ContentBrowserActions.cpp).
Menu entries share a selection snapshot and capture the item revision.
The menu stack dismisses the previous branch before dispatching a command.
A changed directory, order or selection invalidates the queued operation.
Menu and keyboard actions share controller capability checks. At dispatch,
resolve an explicit row by its source-aware key against the current projection.
Queue extension identity and context, then check registration serial, host
lifetime and mutation permission again. Clipboard text goes through
ApplicationCore. Tests inject in-memory storage. Failed preference writes
preserve the last accepted view options without reversing navigation.

## Content Model

`ContentBrowserItem.h` publishes the value-owned `FContentBrowserItem` snapshot
and item-kind vocabulary in `Durin::ContentBrowser`. Discovery, operations and
extension selection contexts use this same type. Extensions retain their own
copies; there is no extension-only item representation or stored identity copy.
Metadata and paths remain presentation values; opaque internal item data selects
the source that handles each operation.

The model caches its directory-tree mount display data by `FMountPaths` registry
revision. `ContentStorage::FContentMountPaths` is a stateless projection over the current mount
service, shared by navigation and operation validation. Operations retain no
mount snapshot or injected path service. Directory conversion handles mount roots
explicitly and resolves other directories directly, without a synthetic child.
The display snapshot never authorizes a mutation. Mount changes reach the model through the data subsystem's full refresh event. Publication and test-registry replacement
or restoration invalidate this cache; catalog reconciliation and pending async
result processing retain their independent frame-pump behavior.

- Folders are navigation items and remain visible under every content-type
  filter.
- Every top-level asset record in a registered `.dasset` package appears as its
  own real-asset or redirector item. Items use canonical
  `FTopLevelAssetPath` identity while retaining the owning `FPackagePath` for
  file, save, dependency, and whole-package operations. A multi-asset package
  therefore yields multiple items but only one package file.
- Every other regular file appears as a file. A file may be an import source,
  an asset-managed companion, or an unrelated project document; importability
  is a capability rather than an item kind.
- The default `All content` filter shows real assets and files together while
  redirectors stay hidden. `Show Redirectors` and the redirector-only filter
  reveal aliases explicitly; asset-class filters apply only to real assets.
  Folders remain visible even when all of their contained items are hidden
  redirectors.

Search is recursive beneath the current directory. Ordinary browsing shows
only immediate children. Folders sort before other items, after which the
selected stable sort applies.

Ordinary source item events merge directly into the view's keyed contribution
collection. Added and Modified replace only their source contribution, Moved
removes the old identity before merging the complete new description, and Removed
preserves any other folder contributors. Views bind each update with their own
operation policy and apply the baseline's compiled single-item filter. They do
not translate these events back into physical-path range invalidations.

The owner thread keeps one ordered index of logical items by normalized virtual
path, type and file owner. Folder contributions share a key. A batch stages
only touched keys, including deletions, while provider callbacks run. A folder
removal visits its exact key and the slash-delimited descendant range. Only
the departing source's contributions are removed. A new baseline replays
pending changes before publication.

Each changed row computes its visibility and sort value once per batch. List
and tile views read the same live array of shared rows. Equal sort values
and names form a range where the old row is located by identity. Replacing
a row at the same rank updates one pointer. Inserting, deleting or reordering
can shift a suffix of the array. Changing the query or type presentation
reevaluates the complete index. Borrow iterators only until the next update.
Commands retain their target row during dispatch. Gestures and menus check
the item revision to reject stale input.

Commands rely on committed provider deltas instead of initiating another list
capture after save, transfer, rename or deletion. Explicit full refresh and
navigation still establish a new baseline.

Filesystem enumeration isolates per-entry inspection failures from iterator
progress. An unreadable entry is skipped without truncating later siblings;
traversal failures stop safely and appear as bounded warnings in the status bar.
Reparse points are never followed while building the snapshot or directory tree.

### Discovery Ownership And Shutdown

Providers own native discovery and compiled filters as described in the
[data provider contract](ContentBrowserData.md#items-payloads-and-filters).
`FContentBrowserDataQuery` routes virtual list/tree scopes to those providers and
prepares value-owned capture work. The model schedules that work through the
existing task runtime and owns navigation, cancellation, request replacement,
the directory snapshot cache and change notifications. It retains no asset catalog
or native collector. Source-provided root enumeration also exposes nonphysical
folders in the directory tree; navigation and breadcrumbs use virtual paths.

Workers retain immutable source-prepared values and cancellation tokens. Live
source dispatch and payload binding stay on the owner thread. Publication checks
the captured source/mount identity and request cancellation; stale
results cannot become actionable rows. Directory requests compile current
provider inputs independently of earlier list captures. Views preserve their
selection, search, filtering, sorting and presentation state independently.

Stopping a panel closes its query admission, releases temporary contexts and
confirmed deletion capabilities, revokes publication rights, cancels captures and
releases thumbnail references. Completed tasks are still collected after admission
stops; their results cannot publish. Destruction drains worker bodies before module
code may unload. Synchronous discovery fixtures use the same owned capture boundary.

### Mounted Content Changes

Active data sources publish item additions, changes, moves and removals through
`DContentBrowserDataSubsystem`. The Asset source subscribes to the live asset
query. The File source publishes committed filesystem operations and reconciles
external changes in the background. Both run independently of open panels.
A source can request a full item refresh when it cannot describe the delta.

Open panels apply source updates to rows, selection, directory navigation and
thumbnail caches. A newly opened panel enumerates the current source state.
Import completion can reveal an exact object path immediately, before the next
data-subsystem tick. For a save callback carrying a package path, Reveal uses
the sole top-level asset in the published package. Multi-asset packages require
an exact object path. Explicit Refresh scans the auto-scan mounts and rebuilds
the view on success. AssetRegistry owns its catalog revision and change history.

### Directory Tree Snapshots

The model publishes child lists on the owner thread. A change names a normalized
directory key. An empty key resets the hierarchy. The destination picker and
folder view borrow cached children only during the current read. Missing lists
queue asynchronous capture. Invalidation also cancels affected work in flight.

Queued, capturing and published listings share an ordered index of virtual paths
ending in a slash. Notifications use the original request path. The model
processes source updates once before list filtering, navigation or replay.
File updates skip the directory index. Providers report changes in folder
membership separately. A folder addition or modification expires its parent's
listing. Removal also retires the folder and its descendants. A move applies
this rule to both endpoints. Prefix lookup keeps siblings such as /A and /AB
separate. For N entries and K affected listings, each folder update takes
O(log N + K) index operations. Full refresh and mount resets clear the index.

[BrowserFolderTree](../../../../Engine/Source/Editor/ContentBrowser/Private/Panels/BrowserFolderTree.h)
retains one node per loaded directory path. A changed listing reconciles its
direct children and retires removed subtrees. Navigation requests missing
ancestors. Expanding a folder requests child listings for newly exposed rows.
Collapsing keeps the loaded links and the open state of descendants. The tree
reads these links during projection without requesting I/O.

Expansion callbacks update the saved set of open paths. Filtering shows a flat
list of loaded matches and leaves the hierarchy intact. Clearing the filter
restores open branches from those paths. Favorite shortcuts have separate row
identities and their own group expansion state.

## Hidden Content

Assets, folders, and ordinary source, configuration, and documentation files are
visible by default. `.dbulk` files are internal package payloads and never appear
as ordinary file rows, including orphan payloads and case variants of the
extension. This presentation filter applies to browsing, recursive search, and
the Files filter; enabling hidden files does not expose package internals.
Asset size includes the registered package's `.dasset` and `.dbulk` bytes.
The hover tooltip shows the total and, when bulk data exists, both file sizes;
the list Size column and size sort use the same total.
Physical snapshots and recursive mutation scope remain complete. No ownership
is inferred from a shared filename stem, so ordinary source files remain visible.
Redirectors remain opt-in through `Show redirectors` or the Redirectors filter.

Any item beneath a path component whose name starts with `.` is hidden by
default. The Content Browser settings menu provides an explicit `Show hidden
files and folders` option. Hidden-content visibility is independent of whether
an item is an asset or an ordinary file.

## Operations

Texture creation enters through `Import > From File...`, currently restricted
to Texture2D. TextureEditor opens the native file picker and delegates naming,
factory invocation and save to its UI-independent file-import service.
The current browser directory and a collision-free filename-derived name select
the destination. AssetForgeBuiltins infers first-import texture settings from
filename hints and decoded source content. Errors use host notifications;
successful persistence refreshes and reveals the asset. Use **File > Save All Packages** after a failed write. See
[Source File Workflows](../../Guides/SourceFileWorkflows.md) for automatic defaults.

Assets open through registered asset editors. The factory receives
`FContentBrowserHostContext` once, separately from presentation settings and
persistence. That host provides a weak `DContentBrowserDataSubsystem` binding;
each panel owns only view/query state and borrows the shared data service. The
[provider contract](ContentBrowserData.md) owns source registration, opaque payloads,
item capabilities, batching and incremental notifications. Native providers retain
request-local policy and explicit deletion requests, with provider-owned
package/file operations and shared native recovery mechanisms.

Panel captures intent, confirms destructive scope and presents results. Menus,
shortcuts and deferred commands use `FContentBrowserItem` capabilities; batch save,
copy, move and confirmed delete route through the data subsystem. Destinations
remain virtual until the native adapter resolves them. There is no panel-level
asset/file execution dispatch. Clipboard and Explorer remain presentation/platform
actions. Asset-specific redirector maintenance uses optional host callbacks wired by MainFrame to the native asset provider;
creation/import/details extensions and asset definitions remain independently
registered. All queued execution rechecks current caller and provider admission.

Operations return bool for any contribution success and reveal explicit outputs.
Duplicate returns the created copy even when saving fails; the dirty copy remains
available for ordinary Save, with the save error reported separately.
Folder creation returns a source-owned temporary context without writing. Its
validation/finalization callbacks retain the original directory, validate inline
names without repeated global diagnostics and recheck current policy before
creating content. Each panel owns its context and inline editor. Failure retains
the editor; Escape, outside clicks, navigation and shutdown discard it without
writing. Only successful creation publishes an added item and reveals the folder.
The temporary item never enters the Model snapshot, selection or drag payloads.

The Panel logs diagnostics to Console and displays a brief error or warning;
it owns no diagnostic history. Providers publish actual changes through
`FContentChangeBatch`, with full refresh for unknown scope. Panels consume source
updates and refresh after attempted commands; they do not republish mutations or
interpret native recovery details. Explicit outputs drive reveal and selection.
See the [provider contract](ContentBrowserData.md#operations-and-request-state)
for result, binding and execution semantics.
The data source never refreshes Model. Each view subscribes to item updates and explicit refresh events.
The data service owns source ticking independently of views. Asset query subscriptions and File background reconciliation deliver updates with no open browser.
**Duplicate** and `Ctrl+D` clone one selected real asset into the same
writable folder with a unique name. **Duplicate To...** uses the same
operation for the source folder. For another folder it invokes the item's
Copy action, keeping the original name and refusing occupied destinations.
Both paths leave the new asset dirty until explicitly saved.
`Ctrl+C` and the Copy context action accept ordinary files, folders, and mixed
selections. A single real asset retains its canonical top-level identity on the
system clipboard. Other selections retain an owned in-process snapshot shared
by browser panels, guarded by a system clipboard token; replacing that token
invalidates the selection. This is an editor clipboard, not OS file-transfer
interoperability. `Ctrl+V` and Paste target the current folder; a folder context
menu can paste directly into that folder. Paste keeps source names, merges existing directories and fails existing files/packages without replacement. Inspect actual results before retrying a mixed batch; there is no public per-item
retry ledger. Duplicate retains suffix selection.

Each provider validates its own copy scope, collapses selected descendants under
selected folders and preserves empty directories and hidden ordinary files. Sources
execute independently; there is no all-providers-before-write preflight.
It rejects mount roots, nested mount boundaries, reparse points, missing sources,
redirectors, unknown packages, and pasting a folder into itself or a descendant.
Assets use AssetTools duplication with new identities; ordinary files retain
identical bytes, including embedded path references. Bulk payloads are recreated
by asset persistence, never copied independently; orphan `.dbulk` files block
copy even inside folders.

Copy retains earlier successful writes after independent failures. Native
providers report retained/uncertain recovery locations and protect their own
remaining writes. A provider failure does not cancel independent sources. Asset
copies may retain a dirty live copy after persistence failure; diagnostics describe
that state. There is no generic transfer cancellation or cross-provider rollback.
Background query cancellation and deletion confirmation dismissal remain supported.

Opening a
redirector resolves and opens its final real asset; redirectors are excluded
from ordinary pickers, rename, and drag-move.
Ordinary files open through the operating system and use filesystem operations.
Package-owned `.dbulk` files are handled through their owning asset. Ownership
requires a declared external bulk segment in the current package header.

Every authorable asset uses AssetTools editor save actions over Engine's sole
package persistence authority. `Save
Package` is enabled only for a resident Dirty package, whether newly created or
already published. Closing or rolling back unsaved work must explicitly select
the discard-unsaved unload policy. `Resave Package` may be
used on a clean compatible current-format package and is labeled recommended
when live load observed a registered legacy reflected identity. Multi-selection
routes `Resave Selected Packages` through source bulk save; independent successes
remain saved when other requested packages fail.
Presentation never turns a resave recommendation into an unsaved-change
decoration or close prompt. Registry and item snapshots refresh only after
verified publication.

Double-click routes through the asset editor subsystem and its registered exact-class
asset definitions. `MaterialEditor`, `TextureEditor`, and `StaticMeshEditor` register
their asset routes. Each StaticMesh asset opens in the **StaticMesh Inspector**
workspace, which also supports grouped inspection. The static mesh importer registers for editor ticks while active. Only a successful save triggers the browser reveal callback. A failed write leaves the [import form](AssetImportFramework.md) available for reading and copying the error.

## Retained List

The retained list uses a pinned [Mona table header](../../../Runtime/Application/MonaWidgets.md#header-and-multi-column-rows)
above virtual rows. Name fills the space left by Type and Size, initially
160 and 96 logical units. Drag their left edges to resize. The same header
retains these widths through grid switches and temporary column hiding.
As available width shrinks, the list hides Size and then Type to reserve
160 units for Name. The footer sort menu takes over the indicator for a
hidden key and offers both directions for every column. Header activation
and the menu request a sort from the browser model. Only its accepted sort
is displayed.

The details list and tile view borrow one ordered array of shared rows.
Position lookup uses the model's sort comparison and matches row identity
within the equal range. A reveal passes the item directly to the active view.
Refresh, sorting and filtering keep surviving visible rows. Replacing an
item retires its binding. A type presentation change rebuilds all bindings.
Selection, drag and activation receive the item directly. The controller
stores item keys across queries. The path tree uses separate nodes for physical folders and
favorite shortcuts, even when both refer to the same folder.

Type labels such as Static Mesh are presentation text. Search and sorting
keep the original provider values. Size sorts by raw bytes and uses binary
units for display. Folders have blank size cells, unavailable sizes show
an em dash and known empty files show `0 B`.

## Thumbnail Requests And Refresh

The [retained grid](../../../../Engine/Source/Editor/ContentBrowser/Private/Panels/RetainedBrowserGrid.cpp)
uses [MTileView](../../../../Engine/Source/Runtime/MonaCore/Public/Widgets/MTileView.h).
Each realized item owns one card. The view determines the column count from
the available logical width and retains surviving cards across resizes.
The browser supplies the tile dimensions and thumbnail demand. Preview size snaps to physical pixels at the current scale.
On reflow, the grid maps the first visible item key to its new row. A cursor
that was visible stays in view. Scrolling away from the selection keeps the
cursor available for keyboard navigation without pulling the viewport back.
Explicit reveals and directory scroll resets take priority.

The [request service](../../../../Engine/Source/Editor/ContentBrowser/Private/Assets/ContentBrowserThumbnailReferences.cpp)
retains one entry per immutable browser row in the realized range and up to
two prefetch rows on either side. The grid passes only this window after
layout. A list refresh with the same rows and priorities requires no provider
reads or new requests. A replacement row can have the same item key and still
needs fresh attributes. A prefetched row entering the viewport keeps its
preview and gains visible priority. Leaving the window releases its reference.

The tile layout reserves six units between cards and six from the square
preview to the name slot. Folder, file and asset cards share the same row
height at a given viewport and zoom. The directory contents do not affect
the height. See [editor style](../../Design/MonaEditorStyle.md#roles) for
artwork and caption alignment. The regular grid retains the preferred 56–160 unit
preview (88 by default) and drops the type line first when height is limited.
Shallower hosts use a 40-unit side preview with a type line when it fits,
then a 24-unit name-only layout. Folders and items whose type matches the name omit the type caption.
Hit testing uses the arranged card including both text lines and excludes inter-card gaps. Pending
previews show three dots and failures show an exclamation mark on the fallback
artwork. Ready images preserve their aspect ratio.

Regular and compact grids prioritize the segment after the final underscore
for non-folder names with a separator. Folder names, unsegmented names,
type captions and list columns use end ellipsis. Each card binds the full
name as its tooltip and clears it on release. The single-item
selection summary uses the original name even when the card is narrow.

Cards publish weak display sources. Each source retains one texture and never
changes identity. Rebinding or closing releases the card's reference, so an
old paint list cannot display a replacement image. The source-image cache
checks generations across eviction and reopen. It withdraws unused pending
requests before upload and invalidates cached paths on committed changes,
including same-stamp replacements outside the current view.

The [source image cache](../../../../Engine/Source/Editor/ContentBrowser/Private/Assets/SourceImageThumbnailCache.cpp)
indexes normalized physical paths using the platform comparison rules. It keeps
the original spelling for file access. A file change looks up its exact key.
A directory move checks the old and new subtrees using separator-delimited
prefixes. Directory timestamps alone do not invalidate children because file
discovery reports child updates separately. A full refresh clears memory demand and resident previews.

Demand changes retire only the previous window. Visible textures stay pinned.
The cache tracks resident bytes and orders unpinned textures by last demand
and path so an upload can evict the oldest entries without sorting the cache.

ContentBrowser owns item presentation, ordinary-file image decode/cache, and
request admission. On entry, `FContentBrowserThumbnailReferences` resolves
the asset path against AssetRegistry or reads ordinary image metadata.
The image cache updates physical-path demand only when image membership or
priority changes. Its tick advances decode and upload work independently.
The shared asset pool consumes catalog changes and resets scheduling priority
each frame. The browser renews that priority through retained `FAssetThumbnail`
references. MainFrame advances the shared pool once per frame. Cards do not select a
renderer or production path. `DurinEd` owns scheduling, persistence,
render/readback/upload, preview scenes, reference pinning, texture reuse, and
budgets. Feature editor modules own their exact-class renderers. Unsupported
classes keep their ordinary asset icon and create no pool job. Item snapshots
retain identity, paths, class, display size and modification time; they carry no
thumbnail identity, source override or package-cache fingerprint. Supported
ordinary images use physical path and display metadata for memory residency.
A committed file change invalidates that entry even if size and time match.

The [disk cache](../../../../Engine/Source/Editor/ContentBrowser/Private/Assets/SourceImageThumbnailDiskCache.cpp)
shares one default object index across panels. On a memory miss a worker reads
up to 32 MiB of encoded source data. The disk key includes those bytes, preview
dimensions and generation settings. A hit saves source decoding and resizing
but still reads the source. A miss decodes the same bytes used for the key.
Retiring a request cancels pending publication. A store already in progress
can finish under its own content key without replacing a newer image. Old
objects age out under the disk budget. Operation results do not initialize
preview data.

Refresh, navigation, move, delete, reimport, panel close, and editor shutdown
cancel obsolete owned requests before rebinding the visible snapshot.
Ordinary item updates retain matching thumbnail references across delta
publication. Metadata/residency notifications are not pixel invalidations;
content/dependency changes are handled by the shared pool. Scoped regeneration
retains a valid old preview until replacement, while withdrawn resources and
unknown full invalidation revoke their pixels immediately.
Visible work outranks prefetch, duplicate keys coalesce, and all concrete asset
types share the same bounded scheduler and one-rendered-capture-per-frame limit.
Renderer removal stops admission and drains that renderer generation's queued
or in-flight leases without affecting renderers registered by other modules. During editor
shutdown MainFrame first stops Content Browser admission, then unregisters
feature integrations in reverse composition order. That retires extension
callbacks and cancels feature-owned dialogs and thumbnail renderer leases. The
browser has already released its asset-thumbnail references; destruction then
drains any admitted import and ordinary-file cache before workspace state and host
notification surfaces disappear. Concrete modules unload only after this
host-owned teardown.

Selection details are presentation snapshots. TextureEditor owns TextureCube
metadata inspection and its bounded cache keyed by asset identity,
registry revision, and file metadata; drawing details never loads the package.
Runtime-only platform or build fields are shown as unavailable when they are not
serialized.

Redirector details show the direct and final targets, complete chain and
terminal state, hard/soft/redirect referencer counts, and reference-index
completeness. Referencer navigation reveals the selected owner. Selection,
folder, and project-wide Fix Up commands call the shared AssetTools operation;
an empty virtual directory never falls through to project-wide scope. Failed
analysis/publication retains every alias and reports the blocking participant.
AssetTools prepares and resumes the opaque Engine job without adding editor
history; ContentBrowser cannot invoke package/store rewrite, alias deletion,
verification, or recovery phases separately.

Create, import/reimport, duplicate, rename, move, and folder relocation
through the shared publication seam reject a redirector-occupied destination.
The error names the final destination and directs the user to Fix Up or remove
the alias closure rather than treating the path as vacant.

Content-item drag and drop supports ordinary files, folders, and mixed selections.
Pressing a selected group member defers selection collapse until release.
The Mona view builds a [drag snapshot](../../../../Engine/Source/Editor/ContentBrowser/Private/Panels/ContentBrowserDrag.h)
of provider items. The browser resolves tree, grid and list folder targets,
checks write access and move capabilities and dispatches `MoveItems` after
input routing. The data subsystem resolves source contributions again.

Mona targets receive only top-level asset paths. A mixed group with one asset
still uses the collection operation and cannot assign a single property.
A detached source, replaced item order or withdrawn provider invalidates the
retained drag. The Level image records placement separately from file moves.

Asset, file, and folder rename build a new destination name and use the same internal move commit
path. Asset object names survive package rename; ordinary file rename retains the
existing extension when none is supplied. Selected descendants are collapsed
under selected folders; empty directories are preserved.

Capability queries inspect the selected item, name and final destination without
recursive planning. Queries do not reserve destinations: each executing provider
reads current mounts and validates its recursive scope before writing. Planned item
notifications are published only through the commit path, never after a rejected
preflight. Individual assets may relocate across writable scanned mounts through
AssetTools; ordinary files and folders stay within their source mount.

Provider preparation validates mounts, source/destination ancestry, reparse paths,
unknown packages and companion ownership before writing. Shared directories merge;
files and packages never overwrite existing destinations. Selected descendants
collapse beneath selected folders. Asset rename/move runs synchronously through RenameAssets with exact object
paths. Normal rename changes the selected object name and its package leaf;
multi-asset packages retain unselected siblings. Dirty and unsaved asset items
use live identity rather than requiring a preliminary save. Ordinary file moves copy without
replacement, verify byte identities, then remove only the verified source. Failed
source removal retains the destination and reports both paths for recovery.
Independent failures retain prior commits; admission loss or uncertain native
recovery stops remaining writes inside that provider. Registry publication failure retains
committed content and requests reconciliation. Source cleanup removes only empty
directories; retained redirectors produce a warning. Authored relocation never
enters global object-edit Undo/Redo. See
[asset mutation](../../../Runtime/Assets/Packages/AssetCatalogAndMutation.md#rename-and-private-byte-transformations).

The browser's navigation roots come from automatically scanned mounts. Providers
may contribute logical items beneath those roots without physical storage.
Filesystem-backed creation and rename operations additionally require the owning
mount to be content-writable. These browsing constraints do not change the
validity of typed source paths or Engine's authoring policy.

Its asset rows are a UI value projection of `CaptureAssetQuerySnapshot`.
ContentBrowser performs no live-object enumeration and never manufactures disk
package metadata for unsaved assets. GameThread captures filenames and display
metadata until explicit invalidation; workers receive those owned UI values.
Import and creation completion callbacks only reveal/open assets; they do not
report a mounted-filesystem mutation or trigger a Registry rescan. Filesystem
notifications remain reserved for actual filesystem changes.
Providers consume `OnAssetQueryChanged` and publish item-data events. Views
invalidate affected caches and cancel obsolete captures; pickers share the same
creation, rename, save, unload and discard events. Unsaved assets and their implied folders can be browsed
and revealed without writing directories or packages. Explicit Refresh consumes the single `FAssetCatalogRefreshResult`,
including catalog/reference completeness, prior and resulting revisions,
counters, warnings, and structured errors; the panel never retains a registry
pointer or reads mutable last-error state. A failed refresh may display the
explicitly retained prior snapshot, but it is not presented as a newly complete
catalog.

## Deleting assets, files and folders

The panel submits the selected item contributions to the data service. A mixed
selection can produce separate confirmations for the asset and file batches.
For example, deleting a folder containing a texture and a text file selects
the texture through the asset provider. The text file stays on disk unless it
was also selected. Once a selected directory is empty, the file provider can
remove it. Each provider reports the changes it committed.

Asset deletion uses the selected export identity, including for redirectors.
The delete model checks references, package state and companion ownership
before execution. The file provider checks the identities of selected ordinary
files after confirmation. Both paths permanently remove content. Recovery of
removed bytes requires an external copy such as version control.

See [Content Browser Data](ContentBrowserData.md) for provider dispatch,
execution ownership and the direct ObjectTools folder API.

## Related Documentation

- [Asset Import Architecture](AssetImportFramework.md)
- [Asset Thumbnails](AssetThumbnails.md)
- [Source File Workflows](../../Guides/SourceFileWorkflows.md)
- [Canonical Resave](../../Guides/CanonicalResave.md)
- [StaticMesh Inspector](../../Guides/StaticMeshInspector.md)

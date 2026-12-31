# Asset Thumbnails

Summary: Define the shared Thumbnail Manager, renderer, asset-thumbnail, pool, persistence, and presentation contracts.

Modules: DurinEd, ContentBrowser, MainFrame, MaterialEditor, TextureEditor, StaticMeshEditor, LevelEditor

Last reviewed: 2026-12-27

Generated previews are disposable editor data. Embedded images belong to
the package and survive ordinary saves, including edits to the asset.

## Public Model And Ownership

- `DurinEd` owns `DThumbnailManager`, `DThumbnailRenderer`,
  `FThumbnailRenderingInfo`,
  `FAssetThumbnail`, and `FAssetThumbnailPool`.
- `DThumbnailManager` maps one exact asset class to one renderer object.
  It rejects duplicate registration, owns the shared default pool, and performs
  explicit shutdown. It does not construct draw jobs.
- Feature editor modules register reflected concrete renderer classes and own
  move-only `FThumbnailRendererRegistrationHandle` values. Material/MaterialInstance,
  Texture2D/TextureCube, and StaticMesh logic
  remains in the corresponding feature module.
- `FAssetThumbnail` is the UI-facing reference for one asset path, requested width and height,
  and pool. It owns no asset, task, preview world,
  render target, or RHI resource.
- `FAssetThumbnailPool` owns coalescing, priority, state, generation, preview
  view family submission, readback, upload, pinning, LRU retention,
  cancellation, diagnostics, and statistics.
- The private `FAssetThumbnailCache` owns asynchronous pixel lookup, decoding,
  encoding and persistence. It has no scheduler, renderer or capture dependency;
  the pool owns pending read futures and all rendering transitions.
- The public persistent object store is shared with ordinary-file thumbnail
  caches. Its `FThumbnailObjectStoreSettings` and budget helpers depend on no
  asset pool or preview scene. Queue/index implementations remain private to
  `DurinEd`.

`ThumbnailManager.h` declares registration, handles and shared-pool ownership.
`ThumbnailRenderer.h` declares the loaded-object renderer and its
capability/draw entrypoints. `ThumbnailDrawContext.h` contains the
concrete draw setup and resource-lifetime context. The private request queue
contains only pending `FAssetData` values and priority. The pool computes cache
keys at admission and retains only asset data, output settings, key
for admitted work. There are no renderer-generation
or request-serial counters, thumbnail cancellation tokens, or shared execution
phase protocol. Concrete renderers derive directly from
`DThumbnailRenderer`; the fixed output contract needs no intermediate base class.
All concrete renderers are `DCLASS` objects with initializer constructors.
`RegisterCustomRenderer(AssetClass, RendererClass)` validates a concrete renderer
class and constructs a transient instance through `NewObject`. It returns a
move-only registration handle, empty on failure; registration does not retain or
return diagnostic strings. The native manager
service retains registered instances and pool-owned jobs retain active instances
with GC strong references; native
smart pointers never delete a renderer. One renderer class may serve multiple
asset classes through independent registrations. The manager constructs `FThumbnailRenderingInfo` from the registered asset
class and renderer instance; asset/renderer class names, reflected classes and
the borrowed instance are available through `GetRenderingInfo`. Renderers do
not describe their own registration or return generator metadata.
Asset class names remain the unloaded-catalog lookup boundary. Production has no
instance-registration overload; synthetic catalog tests inject managed objects
through a private test access seam.

`FAssetThumbnail` and pool access use Asset Registry `FAssetData` directly.
Callers do not provide package size, modification time or format version.
Private key capture obtains the current root and transitive package closure
from the Asset Registry and validates asset identity before cache lookup.
A warm hit does not load an asset or invoke the renderer. Cache policy belongs
to the pool and private key implementation, with no renderer description phase.
The object drawing boundary is `CanVisualizeAsset(DObject*)` and
`Draw(DObject*, FThumbnailDrawContext&)`. There is no public session factory,
polymorphic generation input or caller-managed session lifetime.
`AssetThumbnailPool.h` exposes resource management without including the concrete
preview scene. The private queue coalesces pending demand and selects the next
asset without loading or drawing it. The admission budget counts requests taken
from this queue. On ticks with new admissions paused, completed cache hits can
still upload and display. Already-admitted misses can load and draw within the
preparation-slot, frame-time and draw budgets; a deferred miss leaves other
completed cache hits free to upload.

The process manager lazily creates one shared pool. Tests and isolated editor
tools may inject a local manager into a local pool. Manager and renderer public
contracts do not expose a parallel registry, cache facade, or generation
extension hierarchy.

## Identity And Output Size

The default request is 256 by 256 pixels. Content Browser scales that output to
its card layout. Callers can request other widths and heights. The pool and
scheduler use a private `FThumbId` containing the asset path and requested
pixel dimensions. Each size owns its references, queued work, readback, upload,
and GPU budget entry. `RefreshThumbnail` targets one size and
`RefreshThumbnailsFor` refreshes every tracked size for the path.

Persistent keys use a canonical little-endian encoding of canonical asset path,
exact asset class, reflected renderer class name, requested output settings and
sorted package metadata for the root and dependencies. The private `ThumbnailCacheVersion`
covers both key encoding and preview implementation changes; bump it when fixture,
shader or rendering behavior changes. This deliberately invalidates the shared
thumbnail cache rather than exposing separate per-renderer version contracts.
Older cache objects are regenerated automatically. The project-local
`DerivedDataCache/AssetThumbnails` store uses PNG objects and a persistent
index separate from ordinary source images.
Renaming the reflected renderer class changes cache identity.

Material and MaterialInstance draws acquire the retained
`/Engine/Models/Sphere` fixture and attach their material to a component in the
renderer-owned preview scene. They perform no transient mesh import or private viewport
allocation. Material keys include the sorted, cycle-guarded parent-material and
texture dependency closure.
StaticMesh keys include LOD 0 framing and default-material closure. TextureCube
keys preserve wide environment orientation and visual-contract versions.
Texture2D captures the published built GPU allocation through the shared
TextureEditor preview renderer, including compression and mip sampling. It never
reads source art or falls back to it. Cold jobs wait for pending publication,
retain an immutable allocation snapshot, and reject changed platform data, usage, or allocations before publication. Keys identify the
Built/Auto/RGBA presentation through the renderer class and private cache version; package fingerprints
cover saved build settings. Warm hits do not load textures or source pixels.
Image captures use the same scheduler, cancellation, readback, and persistence
budget as scene captures.

DurinEd owns `FTexturePreview`, `FTexturePreviewOptions` and
`RenderTexturePreview` in `Preview/TexturePreview.h`, under namespace `Durin`.
`FTexturePreview` owns the input and filtered output. Consumers acquire the
current texture through `GetDisplayTexture()` without backend registration. Data
selection (Built or explicit Source), interpretation (Auto, Raw, Normal), and
channel inspection (RGBA/R/G/B/A) are independent. Auto reconstructs normal RG
with the material decoder and maps signed XYZ to display RGB; individual channels
always inspect stored values. Color sampling restores sRGB display encoding
without transforming alpha. Output fits the aspect ratio with transparent margins.
The texture editor and material graph use the same renderer as thumbnails;
material nodes retain and share bounded 256-pixel previews of built allocations.
The shared shader program belongs to DurinEd. Its module shutdown releases shared
pipelines after dependent feature consumers retire and before the render thread
stops; unloading TextureEditor does not release material graph resources.
Source/Built selection, build settings and volume slicing remain in TextureEditor.
The resource-creation slot exclusively owns the shared pipeline payload; draw
calls borrow its resolved resources without a second persistent reference set.
Interactive preview outputs use render-target and shader-resource flags only.
Thumbnails with a pixel consumer opt into CPU readback. Uploads remain synchronous.

Fixed preview mesh paths are shared constants in `PreviewMeshPaths`. Material
thumbnail renderers lazily request the sphere through a retained async-load
handle. The handle belongs to the renderer, so retiring one draw does not cancel
shared fixture loading. Renderer destruction cancels that handle. Cache hits do
not create a scene or start fixture loading. Material preview documents retain
their own acquisition handles; there is no synchronous editor-session mesh owner.

Draw jobs validate captured asset/resource revisions before their pixels can
be accepted for display or persistence. GPU upload results belong to the entry that initiated
them and cannot be routed to a replacement entry by asset path. Save, move, delete, reimport,
dependency change, resource rebuild, explicit dirty refresh, renderer
replacement, and corruption either produce a new key or reject stale work.

## Renderer Lifetime And State

A cold cache miss creates one private pool work record holding the renderer GC
reference and a nonblocking root `RequestAsyncLoad` handle. Loading starts at
cold admission. Once loaded, the pool validates the catalog class, calls
`CanVisualizeAsset`, then polls `PrepareDraw` when a draw slot is available.
After preparation succeeds the pool calls `Draw` with its output available.
StaticMesh and Material check asset readiness and retain the mesh resource
revision. Each binds its preview asset, submits a view family, and unbinds that asset
before returning. Material keeps the sphere mesh and clears its slot overrides.
StaticMesh temporarily binds the mesh during `PrepareDraw` so the preview scene
can check component PSOs and proxy creation before admitting the draw. It
releases the binding on every preparation attempt. The job retains the PSO
request IDs across retries. Material prepares the sphere with the requested material
on every slot and clears the overrides before returning from each preparation
attempt. Its draw rebinds the material, submits the family and clears the overrides.

Texture2D and TextureCube check their texture allocations in `PrepareDraw`
and capture the allocation for rendering and validation. The 2D preview,
cube projection and cube display passes use their published editor global
shader sections. Parked jobs retain scheduling times,
and a successful preparation permits a draw in the same tick. The context
owns configuration and validation callbacks that capture submission snapshots
by value. The context checks that the root object still exists.
Terminal drawing failures receive a default reason at the context boundary when
needed; the pool forwards that reason without repeated fallback wrappers.
The context exposes neither generic renderer state storage nor asset loading.
Snapshot callbacks are released with
the draw, independently of reusable renderer preparation resources.

Only an admitted draw modifies its renderer scene. Parked
jobs continue root loading while another capture is active, and drawing is
resumed when the slot is free. At most one prepared draw is selected per pass,
so two jobs using one renderer cannot overwrite each other's scene. A ready
job retains renderer-specific validation data through submission and readback. Validation runs
when publishing the rendered texture and again when accepting readback pixels.

Material draws require the shared sphere and a ready material.
The camera fits the scaled sphere to 90% of the shorter output dimension using
the perspective silhouette, leaving a margin around the full outline.
Scene previews submit an ordinary view family once the preview assets are ready.
The selected mesh passes resolve their shader maps through the scene renderer.
On each draw, the image pass checks the published shader section and rebuilds
its cached pipeline when that section changes. The RHI tracks native pipeline
execution dependencies for recorded draws. Component PSOs that gate proxy
creation defer preparation before submission.
Cancellation retires outstanding work.

The sphere and StaticMesh use `RequestRenderDataAndResources()` for missing CPU
render data; thumbnail polling never calls the blocking mesh-load API.
StaticMesh draws wait for each assigned default material. Material previews use
the material assigned to the sphere. Both renderers wait for a current compiled
program and the textures used by active programs before configuring their preview component.
A failed dependency ends the draw with its diagnostic. Publication checks
geometry residency and package identity. A material edit during capture may
leave a thumbnail briefly out of date until the next refresh. Neither renderer
copies uniform inputs or compares material texture allocations after drawing.

The job retains successful root/dependency load handles through capture
validation. Destroying it cancels unfinished requests, releases renderer snapshots and PSO requests, then releases asset and
renderer references. Retry creates a new job. Removing the last `FAssetThumbnail`
referencer cancels UI-only queued work and immediately destroys its parked job or pending readback while retaining cached pixels. Another UI referencer or
explicit background interest keeps shared work alive.

EngineLoop owns the async-load pump. Standalone thumbnail hosts and tests must
also call `ProcessAsyncLoading`; polling a job or pool alone does not advance
package loading. The [async asset loading boundary](../../../Runtime/Assets/Packages/AssetPackages.md#runtime-lifetime)
still performs object construction, bulk validation and PostLoad on GameThread,
so this integration removes synchronous thumbnail load calls without promising
that those remaining stages cannot produce a long frame.

Registration handles retain a weak renderer identity and asset class. Reset only
removes that exact registered object, so an old handle cannot unregister a later
replacement. Withdrawal removes admission first, then notifies attached pools
to remove pending demand and retire draw jobs and upload futures.
There is no weak cancellation-ticket registry or per-request renderer identity.
A per-size refresh discards admitted work and requests one replacement through
the scheduler. Repeat requests keep the queued position. Cancellation removes
queued demand, deferred retries, and admitted work for the size. A retained
texture stays visible. If its replacement was cancelled, the next access
requests a fresh draw.
The manager owns no draw state, input or session. Cache work contains immutable
inputs; workers cannot retain renderer callbacks or destroy preview state.
Pools retire old demand before replacement and admit new work against the
renderer currently registered for the asset class.
Owners must finish executing game-thread
callbacks before withdrawal; registration removal is not a concurrent-callback
barrier. The renderer object itself is destroyed by a later GC pass. Reflection
providers retain mapped code under the module lifecycle contract while their
classes and managed objects can still execute destructors.

Each renderer lazily owns one native `FThumbnailPreviewScene`, released in
`BeginDestroy`. Its `FPreviewScene` keeps the preview World rooted. The World
owns the render scene and releases it during cleanup.
The thumbnail scene retains studio lighting and one lazily created actor.
Material and StaticMesh draw states reuse that actor and its StaticMeshComponent,
then clear the asset bindings after each submission attempt. They neither own nor destroy
the world or actor. Different renderer registrations have independent scenes.
There is no named fixture map or create/destroy fallback.

Each pool draw allocates a separate target. On render-thread success the job
exposes the target through its move-only `FAsyncObjectThumbnail`. The pool
validates the job and retains this texture for its asset and size. Later
draws cannot overwrite it. When pixels are requested, scene draws enqueue the copy in the view
family finish callback; image draws enqueue it after the image callback
succeeds. Jobs consume pixels independently of UI publication.
Scene destruction drains queued render commands.

`SubmitViewFamily` validates the projection before queuing work. The thumbnail
family uses the preview scene lighting and supplies no explicit cube-sky view
environment. The renderer's skydome material preparation for an explicit
environment is outside this path. Texture renderers call `SubmitImage` during
`Draw`. The command retains its input allocation and queues a requested readback after
the callback records a complete output. A failed draw publishes an error.
Polling checks the same submission until its pixels can be consumed. The pool
validates them before scheduling cache encoding.
Public views expose only `None`, `Pending`, `Ready` and `Failed`. Unsupported
assets use `None` and retain the ordinary asset icon. All accepted work without a
usable texture is `Pending`; `Ready` requires a usable GPU texture. Withdrawing
demand preserves ready textures. Scoped refresh retires obsolete work but retains
accepted pixels while a replacement is queued or rendering. The public view stays
Ready when that usable texture exists; publication swaps in the validated target or completed cache upload. Root/dependency removal or movement and conservative full invalidation
revoke old pixels immediately. Metadata-only FAssetData changes within the same
class update the description without cancelling generation or invalidating pixels.
The thumbnail manager forwards committed property edits on top-level assets to
attached pools. A tracked entry consumes the dirty notification on the next pool
tick. Interactive edits wait for commit. Base-material editor drafts reach the
source thumbnail when Apply publishes the working copy. A request whose asset
or dependency package has unsaved edits uses the in-memory rendering path and
publishes a display-only texture. It requests no readback and publishes no cache entry under the saved package fingerprint.
Repeated refresh notifications for one asset and size share its queued replacement until
admission captures the cache inputs. A change after admission retires that work
and schedules a fresh draw, even when the persistent key is unchanged. The pool
retries capacity-limited refresh requests on subsequent ticks. On global shader
map replacement the pool drops outstanding consumers and waits for publication
before drawing again. Renderer input validation also runs before accepting
completed pixels. A stale readback cannot reach PNG encoding.
Cache invalidation removes obsolete queued saves and runs on the serial store
worker before subsequent reads and writes for the replacement.
No request serial is exposed or propagated internally.
Each pool entry stores its public state and failure diagnostic. The pool builds
views directly from that entry; the queue owns no execution state or diagnostics.
GPU readback has its own private pending state and persistence runs independently.
Each resource entry owns its pending upload future. The render command owns the
promise, pixels and RHI resources and only fulfills that future; it never writes
back through a pool pointer, asset-path completion queue or request identifier.
Refresh, cancellation, clear and renderer withdrawal discard the pending consumer.
Later completion therefore only retires old resources. The pool polls futures
it still owns and publishes their texture references on the game thread.
Mona retains these references in draw packets. The asset pool and source image
cache require no immediate UI backend registration.
TextureCube and Texture2D supply image renderers that retain their built texture
allocation. The shared capture implementation
contains no concrete asset casts, readiness rules, framing rules, or feature diagnostics.

TextureCube samples its retained allocation into a linear HDR image using the
wide 100-degree perspective, then runs the standard display transform and FXAA.
Material thumbnails request a transparent clear.

Texture2D and TextureCube draws retain the successful allocation for validation.
Cube samples it directly. The engine frame pump advances texture ownership
independently of these checks.

## Pool Scheduling And Budgets

The editor calls `Tick` once after UI requests are submitted. A tick resets its
work budgets, drains completions, admits bounded work and evicts unused resources.
It then clears visibility and demotes queued priorities for the next batch of
requests; UI code does not pair pool begin/end calls. `AccessTexture` submits or
reprioritizes a request and returns its current public view. `Find` and reference
`GetView` are passive queries; lightweight references also offer `AccessTexture`.

The pool retains display resources in `FThumbnailInfo` entries and pending cache
reads separately as work plus pixel futures. A completed read selects the warm
upload path when it contains pixels; a miss starts a draw job. There is no
intermediate generation orchestrator or cross-layer load/render/capture protocol.
The pool can admit more reads while earlier I/O is pending. Canceling an asset
removes its pending future without waiting for background I/O.

Visible requests outrank prefetch, duplicate keys coalesce, and different
`FAssetThumbnail` instances for one identity share one entry and one admitted
job. Repeated equal asset data coalesces; changed asset data replaces and retires
the old work. Registry changes are consumed before fresh demand is accepted.
Queued work captures current package metadata at admission, so unrelated changes
do not discard demand whose dependencies have not yet been queried. Explicit
refresh retires the current work before the same asset can be admitted again. Each reference increments the entry's pin count. Releasing the final
reference makes the entry evictable without synchronously releasing an in-use
RHI resource or affecting a reference held by another panel. Explicit `Prefetch`
interest keeps background generation alive after the last UI reference is
released; global cancellation and renderer retirement still cancel that work.

Preview scenes are retained per used 3D renderer registration rather than limited
by a pool-wide scene count. Cache hits, parked loading and 2D image captures
create no scene. The default pool limits remain:

| Resource | Limit |
| --- | ---: |
| Queued jobs | 512 |
| Render captures per frame | 1 |
| Parked jobs and submitted draws per pool (admission limit) | 64 |
| Retained pool entries | 4096 |
| Resource poll interval | 4 frames |
| Resource wait timeout | 600 frames |
| Admission steps per frame | 8 |
| Game-thread scheduling allowance | 2 ms |
| Pending cache queries | 8 |
| CPU pixels | 64 MiB |
| GPU textures | 64 MiB |
| One encoded object | 16 MiB |
| Persistent objects | 256 MiB |

Queue entries exist only until admission or removal. Cache futures, parked jobs, submitted draws and upload futures represent actual pending work
in the pool; they do not mirror a queue state machine. GPU readback remains
internal to capture; encoding and saving are independent background tasks. Preparation and capture are independent.
Only unsubmitted jobs wait in the parked queue. Each successful draw uses a frame slot
and transfers its job to the submitted draws. A display-only job ends when the
pool processes its texture for publication. A cacheable job remains tracked
until its readback is consumed and validated for persistence. Refresh retires
the submitted job in either phase. The cache owns any subsequent PNG write.
Preparation capacity applies backpressure instead of failing queued assets.
The pool consumes multiple cache results and admits more work within the
per-frame step and elapsed-time limits. The time allowance is cooperative: an
individual asset callback, load finalization, or render submission is not
preempted. Current-frame visibility prioritizes queued requests and parked jobs eligible for preparation.
Timeout and failure are stable until identity changes or the caller explicitly
refreshes. Unreferenced inactive metadata entries use a
separate count-bounded LRU so failed or unsupported assets cannot grow the pool
without bound.

Captures requesting CPU pixels enqueue an RHI texture readback and remain `ReadbackPending`
until later polling publishes tightly packed pixels. `PollCapture` returns
`std::expected<std::optional<FByteBuffer>, std::string>`: an empty optional while
idle or pending, owned pixels once on completion, or a terminal error. After consumption, further polls of the same result return an empty optional. Neither submission nor
polling waits for GPU completion. Vulkan retains the mapped range with its GPU
submission ticket, invalidates host memory only after completion, and retires
the range on the RHI owner. Cancellation discards pixel publication but preserves
GPU retirement prerequisites. Unsupported backends and exhausted readback
capacity can prevent pixel delivery while the rendered texture remains available.
The Vulkan context admits at most eight pending requests and 64 MiB of pending
readback ranges.

The interactive pool serializes cache store operations. On a warm lookup a file I/O worker
opens the store and validates the index entry and path. An asynchronous range read
delivers encoded bytes and its completion event releases a CPU decode task.
Invalidation, atomic writes and explicit index flushes use the shared file I/O pool.
A failed decode completes its invalidation before publishing the miss.
PNG encoding runs independently on a worker, so encoding a
previous result cannot hold the cache I/O lane. Pending queries take priority
over queued writes; an already-running I/O operation is not preempted. Frames
only poll task completion. Up to eight cache queries are retained.
Up to eight queued/encoding saves are
retained in addition to an active write. Decoded-read reservations and retained
save buffers share the CPU pixel budget. The pool conservatively includes
unconsumed pixel futures when admitting reads or optional saves. When save
admission is exhausted, the optional cache save is skipped; display and capture remain available. Encoded
input is additionally bounded by the maximum object size. All generation uses
this asynchronous pipeline; tests drain its tasks explicitly when observing
persistent output. There is no separate synchronous or generated-pixel path.

The [object store](../../../../Engine/Source/Editor/DurinEd/Private/Thumbnail/ThumbnailObjectStore.cpp)
keeps one least-recently-used list and a hash lookup into its nodes. A hit
moves the node to the back. Replacing an object updates its byte count and
recency in place. Budget enforcement removes entries from the front until
both the byte and entry limits hold. An object larger than the entire budget
is rejected before writing.

Index schema 3 stores keys and sizes from oldest to newest. Saving walks the
list once and atomically replaces the snapshot. Loading reconstructs both
the lookup and the eviction order in that sequence. Earlier schemas start
cold. Files absent from the current index do not count toward its budget.

The caller schedules file work. The asset cache already owns a serial file
lane and flushes it when saves become idle. Source images use their existing
workers. The store starts no additional publisher. A successful read updates
recency in memory only. Sixteen mutations make a batch eligible for publication.
Explicit `Flush()` and close also publish pending recency changes.

One publisher serializes the list under the metadata mutex and releases it
before atomic file replacement. A concurrent mutation belongs to the next
snapshot. A failed write restores the dirty state. An explicit flush waits
for an active publisher before capturing outstanding changes. A crash can
lose changes since the last successful publication.

Object replacement and deletion reserve only the affected key. A read
completion must match the in-memory generation before promoting or discarding
an entry. A cancelled read counts as a miss. Budget eviction first detaches
entries from the index, then checks each key again before deleting its file.
Closing prevents late callbacks from changing the directory. These guarantees
cover one store instance. Separate live stores do not coordinate snapshots.

Freshly rendered textures are validated on the game thread before UI publication.
CPU pixels are independently validated when consumed for cache persistence. Cache failures do not change a display-ready request to failed.
Workers retain only cache state and immutable inputs; renderer draws and pool
state updates stay on the game thread. Cache write
success, failure, and skipped admission are reported separately in generation
statistics.

Pool statistics report loads, renders, readbacks, cache hits and writes,
failures, retries, evictions, resource timeouts and texture publication.

The process manager enables low-priority pre-generation for added or modified
supported assets from the Asset Registry change journal. Package metadata is
resolved during bounded admission, and work uses the ordinary cache and renderer
pipeline. Initial catalogs, full refreshes and journal rollover never trigger
whole-project generation. Explicitly injected pools do not pre-generate by default.
Every pool observes catalog changes for invalidation, reusing dependency
package paths captured from admitted work. It refreshes affected roots and
dependents, including retained textures with no current UI references. Missing
journal coverage triggers conservative full invalidation. Browser panels retain
no separate dependency closure.

## Content Browser And Ordinary Files

MainFrame advances the shared asset pool once around workspace drawing, even
when Content Browser is closed. Individual consumers do not advance that pool.
DurinEd asset picker searches return catalog paths without scheduling
thumbnail work. The view owns any thumbnail requests for those paths.

The Content Browser retains `FAssetThumbnail` references by row in the visible
and bounded prefetch range. The grid updates that window after layout. Rows
leaving the window release their references, and retained rows renew shared
pool priority without another provider lookup. Navigation and panel close
release the window. Cards consume preview views without choosing a renderer.

Ordinary PNG/JPEG/BMP/TGA files are not assets. Their physical-path decode,
disk reuse, upload, and view remain in the Content Browser-private
`FSourceImageThumbnailCache`. Physical file identity never enters the manager,
asset pool, or asset DDC key. Texture2D assets use built GPU allocations in
`DTextureThumbnailRenderer`; source art and external source hints are never used.

Pending and failed assets retain the asset icon. Rendered asset thumbnails preserve texture alpha and draw directly.
Source images preserve alpha through decoding, caching and display.
Unsupported exact classes create no pool
job and remain icon-only.

## Persistence, Corruption, And Shutdown

A save captures existing package images. It never asks a renderer to
prepare, flushes a frame for a thumbnail or waits for pixels. Catalog
publication feeds the ordinary pool on subsequent ticks. Visible demand
can regenerate a missing preview after journal rollover or cache eviction.
Only the shared pool and pools configured with a cache root request optional
readback for clean cacheable assets. Display can finish before encoding.
A full cache queue may skip a write. Generation leaves package bytes and
Dirty state alone.

For a clean ordinary request the package image takes priority over the
derived store. The v19 table has no provenance or revision for a particular
image. Preserve legacy embedded images like custom images. Older generated
images embedded by earlier editors may therefore remain stale. New generated
images never enter the package map.

Warm requests load compatible PNG objects and upload them without loading the
authored asset or creating a preview scene. Decode admission is bounded by the
fixed requested output before allocation, and decoded dimensions must match
that output exactly. Missing, incompatible, oversized, truncated, corrupt, or
decode-invalid objects are safe misses. Removal first proves the resolved path
remains beneath the cache root; regeneration then uses mounted authored
content. An invalid warm object is invalidated on the worker and returned as cold
work for the same request, never retried every frame. Warm completions revalidate
request identity and renderer generation before upload.

MainFrame shutdown order is:

1. stop Content Browser request admission;
2. release panel `FAssetThumbnail` references;
3. unregister feature renderers in reverse composition order;
4. clear and destroy the manager-owned pool;
5. destroy the manager and unload feature/rendering modules.

All completion, cancellation, retirement, refresh, pool destruction, and
shutdown paths converge on idempotent preview reset and owning-thread RHI
release. Pool destruction drains encoding and cache I/O, including index publication,
before module unload;
normal cancellation and refresh never wait for cache tasks. Cancellation
withdraws demand and discards result consumers; submitted GPU work still retires
safely, and cache reads may finish without publishing into a replacement request.
Valid pixels accepted before retirement may finish encoding and persistence.
UI visibility does not determine cache validity; snapshot validation and the
immutable cache key prevent invalid data from being accepted or reused.

## Related Documentation

- [Content Browser](ContentBrowser.md)
- [Asset Packages](../../../Runtime/Assets/Packages/AssetPackages.md)
- [Core Task System](../../../Runtime/Core/TaskSystem.md)
- [Modular Features And Module Retirement](../../../Runtime/Core/ModularFeaturesAndModuleRetirement.md)

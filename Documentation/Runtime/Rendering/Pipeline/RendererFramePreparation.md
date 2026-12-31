# Renderer Frame Preparation and Render Graph Execution

Summary: Define submission ownership, CPU preparation, resource resolution, graph execution and transactional output.
Modules: Engine, Renderer, RenderCore, RHI
Last reviewed: 2026-12-31

## Ownership Boundary

The ownership contract covers current scene identity, ordered resource
publication, valid borrows through recording, deterministic pass membership
and transactional output. The packet layouts, snapshots, intermediate
indices and join locations below describe the current implementation.
They are private details. No caller may require a particular preparation
pipeline. Concurrent reads require published immutable data and protection
against mutation and retirement for the full read interval.

`FRendererModule` owns the material PSO request manager and the shared
`FRendererResources` containing feature renderers, persistent view state and
the allocator. Visibility is evaluated per view.
The scene owns cached draw commands. Each family submission shares scene
textures across its views. Queued submissions acquire the output on the render thread. Synchronous callers supply their output directly to `RenderViewFamily_RenderThread`. Both paths invoke the family renderer.
`BeginInitViews` validates the layout and calls
`FScene::Update(SharedResources)` before visibility
and shadow preparation. After material, scene uniform and proxy updates,
the scene captures dirty static batches and launches its own cache task.
The task builds private ranges in parallel and publishes command slots
and relevance indices in capture order. The scene retains the completion
handle and returns it to readers. With scheduling disabled the same body
runs inline.

Family lights, visibility and view collection may overlap this task.
Direct draws service sky lighting before family scene publication. A sky
capture can publish scene changes itself and must finish before workers
borrow the packed arrays. World ticks already service sky lighting.
After scene update, `BeginInitViews` acquires view states and owns
`FVisibilityTaskData` for the family. The render thread snapshots
[completed feedback](../Scene/PersistentViewState.md#main-view-occlusion-history)
before launching light visibility and parallel frustum ranges. Before consuming
frustum results it finishes light visibility, sorts the family lights and
launches shadow gathering for all views. Caster selection depends on scene
publication and the light projection. It can overlap receiver relevance.
`ProcessRenderThreadTasks` finishes each view's relevance work. Frustum
workers project bounds and choose LODs. `ComputeRelevance` reads scene
command slots after publication. It places visible cached commands in
range-local pass lists. Primitives recovered from
provisional culling use the same selection logic. An unavailable eligible
slot stays pending until publication supplies it.
`FViewInfo` owns the visibility result and receiver mesh passes directly.
Visibility and shadow launch read instance range policy from the family.
`Finish` releases the visibility packets after collection has transferred
the inputs to view-owned work. A failed submission also drains outstanding
readers on scope exit. One event covers reduction and the outstanding
command selection continuations for the view.

Normal collection waits at the view boundary. Individual range waits are
reserved for cleanup after an incomplete launch. Small single views defer inline classification until
`ProcessRenderThreadTasks`, after shadow launch. With no scheduler the same range bodies run synchronously.
[Shadow gathering](../Features/DirectionalShadows.md) traverses packed
primitives once per view across all fitted lights and cascades. After
receiver collection, `EndInitViews` dispatches receiver pass setup for all
views before joining each shadow gather at its first cascade. Render-thread
callbacks run during packet handoff. Initialization retains gather handles
across both calls and drains unfinished readers on preparation failure.
The family constructs its RDG builder only after initialization succeeds.

The family retains the sky lighting generation and reflection captures.
After dynamic providers finish and GPUScene queues its uploads, each view
prepares its lighting uniform and shadow targets before instance setup.
The family scene uniform supplies GBuffer, shadow depth, forward shading,
water and translucency. Each pass receives the shader bindings and mesh
commands it consumes. The view keeps graph outputs that cross authoring
phases, including the light grid, GBuffer, scene color and AO texture.

Visibility may read immutable LOD ranges
during collection. Relevance readers need the completed task before using
pass exclusions, command masks or offsets into primitive command storage.
A dependent setup task may call `FScene::SelectStaticCommand` after its cache
task prerequisite completes. Selection never waits. Synchronous render-thread
readers use `WaitForCacheMeshDrawCommandsTask` before accessing pending results.
A later scene update, invalidation or release also orders conflicting access
after the same task. Resource-free updates publish scene and
GPUScene CPU changes while leaving dirty commands queued for a resource-bearing
update.
Each receiver starts command ordering as soon as its pass inputs exist.
`EndInitViews` consumes caster packets and starts each cascade's ordering.
Only dynamic payloads reserve new ranges. GPUScene records dirty attributes
after the last writer. Each mesh pass schedules instance setup after upload
with its own ordering task as a prerequisite. The renderer enumerates
receiver and cascade entries explicitly. It chooses the primary pass
and view and moves the constructed context into the pass. Construction
updates the view counters synchronously. Setup workers read immutable
scene bindings and write their own context. Only generated work registers for cross-view
batching. The renderer seals receiver and shadow batches
separately. Consumption calls `BuildRenderingCommands` on the mesh pass
with the actual raster parameters. Setup never borrows an output address. Each scheduled
pass exclusively owns a [submission context](../Scene/GPUScene.md#instance-culling-contexts)
through recording. The context selects ordered or generated instance IDs
and resolves direct or indirect arguments for each final draw. RDG owns
packing inputs and the dispatch result. Pending visibility queries retain
a copy of the expected arguments after the last CPU reader finishes.
The renderer stages each reserved view's cloud camera and executes one family
graph. After recording, `FinishViews` resolves the family
result and publishes requested observations. Queued submissions deliver the
result to the output callback. Synchronous draws return it to the caller.
Each `FViewInfo` inherits `FSceneView` and holds the reserved state pointer,
cloud reconstruction inputs, observations and graph outputs. Destroying
the family renderer releases reservations, including on setup failure.
Synchronous rendering and split-screen clients add their
views with `FSceneViewInitOptions`. The options carry camera transforms and drawing settings along with the
destination family, view-state identity and assigned rectangle in shared-target
pixels. Capture cameras that supply an independent world-to-clip transform set
`ViewProjectionMatrixOverride` explicitly.
`BeginInitViews` resolves an all-zero singleton rectangle against the acquired target,
validates the entire layout and derives the centered, aspect-fitted `ViewRect`.
The family checks the scene feature level and rendering route once. Each
view checks wireframe support before dispatch. Visibility retains the HZB
bounds batch until the base pass produces usable depth and draw commands.
Only then does the view state's tester acquire a feedback slot. Statistics
observe history hits independently of submission.
BasePass, lighting, overlays and scene-texture inputs use
`ViewRect`. Family clear and final display mapping cover `UnconstrainedViewRect`
so each view retains its own clear color in the bars. Final color sampling
is clamped to the same assigned region.
Features receive only the inputs they consume.

Rendering uses immutable scene inputs for the duration of their reads.
Resolve material time once per fitted view. Keep the scene address paired
with its draw through sorting, including translucent depth ordering.

[Load preparation](LoadPreparation.md#activation-and-uncovered-work) shares
resource identity and readiness with rendering. Test warmup submits a real
draw with disposable view state. Pending resources remain retryable and
terminal errors propagate to the responsible caller.

The current geometry implementation uses three boundaries.

1. Each receiver range selects the requested and available static LOD.
   A cache hit needs no prepared draw, section capture, material group or
   dynamic build. Dynamic providers and uncached variants enter the build
   list in packed order. Each shadow packet uses its own fitted projection.
   Cubemap faces and hit proxies use the same frustum and relevance tasks.
   Each face filters sky meshes and selects the Sky pass. A cold pick
   requests scene publication before relevance. Cached and
   dynamic draws resolve their request ID from the visible source after setup.
   Unit-w orthographic views project AABB centers and half-extents. When
   rounding could change the near-plane status or the float used for LOD
   selection, they use the same eight-corner calculation as perspective views.
   View-dependent raster variants and unsupported cache paths build frame
   commands from selected meshes. Cascades borrow ShadowDepth commands
   independently and supply their own scene addresses and raster bias.
2. A proxy deriving from `FParallelMeshBatchProvider` supplies immutable
   LODs, instance data and a reentrant collector. Workers gather batches in
   private collectors. `FinishGatherDynamicMeshElements` calls other providers on
   the render thread. Standard ISM and Spline use published sections. ISM
   selects signed cached commands or requests individual rows. Spline
   selects cached commands with the current deformation uniform.
   Published geometry records carry checked stream facts. Material discovery,
   fallback, uniform updates and mutable caches remain on the render thread.
3. `BuildMeshPasses` appends cached references and reserves GPUScene rows
   from the collected batch count. In one walk over the build requests it
   writes dynamic rows, checks factory and material relevance, selects
   fallback and resolves uniform ranges. It releases the request array
   before dispatch. Each pass takes its inputs and calls `AddMeshBatch`
   to build commands from the original elements.
   It finalizes only successful commands. Water depth and shading may succeed
   independently. A missing required capture or picking resource fails that
   output. Passes retain dynamic batches and uniform ranges through recording.

LOD threshold equality selects higher detail. Invalid inputs request LOD zero.
Availability searches lower detail before higher detail. Published
`FMeshGeometryRecord` values retain checked draw and index ranges. Inline
geometry follows the same [admission rules](../Scene/StaticMeshBatchPublication.md)
during collection. Within each batch, opaque or masked elements share a
pipeline ID across different instance counts and indexing modes.
Translucent elements keep their own sort centers. Command construction
visits each selected element once. Spline
parameter updates keep the binding and commands when the effective raster
state is stable. A raster transition invalidates commands. A new uniform
requires publication. Material changes can also alter caster eligibility.

Visibility and relevance must agree for inline and parallel collection.
A view starts with no results from earlier submissions, even for an empty
scene. Missing or rejected occlusion feedback keeps frustum survivors
visible. Restore any provisionally rejected candidates before submission
without repeating dynamic callbacks. A failed collection must not publish
partial visibility.

Receivers, sky faces and picking views use the proxy's `GetViewRelevance`
and require draw and main-pass participation. Caster visibility depends on
the shadow projection and shadow participation, independently of receiver
visibility. Static and dynamic work can both contribute to a view and
share the selected LOD when a static list is available. Preserve packed
order for build requests and render-thread callbacks. Only providers
supporting parallel collection may gather on workers. Finish static
publication before consuming cached commands and keep borrowed inputs
valid until their last reader completes.

The receiver merges cached pass lists in range order. An empty build list
skips frame-local command building. Pass setup generates dynamic and uncached
commands, combines them with cached commands, partitions base-pass buckets and orders translucent
commands by view depth or distance with stable ties. Auxiliary and HitProxy
calls retain independent view policies. GPUScene upload can overlap generation
and ordering. Instance setup depends on both.

Each cascade uses its own projection and bias. Local lighting must account
for both cached and dynamic lit draws. Keep gathered batches and uncached
geometry alive until setup finishes, including passes that never record.
Statistics must not force setup to finish early.
Picking IDs belong to the request. Sky capture shares the publication dependency
across all six faces. Each face must execute and complete its draws. Clearing an
empty face succeeds. Capture also requires successful GPUScene graph registration.

### Required recording and invalidation contracts

- Frame-local selections expire with their submission. Order scene mutation
  and source release after the last conflicting reader, including abort.
  Holding a snapshot does not authorize stale submissions.
- Keep material, geometry, pipeline resources and borrowed commands alive
  through recording. Each destination pass owns one local mesh pipeline set.
  Resolve local slots against that set and persistent slots against the
  shared table. A recording cache crossing passes must include the local
  set in its bind decision. Recording performs no pipeline-cache search, minimal-state interning,
  shader/reflection work, material traversal or deformation allocation inside a pass.
- Once per view family, before collecting any receiver or shadow view, the
  scene drains newly registered and dirty ordinary static meshes. It traverses each primitive's submitted
  static batches, including those of hidden primitives, and caches solid
  commands for enabled passes registered with `EMeshPassFlags::CachedMeshCommands`.
  Renderer registers each factory, its flags and its PSO collector index at
  module startup in a fixed table keyed by shading path and mesh pass.
  Readers access the table without locks. All users must stop before module
  removal clears the entries. Desktop Forward and Hybrid use the Deferred
  shading path at all supported feature levels. Cache workers iterate the
  pass slots and check the flags before creating a processor. Empty slots,
  including HitProxy in Game, have no flags and are skipped.
  The render thread resolves materials, retains uniform ranges and captures
  primitive raster state. Each range (one primitive in Editor, up to 12 in
  Game) reads the published batches and writes its own primitives' relevance
  records. Enabled pass processors visit the cacheable indices and build
  private commands. Each published
  mesh has at most one command per pass. Scene depth and GBuffer layout are fixed.
  Each worker acquires one persistent pipeline ID per source and computes
  a hash for commands eligible for bucket sharing. The cache task joins
  the workers and publishes in range order. Scene mutation waits for that
  task before replacing its inputs.
  Geometry release and LOD readiness changes retire the affected slots.
  Each range selects all stages from one published
  [material map](../Materials/MaterialShaderStages.md#logical-bindings-and-runtime-projection).
  A lookup cannot enqueue work or subscribe a proxy to stage completion.
  Material publication invalidates dependent static draw lists through the
  normal material update path. Mesh pipelines retain the resource and stage
  indices for lazy device creation. The command builder packs factory
  parameters from retained inputs without a command list. Static, dynamic
  and hit-proxy draws use the same binding call.
  Changing forward, hybrid or hit-proxy support marks each scene for a full
  static command update. The next update rebuilds all enabled raster passes
  for each affected primitive. A view changing routes or a picking request
  changing IDs does not change this configuration.
- A view selects scene commands during relevance after deciding its LOD
  and pass. `SelectStaticCommand` reads the current source by mesh index and
  pass. An eligible pass borrows the published command or contributes no draw.
  The same [pass processor](../Scene/GPUScene.md) builds receiver, shadow,
  capture and picking commands from dynamic batches and uncached static
  elements. Resource resolution runs on the render thread before pass setup.
  Water snapshot preparation can use the pending draw bound. Water graph
  construction resolves depth and shading instance IDs before creating
  textures. Either nonempty list keeps the full snapshot, coverage clear
  and shading chain. Two empty lists skip the chain. Sky capture
  publishes pending scene commands even when it precedes the main view.
  Scene publication dependencies and graph recording protect borrowed inputs.
  Selection never queues a static update. Registration, changes to batches
  or material resources, and renderer invalidation drive persistent updates.
  A view can request a variant the scene will never publish. Retrying the
  same primitive on every such draw would repeat work indefinitely.
  View uniforms, lighting, instance IDs and cascade bias remain submission
  inputs. Providers that supply batches only during view collection build
  frame-local commands.
  View preparation never inserts those batches into the scene draw cache.
- The scene drains deferred material updates before adding static meshes.
  Receiver collection and post processing can discover new proxies.
  A second drain publishes them before receiver pass setup. When a later
  shadow callback introduces a material, `BuildMeshPasses` checks the
  selected shader map and services stale uniforms on demand before capture.
  The pass set retains the published uniform and
  scene-specific collection ranges once for all passes. Static command
  construction and draw binding only read those resources.
- Persistent material and Collection uniforms update in command order.
  View/pass values have frame owners. In-place updates can preserve command
  identity. Structural material publication retires affected source slots
  even when the replacement has the same layout. Layout, shader or buffer
  replacement also invalidates affected slots.
- Primitive removal/rebinding invalidates its own cached locations. Static
  mesh indices may be reused. Resolve them again after each scene update.
  Structural material publication invalidates scenes using that proxy. Texture
  target changes use the source uniform/resource table and preserve commands.
- Shader bindings, vertex/index state and bias are cached within an uninterrupted
  recording span. Pipeline changes, pass boundaries and foreign state changes reset
  the relevant cache. Source arguments and binding arrays stay immutable.
- Recorded RHI payloads retain resources through replay; backend retirement retains
  native allocations through GPU completion independently of scene cache lifetime.

GPUScene owns Primitive and Instance attributes. Dirty uploads precede mesh
binding resolution on the same ordered command stream. Every drawing graph
declares its exact reads. Pass-owned visible lists, CPU/GPU compaction,
pass-local instance ranges and optional statistics follow
[GPUScene](../Scene/GPUScene.md#cpu-dynamic-instancing).
Dynamic batches can supply independent transforms and custom data through
the same scene-data layout. Spline proxies share one deformation buffer across
LODs. Deferred recording retains the RHI buffer directly. Same-layout
uploads copy their bytes onto the ordered RHI command stream. A later
upload cannot change a captured binding's resource identity.

### Mesh pass submission

The family selects Forward or GBuffer once for receiver submission. Renderer
`AddMeshPass` builds instance culling commands once and returns a setup error
or a registered RDG handle. Water builds depth and shading commands
before the snapshot chain and registers them with `AddPreparedMeshPass`. Sky uses separate direct IDs.
Direct uploads join the pass before reading ID counts. Generated-ID
batches carry the final task into `MergeBatches` at buffer resolution.
The parent recorder reads compacted counts and bucket boundaries only
after setup has completed.

`DURIN_MESH_DRAW_RECORDING` controls the estimated list count. The default
`auto` budgets 64 draws per list, `parallel` requests one per draw, and
`serial` requests one list. Worker count and an eight-list cap limit splitting.
After setup, Renderer partitions the surviving commands in order. Empty passes
still execute attachment actions. Forward preserves opaque, masked and
translucent order and keeps sorted translucency in a single range. HybridSky
sets both viewport depth limits to far depth. Each shadow cascade has its own
rectangle in the atlas. The first clears depth and subsequent cascades load it.

RDG owns [child lists](../RHI/RHICommandExecution.md#command-list-roles).
Each range restores viewport, scissor and draw state. The mesh pass tracks
empty, complete and incomplete recording. The HZB tester discards results
from [incomplete GBuffer depth](GBuffer.md#diagnostics-and-qualification).
The family joins remaining receiver and cascade tasks after recording or
on preparation failure. This includes passes skipped by the draw graph.
Duplicate instance setup or a mismatched culling context violates the
mesh pass setup contract.

HitProxy prepares overlay geometry and mesh inputs before creating its graph.
It joins setup after execution and reads pixels only from a completed pick.
Its request owns the
per-command bindings and applies IDs in finalized command order with instance merging disabled. A separate
overlay pass loads scene IDs and depth, draws world then foreground geometry
in stable priority order and reports failures before readback. Editor grid,
gizmo and simple elements retain prepared resources for ordered recording
together on one command list. Workers do not publish global telemetry.
After recording, `FinishViews` builds primary view statistics on the render thread.

PSO collection and draw preparation share the vertex factory type and
[material shader selection](../Materials/MaterialShaderStages.md). The binding
supplies the declaration and draw resources. Material bindings and uniform ownership follow
[Material System](../Materials/MaterialSystem.md) and
[source-owned resources](RenderResourceLifecycle.md#source-owned-draw-resources).

## Resource Lifetime Classes

| Class | Owner | Rule |
| --- | --- | --- |
| External | Caller/asset/shared owner and graph | Register counted physical resources with exact entrance/final access. |
| Persistent | Feature, service or view state | Ordered generation invalidation/release; committed history is outside the transient pool. |
| Frame-transient | `FRendererRDGAllocator` | Cover all recorded uses and handoffs, then return or extract the resource. |

The render thread owns pool lookup, insertion, compaction and eviction.
The pool holds one strong reference per entry. A recording scope holds one
additional reference per distinct retained entry and can release it on a worker
without accessing the allocator. Clearing the pool drops only its references.
Only the render thread acquires entries, so a pool-only reference count means
the entry is idle. RHI handles held by recorded commands do not count as pool
owners. Queue ordering and barriers still govern [physical reuse](RenderGraphExecution.md#allocation-and-retirement).

The pool keys textures and buffers by compatible descriptor. Disjoint ordered uses
can borrow the same physical object. Overlapping ordinary uses require distinct
objects. Native aliases use separate objects and share one physical allocation.
The allocator evicts the oldest idle entries across both pools before a miss,
protects active borrows, and warns if retained
usage exceeds the 640 MiB target. Eviction drops pool references without
waiting for the RHI thread. Final releases enter the RHI deferred deletion
queue, normally drained at frame end. Live allocation bytes may temporarily
exceed retained pool bytes. Extractions transfer counted ownership out of the
pool. Physical allocation IDs remain stable across reuse.

RDG owns lifetime analysis and synchronization. Renderer receives the ordered
intervals together, selects native alias slots and assigns ordinary objects
to the remaining requests, including declined slots. Aliased storage counts
once. A recording scope keeps borrowed entries out of nested graphs while
allowing ordered reuse inside the current graph.
Missing backing terminates execution at acquisition. Transient
release precedes coordinator shutdown; generation invalidation reconstructs demanded
resources. See [resource recovery](RendererResourceRecovery.md).

## Render Graph Frame Schedule

The family, HitProxy and sky capture validate inputs before opening their
draw graphs. Each owner executes its graph exactly once, including when
later setup fails. GPUScene queues attribute uploads in that same graph.
The family prepares post-processing for every eligible view before adding
external output writes. A setup error leaves valid queued work executable
and suppresses publication of the failed result. Picking and sky capture
use private targets and discard incomplete results.

1. Validate output, fit the view, snapshot qualification policy and prepare logical inputs.
2. Resolve resources for each receiver and shadow cascade independently. An unready
   section withholds its mesh batch. Other batches on the same primitive remain eligible.
3. Publish immutable feature routes; begin temporal candidates only after readiness.
4. Author shadow/GBuffer, optional visibility and lighting dependencies, opaque/base
   color, cloud reconstruction/composition, stable sorted translucency, postprocess
   and optional editor assistance.
5. Compile/cull, allocate exact retained resources, and record declared dependencies.
   On the Forward route, sky draws first when present. The first pass clears
   color and depth or loads shared family attachments. Later passes load both.
   Hybrid bootstrap loads GBuffer depth. Production samples depth and loads
   color. Retained geometry and translucency load attachments.
6. Restore viewport/scissor and finish imported output in Present (window) or shader
   read access (offscreen). Inspect completion only after successful Execute and
   publish statistics only on complete view success.

The fitted view caches its main culling policy. Light visibility follows
render mode, frustum and channels. Lit views or explicit shadow diagnostics
prepare directional shadows. Buffer selection adds no light requirements.
Contact shadows use the view's route preference. Each view snapshots the private
qualification policy at collection. Algorithm comparisons live
in `FRendererComparisonSettings`. `FRendererFaultInjection` controls pending
resources, rejected draws and simulated failures. Resource pools and callbacks
use the snapshot. Test captures can warm up with a separate stateless draw.
Resource ownership and readiness are defined by
[Load Preparation](LoadPreparation.md#scene-resource-readiness).

## Typed Results and Failure Policy

Each producer returns typed graph-owned completion handles. One writer, declared
readers and dependency lifetime belong to RenderCore. Values carry logical outcomes,
not physical texture/buffer bindings. Callbacks resolve only declared resource groups
and cannot discover the whole frame context, query undeclared fallback resources or
switch the preselected feature route. See [typed parameters](RenderGraph.md#typed-pass-parameters).

Unrequested optional features declare no pass, value or target. Consumers read only
present handles and interpret absence as NotRequested. Requested features preserve
failure reporting; a disabled requested cloud route retains its diagnostic producer.
GBuffer colors cross boundaries as one set. Optional reconstruction pairs
must be complete. Persistent physical aliases resolve through their declared member.

| Boundary | Failure policy |
| --- | --- |
| Preparation/readiness | Optional features choose fallbacks when building their passes. GPU culling can use direct draws. Required water or post-process setup failure stops output construction. The graph still executes. |
| Authored pass | Recording failure is fatal; readiness fallback does not hide execution errors. GBuffer geometry presence comes from execution outcome, never statistics. |
| Hybrid chain | Bootstrap → production → retained geometry → Scene Color preserve predecessor failure before raster work. |
| Final output | Postprocess preserves exact upstream error; editor assistance reads the same completion. No partial statistics publication. |
| Graph execution | Invalid graphs and allocation or recording failures are fatal. CPU result values become readable when recording completes. |
| Feature history | Successful feature history publication is independent of later final-output failure; abort only unfinished candidates. |

Environment selection completes before registration: either a complete candidate
set/sampler or the complete cube/cube/black fallback receives the declared identities.
Sky mesh selection is frozen before recording. For deferred views, cloud
code reads the active scene proxy, resolves density and weather textures,
selects white for missing weather and prepares the shadow and spatial routes.
Lighting keeps `FVolumetricCloudView` local to graph construction and imports
the textures once for both routes. Missing density leaves scene color unchanged.
The view state owns temporal history even when statistics are disabled.

Water prepares its snapshot after confirming draw commands and reads sky
bindings from the base pass uniform. Post processing prepares its draws
for the output rectangle. The editor overlay captures its prepared draw
by value for deferred recording. A pending cloud camera becomes current
when the cloud pass publishes its result. Ending a submission discards
any unfinished candidate.

RDG owns inter-pass declarations and transition planning; RHI/backends validate and
commit physical execution state. Features preserve attachment load/store and
imported boundary access without competing manual transitions.

## Telemetry and Observation

When requested, `FinishViews` reads the successful primary view's visibility, mesh and
shadow results from their owners. Cloud passes populate the cloud statistics
directly. Contact shadow passes record the executed route.
RDG can reuse physical allocations for
transient light grids, so grid capacity alone does not measure device memory growth.

Plugins use [scene view extensions](SceneViewExtensions.md) for family and view passes.
Tests register [texture observations](RenderGraphDiagnostics.md#pass-output-observation)
in `PreRenderView_RenderThread`. Shadow cascades produce one depth layer per write.
Raw and filtered visibility share one texture. Queued passes own their execution
data. Subscribing does not enable a feature or change lighting demand.

## Render Graph Integration Boundary

Rendering units own their pass identity, metadata, authoring, callbacks and recording.
The scene renderer wires narrow typed outputs; features receive only the services,
immutable decisions and upstream capabilities they need. Routes are selected before
parameter publication. Pass authors declare observable effects and compute eligibility. RDG owns
retention, queue selection and transient storage decisions.

## Scene Graph Capture

Captures report retained passes, declared resources, logical dependencies
and CPU timing.
In Rendering Diagnostics, use **Capture next frame** and open **Render Graph**
to inspect individual passes. See [graph diagnostics](RenderGraphDiagnostics.md#render-graph-diagnostics).

Set `FSceneViewFamily::bCaptureGraph` on the submission to inspect.
After graph execution, `FSceneViewFamilyResult::GraphCapture` owns the read-only
snapshot and can outlive the graph builder. The snapshot covers the family
draw graph including GPUScene attribute uploads.
Other submissions leave capture
disabled by default. See [viewport statistics](ViewportRendering.md#viewport-rendering-statistics).

## Related Documentation

- [Render Graph](RenderGraph.md)
- [Scene representation](../Scene/SceneRepresentation.md) and [GPUScene](../Scene/GPUScene.md)
- [Persistent view state](../Scene/PersistentViewState.md)
- [Viewport rendering](ViewportRendering.md)
- [Resource lifecycle](RenderResourceLifecycle.md) and [recovery](RendererResourceRecovery.md)
- [RHI transitions](../RHI/RHIResourceTransitions.md)
- [GBuffer](GBuffer.md) and [cloud spatial rendering](../Features/VolumetricCloudSpatialRendering.md)

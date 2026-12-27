# Renderer Frame Preparation and Render Graph Execution

Summary: Define submission ownership, CPU preparation, resource resolution, graph execution and transactional output.
Modules: Engine, Renderer, RenderCore, RHI
Last reviewed: 2026-12-26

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
the allocator. Each `FViewInfo` owns its visibility result.
`FScene` owns its persistent command storage through `GetCachedMeshDrawCommands`.
A view-family submission creates one `FSceneRenderer`. It owns a fixed collection
of `FViewInfo` records and the family scene color,
depth, GBuffer and output handles. Queued submissions acquire the output on the render thread. Synchronous callers supply their output directly to `RenderViewFamily_RenderThread`. Both paths invoke the family renderer.
`BeginInitViews` validates the layout and passes the existing family graph and
shared resources to `FScene::UpdateAllPrimitiveSceneInfos` before visibility
and shadow preparation. This overload requires a graph in Building state and
captures dirty static batches after material, scene uniform and proxy updates.
The scene cache schedules one [setup task](RenderGraph.md#cpu-setup-tasks)
for nonempty work. The task builds private ranges in parallel and publishes
them in capture order before it completes. The graph owns the task through
abandonment. With scheduling disabled the same body runs inline.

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
callbacks run during packet handoff. Early exits drain outstanding readers.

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
Only dynamic payloads reserve new ranges. Family upload freezes these ranges
after the last writer. Each mesh pass schedules instance setup after upload
with its own ordering task as a prerequisite. The renderer enumerates
receiver and cascade entries explicitly. It chooses the primary pass
and view and moves the constructed context into the pass. Construction
updates the view counters synchronously. Setup workers borrow neither
the manager nor those counters. Only generated work registers for cross-view
batching. The renderer seals receiver and shadow batches
separately. Consumption calls `BuildRenderingCommands` on the mesh pass
with the actual raster parameters. Setup never borrows an output address. Each scheduled
pass exclusively owns a [submission context](../Scene/GPUScene.md#instance-culling-contexts)
through recording. The context selects ordered or generated instance IDs
and resolves direct or indirect arguments for each final draw. RDG owns
packing inputs and the dispatch result. Pending visibility queries retain
a copy of the expected arguments after the last CPU reader finishes.
The renderer begins temporal transactions and authors one graph
across those same views and executes it once. After execution, `FinishViews`
reads each completion and collects per-view statistics. Queued submissions deliver the family result to the output callback. Synchronous draws return it to the caller. Each `FViewInfo` inherits `FSceneView`
and owns its resources, temporal transaction, observations and graph outputs.
Synchronous rendering and split-screen clients add their
views with `FSceneViewInitOptions`. The options carry camera transforms and drawing settings along with the
destination family, view-state identity and assigned rectangle in shared-target
pixels. Capture cameras that supply an independent world-to-clip transform set
`ViewProjectionMatrixOverride` explicitly.
`BeginInitViews` resolves an all-zero singleton rectangle against the acquired target,
validates the entire layout and derives the centered, aspect-fitted `ViewRect`.
Each view collects the scene and resolves the resources selected for the draw.
BasePass, lighting, overlays and scene-texture inputs use
`ViewRect`. Family clear and final display mapping cover `UnconstrainedViewRect`
so each view retains its own clear color in the bars. Final color sampling
is clamped to the same assigned region.
Features receive only the inputs they consume.

`FSceneRenderPlan` owns immutable environment, lighting,
shadow projections and cloud inputs. It contains no
game-thread objects, execution resources or telemetry. Material time is
resolved once in the fitted view. Cascades write directly into resolved passes.
Each receiver and cascade owns a `FMeshDrawCommandPassSet`. A successful
processor invocation publishes a command directly to its pass. Pass setup
orders receiver commands by pass category, state bucket or translucent
depth. Each command carries its scene address through sorting.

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
   schedules scene publication in its graph before relevance. Cached and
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

In non-shipping builds, set `DURIN_MESH_WORK_COUNTS=1` before startup
to log command selection and binding work at the end of InitViews. Counts
accumulate between reports. `uncached_static_meshes` counts published mesh
indices sent to pass processors. Dynamic providers are separate.
`hits` counts borrowed pass commands, including shadow cascades. The frozen
shadow and cooked water fixtures check that warm hits need zero uncached
meshes, frame material checks, pipelines, shader selections, bindings and builds.
Disable the probe for timing comparisons.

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

Visibility ranges overwrite disjoint 64-bit words of the view's
`FrustumVisibilityMap` and publish local counts. Set bits identify packed
scene indices before occlusion. A continuation depends on all ranges of
one view and reduces their counts in range order. At consumption the render
thread retries incomplete ranges inline and aborts collection if retry fails.
Each range writes its own words of `PrimitiveVisibilityMap` and
`PrimitiveDefinitelyUnoccludedMap` while retaining the frustum mask.
Reduction merges the next GPU tests in packed order. If the batch is
rejected, finalization restores visibility in ranges with provisional
rejections. The difference between frustum and visibility masks identifies
the missing relevance. Only ranges that mix restored and existing requests
need to reorder those requests. Existing dynamic callbacks never run twice.
With occlusion disabled, all survivors are definitely unoccluded. With
history enabled, only visible results with valid projected bounds set
definite bits. Missing feedback keeps candidates visible without that bit.

Receivers, sky faces and picking views query the proxy's `GetViewRelevance`
and require draw and main-pass participation. Each fitted directional
caster view checks shadow participation independently of receiver visibility.
Queries may run concurrently and read immutable facts. Viewless classification
uses compact scene flags. Renderer stores the returned participation bits
in `FPrimitiveViewWork` alongside projection, LOD and collection results.
Static selection and dynamic gathering can both contribute to a single
view. They share the selected LOD when a static list is available. Only
parallel providers gather on workers. Other providers finish on the render
thread in packed order.

Each range counts visible and draw-relevant primitives during
classification. It emits dynamic and uncached build requests in packed
order. While static publication is pending, the range keeps indices from
its first unresolved static primitive through later draw-relevant entries.
Its continuation finishes selection in order. Finalization sums range
counts and finishes callbacks in ranges with render-thread providers.
One contributing range transfers its request vector directly. Multiple
ranges append into one pre-sized allocation in packed order. Requests
borrow the view's stable relevance entries until pass capture. Only the
standalone `PrepareSceneVisibility` query materializes a list of surviving
scene pointers. Reused views rebuild masks, counts and optional records,
including for empty scenes.

The receiver merges cached pass lists in range order. An empty build list
skips frame-local command building. Pass setup generates dynamic and uncached
commands, combines them with cached commands, partitions base-pass buckets and orders translucent
commands by view depth or distance with stable ties. Auxiliary and HitProxy
calls retain independent view policies. GPUScene upload can overlap generation
and ordering. Instance setup depends on both.

Each enabled cascade owns one `FShadowCasterPacket` per packed range.
Workers select static commands and gather immutable providers directly.
After receiver setup dispatch, each cascade hands off command lists and
remaining build requests in packed order with its own bias. The packets
expire at handoff. Cached selection and dynamic enqueue contribute to
`LitMeshPassMask`. Local lighting reads that mask before generation completes.
Passes with frame-local work scan the same immutable source list in input
order. Each source carries a pass mask and a separate batch element mask.
Only matching passes reserve command capacity for that source.
The pass set retains gathered batches and uncached geometry until all setup
tasks drain, including passes that never record. View publication reads selection and execution totals without joining
setup tasks for statistics. The shadow plan holds light and projection data.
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
  normal material update path. Pass selection retains the map and its typed
  shaders. Pipeline construction obtains RHI references lazily from each
  shader's map resource. The command builder packs factory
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
  View/pass values have frame owners. Same-layout updates preserve command identity.
  Layout, shader or buffer replacement invalidates affected source slots.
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
binding resolution. Every drawing graph declares its exact reads and registers
terminal completion for retirement. Pass-owned visible lists, CPU/GPU compaction,
pass-local instance ranges and optional statistics follow
[GPUScene](../Scene/GPUScene.md#cpu-dynamic-instancing).
Dynamic batches can supply independent transforms and custom data through
the same scene-data layout. Spline proxies share one deformation buffer across
LODs. Deferred recording retains the RHI buffer directly. Same-layout
uploads copy their bytes onto the ordered RHI command stream. A later
upload cannot change a captured binding's resource identity.

GBuffer recording can schedule from the admitted draw count before setup
finishes. Recording tasks depend on pass setup and partition the compacted
list in order. Forward ranges require finalized base pass boundaries.
The family selects Forward or GBuffer once for receiver submission. Instance
Culling builds that pass's rendering commands before raster graph authoring.
Sky uses its own direct IDs and never rebases Forward's instance offsets.
Each child owns independent state and statistics. A split
GBuffer uses `FParallelMeshDrawCommandPass::Dispatch` and borrows the resolved
view through [RDG recording](RenderGraph.md#dispatched-raster-recording).
The execution thread reduces results in range order. `CanPublishGBufferFeedback`
waits only for that GBuffer recording before evaluating occlusion and indirect argument readbacks.
Without a feedback reader, `FinishViews` waits for the current view's GBuffer
and cascade handles before reading counters. A recorded family also joins
these view readers on a failed GPUScene commit, skipping statistics.
RDG deletion may proceed after the family releases its views. This lets RHI dispatch and
GPUScene bookkeeping proceed with recording in flight. Forward
`DispatchDraw` joins inside its open pass. Small ranges and sorted translucency remain
serial. The list ownership, prerequisite and comparison-policy contract lives in
[RHI command execution](../RHI/RHICommandExecution.md#command-list-roles).

Each shadow cascade owns a render pass, an array layer and its resolved mesh
view. Recording writes draw counts only to that view. Workers do not access
renderer caches or publish global telemetry. Independent cascades can record
concurrently when the scheduler is running. Once the graph has joined recording
tasks, `FinishSubmission` aggregates the per-cascade observations on the render
thread. Telemetry requires no graph pass.
`DURIN_SHADOW_RECORDING=immediate|serial|parallel` selects comparison paths.
The serial path records owned command lists inline.
An active GPU timing query brackets all cascades on the immediate path.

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
| Frame-transient | `FRendererRDGAllocator` | Acquire at first use and return at the last recorded use or extraction. |

The pool keys textures and buffers by compatible descriptor. Disjoint ordered uses
can borrow the same physical object. Overlapping ordinary uses require distinct
objects. Native aliases use separate objects and share one physical allocation.
The allocator evicts the oldest idle entries across both pools before a miss,
protects active borrows and pending GPU retirement, and warns if retained
usage exceeds the 640 MiB target. Eviction drops pool references without
waiting for the RHI thread. Final releases enter the RHI deferred deletion
queue, normally drained at frame end. Live allocation bytes may temporarily
exceed retained pool bytes. Extractions transfer counted ownership out of the
pool. Physical allocation IDs remain stable across reuse.

Compiler-selected alias handoffs and backend alias support remain authoritative;
the allocator does not infer synchronization. Aliased backing is counted once.
Missing backing terminates execution at acquisition. Transient
release precedes coordinator shutdown; generation invalidation reconstructs demanded
resources. See [resource recovery](RendererResourceRecovery.md).

## Render Graph Frame Schedule

The pipeline owns graph execution/capture and final commit/abort. The renderer's
`Render(FRDGBuilder&)` authors exactly once using `Add<Feature>Passes(Graph, Inputs)`;
features never compile or execute another graph. `GetCompletion()` exposes the final
same-builder result and `GetOutputTexture()` permits appended consumers. Submission
records and services outlive synchronous Execute and publication.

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
| Preparation/readiness | Optional AO/cloud/shadow resources choose documented fallback/disabled routes before authoring; GPU culling can use direct draws. Required output/environment/base-lighting failures reject the view. |
| Authored pass | Recording failure is fatal; readiness fallback does not hide execution errors. GBuffer geometry presence comes from execution outcome, never statistics. |
| Hybrid chain | Bootstrap → production → retained geometry → Scene Color preserve predecessor failure before raster work. |
| Final output | Postprocess preserves exact upstream error; editor assistance reads the same completion. No partial statistics publication. |
| Graph execution | Invalid graphs and allocation or recording failures are fatal. CPU result values become readable when recording completes. |
| Feature history | Successful feature history publication is independent of later final-output failure; abort only unfinished candidates. |

Environment selection completes before registration: either a complete candidate
set/sampler or the complete cube/cube/black fallback receives the declared identities.
Sky mesh selection is frozen before recording. Cloud density/weather owners and normalized
fallbacks become declared graph inputs, without side-channel physical bindings.

RDG owns inter-pass declarations and transition planning; RHI/backends validate and
commit physical execution state. Features preserve attachment load/store and
imported boundary access without competing manual transitions.

## Telemetry and Observation

Feature-owned observations reduce once into `FSceneViewStatistics` after successful
view completion. Policy, readiness and pass success never depend on telemetry.
Native draw counts, optional per-draw statistics and asynchronous GPU visibility
follow the [GPUScene statistics contract](../Scene/GPUScene.md#cpu-dynamic-instancing).
Capacity, admitted upload traffic and backend residency are distinct measurements.
The `RendererSamples::LocalLightGather` clock starts after visibility launch.
It includes the light wait, gathering, sorting and selection. Inline visibility
classification falls outside the sample. Subscribe to `LocalLightPack`
for writing local light records into the grid upload. Views
without a grid emit no packing sample. RDG can reuse physical allocations for
transient light grids, so grid capacity alone does not measure device memory growth.
Both samples are independent of view telemetry and gate their own clock reads. Capture and timing passes are explicit graph roots.

Plugins use [scene view extensions](SceneViewExtensions.md) for family and view passes.
The Renderer-private qualification policy snapshots `ObserveAdmittedDraws` per view.
The callback borrows the plan only during synchronous draw admission. Tests register [texture observations](RenderGraphDiagnostics.md#pass-output-observation)
in `PreRenderView_RenderThread`. Shadow cascades produce one depth layer per write.
Raw and filtered visibility share one texture. Queued passes own their execution
data. Subscribing does not enable a feature or change lighting demand.

## Render Graph Integration Boundary

Rendering units own their pass identity, metadata, authoring, callbacks and recording.
The scene renderer wires narrow typed outputs; features receive only the services,
immutable decisions and upstream capabilities they need. Routes are selected before
parameter publication. Managed raster merging, transient aliasing and async compute
follow graph/backend contracts; aliasing and async compute remain explicit opt-ins.

## Scene Budgets and Capture

The scene graph uses structural safety budgets and observational CPU timing
budgets. Pass, dependency, and transition counts are available in captures.
In Rendering Diagnostics, use **Capture next frame** and open **Render Graph**
to inspect individual passes. See [graph diagnostics](RenderGraphDiagnostics.md#render-graph-diagnostics).

Set `FSceneViewFamily::bCaptureGraph` on the submission to inspect.
After graph execution, `FSceneViewFamilyResult::GraphCapture` owns the read-only
snapshot and can outlive the graph builder. Other submissions leave capture
disabled by default. See [viewport statistics](ViewportRendering.md#viewport-rendering-statistics).

## Related Documentation

- [Render Graph](RenderGraph.md)
- [Scene representation](../Scene/SceneRepresentation.md) and [GPUScene](../Scene/GPUScene.md)
- [Persistent view state](../Scene/PersistentViewState.md)
- [Viewport rendering](ViewportRendering.md)
- [Resource lifecycle](RenderResourceLifecycle.md) and [recovery](RendererResourceRecovery.md)
- [RHI transitions](../RHI/RHIResourceTransitions.md)
- [GBuffer](GBuffer.md) and [cloud spatial rendering](../Features/VolumetricCloudSpatialRendering.md)

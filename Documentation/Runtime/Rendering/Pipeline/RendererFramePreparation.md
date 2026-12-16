# Renderer Frame Preparation and Render Graph Execution

Summary: Define submission ownership, CPU preparation, resource resolution, graph execution and transactional output.
Modules: Engine, Renderer, RenderCore, RHI
Last reviewed: 2026-12-17

## Ownership Boundary

`FRendererModule` owns the material PSO request manager and the shared
`FRendererResources` containing feature renderers, persistent view state and
the allocator. Each `FSceneRenderer` owns its visibility scratch storage. `FScene` owns its mesh draw command storage and retained mesh
preparation data through `GetCachedMeshDrawCommands`.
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
Collection uses the separate mesh description cache and retained batches.
After `BeginInitViews`, the family joins the cache task before entering
`EndInitViews` or handling an early failure. Dynamic GPUScene range allocation
in `FinishViewCollection` can resize the slot table checked by the finalizer.
Readers never perform the merge. Visibility may read immutable LOD ranges
during collection. Relevance readers need the completed task before using
pass exclusions, command masks or offsets into primitive command storage.
A dependent setup task may read the captured storage after its cache task
prerequisite completes. `FindCachedMeshDrawCommands` is a synchronous
render-thread reader and must not be used as a prerequisite getter.
A later scene update, invalidation or release also orders conflicting access
after the same task. Resource-free updates publish scene and
GPUScene CPU changes while leaving dirty commands queued for a resource-bearing
update.
`EndInitViews` finishes shadow collection and gathers GPUScene inputs for every
view. It uploads the shared scene revision, resolves per-view resources,
dispatches mesh pass setup and begins temporal transactions. After family
dispatch, deferred culling joins the setup results needed for instance IDs
and culling batches. The renderer then builds one graph in stages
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
receiver/shadow geometry and cloud inputs. It contains no game-thread objects,
execution resources or telemetry. Material time is resolved once in the fitted
view. Logical preparation publishes the receiver and cascade descriptors. The
frame context retains pending cascade work until GPUScene collection publishes
each cascade's completed, biased draws. Final mesh batch admission filters lists
before graph authoring, preserving stable resolved indices.

[Load preparation](LoadPreparation.md) pumps the same resource phases with a fresh
snapshot and stops before temporal history or graph submission. Pending resources
remain retryable; terminal errors and capacity exhaustion fail explicitly.

Geometry preparation has three boundaries:

1. The render thread captures scene/proxy state and immutable static mesh
   publications. Indexed CPU ranges compute projected size for dynamic providers
   and view-dependent LOD selection. In parallel-sized collections, ordinary
   static meshes with a single LOD or forced LOD 0 resolve availability
   immediately. Their preparation chunks compute the projection fallback
   statistic from captured view and bounds. Small collections project inline.
   Unit-w orthographic views project AABB centers and half-extents. When
   rounding could change the near-plane status or the float used for LOD
   selection, they use the same eight-corner calculation as perspective views.
   Within a submission the receiver and cascades share the admitted ordinary
   static batches for each primitive and selected LOD, subject to their material and shadow flags. Each view keeps its own
   requested LOD, purpose filter and pass-specific section facts. After a static
   section cache hit, sibling shadow cascades can reference the same immutable
   resolved transform and sections through the admitted batch index. Reuse
   requires matching batch identity, shadow section facts, raster mode and depth
   convention. Each view still checks source availability.
2. The render thread admits new batches and calls dynamic providers. Indexed CPU
   ranges validate retained stream descriptors for batches without a geometry
   record and compute spline winding from captured scale parameters. Published
   geometry records carry their checked stream facts. Factory support callbacks,
   transform-cache decisions, material fallback, resource resolution and cache
   updates run on the render thread.
3. Shared-cache resolution publishes immutable `FStaticMeshPreparationInputs`.
   Workers consume these owned facts without scene, proxy, command-list or cache
   access. Pure chunks merge in original primitive order, then perform one final
   sort, dense indexing and material grouping. Mixed inputs, missing/overlapping
   ranges and cancellation publish no partial view. All launched work is drained.

LOD threshold equality selects higher detail; invalid inputs request LOD zero.
Availability searches lower detail before higher detail. Collection/resource
readiness still validates the selected geometry. Published `FMeshGeometryRecord`
values retain checked ranges and bindings; release/replacement publishes new record
IDs while existing consumers retain their resources. Dynamic providers retain
collection-time validation. Spline deformation changes invalidate their binding
publication; material-only changes preserve geometry.

The scene's preparation cache retains static facts, prepared sections and draw
descriptions on the render thread. Successful lookups refresh a render-frame
stamp. Receiver and shadow submissions in the same frame share that clock.
Entries outside a view stay eligible for revisits. Cache admission enforces
8,192 entries and 8 MiB of charged CPU storage per scene across all three
tables. Section charges include the facts and descriptions they hold, so shared
values can be charged multiple times. Scene assets, backend allocations and
allocator overhead have separate accounting. An oversize entry or a full active
working set uses the prepared result directly. Pressure can evict rows idle for
two frames, once per scene per frame. An age sweep every 120 frames removes
rows idle for at least 120 frames.

Material rebinding, structural material publication, instance-list changes
and primitive removal clear the affected scene's preparation cache. Geometry
replacement publishes a fresh record and changed publication IDs select fresh
entries. Shader, device and manual resource invalidation clear the registered
preparation caches. Scene teardown releases the cache with its draw storage.
Borrowed values keep their existing reference-counted frame lifetime through
all these transitions.

Visibility classification, retained mesh collection and mesh input facts submit
up to eight independent CPU ranges per step over captured inputs and write
indexed outputs in scene order. The
render thread submits all ranges before waiting. A range that catches a preparation exception marks itself for retry.
After all ranges finish, the caller retries only the marked ranges inline.

`BeginStaticMeshView_RenderThread` collects and resolves the receiver or cascade
inputs, then starts preparation. Each view consumes its result through
`FinishStaticMeshView`. HitProxy calls both through the synchronous
`PrepareStaticMeshView_RenderThread` entry point.

`StartStaticMeshPreparation` launches up to eight independent CPU workers over
128-primitive chunks and a finalization task with those workers as prerequisites.
Finalization assembles chunks in input order, then sorts and groups draws. The
render thread starts every cascade before joining the receiver. Feature planning,
view resources and receiver GPUScene collection can overlap the cascade tasks.
Each cascade joins at its own GPUScene collection in index order. Shadow logical
preparation time sums the launch phase and cascade finalization on the render
thread. Workers read resolved snapshots. Scene/proxy
access, mutable cache access, RHI resource resolution and result publication
stay on the render thread. The task path starts at 256 primitives by default.
Small inputs and an unavailable scheduler use the inline path.
`DURIN_MESH_PREPARATION=inline|tasks` selects the diagnostic policy.

The finish call waits for completion and reports failures without publishing a
partial view. Cancellation is sampled by the owner at start and finish. It can
discard the result while submitted work drains. Destruction also drains the
workers and finalizer before releasing frame inputs. Mesh preparation task count
continues to report logical chunks. Join time measures the completion wait.

### Required recording and invalidation contracts

- Collected view facts and resolved command handles are frame-local. Scene mutation or
  source release follows joined preparation/recording tasks; snapshots do not
  authorize later historical submissions.
- Resolved views retain fallible material, geometry and pipeline resources. Draws
  borrow retained commands/bindings. Recording performs no shader/reflection work,
  pipeline-cache lookup, material traversal or deformation allocation inside a pass.
- Once per view family, before collecting any receiver or shadow view, the
  scene drains newly registered and dirty ordinary static meshes. It traverses each primitive's submitted
  static batches, including those of hidden primitives, and caches solid
  commands for enabled passes registered with `EMeshPassFlags::CachedMeshCommands`.
  The shading path and mesh pass identify the registration, including its factory,
  flags and PSO collector index. Desktop Forward and Hybrid use the Deferred
  shading path at all supported feature levels.
  RenderThread freezes batches, material data, uniforms and material map
  references once per update. Each range (one primitive in Editor, up to 12 in
  Game) runs enabled pass processors and builds private commands. Receiver depth
  conventions and GBuffer attachment counts occupy distinct cache slots.
  The cache task merges in range order, checking generation, owner, list,
  revision and binding before obtaining persistent pipeline IDs and publishing.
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
  Changing forward or hybrid route support marks initialized scene draw lists
  for a full static mesh update. A hit-proxy-only settings change leaves the
  ordinary mesh commands valid.
- A view selects scene commands after deciding its LOD and pass.
  `PrepareDrawCommands_RenderThread` stages a pass mask and resolves the
  material uniform groups. `SelectStaticCommand` reads the current source
  by variant and input. A material match borrows the scene command directly
  for the visible pass. For misses the render thread captures a retained
  material shader map and a reference to the prepared uniform group.
  The return value reports uniform preparation only. Each pass resolves
  minimal pipeline state in its own table and builds dynamic commands in its setup task
  using the [mesh command contract](../Scene/GPUScene.md).
  All family views dispatch construction before admission joins those tasks.
  Admission consumes failures before it can remove or move prepared sections.
  Water snapshot preparation follows final mesh admission. Sky capture also
  starts construction for all six faces before consuming face results.
  Selection never queues a static update. Registration, changes to batches
  or material resources, and renderer invalidation drive persistent updates.
  A view can request a variant the scene will never publish. Retrying the
  same primitive on every such draw would repeat work indefinitely.
  View uniforms, lighting, instance IDs and cascade bias remain submission
  inputs. Providers that supply batches only during view collection build
  frame-local commands.
  View preparation never inserts those batches into the scene draw cache.
- The scene drains deferred material updates before adding static meshes.
  View collection can discover new proxies. A second drain publishes them
  before draw binding. The material group retains the published uniform and
  scene-specific collection ranges once for all passes. Static command
  construction and draw binding only read those resources.
- Persistent material, Primitive and Collection uniforms update in command order.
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

GPUScene owns supported Primitive/Instance attributes; dirty uploads precede mesh
binding resolution. Every drawing graph declares its exact reads and registers
terminal completion for retirement. Pass-owned visible lists, CPU/GPU compaction,
source lookup and optional statistics follow [GPUScene](../Scene/GPUScene.md#cpu-dynamic-instancing).
That contract is the authority for mesh submission; this document does not duplicate
its command-storage or culling tables. For factories without GPUScene support,
the scene info updates one multi-frame primitive buffer for retained sections
on publication and changes to transform or custom data. Dynamic batches can
supply their own transform and custom data, so collection resolves a separate
single-frame range for each. The prepared primitive retains that range.
Spline proxies publish a shared deformation buffer across LODs and update it
when accepting new parameters. Scene device recovery restores both persistent
buffer types before drawing. The spline shader still uses the buffer on desktop.

GBuffer recording can schedule from the admitted draw count before setup
finishes. Recording tasks depend on pass setup and partition the compacted
list in order. Forward ranges require finalized base pass boundaries.
Each child owns independent state and statistics. A split
GBuffer uses `FParallelMeshDrawCommandPass::Dispatch` and borrows the resolved
view through [RDG recording](RenderGraph.md#dispatched-raster-recording).
The execution thread reduces results in range order. `CanPublishGBufferFeedback`
waits before evaluating success for occlusion and indirect argument readbacks.
Without a feedback reader, graph completion publishes telemetry. Forward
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
The serial path uses owned command lists outside parallel recording waves.
An active GPU timing query brackets all cascades on the immediate path.

Factory/layout identity determines supported shaders and pipeline compatibility.
Registration completes before shader inventory freeze. Every factory contributing to a material program
registers its generated vertex stages before layout selection. PSO collection
and draw preparation use the same factory, shader type and permutation. Material bindings and uniform ownership follow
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
   Forward clears color/depth. Hybrid bootstrap loads GBuffer depth; production
   samples depth and loads color; retained geometry and translucency load attachments.
6. Restore viewport/scissor and finish imported output in Present (window) or shader
   read access (offscreen). Inspect completion only after successful Execute and
   publish statistics only on complete view success.

View settings and debug outputs determine GBuffer and isolated lighting demand.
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
GBuffer's four colors cross boundaries as one set; optional reconstruction pairs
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
Subscribe to `RendererSamples::LocalLightGather` for family gathering and
`LocalLightPack` for writing local light records into the grid upload. Views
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

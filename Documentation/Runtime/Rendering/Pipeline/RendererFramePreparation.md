# Renderer Frame Preparation and Render Graph Execution

Summary: Define submission ownership, CPU preparation, resource resolution, graph execution and transactional output.
Modules: Engine, Renderer, RenderCore, RHI
Last reviewed: 2026-12-19

## Ownership Boundary

`FRendererModule` owns the material PSO request manager and the shared
`FRendererResources` containing feature renderers, persistent view state and
the allocator. Each `FViewInfo` owns its visibility result.
`FScene` owns its mesh draw command storage and retained mesh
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
After scene update, `BeginInitViews` acquires view states and owns
`FVisibilityTaskData` for the family. The render thread snapshots
[completed feedback](../Scene/PersistentViewState.md#main-view-occlusion-history)
before launching light and frustum work for all views. Before consuming
frustum results it finishes light visibility and sorts the family lights.
`ProcessRenderThreadTasks` finalizes relevance at collection. Each range
selects a LOD during classification. After classification and scene command
publication it expands the matching sections into mesh indices. Primitives
recovered from provisional culling append indices through the same helper.
Command masks, offsets and exclusions stay on the scene. Pass admission
reads them after checking the live source.
`Finish` releases the visibility packets after collection has transferred
the inputs to view-owned work. A failed submission also drains outstanding
readers on scope exit. One event covers reduction and the outstanding
reference continuations for the view.

Normal collection waits at the view boundary. Individual range waits are
reserved for cleanup after an incomplete launch. Small single views can
classify inline. With no scheduler the same range bodies run synchronously.
For each shadow light the scene caster table supplies independent projection
packets. Eligible packets start before receiver mesh preparation. The render
thread gathers thread-bound casters after starting the receiver and consumes
packet results in projection order.

Collection uses the separate mesh description cache and retained batches.
After `BeginInitViews`, the family retires the cache handle before entering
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
frame context retains the mesh tasks until GPUScene reads the completed
receiver and biased cascade draws. Final mesh batch admission filters lists
before graph authoring, preserving stable resolved indices.

[Load preparation](LoadPreparation.md) pumps the same resource phases with a fresh
snapshot and stops before temporal history or graph submission. Pending resources
remain retryable; terminal errors and capacity exhaustion fail explicitly.

Geometry preparation has three boundaries:

1. Each receiver range runs `ComputeRelevance` on surviving bits. It
   projects bounds once and selects the requested and available static
   LOD. Each selected section retains its mesh index for pass admission.
   Dynamic indices belong to the
   current view and range. Each shadow packet uses its own fitted projection.
   Auxiliary calls select LOD directly and may defer projection statistics
   for single-LOD and forced-LOD inputs.
   Unit-w orthographic views project AABB centers and half-extents. When
   rounding could change the near-plane status or the float used for LOD
   selection, they use the same eight-corner calculation as perspective views.
   For a solid receiver, collection first tries the retained pass description
   for the submitted segment, current material inputs and winding. A hit
   keeps the live transform, bounds and custom data with the published mesh.
   Only misses enter batch admission and resolved batch storage. Cascades can
   still share admitted batches, resolved transforms and shadow descriptions
   when the batch identity, shadow facts and raster mode match. Each view
   checks its source and keeps its own requested LOD.
2. A proxy deriving from `FParallelMeshBatchProvider` supplies immutable
   LODs, instance data and a reentrant collector. Workers use private
   collectors and check dynamic stream inputs and factory support in the
   same range. `FinishGatherDynamicMeshElements` calls other providers on
   the render thread, including spline geometry and explicit instances.
   Published geometry records carry checked stream facts. Material discovery,
   fallback, uniform updates and mutable caches remain on the render thread.
3. Shared-cache resolution publishes immutable `FStaticMeshPreparationInputs`.
   Workers consume these owned facts without scene, proxy, command-list or cache
   access. Pure chunks merge in original primitive order, then perform one final
   sort, dense indexing and material grouping. Mixed inputs, missing/overlapping
   ranges and cancellation publish no partial view. All launched work is drained.

In non-shipping builds, set `DURIN_MESH_WORK_COUNTS=1` before startup
to log static admission, dynamic stream checks, section reuse, command
selection and binding work at the end of InitViews. Counts accumulate
between reports, including any intervening publication or standalone
preparation. Layouts count unique vertex binding layout addresses.
`receiver_captures` counts admitted-cache misses that capture a static
batch for non-shadow use. `receiver_section_arrays` counts static non-shadow
section arrays materialized on the batch path. `pipelines` counts calls to
mesh pass pipeline preparation.
`receiver_material_selections` counts full material selection calls for
those static sources. These counters exclude dynamic providers and include
auxiliary views. Use a single known workload to attribute them to warm hits.
The high-overlap shadow fixture uses 512 primitives with this probe and
128 otherwise. The frozen shadow and cooked water fixtures assert that
measured all-hit frames skip receiver captures, arrays, material selection,
pipeline and shader preparation, binding construction and dynamic builds.
Disable the probe for timing comparisons.

LOD threshold equality selects higher detail. Invalid inputs request LOD zero.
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

Visibility ranges overwrite disjoint 64-bit words of the view's
`FrustumVisibilityMap` and publish local counts. Set bits identify packed
scene indices before occlusion. A continuation depends on all ranges of
one view and reduces their counts in range order. At consumption the render
thread retries incomplete ranges inline and aborts collection if retry fails.
Each range writes its own words of `PrimitiveVisibilityMap` and
`PrimitiveDefinitelyUnoccludedMap` while retaining the frustum mask.
Reduction merges the next GPU tests in packed order and restores frustum
visibility if any range reports an untrusted depth writer. The render
thread gathers only surviving pointers in ascending index order.
If reduction restores a rejected primitive, finalization computes only
its missing relevance. Existing dynamic callbacks never run twice.
With occlusion disabled, all survivors are definitely unoccluded. With
history enabled, only visible results with valid projected bounds set
definite bits. Missing feedback keeps candidates visible without that bit.

Receiver relevance uses main-pass intent and the published static list
or dynamic provider. Shadow traversal remains independent of receiver
visibility. Each relevant static primitive gets a base offset into the
view's mesh mask. Collection marks admitted batches at that offset plus
the local mesh index for the selected LOD. Receiver collection consumes
the pointers before scene mutation. Reused views rebuild all masks,
counts and optional records, including for empty scenes.

The receiver consumes range outputs in packed scene order. The ordered
pointer list still feeds the shared collection adapter. P5 owns its removal
for retained receivers and P6 owns caster reuse. Auxiliary and HitProxy calls retain
the synchronous adapter for their independent view policies. P3 command
setup still follows late material discovery and the family GPUScene upload.

Each light launches a `FShadowCasterPacket` per cascade before the receiver
starts mesh preparation. Workers handle static LOD selection and immutable
providers. The render thread services the other providers while the packets
run. `PrepareFamilyMeshes` joins pending packets once before shared cache
admission in view, light and cascade order. HitProxy retains the synchronous
`PrepareStaticMeshView_RenderThread` entry point.

Resolved shadow references occupy one array per view. Each sharing primitive
owns an offset into that array. Before publishing aliases to a new batch
block, resolution reserves space for every static batch in the collection.
The addresses stay stable when subsequent primitives append more batches.

`StartStaticMeshPreparation` can schedule a receiver or projection directly
into its stable view-plan slot. In automatic mode, 256 to 1024 primitives
use one task per slot. This avoids copying each prepared primitive through
a merge while other views and cascades can run independently. Larger inputs,
standalone task results and forced task mode use up to eight CPU workers over
128-primitive chunks and a finalization task with those workers as prerequisites.
Finalization assembles chunks in input order, sorts and groups draws and
publishes directly to a stable slot in the view plan. GPUScene allocation
requires all receiver and cascade counts, so one family wait covers pending
finalizers. `FinishViewCollection` reads the results without waiting on
individual children. Shadow preparation counters are reduced at telemetry
publication. Mutable cache access and RHI resolution stay on the render
thread. The task path starts at 256 primitives by default.
Small inputs and an unavailable scheduler use the inline path.
`DURIN_MESH_PREPARATION=inline|tasks` selects the diagnostic policy.

Standalone callers use `FinishStaticMeshView` to consume the result.
Cancellation is sampled by the owner at start and finish. Destruction drains
an outstanding finalizer or, on partial launch, workers without a finalizer.
Mesh preparation task count reports logical chunks, one for a direct task
and zero for inline preparation.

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
  Game) runs enabled pass processors and builds private commands. Each published
  mesh has at most one command per pass. Scene depth and GBuffer layout are fixed.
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
  by mesh index, pass and input. An eligible pass borrows the published command
  or contributes no draw. Only for ineligible work does the render thread capture a retained
  material shader map and a reference to the prepared uniform group.
  The return value reports uniform preparation only. Each pass resolves
  minimal pipeline state in its own table and builds dynamic commands in its setup task
  using the [mesh command contract](../Scene/GPUScene.md).
  All family views dispatch construction before admission joins those tasks.
  Admission consumes failures before it can remove or move prepared sections.
  Water snapshot preparation follows final mesh admission. Sky capture publishes
  pending scene commands even when it precedes the main view. It starts
  construction for all six faces before consuming face results.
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
The serial path records owned command lists inline.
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

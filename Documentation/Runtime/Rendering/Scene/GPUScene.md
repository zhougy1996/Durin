# Persistent GPU Scene Storage

Summary: Define scene-owned Primitive and Instance records, incremental uploads, selected-instance shader access and allocation retirement.
Modules: RenderCore, Engine, Renderer
Last reviewed: 2026-12-30

## Scope and Ownership

`FScene` owns one `FGPUScene`, registered as a render resource. Membership,
proxy data and dirty requests are independent of view visibility. Every mesh
vertex factory reads GPUScene data for direct and indirect draws, including
Forward, GBuffer, shadow and HitProxy passes. CPU command merging and GPU
culling are independent of this requirement.

`FPrimitiveSceneInfo::GetPersistentIndex()` identifies the primitive's GPUScene
slot. Component IDs and packed CPU indices have separate lifetimes. Instance
addresses can change when the range at `InstanceSceneDataOffset` moves.
Stable nonzero `FPrimitiveInstanceId` values remain scoped to one primitive.

`FPrimitiveSceneInfo::GetIndex()` returns the current CPU `PackedIndex`.
It addresses matching entries in `Primitives`, `PrimitiveBounds` and
`PrimitiveFlagsCompact`. Removal fills the gap with the last entry and updates
the moved primitive's index. Reacquire the index after membership changes.
Draw ordering uses explicit sort keys, independent of packed storage order.

`FPersistentPrimitiveIndex` follows UE's scene-scoped index contract: it survives
packed scene-list movement during a Primitive's lifetime, but removal permits
slot reuse. It carries no public generation and is not a permanent object ID.
`FGPUScene::GetPrimitiveSceneInfo` resolves the current occupant on the render
thread. Removal detaches any pending instance patches from the slot.

Persistent primitives reuse individual vacant slots. Each submission appends
dynamic primitive IDs after the persistent slot array, including its holes.
Dynamic rows need no persistent entries. The graph publishes the persistent extent plus the current
submission's dynamic count.

The proxy owns [instance scene buffers](../../../../Engine/Source/Runtime/Engine/Public/Rendering/InstanceSceneDataBuffers.h).
`GetInstanceSceneDataBuffers()` lends a const pointer for synchronous use under
the proxy's lifetime and thread rules. Null selects one implicit instance.
A present buffer with zero rows selects none. Never retain a pointer, span
or row reference across replacement or proxy destruction. Prepared batches
copy channel values and retain their own shared immutable runs.

The [ISM component](../Materials/MaterialCustomData.md#stable-staticmesh-instances)
submits either a move-only `FStaticMeshRenderInstances` replacement or a
single `FInstanceDataDelta` with transform and channel edits at
[publication](SceneRepresentation.md#deferred-instance-publication). External ISM callers use `TryCreate` to
validate and copy replacement rows before submission. Scene resolves the
live proxy on execution. A missing or wrong-type
target discards the update. Independent producers use
`FInstanceSceneDataBuffers::TryCreate` to copy rows with their own bounds,
check the count, nonzero unique IDs and finite channels, and establish order.
Packing still checks composed transforms and shader representation.

## Values and Packing

The parameter builder checks the affine layout, splits the origin and inverts
the translation-free matrix in double precision. It checks finite float
transport and custom channels before returning the packed primitive.
Default instances and
single-instance dynamic writes copy its 16 transform and bounds words and write
their own instance headers. Explicit instances pack their own composed transform
and bounds through `FInstanceSceneShaderData::Build`. Invalid transforms
produce inactive zero records. Invalid bounds retain an invalid marker and are
retained conservatively by culling consumers.

The initial uncompressed ABI uses consecutive 16-byte float4 words:

| Word | Primitive and Instance common prefix |
| --- | --- |
| 0-3 | Transposed translation-free LocalToWorld |
| 4-7 | Transposed origin-relative WorldToLocal |
| 8-11 | Normal inverse-transpose in the same storage convention |
| 12-13 | Split high/low world origin, zero W |
| 14 | Bounds minimum relative to origin, validity in W |
| 15 | Bounds maximum relative to origin, determinant sign in W |

Primitive word 16 bit-encodes instance offset, count, active flags and reserved
zero. Words 17-24 hold 32 Primitive custom floats: 400 bytes per record.
Instance word 16 bit-encodes PrimitiveId, InstanceRelativeId, active flags and
payload offset. Word 17 holds custom-float count, stable source ID and two
reserved zeros: 288 bytes per record. Separate payloads hold 32 Instance custom
floats (128 bytes). Payload offsets use float4 elements; instance offsets use
records. Packing types own explicit word/stride constants, not C++ semantic layout.

The proxy owns the stable-ID order. `FindRelativeId` and `GetByRelativeId`
use that same index for lookup and packing. Replacing the list can upload
all rows even when only authored order changed. Primitive channel changes
rebuild the primitive record from the proxy. Instance channels update only
the affected payloads. Component transforms can affect all composed instances.

### Instance transform deltas

The ISM proxy resolves stable IDs through its existing sorted order and
updates only changed authored rows and their world transforms. It caches
one local box per 64 authored rows. Recomputing touched blocks and merging
their boxes handles both growth and shrinkage. Scene refreshes aggregate
bounds and invalidates occlusion once per changed publication.

GPUScene batches relative indices by primitive. A full refresh supersedes
pending patches before any relative index is consumed. The CPU
refresh repacks the primitive and changed instances. It preserves the ID
index and handles payload patches independently. An active sign change
or a transition into or out of a hole updates the affected bits in
the [instance selection](#instance-culling-contexts). These blocks
follow stable ID order independently of the proxy's authored bounds blocks.

## Scene updates and graph uploads

`FScene::Update` applies membership and transform changes to
GPUScene before view collection. Custom data, instance and spline updates also
feed the same queue. Each dirty slot queues its `FPersistentPrimitiveIndex`
once. The queued update holds flags and relative transform and payload rows.
Removal drops pending edits. A replacement inherits the queue position and
requests a full refresh.

`UpdateCPUData` assigns ranges and publishes winding and activity before
collection. It keeps packed explicit instances only for the pending upload.
Repeated edits to the same relative row produce one destination per table.
Full updates supersede both patch lists. Marking a record for upload
requires no comparison with previous bytes. Dynamic collectors contribute
their rows on every submission.

After collection, `FGPUScene::Update` gathers primitive and payload data
from current proxies and consumes the queue. Each table grows independently.
RenderCore's `ResizeStructuredBufferIfNeeded` copies the old GPU allocation
before new writes. Unused capacity has unspecified contents. A released
persistent span receives inactive headers before any replacement writes.
Only allocated rows selected by current draws may be read.

RenderCore's [FScatterUploadBuffer](../../../../Engine/Source/Runtime/RenderCore/Public/UnifiedBuffer.h)
accepts unique record destinations and a fixed stride in multiples of 16 bytes.
Consecutive destinations use a transfer. For scattered writes, the global
`ScatterUpload` kernel copies uint4 words from graph-owned staging data.
When a pipeline is pending or dispatch limits preclude compute, transfers
follow input order. RDG orders the copies and compute writes before consumers.

The family, HitProxy and six-face sky capture each queue attribute writes
in their own draw graph. RDG orders reads after writes and retains external
buffer writes even if no draw consumes them. Once created, each graph
executes exactly once. If one allocation fails, Update returns an empty
uniform handle. The owner executes any queued copies and the scene retains
pending persistent updates until it can record them.

The submission owns dynamic allocations and graph use. Persistent ranges
belong to the scene and remain stable during collection and recording.
Draws must resolve to the right instances
through the last reader. No view may rebuild the scene's persistent
instance table or reserve dynamic slots for published rows.

Currently `FSceneRenderer` owns one `FGPUSceneDynamicContext` for the family.
Every receiver and shadow cascade collects into it before one attribute upload.
Views sharing a scene reuse its attribute update. The draw graph orders
instance ID writes before their graphics and compute readers.
CPU draws share one ordered list per resolved view.
RDG owns its upload and transient storage. Compatible GPU views use separate
intervals in a shared output buffer.

## Shader Access and Submission

`SceneData.slang` decodes the packed ABI through `GetPrimitiveData`,
`GetInstanceSceneData` and `GetMaterialPrimitiveData`. The material adapter combines
Primitive custom channels with the selected Instance transform, bounds and payload.
Named owner parameters contain Primitive words, Instance words, payload words
and uint Instance IDs. Attribute buffer stride is 16 bytes. Compiler reflection
and accepted product maps own descriptor locations; scene/material lifetime
selection uses metadata scope. Instance-ID replacement retains its accepted location.

`FGPUScene::Update` creates the draw graph's scene uniform from current buffer
SRVs, the persistent slot extent plus this submission's dynamic primitive count,
and the allocated instance extent. Each raster consumer declares its
own instance ID range. Buffer growth leaves existing graph registrations
intact. Graph handles never enter cached commands.

Each view builds pass inputs with a local `FGPUScenePrimitiveCollector`.
Collectors in a submission reserve disjoint ranges and write independently
on the render thread. All writes finish before `FGPUScene::Update`.

Pass inputs own instance IDs and retain immutable relative runs. The renderer or standalone caller keeps
the dynamic context alive through recording of all mesh passes, including
parallel work. RDG retains the registered instance buffer
through recording. GPU synchronization orders later writes to reused slots.
`FInstanceCullingContext` reads immutable scene parameters from the family
graph. Setup tasks need no reference to the dynamic context.
Each raster pass binds the common `Scene` uniform.
Each raster consumer supplies its own RDG parameters to
`FParallelMeshDrawCommandPass::BuildRenderingCommands`. The mesh pass
consumes the destination once. A foreign graph or duplicate build fails
before changing the destination. The submission lives through setup and
resource resolution. The context owns the CPU IDs until RDG records them.
As in UE 5.8, direct and indirect draws normally use one instance ID
binding. A direct draw can select GPU-generated or CPU-uploaded IDs.
Indirect draws always use generated IDs and a separate argument buffer.

Imports validate external entrance/final access contracts on every call. Empty
optional resources declare no use; aliased fields remain truthful declarations,
and RDG combines compatible read access within the consuming pass. Shadow
features retain per-cascade draw-parameter snapshots because independently
prepared domains may own distinct buffers. There is no generic view/cascade
capacity limit, and translucent consumers declare their scene resources explicitly.

Providers select `EPrimitiveIdMode` on each batch: built-in StaticMesh/Spline
publication uses `PrimID_FromPrimitiveSceneInfo`; extension batches default to
`PrimID_DynamicPrimitiveShaderData`. A persistent batch uses its source
primitive and optional stable `InstanceSceneDataId`,
independent of the source cache's `BatchId`. Providers opting into persistent
access must publish the same transform, bounds and custom channels in their scene
snapshot. Submission resolves that reference after scene update; missing records
fail admission rather than inferring dynamic data. There is no per-view attribute
repacking or ComponentId lookup map.

`FGPUSceneDynamicContext` owns the submission's dynamic instance ranges.
RDG retains the registered buffers through recording. Standalone
consumers create a transient GPUScene through the same allocation/upload path.
HitProxy and environment captures each own a local context for their graph.
The six environment faces share one context. Each face and cascade resolves
scene addresses and builds uncached commands.
The family queues instance writes before culling reads. Shadow depth
passes supply no placeholder lighting uniform. After grouping, each pass
transfers its remaining CPU IDs to the graph.
HitProxy uses the scene's persistent GPUScene and records dirty attributes
before preparing its picking passes. Repeated picks upload direct IDs and overlay vertices
as needed. The pass reads the scene and IDs through `FInstanceCullingDrawParams` and declares
the overlay vertex range separately. Only the color target is read back after
successful recording. Forward and fallback passes also consume graph-local
IDs directly. Identical lists in later graphs upload again. RDG manages physical storage reuse and GPU
completion independently of ID contents.

Scene publication sets `InstanceSceneDataOffset` and the entry count on
`FPrimitiveSceneInfo`. Ordinary sections read the base directly. Individual
ISM draws resolve a stable source ID. Grouped ISM draws borrow the current publication's
runs in relative GPUScene order. Each run must be nonempty and fit the
published allocation. Direct assembly and culling add the base when consuming
the run. Reallocation changes only the base. Missing or retired members fail
admission. No view constructs a persistent instance table.

Gathered batches requesting dynamic shader data emit one row per batch
in source order. All elements of that batch share its ID, even when a pass
filters out an element. Collection counts admitted dynamic batches.
The collector reserves one contiguous instance interval by count and writes
each dynamic batch before element filtering. Persistent-only views reserve
nothing. A failed write stops pass construction. Its interval remains owned
by the submission until context destruction.

Instance setup emits direct IDs in final command order while counting base pass
ranges. It repeats IDs for hardware instances and expands runs in source
order. Picking uses direct instance ID setup through Instance Culling.
It preserves native ISM ranges and disables merging across sources because
the fragment token can differ between components.

Mesh vertex factories declare the scene ID as a per-instance uint at attribute 8.
The local and spline factories use stream 4. Custom factories can select a
different stream even when they share a shader type. The factory publishes the
stream index alongside the RHI declaration. Each batch copies that index into
its shared draw command. Direct commands fold geometry
`FirstInstance` into each geometry instance stream's byte offset at construction.
The draw starts at instance zero and binds the scene ID stream at the visible
command's offset. Fragments receive a flat selected ID. Custom channels can remain
flat slot varyings. The picking request owns its per-component uniforms.

## CPU Dynamic Instancing

A cached command can share a state bucket when its draw arguments specify one
instance and its geometry has no independent instance streams. During static publication,
`GetDynamicInstancingHash` narrows bucket candidates. The hash and
`FMeshDrawCommand::MatchesForDynamicInstancing` include the primitive ID stream
index. Matching also checks the pipeline ID, full draw arguments, geometry
streams, bindings and bias. Visibility copies the selected
`StateBucketId` to `FVisibleMeshDrawCommand`. The ID belongs to one scene
and mesh pass. No command hashing or full comparison occurs during grouping.

Only adjacent eligible commands with the same valid bucket ID can merge.
Per-view depth bias, base-pass category and culling eligibility must agree.
A direct cached slot and every dynamically built command carry `INDEX_NONE`.
Each remains a separate draw even when its pipeline and geometry match a
neighbor. One draw can still represent many native instances.
The view family keeps the scene cache read-only from the end of static
command updates through culling and parallel recording.

Each command carries a non-owning `CachedPipelineId` and stable shader bindings.
The processor reads each selected element directly from `FMeshBatch` and
applies its geometry, shadow bias and both shader stages' factory bindings.
All elements share the batch material proxy. A failed build never finalizes
a visible command. Compatible elements reuse retained uniform ranges. Each
shader stage also stores the reflected locations of its pass parameters.
The command contains no per-view resource values. Mesh passes declare the
RDG `View` uniform buffer for `MaterialView` constants and the `WaterData` SRV.
Views in a family share the imported water table. When no zone is registered,
the renderer reuses a zero-body buffer. Forward geometry, sky, sorted
translucency and water share the receiver view. GBuffer always enables the
lighting flags, so it uses a separate buffer when the receiver is unlit.
Each shadow cascade uses its caster view. Hit proxies use the picking view.
Sky capture selects native ranges and uses ordered direct IDs per face.
It collects and checks all six faces before queuing one shared attribute update.
Each face binds its own view and shares the scene uniform buffer. The
capture graph includes per-face instance ID uploads. Environment filtering
runs in a separate graph.

Forward geometry, hybrid sky, sorted translucency and water shading share one
RDG `BasePass` uniform buffer per view. It contains inline lighting constants,
the local light buffer SRV, environment and directional shadow SRVs and samplers.
Each lighting pass filters the renderer's sorted lights using scene indices
into the view's `VisibleLightInfos`. `AddLightGridPass` projects visible bounds
and writes light records directly into
the upload buffer. It transfers ownership to RDG and publishes the grid SRV
on the view. `SetupSharedBasePassParameters` prepares the environment and
shadow SRVs once per view. `CreateBasePassUniformBuffer` combines them with
the lighting constants and the grid SRV for serial and parallel recording.
Fullscreen deferred lighting and water reflections reuse the relevant SRVs
and share a separate constant range when needed.

Water shading declares a `SingleLayerWater` RDG uniform buffer with the
background color, background depth and coverage SRVs and water view constants.
Depth, shadow and picking passes can evaluate waves through `View` without
binding these shading inputs. Each material permutation maps the uniform
members to its reflected descriptor locations during preparation.

Each `FVisibleMeshDrawCommand` records its own `PrimitiveIdBufferOffset`.
Draws use the scene table declared by their pass. Instance culling and
direct submission use the same pass resources, including fallback draws.
The HitProxy pass selects the request token through a static uniform slot.
Pass processors finalize commands through a draw-list context. Scene or
pass ownership keeps borrowed resources alive through recording.

The processor builds minimal pipeline state from the selected stages and
the geometry binding inside the draw build. Static workers acquire a persistent
ID before finalizing each command. The cache loop associates each emitted command with
its primitive and mesh slot. Dynamic commands share one local pipeline ID
per batch and remain valid through recording in their destination pass.

Each direct entry or shared state bucket stores an `FMeshDrawCommand`.
Commands in the same scene and pass can share a bucket when their draw
state matches, including the original `FirstInstance`. Editor builds also
match material time dependencies for hit proxy invalidation. Validation builds
preserve the distinction between tracked and unsupported factories.
The bucket count determines when the command is erased. Each published source separately retains its persistent ID.

Renderer's private `GraphicsMinimalPipelineState` code owns persistent
acquisition, local interning and the shared value comparison and hash.
Each `FParallelMeshDrawCommandPass` checks the frame and setup phase before
calling `FindOrAdd` on its own `FGraphicsMinimalPipelineStateSet`.
The pass's sole writer interns states in stable paged slots. No local
slot is erased before pass destruction. Pass the owning set to serial,
parallel, culled and picking submissions. Local lookup never locks the
persistent table.

`FGraphicsMinimalPipelineStateId` packs a 30-bit index, a local flag and
a valid flag into 32 bits. Equality and hashing use these bits alone.
Local indices are relative to the destination pass. Reuse an initializer
across destinations and intern it in each pass. Never transplant a local
ID or group commands from independent local sets. A persistent index can
be reused after the last source or pin releases it. Debug builds carry a
separate salt to diagnose foreign sets and recycled slots at lookup.

A recording cache may span live passes. Its local key includes the address
of the owning set. Switching sets forces a bind even for identical packed
IDs. Persistent IDs share a single table. A persistent cache hit reuses
the depth-bias flag and skips lookup unless PSO validation needs the
initializer. Reset the cache before releasing any contributing owner.
Resolved states are borrowed only while a source, explicit reference or
pass remains live. Recorded RHI payloads retain resources independently.

Draw generation and PSO collection combine shader, declaration and layout
resources with the pass's rasterizer, depth and blend references in one
`FGraphicsMinimalPipelineStateInitializer`. Both pipeline tables store that
same type. Collection applies the pass target layout to the full initializer
once per variant. Draw recording takes attachments from the active render pass.

Each static source acquires one persistent pipeline reference. The worker
records the ID in the command and computes a bucket hash for shareable
geometry. Ordered publication transfers the reference to the source slot,
including hits on existing buckets. Pending commands release their IDs if
the range is discarded. Removal reads the ID before erasing a direct entry
or decrementing the bucket and releases once per source. The last release
removes the index and destroys the state.

The persistent table uses shared access for resolution and lookup hits.
Workers retain a hit atomically while the shared lock protects the slot.
A miss takes exclusive access and repeats the lookup before insertion.
Release and shutdown take exclusive access. Stable pages allow unrelated
growth and retirement after resolution. Source or pass teardown must still
join the final recording reader.

Minimal equality covers the shader map resource and both stage indices,
vertex declaration elements, canonical fixed-state references
and topology. The minimal state retains the resource so a shader map replacement
cannot invalidate a recorded selection. Shader bindings hold parameters only.
A stage with no parameters still participates in the pipeline. The consuming
pass supplies attachments and sample count. Shadow bias enablement belongs to pipeline state and its magnitudes
to draw matching. Commands carry no material selection key.

Serial submission and parallel pipeline requests use `ApplyCachedRenderTargets`
to complete the graphics initializer from the active render pass. Precache uses
the pass's declared targets. The graphics PSO key includes attachment formats,
sample count, resolve presence and depth read-only state. Load and store actions
and resource transitions belong to the render pass.

Each primitive stores a compact array of `FCachedMeshDrawCommandInfo`.
The mesh relevance prefix and pass mask locate one destination per candidate.
Only emitted commands contribute pass bits. Invalidation joins the cache task
and releases every destination of the affected primitive.
A rebuild starts with an empty command array. Ordered finalization computes
mesh offsets from the new masks, sizes the array and installs each destination.
Every source transfers one persistent pipeline reference, including sources
that share a state bucket.
Build inputs retain uniform ranges through finalization. The published draws
borrow their bindings from the material proxy and collection owners, which
retire dependent commands before replacing a buffer.

Each `FScene` owns two arrays indexed by mesh pass. `CachedDrawLists`
holds a direct `FCachedPassMeshDrawList` for each pass and
`CachedMeshDrawCommandStateBuckets` holds its independent `FStateBucketMap`.
Sparse pages are allocated on demand. A live
`FCachedMeshDrawCommandInfo` contains exactly one nonnegative index.
Multi-instance draws and instance-rate streams use `CommandIndex` in
the direct list. Other draws use `StateBucketId` in the bucket list.
Hash lookup narrows the candidates. Sharing requires full draw state
compatibility, including `FirstInstance`. Each bucket counts its
sources. Removing the last source erases the hash entry and destroys the
bucket. Both lists reuse holes without moving other draws.

Only batches published through `DrawStaticElements` can own scene command slots.
Batches from `CollectMeshBatches` use frame-local commands even when they reference
persistent GPUScene instance data. They retain their own instance counts
and culling eligibility without participating in automatic draw merging.

`FCachedMeshDrawCommandInfo` describes a location. Its indices alone
cannot prove membership. Use `SelectStaticCommand` with the current
primitive, static batch list, mesh index and pass. Static publication checks
the geometry binding and resolves its vertex factory once per mesh.
Invalid passes are rejected before indexing the relevance mask.

Live draws retain their indices and addresses across unrelated growth,
rehash and erasure. Borrow the selected command only during the published
read phase through completion of parallel recording. Reacquire by source
after mutation. Removal can leave a shared draw alive, and replacement
can reuse every index or even the same address.

Scene update dispatches dirty static commands before view-family collection.
View relevance and shadow gathering depend on cache publication. Cached draws
borrow the primitive and static batch until pass construction. The render
thread asserts that the collector uses the scene's GPUScene.
`FGPUScenePrimitiveCollector::GetPersistentInstance` resolves addresses from the borrowed
inputs. `Empty` indicates an inactive row or absent winding. `InvalidAddress`
identifies conflicting address modes, unknown row IDs and invalid runs.
Each visible command carries its resolved
scene address and borrows the cached command. An explicit pass exclusion skips selection.
Only uncached work enters the
frame builder. Only scene changes request republication. Views resolve current
instance IDs independently of command reuse.
Resource preparation and nested sky capture also borrow published commands. The render
thread joins parallel recording before processing the next scene update or
releasing the cache.

Each accepted element publishes one visible command with its scene address,
material category, deformation family and sort data. Receiver setup stably
orders opaque commands by category and state bucket and translucent commands
by view depth, primitive and section. Shadow depth preserves selection order.
A primitive ID stream is required for merging. An individual scene row can
use visibility testing, while a dense or sparse range supplies its own count.
Geometry instances with independent streams retain their original order and
repeat the scene ID for each geometry instance.

A change between direct and per-instance visibility splits a group.
Original multi-instance, spline, translucent and instance-frequency inputs
remain separate. `bEnableDynamicInstancing` controls grouping of compatible
commands in both direct and indirect submission. It never splits a native
range. Each unbucketed input keeps its own command. Statistics carry the deformation family and logical count.
Pass setup generates dynamic commands and orders them with cached commands
without reading uploaded GPUScene buffers. The render thread
resolves scene uniforms after upload. Instance setup uses the ordering task
as a prerequisite and validates the instance capacity. Each pass joins
its setup work before destruction.

The renderer calls `FInstanceCullingManager::BeginDeferredCulling` before
base rendering and again before shadows. Each call starts a fresh batch
sequence with the family's queue policy. No pass list is collected.
As in UE 5.8 with `r.DeferredMeshPassSetupTaskSync` enabled, a raster
consumer can bind shared buffers while its setup task is running. The batch
keeps the task and context in binding order. Passes without a culling manager join
their own setup to upload CPU IDs. Missing scene storage selects this direct path.

The first participating context declares both Generic and UnCulled producers.
A later context can use either kernel. Empty bins have one element of backing
storage for each required RDG binding and skip dispatch. This keeps producer
dependencies stable at the cost of small uploads and resource transitions.
A late request for copy-source usage starts a new batch. Each batch starts
its visible and indirect offsets at zero.

Forward sky owns a separate raster pass and direct ID stream when present.
It clears or loads the attachments first. Forward then loads them and uses
its own receiver parameters. Without sky, Forward owns the first load action.
Hybrid sky, water depth, water shading and sorted translucency
each start offsets at zero in a separate stream. A delayed later pass
cannot block GBuffer ID upload. Standalone sky capture prepares all six
face streams before opening the timed breadcrumb. With timing enabled the
capture graph records uploads inline on the same list as the six faces.

`FPassProcessorManager::CreateMeshPassProcessor` returns a processor owned by
the caller. Bind a draw-list context at creation or with `SetDrawListContext`
and keep it alive while building commands. Shader selection and PSO preparation
can use a local processor without a draw-list context. The registry stores
only factories, flags and collector indices.

For cached draws the render thread partitions dirty primitives. Workers
read participation and [current raster inputs](StaticMeshBatchPublication.md#static-command-relevance)
from the owner. Each batch supplies its material proxy and binding.
Each dirty range reads published geometry, writes its primitives' relevance
records and builds private commands. After the parallel loop the same cache task publishes
command slots and state buckets in capture order. Primitive removal, mesh
replacement and scene teardown join the task before changing its sources.
Visibility workers read published commands after the cache task completes.

Each setup task creates a processor for its scene and pass. Cached workers
supply the static owner to `AddMeshBatch` alongside the batch and element mask.
Dynamic workers bind the batch source to the draw-list context.
Each pass [resolves the material](../Materials/MaterialShaderStages.md#atomic-admission)
and determines its render state before `Process` selects shaders and reads
the chosen proxy's uniform cache and the scene's collection buffers.
The pass writer interns the minimal state. Recording applies the active render
targets before binding the full pipeline.

Lighting preparation uses visible material relevance before shader lookup.
Selection counts each logical section once across water depth and shading.
A skipped pass does not imply a uniform or geometry preparation failure.

Bit `i` selects element `i` of the [admitted batch](StaticMeshBatchPublication.md).
The renderer resolves GPUScene data once per batch. Each accepted batch using
dynamic primitive shader data consumes one row, regardless of the number of
elements or passes. Persistent batches use their scene identity. The pass set
keeps the original collector alive through recording so commands can borrow
its buffers. Picking uses one ID range per element. Translucent elements use
individual sort centers.
The dynamic context interns the pipeline once per batch in the shared command
initializer. Each successful element publishes its original section ID
and scene address directly on the visible command. Water depth and shading
remain independently eligible.

`FMeshDrawCommandPassSet` owns one optional pass per
`EMeshPipelinePass` slot. Mutable lookup creates the pass on first use.
Const lookup leaves missing slots empty. Moving the view preserves pass
addresses. Each pass embeds
`FDynamicMeshDrawCommandStorage`, a deque whose elements keep stable addresses
as commands are appended. The draw list context builds commands in that storage
and publishes borrowed pointers on finalization. The pass frame controls both
publication and drawing. Direct, fallback and indirect draws must be recorded
within the owning submission. Keeping a mesh pass alive does not extend the
GPUScene allocation lifetime. Draws select their ID stream from the pass
parameters. Dynamic visible entries borrow the command's binding value.
Each pass dispatches generation and ordering when its inputs are complete.
The culling continuation depends on this task even for a single dynamic
element. Instance setup assigns the visible ID offset. Destruction drains tasks
before releasing inputs.

`FInstanceCullingContext::SetupDrawCommands` visits each visible command once.
It appends instance work in source order and compacts adjacent compatible
commands in place. Each output keeps a bin-local offset. A merged
command retains the leader's primitive ID and combined instance count. HitProxy
keeps commands separate so each primitive can bind its own token.
`Draw` start/count ranges index that final array. Setup counts base-pass
ranges as it emits leaders. Groups never cross base-pass buckets. Each
indirect group keeps its argument index. Submission rejects
missing indirect bindings without drawing the leader as a direct command.

Every nonempty `FParallelMeshDrawCommandPass::Draw` delegates its final
range to `FInstanceCullingContext::SubmitDrawCommands`. A direct command
clears the indirect buffer and advances within the view's instance range. It can use
ordered CPU IDs or generated IDs. RDG orders the vertex and indirect
argument reads after the corresponding producers. A rejected
command contributes every represented source to the rejection count and
leaves later commands eligible. Sorted translucency preserves setup order.
Independent shadow workers record into separate command lists.

Water depth and shading use the same entry point. Each picking command
resolves one source. The HitProxy pass selects a request-owned uniform
for its primitive before submitting the draw. Unmapped primitives write
depth with token zero. Cached commands remain independent of the request.
Overlay geometry records separately.

Views of the same GPUScene in a family graph share one
immutable scene uniform buffer returned by `FGPUScene::Update`.
`FSceneRenderer` owns `SceneUniforms` for the family and registers itself in the
graph blackboard. Family preparation resolves the handle once and passes it to
mesh pass setup through the resolved view resources. Standalone captures supply
their own scene uniform handle for the capture graph. RDG owns the resulting
uniform parameter storage.
Each consuming pass declares its scene and instance ID buffer. RDG enumerates
the primitive, instance and payload SRVs and creates the resource-only RHI
uniform buffer on first use. Each table
entry retains a buffer view with its declared byte offset and size. Shader
reflection maps the table indices to descriptor slots independently for each
stage. RDG installs the declared table in the command list's `Scene` static
slot. Parallel recorders share the immutable table. The RHI applies the
shader's static bindings on the first draw after a pipeline or slot change.
Mesh recording compares only draw uniform bindings in stage order, including
their byte ranges. It submits texture, sampler and view parameters directly.
Each shadow cascade, HitProxy pass and environment capture declares its own
pass resources. RDG tracks the shared ID buffer as `VertexBufferRead`, including
the transition from compute writes. Each recorder selects the generated or
direct range and binds the stream through the ordinary vertex buffer cache.
Indirect draws bind the start of the view slice. The argument record's
`FirstInstance` selects the group within that slice exactly once.
RDG declares the shared argument buffer as `IndirectArgumentRead`.
The recorder bounds each argument index by the published view range.

Mesh submission reports whether all commands succeeded. A failed range
marks parallel recording incomplete without stopping other ranges.
Each indirect group owns one argument even when GPU culling rejects all
its instances. Direct fallback uses the original instance ranges. Graph
capture leaves batch boundaries and buffer usage unchanged.

## Instance Culling Contexts

Each `FParallelMeshDrawCommandPass::DispatchInstanceSetup` chains instance
preparation after command generation and sorting. The pass owns the final
task. `GetMaxNumDraws()` returns an upper bound while setup is pending.
Without a scheduler the pass prepares the same data inline. The graph
identity binds culling resources and prevents repeat dispatch.

The renderer selects the primary Forward, GBuffer or ShadowDepth pass
and directly constructs its move-only `FInstanceCullingContext` with the
view and optional frustum. With indirect draws disabled the context stays
direct without attempting GPU preparation. Otherwise the manager checks
the family's capability snapshot and prepares both kernels once on success.
Unsupported hardware and unavailable resources retain direct submission.
Only successful GPU preparation snapshots a view in RDG.

Standalone capture and
picking dispatch their own pass with merging disabled. Every scheduled entry exclusively
owns its embedded context. Successful dispatch moves the selected value
into the pass once. The graph binding guards against repeat dispatch.
Rejection of a mismatched pass or graph leaves the caller's context intact.
Each visible command carries one eight-byte `FMeshDrawCommandInfo`.
Direct and UnCulled offsets are local to their respective ID lists.
Submission adds each list's base within the view slice.
Indirect offsets index the pass context's argument records. Compaction
moves this information with its leader. Only GPU paths need an RDG work
record. `GPUCullingCommands` counts indirect argument records, independently
of compute group count and actual submitted draws.
Setup emits CPU IDs for direct commands. Capacity fallback happens at
resource resolution, before any command recording.

The ISM component creates an `FInstancedStaticMeshSceneProxy` that inherits
mesh resources, materials and LOD selection from `FStaticMeshSceneProxy`.
Creation and replacement move the same row allocation into the ISM proxy.
The proxy computes aggregate bounds and world transforms during rebuild.
Individual draws traverse authored order. During GPUScene refresh the
packing loop visits stable IDs in order. A fully active ISM with one
winding, including a singleton, publishes `DenseInstanceWinding` on
`FPrimitiveSceneInfo`. This path allocates no groups or runs.
A failed pack breaks a run without renumbering later rows. A packed
row with zero winding forces individual validation.

GPUScene keeps mutable classification data private to each persistent
entry. A nonuniform multi-row allocation uses two 64-bit masks per
64 relative IDs. One bit selects forward or reversed winding. Both
clear means inactive. Both set marks an active zero winding. Padding
bits remain clear. A dense primitive stores only the sign until a delta
requires a subset. Returning to dense, resizing or removing the primitive
releases the masks.

Packing updates only the bits for rows it visits. If no bit changes,
the scene retains the immutable owner. Otherwise the builder counts
active rows and run starts using whole words. It carries the previous
word's high bit across boundaries and joins contiguous fragments when
writing the runs. It never rescans instance records for classification.

`FMeshInstanceGroups` owns a fixed directory of immutable pages. Up
to 256 runs use a single page. Larger selections partition the stable
ID order into pages of 128 relative rows. If an edit touches every
page, the builder publishes one contiguous array instead. Each nonempty
page stores its forward and reversed runs together in one exact-size
allocation. The directory and both winding views share one allocation.

Each run is a pair of inclusive relative indices in GPUScene order.
Publication records the first selected row and the run count for each
winding while building the directory. Empty slices contribute nothing.
A run belongs to the page containing its first row. Its length can
extend across any number of later pages. When page boundaries match,
the builder reuses pages whose input masks stayed valid. It checks
the preceding word because its last bit determines the first start.
It also checks whether a run ends at or beyond the first later changed
word. That word can shorten the run or let it extend. A reused page
shares only its payload. It cannot keep an older directory alive.

Old batches keep their own snapshots and never borrow mutable masks.
Stable IDs and payload follow the normal update paths even when the
selection is unchanged.
An entirely inactive multi-row publication retains two empty views
and allocates no run array. This lets collection skip both windings.

A published range sets `bFetchInstanceCountFromScene` and declares one
winding. An empty selection skips the mesh without a miss or a frame build.
The retained command stores no row address, current count or run page.
`FGPUScenePrimitiveCollector::GetPersistentInstance`
verifies the winding and snapshots `InstanceSceneDataOffset` and
`NumInstanceSceneDataEntries` together. Workers consume that value
without borrowing the scene info. The count overrides the authored draw
count. An ordinary repeated draw still repeats one ID. A dense draw
consumes consecutive IDs beginning at the scene offset.

For a sparse scene range the resolver aliases the current winding group.
A frame provider can also supply explicit relative runs. Both retain the
noncopyable `FMeshInstanceRuns`
view inside the shared owner. Its page span stays valid through
asynchronous setup. Resolution records the validated primitive extent.
When that extent fits, grouping and admission skip the page walk.
A narrower buffer requires exact checks of the selected endpoints.
Culling and direct ID expansion read contiguous page slices in order.
Neither path needs a temporary flat array. A range cannot also name an individual row. A batch cannot request
both a scene count and explicit runs. Replacement leaves earlier snapshots intact. Payload patches
preserve the selection. Offsets are relative to the current primitive
allocation. With inactive rows, persistent range resolution accepts only
a nonempty group from the current publication. An individual ID must
still resolve to an active GPUScene row.

The receiver and directional casters select their own LOD from the shared
publication. Each eligible opaque or masked section can select a dense range
or immutable runs for either winding. Changing a parent transform updates
world winding without republishing signed commands. The current material,
geometry and instance streams determine fallback per section. Sorted
translucency, water and picking expand active rows in authored order.
Disabling `bEnableInstanceRanges` requests the same reference path on both
scene color routes and their cascades. WPO and masking still read each row's
transform and payload. Dynamic providers allocating fresh rows must disable
ranges before delegating collection to ISM.

Only GBuffer tests per-instance visibility. Forward can use indirect
arguments without visibility tests. Ordinary shadow depth keeps
CPU caster selection and uses unculled instance setup. Shadow shaders
that read the mask from scene data can have an empty fragment parameter
layout and still use this path. Indirect setup encodes a dense draw as
one contiguous input range. With direct-only transport or when admission
exceeds capacity, direct submission expands the same dense or sparse
selection in final command order. Prepared triangle totals
include each represented instance.

After `EndInitViews`, the family graph allocates one `FInstanceCullingManager`.
The manager borrows its graph and compute resources. During `BuildFamilyGraph`,
the renderer supplies the family scene parameters to culling contexts
alongside receiver views and directional shadow caster views.
Only the selected mesh pass can generate IDs on the GPU. Other passes
use ordered direct IDs in their own contexts. Setup uses the command's draw
arguments and scene address to choose indirect submission.
Each cascade uses its own context with visibility tests disabled. The existing
CPU caster selection, winding, LOD and depth bias determine the shadow draws.
The pass owns its final command mapping through the last serial or parallel
draw reader. Its destructor joins setup. The recording owner joins workers
before releasing the pass. A context
using generated data is valid for recording only within the creating graph.

As in UE 5.8, the mesh pass embeds its culling context and each merged
batch references that context directly. Receiver and cascade pass sets
keep the passes at stable addresses through packing, upload and recording.
The family graph owns the manager. After execution,
the renderer drains pending setup in each view and cascade before
releasing graph storage. Picking and six-face sky capture drain their own
pass sets after recording. Preparation can fail before the graph is created. A pass must outlive any batch that reads it.

Setup writes the context's own load balancers and indirect arguments.
The context also borrows immutable graph view and scene parameters. Packing
assigns the GPU view index. Direct passes carry empty containers and
no batch reference. Generated passes need no separate work allocation.

UE 5.8 base and shadow passes allocate raster parameters in RDG and pass
the embedded draw parameters through the mesh pass to the culling context.
UE's deferred path binds shared buffers and retains the destination to fill
byte offsets during merging. Its synchronous overload wraps draw parameters
in an instance culling result. Durin has no caller for that separate output.

Durin binds both shared buffers when the consumer registers its graph-owned
draw parameters. Each batch holds the context, its setup task and a reference
to the embedded CPU result. Resource declarations stay fixed. Raster passes
consume the result after resource resolution.

During resource resolution, merge waits for setup, applies capacity limits
and writes the instance and indirect argument byte intervals directly into
the result. An empty interval has zero length. Merge then clears the batch
list. Draw recording resolves native buffers once and gives parallel workers
the published ranges. Standalone direct uploads use their entire ID buffer.

Each view's slice contains the Generic output, UnCulled output and CPU
fallback IDs, in that order. Merge transfers nonempty CPU tails and their
destination offsets to a graph-owned list. One copy pass consumes only
that list. The kernels write disjoint prefixes.
Moving the next view's base past all three regions prevents a later dispatch
from overwriting the preceding view's CPU IDs. No placeholder CPU upload is
needed. An empty copy pass can still cause a resource transition.
Passes known to be CPU-only before batching upload a standalone buffer.

Each view binds one instance ID stream for all draw modes. The visible UAV
covers at most the device storage range. Vertex fetch can also address CPU
IDs beyond that range. A context that cannot fit its generated work uses
the same stream layout with the IDs expanded on the CPU.

The context keeps the initial indirect arguments. Compute passes consume
the merged buffers and group counts without writing back to contexts.
Setup validates scene IDs and uses the same bucket boundaries as CPU
instancing. An eligible unbucketed draw receives its own indirect argument.
Dense or sparse ISM ranges within that draw share the argument. Intervening
draws with a different or missing bucket split runs.
Direct grouping uses the graph's allocated instance count. Culling also
bounds indices and ranges by the instance SRV size. The Generic kernel binds the family
graph's instance SRV.

Forward, GBuffer and ShadowDepth collect setup statistics independently.
Cascade consumers declare ID streams before the shared shadow timing
interval. The manager groups consecutive participating contexts from the same
family and pass. Unlike UE's uniform buffer view path, Durin uses structured
storage and must respect each device's storage range for every binding.
At buffer resolution the merged context waits for each setup task in
binding order and checks actual instance, item, argument, view and group
counts using 64-bit arithmetic. Each view rounds up the two 64-lane
group counts independently. If adding a view would exceed a storage,
packed item or wrapped dispatch limit, the view expands its packed ranges
and ordered singletons into the CPU upload. Previously accepted views
keep their GPU work. The indirect records still supply the original
instance bases for direct submission. A view that exceeds the remaining
32-bit RDG byte address space fails submission before any offsets wrap.

RenderCore's `FComputeShaderUtils::GetGroupCountWrapped` keeps a linear
dispatch while it fits X. Above that limit, groups wrap into rows of 128.
If those rows exceed Y, each layer contains 128 rows. The manager snapshots
all three device limits and supplies the derived group capacity to the merge.
At recording each populated bin derives its wrapped dimensions from the
final group count and binds that count in a 16-byte uniform.
The [ordinary payload](../Shaders/ShaderParameters.md) leaves the registered
graph parameters unchanged. Both kernels recover the linear
batch index and reject padding before reading headers or entering barriers.
Padding consumes no item, batch or visible storage. Dispatch constants
are per pass.

UE 5.8 creates a deferred context up front and calls `ProcessBatched` from
RDG callbacks. Durin creates its first batch on demand so phases without
participating consumers incur no culling resource cost. RDG resolves buffer sizes in declaration order.
The visible buffer's size callback visits batches once in binding order.
After each setup completes, it checks capacity before transferring ownership.
For admitted work it rebases headers, appends views and initial arguments,
and moves each nonempty item allocation into the corresponding bin.
Fallback consumes the original allocations locally. Waiting here lets pass
setup run in parallel and keeps the batch list stable during the merge.

Each bin hands its ordered segments to the [upload payload](../RHI/RHIResourceViewsAndTransfers.md)
without revisiting the contexts. The payload owns the allocations until
replay or cancellation. The backend copies Generic packed items and encodes
UnCulled scene IDs directly into one contiguous GPU table per populated bin.
Per-view instance counts determine raster ranges.
The merged view table uses the same base indices as the draw parameters.
Within each view, `Generic` uses the prefix for indirect draws and
`UnCulled` writes directly into the remaining slots in draw order. Only
`Generic` consumes indirect arguments.
Draw offsets are relative to the receiver or cascade slice. With visibility tests disabled, setup
fills indirect instance counts from the admitted ranges. The shader writes
both intervals in order.

Each pass context contains two load balancers. The Generic
builder splits ranges at batch boundaries and coalesces adjacent rows
with the same payload inside a batch. An explicit run remains Generic
even when it contains one row. UnCulled retains one ID per eligible direct source and
derives batch headers from the count. Adjacent IDs still occupy separate lanes. Neither builder
reads another view's state.

An item stores a 25-bit GPUScene offset, a seven-bit length, a 26-bit
argument index and a six-bit lane prefix. A local batch packs the first
item and item count into 25 and seven bits. Merge rebases the first item
without modifying Generic items. UnCulled generates the length of one,
zero argument and local lane prefix directly in mapped upload storage.
Each view restarts its prefix even after a partial group.
A Generic batch records a view
index. The view supplies the first batch and output offsets. The fourth
component of the low origin is a visibility switch, so no floating-point
instance count is needed. An UnCulled
batch records its absolute output base so it needs no view lookup.
No encoding task depends on another view. Offsets outside the packed
range take the direct path. Merging checks the combined packed item span.

The Generic shader reads one item directly for a uniform batch or one per lane
for 64 singletons. Two or three items use a short search. Larger mixed
batches distribute item indices by a group-shared prefix maximum. Padding
lanes participate in barriers before checking the item length. Only
visibility-tested lanes decode the 18-float4 instance ABI and high/low
origins.

Setup selects direct submission for unavailable resources, unrepresentable
view parameters and groups outside encoding limits. RDG establishes
producer dependencies for both GPU modes. A failed submission never
retries a draw during recording.

Each packed item costs eight bytes, each visible ID slot four bytes, each
merged batch header eight bytes and each indexed argument 20 bytes.
Only populated bins dispatch. The UnCulled shader binds
items, batches, dispatch constants and the shared visible UAV. Each lane checks the batch
length before reading its item. A pure UnCulled submission needs only
placeholder storage for the unused Generic bin. Transient charges
exclude scene attribute capacity. Additional
views in the same submission share the attribute upload. Instance visibility tests remain
disabled by default. See the
[GPUScene plan](../../../Plans/Archive/2026-12/UEAlignedGPUScene.md).

## Update and memory observations

`FGPUScene::GetStatistics()` is render-thread only.
`CapacityBytes` counts the current three native attribute buffers.
It excludes retired storage, scene metadata and transient staging.
`CPUInstanceTransformPacks` counts explicit persistent instance packing attempts,
including rows that become inactive. It excludes implicit and dynamic rows.
`CPUPrimitiveUpdateVisits` counts live primitive refreshes.

## Retirement and Recovery

Persistent and dynamic instances share an allocator. Release keeps free
spans ordered and merges adjacent neighbors. Allocation takes the first
sufficient span or extends the array, reusing any free tail. The dynamic
context returns its instance spans together after recording or a preparation failure.
Submissions can reuse logical slots before GPU completion.

GPUScene uses device-local buffers. An overwrite is an RDG transfer or compute write
on the graphics queue. The preceding graph joins asynchronous compute into
its graphics epilogue. Vulkan buffer barriers order access to overlapping
ranges across ordered submissions. This assumes all readers declare their
access and uploads use the ordered command stream. Unordered native writes
and CPU overwrites of mapped storage are outside this contract.

RHI references and backend retirement protect physical allocations through
GPU use. `ReleaseRHI` drops the scene buffers
and schedules reconstruction from live proxies. Dynamic contexts
retain GPUScene independently of FScene. Game-thread context destruction queues
range release while render-command admission is running.
Scene teardown unregisters membership and releases its reference. Contexts keep
shared allocation storage alive and recorded commands retain native references.

## Related Contracts

- [Scene representation](SceneRepresentation.md)
- [Material custom data](../Materials/MaterialCustomData.md)
- [Frame preparation](../Pipeline/RendererFramePreparation.md)
- [Resource lifecycle](../Pipeline/RenderResourceLifecycle.md)
- [Buffer views and ordered writes](../RHI/RHIResourceViewsAndTransfers.md)

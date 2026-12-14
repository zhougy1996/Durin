# Persistent GPU Scene Storage

Summary: Define scene-owned Primitive and Instance records, incremental uploads, selected-instance shader access and allocation retirement.
Modules: RenderCore, Engine, Renderer
Last reviewed: 2026-12-14

## Scope and Ownership

`FScene` owns one `FGPUScene`, registered as a render resource. Membership,
CPU mirrors and dirty requests are independent of view visibility. Built-in Local and Spline factories consume these records in direct and indirect
Forward, GBuffer, shadow and HitProxy drawing. GPU culling is independent of
scene-data access. Unsupported factories retain the explicit `FMeshFallbackPrimitiveUniform`
contract through sparse `FallbackPrimitiveUniforms`; supported scene meshes
allocate no per-view Primitive uniform array. CPU command merging uses ordered compatible runs. Pass-local GPU culling reads the same packed attributes directly.

`FPrimitiveSceneInfo` stores `GPUSceneHandle`, `GetPersistentIndex()`,
`InstanceSceneDataOffset`, `NumInstanceSceneDataEntries` and
`InstancePayloadDataOffset`. Component IDs, persistent GPU Primitive indices
and CPU scene-vector indices are separate identities. CPU handles include a
generation to reject stale updates. Instance GPU addresses can change when
their range moves; stable nonzero `FPrimitiveInstanceId` values remain scoped
to a Primitive.

`FPrimitiveSceneInfo::GetIndex()` returns the current CPU `PackedIndex`.
It addresses matching entries in `Primitives`, `PrimitiveBounds` and
`PrimitiveFlagsCompact`. Removal fills the gap with the last entry and updates
the moved primitive's index. Reacquire the index after membership changes.
Draw ordering uses explicit sort keys, independent of packed storage order.

`FPersistentPrimitiveIndex` follows UE's scene-scoped index contract: it survives
packed scene-list movement during a Primitive's lifetime, but removal permits
slot reuse. It carries no public generation and is not a permanent object ID.
`FGPUScene::GetPrimitiveSceneInfo` resolves the current occupant on the render
thread. Existing internal generation-bearing handles protect retained selections
and update requests; they do not change the public index representation.

`FInstanceSceneDataBuffers` is immutable once published through a const shared
owner. StaticMesh proxies derive it from the validated full instance snapshot.
Null means one identity instance; non-null empty means zero instances. Shared
numeric/source values live in RenderCore without Engine-object dependencies.
Component APIs retain the existing uint32 IDs and complete snapshots.

## Values and Packing

`FPrimitiveUniformShaderParametersBuilder` validates affine finite transforms,
invertibility, finite float transport and custom channels. Its result is the
packed `FPrimitiveSceneShaderData` upload record. Default instances and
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

Renderer sorts source instances by stable ID. Reordering snapshots produces
no uploads; changed channels patch their own payload. Component transforms can
dirty all composed instances. Split origins, normal/inverse semantics, aggregate
component LOD and conservative authored WPO bounds remain unchanged.

## Update Transactions

Scene Add/Remove/Transform/CustomData/Instance and Spline bounds commands feed
`RequestGPUSceneUpdate`. Requests coalesce before mirror refresh. Removal wins
over pending source work. SceneInfo validates its generation-checked source
reference before calling `AddPrimitiveToUpdate(FPersistentPrimitiveIndex, DirtyState)`.
The deduplicated `PrimitivesToUpdate` queue stamps each entry's generation;
removal/reuse cannot apply a queued request to another primitive. CPU refresh
visits queued entries only, including updates admitted between collector phases.
Packed Primitive/Instance/payload dirty membership uses sparse index lists.
Upload sorts only those indices to coalesce adjacent patches, and successful
commit clears only their membership. IsDirty is a constant-time queue check.
Growth and recovery remain full-initialization exceptions; failed or abandoned
transactions retain the sparse lists for retry. Each transaction has a scene revision and resource
generation. `Update` imports or creates three buffers and queues dirty byte
ranges; adjacent dirty records coalesce. Allocation/growth uploads initialized
geometric capacity from CPU mirrors, including zero padding. This full upload
is an explicit exception to dirty-record scaling.

Keep the scene alive through execution and use the `FGPUSceneUpdateResult` to
call `CompleteUpdate` on the builder that prepared it. Graph allocation retains
the transaction and its extraction destinations. Destroying a graph without
completion abandons its update even when the caller still holds the result.
Source mutation follows completion or abandonment. Only successful RDG execution
with matching resource generation acknowledges dirty data. Submission failure
follows the terminal RHI contract.

Non-compilation execution failure discards committed native buffers and marks
all mirrors dirty before retry. A potentially recorded prefix must not retain
unknown access state or grant allocation reuse. Rejected compilation preserves
the previous committed buffers because it cannot have recorded any writes.

Family preparation collects all views and shadow cascades before recording the
scene revision in the family graph. Mesh commands bind the candidate native
buffers during setup. RDG orders attribute and instance ID writes before their
graphics and compute readers. Views sharing a scene reuse its attribute update.
The renderer publishes persistent buffers and acknowledges dirty records after
successful graph execution. Each view retains its own direct and compacted ID
lists, with immutable content reuse across compatible submissions.

## Shader Access and Submission

`SceneData.slang` decodes the packed ABI through `GetPrimitiveData`,
`GetInstanceSceneData` and `GetMaterialPrimitiveData`. The material adapter combines
Primitive custom channels with the selected Instance transform, bounds and payload.
Named owner parameters contain Primitive words, Instance words, payload words
and uint Instance IDs. Attribute buffer stride is 16 bytes. Compiler reflection
and accepted product maps own descriptor locations; scene/material lifetime
selection uses metadata scope. Instance-ID replacement retains its accepted location.

`FGPUSceneShaderParameters` borrows native ranges. `FGPUScene::GetShaderParameters(Graph)`
returns that graph's active update parameters, or registers the last committed
buffers, counts and generation outside the update. Another graph never receives
pending handles or uncommitted CPU counts. Graph allocations retain update and
instance ID upload state, and clear its builder association at destruction.
Retained `FGPUSceneBufferSet` snapshots hold counted native buffers and per-submission
instance ID streams. Registration is scoped to the
receiving graph. Growth, abandonment and scene release cannot replace a retained
snapshot's buffers. Builder handles never enter cached commands.
The consuming owner still reports terminal completion through `RegisterGraphUse`.

Each resolved view retains one scene-buffer/direct-ID domain, validated during
`SetupMeshDrawCommands`; equivalent wrappers may share it, while conflicting
attribute or direct-ID buffers reject preparation. Its
`GetInstanceCullingDrawParams(Graph, SceneUniformBuffer, DrawParams)` supplies the common `Scene`
parameters plus optional direct/dynamic instance-ID buffers, preserving any
culling-produced ID/indirect buffers and byte offsets in `DrawParams`.
`FInstanceCullingDrawParams` is the shared dependency block for direct, instanced
and indirect mesh passes. Scene attributes and all ID streams share the same
external-registration contract. `FVisibleMeshDrawCommand::SubmitDraw` selects the
command's direct/CPU-compacted IDs and logical offset for fallback draws; only an
admitted indirect override selects generated IDs and byte offsets. Mixed batches
retain both dependencies; culling does not erase fallback streams.

Imports validate external entrance/final access contracts on every call. Empty
optional resources declare no use; aliased fields remain truthful declarations,
and RDG combines compatible read access within the consuming pass. Shadow
features retain per-cascade draw-parameter snapshots because independently
prepared domains may own distinct buffers. There is no generic view/cascade
capacity limit, and translucent consumers declare their scene resources explicitly.

Providers select `EPrimitiveIdMode` on each batch: built-in StaticMesh/Spline
publication uses `PrimID_FromPrimitiveSceneInfo`; extension batches default to
`PrimID_DynamicPrimitiveShaderData`. A persistent reference consists of the
collected `PersistentPrimitiveIndex` and explicit stable `InstanceSceneDataId`,
independent of the source cache's `BatchId`. Providers opting into persistent
access must publish the same transform, bounds and custom channels in their scene
snapshot. Submission resolves that reference after scene update; missing records
fail admission rather than inferring dynamic data. There is no per-view attribute
repacking/comparison or ComponentId lookup map. Standalone HitProxy explicitly
supplies no scene and uses scoped records.

`FGPUSceneDynamicContext` allocates dynamic Primitive/Instance ranges in the same
GPUScene as persistent records. A submission commits updates with an explicit
RDG allocator, then snapshots the final buffers after any growth. Standalone
consumers create a transient GPUScene through the same allocation/upload path.
One scene submission retains a shared context across receiver and shadow views.
The unified resource phase publishes that context into each resolved view only
after a successful shared upload. Binding preparation requires the resolved
context, matching primitive count and uploaded buffer-set ownership; it never
collects or uploads missing GPUScene data. Unsupported-factory empty entries
remain valid. Shadow depth passes supply no placeholder lighting uniform.
The context concatenates their direct instance-ID lists into one upload and
assigns each primitive an offset in that shared list. Scene-owned ID buffers use
counted immutable leases: identical contents may be shared while reads are in
flight; different contents overwrite capacity only after all CPU leases are
released and the last consuming graph completes. Unpublished/failed use never
authorizes overwrite. Retained native ID capacity is bounded to 4 MiB and 32
entries per scene; excess uploads remain submission-owned. ReleaseRHI clears
the retained pool. Standalone requests preserve independent scene domains.
`FGPUScenePrimitiveCollector` is a stack-owned generic collector. `Add` accepts
an immutable dynamic record or a persistent primitive/instance selector plus an
instance count, returning a collector-local index. Argument-free `Commit()`
resolves those sources and publishes their selections; `GetPrimitiveData(index)`
is valid only after successful commit. Counts repeat the selected ID for existing
multi-instance geometry, preserving the current shader ABI. Missing persistent
selectors and ID-count overflow fail before dynamic allocation or ID publication.
Persistent `Add` captures the current scene's existing internal source handle on
the render thread. `Commit` validates that captured source before resolving its
stable Instance ID, rejecting removal or slot reuse between the two calls.
The StaticMesh adapter also rejects stale or foreign prepared SceneInfo references.
Callers do not supply an additional generation argument or public identity type.

Sharing a dynamic record reuses its allocation; distinct records remain distinct
even when their transported bytes match. A changed record is a new identity.
DynamicContext owns this shared allocation identity and the concatenated upload.
Buffer sets directly retain DynamicContext; the context tracks pending buffer
sets weakly. Collectors may be destroyed before upload, and dropping the last
buffer/context owner releases the scope without a collector/context ownership cycle.

`CollectGPUScenePrimitives` is the StaticMesh preparation adapter. It owns factory
eligibility, hardware-instance counts, persistent/dynamic source selection,
fallback record creation and projection into the prepared primitive order. Neither
the collector nor DynamicContext receives a prepared StaticMesh view.
Receiver and cascade collectors share a per-view context. All family collectors
commit before the first upload, so dynamic ranges can grow before the scene
revision is frozen. `UpdateCPUData` refreshes membership and ID lookup.
Standalone picking uses the immediate upload adapter for its native draw path.
Factories opt in through `SupportsGPUScene`; unsupported factories retain uniform access.
The collector creates a direct ID list, repeating the selected ID for existing multi-instance
geometry. `InstanceIdOffset` overrides emitted `FirstInstance`; source draw
arguments stay unchanged. Both direct and indirect vertices index the ID list
with `SV_InstanceID + SV_StartInstanceLocation`. Fragments needing object-space
data receive a flat selected Instance ID; referenced custom channels can remain
flat slot varyings. Standalone HitProxy uses scoped records and retains its
per-draw picking uniform.

## CPU Dynamic Instancing

`FMeshDrawCommand::MatchesForDynamicInstancing` compares effective pipeline,
shader/layout/declaration, geometry, streams and bindings. The uint32
`GetDynamicInstancingHash` only narrows candidates; full equality remains required.
Wrapper addresses do not establish compatibility. Cached commands may share a
storage-scoped state bucket and canonical command/pipeline, while every primitive
retains independent `FCachedMeshDrawCommandInfo` invalidation metadata. Dynamic
commands use effective-state comparison. Frame bindings, scene buffers and bias
must also match. The view family keeps the scene cache read-only from the end of
static command updates through culling and parallel recording.

Each mesh draw command owns its `CachedPipelineId` and stable shader bindings.
Each prepared section represents one batch element. The processor collects
its vertex factory and material bindings directly into the command. Each
shader stage also stores the reflected locations of its pass parameters.
The command contains no per-view resource values. Mesh passes declare the
RDG `View` uniform buffer for `MaterialView` constants and the `WaterData` SRV.
Views in a family share the imported water table. When no zone is registered,
the renderer reuses a zero-body buffer. Forward geometry, sky, sorted
translucency and water share the receiver view. GBuffer always enables the
lighting flags, so it uses a separate buffer when the receiver is unlit.
Each shadow cascade uses its caster view. Hit proxies use the picking view.
Sky capture binds a separate view for each cube face.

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
Native draws also borrow their GPU Scene buffer set for the duration of
recording. Graph draws use the declared scene table. Instance culling and
direct submission use the same pass resources, including fallback draws.
HitProxy commands keep the picking ID in their draw-level fragment bindings.
The skydome submits a self-contained command with projection push constants.
Recording and submission can outlive the preparation object. Cached draws
retain matching material preparation data for subsequent frames.
Dynamic commands are built through a draw-list context.

Mesh preparation produces `FMeshPassShaderBindings` by value. A retained
lookup combines the stored draw's material bindings and selection with the
canonical command's pipeline ID. The ID identifies native shaders, vertex
declaration, pipeline layout and fixed graphics state. Static buckets also
distinguish pass, factory, layout, vertex factory pass and color output count.
Dynamic instancing compares the pipeline ID and effective draw state within
the pass. Commands carry no material selection key.

Serial submission and parallel pipeline requests use `ApplyCachedRenderTargets`
to complete the graphics initializer from the active render pass. Precache uses
the pass's declared targets. The graphics PSO key includes attachment formats,
sample count, resolve presence and depth read-only state. Load and store actions
and resource transitions belong to the render pass.

The scene cache owns a table of state buckets. Each bucket stores one draw
and counts the source entries that use it. Hash lookup narrows the candidates
to compare for matching selection and draw state. Removing the last source
erases the hash entry, destroys the bucket and makes its ID reusable.
Commands ineligible for sharing live directly under their source entry
with `StateBucketId == INDEX_NONE`. Both paths keep `CommandIndex` as the
source slot for validation and invalidation.

`FindCachedCommand` validates the owner, keys and optional input before returning
the source metadata. A failed lookup leaves the material output untouched.
Only batches published through `DrawStaticElements` can own scene command slots.
Batches from `CollectMeshBatches` use frame-local commands even when they reference
persistent GPUScene instance data. They remain eligible for instancing and culling.

Each cache entry stores `FCachedMeshDrawCommandInfo` by value. Its command index,
state bucket ID and mesh pass are local to one scene and one read phase.
A later update can reuse all three values. New views look up the current
primitive, static batch list and pass variant before using any index.

The scene publishes dirty static commands once before view-family collection.
Final selection resolves each cache hit to a borrowed command pointer. The pass
stores it directly in `FVisibleMeshDrawCommand` for compaction and recording.
Selection can queue a static mesh update for a later family. Resource
preparation and nested sky capture also borrow published commands. The render
thread joins parallel recording before processing the next scene update or
releasing the cache.

`SetupMeshDrawCommands` runs after final mesh batch admission. It compacts compatible
Local opaque/masked draws, uploads packed instance IDs and stores source mapping
on each pass. Original multi-instance, Spline, translucent and instance-frequency
inputs remain separate. `bEnableDynamicInstancing` independently controls this CPU
compaction. Source counts distinguish logical draws from actual native submissions.
Visible commands retain source ranges and submission overrides, never scene-domain
owners, preparation eligibility flags or borrowed CPU instance-ID spans.
BuildMeshDrawCommandCullingPayloads creates generic source-indexed preparation
records on demand. Culling Setup consumes them synchronously; neither final
commands nor contexts retain those preparation records or spans. CPU compaction uses source ranges to build the merged ID upload.

`FMeshPassProcessor` binds its draw-list context through CreateMeshPassProcessor
or SetDrawListContext. AddMeshBatch selects eligible static mesh elements.
Processors and contexts are reused per pass and build destination. Contexts
reference the destination storage and output lists for the build. AddCommand selects writable
build storage: dynamic contexts append a stable frame command, while cached contexts
reuse the single-command initializer before state bucketing. FinalizeCommand
publishes the stored dynamic command without moving it again, or deduplicates and
publishes the cached command. Only finalize a command returned by the same context,
once; only FinalizeCommand marks the command complete. SetDrawParameters prepares
geometry without finalizing; AddCommand starts an unfinished build even when seeded
from a completed command. Published commands are immutable. Failed builds publish
nothing, and unfinished dynamic entries expire with frame storage. Callers keep a
context alive across processor use, with no reverse binding or destructor
detach protocol. Shared prototypes serve read-only selection/PSO preparation and
never receive build contexts.

During preparation, each `FResolvedMeshDrawRecord` stores its first set of
shader bindings inline. Additional passes share a contiguous array in
`EMeshPipelinePass` order. The renderer completes this array before selecting
commands. Single-layer water prepares depth first but visits shading first.

`FResolvedStaticMeshView` exclusively owns one optional pass per
`EMeshPipelinePass` slot. Mutable lookup creates the pass on first use.
Const lookup leaves missing slots empty. Moving the view preserves pass
addresses. Each pass embeds
`FDynamicMeshDrawCommandStorage`, a deque whose elements keep stable addresses
as commands are appended. The draw list context builds commands in that storage
and publishes borrowed pointers on finalization. The pass frame controls both
publication and drawing. Each pass also retains distinct
scene buffer-set owners and its merged instance-ID buffer once, preserving dynamic
allocation leases across direct drawing and failed-culling fallback. Dynamic
visible entries borrow the command's binding value. Nonempty passes must be
finalized before culling setup. Empty passes can be sealed there. Setup occurs once, and late publication is rejected.

`FInstanceCullingContext::SetupDrawCommands` compacts admitted GPU groups in the
visible array. Exactly one submission-info entry corresponds to each final command;
`Draw` start/count ranges index that final array. Source lookup and base-pass ranges
are rebuilt after compaction; groups never cross base-pass buckets. Merging multiple
commands retains scoped original sources for failed-dispatch fallback. Already
CPU-compacted singleton groups need no source copies. Invalidated sources reject
the GPU group before native submission.

`FParallelMeshDrawCommandPass::Draw` borrows the prepared span and delegates to its
owned culling context when present. Direct, CPU-instanced and indirect paths use
the same retained command. A rejected command does not suppress later commands.
Sorted translucency preserves its prepared order. Draw is serial within the supplied
command list; independent worker shadow recording owns separate lists.

Views prepared for the same GPUScene snapshot in a family graph share one
immutable scene uniform buffer through `SceneUniforms.GetBuffer(GraphBuilder)`.
`FSceneRenderer` owns `SceneUniforms` for the family and registers itself in the
graph blackboard. Family preparation resolves the handle once and passes it to
mesh pass setup through the resolved view resources. Standalone captures supply
their own scene uniform handle for the capture graph. RDG owns the resulting
uniform parameter storage.
Each consuming pass declares its scene and selected ID streams. RDG enumerates
the primitive, instance and payload SRVs and creates the resource-only RHI
uniform buffer on first use. Each table
entry retains a buffer view with its declared byte offset and size. Shader
reflection maps the table indices to descriptor slots independently for each
stage. RDG installs the declared table in the command list's `Scene` static
slot. Parallel recorders share the immutable table. The mesh state cache
compares the uniform buffer and member index at each descriptor location,
including transitions between native and graph bindings. Each shadow cascade uses its own
pass declarations. Hit proxies and environment captures prepare native
descriptor ranges. Each recording batch binds the declared direct, CPU-compacted or GPU-generated
ID uniform buffer to its command list's `InstanceCulling` static slot on first
use and whenever the ID view changes. Binding a UB resets its offset to zero.
Each draw checks its ID range and sets the byte offset relative to that SRV.
Each RHI shader owns an immutable instance ID mapping derived from its compiled
reflection. The shader and the RDG ID uniform buffer share the declaration in
`Material/InstanceCullingStaticSlot.inl`. Compiled shaders and shader caches
carry the expected layout ID independently of descriptor set and binding.
Before recording a direct or indirect draw, RHI checks the bound UB's complete
layout against the stage's expected ID and reports both IDs on a mismatch.
It applies the current list's slot to the stages used by the bound graphics PSO. It binds the aligned
storage descriptor and writes the residual byte offset to the draw uniform.
Native draws use the geometry's first instance. For indirect draws, the argument record's first instance
locates the compute output group and contributes once to the draw's byte
offset. Each parallel recorder owns its slot and inherits the parent pass declarations until the command lists join. The indexed argument byte range
remains an explicit `IndirectArgumentRead` and must contain the complete record.

`FMeshDrawCommandPassResult` carries functional completion, source outcomes and
native/indirect submission counts. Optional detail belongs to
`FMeshDrawCommandStatsManager`: named CPU-draw/GPU-visibility requests allocate
pass blocks only on demand. A RenderView statistics output requests CPU detail;
a telemetry observer additionally requests GPU visibility. `DrawData` records
source/count/outcome facts for feature-owned classification and reduction.
Rendering decisions never depend on these observations.

`QueueDrawRDGIndirectArgsReadback` owns the typed rooted copy pass and query.
Features provide the indirect range and completion predicate; telemetry retains a
const result handle that may outlive the manager. Each statistics query represents
one observation and owns its readback directly. Observers receive only GetState
and GetCounts; transport mutation belongs to the statistics manager. RHI-object
reuse does not reuse an already parsed query. Failed
submission cancels the observation. Ready bytes are parsed between Lock/Unlock with exact shape/count
validation. RHI owns staging capacity/retirement; observations never wait for GPU.
See [buffer readback](../RHI/RHIResourceViewsAndTransfers.md#asynchronous-gpu-buffer-readback).

## Instance Culling Contexts

Resource preparation freezes the GBuffer's EInstanceCullingMode as Disabled,
Unsupported, ResourcesUnavailable or Enabled. Only Enabled enters culling setup.
Shader/PSO unavailability therefore creates no culling context, compacted GPU
groups, candidate/argument buffers or visibility readback. Graph construction
consumes the frozen decision and never retries resource creation. Pass/context
setup accepts admitted work only; it does not repeat requested/capability policy.

The ISM component creates an `FInstancedStaticMeshSceneProxy` that inherits
mesh resources, materials and LOD selection from `FStaticMeshSceneProxy`.
The ISM proxy owns the instance snapshot, aggregate bounds and winding runs.
Scene instance updates target that proxy, and GPUScene reads its snapshot
through the primitive scene proxy interface. An empty ISM snapshot supplies
zero instances. GPUScene supplies the implicit single instance for an
ordinary static mesh.

The deferred receiver can collect an opaque indexed ISM LOD as one mesh batch
per winding when GPU culling and dynamic instancing are enabled. Its sections
share a draw per compatible material and instance run set. The proxy prepares
these runs from stable instance IDs when the instance snapshot changes. GPUScene
resolves the beginning of each run in the current allocation. Draw preparation
consumes those ranges together with the per-submission ID stream used by direct
fallback. LODs with other material routes or native instance streams use
individual batch collection.

The render graph allocates one `FInstanceCullingManager` before `InitViews`.
The manager borrows the renderer's `SceneUniforms` and the graph's prepared
compute state. `InitViews` registers eligible views and passes their IDs to
GBuffer. Resource-only preparation checks shaders and precaches the pipeline
through the same preparation code without creating a manager. Graph passes
retain their contexts through recording.
Setup validates scene IDs and admits complete consecutive runs by effective
command, scene buffers, bindings and bias. Intervening incompatible
commands split runs; a context rejects foreign scene-buffer domains.

GBuffer queues admitted culling contexts during family graph setup.
`EndDeferredCulling` merges compatible work before the raster passes declare
their input ranges. A batch uses one instance-data buffer and one queue policy
and shares its run, workgroup, visible-ID and indirect-argument buffers. Each
draw consumes its own indirect-argument range and visible-ID offset. Single
contexts use the same compute shader and buffer layout.

Each eight-byte run records a first GPUScene instance, a view-local candidate
offset and an argument index. The CPU coalesces adjacent ranges for the same
argument and records the runs intersecting each 64-lane workgroup. The shader
finds the run for its lane and derives the instance ID by adding the lane's
offset within the run. It then decodes the 18-float4 instance ABI and high/low
origins for culling. Per-view telemetry counts logical candidates separately
from the run, workgroup and output buffer bytes.

Statistics distinguish policy-disabled, unsupported, resources-unavailable,
no-eligible-group and dispatch-failure views. GPUCullingDirectDraws counts actual
local direct submissions in requested-culling views, including normal routing;
it is not an error count. No aggregate fallback counter aliases those reasons.

Only successful dispatch enables indirect selection. Pre-dispatch failure uses
complete original direct/CPU-instanced draws. Abandoned, rejected or allocation-
failed graphs publish no GPU completion. Retry uses a fresh context/builder;
post-recording submission failure is terminal and never redraws late.

Candidate IDs and visible IDs cost 12 bytes per instance; indexed arguments cost
20 bytes per group. These transient charges exclude scene attribute capacity,
which is observed once per referenced scene/view. Additional views do not upload
unchanged attributes. The default-disabled GBuffer policy and 64-candidate floor
remain unchanged; remaining qualification is tracked in the
[GPUScene plan](../../../Plans/Archive/2026-12/UEAlignedGPUScene.md).

## Update and memory observations

`FGPUScene::GetStatistics()` is render-thread only. `UploadBytes`, `UploadRanges`
and `BufferRebuilds` accumulate successfully admitted update transactions;
failed/canceled/abandoned updates do not increase those committed counters.
`CapacityBytes` counts the current three native attribute buffers and
`MirrorCapacityBytes` counts capacity of the corresponding CPU attribute vectors.
They exclude historical generations awaiting retirement, allocator overhead,
lookup maps, geometry, pass attachments and transient ID/argument storage. They
are capacity observations, not total GPU residency or per-view traffic. Snapshot
differences cover submitted uploads and allow
camera-only/additional-view zero-upload checks independently of uniform counters.
`InstanceIdBufferCreates`, `InstanceIdBufferReuses` and `InstanceIdUploadBytes`
separately count admitted ID allocations, immutable/storage reuse and recorded
ID writes; unlike attribute transaction counters they describe recording, not
successful graph completion. `InstanceIdCapacityBytes` counts retained native
ID-pool capacity and is separate from the three attribute buffers.
`CPUPrimitiveUpdateVisits` counts queue entries visited, including stale entries
discarded after removal. `UpdateQueueCapacityBytes` reports retained membership
bits, dirty index vectors, and primitive update/scratch queue capacity. This is
additional CPU storage, excluded from MirrorCapacityBytes; allocator/node overhead
and per-primitive source membership arrays remain excluded.

## Retirement and Recovery

`FRDGBuilder::GetGPUCompletion()` exposes a successful terminal graph join,
covering every using queue; it is absent before success. Free Primitive slots
and Instance ranges wait for the last using graph to complete. Submitted,
canceled and failed signals do not authorize reuse. Existing counted RHI
bindings and backend retirement retain replaced native allocations.

`ReleaseRHI` drops committed buffers, increments resource generation and marks
all mirrors dirty for reconstruction. Old-device retirement prerequisites are
cleared only at this ordered resource-release boundary. Source mirrors survive.
Dynamic allocation leases retain GPUScene independently of FScene. Frame and
graph storage retain these leases, and terminal drawing-graph use determines
range retirement. Release during an unfinished upload is deferred until that
transaction commits or is abandoned. Freed slots retain unreferenced contents
without clearing uploads; reuse waits for the last GPU use. Game-thread lease
destruction queues range release while render-command admission is running.
Scene teardown unregisters membership and releases its reference; leases keep
shared allocation storage alive and recorded commands retain native references.

## Related Contracts

- [Scene representation](SceneRepresentation.md)
- [Material custom data](../Materials/MaterialCustomData.md)
- [Frame preparation](../Pipeline/RendererFramePreparation.md)
- [Resource lifecycle](../Pipeline/RenderResourceLifecycle.md)
- [Buffer views and ordered writes](../RHI/RHIResourceViewsAndTransfers.md)

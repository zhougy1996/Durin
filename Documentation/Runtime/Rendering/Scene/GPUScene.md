# Persistent GPU Scene Storage

Summary: Define scene-owned Primitive and Instance records, incremental uploads, selected-instance shader access and allocation retirement.
Modules: RenderCore, Engine, Renderer
Last reviewed: 2026-12-20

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

The proxy owns [instance scene buffers](../../../../Engine/Source/Runtime/Engine/Public/Rendering/InstanceSceneDataBuffers.h).
`GetInstanceSceneDataBuffers()` lends a const pointer for synchronous use under
the proxy's lifetime and thread rules. Null selects one implicit instance.
A present buffer with zero rows selects none. Never retain a pointer, span
or row reference across replacement or proxy destruction. Prepared batches
copy channel values and retain their own shared immutable runs.

The [ISM component](../Materials/MaterialCustomData.md#stable-staticmesh-instances)
submits either a move-only `FStaticMeshRenderInstances` replacement or a
batch of `FInstanceCustomDataUpdate` rows at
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

The render owner sorts one index array by stable ID per replacement. GPUScene
reads rows through `GetByRelativeId` in that order and records IDs alongside
packing for later range lookup. Reordering alone preserves offsets and causes
no uploads. Instance channel changes patch their payload. Primitive channel
changes patch the custom words in the CPU record without rebuilding the
transform. Component transforms can dirty all composed instances. Split origins,
normal/inverse semantics, aggregate
component LOD and conservative authored WPO bounds remain unchanged.

## Update Transactions

`UpdateAllPrimitiveSceneInfos` applies membership and transform changes to
GPUScene before view collection. Custom data, instance and spline updates also
feed the existing dirty queue. Each entry carries a generation-checked primitive
handle. Removal and slot reuse invalidate earlier work. Primitive dirty flags
coalesce. A custom instance entry adds only the stable instance ID to the
handle. The queued entry holds no physical offset or borrowed row.

`UpdateCPUData` drains the queue before collection, after the previous upload
has completed or been abandoned. For an isolated channel edit, `FindInstanceId`
resolves the current offset and `Store` compares the latest proxy bank with
the payload mirror. Each component publication carries a changed ID at most
once. Multiple publications before one GPUScene update may revisit an ID.
Dirty membership records the destination once. An addition or pending full refresh
gathers current rows and supersedes individual entries. Primitive-only channel
updates leave instance entries active. Later edits in the same frame require
another scene update before collection. Recording an upload requires an empty
primitive update queue.

Packed Primitive/Instance/payload dirty membership uses sparse index lists.
Upload sorts only those indices to coalesce adjacent patches, and successful
commit clears only their membership. IsDirty is a constant-time queue check.
Growth and recovery remain full-initialization exceptions; failed or abandoned
transactions retain the sparse lists for retry. Each transaction has a scene revision and resource
generation. Standalone updates and mesh preparation share `FGPUScene::Update`.
It reuses persistent attribute buffers with sufficient capacity and creates
native replacements for missing or undersized buffers. All three must be
available before registration or upload. Allocation failure returns an empty
result and leaves the committed buffers and dirty records intact.
RDG imports the buffers and uploads coalesced ranges of adjacent dirty records. Allocation/growth uploads initialized
geometric capacity from CPU mirrors, including zero padding. This full upload
is an explicit exception to dirty-record scaling.

Keep the scene alive through execution and use the `FGPUSceneUpdateResult` to
call `CompleteUpdate` on the builder that prepared it. Graph allocation retains
the transaction and its candidate buffers. Destroying a graph without
completion abandons its update even when the caller still holds the result.
Source mutation follows completion or abandonment. Only successful RDG execution
with matching resource generation acknowledges dirty data.
Submission failure follows the terminal RHI contract.

Non-compilation execution failure discards committed native buffers and marks
all mirrors dirty before retry. A potentially recorded prefix must not retain
unknown access state or grant allocation reuse. Rejected compilation preserves
the previous committed buffers because it cannot have recorded any writes.

`FSceneRenderer` owns one `FGPUSceneDynamicContext` for the entire view family.
Every receiver and shadow cascade collects into it before one attribute upload.
The renderer accounts for upload ranges once in the graph budget and finalizes
the transaction once on success or abandonment. Mesh passes declare the pending
scene buffers during setup.
RDG orders attribute and instance ID writes before their
graphics and compute readers. Views sharing a scene reuse its attribute update.
The renderer publishes persistent buffers and acknowledges dirty records after
successful graph execution. CPU draws share one ordered list per resolved view.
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

`FGPUScene::GetShaderParameters(Graph)`
returns that graph's active update parameters, or registers the last committed
buffers, counts and generation outside the update. Another graph never receives
pending handles or uncommitted CPU counts. The graph retains the attribute
update and clears its builder association at destruction. Mesh pass setup
stores the direct ID handle on the resolved view for the current graph.
`FGPUScene` owns the committed attribute buffers. Each graph obtains its three
SRVs from `FGPUScene::GetShaderParameters`. The updating graph sees its pending
buffers and counts. Other graphs see the committed generation. The dynamic
context holds no independent buffer snapshot. Multiple collections may precede the first
`Upload`. That call freezes collection, even on failure. Further collection
and attribute uploads require a fresh context. Passes may still upload their
own instance ID streams.
Buffer growth leaves existing graph registrations intact. Builder handles
never enter cached commands.
The submission calls `RegisterGraphUse` to finalize pending uploads and account for recorded ID writes.

`FResolvedStaticMeshView` accesses GPUScene through its
`FGPUScenePrimitiveCollector`. The collector borrows the submission context
when it contains GPUScene instances. A record contains indices, offsets and ranges.
`INDEX_NONE_U32` in `InstanceId` marks a primitive without GPUScene data,
including unsupported factories in a mixed view. Copying a collector does
not retain the allocation. Binding and draw setup compare the borrowed context
with the expected context supplied independently by the renderer or
capture. Different contexts sharing a GPUScene are distinct submissions.
A null context is valid only when no record has an instance ID.
The view owns one graph-local direct ID stream.

Draw preparation borrows the records. After setup the
collection can be released. The renderer or standalone caller keeps
the dynamic context alive through recording of all mesh passes, including
parallel work, and calls `RegisterGraphUse` before releasing it, including
when the graph is abandoned. RDG retains the registered instance buffer
through recording. GPU synchronization orders later writes to reused slots.
`FInstanceCullingContext` borrows one submission during setup. It checks the
GPUScene identity against the scene uniform source and retains no submission
or borrowed payload pointers. All sources must come from the same collection.
`GetInstanceCullingDrawParams(Graph, SceneUniformBuffer, DrawParams)` supplies the common `Scene`
parameters and one CPU ID stream, preserving any GPU ID and indirect
argument buffers supplied by the culling pass. Each command selects either
`Direct` (CPU) or `Visible` (GPU). Both streams use the same shader slot.
A direct draw can use either stream. An indirect draw always uses the GPU
stream. Views whose draws all use GPU output need no CPU ID buffer.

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
repacking or ComponentId lookup map.

`FGPUSceneDynamicContext` allocates dynamic Primitive/Instance ranges in the same
GPUScene as persistent records. A submission commits updates with an explicit
RDG allocator. RDG retains the registered buffers through recording. Standalone
consumers create a transient GPUScene through the same allocation/upload path.
HitProxy and environment captures each own a local context for their graph.
The six environment faces share one context. Upload establishes the graph resources
before draw preparation. Binding checks the primitive count and submission
identity before preparing uniforms. It never collects or uploads missing
GPUScene data. Shadow depth passes supply no placeholder lighting uniform.
After grouping, each resolved draw list uploads its remaining CPU IDs through
the collection's context.
HitProxy uses the scene's persistent GPUScene and commits pending uploads
in its picking graph. Repeated picks upload direct IDs and overlay vertices
as needed. The pass reads the scene and IDs through `FInstanceCullingDrawParams` and declares
the overlay vertex range separately. Only the color target is read back after
successful recording. Forward and fallback passes also consume graph-local
IDs directly. Identical lists in later graphs upload again. RDG manages physical storage reuse and GPU
completion independently of ID contents.

During emission each prepared primitive accumulates the maximum GPUScene
instance demand of its successful elements. Use published mesh relevance
when it matches or the captured factory capability otherwise. Collection
does not rescan sections or look up factories.

`FGPUScenePrimitiveCollector::Collect` resolves published scene instances into
the prepared primitive order. It validates scene ownership and generation for
bound references, maps stable IDs to instance offsets and checks each run
against the owning primitive's range. A missing instance, stale reference or
ID-count overflow rejects the draw list before allocation or ID publication.

Each resolved view owns a collector. Its private Add records dynamic indices
in order and Commit consumes them once before publication. The collector
borrows the prepared view only during collection. Dynamic entries reserve one contiguous
range in each of the primitive and instance arrays. Commit reads the prepared
attributes directly and assigns instance IDs by offset within the batch.
Persistent-only views allocate no dynamic slots. A failed write returns the
whole batch before publishing any draw IDs.

Collection retains resolved scene indices and explicit ranges without
expanding draw IDs. Setup writes CPU IDs in final command order only for
commands outside the GPU batch. It repeats IDs for hardware instances and
expands direct ranges in source order. Hit proxies skip mesh pass
grouping and request their own ID list during collection.

Sections of one prepared primitive share its ID. Separate collectors receive
independent slots even when views or cascades submit identical data. Collectors
can be destroyed before upload. The submission context tracks one allocation
per successful dynamic batch because ranges can be disjoint. It returns all
ranges when its scope ends.

Factories opt in through `SupportsGPUScene`; unsupported factories retain uniform access.
`InstanceIdOffset` overrides emitted `FirstInstance`. Source draw
arguments stay unchanged. Both direct and indirect vertices index the ID list
with `SV_InstanceID + SV_StartInstanceLocation`. Fragments needing object-space
data receive a flat selected Instance ID; referenced custom channels can remain
flat slot varyings. HitProxy retains its per-draw picking uniform.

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
Each prepared section retains its original batch element index through sorting.
Adjacent misses in a pass can share a request only within one base pass bucket,
primitive, batch, static mesh, material, uniform group, factory and pipeline
state. The mask uses the original index within a 64-element window. A new
window, repeated bit or incompatible input starts another request. The
processor visits selected elements in prepared order, including sparse masks.
It prepares material bindings once in a shared initializer and applies geometry,
shadow bias and both shader stages' factory bindings to each command. A single
element takes the same path. Each
shader stage also stores the reflected locations of its pass parameters.
The command contains no per-view resource values. Mesh passes declare the
RDG `View` uniform buffer for `MaterialView` constants and the `WaterData` SRV.
Views in a family share the imported water table. When no zone is registered,
the renderer reuses a zero-body buffer. Forward geometry, sky, sorted
translucency and water share the receiver view. GBuffer always enables the
lighting flags, so it uses a separate buffer when the receiver is unlit.
Each shadow cascade uses its caster view. Hit proxies use the picking view.
Sky capture collects all six faces before queuing the shared GPUScene
attribute update and per-face instance IDs in the capture graph. These
uploads precede the GPU timing interval. Each face binds its own view and
shares the scene uniform buffer. The capture reports graph use once after
execution. Environment filtering runs in a separate graph.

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
HitProxy commands keep the picking ID in their draw-level fragment bindings.
The skydome submits a self-contained command with projection push constants.
Recording and submission can outlive the preparation object. Cached draws
retain matching material preparation data for subsequent frames.
Dynamic commands are built through a draw-list context.

`FMeshPassShaderBindings` belongs to command construction. The scene keeps
the finalized command, its non-owning selection key and the source resource
owners. The pipeline ID owns native shaders, vertex declaration, pipeline
layout and fixed graphics state. Static buckets distinguish the pass variant,
factory, layout and vertex factory pass. A cache hit borrows the canonical
command directly without taking another pipeline or shader reference.
Each `FParallelMeshDrawCommandPass` owns a `MinimalPipelineStatePassSet`.
Only the pass's dynamic build writer inserts into it. The table holds one
immutable minimal state per distinct value through recording. Commands
retain their state directly, so readers never look up a mutable table.
Dynamic hits and misses bypass the persistent ID mutex. Hit proxies use
the same ownership through their local draw-list context.

Cache workers keep private state until ordered publication acquires a
persistent ID. Detached pipeline preparation also uses the persistent
table. Its weak entries do not prolong resource lifetime. Both tables use
the RHI's canonical fixed states. The RHI graphics PSO cache and attachment
selection remain independent of the minimal state tables.

A pointer match proves identity. Different pointers can still denote
equivalent cached and dynamic states. Instancing and the submission state
cache compare effective values in that case. The instancing hash uses
shader identities and topology for its pipeline component and resolves
collisions by full comparison. Commands carry no material selection key.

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
the source metadata during publication.
Only batches published through `DrawStaticElements` can own scene command slots.
Batches from `CollectMeshBatches` use frame-local commands even when they reference
persistent GPUScene instance data. They remain eligible for instancing and culling.

Each cache entry stores `FCachedMeshDrawCommandInfo` by value. Its command index,
state bucket ID and mesh pass are local to one scene and one read phase.
A later update can reuse all three values. New views look up the current
primitive, static batch list and pass variant before using any index.

Scene update dispatches dirty static commands before view-family collection.
The cache task finishes publication before the family resolves commands.
Final selection resolves each cache hit to a borrowed command pointer. The pass
stores it directly in `FVisibleMeshDrawCommand` for compaction and recording.
An explicit pass exclusion skips selection. Other misses can build a frame
command. Only scene changes request republication. A retained section supplies
its published GPUScene instance demand when its geometry and factory match.
Dynamic sections still derive demand from the draw. Both paths reduce by
maximum per prepared primitive and resolve current instance IDs per view.
Resource preparation and nested sky capture also borrow published commands. The render
thread joins parallel recording before processing the next scene update or
releasing the cache.

After final batch admission, `DispatchMeshDrawCommands` builds one immutable
source table per prepared view. Each `FParallelMeshDrawCommandPass` owns
its setup task, visible list, source mapping, base pass ranges and optional
instance culling context. Setup restores prepared source order and groups
adjacent compatible commands once. Eligible standalone GBuffer meshes keep a known draw count
and use GPU-generated ordered IDs. A change between direct and per-instance
visibility splits a group. CPU-only meshes and CPU-merged groups share one
ordered stream generated after grouping.
Original multi-instance, Spline, translucent and instance-frequency
inputs remain separate. `bEnableDynamicInstancing` independently controls this CPU
compaction. Source counts distinguish logical draws from actual native submissions.
Visible commands retain source ranges and submission overrides, never scene-domain
owners, preparation eligibility flags or borrowed CPU instance-ID spans.
`BuildMeshDrawCommandCullingPayloads` borrows the prepared draws and resolved
GPUScene records, including instance ranges. The render thread resolves the
scene uniform buffer before dispatch. Tasks read the captured parameters
without mutating RDG. RDG drains setup tasks borrowing scene data on graph
abandonment. The pass waits before destruction, including for CPU-only tasks.

`EndDeferredCulling` calls `UploadMeshDrawInstanceIds` after family dispatch.
Exact ID offsets and submission of culling batches require completed setup.
The render thread appends IDs in pass order and reduces admission diagnostics
before building graph batches. Standalone sky capture uses the same two
operations per face. Passes without either consumer can remain pending
until recording or another synchronous reader.

`FMeshPassProcessor` binds a draw-list context through CreateMeshPassProcessor
or SetDrawListContext. The caller keeps that context alive during processor use.
Shared prototypes serve read-only selection and PSO preparation.

For cached draws the render thread prepares material, primitive and vertex
factory resources and captures retained batches. Each dirty range has a private
`FCachedPassMeshDrawListContextDeferred` and pass processors. AddMeshBatch
selects eligible elements. AddCommand reuses the initializer and FinalizeCommand
seals the result in that range. After the parallel loop, the same cache task
runs DeferredFinalizeMeshDrawCommands in capture order. This single writer
checks resource generation, persistent slot and generation, owner identity,
retained mesh list, revision and factory binding before updating command
slots and state buckets. Only this phase may read persistent membership
off the render thread. Scene updates join before modifying the slot table.

A dynamic pass task creates one local processor and draw-list context. It
borrows the prepared draw span, primitive and resolved uniform group until
admission. The request retains the installed material shader map. The
factory implementation is registered for the module lifetime. The task
calls `ResolvePipeline` once per request. It selects shaders, gets the
layout and lazy RHI shader slots, then interns the minimal pipeline state.
This uses the same shader resource publication as static cache workers.
The active RHI and the frame's material publication must outlive setup.
Uniform evaluation and shader map publication stay on the render thread.
The worker never publishes a material map or creates a complete graphics
PSO here. Draw submission applies the active render targets before binding
the full pipeline. AddCommand starts an unfinished
command. SetDrawParameters prepares geometry. Only the same context may
finalize the command, once. Finalized commands have stable addresses.
On failure, the task rolls back the entire request in both pass storage and
the visible list before reporting failed source indices. Cached references
and earlier successful requests remain intact.

The first draw traversal writes readiness and the requested pass mask to
`FResolvedMeshDrawRecord`. A ready draw with a nonempty mask marks its
material group requested. The render thread resolves each requested group
once in representative order. It marks failures in the same view-local
scratch array. The selection traversal rejects each member of a failed
group and queues requests for misses. A ready draw with no requested
pass needs no material update and contributes no command hit or miss.
Selection visits set bits in `EMeshPipelinePass`
order. The mask remains provisional until `AdmitStaticMeshDraws` joins
construction. This render-thread reader clears failed bits and adjusts
success and rejection counts once per source. A required failure withholds
the primitive's entire batch across passes before compaction. Water depth
and shading remain independently eligible while one succeeds. The record
stores no command pointer or shader binding owner.

`FResolvedStaticMeshView` exclusively owns one optional pass per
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
The pass uses its SetupTask handle first for dynamic construction and
then, after admission consumes that result, for ordering and culling.
Only the final task is a recording prerequisite. A cache-only pass skips
the construction task. Destruction drains the outstanding task before
releasing its inputs.

`FInstanceCullingContext::SetupDrawCommands` compacts admitted GPU groups in the
visible array. Exactly one submission-info entry corresponds to each final command;
`Draw` start/count ranges index that final array. Source lookup and base-pass ranges
are built once after compaction. Groups never cross base-pass buckets. Each
indirect group keeps its argument index and source count. Submission rejects an
undispatched indirect group without drawing its leader as a direct command.

`FParallelMeshDrawCommandPass::Draw` borrows the prepared span and delegates to its
owned culling context when present. A rejected command does not suppress later commands.
Sorted translucency preserves its prepared order. Draw is serial within the supplied
command list; independent worker shadow recording owns separate lists.

Views of the same GPUScene in a family graph share one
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
compares the uniform buffer and member index at each descriptor location.
Each shadow cascade, HitProxy pass and environment capture declares its own
pass resources. Each recording batch binds the declared CPU or GPU-generated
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
Direct draws use the visible command offset when supplied and otherwise use the geometry's first instance.
For indirect draws, the argument record's first instance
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

GBuffer and ShadowDepth draw setup checks indirect-draw support and
compute resources before creating a pass context. When these checks fail,
draw setup generates CPU IDs for the admitted draws. The render graph consumes
the completed decision without retrying resource creation.

The ISM component creates an `FInstancedStaticMeshSceneProxy` that inherits
mesh resources, materials and LOD selection from `FStaticMeshSceneProxy`.
Creation and replacement move the same row allocation into the ISM proxy.
It computes aggregate bounds during rebuild, traverses rows in authored order
for individual draws and derives winding runs from the stable-ID index.
If a transform cannot supply a finite shader normal matrix, grouping falls
back to individual draws while retaining all bounds.

The deferred receiver can collect an opaque indexed ISM LOD as one mesh batch
per winding when dynamic instancing is enabled. Its sections
share a draw per compatible material and instance run set. The proxy prepares
these runs from stable instance IDs when the instance snapshot changes. GPUScene
resolves the beginning of each run in the current allocation. Other LODs can
emit individual ISM draws with stable instance IDs. Both forms use per-instance
visibility when eligible, even for small groups. Direct submission expands
ranges in draw order after admission.

The render graph allocates one `FInstanceCullingManager` before `BeginInitViews`.
The manager borrows its graph, the renderer's `SceneUniforms` and the graph's
compute resources. During `EndInitViews`, all family uploads are queued before
`GPUScene.GetShaderParameters(Graph)` supplies the family scene parameters.
Draw setup prepares the compute shader
and registers supported GBuffer views and directional shadow caster views.
Each cascade uses its own context with visibility tests disabled. The existing
CPU caster selection, winding, LOD and depth bias determine the shadow draws.
Graph passes retain their culling contexts through recording.
Setup validates scene IDs and admits complete consecutive runs by effective
command, bindings and bias. Intervening incompatible commands split runs.
Direct grouping uses the graph's allocated instance count. Culling also
bounds indices and ranges by the instance SRV size. Submissions from a
different GPUScene are ineligible. Capacity statistics use the three scene
SRV byte ranges. Every dispatch reads the family graph's instance SRV,
including the current graph's pending update during buffer growth.

GBuffer and ShadowDepth queue their admitted contexts during family graph setup.
ShadowDepth records dispatch statistics separately from GBuffer.
`EndDeferredCulling` merges compatible work before the raster passes declare
their input ranges. A batch uses one instance-data buffer and one queue policy
and shares its run, workgroup, visible-ID and indirect-argument buffers.
Within each view, `Generic` uses the prefix for indirect draws and
`UnCulled` writes directly into the remaining slots in draw order. Only
`Generic` consumes indirect arguments or contributes to visibility counts.
Each receiver and cascade uses its own output offset in both modes. With visibility tests disabled, setup
fills indirect instance counts from the admitted ranges and sets the visibility
candidate count to zero. The shader writes both intervals in order.

Each eight-byte run records a first GPUScene instance, a view-local candidate
offset and an argument index. The CPU coalesces adjacent ranges for the same
argument and records the runs intersecting each 64-lane workgroup. The shader
finds the run for its lane and derives the instance ID by adding the lane's
offset within the run. Only visibility-tested lanes decode the 18-float4 instance
ABI and high/low origins for culling. Per-view telemetry counts visibility
candidates separately from the run, workgroup and output buffer bytes.

Statistics distinguish policy-disabled, unsupported, resources-unavailable,
no-eligible-group and dispatch-failure views. GPUCullingDirectDraws counts actual
local direct submissions in all GBuffer views. Dispatch and indirect draw
counters also include ID generation with visibility tests disabled. No aggregate fallback counter aliases those reasons.

Setup selects direct submission for unavailable resources, unrepresentable
view parameters and groups outside the budget. Both GPU modes require a successful
dispatch before drawing. Abandoned, rejected or allocation-
failed graphs publish no GPU completion. Retry uses a fresh context/builder;
post-recording submission failure is terminal and never redraws late.

Each compressed run costs eight bytes, each visible ID slot four bytes, each
workgroup 16 bytes and each indexed argument 20 bytes. A batch with only
unculled draws binds one unused argument record for the shared shader UAV. These transient charges exclude scene attribute capacity,
which is observed once per referenced scene/view. Additional views do not upload
unchanged attributes. Instance visibility tests remain disabled by default. See the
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
`InstanceIdBufferCreates` and `InstanceIdUploadBytes` count logical CPU ID
buffers and their bytes when RDG records the corresponding upload passes.
Abandoned graphs and culled uploads contribute zero. Physical allocations
and reuse belong to RDG allocator statistics.
`CPUPrimitiveUpdateVisits` counts queue entries visited, including stale entries
discarded after removal. `UpdateQueueCapacityBytes` reports retained membership
bits, dirty index vectors, and primitive update/scratch queue capacity. This is
additional CPU storage, excluded from MirrorCapacityBytes; allocator/node overhead
and per-primitive source membership arrays remain excluded.

## Retirement and Recovery

Primitive and Instance slots are logical indices. After all users have recorded
their commands, removal or release returns the indices to the free lists.
Later submissions can reuse and coalesce these ranges before GPU completion.
Persistent handle generations and dynamic allocation IDs reject stale writes.
Releasing a dynamic allocation only changes allocator metadata. Pending
uploads own their bytes. Allocation and mirror changes remain blocked until
the pending update commits or is abandoned.

GPUScene uses device-local buffers. An overwrite is an RDG transfer write
on the graphics queue. The preceding graph joins asynchronous compute into
its graphics epilogue. Vulkan buffer barriers order access to overlapping
ranges across ordered submissions. This assumes all readers declare their
access and uploads use the ordered command stream. Unordered native writes
and CPU overwrites of mapped storage are outside this contract.

RHI references and backend retirement protect physical allocations through
GPU use. `ReleaseRHI` drops committed buffers, increments resource generation
and marks all mirrors dirty for reconstruction. Dynamic contexts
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

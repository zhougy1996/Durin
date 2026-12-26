# Render Graph

Summary: Define how callers declare, parameterize and submit one frame-local render graph.

Modules: RenderCore, RHI

Last reviewed: 2026-12-27

## Reading and Calling the Graph

The authoring sequence follows the same setup/execute separation as
[UE Render Dependency Graph](https://dev.epicgames.com/documentation/en-us/unreal-engine/render-dependency-graph-in-unreal-engine):

1. Create a frame-local `FRDGBuilder`. Call `BeginCapture()` before the first
   pass if detailed inspection is needed. Register external resources or
   declare graph-owned textures and buffers.
2. Call `AllocParameters<T>()`, fill the declared inputs and outputs, then pass
   the reference to `AddPass` or `AddRasterPass`. Repeat in
   producer-before-consumer order. Callbacks run later during execution.
3. Queue extractions for resources needed outside the graph, or mark passes with
   external effects as roots. Call `Execute(CommandList, Allocator)` once before using extracted outputs.
4. Read `GetStatistics()` on any graph. For a graph that opted in, use
   `Capture()` to copy the recorded diagnostics.

`AddPass` selects the command list from the callback signature. A callback accepting
`FRHICommandList&` records into an owned list and must be safe to run concurrently with
independent callbacks. A callback
requiring `FRHICommandListImmediate&` runs on the immediate list. Both borrow graph-owned parameters and derive resource dependencies from
their fields. Raster callbacks can take just the immediate command list when they only need the bound attachments. CPU parallel recording and async-compute queue eligibility
are separate declarations.

The builder constructs each `TRDGLambdaPass` in the graph arena with its
concrete callback inline. The registry owns stable `FRDGPass` pointers and
destroys captures even when a pass is culled or the graph never executes.
Immediate, owned-list and parallel raster callbacks use the same registry.
Scheduled passes borrow immutable parameters. The internal `FRDGSentinelPass`
processes export barriers and releases without a user callback or parameters.

Use `RDG_EVENT_NAME("Scene.Lighting")` for literals and other compile-time
names. The graph borrows these strings when no scope is active. Ordinary
name arguments must remain valid through submission. The builder copies
dynamic names and scoped paths into the arena before returning from `AddPass`.

Include `RDG/RDG.h` for graph authoring; `RDGBuilder.inl` adapts typed callbacks.
`RDGCompile.cpp` builds the immutable logical plan. `RDGExecution.cpp` acquires transient resources at their recording boundaries and publishes
extractions only after success. These are internal stages, not caller APIs.

## Ownership Boundary

Public headers follow the contracts they expose. Include `RDG/RDG.h` when authoring
or executing a graph through `FRDGBuilder`; narrower consumers use:

- `RDG/RDGDefinitions.h` for shared enums, graph resource references, and pass handles.
- `RDG/RDGParameters.h` for parameter wrappers, metadata/layout construction,
  resolution, typed resource views, and layout validation.
- `RDG/RDGBlackboard.h` for typed state shared by graph authors.
- `RDG/RDGResourceAllocator.h` for allocation requests, backing publication and retirement.
- `RDG/RDGExecution.h` for execution state, budgets, dependencies, barriers, and the logical execution plan.
- `RDG/RDGDiagnostics.h` for owning captures and observational statistics.

`RDG/RDG.h` includes these contracts, preserving the complete
graph-authoring entry point. Narrower headers do not include `RDG/RDG.h`.

Include `RDG/RDGShaderParameters.h` separately for `ClearUnusedGraphResources`
and the `SetShaderParameters` overloads that bind graph parameters alone or
alongside draw parameters.

`FRDGBuilder` authors one graph. Graph storage owns declarations, parameters,
callbacks, compiled records and retained references. Texture, buffer and
view pointers stay stable through the last recording. Pass handles belong
to the originating builder. Frozen declarations outlive the compiled records
that borrow them. Backings and allocation observations live in a separate
execution table in the same storage.
Authors can use `GraphBuilder.GetBlackboard().GetOrCreate<T>()` to share typed
construction state in one builder. Entries are destroyed before the graph
storage they may reference. `GraphBuilder.AllocObject<T>()` constructs an object
in the graph arena and registers non-trivial destruction with the same
allocator. Graph authors can use it to retain upload state through recording
or builder abandonment. Uniform buffer references borrow parameter storage.
The builder validates a uniform reference against its registry when resolving
pass parameters. During recording, only declarations of the current pass can
resolve to RHI buffers.

An RDG uniform buffer can contain texture SRVs, storage buffer SRVs, samplers
and one inline constant block. RDG tracks uniform buffer references independently
of resource fields so a constant-only buffer can supply a static slot without
adding a resource transition. RDG prepares the declared views before building
the resource table. Shader-visible SRVs and samplers consume table indices in
declaration order. An opaque sampler pointer contributes a resource reference
without a graph transition. A single opaque member marked as a uniform buffer
binding supplies the constant bytes. Unbound opaque fields remain CPU-only.

Compiled passes and the final epilogue own `FRDGBarrierBatch` records.
`FRDGBufferTransition` carries the graph-local buffer ID and the access
handoff for the whole buffer. `FRDGTextureTransition` also carries the
subresource range and discard intent. Both records use logical IDs only.
`GetPasses()` and `GetFinalBarriers()` expose the same logical plan before and
after preparation and recording. Each recording boundary resolves live
backings into reusable temporary RHI batches; command recording copies those
payloads without modifying the compiled plan.

Graph-created textures and buffers use description-first `CreateTexture`/`CreateBuffer` declarations. `GetTextureDesc` returns an owned description snapshot for a texture in this builder; null or foreign graph references return absence, without exporting backing pointers or borrowing declaration storage.

Non-const `Execute(CommandList, Allocator)` compiles the graph, records passes, and publishes extraction outputs. The optional
`FRDGResourceAllocator*` supplies resource allocation; omitting it is valid only when no
retained logical RHI resource requires allocation. The allocator acquires each retained resource into its graph-local backing at first use.
The builder returns pool slots at the compiled last use. A merged raster
pass or parallel pass set acquires its inputs before recording begins. Queue
transfers, alias handoffs and epilogue barriers extend the physical lifetime as needed.

The thread-confined lifecycle is Building -> Compiling -> Preparing -> Recording
-> Recorded. `Execute` returns after queueing lists, awaiting synchronous
callbacks and publishing extractions. [Async raster readers](#dispatched-raster-recording)
can still be active.
GPU completion is tracked separately. Reentrant or repeated execution is a
release-enabled contract violation. An exception from user recording code
terminates the process.

All declaration and mutation methods require Building through release-enabled
`requiref`, including parameter submission and allocation, resource
creation, extraction, uses, dependencies, roots, culling, and budget edits.
Callbacks and allocators cannot reopen authoring. The state gate does not make
concurrent calls thread-safe. External initial access must match the actual ordered entrance
state; a fresh builder cannot discover unrelated external uses or infer the
previous graph's final access.

### CPU setup tasks

During Building, `FRDGBuilder::AddSetupTask` accepts a move-only CPU callback,
an optional `Tasks::FPipe`, a span of completion prerequisites, priority,
parallel condition and wait point. Use `Tasks::Prerequisites(...)` to combine
task handles and events. Setup dependencies order CPU work only. Pass resource
declarations still determine GPU hazards and execution order.

The default `ERDGSetupTaskWaitPoint::Compile` joins before compilation reads
inputs. Use `Resources` for work that determines only buffer capacities, slices
or upload bytes. Launch it with its actual prerequisites once inputs are
sealed. Several declarations can read one graph-owned result after that join.
Choose `Execute` only for outputs independent of compilation. Those
tasks can overlap compilation and finish before execution preparation.
Earlier CPU consumers must depend on or wait for the returned task themselves.
For example, [frame preparation](RendererFramePreparation.md#ownership-boundary)
waits on the scene cache task before command selection. This task includes
ordered publication of command slots and their relevance indices. A
relevance task that consumes either must depend on the same completion
handle. Independent batch collection can use immutable section ranges.
The graph retains scheduled tasks even when callers discard every handle.
Destruction joins outstanding setup before releasing the blackboard and arena,
including on early return, failed compilation and compile-only inspection.

With a false condition or stopped scheduler, registration waits for prerequisites,
invokes the callback on the caller outside any supplied pipe and returns an
empty, completed handle. Otherwise a supplied pipe orders ready tasks. The
caller keeps the pipe and any external borrowed data alive until completion.
Prerequisites must progress independently of the waiting graph owner. Trigger
external events on every exit path. Destroy pending graphs before stopping the
scheduler.

Allocate inputs and output storage on the owner before dispatch. Setup code
can write disjoint output data. It cannot author passes, allocate graph
objects or call `Blackboard.GetOrCreate`. The callback guard also applies
when the owner runs the task while waiting. Completion carries no success
status. Publish recoverable errors in the output and check them at consumption.
An inline exception unwinds the caller. An uncaught worker exception follows
the Core task fatal-error policy.

### Failure Channels

Every build checks handle ownership and bounds, resource ranges,
explicit dependency direction, and physical resource availability. Debug and Release
also check authoring contracts such as nonempty names, pass/access compatibility,
overlapping declarations, and callback access to declared resources. Shipping trusts
these contracts. Resource and pass names may repeat. Graph-local handles identify declarations.
Compilation validates resource producers and graph-wide budgets. The renderer can still defer optional
work during view preparation before it submits a graph.

`Capture()` provides an owning snapshot of compiler records and statistics for
inspection. Native compiler tests can seal a builder and inspect its plan
without allocating or recording commands.

The graph declares and schedules resource uses. Recording resolves physical
backings and emits `FRHITransitionInfo` through `TransitionInternal`.
`FRHITrackedAccessInfo` publishes final access separately, including
unchanged states. Compilation selects the declared or extracted access.
Tracked imports have one published access and pipeline mask. Adjacent
ranges with identical handoffs may coalesce before ordered resolution.
An external resource without a requested final access uses a compatible
last use. The graphics epilogue reconciles unused aspects, mips and layers
without defining their contents. Publication retains the full resource
before release. Pool-only lifetimes ending in discard return ownership
without publishing stale state. Compilation never mutates a command list.

## Resource Contract

Graph handles have stable identity. Textures, imports and fixed buffers have
complete descriptions at declaration. For deferred buffers supply a zero
initial size, an explicit element width and a count callback to `CreateBuffer`.
The width can differ from stride. During authoring use `GetUsage()` and
`GetStride()`. `GetDesc()` requires a resolved nonzero capacity.

Use `CreateSRV(Buffer)` or `CreateUAV(Buffer)` for the whole parent.
`FRDGBufferParameter` represents that intent, a literal
`{Buffer, ByteOffset, ByteCount}` or the result of `CreateBufferRange`.
Copies share the graph-owned result. `GetBuffer()` supplies identity.
`GetRange()` requires resolution. Pass the same binding to views, direct
access, indirect arguments, copy or readback. Callback captures must
survive compilation. Keep callbacks to projections of completed data.
Use setup tasks for expensive production.

`CreateSRV` and `CreateUAV` return graph-owned, typed view pointers. Texture views select a subresource range. Before recording the first retained pass that declares a logical texture SRV or UAV, RDG prepares its native view from the physical texture's view cache. Later passes reuse it. A view used only by culled passes is never prepared. During recording, `GetRHI()` returns the prepared view only if the current pass declared that logical reference. This check also applies to parallel command lists. Storage-buffer views select a byte offset and nonempty byte count. Resolution validates the RHI view interpretation and alignment (structured stride or four bytes for byte-address storage). RDG prepares a native buffer view once for the first retained use. Shader bindings and uniform buffers consume the same view and range. The RHI binding retains the typed view. Read declarations select SRVs. Write and read/write declarations select UAVs and keep distinct dependency semantics. Extraction publishes the parent and final access. For fixed-function commands, declare the resource and its exact range directly.

`AddCopyBufferPass` accepts a source and destination byte range of equal length.
RDG synchronizes the entire source and destination buffers. The native copy uses
the submitted offsets and length, preserving bytes outside the destination range.
For GPU buffer readback, declare the source with `RDGCopySource` and record
`EnqueueRDGBufferReadback` with that field. The RHI readback request
owns staging and reports readiness or cancellation independently of graph execution.

`FindExternalBuffer(FRHIBuffer*)` returns the canonical graph-local buffer pointer, or null for unknown or null buffers. It is a read-only identity query,
not registration or access validation. Repeated GPUScene imports share native identity through registration while
retaining every parameter declaration. FindExternalBuffer avoids formatting an
already registered resource's name.
Each collection validates the native resource's external contract even when
the caller has already populated the pass parameters. Register or extract physical resources to cross graph lifetimes.

- External resources registered through `RegisterExternalTexture` or
  `RegisterExternalBuffer` declare exact initial/final access and are retained
  strongly by physical identity. Registration requires an explicit final access. Repeated registration
  of the same non-null physical texture or buffer returns the original graph
  pointer when kind, physical description, initial access, and final access all
  agree. Queueing extraction sets the terminal access for this graph. Later imports
  of the same physical resource still validate against its original registration.
  The first name and declaration order remain canonical. A conflicting
  repeat triggers a fatal check naming both registrations. Importing a null resource is fatal. Structured and byte-address buffers use ordinary
  physical buffer identity and can be imported with the same access contract.
  Use graph-created buffers and owned graph uploads for graph-managed contents.
- Graph-created resources begin at `ERHIAccess::Discard`, require a stored
  producer before any read or load, and default to no final state (`ERHIAccess::None`). Renderer frame-local
  targets use that default; consumers declare their next access on the pass.
  Explicit final states remain for external boundaries and extraction.
- `QueueTextureExtraction` and `QueueBufferExtraction` make a resource an
  explicit terminal consumer (`RDG.Export`) of its complete byte or
  aspect/mip/layer range. This node requires valid stored texture contents in every
  subresource, retains the final producers through ordinary value dependencies,
  extends allocation lifetimes through export, and applies the requested final
  access. It appears in scheduled passes, captures, and structural budgets;
  an output-free graph has no export node. External resources with discarded
  initial contents also require a stored producer. A counted reference is
  published after CPU recording, the epilogue and all extracted allocation releases
  succeed. Until then every destination retains its previous value. Abandoning
  the builder or failing execution leaves the entire group unpublished. GPU
  consumers on independent timelines still need the graph's completion point.
  Each resource can be extracted once and requires a distinct destination.
- Every use declares one nonempty exact byte range or texture
  aspect/mip/layer range. Texture tracking uses mip-contiguous indices within
  each plane and array slice. Distinct subresources remain independent. Every buffer,
  including an indirect argument buffer, uses one dependency and barrier state.
  Exact byte ranges govern binding, command authorization and overlap checks.
  A read or extraction requires an earlier producer or valid imported contents.
  A partial write produces the buffer. The caller must ensure that the bytes
  actually consumed contain valid data. A sibling write cannot satisfy an
  input of the same pass.
- Required access cannot contain `Discard`. Discard is producer intent and
  is carried separately from the expected-before access state.
- An attachment `Load` requires prior contents. A `DontCare` store invalidates
  its contents and cannot satisfy a later producer requirement.

### Transient Backing Aliasing

`FRDGBuilderOptions::bEnableTransientAliasing` opts a builder into alias planning and defaults to
false. Renderer forwards `FSceneViewRenderOptions::bEnableTransientAliasing`, also
false by default. Compatible texture or device-local buffer descriptions are
bucketed deterministically. Execution supplies the device's
`MinTransientBufferAliasingBytes` to compilation. Smaller buffers never
enter the candidate buckets. They keep their original release passes
and recording boundaries, so the ordinary pool can reuse them at last use.
Each candidate must follow every prior user on both
logical queues, including epilogue transitions; first/last scalar positions are
only an additional same-submission ordering check. A resource used by
a graphics preamble transition may head an alias chain but cannot follow
another occupant. Planning adds no waits to
force reuse. External, extracted, explicitly finalized, CPU-accessible resources
and acquisitions inside merged raster passes are excluded.

Before extending any lifetime on a single native queue, RDG asks the allocator
whether the full ordered chain should use ordinary pooling. Renderer prefers
one matching object for identical buffer or texture keys. Different active
texture clears require separate objects. If every such key already has an
idle ordinary entry, reuse those entries. This cache snapshot reserves
nothing. Acquisition checks availability again and may allocate on a miss.
Ordered chains keep their original release events and publish no alias
handoffs. Independent queues and allocators without this policy retain the
explicit plan.

`ExecutionPlan.AliasingHandoffs` and allocation requests preserve the logical
proof. Capable allocators return distinct resource objects sharing one allocation
ID and explicitly identify `AliasSourceId`; independent allocation remains the
fallback. Execution validates this relation when acquiring the successor. Recording acquires
reused pooled backing at its first use and emits memory handoffs before alias
pass bodies, alongside the required queue acquires and initial transitions.
The last physical owner is discarded at the compiled release boundary.
Read back transient data through a graph pass before discard. Keeping
a reference to the native object cannot extend that logical lifetime.
Texture layouts and buffer state remain per resource.
Native resource owners and existing retirement proofs keep backing alive through
all GPU uses; a planned handoff is never a CPU recycling/completion proof.
Captures distinguish planned handoffs from actual `AliasSourceId` publication.

## Typed Pass Parameters

`AllocParameters<T>()` constructs one registered standard-layout parameter
object in builder-owned aligned storage. The metadata for `T` owns its stable
structure name, size, alignment, and ordered member descriptions. Supported
members are texture, buffer, color attachment,
depth/stencil attachment, and managed-texture wrappers. Members may also be
fixed arrays or nested registered parameter structures. A default-constructed
texture, buffer, view, or attachment reference omits that resource use. A CPU-only
member declared with `MakeRDGOpaqueMemberMetadata` participates in coverage only.
Declare fields with BEGIN and END macros so the C++ member and its metadata use
the same field declaration. Put each field invocation on its own line.
The owning translation unit defines the metadata accessor.

```cpp
BEGIN_RDG_PARAMETERS(FSceneReadParameters)
    RDG_PARAMETER_FIELD(SceneColor, (FRDGTextureParameter), MakeRDGTextureReadMetadata)
END_RDG_PARAMETERS();
DEFINE_RDG_PARAMETERS(FSceneReadParameters)
```

Static wrappers store graph resource references and exact runtime ranges; their metadata
stores invariant use, access, discard, attachment actions, managed-transition,
and result-access intent.

`FRDGTextureAccess` and `FRDGBufferAccess` instead carry `Use`, `Access`, and
`bDiscard` in each instance alongside the resource reference and exact range. Their typed
metadata constructors describe category and shape only. One cached layout can
serve graphics, compute, and copy declarations without retaining instance or
graph state. Submission validates both forms and registers distinct resources.
Compilation resolves exact accesses from the immutable parameter object.
A dynamic read cannot write or discard, and write/read-write requires write
access. All builds validate resource category, handle ownership and exact range
even for culled passes. Debug and Release also validate pass domain and shader decoration. Dynamic access has no managed exit
state. Fixed arrays follow the same traversal as static wrappers.

`MakeRDGIndirectArgumentMetadata` fixes one buffer member to read-only
`IndirectArgumentRead`. It is legal in graphics and compute passes, cannot be
decorated as a reflected shader binding, and preserves its exact record range
for command validation and capture. Dependencies, barriers, extraction and
queue handoffs use the whole buffer. It uses one inline tracking state.

The first typed use in each module compiles that constexpr-friendly metadata
into one function-local immutable `FRDGParameterLayout`. The layout owns
root-relative leaf and element offsets, deterministic field paths, compact
category indices and a name-sorted shader-binding index. Malformed metadata
is fatal during layout construction. The builder stores the layout reference
with the parameter allocation. Submission checks the allocation's identity,
address and construction state. The pass and its recording scopes borrow
that allocation, including when a child command list inherits the scope.

Declared members must account for the whole structure. A standard-layout
structure places each member at the aligned end of the previous one, so the
layout builder verifies each declared offset against that position and verifies
that the last member plus its tail padding reaches the structure size. An
unaccounted gap is a metadata error, not an empty use set: an omitted member
would otherwise drop its use, dependency and barrier from every graph that
submits the structure, and no other diagnostic would name it. A structure that
declares no graph uses is exempt because it has no coverage to prove. Metadata
assembled without the typed builders leaves the member alignment unset and is
therefore reported but not coverage-verified. CPU-only members are declared with
`MakeRDGOpaqueMemberMetadata`: they complete coverage, contribute no leaf, use,
dependency or transition, and remain plain fields of the submitted object.

The first submission makes the parameter object read-only, including through
previously obtained aliases. Checked builds verify the submitted parameter
block before compilation. Further passes may
reuse the same object. Shader helpers that clear unused fields require a fresh
mutable block. `FRDGPass::GetParameters()` returns a borrowed `FRDGParameterStruct`
for an authored pass. Its layout, data address and graph identity remain bound
together during declaration and recording. `Enumerate` walks the flattened
layout in declaration order. The texture, buffer and render target
enumerators use precomputed indices and preserve order within each category.
Counts describe layout slots. Value traversal skips absent uniform references
and visits unbound wrappers whose storage exists. `EnumerateUniformBuffers`
visits bound resource uniform paths. Explicit capture enumerates the layout
and resolves each element against the same immutable block during compilation.

`SetupPassResources` lowers each present field to one or two accesses in
declaration order. Each access updates the matching entry in `FRDGPass::TextureStates` or `FRDGPass::BufferStates`.
The pass also holds its texture views, buffer views and resource uniform buffers.
Each texture and buffer state counts references and tracks direct access
separately from access through declared views. A resource's `PassStateIndex`
is local to its category and valid only when `LastDeclaredPass` matches the current
declaration. Lifetime and alias analysis visit each distinct resource once.
A pass stores a uniform texture range inline and expands distinct ranges
into pass-local subresource entries. Each buffer stores one combined access mask.
Explicit capture reads the immutable parameter block for field paths and ranges.
Submission validates handles and known ranges immediately. Pending ranges
are checked before barrier planning, including declarations removed by culling.
Debug and Release additionally diagnose incompatible access and overlapping fields. Production and test passes submit
a complete parameter object and a typed callback through `AddPass`. Passes with
no resource dependencies use an empty parameter structure.
Dependency analysis and barrier planning share the resolved resource states.

The graph's CPU arena owns parameter storage, destructor records and the
resource declaration arrays of authored passes. Parameter references share
one graph lifetime token. Each submission checks the token, allocation index,
data address and construction state. Graph teardown invalidates references and
destroys constructed parameters in reverse allocation order before releasing
the arena. Culling and early execution returns preserve parameter storage.
Raster passes keep fixed-capacity indices into the declared uses, with color
slots in binding order followed by the optional depth/stencil slot.

A typed pass records commands using its const submitted parameters. A texture or buffer
reference exposes its physical backing through `GetRHI()` while the executing pass
declares that graph resource. A copied reference to the same logical resource is valid.
The graph owner and resource index distinguish separate imports and graphs. Access
outside recording or to an undeclared resource fails. A texture or buffer view and
an RDG uniform buffer additionally require the exact declared logical view or uniform
buffer. Their `GetRHI()` returns null when the declaration is absent. Check optional
references before dereferencing them. A view declaration authorizes that view. For the parent texture, use the declared view's `GetParentRHI()`; direct access through the texture reference requires a separate texture declaration.

RenderCore installs the current recording scope on each command list and restores it
after recording. Parallel children inherit their parent's declarations and static
uniform-buffer bindings. Shader submission validates the frozen parameter allocation.
Readback checks
that the requested byte interval lies within a declared transfer read.

Each lowered use owns a deterministic parameter path such as
`FGBufferPassParameters.Colors[0]`. The capture preserves this path so an author can correlate the declaration
with its normalized use.

### Runtime Attachment Boundaries

`FRDGColorAttachmentBinding` and `FRDGDepthStencilAttachmentBinding` carry exact
texture ranges, runtime load/store actions, and conservative attachment access.
`NormalizeRDGAttachment` is the common policy for submission and native layout
construction. Writable attachments with `Load` read and write existing contents.
`Clear` and `DontCare` write a new version without reading the old contents.
Store `DontCare` invalidates that range.

Select `Depth` alone or `Depth | Stencil` on a combined format. The latter uses
`StencilLoadAction` and `StencilStoreAction` for the stencil plane. Both default
to `DontCare`. Depth and stencil share one access mode. Each selected plane
tracks its own producer, discard and store policy, so a depth clear can read
previously stored stencil. `DepthStencilRead` and `SampledDepthRead` require
`Load` and `Store` on each selected plane, declare a read dependency and use a
read-only attachment layout. `SampledDepthRead` also includes graphics shader
reads of the same subresource.

Set `Output[i].Resolve` to a texture and exact color range to resolve an MSAA
source. The destination must be single-sampled and match the source format and
selected mip extent. It produces a stored write even if the source store is
`DontCare`. Captures append `.Resolve` or `.Stencil` to the field path for the
additional access. Both accesses belong to one reflected attachment slot.
Native attachments require one mip and one array layer. Neither binding carries
a managed result state or supports shader decoration.

For a manually recorded native render pass, `GetAttachmentView()` checks the texture,
range, access and load/store actions against the submitted render target parameters.
A copy of a declared binding yields the same attachment. Empty bindings yield an
empty view. Transitions, graph-owned raster boundaries and diagnostics resolve
the same parameter block. `MakeRDGNativeAttachmentBinding` owns
the source and optional resolve texture with their ranges until `BeginRenderPass`
records them. Use `GetColorLayout()` for the complete color slot.
Binding it verifies the complete declared layout against the supplied native
pass, including load/store, format, samples, and access. Unsupported view ranges
and mismatched layouts fail explicitly. The render-target layout describes
formats, sample counts, actions, resolves and depth/stencil access. Direct and
graph recording share the same layout factories. Render passes preserve
attachment access. RDG emits transitions for subsequent sampling, copies
and presentation. Framebuffer extent follows the selected view mip. Metal
selects the declared mip level and array slice.

`AddRasterPass` owns native Begin/End boundaries around the recording callback. Raster parameters use
`FRenderTargetBindingSlots` directly or as a nested `RenderTargets` member. Shader parameter structs declare it with
`RENDER_TARGET_BINDING_SLOTS()`. Each active color array index selects the corresponding shader output slot.
Active indices must be contiguous from zero and can be assigned in any order.
`RenderTargets.DepthStencil` selects the exact depth slice. Resource tracking, native binding, and merge
compatibility use the same immutable parameters. Native binding and merge comparison visit
color slots in order, followed by the optional depth slot. Raster options provide clear values and `bAllowMerge`.
Choose whether to add a raster pass during graph construction so downstream passes declare the selected attachments.

Recording retains attachment textures and copies their subresource ranges. Consecutive
compatible passes merge within one submission only: exact attachment identities,
ranges and accesses must agree, intermediate stores must preserve contents and
subsequent loads must be `Load` on every selected plane. A pass declaring
a resolve keeps its own native boundary so the destination is available at
the end of that pass. A texture transition for a first graphics shader read can move
to the first pass of the group if no earlier group member used the affected subresources.
Compilation fixes the first and last pass of each merged interval before emitting native
barriers and their handoffs. The group acquires resources at its first pass and releases
them at its last, subject to epilogue and extraction lifetimes. Diagnostics use the same
interval for barrier placement and keep the parameter declaration at its logical consumer.
A read-only buffer barrier can move to the group prologue when its tracked range has
no earlier user in the group. For ordinary buffers, a write followed by a read of the
same buffer keeps the pass boundary even when the declared byte ranges are disjoint.
A raster pass that writes any non-attachment texture or buffer forms its own group,
even when later passes never read that resource. Managed transitions and queue/submission frontiers still prevent merging. The first load/clear
and final store remain native operations; internal attachment ordering is captured
as `RasterOrdered`, excluded from executable barrier counts.

GBuffer, Contact Shadow fragment, water shading, forward, hybrid bootstrap and sorted translucency use graph-owned raster boundaries. Production deferred uses the same graph-owned raster boundaries.
The forward and deferred paths validate required base-scene inputs while building
each view. Sorted translucency loads the scene attachments and continues after a
rejected draw. Post-process materials, Bloom and display consume the resulting
textures directly.
Sampled depth is a separate declared read in the production lighting callback.
The compiler derives subsequent attachment and sample transitions from
declared uses, independently of the predecessor's runtime route.

### Reflected Shader Composition

A texture or buffer parameter member may additionally declare one reflected
shader binding role with
`WithRDGShaderBinding`. That annotation names
the binding and its texture, storage image, storage buffer or texel
buffer role on the same member that owns graph use, access, range and
array extent. For Vulkan typed buffers, declare `RDG_SHADER_TEXEL_BUFFER`
and use `CreateSRV({Buffer, Offset, Size}, Format)` or the matching `CreateUAV`.
Offset and size are bytes. Omitting the format selects the structured or
raw path, which cannot satisfy a texel declaration.
It never appends a hidden graph use: graph lowering remains authoritative for
dependencies and transitions, while cached shader reflection remains
authoritative for set, binding, and descriptor-array coordinates.

For regular renderer passes, use the overloads in `Renderers/ComputePass.h` and
`Renderers/ScreenPass.h`. The compute overload takes the selected shader, a ready pipeline
and a group count, then binds the pass parameters and dispatches. The fullscreen
overload takes the fullscreen geometry, a prepared shader and pipeline object, and
the output rectangle. The caller uses the source rectangle to prepare sampling
parameters. The prepared fullscreen helper captures strong geometry buffer
references on the render thread and records with `FRHICommandList&`. A callback
requiring live render-thread state, a timing interval spanning passes or final
GTAO allocator telemetry uses `FRHICommandListImmediate&`.

RDG selects transition edges for queue handoffs and local splits
before launching recording tasks. Each owned raster pass records its
remaining transitions, static bindings and render pass boundaries on its
set's list. The parent queues lists in pass order and retains aliasing,
queue handoffs, split operations and final publication. Adjacent sets can
record concurrently across submissions. A single set stays within its
submission. See [recording rules](RenderGraphExecution.md#transition-and-execution-contract) for grouping.

With explicit GPU submissions and an RHI thread, RDG dispatches queued owned
lists and parallel raster work at the next safe closed batch boundary before
recording more work or joining tasks. A trailing epilogue with no tasks to
join shares the final dispatch. First, final, hinted and batch-limit
dispatches still apply. Dispatch allows translation to start while the CPU
submission stays open.

### Dispatched raster recording

An immediate pass can transfer child recordings to RDG through
`FRDGBuilder::LaunchParallelRecording`. RDG rejects nested launches from
owned lists and child scopes because only the immediate pass can register
their completion dependencies. An unrelated native parent has no RDG scope
and its children inherit no graph bindings. For a complete attachment scope,
use `AddRasterPass` with `bManualRenderPass`. RDG disables merging and
`GetRenderPassInfo` supplies the resolved attachments. The caller inserts
the children in draw order and owns the native begin and end. Each writer
finishes recording as its last list operation. Its prerequisites must be
independent of RHI replay.

`AddDispatchCompletion` associates CPU observations with the current pass.
A pass publishes its callbacks in registration order after its readers finish.
An early `WaitForPassRecording` publishes that pass on the calling thread.
For async recordings still pending at the end of graph recording, RDG schedules
publication as a continuation of the pass readers. Independent passes can
publish concurrently. Each callback must own its inputs or refer to storage
that survives its completion. Wait on the producing pass before consuming
its CPU results or releasing external state.

The default recording lifetime ends at `Execute`. A raster pass with
`bAsyncRecording` may run after both `Execute` and builder destruction.
Capture graph allocations by pointer or own the data. Never capture the
builder or depend on progress on its thread. Extraction transfers RHI
references in graph order independently of CPU recording and GPU completion.

`GetAsyncExecuteTask` returns the completion of previously submitted async
readers and their publication tasks. Each graph can record independently.
At builder destruction a parallel graph transfers its storage to a deletion
task. It depends on that graph's execution and the prior deletion. It releases
the graph inside the task body, before signaling completion. Passes, parameters,
native references, barrier masks, blackboard and arena all follow that lifetime.
`GetAsyncDeleteTask` returns the latest deletion. Resource teardown calls
`WaitForAsyncDeleteTask` before releasing device state. Parallel
graphs use the same deletion chain when all passes have already finished. Inline graphs with no async reader
release storage directly. Abandoned graphs still join their setup tasks.

RDG dispatch drains and mesh draw joins (including early exit) use
`FRDGBuilder::WaitForParallelRecording`. On the dedicated render thread this
wait can service Render local tasks needed by a recorder while leaving ordered
main commands queued. If the local queue is already processing, the wait can
only help the target graph. Other threads use ordinary [task waits](../../Core/TaskSystem.md).

Render-thread material and collection mutations use `WaitForAsyncExecuteTask`
to finish outstanding CPU readers before replacing shared state. CPU completion leaves command replay and GPU retirement to the RHI.

### Shader binding and resource trimming

The compute and fullscreen helpers use their selected shaders to clear unused graph bindings
before registering the pass. The fullscreen helper uses graph-owned raster
boundaries. For custom recording, use `AddRasterPass` for graph-owned boundaries
or `AddPass` when the callback owns the native render pass and attachment
transitions.

A custom pass can explicitly call `ClearUnusedGraphResources` before registration
when its annotated fields are used exclusively as shader bindings. Supply the
selected shader instances for every stage and permutation the pass may submit
in one call. The helper clears annotated fields absent from every supplied
binding table, including every element of an unused array. Fixed-function uses
and other unannotated graph fields stay declared. An empty shader set, an
unavailable shader, or a failed layout join leaves the parameters intact.

Inside the pass callback, call `SetShaderParameters(Commands, Shader, Parameters)` with the registered parameter object. Binding checks the executing command list and parameter identity on the recording thread, resolves only those exact members,
binds prepared logical texture views for their declared subresources, carries exact
buffer byte ranges, and submits all selected graph and ordinary shader fields
in one RHI parameter command. A graphics shader requires a graphics pass and a
compute shader requires a compute pass. SRVs require graph read authority and
the matching shader-readable access; storage images and writable storage
buffers require graph write authority and the matching read/write access.
Instance access wrappers support the same decoration and exact-view submission;
the annotation cannot widen the submitted access. Static decoration errors are
metadata errors; instance access errors are normalized declaration errors with
the pass and field path.

Fixed arrays bind in element order and must match reflection extent. The
selected shader may omit a graph binding from reflection. Each reflected graph
binding requires a populated resource for every element at submission, with
missing resources rejected before RHI recording.
Missing graph authority, copied or foreign owner objects, duplicate aliases,
wrong binding type, wrong pass domain, missing backing, or an incomplete array
also fail before an affected parameter command, draw, or dispatch. Attachments,
managed-transition wrappers, dynamic arrays, null descriptors, and
partially bound arrays cannot be shader-composed.

When a draw chooses its input during recording, declare each candidate during
graph setup. Display mapping selects a declared texture SRV and binds its
prepared view through `GetRHI()` for both Copy and FXAA. When Bloom is disabled,
the Bloom slot uses the selected color view and the draw sets Bloom intensity to
zero. Cloud composition declares both candidate SRVs and selects the valid input
with a uniform supplied at recording time.

Declare an indirect argument range, copy source/destination or readback source
as an operation on the command list. Declare color and depth attachments with
their load/store actions. A shader input already represented by a graph field
contributes its own access. Diagnostics preserve the field path and the name
and descriptor type of a static shader binding. See [capture interpretation](RenderGraphDiagnostics.md#validation-and-capture).

## Production Authoring Contract

Use the [authoring sequence](#reading-and-calling-the-graph),
[typed parameters](#typed-pass-parameters) and
[composed shader binding](#reflected-shader-composition) contracts above.
Declare exact cross-pass access, explicit external-effect roots and graph budgets.
Prepare resources before callbacks and preserve graph-owned transitions. Do not add hidden inter-pass resources, mutable string blackboards or
observer-controlled execution.

Compiler semantics belong in `RenderContractTests`; production wiring belongs
in the owning renderer's graph/output test. Retain backend equivalence checks
when access or transition behavior changes, rather than copying metadata tables.

### Native Test Fixtures

`RDGTestParameters.h` provides typed fixtures for compiler and backend tests.
Its helper copies the fixture into builder-owned storage and calls the public
`AddPass`. Invalid handles, ranges and access combinations are checked at
submission. Tests can use `RDGTestAccess.h` to compile without executing and
inspect diagnostics or synchronization evidence.

## Related Contracts

- [Render graph execution](RenderGraphExecution.md) owns compilation order, dependency
  kinds, barrier batches, submission batching and queue policy.
- [Render graph diagnostics](RenderGraphDiagnostics.md) owns capture contents, structural budgets and CPU timing.

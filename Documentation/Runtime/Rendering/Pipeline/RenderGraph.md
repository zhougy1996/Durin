# Render Graph

Summary: Define how callers declare, parameterize and submit one frame-local render graph.

Modules: RenderCore, RHI

Last reviewed: 2027-01-01

## Reading and Calling the Graph

The authoring sequence follows the same setup/execute separation as
[UE Render Dependency Graph](https://dev.epicgames.com/documentation/en-us/unreal-engine/render-dependency-graph-in-unreal-engine):

1. Create a frame-local `FRDGBuilder`. Call `BeginCapture()` before the first
   pass if detailed inspection is needed. Register external resources or
   declare graph-owned textures and buffers.
2. Call `AllocParameters<T>()`, fill the declared inputs and outputs, then pass
   the pointer to `AddPass(Name, Parameters, Flags, Record)` in
   producer-before-consumer order. Combine `NeverCull` with the command flag
   for an external effect that resource writes alone cannot express.
3. Queue extractions for resources needed outside the graph. Call
   `Execute(CommandList, Allocator)` once before using extracted outputs.
4. Read `GetTiming()` on any graph. For a graph that opted in, use
   `Capture()` to copy the recorded diagnostics.

Choose exactly one `ERDGPassFlags` command flag. `Raster` uses the graphics
access domain and opens a native pass over the declared attachments.
`Raster | SkipRenderPass` is reserved for graphics work without graph
attachments. `Compute` and `AsyncCompute`
share compute access rules. Only the latter requests independent execution.
`Copy` selects transfer access. Buffer and texture uploads default to `Copy`
and accept `Copy | NeverCull` when the upload itself is observable.

A callback accepting `FRHICommandList&` permits concurrent recording.
Use `FRHICommandListImmediate&` when the operation requires the immediate
context. Both signatures borrow graph-owned parameters and derive resource
dependencies from their fields. All callbacks may omit the parameter
argument when they do not need to access the structure. RDG chooses how to
group and dispatch work independently of compute queue eligibility.

The graph owns callback captures and submitted parameter storage through
recording. Captures are destroyed even if culling removes the pass or the
builder is abandoned. A callback may run concurrently with another recorder
even when their commands must replay in order.

Pass declarations and RHI breadcrumbs accept the same `FRHIEventNameView`.
Pass literals directly or use `RDG_EVENT_NAME(ScenePassName)` for a named
constant. `RDG_EVENT_NAME("Scene.Shadow.Cascade{}", Index)` formats once.
Keep the resulting `FRDGEventName` alive when preparing a name ahead of time.
Runtime views must remain valid until `AddPass` returns.

Unscoped static names retain their original storage. The graph stores dynamic
names and scoped paths alongside the pass. Capture, CPU tracing and GPU labels
use the same text. RHI copies dynamic bytes at recording so replay can outlive
the graph.

## Ownership Boundary

Public headers follow the contracts they expose. Include `RDG/RDG.h` when authoring
or executing a graph through `FRDGBuilder`; narrower consumers use:

- `RDG/RDGDefinitions.h` for shared enums, graph resource references, and pass handles.
- `RDG/RDGParameters.h` for parameter wrappers, metadata/layout construction,
  resolution, typed resource views, and layout validation.
- `RDG/RDGBlackboard.h` for typed state shared by graph authors.
- `RDG/RDGResourceAllocator.h` for allocation requests, resolved placements and reservations.
- `RDG/RDGDiagnostics.h` for owning captures and CPU timing.

`RDG/RDG.h` includes these contracts, preserving the complete
graph-authoring entry point. Pass objects, access history, subresource indexing,
queue dependencies and compilation state are private to RenderCore.

Include `RDG/RDGShaderParameters.h` separately for `ClearUnusedGraphResources`
and the `SetShaderParameters` overloads that bind graph parameters alone or
alongside draw parameters.

`FRDGBuilder` authors one graph. Pass handles belong to their originating
builder. Texture, buffer and view pointers stay stable through their last
recording. The graph keeps frozen declarations alive for every recorder
that borrows them.

Authors can use `GraphBuilder.GetBlackboard().GetOrCreate<T>()` to share typed
construction state in one builder. Entries are destroyed before the graph
storage they may reference. `GraphBuilder.AllocObject<T>()` constructs an object
in the graph arena and registers non-trivial destruction with the same
allocator. Graph authors can use it to retain upload state through recording
or builder abandonment. Each uniform reference identifies a graph-owned
uniform object with stable parameter storage. Pass registration checks its
graph owner. Only a declaring pass may resolve the native buffer during recording.

An RDG uniform buffer can contain texture SRVs, buffer SRVs, samplers and
one inline constant block. Pass layouts store uniform reference offsets.
Setup visits each distinct bound uniform once. Uniform contents cannot
reference another uniform. RDG tracks uniform buffer references independently
of resource fields so a constant-only buffer can supply a static slot without
adding a resource transition. RDG prepares the declared views before building
the resource table. Shader-visible SRVs and samplers consume table indices in
declaration order. Samplers require no transition. A single uniform constant
block supplies the constant bytes. CPU-only fields need no binding.

RDG binds every retained texture and buffer before pass recording begins. The recorded RHI commands own the transition data
they need after graph destruction.

Graph-created textures and buffers use description-first `CreateTexture`/`CreateBuffer` declarations. `GetTextureDesc` returns an owned description snapshot for a texture in this builder; null or foreign graph references return absence, without exporting backing pointers or borrowing declaration storage.

`Execute(CommandList, Allocator)` compiles the graph, records work and
publishes extraction outputs. Supply an `FRDGResourceAllocator` whenever
a retained resource requires backing. Its lifetime must cover all allocator
calls during execution. See [allocation and retirement](RenderGraphExecution.md#allocation-and-retirement).

The thread-confined lifecycle is Building -> Compiling -> Preparing -> Recording
-> Recorded. When `Execute` returns, graph recording and requested resource
extractions are complete.
GPU completion is tracked separately. Reentrant or repeated execution is a
release-enabled contract violation. An exception from user recording code
terminates the process.

All declaration and mutation methods require Building through release-enabled
`requiref`, including parameter submission and allocation, resource
creation, extraction, uses, dependencies, roots and diagnostic requests.
Callbacks and allocators cannot reopen authoring. The state gate does not make
concurrent calls thread-safe. External initial access must match the actual ordered entrance
state; a fresh builder cannot discover unrelated external uses or infer the
previous graph's final access.

### CPU setup tasks

During Building, `FRDGBuilder::AddSetupTask` accepts a move-only CPU callback,
an optional `Tasks::FPipe`, a span of prerequisites, priority and a parallel
condition. Use `Tasks::Prerequisites(...)` to combine task handles and events.
The builder joins all scheduled setup tasks once before compilation reads
its inputs. Earlier CPU readers must wait on the returned handle or depend
on it. Pass resource declarations still determine GPU hazards and ordering.

For work used only by one capacity, upload or dispatch callback, capture
a task that owns its inputs and result. Read the result in that callback.
A culled pass can skip its dispatch callback, and an abandoned graph can
skip finalizers. Any task borrowing graph storage needs an owner that
drains it before that storage is released.

[Frame preparation](RendererFramePreparation.md#ownership-boundary)
uses scene and mesh tasks outside RDG. Their owners supply prerequisites
to readers and drain unfinished work before releasing borrowed inputs.

The graph retains scheduled tasks even when callers discard every handle.
Destruction joins outstanding setup before releasing the blackboard and arena,
including when the caller abandons a graph before execution.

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
Compilation validates resource producers for retained passes. Graph authors declare work without
predicting the number of dependencies or barriers. The renderer can defer
optional work during view preparation before it submits a graph.

`Capture()` provides an owning snapshot of retained passes, declared resources and timing for
inspection. The builder exposes compilation through `Execute` only.

Declare valid entrance and final access for imported resources.
Use [graph execution](RenderGraphExecution.md#transition-and-execution-contract)
to distinguish content validity, access publication and GPU completion.

## Resource Contract

Graph handles have stable identity. Textures, imports and fixed buffers have
complete descriptions at declaration. For deferred buffers supply a zero
initial size, an explicit element width and a count callback to `CreateBuffer`.
The width can differ from stride. During authoring use `GetUsage()` and
`GetStride()`. `GetDesc()` requires a resolved nonzero capacity.

Use `CreateSRV(Buffer)` or `CreateUAV(Buffer)` for the whole parent.
Declare buffer dependencies with `FRDGBufferRef` or `FRDGBufferAccess`.
Only the element count may be deferred. Capacity and upload callbacks
run in declaration order during compilation. `FRDGBufferViewDesc` selects a fixed byte interval
or a prefix capped by the storage descriptor limit. A cap never truncates
an explicitly sized view. Uploads own their payloads and validate their
operation bounds once capacity and data are available.

`CreateSRV` and `CreateUAV` return graph-owned, typed view pointers. Texture views select a subresource range. During preparation, RDG resolves each retained texture SRV or UAV from the physical texture's view cache. Later passes reuse it. A view used only by culled passes is never prepared. During recording, `GetRHI()` reads the prepared view directly. Debug checks verify that the pass declared that exact view. Storage-buffer views select a byte offset and nonempty byte count. Resolution validates the RHI view interpretation and alignment (structured stride or four bytes for byte-address storage). RDG prepares each retained native buffer view once. Shader bindings and uniform buffers consume the same view and range. The RHI binding retains the typed view. SRVs declare read access. UAVs declare writable access and specify whether the pass needs previous contents. Extraction publishes the parent and final access. For fixed-function commands, declare the buffer and pass offsets to the command.

`AddCopyBufferPass` takes destination and source buffers, their offsets and one byte count.
RDG synchronizes whole buffers and preserves bytes outside the destination range.
Copies within one buffer require disjoint intervals and a graph allocator for
temporary storage. The RHI requires distinct transfer read and write states.
For GPU buffer readback, use
`AddEnqueueCopyPass(Graph, Name, Readback, Source, NumBytes, Offset)`.
The offset defaults to zero. The helper declares `RDGCopySource` and
records a `Copy | NeverCull` pass on an owned or immediate command list.
Keep the borrowed readback object alive through recording. The RHI request
owns staging and reports readiness or cancellation independently of graph
execution. Poll and map on the supported consumer thread.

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
  agree. The first extraction sets the resource's final access. Later imports
  and extractions of the same resource must agree with that final access.
  The first name and declaration order remain canonical. A conflicting
  repeat triggers a fatal check naming both registrations. Importing a null resource is fatal. Structured and byte-address buffers use ordinary
  physical buffer identity and can be imported with the same access contract.
  Use graph-created buffers and owned graph uploads for graph-managed contents.
- Graph-created resources begin at `ERHIAccess::Discard`, require a stored
  producer before any read or load, and default to no final state (`ERHIAccess::None`). Renderer frame-local
  targets use that default; consumers declare their next access on the pass.
  Explicit final states remain for external boundaries and extraction.
- `QueueTextureExtraction` and `QueueBufferExtraction` retain the producers
  needed for the complete resource and request its final access. Every
  extracted texture subresource needs valid stored contents. Multiple destinations
  can receive the same resource. Each output slot must be distinct. Keep destinations
  alive through execution. Successful execution publishes counted references
  together. Abandonment or failure leaves the previous values in place.
  Consumers on independent timelines still need GPU ordering.
- Declare texture aspects, mips and array layers precisely. Nonoverlapping
  subresources can have different producers. Buffer uses synchronize the
  whole buffer, including indirect argument buffers. Views and transfers
  select their actual byte intervals.
  A read or extraction requires an earlier producer or valid imported contents.
  A partial write produces the buffer. The caller must ensure that the bytes
  actually consumed contain valid data. A sibling write cannot satisfy an
  input of the same pass.
- Required access cannot contain `Discard`. Discard is producer intent and
  is carried separately from the expected-before access state.
- An attachment `Load` requires prior contents. A `DontCare` store invalidates
  its contents and cannot satisfy a later producer requirement.

### Transient Backing Aliasing

RDG may share storage between compatible transient resources when the
device and allocator support it. Either can decline a candidate. Correctness
must hold with ordinary pooling or independent allocations.

`FRDGResourceAllocator::Resolve` takes immutable requests in acquisition
order and the graph resource count. Only live internal resources have
requests. Each inclusive graphics interval covers the required transfers.
A previous interval must end strictly before its successor begins.
The allocator binds one backing per requested graph ID through
`FRDGPlacementWriter`. It can choose independent storage, reuse a pooled
object or create distinct alias objects sharing one allocation. Only
discardable, unextracted resources can alias. The default pool schedules
a declined alias group as ordinary objects.

The returned `FRDGPlacementPlan` owns the reservation. It exposes read-only
placements indexed by graph ID, including the actual predecessor and terminal
owner after fallback. Alias roots use graph IDs. RDG records acquire, handoff
and final discard for distinct alias objects at the scheduled boundaries.
Extraction detaches an ordinary object from the pool during preparation and
publishes it after recording.

Read back transient data before discard or extract the resource to keep
its contents. A native reference alone cannot extend the logical lifetime.
See [RHI transient ownership](../RHI/RHIResourceTransitions.md#transient-ownership-and-reuse)
and [pool scheduling and retention](RenderGraphExecution.md#allocation-and-retirement).

## Typed Pass Parameters

`AllocParameters<T>()` constructs one registered standard-layout parameter
object in builder-owned aligned storage. The metadata for `T` owns its stable
structure name, size, alignment and member descriptions. Each member has one
`EShaderParameterType`. RDG derives texture, buffer and uniform traversal
from these types, including fixed arrays and nested parameter structures. A default-constructed
texture, buffer, view, or attachment reference omits that resource use.
Declare fields with BEGIN and END macros so the C++ member and its metadata use
the same field declaration. Put each field invocation on its own line.
The owning translation unit defines the metadata accessor.

```cpp
BEGIN_RDG_PARAMETERS(FSceneReadParameters)
    RDG_PARAMETER_FIELD(SceneColor, (FRDGTextureParameter), ERHIAccess::GraphicsShaderRead)
END_RDG_PARAMETERS();
DEFINE_RDG_PARAMETERS(FSceneReadParameters)
```

The C++ element type determines the resource category, including for arrays.
Supply a fixed access for `FRDGTextureParameter` and `FRDGBufferRef`.
Omit it for views, nested parameters, uniform references and access wrappers. Texture bindings select
subresources. Buffer dependencies cover
the whole resource. Attachment actions belong to the bound slots.

`FRDGTextureAccess` and `FRDGBufferAccess` carry `Access` and `bDiscard`
alongside the resource reference and, for textures, the subresource range. Their typed
metadata constructors describe category and shape only. One cached layout can
serve graphics, compute, and copy declarations without retaining instance or
graph state. Submission validates both forms and registers distinct resources.
Compilation resolves exact accesses from immutable resource declarations.

RDG uses `IsWritableAccess` on `ERHIAccess` to identify writes. A writable
binding with `bDiscard` set requires no earlier contents for the affected
region. It still participates in synchronization. Read-only bindings cannot
discard. Use `RDG_SHADER_STORAGE_BUFFER_SRV(Name)` for a storage buffer input
and `RDG_SHADER_STORAGE_BUFFER_UAV(Name, Discard)` for a writable binding.
Set `Discard` to false for a read-modify-write operation.

All builds validate resource category, handle ownership and texture ranges
even for culled passes. Debug and Release also validate the pass domain.
The same checks apply to each element of a fixed array.

Use `ERHIAccess::IndirectArgumentRead` for an indirect argument buffer.
Graphics and compute passes supply the record offset at the command.
Dependencies, barriers, extraction and queue handoffs use the whole buffer.

Declare every resource, attachment, nested resource structure and shader binding
in metadata. For hand-authored tables use `RDG_MEMBER(Owner, Field)` or
`RDG_UNIFORM_CONSTANTS(Owner, Field)`. Both derive storage and offset from the
actual member. Shader registration and RDG share traversal of inline structures
and arrays. Uniform references remain leaves. RDG derives value fields on
demand with absolute byte offset, array count, stride, type, access and discard.
It sorts texture and buffer fields by host offset for unused binding removal.
The same traversal emits the native uniform layout and resource offsets in
declaration order before sorting.
Plain CPU fields and padding need no entries. Declare ordinary shader resources with the standard
shader field macros. RDG ignores ordinary bindings when deriving accesses.

`AllocParameters<T>()` returns a graph-owned `T*`. Submit it to the same builder
as `const T*`. From first submission onward all aliases must leave resource
declarations and shader bindings unchanged. A producer may retain a reference
to a separate CPU-only result field and
publish its value during resource resolution. It must write once, after its
inputs are ready and before recording starts. Consumers read the same
graph-owned block after publication. Copying the field during declaration
does not capture a later update. Resource discovery, culling and scheduling
must never depend on such a field.

Further passes may reuse the same object. Shader helpers that clear unused fields require a fresh
mutable block. Recording callbacks that accept parameters receive a const
reference to the submitted object.
Uniform references must belong to the same graph.

Explicit capture reads the frozen resource declarations for field paths and ranges.
Submission validates handles and texture ranges immediately. Deferred buffer
views and transfers validate against final capacity before allocation.
Debug and Release additionally diagnose incompatible access and overlapping fields. Production and test passes submit
a complete parameter object and a typed callback through `AddPass`. Passes with
no resource dependencies use an empty parameter structure.

The graph's CPU arena owns pass parameters and other graph objects. Callers
must stop using pointers at builder destruction. The arena destroys nontrivial objects in reverse
construction order before releasing storage. Culling and early execution
returns preserve parameter storage.
Raster options are available at initial setup. Color slots are contiguous
from zero and precede the optional depth/stencil slot.

During recording, `GetRHI()` reads the physical binding prepared for a resource,
view or uniform buffer. Only use references declared by the pass. Check optional
references before dereferencing them. A view also declares its parent resource,
so `View->Texture->GetRHI()` can return the parent texture. Access stays limited
to the declared range and access mode.

With `DO_CHECK`, a thread-local scope checks membership in the current pass.
Views and uniform buffers require the exact declared logical reference. With
checks disabled, resource lookup needs no recording context. An undeclared
access is invalid even when it returns a non-null binding.
`AddEnqueueCopyPass` declares a transfer read and checks the requested range
against the resolved buffer capacity during recording.

Capture and validation errors walk metadata on demand to create paths such
as `FGBufferPassParameters.RenderTargets.Output[0]`. It includes absent array
elements and fields behind unbound uniforms.

### Runtime Attachment Boundaries

The derived layout records one offset for `FRenderTargetBindingSlots`.
RDG reads `Output` and `DepthStencil` directly from the slots. Capture uses
the same typed fields to report each color slot, resolve and stencil plane.
`FRDGColorAttachmentBinding` and `FRDGDepthStencilAttachmentBinding` carry exact
texture ranges, runtime load/store actions, and conservative attachment access.
RDG derives `bDiscard` from each plane’s load action. Writable attachments
with `Load` read and write existing contents.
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
Native attachments require one mip and one array layer. Neither binding
supports shader decoration.

The graph resolves
native attachments from the submitted slots, including their formats, sample
counts, actions, resolve targets and depth/stencil access. Render passes preserve
attachment access. RDG emits transitions for subsequent sampling, copies
and presentation. Framebuffer extent follows the selected view mip. Metal
selects the declared mip level and array slice.

RDG manages the native render pass for `Raster`. Raster parameters use
`FRenderTargetBindingSlots` directly or as a nested `RenderTargets` member. Shader parameter structs declare it with
`RENDER_TARGET_BINDING_SLOTS()`. Each active color array index selects the corresponding shader output slot.
Active indices must be contiguous from zero and can be assigned in any order.
`RenderTargets.DepthStencil` selects the exact depth slice. Choose whether
to add a raster pass during graph construction so later passes declare
the selected attachments.

Set `ClearValue` directly on each color or depth/stencil binding that
requests a clear. RDG can
share a native scope across compatible managed passes or record them
separately. Both paths must preserve the
attachment identity, selected planes, clear values, load and store effects,
resolve contents and dependencies of each logical pass. A consumer must see
the resolved image before reading it. A manual scope remains under caller
control.

GBuffer, Contact Shadow fragment, water shading, forward, hybrid bootstrap and sorted translucency use graph-owned raster boundaries. Production deferred uses the same graph-owned raster boundaries.
The forward and deferred paths validate required base-scene inputs while building
each view. Sorted translucency loads the scene attachments and continues after a
rejected draw. Post-process materials, Bloom and display consume the resulting
textures directly.
Sampled depth is a separate declared read in the production lighting callback.
The compiler derives subsequent attachment and sample transitions from
declared uses, independently of the predecessor's runtime route.

### Reflected Shader Composition

A shared C++ declaration supplies graph members and shader host offsets.
Shader registration accumulates nested offsets once. Each shader instance
selects the fields present in reflection and uses their descriptor coordinates
and precise buffer types. Graph lowering owns dependencies and transitions.

For formatted buffers use a texel descriptor in the shader and pass a format
to `CreateSRV({Buffer, Offset, Size}, Format)` or `CreateUAV`. The actual
view format determines the native view type. RHI checks compatibility when
the shader parameters are submitted.

Use RenderCore's [compute dispatch helpers](../Shaders/ShaderParameters.md#compute-dispatch)
for fixed, deferred and indirect work.

### Screen draws

Use Renderer `Renderers/ScreenPass.h` to register a triangle draw. Call
`FScreenPassViewInfo::Prepare` on the render thread to initialize shared
geometry and retain both buffers, the declaration and the default rasterizer.

```cpp
const auto Output = FScreenPassRenderTarget::FromRect(Texture, Rect, Load);
P->RenderTargets[0] = Output.GetRenderTargetBinding();
AddDrawScreenPass(Graph, Name, Screen, Output.GetViewport(), Pixel, P);
```

Derive the sampling region from `Source.GetViewport()` when needed. Use its pixel rectangle,
inverse extent or UV rectangle when filling shader uniforms. The output
viewport controls the hardware viewport and scissor independently. Use
`Load` to preserve pixels outside a partial draw. Attachment clears cover
the selected mip and slice. An explicit clear value overrides the texture
description, including for imported textures.

The pixel-only form selects the post-process vertex shader. Specify both
shaders for a different vertex program or use `FScreenPassPipelineState`
for blend, depth/stencil and rasterizer overrides. Automatic binding trims
and submits with the same pixel shader. Custom binding receives the
command list and registered parameters and retains all declared resources.
Recording completes the local initializer from the active attachments
with `ApplyCachedRenderTargets`, including resolves, sample count and depth
access. See [screen pass preparation](LoadPreparation.md#screen-pass-preparation).

Declare every runtime input candidate before registration. Use custom binding
when multiple stages consume resources or material metadata selects the input.
Both paths may record on workers. Keep feature statistics and history changes
out of draw callbacks. After `Execute`, `Graph.IsPassCulled(Handle)` reports
whether compilation discarded a pass. A retained pass may still issue zero
commands. This query does not establish draw success or GPU completion.

Two callers use `DrawScreenPass` inside a larger raster scope. Mixed family
clears change rectangles and uniforms per view while writing color and depth.
The editor grid shares depth and alpha ordering with gizmos and simple elements.
Local light volumes use their own indexed geometry.

For ordering, declare resource uses or add a pass dependency. See
[queue policy](RenderGraphExecution.md#execution-plan-and-queue-policy).

### Parallel raster recording

Use `AddDispatchPass` for independent CPU draw ranges sharing one set of
raster attachments. The dispatch callback runs only for retained passes.
Range callbacks can use declared graph references directly or capture
prepared native bindings by value. Each range receives an exclusive command list and sets its own viewport, scissor
and draw state. Static uniform slots come from the parent.

```cpp
Graph.AddDispatchPass("Geometry", P, ERDGPassFlags::Raster,
    [Pass](FRDGDispatchPassBuilder& Builder, const FParameters& Params) {
        const auto Args = GetMeshDrawCommandOverrideArgs(Params.InstanceCulling);
        for (const auto Range : Pass->Ranges)
            Builder.Launch([Pass, Args, Range](FRHICommandList& List) {
                Pass->RecordRange(List, Args, Range);
            });
    });
```

`AddPrerequisite(Task)` gates range recording. Keep the parent callback
independent of that task's unfinished data. Capture any temporary values
needed after the callback returns by value. Inspect range results after
`Graph.Execute` returns. For example, the view checks mesh draw status
there before publishing HZB feedback. A later pass can record concurrently
even with an [explicit graph dependency](RenderGraphExecution.md#compilation-and-ordering).

### Shader binding and resource trimming

The compute and fullscreen helpers use their selected shaders to clear unused graph bindings
before registering the pass. The fullscreen helper uses graph-owned raster
boundaries. For multiple draw ranges see [parallel raster recording](#parallel-raster-recording).

Call `ClearUnusedGraphResources(Shader, Parameters)` before registration only
when one shader permutation accounts for all shader views in its own
`FParameters`. Fullscreen passes use the fragment shader. The unified binding table follows increasing host offsets, independent
of reflection order. Unbound views are cleared, including all elements of an unused nested
array. Uniform references and fixed-function dependencies stay declared.
Pass culling sees only the remaining dependencies.

Call `SetShaderParameters(Commands, Shader, Parameters)` with a complete
shader parameter value. This can be a nested block or a local copy. During
recording, a draw may select any view or uniform buffer declared by the pass
with the required access. Debug checks validate the selected references
against the pass declarations independently of their field positions.
Submission binds prepared logical texture views for their declared subresources, carries exact
buffer view ranges, and submits all selected graph and ordinary shader fields
in one RHI parameter command. A graphics shader requires a graphics pass and a
compute shader requires a compute pass. SRVs require graph read authority and
the matching shader-readable access. Storage images and writable storage
buffers require graph write authority and the matching read/write access.
Shader texture and buffer fields require explicit RDG SRVs or UAVs. The
consuming pass determines shader access for each view, including views in
uniform buffers. Direct resource and access fields declare dependencies only.
Recording consumes prepared views without creating or looking up native views.

Fixed arrays bind in element order and must match reflection extent. The
selected shader may omit a graph binding from reflection. Each reflected graph
binding requires a populated resource for every element at submission, with
missing resources rejected before RHI recording.
Attachments and explicit accesses have no shader bindings.

When a draw chooses its input during recording, declare each candidate during
graph setup. Display mapping selects a declared texture SRV and binds its
prepared view through `GetRHI()` for both Copy and FXAA. When Bloom is disabled,
the Bloom slot uses the selected color view and the draw sets Bloom intensity to
zero. Cloud composition selects its cloud texture during graph setup.

Declare an indirect argument buffer, copy source/destination or readback source
as an operation on the command list. Declare color and depth attachments with
their load/store actions. A shader input already represented by a graph field
contributes its own access. Diagnostics preserve the field path and the name
and descriptor type of a static shader binding. See [capture interpretation](RenderGraphDiagnostics.md#validation-and-capture).

## Production Authoring Contract

Use the [authoring sequence](#reading-and-calling-the-graph),
[typed parameters](#typed-pass-parameters) and
[composed shader binding](#reflected-shader-composition) contracts above.
Declare exact cross-pass access and explicit external-effect roots.
Prepare resources before callbacks and preserve graph-owned transitions. Do not add hidden inter-pass resources, mutable string blackboards or
observer-controlled execution.

Use `RenderContractTests` for graph semantics and the owning renderer's
output tests for production wiring. Retain backend equivalence checks
when access or transition behavior changes.

### Native Test Fixtures

`RDGTestParameters.h` provides typed fixtures for compiler and backend tests.
Its helper copies the fixture into builder-owned storage and calls the public
`AddPass`. Invalid handles, ranges and access combinations are checked at
submission. Exercise graph-wide validation through `Execute`. Use pass callbacks,
extraction results, and readbacks to verify observable work. Batch boundaries,
intermediate signals, and the choice
among legal schedules are internal to RDG. For example, check the access
of each affected subresource when the consumer runs. A change in the
number of transition records alone should leave that test passing.

## Related Contracts

- [Render graph execution](RenderGraphExecution.md) owns dependency ordering, access, retirement and queue policy.
- [Render graph diagnostics](RenderGraphDiagnostics.md) owns capture contents, validation and CPU timing.

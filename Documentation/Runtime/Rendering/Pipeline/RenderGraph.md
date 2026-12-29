# Render Graph

Summary: Define how callers declare, parameterize and submit one frame-local render graph.

Modules: RenderCore, RHI

Last reviewed: 2026-12-28

## Reading and Calling the Graph

The authoring sequence follows the same setup/execute separation as
[UE Render Dependency Graph](https://dev.epicgames.com/documentation/en-us/unreal-engine/render-dependency-graph-in-unreal-engine):

1. Create a frame-local `FRDGBuilder`. Call `BeginCapture()` before the first
   pass if detailed inspection is needed. Register external resources or
   declare graph-owned textures and buffers.
2. Call `AllocParameters<T>()`, fill the declared inputs and outputs, then pass
   the pointer to `AddPass` or `AddRasterPass`. Repeat in
   producer-before-consumer order. Callbacks of retained passes run during execution.
3. Queue extractions for resources needed outside the graph, or mark passes with
   external effects as roots. Call `Execute(CommandList, Allocator)` once before using extracted outputs.
4. Read `GetTiming()` on any graph. For a graph that opted in, use
   `Capture()` to copy the recorded diagnostics.

A callback accepting `FRHICommandList&` permits concurrent recording.
Use `FRHICommandListImmediate&` when the operation requires the immediate
context. Both signatures borrow graph-owned parameters and derive resource
dependencies from their fields. Raster callbacks may omit the parameter
argument when they only need the bound attachments. RDG chooses how to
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
- `RDG/RDGResourceAllocator.h` for allocation requests, backing publication and retirement.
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

An RDG uniform buffer can contain texture SRVs, storage buffer SRVs, samplers
and one inline constant block. RDG tracks uniform buffer references independently
of resource fields so a constant-only buffer can supply a static slot without
adding a resource transition. RDG prepares the declared views before building
the resource table. Shader-visible SRVs and samplers consume table indices in
declaration order. Samplers require no transition. A single uniform constant
block supplies the constant bytes. CPU-only fields need no binding.

RDG resolves logical texture and buffer accesses against their live backings
when recording commands. The recorded RHI commands own the transition data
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
Compilation validates resource producers. Graph authors declare work without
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
Only the element count may be deferred. Resource setup tasks finish before
capacity callbacks run. `FRDGBufferViewDesc` selects a fixed byte interval
or a prefix capped by the storage descriptor limit. A cap never truncates
an explicitly sized view. Uploads own their payloads and validate their
operation bounds once capacity and data are available.

`CreateSRV` and `CreateUAV` return graph-owned, typed view pointers. Texture views select a subresource range. Before recording the first retained pass that declares a logical texture SRV or UAV, RDG prepares its native view from the physical texture's view cache. Later passes reuse it. A view used only by culled passes is never prepared. During recording, `GetRHI()` returns the prepared view only if the current pass declared that logical reference. Storage-buffer views select a byte offset and nonempty byte count. Resolution validates the RHI view interpretation and alignment (structured stride or four bytes for byte-address storage). RDG prepares a native buffer view once for the first retained use. Shader bindings and uniform buffers consume the same view and range. The RHI binding retains the typed view. Read declarations select SRVs. Write and read/write declarations select UAVs and keep distinct dependency semantics. Extraction publishes the parent and final access. For fixed-function commands, declare the buffer and pass offsets to the command.

`AddCopyBufferPass` takes destination and source buffers, their offsets and one byte count.
RDG synchronizes whole buffers and preserves bytes outside the destination range.
Copies within one buffer require disjoint intervals and a graph allocator for
temporary storage. The RHI requires distinct transfer read and write states.
For GPU buffer readback, declare the source with `RDGCopySource` and record
`EnqueueRDGBufferReadback` with that field, an offset and a byte count. The RHI readback request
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
- `QueueTextureExtraction` and `QueueBufferExtraction` retain the producers
  needed for the complete resource and request its final access. Every
  extracted texture subresource needs valid stored contents. Each resource
  can be extracted once and needs a distinct destination. Keep destinations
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

Every use of the prior occupant must precede the successor, including
accesses on other queues and the transfers needed to release ownership.
RDG proves this ordering before offering shared storage. Ordinary allocators
only implement `Acquire`. An allocator may decline `TryAcquireTransient` when
the source is null, leaving the output untouched. RDG then uses ordinary
allocations for the affected resources.

Accepting the offer commits the allocator to create a distinct native object
on the same physical allocation whenever RDG supplies a source backing.
RDG validates physical identity, records the actual source for diagnostics
and establishes a memory handoff before use.
Each logical resource retains its own state. External and extracted
resources must keep their contents for the owning caller.

Read back transient data before discard or extract the resource to keep
its contents. A native reference alone cannot extend the logical lifetime.
See [RHI transient ownership](../RHI/RHIResourceTransitions.md#transient-ownership-and-reuse)
and [renderer pool retention](RendererFramePreparation.md#resource-lifetime-classes).

## Typed Pass Parameters

`AllocParameters<T>()` constructs one registered standard-layout parameter
object in builder-owned aligned storage. The metadata for `T` owns its stable
structure name, size, alignment, and ordered member descriptions. Supported
members are texture, buffer, color attachment,
depth/stencil attachment, and managed-texture wrappers. Members may also be
fixed arrays or nested registered parameter structures. A default-constructed
texture, buffer, view, or attachment reference omits that resource use.
Declare fields with BEGIN and END macros so the C++ member and its metadata use
the same field declaration. Put each field invocation on its own line.
The owning translation unit defines the metadata accessor.

```cpp
BEGIN_RDG_PARAMETERS(FSceneReadParameters)
    RDG_PARAMETER_FIELD(SceneColor, (FRDGTextureParameter), MakeRDGTextureReadMetadata)
END_RDG_PARAMETERS();
DEFINE_RDG_PARAMETERS(FSceneReadParameters)
```

The C++ element type selects the RDG member kind, including for arrays.
The member kind determines the resource category and whether the pass manages
transitions. Texture bindings select subresources. Buffer dependencies cover
the whole resource. Attachment actions belong to the bound slots.

`FRDGTextureAccess` and `FRDGBufferAccess` instead carry `Use`, `Access`, and
`bDiscard` in each instance alongside the resource reference and, for textures, the subresource range. Their typed
metadata constructors describe category and shape only. One cached layout can
serve graphics, compute, and copy declarations without retaining instance or
graph state. Submission validates both forms and registers distinct resources.
Compilation resolves exact accesses from immutable resource declarations.
A dynamic read cannot write or discard, and write/read-write requires write
access. All builds validate resource category, handle ownership and texture ranges
even for culled passes. Debug and Release also validate the pass domain. Dynamic access has no managed exit
state. The same checks apply to each element of a fixed array.

`MakeRDGIndirectArgumentMetadata` fixes one buffer member to read-only
`IndirectArgumentRead`. It is legal in graphics and compute passes, cannot be
decorated as a reflected shader binding, and leaves the record offset to the
command. Dependencies, barriers, extraction and
queue handoffs use the whole buffer.

Declare every resource, attachment, nested resource structure and shader binding
in metadata. Typed field declarations bind the C++ field and its description
together. Handwritten declarations must maintain the same correspondence.
Layout construction checks declared offsets, ordering, bounds and resource
wrapper types and alignment. Plain CPU fields and padding need no entries. Use
`MakeRDGOpaqueMemberMetadata` for shader inputs such as samplers and constant data.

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

A typed pass records commands using its const submitted parameters. A texture or buffer
reference exposes its physical backing through `GetRHI()` while the executing pass
declares that graph resource. A copied reference to the same logical resource is valid.
The graph owner and resource index distinguish separate imports and graphs. Access
outside recording or to an undeclared resource fails. A texture or buffer view and
an RDG uniform buffer additionally require the exact declared logical view or uniform
buffer. Their `GetRHI()` returns null when the declaration is absent. Check optional
references before dereferencing them. A view declaration authorizes that view. For the parent texture, use the declared view's `GetParentRHI()`; direct access through the texture reference requires a separate texture declaration.

RenderCore installs the recording scope on the command list passed to the
callback and restores the previous scope on return. Delegated draws receive
native resources from their caller. Shader submission validates the frozen parameter allocation.
Readback requires a declared transfer read and checks the operation against buffer capacity.

Capture and validation errors walk metadata on demand to create paths such
as `FGBufferPassParameters.RenderTargets.Output[0]`. It includes absent array
elements and fields behind unbound uniforms.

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

For a manually recorded raster boundary, set `bManualRenderPass` and call
`FRDGBuilder::GetRenderPassInfo(Commands)` inside the callback. The graph resolves
native attachments from the submitted slots, including their formats, sample
counts, actions, resolve targets and depth/stencil access. Render passes preserve
attachment access. RDG emits transitions for subsequent sampling, copies
and presentation. Framebuffer extent follows the selected view mip. Metal
selects the declared mip level and array slice.

By default, RDG manages the native render pass for `AddRasterPass`. Raster parameters use
`FRenderTargetBindingSlots` directly or as a nested `RenderTargets` member. Shader parameter structs declare it with
`RENDER_TARGET_BINDING_SLOTS()`. Each active color array index selects the corresponding shader output slot.
Active indices must be contiguous from zero and can be assigned in any order.
`RenderTargets.DepthStencil` selects the exact depth slice. Choose whether
to add a raster pass during graph construction so later passes declare
the selected attachments.

`FRDGRasterPassOptions` supplies color and depth/stencil clear values and
indicates whether the callback manages the native render pass. RDG can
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

For regular renderer passes, use the overloads in `Renderers/ComputePass.h` and
`Renderers/ScreenPass.h`. The compute overload takes the selected shader, a ready pipeline
and a group count, then binds the pass parameters and dispatches. The fullscreen
overload takes the fullscreen geometry, a prepared shader and pipeline object, and
the output rectangle. The caller uses the source rectangle to prepare sampling
parameters. The prepared fullscreen helper captures strong geometry buffer
references on the render thread and records with `FRHICommandList&`. A callback
requiring live render-thread state or a timing interval spanning passes
uses `FRHICommandListImmediate&`.

For ordering, declare resource uses or add a pass dependency. See
[queue policy](RenderGraphExecution.md#execution-plan-and-queue-policy).

### Caller-owned raster recording

Use `AddRasterPass` with `bManualRenderPass` when the callback owns the
native attachment scope. Obtain resolved attachments from
`GetRenderPassInfo` and preserve the declared load and store actions even
when there are no draws.

A callback that delegates draws owns the lifetime of those recordings.
Resolve graph resources in the callback and pass native bindings to the
recorders. Finish using borrowed inputs before returning. Publish any CPU
result needed by a later immediate callback and declare the dependency.
RHI replay and GPU completion can follow later.

### Shader binding and resource trimming

The compute and fullscreen helpers use their selected shaders to clear unused graph bindings
before registering the pass. The fullscreen helper uses graph-owned raster
boundaries. For custom recording, use `AddRasterPass` for graph-owned boundaries
or `AddPass` when the callback owns the native render pass and attachment
transitions.

Call `ClearUnusedGraphResources(Shader, Parameters)` before registration only
when one shader permutation accounts for all shader views in its own
`FParameters`. Fullscreen passes use the fragment shader. Registered graph
bindings follow increasing absolute member offsets, independent of reflection
order. Unbound views are cleared, including all elements of an unused nested
array. Uniform references and fixed-function dependencies stay declared.
Pass culling sees only the remaining dependencies.

Inside the pass callback, call `SetShaderParameters(Commands, Shader, Parameters)` with the registered parameter object. Binding checks the executing command list and parameter identity on the recording thread, resolves only those exact members,
binds prepared logical texture views for their declared subresources, carries exact
buffer view ranges, and submits all selected graph and ordinary shader fields
in one RHI parameter command. A graphics shader requires a graphics pass and a
compute shader requires a compute pass. SRVs require graph read authority and
the matching shader-readable access; storage images and writable storage
buffers require graph write authority and the matching read/write access.
Shader texture and buffer fields require explicit RDG SRVs or UAVs. The
consuming pass determines shader access for each view, including views in
uniform buffers. Direct resource and access fields declare dependencies only.
Recording consumes prepared views without creating or looking up native views.

Fixed arrays bind in element order and must match reflection extent. The
selected shader may omit a graph binding from reflection. Each reflected graph
binding requires a populated resource for every element at submission, with
missing resources rejected before RHI recording.
The recording scope checks pass identity and domain. Attachments, managed
transitions and explicit accesses have no shader bindings.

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
extraction results, and readbacks to verify observable work. Use `GetGPUCompletion`
for graph retirement. Batch boundaries, intermediate signals, and the choice
among legal schedules are internal to RDG. For example, check the access
of each affected subresource when the consumer runs. A change in the
number of transition records alone should leave that test passing.

## Related Contracts

- [Render graph execution](RenderGraphExecution.md) owns dependency ordering, access, retirement and queue policy.
- [Render graph diagnostics](RenderGraphDiagnostics.md) owns capture contents, validation and CPU timing.

# Render Graph

Summary: Define how callers declare, parameterize and submit one frame-local render graph.

Modules: RenderCore, RHI

Last reviewed: 2026-12-06

## Reading and Calling the Graph

The authoring sequence follows the same setup/execute separation as
[UE Render Dependency Graph](https://dev.epicgames.com/documentation/en-us/unreal-engine/render-dependency-graph-in-unreal-engine):

1. Create a frame-local `FRDGBuilder`; register external resources or declare
   graph-owned textures and buffers.
2. Call `AllocParameters<T>()`, fill the declared inputs and outputs, then pass
   the reference to `AddPass` or `AddRasterPass`. Repeat in
   producer-before-consumer order. Callbacks run later during execution.
3. Queue extractions for resources needed outside the graph, or mark passes with
   external effects as roots. Call `Execute(CommandList, Allocator)` once before using extracted outputs.
4. Inspect `Capture()` or `GetStatistics()` on the same
   builder when diagnostics are needed.

`AddPass` selects the command list from the callback signature. A callback accepting
`FRHICommandList&` records into an owned list and must be safe to run concurrently with
independent callbacks. A callback
requiring `FRHICommandListImmediate&` runs on the immediate list. Both borrow graph-owned parameters and derive resource dependencies from
their fields. Raster callbacks can take just the immediate command list when they only need the bound attachments. CPU parallel recording and async-compute queue eligibility
are separate declarations.

Include `RDG/RDG.h` for graph authoring; `RDGBuilder.inl` adapts typed callbacks.
`RDGCompile.cpp` builds the immutable logical plan. `RDGExecution.cpp` acquires transient resources at their recording boundaries and publishes
extractions only after success. These are internal stages, not caller APIs.

## Ownership Boundary

Public headers follow the contracts they expose. Include `RDG/RDG.h` when authoring
or executing a graph through `FRDGBuilder`; narrower consumers use:

- `RDG/RDGDefinitions.h` for shared enums, graph resource references, and pass handles.
- `RDG/RDGParameters.h` for parameter wrappers, metadata/layout construction,
  resolution, typed resource views, and layout validation.
- `RDG/RDGAllocator.h` for allocation requests, backing publication and retirement.
- `RDG/RDGExecution.h` for execution state, budgets, dependencies, barriers, and the logical execution plan.
- `RDG/RDGDiagnostics.h` for owning captures and observational statistics.

`RDG/RDG.h` includes these contracts, preserving the complete
graph-authoring entry point. Narrower headers do not include `RDG/RDG.h`.

`FRDGBuilder` owns declarations, parameters, callbacks, compiled
records, and retained resource references for one graph execution. Texture, buffer and view references are borrowed pointers with stable addresses until builder destruction. Pass handles are local to their originating builder. There is no public compile operation
or independently owned executable graph. Frozen resource declarations
remain in builder storage; compiled records borrow them and keep physical
backing and allocation observations in a separate execution table.
Compiled passes and the final epilogue own `FRDGBarrierBatch` records. Each
`FRDGBufferTransition` or `FRDGTextureTransition` carries its graph-local
resource ID, exact range, access handoff, and discard intent together. There
are no parallel resource-ID arrays or physical pointers in these batches.
`GetPasses()` and `GetFinalBarriers()` expose the same logical plan before and
after preparation and recording. Each recording boundary resolves live
backings into reusable temporary RHI batches; command recording copies those
payloads without modifying the compiled plan.

Graph-created textures and buffers use description-first `CreateTexture`/`CreateBuffer` declarations. `GetTextureDesc` returns an owned description snapshot for a texture in this builder; null or foreign graph references return absence, without exporting backing pointers or borrowing declaration storage.

Non-const `Execute(CommandList, Allocator)` compiles the graph, records passes, and publishes extraction outputs. The optional
`FRDGAllocator*` supplies resource allocation; omitting it is valid only when no
retained logical RHI resource requires allocation. The allocator acquires each retained resource into its graph-local backing at first use.
The builder returns ordinary resources after their last recorded use. A merged raster
pass or parallel recording group acquires its inputs before recording begins. Queue
transfers, alias handoffs and epilogue barriers extend the physical lifetime as needed.

The thread-confined lifecycle is Building -> Compiling -> Preparing -> Recording
-> Recorded. `Execute` returns void after CPU recording and extraction publication.
GPU completion is tracked separately. Reentrant or repeated execution is a
release-enabled contract violation. An exception from user recording code
terminates the process.

All declaration and mutation methods require Building through release-enabled
`requiref`, including parameter submission and allocation, resource/token
creation, extraction, uses, dependencies, roots, culling, and budget edits.
Callbacks and allocators cannot reopen authoring. The state gate does not make
concurrent calls thread-safe. External initial access must match the actual ordered entrance
state; a fresh builder cannot discover unrelated external uses or infer the
previous graph's final access.

### Failure Channels

Every build checks handle ownership and bounds, resource ranges,
explicit dependency direction, and physical resource availability. Debug and Release
also check authoring contracts such as nonempty names, pass/access compatibility,
overlapping declarations, and callback access to declared resources. Shipping trusts
these contracts. Resource and pass names may repeat. Graph-local handles identify declarations.
Compilation validates producer coverage and graph-wide budgets. The renderer can still defer optional
work during view preparation before it submits a graph.

`Capture()` provides an owning snapshot of compiler records and statistics for
inspection. Native compiler tests can seal a builder and inspect its plan
without allocating or recording commands.

The graph is the declaration and scheduling authority. It emits existing
`FRHIBufferTransition` and `FRHITextureTransition` descriptors, while RHI and
the active backend remain authoritative for validating and committing actual
execution state. Compilation never mutates a command list.

## Resource Contract

The builder returns `FRDGTextureRef` and `FRDGBufferRef` with immutable descriptions. `CreateSRV` and `CreateUAV` return graph-owned, typed view pointers. Texture views select a subresource range. Before recording the first retained pass that declares a logical texture SRV or UAV, RDG prepares its native view from the physical texture's view cache. Later passes reuse it. A view used only by culled passes is never prepared. During recording, `GetRHI()` returns the prepared view only if the current pass declared that logical reference. This check also applies to parallel command lists. Storage-buffer views select a byte offset and nonempty byte count. Creation validates the RHI view interpretation and alignment (structured stride or four bytes for byte-address storage). RDG prepares a native buffer view once for the first retained use. Shader bindings and uniform buffers consume the same view and range. The storage-buffer RHI binding submits the underlying buffer, offset, and size. For fixed-function commands, declare the resource and its exact range directly.

`AddCopyBufferPass` accepts a source and destination byte range of equal length.
RDG tracks transfer reads and writes over those intervals. The native copy uses
the submitted offsets and length, preserving bytes outside the destination range.
For GPU buffer readback, declare the source with `RDGCopySource` and record
`EnqueueRDGBufferReadback` with that field. The RHI readback request
owns staging and reports readiness or cancellation independently of graph execution.

`FindExternalBuffer(FRHIBuffer*)` returns the canonical graph-local buffer pointer, or null for unknown or null buffers. It is a read-only identity query,
not registration or access validation. Repeated GPUScene imports share native identity through registration while
retaining every parameter declaration. FindExternalBuffer avoids formatting an
already registered resource's name.
Each collection still validates the native resource's external contract, including
manually prepopulated pass declarations; a declaration alone never authorizes
skipping that check. Register or extract physical resources to cross graph lifetimes.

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
  cell, retains the final producers through ordinary value dependencies,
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
  aspect/mip/layer range. Texture tracking uses fixed aspect/mip/layer indices;
  distinct subresources remain independent. Ordinary buffers use one
  resource-wide dependency and barrier state. Buffers used for
  `IndirectArgumentRead` are split at all declared byte-range endpoints. Each
  interval tracks its own producers, readers, and access state. Byte ranges remain authoritative for bindings
  and parameter authorization, but do not establish independent graph resources.
  Buffer initialization is checked separately using coalesced byte intervals.
  Reads require prior stored writes or imported contents covering every declared
  input byte; extraction requires complete buffer coverage. Same-pass writes
  cannot initialize that pass's inputs. This validates declared coverage, not
  shader execution or the values actually written by callbacks.
- Required access cannot contain `Discard`. Discard is producer intent and
  is carried separately from the expected-before access state.
- An attachment `Load` requires prior contents. A `DontCare` store invalidates
  its contents and cannot satisfy a later producer requirement.

### Transient Backing Aliasing

`FRDGBuilderOptions::bEnableTransientAliasing` opts a builder into alias planning and defaults to
false. Renderer forwards `FSceneViewRenderOptions::bEnableTransientAliasing`, also
false by default. Compatible texture or device-local buffer descriptions are
bucketed deterministically. Each candidate must follow every prior user on both
logical queues, including epilogue transitions; first/last scalar positions are
only an additional same-submission ordering check. Planning adds no waits to
force reuse. External, extracted, explicitly finalized, CPU-accessible resources
and acquisitions inside merged raster passes are excluded.

`ExecutionPlan.AliasingHandoffs` and allocation requests preserve the logical
proof. Capable allocators return distinct resource objects sharing one allocation
ID and explicitly identify `AliasSourceId`; independent allocation remains the
fallback. Execution validates this relation when acquiring the successor. Recording acquires
reused pooled backing at its first use and emits memory handoffs before alias
pass bodies, alongside the required queue acquires and initial transitions. Texture layouts and buffer state remain per resource.
Native resource owners and existing retirement proofs keep backing alive through
all GPU uses; a planned handoff is never a CPU recycling/completion proof.
Captures distinguish planned handoffs from actual `AliasSourceId` publication.

## Typed Pass Parameters

`AllocParameters<T>()` constructs one registered standard-layout parameter
object in builder-owned aligned storage. The metadata for `T` owns its stable
structure name, size, alignment, and ordered member descriptions. Supported
members are texture, buffer, token, color attachment,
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
graph state. Submission snapshots both forms into the same canonical uses;
compilation and lazy diagnostics never reread access from the parameter object.
A dynamic read cannot write or discard, and write/read-write requires write
access. All builds validate resource category, handle ownership and exact range
before culling. Debug and Release also validate pass domain and shader decoration. Dynamic access has no managed exit
state. Fixed arrays follow the same traversal as static wrappers.

`MakeRDGIndirectArgumentMetadata` fixes one buffer member to read-only
`IndirectArgumentRead`. It is legal in graphics and compute passes, cannot be
decorated as a reflected shader binding, and preserves its exact record range
in dependencies, barriers, captures, budgets, extraction, and queue
handoff planning.

The first typed use in each module compiles that constexpr-friendly metadata
into one function-local immutable `FRDGParameterLayout`. The layout owns
root-relative leaf and element offsets, deterministic field paths, compact
category indices, an offset-sorted authorization index, and a name-sorted
shader-binding index. Every allocation of a type shares its layout. Malformed metadata is fatal during layout construction. Allocations and compiled
passes carry the exact layout pointer, so no process-global metadata registry or
metadata-address lookup participates in graph lifetime.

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

The first submission makes the parameter object read-only. Further passes may
reuse the same object. Shader helpers that clear unused fields require a fresh
mutable block. Each submission scans the layout elements once to lower present fields into
the canonical compiler use model. Submission validates parameter storage, handles and ranges before publishing the pass.
Debug and Release additionally diagnose incompatible access and overlapping fields. The public `AddPass` requires a parameter
object and a typed callback; raw declarations and resource-view callbacks are
private test-accessor operations. Both test and production callbacks enter one
erased callback slot and one recording path. Debug and Release reject manual use injection on a parameterized pass.

Parameter storage and destructor records remain owned by the builder. Objects
are destroyed in reverse allocation order when the builder dies, not when a
pass is culled or execution returns early. Compile, retained-backing, callback, and normal execution paths
therefore observe one stable immutable parameter object for its complete graph
lifetime.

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
with its normalized use. Manual uses have an empty parameter path.

### Runtime Attachment Boundaries

`FRDGColorAttachmentBinding` and `FRDGDepthStencilAttachmentBinding` carry exact
texture ranges, runtime load/store actions, and conservative attachment access.
`NormalizeRDGAttachment` is the common policy for submission and native layout
construction. Writable attachments with `Load` read and write existing contents, `Clear` and `DontCare` write
a discarded new version, and store `DontCare` invalidates that range. Depth
bindings with `DepthStencilRead` require `Load` and `Store`, declare a read dependency, and use a read-only depth attachment layout. Depth bindings admit the depth aspect only; independent stencil intent is rejected.
Native attachments require one mip and one array layer. Neither binding carries
a managed result state or supports shader decoration.

For a manually recorded native render pass, `GetAttachmentView()` checks the texture, range, access and load/store actions against the frozen attachment declarations. A copy of a declared binding yields the same attachment. Empty bindings yield an empty view. The graph retains its snapshot for transitions, graph-owned raster boundaries, and diagnostics. `MakeRDGNativeAttachmentBinding` owns
the exact native texture view until `BeginRenderPass` records its own references.
Binding it verifies the complete declared layout against the supplied native
pass, including load/store, format, samples, and access. Unsupported view ranges
and mismatched layouts fail explicitly. `MakeRDGAttachmentLayout` leaves both
entry and exit in the declared attachment access; RDG supplies transitions for
subsequent sampling. RHI replay still validates and commits physical states.
Framebuffer extent follows the selected view mip. Metal native attachments
select both the declared mip level and array slice.

Renderer `MakeGraph*` layout helpers use this policy. Legacy layout helpers keep
their managed publication contracts. Pipeline and recording callers must select
the same helper; full layout equality and pipeline cache keys include actions
and entry/exit state, so the two policies are distinct cache entries.

`AddRasterPass` owns native Begin/End boundaries around the recording callback. Raster parameters use
`FRenderTargetBindingSlots` directly or as a nested `RenderTargets` member. Shader parameter structs declare it with
`RENDER_TARGET_BINDING_SLOTS()`. Each active color array index selects the corresponding shader output slot.
Active indices must be contiguous from zero and can be assigned in any order.
`RenderTargets.DepthStencil` selects the exact depth slice. Resource tracking, native binding, and merge
compatibility use the same frozen declarations. Native binding and merge comparison visit
color slots in order, followed by the optional depth slot. Raster options provide clear values and `bAllowMerge`.
Choose whether to add a raster pass during graph construction so downstream passes declare the selected attachments.

Recording resolves counted attachment views when opening the native render pass. Consecutive
compatible passes merge within one submission only: exact attachment identities,
ranges and accesses must agree, intermediate stores must preserve contents and
subsequent loads must be `Load`. A texture transition for a first graphics shader read can move
to the first pass of the group if no earlier group member used the affected subresources.
Compilation fixes the first and last pass of each merged interval before emitting native
barriers and their handoffs. The group acquires resources at its first pass and releases
them at its last, subject to epilogue and extraction lifetimes. Diagnostics use the same
interval for barrier placement and keep the parameter declaration at its logical consumer.
A read-only buffer barrier can move to the group prologue when its tracked range has
no earlier user in the group. For ordinary buffers, a write followed by a read of the
same buffer keeps the pass boundary even when the declared byte ranges are disjoint.
A raster pass that writes any non-attachment texture or buffer forms its own group,
even when later passes never read that resource. Read-only inputs and logical tokens
do not count as GPU writes. Managed transitions and queue/submission frontiers still prevent merging. The first load/clear
and final store remain native operations; internal attachment ordering is captured
as `RasterOrdered`, excluded from executable barrier counts.

GBuffer, Contact Shadow fragment, water shading, forward, hybrid bootstrap and sorted translucency use graph-owned raster boundaries. Production deferred uses the same graph-owned raster boundaries.
The forward and deferred paths validate required base-scene inputs while building
each view. Sorted translucency loads the scene attachments and continues after a
rejected draw. Post-process materials, Bloom and display consume the resulting
textures directly.
Sampled depth is a separate declared read in the production lighting callback;
no attachment access is selected from a predecessor's runtime route. AO/cloud multi-operation callbacks and hit-proxy layouts retain their
explicit managed contracts. Their declared result access remains an input to
the compiler's subsequent ordinary attachment/sample transitions.

### Reflected Shader Composition

A texture or buffer parameter member may additionally declare one reflected
shader binding role with
`WithRDGShaderBinding`. That annotation names
the binding and its `Texture`, `StorageImage`, or `StorageBuffer` type on the
same member that owns graph use, access, range, and array extent.
It never appends a hidden graph use: graph lowering remains authoritative for
dependencies and transitions, while cached shader reflection remains
authoritative for set, binding, and descriptor-array coordinates.

For regular renderer passes, use the overloads in `Renderers/ComputePass.h` and
`Renderers/ScreenPass.h`. The compute overload takes the selected shader, a ready pipeline
and a group count, then binds the pass parameters and dispatches. The fullscreen
overload takes the fullscreen geometry, a prepared shader and pipeline object, and
the output rectangle. The caller uses the source rectangle to prepare sampling
parameters. The optional `BeforeDraw` callback runs inside the RDG raster pass,
before binding shader parameters and drawing. Returning `false` skips parameter
binding and drawing. RDG still applies the attachment load and clear actions.

These Renderer helpers use their selected shaders to clear unused graph bindings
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
tokens, managed-transition wrappers, dynamic arrays, null descriptors, and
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

### Low-Level Compatibility Boundary

Raw pass creation (`AddTestPass`) and manual `Use*` methods are private.
The native-only `RDGTestAccess.h` friend accessor retains raw compiler and RHI
transition oracles, plus existing synthetic allocator/renderer fixtures. It
also adapts old resource-view callbacks at submission time; recording never
dispatches between callback forms. Production code cannot call these methods.
The test injection boundary retains invalid-handle and mixed-authority checks
so malformed fixtures fail deterministically without corrupting frozen uses.

`RendererSceneContractTests` additionally scans production Renderer C++ source
for manual uses and non-parameterized pass authoring. Compiler tests keep raw
oracles independent of parameter lowering; typed callback tests exercise the
public API directly.

## Related Contracts

- [Render graph execution](RenderGraphExecution.md) owns compilation order, dependency
  kinds, barrier batches, submission batching and queue policy.
- [Render graph diagnostics](RenderGraphDiagnostics.md) owns capture contents, structural budgets and CPU timing.

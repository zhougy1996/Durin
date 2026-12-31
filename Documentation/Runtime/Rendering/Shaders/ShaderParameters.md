# Shader Parameters

Summary: Define compiler-owned resource allocation, typed binding and graph/RHI submission boundaries.

Modules: RHI, RenderCore

Last reviewed: 2026-12-30

## High-Level Flow

Declare `FParameters` with `BEGIN_SHADER_PARAMETERS` and typed resource
macros; register it through the shader type. Compilation owns descriptor
coordinates. Shader-map initialization resolves bound content and caches
`FShaderParameterBindings`. Ordinary `SetShaderParameters` reads those offsets;
RHI receives resolved resources and retains their views/ranges through replay.

## Fixed-layout boundaries

Ordinary shader declarations and generated emitters omit `vk::binding` and HLSL
resource `register(t/s/u/bN)` coordinates. Do not add resource-role slot tables
or share an allocation merely because names/source modules match. Storage image
formats and vertex/output locations are separate constraints.

`FShaderSourcePolicyTests.FixedLocationsRequireExactBoundaryExceptions` in
`ShaderReflectionTests.cpp` scans the Shaders/Source/Tests/Plugins trees of every
`Durin.dworkspace` project, including inline sources and emitters. Third-party
and build/output trees are excluded. Exact file/test exceptions specify allowed
coordinates and reasons; stale or changed exceptions fail. This is a source
syntax guard; numeric provider changes still require review against reflection.

Approved exceptions cover independent low-level RHI/native fixtures and
controlled ContactShadow relocation cases. Native MSL buffer/texture/sampler
indices and synthetic reflection/negative inputs are not production conventions.
The executable exception table is authoritative; there is no directory exemption.

## Registered parameter layouts

`FShaderParametersMetadata` describes names, C++ offsets, kinds, array extents,
optionality, owners and Draw/Pass scope. C++ offsets never choose GPU locations.
Use `SHADER_PARAMETER_STRUCT_INCLUDE(ParameterOwner, Member)` to embed a typed
parameter group at its actual C++ offset. Included leaves keep their shader
binding names and their full member paths in the schema. A collision reports
both paths. Data-driven nested structures prefix emitted names with the parent
member. Whole-layout aliases can reuse the original parameter type.
Shader member types identify the host representation and determine the RHI
descriptor type. Ordinary resources and graph views share one offset-ordered
resource sequence in RDG shaders. Uniform ranges and graph uniform references
have separate binding lists. Pruning compares view offsets directly. During
recording, graph members read the registered pass and ordinary members read
the draw payload when supplied.
Metadata and referenced member storage must remain immutable and outlive users.

Each `FShaderType` and each vertex factory frequency derives one
`FRegisteredShaderParameters` from its metadata at registration. Fields in
qualified-path order own the semantic names, logical parameter types, resource
shapes, array extents, optionality and static uniform assignments. Signature
version 4 distinguishes graph references from direct resources even when their
physical descriptor types and optionality coincide. The target traversal stores
only member indices and byte offsets. The semantic signature excludes
host offsets and device resources. Compilation, Cook request identity and
instance binding reuse this layout. ShaderMap compilation rebuilds static
uniform assignments from the selected registrations. All stages sharing a
shader name for a resource must agree on its static slot and resource index,
including whether it is static. Invalid declarations fail before cache lookup.
Only the owning shader map calls `FShaderType::CreateShaderInstance`.

Ordinary and global maps compile each source entry and frequency once per
batch. When several types use one entry, their ordered set of layout signatures
contributes to the cache key. Each owner binds the immutable compiler output
independently. `FShaderMapBase::FBuilder` consumes each entry synchronously.
The caller can release its binding context as soon as the shader instance
is constructed. Finalization installs the resource table and lookup domains
together. A failed replacement leaves the published domains intact.
`FShaderMapBase::SaveArchive` returns detached resource code and writes its hash alongside the finalized logical domains.
Editor shader instances keep the portable bindings needed for Cook.
`LoadArchive` resolves registered keys directly into the destination builder. Map construction validates the target, frequency, entry, physical
addresses, static assignments, declared shapes and constant layouts before
publishing the completed lookup domains. The owner decides how to handle
a rejected candidate. See [cooked library storage](ShaderCache.md).

For registered ordinary and global parameters, `BindParameters` joins the
map derived from stage reflection to registered fields and produces
`FShaderBindingContent`. This path is shared by inline and library-backed
stages and requires no compiler result. A member
index is the zero-based rank of its qualified path in the canonical schema.
It is meaningful only within that schema identity and logical shader owner.
An unnamed base include contributes its fields at the current path. Named
includes keep the parent path even when the emitted name omits it.

Each record covers one whole descriptor array. Element i maps to descriptor
element i at the recorded set and binding. The host type distinguishes graph
references from ordinary resources with the same physical descriptor type.
Registration checks the full host range of every resource array for overlap.
Ordinary layouts traverse resources by target byte offset. Layouts with graph
resources must already declare them in offset order for RDG pruning. Resolution
rejects a stale schema, unknown or repeated indices, repeated addresses,
missing required members and incompatible extents or host types. It walks
target offset order to derive categorized lists and descriptor count. The
library stores bound content at Cook time. Game resolves the recorded indices
against the target layout without creating a compiler map. Each allocation
must be claimed exactly once across the applicable owners. An ordinary or
global shader with no declaration can publish only an empty interface.
Anonymous physical descriptors remain valid in raw ShaderFormat artifacts.

Material compilation binds generated resources, shader fields and factory
fields as ordered groups against one compiler map. Cooked loading restores
portable ranks from the package using the same binding content codec as DSLB.
RenderCore visits generated, registered shader and factory fields in the
same order for emission and restoration. `FShaderMapEntry::Resolve` checks
the schema, physical interface and every required declaration before calling
the registered factory. Each owner receives its own declaration slots, with
empty slots for pruned optional fields. No owner needs to interpret a prefix
of another owner's portable ranks.

The initializer supplies the logical entry, its owning map and resolved
bindings. Ordinary and global shaders keep target-local parameter bindings.
Material shaders project generated and pass slots into their own draw data.
Every mesh material instance requires a concrete vertex factory, including
fragments without factory fields. Other categories reject a factory.
`FMeshMaterialShader` stores the factory parameters separately. Ordinary
and factory relocation both follow the target registration's traversal.
Temporary declarations and descriptor views expire after construction.
Device creation remains lazy.

Each [compiler output](ShaderCache.md#results-and-diagnostics) owns its
immutable `FShaderParameterMap`. Slang publication and cache decoding reject
duplicate or empty names. Physical ShaderFormat input may be anonymous.
A compiler-only index links each allocation to its validation facts. Binding
checks the complete declaration set for a logical stage before reporting
unclaimed allocations. Each use tracks claims locally. No mutable consumption
state or constant member lists travel in the allocations. Admission rejects unknown/duplicate
resources or locations, missing required fields, incompatible kind/shape/array/
stage, and declared constant-layout mismatches. Optional fields may be optimized
out. Uniform ranges use the physical uniform buffer descriptor. Failure clears
bindings. Each published map contains only validated bindings.

Ordinary shaders validate compiler locations against their registered schema
during shader map initialization. Material-specific composition and Cook acceptance belong to
[material binding ownership](../Materials/MaterialShaderStages.md#logical-bindings-and-runtime-projection).

Registered graphics requests apply `DURIN_STAGE_PARAMETER_SPACES=1`: default-space
vertex resources use set 0 and fragment resources set 1. Explicit nonzero spaces
remain unchanged; collisions reject. Mixed compute entries keep compiler
allocation. Raw compiler fixtures opt in explicitly. The policy runs before
Metal translation and is idempotent across direct, prepared and Cook requests.

## Typed Submission Helper

Use `SetShaderParameters(CommandList, ShaderRef, Parameters)` with the same
retained shader-map generation used to build the pipeline. Every resource in the selected shader bindings must be valid at submission.
Graph resource declarations and ordinary fields with optional metadata may be
absent from the compiler map. Arrays must match the descriptor extent.

Uniform payloads use explicit `FRHIUniformBufferRange` snapshots; host parameter
structs are not byte-upload blocks. `SHADER_PARAMETER_UNIFORM_BUFFER_LAYOUT`
can declare expected payload size and named constant members. Compiler layouts
remain independent of the enclosing C++ resource struct.

Use `SHADER_PARAMETER_BUFFER_SRV` for structured or byte-address reads
and `SHADER_PARAMETER_BUFFER_UAV` for RW declarations, including paths
that only read. Both support optional fields and descriptor arrays.
Use `SHADER_PARAMETER_TEXEL_BUFFER_SRV` for `Buffer<T>` and
`SHADER_PARAMETER_TEXEL_BUFFER_UAV` for `RWBuffer<T>` on Vulkan.
Both support optional fields and arrays. Reflection distinguishes signed
integer, unsigned integer and floating-point results. Normalized formats
produce floating-point shader values. Match the declared storage format
when binding a writable view.
`SHADER_PARAMETER_TEXTURE_VIEW` selects a texture SRV. Storage images take
an explicit UAV. Command recording resolves uniform resource-table members
and retains the selected resources and views until replay. RHI validation
checks the declared role, shape and array extent. The former buffer wire
value 4 is invalid.

## Render Graph Composed Submission

Include `Shader/Shader.h` for ordinary parameter binding. Include
`RDG/RDGShaderParameters.h` when binding RDG parameters or clearing unused graph resources.

Declare shader-backed graph fields on the shader's RDG parameter structure. Assign texture or buffer SRVs and UAVs during setup. In the pass, call `SetShaderParameters(Commands, Shader, Parameters)`. The command list and the address of the registered parameter object identify the current recording scope. The graph supplies access and ranges. The selected shader supplies descriptor positions. Ordinary fields such as uniform buffers come from the same parameter object by default.

When ordinary values depend on deferred work, use
`SetShaderParameters(Commands, Shader, Parameters, Values)` with a separate
payload of the same type. Supply all ordinary bindings in `Values`. Graph
bindings still resolve exclusively from the registered `Parameters` object.
For example, instance culling binds the final group count at recording time
while its storage buffers remain fixed when the pass is added.

Use `RDG_SHADER_STRUCT_INCLUDE` to include a nested RDG shader parameter
structure in both layouts. Shader names stay unprefixed and ordinary bindings
use offsets relative to the executing pass. `RDG_SHADER_UNIFORM_BUFFER_REF`
declares a graph uniform in both layouts. Plain CPU fields need no metadata. Deferred
fullscreen shaders use these declarations to read the view, uniform ranges
and samplers from the same pass object.

The graph owns uniform objects for the lifetime of their recording tasks.
Uniform layouts assign resource indices in declaration order, excluding
the constant block. Local light volumes use the pass's GBuffer and View
references with a per-draw Volume uniform range.

Cloud composite binds one reflected `CloudTexture` SRV. Graph setup selects the
prepared reconstruction target or the current spatial texture. The temporal
status uniform is used by the history debug view.

Shader registration computes host offsets, including nested structures.
Compiler binding records live member ranks and descriptor coordinates.
Submission reads the typed views at those offsets. Pruning uses the same
offsets and leaves uniform references intact. Command list, domain, pass
identity and resource availability are checked at execution.

Shader submission checks the command list and frozen pass parameters against the current recording scope. Captures expose the declared fields and their
parameter paths. Bound shader content supplies descriptor coordinates. Graph
capabilities and nullable resource handling belong to
[Render Graph](../Pipeline/RenderGraph.md#reflected-shader-composition).

## Compute dispatch

Include `RenderGraphUtils.h` for graph dispatches. Use `ComputeShaderUtils.h`
for group arithmetic, including `GetGroupCountWrapped` for linear workloads
whose shaders implement wrapped indexing.

```cpp
FComputeShaderUtils::AddPass(Graph, Name, Shader, P, Groups);
FComputeShaderUtils::AddPass(Graph, Name, Flags, Shader, P, GetGroups);
FComputeShaderUtils::AddPass(Graph, Name, Shader, P, IndirectArgs, ByteOffset);
```

Each form returns a pass handle and defaults to `ERDGPassFlags::Compute`.
Pass explicit flags before the shader to request async compute. Registration
retains the concrete shader reference and trims unused graph fields. For a
retained pass, recording evaluates a deferred count once after setup prerequisites.
A zero dimension skips binding and dispatch. Nonzero dimensions must fit the
device limits. Fixed, deferred and indirect dispatches can record on workers.
Keep deferred inputs alive through recording and safe for concurrent access.

Declare `RDG_DISPATCH_INDIRECT_ARGS()` in the compute parameters for indirect
dispatch. The helper sets this graph-only read. Shader reflection cannot prune
it. RHI validates support, usage, alignment and range before recording.

Ordinary dispatch resolves the pipeline from the shader. If the feature needs
a fallback decision before registration, pass the kernel returned by
`FComputeShaderUtils::TryPrepare(Shader, Name)` when available. The kernel
retains the shader and its ready pipeline together.

Instance culling uses a custom compute pass. Its worker reads the finalized
bin size once to derive both the wrapped group count and the dispatch uniform.
Only the ordinary uniform changes in the draw copy. The registered parameters
remain the source of graph resources during recording.

## Scene resource bindings

Mesh vertex factories bind Primitive, Instance, payload and selected-ID buffer
SRVs at accepted locations. The scene and submission own the attributes.
Draw domains own the IDs. Cached commands never retain graph handles.
See [GPUScene](../Scene/GPUScene.md) for packing, draw parameters and retirement.

## Backend and Material Boundaries

`FRHICommandListBase::SetShaderParameters` receives resolved
`FRHIShaderParameterResource` records. Ordinary feature code uses typed providers.
Graphics/compute updates must target shaders owned by the active pipeline.
Every physical descriptor element is required before draw/dispatch.

Vulkan merges snapshots by `(SetIndex, BindingIndex, ArrayElement)`; Metal consumes
the compiler-agreed compact map. Native indices do not become portable resource
roles. See [binding snapshots](../RHI/GraphicsStateAndBindings.md) and
[views/ranges](../RHI/RHIResourceViewsAndTransfers.md). Cache versions, stale-data
rejection and source-free loading belong to [Shader Cache](ShaderCache.md).

## Limits and Validation

Use uniform buffers for scalar values and structures. Typed parameters describe
resources. Inline values, bindless and partially bound arrays are unsupported.

Use `RenderShaderContractTests` for schema/binding/relocation/source-policy
coverage, cache/library/Cook targets for transport, and the affected feature GPU
case for output. Keep rejection, lifetime and source-free replay assertions;
avoid tests that only restate metadata member order or historical coordinates.

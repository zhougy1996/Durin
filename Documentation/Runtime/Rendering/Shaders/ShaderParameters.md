# Shader Parameters

Summary: Define compiler-owned resource allocation, typed binding and graph/RHI submission boundaries.

Modules: RHI, RenderCore

Last reviewed: 2026-12-31

## High-Level Flow

Declare `FParameters` with `BEGIN_SHADER_PARAMETERS()` or
`BEGIN_NAMED_SHADER_PARAMETERS("Name")` and typed resource macros.
The named form provides a diagnostic label for graph captures. Both forms
end with `END_SHADER_PARAMETERS()`. The parameter type exposes its single
declaration through `GetStructMetadata()`. A shader can reuse another block
with `using FParameters = FShared::FParameters`.

Compilation assigns descriptor coordinates. Shader-map initialization
relocates bindings to the target host layout. RHI receives resolved resources
and retains their views and ranges through replay.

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
optionality and static uniform assignments. The registration site determines
which group supplies each field. C++ offsets never choose GPU locations.
Use `SHADER_PARAMETER_STRUCT_INCLUDE(ParameterOwner, Member)` to embed a typed
parameter group at its actual C++ offset. Included leaves keep their shader
binding names. Registration rejects duplicate emitted names within a group.
Data-driven nested structures prefix emitted names with the parent
member. Whole-layout aliases can reuse the original parameter type.
RenderCore owns the declaration in `Shader/ShaderParameterMetadata.h`.
Shader registration collects shader fields and excludes graph-only fields
such as render targets and indirect arguments. RDG derives texture, buffer,
uniform and attachment traversal from the same declaration. A graph uniform
is a single shader binding. RDG follows the referenced block for dependencies.
The consuming pass determines graph view access.

Metadata and referenced member storage must remain immutable and outlive users.

Each `FShaderType` and each vertex factory frequency derives one
`FRegisteredShaderParameters` from its metadata at registration. Registration sorts
fields by emitted `ShaderName` and computes constant layout hashes once.
Signature version 9 excludes source type strings and physical resource shapes.
It distinguishes graph references from direct resources even when their
physical descriptor types and optionality coincide. Host metadata uses
`EShaderParameterType` for descriptors, nested structures and pass-only
fields. Registration stores the absolute `HostOffset` on each resource field.
Only shader leaves contribute to the Cook signature. The signature excludes
host offsets and device resources. Shader maps and Cook request
identities use this signature. ShaderBuild receives the physical inputs
that affect compilation. ShaderMap compilation rebuilds static
uniform assignments from the selected registrations. All stages sharing a
shader name for a resource must agree on its static slot and resource index,
including whether it is static. Invalid declarations fail before cache lookup.
Only the owning shader map calls `FShaderType::CreateShaderInstance`.

Ordinary and global maps compile each source entry and frequency once per
batch. Each type binds the shared compiler output independently and checks
its own registered layout. `FShaderMapBase::FBuilder` consumes each entry synchronously.
The caller can release its binding context as soon as the shader instance
is constructed. Finalization installs the resource table and lookup domains
together. A failed replacement leaves the published domains intact.
`FShaderMapBase::SaveArchive` returns detached resource code and writes its hash alongside the finalized logical domains.
Editor shader instances keep the portable bindings needed for Cook.
`LoadArchive` resolves registered keys directly into the destination builder. Map construction validates the target, frequency, entry, physical
addresses, static assignments, generated material texture dimensions and constant layouts before
publishing the completed lookup domains. The owner decides how to handle
a rejected candidate. See [cooked library storage](ShaderCache.md).

For registered ordinary and global parameters, `BindParameters` joins the
map derived from stage reflection to registered fields and produces
`FShaderBindingContent`. This path is shared by inline and library-backed
stages and requires no compiler result. A registered member index is the
zero-based rank of its emitted name within the group, plus the group's base
index. Renaming a C++ include without changing emitted names preserves ranks.

ShaderFormat orders physical descriptors by set and binding together with
their compiler names. The map stores one member rank per physical descriptor
in that order. Each rank covers the entire array. Element i maps to descriptor
element i at the physical address. The host type distinguishes graph
references from ordinary resources with the same physical descriptor type.
Registration checks the full host range of every resource array for overlap.
Resource array strides must match the host element size used during submission.
ShaderFormat rejects repeated physical addresses. Resolution rejects a stale
schema, unknown or repeated ranks, missing required members and incompatible
descriptor types, array extents, static assignments or resource layouts.
It builds one `FShaderParameterBindings` table in host order, including uniform
ranges and graph uniform references. The descriptor count includes every
array element. Pruning compares declared view offsets with this table. The
library stores bound content at Cook time. Game resolves the recorded indices
against the target layout without creating a compiler map. Each allocation
must be claimed exactly once across the applicable owners. An ordinary or
global shader with no declaration can publish only an empty interface.
Anonymous physical descriptors remain valid in raw ShaderFormat artifacts.

Material compilation binds generated resources, shader fields and factory
fields as ordered groups against one compiler map. Cooked loading restores
portable ranks from the package using the same binding content codec as DSLB.
`FShaderMapEntry::Resolve` walks physical descriptors, checks their member
ranks against the registered fields and tracks claims in a temporary bitmap.
Generated material resources keep their logical slots, including gaps for
optimized-out members. Shader and factory bindings use the target field offsets.
Compilation and restoration use the same
`MatchesDescriptor` check, including for static uniforms.

The initializer supplies the logical entry, its owning map and resolved
bindings. All shaders relocate their declared parameters into target-local
bindings. Static uniforms use RHI slots. Material shaders keep separate draw
data for generated material resources.
Every mesh material instance requires a concrete vertex factory, including
fragments without factory fields. Other categories reject a factory.
`FMeshMaterialShader` stores the factory parameters separately.
Register a parameter class once per frequency with
`RegisterParameters<Frequency, ParameterClass>()` on the factory description.
The class supplies `FParameters` and `GetElementShaderBindings`. Mesh element
preparation binds direct resources before graph recording. Resolution sorts
each final dynamic binding table by host offset for pruning and `IsBound`.
Temporary declarations and descriptor views expire after construction.
Device creation remains lazy.

Each [compiler output](ShaderCache.md#results-and-diagnostics) owns its
immutable `FShaderParameterMap`. Slang publication and cache decoding reject
duplicate or empty names. Physical ShaderFormat input may be anonymous.
Each `FParameterAllocation` gives the set, base binding, extent and resource
class (uniform buffer, sampler, SRV or UAV). `BindShaderParameters` consumes
the field groups in caller order. It checks the named allocation and looks up
the physical descriptor by address for exact view and layout checks. Only the
resource Cook encoding depends on canonical descriptor order. Binding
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
Only optional fields may be absent from the compiler map. Graph resource
declarations default to optional and can explicitly require a binding. Arrays must match the descriptor extent.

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
checks the role, reflected shape and array extent. Slang reflection supplies
physical resource shapes. Sampled textures require a supported view dimension.
Storage images require single-sample 2D, 2D array or 3D views. Ordinary buffer
descriptors require `Buffer` and
texel buffers require a numeric class. Only samplers and uniform buffers
use `Unknown`. RDG texture macros specify the member, array count for arrays
and discard flag for UAVs. Generated material textures also check the
dimension from the material render layout against reflection. The former buffer wire
value 4 is invalid.

## Render Graph Composed Submission

Include `Shader/Shader.h` for `SetShaderParameters(Commands, Shader, Parameters)`.
Include `RDG/RDGShaderParameters.h` for `ClearUnusedGraphResources`.

Submit one complete `ShaderType::FParameters` per call. All reflected fields,
including ordinary resources, RDG views and uniform buffers, come from that
value. It can be a pass parameter, a nested shader block or a local value.
Declare every candidate graph reference during setup with the access the
shader needs. A draw can select among those references while recording.

For per-draw values, copy the shader block once before the loop and update
the changing fields on the local copy. Keep the pass declaration immutable.

Use `SHADER_PARAMETER_STRUCT_INCLUDE` to embed a nested shader block. Shader names stay unprefixed. All binding offsets
are relative to the shader parameters supplied to that call. `RDG_SHADER_UNIFORM_BUFFER_REF`
declares a graph uniform reference. Plain CPU fields need no metadata. Deferred
fullscreen shaders use these declarations to read the view, uniform ranges
and samplers from the same pass object.

The graph owns uniform objects for the lifetime of their recording tasks.
Renderer declares stable slot IDs in `RendererUniformSlots` using RenderCore's
compile-time `FStaticUniformBufferSlotRegistry`. Duplicate names, duplicate IDs
and IDs outside the RHI mask fail registration. Keep published IDs stable
across builds. Multiple uniform types can reference the same named slot.
To declare a uniform, supply its static slot to `MakeInlineShaderParametersMetadata`.
Use `ERHIUniformBufferStaticSlot::Count` for a uniform without a static slot.
Omitting the slot declares ordinary parameters. Static material parameters
name their uniform type. Its `StaticSlot` and `GetUniformMembers()` supply both
the native layout and the compile-time shader binding. Resource indices follow
declaration order, including samplers and excluding constants. The binding
uses the C++ field offset to select the member and checks its descriptor type.
Local light volumes use the pass's GBuffer and View
references with a per-draw Volume uniform range.

Cloud composite binds one reflected `CloudTexture` SRV. Graph setup selects the
prepared reconstruction target or the current spatial texture. The temporal
status uniform is used by the history debug view.

Shader registration and RDG use the same traversal to compute absolute host
offsets. Shader registration skips pass-only fields and derives shader names
from the enclosing structures. Included structures preserve the shader prefix.
Compiler binding records live member ranks in physical descriptor order.
Submission reads the typed views at those offsets. Pruning uses the same
offsets and leaves uniform references intact. Debug checks validate the
shader layout and binding bounds. During graph recording they also check
shader frequency against the pass domain and verify membership of each
selected graph view and uniform buffer. Submission requires each
selected resource to be available.

Captures expose the declared fields and their
parameter paths. Physical stage metadata supplies descriptor coordinates. Graph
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
The worker copies the declared shader parameters, sets the dispatch uniform
on that copy and submits the copy with its original storage views.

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

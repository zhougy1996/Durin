# Shader Parameters

Summary: Define compiler-owned resource allocation, typed binding and graph/RHI submission boundaries.

Modules: RHI, RenderCore

Last reviewed: 2026-12-23

## High-Level Flow

Declare `FParameters` with `BEGIN_SHADER_PARAMETERS` and typed resource
macros; register it through the shader type. Compilation owns descriptor
coordinates. Shader-map initialization admits reflection and caches
`FShaderParameterBindings`. Ordinary `SetShaderParameters` reads those offsets;
RHI receives resolved resources and retains their views/ranges through replay.

## Fixed-layout boundaries

Ordinary shader declarations and generated emitters omit `vk::binding` and HLSL
resource `register(t/s/u/bN)` coordinates. Do not add resource-role slot tables
or share an allocation merely because names/source modules match. Storage image
formats, vertex/output locations and push constants are separate constraints.

`FShaderSourcePolicyTests.FixedLocationsRequireExactBoundaryExceptions` in
`ShaderReflectionTests.cpp` scans the Shaders/Source/Tests/Plugins trees of every
`Durin.dworkspace` project, including inline sources and emitters. Third-party
and build/output trees are excluded. Exact file/test exceptions specify allowed
coordinates and reasons; stale or changed exceptions fail. This is a source
syntax guard; numeric provider changes still require review against reflection.

Approved exceptions are independent low-level RHI/native fixtures and controlled
Material/ContactShadow relocation cases. Native MSL buffer/texture/sampler
indices and synthetic reflection/negative inputs are not production conventions.
The executable exception table is authoritative; there is no directory exemption.

## Detached semantic schemas and allocation candidates

`FShaderParametersMetadata` describes names, C++ offsets, kinds, array extents,
optionality, owners and Draw/Pass scope. C++ offsets never choose GPU locations.
Use `SHADER_PARAMETER_STRUCT_INCLUDE(ParameterOwner, Member)` to embed a typed
parameter group at its actual C++ offset. Included leaves keep their shader
binding names and their full member paths in the schema. A collision reports
both paths. Data-driven nested structures prefix emitted names with the parent
member. Whole-layout aliases can reuse the original parameter type.
In an RDG pass, a reflected graph resource requires a matching declared graph
field. An ordinary binding reads the draw payload even when the pass declares
a resource with the same shader name. Graph resource pruning follows the same
source rule.
Metadata and referenced member storage must remain immutable and outlive users.
`FShaderParametersMetadataBuilder` owns data-driven names/member storage; nested
metadata still requires an independent owner.

`FShaderType` collects its canonical schema and host-offset records once at
registration. Compilation, Cook request identity and instance binding reuse them.
`FShaderType::CreateShaderInstance` admits one parameter map per instance.
Ordinary and global shaders validate the complete registered schema and apply
compiler locations to its host fields. Material parameters supply the admitted
dynamic schema alongside the registered host projection. Invalid candidates
return an error before insertion. Registration keeps no instance allocations.

`FShaderCompiledShaderInitializerType` carries the map, reflection, typed
bindings, resource index, type, permutation, optional VF and domain parameters.
The map and domain inputs are borrowed through construction only. The shader
owns its reflection, bindings and RHI binding layout on return. The resource
index permits lazy device creation. Constructors never submit RHI work.

The registered `EShaderTypeCategory` determines which construction inputs
are valid. Ordinary and global types reject material inputs. Material and
mesh material types require validated material parameters. Every mesh material instance requires a vertex
factory, including fragments with no factory draw fields. All other categories
reject the factory input. Logical instances may share one resource index.
Factory draw fields live in the registered frequency's parameter class.
Their host offsets belong to that class. The effective RHI layout incorporates
their runtime types before publication, including dynamic uniform buffers.

`FShaderParameterMap` owns compiler locations. Admission rejects unknown/duplicate
resources or locations, missing required fields, incompatible kind/shape/array/
stage, and declared constant-layout mismatches. Optional fields may be optimized
out. Dynamic-uniform metadata accepts uniform-buffer reflection while retaining
its submission policy. Failure clears bindings; complete maps publish atomically.

Detached `FShaderParameterSchema` excludes C++ offsets and device resources.
`BuildShaderParameterAllocationMap` adds exact target/type/VF/permutation/stage/
compile-key context around the same map. External schemas and allocation
candidates retain canonical identity validation. Both schema/envelope versions
are 2. Material-specific composition and Cook acceptance belong to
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
absent from reflection. Arrays must match reflected extent.
The reflection adapter `BuildShaderParameterBindings` shares map/binding logic.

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
an explicit UAV. Prepared batches retain the selected views and snapshot
uniform resource tables. Each array element must agree with the reflected
role and extent. The former buffer wire value 4 is invalid.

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
declares a graph uniform in both layouts. `RDG_SHADER_CPU_FIELD` accounts for
setup state in the pass layout without adding a shader binding. Deferred
fullscreen shaders use these declarations to read the view, uniform ranges
and samplers from the same pass object.

For a shader with separate pass and draw parameters, declare a graph uniform
with `SHADER_PARAMETER_RDG_UNIFORM_BUFFER(UniformType, View)`. The pass declares
a `TRDGUniformBufferRef<UniformType>` using `MakeRDGUniformBufferMetadata`
annotated with `WithRDGShaderBinding` for `UniformBufferDynamic`. The shader
binding resolves the declared native uniform during pass recording. Its
nested resources still contribute their usual graph uses. Per-draw uniform
ranges continue to use `SHADER_PARAMETER_UNIFORM_BUFFER_DYNAMIC`.

Cloud composite binds one reflected `CloudTexture` SRV. Graph setup selects the
prepared reconstruction target or the current spatial texture. The temporal
status uniform is used by the history debug view.

Each shader instance's bindings cache the static name/type/extent join against
a non-copyable immutable graph-layout identity. Cache keys observe its token
weakly; misses prune expired layouts, and recycled addresses cannot select old
joins. Rebinding clears unique cache storage or detaches from copied bindings.
Binding is setup-only and must not race with submission. No graph handles,
resource values or descriptor locations from another product are cached. Domain, callback scope, engagement, backing, range and access remain
execution checks. A required reflected resource cannot use an absent optional.
Ordinary fallback storage is permitted only for non-graph bindings. Temporary
resource/view storage preserves exact-view lifetime and atomic publication; the
existing immutable RHI batch is a replay owner, not reusable resolution scratch.
Buffer-only submissions allocate no exact-view staging.

Shader submission checks the command list and frozen pass parameters against the current recording scope. Captures expose the declared fields and their
parameter paths. Shader reflection supplies descriptor coordinates. Graph
capabilities and nullable resource handling belong to
[Render Graph](../Pipeline/RenderGraph.md#reflected-shader-composition).

## Scene resource bindings

Mesh vertex factories bind Primitive, Instance, payload and selected-ID buffer
SRVs at accepted locations. The scene and submission own the attributes.
Draw domains own the IDs. Cached commands never retain graph handles.
See [GPUScene](../Scene/GPUScene.md) for packing, draw parameters and retirement.

## Backend and Material Boundaries

`FRHICommandListBase::SetShaderParameters` receives resolved
`FRHIShaderParameterResource` records. Ordinary feature code uses typed providers.
Graphics/compute updates must target shaders owned by the active pipeline.
Every reflected descriptor element is required before draw/dispatch.

Vulkan merges snapshots by `(SetIndex, BindingIndex, ArrayElement)`; Metal consumes
the compiler-agreed compact map. Native indices do not become portable resource
roles. See [binding snapshots](../RHI/GraphicsStateAndBindings.md) and
[views/ranges](../RHI/RHIResourceViewsAndTransfers.md). Cache versions, stale-data
rejection and source-free loading belong to [Shader Cache](ShaderCache.md).

## Limits and Validation

Typed parameter structs currently describe resources. Inline values, root-constant
blocks, bindless and partially-bound arrays are unsupported; push constants use
a separate path. These are capability limits, not reasons to invent fixed slots.

Use `RenderShaderContractTests` for schema/binding/relocation/source-policy
coverage, cache/library/Cook targets for transport, and the affected feature GPU
case for output. Keep rejection, lifetime and source-free replay assertions;
avoid tests that only restate metadata member order or historical coordinates.

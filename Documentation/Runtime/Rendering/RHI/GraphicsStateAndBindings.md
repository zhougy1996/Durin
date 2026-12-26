# Graphics State and Bindings

Summary: Define portable graphics-pipeline identity, draw submission, reflected bindings, and bounded Vulkan and Metal cache behavior.

Modules: RHI, RenderCore, ShaderFormat, MetalRHI, VulkanRHI, Renderer

Last reviewed: 2026-12-26

## Graphics Pipeline Contract

`FGraphicsPipelineStateInitializer` is the complete portable graphics state.
The graphics PSO cache looks up the initializer directly, using shader, vertex
declaration and immutable fixed-state identities together with the pipeline
layout, topology, multisampling and render-target compatibility. A hit reuses
the existing pipeline. On a miss, RHI validates and builds the backend
compilation key. Drawing and precaching share the cached compilation state.
See [pipeline cache and binding](../Pipeline/RendererResourceRecovery.md#pipeline-cache-and-binding)
for ownership and retirement.

The static state helpers in `RHIStaticStates.h` acquire the same immutable
CPU descriptions as the RHI creation functions. Each specialization retains
its reference, so repeated mesh draws avoid registry locks. Custom states
continue to use the creation functions directly.

Rasterizer state includes polygon mode, front/back/none culling, winding,
depth clamp, depth-bias enablement, and line width. Depth-bias constant, clamp,
and slope values are dynamic draw state: they do not participate in PSO
identity and are submitted with `SetDepthBias` before affected draws.
Multisample state includes sample count and alpha-to-coverage. Depth/stencil
state includes the standard compare operations, independent front/back stencil
operations and masks, and the stencil reference. Each of the eight possible
color attachments has independent color/alpha blending and RGBA write masks.

Validation rejects invalid enums, attachment/sample mismatches, unsupported
device features, inconsistent vertex streams, and shader/layout mismatches
before a Vulkan pipeline is created. Consumers publish a complete pipeline
only after successful creation and own any fallback policy.

## Vertex Input and Draws

Every `FVertexElement` declares a stream stride and `Vertex` or unit-divisor
`Instance` input rate. A bound vertex buffer must carry vertex usage. A
nonzero buffer descriptor stride must equal the declaration stride; stride
zero means the declaration owns the interpretation. Offsets, required stream
presence, index alignment/type, and checked vertex, index, and instance ranges
are validated before a backend draw.

`FRHIDrawArguments` and `FRHIDrawIndexedArguments` carry exact vertex/index
count, instance count, first vertex/index, signed base vertex, and first
instance. Regular and immediate command lists retain referenced buffers and
replay the same typed arguments. Vulkan lowers these records directly to
`draw` and `drawIndexed` without hidden count or instance defaults.

The stable indirect records freeze the same four-word non-indexed and five-word
indexed Vulkan-compatible layouts, including signed base vertex. An indirect
draw is legal only in the graphics domain inside an active render pass with a
complete PSO and the usual vertex/index/descriptor state. One exact
`IndirectArgumentRead` range supplies one native command; multi-draw is neither
published nor emulated.

## Validation at Draw and Dispatch

With RHI validation enabled, each `FValidationContext` tracks graphics
and compute bindings separately from the native descriptor writers.
An independent pass child inherits the pass name and
target layout and starts with no PSO, streams or descriptor values. A
serial context may reuse a PSO across passes. Binding inside a pass checks
compatibility immediately. An inherited graphics PSO must match at draw,
so the caller can replace it after beginning a different pass.

A PSO change clears descriptor values and push coverage for that bind
point. Rebinding the same PSO preserves validation state. A partial update
replaces just the specified set, binding and array element. Static slots
resolve into shader parameters on the recording list before draw. The
context validates those resolved parameters like explicit updates. It
retains bound resources until replacement, unbind, frame reset or context
destruction. Vertex and index streams survive PSO changes. Frame reset
drops both pipelines and all binding state.

At first use the RHI shader resolves descriptor locations from its compiled
stage. Each reflected static binding identifies the uniform slot and either
the constant data or a resource table index. The RHI shader owns the runtime
mapping. Creation needs no material instance or auxiliary binding array. The recording list applies all mapped slots on the first draw after
a graphics pipeline bind. A later uniform replacement updates only its slot.
The instance ID stream uses a separate dynamic offset on every draw, even
when its uniform stays bound.

Each draw or dispatch requires a complete reflected descriptor snapshot
and all declared push-constant words for their visible stages. Multiple
aligned writes may cover one range. Once complete, coverage remains valid
until a reset or insertion. Every replacement still validates its slot,
role and range. Validation records the effective
accesses in command order even on a native descriptor cache hit. Direct
draws use the selected elements. For GPU-selected vertices or indirect
counts it checks the remaining bound stream starting at the binding
offset. The indirect argument record retains its exact byte range.
Backend encoders still own native descriptor allocation, backing lifetime,
queue ownership and device limits.

Each nonempty direct draw or dispatch and each indirect command consumes
its writable buffer and storage-image bindings once. Multiple slots in
one command may name the same backing. All see the same pre-command
permission. Rebinding descriptors, changing PSO or ending a pass does
not restore [UAV write permission](RHIResourceTransitions.md#uav-write-decay).

## Reflected Binding Snapshots

Descriptor set/binding numbers at the RHI boundary are resolved compiler output.
Ordinary providers use their own shader's cached accepted records; the RHI does
not assign stable numbers to resource roles. Vulkan constructs set layouts from
the final merged reflection and writes those exact logical addresses. Metal
compacts the same addresses into native resource namespaces using ShaderFormat's
compiler-agreed map. Native slots do not become portable descriptor coordinates.
Arrays, stage visibility, uniform ranges and resource kinds remain validated
regardless of the numbers selected by the compiler. Explicit low-level fixtures
are bounded by the [fixed-layout contract](../Shaders/ShaderParameters.md#fixed-layout-boundaries).


Metal retains completed pipelines by their full RHI keys for the device
lifetime, with LRU eviction at 512 graphics and 128 compute entries. Eviction
releases the cache reference. Recorded work keeps its own references.
Shader parameter updates use the same stage and compiled shader identity
checks as RHI validation, so a separately loaded copy of the same shader
can bind a pipeline prepared earlier. Cache counters are available through
`RHIGetPipelineCacheStatistics`.

Metal pipelines prepare immutable binding operations from the merged logical
layout and each admitted shader's compiler-agreed map before publication. The
operations contain dense parameter indices, stage visibility, native slots, and
resource categories; sparse logical addresses do not size parameter storage.
Updates use a sorted address index and replace only the affected retained owner
and uniform-allocation snapshot. Pipeline selection resets parameter and push
coverage state. Draw and indirect draw traverse prepared operations directly,
including their first use, and re-emit native bindings for each encoder.
Push destinations/extents and required byte coverage are prepared in advance;
missing bindings or partial push writes fail before submission. Resource
retention and native push-buffer uploads remain submission work.

Vulkan command contexts preserve binding state across native command-buffer
boundaries caused by submission. A new command buffer
rebinds active graphics/compute pipelines, vertex streams and the index buffer,
then restores recorded push-constant words with their original stage masks and
latest-write order. Constant storage is bounded by device limits and stage masks;
incompatible pipeline layouts or deletion of the current pipeline clear it.
Bound vertex/index buffers have context-owned references until replaced or
unbound. Descriptor sets and dynamic draw state continue to be applied before
draw/dispatch by their existing authorities.

Merged shader reflection is authoritative for every graphics PSO layout.
Typed C++ parameter metadata supports scalars and fixed `std::array` resource
members. RenderCore flattens arrays into deterministic
`FRHIShaderParameterResource` records containing set, binding, and exact array
element. Resource retention and byte-range semantics follow the
[binding contract](RHIResourceViewsAndTransfers.md#binding-and-attachment-ownership).

Updates must belong to a shader in the active PSO: stage, target, format, code
hash, complete shader identity, and binary entry point must agree before
pending state changes. Updates must also match reflected
set, binding, array extent, and type. Before descriptor allocation or the
first write, draw preparation requires every reflected array element and
scalar to be populated, validates view usage and ranges, and checks dynamic
uniform alignment. The backend prepares dense slots in
canonical set, binding and array order. A parameter update locates the
binding within its set, indexes the array and replaces only that slot's
owner and uniform allocation. No draw or dispatch sorts bindings.
Dynamic offsets retain set, binding and array order. Buffer checks include
the resolved range and dynamic offset. Images use the exact view range.
Reflection distinguishes `BufferSRV` and `BufferUAV` even when Vulkan
encodes both as storage buffers. `TexelBufferSRV` and `TexelBufferUAV`
use uniform and storage texel descriptors respectively. Each holds a
native buffer view with its own format and byte range. A sampled `Texture` takes an SRV or an ordinary
texture with default sampled identity. `StorageImage` takes a UAV. Reversed
roles fail during parameter preparation. The role and pipeline select
`GraphicsShaderRead`, `GraphicsShaderReadWrite`, `ComputeShaderRead` or
`ComputeShaderReadWrite`. Graphics SRVs accept merged reads. A writable
allocation can serve an SRV after the appropriate transition. Vulkan checks
ownership for both roles and includes the logical type in descriptor reuse.

Unchanged Vulkan bindings skip the native structural layout walk. Set
`DURIN_VULKAN_FULL_DESCRIPTOR_VALIDATION=on` before RHI initialization to repeat
the complete structural walk on every draw and dispatch for diagnosis.
Access and range checks remain enabled in either mode. Each writer captures
the setting at initialization.
Missing, null, mismatched, duplicate, and trailing records therefore retain a
deterministic rejection point without a per-element snapshot search. Dynamic
offsets are ordered submission data and do not
participate in immutable descriptor identity. Binding a different PSO selects
state for that complete PSO identity, so an incompatible layout cannot inherit
stale values.

For the selected view range, sampled bindings require the graphics or
compute shader read bit for the consuming stage. Storage images require
the corresponding exact read-write access. Vulkan selects
`ShaderReadOnlyOptimal` or `General` from descriptor usage. A descriptor
cache hit cannot skip the [ordered access check](RHIResourceTransitions.md#vulkan-state-authority).

`FRHIBindingSet` is not part of the public model. Graphics and compute
work share this reflected location and snapshot vocabulary.

Binding completeness diagnostic validation is pure and returns typed location
errors. Writers count missing slots and run the diagnostic walk on
incomplete input. Every use records access even when native values match.

## Bounded Vulkan Caches

Each command context holds one writer per graphics PSO, with a contiguous
range of write records per set. The current compute PSO has a separate writer.
The writer compares the native values of individual bindings before drawing.
Changing one value replaces only that set. A fresh set receives all writes
because earlier commands can still reference the previous one. Unchanged
sets, including sparse empty sets, remain selectable while the same PSO
is active in the same recording. The context keeps a single native set
array. Switching PSOs, deleting the active PSO or sealing clears this
array without scanning the writer map. Returning to a PSO preserves its
logical parameters and allocates fresh sets even for compatible layouts.
Repeated selection of the active PSO preserves clean sets.

Buffer checks include the native handle, 64-bit HandleId, absolute byte
offset and range. Typed views use the native texel handle and 64-bit ViewId.
Renaming updates these values even without a parameter command. Dynamic
offsets are checked on each draw and passed at bind time. GPU use of the
active slice is recorded on both hits and misses.

Compute reuses CPU write storage and allocates fresh sets per direct or
indirect dispatch. Each command-buffer recording tracks the last layout,
complete set sequence and dynamic offsets separately for graphics and
compute. Only an exact match skips a native bind. Viewport, scissor and
depth bias follow the same recording boundary.

`DescriptorSnapshots` counts individual sets. A hit reuses a graphics
writer's current set. A miss creates a set, including each compute set.
Occupancy counts selectable graphics sets and their binding values.
Sealing drops occupancy even while the GPU still uses those sets. The capacity
fields are zero because there is no separate descriptor LRU budget. Writer
count follows the active pipeline layouts. The payload owns the native pools
through GPU completion.

The Vulkan pipeline state cache manager owns one immutable pipeline layout
per canonical description until device teardown. Compatible graphics and
compute pipelines borrow the same layout. The graphics LRU limits resident
native pipelines to 2,048 by default. Eviction preserves the live PSO and
its layout for reconstruction. See [Vulkan ownership](../Pipeline/RendererResourceRecovery.md).

`RHIGetPipelineCacheStatistics` returns capacity, live occupancy, hits,
misses, native creations, evictions, failed candidates, descriptor allocation
and pool-expansion counts, and persistence counters without waiting for the
GPU. Compute set allocations and graphics hits use relaxed counters, merged
at snapshot time. Descriptor entry and retained-value occupancy follow the cache
mutation that inserts or removes their owner; insertion, hits, and statistics
reset do not rescan unrelated pipeline descriptor states. Debug/test cold
boundaries may independently recompute the totals to check this invariant.
Counters accumulate for the device lifetime.
`RHIResetPipelineCacheStatistics` clears accumulated counters while preserving
capacities and live occupancy.

## Vulkan Driver Pipeline Cache

The device's `FVulkanPipelineStateCacheManager` owns `GlobalPSOCache`,
one `vk::PipelineCache` shared by graphics and compute creation.
`InitAndLoad` reads `Saved/Vulkan/PipelineCache-v1.bin` at startup.
`SavePSOCache` runs before handle destruction. Both operations live in
`VulkanPipelineCache.cpp`.
It checks the wrapper schema and payload length, the exact Vulkan v1 header
size and version, and both sets of vendor, device and pipeline-cache UUID
fields. Missing, incompatible or driver-rejected data falls back to an
empty cache. A persistent load counts accepted data. Only driver feedback
can establish per-creation application cache hits.

The 300 MiB file budget includes the 36-byte wrapper and bounds allocation
on read and snapshot. It does not limit live pipelines or driver memory.
After creators drain, shutdown queries the size and requests one complete
snapshot directly into the output buffer. If the payload matches the loaded
XXH128 digest and the file still has the expected size, shutdown skips
publication. Otherwise it publishes atomically. Only actual publications
count as saves. Oversized or incomplete snapshots and write failures leave
the previous file in place. Persistence adds no device-idle wait.

## Ownership and Deferred Work

Serial and independent encoders own their pending parameters and writers.
Pending owners preserve unchanged bindings across partial updates. Native
pipelines, descriptor pools and their dependencies retire or become reusable
only after the owning payloads are discarded or complete. Invalidating
writer state cannot release in-flight leases.

## Related Documentation

- [RHI Command Execution](RHICommandExecution.md)
- [Shader Parameters](../Shaders/ShaderParameters.md)
- [RHI Resource Views and Transfers](RHIResourceViewsAndTransfers.md)
- [RHI Capabilities and Vulkan Startup](RHICapabilitiesAndVulkanStartup.md)
- [Viewport Rendering](../Pipeline/ViewportRendering.md)
- [Vulkan Memory and GPU Completion](VulkanMemoryAndGPUCompletion.md)

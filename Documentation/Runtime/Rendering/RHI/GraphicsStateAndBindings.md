# Graphics State and Bindings

Summary: Define portable graphics-pipeline identity, draw submission, reflected bindings, and bounded Vulkan cache behavior.

Modules: RHI, RenderCore, ShaderFormat, MetalRHI, VulkanRHI, Renderer

Last reviewed: 2026-11-19

## Graphics Pipeline Contract

`FGraphicsPipelineStateInitializer` is the complete portable graphics state.
The graphics PSO cache looks up the initializer directly, using shader, vertex
declaration and immutable fixed-state identities together with the pipeline
layout, topology, multisampling and render-target compatibility. A hit reuses
the existing pipeline. On a miss, RHI validates and builds the backend
compilation key. Drawing and precaching share the cached compilation state.
See [pipeline cache and binding](../Pipeline/RendererResourceRecovery.md#pipeline-cache-and-binding)
for ownership and retirement.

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
before a Vulkan pipeline is created. A nullable creation result is either one
complete PSO or null; renderer creation slots retain their previous complete
payload when a replacement fails.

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

With RHI validation enabled, each command context keeps separate graphics
and compute bindings. An independent pass child inherits the pass name and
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

Each draw or dispatch requires a complete reflected descriptor snapshot
and all declared push-constant words for their visible stages. Multiple
aligned writes may cover one range. Validation records the effective
accesses in command order even on a native descriptor cache hit. Direct
draws use the selected elements. For GPU-selected vertices or indirect
counts it checks the remaining bound stream starting at the binding
offset. The indirect argument record retains its exact byte range.
Backend encoders still own native descriptor allocation, backing lifetime,
queue ownership and device limits.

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
boundaries caused by submission or allocator pressure. A new command buffer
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
uniform alignment. Canonical layout elements and the sorted resource snapshot
are walked once in set, binding, and array-element order; the same validated
correspondence validates Vulkan kinds and view usage when bindings change.
Draw and dispatch check the sorted resources before descriptor reuse.
Dynamic offsets retain set, binding and array order. Buffer checks include
the resolved range and dynamic offset. Images use the exact view range.
Raster storage buffers can bind the same writable allocation for either a
read or a write. The descriptor does not carry that distinction.
RHI validation accepts graphics shader read access (including merged
reads) or graphics shader read/write access for these buffers. The pass
declaration and transitions specify which one applies. Vulkan checks
ownership for both uses.
Unchanged Vulkan bindings skip the native structural layout walk. Set
`DURIN_VULKAN_FULL_DESCRIPTOR_VALIDATION=on` before RHI initialization to repeat
the complete structural walk on every draw for diagnosis; access/range checks
remain enabled in either mode. The mode is captured by each command context.
Missing, null, mismatched, duplicate, and trailing records therefore retain a
deterministic rejection point without a per-element snapshot search. Dynamic
offsets are ordered submission data and do not
participate in immutable descriptor identity. Binding a different PSO selects
state for that complete PSO identity, so an incompatible layout cannot inherit
stale values.

For texture descriptors, sampled bindings require the exact view range to be
in `GraphicsShaderRead` and declare `ShaderReadOnlyOptimal`; storage-image
bindings require `GraphicsShaderReadWrite` and declare `General`. Binding usage
and the common texture state tracker, never the parent texture's complete
creation flags, select this layout. Validation runs before descriptor-cache
reuse.

`FRHIBindingSet` is not part of the public model. Graphics and future compute
work share this reflected location and snapshot vocabulary.

Binding completeness diagnostic validation is pure and returns typed location
errors. Internal descriptor processing uses a checked single-pass traversal:
invalid input is an invariant failure, and visitors cannot receive a recoverable
result after updating descriptor state.

## Bounded Vulkan Caches

Graphics descriptor snapshots contain one set and are scoped to one command
context and current frame-pool generation. The device's descriptor-layout cache
interns complete structural layouts and keeps their handles stable for device
life. A set snapshot can therefore be reused across PSOs only when its layout
handle and every binding/array resource value match. Hashes are fast rejects;
complete resource equality confirms hits. The set index and dynamic offsets are
external to this identity. Every draw selects the full set sequence, including
sparse empty sets. Each command-buffer recording caches the last pipeline layout,
complete set sequence, and dynamic offsets separately for graphics and compute;
only an exact match skips the native bind. Pipeline-layout prefix compatibility
alone never authorizes implicit inheritance. Viewport, scissor, and depth bias
are likewise emitted only when their values change within a recording. Starting
another recording invalidates all these native-state caches. Pending parameters
remain PSO-local.

Each pending set holds a weak selection into the bounded context cache. An
unchanged selection bypasses hashing and lookup. Changes to a resource, type,
size or non-dynamic offset invalidate only that set's selection. Pending owner
arrays rebuild only for sets whose resource membership changes. Material updates
therefore preserve common-set ownership and descriptors. Binding insertion dirties
resource ordering; replacement preserves order. Dynamic offsets still undergo
draw-time validation. Eviction or frame clear expires selections without retaining
historical snapshots in pipeline state. PSO deletion releases pending parameters;
compatible cached sets remain bounded and available to other PSOs.

Each context is bounded to 512 set snapshots and 8192 descriptor values.
Deterministic least-recently-used eviction releases retained resources. A set
larger than the value budget can be used for the current draw but is not retained
in the cache. Beginning the corresponding frame generation clears snapshots
before another generation uses them. Native descriptor pools belong to bounded batches whose allocation leases are
retained by recorded and submitted payloads; reset waits for those owners to
release them after discard or completion.
`DescriptorSnapshots` and descriptor-allocation statistics count individual
graphics sets; the compute path still counts complete dispatch snapshots.

Each device also owns bounded structural-layout and graphics-PSO caches:

- structural layouts: 256 entries;
- graphics PSOs: 2048 entries.

Both use canonical structural keys and least-recently-used eviction. Only an
entry held solely by its cache can be evicted. Candidate creation publishes a
complete cache entry or fails without replacing the renderer's current PSO.

`RHIGetGraphicsCacheStatistics` returns capacity, live occupancy, hits,
misses, native creations, evictions, failed candidates, descriptor allocation
and pool-expansion counts, and persistence counters without waiting for the
GPU. Descriptor entry and retained-value occupancy are updated with the cache
mutation that inserts or removes their owner; insertion, hits, and statistics
reset do not rescan unrelated pipeline descriptor states. Debug/test cold
boundaries may independently recompute the totals to check this invariant.
Counters accumulate for the device lifetime.
`RHIResetGraphicsCacheStatistics` clears accumulated counters while preserving
capacities and live occupancy.

## Vulkan Driver Pipeline Cache

One device-owned `vk::PipelineCache` is supplied to every graphics-pipeline
creation. At startup VulkanRHI optionally reads
`Saved/Vulkan/PipelineCache-v1.bin`. The wrapper schema, payload size, vendor,
device, pipeline-cache UUID, and Vulkan cache header must all match, and the
complete file must remain within 16 MiB. Missing, corrupt, stale, oversized,
or driver-rejected data is non-fatal and falls back to an empty cache.

Orderly device shutdown queries the cache only after successful device use and
publishes it with Core's atomic byte-file contract. Query or publication
failure emits one owned warning and never makes shutdown fail. Cache access
stays on the RHI thread and introduces no device-idle wait beyond established
shutdown ordering.

## Ownership and Deferred Work

Pipeline, descriptor allocation/update, and driver-cache mutation stay on the
RHI thread in threaded and inline execution modes. Descriptor snapshots own
their resources until eviction or frame-generation reset. Native pipelines,
descriptor pools, and their dependencies retire or reuse only after their exact
GPU completion token; clearing the CPU snapshot cache is not lifetime evidence.

## Related Documentation

- [RHI Command Execution](RHICommandExecution.md)
- [Shader Parameters](../Shaders/ShaderParameters.md)
- [RHI Resource Views and Transfers](RHIResourceViewsAndTransfers.md)
- [RHI Capabilities and Vulkan Startup](RHICapabilitiesAndVulkanStartup.md)
- [Viewport Rendering](../Pipeline/ViewportRendering.md)
- [Vulkan Memory and GPU Completion](VulkanMemoryAndGPUCompletion.md)

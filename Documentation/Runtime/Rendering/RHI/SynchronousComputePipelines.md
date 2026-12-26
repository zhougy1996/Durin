# Synchronous Compute Pipelines

Summary: Define portable compute PSO identity, recorded dispatch, reflected binding, synchronization, and Vulkan execution.

Modules: RHI, RenderCore, ShaderFormat, MetalRHI, VulkanRHI

Last reviewed: 2026-12-26

Ordinary compute dispatch runs on the graphics pipeline. Selecting a compute
PSO does not request another queue or introduce a synchronization dependency.

## Pipeline Creation

`FComputePipelineStateInitializer` contains one compute shader and one complete
`FPipelineLayoutDesc`. `BuildComputePipelineStateKey` rejects null or non-compute
shaders, non-compute descriptor visibility, duplicate bindings, malformed
arrays, and invalid or overlapping push-constant ranges. It sorts reflected
bindings and push-constant ranges before producing a key from the shader content
hash, complete shader identity, and complete layout.

`RHICreateComputePipelineState` returns one complete `FRHIComputePipelineState`
or null. Debug names label native objects but do not participate in identity.
Vulkan indexes live objects by complete key without taking ownership.
Failed PSOs are never published. A retry can reuse the layout that the
manager created before compilation, even after all compute PSOs are released.
Use `Cached` to retain a precached compute result. The owner releases its
reference explicitly, even when a dispatch has already used the result.
See [Vulkan object lifetime](../Pipeline/RendererResourceRecovery.md).
Compute and graphics PSO statistics are
reported separately by `RHIGetPipelineCacheStatistics`; descriptor and
structural-layout statistics remain shared.

## Recording and Dispatch

A graphics command list inherits the dispatch, shader binding and transition
operations of `FRHIComputeCommandList`. Outside a render pass, record ordinary
compute work using the following sequence.

1. `SwitchPipeline(ERHIPipeline::Graphics)` if graphics is not already active
2. `SetComputePipelineState(...)`
3. compute-stage `SetShaderParameters(...)` and optional compute push constants
4. `Dispatch(GroupCountX, GroupCountY, GroupCountZ)` or one validated
   `DispatchIndirect` argument record

Direct group counts must be nonzero and no greater than the corresponding
`FRHICapabilities::MaxComputeWorkGroupCount` value. The recorder retains the
PSO, shader, views, their parent resources, and push bytes until replay
completes. Indirect dispatch retains its exact `DrawIndirect` buffer range and
Vulkan consumes the three 32-bit group counts without CPU readback.

`SwitchPipeline` returns the previous pipeline. `GetPipeline` reports the
current selection. Both inline and threaded replay use these rules.

- `Graphics` exposes the same context for graphics and compute commands.
- `AsyncCompute` exposes only compute operations. It uses the independent
  compute queue and requires one to be available. On a single queue,
  dispatch compute work through `Graphics`.
- `None` clears both active interfaces. `All` is a mask and cannot be selected.

Explicit submissions pin the physical queue. On a device with independent
compute, entering the compute queue scopes compute-only activation to that
submission. RDG selects the execution pipeline for immediate and owned compute
passes, including fallback to graphics when the allocator requires it.
Pass callbacks inherit that selection. Cross-queue work uses
[transitions](RHIResourceTransitions.md#split-transition-contract) for
execution dependencies and resource handoffs.

## Binding and State

Metal prepares immutable native operations and push destinations at pipeline
creation using the admitted shader map. Parameter updates resolve logical
addresses into bounded dense state, retaining each owner and the uniform
allocation captured at replay. Direct and indirect dispatch execute the same
prepared operations without decoding, allocating native slots, or searching
maps/layouts. Missing-resource and push-byte counts provide completeness checks.
Selecting a compute pipeline resets the state; a new encoder always re-emits
bindings. Native upload allocations and resource retention remain permitted.

RenderCore reflection is the source of the pipeline layout. Typed compute shader
parameters may include storage buffers, storage images, sampled textures,
samplers, and uniform ranges. Vulkan keeps compute pending state separate from
graphics dynamic and draw state, binds descriptors with the compute bind point,
and clears pending parameters when the compute PSO changes. Each direct or
indirect dispatch writes fresh descriptor sets from the current parameters.
Only CPU writer storage is reused across dispatches.

Every reflected descriptor element must be populated before dispatch. The
active shader must match the compute PSO's target, code format, content hash,
shader identity, entry point, and thread-group metadata before pending state
changes. Uniform and
sampled resources require compute-readable tracked access; storage resources
require `ComputeShaderReadWrite`. Image layout and Vulkan stage/access masks are
derived exclusively from the shared RHI resource-state mapping.

Compute push constants require compute-only visibility and must fit one
reflected range owned by the active PSO. The
[validation context](GraphicsStateAndBindings.md#validation-at-draw-and-dispatch)
checks descriptor and push coverage before direct and indirect dispatches.
Changing the compute PSO invalidates both without changing graphics bindings.

## Synchronization and Consumers

Transitions are pipeline-neutral and remain outside render passes. A compute
write is made visible to its next consumer only by an explicit transition:

- compute to compute: `ComputeShaderReadWrite -> ComputeShaderReadWrite`
- compute to graphics: storage write to `GraphicsShaderRead` before a draw
- compute to copy: storage write to `TransferRead`
- compute to CPU: transition through the existing copy/readback contract

The [UAV write check](RHIResourceTransitions.md#uav-write-decay) applies
across submissions and to both direct and indirect dispatches.
Queue order alone is not the memory dependency, and device idle is not required
between dispatch and a consumer. GPU-idle remains a lifecycle/debugging
operation rather than part of compute correctness.

## Related Documentation

- [RHI command execution](RHICommandExecution.md)
- [RHI resource transitions](RHIResourceTransitions.md)
- [Shader parameters](../Shaders/ShaderParameters.md)
- [RHI capabilities and Vulkan startup](RHICapabilitiesAndVulkanStartup.md)
- [Graphics state and bindings](GraphicsStateAndBindings.md)

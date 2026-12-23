# RHI Resource Views Plan

Summary: Adopt the UE SRV and UAV resource hierarchy for buffers and textures and preserve binding intent from shader reflection through validation and native execution.

Last reviewed: 2026-12-23

Status: Active
Completed:

## Current Status

Stage 0 completed on 2026-12-23 at `6f4741ca0` by source and test registration
review. Stage 1 is next. The matrices below specify migration and qualification
requirements. No backend execution is claimed. Start from
[RHI Validation Architecture](RHIValidationArchitecture.md)
Stage 5 (`bc6915f10`). Target completion before its Stage 6. This plan owns
view migration and access selection. Queue replay stays in the validation plan.

Durin already has `FRHIViewableResource` and RDG buffer and texture SRV/UAV
handles. RHI views currently split by resource kind. Slang reflection merges
mutable and read-only buffer bindings into `StorageBuffer`. Compute infers
access from allocation flags and graphics accepts either access for writable
buffers. For example, the read-only `TestDepthTiles` in
`SceneOcclusionBounds.slang` is bound as a UAV in `SceneOcclusion.cpp`.

## Goal

Match the public shader view model in UE 5.8.2 `RHIResources.h`
(`FRHIViewDesc`, `FRHIView` and its two subclasses), the creation paths in
`DynamicRHI.h` and the SRV/UAV checks in `RHIValidation.cpp`.
Implement the full hierarchy across both backends. A binding enum change
alone cannot satisfy this plan.

| Resource | Read-only view | Writable view |
| --- | --- | --- |
| `FRHIBuffer` | `FRHIShaderResourceView` with `BufferSRV` | `FRHIUnorderedAccessView` with `BufferUAV` |
| `FRHITexture` | `FRHIShaderResourceView` with `TextureSRV` | `FRHIUnorderedAccessView` with `TextureUAV` |

Each view retains one resource and an immutable description. Shader reflection
specifies the expected kind. The bound view must agree. Allocation flags gate
creation. RDG still distinguishes write from read/write for dependencies.
An RW declaration requires a UAV even when a shader path only reads.
Preserve whole-buffer state and Vulkan ownership, exact view byte bounds,
texture subresource tracking and the existing queue synchronization model.

## Stage 0 decisions and evidence

### Public API and validation identity

Use UE 5.8.2 `RHI/Public/RHIResources.h:2713-3377` for the four tagged
initializers, resolved `FViewInfo`, counted ownership and checked accessors.
Use the two typed factories in `DynamicRHI.h:506-507` with command-list
forwarding. Reuse Durin's existing `FRHIViewableResource`. Derive both native
roles from the corresponding public type and share backend payload helpers.
Keep one immutable description per view. Derive role from its tag and check
against the reflected slot, with no independent writable flag.

UE `RHI/Private/RHIResources.cpp:176` resolves resource-dependent defaults.
Expose the four builders and one canonical resolution path per kind. Validate
before narrowing, multiplying or adding. Use resolved values for equality
and hashing. Preserve explicit nonempty Durin ranges. Only builder defaults
may denote the whole resource. A nonzero start requires an explicit count.
Keep 64-bit byte offsets and sizes. Reject unrepresentable legacy 32-bit
parameter ranges during migration. Reject null parents and empty views.

Follow UE `RHIValidation.cpp:229` for view identity. A buffer view supplies
stride and bounds while validation tracks the entire current generation.
A texture view selects exact mips, physical layers and one shader aspect.
Resolve generation when recording the actual operation and retain it through
submission. Never create an access tracker per view.

Durin `DynamicRHI.cpp:203`, `VulkanTexture.cpp:416` and
`MetalDynamicRHI.cpp:467` terminate on invalid creation. Keep recoverable
description checks separate from mandatory creation. Check capabilities
before calling a factory. Preserve native failure handling and diagnostic
tests. The earlier assumption of recoverable factory failure was incorrect.

### Capability matrix

The following limits apply to shader views. Keep native format, usage,
alignment and size checks in addition to portable validation. Reject each
unsupported request explicitly, including when validation is disabled.

| UE selection | Durin decision | Backend boundary or additional work |
| --- | --- | --- |
| Structured and raw SRV/UAV | Resolve stride from the parent or a matching explicit stride. Raw elements are four bytes. Require exact divisibility. Keep the current structured or UAV usage rule and byte-address flag for raw. Require UAV capability for writes. | Vulkan storage descriptors and Metal buffer slots serve both roles. Preserve device offset and range limits. A writable allocation may supply an SRV. |
| Typed buffer | Preserve Vulkan formatted view creation for supported formats. Check the requested role's texel feature and usage individually. Reject unsupported shader slots. | `VulkanView.cpp` creates a native buffer view but `VulkanPendingState.cpp` binds storage ranges. Actual typed shader access requires texel descriptor layouts, writes and format reflection. Metal rejects formatted views. Keep this extension outside the migration. |
| Acceleration structure, append, counter, bindless | Reject unsupported selections. Expose an invalid default handle for the UE-style accessor. | No new ray tracing, counter allocation or descriptor indexing subsystem. Reject hidden counter requirements during compilation. |
| Format and plane | Inherit the parent format or require equality. Default sampled depth to depth. Allow color or depth SRVs and stencil only with a matching native aspect path. Reject mixed shader aspects, metadata planes, reinterpretation and sRGB override. | Vulkan checks image aspects and format features. Metal's current texture builder cannot select a stencil plane. Reject it there. Attachment depth/stencil masks remain independent. |
| 2D, arrays and cubes | SRVs support 2D, one selected face or slice, 2D arrays, full cubes and aligned cube arrays on compatible parents. Convert cube units to six physical faces once. Convert legacy face ranges with alignment checks. | Vulkan uses face layers. Convert back to cube units for Metal cube views. Keep Metal creation restrictions including its current cube-array shader-resource exclusion even though the native view helper has that dimension. |
| Mips, volume and UAV | SRVs select a valid mip range. A UAV selects one color mip, default zero. Use 2D for a single array slice or cube face. Reject multi-layer UAVs. A 3D mip covers the volume, with one logical layer. | Vulkan accepts supported 2D and 3D storage. Metal accepts 2D storage views only. Both support sampled 3D within device limits. Replace the old all-mip default for storage and reject explicit multi-mip UAVs. |
| MSAA | Match sample count and reflected shape. Require mip zero only. Reject MSAA UAVs. | Vulkan sampled MSAA requires supported parent usage, format and sample count. Metal advertises one sample. Keep resolve targets separate. |

Evidence includes `RHIResources.cpp:1271-1455`, `RDG.cpp:416`,
`VulkanTexture.cpp:124,416`, `MetalDynamicRHI.cpp:348,467` and
`MetalResourceDescriptors.cpp:171`. Slang currently merges typed and raw
categories. Use the leaf resource shape and access for structured, byte
address and true texel buffers. Test actual Slang output before rejecting
typed declarations. A binding category alone cannot identify a texel buffer.

### Consumer and ownership matrix

Searched Engine and Sandbox source and tests from `Durin.dworkspace` for the
old classes, aliases, factories, cache, storage ranges, macros and binding
types. Sandbox has no direct view migration. Recheck symbol coverage at
cutover. Each row includes the corresponding test doubles and fixtures.

| Existing path | Replacement and lifetime |
| --- | --- |
| `RHIFwd.h`, `RHIResources.h`, `DynamicRHI`, validation device and test factories | Replace generic shader views, tags, refs and creation overrides together. Share descriptor resolution with CPU-only RDG execution. Keep temporary adapters private to migration. |
| `RHICommandList`, `RHIShaderBufferBinding`, `RHIValidationContext`, RenderCore shader metadata and batches | Structured and byte ranges become counted buffer SRV/UAVs. Explicit sampled views become SRVs and storage images require UAVs. Retain ordinary sampled textures with default SRV identity. Resolve texture references at the existing binding boundary. Preserve array indices and partial updates. |
| Uniform views, static slots, `GPUSceneParameters`, `InstanceCullingDrawParams`, `SurfaceMaterial` | Use counted uniform ranges with 16-byte and device checks, preserving dynamic offsets outside descriptor identity. Replace storage table members and static native storage ranges with typed SRVs for instance IDs. Retain logical Uniform owners and update snapshots. |
| `RDGShaderParameterStruct`, `RDGParameters`, `RDGCompile`, `RDGExecution`, pass resources and recording scope | Carry graph SRV/UAV intent through metadata, declared getters and native references. Prepare once before parallel recording. Execution backings own buffer views. Extraction publishes the parent and final access only. Never export graph-local handles. |
| Forward and deferred lighting, instance culling, occlusion, volumetric clouds | Map read inputs to SRVs and RW outputs to UAVs. Keep RDG write versus read/write declarations. Convert `TestDepthTiles` to SRV. Verify indirect arguments transition from UAV to indirect read. |
| `FRHITextureViewCache`, `RendererRDGAllocator`, external imports, directional shadows and environment cubes | Backing or pool entry owns the cache, outside the retained texture. Key shader entries by parent and canonical role/range. Separate attachment entries. Keep shadow depth sampling distinct from depth writes and cube-face rendering. Drop entries on backing replacement. |
| Render pass info, `VulkanFramebuffer`, Metal encoders, transfer views | Use counted attachment selectors with format, aspect, one mip and layer, default zero. Retain resolve destination independently. Keep copy regions and transfer aspect/range selectors with counted parents. No shader binding or shader usage requirement for these paths. |
| `VulkanView`, pending state, context and viewport, Metal textures and command context | Resolve allocation offset and generation at replay, retain the selected native backing through GPU retirement and invalidate stale descriptors after rename or alias reuse. Resolve external Vulkan proxies against the acquired image. Borrow default attachment handles without destroying them. Preserve Metal drawable snapshots. |
| ShaderBuild, ShaderFormat, RenderCore, material cook and editor diagnostics | Split logical buffer roles, retain texture versus storage-image slots, reject conflicting pipeline slots, update enum bounds, display labels and serializers. Invalidate old outputs together. |

Two migration details require explicit tests.

- Preserve the aligned descriptor base and per-draw shader element offset
  in `RHICommandList.cpp:3487`. Validate the logical SRV range before
  alignment. Reuse one descriptor across draws and keep any leading padding
  out of the logical view. Test a nonzero base and a final valid element.
- UE can select cube faces through a 2D-array view. Durin currently requires
  a 2D-array parent for that dimension. Keep single-face 2D selection and
  reject cross-dimension multi-face ranges until both backends support them.
  Test cube index one against physical layers six through eleven.

### Cache migration and test ownership

Stage 3 must invalidate ambiguous entries at both lookup and decode. Reserve
the old storage value against accidental reinterpretation. Update the following
owners together and verify rejection with old fixtures.

| Owner at baseline | Required change |
| --- | --- |
| ShaderBuild `GShaderVariantKeyVersion` v9 and `ShaderCompileOutputSchemaVersion` 9 | Advance both. Update `ShaderSharedOutput` reader, writer and output identity. Keep source dependency discovery independent. |
| RenderCore `PayloadSchemaVersion` 8 and `ShaderCookedLibrarySchemaVersion` 10 | Advance payload and library versions. Include role in schema, parameter, layout and PSO identities. Verify cold and warm lookups. |
| ShaderFormat `MetalShaderMetadata.cpp` wire version 1 | Advance writer and reader together. Include role in Metal binding plans and reject stale metadata. |
| Engine `MaterialBindingSchemaVersion` 4 and `MaterialProgramFormatVersion` 35 | Advance binding schema and program contract. Update `MaterialShader` and `MaterialCookedProgram` checks and rebuild affected cooked programs. |

Select registered targets by changed path and platform using the workflows
below. These are planned gates for implementation, not Stage 0 test results.

| Coverage | Targets |
| --- | --- |
| Factories, identity, failures, uploads and bindings | RHIResourceViewValidationTests, RHIResourceTransitionValidationTests, RHICommandListTests, RHITransferValidationTests, RHIPipelineCreationTests, RHIInitializationTests |
| Graph, pool and consumer migration | RenderContractTests, RDGQualificationTests, RendererRDGAllocatorTests, RendererSceneContractTests, MaterialCompilerTests, MaterialCookTests |
| Reflection, cache, cook and native mapping | ShaderFormatTests, RenderShaderContractTests, RenderShaderBuilderTests, RenderShaderCacheTests, RenderShaderCookedLibraryTests, RenderShaderCookIntegrationTests, MetalBindingPlanTests, MetalShaderCookIntegrationTests |
| Vulkan creation, execution and reuse | VulkanCreationQualificationTests, VulkanRHIIntegrationTests, VulkanQueueQualificationTests, RendererSceneVulkanTests, EditorGridVulkanTests, MaterialRenderingVulkanTests, RendererResourceReloadVulkanTests |
| Metal device and scene | MetalRHIHeadlessTests, MetalShaderQualificationTests, MetalSceneQualificationTests, MetalSkyLightingTests |

The workspace build covers indirect Sandbox compilation. Add SandboxGameplayTests
if a Sandbox consumer changes. Exercise unsupported cases on CPU and track native
qualification separately for each supported platform.

## Implementation Stages

### Stage 0: Map the public contract and migration boundaries

- [x] Inventory creation, caches, descriptors, parameter tables, direct binds,
  RDG extraction, attachment and transfer uses in Engine and Sandbox source
  and tests. Map each use of the two old view classes to its replacement.
- [x] Compare UE initializers, resolved view information and validation
  identity with Durin. Record support and explicit rejection for typed,
  structured, raw and acceleration structure buffers, counters, append,
  formats, planes, mip and slice selection, arrays, cubes, 3D and MSAA.
  Document capability gaps including bindless handles before implementation.
- [x] Specify how uniform ranges, render targets, depth/stencil, resolves and
  transfers keep their own range and lifetime contracts outside shader views.
  Preserve the ordinary texture binding with its default sampled identity.
  Map cache owners and backing changes for pools, renames and swapchain images.
- [x] **Exit** Record a consumer matrix, backend capabilities, cache version
  owners and test targets here. Resolve incompatible cases before Stage 1.

### Stage 1: Introduce the complete view hierarchy and creation API

- [ ] After Stage 0, add `FRHIView : FRHIResource` with a counted
  `FRHIViewableResource`, checked resource accessors and immutable
  `FRHIViewDesc`. Add distinct SRV and UAV subclasses, resource tags,
  forward declarations and counted reference types.
- [ ] Provide the four descriptor initializers, predicates and resolved view
  information. Share normalization, range, format and usage checks across
  factories, validation and backend translation. Preserve 64-bit byte ranges.
- [ ] Add typed creation entry points through command lists, dynamic RHI,
  validation decorator, Vulkan, Metal and test devices. Preserve recoverable
  preflight checks and mandatory creation. Keep old callers operational during migration.
- [ ] **Exit** CPU tests create all four kinds, check typed access, resource
  retention and release, and reject mismatched resource, role, unsupported
  capability, overflow and invalid subresource selections before native use.

### Stage 2: Implement native views and backing lifetime

- [ ] Use Stage 1 descriptors for Vulkan and Metal buffer and texture views.
  Share native storage buffer encoding where legal. Validate writable usage
  and preserve format-specific native view requirements and image layouts.
- [ ] Key logical caches by resource and normalized description including role.
  Resolve backing generations at the existing replay boundary. Invalidate
  stale native entries on rename, alias reuse or recreation. Avoid resource
  and view ownership cycles and retain submitted native objects until safe.
- [ ] Separate attachment and transfer selection from shader view caches.
  Preserve acquired image selection, framebuffer keys and pooled texture reuse.
- [ ] **Exit** Exercise both roles on one allocation, disjoint texture views,
  nonzero buffer offsets, cache hits, replacement and release during pending
  work. Verify attachment and transfer behavior independently of shader binds.

### Stage 3: Preserve shader binding intent through compilation and binding

- [ ] With Stage 2 available, split `ERHIBindingType::StorageBuffer` into
  `BufferSRV` and `BufferUAV`. Preserve Slang mutable versus read-only
  reflection. Map sampled and storage textures to the correct view roles.
  Keep logical type distinct from native descriptor encoding.
- [ ] Migrate parameter metadata, shader macros, arrays, uniform resource
  tables and static slots, layout merging, pipeline keys and backend binding
  paths together. Reject conflicting roles at a shared set and binding.
- [ ] Update schema checks, serialization, shared shader outputs, derived
  cache keys and Metal metadata. Invalidate ambiguous old artifacts. Migrate
  affected RDG declarations and direct callers in the same buildable change.
- [ ] **Exit** Round-trip all four kinds, reject stale payloads, verify cold
  and warm shader builds and fail mismatched layouts, arrays and parameters.
  Prove that a native descriptor cache hit cannot hide a role change.

### Stage 4: Migrate consumers and remove access inference

- [ ] Finish migration to typed views across RDG, Renderer, direct RHI,
  editor, Sandbox and tests. Resolve graph handles to the declared view.
  Change `TestDepthTiles` to `Read` and `CreateSRV`. Audit other RW declarations.
- [ ] Use view identity for validation and derive required access from role
  and pipeline. Remove `GraphicsStorage`, optional access inference and
  allocation-based role selection. Preserve independent range checks.
- [ ] Retire generic buffer and texture shader view APIs, compatibility
  adapters and raw storage paths that bypass typed validation. Keep uniform
  ranges and attachment or copy selectors independent.
- [ ] **Exit** Test a UAV producer followed by compute and graphics SRV
  consumers on the same buffer. Reject both reversed roles and wrong
  transitions. Cover texture mip isolation, partial parameter updates,
  static slots, indirect consumers and parallel replay. Confirm the workspace
  has no remaining ambiguous shader bindings.

### Stage 5: Qualify the migration and publish the contract

- [ ] Follow the [build](../Agents/BuildAndRun.md) and
  [test](../Agents/Testing.md) workflows. Build all for public RHI hierarchy
  and ABI changes. Cover affected Engine and Sandbox tests from Stage 0.
  Exercise Vulkan on Windows and Metal on macOS with validation enabled
  and disabled. Compile with validation excluded to catch type dependencies.
- [ ] Compare deterministic readbacks for buffer and texture writes followed
  by reads, scene occlusion, instance culling and lighting. Include negative
  CPU cases without native validation. Record revision, presets, backend,
  cache state, results and unsupported hardware paths.
- [ ] Update [resource views](../Runtime/Rendering/RHI/RHIResourceViewsAndTransfers.md),
  [graphics bindings](../Runtime/Rendering/RHI/GraphicsStateAndBindings.md),
  [shader parameters](../Runtime/Rendering/Shaders/ShaderParameters.md) and
  [RDG](../Runtime/Rendering/Pipeline/RenderGraph.md).
- [ ] **Exit** Close the Stage 0 matrix with evidence for each supported path
  and explicit rejection tests for unsupported cases. Hand the typed access
  contract to RHI Validation Architecture Stage 6.

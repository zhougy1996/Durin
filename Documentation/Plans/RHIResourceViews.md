# RHI Resource Views Plan

Summary: Adopt the UE SRV and UAV resource hierarchy for buffers and textures and preserve binding intent from shader reflection through validation and native execution.

Last reviewed: 2026-12-23

Status: Active
Completed:

## Current Status

Stage 0 is next. Start from [RHI Validation Architecture](RHIValidationArchitecture.md)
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

## Implementation Stages

### Stage 0: Map the public contract and migration boundaries

- [ ] Inventory creation, caches, descriptors, parameter tables, direct binds,
  RDG extraction, attachment and transfer uses in Engine and Sandbox source
  and tests. Map each use of the two old view classes to its replacement.
- [ ] Compare UE initializers, resolved view information and validation
  identity with Durin. Record support and explicit rejection for typed,
  structured, raw and acceleration structure buffers, counters, append,
  formats, planes, mip and slice selection, arrays, cubes, 3D and MSAA.
  Document capability gaps including bindless handles before implementation.
- [ ] Specify how uniform ranges, render targets, depth/stencil, resolves and
  transfers keep their own range and lifetime contracts outside shader views.
  Preserve the ordinary texture binding with its default sampled identity.
  Map cache owners and backing changes for pools, renames and swapchain images.
- [ ] **Exit** Record a consumer matrix, backend capabilities, cache version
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
  validation decorator, Vulkan, Metal and test devices. Preserve Durin's
  fallible creation behavior. Keep old callers operational during migration.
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

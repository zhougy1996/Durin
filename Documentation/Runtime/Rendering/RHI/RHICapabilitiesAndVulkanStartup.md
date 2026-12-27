# RHI Capabilities and Vulkan Startup

Summary: Define the immutable public capability snapshot, exact texture support,
Vulkan startup negotiation, presentation-aware queue/WSI topology, and complete
structural candidate rules.

Modules: RHI, VulkanRHI, MetalRHI, ApplicationCore

Last reviewed: 2026-12-27

## Public Capability Contract

`FDynamicRHI::RHIGetCapabilities()` returns null until one backend has completed
initialization. Successful initialization publishes one immutable
`FRHICapabilities` value; shutdown clears it before the backend is destroyed.
Reads require no RHI-thread round trip. The active public fields are:

- `FeatureLevel`, which is `ES3_1` for the current portable graphics baseline;
- backend-specific `SupportedTextureDimensions` and dimension and layer limits
  for the published profile;
- conservative color and depth sample-count masks; and
- positive `MinStorageBufferOffsetAlignment` and `MaxStorageBufferRange`
  limits for exact dynamic storage-range admission; and
- three positive `MaxComputeWorkGroupCount` values copied from Vulkan device
  limits for direct-dispatch admission; and
- `bSupportsIndirectDraw` and `bSupportsIndirectDispatch`, true only for a
  complete executable single-command path; native multi-draw remains false
  with a zero maximum count in the current contract; and
- `bSupportsSynchronization2`, true only when the selected device activated the
  core Vulkan 1.3 feature or the Vulkan 1.1/1.2 extension feature chain; and
- `bSupportsGPUTimestamps` plus `GPUTimestampNanosecondsPerTick`, published only
  when the selected immediate queue has nonzero valid timestamp bits and a
  finite positive timestamp period.

Feature level does not imply optional features. Consumers use the exact limit or
capability field for their path and retain their documented fallback. Vulkan
API versions, extension names, queue-family indices, validation state, and
native handles remain backend-private.

## Texture Validity and Support

`ValidateTextureCreateDesc` owns backend-neutral structural validity in stable
diagnostic order. It validates nonzero extent/depth/layers/mips/samples, known
format, supported sample-count vocabulary, dimension-specific depth and layer
rules, cube face grouping, complete mip bounds, multisample restrictions,
mutually exclusive usages, and checked subresource arithmetic.

Structural validity is not device support. `RHIIsTextureSupported` requires a
valid complete description and answers device support without allocation.
Select optional paths before graph construction. A valid unsupported request
returns false from the query. Ordinary `RHICreateTexture` requires success on
both Vulkan and Metal. An unsupported creation request or failed native
allocation is terminal. Invalid descriptions are programming errors. Optional
[alias admission](RHIResourceViewsAndTransfers.md#experimental-transient-aliasing)
has its own rejection rules. `MinTransientBufferAliasingBytes` is the
device threshold for optional alias planning. Zero removes the size filter.
Metal placement mode publishes 16 KiB, the minimum heap capacity observed
on the qualification M4. This policy does not change buffer validity or
the contract for mandatory placement.

`ResolveTextureDimension` in `Backend/RHITextureLimits.h` applies the published
shape, axis and physical layer limits for both backends. Metal publishes 2D,
2D array, 3D, cube and cube array on its Apple family 9 baseline. The limits
are 16384 for 2D and cube edges, 2048 per volume axis, 2048 physical layers
and one sample by default. Each cube consumes six layers. Only the native Metal plan
converts faces to cubes for the array length.

A shape bit means some descriptions are supported. For example, Metal cube
arrays admit RGBA8 and RGBA16 float sampling and storage but exclude
render attachments. `FMetalDeviceProfile` intersects
shape and format usages with device support and resolves the same native
plan for queries and creation. Queries never allocate a texture. Rendering
to a sampled R32 float texture with explicit loads does not require float
filtering. Sky lighting separately checks filtering and cube storage.
Pipeline creation checks blend support independently of color attachment use.

On Metal, 2× and 4× require a successful device sample-count query.
Multisample sources must be 2D attachments with one mip. RGBA8_UNORM and
RGBA16_FLOAT support color resolve. D32 and D32S8 support multisample
depth testing. Depth resolve is unavailable. Query each texture separately
even when the device reports its sample count. Storage, direct copies and
CPU readback are excluded on multisample sources. Resolve to a single-sample
2D texture or array slice before ordinary sampling or readback.
D24S8 remains unsupported. A D32S8 shader view selects depth or stencil,
and direct packed readback is unavailable. Metal supports line fill and
depth clamp on this device baseline. Line width must be one.

Vulkan maps the exact format, image type, optimal tiling, usage, flags, extent,
mips, layers, and samples into `vkGetPhysicalDeviceImageFormatProperties`.
Creation uses the same `vk::ImageCreateInfo`. The public support-query and
creation boundaries each validate and normalize their input once, then share
an internal support query over the normalized description.

Vulkan enables `imageCubeArray` when exposed by the physical device and
publishes `TextureCubeArray` only on those devices. Missing array support
leaves regular cubes available. Both use cube-compatible `e2D` images with
six physical layers per cube. The exact query and allocation use the same
flags and layer count. An array must fit both `MaxTextureArrayLayers` and
the format-specific limit. The [view contract](RHIResourceViewsAndTransfers.md)
defines cube indexing and single-face writes.

Vulkan also supports 2D arrays through the exact query. Non-array 3D uses
`e3D/e3D`. A 3D texture has one array layer and one sample. Z slices are
texels within a mip. Sampled, storage, source-copy, and
destination-copy usages are admitted through the exact support query. 3D
render/depth attachments, resolves, CPU readback, multisampling, cube
compatibility and array semantics are rejected structurally.

## Instance Negotiation

Instance startup first enumerates the loader API version, extensions, and
layers into candidate-owned storage. Vulkan 1.1 is the required loader floor and
1.3 is the request ceiling. Every requirement records support, request,
activation, and one of these classes: required runtime, platform required,
optional feature, optional diagnostic, or promoted core.

The surface provider's required extension names and the backend portability
policy are combined and deduplicated in stable input order before negotiation.
Windowed startup requires a nonempty provider result. On Win64,
`VK_KHR_surface` and `VK_KHR_win32_surface` are platform requirements. A
portability-enumeration policy additionally requires
`VK_KHR_portability_enumeration` and enables the matching instance-create flag.
Properties2 is satisfied by the Vulkan 1.1 core and its extension name is not
requested. Surface maintenance activates only with its complete optional
dependency. Required absence fails before `vkCreateInstance`; optional absence
is logged once and startup continues.

Vulkan diagnostics are off by default. Use the
[application YAML setting](RHIDiagnosticsAndConformance.md#diagnostic-configuration-and-lifetime)
to request them before instance creation.

On macOS, the MoltenVK layer-settings extension and its instance feature chain
are attached only when advertised. A non-portability ICD can therefore run the
headless path without MoltenVK-specific settings. Durin selects discrete
resource bindings and disables Fast Math in the MoltenVK instance settings.
The on-demand mode still changes the order of the high and low origin
subtractions during translation, changing WaterBodiesDemo coverage at large
coordinates. This policy applies to all shaders compiled by that instance.
The native Metal compiler has its own reassociation policy. Devices advertising
`VK_KHR_portability_subset` must enable it; native non-portability devices do not
inherit that device requirement from the host operating system.

## Device and Queue Publication

Durin uses one RHI device per application run. Device loss is terminal.
The runtime does not replace the device or restart the RHI. Owners release
device resources and discard device-local IDs before RHI shutdown. A later
initialization in a test process may reuse the same ID values.

A test RHI that substitutes for an initialized device must publish its
capabilities before exposing itself through `GDynamicRHI`. Initializing the
pipeline cache alone leaves `RHIGetCapabilities()` null. Material edits read
the active feature level even in manual compile mode.

Every physical device is evaluated locally before ranking. Hard requirements
are Vulkan 1.1, `VK_KHR_swapchain`, `fillModeNonSolid`,
nonzero 2D/3D/cube limits, at least six array layers,
positive storage-buffer alignment/range and direct-dispatch group-count limits,
and a nonempty queue family supporting graphics and compute. Windowed
startup also requires platform presentation support. Windows checks
[`vkGetPhysicalDeviceWin32PresentationSupportKHR`](https://docs.vulkan.org/refpages/latest/refpages/source/vkGetPhysicalDeviceWin32PresentationSupportKHR.html)
before surface creation. On macOS the [Vulkan WSI Metal platform guarantee](https://docs.vulkan.org/spec/latest/chapters/VK_KHR_surface/wsi.html)
covers every queue family, including the MoltenVK path. Headless startup
skips the platform query and makes no presentation claim. Both paths select
the lowest eligible family. Rejected devices do not participate in ranking.

`shaderDrawParameters` is optional for direct graphics and compute. The device
enables it only when supported and conservatively publishes indirect graphics
support only with that feature. Renderer GPU-culling preparation uses the same
capability gate as execution, including shader permutations; an unsupported
request stays on direct drawing without compiling base-instance shaders.

Suitable devices rank deterministically by device type, descending 2D limit,
descending API version, then ascending vendor ID, device ID, and name. Complete
failure reports a bounded device-qualified reason set. Logical-device extension
names, feature chains, and queue create infos retain candidate-owned backing
storage until native creation completes.

The selected lowest compatible family owns the graphics/presentation queue.
Production command recording, compute-backed operations and transfers use it.
For native topology qualification, `DURIN_VULKAN_COMPUTE_QUEUE` accepts
`disabled` (default), `same-family`, `dedicated`, or `auto`. Automatic selection
prefers a compute-only family, then queue 1 in the graphics family. Forced
choices fall back to graphics when unavailable. Independent provisioning
requires the timeline-semaphore feature and either Vulkan 1.2 or the Vulkan
1.1 timeline extension; feature and extension enablement use the candidate's
owned feature chain. Non-shipping builds accept
`DURIN_VULKAN_TIMELINE_SEMAPHORES=off` before initialization to exercise
single-queue fence fallback. This also disables independent compute queue
provisioning. To qualify legacy barriers independently of queue selection,
set `DURIN_VULKAN_SYNCHRONIZATION2=off` before non-shipping device startup.
This disables feature negotiation and publication for synchronization2
while leaving timeline semaphore support intact. Threaded Vulkan with
timeline semaphores starts one completion
thread per device. Set `DURIN_VULKAN_INTERRUPT_THREAD=off` before startup to
retain RHI-side polling. Inline execution, fence fallback and unavailable
thread creation also use RHI-side polling. Provisioned physical IDs appear in `RHIGetQueueCapabilities`,
and `bIndependentCompute` reflects a distinct provisioned compute queue.
`bExecutionTransitions` allows explicit execution-only pipeline edges
even when both roles resolve to graphics. It is independent of Vulkan
split event support. Vulkan advertises `bResourceHandoffs` when a distinct
compute queue is provisioned. The [resource contract](RHIResourceTransitions.md#split-transition-contract)
also checks sharing rules and the effective pipeline masks.
RDG scheduling additionally requires explicit builder/view opt-in and an
allocator supporting multi-queue lifetime proofs. A later main or
ImGui detached surface must support the graphics/presentation family.
`FVulkanDevice::ValidatePresentSupport` only validates compatibility; it never creates
a wrapper for an unprovisioned family. An incompatible surface fails its new
swapchain/viewport candidate before native swapchain creation and cannot disturb
an existing complete viewport.

Surface capabilities, formats, and present modes are not startup capabilities.
They belong to one concrete surface snapshot and are queried for every
transactional main or detached swapchain create/recreate candidate. The
candidate validates them without mutating Vulkan state; dynamic WSI values are
never published in the immutable `FRHICapabilities` snapshot.

## Startup Presentation Ownership

`DURIN_RHI_BACKEND` selects `vulkan` or `metal` explicitly. The default is
Metal on macOS and Vulkan elsewhere. Editor and Game attempt only the selected
backend. To use Vulkan on macOS, set `DURIN_RHI_BACKEND=vulkan` before launch.
An invalid value fails selection with a diagnostic. `GetActiveRHIBackend`
reports the initialized production backend. Authored shader and material
targets follow that identity. Cooked runtimes use the selected platform's
shader library.

MetalRHI creates a native device and one physical queue on macOS 27+
with Apple GPU Family 9+ without inspecting a window or layer.
ApplicationCore installs the shared presentation layer on the AppKit main
thread. Each Metal viewport validates and retains its own layer reference,
renders to an owned offscreen back buffer, then blits to an
available drawable and presents. The headless layer qualification covers clear,
present, resize, and viewport recreation in inline and threaded modes. Bounded
real-window startup, visible presentation and normal shutdown are verified on
the Apple M4 Debug Editor cohort. Repeated real-window resize/minimize/close
and edit/reload stress remain outside accepted closeout coverage.
Empty logical submissions publish a single-queue topology, stay pending through
CPU replay, and complete after native Metal command-buffer completion; shutdown
cancels replayed work that was never submitted. Metal publishes conservative
capabilities and rejects unsupported texture descriptions through its exact
support query.
Shared Metal buffers support initial data, staged writes/uploads, and
buffer-to-buffer copies on that queue; source and staging storage remain owned
through GPU completion. Immutable Metal samplers can be created for normalized
coordinates, with supported filtering, addressing, comparison, border,
anisotropy, and LOD state. Unsupported sampler creation is terminal.
Validated uniform, structured, and byte-address buffer views retain their
parent allocation. [Formatted views](RHIResourceViewsAndTransfers.md) also
require device-specific alignment. Single-sample 2D
textures in R8_UNORM, RG8_UNORM, R16_FLOAT, R32_FLOAT, RGBA8_UNORM,
BGRA8_UNORM, SRGBA8_UNORM, SBGRA8_UNORM, R11G11B10_FLOAT, RGBA16_FLOAT,
RGBA32_FLOAT, and RG32_UINT support transfer and CPU readback flags,
recorded buffer/texture and texture/texture copies with padded row layouts,
pitched 2D uploads, synchronous and asynchronous readback, and validated
transfer views. RGBA8_UNORM and RGBA16_FLOAT cube textures, and RGBA8_UNORM 3D
textures, support mip-aware transfer,
including cube-face readback and pitched 3D uploads. Single-mip, single-sample
RGBA8_UNORM and RGBA16_FLOAT cubes also support color rendering. Each pass
selects one face through the attachment range. Metal binds the cube directly
and uses the face index as the native slice. RGBA8_UNORM 2D arrays and
cube arrays support layer-wise copies, uploads, readback, and transfer views;
cube-array layers are numbered by face across cubes. A 2D texture can copy into
an array layer. Metal maps R16_UNORM for 2D textures and admits RGBA32_FLOAT
cubes for sampling. BC1, BC3, BC5 and BC7 textures require native BC support
and use block-aware upload and readback pitches. The Metal support query
limits these formats to shader resource and CPU readback flags for 2D and
cube textures. The same upload rules apply to encoded and
[retained blocks](../../Assets/Families/TextureSystem.md#optional-dds-block-retention). Other
array/cube/volume formats require their own exact support result. Metal retains
upload and readback storage through GPU completion; an unsubmitted readback is
canceled at shutdown. Sampled and storage views, shader functions and pipelines,
and supported graphics/compute execution are available through the production
RHI path.
Process shutdown destroys the selected module's factory while keeping its DLL
mapped. `RHIExit` then joins the RHI thread and destroys the backend.

### Metal Native Ownership and Cocoa Boundary

MetalRHI core code compiles as C++ against the prepared, pinned Metal-cpp headers.
`MetalCppDevice.cpp` is the only translation unit defining the Foundation, Metal,
and QuartzCore private implementation macros. Native implementation headers stay
backend-private. Shared presentation interfaces use `FRHIPresentationTarget`,
which retains platform-neutral `FNativePresentationTarget` metadata. Common Core,
RHI and window interfaces do not declare Metal layer types. Capability checks
remain unchanged.

Owned native references use `NS::SharedPtr<T>`. Adopt `new`, `alloc/init`, and
`Create` results exactly once with `NS::TransferPtr`; acquire a separate reference
to borrowed/autoreleased objects with `NS::RetainPtr`. Native getters and descriptor
array entries are borrows. Keep their owner alive through every use. Do not put
native objects into default-deleting `std::shared_ptr`.

Use `FMetalAutoreleasePool` in native creation, replay/encoding, asynchronous
pipeline, completion and native-owner destruction scopes. Copy native error text
before draining its pool. Shader/pipeline factories hold RAII candidates and
publish a complete wrapper or failure; pipeline wrappers retain their RHI shader
and vertex-declaration dependencies.

A command completion payload independently owns [GPU resource leases](RHICommandExecution.md#ownership-through-replay), RHI resources,
native resources, deferred backing snapshots and readback buffers through actual
GPU completion. It does not own the command buffer whose handler captures it.
Handlers capture shared submission state and payloads rather than a raw backend.
Readback publication and dependency release precede timeline completion and callback
notification. Shutdown cancels unsubmitted work, joins pipeline creation, drains
native callbacks and flushes resulting RHI deferred deletions before releasing the
queue/device. Pool drainage and CPU replay completion do not indicate GPU completion.

`FGenericWindow::GetPresentationTarget` returns an immutable platform target.
Both RHI initialization and viewport creation consume the same
`FRHIPresentationTarget`; Launch and Mona forward it without extracting backend
handles. The generic target exposes only native window identity. Its shared
ownership retains metadata, not the window; the platform must keep the native
window alive through viewport use and RHI teardown.

The macOS-only `MacOS/MacOSPresentationTarget.h` defines
`FMacOSPresentationTarget`, with a typed borrowed `CA::MetalLayer*`. Only platform
producers, backend implementations and native conformance fixtures include this
header. ApplicationCore constructs it from its known `CAMetalLayer` allocation;
untyped layer pointers cannot be passed directly to its constructor. MetalRHI
checks the platform target type and acquires its own `NS::RetainPtr` reference.
A missing or incompatible platform target is rejected before layer access.
Native boundary casts remain the producer's responsibility. Vulkan uses the same
presentation target's window identity to create its native surface.
The platform owns the window. An invalid Metal target fails viewport creation
without changing the active device or selecting another backend. MetalRHI has no Objective-C++ adapter or runtime
Cocoa class check.
Layer configuration, drawable acquisition, resize and present use QuartzCore/Metal
C++ wrappers. A missing drawable returns without committing presentation work;
the next present attempt can recover. The MetalRHI module compiles entirely as C++.


`RHIInit()` defaults to `ERHIInitializationMode::Windowed`. Vulkan obtains
the provider extension list from ApplicationCore before creating its
instance. It selects a device without a window. Explicit `Headless` startup
skips provider discovery. Neither mode creates or retains a surface.

Each Vulkan viewport creates its own surface. `ValidatePresentSupport` validates
the provisioned queue against the concrete surface before creating a
swapchain. A rejected target fails that viewport without device reselection.
The first viewport follows the same path as later windows.

`RHIInit` returns only after successful startup. A module, thread or backend
initialization failure produces a diagnostic and terminates the process with
`EXIT_FAILURE`. RHI skips device rollback, thread shutdown and module unload.
Only successful startup enters the normal `RHIExit` lifecycle.

## Complete Structural Candidates

Render-pass, framebuffer, descriptor-set-layout, pipeline descriptor-layout,
pipeline-layout, graphics-pipeline, and compute-pipeline construction follows
one rule: native
handles and dependent immutable state remain local until complete, then one
cache or public owner publishes them.

- Render-pass failure propagates and leaves its structural map unchanged.
- Framebuffer attachment views and the framebuffer are local candidates; any
  failure destroys earlier views before propagation.
- Descriptor-set layouts use explicit insertion only after native creation.
  Complete earlier set layouts may remain reusable if a later set fails.
- Pipeline descriptor-layout maps contain only owned non-null complete values.
- Graphics and compute pipeline layout/pipeline handles publish together.
  An ordinary compilation failure yields a failed result for accepted work.
  Device loss and allocation failures remain terminal.

Debug names annotate diagnostics and command regions. They are never structural
cache identity. A failed candidate leaves cache lookup and size unchanged.
A successful retry for the same key publishes one complete entry.

## Supported Profile and Validation Boundary

The established Win64 runtime matrix is Debug Editor, Release Editor, and
Shipping Game. Debug owns focused native and hardware-backed failure/WSI coverage.
Release and Shipping qualify normal diagnostic-off startup; Shipping never
links the Editor detached-viewport path.

The macOS Metal admission baseline is macOS 27+ on Apple Silicon with Apple GPU
Family 9+. Current bounded native functional validation names Apple M4,
macOS 27.0.1 and Debug Editor: real resource/binding/command output, native-layer
lifecycle, selected shader/material pixels and basic normal-window presentation/
shutdown. Other device/OS cohorts require their own receipts before expanding
the release claim. Full scene/preview image parity, extended real-window stress,
current-schema Cook/Game package requalification and comparable performance
were waived in the [Metal closeout](../../../Plans/Archive/2026-10/MetalRHI.md#current-status);
the bounded results establish no acceptance in those areas.

The lasting validation owners are the target-level RHI initialization and render
contract tests, the GPU-serialized Vulkan integration target, the native-test
aggregate, the full runtime build, and normal-window Editor/Game startup
and shutdown through DurinDevTool. Test registration totals are discovered by
the current native-test framework and are not part of this contract.

## Related Documentation

- [RHI public API stability](RHIPublicAPIStability.md)
- [RHI command execution](RHICommandExecution.md)
- [RHI diagnostics and conformance](RHIDiagnosticsAndConformance.md)
- [Viewport rendering](../Pipeline/ViewportRendering.md)
- [Texture system](../../Assets/Families/TextureSystem.md)
- [RHI and Vulkan backend evolution](../../../Roadmaps/Archive/2026-08/RHIAndVulkanEvolution.md)
- [Build and run](../../../Development/Build/BuildAndRun.md)
- [Native tests](../../../Development/Build/NativeTests.md)

## Related Code

- `Engine/Source/Runtime/RHI/Public/RHICapabilities.h`
- `Engine/Source/Runtime/RHI/Public/DynamicRHI.h`
- `Engine/Source/Runtime/RHI/Private/RHIResources.cpp`
- `Engine/Source/Runtime/VulkanRHI/Private/VulkanDynamicRHI.cpp`
- `Engine/Source/Runtime/VulkanRHI/Private/VulkanExtension.cpp`
- `Engine/Source/Runtime/VulkanRHI/Private/VulkanDevice.cpp`
- `Engine/Source/Runtime/VulkanRHI/Private/VulkanTexture.cpp`
- `Engine/Source/Runtime/VulkanRHI/Private/VulkanRenderPass.cpp`
- `Engine/Source/Runtime/VulkanRHI/Private/VulkanFramebuffer.cpp`
- `Engine/Source/Runtime/VulkanRHI/Private/VulkanDescriptorSets.cpp`
- `Engine/Source/Runtime/VulkanRHI/Private/VulkanPipeline.cpp`

- `Engine/Source/Runtime/MetalRHI/Private/MacOS/MetalDynamicRHI.cpp`
- `Engine/Source/Runtime/MetalRHI/Private/MacOS/MetalCommandContext.cpp`
- `Engine/Source/Runtime/MetalRHI/Private/MacOS/MetalSubmission.h`
- `Engine/Source/Runtime/MetalRHI/Private/MacOS/MetalPipeline.cpp`
- `Engine/Source/Runtime/MetalRHI/Private/MacOS/MetalResourceDescriptors.cpp`
- `Engine/Source/Runtime/MetalRHI/Private/MacOS/MetalViewport.h`
- `Engine/Source/Runtime/Core/Public/HAL/NativePresentationTarget.h`
- `Engine/Source/Runtime/Core/Public/MacOS/MacOSPresentationTarget.h`

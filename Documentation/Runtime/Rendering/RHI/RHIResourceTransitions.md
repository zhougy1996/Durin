# RHI Resource Transitions

Summary: Define portable buffer and texture access handoffs, exact range
semantics, recorded command behavior, and the authoritative Vulkan state model.

Modules: RHI, VulkanRHI

## Portable Access Contract

`RHIAccess.h` defines access flags, layouts, aspects and subresource ranges.
`ERHIAccess` describes how an RHI resource was last used and how it will be
used next. Callers express portable intent; Vulkan pipeline stages, access
masks, image layouts, dependency flags, and native handles remain
backend-private. The vocabulary covers vertex and index reads, graphics and
compute uniform reads, graphics and compute shader reads or read/write access,
transfer reads and writes, host reads and writes, indirect-argument reads, color and depth/stencil
attachment access, presentation, and discard.

Compatible read-only intents may be combined. Write intents are exclusive,
apart from the deliberately named shader read/write states. `None` represents
an uninitialized tracked state. `Discard` is valid only as an expected state:
it is a compatibility wildcard that discards prior contents while retaining
all tracked source stages and accesses, and never becomes the resulting state.
New transitions express content discard independently with
`bDiscardContents`, keeping an exact `ExpectedBefore`. Vulkan may use an
undefined old image layout for discard, but still waits for every overlapping
tracked access, including mixed ranges in resources reused across graphs.

`ExpectedBefore` is a checked precondition, not a hint. Replay fails with a
resource-qualified diagnostic when the tracked state for any selected range
does not match it. `RequiredAfter` becomes the tracked state only after the
complete transition batch has validated and its barrier has been recorded.

## Exact Transition Descriptors

Include `RHITransition.h` for buffer and texture handoffs. The split-barrier
object remains in `Experimental/RHITransition.h`.

`FRHIBufferTransition` names a nonempty byte range with `Offset` and `Size`.
`FRHITextureTransition` names nonempty color, depth, or stencil aspects and an
exact mip and array-layer range through `FRHITextureSubresourceRange`.
`FRHIBufferTransition::Whole` and `FRHITextureTransition::Whole` construct the
corresponding whole-resource ranges; they do not weaken range validation.

Public validation rejects null or wrong-kind resources, empty and overflowing
ranges, out-of-bounds subresources, invalid aspect/format combinations,
unsupported access combinations, access incompatible with resource usage, and
overlapping ranges for the same resource in one batch. Disjoint buffer ranges
and texture aspects, mips, or layers remain independently tracked.

## Recording and Replay

`FRHIComputeCommandList::TransitionBuffers` and `TransitionTextures` record typed
commands on regular or immediate command lists. A command owns its descriptor
payload and retains every referenced resource until replay completes. Empty
batches are no-ops. Nonempty batches, split transitions and aliasing barriers
require an active Graphics or AsyncCompute pipeline outside a render pass.
RDG or the direct caller records attachment transitions outside the pass.

Replay uses `GetComputeContext()` to call `RHITransitionBuffers` and
`RHITransitionTextures`. Command ordering, retained lifetime, and observed
state are identical in inline and dedicated-thread execution. Callers can wait
on the closed submission’s completion event or CPU fence.

## Split Transition Contract

`Experimental/RHITransition.h` defines one execution-local, single-use
transition object. `RHICreateTransition` validates and copies its exact buffer
and texture ranges, and the object retains every resource through its final
recorded and backend use. `BeginTransition` and `EndTransition` must pair on the
same command list, cannot nest the same object, cannot overlap another open
transition on the same range, and are illegal inside a render pass. A command
list cannot be sealed while a transition remains open. Graph and manual callers
must not access a transitioned range between the pair; overlapping ordinary
transition commands are rejected while it is open.

Backend split support is published by `FRHIQueueCapabilities::bSplitBarriers`
independently of independent-compute or queue-family support. An unsupported
backend records Begin as a no-op and lowers End to the same complete buffer and
texture barriers used by the ordinary API. This fallback preserves validation,
state updates, resource retention, and results without claiming overlap.

On event-capable Vulkan queues, Begin validates the whole batch and
records the physical queue. If any buffer permits `CPUWriteDiscard`, the
batch uses no event. Even a disjoint write can move the populated prefix
to another allocation. End must run on the original queue, validate both
resource groups and record full barriers against the current backing.
This also applies before the first mapped write. Discarding the entire
buffer while a range is in transition still violates the access rule.

RDG compiles candidate begin/end relationships only when one exact producer
batch precedes the consumer batch. It groups transitions with the same pair,
resolves all physical backings centrally during execution preparation, and uses
split lowering only when both batches map to one physical queue and the backend
publishes support. Begin records after the producer batch; End records before
the consumer barriers. Cross-queue ranges continue through queue ownership
transfer, initial transitions and ambiguous multi-producer ranges remain full,
and transitions within one batch remain full. Consequently begin/end are always
outside render passes and upload/pass batching cannot separate a pair illegally.

The Vulkan backend implements native split lowering with matching
`vkCmdSetEvent2` and `vkCmdWaitEvents2` dependency descriptions. It publishes
the capability only when synchronization2 and native device events are both
available and `DURIN_VULKAN_SPLIT_BARRIERS=1` explicitly selects the diagnostic
policy. Portability-subset devices are conservatively kept on the full-barrier
fallback because Durin does not enable their optional event feature; Apple
MoltenVK additionally reports native events unsupported. Native split remains
off by default: the multi-queue plan's complex performance acceptance was waived,
which does not establish a performance benefit or authorize automatic activation.
Support is not inferred from multi-queue availability.

`VulkanQueueQualificationTests` requires actual event support, checks native
`VkEvent` creation and retention after caller/replay references are released,
and compares compute-written buffer ranges and images against full barriers in
inline and threaded modes. Its RDG case spans native submission batches.
SwiftShader supplies software-device Vulkan API correctness coverage on macOS;
MoltenVK instead exercises the explicitly unsupported full-barrier fallback.
Neither result establishes independent GPU queue overlap.

## Metal State Authority

Metal stores portable access state with each native resource wrapper. Buffer byte
ranges and texture aspect/mip/layer ranges remain independent. Replay preflights
an entire transition batch, including native resource identity and exact
`ExpectedBefore`, before applying any `RequiredAfter`. A mismatch reports the
resource, selected range, expected, tracked and requested accesses. `Discard`
waives only the previous-state comparison; `bDiscardContents` does not waive it.

The current backend uses one queue and tracked Metal resources, so these portable
state updates require no separate native barrier. Ending transfer/compute encoders
and the existing command ordering preserve native hazard synchronization. Split
transition fallback uses the same checked ordinary transition path.

Buffer initialization and convenience writes publish canonical usage access;
raw uploads publish `TransferWrite`. Texture uploads publish the canonical shader
read or storage access for their selected subresource. Render passes validate
attachment access without changing it. Native
hazard tracking does not replace these portable state preconditions.

## Vulkan State Authority

Each Vulkan buffer owns an interval state tracker, and each Vulkan texture owns
state per aspect, mip, and array layer. Explicit transitions, buffer writes,
texture initialization and upload, readback, render-pass entry, and
swapchain acquire and presentation all validate or update these same trackers.
There is no parallel layout-only authority.

Barrier source checks compare the complete tracked mask, subject to the
documented wildcards. When a binding consumes a merged read-only state,
each selected buffer interval or texture subresource must include the
requested read bits. A sampled image can combine graphics and compute
shader reads. Write bindings still require an exact state, and released
queue ownership prevents use even if the access mask matches.

RHI recording validates the transition descriptors. During ordered Vulkan
replay, the context checks access and queue ownership for the entire
same-queue batch, including in Shipping. A bad tail prevents any barrier
or claim for that batch. The full-barrier fallback checks buffers and
textures together. The context selects the backing before encoding.
Exact sources use `MapVulkanResourceState(ExpectedBefore)` directly.
Only `None`, compatibility `Discard` and texture `Tracked` consult source
history for encoding. An exact discard retains the source scope and uses
an undefined old layout. The context resolves depth and back-buffer layout
rules before handing values to the encoder.

`FVulkanBufferBarrier` and `FVulkanImageBarrier` take native handles,
ranges and mapped scopes by value. Encoding has no access to the tracker
or command context. The startup capability `bSupportsSynchronization2`
selects one native representation. Synchronization2 carries stage masks
per barrier. Legacy calls accumulate them across the operation. Vectors
reserve only the current batch size and stay local to the operation.
The same synchronization2 encoder supplies same-queue split events.
Recording and tracker publication stay serial. Split Begin validates
without publishing. End checks the logical inputs again before recording
the wait or full barrier. Only a successful return from recording publishes ownership and
access once per range. An interrupted recording leaves earlier completed
batches intact. This guarantee does not roll back native commands or GPU
failures. Cross-queue ownership transfers retain their separate ordered path.

`IndirectArgumentRead` is a buffer-only, combinable read intent admitted only
for `DrawIndirect` resources. Vulkan maps it to draw-indirect stage and
indirect-command-read access in both synchronization2 and legacy forms; it is
not a graphics or compute shader read.

A transition batch is validated completely before native recording begins.
Buffer intervals split around exact writes and merge again when adjacent
ranges reach the same state. Texture state changes only for the selected
planes and subresources. Tracker state commits after barrier recording returns,
so a rejected batch cannot partially advance the authority.

Color and resolve targets require `ColorAttachmentReadWrite`. The pass declares
`DepthStencilAccess` for depth/stencil targets, including read-only and sampled
depth. Begin validates the selected view ranges. End leaves these states intact.
Load and store actions control preservation of contents. Clearing or discarding
does not replace the entry barrier or remove synchronization with prior writes.

RDG generates the barriers from resource uses. A direct caller transitions
the exact range before the pass and records a transition to the next use,
including `Present` for a back buffer. Vulkan uses the same native attachment
layout at both ends of a pass. Its single subpass adds no external dependencies.
Consecutive writes to the same attachment require a barrier even when the
access remains unchanged. Upload and readback temporarily enter
transfer states through the same mapping and restore the exact prior tracked
state. Swapchain state is retained per native image across wrapper rebinding;
acquire and present do not imply queue-family ownership transfer.

## Boundary and Follow-ups

Vulkan additionally tracks exclusive queue-family ownership by buffer byte
range and texture aspect/mip/layer range. Ordinary barrier recording first
validates the entire batch against that ownership and claims unowned ranges
only after recording succeeds. The ownership state machine can release a
range set under a transfer identity and acquire only the identical set with
matching source and destination families. Released ranges reject accesses,
including discard; unrelated ranges retain their prior ownership. Multi-range
release/acquire rejects mismatches before mutation and rolls metadata back if
allocation fails. Ownership state is recorded execution order, not GPU
completion or permission to recycle storage.

`FVulkanQueueTransfer` owns an immutable resource/range description and a
single-use native release/acquire pair. Source recording captures actual
access scopes and layouts; both sides retain identical ranges, and distinct
families retain identical source/destination family indices and old/new
layouts. Shared-family handoffs omit ownership indices and perform the image
layout change once, on release. Acquire waits for the accepted release sync point
through the native queue's timeline dependencies. Synchronization2 and legacy
lowering use the same saved access mapping. Context payloads retain the pair
and its resource references until their respective queue completions. State
changes are prepared on copies before recording and committed afterward, so
allocation or pairing rejection cannot partially change the tracked resources.
`RHICreateQueueTransfer` exposes this protocol as a shared `FRHIQueueTransfer`.
Creation copies metadata and retains resources without submitting GPU work or
waiting for RHI replay. Invalid or unsupported descriptions return null.
Vulkan routes creation and native test helpers through `FVulkanQueueTransfer::Create`.
It validates queue identities and static range descriptions once before invoking
a private constructor; construction does not repeat batch validation. Release and
acquire still validate the execution phase, current ownership/access state, and
producer sync point independently of this static creation boundary.
`ReleaseQueueOwnership` and `AcquireQueueOwnership` record owning references
outside render passes; within a GPU submission scope, their source or destination
must match the scope's physical queue. Discarding a recording releases its
references without replay. Vulkan routes each side to the corresponding
device-owned context and retains the pair in that context's native payload.
Acquire replay may reference a recorded, unsubmitted release; it adds a GPU
timeline wait and does not wait on the CPU. Explicit GPU submission seals both
provisioned contexts and the coordinator orders producer before consumer using
the [submission batch contract](VulkanMemoryAndGPUCompletion.md#completion-domains).
An unsubmitted producer must be present in that batch. Production RDG scheduling
uses graphics by default; explicitly opted-in async compute additionally requires
a distinct provisioned queue and a multi-queue-aware allocator.

Ordinary transition commands still emit full barriers on their recording queue.
Counted resource views and recorded transfers
consume these exact ranges through the separate
[RHI resource views and transfers](RHIResourceViewsAndTransfers.md) contract. Compute access intent and Vulkan
mapping are available for the synchronous compute pipeline. New transfer commands and
views consume these exact range semantics rather than defining another state
system.

Correctness does not rely on `RHIBlockUntilGPUIdle`, incidental command-buffer
submission, or graphics-only stage assumptions. Existing synchronous readback
may still wait for its utility work to complete so CPU bytes are available;
that completion wait is separate from the memory dependency expressed by the
transition.

The staged adoption of render-graph barrier synthesis, Renderer migration,
transient allocation, and later queue scheduling is owned by the
[Render Graph Architecture Roadmap](../../../Roadmaps/Archive/2026-08/RenderGraphArchitecture.md).

## Related Documentation

- [RHI public API stability](RHIPublicAPIStability.md)
- [RHI command execution](RHICommandExecution.md)
- [RHI resource views and transfers](RHIResourceViewsAndTransfers.md)
- [RHI capabilities and Vulkan startup](RHICapabilitiesAndVulkanStartup.md)
- [Texture system](../../Assets/Families/TextureSystem.md)
- [Viewport rendering](../Pipeline/ViewportRendering.md)
- [Compute shader pipeline roadmap](../../../Roadmaps/Archive/2026-08/ComputeShaderPipeline.md)
- [RHI and Vulkan backend evolution roadmap](../../../Roadmaps/Archive/2026-08/RHIAndVulkanEvolution.md)
- [Render Graph architecture roadmap](../../../Roadmaps/Archive/2026-08/RenderGraphArchitecture.md)
- [Build and run](../../../Development/Build/BuildAndRun.md)
- [Native tests](../../../Development/Build/NativeTests.md)

## Related Code

- `Engine/Source/Runtime/RHI/Public/RHIAccess.h`
- `Engine/Source/Runtime/RHI/Public/RHITransition.h`
- `Engine/Source/Runtime/RHI/Public/RHIContext.h`
- `Engine/Source/Runtime/RHI/Public/RHICommandList.h`
- `Engine/Source/Runtime/RHI/Private/RHIResources.cpp`
- `Engine/Source/Runtime/RHI/Private/RHICommandList.cpp`
- `Engine/Source/Runtime/VulkanRHI/Private/VulkanResourceState.h`
- `Engine/Source/Runtime/VulkanRHI/Private/VulkanResourceState.cpp`
- `Engine/Source/Runtime/VulkanRHI/Private/VulkanContext.cpp`
- `Engine/Source/Runtime/VulkanRHI/Private/VulkanBuffer.cpp`
- `Engine/Source/Runtime/VulkanRHI/Private/VulkanTexture.cpp`
- `Engine/Source/Runtime/VulkanRHI/Private/VulkanViewport.cpp`

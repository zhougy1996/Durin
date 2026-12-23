# RHI Resource Transitions

Summary: Define portable buffer and texture access handoffs, exact range
semantics, recorded command behavior, and the authoritative Vulkan state model.

Modules: RHI, VulkanRHI, MetalRHI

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
an uninitialized tracked state. Vulkan maps a fresh `None` source without
consulting previous accesses. `Discard` as a source orders all commands
and memory reads and writes with undefined old image layout. When the
producer is known, `bDiscardContents` drops contents while retaining its
exact source scope. Queue family transfers still require matching handoffs.

An exact `ExpectedBefore` supplies the source scope. Enabled logical
validation checks it against the buffer generation or selected texture
subresources. Recording the barrier alone
does not publish the requested access.

## Exact Transition Descriptors

Include `RHITransition.h` for `FRHITransitionInfo` and `FRHITrackedAccessInfo`.
The former describes a barrier with a source, destination and discard intent.
A barrier selects exact bytes or image aspects, mips and layers.
Publication names a whole `FRHIViewableResource`, its access and the
pipeline mask. Each texture or buffer holds one `FRHITrackedAccess`.
Split objects live in
`Experimental/RHITransition.h`.

Public validation rejects null or wrong-kind resources, empty and overflowing
ranges, out-of-bounds subresources, invalid aspect/format combinations,
unsupported access combinations, access incompatible with resource usage, and
overlapping ranges for the same resource in one batch. Disjoint ranges of
one buffer must agree on the destination access. Each resolved backing has
one logical access and pipeline mask shared by all its views. A partial
transition changes that state for the whole backing. Texture aspects, mips
and layers retain independent states.

Native synchronization still covers the specified bytes. A logical state
change cannot make bytes outside a barrier visible to another consumer.
Cover all hazards with the native ranges, or use a whole-buffer barrier.
Use distinct buffers for simultaneous uses that require incompatible states.

## Recording and Replay

Use `FRHIComputeCommandList::Transition` for a batch of whole resources.
`FRHITransitionInfo::Whole` selects all bytes or all format aspects, mips
and array layers. Every entry must cover its complete resource, even if a
set of partial entries would collectively cover it. Invalid batches fail
before recording. One command owns the mixed descriptors and references,
encodes barriers, then publishes under a mutation fence.

Use `TransitionInternal` for explicit barriers, including partial ranges.
It shares the backend operation with manual transitions. It leaves access
publication to the owner. `SetTrackedAccess` takes publication descriptors
without source or discard fields. Repeated resources and empty pipeline
masks are invalid. A patch alone cannot publish partial state. Reconcile
the whole resource before publishing. Empty batches are
no-ops. Nonempty batches require an active pipeline outside a render pass.
RDG compiles one final access for each published resource. The graphics
epilogue reconciles unused texture subresources too, then publishes whole
resources even when the last use needed no further barrier. Pending
publication keeps its physical backing until the command takes ownership.
A transient lifetime ending in discard has no publication. RDG texture
uploads consume the graph barrier directly. Standalone uploads publish
using the queue context pipeline even when the list has no active pipeline.
Extraction slots and GPU completion do not update access.

## Split Transition Contract

`Experimental/RHITransition.h` defines one execution-local, single-use
transition object. Set `FRHITransitionDesc::SrcPipelines` and `DstPipelines`
to the effective recording pipelines. RDG resolves graphics fallback before
creation. Both endpoints must currently name the same single pipeline.
`AsyncCompute` requires an independent compute queue. The factory rejects
unset, combined or unknown masks, cross-pipeline pairs and empty resource
lists. An ordinary empty `Transition` remains a no-op.

`RHICreateTransition` validates and owns the description's exact buffer
and texture ranges, and the object retains every resource through its final
recorded and backend use. Each object accepts one `BeginTransition` and one
`EndTransition` outside render passes. Recording checks pipeline and scope
and holds a reference. Only execution consumes each side, exactly once.
Discard of an unfinished recorder releases its reference without changing
the transition. A replacement recorder may still supply that side.
Canceling replay with an executed Begin still open is terminal because
there is no backend rollback.

Either side can be recorded first. The same [executor](RHICommandExecution.md#command-list-roles)
must execute Begin before End. Immediate and finite lists may share a pair
across dispatches. End checks that Begin finished on this executor before
calling the backend. Each executed Begin must close by frame end or executor
teardown, even if a caller retains a reference to the transition.
Ordered Begin resolves tracked access once. Both commands retain the object
through their replay storage and backend use. Until End, each selected buffer is blocked
in full, including views disjoint from the native barrier. Textures block
only the selected subresources. This applies to accesses, ordinary barriers
and other split transitions. Publication requires the entire resource to be free.
Recording checks the active pipeline against the source at Begin and the
destination at End. Participation, scope and execution ordering checks remain
active with optional validation off. With validation enabled the context captures each
resolved backing at execution. Ordered replay checks overlap against that
generation, including across submission boundaries. A fallback that emits
only an End barrier still records both logical operations.

Begin and End record barriers only. A manual caller that needs subsequent
tracked reads calls `SetTrackedAccess` after reconciling all ranges at End.

Backend split support is published by `FRHIQueueCapabilities::bSplitBarriers`
independently of queue topology. This flag controls native events only.
Without events, Vulkan still checks single use at Begin and the original
physical queue at End. End emits the complete buffer and texture barriers
used by the ordinary API. This fallback preserves validation,
state updates, resource retention, and results without claiming overlap.

On event-capable Vulkan queues, Begin validates the whole batch and
records the physical queue. If any buffer permits `CPUWriteDiscard`, the
batch uses no event. A discard lock can replace the entire allocation.
Before mapped and fallback discard writes, optional validation captures the
outgoing backing. Ordered validation replay rejects a discard overlapping
an open split on that backing. This diagnostic can occur after native encoding.
Without validation the caller remains responsible for the access rule.
Vulkan records the full barrier against the current allocation at End and
retains its active mapped range through GPU completion.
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

Metal checks the entire batch for descriptor validity and native identity.
Optional RHI validation verifies each source before applying any destination.
Only an unknown-producer discard waives the previous access comparison.

The current backend uses one queue and tracked Metal resources, so these portable
state updates require no separate native barrier. Ending transfer/compute encoders
and the existing command ordering preserve native hazard synchronization. Split
transition fallback uses the same checked ordinary transition path.

Raw buffer uploads leave the buffer in `TransferWrite`. The caller
transitions to the next use. Render passes validate attachment access
without changing it. Native hazard tracking does not replace these
portable state preconditions.

## Vulkan State Authority

Vulkan tracks one exclusive owner family per resolved buffer backing.
All views of that backing share the owner, including disjoint byte ranges.
Separate allocations in a shared native buffer have independent owners.
Texture ownership remains per aspect, mip and layer.
Logical access checks use optional RHI validation. Sources for execution
come from explicit barriers or resource-level RHI publication. The swapchain
keeps present state per image across wrapper rebinding.

Barrier source checks compare the complete tracked mask, subject to the
documented wildcards. When a binding consumes a merged read-only state,
each buffer or selected texture subresource must include the
requested read bits. A sampled image can combine graphics and compute
shader reads. Write bindings still require an exact state, and released
queue ownership prevents use even if the access mask matches.

RHI recording validates transition descriptors. Vulkan checks physical
ownership across the full batch before encoding on the serial context.
[Independent graphics primaries](RHICommandExecution.md) encode internal
barriers privately. On submission Vulkan checks the recorded owners against
the queue family before claiming them. The parent checks every child
against the pass queue before accepting the first child. Queue transfers
cannot occur inside a chain or a parallel pass. Logical uses and barriers
retain command order even when a context spans several lists. Discarding
an unsubmitted batch releases its commands and operations.

First use can claim an exclusive backing or image range without a
barrier. Workers record the resolved buffer owner or image tracker and
subresource range. Replay leases keep the backing alive. Serial contexts
claim directly. Uniform pages shared by all active families need no
exclusive claim. Views, copies, mapped writes, readbacks and ordinary
buffer barriers retain their exact byte bounds. Draw and dispatch check
resolved descriptor ranges even on cache hits, including dynamic offsets.
GPU-selected indices and indirect arguments do not narrow ownership.
Exact sources use `MapVulkanResourceState(ExpectedBefore)` directly.
Ordered replay resolves a tracked source from the published resource
without changing the original descriptor. Explicit pairs skip that read.
A `Tracked` destination restores published access. Fresh resources begin
at `None`. A destination must resolve to a usable access. Split Begin resolves once for both halves. Queue transfers
resolve at release against the logical resource before capturing the backing.
The physical queue pair remains authoritative for ownership.
The context resolves depth and back-buffer layout
rules before handing values to the encoder.

`FVulkanBufferBarrier` and `FVulkanImageBarrier` take native handles,
ranges and mapped scopes by value. Encoding has no access to the tracker
or command context. The startup capability `bSupportsSynchronization2`
selects one native representation. Synchronization2 carries stage masks
per barrier. Legacy calls accumulate them across the operation. Vectors
reserve only the current batch size and stay local to the operation.
The same synchronization2 encoder supplies same-queue split events.
Vulkan checks physical ownership before encoding an event wait or a full
barrier. A failed ownership preflight claims no ranges in that batch.
Serial claims can precede logical replay. A terminal validation error
stops submission and cannot roll back commands already encoded or their
physical claims. Queue transfer, host writes,
renames and image acquisition keep their own ordered responsibilities.

`IndirectArgumentRead` is a buffer-only, combinable read intent admitted only
for `DrawIndirect` resources. Vulkan maps it to draw-indirect stage and
indirect-command-read access in both synchronization2 and legacy forms; it is
not a graphics or compute shader read.

With RHI validation enabled, RHI tracks access per buffer backing and per
texture plane, mip and layer. Byte ranges remain available for bounds
checks and diagnostics. Publication updates the externally visible access at
execution so later `Tracked` barriers can resolve before submission.
Ordered replay checks the captured access and pipeline mask at the publication
point without publishing again. Ordinary transitions
use the executing pipeline and queue transfers advance validation on
acquire. Resource implementations can initialize or reset tracked state
when their backing changes.

Each assertion retains the resolved buffer backing or texture and its
image state generation, range, access and executing pipeline. A later
buffer rename or image exchange cannot redirect an earlier assertion.
Every selected range must include the executing pipeline.
A shared pipeline mask permits either consumer, but publication still
requires exact equality. Serial and independent contexts record assertions,
transitions, split markers and publication checks in execution order.
Each transition batch checks every source before applying its destinations.
Split Begin installs markers only after all entries pass. End requires matching
markers and source states for the entire batch before removing any marker or
changing access. An invalid tail leaves the earlier entries unchanged.
The validation decorator submits the operations before the corresponding
native batches. Physical queue ownership remains a backend responsibility.

`ENABLE_RHI_VALIDATION` in RHIDefinitions.h defaults to one in Debug and
Release and zero in Shipping. A build override must be identical across
modules because it changes public RHI types. Zero removes context links,
shader validation metadata, per-resource states and deferred operation lists.
The standalone state algorithms remain available for CPU conformance tests.

When compiled in, validation is on unless `DURIN_RHI_VALIDATION=off` is set
before startup. RHI caches this decision for the process. Disabling validation
skips wrapper and tracker allocation without changing type layout. Backends
initialize new resources through `RHIValidation::SetAccess` before first use.
Host and staging writes during recording use `RecordValidationAccess`.
Native helpers route their internal barriers and copies through the outer
context. Internal drains accept preceding checks before bypassing normal
submission.
General assertions still follow `DO_CHECK`.
Mandatory legality, lifetime, queue ownership, source resolution and
publication remain independent. Native Vulkan diagnostics use their own
setting. Preserved image ranges must have a single source layout.

Color and resolve targets require `ColorAttachmentReadWrite`. The pass declares
`DepthStencilAccess` for depth/stencil targets, including read-only and sampled
depth. At Begin the validation context checks attachment formats, sample counts,
extents and view usage, rejects overlapping subresources and records each
selected range once, including the parent of a parallel pass. End leaves these states intact.
Load and store actions control preservation of contents. Clearing or discarding
does not replace the entry barrier or remove synchronization with prior writes.

RDG generates the barriers from resource uses. A direct caller transitions
the exact range before the pass and records a transition to the next use,
including `Present` for a back buffer. Vulkan uses the same native attachment
layout at both ends of a pass. Its single subpass adds no external dependencies.
Consecutive writes to the same attachment require a barrier even when the
access remains unchanged. Uploads leave transfer write access. Readback
uses transfer read and restores the requested source state when needed.
Swapchain state is retained per native image across wrapper rebinding;
acquire and present do not imply queue-family ownership transfer.

## Boundary and Follow-ups

Use ordinary barriers on a single queue. Between distinct queues,
`FRHIQueueTransferDesc::Buffers` requires whole logical buffers. Vulkan
rejects partial handoffs and concurrent uniform pages at creation. Use
separate buffers when views need independent owners. Release resolves
the current backing once. Both halves retain its native handle, allocation
offset and full logical size, even across a rename. Validation captures
the same generation for Begin and End.

`FVulkanQueueTransfer` pairs one release with one acquire. Distinct queues
in a single family still check the owner and claim first use. They use
`VK_QUEUE_FAMILY_IGNORED`, skip family changes and tracker copies, and
perform image layout changes once on release. Pairing and producer waits
remain mandatory. The family tracker cannot detect unordered uses within
one family. Logical split checks run when RHI validation is enabled.

Across families, both barriers carry matching families, ranges and layouts.
Each exclusive buffer permits one pending transfer. Only its source,
destination and token can complete it. Released resources reject all uses,
including discard. Textures match exact subresource sets and preserve other
subresources. Each half checks the entire batch before changing any owner.
Only cross-family texture changes require temporary tracker copies.
Synchronization2 and legacy barriers use the same saved mappings. Context
payloads retain the pair and resources through queue completion. Recorded
ownership alone cannot establish GPU completion or permit recycling.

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

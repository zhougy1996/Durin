# RHI Resource Transitions

Summary: Define portable buffer and texture access handoffs, exact range
semantics, recorded command behavior, and the authoritative Vulkan state model.

Modules: RHI, VulkanRHI, MetalRHI

Last reviewed: 2026-12-24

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
texture producer is known, `bDiscardTextureContents` drops the selected
texture contents while retaining the exact source scope. Queue family
transfers still require matching handoffs.

An exact `ExpectedBefore` supplies the source scope. Enabled logical
validation checks it against the buffer generation or selected texture
subresources. Recording the barrier alone
does not publish the requested access.

## Exact Transition Descriptors

Include `RHITransition.h` for `FRHITransitionInfo` and `FRHITrackedAccessInfo`.
The former describes a barrier with source and destination access.
A barrier selects a whole buffer or exact texture aspects, mips and layers.
Publication names a whole `FRHIViewableResource`, its access and the
pipeline mask. Each texture or buffer holds one `FRHITrackedAccess`.
The same header declares `FRHITransitionDesc` and `FRHITransition`.

Public validation rejects null or wrong-kind resources, invalid access or
usage, invalid texture ranges, overlapping texture subresources and repeated
buffers in one batch. Even identical buffer entries are duplicates. Views of
one buffer generation share its access and pipeline mask. Texture aspects,
mips and layers retain independent states.

A Vulkan buffer barrier starts at the current backing offset and covers the
logical buffer size. A suballocation does not cover neighboring allocations.
Copies, mapped writes, readback slices and views retain their byte bounds.
Widening synchronization never widens the data transferred or authorizes a
partial write to discard surrounding contents.

## Recording and Replay

Use `Commands.Transition({Resource, Before, After})` for a whole buffer
or texture. The three-argument `FRHITransitionInfo` constructors and
`Whole` select all bytes or all format aspects, mips and array layers.
Pass a span for a batch. Every entry must cover its complete resource, even if a
set of partial entries would collectively cover it. Invalid batches fail
before recording. One command owns the mixed descriptors and references,
encodes barriers, then publishes under a mutation fence.

Use `TransitionInternal` for a single explicit barrier or a batch, including
texture ranges such as `Commands.TransitionInternal({Texture, Range, Before, After})`.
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

`FRHITransition` is an execution-local, single-use object. `RHICreateTransition` distinguishes two descriptions.

- With resources, use effective recording pipelines. Resolve async
  eligibility before creation. A shared queue uses graphics for both
  sides. A device advertising `bResourceHandoffs` also accepts distinct
  single pipelines. Whole buffers and exact texture ranges can share
  one edge. Invalid ranges reject the entire description.
- In one ownership domain a single pipeline can fork to `All` or join
  from `All`. The shared side must specify transfer read, combined
  graphics and compute shader read, or combined graphics and compute
  uniform read. The join must preserve contents. Exclusive cross-family
  storage cannot have two simultaneous owners. Reject `All` to `All`.
  Before a backing exists, `FRHIQueueCapabilities::SupportsSharedResourceReads`
  checks the queue topology and resource handoff capability.
  `IsRHISharedReadAccess` checks the complete proposed access union.
  `FRHIBuffer::SupportsQueueHandoffs` identifies backing restrictions for
  both exclusive transfers and shared reads. Vulkan uniform binding pages
  reject handoffs. Creation checks each buffer along with the descriptor,
  resource usage and backend restrictions. Execution-only edges have their own capability check.
- With empty `Infos`, a device advertising `bExecutionTransitions` accepts
  unequal logical masks drawn from `Graphics`, `AsyncCompute` and `All`.
  The factory resolves both masks to graphics on a shared queue or when
  `bAllowAsyncCompute` is false. This lets an allocator force serial
  execution on a device that also has a compute queue. Use the
  returned object's effective masks for recording. Equal, unset and unknown
  input masks are rejected. Ordinary empty `Transition(Infos)` remains a no-op.

An execution-only transition orders the source prefix before dependent
work. It changes no resource state, ownership or tracked access. Record
Begin after the covered commands and End before the dependent commands.
Each side can use a separate submission scope. A scope stays pinned to
one physical queue. End may run after native completion of the source.
Use distinct objects for separate consumers on the same pipeline.
Direct callers cannot disable a cross-queue fence. A previous wait can
cover a resource's last access and still precede its new release barrier.
Only [RDG](../Pipeline/RenderGraphExecution.md#transition-and-execution-contract)
can omit a covered execution-only edge before creating the object.
Vulkan uses [payload dependencies](VulkanMemoryAndGPUCompletion.md#completion-domains)
even with native events disabled. A destination that also participated
as a source gets a local execution barrier, including on graphics fallback.

`RHICreateTransition` validates and owns the description's whole buffers
and exact texture ranges, and the object retains every resource through its final
recorded and backend use. Recording checks pipeline membership and scope
outside render passes and holds a reference. Only execution consumes a
participant. The internal replay model tracks pending source and destination
masks separately. A pipeline present on both sides owes one `BeginTransition`
and one `EndTransition`. The constructor takes the device's queue topology
to bind [validation fences](RHICommandExecution.md#queue-dependency-validation)
to physical endpoints.

A resource transition declares all active source pipelines, even when
discarding contents. Creation and alias reset can leave the first use
without an owner. An exclusive owner changes queues by explicit handoff.
Shared readers return to exclusive use through a join with both Begins.
An empty wait cannot substitute for either release. Durin exposes no
caller-controlled `NoFence` or implicit pipeline decay. RDG may omit
only the covered empty dependencies described above.

Discard of an unfinished recorder releases its reference without changing
the transition. A replacement recorder may still supply that side.
Canceling replay with an executed Begin still open is terminal because
there is no backend rollback.

Either side can be recorded first. The same [executor](RHICommandExecution.md#command-list-roles)
must execute all source Begins before any destination End. Immediate and
finite lists may share a transition across dispatches. The first Begin
opens one transition and resolves tracked access once. Every subsequent
participant checks executor identity and observes that resolution. Replay
publishes the remaining masks only after the backend call returns. The last
End closes the transition. Missing participants leave it open at frame end
or teardown even if the caller drops its reference.
A pending handoff blocks the selected buffer generation in full and
only the selected texture subresources. A fork releases each reader at
its own End. A join closes each reader at its Begin and requires both
before the destination can proceed. A discard write can detach a leased
generation. Reusing that generation still requires its acquire. Local
splits reject a discard during the split. Publication requires the
entire resource to be free.
Participation, scope and execution ordering checks remain
active with optional validation off. With validation enabled the context captures each
resolved backing at execution. Ordered replay checks overlap against that
generation, including across submission boundaries. A fallback that emits
only an End barrier still records both logical operations.

Resource Begin and End order the handoff without publishing tracked access.
A manual caller that needs subsequent
tracked reads calls `SetTrackedAccess` once with the effective destination
mask after reconciling all ranges at End. Never publish the state of an old
generation onto a renamed logical handle. RDG retains its own publication
boundaries.

Backend split support is published by `FRHIQueueCapabilities::bSplitBarriers`
independently of queue topology. This flag controls native events only.
For local resource splits without events, Vulkan checks single use at Begin and the original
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

[RDG](../Pipeline/RenderGraphExecution.md#transition-and-execution-contract)
groups dependencies with identical producer and consumer boundaries.
Cross-queue transitions carry initial releases, exact handoff ranges
or execution alone, including the terminal graphics join. On one queue
RDG can select native split barriers for an unambiguous producer and
consumer on distinct batches. Other local barriers remain full.
Participants execute outside render passes.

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

## Validation identity and subresources

An operation captures the buffer backing or image generation during
translation. The retained buffer supplies its own validation state even
when a later discard redirects the logical buffer. An image operation
retains the texture and the state object selected before a swap. Recorded
ranges, pipeline states and [queue history](RHICommandExecution.md#queue-dependency-validation)
therefore refer to the same storage throughout replay.

A buffer has one access state. A texture starts with one state for all
aspects, mips and layers. Read-only queries keep this representation.
A partial change copies the whole state into slots for the format's
actual planes, array layers and mips. Ordinary assertions keep the
representation intact even after a signal. A partial transition may
require expansion solely because its fence value changed. A whole
assignment restores one active state and preserves the maximum last
transition value per pipeline. Storage capacity can be reused.

Each subresource has independent graphics and async compute states.
Outside a split, `Previous` records the declared access and pipelines for
barriers and publication. `Current` governs bindings after UAV decay.
Begin stores the declared source in `Previous`, the target in `Current`
and the original range and discard intent alongside them. A transitioning
pipeline cannot use the range. End must match the entire descriptor, even
when a smaller range would select only transitioning subresources.

A single source replicates Begin to both slots. A fork End releases just
its executing reader. That reader may begin a join while the peer still
awaits the fork. A join Begin updates only its own slot. Exclusive End
checks both slots before installing the destination in both. Each batch
checks every range before changing any state. Only operations replacing
both slots may collapse an expanded texture. Fence history stays separate
from replicated access state.

### UAV write decay

Ordered validation replay treats each bound UAV as a potential write.
It checks the writable slots of one command together, then consumes
permission for each affected buffer backing or texture aspect, mip and
layer. A later write without a barrier reports `Missing UAV barrier`.
Disjoint buffer views still share one backing. Untouched texture
subresources retain their permissions.

The last declared access remains the source for transitions and tracked
publication. Publishing it or waiting for completion cannot rearm a UAV.
A full barrier or matching split End restores permission for its range,
even when the access is unchanged. For example, two dispatches writing
the same storage image require a `ComputeShaderReadWrite` to
`ComputeShaderReadWrite` barrier. Durin has no UAV overlap scope.

## Transient ownership and reuse

The [RDG allocator](../Pipeline/RenderGraph.md#transient-backing-aliasing)
may lend the same fixed backing repeatedly. The validation decorator binds
an alias root to a new allocation before exposing it. Each successful
aliased creation shares that allocation with its source. Ordinary fixed
pool entries use the same lifetime checks without a native alias barrier.
A generation is persistent, acquired or discarded. Allocation occupancy
survives handle destruction without holding a reference to the handle.

| Ordered event | Preconditions and effect |
| --- | --- |
| `AliasingBarrier({nullptr, Root})` | Acquire an unoccupied allocation through its root. |
| `AliasingBarrier({Before, After})` | Discard the current owner and acquire a distinct generation of the same allocation. |
| `AliasingBarrier({Last, nullptr})` | Discard the last owner. Its next acquisition supplies the native memory dependency. |
| Pool acquire or return | Start a fresh lifetime or close the current borrow. A later use of a returned backing fails validation. |
| Pool export | Start a fresh persistent lifetime outside the pool. Counted references own the exported resource. |

Preflight both endpoints before committing either change. An open split
blocks a lifetime change. Join all outstanding pipeline participants
before discard. Reacquisition resets whole access, expanded texture
states and transition fence values. Every access, publication and
transition checks the captured generation, even when the requested
before access is `Discard`. Discarding contents does not transfer ownership.
A whole-allocation handoff covers every aspect, mip and layer. A view
or partial transition cannot release part of the allocation.

Only recorded operations affect replay. Canceling a recorder releases
its references without changing ownership. Consuming an operation drops
its validation references independently of the backend's [GPU retirement](VulkanMemoryAndGPUCompletion.md#completion-domains).
Neither an alias barrier nor returning a pool borrow orders different
queues or proves that a native allocation can be destroyed.

## Metal State Authority

Metal checks the entire batch for descriptor validity and native identity.
Optional RHI validation verifies each source before applying any destination.
Only an unknown-producer discard waives the previous access comparison.

The current backend uses one queue and tracked Metal resources, so these portable
state updates require no separate native barrier. Ending transfer/compute encoders
and the existing command ordering preserve native hazard synchronization. Split
transition fallback uses the same checked ordinary transition path.
An execution-only edge resolves both roles to graphics and preserves
encoder order on queue zero without creating an interqueue wait.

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
exclusive claim. Views, copies, mapped writes and readbacks retain their
exact byte bounds. Draw and dispatch check
resolved descriptor ranges even on cache hits, including dynamic offsets.
GPU-selected indices and indirect arguments do not narrow ownership.
Exact sources use `MapVulkanResourceState(ExpectedBefore)` directly.
Ordered replay resolves a tracked source from the published resource
without changing the original descriptor. Explicit pairs skip that read.
A `Tracked` destination restores published access. Fresh resources begin
at `None`. A destination must resolve to a usable access. The first Begin resolves against the logical resource before capturing
the backing for every participant.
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
use the executing pipeline. Cross-queue transitions validate the
release at Begin and the matching acquire at End. Resource implementations can initialize or reset tracked state
when their backing changes.

Assertions use the [captured identity](#validation-identity-and-subresources),
range, access and executing pipeline.
Every selected range must include the executing pipeline.
A shared pipeline mask permits either consumer, but publication still
requires exact equality. Serial and independent contexts record assertions,
transitions, per-pipeline progress and publication checks in execution order.
Each transition batch checks every source before applying its destinations.
Split Begin installs markers only after all entries pass. End requires matching
markers and source states for the entire batch before removing any marker or
changing access. An invalid tail leaves the earlier entries unchanged.
The validation decorator submits the operations before the corresponding
native batches. Physical queue ownership remains a backend responsibility.

[Compiling validation out](RHIDiagnosticsAndConformance.md#portable-rhi-validation)
removes context links, shader validation metadata, per-resource states and
operation lists. Standalone state algorithms remain available for CPU tests.
Runtime disablement skips decorator and replay allocation while preserving
type layout. Source resolution, publication and native ownership still apply.
Preserved image ranges must have a single source layout.

Backends may seed private initial data with `RHIValidation::SetAccess`
before first use. During execution, report backing changes and host or
staging writes through `RecordValidationAccess` at their command position.
Route internal RHI barriers and copies through `GetHighestLevelContext()`.
`FlushValidation()` submits the serial prefix to replay. Before an internal
native submit, `FlushValidationForSubmit()` also checks for stalled dependencies.
Neither operation proves GPU completion.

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
Each Vulkan swapchain image view retains its own presented access and
validation generation. Rebinding the wrapper selects that generation.
Recreation allocates fresh views even if native handles are recycled.
The fallback rendering image keeps its state through the wrapper swap.
Acquire and present do not imply queue-family ownership transfer.

## Boundary and Follow-ups

Use `RHICreateTransition` for a resource handoff. Vulkan rejects concurrent
uniform pages. Use separate buffers when views
need independent owners. The first Begin captures the physical backing,
native handle, allocation offset, full logical size and mapped range lease.
Acquire never resolves the logical handle again. Both payloads register
their own GPU use. Even a completed producer cannot recycle a generation
while the transition still needs it for a late acquire.

`FVulkanTransition` owns the release and acquire mappings. Its release
barrier precedes the producer signal. The destination waits before the
acquire barrier. Both use the [payload phase rules](VulkanMemoryAndGPUCompletion.md#completion-domains).
Adjacent handoffs can share a payload point. Each transition still records
its own barriers in replay order, retains its backing and consumes its own
validation fence. The backend collects dependencies before native submission
without deferring ownership changes to submission time.
Distinct queues in one family still synchronize and claim first use but
use `VK_QUEUE_FAMILY_IGNORED`. The layout changes once at release for a
single source. A join changes layout on the destination after both readers
finish. The family tracker cannot detect unordered uses within one family.
Logical split checks run when RHI validation is enabled.

Across families, both barriers carry matching families, ranges and layouts.
Each exclusive buffer permits one pending transfer. Only its source,
destination and token can complete it. Released resources reject all uses,
including discard. Textures match exact subresource sets and preserve other
subresources. Each half checks the entire batch before changing any owner.
Only cross-family texture changes require temporary tracker copies.
Synchronization2 and legacy barriers use the same saved mappings. The
[device startup overrides](RHICapabilitiesAndVulkanStartup.md#device-and-queue-publication)
select the barrier path and queue topology independently. Context
payloads retain the pair and resources through queue completion. Recorded
ownership alone cannot establish GPU completion or permit recycling.

Select the effective pipeline for each participant. A pinned submission
must match its physical queue. Put the handoff ranges on the transition
that orders the work. A separate queue-ID release or acquire is unnecessary.
A pending producer remains eligible for targeted submission. No CPU
wait is inserted. [RDG](../Pipeline/RenderGraphExecution.md#transition-and-execution-contract)
uses graphics by default. Async compute requires graph opt-in, a distinct
provisioned queue and a multi-queue-aware allocator when the graph requests
transient storage.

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

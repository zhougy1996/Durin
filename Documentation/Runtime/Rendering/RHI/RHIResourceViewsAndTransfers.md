# RHI Resource Views and Transfers

Summary: Define explicit resource views, shader ranges and attachment
lowering, validated recorded copies and asynchronous GPU readback shared by RHI backends.

Modules: RHI, RenderCore, VulkanRHI, MetalRHI

Last reviewed: 2026-12-27

GPUScene is a client of ordinary structured `FRHIBuffer` storage and counted
ranges. Dirty updates use ordered `WriteBuffer` patches; culling declares scene
reads, ID writes and indirect reads through RDG. No GPUScene-specific RHI resource
class or rendering readback is required. The scene-level policy is specified in
[GPUScene](../Scene/GPUScene.md).

## Counted View Contract

Use `FRHIViewDesc::CreateBufferSRV`, `CreateBufferUAV`, `CreateTextureSRV`
or `CreateTextureUAV` to describe shader access. `GetViewInfo` resolves
defaults against the parent and returns a recoverable error for invalid
portable requests. Command-list `CreateShaderResourceView` and
`CreateUnorderedAccessView` require success. Their counted `FRHIView`
objects retain the parent and expose immutable resolved information.
Both dynamic RHI factories receive the recording `FRHICommandListBase&`.
Pass the actual recording list through range helpers, caches and validation.

Vulkan enqueues initialization of a renameable buffer view on that list
with an enabled mutation fence. Submit creation before consumer lists.
The command owns the view until replay or discard. Discarding creation
also discards the initialization, so do not publish such a view to users
of another list. Fixed buffers and textures initialize directly and can
be prepared by independent recorders without submitting their lists.

Structured buffers use the parent stride. Raw elements occupy four bytes.
An omitted count selects the entire buffer at offset zero. Explicit ranges
must be nonempty, divisible by the stride and in bounds. A UAV requires
unordered access usage. For typed views, give the parent `FormattedBuffer`
usage and set `FRHIViewDesc::EBufferType::Typed` and the pixel format.
An element occupies one texel. Slang preserves numeric class and SRV/UAV
access. `FRHIViewDesc::GetViewInfo` checks structural validity. Optional
paths call `RHIIsTypedBufferViewSupported` with the parent and request
before creating the view. An unavailable backend returns false.

Vulkan checks role-specific format features, offset alignment and element
limits. Metal accepts R32_UINT, R32_SINT, R32_FLOAT, RGBA8_UNORM,
RGBA16_FLOAT and RGBA32_FLOAT subject to device alignment and an initial
16384-element policy limit. The device's texture buffer alignment applies
to the offset and native row bytes. Row padding must fit the backing buffer.
The shader sees only the requested texels. Access tracking uses the exact
buffer range. Metal binds the buffer-backed texture in the texture slot
space and retains the view and parent through submission. Normal buffer
updates are ordered blits to a fixed allocation.
Counters, append buffers, acceleration structures and bindless handles are
unavailable.

A sampled view selects one aspect and a valid mip range. Depth is the sampled
default for depth/stencil. Cube and cube-array views take cube indices
in the builder. The resolved range counts physical faces. A single cube
view can select one aligned six-face group from a cube array. Use a 2D
view for one face and a 2D array for consecutive physical layers.
Vulkan forwards the resolved physical range to `eCubeArray`, `eCube`,
`e2DArray` or `e2D` views without rescaling. For example, cube index 1
spans layers 6 through 11. Its +Z face is layer 10 for a 2D UAV, copy
region or subresource barrier. Within a view restricted to that cube and
mip 1, sampling starts at cube index 0 and LOD 0.

A storage view selects one color mip, default zero. Cube resources default
to a writable 2D array. RDG lowers one writable face to 2D and tracks
all layers of a multi-layer write individually. A 3D mip covers all its
depth slices and has one array layer. Metal supports layered and volume
storage for RGBA8_UNORM and RGBA16_FLOAT within the exact texture limits.
Multisampled textures are read-only
through shader views. Resolve destinations have independent ranges.

`FRHIUniformBufferView` retains a native uniform range. Attachments and
copies carry ranges by value. Commands retain the underlying textures.
Only shader views participate in the backing's shader cache. Shader
lookup compares the parent and resolved role, format, dimension and range.
Vulkan resolves external images at replay and defers deletion of owned handles.

## Experimental Transient Aliasing

`Experimental/RHITransientAliasing.h` owns the opt-in allocation policy and
memory-handoff value. `FRHITextureCreateDesc::Aliasing` and
`FRHIBufferCreateDesc::Aliasing` default to disabled. The related DynamicRHI
support query and aliased factories, and command-list/context aliasing barriers,
remain experimental while multi-queue qualification is open.

The renderer allocator checks `RHISupportsTransientAliasing` before admitting
a chain root. A pool miss calls `RHITryCreateTransientTextureRoot` or
`RHITryCreateTransientBufferRoot` with aliasing enabled. A null result
declines this placement before any alias factory call. Retry the ordinary
descriptor pool and keep every successor independent. Determine a
successor's path from its physical predecessor. The compiled handoff alone
does not prove placement. Accepted roots and aliases have distinct native
handles, a shared backing owner and independent resource-state trackers.
An incompatible request or native failure in an accepted alias factory is
terminal. Direct creation with aliasing explicitly enabled requires a
placeable root. Use the optional root admission calls for pressure fallback.
Vulkan uses alias-enabled VMA allocations and alias image flags.

In non-Shipping builds, set `DURIN_METAL_HEAPS` before Metal initialization
to qualify one of the following paths. Unset and unrecognized settings
preserve independent allocation. Both experimental modes share a 32 MiB
device budget across automatic and placement pages, including idle capacity.

| Mode | Private allocation and admission |
| --- | --- |
| `pool` | Automatic pages for requests through 4 MiB. Metal chooses disjoint ranges. Query native size and alignment and check the largest aligned free block before trying an existing page. Oversized and refused requests use dedicated allocations. |
| `placement` | Also permit RDG alias chains on the direct queue when the graph explicitly enables transient aliasing. Distinct handles in a chain occupy one aligned interval on a tracked heap. Reject multisample textures and CPU-visible buffers. Optional buffer roots below 16 KiB stay in the ordinary pool. Explicit required creation still honors placement. |

Use a 64 KiB automatic page for small requests, 1 MiB for intermediate
requests and the native size above 1 MiB. Placement pages start at
256 KiB or the native size when larger. Each page keeps weak references
to live ranges in offset order. First fit uses the native alignment and
recovers adjacent holes and padding together. A copied block associated
with each native resource retains the range until Metal releases the last
handle, including handles retained independently of an RHI wrapper.
[GPU completion](RHICommandExecution.md#recorded-gpu-submissions) retires
the submission's references. The range becomes reusable only after deferred
wrapper destruction and release of all independent native handles. Only
the pool edits page lists. The final release needs no pool lock.

Reclaim entirely empty pages of either type before refusing growth under
budget pressure. Otherwise drop a page when two consecutive scans find
it empty with no intervening allocation. Check placement range owners
at the end of each frame. Query Metal for automatic page occupancy every
30 frames. Never move a live interval or wait for the GPU to free space.

Metal keeps uniform versions, push constants, upload staging and readbacks
in shared buffers. Buffers with initial data, dynamic, mapped, shared and
reserved requests stay outside private heaps. Existing live native handles
protect automatic ranges. Metal retains placement owners through recorded
handoffs and GPU completion. Hazard tracking is explicit on both heap and
resources. Encoders close before handoff and the tracked heap orders
accesses across occupants on the same direct queue. Never issue
`makeAliasable` to recycle a live resource. See the
[graph retirement rules](../Pipeline/RenderGraphExecution.md#transition-and-execution-contract).

`AliasingBarrier` retains the before/after resources and records a memory barrier
outside render passes. Null `Before` acquires previously ordered pooled backing;
otherwise the resources must be distinct. Queue waits must already prove that
all previous users precede acquisition. The barrier does not transfer native
resource ownership or establish queue ordering itself. Queue waits, ownership
acquires, memory barriers and initial discard/layout transitions together order
the new resource before its first recorded use; resource layouts are not inherited
from another alias. Replay storage and alias owners keep all
native handles and the shared allocation alive through GPU completion; only the
root frees memory, after all aliases retire.

## Uniform and Storage Buffers

`FRHIUniformBuffer` derives directly from `FRHIResource`, independently of
`FRHIBuffer`. It owns an immutable constant-size layout and a lifetime usage
hint. Vulkan and Metal create the initial native allocation on the calling
thread for layouts with constants. Constant sizes must be multiples of 16.
Resource-only layouts retain their table without a constant allocation.
The creator list may be discarded before another list consumes the resource.
Ordered update replay replaces the current allocation, preserving any versions
already captured by bindings.

In validation builds each shader keeps uniform descriptor minima by set and
binding while RHI validation is enabled. SetShaderParameters checks each
updated array element before forwarding the batch. A logical uniform or raw
buffer supplies the explicit range or the remaining bytes at its offset.
A view supplies its own size and base offset. Dynamic offsets move that range
without enlarging it. Each range must fit its backing and cover the required
constant bytes. A zero descriptor minimum adds no size constraint. A larger pool
allocation cannot make an undersized binding valid.

Structured and byte-address shader data use ordinary `FRHIBuffer` resources
created through `RHICreateBuffer` with
`FRHIBufferCreateDesc`. Usage flags gate view creation. A single allocation
can have read-only and writable views. State and queue ownership cover the
entire current buffer generation. Each view retains its own byte bounds.

`WriteBuffer` copies a patch into command-owned storage, or retains an immutable
owned payload without copying its bytes, and applies it during ordered replay.
`FRHIBufferUploadData::TakeSegments` takes ordered vectors of trivially
copyable elements. Empty segments contribute no bytes. The logical write
must be nonempty and fit its destination. CPU accounting charges retained
element capacities once per shared payload. A backend uses `GetSize()` for
the complete range and `CopyTo` to fill one mapped destination or staging
allocation in order. The command retains the sources through replay.
An optional nonthrowing callback fills one output interval per nonempty
segment during replay. It receives a typed input span and a write-only
byte span sized for one output element per input. Its destination may be
unaligned and expires on return. Encoders
must be deterministic and independent of graph or thread state. Capacity
accounting uses the retained input type. Range validation uses the output
type. Generated bytes have no contiguous CPU view.
`GetData()` requires contiguous storage.
The written range is left in `TransferWrite`; callers record an explicit
transition to the next use, or let RDG derive it. Writing does not restore a
canonical access state. Untouched GPU bytes are preserved; upload bytes live
through replay or cancellation. No full CPU shadow or replacement allocation
is maintained. Canceled commands release their payload without writing.
Initial data in a native creation descriptor uses the native initialization
path; callers cannot rely on discarding an initialization command list while
retaining its initialized contents.

Ordinary buffer bindings retain the buffer and select a byte range. Updating that
resource does not preserve earlier bound contents: visibility follows ordered
GPU writes, transitions, and submission dependencies. Callers requiring both
old and new contents create distinct buffers and retain them through GPU
completion. Native buffers participate in copies, transitions, queue transfers,
vertex/index binding, and RDG external imports according to their descriptors
and the applicable access contracts.

`LockBuffer(WriteOnly)` retains the ordinary patch semantics. A
`WriteOnlyDiscard` lock replaces contents and leaves bytes outside its range
undefined. Vulkan dynamic vertex, index, structured, byte-address and
formatted buffers can opt into mapped versions with `CPUWriteDiscard`.
Source, destination copy and indirect usage can accompany these bindings.
Unsupported combinations and exhausted pools use command-owned staging.
Neither path waits for GPU completion at lock. Unlock records the commit.
Replay leaves the written range in `TransferWrite`. Callers transition
explicitly.

A rename keeps the logical buffer and shader views alive and switches the
active allocation in command order. Vulkan refreshes current vertex and
index bindings and walks the buffer's linked SRVs and UAVs. Structured
and raw views store the current native buffer, handle ID, absolute offset
and range. Typed views rebuild their native texel handle and receive a
fresh view ID. The shader view retains the parent. The reverse links are
non-owning. Registration and rename execute in serial command order.
Deferred resource deletion unlinks initialized views on the RHI executor
or during drained shutdown. Fixed allocations need no reverse links.
Copies and indirect arguments include the page base.
Earlier commands retain the previous native allocation through completion.
Mapped versions cannot
be reacquired while CPU locks, recorded commands, active versions or bindings
retain them, or while any GPU use is awaiting retirement. Failed/device-lost
GPU uses never authorize normal reuse.

Vulkan mapped versions are logical slices of shared device pages. Each
slice covers the full logical capacity. Binds, copies and synchronization
add its physical offset. An ordinary patch uses a staged GPU copy into
the selected slice so prior draws can finish reading the old bytes.
See the
[dynamic discard memory contract](VulkanMemoryAndGPUCompletion.md#dynamic-vertex-and-index-discard-writes).

`UpdateUniformBuffer` still copies complete replacement bytes and resource
references into the command list. Uniform binding captures the current
immutable physical allocation during replay; subsequent updates do not rewrite
existing bindings. Record another parameter update to select the new
uniform allocation.

`FRHIUniformBufferLayout::Resources` describes typed resource-table members.
`GetResourceTable` exposes the logical Uniform's counted current references.
Updates publish current table values on the recording thread while copying an
independent ordered replay payload. A shader parameter with a `ResourceIndex`
identifies a member of its logical Uniform; canonicalization resolves that member
before recording the ordinary RHI parameter command. Direct resources use
`INDEX_NONE_U32`. The index describes layout membership, not binding identity.

Metal keeps the typed table on the logical Uniform. Recorded bindings
retain the selected resources and transfer those references to replay.
Replacing the table or rebinding only constants leaves those bindings
intact. Metal allocation versions own their constant bytes and any
untyped sidecars, which have no member index. They do not pin a second
copy of the typed table.

Material texture members name a texture or a stable texture reference.
Recording resolves the current target once and retains it. Changing the
target never rewrites previously recorded commands. A reset selects the
device black 2D texture regardless of the previous allocation.
Material defaults are selected during publication, outside this table.
Typed Uniform members can reference other Uniforms, such as Scene Collections;
updates reject ownership cycles by checking the actual resource references, without
maintaining a dependency registry. Untyped legacy sidecar references cannot contain
Uniforms. These are actual Uniform resource owners, not prepared binding packets.

`FRHIUniformBufferRange` represents a typed uniform resource or a native buffer
range. `CreateUniformBufferRange` supplies counted ownership across preparation
and recording lists. Native buffer bindings carry the backing buffer, byte offset
and size. A logical uniform selects its physical allocation during bind replay.

Vulkan uniform allocation ownership follows
[the memory contract](VulkanMemoryAndGPUCompletion.md#logical-uniform-allocations).

RDG sources, native buffer upload payloads, recorded uniform updates, and packed
texture command arrays allocate CPU storage on demand. Diagnostics track live
and peak owned bytes, aligned uniform backing ranges, and retained page
capacity. Copying a span owns its exact bytes; taking a vector tracks its
capacity. Shared graph and command owners count one source allocation until its
last owner releases it. Ordinary buffers retain no permanent CPU upload copy.

`CreateUniformBuffer` returns a counted resource; `UpdateUniformBuffer`,
and `WriteBuffer` return void. Invalid ranges, resource types,
or cyclic Uniform resource ownership violate enforced preconditions. Native creation
uses the [required-success contract](RHICommandExecution.md#required-success-resource-creation).
Native allocation failures are terminal at creation and during update replay. Queue diagnostics count the owned upload bytes through replay
and capture retirement.

## Binding and Attachment Ownership

Recording retains each bound buffer, texture, sampler or explicit view through
replay. Ordinary buffer descriptors use the backing buffer and byte range.
When Vulkan selects a dynamic uniform descriptor, it applies the offset at
bind time and excludes it from descriptor identity. An ordinary texture uses its default shader view. An explicit texture
view selects its own mip, layer and aspect range. The selected range must be in
the access state required by the shader binding.

## Render Pass Attachments

A bare render-pass attachment selects mip zero and layer zero.
`ResolveRenderPassAttachments` validates active targets, selected mip
extents, sample counts, aspect ranges and overlaps before native encoding.
RHI validation and both backends consume the same selections. The direct
pass fields are `ColorRenderTargetRanges`, `ColorResolveTargetRanges` and
`DepthStencilRange`. [RDG attachment bindings](../Pipeline/RenderGraph.md#runtime-attachment-boundaries)
carry the same selections. The graph tracks the resolve write and selected
stencil plane independently before assembling the native pass.
Vulkan caches native attachment views on each texture and retires them
with it. Metal sets
the encoder level and slice directly. Vulkan selects the acquired
swapchain image's attachment view on replay and matches framebuffers by their
native attachments.

`IsGraphicsPipelineCompatibleWithPass` checks the active formats, sample
count, resolve slots and read-only depth access. Load, clear and store
actions belong to the pass. For a Metal color slot with a resolve target,
`Store` keeps the multisample source as well as resolving it. `DontCare`
resolves and discards the source. The destination selects one single-sample
mip and layer. A packed depth/stencil attachment supports independent load and store
actions. A depth-only range requires inactive stencil actions. Metal
preserves the unselected plane. Sample each plane through a separate
view. Binding a pipeline reapplies fill mode, clip mode, winding, culling,
stencil reference and the depth bias baseline.

## Portable Copy Contract

The public copy matrix consists of:

- `CopyBuffer` with `FRHIBufferCopyRegion`;
- `CopyBufferToTexture` and `CopyTextureToBuffer` with
  `FRHIBufferTextureCopyRegion`;
- `CopyTexture` with `FRHITextureCopyRegion`.

Regions name exact offsets, extents, aspects, mips, and layers. Buffer/texture
regions also publish row length and image height when storage is not tightly
packed. Both fields count texels. Zero selects the copied extent and rounds
a partial last block up. Explicit lengths must cover the copied extent and
be multiples of the format block dimension. The byte offset must be a
multiple of the bytes per block.

`GetBufferTextureCopyFootprint` returns byte pitches and the full padded
size. Row pitch counts blocks across the row. Image pitch multiplies that
by the number of block rows. Size includes every array layer or volume
slice, including its trailing padding. Validation and Vulkan range tracking
use that size. Metal blits use both pitches and advance by image pitch per
array layer. Vulkan passes the original texel counts to the driver.

CPU update source strides are byte counts. The upload packer skips source
padding and uses the same pixel format block layout as tight readback.
Alignment for a texture view backed by a linear buffer applies separately
from blit row pitch. A transfer layout never grants format or usage support.

Validation runs for the complete batch before a command is retained or a
backend call is made. It rejects null resources, missing source/destination
usage, empty or overflowing ranges, out-of-bounds offsets and subresources,
invalid compressed-block edges, incompatible format/sample/aspect pairs,
source/destination aliasing, and overlapping destination regions. An empty
batch is a no-op. Copies are rejected inside a render pass.

Regular and immediate command lists own copied region arrays and retain both
resources. Inline and threaded replay therefore observe the same ordering,
payload, and lifetime. Copy replay never infers a transition: every exact
source range must already be `TransferRead`, and every exact destination range
must already be `TransferWrite`, under the common transition authority.

With RHI validation enabled, FValidationContext checks the complete batch
before emitting one source and one destination use per region. A buffer
use retains the backing selected at encoding. Buffer/texture uses include
the padded footprint. Texture uses select only the named aspect, mip and
layers. Access failures identify the side and zero-based region index.
The decorator records these assertions alongside transitions for both
serial and independent contexts. [Ordered submission](RHICommandExecution.md#queue-dependency-validation)
checks each use against its captured generation. Cancelling unpublished
work drops its assertions without changing access.

Vulkan staging uploads and readbacks enter through the same wrapper.
Physical queue ownership, retention and native encoding remain backend
responsibilities independent of optional access validation. Disabling
validation preserves command admission and backend legality checks.

## Vulkan Lowering and Convenience Paths

Vulkan checks physical copy constraints and
maps portable regions directly to `vk::BufferCopy`, `vk::BufferImageCopy`, or
`vk::ImageCopy`. Rejection cannot mutate tracker state. The four context copy
methods are the only backend-private native copy-recording authority.

Static device-local buffer writes, `RHIUpdateTexture`, and
`RHIReadTexture2D` use bounded persistently mapped upload/readback arena ranges,
selected transitions, and the same public copy semantics. Buffer writes leave
the written bytes in `TransferWrite`. Standalone texture updates use the
published access to enter transfer write for the whole texture, including
unused mips. Only copied texels become defined. Subsequent rectangles
order writes on the affected subresource. ImGui transitions once to the
consumer after the batch. Packed graph uploads use the graph prologue
and leave publication to the epilogue. Upload and readback APIs take no
source access argument.

`FRHICommandListBase::UpdateTexture2D/3D` accepts raw source bytes for
single-sample textures. `FRHITextureUploadData::Pack2D/Pack3D` validates
regions, compressed block alignment, row and depth pitches, source bounds
and packed size before copying the requested bytes. RDG packs at declaration
and calls `UpdateTexture` with the immutable payload and physical destination.
Recording checks that pairing and retains the payload through replay.

Both paths call `RHIUpdateTexture(FRHITexture&, const FRHITextureUploadData&)`.
The validation context checks the destination and exact subresource access.
Metal and Vulkan copy the contiguous bytes to owned staging before returning.
The normalized region supplies destination offsets and extent, with depth one
for 2D and layer zero for volumes. Metal uses the packed row and slice pitches.
Vulkan respects the device's staging alignment and records the copy through
the decorated context. Complete mip/face initialization and ImGui dirty-region
batches transition to the consumer state after the complete batch.

Each Metal queue owns separate upload and readback pools. Both allocate
through the shared buffer allocator, which accounts for each transfer class
and handles native allocation failure. Each buffer write or texture update
reserves an exclusive upload buffer in its submission. The blit copies the requested
bytes from offset zero. Requests up to 4 KiB use a whole 4 KiB block.
Larger transfers allocate exactly the requested length and bypass reuse.
A miss allocates outside the pool lock without waiting for the GPU.
Only successful completion returns blocks to the submission queue's pool.
At most 16 idle blocks (64 KiB of logical capacity) survive between
submissions. Placement, readback admission and replaceable uniform
allocations have separate lifetimes.

Vulkan readback records the copy and host transition, then calls
`RHISubmitCommands()` through the producing context and its validation
decorator. Hit proxy output already has transfer-read access. Thumbnail
capture publishes graphics shader read in the graph epilogue. Readback
uses the published state at ordered replay and restores it after copying.
The temporary readback barriers do not publish intermediate access.
Synchronous texture readback waits the range's own GPU
completion point. When other requests hold all regular pages, the synchronous
copy uses a temporary page retired after completion. Asynchronous requests
retain bounded admission and publish bytes during completion polling after
invalidating mapped memory. These paths do not introduce a
whole-device idle wait or a second layout tracker. Arena ownership, bounds, and
reuse are defined by [Vulkan memory and GPU completion](VulkanMemoryAndGPUCompletion.md).

RDG uses the same `WriteBuffer` owned source and staging path, leaving the
written destination range in `TransferWrite`. RDG supplies the
next transition from its declared use. Mapped destinations transition from
`HostWrite`; device-local destinations copy from a retired staging range.

Legacy static-buffer uploads, shader-resource or storage texture uploads, and
CPU-readback textures receive compatibility copy usage during Vulkan creation.
New callers should still declare `SourceCopy` and `DestinationCopy` explicitly
when transfer is part of their public resource contract.

### Asynchronous GPU Buffer Readback

`FRHIGPUBufferReadback` is a reusable EnqueueCopy/IsReady/Lock/Unlock facade;
it may be stack-owned. Commands/backends retain shared internal storage, not the
facade. One object supports one in-flight copy: reuse requires native completion
or explicit abandonment before execution. Concurrent results use separate objects,
without revision tokens or replacing an active publication. Backend staging remains
independently reusable. Texture readback preserves TakePixels and polling APIs;
PollTextureReadbacks forwards to PollReadbacks. Completion/failure publication is
backend-only; public facades never expose Complete/Fail or internal storage.

EnqueueCopy records without waiting, outside raster passes into a GPU recording.
The source requires SourceCopy usage and TransferRead access, which is preserved.
Zero NumBytes selects the remainder from Offset. Ranges must be nonempty, in bounds
and four-byte aligned; invalid/unsupported copies publish Failed. IsReady and polling
are nonblocking; GetState reports publication status. Cancel discards publication,
while IsInFlight stays true until the backend retires or abandons the operation.
Cancellation alone never authorizes reuse; ResetReady also requires no in-flight copy.

Lock borrows ready bytes; Unlock releases the borrow without consuming the result,
so it may be locked again until the next copy/reset/cancel. After completion, a new
copy may be recorded while the old result is locked: old borrowed bytes survive
until their Unlock, which never clears the new result. Host-memory invalidation
precedes publication. Destroying a facade cancels observation while recorded/native
owners retain storage and GPU leases. Abandoned commands cancel and retire their
unsubmitted copy. Buffer reads expose only Lock/Unlock; the base facade has no
public consuming read. Texture-only TakePixels transfers the ready byte storage
once; pending, canceled, failed or already-consumed reads leave the output unchanged.
IsReady reports copy completion and remains true after successful consumption;
GetDataSize becomes zero. A subsequent enqueue starts a new result.

### Asynchronous Texture Snapshots

`AddReadbackTexturePass` declares a rooted RDG copy from a single-sample
uncompressed `SourceCopy` color texture. `EnqueueTextureSnapshot` copies the requested
mip-zero rectangle while the source is in `TransferRead`. A private texture
owns those pixels after the graph reuses its storage. The completion callback
receives packed bytes or an empty buffer on failure or abandonment. It can
run on the backend thread. Dispatch expensive work to a task.

Vulkan shares its ordinary texture/buffer queue and arena, bounded to eight
pending requests and 64 MiB per context. Only immutable snapshots may wait
for admission. Up to 64 can queue per context, retaining their GPU textures.
A single snapshot over 64 MiB can use an exclusive dedicated range up to
512 MiB. Frame and submission polling retires copies and admits queued work.
An offscreen loop can explicitly record `PollReadbacks`. Ordinary reads
preserve their position in the command stream and reject excess work.

Metal uses the same texture layout and blit encoding for blocking reads
and asynchronous requests. Adjacent copies, uploads and queued reads within a
recording share the [blit encoder](RHICommandExecution.md#recorded-gpu-submissions).
Each read retains a staging lease until completion or cancellation. The
lease borrows its pool. The recording context, sealed batch or completion
handler keeps the queue alive until the lease returns. A blocking read
returns its lease before leaving the context.
Outside a recording, a texture upload or asynchronous read submits pending
work before committing its standalone copy. A blocking read requires a
closed recording and waits for its own copy.

Only buffer requests consume Metal's admission budget of eight requests
and 64 MiB in flight. Charge the actual leased capacity and refuse excess
work without waiting. Texture copies remain admissible at either limit.

Both kinds return idle shared staging to one cache capped at eight buffers
and 16 MiB total. Texture copies take exact sizes. Buffer copies may also
take a larger previous buffer allocation within the remaining budget.
This keeps a large texture allocation from inflating a small buffer charge.
The lease copies only the requested bytes. Blocking and asynchronous reads
discard failed submitted copies. An unsubmitted canceled copy can return
its staging. Native allocation and uncached release run outside the pool
lock. Cancellation returns staging outside the submission lock.

## Boundaries and Follow-ups

Render-pass MSAA resolve remains owned by the render-pass contract. Standalone
resolve, scaled blit, queue-family transfer, asynchronous transfer scheduling,
and multi-queue ownership are outside this contract. Descriptor arrays consume
the counted views defined here. Completion-token-owned transfer arenas replace
per-operation temporary allocation without changing public copy semantics.

## Related Documentation

- [RHI resource transitions](RHIResourceTransitions.md)
- [RHI command execution](RHICommandExecution.md)
- [Shader parameters](../Shaders/ShaderParameters.md)
- [RHI capabilities and Vulkan startup](RHICapabilitiesAndVulkanStartup.md)
- [RHI and Vulkan backend evolution roadmap](../../../Roadmaps/Archive/2026-08/RHIAndVulkanEvolution.md)
- [Vulkan memory and GPU completion](VulkanMemoryAndGPUCompletion.md)

## Related Code

- `Engine/Source/Runtime/RHI/Public/RHIResources.h`
- `Engine/Source/Runtime/RHI/Public/RHICommandList.h`
- `Engine/Source/Runtime/RHI/Public/RHIContext.h`
- `Engine/Source/Runtime/RHI/Private/RHIResources.cpp`
- `Engine/Source/Runtime/RHI/Private/RHICommandList.cpp`
- `Engine/Source/Runtime/RenderCore/Private/Shader/Shader.cpp`
- `Engine/Source/Runtime/VulkanRHI/Private/VulkanView.cpp`
- `Engine/Source/Runtime/VulkanRHI/Private/VulkanContext.cpp`
- `Engine/Source/Runtime/VulkanRHI/Private/VulkanPendingState.cpp`
- `Engine/Source/Runtime/VulkanRHI/Private/VulkanFramebuffer.cpp`
- `Engine/Source/Runtime/VulkanRHI/Private/VulkanBuffer.cpp`
- `Engine/Source/Runtime/VulkanRHI/Private/VulkanTexture.cpp`

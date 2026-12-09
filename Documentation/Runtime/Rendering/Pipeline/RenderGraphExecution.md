# Render Graph Execution

Summary: Define how one declared render graph becomes an ordered, bounded submission plan.

Modules: RenderCore, RHI

Last reviewed: 2026-12-09

## Compilation and Ordering

Pass setup collects distinct resource indices, direct-access permissions, texture
and buffer views, and graph uniform buffers with their static-slot defaults.
Compile uses the resource indices of retained passes to compute lifetimes and
plan aliasing. Recorders borrow the same declaration lists for view preparation
and access checks. A view grants access to its declared range and leaves direct
parent access subject to a separate declaration.

The layout defines field order for setup and explicit capture. Dependency
analysis and barrier planning traverse the same merged texture, buffer and
token states in first-use order within each category.
Readback checks enumerate buffer
parameters only. Raster attachment indices address the immutable layout.
Export requests retain the final
access and publication slot until compile constructs the terminal pass.

An authored pass stores its inline callback and any copied name in one graph
arena allocation. Its resource arrays use the graph allocator and reserve by
parameter category before validation. Several fields can refer to one state,
and unbound fields leave capacity unused. The export node reserves its arrays
separately at compile time from the number of requested textures and buffers.

Pass setup keeps a uniform texture range inline. On the first distinct
range it expands the inline access into pass-local cells. A texture-relative
index maps overlapping fields to the same cell. All buffer fields for a
resource contribute to one access mask, including indirect arguments.
Dependency and transition traversal visit each buffer once per pass.
Compatible unmanaged reads can share access without pairwise overlap checks. Debug and
Release check overlaps for writes, managed transitions and incompatible texture
layouts.

After retention and lifetime collection, `RDG.BuildExecutionPlan` runs three
synchronous stages in order. `RDG.PrepareBarriers` collects transitions, assigns
submission batches, and builds raster intervals, barriers, and queue handoffs.
`RDG.PrepareResourceSchedule` uses those batch boundaries and final barriers to
plan allocations, aliasing, and resource acquisition and release.
`RDG.PrepareRecording` computes the CPU recording prerequisites and wave boundaries.
During execution, `RDG.PreparePassResources` measures acquisition of pass backings
and preparation of declared views and uniform buffers on the render thread.

The executable sequence is the declaration sequence filtered by retention.
`AddPassDependency(Producer, Consumer)` is legal only while Building and requires
valid handles from this builder with `Producer.Index < Consumer.Index`. It may
be called after both passes are declared. Retaining the consumer retains its
producer; duplicate edges are idempotent. Invalid/foreign handles, self edges,
and backward edges trigger a fatal check in the dependency declaration, including for unreachable passes.

Migrate `AddDependency(Consumer, Producer)` to
`AddPassDependency(Producer, Consumer)`; the old API is removed. A formerly
backward declaration must move the producer before the consumer, with resource
versions and callback capture lifetimes reviewed. Explicit edges cannot repair
a resource read declared before its producer.

Each tracked texture subresource or whole buffer carries a produced-value version.
Value edges connect a producer to readers and read/write consumers; explicit edges also participate
in reachability. A separate minimal execution frontier preserves required RAW,
WAR, and WAW order without making overwritten values reachable. A discard
write starts a new version. Buffer writes conservatively retain the previous
producer for partial updates, including disjoint and partial discard writes.
A single full-buffer discard declaration can sever that value dependency,
while preserving required execution ordering for retained passes.

Per subresource the compiler tracks one value producer and the newest reader on
each logical queue. A read takes a value edge from the producer and becomes that
queue's newest reader. A write takes the producer edge — value when contents
survive the write, execution when they are discarded — and a write-after-read
edge only from the *other* queue's newest reader: readers on the write's own
queue already precede it through the submission sequence, so an individual WAR
edge per reader would add edges without adding order. This matches the reference
render graph, which keeps one reader per pipeline and consults it only across
pipelines.

Same-pass buffer declarations combine
compatible access masks for tracking and advance each written cell once per pass. Every generated dependency
also points forward;
compilation performs no reordering. A same-range overwrite chain therefore
produces linear rather than all-pairs dependencies.

Compilation checks resource producers and graph-wide limits before recording.

Logical tokens express compatibility-only ordering edges without transitions
or backend state. Declare GPU-produced data with texture or buffer ranges. When a callback needs a CPU result from another recording task, use `AddPassDependency(Producer, Consumer)` and keep the captured result alive through recording.

Pass culling is opt-in. Each pass declaring a write or read-write to an imported
texture or buffer is a root, even when a later pass overwrites the same range.
Reading an import alone does not retain the reader. Writes to graph-created
resources follow the existing value dependencies, including terminal extraction.
Side effects outside declared resources, such as readback or timestamps, use explicit roots. Compilation retains each root and its complete reverse
Value/Explicit predecessor closure; Execution edges do not propagate retention.
Other passes are reported as unreachable. Declaration validation for the active
build precedes culling. Dependency and barrier traversal reuse resolved states
without lowering fields again. Predecessor slices use contiguous pass indices
and prefix offsets, built once from finalized edges, including any
Execution-to-retaining upgrades. Each pass is marked before enqueueing and
expanded at most once. Ordering costs O(P); retention indexing and traversal
cost O(P + E) after edge generation. With culling disabled all passes are retained
and predecessor lists are not allocated. These bounds do not describe the entire
compiler, range analysis, transitions, or capture generation.

Every resource reports its first/last retained scheduled pass. A resource used
only by unreachable passes reports a culled lifetime. These logical intervals
alone do not authorize physical aliasing; the
[transient backing policy](RenderGraph.md#transient-backing-aliasing)
additionally proves submission reachability.

Compatible reads of the same resource may appear in multiple fields of one pass.
Buffer tracking combines their access masks into one resource state while keeping
each declared byte range and parameter path for capability checks and diagnostics.
Texture reads may overlap when their combined access has one representable layout.
Debug and Release diagnose conflicting managed transitions, overlapping writes and incompatible states;
range, use/access and external-import validation precede this compatibility rule.
The rule is local to a pass and does not erase another pass's dependencies.

## Transition and Execution Contract

Each graph resource owns the first index and count of its tracking cells.
`FRDGTextureSubresourceLayout` stores mips contiguously within each array
slice and plane. The local index is
`MipIndex + NumMips * (ArraySlice + NumArraySlices * PlaneSlice)`.
Durin's RHI already includes cube faces in the array size. `GetSubresource`
returns the logical coordinates and `GetSubresourceRange` converts the plane
back to an RHI aspect. Dependency and access histories use the resource's
first index plus the local index.

Barrier planning visits layers within each mip so adjacent layers can be
compacted first, followed by adjacent mips. The same order applies to mixed
ranges, explicit capture and final transitions. A partial selection uses
its own mip count for compact pass slots and the texture's full mip count
for resource indices.

The tracking layout borrows graph resources and assigns one cell per buffer
or token and one per texture subresource. Compilation checks the subresource
budget before allocating graph-wide histories. Only mixed texture accesses
need pass-local cell arrays during declaration.

After culling, the forward scheduling loop merges accesses while collecting
resource lifetimes. Each tracking cell can share a read mask across passes
on the same queue, including passes separated by unrelated work. Texture
shader reads share one layout.
Buffers can combine shader, uniform, vertex, index and indirect reads. Writes,
discards, managed transitions, export requests, queue changes and unsupported
access combinations end the chain for that cell.

The first retained use initializes the graph resource's active merge state.
A single-cell resource holds one pointer inline. Multi-cell textures use a graph-owned
array indexed relative to the texture. Tokens and culled resources need no merge storage.

Each pass resource stores one inline `FMergeState` or a compact array in
selection order. Mixed ranges visit each resolved cell once, even when
several fields overlap. Compatible readers point directly to the first
reader's state. Its access mask accumulates the union for barrier planning.
The first reader transitions to that union when needed. The next write or
final transition uses the union as its source. Dependency analysis and
captured field accesses retain the original declarations. Capture replays
the same merged states as the executable barrier planner.

Each compiled pass owns the buffer and texture transition batches that precede
its callback. Textures track each aspect, mip and array layer. Every buffer
uses one tracking cell. A full discard producer
sets `bDiscardContents` and preserves the prior compiled access, including
after a `DontCare` store. Content validity and value reachability are separate
from execution dependencies and access state. Only a logical resource's first
use carries the compatibility `Discard` wildcard so the backend can recover
the physical allocation's prior accesses on pool reuse. Final transition batches restore each used imported
or explicitly finalized texture subresource or buffer used by retained passes.
Unused texture subresources receive no final transition. Partial buffer discards
preserve surrounding contents. Buffer barriers and queue handoffs cover the
entire allocation, including indirect arguments. A buffer can still be a
storage shader output across its full extent and an
indirect command input for just one record. The two pass declarations retain
their own byte ranges, access masks and diagnostic identities.

Transitions are coalesced where they are generated. One use of a mip/layer range
publishes one entry per contiguous run with identical access, discard intent,
source queue and producer submissions: consecutive layers merge first, then
whole-mip ranges. A published entry therefore keeps its handoff index for the
lifetime of the plan. Compatible raster-pass merging is the only later
adjustment, and it only drops the attachment barriers of the absorbed boundary.

`FRDGBuilder::Execute` records each pre-pass batch, invokes the pass
callback with a pass-scoped resource view, and then records final batches.
`QueueBufferUpload` copies a byte span; `QueueBufferUploadOwned` moves a byte
buffer. Each creates a Copy recording pass with an exact `TransferWrite` byte
use and an RHI `WriteBuffer` command. The destination must declare
`DestinationCopy`. Upload sources allocate on demand and share observational
CPU byte accounting with pending uniform data and native upload commands.
There is no per-upload, per-builder, or global fixed CPU payload quota.
The upload call checks ranges and copy usage.
`CreateStructuredBuffer` and `CreateStructuredBufferOwned` create a buffer
with structured, shader-resource, and copy-destination usage, then queue its
complete initial contents through the same path. Their byte size must be a
nonzero multiple of the element stride.
After culling and scheduling, consecutive buffer upload helpers on the same logical
queue form one execution-plan submission and owned RHI command list, with
at most 64 uploads and a 16 MiB grouping threshold. An upload larger than
that threshold occupies its own list. Pass handles, exact
uses, dependencies, and barriers between overlapping writes remain distinct.
Batching stops at other callbacks, queue changes, and either limit. It reduces RHI
command-list batches without merging destination ranges or GPU copy commands.
The graph and recorded RHI command share one immutable source allocation.
Recording does not require another source copy.
Graph destruction or cancellation releases its ownership; bytes remain charged
until the final graph or command owner releases them.
`QueueTextureUpload` supports 2D mip/array-slice updates (including cube faces)
and 3D volume updates with explicit source row/depth pitches. It validates and
packs only the requested CPU region at declaration into immutable
`FRHITextureUploadData`. The recording command retains this same allocation;
recording does not copy or repack the bytes. The destination must declare
`DestinationCopy`; invalid handles, regions, pitches, or incomplete source data
trigger a fatal check when the upload is queued. The pass declares only the affected mip and
array slice in `TransferWrite`. A complete overwrite declares a discard write;
a partial update declares preserving read/write access, requires existing
contents, and retains its preceding producer even when culling is enabled.
Subsequent graph uses supply the next transition without an intermediate
canonical graphics state. Texture uploads use ordinary Copy recording passes;
the buffer-specific upload grouping above does not apply to them. Their packed
bytes share the existing upload byte accounting from declaration until the final
graph or command owner releases them.
An `AddPass` callback can take the command list alone or also receive the frozen typed parameters.
To use parameters from a command-list-only callback, capture a const pointer to the submitted allocation by value.
An `FRHICommandList&` callback receives an owned list. An immediate-only callback records on the immediate list. Resource references resolve through `GetRHI()` in the current pass recording scope. Its callback must close every render pass,
diagnostic region and timing query; the recorder seals the list after the callback returns successfully. The list owns captured command resources after
builder destruction. An exception during recording is fatal.
Each owned-list callback must support concurrent CPU recording. It may read frozen parameters and resources, but cannot mutate renderer caches, global telemetry
or graph metadata, launch child tasks, or depend on RHI/owner-thread progress.
Eligible consecutive callbacks form waves of at most eight. Within a wave, logical tokens and explicit dependencies become task prerequisites on the consuming recorder. Earlier waves have finished recording when the next wave starts.
GPU texture/buffer hazards preserve replay order without serializing recording.
Deduplicated edges retain CPU authority even when another GPU cause upgrades
retention. Immediate callbacks and buffer upload batches also cut waves. Single-pass waves and unavailable
schedulers run inline. The render thread prepares and launches each wave before
assembling its pass commands. `RDG.DispatchRecordingWave` covers resource
preparation and task launch. Workers can record while the render thread emits
batch commands and pass barriers. RDG registers each recording task with the RHI
executor in compiled pass order. Dispatch can admit a wave before its first list
finishes, and the executor can translate a ready prefix while later workers record.
At the wave boundary, `RDG.WaitForRecordingWave` measures the wait for its
recorders. The render thread then publishes draw counts and releases last-use
resources in compiled order before the next wave, immediate callback, or extraction.
Queued command payloads retain their owners independently of
the graph and release them when replay storage retires.
With a threaded RHI executor and physical queue capabilities, recording dispatches
the first complete execution batch immediately, then coalesces up to eight
complete batches per CPU dispatch and dispatches the remainder at graph end.
An `AddDispatchHint(Pass)` declaration closes the batch after a retained pass
and requests dispatch at the next safe boundary. The hint follows normal pass
culling and FIFO queue admission.
Dispatch occurs after the batch GPU submission, transitions, and ownership
releases close. An open outer timing/diagnostic scope or buffer lock defers it
to a later safe boundary. Whole-view GPU timing therefore delays dispatch until
the renderer closes that query after graph recording. `RDG.DispatchRecordedBatches` reports each dispatch boundary.
This hands commands to the RHI thread without forcing native GPU submission or
waiting for replay completion. Intra-frame dispatch consumes zero frame slots. Inline and context-free recording retain their deferred behavior.

Immediate-only `AddPass` callbacks remain supported. Barriers,
queue ownership and submission assembly remain on the immediate timeline; an
owned recording callback cannot use immediate allocation, readback or flush APIs.
Assembly follows `QueueCommandList` admission rules: the immediate list must not
be inside a render pass, diagnostic region or timing query when the owned list
is inserted. Migrating a caller with surrounding scopes requires moving those
scopes to a supported recording boundary first.
All builds reject foreign, incorrectly typed and unavailable handles. Debug and
Release also check pass membership when resolving a handle. Graphics, compute, and copy passes
accept only their corresponding graphics/attachment, compute, and transfer
access families.

After successful private compilation, the execution allocator receives immutable `FRDGAllocationRequest`
records containing resource ID, kind, exact description, retained lifetime,
observation tag, and explicit `bExtracted` ownership intent. For independent
queue execution, each `Acquire` receives the same `FRDGAllocationRetirement`
alongside its compiled request. A pool entry can be reused once the terminal
queue join completes successfully. Single-queue execution passes an empty retirement pointer.
Allocators detach extracted allocations from reusable storage before returning; counted references then own the exported resource, with no implicit
return to the pool when those references expire. Renderer may promote an
existing compatible pool entry into an export.
The compiled plan lists resource IDs to acquire and release at each pass. A merged
raster group acquires its members’ backing at group entry and returns it after the
native render pass ends. Aliasing barriers follow the original first-use pass. An alias
predecessor stays live through its successor's first use. Resources needed by final
barriers return after the epilogue, and extracted resources return after publication.
Ordinary allocations are borrowed across their recorded uses; preserving their
contents across executions requires extraction, not merely a strong reference.

Pool reuse on the immediate RHI timeline relies on ordered command recording
and backend transitions. Across independent timelines, reuse requires explicit
GPU completion or synchronization. Neither an `Execute` return nor extraction
publication proves GPU completion; external consumers must order their GPU uses
and RHI retains responsibility for native resource retirement.

Renderer opts into independent queues by retaining this proof with each pool
entry. Reuse and ordinary pressure eviction require the graph's explicit
terminal join sync point to be `Complete`; the join depends on both queue tails.
Unpublished, pending, canceled, failed, or device-lost sync points never authorize
reuse. Selection for eviction is captured before compaction so concurrent GPU
progress cannot remove an entry absent from eviction accounting. This is a
conservative whole-graph completion requirement, not graph-local aliasing.
Pool pressure evicts reusable idle entries before creating missing backing and warns
if retained usage exceeds the target. Each acquisition validates the backing before
the consuming work. A later allocation failure terminates execution even if earlier
passes have recorded. Culled resources have no allocation events.

Render-pass bodies that already own validated attachment initial/final layouts
use the managed-attachment declaration. The graph records the attachment
intent and exit access, emits an entry handoff for prior accesses even when
the attachment is cleared or discarded, and continues state tracking from the
render pass's declared final access. The render pass still owns its internal
attachment transitions.

Compilation and explicit capture share the traversal code for range-state advancement
and transition events, including final boundaries. `FRDGTransitionCapture::Kind`
distinguishes `RHIBarrier` events from `PassManaged` events owned by the pass body.
Only actual RHI barriers enter executable batches and transition budgets; a
same-state read does not gain an artificial entry barrier in Capture. Managed
exit events retain the declared entry/result pair even when the accesses match.
Only graphs that called `BeginCapture()` collect detailed range uses and events
during compilation. The capture traversal reuses the compiler's tracking layout.
The layout is read-only to both phases. Dependency producer/reader state is
local to dependency analysis; barrier traversal starts with fresh access state.
Version counters belong only to explicit capture. Texture uses are reported per
subresource; buffer uses retain declared byte ranges with resource-wide versions.

## Execution Plan and Queue Policy

Conditional raster passes occupy independent native render passes. Their predicate runs on the immediate recorder with declared graph values available. Skipping the native body still processes the scheduled resource releases and submission dependencies.

`GetExecutionPlan()` exposes immutable logical submission records. Each
bounded group contains at most eight consecutive ordinary passes on one logical
queue. The first ordinary batch stays single-pass for prompt RHI replay, except
when consecutive graph-owned raster passes share its batching opportunity. Upload
helpers retain their separate byte/count-bounded grouping and
never mix with ordinary passes. A cross-queue producer ends its ordinary batch;
a consumer with an external queue dependency or ownership acquire starts one.
This preserves fork/join frontiers instead of moving waits earlier or signals
later across independent work. Pass callbacks stay distinct and ordered inside the batch; compatible raster
boundaries and their redundant attachment barriers may merge as described above. An epilogue batch follows
when the graph has work. Empty graphs create no synthetic batch.
Batch pass intervals index the compact scheduled pass array, not declaration
indices; culling therefore cannot leave a dangling submission reference.
`SetPassAsyncComputeEligible` marks only compute passes owned by the builder;
invalid or foreign handles produce declaration errors. During graph construction,
`FRDGBuilder::Configure` replaces the pass culling, async compute, transient aliasing,
and budget settings together. The three switches default to false and the budget
defaults to `FRDGBudget{}`. When `bEnableAsyncCompute` is enabled,
eligible retained passes receive the logical async-compute role. Other passes
retain the graphics role. Eligibility, policy and physical hardware availability
are separate inputs.
The scene renderer exposes this policy through the per-view
`FSceneViewRenderOptions::bEnableAsyncCompute` opt-in, which defaults to false.
The production contact-shadow compute and GBuffer GPU-culling passes are eligible
workloads; fragment contact shadows and other production passes remain on graphics.
When the allocator or backend cannot provide independent compute, enabling the
option preserves the graph and maps both roles to graphics.
Dependencies preserve compiler causes, add FIFO edges within each logical
queue and join both terminal prefixes at the epilogue. Independent branches on
different logical queues receive no artificial consecutive-pass edge.
The compiler derives each batch’s sorted, unique predecessor list from these edges.
Alias reachability and submission waits share that list. Queue-transfer and split
barrier candidates are grouped by producer batch, with initial graphics releases
in their own list. Execution selects candidates using the physical queue mapping
and split-barrier capability.
Resource handoffs identify exact transition indices in their
consumer prologue or epilogue without retaining a physical resource pointer.
`ConsumerPass` identifies the compiled pass owning a prologue transition even
when several passes share the consumer submission; epilogue transitions do not
use this field. Submission endpoints are remapped after grouping. Dependencies
within a batch remain ordered by pass barriers and do not create self edges.
Each handoff also records the submission containing the latest prior use of
that tracked range on each logical queue, omitting the consumer submission
itself after grouping. Queue FIFO makes each recorded use cover earlier uses on the
same queue; it never replaces a use on another queue. Cross-queue producers add
execution dependencies to the handoff consumer. Initial transitions have no
graph producer. Texture ranges use exact aspect/mip/layer cells; buffers retain
the compiler's conservative whole-resource tracking. Captures retain
these producer endpoints separately from runtime completion sync points.
Range ownership starts on the logical graphics queue. A queue change emits a
handoff even for equal read access, and records the source queue independently
of its producer endpoints. The epilogue returns ranges last used on async
compute to graphics, preserving the current access when no final access was
requested for a transient resource. Disabling async policy removes these
queue-only transitions. Logical ownership changes are conservatively ordered;
they do not claim concurrent cross-queue sharing of one range.

Recording resolves barriers against live physical resources. The executor traverses the batch intervals and emits RHI GPU submission scopes with owning
wait sync points. Physical async lowering requires enabled graph policy, an
independent queue capability, and either no allocation requests or an allocator
whose `SupportsAsyncCompute()` explicitly accepts multi-queue reuse. Other
graphs map both roles to graphics. The allocator default is false.
The producer submission prepares its cross-queue transfer objects. These owning objects replace their ordinary barrier entries and are
recorded at the source producer's tail and consumer's prologue. A separate
graphics preamble releases initially graphics-owned ranges with no graph
producer; only affected consumers wait its sync point. Transfer creation failure is fatal at the handoff.
The current single-queue Vulkan mapping coalesces same-queue batches into
native payloads and satisfies their dependencies through FIFO execution and
resource barriers, without a CPU wait between passes. The native test accessor
exposes runtime submission signals in batch order; these are separate from the
immutable plan and do not certify graph success or extraction publication.
`FRDGCapture::ExecutionPlan` owns the stable
batch identities, queue roles, dependency causes and handoff locations. No
native completion values or physical queue-family indices enter this data.

## Related Contracts

- [Render graph authoring](RenderGraph.md) owns declarations, parameters and the failure channels.
- [Render graph diagnostics](RenderGraphDiagnostics.md) owns error domains, capture contents, budgets and timing.

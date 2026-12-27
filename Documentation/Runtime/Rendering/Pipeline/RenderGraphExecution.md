# Render Graph Execution

Summary: Define how one declared render graph becomes an ordered, bounded submission plan.

Modules: RenderCore, RHI

Last reviewed: 2026-12-27

## Compilation and Ordering

Pass setup collects distinct resource indices, direct-access permissions, texture
and buffer views, and graph uniform buffers with their static-slot defaults.
Dependency analysis, retention, compatible read merging and lifetime collection
use logical resource identities. Before barrier emission, compilation joins
`Resources` setup tasks and runs buffer finalizers once in declaration order.
Count multiplication, view interpretation and transfer bounds are checked
on the individual operations before allocation, including those later culled.
Finalizers never rescan pass declarations. Only retained uses participate in
allocation and alias planning. Recorders borrow the declaration lists for view preparation
and access checks. A view grants access to its declared range and leaves direct
parent access subject to a separate declaration.

The layout defines field order for setup and explicit capture. Dependency
analysis and barrier planning traverse the same merged texture and buffer
states in first-use order within each category.
Readback resolves the native buffer through its merged transfer-read state
and checks the command interval against capacity. Raster passes use the
render target slots directly.
Export requests retain the final
access and publication slot until compile constructs the terminal pass.

An authored pass stores its inline callback and any copied name in one graph
arena allocation. Its resource arrays use the graph allocator and reserve by
parameter category before validation. Several fields can refer to one state,
and unbound fields leave capacity unused. The export node reserves its arrays
separately at compile time from the number of requested textures and buffers.

Pass setup keeps a uniform texture range inline. On the first distinct
range it expands the inline access into pass-local subresource entries. The
texture subresource index maps to a compact pass slot shared by overlapping fields. All buffer fields for a
resource contribute to one access mask, including indirect arguments.
Dependency and transition traversal visit each buffer once per pass.
Compatible unmanaged reads can share access without pairwise overlap checks. Debug and
Release check overlaps for writes, managed transitions and incompatible texture
layouts.

After retention and lifetime collection, `RDG.BuildExecutionPlan` finalizes
deferred buffers, builds allocation requests, resolves the physical queue
policy and merges compatible reads. Three synchronous stages follow.
`RDG.PrepareBarriers` collects transitions, assigns
submission batches, and builds raster intervals, barriers, and queue handoffs.
`RDG.PrepareResourceSchedule` uses those batch boundaries and final barriers to
plan aliasing, acquisition and release for the same allocation requests.
`RDG.PrepareRecording` groups eligible passes into parallel pass sets.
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

Each pass stores its unique producers. Culling walks every producer of a retained
consumer, including earlier writers whose values are later discarded and readers
that must finish on another queue before a write. Diagnostics show the first
resource that established each inferred dependency. Explicit pass dependencies
take precedence when the same pair also shares resources.

Each subresource holds one `FRDGProducerState` per logical pipeline. It records
that pipeline's last writer and the newest reader since the last write on either
pipeline. Only the most recent writer across pipelines supplies the current
value, and only if it stored its result. Imported contents can be readable
without a writer in the graph. A read depends on the producer and becomes that
queue's newest reader. A write depends on the producer even when it discards
previous contents. It also takes a write-after-read
edge only from the *other* queue's newest reader: readers on the write's own
queue already precede it through the submission sequence, so an individual WAR
edge per reader would add edges without adding order. This matches the reference
render graph, which keeps one reader per pipeline and consults it only across
pipelines.

Same-pass buffer declarations combine
compatible access masks for tracking and advance each written subresource once per pass. Every generated dependency
also points forward;
compilation performs no reordering. A same-range overwrite chain therefore
produces linear rather than all-pairs dependencies.

Compilation checks resource producers and graph-wide limits before recording.

Declare GPU-produced data with texture subresources or whole buffers. Prepare CPU inputs before recording callbacks that consume them.

Pass culling is opt-in. Each pass declaring a write or read-write to an imported
texture or buffer is a root, even when a later pass overwrites the same range.
Reading an import alone does not retain the reader. Extraction retains producers of graph-created resources.
Side effects outside declared resources, such as readback or timestamps, use explicit roots.
Compilation marks roots and walks their pass-local producer lists in O(P + E).
Each pass enters the worklist at most once. Unreachable passes are culled.
With culling disabled all passes are retained. Declaration validation precedes
culling. Dependency and barrier traversal reuse resolved states.
These bounds do not describe the entire
compiler, range analysis, transitions, or capture generation.

Every resource reports its first/last retained scheduled pass. A resource used
only by unreachable passes reports a culled lifetime. These logical intervals
alone do not authorize physical aliasing; the
[transient backing policy](RenderGraph.md#transient-backing-aliasing)
additionally proves submission reachability.

Compatible reads of the same resource may appear in multiple fields of one pass.
Buffer tracking combines their access masks into one resource state.
Capture reports each field path and the range selected by its view or transfer.
Direct buffer fields cover the entire resource.
Texture reads may overlap when their combined access has one representable layout.
Debug and Release diagnose conflicting managed transitions, overlapping writes and incompatible states;
range, use/access and external-import validation precede this compatibility rule.
The rule is local to a pass and does not erase another pass's dependencies.

## Transition and Execution Contract

The graph buffer owns one inline tracking state. The graph texture holds a single subresource inline or indexes a graph-arena array when it has multiple subresources.
`FRDGTextureSubresourceLayout` stores mips contiguously within each array
slice and plane. The local index is
`MipIndex + NumMips * (ArraySlice + NumArraySlices * PlaneSlice)`.
Durin's RHI already includes cube faces in the array size. `GetSubresource`
returns the logical coordinates and `GetSubresourceRange` converts the plane
back to an RHI aspect. Dependency and barrier histories use this local index directly.

Barrier planning visits layers within each mip so adjacent layers can be
compacted first, followed by adjacent mips. The same order applies to mixed
ranges, explicit capture and final transitions. A partial selection uses
its own mip count for compact pass slots and the texture's full mip count
for resource indices.

Compilation checks the total subresource budget before allocating any texture
histories. Each local state holds per-pipeline access histories during
dependency analysis. Barrier traversal then reuses that storage for access,
queue ownership and the most recent user on each queue.

After culling, the forward scheduling loop collects resource lifetimes
by identity. The merge traversal visits retained passes in compiled order
once the physical queue policy is known. Each pass resource stores one
`FMergeState` or a compact array in selection order. Mixed ranges visit each
resolved subresource once, even when several fields overlap.

On one queue, compatible reads of a range share the first reader's state.
Texture shader reads share a layout. Buffers can combine shader, uniform,
vertex, index and indirect reads. A retained reader on another queue can
link these runs into a shared interval if the complete union is a supported
graphics and compute shader pair or buffer uniform pair. Each extension
rechecks that union. The interval records first and last compiled uses on
each queue. Writes, managed transitions, discard and export end the interval.
An incompatible run stays exclusive between shared intervals. A texture
discard exit rejects the preceding interval and preserves the local runs.

Planning consumes each accepted interval once. The entry transitions to the
union and the exit transitions from it. A change in pipeline mask alone
requires a transition. Captured fields and dependency analysis retain
declared accesses. The capture also records the final executable barriers.

Each compiled pass owns the buffer and texture transition batches that precede
its callback. Textures track each aspect, mip and array layer. Every buffer
uses one inline tracking state. RDG interprets a buffer parameter with
`bDiscard` as a write that consumes no previous value from its binding.
Full and partial writes retain the prior producer and use the same
whole-buffer synchronization. Only texture transitions carry discard
intent. A tracked texture import preserves contents on its first
transition. Discard preserves the prior compiled access, including
after a `DontCare` store. Content validity and value reachability are separate
from execution dependencies and access state. Only a logical resource's first
use carries the compatibility `Discard` wildcard so the backend can recover
the physical allocation's prior accesses on pool reuse. Final transition batches restore each used imported
or explicitly finalized texture subresource or buffer used by retained passes.
Unused texture subresources receive no final transition. Partial buffer discards
preserve surrounding contents. Buffer barriers and queue handoffs cover the
entire allocation, including indirect arguments. A buffer can still be a
storage shader output across its full extent and an
indirect command input for just one record. The command supplies the record
offset. Both declarations use the whole buffer for synchronization.

Transitions are coalesced where they are generated. One use of a mip/layer range
publishes one entry per contiguous run with identical access, discard intent,
source queue and producer submissions: consecutive layers merge first, then
whole-mip ranges. A published entry therefore keeps its handoff index for the
lifetime of the plan. Compatible raster-pass merging is the only later
adjustment, and it only drops the attachment barriers of the absorbed boundary.

`FRDGBuilder::Execute` records each pre-pass batch, invokes the pass
callback with a pass-scoped resource view, and then records final batches.
`QueueBufferUpload` copies a byte span. `QueueBufferUploadOwned` moves a byte
buffer. `QueueBufferUploadPayload` resolves an immutable RHI payload after
resource setup. It accepts disjoint CPU allocations in logical byte order
and retains their ownership across graph retirement. For generated
segments the resolver transfers source storage and declares the encoded
size. The backend invokes the stateless encoder at replay with its mapping
in scope. No graph pointer or mapped address crosses the recording boundary.
Each creates a Copy pass with whole-buffer `TransferWrite` access and
an RHI `WriteBuffer` command with an exact byte count. The destination must declare
`DestinationCopy`. Upload sources allocate on demand and share observational
CPU byte accounting with pending uniform data and native upload commands.
There is no per-upload, per-builder, or global fixed CPU payload quota.
Copy usage is checked at declaration. A deferred owned upload takes its bytes
once after setup. A partial upload resolves its destination interval against
the independent parent capacity. A complete structured upload derives the
capacity from the divisible payload. Both use the same transfer pass and
resolved byte count for submission batching. Empty payloads are invalid.
`CreateStructuredBuffer` and `CreateStructuredBufferOwned` create a buffer
with structured, shader-resource, and copy-destination usage, then queue its
complete initial contents through the same path. Their byte size must be a
nonzero multiple of the element stride.
After culling and scheduling, consecutive buffer upload helpers on the same logical
queue form one execution-plan submission and owned RHI command list, with
at most 64 uploads and a 16 MiB grouping threshold. An upload larger than
that threshold occupies its own list. Pass handles, transfer intervals,
dependencies and barriers between writes remain distinct.
Batching stops at other callbacks, queue changes, either limit, a producer
release or a new dependency on a later compute prefix. Consecutive uploads
can share the dependency already required by the first upload. This reduces RHI
command-list batches without merging destination ranges or GPU copy commands.
Each upload records its compiled pool returns and alias discards on the
upload list immediately after its copy. A later upload in the same batch
can then borrow the returned object in command order.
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
An `FRHICommandList&` callback borrows the pass list. An immediate-only
callback records on the immediate list. Resource references resolve through
`GetRHI()` in the current pass recording scope. The callback closes every
render pass, diagnostic region and timing query. The recorder leaves the
scope before calling `FinishRecording()` as its last list access. The list
owns captured resources after builder destruction. Recording failure is fatal.
Each owned-list callback must support concurrent CPU recording. It may read frozen parameters and resources, but cannot mutate renderer caches, global telemetry
or graph metadata, launch child tasks, or depend on RHI/owner-thread progress.

One parallel pass set records one command list in scheduled order.
`FRDGRasterPassOptions::Workload` estimates the draw count for CPU recording.
Zero keeps the callback independent. Prepared fullscreen draws contribute
one each. Consecutive eligible raster passes may share a list up to a
combined workload of four. A larger pass keeps its own list. Each pass
still opens and closes its own native render pass and binds its own state.
A submission boundary (including a dispatch hint) or the start of an
alias lifetime cuts the set. An ordered pool successor also starts a new
set and stops lookahead until execution reaches its acquisition pass.
Compute and copy callbacks keep separate lists.

The execution thread prepares resources for adjacent owned lists before
launching their writers. The scheduler worker count bounds lookahead.
Completed readers free capacity individually. When all slots are occupied
the producer records the next list itself. Immediate callbacks and uploads
stop lookahead and can run while earlier independent writers are pending.
Without a scheduler recording stays synchronous. The parent always queues
lists in scheduled order. RHI consumes each writer's dispatch prerequisite.

The compiled release events return logical pool slots in pass order. Native
references remain in graph storage while any recording callback can access
them. The allocator can reuse a slot according to the compiled queue order
and retirement fences. Returning it does not invalidate the original pass's
CPU access. An async owned raster pass gets its own list and completion
boundary. Owned writers and child recording scopes read the same stable
graph state. The [delete task](RenderGraph.md#dispatched-raster-recording)
owns that state after the builder goes away. Renderer observations that
borrow view data must finish before the view is released.

`SetDrawCounter` associates subsequent declarations with an optional
`FRHIDrawCounter` until replaced or cleared. Only retained callbacks contribute.
An explicit counter can force a synchronous draw-count observation at the
callback boundary, including for complete raster passes.
The counter must remain alive until recording completes. The caller can read
the aggregate after waiting for any async passes that contribute to it.
Immediate counters may request synchronous draw totals and reduce overlap.

Queued command payloads own their CPU inputs independently of the graph until
batch translation. [GPU resource leases](../RHI/RHICommandExecution.md#ownership-through-replay)
keep native dependencies alive through payload retirement.
With a threaded RHI executor and physical queue capabilities, recording dispatches
the first complete execution batch immediately, then coalesces up to eight
complete batches per CPU dispatch and dispatches the remainder at graph end.
An `AddDispatchHint(Pass)` declaration closes the batch after a retained pass
and requests dispatch at the next safe boundary. The hint follows normal pass
culling and FIFO queue admission.
Dispatch occurs after the batch GPU submission, transitions, and ownership
releases close. An open outer GPU timing query or buffer lock defers it
to a later safe boundary. Whole-view GPU timing therefore delays dispatch until
the renderer closes that query after graph recording. `RDG.DispatchRecordedBatches` reports each dispatch boundary.
This hands commands to the RHI thread without forcing native GPU submission or
waiting for replay completion. Intra-frame dispatch consumes zero frame slots. Inline and context-free recording retain their deferred behavior.

Immediate-only `AddPass` callbacks remain supported. Barriers,
queue ownership and submission assembly remain on the immediate timeline; an
owned recording callback cannot use immediate allocation, readback or flush APIs.
Close any immediate render pass and GPU timing query before inserting an
owned list. Diagnostic regions may span insertion and CPU dispatch.
Enclosed ordinary lists stay serial and the region retains its nesting.
All builds reject foreign, incorrectly typed and unavailable handles. Debug and
Release also check pass membership when resolving a handle. Graphics, compute, and copy passes
accept only their corresponding graphics/attachment, compute, and transfer
access families.

After successful private compilation, the execution allocator receives immutable `FRDGAllocationRequest`
records containing resource ID, kind, exact description, retained lifetime,
observation tag, and explicit `bExtracted` ownership intent. For independent
queue execution, each `Acquire` receives the same `FRDGAllocationRetirement`
alongside its compiled request. A pool entry can be reused once the terminal
queue join completes successfully. On a single native queue, an alias
chain root receives the graph's final submission proof. The pool protects
that entry from reborrowing and eviction until completion. If no reusable
root exists and an earlier graph still owns a returned matching root,
Renderer falls back to the ordinary descriptor pool for the chain. This
bounds growth across frames without waiting. A serial proof marked
`IsAliasOnly()` is discarded on fallback. Independent queues retain their
join even when placement is refused. Admitted successors use the same
entry and the compiled ordering proof within this graph. Other
serial requests and fixtures without physical queues receive no proof.

When ordinary reuse takes over a candidate texture chain, its first
acquisition removes idle placement roots matching the first descriptor
only if their serial retirement proof has completed successfully. Unpublished,
failed, canceled, actively borrowed and independent-queue roots stay protected
from this cleanup. The RHI still owns deferred native destruction.

Allocators detach extracted allocations from reusable storage before returning; counted references then own the exported resource, with no implicit
return to the pool when those references expire. Renderer may promote an
existing compatible pool entry into an export.
The compiled plan lists resource IDs to acquire and release at each pass. A merged
raster group acquires its members’ backing at group entry and returns it after the
native render pass ends. A resource released by the graphics preamble
must be acquired before that release. Other acquisitions follow the pass
resource events. A physical alias predecessor stays live through the
handoff to its successor. RDG records the last owner's discard before
returning its allocation. For ordinary renderer pool entries with stable
backing, validation records [acquire, return and export](../RHI/RHIResourceTransitions.md#transient-ownership-and-reuse)
in command order. Renamable buffers follow their selected write backing. Resources needed by final
barriers return after the epilogue. Extraction takes counted references before
returning allocator borrows and publishes destinations after all releases succeed.

[Dispatched raster children](RenderGraph.md#dispatched-raster-recording)
and owned lists can outlive the last logical use of a resource. `Release`
ends the logical pool borrow. RDG keeps the backing, view caches and barrier
masks stable until recording finishes. Unwind drains the readers, discards
unpublished observations and returns outstanding borrows. Each allocation
is marked returned before calling the allocator, including when release throws.
Ordinary allocations are borrowed across their recorded uses; preserving their
contents across executions requires extraction, not merely a strong reference.

Ordinary pool reuse on the immediate RHI timeline relies on ordered command recording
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

The graph emits an attachment entry barrier for prior accesses even when
the attachment is cleared or discarded. Color and depth attachment declarations
have no separate result access. The next use or graph epilogue transitions
from attachment access to the required consumer state.

Compilation traverses resource states once to plan barriers. Explicit snapshots
read final executable transitions from the compiled pass and epilogue batches.
Managed texture callbacks report explicit transitions through their entry
and result access. Queue handoffs identify the consumer and transition index.

## Execution Plan and Queue Policy

Conditional raster passes occupy independent native render passes. Their predicate runs on the immediate recorder with declared graph values available. Skipping the native body still processes the scheduled resource releases and submission dependencies.

`GetExecutionPlan()` exposes immutable logical submission records. Each
bounded group contains at most eight consecutive ordinary passes on one logical
queue. The first ordinary batch stays single-pass for prompt RHI replay, except
when consecutive graph-owned raster passes share its batching opportunity. Upload
helpers retain their separate byte/count-bounded grouping and
never mix with ordinary passes. After culling, each retained pass stores its
latest producer on the opposite logical queue and its live cross-queue consumers
in declaration order. The first live consumer waits on its latest producer.
Queue FIFO covers earlier producers and carries the wait to later consumers.
Ordinary batches end at the signal and begin at the wait. Ownership handoffs
keep their exact pass locations, including within a group of uploads.
This preserves fork/join frontiers instead of moving waits earlier or signals
later across independent work. Pass callbacks stay distinct and ordered inside the batch; compatible raster
boundaries and their redundant attachment barriers may merge as described above. An epilogue batch follows
when the graph has work. Empty graphs create no synthetic batch.
Batch pass intervals index the compact scheduled pass array, not declaration
indices; culling therefore cannot leave a dangling submission reference.
`SetPassAsyncComputeEligible` marks only compute passes owned by the builder;
invalid or foreign handles produce declaration errors. During graph construction,
`FRDGBuilder::Configure` replaces the pass culling, async compute, transient aliasing,
CPU timing and budget settings together. All four switches default to false. The budget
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
The compiler retains a sorted, unique `Predecessors` list for alias
reachability. A producer's outgoing `Transitions` contain one
`FRDGExecutionEdge` per remote consumer. A resource signal and wait at
that pair satisfy the edge. Other required pairs carry execution-only
transitions. Queue order alone uses FIFO.

`ResourceTransitions` owns the resource batches. Each records the Begin
and End submissions per logical queue and indexes exact ranges in
`Handoffs`. Each submission and the graphics `Preamble` schedule batch
indices at prologue End, epilogue Begin or epilogue End. A local fork End
follows its Begin in the same epilogue. All releases of a join precede
its End. Recording shares one RHI object per enabled batch. Captured
events expose both pipeline masks and the batch index when present.

For two independent FIFO queues, an empty edge from producer P to
consumer C needs no separate fence if a retained transition in the same
direction signals at P or later and waits at C or earlier. The producer
FIFO includes P in that signal. The consumer FIFO puts the wait before C.
The compiler scans producer batches backwards, tracking the earliest
consumer per direction. `CoveredBy` identifies the retained pair directly.
A later producer can cover an earlier one only when its wait is already
early enough. This never moves a wait ahead of unrelated commands.

The proof leaves dependencies, predecessors and retirement boundaries
intact. Resource edges can supply coverage but always execute their own
release and acquire. Execution ignores coverage when policy collapses the
queues so that local barriers survive. Graphics preamble releases also
remain explicit.

Resource handoffs identify exact transition indices in their
consumer prologue or epilogue without retaining a physical resource pointer.
`ConsumerPass` identifies the compiled pass owning a prologue transition even
when several passes share the consumer submission. The pass count denotes
the graph epilogue. Submission endpoints are remapped after grouping. Dependencies
within a batch remain ordered by pass barriers and do not create self edges.
Each handoff also records the submission containing the latest prior use of
that tracked range on each logical queue, omitting the consumer submission
itself after grouping. Queue FIFO makes each recorded use cover earlier uses on the
same queue. A fork signals at the preceding owner and waits at the first
remote reader. A join begins at the last reader on each queue and ends
before the next exclusive use. The remote signal and wait determine the
execution edge. Declaration order alone adds no edge between readers.
Explicit dependencies and dependencies through other resources still apply.

Ownership starts on graphics. A first-use fork begins in the graphics
preamble. An exclusive range last used on compute returns to graphics
at the epilogue. A terminal shared range joins to graphics before publication,
extraction or pool return, even when no final access was requested.
A preamble user cannot be an alias successor. A terminal join prevents
reuse earlier in the graph. Captures retain the logical batch endpoints
separately from runtime completion sync points.

Compilation resolves physical execution once before barrier planning.
Physical async execution requires graph opt-in, explicit submissions,
distinct independent queues, execution and resource transition support,
and either no allocation requests or an allocator that explicitly supports
async compute. Opting in guarantees queue handoffs for all supplied buffer
backings, including uniforms and aliases. A retained async pass using an
imported buffer that rejects handoffs forces graphics execution. If any
requirement fails, both logical roles use graphics.
External resources and culled transients do not require allocator support.
A missing device selects implicit graphics without a physical queue ID.

Independent queues can still require exclusive ownership transfers.
Only queues satisfying the [RHI shared-read requirements](../RHI/RHIResourceTransitions.md#split-transition-contract)
qualify for shared reads. Other queue changes end the read chain.
Recording and pass diagnostics use the same compiled queue mapping. Compile-only tests supply capabilities and
allocator support explicitly and default to implicit graphics.

Before recording workers start, RDG decides which ranges to omit from
ordinary barriers. Local splits require event support and a single
producer. Other local ranges stay in the original consumer barrier. Pure
execution edges can resolve to local execution barriers even when allocator
policy disables an available compute queue.

Recording resolves ranges against live producer backings and creates one
[FRHITransition](../RHI/RHIResourceTransitions.md#split-transition-contract)
per selected resource batch or uncovered execution edge. Producers record
Begin after their work and before closing the submission. Remote consumers
record End before their prologues. This includes releases in the graphics
preamble and acquisitions in the graph epilogue. A rejected
transition stops execution. RDG submission scopes select physical queues
and return completion signals. Only the transitions order the queues.

The epilogue follows the graphics tail in FIFO order. Its incoming
`QueueJoin` from the last compute batch shares that batch's return handoff
when present. Without returning resources, an earlier graphics wait
covering the last compute batch satisfies the join. Otherwise the epilogue
records its own execution edge. The epilogue signal covers both tails
for graph completion and allocation retirement. Unrelated earlier graphics
batches do not wait for this join.
When Vulkan uses a single queue, it coalesces same-queue batches into
native payloads and satisfies their dependencies through FIFO execution and
resource barriers, without a CPU wait between passes. The native test accessor
exposes runtime submission signals in batch order; these are separate from the
immutable plan and do not certify graph success or extraction publication.
`FRDGCapture::ExecutionPlan` owns the stable
batch identities, queue roles, dependency causes and handoff locations.
`ERDGSubmissionDependencyCause` distinguishes cross-pipeline dependencies,
queue order, queue joins and resource handoffs. No
native completion values or physical queue-family indices enter this data.

To verify reader independence, check reachability between the reader
submissions through `Predecessors` in both declaration orders. A shared
mask alone cannot rule out a wait caused by another range or an explicit
dependency. `FVulkanSharedReadTests` pairs that check with native queue
signals, readback of both shader results and the partial overwrite, and
an allocation identity check across a terminal join. This establishes
correctness and permitted concurrency. Measuring GPU overlap requires a
separate timing run.

## Related Contracts

- [Render graph authoring](RenderGraph.md) owns declarations, parameters and the failure channels.
- [Render graph diagnostics](RenderGraphDiagnostics.md) owns error domains, capture contents, budgets and timing.

# Render Graph Execution

Summary: Define how one declared render graph becomes an ordered, bounded submission plan.

Modules: RenderCore, RHI

Last reviewed: 2026-12-02

## Compilation and Ordering

Declaration validation collects the per-pass resource grouping once. Compatible
unmanaged read aliases accumulate access without pairwise range comparisons;
compilation and diagnostics reuse the collected buffer indices. Original fields
and exact ranges remain authoritative for capabilities, initialization and
conflict diagnostics. Writes, managed transitions and incompatible texture
layouts retain exact overlap checks. Presence of the collected grouping is the
sole validation state, including for empty passes; manual declarations invalidate it.

The executable sequence is the declaration sequence filtered by retention.
`AddPassDependency(Producer, Consumer)` is legal only while Building and requires
valid handles from this builder with `Producer.Index < Consumer.Index`. It may
be called after both passes are declared. Retaining the consumer retains its
producer; duplicate edges are idempotent. Invalid/foreign handles, self edges,
and backward edges produce deterministic compile errors even on unreachable
passes. Compilation failure consumes the builder and publishes no partial result.

Migrate `AddDependency(Consumer, Producer)` to
`AddPassDependency(Producer, Consumer)`; the old API is removed. A formerly
backward declaration must move the producer before the consumer, with resource
versions and callback capture lifetimes reviewed. Explicit edges cannot repair
a resource read declared before its producer.

Each texture subresource and whole buffer carries a produced-value version.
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
access masks and advance the resource version once. Every generated dependency
also points forward;
compilation performs no reordering. A same-range overwrite chain therefore
produces linear rather than all-pairs dependencies.

Compilation fails as one complete result for invalid or foreign handles,
unnamed or duplicate identities, missing producers, illegal access/use pairs,
incompatible overlapping declarations within a pass, invalid normalized ranges or usage,
pass-domain/access mismatch, and invalid dependency direction. No pass callback
runs and no transition records when compilation fails.

Logical tokens express compatibility-only ordering edges without transitions
or backend state. Graph-owned typed values use those same value versions,
producer/consumer edges, execution frontiers, culling closure, and logical
lifetimes for non-RHI outcomes.

Pass culling is opt-in and root-driven. Present, offscreen output, temporal
publication, readback, capture, timestamps, and other external effects mark an
explicit root reason. Compilation retains each root and its complete reverse
Value/Explicit predecessor closure; Execution edges do not propagate retention.
Other passes are reported as unreachable. Full declaration validation precedes
culling. Resource-use indexing stores one contiguous use-pointer array and a prefix-offset
table, preserving declaration order within each resource. Explicit inspection
reuses the same index builder. Predecessor slices use contiguous pass indices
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
Managed transitions, overlapping writes and incompatible states remain rejected;
range, use/access and external-import validation precede this compatibility rule.
The rule is local to a pass and does not erase another pass's dependencies.

## Transition and Execution Contract

Each compiled pass owns the buffer and texture transition batches that precede
its callback. State is tracked per texture subresource and whole buffer. A
discard producer
sets `bDiscardContents` and preserves the prior compiled access, including
after a `DontCare` store. Content validity and value reachability are separate
from execution dependencies and access state. Only a logical resource's first
use carries the compatibility `Discard` wildcard so the backend can recover
the physical allocation's prior accesses on pool reuse. Final transition batches restore each used imported
or explicitly finalized texture subresource or buffer used by retained passes.
Unused texture subresources receive no final transition. Partial buffer discards
never discard the whole resource; buffer barriers cover the complete allocation.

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
Invalid ranges or missing copy usage fail compilation before any upload
command is recorded.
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
fail compilation before recording. The pass declares only the affected mip and
array slice in `TransferWrite`. A complete overwrite declares a discard write;
a partial update declares preserving read/write access, requires existing
contents, and retains its preceding producer even when culling is enabled.
Subsequent graph uses supply the next transition without an intermediate
canonical graphics state. Texture uploads use ordinary Copy recording passes;
the buffer-specific upload grouping above does not apply to them. Their packed
bytes share the existing upload byte accounting from declaration until the final
graph or command owner releases them.
`AddRecordingPass` instead receives a regular owned `FRHICommandList` and the
same frozen typed parameters/resolver. Its callback must close every render pass,
diagnostic region and timing query; the graph seals and queues the list only after
the callback returns successfully. The list owns captured command resources after
builder destruction. An exception destroys that callback's unpublished list and
leaves the graph failed. This does not roll back previously queued passes.
These callbacks default to serial recording. `ERDGRecordingPolicy::Parallel`
declares an independent CPU callback: it may read frozen parameters/resources and
access declared typed values, but cannot mutate renderer caches, global telemetry
or graph metadata, launch child tasks, or depend on RHI/owner-thread progress.
Eligible consecutive callbacks form waves of at most eight. CPU prerequisites
(typed values, logical tokens and explicit edges) cut a wave before their consumer;
GPU texture/buffer hazards preserve replay order without serializing recording.
Deduplicated edges retain CPU authority even when another GPU cause upgrades
retention. Serial callbacks also cut waves. Single-pass waves and unavailable
schedulers run inline. Worker results are joined and queued individually in pass
order, so a ready prefix can dispatch while later callbacks are still recording.
Failure or cancellation discards the unpublished suffix and drains every launched
task; previously queued passes remain, including the prefix of the current wave.
Task-handle storage is reserved before dispatch so allocation failure cannot
orphan work borrowing the graph. A failed graph remains consumed: later callbacks
and extraction publication do not run, and another `Execute` cannot replay its
accepted prefix. Queued command payloads retain their owners independently of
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
A later recording failure does not undo an already dispatched prefix.

Immediate-only `AddPass` callbacks remain supported. Barriers,
queue ownership and submission assembly remain on the immediate timeline; an
owned recording callback cannot use immediate allocation, readback or flush APIs.
Assembly follows `QueueCommandList` admission rules: the immediate list must not
be inside a render pass, diagnostic region or timing query when the owned list
is inserted. Migrating a caller with surrounding scopes requires moving those
scopes to a supported recording boundary first.
Lookup of a foreign, undeclared, incorrectly typed, or unavailable handle is
an unrecoverable authoring-contract failure. Graphics, compute, and copy passes
accept only their corresponding graphics/attachment, compute, and transfer
access families.

After successful private compilation, the execution allocator receives immutable `FRDGAllocationRequest`
records containing resource ID, kind, exact description, retained lifetime,
observation tag, and explicit `bExtracted` ownership intent. For independent
queue execution, execution-local copies additionally carry a shared
`FRDGAllocationRetirement` proof; compiled logical requests remain free of runtime sync points.
Allocators detach extracted allocations from reusable storage before returning
success; counted references then own the exported resource, with no implicit
return to the pool when those references expire. Renderer may promote an
existing compatible pool entry into an export. A later recording failure still
leaves that allocation detached and does not publish the extraction destination.
Ordinary allocations are borrowed for one ordered execution; preserving their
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
If retained entries cannot be evicted within the pool's structural budget,
allocation fails before creating new resources. It neither exceeds the budget
nor recycles outstanding GPU uses; later attempts can succeed after completion
or explicit pool invalidation.

Allocation is atomic: returning false, omitting one resource, or
publishing an incompatible description records nothing, publishes no
extraction destination, and invokes no pass. Culled logical resources never
enter the batch. Tests and production use this same counted-reference allocator
contract; no raw-pointer backing publication path remains.

Render-pass bodies that already own validated attachment initial/final layouts
use the managed-attachment declaration. The graph records the attachment
intent and exit access, emits an entry handoff for prior accesses even when
the attachment is cleared or discarded, and continues state tracking from the
render pass's declared final access. The render pass still owns its internal
attachment transitions.

Compilation and lazy diagnostics share one traversal for range-state advancement
and transition events, including final boundaries. `FRDGTransitionCapture::Kind`
distinguishes `RHIBarrier` events from `PassManaged` events owned by the pass body.
Only actual RHI barriers enter executable batches and transition budgets; a
same-state read does not gain an artificial entry barrier in Capture. Managed
exit events retain the declared entry/result pair even when the accesses match.
Detailed range uses and event arrays are materialized only on explicit inspection;
compilation reuses its existing layout without retaining diagnostic history.
The layout is read-only to both phases. Dependency producer/reader state is
local to dependency analysis; barrier traversal starts with fresh access state.
Version counters belong only to lazy diagnostics. Texture uses are reported per
subresource; buffer uses retain declared byte ranges with resource-wide versions.

## Execution Plan and Queue Policy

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
invalid or foreign handles produce declaration errors. `SetAsyncComputeEnabled`
controls the graph's scheduling policy and defaults to false. When enabled,
eligible retained passes receive the logical async-compute role. Other passes
retain the graphics role. Eligibility, policy and physical hardware availability
are separate inputs. Both setters are building-only declarations.
The scene renderer exposes this policy through the per-view
`FSceneViewRenderOptions::bEnableAsyncCompute` opt-in, which defaults to false.
The production contact-shadow compute and GBuffer GPU-culling passes are eligible
workloads; fragment contact shadows and other production passes remain on graphics.
When the allocator or backend cannot provide independent compute, enabling the
option preserves the graph and maps both roles to graphics.
Dependencies preserve compiler causes, add FIFO edges within each logical
queue and join both terminal prefixes at the epilogue. Independent branches on
different logical queues receive no artificial consecutive-pass edge.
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
the compiler's conservative whole-resource tracking. Captures and dumps retain
these producer endpoints separately from runtime completion sync points.
Range ownership starts on the logical graphics queue. A queue change emits a
handoff even for equal read access, and records the source queue independently
of its producer endpoints. The epilogue returns ranges last used on async
compute to graphics, preserving the current access when no final access was
requested for a transient resource. Disabling async policy removes these
queue-only transitions. Logical ownership changes are conservatively ordered;
they do not claim concurrent cross-queue sharing of one range.

Preparation resolves all logical barriers into execution-local physical
transition arrays before any graph callback or command is recorded. Recording
traverses the batch intervals and emits RHI GPU submission scopes with owning
wait sync points. Physical async lowering requires enabled graph policy, an
independent queue capability, and either no allocation requests or an allocator
whose `SupportsAsyncCompute()` explicitly accepts multi-queue reuse. Other
graphs map both roles to graphics. The allocator default is false.
Preparation creates every cross-queue release/acquire object before graph
recording. These owning objects replace their ordinary barrier entries and are
recorded at the source producer's tail and consumer's prologue. A separate
graphics preamble releases initially graphics-owned ranges with no graph
producer; only affected consumers wait its sync point. Transfer creation failure
fails preparation before callbacks or graph commands are recorded.
The current single-queue Vulkan mapping coalesces same-queue batches into
native payloads and satisfies their dependencies through FIFO execution and
resource barriers, without a CPU wait between passes. The native test accessor
exposes runtime submission signals in batch order; these are separate from the
immutable plan and do not certify graph success or extraction publication.
`FRDGCapture::ExecutionPlan` owns a copy, and the dump includes stable
batch identities, queue roles, dependency causes and handoff locations. No
native completion values or physical queue-family indices enter this data.

## Related Contracts

- [Render graph authoring](RenderGraph.md) owns declarations, parameters and the failure channels.
- [Render graph diagnostics](RenderGraphDiagnostics.md) owns error domains, capture contents, budgets and timing.

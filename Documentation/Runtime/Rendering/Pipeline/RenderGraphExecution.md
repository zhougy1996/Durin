# Render Graph Execution

Summary: Define the ordering, resource access, recording lifetime and completion guarantees of an RDG execution.

Modules: RenderCore, RHI

Last reviewed: 2027-01-01

## Observable Guarantees

A graph declares the values that passes consume and produce, the effects
that must survive culling and the state that callers need at graph exit.
RDG can choose any execution that preserves these obligations. Traversal
order, barrier grouping, command list identity and submission counts are
internal choices. Measure their performance in qualification workloads.

| Boundary | What a caller can rely on |
| --- | --- |
| Compilation entry | All [graph setup tasks](RenderGraph.md#cpu-setup-tasks) have completed. |
| Resource preparation | All retained bindings, views, uniform buffers and split transitions are ready before the first pass writer starts. |
| Pass recording | The recorder reads prepared bindings for the resources declared by its pass. |
| Command replay | Dependent commands observe the required writes and access state. |
| Successful `Execute` return | Graph recording and requested resource extractions are complete. |

These boundaries answer different questions. For example, a pass can record
a draw before another worker finishes recording the upload that supplies its
vertices. The draw must still consume the uploaded bytes. Use a CPU task
prerequisite for data the recorder itself reads.

## Compilation and Ordering

The builder joins graph setup once before reading compilation inputs.
Buffer finalizers consume their local task results in declaration order.
There is no further graph-wide setup wait before recording. Range
prerequisites and joins that protect command writers still apply.

Declare a producer before its consumers. A read requires valid imported
contents or an earlier producer of the requested data. An explicit dependency
cannot repair an undeclared input or a read of undefined contents. RDG checks
declaration validity before culling and checks content availability only for
retained passes and requested outputs.

During Building, `AddPassDependency(Producer, Consumer)` accepts distinct
handles from this builder in forward declaration order. Repeating the edge
has the same effect as declaring it once. A retained consumer retains its
explicit producers. This orders their work at replay and on the GPU. Neither
recording callback may wait for the other to run.

For CPU data needed by draw ranges, pass the preparation task to
`FRDGDispatchPassBuilder::AddPrerequisite`. Read recorder results after
`Execute` joins the writers. For example, HZB readback may record before
GBuffer finishes recording. The depth and buffer declarations order the
GPU commands. The view then checks draw completeness before publishing
the request for a later frame.

Writes to imported resources, extractions and `NeverCull` preserve
observable work and the producers needed to supply its inputs. RDG may
omit other passes. Mark effects such as readbacks and timestamps when
resource declarations alone cannot express them.

Extraction marks every tracked range of the resource as needed before RDG
scans passes in reverse declaration order. A retained pass requires its
explicit predecessors and the previous contents of its inputs. Discarding a
texture subresource ends that demand for the selected plane, mip and layer.
Buffer demand covers the entire allocation. Earlier writes remain eligible even
when a later write discards its destination bytes, since uploads and scatter
writes can update disjoint regions.

Surviving passes keep declaration order. Queue handoffs follow the last
surviving access to each tracked range. Barrier batches and fork/join points
also honor explicit dependencies between queues.

For overlapping uses, preserve the version read by each consumer and order
conflicting accesses, including a later overwrite after an earlier reader.
Discard removes the need for prior contents of the discarded region. Earlier
GPU users must still finish before conflicting reuse. Independent passes can
run in either order or overlap. A caller that needs a particular order must
declare the dependency.

## Transition and Execution Contract

### Access and contents

RDG establishes the required access and ownership before each GPU use.
A buffer uses whole-resource synchronization even when a command addresses
a byte interval. Texture uses select aspects, mips and array layers.
Compatible reads on one queue may share access. Overlapping writes and
incompatible layouts within a pass follow the
[declaration checks](RenderGraph.md#failure-channels).

A partial write preserves the data outside its region. A tracked import
preserves its incoming contents. Clearing an attachment or discarding
contents still requires synchronization with prior users. A `DontCare` store
leaves the affected contents undefined.

RDG derives resource transitions from declared uses. `SkipRenderPass` lets
the callback control native render pass boundaries. RDG still owns resource
transitions. Split operations that require successive incompatible states
into separate passes. Use `FinalAccess` to specify the state at graph exit.

RDG may combine, split or move barriers if every affected use remains
covered and the RHI permits their placement. For example, an earlier
transition can prepare several layers together only if it leaves intervening
uses valid. A pass reading one layer must never see another layer's write
substituted for its producer.

At publication the recorded GPU work must establish the requested final
access across the published resource, including untouched texture layers.
Final access does not initialize undefined data. A retired pool borrow
cannot publish stale access over a later owner. See
[recording and replay](../RHI/RHIResourceTransitions.md#recording-and-replay).

### Uploads and recording

Buffer uploads require `DestinationCopy`, a nonempty payload and a valid
destination interval. `QueueBufferUpload` copies input bytes,
`QueueBufferUploadOwned` takes ownership and `QueueBufferUploadPayload`
retains the resolved segments in logical byte order. A generated segment
supplies its encoded size and an encoder that can run at replay. Keep mapped
addresses local to that operation. Complete structured uploads require a
nonzero byte size divisible by the element stride.

`QueueTextureUpload` validates the destination, region, pitches and source
coverage and owns the requested data before returning. A complete overwrite
can discard the selected subresource. A partial update needs its previous
contents. Upload commands retain their payloads through replay even if the
builder has been destroyed. Grouping uploads must preserve their destination
intervals and all observations between writes.

A recorder borrows its command list. RDG collects the pass's uniform buffers
into a single RHI batch and replaces all static slots before recording the pass.
Repeated references to the same buffer are harmless. With `DO_CHECK`, two
different buffers in one batch claiming the same slot trigger a diagnostic.
Graph completion clears the immediate list's slots. An enclosing recorder
must rebind any slots it needs after executing a nested graph.

A callback accepting `FRHICommandList&` must be safe for concurrent
recording. Use the immediate signature for operations requiring the immediate
context. Close scopes opened by the callback and respect graph-owned
[raster boundaries](RenderGraph.md#runtime-attachment-boundaries).
Skipping a conditional draw must preserve synchronization and resource
cleanup. Owned recorders must avoid unsynchronized writes to shared state,
immediate-only operations and waits that depend on RHI replay.

A [dispatch pass](RenderGraph.md#parallel-raster-recording) forms a raster
merge boundary. RDG resolves attachments once, then joins the child writers
before inserting their lists in launch order. Child lists inherit the parent’s
static uniform bindings. With `DO_CHECK` each worker also installs the parent
pass declaration for validation. The outer recording task covers
that join, so other passes can still record independently. A single range,
an unavailable scheduler or a backend without parallel pass support uses the
same recorder inline. Zero ranges still apply the attachment actions once.

Range callbacks can return void or bool. If any parallel range returns false,
RDG drains every launched writer and discards the entire parallel group,
preserving the attachment actions. Inline commands already
recorded cannot be retracted. Track ordinary partial draw outcomes separately
when valid commands must survive. Graph storage lives through the last writer.
Use `SetPassTimingQuery` to bracket the entire pass with a GPU query. A timed
pass cannot merge with its neighbors, so timestamp setup precedes native begin.

### Allocation and retirement

`FirstPass` and `LastPass` identify real accesses in retained passes.
RDG collects dependencies per range after culling, content validation and
queue selection. It fixes submission boundaries and merged raster intervals
before requesting storage. Uploads retain individual positions even when
they share a submission. A merged render pass occupies both outer boundaries
for every resource used inside it.

Each independent compute use extends occupancy to the latest graphics
fork ordered before it and the first graphics join that covers it. Explicit
dependencies and resource dependencies both count. Missing forks and joins
extend to the preamble and epilogue respectively. Final access and extraction
retain storage through the epilogue. These inclusive graphics intervals cover
split releases and acquires even when a use needs no local barrier. A slot
can change owners only when its prior end strictly precedes the next begin.
Declaration order alone cannot prove this across queues.

The graph resolves placements on the render thread before binding any
recorder inputs. `Reserve` can read earlier backing choices through its
writer. Neither requests nor the writer may escape. Resolution checks
exact ID coverage, resource kind, descriptor and queue compatibility and
rejects overlapping occupants or successors to an export.

Ordinary slot identity is the first graph owner of the same RHI object.
`PreviousOwner` links successive users of that object. Distinct transient
objects share an `AliasRoot` and use `PreviousAlias`. Only the resolver
derives predecessor and terminal status from accepted placements.
Physical allocation IDs and observation tags have no role in this decision.

Fixed ordinary owners inherit physical access per aspect, mip and layer
or for a whole buffer. A first use that covers several previous layouts
splits into matching ranges. An untouched range passes through intervening
owners. All async releases complete at their scheduled graphics joins
before a successor takes over. Repeated writes still need a memory
dependency even if the next owner discards the contents.

An explicit final access or extraction controls publication. Otherwise the
terminal ordinary owner uses a concrete access from its last pass. After
all split ends the graphics epilogue transitions differing ranges to that
access, including untouched ranges. It publishes once for the whole backing.
This terminal work has no successor in the graph. A transient alias uses
its native acquire and discard instead.

A reborrow starts with `Tracked`. Replay resolves the last ordered publication
or `None` if an earlier reservation never recorded a use. Dynamic and
CPU-accessible buffers resolve the current generation at replay. An
intermediate owner of such a buffer publishes at its release boundary.
Do not read CPU completion state to derive access. Unordered submissions
need explicit synchronization.

Physical state never establishes logical contents. A new owner still needs
its own producer before a read, partial write or attachment load. Checked
recording scopes validate the declared logical resource and view even when
the object or cached view is shared. This includes deferred recording.
Keep native pointers within that scope and extract resources that must
escape. [RHI replay](../RHI/RHIResourceTransitions.md#transient-ownership-and-reuse)
checks physical access and alias occupancy. It cannot diagnose an escaped
raw pointer by a previous owner's return to the pool.

A declined transient root participates in ordinary slot selection before
ownership is derived. RDG binds accepted objects and orders alias events,
then emits final barriers within the frozen intervals. Emission cannot
extend a window or trigger another allocation pass. Only then does RDG
publish the immutable execution plan. `PrepareResources` prepares views,
uniform buffers and split transition handles. Workers only read prepared
bindings. The graph retains the plan through the last writer and extraction
publication. Dropping an unused plan releases its pins without publishing
access. A worker may release the final reservation after the allocator has
gone away. Recorded commands and [GPU resource leases](../RHI/RHICommandExecution.md#ownership-through-replay)
retain their inputs through replay and native retirement.

Reusing backing requires ordering after all prior users, including transfers
and final transitions. On a single timeline, queue order and appropriate
memory dependencies can establish this. Across queues, use explicit
synchronization or successful GPU completion. A position in a pass array
alone cannot prove safe reuse. See [transient backing aliasing](RenderGraph.md#transient-backing-aliasing).

RenderCore's `FRDGResourcePool` schedules each request batch independently.
Both native alias planning and ordinary pooling use the first compatible slot
whose inclusive end precedes the next begin. Alias candidates match storage
descriptors and use separate objects. Ordinary slots match the full descriptor,
including active texture clear values, and reuse the same object and view cache.
Singletons and declined alias chains enter the ordinary schedule in acquire
order. Extraction closes its slot for the rest of the schedule.

The render thread alone acquires, indexes and evicts pool entries. Each new
retained slot immediately pins its entry in the reservation so later
misses cannot evict it. Schedule-local intervals disappear on return.
Only entries held solely by the pool are idle. RHI handles have independent
ownership. Before a miss the pool evicts the oldest idle entries across both
resource kinds to target 640 MiB. Active storage can exceed this budget.
Physical IDs remain stable across reuse. Observation tags attribute retained
bytes without affecting compatibility.

The pool may reborrow a returned entry on the same ordered
graphics timeline while earlier submissions are in flight. Ordered access
transitions protect ordinary reuse. The epilogue records outstanding native
alias discards after ownership returns and before closing its submission.
Eviction drops pool references. RHI owns native retirement. Extracted
resources leave the pool before publication.

## Execution Plan and Queue Policy

Register with `ERDGPassFlags::AsyncCompute` to request independent compute
execution. RDG selects the physical queue. The pass must also work on graphics.

Independent execution requires capable queues, supported transitions and
compatible resource ownership. Allocators supplying transient backing must
support the selected queue usage. If those conditions fail, retain a legal
graphics path.

RDG assigns each buffer or texture subresource to one queue at a time.
Moving a range to another queue requires an exclusive handoff even between
two reads on queues in the same family. The last user releases it and the
next user acquires it. Independent ranges can still overlap. The epilogue
returns remaining compute-owned ranges to graphics before retirement, even
when the access mask is unchanged. RDG transitions each live resource from its
last use to the requested final access at this boundary. An extracted import
can transition directly from its initial state without any declared passes.

RDG may omit a separate execution-only wait when existing ordering already
connects the producer's work to the consumer before its first dependent
command. This proof must hold across both queue timelines. It never
substitutes for a required resource release, acquire, layout change or
memory dependency. An earlier wait cannot cover a later release.

External consumers must establish ordering on their own timelines before
using extracted data.

## Related Contracts

- [Graph authoring](RenderGraph.md) covers declaration, setup, extraction and failure handling.
- [Graph diagnostics](RenderGraphDiagnostics.md) covers logical captures and timing.
- [RHI command execution](../RHI/RHICommandExecution.md) covers native submission and completion.

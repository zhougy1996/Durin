# Render Graph Execution

Summary: Define the ordering, resource access, recording lifetime and completion guarantees of an RDG execution.

Modules: RenderCore, RHI

Last reviewed: 2026-12-30

## Observable Guarantees

A graph declares the values that passes consume and produce, the effects
that must survive culling and the state that callers need at graph exit.
RDG can choose any execution that preserves these obligations. Traversal
order, barrier grouping, command list identity and submission counts are
internal choices. Measure their performance in qualification workloads.

| Boundary | What a caller can rely on |
| --- | --- |
| Compilation entry | All [graph setup tasks](RenderGraph.md#cpu-setup-tasks) have completed. |
| Pass recording | The recorder can access its declared resources and frozen parameters in its recording scope. |
| Command replay | Dependent commands observe the required writes and access state. |
| Successful `Execute` return | Graph recording and requested resource extractions are complete. |
| Successful graph GPU completion | All GPU work covered by the graph completion point has finished on every participating queue. |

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
cannot repair an undeclared input or a read of undefined contents. Validation
also applies to declarations that culling later removes.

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
Compatible reads may share access. Overlapping writes, incompatible layouts
and conflicting managed transitions within a pass follow the
[declaration checks](RenderGraph.md#failure-channels).

A partial write preserves the data outside its region. A tracked import
preserves its incoming contents. Clearing an attachment or discarding
contents still requires synchronization with prior users. A `DontCare` store
leaves the affected contents undefined. A pass that manages its own
transition must leave the declared result access for subsequent users.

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

A recorder borrows its command list and resolves graph references only in
scope. A callback accepting `FRHICommandList&` must be safe for concurrent
recording. Use the immediate signature for operations requiring the immediate
context. Close scopes opened by the callback and respect graph-owned
[raster boundaries](RenderGraph.md#runtime-attachment-boundaries).
Skipping a conditional draw must preserve synchronization and resource
cleanup. Owned recorders must avoid unsynchronized writes to shared state,
immediate-only operations and waits that depend on RHI replay.

A [dispatch pass](RenderGraph.md#parallel-raster-recording) forms a raster
merge boundary. RDG resolves attachments once, then joins the child writers
before inserting their lists in launch order. The outer recording task covers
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

A retained transient needs compatible backing before use. Allocators receive
the resource description, graph-local identity, observation tag and extraction
intent. RDG owns the lifetime and chooses when to acquire and release storage.
`Release` ends the logical borrow. Any outstanding recorder must still
have valid resource references and views. Recorded commands and
[GPU resource leases](../RHI/RHICommandExecution.md#ownership-through-replay)
keep their inputs alive through replay and native retirement.

Reusing backing requires ordering after all prior users, including transfers
and final transitions. On a single timeline, queue order and appropriate
memory dependencies can establish this. Across queues, use explicit
synchronization or successful GPU completion. A position in a pass array
alone cannot prove safe reuse. See [transient backing aliasing](RenderGraph.md#transient-backing-aliasing).

An allocator receiving an `FRDGAllocationRetirement` must protect the
associated storage while completion is outstanding. Renderer requires
successful completion before reborrowing or evicting a protected pool
entry. An unpublished, canceled, failed or device-lost completion cannot
authorize reuse. Extracted resources leave the reusable pool before
publication. Holding a native reference to an ordinary transient does
not preserve its contents for another graph.

## Execution Plan and Queue Policy

Register with `ERDGPassFlags::AsyncCompute` to request independent compute
execution. RDG selects the physical queue. The pass must also work on graphics.

Independent execution requires capable queues, supported transitions and
compatible resource ownership. Allocators supplying transient backing must
support the selected queue usage. If those conditions fail, retain a legal
graphics path. Shared reads require the
[RHI shared-read capabilities](../RHI/RHIResourceTransitions.md#split-transition-contract).
Before an exclusive overwrite, cover every outstanding reader.

RDG may omit a separate execution-only wait when existing ordering already
connects the producer's work to the consumer before its first dependent
command. This proof must hold across both queue timelines. It never
substitutes for a required resource release, acquire, layout change or
memory dependency. An earlier wait cannot cover a later release.

`GetGPUCompletion()` exposes whole-graph completion when available.
External consumers must establish ordering on their own timelines before
using extracted data.

## Related Contracts

- [Graph authoring](RenderGraph.md) covers declaration, setup, extraction and failure handling.
- [Graph diagnostics](RenderGraphDiagnostics.md) covers logical captures and timing.
- [RHI command execution](../RHI/RHICommandExecution.md) covers native submission and completion.

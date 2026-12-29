# Render Graph Diagnostics

Summary: Define render graph validation, capture contents and CPU timing.

Modules: RenderCore, LevelEditor

Last reviewed: 2026-12-28

## Validation and Capture

`FRDGBuilder::Execute` and `FRDGResourceAllocator::Acquire` return void. A graph must
compile and its selected resources must have compatible backing before pass
recording begins. Every build checks execution state, handle bounds and physical
backing. Build-specific declaration checks follow the [authoring contract](RenderGraph.md#failure-channels).
A normally returning graph has published its
extractions. Resource retirement follows the GPU completion signal.

Call `BeginCapture()` once before the first pass to enable detailed collection.
`Capture()` requires this opt-in. It returns an owning snapshot that survives
builder destruction. Before compilation the graph tables are empty. Once
compiled, `DeclaredPasses` counts authored passes and `Passes` lists retained
ones by declaration index. The dependency edges use those same indices.
Internal export operations, scheduling intervals, barrier batches and
culling explanations are private to the compiler.

The editor shows the logical graph, resource dimensions, allocation outcomes
and CPU timings. An allocation can still be pending during execution.
Later allocations leave earlier snapshots unchanged.

Capture records the declared view name and infers its role from the member kind
and buffer format. An absent buffer view has no exact descriptor type. This
describes the declaration independently of shader use. Check `bPresent`
before looking up the resource. An explicit
access carries an empty binding name and no descriptor type. For example, a
storage view can select bytes [0, 64). Direct buffer fields including
`IndirectArgumentRead` report full capacity. Upload and copy fields show
the actual operation interval when available.

The Level Editor's selected pass shows one row per present declaration, including
its field path and byte or texture range. Authored passes with empty parameters retain their
parameter structure name. Logical dependencies have no GPU range.
Treat these rows as graph declarations. A callback can skip a draw or choose a
shader slot at recording time, and capture does not trace submitted descriptors.
An unannotated shader-readable field stays a declared access even if the
callback borrows it for a selected binding.

### Check GPU instance culling in the Level Editor

The main viewport's **Render Options > GPU Instance Culling** starts off for
each new viewport. Enabling it admits eligible GBuffer groups to indirect
submission. The Render Graph tab reports local direct draws for the primary
GBuffer and indirect draws for the primary view's GBuffer or forward pass.
A completed pass with no indirect submissions reports zero. Missing or
incomplete passes show `N/A` for their counts. When the renderer queues an
indirect argument readback, the panel also reports its pending, failed,
canceled or ready state. Ready counts describe that capture.

1. In Sandbox, open the level `/Game/Levels/GPUInstanceCulling64`. The Boxes actor has
   one `DInstancedStaticMeshComponent` with 64 saved instances. Both cameras observe
   that same component. Moving between the cameras preserves the instance data.
2. Run `viewport.camera.actor AllVisible` in the editor console. With **GPU Instance Culling**
   off, open **Window > Panels > Rendering Diagnostics > Render Graph** and choose
   **Capture next frame**. Expect one GBuffer local direct draw and zero indirect draws.
3. Enable **GPU Instance Culling** and capture again. Expect zero local direct draws,
   one indirect draw, and 64 visible out of 64 candidates when the readback completes.
4. Run `viewport.camera.actor AllCulled` and capture again. The aggregate bounds
   span the frustum between the two clusters. Expect one indirect draw with zero
   visible and 64 culled. The indexed indirect argument occupies 20 bytes.

## Pass Output Observation

Call `FRDGBuilder::RequestTextureCapture` before the first producer. The builder
qualifies the texture name with the current name scope. Each request counts
matching stored writes from registration, starting at zero. Omit `Version` to
observe every matching write. Reads, discarded stores and auxiliary passes
authored by the callback do not advance the count.

`VisualizePassOutputs` invokes `CreateContentCapturePass` during graph authoring
with the texture, exact written range and capture ID. Declare reads immediately
to preserve the value before a later overwrite. Normal dependencies, culling
and lifetime rules apply. Register `bReadback` before graph texture creation
to add source-copy and CPU readback usage. Imported resources keep their
owner's usage flags. Texture observation is independent of `BeginCapture()`.

## Resource Observations and Timing

Allocated resource records carry the allocator's stable, nonzero pointer-free
allocation ID and hit/miss disposition. External resources carry the external
disposition with allocation ID zero; culled resources also use ID
zero. A graph-local resource index is never presented as physical identity.
`ObservationTag` may attribute memory to a typed owner, but is excluded from
compatibility, selection, scheduling, eviction priority, and success.

Renderer allocation compatibility and retirement are
defined by [frame resource lifetimes](RendererFramePreparation.md#resource-lifetime-classes)
and [resource recovery](RendererResourceRecovery.md).

`FRDGCapture::Parameters` contains one record for each graph-tracked leaf
element of a parameterized pass, including fields on a culled pass and a
disengaged optional. The pass declaration index and full field path form its
stable identity. A present field names the canonical resource ID and preserves
its declared member kind, use/access, resource or operation range, discard/store intent,
managed-transition result, and optional shader binding. An absent field sets
`bPresent` false and uses no synthetic resource ID.

Capture walks the original metadata in declaration order, preserving gaps
from absent optionals and uniform buffers. The snapshot owns the generated
field paths and shader binding names.

For managed transitions, inspect `bPassManagedTransition` and `ResultAccess`
on the declared parameter. Check native execution with RHI validation and
readback tests.

Graph size is subject to index representation and available memory.
The builder checks index and allocation arithmetic. The renderer owns
physical resource pool retention independently of graph compilation.

Call `BeginTiming()` or `BeginCapture()` to collect monotonic CPU timing.
Read `GetTiming()` directly on the builder or inspect `Timing` in a snapshot.
With both options off, both durations are zero. `CompileMicroseconds` covers compilation.
`ExecuteMicroseconds` covers preparation, recording and extraction publication.
Both exclude graph authoring and GPU completion. Use CPU profiler zones for
phase-level analysis. Execution samples include preparation and should be
compared only with samples covering the same work.

`RDGQualificationTests` measures compilation inside normal graph execution
with CPU-backed test resources. It reports a synthetic 128-pass hazard chain
and a production-shaped graph. The latter checks output extraction.
Both report compile time without collecting a snapshot. See the
[rendering performance baseline](../../../Development/Build/RenderingPerformanceBaseline.md).

## Related Contracts

- [Render graph authoring](RenderGraph.md) owns declarations, parameters and the failure channels.
- [Render graph execution](RenderGraphExecution.md) owns dependency ordering, access, retirement and queue policy.

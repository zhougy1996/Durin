# Render Graph Diagnostics

Summary: Define render graph validation, capture contents, structural budgets and CPU timing.

Modules: RenderCore, LevelEditor

Last reviewed: 2026-12-05

## Validation and Capture

`FRDGBuilder::Execute` and `FRDGAllocator::Allocate` return void. A graph must
compile and its selected resources must have compatible backing before pass
recording begins. Every build checks execution state, handle bounds and physical
backing. Build-specific declaration checks follow the [authoring contract](RenderGraph.md#failure-channels).
A normally returning graph has published its
extractions. Resource retirement follows the GPU completion signal.

Call `BeginCapture()` once before the first pass to enable detailed collection.
Both `Capture()` and `GetCullingDecisions()` require this opt-in. Statistics,
dependencies and resource lifetimes remain available without capture.
`Capture()` copies pointer-free pass, resource, parameter, use and transition
records, dependencies, lifetimes, culling decisions, allocation observations
and CPU timings. The editor can inspect this snapshot after builder destruction.
Compilation records detailed evidence while the tracking layout is available.
Allocation updates physical resource observations. Snapshots identify textures and buffers by graph-local compiler indices.

`ShaderBindingType` is optional in both parameter and use records. A static shader
field carries its reflection name and descriptor type, even when an optional
field is absent. Check `bPresent` before looking up its resource. An explicit
access carries an empty binding name and no descriptor type. For example, a
compute output can name a storage-buffer binding over bytes [0, 64), followed by
an unnamed `IndirectArgumentRead` over [16, 36) on the same buffer.

The Level Editor's selected pass shows one row per present declaration, including
its field path and byte or texture range. The internal export node uses
normalized resource uses. Authored passes with empty parameters retain their
parameter structure name. Logical dependencies have no GPU range.
Treat these rows as graph declarations. A callback can skip a draw or choose a
shader slot at recording time, and capture does not trace submitted descriptors.
An unannotated shader-readable field stays a declared access even if the
callback borrows it for a selected binding.

### Check GPU instance culling in the Level Editor

The main viewport's **Render Options > GPU Instance Culling** starts off for
each new viewport. Enabling it admits eligible GBuffer groups to indirect
submission. The Render Graph tab reports actual primary-view GBuffer local
direct and indirect submissions for the captured frame. When the renderer
queues an indirect argument readback, the panel also reports its pending,
failed, canceled or ready state. Ready counts describe that capture.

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

## Budgets and Timing

`AllocationStatistics` records the high-water live resource count and bytes during this graph,
current pool retention, allocator peak live bytes, cumulative reuse hits/misses, and evictions.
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
its declared member kind, use/access, exact range, discard/store intent,
managed-transition result, and optional shader binding. An absent field sets
`bPresent` false and uses no synthetic resource ID. `Uses` remains the
compiler-normalized evidence and may contain multiple exact cells for one
field. Each present buffer field contributes one use in
declaration order with its exact byte range and the shared buffer version.
Correlate uses with `Parameters` by pass
declaration index and field path.

Capture resolves the submitted parameter block in layout order, preserving gaps
from absent optionals and uniform buffers. Field paths and shader bindings come
from the layout. The snapshot owns its strings.

`BeforeAccessMerge` and `AfterAccessMerge` count buffer and texture barriers
for the same retained passes, including final transitions. Both counts use
identical range compaction before raster planning. Explicit capture replays
the original access masks for counting only. This replay creates no executable
batches and consumes no transition budget. `Statistics` reports the emitted
entries after raster planning, which can remove attachment barriers.

Capture walks the same merged states as barrier planning and projects cell
versions back onto the original parameter records. Overlapping texture reads
retain separate field paths even when they share a single transition.
Buffer writes advance the resource version once per pass. Capture reads
each original binding directly and retains its own access mask and byte range.
`Dependencies` and `Transitions` remain compiler output and are never inferred
again by inspection tooling.

For an authoring investigation, first select the pass record and its parameter
structure, then inspect all matching field records, correlate present fields
with resources and normalized uses, and finally follow dependency causes and
transitions. This order makes a route-selected absent fallback distinguishable
from a missing compiler use and preserves the declaration/compiler boundary.

`FRDGBudget` separates structural safety limits from regression budgets.
`TextureTransitions` counts executable entries after per-use coalescing;
`TextureTransitionSubresources` counts the per-subresource barrier events behind
them, including repeated transitions. Coalescing runs where a transition is
generated: consecutive layers first, then whole-mip ranges, only for the same
resource, aspect, access, discard intent, source queue and producer submissions.
Detailed capture events remain per-subresource, so a capture always shows the
subresource work that produced a coalesced entry. `RegressionMaxTextureTransitions`
applies to coalesced entries; `MaxTextureTransitions` bounds the same entries
because generation is already coalesced.
`MaxSubresources` bounds one tracked state per subresource, including unused
subresources of referenced textures.
The `Max*` structural limits are deliberately broad deterministic compile gates
that protect graph construction from catastrophic growth. Errors name the
exceeded dimension and include actual and limit values. `RegressionMax*`
thresholds describe the expected shape of a named production graph: statistics
report individual overages, captures preserve the selected budget, and a graph
remains executable when one is exceeded. Compile and execute CPU thresholds are
also observational; wall-clock or regression-budget observation never rejects
compilation, aborts execution, or changes renderer correctness.

`PassStorageAllocations` counts graph arena requests for authored pass objects,
callbacks, resource declarations and copied names. It excludes parameter payloads,
graph tables, validation scratch and the compile-time export node. The arena can
serve many requests from one heap block, so this counter cannot measure heap traffic.

CPU timing uses Core's monotonic `FTime` clock and scope timers. Statistics and
captures expose `Phases` for validation (including export construction and
explicit edges), resource layout construction, hazard dependencies,
culling, and execution-plan generation (barriers, lifetimes, allocation requests,
and publication). `CompileMicroseconds` covers the whole private compile call.
`ExecuteMicroseconds` retains its preparation-plus-recording meaning:
`PreparationMicroseconds` includes allocation, backing validation and adoption;
`RecordingMicroseconds` includes transition pointer resolution, RHI commands,
callbacks, final transitions and extraction publication. Neither total includes
caller-side graph authoring or GPU completion. Phase durations round down to
microseconds and need not sum to the total because of boundary and cleanup work.
Unentered phases remain zero.

The scene CPU timing sink reads statistics and submission counts without enabling
capture. `RDGQualificationTests` also separates timed compiles from captured
graphs used to compare execution plans. A synthetic 128-pass
same-range hazard chain gates compile cost under 250 milliseconds in Debug. A
production-shaped frame graph fixes the declared and scheduled pass counts,
dependency count, transition counts and per-name culling decisions, so
a plan rewrite cannot silently change the shape of a real frame. Neither workload
freezes a device-independent threshold; measured values and their comparison
protocol belong to the
[rendering performance baseline](../../../Development/Build/RenderingPerformanceBaseline.md).

## Related Contracts

- [Render graph authoring](RenderGraph.md) owns declarations, parameters and the failure channels.
- [Render graph execution](RenderGraphExecution.md) owns compilation order, barriers, batching and queue policy.

# Render Graph Diagnostics

Summary: Define render graph validation, capture contents, structural budgets and CPU timing.

Modules: RenderCore

Last reviewed: 2026-12-04

## Validation and Capture

`FRDGBuilder::Execute` and `FRDGAllocator::Allocate` return void. A graph must
compile and its selected resources must have compatible backing before pass
recording begins. Every build checks execution state, handle bounds and physical
backing. Build-specific declaration checks follow the [authoring contract](RenderGraph.md#failure-channels).
A normally returning graph has published its
extractions. Resource retirement follows the GPU completion signal.

`Capture()` copies pointer-free pass, resource, parameter, use and transition
records, dependencies, lifetimes, culling decisions, allocation observations
and CPU timings. The editor can inspect this snapshot after builder destruction.
Detailed compiler records are materialized on demand.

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

`FRDGCapture::Parameters` contains one record for every submitted leaf
field of every parameterized pass, including fields on a culled pass and a
disengaged optional. The pass declaration index and full field path form its
stable identity. A present field names the canonical resource ID and preserves
its declared member kind, use/access, exact range, discard/store intent,
managed-transition result, and optional shader binding. An absent field sets
`bPresent` false and uses no synthetic resource ID. `Uses` remains the
compiler-normalized evidence and may contain multiple exact cells for one
field; correlate it with `Parameters` by pass declaration index and field path.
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

CPU timing uses Core's monotonic `FTime` clock and scope timers. Statistics and
captures expose `Phases`: validation (including export construction, explicit
edges, and resource-use indexing), resource layout construction, hazard
dependencies,
culling, and execution-plan generation (barriers, lifetimes, allocation requests,
and publication). `CompileMicroseconds` covers the whole private compile call.
`ExecuteMicroseconds` retains its preparation-plus-recording meaning:
`PreparationMicroseconds` includes allocation, backing validation and adoption;
`RecordingMicroseconds` includes transition pointer resolution, RHI commands,
callbacks, final transitions and extraction publication. Neither total includes
caller-side graph authoring or GPU completion. Phase durations round down to
microseconds and need not sum to the total because of boundary and cleanup work.
Unentered phases remain zero.

`RDGQualificationTests` owns two diagnostic workloads. A synthetic 128-pass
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

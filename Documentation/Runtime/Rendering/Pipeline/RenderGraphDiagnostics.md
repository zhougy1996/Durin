# Render Graph Diagnostics

Summary: Define render graph error domains, capture and dump contents, structural budgets and CPU timing.

Modules: RenderCore

Last reviewed: 2026-12-02

## Result and Error Domains

Results use domain-specific `std::expected` aliases, including
`FRDGMetadataResult`, `FRDGCompileResult`, `FRDGAllocationResult`,
`FRDGPreparationResult`, and `FRDGExecutionResult`. There is no universal
`FRDGResult`, `FRDGError`, global `ERDGError`, or generic diagnostic wrapper.
Metadata, use, identity, dependency, and allocation failures have domain-local
reason enums with fixed context types. Single-meaning failures (limits, external
contract conflicts, missing backing, and incompatible backing) are concrete
error types without an additional code. Aggregation variants contain complete
errors rather than an independently selected code and context. Callers inspect
the relevant alternative or domain reason. There is no global error-category
classification or `GetCategory()` interface; diagnostic text is derived from
the concrete error at presentation boundaries.
Structural budget errors contain only the exceeded dimension,
actual count, and limit; helpers that construct them return an error value,
not a potentially successful result. Tracking-layout construction returns its
owned value with a budget error and has no output parameter.

Compilation aggregates declaration and dependency diagnostics only; allocation
errors and backend causes do not enter metadata validation or compiler results.

Parameter layout construction returns
`std::expected<std::unique_ptr<const FRDGParameterLayout>, FRDGMetadataError>`
and caches either the completed immutable layout or its validation error.
Error contexts retain names, indices, ranges, and expected/actual descriptions;
no diagnostic borrows builder metadata or physical resource pointers.
`ToString` overloads are declared beside their error types and implemented in
`RDG/RDGErrorStrings.cpp`. Enum overloads return static `std::string_view` text;
structured-error overloads return `std::string` with owned context and causes.
Callers check the result before formatting `Result.error()` at logs, assertions,
and UI boundaries; there is no formatter for `std::expected` itself.
A retained result remains usable after graph destruction.

`FRDGAllocator::Allocate` returns `FRDGAllocationResult`. Its error distinguishes
a byte-budget failure from `FRDGAllocationFailure`, which carries a resource
identity and allocation reason. Local
allocation steps use only the latter error; aggregation occurs on return from
the allocator. It does not carry unrelated Shader or RenderResource error
alternatives. Its output
table also carries allocation statistics on failure; the output parameter is
retained for that diagnostic contract. Preparation adds backing compatibility
and queue preparation failures, while preserving allocation identities and domain
reasons.
Renderer allocation publishes a complete batch only after all resources validate.
A null resource aborts preparation before pass recording; backend logs own the
native cause. RDG keeps no failure classification or retry state. Later graph
executions may attempt allocation again. Rollback, retirement, extraction, and
execution-state rules still apply.
Capture dependency `Cause` strings, allocation
observation tags, and resource names describe graph identities; they are not
error codes or error transport. Console-command messages and Core modular-feature
retirement messages likewise remain owned by their separate contracts.

## Capture, Dump and Budgets

`Dump()` reports stable scheduled pass identities, declaration indices,
parameter-structure names, domains, dependency kinds/causes, logical resources,
submitted parameter fields, normalized uses and versions, transition counts,
preparation disposition, and final-batch counts. The dump omits builder
identities, addresses, timestamps, and measured duration so equal declarations
produce equal text. `Capture()` copies that dump plus pointer-free
pass/resource/parameter/use/transition records, dependencies, lifetimes,
culling decisions, statistics, and the original `ExecutionResult` into an owning
value that remains valid after graph destruction. Rejected repeated execution
attempts do not replace this report. Before execution the optional report is
empty; compile and preparation failures retain their typed error
and owned context. Renderer capture publication includes compile failures as
well as preparation failures and successful recordings. Compile timing is
available through `GetStatistics().CompileMicroseconds`.

`AllocationStatistics` records active/retained resource counts and logical
bytes, peak active bytes, cumulative reuse hits/misses, evictions, and failures.
Allocated resource records carry the allocator's stable, nonzero pointer-free
allocation ID and hit/miss disposition. External resources carry the external
disposition with allocation ID zero; culled and failed resources also use ID
zero. A graph-local resource index is never presented as physical identity.
`ObservationTag` may attribute memory to a typed owner, but is excluded from
compatibility, selection, scheduling, eviction priority, and success.

Renderer allocation compatibility, retention, and failure transactions are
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
Timers retain elapsed work on early return and supported exception unwinding;
unentered phases remain zero. Failed compilation still publishes no compiler
records. Invalid repeated execution leaves all timing evidence unchanged.

`RDGQualificationTests` owns two diagnostic workloads. A synthetic 128-pass
same-range hazard chain gates compile cost under 250 milliseconds in Debug. A
production-shaped frame graph fixes the declared and scheduled pass counts,
dependency count, transition counts, per-name culling decisions and dump text, so
a plan rewrite cannot silently change the shape of a real frame. Neither workload
freezes a device-independent threshold; measured values and their comparison
protocol belong to the
[rendering performance baseline](../../../Development/Build/RenderingPerformanceBaseline.md).

## Related Contracts

- [Render graph authoring](RenderGraph.md) owns declarations, parameters and the failure channels.
- [Render graph execution](RenderGraphExecution.md) owns compilation order, barriers, batching and queue policy.

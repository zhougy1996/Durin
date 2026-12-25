# RDG Cross-Pipeline Read Merge Plan

Summary: Compile compatible graphics and async compute readers into one shared resource state with exact fork and join participants.

Last reviewed: 2026-12-24

Status: Archived
Completed: 2026-12-24

## Current Status

Stage 0 audited UE 5.8 and Durin at `a0e418ce6`. The
[validation refactor](RHIPipelineValidation.md) is complete. Stage 1 exposed
`FRHIQueueCapabilities::SupportsSharedResourceReads` and
`IsRHISharedReadAccess`. Stage 2 moved physical queue selection ahead of
read merging and barrier planning. Stage 3 separates indexed resource
batches from pairwise execution edges. Batch locations determine pipeline
masks and the recording schedule, including the immediate local fork End
used by UE 5.8. Stage 4 activates shared shader and uniform reads on
eligible queues and backings. Stage 5 verified the Vulkan graph on all three
requested topologies. No performance gain has been measured.

Stage 1 passed on Windows from `a0e418ce6` with the changes in this commit,
Win64-Debug-DurinEditor and `DURIN_RHI_VALIDATION=on`. RHICommandListTests
(247), RHIResourceTransitionValidationTests (16), RenderContractTests
(308) and VulkanRHIIntegrationTests (137) passed with no reported skips.
Receipts are in `Build/RDGSharedRead1.log` and
`Build/RDGSharedRead1-results.log`. This verifies the portable decision and
existing graph behavior. It does not qualify shared graph execution.

Stage 2 passed on Windows from `1f5e60a79` with the changes in this commit,
Win64-Debug-DurinEditor and `DURIN_RHI_VALIDATION=on`. RenderContractTests
(309), RendererSceneContractTests (164), RendererRDGAllocatorTests (8)
and VulkanRHIIntegrationTests (137) passed with no reported skips.
RenderContractTests also passed all 309 cases with `DURIN_RHI_VALIDATION=off`
(`Build/RDGSharedRead2-off-results.log`). RDGQualificationTests and
RendererResourceReloadVulkanTests compiled.
See `Build/RDGSharedRead2.log`, `Build/RDGSharedRead2-results.log` and
`Build/RDGSharedRead2-consumers.log`. The compile-only fixture varies
capabilities independently of the installed stub device. Recording tests
compare actual submissions and barriers against the logical plan for
collapsed, independent and shared-read-capable queue configurations.

Stage 3 passed on Windows from `c749ba24c` with the changes in this commit,
Win64-Debug-DurinEditor and `DURIN_RHI_VALIDATION=on`. RenderContractTests
(310) and RendererRDGAllocatorTests (8) passed with no reported skips.
RDGQualificationTests compiled without running timing qualification.
See `Build/RDGSharedRead3.log`, `Build/RDGSharedRead3-results.log` and
`Build/RDGSharedRead3-consumers.log`. The counting context replayed a
synthetic fork and join with two objects and six participant calls.
The collapsed-queue regression requires preserving local split eligibility
when grouping ranges. The transition tests now compile separately after
MSVC reached its section limit in RDGTests.cpp.

Stage 4 passed on Windows from `91626bcdf` with the changes in this commit,
Win64-Debug-DurinEditor. With `DURIN_RHI_VALIDATION=on`, RenderContractTests
(314), RendererRDGAllocatorTests (9), RendererSceneContractTests (169),
RHICommandListTests (247), RHIResourceTransitionValidationTests (16) and
VulkanRHIIntegrationTests (137) passed with no reported skips. With validation
off, RenderContractTests (314) and RendererRDGAllocatorTests (9) passed.
The buffer capability changes the virtual interface, so the `all` build
covered production consumers. RDGQualificationTests and
RendererResourceReloadVulkanTests compiled. See `Build/RDGSharedRead4.log`,
`Build/RDGSharedRead4-results.log`, `Build/RDGSharedRead4-off-results.log`,
`Build/RDGSharedRead4-final-build.log` and `Build/RDGSharedRead4-consumers.log`.

The graph fixtures compare recorded fork and join calls with captured
endpoints and submission reachability in both reader orders. They exercise
graphics and async writers and joins, explicit dependencies, tracked and
partial textures, distinct layer waits, mixed reads, discard fallback,
culling and backing restrictions. The renderer allocator fixture checks
terminal joins, alias exclusion, pool return and extraction. Stage 5 supplies graph-level GPU readback evidence.

Stage 5 passed on Windows from `1179128ea` with the changes in this commit,
Win64-Debug-DurinEditor, NVIDIA GeForce RTX 3090, Vulkan 1.4.351. With
`DURIN_RHI_VALIDATION=on` and again with `off`, VulkanRHIIntegrationTests
(143), RenderContractTests (314), RendererRDGAllocatorTests (9),
RendererSceneContractTests (169), RHICommandListTests (247) and
RHIResourceTransitionValidationTests (16) passed, 898 cases per run with
no reported skips. VulkanQueueQualificationTests compiled. See
`Build/RDGSharedRead5-on.log`, `Build/RDGSharedRead5-off.log`,
`Build/RDGSharedRead5-on-results.log`, `Build/RDGSharedRead5-off-results.log`
and `Build/RDGSharedRead5-consumer.log`.

`FVulkanSharedReadTests` exercised each policy with inline and threaded
execution, synchronization2 and forced legacy barriers, and both reader
orders separated by an unrelated pass. Queue pairs below are physical
queue ID / ownership domain. All requested combinations ran.

| Compute policy | Graphics | Compute | Observed behavior |
| --- | --- | --- | --- |
| `same-family` | 0/0 | 1/0 | Shared fork and join, no path between reader submissions |
| `dedicated` | 0/0 | 1/2 | Exclusive family handoff |
| `disabled` | 0/0 | 0/0 | Graphics fallback |

The fragment shader copied the original RGBA texels and the compute shader
swapped red and blue into a separate storage image. A partial upload then
replaced three texels and preserved the fourth. All three readbacks matched.
With a terminal shared read, the Vulkan allocation stayed distinct until
the epilogue even after both reader prefixes were ordered. Two later scratch
images shared native memory as a positive control. This qualifies correctness
on the tested device. GPU overlap and throughput require separate timing.

## Goal

After culling, let independent graphics and async compute passes read the
same backing concurrently where the RHI permits it. Preserve all declared
dependencies, the first writer, the last reader on each queue and the
original access on every captured field. Keep the existing single-queue
and exclusive ownership paths available. Follow the
[graph execution contract](../../../Runtime/Rendering/Pipeline/RenderGraphExecution.md)
and [RHI transition contract](../../../Runtime/Rendering/RHI/RHIResourceTransitions.md).

### Acceptance example

Use a graphics writer W, independent graphics reader G and async reader C,
then a graphics writer X. G uses GraphicsShaderRead and C uses
ComputeShaderRead. Run both declaration orders with unrelated passes
between readers. On eligible hardware the compiled range must have:

- One Graphics to All transition from W to the union of both reads.
  Begin and local End occur in W's epilogue, remote End before C.
- No resource transition or dependency from G to C or C to G. Retain
  explicit order and dependencies through other resources when present.
- One All to Graphics transition to X, with a Begin after the last use
  on each queue and one End before X. Neither reader may be dropped.
- Identical GPU output and final ownership with sharing disabled. Assess
  reachability in the submission DAG and inspect recorded operations.
  Two fewer barriers alone do not prove that the queues can overlap.

Repeat with an async writer, async join destination, multiple alternating
readers, a graphics preamble in place of W and an epilogue in place of X.
Keep this example separate from graphs whose other dependencies require
serialization.

## Reference comparison

UE paths are relative to UE 5.8 `Engine/Source/Runtime`. Durin RDG paths
are relative to `Engine/Source/Runtime/RenderCore`.

| Responsibility | UE reference | Durin baseline and decision |
| --- | --- | --- |
| Eligibility | `RenderCore/Private/RenderGraphResources.cpp:69-129` tests access union, flags, UAV ordering and the platform multi-pipeline mask. `VulkanRHI/Private/VulkanDevice.cpp:509` disables the mask when ownership transfers are required. | `Private/RDG/RDGCompile.cpp:241` allows broad same-queue unions but breaks at any queue change. Use the portable RHI shared-read predicate for cross-queue unions. A bit subset alone cannot express Durin's exact accepted pairs. |
| Hazards | `RenderCore/Private/RenderGraphBuilder.cpp:1201` tracks producers per pipeline independently of barrier merging. | `AddAccessDependencies` already tracks the value producer and the newest opposing reader. Keep declaration hazards, culling and queue FIFO. Remove only artificial reader order introduced during handoff planning. |
| Merged state | `RenderGraphBuilder.cpp:3811-3836` reuses the first state and accumulates access and first/last passes per pipeline. | `Public/RDG/RDGPass.h` already links each use to a root. Replace the root's single async bit with per-pipeline endpoints. `RDGInternal.h:365` must consume a chain once, instead of reassigning ownership at every use. |
| Placement | `RenderGraphBuilder.cpp:4463-4580` selects 1-to-1, 1-to-N and shared N-to-1/N-to-N batches. A fork ends locally in the producer epilogue to avoid a remote join overtaking a delayed local End. | `FRDGResourceHandoff` has several prior users but one owner and one consumer. `PrepareHandoffs` creates an object per directed pair. Introduce canonical resource batches with multiple participants. Keep All-to-All unsupported. |
| Execution | UE shares the Begin batch across producer epilogues and attaches Ends to the destination passes. | Durin resolves physical queues and allocator restrictions in `RDGExecution.cpp:289`, after `PrepareBarriers`, alias planning and recording setup. Resolve the relevant execution policy before barrier planning. No late change to a compiled shared interval is safe. |

## Selected architecture

### One policy per graph

Keep logical queue assignment independent of physical execution. Feed
the execution environment from `Execute` into compilation. Resolve the
effective policy once after retention identifies whether the graph needs
transient allocation and before read merging. Use the existing option,
explicit submission support, queue IDs, execution transitions, handoffs
and allocator support. A graph with only external resources needs no
allocator. A culled transient must not disable sharing. The test compiler
gets deterministic input with a conservative default. Avoid fetching a
different global RHI during compile-only tests.

Separate three outcomes. Collapsed queues retain logical ordering and
local barriers. Independent queues in incompatible ownership domains
retain exclusive transfers. Only compatible independent queues can share.
A resource-specific restriction still wins, including Vulkan uniform
pages. Expose a portable guarantee for allocator-produced backings before
admitting a class with such restrictions. Do not downcast in RenderCore
or retry failed transition creation after recording starts.

### Exact read intervals

Each surviving buffer or texture aspect/mip/layer tracks a root with
the union, first and last **compiled** pass per pipeline and a derived
pipeline mask. Preserve declaration indices only for declarations and
capture. Do not conflate ComputeShaderRead with the async queue. A compute
pass may execute on graphics. Start with shader SRV pairs. Admit uniform
pairs only for supported buffer backings. TransferRead is legal in RHI
but does not by itself make a copy pass async eligible. Never synthesize
an unused access bit to pass the predicate.

Keep current same-queue merging for vertex, index, indirect and mixed
buffer reads. Once shared, recheck every extension against the complete
union, even a later same-queue read. End at writes, discard, managed
access, sentinels, incompatible flags/layouts or unsupported combinations.
Do not merge depth attachment access with shader reads by inference.
Handle adjacency before publishing intervals. If an exit requires an
unsupported join (including texture discard), or two shared states would
require All-to-All, keep the affected chain exclusive. Preserve ordinary
same-queue subchains during rejection. Never silently strip discard
intent, widen ranges or manufacture a dummy pass.

### Resource batches and execution edges

A compiled resource batch owns one source mask, destination mask, exact
Begin and End locations per participant and references to its ranges.
Use stable indices from producer and consumer lists into one plan-owned
batch. Keep preamble, epilogue and same-pipeline epilogue End explicit.
Group ranges only when masks, locations, flags and compatible barrier
semantics agree. Preserve single-owner local barriers and empty execution
edges. Remove superseded owner fields when consumers migrate.

Compute signal/wait boundaries from the endpoints before batching.
Project only required cross-queue relationships onto the submission DAG.
Neither a pair of reader endpoints nor their order in the pass array
implies an execution edge. Respect upload groups, raster intervals and
manual render passes. Split an interval if a required barrier would land
inside it. Preserve the existing empty-edge coverage rule using the actual
remote signal and wait. Never elide a resource transition. Count each
logical range once against transition budgets and guard participant storage.

Resolve backings and create one RHI transition at the first Begin. Keep
one execution-local handle until all participants have recorded. A fork
records one Begin and two Ends. A join records two Begins and one End,
even if the destination shares a submission with a source. Order operations
within the same location so that acquire precedes use and release follows
use. Ensure every Begin precedes an exclusive End in executor replay.
Mask a local barrier only after its replacement is determined. A pure
execution edge cannot assume responsibility for resource visibility.

### Lifetime and observability

Include preamble touches and final joins in allocation reachability.
Preamble users cannot be alias successors. Shared terminal reads must
join to graphics before publication, extraction, transient discard or
pool return, including pool-only resources with no published final access.
Do not schedule alias reuse until both queue prefixes and the join are
ordered. Respect detached recording lifetime and retirement sync points.

Capture one logical event per range with masks and participant locations.
Keep original declared fields, scheduled queues and actual physical
queues distinct. Check `RDGDiagnostics.cpp`, `RDGExecution.h`,
`RDGDiagnostics.h`, `RDGTests.cpp` and `RDGQualificationTests.cpp`.
Search Engine and Sandbox source and test roots again for changed symbols.
Do not present a shared interval as a single owner or fabricate an
additional graphics pass.

## Implementation Stages

### Stage 0: Audit compiler and execution contracts

- [x] Trace UE merging and placement, Durin hazard/culling, submission
  boundaries, resource lowering, alias reachability and capture.
- [x] Identify the late allocator decision, shared access shape restrictions,
  discard joins and same-queue fallback as gates. Confirm that
  `RenderContractTests` owns the native RDG correctness fixtures.

### Stage 1: Centralize RHI shared-read eligibility

- [x] Expose topology and exact access checks usable without physical
  resources. Route descriptor validation through the same rules. Preserve
  per-resource validation, join discard rejection and empty-edge semantics.
- [x] Test absent queues, equal IDs, missing metadata, ownership mismatch,
  disabled handoffs, both legal read pairs, transfer read and invalid
  unions in RHICommandListTests. Check VulkanRHIIntegrationTests.
  This stage must not change RDG scheduling.

### Stage 2: Resolve execution policy before barrier planning

- [x] After Stage 1 pass the execution environment through `Execute`,
  `Compile` and the test accessor. Move `BuildAllocationRequests` before
  `PrepareBarriers` once deferred buffers are finalized and lifetimes
  complete. Resolve the physical policy from this exact request list.
  Keep the logical plan on collapsed queues. Reuse one resolved policy
  in recording, diagnostics and resource planning.
- [x] Prove external-only, culled transient, missing allocator support,
  missing device and separate ownership cases in RenderContractTests.
  Extend `PassQueueInfoMatchesRecordedSubmissionsByHandle` and
  `PhysicalQueueSelectionLowersEachResolvedHandoffOnce`. Verify unchanged
  queue diagnostics and ordinary barriers before merging.

### Stage 3: Generalize transition participants

- [x] Migrate single-owner resource handoffs to plan-owned indexed batches,
  preamble/epilogue locations, capture and execution-local handles. Keep
  pairwise ordering separate. First prove equivalence for existing 1-to-1
  graphs with shared candidates disabled.
- [x] Test synthetic 1-to-2 and 2-to-1 recording with a counting RHI.
  Require one object per batch, exact pipeline calls, local fork End,
  no duplicate prologue, and no open transition after replay. Check
  RenderContractTests and RendererRDGAllocatorTests. Compile the affected
  RDGQualificationTests consumer without running timing qualification.

### Stage 4: Compile and activate shared read intervals

- [x] After Stages 2 and 3 build endpoints from retained uses, reject
  unsupported exits and emit barriers only at chain boundaries. Integrate
  coalescing, raster placement, submission reachability and fence coverage.
- [x] Integrate lifetime, preamble, epilogue and alias handling before
  enabling the production path. Exercise both declaration orders, alternating
  readers, culled readers, tracked imports, partial mips, disjoint layers,
  same access with different masks, mixed buffer unions, overwrite with
  discard, explicit reader dependencies, pool return and extraction.
- [x] In RenderContractTests compare captured barriers and recorded endpoints.
  Extend `ResourceHandoffRetainsLatestReaderOnEveryLogicalQueue` with the
  supported union case. Its existing compute-only access on both queues
  remains a negative control. Keep the same-queue merge, late join,
  coverage and overlap regressions. Verify allocator lifetime in
  RendererRDGAllocatorTests.

### Stage 5: Qualify execution and publish the contract

- [x] Add Vulkan graph readback with both readers contributing independently
  observable results before overwrite. Run VulkanRHIIntegrationTests and
  the affected RHI and graph targets with validation enabled and disabled.
  Cover threaded and inline execution, independent same-domain queues,
  different families and collapsed queues. Record actual topology and
  skips. A mock does not establish hardware coverage.
- [x] Verify no extra reader-to-reader dependency in capture and no premature
  alias reuse. Check legacy and synchronization2 barriers where available.
  Record policy, fixture, revision and results. Claim performance only after
  separate timing qualification.
- [x] Update the owning graph and RHI contracts, review the final diff and
  validate documentation. Keep unsupported hardware gates explicit.

Use the [build](../../../Agents/BuildAndRun.md) and [test](../../../Agents/Testing.md)
workflows. Reuse unchanged coverage. Keep the last working exclusive
compiler path until shared placement and lifetime checks pass together.

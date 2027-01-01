# RDG Pooled Resource Ownership Plan

Summary: Make RDG own logical lifetimes and physical reuse order, carry access state across ordinary pool owners, and remove pool commands from RHI translation.

Last reviewed: 2027-01-01

Status: Active
Completed:

## Current Status

Stages 2 and 3 landed together. Stage 4 Win64 Debug correctness and
foreground diagnostics are complete. Metal remains unverified on this
Windows host. Busy-host observations do not establish a timing gate. Checked
RDG recording scopes enforce logical declarations, including cached views
and deferred writers. RHI retains physical state across ordinary owners.
A raw native pointer that escapes recording has no logical owner identity.

Stage 4 evidence at `9cd59bd10a`, 2027-01-01. The local receipt under
`Build/Profiling/Tracy/stage4-9cd59bd10a` includes `report.md`, traces,
focus samples, probe snapshots, per-frame CSVs and Vulkan XML and logs.
Win64-Debug-DurinEditor ran Sandbox GrayboxStage15 at the default camera,
640 x 360 client area, unchanged frame policy and ten seconds of warm-up.
Three matched six-second captures per mode passed foreground checks.
Median / p95 tick intervals were 5.53 / 6.99 ms on and 4.19 / 5.48 ms off.
Median sync was 4.26 ms on (pipeline fence) and 3.04 ms off (render fence).
Serial replay averaged 3.48 / 2.51 ms per tick. Compile averaged
0.41 / 0.28 ms. No speedup against the historical build is inferred.

Across 4,090 complete diagnostic list cycles both modes had 61 lists,
11 parallel lists in runs of 3, 1, 3, 1, 2 and 1, six close jobs and
no pool-only or budget splits. The former six extra chains disappeared.
Tracked first use now restricts six previously parallel raster lists in
both modes. The scene had 18 ordinary reborrows, no graph-local ordinary
predecessors, five alias links, 22 slots, peak 11 occupied intervals,
10,649,545 logical pool bytes, 82 local and five final barriers and no
cross-queue waits. Intra-graph ordinary inheritance is covered separately
by tests. Temporary probes were removed, both modules rebuilt and the
restored executable recaptured.

On RTX 3090, driver 616.64, Vulkan 1.4.351, VulkanRHIIntegrationTests
(114) and VulkanQueueQualificationTests (13) passed in both modes.
This includes inline and threaded native splits, alias readbacks, timeline
and fence fallback. VulkanAsyncComputeQualificationTests passed the
graphics, same-family and dedicated variants with validation off.
No positive GPU overlap was observed. Metal still needs a supported host.

Stage 2 and 3 evidence on base `cf7718c7ea` plus this change,
Win64-Debug-DurinEditor. The incremental all build passed. The following
eight targets passed with default Debug validation and again in separate
processes with `DURIN_RHI_VALIDATION=off`: RHICommandListTests,
RHIResourceTransitionValidationTests, RHIResourceViewValidationTests,
RenderContractTests, RendererRDGAllocatorTests, VulkanRHIIntegrationTests,
EditorGridVulkanTests and VolumetricCloudVulkanTests. RDGQualificationTests,
VulkanQueueQualificationTests and GBufferQualificationTests built only.

Coverage includes disjoint mip inheritance across three owners, convergence
of an untouched mip, ordered reborrow, fixed and dynamic buffer writes,
extraction and tracked reimport, compute release before reuse, missing
producers and stale logical views with a shared native cache. Vulkan
compared pixels against the same expected bytes for independent, pooled and
aliased images across graphs. Existing cases cover abandoned reservations,
invalid preparation inputs, overlapping placement, exports, queue history
and deferred retirement. Removed pool command symbols were absent from
Engine and Sandbox source and tests. No Metal, foreground timing or
hardware-independent-queue qualification is claimed.

Stage 1 evidence on base `8568cea4be` plus this change, Win64-Debug-DurinEditor.
RenderContractTests, RendererRDGAllocatorTests, VulkanRHIIntegrationTests,
EditorGridVulkanTests and VolumetricCloudVulkanTests passed. Renderer,
Sandbox, RDGQualificationTests, VulkanQueueQualificationTests and
GBufferQualificationTests built. Qualification workloads were not run.
Coverage includes independent compute with and without explicit joins,
merged raster occupancy, alias chains, rejected roots, equal endpoints,
descriptor differences, reservation pressure and pending capture snapshots.
Final barrier emission now counts toward execution time. No performance
comparison or Metal qualification is claimed.

Stage 0 evidence on base `73aa228dfe` plus this change, Win64-Debug-DurinEditor.
RenderContractTests, RendererRDGAllocatorTests, VulkanRHIIntegrationTests,
EditorGridVulkanTests and VolumetricCloudVulkanTests passed. Renderer,
Sandbox, RDGQualificationTests, VulkanQueueQualificationTests and
GBufferQualificationTests built. Qualification workloads were not run.
Coverage includes sparse graph IDs, rejected aliases, ownership and export
boundaries, invalid bindings, dropping unused plans on workers and release
after pool destruction. No alternate allocator API remains in either project.
No Metal or performance qualification is claimed.

The state-source decision follows UE 5.8 ordinary resource ownership.
Within a graph, carry individual ranges through successive fixed owners.
At the graph boundary the terminal owner must converge all ranges to a
legal whole-resource epilogue state and publish it for ordered replay.
A canceled plan does not imply a publication. A renameable handle needs
generation resolution even if its ordinary slot is unchanged. Without explicit final access,
the terminal owner uses an actual access from its last pass. Replay resolves
an unpublished reborrow to `None`. No CPU snapshot of in-flight state is
required.

At `ce501721d0`, foreground Debug traces of Sandbox GrayboxStage15 showed
17 parallel lists in both modes. With validation enabled, six of eight extra
pool-only immediate lists separated adjacent parallel lists. Primary chains
rose from 7 to 13, each with a separate close. No budget split was observed.
The local investigation under `Build/Profiling/Tracy/probes-1959` includes
`splits.csv`, probe snapshots and captures. Re-establish the workload before
using those observations as a performance comparison.

## Goal

Follow the ownership and state continuity model of UE 5.8 pooled textures
and buffers. A pooled object can serve successive logical resources. An
alias allocation can serve distinct native objects. An imported resource
retains its external lifetime. Validation must observe the same physical
execution plan in either mode. Keep the existing translation scheduler,
command budget, frame fences and backend retirement mechanisms out of scope.
Binding validation and command translation costs can be measured separately.

## Contract changes

These decisions supersede the pool-specific parts of the current
[graph contract](../Runtime/Rendering/Pipeline/RenderGraph.md#transient-backing-aliasing),
[execution contract](../Runtime/Rendering/Pipeline/RenderGraphExecution.md#allocation-and-retirement)
and [RHI lifetime contract](../Runtime/Rendering/RHI/RHIResourceTransitions.md#transient-ownership-and-reuse)
as the corresponding implementations land. Keep current runtime documentation
accurate at each cutover. Remove obsolete APIs and tests for obsolete behavior
in the same change as their replacements. Do not introduce a compatibility
allocator, a legacy mode, or an executor exception for RDG commands.

| Owner | Decision |
| --- | --- |
| RDG compiler | Own liveness, content validity, queue order, physical occupancy bounds, logical ownership and the final access plan. |
| RenderCore allocator | Select compatible slots and reserve actual backing on the render thread. Return stable placement identities, backing, view caches and an owning reservation. Never choose barriers. |
| RDG execution | Bind the accepted placement once, record immutable work, publish requested outputs and release reservations after the last dependent recorder and publication. |
| RHI | Own physical generation, access, queue handoffs, validation replay and GPU retirement. Pool membership and logical owner changes are private to RenderCore. |

Replace the mutable input/output `FRDGAllocation` span with immutable
requests and a graph-owned resolved placement result. Each live internal
resource has exactly one result indexed by graph resource ID. Distinguish
independent objects, reusable ordinary objects and distinct alias objects.
Give ordinary reuse a graph-local slot identity. Give aliasing a separate
allocation identity and predecessor relation. Keep diagnostic IDs out of
correctness decisions. Derive ordinary predecessor and terminal ownership
once from actual slot assignments in acquisition order. Avoid independently
mutable previous and next maps. Imported resources bypass placement.

## Implementation Stages

### Stage 0: Replace the lifetime and allocator contracts

- [x] Define the new request, placement, reservation and ownership invariants
  in the owning headers first. Separate logical content validity from physical
  access state and allocation occupancy. Establish how an entry reports its
  initial state on first creation, reborrow and export. Give each invariant
  one authority. Update the affected documentation alongside the code.
- [x] Replace `AllocateResources` and its callers atomically across Engine and
  Sandbox. Audit the default pool, independent and CPU-backed allocators,
  Vulkan alias fixtures, renderer environment resources and extraction users.
  Remove alias-tail flags or index conventions made redundant by the result.
  Keep valid independent allocation and unsupported-device fallback as
  explicit placement outcomes. Reject missing, duplicate or incompatible
  results before any recorder can see them.
- [x] Verify that the reservation can outlive the allocator, workers never
  mutate pool state and cancellation releases uncommitted reservations.
  Coordinate the lifetime boundary with [asynchronous recording](RDGAsyncRecordingAndDestruction.md).
  Exit with all allocator implementations migrated and no second API.

### Stage 1: Separate scheduling constraints from final barriers

- [x] After Stage 0, split `PrepareExecutionPlan` into logical use analysis,
  schedule and occupancy constraints, resolved placement, then physical
  barrier emission. Move placement resolution ahead of final barrier creation.
  Keep culling, undefined-read checks and queue policy independent of reuse.
- [x] Compute conservative inclusive windows from merged raster intervals,
  uploads, split begin/end, graphics forks and joins, final access and
  extraction. Prove all prior uses happen before reuse on the actual queue
  timelines. An incomparable async use disqualifies that reuse. Freeze legal
  boundaries before allocation. Require final barriers to fit those bounds.
  Decline an unprovable pairing before committing it. Never iterate allocation
  and barrier generation until they happen to agree.
- [x] Resolve backend alias refusal before deriving owner links. Run the
  ordinary slot selection on the actual fallback objects. Test equal endpoints,
  descriptor and clear-value mismatch, overlapping queues, raster merging,
  declined aliasing and exhausted reservations. Exit with deterministic
  placements and no late replacement in `PrepareResources`.

### Stage 2: Carry physical state through ordinary owners

- [x] After Stage 1, process each ordinary slot in legal order. Carry the
  predecessor's last access, owning queue and outstanding dependencies for
  every texture aspect, mip and layer, and for the whole buffer backing.
  Carry untouched ranges through intermediate owners. Keep a logical
  resource's initialized ranges independent, including Load and partial writes.
- [x] Reconcile the previous last use with the successor's first use. Omit
  redundant terminal transitions only for internal owners with no publication
  obligation. Preserve same-access write hazards, UAV ordering, queue release
  and acquire, and any required memory or layout dependency. No open split
  may cross an unaccounted owner change. Preserve distinct alias generations,
  alias barriers and native discard semantics.
- [x] Establish cross-graph continuity on the ordered submission timeline.
  Converge all ranges at the terminal owner, publish whole-resource
  access and resolve tracked state at replay. Never read stale GPU completion state or publish speculative CPU
  state. Return outstanding compute ownership before general pool reuse.
  Export detaches the slot, prevents another borrow and publishes final access
  for all ranges. Unordered consumers require explicit synchronization.
- [x] Cut over the validation model in Stage 3 in the same integration change
  as enabling state inheritance. The existing acquire reset cannot coexist
  with inherited physical state. Prove A to B to C reuse with disjoint mips,
  buffer read/write changes, extraction and reimport, and invalid reads of
  predecessor contents. Compare output against independent backing.

### Stage 3: Retire pool-specific RHI validation

- [x] With Stage 2, move logical use, stale-owner and export checks to RDG
  declarations and recording scopes. Validate the logical owner at access
  and binding boundaries, including cached views and deferred writers.
  Do not infer a logical owner from a raw shared RHI pointer. For escaping
  handles require explicit extraction or an owner-scoped reference.
- [x] Remove `EPoolEvent`, `ValidatePoolEvent`, `FPoolEventCommand`,
  `RecordValidationPoolEvent`, RDG pool event arrays and the pool branch of
  `FTransientLifetime`. Keep generation checks, resource access validation,
  split transitions, queue dependencies and alias occupancy in ordered RHI
  replay. Ordinary reuse never resets the physical tracker. Do not synthesize
  a GPU command, submission or translation boundary to carry diagnostics.
- [x] Replace pool-command expectations from the
  [validation plan](RHIValidationArchitecture.md) with observable owner and
  physical safety checks. Document the removal of raw-RHI pool-return
  diagnostics and the replacement coverage. Prove rejection of stale logical
  views, premature reuse, invalid exports and wrong-queue access. Verify
  cancellation, failed preparation, publication and retirement independently.
  Exit with a clean symbol search across all workspace projects.

### Stage 4: Qualify correctness and translation behavior

- [ ] After the joint cutover, follow the [build](../Agents/BuildAndRun.md)
  and [test](../Agents/Testing.md) workflows. Cover RenderCore graph, buffer,
  transition and allocator suites, RHI command and validation cases, renderer
  consumers, Vulkan transition, alias and image readbacks, plus affected
  Metal consumers on a supported host. Exercise threaded and inline replay,
  validation on and off, graphics fallback and independent queues. Record
  unavailable platform evidence explicitly. Confirm no output differences
  attributable to reuse or validation on defined pixels and readbacks.
- [x] Reproduce foreground Win64 Debug Sandbox with fixed viewport, camera,
  frame limits and warm-up. Compare matched validation modes on the same
  revision and use the [performance protocol](../Development/Build/RenderingPerformanceBaseline.md)
  for performance claims. Record actual owner links, barriers, queue waits,
  pool bytes, peak occupancy, compile cost, translate runs, close jobs,
  serial replay, frame median and p95. Keep raw evidence in Build.
- [x] Require zero pool-only immediate lists and zero splits caused by pool
  validation. For identical placement and workload compare ordered run
  boundaries across modes. Seven chains and roughly fourteen tasks are
  historical reference values for GrayboxStage15. Explain any change in
  actual work or timing rather than freezing scheduler counts in tests.
  Remove probes, verify the restored build and migrate lasting contracts.

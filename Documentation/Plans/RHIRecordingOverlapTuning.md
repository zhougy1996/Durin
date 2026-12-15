# RHI Recording Overlap Tuning Plan

Summary: Measure recording and translation overlap, renderer waits and Vulkan allocation costs after P14, then retain only changes with reproducible end-to-end benefit.

Last reviewed: 2026-12-16

Status: Active
Completed:

## Current Status

[P14](RHIPlatformCommandSubmission.md) closed at `4b358b6d1`. The
[roadmap](../Roadmaps/RHICommandRecordingAndTranslation.md) now admits
measurement for P15. Stage 0 is next. No new samples or optimization
decisions exist yet. Keep the 256-command default and existing ownership
until the evidence gates below pass.

## Goal

Find what delays the two-view renderer call. Quantify how much recording
runs alongside translation, which joins delay consumers and which Vulkan
costs are exposed on that path. A documented decision to keep the current
implementation is a valid outcome. Preserve P9–P14 publication, per-list
release, translation eligibility, child continuation and submission order.

## Evidence and reference points

The [P8 receipt](../Development/Build/RenderingPerformanceBaselineReceipt20261215P8.md)
measured **ordinary replay against other ordinary replay** in 357 of 360
automatic calls, covering 13.51% of active replay time. It reported ten
primary contexts, 24 descriptor pools, 282 native descriptor allocations
and seven native submits per call. Whole-call timing included readbacks
and varied substantially. These are diagnostic reference values. They do
not measure recording overlap or establish a speedup threshold.
[P6](../Development/Build/RenderingPerformanceBaselineReceipt20261215.md)
also found insufficient evidence for context pooling.

Local UE 5.8 under `D:/Programs/UE_5.8/Engine/Source/Runtime` separates
these decisions.

- `Renderer/Private/SceneRendering.cpp` (937–950) hands off the queued
  lists outside the pass. `RHI/Private/RHICommandList.cpp` (1741–1751)
  submits them with `None`. Compare the time of publication with the first
  actual consumer of CPU results. Durin must preserve borrowed draw inputs.
- `RHI/Private/RHICommandList.cpp` (849–913, 1320–1411) separates grouping
  from ordered collection. Check ready work and barriers before changing
  the budget or the scheduler.
- `VulkanRHI/Private/VulkanCommands.cpp` (938–942) constructs a context.
  `VulkanSubmission.cpp` (257–291) deletes non-immediate contexts after
  finalization. `VulkanPendingState.cpp` (264–287) reuses descriptor pool
  containers. `VulkanSubmission.cpp` (637–650) releases them on payload
  completion. Evaluate the two lifetimes separately.

## Measurement contract

Follow the [rendering baseline](../Development/Build/RenderingPerformanceBaseline.md)
and [quiet-lane rules](../Development/Build/NativeTestQualification.md#performance-qualification-and-concurrent-agents).
Use Win64 Release DurinEditor, threaded Vulkan, eight workers, graphics-only
queue policy, warm caches, validation and capture off. Record the actual
adapter, driver, SDK, build flags, compiler, revision, execution options
and load. P8 had Tracy compiled in. Label such repeats diagnostic. Use
Tracy-off matched builds and an exclusive quiet window for decisions.

Use `StaticMeshRenderPreparationVulkanTests` and
`FMaterialCustomDataVulkanTests.StableInstancesMatchDynamicMaterialsAcrossPassesAndGPUGrouping`.
Preserve the lit retained scene, two 192 × 192 views, 64 GBuffer draws,
`EReadback::NoShadow`, pixel and GBuffer comparisons and draw assertions.
Time one complete `Render` call including its normal readbacks. Exclude
fixture setup, assertions and report writing. Report renderer work before
readback and the readback tail separately where the boundary is observable.

Hold mesh recording parallel. Alternate forced serial translation and
automatic translation at budget 256, rotating first policy by round and run.
Use three runs, each with 30 warmups and 120 measured calls per policy.
Report each run and the pooled median and nearest-rank p95. Use the serial
recording reference for correctness. Compare optimization candidates against
unchanged **automatic** P14 with identical instrumentation and alternating
reference/candidate order. Keep policy comparisons separate.

### Attribution

Use a single monotonic clock and per-call IDs for view, pass, list role,
chain and worker. Store timestamps in preallocated independent slots.
Aggregate after existing completion points. Avoid per-command logging,
extra drains, locks in draw loops and instrumentation that retains lists.
Never sum concurrent spans as elapsed time. Report inclusive work separately
from exclusive time and count missing, overflowed or dropped samples.

| Question | Instrumentation and output |
| --- | --- |
| Is work ready? | In `RDGExecution.cpp` and `MeshDrawCommandInstancing.cpp`, sample enqueue, recording body, finish/publication, prerequisite readiness and first translation. Label queued delay, PSO delay and ready-to-start delay separately. |
| What overlaps? | In `RHICommandList.cpp`, time `List.Execute()` per list. Separate serial, ordinary independent and child work. Track acquisition nested in lazy replay and report replay with that time removed as well. Record chain close, ordered handoff and submit separately. |
| Where does the renderer wait? | Split complete-pass insertion, dispatch eligibility, the subsequent task waits, already-open-pass `Dispatch`, output merge and RDG `RetireWave`. Record unfinished tasks at entry, last producer completion and first result use. Break out render-local task service during waits where observable. Wall time inside a wait is an upper bound on idle time. |
| What does Vulkan allocate? | Time `AcquireContext` misses, primary and child factories, constructors, command pool leases, finalization and destruction. Count contexts and lists per chain. In `VulkanPendingState.cpp` and `VulkanDescriptorSets.cpp`, separate private and global pools, native create/reset/destroy, set allocation calls and sets, descriptor writes, capacity and occupancy. Report counts per call and time per operation. |
| What survives? | Track live command blocks, GPU leases, outstanding pool capacity and peak retained bytes across calls and drain. Count P14 local seals, payloads and native queue submits independently. Check delayed GPU completion separately from timed calls. |

For each call, merge recording intervals into R and translation intervals
into T. Report intersection duration, intersection / duration(R) and
intersection / duration(T), separately for primary and child translation.
Use different threads for simultaneous work and report same-pass versus
cross-pass overlap. For P8 continuity also sweep ordinary replay endpoints
for time with at least two active lists divided by time with at least one.
Use half-open intervals, aggregate by summed durations and count calls
with overlap. Report undefined ratios for empty denominators. Include
synthetic disjoint, nested, touching, concurrent and empty interval checks.

## Implementation Stages

### Stage 0: Restore the workload and establish measurement noise

- [ ] Inspect the current fixture and freeze a reproducible opt-in loop.
  `DURIN_PROFILE_GBUFFER_TRANSLATION=grouping` currently compares split
  and default budgets for 21 samples after three warmups. P8 removed its
  diagnostic counters. Restore the paired protocol without changing routine
  test behavior. Reuse `FRHIRenderPassTranslationProbe` with drained
  installation and removal. Its primary entry callback alone has no end time.
- [ ] Verify the scene, worker count, pass and list counts, output equality
  and forced-serial control. Explain drift from P8 before interpreting it.
  Check the normal readback path and any diagnostic mode that changes
  dispatch or eligibility.
- [ ] Run unchanged automatic against itself with alternating labels to
  quantify median and p95 variation. Freeze a noise allowance per metric
  from the largest absolute paired run delta before evaluating candidates.
  Compare light timers with detailed probes on the same workload.

Exit with reproducible inputs, a probe overhead estimate and an authority
label. A busy lane permits diagnosis only. Repeat unstable controls before
setting acceptance bounds.

### Stage 1: Attribute recording, replay and allocation costs

Depends on Stage 0.

- [ ] Implement the interval and counter collection above. Reuse P12 storage
  probes and Vulkan memory statistics. Keep temporary instrumentation
  outside production hot paths when disabled. Test interval reduction and
  reconcile list, context, pool and submit counts against backend totals.
- [ ] Run the paired baseline. Measure both renderer join paths, including
  the complete-pass wait after `InsertRecordingPass` that the existing
  `Renderer.ParallelDraw.Join` scope misses. Separate RDG release waits
  and outstanding producer waits. Check whether publication actually
  enables dispatch while other recorders run.
- [ ] Rank costs by exposed time on slow and typical calls. Trace a slow
  call back to its blocking dependency. Use a separate binding-heavy
  control, delayed recorder or cold PSO, and delayed GPU retirement when
  needed to distinguish allocation, dependency and retention effects.

Exit with a per-run table, overlap denominators, wait attribution and
a disposition for each candidate below. If a cost is hidden by parallel
work or falls inside control variation, defer the corresponding change.

### Stage 2: Test the smallest supported change

Depends on Stage 1. Select one cause at a time. Record the hypothesis,
expected counter change, lifetime boundary and rejection condition before
editing runtime code. Skip implementation if no candidate qualifies.

| Evidence | First experiment and safety condition |
| --- | --- |
| Renderer join delays unrelated ready work | Move the join only to the first required CPU consumer. Preserve stack-owned outputs, borrowed scene data, ordered statistics, failure drain and render-local progress. Keep already-open pass rules. |
| Many short chains expose setup cost | Try grouping compatible fullscreen work inside existing RDG dependency and prologue boundaries first. Preserve barriers, queue waits, PSO readiness, mutation fences and early prefix progress. Compare a budget sweep only if chain length explains the loss. |
| Private pool creation remains exposed | Try bounded reuse by compatible descriptor requirements after GPU retirement. Track reset cost, retained bytes, cancellation, quarantine and shutdown. Keep live pools exclusive to their encoder. |
| Context construction itself remains exposed | Isolate command pool leasing and descriptor setup first. Consider reuse only with a complete reset and measured incremental gain beyond simpler grouping. Reject stale state or cross-worker ownership. |

- [ ] Compare one change with the matched automatic reference. Require
  the predicted counter movement and a whole-call median gain beyond the
  frozen noise allowance in all three paired runs. Reject p95 regression
  beyond its allowance, increased native submits, extra waits, output
  differences or unexplained growth in retained resources.
- [ ] Confirm any gain with detailed probes disabled. Remove losing
  prototypes and temporary switches. Record why rejected candidates
  were deferred. Do not introduce a production tuning system.

Exit with a reproducible winner or explicit deferral. Overlap alone cannot
justify a change. Inconclusive timing leaves the production path unchanged.

### Stage 3: Validate and close the roadmap

Depends on Stage 2, including a documented no-change result.

- [ ] Follow the [build](../Agents/BuildAndRun.md) and
  [test](../Agents/Testing.md) workflows. Validate affected RHI, RDG,
  renderer and Vulkan consumers for the retained changes. Cover delayed
  publication, serial fallback, failure cleanup, GPU retirement and
  mixed queues when the corresponding path changes.
- [ ] Preserve retrievable raw samples, logs and XML under ignored
  `Build/` or CI artifacts. Record commands, revisions, authority,
  sample counts, exclusions and normalized results in a new receipt beside
  the P8 receipt. Preserve enough fixture code to repeat the measurement.
- [ ] Update implemented contracts where behavior changed. Record the
  decision for each candidate in this plan and the P15 disposition on
  the roadmap. Verify all roadmap exit conditions and validate documents
  and lifecycle status before closing.

Exit with reproducible evidence, no unowned diagnostics and no unresolved
required roadmap gate. Keep any remaining platform limitations visible.

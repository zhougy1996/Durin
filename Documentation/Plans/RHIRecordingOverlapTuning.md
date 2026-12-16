# RHI Recording Overlap Tuning Plan

Summary: Trace recording, translation and ordered handoff dependencies on an unchanged baseline and gate optional tuning on reproducible whole-call gains.

Last reviewed: 2026-12-16

Status: Active
Completed:

## Current Status

[P14](Archive/2026-12/RHIPlatformCommandSubmission.md) closed at `4b358b6d1`. Stages 0 and 1 are complete for
diagnostic attribution. See [Stage 1 results](#stage-1-results). The
machine was busy. Timing qualification remains open before any tuning.
[P15.5 RenderTracing](Archive/2026-12/RenderTracing.md) replaced the temporary probes.
[P16](Archive/2026-12/RHIResourceStatePlanning.md) retains the
unchanged behavior reference. Stage 2 has not started and does not gate
the tracing migration.

## Goal

Explain when ready work can actually run and which delays reach the
two-view renderer call. Separate production, eligibility, chain grouping,
state dependencies, ordered collection and backend costs. Attribution is
required. Tuning is optional and cannot veto architectural work on the
[roadmap](../Roadmaps/RHICommandRecordingAndTranslation.md).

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

Local UE 5.8 under `Engine/Source/Runtime` (CL 53629095) separates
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
- In `RHI/Private/RHICommandList.cpp` (913–960), distinguish prior
  translate jobs, parent and child prerequisites, `LastMutate` and the
  capability-dependent `LastClose`. Compare the same submission scope.
  UE Vulkan parallel execution also depends on the device and RHI thread
  setting (`VulkanRHI/Private/VulkanRHI.cpp`, 956–965).

A separate machine's editor trace reported seven worker replay zones per
cycle with negligible overlap and serial slices of 71, 36 and 54 commands.
Use those as search hints only. A replay zone covers one list and a serial
slice can cover multiple lists. Neither identifies a job, pass or cause.
Keep editor frame observations separate from the two-view fixture.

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

### Translation dependency trace

Use the existing zones and opt-in probe. Extend the per-call records with
submission, run, chain, job slice and list ordinals, plus producer and pass
IDs where available. Use a range or explicit unknown for many-to-one or
unmapped slices. Keep IDs valid after list retirement. No per-command or
per-barrier zones.

| Boundary in `RHICommandList.cpp` | Required distinction |
| --- | --- |
| `TrackCommand` and `CanTranslate` | Capture the first serial restriction, work kind, scope and backend decision. Separate ordinary transitions from uploads, reads, presentation, explicit fences, unsupported bindings and compute. |
| `BindMutation` and replay | Count recorded mutation marks separately from effective fences. Identify the last visible mutation in each serial run, its source list, signal time and actual consumers. Distinguish frame start and previous close from a transition. |
| `Publish` and `TranslateSlice` | Report commands and lists per chain, split reason, enqueue, gate satisfaction, start and finish. One pipe can serialize multiple slices. A list replay span is only part of a job. |
| `TranslateSerial` and `Collect` | Link serial slices to preceding handoff, parent begin, child completion, local seal, ordered enqueue and native submit. Separate callback time from time blocked behind a missing prefix. |

Reconstruct each delayed job from its latest satisfied prerequisite,
including prior work on its pipe. Record ties or unresolved edges. Split
time before readiness from runnable queue delay. Report ready and running
independent chain counts over time, peaks and time with at least two
running on different threads. Reconcile replay counts and duration unions
by role. Never infer a fence wait from adjacent timestamps alone.

For a matching editor capture, map the largest serial slices to pass ranges,
command categories and nested submit time. Correlate frame IDs with GT
fences only if available. Report missing mappings. Do not assign passes by
command count or infer saved frame time from summed worker durations.

## Implementation Stages

### Stage 0: Restore the workload and establish measurement noise

- [x] Inspect the current fixture and freeze a reproducible opt-in loop.
  `DURIN_PROFILE_GBUFFER_TRANSLATION=grouping` currently compares split
  and default budgets for 21 samples after three warmups. P8 removed its
  diagnostic counters. Restore the paired protocol without changing routine
  test behavior. Reuse `FRHIRenderPassTranslationProbe` with drained
  installation and removal. Its primary entry callback alone has no end time.
- [x] Verify the scene, worker count, pass and list counts, output equality
  and forced-serial control. Explain drift from P8 before interpreting it.
  Check the normal readback path and any diagnostic mode that changes
  dispatch or eligibility.
- [x] Run unchanged automatic against itself with alternating labels to
  quantify median and p95 variation. Record observed variation per metric
  from the largest absolute paired run delta. Freeze allowances only on a quiet lane.
  Compare light timers with detailed probes on the same workload.

Exit with reproducible inputs, a probe overhead estimate and an authority
label. A busy lane permits diagnosis only. Repeat unstable controls before
setting acceptance bounds.

### Stage 1: Attribute recording, replay and allocation costs

Depends on Stage 0.

- [x] Implement the interval and counter collection above. Reuse P12 storage
  probes and Vulkan memory statistics. Keep temporary instrumentation
  outside production hot paths when disabled. Test interval reduction and
  reconcile list, context, pool and submit counts against backend totals.
- [x] Verify the trace with deterministic controls. Compare two eligible
  lists in one chain with forced separate chains, then insert an ordinary
  transition and a non-transition mutation separately. Delay one producer
  and one handoff in separate trials. Check the reported blocking edge,
  including an already-signalled fence and an unused mutation. Keep these
  diagnostic controls outside timed samples.
- [x] Run the paired baseline. Measure both renderer join paths, including
  the complete-pass wait after `InsertRecordingPass` that the existing
  `Renderer.ParallelDraw.Join` scope misses. Separate RDG release waits
  and outstanding producer waits. Check whether publication actually
  enables dispatch while other recorders run.
- [x] Rank costs by exposed time on slow and typical calls. Trace a slow
  call back to its blocking dependency. Use a separate binding-heavy
  control, delayed recorder or cold PSO, and delayed GPU retirement when
  needed to distinguish allocation, dependency and retention effects.

- [x] Hand P16 a retrievable reference with revision, fixture, probe mode,
  raw intervals, serial causes, effective fence consumers and submission
  counts. Mark unresolved attribution explicitly. Route state dependencies
  to P16–P17, pass placement to P18, handoff stalls to P19 and unsupported
  compute to P20. Keep structural changes outside P15 tuning trials.

Exit with a per-run table, overlap denominators, wait attribution and
a disposition for each candidate below. If a cost is hidden by parallel
work or falls inside control variation, defer the corresponding change.

### Stage 1 results

**Diagnostic only, 2026-12-16.** Tested `5785c115f` plus this change's
diagnostic sources. No scheduling, barrier, admission, frame-depth or
default-budget change. CPU load was high and variable. No quiet-lane
threshold, speedup, regression or production tuning decision follows.

#### Reproduction and evidence

UE 5.8 `RHI/Public/RenderTracing.h` and `RHI/Private/RHITracing.cpp`
use typed events, RDG/list/translation/submission channel masks and a
compile-time exclusion for Shipping. For current measurements use the
[RenderTracing fixture and reader](../Development/Build/Profiling.md#rendertracing).
The commands below reproduce the retired fixture only at `6c34ea5eb`.
Both original arms paid the inactive sink checks and storage costs.
The light/detailed comparison measures capture overhead only.

Use `Win64-Release-DurinEditor`, MSVC 19.44.35219, `/O2 /Ob2`, Tracy on
without capture, Vulkan SDK 1.3.296.0, GTX 1060 6GB, driver `0x91908000`,
API 1.4.312, graphics and compute both (0,0), threaded RHI, eight workers,
default validation settings and no async compute. The original grouping
smoke passed before instrumentation. For a repeat use a fresh existing
output directory in place of `Build/P15/final`. The fixture replaces
`calls.csv` and `events.csv` in that directory.

```powershell
$env:DURIN_PROFILE_GBUFFER_TRANSLATION = 'trace'
$env:DURIN_P15_OUTPUT = (Resolve-Path 'Build/P15/final').Path
.\DevTool.bat test StaticMeshRenderPreparationVulkanTests FMaterialCustomDataVulkanTests.StableInstancesMatchDynamicMaterialsAcrossPassesAndGPUGrouping --preset Win64-Release-DurinEditor --timeout 1200 --report
if ($LASTEXITCODE) { throw $LASTEXITCODE }
python Engine/Tests/Native/EngineTests/Scripts/SummarizeTranslation.py Build/P15/final
if ($LASTEXITCODE) { throw $LASTEXITCODE }
```

Raw inputs and derived `summary.csv` and `jobs.csv` are local under
`Build/P15/final/`. Logs are `Build/P15/{before,finaltrace,rhi,thread,join}.log`.
The raw CSV SHA-256 prefixes are `d8f3c797cb83e5e6` (calls) and
`5756b11d60850b3e` (events). Pixel and GBuffer equality, 64 draws and eight children
were checked outside the timed renderer call.
All 2,904 measured calls passed. Trial order is fixed. Alternate policies
within a trial only. The overhead control captures into slots without
formatting events. The reducer checks dropped records, task pairing,
context counts, chain closure and synthetic interval boundaries.

Whole-call median/p95 in ms. Each cell represents 120 samples after 30
warmups per label and run. The split diagnostic used just 12 per label
after 30 warmups. Comparable inputs are adjacent rows within one trial.

| Trial and policy | Run 1 | Run 2 | Run 3 | Pooled |
| --- | --- | --- | --- | --- |
| Noise A | 19.833/28.532 | 19.525/30.814 | 19.266/26.886 | 19.493/29.028 |
| Noise B | 19.552/31.185 | 19.578/35.919 | 19.205/27.056 | 19.441/32.150 |
| Light | 20.271/38.492 | 20.405/33.752 | 19.473/29.568 | 20.009/32.764 |
| Detailed | 20.344/31.564 | 20.420/36.267 | 19.666/27.823 | 20.131/32.598 |
| Forced serial | 19.809/39.410 | 17.128/31.831 | 13.450/17.147 | 17.024/31.831 |
| Automatic | 22.555/38.389 | 19.274/25.813 | 14.737/20.424 | 19.366/28.154 |
| Two renders | 11.603/13.123 | 11.489/13.371 | 11.616/13.186 | 11.591/13.269 |
| First ready | 7.813/9.633 | 7.770/9.588 | 7.880/9.239 | 7.817/9.609 |

The largest A/A deltas were 0.281 ms median and 5.105 ms p95. Detailed
minus light pooled median was +0.122 ms. These observed differences
describe noisy controls only. Repeat without Tracy on a quiet lane before
Stage 2. P16 can use the dependency evidence now.

#### What actually blocked translation

- In 360 automatic calls, each `Render` ran `WarmupView` and the captured
  family separately. Each render queued five ordinary lists. Cascade0
  (141 commands) and AO Select (10) shared the first chain. Evaluate,
  FilterHorizontal and FilterVertical had one chain each. Eight GBuffer
  children shared a separate parent-gated chain. All 360 calls peaked
  at one active translation job. Exclude empty close slices from list
  counts. P8's overlap percentage does not reproduce on this revision.
- Across 2,880 ordinary chains, all first slices named a texture mutation
  task ID. 2,530 (87.8%) were unsignalled at enqueue, 350 already ready.
  Of the serial runs producing those gates, 2,519 encountered an unfinished
  submit-pipe predecessor. These conditions can overlap. The executor
  binds 21 effective fences from 59 marks per call. Only eight feed
  ordinary chains. Treating every transition as a stall overcounts.
- For blocked first slices, 97.3% of summed enqueue-to-start intervals
  preceded the signal marker. This includes earlier work and owner waits.
  It is neither the cost of executing barriers nor recoverable wall time.
  The marker immediately precedes `Trigger`. The residual includes wake-up,
  preemption and queue service. Report unresolved parent and submission
  gates separately. No assumption about OS scheduling is required.
- Median call 1763 shows the sequence. Texture fence 419593 signalled at
  6.590 ms. Shadow and Select began at 6.624 and 7.346. Handoff occurred at
  7.546, serial replay resumed at 7.552, fence 419597 signalled at 7.596
  and Evaluate began at 7.630. A later AO stage consumes earlier output
  (`AmbientOcclusionRendering.cpp`). Preserve GPU ordering when changing
  CPU eligibility.
- Slow call 1486 took 63.777 ms including 36.204 ms in final color readback.
  The captured render returned at 17.534 ms. Dispatch resumed at 40.911 ms,
  fence 362738 signalled at 41.061 ms and the job entered at 48.580 ms.
  The post-signal gap alone was 7.519 ms. The trace cannot attribute all
  of this to CPU scheduling, GPU work or a specific PSO.
- At budget −1 all 12 split calls exhibited primary overlap (18.28% of
  active ordinary replay) and child overlap reached 84.19%. Default
  overlap was zero. Chains rose from 10 to 26, pool creates from 22 to 36,
  descriptor allocations from 283 to 297 and native submits stayed at seven.
  The eight ordinary gate groups remained. Splitting exposes the first
  pair and children without resolving the remaining AO dependencies.
- In the first-ready control all 360 calls used one attempt, no warmup
  render, five ordinary lists, eight children, four primary chains and
  seven submits. Of 1,440 first slices, 1,086 encountered pending texture
  fences. Peak concurrency remained one. Prefer this separate control for
  steady-state attribution. Keep the two-render series for P8 comparison.
  Retain pending-resource retries and isolate temporal history for stateful
  views. No evidence here supports removing all warmups.

#### Joins, allocation and follow-up

In automatic calls the recording union was 703.090 ms. It intersected
ordinary replay for 7.298 ms in 47 calls (1.04% of recording, 0.91% of
805.808 ms active primary replay). All observed intersections were across
passes. Child replay covered 476.720 ms with zero recording overlap.
There were no recorded list dispatch prerequisites at finish. Publication
and pipe waits still exist. The complete-pass renderer join saw 15.61
unfinished tasks across two joins on average. No outstanding producer
wait callback fired. Join durations include render-local service.

| Mean per automatic call, ms | Run 1 | Run 2 | Run 3 |
| --- | --- | --- | --- |
| Ordinary list replay | 2.626 | 2.369 | 1.720 |
| Child list replay | 1.594 | 1.386 | 0.993 |
| Serial list replay | 1.598 | 1.572 | 1.344 |
| Complete-pass join | 1.186 | 1.084 | 0.969 |
| RDG retire | 0.936 | 0.828 | 0.603 |
| Final readback | 3.557 | 2.648 | 1.994 |

These spans overlap. Ordinary replay excluding nested acquisition totaled
731.912 ms. Each automatic call acquired eight primary and two child
contexts, handed off eight primaries, entered local finalize 16 times,
submitted 23 payloads in seven queue calls, created and destroyed 22 private
pools and allocated 283 sets with 1,663 writes. Mean acquisition was
260 µs, allocation 318 µs and pool creation 207 µs, inclusive of nested
work. The descriptor value cache was 75/8192. Live allocation bytes
stayed at 36,789,392 with 24 pending retirements at the sampling boundary.
19,437 observed command blocks were allocated and released. These counts
do not establish peak GPU lease bytes or time spent idle inside joins.

Release controls passed 199 `RHICommandListTests` and 14 `RHIThreadTests`.
`OrdinaryPrimaryJobsCloseBeforeSerialBoundaries` covers budgets, delayed
publication, a blocked owner, explicit mutation and a held transition on
a buffer unrelated to the following copy. The copy waits for release but
can enter before the serial suffix finishes. GPU retention and command
retirement are checked separately in the RHI suite. The cold
`RendererSceneContractTests` case
`FGPUSceneTests.ColdParallelDrawRecordingMatchesSerialRangesSourcesAndCounters`
with `DURIN_P15_OUTPUT` set observed two pending tasks at both complete and
open joins (154.9 and 81.0 µs in one control). Only complete joins occurred
in the Vulkan fixture. No editor trace was replayed on this machine.

Proceed with P16 input proof and P17 eligibility. Revisit P18 placement
before relaxing owner waits. Defer grouping changes, join movement, pool
or context reuse and compute expansion. The split trial raised allocation
counts, joins service real results and two compute dispatches per call
alone do not establish exposed compute cost. No Stage 2 change was tried.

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

### Stage 3: Validate and hand off the baseline

Depends on Stage 2, including a documented no-change result.

- [ ] Follow the [build](../Agents/BuildAndRun.md) and
  [test](../Agents/Testing.md) workflows. Validate affected RHI, RDG,
  renderer and Vulkan consumers for the retained changes. Cover delayed
  publication, serial fallback, failure cleanup, GPU retirement and
  mixed queues when the corresponding path changes.
- [ ] Preserve retrievable raw samples, logs and XML under ignored
  `Build/` or CI artifacts. Record commands, revisions, authority,
  sample counts, exclusions and normalized results in a new receipt beside
  the P8 receipt. Preserve the workload and controls through P15.5.
  Reproduce historical CSV output from the pinned revision only.
- [ ] Update implemented contracts where behavior changed. Record the
  decision for each candidate in this plan and the P15 disposition on
  the roadmap. Validate documents and lifecycle status. Keep the roadmap open
  for P16 and subsequent milestones.

Exit with reproducible evidence, a linked handoff and no unowned diagnostics.
Keep any remaining platform limitations visible.

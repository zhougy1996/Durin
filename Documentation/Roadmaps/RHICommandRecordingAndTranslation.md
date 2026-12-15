# RHI Command Recording and Translation Roadmap

Summary: Reduce command recording overhead, retire CPU commands independently of GPU work, and share ordered translation scheduling across ordinary lists and render-pass children.

Last reviewed: 2026-12-16

Status: Active
Completed:

## Current Status

Reopened after P8 for the UE 5.8 comparison. P0 through P8 retain their
completion evidence. [RHI Recording and Dispatch Contracts](../Plans/RHIRecordingAndDispatchContracts.md)
(P9) is complete. Producer waits cover dispatched children without holding
back early translation. Exact command and draw reads now distinguish polling
from waiting. [RHI Command List Publication](../Plans/RHICommandListPublication.md)
(P10) is complete. The executor owns stable lists while producers finish or
cancel through one writer contract. [RHI Parallel Pass Continuation](../Plans/RHIParallelPassContinuation.md)
(P11) is complete. Continuations own their encoder handoff and pass results.
Tests release prefixes before serial and independent children run.
[RHI Command List Retirement](../Plans/RHIListRetirement.md) (P12) is complete.
Translation releases each list and its blocks before chain close. The
paced Debug fixture reduced peak live block bytes by 87.6%. Recording
everything before dispatch left the peak unchanged. [RHI Translation Eligibility](../Plans/RHITranslationEligibility.md)
(P13) is complete. Ordered dispatch resolves translation once per list or
child group. [RHI Platform Command Submission](../Plans/RHIPlatformCommandSubmission.md)
(P14) is complete. The replay owner hands serial and independent batches
to the same backend submission owner. The matched Vulkan copy workload
retained four payloads in one native submission group.
[RHI Recording Overlap Tuning](../Plans/RHIRecordingOverlapTuning.md)
(P15) is active for measurement. Runtime changes depend on fresh evidence
of exposed cost and reproducible whole-call benefit.

[RHI Command Storage](../Plans/RHICommandStorage.md) (P0) is complete.
The Win64 small-command sample used two linear blocks instead of four.
Frame time and peak memory remain unmeasured.
[RHI Command Payloads](../Plans/RHICommandPayloads.md) (P1) is complete.
Ordinary shader parameters and push constants use list storage.
[RHI Dispatch Prerequisites](../Plans/RHIDispatchPrerequisites.md) (P2) is
complete. [RHI Command Retirement](../Plans/RHICommandRetirement.md) (P3)
is complete. [RHI Execute and Destruct](../Plans/RHIExecuteAndDestruct.md)
(P3.5) is complete. [RHI Translation Executor](../Plans/RHITranslationExecutor.md)
(P4) is complete. [Vulkan Independent Translation](../Plans/VulkanIndependentTranslation.md)
(P5) is complete. [RHI Translation Tuning](../Plans/RHITranslationTuning.md)
(P6) is complete. The [diagnostic measurements](../Development/Build/RenderingPerformanceBaselineReceipt20261215.md)
support deferring context pooling and retaining the 256-command budget.
[Ordinary translation coverage](../Plans/RHIOrdinaryTranslationCoverage.md)
(P7) dispatches both isolated shadow lists to workers. The
[repeat measurements](../Development/Build/RenderingPerformanceBaselineReceipt20261215P7.md)
show no simultaneous list replay in this workload. Immediate work separates
the two lists.
[Independent raster recording](../Plans/RDGIndependentRasterRecording.md)
(P8) adds prepared fullscreen lists and shares independent prologues.
The [timestamp repeat](../Development/Build/RenderingPerformanceBaselineReceipt20261215P8.md)
found overlap in 357/360 calls and 13.51% of active ordinary replay time.
Native submits fell from 11 to seven per call. Descriptor pool creations
rose from eight to 24. Whole-call time did not improve.
No production frame-time target was set.

RDG can record lists concurrently. Ordinary batches and graphics children
share `FTranslationExecutor`. Required pipeline publication gates ordered
dispatch before replay. Independent children and eligible finite Vulkan
primaries can finalize out of order. The replay owner enqueues sealed work
in input order. Each CPU command is destroyed as it completes. Linear blocks
retire after translation joins. GPU payloads retain separate resource sets.

## Outcome

Each list owns compact command data until translation consumes it. A single
executor dispatches ready work in order, groups compatible lists for translation,
and submits finalized results in the original order. Backend payloads retain
the resources and allocations needed by GPU work. A slow GPU can delay those
releases without keeping unrelated CPU commands and task captures alive.

UE 5.8 provides three useful reference points in `Runtime/RHI` under
`Engine/Source`. Compare `FRHICommandBase` and `AllocArray` in
`Public/RHICommandList.h`, dispatch prerequisites in
`Private/PipelineStateCache.cpp`, and translate chains in
`Private/RHICommandList.cpp`. Durin keeps its Tasks scheduler, explicit GPU
submission boundaries and completion tracking. Bypass mode and a replacement
RHI thread runtime are outside this program.

## Milestones

P0 through P5 and P7 through P14 are required. P6 and P15 are conditional.
P1 and P2 can proceed independently after P0.

- [x] P0: `RHICommandStorage` — Start from the current serial and child replay
  paths. Co-locate command headers and objects in linear storage and aggregate
  byte counts at recording time. Exit when measured per-command storage falls
  for representative small commands, destruction remains exactly once on
  success, discard and failure, and existing GPU retention remains intact.
- [x] P1: `RHICommandPayloads` — Use P0 storage for variable-sized command
  data, starting with shader parameter canonicalization and copies. Exit when
  repeated ordinary bindings require fewer heap allocations, recorded inputs
  survive caller mutation, and prepared batches and partial bindings preserve
  their ownership and update semantics.
- [x] P2: `RHIDispatchPrerequisites` — After P0, expose recording and required
  PSO publication as dispatch dependencies. Exit when a pending PSO leaves
  the ready prefix runnable, workers never wait for compilation, and inline
  execution, priority boosts and terminal compilation failures remain correct.
- [x] P3: `RHICommandRetirement` — After P1 and P2, transfer GPU lifetime
  obligations from command storage to backend retention. Enable early command
  destruction only after both Vulkan and Metal account for pending bindings,
  intermediate submissions, uploads, readbacks and every touched queue. Exit
  when CPU captures retire after translation while resources survive until
  their last GPU use, including work recorded without an immediate submit.
- [x] P3.5: `RHIExecuteAndDestruct` — After P3, execute and destruct each
  command in a single traversal. Exit when discard and failure destroy only
  remaining objects, GPU leases stay independent, and accounting is preserved.
- [x] P4: `RHITranslationExecutor` — After P2 and P3.5, unify ordinary and
  child dispatch, translation grouping, completion and ordered submission.
  Define the finalized-result interface with P5 here. Keep ordinary translation
  serial initially. Exit when one scheduler handles both paths, child results
  can finish in reverse order, and the existing prefix, fence, failure cleanup
  and shutdown guarantees hold without a second child scheduler.
- [x] P5: `VulkanIndependentTranslation` — After P4, isolate Vulkan recording
  state per translation chain and return finalized work to ordered submission.
  Enable concurrent translation for eligible ordinary lists only after proving
  queue and resource-state ordering. Exit when independent lists demonstrably
  overlap, mixed graphics and compute work preserves waits and signals, and
  unsupported lists and backends retain a tested serial path.
- [x] P6: `RHITranslationTuning` (conditional) — After P5, pursue context
  pooling or translation budget changes only if traces show material context
  churn or scheduling overhead. Keep changes with reproducible gains and no
  submission fragmentation regression. Otherwise record the decision to defer.
- [x] P7: `RHIOrdinaryTranslationCoverage` — Explain zero ordinary hits,
  dispatch isolated lists without crossing serial dependencies and
  repeat the P6 scene with worker participation and actual overlap reported.
- [x] P8: `RDGIndependentRasterRecording` — Give self-contained graphics passes
  owned lists, preserve ordered hazards and remeasure ordinary replay overlap.

### Recording and replay contracts

- [x] P9: [RHIRecordingAndDispatchContracts](../Plans/RHIRecordingAndDispatchContracts.md) —
  After P8, specify diagnostic dispatch, outstanding producer waits and
  exact statistics. Exit when pending children are observable without gating
  early translation, and callers can distinguish polling from waiting.
- [x] P10: [RHICommandListPublication](../Plans/RHICommandListPublication.md) —
  After P9, give ordinary lists and
  children one recording completion contract. Exit when the executor can
  own either before recording finishes, publication or cancellation resolves
  exactly once, and dispatch no longer needs separate task-result and
  list ownership paths. Preserve P9 waits and the ready-list fast path.
- [x] P11: [RHIParallelPassContinuation](../Plans/RHIParallelPassContinuation.md) — After P10, transfer live encoder
  and pass state to the translation chain or pass. Exit when a continuation
  can resume after its prefix list is destroyed, with ordered child results,
  intact scopes and tested serial fallback.
- [x] P12: [RHIListRetirement](../Plans/RHIListRetirement.md) — After P11,
  release each consumed list and its linear blocks at translation completion.
  Exit when an open submission with
  a blocked tail releases prefix storage, exact accounting survives discard
  and failure, and delayed GPU completion still protects backend resources.
  Measure peak retained CPU bytes against the same workload before P12.
- [x] P13: [RHITranslationEligibility](../Plans/RHITranslationEligibility.md) — After P12, centralize translation
  decisions over list role, recorded restrictions and backend capabilities.
  Exit with equivalent primary, child and serial decisions across supported
  and unsupported work, including mutations, external targets and bindings.
  Require separate safety evidence for any expansion of eligibility.
- [x] P14: [RHIPlatformCommandSubmission](../Plans/RHIPlatformCommandSubmission.md) — After P13, give serial and
  independent primary contexts a common ordered handoff of finalized work.
  Exit when the default encoder no longer coordinates independent results
  and mixed queues, pending prefixes, waits, signals, present and end-frame
  ordering pass backend conformance checks.
- [ ] P15: [RHIRecordingOverlapTuning](../Plans/RHIRecordingOverlapTuning.md) (conditional) — After P14, repeat the
  P8 workload and attribute renderer join time, context and descriptor-pool
  creation, and resource retention. Defer joins or reuse allocations only
  where measurements identify a material cost. Keep reproducible end-to-end
  gains without ordering, memory or submission regressions, or document
  why each candidate was deferred.

## Cross-plan constraints

- Preserve the distinction between recording completion, CPU replay completion
  and GPU completion. A submission serial alone cannot retire GPU resources.
  Keep queue admission accounting, bounded backlog and drain behavior observable
  as ownership moves.
- Preserve explicit queue selection, render-pass ordering, diagnostic and timing
  scopes, and frame boundaries. An independent context must not borrow mutable
  parent state concurrently. Serialize work whose dependencies remain implicit.
- Keep the restricted independent child recording API. Share scheduling while
  retaining backend-specific parent and child dependencies. Statistics must
  account for late publication without extending command storage lifetime.
- Keep required PSO publication ahead of dependent replay. Preserve immediate
  prefix progress and independent RHI tasks while publication is pending.
  Remove scheduling layers as their ownership responsibilities disappear.

## Evidence and completion

Use the [rendering performance baseline](../Development/Build/RenderingPerformanceBaseline.md)
to compare matched workloads across milestones. Include a binding-heavy draw
stream, a late recording or cold PSO, a parallel raster pass and mixed queues
with delayed GPU completion. Track recording allocations and bytes, retained
CPU storage, RHI wait time, worker overlap, context creation and native submit
counts. Compare frame times separately from structural improvements.

Child plans own test selection, thresholds and evidence under the repository
[build](../Agents/BuildAndRun.md) and [test](../Agents/Testing.md) workflows.
Close after all required milestones pass, P6 and P15 have recorded dispositions,
P7 and P8 retain their measurement receipts, and the
[command execution](../Runtime/Rendering/RHI/RHICommandExecution.md) and
[Vulkan completion](../Runtime/Rendering/RHI/VulkanMemoryAndGPUCompletion.md)
contracts reflect the resulting ownership and ordering rules.

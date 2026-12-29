# RHI Command Recording and Translation Roadmap

Summary: Align RDG recording, RHI translation and ordered backend submission with UE 5.8 by making resource dependencies explicit.

Last reviewed: 2026-12-28

Status: Active
Completed:

## Current Status

[P19 remains conditional](#p19-scheduling-audit). Win64 Vulkan can replay
the next submission while driver acceptance is pending. The open question
is whether an earlier collection gap delays an independent translation
before that replay release. P18 remains the last completed milestone.

P0–P14 are complete. [P15 attribution](../Plans/Archive/2026-12/RHIRecordingOverlapTuning.md#stage-1-results)
found both chain grouping and pending texture fences. Timing is diagnostic
only. P15 closed without adopting optional tuning. [Renderer view ownership](../Plans/Archive/2026-12/UE58RendererViewOwnership.md)
owns remaining P21 integration. [P15.5 RenderTracing](../Plans/Archive/2026-12/RenderTracing.md)
replaced the temporary sink and retained Tracy. P16 verified resolved
transition inputs, correlated texture gates with declared ranges and
isolated Vulkan barrier encoding. Serial replay now validates complete
batches and publishes after recording.
P16 and [P17 Stage 4](../Plans/Archive/2026-12/RHIParallelTranslation.md#stage-4-results)
are complete on Win64. Manual transitions require whole resources.
RDG records exact barriers and publishes one access and pipeline mask
per surviving resource. RHI owns tracked access and optional logical
validation. Upload and readback interfaces no longer carry source access.
Vulkan keeps physical ownership and lifetime checks.
[P17 Stage 5](../Plans/Archive/2026-12/RHIParallelTranslation.md#stage-5-integrate-parallel-translation-and-qualify-the-common-path)
introduced exact internal barriers with buffer copies or a single
raster pass on the graphics queue. Primary and child bindings check
physical ownership at ordered handoff. [5D](../Plans/Archive/2026-12/RHIParallelTranslation.md#progress-and-retirement-results)
covers late recording, cold PSOs, failed handoff and GPU retirement.
[Win64 builds and tracing](../Plans/Archive/2026-12/RHIParallelTranslation.md#win64-build-and-translation-measurements)
show overlapping primary replay and a remaining whole-call penalty.
P17 closed on the Win64 evidence. Metal qualification and candidate-driver
retesting of the independently reproduced Vulkan shutdown race were deferred.
[P18](../Plans/Archive/2026-12/RDGParallelPassSets.md#release-comparison) now keeps ordinary
raster transitions with each consumer and groups short fullscreen draws.
The two-graph sample used five primary lists and three translation chains.
The paired runs under different CPU loads showed no consistent timing gain.

## Outcome

RDG supplies exact transitions with the work they protect. A job can encode
eligible work from its own inputs while earlier jobs are still running.
The backend receives results in logical order and retains GPU resources
through their last use. GPU hazards constrain queue execution. Only actual
CPU dependencies should constrain translation.

Use UE 5.8 pass sets, translate jobs and Vulkan transitions as references
for responsibility and ordering. Change obsolete APIs, scheduler rules and
tracker contracts together with their consumers. Remove superseded paths.
Keep separate paths only for real differences in inputs, capabilities or
lifetime.

## Milestones

### Completed foundations

- [x] [P0 Storage](../Plans/Archive/2026-12/RHICommandStorage.md),
  [P1 payloads](../Plans/Archive/2026-12/RHICommandPayloads.md),
  [P2 dispatch prerequisites](../Plans/Archive/2026-12/RHIDispatchPrerequisites.md),
  [P3 retirement](../Plans/Archive/2026-12/RHICommandRetirement.md),
  [P3.5 execute and destruct](../Plans/Archive/2026-12/RHIExecuteAndDestruct.md).
- [x] [P4 Shared executor](../Plans/Archive/2026-12/RHITranslationExecutor.md),
  [P5 independent Vulkan contexts](../Plans/Archive/2026-12/VulkanIndependentTranslation.md),
  [P6 tuning](../Plans/Archive/2026-12/RHITranslationTuning.md).
- [x] [P7 Ordinary translation](../Plans/Archive/2026-12/RHIOrdinaryTranslationCoverage.md),
  [P8 independent raster recording](../Plans/Archive/2026-12/RDGIndependentRasterRecording.md).
- [x] [P9 Recording contracts](../Plans/Archive/2026-12/RHIRecordingAndDispatchContracts.md),
  [P10 publication](../Plans/Archive/2026-12/RHICommandListPublication.md),
  [P11 pass continuation](../Plans/Archive/2026-12/RHIParallelPassContinuation.md),
  [P12 per-list retirement](../Plans/Archive/2026-12/RHIListRetirement.md).
- [x] [P13 Eligibility](../Plans/Archive/2026-12/RHITranslationEligibility.md),
  [P14 platform submission](../Plans/Archive/2026-12/RHIPlatformCommandSubmission.md).

[P6](../Development/Build/RenderingPerformanceBaselineReceipt20261215.md)
deferred pooling and retained the default budget.
[P7](../Development/Build/RenderingPerformanceBaselineReceipt20261215P7.md)
and [P8](../Development/Build/RenderingPerformanceBaselineReceipt20261215P8.md)
distinguish worker participation from overlap and whole-call gain.

### Required alignment

- [x] P15: [Recording and translation attribution](../Plans/Archive/2026-12/RHIRecordingOverlapTuning.md).
  Recorded diagnostic controls and deferred optional tuning. P18 covered
  grouping. Renderer P7 owns the remaining recording waits.
- [x] P15.5: [RenderTracing](../Plans/Archive/2026-12/RenderTracing.md). Bounded RDG and
  RHI events reproduced the P15 grouping and texture gates with and without
  a Tracy connection. Shipping excludes the recorder. The P15 sink is gone.
- [x] P16: [Resource state planning](../Plans/Archive/2026-12/RHIResourceStatePlanning.md).
  Value-only Vulkan encoding and ordered validation passed serial qualification.
  Discard-capable split batches resolve the current backing at End.
- [x] P17: [RHI validation and parallel translation](../Plans/Archive/2026-12/RHIParallelTranslation.md).
  After P16, align dynamic buffer replacement, graph final access,
  texture transfers and discard on reuse with UE. Require a single RHI
  source of published access and pipelines. Correct execution must be
  independent of logical validation. Preserve native ownership and lifetime
  checks. Only then admit eligible graph barriers with their consumers
  through the common executor. Exit when reversed completion preserves
  ordered validation, submission and cancellation, and publication and
  other CPU mutations still synchronize.
- [x] P18: [RDG parallel pass sets](../Plans/Archive/2026-12/RDGParallelPassSets.md).
  Win64 verified consumer-local raster barriers and workload grouping
  across compatible passes, including alias, split and queue boundaries.
  The [paired workload](../Plans/Archive/2026-12/RDGParallelPassSets.md#release-comparison)
  kept the median translation chain count while reducing list count.

### Conditional follow-up

- [ ] P19: Translation and submission scheduling. After P18, extend the
  [existing replay split](#p19-scheduling-audit) only if ordered collection
  delays otherwise ready translation jobs. Prove prefix progress,
  parent/child order, present and frame boundaries on each enabled backend
  or document why the wait remains necessary.
- [ ] P20: Compute translation coverage. Advance ahead of P19 only if new traces identify material serial compute. Verify independent
  graphics-queue compute first, then mixed queues with explicit waits.
  Defer with coverage evidence if no supported workload benefits.
- P21 merged into [Renderer P5–P8](UE58RendererArchitecture.md#milestones).
  Reuse P4 and P6 evidence only for unchanged inputs. Check recording
  prerequisites, ordered translation and equivalent draws in the replacement.
  The Renderer qualification plans retain performance controls at both scales.

### P19 scheduling audit

Source and evidence reviewed at `b23ad9d82` on 2026-12-25.

- **Within a submission.** Independent primary jobs depend on the last
  mutation. The [collector](../Runtime/Rendering/RHI/RHICommandExecution.md#submission-and-completion)
  submits the ready prefix and resumes at the first gap.
  `OrdinaryPrimaryJobsCloseBeforeSerialBoundaries` holds the middle job
  while the last finishes and the first reaches the owner. Children need
  the parent pass to begin and the parent must resume with ordered results.
  Reversed child tests and [Vulkan ownership checks](../Plans/Archive/2026-12/RHIParallelTranslation.md#binding-and-child-ownership-results)
  cover those constraints.
- **Across submissions.** Nonempty threaded submissions with `None` or
  `SubmitToGPU` can release replay after sealing and detaching encoder
  bindings when the backend returns an acceptance ticket. The
  [Vulkan experiment](../Development/Build/RenderingPerformanceBaselineReceipt20261225CrossSubmission.md)
  demonstrated later replay during driver submission with ordered CPU
  retirement. A missing ticket keeps the prior close as the gate.
- **Boundaries.** Vulkan drains submissions before Present so the queue
  has accepted the final draw. EndFrame retains ordered closure and
  BeginFrame waits for prior completion before reusing frame state.
  `PresentSubmitsTheFinalDrawBeforeFrameRetirement` checks both replay
  modes with a test context. The cross-submission experiment does not
  exercise a windowed frame under delayed acceptance. Metal uses a serial
  context and requires a closed submission for Present. It advertises
  neither parallel capability. This is a source review only for Metal.

**Decision gate.** Hold a middle primary in submission A and trace a
published, PSO-ready independent primary in B. Compare its start with
A's ordered handoff, `RHI.ReplayReleased` and acceptance. B inherits the
previous replay gate even before its first local mutation.
[Finalization-to-handoff time](../Plans/Archive/2026-12/RHIParallelTranslation.md#win64-build-and-translation-measurements)
alone includes useful overlap. If collection alone blocks B, open a
scheduling plan and verify the split through Present and the next frame
with delayed acceptance. Otherwise record the dependency that requires
the wait or the observed independent progress and defer P19.

## Cross-plan constraints

- Distinguish recording publication, CPU translation, ordered handoff and
  GPU completion. Preserve exactly-once cleanup, delayed GPU retention,
  bounded backlog, drain and progress while producers or PSOs are pending.
- Respect queue ownership, render-pass scope and actual backend parent/child
  requirements. Keep implicit side effects ordered until made explicit.
  Parallel translation can still require prior submission close.
  Avoid masking stalls by increasing frame latency.

## Evidence and completion

Use the [rendering performance baseline](../Development/Build/RenderingPerformanceBaseline.md)
to compare matched workloads across milestones. Include a binding-heavy draw
stream, a late recording or cold PSO, a parallel raster pass and mixed queues
with delayed GPU completion. Track recording allocations and bytes, retained
CPU storage, RHI wait time, worker overlap, context creation and native submit
counts. Compare frame times separately from structural improvements.

Child plans own test selection, thresholds and evidence under the repository
[build](../Agents/BuildAndRun.md) and [test](../Agents/Testing.md) workflows.
Close after all required exits pass and each conditional milestone has
evidence for adoption or deferral. Update
[graph execution](../Runtime/Rendering/Pipeline/RenderGraphExecution.md),
[command execution](../Runtime/Rendering/RHI/RHICommandExecution.md),
[resource transitions](../Runtime/Rendering/RHI/RHIResourceTransitions.md)
and [GPU completion](../Runtime/Rendering/RHI/VulkanMemoryAndGPUCompletion.md)
as implementations land.

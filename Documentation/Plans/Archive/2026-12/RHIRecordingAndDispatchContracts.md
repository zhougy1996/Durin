# RHI Recording and Dispatch Contracts Plan

Summary: Make diagnostic dispatch, outstanding recording waits and exact command statistics explicit while preserving early child translation.

Last reviewed: 2026-12-16

Status: Archived
Completed: 2026-12-16

## Current Status

P9 of the [RHI command recording and translation roadmap](../../../Roadmaps/RHICommandRecordingAndTranslation.md).
Stage 0 passed on `094f5372c` plus the Stage 0 diff (Windows MSVC,
Win64-Debug-DurinEditor, RHICommandListTests 185/185). The reverse-order
uniform test now uses the scheduled fixture, ordered queue and submit fence
after the old two-argument Submit prevented compilation.

Stage 1 passed on `9a30cf4f3` plus the Stage 1 diff (same preset,
RHICommandListTests 186/186). Both owned and delayed parents returned
early before the fix. The regression now observes B recording while A
translates and replay can remain pending. Late PSO coverage also verifies
the producer wait for both ordinary child and task-result paths.

Stage 2 passed on `e6fca7469` plus the Stage 2 diff. The same Windows preset
built all 77 affected targets. RHICommandListTests and RendererSceneContractTests
passed. Child publication now signals one count event per late group before
nested PSOs finish. This replaces lazy aggregation and supplies the producer
wait handle. The initial affected run passed 73/77 targets. Stage 3 isolated the failures in
ViewportTests, StaticMeshTests, TextureCookIntegrationTests and
SkyBoxVulkanIntegrationTests. The sky capture path could reach draw binding
before publishing deferred material uniforms when no view family ran.
Publishing after face collection restored the original no-tick Vulkan test
without relaxing the deadline or assertions.

Stage 3 passed on `b85298dfd` plus the sky fix in `d22876d42` and the final
fixture changes (Windows MSVC, Win64-Debug-DurinEditor, Vulkan). Viewport
fixtures now bind and release graphics explicitly. CPU-only mesh uploads
use an RHI fence. Texture lifetime tests cover both execution modes and
reserve scheduler shutdown during rendering for inline execution.

The final affected selection passed 35/35 targets including all four
previous failures. The other 42 passed in the initial selection and have
unchanged inputs outside the final affected set. Together these cover all
77 targets, including RHI, renderer, Sandbox and RoadWeaver consumers.
No separate timing or GPU qualification was performed. P10 inherits
the wait, early translation, PSO and statistics tests as regression gates.

## Goal

Allow the renderer to ask three independent questions. Can it dispatch a
prefix now? Have the producers of dispatched work finished? Are exact counts
available without waiting? Keep recording completion, PSO readiness, CPU
submission completion and GPU retirement separately observable.

### Selected contracts

| Operation | Required behavior |
| --- | --- |
| `CanDispatchToRHIThread()` | Diagnostic regions may span dispatch. An active render pass, timing query, buffer lock or explicit GPU submission prevents opportunistic dispatch. Preserve serial translation where the diagnostic scope requires it. |
| `DispatchToRHIThread()` | Publish the ordered prefix and return the open submission's CPU completion event. Callers must close before waiting on that event. |
| `ImmediateFlush(WaitForOutstandingTasksOnly)` | Wait for recording of all lists and attached children already dispatched at entry, including restricted children, and retain existing waits on dispatched publication prerequisites such as required PSOs. Exclude queued but undispatched work. Do not seal, close, submit to the GPU or wait for replay. |
| Translation readiness | A restricted child may translate after its own recording and required parent begin. A pending sibling may delay ordered collection and the parent suffix. Preserve existing ordinary-child group dependencies and immediate PSO prefix progress. |
| Statistics | Polling returns an exact value or an unavailable result. Explicitly named waiting reads retain the existing exact totals. Neither operation dispatches work or waits for GPU completion. |

UE 5.8 `Runtime/RHI/Private/RHICommandList.cpp` registers each expanded
list's dispatch event in `FRHICommandListExecutor::Submit`. Adopt that
coverage for producer waits. Durin keeps PSO gates before dependent
translation and keeps its current task-result ownership until P10.
Changes to context ownership, list retirement, translation eligibility,
GPU submission, command budgets and renderer join placement belong to P10–P15.

## Implementation Stages

### Stage 0: Pin diagnostic dispatch and submission boundaries

Entry requires P8. Use `Engine/Source/Runtime/RHI` and
`Engine/Tests/Native/RHITests/Private/RHICommandListTests.cpp` throughout.

- [x] Reconcile the comment in `Public/RHICommandList.h` with
  `Private/RHICommandList.cpp` and the existing
  `DiagnosticRegionsDoNotRelaxTimingSubmissionRules` and
  `DiagnosticRegionsOwnNamesAndNestAcrossDispatchAndRenderPassBoundaries`
  expectations. Keep the existing diagnostic-only result of true.
- [x] Exercise nested diagnostic names across direct dispatch in inline
  and threaded modes. Check ordered begin/end, balanced depth and each
  blocker above, including restoration after the blocker closes.
- [x] Extend `FlushTypesDistinguishProducerDispatchAndCompletionWait` to
  distinguish a queued recorder, an open dispatch and a closed CPU fence.
  Check serial, GPU submit count and replay state using the recording context.
- [x] Update the diagnostic rule in the [command-list roles](../../../Runtime/Rendering/RHI/RHICommandExecution.md#command-list-roles).

Exit when focused tests show diagnostics survive segmentation and a
producer-only wait leaves the current recorder and open submission intact.

### Stage 1: Cover all dispatched recorders without delaying translation

Depends on Stage 0. Today `FState::Outstanding` observes `FBatch::Publication`.
`RecordRenderPassChildren` deliberately omits the group prerequisite for
restricted children. Closing this coverage gap must preserve that optimization.

- [x] Build a threaded regression from
  `IndependentChildTranslatesBeforeLaterChildFinishesRecording`. Dispatch
  A, B and C with A ready and B held. Let C finish before B. Verify A can
  enter translation and the suffix cannot pass B. Demonstrate the missing
  wait before applying the fix.
- [x] At dispatch, track unfinished child recording events from the batch's
  late groups alongside existing publication dependencies. Reuse existing
  handles and skip completed work. Do not feed the extra wait set into
  `DispatchPipe`, `SubmitPipe` or the parent's PSO gate.
- [x] Cover both an owned list and an unresolved `TTask<FRHICommandList>`.
  For the latter, capture child event handles in the existing publication
  continuation before `Resolve()` moves the result. Give the producer a
  stable completion handle for this discovery and the discovered recordings.
  Keep mutations of `Outstanding` on its owner thread. Avoid a second reader
  racing the task result, raw child pointers in wait records or a join task
  for already complete lists.
- [x] Prune completed handles and consume the observed set once. Check
  repeated waits, full CPU flush, mode changes, abandoned parents and drain.
  Keep recording handles valid independently of list retirement.
- [x] Use controlled events and a helper producer to release B after the
  wait has observed pending work. Hold replay separately. Assert the wait
  returns after B finishes while replay is still held, then release replay,
  close and verify A/B/C order and one suffix. Use bounded watchdogs and
  unconditional release on test failure. Avoid sleeps as evidence of blocking.
- [x] Cover an ordinary late child, a late outer recorder carrying restricted
  children, an undispatched batch, an already completed group and a pending
  PSO. Verify independent named RHI work can run while a gate is held.
  Run inline cases with a separate releasing producer where dispatch itself
  can wait. Document the wait set in [flush operations](../../../Runtime/Rendering/RHI/RHICommandExecution.md#flush-and-synchronous-operations).

Exit when the regression passes, a producer wait cannot miss a dispatched
child or require submission closure, and early translation still occurs.

### Stage 2: Make exact statistics waits explicit

Depends on Stage 1. `GetNumRecordedCommands()` and
`GetNumRecordedDrawCommands()` can both reach `FRHIChildRecordingCounts::Get()`,
which waits for unfinished recordings. Preserve their different scopes.

- [x] Provide nonblocking `TryGetNumRecordedCommands` and
  `TryGetNumRecordedDrawCommands` with an explicit unavailable result.
  Rename the exact blocking operations to `WaitAndGetNumRecordedCommands`
  and `WaitAndGetNumRecordedDrawCommands`. Document recorder ownership
  and the requirement that awaited producers can progress independently.
- [x] Factor aggregation over late groups. Poll only safely published data
  or a proven ready path. Avoid blocking on another publisher, returning a
  partial total, or consuming pending draw deltas on a failed poll. Ensure
  completed recordings eventually yield a value even before dispatch.
- [x] Preserve command counts for the current storage and attached segments,
  monotonic non-empty draw totals across immediate seals, and exactly-once
  late byte accounting at retirement. Counts must not require PSO readiness.
- [x] Search source and test roots for every project in `Durin.dworkspace`
  and migrate all readers. Audit `Public/RHIDrawCounter.h` and Renderer
  `Private/Renderers/SceneRenderPipeline.cpp` for exact before/after deltas.
  Keep both boundaries exact where required. Never substitute zero for
  unavailable counts or introduce a wait into optional sampling.
- [x] Hold a child pending while polling both counts. Check unavailable,
  then exact repeated reads after release, reversed completion, multiple
  passes, an immediate seal, discarded work and equality with explicit
  waiting reads. Preserve the disabled-counter fast path and renderer totals.

Exit when every potentially blocking count read is explicit, polling can
finish with a held producer, and all consumers compile with unchanged totals.

### Stage 3: Validate and hand off to P10

Depends on Stages 0–2. Follow the [build](../../../Agents/BuildAndRun.md) and
[test](../../../Agents/Testing.md) workflows and reuse passing coverage for
unchanged inputs.

- [x] Inspect affected coverage. Validate RHI and affected consumer targets
  across Engine, Sandbox and RoadWeaver. Run the RHI command-list and PSO
  prerequisite cases, plus affected draw-counter and renderer statistics
  tests. Exercise threaded progress, inline fallback, abandonment and drain.
  Expand to an all build if the public-header impact cannot be bounded.
- [x] Record tested revision, configuration, selections, results and any
  remaining gaps here. CPU fixtures cover these scheduling contracts.
  Reassess backend validation if implementation changes native behavior.
- [x] Consolidate the implemented contracts in [RHI command execution](../../../Runtime/Rendering/RHI/RHICommandExecution.md).
  Validate the documentation, update the parent roadmap and carry the
  regression cases into P10's publication requirements.

Exit when all gates above pass and the roadmap records P9 completion.

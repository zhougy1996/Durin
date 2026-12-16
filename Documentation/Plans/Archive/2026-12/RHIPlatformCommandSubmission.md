# RHI Platform Command Submission Plan

Summary: Hand finalized serial and independent primary batches to one backend submission owner in replay order while preserving explicit GPU submission boundaries.

Last reviewed: 2026-12-16

Status: Archived
Completed: 2026-12-16

## Current Status

Stage 0 fixtures at `f09c178b2` passed on P13 runtime `8a1090348` with the new fixtures on
Win64 Debug. RHICommandListTests passed 199 tests and VulkanRHIIntegrationTests
passed 116. A blocked middle job allowed the prefix and an independent RHI
task to run. Empty results emitted no handoff. PublicCopyMatrix in inline
and threaded modes observed zero token advance at the CPU fence and four
graphics payloads in one new native fence group on drain. Existing tests
cover child joins, graphics waits and signals, frame flags and sealed discard.
The workspace scan found production consumers in Vulkan and Metal plus
Engine test doubles and direct test callers.

Stage 1 (`fed3c3cec`) moved detached submission to Vulkan's coordinator and Metal's shared
state. Win64 Debug passed 199 RHI and 116 Vulkan tests. The first Vulkan
process exited with 0xC0000005 after an inline rendering thread exited,
without a case failure or stack. An unchanged rerun passed.

Stage 2 (`ae87f9a95`) passed the Win64 Debug all build and all 134 routine CTest entries
selected from `8a1090348`. The separate fake owner received the local prefix,
Graphics and AsyncCompute in order. A blocked run sealed once across resume.
Empty runs skipped sealing. The Vulkan integration process passed.

Stage 3 used the same runtime and tests at `ae87f9a95` on an RTX 3090.
VulkanQueueQualificationTests passed in qualification mode. A standalone
VulkanRHIIntegrationTests repeat passed all 116 tests with no skips. Logs
show shared (0,0), same-family (0,1) and dedicated (2,0) compute queues.
The inline and threaded copy workload matched Stage 0, including exact
readback, four payloads in one group and no CPU-fence submission.
The earlier access violation did not recur in either final run. Its cause
is unknown. The workspace audit found no remaining translation-specific
handoff or old virtual submit calls. The execution and Vulkan completion
contracts now describe local and full seals.

Metal and MoltenVK execution remain unverified on this Windows host.
The Metal migration was reviewed at source level. No throughput claim
or change to P15 admission follows from these checks.

## Goal

Remove the default encoder's role as recipient and coordinator of independent
primary results. Keep one ordered consumer on the replay owner and one pending
payload sequence per device. Preserve early handoff, CPU-only fences, explicit
queue dependencies and native submission counts for equivalent work.

Keep P11 child continuation ownership, P12 per-list release and P13 scheduling.
Leave new eligible workloads, a submission thread, resource pooling and P15
overlap tuning outside this change.

## Source comparison

Local UE 5.8 under `D:/Programs/UE_5.8/Engine/Source/Runtime` provides the model.

- `RHI/Public/DynamicRHI.h` (830–881) separates context finalization,
  optional chain close and ordered platform command list submission.
- `RHI/Private/RHICommandList.cpp` (1279–1297, 1320–1411) closes translation
  jobs, gathers results in job and pipeline order, extends at the first
  incomplete job and hands the ready prefix to the backend. UE can call
  the backend with an empty array for housekeeping.
- `VulkanRHI/Private/VulkanSubmission.cpp` (241–270, 553–565) produces
  platform lists and queues them on the backend. Durin keeps its existing
  owner-thread submission and skips empty batches. Frame callbacks still run.

In Durin, `FTranslationExecutor::Collect` already has the ordered cursor.
`FTranslateState::Enqueue` forwards each pipeline result through
`FImmediateState::GetSubmissionContext`. Vulkan's
`RHIEnqueuePrimaryTranslation` seals the calling context and then appends
worker payloads. The other path calls `RHIFinalizePendingCommands` and
`RHISubmitCommandLists` on the encoder. Vulkan's full finalizer drains
`PendingPayloads` and live queue tails. Using it at each chain would repeatedly
extract the pending prefix and could seal unrelated work.

## Selected contract

| Owner | Responsibility |
| --- | --- |
| Recording context | Encode, retain resources and seal its own work. Borrowed serial contexts survive list and chain boundaries. |
| Translation chain | Consume owned contexts once via `RHIFinalizeContexts`. Move each nonempty primary batch or the distinct child result out before chain retirement. |
| Existing SubmitPipe | Serialize the transition from the current serial prefix to ready primaries, preserve pipeline order and resume at the first gap. |
| Backend submission owner | Take exclusive ownership of finalized batches, retain deferred work, validate dependencies and submit exactly the sealed prefix at a GPU boundary. |

Use the existing move-only `std::unique_ptr<IRHIPlatformCommandBatch>`.
Introduce a narrow backend submission interface in `RHIContext.h` with two
operations on that type. `Enqueue` appends deferred work without assigning
timeline values. `Submit` consumes a detached, complete prefix and must never
pull later work into it. Empty results need neither call. Avoid a source tag,
a parallel-only consumer, a generic packet hierarchy and a second pending queue.

Expose the device's submission owner by reference from the bound context.
Resolve it on the replay owner using the active submission, executor override
or default binding in the existing precedence order. The accessor carries no
batch. All physical queues on a device return the same owner. Vulkan uses
`FVulkanSubmissionCoordinator` directly. Metal can use its existing shared
backend state and keep serial-only support. Injected tests supply a local
owner even without `GDynamicRHI`. Keep the context-free CPU flush path.
Do not copy a submitter into each list or capture an encoder in a worker result.

### Ordered handoff and boundaries

1. At the first nonempty independent result of a primary run, seal only
   the preceding serial work on the bound queue, including wait-only work.
   Append that local batch first. A local seal leaves the logical submission
   open and preserves recording state. It cannot drain the coordinator.
2. Move each ready chain's Graphics then AsyncCompute results to the same
   owner. Keep the existing cursor across `ExtendTask`, including empty
   chains. Never repeat the local seal after a gap. A run with no results
   leaves the serial context alone. The next serial run follows handoff.
   Child results always go to the parent continuation.
3. Queue switches and explicit queue ends keep their existing local seal
   triggers. Share the Vulkan payload append operation across serial and
   independent work. Preserve single-queue coalescing. An explicit graphics
   submission orders its earlier waits, worker batches and later signal
   on that queue, even across CPU-only submission waves.
4. At a real drain, collect pending payloads and required serial tails once.
   Keep `BuildSubmissionOrder` over the complete set before native acceptance.
   Preserve physical queue FIFO, logical signal aliases and producer edges.
   A separately sealed prefix stays independently submittable or discardable.

| Boundary | Required behavior |
| --- | --- |
| Dispatch, chain close, CPU fence without GPU flags | Handoff may progress. No implicit GPU submit, completion or extra signal. |
| Explicit GPU submit | Drain pending work even if the current encoder is empty. Skip an empty drain. |
| Viewport | Preserve the MoltenVK pre-draw drain, successful present preparation before submission and submission before present. Skip a failed preparation or disabled present. |
| EndFrame with or without SubmitToGPU | Attach the graphics pacing signal before sealing, drain once, then run frame retirement. Keep multi-queue resource prerequisites. |
| Readback, upload pressure, idle and shutdown | Reuse the coordinator's ordered drain. Keep prerequisite-specific pressure relief and cancellation of unsubmitted work. |

## Implementation Stages

### Stage 0: Pin prefix ownership and submission boundaries

- [x] On P13, trace context selection, local seals, deferred append, full
  seals, native submits and release in test fixtures. Distinguish payload
  count from native queue calls. Record matched inline and threaded baselines.
- [x] Extend `OrdinaryPrimaryJobsCloseBeforeSerialBoundaries` and the
  RHI submission fixtures with serial A, ready B, blocked C, ready D and
  serial E. Observe A and B before C releases, independent RHI task progress,
  no overtaking and no duplicate prefix on resume. Include empty leading
  results, all-empty runs, consecutive waves and a child pass.
- [x] Cover an open graphics lease with waits and a later signal, a CPU-only
  fence then a GPU drain, combined frame flags, override-only execution and
  detached batch discard. Pin the existing Vulkan
  `FinalizedBatchesOwnOnlyTheirSealedQueuePrefix` behavior.
- [x] Inventory all overrides and direct callers across Engine, Sandbox and
  RoadWeaver, including Metal internal flushes and NativeTestSupport.
  Confirm which local queue carries each prefix. Record any baseline defect
  and amend the contract before changing behavior.

Exit with passing focused baselines and an observable ordered event sequence.
Use deterministic gates instead of timing-based overlap assertions.

### Stage 1: Move sealed batch submission off encoders

Depends on Stage 0. Migrate the shared contract and all consumers together.

- [x] Add the backend owner and move the existing final submission operation
  off `IRHICommandContext`. Keep full and boundary-specific seal hooks.
  Route explicit flush, viewport, present and frame paths through one
  nonvirtual consume-if-present helper. Preserve the override and no-device
  cases. Remove the old virtual submission path in the same change.
- [x] Implement sealed submission in Vulkan's coordinator and Metal's backend
  state. Preserve device checks, Metal active-recording restrictions and
  timeline validation. Migrate direct test submissions and fake contexts
  in RHI, RenderCore, Engine, Vulkan and shared test support.
- [x] Verify independently sealed batches, null drains, frame callbacks,
  readback and failure cleanup. Build affected consumers per the
  [build workflow](../../../Agents/BuildAndRun.md). A public context vtable change
  requires full host build coverage if bounded selection misses consumers.

Exit when only the backend consumes detached native submissions and the
existing independent path still passes the baseline.

### Stage 2: Unify serial and independent primary handoff

Depends on Stage 1. Change the producer transition and Vulkan append together.

- [x] Add deferred append to the same owner. Provide a local serial seal
  for the transition to independent work. Reuse Vulkan context finalization
  and descriptor retention rules. Keep serial-only backends off this path.
- [x] In `RHICommandList.cpp`, consume results directly in `Collect`.
  Carry the first-nonempty transition across continuations with the existing
  cursor. Keep the worker close path free of submission and the serial path
  free of per-list finalization.
- [x] Replace Vulkan's translation-specific append with one payload move
  operation shared with local queue seals. Preserve `EnqueueContext` sync
  point users. Remove `RHIEnqueuePrimaryTranslation`, the chain forwarding
  method and `EnqueueTranslation` across source and tests.
- [x] Use a separate fake submission owner to prove the encoder never
  receives a worker batch. Check the blocked-middle trace, both pipeline
  slots, PSO gates, early list destruction and serial fallback.

Exit when each batch has one consuming move, only the first nonempty
transition seals a prefix and no new RHI-side queue or wait exists.

### Stage 3: Verify integration and close contracts

Depends on Stage 2. Follow the [test workflow](../../../Agents/Testing.md) and
compare affected coverage against the P13 revision.

- [x] Run command list, thread, pipeline cache, RDG, renderer and affected
  consumer tests. Exercise Vulkan integration with same-family and dedicated
  queues, ownership transfers, pending reservations, delayed completion,
  readback pressure, viewport and frame ordering. Include injected finalize
  failure, discarded batches and shutdown. Confirm accepted work retains
  GPU resources and unaccepted work cancels exactly once.
- [x] Compare Stage 0 traces and native submit counts on matched inputs.
  Require no additional submissions, owner waits or retained CPU lists.
  Check serial-only Metal on macOS and the MoltenVK viewport path where
  available. Record host, revision, selection, skips and missing platform
  evidence explicitly. Windows binding tests cannot validate Metal execution.
- [x] Audit removed symbols, duplicate submission paths and stale test
  assumptions. Update [command execution](../../../Runtime/Rendering/RHI/RHICommandExecution.md),
  [Vulkan completion](../../../Runtime/Rendering/RHI/VulkanMemoryAndGPUCompletion.md)
  and the roadmap. Validate documentation and lifecycle state. Keep P15
  conditional on fresh measurements.

Exit with evidence for ordering, ownership, failure and submission counts.
Keep unverified gates visible and separate throughput claims from this
structural change.

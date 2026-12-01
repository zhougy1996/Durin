# Task Wait Ownership and Queue Cleanup Plan

Summary: Stabilize wait inputs during reentrant execution, diagnose same-stack aggregate waits, and reduce GameThread queue cleanup work under backlog.

Last reviewed: 2026-11-28

Status: Archived
Completed: 2026-11-28

## Current Status

Stage 0 is complete on the [named-thread wait refinement](UENamedThreadWaitRefinement.md) base `890cf3b3c` plus its changes. Stages 1 and 2 are complete.

On Win64-Debug-DurinEditor, CoreConcurrencyTests (251), RenderContractTests (255), RendererSceneContractTests (182), PackagePersistenceTests (42) and FPackageResourceTests (13) passed. CoreConcurrencyQualificationTests built and linked. The GameThread regression cases run the mutating callback inside timed and untimed waits. They check the original failure after handle replacement or reset, and all four original outcomes after the callback frees the span's backing storage.

Stage 1 validation used base `c2cb02e74` plus this stage's changes on Win64-Debug-DurinEditor. CoreConcurrencyTests (254) and RenderContractTests (255) passed. Single-Worker cases required a nested task to reject an outer Pipe or Limiter drain before the bounded deadline, then drain an independent aggregate. A capture destructor successfully drained its former limiter after slot handoff. Existing cases covered direct self-waits, exceptions, cancellation and RenderThread drains.

Stage 2 compared enqueue and pump selection on base `26b2dda7b` and the dequeue-time cleanup change. GameThread claims an entry before executing it, and cancellation is cooperative. Both workloads showed the same quadratic cleanup cost, so dispatch now checks only the claimed entry. Admission and diagnostics use the maintained queue counters.

The Win64-Debug-DurinEditor probe submitted 512 callbacks alternating between affinity and host-phase delivery across three priorities. The mixed run requested cancellation before pumping and 256 callbacks acknowledged it. A 17-callback pump preceded shutdown drain. Figures are the median of five runs after one warm-up per workload. Time is cumulative milliseconds spent holding the queue lock during insertion or selection for one backlog, excluding lock acquisition, callback execution and diagnostics. Checks count entries inspected for terminal cleanup. These are local diagnostic timings.

| Workload | Enqueue checks before / after | Pump checks before / after | Enqueue lock ms before / after | Pump lock ms before / after |
| --- | ---: | ---: | ---: | ---: |
| Live | 130816 / 0 | 131328 / 512 | 16.916 / 0.375 | 17.013 / 0.881 |
| Mixed cancellation | 130816 / 0 | 131328 / 512 | 17.300 / 0.794 | 16.557 / 0.664 |

Raw samples are the `BACKLOG` rows in the local DevTool logs `20261128-223929-222791-35600-CoreConcurrencyTests.log` and `20261128-224050-478805-13616-CoreConcurrencyTests.log` under `Build/.agent-state/logs`. Columns give enqueue checks, pump checks, enqueue lock nanoseconds and pump lock nanoseconds. Each pair lists the live run first.

Final Stage 2 validation rebuilt Core without instrumentation. CoreConcurrencyTests (255), AssetMetadataQueryTests (10), PackagePersistenceTests (42), TextureCookIntegrationTests (3) and the bounded normal-shutdown startup characterization (1) passed.

## Goal

Preserve the [CPU task wait contract](../../../Runtime/Core/TaskSystem.md) when waiting executes caller code, and keep the GameThread queue cost proportional to the work it services. Use the [build](../../../Agents/BuildAndRun.md) and [test](../../../Agents/Testing.md) workflows for validation.

## Implementation Stages

### Stage 0: Pin wait inputs before reentrant execution

- [x] Pin the original node before single-task waits can help. Give public span and generic detailed collection waits one owned input sequence across helping and result observation. Preserve polling, one deadline, empty handles, duplicate positions and per-input outcomes.
- [x] Exercise callbacks that replace or reset the waited handle and invalidate the caller's input storage. Verify the original tasks' outcomes in order, including the timed and untimed entry points. Validate Core concurrency and a named-thread consumer.

### Stage 1: Diagnose same-stack aggregate waits

- [x] Track active Pipe and Limiter ownership across synchronous nested execution. Check ancestor ownership when draining the aggregate and preserve ordinary independent progress and direct self-wait handling.
- [x] Use bounded cases in which a helped task drains an aggregate held by an outer task. Cover Pipe and Limiter rejection, a different aggregate that can complete, and existing RenderThread behavior.

### Stage 2: Reduce GameThread backlog cleanup costs

- [x] Measure queue entries inspected and lock hold time on live-only and mixed-cancellation backlogs before changing enqueue and host-pump cleanup. Select front-of-queue retirement or cancellation-driven removal using those results.
- [x] Compare the same workloads after the change. Verify exactly-once execution, priority and FIFO order, budgeted pumping, depth and byte accounting, cancellation and shutdown.

# UE Named Thread Wait Refinement Plan

Summary: Refine aggregate waits, named queue selection, wait subscription lifetime and WaitAny against UE 5.8.

Last reviewed: 2026-11-28

Status: Archived
Completed: 2026-11-28

## Current Status

Stage 0 is complete on the [initial alignment](UETaskWaitAlignment.md) base `d9330d5fc` plus this stage's changes. The Engine, Sandbox and RoadWeaver source and test audit found no production call site depending on immediate rejection. All four stages are complete.

Win64-Debug-DurinEditor passed CoreConcurrencyTests (246 cases) and RenderContractTests (254 cases). The render fixture holds render-local work pending across both deadlines, advances it explicitly, then drains both aggregates. With the only Worker occupied, RenderThread retracts the limiter body and that body rejects its own wait. The Core suite covers same-pipe rejection, slot retirement, shutdown and cancellation. The selection covers the changed runtime and its render-thread boundary.

Stage 1 validation used base `1eae49b18` plus this stage's changes on Win64-Debug-DurinEditor. CoreConcurrencyTests (246), RenderContractTests (255) and PackagePersistenceTests (42) passed. A mixed-priority fixture interleaves both GameThread delivery modes in opposite orders across priorities and two host pump budgets. A nested callback on each named queue can claim its target while an unrelated signal stays queued through a bounded wait. Existing cases cover shutdown, retraction and render main-command order. Affinity service examines only affinity entries and computes depth from queue sizes. Targeted lookup can still scan affinity entries. Stage 2 owns notification lifetime.

Stage 2 validation used base `e7ce23861` plus this stage's changes on Win64-Debug-DurinEditor. CoreConcurrencyTests (247), RenderContractTests (255), RendererSceneContractTests (182), PackagePersistenceTests (42) and FPackageResourceTests (13) passed. After four timed waits, late publication left the render host wake serial unchanged. Sixteen concurrent completions released the active waiter without waking the host. Existing tests exercised untimed GameThread service, a single Worker attaching render-local work, main command ordering and package reads across binding and completion with one deadline.

Stage 3 used base `465c67725` plus this stage's changes on Win64-Debug-DurinEditor. CoreConcurrencyTests (249) and RenderContractTests (255) passed with the final sources. Coverage includes duplicate and empty handles, failure and cancellation, concurrent publishers, registration racing close, and late publication after the original input collection is destroyed. A separate instrumented run paused registration for 20 ms after index 15 of 4096 with a 10 ms deadline. The wait timed out and a later wait observed publication.

The comparison probe used 512 pending events, added one prerequisite each to the first eight at 10 ms intervals, then triggered index 511. Both builds returned 511. The Stage 2 probe counted nine notifications and ten post-registration scans (5120 input checks including the initial scan before sleeping). Stage 3 delivered one terminal notification with no post-registration input checks. The initial ordered fast path and registration still scale with input count. Local DevTool logs under `Build/.agent-state/logs` carry the baseline and terminal counts in runs `20261128-213501-806713-24440` and `20261128-213603-351088-23972`. Temporary probes were removed before final suite validation.

## Goal

Use execution ownership to decide when an aggregate can make progress. Give named waits a single queue-selection path and notifications scoped to the interested wait. Preserve the [CPU task contract](../../../Runtime/Core/TaskSystem.md), host-phase delivery, render command order and package-read deadlines. Compare UE Core's `Private/Tasks/Pipe.cpp`, `TaskConcurrencyLimiter.cpp`, `TaskPrivate.cpp`, `Private/Async/TaskGraph.cpp` and `Public/Tasks/Task.h`.

## Implementation Stages

### Stage 0: Allow render-thread pipe and limiter waits

- [x] Audit callers in all workspace projects. Permit RenderThread to drain independently progressing pipe work and help the limiter's scheduled bodies. Preserve own-context rejection, deadlines and non-pumping waits.
- [x] Exercise completion, timeout with pending render-local work, and own-context waits using Core concurrency coverage and the render-thread fixture. Record the selected configuration and results following the [build](../../../Agents/BuildAndRun.md) and [test](../../../Agents/Testing.md) workflows.

### Stage 1: Centralize named queue selection and reentry

- [x] Resolve the current owner's serviceable queue and its processing state through one internal interface. Keep main render commands and host-phase GameThread callbacks under their respective drivers.
- [x] Eliminate repeated scans past deferred callbacks when serving affinity work. Verify targeted claims, mixed-priority host order, pump budgets, nested wait reentry, exactly-once execution and shutdown.

### Stage 2: Scope queue notifications to each wait

- [x] Build on Stage 1 to detach completion interest on return or timeout. Use a completion-driven queue exit for untimed waits and one deadline for timed package reads.
- [x] Exercise repeated short timeouts followed by late publication, completion racing sleep, and a single Worker attaching render-local work. Verify wakeups cease after interest expires and render command order is preserved.

### Stage 3: Publish WaitAny indices on terminal completion

- [x] Replace general progress subscription and repeated input scans with terminal-only index publication. Preserve the ordered fast path, weak lifetime, timeout, empty and duplicate inputs.
- [x] Verify concurrent terminal publication, timeout racing registration, and release of input handles. Compare notifications and scans for a large pending set against the Stage 2 baseline.

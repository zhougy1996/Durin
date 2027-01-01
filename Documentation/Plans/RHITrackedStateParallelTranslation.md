# RHI Tracked State Parallel Translation Plan

Summary: Separate ordered state publication from translation capability and restore parallel encoding for stable tracked barriers.

Last reviewed: 2027-01-01

Status: Active
Completed:

## Current Status

Win64 Stage 4 passed the structural checks. Metal validation remains open.
The local receipt at `Build/Profiling/Tracy/tracked4-a5c1e41681` contains
`report.md`, `timeline.html`, raw Tracy and RenderTracing captures and scripts.
The tested revision was `a5c1e41681` plus the viewport mutation fix in this
stage. Restoring the foreground window recreated the Vulkan swapchain.
BeginDrawingViewport must register a mutation before swapping backing state.
The restored Debug all build passed. RHICommandListTests,
VulkanRHIIntegrationTests and VulkanQueueQualificationTests passed with
RHI validation on and off.

Sandbox GrayboxStage15 ran on RTX 3090, Win64-Debug-DurinEditor, 640 by 360,
default camera and pacing. After ten seconds of warmup, capture two six-second
Tracy samples per process in on/off/off/on order. All 1,002 foreground
checks passed. Trim three tick starts per edge. Compared with the
[pooled baseline](RDGPooledResourceOwnership.md#current-status) at `9cd59bd10a`,
median tick changed from 5.53 to 5.64 ms on and 4.19 to 4.16 ms off.
Median RenderSyncWait changed from 4.26 to 4.40 ms on (pipeline fence)
and 3.04 to 2.95 ms off (render fence). These separate runs do not
establish a speedup.

Both modes recovered GBuffer, four AO lists and VolumetricCloud.
The modal primary workload rose from 11 lists and 149 commands to 17
and 221. Seven chains replace six. Each has an empty close. Neither
validation-only pool jobs nor budget splits appeared. Separate loss-free
dependency captures showed four mutation gates releasing 1, 1, 2 and 3
chains. Buffer writes gated the first two groups and the last group.
Transient aliasing gated AO. With validation on, mean serial replay fell
from 3.48 to 2.87 ms but the per-tick intersection of owner idle and
worker translation rose from 1.21 to 1.81 ms. Investigate write placement
and ordered collection before changing the translation budget.

Stable graphics primaries resolve tracked internal barriers after
the [mutation prerequisite](../Runtime/Rendering/RHI/RHICommandExecution.md#submission-and-completion).
Workers capture physical owners and ranges while encoding. The execution
owner checks and commits them at [ordered handoff](../Runtime/Rendering/RHI/RHIResourceTransitions.md#vulkan-state-authority).

Stage 3 passed RHICommandListTests, RHIThreadTests,
RHIResourceTransitionValidationTests, RenderContractTests, RDGQualificationTests,
RendererRDGAllocatorTests, VulkanRHIIntegrationTests, VulkanQueueQualificationTests
and RendererSceneTests with RHI validation on and off. The primary
eligibility and ordering cases passed five additional iterations with
validation on. They cover late publication, worker resolution during a
blocked owner suffix, gaps in ordered collection and excluded backings.
Vulkan inline and threaded readback covered fresh and published sources
and restoration without an intervening CPU wait.

Stage 2 uses one
[resolved batch](../Runtime/Rendering/RHI/RHIResourceTransitions.md#recording-and-replay)
for ordinary transitions, split transitions and backend transfers. Tracked
sources retain access and pipeline masks independently of queue endpoints.
Tracked destinations restore access only. Begin freezes a tracked split
before the backend captures the backing.

The Stage 2 Win64-Debug-DurinEditor all build passed. With
`DURIN_RHI_VALIDATION=on` and `off`, all 13 targets passed, including
RHICommandListTests, RHIResourceTransitionValidationTests, RenderContractTests,
VulkanRHIIntegrationTests and VulkanQueueQualificationTests. Cases cover
fresh and shared masks alongside discard, a publication changed between
Begin and End, and rejection of an unscheduled source. Vulkan round trips
ran on separate queues in both the same and different families on RTX 3090.

Stage 1 uses a single owner pipe for serial translation and collection.
The last writer owns its signal. Inline cancellation now releases skipped
commands and retires any reserved serial before waking waiters. See the
[execution ordering contract](../Runtime/Rendering/RHI/RHICommandExecution.md#submission-and-completion).

On Win64-Debug-DurinEditor, RHICommandListTests, RHIThreadTests,
RenderContractTests, VulkanRHIIntegrationTests and RendererSceneTests
passed with RHI validation on and off. The primary ordering, delayed
inline recording and failed inline close cases also passed repeated runs
with `GTEST_REPEAT=20` in each mode.

Stage 0 established the publication boundary. The [executor](../Runtime/Rendering/RHI/RHICommandExecution.md)
owns effect declarations and the [resource contract](../Runtime/Rendering/RHI/RHIResourceTransitions.md)
defines physical publication. Alias resets now participate in mutation
ordering. Vulkan captures the access of a private immutable snapshot at
enqueue because later budget-driven polling cannot read tracked state.

The Stage 0 Win64-Debug-DurinEditor all build passed. Both `DURIN_RHI_VALIDATION=on`
and `off` passed all ten targets on Stage 0 revision `90cfc2644b`
with Vulkan on RTX 3090. Coverage included RHICommandListTests,
RHIResourceTransitionValidationTests, RHIThreadTests, RenderContractTests,
RendererRDGAllocatorTests, RDGQualificationTests, VulkanRHIIntegrationTests,
VulkanQueueQualificationTests, RendererSceneTests and SandboxGameplayTests.
Metal callers were migrated and source-reviewed. macOS compilation and
Metal execution remain outstanding.

## Goal

Keep physical state on RHI resources. Use the executor's mutation fence and
ordered handoff to bound read intervals. Leave RDG barriers in their owning
lists. Validation observes execution without adding scheduling edges.
Follow the [build](../Agents/BuildAndRun.md) and [test](../Agents/Testing.md)
workflows for each target.

## Implementation Stages

### Stage 0: Define execution effects and restrict tracked state writes

- [x] Separate translation capability and replay effects. Register mutations at command commit.
- [x] Restrict state access, migrate initialization and backing changes, and reset alias endpoints in RHI.
- [x] Migrate consumers and validate publication and alias behavior on the host.

### Stage 1: Verify mutation ordering

- [x] After Stage 0, gate readers on preceding writes and delay subsequent writes until all earlier readers finish.
- [x] Exercise consecutive serial mutations, delayed recording, cross-submission boundaries, cancellation and inline replay.

### Stage 2: Resolve complete transition state

- [x] After Stage 1, preserve access and source pipelines across ordinary and split transitions. Resolve split state once.
- [x] Check fresh, discard and cross-queue cases on Vulkan with validation enabled and disabled.
- [ ] Build on macOS and check Metal fresh, discard and single-queue fallback with validation enabled and disabled.

### Stage 3: Restore parallel tracked translation

- [x] After Stage 2, admit read-only barriers on stable independent primaries while retaining backing and ownership restrictions.
- [x] Verify that workers encode local barriers and only ordered handoff commits shared ownership.

### Stage 4: Verify the foreground workload

- [x] Compare GrayboxStage15 Debug foreground Tracy captures with RHI validation on and off against the pooled ownership baseline.
- [x] Audit the six raster lists, translated command counts, chain breaks, fence waits and RenderSyncWait. Check that validation adds no pool jobs.
- [ ] Close the outstanding Stage 2 macOS and Metal validation before completion.

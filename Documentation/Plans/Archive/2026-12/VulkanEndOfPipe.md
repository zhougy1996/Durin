# Vulkan End-of-Pipe Retirement Plan

Summary: Move native deletion behind ordered Vulkan queue signals and remove recording snapshots.

Last reviewed: 2026-12-25

Status: Archived
Completed: 2026-12-25

## Current Status

All four stages completed on Win64 Debug Editor with a GTX 1060 6GB.

- Stage 1 (3d8ac8595) passed 417 tests across the three targets below.
- Stage 2 (2f1669015) passed 157 Vulkan integration tests. A separate
  DURIN_RHI_VALIDATION=off run exercised early shared-buffer wrapper release
  without extra validation references.
- Stage 3 (bf588cfd4) passed 159 Vulkan integration tests including
  asynchronous enqueue and ordered callbacks, plus the validation-off case.
- Stage 4 on bf588cfd4 plus the snapshot removal passed 251 command list,
  13 thread, 9 allocator and 159 Vulkan integration tests, plus the
  validation-off case. VulkanAsyncComputeQualificationTests (7) and
  VulkanQueueQualificationTests (9) passed together. Timing is diagnostic only.

The async fixture now counts one preordered request per deletion batch on
the submission thread and one extra marker per physical queue. An earlier
queue qualification run crashed after an inline rendering thread exited
(20261225-124023-367884-27068-ctest.log). Standalone and combined reruns
passed without runtime changes. The cause remains unknown. Capture a crash
dump if it recurs.

## Goal

Follow UE 5.8 submission ordering and its Vulkan `EnqueueEndOfPipeTask`
model. Establish a boundary in constant work per physical queue independent
of recording count. Keep CPU replay, driver acceptance and GPU completion
distinct. Do not change Metal scheduling or use frame age as completion evidence.
Use the [build](../../../Agents/BuildAndRun.md) and [test](../../../Agents/Testing.md)
workflows on Win64 Debug Editor. Each stage depends on the preceding stage.

## Implementation Stages

### Stage 1: Order deletion after GPU handoff

- [x] Require explicit GPU submission for a deletion close. Preserve CPU-only fences
  and migrate direct callers, including context-free allocation fixtures.
- [x] Verify replay, handoff and wrapper destruction order with RHICommandListTests,
  RendererRDGAllocatorTests and VulkanRHIIntegrationTests.

### Stage 2: Protect recordings outside the submission stream

- [x] Defer sealing native deletes while a recording can still enter the stream.
  Check admission once per physical queue without enumerating signals.
  Allow already sealed work to retire independently.
- [x] Exercise a real shared buffer across a detached suffix, cancellation,
  submission and collection in VulkanRHIIntegrationTests.

### Stage 3: Chain Vulkan end-of-pipe tasks

- [x] Submit a completion marker per physical queue through the normal coordinator.
  Join completion events and the preceding task. Hand off native destruction
  without holding queue locks. Drain or quarantine work on failure and teardown.
- [x] Verify ordered callbacks, queue publication and deletion with
  VulkanRHIIntegrationTests. Retain the old snapshot API only until Stage 4.

### Stage 4: Remove recording snapshots and validate retirement

- [x] Remove the snapshot APIs and migrate their remaining tests to observable
  submission and lifetime behavior. Update the [runtime contract](../../../Runtime/Rendering/RHI/VulkanMemoryAndGPUCompletion.md).
- [x] Run RHICommandListTests, RHIThreadTests, RendererRDGAllocatorTests and
  VulkanRHIIntegrationTests. Check the submission qualification target for
  changes to queue ordering and native submit counts.

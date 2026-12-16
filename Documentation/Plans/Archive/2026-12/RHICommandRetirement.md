# RHI Command Retirement Plan

Summary: Retire translated command blocks and task captures independently of backend GPU resource leases.

Last reviewed: 2026-12-15

Status: Archived
Completed: 2026-12-15

## Current Status

Stage 0 completed [recording and translation P3](../../../Roadmaps/RHICommandRecordingAndTranslation.md)
after [command payloads](RHICommandPayloads.md) and [dispatch prerequisites](RHIDispatchPrerequisites.md).

The [execution contract](../../../Runtime/Rendering/RHI/RHICommandExecution.md#ownership-through-replay)
now separates translation inputs from retained GPU resources. Vulkan transfers
secondary allocation leases into the primary payload. Its acquire lambda
explicitly retains the viewport and selected back buffer with the semaphore
wait. Metal attaches the opaque lease to active and newly opened submissions,
retains native binding snapshots and owns readback completion state. Source
inspection covered both backends. Native Metal execution requires macOS.

On Windows MSVC x64, Win64-Debug-DurinEditor, cca13b00c plus the final P3
source and test changes passed all 19 affected targets. RHICommandListTests
passed 192 cases, including prefix capture retirement, cross-queue ownership,
parallel child release and an intermediate upload followed by replay failure.
VulkanRHIIntegrationTests and the selected renderer and editor scenarios
passed. MetalBindingPlanTests covers CPU behavior only. Subsequent edits
changed documentation only. No peak memory or frame timing claim is made.

## Goal

Keep the existing backend lease handoff and make its contents independent
of command storage. The replay owner transfers resource references before
native use. Serial segments share one resource set across all touched queues
and intermediate payloads. Each parallel translator writes to a private set.
Native staging allocations, readback requests and pending bindings remain
under backend ownership. Explicitly retain dependencies of native lambda work.

Retire a CPU batch after translation and late accounting. Preserve the
destruction walk for discard and exceptions. The parallel pass begin and
end commands are always adjacent. Combine them now so a future per-command
`ExecuteAndDestruct` cannot invalidate a pointer to the begin command.

## Implementation Stages

### Stage 0: Separate GPU leases from translated command storage

- [x] Audit Vulkan and Metal attachment, binding, transition, timing,
  upload, readback, viewport and child ownership. Replace batch and child
  storage leases with resource-only owners.
- [x] Show that CPU captures retire before delayed GPU completion and that
  required resources survive intermediate submission, multiple queues,
  missing SubmitToGPU, discard and replay failure.
- [x] Run command-list and affected coverage including Vulkan integration
  under the [build](../../../Agents/BuildAndRun.md) and [test](../../../Agents/Testing.md)
  workflows. Document the resulting lifetime boundary and platform coverage.

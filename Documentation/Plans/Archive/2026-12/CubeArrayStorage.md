# Cube Array Storage Plan

Summary: Enable native Vulkan cube arrays and qualify isolated face writes, copies and sampled views.

Last reviewed: 2026-12-27

Status: Archived
Completed: 2026-12-27

## Current Status

P1 of the [reflection roadmap](../../../Roadmaps/ReflectionEnvironment.md) follows
shared environment sampling at `67385c528`. The final changes passed
219 cases on Win64-Debug-DurinEditor with an RTX 3090 and Vulkan 1.4.351.
The combined selection covered `RHIInitializationTests`,
`RHIResourceViewValidationTests`, `RHITransferValidationTests`,
`VulkanRHIIntegrationTests` and `SkyBoxVulkanIntegrationTests`.
No cases were skipped. Only documentation changed after this run.

`CubeArrayFaceWriteCopyAndSample` initialized two RGBA16F cubes with two
levels each. A 2D UAV wrote blue at intensity 2 into layer 10, mip 1.
A transfer to a 2D image and reads through a full array, a single cube
and a one-cube subarray all preserved the exact half-float bytes.
The first cube, adjacent face and base level kept their sentinel values.
`CopiesSingleCubeMipIntoSecondCubeSlot` checks the full six-face transfer
range and rejects a one-face overrun at the RHI validation boundary.
Forced unsupported creation still uses the existing oversized 2D case.

The existing Metal headless fixture exercises second-cube sampling and
layered writes on RGBA8. Native Metal RGBA16F parity and a physical Vulkan
device without `imageCubeArray` were unavailable on this host. Keep the
exact format and usage query at local probe allocation. Do not emulate
array sampling on devices that lack it.

## Goal

Match UE 5.8 VulkanTexture, VulkanSRV and VulkanUAV ownership. Keep physical
face layers in Durin texture descriptors and transitions. The RHI already
expands cube view ranges once. Vulkan consumes the resolved ranges directly.
Enable the optional device feature without raising the renderer baseline.

## Implementation Stages

### Stage 0: Enable and qualify native cube arrays

- [x] Publish enabled capability and use cube-compatible creation and exact queries.
- [x] Replace blanket rejection with device and limit checks.
- [x] Exercise RGBA16F storage, transitions, copies and shader sampling on
  the second cube with distinct neighboring layers and levels.
- [x] Run targeted [native tests](../../../Agents/Testing.md), update the
  [RHI contract](../../../Runtime/Rendering/RHI/RHICapabilitiesAndVulkanStartup.md)
  and record platform coverage.

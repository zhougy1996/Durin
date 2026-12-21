# Rendering fallback contracts

**Status:** Open

**Last reviewed:** 2026-12-21

## Scope and verdict

Two P2 questions remain. [Post-process materials](../Runtime/Rendering/Materials/MaterialSceneInputs.md#rdg-inputs-and-binding)
now forward Input0 on graph-time rejection. Accepted draws require the declared
views. [Metal](../../Engine/Source/Runtime/MetalRHI/Private/MacOS/MetalDynamicRHI.cpp)
and Vulkan follow the [native creation contract](../Runtime/Rendering/RHI/RHICommandExecution.md#required-success-resource-creation).
[GBuffer visualization](../Runtime/Rendering/Pipeline/GBuffer.md) prepares draws
at pass construction. The separate cloud weather allocation and recording-time
cloud copy no longer exist. Water reflection remains optional.

## 1. P2 diagnostic display priority

[Post-process selection](../../Engine/Source/Runtime/Renderer/Private/Renderers/PostProcessRendering.cpp)
lets isolated AO replace an early base-pass visualization. A late visualization
wins over AO when available and leaves the ordinary input selected on rejection.
The result depends on when the diagnostic reads its source.

[Offscreen coverage](../../Engine/Tests/Native/EngineTests/Private/SceneRenderQualification.h)
checks that a successful late material visualization displaces AO. The
[invalid mode case](../../Engine/Tests/Native/EngineTests/Private/EditorGridVulkanTests.cpp)
requests isolated light capture without AO display. Compare both early and late
modes with AO display enabled before changing priority. Preserve the independent
capture and timing consumers and the magenta missing-channel diagnostic.

## 2. P2 cloud resource readiness

[Cloud preparation](../../Engine/Source/Runtime/Renderer/Private/Renderers/VolumetricCloudRendering.cpp)
stores temporal and composite readiness per view. The
[renderer](../../Engine/Source/Runtime/Renderer/Private/Renderers/VolumetricCloudRenderer.cpp)
also checks its shared payloads. Removing the flags could change which payload a
view observes if another view prepares resources before graph construction.
Verify the ordering with mixed full-resolution and reconstructed views in both
orders. Full-resolution views still publish history rejection without a temporal
shader. Preserve [history publication](../Runtime/Rendering/Features/VolumetricCloudTemporalReconstruction.md)
when composition is skipped.

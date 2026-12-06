# Rendering fallback contracts

**Status:** Open

**Last reviewed:** 2026-12-06

## Scope and verdict

This review follows the scene renderer from view preparation and mesh admission through lighting, clouds, water, post processing, output and feedback. It also covers environment capture and RDG queue selection. The debug-output migration has Win64 Vulkan pixel evidence. The remaining candidates are source findings and need their own tests before changing behavior.

## Post-process material decision

A rejected material now forwards Input0 and its view rectangle during graph
construction. The scene layout, required providers, uniform and samplers are
checked before allocating the effect target. An accepted material reads and
writes separate HDR textures. Display mapping performs format conversion.
Neither a cropped rectangle, split view nor Bloom requires an identity copy.

The remaining copy handles a recording-time sampled-view failure. For example,
Metal may fail to create the depth view while Input0 remains readable. Downstream
passes already reference the distinct target, so the renderer retains the copy
shader and PSO for this case. Win64 Vulkan qualification compares constrained,
split and Bloom output against the pre-change baseline and separately injects
late failure with Bloom. [Material scene inputs](../Runtime/Rendering/Materials/MaterialSceneInputs.md)

## Cloud composite decision

Composition requires a prepared spatial route and the graph's density, weather,
sampler and depth inputs. A missing spatial input forwards the base scene and
creates no temporal candidate or composite target. When only composition is
unavailable, valid reconstruction can still publish view history. A failed
draw during recording copies base color into the composite target already
declared to downstream passes. Publication occurs in the temporal pass.

The Win64 Vulkan regression keeps one view state across disabled clouds,
normal reconstruction, rejected composition, a missing spatial density binding,
and a late composite failure. The committed sequence at display is 0, 1, 2,
2 and 3. Before admission moved to graph construction, the missing binding
still scheduled a history attachment and skipped its draw. The next use of
the spare failed Vulkan transition validation even though the prior frame's
display pixels matched base color.

UE 5.8 skips composition for an ineligible view or invalid volumetric render
target in `Renderer/Private/VolumetricRenderTarget.cpp`. An invalid previous
frame selects the reconstruction shader's history-unavailable permutation.
[Cloud temporal reconstruction](../Runtime/Rendering/Features/VolumetricCloudTemporalReconstruction.md)

## Single-layer water reflection decision

Water shading owns the HDR color, depth and view result. Sky reflection adds
specular to the same color attachment when its pipeline, environment inputs
and uniforms are available. Graph construction can omit the reflection pass
and forward the shading result directly.

In the pre-change Vulkan fixture, a missing reflection view uniform failed the
view before HDR capture. With graph-time admission the frame succeeds and its
96 × 96 RGBA16F image matches disabled reflection byte for byte. A rejected
water shading draw still returns `RendererResourcesUnavailable` and produces
no HDR capture, including when the reflection uniform is also unavailable.
[Single-layer water pass contract](../Runtime/Rendering/Pipeline/GBuffer.md#single-layer-water)

## Ranked candidates

| Priority | Current behavior and cost | Proposed decision and verification |
| --- | --- | --- |
| 4. Standalone cloud weather | Scene preparation supplies the shared white texture for absent weather. The standalone cloud renderer can allocate, upload, transition and retain a separate white texture for the same sampling purpose. [Scene resource preparation](../../Engine/Source/Runtime/Renderer/Private/Renderers/SceneRenderPreparation.cpp) · [Standalone cloud renderer](../../Engine/Source/Runtime/Renderer/Private/Renderers/VolumetricCloudRenderer.cpp) | Consider sharing the default resource while retaining the white-weather contract. Verify standalone startup, sampled red-channel equivalence on both routes and device resource recreation. |
| 5. Diagnostic precedence | With both diagnostics requested, failed early emissive debug leaves isolated AO eligible for display. Failed late material debug selects the ordinary post-process input even if isolated AO was produced. The isolated pass can also have a capture or timing consumer. [Post-process selection](../../Engine/Source/Runtime/Renderer/Private/Renderers/PostProcessRendering.cpp) · [Isolated diagnostic](../../Engine/Source/Runtime/Renderer/Private/Renderers/DeferredDirectionalLightingRendering.cpp) | Consider a single documented display priority for simultaneous diagnostics. This changes pixels for overlapping requests. Preserve independent capture and timing. The offscreen test exercises both orders and the missing-channel magenta diagnostic. |

## UE 5.8 comparison

- In Renderer/Private/PostProcess/PostProcessVisualizeBuffer.cpp, the overview returns a graph-authored screen-pass texture. The path that keeps scene color handles an override output explicitly. UE also labels a tile for a material unsupported on mobile. This supports choosing a texture at graph construction while retaining visible diagnostics.
- FPostProcessMaterialInputs::ReturnUntouchedSceneColorForPostProcessing in Renderer/Private/PostProcess/PostProcessMaterial.cpp distinguishes format conversion and uses FScreenPassTexture::CopyFromSlice with the override output. The target and slice determine whether an identity copy can be removed.
- Renderer/Private/VolumetricCloudRendering.cpp uses shared system dummy textures and checks cloud history validity. Renderer/Private/SingleLayerWaterRendering.cpp selects the reflection technique separately. These are design references. Durin's handling of allocation failure and simultaneous diagnostic requests remains a local contract.

## Other paths reviewed

| Path | Behavior worth preserving |
| --- | --- |
| Forward, GBuffer and mesh submission | Required scene attachments gate publication. Rejected individual draws leave other records available for lighting. Direct drawing covers unsupported or ineligible indirect groups, and vertex factories without GPUScene support can require primitive uniforms. [GBuffer contract](../Runtime/Rendering/Pipeline/GBuffer.md) |
| Lighting, directional shadows, Contact Shadow, GTAO and environment maps | Disabled or unavailable optional inputs have defined neutral values. White visibility and AO, a correctly typed shadow array, and black environment inputs also satisfy shader binding requirements. Removing a duplicate allocation requires preserving the resource type, range, sampler and sampled value. [Deferred lighting](../Runtime/Rendering/Features/DeferredDirectionalLighting.md) |
| Temporal history, HZB and environment capture | Invalid history uses the current frame. Culling feedback and generated environment resources require a completed, compatible result before publication. Reusing a partial or stale result can affect subsequent frames. [Cloud history](../../Engine/Source/Runtime/Renderer/Private/Renderers/VolumetricCloudRendering.cpp) · [Occlusion](../../Engine/Source/Runtime/Renderer/Private/Renderers/SceneOcclusion.cpp) · [Environment capture](../../Engine/Source/Runtime/Renderer/Private/Resources/EnvironmentLightingResources.cpp) |
| RDG queues, output and editor overlays | Single-queue execution supports devices without independent compute. The final view-success gate prevents post processing and editor overlays from presenting a failed view. [Queue selection](../../Engine/Source/Runtime/RenderCore/Private/RDG/RDGExecution.cpp) · [Editor overlay](../../Engine/Source/Runtime/Renderer/Private/Renderers/EditorAssistanceRendering.cpp) |

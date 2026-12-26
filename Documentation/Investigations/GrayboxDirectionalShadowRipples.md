# Graybox Directional Shadow Ripples

**Status:** Open

**Last reviewed:** 2026-12-26

## Scope And Verdict

A regular ripple pattern crosses the lit floor of Sandbox GrayboxStage15 on
both Metal and MoltenVK. It reduces the apparent smoothness of a flat surface
even when the camera is stationary. The [Graybox baseline](../Plans/MetalRHIParity.md#graybox-rendering-baseline)
isolates the effect to directional shadows on one Mac. The cause and the
behavior on native Win64 Vulkan remain unknown.

## Verified Findings

Use the fixed overhead view in the baseline. Inspect the red channel of the
final 8-bit image in the inclusive rectangle x=260–340, y=150–210, measured
from the top left. All 4,941 pixels resolve to the floor in the ID map.
Average the absolute difference between each horizontally adjacent pair
within that rectangle (4,880 pairs). This measures local variation on the
floor away from wall edges. It is a diagnostic, not a quality threshold.

| Directional shadow setting | Mean absolute difference in red codes | Observation |
| --- | ---: | --- |
| 2048 per cascade, default settings | 1.565 | Visible bands on both Mac backends |
| 2048, contact shadows disabled | 1.565 | Metal frame identical to default |
| 4096, contact shadows disabled | 0.692 | Bands weaker on Metal |
| Directional shadows disabled | 0.037 | Bands disappear along with the wall shadows on Metal |

The local raw frames are under `Build/Graybox/` in `metal/lit`, `vulkan/lit`
and `shadow/{lit,nocontact,highres,unshadowed}`. Each contains tightly packed
640×360 SRGBA8 pixels. The three Metal control captures share the same
camera, light, material, exposure and FXAA settings. The contact toggle
had no observable effect in this view. It does not establish whether the
contact pass contributed before the toggle.

## Open Questions

The [directional shadow contract](../Runtime/Rendering/Features/DirectionalShadows.md)
and [atlas allocation](../../Engine/Source/Runtime/Renderer/Private/Renderers/DirectionalShadowRenderer.cpp)
define cascade resolution and sampled D32 storage. The
[receiver shader](../../Engine/Shaders/Slang/Lighting/DirectionalShadow.slang)
projects and filters comparison taps. Inspect cascade index, receiver versus
stored depth and tap coverage at adjacent bright and dark pixels. Vary bias
and filter quality independently at fixed resolution to distinguish
self-shadowing from sampling artifacts. Check wall contact and motion before
choosing a fix. The higher resolution is a diagnostic control only.

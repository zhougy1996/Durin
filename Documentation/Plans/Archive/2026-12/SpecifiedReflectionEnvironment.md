# Specified Reflection Environment Plan

Summary: Publish specified sphere captures into native scene storage and compose indirect specular in opaque deferred lighting.

Last reviewed: 2026-12-27

Status: Archived
Completed: 2026-12-27

## Current Status

P2 of the [reflection roadmap](../../../Roadmaps/ReflectionEnvironment.md) completed on Vulkan from base ea67ea3e1.
The Vulkan device tier does not guarantee cube arrays. Use a capture-enabled
deferred entry only when a scene has resident captures. Material shader
selection for optional arrays in forward shading remains a separate dependency.
Keep forward and water on sky lighting until they can select that capability.

On Win64 Debug Vulkan, the metallic HDR pixel test uses sky as 1. It checks
4 at the small sphere center, 3 with equal small/large coverage, 2.5 with
equal small/sky coverage, 2 after disabling sky, and black after removal.
Opposite Y faces distinguish parallax from uncorrected lookup. Two spheres
share a slot. Holding 16 snapshots blocks replacement until a reader releases
its slot. This uses normal frame retirement without a runtime wait.

The 15 passing native targets cover editor, world, reload, scene, shader, material, sky,
water, graybox and Vulkan RHI integration. The P1 sampling fixture now uses
reflected slots to satisfy the fixed-binding contract. Native Metal and
Bistro visual comparisons remain unverified.

## Goal

Use the existing scene update, GGX filter and GPU retirement queue.
Admit at most 16 ready sphere descriptions and 16 unique filtered cubes per scene
with one update in flight. Prefer small spheres and share specified sources.
Keep diffuse SH independent. Apply the BRDF once to blended incident light.

## Implementation Stages

### Stage 0: Publish and shade specified sphere captures

- [x] Register immutable component data and snapshot completed slots per view.
- [x] Validate replacement, removal and capacity with retained readers.
- [x] Validate projection, overlapping spheres and remaining sky in rendered HDR.
- [x] Update runtime contracts and run affected [native tests](../../../Agents/Testing.md).

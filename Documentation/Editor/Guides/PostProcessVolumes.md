# Author Post Process Volumes

Summary: Apply a global effect, author a smooth local transition and check camera overrides.

Last reviewed: 2026-12-22

## Check a global effect

1. In a lit viewport, right-click the level in World Outliner and choose
   **Add Actors > Post Process Volume**. Check **Infinite Extent (Unbound)**.
2. Expand **Settings** and add a **Post Process Materials** entry. Choose
   `/Engine/BufferVisualization/M_PP_BaseColor` with weight 1. Geometry
   should show its base color and the background should turn black.
3. Toggle **Enabled** without moving the camera. Disable other effects
   when comparing with the original lighting. Undo the assignment or
   clear the entry to remove it. Only PostProcess materials and their
   instances are valid. Older catalog entries may require loading to
   determine their domain.
4. Save the level to retain the references. For local effects clear
   Unbound, position and rotate the box, then set **Blend Radius** in
   world units. The viewport outline shows the box and its falloff.
   Unbound mode retains the local settings for later use.

## Fade two instances

A constant BaseColor graph switches on at any positive weight. Weights
interpolate material parameters. To fade smoothly, author a parent whose
defaults reproduce the input.

1. Make an unlit PostProcess parent with **Is Blendable** enabled at
   the before-bloom location. Connect the RGB of
   `PostProcessInput0 + Amount * Tint` to Emissive Color. Use a scalar
   Amount and a four-channel vector Tint, both defaulting to zero.
2. Make two instances with Amount 1. Set one Tint to red and one to
   green. Use two local volumes with the same center, unit half extents,
   unit scale, radius 100 and volume weight 1. Assign red at entry
   weight 0.25 and priority 0, green at weight 0.5 and priority 1.
3. With the camera inside both boxes and camera overrides off, expect
   Amount 0.625 and Tint RGB (0.125, 0.5, 0). This adds (0.078125,
   0.3125, 0) in linear RGB before display conversion. Move along local
   X to 51 for half falloff and 101 to remove both contributions.
   The final display also applies exposure and tone mapping.
4. To check a camera alone, disable both volumes and assign red at
   entry weight 0.25 to the camera with camera weight 1. Expect a red
   increase of 0.0625. A camera weight of zero suppresses camera entries
   only. Compare the camera preview and play view from the same origin.

Higher volume priority applies later. Material priority controls draw
order. Keep textures and static choices consistent across instances.
Disable **Is Blendable** for separate draws. Each instance still fades
from the parent defaults at its own weight. In the example above, the
two draws add (0.0625, 0.25, 0) inside both boxes because each weight
scales both Amount and Tint. Older graphs load with this option disabled.
Check their defaults before enabling grouping.

Durin supports oriented boxes, unbound volumes, manual Exposure EV with
an override checkbox and weighted PostProcess materials. UE brush shapes,
automatic exposure and the full UE settings catalog are outside this
workflow. See [volume behavior](../../Runtime/World/LevelSystem.md#post-process-volumes)
and [material composition](../../Runtime/Rendering/Materials/MaterialSceneInputs.md#volume-and-camera-composition).

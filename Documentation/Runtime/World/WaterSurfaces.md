# Water Bodies

Summary: Define ocean, lake, and river coverage, query the surface in world space, and render the bodies in a shared Water Zone.
Modules: Water

Last reviewed: 2026-12-30

## Authoring

Enable the Water plugin and build its [plugin inventory](../../Workspace/Plugins.md). Place an `AOceanActor`, `ALakeActor`, or `ARiverActor`. Their root components hold editable body data. Transforms support translation, yaw, and positive uniform scale. Coverage, elevation, and river widths follow the transform. Wave lengths, wave amplitudes, and flow speed use world units.

- An ocean uses a centered rectangular extent and polygon exclusions. Its actor Z sets sea level.
- A lake uses an implicitly closed polygon. Its actor Z sets the water level.
- A river uses an open piecewise-linear spline. Each point stores a local 3D position, full width, and downstream speed. Adjacent spans share a bounded miter cross-section. Triangular patches define coverage and interpolate height and flow across the ribbon. Ends have flat caps.

Ocean and lake boundaries include their edges. An ocean exclusion also includes its edge. Polygons use an even-odd interior rule and require finite vertices and nonzero signed area. Author the river as an ordered downstream path with a nonzero horizontal span on each segment. Ocean and lake bodies can reference an optional Water Waves asset. Generate a new spectrum through the existing Water Waves asset definition.

## World queries

The Water module registers `DWaterSubsystem` before supported Worlds initialize. Body components register on attachment and unregister on removal. Retrieve the subsystem from the World and call `QueryWater` with a world position. It samples vertically at world XY and selects the highest-priority covering body, breaking ties by the lexical order of the body object path. Call a component's `QueryWater` to sample that body directly. The result gives base and displaced surface positions and normals and a downstream flow vector. The body pointer is borrowed for immediate use on the game thread.

Both query entry points accept an explicit time in seconds and use the Float32 time supplied to materials. The subsystem can also sample its default elapsed clock. Level water evaluates Gerstner waves in world XY with double-precision phase arithmetic and inverts horizontal displacement at the query point. The authored footprint decides coverage. Body queries operate before a render scene exists and through render-scene changes.

## Water Zone rendering

Place one `AWaterZoneActor` to render the registered bodies in the World. Its XY position centers a world-aligned square lattice. Set the tile count, tile size, and fine cells per tile on the zone component. The component rebuilds after body, material, or coverage edits. Multiple water body types share the lattice. Each occupied tile publishes sections for the bodies that own part of it. Exact polygon clipping uses the same body order and base surface coverage as gameplay. River triangle edges partition the height and normal interpolation.

Each section has fine and coarse interiors for per-view static mesh LOD. All four edges retain the fine lattice and share the same clipping lines, including where two LODs meet at a corner. Coverage and triangle budgets limit mesh construction. The zone diagnostic reports rejected input and CPU water queries remain available. A zone rebuild publishes the complete set of tiles for the new coverage.

The zone uses `WaterZoneSurface` by default. Its `WaterZoneGerstner` function evaluates the plugin shader body `GerstnerWaves.slang` for the [Single Layer Water shading pass](../Rendering/Pipeline/GBuffer.md#single-layer-water). The zone supplies zone-relative XY and the resolved steepness through UV channels. Each tile supplies a one-based water body index in Primitive Custom Data channel 0. Index zero is reserved for surfaces without a body.

The world Water subsystem publishes an immutable `WaterData` buffer before registering the new tiles. Its first float4 stores the body count in X. Each body entry stores an absolute float4 offset and wave count in XY. Equal zone-relative spectra share the same range. Each nonzero wave stores angle, amplitude, wavenumber and phase. The renderer binds the buffer only for stages that read it. Previews without a zone use an empty table. Missing bodies and empty spectra yield zero displacement and an up normal.

The zone calculates phase at its origin in double precision before narrowing. Query and material evaluate four inverse steps of the horizontal Gerstner map. The material uses the renderer's material seconds for both depth and color and applies the resulting height as vertical displacement. The mesh footprint therefore preserves ownership at shorelines and river mouths.

The zone serializes its material reference for Cook discovery. For a level saved with an empty material override, save the default or add `/Plugins/Water/Materials/WaterZoneSurface` as an explicit Cook root to support the runtime fallback.

River tiles carry along-channel distance, cumulative travel time, speed, and downstream direction from the cached river triangles. Clipped vertices evaluate the field on the owning triangle, and both mesh LODs use the same field on their shared borders. The default material uses speed and interpolated direction to move ripples through bends.

A positive `MouthBlendWidth` enables a visual river mouth transition measured in world units. When building the mesh, Water Zone chooses the highest-ranked ocean below the river in the ownership order whose coverage contains the downstream cap midpoint. The transition feathers inward from the cap and banks that touch this ocean. At contact, the rendered river surface uses the ocean's height, world-anchored wave phase, and slope. The default material fades river ripples as the ocean contribution increases. Both render LODs sample the same fine lattice at the contact edges. Wherever the river owns a point, CPU queries return the height, normal, and flow from the river geometry, including inside the visual transition.

The [native shader call](../Rendering/Materials/MaterialExpressionBuilding.md#expression-emission)
in `WaterZoneGerstner` takes zone XY, steepness, time and sixteen Float4 wave
records. Each record packs angle, amplitude, wavenumber and phase. The Water
plugin loads `/Plugins/Water/GerstnerWaves.slang` and returns the unnormalized surface
normal in XYZ and height in W. River-mouth blending uses the normal's slope
before the final tangent-space normalization.

### Surface detail

`WaterZoneSurface` passes the tangent normal from `WaterZoneGerstner` to
`WaterTextureSurface` through its only input. Edit the ten Water Detail scalar
defaults and the separate `WaterSurfaceDetailNormal` texture default in that
function. It samples `WaterSurfaceDetailNormal` four times
per layer in world XY. The four diagonals have staggered phases and slightly
different speeds. The function blends the near and far slopes by camera distance,
attenuates the far layer at grazing angles, and combines the detail with the
wave normal using reoriented normal mapping. Detail fades with the ocean weight
in a river mouth. It affects shading only. Water height and CPU queries are unchanged.

For each repeat period, the material wraps the high part of the view origin,
adds the low part and wraps again. The low part can span several tiles far
from the world origin. Adding the view-relative pixel position after both
reductions keeps the texture phase stable and the sampling gradients continuous.

Edit the **Water Detail** group on a material instance. Repeat is the width of
one texture tile in meters. Speed sets the base UV travel per axis in tiles per
second. Set both speeds to zero to freeze the detail or both strengths to zero
to inspect the underlying wave normal.

| Parameter | Default | Effect |
| --- | ---: | --- |
| `WaterNearRepeat` / `WaterFarRepeat` | 4.5 / 16 | Near and far tile widths in meters |
| `WaterNearSpeed` / `WaterFarSpeed` | 0.043 / 0.016 | Near and far motion in tiles per second |
| `WaterNearStrength` / `WaterFarStrength` | 0.21 / 0.105 | Scale of each layer's average slope |
| `WaterDetailStart` / `WaterDetailLength` | 16 / 44 | Start and length in meters of the smooth transition. Far detail takes over at 60 m. |
| `WaterFresnelPower` / `WaterGrazingStrength` | 4 / 0.55 | Angular falloff exponent and far slope multiplier at grazing incidence |

### River flow

`WaterRiverFlowmaps` receives the surface normal from `WaterTextureSurface`
through its only input. The function owns the ten River Flow scalar defaults
and the `RiverFlowNormal` texture default. Both functions expose their
[parameters](../Rendering/Materials/MaterialSystem.md#reusable-functions) to
instances of `WaterZoneSurface` without forwarding pins.
It converts the tangent-space direction in UV3 back to world XY and uses the
speed in UV2.y to move two scales of normal detail downstream. Each layer
crossfades two samples half a cycle apart. A sample wraps only at zero weight,
limiting texture stretch. Smooth world-space phase noise staggers the resets
across the channel. Reoriented normal mapping combines the layers with the
incoming normal. The river contribution vanishes at zero current and at full
ocean weight. These parameters affect shading only.

Edit **River Flow** on an instance of `WaterZoneSurface`. The independent
`RiverFlowNormal` texture defaults to `WaterSurfaceDetailNormal`.

| Parameter | Default | Effect |
| --- | ---: | --- |
| `RiverLargeRepeat` / `RiverSmallRepeat` | 6 / 1.65 | Width of each texture tile in meters |
| `RiverLargeCycle` / `RiverSmallCycle` | 2.3 / 1.1 | Seconds per cycle at unit speed multiplier. Shorter cycles reduce stretching in sharp bends. |
| `RiverLargeStrength` / `RiverSmallStrength` | 0.17 / 0.085 | Maximum slope contribution of each layer |
| `RiverFlowSpeed` | 1 | Multiplier on animation time. Zero freezes the pattern. |
| `RiverFullStrengthSpeed` | 1.6 | Current in m/s at which both layers reach full strength. Below it the multiplier is the square root of the speed ratio. |
| `RiverNoiseScale` / `RiverNoiseAmount` | 9 / 0.32 | Noise repeat in meters and maximum phase offset in cycles. Set amount to zero to synchronize resets. |

## Sandbox demo

Open `/Game/Levels/WaterBodiesDemo` in the Sandbox project. Use the `RiverMouth` and `CoastOverview` cameras to inspect the junction and the whole shoreline. The ocean uses `CoastalSwell`, the lake uses `LakeRipples`, and the sloping river's higher priority gives it ownership at the mouth with a three-meter transition. Each spectrum is stored with its body as an asset reference.

To regenerate the level, run `Scripts/Examples/CreateWaterBodiesDemo.py` in an empty writable Sandbox level with [Editor Python](../../Editor/Guides/PythonScripts.md) enabled, then save the level. Include `/Game/Levels/WaterBodiesDemo` and `/Engine/Materials/DefaultMaterial` as explicit [Cook roots](../Assets/Build/Cooking.md#primary-asset-policy-and-cooked-discovery). The level retains the water material and wave assets through its component references. The engine selects `DefaultMaterial` at runtime for fallback shading. The [Water Body System Plan](../../Plans/Archive/2026-12/WaterBodySystem.md) records the Win64 Game validation.

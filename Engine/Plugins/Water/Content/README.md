# Water plugin content

| Asset | Role |
| --- | --- |
| `Materials/WaterZoneGerstner.dasset` | Material function that evaluates Water Zone wave lanes and produces vertex displacement and surface normals |
| `Materials/WaterTextureSurface.dasset` | Combines four-way near and far ripples with the wave normal |
| `Materials/WaterRiverFlowmaps.dasset` | Advects two scales of river normals along the local current and fades them at the ocean |
| `Textures/WaterSurfaceDetailNormal.dasset` | Default tiling texture for the independent open-water and river normal parameters |
| `Materials/WaterZoneSurface.dasset` | Default Single Layer Water material used by the zone |
| `Waves/CoastalSwell.dasset` | Directional Gerstner swell for the demo ocean |
| `Waves/LakeRipples.dasset` | Lower-amplitude Gerstner spectrum for the demo lake |

See the [water body contract](../../../../Documentation/Runtime/World/WaterSurfaces.md).

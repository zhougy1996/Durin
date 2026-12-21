# Volumetric Cloud Lighting and Shadows

Summary: Defines production cloud single scattering, self-transmittance, ambient contribution, directional receiver visibility, fallback, lifetime, and qualification budgets.

Modules: Renderer

Last reviewed: 2026-12-22

## Selected light and cloud radiance

Cloud radiance and self-transmittance use the forward main directional light.
The renderer copies
its direction and scene-linear color multiplied by intensity into the immutable
cloud parameter block. Ambient radiance is the same color multiplied by the
light's ambient intensity. With no eligible light both colors are zero, the
receiver-shadow route is identity, and cloud rendering remains otherwise valid.

The compute and fragment shaders share the same bounded
single-scattering equation. The fixed first-version phase is Henyey-Greenstein
relative to isotropic with `g = 0.35`:

`P(cosTheta) = (1-g^2) / (1+g^2-2g*cosTheta)^(3/2)`

For each view-ray step, direct radiance is
`Tview * (1-Tstep) * P * Tlight * LightRadiance`; ambient radiance is
`Tview * (1-Tstep) * Ambient * AmbientRadiance`. The view ray, nested light ray and cloud shadow map use
[one density function](../../../../Engine/Shaders/Slang/VolumetricCloudDensity.inl)
for height falloff, base and detail textures, weather, coverage and erosion. RGB remains premultiplied scene-linear radiance, alpha remains
transmittance, and composition remains
`Cloud.rgb + Cloud.a * Scene.rgb`.

The selected directional-light identity, direction, color, intensity, and
ambient intensity participate in the cloud history key. A radiance-changing
light mutation therefore rejects temporal history; ordinary stable camera
motion remains eligible.

## Directional receiver visibility

Directional lights participate in atmosphere selection by default
(`bAtmosphereSunLight`, index 0). Each view selects the brightest visible
atmosphere light by linear luminance per index (0 or 1), breaking ties by
component ID. Forward priority does not affect this selection. The winner
must enable `bCastCloudShadows` independently of `bCastShadows`. Existing
scenes without this field default to off. Call `SetCastCloudShadows(true)`
on the intended light to restore receiver shadows. Assign distinct indices
to cast cloud shadows from two directions.

`FVolumetricCloudShadowRenderer` traces a 512 × 512 orthographic map per
eligible light in each Lit view. The camera anchors a 20 km square in the
plane perpendicular to the light. The center snaps to world-space texels
before translation to view-relative coordinates. Camera rotation, projection,
depth convention, viewport and output resolution do not enter map generation.

Compute and fragment routes sample the height slab at step midpoints. The
trace is bounded to 20 km on either side of the light plane. Sample counts
are 4, 6, 8 and 8 for `Performance`, `High`, `Epic` and `Reference`. Each
`RGBA16_FLOAT` texel records signed cloud front distance toward the light
in km, mean extinction per km, maximum optical depth and a reserved channel.
Empty texels store zeros. Maps are regenerated each eligible view.

Each directional draw projects its translated receiver position onto the
same plane. For each of four neighboring texels it evaluates
`exp(-min(maxOpticalDepth, meanExtinction * max(frontKm - receiverKm, 0)))`
and bilinearly interpolates the transmissions. This approximates the density
between the first and last occupied steps by its mean. Attenuation fades to
zero over the outer 5% of the map and stays zero beyond its bounds.
`CloudShadowStrength` and `CloudShadowOnSurfaceStrength` multiply the
attenuation. Both default to one. A zero weight skips the pass.
Shadow debug displays full-column transmission for the first available map.

Deferred directional lighting multiplies the existing geometric visibility,
contact visibility, and cloud visibility. Cloud visibility affects only the
corresponding directional-light contribution. Environment/ambient, emissive, sky,
clear color, Unlit, translucency, and the cloud composite are unchanged. A
missing, invalid, disabled, or failed cloud-shadow producer binds the white
identity texture and does not fail the containing view. The producer checks
its density inputs, sampler, uniform and route resources before publishing
the RDG texture. Only the deferred receiver uses GBuffer depth for position
reconstruction. The debug composite reads the map directly.

## Routes, diagnostics, and lifetime

The producer prefers synchronous compute when its shader, canonical
sampled/storage target views, and public dispatch limits are complete. A
matched fullscreen fragment producer is the explicit fallback. Both use the
same uniform layout and shader density helper. Vulkan integration compares the
three optical channels across both routes and checks that invalidating the
camera projection and viewport leaves each map byte-identical.

Per-view diagnostics expose enabled state, route/reason, draw or dispatch
count, sample work, active bytes, retained bytes, identity fallback, and
lighting-sensitive history behavior. Timing and capture sinks identify the
shadow route independently from complete cloud-route timing.

Each light uses 2 MiB of logical texture storage at any output resolution.
The selected route declares a transient graph target. The
[frame resource lifetimes](../Pipeline/RendererFramePreparation.md#resource-lifetime-classes)
own allocation and retention. Feature shader/pipeline payloads follow Renderer
resource generations and complete-or-null publication for the requested generation. Invalidation
and shutdown release feature payloads and views without a device-idle wait.

## Qualification

The [`VolumetricCloudQualificationTests`](../../../../Engine/Tests/Native/EngineTests/Private/VolumetricCloudQualificationTests.cpp)
frozen gate is NVIDIA GeForce RTX 3090 / Vulkan 1.4.325 at 3840x2160. It
runs six deterministic frames per tier with static, translated, rotated, and
cut cameras, and executes explicit inline and threaded lanes. Production tiers
render the cloud body at 1920x1080 and reconstruct temporally. The shadow
map stays at 512x512. Image and history acceptance are defined by
[Temporal Reconstruction](VolumetricCloudTemporalReconstruction.md#qualification).
Each timed frame executes the shadow, spatial, temporal and composite passes
in one RDG graph. The complete-route query surrounds graph execution. Shadow
timing uses a separate run. Each run uses 12 warm-up and 48 measured frames
per tier. The budget counts allocator retention, the extracted full-resolution
output and the view history. Extraction removes the output from the pool.

| Tier | Complete median / p95 | Shadow median / p95 |
| --- | ---: | ---: |
| `Performance` | 20 / 32 ms | 4 / 32 ms |
| `High` | 26 / 40 ms | 6 / 32 ms |
| `Epic` | 32 / 48 ms | 8 / 32 ms |
| `Reference` | 60 / 80 ms | 12 / 32 ms |

`High` median must be at most 80% of `Reference`. The fixture requires at most
224 MiB complete-cloud retained bytes, exact target extent and sample work,
complete output, and the selected compute route. These are qualification
budgets, distinct from the shared allocator's structural policy.
Historical measurements and rollout decisions remain in the
[Cloud Lighting and Shadows plan](../../../Plans/Archive/2026-08/VolumetricCloudLightingAndShadows.md).

`VolumetricCloudSceneContractTests`, `RendererSceneVulkanTests`,
`RenderShaderContractTests`,
`VolumetricCloudVulkanTests`, `VolumetricCloudSceneVulkanTests`, and
`VolumetricCloudQualificationTests` cover selected-light mutation, uniform and
reflection layout, compute/fragment parity, scene integration, fitted views,
fallback, retry, invalidation, release, both executors, and the named 4K gate.

## Related documentation

- [Volumetric cloud spatial rendering](VolumetricCloudSpatialRendering.md)
- [Volumetric cloud temporal reconstruction](VolumetricCloudTemporalReconstruction.md)
- [Volumetric cloud scene contract](VolumetricCloudSceneContract.md)
- [Deferred directional lighting](DeferredDirectionalLighting.md)
- [Directional shadows](DirectionalShadows.md)
- [Volumetric Cloud Rendering roadmap](../../../Roadmaps/Archive/2026-08/VolumetricCloudRendering.md)

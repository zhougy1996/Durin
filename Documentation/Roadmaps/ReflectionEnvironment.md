# Reflection Environment Roadmap

Summary: Share indirect specular lighting across sky, local captures and screen traces, then add explicit glass transmission.

Last reviewed: 2026-12-27

Status: Active
Completed:

## Current Status

Source audit at `2c13e67f3` against the local UE 5.8 tree is complete.
[Shared environment sampling](../Plans/Archive/2026-12/SharedEnvironmentSampling.md) completed P0.
[Cube array storage](../Plans/Archive/2026-12/CubeArrayStorage.md) completed P1 on Vulkan.
[Specified reflection environment](../Plans/Archive/2026-12/SpecifiedReflectionEnvironment.md) completed P2 for deferred lighting on Vulkan.
P3 is next for explicit six-face scene capture.

## Outcome

A smooth metal can reflect nearby architecture with the sky off. A screen trace
that leaves the view falls back continuously to local radiance and then the sky.
A window can transmit the opaque scene while retaining its own reflected light.
Scene replacement and concurrent views cannot expose partial or recycled captures.

## Milestones

Each milestone names a proposed child plan. Activate it when its dependencies
hold and implementation starts. P0 through P5 are required.

- [x] P0: **Shared environment sampling**. Start from the current sky renderer.
  Record a sky-only baseline, decouple the BRDF LUT and unify filtering and
  sampling conventions. Exit when deferred, forward and water preserve their
  sky response, a missing sky leaves a usable BRDF path, and refresh and
  teardown still pass under in-flight use.
- [x] P1: **Cube array storage**. Use P0's format and mip contract. Exit when
  the RHI and supported devices can write, copy and sample an isolated face
  and mip of a second cube without touching its neighbor, including transitions
  between writes and reads. Record backend coverage and remaining platform gates.
- [x] P2: **Reflection Environment**. With P0 and P1, consume specified cubemaps
  through scene-owned sphere captures and one indirect specular composition.
  Exit on parallax, overlapping volumes, local-only, sky-only and empty scenes,
  including replacement, removal and capacity pressure with outstanding views.
- [ ] P3: **Reflection Capture production**. With P2's real consumers, capture
  six lit scene views on explicit update, filter into the same storage and add
  box projection. Exit when a room reflects its walls, sky openings respond to
  sky changes, failed updates preserve valid results and idle frames do no capture work.
- [ ] P4: **Single-frame SSR**. Build on P2's fallback and validate with P3's
  scene captures. Deliver a sampleable depth hierarchy and opaque screen traces.
  Exit when hits track visible objects and misses, screen edges and rough
  surfaces return smoothly to the environment without feedback or double lighting.
- [ ] P5: **Glass transmission**. Schedule after P4 to reuse scene-color handling.
  First enable forward material selection for optional cube-array bindings
  and provide a stable opaque color and depth snapshot. Exit when an explicitly authored pane transmits and
  reflects correctly with SSR disabled, without changing ordinary translucency or water.
- [ ] P6: **Temporal SSR** (conditional). Open only if P4 motion sequences show
  objectionable instability and real motion vectors and view history are available.
  Require disocclusion rejection and clean resets on cuts, view changes and resize.
  Otherwise record the measured limitation and defer this plan.

## Audit and design constraints

### Sky filtering and resource lifetime

In `Renderer/Private/Resources/EnvironmentLightingResources.cpp`, specified HDR
and sky-only mesh capture feed 128² RGBA16F faces, ordinary source mips, diffuse
SH9 and eight GGX reflection levels. Level zero copies radiance. Higher levels
use 128 samples and roughness `mip / 7`. Ordinary mip generation cannot replace
this convolution. Keep SH and sky source rotation and intensity specific to sky.
P0 extracted a cube filter shared by radiance mip generation and specular
prefiltering. Producer and consumer derive the roughness mapping from their
cube descriptors. Preserve smooth material roughness through the
[GBuffer](../Runtime/Rendering/Pipeline/GBuffer.md) and keep direct-light
numerical limits local to direct shading.

`FSkyLightingSceneState` owns a published generation and one pending job.
`FScene::UpdateEnvironmentLighting` advances work independently of the view snapshot in
`SceneRenderPreparation.cpp`. Preserve the no-world-tick path and coalescing.
Do not advance jobs per eye or capture face. Keep the last valid result during
same-source refresh, discard stale completions and invalidate removed sources.
`RetirePublished_RenderThread` protects submitted readers beyond producer
completion. Weak generation tracking accounts for retained resources.
Keep scene release, external snapshots and GPU completion distinct.

P0 moved BRDF integration and the sampler to renderer ownership. The
[sky lighting contract](../Runtime/Rendering/Features/SkyLighting.md) describes
invalidation and retirement. Local probes can request the same lookup.

### Local storage and scene ownership

P1 qualified Vulkan `TextureCubeArray` on an RTX 3090. Query the
[device capability and exact texture support](../Runtime/Rendering/RHI/RHICapabilitiesAndVulkanStartup.md)
before allocating local storage. Preserve sky-only rendering on unsupported
devices. The existing Metal test covers RGBA8 subviews. Native Metal RGBA16F
validation remains a platform gate. Avoid separately bound cubes.

[Specified sphere reflections](../Runtime/Rendering/Features/DeferredDirectionalLighting.md#specified-sphere-reflections)
use a single optional deferred shader variant. Forward materials and water
still sample sky only. Extend capability selection before requiring local
arrays in material shaders. Keep the existing sky path on devices without
`imageCubeArray`.

Engine components publish immutable capture descriptions. Renderer scene state
owns registration, pending work and array allocation. Views read a consistent
snapshot of bounds, projection and slot indices. Separate visibility from storage
lifetime. Replace a slot only after production completes and recycle old storage
after its last reader. Use the existing submission and retirement mechanisms.
Avoid frame delays, synchronous waits and whole-array copies per update.

A 128² RGBA16F cube with eight levels costs 1,048,560 bytes before alignment.
Budget resident capacity, update scratch and retired allocations together.
Measure them alongside the existing [sky lighting](../Runtime/Rendering/Features/SkyLighting.md)
limits. Allocate neither a sky job with SH per probe nor an atlas per view.
Bound work by dirty captures and available capacity. Keep generated results
scene-local initially. Persist derived captures only when a load or cook
requirement establishes an owner and invalidation rule.

`CapturedSky` draws sky sections only. P3 needs lit opaque and masked geometry
through the shared [renderer frame flow](UE58RendererArchitecture.md). Exclude
recursive local reflections, SSR, translucency and display transforms. Preserve
uncovered directions as coverage through filtering so the sky can fill them at
shading time. Verify the capture path can prepare independent face views before
adding scheduling. Avoid a private mesh submission pipeline.

### Composition and scene color

`Lighting/SurfaceLighting.slang` shares environment evaluation between
`DeferredProductionLighting.slang` and forward material passes. Deferred currently
adds both sky terms in fullscreen lighting before light volumes. P0 consolidated sky rotation, sampling and split-sum evaluation with water.
Keep diffuse SH separate and retain water's normal, depth and absorption model.

Combine linear incident radiance in priority order. SSR confidence consumes
coverage first, then smaller local volumes with projected lookup and boundary
fade, then sky for the remainder. Apply the material BRDF and occlusion once per
lobe. Preserve clear coat. Share local selection with forward and water where
applicable. Measure candidate counts before extending `FLocalLightGrid`.
Avoid independent spatial structures for each shading path.

In `SceneRenderer.cpp` finish opaque direct lights and sky diffuse before tracing.
Read an immutable RDG version of lit color before indirect specular composition.
Resolve before clouds, water and sorted translucency. Split deferred work only
where a real read dependency requires it. Never sample the active color attachment
or add a second environment term on top of the old fullscreen contribution.

`FHZBOcclusionTester::Submit` reduces reversed-Z depth into structured tiles for
bounds tests. SSR needs a mipmapped depth texture with defined reduction, edge
handling and view rectangles independent of occlusion settings. Share production
when both consumers can use the same data. `PostProcessMaterialInputs.h` names
velocity but the opaque path lacks general motion output. Cloud history in
`SceneViewState.h` cannot supply SSR reprojection. P4 needs neither history nor
synthetic velocity.

`Material/SurfacePasses.slang` shades sorted translucency without general
refraction. Water has a dedicated snapshot and distortion path. Give glass
explicit transmission, IOR and thickness semantics in the material system.
Use Fresnel to partition reflection and transmission and handle foreground and
off-screen samples. Reuse a snapshot only at the correct composition point.
Scope the first result to opaque backgrounds. Defer multilayer refraction.
Bistro's eight inspected glass materials report FBX opacity 1. Seven base-color
DDS alpha channels are opaque and one is zero throughout. Neither names nor
alpha establish transmission intent.

## UE 5.8 reference points

Paths are relative to the local `D:/Programs/UE_5.8/Engine` tree. Durin keeps
its own filter convention, scene budgets and render graph.

| UE source under `Source/Runtime` unless noted | Architectural decision |
| --- | --- |
| `Engine/Private/Components/ReflectionCaptureComponent.cpp` and `Renderer/Private/ScenePrivate.h`, `FReflectionEnvironmentSceneData` | Separate proxy registration, allocation and final release. Re-registration alone need not force recapture. |
| `Renderer/Private/ReflectionEnvironmentCapture.cpp`, `FilterReflectionEnvironment` | Share convolution between sky and local producers while retaining distinct capture content. |
| `Renderer/Private/LightGridInjection.cpp` and `Shaders/Private/ReflectionEnvironmentComposite.ush`, `CompositeReflectionCapturesAndSkylightTWS` | Select local candidates, project sphere and box samples and preserve residual sky weight. |
| `Renderer/Private/IndirectLightRendering.cpp`, `RenderDeferredReflectionsAndSkyLighting` and `Renderer/Private/ScreenSpaceRayTracing.cpp` | Feed screen results into reflection composition. Distinguish current color from reprojected history. |
| `Renderer/Private/DistortionRendering.cpp` | Separate background sampling and distortion from reflection lighting. Introduce accumulation and merge only if overlapping distortion requires them. |

## Validation and retirement

Use small deterministic GPU fixtures for roughness endpoints, face orientation,
energy under constant radiance, capture coverage and screen misses. Keep
`RendererSceneContractTests` publication and stale-work checks and
`SkyBoxIntegrationTests` GPU lifetime coverage. Replace duplicated binding
and formula assertions in material and water tests with shared output checks
plus one integration case per distinct pass. Retain GBuffer round-trip coverage.
Remove old shader branches and update owning contracts in the migrating plan.

For local comparison use `/Game/Levels/BistroExterior` with fixed HDR, exposure,
sun, resolution and camera. Start at `(-10,-10,4.5)` with pitch -12, yaw 45 and
60° FOV, then inspect the streetlight and storefront at `(-6,-6,2.2)` with
pitch 0 and yaw 42. Record linear color, source weights and GPU time for sky,
local, SSR and authored glass variants. Compare warmed repeated runs under
similar load and separate recapture spikes from steady frames. Keep Bistro
optional for CI. Use controlled panes for transmission acceptance.

Follow the repository [build](../Agents/BuildAndRun.md) and
[test](../Agents/Testing.md) workflows. Close after P0 through P5 pass, P6
has a recorded disposition and the owning runtime contracts describe the result.

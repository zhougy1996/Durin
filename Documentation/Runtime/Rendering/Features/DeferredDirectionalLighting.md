# Deferred Directional Lighting

Summary: Defines isolated and production deferred lighting ownership, composition, failure, ABI, lifecycle, memory, and qualification contracts.

Modules: Renderer, RenderCore

The deferred lighting path evaluates opaque and masked DefaultLit/ClearCoat material records
over the [minimal GBuffer](../Pipeline/GBuffer.md). It supports both the isolated
qualification target and the production composition route. Every solid Lit
view requires deferred opaque ownership; no complete forward Lit route or
migration fallback remains.

## Ordering and ownership

The complete frame schedule is owned by
[Renderer Frame Preparation](../Pipeline/RendererFramePreparation.md#render-graph-frame-schedule).
Deferred lighting consumes completed GBuffer/D32 and optional visibility/AO
results before cloud composition and sorted translucency.

`FDeferredLightingResources` retains the samplers, additive blend state, and local light volume geometry and states.
Each deferred pass prepares its own shaders and pipeline descriptions and borrows the shared full-screen geometry. The
isolated diagnostic branch declares an `RGBA16_FLOAT` graph target, finishes
it graphics-shader-readable for capture, and leaves selected scene output
authoritative on failure. Sky, translucency, and editor assistance are outside
that isolated target.

Base Pass seeds Emissive into SceneColor before the sky/bootstrap load.
Production adds only direct/indirect lighting with RGB One/One blending and
preserves destination alpha (Zero/One). Pure contact/directional-shadow diagnostics use a replacement blend variant
to retain their established diagnostic colors. Its compiled shader has no SceneColor
seed binding, and RDG declares no read/write feedback. Isolated diagnostics read
the pre-lighting seed and compose Emissive once into their separate output.

Production writes only load-preserving `RGBA16_FLOAT` Scene Color; it does not
allocate or copy the isolated deferred target. SkyBox uses the bootstrap render-target layout to preserve Scene Color and GBuffer depth.

`FSceneRenderer::Render` owns production graph ordering. Solid Lit views require
deferred opaque ownership; Unlit, wireframe, and explicitly named special modes
select special-forward work in the same graph. Resource failure never changes
the view mode or lighting owner.

Missing GBuffer or lighting resources report
`RendererResourcesUnavailable` and never expose partial HDR. Enabled and
unavailable counters diagnose production deferred outcomes. Main, auxiliary,
preview, thumbnail, Present, and offscreen views retain independent prepared
inputs and sequential isolation.

## Inputs and fixed ABI

The fragment shader binds three GBuffer attachments at slots 0..2. Isolated
diagnostics additionally bind the pre-lighting SceneColor seed at slot 3;
production omits that binding. The isolated `DeferredDirectionalLighting.LocalBuffer`
and production `DeferredProductionLighting.LocalBuffer` Shader sets each own their
vertex/fragment pair with distinct Shader types and matching pipeline layouts.
Thumbnail preparation includes both sets. Their compile environments
are separate: the production macro must not remove the isolated seed resource.
`DeferredProductionLighting.slang` freezes that macro for both authored preparation
and Cook, without relying on a Cook-only environment modifier.
The isolated RDG pass declares `BasePassColor` as a color SRV for mip 0 and
layer 0 of the pre-lighting SceneColor. A missing seed skips this diagnostic.
Production binds SceneColor as its output attachment.
Optional ModelData is slot 20, binding the material fallback when absent;
only ClearCoat records use its channels. Both models call shared direct/local/IBL
layer helpers. Remaining slots retain their indices: D32, irradiance,
prefiltered environment, the BRDF LUT, the environment sampler, the selected
directional-shadow array and comparison sampler, one 192-byte deferred-view
uniform, the shared 544-byte view lighting uniform, GTAO native raw,
native filtered, contact visibility, and full-resolution resolved inputs.
Slot 19 reads the local-light records through a graphics RDG buffer SRV in both
production and isolated lighting. Both draws bind the SRV from the executing
pass through the shared shader parameter path. The same declaration supplies
the graph dependency and the descriptor byte offset and size. A zero light count binds one 64-byte record from the shared
empty buffer with no upload. Lit forward draws use the same SRV when their
descriptor covers the same bytes. Both routes use the common directional and cascade constants.

Both lighting routes declare independent SRVs for irradiance, prefiltered environment, and the BRDF LUT during graph setup. Each cubemap view preserves the imported face and mip range. With no complete sky generation, both cube slots sample the shared default cube and the LUT samples the default black 2D texture.

Both lighting routes select the directional shadow array and comparison sampler at graph setup. The declared depth SRV covers every layer of the selected array. When cascades are unavailable, lighting binds the default depth array and fallback comparison sampler and disables shadow sampling.

Production and isolated lighting declare the contact and cloud visibility SRVs independently during graph setup. Each slot reads its producer's first color mip and layer when available. Missing producers share the white SRV used by GTAO. The corresponding enable bits track producer availability.

The deferred-view uniform contains four projection rows, one view-to-world
matrix, clear color, inverse viewport size, diagnostic identity, contact
enabled/debug controls, and native-half diagnostic selection. Position is
reconstructed analytically from D32. Constrained views use
the centered fitted viewport for GBuffer, deferred, and forward drawing; the
shader derives viewport-local NDC while loading absolute attachment pixels.
This prevents letterbox regions or an earlier same-size view from becoming
valid lighting inputs.

Missing environment resources bind the same black cube/black LUT fallback as
forward. Missing or disabled shadow input uses a complete fallback binding and
a disabled shadow record, so the shader does not sample stale data.

Deferred lighting reads material, normals, surface and scene depth as RDG textures.
A missing required attachment prevents publication of the deferred view. An empty
view uses the cleared attachments and produces the clear color. If a mesh draw is
rejected during recording, lighting still shades the geometry written by other draws.

Contact Shadow contributes an optional R8 visibility texture. Graph construction checks the route,
GBuffer inputs, uniforms and route-specific drawing resources before declaring its producer.
Contact Shadow schedules visibility for views with admitted GBuffer draw commands.
The texture dependency orders the lighting read after the contact draw or dispatch.
An unavailable route or empty GBuffer selects the declared white texture, sets the
contact factor to one and disables contact debug output.

## Shared lighting semantics

`Lighting/SurfaceLighting.slang` owns the surface frame, directional and local
BRDF calls, point/spot inverse-square and range/cone attenuation, split-sum
environment evaluation, and final direct + environment + emissive composition.
Production splits the visible local lights at `StandardDeferredStart`. The
volume pass reads the selected scene lights and their world-space bounds
during graph construction. It stores camera-relative parameters in each draw.
The fullscreen shader evaluates grid indices below this boundary. It stops at
the first index outside that range because each cell lists indices in ascending
order. Standard deferred adds each remaining light to HDR with an indexed draw.
The default volume path starts at zero. The clustered path starts volume draws
at the view's filtered clustered capability boundary.
Point lights use a sphere. Spot lights use an oriented cone with a spherical cap.
Both meshes conservatively enclose the physical attenuation volume. For spot lights the depth-test decision uses the sphere enclosing the spherical sector, with its center offset along the light direction according to the outer half-angle. The eye-distance and near-plane checks both use this sphere. Perspective views outside the padded sphere render entry faces with a read-only
hardware depth test (near-or-equal under the view's depth convention). Near-plane
intersections, inside views and orthographic projections use exit faces with depth
testing disabled. The fragment shader reconstructs the receiver from SceneDepth and the view
rectangle, tests the physical radius, and adds RGB while preserving destination alpha.
A nonempty volume range requires the pass to sample SceneDepth while binding
the same D32 subresource as its read-only depth attachment. Forward surfaces
and isolated lighting use the complete grid independently of the production
split. Forward and deferred both use
`Lighting/DirectionalShadow.slang` for shadow reception. The GBuffer changes
transport precision while preserving the material and lighting model.

Production deferred lighting also consumes the optional
[ground truth ambient occlusion](GroundTruthAmbientOcclusion.md) factor. It
multiplies decoded material AO only at the environment-light input; a disabled
or unavailable payload uses factor one and does not affect direct light,
shadows, emissive, alpha, translucent surfaces, or display mapping.

Valid standard-lit pixels write scene-linear RGB and decoded effective opacity.
Invalid flags, failed reconstruction, and background depth retain immutable
`View.ClearColor`. In production the base pass preserves Unlit emissive output, and the sorted translucency pass composites translucent surfaces.

## Diagnostics and lifecycle

Per-view counters report enabled, unavailable, failed, and diagnostic routes
plus exact output bytes. Capture and GPU-timing seams are installed only by
qualification callers. Component modes expose decoded material, directional,
local, environment, emissive, alpha, and final HDR terms; directional-shadow
diagnostics continue to use the shared shadow diagnostic identities.

Injected shader, pipeline, and target failures plus GBuffer unavailability,
missing-environment fallback, missing/disabled-shadow fallback, resize, reload,
device invalidation, explicit release, and shutdown follow Renderer resource-
coordinator generations.
Allocation and retention follow [frame resource lifetimes](../Pipeline/RendererFramePreparation.md#resource-lifetime-classes);
feature byte costs do not define independent cache quotas.

## Memory and Qualification

An isolated deferred target costs 8 bytes per pixel, or `16,588,800` bytes at
1920x1080. Production renders directly into Scene Color and allocates no
isolated target. The qualification fixture's Scene Color/depth, GBuffer,
half-resolution GTAO, and SDR output subtotal is `61,689,600` bytes, or
`112,021,248` bytes with the directional-shadow array. These are named fixture
subtotals, not a frame-wide allocation ceiling or a count of every optional
cloud/contact/debug resource.

[`GBufferQualificationTests`](../../../../Engine/Tests/Native/EngineTests/Private/GBufferQualificationTests.cpp)
qualifies the mixed Static/Spline Lit fixture plus base-pass Unlit and sorted translucent surfaces on NVIDIA GeForce
RTX 3090, driver 591.86, Vulkan 1.4.325, validation enabled,
`Win64-Debug-DurinEditor`, 1920x1080, 30 warm-up and 120 measured frames.
The synchronized production intervals and quiet-GPU requirement follow
[GBuffer qualification](../Pipeline/GBuffer.md#diagnostics-and-qualification).

| Production interval | Median gate | p95 gate |
| --- | ---: | ---: |
| GBuffer geometry | 350,000 ns | 500,000 ns |
| Deferred `1 + 4` into Scene Color | 450,000 ns | 650,000 ns |
| Retained scene work | 300,000 ns | 500,000 ns |
| FXAA display | 100,000 ns | 120,000 ns |
| Shadow-through-display total | 1,350,000 ns | 3,000,000 ns |

The AO composition median increment is at most `75,000 ns`. Total p95 must
also be within 125% of its median; unstable samples require a quiet rerun.
The tests retain decoded-record, quantization, shadow-discontinuity, background,
alpha, and above-one-radiance comparisons across primitive, material, filter,
cascade, projection, aspect, extent, and view-route variants.

Historical isolated/migration runs belong to the
[Deferred Directional Lighting plan](../../../Plans/Archive/2026-08/DeferredDirectionalLighting.md)
and [Hybrid Deferred Rendering roadmap](../../../Roadmaps/Archive/2026-08/HybridDeferredRendering.md).

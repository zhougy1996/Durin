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
Production, isolated and volume lighting capture the selected shader references.
During raster recording they build the pipeline initializer and use
`ApplyCachedRenderTargets` to inherit the active attachments. Volume draws
switch rasterizer and depth state when the selected face changes. Explicit
attachment layouts are used for pipeline precaching.

The isolated diagnostic branch clears an `RGBA16_FLOAT` color attachment.
RDG handles the transition for subsequent readers. Diagnostic failure leaves
the selected scene output authoritative. Sky, translucency, and editor assistance are outside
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

## Shader inputs

`DeferredSurface.inl` shares GBuffer decoding, position reconstruction
and the fullscreen vertex entry across the two pixel shader modules.
Both shaders read the material, normal, surface and model data
attachments by name. Missing model data uses the material fallback. Only
ClearCoat records use the extra channels. Both models share direct, local
and environment lighting helpers. Isolated diagnostics also read the
pre-lighting scene color through `BasePassColor`. A missing seed skips
this diagnostic. Production writes scene color without reading the seed.
`DeferredProductionLighting.slang` defines the production macro for both
authored preparation and Cook. The production and isolated composition variants use
`DeferredComposition.slang`. Both routes share `DirectionalLightMain` in
`DeferredDirectionalLighting.slang`. Each module declares its own descriptors.

Only composition reads the local-light records through a graphics RDG buffer SRV in both
production and isolated lighting. Both draws bind the SRV from the executing
pass through the shared shader parameter path. The same declaration supplies
the graph dependency and the descriptor byte offset and size. A zero grid count binds one 64-byte record from the shared
empty buffer with no upload. Lit forward draws use the same SRV when their
descriptor covers the same bytes. Both routes use the common directional and cascade constants.

Both composition variants declare independent SRVs for irradiance, prefiltered environment, and the BRDF LUT during graph setup. Each cubemap view preserves the imported face and mip range. With no complete sky generation, both cube slots sample the shared default cube and the LUT samples the default black 2D texture.

Each directional draw binds its [D32 shadow atlas](DirectionalShadows.md) as a
2D depth SRV with a comparison sampler. When the atlas is unavailable, the
draw binds a default 1×1 D32 texture and comparison sampler with shadow
sampling disabled.

Each directional draw reads the first color mip and layer of its contact
texture and cloud shadow map. Missing producers share the white SRV used by
GTAO. The per-light uniform derives contact enablement and cloud strength from
the available resources before the draw substitutes fallback textures.
Composition and directional draws declare their own RDG parameters. The
view stores their common inputs and fallback resources in a CPU structure.

The fullscreen and volume passes reference the same RDG `View` uniform buffer
as geometry. Its `ViewToClip` projection, translated `ViewToWorld` transform,
viewport bounds and reciprocal size support analytic position reconstruction
from D32. Isolated lighting also uses the view clear color. Constrained views use
the centered fitted viewport for GBuffer, deferred, and forward drawing; the
shader derives viewport-local NDC while loading absolute attachment pixels.
This prevents letterbox regions or an earlier same-size view from becoming
valid lighting inputs.

Composition binds the 16-byte `FDeferredLightingUniform` with the grid
boundary, AO downsample factor and diagnostic modes. Isolated composition
uses the full grid. Each directional draw binds a 96-byte `FDirectionalLightUniform`.
The first 32 bytes store travel direction and linear RGB with intensity.
Four 32-bit fields control cascades, contact visibility, cloud shadow strength
and contact diagnostics. Three additional float4 values describe the
light-space cloud projection and layer. Every directional draw uses the
same per-proxy lookup for its cascade array, lighting uniform, contact
visibility and cloud map. Forward passes use the main entry from that lookup.
The volume pass binds the shared view and individual light uniforms.

Missing environment resources bind the same black cube/black LUT fallback as
forward. Missing or disabled shadow input uses a complete fallback binding and
a disabled shadow record, so the shader does not sample stale data.

Deferred lighting reads material, normals, surface and scene depth as RDG textures.
A missing required attachment prevents publication of the deferred view. An empty
view uses the cleared attachments and produces the clear color. If a mesh draw is
rejected during recording, lighting still shades the geometry written by other draws.

[Contact shadows](ContactShadows.md) contribute an optional R8 visibility texture. Graph construction checks the route,
GBuffer inputs, uniforms and route-specific drawing resources before declaring its producer.
Contact Shadow schedules visibility for views with admitted GBuffer draw commands.
The texture dependency orders the lighting read after the contact draw or dispatch.
An unavailable route or empty GBuffer selects the declared white texture, sets the
contact factor to one and disables contact debug output.

## Shared lighting semantics

During graph construction, production and isolated draws copy each visible
proxy's parameters into a dynamic uniform range. `PackDirectionalLight`
provides the same direction, color and intensity layout for forward shading.
The view associates visibility resources with each directional proxy. A view
with no directional lights allocates no directional ranges or fallback buffer.
The [local light grid](ForwardLighting.md#shared-view-lighting-abi) retains
its own storage and upload rules.

The composition pass (`Scene.ProductionDeferred` or the isolated
`Scene.DeferredDirectionalLighting`) runs once per lit view and route.
It evaluates environment lighting and the local grid, including when no
directional lights are visible. The isolated directional diagnostic
initializes lit RGB to zero and preserves material opacity.

Every visible directional light gets one `Scene.DeferredDirectionalLight` or
`Scene.IsolatedDirectionalLight` raster pass in ascending component ID order.
The directional shader reads its light directly from the uniform and has
no light list, environment, grid, AO or emissive descriptors. Each draw loads the target, adds
direct RGB, preserves alpha and discards unlit or invalid pixels. Each light
uses its own cascade and contact visibility when available. Up to two
atmosphere lights can independently attenuate their direct terms with
[cloud shadows](VolumetricCloudLightingAndShadows.md). Shadow and contact
diagnostics follow the forward main light. Diagnostics for
other terms skip directional draws. Contact and shadow diagnostics use the directional shader
in a replacement pass when the corresponding visibility data is available.
Without that data the view retains normal composition and per-light draws.

`Lighting/SurfaceLighting.slang` owns the surface frame, directional and local
BRDF calls, point/spot inverse-square and range/cone attenuation, split-sum
environment evaluation, and final direct + environment + emissive composition.
Production splits the visible local lights at `StandardDeferredStart`. The
volume pass reads the selected scene lights and their world-space bounds
during graph construction. `FSceneRenderer::AddLightingPasses` checks the
view's graph inputs before registering the hybrid bootstrap, composition,
directional draws and optional volume pass in that order. Missing inputs
skip these stages for that view in the shared family graph. The fullscreen
and volume passes each prepare their own RDG parameters and draw state.
Both load scene color. The volume pass binds read-only depth and runs only
when the standard deferred range is nonempty.

`FViewInfo::Observation` owns the GPU timing queries for each view. Scene
color timing starts at bootstrap and deferred lighting timing starts at the
fullscreen pass. Both end after the final lighting draw. Each interval can
be sampled independently without adding passes to the graph.

The fullscreen shader evaluates grid indices below `StandardDeferredStart`. It stops at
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
The fullscreen `Scene.ProductionDeferred` pass samples depth without a depth
attachment. A nonempty standard deferred range adds one `Scene.DeferredLightVolumes`
raster pass that loads scene color and accumulates all volume draws. It shares
the fullscreen view constants, sets its own viewport and scissor, and reads
only the GBuffer and scene depth. The same D32 subresource serves as a sampled
texture and read-only depth attachment. Forward surfaces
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
`112,021,248` bytes with the 6144×2048 D32 shadow atlas. These are named fixture
subtotals, not a frame-wide allocation ceiling or a count of every optional
cloud/contact/debug resource.

[`GBufferQualificationTests`](../../../../Engine/Tests/Native/EngineTests/Private/GBufferQualificationTests.cpp)
qualifies the mixed Static/Spline Lit fixture plus base-pass Unlit and sorted translucent surfaces on NVIDIA GeForce
RTX 3090, driver 591.86, Vulkan 1.4.325, validation enabled,
`Win64-Debug-DurinEditor`, 1920x1080, 30 warm-up and 120 measured frames.
The synchronized production intervals and quiet-GPU requirement follow
[GBuffer qualification](../Pipeline/GBuffer.md#diagnostics-and-qualification).

| Production interval | Median reference | p95 reference |
| --- | ---: | ---: |
| GBuffer geometry | 350,000 ns | 500,000 ns |
| Deferred `1 + 4` into Scene Color | 450,000 ns | 650,000 ns |
| Retained scene work | 300,000 ns | 500,000 ns |
| FXAA display | 100,000 ns | 120,000 ns |
| Shadow-through-display total | 1,350,000 ns | 3,000,000 ns |

The AO composition median increment has a 75,000 ns reference. Total p95
above 125% of its median suggests unstable samples. These timings are
diagnostic. Rerun on a quiet GPU before drawing performance conclusions.
The tests retain decoded-record, quantization, shadow-discontinuity, background,
alpha, and above-one-radiance comparisons across primitive, material, filter,
cascade, projection, aspect, extent, and view-route variants.

Historical isolated/migration runs belong to the
[Deferred Directional Lighting plan](../../../Plans/Archive/2026-08/DeferredDirectionalLighting.md)
and [Hybrid Deferred Rendering roadmap](../../../Roadmaps/Archive/2026-08/HybridDeferredRendering.md).

# Directional Shadows

Summary: Describes per-light depth atlases, cascade fitting, receiver filtering and diagnostics.

Modules: RenderCore, Renderer, Engine, VulkanRHI

Last reviewed: 2026-12-28

## Ownership and selection

Each visible deferred directional light with `bCastShadows` enabled prepares
its own cascades and caster lists. Forward shading, water and shadow diagnostics
use the main light. Render code reads detached light data. Missing, invalid
or disabled shadow data leaves that light unshadowed. Optional
[contact shadows](ContactShadows.md) add short-range visibility in deferred lighting.

Each view owns one `FDirectionalShadow` per fitted light. It identifies the
light by its scene proxy and retains the atlas, view cache and comparison
sampler. Each active cascade is an `FProjectedShadowInfo` with its receiver
slice, caster volume, caster view, temporary caster packets, mesh passes and
depth pass handle. The view finishes fitting all lights before launching
one shared traversal of the scene. The collection stays stable until the
workers finish. Mesh setup consumes the packets.

Forward shading matches the selected main light by identity. Deferred
shading visits all lights with usable atlases. The atlas layout maps each
projection to a pixel rectangle shared by the viewport, scissor and receiver
uniforms. Rectangles can share edges but cannot overlap.

`FDirectionalShadowRenderer` pools depth targets by light ID, resolution
and cascade count. Views can reuse a matching slot in graph order while
keeping their fitted projections separate. Preparation and draw submissions
trim unused slots after collecting the family.

Each slot owns a D32 `Texture2D` atlas with a sampled 2D view,
one 2D depth attachment and a linear clamp-to-border opaque-white
`LessOrEqual` sampler. Each active cascade occupies one square. The atlas
packs equal squares in one row when the width fits the device limit.
Three cascades can wrap to a 2×2 layout with the bottom-right square unused.

`FSceneViewSettings.DirectionalShadow.Resolution` is the side of each square.
Zero restores the default of 2048. Other values clamp to 256–4096.
Before fitting, the renderer also caps this value at the device's maximum
2D dimension for a single projection or half that limit for two or three cascades.
Fitting, texel snapping and caster LOD use the resulting square size.
Sampling uses the atlas extent and the guard inside each square. Logical
storage is `Width * Height * 4` bytes. At 2048 per projection the single map
costs 16 MiB, two squares cost 32 MiB and three cost 48 MiB in a row or
64 MiB when wrapped.

## Fitting and caster preparation

The directional light component publishes `CascadeCount` (1–3, default 3)
and `ShadowDistance` (1–4096 world units, default 256) through
`FDirectionalLightSceneData`. A non-finite or non-positive distance restores
the default. These properties persist with the light alongside its bias and
`bCastShadows` settings.

`FSceneViewSettings.DirectionalShadow` limits each light independently.
`bEnabled` defaults to true. Disabling it skips directional shadow maps and
contact shadows for the view. The active count is the smaller of the light's
request and `MaxCascadeCount` (1–3, default 3). The renderer reconstructs the
camera frustum from eight clip corners with depth in [0, 1]. Receiver coverage
ends at the nearer of the camera far plane and `ShadowDistance * DistanceScale`.
The scale defaults to 1, caps at 2 and falls back to 1 for invalid or
non-positive values. Empty depth intervals produce no shadow.

All counts use the same camera-depth interval, filter guard and receiver checks.
One cascade covers the full interval without internal splits or blending.

- `CascadeDistributionExponent` sets the ratio of successive perspective
  interval lengths (1–4, default 3). Normalize geometric weights over the
  effective receiver range. A ratio of 1 and all orthographic views use equal
  intervals. Non-finite settings restore their defaults.
- `CascadeTransitionFraction` blends over the end of each interval that has
  a successor (0–0.3, default 0.1). Fit the next projection from that blend
  start so both maps cover the overlap. The CPU publishes these same depths
  for sampling. Zero or a collapsed floating-point interval selects a hard
  switch. Outside the split range the receiver is fully lit.
- The normalized light direction is the forward axis. Use world +Z as up,
  falling back to +Y for parallel directions. Expand XY by the filter guard
  and snap each center to its own texel grid. Keep the receiver's downstream
  light-space Z limit for culling. The search stays open toward the light.
  A caster must overlap the padded XY rectangle and reach at least as far
  upstream as the last receiver plane.
- Invalid inversion, basis, extents, matrices or split intervals disable
  that light's shadow.

All fitted directional lights in a view share one packed scene traversal,
including off-camera primitives. Gathering depends on command publication
and can overlap receiver visibility. Above 256 primitives, workers process
contiguous ranges of up to 256 when the scheduler is running. Small scenes
with completed publication use the same range body inline. Each enabled
cascade owns one output packet per range, consumed in packed scene order.

Exclude primitives without cast intent before counting submissions or
projecting bounds. Evaluate visibility and primitive kind once, then count
membership and invalid bounds per cascade. Consecutive projections sharing
a light basis reuse projected world AABB centers and half-extents. Keep
touching boxes, rounding-sensitive contacts and invalid bounds conservatively.
Disabling culling skips projection.

Fit the depth map independently of caster distance. Center its Z interval
on the receiver box. Its half-span is half the padded box diagonal plus a
world-space texel diagonal, with a minimum half-span of 50 world units
(UE's 5000 cm). This preserves comparison bias on small cascades without
limiting caster reach. The near margin separates the nearest receivers
from clamped casters. A distant caster can enter or leave without rescaling
the depth map or its comparison bias.

The shadow depth pass sets `MaterialView.Parameters.y`. Both the shared mesh
vertex path and generated material path clamp negative clip Z to zero for
these orthographic views, after deformation and world-position offsets.
XY, W and the far plane are unchanged. This uses forward shadow depth.
Camera and picking passes retain their ordinary clipping rules. A triangle
straddling the near plane keeps its silhouette but interpolates clamped
vertex depths across the triangle.

Static and spline meshes select LOD using the fitted projection resolution.
The camera's visibility and LOD remain independent. Static meshes share
[retained batch inputs](../Scene/StaticMeshBatchPublication.md) while each
cascade owns its instance overlay and LOD selection. Range workers gather immutable
providers and select cached commands as they classify casters. Only dynamic
and uncached work retains per-primitive relevance. All receiver passes start
setup before the render thread joins each view's gather. It finishes dynamic
provider callbacks as it consumes each range, then resolves
late material requests and GPUScene IDs during pass capture. Pass setup
consumes the packets with
the fitted projection's raster bias. Recording and statistics need no gather packet.

Each cascade selects ShadowDepth directly by published mesh index and pass.
ISM retains both winding variants for each unified caster or casting section.
A unified record suppresses the section depth draws. Masked, WPO or
incompatible sections keep their individual shadow materials. Spline uses
the same enumeration and caches depth commands with a retained deformation
uniform. The receiver and caster share the same orientation policy.
Overlapping cascades can borrow the same command with different depth biases.
A different LOD selects its own mesh. Eligible empty slots emit no command.
The scene owns default shadow material selection and binding invalidation.

Only uncached meshes and dynamic providers need frame builds. The render thread
checks their uniform groups and queues ShadowDepth requests. Pass setup merges
the resulting commands with the selected references and preserves instance
runs. A fully cached cascade needs no batch capture, material regrouping or
prepared draw.

## Pass and material contract

Opaque and masked static and spline meshes cast shadows. Exclude translucent
materials before sorting. Shadow draws use the material's opacity-mask
threshold, vertex factory, spline deformation, two-sided state and mirrored
winding. Opaque fragments have no color output. Masked fragments also
perform opacity rejection.

Prepare shaders, PSOs, samplers, material resources and geometry before
recording. Each cascade has one depth-only pass. The first clears the atlas
to 1.0 and later passes load it. Viewport and scissor constrain each draw
to its rectangle. Use filled rasterization and `Less` even in wireframe views.

Built-in vertices read shared GPUScene records updated at the scene boundary.
Each pass declares its view, raster bias and `FInstanceCullingDrawParams`
with the selected instance ID ranges. Each populated cascade registers its
caster view with the family [instance culling manager](../Scene/GPUScene.md#instance-culling-contexts).
Compatible Local commands use ordered GPU IDs and direct draws. The receiver
culling option never enables shadow visibility tests or shadow readback.
Spline, unsupported and over-budget inputs retain the CPU path.
Cached commands reuse stable bindings. Every view regenerates shadow depths.

The renderer validates the layout before allocating the target. An invalid
layout or unavailable target, view or sampler leaves the light unshadowed.
After all cascade writes, RDG transitions the atlas to `GraphicsShaderRead`.
[Deferred lighting](DeferredDirectionalLighting.md) binds a default 1×1 D32
texture with sampling disabled if the atlas is unavailable.

## Filter tiers and forward sampling

Forward and deferred lighting share the receiver shader. Medium is the
default. An invalid quality enum selects Low.

| PCF tier | Per-axis weights | Comparisons | Radius in texels | Guard in texels |
|---|---|---:|---:|---:|
| Low | 1 | 1 | 0.5 | 2 |
| Medium | 1, 2, 1 | 9 | 1.5 | 2 |
| High | 1, 2, 3, 2, 1 | 25 | 2.5 | 3 |

Accumulate the separable kernel in row-major order with normalization
1, 1/16 or 1/81. A transition evaluates both cascades independently, doubling
the nominal comparison count. Use reciprocal atlas dimensions for tap spacing.
The complete half-texel footprint of each linear comparison must fit the
valid region. Invalid taps contribute full visibility at their original weight.
Never clamp them into a neighboring tile.

Use `LessOrEqual` for receiver comparisons. Skip production sampling when
the mapped shading normal faces away from the light. Diagnostics bypass this
shortcut. Attenuation affects only the corresponding directional direct term.

## Bias and uniform layout

Set `t` to the larger world-space texel dimension. Light properties clamp to
[0, 4] and non-finite strengths restore their defaults. Publish changes through
the light's detached render-state snapshot.

| Control | Default | Effect |
|---|---:|---|
| Depth Bias | 1 | Scales raster constant `clamp(1+2t,1,1.5)` and comparison bias |
| Slope Bias | 1 | Scales raster slope `clamp(1.25+t,1.25,2)` |
| Normal Bias | 0 | Offsets along the geometric normal by at most `min(t * strength, 0.75t, 0.08)` |

Raster clamp is automatic at `clamp(2+8t,2,4)`. Invalid texel inputs use
constant/slope/clamp values of 1.25/1.75/4. Vulkan enables depth bias clamp
when supported. At unit strength, comparison bias is
`min(0.00005, radius * length(texel.xy) / depthSpan)`, using the fitted receiver
depth span. Scale the normal offset by `sqrt(1-cosine²)`
using the geometric-normal/light cosine, project, then apply comparison bias.

The 544-byte view lighting uniform contains a 448-byte shadow block at offset
64. It stores control, view-depth transform, four split boundaries, light
direction, active count and three 128-byte cascade records.
`Control.zw` holds the start depths for transitions into the second and third
cascades. `LightDirectionCount.w` stores the count. Only the first
`CascadeCount + 1` split boundaries and `CascadeCount` records are active.
Environment rotation starts at offset 512.

| Cascade field | Contents |
|---|---|
| `WorldToShadow` | Translated world position to atlas UV and depth |
| `TexelBias` | World texel size, comparison bias and bounded normal offset |
| `MapInfo` | Tile origin and side length in texels, normalized raster separation |
| `Filter` | Reciprocal atlas dimensions, tier and radius |
| `ValidRegion` | UV limits after guard exclusion |

## Causal diagnostics

`EDirectionalShadowDiagnosticMode` defaults to `Lit`. Diagnostics use the
main light and the existing shading pass. Unlit views skip shadow preparation
unless a diagnostic requests it. Unlit color stays unchanged.

| Mode | Output |
|---|---|
| `ShadowDepthCoverage` | Stored depth and coverage |
| `ReceiverUnbiased`, `ReceiverBiased`, `ReceiverNormalOffset` | Direct comparison before bias, after comparison bias and after normal offset |
| `TexelGrid`, `BiasContributions`, `Classification` | Texel boundaries and guard, normalized bias terms, or final receiver state |
| `FilterFootprint` | Tier, effective radius and valid comparison weight |
| `FilterTapValidity` | Invalid weight in red and valid weight in green |
| `FilterDifference` | Extra Low comparison. Red means darker, blue lighter and green unchanged |
| `CascadeIndex`, `CascadeTransition` | Blended red/green/blue cascade colors or grayscale transition weight |

## Qualification and Decision Evidence

`DirectionalShadowBaselineVulkanTests` checks material eligibility, disabled
and Unlit behavior, filtering and cascade selection. For each filter tier,
the edge fixture compares small camera and light movements against disabling
shadows in the same scene. Raw changed-pixel counts are diagnostic. Off-camera
casters must affect the receiver with one, two and three cascades, including
casters upstream of the depth interval. Check masked and near-plane-crossing
geometry as well as downstream and lateral rejection. Read
the completed atlas once, compare immediate, serial and parallel recording
and verify depth coverage per rectangle. CPU tests cover split fitting,
atlas limits, overlap and caster membership.

View statistics report the number of lights with valid shadow fits and the
sum of their active projections. The main light's cascade count and split
geometry are separate and stay empty when only secondary lights cast shadows.
Caster counters at each cascade index aggregate all lights.

Telemetry separates unique casters from per-cascade submissions. CPU timings
separate fitting and caster preparation from resource preparation. Optional
GPU timings isolate shadow depth from Scene Color. In the separate
`DirectionalShadowPerformanceVulkanTests` target, `ProfilesFiveBoxesWithPersistentDrawCommands`
and `ProfilesFrozenHighOverlapPreparationFixture` require warm static command
hits, zero misses and zero dynamic builds with one and three cascades.
The high-overlap fixture uses 512 primitives and the small fixture keeps five.
Set `DURIN_MESH_WORK_COUNTS=1` for non-shipping command counters. See
[deferred lighting qualification](DeferredDirectionalLighting.md#memory-and-qualification)
for production timing references.

The October 2026 projection and command cache measurements remain in this
file's Git history at `1d6a38b34`. The completed plans record earlier decisions:

- [Caster preparation](../../../Plans/Archive/2026-08/DirectionalShadowCasterPreparation.md)
- [Bias and causal diagnostics](../../../Plans/Archive/2026-08/DirectionalShadowDiagnosticsAndBias.md)
- [PCF quality tiers](../../../Plans/Archive/2026-08/DirectionalShadowPCFQualityTiers.md)
- [Three-cascade selection](../../../Plans/Archive/2026-08/CascadedDirectionalShadows.md)

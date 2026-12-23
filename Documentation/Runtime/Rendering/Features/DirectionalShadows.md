# Directional Shadows

Summary: Describes per-light depth atlases, cascade fitting, receiver filtering and diagnostics.

Modules: RenderCore, Renderer, Engine, VulkanRHI

Last reviewed: 2026-12-23

## Ownership and selection

Each visible deferred directional light with `bCastShadows` enabled prepares
its own cascades and caster lists. Forward shading, water and shadow diagnostics
use the main light. Render code reads detached light data. Missing, invalid
or disabled shadow data leaves that light unshadowed. Optional
[contact shadows](ContactShadows.md) add short-range visibility in deferred lighting.

Each `FProjectedShadowInfo` describes a receiver slice, its local UV transform,
caster volume and caster view. Caster collection visits the scene once for
the light's active projections. The resolved target owns a
`FDirectionalShadowMapLayout` mapping each projection to a pixel rectangle
in the light's atlas. The viewport, scissor and receiver uniforms use that
same mapping. Rectangles can share edges but cannot overlap.

One `FDirectionalShadowRenderer` manages a flat pool of depth targets.
A slot matches a shadow ordinal within a view, resolution and cascade count.
Views can reuse a matching slot in graph order. A family with mixed resolutions
or cascade counts keeps separate targets for those layouts. Preparation and
draw submissions trim unused slots after collecting the family. Each
`FResolvedDirectionalShadow` retains its target, view cache and comparison
sampler through graph setup. The depth pass registers that target directly.

Each slot owns a D32 `Texture2D` atlas with a sampled 2D view,
one 2D depth attachment and a linear clamp-to-border opaque-white
`LessOrEqual` sampler. `SingleMap` uses one square. `ThreeCascades` packs
three equal squares in one row when the width fits the device limit.
Otherwise it uses a 2×2 layout with the bottom-right square unused.

`FSceneViewSettings.DirectionalShadow.Resolution` is the side of each square.
Zero restores the default of 2048. Other values clamp to 256–4096.
Before fitting, the renderer also caps this value at the device's maximum
2D dimension for a single projection or half that limit for three cascades.
Fitting, texel snapping and caster LOD use the resulting square size.
Sampling uses the atlas extent and the guard inside each square. Logical
storage is `Width * Height * 4` bytes. At 2048 per projection the single map
costs 16 MiB, the 6144×2048 strip costs 48 MiB and a wrapped atlas costs 64 MiB.

## Fitting and caster preparation

`ThreeCascades` is the default. Reconstruct the camera frustum from eight
clip corners with depth in [0, 1]. Limit receiver depth to the nearer of the
camera far plane and `DirectionalShadow.MaxDistance`. Positive values clamp to
1–4096 world units. Non-finite or non-positive values restore 256.

- Perspective splits blend logarithmic and uniform distances with weights
  0.65 and 0.35. Orthographic splits are uniform.
- Each cascade after the first starts fitting before its nominal near split
  by 10% of **its own** depth interval. The shader blends both projections
  over this overlap. Outside the split range the receiver is fully lit.
- The normalized light direction is the forward axis. Use world +Z as up,
  falling back to +Y for parallel directions. Expand XY by the filter guard
  and snap each center to its own texel grid. Extrude the caster volume
  256 world units against light travel.
- Invalid inversion, basis, extents, matrices or split intervals disable
  that light's shadow. `SingleMap` uses one fit without cascade blending.

Caster collection traverses the authoritative scene once per light, including
off-camera primitives. Exclude primitives without cast intent before counting
submissions or projecting bounds. Evaluate visibility and primitive kind once, then store
per-cascade membership and invalid-bounds masks. Project world AABB centers
and half-extents once per distinct light basis. Near a rounding-sensitive
boundary, classify all eight corners with a scale-relative contact tolerance.
Keep touching boxes and invalid bounds conservatively. Disabling culling
skips projection.

Static and spline meshes select LOD using the fitted projection resolution.
The camera's visibility and LOD remain independent. Static meshes share
[retained batch inputs](../Scene/StaticMeshBatchPublication.md) while each
cascade owns its instance overlay and LOD selection. Each cascade gathers
immutable providers independently of siblings and camera collection.
Spline and explicit instance callbacks remain on the render thread.

Within one receiver and shadow submission, each static publication has
its own range of admission indices. Compatible cascades reuse successful
shadow input facts and the resolved batch from the first successful static
selection. Failed input capture can retry on a later cascade. Reuse requires
the same admitted snapshot, static section facts and raster mode. A different
LOD selects its own mesh index. An opaque caster using the default shadow
material can share that selection within the submission. This does not
publish the substitution into the persistent section cache. Each cascade
still supplies its own visibility, projection and depth bias.

All selected shadow draws request ShadowDepth. Initialize that pass mask
and request every shadow material group together. Receivers still derive
their masks per draw, including the separate water depth pass.

Uniform preparation checks shader readiness once per material proxy group
in each view. The representative command owns the material during queueing.
A group with no ready material rejects its draws. Each draw must match the
representative material before scene ownership, publication, input binding
and instance checks. The borrowed material pointer expires when preparation
returns. Collection and texture changes can take effect between view families
in the same render frame.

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
`min(0.00005, radius * length(texel.xy) / depthSpan)`, including caster
extrusion in the depth span. Scale the normal offset by `sqrt(1-cosine²)`
using the geometric-normal/light cosine, project, then apply comparison bias.

The 544-byte view lighting uniform contains a 448-byte shadow block at offset
64. It stores control, view-depth transform, four split boundaries, light
direction, transition fraction and three 128-byte cascade records.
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
| `CascadeCoverage`, `CascadeDifference` | Coverage or signed attenuation difference between adjacent cascades |

## Qualification and Decision Evidence

`DirectionalShadowBaselineVulkanTests` checks material eligibility, disabled
and Unlit behavior, subpixel motion, filtering and cascade selection. Read
the completed atlas once, compare immediate, serial and parallel recording
and verify depth coverage per rectangle. CPU tests cover split fitting,
atlas limits, overlap and caster membership.

Telemetry separates unique casters from per-cascade submissions. CPU timings
separate fitting and caster preparation from resource preparation. Optional
GPU timings isolate shadow depth from Scene Color. In the separate
`DirectionalShadowPerformanceVulkanTests` target, `ProfilesFiveBoxesWithPersistentDrawCommands`
and `ProfilesFrozenHighOverlapPreparationFixture` require warm static command
hits and zero misses with one and three cascades. For a non-shipping
diagnostic run, set `DURIN_SHADOW_OVERLAP=1`. The high-overlap fixture
uses 512 primitives and the small fixture keeps five. Each `ShadowOverlap`
line reports packet gather time, receiver collection through mesh task
launch and the intersection of the two intervals. Overlaps across cascades
can coincide, so their sum does not measure frame-time savings. See
[deferred lighting qualification](DeferredDirectionalLighting.md#memory-and-qualification)
for production timing references.

The October 2026 projection and command cache measurements remain in this
file's Git history at `1d6a38b34`. The completed plans record earlier decisions:

- [Caster preparation](../../../Plans/Archive/2026-08/DirectionalShadowCasterPreparation.md)
- [Bias and causal diagnostics](../../../Plans/Archive/2026-08/DirectionalShadowDiagnosticsAndBias.md)
- [PCF quality tiers](../../../Plans/Archive/2026-08/DirectionalShadowPCFQualityTiers.md)
- [Three-cascade selection](../../../Plans/Archive/2026-08/CascadedDirectionalShadows.md)

# Forward Lighting

Summary: Define scene-light ownership, deterministic view selection, and the shared forward/deferred lighting ABI.

Modules: Engine, Renderer

Last reviewed: 2026-12-19

Directional direct lighting may be attenuated by the selected view-local
shadow described in [Directional Shadows](DirectionalShadows.md). The shadow
record is part of the fixed reflected lighting ABI; all other lighting terms
retain the behavior documented below.

## Production surface ownership

Solid Lit views render regular opaque and masked geometry in the base pass. Deferred lighting consumes lit records and preserves Unlit emissive output. Sky, Single Layer Water and sorted translucency use dedicated passes. Wireframe and Unlit view modes select forward rendering.

[Renderer Frame Preparation](../Pipeline/RendererFramePreparation.md) owns the shared scene
pipeline and ordering. Special-forward work is selected by the immutable view
mode; resource failure never selects another lighting owner.

The fixed lighting ABI and the shared helpers below remain common to deferred
Lit evaluation and forward translucency. The admitted local
records therefore keep the same stable order, attenuation, BRDF, environment,
emissive, and shadow semantics across the composition boundary. See
[Deferred Directional Lighting](DeferredDirectionalLighting.md) for the
deferred consumption and failure contract.

## Scene ownership

Directional, point, and spot lights cross the game/render boundary as detached
`FLightSceneProxy` values. `DLightComponent` calls the component-level
`FSceneInterface::AddLight(this)`; Renderer-private `FScene` copies the stable
`FLightComponentId`, constructs the family proxy synchronously, and sends only that
proxy to its command queue. The component retains the raw proxy token only after
internal command admission succeeds, uses `RemoveLight(this)` for retirement,
and never reads the token. `FLightSceneRegistry` keys ownership by that exact
pointer and stores directional, point, and spot lights in one dense array.
Removal fills the gap with the last light and updates its scene index.
Only `FLightComponentId` identifies a component across scene updates.
The renderer rebuilds visibility after scene updates and keeps scene indices
fixed through submission.

`DLightComponent` owns identity, registration, hidden-owner, transform,
property-change, and retirement publication through the shared create, destroy,
and dirty render-state hooks. Directional, point, and spot components copy their
family data into concrete proxies. Published values never retain actors,
components, reflected assets, or editor objects.

## Authored values and bounds

Color and intensity are finite and non-negative; compatibility color channels
remain clamped to `[0, 1]`. Local range is finite and positive. Spot angles are
degrees with `0 <= inner <= outer < 90`; production authoring clamps the upper
bound to 89 degrees. Directions are normalized before publication. Invalid
directly submitted proxy values remain in scene ownership but are rejected as a
complete candidate during view preparation and never reach the GPU payload.

Each local light caches a world-space bounding sphere in `FLightSceneInfo`. Point
lights use their attenuation sphere. Spot lights enclose their spherical sector
using the outer cone angle and the light direction. Family collection and per-view
selection test this sphere against the frustum planes, keeping plane contact visible.
Packing translates its center once per selected view. Grid projection and deferred
volume depth testing share these bounds. Shading uses the physical light origin
and attenuation range from the 64-byte GPU record.

## Per-view selection and diagnostics

The fitted `FSceneViewRequirements` determines which views select local lights
before family collection. Lit views can evaluate local light in forward
materials, including sorted translucency and wireframe. Solid Lit also needs
the production deferred pass. On Unlit views, an isolated deferred Local or
Final output, or a qualification of composed lighting, needs the list. An AO
diagnostic replaces that isolated output. GBuffer material capture and shadow
depth alone request no local lights.

`FViewInfo::ComputeLightVisibility` fills `VisibleLightInfos` per view.
With scheduling enabled, nonempty light lists run as tasks for multiple
views, at least 1,024 primitives or at least 256 lights. Other lists run
inline. Family sorting waits only for light visibility.
Each scene index addresses one visibility record in each
view. Directionals use the view channel mask. Local lights additionally require
a consuming view and pass the fitted frustum test when culling is enabled.
`FLightSceneInfo::ShouldRenderLight` reads this result without repeating the test.

`GatherAndSortLights` admits valid lights visible to at least one view.
Sorting changes only the family list, leaving scene indices intact.
The renderer owns the family's `FSortedLightSetSceneInfo` and passes it directly
to light grid setup, deferred lighting and statistics collection. Views retain
visibility flags, a compact list of visible directional proxies and the main
light's index in that list. The standard deferred offset counts only visible
lights, so deferred lighting filters by view before applying the offset. An empty
selection sets the uniform's local count to zero. Directional light selection
also serves shadow and cloud consumers and has its own lifetime.

The family gathers eligible directional proxies once. Each view selects the highest-ranked
light whose view lighting channel mask intersects its own (both default to bit zero)
as its main light. Forward surfaces, translucency and single-layer water use only
this directional light. [Deferred lighting](DeferredDirectionalLighting.md#shared-lighting-semantics)
also accumulates the other visible directionals.
Directional candidates are ranked by descending `ForwardShadingPriority`
(default zero). Equal priorities favor the largest squared length of linear RGB
multiplied by intensity, then the lowest `FLightComponentId` for an exact tie.
The family keeps one `FSortedLightSceneInfo` array. Clustered-capable lights
precede `ClusteredSupportedEnd`, then standard-only local lights precede
`LocalLightsEnd`. Directionals follow both ranges. Each local range sorts points
before spots, then by ascending component ID within each type. Both current local
light types support clustered shading. The grid and standard deferred passes
iterate this shared range in order, skipping hidden entries. Each view counts visible clustered lights
to determine the split in its compact grid. Grid indices address uploaded
records and are independent of scene indices. Each view compares matching directionals
when choosing its main light. Selection also supplies per-view statistics for views
with no lit receivers. Grid preparation checks for a lit forward or translucent draw,
or a lit GBuffer receiver for a clustered deferred output. A post-base-pass extension
can populate the GBuffer and is conservatively treated as a possible receiver for
that output. Production opaque point and spot light volumes can run without a grid. Forward
or isolated clustered consumers in the same view still get the complete list.
With selected local lights and a grid consumer, the view uploads all selected
local lights and builds one grid shared by its shading passes. Otherwise the shader
local count is zero and the view skips the grid dispatch.

`PerViewStatistics.Lights` reports the size of the view's visible directional list,
independent of which shading paths consume the list.
When a view requests statistics, publication counts point and spot lights by
type in its visible range, including lights selected for views without lit
receivers. Gathering and visibility filtering do not track rejection reasons.

## Shared view lighting ABI

Each view allocates a 16-byte-aligned dynamic uniform. Generated Lit surface shaders and fullscreen deferred share its count and the same read-only byte-address buffer.

| Field | Layout | Bytes |
| --- | --- | ---: |
| View position | `float4` | 16 |
| Forward light selection | `uint HasDirectionalLight`, `uint NumGridLights`, `uint2` padding | 16 |
| Forward main light | direction `float4`, color/intensity `float4` | 32 |
| Directional shadow record | control, depth/splits/transition, three matrix/bias/filter/valid-region cascade records | 448 |
| Environment rotation | inverse source quaternion `float4` | 16 |
| Environment control | intensity, maximum prefilter mip, reserved | 16 |
| Total | 16-byte aligned | 544 |

Each local record is 64 bytes. Its four vectors hold camera-relative position
and inverse range, direction and type, color and intensity, and spot cone terms.
View preparation selects scene lights and sets the grid light count according
to the active consumers. A volume-only view keeps its selection with a zero
grid count. Prewarming and views without grid consumers skip local record packing.
Grid and volume draws use the same camera-relative parameter conversion.

`AddLightGridPass` builds the grid during graph construction, validates its size
and dispatch dimensions, then creates a transient RDG buffer for the entire grid.
It uploads grid parameters, local records and projected bounds together.
A compute pass fills the cell headers and local light indices after this input
region. Directionals consume no grid capacity. Without a grid the view binds a
device-lifetime one-record dummy.
The shadow-only fallback allocates a separate zeroed common uniform.

Explicit pipeline preparation precaches `Scene.LightGridInjection` in the view's
preparation batch. The RDG pass captures the compute shader and group count.
When the pass executes, `SetComputePipelineState` acquires the required pipeline
and records a command-list wait if compilation is pending. The view holds no
compute pipeline reference.

Detailed telemetry derives `LocalRecordUploadBytes` from the grid light count
at publication (64 bytes per uploaded light). Grid metadata, the dummy and
shadow fallback are excluded.

The view uses 64-by-64-pixel tiles and 32 logarithmic view-depth slices. The last
slice extends to infinity. The CPU projects each range bound once, conservatively
covering the whole screen when it crosses the eye plane. Its inclusive cell bounds
also give the exact index capacity. `Scene.LightGridInjection` writes an offset and
count per cell and packs the overlapping light indices in record order. Forward and
deferred shaders select the cell using the viewport-relative pixel and translated
world position. If the device storage range is exceeded, the pass coarsens XY
and then Z. Graph construction fails before execution if even one cell cannot
hold all selected lights or the dispatch exceeds device limits.

## Direct-light equations

Directional proxy direction follows emitted travel, so shading uses its
negation as surface-to-light. Local lights use:

```text
d2 = dot(lightPosition - surfacePosition, same)
inverseSquare = 1 / max(d2, 0.05^2)
x = sqrt(d2) / range
rangeWindow = x >= 1 ? 0 : (1 - x^2)^2
```

This is finite at the light position and exactly zero at and beyond range.
Point radiance is `color * intensity * inverseSquare * rangeWindow`.

For a spot light, `c` is the cosine between normalized light direction and
light-to-surface, `ci = cos(inner)`, and `co = cos(outer)`:

```text
t = saturate((c - co) / (ci - co))
cone = t^2 * (3 - 2t)
```

The cone is one at the inner boundary and zero at the outer boundary. When the
angles are equal, the hard edge is one only for `c > co`, so the exact boundary
is zero. Each selected light calls the shared PBR direct-light function;
contributions add before environment lighting and emissive. Unlit surfaces and
Unlit view mode retain their established behavior.

## Performance gate

The qualification target is NVIDIA GeForce GTX 1060 6GB at 1920x1080, using RHI
GPU timestamp queries around Scene Color after warm-up. The representative
fixture is an opaque full-screen receiver plus masked/translucent overdraw. The
accepted incremental median for `1 + 4` over the single-directional baseline is
1.0 ms across at least 120 measured frames. This historical forward-tier
qualification selected `1 + 4` and rejected `1 + 8`. Current hybrid production
timing gates belong to [Deferred Directional Lighting](DeferredDirectionalLighting.md#memory-and-qualification).
These historical budget comparisons predate the tiled light grid. See the [view local light resources plan](../../../Plans/ViewLocalLightResources.md) for image checks and measurements.

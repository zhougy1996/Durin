# Forward Lighting

Summary: Define scene-light ownership, deterministic view selection, and the shared forward/deferred lighting ABI.

Modules: Engine, Renderer

Last reviewed: 2026-12-11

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
pointer and owns authoritative directional, point, and spot `FLightSceneInfo`
views. A rebuild admits removal of the old proxy before adding the new proxy,
so a family change cannot leave stale typed membership.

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

`FSceneRenderer::GatherAndSortLights` visits the scene's point and spot lists
once per family submission if any view needs local lights. The shared
`FSortedLightSetSceneInfo` includes each valid local light visible to at least
one consuming view. Each view checks the common proxy's view lighting channel
mask and its fitted frustum before packing its records. With frustum
culling disabled, the channel mask still applies.
Both passes consume the same per-view selection. An empty
selection sets the uniform's local count to zero. Directional light selection
also serves shadow and cloud consumers and has its own lifetime.

The family gathers eligible directional proxies once. Each view takes the highest-ranked
light whose view lighting channel mask intersects its own (both default to bit zero).
Directional candidates are ranked by descending `ForwardShadingPriority`
(default zero). Equal priorities favor the largest squared length of linear RGB
multiplied by intensity, then the lowest `FLightComponentId` for an exact tie.
The family keeps one `FSortedLightSceneInfo` array. The local record range contains
point lights followed by spot lights, with ascending component ID within each type.
The remaining entries are directionals. Each view compares matching directionals
when choosing its main light. Selection also supplies per-view statistics for views
with no lit receivers. Grid preparation checks for a lit forward or translucent draw,
or a lit GBuffer receiver for a clustered deferred output. A post-base-pass extension
can populate the GBuffer and is conservatively treated as a possible receiver for
that output. Production opaque point and spot light volumes can run without a grid. Forward
or isolated clustered consumers in the same view still get the complete list.
With selected lights and a grid consumer, the view uploads all selected
lights and builds one grid shared by its shading passes. Otherwise the shader local
count is zero and the view skips the upload and grid dispatch.

`PerViewStatistics.Lights` reads the directional count written to the view uniform
and the point and spot counts from the packed local records. A detailed
subscriber also receives submitted, rejected, frustum-culled, visible, and
overflow counts as applicable to each light family. Gather checks that accepted
candidates reconcile with the visited scene lists. For a successfully submitted
view the counts satisfy

```text
directional submitted = rejected + selected + overflow
point submitted = rejected + frustum culled + selected
spot submitted = rejected + frustum culled + selected
```

## Shared view lighting ABI

Each view allocates a 16-byte-aligned dynamic uniform. Generated Lit surface shaders and fullscreen deferred share its count and the same read-only byte-address buffer.

| Field | Layout | Bytes |
| --- | --- | ---: |
| View position | `float4` | 16 |
| Counts | `uint4` (`x` directional, `y` local) | 16 |
| Directional record | direction `float4`, color/intensity `float4` | 32 |
| Directional shadow record | control, depth/splits/transition, three matrix/bias/filter/valid-region cascade records | 448 |
| Environment rotation | inverse source quaternion `float4` | 16 |
| Environment control | intensity, maximum prefilter mip, reserved | 16 |
| Total | 16-byte aligned | 544 |

Each local record is 64 bytes. Its four vectors hold camera-relative position
and inverse range, direction and type, color and intensity, and spot cone terms.
View preparation packs the records and sets the shader light count according to
the active consumers. A view that only draws deferred light volumes can have
packed records and a zero grid light count.

`AddLightGridPass` builds the grid during graph construction, validates its size
and dispatch dimensions, then creates a transient RDG buffer for the entire grid.
It transfers the grid parameters, light records and projected bounds to RDG in
one upload. A compute pass fills the cell headers and light indices before
graphics consumers read the buffer. A zero grid count binds a device-lifetime
one-record dummy and skips projection, upload and dispatch. The shadow-only
fallback allocates a separate zeroed common uniform.

Explicit pipeline preparation precaches `Scene.LightGridInjection` in the view's
preparation batch. The RDG pass captures the compute shader and group count.
When the pass executes, `SetComputePipelineState` acquires the required pipeline
and records a command-list wait if compilation is pending. The view holds no
compute pipeline reference.

`LocalRecordUploadBytes` measures the record portion (64 bytes per uploaded light). Grid metadata, the dummy and shadow fallback are excluded.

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

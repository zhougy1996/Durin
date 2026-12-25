# Contact Shadows

Summary: Screen-space contact shadows add short-range visibility to each eligible deferred directional light.

Modules: Engine, RenderCore, Renderer

Last reviewed: 2026-12-25

## Selection and composition

Each directional light sets `ContactShadowLength` in world units. Zero
(the default), negative or non-finite lengths disable the effect. A positive
length requires an active directional shadow map and a deferred view whose
`DirectionalShadow.bAllowContactShadows` is true (the default).
The [viewport controls](../../../Editor/Architecture/LevelEditing/ViewportRenderingDiagnostics.md)
can suppress contact shadows for the whole view. Prepare the execution route
once if any prepared light requests tracing, then bind each eligible light's
direction and length separately. Views without deferred receiver draws skip
the pass. Only opaque and masked `GBufferStandardLitFlag` receivers participate.

After GBuffer completion, the pass produces one `R8_UNORM` visibility texture
per eligible light. Deferred lighting multiplies that light's direct term by
visibility after [cascade attenuation](DirectionalShadows.md). Local lights,
environment, emissive, Unlit and translucent output remain unchanged.
The pass has no Scene Color dependency. Off-screen casters still require
shadow maps.

## Tracing

The shader reconstructs the receiver from D32 depth and uses geometric
normals from the GBuffer. Backfacing receivers return full visibility.
The directional BRDF already handles the grazing-angle cosine.

| Limit | Value |
|---|---|
| World-space ray length toward the light | Per-light `ContactShadowLength` |
| Projected length from the biased origin | 48 pixels |
| Distance fade | Actual hit distance and the last 25% of the screen budget |
| Traversal bound | `2 * ceil(screen budget) + 3`, currently 99 iterations |

Clip the ray to the viewport and homogeneous depth range before projection.
Visit every depth cell containing a positive-length interval of the projected
ray. Perspective-correct interpolation recovers the world-space endpoints.
At grid corners, advance both axes together. A ray with zero projected length
tests its entire world interval in the origin cell.

Each depth texel represents a plane through its reconstructed position,
oriented by its geometric normal. A hit requires the ray to cross the plane
inside that cell's interval. Use the first intersection for attenuation.
Load depth and normals with exact texel fetches to avoid interpolating
silhouette depths. Precision depends on the rasterized depth and normals.
There is no temporal history, blur, thickness expansion or binary refinement.

## Receiver bias

Scale the constant-depth pixel radius by 1.5. Offset the ray along the
geometric normal by half that radius, clamped to at least 0.0005 and at most
5% of the trace distance. The radius affects only receiver bias.
For parallel planes, reject self-intersections within the greater of 0.0005
and 5% of the scaled radius. More distant parallel surfaces can block the ray.

## Execution and failure handling

| Route | Selection and output |
|---|---|
| Compute | Prefer synchronous 8×8 groups over the entire target. Write every pixel, including visibility one outside a constrained viewport. |
| Fragment | Use a fullscreen draw with white clear and viewport scissor when compute resources or storage support are missing. |
| White texture | Use visibility one for invalid light or matrix inputs or unavailable producer resources. |

Select the route before graph compilation. Compute transitions the five
GBuffer/depth inputs to compute read and the discarded target to compute
read/write. After dispatch, restore the inputs and publish the target for
graphics reads. The work stays on the graphics queue.

Compute and fragment shader and PSO resources publish and invalidate independently.
Compute requires sampled and storage access. Fragment requires a render target.
Transient textures follow [frame resource lifetimes](../Pipeline/RendererFramePreparation.md#resource-lifetime-classes).
A shared graph allocation failure follows the frame abort contract.

## Diagnostics and qualification

Per-view counters report route, selection reason, dispatches, draws and
active and retained bytes. Optional GPU timings include producer transitions
through handoff and exclude deferred consumption.

`DirectionalShadowBaselineVulkanTests` checks compute and fragment parity,
using orthographic and perspective cameras with reversed-Z scene depth.
At an almost edge-on wall, interior shadow samples must retain continuous
coverage and change by at most four 8-bit display levels under subpixel motion.

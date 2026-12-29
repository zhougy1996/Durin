# Minimal GBuffer Contract

Summary: Define the qualified opaque/masked geometry transport consumed by deferred lighting and later screen-space effects.

Modules: RenderCore, Renderer, RHI

Last reviewed: 2026-12-30

## Scope and Ownership

The minimal GBuffer represents eligible opaque and masked StaticMesh and
SplineMesh draws. Unlit writes emissive SceneColor and depth with zero lighting flags. The pass owns depth writes for all admitted opaque and masked surfaces, including assets authored with disabled depth writes. A vertex factory must support GBuffer for these draws. Translucent, special forward, sky,
and editor-assistance surfaces do not publish records. Masked rejection occurs
before any attachment write.

Production solid Lit views require a complete set of GBuffer attachments. This pass is the
sole depth/material owner for eligible opaque/masked records.
[Buffer Visualization](../Materials/MaterialSceneInputs.md#independent-inspection-materials)
reads named scene textures through post-process materials. Selection leaves
mesh passes and attachment layouts unchanged. Forward views can inspect
DeviceDepth. A material requiring missing GBuffer data produces a magenta
result. Failed material preparation leaves the ordinary display input intact.

`FSceneViewRenderOptions::bEnableGPUCulling` is a separate, default-disabled
diagnostic opt-in. It affects compatible opaque and masked StaticMesh records
in this pass. Spline, translucent, shadow, hit-proxy and
editor-assistance geometry use their direct routes.

GBuffer uses one [RDG dispatch pass](RenderGraph.md#parallel-raster-recording)
per view. Renderer resolves instance-culling bindings in the parent, partitions
the finalized draws into ordered ranges and sets the view rectangle in each
range. RDG owns the native attachments and command lists for every range count.
An empty first view still clears its attachments and subsequent views load
the shared targets.

The mesh pass owns its recording status. It marks an empty range set or
starts a nonempty set as complete. Any range failure marks the pass incomplete
without dropping other commands. The depth, depth tile and visibility buffer accesses
order GBuffer, HZB reduction, bounds testing and readback on the GPU.
Copy recording can proceed while draw ranges are still recording.
After graph execution and GPUScene registration, the render thread
publishes the view’s pending request only on family and view success
with a complete nonempty draw. Empty or incomplete draws can incur a
copy whose results are discarded.

The GPUCulling and UnCulled compute passes use owned command lists for
recording. RDG orders their barriers and queue dependencies. RHI still
translates compute dispatches serially.

## Single Layer Water

Single Layer Water uses separately prepared opaque or masked StaticMesh draws.
After sky rendering, opaque lighting, and applicable cloud
composition, the graph snapshots linear HDR color and device depth. Water
depth and coverage select the nearest fragment using the active depth
convention. Shading uses the same displacement and mask, tests equal depth
read-only, and uses only the snapshots for refraction. It combines direct
surface lighting and the volume with separately evaluated view and bed paths.
Its records carry the selected surface normal, roughness and dielectric F0.

When a filtered sky environment is ready, a fullscreen pass uses only covered
pixels and those surface records to accumulate sky specular into the existing
HDR target. Direct specular belongs to water shading. Both passes preserve scene
alpha and finish before sorted translucency. Views without eligible water draws
schedule no water passes or targets. This path uses full-resolution inputs and
supports above-water rendering and sky environment reflections.

Graph construction forwards the shaded water color and depth when the reflection
pipeline, environment inputs, lighting uniform or reflection view uniform is
unavailable. Depth and shading select opaque or masked water materials and batch
their commands independently. Failure to build one variant removes only its
pass bit while the other remains eligible. Both passes read the current view
and instance bindings from RDG. The shading pass also reads the current water
snapshot. Each pass skips rejected commands and continues
drawing. A depth-only surface can occlude later geometry. Sky reflection requires
a written shading record, identified by the alpha channel of the cleared
normal/roughness attachment. Later passes consume the scene attachments directly.

## Compatible Instance Culling

The GBuffer pass uses the existing `FInstanceCullingManager` for both
instance-processing modes regardless of the visibility switch. Standalone Local
meshes have already passed primitive visibility. `UnCulled` writes their
IDs in order and preserves direct draw counts. Eligible indexed ISM ranges
use `Generic` and indirect drawing. Individual ISM inputs use `Generic` when
visibility tests are enabled and `UnCulled` otherwise. With tests disabled,
setup supplies the final indirect counts and all lanes write ordered IDs
without reading bounds or incrementing counters. Both modes use the same graphics shaders and material bindings.

Only adjacent commands sharing a valid state bucket can share an indirect
argument across draws. A dynamically built draw keeps its own argument
even when the next draw has identical geometry and shader bindings.

Admission checks the storage ranges, packed indices and dispatch capacity
needed by each group. Unsupported groups and groups that cannot fit use
the CPU stream. Setup builds that stream after grouping, only for the
remaining draws. Both GPU modes require a successful dispatch. Transitions
between modes split command groups. The shader writes ordered IDs directly
after the generic output interval, without bounds tests or atomic increments.

Candidates carry Instance ID and argument index. Compute reads persistent and
dynamic instance bounds and high/low origins from their shared GPUScene.
Each nonempty bin has its own compute dispatch. Generic declares the shared
instance-buffer read and writes visibility and arguments. UnCulled reads
only single-instance items and batch headers. No per-view bounds or
transform array is generated or uploaded. The aggregate CPU broad phase remains;
compute tests admitted instances against the same six camera-relative planes and
world-scale contact margin, with an additional FP32 roundoff allowance. A disabled
or unsupported frustum supplies zero planes and retains all admitted instances.
Invalid packed bounds are retained conservatively.

Each generic group reserves a contiguous visible-ID interval and one 20-byte indexed
argument. `FirstIndex` and signed `VertexOffset` preserve direct geometry;
`FirstInstance` selects the group's interval. Mesh vertex shaders
add `SV_StartInstanceLocation` to relative `SV_InstanceID`. The 144-byte compute
uniform contains six translated planes, view origin high/low, relative tolerance,
work and plane counts, view offsets and the number of visibility-tested lanes. Graphics reuses the ordinary
command and pass bindings, overriding only the selected ID buffer and indirect
argument range. See [GPUScene submission](../Scene/GPUScene.md#instance-culling-contexts).

RDG owns immutable uploads, compute storage writes, graphics storage reads and
exact indirect-record reads. Optional async assignment is a logical role; it
can map to the same physical graphics queue. No CPU readback drives rendering.
Unavailable capability, incompatible/small/over-budget groups and pre-record
shader, pipeline or command admission failures select direct draws. Allocation
failure terminates execution when the resource is acquired; submission or completion
failure follows the existing terminal RHI contract. Neither path silently
publishes incomplete geometry or performs an unordered late redraw.

## Record Encoding

Deferred rendering requires five color attachments. Renderer startup and
settings updates disable hybrid rendering below that limit. Forward
rendering remains independent. All deferred views use four RGBA8 records,
the existing RGBA16_FLOAT SceneColor at MRT3 and sampled D32 scene depth.
Geometry seeds SceneColor with emissive RGB and alpha one.

| Attachment | Format | Channels |
| --- | --- | --- |
| `GBufferMaterial` | `RGBA8_UNORM` | Base color RGB, ambient occlusion A |
| `GBufferNormals` | `RGBA8_UNORM` | Octahedral shading normal RG, octahedral geometric normal BA |
| `GBufferSurface` | `RGBA8_UNORM` | Metallic R, Specular G, effective perceptual roughness B, flags/255 A |
| MRT4 `GBufferModelData` | `RGBA8_UNORM` | ClearCoat weight R, clamped coat perceptual roughness G, zero B/A |

Deferred lighting reads mip zero and layer zero, using the color aspect for
GBuffer and the depth aspect for SceneDepth. It obtains native views during pass recording.

GBuffer records clear to zero. SceneColor clears to the view clear color. Bit 0 of the decoded flags is `StandardLit`;
baseline records use `1`. Low model bits `2` identify ClearCoat; authored
Specular adds bit 7, giving `130` for ClearCoat. Bit 7 identifies authored nondefault or dynamic
Specular; these DefaultLit records use `129`. Zero denotes a pixel without a deferred lighting receiver, including Unlit geometry and the cleared background.
Bits 2..6 remain zero. Without bit 7, Specular decodes as exactly 0.5,
avoiding midpoint UNorm8 bias in baseline lighting. Authored Specular has error
<=1/510 and dielectric F0 error <=0.08/510. This compatibility flag is a Durin
policy, not UE's binary layout. The metallic/specular/roughness grouping follows
UE's GBufferB semantic packing. Opaque/masked effective opacity decodes as one;
translucent opacity remains in the forward path. The model-specific custom data slot
at MRT4 carries ClearCoat parameters. DefaultLit and Unlit pixels leave it
undefined. Consumers check the shading model before using these channels.
PSO precaching, scene publication and rendering use the same five-target layout.
Primitive identity is counter-owned and not stored per pixel.

The shading normal includes the authored normal-map perturbation. The
geometric normal is the independently encoded, oriented visible-side normal
before normal mapping. Both use the shared octahedral contract. Base color,
metallic, authored roughness, AO, emissive, opacity, and mask decisions come
from the same material evaluation used by forward rendering rather than a
parallel material model. For standard-Lit records, `GBufferSurface.B` stores
the effective roughness after the shared derivative-based specular-AA policy
has combined authored roughness with bounded variance of the final world-space
shading normal. Deferred consumers use that stored result directly and never
filter the decoded/quantized neighboring normals a second time. Disabling the
per-view development A/B seam stores the existing authored/clamped result;
material assets and the GBuffer format do not change.

## Decode and Reconstruction

CPU validation uses `GBufferContract`; shaders include
`Material/GBufferDecode.slang`. These implementations own channel decode,
octahedral normal decode, optional model-data decode, validity, and
pixel-center analytic depth reconstruction.

World position is not stored. Consumers reconstruct view-relative position
from D32 and the view projection parameters with the qualified analytic
reversed-Z perspective or orthographic equation. They must not substitute a
cancellation-prone inverse view-projection multiply. The result must be finite
and remain within `max(0.002, 3e-5 * distance-to-view)` world units of the
forward interpolant. Quantized normals allow at most `1.0 degree` angular
error. Coat lighting is evaluated from the decoded normal and model channels;
sharp lobes can amplify their bounded quantization error. Numerical validation
compares the lighting against independently decoded inputs and records the
predicted difference from full-precision forward inputs separately.
UNORM material channels allow `1/510` absolute error. Emissive allows
`1.0%` relative error in `[2^-14, 64]` and `2^-14` absolute error below that
range.

## Pass and Resource Lifecycle

A ViewFamily allocates one set of material, normal and surface records at the
output extent when its first deferred view is prepared. All deferred views bind the same
set, including ModelData. The first writer clears all
GBuffer records together and subsequent writers load them. Each geometry pass
draws in its fitted view rectangle. Production lighting reads those same
texels and accumulates into the corresponding scene-color rectangle. SceneColor retains the HDR seed;
HybridBootstrap loads it; sky draws test equality against the view far depth
without depth writes, so covered receivers retain their seed. During graph setup
the hybrid path validates the prepared required sky draw and prepares the production
lighting pipeline and view uniform. On success the two passes share the loaded
scene-color attachment. On rejection, graph setup omits the remaining lighting and output passes for
that view. Other prepared views can still write their rectangles. Production deferred
lighting adds lighting using
RGB One/One blending with source-alpha Zero and destination-alpha One. It
does not bind or sample SceneColor while writing it. D32 follows the
existing reversed-Z clear/write contract and is shader-readable after the
pass. Static and spline pipelines differ only in vertex
transport; fragment material evaluation and record encoding are shared.

The instance-processing route follows the admission and storage contract
above. RDG declares scene reads, immutable ID uploads, compute output writes,
graphics visibility reads and indirect-argument reads explicitly. It never maps
those buffers or waits for a CPU visibility result to render. A failed graph or
submission is terminal; it cannot trigger an unordered late redraw. Async compute
is a scheduling hint with a graphics-queue fallback.

The pass uses a complete set of targets for the requested extent. It requires
published shader bindings and a compatible pipeline. Device
invalidation, explicit release, and shutdown clear dependent resources before
retry. A failed production pass returns `RendererResourcesUnavailable`. It does not
present a partial image or select another lighting owner. No
view may sample stale attachments from another view or extent.

The four GBuffer records cost 16 bytes per pixel, or 33,177,600 bytes at
1920x1080. Base and coat roughness use the full UNorm8 range with error <=1/510.
Only direct GGX evaluation applies a minimum roughness. Both models retain the same two octahedral normals. Scene Color/depth and final SDR output are accounted separately.
Allocation and retention follow [frame resource lifetimes](RendererFramePreparation.md#resource-lifetime-classes);
feature byte costs do not define independent cache quotas.

Directional contact visibility is an optional downstream consumer of material
flags, geometric normal, and D32. It accepts only DefaultLit and ClearCoat records and owns
its separate on-demand single-channel output; it does not change GBuffer
packing.

## Diagnostics and Qualification

The HZB tester accepts results only after at least
one native draw and successful submission of every command after instancing.
If a required cached command is missing, visibility discards the pending
occlusion batch before scheduling HZB work. This leaves the current frame's
visibility decisions intact.
Production allocates no separate emissive texture. Use WorldNormal and
GeometricNormal for decoded normals, DeviceDepth for raw D32, and
SceneDepthWorldUnits for linear view depth. The
[visualization catalog](../Materials/MaterialSceneInputs.md#independent-inspection-materials)
uses the shared material decode for these channels. Repeated tiles and
exports share one geometry submission per view.

Compiled logical queue roles and physical graphics/compute queue
counts are separate.

`GrayboxSceneQualificationTests` loads the authored Sandbox arena and checks
floor and wall picking, shadows, sky lighting, exposure and antialiasing in the
final image. `MaterialRenderingVulkanTests` checks that editing an instance
tint changes the rendered grid and restoring the tint restores the image.
Both fixtures use the renderer's default submission policy.

`GBufferQualificationTests` selects Vulkan on Windows and Metal on macOS.
The split-view fixture compares five attachments across direct and
indirect-enabled draws and serial, auto and parallel recording. A separate
16×16 case exercises the RDG buffer copy with real HZB kernels and checks
that only complete, successful views publish feedback for later use
when the copy is ready.
When parallel recording is available, a task event delays GBuffer ranges
until the independent readback has recorded.

The lighting case renders five box actors and a platform under a
directional light. Hiding the center box must change the final image. Turning
the light intensity down to zero must lower the total RGB value. Restoring
visibility and intensity must reproduce the original pixels. The renderer
selects the draw path and owns all intermediate attachments.

[Deferred Directional Lighting](../Features/DeferredDirectionalLighting.md#memory-and-qualification)
records historical per-pass timing references.

Performance evidence requires an exclusive quiet GPU lane. The `durin-gpu`
resource lock serializes targets inside one CTest scheduler, but it does not
coordinate independent DevTool/CTest processes, other worktrees, applications,
or GPU-accelerated desktop tools. Results collected while those competitors are
active must not be used to revise a reference. A production p95 above 125%
of its median signals a need for a quiet rerun. Stable sustained external
load cannot be distinguished from a renderer regression by timestamps alone.

## Deferred Input Contract

[Deferred lighting](../Features/DeferredDirectionalLighting.md) consumes valid standard-Lit
records, D32, immutable view parameters, and shared lighting/shadow resources.
It owns lighting composition and parity while this document owns packing,
decode, and reconstruction. Missing or incomplete required production inputs
fail the view; cleared or stale data must never be silently shaded as geometry.
Packing changes require an explicit contract and qualification rebaseline.

## Related Code

- `Engine/Source/Runtime/Renderer/Public/GBufferContract.h`
- `Engine/Source/Runtime/Renderer/Private/Renderers/GBufferMeshPass.cpp`
- `Engine/Source/Runtime/Renderer/Private/Renderers/GBufferRendering.cpp`
- `Engine/Shaders/Slang/InstanceCulling.slang`
- `Engine/Shaders/Slang/Material/SurfaceMaterial.slang`
- `Engine/Shaders/Slang/Material/GBufferDecode.slang`

## Related Documentation

- [Forward Lighting](../Features/ForwardLighting.md)
- [HDR Scene Color and Display Mapping](HDRSceneColorAndDisplayMapping.md)
- [Viewport Rendering](ViewportRendering.md)
- [Hybrid Deferred Rendering Roadmap](../../../Roadmaps/Archive/2026-08/HybridDeferredRendering.md)

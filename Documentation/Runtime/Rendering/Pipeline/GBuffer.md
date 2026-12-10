# Minimal GBuffer Contract

Summary: Define the qualified opaque/masked geometry transport consumed by deferred lighting and later screen-space effects.

Modules: RenderCore, Renderer, RHI

Last reviewed: 2026-12-06

## Scope and Ownership

The minimal GBuffer represents eligible opaque and masked StaticMesh and
SplineMesh draws. Unlit writes emissive SceneColor and depth with zero lighting flags. The pass owns depth writes for all admitted opaque and masked surfaces, including assets authored with disabled depth writes. A vertex factory must support GBuffer for these draws. Translucent, special forward, sky,
and editor-assistance surfaces do not publish records. Masked rejection occurs
before any attachment write.

Production solid Lit views require a complete set of GBuffer attachments. This pass is the
sole depth/material owner for eligible opaque/masked records. Explicit A/B
tests may still request the isolated qualification route with the Renderer-private
`FScopedRendererQualificationPolicy`; the graph executor snapshots that policy
once. Graph setup prepares the isolated draw before declaring its color target.
An admitted draw remains a graph root for capture and timing. It supplies the
display input only for AO visualization, subject to the GBuffer debug selection.
A rejected draw leaves display mapping on its ordinary input and creates no
isolated target.
Production `FSceneViewRenderOptions` contains no qualification route switch.
`GBufferDebugMode` visualizes attachments produced by the current view. Emissive
and material-input visualization sample the base-pass color before later lighting.
Other modes can publish a late debug texture. Post processing reads the selected
RDG texture. A missing channel publishes a solid magenta target. When debug
resources cannot be prepared, the pass publishes no texture and post processing
retains its eligible input. Enabling visualization leaves mesh pass selection
and the GBuffer layout unchanged, including for Forward wireframe views.

`FSceneViewRenderOptions::bEnableGPUCulling` is a separate, default-disabled
diagnostic opt-in. It affects compatible opaque and masked StaticMesh records
in this pass. Spline, translucent, shadow, hit-proxy and
editor-assistance geometry use their direct routes.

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
their commands independently. Each pass skips rejected commands and continues
drawing. A depth-only surface can occlude later geometry. Sky reflection requires
a written shading record, identified by the alpha channel of the cleared
normal/roughness attachment. Later passes consume the scene attachments directly.

## Compatible Instance Culling

`FInstanceCullingManager` owns compute resources, registered views and pass-local
contexts. GBuffer creates a context for its ordinary mesh pass; there is no
culling-specific graphics shader, pipeline key or material stage. A group shares
the retained description, collected inputs, prepared graphics command and material
bindings. Eligible Local-domain indexed draws have one original instance, valid
scene IDs, finite authoritative bounds and no instance-frequency input streams.
Groups need at least 64 candidates. This remains a structural diagnostic floor,
not a measured performance threshold or a reason to enable culling by default.

Admission accepts whole groups within 65,536 candidates and 4 MiB of transient
storage: eight bytes per candidate, four bytes per visible ID and 20 bytes per group
for indexed arguments. Scene capacity is accounted separately. Smaller or rejected
groups use ordinary submission, including CPU instancing for compatible runs.
Each shared run selects indirect or CPU submission as a whole. Failed compute
admission or dispatch preserves complete CPU fallback through the same selection table.
CPU and GPU paths consume the same ordered effective-state runs. GPU admission
adds indexed-draw, valid-ID, domain, threshold and budget checks without rebuilding
state groups. Production forms runs after mesh batch admission.
GPU-only eligibility does not split CPU-compatible runs. The table carries one
dispatch result and one argument selection per run, with no enable-flag repair phase.

Candidates carry Instance ID and argument index. Compute reads persistent and
dynamic instance bounds and high/low origins from their shared GPUScene.
One compute dispatch declares the shared instance-buffer read and writes visibility
and arguments. No per-view bounds or
transform array is generated or uploaded. The aggregate CPU broad phase remains;
compute tests admitted instances against the same six camera-relative planes and
world-scale contact margin, with an additional FP32 roundoff allowance. A disabled
or unsupported frustum supplies zero planes and retains all admitted instances.
Invalid packed bounds are retained conservatively.

Each group reserves a contiguous visible-ID interval and one 20-byte indexed
argument. `FirstIndex` and signed `VertexOffset` preserve direct geometry;
`FirstInstance` selects the group's interval. Fixed and generated geometry stages
add `SV_StartInstanceLocation` to relative `SV_InstanceID`. The 144-byte compute
uniform contains six translated planes, view origin high/low, relative tolerance,
candidate/plane counts and padding. Graphics reuses the ordinary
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

Every extent owns three cleared GBuffer attachments and uses existing sampled
`D32` scene depth. Default-only geometry has four MRT outputs: these three records
and the existing `RGBA16_FLOAT` SceneColor, seeded with Emissive RGB and alpha one:

| Attachment | Format | Channels |
| --- | --- | --- |
| `GBufferMaterial` | `RGBA8_UNORM` | Base color RGB, ambient occlusion A |
| `GBufferNormals` | `RGBA8_UNORM` | Octahedral shading normal RG, octahedral geometric normal BA |
| `GBufferSurface` | `RGBA8_UNORM` | Metallic R, Specular G, effective perceptual roughness B, flags/255 A |
| Optional `GBufferModelData` | `RGBA8_UNORM` | ClearCoat weight R, clamped coat perceptual roughness G, zero B/A |

Production and isolated deferred lighting declare the same texture SRVs. Each reads
mip zero and layer zero, using the color aspect for GBuffer and the depth aspect
for SceneDepth. A view without ModelData binds the material SRV to the ModelData
slot. Both lighting routes obtain the native views during pass recording.

The three GBuffer attachments clear to zero; SceneColor clears to the view clear color. Bit 0 of the decoded flags is `StandardLit`;
baseline records use `1`. Low model bits `2` identify ClearCoat; authored
Specular adds bit 7, giving `130` for ClearCoat. Bit 7 identifies authored nondefault or dynamic
Specular; these DefaultLit records use `129`. Zero denotes a pixel without a deferred lighting receiver, including Unlit geometry and the cleared background.
Bits 2..6 remain zero. Without bit 7, Specular decodes as exactly 0.5,
avoiding midpoint UNorm8 bias in baseline lighting. Authored Specular has error
<=1/510 and dielectric F0 error <=0.08/510. This compatibility flag is a Durin
policy, not UE's binary layout. The metallic/specular/roughness grouping follows
UE's GBufferB semantic packing. Opaque/masked effective opacity decodes as one;
translucent opacity remains in the forward path. DefaultLit-only Specular views
retain three GBuffer attachments plus SceneColor. A view containing eligible ClearCoat
adds ModelData at MRT4 and uses the common five-output layout for every draw.
DefaultLit does not write or consume ModelData; its pixels do not promise
meaningful channels in that optional attachment. Fewer than five supported color attachments
reject deferred coat preparation with resources unavailable, without changing model.
MRT layouts participate in pipeline identity. DefaultLit precaches the five-target
mixed-view variant as optional; required ClearCoat raster variants use five targets.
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
output extent when its first deferred view is prepared. ModelData is shared
and bound only by views whose material layout requires it. The first writer
clears each attachment and subsequent writers load it. Each geometry pass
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

The optional instance-culling route follows the admission and storage contract
above. RDG declares scene reads, immutable ID uploads, compute output writes,
graphics visibility reads and indirect-argument reads explicitly. It never maps
those buffers or waits for a CPU visibility result to render. A failed graph or
submission is terminal; it cannot trigger an unordered late redraw. Async compute
is a scheduling hint with a graphics-queue fallback.

Target publication is transactional. A partially created extent is not
published. Shader or pipeline refresh exposes no payload until the requested
generation is Ready, following the renderer resource slot contract. Device
invalidation, explicit release, and shutdown clear dependent resources before
retry. A failed isolated qualification pass increments its per-family
attempted/skipped counters and leaves the selected result authoritative. A
failed production pass returns `RendererResourcesUnavailable`; it does not
present a partial image or select another lighting owner. No
view may sample stale attachments from another view or extent.

The three GBuffer attachments cost exactly 12 bytes per pixel, or `24,883,200` bytes at
1920x1080, including authored or dynamic Specular. ClearCoat views add four
bytes/pixel (16 total, 33,177,600 bytes at 1920x1080); default-only views allocate
no ModelData. Coat channels use UNorm8 with error <=1/510 before roughness clamps
to [0.045,1]. Both models retain the same two octahedral normals. Scene Color/depth and final SDR output are accounted separately.
Allocation and retention follow [frame resource lifetimes](RendererFramePreparation.md#resource-lifetime-classes);
feature byte costs do not define independent cache quotas.

Directional contact visibility is an optional downstream consumer of material
flags, geometric normal, and D32. It accepts only DefaultLit and ClearCoat records and owns
its separate on-demand single-channel output; it does not change GBuffer
packing or keep the GBuffer debug target resident in ordinary production.

## Diagnostics and Qualification

`FSceneViewCounters` reports attempted, successful, and skipped GBuffer draws
separately for StaticMesh and SplineMesh, plus active
attachment and retained bytes. Development captures can read the three records
and the RGBA16F SceneColor seed directly. Emissive/MaterialInputs debug captures the seed before
lighting in an on-demand graph output; ordinary frames allocate no Emissive
texture or debug output. ModelData visualization reads the optional per-view model-data attachment. Sampled D32 is inspected through the depth and
reconstruction debug routes because generic depth-image copies are not an RHI
contract.

Per-view GPU-culling diagnostics report policy-disabled, unsupported,
below-floor, incompatible, capacity, preparation and dispatch-admission outcomes,
candidate/group/command/transient-byte counts, separately observed scene and
standalone scene capacity, actual indirect and remaining
local-domain direct draws. Submission counters advance when the draw command
succeeds. Grouped members still count toward logical GBuffer successes.
Compiled logical queue roles and physical graphics/compute queue
counts are separate. A scoped subscription to the GPU culling timing channel
samples the compute interval across frames independently of graph capture.

Setting `FSceneViewFamily::bCaptureGraph` requests an asynchronous visibility
query for the primary view when the GBuffer uses GPU instance culling. Read it
through `Result.InstanceCulling.PollVisibility`. A rooted RDG copy pass declares the indirect argument byte range
and enqueues a buffer readback. Its explicit prerequisite orders the observation
after the GBuffer draw. A skipped culling dispatch or incomplete draw batch cancels the query.
The graph adds the readback only when requested. Rendering never waits
for, or consumes, the result. Queries distinguish Pending, Ready, Failed and
Canceled, validate immutable argument fields and per-group capacity, then cache
visible/culled counts for repeated readers. Pending or failed observation never
reports a fabricated zero. A real zero-visible result is Ready with visible=0.

`MetalSceneQualificationTests.GPUCullingPreservesAttachmentsCountsAndFallback`
executes the headless scene fixture on Metal and Vulkan with inline/threaded
replay. It compares final color, the three GBuffer attachments, SceneColor seed and sampled D32
bits against direct rendering, including zero/partial/full visibility, two
groups, boundary bounds, large origins, resize, pool reuse and failure recovery.
Qualification reads depth through a compute-to-buffer byte copy because generic
depth transfers remain outside the RHI contract.

Debug modes expose material, shading normal, geometric normal, surface,
emissive, flags, depth, reconstructed view position, reconstruction error, and
the combined material inputs. ModelData displays ClearCoat weight in red and
roughness in green. The deferred material-input view is compared against
the unlit forward fixture within
`2/255` display-channel error.

`GBufferQualificationTests` owns image, memory, and production timing gates;
[Deferred Directional Lighting](../Features/DeferredDirectionalLighting.md#memory-and-qualification)
lists the current production budgets. Main, auxiliary, preview, thumbnail,
Present, offscreen, resize, alternating-extent, reload, device-invalidation,
and shutdown coverage must remain qualified as consumers are added.

Hybrid production qualification measures 120 frames after 30 warm-up frames.
The fixture routes its opaque and masked geometry through GBuffer. Sorted translucency is timed
separately. The total for each frame is shadow + GBuffer + Scene + post-process.
Hard p95
budgets belong to this synchronized production route. Isolated GTAO and contact
route sweeps publish absolute timing characterization and retain their explicit
relative checks; independently scheduled validation batches do not gate
cross-batch absolute timing or p95 values.

Performance evidence requires an exclusive quiet GPU lane. The `durin-gpu`
resource lock serializes targets inside one CTest scheduler, but it does not
coordinate independent DevTool/CTest processes, other worktrees, applications,
or GPU-accelerated desktop tools. Results collected while those competitors are
active are diagnostic only and must not rebaseline a gate. The production route
also requires p95 to remain within 125% of its median; violation reports an
unstable qualification environment and requires a quiet rerun. Stable sustained
external load cannot be distinguished from a renderer regression by timestamps
alone, so this statistical guard does not replace exclusive execution.

## Deferred Input Contract

[Deferred lighting](../Features/DeferredDirectionalLighting.md) consumes valid standard-Lit
records, D32, immutable view parameters, and shared lighting/shadow resources.
It owns lighting composition and parity while this document owns packing,
decode, and reconstruction. Missing or incomplete required production inputs
fail the view; cleared or stale data must never be silently shaded as geometry.
Packing changes require an explicit contract and qualification rebaseline.

## Related Code

- `Engine/Source/Runtime/Renderer/Public/GBufferContract.h`
- `Engine/Source/Runtime/Renderer/Private/Renderers/GBufferRenderer.cpp`
- `Engine/Source/Runtime/Renderer/Private/Renderers/GBufferRendering.cpp`
- `Engine/Shaders/Slang/InstanceCulling.slang`
- `Engine/Source/Runtime/Renderer/Private/Renderers/GBufferDebugRenderer.cpp`
- `Engine/Shaders/Slang/Material/SurfaceMaterial.slang`
- `Engine/Shaders/Slang/Material/GBufferDecode.slang`
- `Engine/Shaders/Slang/GBufferDebug.slang`

## Related Documentation

- [Forward Lighting](../Features/ForwardLighting.md)
- [HDR Scene Color and Display Mapping](HDRSceneColorAndDisplayMapping.md)
- [Viewport Rendering](ViewportRendering.md)
- [Hybrid Deferred Rendering Roadmap](../../../Roadmaps/Archive/2026-08/HybridDeferredRendering.md)

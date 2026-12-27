# Sky Lighting

Summary: Scene-owned Sky Lights consume ordinary HDR cubes or capture visible sky mesh sections and generate transient diffuse/specular lighting on the GPU.

Modules: Engine, Renderer, RenderCore, VulkanRHI, MetalRHI, TextureCompressor, DurinEd, Launch

Last reviewed: 2026-12-27

## Authoring and source selection

Add a Sky Light actor independently of the static mesh actors that draw the sky.
Specified Cube accepts a linear RGBA32F ordinary TextureCube, at most 512 pixels
per face. Import a panorama with HDR output using the normal cube importer;
reimport, retained source, ordinary mips, and Cook follow [Cube Textures](../../Assets/Families/CubeTextures.md).
Captured Sky renders six 90-degree views from the Sky Light's world location.
Visible mesh sections with an Is Sky material contribute HDR emissive color.
Uncovered directions clear to black. The capture uses the mesh transforms, UVs,
material instances and one shared material evaluation time for all faces.
Directional lights supply direct sunlight.

Each Scene selects eligible components by descending Priority, ascending
persistent GUID, then object path. Priority is bounded to -1000..1000.
Missing inputs contribute black. Intensity is bounded to 0..16 and applied
while sampling. Specified Cube sampling uses inverse component rotation;
Captured Sky uses world-aligned cube directions. Moving the Sky Light moves the capture origin.

Automatic Refresh defaults to one second, bounded to 0.25..60 seconds. Animated
and parameter-driven materials are sampled at the configured interval. Recapture requests a
refresh even with automatic updates disabled. Details exposes eligibility,
generation age, GPU update time, and pending/failure state. Editing intensity
or specified-cube rotation does not require filtering again.

## Radiance and filter conventions

To author a procedural sky, assign `/Engine/Materials/DefaultProceduralSky` or an
instance to a sphere enclosing the camera and the Sky Light. The material
exposes Zenith, Horizon, Ground, Halo, Tint, Up, ToSun, HorizonExponent,
HaloExponent and ExposureEV. The same mesh and material generate the visible
background and captured environment. For a textured sky use DefaultCubeSky.

Capture uses a 128-face RGBA16F cube with eight ordinary mips. Each lower mip integrates
four solid-angle-weighted texels from the preceding level.

A single 8x8 compute group projects 32x32 solid-angle-weighted samples per
face into three spherical harmonic bands (SH9). The projection folds in the
cosine kernel. The resulting 112-byte GPU buffer contains seven float4 rows.
Three RGB channel rows multiply (x, y, z, 1), three multiply (xy, yz, z², zx),
and the last RGB vector multiplies x²-y² for a unit normal (x, y, z).
Consumers clamp negative ringing to zero and divide irradiance by pi.
Constant radiance C yields pi*C before that division. Sharp features lose
detail in diffuse lighting. The visible sky and specular reflections retain
their cube data.

Specular is a 128-face RGBA16F cube
with eight mips and 128 GGX samples, alpha=roughness squared, source LOD from
sample solid angle and roughness equal to the level divided by the final
mip index. Mip zero copies radiance. These are
lighting mips, distinct from ordinary TextureCube mips.

Each cube filter dispatch declares one sampled RDG cube SRV and one writable
2D UAV selecting a single face and mip. Captured radiance mip zero reads the
capture cube. Each lower radiance mip reads all six faces of the preceding
level. SH projection and specular filtering use the radiance mip chain
for a capture or the authored mip chain for a specified cube.

The renderer owns a linear clamp sampler and a 128-square RGBA16F split-sum
BRDF LUT. The first consumer dispatches the 1024-sample `IntegrateBrdf` kernel
on the graphics queue before its draws. No scene or source cube is required.
Later views reuse the texture by integration shader identity. Its allocation
is independent of the per-scene image budget. Shader replacement retires
the old table behind submitted views. Renderer invalidation also retires
the sampler. Scene removal leaves both available to other scenes.

Forward, deferred, clear coat and water use the same rotation, prefiltered
radiance lookup and split-sum functions. The view derives the maximum mip
index from the published cube. The lookup uses roughness times that index.
Water scattering and [deferred sphere reflections](DeferredDirectionalLighting.md#specified-sphere-reflections)
consume the BRDF even without sky radiance. Views without
any BRDF consumer bind the default black 2D texture. A required lookup that
cannot be prepared reports renderer resources unavailable.

## Lifetime and recovery

Sky Light registration queues an early capture. Completing level registration
requests a final capture after actor registration and construction scripts; requests
not yet submitted coalesce. This boundary guarantees object registration, not
render-resource readiness. Specified-cube captures still wait for an eligible HDR
texture. A captured scene with no sky geometry produces black radiance.
Shader/PSO preparation can advance while those inputs are pending.

World Tick coalesces subsequent requests even without a viewport. Pending scenes
remain queued across frames until dependencies and GPU work complete, independently
of World Tick or viewport submission. Launch drains them after RHI frame begin,
before viewport submission, so dynamic upload allocation always has a live frame
producer. Immutable native snapshots
retain counted texture references and diagnostic mailboxes, never components
or managed asset pointers. Ownership/source epochs are distinct from animated
capture generations. An admitted job is allowed to complete while animation
coalesces into the latest pending state; animation cannot starve publication.

Each Scene admits at most one GPU job. The job owns its input, candidate
SH buffer, prefiltered and radiance textures and completion point. `Published`
is an immutable, successfully completed result; submitting a candidate never
replaces it. The render thread polls completion without waiting. Success publishes
the complete output set and updates diagnostics; failure or cancellation leaves
the previous result intact, reports Failed and releases the scheduling slot.
Requests continue coalescing in the current scene snapshots. Animated content
changes do not invalidate a running job from the same source authority.

A weak generation inventory counts images retained by jobs, published results,
retirement leases and external consumers. Admission reserves a conservative
4 MiB for the fixed output envelope and waits if lighting images would exceed
16 MiB or retained sources plus lighting would exceed 64 MiB. RDG pool counters
exclude exports and are not used as this budget. Backpressure is a distinct
Details diagnostic. Each job dispatches an asynchronous GPU submission before
another scene is admitted; normal updates perform no synchronous CPU readback.
Optional GPU timing queries do not control admission or publication.

Published generations replaced or removed by an authority change enter the
renderer's retirement collection with a new ordered marker covering all prior
views. Terminal failed jobs enter that same collection with their original
completion point. At runtime the collection releases each lease when its GPU completion point
becomes eligible for retirement. Renderer shutdown drains the active GPU before
releasing remaining leases, including failed submissions. The host completes
Renderer shutdown before RHI exit destroys the device.
An empty collection does not require a GPU wait. Each job and published result tracks
the content keys of both filtering and SH projection. Logical invalidation
moves old jobs and results into the same retirement queue and keeps their weak
image inventory, so resources still count against admission while retained.
`BeginFrame_RenderThread` collects that renderer-owned queue independently of
pending scenes, new filtering jobs or viewport submission. Scene removal also
transfers its outstanding jobs/results to this queue.
Forward and deferred preparation capture one counted scene generation per view.
Shader/PSO preparation preserves Pending versus Failed outcomes.
Pending dependencies and image-budget backpressure are checked each frame without
consuming a capture interval. Only submitted captures throttle automatic sky
updates. First, final and explicit recapture requests bypass that automatic-update
interval. Shader/content preparation failures retain bounded refresh backoff;
native creation failures and OOM terminate through RHI rather than retrying.
Canceled or invalidated capture work retains its separate scheduling policy;
changing the owner, source epoch, provider or explicit request bypasses stale failure
backoff. Each automatic refresh captures all six faces together at the configured interval.

World-driven scenes admit once at frame start; later views in that frame reuse
the published result. View-only preview scenes can admit through their render
path. An authority change immediately removes the old published set from
selection. Scene removal releases scene ownership; submitted work retains native
resources through execution. Renderer invalidation detaches registered scene jobs/results into retirement
and clears the logical shared cache. See [Renderer Resource Recovery](../Pipeline/RendererResourceRecovery.md).

The supported path requires linear filtering of RGBA32F/RGBA16F,
RGBA16F storage images, 8x8 compute groups, and 512-face cubes. Vulkan and
Metal expose this through `bSupportsSkyLighting`; Metal additionally probes
`supports32BitFloatFiltering` on the admitted device. GPU timestamps are not
required for filtering, publication, refresh, or retirement. GPU update timing
is opt-in through the transient Diagnostics `bMeasureGPUTime` property or
`SetGPUTimeMeasurementEnabled`, and also requires global
[diagnostic sampling](../RHI/RHIDiagnosticsAndConformance.md#gpu-timing).
The option defaults off and affects subsequent updates without requesting a
recapture. An unmeasured update stores `-1` in `UpdateMilliseconds` and displays
`unavailable`; it clears any previous measurement. Completed-update counts use
actual GPU completion regardless of sampling. An unsupported device
contributes neutral black with a diagnostic.

## Studio content

`/Engine/Renderer/DefaultStudioCube.DefaultStudioCube` is an ordinary HDR cube.
Checked-in levels, asset previews, and thumbnails use normal Sky Light component
references. Newly created levels are empty; add a Sky Light explicitly when needed.
Renderer startup does not load a fixed
environment asset. `StudioCubeGenerate <Engine/Content>` reproducibly builds
the retained analytic panorama and ordinary cube using TextureCompressor. The sole
argument selects the output content root; generation writes the Studio cube
package there. Assign it through the normal Sky Light authoring workflow.
The one-time level migration command has been removed after content migration
completed. No legacy environment asset loader or bake program remains.

## Qualification

`DevTool test MetalSkyLightingTests --report` validates
scene-owned captured and specified HDR sources on Metal and Vulkan in inline
and threaded execution, including all six faces and eight filtering mips,
nonuniform cube orientation, manual refresh, and retirement. It checks SH9
against constant radiance and an analytic oblique halo across eleven normals.
It also compares
the displayed center pixel of the procedural and cubemap sky materials
against their expected display-mapped radiance. Both backends
report GPU timing diagnostics when timestamp sampling is available.

`DevTool test SkyBoxVulkanIntegrationTests` exercises real GPU
capture/filter readback alongside HDR cube face/mip and display sampling. This fixture
selects Vulkan explicitly. Use `DURIN_TEST_KEEP_WORK=1` to retain its SkyParity
buffers and run MetalSkyLightingTests for native Metal coverage.
The former Launch runtime smoke and its per-frame timing hooks have been removed.

Cooked Game establishes the cooked asset domain before asset loading and maps
normal virtual content roots to read-only directories beneath the executable's
Cook root. It loads shader libraries and material bytecode without ShaderBuild,
TextureCompressor, or importer modules. Material compiler identity is retained as
provenance; cooked compatibility checks versions, target, stage/layout contracts,
and byte hashes. Explicit Cook roots must include runtime-selected defaults
and native gameplay assets in addition to the level's serialized dependencies.

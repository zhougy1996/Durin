# Material Scene Inputs

Summary: Define logical material scene reads, viewport/depth conversion and Renderer-owned RDG resource lifetimes.

Modules: Engine, Renderer, RenderCore

Last reviewed: 2026-12-30

## Authoring and Compilation

`DMaterialExpressionSceneTexture` follows UE's scene-input boundary: a logical
`SceneTextureId`, optional Float2 `Coordinates`, and `bFiltered`. Coordinates
are viewport UV; an absent connection/default uses ScreenPosition. Input0
supports Point and Linear, with Linear as the expression default. SceneDepth
requires Point; a filtered depth declaration rejects before shader compilation.
SceneTexture returns RGBA for Input0, raw depth for DeviceDepth (legacy ID 1)
and replicated positive forward depth in world units for SceneDepth.
`DMaterialExpressionSceneDepth` returns Float3 `(device depth, positive view
depth, validity)`, using the shared analytic projection reconstruction helper.

`ValidateMaterialConfiguration` owns shared domain/model/blend admission.
Scene reads are Pixel-only and execute only in opaque Unlit PostProcess
evaluation. Domain legality is checked after static selection and inactive
property removal. Functions inherit the executing caller's legality. Retained
inactive authoring data does not create a scene binding. Mesh UVs, primitive
data, vertex interpolation and object/tangent transforms cannot supply a
PostProcess execution context.

The minimal PostProcess compilation contract requests only
`PostProcessMaterial / PostProcessMaterialMain`. It has no Vertex Factory,
lighting or mesh shader request. Emissive Color supplies RGB, clamped to
finite values in [0, 65504]. Output Alpha enables the Opacity pin and
writes its saturated value. Otherwise the pass inherits Input0 alpha.
The pass applies no exposure or display transfer of its own.

New effects default to After Tonemapping, signed priority zero and inherited
alpha. Loading an output-version 7 effect selects Before Bloom. Version 8
preserves the authored location. Location and priority affect scheduling
only. Output Alpha changes shader identity and the required attributes.
The [cooked shader map](MaterialShaderStages.md) stores that choice.

Before Bloom chains run on HDR color. The first sorted Replacing Tonemapper
entry receives combined bloom in Input2 (black when disabled). After
Tonemapping chains run after FXAA with fixed pre-transform and post-transform
snapshots in Input2 and Input3. Input0 advances on success. Ascending priority
preserves submission order for ties. An unavailable replacement falls back to
stock display mapping.

Each entry owns sorted, unique `(InputId, Filter)` requirements. All selected
reads are required. Inherited alpha needs Input0/Linear. Explicit opacity
retains an Input0 texel load for pixels outside the active rectangle.
These values are separate from authored texture parameter
IDs and compact material texture indices. The generated stage source reflects the read payload. The accepted shader map records the material domain, typed entries
and their scene-input requirements in its compilation output. RDG supplies the
actual scene resources at draw time.

## Viewport and Depth Conversion

Renderer's `FScreenPassTexture` couples a graph-local texture handle with
`ViewMin` and `ViewSize`, the active integer rectangle. The texture description
comes from `FRDGBuilder::GetTextureDesc`, an owned snapshot that rejects foreign
handles. Zero/negative extents, out-of-bounds rectangles, multisampling,
non-2D resources and incompatible formats reject during planning.

For viewport UV `v`, the input texel coordinate is `ViewMin + v * ViewSize`.
Clamp centers to `[ViewMin + 0.5, ViewMin + ViewSize - 0.5]`, then divide by the
texture extent. Point and Linear have separate shader helpers, so reflection
does not retain an unrequested sampler through a runtime filtering branch.
Reads mathematically at a texel center use an exact load; other Linear reads
retain bilinear filtering. This preserves neutral effects exactly.
Backend orientation is already supplied by fullscreen/projection conventions;
the scene-input adapter adds no second Y flip.

Depth reconstruction uses the actual point-sampled texel center in the depth
viewport, rather than an unclamped/interpolated ray. Projection rows support
reversed-Z, including oblique projections. The clear value is zero. Clear depth within `1e-7`, nonfinite depth or failed reconstruction
produces view depth 0 and validity 0. Positive view depth is the magnitude of
the reconstructed position along the camera forward axis (X in Durin).
Perspective views use the clip W row and orthographic views use the normal
to the two screen axes. Projection rows must be finite and nonsingular.

## RDG Inputs and Binding

`TryFillMaterialSceneTextureParameters` reads the selected layout's scene mask
and checks the current view. On success it fills `FMaterialSceneTexturePassParameters`
with the Input0 read, any required depth read and the scene texture uniform.
Input0 is the composed RGBA16F scene color. Depth comes from
completed geometry and excludes depthless translucency. Both reads use the base
mip, one layer and the corresponding color or depth aspect.

In hybrid deferred views, a base scene failure known during graph setup omits
the material pass, its output texture and downstream Bloom. Sorted translucency records available draws. Forward and water passes that can
fail during recording gate only the affected view’s downstream output.

Registration associates scene roles with RDG member offsets. Map construction
selects the live roles and locations once. Before declaring an output, the
renderer checks required graph inputs and prepares the scene uniform and samplers.
Recording reads current views at the resolved offsets. No graph object or
frame resource enters the shader map. Rejection
returns the original screen texture, including its view rectangle. Cropping,
split views and a subsequent Bloom pass all accept that input directly.

An admitted material samples Input0 and writes a separate full-extent RGBA16F
target. The raster pass clears the target to the view background and draws into
the constrained rectangle. Display mapping owns the HDR-to-output conversion.
The shared pass also accepts an explicit output or an intermediate format.
An override must not alias an input read by the pass.

During recording, the material binds the declared Input0 and optional depth
SRVs through `GetRHI()`. Native view creation follows the
[required-success RHI contract](../RHI/RHICommandExecution.md#required-success-resource-creation).
The output selected during graph construction remains fixed.

The compiler assigns locations for scene uniforms, textures and samplers.
Provider roles distinguish them from MaterialView and material or collection
resources regardless of descriptor set or binding number.

See [Render Graph](../Pipeline/RenderGraph.md) for pass resource access and backing
retirement, and [Material System](MaterialSystem.md) for material publication.

## Volume and camera composition

Each submission starts with view defaults. Apply [world volumes](../../World/LevelSystem.md#post-process-volumes)
in world order, then camera settings, then explicit view nodes. Camera
weight zero leaves world contributions intact. Exposure EV interpolates
sequentially only where its override is enabled. Each material's weight
is the product of the effective source weight and the clamped entry weight.
Skip zero contributions. The renderer still schedules the resulting nodes
by material location and priority independently of volume priority.

During world and camera overrides, `OverrideBlendableSettings` matches
each contribution as it arrives by base material, location, priority
and compatible program. Both contributions require published post-process
maps with the same valid ShaderMap ID. Different IDs stay separate even
when shader code and GPU layout match because the numeric loads can differ.
Keep the first position and its static choices.
Each override immediately updates a reusable dynamic instance. Initialize
it from the first source, interpolating from base defaults for a partial
weight. For later matches [interpolate](MaterialSystem.md) from the current
resolved inputs toward the incoming instance. Each step commits independently.
The destination's [Preshader](MaterialSystem.md#preshader-evaluation) evaluates
the resulting inputs on demand. For a product of amount and tint, fading
both from zero to one at weight 0.5 yields 0.25. Interpolating already
computed outputs would give 0.5 and lose the nonlinear response.
A repeated bare base adds no pass within a group. With Is Blendable
disabled, each instance draws independently and still interpolates from
base defaults at partial weight. Incompatible or unavailable programs
stay separate. If instance creation, parameter updates or proxy lookup
fail, keep any previously accumulated result and submit the failing
source independently if its proxy is available.
Explicit inspection draws and stateless preview paths stay independent.

The [Renderer view state](../Scene/PersistentViewState.md#public-boundary-and-ownership)
owns both render history and the game-thread pool of transient dynamic
instances. Only game-thread view construction resets and uses the pool.
Synchronous render-thread fixtures borrow history without running material
composition. Retirement clears the pool before queued deletion. Previously
sealed draws use their resolved render proxies.
`OnStartPostProcessing` resets the usage counter. `GetReusableMID`
replaces a slot when the parent or accepted program changes. Reuse
clears overrides, then copies a dynamic source's local parameters onto
a sibling with the same non-dynamic parent. Unused slots survive gaps
between frames. `ClearMIDPool`, a world change or destruction releases
them. No cache enters a package, transaction or render-thread history.

Material output version 9 enables Is Blendable on new graphs. Loading
v7 or v8 PostProcess graphs disables it to preserve separate draws.
Version 7 also restores the before-bloom location. Recook migrated
assets. Changing blendability alone does not require another shader
permutation. See the [authoring guide](../../../Editor/Guides/PostProcessVolumes.md).

## Per-view Slot and Preview

The camera owns weighted blendables. The material editor retains its preview
asset and selects a pinned feature level and quality. Both use
`FSceneView::OverridePostProcessSettings` and
`DMaterialInterface::OverrideBlendableSettings`. The viewport tracks
compile demand for persistent entries without owning a separate material.
A reusable `FPostProcessMaterialNode` pairs a weak object identity with
a process-local ID for the proxy and an optional pinned level and quality.
Named reconstruction preserves the object key but receives a new proxy ID
even if storage is reused. The game thread verifies the ID before selecting
a configuration binding. A missing entry contributes no
pass and cannot change a replacement's compile demand.

Adding a view to a scene family sets its feature level before material
selection. A pinned scene supplies the view quality. Explicit material
entries keep their own configuration. `BeginRenderingViewFamily` resolves
the final settings after view extensions
and world updates. Each submission rebuilds its ordered list of borrowed
bindings, locations and priorities. The queued family runs before any later
owner retirement command. Direct render-thread callers with material effects
must call `FSceneView::ResolvePostProcessMaterials_GameThread` on each
view immediately before enqueueing work and repeat it for every submission.
An unresolved view supplies no material passes. Never reuse a resolved list
after its command. Renderer reads only the resolved list and
queries the requested binding without surface fallback, accepts only the current PostProcess entry ABI,
and captures material uniforms, textures, samplers and the resolved
[collection buffers](MaterialSystem.md#world-scoped-parameter-collections).
The snapshot has no primitive, Vertex Factory, lighting or environment binding.

`Scene.PostProcessMaterial` depends on completed HDR composition. The stock
display path performs exposure, tone mapping and optional FXAA once. Shadow,
contact and cloud diagnostics bypass the effect. Buffer Visualization
keeps the ordinary material chain available for the production image.

An admitted slot adds one full-resolution target (8 bytes/pixel).
The pass selects the material fragment shader through `FMaterialShaderMap::TryGetShaders`
with no vertex factory. It pairs that shader with the global full-screen vertex
shader and uses the RHI pipeline cache.
Pending compilation uses an intact accepted generation when available.
A missing or terminally failed accepted program bypasses the effect with a
diagnostic. Compiler diagnostics remain attached to the material.

The material editor previews PostProcess over its normal studio input mesh with
the default surface material. Surface previews continue to assign the selected
material to the mesh. Domain changes on the same object, quality selection and
feature-level changes rebind the appropriate slot. Compilation failure therefore
leaves a visible studio input, with existing editor diagnostics.

## Independent inspection materials

The Engine ships fifteen PostProcess graphs in `Engine/Content/BufferVisualization/`.
Resolve each package by its leaf object name. Ordinary views do not schedule
these materials. On the game thread, initialize `GetBufferVisualizationData()`
before enumeration or selection. It reads the effective project configuration
with defaults in [Project.yaml](../../../../Engine/Configs/Project.yaml).
Project and plugin layers can add entries or override individual fields.

Authored runtimes enable debug views by default. Cooked runtimes disable
them by default. Set `r.ForceDebugViewModes` to 1 to enable or 2 to disable.
The following project settings also opt into [directory packaging](../../Assets/Build/Cooking.md)
for cooked inspection. Use them only for builds that should ship these
assets. Registration and display gates have no effect on Cook roots.

```yaml
r.ForceDebugViewModes: 1
AssetManager:
  DirectoriesToAlwaysCook: [/Engine/BufferVisualization, /Game/Debug]
Engine.BufferVisualizationMaterials:
  SurfaceMix: {Material: /Game/Debug/M_Mix.M_Mix, Name: Surface Mix}
r.BufferVisualizationOverviewTargets: "SurfaceMix,,M_Mix"
```

Use point sampling for decoded Roughness and Specular scene textures.
Select Before Bloom or After Tonemapping on the material. The project
slot list replaces the Engine list when supplied.

Each ordered `Engine.BufferVisualizationMaterials` entry supplies a material
object path and a display name. `Display` accepts a Boolean or the name of
a Boolean setting in the effective configuration. Missing gates default to enabled.
The first valid key or object alias wins. Both names identify one record.
The catalog owns strong references. Package replacement updates those
references on commit, leaving submitted views to finish with their captured
proxies. After a configuration edit, call `GetBufferVisualizationData().Reload()`
on the game thread. All layers publish together. An invalid document keeps
the previous catalog, while a missing material only skips its own entry.
Reacquire record pointers after reload. Shutdown releases the catalog.

Optional `InspectionTarget` selects another registered output for pixel
inspection, such as unclamped world depth. The sampled record supplies
`Units` for RGB readouts and `DecodeNormal` for mapping encoded XYZ to
signed components. With no metadata the inspector displays raw RGBA.
These hints have no effect on file or pipe output.

Use `SetVisualizationTarget(Settings, Target)` for the
`r.BufferVisualizationTarget` input. Unknown names preserve the previous
selection. Empty, None and Overview select the ordered slots from
`r.BufferVisualizationOverviewTargets`. The catalog caches the CSV until
it changes and preserves gaps within the first 16 entries. An empty list
leaves the scene visible. Set `bVisualizeBuffer` to false to restore normal
rendering.

Engine resolves each submitted view into unique materials and their
destination slots. Renderer evaluates each material once per view for
single display, Overview and explicit capture together. A duplicate
slot shares the same result and readback. LevelEditor owns selection,
label placement, hit testing and status in the
[viewport guide](../../../Editor/Guides/BufferVisualization.md).

The input boundary determines which effects the result contains.

| Target | Source | Display |
| --- | --- | --- |
| SceneColor | Input0 before the ordinary before-bloom chain | Apply manual exposure and display mapping |
| PreTonemapHDRColor | Fixed Input2 before tone mapping | Apply manual exposure and display mapping |
| PostTonemapHDRColor | Fixed Input3 after tone mapping and before FXAA | Already display-linear |
| FinalImage | Input0 after production effects including enabled FXAA and the after-tonemapping chain | Already display-linear, before visualization and editor overlays |

Set `UseFinalImage: true` only on an after-tonemapping visualization
material. Renderer reuses the completed production material output. When
the ordinary final draw fuses display mapping and FXAA, it writes an
RGBA32F intermediate shared by presentation and the requested material.
This preserves precision before display encoding. The catalog suppresses
`ApplyAutoExposure` for this stage. For other stages the flag selects the
view's manual EV scale. Data channels bypass the HDR transform. Single
display, tiles and PNG normalize the selected range before conversion.
Floating-point output ignores the display range.

Every Overview evaluation reads the same inputs as its isolated
view. The first reduction applies manual exposure and display mapping to
HDR samples before filtering. The second reduction produces a quarter-size
RGBA16F texture shared by repeated slots. Each step rounds dimensions up
and clamps samples to the source rect. The compositor loads the normal
display output after `Scene.PostProcess`, so holes and failed slots retain
the underlying scene. Missing attachments produce magenta. A final texture
capture observes the grid and borders after `Scene.VisualizeBuffer`. Labels
and hover selection belong to the viewport UI. Display adds no readback.

`ResolvePostProcessMaterials_GameThread` seals each view after extension edits.
A submission borrows the selected proxies under the ordinary material queue
ordering rules. The submitted copy suppresses cloud and shadow diagnostics
only for the view with an explicit selection.
The renderer evaluates the selected material before the ordinary chain
at its authored location and chooses the display input after both chains.
Pre-display extensions retain production inputs. Data outputs bypass FXAA,
bloom and tone mapping. `ApplyAutoExposure` opts into Durin's manual EV and
display mapping. `EnableOnMobile` is catalog metadata.

A view may attach a one-shot `std::shared_ptr<FBufferVisualizationCapture>` to
`Settings.BufferCapture` before submission. Supply ordered catalog names in
`FBufferCaptureRequest::Targets`. The submitted view holds distinct canonical materials, ordered Overview
names with gaps, and ordered output names. Output-only requests leave the
active selection and Overview layout unchanged.
Each request belongs to one view. Supply a new request to capture another
frame. A pixel coordinate is relative to the fitted view and selects one
source texel before downsampling. Omit it for a full image.

Choose Pipe for top-down RGBA32F in memory, LinearPFM for RGB float32 files
or PNG for sRGB display output. Floating-point capture requests a 32-bit
material target. It preserves the authored material result, including any
normal encoding or depth normalization in the material. GTAO uses its native
input precision. PNG uses the same range, manual exposure and display
mapping as the preview. Neither format includes Overview borders or labels.

Observe `GetState()` until Complete, Failed or Canceled. Normal RHI frame
processing advances transfers independently of the observer. An offscreen
host that stops submitting frames must keep pumping RHI readbacks. `GetResult()` reports the frame and family
view index, dimensions and ordered images or an error. Filenames include
frame, view, request position and sanitized name. Exclusive creation with a
numeric suffix preserves previous captures. Cancel stops further delivery
and file writes after any write already in progress.

A request accepts up to 64 ordered slots. Each unique material output
feeds one `AddReadbackTexturePass` before tile reduction. Pixel inspection
copies only the requested texel. PNG uses a separate display conversion.
Repeated names share GPU work and encoding. File outputs can complete in
any order. Results retain request order. The task scheduler handles encoding
when available. Ordinary display queues no readback.

| Package | Linear RGB before display conversion |
| --- | --- |
| `/Engine/BufferVisualization/M_PP_BaseColor` | Decoded BaseColor |
| `/Engine/BufferVisualization/M_PP_WorldNormal` | WorldNormal × 0.5 + 0.5 |
| `/Engine/BufferVisualization/M_PP_Roughness` | Effective perceptual Roughness |
| `/Engine/BufferVisualization/M_PP_Metallic` | Metallic |
| `/Engine/BufferVisualization/M_PP_SceneDepth` | saturate(SceneDepth / InspectionRange) |
| `/Engine/BufferVisualization/M_PP_MaterialAO` | Material occlusion independent of GTAO |
| `/Engine/BufferVisualization/M_PP_AmbientOcclusion` | Resolved screen-space visibility, white when disabled on the deferred route |
| `/Engine/BufferVisualization/M_PP_Specular` | Decoded Specular including the exact 0.5 default |
| `/Engine/BufferVisualization/M_PP_GeometricNormal` | Geometric normal × 0.5 + 0.5 |
| `/Engine/BufferVisualization/M_PP_ShadingModel` | Masked model ID. Black for no receiver, green for Standard Lit and white for ClearCoat |
| `/Engine/BufferVisualization/M_PP_SceneDepthWorldUnits` | Positive linear forward depth, zero for invalid samples |
| `/Engine/BufferVisualization/M_PP_DeviceDepth` | Raw reversed device depth |
| `/Engine/BufferVisualization/M_PP_SceneColor` | Input0 before the pre-bloom chain |
| `/Engine/BufferVisualization/M_PP_PreTonemapHDRColor` | Fixed Input2 before tone mapping |
| `/Engine/BufferVisualization/M_PP_PostTonemapHDRColor` | Fixed Input3 after tone mapping and before FXAA |

Keep `InspectionRange` positive. Its default is 100 world units. The generic
SceneDepth node still returns linear forward depth in world units. Only this graph
normalizes the result. Scalar outputs replicate across RGB. All graphs preserve
input alpha. The two fixed tone-map inputs use `BL_SceneColorAfterTonemapping`.
The rest use `BL_SceneColorBeforeBloom`. The display target clamps world-unit
values above one. Use the independent float result for numeric inspection.

Resolve the view's shader map and material binding before submission. On the
render thread, prepare each binding with `PostProcess::PrepareMaterial` and
call `AddPostProcessMaterialPass` once per output. Supply the same scene
color, packed GBuffer, depth, projection and view rectangle every time.
Leave the override output unset. Keep the independent RGBA16F results
alive through their consumer.
Feeding a result back as SceneColor would turn these draws into a chain
and change what later graphs inspect.

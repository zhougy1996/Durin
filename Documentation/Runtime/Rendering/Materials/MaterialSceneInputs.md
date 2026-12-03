# Material Scene Inputs

Summary: Define logical material scene reads, viewport/depth conversion and Renderer-owned RDG resource lifetimes.

Modules: Engine, Renderer, RenderCore

Last reviewed: 2026-12-03

## Authoring and Compilation

`DMaterialExpressionSceneTexture` follows UE's scene-input boundary: a logical
`SceneTextureId`, optional Float2 `Coordinates`, and `bFiltered`. Coordinates
are viewport UV; an absent connection/default uses ScreenPosition. Input0
supports Point and Linear, with Linear as the expression default. SceneDepth
requires Point; a filtered depth declaration rejects before shader compilation.
SceneTexture returns RGBA for Input0 and replicated device depth for SceneDepth.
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
lighting or mesh shader request. Its root is Emissive Color. Output RGB is
finite-clamped to nonnegative linear HDR through 65504; alpha comes from Input0.
The pass applies no exposure or display transfer.

Each entry owns sorted, unique `(InputId, Filter)` requirements. All selected
reads are required. Input0/Linear is also required for output alpha, including
constant effects. These values are separate from authored texture parameter
IDs and compact material texture indices. MIR/canonical identities include the
read payload. The accepted shader map records the material domain, typed entries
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
NormalZ and ReversedZ, including oblique projections. The declared clear value
is 0 or 1. Clear depth within `1e-7`, nonfinite depth or failed reconstruction
produces view depth 0 and validity 0. Positive view depth is the magnitude of
the reconstructed view Z. Projection rows must be finite and nonsingular.

## RDG Inputs and Binding

`TryFillMaterialSceneTextureParameters` validates the material's PostProcess entry
against the current view. On success it fills `FMaterialSceneTexturePassParameters`
with the Input0 read, any required depth read and the scene texture uniform.
Input0 is the composed RGBA16F scene color. Depth comes from
completed geometry and excludes depthless translucency. Both reads use the base
mip, one layer and the corresponding color or depth aspect.

After validation, `AddPostProcessMaterialPass` creates a distinct RGBA16F
target with the full extent of Input0. The raster pass clears it to the view's
background color and draws the material directly into the constrained view
rectangle. If scene bindings fail during recording, a separate fragment shader
loads Input0 at each pixel of the unconstrained view rectangle, preserving HDR
color, alpha and letterbox pixels. Both paths publish the same texture to Bloom
extraction and final display. A material rejected before graph construction
leaves Input0 as the current color.

`ResolveMaterialSceneTextureBindings` runs inside the pass callback with that
pass's resolver authority. It atomically builds counted views, samplers and an
owned uniform range from reflected scene bindings. Set 0 reserves binding 40
for scene uniforms, 41 for Input0, 42 for depth, and 43/44 for Point/Linear.
The existing MaterialView and set-1 material/collection bindings stay separate.

Invalid requirements, missing inputs or incompatible viewports cause parameter
setup to return false. A binding failure during execution also bypasses the
effect. Both paths retain Input0. An RDG allocation failure aborts graph
execution before pass callbacks run. A retry builds a new graph for the frame.

See [Render Graph](../Pipeline/RenderGraph.md) for resolver authority and backing
retirement, and [Material System](MaterialSystem.md) for material publication.

## Per-view Slot and Preview

`FViewportClient::SetPostProcessMaterial` retains the Engine material and selects
its counted render proxy. Copied `FSceneViewPostProcessSettings::Material` owns
only that proxy; RenderCore does not inspect assets or material graphs. Renderer
uses `GetMaterialNoFallback`, accepts only the current PostProcess entry ABI,
and snapshots material uniforms, textures, samplers and collection payloads.
The snapshot has no primitive, Vertex Factory, lighting or environment binding.

`Scene.PostProcessMaterial` depends on completed HDR composition. Its resolver
selects the cloud-composited input when that result is valid; otherwise it reads
the ordinary composed SceneColor. It writes one separate RGBA16F target. An
explicit result value controls the subsequent `Scene.PostProcess` input. That
pass performs exposure, tone mapping and optional FXAA once; editor assistance
follows. GBuffer, AO, isolated-light, shadow/contact and cloud diagnostic routes
bypass the material effect.

A disabled slot allocates no material output. An active slot adds at most one
full-resolution target (8 bytes/pixel), without an Input0 copy. Native pipelines
are cached in at most eight generation-aware slots. Resize replaces the optional
target; disable and device release drop its owner. Counted submission snapshots
keep in-flight resources alive. Scene bindings are rebuilt through the current
pass resolver rather than retained from another frame.

Pending compilation uses an intact accepted generation when available. A missing
or terminally failed accepted program bypasses the effect with a diagnostic;
compiler diagnostics remain attached to the material. Native pipeline/target or
binding preparation failure also bypasses. No mesh ErrorMaterial or incomplete
output is substituted. Graph-wide failures keep the ordinary renderer failure
contract.

The material editor previews PostProcess over its normal studio input mesh with
the default surface material. Surface previews continue to assign the selected
material to the mesh. Domain changes on the same object, quality selection and
feature-level changes rebind the appropriate slot. Compilation failure therefore
leaves a visible studio input, with existing editor diagnostics.

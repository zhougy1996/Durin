# UE Post Process Material Alignment Plan

Summary: Align Durin scene texture reads, post-process inputs, material chains and authored effects with UE 5.8 and deliver reusable materials for Buffer Visualization.

Last reviewed: 2026-12-22

Status: Archived
Completed: 2026-12-22

## Current Status

Stages 0 through 6 are complete for Windows Vulkan. Reference build: promoted
UE 5.8.0 (`++UE5+Release-5.8`, CL 53629095).

This plan is the prerequisite for the [Buffer Visualization Plan](BufferVisualization.md).
Stage 6 released the six materials for downstream integration. No stage here
depends on its registry, menu, tile compositor or capture tools.

### Stage 0 evidence

On `f5904f435` with the added numeric graph fixture, Win64-Debug-DurinEditor
passed MaterialCompilerTests, MaterialPackageTests, MaterialEditingPersistenceTests,
MaterialCookTests, MaterialSceneTexturesVulkanTests, PostProcessVulkanTests
and MaterialRenderingVulkanTests. See `Build/pp-baseline.log` and `Build/pp0.log`.
No timing claim. The Vulkan runs cover the 96-square material chart including
ClearCoat (model-data tolerance 0.001), 64/96-square reversed-Z identity-based
views with Z scale -1 and offset 1, EV -2/0/2 and FXAA off/on. Compare
RGBA16F before display within 0.002 and sRGB8 within one code. The depth
fixture uses offset 4x4 rects in 8/12-square textures, D32 0 or 0.25,
projection rows (0.1,0,0.1,1.1) and (0,0,-1,0) for Z and W. At sample
NDC X = 0.25 expect Z = 1.1/0.325 within 0.01 and device depth within 0.002.

The Engine and Sandbox source/test search found direct consumers in Engine
only. Generic and dedicated reads share MIR, tagged by opcode. Reflected
package IO in `Archive.cpp` uses uint8, qualified enum type and width.
No separate symbolic graph reader was found. The legacy fixture saves,
reloads and compiles numeric ID 1. Preserve that byte for DeviceDepth.
Shader maps persist numeric requirements in `MaterialCookedProgram.cpp`
(map schema 5, binding schema 4). Reject prior pass contracts via the
existing stale-map tests and bump program format 34 when semantics change.
Use the package leaf creation and SavePackage path tested by graph persistence
under `/Engine/Materials/BufferVisualization/`, with explicit cook roots
through the MaterialCookTests workflow.

ViewportClient owns assets and balances active bindings. MaterialPreview
and scene submission copy proxy handles. SceneRenderPipeline evaluates them
before PostProcessPasses prepares the draw. Keep those lifetime boundaries.
PreDisplay sees HDR and the selected input before the fused display draw.
Input0 supplies alpha, bloom-off adds nothing, the rational curve runs
before sRGB storage. GTAO supplies filtered or resolved SRVs on eligible
deferred views. UE desktop snapshots bracket tone mapping before FXAA
(PostProcessing.cpp lines 1576 and 1638).

### Stage 1 evidence

Tested the Stage 1 changes on `051437e30`, Win64-Debug-DurinEditor.
MaterialSceneTexturesVulkanTests, MaterialRenderingVulkanTests,
MaterialEditingPersistenceTests and MaterialCookTests passed in `Build/pp1.log`.
MaterialCompilerTests passed in `Build/pp1-compiler.log` after updating
the canonical fixture for version 35 and the dedicated depth ID. Only that
test changed after the first run. Byte 1 remains raw DeviceDepth. Byte 2
selects linear SceneDepth. The generic Vulkan cases read 0.15 and 0.4 at
Z = 4 across the full subrect, both returning linear 4 within 0.002.
Clear depth returns zero. The dedicated Float3 result remains unchanged.

Scene IDs are admitted together with their providers. Location-dependent
slot validation belongs to Stages 3 and 4 when those slots exist.

### Stage 2 evidence

On `f2e810bbe` plus Stage 2 changes, Win64-Debug-DurinEditor passed
MaterialSceneTexturesVulkanTests, MaterialRenderingVulkanTests,
MaterialEditingPersistenceTests, MaterialCookTests and MaterialCompilerTests
(`Build/pp2-final.log`). Generic readbacks cover the nine additional channels
at two source offsets, a neighboring cleared region, missing SRVs, receiver
flags 0/1/130, opposite X normals and distinct 0.8 material / 0.6 screen AO
within 0.002. Existing family rendering covers two views in one output.
A shader-side boolean originally retained unused resources in reflection.
Emitting only referenced texture samples fixed this without weakening
reflection validation. Full and half-resolution GTAO reuse the lighting
selection. Disabled deferred AO uses its white fallback.

### Stage 3 evidence

On `272556c88` plus Stage 3 changes, Win64-Debug-DurinEditor passed
MaterialSceneTexturesVulkanTests, MaterialRenderingVulkanTests,
MaterialEditingPersistenceTests, MaterialCookTests and MaterialCompilerTests
(`Build/pp3.log`). Two independent draws and a passthrough copy read the
same 4x4 offset input. FP16 was byte exact, FP32 within 0.001. Invalid
alias, output conflict, missing shader and slot context were rejected.
Durin returns an expected result for inspection and ordinary callers.
Overrides use matching FP16 rectangles and need transfer flags for an
explicit fallback copy. Independent FP32 results use OutputFormat.
Stage 4 supplies the actual snapshots and selects slot 2 by location.

### Stage 4 evidence

On `2c0d23bd5` plus Stage 4, Win64-Debug-DurinEditor passed build all
after the Engine view move (`Build/pp4-all2.log`). MaterialSceneTexturesVulkanTests,
MaterialRenderingVulkanTests, PostProcessVulkanTests, MaterialEditorInteractionTests,
MaterialRuntimeTests, MaterialCompileLifecycleTests, MaterialShaderReloadTests,
ViewportTests, EngineViewportHeaderTests, RendererSceneContractTests and
RenderContractTests passed (`Build/pp4-moved.log`). Repeated the three Vulkan
targets with additional readbacks (`Build/pp4-extra.log`). The Stage 0 chart
retains its limits. At 64 square, depth then tint gives 0.25 red, reversed
tie order gives 0.5 and repeated tint gives 0.125 within 0.002. Missing
Input3 skips a middle writer or falls back to stock during replacement.
The disabled bloom sample is black. After tonemapping, Input3 restores
the fixed mapped sample within one sRGB code. Stage 4 used counted proxies.
The ownership plan now resolves weak view settings into ordered borrows at
submission. Camera weights enable entries without parameter interpolation.

The viewport cleanup passed Win64-Debug-DurinEditor build all and nine
targets (MaterialRenderingVulkanTests, MaterialEditorInteractionTests,
MaterialRuntimeTests, MaterialCompileLifecycleTests, MaterialShaderReloadTests,
ViewportTests, EngineViewportHeaderTests, RendererSceneContractTests and
RenderContractTests). See `Build/pp4-refactor.log` and `Build/pp4-clean.log`.

### Stage 5 evidence

Starting at `a8d28f4e6`, Win64-Debug-DurinEditor passed build all
(`Build/pp5-all2.log`). MaterialCompilerTests, MaterialPackageTests,
MaterialEditingPersistenceTests, MaterialEditorInteractionTests,
MaterialRuntimeTests, MaterialCompileLifecycleTests, MaterialShaderReloadTests,
MaterialCookTests, MaterialRenderingVulkanTests, MaterialSceneTexturesVulkanTests
and PostProcessVulkanTests passed (`Build/pp5-final.log`). The version 7 test
uses a package with default properties and rewritten version metadata.
Version 8 saves the authored values. Undo, redo, duplication and migration
exercise the same configuration. Priority and location reuse a shader map.
Changing Output Alpha selects a new attribute contract and rejects a stale
payload. A Vulkan RGBA16F readback gives 0.375 within 0.002.

The fresh `Build/PostProcessReplay-Stage5` corpus includes
`/MaterialTests/PostProcess`. The repeated cook requires all cache hits.
Win64-Debug-DurinGame MaterialCookGameDrawTests loaded the cooked ES3_1
High map without authored translation or ShaderBuild, preserving replacement
location, priority -17 and explicit alpha (`Build/pp5-game-final.log`).
This covers Windows Vulkan. Other platform checks remain in Stage 6.

### Stage 6 evidence

Base `8a444da40` plus this stage. The six packages below share the prefix
`/Engine/BufferVisualization/` and live directly in
`Engine/Content/BufferVisualization/` as leaf-named .dasset files. See the
[package paths and pass contract](../../../Runtime/Rendering/Materials/MaterialSceneInputs.md#independent-inspection-materials).
The inspection fixture explicitly loads the graphs at High quality. It uses
`PostProcess::PrepareMaterial` and `AddPostProcessMaterialPass` with
`bAllowSceneColorInputAsOutput = false` on a fixed pre-bloom input set.
Production views acquire no new default material references.

Win64 Debug Vulkan passed the editor and cooked game versions of
`Inspection::Verify`. One 64×64 deferred view of two triangles produced one
GBuffer pass and six distinct RGBA16F outputs. Every pixel, including clear
background, matched decoded GBuffer channels within 0.002 and unpacked
receiver normal dot products exceeded 0.99984. The plane at view Z = 0.5
produced 0.005 within 0.00001 with `InspectionRange = 100` world units.
Alpha matched the HDR input exactly. Final display bytes matched the
uninspected view. No visualization registry or compositor participated.

- MaterialCookTests passed cold and warm explicit-root cooking in the paired
  run (`Build/pp6-pair.log`, CTest log `20261222-112325-255491-46932-ctest.log`
  under `Build/.agent-state/logs/`). The initial editor readback assertion
  was corrected and the whole rendering suite rerun. MaterialCookGameDrawTests
  replayed `Build/PostProcessReplay-Stage6` without ShaderBuild
  (`Build/pp6-game.log`).
- `Build/pp6-batch.log` passed MaterialCompilerTests, MaterialEditingPersistenceTests,
  MaterialRenderingVulkanTests, MaterialSceneTexturesVulkanTests,
  PostProcessVulkanTests, RenderContractTests, RenderShaderContractTests,
  RenderShaderCookedLibraryTests and ShaderFormatTests. GBufferQualificationTests
  static and spline rendering and memory assertions passed (`Build/pp6-gbuffer.log`).
  DurinLauncher (DurinEditor), MaterialEditor and Sandbox built
  (`Build/pp6-build.log`). Stage 6 changed only Renderer-private interfaces
  and added no platform shader code. Metal and other hosts remain unverified.

#### Diagnostic samples

The user waived exclusive GPU timing for this handoff. These samples do
not establish a performance baseline or a regression. The GTX 1060 6 GB
(driver 582.66) shared the desktop with ChatGPT. An initial empty GPU
median shift from 0.45 to 0.74 ms did not repeat in the monitored run.
See `Build/InspectionEvidenceB/inspection.csv`, `activity.csv` and `clocks.csv`.
To reproduce, set `DURIN_INSPECTION_EVIDENCE_DIR` to an output directory
and run the MaterialRenderingVulkanTests case
`FMaterialRenderingVulkanTests.InspectionGraphsReadOneDeferredViewIndependently`.

The same scene at 1920×1080 with AO, bloom and FXAA disabled used 30 warm-up
and 120 sampled frames per row. Times are median / p95 milliseconds for
render-thread recording and GPU view execution, with graph capture and
statistics enabled. No timed readbacks. Copies count RDG copy passes excluding
the empty observer that keeps the six textures live.

| Mode | CPU | GPU | Draws | Copies | Peak active bytes | Retained bytes / resources |
| --- | --- | --- | ---: | ---: | ---: | ---: |
| Empty | 4.140 / 5.019 | 0.421 / 0.423 | 4 | 1 | 58060816 | 58372112 / 19 |
| BaseColor | 6.182 / 9.352 | 0.560 / 0.563 | 5 | 1 | 58060816 | 74960912 / 20 |
| + WorldNormal and Roughness in sequence | 6.611 / 8.164 | 0.810 / 0.814 | 7 | 1 | 58060816 | 91549712 / 21 |
| Six independent | 8.929 / 17.515 | 1.168 / 1.412 | 10 | 1 | 132710400 | 157904912 / 25 |
| Empty again | 4.089 / 4.834 | 0.421 / 0.422 | 4 | 1 | 58060816 | 157904912 / 25 |

The retained pool grew by six 16588800-byte targets. Counts and bytes
were constant throughout each sample group. Returning to empty restored
the original graph peak and kept the pool at its high-water mark.

## Goal

An authored post-process material can read typed scene data, run at a named
point in the frame and consume the prior effect's output. A caller can also
evaluate the same material independently against a fixed input set. Both
paths use the same compiled program, material proxy, RDG bindings and draw.
Ship six reusable material assets and prove them with offscreen readbacks
and cooked development content before adding visualization UI.

## Reference implementation

UE paths are relative to `Engine/` in the reference build. Match desktop
semantics and public names where Durin has equivalent resources. Use Durin
types, memory ownership, shader generation and serialization throughout.

| UE source anchor | Behavior to carry over |
| --- | --- |
| `Source/Runtime/Engine/Public/MaterialSceneTextureId.h`, `ESceneTextureId` | Separate logical PPI lookup keys from physical attachments and pass input slots. |
| `Source/Runtime/Engine/Private/Materials/HLSLMaterialTranslator.cpp`, `FHLSLMaterialTranslator::SceneTextureLookup` and domain checks | Validate domain and filter, collect usage and translate viewport UVs. Reject a post-process PPI_SceneColor read with guidance to use PostProcessInput0. |
| `Shaders/Private/MaterialTemplate.ush`, `SceneTextureLookup` | Return decoded attributes. Keep signed normals, linear depth, material AO and screen-space AO distinguishable. |
| `Source/Runtime/Engine/Classes/Engine/BlendableInterface.h`, `EBlendableLocation`, `FPostProcessMaterialNode::FCompare` | Order nodes by location and ascending priority with stable ties. Frame scheduling determines the order of locations. |
| `Source/Runtime/Engine/Private/Materials/Material.cpp` and `Shaders/Private/PostProcessMaterialShaders.usf` | New assets default to after tonemapping, priority zero and BlendableOutputAlpha false. Use material opacity when explicitly writing alpha. |
| `Source/Runtime/Renderer/Public/PostProcess/PostProcessMaterialInputs.h` | Mirror input names, location-dependent slot aliases, active rectangles, output constraints and passthrough. |
| `Source/Runtime/Renderer/Private/PostProcess/PostProcessMaterial.{h,cpp}` | Mirror `GetPostProcessMaterialChain`, `AddPostProcessMaterialPass` and `AddPostProcessMaterialChain`. Only the last output writer receives the override. |
| `Source/Runtime/Renderer/Private/PostProcess/PostProcessing.cpp` | Build inputs at each location. In the desktop path, FXAA precedes the after-tonemapping chain. Replacing the tonemapper selects the first sorted material. |
| `Source/Runtime/Renderer/Private/PostProcess/PostProcessVisualizeBuffer.cpp`, `AddVisualizeBufferMaterialPass` | Evaluate each visualization independently at its location with scene-color reuse disabled. The downstream plan owns this caller. |

Exclude spatial volume blending, dynamic instance parameter interpolation,
user scene texture routing, stencil effects, path tracing and mobile parity.
Do not add DOF, SSR, a separate translucency renderer or velocity production
to make an unavailable input appear supported.

## Design and compatibility

### Material semantics

Extend [EMaterialSceneTextureId](../../../../Engine/Source/Runtime/Engine/Public/Materials/MaterialProgramTypes.h)
in place. Preserve Durin asset identities independently of UE enum ordinals.
Use one typed description per logical ID for label, valid domain, filter and
value shape. MIR, compiler validation and editor choices consume it. Renderer
maps validated usage to physical reads. Do not expose attachment names as
graph nodes or allocate a texture for each semantic.

| Material graph selection | Float4 lookup or dedicated result | Required source |
| --- | --- | --- |
| PostProcessInput0 | Previous color RGBA, point or linear | Current pass slot 0, including its active rect |
| PostProcessInput2 / 3 | Color RGBA, point or linear when available | Location-specific inputs below |
| SceneDepth | Positive linear view depth replicated, zero if invalid | Point D32 and view projection |
| DeviceDepth | Raw device depth replicated, Durin compatibility extension | Point D32 |
| Dedicated Scene Depth expression | Preserve existing Float3 device depth, positive view depth and validity | Same shared reconstruction |
| BaseColor / MaterialAO | Linear RGB with W zero / replicated material AO | GBufferMaterial and receiver validity |
| Metallic / Specular / Roughness | Replicated decoded scalar | GBufferSurface, including the default Specular flag |
| WorldNormal / GeometricNormal | Signed unit XYZ with W zero, shading / geometric | GBufferNormals and receiver validity |
| ShadingModelID | Local model ID in X, remaining channels zero | Masked GBufferSurface flags |
| AmbientOcclusion | Replicated final screen-space factor | Resolved AO for the current view |

Use point reads for depth, packed GBuffer and AO. Reuse
[GBufferDecode.slang](../../../../Engine/Shaders/Slang/Material/GBufferDecode.slang)
and the [record contract](../../../Runtime/Rendering/Pipeline/GBuffer.md#record-encoding).
Factor field helpers out of the shared decoder if a whole-record load would
force extra SRVs. A nonreceiver returns zero for material properties and
model ID. A missing attachment is a pass availability failure. Never infer
missing data from sampled black. A disabled AO feature with a defined neutral
factor returns one. An unsupported AO source is unavailable.

**Required semantic change.** Every generic `SceneTexture(SceneDepth)`
lookup must return positive linear view-space Z in world units, replicated
to RGBA. Use the same reconstructed Z as the dedicated node's Y output.
Do not normalize by far distance, apply a display curve or use radial distance.
Only `SceneTexture(DeviceDepth)` exposes raw D32 through the generic node.
Keep range normalization in the visualization graph.

The current generic ID 1 reads device depth in
[MaterialProgramGenerator.cpp](../../../../Engine/Source/Runtime/Engine/Private/Materials/MaterialProgramGenerator.cpp).
Keep that numeric payload for DeviceDepth and allocate a new ID for linear
SceneDepth. Migrate old symbolic names using the asset version when needed.
Distinguish the dedicated depth opcode before migrating generic lookups.
Keep PostProcessInput0 at zero. Reject ambiguous unversioned imports until
an explicit conversion is selected. Invalidate incompatible compiled data
and recook. Never reinterpret an old read as a different depth unit.

### Pass surface and execution

Create Renderer `PostProcessMaterialInputs.h` and private
`PostProcessMaterial.{h,cpp}` around the existing draw and preparation code.
Keep the graph implementation private until an external module needs it.
Use the following signature shapes with Durin's command and fullscreen
geometry dependencies supplied by the existing renderer context.

```cpp
enum class EPostProcessMaterialInput : uint32
{
    SceneColor = 0,
    SeparateTranslucency = 1,
    CombinedBloom = 2,
    PreTonemapHDRColor = 2,
    PostTonemapHDRColor = 3,
    Velocity = 4,
};

auto GetPostProcessMaterialChain(const FSceneView& View, EBlendableLocation Location)
    -> FPostProcessMaterialChain;
auto AddPostProcessMaterialPass(FRDGBuilder& Graph, const FSceneView& View,
    const FPostProcessMaterialInputs& Inputs, const FPreparedPostProcessMaterial& Material)
    -> FScreenPassTexture;
auto AddPostProcessMaterialChain(FRDGBuilder& Graph, const FSceneView& View,
    int32 ViewIndex, const FPostProcessMaterialInputs& Inputs,
    const FPostProcessMaterialChain& Chain,
    EPostProcessMaterialInput MaterialInput = EPostProcessMaterialInput::SceneColor)
    -> FScreenPassTexture;
```

- `FPostProcessMaterialInputs` provides `SetInput`, `GetInput`, `Validate`,
  `GetSceneColorOutput` and `ReturnUntouchedSceneColorForPostProcessing`.
  Carry [FScreenPassTexture](../../../../Engine/Source/Runtime/Renderer/Private/Renderers/ScreenPassTexture.h)
  with its rect per slot. Keep scene attachments separate from numbered
  inputs. A valid slot 0 is mandatory. Validate graph ownership, format,
  sampling, rect bounds and each declared required read before drawing.
- Slots 1 and 4 retain UE names and remain unavailable without producers.
  Resolve slot 2 from location and purpose before converting to an integer.
  Replacing tonemapper receives combined bloom. After-tonemapping inspection
  can request pre/post tone-map snapshots in slots 2/3. Never bind bloom as
  a pre-tone image. Capture slot 2 immediately before tone mapping and
  slot 3 immediately after it, before FXAA. Preserve snapshots only on demand.
  Ordinary slot 0 follows the chain while these snapshots remain fixed.
- `OverrideOutput` carries a target, active rect and load action.
  `OutputFormat` requests an intermediate format. Reject both set together.
  Check format against prepared PSO and target capabilities. Respect
  `bAllowSceneColorInputAsOutput` only when no read aliases the write.
  Durin's current [fragment entry](../../../../Engine/Shaders/Slang/Material/PostProcessPass.slang)
  reads Input0 for inherited alpha or out-of-rect pixels. Keep a distinct output.
  Preserve untouched pixels outside the output rect and avoid reading a
  write-only back buffer.
- Resolve availability before graph submission. Skip an unavailable ordinary
  node with a reason, keep the prior texture and continue. Expose status to
  independent callers so a skipped effect cannot masquerade as valid data.
  If every writer skips, return the original texture or fulfill an explicit
  output by copying the valid rect. Reject invalid output contracts before
  scheduling. Record failure once per node and view, outside draw callbacks.

### Locations, view ownership and scheduling

| UE location | First delivery |
| --- | --- |
| `BL_SceneColorBeforeBloom` | Existing HDR insertion before bloom. Default for migrated single-material submissions. |
| `BL_ReplacingTonemapper` | First sorted replacement consumes HDR and optional bloom. Bypass stock display transform, preserve FXAA ordering and fall back to stock when unavailable. |
| `BL_SceneColorAfterTonemapping` | Display-referred result after the stock or replacement transform and FXAA. Apply output encoding once. |
| `BL_SceneColorBeforeDOF`, `BL_SceneColorAfterDOF`, `BL_TranslucencyAfterDOF`, `BL_SSRInput` | Reserve names, diagnose unsupported selections and hide them from creation until distinct producers exist. |

Expose `BlendableLocation`, signed `BlendablePriority` and
`BlendableOutputAlpha`. Default new assets to `BL_SceneColorAfterTonemapping`,
priority zero and inherited alpha. Migrate legacy effects to explicit
`BL_SceneColorBeforeBloom` to preserve current behavior. A material that
opts into output alpha writes evaluated opacity. Track implicit reads in
the compiled requirements and retain Input0 whenever the shader uses it.
Preserve per-view submission order for equal priorities.
Use a single ordered collection of `FPostProcessMaterialNode` values and a
location-filtered `FPostProcessMaterialChain`. Engine owns scene views and
material assets. Resolve live entries on GT into submission-scoped proxy
borrows with copied locations and priorities.
Renderer retains prepared draws through graph execution. Reuse the active
[material proxy ownership](UEMaterialRenderProxyOwnership.md) contract.
Camera and editor preview use FPostProcessSettings. FSceneView delegates
enabled entries to DMaterialInterface::OverrideBlendableSettings. Persistent
view settings balance compile demand for each entry, including repeats.

The [display shader](../../../../Engine/Shaders/Slang/PostProcess.slang) currently
combines display evaluation with FXAA samples. Preserve the fused fast path
when possible. Materialize a sampleable result only when another consumer
requires it. A replacement must provide display-referred color before FXAA.
A later pass must never reapply exposure, bloom or the tone curve. Keep the
display transfer for the actual output format separate from authored effects.

## Implementation Stages

### Stage 0: Freeze compatibility and reference cases

Depends on the source comparison above. Produce a baseline and migration map.

- [x] Inventory scene IDs, MIR opcodes, graph serialization, compiled payloads,
  view settings, viewport setters and render proxy consumers across Engine
  and Sandbox source and tests declared in `Durin.dworkspace`. Check the
  current proxy lifetime work before selecting owning types.
- [x] Trace numeric and symbolic asset serialization. Record the version
  discriminator for depth migration, cache version owners, legacy fixtures
  and the path for generating and cooking the six Engine assets.
- [x] Record the actual view formats, alpha policy, display transfer, AO
  availability, bloom-off behavior and extension observation points. Pin
  the pre/post tone-map snapshot points against the UE desktop path.
- [x] Gate on reproducible no-effect and single-effect reference frames,
  device and linear depth at known distances, a material chart, and a
  tested migration fixture for every persisted representation.
  Record revision, projection, exposure, resolution and tolerances here.

### Stage 1: Extend scene texture expressions and compiler validation

Depends on Stage 0. Deliver versioned, typed logical reads.

- [x] Update `DMaterialExpressionSceneTexture`, `DMaterialExpressionSceneDepth`,
  `MIR::FSceneTextureRead`, `MaterialIR.h`, instruction encoding and graph
  snapshot handling. Replace upper-bound checks against SceneDepth with
  semantic validation. Keep unsupported entries unavailable to authors.
- [x] Replace the binary Input0/depth branch in `MaterialProgramGenerator.cpp`
  with explicit lookup lowering. Carry filter, UV and ID through fingerprints,
  requirements and compilation output. Validate domain, shader frequency,
  location and reflected bindings. Reject unsupported IDs and filtered packed
  reads. Keep implicit linear Input0 usage for inherited alpha.
- [x] Switch generic SceneDepth to linear Z in this stage. Add DeviceDepth
  and migrate legacy raw reads together, including editor labels and graph
  round trips. Map both IDs to the existing shared D32 binding in
  `MaterialSceneTextures.cpp` now so the change works end to end before
  adding GBuffer resources. Test a plane at constant Z at its center and off-axis under
  two near/far settings. Linear Z stays constant while raw D32 changes.
  Compare the dedicated node's X/Y/Z with raw, linear and validity outputs.
  Check invalid reconstruction and the projection types Durin supports.
- [x] Gate on expression, serialization and generated-source tests covering
  old and new depth units, invalid domain, unknown IDs, stable deduplication
  and cache invalidation. An unknown ID must never fall through to depth.

### Stage 2: Bind decoded scene data through RDG

Depends on Stage 1. Deliver verified shader reads on the existing single pass.

- [x] Extend [MaterialSceneTextures.cpp](../../../../Engine/Source/Runtime/Renderer/Private/Renderers/MaterialSceneTextures.cpp),
  `SceneTexturesParameters.inl` and `SceneTextures.slang`. Replace the
  two-entry required array with usage-driven physical bindings. Keep the
  uniform layout synchronized with Slang and reflection.
- [x] Supply the actual current-view GBuffer, depth and AO resources in
  the pass builder. Convert viewport UV to each source rect once, clamp
  to texel centers and respect depth aspect. Bind a shared SRV once across
  semantic reads. Do not force deferred rendering on Forward views.
- [x] Gate on `MaterialSceneTexturesVulkanTests.cpp` readbacks for all
  supported physical channels, independent offsets, two views in one target,
  missing resources, foreign graphs and out-of-bounds inputs. Include
  default 0.5 and authored Specular, ClearCoat, background and opposing
  normals. Prove a color-only material has no GBuffer or AO dependency.

### Stage 3: Introduce post-process material inputs and the shared pass

Depends on Stage 2. Deliver a callable single-pass API for chains and tools.

- [x] Extract the local pass in [PostProcessRendering.cpp](../../../../Engine/Source/Runtime/Renderer/Private/Renderers/PostProcessRendering.cpp).
  Adapt `FMaterialSceneTextureInputs` from the typed pass inputs at one
  boundary. Reuse shader resolution, prepared bindings and fullscreen draws
  from `PostProcessPasses.cpp`. Retain counted prepared state in RDG lambdas.
- [x] Implement slot alias validation, separate scene reads, explicit output
  selection and untouched-color fallback. Allow inspection callers to bind
  a frozen input set independently of the view's ordinary material and
  `HasPostProcessDiagnostic` suppression. Honor their format and reuse flags.
- [x] Gate on two independent evaluations with a common source producing
  distinct textures, unchanged input and no intervening copy for an empty
  request. Exercise alias rejection, invalid overrides, alternate legal
  formats, missing shaders and a forced output when all nodes skip.

### Stage 4: Schedule ordered chains at supported locations

Depends on Stage 3. Deliver per-view lists and production frame integration.

Ownership revision: UE 5.8 defines FSceneView and FSceneViewFamily in
Runtime/Engine. Move Durin's complete view, projection helpers and by-value
hit-proxy request to Engine together. Keep view-state IDs and simple-element
vocabulary in RenderCore. This lets the view accept Engine settings without
a reverse dependency. Follow CameraComponent.h and Scene.h for
AddOrUpdateBlendable, RemoveBlendable and FPostProcessSettings. Positive weights enable a node.
Instance parameter interpolation remains out of scope.

- [x] Remove both single-effect viewport overloads and the strong asset slot.
  Use the material override for camera and preview settings. Keep pinned
  preview permutations independent of default camera selection.

- [x] Move view ownership and exports, update module guidance and verify
  the broad public header and link change with an all build. Exercise
  camera, editor preview, hit-proxy and renderer consumers.

- [x] Replace the single proxy in [SceneView.h](../../../../Engine/Source/Runtime/Engine/Public/SceneView.h)
  and single prepared draw with the collection and prepared chains.
  Migrate [ViewportClient.cpp](../../../../Engine/Source/Runtime/Engine/Private/Client/ViewportClient.cpp)
  and every direct settings consumer. Test copy, assignment, repeated
  references, replacement, retirement during queued work and destruction.
- [x] Filter by location, stable-sort signed priorities and advance only
  slot 0 for each successful writer. Route an override by final writer
  index, including repeated uses of one material. Keep inspection calls
  outside the production chain and preserve existing diagnostic bypasses.
- [x] Schedule pre-bloom effects, bloom, stock or replacement transform,
  FXAA and after-tonemapping effects in that order. Supply neutral black
  combined bloom when bloom is disabled. Publish requested snapshot inputs
  without extending unrelated resource lifetimes. Skip unsupported locations
  with explicit diagnostics. Preserve existing pre-display extension reads.
- [x] Gate on noncommutative color effects with reversed and equal priorities,
  repeated assets, a failed middle node, replacement selection and fallback,
  two views with different chains, FXAA and bloom toggles, alpha and exposure.
  Compare legacy single-effect output with Stage 0. Check an empty chain
  adds no draws, copies or intermediate allocations.

### Stage 5: Expose authoring and qualify persistence

Depends on Stage 4. Deliver editable, reloadable and cookable effects.

- [x] Expose location, priority and output alpha for the post-process domain.
  Verify UE defaults on new assets and explicit legacy values on old ones.
  Expand the depth choices in [MaterialGraphInputDetails.cpp](../../../../Engine/Source/Editor/MaterialEditor/Private/Graph/MaterialGraphInputDetails.cpp)
  with the shared semantic list. Show filter availability, output units and
  unsupported-location diagnostics. Support undo, redo, duplication and
  domain changes without stale shader usage.
- [x] Persist authored settings, verify legacy migration on load, and
  propagate edits through preview, shader-map selection, DDC and cook.
  Include shader-affecting contract changes in cache keys. A priority-only
  edit should reorder without recompiling. Reuse the production pass in
  preview and report unavailable preview inputs.
- [x] Gate on save/reopen, stale compiled payload rejection, cold and warm
  cache builds, a location change and a clean cooked development load
  without editor-only data or runtime shader compilation.

### Stage 6: Deliver reusable materials and qualify the handoff

Depends on Stage 5. This is the release gate for Buffer Visualization.

Create original Engine content under a shared `BufferVisualization` asset
folder. Use real post-process material graphs and stable package references.
Set these inspection assets to the pre-bloom location. Evaluate individually
into a float target with a fixed input set before production display transforms.
Supply one explicit inspection range parameter for depth with a nonzero default.

| Asset | Graph output before display conversion |
| --- | --- |
| `M_PP_BaseColor` | Linear BaseColor RGB |
| `M_PP_WorldNormal` | Signed WorldNormal multiplied by 0.5 and biased by 0.5 |
| `M_PP_Roughness` | Effective perceptual Roughness in RGB |
| `M_PP_Metallic` | Metallic in RGB |
| `M_PP_SceneDepth` | Saturated positive linear depth divided by inspection range |
| `M_PP_MaterialAO` | MaterialAO in RGB, independent of GTAO |

- [x] Verify asset loading, shader readiness, independent evaluation and
  readback in editor and cooked development. Use existing GBuffer readback
  fixtures and analytic depth as oracles. Compare normal direction after
  unpacking and include nonreceivers. Prove the six assets can share one
  view without rerendering geometry, modifying production color or requiring
  Buffer Visualization code. Keep them out of ordinary runtime residency.
- [x] Follow the [build](../../../Agents/BuildAndRun.md) and [test](../../../Agents/Testing.md)
  workflows. Cover EngineTests material expressions, MaterialSceneTexturesVulkanTests,
  PostProcessVulkanTests and GBuffer qualification, affected RenderCoreTests,
  shader format tests, MaterialEditor, DurinEditor and discovered Engine
  and Sandbox consumers. Apply broad coverage when foundational shared
  header changes prevent a bounded selection. Qualify affected platform
  shader permutations and record any outstanding platform gates.
- [x] Record diagnostic comparisons of empty, single, three-effect and six draws
  on a fixed scene at 1920x1080 with 30 warm-up and 120 sampled frames.
  Report CPU/GPU median and p95, draws, copies, peak transient bytes and
  retained resources. Check for growth across view retirement. Exclusive
  timing and a regression verdict were waived by the user.
- [x] Publish durable rendering, material authoring and migration contracts.
  Record revision, fixtures, package paths, range defaults, format, numeric
  tolerances, backend, tested selections and artifact locations in Current
  Status. Keep raw samples under ignored `Build/` or CI storage. Apply the
  [result reuse policy](../../../Agents/Testing.md#choose-execution).
- [x] Confirm the downstream plan can resolve the six exact packages and
  use the shared pass with reuse disabled. Record the passing handoff and
  close under the [plan lifecycle](../../AGENTS.md#status-maintenance). Leave
  the dependent plan blocked if any required acceptance gate remains open.

# Buffer Visualization Plan

Summary: Align Durin viewport buffer selection, post-process visualization materials and tiled Overview with UE 5.8.

Last reviewed: 2026-12-23

Status: Archived
Completed: 2026-12-23

## Current Status

Stages 0–7 passed. Stage 7 tested the implementation committed as
`4152cf1f7` on Win64 Vulkan. This documentation-only closeout reuses those
results with unchanged code, fixtures, packages and runtime settings.
Metal shader permutations remain a recorded platform follow-up on a Mac.

On 2026-12-23 the project owner approved using observable rendering work
and resource growth as the performance gates for this debugging tool.
These checks directly detect work left behind in normal rendering,
duplicate scene submissions and accumulating allocations. CPU/GPU
latency and absolute memory sizes are diagnostic. Exclusive GPU timing
is optional for closure and still required for authoritative timing claims.

Rechecked all 1,200 measured rows from two baselines and two toggle
cycles. Both returns to disabled matched the baseline of 11 passes,
9 draws, zero visualization material draws and 61,171,216 active bytes.
The pool stabilized at 37 resources and 127,319,312 bytes from the first
default Overview through the second return to disabled. The Stage 6A
alias and duplicate-slot checks also passed in `Build/bv7regression.log`.

### Stage 7 integration

Win64 Debug DurinEditor built all non-test targets including Sandbox
(`Build/bv7uiall.log`). GBufferQualificationTests, MaterialSceneTexturesVulkanTests,
MaterialSceneVulkanTests, MaterialCompilerTests, MaterialShaderReloadTests and
EditorGridVulkanTests passed (`Build/bv7extra.log`). SandboxGameplayTests
passed in `Build/bv7ui.log`. ViewportTests and MaterialRenderingVulkanTests
passed again in `Build/bv7regression.log`. Reuse the Stage 6B RendererSceneContractTests,
PostProcessVulkanTests, RendererSceneVulkanTests and MaterialCookTests results
from `Build/bv6bfinal.log`. Their renderer, material assets, project config,
cook inputs, toolchain and settings are unchanged. The overlay change is
local to LevelEditor. The new sampling path requires explicit opt-in.

Live Sandbox GrayboxStage15 showed 11 labeled tiles, hover highlighting
and gaps. Double-click opened Geometric Normal. Ctrl-click on the floor
reported world Z 0.999984 at frame 12558. Return to Scene restored Lit.
The channel badge covered the start of the original status text. One
wrapped label now places status below the channel. Live Final Image export
confirmed separate rows for progress and completion (`Build/bv7live.log`,
`Build/bv7verify.log`). The launch directory's `Saved/BufferVisualization`
contains `F19010_V0_0_GeometricNormal_0.png` and `F10142_V0_0_FinalImage_0.png`.

MaterialCookGameDrawTests passed Win64 Debug, Release and Shipping DurinGame
using the Stage 6B corpus and tolerances (`Build/bv7debuggame.log`,
`Build/bv7release.log`, `Build/bv7ship.log`). Game excludes editor controls.
Without opt-in the catalog rejected an available FinalImage entry and its
package stayed unloaded. Explicit opt-in replayed the cooked materials.

Published [display and ownership rules](../../../Runtime/Rendering/Materials/MaterialSceneInputs.md#independent-inspection-materials)
and the [viewport guide](../../../Editor/Guides/BufferVisualization.md).
Updated the GBuffer and deferred lighting references.

### Stage 7 diagnostic samples

Win64 Debug Vulkan on RTX 3090 with a competing game. For an optional
timing baseline, repeat `MaterialRenderingVulkanTests` case
`FMaterialRenderingVulkanTests.InspectionGraphsReadOneDeferredViewIndependently`
alone with `DURIN_BUFFER_VISUALIZATION_EVIDENCE_DIR` set to a fresh absolute
output directory on a [quiet GPU](../../../Development/Build/NativeTestQualification.md#performance-qualification-and-concurrent-agents).
Keep `Build/BV7-Diagnostic/buffers.csv` and `Build/bv7perfDiagnostic.log`
separate from acceptance evidence.

The fixed inspection plane uses 1920×1080, High material quality, EV 0,
production AO on, bloom and FXAA off. Each block warms 30 frames and
records 120. CSV mode is the number of unique materials. CPU covers
render-thread family recording with graph capture. GPU queries bracket
the same family. Times are median/p95 milliseconds (nearest-rank p95).
Bytes are RDG per-frame peak active and end-of-frame retained pool bytes.

| Block | CPU | GPU | Passes/draws | Active peak | Retained |
| --- | --- | --- | --- | --- | --- |
| Off A | 3.359/4.605 | 0.339/0.345 | 11/9 | 61171216 | 62000912 |
| Off B | 3.313/4.674 | 0.334/0.341 | 11/9 | 61171216 | 62000912 |
| FinalImage 1 | 6.855/8.054 | 0.435/4.564 | 13/11 | 61171216 | 111767312 |
| Default 1 | 13.184/20.571 | 0.931/7.552 | 55/53 | 73612800 | 127319312 |
| Mixed 1 | 8.732/12.395 | 0.623/3.833 | 28/26 | 61171216 | 127319312 |
| Off 1 | 5.670/7.382 | 0.329/0.340 | 11/9 | 61171216 | 127319312 |
| FinalImage 2 | 5.397/8.549 | 0.430/5.091 | 13/11 | 61171216 | 127319312 |
| Default 2 | 10.555/18.849 | 0.962/5.088 | 55/53 | 73612800 | 127319312 |
| Mixed 2 | 7.542/10.387 | 0.629/7.151 | 28/26 | 61171216 | 127319312 |
| Off 2 | 3.635/5.536 | 0.337/0.344 | 11/9 | 61171216 | 127319312 |

Every frame had one GBuffer pass, one AO evaluation and zero readbacks.
Disabled draws, passes and active bytes returned to baseline. The first
FinalImage added 49,766,400 retained bytes, matching full-size RGBA32F
and RGBA16F textures. The pool kept reusable allocations below its 640 MiB
budget and stopped growing after the first default grid. Both restored
CPU medians exceeded the initial baseline spread. Repeat before attributing
that difference to rendering, given the concurrent workload.

### Earlier stages

Stage 6B on `997f66647` plus this change registers `M_PP_FinalImage`
without changing the default Overview. `UseFinalImage: true` requires an
after-tonemapping material. Its Input0 is the display-linear result after
production effects and FXAA, before visualization and editor composition.
Reuse the last production material output when present. Otherwise the
formerly fused display draw writes an RGBA32F intermediate shared by
presentation and inspection to avoid rounding production pixels to half.
Measure its transient cost in Stage 7. Exposure is already applied.

Win64 Debug Vulkan passed MaterialRenderingVulkanTests, RendererSceneContractTests,
ViewportTests, MaterialCookTests, PostProcessVulkanTests and RendererSceneVulkanTests
under DurinEditor (`Build/bv6bfinal.log`). MaterialCookGameDrawTests passed under
DurinGame (`Build/bv6bgame.log`). Both used the absolute path of
`Build/BufferVisualization-6B` as `DURIN_MATERIAL_GAME_CORPUS_DIR`.
The 64×64 authored and cooked cases compare single RGB at EV −2 and +3
with FXAA on/off, with and without a visible after-tonemapping effect.
Display, filtered tiles and PNG allow two sRGB codes. Pipe RGB allows
0.001 against the isolated effect. Pixel and PFM data match the pipe
exactly for the sampled RGBA and exported RGB respectively. Capture-only
production bytes matched the disabled view. PNG captured while SurfaceMix
was selected matched the original scene. No editor launch, timing,
Metal or Release run.

Stage 6A on `b1f6cbe4f` plus this change resolves each request to a unique
material with its active flag and ordered destination indices. Storing
indices on the material lets the readback callback deliver duplicates
without searching the view or retaining it. File and pipe requests now
share one state check and select encoding by output type. Engine and
Sandbox source and test searches found no Sandbox consumer of the changed
interfaces. Catalog tests read exposure and mobile flags from records.

Win64 Debug Vulkan passed MaterialRenderingVulkanTests,
RendererSceneContractTests, ViewportTests, MaterialCookTests,
PostProcessVulkanTests and RendererSceneVulkanTests under DurinEditor
(`Build/bv6afinal.log`). MaterialCookGameDrawTests passed under DurinGame
(`Build/bv6agamefinal.log`) using the same `DURIN_MATERIAL_GAME_CORPUS_DIR`
set to the absolute path of `Build/BufferVisualization-6A`. The two-view
test compares 64×64 SceneColor single and PNG pixels and filtered tile
interiors within two sRGB codes at EV −2 and +3 with range [0, 2].
Repeated aliases plus Specular produce two evaluations, two readbacks
and one SceneColor reduction chain. No editor launch, timing, Release or
Metal run. Earlier migration receipts below describe intermediate designs.

Design proposed against Durin `bb60e352e` and promoted UE 5.8.0
(`++UE5+Release-5.8`, CL 53629095). Source comparison is complete.
Stage 0 passed on 9388e5a35 with temporary readback instrumentation.
The [prerequisite](UEPostProcessMaterialAlignment.md#stage-6-evidence)
qualified the cooked packages. No timing result carries forward.
Win64 Debug Vulkan native tests passed without launching the editor
(MaterialRenderingVulkanTests, MaterialSceneVulkanTests, RendererSceneVulkanTests,
RendererSceneContractTests). Inspection::Verify loaded M_PP_{BaseColor,
WorldNormal,Roughness,Metallic,SceneDepth,MaterialAO} under
`/Engine/BufferVisualization/`. One GBuffer draw pass fed six independent
RGBA16F results. RGB tolerance 0.002, normal dot > 0.99984, depth tolerance
0.00001 at range 100, exact HDR alpha and unchanged final bytes.

The Stage 0 baseline used Inspection::MakeView(64,64) on the fixture plane with identity view,
reversed Z, material time and EV zero, bloom/FXAA/AO off. Read SRGBA8
via ReadWaterPixels for Lit, Unlit, Lit wireframe, each nonzero family
diagnostic in declaration order on Lit and Lit with view translation Z +0.25
(Z 0.5 and 0.75). The 26 historical streams were saved as Build/bvbefore{0..25}.bin.
ClearCoatMatchesForwardDeferredDirectAndEnvironmentReferences additionally
checks the 96×96 masked/opaque chart, authored Specular and isolated model
data. The original fixture also covered emissive and MaterialInputs.

Engine and Sandbox audit found no Sandbox-specific diagnostic consumer.
The original GBuffer enum and shader constants have been retired.
WorldNormal, GeometricNormal and DeviceDepth cover the former shading
normal, geometric normal and raw depth views. The remaining eight modes
(Material, Surface, Emissive, Flags, ViewPosition, ReconstructionError,
MaterialInputs and ModelData) have no compatibility entries. Tests read
the actual base-pass attachments where needed. GTAO uses GTAORaw,
GTAOConfidence, GTAOFiltered and GTAOFinalFactor.

ViewportPresentation and SceneViewportPanel own UI and ImGui labels.
Stage 0 originally read the named section in Configs/BufferVisualization.yaml with
FYamlDocument, accepts the target as typed per-view input and the overview
as a CSV setting. Use the mounted Engine asset registry and explicitly
cooked leaf packages for development builds. Limit this stage to pre-bloom
materials and manual exposure. PostProcess::PrepareMaterial feeds the shared
pass. PostProcessRendering keeps PreDisplay_RenderThread on production
inputs and performs final display encoding once. Export and other blend
locations remain outside this stage.

Stage 1 passed on 96050aa36 plus the catalog and per-view submission
changes. The 26 Stage 0 SRGBA8 readbacks matched byte for byte with the
feature disabled (Build/bvfirst.log). Subsequent proxy selection and
configuration changes run only when enabled. The final four native targets
above passed again on Win64 Debug Vulkan (Build/bvfinal.log).
BufferVisualizationPreservesSelectionAndOverviewGaps checks CPU transitions.
BufferVisualizationResolvesIndependentViews checks config, aliases, stale
selections and frozen slots. Two 64×64 rectangles in a 128×64 target
showed WorldNormal and SceneDepth, including sRGB 188 ±1 for clear normals
and 16 ±1 for plane depth. Each selected view added one pass and one resource.
Disabling restored the original graph counts and bytes. A sibling retained
its ordinary output when only the left view selected WorldNormal.

Use the default rendering permutation for ordinary views. Pin feature level
and quality only for explicit overrides, since the initialized view's SM5
default can differ from the actual scene. See the [runtime contract](../../../Runtime/Rendering/Materials/MaterialSceneInputs.md#independent-inspection-materials).
Stage 2 passed on 7ef69f030 plus this stage. Win64 Debug Vulkan native
targets MaterialRenderingVulkanTests, MaterialSceneVulkanTests,
RendererSceneContractTests, RendererSceneVulkanTests, ViewportTests and
WorldTests passed (Build/bv2check.log). The final renderer reproduced all
26 Stage 0 byte streams exactly. MaterialRenderingVulkanTests passed again
after removing temporary capture code and strengthening the fixed-input
checks (Build/bv2final.log). Other tested inputs were unchanged.

The [Level viewport controls](../../../Editor/Architecture/LevelEditing/ViewportRenderingDiagnostics.md#buffer-visualization)
enumerate 14 entries. BufferSelectionIsLocalAndPreservesShadingAndRasterModes
covers repeated Lit, Unlit and wireframe changes. SeedsAndIsolatesNewWindowRenderSettingsPerSession
checks that the PIE client drops the selection. No editor executable was
started. The popup was compiled without interactive visual acceptance.

BufferVisualizationPreservesDataAcrossDisplayAndRouteChanges uses 64×64
SRGBA8 readback. View Z 0.5 stayed at 188 ±1 while reversed device depth
changed from 188 to 225 ±1 at far distances 1 and 2. Invalid depth yielded
zero. A two-material chart distinguished Standard Lit and ClearCoat and
verified default and authored Specular (188 ±1 and 137 ±2). Input0 preceded
a BaseColor effect while fixed Input2 and Input3 included it with one
display transform. Data survived bloom, FXAA, grid, shadow diagnostics and
EV changes through +3. A missing Forward attachment yielded magenta.
Pending shader preparation preserved scene bytes at 80×80.
Cooked development replay and timing were outside this stage.

Stage 3 passed on 5dbc3a1f4 plus this stage. The six Stage 2 native
targets and PostProcessVulkanTests passed on Win64 Debug Vulkan
(Build/bv3c.log). MaterialRenderingVulkanTests and ViewportTests ran
again after adding default-list coverage and preserving Alt navigation
(Build/bv3final.log). The editor was never started. Interactive checks
of the labels, highlight and double-click remain manual.

One Scene.GBuffer pass serves the grid. The default list reduces ten
distinct outputs. A mixed grid repeats four targets over all 16 slots
before and after the tonemapper. Interior RGB matched the isolated
results filtered in display-linear space within two sRGB code values.
The tests also cover overflow, empty lists, gaps, unavailable and pending
materials, no graph readback, and two 63×61 views at X = 0 and 64.
ViewportTests checks exact partitioning down to 3×2. The renderer owns
tile textures and borders. The Level viewport owns labels, hover selection
and hit testing using the same integer edges.

Stage 4 integrated the resolved AmbientOcclusion material and native
diagnostics. The initial migration receipt below predates removal of the
seven component lighting outputs and the family lighting and AO adapters.
That migration temporarily exposed four native GTAO outputs. The original
mixed Overview test evaluated GTAO once and shared reductions across
repeated slots. With production AO disabled, the AmbientOcclusion material
stayed white and the pre-display RGBA16F bytes matched. Shadow and cloud
debug requests survived on the source view. The follow-up below retires
the native outputs.

Win64 Debug Vulkan migration captures in Build/bvstage4{0..25}.bin
matched all 26 Stage 0 byte streams including 22 family diagnostics
(Build/bv4check.log). Temporary readback instrumentation was removed.
The all build passed (Build/bv4all.log). Eight native targets passed
after cleanup (Build/bv4final.log). These were MaterialRenderingVulkanTests,
RendererSceneContractTests, RendererSceneVulkanTests, MaterialSceneVulkanTests,
ViewportTests, PostProcessVulkanTests, EditorGridVulkanTests and
VolumetricCloudVulkanTests. The cloud test accepted history when the Overview flag changed
on the second matching camera frame. No editor launch, cooked replay
or performance run.

Stage 4 follow-up on 6869a3906 removed the component lighting path.
The Win64 Debug all build and 12 native targets passed
(`Build/bvtrimall.log`, `Build/bvtrimtest3.log`). The 5- and 33-light
opaque cases matched the reference image with zero grid upload. Forward
wireframe and translucent receivers retained the 5-light upload.
No editor launch or Metal run. Timing samples are diagnostic only.
The Stage 2 follow-up on 1803119c7 removed both legacy GBuffer display
passes. Named GBuffer channels use the material chain for single and
Overview views. Pre-display reads retain production inputs. Win64 Debug
built all non-test targets (`Build/gbtrimall2.log`). Thirteen native
targets passed in `Build/gbtest.log`. EditorGridVulkanTests passed in
`Build/gbgrid.log` after the grid fixture explicitly selected Lit for
the deferred pass check. No editor launch or Metal run.

Stage 5 on 3238b56c1 added per-view pixel inspection and one-shot ordered
capture. Single and Overview requests share material evaluation. The graph
packs full-resolution results before tile reduction, with one readback pass
and up to 32 MiB per queued strip. The pipe returns RGBA32F. File output
uses display PNG or RGB float32 PFM. Win64 Debug built all non-test targets
(`Build/bv5finalall.log`). Ten native targets passed in
`Build/bv5finaltest.log`, including Vulkan checks for source values, view
isolation, unchanged production output, split transfers and write failures.
No editor launch, Metal run or cook.

Stage 5 follow-up on 7fcbbc52c replaced the packed atlas and strip scheduler
with one `AddReadbackTexturePass` per unique full-resolution result. RDG
snapshots the requested rectangle. Vulkan admits queued immutable copies as
in-flight ranges retire. The capture receives completions without caller
polling and reports a failed view submission. The Win64 Debug all build
passed (`Build/p0all.log`). Fifteen native targets passed
(`Build/p0full2.log`), including a Vulkan snapshot over 64 MiB with eleven
additional rectangles and source reuse. No editor launch, Metal run or cook.
Stage 5 follow-up on 35d30ed3b separated canonical material evaluation,
Overview layout and ordered capture. The visualization context now lives
inside post-processing. All channels use materials. Removing the four GTAO
diagnostics also removed forced AO evaluation and the extra raw surface.
Inspection reads catalog metadata and defaults to RGBA for custom entries.
The Win64 Debug all build passed (`Build/p1all.log`). Ten native targets
passed (`Build/p1run.log`). No editor launch, Metal run or cook.

Stage 6 qualified a temporary project catalog on Win64 Debug Vulkan.
Two PostProcess graphs combine point-sampled Roughness and Specular before
bloom and after tone mapping. Authored and cooked tests compare single views,
occupied Overview tiles and float32 pipe output to a shared isolated pass.
The authored test queues a view before package replacement and repeats the
comparison afterwards. It covers rejected configuration reload, removal,
shutdown and missing records. The shader-map failure fixture checks that a
failed slot leaves other tiles intact. No menu or renderer dispatch changed.

The 64x64 comparison allows two sRGB code values for display pixels
and 0.001 for linear RGB against the half-float reference. Export must
retain a difference beyond half precision. Reproduce with
`DURIN_MATERIAL_GAME_CORPUS_DIR` pointing to an absolute writable directory
(`Build/BufferVisualization-Stage6` here). Run `MaterialCookTests` under
Win64-Debug-DurinEditor, then `MaterialCookGameDrawTests` under
Win64-Debug-DurinGame with the same corpus. The producer passed in
`Build/bv6cook7.log`. The updated authored fixture passed separately in
`Build/bv6render2.log` and cooked replay passed in `Build/bv6game.log`.
Six regression targets and the all build passed in `Build/bv6regression.log`
and `Build/bv6all.log`. No editor launch, Metal or Release run.

The Stage 6 follow-up to 50ab40126 separates registration from packaging.
The original gate coupled every Debug Game Cook to renderer configuration.
Use the effective Project.yaml and explicit AssetManager directory roots
instead. The paired Game test supplies the effective project file alongside
the Cook to exercise the same data without launching GameExport.
Win64 Debug passed ten native targets across `Build/bvacook.log`,
`Build/bvagame.log` and `Build/bvaconfig.log`, plus `Build/bvaall.log`.
The shared corpus is `Build/BufferVisualization-ProjectConfig`. The Cook
retained a hidden material in the selected directory and excluded a
registered material in a sibling directory. Cooked replay verified default
disablement and explicit opt-in. No editor launch, Metal or Release run.

The original native-first sequence would duplicate decoding and defer asset
integration. Standard targets now use registered post-process materials from
the first implementation stage, following UE. This plan owns selection,
registration, composition, inspection and feature-specific diagnostics.
The prerequisite owns scene reads, material execution, scheduling and cook.

## Goal

A Level viewport can select a named buffer or a labeled Overview, compare
several outputs from one scene submission, and return to the original view.
An automated capture can request the same target by name. A material author
can add a post-process visualization through data without changing the menu.
Existing qualification captures retain their exact raw outputs.

Exclude a general RDG resource browser, arbitrary texture lifetime extension,
a new console framework, new shading models, mobile rendering, and full UE
high-resolution screenshot or movie pipeline integration. Add no GBuffer
attachment solely to match a UE menu entry.

Leave other UE targets to the features that supply their data. Those
features should register and test visualization materials when they expose
stable scene inputs. This applies to motion vectors (`Velocity`), custom
depth and stencil (`CustomDepth`, `CustomDepthWorldUnits`, `CustomStencil`),
material attributes (`Opacity`, `Anisotropy`, `SubsurfaceColor`, `WorldTangent`)
and separate translucency (`SeparateTranslucencyRGB`, `SeparateTranslucencyA`).
None blocks Stage 7.

## Source correspondence

Paths below are relative to the UE reference's `Engine/`. Use the symbols to
compare behavior when the reference changes. The rows describe source behavior,
not measured image parity.

| UE source and entry point | Durin implementation decision |
| --- | --- |
| `Config/BaseEngine.ini` section `[Engine.BufferVisualizationMaterials]`, `Source/Runtime/Engine/{Public/BufferVisualizationData.h,Private/BufferVisualizationData.cpp}` | Mirror `FBufferVisualizationData`, `GetBufferVisualizationData()`, config keys, material-name lookup, display labels and enumeration. Restrict native entries to diagnostic resources unavailable to materials. |
| `Source/Editor/UnrealEd/Private/EditorViewportClient.cpp` and `BufferVisualizationMenuCommands.cpp` | Mirror `ChangeBufferVisualizationMode`, `IsBufferVisualizationModeSelected` and `GetCurrentBufferVisualizationModeDisplayName`. Bind Mona actions to the owning Level viewport. |
| `Source/Runtime/Engine/Private/GameViewportClient.cpp` | Accept `r.BufferVisualizationTarget` vocabulary. Empty, None and Overview select the overview while enabled. Reject unknown names and preserve the prior valid selection. |
| `Source/Runtime/Engine/Private/SceneView.cpp`, `FSceneView::ConfigureBufferVisualizationSettings` | Parse `r.BufferVisualizationOverviewTargets` in order, keep empty slots and warn on unknown entries. Freeze resolved values when submitting each view. |
| `Source/Runtime/Renderer/Private/PostProcess/PostProcessing.cpp` and `PostProcessVisualizeBuffer.{h,cpp}` | Collect results at the applicable material locations via `AddVisualizeBufferMaterialPass`. Finalize through `AddVisualizeGBufferPass`. Use `AddVisualizeBufferPass` for the tile draw. |
| `Shaders/Private/PostProcessVisualizeBuffer.usf`, `FVisualizeBufferPS` | Port the viewport-relative sample, selection border and per-tile display conversion to Slang. UE uses two downsample steps, a four-column by four-row display and separate label draws. |

UE's default overview string also contains entries past slot 16. Durin bounds
interactive display to 16 slots and reports overflow. File requests remain
independent of this limit. Do not copy Unreal assets or depend on an installed
UE checkout at runtime.

## Contracts to implement

### Ownership and public surface

- In Engine, expose `BufferVisualizationData.h` with
  `GetBufferVisualizationData() -> FBufferVisualizationData&`.
  Initialize once after configuration is available. Own loaded material
  references through Engine's asset lifetime rules. Release them at shutdown.
  Keep a deterministic record list. Resolve the config key first, then
  the material object's name as UE does. For example, `BaseColor` and
  `M_PP_BaseColor` resolve to one record and one menu item. Reject duplicate
  keys, reserved None/Overview and ambiguous aliases.
- Keep catalog initialization, lookup, display names and enumeration
  available to consumers. Use `GetRecord(FName)` for existence and metadata.
  Every entry requires a material. Support UE target spelling through typed
  selection without requiring a console binding.
  Keep `SetCurrentOverviewMaterialNames` and
  `IsDifferentToCurrentOverviewMaterialNames` on the parsed-list cache.
  Use the same enumeration for editor commands and name validation.
  Avoid a second Renderer registry.
- In [SceneView.h](../../../../Engine/Source/Runtime/Engine/Public/SceneView.h),
  carry the equivalent of `EngineShowFlags.VisualizeBuffer` as
  `bVisualizeBuffer` and `FName CurrentBufferVisualizationMode` in per-view
  settings. Keep the Lit/Unlit and raster settings intact. Do not add a
  third lighting path. The UE `VMI_VisualizeBuffer` equivalent is the
  editor's active display choice.
- Engine prepares the equivalent of `ConfigureBufferVisualizationSettings`
  before submission. Copy only resolved target IDs, ordered slots, display
  policy and ordered render-proxy borrows following the completed ViewState contract to the view. RenderCore
  must remain independent of Engine asset types. No render-thread config
  reads, global selected target, or RDG handles in persistent state.
- LevelEditor owns `ChangeBufferVisualizationMode(FName)`,
  `IsBufferVisualizationModeSelected(FName) const` and
  `GetCurrentBufferVisualizationModeDisplayName() const` on its viewport
  controller. The toolbar consumes the controller and catalog. Use the same
  selection parser for development settings and automated captures.
  Map UE setting names through existing configuration or typed development
  inputs where a string console binding is unavailable.

| Enabled | Current name | Result |
| --- | --- | --- |
| false | any | Original view. No interactive visualization work. |
| true | `NAME_None` | Overview with stable slots. |
| true | registered name | One full-view result. |
| true | known but unavailable | Keep selection. Show a labeled unavailable result without silently switching scene route. |

Unknown single requests fail before changing state. On reload, an invalidated
active name exits visualization with a warning. Unknown overview names retain
their slot and warn once per configuration change. Explicit empty slots keep
the underlying image and have no label. Leaving visualization restores the
prior mode. Choosing Lit or Unlit explicitly exits and applies that choice.

### Renderer flow

1. Freeze named targets on the submitted view. Mask competing shadow,
   contact and cloud diagnostics only for that view. Preserve the family
   scene route and do not request extra geometry or lighting passes.
2. Freeze one `FBufferVisualizationSettings` per view. Resolve aliases to a
   unique material list. Store selection and view-local Overview and output
   slot indices on each material. A local `FVisualizeBufferContext` collects results in
   post-processing. Repeated slots share the same reduced texture.
3. In Renderer private `PostProcessVisualizeBuffer.{h,cpp}`, use
   `AddVisualizeBufferMaterialPass`, `AddVisualizeGBufferPass` and
   `AddVisualizeBufferPass` for material evaluation, single-view selection
   and Overview composition. At each supported blendable location, follow UE's `ApplyPostProcessMaterials`
   order. For ordinary location inputs, invoke `AddVisualizeBufferMaterialPass` before the ordinary chain,
   even when that chain is empty. Match the asset's `BlendableLocation`.
   Copy `FPostProcessMaterialInputs` for each material, clear any production
   override, set `bAllowSceneColorInputAsOutput = false` and call the shared
   `AddPostProcessMaterialPass`. Store the result in the context. Never
   feed a tile into another tile or into `AddPostProcessMaterialChain`.
   Preserve the view's active rect and select float output for raw captures.
4. Integrate with [PostProcessRendering.cpp](../../../../Engine/Source/Runtime/Renderer/Private/Renderers/PostProcessRendering.cpp).
   Preserve production material, history and capture inputs. Select display
   once, after normal display processing for the overview. Supply a separate
   output or a safe final viewport target. Keep the underlying scene for
   gaps. Pre-display extensions read production SceneColor and display
   input. Resolve `FinalImage` from the completed production image before
   visualization replaces or overlays it. Document this boundary.
5. Define `FVisualizeBufferInputs` with scene color, optional output and
   ordered `FVisualizeBufferTile` values containing input rect, label,
   selection and conversion policy. Use view-relative UVs and clamp to each
   active rect. Run display transfer exactly once. Data views bypass exposure,
   bloom, creative tone mapping and FXAA. HDR color views use a documented
   exposure and display transform. Durin currently has manual ExposureEV.
   Never imply automatic adaptation from UE's `ApplyAutoExposure` metadata.
6. Missing channels retain the existing magenta diagnostic with a reason.
   Preparation failure retains the eligible scene input with a warning. Isolate a failing overview slot. Keep
   disabled views free of visualization draws, texture allocations,
   readbacks and extra retained scene resources.

### Target mapping

Use [GBuffer encoding](../../../Runtime/Rendering/Pipeline/GBuffer.md#record-encoding)
and the shared [decode shader](../../../../Engine/Shaders/Slang/Material/GBufferDecode.slang).
The names in the first column are stable request keys. Register the six
[prerequisite assets](../../../Runtime/Rendering/Materials/MaterialSceneInputs.md#independent-inspection-materials)
from `/Engine/BufferVisualization/M_PP_<Key>` under their names without the
`M_PP_` prefix. Retain the same pre-bloom inputs for every draw and set
`bAllowSceneColorInputAsOutput = false`. Author
further expressible channels as materials using the same semantic nodes.
Keep GBuffer decode in the shared scene texture implementation.

| Target | Source and display rule |
| --- | --- |
| `BaseColor`, `MaterialAO` | Decoded material RGB and scalar A respectively. Keep material AO distinct from screen-space AO. |
| `Metallic`, `Specular`, `Roughness` | Decode independent grayscale values. Preserve exact default Specular 0.5 and effective perceptual roughness. |
| `WorldNormal`, `GeometricNormal` | Decode shading and geometric octahedral pairs and map signed world XYZ to RGB with 0.5 scale and bias. |
| `ShadingModel` | Mask model bits and distinguish pixels with no receiver from Standard Lit and ClearCoat. |
| `SceneDepth`, `SceneDepthWorldUnits`, `DeviceDepth` | Generic SceneDepth supplies linear view Z in world units. Only `M_PP_SceneDepth` divides by its display range. Inspect unscaled Z through SceneDepthWorldUnits. DeviceDepth alone shows raw D32. Label units, range and invalid values. |
| `SceneColor`, `FinalImage` | Read PostProcessInput0 at the first HDR location for SceneColor. Never request PPI_SceneColor from a post-process material. Capture FinalImage after the ordinary chain and before visualization or editor labels. |
| `PreTonemapHDRColor`, `PostTonemapHDRColor` | Use fixed inputs 2 and 3 at the after-tonemapping location. The latter precedes FXAA. Keep both separate from the evolving Input0. |
| `AmbientOcclusion` | Read resolved production visibility. Disabled AO returns white. Keep intermediates private to GTAO. |

Use this initial Overview order, preserving UE positions for common channels.
The final AO slot becomes available in Stage 4. A blank is an intentional gap.

| Column 1 | Column 2 | Column 3 | Column 4 |
| --- | --- | --- | --- |
| BaseColor | Specular | MaterialAO | WorldNormal |
| | GeometricNormal | | |
| SceneColor | AmbientOcclusion | | |
| SceneDepth | Roughness | Metallic | ShadingModel |

## Implementation Stages

### Stage 0: Freeze reference cases and migration boundaries

Depends on completed [UE Post Process Material Alignment](UEPostProcessMaterialAlignment.md)
through Stage 6. Produce a reproducible baseline before changing shared headers.

- [x] Record the prerequisite revision, tested backends, package identifiers,
  numeric tolerances and inspection depth range. Verify the six assets
  resolve and the shared pass supports independent evaluation. Reopen any
  missing prerequisite there before implementing the catalog.

- [x] Inventory all three debug enums, family options, view settings, pre-display
  extensions and shader constants across Engine and Sandbox source and tests
  declared by `Durin.dworkspace`. Record the mapping for all 11 GBuffer,
  seven deferred and four AO values, including combinations used by tests.
- [x] Trace the viewport controller, Engine configuration reader, material
  preparation, display encoding, capture and label drawing seams. Record the
  concrete owner for each. Resolve how the host accepts the two UE setting
  names and how packaged development assets are discovered.
- [x] Capture Lit, Unlit, Forward wireframe, a deferred material chart and
  existing isolated outputs with fixed camera, time, exposure and resolution.
  Include clear background, masked geometry, ClearCoat, authored Specular,
  emissive and near/far geometry. Record output formats and tolerances.
- [x] Gate on matching the baseline with visualization disabled and a written
  decision for any unsupported UE blend location, exposure or capture feature.
  Store the comparison and reproduction settings in Current Status.

### Stage 1: Register targets and resolve per-view requests

Depends on Stage 0. Deliver a headless target selection path for a single view.

- [x] Implement Engine catalog, ordered enumeration, selection validation and
  snapshot publication. Cache parsed overview names by config revision.
  Cover duplicate keys, whitespace, empty slots, overflow and stale selections.
- [x] Read `[Engine.BufferVisualizationMaterials]` entries with `Material`,
  `Name`, optional `Display` gate, `ApplyAutoExposure` default false and
  `EnableOnMobile` default true. Validate the post-process domain and
  supported location. Register all six delivered packages via configuration.
  Resolve the config key and material alias to the same selection.
- [x] Add the Engine view fields and Renderer context. Exercise
  `M_PP_WorldNormal` and `M_PP_SceneDepth` through the shared material pass.
  Ensure a disabled sibling view never
  inherits another view's request.
- [x] Gate on CPU state-transition tests and a two-view render with distinct
  rectangles and selections, including a disabled sibling. Verify a normal
  frame has no extra RDG outputs or passes.

### Stage 2: Ship single-target inspection in LevelEditor

Depends on Stage 1. Deliver named GBuffer, depth and scene views.

- [x] Expose all six registered materials. Add material graphs for Specular,
  GeometricNormal, ShadingModel, SceneDepthWorldUnits, DeviceDepth and the
  scene color inputs. Compare linear depth with DeviceDepth at two clip
  ranges and the same view-space distance.
- [x] Replace competing interactive display branches with one resolved
  result. Verify exposure, post-process materials, overlays and diagnostics
  cannot unexpectedly replace the requested target. Remove the family
  GBuffer enum, shader, display branches and diagnostic-only tests.
  Keep direct attachment readback for production qualification.
- [x] Extend [ViewportPresentation.cpp](../../../../Engine/Source/Editor/LevelEditor/Private/Viewport/ViewportPresentation.cpp)
  with a Buffer Visualization submenu, active label, checked action, return
  action and unavailable reason. Enable Overview when Stage 3 lands.
  Keep asset previews and PIE independent of the Level viewport selection.
- [x] Gate on material-chart pixel comparisons, two exposure values, invalid
  depth, missing Forward attachments, failed preparation, resize and repeated
  Lit/Unlit/wireframe transitions. Verify output and original mode on exit.

### Stage 3: Compose the four-by-four Overview

Depends on Stage 2. Deliver a stable tile grid from one submitted scene.

- [x] Build slot dependencies before pass creation. Reuse repeated targets,
  preserve gaps and crop to the active rect. Start with UE's half then quarter
  downsampling. Schedule reduction after each result to limit full-size
  lifetimes. Keep raw resources only for explicit capture consumers.
- [x] Implement `PostProcessVisualizeBuffer.slang`, tile borders, labels
  and selected-slot highlighting. Use shared layout math for drawing and hit
  testing. Double-click a valid tile to isolate it and provide a return to
  the same Overview. Handle odd extents, nonzero origins and tiny views.
- [x] Gate on all 16 positions, an empty list, holes, duplicates, overflow,
  unavailable and failed tiles. Compare tile interiors against the same
  filtered single-target results. Confirm one geometry submission, no
  cross-view sampling and no readback for ordinary display.

### Stage 4: Integrate deferred lighting and GTAO

Depends on Stage 3. Keep production lighting independent of inspection.

- [x] Remove component lighting targets, their separate composition and
  readback, and the per-view lighting requirements adapter. Select lights
  and shadows from the view mode and explicit shadow diagnostics.
- [x] Register an AmbientOcclusion material using the prerequisite's final
  AO semantic. Keep GTAO evaluation independent of inspection.
- [x] Test simultaneous AO and GBuffer channels, AO-off, unsupported routes
  and shadow or cloud diagnostic conflicts.
- [x] Record migration parity before retiring legacy options. Keep production
  SceneColor and history coverage without requiring removed outputs.

### Stage 5: Inspect pixels and export selected results

Depends on Stage 4. Deliver explicit inspection and capture without continuous
GPU synchronization.

- [x] Map a viewport or tile coordinate to its source view pixel. Show name,
  coordinates, units, raw decoded value and display range. Keep range edits
  local to the view and reset them on request. Exclude labels and borders.
- [x] Add explicit single and ordered multi-target capture using the same
  evaluation context. Separate display PNG from linear float output using
  supported codecs. Mirror `IsVisualizeGBufferDumpToFileEnabled` and
  `IsVisualizeGBufferDumpToPipeEnabled` for file and in-memory consumers.
  Use bounded asynchronous readback, frame and view
  identity, collision-safe filenames and completion or error reporting.
- [x] Gate on known values, matching frame IDs, repeated capture, cancellation,
  viewport destruction, resize and write failure. Verify raw data precedes
  downsampling and display transfer. An idle inspector queues no copies.

### Stage 6: Qualify custom visualization entries and reload

Depends on Stage 5. Prove that a project can extend the Engine catalog
using the same registration and execution path as the six built-in assets.

- [x] Register a project material combining two decoded channels, with a
  config key different from the asset name. Verify key and alias selection,
  display gating, stable slot order and explicit directory-based packaging.
- [x] Compare single, Overview and export against the shared pass's isolated
  result. Verify data views bypass creative transforms and display-referred
  materials receive no second transfer. Check 32-bit capture precision.
- [x] Run materials at supported pre/post display locations with independent
  inputs. Test missing packages, compilation failures, replacement during
  queued rendering, reload and shutdown. Keep a failed record isolated.
- [x] Gate on adding a named material without editing C++ menu or dispatch,
  matching reference pixels in both single and Overview modes,
  and loading the same asset in a cooked development build. Remove redundant
  native paths only after their remaining consumers and parity are verified.

### Stage 6A: Simplify target resolution and display policy

Depends on Stage 6. Preserve the existing catalog and observable results.

- [x] Resolve names once when preparing the view. Keep names for external
  requests, labels and results. Remove repeated name searches and counts
  from rendering and capture delivery. Keep empty slots explicit and
  indices local to the submitted snapshot across reloads.
- [x] Derive exposure, display range and conversion policy once per target
  for single display, Overview and PNG. Preserve raw pipe and PFM values.
- [x] Audit catalog consumers across workspace projects. Remove unused
  console-name and metadata wrappers where record access suffices. Preserve
  config parsing and test metadata through the record.
- [x] Verify aliases, gaps, duplicate slots and ordered duplicate exports,
  two views, reload during submission and cancellation. Assert one evaluation,
  at most one reduction chain and one requested readback per unique target.
  Compare single, tile and PNG pixels at two EVs and a non-default range.

### Stage 6B: Expose the completed production image as FinalImage

Depends on Stage 6A. The ordinary after-tonemapping input can still precede
production effects. Use the completed image so inspection includes them.

- [x] Register `FinalImage` through the existing material catalog and include
  its asset in development cook coverage. Keep the default Overview layout.
  Exercise explicit selection, a configured tile, pixel inspection and export.
- [x] Source the result after the ordinary material chain, tone mapping and
  enabled FXAA, before visualization, labels and editor overlays. Reuse the
  production result without replaying the chain, sampling the destination
  being written, or applying exposure or display transfer twice.
- [x] Compare against the same view with visualization disabled. Use a
  visible after-tonemapping effect, FXAA on/off and two EVs. Check single
  and PNG against display pixels, tiles against the filtered reference,
  and inspection, pipe and PFM against the display-linear reference.
  Record tolerances and verify that capturing alongside another selected
  target excludes that target and preserves the original production output.

### Stage 7: Qualify integration and publish contracts

Depends on Stages 1 through 6, 6A and 6B. Qualify the simplified paths
and `FinalImage` together. Deliver final evidence and durable documentation.

- [x] Follow the [build workflow](../../../Agents/BuildAndRun.md) and
  [test workflow](../../../Agents/Testing.md). Cover ViewportTests for view
  values, EngineTests for renderer and material readbacks including
  `GBufferQualificationTests.cpp`, affected shader tests, DurinEditor and
  the Engine and Sandbox consumers found in Stage 0. Use the repository
  broad-build rule if shared header impact cannot be bounded.
- [x] Exercise the editor and cooked development paths on the primary
  supported backend. Verify labels, hover, double-click, return to scene,
  inspection and export in the live editor. Check cooked development opt-in
  and `FinalImage` availability. Qualify affected shader permutations on other supported
  backends or record outstanding platform gates. Check release configurations
  exclude development-only controls and avoid loading debug assets by default.
- [x] Exercise disabled, single `FinalImage`, default Overview and a mixed
  Overview (`SceneColor,AmbientOcclusion,MaterialAO,FinalImage`) with
  production AO enabled throughout. Use identical camera, scene and settings
  at 1920×1080 with 30 warm-up and 120 measured frames per block.
  Require baseline pass and draw counts after disabling, one GBuffer
  and one AO evaluation per view, shared evaluation for duplicate slots,
  zero implicit readbacks and no continued pool growth across repeated
  cycles. Report CPU/GPU median and p95, transient peak and retained
  bytes as diagnostic context without absolute thresholds.
- [x] Record revision, selections, settings, tolerances, comparison results,
  artifact locations and remaining gates in Current Status. Keep raw samples
  under ignored `Build/` or retrievable CI storage. Apply the
  [result reuse policy](../../../Agents/Testing.md#choose-execution).
- [x] Publish runtime ownership and display rules under Runtime/Rendering,
  viewport behavior under Editor/Guides and update existing GBuffer and
  deferred references. Validate documentation.
- [x] Close after all required gates pass under the
  [plan lifecycle](../../AGENTS.md#status-maintenance).

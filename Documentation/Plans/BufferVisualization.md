# Buffer Visualization Plan

Summary: Align Durin viewport buffer selection, post-process visualization materials and tiled Overview with UE 5.8 while preserving existing renderer diagnostics.

Last reviewed: 2026-12-22

Status: Active
Completed:

## Current Status

Design proposed against Durin `bb60e352e` and promoted UE 5.8.0
(`++UE5+Release-5.8`, CL 53629095). Source comparison is complete.
Stage 0 is ready to start. The
[UE Post Process Material Alignment Plan](UEPostProcessMaterialAlignment.md#stage-6-evidence)
qualified six Engine materials in editor and cooked game on Windows Vulkan.
Exclusive GPU timing was waived for that handoff. No performance baseline
carries forward. Implementation and runtime qualification of the visualization
feature have not started. Stages 1 through 4 deliver
the interactive workflow. Stages 5 and 6 extend inspection and qualify
custom catalog entries. Stage 7 closes the plan.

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
- Mirror `Initialize`, `IsInitialized`, `GetMaterial(FName)`,
  `GetMaterialDisplayName(FName)`, `GetMaterialDefaultDisplayName()`,
  `GetMaterialApplyAutoExposure(FName)`, `GetMaterialEnableOnMobile(FName)`,
  `IterateOverAvailableMaterials`, `GetOverviewMaterials`
  and `GetVisualizationTargetConsoleCommandName()` using Durin types.
  Use `GetRecord(FName)` for existence. A native record has no material.
  Keep `SetCurrentOverviewMaterialNames` and
  `IsDifferentToCurrentOverviewMaterialNames` on the parsed-list cache.
  Use the same enumeration for editor commands and name validation.
  Avoid a second Renderer registry.
- In [SceneView.h](../../Engine/Source/Runtime/Engine/Public/SceneView.h),
  carry the equivalent of `EngineShowFlags.VisualizeBuffer` as
  `bVisualizeBuffer` and `FName CurrentBufferVisualizationMode` in per-view
  settings. Keep the Lit/Unlit and raster settings intact. Do not add a
  third lighting path. The UE `VMI_VisualizeBuffer` equivalent is the
  editor's active display choice.
- Engine prepares the equivalent of `ConfigureBufferVisualizationSettings`
  before submission. Copy only resolved target IDs, ordered slots, display
  policy and counted immutable material snapshots to the view. RenderCore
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

1. Resolve the requested set before `BuildSceneViewRequirements` in
   `SceneRenderPreparation.cpp`. Union dependencies once per view.
   Preserve the old family options as a compatibility input for tests.
   When both are present the explicit view owns display. Keep separately
   requested qualification outputs accessible through their original hooks.
2. Keep `FVisualizeBufferContext` local to a view and graph. Store the
   single `Buffer`, indexed `OverviewBuffers` and requested capture outputs
   as [FScreenPassTexture](../../Engine/Source/Runtime/Renderer/Private/Renderers/ScreenPassTexture.h)
   values. Deduplicate identical target, location and format requests.
   Feature code declares exact RDG reads and produces its own result.
   Capture the emissive seed before lighting mutates SceneColor.
3. In Renderer private `PostProcessVisualizeBuffer.{h,cpp}`, implement
   `GetActiveBufferVisualizationMaterial`, `IsVisualizeGBufferEnabled`,
   `IsVisualizeGBufferOverviewEnabled`,
   `AddVisualizeBufferMaterialPass`, `AddVisualizeGBufferPass` and
   `AddVisualizeBufferPass` using Durin graph, view and command types.
   Rename the existing GBuffer-only `AddVisualizeGBufferPass` to a private
   channel producer before assigning the UE name to final orchestration.
   At each supported blendable location, follow UE's `ApplyPostProcessMaterials`
   order. Invoke `AddVisualizeBufferMaterialPass` before the ordinary chain,
   even when that chain is empty. Match the asset's `BlendableLocation`.
   Copy `FPostProcessMaterialInputs` for each material, clear any production
   override, set `bAllowSceneColorInputAsOutput = false` and call the shared
   `AddPostProcessMaterialPass`. Store the result in the context. Never
   feed a tile into another tile or into `AddPostProcessMaterialChain`.
   Preserve the view's active rect and select float output for raw captures.
4. Integrate with [PostProcessRendering.cpp](../../Engine/Source/Runtime/Renderer/Private/Renderers/PostProcessRendering.cpp).
   Preserve production material, history and capture inputs. Select display
   once, after normal display processing for the overview. Supply a separate
   output or a safe final viewport target. Keep the underlying scene for
   gaps. Preserve the existing pre-display extension contract for legacy
   reads and document where final tile capture occurs.
5. Define `FVisualizeBufferInputs` with scene color, optional output and
   ordered `FVisualizeBufferTile` values containing input rect, label,
   selection and conversion policy. Use view-relative UVs and clamp to each
   active rect. Run display transfer exactly once. Data views bypass exposure,
   bloom, creative tone mapping and FXAA. HDR color views use a documented
   exposure and display transform. Durin currently has manual ExposureEV.
   Never imply automatic adaptation from UE's `ApplyAutoExposure` metadata.
6. Missing channels retain the existing magenta diagnostic with a reason.
   Preparation failure retains the eligible scene input with a diagnostic
   counter and visible warning. Isolate a failing overview slot. Keep
   disabled views free of visualization draws, texture allocations,
   readbacks and extra retained scene resources.

### Target mapping

Use [GBuffer encoding](../Runtime/Rendering/Pipeline/GBuffer.md#record-encoding)
and the shared [decode shader](../../Engine/Shaders/Slang/Material/GBufferDecode.slang).
The names in the first column are stable request keys. Register the six
[prerequisite assets](../Runtime/Rendering/Materials/MaterialSceneInputs.md#independent-inspection-materials)
from `/Engine/BufferVisualization/M_PP_<Key>` under their names without the
`M_PP_` prefix. Retain the same pre-bloom inputs for every draw and set
`bAllowSceneColorInputAsOutput = false`. Author
further expressible channels as materials using the same semantic nodes.
Native producers are reserved for early snapshots, isolated lighting, AO
intermediates and exact legacy diagnostics that the material API cannot
express. Do not duplicate semantic decode in a visualization shader.

| Target | Source and display rule |
| --- | --- |
| `BaseColor`, `MaterialAO` | Decoded material RGB and scalar A respectively. Keep material AO distinct from screen-space AO. |
| `Metallic`, `Specular`, `Roughness` | Decode independent grayscale values. Preserve exact default Specular 0.5 and effective perceptual roughness. |
| `WorldNormal`, `GeometricNormal` | Decode shading and geometric octahedral pairs and map signed world XYZ to RGB with 0.5 scale and bias. |
| `ShadingModel`, `ModelData` | Mask model bits before palette lookup. Identify no receiver separately. Read custom data only for ClearCoat. |
| `SceneDepth`, `SceneDepthWorldUnits`, `DeviceDepth` | Generic SceneDepth supplies linear view Z in world units. Only `M_PP_SceneDepth` divides by its display range. Inspect unscaled Z through SceneDepthWorldUnits. DeviceDepth alone shows raw D32. Label units, range and invalid values. |
| `Emissive`, `MaterialInputs` | Preserve base-pass color timing and the existing combined-material diagnostic. |
| `SceneColor`, `FinalImage` | Read PostProcessInput0 at the first HDR location for SceneColor. Never request PPI_SceneColor from a post-process material. Capture FinalImage after the ordinary chain and before visualization or editor labels. |
| `PreTonemapHDRColor`, `PostTonemapHDRColor` | Use fixed inputs 2 and 3 at the after-tonemapping location. The latter precedes FXAA. Keep both separate from the evolving Input0. |
| `AmbientOcclusion`, `GTAORaw`, `GTAOConfidence`, `GTAOFiltered` | Final factor and existing intermediate GTAO products. Share AO work and preserve raw precision for inspection. |
| `DeferredDecodedMaterial`, `DeferredDirectional`, `DeferredLocal`, `DeferredEnvironment`, `DeferredEmissive`, `DeferredAlpha`, `DeferredFinal` | Isolated deferred outputs. Retain the [lighting contract](../Runtime/Rendering/Features/DeferredDirectionalLighting.md) and never overwrite production lighting. |
| `Material`, `Surface`, `Flags`, `ViewPosition`, `ReconstructionError` | Durin diagnostics from [GBufferDebug.slang](../../Engine/Shaders/Slang/GBufferDebug.slang). Map legacy ShadingNormal and Depth to WorldNormal and DeviceDepth. |

Use this initial Overview order, preserving UE positions for common channels.
The final AO slot becomes available in Stage 4. A blank is an intentional gap.

| Column 1 | Column 2 | Column 3 | Column 4 |
| --- | --- | --- | --- |
| BaseColor | Specular | MaterialAO | WorldNormal |
| Emissive | GeometricNormal | ModelData | Flags |
| SceneColor | AmbientOcclusion | FinalImage | |
| SceneDepth | Roughness | Metallic | ShadingModel |

## Implementation Stages

### Stage 0: Freeze reference cases and migration boundaries

Depends on completed [UE Post Process Material Alignment](UEPostProcessMaterialAlignment.md)
through Stage 6. Produce a reproducible baseline before changing shared headers.

- [ ] Record the prerequisite revision, tested backends, package identifiers,
  numeric tolerances and inspection depth range. Verify the six assets
  resolve and the shared pass supports independent evaluation. Reopen any
  missing prerequisite there before implementing the catalog.

- [ ] Inventory all three debug enums, family options, view settings, pre-display
  extensions and shader constants across Engine and Sandbox source and tests
  declared by `Durin.dworkspace`. Record the mapping for all 11 GBuffer,
  seven deferred and four AO values, including combinations used by tests.
- [ ] Trace the viewport controller, Engine configuration reader, material
  preparation, display encoding, capture and label drawing seams. Record the
  concrete owner for each. Resolve how the host accepts the two UE setting
  names and how packaged development assets are discovered.
- [ ] Capture Lit, Unlit, Forward wireframe, a deferred material chart and
  existing isolated outputs with fixed camera, time, exposure and resolution.
  Include clear background, masked geometry, ClearCoat, authored Specular,
  emissive and near/far geometry. Record output formats and tolerances.
- [ ] Gate on matching the baseline with visualization disabled and a written
  decision for any unsupported UE blend location, exposure or capture feature.
  Store the comparison and reproduction settings in Current Status.

### Stage 1: Register targets and resolve per-view requests

Depends on Stage 0. Deliver a headless target selection path for a single view.

- [ ] Implement Engine catalog, ordered enumeration, selection validation and
  snapshot publication. Cache parsed overview names by config revision.
  Cover duplicate keys, whitespace, empty slots, overflow and stale selections.
- [ ] Read `[Engine.BufferVisualizationMaterials]` entries with `Material`,
  `Name`, optional `Display` gate, `ApplyAutoExposure` default false and
  `EnableOnMobile` default true. Validate the post-process domain and
  supported location. Register all six delivered packages via configuration.
  Resolve the config key and material alias to the same selection.
- [ ] Add the Engine view fields and Renderer context. Exercise
  `M_PP_WorldNormal` and `M_PP_SceneDepth` through the shared material pass.
  Preserve legacy family behavior when no view request exists.
  Ensure a disabled sibling view never
  inherits another view's request.
- [ ] Gate on CPU state-transition tests and a two-view render with distinct
  rectangles and selections, including a disabled sibling. Verify a normal
  frame has no extra RDG outputs or passes.

### Stage 2: Ship single-target inspection in LevelEditor

Depends on Stage 1. Deliver named GBuffer, depth and scene views.

- [ ] Expose all six registered materials. Add material graphs for Specular,
  GeometricNormal, ShadingModel, SceneDepthWorldUnits, DeviceDepth and the
  scene color inputs. Preserve the existing early emissive capture in
  `GBufferRendering.cpp` and exact legacy diagnostics. Compare linear depth
  with DeviceDepth at two clip ranges and the same view-space distance.
- [ ] Replace competing interactive display branches with one resolved
  result. Verify exposure, post-process materials, overlays and diagnostics
  cannot unexpectedly replace the requested target. Preserve legacy failure
  counters and raw readbacks.
- [ ] Extend [ViewportPresentation.cpp](../../Engine/Source/Editor/LevelEditor/Private/Viewport/ViewportPresentation.cpp)
  with a Buffer Visualization submenu, active label, checked action, return
  action and unavailable reason. Enable Overview when Stage 3 lands.
  Keep asset previews and PIE independent of the Level viewport selection.
- [ ] Gate on material-chart pixel comparisons, two exposure values, invalid
  depth, missing Forward attachments, failed preparation, resize and repeated
  Lit/Unlit/wireframe transitions. Verify output and original mode on exit.

### Stage 3: Compose the four-by-four Overview

Depends on Stage 2. Deliver a stable tile grid from one submitted scene.

- [ ] Build slot dependencies before pass creation. Reuse repeated targets,
  preserve gaps and crop to the active rect. Start with UE's half then quarter
  downsampling. Schedule reduction after each result to limit full-size
  lifetimes. Keep raw resources only for explicit capture consumers.
- [ ] Implement `PostProcessVisualizeBuffer.slang`, tile borders, labels
  and selected-slot highlighting. Use shared layout math for drawing and hit
  testing. Double-click a valid tile to isolate it and provide a return to
  the same Overview. Handle odd extents, nonzero origins and tiny views.
- [ ] Gate on all 16 positions, an empty list, holes, duplicates, overflow,
  unavailable and failed tiles. Compare tile interiors against the same
  filtered single-target results. Confirm one geometry submission, no
  cross-view sampling and no readback for ordinary display.

### Stage 4: Integrate deferred lighting and GTAO

Depends on Stage 3. Deliver simultaneous feature views without changing the
meaning of existing isolated qualification modes.

- [ ] Replace the single interactive isolated-output assumption in
  `SceneRenderer.cpp` and `DeferredLighting.cpp` with per-request results.
  Share prepared lighting inputs. Schedule distinct isolated evaluations
  only where a requested component requires one. Preserve local-light and
  shadow requirements for each component.
- [ ] Register an AmbientOcclusion material using the prerequisite's final
  AO semantic. Publish requested intermediates from `AmbientOcclusionRendering.cpp`
  before their last use. Keep existing diagnostic opt-in behavior explicit.
  Avoid rerunning GTAO per tile or feeding diagnostic factors into production.
- [ ] Test simultaneous Raw, Filtered, FinalFactor, Directional, Local and
  Final alongside GBuffer channels. Verify AO-off, unsupported routes and
  shadow or cloud diagnostic conflicts. The active buffer selection owns
  display and leaving it restores the prior feature state.
- [ ] Gate on parity with all 22 legacy outputs at their original observation
  points and unchanged production SceneColor and history for the same scene.
  Retire duplicate interactive selection code. Keep only adapters needed by
  actual legacy consumers.

### Stage 5: Inspect pixels and export selected results

Depends on Stage 4. Deliver explicit inspection and capture without continuous
GPU synchronization.

- [ ] Map a viewport or tile coordinate to its source view pixel. Show name,
  coordinates, units, raw decoded value and display range. Keep range edits
  local to the view and reset them on request. Exclude labels and borders.
- [ ] Add explicit single and ordered multi-target capture using the same
  evaluation context. Separate display PNG from linear float output using
  supported codecs. Mirror `IsVisualizeGBufferDumpToFileEnabled` and
  `IsVisualizeGBufferDumpToPipeEnabled` for file and in-memory consumers.
  Use bounded asynchronous readback, frame and view
  identity, collision-safe filenames and completion or error reporting.
- [ ] Gate on known values, matching frame IDs, repeated capture, cancellation,
  viewport destruction, resize and write failure. Verify raw data precedes
  downsampling and display transfer. An idle inspector queues no copies.

### Stage 6: Qualify custom visualization entries and reload

Depends on Stage 5. Prove that a project can extend the Engine catalog
using the same registration and execution path as the six built-in assets.

- [ ] Register a project material combining two decoded channels, with a
  config key different from the asset name. Verify key and alias selection,
  display gating, stable slot order and cook discovery from configuration.
- [ ] Compare single, Overview and export against the shared pass's isolated
  result. Verify data views bypass creative transforms and display-referred
  materials receive no second transfer. Check 32-bit capture precision.
- [ ] Run materials at supported pre/post display locations with independent
  inputs. Test missing packages, compilation failures, replacement during
  queued rendering, reload and shutdown. Keep a failed record isolated.
- [ ] Gate on adding a named material without editing C++ menu or dispatch,
  matching reference pixels in both single and Overview modes,
  and loading the same asset in a cooked development build. Remove redundant
  native paths only after their remaining consumers and parity are verified.

### Stage 7: Qualify integration and publish contracts

Depends on Stages 1 through 6. Deliver final evidence and durable documentation.

- [ ] Follow the [build workflow](../Agents/BuildAndRun.md) and
  [test workflow](../Agents/Testing.md). Cover ViewportTests for view
  values, EngineTests for renderer and material readbacks including
  `GBufferQualificationTests.cpp`, affected shader tests, DurinEditor and
  the Engine and Sandbox consumers found in Stage 0. Use the repository
  broad-build rule if shared header impact cannot be bounded.
- [ ] Exercise the editor and cooked development paths on the primary
  supported backend. Qualify affected shader permutations on other supported
  backends or record outstanding platform gates. Check release configurations
  exclude development-only controls and avoid loading debug assets by default.
- [ ] Measure disabled, single, default Overview and mixed lighting/AO
  Overview with identical camera, scene and settings at 1920x1080, 30 warm-up
  and 120 measured frames. Report CPU/GPU median and p95, pass and draw
  counts, transient peak, retained bytes and readback count. Compare disabled
  against baseline run-to-run variance. Investigate any extra disabled work,
  duplicate geometry, unbounded allocations or growth across toggles.
- [ ] Record revision, selections, settings, tolerances, comparison results,
  artifact locations and remaining gates in Current Status. Keep raw samples
  under ignored `Build/` or retrievable CI storage. Apply the
  [result reuse policy](../Agents/Testing.md#choose-execution).
- [ ] Publish runtime ownership and display rules under Runtime/Rendering,
  viewport behavior under Editor/Guides and update existing GBuffer and
  deferred references. Validate documentation and close only after all
  required gates pass under the [plan lifecycle](AGENTS.md#status-maintenance).

# Mona Retained Editor UI Roadmap

Summary: Migrate existing editor workflows to Mona one panel at a time, make the retained workspace the default and retire each superseded ImGui implementation.

Last reviewed: 2026-12-28

Status: Active
Completed:

## Current Status

[M2 Editor Workspace](../Plans/Archive/2026-12/MonaEditorWorkspace.md) closed its functional scope on 2026-12-26. Mona now owns the Level workspace. Material, material instance and function editors now open native Mona windows. The owner deferred [integrated Release qualification](#p2-window-acceptance) to a suitable host.

[M3 Content Browser](../Plans/Archive/2026-12/MonaContentBrowser.md) closed on 2026-12-26 with owner approval for the Windows Mona default. M6 retired the ImGui browser with [M3 qualification](#deferred-m3-qualification) still pending. [Mona Slate Invalidation](../Plans/Archive/2026-12/MonaSlateInvalidation.md) passed [Stage 6](../Plans/Archive/2026-12/MonaSlateInvalidation.md#stage-6-evidence) on 2026-12-27. The rendering prerequisite for M4 is satisfied. [M4.1](../Plans/Archive/2026-12/MonaSharedToolsAndAssetEditors.md#stage-1-evidence) delivered opt-in Console and Activity History in `273116fa5`.

[M4.2](../Plans/Archive/2026-12/MonaMacOSWorkspace.md#stage-1-evidence) closed with the macOS Metal pilot and preserved Windows startup policy. [M4.3](../Plans/Archive/2026-12/MonaMacOSWorkspace.md#stage-3-evidence) adopted common defaults and retired ImGui Activity History. The owner waived the Windows replay for this plan. [M4.4](../Plans/Archive/2026-12/MonaSharedToolsAndAssetEditors.md#stage-7-evidence) completed macOS integration after rebase. The owner skipped the Windows replay. [M5](#m5-material-migration) closed after the macOS active canvas comparison. The owner waived Windows recovery for M5.

[M6](#m6-dependency-audit) closed on 2026-12-28 at `99a3ac738`. All production editor workflows and the shared shell have retired their immediate implementations. The [migration freeze](#feature-freeze) has ended for those workflows. The roadmap remains active for [M2 Release measurements](#p2-window-acceptance), [M3 qualification](#deferred-m3-qualification) and [remaining host checks](#remaining-panel-checks).

The owner waived Stage 5 of [surface rendering performance](../Plans/Archive/2026-12/MonaSurfaceRenderingPerformance.md). That decision applies only to the Debug rendering plan. The [supplementary measurements](../Plans/Archive/2026-12/MonaSurfaceRenderingPerformance.md#stage-5-evidence) separate first selection from steady scrolling.

The [first roadmap](Archive/2026-12/MonaRetainedUI.md) closed with adoption on hold. The [deferred acceptance checks](../Plans/Archive/2026-12/MonaPilotAcceptance.md#deferred-acceptance) still govern Details qualification and game HUD adoption. Migration is the long-term editor goal. A hold keeps the affected surface opt-in and blocks dependent rollout until the owning plan records the fix and passing evidence.

## Outcome

Users can edit levels and assets in a retained workspace without an ImGui dependency on those workflows. Preserve the world, selection and undo history across supported transitions. Retire duplicate implementations as their replacements prove reliable.

## Feature freeze

The freeze applies throughout this program. Lift it for a workflow once its immediate implementation is retired. Shared shell changes remain subject to the freeze until their own migration is complete.

- Defer new editor-facing features on either UI, new ImGui panels, substantial legacy extensions and new ImGui framework work. Keep the existing workflow as the scope of each migration.
- Continue critical fixes, engine and editor domain work, shared command extraction, compatibility fixes and interaction changes needed for migration. Keep temporary diagnostics isolated from production workflows.
- Let the active panel demonstrate missing Mona capabilities. Implement reusable widget behavior in Mona and editor-specific controls in editor modules. Defer speculative controls, a common ImGui/Mona widget API and unrelated game UI authoring.
- M2.5 can change retained presentation and interaction feedback for existing workflows. Keep the immediate control available for comparison. Leave new domain commands, new legacy features and the default switch outside visual work.
- Concentrate implementation on one major panel at a time. Overlap only when integration requires another surface. A completed pilot may await its workspace while the next dependency migrates.

## Milestones

### M0 — World Outliner

Pilot complete. The retained companion shares selection, commands and transactions with the docked Outliner.

- [x] P0: [Retained World Outliner](../Plans/Archive/2026-12/MonaRetainedWorldOutliner.md). Completed 2026-12-25 with browsing, search, shared selection, focus, read-only PIE inspection, bounded rows, teardown, manual review and panel CPU evidence. Both native timing runs belong to P2.
- [x] Between P0 and P1: [Mona Virtualized Widget Lifecycle](../Plans/Archive/2026-12/MonaVirtualizedWidgetLifecycle.md). Completed 2026-12-25 with bounded row reuse, deferred Stages 2 and 3 and the Release regression handoff.
- [x] P1: [Mona Outliner Editing](../Plans/Archive/2026-12/MonaOutlinerEditing.md). Completed 2026-12-25 with shared edit commands, transactions, validated hierarchy drops, owner review and [Release replay](../Plans/Archive/2026-12/MonaOutlinerEditing.md#release-browsing-replay). The combined window repeat is the first P2 gate.
- [x] P2: [Mona Editor Panel Acceptance](../Plans/Archive/2026-12/MonaEditorPanelAcceptance.md). Completed 2026-12-25 after the owner confirmed the fixes for parent activation and shared history shortcuts. M1 may start.

### P2 window acceptance

The owner accepted pilot performance on the current hosts. The uncapped mean frame gap was about 2% in both measured scenes. One [repeated-scroll p95 observation](../Plans/Archive/2026-12/MonaEditorPanelAcceptance.md#pair-review-before-rescoring) remains unresolved. No further tuning is scheduled.

- [ ] **Deferred M2 Release qualification.** When a stable host is available, run the [Stage 7 comparison](../Plans/Archive/2026-12/MonaEditorWorkspace.md#stage-7-measure-and-adopt-the-workspace) against the original [budgets](../Plans/Archive/2026-12/MonaEditorPanelAcceptance.md#measurement-contract). Preserve the M2 layout with M3 closed, record the tested revision and host state, and publish raw paths, scores and any regressions here. Revisit the [scroll and range-selection observations](../Plans/Archive/2026-12/MonaVirtualizedWidgetLifecycle.md#stage-4-evidence).

The fallback views have retired. Use the [last Level shell revision](#remaining-panel-checks) for the historical comparison. Release qualification remains open until the measurements are recorded.

### M1–M6 — Editor migration order

- [x] M1 — Details and Property Editor. The [Mona Details Migration plan](../Plans/Archive/2026-12/MonaDetailsMigration.md) closed on 2026-12-26. Release Sandbox verified the menu, independent component selection, matching edits, cancellation, external refresh, undo/redo, PIE and ImGui fallback.
- [x] M2 rendering prerequisite — [Mona Surface Rendering Performance](../Plans/Archive/2026-12/MonaSurfaceRenderingPerformance.md). The owner accepted Stage 4 submission savings and waived the remaining Debug comparison and parity sweep.
- [x] M2 — [Editor Workspace](../Plans/Archive/2026-12/MonaEditorWorkspace.md). The default Level shell, Outliner, Details and viewport passed functional rollout and rollback checks. The [panel handoff](../Plans/Archive/2026-12/MonaEditorWorkspace.md#panel-handoff) records fallback users and retirement checks.
- [x] M2.5 — [Editor Visual Foundation](../Plans/Archive/2026-12/MonaEditorVisualFoundation.md). Applied independent styling, drawing, typography and icons to the Level shell and three panels. The owner accepted the visual baseline and requested no old build. Existing captures provide the visual comparison. Repeated Release runs establish current costs and resource lifetimes only. The matched Release comparison remains deferred.
- [x] M3 — [Content Browser](../Plans/Archive/2026-12/MonaContentBrowser.md). Adopted the retained browser in the Windows Mona workspace. Real-host checks moved below by owner decision.
- [x] M4 rendering prerequisite — [Mona Slate Invalidation](../Plans/Archive/2026-12/MonaSlateInvalidation.md). Verified local repaint, geometry reuse, input and presentation against full rebuild. The Details assembly and cache budgets passed.
- [x] M4.1 — [Shared tools foundation](../Plans/Archive/2026-12/MonaSharedToolsAndAssetEditors.md#stage-1-evidence). Inventory complete and both utility presenters available for integration. Default adoption moves to M4.3.
- [x] M4.2 — [macOS Mona workspace](../Plans/Archive/2026-12/MonaMacOSWorkspace.md#stage-1-evidence). Verified opt-in project startup on Metal and preserved Windows default and rollback behavior.
- [x] M4.3 — [Common defaults and first retirements](../Plans/Archive/2026-12/MonaMacOSWorkspace.md#stage-3-evidence). Both platforms select Mona for projects. Both hosts open the same Activity History window. Forced ImGui startup was removed at the owner's request.
- [x] M4.4 — [Shared tools and asset editors](../Plans/Archive/2026-12/MonaSharedToolsAndAssetEditors.md#stage-7-evidence). Verified Console, browser, native editors and settings alongside the immediate Material Editor, including live switches, cancellation, restart and layout recovery.
- [x] M5 — [Material Editor and complex tools](#m5-material-migration). Mona owns the production material editing entry points. Verified graph editing, navigation, selection, history, previews, property changes, save and reopen.
- [x] M6 — [Legacy cleanup](#m6-dependency-audit). Retired the remaining shell, panel, input and rendering adapters. Verified production startup and restart without the optional ImGui backend.

### Deferred M3 qualification

The owner deferred these checks on 2026-12-26. They do not block M4. Record the revision, environment, results and artifacts here before roadmap closure. Use `3b9e6796b` for the last ImGui browser and its replay harness. Follow the [M3 comparison protocol](../Plans/Archive/2026-12/MonaContentBrowser.md#comparison-and-exit-criteria).

- [ ] On Windows compare Mona with `DURIN_MONA_CONTENT_BROWSER=0` on the pre-retirement revision. Exercise startup, Ctrl+Space in both windows and text fields, menu and status routes, search focus and dismissal, Details reveal, picker assignment and undo. Dock, restart, recover a corrupt disposable profile, switch live in both directions and check hidden dialogs and shutdown. Check native picker cancellation, feature dialog stacking and live PIE policy. Confirm one body, preserved state and independent layouts.
- [ ] Drag across mixed-DPI displays from drawer and dock to Details and the Level image. Check capture, hover, image coordinates, Escape, explicit close, delayed dismissal and one placement undo without a file move. Inspect rendered asset and image previews, transparency, reimport during scroll and GPU release after close.
- [ ] Repeat matched closed, ImGui and retained runs on a stable rendering host. Capture cold open, first correct present and first thumbnail, scrolling, selection, search, refresh during navigation and repeated close. Publish CPU, latency, memory, residency and request counts against the [P2 allowances](../Plans/Archive/2026-12/MonaEditorPanelAcceptance.md#measurement-contract). Investigate regressions before closure.

## M5 material migration

MaterialEditor owns the [Mona graph and inspector](../Editor/Architecture/Materials/MaterialGraphCanvas.md)
and instance override controls. DurinEd owns native document presentation.
MainFrame removed the Editor Tools toolkit drawing loop, viewport close policy
and standalone focus redirect. The last immediate host revision is `881f0a46b`.

macOS arm64 Debug checks cover material and function graph input, history,
publication and preview lifetime, instance override submission and package
replacement. A Sandbox copy restored the three windows on Metal. Dispatching
each auxiliary view family fixed a command-buffer allocation stall during the
combined run. Each asset surface recorded 110 frames at 2560 × 1640 on the test display.
All three entries persisted on exit with zero live Mona surface buffers.

The canvas now supports node and pin context actions and searchable creation
from the background or either end of a wire. Material and function tests cover
menu routing, cancellation, creation and undo.

[Selected expression details](../Editor/Architecture/Materials/MaterialGraphCanvas.md#selected-expression-details)
now cover texture and scene reads, parameters, attributes, functions, collections,
static booleans and custom data. macOS Debug tests cover node controls and
sampling changes across draft edits, history, save and package reload.
[Inline node thumbnails](../Editor/Architecture/Materials/MaterialGraphCanvas.md#inline-node-thumbnails)
use the shared pool for visible 2D and cube parameters. macOS Debug tests
cover clipping, shared references, zoom, overview and RGB swatches.
[Interactive previews](../Editor/Architecture/Materials/MaterialEditorLifecycle.md#preview-resources)
share orbit, pan and framing with the static mesh viewport. Material and
instance parameter drags use temporary dynamic overrides until release.
macOS tests exercise Mona input, visibility, framing and compiled scalar
and vector overrides.

The ImGui canvas, input and Details adapters and reflected preview proxy
retired together. The last revision containing those adapters was
`0b8360f35`. Material, function and instance assets use Mona toolkits.
Parameter collections use the Mona Details toolkit. MaterialEditor has no
direct MonaImGui dependency or imported ImGui symbols. See the [M6 audit](#m6-dependency-audit)
for the remaining editor dependencies.

Seven macOS arm64 Debug targets passed after retirement. Interaction tests
drive Mona controls. Persistence tests verify that shared parameter defaults
retain the shader map across edit and history replay. The isolated Metal
restart restored all three asset windows at 2560 × 1640, recorded 110 frames
each, preserved their session entries and released all surface buffers.
Median recording time across the 330 asset samples was 0.061 ms against
0.062 ms before removal. Both runs reported a stale Water plugin inventory.
This idle comparison does not measure active graph gestures.

The owner retired the ImGui `Measure source size` popup without a Mona
replacement and waived Windows recovery for M5.

### Active canvas comparison

On 2026-12-28 the full `MaterialEditorInteractionTests` target passed on
Apple M4, macOS arm64 Debug, with production code at `1607fd41f`. To repeat
the CPU comparison, run the following three times with distinct report names.

```sh
DURIN_TEST_KEEP_WORK=1 DURIN_MATERIAL_GRAPH_TIMINGS=1 ./DevTool test MaterialEditorInteractionTests '*ActiveCanvasRepaints*' --report Build/MonaMaterial/canvas1.xml
```

Each report identifies a test work directory containing `ActiveMaterialGraph`.
Copies of the six raw CSVs and `summary.csv` are under
`Build/MonaMaterial/active-canvas/`. Each 1100 × 700 scale-1 widget root
starts with one connected pair of expressions, then repeats with an 8 × 8
grid of pairs. Each run discards 16 warm-up updates per gesture and records
128. The table gives pooled median / nearest-rank p95 in microseconds for
384 updates per cell, from input dispatch through graph refresh and Mona
paint list update. Drag samples cover pointer motion before release.
The fixture excludes native event delivery, inspectors, preview rendering,
GPU submission and display latency.

| Gesture | Material, 2 | Material, 128 | Function, 2 | Function, 128 |
| --- | ---: | ---: | ---: | ---: |
| Pan | 10.5 / 10.9 | 94.9 / 109.6 | 10.3 / 10.8 | 93.3 / 107.6 |
| Move node | 12.4 / 12.9 | 123.7 / 130.5 | 12.2 / 12.6 | 123.3 / 132.2 |
| Drag wire | 12.2 / 12.6 | 124.3 / 134.1 | 12.9 / 13.3 | 123.2 / 134.9 |
| Marquee | 11.4 / 11.9 | 121.9 / 130.9 | 12.2 / 12.8 | 121.4 / 131.2 |
| Zoom | 9.7 / 11.9 | 103.4 / 113.7 | 9.6 / 10.0 | 103.1 / 110.4 |
| Overview pan | — | 219.6 / 240.4 | — | 236.5 / 253.4 |

Idle updates painted zero widgets. Every gesture sample repainted. Overview
panning had the highest cost. On the function graph its median update spent
234.6 µs in the widget root, 1.7 µs dispatching input and 0.2 µs refreshing
the graph. These observations establish a local baseline without a timing
threshold.

## M6 dependency audit

### Closure evidence

At `99a3ac738`, the macOS arm64 Debug editor build and 21 distinct native
test targets passed. Eight input, widget and workspace targets from the
unchanged build are recorded in `Build/MonaM6/debug-boundary.xml`. Thirteen
additional targets exercised editor tools, asset editors, imports, browser
workflows, material editing, rendering and thumbnails in `Build/MonaM6/close.xml`.
The [module boundary check](../../CMake/Tests/MonaModuleBoundaryTests.cmake)
passed. Only `MonaImGuiTests` links the optional module. Its
[debug host contract](../Runtime/Application/RuntimeLifecycle.md#frame-lifecycle)
covers input, rendering and teardown. Shader qualification tests consume
the shared source independently.

The isolated Sandbox retained the module descriptor referenced by
`Engine.dproject`. Omitting that metadata in an initial trial made plugin
discovery skip Water. That trial was excluded. Both accepted runs omitted
the MonaImGui library, implementation, themes and ImGui shader source.
The editor and 47 module libraries had no ImGui linkage. Dynamic loader
logs confirmed that neither run loaded ImGui. Water, WaterEditor, MainFrame,
LevelEditor, ContentBrowser and the material, mesh and texture editors loaded.

Both runs opened `/Game/Levels/GrayboxStage15` on Metal with
`--exit-after-ticks=120`, `DYLD_PRINT_LIBRARIES=1` and a separate
`DURIN_MONA_REVIEW` CSV per run. The first used a fresh profile. On restart,
the Level split of 0.68 changed the scene width from 2,911 to 2,605 pixels.
The damaged host layout fell back to defaults and the original file survived
unchanged. Workspace and browser settings matched the first exit.
`DURIN_MONA_SAMPLE=verify` confirmed native, modal and scene presentation
on restart. Each run recorded 122 primary surface samples with draws,
exited successfully and reported zero live surface buffers. Logs, CSVs
and fixture profiles are under `Build/MonaM6/99a3ac738/` as `baseline`
and `restart` evidence. These are functional checks only.

### Retirement history

The 2026-12-28 audit covered Engine and Sandbox sources, plugins, native
tests, module declarations and the macOS arm64 Debug editor link graph.
No production module imports MonaImGui. No editor public header or shared
PCH includes an ImGui header. The editor project registers MonaImGui as
an independent target excluded from the default build for the remaining
native tests.

The Editor Tools host retired after `302e4f54e`. MainFrame reuses the startup
window and routes recent assets, open editors and layout resets through
[workspace menus](../../Engine/Source/Editor/MainFrame/Private/Workspace/WorkspaceBars.cpp).
EditorStyle receives appearance changes. The retained status bar and toasts
present feedback. Launch no longer initializes or shuts down an immediate backend.
Source image and asset thumbnails publish texture references directly to Mona.

The macOS Debug build and 16 native targets passed. All 51 module declarations
and 46 linked module libraries had zero direct consumers of MonaImGui.
The 36 libraries reachable from MainFrame and Launch were free of ImGui linkage.
`EditorShellTests`, `EditorHostToolTests` and `ExternalToolTests` also compile
and link without it. `MonaImGuiTests` owns the backend style and draw tests.
The [closure run](#closure-evidence) subsequently verified native macOS startup.

After `5149d46e2`, `FTexturePreview` exposes its filtered texture directly.
`MViewport` submits a weak display source through the [retained image path](../Runtime/Rendering/Pipeline/ViewportRendering.md#retained-image-lifetime).
The external texture registry, deferred unregister queue, viewport observer map and fake
thumbnail backend retired together. The five material targets dropped their
unused MonaImGui links.
The macOS arm64 Debug build and 14 native test targets passed. The viewport
tests cover source replacement and expiration, density changes on cached paint,
and offscreen scene demand through the retained batcher. `MaterialQualificationTests`
was built for link validation only. The Windows Vulkan preview cases remain unrun.

The last ImGui Outliner and Details comparison fixtures retired after
`df30e803f`. `ViewportTests` drives the retained Outliner, typed drag operations
and Play shortcuts through Mona. The legacy drag snapshot and immediate
command adapter have no remaining consumers. `MonaImGuiTests` owns the
[cursor, input and window destruction tests](../../Engine/Tests/Native/EngineTests/Private/MonaImGuiBackendTests.cpp).
On macOS arm64 Debug, `ViewportTests`, `MonaImGuiTests`, `MonaViewportTests`
and `EditorShellTests` passed. All 44 viewport compile blocks excluded ImGui,
`nm -u` found no imported ImGui symbols, and the 25 reachable libraries had
no ImGui linkage. Only `MonaImGuiTests` links MonaImGui in the native test graph.

After `833c5eb6f`, MonaCore has no UI backend registry. Mona windows no
longer dispatch immediate callbacks, and Launch only prepares and submits
retained surfaces around scene submission. [MonaImGui](../Runtime/Application/RuntimeLifecycle.md#frame-lifecycle)
owns its optional frame entry points and context. Window event routing
remains independent of frame ownership. Only Core is a public module
dependency of MonaImGui.

The macOS arm64 Debug build passed. Seven native targets passed outside
the sandbox with Cocoa event access. The editor and 47 other module libraries
had no ImGui linkage. MonaCore, Mona and Launch had no global symbols for
the retired registry or callbacks. Only `MonaImGuiTests` linked MonaImGui.

After `347ae7eb2`, Mona owns the gameplay event sink and MonaCore owns
widget gestures. Drag tests use source widgets and shared sessions. The
global UI input slot, external drag bridge and immediate presentation
measurements retired. [MonaImGui](../Runtime/Application/RuntimeLifecycle.md#frame-lifecycle)
is an explicit debug module excluded from the default build. Its only
linked consumer is `MonaImGuiTests`. Shader qualification fixtures share
source without loading the module.

The macOS arm64 Debug build, eight native targets, module boundary check
and 15 review tool tests passed. The 51 Engine and Sandbox module
descriptors had no downstream dependency on MonaImGui. The editor and
47 other module libraries had no ImGui linkage. The optional library no
longer imports retained presentation receipts or review instrumentation.

The immediate toolkit draw loop, tab manager, panel registrations, dock
templates, initial tab placement and viewport close policies retired after `ada800282`, along with
their test adapters. Native toolkits refresh on tick and retain their own
window close and command routing. The backend forwards close requests for
ImGui-owned viewports. EditorOperationTests and AssetEditorFamilyTests no
longer link MonaImGui directly.

Font Awesome glyphs used by asset definitions and thumbnail badges now live
in [EditorStyle](../../Engine/Source/Editor/EditorStyle/Public/Icons/FontAwesomeIcons.h).
TextureEditor and StaticMeshEditor import EditorStyle privately. MaterialEditor
needs no glyph header. DurinEd owns property interaction state. Tests drawing immediate controls link their
backend directly. The texture first-frame test mounts a Mona widget root.

`./DevTool build all` covered Sandbox and WaterEditor. All 16 selected
targets passed, including property and asset editor tests, editor shell and
host tools, viewport, Content Browser, texture thumbnails, static meshes,
editor rendering, material input, persistence, functions and scenes.
The 51 module declarations and `otool -L` on 46 linked module libraries
agreed on the four direct consumers at that point. The shared DurinEd PCH, LevelEditor, AssetTools,
ContentBrowserData, native asset editors, WaterEditor and Sandbox compiled
without the MonaImGui include path.

LevelEditor now reads grid, selection, gizmo and component visualizer colors
and pixel scale from [EditorStyle](../Editor/Design/MonaEditorStyle.md#theme-configuration).
The two editor palettes are independent of the immediate host. The macOS
Debug build and seven targets covered style publication, viewport updates,
host tools, property views, detail customizations, browser and rendering.

The immediate LevelEditor detail rows retired after `832901efc`. Sky light,
material slot, cloud and spline customizations use [Mona Details](../Editor/Architecture/LevelEditing/LevelEditorDetails.md).
All 61 LevelEditor
compile blocks excluded MonaImGui. Neither `otool -L` nor `nm -u` found an
ImGui library or symbol in LevelEditor. The macOS Debug build and seven
targets passed, including both static mesh targets that compile the slot model
directly. Viewport tests use keyboard focus to verify recapture permissions
and spline controls and check that selection changes invalidate the old row.

The immediate DurinEd property view, detail panel, row drawers and MonaImGui
property table retired after `b1a9a71a2`. [Mona Details](../Editor/Architecture/PropertyEditing/PropertyDetailsViews.md)
uses shared property labels and the edit controller. Regression tests exercise
retained keyboard actions, numeric drags, undo and transaction handoff without
simulating immediate frames. The macOS Debug build and 17 test targets passed.
Neither `otool -L` nor `nm -u` found ImGui dependencies in AssetDetailCustomizationTests,
EditorPropertyTests, EditorObjectTests or SplineTests.

The immediate picker and inline slow task widget retired after `090fbe6e9`.
DurinEd owns catalog search, assignment and [Mona slow task dialogs](../Runtime/Core/SlowTasks.md).
The macOS Debug build
excluded MonaImGui from all 119 DurinEd compile blocks. Recursive `otool -L`
inspection found no MonaImGui dependency and `nm -u` found no ImGui imports.
The 51 module declarations and 46 linked libraries agree on the three
remaining direct consumers. All 13 regression targets passed, covering catalog
updates, picker assignment, slow task cancellation, deletion, scene import,
material editing, thumbnails and workspace commands.

The owner requested retirement of the ImGui Content Browser at M6.
The last revision with the opt-out and replay adapter was `3b9e6796b`.
[Content Browser](../Editor/Architecture/Assets/ContentBrowser.md#panel-and-presenter-lifetime)
now mounts once in the Mona host and shares its view between drawer and dock.
Extension dialogs run on the editor tick. The old layout switch, drag payloads,
view adapters and presenter-specific tests have been removed.

The macOS arm64 Debug build and 14 native test targets passed. ContentBrowser,
ContentBrowserWorkflowTests and EditorAssetWorkflowTests compiled without
MonaImGui headers or direct linkage. The 21 libraries reachable from
ContentBrowser, including itself, had no MonaImGui dependency. The CPU-only
`QualifyBrowserHosts` run produced 444 samples in `Build/MonaM6/browser.csv`
for 64 and 2,048 files with the browser closed, cold and warm. The grid
preserved its eight columns on all five reopens per visible case at 1100 × 800.
Remount now preserves the automatic split until the new width is available.
The [M3 host checks](#deferred-m3-qualification) remain open.

## Remaining panel checks

- [ ] On Windows verify startup and restart without the optional debug library
  and run the Windows-only `ThumbnailVulkanTests` publication and texture
  preview cases. Earlier Windows replay waivers apply only to their named
  stages. The macOS Metal run provides no Vulkan evidence.

[Activity History](../Plans/Archive/2026-12/MonaMacOSWorkspace.md#stage-3-evidence) retired at M4.3. The last working fallback revision was `04860e93e`.

The ImGui Level shell, viewport, Rendering Diagnostics, World Outliner and Details retired together. Last working revision: `b625215f1`. Mona owns [Level startup](../Editor/Architecture/Framework/WorkspaceFramework.md#level-workspace-startup). Keep the outstanding [M2 checks](#p2-window-acceptance) and shared property editors for other tools.

The ImGui Console and bottom drawer retired after `9dead871b`. MainFrame
routes both status bars and menus to the same [Mona Console](../../Engine/Source/Editor/MainFrame/Private/Panels/MConsole.cpp).
The session polls while hidden, and a failed window mount preserves the
drawer and session. The macOS Debug build and five test targets cover
draft transfer, Escape, hidden receipts, manual scroll, follow, filtering,
status commands and drawer focus restoration.

- [ ] Verify cross-display Console transfer on a native host. Compare burst,
  filter, manual scroll and follow against idle and hidden operation using
  the [matched budget](../Plans/Archive/2026-12/MonaSharedToolsAndAssetEditors.md#stage-0-replay-set).

## Panel adoption and retirement

Track each panel in its owning plan through the following states. Record the legacy entry point, shared model and commands, missing controls, comparison evidence and fallback. If a pilot closes before adoption, name the receiving workspace or integration plan in the handoff. That plan owns the remaining checks.

| State | Transition requirement |
| --- | --- |
| Legacy | Keep the existing default under the freeze. Inventory its commands, data, layout and callers before migration. |
| Migrating | Record existing behavior and identify performance risks. Share domain rules and transactions, then implement the retained view and its missing controls. |
| Pilot | Offer an opt-in surface with a tested recovery path. Verify behavior, failure paths and real-window interaction against the baseline. |
| Adopted | Require scoped parity, performance and lifecycle gates in the intended host. The owner approved the M2 and M3 Windows defaults with the specific deferrals recorded above. Verify recovery, layout recovery and access to dependent workflows. Record remaining fallback users and the retirement check in the owning plan. |
| Retired | Verify normal use and restart on the new default. Resolve blocking regressions and migrate remaining callers, saved layouts and fallback dependencies. Remove the old view, switch, obsolete adapters and redundant tests together. Retain shared behavior coverage and verify startup and layout recovery without the old path. |

Apply retirement per panel as soon as these conditions hold. Do not wait for M6. A legacy workspace that still needs the old panel counts as a fallback dependency. Preserve the fallback while that dependency exists. Once removed, record the last working revision and use version control for code rollback. Keep runtime layout recovery and access to unmigrated tools.

## Evidence and closure

Use automated checks for edits, cancellation, lifetime and history during development. Verify native interaction, failure recovery, resource release and restart on both platforms. For M4 onward, require targeted performance comparisons for large lists, live previews, graph interaction or an observed regression. Routine dialogs and settings need functional evidence only. Preserve outstanding M2 and M3 measurements. Reuse valid evidence for unchanged inputs. Profile refresh, projection and presentation separately before further caching or GPU reuse. Follow the [build](../Agents/BuildAndRun.md) and [test](../Agents/Testing.md) workflows.

Close after M0–M6, including M2.5, pass, each production panel reaches Retired for its legacy implementation and lasting contracts are published in Editor Architecture and Runtime. Game HUD adoption, game UI authoring and global removal of ImGui remain outside this program.

## UE alignment and ownership

The original comparison used UE 5.8.0 CL 53629095. M2.5 uses local UE 5.8.2 CL 56702186 for Slate and EditorStyle. Compare observable behavior at each boundary. Keep Durin's existing model, typed controls and editor command ownership.

| UE reference under `Engine/Source` | Durin decision |
| --- | --- |
| `Runtime/Slate/Public/Widgets/Views/STreeView.h` and `SListView` | Keep virtualization, row reuse, navigation and expansion mechanics in Mona. Preserve the editor's selection when a row becomes invisible. |
| `Editor/SceneOutliner/Private/SSceneOutliner.cpp` and `ISceneOutlinerColumn` | Compose search, tree, columns and status in LevelEditor. Use existing named columns where needed. Introduce column registration only with an independent contributor. |
| `ISceneOutlinerHierarchy`, `FActorHierarchy` and pending tree operations | Bind the current hierarchy revision and project ordered children on demand. Coalesce pending edits before publication and measure refresh and projection separately. |
| `ISceneOutlinerMode` and `FActorBrowsingMode` | Keep selection synchronization, command availability and drop validation in editor code. Validate again at commit against the current world. Extract a mode interface when a second use case needs different policy. |

Keep one UI owner per native window. Reuse [shared selection](../Editor/Architecture/LevelEditing/ViewportEditing.md#shared-selection) and [actor structure commands](../Editor/Architecture/LevelEditing/ViewportEditing.md#actor-structure-commands). No actor, transaction or ImGui types enter MonaCore. Keep existing fallback routes during pilots. For native-only tools prove recovery without rebuilding a second presenter.

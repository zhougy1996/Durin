# Mona Control Styling Plan

Summary: Add reusable brushes, typed control styles and independent themes for Mona surfaces while preserving retained layout and rendering boundaries.

Last reviewed: 2026-12-23

Status: Archived
Completed: 2026-12-23

## Current Status

Stages 0–5 are complete for headless acceptance. [Typed control styles](../../../Runtime/Application/MonaWidgets.md#typed-styles-and-surface-themes) and [Details presentation](../../../Editor/Architecture/LevelEditing/LevelEditorDetails.md#retained-component-pilot) document the lasting contracts. Manual visual acceptance remains separate.

### Stage 5 evidence

Win64 Debug on 2026-12-23 covered 126 distinct passing cases. The final focused MonaViewportTests run at 193200 passed 49 cases including the two new [headless regressions](../../../../Engine/Tests/Native/EngineTests/Private/Viewport/ViewportDisplaySourceTests.cpp). Only that test translation unit and documentation changed after `c9089a478`. Stage 4 results therefore still cover the same runtime and consumers on the same host and preset. Reused gates include MonaCoreBoundaryTests (19), focused ViewportTests (55), SandboxGameplayTests (3), the full Engine and Sandbox build covering Launch, and compilation of EditorGridVulkanTests. No GPU tests or native windows ran.

`Build/MonaP4/V1/StylingClose.csv.theme.csv` contains 600 samples per mode after 180 warmups each. The same six-control tree alternated prebuilt sets at scale 1. Timing covers selection through snapshot publication. Packet generation, counters collected from snapshots and CSV writes follow the timed section. Layout counts are measure and arrange passes at the form. A new immutable text layout identifies a newly shaped visible run. The test holds both snapshots while comparing identities.

| Mode | Median µs | p95 µs | Max µs | Style passes | Measure / arrange | Replaced runs |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Clean update | 0.2 | 0.8 | 9.6 | 0 | 0 / 0 | 0 of 7 |
| Palette only | 41.6 | 96.9 | 275.0 | 1 | 0 / 0 | 0 of 7 |
| Button padding | 49.15 | 101.6 | 353.4 | 1 | 1 / 1 | 0 of 7 |
| Heading font size | 121.0 | 261.0 | 562.7 | 1 | 1 / 1 | 1 of 7 |

Every sampled packet contained 15 paint boxes, 38 emitted quads, 14 adjacent batches and the same two visible static image identities. Idle retained its snapshot. The paint versus layout distinction follows Slate's SImage invalidation model. Mona also compares effective values before invalidating.

A separate 128-swap test used fresh synthetic RGBA images, the production CPU cache and fake texture creation. Nine slices shared a single batch. A second packet per identity reused its texture, for exactly 128 fake uploads. Each previous style set expired. Only the current image and one deliberately held first packet survived cache replacement. Restoring defaults retired the final current image. The first packet retained its pixels and texture after host teardown and released its pixels on destruction. This simulates submission ownership and eviction. Real GPU upload, synchronization, completion and driver resource release were not measured.

The [first-version budgets](MonaControlComposition.md#first-version-performance-criteria) passed for matched workloads. The [Stage 4 repeat](#stage-4-evidence) measured 1.5 µs idle against 100 µs and −0.3 µs paired ordinary drag against +300 µs. Reference spread was 34.8 µs on repeat after 147.1 µs on the first run. `StylingClose.csv` measured fresh three-option expansion at 102.5 / 138.0 / 482.8 µs median / p95 / max against a 5000 µs median budget. Reopen measured 94.15 / 125.7 / 162.2 µs and typing 44.85 / 53.7 / 76.9 µs. The hover companion measured 3.1 / 3.6 / 15.0 µs within a button and 7.6 / 9.2 / 12.3 µs across siblings. [Interaction](MonaControlInteraction.md#stage-5-evidence) recorded respective hover medians of 3.7 and 9.6 µs and first expansion of 171.5 µs. These comparisons are informational given host variation. Complex edits lack a matched reference. Startup remains informational.

Later manual acceptance should inspect actual uploads and pixel parity, mixed-DPI icon edges and nine-slice seams, text contrast, focus visibility and gesture feel in the sample, Details and Sandbox.

### Stage 4 evidence

UE 5.8 SlateTypes.h separates checkbox state images, combo arrows, caret images and spin fills. [Mona style roles](../../../Runtime/Application/MonaWidgets.md#typed-styles-and-surface-themes) now own those visuals and marker sizes. Check and arrow controls share one state image implementation with a stable slot. Option highlight and selection moved out of the generic frame. The sample, Details and Sandbox select named roles. The sample retains its dynamic preview override. Engine and Sandbox consumers were inventoried together. Sandbox locates Resume by geometry and asserts its color separately.

Win64 Debug on 2026-12-23 passed 124 distinct headless cases. Focused MonaViewportTests (47 at 192521) covered two palettes on the same tree, icon identity, stable hits, open menu repositioning, caret and selection geometry, draft scroll, validation, read-only markers and local undo. SandboxGameplayTests (3 at 192603) exercised the fake game host. Focused ViewportTests (55 at 192634 and 192829) verified that a palette switch during a Details drag preserved capture and preview without a property notification or history change. MonaCoreBoundaryTests (19 at 192823) passed. The full Engine and Sandbox build passed at 192702. EditorGridVulkanTests compiled at 192721. No native window, editor, game or GPU work ran.

Under `Build/MonaP4/V1/`, `RolesUI.csv` recorded typing 46.9 / 74.9, first popup 109.1 / 188.4 and idle 0.2 / 0.3 µs median / p95. `RolesRows.csv` had a 147.1 µs spread in direct drag medians, +63.0 µs paired median and direct / retained peaks of 22723.2 / 12078.5 µs. In `RolesRepeat.csv` spread fell to 34.8 µs, paired median to −0.3 µs and peaks to 852.1 / 926.4 µs. Retained drag median / p95 pairs were 182.6 / 478.5, 165.1 / 246.6 and 179.5 / 376.3 µs. Retained idle median was 1.5 µs in all three pairs. These are steady-state regression checks, separate from switch costs.

### Stage 3 evidence

[Typed styles and surface themes](../../../Runtime/Application/MonaWidgets.md#typed-styles-and-surface-themes) follow Slate's typed widget composition and resource enumeration. Mona resolves inheritance when a host copies and publishes the parent's values. C++ member types select roles. Immutable sets report rejected roles once and retain no parent. The root owns the selected set, including the popup layer. No global registration is required. The sample, Details adapter, Sandbox and native tests migrated off the former aggregate in this stage to keep the shared API consistent.

Win64 Debug on 2026-12-23 passed 122 distinct headless cases. Focused MonaViewportTests (45 at 191610) covered independent roots, coalescing during dispatch, explicit overrides equal to inherited values, clearing overrides, invalid resource fallback, equal-size image replacement, old snapshots, detached numeric rows, live popup geometry, draft layout reuse and a fake application surface. The dispatch test verifies hover on the replacement row and the background after pointer leave. MonaCoreBoundaryTests (19 at 191637), SandboxGameplayTests (3 at 191704) and focused ViewportTests (55 at 191738) passed. The full build passed at 191747. EditorGridVulkanTests compiled at 191757 without execution. After narrowing the private font service include to the style header, MonaViewportTests rebuilt Mona and passed all 45 again at 191852. The include cleanup left public declarations, other module inputs and behavior unchanged.

`Build/MonaP4/V1/ThemeRows.csv` recorded 1.6 µs median idle in all three retained arms. Retained drag median / p95 pairs were 174.8 / 405.1, 156.0 / 266.6 and 164.3 / 364.6 µs. Direct medians spanned 48.8 µs and the median paired change was −0.7 µs. Peak retained drag reached 2403.8 µs. Treat this as a noisy regression check. Stage 5 still needs dedicated switch measurements. No native windows, editor, game or GPU workloads ran.

### Stages 1 and 2 evidence

[Brush geometry and lifetime](../../../Runtime/Application/MonaWidgets.md#brushes-and-static-images) follow the Slate brush and SImage split. One intentional difference from UE 5.8 ElementBatcher.cpp lines 862–876 is how undersized asymmetric boxes collapse. Mona preserves the planned corner ratio. Slate meets at the midpoint. Both converge for symmetric margins.

Win64 Debug on 2026-12-23 passed 118 distinct headless cases. MonaCoreBoundaryTests (19 at 184451) checked byte ownership without runtime services. Focused MonaViewportTests (41 at 184412) verified shared fractional edges, nine quads in one batch, invalid and missing resources, frame and leaf replacement, snapshot reuse, adjacent batching and mixed sources. A fake upload returned two textures for three batches with two identities, reused one on the next packet, retired the other and uploaded again after eviction. Static draws and rejected conflicting sources made zero fake viewport calls. Actual uploads, GPU completion and visual parity remain manual.

SandboxGameplayTests (3 at 184519) and focused ViewportTests (55 at 184602) passed. The full Engine and Sandbox build passed at 184612 following the shared paint and packet changes. EditorGridVulkanTests compiled at 184625. No GPU test, window, editor or game ran.

`Build/MonaP4/V1/StylingUI.csv` recorded median / p95 in µs for typing 66.6 / 107.4, first popup 103.8 / 177.8, idle 0.1 / 0.3 and reopen 92.6 / 147.2. The hover companion recorded same target 3.1 / 3.4 and crossing 7.5 / 8.1. These measure existing controls before theme switching.

The four-row run in `StylingRows.csv` had a 78.7 µs spread in direct drag medians and +22.2 µs median paired cost. The repeat at 184659 passed the same 55 cases. In `StylingRepeat.csv` the reference spread fell to 3.2 µs. Retained drag median / p95 pairs were 174.1 / 355.3, 166.4 / 343.6 and 163.5 / 353.1 µs. Median paired cost was +18.3 µs. Peak direct / retained drag was 2652.6 / 791.3 µs. Retained idle medians ranged from 1.6 to 2.7 µs. Complex edits still lack a matched reference.

### Stage 0 findings

Compared local UE 5.8 source under `Engine/Source/Runtime/` with the current Mona implementation.

| Slate evidence | Decision for Mona |
| --- | --- |
| `SlateCore/Public/Styling/SlateBrush.h` describes draw type, tint, logical image size, UVs and margins. `Private/Widgets/Images/SImage.cpp` resolves the brush and tint for drawing. `Private/Rendering/ElementBatcher.cpp` expands box margins into geometry. | [FMonaBox](../../../../Engine/Source/Runtime/MonaCore/Public/Widgets/MWidget.h) already carries bounds, clip, packed color and UVs. Add a reusable brush value and lower it to ordered quads. Keep content padding independent of slice margins. |
| Slate distinguishes a brush from its rendering resource. [Mona surface preparation](../../../../Engine/Source/Runtime/Mona/Private/Rendering/MonaSurface.cpp) calls PrepareDisplay and OnDisplaySubmitted for a live viewport image. Text uses separate coverage data. | Static art needs immutable pixels and independent lifetime. Reuse quad emission, scissors and adjacent batching. Keep viewport demand, output receipts and glyph coverage exclusive to their existing sources. |
| `SlateCore/Public/Styling/SlateWidgetStyle.h` exposes type and resource enumeration. `SlateTypes.h` defines separate button, checkbox, editable text and spin styles. Combo styles compose button styles and arrow brushes. | [MControls](../../../../Engine/Source/Runtime/Mona/Public/Widgets/MControls.h) shares text and frame values, but FMonaStyle mixes unrelated states. [Control painting](../../../../Engine/Source/Runtime/Mona/Private/Widgets/MControls.cpp) embeds indicator insets, arrow strokes, marker widths and range bars. Compose typed style values and move artwork out of controls. |
| `SlateCore/Public/Styling/SlateColor.h` resolves explicit and contextual colors. `Private/Styling/SlateStyleSet.cpp` checks widget style types and falls back to a parent. `SlateStyleRegistry.cpp` manages registration. `AppStyle.cpp` falls back to the core style. | Use a complete built-in style set, typed role overrides and per-surface selection. Resolve parent defaults before use. Preserve headless roots and independent hosts without requiring global registration or application startup. |

## Goal

A standalone root, the Details companion and a game menu can use the same controls with independent themes. A theme can change frames, indicators, text and spacing without rebuilding the tree or editing model values. An already published snapshot remains drawable across theme switches and host teardown.

MonaCore owns renderer-independent draw data, dirty reasons and tree lifetime. Mona owns brushes, style resolution, controls and surface preparation. The renderer owns GPU allocations. Hosts choose roles and local overrides. LevelEditor and DurinEd retain permission, validation and history authority. Preserve the current default palette and sizing as the migration baseline. Keep changes independent of the legacy ImGui property editor.

Start with no draw, solid fill, stretched image and nine-slice box. Use bundled in-memory artwork for the first icons. Defer file import, SVG parsing, arbitrary materials, rounded-box shaders, tiled borders, global plugin discovery, live file watching and theme editing UI. Keep the existing interaction policy and application defaults.

## Implementation Stages

### Stage 0: Compare Slate styling and settle ownership

- [x] Trace brush data, tint resolution, box geometry, typed widget styles, fallback and registration. Identify Mona's static image gap and choose the first consumers and ownership boundaries above.

### Stage 1: Define brush values and immutable paint data

- [x] Define a small brush value with draw mode, optional immutable image, logical desired size, normalized UV region, tint and normalized slice margins. Use one explicit source per draw. Keep style keys, widget references, callbacks and RHI objects out of [paint snapshots](../../../Runtime/Application/MonaWidgets.md#layout-and-publication).
- [x] Specify static RGBA8 row layout, channel order, alpha and tint multiplication against the existing packed-color convention. Validate finite dimensions, byte counts, UV bounds and opposing margins before publication. Missing optional artwork draws nothing. Never turn a missing image into an unintended white fill.
- [x] Lower brushes through one shared geometry helper. Preserve the destination clip and painter order. Derive corner extents from source logical size and slice fractions. Scale opposing corners together when the destination is too small. Omit empty cells and use identical shared edges at fractional DPI.
- [x] Test empty, solid, subregion, stretched and nine-slice output on the CPU. Verify exact UV seams, asymmetric margins, narrow and zero bounds, invalid resources, transparent tints and a maximum of nine quads. Keep [MonaCoreBoundaryTests](../../../../Engine/Tests/Native/EngineTests/Private/Viewport/MonaRetainedTests.cpp) independent of any theme service, platform window or renderer.

### Stage 2: Integrate static art with surface preparation

- [x] Carry Stage 1 immutable resources through [FSurfacePacket](../../../../Engine/Source/Runtime/Mona/Public/Rendering/MonaSurface.h). Retain the image through deferred consumption. Include source identity and clip in batch compatibility. Merge only adjacent compatible draws. Verify repeated slices share a resource and mixed solids, images, text and viewports preserve order.
- [x] Reuse the [surface renderer](../../../../Engine/Source/Runtime/Mona/Private/Rendering/MonaSurfaceRenderer.cpp) and existing [image shader](../../../../Engine/Shaders/Slang/MonaSurface.slang). Resolve uploads by immutable resource identity on the rendering side. Reuse a resident image across frames, release obsolete cache entries safely and keep in-flight packets valid. Do not retain an entire theme for one image.
- [x] Add a generic brush leaf for icons and a brush-backed frame using the existing compound slot. Prove image replacement, snapshot reuse, cache retirement decisions and isolated resource lifetimes with synthetic pixels and fake consumers. Extend [surface packet tests](../../../../Engine/Tests/Native/EngineTests/Private/Viewport/ViewportDisplaySourceTests.cpp) to verify static images produce zero viewport requests or receipts and unchanged text coverage. Record GPU upload and visual parity separately from CPU evidence.

### Stage 3: Compose typed styles and resolve theme roles

- [x] Build shared text, spacing and frame values from Stage 1 brushes. Compose button, checkbox, combo and option, editable field and numeric styles from the parts they consume. Keep [font shaping](../../../../Engine/Source/Runtime/Mona/Private/Fonts/MonaFontServices.cpp) dependent only on text metrics. Provide typed resource enumeration for validation and lifetime tests.
- [x] Define a complete built-in set and immutable derived sets with typed roles. Resolve local overrides before the selected host role and then built-in defaults. Keep explicit overrides distinct from inherited values so switching theme preserves them. Validate missing roles and resource references when constructing the set. An unresolved required role uses its built-in fallback with a bounded diagnostic. Avoid untyped casts and per-paint string lookup.
- [x] Attach the resolved set at the Mona surface or composition boundary. Keep root-local selection independent of the process and usable before FMonaApplication creation. Apply replacements between dispatch and traversal, coalesce repeated requests and include currently open popup content. Detached or recycled widgets must drop old host bindings. Avoid per-widget global listeners.
- [x] Compare resolved values before invalidating. Colors and equal-size artwork repaint. Padding, icon extent and font metrics remeasure. Reshape only affected text runs. Equal replacements preserve the snapshot. Test two simultaneous roots, fallback, override removal, switching back, attachment to a different root and destruction with older snapshots retained.

### Stage 4: Migrate controls and host-specific styling

- [x] Use Stages 2 and 3 first on MBorder and MButton, then MCheckBox, MComboBox and option rows. Supply check indicators and arrows as reusable artwork. Remove inline strokes, fixed marker widths and redundant color selection. Retain the [interaction precedence](../../../Runtime/Application/MonaWidgets.md#input-and-cancellation). Reserve stable indicator space so hover, press, check and selection changes never move the hit area.
- [x] Migrate [single-line editing](../../../../Engine/Source/Runtime/Mona/Private/Widgets/MEditableText.cpp) and numeric fields. Style caret, selection, validation, disabled and read-only presentation, focus and range bars. Verify a palette change preserves the current draft, caret, local undo, capture, focus, scroll and pending gesture. Test a metric change during editing and with an open menu. Reposition using existing layout and popup rules.
- [x] Replace repeated styling in the [Mona sample](../../../../Engine/Source/Runtime/Launch/Private/MonaSample.cpp), [Details adapter](../../../../Engine/Source/Editor/LevelEditor/Private/Panels/MonaDetails.cpp) and [Sandbox game layer](../../../../Sandbox/Source/Runtime/Sandbox/Private/SandboxGameLayer.cpp) with named host roles. Retain deliberate dynamic overrides such as preview opacity. Demonstrate two visibly distinct palettes through snapshot assertions on the same control tree.
- [x] Inventory all Engine and Sandbox source and test consumers before changing shared APIs. Migrate them together and remove superseded style fields and drawing branches. Update tests that locate controls through hard-coded palette colors to use stable behavior or geometry. Keep separate assertions for resolved visual values. Verify theme changes never publish a property change or create history.

### Stage 5: Validate headless integration and cost

- [x] Follow the [build](../../../Agents/BuildAndRun.md) and [test](../../../Agents/Testing.md) workflows. Cover MonaCoreBoundaryTests, focused MonaViewportTests, affected [Details cases](../../../../Engine/Tests/Native/EngineTests/Private/Viewport/DetailsSelectionTests.cpp) and [Sandbox game-layer cases](../../../../Sandbox/Tests/Native/Private/SandboxGameplayTests.cpp). Validate Launch and Sandbox. Use a full build if shared paint or packet ABI changes prevent reliable bounded coverage. Compile affected window-dependent renderer tests without running them.
- [x] Use only in-memory roots, synthetic resources, fake hosts and CPU snapshots or packets. Launch no native window, editor or game. Leave actual GPU uploads, pixel parity, mixed-monitor appearance, contrast and interaction feel for later manual acceptance. Identify exactly which resource guarantees were simulated.
- [x] Reuse the [first-version budgets](MonaControlComposition.md#first-version-performance-criteria) and [interaction measurements](MonaControlInteraction.md#stage-5-evidence). Record median, p95, reference spread and outliers. Measure palette-only switching, metric changes and steady frames separately. Track layout and shaping counts, emitted quads, batches and retained image identities. Require zero idle theme rebuilds, zero reshaping on recolor and bounded retirement across repeated switches. Keep unmatched complex edits unverified and startup informational.
- [x] Update [widget and surface ownership](../../../Runtime/Application/MonaWidgets.md), [Details styling](../../../Editor/Architecture/LevelEditing/LevelEditorDetails.md#retained-component-pilot) and this plan. Close after the final relevant inputs pass the headless correctness gates and limitations are recorded.

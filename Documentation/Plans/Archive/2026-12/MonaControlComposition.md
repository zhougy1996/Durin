# Mona Control Composition Plan

Summary: Compose reusable Mona controls from aligned slots, shared styles and real child widgets, then migrate buttons and numeric editing.

Last reviewed: 2026-12-23

Status: Archived
Completed: 2026-12-23

## Current Status

Stages 1–4 are complete for the headless scope. [Mona widgets](../../../Runtime/Application/MonaWidgets.md#layout-and-publication) now use padded slots, shared box layout and separate text and frame styles. Buttons host replaceable content. Numeric fields retain separate caption and unit labels while switching between a value label and an editor. The [Details adapter](../../../Editor/Architecture/LevelEditing/LevelEditorDetails.md#retained-component-pilot) keeps ownership of property callbacks. Application defaults are unchanged.

### Stage 4 evidence

Win64 Debug on 2026-12-23 passed 391 distinct cases. MonaCoreBoundaryTests (15), EditorObjectTests (277) and EditorPropertyTests (12) ran at 174033. MonaViewportTests (32 at 174121) covered the control suite and simulated surface routing. Focused ViewportTests (55 at 174146) covered the production form, selection and transforms. The Engine and Sandbox audit included the sample, runtime layer and renderer test. The full build at 174211 included Launch and Sandbox. EditorGridVulkanTests compiled at 174225. Its single-run raster comparison uses a framed label. Headless numeric tests compare the caption, value and unit runs separately against DirectWrite. No native window, editor, game or GPU test was launched.

The [four-row reference](MonaControlFoundation.md#stage-5-evidence) kept identical hit areas, values and property writes. Each CSV under `Build/MonaP4/V1/` contains 9,360 samples. Times below are µs. The delta is the median of the three paired median differences. The spread is the range of direct medians.

| File and workload | Retained median / p95 by pair | Paired delta | Reference spread |
| --- | --- | ---: | ---: |
| CompositionRows.csv idle | 4.3 / 4.6, 4.4 / 5.0, 3.0 / 3.2 | −96.5 | 52.5 |
| CompositionRows.csv drag | 334.5 / 549.3, 326.0 / 573.0, 337.1 / 535.3 | +27.2 | 27.8 |
| CompositionRepeat.csv idle | 1.6 / 1.7, 1.6 / 1.7, 1.6 / 1.7 | −55.9 | 22.1 |
| CompositionRepeat.csv drag | 172.3 / 372.0, 190.9 / 437.7, 151.6 / 237.9 | +17.2 | 22.2 |

The first run included a 94.6 ms direct drag outlier and wider idle variation. The unchanged repeat met the same idle and ordinary edit budgets. No matched complex edit baseline was available. Its delta remains unverified. Mixed form layout and passive refresh samples are separate diagnostics.

`CompositionControls.csv` measured 100 iterations after 20 warmups with application font services active. Median / p95 in µs was 58.9 / 87.1 for typing, 90.3 / 119.1 for first expansion of a fresh three-option combo, 82.4 / 112.3 for reopening and 0.1 / 0.2 for clean snapshot reuse. The tests check stable sibling layouts, a single numeric Tab stop, open-menu recoloring and page lifetime across recycling. A prior atlas page may remain live while a visible sibling still uses it. The test checks those references and release after shutdown.

Native focus, DPI appearance, input method behavior and interaction feel remain manual checks. No startup measurement was required.

### Stage 0 findings

Compared local UE 5.8 source under `Engine/Source/Runtime/` with Mona before implementation.

| Slate source and behavior | Decision for Mona |
| --- | --- |
| `SlateCore/Private/Widgets/SCompoundWidget.cpp` exposes one child slot, measures visible content with padding and calls ArrangeSingleChild. | Extend [MCompoundWidget](../../../../Engine/Source/Runtime/MonaCore/Public/Widgets/MWidget.h). Its existing ReplaceContent uses the same ownership checks as panel edits. Add slot geometry there. |
| `SlateCore/Private/Widgets/SBoxPanel.cpp` shares horizontal and vertical measurement. `SlateCore/Public/Layout/LayoutUtils.h` distributes remaining space by stretch coefficients. | Generalize [MVerticalBox](../../../../Engine/Source/Runtime/MonaCore/Private/Widgets/MWidget.cpp) into one axis-based implementation. Keep the existing vertical defaults. Start with Auto and weighted Fill. |
| `Slate/Private/Widgets/Layout/SBorder.cpp` paints behind the child. `Slate/Public/Widgets/Input/SButton.h` derives SButton from SBorder. `Slate/Private/Widgets/Input/SEditableTextBox.cpp` builds a frame around editable content. | The [root](../../../../Engine/Source/Runtime/MonaCore/Private/Widgets/MonaWidgetRoot.cpp) already paints parents first, hit-tests in reverse order and bubbles input. Use a single-child frame and content-bearing button. Keep the activation policy in the button. |
| `SlateCore/Public/Styling/SlateTypes.h` gives text, buttons, editable boxes and spin boxes distinct style values. | [FMonaStyle](../../../../Engine/Source/Runtime/Mona/Public/Widgets/MControls.h) currently combines them. Extract shared text and frame values and compose state-specific defaults in Mona. Preserve [MLabel invalidation](../../../../Engine/Source/Runtime/Mona/Private/Widgets/MLabel.cpp). |
| `Slate/Public/Widgets/Input/SNumericEntryBox.h` composes a numeric field and forwards focus. `Slate/Private/Widgets/Input/SSpinBox.cpp` switches between a text block and editable child inside a horizontal box. | [MNumericDrag](../../../../Engine/Source/Runtime/Mona/Private/Widgets/MControls.cpp) inherits MTextEntry and concatenates caption, digits and units. Move display and editing into children. Keep one numeric gesture owner and reuse the [single-line editor](../../../../Engine/Source/Runtime/Mona/Private/Widgets/MEditableText.cpp). |

## Goal

Build a button with replaceable content and a numeric field with independent caption, value and unit geometry. Both must work in standalone retained trees and in the existing [Details companion](../../../Editor/Architecture/LevelEditing/LevelEditorDetails.md#retained-component-pilot). A changed digit should leave sibling text layouts intact. Focusing a child must preserve the identity of the logical control for navigation and editing.

MonaCore owns tree edges, geometry, invalidation and routing. Mona owns visual styles, state and interaction. LevelEditor supplies row content and callbacks. DurinEd retains [property validation and history](../../../Editor/Architecture/PropertyEditing/ReflectedPropertyEditing.md#retained-numeric-properties). Keep the existing application defaults. Do not introduce an ImGui adapter, a second tree, a declarative macro system, a global theme registry or a replacement renderer. Defer advanced stretch and shrink policies, grids, nested menus, new property kinds and full IME composition.

## Implementation Stages

### Stage 0: Compare Slate composition and settle ownership

- [x] Trace child slots, box layout, decoration, styles and numeric focus forwarding. Record the reusable Mona mechanisms and choose the first two consumers above.

### Stage 1: Make child slots part of retained layout

- [x] Use the Stage 0 ownership model. Store padding, alignment and sizing on the parent-child relation. Apply slot changes atomically with EditChild, including queued replace, removal and rejected edits. Keep one authoritative child order for measure, arrange, navigation and teardown. Avoid borrowed slot pointers across callbacks.
- [x] Share padded alignment between single-child and panel arrangements. Support start, center, end and fill on each axis. Measure bottom-up with margins once. Skip collapsed children including their margins. Preserve unconfigured single-child fill and vertical auto-height, full-width rows.
- [x] Add horizontal stacking through the same algorithm. Reserve margins and Auto desired sizes, then divide nonnegative remaining space by positive Fill weights. Keep oversized Auto content clipped by the parent. Reject invalid margins and weights. Keep logical geometry fractional through arrangement.
- [x] Prove both axes, unequal weights, narrow and zero extents, collapse, reparenting, callback removal and fractional DPI in [MonaCoreBoundaryTests](../../../../Engine/Tests/Native/EngineTests/Private/Viewport/MonaRetainedTests.cpp). Check paint and pick against the same clip. Equal edits stay clean, alignment changes arrange, and size changes remeasure. Verify scroll reveal and recycled rows retain correct owners.

### Stage 2: Compose styles and a content-bearing button

- [x] After Stage 1, factor reusable text metrics, foreground and frame appearance from FMonaStyle. Give controls explicit default values and local overrides. Keep font resources in Mona. Color changes repaint, padding changes remeasure and font changes reshape. Avoid duplicate padding on a frame and its label.
- [x] Add a single-child border or equivalent frame. Build button content after shared ownership exists because EditChild rejects unowned parents. Route the caption convenience path through the same child slot. Demonstrate a label plus a second visual child using Stage 1 layout. Retain the shared press helper and one keyboard stop.
- [x] Verify presses on content and padding, release outside, repeated keys, cancellation and content replacement during activation. A handled child event must not activate its parent again. Test clean snapshot identity, retained glyph layout on recolor and unchanged desired size during press. Migrate affected style callers, including checkbox, combo, open options and the [controls sample](../../../../Engine/Source/Runtime/Launch/Private/MonaSample.cpp).

### Stage 3: Compose numeric display and text entry

- [x] Use the Stage 2 frame and Stage 1 slots for Auto caption, Fill value and optional Auto units. Replace manual spacing in [MonaDetails](../../../../Engine/Source/Editor/LevelEditor/Private/Panels/MonaDetails.cpp). Keep stable children across value refreshes. Use a display label and a reusable editable child in the value slot. Keep one draft and one numeric parser. Remove superseded inheritance and paint branches.
- [x] Preserve click versus drag, arrows, exact source precision and owner readback. The numeric control owns capture and slider gestures. Its editor owns caret, selection, local undo and validation while active. Transfer focus through the root after pending tree edits, using a deferred focus request if dispatch is active. Never send a synthetic focus-loss event from a control.
- [x] Keep one Tab stop per field. Enter or click selects the raw number, Escape restores display, invalid Enter stays editable and ordinary Tab accepts once and advances. Internal focus moves must not commit. Test Shift+Tab, clipped rows, capture loss, callback removal, rejected input and external refresh during typing. Forced unmount must cancel without restoring focus to a stale widget.
- [x] Exercise the production adapter in [DetailsSelectionTests](../../../../Engine/Tests/Native/EngineTests/Private/Viewport/DetailsSelectionTests.cpp). Verify direct versus slider bounds, silent synchronization, permission and selection changes, vector sibling preservation and one undo record per net change. Adapt tests to observe the logical field without depending on private child indices.

### Stage 4: Validate integration and record costs

- [x] Follow the [build](../../../Agents/BuildAndRun.md) and [test](../../../Agents/Testing.md) workflows. Inventory Engine and Sandbox callers before changing shared APIs. Validate the affected runtime, Launch and editor consumers. Use a full build if changes to foundational widget headers make bounded ABI coverage unreliable. Reuse passing evidence for unchanged inputs.
- [x] Run MonaCoreBoundaryTests, focused [MonaViewportTests](../../../../Engine/Tests/Native/EngineTests/Private/Viewport/ViewportDisplaySourceTests.cpp), affected editor property cases and focused ViewportTests for Details. Use in-memory trees, simulated input and fake surfaces only. Launch no platform window, editor or game. Leave native focus, DPI appearance, IME and interaction feel for later manual acceptance.
- [x] Repeat the [four-row reference](MonaControlFoundation.md#stage-5-evidence) and the control microbenchmarks using the same font-service lifetime. Keep caption, units, hit area and workload equivalent across arms. Record raw samples, paired deltas, median, p95 and reference spread. Check idle snapshot reuse, unchanged sibling layouts, stable child counts and absence of idle option rebuilds.
- [x] Apply the budgets below, report outliers and update [widget ownership](../../../Runtime/Application/MonaWidgets.md), Details and this plan with final evidence. Close only after the standalone controls and production adapter pass correctness checks.

## First-version performance criteria

Use same-host Debug CPU timings through snapshot publication. The previous 50 µs paired delta remains a trend reference. These budgets apply to this plan and leave historical results unchanged.

| Workload | Median budget | Measurement |
| --- | ---: | --- |
| Steady idle | ≤ 0.1 ms | Absolute retained refresh plus clean root update for the reference form |
| Ordinary continuous edit | ≤ 0.3 ms extra | Median paired delta against the existing direct four-row drag |
| Complex continuous edit | ≤ 0.5 ms extra | Matched multi-field or custom validation workload with the same owner writes on both arms |
| First expansion | ≤ 5 ms | First open of a fresh three-option combo through first paint snapshot with application font services ready |
| Cold startup | Record only | Use available headless evidence. No startup launch required. |

Use the existing three paired runs with 180 warmup and 600 measured frames per arm for continuous editing. For expansion, warm the font service separately and sample fresh controls. Report typing and reopening separately. Classify workloads before sampling. Without a matched complex baseline, report absolute timings and mark the comparison unverified. Never introduce a legacy editor dependency to manufacture a baseline. Repeat noisy runs and retain misses. Investigate repeated excess, per-frame reconstruction or unbounded work before expanding adoption.

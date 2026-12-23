# Mona Control Layout Plan

Summary: Extend Mona's retained layout with typed slots, constrained sizing, shared axis allocation, overlays, grids and interactive splitters.

Last reviewed: 2026-12-23

Status: Archived
Completed: 2026-12-23

## Current Status

Stages 0–5 are complete for headless acceptance. [Mona widgets](../../../Runtime/Application/MonaWidgets.md#layout-and-publication) and [Sandbox gameplay](../../../Runtime/Gameplay/SandboxGameplay.md) describe the host contracts. Mixed-monitor rendering, visual alignment, handle feel and cursor feedback remain manual follow-up.

### Stage 5 evidence

The [Launch settings builder](../../../../Engine/Source/Runtime/Launch/Private/MonaSettings.cpp) also compiles directly into MonaViewportTests. The same scrolling grid and preview splitter run without a native host. Sandbox uses overlay order, size boxes and alignment slots. Only its responsive inset stays local. Details keeps editable composites intact. Narrow and wide layouts preserve focus, active drafts and open menus across theme changes without property writes or new history. Keyboard focus reveals scrolled fields. Existing list tests bound realization to ten rows for 10,000 items at 200 units high and eleven for a partially visible row.

Win64 Debug on 2026-12-23 passed 139 distinct headless cases under `Build/MonaP4/V1/LayoutClose*`. MonaCoreBoundaryTests passed 25, focused MonaViewportTests 56, SandboxGameplayTests 3 and focused ViewportTests 55. Launch, Sandbox and EditorGridVulkanTests compiled. The new read-only root count accessor adds no state or virtual dispatch. The affected targets cover the private sample source and its test registration. No native windows, editor, game or GPU tests ran.

[Layout timings](../../../../Engine/Tests/Native/EngineTests/Private/Viewport/ViewportDisplaySourceTests.cpp) use three runs of 180 warmups and 600 recorded frames per mode. Durations in µs cover the input or logical resize through snapshot publication at scale 1. Identity checks and CSV output follow timing. The table gives median / p95 / maximum from `LayoutCloseUI.csv.layout.csv`. Widget counts include the probe root. Runs count visible immutable text layouts.

| Mode | Run 1 | Run 2 | Run 3 | Measure / arrange | Widgets / runs |
| --- | --- | --- | --- | --- | --- |
| Idle | 0.9 / 1.1 / 4.6 | 0.9 / 2.7 / 18.9 | 0.4 / 0.6 / 1.3 | 0 / 0 | 20 / 9 |
| Resize | 72.75 / 91.2 / 256.1 | 80.1 / 106.4 / 464.6 | 57.05 / 71 / 232.3 | 0 / 1 | 20 / 9 |
| Splitter drag | 104.5 / 167.8 / 7685.9 | 78.8 / 107.6 / 1538.8 | 79 / 135.1 / 4714.7 | 0 / 1 | 20 / 9 |
| Grid reflow | 21.8 / 40.3 / 4799.5 | 29.9 / 33.5 / 237.7 | 21.6 / 32.5 / 567 | 0 / 1 | 6 / 4 |
| Nested boxes | 22.5 / 27.3 / 1244.6 | 23 / 25.1 / 87.3 | 22.8 / 25 / 111.9 | 0 / 1 | 8 / 4 |

The matched four-label grid and box comparison alternated order by run. Reference medians spanned 0.5 µs. Grid median differences were −0.7, +6.9 and −1.2 µs. Sample resize and splitter drag have no matched comparison. All modes held their arranged counts, retained every text layout and reused the clean snapshot on idle.

The peaks prompted an isolated repeat in `LayoutRepeatUI.csv.layout.csv` with the same pass counts and zero text replacements. Grid median differences were −1.2, −0.7 and −3.1 µs with a 1.8 µs reference spread. The earlier millisecond peaks did not recur in this test. Their cause remains unverified.

| Mode | Run 1 | Run 2 | Run 3 |
| --- | --- | --- | --- |
| Idle | 0.3 / 0.4 / 0.9 | 0.3 / 0.5 / 4.5 | 0.4 / 0.5 / 3.9 |
| Resize | 39.85 / 64 / 171.6 | 37.3 / 56.9 / 114.5 | 42.5 / 79.3 / 292.8 |
| Splitter drag | 54.65 / 92.7 / 303 | 48.8 / 100.4 / 270.2 | 48.9 / 88 / 381.1 |
| Grid reflow | 13.7 / 28.7 / 133.9 | 14.1 / 21.8 / 55.9 | 13.5 / 20.8 / 82.8 |
| Nested boxes | 14.9 / 20.1 / 96.7 | 14.8 / 22.2 / 111.7 | 16.6 / 31.6 / 425.4 |

The [first-version budgets](MonaControlComposition.md#first-version-performance-criteria) passed. Fresh three-option expansion in `LayoutCloseUI.csv` measured 214.55 / 341.8 / 768.9 µs against a 5 ms median budget. Retained four-row idle medians ranged from 1.7 to 3 µs against 100 µs. Ordinary drag in `LayoutCloseRows.csv` added a median paired 45.4 µs against 300 µs. Direct medians spanned 173.1 µs. Retained median / p95 pairs were 335 / 588.2, 331 / 501.3 and 356.3 / 525 µs with a 28454.5 µs peak. The isolated `LayoutRepeatRows.csv` repeat added 28.6 µs with a 70.7 µs reference spread. Retained pairs were 219.5 / 503.5, 194.1 / 388.5 and 168.3 / 303.1 µs with a 1120.9 µs peak. These CPU results exclude GPU and native presentation.

### Stage 4 evidence

[MSplitter](../../../../Engine/Source/Runtime/Mona/Private/Widgets/MSplitter.cpp) retains a fixed set of panes and handles. The [core allocator](../../../../Engine/Source/Runtime/MonaCore/Private/Widgets/MonaLayout.cpp) reserves content and distributes fractional space with minimum compensation. Each drag starts from one geometry snapshot. The preview uses the same allocation as the accepted shares. When a third pane borrows space, the handle position accounts for that transfer before computing the pair's proportions. The root checks capture validity after arrangement and uses the existing capture-loss path to discard stale previews. The host can persist the two committed shares by original pane index.

Win64 Debug on 2026-12-23 passed 138 distinct headless cases. MonaCoreBoundaryTests (25) covered minimum compensation and insufficient space. Focused MonaViewportTests (55) covered both axes, overlapping button edges, stable handles, release inside and outside, collapsed and fixed panes, three-pane redistribution, zero extent, cancellation, scale and theme changes. SandboxGameplayTests (3) and focused ViewportTests (55) covered fake hosts, Details, selection and transforms. The full Engine and Sandbox build and EditorGridVulkanTests compilation passed. See the SplitFinal and SplitCheck logs under `Build/MonaP4/V1/`. No native windows, editor, game or GPU tests ran.

### Stages 1–3 evidence

The Engine and Sandbox source and test inventory covered FMonaSlot, FillWeight, AddChild, SetSlot and ReplaceContent. Common alignment and padding remain on the incoming edge. Typed placements share the existing deferred edit path. The old FillWeight field was replaced by FMonaBoxSize::Fill in controls, Details and tests. [MonaLayout](../../../../Engine/Source/Runtime/MonaCore/Private/Widgets/MonaLayout.cpp) implements constraints, allocation, overlays and grids. Tracks are limited to 4096 per axis. The content pass uses the sign of the residual after ordinary Stretch and content bases. Only content tracks require scratch items. A logical resize retains desired sizes at unchanged scale.

Win64 Debug on 2026-12-23 passed 20 pre-migration MonaCoreBoundaryTests at 194014, including deferred transfer between boxes. Final coverage was 133 distinct headless cases. MonaCoreBoundaryTests (24 at 194611) verified constraint precedence, invalid inputs, capped shares, weighted shrink, mixed sizing, collapsed and clipped children, track spans, resize without remeasure and stationary hover after Z changes. Focused MonaViewportTests (51 at 194636) checked nested grid scissors and picking at four scales, logical Tab order, root popups and theme invalidation. SandboxGameplayTests (3 at 194730) used fake hosts. Focused ViewportTests (55 at 194809) covered Details, selection, history and transforms. The full Engine and Sandbox build passed at 194817 after the shared widget ABI change. EditorGridVulkanTests compiled at 194829. No native windows, editor, game or GPU tests ran.

Under `Build/MonaP4/V1/`, `LayoutFinalRows.csv` recorded 1.6 µs median idle for all three retained arms. Direct drag medians spanned 1.6 µs. Paired median cost was +21.2 µs. Retained median / p95 pairs were 165.6 / 269.9, 161.8 / 268.2 and 154.5 / 306.8 µs with a 1125.8 µs peak. `LayoutFinalUI.csv` measured fresh popup median / p95 of 116.95 / 219.0 µs. Its theme companion showed no idle layout and no shaping on padding changes. These are regression checks. Dedicated resize, grid reflow and splitter measurements remain in Stage 5.

### Stage 0 findings

Compared local UE 5.8 source under `Engine/Source/Runtime/` with the current Mona tree.

| Slate evidence | Mona decision |
| --- | --- |
| `Slate/Private/Widgets/Layout/SBox.cpp` lines 124–187 give an explicit dimension priority over padded, min/max constrained desired size. Alignment uses the actual allotment. | Add a single-child MSizeBox. Keep [MBox](../../../../Engine/Source/Runtime/MonaCore/Public/Widgets/MWidget.h) as the existing colored leaf. A desired size does not force the parent to grant that size. |
| `SlateCore/Private/Widgets/SBoxPanel.cpp` lines 116–199 and `SlateCore/Public/Layout/LayoutUtils.h` lines 798–1102 separate measurement from Auto, Stretch and StretchContent allocation. Only the content-based pass iteratively redistributes residual space. | [MBoxPanel](../../../../Engine/Source/Runtime/MonaCore/Private/Widgets/MWidget.cpp) already sums the main axis and takes the cross-axis maximum. Its positive FillWeight is zero-basis Stretch. Preserve those results and extract one orientation-independent allocator. |
| `SlateCore/Private/Widgets/SOverlay.cpp` orders slots by Z, measures the largest padded child per axis and aligns each independently. | Default MWidget measurement and AlignIn already cover most of this. Add ordered slots. [FMonaWidgetRoot](../../../../Engine/Source/Runtime/MonaCore/Private/Widgets/MonaWidgetRoot.cpp) publishes arranged entries in order and picks in reverse. Tab visits the logical child tree. Keep those responsibilities separate. |
| `Slate/Private/Widgets/Layout/SGridPanel.cpp` lines 185–262 and 379–452 divide each padded contribution evenly over its span, take track maxima, distribute fill space and build prefix edges. | Cache desired tracks at measure time. Use the same Auto and Stretch arithmetic as boxes on each axis. Clamp negative remaining space to zero for Mona's clipped underflow behavior. |
| `Slate/Private/Widgets/Layout/SSplitter.cpp` distinguishes content and fractional panes, minimum sizes, physical and hit widths, capture and resize completion. | Keep pane geometry in MonaCore. Implement the interactive splitter in Mona using existing capture, cancellation and [typed styles](../../../Runtime/Application/MonaWidgets.md#typed-styles-and-surface-themes). Begin with adjacent resizable panes. |

## Goal

A host can compose a constrained form, overlapping HUD, aligned property cells and adjustable panes without owning layout arithmetic. Keep logical coordinates through measurement and arrangement. Use the same arranged bounds for clipping, painting, hit testing and popup placement. Preserve bottom-up measurement, top-down arrangement, deferred edits and clean snapshot reuse.

MonaCore owns renderer-independent geometry, slots and panels. Mona owns input-driven controls, handles and brush resolution. Hosts own content, commands and optional saved ratios. Keep the existing property bindings, validation and transaction boundaries. Defer canvas anchors, wrapping, aspect-ratio fitting, RTL flow, docking, persisted layouts and full Details redesign. No legacy property editor dependency.

## Implementation Stages

### Stage 0: Compare Slate layout and settle ownership

- [x] Trace the five Slate paths above, compare Mona's [layout contract](../../../Runtime/Application/MonaWidgets.md#layout-and-publication) and identify consumers and headless gates.

### Stage 1: Establish slot ownership and constrained measurement

- [x] Extend [MonaCoreBoundaryTests](../../../../Engine/Tests/Native/EngineTests/Private/Viewport/MonaRetainedTests.cpp) before changing slot representation. Pin existing Auto/Fill behavior, padding, collapse, clipping, reparenting, focus and fractional hit boundaries. Inventory Engine and Sandbox source and test consumers of FMonaSlot, FillWeight, AddChild, SetSlot and ReplaceContent.
- [x] Keep padding and alignment common. Give box sizing, overlay Z and grid coordinates typed panel-specific slots. Preserve one owning child list. Commit metadata and ownership together through EditChild, including queued edits during dispatch. A rejected or superseded edit must leave no stale metadata. Test duplicate children, cycles, queued remove/reinsert, slot replacement and moving between panel kinds.
- [x] Reuse AlignIn and the compound slot for MSizeBox. Per axis, an override including zero wins. Otherwise clamp padded desired size to optional minimum and maximum. Empty or collapsed content contributes zero. Reject negative, nonfinite or inverted limits atomically. Test an override smaller than padding, oversized parents, alignment and Fill under a constrained parent.
- [x] Equal updates do nothing. Desired-size inputs invalidate layout. Alignment, weight-only changes within a rule and stacking order invalidate arrangement when measurement is unchanged. Reuse existing dirty reasons. Verify counters, refreshed picking before paint and snapshot identity.

### Stage 2: Share bounded axis allocation

- [x] Separate intrinsic measurement from allocation. Sum clamped desired contributions plus padding for visible children. Reserve padding and Auto once. Preserve unbounded Auto/Fill results through a simple linear path. Keep child measurement out of the allocation loop.
- [x] Implement Stretch from a zero basis and StretchContent from clamped desired size. Follow LayoutUtils for mixed rules, separate grow weights and basis-scaled shrink weights. Clamp ordinary Stretch shares individually. Freeze saturated StretchContent items and redistribute the residual for at most five passes. Preserve minimums when space runs out and clip overflow. Leave unused trailing space when no item can grow.
- [x] Test both orientations, empty and collapsed sets, zero room, extreme finite weights, invalid coefficients, mixed rules and conflicting demand. For 100 available units, ordinary 1:3 Stretch with a first cap of 20 yields 20 and 75. Two equal-grow content items starting at 20 each with a first cap of 30 yield 30 and 70. Equal-shrink bases of 60 and 40 in 50 units yield 30 and 20.
- [x] Use shared logical edges with finite monotone offsets. Test nested panels at 1×, 1.25×, 1.5× and 2× against CPU packet scissors and half-open picking. Check that adjacent cells neither overlap nor leave accidental seams. Preserve intentional slack and clipping.

### Stage 3: Compose overlays and grid tracks

- [x] Add MOverlay with independent alignment and stable insertion order at equal Z. Cache ordering until structural or Z edits. Verify overlapping siblings, clipping, stationary hover after reordering, reverse picking, unchanged logical Tab order and the root popup above the content tree.
- [x] Add MGridPanel with zero-based row and column, positive spans and per-track Auto or Fill. Validate indices, checked span ends and a documented finite track bound before allocating. Ignore collapsed children. Share padded contribution calculations, final edge arrays and alignment. Invalidate desired tracks on content, padding, span or child metric changes.
- [x] Test a 90-unit cell across two columns plus a 60-unit first-column cell. Desired tracks are 60 and 45. With the second track set to Fill in 140 units, final widths are 60 and 80. Cover empty tracks, multi-axis spans, overlapping cells, removal, narrow parents and repeated resizes with stable child measurements.

### Stage 4: Add a styled interactive splitter

- [x] Compose MSplitter from the shared axis primitives and retained handle widgets. Reserve one physical handle between visible panes. Separate hit width from painted thickness. Arrange handles above panes so an edge drag wins only in its hit region. Use the [existing interaction policy](../../../Runtime/Application/MonaWidgets.md#input-and-cancellation) and typed normal, hovered and active brushes.
- [x] Implement horizontal and vertical adjacent fractional resizing. Keep content-sized panes fixed. Clamp delta against both neighbors, preserve their combined share and avoid division at zero extent. Derive each preview from the starting geometry. Expose one completion notification for an accepted change. Restore the initial shares on cancellation. Leave persistence to the host.
- [x] Exercise inside and outside release, capture loss, disablement, removal, collapse, host cancellation and changes to extent or handle metrics during drag. Cancel stale gestures before reusing geometry. Palette-only changes preserve capture. Verify no duplicate callbacks, no child activation on handle drags and no widget reconstruction per move.

### Stage 5: Exercise host composition and close headless acceptance

- [x] Use the [Mona sample](../../../../Engine/Source/Runtime/Launch/Private/MonaSample.cpp) for grid and splitter composition. Exercise the same construction in memory. Replace the [Sandbox layer](../../../../Sandbox/Source/Runtime/Sandbox/Private/SandboxGameLayer.cpp) placement arithmetic with overlay and size slots where equivalent. Preserve responsive outer inset, HUD and menu widths, modal shade, scrolling and input routing. Keep host-specific inset policy local.
- [x] Regress [Details](../../../../Engine/Tests/Native/EngineTests/Private/Viewport/DetailsSelectionTests.cpp) at narrow and wide extents with focus, active drafts, scroll reveal, open menus and theme changes. Layout alone must never submit a property or append history. Preserve list virtualization and avoid forcing editable composites into separate cells.
- [x] Follow the [build](../../../Agents/BuildAndRun.md) and [test](../../../Agents/Testing.md) workflows. Run MonaCoreBoundaryTests, focused [MonaViewportTests](../../../../Engine/Tests/Native/EngineTests/Private/Viewport/ViewportDisplaySourceTests.cpp), affected ViewportTests and SandboxGameplayTests with in-memory roots, synthetic input, fake clients and CPU packets only. Validate Launch and Sandbox. Build all when foundational widget ABI changes cross module boundaries. Compile affected GPU tests without executing them.
- [x] Reuse [first-version budgets](MonaControlComposition.md#first-version-performance-criteria) and [styling evidence](MonaControlStyling.md#stage-5-evidence). Separate idle, resize, grid reflow and splitter drag. Record median, p95, maxima, reference spread, pass counts, realized children and text layout reuse. Require zero clean layout work, bounded allocation and no reshape for geometry-only changes with unchanged text and scale. Report unmatched timings separately.
- [x] Update widget ownership and host documentation, evidence and status. Close on headless gates. Leave actual mixed-monitor rendering, visual alignment, handle feel and cursor feedback for later manual review. Launch no native window, editor or game.

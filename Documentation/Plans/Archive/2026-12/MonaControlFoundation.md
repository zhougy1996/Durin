# Mona Control Foundation Plan

Summary: Give Mona reusable single-line editing, typed numeric entry and anchored popups with consistent focus, cancellation and styling.

Last reviewed: 2026-12-23

Status: Archived
Completed: 2026-12-23

## Current Status

Stages 1–5 are complete for the headless scope. [Mona widgets](../../../Runtime/Application/MonaWidgets.md#common-controls) now share single-line editing and host a scrollable combo on the root. The [Details adapter](../../../Editor/Architecture/LevelEditing/LevelEditorDetails.md#retained-component-pilot) sends typed proposals through direct validation and preserves slider guidance for gestures. No application defaults changed.

### Stage 5 evidence

The Engine and Sandbox consumer audit covered input aggregates, edit phases and numeric bindings. Win64 Debug `build all` passed (20261223-171651). The 373 distinct passing cases include 16 focused MonaViewportTests (171559), 55 ViewportTests (171644), 13 MonaCoreBoundaryTests, 277 EditorObjectTests and 12 EditorPropertyTests (171517). A fake client area exercised application routing, repeat, modifiers, character isolation and game releases. The production mixed form exercised typing, undo, redo and changing the selection mid-draft. No platform window, editor or game was launched.

The [four-row reference](MonaPropertyTypes.md#stage-4-evidence) used 180 warmup and 600 measured frames per arm, three pairs and 9,360 samples per file under `Build/MonaP4/V1/`. The columns show the median paired increase in CPU time and the range of direct medians, in µs.

| File | Idle delta | Drag delta | Idle spread | Drag spread |
| --- | ---: | ---: | ---: | ---: |
| FoundationFinal.csv | −59.2 | +102.8 | 3.1 | 15.5 |
| FoundationRepeat.csv | −55.7 | +30.7 | 15.8 | 0.4 |
| FoundationConfirm.csv | −56.2 | +40.7 | 1.2 | 30.0 |

The first run exceeded the [50 µs allowance](MonaAdoptionReview.md#first-release-criteria). Retained preview medians varied from 107 to 147 µs and root updates from 83 to 108 µs. Both independent repeats passed with unchanged production code. Keep the first miss visible and monitor variability before wider adoption.

With application font services active, `FoundationSurface.csv` measured 100 iterations after 20 warmups. Median / p95 in µs was 57.4 / 63.9 for inserting one character and updating, 83.0 / 94.8 for opening and painting three options and 0.1 / 0.2 for reusing the clean snapshot. Set `DURIN_MONA_CONTROLS` to an unused CSV path for the PopupAndTypingReuseCleanSnapshots case. Standalone per-shape factory creation in the earlier diagnostic cost 20.7 ms and 30.8 ms respectively. Menu creation scales with option count. Scrolling visits visible rows and a clean frame reuses the snapshot.

Native focus, DPI appearance, input method behavior and interaction feel remain manual checks. This slice handles committed characters only. Full composition, clipboard support, bidirectional editing and nested menus remain deferred.

### Stage 0 findings

Pre-implementation comparison with local UE 5.8 source under `Engine/Source/Runtime/`:

- `Slate/Private/Framework/Application/SlateApplication.cpp` routes character events separately from key commands. `SlateUser.cpp` tracks focus paths and pointer capture separately. Mona already has a [root per surface](../../../../Engine/Source/Runtime/MonaCore/Private/Widgets/MonaWidgetRoot.cpp), weak ownership, deferred tree edits and Tab traversal. [FMonaApplication::OnKeyChar](../../../../Engine/Source/Runtime/Mona/Private/Application/MonaApplication.cpp) currently consumes retained-surface characters without dispatching them. Key down forwards only Shift and repeat. [FMonaInput](../../../../Engine/Source/Runtime/MonaCore/Public/Widgets/MWidget.h) lacks character input and focus-loss reasons.
- `Slate/Private/Widgets/Input/SEditableTextBox.cpp` wraps SEditableText. `Slate/Private/Widgets/Text/SlateEditableTextLayout.cpp` handles selection, commands, editing history and commit reasons. Mona's [font service](../../../../Engine/Source/Runtime/Mona/Private/Fonts/MonaFontServices.cpp) shapes UTF-8 through DirectWrite on Windows. The published layout describes drawing, with no text hit-test mapping. Deriving caret stops from atlas quads would fail for whitespace and combined glyphs.
- `Slate/Public/Widgets/Input/SNumericEntryBox.h` composes editable text and spin controls. `Slate/Private/Widgets/Input/SSpinBox.cpp` enters text mode and parses through a numeric type interface. [MNumericDrag](../../../../Engine/Source/Runtime/Mona/Private/Widgets/MControls.cpp) already distinguishes begin, preview, commit and cancel. [MonaDetails](../../../../Engine/Source/Editor/LevelEditor/Private/Panels/MonaDetails.cpp) currently sends all previews through slider guidance. [DurinEd](../../../../Engine/Source/Editor/DurinEd/Private/PropertyEditor/NumericPropertyEdit.cpp) already has separate direct and slider operations.
- `Slate/Private/Widgets/Input/SMenuAnchor.cpp` can host content on an existing surface. `MenuStack.cpp` handles placement and dismissal. `Slate/Public/Widgets/Input/SComboBox.h` separates navigation from selection. Mona already separates highlight from acceptance, but expands its own measured height and paints options itself.
- `SlateCore/Public/Styling/SlateTypes.h` defines control-specific styles. Mona's [FMonaStyle](../../../../Engine/Source/Runtime/Mona/Public/Widgets/MControls.h) and MLabel already distinguish paint, measurement and font changes. Extend this value-based model before introducing a theme service.

## Goal

A standalone root can edit a line, type or drag a number, and choose an option in a floating list. The opt-in Details companion uses the same controls. Preserve the existing editor selection policy, history authority, numeric precision, silent refresh and default applications.

MonaCore owns generic event routing, focus, capture and root-local layering. Mona owns controls, text editing, shaping, popup placement and style values. DurinEd owns reflected types and accepted writes. LevelEditor adapts callbacks to the current target. Keep the core independent of concrete widgets, font backends, reflection and window creation. Use one keyboard focus and one transient popup per root for this slice.

Defer multiline documents, full IME composition and candidate UI, OS clipboard integration, nested menus, new native popup windows, global theme registries and additional reflected property kinds. Committed Unicode input, including Chinese characters, is in scope. Record platform gaps separately from simulated results.

## Implementation Stages

### Stage 0: Trace Slate controls and audit Mona boundaries

- [x] Trace text delivery, focus ownership, editing, numeric parsing, menu hosting and style resolution. Identify reusable mechanisms and missing contracts above.

### Stage 1: Deliver text and make focus changes explicit

- [x] Route committed Unicode scalars and command modifiers through the retained surface to the focused path. Preserve key repeat and existing game key release behavior. Validate scalars, keep navigation keys separate from character insertion and prevent double delivery to other roots or input backends.
- [x] Converge Tab, Shift+Tab, pointer and explicit focus requests on one root transition. Distinguish normal focus transfer from forced cancellation. Resolve pending edits before moving focus. Revalidate targets after callbacks and queued tree edits. Keep capture independent and deliver a single terminal edit when both devices are lost.
- [x] Use [MonaCoreBoundaryTests](../../../../Engine/Tests/Native/EngineTests/Private/Viewport/MonaRetainedTests.cpp) for routing, traversal, clipped rows, collapse, reentrant removal, detached requesters and two-root isolation. Exercise surface translation without a platform window. Preserve clean snapshot reuse and existing [cancellation rules](../../../Runtime/Application/MonaWidgets.md#input-and-cancellation).

### Stage 2: Build a single-line editor and shared control styles

- [x] Separate the UTF-8 edit buffer, selection, caret, local undo/redo and baseline from presentation. Test insertion, replacement, Backspace/Delete, arrows, Home/End, Shift selection, select-all, repeat, invalid input and single-line filtering. Escape restores the current edit baseline. Programmatic synchronization stays silent.
- [x] Expose text hit testing and selection geometry from the same shaping result used for painting. Map UTF-8 offsets to platform text positions at valid boundaries. Cover CJK, combining marks, supplementary characters, trailing spaces, horizontal scrolling, clipping and fractional DPI. Keep backend resources out of published snapshots. Use deterministic test metrics where native shaping is unavailable.
- [x] Build a reusable editable field with pointer selection, keyboard focus, read-only and validation states. Distinguish draft changes from acceptance. Enter commits once, ordinary focus transfer commits valid input, invalid Enter stays editable, invalid focus transfer restores the accepted value, and forced teardown cancels. Prevent Enter followed by focus loss from committing twice.
- [x] Share text, padding, focus, selection, disabled and error styling through explicit defaults and overrides. Reuse label measurement and button activation. Test equal values, paint-only changes and layout invalidation. An idle field must not reshape text each frame.

### Stage 3: Compose typed entry with numeric drag

- [x] Reuse Stage 2 for click-without-drag and keyboard entry. Crossing the drag threshold keeps the existing continuous gesture. Separate editable numeric text from the formatted caption and units. Preserve the exact source on a no-op even when display precision rounds it.
- [x] Parse complete finite values, reject overflow, trailing garbage and fractional int32 proposals. Keep incomplete input in the draft. Direct entry uses hard validation and owner normalization. Slider movement retains soft limits. Verify direct entry outside the slider range but inside hard bounds.
- [x] Reuse the [edit session](../../../Editor/Architecture/PropertyEditing/ReflectedPropertyEditing.md#retained-numeric-properties) and read back the accepted value. Require one undo record per net edit and none for abandoned or unchanged drafts. Test external writes during typing, stale selection, permission loss, rejection, undo/redo and vector sibling preservation. An outdated draft must not overwrite newer object state.

### Stage 4: Host anchored popups and migrate the combo

- [x] Build one transient layer on the Stage 1 root. Keep popup content outside normal row measurement. Paint it last and hit-test it first using matching logical geometry. Keep ownership weak toward the anchor. Reposition or dismiss on scroll, DPI change, recycling, owner removal and teardown.
- [x] In Mona, place the popup below or above the anchor within surface bounds. Reuse scrolling or list realization for long option sets. Move MComboBox options out of its inline paint loop. Preserve stable option identities, accepted selection and tentative keyboard or pointer highlight.
- [x] Test edge placement, scrolling, outside press without click-through, Escape, Tab, focus restoration, capture loss and replacement during callbacks. Confirm once on activation. Dismissal leaves the value unchanged. Verify stable surrounding row positions, no leaked listeners and no extra native surface.

### Stage 5: Validate integration and document ownership

- [x] Follow the [build](../../../Agents/BuildAndRun.md) and [test](../../../Agents/Testing.md) workflows. Inventory Engine and Sandbox consumers of changed input, UI and binding APIs. Cover MonaCoreBoundaryTests, focused [MonaViewportTests](../../../../Engine/Tests/Native/EngineTests/Private/Viewport/ViewportDisplaySourceTests.cpp), affected editor property tests and [Details interaction tests](../../../../Engine/Tests/Native/EngineTests/Private/Viewport/DetailsSelectionTests.cpp). Use simulated roots, input, layout and paint only. Launch no native window, editor or game.
- [x] Repeat the [four-row reference](MonaPropertyTypes.md#stage-4-evidence) under the [existing allowance](MonaAdoptionReview.md#first-release-criteria). Report typing, popup open and steady idle separately. Check bounded shaping, option work and snapshot reuse without a new startup gate.
- [x] Update [Mona widgets](../../../Runtime/Application/MonaWidgets.md), [Details ownership](../../../Editor/Architecture/LevelEditing/LevelEditorDetails.md#retained-component-pilot) and the [editing contract](../../../Editor/Architecture/PropertyEditing/ReflectedPropertyEditing.md). Close after standalone controls and production adapters pass on final inputs. Leave native focus, IME, DPI appearance and interaction feel for later manual acceptance.

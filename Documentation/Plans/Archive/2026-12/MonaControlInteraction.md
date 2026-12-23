# Mona Control Interaction Plan

Summary: Unify hover, enabled state, focus paths and capture in MonaCore, then compose state-aware checkboxes and combo boxes in Mona.

Last reviewed: 2026-12-23

Status: Archived
Completed: 2026-12-23

## Current Status

Stages 1–5 are complete for the headless scope. [MonaCore](../../../Runtime/Application/MonaWidgets.md#input-and-cancellation) tracks a weak hover leaf, focus generation, cause and capture per root. Parent links supply path membership. Normal release, pointer exit, unexpected capture loss and host cancellation have separate behavior. [Mona controls](../../../Runtime/Application/MonaWidgets.md#common-controls) share press handling, composed content and state colors. Mouse and keyboard focus both show the focus marker. The [Details adapter](../../../Editor/Architecture/LevelEditing/LevelEditorDetails.md#retained-component-pilot) retains write authority. Application defaults are unchanged.

### Stage 5 evidence

Win64 Debug on 2026-12-23 passed 401 distinct cases. MonaCoreBoundaryTests (18 at 180840) covered occlusion, reentrant removal, capture transfer and superseded focus requests. MonaViewportTests (36 at 180846) covered controls and application routing on a fake client area. SandboxGameplayTests (3 at 180916) exercised the game layer with fake windows. Focused ViewportTests (55 at 180922 and 181023) covered Details, selection, history and transforms, including rejection after opening a combo. EditorObjectTests (277) and EditorPropertyTests (12) passed at 180634. Their property inputs were unchanged by the final pointer routing change. The full Engine and Sandbox build passed at 180931. EditorGridVulkanTests compiled at 180943 and was not executed.

The [four-row reference](MonaControlComposition.md#stage-4-evidence) produced 9,360 samples per CSV under `Build/MonaP4/V1/`. The table shows retained median / p95 in µs for each pair, the median paired difference and the range of direct medians.

| File and workload | Retained median / p95 by pair | Paired delta | Reference spread |
| --- | --- | ---: | ---: |
| InteractionFinal.csv idle | 1.6 / 1.7, 1.6 / 1.7, 4.7 / 5.1 | −55.1 | 6.4 |
| InteractionFinal.csv drag | 166.2 / 369.6, 314.3 / 590.0, 295.0 / 467.1 | +35.3 | 108.8 |
| InteractionConfirm.csv idle | 4.3 / 4.7, 4.4 / 4.8, 2.8 / 3.2 | −96.7 | 52.1 |
| InteractionConfirm.csv drag | 517.8 / 565.5, 517.1 / 598.4, 363.5 / 402.3 | +73.8 | 146.4 |

Both final runs met the absolute idle and ordinary edit delta budgets. The repeat still showed substantial reference variation, including an 83.9 ms direct idle outlier and a 4.6 ms retained drag outlier. Treat the results as budget checks only. The earlier InteractionRows.csv measured +11.2 µs drag before the final path change. A matched complex-edit baseline remains unavailable.

InteractionUIFinal.csv.hover.csv measured 600 moves after 180 warmups. Median / p95 was 3.7 / 5.4 µs within one button and 9.6 / 11.7 µs across siblings. The stable case reused the paint snapshot. InteractionUIFinal.csv measured 100 iterations after 20 warmups with application font services active. First opening a fresh three-option combo took 171.5 / 313.9 µs, reopening 150.4 / 237.2 µs, typing 106.3 / 185.3 µs and a clean update 0.2 / 0.4 µs.

No native windows, editor or game were launched. Desktop capture outside the window, switching applications, monitor transitions, visible focus contrast and interaction feel remain manual checks.

### Stage 0 findings

Compared the local UE 5.8 implementation under `Engine/Source/Runtime/` with Mona before implementation.

| Slate evidence | Mona gap and decision |
| --- | --- |
| `Slate/Private/Framework/Application/SlateUser.cpp` distinguishes the focused leaf, ancestors in the weak focus path and pointer capture. `SlateApplication.cpp` checks the focus version after callbacks and installs the new path before focus loss. | [FMonaWidgetRoot](../../../../Engine/Source/Runtime/MonaCore/Private/Widgets/MonaWidgetRoot.cpp) already defers mutations and rechecks the new leaf. Reuse its weak owners and parent links. Add path queries and guard against superseded transfers, including a return to the same leaf. |
| `SlateCore/Private/Input/HittestGrid.cpp` truncates a normal hit path at the first disabled widget. `SlateCore/Private/Widgets/SWidget.cpp` tracks local enabled state and parent-enabled paint context. | [MWidget](../../../../Engine/Source/Runtime/MonaCore/Public/Widgets/MWidget.h) has collapse and focusability. Add local enablement and inherited eligibility. Keep disabled geometry visible and occluding. Preserve read-only editing as a separate policy. |
| `SlateApplication.cpp` in RoutePointerMoveEvent compares current and previous pointer paths, restricts enter and leave under capture and routes captured moves to the captor. `SWidget.cpp` handles enter and leave separately. | Mona dispatches to capture or a reverse paint hit. It has no persistent hover path. Derive hover from arranged clips, including popup order. Track the physical hit independently of the delivery target. |
| `SlateUser.cpp` clears capture before notifying the old captor. `Slate/Private/Widgets/Input/SButton.cpp` manages press and capture loss locally. | [MonaApplication](../../../../Engine/Source/Runtime/Mona/Private/Application/MonaApplication.cpp) forwards window leave to other handlers without clearing retained hover. Unexpected capture loss can call full cancellation here and in [GameSurface](../../../../Engine/Source/Runtime/Engine/Private/Client/GameSurface.cpp). Separate pointer exit, capture loss and host deactivation. Preserve Mona's silent normal release. |
| `Slate/Private/Widgets/Input/SCheckBox.cpp` composes content and selects visuals using check, press and hover state. `Slate/Public/Widgets/Input/SComboBox.h` uses SComboButton and distinguishes navigation from acceptance. | [MControls](../../../../Engine/Source/Runtime/Mona/Private/Widgets/MControls.cpp) already shares HandlePress and hosts options on the root. CheckBox and ComboBox still inherit MLabel. The combo concatenates its caption, draws its arrow manually and uses focus and press colors for selection and highlight. Migrate these controls after routing is stable. |

## Goal

A composed control responds consistently on its label, indicator, padding and editable child. It can show keyboard focus while the pointer is elsewhere. Disabling an ancestor stops input and cancels pending gestures without changing layout or publishing an edit. A popup blocks underlying controls and keeps tentative navigation separate from the model.

Keep one pointer, one focus target and one popup per surface. MonaCore owns routing, path membership, effective eligibility and lifecycle. Mona owns gesture policy, presentation, control composition and transient selection. The host translates platform events. LevelEditor and DurinEd retain permission checks, writes and history. Reuse [the existing layout and input contracts](../../../Runtime/Application/MonaWidgets.md#input-and-cancellation). Defer multi-user input, touch, drag and drop, tooltips, nested menus, new native windows, theme registries and new reflected property kinds. Preserve application defaults.

## Implementation Stages

### Stage 0: Trace Slate and identify interaction ownership

- [x] Compare routing, disabled hits, focus transitions, capture loss and compound controls. Record the differences and intended scope above.

### Stage 1: Resolve enabled state and focus through one widget path

- [x] Extend the existing weak-parent traversal for leaf-to-root membership. Expose direct focus, focus within the subtree and capture ownership. Keep one authoritative focused leaf. Preserve focus cause for pointer, navigation, explicit requests and cancellation. Avoid storing a second owning tree or rebuilding paths during idle paint.
- [x] Add change-aware local enablement. Derive effective enablement through ancestors without overwriting child preferences. Separate the top geometric hit from the eligible input path. Trim the disabled branch before bubbling. Keep enabled ancestors available for wheel scrolling and prevent fallback to lower siblings. Preserve collapse, clipping and layout semantics.
- [x] Use the same eligibility checks for Tab, Shift+Tab, direct and deferred requests, pointer replies and key or character delivery. Disabling a subtree clears affected owners and dismisses its anchored popup, including option capture outside the normal subtree. Revalidate after queued edits. A disabled or detached requester cannot displace a live owner. Re-enabling never resurrects capture or a draft.
- [x] Prove direct versus descendant focus, independent roots, child overrides, disabled overlays, unchanged measurements and reentrant removal or redirection in [MonaCoreBoundaryTests](../../../../Engine/Tests/Native/EngineTests/Private/Viewport/MonaRetainedTests.cpp). Verify a numeric field remains one Tab stop across its internal focus handoff.

### Stage 2: Separate hover transitions from capture delivery

- [x] Use Stage 1 paths and the last valid physical pointer position per root. Compare old and new paths, send direct leave and enter notifications once per changed widget and retain common ancestors. A move between siblings keeps their parent hovered. Neither keys nor an uninitialized position establish hover.
- [x] During capture deliver motion and release to the captor outside its clip. Restrict hover to eligible hit widgets also on the capture path. Moving out clears hover and moving back restores it. A release outside cancels button activation. Numeric dragging continues outside. Reconcile hover after release without replaying the gesture.
- [x] Separate pointer exit, unexpected capture loss and full host cancellation. Exit clears hover. Unexpected loss clears capture before notifying the captor and preserves unrelated focus. A platform loss after normal up is harmless. Deactivation, teardown and forced removal still cancel once. Audit retained application and game-layer forwarding, including game key and mouse releases.
- [x] Recompute stationary hover after geometry, scroll, DPI, enablement, popup or recycling changes using the final arranged tree. Deliver callbacks outside traversal and revalidate queued changes. Avoid fake drag moves and unconditional polling. With a fake host, test exit, re-entry, lost capture, capture replacement, stationary removal, overlapping roots and a popup opening under the pointer.

### Stage 3: Resolve control visuals from interaction state

- [x] Extend [text and frame styles](../../../../Engine/Source/Runtime/Mona/Public/Widgets/MControls.h) with local overrides. Use disabled, active press, hover and normal precedence for the frame. Resolve focus indication separately from hover. Keep checked, selected, tentative highlight, read-only and validation error independent. Define keyboard focus visibility across a field-to-editor transfer.
- [x] Reuse the press helper for a single activation policy. Keep gesture state local and read hover, focus and effective enablement from MonaCore. Preserve release-inside and fresh Enter or Space activation. Clear transient press state on cancellation. Prevent a handled child event from activating the parent again.
- [x] Apply the resolver first to button, text and numeric entry. Test press-out-return, disabled mid-drag, invalid draft cancellation, focus within, repeated keys and callback replacement. Compare paint colors and geometry in [MonaViewportTests](../../../../Engine/Tests/Native/EngineTests/Private/Viewport/ViewportDisplaySourceTests.cpp). A color-only transition must preserve shaping, desired size and arrangement. An unchanged state must reuse the snapshot.

### Stage 4: Compose checkbox and combo controls

- [x] Build the checkbox from the Stage 3 frame, a small indicator leaf and replaceable content using existing slots. Preserve both caption convenience and custom content. Keep one logical activation and one Tab stop for passive content. Checked state remains owner-synchronized. Test equal values, rejected proposals, disabling while pressed and activation on indicator, label and padding.
- [x] Build the combo anchor from caption, current value and an arrow leaf. Reuse the root popup, scrolling and placement. Recognize hits anywhere inside the anchor subtree when deciding outside dismissal. Keep focus on the anchor, allow option capture and distinguish pointer hover, keyboard highlight and accepted selection. Stationary hover refresh must not override arrow navigation.
- [x] Verify duplicate labels, unknown values, style changes while open, keyboard and pointer confirmation, Escape, Tab, outside press, disabled anchor, clipped or recycled rows and replacement inside the callback. Require one accepted callback, no click-through, no publication on dismissal and no retained detached options. Remove superseded inline drawing and manual spacing.
- [x] Exercise the [production Details adapter](../../../Editor/Architecture/LevelEditing/LevelEditorDetails.md#retained-component-pilot) with [selection and history tests](../../../../Engine/Tests/Native/EngineTests/Private/Viewport/DetailsSelectionTests.cpp). Cover permission loss and selection replacement during interaction, external synchronization and undo or redo. Keep read-only rows passive. Verify the owner still rejects stale writes independently of widget state.

### Stage 5: Validate headless integration and cost

- [x] Inventory shared API consumers in Engine and Sandbox. Follow the [build](../../../Agents/BuildAndRun.md) and [test](../../../Agents/Testing.md) workflows. Cover MonaCoreBoundaryTests, focused MonaViewportTests, affected Details and property cases, Launch and Sandbox. Use a full build if foundational widget headers make bounded ABI coverage unreliable. Compile affected window-dependent targets without running them.
- [x] Use memory-only roots, simulated input, fake client areas and paint snapshots. Launch no native window, editor or game. Leave native capture outside the window, application switching, monitor transitions, keyboard focus visibility and interaction feel for later manual acceptance. Record which host paths were simulated.
- [x] Retain the [first-version budgets](MonaControlComposition.md#first-version-performance-criteria) and [four-row reference](MonaControlComposition.md#stage-4-evidence). Compare stable hover, crossing sibling cells, capture drag and popup opening separately. Record median, p95, reference spread and outliers. Check zero repeated enter or leave, no idle option rebuilding, no reshaping on color changes and path work bounded by changed branches after hit testing. Keep unmatched complex edits unverified and cold startup informational.
- [x] Update widget and Details ownership documents, record evidence on final relevant inputs and close only after routing, cancellation and production controls pass. Preserve historical results and the existing default application paths.

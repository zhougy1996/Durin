# Mona Details Migration Plan

Summary: Migrate the existing Details workflow to Mona, starting with camera component editing and shared workspace history.

Last reviewed: 2026-12-25

Status: Active
Completed:

## Current Status

[M1](../Roadmaps/MonaRetainedEditorUI.md#milestones) is active after the [Outliner pilot](Archive/2026-12/MonaEditorPanelAcceptance.md#stage-4-decide-and-publish). Stages 0 and 1 passed focused correctness checks. Stage 2 is active. Mona uses the shared Actor layout, collapsible groups and search. Reflected structs now expand into typed child rows, including relative location, rotation, scale and camera settings. Dynamic arrays expose indexed children, add, insert, remove and move actions. Supported rows offer per-field reset and evaluate boolean, enum and numeric edit conditions. Read-only inspection retains search. Supported hard, soft and weak reference rows can select compatible assets or Actors in the inspected world. Reference actions include selection, navigation, copy and paste, and single-item drag and drop. On 2026-12-25 the owner deferred live editor checks to Stage 3 because the development machine is busy. Use focused correctness tests for Stages 1 and 2 without launching the editor. Investigate obvious bottlenecks as they arise. Keep both ImGui defaults, the feature freeze and the Windows opt-in companion.

## Goal

Edit the same targets through either panel using the existing selection, property handles, validation and transactions. Preserve fallback without losing an edit or recording it twice. M2 owns docking and default adoption.

## Implementation Stages

### Stage 0: Verify camera bindings and workspace history

- [x] Use the [component layout](../../Engine/Source/Editor/DurinEd/Private/PropertyEditor/RetainedPropertyLayout.cpp) for relative X/Y/Z and camera field of view. Check live setters and gizmo motion, cancellation, release before refresh, selection changes and stale control rejection. Keep passive reads out of history.
- [x] Route buttons and shortcuts through the toolkit history commands. Keep text history local. Verify preview, one transaction per committed drag, cancellation and cross-panel replay. Run focused ViewportTests and the four-row Release comparison under the [test workflow](../Agents/Testing.md).

On 2026-12-25 the Debug LevelEditor build and 82 Release ViewportTests passed (Details targeting, transform proxy, gizmo and Mona Outliner). The camera test moves the parent independently, then checks world-space gizmo replay and relative property replay against the live component.

The [camera row analyzer](../../Tools/MonaReview/review.py) verified three paired Release runs per workload with 180 warmup and 600 measured frames each. Per-run p95 CPU time for four rows in microseconds was:

| Workload | ImGui | Mona |
| --- | --- | --- |
| Idle | 4.4–4.6 | 0.2 |
| Continuous X drag | 9.9–11.3 | 14.4–16.9 |

These synthetic roots exclude window presentation. The drag cost warrants checking in the editor before considering optimization.

### Stage 1: Make selection independent of ImGui Details

- [x] Inventory [DetailsPanel](../../Engine/Source/Editor/LevelEditor/Private/Panels/DetailsPanel.cpp) behavior. Reuse selection and component targeting for Actor, component, empty, deleted and read-only targets. Test Outliner and viewport selection with ImGui Details absent, including edit settlement before switching targets.

The [Level Editor inspection contract](../Editor/Architecture/LevelEditing/LevelEditorDetails.md#retained-component-pilot) covers shared targeting. ImGui retains World Partition inspection without an Actor, primary Actor aggregation, volume multi-edit, component management and property search. Mona exposes Actor and component selection independently. Property parity remains in Stage 2.

On 2026-12-25, 16 Release ViewportTests passed on the Stage 1 changes over `48e429f51`. Coverage included Details targeting (excluding the camera benchmark), context selection, Outliner tree selection and `ViewportPickAndRetainedOutlinerShareDetailsSelectionWithoutReplay`. The latter drives the viewport, retained picker and Outliner without an ImGui Details panel. Live reopening remains in Stage 3.

### Stage 2: Migrate existing property workflows

- [x] Project supported Actor and component properties from the [shared layout](../Editor/Architecture/PropertyEditing/PropertyDetailsViews.md#layout-cache-and-search). Keep component groups, category order, root transform suppression, search and per-owner refresh. Verify filtered edits and history without changing selection.
- [x] Preserve nested group expansion across search. Edit direct hard references through shared asset queries and typed property handles. Check class and lifetime rejection, clear, undo and redo.
- [x] Extract the Mona reference control into DurinEd. Share soft path inspection and explicit load with ImGui. Display and clear live or expired weak references through Property Editor.
- [x] Assign weak assets through AssetPicker and search the inspected world for Actor fields. Revalidate choices before committing and preserve selection, cancellation, focus and typed history.
- [x] Support Use Selected, Browse to Target, reference copy and paste, and single-item drops through the shared picker and property handles. Allow locking the inspection target while selecting another Actor.
- [x] Add per-leaf reset for supported scalar and reference rows. Share boolean edit conditions and read-only checks with Property Editor. Keep read-only targets searchable.
- [x] Compile shared EditCondition expressions and evaluate live enum and numeric comparisons, negation, grouping and logical combinations. Check invalid expressions, permission changes and history.
- [x] Expand editable structs through shared child handles. Replace the location and field-of-view adapters. Check nested search, grouping, sibling preservation, reset, cancellation and history. Keep quaternion storage coefficients hidden.
- [x] Expose Roll, Pitch and Yaw through shared quaternion child handles. Verify degree display, single-axis reset, cancellation across angle boundaries, external writes and history.
- [x] Add shared dynamic array handles and element editing. Exercise actor tags, nested post-process settings, stale row rejection, element validation and structural undo/redo. Keep both views on the same mutation path.
- [ ] Continue one workflow at a time through Property Editor. Cover remaining scalar metadata, fixed arrays, maps, custom drawers and existing multi-selection behavior. Check validation, cancellation, refresh and history with each slice. Add a generic control only when the current workflow needs it.

On 2026-12-25 the Stage 2 changes over `f5e8f1ab5` passed 277 Release EditorObjectTests and 249 Release ViewportTests. The [Actor tests](../../Engine/Tests/Native/EngineTests/Private/Viewport/ViewportCustomizationTests.cpp) cover curated mesh categories, two camera owners, generated exclusions, search focus and cancellation, direct setters, undo/redo and stale input. No editor session ran.

On 2026-12-25 the changes over `9297133a6` passed 277 Release EditorObjectTests, 251 ViewportTests and 55 EditorShellTests. MaterialEditor and MainFrame built. [Details tests](../../Engine/Tests/Native/EngineTests/Private/Viewport/DetailsSelectionTests.cpp) cover nested collapse and search restoration, picker open and dismissal, typed texture replacement, invalid proposals, clear and history. Live asset selection remains deferred to Stage 3.

On 2026-12-25 the changes over `8173b5792` passed 870 Release tests across CoreObjectTests, CorePropertyValueSnapshotTests, CoreTransactionContractTests, EditorPropertyTests, EditorObjectTests, ViewportTests and EditorShellTests. The [picker test](../../Engine/Tests/Native/EngineTests/Private/Editor/SoftObjectPropertyViewTests.cpp) uses a temporary asset to check class rejection, selection without loading, explicit load, keyboard focus, clear and undo. [Reference tests](../../Engine/Tests/Native/EngineTests/Private/ReflectedPropertyViewTests.cpp) check transient weak visibility, expiry, clearing and live target history. No editor session ran.

On 2026-12-25 the changes over `ffe3c5909` passed 610 Release tests across EditorPropertyTests, EditorObjectTests, ViewportTests, EditorShellTests and StaticMeshMaterialTests. Five opt-in comparison cases were skipped. AssetForgeBuiltins, MaterialEditor and MainFrame built. [Picker tests](../../Engine/Tests/Native/EngineTests/Private/Editor/SoftObjectPropertyViewTests.cpp) cover stale catalog entries, weak asset history and expiry, hard Actor identity and soft subobject paths. [Details tests](../../Engine/Tests/Native/EngineTests/Private/Viewport/DetailsSelectionTests.cpp) cover cancellation and Actor replacement while the picker is open. No editor session ran.

On 2026-12-25 the changes over `dcc7613c7` passed 883 Release tests across MonaCoreBoundaryTests, MonaViewportTests, ContentBrowserWorkflowTests, EditorPropertyTests, EditorObjectTests, ViewportTests, EditorShellTests and StaticMeshMaterialTests. Five opt-in comparisons were skipped. MainFrame, AssetForgeBuiltins and MaterialEditor built. Headless checks covered selection locking, typed assignment, injected clipboard and navigation callbacks, stale sources, and desktop drag release and cancellation. Verify the system clipboard, browser scrolling and live cross-window gestures in Stage 3.

On 2026-12-25 the changes over `fe0c993ac` passed 1,011 Win64 Release tests across EditorPropertyTests, EditorObjectTests, ViewportTests, WorldTests, MaterialGraphEditingTests and MaterialEditorInteractionTests. Five opt-in comparisons were skipped. MainFrame, DurinPython and MaterialEditor built. Headless checks covered per-axis, reference and boolean reset, undo and redo, hidden field refresh, negation, invalid conditions, denied writes and read-only search. No editor session ran. Compound conditions, container defaults and whole-struct reset remain open.

On 2026-12-25 the changes over `252136a54` passed 840 Win64 Release cases across EditorObjectTests, EditorPropertyTests, WorldTests and ViewportTests. Five opt-in comparisons were skipped. The [expression tests](../../Engine/Tests/Native/EngineTests/Private/ReflectedPropertyViewTests.cpp) cover enum identity, 64-bit numeric boundaries, grouping and invalid operands. [Mona Details tests](../../Engine/Tests/Native/EngineTests/Private/Viewport/DetailsSelectionTests.cpp) cover sky light refresh permissions, rejected writes and resets, owner isolation, undo and redo. Only ViewportTests required a rerun after correcting its history fixture. Engine, DurinEd and LevelEditor linked. No editor session ran.

On 2026-12-25 the struct editing slice over `65033af64` replaced component-specific numeric bindings with shared Property Editor child handles. Location and scale axes, projection, view distance, post-process fields and linear color channels use the same traversal. Color rows honor HideAlpha. Container editing and rotation presentation were left open in that slice. Release EditorObjectTests, EditorPropertyTests, ViewportTests, MaterialGraphEditingTests and MaterialEditorInteractionTests passed 727 cases with five opt-in cases skipped. MainFrame, DurinPython and MaterialEditor built. No editor was launched.

On 2026-12-25 the [rotation slice](../Editor/Architecture/PropertyEditing/ReflectedPropertyEditing.md#quaternion-editing) over `594b75791` added a reflected editor projection and typed quaternion reads and writes. The Core Euler conversion preserves double precision and resolves both pitch poles. Release CoreUtilityTests, EditorObjectTests, EditorPropertyTests, ViewportTests, MaterialGraphEditingTests and MaterialEditorInteractionTests passed 855 cases with five opt-in cases skipped. MainFrame, DurinPython and MaterialEditor built. No editor was launched.

On 2026-12-25 the [dynamic array slice](../Editor/Architecture/PropertyEditing/ReflectedPropertyEditing.md#container-edits) over `5845f25b1` added indexed handles and shared structural transactions. CoreDObject now supports order-preserving moves. Both Details paths validate nested leaf bounds and post-process material references at publication. The Release all build passed. CorePropertyValueSnapshotTests, CorePropertyChangeTests, CoreTransactionContractTests, EditorObjectTests, EditorPropertyTests, ViewportTests, MaterialGraphEditingTests and MaterialEditorInteractionTests passed 790 cases with five opt-in cases skipped. The in-memory Mona test exercised filtered add, remove and undo without launching the editor.

### Stage 3: Accept the Details pilot

- [ ] In Sandbox open **Window → Panels → Mona Details**. With ImGui Details closed, select an authored camera component in Mona, then reopen ImGui Details and verify the component stays selected. Compare both panels during viewport motion, cancel a second drag, then undo and redo the first without reselecting. Check field of view text, selection handoff and closing during an edit.
- [ ] Verify selection with ImGui Details closed, then reopen it to check fallback. Compare external changes, PIE and close/reopen behavior.
- [ ] Check idle and continuous X control drag for visible stalls, lag or memory growth. Keep gizmo motion separate. Use the paired capture below to investigate suspected bottlenecks. M1 has no absolute timing target.
- [ ] Publish the owner decision and carry workspace integration into M2.

#### Live capture

On 2026-12-25, Release Sandbox at `ac6f5adf2` exited normally with `--exit-after-ticks=1000`. The [review tool](../../Tools/MonaReview/review.py) accepted `editor --start 360` on `Build/MonaDetailsStartup-ac6f5adf2.csv` (1,002 foreground frames and 1,002 ImGui samples). This verifies capture and shutdown only. Desktop automation timed out before panel interaction.

Set `DURIN_MONA_REVIEW` to a fresh absolute CSV path under `Build/` and leave `DURIN_MONA_FRAMES_ONLY` unset. In one foreground Release Sandbox session keep the viewport, ImGui host and Mona Details companion unchanged. Mark idle and continuous X control drag separately. Allow 180 warmup frames and 600 measured frames per interval. Close normally to flush the capture.

Run [compare_details.py](../../Tools/MonaReview/compare_details.py) with the CSV and `--idle I --drag D` using zero-based indices of the first measured frames among frame records. It reports raw frame intervals, counts frames over the 60 Hz budget and shows native snapshot reuse. Verify the gesture separately. Record event-to-correct-present latency and settled process private bytes independently of these counters.

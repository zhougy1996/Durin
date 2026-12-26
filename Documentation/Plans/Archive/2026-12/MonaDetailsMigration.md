# Mona Details Migration Plan

Summary: Migrate the existing Details workflow to Mona, starting with camera component editing and shared workspace history.

Last reviewed: 2026-12-26

Status: Archived
Completed: 2026-12-26

## Current Status

The owner accepted [M1](../../../Roadmaps/MonaRetainedEditorUI.md) as a Windows opt-in pilot on 2026-12-26 after the Stage 3 Release checks. Keep ImGui Details and World Outliner as docked defaults and fallbacks. M2 owns workspace integration, the matched performance comparison and the decision to switch defaults.

## Goal

Edit the same targets through either panel using the existing selection, property handles, validation and transactions. Preserve fallback without losing an edit or recording it twice. M2 owns docking and default adoption.

## Implementation Stages

### Stage 0: Verify camera bindings and workspace history

- [x] Use the [component layout](../../../../Engine/Source/Editor/DurinEd/Private/PropertyEditor/RetainedPropertyLayout.cpp) for relative X/Y/Z and camera field of view. Check live setters and gizmo motion, cancellation, release before refresh, selection changes and stale control rejection. Keep passive reads out of history.
- [x] Route buttons and shortcuts through the toolkit history commands. Keep text history local. Verify preview, one transaction per committed drag, cancellation and cross-panel replay. Run focused ViewportTests and the four-row Release comparison under the [test workflow](../../../Agents/Testing.md).

On 2026-12-25 the Debug LevelEditor build and 82 Release ViewportTests passed (Details targeting, transform proxy, gizmo and Mona Outliner). The camera test moves the parent independently, then checks world-space gizmo replay and relative property replay against the live component.

The [camera row analyzer](../../../../Tools/MonaReview/review.py) verified three paired Release runs per workload with 180 warmup and 600 measured frames each. Per-run p95 CPU time for four rows in microseconds was:

| Workload | ImGui | Mona |
| --- | --- | --- |
| Idle | 4.4–4.6 | 0.2 |
| Continuous X drag | 9.9–11.3 | 14.4–16.9 |

These synthetic roots exclude window presentation. The drag cost warrants checking in the editor before considering optimization.

### Stage 1: Make selection independent of ImGui Details

- [x] Inventory [DetailsPanel](../../../../Engine/Source/Editor/LevelEditor/Private/Panels/DetailsPanel.cpp) behavior. Reuse selection and component targeting for Actor, component, empty, deleted and read-only targets. Test Outliner and viewport selection with ImGui Details absent, including edit settlement before switching targets.

The [Level Editor inspection contract](../../../Editor/Architecture/LevelEditing/LevelEditorDetails.md#retained-component-pilot) covers shared targeting. ImGui retains World Partition inspection without an Actor, primary Actor aggregation, volume multi-edit, component management and property search. Mona exposes Actor and component selection independently. Property parity remains in Stage 2.

On 2026-12-25, 16 Release ViewportTests passed on the Stage 1 changes over `48e429f51`. Coverage included Details targeting (excluding the camera benchmark), context selection, Outliner tree selection and `ViewportPickAndRetainedOutlinerShareDetailsSelectionWithoutReplay`. The latter drives the viewport, retained picker and Outliner without an ImGui Details panel. Live reopening remains in Stage 3.

### Stage 2: Migrate existing property workflows

- [x] Project supported Actor and component properties from the [shared layout](../../../Editor/Architecture/PropertyEditing/PropertyDetailsViews.md#layout-cache-and-search). Keep component groups, category order, root transform suppression, search and per-owner refresh. Verify filtered edits and history without changing selection.
- [x] Preserve nested group expansion across search. Edit direct hard references through shared asset queries and typed property handles. Check class and lifetime rejection, clear, undo and redo.
- [x] Extract the Mona reference control into DurinEd. Share soft path inspection and explicit load with ImGui. Display and clear live or expired weak references through Property Editor.
- [x] Assign weak assets through AssetPicker and search the inspected world for Actor fields. Revalidate choices before committing and preserve selection, cancellation, focus and typed history.
- [x] Support Use Selected, Browse to Target, reference copy and paste, and single-item drops through the shared picker and property handles. Allow locking the inspection target while selecting another Actor.
- [x] Add per-leaf reset for supported scalar and reference rows. Share boolean edit conditions and read-only checks with Property Editor. Keep read-only targets searchable.
- [x] Compile shared EditCondition expressions and evaluate live enum and numeric comparisons, negation, grouping and logical combinations. Check invalid expressions, permission changes and history.
- [x] Expand editable structs through shared child handles. Replace the location and field-of-view adapters. Check nested search, grouping, sibling preservation, reset, cancellation and history. Keep quaternion storage coefficients hidden.
- [x] Expose Roll, Pitch and Yaw through shared quaternion child handles. Verify degree display, single-axis reset, cancellation across angle boundaries, external writes and history.
- [x] Add shared dynamic array handles and element editing. Exercise actor tags, nested post-process settings, stale row rejection, element validation and structural undo/redo. Keep both views on the same mutation path.
- [x] Add shared map handles and typed string editing. Check key collisions, indexed removal after rehash, enum exhaustion, cancellation, stale input and structural history.
- [x] Bind root and nested fixed arrays through shared collection handles. Verify placement, named indices, cancellation, reset and history.
- [x] Apply scalar metadata through shared property handles and numeric controls. Check exact integer limits, typed input, slider guidance, vector constraints and history.
- [x] Project custom drawers from the registered layout in category order. Cover search, disabled and stale commands, diagnostics, material overrides and spline history.
- [x] Edit common fields from customized layouts through multi-object handles. Check mixed values, per-owner validation and cancellation, selection changes, reset and grouped history.
- [x] Edit dynamic arrays through shared multi-object handles and collection rows. Support common indices, mixed lengths, append, insert, remove, move and clear. Check stale rows, cancellation, validation and grouped history.
- [x] Edit Maps across selected owners by common key. Check different iteration orders, mixed values, batch add, remove and rename, duplicate rejection and grouped history.
- [x] Supply multi-object context to registered custom drawers. Let each customization opt into compatible operations and test diagnostics, command admission and history. Keep single-owner actions unavailable for ambiguous selections.

On 2026-12-25 the Stage 2 changes over `f5e8f1ab5` passed 277 Release EditorObjectTests and 249 Release ViewportTests. The [Actor tests](../../../../Engine/Tests/Native/EngineTests/Private/Viewport/ViewportCustomizationTests.cpp) cover curated mesh categories, two camera owners, generated exclusions, search focus and cancellation, direct setters, undo/redo and stale input. No editor session ran.

On 2026-12-25 the changes over `9297133a6` passed 277 Release EditorObjectTests, 251 ViewportTests and 55 EditorShellTests. MaterialEditor and MainFrame built. [Details tests](../../../../Engine/Tests/Native/EngineTests/Private/Viewport/DetailsSelectionTests.cpp) cover nested collapse and search restoration, picker open and dismissal, typed texture replacement, invalid proposals, clear and history. Live asset selection remains deferred to Stage 3.

On 2026-12-25 the changes over `8173b5792` passed 870 Release tests across CoreObjectTests, CorePropertyValueSnapshotTests, CoreTransactionContractTests, EditorPropertyTests, EditorObjectTests, ViewportTests and EditorShellTests. The [picker test](../../../../Engine/Tests/Native/EngineTests/Private/Editor/SoftObjectPropertyViewTests.cpp) uses a temporary asset to check class rejection, selection without loading, explicit load, keyboard focus, clear and undo. [Reference tests](../../../../Engine/Tests/Native/EngineTests/Private/ReflectedPropertyViewTests.cpp) check transient weak visibility, expiry, clearing and live target history. No editor session ran.

On 2026-12-25 the changes over `ffe3c5909` passed 610 Release tests across EditorPropertyTests, EditorObjectTests, ViewportTests, EditorShellTests and StaticMeshMaterialTests. Five opt-in comparison cases were skipped. AssetForgeBuiltins, MaterialEditor and MainFrame built. [Picker tests](../../../../Engine/Tests/Native/EngineTests/Private/Editor/SoftObjectPropertyViewTests.cpp) cover stale catalog entries, weak asset history and expiry, hard Actor identity and soft subobject paths. [Details tests](../../../../Engine/Tests/Native/EngineTests/Private/Viewport/DetailsSelectionTests.cpp) cover cancellation and Actor replacement while the picker is open. No editor session ran.

On 2026-12-25 the changes over `dcc7613c7` passed 883 Release tests across MonaCoreBoundaryTests, MonaViewportTests, ContentBrowserWorkflowTests, EditorPropertyTests, EditorObjectTests, ViewportTests, EditorShellTests and StaticMeshMaterialTests. Five opt-in comparisons were skipped. MainFrame, AssetForgeBuiltins and MaterialEditor built. Headless checks covered selection locking, typed assignment, injected clipboard and navigation callbacks, stale sources, and desktop drag release and cancellation. Verify the system clipboard, browser scrolling and live cross-window gestures in Stage 3.

On 2026-12-25 the changes over `fe0c993ac` passed 1,011 Win64 Release tests across EditorPropertyTests, EditorObjectTests, ViewportTests, WorldTests, MaterialGraphEditingTests and MaterialEditorInteractionTests. Five opt-in comparisons were skipped. MainFrame, DurinPython and MaterialEditor built. Headless checks covered per-axis, reference and boolean reset, undo and redo, hidden field refresh, negation, invalid conditions, denied writes and read-only search. No editor session ran. Compound conditions, container defaults and whole-struct reset remain open.

On 2026-12-25 the changes over `252136a54` passed 840 Win64 Release cases across EditorObjectTests, EditorPropertyTests, WorldTests and ViewportTests. Five opt-in comparisons were skipped. The [expression tests](../../../../Engine/Tests/Native/EngineTests/Private/ReflectedPropertyViewTests.cpp) cover enum identity, 64-bit numeric boundaries, grouping and invalid operands. [Mona Details tests](../../../../Engine/Tests/Native/EngineTests/Private/Viewport/DetailsSelectionTests.cpp) cover sky light refresh permissions, rejected writes and resets, owner isolation, undo and redo. Only ViewportTests required a rerun after correcting its history fixture. Engine, DurinEd and LevelEditor linked. No editor session ran.

On 2026-12-25 the struct editing slice over `65033af64` replaced component-specific numeric bindings with shared Property Editor child handles. Location and scale axes, projection, view distance, post-process fields and linear color channels use the same traversal. Color rows honor HideAlpha. Container editing and rotation presentation were left open in that slice. Release EditorObjectTests, EditorPropertyTests, ViewportTests, MaterialGraphEditingTests and MaterialEditorInteractionTests passed 727 cases with five opt-in cases skipped. MainFrame, DurinPython and MaterialEditor built. No editor was launched.

On 2026-12-25 the [rotation slice](../../../Editor/Architecture/PropertyEditing/ReflectedPropertyEditing.md#quaternion-editing) over `594b75791` added a reflected editor projection and typed quaternion reads and writes. The Core Euler conversion preserves double precision and resolves both pitch poles. Release CoreUtilityTests, EditorObjectTests, EditorPropertyTests, ViewportTests, MaterialGraphEditingTests and MaterialEditorInteractionTests passed 855 cases with five opt-in cases skipped. MainFrame, DurinPython and MaterialEditor built. No editor was launched.

On 2026-12-25 the [dynamic array slice](../../../Editor/Architecture/PropertyEditing/ReflectedPropertyEditing.md#container-edits) over `5845f25b1` added indexed handles and shared structural transactions. CoreDObject now supports order-preserving moves. Both Details paths validate nested leaf bounds and post-process material references at publication. The Release all build passed. CorePropertyValueSnapshotTests, CorePropertyChangeTests, CoreTransactionContractTests, EditorObjectTests, EditorPropertyTests, ViewportTests, MaterialGraphEditingTests and MaterialEditorInteractionTests passed 790 cases with five opt-in cases skipped. The in-memory Mona test exercised filtered add, remove and undo without launching the editor.

On 2026-12-25 the [map slice](../../../Editor/Architecture/PropertyEditing/ReflectedPropertyEditing.md#container-edits) over `6affd7726` passed the Win64 Debug `all` build. CoreObjectTests, CorePropertyValueSnapshotTests, CorePropertyChangeTests and CoreTransactionContractTests passed before the final editor-only gesture adjustment. Their inputs were unchanged. EditorObjectTests, EditorPropertyTests, ViewportTests, EditorShellTests, MaterialGraphEditingTests, MaterialEditorInteractionTests and PythonReflectionIntegrationTests passed again after that adjustment. In total 1,119 cases passed and five opt-in capture cases were skipped. No editor was launched.

On 2026-12-25 the [fixed array slice](../../../Editor/Architecture/PropertyEditing/ReflectedPropertyEditing.md#container-edits) over `6bb689b7f` passed 900 Win64 Debug cases across EditorObjectTests, EditorPropertyTests, ViewportTests, EditorShellTests, MaterialEditingPersistenceTests, MaterialGraphEditingTests, MaterialEditorInteractionTests and PythonReflectionIntegrationTests. Five cases were skipped. Headless checks covered indexed layout overrides, scalar cancellation and reset, and collision queries after editing a named channel and replaying history.

On 2026-12-25 the [scalar metadata slice](../../../Editor/Architecture/PropertyEditing/ReflectedPropertyEditing.md#retained-numeric-properties) over `58c5e5557` passed the Win64 Debug `all` build. MonaCoreBoundaryTests, MonaViewportTests, EditorObjectTests, EditorPropertyTests, ViewportTests, EditorShellTests, MaterialEditingPersistenceTests, MaterialGraphEditingTests, MaterialEditorInteractionTests and PythonReflectionIntegrationTests passed 1,067 cases with five skipped. Headless checks covered signed and unsigned extremes, 17-digit precision, text-only input, nested vector bounds, cancellation and history.

On 2026-12-25 the [custom drawer slice](../../../Editor/Architecture/PropertyEditing/PropertyDetailsViews.md#object-view-customization) over `4bafba283` passed the Win64 Debug `all` build. StaticMeshSceneVulkanTests also built and linked without running. AssetDetailCustomizationTests, EditorShellTests, ViewportTests, EditorObjectTests, EditorPropertyTests, StaticMeshMaterialTests and SplineTests passed 707 cases with five skipped. Headless checks covered row placement, search, live diagnostics, host handoff, registration changes, stale commands and undo. The editor stayed closed.

On 2026-12-25 the [multi-selection slice](../../../Editor/Architecture/PropertyEditing/ReflectedPropertyEditing.md#multiple-objects) over `81e78d412` passed the Win64 Debug `all` build. EditorPropertyTests, ViewportTests, EditorObjectTests, MonaCoreBoundaryTests, MonaViewportTests, EditorShellTests, AssetDetailCustomizationTests, MaterialGraphEditingTests, MaterialEditingPersistenceTests, MaterialEditorInteractionTests, PythonReflectionIntegrationTests, TextureTests, WorldTests, StaticMeshMaterialTests and SplineTests passed 1,600 cases with five skipped. Headless checks covered distinct preview baselines, batch rejection before publication, common fixed slots, mixed checkbox and numeric input, stale handoff and history. The editor stayed closed.

On 2026-12-25 the [dynamic array multi-selection slice](../../../Editor/Architecture/PropertyEditing/ReflectedPropertyEditing.md#container-edits) over `e4a906eaa` passed the Win64 Debug `all` build. EditorPropertyTests, ViewportTests, EditorObjectTests, MonaCoreBoundaryTests, MonaViewportTests, EditorShellTests, AssetDetailCustomizationTests, MaterialGraphEditingTests, MaterialEditingPersistenceTests, MaterialEditorInteractionTests, PythonReflectionIntegrationTests, TextureTests, WorldTests, StaticMeshMaterialTests and SplineTests passed 1,603 cases with five skipped. Headless checks covered equal and mixed lengths, per-owner append and clear, indexed edits, nested numeric validation and cancellation, structural notifications, secondary-owner changes, stale input and grouped undo/redo. The editor stayed closed.

On 2026-12-25 the final Stage 2 changes over `f36798ddc` passed 708 Win64 Debug cases across EditorPropertyTests, ViewportTests, EditorObjectTests, EditorShellTests, AssetDetailCustomizationTests, StaticMeshMaterialTests and MaterialEditorInteractionTests. Five opt-in viewport comparisons were skipped. [Map tests](../../../../Engine/Tests/Native/EngineTests/Private/Editor/ReflectedPropertyContainerTests.cpp) cover key intersections, rehash, mixed values, collision rejection, preview cancellation, stale actions and grouped history. [Drawer tests](../../../../Engine/Tests/Native/EngineTests/Private/Viewport/ViewportCustomizationTests.cpp) cover per-owner diagnostics, ambiguous placements, secondary permissions, selection handoff and undo of external component overrides. No editor session ran.

The local reference was UE 5.8.2 CL 56702186. Under `Editor/PropertyEditor`, compare `Private/PropertyHandleImpl.cpp` and `Private/ItemPropertyNode.cpp` with `Public/DetailLayoutBuilder.h`. Durin resolves common keys across every owner instead of relying on matching traversal indices or the primary map's default key check. As with UE's `GetObjectsBeingCustomized`, drawer targets can differ from the selected Actors.

### Stage 3: Accept the Details pilot

- [x] In Sandbox open **Window → Panels → Mona Details**. With ImGui Details closed, select an authored camera component in Mona, then reopen ImGui Details and verify the component stays selected. Compare both panels during viewport motion, cancel a second drag, then undo and redo the first without reselecting. Check field of view text, selection handoff and closing during an edit.
- [x] Verify selection with ImGui Details closed, then reopen it to check fallback. Compare external changes, PIE and close/reopen behavior.
- [x] Check idle and continuous X control drag for visible stalls, lag or memory growth. Keep gizmo motion separate. Use the paired capture below to investigate suspected bottlenecks. M1 has no absolute timing target.
- [x] Publish the owner decision and carry workspace integration into M2.

#### Acceptance evidence

Win64 Release Sandbox over `6bfb5583b` with the Stage 3 fixes passed on 2026-12-26. The final build used the original Sandbox configuration and no probes. On GrayboxStage15, desktop clicks opened **Window → Panels → Mona Details** twice with a title-bar close in between. The first window disappeared and one new window opened. Both showed Graybox_Floor at (0, 0, −0.250), matching docked Details.

The camera checks used temporary in-process input and observation probes in Release Sandbox. On WaterBodiesDemo, Mona selected the camera component with ImGui Details closed. Reopening ImGui kept the component. Both panels tracked the viewport X drag from −9 to −9.146627, cancellation of a second drag at −9.287488, undo and redo without reselection. A separate X control drag committed at −7.9. Selection changes and closing during preview restored −9 without adding history. FOV text changed 60 to 73, undo restored 60 and an external change to 56 refreshed the row. Both panels followed the PIE copy. Mona exposed no numeric controls in read-only PIE and restored 17 after stopping and reselecting.

Two failures changed the implementation. Exiting during a drag retired history before the toolkit could restore its preview. [Editor shutdown](../../../Editor/Architecture/Framework/EditorSubsystems.md#host-contract) now offers deactivation while recording is still available. Repeated drag runs exited normally, including mid-gesture. Preparing native packets before viewport input delayed the retained update by a frame. [Frame construction](../../../Runtime/Application/RuntimeLifecycle.md#frame-lifecycle) now prepares them after immediate callbacks.

The Release `all` build passed. Win64 Debug EditorOperationTests, ViewportTests, EditorObjectTests, EditorShellTests, MonaViewportTests and EditorPropertyTests passed 998 cases with seven skipped. The passing cases include a new [preview shutdown regression](../../../../Engine/Tests/Native/EngineTests/Private/Editor/AssetEditorLifecycleTests.cpp).

#### Live capture

On GPUInstanceCulling64, the local `Build/M1Stage3/perf5.csv` capture used a 3840×2064 host, 2916×1866 viewport and 760×960 companion. Both foreground intervals used 180 warmup frames and 600 measured frames. All 810 injected X moves retained capture and matched the property value.

| Interval | First frame | Median ms | p95 ms | Max ms | Frames over 16.67 ms | Native snapshot reuse |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Idle | 339 | 2.1380 | 3.0091 | 6.6422 | 0 | 100% |
| Continuous X drag | 1249 | 2.1043 | 2.9803 | 5.4144 | 0 | 0% |

For all 600 measured changes the row matched the edited value, the same frame produced a fresh native packet and the successful present serial advanced. Input to RHI present receipt measured 6.28 ms median, 7.81 ms p95 and 9.67 ms maximum. This excludes physical scanout. Later background frames are outside both intervals. Private bytes rose during warmup and repeated edits, then moved from 1,184,481,280 to 1,186,586,624 between ticks 11,400 and 15,000. An earlier 19,800-tick run held at 1,179,230,208 from ticks 13,200 to 18,600. These bounded samples do not establish long-term memory behavior.

On 2026-12-25, Release Sandbox at `ac6f5adf2` exited normally with `--exit-after-ticks=1000`. The [review tool](../../../../Tools/MonaReview/review.py) accepted `editor --start 360` on `Build/MonaDetailsStartup-ac6f5adf2.csv` (1,002 foreground frames and 1,002 ImGui samples). This verifies capture and shutdown only. Desktop automation timed out before panel interaction.

Set `DURIN_MONA_REVIEW` to a fresh absolute CSV path under `Build/` and leave `DURIN_MONA_FRAMES_ONLY` unset. In one foreground Release Sandbox session keep the viewport, ImGui host and Mona Details companion unchanged. Mark idle and continuous X control drag separately. Allow 180 warmup frames and 600 measured frames per interval. Close normally to flush the capture.

Run [compare_details.py](../../../../Tools/MonaReview/compare_details.py) with the CSV and `--idle I --drag D` using zero-based indices of the first measured frames among frame records. It reports raw frame intervals, counts frames over the 60 Hz budget and shows native snapshot reuse. Verify the gesture separately. Record event-to-correct-present latency and settled process private bytes independently of these counters.

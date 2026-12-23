# Mona Details Architecture Plan

Summary: Separate component property definitions, edit state and Mona controls while preserving the existing camera pilot.

Last reviewed: 2026-12-23

Status: Archived
Completed: 2026-12-23

## Current Status

The [pilot review](MonaPilotAcceptance.md#current-status) keeps immediate Details and direct game rendering as defaults. The user deferred further live acceptance. Keep this work window-free and preserve the [outstanding checks](MonaPilotAcceptance.md#deferred-acceptance) for any later expansion.

Completed through `471b8d22c`. [FMonaDetails](../../../../Engine/Source/Editor/LevelEditor/Private/Panels/MonaDetails.cpp) adapts the ordered DurinEd descriptions to controls and owns window and listener lifetime. Numeric metadata interpretation, binding and refresh run without a widget tree. The original [Details layout](../../../../Engine/Source/Editor/DurinEd/Public/PropertyEditor/DetailLayoutBuilder.h) retains its property and custom draw paths.

### Stage 0 decision

The local UE 5.8 reference (CL 53629095) delegates ticking to the custom builder in `PropertyEditor/Private/DetailCustomBuilderRow.cpp`. In `DetailCustomizations/Private/ComponentTransformDetails.cpp`, the builder adds custom rows, samples relative values in `Tick` and binds slider begin/end separately. `CameraDetails.cpp` uses an ordinary FieldOfView property row with projection-dependent visibility. Keep those responsibilities separate. The Durin pilot still edits one explicit component with its existing visibility policy.

[Actor component customization](../../../../Engine/Source/Editor/LevelEditor/Private/Customizations/ActorComponentDetails.cpp) presents root location as an external vector and aggregates component layouts. [DetailLayoutBuilder](../../../../Engine/Source/Editor/DurinEd/Private/PropertyEditor/DetailLayoutBuilder.cpp) stores object properties and immediate custom drawers. Enumerating this actor layout would neither identify the selected component's three scalar leaves nor safely materialize drawers without rendering. Keep these paths intact. Share numeric metadata interpretation with [PropertyView](../../../../Engine/Source/Editor/DurinEd/Private/PropertyEditor/PropertyView.cpp) and describe the four leaves beside their existing binding. Keep labels separate from widget spacing.

LevelEditor validates selection and write access and settles edits before switching targets. The binding resolves the relative vector or projection member, handles detached axis previews and submits through the existing session. Keep direct setters observable and use property notifications and history to invalidate rows. No new layout registry, event bus or undo owner is needed.

### Stage 1 evidence

Win64 Debug on `e426b6f60` plus the row changes. EditorObjectTests and EditorPropertyTests passed 282 cases (CTest prefix 20261223-154937). The widget-free checks cover property identities, optional FOV, unavailable FOV on a scene component and metadata. ViewportTests passed 51 filtered selection, companion, proxy, gizmo and benchmark cases (20261223-155034). `Build/MonaP4/V1/ArchitectureRows.csv` validated 9,360 samples. The median paired drag increase was 25.1 µs. Both arms now consume the same row descriptions.

### Stage 2 evidence

On `2f884ce16` plus the refresh changes, `FComponentNumberRefresh` owns pending updates and last model values. It publishes only to a passive sink. The host retains listener registration, target validity and edit settlement. The widget-free test checks coalescing, owner isolation, simultaneous silent and notified writes, and binding release on clear. Simulated companion tests include document detachment during capture, a late release, reattachment, close, save and destruction. The test detaches the document through the level context without loading a real map. Win64 Debug passed 51 filtered ViewportTests cases (20261223-155305) and 282 EditorObjectTests and EditorPropertyTests cases (20261223-155321).

### Stage 3 evidence

The Stage 2 runs cover the final source revision. Only documentation changed afterward. The Engine and Sandbox source and test inventory found consumers in DurinEd, LevelEditor, EditorObjectTests, EditorPropertyTests and ViewportTests, with none in Sandbox. The ViewportTests build linked DurinEd and LevelEditor (20261223-155245). No runtime module or temporary probe changed.

The offline analyzer validated all 9,360 samples in `Build/MonaP4/V1/ArchitectureRefresh.csv`. After 180 warmup frames per arm, each of three pairs retained 600 samples. Median paired row CPU deltas were −64.9 µs idle and +25.1 µs dragging. Direct median spreads were 0.1 and 1.8 µs. Both deltas meet the 50 µs allowance. Median refresh costs were 1.0 and 12.8 µs. This is a simulated control drag, with no evidence about live frame pacing or presentation.

## Goal

Make the same three location axes and optional camera field of view testable without a window or widget tree. Keep selection and scene policy in LevelEditor, reflected values and editing in DurinEd, and widget presentation in the Mona adapter. Keep MonaCore independent of editor reflection and transactions.

Preserve the [component pilot contract](../../../Editor/Architecture/LevelEditing/LevelEditorDetails.md#retained-component-pilot). Keep the current field set, interaction behavior and opt-in entry point. Exclude shell migration, new property types, multi-selection, game changes and new caches.

## Implementation Stages

### Stage 0: Identify reusable Details contracts

- [x] Trace relative location and camera projection from selection through [Details customization](../../../Editor/Architecture/PropertyEditing/PropertyDetailsViews.md#object-view-customization), metadata, handle creation, preview and replay in both hosts. Identify which decisions are duplicated and which belong to a component customization.
- [x] Compare the local UE 5.8 PropertyEditor and component transform customization boundaries. Record where Durin needs different ownership for object lifetimes, retained controls or immediate draw callbacks.
- [x] Decide whether existing layout entries expose enough data without drawing. Prefer reusing them. If a custom callback hides required data, extract only the shared property description needed by these rows. Document the dependency direction and rejected alternatives before changing APIs. Avoid a second layout registry or transaction system.

### Stage 1: Describe the existing rows without widgets

- [x] Using the Stage 0 decision, resolve the edited owner, member and leaf, order, labels, units, range, step and precision independently of control creation. Preserve component-specific getters in the binding and read numeric constraints from the existing metadata where available.
- [x] Add window-free tests for three scene rows, four camera rows, unavailable fields and absent, generated, multi-actor or read-only selections. Verify ordered property identities and formatting against existing behavior. Keep the distinction between the presented actor and edited component.
- [x] Have the companion build controls from the tested descriptions. Remove duplicate field lists and field-specific formatting branches from the window host. Keep custom immediate drawers working without invoking them from retained code.

### Stage 2: Separate refresh and edit lifetime from presentation

- [x] With the row identities established, route property events, direct setter changes and history replay through one refresh path. Keep the inexpensive unchanged-value comparison and reflected validation on change. Unchanged rows must leave active text and drag state alone.
- [x] Reuse the [edit session lifecycle](../../../Editor/Architecture/PropertyEditing/ReflectedPropertyEditing.md#edit-session-lifecycle). Test preview, release without a final delta, cancel, save, undo and redo. One committed gesture produces one history entry. Silent updates produce none.
- [x] Exercise selection replacement, component destruction, map teardown and close during editing. Reject callbacks from retired rows, release listeners and avoid keeping old objects alive. Verify this with a window-free model test and the existing simulated companion tests.

### Stage 3: Verify parity and publish ownership

- [x] Follow the [testing workflow](../../../Agents/Testing.md) for affected Details, property session, viewport gizmo and history tests. For shared API changes, inventory and migrate consumers in Engine and Sandbox and [build affected targets](../../../Agents/BuildAndRun.md).
- [x] Repeat the [four-row benchmark](MonaPilotStability.md#live-binding-cost-without-a-window) on the production binding and refresh path. Validate captures with [the offline analyzer](../../../../Tools/MonaReview/review.py). Report idle and drag separately under the existing [first-release criteria](MonaAdoptionReview.md#first-release-criteria). Investigate regressions before handoff.
- [x] Update the owning Details documentation with the final boundaries and lifecycle. Remove superseded code and temporary instrumentation. Close after window-free parity and dependency checks pass. Leave both defaults and deferred live gates unchanged.

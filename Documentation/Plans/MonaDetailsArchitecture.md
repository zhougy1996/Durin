# Mona Details Architecture Plan

Summary: Separate component property definitions, edit state and Mona controls while preserving the existing camera pilot.

Last reviewed: 2026-12-23

Status: Active
Completed:

## Current Status

The [pilot review](MonaPilotAcceptance.md#current-status) keeps immediate Details and direct game rendering as defaults. The user deferred further live acceptance. Keep this work window-free and preserve the [outstanding checks](MonaPilotAcceptance.md#deferred-acceptance) for any later expansion.

[FMonaDetails](../../Engine/Source/Editor/LevelEditor/Private/Panels/MonaDetails.cpp) owns the companion window, selection, history callbacks, row construction and numeric formatting. Its rows pair a concrete [component binding](../../Engine/Source/Editor/DurinEd/Private/PropertyEditor/ComponentNumberEdit.cpp) with a numeric drag control. The original [Details layout](../../Engine/Source/Editor/DurinEd/Public/PropertyEditor/DetailLayoutBuilder.h) supports both properties and custom draw callbacks. The two paths already use reflected handles and edit sessions.

## Goal

Make the same three location axes and optional camera field of view testable without a window or widget tree. Keep selection and scene policy in LevelEditor, reflected values and editing in DurinEd, and widget presentation in the Mona adapter. Keep MonaCore independent of editor reflection and transactions.

Preserve the [component pilot contract](../Editor/Architecture/LevelEditing/LevelEditorDetails.md#retained-component-pilot). Keep the current field set, interaction behavior and opt-in entry point. Exclude shell migration, new property types, multi-selection, game changes and new caches.

## Implementation Stages

### Stage 0: Identify reusable Details contracts

- [ ] Trace relative location and camera projection from selection through [Details customization](../Editor/Architecture/PropertyEditing/PropertyDetailsViews.md#object-view-customization), metadata, handle creation, preview and replay in both hosts. Identify which decisions are duplicated and which belong to a component customization.
- [ ] Compare the local UE 5.8 PropertyEditor and component transform customization boundaries. Record where Durin needs different ownership for object lifetimes, retained controls or immediate draw callbacks.
- [ ] Decide whether existing layout entries expose enough data without drawing. Prefer reusing them. If a custom callback hides required data, extract only the shared property description needed by these rows. Document the dependency direction and rejected alternatives before changing APIs. Avoid a second layout registry or transaction system.

### Stage 1: Describe the existing rows without widgets

- [ ] Using the Stage 0 decision, resolve the edited owner, member and leaf, order, labels, units, range, step and precision independently of control creation. Preserve component-specific getters in the binding and read numeric constraints from the existing metadata where available.
- [ ] Add window-free tests for three scene rows, four camera rows, unavailable fields and absent, generated, multi-actor or read-only selections. Verify ordered property identities and formatting against existing behavior. Keep the distinction between the presented actor and edited component.
- [ ] Have the companion build controls from the tested descriptions. Remove duplicate field lists and field-specific formatting branches from the window host. Keep custom immediate drawers working without invoking them from retained code.

### Stage 2: Separate refresh and edit lifetime from presentation

- [ ] With the row identities established, route property events, direct setter changes and history replay through one refresh path. Keep the inexpensive unchanged-value comparison and reflected validation on change. Unchanged rows must leave active text and drag state alone.
- [ ] Reuse the [edit session lifecycle](../Editor/Architecture/PropertyEditing/ReflectedPropertyEditing.md#edit-session-lifecycle). Test preview, release without a final delta, cancel, save, undo and redo. One committed gesture produces one history entry. Silent updates produce none.
- [ ] Exercise selection replacement, component destruction, map teardown and close during editing. Reject callbacks from retired rows, release listeners and avoid keeping old objects alive. Verify this with a window-free model test and the existing simulated companion tests.

### Stage 3: Verify parity and publish ownership

- [ ] Follow the [testing workflow](../Agents/Testing.md) for affected Details, property session, viewport gizmo and history tests. For shared API changes, inventory and migrate consumers in Engine and Sandbox and [build affected targets](../Agents/BuildAndRun.md).
- [ ] Repeat the [four-row benchmark](MonaPilotStability.md#live-binding-cost-without-a-window) on the production binding and refresh path. Validate captures with [the offline analyzer](../../Tools/MonaReview/review.py). Report idle and drag separately under the existing [first-release criteria](MonaAdoptionReview.md#first-release-criteria). Investigate regressions before handoff.
- [ ] Update the owning Details documentation with the final boundaries and lifecycle. Remove superseded code and temporary instrumentation. Close after window-free parity and dependency checks pass. Leave both defaults and deferred live gates unchanged.

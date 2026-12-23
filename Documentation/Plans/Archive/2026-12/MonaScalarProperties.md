# Mona Scalar Properties Plan

Summary: Establish a retained numeric property path for ordinary float and int32 members, independent of the ImGui Details presentation.

Last reviewed: 2026-12-23

Status: Archived
Completed: 2026-12-23

## Current Status

The [numeric binding](../../../../Engine/Source/Editor/DurinEd/Public/PropertyEditor/NumericPropertyEdit.h) accepts an editable reflected float or int32 member. The retained form receives its layout from LevelEditor. The four production rows and both defaults are unchanged. Only the headless fixtures supply the new scalar layouts.

### Stage 1 and 2 evidence

The handle-only tests (20261223-160210) established preview, commit and history replay for both owners before extraction. A boundary test exposed the cloud component's intentional priority clamp to ±1000. Keep normalization in the component and display the accepted value. A separate unrestricted member covers both int32 endpoints. The tests also cover rejected proposals, net-zero edits, cancellation, weak lifetime, metadata and changes to editability. No new history implementation was needed.

The shared row owns its labels and holds the reflected binding separately. FOV shares float reads and writes with ordinary members. Only the component customization knows how to preserve adjacent coordinates and sample direct component getters.

### Stage 3 evidence

The simulated Mona root used the same host for both layouts. It checked pointer and keyboard input, accepted values, Escape, capture cancellation, history replay, target replacement and close. Existing component tests cover retired callbacks and teardown. The binding and refresh implementation have no UI or frame dependencies. The companion still uses its existing window host.

DurinEd owns the next slice. Discover ordered ordinary rows from reflection, including visibility and read-only state, before expanding the LevelEditor layout. Retire legacy code by capability:

- Move actor and component custom rows (including spline, cloud and material slots) to retained layouts before removing the old LevelEditor Details entry point.
- Migrate generic assets, texture settings, material parameters, instances and collections in their owning editors before removing the shared immediate Details view.
- Replace view-based custom drawers and function actions, and cover remaining types including booleans, enums, references and containers before removing the immediate layout builder and property view. Keep the underlying handles and sessions.

### Stage 4 evidence

Engine and Sandbox source and test searches found affected consumers in DurinEd, LevelEditor and native editor tests only. The final headless builds and tests passed in ViewportTests (Details targeting, selection, transform proxy and gizmo, 20261223-161236), EditorObjectTests and EditorPropertyTests (274 and 12 cases, 20261223-161255). No native window, editor or game was launched.

The row analyzer checked 9,360 samples in `Build/MonaP4/V1/ScalarFinal.csv` with 180 warmup and 600 measured frames per arm. Across three pairs, median retained minus direct CPU time was −62.3 µs idle and +34.2 µs dragging. Direct median spreads were 0.5 and 0.7 µs. Both deltas meet the 50 µs allowance. Median refresh costs were 1.3 and 13.6 µs.

The separate `ScalarFinal.csv.scalars.csv` measured one live row at a time without controls. After 180 warmup frames, 600 samples per type gave median/p95 refresh costs of 3.5/6.2 µs for float and 3.5/6.1 µs for int32. Unchanged samples published nothing. These measurements do not cover live presentation.

### Stage 0 findings

Local UE 5.8.0, CL 53629095, under `Engine/Source/Editor/PropertyEditor/Private/UserInterface/PropertyEditor/`:

- `SPropertyEditorTableRow.cpp` selects `SPropertyEditorNumeric<T>` by supported reflected type. In `SPropertyEditorNumeric.h`, `Supports` checks the property node and type. The numeric widget reads through `IPropertyHandle` and leaves the value unset on an unsuccessful read.
- `TNumericPropertyParams<T>` supplies separate hard and slider bounds plus movement parameters to `SNumericEntryBox<T>`. The presentation handles display units. Slider movement skips unchanged values, uses interactive non-transactable writes and settles a single gesture on release, including a final write when needed.
- Durin already provides [typed handles](../../../../Engine/Source/Editor/DurinEd/Private/PropertyEditor/PropertyHandle.cpp) for float and int32. They reject value accessors and validate a detached draft before publication. [FPropertyEditSession](../../../../Engine/Source/Editor/DurinEd/Public/PropertyEditor/PropertyEditSession.h) supplies the interactive flags and finalization. Use its completion path once. Copying UE's final write on top of it risks duplicate notifications. The [session destructor](../../../../Engine/Source/Editor/DurinEd/Private/PropertyEditor/PropertyEditSession.cpp) calls `Finish(false)`, so abandoning an edit requires explicit cancellation.
- The [legacy layout](../../../../Engine/Source/Editor/DurinEd/Public/PropertyEditor/DetailLayoutBuilder.h) stores private entries and draws through `FPropertyView`. [Custom drawers](../../../../Engine/Source/Editor/DurinEd/Public/PropertyEditor/DetailCustomization.h) also require that view. New retained rows should resolve from property identities without constructing that view, replaying draw callbacks or translating ImGui frame state.

## Goal

One retained numeric row should serve two unrelated owners from a supplied property handle. Prove this with [DCameraComponent.PostProcessBlendWeight](../../../../Engine/Source/Runtime/Engine/Public/Components/CameraComponent.h), a float clamped to 0–1, and [DVolumetricCloudComponent.Priority](../../../../Engine/Source/Runtime/Engine/Public/Components/VolumetricCloudComponent.h), a signed int32 with [existing history coverage](../../../../Engine/Tests/Native/EngineTests/Private/Editor/ReflectedPropertyContainerTests.cpp). Keep example property names in fixtures and explicit layout declarations only.

Limit this slice to one object and ordinary editable scalar members. Keep the existing camera pilot's four visible rows and both defaults unchanged. Exercise new rows in window-free fixtures. Defer arrays, bitmasks, enums, multi-selection, arbitrary accessor-backed values, full Details migration and the [outstanding live checks](MonaPilotAcceptance.md#deferred-acceptance).

## Implementation Stages

### Stage 0: Compare numeric editing contracts

- [x] Trace UE type selection, handle reads, metadata, slider preview and completion. Compare Durin's typed handle, draft validation, session lifetime and current component customization.
- [x] Choose the retained row as the replacement boundary. Keep selection policy in LevelEditor, reflected editing in DurinEd and presentation in Mona. The new path must work without ImGui initialization.

### Stage 1: Prove typed scalar editing without widgets

- [x] Start with the two real properties above. Resolve handles with `MakePropertyHandle` and test typed reads, preview, commit, undo and redo before adding an abstraction. Use the same tests to establish what the existing handle and session can guarantee.
- [x] Select the scalar operation from reflected kind once when binding. Reuse the [edit session lifecycle](../../../Editor/Architecture/PropertyEditing/ReflectedPropertyEditing.md#edit-session-lifecycle). Reject missing or incompatible fields, unsupported accessors, invalid owners and non-editable targets. Preserve unavailable values instead of displaying zero.
- [x] Keep source values typed through comparison and publication. At the control boundary cover non-finite and out-of-range floats, exact int32 limits, negative values and fractional proposals. Prevent silent integer truncation. Test a rejected preview, a return to the original value and a release without a final delta. Require one undo record per net edit and none for cancellation or no change.
- [x] Record any lower-layer defect with a failing case. Fix it at its owner or replace the incompatible contract before connecting controls. Avoid parallel transaction stacks and property-specific setter switches.

### Stage 2: Separate ordinary rows from component customizations

- [x] Extract the smallest common numeric description and edit operations supported by Stage 1. Replace the concrete component dependency in the retained row and refresh path. Keep property identity distinct from display text. A new ordinary member of either type must require no new enum, widget class or host branch.
- [x] Use [typed metadata](../../../../Engine/Source/Editor/DurinEd/Private/PropertyEditor/PropertyNumberMetadata.h) for units, steps, precision and bounds. Check ordinary defaults against [PropertyView](../../../../Engine/Source/Editor/DurinEd/Private/PropertyEditor/PropertyView.cpp) (float step 0.05, precision 3, integer step 1). Keep slider guidance separate from hard validation. Preserve the existing transform step and FOV metadata.
- [x] Route the nested FOV leaf through the shared float operation where its parent editability and notification path survive. Keep vector axis drafts and fresh sibling reads in the transform customization. Preserve cheap direct-setter observation for existing rows. Define and test how ordinary rows observe notified writes, silent changes and history replay without per-field polling code in the panel.
- [x] Verify owner isolation, field order, read-only transitions and weak lifetime without widgets. Remove superseded component-only plumbing once its consumers use the new path.

### Stage 3: Exercise the retained adapter and retirement boundary

- [x] Bind both examples to [MNumericDrag](../../../../Engine/Source/Runtime/Mona/Public/Widgets/MControls.h) in a simulated widget root. Exercise pointer and keyboard edits, capture loss, Escape, selection replacement, owner destruction and close. Settle or cancel explicitly before detaching. Reject callbacks from retired rows and verify no lingering owner or listener.
- [x] Confirm the model has no ImGui, MonaImGui, widget or frame-submission dependency. The adapter may know the control and gesture phases. Keep property names, transaction policy and type dispatch out of the window host and reflection out of MonaCore.
- [x] Inventory remaining legacy callers by capability, including custom drawers and unsupported property types. Record the next replacement slice and what must migrate before deleting each old entry point. Remove obsolete internal APIs when their last consumer moves. Avoid permanent compatibility wrappers.

### Stage 4: Validate and document the new boundary

- [x] Follow the [testing](../../../Agents/Testing.md) and [build](../../../Agents/BuildAndRun.md) workflows. Cover EditorObjectTests, EditorPropertyTests and targeted ViewportTests. Search Engine and Sandbox source and tests for shared API consumers and build affected targets. Use no native windows, editor launches or game runs.
- [x] Repeat the unchanged [four-row benchmark](MonaDetailsArchitecture.md#stage-3-evidence) on the final path. Report ordinary scalar costs separately. Check bounded owner reads and idle refresh, and retain the [existing criteria](MonaAdoptionReview.md#first-release-criteria) for comparable measurements.
- [x] Update [Details ownership](../../../Editor/Architecture/LevelEditing/LevelEditorDetails.md#retained-component-pilot) and the [property editing contract](../../../Editor/Architecture/PropertyEditing/ReflectedPropertyEditing.md). Close when both scalar fixtures, the original four rows and history regressions pass, dependency checks are recorded and the remaining migration work has an owner.

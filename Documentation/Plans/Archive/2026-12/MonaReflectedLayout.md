# Mona Reflected Layout Plan

Summary: Generate ordered, grouped numeric Details rows from reflection and compose them with explicit component customizations in the Mona companion.

Last reviewed: 2026-12-23

Status: Archived
Completed: 2026-12-23

## Current Status

[Mona Scalar Properties](MonaScalarProperties.md#current-status) proved typed editing on two unrelated owners. The [companion](../../../../Engine/Source/Editor/LevelEditor/Private/Panels/MonaDetails.cpp) now uses [BuildComponentNumberRows](../../../../Engine/Source/Editor/DurinEd/Private/PropertyEditor/RetainedPropertyLayout.cpp) to compose the custom block and reflected fields. The default editor and game settings are unchanged.

### Stages 1–3 evidence

The inherited fixture verifies stable order, duplicate labels, interleaved full paths, metadata, fallback names, transient and array exclusions, locked fields and identity-based replacement. The access fixture covers preview interruption and undo. Failed reads recover through a refresh request. The simulated 160-pixel-high surface scrolls to the camera and cloud fields via Tab, edits by keyboard and pointer, and exercises history, Escape, capture loss, target replacement and close. A passive row leaves focus to the history buttons. Existing tests exercise destruction and teardown.

DurinEd composes the custom block and defaults in a single traversal by excluding claimed identities before grouping. LevelEditor selects the layout function. No registration system or immediate property view is involved.

### Stage 4 evidence

Consumer searches across Engine and Sandbox found DurinEd, LevelEditor and native editor tests only. Final Win64 Debug runs passed 54 targeted ViewportTests (20261223-162915), 275 EditorObjectTests and 12 EditorPropertyTests (20261223-162935). Test builds covered both editor modules. Only documentation changed afterward. No native windows, editor launches or game runs were used. [Live acceptance](MonaPilotAcceptance.md#deferred-acceptance) remains separate.

The first run exposed repeated permission resolution during passive refresh. Reuse the live owner to check access. Since reads no longer test editability, the direct reference now requests permission explicitly before drawing each of the same four controls. Compare within each pair. The analyzer validated 9,360 samples in `Build/MonaP4/V1/LayoutFinal.csv`. After 180 warmup and 600 measured frames per arm, three pairs gave median retained minus direct changes of −55.3 µs idle and +48.9 µs dragging. Direct median spreads were 5.5 and 13.2 µs. Both pass the [50 µs allowance](MonaAdoptionReview.md#first-release-criteria), with little drag margin.

`LayoutFinal.csv.layout.csv` measures layout construction and passive refresh separately without widgets, with 180 warmup and 600 measured samples per owner. Camera (5 rows) took 118.6/214.4 µs to build and 4.2/12.7 µs to refresh (median/p95). Cloud (9 rows) took 167.4/274.8 µs to build and 14.5/24.6 µs to refresh. Refresh only visits registered rows, performs no discovery and published no unchanged samples.

### Stage 0 findings

Local UE 5.8 source under `Engine/Source/Editor/PropertyEditor/Private/` shows the following sequence.

1. `FObjectPropertyNode::InternalInitChildNodes` in `ObjectPropertyNode.cpp` walks reflected fields and collects categories. `PropertyEditorHelpers::ShouldBeVisible` considers edit flags, instance restrictions and inline condition toggles. `OrderPropertiesFromMetadata` handles DisplayPriority and DisplayAfter, bounding retries for missing or cyclic dependencies.
2. `SDetailsViewBase::UpdateSinglePropertyMap` builds the default map first. `DetailLayoutHelpers.cpp` adds eligible nodes to their categories. The view then queries custom layouts and calls `GenerateDetailLayout`. `DetailLayoutBuilderImpl.cpp` filters hidden categories and orders generated categories. Numeric widget selection comes later in `SPropertyEditorTableRow.cpp`.
3. Durin's [ForEachProperty](../../../../Engine/Source/Runtime/CoreDObject/Private/DObject/Class.cpp) visits the base chain first with IncludeInherited, then each local field list. [Typed metadata](../../../../Engine/Source/Runtime/CoreDObject/Public/DObject/Property.h) supplies Category, DisplayName, ToolTip and numeric settings. It lacks UE's ordering keys. Preserve traversal order within groups. Do not extend code generation for this slice.
4. The [current layout builder](../../../../Engine/Source/Editor/DurinEd/Private/PropertyEditor/DetailLayoutBuilder.cpp) filters Edit and Transient, supports category paths and suppresses claimed rows. Its private rows and draw callbacks depend on the immediate view. Build the retained layout independently in DurinEd. [Handle reads and access checks](../../../../Engine/Source/Editor/DurinEd/Private/PropertyEditor/PropertyHandle.cpp) are separate, while [BindScalar](../../../../Engine/Source/Editor/DurinEd/Private/PropertyEditor/NumericPropertyEdit.cpp) currently requires editability. Preserve readable values when access changes.

### Stage 2 access decision

The first permission-transition run (20261223-162353) proved that restoring a preview after the object revokes CanEditChange is itself a denied write. Respect the [session contract](../../../Editor/Architecture/PropertyEditing/ReflectedPropertyEditing.md#edit-session-lifecycle). End the gesture, report lost access and retain the last published value with its undo record. Ordinary cancellation while writable still restores the original value without history.

## Goal

On the existing opt-in Mona Details surface, select one authored scene component and automatically show its supported direct scalar fields alongside the existing custom rows. Adding a reflected Edit float or int32 must require no panel, layout or registry edit. Keep existing selection and world access policy, the default Details panel and game settings unchanged.

DurinEd owns discovery, grouping, property identity, binding and refresh. LevelEditor supplies the selected target and composes component customizations. Mona consumes display data and gestures. Keep the layout usable on a plain reflected object without any window system. No ImGui compatibility adapter, shared immediate row format, global customization registry or duplicated transaction system.

Limit automatic discovery to direct, non-array float and int32 members. Defer nested expansion, accessor-backed scalars, other types, multi-selection, search, collapsible categories, virtualization and removal of the legacy editor. Keep [live acceptance](MonaPilotAcceptance.md#deferred-acceptance) separate.

## Implementation Stages

### Stage 0: Trace default layout and customization ownership

- [x] Compare UE enumeration, visibility, ordering, customization and widget selection with Durin reflection, handle access and the retained layout entry point. Record the ownership and scope above.

### Stage 1: Discover ordered members without widgets

- [x] Start with a base and derived test object. Walk IncludeInherited once per layout build. Require Edit, exclude Transient and unsupported storage or kinds. Share the numeric binding's structural support check. Keep ReadOnly candidates. Prove an additional scalar appears without registering its name.
- [x] Carry reflected member identity within the target, category path, label and tooltip through discovery. Prefer DisplayName, falling back to the reflected name. Use the same reflected member for handle creation and verify identity on inherited fields. Never key by label or retain raw instance addresses across forms.
- [x] Group by full category path, preserving first eligible occurrence and member traversal order. Render pipe-separated paths as breadcrumbs and use General for an empty path. Check interleaved categories, duplicate labels, identical leaf category names under different parents, empty groups and repeatable output. Use ordered storage for output.

### Stage 2: Separate readable values from edit permission

- [x] Bind Stage 1 members through existing handles. Distinguish an unsupported field (omitted), a readable locked field (value displayed without input), and a failed read (unavailable). Check ReadOnly and CanEditChange before starting or continuing edits. Preserve typed validation, metadata, weak ownership and [session finalization](../../../Editor/Architecture/PropertyEditing/ReflectedPropertyEditing.md#edit-session-lifecycle).
- [x] Test locked → editable → locked on the same target, including an access change during preview. Verify the Stage 2 access decision, recover after a temporary failed read, and handle object loss. Recheck access even when the value is unchanged. Queue structural changes until after passive refresh. Do not enumerate the class or rebuild the form each frame.
- [x] Resolve [camera blend weight](../../../../Engine/Source/Runtime/Engine/Public/Components/CameraComponent.h) under Post Process and [cloud priority](../../../../Engine/Source/Runtime/Engine/Public/Components/VolumetricCloudComponent.h) under Activation without naming either in production layout code. Verify accepted values, external writes and history replay.

### Stage 3: Compose the component layout and connect the companion

- [x] Apply explicit customizations after discovery and before final ordering. A customization may claim a member by reflected identity. Test a scalar replacement appears once and leaves no empty group. Preserve the existing custom block first, including fresh vector drafts and nested FOV. Keep ordinary categories stable after suppression.
- [x] Supply the composed layout from [LevelEditor](../../../../Engine/Source/Editor/LevelEditor/Private/FLevelEditorToolkit.cpp). Replace the hand-authored scalar fixture layout in [Details tests](../../../../Engine/Tests/Native/EngineTests/Private/Viewport/DetailsSelectionTests.cpp) with the production path. Exercise both components through a simulated root, including scrolling to later groups, keyboard and drag edits, Escape, undo/redo and close. Ensure read-only rows cannot capture input.
- [x] Verify target switching during preview, owner destruction, stale callbacks and listener cleanup. Check that empty or disallowed selections expose no editable rows. Keep reflection, property names and transaction decisions out of the window and runtime widgets.

### Stage 4: Validate and document automatic layout

- [x] Follow the [build](../../../Agents/BuildAndRun.md) and [test](../../../Agents/Testing.md) workflows. Search Engine and Sandbox consumers of changed APIs. Cover EditorObjectTests, EditorPropertyTests and targeted ViewportTests for Details, selection, transform proxy and gizmo. Use only headless tests and simulated input. Launch no native window, editor or game.
- [x] Keep the [four-row reference](MonaScalarProperties.md#stage-4-evidence) comparable using the custom block alone. Apply the existing paired allowance there. Separately report layout build time, row count and steady refresh for camera and cloud. Check one discovery per build, no idle re-enumeration, no unchanged publications and bounded live-owner reads. Record timings without a new absolute startup gate.
- [x] Update [Details ownership](../../../Editor/Architecture/LevelEditing/LevelEditorDetails.md#retained-component-pilot) and the [editing contract](../../../Editor/Architecture/PropertyEditing/ReflectedPropertyEditing.md#retained-numeric-properties). Close after the production layout passes both component fixtures, inheritance and permission tests, existing history coverage and dependency review. Record outstanding live checks separately.

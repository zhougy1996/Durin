# Mona Property Types Plan

Summary: Generalize retained Details rows and select numeric, Boolean and enum editors for reflected members, adding double, bool and enum support.

Last reviewed: 2026-12-23

Status: Archived
Completed: 2026-12-23

## Current Status

[Mona Reflected Layout](MonaReflectedLayout.md#current-status) proved discovery, custom claims and passive refresh. [RetainedPropertyLayout](../../../../Engine/Source/Editor/DurinEd/Public/PropertyEditor/RetainedPropertyLayout.h) now binds each row to a numeric, Boolean or enum editor. [MonaDetails](../../../../Engine/Source/Editor/LevelEditor/Private/Panels/MonaDetails.cpp) visits that binding to create the value control. The default editor, selection gate and runtime settings remain unchanged.

### Stages 1–3 evidence

Handle tests preceded integration (20261223-163624). Streaming source and cloud fixtures cover typed writes, precision, normalization, notifications, enclosing history and replay. The signed enum fixture round-trips −7 and 2^54 + 1 under identical labels. It displays unknown −97 without submitting it. Two different descriptors with the same backing value cannot exchange choices.

The production sky light and cloud forms exercise control selection, undo/redo, silent writes, target replacement and dismissal. The refresh registry retains a typed update callback per row. Only layout construction enumerates choices. [Mona controls](../../../../Engine/Source/Runtime/Mona/Public/Widgets/MControls.h) share button activation behavior. The inline combo uses a tentative highlight and submits an index only on confirmation. Place independent controls tests in MonaViewportTests, which links Mona. MonaCoreBoundaryTests stays independent of concrete controls.

### Stage 4 evidence

Win64 Debug headless runs passed 55 targeted ViewportTests (20261223-164910), 277 EditorObjectTests and 12 EditorPropertyTests (20261223-164931). The four focused MonaViewportTests (20261223-164712) cover the final control sources. Subsequent changes were confined to editor refresh and tests. The last test-only extension for mixed discovery and foreign enum rejection passed in isolation (20261223-165059). This is 348 distinct cases. No native windows, editor launches or game runs were used.

The Engine and Sandbox consumer search found one handle implementation. Test builds covered Mona, DurinEd and LevelEditor. MaterialEditor, Launch and Sandbox also built (20261223-164942). No old numeric row or refresh callers remain.

The first mixed run measured +50.1 µs on drag. The final path reuses the resolved owner for forced access checks and resolves the four benchmark bindings before timing either arm. The analyzer validated 9,360 samples in `Build/MonaP4/V1/TypesFinal.csv`. Across three pairs with 180 warmup and 600 measured frames per arm, the median retained minus direct changes were −55.9 µs idle and +32.0 µs dragging. Direct median spreads were 7.0 and 5.6 µs. Both changes meet the 50 µs allowance.

The companion `TypesFinal.csv.layout.csv` records 600 measured samples after 180 warmup frames per owner. The model published no unchanged samples. Median/p95 times in µs exclude widget construction and live presentation.

| Owner | Rows | Layout build | Idle refresh |
| --- | ---: | ---: | ---: |
| Camera | 6 | 144.9 / 265.4 | 6.6 / 15.8 |
| Sky light | 9 | 185.1 / 313.6 | 15.6 / 28.9 |
| Cloud | 13 | 297.9 / 544.6 | 23.3 / 45.8 |


### Stage 0 findings

Local UE 5.8 source under `Engine/Source/Editor/PropertyEditor/Private/`:

- `DetailPropertyRow.cpp` uses separate name and value widgets. `FPropertyHandleBase::CreatePropertyValueWidget` in `PropertyHandleImpl.cpp` delegates to `SPropertyValueWidget`. Its `ConstructPropertyEditorWidget` in `PropertyEditorHelpers.cpp` takes the first matching Supports check. This Details path includes double. The separate `SPropertyEditorTableRow.cpp` list omits that specialization.
- Under `UserInterface/PropertyEditor/`, `SPropertyEditorNumeric.h` matches the reflected numeric type. `SPropertyEditorBool.cpp` reads and writes a bool through its handle, leaving unsuccessful reads undetermined. `SPropertyEditorCombo.cpp` asks the handle for options and distinguishes display text from the submitted value. UE also supports filtered and restricted choices. Durin has no equivalent requirement in this slice.
- Durin's [typed handle](../../../../Engine/Source/Editor/DurinEd/Private/PropertyEditor/PropertyHandle.cpp) initially lacked these three scalar types. Its typed writes already prepare detached drafts, compare snapshots, validate with the owner and notify through one path. The source and test search across Engine and Sandbox found one direct implementation of [IPropertyHandle](../../../../Engine/Source/Editor/DurinEd/Public/PropertyEditor/PropertyHandle.h). Recheck callers before changing overloads.
- [DEnum](../../../../Engine/Source/Runtime/CoreDObject/Public/DObject/Class.h) supplies ordered names, display names and uint64 values. [FEnumProperty](../../../../Engine/Source/Runtime/CoreDObject/Private/DObject/Property.cpp) handles signed and unsigned storage. [MNumericDrag](../../../../Engine/Source/Runtime/Mona/Public/Widgets/MControls.h) already accepts double. [MButton](../../../../Engine/Source/Runtime/Mona/Private/Widgets/MControls.cpp) already handles pointer capture, cancellation and keyboard activation.

## Goal

Generate a mixed form for one selected authored scene component. Keep the existing Transform and camera FOV customizations, group order, selection policy, access rules and opt-in companion. Add direct Edit bool, ordinary reflected enum and double to float and int32. Preserve the existing exclusions for transient fields, arrays and accessor-backed values. Defer bitmasks, dynamic option providers, general nested expansion, multi-selection and changes to the default editor.

DurinEd owns reflected type selection and typed editing. Use one ordered decision at layout build time. Explicit custom rows claim members first. For remaining eligible fields, recognize an enum by its descriptor before considering numeric storage, then bool and supported numbers. Skip unsupported fields. Store the result as one tagged choice of typed row payloads with common identity, group, label and tooltip. Keep the binding and its editor parameters together. A separate kind flag or a collection of nullable bindings permits inconsistent states.

LevelEditor owns target selection and forwards a row to a single value-widget factory. Dispatch on the resolved payload there. Keep reflection, property names and transaction rules out of Mona controls. Replace internal numeric-only APIs as their callers move. No ImGui property view, compatibility wrapper, runtime plugin registry or generic string conversion is required.

## Implementation Stages

### Stage 0: Trace the Details value-widget path and choose boundaries

- [x] Follow UE's Details row through handle creation, ordered control selection, values and options. Check Durin handle coverage, reflection storage, existing controls and representative owners. Record the decisions above.

### Stage 1: Prove typed reads and writes before building controls

- [x] Extend the typed handle path for bool, double and enums. Cover type matching, editability, reads, draft assignment and publication together. Preserve exact overload resolution for existing callers. Validate enum identity and declared membership before writing through FEnumProperty on the detached draft. Never reinterpret enum storage as an integer pointer.
- [x] Use [streaming source](../../../../Engine/Source/Runtime/Engine/Public/WorldPartition/WorldPartitionStreamingSourceComponent.h) bForce2D, Radius and TargetState for mixed handle tests. It derives from DActorComponent, so exercise it without widening the scene-component selection gate. Use [cloud MaximumDistance](../../../../Engine/Source/Runtime/Engine/Private/Components/VolumetricCloudComponent.cpp) to verify owner clamping, units, non-finite rejection and a double value that loses precision as float.
- [x] Prove one ordinary handle write per Boolean activation or accepted choice. Require one undo record per net change and none for unchanged, rejected or cancelled input. Verify replay, notifications and transactions already in progress. Extend the existing numeric preview session for double without narrowing. Check exact signed, sparse and above-2^53 enum values, duplicate labels, foreign choices and unknown stored values. Show an unknown value without automatically rewriting it.

### Stage 2: Generalize discovery and passive refresh

- [x] Replace the numeric-only row collection in [discovery](../../../../Engine/Source/Editor/DurinEd/Private/PropertyEditor/RetainedPropertyLayout.cpp) and [component customization](../../../../Engine/Source/Editor/DurinEd/Private/PropertyEditor/RetainedPropertyLayout.cpp). Keep one inherited traversal, one group ordering rule and one claim check. Carry numeric metadata only in numeric rows. Build ordered enum options once per form with stable identities separate from captions.
- [x] Share owner indexing, dirty paths, history invalidation and generation retirement. Keep typed comparison and display updates within each binding. Preserve the [access contract](../../../Editor/Architecture/PropertyEditing/ReflectedPropertyEditing.md#retained-numeric-properties), including locked, unavailable and recovered values. Do not route bool or enum values through double. No idle rediscovery, option regeneration or unchanged publication.
- [x] Test a mixed [sky light](../../../../Engine/Source/Runtime/Engine/Public/Components/SkyLightComponent.h) layout with bEnabled, Priority, SourceMode and Intensity. Exclude TextureCube and transient bMeasureGPUTime. Check custom replacement, inherited order, read-only changes, silent writes, weak owner lifetime and isolation. Remove superseded numeric-only layout and refresh entry points after migrating consumers.

### Stage 3: Select controls and verify interaction in memory

- [x] Move value-control construction out of the window loop. Reuse MNumericDrag for all three numeric types. Use a labeled toggle with visible state and a single-choice selector showing the accepted caption. Reuse Mona button input behavior. An inline option list inside the scroll surface avoids a second native window. Keep option indices local to the presentation and resolve against the current binding.
- [x] Highlighting a choice must leave the object unchanged. Accept once on explicit selection. Escape, capture loss, focus departure, replacement and close dismiss pending input. Recheck the target, generation and access at submission. Settle any active numeric gesture before a discrete edit. Display the owner's accepted value after every write. Passive updates must never call back into setters.
- [x] In a simulated [Mona root](../../../../Engine/Tests/Native/EngineTests/Private/Viewport/ViewportDisplaySourceTests.cpp), exercise pointer, Tab, Space/Enter, arrow navigation, key repeat, scrolling and dismissal. In [Details tests](../../../../Engine/Tests/Native/EngineTests/Private/Viewport/DetailsSelectionTests.cpp), use the production sky light and cloud layouts. Cover read-only focus exclusion, undo/redo, owner destruction, stale callbacks, close and unchanged transform/FOV behavior.

### Stage 4: Validate and document mixed forms

- [x] Follow the [build](../../../Agents/BuildAndRun.md) and [test](../../../Agents/Testing.md) workflows. Inventory shared API consumers in Engine and Sandbox source and tests, including overload-sensitive calls. Cover affected artifacts, EditorObjectTests, EditorPropertyTests and targeted ViewportTests for retained controls, Details, selection, transform proxy and gizmo. Use only window-free cases. No native windows, editor launches or game runs.
- [x] Repeat the [four-row reference](MonaReflectedLayout.md#stage-4-evidence) with the same custom block and [paired allowance](MonaAdoptionReview.md#first-release-criteria). The last drag delta was +48.9 µs against 50 µs. Report mixed sky light and cloud row counts, layout cost and idle refresh separately. Verify zero idle option rebuilds and no extra history or publications. Do not introduce a startup threshold.
- [x] Update [Details ownership](../../../Editor/Architecture/LevelEditing/LevelEditorDetails.md#retained-component-pilot) and the [editing contract](../../../Editor/Architecture/PropertyEditing/ReflectedPropertyEditing.md). Close after all three new types pass through handles, mixed discovery, control selection and replay on the final implementation. Keep [live acceptance](MonaPilotAcceptance.md#deferred-acceptance) separate.

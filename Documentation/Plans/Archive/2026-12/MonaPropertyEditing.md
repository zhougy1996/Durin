# Mona Property Editing Plan

Summary: Pilot retained Details rows for live scalar and vector edits with the editor's existing property handles, preview sessions and undo history.

Last reviewed: 2026-12-22

Status: Archived
Completed: 2026-12-22

## Current Status

[P2](MonaCommonControls.md) passed user acceptance on Windows. P3E of the [roadmap](../../../Roadmaps/Archive/2026-12/MonaRetainedUI.md) is implemented on Windows. The user confirmed successful manual editor acceptance on 2026-12-22 after the visibility fix in `18ceda7b7`.

### Evidence

On 2026-12-22 the initial pilot Engine tree was `be20fe52db693a4d0c87bc436516e50f92b3a10f` on base `0f5093ed4`. Subsequent changes only record documentation. Win64 Debug editor built all targets. MonaCoreBoundaryTests (11), MonaViewportTests (27), EditorObjectTests (267) and ViewportTests (183) passed. The last test-only additions for rejected handoff and external writes passed a separate ViewportTests rerun. Win64 Debug Game built SandboxGameReceipt, SandboxPluginBuild and EnginePluginBuild. The 180-tick P2 controls run logged native settings presentation and clean exit with unchanged P1 cooked assets.

The [camera fixture](../../../../Engine/Tests/Native/EngineTests/Private/Editor/ReflectedPropertyEditSessionTests.cpp) verified nested ProjectionSettings.FieldOfViewDegrees and reflected x/y/z paths. Vector coordinates use double accessors, so the adapter submits a current vector snapshot via the leaf handle. Tests proved sibling preservation, two interactive notifications followed by one final value notification, outer history ownership and reentrant cancellation. Existing session tests cover retired recordings and failed restoration.

The [headless host](../../../../Engine/Tests/Native/EngineTests/Private/Viewport/DetailsSelectionTests.cpp) mounted the real form with a test level, camera, editor transactor and widget root. Checks include idle snapshot reuse, keyboard edits, pointer capture, selection replacement before release, external writes, undo/redo, close and reopen, save settlement and deletion after cancellation. P1 covers approved host destruction. The separate manual editor checks were confirmed by the user.

### Stage 4 visibility follow-up

After `c41162a83` the user reported blank relative location rows on a static mesh component. The numeric row skipped label paint when it had no finite range bar. Only the bar is now conditional. On 2026-12-22 the editor Mona DLL rebuilt, MonaViewportTests (28) and ViewportTests (183) passed and the Game Mona target built. The new Windows regression checks actual text coverage with no bounds, either single bound, equal bounds and a normal range. The user reported normal behavior on retest.

### Manual acceptance and comparison

The [Level Editor pilot](../../../Editor/Architecture/LevelEditing/LevelEditorDetails.md#retained-component-pilot) passed manual acceptance. For P4 record the preset, GPU, scale, visible rows, viewport size and pacing. Match idle and continuous drag intervals. This pilot covers four numeric rows and a separate native window. It does not establish a performance improvement over the docked panel.

## Goal

Open a modeless **Mona Details** companion from the Level Editor for one selected component. Preview real changes in the scene, accept a changed gesture as one undoable edit, and restore a cancelled preview. Keep the existing Details panel available and unchanged by default. Preserve its save, read-only and selection safeguards.

Use a camera component as the common fixture. Its [FieldOfViewDegrees](../../../../Engine/Source/Runtime/Engine/Public/Components/CameraComponent.h) exercises float values, degrees, 0.1 steps, one displayed decimal and the 1–170 limits. Its inherited [RelativeLocation](../../../../Engine/Source/Runtime/Engine/Public/Components/SceneComponent.h) exercises three independently editable coordinates. Other scene components can expose location alone. Show an explanation for unsupported selections. Defer multi-object editing, general customization, containers, docking, text entry and replacing the immediate panel.

## Ownership

- **MonaCore and Mona** retain the [P2 controls](../../../Runtime/Application/MonaWidgets.md#common-controls) and input path. Extend numeric interaction for fractional values and explicit cancellation. Keep reflection, object lifetimes, transactions and editor commands outside these modules.
- **DurinEd** owns a view-independent adapter over [IPropertyHandle](../../../../Engine/Source/Editor/DurinEd/Public/PropertyEditor/PropertyHandle.h) and [FPropertyEditSession](../../../../Engine/Source/Editor/DurinEd/Public/PropertyEditor/PropertyEditSession.h). Follow the [edit lifecycle](../../../Editor/Architecture/PropertyEditing/ReflectedPropertyEditing.md#edit-session-lifecycle) and [transaction contract](../../../Editor/Architecture/Transactions/Transactors.md). The live property is authoritative.
- **LevelEditor** owns the window, selection binding, command routing and teardown. Reuse [Details targeting](../../../../Engine/Source/Editor/LevelEditor/Private/Panels/DetailsPanel.cpp) and [host transition rules](../../../Editor/Architecture/PropertyEditing/PropertyDetailsViews.md#host-transitions-and-teardown). Keep a single writer across both views.

## Implementation Stages

### Stage 0: Pin the editing contract

- [x] Trace the existing Details path from selection through target resolution, write permissions, property notifications, undo callbacks and pre-save settlement. Identify the owner of native shader preparation and the editor root window. Record the integration points and baseline behavior before adding UI.
- [x] In EditorObjectTests create a transactional camera fixture and use MakePropertyHandle for both members. Prove scalar and vector read, preview, restoration, commit, undo and redo without a UI backend. Capture typed values, notification sequence and history depth before and after each operation.
- [x] Exit with a reproducible fixture and a decision on axis-level publication. Prefer an addressable component path. If only a whole vector is writable, merge into a fresh live value and prove sibling preservation on update and cancellation before enabling the row.

### Stage 1: Support fractional numeric gestures

Requires Stage 0.

- [x] Extend the [numeric control](../../../../Engine/Source/Runtime/Mona/Public/Widgets/MControls.h) while preserving the P2 integer API. Keep typed precision separate from display rounding. Accept finite step, precision, units and optional bounds supplied by the adapter. Derive drag proposals from the starting value and total displacement.
- [x] Compose three labeled coordinates with a stable row identity and one active axis. Support pointer drag, arrow steps, Tab traversal and silent model refresh. Give the host a way to reject or abort a gesture and release capture without starting a second edit.
- [x] Exit with headless tests for fractional steps, negative coordinates, bounds, no drift on refresh, same-tick release, Escape, capture loss and one terminal event per started gesture. Keep P2 controls passing.

### Stage 2: Bind gestures to preview sessions

Requires Stages 0 and 1.

- [x] Bind each gesture to the object, resolved property path, axis and selection generation. Check editability and target identity before every publication. Begin one session on the first change with recording enabled and preview restoration enabled. Send typed proposals through Update. Read back the accepted value after validation or clamping.
- [x] On release commit only a net change. Cancel on return to baseline, Escape, lost ownership or rejection. Compare authoritative typed values. Do not write directly to object storage, open per-frame transactions or replay the last proposal on release.
- [x] Handle deferred finish, stale targets and restore failures explicitly. Settle the prior writer before accepting another. Preserve enclosing history, report errors through the editor, resync from the live target and reject late events. A failed restore must preserve recoverable history and must never write into a replacement object.
- [x] Exit with adapter tests for multiple previews and one final publication, one independent undo entry for a changed gesture, zero entries on successful cancel or no-op, sibling preservation, borrowed transactions, reentrant callbacks and failure recovery.

### Stage 3: Mount and synchronize retained Details

Requires Stage 2.

- [x] Add an opt-in Level Editor action to open or focus one owned native companion. Use the existing surface renderer and approved host shutdown path. Keep the P1 and P2 samples independent. Enforce editor read-only state and generated component restrictions.
- [x] Build rows on target changes. Push property and undo/redo notifications into silent value setters, coalescing reentrant refreshes until publication finishes. Verify that idle ticks preserve the tree and paint snapshot. Prevent echoes between immediate and retained views.
- [x] Before selection replacement, deletion, read-only transition, world replacement, window close or module shutdown, cancel outstanding previews while the original target is still valid. Disconnect callbacks and invalidate pending work. Before save, settle through the editor's existing commit policy and block on failure. Route undo/redo through editor commands and settle active input first.
- [x] Exit with integration tests for view handoff, external writes, undo/redo, save, stale handles, deletion during preview, close during capture, approved host exit and reopening without duplicate subscriptions.

### Stage 4: Qualify the editor pilot

Requires Stage 3.

- [x] Follow the [build](../../../Agents/BuildAndRun.md) and [test](../../../Agents/Testing.md) workflows. Cover MonaCoreBoundaryTests, MonaViewportTests, EditorObjectTests and ViewportTests plus any new owner tests. Build the Windows Debug editor with LevelEditor and DurinEd. Verify game consumers if shared controls change. Record the tested revision, fixture and results.
- [x] Leave interactive acceptance to the user. Compare both views on the same camera. Drag field of view, edit one location axis and verify live results. Undo and redo each completed gesture once. Check Escape, return to origin, focus loss, changing selection mid-drag, independent close, reopening and editor exit. Verify cancelled gestures leave history unchanged.
- [x] Update the owning property and Mona guides. Record comparison inputs for P4, unresolved differences and the fallback.
- [x] Close only after automated and user acceptance. Keep broader migration behind the roadmap review.

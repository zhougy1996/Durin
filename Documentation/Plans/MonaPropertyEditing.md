# Mona Property Editing Plan

Summary: Pilot retained Details rows for live scalar and vector edits with the editor's existing property handles, preview sessions and undo history.

Last reviewed: 2026-12-22

Status: Active
Completed:

## Current Status

[P2](MonaCommonControls.md) passed user acceptance on Windows. P3E of the [roadmap](../Roadmaps/MonaRetainedUI.md) is ready for Stage 0. No implementation or pilot validation has started. The game pilot is independent.

## Goal

Open a modeless **Mona Details** companion from the Level Editor for one selected component. Preview real changes in the scene, accept a changed gesture as one undoable edit, and restore a cancelled preview. Keep the existing Details panel available and unchanged by default. Preserve its save, read-only and selection safeguards.

Use a camera component as the common fixture. Its [FieldOfViewDegrees](../../Engine/Source/Runtime/Engine/Public/Components/CameraComponent.h) exercises float values, degrees, 0.1 steps, one displayed decimal and the 1–170 limits. Its inherited [RelativeLocation](../../Engine/Source/Runtime/Engine/Public/Components/SceneComponent.h) exercises three independently editable coordinates. Other scene components can expose location alone. Show an explanation for unsupported selections. Defer multi-object editing, general customization, containers, docking, text entry and replacing the immediate panel.

## Ownership

- **MonaCore and Mona** retain the [P2 controls](../Runtime/Application/MonaWidgets.md#common-controls) and input path. Extend numeric interaction for fractional values and explicit cancellation. Keep reflection, object lifetimes, transactions and editor commands outside these modules.
- **DurinEd** owns a view-independent adapter over [IPropertyHandle](../../Engine/Source/Editor/DurinEd/Public/PropertyEditor/PropertyHandle.h) and [FPropertyEditSession](../../Engine/Source/Editor/DurinEd/Public/PropertyEditor/PropertyEditSession.h). Follow the [edit lifecycle](../Editor/Architecture/PropertyEditing/ReflectedPropertyEditing.md#edit-session-lifecycle) and [transaction contract](../Editor/Architecture/Transactions/Transactors.md). The live property is authoritative.
- **LevelEditor** owns the window, selection binding, command routing and teardown. Reuse [Details targeting](../../Engine/Source/Editor/LevelEditor/Private/Panels/DetailsPanel.cpp) and [host transition rules](../Editor/Architecture/PropertyEditing/PropertyDetailsViews.md#host-transitions-and-teardown). Keep a single writer across both views.

## Implementation Stages

### Stage 0: Pin the editing contract

- [ ] Trace the existing Details path from selection through target resolution, write permissions, property notifications, undo callbacks and pre-save settlement. Identify the owner of native shader preparation and the editor root window. Record the integration points and baseline behavior before adding UI.
- [ ] In EditorObjectTests create a transactional camera fixture and use MakePropertyHandle for both members. Prove scalar and vector read, preview, restoration, commit, undo and redo without a UI backend. Capture typed values, notification sequence and history depth before and after each operation.
- [ ] Exit with a reproducible fixture and a decision on axis-level publication. Prefer an addressable component path. If only a whole vector is writable, merge into a fresh live value and prove sibling preservation on update and cancellation before enabling the row.

### Stage 1: Support fractional numeric gestures

Requires Stage 0.

- [ ] Extend the [numeric control](../../Engine/Source/Runtime/Mona/Public/Widgets/MControls.h) while preserving the P2 integer API. Keep typed precision separate from display rounding. Accept finite step, precision, units and optional bounds supplied by the adapter. Derive drag proposals from the starting value and total displacement.
- [ ] Compose three labeled coordinates with a stable row identity and one active axis. Support pointer drag, arrow steps, Tab traversal and silent model refresh. Give the host a way to reject or abort a gesture and release capture without starting a second edit.
- [ ] Exit with headless tests for fractional steps, negative coordinates, bounds, no drift on refresh, same-tick release, Escape, capture loss and one terminal event per started gesture. Keep P2 controls passing.

### Stage 2: Bind gestures to preview sessions

Requires Stages 0 and 1.

- [ ] Bind each gesture to the object, resolved property path, axis and selection generation. Check editability and target identity before every publication. Begin one session on the first change with recording enabled and preview restoration enabled. Send typed proposals through Update. Read back the accepted value after validation or clamping.
- [ ] On release commit only a net change. Cancel on return to baseline, Escape, lost ownership or rejection. Compare authoritative typed values. Do not write directly to object storage, open per-frame transactions or replay the last proposal on release.
- [ ] Handle deferred finish, stale targets and restore failures explicitly. Settle the prior writer before accepting another. Preserve enclosing history, report errors through the editor, resync from the live target and reject late events. A failed restore must preserve recoverable history and must never write into a replacement object.
- [ ] Exit with adapter tests for multiple previews and one final publication, one independent undo entry for a changed gesture, zero entries on successful cancel or no-op, sibling preservation, borrowed transactions, reentrant callbacks and failure recovery.

### Stage 3: Mount and synchronize retained Details

Requires Stage 2.

- [ ] Add an opt-in Level Editor action to open or focus one owned native companion. Use the existing surface renderer and approved host shutdown path. Keep the P1 and P2 samples independent. Enforce editor read-only state and generated component restrictions.
- [ ] Build rows on target changes. Push property and undo/redo notifications into silent value setters, coalescing reentrant refreshes until publication finishes. Verify that idle ticks preserve the tree and paint snapshot. Prevent echoes between immediate and retained views.
- [ ] Before selection replacement, deletion, read-only transition, world replacement, window close or module shutdown, cancel outstanding previews while the original target is still valid. Disconnect callbacks and invalidate pending work. Before save, settle through the editor's existing commit policy and block on failure. Route undo/redo through editor commands and settle active input first.
- [ ] Exit with integration tests for view handoff, external writes, undo/redo, save, stale handles, deletion during preview, close during capture, approved host exit and reopening without duplicate subscriptions.

### Stage 4: Qualify the editor pilot

Requires Stage 3.

- [ ] Follow the [build](../Agents/BuildAndRun.md) and [test](../Agents/Testing.md) workflows. Cover MonaCoreBoundaryTests, MonaViewportTests, EditorObjectTests and ViewportTests plus any new owner tests. Build the Windows Debug editor with LevelEditor and DurinEd. Verify game consumers if shared controls change. Record the tested revision, fixture and results.
- [ ] Leave interactive acceptance to the user. Compare both views on the same camera. Drag field of view, edit one location axis and verify live results. Undo and redo each completed gesture once. Check Escape, return to origin, focus loss, changing selection mid-drag, independent close, reopening and editor exit. Verify cancelled gestures leave history unchanged.
- [ ] Update the owning property and Mona guides. Record comparison inputs for P4, unresolved differences and the fallback. Close only after automated and user acceptance. Keep broader migration behind the roadmap review.

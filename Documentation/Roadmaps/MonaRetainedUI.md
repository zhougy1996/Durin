# Mona Retained UI Roadmap

Summary: Build one native retained widget system for Durin game surfaces and editor tools while keeping immediate tools operational.

Last reviewed: 2026-12-22

Status: Active
Completed:

## Current Status

[P0](../Plans/Archive/2026-12/MonaRetainedCore.md) is complete. The [retained core](../Runtime/Application/MonaWidgets.md) passed headless tests and the user confirmed editor preview and resize behavior. [P1](../Plans/Archive/2026-12/MonaNativeSurface.md) is complete after automated presentation checks and user acceptance. [P2](../Plans/Archive/2026-12/MonaCommonControls.md) is complete after automated Windows checks and user acceptance. [P3E](../Plans/Archive/2026-12/MonaPropertyEditing.md) is complete after the coordinate label fix and user retest. [P3G](../Plans/Archive/2026-12/MonaGameSurface.md) passed user acceptance. [P4](../Plans/MonaAdoptionReview.md) is active. The existing editor still uses immediate drawing. Neither pilot has established a performance advantage.

## Outcome

Ship a game HUD and interactive menu without an ImGui dependency on their UI path, and a real editor property panel with one undo step per completed gesture. Both use the same layout, input, paint and invalidation implementation. Existing immediate tools can stay in their own windows throughout migration.

## Starting point and design

The reference is the local UE 5.8.0 source, CL 53629095, under `Engine/Source/Runtime`. Follow its division of responsibilities selectively.

| UE reference | Durin decision |
| --- | --- |
| SlateCore `SWidget`, panel slots and geometry | Make [MWidget](../../Engine/Source/Runtime/MonaCore/Public/Widgets/MWidget.h) the native retained base. Build once with typed C++ composition, explicit slots and change-aware setters. Reserve the M-prefixed widget hierarchy for native controls. |
| SlateCore `FSlateInvalidationRoot` | Each surface owns a root. Start with whole-root reuse, separate layout and paint dirtiness, then measure before adding finer caches. |
| Slate `FSlateApplication`, widget paths and SlateCore `FReply` | Route normalized events through a root-local path. Apply focus and capture requests centrally. Keep native window policy in [FMonaApplication](../../Engine/Source/Runtime/Mona/Private/Application/MonaApplication.cpp). |
| SlateCore window elements and SlateRHIRenderer `DrawWindows` | Publish immutable per-surface draw data. Batch compatible adjacent elements while preserving clip and stacking order. Keep presentation and resize under Mona. |
| UMG `UWidget::TakeWidget` and `RebuildWidget` | A later asset wrapper can construct native trees and release bindings. Native widgets require neither reflection nor a world. |

### Ownership and integration

Organize native widgets by child ownership as controls arrive. `MLeafWidget` has no children, `MPanel` arranges multiple slots and `MCompoundWidget` composes one content subtree. Target `MViewport` as a leaf and `MWindow` as a compound widget. Native child windows keep their separate platform hierarchy.

P0 removed the virtual `MWidget::Draw()` hook and `MFunctionWidget`. MainFrame supplies a window-level immediate callback. `MWindow::SetContent` mounts native content exclusively. Existing viewport consumers use a temporary explicit immediate adapter until native image presentation reaches parity.

- **MonaCore** owns widgets, layout, routing, invalidation and logical paint data. Its existing RHI and ApplicationCore dependencies remain. A retained tree must run without starting either service. No Engine, editor, transaction or ImGui dependency.
- **Mona** owns common controls, host adapters and the first native rendering implementation behind a private boundary. Keep [FMonaRenderer](../../Engine/Source/Runtime/Mona/Public/Rendering/MonaRenderer.h) responsible for viewport services. Extract a renderer module only if a real dependency requires it. Preserve [module boundaries](../../CMake/Tests/MonaModuleBoundaryTests.cmake).
- **MonaImGui** keeps [IMonaUIBackend](../../Engine/Source/Runtime/MonaCore/Public/MonaUIBackend.h) and its existing registration path for immediate drawing. Select one UI owner per native window initially. The host routes by window and excludes retained targets from immediate submission. Never install two competing global backends or present a window twice.
- **Engine** supplies game surfaces, player input policy and model updates. **DurinEd** adapts semantic edit events to [FPropertyEditSession](../../Engine/Source/Editor/DurinEd/Private/PropertyEditor/PropertyEditSession.cpp). Both push changes into widgets. Keep transactions, selection identity and undo outside the tree.

[EngineFrame](../../Engine/Source/Runtime/Launch/Private/EngineFrame.cpp) currently gates window drawing on an active immediate backend. Prepare retained roots independently before scene submission so viewport visibility and physical sizes are available. Composite after scene submission. Keep live viewport preparation, texture generations and presentation receipts current even when static UI paint is reused. Cached paint alone cannot skip presentation or prove lower GPU cost.

Preserve physical input delivery, including releases, to game state. Extend the existing [capture query](../../Engine/Source/Runtime/MonaCore/Public/Application/MonaEventHandler.h) by window and device. Check both event-time action suppression and [tick-time blocking](../../Engine/Source/Runtime/Engine/Private/Engine/Engine.cpp). A press and release between ticks must neither leak an action nor leave a key held.

## Milestones

- [x] P0: [Mona Retained Core](../Plans/Archive/2026-12/MonaRetainedCore.md) migrates existing immediate callers off the base widget contract. Exit with the editor and previews operational, and deterministic headless layout, paint reuse, hit testing and cancellable drags on two independent roots built from `MWidget`.
- [x] P1: [Mona Native Surface](../Plans/Archive/2026-12/MonaNativeSurface.md) depends on P0. Capture the existing workload baseline before changing frame integration. Deliver a retained-only window with clipped boxes and images and a concurrent immediate window. Exit after no-backend startup, input isolation, resize, DPI change, minimize, close with work in flight and single presentation per target pass. Verify native `MViewport` and immediate previews against the same display-source and receipt behavior. Retire the adapter only after its last immediate consumer migrates.
- [x] P2: [Mona Common Controls](../Plans/Archive/2026-12/MonaCommonControls.md) depends on P1. Deliver font shaping and fallback, text measurement, style tokens, stack, scroll, label, button and numeric drag controls. Exit with a keyboard and pointer operated settings form, mixed Chinese and Latin text, matching measure and paint metrics, and explicit font/style invalidation.
- [x] P3G: [Mona Game Surface](../Plans/Archive/2026-12/MonaGameSurface.md) depends on P2. Mount a C++ HUD and pause menu over a live game viewport. Exit in a standalone game with no active immediate backend, changing HUD data, keyboard and controller navigation, correct scaling, restored gameplay input on dismissal and clean world replacement.
- [x] P3E: [Mona Property Editing](../Plans/Archive/2026-12/MonaPropertyEditing.md) depends on P2 and can proceed independently of P3G. Mount an opt-in retained Details window using real property handles. Exit with scalar and vector preview, one undo record per changed gesture, no record on cancel or no-op, undo/redo refresh, and safe selection change, stale handle and window teardown. Keep the existing panel selectable for comparison.
- [ ] P4: [Mona Adoption Review](../Plans/MonaAdoptionReview.md) depends on both pilots. Compare matched workloads and publish the migration decision, remaining regressions and owning contracts. Require correctness parity and measured benefit for the target workload before expanding editor migration. Keep a working fallback where the gate fails.

### Conditional work

- **Fine-grained invalidation and GPU reuse** require profiles attributing a material cost to dirty-root rebuilds or uploads. Compare memory, latency and resource retirement as well as time.
- **Editor shell migration** requires P3E parity and P4 approval. Validate virtualization on Outliner-scale lists, text input and IME, docking and multi-window drag before retiring equivalent immediate paths.
- **Game UI authoring** requires a proven P3G lifecycle and a concrete authored screen. Plan asset versioning, cooking, bindings and animation there. World-space rendering needs its own depth and input requirements.

## Evidence and completion

Use the [build](../Agents/BuildAndRun.md) and [test](../Agents/Testing.md) workflows. At P1 pin revision, hardware, preset, window size, DPI, content, frame pacing, warmup and sample count. Repeat at P4 for idle, continuous drag and live scene plus HUD. Compare equivalent content per pilot. Label unmatched cases as exploratory. Report median and p95 UI build, submission, render-thread copy time, uploaded bytes, draw calls, GPU UI time where available, and cache memory. Separate scene and present waits. Set regression budgets from the baseline before pilot comparisons.

Close after all required exits, documented disposition of conditional work and publication of durable runtime, editor and module contracts. Full ImGui removal is outside this roadmap.

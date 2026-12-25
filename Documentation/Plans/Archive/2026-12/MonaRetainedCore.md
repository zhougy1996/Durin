# Mona Retained Core Plan

Summary: Prove a persistent MonaCore tree can reuse layout and paint data and terminate captured interactions correctly without a window or renderer.

Last reviewed: 2026-12-22

Status: Archived
Completed: 2026-12-22

## Current Status

P0 of the [Mona Retained UI Roadmap](../../../Roadmaps/Archive/2026-12/MonaRetainedUI.md). On `Win64-Debug-DurinEditor`, `MonaCoreBoundaryTests` passed at `1ee6ad906` and with the Stage 0 fixture. Engine owns all direct callers. Sandbox has none. Use `GetCachedDesiredSize` to avoid existing size APIs. Stage 1 passed the four Stage 6 test targets, `build all` and a 12-tick Sandbox editor smoke on the same preset. Stages 2 through 5 passed the same four targets after the root and input changes. The 120 clean updates reused one snapshot with zero extra measures, arrangements or paints. Two color changes added one paint and no layout. Picking before paint after resize added one layout. Routing follows existing weak parents instead of duplicating parent indices. The headless tests cover interruptions and overlapping controls.

Stage 6 at `d70039355` on `Win64-Debug-DurinEditor` passed `build all`, `MonaCoreBoundaryTests`, `MonaViewportTests`, `EngineViewportHeaderTests` and `ViewportTests`. The final test inputs match the committed source. Module descriptors and source references passed the checks specified in `MonaModuleBoundaryTests.cmake`. Sandbox startup was observed and the run with `--exit-after-ticks=24000` returned success with `Engine exited`. No GPU timing claim is made. On 2026-12-22 the user confirmed stable MainFrame state, scene navigation, camera and asset previews, and correct resizing with no visible regressions. Callback and texture lifecycle tests cover duplicate dispatch and stale registrations. Subsequent documentation changes leave the tested inputs unchanged.

The [runtime contract](../../../Runtime/Application/MonaWidgets.md) describes the two window modes. P1 must prepare native roots in `EngineFrame` independently of backend registration, route window events in `FMonaApplication` and composite snapshots after scene submission.

## Goal

Move immediate drawing out of the widget contract while preserving the editor shell and viewport previews. Exercise the new base through a synthetic host. A panel arranges two colored leaves. One leaf previews a scalar while dragging and reports commit or cancellation. A second root proves isolation. The same geometry drives drawing and picking. Repeated idle updates reuse the last immutable box list.

## Selected design

- Evolve [MWidget](../../../../Engine/Source/Runtime/MonaCore/Public/Widgets/MWidget.h) in place. Put desired-size caching, invalidation and non-virtual paint traversal on the base. Expose `ComputeDesiredSize`, `OnArrangeChildren`, `OnPaint` and input hooks for specialization. Introduce leaf, panel and compound bases as their first concrete users need them. Keep per-surface state in `FMonaWidgetRoot` in MonaCore.
- A retained window mounts the window itself as the root widget with one content slot. Preserve `FindWidgetWindow` through weak parent links. A headless root accepts an ordinary widget. Keep native window sizing and viewport requested size distinct from cached layout results.
- An immediate window holds a backend-neutral callback. Reject simultaneous nonempty callback and content without disturbing the current owner. Clear the current mode explicitly before switching. Keep the existing backend registration and frame order.
- The application thread owns each root. It takes one strong content reference. Panel slots hold strong children. Reuse the weak widget parent link, hide manual parent assignment on the retained API and centralize attachment checks. Track root membership separately so a parentless mounted node cannot join another root. Detached subtrees retain internal links. No global root or registry.
- A host supplies logical extent, positive scale and normalized input. Root operations replace content, update geometry and paint, dispatch input and cancel interaction. Distinguish an update from querying the last published output. No automatic tick, data polling, virtual tree reconciliation or declaration macros.
- Keep a simple ordered list of arranged entries with effective clips. Use reverse paint order for picking and follow the existing weak parent chain for bubbling. Start with one pointer and one keyboard focus per root. Widgets request focus and capture through replies. The root validates requests against current membership.
- Keep the scalar probe and its edit log in tests. Production core knows about pointer, key, focus and capture loss only. A future numeric control owns gesture semantics. DurinEd owns snapshots, undo and stale targets.

## Implementation Stages

### Stage 0: Establish the headless test boundary

- [x] Inspect current widget consumers in Engine and Sandbox, including test roots declared by [Durin.dworkspace](../../../../Durin.dworkspace). Check for parent assignment and desired-size name collisions. Record any required API deviation before proceeding.
- [x] Run the existing [MonaCoreBoundaryTests](../../../../Engine/Tests/Native/EngineTests/Private/Viewport/MonaCoreBoundaryTests.cpp) as a baseline. Add a retained fixture under the same test directory and register it in [WorldPhysicsAndViewportTests.cmake](../../../../Engine/Tests/Native/EngineTests/CMake/WorldPhysicsAndViewportTests.cmake) on that target with the same libraries.
- [x] Exit when the fixture can assert null application, dynamic RHI and active UI backend before and after each case. Record baseline selection and result.

### Stage 1: Separate immediate drawing from widgets

Requires Stage 0.

- [x] Add `SetImmediateDrawCallback` to [MWindow](../../../../Engine/Source/Runtime/Mona/Private/Widgets/MWindow.cpp). Have `FMonaApplication::DrawWindows` invoke only immediate callbacks on this path. Preserve the mutable view state and weak context in [MainFrame](../../../../Engine/Source/Editor/MainFrame/Private/MainFrameModule.cpp). Release callbacks on clear and destruction, including safe removal during dispatch.
- [x] Remove `MFunctionWidget` and its `Mona.h` export. Move [MViewport](../../../../Engine/Source/Runtime/Mona/Private/Widgets/MViewport.cpp) drawing to a non-virtual `DrawImmediate()` adapter. Migrate scene, camera and asset previews and viewport tests. Preserve display preparation, texture registration and release, draw result and receipt observation.
- [x] Delete `MWidget::Draw()` and its overrides in the same migration. Exit with no old callers, passing viewport tests, and tests for callback persistence, clearing and mutual exclusion with `SetContent`. Verify the editor shell still draws before proceeding.

### Stage 2: Own and detach a persistent tree

Requires Stage 1.

- [x] Route window content and panel slots through the same checked attachment operations. Restrict direct parent assignment and parent-taking construction. Test window lookup after replacement and detachment.
- [x] Implement content replacement, ordered slots, removal and teardown. Validate before mutation. Reject cycles, duplicate insertion and cross-root adoption without changing either tree. Require explicit detach before reuse.
- [x] Guard traversals. Defer structural edits requested by input callbacks until dispatch unwinds. Disallow mutation during layout and paint. Clear obsolete path references before releasing detached nodes.
- [x] Exit when tests cover same-content no-op, failed insertion, subtree transfer after detach, retained external references, root destruction and weak-reference expiry without cycles.

### Stage 3: Share geometry between layout and paint

Requires Stage 2.

- [x] Measure desired sizes bottom-up and arrange top-down in logical units. Implement one vertical stack with ordered slots and a fixed-size box leaf. Use a test panel for overlaps. Clip to ancestor bounds, with inclusive minimum and exclusive maximum edges. A collapsed subtree contributes no size, paint or hit entries.
- [x] Emit immutable ordered logical boxes with color and effective clip. Keep widget pointers, RHI resources and callbacks out of published data. Preserve old outputs while readers hold them.
- [x] Exit with golden geometry assertions. In a 100 by 40 root with two 25-unit rows, the second clip spans y in [25, 40). At scale 2, physical y 50 maps to row two and y 80 is outside. Cover zero extent, resize and nested clipping.

### Stage 4: Reuse clean output

Requires Stage 3.

- [x] Coalesce changes at the root. Color changes dirty paint only. Slot, visibility, size, extent and scale changes dirty layout, picking and paint. Equal setters do nothing. Refresh dirty geometry before picking even when no paint update has run.
- [x] Expose counts through test probes for measure, arrange, paint and publication. Reuse the clean snapshot by identity without walking descendants. Keep geometry current independently of pending paint.
- [x] Exit when 120 idle updates after warmup produce zero additional calls or publications. Multiple color changes yield one paint rebuild and zero layout work. A size change followed by input then update performs one layout pass. Check a held older snapshot and the second root remain unchanged.

### Stage 5: Route a captured gesture

Requires Stage 4.

- [x] Pick the topmost eligible leaf, bubble toward the root until handled and send keys along the focused path. Deliver captured moves and release outside bounds. Apply replies after routing and discard requests invalidated by queued removal.
- [x] On detach, collapse, host focus loss or shutdown, clear affected ownership and notify the old target while still alive. Make teardown idempotent and safe if a callback requests another removal. Normal release must not send a second terminal event.
- [x] Test down, multiple moves and up as one begin, ordered previews and one commit. Test Escape, capture loss, subtree removal during a move, collapse and root shutdown as one cancel each with the original value restored. A late release cannot commit. Include a click without changes, overlapping siblings, unhandled bubbling and isolation of another root's focus.
- [x] Exit when each trace matches exact event order, final scalar, focus and capture state. No transaction or game services participate.

### Stage 6: Verify compatibility and hand off to native integration

Requires Stage 5.

- [x] Use the [build](../../../Agents/BuildAndRun.md) and [test](../../../Agents/Testing.md) workflows. Cover `MonaCoreBoundaryTests`, `MonaViewportTests`, `EngineViewportHeaderTests` and affected `ViewportTests` cases. Check [module dependency invariants](../../../../CMake/Tests/MonaModuleBoundaryTests.cmake). The shared base ABI changes. Validate MonaCore, Mona, MainFrame, LevelEditor, DurinEd and all other affected Engine and Sandbox consumers per [repository rules](../../../../AGENTS.md).
- [x] Smoke-test editor startup, persistent MainFrame state across frames, scene and camera views, asset preview, resize and shutdown. Confirm no duplicate drawing or stale texture registrations.
- [x] Record tested revision, preset, selections, results and counter deltas here. Explain reuse against final inputs. Distinguish skipped CPU traversal from unmeasured rendering cost.
- [x] Publish implemented ownership, geometry, invalidation and cancellation contracts under Runtime and update module guidance as needed. Validate documentation, update the roadmap and identify the P1 host integration points.
- [x] Exit when every preceding check passes and immediate tools run without virtual widget drawing. Leave native window routing, platform capture, GPU upload, viewport image painting, text and real transactions to later plans.

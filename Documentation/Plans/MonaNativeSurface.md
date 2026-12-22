# Mona Native Surface Plan

Summary: Render and interact with a retained Mona window without an immediate backend, then verify coexistence with the existing editor and live scene previews.

Last reviewed: 2026-12-22

Status: Active
Completed:

## Current Status

P1 of the [Mona Retained UI Roadmap](../Roadmaps/MonaRetainedUI.md) is ready for Stage 0. [P0](MonaRetainedCore.md) passed headless and editor checks. The [retained core](../Runtime/Application/MonaWidgets.md) produces logical boxes. Native frame integration and GPU acceptance remain open.

## Goal

Run the same opt-in sample in two configurations. First, present a retained window with no active immediate backend. Then open it beside the immediate editor. Show overlapping colored boxes, a clipped image with recognizable corners, a draggable value bar and a live scene texture. Dragging changes the bar, Escape restores it, and an idle tree can still display new scene frames. Keep the existing editor and standalone game defaults intact.

## Selected design

- **Surface lifetime.** [FMonaApplication](../../Engine/Source/Runtime/Mona/Private/Application/MonaApplication.cpp) associates a retained root with an explicitly opted-in window. Mount the window once and let its content slot own the tree. Avoid a strong window-to-root cycle. Cancel interaction before removing the mapping and retiring viewport resources.
- **Presentation ownership.** A native target has one presenter for a frame. Keep immediate, retained and [direct scene](../../Engine/Source/Runtime/Engine/Private/Client/SceneViewport.cpp) targets disjoint. A scene embedded in a retained window renders to a texture. Reject conflicting ownership before enqueueing work. Preserve ImGui platform windows.
- **Frame order.** In [EngineFrame](../../Engine/Source/Runtime/Launch/Private/EngineFrame.cpp), leave backend callbacks conditional. Prepare retained surfaces independently during UI build, before scene submission. Submit window packets after scene work. Consume resize through [PrepareViewportForDraw](../../Engine/Source/Runtime/Mona/Private/Rendering/MonaRHIRenderer.cpp) immediately before enqueue. Skip a stale or unavailable target and rebuild against current dimensions.
- **Data lifetime.** MonaCore caches logical geometry, clip, order, color, UVs and image slot identity. Resolve visible slots into strong texture references per frame in Mona. The render thread consumes immutable packets with no widget, display-source or window callback access. Keep the first RHI implementation private to Mona using its existing RenderCore dependency.
- **Scope.** Preserve the immediate adapter for all current preview consumers. Defer text and general controls to P2, game HUD composition to P3G and editor transactions to P3E. GPU upload caching needs measurement first.

## Implementation Stages

### Stage 0: Pin the baseline and integration fixtures

- [ ] Before frame changes, record the exact revision, preset, GPU and driver, backend, DPI, size, content, pacing, warmup and sample count. Capture idle, drag and live scene workloads using the [roadmap metrics](../Roadmaps/MonaRetainedUI.md#evidence-and-completion). Identify unavailable counters and unmatched workloads. Store retrievable samples under ignored `Build/` or CI and record their location here.
- [ ] Trace the launch host, immediate main and secondary viewports, and direct game presentation. Identify how to run an opt-in native-only host and an editor companion window through existing development or test entry points. Record reproduction steps and select the supported GPU preset.
- [ ] Inventory shared API consumers in Engine and Sandbox. Choose the shader registration and packaging path supported by the host. Exit with repeatable baseline inputs, initial regression budgets and a diagram or table of who prepares, submits and presents each target.

### Stage 1: Own retained windows and prepare frames

Requires Stage 0.

- [ ] Extend Mona application window registration and destruction to attach and detach roots explicitly. Keep [MWindow](../../Engine/Source/Runtime/Mona/Private/Widgets/MWindow.cpp) mode exclusion and handle replacement without duplicate registration.
- [ ] Feed current logical client size and framebuffer scale to the root. Resolve the current scalar scale assumption against per-axis framebuffer ratios. Use the same coordinate conversion for layout, input and raster bounds. Skip zero-sized or minimized targets and refresh on restore.
- [ ] Exercise the frame path with a recording sink. Exit when a native-only root updates with a null backend, an immediate callback runs once in mixed mode, and direct scene windows receive no retained packets.

### Stage 2: Draw clipped boxes and images through RHI

Requires Stage 1.

- [ ] Extend [MWidget](../../Engine/Source/Runtime/MonaCore/Public/Widgets/MWidget.h) paint output with ordered image elements and stable slot IDs. Preserve immutable old snapshots. Resolve slots per surface without backend texture registration.
- [ ] Implement the private Mona renderer, shader and resource lifetime. Define pixel rounding, scissor clamping, UV orientation, color space and alpha blending. Batch only adjacent compatible elements. Keep in-flight buffers alive until safe reuse.
- [ ] Test packet order, clip intersections, missing textures and overlapping translucent boxes. Validate the sample on the selected GPU at unit and fractional scale. Exit with correct corner colors, clipping and stacking, one present per successfully submitted visible target, and no present for skipped targets.

### Stage 3: Route input by window and device

Requires Stage 2.

- [ ] Route normalized pointer and keyboard events to the owning root through Mona. Preserve the existing immediate handler for its own windows. Translate coordinates exactly once, synchronize platform capture and cancel on focus loss, capture loss, minimize and destruction.
- [ ] Keep physical game releases flowing. Check [capture queries](../../Engine/Source/Runtime/MonaCore/Public/Application/MonaEventHandler.h), event-time suppression and [game tick blocking](../../Engine/Source/Runtime/Engine/Private/Engine/Engine.cpp) together.
- [ ] Exit after outside release, Escape, same-tick press and release, focus transfer and close during drag each yield one terminal action, no stuck keys, no unintended gameplay action and no input in the other window.

### Stage 4: Present live viewport images

Requires Stages 2 and 3.

- [ ] Give [MViewport](../../Engine/Source/Runtime/Mona/Private/Widgets/MViewport.cpp) a retained image slot. For each visible live slot call `PrepareDisplay` with its full arranged pixel size before reading the texture. Signal `OnDisplaySubmitted` only for accepted visible images before scene submission. Repeat on cached frames. Skip clipped, collapsed, expired and minimized sources.
- [ ] Match the consumed texture to its produced generation after scene work. Use [EndDrawingViewportWithReceipts](../../Engine/Source/Runtime/MonaCore/Private/Rendering/ViewportPresentation.cpp) so only a successful present on the actual viewport advances the matching receipt. Cover replacement, failed production, failed present and resize between preparation and submission.
- [ ] Exit with a changing live image over 120 clean UI updates, stable logical snapshot identity, correct per-frame demand and no stale receipt. Compare against `DrawImmediate` for equivalent visibility, size and texture replacement.

### Stage 5: Qualify coexistence and hand off to controls

Requires Stage 4.

- [ ] Follow the [build](../Agents/BuildAndRun.md) and [test](../Agents/Testing.md) workflows. Cover `MonaCoreBoundaryTests`, `MonaViewportTests`, affected `ViewportTests` and `InputActionTests` cases, the selected host and GPU tests, module boundaries and affected consumers in both projects. Verify shader availability in native-only startup.
- [ ] Run native-only and mixed configurations. Check DPI transition, repeated resize, minimize and restore, close with work in flight, then reopen. Verify primary scene presentation, immediate previews and direct game startup. Leave interactive editor checks to the user and record their observations separately from automated evidence.
- [ ] Record tested revisions, commands, results, matched measurements and limitations. Investigate regressions against Stage 0 budgets. Publish durable surface, input and rendering contracts and update the roadmap.
- [ ] Exit when both configurations pass, resource retirement is clean, and P2 can mount a form without changing presentation ownership. Keep P1 open for any missing required GPU or integration evidence.

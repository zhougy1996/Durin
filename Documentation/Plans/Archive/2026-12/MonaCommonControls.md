# Mona Common Controls Plan

Summary: Build a keyboard and pointer operated retained settings form with mixed-script text and reusable controls.

Last reviewed: 2026-12-22

Status: Archived
Completed: 2026-12-22

## Current Status

[P1](MonaNativeSurface.md) passed manual acceptance. P2 of the [roadmap](../../../Roadmaps/Archive/2026-12/MonaRetainedUI.md) is implemented on Windows. The user confirmed normal behavior in the manual editor checks on 2026-12-22 after implementation commit `6f6375e95`.

### Evidence

On 2026-12-22, Win64 Debug editor built all targets. MonaCoreBoundaryTests, MonaViewportTests, EngineViewportHeaderTests, ViewportTests and InputActionTests passed 232 cases, including mixed-script raster coverage and measurement, mask reuse, style updates, clipped release after scrolling, keyboard focus reveal and edit termination. Win64 Debug Game built SandboxGameReceipt, SandboxPluginBuild and EnginePluginBuild. The 180-tick Sandbox game run with `DURIN_MONA_SAMPLE=controls` logged `Mona settings presentation verified` and exited cleanly. The P1 cook remained applicable because this change did not alter shader source or cooked content. Presentation confirms a window submission. Visual and interaction checks remain separate.

### Manual acceptance

- [x] In Command Prompt at the repository root, run `set "DURIN_MONA_SAMPLE=controls"` then `DevTool.bat run --project Sandbox\Sandbox.dproject`. Follow the [common controls checks](../../../Runtime/Application/MonaWidgets.md#common-controls), including mixed-script legibility, focus loss during a drag and closing the editor with the form open. Clear the override with `set "DURIN_MONA_SAMPLE="`.

## Goal

Use Mona controls in the editor and game host without an immediate backend dependency. Keep model edits outside widgets. Defer property handles, undo, HUD composition, text entry and IME to later work. Target Windows first.

## Implementation Stages

### Stage 0: Shape and draw labels

- [x] Use Windows DirectWrite system fallback for UTF-8 labels. Derive measurement and grayscale coverage from the same layout. Cache immutable text data, upload on the render thread and retire unused textures. Keep shaping independent of RHI startup.
- [x] Add reusable style values and explicit setters. Check mixed Chinese and Latin, identical updates, color repaint and font remeasurement.

### Stage 1: Route focus and implement controls

- [x] Reuse the vertical stack. Add clipped vertical scrolling, wheel routing, Tab and Shift+Tab navigation with focus reveal, buttons and bounded numeric drag. Keep focus and capture in MonaCore.
- [x] Verify keyboard activation, pointer release outside, preview, commit, rollback on Escape or ownership loss and no changes on no-op gestures. Verify scrolling and focus with clipped content.

### Stage 2: Exercise the settings form

- [x] Mount an opt-in bilingual settings form with working controls on the P1 host. Preserve the P1 sample, defaults and approved close behavior. Document usage and interaction checks in the [widget guide](../../../Runtime/Application/MonaWidgets.md).
- [x] Follow the [build](../../../Agents/BuildAndRun.md) and [test](../../../Agents/Testing.md) workflows. Build the editor and game consumers of the changed widget ABI and run Mona boundary and viewport tests. Check native presentation in the game host. Leave interactive editor acceptance to the user.

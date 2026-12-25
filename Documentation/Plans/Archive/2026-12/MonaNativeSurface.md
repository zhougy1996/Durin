# Mona Native Surface Plan

Summary: Render and interact with a retained Mona window without an immediate backend, then verify coexistence with the existing editor and live scene previews.

Last reviewed: 2026-12-22

Status: Archived
Completed: 2026-12-22

## Current Status

P1 of the [Mona Retained UI Roadmap](../../../Roadmaps/Archive/2026-12/MonaRetainedUI.md) is implemented. Automated CPU and Vulkan checks passed. The user confirmed manual editor acceptance after the ownership fix in `1bc6200b7` on 2026-12-22. [P0](MonaRetainedCore.md) supplies the [retained core](../../../Runtime/Application/MonaWidgets.md).

### Stage 0 evidence

Revision `4cc84a8e4`, Win64-Debug-DurinEditor, GTX 1060 6GB driver 32.0.15.8266, Vulkan, Sandbox default scene, frame paced, 1618 by 1047 logical and physical. A temporary CSV probe after frame sync recorded the existing three EngineFrame intervals in milliseconds. Run Sandbox with `--exit-after-ticks=780`, discard the first 182 of 782 frames. Last 600 frames, nearest rank median / p95, stationary live scene: UI build 2.395 / 5.204, scene submission 0.268 / 0.632, UI submission 0.110 / 0.240. Raw local `Build/MonaBaseline.csv` columns are frame, logical width/height, pixel width/height, three intervals and policy. Diagnostic only. No exclusive GPU lane, isolated idle shell, manual drag, GPU time, upload, draw count or memory capture. Investigate matched default-path p95 increases over 10% or 0.2 ms, whichever is larger. Do not infer native performance from unmatched runs.

| Target | Preparation | Submission and presentation |
| --- | --- | --- |
| Immediate main and platform windows | MainFrame callback and backend NewFrame | Backend renderer viewport callbacks |
| Direct game | Engine scene views | Window-backed scene viewport |
| Native companion | Mona root and visible offscreen slots | Mona private renderer after scene submission |

Use a development-only `DURIN_MONA_SAMPLE=1` companion with the Sandbox editor and the game host without an immediate backend. Use the existing Slang program registry with GameAndEditor eligibility. Engine owns the shared API consumers including MonaCore, Mona, Launch, scene viewport, input and native tests. No direct Sandbox callers were found. Follow Slate's ordered window elements and adjacent batching while keeping Durin presentation receipts.

### Stage 5 evidence

Tested code `ea86d85df` on Windows with the Stage 0 GPU. The checks below predate the ownership fix.

- `Win64-Debug-DurinEditor` passed `build all` and `test MonaCoreBoundaryTests MonaViewportTests EngineViewportHeaderTests ViewportTests InputActionTests` through DevTool. Module descriptors and source references meet the Mona dependency checks. The recording sink covered separate presenters, missing backend, one-shot packets, stale dimensions, focus, capture, Escape, same-tick release and teardown. A cached snapshot resolved 120 replacement textures. Fractional and nonuniform scales were tested in packet data.
- Sandbox editor with `DURIN_MONA_SAMPLE=verify` and `--exit-after-ticks=180` logged both native-only presentation before backend startup and live scene presentation beside the editor. Mode `1` also logged scene presentation. Both exited cleanly. The startup probe closes before the editor host initializes. It does not automate editor interaction.
- `Win64-Debug-DurinGame` passed `build SandboxGameReceipt SandboxPluginBuild EnginePluginBuild`. The Debug editor host cooked Sandbox with `cook --project Sandbox/Sandbox.dproject --output-dir Build/MonaP1Cook`. The library was reused after fixing runtime loading and registration order because shader source, schema and request identity were unchanged. Game ran 180 ticks with that absolute cook root both normally and with mode `1`. The latter logged native scene presentation without ShaderBuild or an immediate backend. A successful process exit alone is insufficient. Verify the log markers and absence of sample errors.
- Default editor path with the same temporary probe and selection as Stage 0, local `Build/MonaAfter.csv`, median / p95 ms: UI build 3.058 / 4.226, scene submission 0.352 / 0.523, UI submission 0.134 / 0.190. No p95 investigation threshold was crossed. Medians increased while total run duration changed. These two uncontrolled runs cannot establish a speedup or a regression. The probe was removed and Launch rebuilt.

### Stage 5 ownership follow-up

On 2026-12-22 the user reported that the editor could not exit while the companion remained open. The sample now joins the startup window's destruction hierarchy after surface registration. A visible companion still counts toward application visibility when its owner is minimized. Both Debug hosts built Launch and all 23 MonaViewportTests passed, including companion-only close, deferred host close, approved teardown and minimization. The user reported normal behavior on retest.

### Manual editor acceptance

The user owns these interactive checks. In a fresh PowerShell at the repository root, run the following after building the Debug editor. The environment override is local to this invocation and restored on exit.

```powershell
$ErrorActionPreference = 'Stop'
$previous = $env:DURIN_MONA_SAMPLE
try {
    $env:DURIN_MONA_SAMPLE = '1'
    .\DevTool.bat run --project Sandbox\Sandbox.dproject
    if ($LASTEXITCODE) { throw 'Editor run failed' }
} finally {
    $env:DURIN_MONA_SAMPLE = $previous
}
```

In Command Prompt, use `set "DURIN_MONA_SAMPLE=1"` followed by `DevTool.bat run --project Sandbox\Sandbox.dproject` in the same session. Clear the override with `set "DURIN_MONA_SAMPLE="` afterward.

- [x] With the companion visible, minimize the editor and verify the companion still updates. Restore the editor. If a save prompt appears on exit, cancel and confirm both windows remain usable. Approve editor exit with the companion open and verify both windows close and the process exits.
- [x] In **Mona Native Surface**, check the translucent bar above the scene. Increase window height to reveal the clipped image. Corners should be red and green above blue and white. Check normal and fractional display scaling.
- [x] Drag the bar past the window edge and release. Repeat with Escape and focus loss. Verify rollback, no stuck capture and no editor action from companion input.
- [x] Move the editor camera and verify that the companion scene keeps updating. Check the original scene and asset previews. Resize repeatedly, minimize, restore and close the companion during a drag. Confirm the editor remains usable, then relaunch the sample to check reopening.

## Goal

Run the same opt-in sample in two configurations. First, present a retained window with no active immediate backend. Then open it beside the immediate editor. Show overlapping colored boxes, a clipped image with recognizable corners, a draggable value bar and a live scene texture. Dragging changes the bar, Escape restores it, and an idle tree can still display new scene frames. Keep the existing editor and standalone game defaults intact.

## Selected design

- **Surface lifetime.** [FMonaApplication](../../../../Engine/Source/Runtime/Mona/Private/Application/MonaApplication.cpp) associates a retained root with an explicitly opted-in window. Mount the window once and let its content slot own the tree. Avoid a strong window-to-root cycle. Cancel interaction before removing the mapping and retiring viewport resources.
- **Presentation ownership.** A native target has one presenter for a frame. Keep immediate, retained and [direct scene](../../../../Engine/Source/Runtime/Engine/Private/Client/SceneViewport.cpp) targets disjoint. A scene embedded in a retained window renders to a texture. Reject conflicting ownership before enqueueing work. Preserve ImGui platform windows.
- **Frame order.** In [EngineFrame](../../../../Engine/Source/Runtime/Launch/Private/EngineFrame.cpp), leave backend callbacks conditional. Prepare retained surfaces independently during UI build, before scene submission. Submit window packets after scene work. Consume resize through [PrepareViewportForDraw](../../../../Engine/Source/Runtime/Mona/Private/Rendering/MonaRHIRenderer.cpp) immediately before enqueue. Skip a stale or unavailable target and rebuild against current dimensions.
- **Data lifetime.** MonaCore caches logical geometry, clip, order, color, UVs and weak display-source identity. Resolve visible slots into strong texture references per frame in Mona. The render thread consumes immutable packets with no widget, display-source or window callback access. Keep the first RHI implementation private to Mona using its existing RenderCore dependency.
- **Scope.** Preserve the immediate adapter for all current preview consumers. Defer text and general controls to P2, game HUD composition to P3G and editor transactions to P3E. GPU upload caching needs measurement first.

## Implementation Stages

### Stage 0: Pin the baseline and integration fixtures

- [x] Before frame changes, record the exact revision, preset, GPU and driver, backend, DPI, size, content, pacing, warmup and sample count. Capture idle and live scene workloads. Interactive drag timing is deferred to a user-controlled session. Compare workloads using the [roadmap metrics](../../../Roadmaps/Archive/2026-12/MonaRetainedUI.md#evidence-and-completion). Identify unavailable counters and unmatched workloads. Store retrievable samples under ignored `Build/` or CI and record their location here.
- [x] Trace the launch host, immediate main and secondary viewports, and direct game presentation. Identify how to run an opt-in native-only host and an editor companion window through existing development or test entry points. Record reproduction steps and select the supported GPU preset.
- [x] Inventory shared API consumers in Engine and Sandbox. Choose the shader registration and packaging path supported by the host. Exit with repeatable baseline inputs, initial regression budgets and a diagram or table of who prepares, submits and presents each target.

### Stage 1: Own retained windows and prepare frames

Requires Stage 0.

- [x] Extend Mona application window registration and destruction to attach and detach roots explicitly. Keep [MWindow](../../../../Engine/Source/Runtime/Mona/Private/Widgets/MWindow.cpp) mode exclusion and handle replacement without duplicate registration.
- [x] Feed current logical client size and framebuffer scale to the root. Resolve the current scalar scale assumption against per-axis framebuffer ratios. Use the same coordinate conversion for layout, input and raster bounds. Skip zero-sized or minimized targets and refresh on restore.
- [x] Exercise the frame path with a recording sink. Exit when a native-only root updates with a null backend, an immediate callback runs once in mixed mode, and direct scene windows receive no retained packets.

### Stage 2: Draw clipped boxes and images through RHI

Requires Stage 1.

- [x] Extend [MWidget](../../../../Engine/Source/Runtime/MonaCore/Public/Widgets/MWidget.h) paint output with ordered image elements and stable weak display-source references. Preserve immutable old snapshots. Resolve slots per surface without backend texture registration.
- [x] Implement the private Mona renderer, shader and resource lifetime. Define pixel rounding, scissor clamping, UV orientation, color space and alpha blending. Batch only adjacent compatible elements. Keep in-flight buffers alive until safe reuse.
- [x] Test packet order, clip intersections, missing textures and overlapping translucent boxes. Validate the sample on the selected GPU at unit and fractional scale. Exit with correct corner colors, clipping and stacking, one present per successfully submitted visible target, and no present for skipped targets.

### Stage 3: Route input by window and device

Requires Stage 2.

- [x] Route normalized pointer and keyboard events to the owning root through Mona. Preserve the existing immediate handler for its own windows. Translate coordinates exactly once, synchronize platform capture and cancel on focus loss, capture loss, minimize and destruction.
- [x] Keep physical game releases flowing. Check [capture queries](../../../../Engine/Source/Runtime/MonaCore/Public/Application/MonaEventHandler.h), event-time suppression and [game tick blocking](../../../../Engine/Source/Runtime/Engine/Private/Engine/Engine.cpp) together.
- [x] Exit after outside release, Escape, same-tick press and release, focus transfer and close during drag each yield one terminal action, no stuck keys, no unintended gameplay action and no input in the other window.

### Stage 4: Present live viewport images

Requires Stages 2 and 3.

- [x] Give [MViewport](../../../../Engine/Source/Runtime/Mona/Private/Widgets/MViewport.cpp) a retained image slot. For each visible live slot call `PrepareDisplay` with its full arranged pixel size before reading the texture. Signal `OnDisplaySubmitted` only for accepted visible images before scene submission. Repeat on cached frames. Skip clipped, collapsed, expired and minimized sources.
- [x] Match the consumed texture to its produced generation after scene work. Use [EndDrawingViewportWithReceipts](../../../../Engine/Source/Runtime/MonaCore/Private/Rendering/ViewportPresentation.cpp) so only a successful present on the actual viewport advances the matching receipt. Cover replacement, failed production, failed present and resize between preparation and submission.
- [x] Exit with a changing live image over 120 clean UI updates, stable logical snapshot identity, correct per-frame demand and no stale receipt. Compare against `DrawImmediate` for equivalent visibility, size and texture replacement.

### Stage 5: Qualify coexistence and hand off to controls

Requires Stage 4.

- [x] Follow the [build](../../../Agents/BuildAndRun.md) and [test](../../../Agents/Testing.md) workflows. Cover `MonaCoreBoundaryTests`, `MonaViewportTests`, affected `ViewportTests` and `InputActionTests` cases, the selected host and GPU tests, module boundaries and affected consumers in both projects. Verify shader availability in native-only startup.
- [x] Run native-only and mixed configurations. Check DPI transition, repeated resize, minimize and restore, close with work in flight, then reopen. Verify primary scene presentation, immediate previews and direct game startup. Leave interactive editor checks to the user and record their observations separately from automated evidence.
- [x] Record tested revisions, commands, results, matched measurements and limitations. Investigate regressions against Stage 0 budgets. Publish durable surface, input and rendering contracts and update the roadmap.
- [x] Exit when both configurations pass, resource retirement is clean, and P2 can mount a form without changing presentation ownership. Keep P1 open for any missing required GPU or integration evidence.

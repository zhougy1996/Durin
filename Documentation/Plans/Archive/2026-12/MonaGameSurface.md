# Mona Game Surface Plan

Summary: Composite a retained C++ HUD and pause menu into the standalone Sandbox game viewport with one presentation owner and reversible input capture.

Last reviewed: 2026-12-22

Status: Archived
Completed: 2026-12-22

## Current Status

The user confirmed successful manual acceptance of the Windows Debug cooked Sandbox pilot on 2026-12-22 and requested closure. Implementation and automated checks correspond to `2db3ce2ed`. The [roadmap](../../../Roadmaps/Archive/2026-12/MonaRetainedUI.md) continues with [P4](MonaAdoptionReview.md).

### Evidence

On 2026-12-22 the pilot used base `d88f3e9f8`, Engine tree `2d449981ac422c9e4f8f9e3dd97c3e18fc5df71f` and Sandbox tree `d588be2e7f7c0048acb5eeac0105e53de4238152`. Win64 Debug editor built all targets. MonaCoreBoundaryTests, MonaViewportTests, ViewportTests, InputActionTests, WorldTests and SandboxGameplayTests passed together. Win64-Debug-DurinGame built SandboxGameReceipt, SandboxPluginBuild and EnginePluginBuild.

The [scene completion hook](../../../../Engine/Source/Runtime/Engine/Private/Client/SceneViewport.cpp) draws after successful scene output and before the existing presentation. The pass uses the actual acquired format (Vulkan prefers sRGB RGBA8 then BGRA8), Load and straight alpha. Pending, failed and missing targets do not run the overlay. The game loop polls navigation before simulation and submits UI independently of the world's pause flag. F10 is free in the default Sandbox bindings.

[Sandbox tests](../../../../Sandbox/Tests/Native/Private/SandboxGameplayTests.cpp) cover clean snapshots, Windows text masks, movement, pawn removal and respawn, scaled packets, wheel scrolling, pointer cancellation and activation, keyboard and simulated pad actions, repeat, disconnect, focus loss, pre-existing pause, capture policy, rebinding a second world and shutdown. Tests use a fake native window. A world rebind in memory does not exercise a cooked map failure.

### Presentation and frame samples

The fixture used a GTX 1060 6 GB, driver 32.0.15.8266, Vulkan 1.4.312, unchanged `Build/MonaP1Cook`, `/Game/Levels/GrayboxStage15`, 1280 × 720 logical and physical, unit scale, FIFO. Clear `DURIN_MONA_SAMPLE`. Set `DURIN_MONA_GAME` to 0 or 1. Run from the checkout with `DevTool.bat run --preset Win64-Debug-DurinGame --project Sandbox/Sandbox.dproject -- --cook-root=D:/Studyspace/Durin/Build/MonaP1Cook --exit-after-ticks=500`.

A temporary Launch probe before the final host split sampled 360 game frame intervals after 120 warmup frames. Both runs reported no active immediate backend, no errors and clean shutdown. The table identifies the logs under `Build/.agent-state/logs`.

| Idle live scene | Presentation serial | Median ms | P95 ms | DurinGame log prefix |
| --- | --- | ---: | ---: | --- |
| Pilot off | 117 → 477 | 16.603 | 17.944 | 20261222-191713-378459-36180 |
| HUD on | 117 → 477 | 16.696 | 17.090 | 20261222-192540-740628-9276 |

After probe removal, 180-tick runs without and with the pilot exited cleanly (194131 and 194144). Only the latter logged `Mona game overlay presented on main viewport`. A separate cooked companion check exposed an inventory freeze before Renderer registration. Loading Renderer before the first cooked lookup in `DURIN_MONA_SAMPLE=verify` fixed it. The 194452 rerun logged native-only and live companion scene presentation and clean exit. These paced samples cannot isolate UI cost. The probe was removed. Continuous gameplay and moving HUD measurements remain open for P4.

### Acceptance and handoff

The user reported normal operation in manual testing. This is overall acceptance of the [game controls](../../../Runtime/Gameplay/SandboxGameplay.md#standalone-mona-pilot). No separate physical controller, per-monitor DPI, failed-load or in-flight retirement results were supplied. Keep those distinctions in the P4 correctness review.

At closure the scope of P3G is functional acceptance. Matched continuous-input and moving HUD measurements move to P4 so both pilots use the same instrumentation and baseline rules. Captured frame intervals above are diagnostic only. Disable the pilot by clearing `DURIN_MONA_GAME` and relaunching.

## Goal

Run the Windows Debug cooked Sandbox game with no active immediate backend. Show a live player position HUD over the moving scene. Open a pause menu with Resume and a HUD visibility toggle. Navigate with keyboard, mouse and a standard gamepad. Verify that dismissing the menu restores the original gameplay state and that changing worlds releases the old tree.

Use an opt-in non-Shipping pilot and preserve the direct game path with the pilot off. Limit the first pass to one local player, one main viewport and flat screen-space C++ widgets. Defer authored assets, world-space widgets, split screen, a general input remapping UI, PIE integration and adoption decisions.

## Ownership and design

- **Sandbox** builds the widget tree and supplies the local pawn readout. **Engine** owns the per-viewport host, world binding, pause policy and gameplay input arbitration. Use the existing [Sandbox controller](../../../../Sandbox/Source/Runtime/Sandbox/Private/DefaultPlayerController.cpp) lifecycle. Engine must remain independent of Sandbox types.
- **MonaCore** owns stacking, hit testing and focus traversal. **Mona** prepares immutable paint packets and records a load-preserving overlay pass. Follow the division between Slate viewport composition and application input routing. Keep player and world references out of widgets, queued packets and render commands.
- **ApplicationCore** supplies platform device state. Keep platform polling outside controls. Use the [input action contract](../../../Runtime/Gameplay/InputActions.md) for cancellation, releases and held inputs.
- The [window-backed scene viewport](../../../../Engine/Source/Runtime/Engine/Private/Client/SceneViewport.cpp) remains the sole presentation owner. Reuse its acquired target and receipt path. Do not register the game window as a dedicated Mona surface, create another swapchain or copy the scene through a companion window.

## Implementation Stages

### Stage 0: Trace the standalone frame and input paths

- [x] Follow [GameEngine](../../../../Engine/Source/Runtime/Engine/Private/Engine/GameEngine.cpp), [EngineFrame](../../../../Engine/Source/Runtime/Launch/Private/EngineFrame.cpp) and the [viewport output contract](../../../Runtime/Rendering/Pipeline/ViewportRendering.md) through acquisition, scene completion, final transitions and present. Pin the hook before present, the color format, load operation and failure paths. Confirm that paused frames still render and route input.
- [x] Trace Escape, click-to-capture, focus loss and action cancellation. Check controller discovery, mapping and hotplug support. Where missing, add only the normalized device signals required in Stage 3. Reserve a conflict-free pause action for the pilot and document its binding.
- [x] Record revision, hardware, driver, preset, cook, map, viewport pixel and logical sizes, scale, pacing, warmup and sample count. Baseline the pilot-off scene and record presentation serials. Exit with a repeatable fixture and one named owner for every frame and input transition.

### Stage 1: Composite retained paint on the scene target

Requires Stage 0.

- [x] Give the primary game viewport an optional retained root. Prepare it on the application thread after model updates and before scene submission. Carry an immutable packet with matching target extent and world generation into the scene output callback. Keep the existing [native surface renderer](../../../../Engine/Source/Runtime/Mona/Private/Rendering/MonaSurfaceRenderer.cpp) responsible for drawing quads and text. Separate drawing into an acquired target from dedicated-window acquisition and presentation.
- [x] Preserve scene color, alpha blending, clipping, ordering and the final present transition. Reuse the cooked Mona shader path. Skip stale or empty overlays without losing a valid scene. Retain the current pending, failed, minimized and missing-target behavior. A successful HUD draw cannot certify a failed scene.
- [x] Verify the successful scene and overlay receipt path, single presentation serial advance per sampled frame and companion regression. Carry forced stale-target cases into P4.

### Stage 2: Mount a live HUD and layered menu

Requires Stage 1.

- [x] Compose a fill-sized overlay with an anchored, non-interactive HUD and a centered modal layer. Allow decorative content to pass pointer input through. Keep layout and input in the same logical coordinates, converting to framebuffer pixels once. Constrain the menu on small windows.
- [x] Push player position into labels only when the displayed value changes. Handle missing or replaced pawns without retaining them. Reuse clean layout, text and paint snapshots while the scene continues rendering. Implement Resume and Show or Hide HUD as model actions.
- [x] Check HUD text, movement, respawn and scaled packet geometry in tests. Record overall manual acceptance separately from device-specific evidence.

### Stage 3: Route pause and navigation across devices

Requires Stage 2.

- [x] Keep [existing Escape and recapture behavior](../../../Runtime/Gameplay/SandboxGameplay.md) in gameplay. Open with the pilot pause action or controller Start. Store prior pause, input, cursor and capture state. Pause through DWorld, focus Resume and release look capture. Keep UI navigation running during paused simulation. Resume, Escape or controller Back dismisses the menu. Preserve an independently paused world.
- [x] Support Tab, Shift+Tab, arrows, Enter, Space, pointer activation, D-pad and controller confirm. Normalize press, release and repeat independently of frame rate. Handle controller loss and reconnection without stuck focus or duplicate activation. Preserve keyboard fallback.
- [x] Gate both event-time handling and tick-time gameplay evaluation. Forward physical releases, cancel pending movement and suppress held actions until released. Consume the opening and closing edges exactly once. Never recapture an unfocused window or leak the Resume click into gameplay. Reset mouse deltas on return.
- [x] Exercise menu toggles, cancellation, input ownership and simulated gamepad navigation. Record the user’s manual result.

### Stage 4: Retire bindings across world changes

Requires Stages 1–3.

- [x] Bind the host to the actual viewport, world and local player lifetime. Track replacement independently of scene generation. Invalidate commands from retired bindings. Cancel interaction, detach callbacks and clear references before teardown. Release only pause and input state owned by this host.
- [x] Verify replacement and retirement with in-memory worlds and clean standalone exit. Carry fault injection and live viewport recreation into P4.

### Stage 5: Qualify the standalone pilot

Requires Stage 4.

- [x] Follow the [build](../../../Agents/BuildAndRun.md) and [test](../../../Agents/Testing.md) workflows. Cover MonaCoreBoundaryTests, MonaViewportTests, ViewportTests, InputActionTests and WorldTests with focused game-host cases. Build the cooked Sandbox game and required plugins. Rebuild affected editor consumers to protect shared viewport and input contracts.
- [x] Run pilot-off and pilot-on standalone checks against matching cooked content. Record backend state, scene and overlay evidence, presentation serials, errors and teardown. A process exit or companion presentation alone cannot pass this gate.
- [x] Record user acceptance and identify where physical-device results were not reported separately.
- [x] Update the owning viewport, gameplay and [Mona](../../../Runtime/Application/MonaWidgets.md) guides. Hand off the idle fixture, fallback and remaining matched measurements to [P4](MonaAdoptionReview.md).

# Mona Game Surface Plan

Summary: Composite a retained C++ HUD and pause menu into the standalone Sandbox game viewport with one presentation owner and reversible input capture.

Last reviewed: 2026-12-22

Status: Active
Completed:

## Current Status

[P2](MonaCommonControls.md) provides the controls and [P3E](MonaPropertyEditing.md) passed user acceptance. This independent game pilot is ready for Stage 0 of the [roadmap](../Roadmaps/MonaRetainedUI.md). No implementation or validation has started. [P1](MonaNativeSurface.md) demonstrated a separate native companion. The remaining integration is in the game window itself.

## Goal

Run the Windows Debug cooked Sandbox game with no active immediate backend. Show a live player position HUD over the moving scene. Open a pause menu with Resume and a HUD visibility toggle. Navigate with keyboard, mouse and a standard gamepad. Verify that dismissing the menu restores the original gameplay state and that changing worlds releases the old tree.

Use an opt-in non-Shipping pilot and preserve the direct game path with the pilot off. Limit the first pass to one local player, one main viewport and flat screen-space C++ widgets. Defer authored assets, world-space widgets, split screen, a general input remapping UI, PIE integration and adoption decisions.

## Ownership and design

- **Sandbox** builds the widget tree and supplies the local pawn readout. **Engine** owns the per-viewport host, world binding, pause policy and gameplay input arbitration. Use the existing [Sandbox controller](../../Sandbox/Source/Runtime/Sandbox/Private/DefaultPlayerController.cpp) lifecycle. Engine must remain independent of Sandbox types.
- **MonaCore** owns stacking, hit testing and focus traversal. **Mona** prepares immutable paint packets and records a load-preserving overlay pass. Follow the division between Slate viewport composition and application input routing. Keep player and world references out of widgets, queued packets and render commands.
- **ApplicationCore** supplies platform device state. Keep platform polling outside controls. Use the [input action contract](../Runtime/Gameplay/InputActions.md) for cancellation, releases and held inputs.
- The [window-backed scene viewport](../../Engine/Source/Runtime/Engine/Private/Client/SceneViewport.cpp) remains the sole presentation owner. Reuse its acquired target and receipt path. Do not register the game window as a dedicated Mona surface, create another swapchain or copy the scene through a companion window.

## Implementation Stages

### Stage 0: Trace the standalone frame and input paths

- [ ] Follow [GameEngine](../../Engine/Source/Runtime/Engine/Private/Engine/GameEngine.cpp), [EngineFrame](../../Engine/Source/Runtime/Launch/Private/EngineFrame.cpp) and the [viewport output contract](../Runtime/Rendering/Pipeline/ViewportRendering.md) through acquisition, scene completion, final transitions and present. Pin the hook before present, the color format, load operation and failure paths. Confirm that paused frames still render and route input.
- [ ] Trace Escape, click-to-capture, focus loss and action cancellation. Check controller discovery, mapping and hotplug support. Where missing, add only the normalized device signals required in Stage 3. Reserve a conflict-free pause action for the pilot and document its binding.
- [ ] Record revision, hardware, driver, preset, cook, map, viewport pixel and logical sizes, scale, pacing, warmup and sample count. Baseline the pilot-off scene and record presentation serials. Exit with a repeatable fixture and one named owner for every frame and input transition.

### Stage 1: Composite retained paint on the scene target

Requires Stage 0.

- [ ] Give the primary game viewport an optional retained root. Prepare it on the application thread after model updates and before scene submission. Carry an immutable packet with matching target extent and world generation into the scene output callback. Keep the existing [native surface renderer](../../Engine/Source/Runtime/Mona/Private/Rendering/MonaSurfaceRenderer.cpp) responsible for drawing quads and text. Separate drawing into an acquired target from dedicated-window acquisition and presentation.
- [ ] Preserve scene color, alpha blending, clipping, ordering and the final present transition. Reuse the cooked Mona shader path. Skip stale or empty overlays without losing a valid scene. Retain the current pending, failed, minimized and missing-target behavior. A successful HUD draw cannot certify a failed scene.
- [ ] Test draw order, resource lifetime, resize between preparation and consumption, and the absence of a second acquire, clear or present. Exit with a visible overlay on a live cooked scene, one successful present per eligible frame, valid scene receipts and unchanged pilot-off and companion paths.

### Stage 2: Mount a live HUD and layered menu

Requires Stage 1.

- [ ] Compose a fill-sized overlay with an anchored, non-interactive HUD and a centered modal layer. Allow decorative content to pass pointer input through. Keep layout and input in the same logical coordinates, converting to framebuffer pixels once. Constrain the menu on small windows.
- [ ] Push player position into labels only when the displayed value changes. Handle missing or replaced pawns without retaining them. Reuse clean layout, text and paint snapshots while the scene continues rendering. Implement Resume and Show or Hide HUD as model actions.
- [ ] Verify visible text coverage and scene visibility, unchanged snapshots while idle, updates after movement and respawn, pointer alignment at 100%, 125% and 150%, repeated resize, minimize and restore. Exit with the HUD leaving mouse look and movement unaffected.

### Stage 3: Route pause and navigation across devices

Requires Stage 2.

- [ ] Keep [existing Escape and recapture behavior](../Runtime/Gameplay/SandboxGameplay.md) in gameplay. Open with the pilot pause action or controller Start. Store prior pause, input, cursor and capture state. Pause through DWorld, focus Resume and release look capture. Keep UI navigation running during paused simulation. Resume, Escape or controller Back dismisses the menu. Preserve an independently paused world.
- [ ] Support Tab, Shift+Tab, arrows, Enter, Space, pointer activation, D-pad and controller confirm. Normalize press, release and repeat independently of frame rate. Handle controller loss and reconnection without stuck focus or duplicate activation. Preserve keyboard fallback.
- [ ] Gate both event-time handling and tick-time gameplay evaluation. Forward physical releases, cancel pending movement and suppress held actions until released. Consume the opening and closing edges exactly once. Never recapture an unfocused window or leak the Resume click into gameplay. Reset mouse deltas on return.
- [ ] Test same-tick press and release, held movement, repeated toggles, loss of focus during activation, switching devices and disconnect. Exit with no movement or interaction while the menu owns input, no camera jump or phantom action on resume, and restored prior capture policy.

### Stage 4: Retire bindings across world changes

Requires Stages 1–3.

- [ ] Bind the host to the actual viewport, world and local player lifetime. Track replacement independently of scene generation. Invalidate commands from retired bindings. Cancel interaction, detach callbacks and clear references before teardown. Release only pause and input state owned by this host.
- [ ] Exercise pawn replacement, level reload with menu open, failed load, viewport recreation and shutdown with work in flight. Confirm old objects are collectible, retired packets cannot appear on the next scene, and exactly one HUD and input subscription remain after each successful replacement.

### Stage 5: Qualify the standalone pilot

Requires Stage 4.

- [ ] Follow the [build](../Agents/BuildAndRun.md) and [test](../Agents/Testing.md) workflows. Cover MonaCoreBoundaryTests, MonaViewportTests, ViewportTests, InputActionTests and WorldTests with focused game-host cases. Build the cooked Sandbox game and required plugins. Rebuild affected editor consumers to protect shared viewport and input contracts.
- [ ] Run pilot-off and pilot-on standalone checks against matching cooked content. Record backend state, scene and overlay evidence, presentation serials, errors and teardown. A process exit or companion presentation alone cannot pass this gate.
- [ ] Leave interactive verification to the user. Record actual keyboard, pointer and physical gamepad navigation, capture restoration, mixed DPI and world replacement separately from simulated input. Keep any unverified device gate open.
- [ ] Update the owning viewport, gameplay and [Mona](../Runtime/Application/MonaWidgets.md) guides. Record matched idle, continuous input and live scene plus HUD samples for P4 with limitations and fallback instructions. Close after automated and manual acceptance. P4 owns the adoption decision.

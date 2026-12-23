# Mona Pilot Stability Plan

Summary: Restore reliable cooked window and map transitions before reconsidering the Sandbox HUD or expanding retained property editing.

Last reviewed: 2026-12-23

Status: Archived
Completed: 2026-12-23

## Current Status

Closed at the user's request after the fixes and window-free verification through `bd151c224`. The [next plan](MonaPilotAcceptance.md) carries the open acceptance gates below. Unchecked items remain unverified. This handoff changes only documentation, so the recorded build and test evidence still applies. The original failures have [reproduction logs](MonaAdoptionReview.md#cooked-transition-findings).

- **Editor — keep immediate Details as default.** The [camera benchmark](#live-binding-cost-without-a-window) passed the row budget in three runs. Live synchronization, frame time and input latency remain open. Return to immediate Details if either panel loses an edit or diverges from history.
- **Game — keep direct rendering as default.** The [acquisition](#vulkan-recovery) and [travel](#cooked-travel-recovery) tests passed separately. Real presentation, travel with input and sustained HUD costs remain open. Disable the HUD on stale output, lost input or duplicate activation. A failure in both modes requires a shared runtime fix.

### Vulkan recovery

The local UE 5.8.0 reference (CL 53629095, VulkanSwapChain.cpp, AcquireImageIndex) handles out-of-date acquisition by result code and preserves the semaphore slot. Durin now uses the Vulkan-Hpp output-parameter overload so the existing recoverable result path executes before any exception. Only successful or suboptimal acquisition consumes a slot. Failed recreation skips the immediate retry on the stale chain. Other fatal error policy remains unchanged.

Win64 Debug on the Stage 1 changes over `a71288fac`: `VulkanRHIIntegrationTests` filtered to `FVulkanSwapchainSelectionTests.*` passed (CTest prefix 20261223-133345). The new case covers zero extent followed by a drawable surface. It does not force a driver error or demonstrate a real restore. The game build with both fixes passed (133837).

On `4bb93467c` plus the Stage 1 changes, Win64 Debug `VulkanRHIIntegrationTests` filtered to `FVulkanSwapchainSelectionTests.*` passed (CTest prefix 20261223-140357). The test invokes the production acquisition state through Vulkan-Hpp with a local dispatch stub. Starting with an acquired image, two out-of-date results, not-ready and timeout all invalidate the image without advancing the slot. Suboptimal and normal acquisition resume and wrap the two slots. The test does not create a window, exercise driver synchronization or prove presentation after restore.

### Cooked travel recovery

The no-window cooked fixture reproduced `AssetLoad::AlreadyExists` with incremental gather enabled (CTest prefix 20261223-132903). A released world left a package registration visible until destruction. UE 5.8.0 CL 53629095 uses `UEngine::LoadMap` and the default `TrimMemory` full purge before loading the destination. Durin preserves [frame-end GC ownership](../../../Runtime/Application/RuntimeLifecycle.md) and waits for that full purge before submitting the new load. The general asset loader and duplicate checks are unchanged. This may add a pause during travel.

Win64 Debug on the Stage 2 changes over `1c9bf0aee`: WorldTests, SandboxGameplayTests, AssetRuntimeLifecycleTests, AssetPackageTests and AssetPackageReloadTests passed (CTest prefix 20261223-133815). The cooked fixture opens a package, reloads the paused world by object path, then reloads by package path. It checks old-world release, one active world, unpaused play and a visible required level. Test hosts now retain unsaved source assets explicitly and check weak identities across collection because allocator addresses can repeat. SandboxGameReceipt, SandboxPluginBuild and EnginePluginBuild passed (133837). The remaining window and input checks require a separate interactive session.

### HUD and viewport verification

The replacement-world test first failed at `Retired.expired()` (20261223-140459). Detaching content left the previous paint list in the root until its next update. A detached host can stay idle indefinitely. The game layer now publishes empty content on detach, releasing its reference while consumers retain their own immutable snapshots.

Win64 Debug at `455072555` plus Stage 2 changes. CTest prefixes under `Build/.agent-state/logs/`:

- `20261223-140631` passed SandboxGameplayTests, WorldTests and InputActionTests. Three simulated game-layer cycles checked held movement reset, ignored repeat, gamepad confirmation, fresh movement, packet creation from a retained snapshot after detach, snapshot release, direct gameplay and departing-world collection. Cooked package travel ran in a separate fixture.
- `20261223-140649` passed MonaViewportTests filtered to `FViewportPresentationTests.*:FMonaSurfaceTests.*:FMonaControls.MixedDpiWindowsReleasePagesIndependently:FMonaControls.ScrollingReleasesSupersededPagesAndPreservesInFlightGlyphs`. `20261223-140657` passed ViewportTests filtered to `FDetailsPanelTargetingTests.Retained*:FSceneViewportReceiptTests.*`. These use simulated windows or viewports. No actual swapchain or physical devices were involved.
- Editor and game builds passed (140745 and 140747). The standalone game still needs an integrated run for travel with actual input and presentation.

### Camera row attribution

Win64 Debug at `31e0c401e`. The no-window ViewportTests case `FDetailsPanelTargetingTests.CompareCameraRowBuilds` passed (20261223-140711). Reproduce with `python Tools/MonaReview/review.py rows Build/MonaP4/V1/StabilityRows.csv`. The analyzer validated 9,360 samples. Its seven offline tests passed. Each row below reports the median of 600 samples after 180 warmup frames per arm, in microseconds.

| Pair | Idle immediate → retained | Drag immediate → retained | Drag delta | Preview immediate → retained | Retained root update |
| --- | --- | --- | --- | --- | --- |
| 1 | 93.1 → 0.1 | 139.8 → 214.1 | +74.3 | 69.8 → 80.0 | 68.8 |
| 2 | 64.1 → 0.1 | 138.7 → 205.6 | +66.9 | 69.4 → 76.6 | 65.5 |
| 3 | 64.0 → 0.1 | 146.3 → 192.9 | +46.6 | 73.6 → 72.6 | 60.4 |

The median drag delta exceeded the 50 µs allowance by 16.9 µs. Reference spreads were 29.1 µs idle and 7.6 µs dragging. The earlier `Repeat.csv` had a 71.3 µs drag delta and 67.1–68.4 µs root updates. In both captures the largest separately timed retained cost beyond shared preview work was `Root.Update()`. This interval covers layout and paint publication. It cannot isolate text, prove a live frame regression or justify caching. Medians of nested spans do not add exactly.

### Viewport coordinate synchronization

The user observed that dragging a gizmo left Mona Details stale even after release while immediate Details updated. The no-window regression on `581a71e03` reproduced stale X, Y and Z during the gesture and after commit (CTest prefix 20261223-141822). Gizmo writes bypass reflected notifications. The companion now samples the selected component's relative location on refresh and silently updates changed axes.

Win64 Debug with the fix passed 45 ViewportTests cases filtered to `FDetailsPanelTargetingTests.Retained*:FTransformProxyTests.*:FTransformGizmoTests.*` (20261223-142023). The regression uses a real transform proxy and transaction state with an offset parent. It checks preview, cancellation, release before the next refresh, a single undo record, redo and parent-only movement. Live window verification remains manual.

UE 5.8 refreshes cached transform values in `FComponentTransformDetails::Tick` via `CacheDetails()`. The follow-up to `d09291cb0` keeps that pull model in Mona's row refresh. The selected component's three or four numeric rows read their existing bindings and compare against the last model value. This removes the panel's separate axis cache and widget references. The earlier idle timings predate these binding reads.

Win64 Debug passed the same 45 filtered ViewportTests cases (20261223-145932), including new checks for direct camera field-of-view changes and restoration without extra undo records. No editor window was opened.

### Live binding cost without a window

The earlier fixture skipped idle reads and explicitly read all four rows while dragging. The updated fixture subscribes to property changes and calls `Rows.Refresh(Camera)` in both workloads. It times refresh separately from preview and root update. Run `ViewportTests` filtered to `FDetailsPanelTargetingTests.CompareCameraRowBuilds` with `DURIN_MONA_ROWS` set to a fresh absolute CSV path. Use `python Tools/MonaReview/review.py rows <path>` to check the trace. Each Win64 Debug capture below contains 9,360 samples under `Build/MonaP4/V1/`. The columns show median refresh cost and median paired total row time differences against immediate Details, in µs, after the same warmup as above.

| CSV | CTest prefix | Idle refresh | Drag refresh | Idle delta | Drag delta |
| --- | --- | ---: | ---: | ---: | ---: |
| AxisControl.csv | 20261223-150657 | 0.1 | 11.9 | -63.8 | +26.9 |
| BindingRows.csv | 20261223-150721 | 48.3 | 50.9 | -15.0 | +75.8 |
| BindingCheck.csv | 20261223-150906 | 0.9 | 12.9 | -62.9 | +39.2 |
| BindingRepeat.csv | 20261223-150931 | 0.9 | 12.7 | -62.1 | +28.9 |
| BindingThird.csv | 20261223-151005 | 0.9 | 13.3 | -69.1 | +42.8 |

AxisControl temporarily reproduced the previous XYZ comparison in the fixture. BindingRows measured `626658623`. The final three runs use component getters in the binding to skip unchanged samples. Changed and invalidated rows still use reflected reads. No additional cache or panel-specific controls were needed.

All three runs meet the 50 µs row allowance. Reference median ranges stayed within 8.7 µs. One repeat pair reached +96.4 µs with elevated preview and root update times. Keep the companion opt-in pending live checks. This fixture drags the X control and cannot measure viewport input latency or frame p95. The first optimized capture passed 46 ViewportTests cases including the previous 45 regressions. All 56 filtered reflected edit session cases passed (20261223-150952), along with seven offline analyzer tests.

## Goal

Recover a drawable viewport after minimize and a playable world after same-map travel. Then decide independently whether either pilot can expand under the [first-release criteria](MonaAdoptionReview.md#first-release-criteria). Exclude shell migration, cold-start tuning and additional caching from this work.

## Implementation Stages

### Stage 1: Recover Vulkan presentation after minimization

- [x] Reproduce the direct failure with the recorded Win64 Debug cook. Resize 1280 × 720 to 1024 × 640 and back, resume, minimize while rendering, then restore. Retain the first failed acquire and swapchain state.
- [x] Trace [image acquisition](../../../../Engine/Source/Runtime/VulkanRHI/Private/VulkanSwapchain.cpp) and [viewport recreation](../../../../Engine/Source/Runtime/VulkanRHI/Private/VulkanViewport.cpp). Check whether the throwing acquisition overload bypasses recoverable result handling. Preserve fatal errors and semaphore ownership.
- [x] Cover unavailable and restored extent, out-of-date acquisition, semaphore reuse and subsequent successful acquisition without a native window.
- [ ] Follow the [testing workflow](../../../Agents/Testing.md) for GPU coverage. Require repeated direct and HUD cycles with fresh output, no stale submission, no crash and clean shutdown.

### Stage 2: Restore the cooked world after paused travel

- [x] Isolate the reload independently of resizing. Compare package and object paths, paused and running worlds, and the lifetime of the old package through collection. Capture the map completion diagnostic and world count.
- [x] Add a cooked regression for the failing path. Fix the evidenced ownership or load-order defect without weakening duplicate-package checks. Cover rejected preflight, failure after retirement and a successful retry.
- [x] Verify one playable world after cooked travel and old-world collection. Exercise HUD rebind, duplicate input suppression, retired paint ownership, stale viewport receipts and direct fallback in separate no-window fixtures.
- [ ] Confirm the combined cooked path with a real viewport. Require one active HUD when enabled, one activation per input, movement and fresh rendered output after travel. Verify direct fallback too.

### Stage 3: Reassess the pilots independently

- [ ] Repeat affected game comparisons after both fixes. Use matched moving, paused and stationary runs with stable baselines. Check input-to-present latency, memory growth and the remaining physical controller and DPI gaps. Preserve unverified cases as limits on supported scope.
- [x] Attribute the earlier 21.3 µs drag overrun with the isolated row counters and repeat the matched no-window comparison.
- [x] Reproduce and correct stale Mona Details coordinates after viewport movement. Cover cancellation, save settlement and undo in no-window tests.
- [x] Measure live binding refresh in the no-window camera fixture and recheck idle and drag against the first-release row allowance.
- [ ] Independently compare matched camera drag and idle in the live editor. Confirm that dragging the selected component updates both panels during the gesture and after release.
- [x] Publish separate decisions with raw evidence locations and rollback triggers. Require correctness and stable measurements before changing either default. Follow the [build workflow](../../../Agents/BuildAndRun.md) for affected consumers and remove temporary probes before handoff.

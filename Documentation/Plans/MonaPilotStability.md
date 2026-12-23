# Mona Pilot Stability Plan

Summary: Restore reliable cooked window and map transitions before reconsidering the Sandbox HUD or expanding retained property editing.

Last reviewed: 2026-12-23

Status: Active
Completed:

## Current Status

The [adoption review](MonaAdoptionReview.md#final-disposition) kept both pilots opt-in. The direct game crashed during minimization. A separate same-map reload failed with the HUD both disabled and enabled. Start with the direct path to isolate shared engine behavior. Preserve the immediate Details and direct game defaults.

## Goal

Recover a drawable viewport after minimize and a playable world after same-map travel. Then decide independently whether either pilot can expand under the [first-release criteria](MonaAdoptionReview.md#first-release-criteria). Exclude shell migration, cold-start tuning and additional caching from this work.

## Implementation Stages

### Stage 1: Recover Vulkan presentation after minimization

- [ ] Reproduce the direct failure with the recorded Win64 Debug cook. Resize 1280 × 720 to 1024 × 640 and back, resume, minimize while rendering, then restore. Retain the first failed acquire and swapchain state.
- [ ] Trace [image acquisition](../../Engine/Source/Runtime/VulkanRHI/Private/VulkanSwapchain.cpp) and [viewport recreation](../../Engine/Source/Runtime/VulkanRHI/Private/VulkanViewport.cpp). Check whether the throwing acquisition overload bypasses recoverable result handling. Preserve fatal errors and semaphore ownership.
- [ ] Add regression coverage for unavailable extent, out-of-date acquire and successful restoration. Follow the [testing workflow](../Agents/Testing.md) for GPU coverage. Require repeated direct and HUD cycles with fresh output, no stale submission, no crash and clean shutdown.

### Stage 2: Restore the cooked world after paused travel

- [ ] After Stage 1, isolate the reload independently of resizing. Compare package and object paths, paused and running worlds, and the lifetime of the old package through collection. Capture the map completion diagnostic and world count.
- [ ] Add a cooked regression for the failing path. Fix the evidenced ownership or load-order defect without weakening duplicate-package checks. Cover rejected preflight, failure after retirement and a successful retry.
- [ ] Require one playable world after successful travel, old-world collection, one active HUD when enabled, no duplicate activation, no stale viewport receipt and working direct fallback. Exercise input and rendering again after recovery.

### Stage 3: Reassess the pilots independently

- [ ] Repeat affected game comparisons after both fixes. Use matched moving, paused and stationary runs with stable baselines. Check input-to-present latency, memory growth and the remaining physical controller and DPI gaps. Preserve unverified cases as limits on supported scope.
- [ ] Independently compare matched camera drag and idle in the live editor. Attribute the 21.3 µs drag overrun before optimizing. Verify cancellation, save and undo only where changed behavior needs new evidence.
- [ ] Publish separate decisions with raw evidence locations and rollback triggers. Require correctness and stable measurements before changing either default. Follow the [build workflow](../Agents/BuildAndRun.md) for affected consumers and remove temporary probes before handoff.

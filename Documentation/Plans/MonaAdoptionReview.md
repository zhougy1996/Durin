# Mona Adoption Review Plan

Summary: Decide where retained Mona UI can expand by comparing correctness, cost and fallback options for Sandbox HUD and editor property editing.

Last reviewed: 2026-12-22

Status: Active
Completed:

## Current Status

Both entry gates in the [roadmap](../Roadmaps/MonaRetainedUI.md) passed. [P3E](MonaPropertyEditing.md) covers four numeric rows in a separate window. [P3G](MonaGameSurface.md) covers a single local player in cooked Sandbox. Stage 0 is ready. No comparisons or migration decisions have been made.

The [P1 baseline](MonaNativeSurface.md) measured the whole editor with a live scene. P3G measured paced game frame intervals. Neither isolates the work of equivalent UI. Use these records to reproduce fixtures only.

## Goal

Publish independent decisions for the next editor property workload and the standalone game layer. Keep the existing defaults throughout the review. Defer shell migration, new authoring tools, finer invalidation, GPU caching and ImGui removal. A documented hold is a valid outcome.

## Implementation Stages

### Stage 0: Define comparable workloads and decision rules

Requires both pilots. Freeze the following comparison matrix before collecting candidate results.

| Workload | Reference and candidate | Controls |
| --- | --- | --- |
| Idle editor | Immediate and retained versions of the same four rows | Same component, selected fields, values, labels, font size, visible area and static scene |
| Continuous editor drag | Same rows and property write path | Same axis, starting value, gesture duration, update count, final value and undo result |
| Live game | Direct scene, visible stationary HUD, changing HUD, paused menu | Pair each HUD run with the same scene motion and input without the HUD. Compare paused states separately. |

- [ ] Pin revision, presets, hardware, driver, RHI, cook, map, camera, scale, logical and pixel sizes, pacing, warmup and run order. Use Windows Debug for continuity. Limit conclusions to measured configurations.
- [ ] Choose a matched editor host or isolate row costs and report additional window overhead separately. Treat unmatched docked and companion totals as exploratory. The game comparison measures incremental overhead. It cannot establish superiority over an equivalent immediate HUD.
- [ ] Select the primary UI metric per workload, acceptable latency, memory and frame-time limits, and a minimum useful improvement. Specify how baseline variability sets numerical thresholds. Exit with a written protocol and explicit rejection criteria.

### Stage 1: Attribute costs and freeze the baseline

Requires Stage 0.

- [ ] Trace frame entry in [EngineFrame](../../Engine/Source/Runtime/Launch/Private/EngineFrame.cpp), [widget publication](../Runtime/Application/MonaWidgets.md), packet preparation, backend submission and [presentation](../Runtime/Rendering/Pipeline/ViewportRendering.md#game-window-path). Instrument both paths behind an opt-in switch. Count game overlay preparation within scene submission exactly once.
- [ ] Correlate frame, surface and generation across threads. Collect UI build, layout and paint reuse, submission, render-thread copy time, uploaded bytes, draw calls, cache memory, frame intervals and input-to-present latency where observable. Separate scene work and present waits. Report GPU UI time only with attributable timestamps. Mark missing counters unavailable.
- [ ] Check probe overhead with instrumentation off and on. Collect repeated reference runs. Freeze numeric budgets and rejection thresholds from Stage 0 before inspecting candidate samples. Exit with retrievable raw reference data and a repeatable summary calculation.

### Stage 2: Verify behavior and fallback

Requires Stage 1. Reuse applicable evidence under the [testing workflow](../Agents/Testing.md#choose-execution). Record the tested revision and distinguish automated, simulated and user observations.

- [ ] Verify [property editing](../Editor/Architecture/LevelEditing/LevelEditorDetails.md#retained-component-pilot) under preview, commit, no-op, Escape, focus loss, read-only targets, selection replacement and save. Check one undo record per changed gesture, redo and refresh in both views. Confirm the original panel still works with the pilot closed.
- [ ] Verify [game controls](../Runtime/Gameplay/SandboxGameplay.md#standalone-mona-pilot), held movement across pause, mixed devices, physical pad disconnect and reconnect, mouse capture and pointer alignment at 100%, 125% and 150%. Leave interactive checks to the user. Record gaps explicitly.
- [ ] Cover queued resize, minimize and restore, failed scene and map load, reload while paused, viewport recreation and shutdown in flight. Check old world collection, stale packet rejection, one active HUD, one activation per input and a single presentation owner. Verify pilot-off startup.
- [ ] Exit with a parity table. A failed or unverified required behavior blocks expansion for its workload. Identify the owner and reproduction steps for each gap.

### Stage 3: Run paired measurements

Requires the frozen baseline and Stage 2 parity table.

- [ ] Alternate run order across at least three paired repetitions. Start with 180 warmup frames and 600 measured frames per run. Use the same input trace or record actual action counts and reject mismatched runs. Preserve stalls and document exclusions. Separate cold creation from steady state.
- [ ] Record raw frame samples and run metadata under ignored `Build/` or in retrievable CI artifacts. Publish paths, per-run median and nearest-rank p95, paired deltas, variability, peak and steady cache memory, and budget results. Check idle reuse against dirty updates and identify whether text, uploads, submission or waits dominate.
- [ ] Exit with comparable results or a documented evidence gap for each row. Reject claims below the noise floor. Rerun affected pairs if relevant inputs change.

### Stage 4: Publish the adoption decision

Requires Stage 3. Follow the [build](../Agents/BuildAndRun.md) and [test](../Agents/Testing.md) workflows for changed instrumentation and affected editor and cooked game consumers. Confirm that disabling probes restores normal behavior.

- [ ] Approve a bounded editor expansion only with correctness parity, measurable benefit above the frozen threshold and no budget breach. Otherwise keep immediate Details available and retained editing opt-in. Name the next eligible property workload or the blocker.
- [ ] Decide separately whether the game layer meets its incremental cost and correctness budgets. Retain the direct scene fallback. Record the supported scope, remaining regressions and rollback trigger for both pilots.
- [ ] Assign or defer each conditional roadmap item with evidence. Require cost attribution before proposing finer caches. Record memory, latency and resource retirement risks. Keep shell migration subject to virtualization, IME, docking and multi-window readiness.
- [ ] Publish results and evidence locations here. Update lasting runtime, editor and module contracts where behavior changed. Close the [roadmap](../Roadmaps/MonaRetainedUI.md) only after every required exit and conditional disposition is recorded.

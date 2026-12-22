# Mona Adoption Review Plan

Summary: Decide where retained Mona UI can expand by comparing correctness, cost and fallback options for Sandbox HUD and editor property editing.

Last reviewed: 2026-12-22

Status: Active
Completed:

## Current Status

The foreground baseline, stationary game comparison, automated lifecycle checks and four-row CPU diagnostic are complete. Keep both pilots opt-in. Retained idle savings fall below the frozen minimum and simulated X dragging costs more. Stage 2 still needs interactive and integrated game coverage. Stage 3 still needs foreground interaction measurements. Windows font factory reuse and startup warmup are implemented. The final steady-state frame regression gate requires a stable rerun.

The [P1 baseline](MonaNativeSurface.md) measured the whole editor with a live scene. P3G measured paced game frame intervals. Neither isolates the work of equivalent UI. Use these records to reproduce fixtures only.

### Evidence and limitations

The first P4 implementation at `2ef910ccc` passed three native suites and five offline tests. The initial CPU-contended background batch predates focus tagging. Its four CSVs under `Build/MonaP4/` are diagnostic only.

The protocol checks focus across warmup and measurement. Whole-shell and unmatched companion costs cannot establish a four-row benefit.

### Capture and analysis

- Set `DURIN_MONA_REVIEW` to a new absolute CSV filename under an existing ignored build directory. Each process needs a fresh path. A normal shutdown writes up to 65,536 records. Keep the variable unset outside review runs. Non-Shipping only.
- Leave `DURIN_MONA_SAMPLE` unset. Clear `DURIN_MONA_GAME` for direct runs and set it to `1` for the HUD. For editor Details use a camera component with X, Y, Z and field of view. Leave all gestures to the user. Record active window sizes, scale, selected object, workload and gesture counts alongside each file.
- Compare a run without instrumentation, a run with `DURIN_MONA_FRAMES_ONLY=1` and a full run with that variable unset. Measure probe-off elapsed time externally. Repeat with the same visible content. For manual intervals keep the host focused, collect 180 warmup frames and 600 uninterrupted workload frames, then close normally.
- Run `python Tools/MonaReview/review.py hud <file.csv>` with mode `direct`, `hud`, `editor` or `details`. Use `direct` for frame-only output. Override the zero-based start with `--start N` for a later interval. Report nearest-rank median, p95 and maximum per stable surface. Reject geometry, generation or focus changes, missing samples and non-equivalent workloads. Inspect the host log for presentation and errors separately.
- Times are in milliseconds. Frame build includes native surface preparation. Scene submission includes game overlay preparation. The analyzer subtracts the latter once. Render recording includes geometry buffer update time (`copy`). Sum preparation and recording only as a CPU work estimate across threads. Sync includes host waiting and does not isolate presentation.
- Upload counts cover geometry and newly uploaded retained text. Resident bytes cover geometry buffer capacity and retained CPU/GPU text payload, excluding allocator overhead, shared atlases, other textures and widget allocations. Reuse tracks identical paint snapshots. Layout-only reuse, isolated GPU time, input-to-present latency and matched editor row timing remain unavailable. A missing measurement is never a zero-cost result.

### Foreground references and parity

The 2026-12-22 foreground review uses base `2ef910ccc` with the raw timing fix in this change. `GetEngineFrameTiming()` blends 25% of the current frame with 75% of the previous display value. Subtracting a single HUD preparation from that average gave a negative remainder in three steady frames of the first HUD run. Reject **all** earlier timings including the initial foreground references. The P3G probe also used display averages. It remains evidence for presentation counts only. `CalculateFPSTimings()` now returns the current sample before smoothing. The display API is unchanged. The analyzer requires `raw_interval`.

Game receipt and both plugin targets, editor Launch and EngineFrameTimingTests rebuilt. EngineFrameTimingTests verified raw, averaged and skipped phases. All six offline tests passed including rejection of old data. Earlier P3G and P4 interaction tests apply to unchanged controls and event dispatch.

Use only `Build/MonaP4/Raw/` with the frozen fixture and 800-tick automatic exits. Each accepted tagged run has 180 foreground warmup frames and 600 measured frames. CSV filenames below omit the extension. Read the corresponding DurinGame and DurinEditor logs under `Build/.agent-state/logs`. External elapsed seconds include startup, CSV output and shutdown. Probe-off focus cannot be verified from CSV. No gestures were automated.

External seconds (off / frames-only / median full) were 15.476 / 17.053 / 16.549 for Game and 16.360 / 16.214 / 16.255 for Editor. Game full runs ranged from 16.052 to 18.927 seconds. Treat the observed differences as noisy, with no established per-frame probe penalty. Use full instrumentation on both sides. Log prefixes in run order are 201620, 201636, 201656, 201713, 201729 for Game and 201756, 201812, 201828, 201845, 201901 for Editor.

| Reference | Frame interval | UI build | UI submit | Immediate copy | Immediate recording |
| --- | ---: | ---: | ---: | ---: | ---: |
| base1 | 16.700 / 17.655 | .0027 / .0038 | .0014 / .0030 | — | — |
| base2 | 16.662 / 17.971 | .0019 / .0026 | .0008 / .0014 | — | — |
| base3 | 16.684 / 17.401 | .0018 / .0023 | .0008 / .0011 | — | — |
| ed1 | 16.690 / 17.629 | 1.618 / 1.872 | .078 / .097 | .084 / .147 | .188 / .280 |
| ed2 | 16.668 / 17.579 | 1.619 / 1.881 | .079 / .100 | .083 / .142 | .186 / .275 |
| ed3 | 16.650 / 17.762 | 1.614 / 1.863 | .079 / .093 | .086 / .143 | .191 / .274 |

Cells give median / p95 milliseconds. Game p95 spread was 0.571 ms against a 1.765 ms limit. Editor spread was 0.183 ms against 1.763 ms. Apply the frozen 10% limit to each direct partner. The restored 1618 × 1047 editor with a 1002 × 882 scene recorded 13 draws, 66,272 geometry bytes uploaded per frame and 182,324 bytes of steady and peak ring capacity in every measured interval. These are whole-shell costs. Keep the four-row threshold pending matched content.

| Area | Evidence applicable to this revision | Remaining check and owner |
| --- | --- | --- |
| Editor properties | [P3E](MonaPropertyEditing.md) tested coordinate and FOV writes, sibling preservation, transaction settlement, undo/redo, save, invalidation and user acceptance. The P4 probes do not change the edit session. Immediate startup works. | LevelEditor and DurinEd need matched four-row idle and drag traces including action counts and undo results. Open a camera component and repeat X drag, cancel, change target, save and undo under both hosts. |
| Game interaction | [P3G](MonaGameSurface.md) user acceptance plus simulated input, respawn and in-memory replacement. Pilot-off game startup and exit passed. | Engine and Sandbox need separate physical pad reconnect, held input and mixed DPI evidence. Pause with movement held, switch devices, then resume on each scale. |
| Presentation | P3G verified a single presentation owner. MonaViewportTests and SandboxGameplayTests passed with P4 instrumentation. | Engine and Mona need forced stale extent, failed load, minimized restore, paused reload and viewport retirement while commands are queued. Verify one live HUD, old world collection and no stale receipts. |

The following checks extend this initial parity table. Remaining gaps block expansion.

### Automated lifecycle checks

Win64 Debug DurinEditor, base `8855eaff4` plus this test change. `WorldTests` and `SandboxGameplayTests` passed in the four-target run. The final `MonaViewportTests` and `ViewportTests` rerun passed after extending window shutdown coverage. CTest logs under `Build/.agent-state/logs/` have prefixes `20261222-220231` and `20261222-220757`. No runtime code changed.

- World travel preserves pause on rejected map configuration, reloads unpaused and collects the old world. Injected scene creation failure after retirement clears the world, scene and contexts. A subsequent load succeeds.
- Sandbox rejects stale host input, replaces the HUD after collection, ignores repeated toggle presses and releases owned pause on detach. These checks use an in-memory world switch.
- Mona drops packets across resize and minimize, presents one submission after restore, drains submitted work on shutdown and discards unsubmitted work. A delayed receipt and scene failure cannot affect a recreated window viewport with the same generation. These tests use a test RHI and queued render commands.
- Retained Details restores X and preserves history on Escape and focus/capture cancellation. Repeat save, read-only selection, undo and refresh across both live views. Engine and Sandbox still need an integrated cooked HUD run through travel and shutdown with presentation and physical input checks.

### Four-row CPU diagnostic

Run `ViewportTests` with filter `FDetailsPanelTargetingTests.CompareCameraRowBuilds` and `DURIN_MONA_ROWS` set to a fresh absolute CSV under `Build/MonaP4/`. Unset it afterward. Reproduce the final report with `python Tools/MonaReview/review.py rows Build/MonaP4/Rows4.csv`. CTest log prefix `20261222-220815`. All seven offline tests passed. Discard Rows1 through Rows3 from acceptance. The first omitted application font warmup and used scripted writes. Later iterations added simulated control input and separate root timing.

The same selected PreviewCamera, X/Y/Z and FOV bindings, Segoe UI 16, 380 × 38 rows and 380 × 240 surface were used for both hosts. Each pair runs immediate then retained, reversing pair 2. Discard 180 of 780 samples per run. Simulated drag reverses every 60 four-pixel moves, writes once per move, ends at X = 6 and creates one transaction undone to zero. The analyzer checks all 9,360 samples for order, geometry and X trajectory. Timing includes control work and reflected previews. ImGui frame setup, transaction boundaries, the surrounding panels, presentation and GPU work are excluded. This isolates controls with a common edit session. It does not establish production panel parity, input latency, cache memory or frame pacing.

Nearest-rank median / p95 in microseconds. Delta is retained minus immediate. Root update includes measurement, layout and paint and is nested in the retained total.

| Workload | Immediate | Retained | Delta | Retained root update |
| --- | ---: | ---: | ---: | ---: |
| Idle 1 | 28.5 / 30.0 | <0.1 / 0.1 | −28.5 / −29.9 | <0.1 / 0.1 |
| Idle 2 | 28.6 / 30.0 | <0.1 / 0.1 | −28.6 / −29.9 | <0.1 / 0.1 |
| Idle 3 | 26.3 / 29.0 | <0.1 / 0.1 | −26.3 / −28.9 | <0.1 / 0.1 |
| Drag 1 | 229.3 / 285.3 | 515.4 / 657.9 | +286.1 / +372.6 | 230.8 / 296.3 |
| Drag 2 | 226.6 / 311.8 | 531.4 / 857.1 | +304.8 / +545.3 | 239.8 / 405.1 |
| Drag 3 | 223.7 / 324.4 | 517.9 / 697.9 | +294.2 / +373.5 | 231.7 / 318.4 |

Idle retained medians hit timer resolution. Reference median spreads were 2.3 and 5.6 µs, leaving the 50 µs minimum in force. Neither workload clears it. During drag the common preview call also varied by host, with immediate medians of 191.0–195.7 µs and retained medians of 245.6–250.1 µs. Profile changing label measurement separately from layout and paint before selecting an optimization.

### Stationary game comparison

Each pair used 1280 × 720, the startup camera and zero input. Log prefixes in execution order were 201944, 202000, 202016, 202034, 202051, 202107. Each HUD run logged main viewport overlay presentation. Analyzer checks matched target, generation, size and frame for all 1,800 measured overlay rows.

| Order | Direct interval | HUD interval | Delta median / p95 | HUD prepare | Geometry copy | Render recording | Prepare + record |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| direct1 → hud1 | 16.677 / 17.401 | 16.692 / 17.203 | +.014 / −.198 | .073 / .081 | .077 / .120 | .129 / .207 | .203 / .284 |
| hud2 → direct2 | 16.656 / 17.677 | 16.685 / 17.237 | +.029 / −.439 | .074 / .079 | .078 / .116 | .130 / .205 | .204 / .288 |
| direct3 → hud3 | 16.668 / 17.984 | 16.666 / 17.278 | −.002 / −.706 | .075 / .089 | .080 / .124 | .134 / .210 | .210 / .295 |

Times are median / p95 milliseconds, with HUD minus direct deltas calculated before rounding. Preparation plus recording uses per-frame sums. Copy is nested in recording. The paired direct p95 range spans .583 ms. All pairs clear the frame regression limit. Sync medians of 15.84–15.95 ms dominate frame pacing. The lower HUD p95 does not demonstrate a speedup.

Every measured HUD frame reused its snapshot, uploaded 600 geometry bytes and recorded four draws. Steady and peak tracked payload were 90,720 bytes. Each run clears the .5 ms p95, 32 draw and 4 MiB gates. The first overlay packet in each process took 47.887, 39.133 and 40.844 ms to prepare and uploaded 41,864 bytes. These first uses are outside the measured interval.

### Windows first-use diagnosis

On 2026-12-22, temporary probes on `03f41f61c` timed the first [game packet](../../Engine/Source/Runtime/Engine/Private/Client/GameSurface.cpp) and each [label mask](../../Engine/Source/Runtime/Mona/Private/Widgets/MLabel.cpp) in separate Win64 Debug game processes using the same cooked fixture. This measures application-thread preparation before render submission. Cold means first use in a process. OS caches were not flushed.

The original path (`hudCold2–4`) spent 35.15–46.74 ms in three text runs, leaving 0.26–0.36 ms for all other preparation. Creating the three Direct2D software targets took 18.31–18.98 ms in total. First COM initialization varied from 3.09 to 13.38 ms. Priming one unrelated character (`hudWarm1–3`) took 24.11–33.44 ms outside the timer and still left 24.78–27.64 ms inside. Exclude unfocused `hudCold1`.

The second experiment kept COM alive through all three labels in every variant. It used the same first packet, 65 ticks per launch and three focused processes per variant. Local artifacts are in `Build/MonaP4/Cold/` including `experiment.patch`, CSV phase rows and raw mask bytes. Run order was B1 F1 L1 T1 T2 L2 F2 B2 F3 B3 T3 L3. Each filename starts with `hud`. All variants produced four draws and 41,864 uploaded bytes. Concatenated text pixels matched the control byte for byte when grouped by first scene frame (3 or 4).

| Variant | First packet ms, three runs | Median ms |
| --- | --- | ---: |
| B, separate factories and exact-size targets | 37.36 / 39.04 / 39.30 | 39.04 |
| F, one Direct2D factory and exact-size targets | 24.11 / 23.97 / 24.18 | 24.11 |
| L, separate factories and 512 × 64 targets | 44.31 / 42.02 / 46.23 | 44.31 |
| T, one factory and one 512 × 64 target | 24.59 / 32.33 / 24.34 | 24.59 |

Factory creation itself took about 0.11 ms combined in B. Keeping the factory alive reduced each subsequent `CreateWicBitmapRenderTarget` from roughly 5 ms to 0.024–0.038 ms in F. Test a UI-thread-owned factory first. Preserve DirectWrite layout, per-label immutable masks and exact-size targets. Release resources on that thread before COM teardown. Investigate moving remaining first-use work into loading only with end-to-end startup measurements. The larger shared target has no demonstrated advantage over F in this fixture.

This was a diagnostic experiment. All probe and reuse changes were removed. The restored game and plugins rebuilt and the 180-tick run logged main viewport overlay presentation and clean exit (202834).

### Windows font service follow-up

On 2026-12-22 the first two follow-up steps moved factory ownership and a default-font warmup into [Mona application startup](../Runtime/Application/MonaWidgets.md#common-controls). The application pays this once even when the game HUD is off. This changes first-use behavior. The stationary comparison above predates this change. Glyph caching and shared render targets remain deferred.

The Win64 Debug fixture used base `6fcf9eded` and the change in this commit. `Build/MonaP4/Fonts/` holds raw CSVs. Initial 90-tick batches (`hudBefore1–3`, `hudAfter1–3`) reduced median preparation from 39.61 to 4.69 ms but the Core-start-to-receipt median rose from 1390 to 1785 ms. Repeat with interleaved launches to check drift.

The same diagnostic binary alternated per-label MTA factories and the new UI-thread service in AB, BA, AB, BA, AB order, 90 ticks per fresh process. Files are `hudScoped1–5` and `hudService1–5`. All runs stayed focused, recorded four draws, uploaded 41,864 bytes on the first packet and exited cleanly. The startup endpoint is the game thread observing a successful overlay presentation, not display scanout.

| Pair | Scoped first prepare | Service first prepare | Service startup | Scoped receipt | Service receipt |
| --- | ---: | ---: | ---: | ---: | ---: |
| 1 | 41.72 | 2.84 | 38.74 | 1696 | 1416 |
| 2 | 41.61 | 4.46 | 40.88 | 1437 | 1392 |
| 3 | 41.05 | 3.29 | 34.90 | 1379 | 1399 |
| 4 | 47.68 | 3.00 | 36.74 | 1475 | 1392 |
| 5 | 40.30 | 2.79 | 36.45 | 1383 | 1375 |

All values are milliseconds. Median first packet preparation fell from 41.61 to 3.00 ms. Service startup took 36.74 ms at the median. These runs show a much smaller cost at first use. End-to-end startup varies too much to establish an improvement.

The temporary comparison switch was removed. Editor preset MonaViewportTests, ViewportTests and SandboxGameplayTests passed including repeated application startup, COM restoration and mixed-script mask comparison. The cooked game and plugin targets rebuilt. The final 800-tick `hudFinal` run prepared its first packet in 3.38 ms and reused all 600 steady snapshots. Its combined p95 of .801 ms exceeded the .5 ms limit with interval p95 of 89.01 ms. `editorFinal` exited cleanly but failed focus validation. A repeat pair (`directCheck`, `hudCheck`) recorded 17.575 and 22.772 ms frame p95. HUD CPU p95 was .478 ms with 100% paint reuse. This repeat also recorded 99.84 ms of font startup, 41.04 ms of first preparation and a 5058 ms receipt time. The cold gain varied with run conditions. The frame regression gate failed. Keep the pilot opt-in and repeat matched runs under stable conditions before any wider rollout.

### Adoption decision pending manual coverage

- **Editor** — Hold expansion. Keep immediate Details as the default. The controlled comparison fails the minimum useful saving for both workloads. Require a new comparison on the same camera rows and live-host parity before reconsidering.
- **Game** — Keep the single-player HUD opt-in. Stationary cost passes. Moving labels, paused menu, latency, device changes and forced lifecycle cases remain open. Collect matching direct and HUD movement intervals and a separate paused reference. Record manual action counts and start indices. Disable the pilot on capture leakage, stale output or budget failure.
- **Conditional work** — Defer fine-grained invalidation and GPU reuse until changing-content profiles justify memory and retirement costs. Defer shell migration until editor parity, virtualization, IME, docking and multi-window checks pass. Defer authored game UI until lifecycle coverage and a concrete screen exist. No default or deployment contract changed.

## Goal

Publish independent decisions for the next editor property workload and the standalone game layer. Keep the existing defaults throughout the review. Defer shell migration, new authoring tools, finer invalidation, GPU caching and ImGui removal. A documented hold is a valid outcome.

## Frozen protocol

Use Win64 Debug DurinEditor and DurinGame, GTX 1060 6 GB, driver 32.0.15.8266, Vulkan, FIFO, scale 1, Sandbox GrayboxStage15 and the P3G cook. Leave the startup camera untouched. Target 1280 × 720 game and the restored editor geometry, recording actual sizes per run. Reject mismatches within pairs. Discard 180 frames, retain 600, and alternate AB, BA, AB. Keep first-use data outside steady-state summaries.

Isolate editor row work before comparing builds. Report whole-window and extra presentation costs separately. Require a median CPU saving above the largest of 10% of baseline, 0.05 ms and twice the range of reference medians. Hold if the four rows cannot be matched. For game require p95 overlay preparation plus render recording below 0.5 ms, at most 32 draws and 4 MiB of tracked UI payload per surface. These are review limits for this fixture.

For both pilots cap p95 frame regression at the larger of 0.2 ms and 10% of baseline p95. If reference p95 spread exceeds that margin, flag unstable results and repeat before approval. Require no additional frame of input latency, no unbounded memory growth and parity. Missing critical evidence means hold. Do not tune thresholds after seeing candidates.

## Implementation Stages

### Stage 0: Define comparable workloads and decision rules

Requires both pilots. Freeze the following comparison matrix before collecting candidate results.

| Workload | Reference and candidate | Controls |
| --- | --- | --- |
| Idle editor | Immediate and retained versions of the same four rows | Same component, selected fields, values, labels, font size, visible area and static scene |
| Continuous editor drag | Same rows and property write path | Same axis, starting value, gesture duration, update count, final value and undo result |
| Live game | Direct scene, visible stationary HUD, changing HUD, paused menu | Pair each HUD run with the same scene motion and input without the HUD. Compare paused states separately. |

- [x] Pin revision, presets, hardware, driver, RHI, cook, map, camera, scale, logical and pixel sizes, pacing, warmup and run order. Use Windows Debug for continuity. Limit conclusions to measured configurations.
- [x] Choose a matched editor host or isolate row costs and report additional window overhead separately. Treat unmatched docked and companion totals as exploratory. The game comparison measures incremental overhead. It cannot establish superiority over an equivalent immediate HUD.
- [x] Select the primary UI metric per workload, acceptable latency, memory and frame-time limits, and a minimum useful improvement. Specify how baseline variability sets numerical thresholds. Exit with a written protocol and explicit rejection criteria.

### Stage 1: Attribute costs and freeze the baseline

Requires Stage 0.

- [x] Trace frame entry in [EngineFrame](../../Engine/Source/Runtime/Launch/Private/EngineFrame.cpp), [widget publication](../Runtime/Application/MonaWidgets.md), packet preparation, backend submission and [presentation](../Runtime/Rendering/Pipeline/ViewportRendering.md#game-window-path). Instrument both paths behind an opt-in switch. Count game overlay preparation within scene submission exactly once.
- [x] Correlate frame, surface and generation across threads. Collect UI build, layout and paint reuse, submission, render-thread copy time, uploaded bytes, draw calls, cache memory, frame intervals and input-to-present latency where observable. Separate scene work and present waits. Report GPU UI time only with attributable timestamps. Mark missing counters unavailable.
- [x] Check probe overhead with instrumentation off and on. Collect repeated reference runs. Freeze numeric budgets and rejection thresholds from Stage 0 before inspecting candidate samples. Exit with retrievable raw reference data and a repeatable summary calculation.

### Stage 2: Verify behavior and fallback

Requires Stage 1. Reuse applicable evidence under the [testing workflow](../Agents/Testing.md#choose-execution). Record the tested revision and distinguish automated, simulated and user observations.

- [ ] Verify [property editing](../Editor/Architecture/LevelEditing/LevelEditorDetails.md#retained-component-pilot) under preview, commit, no-op, Escape, focus loss, read-only targets, selection replacement and save. Check one undo record per changed gesture, redo and refresh in both views. Confirm the original panel still works with the pilot closed.
- [ ] Verify [game controls](../Runtime/Gameplay/SandboxGameplay.md#standalone-mona-pilot), held movement across pause, mixed devices, physical pad disconnect and reconnect, mouse capture and pointer alignment at 100%, 125% and 150%. Leave interactive checks to the user. Record gaps explicitly.
- [x] Exercise queued resize, minimize and restore, rejected map configuration, failed scene creation, paused reload, collection, viewport replacement and shutdown in automated fixtures.
- [ ] Verify the combined cooked game path through those transitions with one active HUD, one activation per input and a single presentation owner. Retain pilot-off startup coverage.
- [x] Exit with a parity table. A failed or unverified required behavior blocks expansion for its workload. Identify the owner and reproduction steps for each gap.

### Stage 3: Run paired measurements

Requires the frozen baseline and Stage 2 parity table.

- [x] Alternate run order across at least three paired repetitions. Start with 180 warmup frames and 600 measured frames per run. Use the same input trace or record actual action counts and reject mismatched runs. Preserve stalls and document exclusions. Separate cold creation from steady state.
- [x] Compare isolated camera rows during idle and simulated X drag with matched previews and undo. Publish raw sample location, paired CPU distributions and threshold decision.
- [ ] Record raw frame samples and run metadata under ignored `Build/` or in retrievable CI artifacts. Publish paths, per-run median and nearest-rank p95, paired deltas, variability, peak and steady cache memory, and budget results. Check idle reuse against dirty updates and identify whether text, uploads, submission or waits dominate.
- [x] Exit with comparable results or a documented evidence gap for each row. Reject claims below the noise floor. Rerun affected pairs if relevant inputs change.

- [x] Follow up the measured first-use spike with UI-thread factory reuse and startup warmup. Compare cold packet preparation separately from startup-to-receipt time and record remaining regressions.

### Stage 4: Publish the adoption decision

Requires Stage 3. Follow the [build](../Agents/BuildAndRun.md) and [test](../Agents/Testing.md) workflows for changed instrumentation and affected editor and cooked game consumers. Confirm that disabling probes restores normal behavior.

- [x] Approve a bounded editor expansion only with correctness parity, measurable benefit above the frozen threshold and no budget breach. Otherwise keep immediate Details available and retained editing opt-in. Name the next eligible property workload or the blocker.
- [x] Decide separately whether the game layer meets its incremental cost and correctness budgets. Retain the direct scene fallback. Record the supported scope, remaining regressions and rollback trigger for both pilots.
- [x] Assign or defer each conditional roadmap item with evidence. Require cost attribution before proposing finer caches. Record memory, latency and resource retirement risks. Keep shell migration subject to virtualization, IME, docking and multi-window readiness.
- [ ] Publish results and evidence locations here. Update lasting runtime, editor and module contracts where behavior changed. Close the [roadmap](../Roadmaps/MonaRetainedUI.md) only after every required exit and conditional disposition is recorded.

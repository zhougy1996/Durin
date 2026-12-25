# Mona Adoption Review Plan

Summary: Decide where retained Mona UI can expand by comparing correctness, cost and fallback options for Sandbox HUD and editor property editing.

Last reviewed: 2026-12-23

Status: Archived
Completed: 2026-12-23

## Current Status

### Final disposition

The review concludes with a hold for both workloads. The [first-release retest](#first-release-retest) met the idle and stationary HUD budgets on this host. Keep immediate Details as the default because simulated drag exceeded the allowance and live parity is incomplete. Keep the direct scene as the default because the cooked lifecycle failed and dynamic timing was unstable. Both paths share the window and travel defects. The [stability plan](MonaPilotStability.md) owns recovery, verification and reconsideration. No expansion is approved. The earlier conditional deferrals and rollback triggers remain in effect.

### Cooked transition findings

Win64 Debug at `137609592`, same host and Debug cook as the first-release retest. WorldTests, SandboxGameplayTests, InputActionTests, EditorPropertyTests, MonaCoreBoundaryTests, MonaViewportTests and ViewportTests passed (CTest prefix 20261223-131306). Native fixtures alone missed two failures.

Local evidence under `Build/MonaP4/V1/` includes the temporary game changes and per-run DevTool logs pointing to the host logs. With `Paired.patch`, direct rendering failed during minimize after resizing down and back. The log with prefix 20261223-131831 reports zero drawable extent then an uncaught out-of-date acquire in RHI.TranslateSerial. Crash ID `DurinGame-20261223T051909.033Z-34204`. Exclude the interrupted run, the preliminary `trace` pair and the incomplete `quiet` repeat.

`Live.patch` omitted minimize. Six 2,800-tick runs moved the pawn along X for 800 updates, paused at 801, resumed at 1610, paused again at 1620, resized twice and requested the same cooked map at 1840. HUD runs injected F10 followed by a repeat. Direct runs set pause explicitly. All six matched pause transitions, retained focus and exited cleanly. The HUD runs showed one overlay per frame through step 1840 and one presentation receipt each. All six then reported `AssetLoad::AlreadyExists` for GrayboxStage15 and zero worlds at step 2780. A normal process exit did not establish recovery.

Use the rows below for diagnosis only. Run `Tools/MonaReview/review.py` in direct or hud mode on `livedirectN.csv` and `livehudN.csv` at starts 180 and 985. Each interval includes 600 measured frames after 180 warmup frames. Times are median/p95 in ms.

| Workload and pair | Direct frame | HUD frame | p95 delta | HUD CPU |
| --- | --- | --- | --- | --- |
| Moving 1 | 18.755/38.012 | 18.779/19.903 | −18.109 | 0.808/1.074 |
| Moving 2 | 16.696/17.601 | 18.782/19.795 | +2.193 | 0.805/1.066 |
| Moving 3 | 16.677/17.650 | 16.682/17.466 | −0.185 | 0.499/0.614 |
| Paused 1 | 19.782/39.745 | 21.997/23.076 | −16.669 | 0.913/1.120 |
| Paused 2 | 16.689/17.570 | 16.723/21.847 | +4.277 | 0.633/1.020 |
| Paused 3 | 16.673/17.128 | 16.680/17.183 | +0.055 | 0.545/0.751 |

Reference p95 spreads exceeded 20 ms. Frame sync dominated. Moving HUD preparation exceeded recording with no snapshot reuse, four draws and 539,408 peak tracked bytes. Paused recording exceeded preparation despite full reuse, with eleven draws and 562,782 peak tracked bytes. The fixed trace bypassed physical input. Input-to-present latency, sustained memory behavior, physical controller and DPI checks remain unverified. Window testing stopped at the user's request. The temporary changes were removed.

### Manual acceptance carried forward

The user confirmed the checklist had already been exercised. Reuse the [P3E editor acceptance](MonaPropertyEditing.md#manual-acceptance-and-comparison) and [P3G game acceptance](MonaGameSurface.md#acceptance-and-handoff) for unchanged behavior. No general replay is requested. The earlier reports do not identify individual physical controller or DPI results. Keep those unverified. Separate new timing captures and integrated lifecycle checks from user acceptance. Request a focused retest only for a specific unresolved behavior affected by a change.

### First-release retest

Revision `9e79663b8`, Win64 Debug, GTX 1060 6 GB, driver 582.66, Vulkan. Local evidence is under `Build/MonaP4/V1/`. Use the [first-release criteria](#first-release-criteria). These are same-host comparisons. Exclusive GPU access was unconfirmed, so timings remain diagnostic.

Both runs of `ViewportTests FDetailsPanelTargetingTests.CompareCameraRowBuilds` passed. The rows analyzer validated 9,360 samples per file. In `Rows.csv` the drag reference spread was 0.1031 ms. Repeat after compilation using `Repeat.csv` (CTest prefix 20261223-130418). Each cell below gives median/p95 in microseconds after 180 warmup frames and 600 measured frames per run.

| Workload | Pair 1 immediate → retained | Pair 2 immediate → retained | Pair 3 immediate → retained | Median paired change |
| --- | --- | --- | --- | --- |
| Idle | 63.8/72.9 → 0.1/0.2 | 65.5/109.8 → 0.2/0.2 | 64.1/81.4 → 0.1/0.2 | −64.0 µs |
| Drag | 145.6/217.9 → 213.2/423.5 | 140.5/257.5 → 212.8/347.4 | 139.8/196.6 → 211.1/345.2 | +71.3 µs |

Reference spreads were 1.7 and 5.8 µs against a 50 µs allowance. Drag exceeded it by 21.3 µs. The 120-tick Sandbox editor smoke exited cleanly (130849). It did not exercise the companion.

The P3G cook lacked required runtime shaders. Exclude the failed `direct1.csv` and use the fresh Debug Sandbox cook in `Cook/` for both arms. Do not compare absolute times across cooks. Run the default GrayboxStage15 scene untouched at 1280 × 720 for 800 ticks in AB, BA, AB order. All six captures passed focus and surface validation with 180 warmup and 600 measured frames. All exited cleanly and only the three HUD runs logged overlay presentation.

| CSV pair (gamedirectN, gamehudN) | Direct median/p95 ms | HUD median/p95 ms | Frame p95 delta ms | Overlay CPU median/p95 ms |
| --- | --- | --- | --- | --- |
| 1 | 16.6581/17.6928 | 16.6372/17.9932 | +0.3004 | 0.2972/0.3744 |
| 2 | 16.6943/17.4294 | 16.6450/17.8388 | +0.4094 | 0.2962/0.3698 |
| 3 | 16.6781/17.2158 | 16.6977/17.2863 | +0.0705 | 0.2901/0.3528 |

Reference p95 spread was 0.477 ms. All deltas stayed below 10%. Each HUD reused all steady snapshots with four draws, 7,200 uploaded bytes and 538,688 tracked resident bytes per measured frame (steady and peak). Recording p95 exceeded preparation p95 in every pair. Frame sync dominated elapsed time. Moving text, paused menus and prolonged memory use still need separate evidence.

### Original comparison summary

The foreground baseline, stationary game comparison, automated lifecycle checks and four-row CPU diagnostic are complete. Keep both pilots opt-in. Reusing digit coverage and publishing coordinate drafts directly reduced simulated drag costs. In the four-row fixture retained drag still costs more and idle savings fall below the frozen minimum. Stage 2 still needs interactive and integrated game coverage. Stage 3 now includes paired 50, 100 and 200-row live editor probes. Idle and scrolling clear the row CPU floor. Incremental refresh clears the row CPU floor for local updates. Mona beats full ImGui submission on live drag. Visible-range arrangement clears the scrolling floor against virtualized ImGui. Fixed-height widget recycling bounds live rows through 10,000 properties. The historical timings use specialized text caches that the [glyph atlas](#glyph-atlas-feasibility) has since replaced. First visits remain expensive, and neither scrolling nor drag clears the variability gate against clipped ImGui in the latest captures. Manual foreground gestures remain open. The final steady-state frame regression gate requires a stable rerun.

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

### Dynamic text follow-up

Win64 Debug, base `0ea7d4e30` and the same four-row trace. Raw captures and temporary instrumentation patches are under `Build/MonaP4/`. The earlier cold-start trial found little benefit from sharing a target. This steady-state drag repeatedly rasterizes a changed label. Reuse one UI-thread WIC bitmap, Direct2D target and brush for masks up to 256 × 64 (64 KiB bitmap payload plus backend resources). Larger runs use temporary targets. No text history or GPU cache was added.

The same instrumented binary recorded `RowsNoReuse.csv` and `RowsReuse.csv` with `Comparison.patch` applied to the base and `DURIN_TEST_NO_REUSE` set to 1 then unset. Values are pooled nearest-rank median / p95 µs for 1,800 steady retained drag updates per condition. Measurement includes font work. Root update includes measurement, arrangement and paint. The preview runs inside input dispatch and is excluded from the dispatch row.

| Phase | Fresh target | Reused target |
| --- | ---: | ---: |
| Property preview | 250.5 / 369.7 | 240.6 / 362.3 |
| Other input dispatch | 12.0 / 15.5 | 10.9 / 16.2 |
| Refresh four bindings | 24.0 / 27.6 | 24.1 / 33.8 |
| Text format and layout creation | 7.9 / 9.8 | 7.2 / 10.8 |
| Text metrics and bounds | 20.0 / 25.1 | 19.0 / 26.9 |
| Target and brush preparation | 15.0 / 19.3 | 0.2 / 0.3 |
| Direct2D clear, draw and EndDraw | 170.9 / 297.3 | 72.0 / 140.8 |
| Pixel allocation and copy | 2.8 / 4.1 | 2.5 / 4.3 |
| Straight alpha conversion | 1.0 / 1.2 | 1.1 / 1.5 |
| Widget measurement | 231.2 / 380.4 | 108.0 / 190.7 |
| Arrangement | 2.1 / 2.5 | 1.9 / 2.6 |
| Paint snapshot | 11.2 / 13.6 | 10.1 / 15.5 |
| Root update | 245.3 / 397.0 | 120.7 / 212.6 |

To control for CPU variability, `Cycles.patch` on the base alternated fresh and reused targets in ABBA or BAAB blocks within each drag. `RowsCyclesA.csv` and `RowsCyclesB.csv` invert the assignment with `DURIN_INVERT` unset then set to 1. Each condition covers every measured frame index once per pair across both files. Compare the sums of the two samples per condition in each four-frame block. Root thread cycles from QueryThreadCycleTime fell in 900 of 900 blocks, with pooled medians of 783,064 and 402,299. Total cycles fell in 898 blocks. Root wall time fell from 235.6 to 119.3 µs and total time from 520.4 to 405.4 µs. Preview medians stayed at 245.9 and 246.6 µs. The target change explains the root improvement. The preview gap between hosts remains unattributed.

Without temporary instrumentation, `RowsTextBase.csv`, `RowsTextFinal.csv` and `RowsTextConfirm.csv` use the standard rows analyzer. Retained drag median / p95 µs were 524.7 / 729.4 before, 389.8 / 479.2 after and 404.0 / 562.6 on repeat. Immediate results were 227.8 / 284.6, 233.0 / 341.7 and 233.9 / 343.2 respectively. Retained root medians were 235.7, 116.7 and 122.4. The final three retained pair medians were 386.9, 390.1 and 392.4 µs. Immediate p95 varied from 313.1 to 516.3 µs across those pairs. An exploratory `RowsScratch.csv` run also had an elevated immediate median of 460.2 µs. Keep tail estimates diagnostic. No foreground adoption gate is cleared.

After removing probes, MonaViewportTests, ViewportTests and SandboxGameplayTests passed (CTest prefix `20261222-225303`). Standalone and reused masks match pixel for pixel through changing digits, mixed scripts, oversized text and shutdown. Win64-Debug-DurinGame built SandboxGameReceipt, SandboxPluginBuild and EnginePluginBuild with the same runtime sources (build prefix `20261222-224948`). No cooked game or full editor timing was collected here.

### Digit coverage and coordinate previews

Win64 Debug on base `800d3cc24` plus this change. The user reported a concurrent game. Treat all timings as diagnostic. Keep the original paired four-row fixture and add a monotonic drag from 0.1 to 78.0 with 780 distinct values, including 180 warmup samples. Both paths use the same component binding. Raw files below are under `Build/MonaP4/`.

The first prototype cut digits at rounded advances. The 650-mask test found antialiasing differences near 4. Reject all `RowsDigit*` prototype results. The final [Windows text provider](../../../Runtime/Application/MonaWidgets.md#common-controls) cuts through digit centers and keys shared edges by both digits. It preserves the existing layout and immutable mask interface. Across both orderings the cache supplied all 1,800 eligible steady updates on the original trace and 1,440 of 1,800 on the monotonic trace. The latter cannot benefit from repeated whole numbers.

For attribution, apply `StripProbe.patch` to the base and run the existing camera filter. `RowsStripAB.csv` and `RowsStripBA.csv` use forward and inverted assignments (`DURIN_INVERT` unset or 1). `RowsStripLinear.csv` and `RowsStripLinearB.csv` repeat with `DURIN_LINEAR=1`. Each eight-frame block visits all combinations of reuse and direct draft publication twice in mirrored order. Rotate assignments between blocks. Use `compare_digits.py` with the four filename stems excluding Rows, and `strip_pool.py` for pooled medians. Each trace covers 450 blocks across two orders. QueryThreadCycleTime measures the calling thread only.

| Median thread cycles, disabled → enabled | Reversing | Monotonic |
| --- | ---: | ---: |
| Retained root, digit reuse | 458,012 → 166,799 | 437,845 → 168,849 |
| Retained preview, direct draft | 863,728 → 690,778 | 865,096 → 688,044 |
| Immediate preview, direct draft | 770,075 → 576,958 | 735,554 → 558,501 |
| Retained total, both changes together | 1,409,927 → 1,025,399 | 1,391,810 → 1,039,073 |

Root cycles fell in all 900 blocks. Retained preview cycles fell in 764 of 900 blocks and immediate preview cycles in 771. Coordinate publication previously captured a snapshot from a fresh detached draft and then reconstructed a second draft. Passing the original draft through the session keeps handle validation, normalization, notifications and undo ownership. This common cost affected both hosts.

The previous frame also affects the timed write. With `Preview.patch` on the base, adding a changing Mona label after selected immediate frames increased next-frame preview cycles in 392 of 450 adjacent blocks (`RowsPreview.csv`, `DURIN_EXTRA=1`). The control without the extra label recorded 198 of 450 (`RowsPreviewBase.csv`). In the final reversing experiment, with direct drafts enabled, preview medians after fresh rasterization versus reuse were 722,224 versus 586,528 cycles. The corresponding monotonic figures were 715,046 versus 607,720. Attribute part of the host gap to preceding text work. These observations cannot identify a particular processor cache or scheduler mechanism.

After removing switches, `RowsStripFinal.csv` and `RowsStripRepeat.csv` gave pooled drag median / p95 µs of 235.0 / 566.8 and 233.2 / 574.5 for retained, 197.6 / 496.5 and 201.1 / 529.3 for immediate. Retained preview medians were 168.5 and 166.7 versus 161.1 and 163.6. Retained root medians were 33.2 and 33.0. Keep the hold pending quiet foreground comparisons.

EditorObjectTests, EditorPropertyTests, MonaViewportTests, ViewportTests and SandboxGameplayTests passed including repeated proposals, transaction history and 650 pixel comparisons (CTest prefix `20261222-231612`). Win64-Debug-DurinGame built SandboxGameReceipt, SandboxPluginBuild and EnginePluginBuild (`20261222-231646`). No full editor or game frame timing was collected.

### Live editor property scaling

Win64 Debug Sandbox DurinEditor on base `02b492f3c` with a temporary LevelEditor probe. Local artifacts under `Build/MonaP4/` include `Scale.patch`, `ScaleLive.csv`, `ScaleLiveFrames.csv`, `scale.py` and `ScaleReport.txt`. Apply the patch locally and rebuild LevelEditor. Set `DURIN_MONA_SCALE` and `DURIN_MONA_REVIEW` to fresh absolute filenames with a common stem and suffixes `.csv` and `Frames.csv` respectively. Run `DevTool run --project Sandbox/Sandbox.dproject -- --exit-after-ticks=11860` via the host launcher. Analyze with `python Build/MonaP4/scale.py Build/MonaP4/ScaleLive.csv`. Short validation run ScaleSmoke4 and earlier startup failures are excluded. The full run log prefix is `20261222-233059`.

The live editor drew three ImGui windows and one native Mona companion with three columns alongside the scene. Each pair displayed ten 380 × 38 rows of the same reflected camera X coordinates on transient components. Both panels use dedicated fixtures. ImGui reads all bindings and submits every DragScalar with normal item clipping and no list virtualization. Mona uses MScrollBox and MNumericDrag. Measure through immediate row emission or retained root update. Exclude window setup, snapshot composition, render submission, presentation and input routing. This isolates row scaling and cannot predict separate host FPS or latency.

- Idle holds the snapshot. Scroll advances one row per frame and reverses at either end. Drag replays one 0.1-unit preview per frame on the first row through the real edit session and cancels at the end. Count that single shared write in both totals. No pointer events or undo commits.
- Local changes only the fifth coordinate externally each frame. Exclude the setter. Both drag and local follow the full binding scan in `FMonaDetails::Refresh`. Targeted repeats local with a known dirty row and no dirty lookup overhead. It is a best-case experiment.
- Rotate size order each frame and workload order each pass. Reverse ABBA within-frame execution order on the second pass. Each cell has three passes of 180 warmup and 600 measured frames. Keep stalls. Check paired deltas against thread cycles, order subsets and the fastest 75% by combined pair time. Thread cycles are diagnostic and still sensitive to frequency and contention.

All 11,700 frames had focus and stable surface identities, with a 3042 × 1866 scene, 3840 × 2064 shell and 1140 × 380 companion. All 35,100 pairs matched visible counts, scroll offset and updated value checks. The table gives pooled nearest-rank median / p95 in µs for each host and the within-frame Mona minus ImGui difference. The next column shows each pass's median of 150 four-frame mean differences to balance order. The last column uses the frozen saving formula with the median of three ImGui pass medians as reference. See ScaleReport for individual pass distributions before adding preview, order effects and variability. The shared drag preview alone took 778.2 / 1458.1 µs.

| Workload | Rows | Mona | ImGui | Paired Δ | Balanced Δ by pass | Saving floor |
|---|---:|---:|---:|---:|---:|---:|
| idle | 50 | 1.7 / 5.9 | 776.2 / 1410.2 | -773.1 / -595.9 | -817.7 / -901.0 / -805.7 | 224.2 |
| idle | 100 | 1.4 / 5.7 | 1706.1 / 2744.5 | -1707.2 / -1167.9 | -1658.0 / -1765.1 / -1650.5 | 190.8 |
| idle | 200 | 2.1 / 6.0 | 2888.8 / 4717.2 | -2885.5 / -2302.3 | -2887.3 / -3150.3 / -2854.2 | 714.4 |
| scroll | 50 | 63.2 / 134.1 | 790.2 / 1366.6 | -705.1 / -555.9 | -788.0 / -757.3 / -725.5 | 246.8 |
| scroll | 100 | 83.3 / 161.9 | 1559.4 / 2635.3 | -1468.9 / -1114.9 | -1552.9 / -1559.8 / -1452.0 | 241.8 |
| scroll | 200 | 126.6 / 243.5 | 2808.1 / 4457.4 | -2658.6 / -2196.4 | -2862.7 / -2819.1 / -2606.7 | 718.8 |
| drag | 50 | 1851.6 / 3072.8 | 1667.0 / 2680.8 | 158.3 / 761.5 | 258.5 / 136.6 / 186.1 | 468.8 |
| drag | 100 | 2656.8 / 4305.3 | 2505.6 / 3977.2 | 138.0 / 830.8 | 228.5 / 83.5 / 195.6 | 542.6 |
| drag | 200 | 4616.7 / 7210.8 | 4379.5 / 6673.4 | 286.1 / 1759.8 | 347.2 / 107.8 / 422.3 | 679.2 |
| local | 50 | 1095.3 / 1671.6 | 875.6 / 1359.0 | 201.0 / 614.4 | 245.8 / 171.4 / 204.3 | 112.4 |
| local | 100 | 1892.7 / 2937.2 | 1695.4 / 2635.9 | 195.6 / 743.2 | 247.2 / 161.8 / 205.9 | 305.6 |
| local | 200 | 3716.6 / 5528.8 | 3469.7 / 5114.5 | 268.8 / 1371.5 | 335.1 / 239.5 / 212.2 | 515.0 |
| targeted | 50 | 343.1 / 1578.1 | 951.2 / 6333.1 | -534.6 / 285.5 | -562.3 / -587.6 / -609.8 | 773.6 |
| targeted | 100 | 352.5 / 1865.4 | 1862.7 / 11436.9 | -1417.5 / -653.1 | -1303.7 / -1604.1 / -1627.4 | 1309.4 |
| targeted | 200 | 422.2 / 2442.0 | 3534.7 / 18233.9 | -2943.9 / -2075.3 | -2520.6 / -3793.1 / -3536.6 | 3376.0 |

Idle and scroll clear the row CPU floor at every size. Mona won every measured pair by elapsed time and thread cycles. Idle reused every snapshot. Scrolling still visits all children for arrangement. ImGui rereads every binding even when clipped, so this result does not extend to a virtualized list.

Drag and local cost more in all balanced passes. Median paired cycle ratios were 1.10 / 1.06 / 1.07 for drag and 1.23 / 1.12 / 1.08 for local. Excluding the slowest quarter by combined elapsed time kept all 15 directions. At 200 rows drag differences ranged from −363 to +808 µs across pass and execution order subsets. No drag difference exceeded the floor. Only 50-row local exceeded it in the slower direction. Shared preview time cancels from paired differences.

The targeted experiment reduced the growth with row count. At 200 rows it won all 1,800 cycle pairs, but frame interval p95 ranged from 18.6 to 139.2 ms across passes. Only the 100-row targeted saving clears the variability floor. Treat this as evidence for testing dirty-row propagation with a full refresh fallback for structural changes, undo and ambiguous notifications. Keep both pilots opt-in.

Companion preparation and render recording across the full trace took 0.193 / 0.399 and 0.570 / 1.076 ms respectively. Steady idle tracked payload was 814,848 bytes and peak was 826,640 bytes. Median geometry and text upload was 7,200 bytes idle and 47,592 during drag for all three columns together. These costs are outside the row comparison. Both hosts shared a frame, so independent frame regression and manual interaction gates remain open.

### Incremental property refresh

On base `afe2acc55` plus this change, Mona Details queues matching rows once per tick by owner, member and leaf. A complete RelativeLocation write refreshes its displayed axes. History, structural changes and ambiguous paths request a full read. Selection and editability changes still rebuild the form and discard pending work. ViewportTests and EditorPropertyTests passed after removing the temporary probe (CTest log prefix `20261222-235017`). Coverage includes external preview and cancellation, sibling and object isolation, queued changes, undo/redo, selection replacement, removal and close.

Repeat the live fixture above with `Build/MonaP4/Dirty.patch`, 4,840 exit ticks and the two workloads only. Use `python Build/MonaP4/dirty.py Build/MonaP4/DirtyLive.csv` for the detailed per-pass report saved as `DirtyReport.txt`. The probe copies the plain path from a real notification, then times invalidation, owner lookup, binding reads, control updates and root update for each column. Local uses a non-transactional RelativeLocation handle write outside the timed pair. Drag includes one shared X preview in both totals. This is a comparison with the non-virtualized ImGui fixture in the same frame. Changes in host load and the external setter preclude a precise speedup relative to the preceding process.

DirtyLive (log prefix `20261222-234143`) passed focus, geometry, value and visibility checks for all 4,680 frames and 14,040 pairs. Same warmup, order rotation and measurement counts per cell as above. Times are pooled median / p95 µs. Δ is the median paired difference. Cycle ratio is the median of paired Mona / ImGui thread cycles including shared work.

| Workload | Rows | Mona | ImGui | Δ | Cycle ratio | Saving floor |
|---|---:|---:|---:|---:|---:|---:|
| Drag | 50 | 1803.8 / 2939.5 | 2186.7 / 3426.2 | −403.5 | 0.81 | 1022.4 |
| Drag | 100 | 1781.4 / 2874.7 | 3014.9 / 4989.7 | −1187.9 | 0.59 | 1282.8 |
| Drag | 200 | 1931.0 / 3056.8 | 4719.2 / 8057.4 | −2753.3 | 0.41 | 2077.2 |
| Local | 50 | 577.2 / 1025.7 | 935.9 / 1629.0 | −406.4 | 0.58 | 265.0 |
| Local | 100 | 559.7 / 1017.5 | 1763.0 / 3047.9 | −1194.4 | 0.31 | 459.0 |
| Local | 200 | 706.9 / 1183.9 | 3489.8 / 5933.4 | −2760.7 | 0.20 | 1148.0 |

All passes and both execution orders favored incremental refresh at the median. Removing the slowest quarter by combined elapsed time kept every direction. Only 200-row drag and all three local cases cleared the variability floor. Shared preview alone took 1214.3 / 2058.9 µs. Native tracked payload stayed at 814,848 bytes through measurement. Keep the foreground gate open for independent frame timing and manual input.

Reject DirtyRepeat (log prefix `20261222-234440`) from the comparison. It lost focus for 2,189 of 4,680 frames and had large stalls. Preserve its CSVs and `DirtyRepeatReport.txt` for diagnosis only.

### Coordinate preview publication

Win64 Debug Sandbox editor on base `63bbe12ea` plus this change. UE 5.8 reference checked locally in `PropertyEditor/Private/PropertyHandleImpl.cpp` around lines 545–570. It distinguishes ongoing interactive changes from transaction start. Durin already groups input in `FPropertyEditSession::BeginInput`. The costly work here was repeated conversion of a three-double reflected root to archive payloads, including restoring two detached values for each snapshot comparison.

Keep a fresh, independent FVector3 draft copied from the current member for every coordinate proposal. Compare the normalized draft with live storage using reflected identity and assign the exact typed value after admission, transaction and lifetime checks. Keep property hooks, no-op suppression, axis notifications and snapshot-based cancellation. Other edits including FOV still use generic publication. EditorObjectTests, EditorPropertyTests and ViewportTests passed, including fresh sibling reads, non-finite input rejection, cancellation, 64 previews in one history entry, undo/redo and reentrant settlement.

Local files under `Build/MonaP4/` use the incremental fixture with `PreviewLive.patch`, drag only and 2,500 exit ticks. PreviewStage isolated the old path first. For PreviewAB also apply `PreviewBackup/AB.patch` and copy its sibling `PreviewTiming.h` beside ComponentNumberEdit.cpp. Alternate old and typed previews ABBA within one gesture and reverse order in pass two. Both paths read the latest coordinates. Check `python Build/MonaP4/ab.py PreviewAB` and `PreviewAB.txt`. All 2,340 frames had focus. Exclude 180 warmup frames per pass and retain 900 samples per implementation. Phase times are median / nearest-rank p95 µs, excluding CSV serialization. Individual percentiles do not sum.

| Phase | Snapshot | Typed |
|---|---:|---:|
| Read and guards | 86.7 / 169.8 | 72.5 / 155.4 |
| Detached draft | 288.3 / 547.7 | 34.3 / 70.8 |
| Session input | 19.3 / 42.8 | 17.8 / 36.3 |
| Resolve and admit | 67.4 / 158.4 | 63.1 / 139.8 |
| Live snapshot boundary | 39.0 / 114.1 | 3.1 / 6.2 |
| Leaf resolution and proposal hook | 41.8 / 86.6 | 46.0 / 85.1 |
| Normalized snapshot boundary | 33.6 / 86.8 | 1.3 / 4.5 |
| Authority | 0.9 / 2.6 | 0.9 / 2.5 |
| Compare, Modify and transaction checks | 181.7 / 329.5 | 165.6 / 301.8 |
| Publish | 33.8 / 105.0 | 0.2 / 1.1 |
| Readback comparison and return | 117.4 / 288.8 | 4.6 / 9.8 |
| Notification | 99.8 / 196.1 | 96.2 / 172.6 |
| Exit | 20.9 / 49.0 | 15.6 / 32.5 |
| Total | 1100.5 / 2205.8 | 548.6 / 986.1 |

Typed publication won 440 of 450 balanced four-frame blocks by time and all 450 by thread cycles. Per-pass median block time ratios were 0.538, 0.447 and 0.468. Outer thread cycle counts include the phase logger. Inner elapsed measurements end before logging. Treat sub-microsecond phase measurements as timer resolution. The typed path skips both snapshot captures and post-write verification.

PreviewLive removed all write instrumentation. Run `python Build/MonaP4/preview.py Build/MonaP4/PreviewLive.csv` for `PreviewLive.txt`. Logs use prefixes `20261223-000219` (AB), `20261223-000359` (live) and `20261223-000532` (final tests after probe removal). All 2,340 live frames had focus and unchanged geometry. All 7,020 pairs passed value and visibility checks. Use the same three passes, warmup, ABBA host order and median / p95 µs convention. Both totals include the same preview (289.9 / 489.5 µs). Use the interleaved AB trace above to attribute write savings across load changes.

| Rows | Mona | ImGui | Median paired Δ | Cycle ratio | Saving floor |
|---|---:|---:|---:|---:|---:|
| 50 | 501.4 / 812.3 | 918.4 / 1460.3 | −383.2 | 0.57 | 262.0 |
| 100 | 507.9 / 802.4 | 1462.0 / 2369.4 | −925.5 | 0.36 | 317.6 |
| 200 | 555.0 / 878.0 | 2574.3 / 4011.7 | −1986.0 | 0.22 | 666.6 |

All three row counts cleared the saving floor in this run. Every balanced block favored Mona. Dropping the slowest quarter by combined time for sensitivity only preserved all directions. Native tracked payload was 814,848 bytes. Raw frame interval p95 varied from 62.6 to 78.4 ms. Keep frame acceptance open. These measurements compare simulated continuous previews with non-virtualized ImGui in the same scene. They exclude input routing and presentation.

### Comparison, transaction and notification costs

Win64 Debug Sandbox editor on base `ab1f41b90`. UE 5.8's `UnrealEd/Private/EditorTransaction.cpp` (SaveObject, line 701) checks package state and records an object's baseline on first save. Durin likewise retains one baseline. Keep all transaction guards, dirty tracking and subscriber callbacks. An exact live object key contains its generation and needs no second resolution. Logical references still require instance checks after reinstancing.

The largest avoidable cost was the generic reflected comparison. Direct coordinate drafts now compare the bits of all three authored doubles, preserving signed zero and excluding padding. Property change paths store up to two segments inline and grow for deeper paths. Tests cover signed zero, repeated values, member/leaf paths, a four-segment path with a static array index and repeated saves with one unchanged baseline.

Local evidence under `Build/MonaP4/` includes `Breakdown.patch` and DetailBefore for attribution. To reproduce DetailAB from the base, apply `PreviewLive.patch` and `DetailAB.patch`, rebuild LevelEditor and run the same 2,500-tick fixture with fresh CSVs. Run `python Build/MonaP4/detailab.py DetailAB`. All 2,340 frames were focused. Alternate old and optimized writes ABBA, reversing in pass two. Retain 900 samples per path after three warmups. Times below are median / nearest-rank p95 µs. See `DetailAB.txt` for all markers.

| Phase | Before | After |
|---|---:|---:|
| Admission through normalization and authority | 144.9 / 253.1 | 145.7 / 254.7 |
| Coordinate comparison | 61.5 / 117.4 | 0.6 / 1.3 |
| First transaction check | 4.2 / 11.4 | 3.2 / 9.3 |
| Modify through save admission | 2.9 / 5.1 | 3.1 / 5.3 |
| Package lookup | 0.9 / 1.7 | 1.0 / 2.0 |
| Save package | 1.0 / 2.1 | 1.0 / 2.0 |
| Object lookup and return | 11.9 / 24.4 | 10.6 / 20.0 |
| Final transaction and lifetime checks | 3.2 / 8.5 | 3.1 / 8.4 |
| Notification path and event | 6.7 / 12.9 | 2.7 / 4.9 |
| Broadcast including subscribers | 33.2 / 63.9 | 35.2 / 63.8 |
| Transform propagation | 5.7 / 10.4 | 5.1 / 9.5 |
| Complete preview | 305.0 / 497.9 | 235.0 / 379.0 |

Optimized writes won 383 of 450 balanced blocks by time and 360 by thread cycles. Median block time ratios by pass were 0.788, 0.751 and 0.773. Cycle counts include the logger. The transaction difference is small and broadcast shows no reliable improvement. The 70 µs overall saving is below twice the spread of the three baseline block medians. Treat its magnitude as diagnostic.

### Virtualized drag reference

With phase probes removed, compare the retained incremental panel, the full ImGui loop and an additional ImGuiListClipper loop in each frame of the same Sandbox fixture. Include Begin/Step on the clipper with the known 38 px row height inside row timing. All three displayed the same ten rows. The clipper submitted exactly ten including the first row receiving the shared X preview. Each size used all six host orders in every six-frame block. ClipRotate additionally shifted the order each block to vary which size ran first for each permutation. Use 180 warmup and 600 measured frames per pass, three passes per batch. All 4,680 sampled frames had focus and stable geometry. All 14,040 triples passed value and visibility checks. Durations include the shared preview once per implementation and exclude window setup, input routing and presentation.

| Batch | Rows | Mona µs median / p95 | ImGui full | ImGui clipped | Paired Mona − clipped median | Cycle ratio | Clipped floor µs |
|---|---:|---:|---:|---:|---:|---:|---:|
| ClipLive | 50 | 492.4 / 733.3 | 981.5 / 1547.4 | 448.8 / 672.5 | +34.9 | 1.081 | 50.0 |
| ClipLive | 100 | 497.6 / 733.9 | 1692.6 / 2579.4 | 454.5 / 678.6 | +34.4 | 1.081 | 50.0 |
| ClipLive | 200 | 541.8 / 816.4 | 2969.4 / 4519.3 | 455.3 / 681.2 | +81.5 | 1.182 | 50.0 |
| ClipRotate | 50 | 454.0 / 713.2 | 887.6 / 1414.8 | 415.2 / 631.3 | +41.0 | 1.102 | 178.8 |
| ClipRotate | 100 | 459.8 / 728.1 | 1503.3 / 2350.1 | 417.6 / 632.8 | +40.4 | 1.099 | 167.2 |
| ClipRotate | 200 | 512.0 / 779.0 | 2722.2 / 4050.2 | 420.8 / 635.6 | +84.4 | 1.203 | 170.2 |

Mona beat full submission in all 1,800 balanced blocks. Against clipped ImGui it won only 8 of 600 blocks at 200 rows. All six passes favored clipped ImGui by median block time and cycles at each size. The fastest 75% of pairs preserved direction. Differences sometimes reversed in individual order subsets. Only the first 200-row clipped gap exceeded the frozen floor. Frame interval p95 was 17.79 and 32.23 ms respectively. Keep both pilots opt-in. Profile retained layout and paint traversal against this visible-row reference before changing adoption scope.

Under `Build/MonaP4/`, apply either `Clip.patch` or `ClipRotate.patch` to the optimized checkout and rebuild LevelEditor. Use the same 2,500-tick capture protocol. Reproduce the reports with `python Build/MonaP4/clip.py ClipLive` and `python Build/MonaP4/clip.py ClipRotate rotate`. See the corresponding .txt reports for individual passes. Log prefixes are `20261223-002050` (DetailAB), `20261223-002318` (ClipLive) and `20261223-002431` (ClipRotate). EditorObjectTests, EditorPropertyTests and ViewportTests passed after probe removal (CTest prefix `20261223-002544`).

### Visible range, measurement and paint

Win64 Debug Sandbox DurinEditor on base `3f17ee21f` plus this change. UE 5.8 reference checked locally in Slate's `SScrollPanel::OnArrangeChildren` and `SListView::ReGenerateItems`. The scroll panel lays out a stack, while the list starts generation at the visible offset. Mona keeps the widget tree for input ownership, Tab navigation and capture. It measures all rows on initial layout, structural edits, surface changes and changed desired size. It caches cumulative row heights, finds the first intersecting row by binary search and arranges through the bottom clip. Pure scrolling requests arrangement alone. Text changes remeasure leaves and keep the arrangement when dimensions match. Paint already visited clipped entries only. Reserve the prior snapshot's element count to avoid repeated vector growth while preserving immutable snapshots.

Local artifacts are under `Build/MonaP4/`. The earlier LayoutBefore trace established the baseline. Exclude LayoutAfter, interrupted 19 frames short of the first complete sequence. Use LayoutPaired for attribution. Apply `LayoutFixture.patch`, `LayoutAfter.patch` and `LayoutRestore/paired.patch` to the optimized checkout for that experiment. Build LevelEditor and use the same CSV variables with 4,840 exit ticks. Run `python Build/MonaP4/layoutab.py LayoutPaired 3`. Compare two independent roots on the same thread and frame. The reference forces the old full measure, vertical stack arrangement and unreserved paint list. Rotate both roots and clipped ImGui through all six orders. Check the first and last hits, scroll positions, visible counts, box bounds, clips, colors and text mask pixels. All 14,040 triples matched across 4,680 focused frames.

The following cells show reference → optimized median µs over three passes of 180 warmup and 600 measured frames per workload and size. Panel totals include applying the change and exclude the common preview. Measure includes shaping a changed label. The 0.1 µs scroll measurement covers the skip check. Zero arrangement means reuse. Paint includes appending boxes. Snapshot includes allocation, reservation and publishing the shared list while the previous snapshot remains referenced. See `LayoutPaired.txt` for p95, cycles and order sensitivity.

| Workload | Rows | Measure | Arrange | Paint | Snapshot | Panel |
|---|---:|---:|---:|---:|---:|---:|
| Scroll | 50 | 5.2 → 0.1 | 5.1 → 4.6 | 12.2 → 5.1 | 0.6 → 1.3 | 23.7 → 11.5 |
| Scroll | 100 | 8.9 → 0.1 | 9.1 → 4.4 | 12.1 → 5.0 | 0.7 → 1.3 | 31.5 → 11.3 |
| Scroll | 200 | 15.7 → 0.1 | 16.7 → 4.5 | 12.3 → 5.0 | 0.7 → 1.3 | 46.6 → 11.4 |
| Drag | 50 | 29.7 → 25.5 | 5.7 → 0 | 12.4 → 6.1 | 0.8 → 1.5 | 67.6 → 51.5 |
| Drag | 100 | 34.1 → 25.2 | 9.6 → 0 | 12.4 → 5.8 | 0.8 → 1.5 | 75.9 → 50.7 |
| Drag | 200 | 41.9 → 25.8 | 17.3 → 0 | 12.5 → 6.3 | 0.8 → 1.5 | 91.9 → 52.2 |

At 200 rows the optimized panel won all 300 balanced scroll blocks and 295 drag blocks. Paired median cycle ratios were 0.241 and 0.546. The allocation cost rose slightly while paint cost fell. Some 50 and 100-row drag order subsets reversed. The paired savings against the earlier Mona path were below the 50 µs absolute review minimum. Use the separate ImGui comparison for the adoption gate.

### Scroll and drag against clipped ImGui

Use the optimized checkout with only `LayoutVS.patch` and the same 4,840-tick command. Rebuild LevelEditor and run `python Build/MonaP4/layoutvs.py LayoutVS 3`. Remove the full ImGui loop, the reference root and the phase timers. Alternate ABBA per size and reverse in the middle pass. Rotate size order each frame. Scroll one row per frame, reversing at both ends. For drag, replay one coordinate proposal and include its cost in both totals (shared median / p95 125.7 / 206.4 µs). This is a live editor fixture using scripted updates on transient cameras. It excludes pointer routing, native composition, render submission and presentation.

All 14,040 pairs matched geometry, offset, visible row counts, endpoint hits and preview values. ImGuiListClipper submitted exactly ten rows. All 4,680 frames were focused. Raw host frame interval was 6.63 / 8.45 ms. Times below are median / nearest-rank p95 µs. Δ is the median within-frame Mona minus ImGui difference. Cycle ratios include shared work. See `LayoutVS.txt` for per-pass and order results.

| Workload | Rows | Mona | ImGui clipped | Paired Δ | Cycle ratio | Balanced blocks won |
|---|---:|---:|---:|---:|---:|---:|
| Scroll | 50 | 11.2 / 28.8 | 115.5 / 192.6 | −98.9 | 0.110 | 450 / 450 |
| Scroll | 100 | 11.4 / 28.5 | 116.2 / 190.0 | −99.5 | 0.111 | 450 / 450 |
| Scroll | 200 | 11.3 / 28.9 | 115.8 / 190.2 | −99.5 | 0.110 | 450 / 450 |
| Drag | 50 | 203.6 / 333.5 | 236.6 / 363.9 | −41.4 | 0.828 | 437 / 450 |
| Drag | 100 | 201.8 / 329.2 | 236.2 / 363.8 | −41.0 | 0.828 | 430 / 450 |
| Drag | 200 | 203.1 / 329.0 | 238.2 / 367.5 | −41.5 | 0.828 | 440 / 450 |

All pass and order medians favored Mona, including a sensitivity check excluding the slowest quarter by combined time. Scrolling cleared the 50 µs floor at each size. Drag did not. Earlier runs had much higher frame intervals. Use same-frame comparisons to assess this change. Keep both pilots opt-in until manual input and independent frame gates pass.

Log prefixes are `20261223-010813` for LayoutPaired and `20261223-010939` for LayoutVS. After removing all probes, MonaCoreBoundaryTests, MonaViewportTests, ViewportTests, WorldTests and SandboxGameplayTests passed (CTest prefix `20261223-011043`). Coverage includes fractional scroll offsets, mixed heights, collapse, removal, resize, ancestor clipping, keyboard reveal, capture, hit testing, unchanged leaf measurement and immutable snapshots. Win64-Debug-DurinGame rebuilt SandboxGameReceipt, SandboxPluginBuild and EnginePluginBuild (`20261223-011100`).

### Fixed-height row virtualization

MonaCore's opt-in `MListView` keeps the overlapping indices and offers detached widgets to the generator for reuse. This follows the visible-range and item retention approach in UE 5.8 Slate `SListView::ReGenerateItems` and `FWidgetGenerator`. Supply a viewport through the parent, a fixed row height and a generator. Call `RefreshItems(count)` on structural changes, including reorder. For value changes, query `GetVisibleRow(index)` after layout. Read the current model when binding an entering row. Do not retain a widget as a permanent property identity. Focus and capture loss precede rebinding. Tab traverses realized rows only. The heterogeneous four-row pilot still uses its original controls.

The Win64 Debug Sandbox editor fixture shares a prebuilt pool of 10,000 transient camera X bindings. Each column exposes the indicated prefix. Both sides read visible values and show ten 38-unit rows in 380 × 380. The test checks row count, scroll offset, first and last hits, ten total Mona creations per column, clipper submissions, preview events and rollback. Scrolling moves one row per frame in a 60-row sweep near the start, middle and end across passes. Simulated dragging shares one real preview per frame and charges it to both totals. Mona resolves the known changed index directly. These are panel CPU comparisons excluding input routing, host rendering and GPU time.

Initialization covers a fresh root through first snapshot or a fresh ImGui window through first clipped submission in a warm editor. After six warmups, 30 pairs per size alternate order. A separate run measures net UI-thread Debug CRT allocation bytes during the same operation. This excludes shared model construction, existing fonts and host surfaces, non-CRT and GPU allocations. It measures neither process RSS nor peak memory. Process-wide checkpoints were rejected because unrelated frees produced negative deltas.

| Rows | Initial capture Mona / ImGui (ms, median) | Repeat Mona (ms, median / p95) | Repeat ImGui (ms, median / p95) | Mona / ImGui (bytes, median) |
|---|---:|---:|---:|---:|
| 200 | 4.109 / 0.464 | 2.621 / 4.070 | 0.257 / 0.482 | 140255 / 31607 |
| 1000 | 4.317 / 0.504 | 2.810 / 3.451 | 0.233 / 0.507 | 140255 / 31607 |
| 10000 | 4.258 / 0.454 | 2.695 / 3.932 | 0.268 / 0.517 | 140255 / 31607 |

Each capture used three passes per workload with 180 warmup and 600 measured frames per pass, rotating sizes, alternating mode order and reversing ABBA order. All 4680 frames per capture had continuous identifiers, stable extents and foreground host focus. Host frame intervals (median / p95) were 7.34 / 18.47 ms initially and 6.95 / 9.68 ms on repeat. Both captures retain stalls. The table shows initial medians and repeat median / nearest-rank p95 in µs. Paired deltas are median same-frame Mona minus ImGui. Cycle ratios use the same thread and include shared preview costs.

| Workload | Rows | Initial Mona / ImGui | Repeat Mona | Repeat ImGui | Paired Δ initial / repeat | Cycle ratio initial / repeat |
|---|---:|---:|---:|---:|---:|---:|
| Scroll | 200 | 259.5 / 135.0 | 259.0 / 547.0 | 121.9 / 247.3 | +128.7 / +129.6 | 1.988 / 1.963 |
| Scroll | 1000 | 254.7 / 132.9 | 256.6 / 549.1 | 121.6 / 242.4 | +127.0 / +130.1 | 2.013 / 1.972 |
| Scroll | 10000 | 256.9 / 131.7 | 257.3 / 550.3 | 120.6 / 251.9 | +128.8 / +129.0 | 2.017 / 1.954 |
| Drag | 200 | 244.3 / 270.5 | 201.1 / 318.9 | 239.1 / 373.6 | −38.1 / −43.5 | 0.865 / 0.822 |
| Drag | 1000 | 244.5 / 269.7 | 202.7 / 321.7 | 238.2 / 375.4 | −38.3 / −43.2 | 0.872 / 0.818 |
| Drag | 10000 | 246.7 / 269.4 | 201.5 / 312.3 | 239.0 / 374.1 | −37.6 / −45.0 | 0.868 / 0.817 |

Both implementations keep panel work nearly flat across these sizes. Mona spends more on initialization and holds 4.44× the measured heap increment. In contrast to the earlier prebuilt list, entering rows now include binding and text preparation. Compare these directly in a future profile before attributing the scrolling gap. The fastest 75% by combined time still show a 105–112 µs scroll deficit and 41–46 µs drag saving. The initial scroll floor rose to 151–165 µs from ImGui pass variability. On repeat the gap clears 50 µs overall, but the first sweep reversed direction (Mona 94–95 µs vs ImGui 115–116 µs). Drag savings stay below the floor in both captures. CPU load and sweep position remain confounded. Keep this path opt-in.

Local artifacts in `Build/MonaP4/` include `Virtual.patch`, `VirtualHeap.csv.init`, `VirtualLive` and `VirtualRepeat` (suffixes `.csv`, `.csv.init`, `Frames.csv` and `.txt`). Run `python Build/MonaP4/virtual.py VirtualRepeat 3` or substitute `VirtualLive` for validations, per-pass distributions and order sensitivity. Log prefixes are `20261223-012354`, `20261223-012407` and `20261223-012507`.

After removing the temporary fixture, MonaCoreBoundaryTests, MonaViewportTests, ViewportTests, WorldTests and SandboxGameplayTests passed (`20261223-012602`). Editor, Sandbox and plugins built (`20261223-012621`), as did SandboxGameReceipt and both plugin targets for Win64-Debug-DurinGame (`20261223-012628`).

The subsequent lifecycle refactor separates arrangement from row updates. Tests cover rejected rows, zero-sized surfaces, collapsed ancestors, capture cancellation and nested list reattachment. The five test targets above passed (`20261223-020304`), along with editor and game builds (`20261223-020331`, `20261223-020347`). The measurements here predate this refactor.

### Virtual scrolling and caption coverage

Win64 Debug on `6c30f154f` with the fixed-height fixture above. The initial uncached profile attributed 78.4–78.5% of repeated scrolling to text. Host median intervals for separate `RecycleBase` and `RecycleCache` captures were 12.65 and 32.92 ms. Do not subtract those runs. Reject `CaptionPaired` for snapshot comparisons because the two paths released their previous snapshot at different points.

The replacement `CaptionMatched` run measured both paths in the same frame with separate roots and Windows font resources. Both held the old snapshot until after timing. It reversed cache order every four ticks, reversed panel order in ABBA blocks and inverted order across passes. It checked all visible mask dimensions and pixels against the original path outside the timers. Each workload had three passes of 180 warmup and 600 measured frames. Sizes rotated across the three slots. Analyze only the first slot in each frame to avoid reusing the same drag value from another column. That leaves 200 samples per size per pass, 600 total for each workload and size. All frame stalls are retained.

Slate's `FSlateFontCache` looks up shaped glyph coverage before generating atlas entries. Mona reuses the complete immutable coverage of a recent numeric label on exact hits, preserving DirectWrite positioning. It retains the default text format on misses. A changed number still goes through the existing digit-strip path. The [Windows coverage limits](../../../Runtime/Application/MonaWidgets.md#common-controls) bound extra mask payload to 6 MiB per active UI thread. Earlier initialization memory measurements predate this cache.

The matched host interval was 6.95 / 9.66 ms (median / p95). Stage medians in µs below use the same returning rows. Text covers shaping, rasterization or lookup during measurement. Binding includes the reflected read, format and numeric control update. Recycling includes deferred detach and attachment. Layout shows measurement excluding text, then arrangement. Snapshot covers allocation, reserve and publication separately from painting. Individual medians need not sum to the total.

| Rows | Cache | Recycle | Bind | Text | Measure | Arrange | Paint | Snapshot | Total |
|---:|---|---:|---:|---:|---:|---:|---:|---:|---:|
| 200 | Off | 9.3 | 39.0 | 395.6 | 2.5 | 7.6 | 6.9 | 2.7 | 467.6 |
| 200 | On | 10.1 | 44.5 | 4.7 | 1.9 | 5.9 | 5.7 | 1.8 | 78.6 |
| 1000 | Off | 9.3 | 38.6 | 393.8 | 2.3 | 7.3 | 6.5 | 2.7 | 464.6 |
| 1000 | On | 10.2 | 45.9 | 4.9 | 1.8 | 6.1 | 5.7 | 1.9 | 80.1 |
| 10000 | Off | 9.0 | 37.4 | 392.7 | 2.3 | 7.3 | 6.6 | 2.7 | 460.0 |
| 10000 | On | 10.3 | 45.7 | 4.9 | 1.8 | 6.0 | 5.8 | 1.9 | 79.9 |

Paired median scrolling savings were 383.5, 381.5 and 374.5 µs, with thread-cycle ratios 0.184, 0.188 and 0.186. Every pass and order subset saved at least 317 µs. Restricting the check to the fastest 75% by combined time still saved 348–358 µs. Rebinding is now the largest warm stage. During the first 60 ticks per sweep (including jumps and possible shared hits), optimized medians were 452, 431 and 461 µs versus 192, 175 and 189 µs for clipped ImGui. Cache effects reversed by order during this initial sweep and during drag. Do not extrapolate repeated-row savings to unseen labels or changing values.

Without phase timers or a second Mona root, `CaptionLive` and `CaptionRepeat` recorded host intervals of 17.58 / 23.26 and 17.21 / 26.36 ms. Both retained foreground focus and stable geometry throughout 4680 frames. The table reports first-capture medians and repeat median / p95 in µs. Δ is median per-frame Mona minus clipped ImGui. Drag includes the same real preview cost on both sides. This is simulated continuous editing, excluding physical pointer routing and GPU work.

| Workload | Rows | Initial Mona / ImGui | Repeat Mona | Repeat ImGui | Δ initial / repeat | Repeat cycle ratio |
|---|---:|---:|---:|---:|---:|---:|
| Scroll | 200 | 254.6 / 236.0 | 251.2 / 441.3 | 252.4 / 394.8 | −19.6 / −17.3 | 0.928 |
| Scroll | 1000 | 245.2 / 240.5 | 255.9 / 433.9 | 248.0 / 408.6 | −27.1 / −12.4 | 0.947 |
| Scroll | 10000 | 252.7 / 238.4 | 256.1 / 449.5 | 246.4 / 407.1 | −21.3 / −6.7 | 0.961 |
| Drag | 200 | 802.7 / 610.7 | 794.2 / 1076.1 | 623.0 / 825.3 | +167.8 / +159.1 | 1.249 |
| Drag | 1000 | 790.2 / 612.3 | 790.6 / 1028.3 | 609.3 / 792.6 | +156.5 / +158.1 | 1.254 |
| Drag | 10000 | 792.0 / 608.6 | 799.7 / 1056.4 | 620.8 / 803.0 | +159.0 / +161.0 | 1.254 |

The repeat noise floors were 144–167 µs for scrolling and 361–378 µs for drag. Scroll order subsets reversed. Drag used about 25% more cycles than ImGui in both final captures, but the matched cache toggle did not demonstrate a consistent drag regression. No comparison against ImGui clears the variability gate. Retain the opt-in policy. Profile first-time shaping and split the cost of reading a property from numeric formatting next.

Local artifacts in `Build/MonaP4/` include `CaptionMatched.patch` (from the base), `Virtual.patch` (on the optimized code), `first.py`, and the three named captures with suffixes `.csv`, `Frames.csv` and `.txt`. Run `python Build/MonaP4/first.py CaptionMatched 3` or substitute either final capture for frame checks, pass distributions and order sensitivity. Log prefixes are `20261223-014659`, `20261223-014849` and `20261223-015023`.

After removing probes the five test targets from the previous validation passed (`20261223-015218`). Editor, Sandbox and plugin builds passed (`20261223-015232`), along with SandboxGameReceipt and both game plugin targets (`20261223-015237`).

The subsequent [text refactor](../../../Runtime/Application/MonaWidgets.md#common-controls) moved numeric boundaries to MNumericDrag. The five test targets passed (`20261223-020740`). MonaViewportTests also passed after expanding pixel comparisons to 780 masks including digits in captions and units (`20261223-020819`). Editor and game builds passed (`20261223-020828`, `20261223-020834`). Timings above predate the refactor.

### Glyph atlas feasibility

The original [Windows prototype](../../../Runtime/Application/MonaWidgets.md#glyph-atlas) followed Slate's shaped glyph lookup and atlas placement model. It exercised plain labels and numeric controls through the same surface packet path, independently of both specialized caches. At logical scale, reconstruction from the emitted UVs matched DirectWrite alpha for mixed Chinese and Latin text, multiple lines, different font sizes and 130 numeric values. Tests also check shared pages and batching, immutable snapshots, fallback for mixed-direction text, large type and page exhaustion, and recovery on the next label. A rejected callback must invalidate the whole line even if DirectWrite reports success.

The prototype initially retained the old default pending GPU validation. The single-page copy-on-write prototype can keep multiple versions resident. No timing or resource comparison was made. The five native test targets passed (`20261223-021809`), as did the editor and game builds (`20261223-021839`, `20261223-021846`).

The [Vulkan readback test](../../../../Engine/Tests/Native/EngineTests/Private/EditorGridVulkanTests.cpp) initially found a maximum red-channel difference of 100 at 125% scale. Filtering individual glyphs before blending changed touching edges. Mona now composes cached glyphs in logical pixels before scaling, fractional placement or translucent tint. Opaque pixel-aligned text at 1:1 still samples the atlas directly.

On a GeForce RTX 3090, `FEditorGridVulkanTests.MonaGlyphAtlasMatchesWholeLineAtDisplayScales` passed 30 offscreen comparisons against uncached whole-line rendering at 100%, 125%, 150%, 175%, 200% and 225% (`20261223-023259`). The test changes a signed value inside mixed Chinese and Latin text, returns to zero, and exercises fractional placement, clipping and tint. All RGBA8 channels stayed within one level. This initial run covered surface scaling only.

The atlas is now the Windows application default. The digit columns and caption-indexed whole-line cache were removed. Whole-line rasterization remains the fallback. Five native test targets passed, including 780 dynamic numeric mask comparisons (`20261223-023307`). Editor and game builds passed (`20261223-023322`, `20261223-023330`). These are correctness checks only.

### Monitor transitions and atlas lifetime

The Win64 Debug Sandbox editor ran a temporary native property list with 10,000 camera X bindings, ten visible rows and 3,000 rotating Chinese characters. The panel traversed 1,001 offsets three times, moving between a 3840 × 2160 monitor at 200% and a 2560 × 1440 monitor at 150% every 600 frames. All nine crossings registered. Each display received 3,000 frames. The client and framebuffer stayed at 480 × 380 on both, so this exercised [native 1:1 rendering](../../../Runtime/Application/MonaWidgets.md#glyph-atlas). The test did not establish automatic physical text resizing.

All offsets and rebinds matched. Every scrolling frame had geometry. At identical offsets, vertex counts agreed across atlas-only frames. The 72 frames with a whole-line mask were excluded from that count comparison. The render cache held at most ten text textures. Weak references to submitted masks peaked at ten in every 600-frame block. Clearing panel content dropped the texture count to zero. The probe still held the list and ten masks. A second run released the list too, leaving only the active font page for the last 101 submissions. These counts describe ownership, not driver allocations or total process memory. Live checks covered geometry and resources. Pixel comparisons used separate offscreen Vulkan targets.

Local evidence in `Build/MonaP4/` includes `AtlasTravel` and `AtlasRelease` with suffixes `.patch`, `.csv` and `.csv.gpu`. Each patch applies separately to `07e24776e`. Build LevelEditor and Mona, set `DURIN_ATLAS_LOG` to a fresh absolute CSV path, and run Sandbox with 6,100 or 1,300 exit ticks respectively. Editor log prefixes are `20261223-024028` and `20261223-024232`. The probes were removed and LevelEditor rebuilt (`20261223-024354`).

The [scrolling test](../../../../Engine/Tests/Native/EngineTests/Private/Viewport/ViewportDisplaySourceTests.cpp) compares 1,024 rebindings against whole-line coverage while alternating 150% and 200%. It checks fallback recovery, immutable queued data and release after packet and application teardown. MonaViewportTests passed (`20261223-024443`). Vulkan readback passed 50 comparisons with independent renderer caches (`20261223-024349`). Returning to 100% reproduced the initial pixels exactly. Replaced scaled masks expired and an empty submission cleared the texture map.

### Native DPI scaling

The [native surface](../../../Runtime/Application/MonaWidgets.md#native-surfaces) follows Slate's window-root conversion. Windows client pixels divided by monitor scale give logical bounds and pointer coordinates. The existing packet builder maps logical geometry to the actual framebuffer. The earlier 1:1 scrolling capture predates this policy.

In the Sandbox editor, scaling the entire decorated window produced a 598 × 357 client at 150% and 801 × 480 on return to 200% (`20261223-025758`). Scaling the client before adding the new frame fixed the drift. Over seven monitor changes the 400 × 240 logical panel used 600 × 360 and 800 × 480 respectively. All 444 recorded draws had the expected text origin (12 or 16 pixels), first-row clip height (57 or 76 pixels) and final clip edge. Eight scripted pointer drags of 12 logical units each advanced the numeric field by three steps on both displays (`20261223-025837`).

Local evidence under `Build/MonaP4/` includes `NativeTravel.patch` and `NativeTravel1` and `NativeTravel2` logs with `.csv` and `.csv.gpu` suffixes. The temporary probe moves the panel every 60 ticks. Build LevelEditor and Mona, set `DURIN_ATLAS_LOG` to a fresh absolute CSV path and run Sandbox with 450 exit ticks. The probe was removed before the five native test targets passed (`20261223-025949`). The [window test](../../../../Engine/Tests/Native/EngineTests/Private/Application/NativeWindowModalLoopTests.cpp) uses attached displays. The [surface test](../../../../Engine/Tests/Native/EngineTests/Private/Viewport/ViewportDisplaySourceTests.cpp) simulates 125%, 150% and 200%, including a scale-only change between preparation and submission and cancellation of a captured edit.

The 50-case Vulkan glyph readback passed (`20261223-030052`). Editor targets, including the Vulkan window consumers, built successfully (`20261223-030104`), as did the standalone Sandbox game and plugins (`20261223-030151`).

### High-DPI font clarity

Following Slate's use of the scaled em size in the glyph cache, Mona now measures in logical units and [rasterizes at the surface scale](../../../Runtime/Application/MonaWidgets.md#glyph-atlas). The original 16-pixel coverage was enlarged by the sampler. The replacement draws at 20, 24, 28, 32 and 36 pixels on 125%, 150%, 175%, 200% and 225% surfaces. It snaps the run origin once, retaining fractional advances. Oversized masks keep the original resolution limit.

The GeForce RTX 3090 Vulkan readbacks used mixed Chinese and Latin text, four numeric values, fractional placement, clipping and translucent tint. All 20 distinct high-DPI outputs matched whole-line DirectWrite at the physical em size and aligned origin byte for byte. The four 100% frames matched the old path, including fractional placement. For a relative edge check, sum squared adjacent red-channel differences horizontally and vertically and divide by the sum of absolute differences. Mean scores over the four values rose from 81.86 to 140.12 at 125%, 71.01 to 127.26 at 150%, 65.68 to 128.04 at 175%, 57.61 to 125.72 at 200% and 53.51 to 125.13 at 225%. This measures edge contrast on this fixture, including alignment effects. Inspection of the unscaled frames confirmed clearer character strokes and decimal points.

Local evidence in `Build/MonaP4/` includes `FontReadback.patch`, `TextBefore/` and `TextAfter/` (`20261223-030555`, `20261223-030832`). The permanent [Vulkan test](../../../../Engine/Tests/Native/EngineTests/Private/EditorGridVulkanTests.cpp) compares 50 draws against a separate 1:1 whole-line layout at the target font size (`20261223-030945`). Five native test targets passed (`20261223-031010`).

The Sandbox editor repeated the 450-tick native DPI run with `GlyphTravel.patch` and `GlyphTravel.csv` plus `.gpu` under the same directory (`20261223-031052`). Across seven monitor transitions, all 444 recorded draws used 33-pixel text masks at 150% and 44-pixel masks at 200% with a constant 38-unit row. Eight scripted drags advanced the mixed-script numeric field by three steps each. The live probe checked uploaded dimensions, positions, clips and input. Pixel comparisons used offscreen readback.

After probe removal, MonaViewportTests passed with oversized-mask fallback and recovery checks (`20261223-031214`). Editor and standalone game builds including plugins passed (`20261223-031243`, `20261223-031306`).

### Mixed-DPI atlas memory

Two Win64 Debug Sandbox editor windows each displayed six mixed Chinese/Latin numeric rows at logical sizes 12, 14, 16, 18, 21 and 24. One window started on the 200% display and the other on the 150% display. Both changed values for 600 ticks and swapped displays every 60 ticks. The probe closed the windows individually, reopened both twice and checked three intervals with no panels. Each run recorded 1,814 native surface draws.

| Tracked resource | Peak live count | Peak bytes | After both panels closed, fixed run |
| --- | ---: | ---: | --- |
| CPU atlas page versions | 18 | 18,874,368 | 1 active page until font shutdown |
| CPU composed masks | 36 | 1,669,968 | 0 |
| CPU whole-line fallback masks | 1 | 105,072 | 0 |
| Vulkan allocations for MonaText images | 60 | 4,290,560 | 0 after two ticks in each observed interval |

These are independent peaks from allocation events. CPU counts cover pixel payload only. Vulkan counts include in-flight images through deferred destruction. They exclude allocator pools, other rendering resources and driver overhead. The results do not measure process memory. The first static pair retained 12 page versions. Updating labels copied pages while earlier layouts remained visible. Each of ten swap intervals peaked at 12 pages at tick boundaries, with 18 briefly live during replacement. Across the run 4,730 page versions were created and all released by shutdown. This is substantial allocation churn even though ownership stayed bounded in this fixture.

Before the fix, one 73,728-byte image survived each close until another surface drew or the application exited. Vulkan's pending graphics descriptor state retained the final shader binding. The [surface renderer](../../../../Engine/Source/Runtime/Mona/Private/Rendering/MonaSurfaceRenderer.cpp) now restores its shared white texture after drawing. The [readback test](../../../../Engine/Tests/Native/EngineTests/Private/EditorGridVulkanTests.cpp) reproduced the extra reference after GPU idle (`20261223-032248`) and passed after the fix (`20261223-032339`). [MonaViewportTests](../../../../Engine/Tests/Native/EngineTests/Private/Viewport/ViewportDisplaySourceTests.cpp) passed the shared-size, snapshot, scale change and independent release checks (`20261223-032350`).

Local artifacts in `Build/MonaP4/` use stems `AtlasMemory` and `AtlasMemoryIdle` (logs `20261223-031930` and `20261223-032058`). Apply each temporary patch independently to `caa1d57d8`, build LevelEditor, Mona and VulkanRHI, and set `DURIN_ATLAS_LOG` to a fresh absolute CSV path. Run Sandbox with 1,220 exit ticks and use `AtlasMemory.py <stem>` to pair allocations and releases. The instrumented variant rebound the same white texture using separate shader parameters. All instrumentation was removed for the final tests.

### Incremental glyph atlas updates

The [previous run](#mixed-dpi-atlas-memory) copied 1 MiB on the first new ink slot whenever a label, snapshot or packet still shared the current page. Changing sizes, physical scales, glyphs and fractional pen positions all introduce distinct keys. UE 5.8 Slate's `FSlateTextureAtlas::AddTexture` fills one free slot and marks the atlas dirty. Its `FSlateFontAtlasRHI::ConditionalUpdateTexture` still copies the entire atlas. Mona now preserves published slots, including padding, and appends in place. For direct sampling each surface tracks its last uploaded packing row and revision independently. Only the first upload needs a complete page. Subsequent uploads include the last open row and any newer rows.

| Same two-window workload | Copy on write | Append in place |
| --- | ---: | ---: |
| CPU pages created | 4,730 | 37 |
| Static pair, live pages | 12 | 1 |
| Peak CPU page payload | 18 MiB | 2 MiB |
| Peak composed mask payload | 1,669,968 B | 1,669,968 B |
| Peak Vulkan text image allocations | 4,290,560 B | 4,290,560 B |

All 36 replacements followed page exhaustion at 393–430 ink slots. The overflowing line used whole-line fallback. Both high-DPI windows still submit composed coverage. Across 1,814 draws there were 10,884 Vulkan image allocations. At all three closures the masks disappeared within one tick and the images within four. One active CPU page remained until shutdown, then all tracked counts reached zero. The table excludes allocator pools, object overhead and process memory.

The second editor run checked 7,200 atlas layouts against independent whole-line rasterization with identical coverage bytes (3,608 at 150% and 3,592 at 200%). These comparisons took place before submission. The separate Vulkan readback test covers 100–225% scaling and a second texture that skips updates, catches up and replays the original snapshot. It checks output within one channel level of the whole-line reference and exact replay.

Local artifacts in `Build/MonaP4/` use stems `AtlasAppend` and `AtlasAppendCheck` (logs `20261223-033238` and `20261223-033328`). Apply `AtlasAppend.patch` to `a85aa0ab3` for the temporary probes. Use the preceding 1,220-tick procedure and enable `DURIN_ATLAS_CHECK=1` only for the separate pixel comparison. The extra reference masks would distort memory counts.

### Direct high-DPI glyph sampling

UE 5.8 Slate's `ElementBatcher.cpp` uses atlas offsets and pixel-sized glyph quads for bitmap text. Mona now snaps the high-DPI run origin once and uses physical glyph bounds when the target matches the raster scale. Additional resampling, translucent tint and fractional 100% origins keep whole-line composition.

The same six-size, two-window editor fixture swapped 150% and 200% displays ten times. A separate run sampled every thirteenth prepared packet. It rendered the actual packet and the previous composed version of the same paint list into independent RGBA8 targets. All 72 pairs at 600 × 480 and 70 pairs at 800 × 640 matched byte for byte. An initial probe hit an open-buffer assertion during synchronous readback. The completed probe flushed rendering commands after each comparison. Production code adds no flush. The Vulkan automation also checks 100–225% against DirectWrite within one channel level and verifies atlas selection, clipping, fractional positions and texture retirement.

| Tracked resource across 1,814 native draws | Whole-line composition | Direct sampling |
| --- | ---: | ---: |
| Temporary composed masks created | 11,004 | 0 |
| Vulkan text image allocations | 10,884 | 114 |
| Peak live images | 60 | 5 |
| Peak Vulkan image bytes | 4,290,560 | 4,399,104 |
| Median live bytes at ticks 120–719 | 2,445,312 | 2,097,152 |
| Median live bytes at ticks 735–769, one window | 860,160 | 1,048,576 |

Each surface now holds its own 1 MiB page texture. A small window can use more memory, and old and new pages can coexist with a fallback line during rollover. The 36 full-page fallbacks remained. In-flight image counts depend on scheduling. All text images retired within four ticks of each paired closure and all CPU pages at shutdown. These counts exclude allocator pools and driver overhead.

Compare the preceding `AtlasAppend` baseline with `AtlasPhysical` (memory, `20261223-033929`) and `PhysicalReplay3` (readback, `20261223-034200`) in `Build/MonaP4/`. Apply the corresponding temporary patch independently to `9a3f3b65a` and repeat the 1,220-tick procedure. The readback probe records dimensions, byte and vertex counts, maximum channel delta and differing byte count in `.csv.compare`.

### Single-channel glyph coverage

UE 5.8 Slate selects `PF_A8` for alpha-only font textures. Mona stores the Direct2D alpha byte in `R8_UNORM` for atlas pages, composed masks and whole-line fallback. A text flag selects red-channel coverage in the shared surface shader. Ordinary images retain their RGBA sampling.

The Vulkan test compared 50 mixed Chinese, Latin and changing numeric samples at 100–225% against white RGBA8 textures reconstructed from the same coverage. Output matched exactly. The independent whole-line DirectWrite comparison also passed within one channel level. During ten monitor swaps the two six-size editor windows produced 72 sampled frames at 150% and 70 at 200%. All 142 R8/RGBA8 offscreen pairs matched byte for byte. Readback and memory tracking ran separately.

| Same 1,814 native draws | RGBA8 | R8 |
| --- | ---: | ---: |
| CPU pixels per atlas page | 1 MiB | 256 KiB |
| CPU atlas peak, two live pages | 2 MiB | 512 KiB |
| Peak CPU whole-line fallback | 105,072 B | 26,268 B |
| Median Vulkan text images, ticks 120–719 | 2 MiB | 512 KiB |
| Peak Vulkan text images, including deferred destruction | 4,399,104 B | 1,105,920 B |

Both runs created 37 CPU pages and 114 Vulkan text images. Page exhaustion produced 36 fallback lines in each run. All three paired closures retired all text images within four ticks. One CPU page stayed active until font shutdown, then all tracked counts reached zero. The table excludes unchanged Direct2D BGRA raster targets, allocator pools, driver overhead and vertices. The text flag adds four bytes per vertex (1,872 extra bytes for the largest sampled packet).

Compare `AtlasPhysical` with `R8Memory` (`20261223-035222`) and `R8Replay` (`20261223-035250`) under `Build/MonaP4/`. Apply `R8Memory.patch` to `d2ef7baa7`, rebuild the editor fixture and repeat the 1,220-tick procedure. Enable `DURIN_ATLAS_CHECK=1` only for replay. The temporary probes and synchronous readback are absent from production.

### Full atlas retry

UE 5.8 Slate's `FSlateFontCache::AddNewEntry` tries existing pages, then allocates another page for the glyph. Mona keeps one active page per cache and one texture per layout. When an existing page runs out of space, it replays that layout once on a fresh page using the same DirectWrite layout and raster target. Starting empty already tests whether the layout fits. Old snapshots and packets keep their original page.

The new mixed-DPI rollover test and the 1,024-step scrolling test failed before the change (`20261223-035700`) and passed afterward (`20261223-035756`). Scrolling retained only the intentional RTL fallback. In a separate editor run, all 7,236 atlas layouts matched whole-line DirectWrite coverage. All 173 Vulkan readback pairs matched composed coverage byte for byte (77 at 150%, 96 at 200%). The probe sampled every thirteenth prepared packet and every packet containing both pages, including 36 mixed-page draws.

| Same 1,814 native draws and ten swaps | R8 baseline | With retry |
| --- | ---: | ---: |
| Whole-line fallbacks | 36 | 0 |
| CPU pages created | 37 | 41 |
| Peak live CPU page pixels | 512 KiB | 512 KiB |
| Vulkan text images created | 114 | 86 |
| Median Vulkan text image bytes, ticks 120–719 | 524,288 | 524,288 |
| Peak Vulkan text image bytes | 1,105,920 | 1,048,576 |

Replaying a complete layout places its glyphs on the new page and can fill it sooner. All 40 rollovers succeeded. Each of three paired closures released all images within four ticks. Only the active CPU page remained until shutdown, when all tracked counts reached zero.

Keep whole-line rendering for layouts that exceed an empty page, unsupported shaping or bounds, and failed glyph rasterization. Standalone roots lack a persistent atlas. Explicit opt-out provides the independent reference. The subsequent [physical bounds check](#physical-glyph-bounds) replaced the size-32 cutoff. Translucent or resampled atlas text uses a separate coverage composition path.

Local artifacts in `Build/MonaP4/` compare `R8Memory` with `RetryMemory` (`20261223-035912`) and `RetryReplay` (`20261223-035928`). Apply `RetryMemory.patch` to `731e3dcf4` and repeat the previous two runs. Only replay enables `DURIN_ATLAS_CHECK=1`.

### Physical glyph bounds

Slate 5.8 uses the rasterized bitmap dimensions in `SlateFontRenderer.cpp` and checks glyph size against atlas capacity in `FSlateFontCache::AddNewEntry`. Mona now uses the resolved face's metrics and physical em size to position the ink inside its 128 × 128 temporary tile. The old centered baseline left only half the tile for ascenders. The final border and line checks still reject clipped ink.

The bounds-only prototype produced coverage differences of two levels on 35 mixed numeric lines at size 64 and 200%. All observed discrepancies occurred in runs for which DirectWrite recommended outline rendering. Those runs now use the whole-line path without dropping the shared atlas. No new logical size cutoff was introduced.

Two editor windows displayed dynamic Chinese/Latin numeric rows at sizes 36, 42, 48, 56, 64 and 80 and swapped between 150% and 200% ten times. At 150% sizes through 64 used atlas coverage. At 200% sizes through 48 did. All 4,824 atlas layouts matched independent DirectWrite coverage exactly. For each display 40 sampled full-window Vulkan readbacks matched the composed coverage reference byte for byte. Automated tests also compare accented text, descenders and mixed glyphs at fractional scales and verify return to an earlier page.

| 1,814 native draws | Logical cutoff 32 | Physical bounds and mode |
| --- | ---: | ---: |
| Whole-line masks created | 7,236 | 2,412 |
| Peak CPU atlas pages | 1 | 4 |
| Peak combined CPU page and line pixel bytes | 3,948,654 | 3,078,814 |
| Vulkan text images created | 7,122 | 3,240 |
| Peak Vulkan text image bytes | 6,094,848 | 5,341,184 |

Large glyphs filled 436 pages during the run. Only the active 256 KiB page remained after closure. In each of three cycles the fallback masks retired within one tick and the images within four. All tracked counts reached zero at shutdown. These event peaks exclude raster targets, allocator pools and other process memory.

Local artifacts under `Build/MonaP4/` use `InkBaseline`, `InkReplay` (bounds only), `InkMode` and `InkModeReplay`. Apply `InkMode.patch` to `778047876` and repeat the 1,220-tick procedure. Set `DURIN_ATLAS_LIMIT=1` only to reproduce the cutoff baseline and `DURIN_ATLAS_CHECK=1` only for the pixel checks.

### Separate regular and large glyph pages

The single-page cache mixed physical em sizes and fractional phases in one set of rows. Wide glyphs leave less horizontal room, taller glyphs set the next row's height, and every full-page retry clears the lookup table for all sizes. Repeated numeric changes and monitor swaps then repopulate earlier sizes. In the mixed fixture the single page retired 80,755 ink slots across 682 rollovers. With a split at 72 physical pixels it retired 32,971 across 211 rollovers. Counts include repeat insertions.

UE 5.8 Slate's `FSlateFontCache::AddNewEntry` groups pages by content type and searches existing pages. Mona uses two independent single-page caches for grayscale coverage. The 72-pixel split comes from this experiment. Each layout still has one texture. Size 48 at 150% uses the regular cache and at 200% uses the large cache. The glyph bounds and outline checks remain unchanged.

Two 920 × 640 logical windows ran for 1,220 requested ticks with 600 dynamic updates, ten swaps between 150% and 200%, three paired closures and 1,814 native draws. Sizes were 12/14/16/18/21/24 (regular), 14/16/20/36/42/48 (mixed), and 36/42/48/56/64/80 (large). The larger cache accepts em sizes strictly above the selected split.

| Sizes | Split in px | Rollovers | CPU peak KiB | GPU peak KiB | GPU mean KiB | GPU image creations |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Regular | Single | 40 | 512 | 1,024 | 595 | 86 |
| Regular | 72 | 40 | 512 | 1,024 | 595 | 86 |
| Mixed | Single | 682 | 1,280 | 2,048 | 1,346 | 1,353 |
| Mixed | 64 | 215 | 1,024 | 2,048 | 1,427 | 441 |
| Mixed | 72 | 211 | 1,024 | 1,792 | 1,129 | 368 |
| Large | Single | 436 | 2,766 | 5,216 | 3,433 | 3,240 |
| Large | 64 | 165 | 2,899 | 4,960 | 3,941 | 2,722 |
| Large | 72 | 115 | 2,810 | 5,360 | 4,228 | 2,614 |

CPU peaks combine simultaneous page and line pixel payloads. GPU peaks include deferred Vulkan text image destruction. Means sample ticks 120–719. Values exclude allocator overhead, slot metadata and software raster targets. Creating the second renderer adds a 128 × 128 BGRA scratch bitmap (64 KiB). The split reduces rebuilds and mixed-window image residency, at the cost of more simultaneous textures for large-only windows. After both windows closed the single cache retained 256 KiB of CPU page pixels, the split retained 512 KiB when both were used. All paired closures reached zero text images within three ticks. All tracked allocations balanced at shutdown.

All 7,236 mixed and 4,824 large atlas layouts matched DirectWrite coverage exactly. Large text still took 2,412 whole-line fallbacks. The two replay runs matched composed coverage byte for byte across 160 Vulkan readback pairs.

Local artifacts in `Build/MonaP4/` use `SplitRuns.patch` against `294981233` and `Split.py`. Use the previous probe procedure with `DURIN_RHI_EXECUTION=inline`, `MONA_SIZES=normal|mix|large`, `MONA_SPLIT=999|64|72` (999 selects a single cache) and a fresh `DURIN_ATLAS_LOG`. Stems are `INormalBase`, `INormal`, `IMixOne/64/72`, `IFullOne/64/72`. Only `IMixPixels` and `ILargePixels` enabled `DURIN_ATLAS_CHECK=1` at 72.

These are resource and pixel observations only. Process exit validation failed. Threaded runs encountered intermittent RHI submission failures. Uninstrumented five-tick controls with both the original single cache (`20261223-091813`) and the split (`20261223-091735`) hit the same asset shutdown root assertion after Mona shutdown. The comparison harness collected garbage after Mona shutdown before asset teardown. All comparison runs logged engine exit and complete resource traces, then exited with 0xC0000005. No probe or shutdown changes ship. The final MonaViewportTests, SandboxGameplayTests and Vulkan glyph readback passed (`20261223-091645`, `20261223-091707`).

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

On 2026-12-22, temporary probes on `03f41f61c` timed the first [game packet](../../../../Engine/Source/Runtime/Engine/Private/Client/GameSurface.cpp) and each [label mask](../../../../Engine/Source/Runtime/Mona/Private/Widgets/MLabel.cpp) in separate Win64 Debug game processes using the same cooked fixture. This measures application-thread preparation before render submission. Cold means first use in a process. OS caches were not flushed.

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

On 2026-12-22 the first two follow-up steps moved factory ownership and a default-font warmup into [Mona application startup](../../../Runtime/Application/MonaWidgets.md#common-controls). The application pays this once even when the game HUD is off. This changes first-use behavior. The stationary comparison above predates this change. Glyph caching and shared render targets remain deferred.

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

- **Editor** — Hold expansion. Keep immediate Details as the default. The controlled comparison missed the original savings target for both workloads. Require a new comparison on the same camera rows and live-host parity before reconsidering.
- **Game** — Keep the single-player HUD opt-in. Stationary cost passes. Moving labels, paused menu, latency, device changes and forced lifecycle cases remain open. Collect matching direct and HUD movement intervals and a separate paused reference. Record manual action counts and start indices. Disable the pilot on capture leakage, stale output or budget failure.
- **Conditional work** — Defer fine-grained invalidation and GPU reuse until changing-content profiles justify memory and retirement costs. Defer shell migration until editor parity, virtualization, IME, docking and multi-window checks pass. Defer authored game UI until lifecycle coverage and a concrete screen exist. No default or deployment contract changed.

## Goal

Publish independent decisions for the next editor property workload and the standalone game layer. Keep the existing defaults throughout the review. Defer shell migration, new authoring tools, finer invalidation, GPU caching and ImGui removal. A documented hold is a valid outcome.

## Frozen protocol

Use Win64 Debug DurinEditor and DurinGame, GTX 1060 6 GB, driver 32.0.15.8266, Vulkan, FIFO, scale 1, Sandbox GrayboxStage15 and the P3G cook. Leave the startup camera untouched. Target 1280 × 720 game and the restored editor geometry, recording actual sizes per run. Reject mismatches within pairs. Discard 180 frames, retain 600, and alternate AB, BA, AB. Keep first-use data outside steady-state summaries.

Isolate editor row work before comparing builds. Report whole-window and extra presentation costs separately. Require a median CPU saving above the largest of 10% of baseline, 0.05 ms and twice the range of reference medians. Hold if the four rows cannot be matched. For game require p95 overlay preparation plus render recording below 0.5 ms, at most 32 draws and 4 MiB of tracked UI payload per surface. These are review limits for this fixture.

For both pilots cap p95 frame regression at the larger of 0.2 ms and 10% of baseline p95. If reference p95 spread exceeds that margin, flag unstable results and repeat before approval. Require no additional frame of input latency, no unbounded memory growth and parity. Missing critical evidence means hold. Do not tune thresholds after seeing candidates.

### First-release criteria

For the first release, allow a small steady-state cost for a reusable property panel and HUD. Apply the following changes only to new paired runs. Keep the frozen setup, sampling rules and all other gates above. Do not adjust limits after collecting those runs.

- **Editor** — For idle and continuous drag separately, allow the median paired increase in row CPU time up to the larger of 0.05 ms and 10% of the reference median. Repeat if the range of reference medians exceeds that allowance. Use the original savings threshold only for claims of a speedup.
- **Game** — Allow up to 0.75 ms p95 for overlay preparation plus render recording, 48 draws and 6 MiB of tracked UI payload per surface. Keep the original values as optimization targets.
- **First use** — Report cold preparation and startup separately. A one-time delay alone does not block adoption. Include recurring stalls in steady-state samples.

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

- [x] Trace frame entry in [EngineFrame](../../../../Engine/Source/Runtime/Launch/Private/EngineFrame.cpp), [widget publication](../../../Runtime/Application/MonaWidgets.md), packet preparation, backend submission and [presentation](../../../Runtime/Rendering/Pipeline/ViewportRendering.md#game-window-path). Instrument both paths behind an opt-in switch. Count game overlay preparation within scene submission exactly once.
- [x] Correlate frame, surface and generation across threads. Collect UI build, layout and paint reuse, submission, render-thread copy time, uploaded bytes, draw calls, cache memory, frame intervals and input-to-present latency where observable. Separate scene work and present waits. Report GPU UI time only with attributable timestamps. Mark missing counters unavailable.
- [x] Check probe overhead with instrumentation off and on. Collect repeated reference runs. Freeze numeric budgets and rejection thresholds from Stage 0 before inspecting candidate samples. Exit with retrievable raw reference data and a repeatable summary calculation.

### Stage 2: Verify behavior and fallback

Requires Stage 1. Reuse applicable evidence under the [testing workflow](../../../Agents/Testing.md#choose-execution). Record the tested revision and distinguish automated, simulated and user observations.

- [ ] Verify [property editing](../../../Editor/Architecture/LevelEditing/LevelEditorDetails.md#retained-component-pilot) under preview, commit, no-op, Escape, focus loss, read-only targets, selection replacement and save. Check one undo record per changed gesture, redo and refresh in both views. Confirm the original panel still works with the pilot closed.
- [ ] Verify [game controls](../../../Runtime/Gameplay/SandboxGameplay.md#standalone-mona-pilot), held movement across pause, mixed devices, physical pad disconnect and reconnect, mouse capture and pointer alignment at 100%, 125% and 150%. Leave interactive checks to the user. Record gaps explicitly.
- [x] Exercise queued resize, minimize and restore, rejected map configuration, failed scene creation, paused reload, collection, viewport replacement and shutdown in automated fixtures.
- [x] Record the combined cooked game outcome through those transitions with one active HUD, one activation per input and a single presentation owner. Retain pilot-off startup coverage. [Failed during travel and minimization](#cooked-transition-findings). Hold expansion.
- [x] Exit with a parity table. A failed or unverified required behavior blocks expansion for its workload. Identify the owner and reproduction steps for each gap.

### Stage 3: Run paired measurements

Requires the frozen baseline and Stage 2 parity table.

- [x] Alternate run order across at least three paired repetitions. Start with 180 warmup frames and 600 measured frames per run. Use the same input trace or record actual action counts and reject mismatched runs. Preserve stalls and document exclusions. Separate cold creation from steady state.
- [x] Compare isolated camera rows during idle and simulated X drag with matched previews and undo. Publish raw sample location, paired CPU distributions and threshold decision.
- [x] Separate dynamic text costs from property previews, optimize Windows software target reuse and check pixels, thread cycles and uninstrumented drag timing.
- [x] Verify digit reuse on repeated and unique values, isolate preceding text work and compare direct draft publication under both controls.
- [x] Measure 50, 100 and 200 reflected rows in the running editor during idle, scrolling, continuous preview and single-property changes. Report paired variability and compare targeted refresh.
- [x] Implement and test incremental refresh with conservative full refresh and rebuild paths. Remeasure live drag and local writes including dirty lookup.
- [x] Profile preview publication, compare typed coordinate drafts against snapshots and repeat 50, 100 and 200-row drag with phase timers removed.
- [x] Separate comparison, transaction and notification costs. Validate bitwise coordinate identity, recording and notification paths. Repeat drag against full and clipped ImGui submission.
- [x] Compare measurement, arrangement, paint and snapshot cost before and after visible-range traversal. Test layout invalidation and repeat scrolling and drag against clipped ImGui.
- [x] Test visible widget reuse and edit cancellation. Compare initialization, retained heap increments, scroll and drag with clipped ImGui at 200, 1000 and 10000 rows.
- [x] Split virtual scrolling by stage, compare caption coverage reuse with pixel checks and repeat scrolling and drag against clipped ImGui.
- [x] Separate row updates from layout traversal and test clipping, cancellation and partial generation.
- [x] Supply numeric text boundaries from the control and verify caption, value and unit rendering across rebinds.
- [x] Prototype a shared glyph atlas and compare logical coverage with both specialized caches bypassed.
- [x] Validate scaled Vulkan output against whole-line rendering and replace both specialized caches.
- [x] Check [monitor transitions and atlas lifetime](#monitor-transitions-and-atlas-lifetime) during sustained editor scrolling and verify resource release and pixel stability.
- [x] Apply [native DPI scaling](#native-dpi-scaling) to retained window sizing, layout, text, pointer input and clipping and verify cross-monitor moves.
- [x] Compare [high-DPI font clarity](#high-dpi-font-clarity) against scaled logical coverage and verify device-size glyphs across displays.
- [x] Audit [mixed-DPI atlas memory](#mixed-dpi-atlas-memory) through simultaneous windows, repeated moves, closure, reopening and shutdown.
- [x] Verify [incremental glyph atlas updates](#incremental-glyph-atlas-updates) with delayed uploads, retained snapshots and two moving windows.
- [x] Compare [direct high-DPI glyph sampling](#direct-high-dpi-glyph-sampling) with composed masks for pixel equality, texture allocation and release.
- [x] Verify [single-channel glyph coverage](#single-channel-glyph-coverage) against RGBA8 pixels, allocation sizes and resource lifetimes.
- [x] Verify [full atlas retry](#full-atlas-retry) across displays and review remaining whole-line fallback cases.
- [x] Validate [physical glyph bounds](#physical-glyph-bounds) for large mixed text, clipping, outline fallback and monitor changes.
- [x] Compare [separate regular and large glyph pages](#separate-regular-and-large-glyph-pages) for rollover, coverage and memory across windows.
- [x] Record raw frame samples and run metadata under ignored `Build/` or in retrievable CI artifacts. Publish paths, per-run median and nearest-rank p95, paired deltas, variability, peak and steady cache memory, and budget results. Check idle reuse against dirty updates and identify whether text, uploads, submission or waits dominate.
- [x] Exit with comparable results or a documented evidence gap for each row. Reject claims below the noise floor. Rerun affected pairs if relevant inputs change.

- [x] Follow up the measured first-use spike with UI-thread factory reuse and startup warmup. Compare cold packet preparation separately from startup-to-receipt time and record remaining regressions.

### Stage 4: Publish the adoption decision

Requires Stage 3. Follow the [build](../../../Agents/BuildAndRun.md) and [test](../../../Agents/Testing.md) workflows for changed instrumentation and affected editor and cooked game consumers. Confirm that disabling probes restores normal behavior.

- [x] Approve a bounded editor expansion only with correctness parity and measured costs within the [first-release criteria](#first-release-criteria). Otherwise keep immediate Details available and retained editing opt-in. Name the next eligible property workload or the blocker.
- [x] Decide separately whether the game layer meets its incremental cost and correctness budgets. Retain the direct scene fallback. Record the supported scope, remaining regressions and rollback trigger for both pilots.
- [x] Assign or defer each conditional roadmap item with evidence. Require cost attribution before proposing finer caches. Record memory, latency and resource retirement risks. Keep shell migration subject to virtualization, IME, docking and multi-window readiness.
- [x] Publish results and evidence locations here. Update lasting runtime, editor and module contracts where behavior changed. Close the [roadmap](../../../Roadmaps/Archive/2026-12/MonaRetainedUI.md) only after every required exit and conditional disposition is recorded.

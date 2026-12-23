# Mona Pilot Acceptance Plan

Summary: Verify camera editing and cooked Sandbox recovery independently before expanding either Mona pilot.

Last reviewed: 2026-12-23

Status: Archived
Completed: 2026-12-23

## Current Status

Closed at the user's request after the functional review and offline comparisons in `c54691293`. Both decisions remain holds. The [stability work](MonaPilotStability.md#current-status), user reports and log evidence below support continued opt-in use. The [next plan](MonaDetailsArchitecture.md) addresses editor architecture with the current feature set. This handoff changes documentation only.

### Deferred acceptance

Unchecked items below are deferred by request. Resume the relevant checks before expanding a pilot or changing its default. Reuse evidence for unchanged behavior. The user owns windowed runs.

- **Editor** — retain the outstanding [camera and live measurement checks](#stage-1-verify-live-camera-editing). The numeric row benchmark covers control drag only.
- **Game** — retain the [restore, direct travel and device checks](#stage-2-verify-cooked-recovery-and-input) and [matched captures](#stage-3-decide-cooked-hud-scope). Keep the opt-in non-Shipping F9 hook available for that follow-up. Review its removal after collecting direct travel evidence.

**Editor decision — hold expansion.** Keep immediate Details as default pending the live camera comparison. The input change below applies only to the standalone game host. Reuse the [camera and history regressions](MonaPilotStability.md#live-binding-cost-without-a-window) and the [simulated restore checks](MonaPilotStability.md#vulkan-recovery). Neither the bindings nor swapchain changed.

### User runs and disposition

The user confirmed prior editor testing, both game modes and successful F9 reload on 2026-12-23. Reuse this functional feedback. The report did not enumerate camera cancellation and undo steps, device coverage or restore counts. Keep individual unobserved checks open.

**Game decision — keep direct rendering as default.** The HUD recovered twice in the recorded run. Retain the opt-in HUD while matched performance, sustained memory and input-to-present latency remain unverified. Disable it on stale output, lost input or duplicate activation. Investigate failures shared by both modes in the host.

The five Win64 Debug logs under `Engine/Binaries/Win64/Debug/Runtime/DurinGame/Saved/Logs/Durin-DurinGame-20261223-*.log` after the `7f30442ef` build all reached engine exit without warnings or errors. No new crash directory appeared.

| Time and PID | Runtime evidence |
| --- | --- |
| 152942-42428 | No overlay receipt, consistent with direct rendering. No travel entry. |
| 152955-29164 and 153012-38208 | One HUD presentation receipt each. |
| 153032-27232 | One HUD presentation receipt and 104 swapchain recreations during resize. No zero extent recorded. |
| 153110-43104 | HUD presented at startup. Travel 2 and 3 committed at 15:31:12.919 and 15:31:13.915. New overlay receipts followed at 15:31:12.943 and 15:31:13.943. |

Receipt timestamps establish ordering only. They cannot establish input latency, action counts or absence of stale pixels. No matching frame CSV was available for these runs.

### Offline comparison

Use [compare_game.py](../../../../Tools/MonaReview/compare_game.py) for one workload at a time. Supply at least six distinct CSVs in recording order (direct, HUD, HUD, direct, direct, HUD). The tool applies the [frozen protocol](MonaAdoptionReview.md#frozen-protocol) and [first-release limits](MonaAdoptionReview.md#first-release-criteria). It compares each pair against its own direct p95 and uses the median direct p95 for the spread allowance. Check action counts, focus changes outside the measured interval, device parity, latency and long-term memory separately.

Nine offline tests passed. Replaying historical `Build/MonaP4/V1/` captures verified the calculations only. The six `game*` files at start 180 had a 0.477 ms direct p95 range and no timing or payload exceptions. The six `live*` files at starts 180 and 985 reproduced unstable moving and paused ranges of 20.411 and 22.6169 ms. These captures predate recovery fixes and cannot qualify the current build.

### Window-free evidence

Win64 Debug on `f5c40da08` plus the Stage 2 trigger and tests. Log prefixes under `Build/.agent-state/logs/`:

- `20261223-152452` passed WorldTests (288), SandboxGameplayTests (18) and InputActionTests (12). A simulated focused window exercised opt-in, repeat, focus loss, an existing pause, a single pending request, cancellation and preflight failure. Both failed attempts resumed the source. Separate tests exercised successful cooked travel, world collection, HUD rebinding and fresh movement. No native presentation was exercised.
- Game receipt and plugins (`152518`), editor and plugins (`152540`) and asset tool (`152638`) built successfully. The old Cook compatibility identifier differed. The new `Build/MonaP4/Acceptance/Cook` generation contains 11 packages including GrayboxStage15. Game build, compatibility and receipt hash match the Win64 Debug Sandbox target. See `Build/MonaP4/V1/AcceptanceCook.log`. Seven offline capture analyzer tests passed.

### Manual run setup

Use the [host launcher](../../../Agents/BuildAndRun.md) from the checkout. Launch the editor with `.\DevTool.bat run --project Sandbox/Sandbox.dproject` and open **Window → Panels → Mona Details**. Select the camera component in the original Details tree.

For the recovery checks use a fresh PowerShell session per game mode. Set `DURIN_MONA_GAME` to `0` first, then `1` for the HUD. Close the session after the run. Keep these interactive checks separate from the [performance captures](MonaAdoptionReview.md#capture-and-analysis).

```powershell
$ErrorActionPreference = 'Stop'
$env:DURIN_MONA_GAME = '0'
$env:DURIN_REVIEW_PAUSED_TRAVEL = '1'
$cook = (Resolve-Path 'Build/MonaP4/Acceptance/Cook').Path
.\DevTool.bat run --preset Win64-Debug-DurinGame --project Sandbox/Sandbox.dproject -- "--cook-root=$cook"
if ($LASTEXITCODE) { throw 'Sandbox run failed' }
```

In focused gameplay on the default map, press F9 once with the pause menu closed. The opt-in Windows non-Shipping [host hook](../../../../Engine/Source/Runtime/Engine/Private/Engine/GameEngine.cpp) pauses and requests the configured default map in the same process. Check for one `Paused travel <id>: Committed` log entry and test input again. F10 belongs to the HUD only. Do the pause-menu input check separately. A direct paused timing baseline still requires a sustained pause independent of this reload shortcut.

## Goal

Decide independently whether to expand each pilot under the [first-release criteria](MonaAdoptionReview.md#first-release-criteria). Keep immediate Details and direct rendering available. Exclude shell migration, new UI features and cold-start tuning. Stages 1 and 2 can proceed independently.

## Implementation Stages

### Stage 1: Verify live camera editing

- [ ] Select the same authored camera component in Details and Mona Details. Drag its viewport gizmo. Compare relative coordinates during movement and immediately after release without reselecting. Cancel a second drag, then undo and redo the first. Require matching values and one history entry for the committed drag.
- [ ] Compare idle and continuous X control drag in separate matched runs. Record visible stalls, frame p95, input latency and sustained memory. Reuse the [row measurements](MonaPilotStability.md#live-binding-cost-without-a-window) while the bindings and fixture are unchanged. Keep viewport gestures separate from control timing.
- [x] Publish the editor decision without waiting for game evidence. Keep immediate Details as default if evidence is incomplete or unstable. Fall back immediately on stale values, lost edits or history divergence.

### Stage 2: Verify cooked recovery and input

- [x] Prepare and test a controlled paused same-map `OpenLevel` trigger. The existing game host accepts key events in both modes. The stock pause menu only handles the HUD case.
- [x] Record user feedback on both modes and verify HUD presentation after each logged reload.
- [ ] Use the same Win64 Debug cook with HUD off and on. Resize 1280 × 720 to 1024 × 640 and back. Minimize during movement and restore three times per mode. Require fresh output after each restore, exactly one updating HUD when enabled, no stale submission, no crash and clean shutdown. Follow the [GPU testing workflow](../../../Agents/Testing.md).
- [ ] Travel while paused in both modes. Require one playable world, fresh rendering, restored movement, one activation per input and the expected HUD count. Stop the comparison and isolate shared runtime failures if direct rendering fails.
- [ ] With the HUD enabled, hold W across F10 pause and resume, release and press again. Check capture after focus changes, pointer alignment at 100%, 125% and 150% DPI and physical controller disconnect and reconnect. Record unavailable devices as unverified.

### Stage 3: Decide cooked HUD scope

- [x] Validate paired timing, draw and memory counters offline against historical captures, including unstable baselines.
- [ ] After recovery passes, capture paired direct and HUD runs while moving, paused and stationary. Apply the existing sampling and stability rules. Check frame p95, overlay cost, draw count, UI payload, sustained memory and input-to-present latency. Report first use separately.
- [x] Publish the game decision with raw evidence paths and supported configurations. Keep direct rendering as default where evidence is incomplete or unstable. Disable the HUD on stale output, lost input or duplicate activation.
- [ ] Review both decisions and outstanding limits. Remove temporary probes. Apply the [build](../../../Agents/BuildAndRun.md) and [test](../../../Agents/Testing.md) workflows to changed consumers before handoff. Require correctness and stable measurements before changing either default.

# Mona Pilot Acceptance Plan

Summary: Verify camera editing and cooked Sandbox recovery independently before expanding either Mona pilot.

Last reviewed: 2026-12-23

Status: Active
Completed:

## Current Status

The [stability work](MonaPilotStability.md#current-status) closed with both pilots opt-in. Reuse the no-window results through `bd151c224` for unchanged inputs. The camera row benchmark passed in three runs, including one slow pair. It exercises a numeric control. Viewport gestures, presentation and device behavior still need live evidence.

The user owns windowed runs. Keep automated preparation and regression work window-free. Record the revision, preset, hardware, workload and evidence location for each result. Reuse earlier manual checks for unchanged behavior.

## Goal

Decide independently whether to expand each pilot under the [first-release criteria](MonaAdoptionReview.md#first-release-criteria). Keep immediate Details and direct rendering available. Exclude shell migration, new UI features and cold-start tuning. Stages 1 and 2 can proceed independently.

## Implementation Stages

### Stage 1: Verify live camera editing

- [ ] Select the same authored camera component in Details and Mona Details. Drag its viewport gizmo. Compare relative coordinates during movement and immediately after release without reselecting. Cancel a second drag, then undo and redo the first. Require matching values and one history entry for the committed drag.
- [ ] Compare idle and continuous X control drag in separate matched runs. Record visible stalls, frame p95, input latency and sustained memory. Reuse the [row measurements](MonaPilotStability.md#live-binding-cost-without-a-window) while the bindings and fixture are unchanged. Keep viewport gestures separate from control timing.
- [ ] Publish the editor decision without waiting for game evidence. Keep immediate Details as default if evidence is incomplete or unstable. Fall back immediately on stale values, lost edits or history divergence.

### Stage 2: Verify cooked recovery and input

- [ ] Prepare a controlled way to request paused same-map `OpenLevel` in the running cooked Sandbox. Inspect existing host hooks first. The stock Sandbox lacks a reload command. Cover the trigger without a window before handing it to the user. A process restart cannot verify travel.
- [ ] Use the same Win64 Debug cook with HUD off and on. Resize 1280 × 720 to 1024 × 640 and back. Minimize during movement and restore three times per mode. Require fresh output after each restore, exactly one updating HUD when enabled, no stale submission, no crash and clean shutdown. Follow the [GPU testing workflow](../Agents/Testing.md).
- [ ] Travel while paused in both modes. Require one playable world, fresh rendering, restored movement, one activation per input and the expected HUD count. Stop the comparison and isolate shared runtime failures if direct rendering fails.
- [ ] Hold W across F10 pause and resume, release and press again. Check capture after focus changes, pointer alignment at 100%, 125% and 150% DPI and physical controller disconnect and reconnect. Record unavailable devices as unverified.

### Stage 3: Decide cooked HUD scope

- [ ] After recovery passes, capture paired direct and HUD runs while moving, paused and stationary. Apply the existing sampling and stability rules. Check frame p95, overlay cost, draw count, UI payload, sustained memory and input-to-present latency. Report first use separately.
- [ ] Publish the game decision with raw evidence paths and supported configurations. Keep direct rendering as default where evidence is incomplete or unstable. Disable the HUD on stale output, lost input or duplicate activation.
- [ ] Review both decisions and outstanding limits. Remove temporary probes. Apply the [build](../Agents/BuildAndRun.md) and [test](../Agents/Testing.md) workflows to changed consumers before handoff. Require correctness and stable measurements before changing either default.

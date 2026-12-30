# Bistro Package Loading Performance Plan

Summary: Qualify Bistro level opening in the Release editor against a matched control.

Last reviewed: 2026-12-30

Status: Archived
Completed: 2026-12-30

## Current Status

Stages 1–8 passed. The owner canceled the Stage 9 matched Bistro Release
comparison and its reporting requirements. No Release speedup is claimed.

### Historical status and scope

Unchecked items below record work withdrawn at closure.

Stage 9 remains open. Stages 1–8 passed. Their implementation record is
available in this file at `035f3adb9`. The [UE 5.8 loading plan](UE58PackageLoadingArchitecture.md)
completed [functional qualification](UE58PackageLoadingArchitecture.md#integration-results).
Its Sandbox Game trace has no matching Bistro Editor workload or control.
The Debug pilot in `Build/Stage9` predates integration and cannot establish
a Release improvement.

## Goal

Determine whether the final loader reduces time to readiness and the
longest UI tick without regressing first presentation or memory use.

## Implementation Stages

### Stage 9: Measure Bistro and close acceptance

- [ ] Run the [paired comparison](#bistro-acceptance-protocol) on final
  relevant inputs. Reuse matching traces and interaction checks from the
  [host plan](../../RuntimeStartupAndSceneActivation.md).
- [ ] Record the results and remaining stalls. If the comparison is
  inconclusive or fails, identify the limiting phase and keep this gate open.
  Route fixes to the plan that owns that phase.

## Bistro acceptance protocol

Use `G:\Workspace\DurinProjects\Bistro\Bistro.dproject`, Win64 Release
DurinEditor, startup diagnostics and Tracy. Open Game/Levels/BistroExterior
by double-click in the Content Browser. The previous original-project run
on `6c91938c2` measured 16.123 s root load, 13.428 s across 1,839 dependencies,
18.246 s blocking tick and about 18.234 s to first scene present. Local trace
`Build/BistroReuseFinal/open.tracy` is a historical sample. The separate
cancel/discard sample in `Build/BistroReuseCancel/` covers a different flow.

1. Compare the pre-migration revision and final loader on the same machine
   with matched project content, build settings, viewport (previously
   2856 x 1667), tracing, worker limits and warm DDC. Use at least three fresh
   processes per revision for normal opens. Record OS cache conditions, DDC
   hits, hardware and background load. Separate first-run and retry data.
2. Report sample values, median and range for dependency critical path,
   request-to-ready, accepted open to first scene present and longest UI
   tick. Distinguish estimated present from measured display time. Include
   frame gaps, input response, CPU overlap, read bytes and waits, phase
   exclusive CPU, peak retained bytes and process peak memory. Correlate by
   package and request IDs. Overlapping worker durations cannot be summed
   as elapsed time.
3. Check that both runs open the same scene (previously 1,299 actors and
   1,840 packages). Explain count changes. Report package completion, World
   registration and first presentation separately. Keep cancellation and
   retry samples separate from normal opens.
4. Require reduced median request-to-ready time and longest UI tick against
   matched controls, responsive progress and cancellation, and no unexplained
   end-to-end or memory regression. If variance obscures the result, collect
   more samples before claiming improvement. Retain raw traces, logs and
   analysis under ignored `Build/` or retrievable CI storage. Commit the
   concise reproduction settings, revisions, results and remaining limits.

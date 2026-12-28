# Editor World Reuse and Level Activation Plan

Summary: Preserve eligible loaded Worlds across editor map changes, confirm unsaved work before loading a level, and verify the result in Bistro.

Last reviewed: 2026-12-27

Status: Archived
Completed: 2026-12-27

## Current Status

Completed on `6c91938c2` including Stage 1 (`e727f4863`). Win64 Debug
built all editor artifacts. EditorHostToolTests, EditorShellTests,
ContentBrowserDataTests, ContentBrowserWorkflowTests, WorldTests and
SandboxGameplayTests passed (`Build/worldreuse5.log`, `Build/worldreuseAll.log`).
Native tests cover reuse by identity, dirty and stale destinations, browser
reentry, cancellation without residency, missing target, retry, untitled
Save As and direct reload.

Both fresh Debug processes used the Stage 3 protocol, displayed 1,299 actors
at 2856 x 1667, hit DDC 1,766/1,766 times and exited successfully. Each
accepted Bistro transition applied the root once across 1,840 packages and
had one `Editor.InitializeMapWorld` and one `Editor.PublishWorld` zone.
The initial open avoided the old 2,602-object collection. Its next growth
GC reclaimed one object. Times below are seconds from separate scenarios,
one sample each. Present is the first Vulkan present following scene
preparation, an estimate of display timing.

| Run | Root load | Accepted transition | Blocking tick | Transition start to present |
| --- | ---: | ---: | ---: | ---: |
| Original project, double-click | 16.123 | 16.888 | 18.246 | 18.234 |
| Local copy, retry after Cancel then Discard | 17.988 | 18.757 | 18.762 | 18.772 |

The original project reached its editor first frame in 3.555 s. Platform
input occupied 16.923 s during open. The retry ran in the dialog frame.
The editor UI creates saved map assets, so the second run used a disposable
copy of Sandbox NewLevel in a Bistro copy. Cancel left one added actor
intact. Undo removed it and Redo restored it. Only Discard started the
Bistro load. The scratch copy was removed.

Local evidence is in `Build/BistroReuseFinal/` and `Build/BistroReuseCancel/`
(`editor.log`, `open.tracy`, `summary.txt`). The async log queue dropped
debug details and one info record during the retry. Both root reports
survived. Tracy independently showed 1,841 and 1,842 total package
applications respectively, including the default material and, for the
second process, NewLevel. Neither trace contained a second map application.

The user waived Stage 0. Historical timings provide context only. The first
load also varied substantially, so no controlled speedup is claimed.

One Content Browser double-click on `/Game/Levels/BistroExterior` produced
two root load reports in Win64 Debug on 2026-12-27. The first took 25,108 ms
for 1,840 packages. GC reclaimed 2,602 objects. The second took 3,412 ms
for the map alone. The input frame took 31,063 ms. DDC reported 1,766 hits
in 1,766 requests. The local capture and log are under
`Build/BistroTiming1227/` (`open.tracy`, `editor.log`). Some debug records
were dropped. The binary revision and timing isolation were not recorded.
A controlled comparison would require a matched baseline.

## Goal

An interactive open confirms unsaved work, loads the selected map once,
retains the exact eligible World through collection, initializes it once and
publishes it once. Canceling before approval does no target load. A target
load failure before replacement leaves the old scene and undo history usable.
Explicit reload and discard still read the saved map when required.

Follow UE 5.8.2's division of responsibilities. In `AssetDefinition_World.cpp`,
`PrepareToActivateAssets` checks unsaved work before the browser obtains the
object. In `EditorServer.cpp`, `UEditorEngine::Map_Load` selects a never-initialized
target, `EditorDestroyWorld` keeps it alive through GC, and map loading checks
the surviving package before initialization. Adapt these invariants to Durin's
pending dialogs, strong references and package collection.

Keep dependency prefetch, general serialization optimization, viewport
performance, asynchronous map loading and template-map support outside this plan.

## Ownership and constraints

| Owner | Responsibility and current obstacle |
| --- | --- |
| Engine | [World initialization](../../../Runtime/World/WorldSubsystems.md) is one-shot. A stopped subsystem collection alone cannot distinguish a fresh World from a retired one. Derive eligibility from authoritative lifecycle state, including partial initialization. |
| DurinEd | `DEditorEngine::LoadEditorMap` collects disk-backed World packages including the target. Own reuse selection, protection, retirement, validation and publication here. Preserve reference diagnostics for every package that must depart. |
| LevelEditor | The [Level Toolkit](../../../Editor/Architecture/Framework/WorkspaceFramework.md#toolkit-assets-and-current-level) owns Save, Discard, Cancel and Save As across frames. A synchronous filter cannot express a pending decision. Keep exactly one pending request and one continuation. |
| ContentBrowserAssetDataSource and DurinEd | [Asset activation](../../../Editor/Architecture/Framework/AssetEditors.md) loads admitted objects before activation. Introduce a definition-directed way to defer admission before that load. Keep ordinary asset behavior and keep World policy out of the browser. |

Report obstacles as soon as discovered with evidence, impact and the recommended
next step. Flag decisions before adopting a workaround. Record changed decisions
here before proceeding. Favor coherent ownership over preserving an incidental
call sequence. For shared API changes, trace and migrate callers and tests in
every project declared by `Durin.dworkspace`.

## Implementation Stages

### Stage 1: Retain an eligible destination World through map replacement

Keep the browser flow unchanged to exercise reuse directly.

- [x] Give `DWorld` a single lifecycle query for safe first initialization.
  Reuse existing state where sufficient. Cover initialization in progress,
  failure, cleanup and shutdown. Keep editor policy in DurinEd.
- [x] Resolve the canonical target and select the exact fully loaded, live,
  clean, disk-backed World with a valid persistent level. Reject current or
  previously initialized Worlds, drafts, stale or incomplete packages,
  discarded edits, PIE/preview Worlds and departing sublevels with outstanding
  ownership. Preserve explicit reload semantics. Verify source freshness
  using existing package identity and disk-image checks where required.
- [x] Hold a scoped strong reference across teardown and GC. Exclude only
  the selected package from the final collection set after child packages
  are included. Keep dirty-map discovery independent of this exclusion.
  Check for retained outgoing references and revalidate package, object and
  level identity after collection. Fail safely on unexpected survivors.
- [x] Converge fresh load and reuse on one initialization and publication
  path. Release temporary ownership on all exits. Preserve pre-replacement
  rejection and post-replacement blank-map recovery.
- [x] Prove identity survives GC and a resident target is initialized in place.
  Test cold and resident targets, redirectors, current-map focus, explicit
  reload, dirty discard, edited children, stale data, leaked references,
  partial initialization failure and subsequent successful switching.
  Update the owning World and editor lifecycle contracts.

Exit when the accepted target survives by identity, initializes and publishes
once, while ineligible Worlds cannot bypass reload or cleanup checks.

### Stage 2: Confirm unsaved work before loading the target

Depends on Stage 1. Use the same prepared-World handoff for interactive opens.

- [x] Let the level definition route interactive requests to the toolkit
  before generic object loading. Represent deferred handling explicitly.
  Retain paths and request identity across frames. Never retain borrowed
  activation arguments or restart activation recursively.
- [x] Unify Content Browser and Recent Assets confirmation with the existing
  level transition. Preserve ordinary assets' load-before-activation behavior,
  direct callers' completion semantics and synchronous scripting. Keep PIE,
  same-level focus, never-saved targets and conflicting requests behind
  existing admission checks.
- [x] Confirm current and other affected dirty maps before loading. Recheck
  source identity, target resolution, editability and newly dirty packages
  after dialogs and Save As. Resume once on success. Early cancellation, stale
  requests and failed saves must not load the target or retire the source.
- [x] For a fresh destination, complete object loading and validation before
  resetting transactions or destroying the old World. If loading exposes
  new dirty maps, reconfirm only the changed set before teardown. On late
  cancellation release the candidate and preserve the source. Keep the separate
  reload path for same-package conflicts or discarded resident data.
  Surface failures once and preserve the old World on preparation failure.
- [x] Test Save, Discard, Cancel, Save As retry, save failure, double-click
  reentry, delayed decisions and a missing target file. Assert
  zero target applications on early cancellation, one on accepted fresh opens,
  and correct history and notifications. Cover non-map activation and
  existing direct, startup and script paths. Update the activation and
  workspace contracts.

Exit when all interactive routes confirm before expensive work and unchanged
requests never repeat a prompt, package application or publication.

### Stage 3: Verify the final Debug editor with Bistro

Depends on Stage 2. Follow [build and run](../../../Agents/BuildAndRun.md),
[testing](../../../Agents/Testing.md) and [CPU profiling](../../../Development/Build/Profiling.md).
Validate the owning modules and affected consumers with bounded native
coverage. Use a quiet exclusive machine for comparative timing.

- [x] Run the final `Win64-Debug-DurinEditor` on the same
  machine with `G:\Workspace\DurinProjects\Bistro\Bistro.dproject`, unchanged
  content, warm DDC, matching viewport, `--startup-diagnostics` and Tracy.
  Start a fresh process per sample with no map restored. Double-click
  `/Game/Levels/BistroExterior` in the Content Browser. Wait for the main
  viewport to render and verify the Outliner (baseline 1,299 actors).
  Close cleanly. Keep project startup separate from the open interval.
- [x] In a separate final run, dirty a disposable level in a local Bistro copy, request
  Bistro and cancel. Verify the original edits and undo history remain and
  no target application occurs. Retry and discard only the disposable edits.
  Confirm a single successful open without saving changes to Bistro.
- [x] Compare root application counts, package counts, GC, initialization,
  publication, input stall and time from accepted open to first scene
  presentation. Distinguish frame duration from scene presentation and
  exclude user decision time. Correlate Tracy with diagnostics. Investigate
  dropped records or regressions before closing the gate. Repeat noisy
  comparisons and report sample counts and spread.
- [x] Record tested revisions, settings, cache statistics, native results,
  historical and final measurements and retrievable raw artifact locations under
  `Build/` or CI. Require one root application, one initialization and one
  publication for a fresh accepted open, zero target loads on early Cancel, a
  rendered scene and clean exit. Report actual savings without assuming
  the historical 3.41 seconds will translate directly to wall time.

Complete only after the real Bistro run and final relevant test evidence pass.
If the project or interactive environment is unavailable, leave this gate open.

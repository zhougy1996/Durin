# Runtime Startup And Scene Activation Plan

Summary: Verify Editor and Game startup from project admission through map change, first presentation, recovery and shutdown.

Last reviewed: 2026-12-28

Status: Active
Completed:

## Current Status

Source audit at `636cfd7ac`. The current hosts already use one Launch loop,
Engine map changes and generation-aware presentation. Keep these paths.
Stages 2–6 retain integration checks that cannot be established by reading
source. Start with thumbnail admission during asynchronous default map loading
and the time spent outside the package deadline. The [loader qualification](Archive/2026-12/UE58PackageLoadingArchitecture.md#integration-results)
includes a staged Win64 Debug Sandbox run with 14 workers. Local evidence
is in `Build/Profiling/Tracy/DurinGame-sandbox-startup-20261228-200729.tracy`
and `Build/Stage6/20261228-200729-game.txt`. GrayboxStage15 spent 974.83 ms
in loading assets, 7.93 ms in scene registration and 9.16 ms from BeginPlay
to commit. These are elapsed phases in one run. Inspect GameThread spans
separately for stalls and measure first presentation at the host.

[UE 5.8 package loading](Archive/2026-12/UE58PackageLoadingArchitecture.md#stage-5-budget-owner-work-and-isolate-publication-effects)
owns decode, scheduling, publication and retry. The canceled
[Bistro comparison](Archive/2026-12/UnifiedPackageLoadingArchitecture.md#bistro-acceptance-protocol)
provides no Release timing evidence.
[Level lifecycle](../Roadmaps/LevelLifecycleAndRuntimeContracts.md#milestones)
owns gameplay bootstrap and travel policy. [Game export](GameExportPipeline.md)
owns deployment. This plan checks their observable effects in a running host.

## Goal

A requested project and scene either reach the correct visible frame or
report a specific failure. Interactive recovery must preserve the user's
document where supported. Automation must never count a recovered shell,
stale frame or unrelated window as successful scene startup.

## Implementation Stages

### Stage 0: Define startup ownership and readiness

- [x] Trace host admission, scene change and presentation. The source audit
  below supersedes the original flow description and fixed frame rate assumptions.

### Stage 1: Repair loading contracts and failure isolation

- [x] Verify enum and bool storage, deferred-GC retry and retirement of failed
  generations. Historical Win64 Debug results were 207/207 AssetPackageTests
  and 6/6 MaterialCookTests. Sandbox and RoadWeaver each ran 60 ticks.
  See `Build/EditorStartupDiagnosis/stage1-packages.xml` and
  `stage1-material-cook.xml`. The [asset migration](Archive/2026-11/UEAlignedAssetManagement.md#current-status)
  subsequently closed the stale Sandbox schema issue. Earlier diagnostics
  remain in this file's history at `636cfd7ac`.

### Stage 2: Verify project admission and partial initialization

[Launch](../../Engine/Source/Runtime/Launch/Private/EngineLoop.cpp) calls
`Start` after initialization. [Editor](../../Engine/Source/Editor/DurinEd/Private/Editor/EditorEngine.cpp)
creates the shell in Init and initializes the workspace in Start. Host
readiness can precede default map completion. The December 18 Win64 Debug
checks covered successful startup and missing required material failure
(`Build/NativeTestResults/engine-init.xml` and `engine-start.xml`).

- [ ] Exercise Browser, explicit and restored projects, relaunch, missing,
  invalid and already-owned projects. Check provider order, catalog and
  module failures, recovery and exactly-once partial teardown including
  window or RHI failure. Verify process exit codes independently of UI.

### Stage 3: Verify host progress and responsiveness

[Frame policy](../../Engine/Source/Runtime/Launch/Private/EngineFramePhases.h)
uses configurable foreground and background limits, profiler state and
startup/minimized throttling. During map changes Launch shares a deadline
between async loading and asset compilation. GameThread task draining and
`TickMapChange` can extend the frame beyond that deadline.

- [ ] Measure task draining, save polling, compilation, proxy progress and
  map registration separately. Check progress without ordinary World ticks.
  Exercise modal reentry, minimize/restore, focus and profiler changes,
  startup commands and bounded automation ticks. Reject nested startup loops.
- [ ] Trace new thumbnail admissions during async loading.
  [MainFrame](../../Engine/Source/Editor/MainFrame/Private/MainFrameModule.cpp)
  passes `bRunTools` to the [pool](../../Engine/Source/Editor/DurinEd/Private/Thumbnail/AssetThumbnailPool.cpp).
  Editor guards synchronous operations with `bLoadingEditorMap`. This alone
  does not establish deferral throughout a pending request. Distinguish new
  work from draining uploads. Check preview failure isolation, hidden and
  clipped view demand and steady desktop load with optional tools on and off.

### Stage 4: Verify scene changes and recovery

[Map changes](../../Engine/Source/Runtime/Engine/Private/Engine/MapChangeHandler.cpp)
accept cancellation in preflight and during asset loading with an editor
handoff. [Level operations](../../Engine/Source/Editor/LevelEditor/Private/Lifecycle/LevelOperations.cpp)
own dirty document decisions. Game publishes a World before initialization,
startup level preparation and play. Publication alone cannot prove success.

- [ ] Exercise empty documents, default and subsequent opens, dirty changes
  while loading, stale callbacks, cancellation before handoff and rejection
  after the cutoff. Check transaction state, active World consumers, retry
  after corrupt dependencies and source document recovery.
- [ ] Exercise authored and cooked Game, startup level failure, content
  created by BeginPlay and replacement before first presentation. Check
  exactly-once play and retirement. Close during every pending phase and
  drain accepted worker and render work without late publication.

### Stage 5: Verify the first visible frame

[Game automation](../../Engine/Source/Runtime/Launch/Private/ApplicationRunner.cpp)
checks the initial map identity. Editor also checks window presentation.
Both use [viewport output receipts](../../Engine/Source/Runtime/Engine/Private/Client/SceneViewport.cpp).

- [ ] Verify pending, failed and successful output with cold and warm caches,
  resize, camera, feature, material and device changes and two views. Trace
  one logical preparation per actual view request, bounded retention and
  scoped invalidation. Check component gates, tools, thumbnails and hit
  proxies. Exclude render-thread compile joins and stale composition receipts.

### Stage 6: Qualify the complete flow

- [ ] Combine Stages 2–5 with a large asset closure and deferred-GC retry.
  Measure startup phases, shell and scene presentation, cancellation latency,
  longest uninterrupted owner steps and steady frame median/P95/P99. Match
  scene, view, extent, cache and instrumentation under the
  [quiet-lane rules](../Development/Build/NativeTestQualification.md#performance-qualification-and-concurrent-agents).
  Establish responsiveness targets from a current baseline before claiming
  improvement. Split World registration only at safe, pinned boundaries.
- [ ] Reconcile [runtime lifecycle](../Runtime/Application/RuntimeLifecycle.md),
  [load preparation](../Runtime/Rendering/Pipeline/LoadPreparation.md) and
  affected editor contracts. Remove any superseded bootstrap paths found.
  Record revisions, evidence and platform gaps before completion.

## Acceptance And Validation

Follow [build selection](../Agents/BuildAndRun.md) and
[test selection and reuse](../Agents/Testing.md). Start with the affected
Launch, frame phase, World, viewport and editor tests. For final integration
require an incremental Editor `all` build because Launch, object lifetime,
Engine, rendering and Editor participate. Build Game and exercise cooked
startup for shared or Game changes. Require Windows Vulkan and qualify Metal
on macOS before claiming cross-platform completion.

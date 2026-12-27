# CPU Profiling

Durin includes Tracy CPU instrumentation by default in Debug and Release builds
of Editor and Game. Game Shipping builds exclude Tracy at compile and link time.
There is no separate profiling preset or output directory.

## Startup And Load Diagnostics

Normal editor startup emits one `Ready` summary with first-presentation and host
service-readiness times. Document loading uses ordinary map-change and object-load
diagnostics; Level controllers carry no process-startup timing milestones.
Presentation does not gate editor service readiness. Detailed startup milestones,
map-change messages, object-load phase/work statistics, and DDC bucket messages
require an explicit process flag:

```powershell
.\DevTool.bat run --project Sandbox/Sandbox.dproject -- --startup-diagnostics --exit-after-ticks=3
```

The flag enables collection independently of Tracy and log verbosity. Trace/Debug
sink thresholds still apply to detailed output. Object-load reports are buffered
on the owner thread and emitted only for applications taking at least 16 ms;
the flag remains active for later loads in the same process.

Without the flag, only the process-entry, first-presentation and host-ready
milestones read the startup clock. Detailed object-load sessions do not read
clocks, retain package statistics, or aggregate bindings and override-validation
work. Existing scheduler budgets, UI progress, cache service counters and RHI
lifetime statistics retain their functional owners; this flag does not disable
them. DDC retains its one-line shutdown summary.

CPU zones remain available through Tracy's on-demand capture. Package decode,
live application, component validation/PostLoad, RHI serial waits and native
pipeline compilation use stable zones. Duplicate textual asset/package timing,
PostCommit spans, candidate-view stage timers, and per-request pending/yield
messages are not retained. Diagnostics never control readiness or scheduling.

## Preparation And Presets

Configure and build automatically prepare the pinned Tracy `v0.14.1` client
source when instrumentation is enabled. Main-checkout `DevTool setup` installs
the matching host tools on Windows and macOS by default. CI and build-only environments
can use `setup --skip-development-tools`; configure/build do not install these
tools. Existing workspaces can install or repair them explicitly:

```powershell
.\DevTool.bat dependency prepare tracy tracy-tools
```

On macOS, use `./DevTool dependency prepare tracy tracy-tools`.

Use the ordinary Release builds for representative performance captures:

```powershell
.\DevTool.bat build --preset Win64-Release-DurinEditor all
.\DevTool.bat build --preset Win64-Release-DurinGame all
```

`DURIN_ENABLE_TRACY=AUTO` is the default and enables instrumentation for every
non-Shipping configuration. Advanced builds can explicitly set it to `OFF` for
an uninstrumented baseline or `ON` to enable it. Shipping rejects `ON` during
configuration. Registered presets explicitly select `AUTO`, so reconfiguration
also updates older build trees that cached the former `OFF` default; apply
explicit overrides on the configure command. Client DLLs live alongside the
selected runtime in the ordinary Debug or Release output directory. Host tools
are not required to run an instrumented application.

The client is configured for on-demand, localhost-only capture. Capturing is
optional at runtime. The repository-managed profiler and capture tool always
match the pinned Tracy `v0.14.1` client.

## Editor Tool Workflow

Setup installs the matching Tracy host tools beneath
`Engine/External/Packages/tracy-tools/0.14.1/<Platform>/`. On macOS the profiler
is the official `tracy-profiler.app` bundle. To install or repair the tools
without rerunning setup:

```powershell
.\DevTool.bat dependency prepare tracy tracy-tools
```

Use the editor Console Toolset commands (help and completion are available):

```text
editor.tracy/status
editor.tracy/launch
editor.tracy/open_capture --path "D:/Capture Files/frame.tracy"
```

`status` reports expected/client versions, managed paths, missing files, repair
commands and current connection readiness. Missing tools are
reported as successful status data with `available: false`. The tool package and
profiler paths come from `tracy-tools.json` (`source_dirs_by_platform` and the
platform's `profiler_path`); C++ does not hard-code an installation version.

`launch` starts the managed profiler for this editor. `open_capture` requires an
explicit existing `.tracy` path and launches the matching profiler without a file
dialog.
These actions have external effects and are not automatically retried. The tools
do not declare external exposure; they are available to Console and native calls.
There is no separate Profiling menu or status window.

Both Debug and Release builds support capture by default. `editor.tracy/launch`
passes `-a 127.0.0.1 -p <actual-port>` to the matching profiler; it does not
assume port 8086 or select a different Editor/Game process. The action fails
with a reason when this Editor was built without Tracy, its listener is not ready
(or failed to bind), or a profiler/capture tool is already connected.
`editor.tracy/status` reports the local endpoint or connection diagnostic. Opening
saved captures remains available independently of this Editor's client state.
Launching the process requests a connection; it does not claim the handshake
succeeded. To inspect a separate Game, launch the managed profiler independently
and select that Game through Tracy discovery.

In Editor Settings > Display, background frame-rate reduction defaults to 30 FPS
and can be disabled or assigned a different maximum. A connected Tracy profiler
or capture tool automatically suspends this focus-based reduction; disconnecting
restores it. The normal user frame-rate limit and VSync still apply during capture.
When all editor windows are minimized, the 5 FPS limit remains active even while
Tracy is connected. Keep an editor window visible for representative captures.

If the managed tools are missing, malformed, or version-mismatched, actions that
need the profiler return a failure with the status reason. A launch failure
reports the resolved executable, readable platform error, expected version, and
repair command. Once launched, the profiler is not owned by Editor shutdown, so
an interactive profiler with an unsaved capture remains open.

## Process Identity And Ports

Profiling processes publish a Tracy program name in this format:

```text
<RuntimeVariant> | <ProjectName-or-No Project> | PID <ProcessId>
```

For example, two Editors opening Sandbox appear as
`DurinEditor | Sandbox | PID 15584` and
`DurinEditor | Sandbox | PID 10848`. The PID is the final discriminator when
runtime variant and project are otherwise identical. An Editor that selects a
project without relaunching republishes the identity with the selected project.

Durin does not set `TRACY_PORT`. With no developer override, Tracy searches
ports 8086 through 8105 and advertises the selected data port through discovery.
The build-local client bridge publishes the successfully bound port through an
atomic value in the shared Tracy runtime, and clears it when the worker exits.
Core exposes only the enabled/connected state and port to Editor; no Tracy types
cross the engine API. Prepared upstream source remains unchanged, and configure
fails if the pinned source no longer matches the bridge patch. This preserves
automatic port search and explicit overrides for one-click connection.
Use the discovered port instead of assuming every process is on 8086. An
explicit `TRACY_PORT` remains a developer-owned override and disables the
automatic search for that process. Profiling runtimes log the override at Debug
level, and `editor.tracy/status` includes it in its diagnostics. Two processes that inherit the same
fixed port remain alive, but only the first can listen; remove the override or
give each process a distinct value.

## Command-Line Capture

Use Tracy discovery to identify the target label and its advertised port, then
run the managed capture tool from the workspace root. Capture names use
`<runtime>-<workload>-<scenario>-<yyyyMMdd-HHmmss>.tracy` so repeated evidence
sorts chronologically and does not silently replace an earlier run:

```powershell
$CaptureDirectory = "Build\Profiling\Tracy"
New-Item -ItemType Directory -Path $CaptureDirectory -Force | Out-Null
$Timestamp = Get-Date -Format 'yyyyMMdd-HHmmss'
$CapturePath = Join-Path $CaptureDirectory "DurinEditor-task-owner-normal-$Timestamp.tracy"

Engine\External\Packages\tracy-tools\0.14.1\Win64\tracy-capture.exe `
  -a 127.0.0.1 `
  -p <discovered-port> `
  -o $CapturePath `
  -s 10
```

`-s` stops the capture after the specified number of seconds. Omit it for an
interactive capture and stop the tool with Ctrl+C. Keep runtime, workload, and
scenario labels short, stable, lowercase, and free of per-request identity; for
example, `DurinEditor-task-owner-saturated-20260807-172812.tracy`. The timestamp
uses local time and Windows-safe characters. The command intentionally omits
`-f`, so an existing path is an error instead of being overwritten. Add `-f`
only when replacement of one explicitly selected capture is intended. The
capture directory is ignored by Git.

On-demand clients remain available after a capture disconnects, allowing
another profiler or capture process to reconnect without restarting Editor or
Game. The prepared upstream source remains unchanged.

If a connection fails:

1. Confirm the target has Tracy enabled and is still running.
2. Select the port advertised for that exact runtime, project, and PID rather
   than assuming 8086.
3. Remove a shared `TRACY_PORT` override or assign unique fixed ports.
4. Run
   `.\DevTool.bat dependency prepare tracy tracy-tools`
   if tool status reports a missing or mismatched installation.

## Asset production baselines

Use the Release editor preset and a single positional case filter per
[native test invocation](NativeTests.md#parameter-contract). Set
`DURIN_ASSET_BASELINE=1` in the test process environment for the full size
sweep. For phase attribution set it to `trace` instead and attach the managed
capture tool to that test PID within 30 seconds. The wait is outside the sample.
For the package case, set it to `tick` to measure interactive Save All
with automatic confirmation and a tight GameThread pump. Compare initial
selection, worst tick including task dispatch and wall time separately.
This mode excludes rendering and real frame pacing.
Unset the variable after the run. Keep disconnected timings separate.

| Target and case | Workload |
| --- | --- |
| `AssetPackageTests FPackageAssetTests.EditorBatchSavesSharedDependenciesAndResaves` | Dirty content packages sharing one dependency, no renderer. Ordinary coverage uses 10 packages. The sweep adds 100, 500 and 2,000 in the same process, with separate paths per size. Each size has first write, edited resave and mixed resave with a 256 KiB string every 100 packages. The 10-package sweep also delays one leaf's save listener by 20 ms. |
| `SceneImportTests FSceneImportTests.PreparedOutputsKeepPreviewIdentitiesAndReportProgress` | Prepared glTF import with automatic persistence. Tick time includes task pumping and compilation. The compilation sample sums ticks entered in that phase and can include transitions. |
| `ThumbnailVulkanTests FEditorThumbnailVulkanTests.MeshBatchSavesWithoutWaitingForPreviews` | Ten tetrahedra saved through Engine, then twice through the editor. Between the cold and cached editor saves, the separate `pool` pass renders and reads back the meshes, reporting cache writes and skips. Cached means display-ready. P0 generated images inside the cold save. Follow [GPU timing guidance](NativeTestQualification.md#performance-qualification-and-concurrent-agents). |

After each successful run preserve `Testing/Temporary/LastTest.log` from
the preset build directory before another CTest invocation overwrites it.
Look for `[AssetBatch]`, `[AssetScene]` and `[AssetPreview]`. JUnit can truncate
successful output. Keep logs, captures and `tracy-csvexport -u` event CSV
under ignored build output. Group intervals by start and end time within
`Editor.Save.Batch`. Its duration measures the synchronous caller stall.

`Package.Save.Prepare` includes `Capture` and `Encode`. Its bytes field is
detached main plus bulk size per operation. `Stage` includes writing and
checking temporary files. `Commit` includes callbacks and finalization.
`Catalog` measures metadata publication through notification return.
`Admit` samples unfinished operations and their submitted sizes separately
from charged slots and bytes awaiting host retirement. These are accounting
values, not heap residency. Historical P0 and P1 traces nest
`Thumbnail.Save.Generate` inside `Thumbnail.Save.Prepare`. P2 retires both
zones. Check draw and readback counters around saves and measure the pool
pass separately. P4 emits one `Scene.Import.BuildProduct` per detached product.
Compilation and building can overlap. Compiling-phase tick totals measure host
work observed with outstanding materials. `Scene.Import.Publish` now covers a
single output and includes destination checks and
`Package.PublishNew` registration. Fresh import should show zero reference scans. `ObjectGraph.Scan` counts reference scans, excluding separate
pinning and retirement walks. Never add nested intervals to their parents.

## RenderTracing

Use Tracy for CPU zones, waits and engine frames. For RDG and RHI dependency
questions the native Vulkan fixture also writes a bounded structural trace.
It works independently of the Tracy connection and build option. Shipping
compiles it out. Run from the checkout root in a fresh PowerShell session.

```powershell
$ErrorActionPreference = 'Stop'
$directory = Join-Path 'Build/RenderTracing' (Get-Date -Format 'yyyyMMdd-HHmmss')
$env:DURIN_RENDER_TRACE_DIR = (New-Item -ItemType Directory -Path $directory).FullName
$env:DURIN_PROFILE_GBUFFER_TRANSLATION = 'trace'
try {
    .\DevTool.bat test MaterialRenderingVulkanTests FMaterialCustomDataVulkanTests.StableInstancesMatchDynamicMaterialsAcrossPassesAndGPUGrouping --preset Win64-Release-DurinEditor --report
    if ($LASTEXITCODE) { throw $LASTEXITCODE }
    python Engine/Tests/Native/EngineTests/Scripts/SummarizeTranslation.py $directory
    if ($LASTEXITCODE) { throw $LASTEXITCODE }
} finally {
    Remove-Item Env:DURIN_RENDER_TRACE_DIR, Env:DURIN_PROFILE_GBUFFER_TRANSLATION
}
```

`calls.csv` contains whole-call times and independent probe values. Within
each round, variant 0/1 means inactive/inactive for noise, inactive/active
for overhead, forced serial/automatic for paired, default/one list per
chain for split and two renders/first-ready only for firstReady. The
overhead arm excludes file output. The last three trials write `render.drt`
after drain. Keep both inputs together. The reader writes `summary.csv`
and `chains.csv`. Times in these files use nanoseconds. The console reports
trial, variant, samples, median and p95 in milliseconds.

With `DURIN_RENDER_TRACE_DIR` set to an existing directory, the Vulkan
integration case `FVulkanCompletionIntegrationTests.CrossBatchProducerResolutionAndRecovery`
writes `submission.drt` there. Pass that file directly to
`Engine/Tests/Native/EngineTests/Scripts/SummarizeTranslation.py`. The
RHISubmission channel emits `NativeQueueDepth` (DRT1 tag 45) with physical
queue index, parked depth and abandonment flag. Within one writer stream,
positive depth opens or extends a stall. Zero closes it on wake or abandonment.
The decoder reports `PeakParked` for the deepest individual FIFO and
`QueueParkedNs` summed across stalls, plus `QueueWakes` and `QueueAbandons`.
Overlapping stalls count separately. Captures with this tag require the
updated decoder. Existing traces remain readable.

Select one call, then join graph ordinal and pass to list, run, chain and
submission. A shared recorder can serve multiple passes. Child links use
the enclosing pass on that producer. Split codes 0, 1 and 2 mean first,
forced and budget. Count each chain once. Enqueue, readiness, signal and
job start refer to the first nonempty slice. Replay is per list. A signal
just before trigger bounds the mutation wait. Later delay can include
other prerequisites and scheduling. A pending owner task can itself be
waiting on the previous collection. Zero denotes an absent link. Do not
sum concurrent intervals or equate logical closes with native submits.

For focused tests select an `EChannel` mask at `FCapture::Start` between
drained calls. Stop before export or reuse. DRT1 stores little-endian
monotonic nanoseconds, call ID, mask, loss and length-prefixed per-writer
streams. Pass a single file to inspect a channel subset. Only complete,
loss-free captures support dependency analysis. With the output directory
set, `RHICommandListTests` also emits `channels.drt` and `held.drt` for
the RDG-only and deliberately blocked buffer controls.

The fixture also records one unmeasured first-ready render with an RDG
snapshot. Keep `states.drt` and `states.csv` together in the fresh run
directory. The former associates each ordinary texture batch with its
actual source list after queue and split filtering. The latter stores
scheduled pass indices, graph-local resource IDs, access masks and ranges.
For a batch, before and after are the source and destination masks. For a
use, they are the declared access and pass-managed result, if present.

The reader joins this pair into `conflicts.csv`. For each primary consumer,
`effect` identifies the chain prerequisite. For a `Texture` gate,
`source_list` owns the mutation fence. For a `Boundary` the reader verifies
the previous replay dependency and finds the barrier list by graph and
scheduled pass. When the pass records its own barrier, `source_list` equals
`consumer_list` and the chain prerequisite may belong to earlier work.
For shared primaries, the reader compares each pass with its own prologue.
In `chains.csv` each pass has a row, so count distinct list IDs per call
when totaling lists or commands. Sharing a list does not imply a CPU dependency.
`last` marks the final RDG texture batch on the identified list.
`overlaps` requires matching resource ID and intersecting aspects, mips
and array layers. Inspect earlier batches on that list too. A hit checks
the requested access against the destination mask. This comparison covers
graph declarations only. It cannot prove physical alias independence,
GPU stalls or whether CPU serialization is necessary. A partial batch
fails this audit because the snapshot alone cannot identify filtered entries.

## Instrumentation Surface

Repository C++ call sites include `Profiling/Profiling.h`, not Tracy headers.
The supported operations are:

- `DURIN_PROFILE_CPU_ZONE()`
- `DURIN_PROFILE_CPU_ZONE_NAMED("Stable.Name")`
- `DURIN_PROFILE_CPU_ZONE_TEXT(Text)` attaches bounded text to the current zone;
  its argument is evaluated only while that zone is active.
- `DURIN_PROFILE_FRAME_MARK()`
- `DURIN_PROFILE_THREAD(Name)`
- `DURIN_PROFILE_PROGRAM_IDENTITY(RuntimeVariant, ProjectName, ProcessId)`

Zone names use bounded, stable strings that describe an owned operation, such as
`EngineLoop.GameLogic` or `QueuedTask.Execute`. Do not include asset paths,
object names, task ids, or other unbounded per-item data in zone names.

### Permanent CPU zone granularity

Keep zones that answer where a frame spends time or why work cannot proceed.
Review how often a site runs across all views, shadow cascades and workers.
Even a short zone emits a begin and end event while connected.

- Trace frame stages, view preparation, RDG passes, parallel pass sets, RHI
  batches, queue submissions and presentation. Keep waits and fences visible
  so a gap in one thread can be matched to work on another.
- Use a single enclosing zone for a loop over primitives, mesh batches, draws,
  compute dispatches, bindings, barriers, descriptors or uniform buffers.
  Use existing aggregate statistics for counts, misses and reuse. Avoid
  adding a per-item zone or formatting text on each iteration.
- Add a nested zone only when it distinguishes independently useful work.
  Keep names stable and attach bounded context once at the enclosing scope.
  Put profiling-only formatting inside `DURIN_PROFILE_CPU_ZONE_TEXT` so it
  is skipped when disconnected. Active text still requires a copy.
- For a specific hot function, use a sampling profiler or a temporary probe
  and remove the probe after investigation. To measure capture overhead,
  compare warmed runs of the same build and scene with capture disconnected
  and connected. Use independent frame timings and record the zone count per
  frame. Event counts alone cannot establish a frame-time improvement.

### Renderer and RDG captures

Renderer view zones separate visibility, mesh collection, preparation,
material resolution, sorting, and draw recording. Mesh view
zone text reports candidate and prepared draw counts and the shadow route.
`RDG.Compile` reports declared pass and resource counts, with child zones for
validation, range tracking, hazard dependencies, culling, and execution planning.
`RDG.RecordPass` attaches the pass name once (up to 128 bytes).
`RDG.PreparePassResources` covers backings, views and uniform buffers together.
`RDG.Allocator.MakeRoom` reports requested and retained bytes on a pool miss.
`RDG.Allocator.Evict` reports removed entries and remaining retained bytes.
`RHI.DeleteResourceBatch` counts resources drained from the global deferred
deletion queue, including resources released outside RDG.
`RDG.DispatchRecordedBatches` records the zero-based batch index, accumulated
batch count and reason (`first`, `lists`, `hint`, `limit` or `final`).
`RHI.Dispatch` marks execution of a ready range and reports its input list
count. One RDG dispatch can produce several ranges.
Counts describe each invocation. Multiple views can prepare the same
primitive repeatedly.

### Profiling adapter and UI captures

When `DURIN_WITH_TRACY=0`, these macros do not require Tracy headers or symbols
and do not evaluate their profiling-only arguments. Tracy types must not appear
in Durin function signatures, reflected declarations, or public data contracts.
Repository call sites do not invoke `TracySetProgramName` directly. Core's
profiling adapter formats and retains program-name storage because Tracy may
consume the supplied character pointer asynchronously.

The main-thread UI path is split into `EngineLoop.UIFrameBuild`,
`EngineLoop.SceneSubmission`, `EngineLoop.UISubmission`, and
`EngineLoop.RenderSyncWait`. UI frame construction contains
`MonaImGui.PlatformNewFrame`, `MonaImGui.NewFrame`, and `Mona.DrawWindows`;
window drawing includes `LevelEditor.DrawWorkspace`, its SceneViewport,
WorldOutliner and Details zones, and `ContentBrowser.PrepareForDraw` and
`ContentBrowser.HostPresenters`. UI submission separates draw-data finalization,
main-viewport submission, platform-window updates, and platform-window submission
under `MonaImGui.*`. These are CPU elapsed-time zones; frame synchronization may
include downstream backlog. There is no separate UI tick phase.

ImGui RHI instrumentation separates main-thread `MonaImGui.RHI.PrepareViewport`,
`SnapshotDrawData`, `EnqueueViewport`, and `PrepareTextures` work from render-thread
`RenderViewport`, `BeginViewport`, `GetBackBuffer`, `RenderDrawData`, and
`EndViewport` recording. All shortened names here have the `MonaImGui.RHI.` prefix.
`UpdateBuffers` contains `GrowVertexBuffer` / `GrowIndexBuffer`, `LockBuffers`,
`CopyBuffers`, and `UnlockBuffers`; its zone text reports required upload bytes and
existing buffer capacities. `ProjectionUniform`, `SetupRenderState`, and
`DrawCommands` isolate state preparation and draw recording. Draw-command zone
text reports submitted draws, clipped commands, callbacks, and vertex/index
counts per viewport invocation; snapshot text also identifies the viewport.
`UpdateTexture` and `WaitTextureUpload` expose conditional atlas updates and their
explicit render-thread flush waits. Draw-command text also reports common-state setup,
scissor-update, and texture-bind counts. Common state is set once per pass and
restored after user callbacks; ResetRenderState callbacks restore it immediately.
Clipped commands are rejected before restoring or binding state, and unchanged
scissor/texture bindings are reused within the pass. Callback invalidation resets
both binding caches. No state is cached across passes or frames. Buffer growth
retains approximately 50% headroom, with minimum capacities of 64 KiB for vertices
and 16 KiB for indices, rounded to element sizes and saturated at the RHI byte-size
limit. Each in-flight buffer retains its capacity without automatic shrinking.
Only required bytes are uploaded; grow-zone text reports required and allocated
capacity bytes.

Dynamic discard writes do not collect per-write profiling snapshots, format
per-write text, or publish cumulative upload plots. Pool diagnostic APIs remain
available for explicit inspection; normal acquisition still checks reference
ownership and GPU retirement metadata.

`MonaImGui.RHI.SampledViewportRingCapacityBytes` and
`SampledViewportRequestedBytes` describe the last viewport invocation;
`RenderViewport` text adds viewport identity, frame-slot count, and vertex/index
byte counts. Ring capacity is the logical sum across ImGui's two frame slots;
this excludes the shared Vulkan page capacity. With both slots
allocated at minimum capacity, a viewport retains approximately 160 KiB of
original fallback buffers; the device initially adds one shared 64 KiB page,
then grows it on demand within the page-count and byte limits. Page capacity
is shared across viewports rather than multiplied by every logical buffer.
These are capacity calculations, not measured performance results.

RHI-thread `RHI.Commands.Replay` reports recorded command counts and
`RHI.SubmitCommands` measures backend submission, alongside existing Vulkan
submission/acquire/present/wait zones. These are CPU measurements, not GPU
execution timestamps. For Details comparisons, keep scene, window layout,
viewport count, and capture settings fixed, warm up glyph uploads and buffer
growth, then compare open/closed steady frames on each thread. Parent timings
include their nested zones; invocation counts are not frame-wide totals.

### Vulkan Capture Detail

Ordinary Vulkan captures retain frame preparation, RHI batch replay, native
submission, blocking fence waits, image acquisition and presentation.
Inspect descriptor snapshot hits, misses and native creations through the
backend pipeline cache statistics. Render-pass boundaries, barriers, compute
dispatches and descriptor writes contribute to their enclosing CPU zones.
Use GPU timestamps to measure device execution.

### Task Execution

A task opens the `Task.Execute` CPU zone after it claims execution and releases
the scheduler and queue locks. Use these zones to inspect overlapping task execution.
Use `GetWorkerQueueDepth()` for queued deliveries and `GetTrackedTaskCount()`
for registered graph tasks. `GetTrackedTaskCount(Target)` reports one
executor's current node count, including tasks waiting for prerequisites.

## Runtime Ownership

Instrumented builds produce one shared `TracyClient.dll` in the selected runtime
variant directory. Every instrumented module links that same process-wide
runtime. Shipping outputs contain no Tracy runtime.

The client uses manual lifetime management. `Profiling::FProcessSession` in the
application, asset-tool, and native-test entry points starts the shared client
after process static initialization and stops it after accepted work drains.
Each process declares exactly one non-nested guard before its instrumented
scopes and drains instrumented work before the guard is destroyed. The guard
directly starts and stops Tracy without reference counting or synchronization.
Instrumentation is inactive before startup and after shutdown, so library
constructors and destructors cannot implicitly start profiler workers. This also
prevents startup-time network discovery from loading system libraries concurrently
with the process loader's final startup publication.

The initial integration covers CPU frame, thread, task, renderer, and asset
boundaries. GPU, allocation, lock, frame-image, sampling, and call-stack
instrumentation remain outside this workflow.

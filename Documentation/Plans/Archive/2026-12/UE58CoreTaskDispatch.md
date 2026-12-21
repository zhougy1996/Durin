# UE 5.8 Core Task Dispatch Alignment Plan

Summary: Align task readiness, named-thread dispatch, waits and pipe launch with UE 5.8 Core Tasks, then retire superseded Durin dispatch paths.

Last reviewed: 2026-12-21

Status: Archived
Completed: 2026-12-21

## Current Status

The final audit covers Engine and Sandbox in `Durin.dworkspace`. The current
[CPU task system](../../../Runtime/Core/TaskSystem.md) and
[render graph](../../../Runtime/Rendering/Pipeline/RenderGraph.md) describe shipped behavior.
All stages passed against `7111a9b75` plus this change on 2026-12-21.
The workspace build, 16 native targets and bounded startup and shutdown passed.
Five filesystem fixture skips are detailed in Stage 4.

## Goal

Use UE 5.8 Core Tasks as the implementation reference. In the local UE checkout, start at `Runtime/Core/Public/Tasks/{Task.h,TaskPrivate.h,Pipe.h}` and `Runtime/Core/Private/Tasks/TaskPrivate.cpp` under `Engine/Source`. Trace `FTaskBase::TryUnlock`, `Schedule`, `TranslatePriority` and `TryWaitOnNamedThread`. Compare the corresponding Durin [scheduler](../../../../Engine/Source/Runtime/Core/Private/Tasks/TaskPrivate.cpp), [launch overloads](../../../../Engine/Source/Runtime/Core/Public/Tasks/Task.h) and [pipe](../../../../Engine/Source/Runtime/Core/Public/Tasks/Pipe.h).

| Boundary | Current Durin behavior | Selected outcome |
| --- | --- | --- |
| Task graph | A task tracks prerequisite, pipe and nested completion edges. | Keep a single node and completion identity from launch through terminal publication. Resolve prerequisites, acquire the pipe predecessor when applicable, then dispatch the eligible node. |
| Execution destination | Worker and blocking-I/O pools, render-local queue and game executor are selected in several scheduler paths. | Follow UE's ready-node split between worker scheduling and named-thread dispatch. Map Game, Render and RHI targets, main/local queues and normal/high task priority at one boundary. Preserve worker scheduling behind its existing execution entry point. |
| Public launch | Ordinary tasks and pipe items accept one `ETaskPriority`. | Resolve the public schedule once into queue, priority and inline execution. Keep local queues internal. Add Render and RHI schedules with their main owners. |
| Serial execution | A ready task joins its pipe after its explicit dependencies resolve. | Preserve UE Core pipe semantics. A ready B can pass an earlier A still waiting on X. Once A holds the pipe, its successor waits for A's full completion, including nested work. |
| Host ownership | Launch pumps deferred work, RenderCore owns a local queue lifecycle, and RHI owns a submission FIFO. | Hosts attach, service and detach the Core named queues on the owning threads. Keep host-phase publication, blocking I/O and command submission contracts explicit at their owners. Remove duplicate CPU-task queues and wait loops as their final users migrate. |

The parity target here is CPU task dispatch. UE's RHI-private strict-FIFO task pipe, GPU submission ordering and worker-pool performance tuning have separate acceptance criteria outside this plan.

## Stage 0 implementation baseline

The reference build is promoted UE 5.8.0, branch ++UE5+Release-5.8, CL 53629095. In Core, FTaskBase::TryUnlock resolves the pipe edge and executes Inline on the unlocking thread, subject to a racing execution claim. Schedule sends named work through TaskGraph and ordinary work to LowLevelTasks. TranslatePriority maps main/local and high/normal independently. FTaskGraphCompatibilityImplementation::ProcessThreadUntilRequestReturn services the selected named queue. A timed Wait uses WaitImpl and attempts targeted retraction within the deadline. UE untimed Wait chooses named support for same-owner targets or when TaskGraph.AlwaysWaitWithNamedThreadSupport is enabled. Durin follows the default same-owner condition. TryWaitOnNamedThread enters the queue loop only on a known named thread outside an existing processing loop. TryRetractAndExecute checks physical affinity and bounds recursion at 200.

| Consumer group | Migration and exit condition |
| --- | --- |
| Ordinary launches, typed results, events, limiter and ready-order pipes | Source-compatible. Keep one accepted node through result publication. Port explicit named launches in package persistence and cooked texture publication to Game main, and the mesh draw wait bridge to Render local. |
| AssetRegistry query publication and MainFrame asset compatibility audit | Deliver both on Game main. AssetRegistry serializes nested broadcasts and coalesces pending changes. MainFrame owns the terminal task through teardown and checks request serial, admission and cancellation at publication. Both support publication during a Game main wait. |
| PackagePersistence disk load/save staging, PackageResource reads, StreamableAsyncLoader, DerivedDataBuildScheduler I/O work and four thumbnail disk operations | Package and thumbnail work use the file I/O pool. DDC cache callbacks can wait for source file reads and use a separate DDC-owned pool. Callers bridge completion explicitly and drain accepted requests before teardown. DDC compute work stays on Worker. |
| Launch, StudioCubeGenerate, DurinAssetTool and SceneDirectImport | Attach or pump the named Game owner where currently required. Drain ready Game main work each frame and service local explicitly. Sandbox has no explicit target or pump migration in the scanned source and tests. |
| RenderCore and RHI | Bind physical owners for their active generation. For collapsed execution, resolve Render to registered Game and RHI to active Render or registered Game at admission. Reject missing owners before accepting work. Keep GPU serial and submission order at the RHI owner. |
| Diagnostics and tests | TaskRuntime executor storage, phase budgets, queue depths, TaskScheduler/TaskLifecycle/TaskPipe/Future and threading qualification cover Core. Package, DDC, asset, editor, render-resource and RHI fixture pumps exercise host behavior. Migrate diagnostic indices and fixture setup alongside their owners. |

The Stage 0 review found a worker-only submission assertion shared by pipes and limiters. Relax only the pipe restriction when named pipe support lands. A second review point was that the original implementation merged affinity and phase queues by sequence within priority. The initial Game owner preserved the frame budget and enqueue order across main/local before the single-queue pump migration.

## Implementation Stages

### Stage 0: Pin UE behavior and inventory consumers

- [x] Record the UE 5.8 build identifier and source symbols for worker dispatch, named priority mapping, inline execution, main/local queue service, targeted execution, timed waits and nested wait entry. Identify any platform or runtime-mode conditions before assigning expected behavior.
- [x] Inventory public calls, internal dispatch, queue pumps, wait bridges, diagnostics and tests across Engine, Sandbox and RoadWeaver from `Durin.dworkspace`. Classify callers as source-compatible, mechanical migration, or dependent on a host contract.
- [x] Give each use of `GameThreadDeferred` and `BlockingIO` a concrete destination. Trace phase-sensitive users such as AssetRegistry and MainFrame, and blocking work such as package persistence and DDC. Record how each destination delivers completion to the task graph, how it drains, and which old entry points can then be deleted.
- [x] Gate implementation on a reviewed mapping of current behavior to UE behavior or a named host obligation, including ownership when a dedicated named thread is absent. Record observable behavior changes and their affected consumers here.

### Stage 1: Route ready nodes through UE-style execution targets

- [x] Implement inline-unlock execution for ordinary launches. Windows MSVC `Win64-Debug-DurinEditor`, baseline 574db83db plus this change: `CoreConcurrencyTests` passed 342/342, including immediate execution, prerequisite release on another thread, typed result and nested completion. The affected selection also listed unrelated Core consumers. Broad consumer validation remains a Stage 4 gate.
- [x] Resolve launch options before admission. Route ready workers to the worker scheduler and ready named nodes to the selected owner queue. Game main and Render local support normal/high named priorities. Legacy Render local submissions keep their existing FIFO order.
- [x] Keep the accepted node in the owner queue and use the same removal path for ordinary service and targeted claims. The existing concurrent retraction, capture retirement, result publication and nested completion cases passed through this change.
- [x] On Windows MSVC `Win64-Debug-DurinEditor`, baseline 0e8059ae3 plus this change, `CoreConcurrencyTests` passed 344/344. New cases cover Game dispatch behind an unresolved gate with opposing worker priorities and Render local high/normal dispatch with a targeted claim ahead of ordinary service.

On the same inputs, `RenderContractTests FRenderResourceLifecycleTests.*` passed 27/27, covering the RenderCore owner loop, nested waits, ordered main commands and drain behind a Game prerequisite.

### Stage 2: Integrate named queues, waits and host lifetimes

- [x] Integrate Game local normal/high lanes with independent main/local wait subscriptions and a shared host-phase budget. The UE reference is `TryWaitOnNamedThread` with `GetCurrentThreadIfKnown()` defaulting to the main queue. Targeted retraction uses the node's actual queue. At that stage the frame pump ordered ready work across Game main, local and deferred by priority and enqueue sequence. On Windows MSVC `Win64-Debug-DurinEditor`, baseline 624c59afa plus this change, `CoreConcurrencyTests` passed 347/347. New cases verify main/local wait selection, nested pump exclusion, host budgets and release of an accepted dependency during shutdown across two scheduler generations.
- [x] Integrate Render main into the dedicated owner loop. Ready normal tasks share the command and fence FIFO. High-priority tasks and render-local work retain separate lanes. Named waits can execute tasks, with command execution confined to the main loop. Pin the owner generation at admission, close admission before drain and bind collapsed Render main to Game main when its executor is installed.
- [x] Complete RHI owner integration. Migrate host wakeups and wait bridges, exercise fallback and coordinate RHI queue service with the existing submission loop and fences before enabling named RHI task dispatch.
- [x] Attach Game to the shared named-thread owner, migrate AssetRegistry and MainFrame to Game main, and retire the phase-only executor and launch overloads.
- [x] Implement the Stage 0 wait matrix for targeted claims, main/local queues, timed and untimed waits, and nested waits. Preserve thread affinity and respect queue selection during nested waits.
- [x] Select one Game queue per pump as in UE ProcessThreadUntilIdle. Process ready entries until the selected queue is temporarily empty, including entries added while pumping. Frames select main, local processing is explicit, and shutdown services both queues. Remove the callback and elapsed-time pump limits from Core and its hosts. Game, Render and RHI share the explicit main/local task pump and return a single 64-bit processed-entry count. Ordered commands and fairness between host-loop queues retain their dedicated service paths.
- [x] Drive an eligible untimed single-task wait until a completion subsequent requests return on the caller's main queue. Keep deadline waits and nested targeted waits on their existing paths.
- [x] Keep target registration in the task wait layer. The named-thread return loop takes only a queue and wakes on arrivals there. Late local work requires an explicit local driver or claim.
- [x] Require producers to complete Render/RHI main and local tasks before closing owner admission. Fence ordered Render work and retire accepted RHI replay on its consumer. Diagnose pending named tasks at close and open a fresh generation on restart. Global scheduler shutdown continues to service accepted Game dependencies.
- [x] Retire the AssetRegistry query publication in asset runtime shutdown and the compatibility audit terminal publication in model shutdown or project change. Use targeted waits so unrelated Game work stays queued.
- [x] Gate on thread-identity and queue-order assertions, independent wakeups, nested waits, a dependency released during drain, and stop/restart across two generations. Verify existing submission fences and single-queue pump-to-idle behavior with the migrated owners.

The owner shutdown migration passed 40 render lifecycle cases, 13 RHI thread cases, 167 RHI command list cases, the Core concurrency suite and the bounded-tick normal shutdown characterization on Windows MSVC. Tests exercise unfinished owner tasks at close, explicit prerequisite completion, restart and unrelated Game work remaining queued.

The Game pump-to-idle migration passed the Windows MSVC workspace build, all 351 CoreConcurrencyTests, 13 AssetMetadataQueryTests, 44 package persistence cases and the bounded-tick normal shutdown characterization. Coverage includes main/local isolation across a 512-entry backlog and same-queue work added by a long-running callback.

The Game local change expanded the public per-executor diagnostic array. The workspace `all` build passed on the same Windows preset. `FAssetMetadataQueryTests.DeferredEventsPublishWithoutPollingAQueryRevision` passed with the shared frame pump.

Render main was validated on Windows MSVC `Win64-Debug-DurinEditor` against cd5a02137 plus this change. The workspace `all` build passed after extending the public executor diagnostics. `CoreConcurrencyTests` passed 348/348 and `RenderContractTests FRenderResourceLifecycleTests.*` passed 32/32. Five new cases cover command/fence ordering, main wait wakeups and local isolation, Game-to-Render pipe handoff, draining admission and fallback across restart. `FLaunchStartupCharacterizationTests.BoundedTickExitUsesNormalApplicationShutdown` passed in the characterization preset selection.

RHI integration and the shared main/local queue structure were validated against 76c30e43a plus this change on Windows MSVC `Win64-Debug-DurinEditor`. The workspace `all` build passed. CoreConcurrencyTests passed 348/348, the RenderContractTests render-resource lifecycle selection passed 36/36, RHIThreadTests passed 13/13 and RHICommandListTests passed 167/167. The bounded startup and normal shutdown characterization passed. New cases cover RHI main priority and serial order, local wait isolation, admission during drain and binding across dedicated, Render and Game generations.

Game owner unification was validated against ce47139fa plus this change on Windows MSVC `Win64-Debug-DurinEditor`. The workspace `all` build passed. CoreConcurrencyTests passed 348/348, AssetMetadataQueryTests 13/13, the editor audit selection 14/14, the render-resource lifecycle selection 36/36 and RHIThreadTests 13/13. Bounded startup and normal shutdown passed. The registry and audit cases exercise publication during a Game main wait before the next frame pump. That stage retained the earlier host API names until their Stage 3 migration.

The initial always-enabled named wait was validated against c6bced31a plus this change on Windows MSVC `Win64-Debug-DurinEditor`. CoreConcurrencyTests passed 348/348 and the RenderContractTests render-resource lifecycle selection passed 37/37. The latter covers all three attached owners waiting for an active worker, late main arrivals during an event wait, local isolation, nested claims and passive render fences. PackagePersistenceTests passed 45/45, RHIPipelineCreationTests 25/25, AssetMetadataQueryTests 13/13 and the editor audit selection 14/14. Bounded startup and normal shutdown passed. Render fences, package save staging/drain and pipeline compile shutdown use targeted waits to preserve their barrier or lock contracts.

The two-priority named queues and UE-default wait condition were validated against 703ab7f48 plus this change on Windows MSVC `Win64-Debug-DurinEditor`. The workspace `all` build passed with the two-element Game priority depth array. CoreConcurrencyTests passed 348/348, the RenderContractTests render-resource lifecycle selection 38/38, AssetMetadataQueryTests 13/13 and the editor audit selection 14/14. Bounded startup and normal shutdown passed. Coverage includes mixed Low/Normal FIFO across main/local, normalization on priority updates, same-owner waits and exclusion of unrelated main work for worker, event and foreign-owner waits.

The single-queue Game pump was validated against 688683f84 plus this change on Windows MSVC Win64-Debug-DurinEditor. The workspace all build, 349 CoreConcurrencyTests, 38 render-resource lifecycle cases and the two-tick normal shutdown characterization passed. Coverage includes isolation in both directions and a late local prerequisite releasing main work during shutdown across two generations.

The request-return wait was validated against 1efa63589 plus this change on Windows MSVC Win64-Debug-DurinEditor. All 350 CoreConcurrencyTests, 38 render-resource lifecycle cases and 13 RHIThreadTests passed. The queue-position regression covers a finite timeout before dispatch, normal-lane ordering around the return request and exclusion of the control entry from Game task diagnostics.

Against 9c87f3c9f plus the queue-only return loop, Windows MSVC Win64-Debug-DurinEditor passed 350 CoreConcurrencyTests, 38 render-resource lifecycle cases and 13 RHIThreadTests. The late-local regression observes the ready target pending from a main callback before explicitly claiming it.

### Stage 3: Expose parity through pipe launch and retire old paths

- [x] Expose ordinary task submission as `Tasks::Launch` and pipe submission as `FPipe::Launch`. Use one public schedule for ordinary tasks and pipe items. This Stage 3 API migration was brought forward before Render main integration to avoid growing the superseded extended-priority API. Explicit target callers now use schedules, private queue access or domain-specific deferred/I/O launch functions. Keep result handles and prerequisite composition usable by existing callers.
- [x] Share `EQueuedWorkPriority` between task nodes, fixed-executor APIs and the thread pool. Remove the duplicate priority enum and migrate callers and expose the combined `Tasks::ETaskPriority` through ordinary and pipe launches. Handle queries preserve the requested priority and return Unknown for work without a public launch choice. Named queues use their own High and Normal lanes.
- [x] Verify that ready B can pass A while A is waiting on an explicit prerequisite, and that a Render main pipe item waits for the preceding Game item's nested completion.
- [x] Verify a named RHI target with an external prerequisite as an ordinary CPU task.
- [x] Retire the Game deferred host API names, migrate frame and shutdown pumps and expose a direct Game admission query for producers.
- [x] Replace named queue scans for targeted retraction with node-owned execution claims. Verify single execution, capture retirement and accounting when the original queue entry is later consumed.
- [x] Evaluate using the regular executable node for return requests while allowing accepted waits to finish after external admission closes. Audit the Render local mesh-draw and package-resource wait callers before narrowing explicit queue-and-timeout support.
- [x] Move DDC cache operations to a dedicated cache I/O pool and retire the Tasks blocking-I/O launch API, executor, configuration and counters. Cache work keeps its own completion and priority handle.
- [x] Keep cache I/O scheduling private to DDC. Use the same default cache factory for asset families, build sessions and the default cache. Keep deterministic scheduler injection explicit.
- [x] Remove superseded target-specific dispatch branches, queue adapters and wait loops once their last users migrate. Audit all workspace projects for retired symbols and direct enqueue bypasses. Record any surviving host-owned queue, its purpose and its consumers.

The schedule migration was tested against 2a28249da plus this change on Windows MSVC `Win64-Debug-DurinEditor`. The workspace `all` build and all 348 CoreConcurrencyTests cases passed. The consumer selections passed 134 cases across package persistence, bulk reads, RHI admission, render resource lifecycle, deferred registry and editor publication, shader builds and saturated asset shutdown. TextureTests, TextureCookIntegrationTests, CoreConcurrencyQualificationTests and DynamicDllUnloadQualificationTests also compiled. The Core pipe regression covers a ready worker passing a gated Game item and an Inline successor observing the Game item's nested completion on the final unlocking thread. Render and RHI public schedules remain gated on their main queues in Stage 2.

On Windows MSVC Win64-Debug-DurinEditor, baseline 782bc1235 plus the public priority migration passed the workspace all build, 349 CoreConcurrencyTests, 108 DerivedDataBuildTests, 279 AssetPackageTests and the RenderContractTests RHI admission fallback case. AssetMetadataQueryTests, AsyncTaskPilotLifecycleTests, CoreConcurrencyQualificationTests, DynamicDllUnloadQualificationTests, EditorAssetWorkflowTests, PackagePersistenceTests, TextureCookIntegrationTests and TextureTests also compiled.

The Game host API migration was verified against 22c511ddb plus this change on Windows MSVC Win64-Debug-DurinEditor. The workspace all build passed. CoreConcurrencyTests (349), AssetMetadataQueryTests (13), PackagePersistenceTests (45), TextureTests (156) and the two-tick normal shutdown characterization (1) passed. Metal-only test callers were migrated in source on Windows.

Against 27bb8ed39 plus direct named-node claiming, the Windows MSVC Win64-Debug-DurinEditor workspace all build, 351 CoreConcurrencyTests, 38 render-resource lifecycle cases, 13 RHIThreadTests and the two-tick normal shutdown characterization passed. Coverage includes a claimed body with pending nested completion, capture retirement, result lifetime through dequeue, queue bytes and item budgets.

Named dequeue and retraction pass their pinned scheduler to the same execution entry point. Against 685e1c53e plus this cleanup, Windows MSVC Win64-Debug-DurinEditor passed 351 CoreConcurrencyTests, 38 render-resource lifecycle cases and 13 RHIThreadTests.

Against 34599da31 plus the cache I/O migration, the Windows MSVC Win64-Debug-DurinEditor workspace all build passed. CoreConcurrencyTests (370), DerivedDataBuildTests (108), AssetPackageTests (280), RHIPipelineCreationTests (25), saturated asset shutdown, mixed blocking/CPU qualification and bounded application shutdown passed. DerivedDataCacheTests passed 92 cases with two symlink cases skipped for missing Windows privilege. Coverage includes reprioritization, nested waits with a saturated cache pool, package-backed mesh source reads and cache cancellation across Tasks shutdown.

**Final Stage 3 audit (2026-12-21)**

The earlier combined schedule was superseded. Ordinary and pipe launches
now both take `ETaskPriority` and `EExtendedTaskPriority`, including local
targets. The extended priority selects dispatch independently of worker
priority. File and cache pools retain `EQueuedWorkPriority`.

Keep the normal-lane return marker. The final named task can publish and close
admission before its remaining subsequents run. Launching a regular node then
would require reopening admission or a privileged submission path and extra
task accounting. Only main waits register a return, so the marker now uses the
pinned owner's main queue directly. Timed and nested waits retain targeted
claims. The private explicit queue wait supports bounded queue isolation tests.
RDG owns the only production call for parallel recording joins, shared with
mesh draw dispatch and early cleanup. PackageResource transforms use worker
tasks and explicit deadlines, including infinity, without pumping a named queue.

Engine and Sandbox source and test searches found no GameThreadDeferred,
Tasks BlockingIO or former schedule entry points. Only the task node can
enqueue a named task. RenderCore commands and fences and RHI replay with
ordered publication use command entries in the shared owner queues.
Their host loops alone execute commands and give local tasks service between
main batches. Game frame service drains main, explicit pumps select one queue
and scheduler shutdown drives both. ParallelFor retains its opt-in
Render local group wait. Package and thumbnail reads use file I/O, while DDC
owns cache I/O to allow nested file reads independently of the cache pool.

### Stage 4: Qualify and publish the contract

- [x] Build Core, migrated thread hosts and every affected consumer target across the workspace. Expand to an all build if foundational headers or graph changes make bounded coverage unreliable. Follow [build selection](../../../Agents/BuildAndRun.md) and [native test selection](../../../Agents/Testing.md).
- [x] Exercise Core task tests plus affected host startup, shutdown, phase-sensitive publication, I/O completion and rendering integration. Capture the revision, targets, runtime modes, test selections and results here. Reuse passing evidence when relevant inputs are unchanged.
- [x] Update the [CPU task system contract](../../../Runtime/Core/TaskSystem.md) and affected host contracts with the verified queue, affinity, wait and shutdown behavior. Close the plan after the retired-path audit and final documentation validation pass.

**Stage 2 and 4 acceptance (2026-12-21)**

Windows MSVC `Win64-Debug-DurinEditor`, Tracy enabled, 16 jobs, revision
`7111a9b75` plus the final code and tests in this commit. The incremental
`all` build passed outside the sandbox after MSVC C1902 in the sandbox.
Both full runs of the selected native targets passed. The reported run
(`Build/dispatch-stage4.xml`) had 1,746 passing cases and zero failures.

| Selection | Passing cases |
| --- | --- |
| CoreConcurrencyTests, CoreFileSystemTests | 345, 71 |
| RenderContractTests, RHIThreadTests, RHICommandListTests, RHIPipelineCreationTests | 298, 13, 197, 20 |
| AssetMetadataQueryTests, EditorAssetWorkflowTests, AsyncTaskPilotLifecycleTests | 13, 45, 1 |
| PackagePersistenceTests, AssetPackageTests, ThumbnailTests, TextureTests | 41, 269, 57, 155 |
| DerivedDataBuildTests, DerivedDataCacheTests, RenderShaderBuilderTests | 94, 91, 36 |

Windows denied symlink creation for three CoreFileSystemTests and two
DerivedDataCacheTests. Those five path fixtures skipped. No dispatch or
owner lifecycle test skipped. Separately, LaunchStartupCharacterizationTests
passed `FLaunchStartupCharacterizationTests.BoundedTickExitUsesNormalApplicationShutdown`.

Core covered thread identity, main/local wakeups, nested waits, FIFO return
position, close during an accepted wait, pump-to-idle and late dependency
release across two generations. Render and RHI covered dedicated and collapsed
owners, restart, ordered submission and fences. The recording join exercised
a worker awaiting Render local work with a later main command queued.
Asset and editor publication, package completion, cache I/O and saturated
shutdown passed. This gate covers CPU dispatch and host integration.

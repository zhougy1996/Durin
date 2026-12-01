# UE Task Wait Alignment Plan

Summary: Align CPU task waiting with UE 5.8 through per-node execution affinity, targeted retraction and controlled named-thread queue processing.

Last reviewed: 2026-11-28

Status: Archived
Completed: 2026-11-28

## Current Status

Stage 0 inventoried Engine, Sandbox and RoadWeaver at `e0ad65d37`. The implementation gates below apply to the [current wait contract](../../../Runtime/Core/TaskSystem.md#dependencies-waiting-and-cpu-policy).

Stage 1 added physical-thread back-wait detection in `60bed1a2a`. The subsequent change allows GameThread to take a ready affinity-only node, leaving unrelated entries queued, while `GameThreadDeferred` retains host-pump delivery for metadata and UI callbacks. Against that revision plus these changes, Win64-Debug-DurinEditor CoreConcurrencyTests passed 245 cases, including owner-thread execution, nested prerequisites, queue depth and reentrant pump rejection. Stage 3 completed the corresponding render-local path and named-thread boundaries.

Stage 2 migrated the save drain to targeted waits on the cutoff. On `f7f244fe1` plus the package changes, Win64-Debug-DurinEditor passed PackagePersistenceTests (42) and TextureImportWorkflowTests (27). The cutoff case verifies a later save needs its own publication. The texture case verifies that an edit after disk retirement remains dirty after publication. AssetMetadataQueryTests (10) and EditorAssetWorkflowTests (44) passed for the phase-bound consumers.

The named-thread wait boundary and rendering migration were tested on `f3723a85a` plus the changes in this stage, using Win64-Debug-DurinEditor. CoreConcurrencyTests passed 246 cases, PackagePersistenceTests 42, RenderContractTests 252 and RendererSceneContractTests 182. Coverage includes an unrelated queued callback during a timed wait, same-owner untimed queue service, a single Worker attaching render-local work during a join, a running recorder requiring its owner queue, and render command ordering. RDG and static-mesh preparation join explicit result dependencies. Mesh recorder dispatch and render ParallelFor opt into owner-queue service. Package drain selects targeted waiting even with an unlimited deadline. The bounded tick and normal application shutdown characterization case passed. Package reads retain detailed deadline and outcome reporting, and fences and render preparation consume explicit producer completion.

Stage 4 removed the transitive wait-authority preflight and producer-thread flags. Collection waits now use one inline join. WaitAny observes terminal publication without claiming work. Detailed waits remain where callers consume per-input outcomes, typed results, fence or preparation status, or a package-read deadline. Synchronous render-thread package reads service the render-local queue across binding and completion with one shared deadline. The cooked texture integration fixture now releases its preparation handle before device teardown.

Final validation used base 066151997 and Engine subtree 7aaef7f72f343693c32c8d4f71f6ac56e57589c0 on Win64-Debug-DurinEditor. The all-target build passed. CoreConcurrencyTests (246), PackagePersistenceTests (42), RenderContractTests (252), RendererSceneContractTests (182), AssetMetadataQueryTests (10), TextureImportWorkflowTests (27), EditorAssetWorkflowTests (44), package resource (13), asset build scheduler (3), sky Vulkan (1), cooked texture Vulkan (3) and bounded startup/shutdown (1) passed. DerivedDataCacheTests passed 87 cases and skipped two symlink cases because the process lacked symlink privilege. The cooked texture cases passed together in two consecutive runs.

| Owner and current use | Migration and acceptance |
| --- | --- |
| CoreDObject disk write followed by GameThread publication | Affinity-only. Keep disk-before-publication, cutoff, callback cleanup and the guard against reentrant save drain. Exercise targeted wait, failed I/O, occupied pool, capacity and shutdown in PackagePersistenceTests. |
| Engine cooked texture decode and publication | Affinity-only. Reserve publication before I/O so shutdown needs no new admission. Protect the existing resource update and stale candidate checks. Cover automatic and synchronous completion in texture cook tests. |
| Engine default sky material | Render-side request polls load status. Keep generation checks and enqueue resource publication after material/binding updates. Exercise sky material lifecycle without a synchronous callback into GameThread. |
| AssetRegistry query changes and MainFrame compatibility audit | Deliver at a host pump boundary. Preserve coalescing and delegate delivery in AssetRegistry, plus Worker completion, owner lifetime and UI invalidation in MainFrame. Verify metadata query and audit lifecycle tests before making either callback reentrant. |
| Launch, editor import, RoadWeaver viewport fixture | These are queue drivers. Keep the EngineLoop budget, editor import tick/teardown order and fixture progress loop. Sandbox has no direct consumers of the surveyed interfaces. |
| RenderCore, RDG and Renderer joins | Fence signals and Worker result joins consume terminal outcomes. Preserve main render order. Render-local work required by an already-running Worker may be invisible to targeted traversal. Give the synchronous render ParallelFor bridge a local-queue boundary and exercise RenderResourceLifecycleTests with the main queue held. |
| Engine package reads and DerivedDataCache | Preserve the single read deadline across binding and waiting. Keep I/O failure and cancellation observable. Fence and request-owner events drop their producer flag only after their producer ordering is qualified. |
| Core composition, pipes and limiter | Replace refusal fixtures with bounded timeout, independently signaled event or diagnosed same-stack wait as appropriate. Pipe serialization and limiter slot retirement have independent ownership rules. Retain their self-wait protection. Exercise composition, lifecycle, pipe, limiter and scheduler suites. |

## Goal

Make the execution target sufficient to decide who can run a ready task. A waiting thread may help the target, its prerequisites and its nested work. A named thread may enter its queue loop at a supported wait boundary. Code that needs a particular frame phase uses a phase-owned submission point. Frame budgets govern ordinary frame pumping.

Use the local UE 5.8 source under `Engine/Source/Runtime/Core` as the implementation reference. In `Private/Tasks/TaskPrivate.cpp`, compare `TryRetractAndExecute`, the two `Wait` overloads, `WaitImpl`, `ShouldForceWaitWithNamedThreadsSupport` and `TryWaitOnNamedThread`. In `Public/Tasks/Task.h`, compare collection `Wait` and `WaitAny`. Durin keeps its separate BlockingIO pool, task outcomes and render command ordering.

| Operation | Target behavior |
| --- | --- |
| Execute a ready body | Worker work may run on a helping caller. BlockingIO work requires I/O pool authority. GameThread and render-local work require their owner thread. Normal dispatch and retraction claim a body exactly once. |
| Wait without a timeout | Normal return guarantees completion, including failed and canceled outcomes. During retraction, diagnose an attempt to wait on a body executing on the same physical thread. For an eligible same-named-thread target, try targeted execution first, then service the appropriate queue from a permitted outer wait. |
| Wait with a timeout | Use ordinary targeted retraction and state-change notification with a single deadline. A zero timeout polls completion. A body started before expiry may finish after the deadline. Keep timed and untimed entry points distinct. |
| Wait for a collection | Express all-input completion through one inline join and reuse the ordinary wait kernel. Preserve empty-input completion, input lifetime across reentrant execution and timeout behavior. |
| Wait for any input | Observe terminal publication and return a completed index or `INDEX_NONE`. Keep the existing completed-input fast path and weak observation where suitable. |
| Signal an external event | The producer triggers a one-shot event. Consumers express dependencies directly. Event construction requires no prediction of the producer's thread. |

Task construction still rejects graph cycles. Runtime checks catch same-thread execution-stack waits. Cross-thread blocking cycles, such as a running Worker synchronously calling back into a GameThread that is waiting for it, require changes at the caller. Express that ordering with prerequisites, nested completion or a continuation before removing the existing rejection path.

## Implementation Stages

### Stage 0: Classify wait and publication callers

- [x] Inventory source and test consumers across every project in `Durin.dworkspace`. Include GameThread submissions, explicit deferred pumps, render-local joins, limiter and pipe waits, event producer flags, and callers branching on detailed wait outcomes.
- [x] Classify GameThread publications by owner, reentry, order, shutdown and frame boundary. Record the selected dispatch paths above.
- [x] Map rejection and implicit-pump callers to migration paths and regression coverage before changing their defaults.

### Stage 1: Unify execution claims and named-thread waiting

- [x] Using the Stage 0 classifications, separate affinity-only GameThread submissions from phase-bound work. Introduce owner-thread retraction behind the scheduler, using the same one-shot claim and queue accounting as dispatch. Preserve early admission, discard, cancellation and shutdown settlement under a concurrent dequeue.
- [x] Check active execution-thread identity during targeted traversal on every executor. Diagnose both direct self-wait and an inner task waiting on an outer body on the same stack. Retain construction-time cycle checks.
- [x] Separate ordinary waiting from named-thread queue processing. Guard queue-loop reentry, service only the selected owner's queue, and wake on relevant progress or completion. Keep the existing rejection behavior available to callers pending migration.
- [x] Demonstrate exactly-once execution under dispatch/retraction races, correct thread affinity, and bounded diagnosis of nested back-waits with one Worker, one I/O worker and render-local execution. Exercise completion racing the transition to sleep.

### Stage 2: Migrate package save publication

- [x] Move affinity-only save publication onto the Stage 1 GameThread path. Replace the manual pump, reentry-counter inspection and yield loop in `DPackage::DrainAsyncSaves` with a wait for each publication in the cutoff snapshot. Preserve the business-level guard against reentrant save drain and the distinction between disk completion and publication.
- [x] Demonstrate that waiting for a ready publication executes it once without first running unrelated queued callbacks. Cover failed disk writes, callback retirement or abandonment, admission closure and a save arriving after the cutoff.

### Stage 3: Migrate rendering and remaining consumers

- [x] Migrate Stage 0 callers using the qualified Stage 1 paths and the Stage 2 publication example. Route phase-bound work through its owner and exercise EngineLoop frame budgets, startup and shutdown.
- [x] Resolve the RenderThread → Worker → dynamically attached render-local child case. Prefer exposing the dependency or completing asynchronously. Where a synchronous bridge is required, restrict queue processing to a designated render-local wait boundary. Verify forward progress with a single Worker and preserve main render command batch order.
- [x] Migrate detailed-result consumers, including package resource reads, fences and render preparation. Preserve failure, cancellation and timeout reporting. Replace caller reliance on `UnsupportedThread` with explicit sequencing before enabling the new default.

### Stage 4: Consolidate wait APIs and retire graph restrictions

- [x] After caller migration, switch ordinary waits to the selected contract. Implement collection wait through an inline join that can observe events and settle safely across timeout and scheduler shutdown. Verify empty handles, duplicate inputs, already-closed and failed inputs, and later inputs that release earlier ones.
- [x] Qualify observation-only `WaitAny` for timeout, concurrent completion and released input handles. Remove transitive wait-authority walks, event producer flags and subscriptions used solely for rejection. Retain the notifications needed to retry eligible work, close nested tasks and avoid lost wakeups.
- [x] Remove superseded overloads and rejection branches after a workspace-wide symbol check. Record any remaining `WaitDetailed` use and its required observable outcome. Update the [CPU task contract](../../../Runtime/Core/TaskSystem.md) and affected owner documentation.
- [x] Validate Core and each affected consumer target via the [build workflow](../../../Agents/BuildAndRun.md) and [test workflow](../../../Agents/Testing.md). Cover single-thread pools, cross-thread events, render ordering, collection deadlines, cancellation and drain/cancel shutdown. Record tested revisions, selections and results here. Expand to an all-target build if shared-header impact prevents bounded consumer coverage.

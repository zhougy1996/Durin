# RHI Command List Publication Plan

Summary: Give ordinary and child command lists one recording publication contract and remove command-list ownership from task results.

Last reviewed: 2026-12-16

Status: Archived
Completed: 2026-12-16

## Current Status

P10 of the [recording and translation roadmap](../../../Roadmaps/RHICommandRecordingAndTranslation.md)
follows [P9](RHIRecordingAndDispatchContracts.md). Stage 0 passed on
`c5f7a38a5` plus the baseline tests (Win64-Debug-DurinEditor, MSVC,
RHICommandListTests 187/187). Reverse completion preserved ten commands,
peak charged bytes equaled recorded bytes, and pending bytes drained.

Source inventory across Engine, Sandbox and RoadWeaver found RDG as the
only production task-result producer. FRecordingWave joins workers before
resource release. FBatch moves each task result into a new heap list.
Ready ordinary values allocate one list at queueing and no publication
event. Each child already has one event. Renderer prepares and launches
children via RDG and joins outputs. Parent storage drains late groups.
GetStats, batch charging and attachment expansion must gate storage reads.
The whole-list move at pass insertion must leave publication on the root.

Stage 1 passed on `fe1466eac` plus the Stage 1 diff (same preset,
RHICommandListTests 190/190). A move-only writer publishes or cancels
the stable list. Tests cover both queue orders, multiple pass splits,
double finish, canceled dispatch and a discarded root finishing before
its final child. Stage 2 removes the temporary task-result entry point.

Stage 2 migrated RDG and all queue callers. The executor owns a stable
list and snapshots local accounting once at dispatch. Wave tasks protect
graph lifetime only. Renderer already prepares children before launch,
finishes successful recordings once and joins output buffers. Its rejection
path checks finished state before insertion. No renderer join moved.
Inline unwind drops the failed submission's waits and defers queued owner
release even for a finished value with an unfinished child.
On `eeda1662a` plus Stage 2, the affected run passed 79/79 targets and
the final focused RHICommandListTests run passed 192/192 (same preset).

Stage 3 verified `a5a1d52b8` on Win64-Debug-DurinEditor (MSVC).
The affected selection covered 79 native targets across Engine, Sandbox
and RoadWeaver. All passed, including RHI thread, pipeline cache, RDG,
parallel mesh recording and Vulkan integration. The final empty-list
ordering case changed only RHICommandListTests, rerun separately.
Workspace source and test searches found no task-result queue API,
command-list task result or prerequisite resolver. No all build was needed.

Allocation review by construction found no new event for a ready ordinary
value and one existing publication event per child. An asynchronous root
adds a publication object and three events. Local finish makes counts safe,
dispatch waits for required PSOs, and recording completion covers the last
child for abandonment and producer waits. Combining those boundaries would
delay restricted siblings or tie discard to compilation. No frame-time,
allocation-rate or non-Windows measurement was taken. P11 owns the remaining
prefix pointer used by pass continuation and encoder restoration.

## Goal

Allocate a parallel recorder once. Transfer its owner into the ordered stream
while one producer can still write it. Publish that same list exactly once.
Let the executor consume it without fetching or moving a task result.
Keep a finished value cheap to queue and preserve the restricted child API.

## Reference and decisions

In the local UE 5.8 tree under `Engine/Source/Runtime/RHI`, compare
`Public/RHICommandList.h` at `FinishRecording` and `Private/RHICommandList.cpp`
at the base constructor, `InsertParallelRenderPass_Base`, `Submit` and
`Dispatch_ProcessCommandList`. UE gives each list a dispatch event, ends
producer access at finish, expands attached lists before the root and tracks
their events for outstanding waits. Its legacy `QueueAsyncCommandListSubmit`
already forwards to `Submit` and carries a deprecation note.

Adopt list identity and final publication. Keep Durin's explicit ownership,
inline unwind and P9 dispatch prerequisites. UE's Windows implementation of
`AddDispatchPrerequisite` can wait during replay. Durin must leave the RHI
thread available while a required PSO is pending. A late Durin root can also
attach children **after queueing**, so flatten its attachments only after
publication. Never inspect an unfinished recorder to discover its topology.

### Ownership and publication

| Boundary | Owner and permitted access |
| --- | --- |
| Before launch | Create a stable heap list and its recording event before handing out a writer. Set immutable role, pass identity and restricted-child capability here. |
| Launch and queue | The task borrows exclusive write access. Move the owning pointer into the executor for an ordinary list or the parent for a child. Capture immediate scope and seal the prefix at insertion. Queueing may precede or follow finish. |
| Finish | Validate balanced scopes, publish terminal state and signal once as the writer's final access. An inline continuation may consume the list immediately. No later writer access, including cleanup through a saved reference. |
| Dispatch | Read storage, eligibility, dependencies, counts and attachments only after successful publication. Preserve input order and the existing parent begin, child and continuation dependencies. |
| Discard | Stop consumption. Keep storage alive through the last producer access. Never execute a partial or canceled list. Release captures once, including unassociated GPU signals. |

- Keep `QueueCommandList(FRHICommandList&&)` for already finished values.
  Add an owning overload for stable ordinary lists. Route both to one
  admission path. A pending list requires an armed writer before transfer.
  Keep child insertion typed and reject direct child or immediate admission.
  Use one owner per list and one move-only producer borrow for asynchronous
  work. Keep the writer's static interface restricted for independent children.
- Use the existing per-list event for publication. Allocate it only for
  recorders that can escape unfinished. A ready value needs no new event,
  task or extra heap copy. Keep queue membership in the owner. The producer
  alone writes recording state until terminal publication. Do not set
  `Admitted` on a live writer or race queueing against `FinishRecording`.
- Make cancellation explicit. A dropped unfinished writer resolves its event
  as canceled. A detached consumer discards the result. A live required
  stream encountering cancellation fails through the existing recording
  failure policy before replaying that list or suffix. Preserve RDG's fatal
  recording errors and the renderer's existing pre-insertion rejection path.
  Destruction or move assignment cannot imply successful publication.
- For an abandoned ordinary batch whose writer is still live, defer owner
  destruction through the recording event. If the root acquired unfinished
  children, extend cleanup through their recording events before dropping
  the owner. Never block the unwinding caller or the last writer on a
  producer that needs them to return. Preserve the existing synchronous
  drain for explicitly discarded standalone parents. Cleanup must not
  retain the executor, graph or submission, or require a live RHI thread.

### Dependency and accounting rules

| Observer | What it waits for |
| --- | --- |
| RDG wave retirement and renderer output merge | Producer task completion protects graph resources, scopes and output buffers. The task returns no list. |
| Ordered dispatch | Successful list publication and required PSOs. Ordinary groups preserve their shared prerequisites. Restricted children retain individual gates and early translation. |
| P9 producer wait | All dispatched publications, including late attachments, and existing dispatch prerequisites. Never add the sibling join to translation readiness. |
| Statistics | Published recording counts only. Keep segment commands and cumulative draws distinct. |
| CPU fence and GPU retirement | Existing submission close and backend completion rules remain unchanged. |

Build the late root's dependencies once at publication. Reuse the existing
child group readiness for outstanding waits. Where attachments are unknown
at dispatch, register a stable wait handle on the owner thread before
returning. Resolve it from publication without appending to the owner's
outstanding vector from a worker. Avoid a second discovery task or an event
per dependency. The no-child, ready path performs no join.

Snapshot the locally chargeable counts once at dispatch. A root that is
unfinished at that snapshot contributes its local commands and bytes at
late accounting, even if it finishes during dispatch. Count late groups
once in either case. Pending statistics must never read live storage.
Preserve queue byte limits, peak accounting, serial assignment and empty
list ordering. A published empty root can still carry dependencies.

## Implementation Stages

### Stage 0: Pin producer and consumer boundaries

Entry requires completed P9. Start in `Engine/Tests/Native/RHITests/Private`.

- [x] Characterize ready, late and reverse-completion lists between an
  immediate prefix and suffix in `RHICommandListTests.cpp`. Record execution
  order, command and byte totals, pending counts and CPU fence boundaries.
- [x] Extend the P9 late-parent case so a worker inserts restricted children
  after queueing. Hold B after A starts and C finishes. Verify independent
  named work, producer wait coverage and ordered suffix execution.
- [x] Pin `InlineReplayFailureDoesNotWaitForUnpublishedSuffix` and
  `AbandonedPendingPassDrainsItsRecordingBeforeDestroyingChildStorage`
  with exactly-once capture destruction. Use controlled gates, bounded
  watchdogs and unconditional release on failure.
- [x] Inventory queue, child launch, admission and move sites across every
  project in `Durin.dworkspace`. Record the ready-path event and allocation
  baseline and identify any reader of live recorder state before editing.

Exit when the existing paths pass the baseline cases and the inventory
identifies the producer, consumer and cleanup owner for every path.

### Stage 1: Share final publication and lifetime rules

After Stage 0, work in `RHI/Public/RHICommandList.h` and
`RHI/Private/RHICommandList.cpp` under `Engine/Source/Runtime`.

- [x] Implement the stable-list factory, writer and owning queue overload.
  Share finish and cancellation logic with `FRHISubCommandList`. Preserve
  the ready-value overload and immediate-only segment sealing.
- [x] Audit `RecordRenderPassChildren` and move operations. Splitting a
  pending root currently moves the whole recorder into a prefix. Keep the
  outer publication identity on the continuing recorder. Never signal it
  for an internal prefix or move storage out from under a live writer.
- [x] Teach child count publication and discard to distinguish cancellation
  from success. Guard against duplicate finish, double admission, moved
  writers, abandoned task captures, wrong-pass children and post-finish use.
- [x] Test both finish/queue orders, address stability through multiple
  splits, cancellation before launch and unfinished discard. After inline
  failure, withhold a late root and then its last child until the caller
  returns. Exercise restricted and ordinary children.

Exit when both roles have one terminal transition and no partial replay,
use-after-free, double destruction or caller-dependent cleanup wait.

### Stage 2: Dispatch owned lists and migrate all producers

After Stage 1, migrate the shared API and remove the old entry point in
the same stage. Keep each committed checkout buildable.

- [x] Reduce `FBatch` to the list owner, captured scope and necessary
  scheduling/accounting data. Remove `Recording`, `Resolve()`, task-result
  moves and `RHI.ResolveRecordedPrerequisites`. Replace `Recording.IsValid()`
  accounting with the dispatch snapshot. Keep `GetStats` safe before finish.
- [x] In `RenderCore/Private/RDG/RDGExecution.cpp`, record into a supplied
  list. Let `FRecordingWave` retain task handles and unqueued owners.
  Launch after resource acquisition, transfer owners at the original
  barrier/prologue positions and retire resources after task completion.
  Leave the RDG recording scope before final publication. Preserve inline
  fallback, wave limits, dispatch hints and exception cleanup.
- [x] Audit `RDGParameters.cpp` and `Renderer/Private/Renderers/MeshDrawCommandInstancing.cpp`.
  Keep preparation before worker access and assign finish responsibility
  exactly once per callback. Preserve output joins and restricted APIs.
- [x] Migrate RHI command-list and pipeline-cache tests, Vulkan memory-policy
  tests and every additional workspace caller. Replace completed-task wrappers
  with ready lists. Keep truly delayed tests asynchronous. Remove
  `QueueAsyncCommandList` and its compatibility path.
- [x] Exercise dispatch before, during and after publication. Hold a cold PSO
  and a sibling independently. Check P9 polling, repeated waits, empty and
  canceled lists, queue drain, serial fallback and exact payload accounting.

Exit when no command list crosses the queue as a task result, both roles
publish through the same mechanism and the ready path meets the baseline.

### Stage 3: Verify integration and hand off to P11

After Stage 2, follow the [build](../../../Agents/BuildAndRun.md) and
[test](../../../Agents/Testing.md) workflows. Reuse applicable passing evidence.

- [x] Inspect affected coverage and validate RHI, RenderCore, Renderer and
  consumers across Engine, Sandbox and RoadWeaver. Expand to an all build
  only if public-header or ABI exposure prevents bounded validation.
- [x] Run command-list, PSO, RHI thread and RDG wave cases covering prefix
  progress with a blocked suffix, reverse completion, no scheduler, graph destruction and recording
  failure. Verify parallel mesh draw totals and Vulkan submission ordering,
  retention and memory accounting with the affected integration targets.
- [x] Search for stale task-result APIs and redundant publication helpers.
  Compare event allocations for ready and pending lists. Record tested
  revision, configuration, selections, results and remaining risks here.
- [x] Update [command execution](../../../Runtime/Rendering/RHI/RHICommandExecution.md)
  and [RDG execution](../../../Runtime/Rendering/Pipeline/RenderGraphExecution.md),
  including the P9 diagnostic scope rule. Update the roadmap and validate
  documentation before marking completion.

Exit when all required gates pass. Leave `Previous` and encoder continuation
ownership to P11, per-list storage retirement to P12 and renderer join
placement to P15. No backend submission redesign or scheduler replacement
is part of P10.

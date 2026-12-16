# RHI Parallel Pass Continuation Plan

Summary: Let parent replay resume on the original encoder after the prefix list is destroyed, including serial children and repeated splits inside an open pass.

Last reviewed: 2026-12-16

Status: Archived
Completed: 2026-12-16

## Current Status

P11 of the [recording and translation roadmap](../../../Roadmaps/RHICommandRecordingAndTranslation.md)
follows completed [P10](RHICommandListPublication.md). Stage 0 passed
193/193 RHICommandListTests on `7c9e7e40b` plus the characterization
(Win64-Debug-DurinEditor, MSVC). Temporary logging measured 12,320 charged
bytes for each parent in SplitParentsKeepTheirSubmissionEncoderAndReleaseItAtEnd.
Three complete splits allocate three pass records. Two open splits add none.
Graphics activation aliases compute to graphics. The prefix readers are
dispatch grouping, serial child override, encoder restoration and pass end.
After export in TranslateSlice the flat attachment owner can be reset in
place once those readers migrate. Keep the root for accounting.

Stage 1 passed 193/193 RHICommandListTests on `3db587efc` plus Stage 1
(same preset). The continuation owns the split record. Dispatch resolves
the outgoing pass before scheduling. Complete and open splits share one
record each. Its size is charged once per split. Only complete passes
own native state. Stage 2 removes temporary parent encoder reads.

Stage 2 passed 195/195 RHICommandListTests on `cf660c00e` plus Stage 2
(same preset). FEncoderState groups borrowed interfaces separately from
the override. Serial child runs use the saved graphics interface. The
dispatch parent cursor, Run.Parent and Storage.Previous are gone. Forced
serial timing and diagnostic scopes survived a queue switch. Interrupted
native end released one pass and two collected results exactly once.

Stage 3 passed on `6957dcb59` plus the Stage 3 diff (same preset).
RHICommandListTests passed 196/196. The affected selection from
`7c9e7e40b` passed 76/76 targets across Engine, Sandbox and RoadWeaver,
including RHIThreadTests and StaticMeshRenderPreparationVulkanTests.
The final additional assertion changed only VulkanRHIIntegrationTests.
That target passed 116/116 separately with early prefix release during secondary
draws, reversed overlap, readback and command buffer reuse.

The lifetime probe resets the owning slot after replay and before parent
readiness. Tests observe destruction before serial draws and independent
context acquisition, with a blocked child close and during cancellation
while two writers are outstanding. Five splits charged 12,648 bytes on
both paths with temporary logging, up 328 bytes. Three complete passes
each gained 24 bytes and two open groups each gained a 128-byte record.
One record per split keeps the ownership path uniform without reserving
space in every command storage or forcing a linear block for an empty
segment. The dispatch entry also carries a slot pointer for the probe,
outside recorded payload accounting. P12 should replace this temporary
hook with normal retirement. Peak memory and throughput remain unmeasured.

## Goal

A successfully translated prefix may disappear before the first child
runs. Its continuation must resume the exact parent graphics encoder and
submission, consume ordered native results once and preserve enclosing
scopes. Keep one scheduling path for immediate and finite parents. Keep
P9 producer waits and P10 publication, cancellation and accounting intact.

## Source comparison and decisions

In the local UE 5.8 tree under `Engine/Source/Runtime/RHI`:

- `Private/RHICommandList.cpp`, `InsertParallelRenderPass_Base` (181–234),
  splits around the children. When dependencies require it, the two ends
  refer to the same pass. See `Public/RHICommandList.h` (1203–1204) and
  `FRHIParallelRenderPassInfo` in `Public/RHIResources.h` (5646).
- Dispatch (908–940) orders begin, child translation and end according to
  backend requirements. `FTranslateState::Translate_ExecuteCommandList`
  (1184–1272) imports contexts from the pass or job, exports contexts at
  a suspended begin and deletes the consumed list. Finalization belongs
  to the chain. Durin needs no new upload context or backend wait flags.

In Durin, start in `Engine/Source/Runtime/RHI/Private/RHICommandList.cpp`.
`RecordRenderPassChildren` flattens attachments into the last segment.
`FRHICommandStorage::Previous` supplies both the live interfaces in
`FTranslateState::Translate` and the pass in the end command.
`DispatchChains` also remembers a parent list across scheduling, and
`TranslateSerial` calls `Run.Parent->GetContext()`. A queued callback can
outlive the prefix even if the end command no longer reads it. Current
range retention hides all three dependencies.

### Ownership across a split

Use one private record per insertion. Extend the existing `FRHIAttachedPass`
and move its unique ownership to the incoming side of the continuation.
The prefix has a non-owning outgoing link to that stable record. A segment
can consume A and publish B. The final root owns the flat list sequence as
today. No ownership cycle, shared prefix, side table or extra task event.
Keep `FRHIParallelRenderPassRef` immutable. Reusing a descriptor must never
reuse live encoder state.

| State | Owner and transfer |
| --- | --- |
| Logical recording state | `MoveRecordingState` continues bindings, scopes, transition tracking and counts. Keep graphics PSO invalidation after the split. No live replay interfaces here. |
| Parent interfaces | Reuse the private `FImmediateState` representation and common import/export helpers. The outgoing prefix writes submission, required pipeline, active pipeline and active interface after successful execution. The continuation imports once before its first command. Preserve the executor override separately from a child override. |
| Context lifetime | Serial interfaces borrow the backend or override. Independent contexts stay in `FTranslateState::PipelineStates` through `CloseChain`. Keep split parents serial. Never finalize a borrowed parent context or copy an owning context into a child. |
| Complete pass | The split record holds info, eligibility, native state, ordered results, late counts and probe data. Begin initializes it, workers borrow native state after begin, ordered collection moves results in chain order and end consumes them once. |
| Already open pass | `ExecuteRenderPassChildren` needs only encoder continuity. Children run serially on the saved graphics interface. The caller owns begin and end. No native child pass, extra commands or synthetic scope. |
| Resources | Replay reattaches restored active and submission interfaces to the current storage owner. Existing leases retain resources through backend handoff. Keep task, command storage and GPU payload lifetimes separate. |

At a graphics split, verify the active graphics and compute interfaces alias
as established by `ActivatePipelines`. Reconstruct the alias directly.
Restoring a context must not issue another queue selection or pipeline
switch. Ordinary finite lists still start without an active pipeline unless
resuming a split. Only immediate segments update the executor's persistent
state. A finite parent's explicit submission can differ from that state.

### Ordering and failure

- Resolve the outgoing record and child role before scheduling the prefix.
  Dispatch may run inline. After enqueue, never follow a dispatched list to
  discover the next run. Use the child run's record for serial override and
  native translation. A record alone does not imply independent translation.
- Keep serial pipe order, threaded parent close, inline `ParentReady`,
  mutation fences and `Collect` ordering. A restricted child may start before
  a later sibling publishes. The continuation waits for ordered collection.
  Empty groups can begin and end inside one serial slice.
- Keep the continuation alive through every borrower, including canceled
  jobs retained by the existing submission lifetime. Publish encoder state
  only on successful prefix execution. Failed translation cannot resume
  partial state. Preserve existing fatal worker policy and inline unwind.
  Release unconsumed results and native state once. Do not replay an end
  during destruction or wait on a writer that requires the caller to return.

## Implementation Stages

### Stage 0: Pin encoder identity and destruction boundaries

Entry requires completed P10. Start in
`Engine/Tests/Native/RHITests/Private/RHICommandListTests.cpp`.

- [x] Extend `AttachedListsResumeFiniteParentAcrossParallelAndInlinePasses`
  with distinguishable default and submission contexts. Assert identity at
  begin, serial draw, end and suffix. Verify the next unrelated list sees
  its original context. Cover immediate and finite parents.
- [x] Pin complete A, repeated open-pass groups, complete B, an empty group
  and reused pass info. Assert exact operation order, counts, one begin/end
  per complete invocation and no added begin/end inside the open pass.
- [x] Trace every prefix reader through dispatch, serial replay, delayed
  child publication, cancellation and retirement. Identify the owning
  `AttachedCmdLists` slot and last safe use in `TranslateSlice`. Check the
  graphics alias invariant and record any exception before implementation.
- [x] Record baseline split allocations and charged bytes for complete and
  open passes. A complete split already allocates one pass record. An open
  split currently allocates none for pass state. Quantify the cost of using
  the common record and avoid allocating native result storage on that path.

Exit with passing characterization tests, a bounded destruction test design
and a list of all post-translation readers. Never dereference freed memory
to demonstrate the baseline dependency.

### Stage 1: Move pass ownership to the continuation

After Stage 0, change storage, split construction and dispatch together.

- [x] Install the incoming owner and outgoing borrow before publishing
  attachments. Move previous incoming ownership with the prefix on repeated
  splits. Preserve the root writer, flat attachment order, late groups and
  the two modes of `RecordRenderPassChildren`.
- [x] Bind begin and end directly to their respective sides. Remove the
  end command's prefix lookup. Keep `Retain`, probe timing, draw counts,
  native results and reset behavior. Distinguish an open pass from a
  complete pass that falls back to serial execution.
- [x] Resolve eligibility on the outgoing record after publication. Carry
  that record into child runs before any callback can consume its prefix.
  Keep ordinary and independent primary runs free of pass state.
- [x] Run the Stage 0 cases plus unsupported context, child lambda, empty
  pass and reversed child completion tests. Verify descriptor reuse,
  adjacent splits and discard before begin.

Exit when pass lifetime and ordered result collection are independent of
prefix storage. Temporary encoder reads are removed in Stage 2.

### Stage 2: Transfer encoder state and remove parent list reads

After Stage 1, change the replay path in the same private translation unit.

- [x] Factor active interface import/export out of the immediate branch.
  Resume incoming state before execution, export outgoing state afterward
  and preserve immediate state across submission boundaries. Reattach
  leases even when the prior serial slice detached them.
- [x] Replace `Run.Parent` with the existing pass borrow. Use its published
  graphics interface for serial child override. Keep child state local.
  Remove the dispatch parent list cursor, `FRHICommandStorage::Previous`,
  its assignment and the duplicate context restoration branch.
- [x] Verify serial fallback with parallel translation disabled, a single
  child and unsupported work. Exercise pending restricted siblings,
  reverse close, mutation ordering and budgets 0, -1 and a bounded split.
  Assert parent context acquisition and native finalize counts.
- [x] Check explicit graphics submission, graphics after async compute,
  diagnostics, GPU timing and static bindings across splits. Verify
  inline prefix failure, cancellation before begin and interruption after
  begin with outstanding children using bounded gates and release guards.

Exit when the next run, child and end command read no prior list, and no
new join, state registry or public backend API is required.

### Stage 3: Prove prefix destruction and hand off to P12

After Stage 2, prove the lifetime boundary independently of normal range
retention. Follow the [build](../../../Agents/BuildAndRun.md) and
[test](../../../Agents/Testing.md) workflows and reuse applicable passing results.

- [x] Use a narrow test seam at successful prefix translation. Reset the
  actual attached prefix owner after state export and the last local read,
  before signaling parent readiness. Clear the consumed entry. Preserve
  vector indices and keep the continuation owner alive. Never release a
  root, pending writer or child through this seam. Avoid a permanent
  runtime mode or second retirement algorithm.
- [x] Observe actual list and storage destruction before serial child access
  and before independent child acquisition. Hold one child close, verify
  unrelated RHI work progresses, then release and assert exact parent
  resume, ordered results, scope balance and unchanged command/byte totals.
  Repeat with consecutive splits and empty groups. A destroyed lambda
  capture alone cannot prove list destruction.
- [x] Verify abandonment and failure release native state, captures and
  results once. Check that no late task reads a dead prefix, no child
  sees a stale encoder and delayed GPU retirement retains its resources.
- [x] Inspect affected coverage. Run focused RHI command-list and thread
  tests, renderer mesh recording and Vulkan integration including
  `VulkanPublicRHIConformanceTests.cpp` secondary draws. Verify
  `VulkanContext.cpp` preserves inheritance, execution order and payload
  retention. Expand across workspace consumers if a shared header changes.
- [x] Record tested revision, configuration, selections, allocation delta,
  results and remaining risks here. Update [command execution](../../../Runtime/Rendering/RHI/RHICommandExecution.md)
  and the roadmap. Validate changed documentation and lifecycle state.

Exit with a passing destruction proof and no prefix back-reference. P12
owns general list retirement, memory measurements and changes to late
accounting lifetime. P13 owns eligibility policy, P14 backend submission
and P15 renderer joins. P11 makes no throughput claim.

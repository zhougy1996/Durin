# RHI Command List Retirement Plan

Summary: Release each translated CommandList and its linear storage before chain close while preserving ordered handoff, late accounting and GPU resource lifetime.

Last reviewed: 2026-12-16

Status: Archived
Completed: 2026-12-16

## Current Status

P12 of the [recording and translation roadmap](../../../Roadmaps/RHICommandRecordingAndTranslation.md)
follows [P11](RHIParallelPassContinuation.md). Stage 0 on `a4541e28c`
plus instrumentation passed 197/197 RHICommandListTests (MSVC,
Win64-Debug-DurinEditor, two workers, threaded, budget 0). With P11 forced
deletion off, both paced and single dispatch peaked and stalled at
3,453,376 live block bytes, 209 allocations and 75 live storages. This
includes eight 16 KiB markers and a 16 KiB suffix. Draining left zero
block bytes and the reusable recorder. Raw log under `Build/.agent-state/logs/`
`20261216-015441-697782-12700-RHICommandListTests.log`.

The last readers are group publication, range retirement, budget and
mutation scans, serial profiling and pass reporting. Task pipes copy gates
before launching. Active GPU leases, P11 pass state and contexts already
escape the prefix. Existing open primary, A/B/C, empty pending and inline
failure tests pin ordering and discard. Early failure keeps the initial
admission charge and does not publish unretired late deltas.

Stage 1 on `c4b281b75` plus changes passed RHICommandListTests 197/197
and RHIThreadTests 14/14 on the same preset. Writer-backed children publish
counts, eligibility and a PSO gate before signaling. Ready siblings fold
directly. Only the continuation gates on the reduced counts. Range totals
replace retirement reads of lists. Stage 2 moves the group handles once
ownership of outstanding child writers moves out of the parent.

Stage 2 on `273e9b09e` plus changes passed 197/197 RHICommandListTests.
The dispatch task releases batch owners into stable slots. Translation
consumes the published owner before returning to the slice loop. Pending
child discard uses its own event. Normal destruction was observed before
the next primary, sibling publication, blocked child finalize and parent
resume. No forced prefix deletion remains.

Stage 3 compared the Stage 0 fixture at `c4b281b75` with `8ec04feca`
using the same configuration, scheduler, budget and gated workload.
Both paths still allocated 209 blocks. The only live block at the gate
belonged to the unexecuted suffix. The other two storage objects were the
unpublished empty root and the reusable immediate recorder.

| Workload | Peak block bytes before / after | Blocked bytes before / after | Drained bytes |
| --- | ---: | ---: | ---: |
| Eight paced waves of eight | 3,453,376 / 429,624 | 3,453,376 / 16,384 | 0 |
| All recorded before dispatch | 3,453,376 / 3,453,376 | 3,453,376 / 16,384 | 0 |

Paced peak dropped 87.6%. The single dispatch peak preceded translation.
These are structural Win64 Debug observations. They exclude allocator
overhead, queue metadata, GPU leases and other heap allocations. Each
writer-backed child allocates one shared publication result. Synchronous
children need no result allocation. Entries lose the prefix slot pointer.
No frame-time or total process memory claim follows.

The affected selection from `a4541e28c` passed 76/76 native targets
including RHI thread, RDG, mesh recording and Vulkan integration across
Engine, Sandbox and RoadWeaver. Subsequent failure assertions changed only
RHICommandListTests, rerun separately (198/198). Coverage includes cold
PSOs, child recording and cancellation, binding retention, mixed queues,
delayed GPU completion, descriptor and secondary command buffer reuse.
Raw logs under `Build/.agent-state/logs/` include
`20261216-020116-328031-6208-RHICommandListTests.log`,
`20261216-020916-593389-8120-ctest.log` and `20261216-021251-380014-26780-RHICommandListTests.log`.

## Goal

After successful execution and export of replay state, destroy the consumed
list and its storage on the translating lane before the next list or
`CloseChain`. Apply the rule to sealed immediate segments, ordinary roots,
attached prefixes and both child types. Keep the reusable immediate
recorder alive. A blocked sibling, open primary, delayed handoff or GPU
fence must not retain a translated list. Keep P9 waits, P10 publication,
P11 continuation and [P3 resource leases](RHICommandRetirement.md) intact.

## Reference and selected design

In local UE 5.8 under `Engine/Source/Runtime/RHI`, see
`Public/RHICommandList.h` (`MemManager`, `AllocArray`) and
`Private/RHICommandList.cpp`. `Dispatch_ProcessCommandList` uses local
command counts before enqueue (849–969). `Translate_ExecuteCommandList`
exports contexts to the translate job or suspended pass, ends tracing and
deletes the list (1184–1272). `Translate_CloseChain` finalizes later.
`Submit` keeps dispatch events for producer waits (1609–1620). Adopt
these lifetime boundaries with Durin's move-only owners and inline unwind.

### Ownership and last use

Start in `Engine/Source/Runtime/RHI/Private/RHICommandList.cpp`.

| Boundary | Owner and invariant |
| --- | --- |
| Recording and pending dispatch | `FBatch` owns the stable root. The root owns the flat attachment array. No topology or counts read before publication. |
| Ordered expansion | After admission, move each attachment in order and then the root into move-only `FEntry` owners. Use `FRHICommandList::FOwner` consistently and preserve virtual destruction. No extra list allocation. |
| Scheduling | Finish growing each range's entry array before exposing spans. Runs borrow stable slots. Capture dependencies, counts and pass links before launching the slice that consumes them. |
| Translation | Move the slot owner to a local for one loop iteration in `TranslateSlice`. Export encoder state and contexts and finish all list-local tracing. Destroy the local before advancing, including on the last iteration before close. |
| Close and collect | Chains own contexts, replay leases and finalized results. The incoming segment owns the P11 split record through ordered child collection. No asynchronous consumer follows a consumed slot. |
| Ordered retirement | Keep range metadata, late totals, pipe and completion state until their existing joins. `Retire` accounts for late work and drops metadata. Backend payloads own GPU dependencies through actual completion. |

Replace `FEntry::List` and `PrefixOwner` with one owner. Eliminate P11's
conditional deletion branch and `OnPrefixReleased` switch. Convert its
tests to observe normal destruction. Never erase or compact a published
span. Leave moved slots empty. Release the moved attachment array and
spent batch handles once no task borrows them. Avoid a second ownership
array, per-list retirement tasks, shared list references and new fences.

### Late children and accounting

`FRHIChildRecordingCounts::Publish` currently reads a vector of child
pointers after the last producer finishes. Restricted A can already have
translated while B is still recording. Deleting A first would invalidate
that traversal. Solve this before enabling early release.

- At writer acquisition, provision a small publication result for an
  asynchronous child before the writer escapes. Publish final local
  commands, draws, payload bytes, independence and any required PSO gate
  before triggering its recording event. Cancellation contributes no work
  and retains the existing required-stream failure policy. Keep the result
  independent of the list, its storage, pass and producer task.
- At insertion, fold already finished children directly. For a mixed late
  group retain only pending results and existing completion handles. Decide
  once per child to avoid counting a racing finish twice. In a late group
  accumulate ready siblings into the same deferred total as pending ones,
  preserving the current charge boundary. Reuse the group
  publisher for reduction and nested PSO dependencies. Drop temporary
  results after reduction. No per-child join task or snapshot allocation
  for synchronous ready values. Charge additional metadata explicitly.
- Preserve `Ready` for count visibility independently of PSO completion.
  Ordinary groups retain their dispatch prerequisite. Restricted children
  keep individual gates. Any outstanding reduction required for reporting
  or accounting must join at the consumer boundary without stalling A or
  blocking the named RHI thread. Preserve polling, producer-only waits and
  cumulative immediate draws across seals.
- Keep `PrepareDispatch`'s single late/ready decision. Already charged
  local work contributes zero at retirement. At expansion capture late
  root local totals including precharged attachments exactly once and move
  late group references to range accounting. Group deltas exclude amounts
  already included in root totals. Use checked arithmetic. Preserve local
  command counts for translation budgets and batch counts for admission.
  Transfer the late group vector out of storage before consumption so
  its discard-only destructor cannot join an unfinished reduction.
- Remove `FBatch::GetLateCounts` reads of live lists. Keep
  `FRHIThread::AccountPublishedPayload` on the active RHI serial where
  `ActivePayloadGrowth` is balanced. Early CPU release must not change
  throttling, peak queue charges, serial order or GPU submission counts.

### Discard and failure

A detached pending child must survive its writer even after expansion.
Extend `FRelease` to defer that child's deletion through its own recording
event without inspecting mutable storage. Before expansion preserve P10
root and standalone-parent cleanup. After expansion independent slots
protect outstanding writers. No successful translation should defer
deletion behind sibling recording, PSOs or submission completion.

On inline failure, let the local owner destroy the failed node and
unexecuted suffix once after replay unwinds. Preserve resource detach,
mutation and parent readiness, cancellation and delayed worker lifetimes.
Do not destroy a continuation while a worker can borrow its native pass.
Do not clear ranges from a failing callback. Preserve worker fatal policy,
unassociated signal cancellation and the existing accounting distinction
between admitted work and successfully retired late work.

## Implementation Stages

### Stage 0: Measure retained storage and pin last readers

Entry requires completed P11. Follow the [build](../../../Agents/BuildAndRun.md)
and [test](../../../Agents/Testing.md) workflows. Use
`Engine/Tests/Native/RHITests/Private/RHICommandListTests.cpp` and the
existing RHI translation probe. Keep baseline and candidate instrumentation
identical.

- [x] Observe actual list destruction and allocated and released bytes
  at `FRHICommandStorage::FBlock` allocation and `Release`. Count capacity
  once across block moves, including oversized allocations. Track live
  and peak bytes, live list count and allocation count with thread-safe
  test-local counters. Arm before recording and drain before disarming.
  Keep probes off the command hot path and exclude unrelated executors.
- [x] Record eight equal waves of eight finite lists with deterministic
  copied payloads spanning multiple 16 KiB blocks. Dispatch each wave
  into one threaded open submission. Use bounded progress markers before
  producing the next wave. Use a separate small serial marker after each
  wave so its execution proves the preceding lists returned from replay.
  Attribute marker bytes separately. Gate a final unpublished list and queue a suffix.
  Observe the plateau before releasing the gate, then close and drain.
  Ensure no intermediate fence, flush or GPU submit masks retention.
- [x] Pin a second case with an open independent primary chain, plus
  restricted A/B/C where A translates, C publishes and B remains gated.
  Include empty lists, a single oversized block and multiple pass splits.
  Keep the baseline runnable without requiring early destruction yet.
- [x] Audit `Publish`, `BindMutation`, `TranslateSerial`, `DispatchChains`,
  `Collect`, `Cancel`, `DrainCaller`, `Retire` and P10 writer cleanup.
  Check captured views, pass pointers, nested work, trace scopes and
  resource destructors for post-translation reads or thread affinity.
  Record current failure counters and release order before changing them.

Exit with a reproducible instrumented baseline revision, preset, compiler,
worker count, budgets, workload and raw log paths under `Build/`. Record
peak, blocked-tail and drained values here. Keep queue charges and physical
block capacity separate. Count metadata and heap payloads separately where
measured. Do not label block capacity as total process memory.

### Stage 1: Decouple publication and accounting from recorder lifetime

After Stage 0, retain normal P11 destruction timing during this migration.

- [x] Update child writer acquisition and publication in `Public/RHICommandList.h`
  and `Private/RHICommandList.cpp`. Replace the group's raw child traversal
  with the publication results above. Verify publication races, canceled
  writers, reverse completion, mixed ready/late children and cold PSOs.
- [x] Transfer late accounting to the range before scheduling. Keep
  accounting independent of `PendingDrawCounts` and pass reporting. Prove
  exact commands, draws and bytes for roots finishing on either side of
  dispatch, late attachments, repeated polls and producer waits.
- [x] Verify queue drain and failure against Stage 0, including inline
  unwind with an unpublished suffix. Check `RHIPipelineCacheTests.cpp`
  and `RHIThreadTests` for dependency progress and balanced growth.

Exit when neither statistics nor group publication needs a consumed list.
No new dependency may make the first restricted child wait for its siblings.

### Stage 2: Consume one owner per translated entry

After Stage 1, migrate ownership and remove the temporary P11 mechanism
in the same buildable change.

- [x] Transfer owners at ordered expansion. Reserve entry capacity before
  transfer. Preserve unexpanded owners on failure. Move pending child
  cleanup to the correct owner. Remove unused batch storage after expansion.
- [x] Consume entries in `TranslateSlice`. Inspect every slice launch,
  including an empty close, late slice extension and an inline callback
  that completes before enqueue returns. Copy gates before transfer where
  needed. Never re-read a moved slot for budgets, flags or diagnostics.
- [x] Migrate every probe consumer across Engine, Sandbox and RoadWeaver.
  Replace forced prefix resets with observations after real deletion.
  Keep P11 serial override, blocked child close, interrupted begin/end
  and Vulkan secondary draw tests active.
- [x] Assert destruction before the next list in one chain, before a
  blocked finalize, before late B finishes and before open submission
  close. Exercise inline and threaded execution, serial fallback, grouped,
  split and bounded budgets. Verify each owner and block retires once.

Exit with one consumption path and empty translated slots. A live chain
can accept another list after its previous list and blocks are gone.

### Stage 3: Verify memory, failure and backend retention

After Stage 2, use the final relevant inputs and reuse applicable evidence.

- [x] Repeat the Stage 0 workloads using identical gates and settings.
  Require lower peak live block bytes on the paced workload, zero prefix
  blocks at the blocked-tail checkpoint and return to baseline after drain.
  Compare allocation counts and metadata overhead. Investigate any growth.
  Report the all-recorded-before-dispatch case separately since its peak
  can precede translation. Follow the [measurement protocol](../../../Development/Build/RenderingPerformanceBaseline.md)
  for binding-heavy, late PSO, raster and mixed queue observations.
- [x] Force inline failure before dispatch, mid-list and after pass begin
  with outstanding child writers. Verify no replay of discarded suffixes,
  no duplicate cleanup, balanced queue accounting and no wait requiring
  the failing caller to release a gate. Exercise repeated open dispatches,
  shutdown, producer waits and delayed nested work.
- [x] Inspect affected coverage from the P11 baseline. Validate command
  list, pipeline cache, RHI thread, RDG and parallel mesh consumers, plus
  Vulkan secondary execution, overlapping draws, descriptor and command
  buffer reuse, memory policy and delayed GPU resource retention. Check
  `VulkanContext.cpp` and [GPU completion](../../../Runtime/Rendering/RHI/VulkanMemoryAndGPUCompletion.md)
  for payload dependencies. Cover all workspace consumers of changed
  headers. Expand only if bounded coverage cannot cover the ABI risk.
- [x] Review [command execution](../../../Runtime/Rendering/RHI/RHICommandExecution.md)
  for all range-retention claims. Document the new release point, late
  accounting, failure and GPU lifetime. Record tested revisions, settings,
  before/after bytes, test results and remaining risks here. Update the
  roadmap and validate changed documentation and lifecycle state.

Exit with measured CPU storage reduction, preserved ordering and retained
GPU dependencies. Leave eligibility to P13, backend submission to P14 and
renderer joins to P15. No allocator pool, scheduler redesign or frame-time
claim is part of P12.

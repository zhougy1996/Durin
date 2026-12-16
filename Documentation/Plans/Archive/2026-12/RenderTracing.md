# RenderTracing Plan

Summary: Replace the P15 diagnostic sink with bounded, typed RDG and RHI dependency captures while retaining Tracy for CPU timelines.

Last reviewed: 2026-12-16

Status: Archived
Completed: 2026-12-16

## Current Status

P15.5 of the [recording and translation roadmap](../../../Roadmaps/RHICommandRecordingAndTranslation.md).
[P15 Stage 1](../../RHIRecordingOverlapTuning.md#stage-1-results) at `6c34ea5eb`
is the baseline. Verified the retained `Build/P15/final/` calls and events
SHA-256 prefixes `d8f3c797cb83e5e6` and `5756b11d60850b3e` before removal.
Implementation follows the plan at `3bead69e4`. Reproduce the results at
the commit closing this plan with the [profiling guide](../../../Development/Build/Profiling.md#rendertracing).
[P16 Stage 1](RHIResourceStatePlanning.md#stage-1-prove-exact-inputs-at-the-producer-boundary)
can now compare exact resource inputs. No eligibility, warmup, queue,
budget or barrier policy changed. P15 timing qualification remains open.

**Implementation decisions**

- Storage owns list identity through moves. Detach records both IDs.
  Publication, dispatch and replay stay distinct. Collect supplies the
  previous collection ID to the serial owner edge. Task IDs describe
  actual gates. Per-chain stream order supplies slice ordinals, including
  empty closes. Graph order distinguishes the two renders in this fixture.
  A child inherits only the enclosing pass on its parent recorder.
- The fixture owns 32 single-writer slots of 64 KiB each, reused between
  drained calls. Observed maxima were 10 writers and 9,888 bytes per
  stream. TLS holds generation and index, no buffer pointer. Overflow
  rejects the capture. The retained Vulkan event counts successful
  queue calls and payloads because logical submissions can merge.
  Pool statistics stay in the fixture. No per-draw or descriptor events.
- Removed the temporary header, sink, string reasons, task-pipe hooks,
  raw event CSV and old fixture selector. Searched Engine, Sandbox and
  RoadWeaver sources and tests. No compatibility path remains.

**Validation on Win64**

- Release Game with Tracy disabled passed 203 RHICommandListTests.
  Checks include cancellation, two writers, mask isolation, slot and
  stream exhaustion, repeated sessions, ownership and delayed publication.
  The reader decoded `Build/RenderTracing/channels.drt` as RDG only and
  `held.drt` as one blocked buffer edge. Ties, bad versions, truncation,
  oversized streams and nonzero loss are covered by the reader self-test.
- Release Editor passed 14 RHIThreadTests, the cold parallel draw case
  in RendererSceneContractTests and the retained Vulkan test twice.
  Shipping Game built RenderCore and VulkanRHI. MSVC symbol inspection
  found no recorder references in RHICommandList, RDGExecution or VulkanQueue
  and no writer symbols in RenderTracing. Other platforms and the full
  workspace test suite were outside this focused check.
- `Build/RenderTracing/solo/` and `combined/` each contain 2,904 measured
  calls, 1,464 exported calls and zero loss. Both runs matched pixels,
  GBuffer, 64 draws, eight child recordings and seven native submits per
  exported call. The disconnected run wrote 723,846 records in 24,954,154
  bytes. Automatic paired calls averaged 596 records and 20,546 bytes.
- Both automatic arms reproduced ten ordinary lists in eight chains,
  sixteen child lists in two parent-gated chains and 2,880 texture-gated
  entries across 360 calls. 2,521 were pending versus 2,530 originally.
  The split control exposed ten primary and sixteen child chains with
  eight distinct texture tasks. The single-render control had five ordinary
  lists, four chains and one child chain. These counts describe the fixture.
- In disconnected call 1441, graph 51196 passes 6 and 7 (shadow and AO
  Select) map to lists 52401 and 51408, chain 51417, run 51416 and
  submission 355411. Source list 53256 signalled task 355458 after
  enqueue and before the job started. Its serial run 51415 had pending
  owner task 355457 behind child collection 51413. Handoff followed both
  replays. This establishes ordering. Actual resource overlap remains unproven.
- Median paired whole-call differences for structural recording were
  +70 µs disconnected and −45 µs connected, against inactive/inactive
  differences of +94 and −139 µs. No timing conclusion on this busy host.
  Tracy captured 1,945,180 zones in 41 seconds including `RDG.Execute`
  and `RHI.Commands.Replay` under `Build/Profiling/Tracy/`.
  After rebuilding stale and missing editor modules (TextureCompressor,
  MainFrame and DurinMCP), the Sandbox editor exited normally at 2,400
  ticks. Tracy reported 1,376 frames during the connected portion.

## Goal

For a selected call, identify the pass, lists, actual translation chains,
blocking predecessors and ordered handoff. Distinguish work grouped onto
one pipe from work waiting for a mutation, parent or earlier submission.
Keep [Tracy](../../../Development/Build/Profiling.md#permanent-cpu-zone-granularity)
as the CPU timeline for stage durations, waits, worker activity and native
submissions. A disconnected Tracy client must not prevent a structural capture.

Start with the existing opt-in native fixture and one offline Python reader.
No new module, general trace framework, GUI, streaming service, background
writer, task scheduler hooks or GPU timestamp system. Do not change queue
selection, frame depth, translation budget, barrier placement or eligibility.

## UE 5.8 comparison

Inspected installed UE 5.8.0 CL 53629095 (`++UE5+Release-5.8`). Paths
are relative to `Engine/Source/Runtime`. Follow symbols if line numbers move.

| UE location | Observed behavior | Durin decision |
| --- | --- | --- |
| `RHI/Public/RenderTracing.h` 9–50 and `RHI/Private/RenderTracing.cpp` 16–80 | Build exclusion, four categories, runtime mask and trace channel check. | Use the same four categories. Compile out in Shipping. Default to inactive and select once per capture. No second console or command-line registry. |
| `RHI/Private/RHITracing.cpp` 9–79, 136–259 | Typed events connect list lifetime, splits, translation, contexts and submission. Some IDs are addresses. An explicit submission ID links queue work. | Record the relationships needed for P15. Use capture-local identities safe against address reuse. Leave context details to existing statistics unless needed to distinguish a dependency. |
| `RHI/Private/RHICommandList.cpp` 851–962, 1186–1309, 1401 | Named CPU scopes coexist with dispatch, translation, finalization and submit events. Splits distinguish parallel eligibility, threshold and parent/child boundaries. | Keep current Tracy zones. Record the actual Durin split decision and effective gate separately. Do not duplicate every CPU scope. |
| `RenderCore/Private/RenderGraphTrace.cpp` 516–541, 647–701 | Ordinary and dispatch passes can refer to multiple lists and an epilogue. | Emit pass/list associations at recording and handoff. Allow shared lists, multiple children, and work with no RDG pass. |

Durin additionally needs the effective mutation signal and its consumers.
Keep these in `RHITranslation`. Do not reproduce UE Trace transport, binary
compatibility or all fourteen UE RHI event types.

## Selected design

### Ownership and controls

- Put the narrow cross-module interface in RHI, following the local
  `CoreMinimal.h` and `RHIAPI.h` include rules. Keep capture storage,
  serialization and RHI-specific emitters private. RenderCore supplies
  pass metadata. RHI must not include RDG or renderer types. Use the
  existing test host to own start, stop and output location.
- Use one shared build definition derived from existing build configuration.
  Shipping strips calls, argument evaluation, diagnostic fields, buffers
  and writer symbols. A non-Shipping capture works with Tracy compiled
  either in or out. Leave `Profiling::FProcessSession` and existing
  `DURIN_PROFILE_*` calls unchanged.
- Start at an existing drained boundary with a fixed mask. Stop after the
  same work has drained. Reject overlapping sessions. Restore inactive
  state on early return and failure. No new flush, GPU wait or prerequisite
  for tracing. Use one cheap enabled check before collecting extra data.
- The fixture selects `none`, a subset or all four channels. Use all four
  for dependency acceptance. A subset may have missing links. Report
  disabled categories explicitly and never infer zero waits from missing
  events. Keep configuration out of the rendering API.

### Minimum event contract

Use typed emitters with explicit fields and small enums. The table names
logical records. Combine records when one existing site knows both facts.
Each record has a monotonic timestamp, producer slot and local sequence.
Use existing task IDs for task edges. Assign remaining IDs once at the
owning boundary. Reserve zero for absent links. Preserve identity on move
and describe a detached prefix separately. Never retain a list or GPU
resource to write a trace.

| Channel | Records and fields | Question answered |
| --- | --- | --- |
| `RDGPasses` | Execution and view ordinal, pass index, bounded name once, recording begin/end, pass-to-list association and role. | Which work belongs to warmup, captured view, child recording or export? |
| `RHICmdLists` | List identity, parent if present, finish or cancel, dispatch, command count, eligibility and first exclusion reason, retirement. | Was a producer late or was a published list ineligible? |
| `RHITranslation` | Run and chain IDs, list membership, split cause, slice ordinal and list count, enqueue, start, finish, chain close. Bind and signal effective mutation by task ID, source list and kind. Record the consumer gate ID, gate kind and readiness at enqueue. | Did grouping, a parent, mutation, previous pipe item or submission close restrict work? |
| `RHISubmission` | Logical submission ID, input order, owner predecessor and readiness, ordered handoff by chain, submission close and outcome. | Which finalized result held up a later serial run? |

A run can span several chains. A chain can launch several slices, including
an empty close. Count the first nonempty slice once per primary chain for
the P15 denominator. Preserve the executor's actual relationships when
publication extends an open primary. Keep serial slices and parent-gated
children distinct. A logical submission is not a native queue call.

Use explicit relationships to join producers. A signal marker immediately
before `Trigger` bounds dependency time. Report the remaining interval to
job start separately. Where another prerequisite or prior slice can still
block, label readiness unresolved. Do not infer causation from adjacent
timestamps or add overlapping waits into a frame-time estimate.

### Capture and export

Use one bounded capture allocation split into single-writer thread slots.
Claim a slot once on first use per session. Cache only a generation and
slot index across calls. No shared counter per event, per-item allocation,
formatting, file I/O or lock on the recording path. Do not wrap over older
events. Count dropped events and exhausted slots. Mark the capture
incomplete and reject it for dependency conclusions.

After drain, export a small versioned binary file with explicit field sizes,
byte order, clock unit, enabled mask, call identity, stream sizes and loss
counts. Include only copied labels. Avoid raw C++ struct dumps. Use fixed
records or a bounded label section without a schema generator, compression
or compatibility readers. Keep trial settings, output assertions and whole-call
timings in the fixture. The Python reader can still emit summary CSV.
Reject invalid sizes, unknown versions and truncation before analysis.

## Implementation Stages

### Stage 0: Freeze the comparison and deletion list

- [x] Pin the [P15 receipt](../../RHIRecordingOverlapTuning.md#stage-1-results)
  and its `calls.csv` and `events.csv` hashes. If local artifacts are
  missing, repeat the old fixture at `6c34ea5eb` before removing its sink.
  Preserve results under ignored `Build/` or CI. No permanent legacy decoder.
- [x] Check the list move, prefix detach, publication, chain extension,
  early release and cancellation sites. Choose the smallest stable IDs
  and confirm which events can share an existing record. Verify where the
  host already drains and where producer threads can outlive a capture.
- [x] Size slots from the retained workload after eliminating allocation
  detail. Record the bound, writer count and overflow behavior. Confirm
  shared build flags across RHI, RenderCore, Renderer, backends and tests.
  Search source and test roots of Engine, Sandbox and RoadWeaver for the
  affected APIs and temporary helpers before choosing deletion sites.

Exit with a reproducible reference, field-to-producer map, capture budget
and a concrete list of old code to delete. Resolve deviations here.

### Stage 1: Prove bounded capture and decoding

Depends on Stage 0.

- [x] Implement the compile guard, channel mask, typed records, bounded
  writer and post-drain export in RHI. Exercise the reader with generated
  examples before adding production emitters. Keep the new path disconnected
  from the old sink. Never run two writers on one measurement.
- [x] Test disabled argument evaluation, each mask, two concurrent writers,
  repeated sessions on reused threads, tied timestamps, nested start rejection,
  cancellation, slot and event overflow, bad versions and truncated files.
  Verify no stale session references after teardown.
- [x] Check a Shipping consumer and RHI object for absent tracing calls,
  symbols and storage. Confirm that non-Shipping builds without Tracy can
  still produce and decode a small capture.

Exit when a bounded round trip preserves per-thread order, loss is visible
and no capture requires Tracy or an additional worker.

### Stage 2: Replace the temporary probes at their owners

Depends on Stage 1. Migrate producers and consumers together.

- [x] In `RDGExecution.cpp` associate owned and shared lists with pass
  execution. In `MeshDrawCommandInstancing.cpp` keep the existing Tracy
  joins and only supply missing child association. Cover both complete
  and already-open passes without adding draw-level events.
- [x] In `RHICommandList.cpp` record publication, eligibility, chain
  formation, effective mutation binding and signal, job execution, ordered
  collection and close. Prefer executor boundaries. Remove generic node
  tracing from `RHITaskPipe.h`. Keep a predecessor reference only where
  the executor needs it to explain the observed edge.
- [x] Remove `RHITrace::Sink`, `Mark`, `FScope` and
  `RHI/Public/Diagnostics/RHITranslationTrace.h`. Delete the temporary
  `MutationKind`, `MutationCount`, `SerialCause` and `ComputeDispatches`
  storage and writes. Keep only the minimal guarded facts needed at
  dispatch. No string-valued reason fields or compatibility adapters.
- [x] Remove temporary detail from Vulkan `VulkanContext.cpp`,
  `VulkanDescriptorSets.cpp`, `VulkanPendingState.cpp` and `VulkanQueue.cpp`.
  Use existing backend totals for pool and submission checks. Keep Tracy
  submission and wait zones. No event per descriptor, draw or barrier.
- [x] Replace `FTranslationCapture` and raw CSV callbacks in
  `StaticMeshRenderPreparationVulkanTests.cpp`. Remove the join sink in
  `GPUSceneTests.cpp`. Retire `DURIN_P15_OUTPUT` and document one fixture
  selection and output path for the replacement. Migrate
  `SummarizeTranslation.py` to the binary input and keep interval checks.
  Preserve the independent `FRHIRenderPassTranslationProbe` controls for
  forced serial, split budgets, lifetime tests and unrelated consumers.

Exit when the fixture and reader use one format. Search all workspace
source and tests for old symbols, environment switches, orphan includes
and duplicate emitters. Historical receipts may retain original names.

### Stage 3: Verify attribution and hand off to P16

Depends on Stage 2.

- [x] Follow the [build](../../../Agents/BuildAndRun.md) and
  [test](../../../Agents/Testing.md) workflows. Validate affected consumers,
  including `RHICommandListTests`, `RHIThreadTests`, the cold parallel draw
  case in `RendererSceneContractTests` and the retained Vulkan fixture.
  Cover delayed publication, reverse completion, held handoff, parent begin,
  unrelated-buffer mutation, already-signalled and unused fences. Confirm
  the reader identifies the deliberately held edge and rejects lost data.
- [x] Repeat the paired and split [P15 protocol](../../RHIRecordingOverlapTuning.md#measurement-contract)
  with the same scene, workers, readbacks and output checks. Keep first-ready
  separate. Verify grouping, texture gate provenance, child dependencies
  and submit counts. Explain drift from the reference below. Check a
  representative job from pass association through owner handoff by ID.
- [x] Compare disabled, structural-only, Tracy-only and combined capture.
  Verify the existing Tracy timeline and frame marks. Report records,
  bytes, lost events and capture overhead per call. Check inactive behavior
  separately from compiled-out Shipping. Busy-host times are diagnostic.
  No timing threshold or optimization experiment is part of this migration.
- [x] Update the [profiling guide](../../../Development/Build/Profiling.md),
  the P15 reproduction pointer, roadmap and P16 handoff. Record revision,
  artifact locations, test selections, exclusions and remaining platform
  limits. Validate documentation and plan lifecycle before closure.

The reference automatic call had ten ordinary lists in eight primary
chains, two child chains and seven native submits. Shadow and AO Select
shared a chain in each render. All 2,880 primary chain entries referenced
texture mutations, with 2,530 pending at enqueue. Forced splitting exposed
overlap without removing the eight gate groups. The single-render control
had five ordinary lists in four chains. These explain the expected
relationships. Exact pending counts, overlap percentages and milliseconds
vary with scheduling and are unsuitable as test assertions.

Exit with a loss-free structural capture, equivalent outputs, unchanged
submission behavior, working Tracy and no temporary sink. P16 may then
change state inputs against this reference.

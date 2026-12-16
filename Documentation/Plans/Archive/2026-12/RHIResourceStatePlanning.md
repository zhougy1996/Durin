# RHI Resource State Planning Plan

Summary: Use explicit RDG and RHI access pairs to encode ordinary Vulkan barriers independently of shared state while preserving ordered validation and publication.

Last reviewed: 2026-12-16

Status: Archived
Completed: 2026-12-16

## Current Status

P16 of the [recording and translation roadmap](../../../Roadmaps/RHICommandRecordingAndTranslation.md).
Stages 0–4 are complete. [Stage 1 results](#stage-1-results) link the
[P15.5 reference](RenderTracing.md#current-status) to declared texture ranges.
[Stage 2 results](#stage-2-results) cover value-only encoding.
[Stage 3 results](#stage-3-results) cover ordered publication and failure
atomicity. [Stage 4 results](#stage-4-results) replace the split version
snapshot and qualify serial replay. The [P17 matrix](#p17-admission-matrix)
limits the first worker proof to stable, exact barriers.
Admission, barrier placement, warmup and submission policy are unchanged.

## Goal

For an ordinary, exact, same-queue transition, construct the native barrier
from recorded inputs and stable resource metadata. Give one ordered owner
responsibility for checking and advancing logical state. Prove these two
operations can be separated while transition lists still run serially.
P17 changes eligibility and fences. P18 changes where RDG records barriers.

## UE 5.8 reference and Durin decisions

Compared Durin `d1dc667b1` with installed UE 5.8.0, CL 53629095,
`++UE5+Release-5.8`. Paths below are relative to `Engine/Source/Runtime`.
Line numbers identify the inspected revision. Use the symbols when moving
to another revision.

| UE source | Observation and decision |
| --- | --- |
| `RenderCore/Private/RenderGraphBuilder.cpp`, 4395–4439 and 3944–3976 | RDG derives before/after access from scheduled uses and builds RHI transitions in batches. Reuse Durin's existing subresource history and coalescing. Resolve physical backing once it is available. |
| `RenderGraphBuilder.cpp`, 2993–3046 and `ExecutePassPrologue`, 3424 | A parallel set executes passes and their barrier batches on its list. Prepare portable inputs that can travel with a list. Leave pass placement to P18. |
| `RHI/Public/RHICommandList.h`, 2739–2778 and `RHI/Private/RHICommandList.cpp`, 913–960 | Deferred Begin/End record transition references. Explicit lock fences advance `LastMutate`. Prior jobs, parent/child events and previous submission close have distinct purposes. Ordinary state changes need no permanent global CPU fence once their consumers are safe. |
| `VulkanRHI/Private/VulkanBarriers.cpp`, `RHICreateTransition`, 643–672, access mapping at 854–864 and Begin/End at 1632–1669 | Creation retains transition information and pipeline direction. Access pairs drive native mapping. Context execution handles split and cross-queue synchronization. Keep native details in the backend and allow late lowering. |
| `VulkanRHI/Private/VulkanDevice.h`, `SupportsParallelRendering`, 574 and `VulkanRHI.cpp`, 956–965 | Separate depth/stencil layouts, synchronization2, render pass support and thread settings affect UE eligibility. Prove Durin's actual capability paths independently. |

Adopt the ownership split. UE's transition object shape, particular capability
test and tracker implementation need no compatibility layer in Durin.

## Selected design

### One source of transition intent

Use `RDGInternal.h` history, `RDGCompile.cpp` coalescing and
`RDGExecution.cpp` backing resolution under `RenderCore/Private/RDG`.
Preserve merged read masks, pass-managed result access, final exports,
last users, actual queue selection and already-lowered handoffs. Never
emit both a queue transfer and an ordinary barrier for the same event.

Start with `FRHIBufferTransition` and `FRHITextureTransition` in
`RHI/Public/RHITransition.h`. The owned batch already carries the resource,
range, `ExpectedBefore`, `RequiredAfter` and discard intent. Use the actual
pipeline and queue family from the execution context. Add data only for a
demonstrated missing input. Keep graph IDs and Vulkan types out of the
portable command. Manual and graph producers share one representation.

| Input | Treatment |
| --- | --- |
| Exact uniform source on a stable backing, same queue and valid ownership | Lower directly from the access pair. Include disjoint bytes, aspects, mips and layers. Repeated writes can require synchronization even when access is unchanged. |
| Exact source with `bDiscardContents` | Preserve all source stages and accesses. Only discard contents where legal. An undefined old layout never grants permission to skip synchronization. |
| `None`, texture `Tracked`, compatibility `Discard` or a mixed source | Distinguish genuinely uninitialized storage from unresolved history. Resolve from the ordered owner where required. Preserve every contributing access and split differing preserved layouts. Reject unsupported combinations. Remove wildcard uses that can supply exact input. |
| Imported, pooled or aliased storage, swapchain images, pass-managed changes | Establish physical identity and initial state at the real boundary. Keep unresolved first use ordered. Resume exact handling only after a proven state. Never reuse a graph-local assumption across backing reuse. |
| Queue release/acquire, split barriers, upload, readback, host writes, present | Keep actual side effects and synchronization ordered. Audit how each updates the same authority. Do not generalize ordinary admission to these operations. |

### Ordered checks and independent encoding

1. Validate descriptor shape and ownership of recorded references. Resolve
   missing information at the ordered boundary. Check the entire batch
   against its logical predecessor, including family ownership and released
   ranges, before recording it. Preserve resource-qualified diagnostics.
2. Encode using only exact inputs, stable native handles, immutable device
   capabilities and the assigned context. Reuse `MapVulkanResourceState`.
   Choose synchronization2 or legacy once. Produce only the active native
   form. No shared tracker reads, claims, writes or global lock in this step.
3. After successful recording, the ordered owner applies the checked result
   once. Keep the existing serial replay point for P16. A rejected batch
   leaves state unchanged. Never expose a failed or canceled suffix.
   Preserve earlier committed work and the existing submission failure
   policy. CPU state publication cannot retire GPU resources.

For A writing a range and B reading it, B's barrier source is the write
declared by the schedule. B can construct its barrier before A encodes.
Validate A then B in logical order. Submit A before B with the required GPU
dependency. An invalid A invalidates dependent unpublished work. This example
requires neither a second global tracker nor a per-list resource snapshot.

In P16, use the batch itself as the ordered state change. P17 may need a
compact ordered record of uses and effects that outlives the list. Before
moving publication, prove how bindings and attachments observe preceding
changes within a list and across lists, including uses without barriers.
If an input is still implicit, keep that operation ordered. Never retain
whole command lists to solve a state lifetime problem.

### Replacement policy

The [current transition contract](../../../Runtime/Rendering/RHI/RHIResourceTransitions.md)
describes the starting point. Revise enforcement location, APIs and tests
together when responsibilities move. Preserve correct synchronization,
diagnostics, lifetimes and observable ordering. Remove redundant tracker
queries, duplicate lowering and obsolete adapters once callers migrate.
No parallel shadow state database, permanent dual execution, general
rollback log or extra scheduler. Use comparison code only in tests.

## Implementation Stages

### Stage 0: Map state authority and freeze the reference

- [x] Trace an exact buffer, sampled texture, tracked import and reused
  backing from declaration through final export and next use. Record where
  the first reliable state, queue and physical identity become available.
- [x] Inventory shared reads and writes in Vulkan `VulkanContext.cpp`,
  `VulkanPendingState.cpp`, `VulkanBuffer.cpp`, `VulkanTexture.cpp`,
  `VulkanQueueTransfer.cpp` and `VulkanViewport.cpp`. Include attachment
  entry, descriptors, copies and indirect draws. Identify checks compiled
  out of Release. Correctness must survive their absence.
- [x] Compare Metal `Private/MacOS/MetalResourceState.cpp` and direct RHI
  callers. For any shared API change, search all workspace source and test
  roots in `Durin.dworkspace`. Record migration and deletion sites.
- [x] Link the unchanged P15 reference and choose representative exact
  and unresolved batches. Record any missing input and its smallest owner
  before adding fields. Resolve design deviations here.

Exit with a producer/consumer table, ordered boundaries, test selections
and the reference revision. No timing threshold gates the architecture.

#### Source audit

Compared `5785c115f` before instrumentation against the UE revision above.
The following locations refer to that Durin input. The first exact access
pair already exists before Vulkan replay. Physical identity and family
ownership can become known later. No new portable descriptor field is
needed for the first same-queue slice.

| Path | Producer, earliest reliable input and ordered consumer |
| --- | --- |
| Exact buffer | `RDGInternal.h` 353–394 initializes history from the declared input, merges reads and tracks a managed pass's result. `RDGCompile.cpp` 845–847 emits the byte interval. `RDGExecution.cpp` 31–40 resolves the retained backing. `VulkanContext.cpp` 837–919 validates, rescans intervals for the source, then claims and applies. After exact validation the second scan is redundant. Keep the final export in the same history. |
| Sampled texture | `RDGCompile.cpp` 584–608 coalesces compatible layers and mips. Preserve the full merged read mask for barriers. `VulkanResourceState.cpp` 361–397 and `VulkanContext.cpp` 929–1012 can use the exact pair once verified. A sampled binding can check a subset. Attachment entry and subsequent descriptor reads are consumers even without another barrier. |
| Tracked external texture | `RDG.cpp` 340–356 accepts the import and `RDGExecution.cpp` 265–270 binds the external object. `RHIResources.cpp` 1038–1047 restricts `Tracked` to one aspect, mip and layer without discard. Resolve that first source in order, keep coalescing disabled there, then use the explicit result. Final access cannot be a wildcard. The next graph must honor the exported state or resolve its own tracked import. |
| Reused storage | `RDGInternal.h` 115 defaults to discard. `RDGExecution.cpp` 175–230 establishes backing and alias ancestry per execution, 395–451 acquires resources and records alias barriers. Discard can omit preserved layout but still needs all overlapping source accesses. Resolve against the physical predecessor. Never reuse that answer on the next execution. |

`RDGExecution.cpp` 286–294 marks handoffs already lowered for queue
transfer. Use the actual execution queue after fallback. In Vulkan,
`VulkanQueueTransfer.cpp` 151–229 stages and commits ownership changes.
`VulkanContext.cpp` 48–75 and 1067–1075 handle split sources and results.
Keep those paths distinct. `VulkanViewport.cpp` 62/83 swaps tracker identity
with the acquired back buffer. `VulkanBuffer.cpp` 235–271 and
`VulkanTexture.cpp` 506–676 use prior state for writes, staging and
readback restoration. Keep these ordered until their inputs are explicit.

`VulkanContext.cpp` 113, 589–621 and 1299–1442 check attachments, copies,
indirect, vertex and index ranges. `VulkanPendingState.cpp` 337/705 checks
descriptor state. Moving only barrier writes would leave these readers
racing. `Core/Public/Misc/Build.h` enables `DO_CHECK` in Debug **and**
Release. `checkf` disappears in Shipping, `require` remains. Source selection
and ownership must work without diagnostic expressions. Metal
`MacOS/MetalResourceState.cpp` validates batches before applying results.
Keep its ordered implementation and test equivalent outcomes if shared
semantics change.

The workspace search covered Engine, Sandbox and RoadWeaver source and
tests. Direct transition consumers include Engine, Renderer, RenderCore,
MonaImGui and editor producers. No direct matches in Sandbox or RoadWeaver.
Keep `RHITransition.h` unchanged for the first slice. Remove redundant
exact-source queries from both Vulkan barrier variants together. Keep the
mixed and tracked resolver. Use the Stage 1 RDG and RHI suites, Stage 2
Vulkan transition cases and Stage 3 command-list and queue controls.
No change to the UE comparison or additional state authority is needed.

### Stage 1: Prove exact inputs at the producer boundary

Depends on Stage 0 and the [P15.5 handoff](RenderTracing.md#stage-3-verify-attribution-and-hand-off-to-p16).
Use the verified capture for before/after comparisons. Keep transition
correctness independent of whether profiling is enabled.

- [x] Extend `RenderCoreTests/Private/RDGTests.cpp` and RDG qualification
  coverage for merged reads, write-after-write, separate planes, adjacent
  layers, tracked imports, pass-managed results, export and queue fallback.
  Check exact pairs and ranges after resolution, including events excluded
  by the lowering mask. Exercise two executions with different backings.
- [x] In `RHITests/Private/RHIResourceTransitionValidationTests.cpp` cover
  exact and unresolved states, invalid overlap, overflow, wrong aspects,
  stale expected state and release before acquire at their owning layers.
  Verify that recording copies inputs and retains resources.
- [x] Eliminate producer ambiguity where the source is known. Migrate
  affected callers and remove obsolete overloads. If current descriptors
  suffice, leave the public API unchanged.

Exit when every selected use has exact input or a named reason for ordered
resolution. No second graph traversal or per-subresource command expansion.

#### Stage 1 results

Tested the Stage 1 changes on `aba82dd34` in Win64 Release Editor. Rechecked
the installed UE 5.8 sources above. RDG supplies the access pair, Vulkan
maps it, and command list translation has distinct parent and mutation
prerequisites. Durin already preserves the information needed at the
producer boundary. No transition overload, descriptor or scheduling change
was necessary. The only new runtime record joins a captured RDG texture
batch to its list and scheduled pass after lowering.

**Resolved inputs**

- Replayed two matching graphs with distinct retained textures. A tracked
  import kept one preserving entry per layer. Once written, both layers
  coalesced for the repeated write, merged graphics and compute reads,
  and export to transfer read. The stencil-only test retained both mips
  and layers without touching depth. Managed reads exported their actual
  result without adding a graph entry barrier.
- A 16-byte read in a 64-byte buffer retains whole-buffer state. An
  independent queue received exactly the two resolved ownership transfers
  and no ordinary duplicates. Each release preceded its matching acquire.
  The graphics fallback emitted the initial full transition and one split
  whose end supplied the final transition. Neither path lost a range.
- Keep tracked imports, unknown physical predecessors of transient
  storage, mixed history and external outputs ordered. A first-use
  discard does not supply the predecessor's synchronization scope.
  The shadow target already enters with an explicit graphics read.
  Preserve that source even when clearing. No selected wildcard had
  an independently proven exact replacement.

**RenderTracing evidence**

Repeat the [Vulkan fixture and reader](../../../Development/Build/Profiling.md#rendertracing).
Local inputs and reports are under `Build/RenderTracing/state1/`.
The 1,464 exported calls were loss-free. Both readbacks matched. Across
360 paired automatic calls, 2,524 of 2,880 primary chain entries were
pending at enqueue and each call retained seven native submits. Host
timings remain diagnostic. The following range checks come from a separate
unmeasured first-ready snapshot, call 2904, graph 200591.

| Consumer | Source list and task | Recorded texture relationship |
| --- | --- | --- |
| Shadow Cascade0 and AO Select | 200605 / 656117, already ready | Chain 202256 shared a prologue. Batch 8 transitioned shadow depth from shader read to depth write. Batch 9 transitioned normals and surface from transfer read to shader read and discarded selector contents for attachment output. Shadow matched only batch 8. Select matched only batch 9. |
| AO Evaluate | 200606 / 656122, pending | Selector attachment to sampled read, first use of raw output with discard. |
| Horizontal filter | 200607 / 656126, pending | Raw attachment to sampled read, first use of scratch output with discard. |
| Vertical filter | 200608 / 656132, pending | Scratch attachment to sampled read, raw sampled read to attachment with explicit discard. |

All five primary lists matched a batch on their source list. Seven of the
ten matching entries have exact before states. The three first uses need
ordered source resolution. The final batch alone misses the shadow input.
An overlapping declaration explains a state requirement, but cannot prove
a CPU wait is necessary. This audit cannot rule out physical aliasing or
hidden backend accesses. Do not remove the mutation gate on this evidence.

**Validation**

Release Editor passed 221 `RenderContractTests FRDGTests.*`, 9
`RHIResourceTransitionValidationTests`, all 3 `RDGQualificationTests`
with `--mode qualification`, and the RHICommandListTests descriptor
ownership and lifetime case. VulkanRHIIntegrationTests passed 11
`FVulkanResourceTransitionTests`, 6 `FVulkanQueueOwnershipTests`
and both shared queue transfer round trips. The owner rejected acquisition
before release, tracked access during release and stale exact input after
a single-plane update. Shipping Game built RenderCore and its RHI dependency.
Metal and full workspace qualification were outside this Win64 stage.

### Stage 2: Isolate Vulkan barrier encoding

Depends on Stage 1.

- [x] Separate batch checks and publication in `VulkanContext.cpp` from
  native mapping in `VulkanResourceState.cpp`. Route exact sources directly
  through the pure mapping. Restrict interval or subresource source queries
  to unresolved cases. Use one lowering path after resolution.
- [x] Compare native stage masks, access masks, layouts, ranges and queue
  indices against explicit expectations in `VulkanResourceTransitionTests.cpp`.
  Cover both supported barrier modes, combined reads, discard after writes,
  nonuniform sources and depth/stencil. Compare against the old calculation
  only where its semantics are valid.
- [x] Construct B before A on independent test inputs. Verify identical
  encoded fields in either order and zero calls to shared state during
  exact encoding. Exercise simultaneous construction with isolated output
  storage. Do not submit the reversed sequence.

Exit with a tested encoder whose inputs exclude mutable tracker state.
Keep actual transition execution serial.

#### Stage 2 results

Tested the Stage 2 changes on `c69865225`. Rechecked UE 5.8
`VulkanBarriers.cpp` at transition creation, access mapping and Begin/End.
Durin resolves native metadata during serial replay. The ordinary and
same-queue split paths now share preparation. Checked access comparisons
and ownership remain in the context. Exact inputs bypass the second
tracker scan for source masks. History remains necessary for `None`,
texture `Tracked` and wildcard `Discard`. The two value encoders accept
no resource wrappers, callbacks, trackers or device references. Only
legacy stage accumulation writes caller-owned storage.

On Win64 Release Editor, `VulkanRHIIntegrationTests` passed 15
`FVulkanResourceTransition*` and 6 `FVulkanQueueOwnershipTests.*` cases.
The encoder tests used inert handles and explicit expected native fields,
including merged reads, depth/stencil, discard, mixed sources and 64-bit
offsets. Constructing B before A, A before B and concurrently with local
outputs yielded identical barriers. These tests never submit commands.
Both native forms were checked directly. No legacy-only device was required
or claimed. Shipping Game built `VulkanRHI`.

All seven `VulkanQueueQualificationTests --mode qualification` cases
passed on the GTX 1060. Native split versus full barriers, aliasing and
RDG split across submission batches passed inline and threaded.
Stage 3 still owns failure atomicity and lifetime coverage. No queue
transfer, scheduler or publication changes were made here.

Repeated the [Stage 1 fixture](../../../Development/Build/Profiling.md#rendertracing)
in `Build/RenderTracing/state2/`. Pixels and GBuffer matched the serial
control. All 1,464 exported calls decoded without loss and retained seven
native submits. Each of the 360 automatic calls had ten primary lists in
eight chains and sixteen children in two chains. Pending entries changed
from 2,524 to 2,533 of 2,880. The separate audit matched Stage 1's
`states.csv`, ten overlapping ranges, consumer-to-batch relationships and
logical predecessor sequence after excluding run-specific IDs and readiness.
These checks do not qualify performance or concurrent submission.

### Stage 3: Integrate ordered validation and publication

Depends on Stage 2.

- [x] Validate a complete batch before any claim or native emission. Prove
  that an invalid last entry leaves earlier ranges and ownership unchanged.
  Apply the accepted batch once. Check disjoint intervals, merged reads,
  released ownership, discard and the next direct consumer.
- [x] Exercise A → B, disjoint A/B, a binding between transitions,
  attachment entry, export then import and an intervening upload. Verify
  inline and threaded outcomes, cancellation before replay, failed
  recording, prefix preservation and delayed GPU retirement.
- [x] Check `RHICommandListTests.cpp` and Vulkan queue qualification for
  unchanged submission order and waits. Keep current serial admission for
  transitions. Remove duplicated exact-source scans and temporary probes.
  List remaining mutable reads by operation for P17.

Exit when ordered replay consumes the independent encoder with one state
authority and no new fence, drain, context or native submission per batch.

#### Stage 3 results

The previous split fallback could publish buffers before detecting a stale
texture. RHI descriptor checks now run in Shipping too. On the serial owner,
`FVulkanTransitionBatch` borrows both spans and validates all access and
ownership before recording. Ordinary barriers and the full fallback publish
only after recording returns. Native split Begin validates without claiming.
End revalidates before the wait and publishes once. No new tracker, worker,
fence, drain, context or submission was added.

Local UE 5.8 `VulkanBarriers.cpp` (926 and 1653–1673) reads the current
allocation for buffer barriers and orders waits before acquire at End.
`VulkanBuffer.cpp` (447–455) orders allocation replacement through a
multi-pipeline command with a thread fence. Durin retains its existing
`GetBufferVersions()` because split Begin can pin a dynamic write range
and its backing through End. The batch rejection guarantee is local to Durin.

Win64 Release Editor passed 203 command list, 9 transition validation and
14 RHI thread cases. Vulkan integration passed 17 transition, 6 ownership
and 7 selected completion cases. All 7 queue qualification cases passed.
Shipping Game built `VulkanRHI`. A stale final buffer or texture prevented
recording, including in a mixed batch. An injected exception in the recording
callback preserved access, unclaimed ranges and the completed prefix.
These tests cover tracker publication, without simulating driver rollback.
Inline and threaded tests exercised binding between transitions, partial
upload, disjoint ranges and attachment export followed by reimport. The
command list and completion suites cover cancellation and fence retirement.

Repeated the [Stage 1 fixture](../../../Development/Build/Profiling.md#rendertracing)
under `Build/RenderTracing/state3/`. All 1,464 exported calls retained
seven native submits. All 360 automatic calls retained ten primary lists
in eight chains and sixteen children in two chains. Pending entries varied
from 2,533 to 2,521 of 2,880. Stage 2 and Stage 3 agreed on `states.csv`,
ten overlapping ranges, conflict relationships excluding run IDs and
readiness, and the audit submission predecessor sequence. No timing gate.

Mutable reads still owned by serial replay for P17 include the following.

- Barrier preparation reads family ownership, access for validation,
  history for unresolved sources, current backing and offsets, depth and
  present layouts. Split events also depend on captured write ranges,
  queue identity and End revalidation.
- Descriptor binding in `VulkanPendingState.cpp` and attachments, index,
  indirect and copy operations in `VulkanContext.cpp` read live views,
  backing or range state.
- Upload and readback in `VulkanBuffer.cpp` and `VulkanTexture.cpp` depend
  on host writes, staging and restoration state. Aliasing and reuse depend
  on the previous occupant and lifetime.
- `VulkanQueueTransfer.cpp` owns release and acquire snapshots.
  `VulkanViewport.cpp` depends on the acquired image and presentation state.

### Stage 4: Qualify and hand off independent translation

Depends on Stage 3.

Stage 4 decision. A disjoint patch can materialize a dynamic page prefix
between Begin and End. The Stage 3 snapshot would then publish to an old
tracker. Use the existing full barrier at End for batches containing
`CPUWriteDiscard` buffers. This follows the single-queue no-event path in
UE `VulkanBarriers.cpp` (1456–1462). The eligibility rule is Durin's.

- [x] Follow the [build](../../../Agents/BuildAndRun.md) and
  [test](../../../Agents/Testing.md) workflows. Validate affected RenderCore,
  RHI, VulkanRHI and renderer consumers. Include all affected projects
  for shared changes and qualify Metal on macOS if its contract changes.
  Record unavailable device paths and leave affected gates open.
- [x] Run validation-enabled Vulkan correctness checks separately from
  the matched P15 workload using P15.5 tracing. Verify output, barrier counts and ranges,
  command storage, retained bytes, submission counts and ordering.
  Explain changed counts and investigate regressions beyond control noise.
  Worker overlap is a P17 outcome.
- [x] Update [resource transitions](../../../Runtime/Rendering/RHI/RHIResourceTransitions.md),
  [command execution](../../../Runtime/Rendering/RHI/RHICommandExecution.md)
  and [graph execution](../../../Runtime/Rendering/Pipeline/RenderGraphExecution.md)
  where behavior changed. Record tested revision, selections, capabilities,
  reproducible artifact locations under ignored `Build/` or CI, exclusions
  and remaining dependencies. Update the roadmap and validate lifecycle.
- [x] Hand P17 an explicit admission matrix for exact and unresolved
  operations, the ordered validation point, failure boundaries and proof
  required to remove each mutation. Include within-list binding checks,
  retirement of ordered records and reverse-completion tests.

Exit with reproducible structural evidence and no reliance on a timing win.
Open P17 only for paths with complete state inputs and identified consumers.

#### Stage 4 results

Tested `253452a95` plus this stage's code on Win64 Release Editor,
GTX 1060 6 GB, Vulkan 1.4.312. Shipping Game built `VulkanRHI`.
Changes are private to Vulkan plus an RHI comment. No shared API or
Metal change. Metal and legacy-only hardware were not exercised.
Stage 2 provides direct legacy encoder coverage.

UE 5.8 resolves the current allocation while converting barriers. Durin
now drops `CaptureBufferVersions`, `GetBufferVersions` and both snapshot
vectors. On an event-capable queue Begin still checks the batch and
records queue identity. Discard-capable batches defer emission to End.
The [memory contract](../../../Runtime/Rendering/RHI/VulkanMemoryAndGPUCompletion.md#dynamic-vertex-and-index-discard-writes)
keeps binding and GPU leases independent of the transition. Cross-queue
snapshots remain unchanged.

Evidence under ignored `Build/RenderTracing/` follows the linked workflows.

- `s4t0.log` through `s4t2.log` cover RHICommandListTests (203),
  RHIResourceTransitionValidationTests (9) and RHIThreadTests (14).
  The open-wave storage case retained one 16 KiB block at the blocked
  suffix in both modes, then zero block bytes after drain. Upload cases
  check retained payload accounting separately.
- `s4t3.log` through `s4t5.log` cover VulkanRHIIntegrationTests with
  `FVulkanResourceTransition*` (17), `FVulkanQueueOwnershipTests.*` (6)
  and seven completion cases selected by Retirement, Cancel, Prefix or
  SharedRHIQueueTransferRoundTripsOn. `s4contract.log` covers 312
  RenderContractTests, `s4rdg.log` three RDGQualificationTests.
- `s4queue.log` covers nine VulkanQueueQualificationTests in qualification
  mode. Validation and native events were enabled. Inline and threaded
  tests verified ordinary event use and full End for a 16-byte mapped
  prefix moved by a write at byte 32. The prefix became vertex-readable
  on the current allocation and the patch remained transfer-written.
  `s4ship.log` records the Shipping build.
- Separately repeated the [RenderTracing fixture](../../../Development/Build/Profiling.md#rendertracing)
  in `state4/` with `state4.log` and `state4-report.txt`. Pixels and
  GBuffer matched. Against `solo/` and `state3/`, all 2,904 samples
  matched on live bytes (36,789,392), descriptor counts and list counts.
  Grouping `chains.csv` by call, role, name and command count gave the
  same 24,024 rows and 718,872 commands. All 1,464 loss-free exports
  retained seven native submits. Pending texture entries varied from
  2,521 to 2,529 of 2,880. No timing or worker overlap claim.
- In the separate audit, Stage 3 and 4 matched on all 14 recorded texture
  batches, including one epilogue entry. `states.csv` matched on 33
  non-final ranges and 67 uses. `conflicts.csv` retained ten overlaps
  after excluding task, readiness, source list and chain IDs. Submission
  predecessor ordinals and begin-frame flags matched in `states.drt`.
  These are RDG and RHI counts, not driver instruction counts.

#### P17 admission matrix

Start with ordinary barrier-only primaries on one physical queue. P16
admits no new worker lists. Eligibility belongs to the whole list,
including uses that emit no transition. Keep the existing serial path if
any operation lacks the evidence below.

| Operation | P17 entry and proof before removing its mutation fence |
| --- | --- |
| Exact buffer interval or image aspect, mip and layer range | First candidate. Require retained stable handle, offset, layout policy, exact source and destination, known family and no pending transfer. Prove merged reads, repeated writes and disjoint intervals against serial results. Exact discard may drop contents only if the prior scope is known. |
| Binding, descriptor, attachment, draw, indirect or copy | Keep ordered until every use sees earlier effects in that list and its predecessor. Test A → bind → B, read subsets, stale views, attachment load and export/import including a use without a barrier. |
| None, Tracked, wildcard discard, mixed history or first use after reuse | Keep ordered until the actual predecessor supplies all source scopes and preserved layouts per range. Reject ambiguity before admission. |
| Upload, mapped write, discard-capable backing or readback | Keep ordered through commit, materialization, binding refresh and restoration. Prove native identity, offsets and GPU leases across rename before admitting a dependent list. |
| Split, alias, ownership transfer or presentation | Keep ordered. Require matching event or full End, alias predecessor, release/acquire identity and waits, or acquired image lifetime respectively. Preserve parent/child edges and previous submission close. |

Use the common executor. A worker may encode private, unpublished output.
The ordered owner must validate the entire batch against the last committed
predecessor before accepting it. Publish once after recording succeeds,
before any dependent use or submission. Reject stale or released tails,
cancel dependent unpublished work and preserve the committed prefix.
Keep native submission failure policy unchanged. Retire CPU use records
on consumption or cancellation, independent of list storage. Keep GPU
leases through fence retirement.

Force B to finish before A with gates, then reverse the order. Test
independent and overlapping ranges, failed A, canceled B and delayed GPU
completion. Compare order, waits, pixels, range state, storage and release
counts with serial execution. Remove only the proven mutation fence.
Leave scheduling and RDG placement unchanged for this first proof.

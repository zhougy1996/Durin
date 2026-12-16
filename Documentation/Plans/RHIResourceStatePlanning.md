# RHI Resource State Planning Plan

Summary: Use explicit RDG and RHI access pairs to encode ordinary Vulkan barriers independently of shared state while preserving ordered validation and publication.

Last reviewed: 2026-12-16

Status: Active
Completed:

## Current Status

P16 of the [recording and translation roadmap](../Roadmaps/RHICommandRecordingAndTranslation.md).
Stage 0 is complete. The [P15 measured reference](RHIRecordingOverlapTuning.md#stage-1-results)
identifies effective texture dependencies on the ordinary path.
[P15.5 RenderTracing](RenderTracing.md#current-status) reproduced all eight
gate groups. Stage 1 is next. Use the [current fixture](../Development/Build/Profiling.md#rendertracing)
to compare exact transition inputs against source list, task and consumer
chain. A pending fence alone does not establish a resource conflict.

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

The [current transition contract](../Runtime/Rendering/RHI/RHIResourceTransitions.md)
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

- [ ] Extend `RenderCoreTests/Private/RDGTests.cpp` and RDG qualification
  coverage for merged reads, write-after-write, separate planes, adjacent
  layers, tracked imports, pass-managed results, export and queue fallback.
  Check exact pairs and ranges after resolution, including events excluded
  by the lowering mask. Exercise two executions with different backings.
- [ ] In `RHITests/Private/RHIResourceTransitionValidationTests.cpp` cover
  exact and unresolved states, invalid overlap, overflow, wrong aspects,
  stale expected state and release before acquire at their owning layers.
  Verify that recording copies inputs and retains resources.
- [ ] Eliminate producer ambiguity where the source is known. Migrate
  affected callers and remove obsolete overloads. If current descriptors
  suffice, leave the public API unchanged.

Exit when every selected use has exact input or a named reason for ordered
resolution. No second graph traversal or per-subresource command expansion.

### Stage 2: Isolate Vulkan barrier encoding

Depends on Stage 1.

- [ ] Separate batch checks and publication in `VulkanContext.cpp` from
  native mapping in `VulkanResourceState.cpp`. Route exact sources directly
  through the pure mapping. Restrict interval or subresource source queries
  to unresolved cases. Use one lowering path after resolution.
- [ ] Compare native stage masks, access masks, layouts, ranges and queue
  indices against explicit expectations in `VulkanResourceTransitionTests.cpp`.
  Cover both supported barrier modes, combined reads, discard after writes,
  nonuniform sources and depth/stencil. Compare against the old calculation
  only where its semantics are valid.
- [ ] Construct B before A on independent test inputs. Verify identical
  encoded fields in either order and zero calls to shared state during
  exact encoding. Exercise simultaneous construction with isolated output
  storage. Do not submit the reversed sequence.

Exit with a tested encoder whose inputs exclude mutable tracker state.
Keep actual transition execution serial.

### Stage 3: Integrate ordered validation and publication

Depends on Stage 2.

- [ ] Validate a complete batch before any claim or native emission. Prove
  that an invalid last entry leaves earlier ranges and ownership unchanged.
  Apply the accepted batch once. Check disjoint intervals, merged reads,
  released ownership, discard and the next direct consumer.
- [ ] Exercise A → B, disjoint A/B, a binding between transitions,
  attachment entry, export then import and an intervening upload. Verify
  inline and threaded outcomes, cancellation before replay, failed
  recording, prefix preservation and delayed GPU retirement.
- [ ] Check `RHICommandListTests.cpp` and Vulkan queue qualification for
  unchanged submission order and waits. Keep current serial admission for
  transitions. Remove duplicated exact-source scans and temporary probes.
  List remaining mutable reads by operation for P17.

Exit when ordered replay consumes the independent encoder with one state
authority and no new fence, drain, context or native submission per batch.

### Stage 4: Qualify and hand off independent translation

Depends on Stage 3.

- [ ] Follow the [build](../Agents/BuildAndRun.md) and
  [test](../Agents/Testing.md) workflows. Validate affected RenderCore,
  RHI, VulkanRHI and renderer consumers. Include all affected projects
  for shared changes and qualify Metal on macOS if its contract changes.
  Record unavailable device paths and leave affected gates open.
- [ ] Run validation-enabled Vulkan correctness checks separately from
  the matched P15 workload using P15.5 tracing. Verify output, barrier counts and ranges,
  command storage, retained bytes, submission counts and ordering.
  Explain changed counts and investigate regressions beyond control noise.
  Worker overlap is a P17 outcome.
- [ ] Update [resource transitions](../Runtime/Rendering/RHI/RHIResourceTransitions.md),
  [command execution](../Runtime/Rendering/RHI/RHICommandExecution.md)
  and [graph execution](../Runtime/Rendering/Pipeline/RenderGraphExecution.md)
  where behavior changed. Record tested revision, selections, capabilities,
  reproducible artifact locations under ignored `Build/` or CI, exclusions
  and remaining dependencies. Update the roadmap and validate lifecycle.
- [ ] Hand P17 an explicit admission matrix for exact and unresolved
  operations, the ordered validation point, failure boundaries and proof
  required to remove each mutation. Include within-list binding checks,
  retirement of ordered records and reverse-completion tests.

Exit with reproducible structural evidence and no reliance on a timing win.
Open P17 only for paths with complete state inputs and identified consumers.

# RHI Validation and Parallel Translation Plan

Summary: Align context validation, resource state and mutation fences with UE 5.8 so ordinary transitions travel with their consumers through the common RHI executor.

Last reviewed: 2026-12-19

Status: Archived
Completed: 2026-12-19

## Current Status

P17 of the [recording and translation roadmap](../../../Roadmaps/RHICommandRecordingAndTranslation.md)
closed on the recorded Win64 implementation, correctness and tracing evidence.
The closure decision defers the remaining device and stability checks
to follow-up work. No additional test runs were made at closure.
Stages 0 through 4 are complete on Win64. [Stage 4 results](#stage-4-results)
cover resource-level publication, resolution, validation and the removal
of temporary transfer parameters.
[Stage 5](#stage-5-integrate-parallel-translation-and-qualify-the-common-path)
has completed [validation convergence](#validation-convergence),
[5A](#single-queue-results), [5B](#binding-and-child-ownership-results),
[5C](#raster-composition-results) and [5D](#progress-and-retirement-results)
on Win64. Exact graphics barriers can travel with stable buffer copies
or a single raster pass. Primary and child bindings check physical
ownership at ordered handoff.
[5E Win64 measurements](#win64-build-and-translation-measurements)
confirm primary overlap. Automatic translation still costs more than
forced serial replay on this fixture. macOS Metal remains unverified.
The [Vulkan shutdown race](#vulkan-shutdown-race)
was reproduced independently of Durin. Candidate-driver stability remains unverified.
[P16](RHIResourceStatePlanning.md#stage-4-results) established
serial correctness and value-based encoding. The first parallel slice
includes a real copy consumer alongside its barriers.

## Goal

Translate graph-local barriers, bindings and work on the same deferred
command list. Let the existing executor choose jobs and preserve submission
order. A GPU dependency alone must not force CPU recording to wait.
Keep actual CPU mutations synchronized. Validation can diagnose incorrect
use without providing inputs required by a correct execution.

P17 owns the RHI contract needed by RDG pass lists, including surrounding
barriers. P18 owns pass grouping, prologue and epilogue placement and
scratch lifetime. Leave scheduling, budgets, warmup and tuning unchanged.
Do not introduce a barrier job, a second executor, a resource snapshot per
list, a second production state database or a dependency scheduler for validation.

## Implementation Stages

### Stage 0: Audit UE and Durin translation dependencies

- [x] Trace command classification, fences, context lifetime, validation
  and submission in both implementations.
- [x] Identify the consumers of mutable state, separate execution inputs
  from diagnostics and assign prerequisites to their owners.
- [x] Select the integration path and define the P18 boundary.

#### Source review

Compared Durin `c31a2583d` with local UE 5.8.0 CL 53629095 under
`E:/Programs/Epic Games/UE_5.8`. Paths in both trees start at
`Engine/Source/Runtime`. This is source evidence. No UE benchmark or
parallel Durin execution is claimed.

| Responsibility | UE 5.8 source and finding | Durin source and consequence |
| --- | --- | --- |
| Command list eligibility | `RHI/Public/RHICommandList.h:471–498,2739–2778` excludes immediate and lock-fenced lists and unsupported shader bundles. Deferred Begin/End retain transition references. | `RHI/Public/RHICommandList.h:256–272` and `RHI/Private/RHICommandList.cpp:548–569,1701–1716,3185–3252` classify ordinary transitions as serial **and** mark a mutation. Removing only the fence leaves the list serial. |
| Ordering | `RHI/Private/RHICommandList.cpp:843–960` groups jobs and distinguishes prior jobs, parent and child edges, LastMutate advanced by LastLockFenceCommand and conditional LastClose. | `RHICommandList.cpp:1897–1920,1988–2056,2176–2196` already orders primary handoff before serial replay. BindMutation propagates a serial command's fence to later primaries. Preserve previous close and parent edges. |
| Validation | `VulkanRHI/Private/VulkanRHI.cpp:406–413` optionally wraps Vulkan. `RHI/Private/RHIValidation.cpp:622–645,682–699,750–785,3052–3067,3715–3735` records uses, finalizes operations before context reuse and queues them by pipeline before forwarding native submission. Blocked queues resume as dependencies clear. Upload lists are explicitly excluded there. | `RHI/Public/Backend/RHIValidation.h:149–150` and `RHI/Private/RHIResources.cpp:1058–1099` check descriptor shape. `VulkanRHI/Private/VulkanTransition.cpp` validates and publishes live state during recording. Durin lacks a context-to-submission handoff for use checks. |
| Backend lifetime | `VulkanRHI/Private/VulkanCommands.cpp:933` and `VulkanSubmission.cpp:246–302,558–568` acquire contexts, finalize platform lists and enqueue them in order. | `VulkanRHI/Private/VulkanContext.cpp:262–312` already finalizes independent primary batches and child results. `RHICommandList.cpp:1995–2024` collects by chain index, seals the local prefix and skips empty native results. Handle validation-only results before that skip. |
| Native barriers | `VulkanBarriers.cpp:225–237,660–678,854–864,926–930,1456–1475` maps access pairs, uses conservative scopes for unknown and discard, reads the current allocation and permits single-queue End without an event. `VulkanDevice.h:574` checks depth/stencil layouts, synchronization2 and render pass support. | `VulkanContext.cpp:42–70,830–945` still resolves some history and requires owner replay. UE's unknown scope cannot supply a missing preserved layout. Keep capability checks and resolve physical identity before relying on native values. |
| Dynamic allocation | `VulkanBuffer.cpp:440–458` orders replacement and view refresh with an explicit multi-pipeline thread fence. | `VulkanBuffer.cpp:147–197,222–251` can replace a mapped slice even on a disjoint patch. Retain the write fence, binding leases and P16 full End for discard-capable batches. This eligibility rule is local to Durin. |
| RDG ownership | `RenderCore/Private/RenderGraphBuilder.cpp:2993–3057,3424,3521` runs grouped passes and their prologues on the assigned list. | `RenderCore/Private/RDG/RDGExecution.cpp:432–450,546–567,693–715` records owned bodies but moves prologues onto the immediate list. P17 can remove a false mutation dependency without moving the pass. Full workload overlap depends on P18. |

#### Missing prerequisites

These are dependencies for changing the common path. Existing context
allocation, command storage, ordered collection and GPU retirement stay in use.

1. **Execution state independent of validation.** Exact transitions still
   have to advance the state needed by later unresolved operations.
   `VulkanTexture.cpp:515,579,639–675` reads prior access for upload and
   restoration. `VulkanViewport.cpp:86–88,127–132` persists per-image
   state. `VulkanQueueTransfer.cpp:151–229` consumes and replaces range
   ownership. Supply explicit producer inputs where known. Keep unavoidable
   physical history at the ordered owner, including when diagnostics are off.
2. **Ordered validation across contexts.** Descriptor checks in
   `VulkanPendingState.cpp:323–337,705` and attachment, copy, vertex,
   index and indirect checks in `VulkanContext.cpp:106,582–656,1169–1312`
   read shared trackers even for uses without barriers. Move logical use
   checks with the transitions. Keep bounds, capability and lifetime checks
   where their inputs are available.
3. **A safe recording contract.** `RecordBarriers` requires the execution
   thread. Stable handles, image views, backing offsets, layout policy,
   payload retention and command pools must be valid on the assigned context.
   Durin Vulkan advertises parallel translation in `Public/VulkanDynamicRHI.h:85`.
   That flag alone does not establish safety for every operation.
   Metal still applies transitions on its owner in
   `MetalRHI/Private/MacOS/MetalCommandContext.cpp:532–546`.
4. **Common eligibility and fences.** The list classification and mutation
   signal must change together after the first three dependencies are met.
   Keep unsupported work on its existing owner. If a necessary input
   cannot be established, report the missing producer and leave the gate open.

### Stage 1: Separate execution state from RHI validation

Depends on Stage 0. Keep translation eligibility unchanged during migration.

- [x] Follow the access pair from RDG compilation and manual RHI calls
  through ordinary and split transitions. Resolve missing inputs at the
  producer where possible. Distinguish an undefined initial layout,
  discarded contents and unknown prior access. Preserve merged reads,
  same-access writes, depth and stencil planes, alias predecessors and
  queue-family release and acquire. Do not invent a source for an import.
- [x] Use the existing RHI context, finalize result and ordered handoff
  for transition and use validation. Capture resource identity, range
  and required access in command order only where needed. Finalize before
  reuse, place children at their execution point, and consume results
  before forwarding the corresponding batch. Include immediate prefixes,
  empty native results and cancellation. Reuse existing pipeline waits.
  Avoid retaining the recorded list or duplicating the full UE wrapper API.
- [x] For remaining backend history, apply required effects once in
  logical order before the next owner read, including a serial suffix
  in the same submission. Preserve whole-batch rejection before acceptance.
  Private recording may precede ordered validation. Failed output must
  never reach a queue. Retire CPU records on consumption or cancellation
  and native resources only after GPU completion. Remove superseded live
  tracker checks and publication sites as consumers move.
- [x] Exercise transition → bind → draw → transition, copy, attachment
  load, export/import, mapped prefix materialization, upload/readback,
  present, split and queue handoff. Verify invalid tails, released ranges,
  interrupted recording and completed prefixes. Check valid results with
  diagnostics on and off, including Shipping. Keep native Vulkan validation
  separate from RHI validation.

Exit when ordinary encoding and its consumers need no shared mutable
tracker on a recording context. Later owner operations must observe the
same state with validation disabled. Document changed contracts in
[resource transitions](../../../Runtime/Rendering/RHI/RHIResourceTransitions.md).

#### Stage 1 results

Reviewed `RDGCompile.cpp:839–847` and `RDGExecution.cpp:30–41`.
The producer already passes exact access pairs, discard intent and
subresource ranges through backing resolution. Manual RHI batches retain
the same inputs. No new source can be inferred for a tracked import or
an unknown physical predecessor. Preserve P16's ordered resolution for
these cases and its split, alias and release/acquire boundaries.

UE finalizes its optional tracker before returning the context and
consumes operations before platform submission. Durin's corresponding
point is ordered enqueue because a serial suffix can read the state
before the GPU submission closes. See [command execution](../../../Runtime/Rendering/RHI/RHICommandExecution.md)
and [Vulkan state authority](../../../Runtime/Rendering/RHI/RHIResourceTransitions.md#vulkan-state-authority).

Stage 1 used a temporary Vulkan operation list to preserve the order of
uses and effects. Stage 2 removed it. The independent transition test at
this point exercised only a backend path, outside command list admission.

Tested `86c6e90f1` plus this stage's code on Win64 Release Editor,
GTX 1060 6 GB, Vulkan 1.4.312. The affected selection includes ten
renderer and asset targets. Focused on the private Vulkan implementation,
actual graphics consumers and native queue behavior. No shared API or
Metal change. Logs below are relative to ignored `Build/RenderTracing/`.

- `p17final0.log` and `p17final0offretry.log` cover 37 VulkanRHIIntegrationTests
  each with default checks and `DURIN_RHI_VALIDATION=off`. The selection
  covers transitions, ownership, public conformance, viewport, discard,
  completion, prefix, cancellation and queue transfer. New cases cover
  ordered use checks, invalid tails, cancellation, private finalization,
  a check without a native payload and an immediate suffix.
- `p17final1.log` and `p17final1off.log` cover nine VulkanQueueQualificationTests
  each with native validation enabled. `p17final2.log` and `p17final2off.log`
  cover the stable-instance renderer fixture and pixel comparisons.
- The first checks-off run exited with 0xC0000005 after the asynchronous
  readback case's deliberate invalid request and thread exit. No stack
  identified the cause. The isolated case and four consecutive runs of
  the full selection passed (`p17async.log`, retry and `p17repeat1.log`
  through `p17repeat3.log`). Retain `p17final0off.log` for investigation
  if it recurs.
- Shipping Game built VulkanRHI. The editor fixtures require authored
  shaders and `WaterSurfaceRenderingVulkanTests` failed to compile against
  the Game material test API (`SubmitForCook`). Used the registered
  `CookedWaterBodiesDemoVulkanTests` qualification instead. The Game
  receipt required the Launch include fix in `c16aa5db7`. Release Editor
  cooked 16 packages with the matching Release Sandbox Game receipt,
  roots `/Game/Levels/WaterBodiesDemo` and `/Engine/Materials/DefaultMaterial`.
  With `DURIN_WATER_DEMO_COOK_DIR` pointing to the absolute `p17cook/`
  directory, Shipping passed the wet and dry image checks. See
  `p17receiptfixed.log`, `p17cookaligned.log` and `p17demo.log`.
  The Launch include change does not affect the Release Editor fixtures.

### Stage 2: Remove FVulkanStateOperations

Depends on Stage 1. Keep admission unchanged. The review below supersedes
the proposal to remove mutation fences from ordinary transitions as a group.
Separate GPU barriers, publication of state for later CPU readers and
optional diagnostics. Use one RHI path for graph and manual work.

#### Source review after Stage 1

Compared Durin `48f515c4b` and installed UE 5.8.0 CL 53629095. Paths
start at `Engine/Source/Runtime`. Tracked access is the last logical
access known at an ordered boundary. It can include merged reads. It is
neither an event log nor evidence that a GPU completed a command.

| Question | UE 5.8 evidence | Consequence for Durin |
| --- | --- | --- |
| What survives without validation? | `RHI/Public/RHIResources.h:1314–1363`, `RHITransition.h:406–432` and `RHIContext.h:514–529` store access and pipelines on the viewable resource. Creation seeds it. Context methods set and read it independently of validation. | Define the same responsibility in RHI for consumers crossing a boundary. A pipeline mask cannot replace a Vulkan queue-family transfer or a completion token. |
| Where is the fence? | `RHI/Private/RHICommandList.cpp:2126–2164,2514–2539` separates manual TransitionInternal from SetTrackedAccess. `RHI/Public/RHICommandList.h:2803–2837` checks whole resources and requests RHIThreadFence(true) on deferred publication. `RHICommandList.cpp:1751–1784` marks lock use and moves the fence forward. | Preserve mutation ordering for actual state publication. Removing every transition fence would break later CPU readers. |
| What differs inside RDG? | `RenderCore/Private/RenderGraphPass.cpp:302–312,358–374` uses BeginTransitions and EndTransitions. `RenderGraphBuilder.cpp:4107–4165,4241–4291,2192` collects epilogue access and publishes it together. Begin/End recording in `RHICommandList.h:2739–2778` does not itself call SetTrackedAccess. | Durin `RDGExecution.cpp:432–450,643–648,758–788` uses the same mutating commands as manual callers. Separate graph-internal effects from externally observable state, including final state with no emitted barrier. |
| How are unknown sources resolved? | `VulkanRHI/Private/VulkanBarriers.cpp:791,854–864` constructs `RHICore/Internal/RHICoreTransitions.h:13–56` FResourceState **before** mapping. Unknown before reads tracked access and pipelines. Unknown after reads tracked access. Discard substitution depends on NeedsTransientDiscardStateTracking. | The conservative mapping cases alone do not describe the complete path. Durin None, Tracked, Discard and exact access with discarded contents have distinct contracts. Preserve source synchronization even when old contents are dropped. |
| What does validation own? | `VulkanRHI.cpp:406–413` optionally wraps the backend. `RHI/Public/RHIValidationContext.h:84–133` adds Begin/End operations and forwards SetTrackedAccess. `RHIValidationCommon.h:608–630,979–1013` stores typed operations. `RHI/Private/RHIValidation.cpp:622–645,682–699,750–785,3052–3067` finalizes before reuse and validates in pipeline order. | Only diagnostics need an ordered stream of assertions and logical transitions. Disabled validation must produce no such records. Production synchronization must work without replaying validation. |

#### Implementation

- [x] Separate manual transitions, graph barriers and ordered publication.
- [x] Unify barrier and publication descriptors across buffers and textures.
- [x] Require whole resources for manual transitions.
- [x] Audit execution readers and retain exact ranges and physical lifetimes.
- [x] Keep validation optional and transfer typed uses in acceptance order.
- [x] Remove `FVulkanStateOperations`, captured callbacks, deferred effects
  and the private independent barrier contract.

| Remaining reader in VulkanRHI/Private | Required input or preserved backend responsibility |
| --- | --- |
| `VulkanContext.cpp:49–75`, `VulkanResourceState.cpp:361–369,433–446` | Exact graph pairs map directly. Resolve imports against published state at the correct physical lifetime. `Renderer/Private/Renderers/SceneRenderer.cpp:111–113` imports family output as Tracked. Check partial reimport, pooled reuse and aliasing. |
| `VulkanTexture.cpp:515,579,639–675` | Supply prior access for partial uploads and source plus restore access for readbacks. UE `VulkanRenderTarget.cpp:245–254` copies from transfer source and synchronizes staging to host. Its `VulkanTexture.cpp:209–228` conditional upload path cannot justify dropping untouched texels. |
| `VulkanBuffer.cpp:187–257` | Keep mapped slice identity, host writes, prefix materialization and binding leases at the ordered rename. Resolve prefix ranges before changing backing. UE `VulkanBuffer.cpp:440–458` fences replacement. Do not revive version snapshots. |
| `VulkanQueueTransfer.cpp:140–229` | Supply the exact release scope and layout from the handoff or ordered boundary. Preserve release/acquire matching, physical allocation, queue families and waits. UE `VulkanBarriers.cpp:1286–1316` patches cross-pipeline barriers for the executing queue. |
| `VulkanViewport.cpp:62–88,127–132` and depth/stencil layout resolution | Keep acquired-image identity and presentation state per image. UE `VulkanViewport.cpp:436–440,593–599,695–696` has explicit presentation transitions. `VulkanBarriers.cpp:1149,1211` and `VulkanRenderTarget.cpp:566–605` also retain plane-specific knowledge where required. |

#### Stage 2 results

Compared `75835201f` with the UE sources above. Manual transitions own
one descriptor array, call the barrier primitive and then publish under
one mutation fence. Split End is barrier-only. RDG records the final used
ranges on graphics after resolved handoffs, including unchanged states
and graphs without final barriers. It retains each backing before release.
A same-graph pool hit on the same RHI object publishes the preceding
lifetime before its next discard. The upload helper publishes incoming
transfer access because partial copies and mapped prefix materialization still consult the destination.
Standalone readback restores the published source. Exact queue releases
use the declared source scope. Mixed preserved layouts are rejected.

Durin keeps byte intervals and image planes on their physical backing.
The selected RHI context supplies the pipeline. Vulkan tracks physical
ownership separately. Durin has no consumer for a persistent merged
pipeline mask or a whole-resource mirror. Metal keeps its existing
single-queue tracking. No validation state supplies execution inputs.
Only enabled checks maintain intermediate ranges and carry typed RHI uses
from independent contexts. Assertions are consumed before native forwarding
even if a context produced no commands. Ordered barriers and queue transfers
need no deferred effects. No admission, scheduling or tuning change.

**Before worker admission in Stage 5.** A worker cannot yet record barriers. Provide exact
stable inputs, handle first ownership claims in order and extend typed
validation to interleaved transitions and uses before changing admission.
Keep unknowns, renames, external image selection, queue transfers and
publication ordered. Do not infer completion from published access.

Win64 Release Editor on GTX 1060 6 GB, Vulkan 1.4.312. Logs under
`Build/RenderTracing/` use the `p172` prefix. The final `all` build,
203 RHI command-list tests and 313 render contract tests passed.
Manual transitions first held duplicate references. Sharing one payload
fixed both lifetime tests. Unchanged publication exposed an invalid
copy-source fixture and a reference that correctly survives graph
destruction until replay. The static mesh fixture exposed same-graph pool
reuse. A dedicated regression checks the order of both publications.

- With checks on and off, 36 Vulkan integration cases, nine queue
  qualifications and the stable-instance renderer pixel comparison passed
  (`final0` through `final2` and their `off` variants). The former private
  operation tests now use the public command boundary. Checks cover an
  empty independent result, a bad binding, stale tails, disjoint ranges
  and a tracked reimport after a graph without a final layout change.
  The isolated checks-off async readback repeat passed (`async`).
- The affected selector expanded to all tests through shared Vulkan
  test support. Only direct transition calls changed there. Coverage
  targets RHI, RDG and their consumers, excluding unrelated suites.
  The complete Vulkan integration target passed 121 tests per mode
  (`vk`, `vkoff`), including inline and threaded graph uploads. Additional
  passing suites covered the renderer allocator (9), RHI thread (14),
  initialization (13), RoadWeaver scenes (9) and Sandbox gameplay (15).
- Shipping Game rebuilt and passed the cooked water demo qualification
  using the existing Stage 1 fixture (`p17cook`, `p172demo.log`).
- Metal source review covered `MetalCommandContext.cpp` and the existing
  single-queue access checks. A macOS build and device validation remain
  unavailable on this Windows host. The test GPU exposes one queue, so
  independent hardware queue overlap remains unverified.

#### Stage 2 interface follow-up

UE 5.8 defines `FRHITransitionInfo` and `FRHITrackedAccessInfo` in
`RHI/Public/RHITransition.h:118,423`. The manual path in
`RHI/Public/RHICommandList.h:2819–2838` checks each resource when deriving
tracked access. Durin checks the complete batch before recording. Internal
barriers can target exact ranges and never schedule publication implicitly.

UE publishes a viewable resource, access and pipeline mask. Durin still
publishes exact ranges for partial uploads, prefix restores and disjoint
graph uses. The executing context supplies the pipeline. Removing these
ranges requires moving the remaining range readers listed above to explicit
inputs. Queue release and acquire still carry physical handoff information.
Worker admission is unchanged.

Win64 verification on the changes over `3beec36e6` used Release Editor
and Shipping Game. See `Build/RenderTracing/p173api.log` and `p17api*.log`.
The Editor `all` build passed. Focused testing covered the shared RHI
contract and its consumers because shared Vulkan test support selects
the entire ordinary test registry.

- 204 command-list, nine transition validation and 313 render contract
  tests passed. The new mixed batch case rejects a partial tail and
  verifies that internal barriers alone do not publish.
- 121 Vulkan integration and nine queue tests passed with validation
  enabled and again with it disabled. The stable-instance pixel comparison
  and Shipping cooked water qualification passed.
- Renderer allocation (9), RHI thread (14), initialization (13),
  RoadWeaver (9) and Sandbox (15) passed. Metal still needs macOS validation.
- All 185 renderer scene cases and the ten Vulkan renderer and thumbnail
  targets passed, including a repeat of Vulkan integration.
- Viewport follow-up on `54b551630` enabled the shared `authored-shaders`
  environment for asset placement. The offscreen fixture now adopts a
  renderer scene with each world through `DEngine::AdoptSceneWorld`.
  Both failing cases passed together, then all 179 Win64 Release Editor
  viewport tests passed (`Build/RenderTracing/vpfix1.log` and `vpfull1.log`).

### Stage 3: Align resource access contracts

Depends on Stage 2. Source review at Durin `4d68269d9` against the local
UE 5.8 tree identified four consumers of range history. Keep barrier replay
serial and worker eligibility unchanged through Stage 4. Preserve existing
parallel work, mutation fences, Tracy and RenderTracing. Leave tuning on hold.

#### Implementation

- [x] **Dynamic buffers.** Follow UE `VulkanRHI/Private/VulkanBuffer.cpp:215–232,413–461`.
  In Durin `VulkanBuffer.cpp:159–198,215–256`, reserve the logical buffer
  capacity for each renamed backing. Only the written bytes become defined.
  Preserve ordered replacement, binding refresh, leases through GPU completion
  and the pool exhaustion path. Protect ordinary patches from in-flight
  reads. Remove prefix materialization, `PreviousStates` and interval restore.
  Migrate ImGui and SimpleElement to whole-buffer access transitions. Keep
  exact byte ranges for writes, copies, bindings and physical ownership.
  Migrate shared API callers in Engine, Sandbox and RoadWeaver with each
  contract change. Remove obsolete entry points without fallback paths.
- [x] **Graph exits.** Follow UE `RenderCore/Private/RenderGraphBuilder.cpp:4094–4195,4233–4291,2192`.
  In `RenderCore/Private/RDG/RDGInternal.h:89–115,389–412` keep the existing
  single buffer state. For ordinary textures reconcile every aspect, mip
  and layer, including unused ones, to a legal final access. Preserve
  untouched contents. Choose a usage-compatible default when no final
  access is declared. Honor external and extraction contracts and handle
  transient discard separately. Compile one final access and pipeline mask
  per published resource lifetime, even without a final barrier. Resolve
  physical references and retain them at execution. Replace the range walk
  in `RDGExecution.cpp:438–458`. Keep publication ordered after handoffs.
- [x] **Texture transfers.** UE `VulkanTexture.cpp:199–228` conditionally
  transitions uploads and `VulkanRenderTarget.cpp:245–254` copies from
  transfer source. In Durin `VulkanTexture.cpp:517,583,644–686` remove
  implicit range lookup and restoration. Establish discard, transfer write
  and declared initial access for fresh uploads. Preserve existing texels
  across ImGui rectangle updates. Consume RDG copy states directly and
  remove the upload publications in `RDG.cpp:547,591` once their readers
  are gone. Use HitProxy's declared transfer source. Make thumbnail and
  standalone readback source and any required return state explicit.
  Preserve staging-to-host synchronization and asynchronous retirement.
- [x] **Discard and reuse.** Follow UE `VulkanBarriers.cpp:225–237` and
  `RHICore/Internal/RHICoreTransitions.h:43–56`. Distinguish an explicit
  source with discarded contents, an unresolved import and a fresh resource.
  For discard without a known producer use the conservative Vulkan scope
  (all commands, memory read and write, undefined old image layout).
  Keep queue waits, release/acquire, alias barriers and lifetime ordering.
  Remove history queries from discard in `VulkanContext.cpp:42–73` and
  `VulkanQueueTransfer.cpp:151–196`. Retire the early publication scan in
  `RDGExecution.cpp:490–502` when reuse no longer reads its preceding state.
  Do not publish a retired lifetime over a newer one.

#### Acceptance

- [x] Exercise a short discard followed by a patch past the prefix, two
  renames with the first backing in flight, binding refresh and pool
  exhaustion. Check bytes, bounds, retirement and pool usage. Replace
  tests requiring materialization with checks of observable data and order.
- [x] Cover disjoint mips, untouched layers, depth/stencil, external
  reimport, extraction and unchanged final layouts. Verify final barriers
  and publication agree. A layout change cannot initialize content.
  Check same-graph and cross-graph pool hits, aliasing and split handoffs.
- [x] Compare pixels for multi-mip, cube and volume uploads, repeated
  partial updates and synchronous and asynchronous readback. Exercise RDG
  uploads inline and threaded with validation on and off. Check failed
  recording leaves extraction and publication consistent with the accepted prefix.
- [x] Use focused RenderContractTests, VulkanRHIIntegrationTests and
  VulkanQueueQualificationTests plus affected renderer and editor consumers.
  Record results and remaining reads of Vulkan range history by source site.
  Ordinary transfers, patches and discard must no longer require that history.
  Only unresolved resource access moves to Stage 4. Keep physical checks
  and optional validation distinct in the inventory.

#### Stage 3 results

Changes over `fb316a48e` retain the existing worker eligibility, replay
order and mutation fences. No tuning or timing threshold was applied.

- A discard lock reserves the full buffer. Only the written range has
  defined contents. Replacement refreshes bindings. A patch or pool miss
  uses the ordered staging copy with the backing offset. The shared-page
  test checks neighboring bytes, later patches and distinct bound slices.
  RHI tests cover exhaustion, fallback, delayed completion and recycling.
- RDG resolves one final access per published lifetime. Graphics is the
  epilogue pipeline because queue handoffs join there. With no requested
  exit, an external resource takes the first used subresource's last
  access. Untouched subresources participate in layout reconciliation.
  Two old assertions counted only used ranges. Updated expectations check
  full coverage and dependencies. A new layer case checks a single whole
  publication. Pool-only discard leaves no stale publication.
- Packed graph uploads use the prologue directly. Standalone updates
  publish transfer write. Explicit producers take precedence over default
  full-overwrite discard. Hit proxy and thumbnail readbacks supply their
  source. The graph patch test compares pixels after repeated updates and
  checks the untouched mip in both replay modes.
- Unknown-producer discard now orders all prior reads and writes in
  both Vulkan mappings. Exact producer discard keeps its source scope.
  Fresh resources need no history. Split and queue ownership rules remain.

Remaining Vulkan reads for Stage 4:

- `VulkanResourceState.cpp` resolves only `Tracked` in
  `FVulkanTextureStateTracker::ResolveAccess`. Callers are image barriers
  in `VulkanContext.cpp` (including unresolved partial uploads), release
  in `VulkanQueueTransfer.cpp` and standalone readback in `VulkanTexture.cpp`.
  Explicit sources return directly. `VulkanViewport.cpp` still checks
  the acquired image's present state. Preserve native image identity.
- Logical interval and subresource checks in `VulkanResourceState.cpp`,
  `VulkanContext.cpp` and `VulkanQueueTransfer.cpp` belong to validation.
  Queue-family ownership, pending transfers, native offsets and GPU leases
  remain physical constraints. The current publication API still takes
  ranges. Migrate it with the unresolved readers.

Win64 checks on a GTX 1060 used Release Editor and Shipping Game.
See `Build/RenderTracing/vp3*.log`. The Editor `all` build passed.
Affected selection expanded to the full registry through shared headers.
Focused runs covered RHI, RDG and affected consumers.

- 204 command-list, nine transition validation and 314 render contract
  tests passed. Vulkan integration (122) and queue qualification (9)
  passed with RHI validation enabled and disabled. Both integration logs
  show graphics (0,0) with compute (0,0), (0,1) and (2,0), covering
  same-family and dedicated-family readback with legacy barriers and
  Synchronization2.
- One integration run exited with access violation `0xc0000005` during
  `RetainedLogicalObserversReleaseReservationStorage` (`vp3vk.log`).
  The isolated case, full retry and validation-off run passed unchanged
  (`vp3observer.log`, `vp3vkretry.log`, `vp3vkoff.log`). Cause unresolved.
- The stable-instance pixel comparison and Shipping cooked water test
  passed. Renderer allocation, RHI thread and initialization, RoadWeaver,
  Sandbox, 185 renderer scene tests, all 179 viewport tests and the ten renderer
  and thumbnail Vulkan targets passed. Metal needs a macOS build and test.

### Stage 4: Move tracked access and validation into RHI

Depends on Stage 3 passing all four contracts. Replace the existing
publication path and its readers together. Keep a single authoritative
source of published access throughout the migration.

#### Implementation

- [x] Align with UE `RHI/Public/RHIResources.h:1317–1363`,
  `RHITransition.h:406–433` and `RHIContext.h:514–532`. Give buffers and
  textures a common `FRHIViewableResource` with `FRHITrackedAccess`.
  Define initial access for new resources, initial data, external imports,
  acquired images, replacement and reuse. Publish resource, access and
  actual pipeline mask in `FRHITrackedAccessInfo` through the common context.
  Preserve whole manual transitions, barrier-only split End and ordered
  publication. Preserve exact internal texture barriers. Remove the shared
  range base from publication, the public conversion helper and Vulkan's
  range publication override.
- [x] Resolve transition inputs as UE `RHICore/Internal/RHICoreTransitions.h:13–56`
  and `VulkanBarriers.cpp:790` do. Use a local value in the existing RHI
  module. Explicit pairs pass through. Map Durin's tracked import to UE's
  unknown source semantics, resolving access and source pipelines at the
  ordered boundary. Resolve a requested return to tracked access there too.
  Reject unresolved results. Only consult published state for transient
  discard if a backend actually requires it. Share resolution with queue
  transfers. Add no new module, persistent cache or compatibility tracker.
- [x] Move logical transition, split, binding, attachment and copy checks
  into optional RHIValidation following UE `RHI/Private/RHIValidation.cpp:973–974,2445`.
  Check publication against logical state. Consume typed operations in
  acceptance order, including empty native results. Remove Vulkan logical
  access intervals, subresource arrays and duplicate validation storage
  from `VulkanResourceState.cpp`. Retire `ValidationUses` as its consumers
  migrate. Keep native backing identity, bounds, family ownership, acquired
  images and required depth/stencil plane state in the backend. Retain
  whole-batch preflight before encoding or changing ownership.

#### Acceptance

- [x] Remove the added access parameters from UpdateTexture2D,
  ReadTexture2D and EnqueueTextureReadback through commands, contexts,
  backends and test doubles. Use ordered transitions and copy preconditions.
  Preserve partial texels, asynchronous retirement and subsequent access.
  Do not keep compatibility overloads or hide access in request objects.
- [x] Verify explicit pairs require no history, tracked imports resolve
  the last accepted access and pipelines, and graph publication survives
  command-list retention and delayed replay. Cover first use, rename,
  reimport, queue handoff, presentation and depth/stencil layouts.
- [x] With checks enabled reject stale sources, conflicting uses, wrong
  publication and invalid split order. A bad batch tail must leave no
  partial encoding, ownership claim or publication. With checks disabled
  retain bounds, lifetime and ownership failures. Compare valid pixels,
  barriers, waits and submission order across modes.
- [x] Run affected RHI command-list, resource validation, thread, RDG and
  Vulkan suites and repeat affected Stage 3 cases. Audit Engine, Sandbox,
  RoadWeaver and Metal consumers of the shared API. Record unavailable
  device coverage. Confirm no Vulkan logical history supplies execution
  inputs and no worker eligibility changed. Document the surviving native
  dependencies before opening Stage 5.

#### Stage 4 results

Changes over `0e2105dea` follow the local UE 5.8 viewable resource,
tracked access and RHICore resolution contracts cited above.
`RHICommandList.h:846,4614` and `RHI/Private/RHIGPUReadback.cpp:105`
also keep source access out of upload and readback signatures.

- Buffers and textures share one published access and pipeline mask in
  `FRHIViewableResource`. A fresh resource starts at `None`. Initialized
  full buffers publish their canonical access when available. Partial
  writes define only the written range. Renames reset publication and
  preserve validation of the backing captured by earlier bindings.
  Swapchain acquisition selects state by image and preserves the fallback
  resource when swapping wrappers.
- Manual transitions publish after recording. RDG publishes once after
  reconciliation on graphics. Adjacent tracked imports may coalesce.
  `FRHIResolvedTransition` reads access and source pipelines only for
  unresolved inputs, including a return to published access. Split Begin
  resolves the owned descriptors once. Queue release resolves before
  capturing a renamed backing. Physical queue identity remains separate.
- Uploads and readbacks no longer accept source access in command lists,
  commands, contexts, backends or test doubles. Standalone updates enter
  transfer write for the texture and preserve unaffected texels. Packed
  uploads use graph barriers. Readback uses published access and restores
  the selected layout without publishing intermediate states. Tests that
  inspect transient images now transition them explicitly before readback.
- Optional RHI validation owns logical ranges and open splits. Batches
  preflight sources and native ownership before encoding. Publications
  check all logical ranges before changing any resource. Deferred binding
  and copy assertions replay in child or enqueue order, including empty
  native payloads. The Metal source uses the same diagnostic state in
  place of its private interval tracker. Native Metal identity checks remain.
- Vulkan retains physical byte and plane ownership, exact transfer pairing,
  native offsets, backing leases, image selection and depth/stencil layout
  mapping. Neither validation intervals nor validation operations supply
  execution inputs. Stage 5 must order those physical mutations and
  interleaved checks before enabling parallel barrier replay. Current
  worker admission, mutation fences, Tracy and RenderTracing are unchanged.

Win64 verification used Release Editor and Shipping Game on a GTX 1060.
The final Editor `all` build passed. Shared native test infrastructure
made affected selection expand to the full registry. Focused runs covered
the changed RHI and the consumers below. Logs are in
`Build/RenderTracing/vp4*r.log` and `vp4*more.log`. Timing is diagnostic only.

- 205 command-list, 10 transition validation and 314 render contract
  tests passed. New assertions cover pipeline masks, tracked source and
  return, merged imports, invalid publication and overlapping versus
  disjoint split uses. Retained references, late replay, rejected batch
  tails and validation-only results remain covered.
- Vulkan integration (122) and queue qualification (9) passed both with
  validation enabled and with `DURIN_RHI_VALIDATION=off`. Graphics (0,0)
  ran with compute (0,0), (0,1) and (2,0), including legacy and
  Synchronization2 ownership readbacks. No Vulkan VUIDs were reported
  in either final integration log. Stable-instance pixel comparison and
  Shipping cooked water qualification passed.
- A preliminary validation-off run exited with `0xc0000005` during
  `TransientImageAliasingPreservesPixelsAcrossGraphs` after module reload
  and RHI thread startup (`vp4vkoff.log`). Both final suites passed.
  No stack identified the cause. Stage 3 had the same exception code
  in a different case. Capture a stack on recurrence before attributing
  either failure to validation, aliasing or the driver.
- Scene test imports that declared a fresh buffer already readable failed
  the new publication check. Establish the initial access before importing
  in those fixtures and advance diagnostics in test contexts on replay.
  This keeps the unchanged-layout case subject to publication checks.
- Renderer allocation (9), thread (14), initialization (13), RoadWeaver
  (9), Sandbox (15), renderer scene (185), viewport (179) and all ten
  renderer and thumbnail Vulkan targets passed. Shared API references
  were checked in Engine, Sandbox and RoadWeaver. Metal source and
  fixtures were migrated. Building and running them requires macOS.

### Stage 5: Integrate parallel translation and qualify the common path

Depends on Stages 3 and 4. Use production command lists and the current
executor. Keep work with unresolved inputs on its ordered owner.

#### Prerequisites before expanding worker admission

- [x] Resolve explicit and tracked pairs internally without overwriting
  caller descriptors. Preserve the Begin result through End and pin the
  release backing through acquire. Remove the public resolution object.
- [x] Restrict tracked writes to resource initialization, backing changes
  and context publication. Check access and pipeline on every byte interval
  and texture plane, mip and layer before publishing any entry.
- [x] Replace the dual-mode FOperations with FOperation replay and
  FTracker recording and finalization. Verify pipeline containment on use,
  exact publication masks, retained backing, cancellation, child and
  validation-only results with checks on and off. Record source, test and
  documentation deltas, removals and remaining transitional responsibilities.
- [x] Before admitting copy-list barriers, prove interleaved transitions and uses on
  real production lists. The earlier synthetic deferred batch test did
  not exercise that boundary. Keep split and publication ordered and
  publication fenced. Do not maintain unused deferred operation types.
- [x] Compare Vulkan ownership replacement conditions with local UE 5.8.
  The source review below identifies the missing proofs.
- [x] Before removing physical tracking, prove first claims and uses in
  accepted order, including independent primaries and children with RHI
  validation disabled. Reject overlapping use between release and acquire,
  mismatched ranges and failed tails without partial claims or publication.
  Exercise cancellation and reversed completion. Keep unresolved work serial.

#### Vulkan ownership review

UE 5.8 uses the declared pipeline pair on transition private data for
queue selection in VulkanBarriers.cpp (1438 onward). VulkanDevice.cpp
(472-509) checks Maintenance9 transfer support in the required directions
between active families. VulkanTexture.cpp (615-623) also supports
concurrent images. An omitted ownership transfer still needs the applicable
GPU dependency. A tracked source mask alone cannot select a physical queue.

Durin currently uses exclusive images and ordinary buffers, with concurrent
sharing for uniform pages spanning families. It lacks that capability
query. Keep explicit handoffs where required. RDGExecution.cpp prepares
separate physical queue transfers and same-queue splits. The original
review found independent and inherited contexts skipped ownership checks.
5B moves those checks to ordered acceptance. Keep the Vulkan trackers
because logical validation has no family or lifetime authority.

- Deferred beyond P17. Before retiring FRHIQueueTransfer, represent both paths with declared
  pipelines and mixed ranges on FRHITransition. Migrate RDG and manual users.
  Show equivalent waits, legacy and Synchronization2 barriers for aliased
  queues, distinct queues in one family and distinct families. Preserve
  exact pairing, backing leases across rename, external image identity
  and GPU retirement. Remove duplicate descriptors, rollback copies and
  transfer IDs only as those responsibilities are covered. This merger
  may follow ordinary worker admission while transfers stay ordered.

#### Prerequisite results

Win64 Release Editor changes over `9b015e463` on a GTX 1060 6 GB,
Vulkan 1.4.312. UE 5.8 references include RHICoreTransitions.h (11-56),
RHIValidationCommon.h (608-637, 926-948) and RHIValidation.cpp (686-709,
2657-2664). Resolution remains internal. Only tracked batches need a
resolved copy. The ordered context validates publication before writing.
Vulkan still preflights and encodes barriers serially. The earlier synthetic interleaving
test covered no production barrier recording. No worker eligibility changed.

- Release Editor and Shipping Game full builds passed. Affected selection
  expanded to all 132 targets through Metal files outside the Win64 registry.
  Focused coverage included SandboxGameplayTests (15), RoadSceneIntegrationTests
  (9), RHIInitializationTests (13), RendererSceneContractTests (185) and
  ViewportTests (179). All passed.
- RHICommandListTests (207), RHIResourceTransitionValidationTests (10),
  RHIThreadTests (14), RenderContractTests (314), RDGQualificationTests,
  VulkanRHIIntegrationTests (122) and VulkanQueueQualificationTests passed.
  Command-list, integration and queue qualification also passed with
  DURIN_RHI_VALIDATION=off. Both integration logs cover graphics (0,0)
  with compute (0,0), (0,1) and (2,0), without Vulkan VUIDs. Logs under
  `Build/p175*` include the final r and off runs. Timing is diagnostic only.
- Strict mask validation caught a standalone texture upload publishing
  None on a list without pipeline activation. Queue-scoped uploads now
  publish the executing context pipeline. The independent upload and
  readback case checks Graphics in both validation modes.
- Metal buffer initialization moved to the resource constructor. Building
  and running the Metal path still requires macOS.

#### Validation convergence

Changes over `01b8fff58` follow local UE 5.8 RHIValidationCommon.h (979-1023)
and RHIValidation.cpp (612-631, 750-785, 3007-3058) for operation ownership,
finalization and ordered replay. UE can queue operations even on serial
lists. Durin keeps owner checks immediate because physical preflight,
split pairing and publication remain ordered. Worker admission is unchanged.

- Remove FOperations, its deferred flag, nested operation variant, temporary
  replay recorder, test-only size accessor and separate transition owner
  array. Drop deferred FTransitions, FSplit and FPublication wrappers.
- Keep the existing child and batch vectors and Vulkan replay calls until
  a common handoff covers direct Submit, Enqueue and parent consumption.
  Keep native backing capture and pending split ranges. A full Validation
  Context wrapper would also need unwrapping at backend casts.
- Before cross-pipeline replay, prove source and destination scopes, waits
  and stable identities across rename. Use checks now test pipeline
  membership. They do not prove physical ownership or cross-queue ordering.

Win64 Release Editor on GTX 1060 6 GB, Vulkan 1.4.312. The affected
selection included 132 targets via Metal source outside the Win64 registry.
Release Editor and Shipping Game full builds passed. Sandbox (15),
RoadWeaver scene (9), RHI initialization (13), renderer scene (185) and
viewport (179) tests passed.
Changes against 01b8fff58 total 89 additions and 134 deletions in runtime
code (net -45), 62 additions and 41 deletions in tests (net +21).
Documentation delta is +51 lines. Runtime and test code together
shrank by 24 lines.

- Command lists (208) and Vulkan queue qualification passed with checks
  enabled and disabled. RHI transitions (10), threads (14), render contracts
  (314) and RDG qualification passed. Metal needs a macOS build and run.
- Vulkan integration passed all 122 cases on single-process retries in
  both modes and in isolated processes with checks off. Single-process runs intermittently
  exited with 0xc0000005 in both modes. Keep the stability issue open.
  CDB caught a read fault at nvoglv64!DrvValidateVersion+0xdf85 after
  VulkanRHI unload during PipelineCapacityLimitsRetentionWhileLivePipelinesRemainUsable
  and a null call returning to +0xdf88 during
  CapabilitiesAndExactTextureSupportRejectBeforeNativeCreation with checks
  off. These are nearest symbols. Neither capture recorded the allocation.
  Local logs include `Build/p175cdebug.log` and `Build/p175cdebugoff.log`.

#### Vulkan shutdown race

On Win64 Release at `808be20a5`, GTX 1060 6GB, NVIDIA 32.0.15.8266,
the driver can free a worker's startup record before the worker reads
its callback. Offsets below apply only to this driver. Local CDB evidence
is under ignored `Build/`.

- Without manually suspending threads, the suite faulted on a call to
  `0x65726f43` (bytes spelling `Core`). That value was already in the
  callback slot at the thread creation event (`diag7.log`).
- In `VertexDeclarationsDoNotDependOnReplay`, hold the worker at
  `nvoglv64+0xa0d3c0` whose callback is `nvoglv64+0xf0bfd0`. Watch
  the eight bytes at startup argument + 0x10. After device destruction,
  inside `vkDestroyInstance`, the driver's `GlobalFree` fills this slot
  with `FEEEFEEE` words. Resuming the worker faults at the indirect call
  at `nvoglv64+0xa0d3e5` before VulkanRHI unload (`diag10.log`).
  Releasing it at entry to `vkDestroyDevice` instead passed both execution
  modes (`diag11.log`).
- The same watchpoint, free stack and fault reproduce without Durin or
  a surface using one Vulkan instance, one device and one graphics queue,
  then `vkDeviceWaitIdle`, `vkDestroyDevice`, `vkDestroyInstance`
  (`vk_lifetime_probe.py`, `diag9.log`). GPU idle does not join this
  driver CPU worker. The two older faults fit this mechanism, but their
  original startup records cannot be verified retrospectively.

Local UE 5.8 prepares for idle before resource release, shuts down the
submission pipe, destroys device then instance and frees the Vulkan loader
(`VulkanRHI.cpp` 513–588, `VulkanDevice.cpp` 1517–1615). UE's
`DynamicRHI.cpp` 447–459 deletes the backend. Durin additionally unloads
its owned RHI module after backend deletion (`RHIGlobals.cpp` 297–303).
That unload is unnecessary to trigger the fault.

- Deferred driver follow-up. Recheck the independent probe and repeated single-process suite
  with validation on and off on a candidate driver. Keep isolated runs
  separate. Do not mask failures with sleeps, module pinning or retries.

#### Single-queue results

Win64 Debug Editor at `d34a8fad2` plus 5A, NVIDIA RTX 3090, driver
616.64, Vulkan 1.4.351. The existing executor collects ordinary primary
chains. Only explicit internal barriers and stable buffer copies on the
graphics pipeline gain joint eligibility. Manual publication retains its
mutation fence. No new job, scheduler or resource state database is needed.

- The Vulkan context encodes privately. The payload retains the resources.
  Each barrier batch carries its preceding optional use checks. Direct
  submit and enqueue share one replay path. The owner checks every copy
  and barrier range against the family before any claim. A pending release
  in a later range rejects the chain even with RHI validation off.
- `GraphicsPrimariesEncodeInterleavedBarriersAndCopiesInEitherOrder`
  blocks one list until the other finalizes. Both completion orders, one
  combined chain and forced serial execution returned the same expected
  16 bytes inline and threaded. A and B exchange a buffer interval and
  transition an image in opposite directions. Tracked access stays unchanged.
- An inline prefix failure discards a finalized barrier without a first
  family claim or logical update. A tracked destination forces a mixed
  list back to ordered replay. Worker exceptions and the broader 5D matrix
  are outside this result.
- The single-process Vulkan integration suite passed all 125 cases with
  validation on. With it off, the process exited with `0xc0000005` after
  the sixth initialization and RHI thread exit, before the new transition
  tests in registry order. No fault stack was captured. Five CDB repetitions
  of the first two diagnostics integration cases did not reproduce it.
  The 17 transition cases together and all 125 cases in separate processes
  passed with checks off. Neither closes the single-process stability gate.
  See `Build/p175a-vulkan-off.log`, `Build/p175a-diag-cdb.log`,
  `Build/p175a-transition-off.log` and `Build/p175a-isolated-off.log`.
- Command lists (208) and Vulkan queue qualification passed with checks
  on and off. RHI threads (14), transition validation (10), render contracts
  (314), RDG qualification, Sandbox gameplay (15) and Road scene integration
  (9) passed. StaticMeshRenderPreparationVulkanTests built. The shared probe
  header also selected unrelated asset and editor tests. This slice used
  the direct consumers and the targets above. Logs are under `Build/p175a-*`.
  Release Editor, Shipping Game, macOS Metal and tracing remain 5E gates.

#### Binding and child ownership results

Win64 Debug Editor at `e733f9672` plus 5B. Local UE 5.8 finalizes operations
before releasing contexts and replays them before native forwarding
(RHIValidation.cpp 612–631, 686–709, 750–785). VulkanContext.cpp 605
combines secondary payloads at pass end. Durin reuses these handoff points
in its existing executor. It still needs explicit physical ownership checks.

- Replace the copy-only records with captured buffer tracker intervals
  and image subresource ranges. Use the recording queue family. Preflight
  a whole primary chain or all siblings before the first claim. The child
  releases CPU records at handoff and keeps GPU leases through retirement.
- Unify draw and dispatch descriptor access checks, including cache hits.
  Remove the dynamic-uniform/image index list. Two upload fixtures needed
  an explicit uniform-read transition. Six integration targets exposed
  that writable storage can bind for raster reads too. Preserve the pass
  declaration and check physical ownership for both uses. The descriptor
  has no SRV/UAV distinction. Keep shared uniform pages outside exclusive
  claims. GPU-selected indices require a conservative bound suffix.
- `PrimaryAndChildUsesClaimAtHandoffAndRetainUntilRetirement` isolates
  first use by seeding logical state alone. It uses real primary and
  secondary contexts, cancels a child, finalizes siblings in reverse,
  checks exact buffer and image claims at handoff, and drains GPU leases.
  `RejectedTailPreservesAccessAndOwnership` covers released intervals
  and image ranges without changing the prefix. No worker admission changed.
- On RTX 3090, driver 616.64, Vulkan 1.4.351, all ten targets selected by
  `test affected --report` passed with logical checks enabled, including
  Vulkan integration, static mesh, thumbnails, water and cloud rendering.
  The full Vulkan integration suite also passed all 126 cases in one
  process with `DURIN_RHI_VALIDATION=off`. Vulkan queue qualification
  passed in both modes. Logs under ignored `Build/` include
  `p175b-affected-final.log`, `p175b-off.log`, `p175b-queue.log` and
  `p175b-queue-off.log`. One clean run does not close the independent
  shutdown investigation. Retain physical tracking and explicit transfers.

#### Raster composition results

Win64 Debug Editor at `a9234a714` plus 5C. Local UE 5.8
`RHICommandList.h` (471) and `RHICommandList.cpp` (852–874, 909–946)
separate list eligibility from translation job grouping.

- Exact graphics barriers leave the choice of copy or raster open until
  the first such command. Barrier-only lists keep copy scope rules at close.
  Dispatch resolves primary scope once and checks child capability separately.
  Existing primary chains, Vulkan encoding and ordered replay handle both.
  Manual transitions and tracked publication retain their mutation fences.
- Command-list tests cover both capability bits, serial override, diagnostic
  and graphics submission scopes, ordered prologues and epilogues, copies
  mixed with a pass and multiple passes.
- In the Vulkan dynamic offset test, A renders two colors with prepared
  uniform arrays. B samples A through a texture view. Both lists bracket
  their passes with exact transitions. Finalization gates force each split
  order and verify a single combined result. Forced serial replay uses the
  same lists. All four paths match all 256 immediate readback bytes and
  reuse descriptors across offset changes. The three uniform variants run
  inline and threaded with full descriptor validation on and off.
- The shared pair fixture also drives 5A. Queue ownership, manual transitions,
  tracked publication, buffer writes and texture updates remain ordered
  `RecordMutation` callers. [5D](#progress-and-retirement-results) covers
  delayed retirement and failure.
- On RTX 3090 with driver 616.64 and Vulkan 1.4.351, all ten targets
  selected by `test affected --report` passed with logical checks enabled.
  All 208 command-list tests also passed with checks disabled. After sharing
  the fixture, all 126 Vulkan integration tests and Vulkan queue qualification
  passed with `DURIN_RHI_VALIDATION` both on and off. Logs under ignored
  `Build/` include `p175c-affected-final.log`, `p175c-cmd-off.log` and
  `p175c-shared*.log`. Stability and tracing remain open for 5E.

#### Progress and retirement results

Win64 Debug Editor at `deffa94b0` plus 5D. Tests only. Local UE 5.8
`RHICommandList.h` (1207) and `RHICommandList.cpp` (244, 302, 1322–1326,
1610–1613) gate dispatch on recording and PSO prerequisites and resume
collection at the first gap. Vulkan waits travel with the payload
(`VulkanQueue.cpp` 376). Completion releases command and descriptor
resources (`VulkanSubmission.cpp` 639–649).

- `OrdinaryPrimaryJobsCloseBeforeSerialBoundaries` forces B to finalize
  before A. The inline owner rejects A at enqueue. Both result leases
  expire, B never reaches the owner, pending bytes return to zero and the
  next submission succeeds. Use an explicit submit to close the open chain.
  The separate `PrimaryWorkerExceptionsAreTerminal` subprocess verifies
  the fatal worker boundary. It does not attempt recovery across `noexcept`.
- `CachedAndLateColdPrimariesProgressWithoutBlockingTheRHIThread` observes
  A retire its CPU list while B still has a writer. B records a pending
  graphics PSO. Independent RHI work runs while compilation is gated.
  Only after release can B translate and both primaries reach the owner.
- `DisjointPrimariesRetainAttachmentsAcrossComputeWait` uses the 5C pair
  fixture with separate attachments, inline and threaded. An independent
  same-family compute queue waits on a host-controlled timeline semaphore.
  The graphics submission waits on compute. Both points remain incomplete
  and both attachments stay retained through CPU submission in either split
  order, combined and forced serial replay. After release both points retire,
  graphics pending submissions drain and both references return to baseline.
- The existing descriptor test observes two independent worker acquisitions.
  Vulkan leases a pool per active encoder (`VulkanQueue.cpp` 42–72).
  Completion returns buffers to the pool under its free-list lock. Only
  the next borrower resets them (`VulkanCommandBuffer.cpp` 197–201, 290–296).
  Together with 5B and 5C this covers the admitted primary and child paths.
- RTX 3090, driver 616.64, Vulkan 1.4.351. With logical checks enabled,
  `test affected --report` passed both targets (336 cases). With checks
  disabled, all 209 command-list and 127 Vulkan integration cases passed.
  All nine Vulkan queue qualification cases passed in both configurations.
  All three RDG qualification cases passed with checks enabled. Logs under
  ignored `Build/` include `p175d-affected2.log`, `p175d-cmd-off.log`,
  `p175d-off.log`, `p175d-queue*.log` and `p175d-rdg.log`.
  Release, Shipping, Metal, stability and performance gates remain in 5E.

#### Win64 build and translation measurements

5E compared `3c9317da1` with P16 Stage 4 (`9edf85e59`) in a separate
checkout. Both used Release Editor, Tracy enabled and disconnected for
timing, threaded Vulkan 1.4.351, eight scheduler workers, i7-12700 and
RTX 3090 (616.64). Follow the [fixture](../../../Development/Build/Profiling.md#rendertracing).
A call includes two renders and readbacks. This measures neither editor
frame rate nor GPU execution time.

- Current `all` passed for Shipping Game and Release Editor. The first
  Release cache had Tracy disabled. Restored the preset's AUTO setting,
  verified `DURIN_WITH_TRACY=1` and rebuilt Release `all`. The Windows
  worker death test initially hit a scheduler shutdown assertion during
  CRT exit. Its terminate handler now exits the child process directly.
  All 209 command-list tests passed in Release and Debug. P16 passed 203
  in Release. Both revisions retained 16,384 block bytes at the held
  suffix and zero after drain. Unpaced and paced peaks matched at
  3,453,376 and 429,624 bytes. The held-buffer control still blocked.
- Exclude the initial runs from timing. System CPU exceeded 80% during
  the initial P16 run. Repeat current, P16, P16, current in sequence.
  Sample total and test-process CPU every 0.5 s. Keep a pair when all
  samples intersecting its two DRT spans used at most 20% of machine
  capacity outside the test. This post hoc filter reduces contention,
  without controlling clock speeds, individual cores or GPU traffic.
  Each run alternates order within three groups of 120 warmed pairs.

| Median per retained pair, ms unless noted | P16 | Current |
|---|---:|---:|
| Pairs retained out of 720 | 614 | 681 |
| Forced serial call | 6.280 | 5.852 |
| Automatic call | 7.095 | 6.428 |
| Automatic minus serial, paired | +0.760 | +0.553 |
| Automatic wins | 213 | 237 |
| Automatic primary chains waiting for texture mutations | 7 | 0 |
| Automatic primary replay active / overlapping | 0.598 / 0 | 0.515 / 0.197 |
| All replay, interval union, serial / automatic | 0.934 / 1.464 | 1.128 / 1.457 |

Current automatic replay was 10.5% slower by median paired ratio. Its
paired penalty was 0.562 ms at 15% background CPU and 0.562 ms with no
filter. The two unfiltered noise medians were +0.084 and +0.022 ms.
Capture overhead controls gave −0.031 and +0.015 ms. The relative result
survives these checks. Absolute cross-revision timing also includes
material, shader and renderer changes since P16.

- All 681 current automatic calls overlapped primary replay, compared
  with zero of 614 on P16. In the two-render workload the ten eligible
  primaries still form eight chains. Effective mutation fences fell from
  21 to 10. Chains now depend on a write or previous close. The default
  two child chains each contain eight lists and show no child overlap.
  The 24 forced-split pairs increase primary/child chains to 10/16 and
  win only 12 times. Keep the 256-command target, also the local UE 5.8
  default (`RHICommandList.cpp` 80–85, 865–871).
- Current median replay unions in microseconds, serial then automatic,
  were 58/253 for four short AO passes per graph, 294/460 for shadow
  and 326/499 for GBuffer children. These intervals can overlap.
  The union of finalization-to-handoff intervals grew from 82 to 679 µs.
  It includes useful work while earlier results are pending. It is not
  additive stall time. Separate Tracy captures show substantial RDG
  recording and native fence waits. The current median frame-fence
  counter delta was 1.19/1.26 ms excluding warmup crossings.
- Each run verified pixels and GBuffer against its own serial reference.
  All 1,464 detailed calls per run decoded without loss and handed off
  in order, with seven native submits. Paired serial/automatic payloads
  stayed at 7/23. All 24,024 chain rows and 718,872 commands matched
  grouped by call, role, name and command count. The 2,904 samples
  matched on descriptor capacity, occupancy and allocation counts.
  Live bytes fell from 36,789,392 to 36,788,976. The snapshot now has
  a fifth buffer upload pass. Each two-render automatic call has two
  more pass events and two more serial list replays/retirements (28 to
  30 serial, 54 to 56 total). Parallel list counts are unchanged.
- The reader now resolves a previous-close dependency separately from
  the recorded barrier list. In the first-ready snapshot both versions
  matched on 33 non-final texture ranges and 67 uses after joining by
  pass and resource name. Ten of 14 consumer comparisons intersect.
  Missing ranges and incompatible access still fail the audit.
  P18 should first measure moving exact prologues onto their raster
  lists and grouping compatible short AO work. Preserve readbacks,
  queue boundaries and ordered publication. No scheduler changes here.

Ignored evidence under `Build/RenderTracing/p175e-3c9317da1/` includes
build and RHI logs, `current1`, `p161`, `p162`, `current2` (DRT, CSV,
load samples and reports), `matched.txt`, `*-metrics.txt` and separate
`current-cpu` and `p16-cpu` Tracy captures.

#### Parallel translation and qualification

Deliver the following slices in order. They share the exit gates below.
Use the existing primary chains, context finalization and ordered collection
as in local UE 5.8 RHICommandList.cpp (943–946, 1319–1340, 1410).
Keep lock fences and stop collection at the first unfinished job.

- [x] 5A. On the graphics queue, admit explicit graph-local transitions
  with stable backing and buffer copies. Encode into the worker's own
  command buffer. Preserve batch boundaries and interleaved uses at ordered
  handoff. Gate A and B in both orders, compare GPU bytes and verify
  cancellation before handoff. Exercise combined chains and serial fallback.
- [x] 5B. Extend ordered physical checks to remaining bindings and children.
  Prove first claims, pending transfers, rejected tails and retirement
  with logical checks disabled before removing any physical tracking.
- [x] 5C. Compose exact barriers with raster passes and binding-heavy work.
  Prove stable descriptors, attachments and offsets. Keep unresolved
  inputs, split, rename, external selection and tracked publication ordered.
- [x] 5D. Complete the failure, late recording, cold PSO, GPU wait and
  drain matrix below, including disjoint lists and cross-queue controls.
- [x] 5E. Accept the recorded Win64 builds and tracing results for P17.
  Defer Metal qualification and candidate-driver stability testing.
  Transfer descriptor consolidation remains outside single-queue admission.

#### Acceptance results and follow-up

- [x] Prove stable handles, views, offsets and command pool ownership for
  each admitted context. Order first family claims and interleaved logical
  transitions and uses before accepting native results. Preserve ordered
  renames, external image selection, queue transfers and publication.
- [x] Update command access classification, list eligibility and
  `RecordMutation` callers together. Keep tracked publication fenced.
  Graph-local barriers with complete inputs must compose with
  eligible raster and copy work on their own lists. Use context recording
  checks where ownership is proven. Preserve immediate restrictions, real
  lock and rename fences, capability limits, parent and child ordering,
  prior close and presentation. Remove superseded restrictions and probes.
- [x] Gate two ordinary primary jobs so B finishes before A, then reverse.
  Include disjoint work and a GPU producer/consumer pair. Verify no ordinary
  transition fence delays B, ordered validation and enqueue, unchanged
  queue waits, late recording and cold PSO progress, failed A, canceled B,
  delayed GPU retirement and drain. Use deterministic gates and a binding-heavy
  pass. Do not infer independence from elapsed time.
- Original qualification matrix for future verification. Follow the [build](../../../Agents/BuildAndRun.md) and
  [test](../../../Agents/Testing.md) workflows. Cover RHICommandListTests,
  RHIThreadTests, RHIResourceTransitionValidationTests, RenderContractTests,
  RDGQualificationTests, VulkanRHIIntegrationTests and validation-enabled
  VulkanQueueQualificationTests inline and threaded. Build affected Release
  Editor and Shipping Game consumers to catch shared RHI ABI changes and
  dependencies on optional checks. For shared changes migrate Engine,
  Sandbox and RoadWeaver consumers and qualify affected Metal behavior on
  macOS. Record unavailable device gates explicitly.
- [x] Repeat the [RenderTracing fixture](../../../Development/Build/Profiling.md#rendertracing)
  separately against P16 Stage 4. Retain Tracy for CPU context. Compare
  pixels, GBuffer, ranges, job prerequisites, handoff order, native submits,
  storage and retained bytes.
  Explain changed counts. Record revision, hardware, selections, exclusions
  and ignored Build artifacts. Update [command execution](../../../Runtime/Rendering/RHI/RHICommandExecution.md),
  the roadmap and plan lifecycle. Pass remaining RDG placement evidence to P18.

Exit when production lists containing transitions and consumers translate
independently, results reach the backend in order and no failed suffix
is submitted. Timing is diagnostic. P18 can then move the complete pass
onto its owning list without another translation mechanism.

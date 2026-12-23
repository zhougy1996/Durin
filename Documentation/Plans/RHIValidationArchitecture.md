# RHI Validation Architecture Plan

Summary: Move RHI validation into a UE-style device and context decorator with ordered resource operations, submission replay and queue synchronization across Vulkan and Metal.

Last reviewed: 2026-12-24

Status: Active
Completed:

## Current Status

Stage 7 completed on 2026-12-24 using the
[RHI Transition Architecture contracts](RHITransitionArchitecture.md).
The macOS fallback gate stays open independently. For lifetime checks use
the [captured generation and pipeline state](../Runtime/Rendering/RHI/RHIResourceTransitions.md#validation-identity-and-subresources)
from transition Stage 8 and the device queues from
[Stage 9](RHITransitionArchitecture.md#stage-9-align-queue-lifetime-and-transition-fence-validation).
Transition fences do not track ordinary reads, certify retirement or
authorize reuse of an alias.
The Vulkan and renderer work in [RHI Resource Views](RHIResourceViews.md)
landed in `bb43372e6`.
See [queue replay](../Runtime/Rendering/RHI/RHICommandExecution.md#queue-dependency-validation)
for submission and drain boundaries.

The Stage 6 follow-up uses the single replay loop and resumable cursor of
UE 5.8.0 CL 53629095 (`FOpQueueState::Execute` and
`FTracker::SubmitValidationOps`). Durin retains physical queue identity and
repeatable sync point waits. UE's validation fence is consumed by one wait.
Durin's backend may coalesce signals or assign timeline values later.

Tested `2821221a8` plus the queue simplification and mixed-queue regression
with the configuration and selection below. Each mode passed 741 cases
with no failures or skips. With validation enabled, the new case checks
that replay stops at the second wait and releases the completed prefix.
Local receipts are
`Build/Stage6Queueon.cases.log` and `Build/Stage6Queueoff.cases.log`.

Tested `bb43372e6` plus the Stage 6 runtime and test changes with
Win64-Debug-DurinEditor, 14 slots, GTX 1060 6GB, Vulkan 1.4.312 and driver
`0x91908000`. Ran the ten full targets listed for Stage 3.5 plus
RHIThreadTests with `--report`. Separate `DURIN_RHI_VALIDATION=on` and
`off` runs each passed 740 cases with no failures or skips. Local receipts
are `Build/Stage6Finalon.cases.log` and `Build/Stage6Finaloff.cases.log`.
The 128 Vulkan integration cases include independent same-family and
dedicated-family queue waits, ownership round trips and readbacks.
CPU tests cover consumer-first partial flushes, repeated waits, wrong
producers, cycles, missing acquires, cancellation and device loss.
The first run exposed a canceled signal in the parallel translation
fixture. Its producer now registers the signal on a test timeline.
Metal execution, compiled-out validation and timing remain Stage 8 gates.

Stage 5 completed on 2026-12-23.

Following UE 5.8.2 `ValidateDrawing` and `ValidateDispatch` in
`RHI/Private/RHIValidation.cpp`, the context checks the effective PSO
and bindings at consumption. Durin already expands static slots at
record time. Validation retains bound resources and uses validation-only
PSO queries for shader identity and vertex elements. See
[validation at draw and dispatch](../Runtime/Rendering/RHI/GraphicsStateAndBindings.md#validation-at-draw-and-dispatch).
Native descriptor encoding and device safety remain backend responsibilities.

At Stage 5, raster storage descriptors do not distinguish reads from writes. The pass
declares the access. GPU-selected indices and counts permit only a check
of the remaining stream. All declared push words need initialization per
visible stage. Synthetic scheduling, scene and prewarm tests now provide
the required pass, attachment, pipeline, stream or push state.

Tested `be2fa41dc` plus the Stage 5 changes on Win64-Debug-DurinEditor
with Vulkan and 16 slots. The `all` build passed. With `--report`,
`DURIN_RHI_VALIDATION=on` and `off` each completed 912 cases across
16 full targets with no failures or skips. These cover the ten Stage 3.5
targets plus RHIPipelineCreationTests, RHIInitializationTests,
RendererSceneContractTests, EditorGridVulkanTests,
MaterialSceneTexturesVulkanTests and RendererResourceReloadVulkanTests.
Local receipts are `Build/Stage5All.log`, `Build/Stage5FinalOn.log` and
`Build/Stage5FinalOff.log`. Metal on macOS and compiled-out validation
remain Stage 8 gates.

Stage 4.5 completed on 2026-12-23. This supersedes the
Stage 0 and Stage 3.5 byte-interval requirement for Vulkan buffer ownership.
See [Vulkan state authority](../Runtime/Rendering/RHI/RHIResourceTransitions.md#vulkan-state-authority).

RDG already emits whole-buffer transfers. The direct Vulkan test helper
was the only partial handoff found in Engine and Sandbox. Vulkan now
rejects partial transfers at creation. Independent owners need distinct
buffers. Ordinary barriers and operations retain byte bounds. As in UE
5.8.2, a handoff covers the current allocation, including its page offset.
Durin keeps explicit paired submissions and captures the resolved owner
and validation identity at release to survive rename. Same-family queues
still synchronize. Only cross-family texture handoffs copy interval maps.

Tested `6aca30c6b` plus the Stage 4.5 source and test changes on
Win64-Debug-DurinEditor with Vulkan and 16 slots. Both
`DURIN_RHI_VALIDATION=on` and `off` passed the ten full targets listed
for Stage 3.5 with `--report`. CPU cases cover queue selection and
ownership rejection. GPU cases exercised same-family and dedicated-family
waits and readbacks with synchronization2 and legacy barriers, including
a nonzero buffer slice and an independent texture mip. All 122 Vulkan integration cases completed in each mode. Local receipts
are `Build/Stage45FinalEnabled.log` and `Build/Stage45FinalOff.log`.
Stage 8 still owns other hardware, compiled-out validation, macOS and
timing qualification.

Stage 4 completed on 2026-12-23.

Stage 4 tested `b5ad57158` plus the Stage 4 source and test changes on
Win64-Debug-DurinEditor,
Vulkan, 16 slots. Both default and `DURIN_RHI_VALIDATION=off` runs passed
the same ten full targets and `--report` selection listed for Stage 3.5.
Local receipts are `Build/Stage4FinalEnabled.log` and
`Build/Stage4FinalOff.log`. Metal fixtures were migrated by inspection.
macOS execution, compiled-out validation, independent hardware queue
qualification and timing remain open.

Stage 3.5 completed on 2026-12-23. The whole-buffer
decision supersedes the Stage 0 and Stage 1 interval requirements.
See [RHI resource transitions](../Runtime/Rendering/RHI/RHIResourceTransitions.md#exact-transition-descriptors).

Tested `b9d374f13` plus the Stage 3.5 source and test diff on
Win64-Debug-DurinEditor with Vulkan and 16 slots. Default and
`DURIN_RHI_VALIDATION=off` runs each passed all ten full targets with
`--report`: RHICommandListTests, RHIResourceTransitionValidationTests,
RHIResourceViewValidationTests, RHITransferValidationTests,
VulkanRHIIntegrationTests, VulkanQueueQualificationTests,
RenderContractTests, RendererRDGAllocatorTests,
StaticMeshRenderPreparationVulkanTests and MaterialRenderingVulkanTests.
Local receipts are `Build/Stage35FinalEnabled.log` and
`Build/Stage35FinalOff.log`. Metal fixtures were migrated but require
macOS for compilation and execution. Compiled-out validation, independent
hardware queues and timing remain separate gates.

The audit found one tracking state per RDG buffer and no required Renderer
or Sandbox call changes. Vulkan and Metal already report partial writes
through the common validation path. Native suballocation, flush and
ownership ranges stay exact. The Vulkan rename fixture now patches before
split Begin. Separate negative tests reject a second split and disjoint
use while the first split is open. Second-region copy diagnostics use
independent texture subresources.

Stage 3 completed on 2026-12-22.
Stage 3 tested `28992f0dc` plus the source and test changes in
`8855eaff4`. On Win64-Debug-DurinEditor using the Stage 0
hardware, Tracy and 14 slots, default and `DURIN_RHI_VALIDATION=off`
processes each passed 1,078 cases in 14 targets, zero skipped.
The Stage 2 selection now has 204 RHICommandListTests cases. Added
StaticMeshRenderPreparationVulkanTests 14 and MaterialRenderingVulkanTests
13. Local receipts are `Build/Stage3RHIFinalEnabled-28992f0dc.log` and
`Build/Stage3RHIFinalOff-28992f0dc.log`. The `all` build and the five
Stage 2 qualification targets plus DirectionalShadowBaselineVulkanTests
built successfully. Qualification targets were compile-only. Metal,
compiled-out validation, independent hardware queue qualification and
timing remain open.

Stage 2 completed on 2026-12-22. Tested `99be18ce5` plus the source and
test changes in `28992f0dc` on Win64-Debug-DurinEditor with the
Stage 0 hardware, Tracy and 14 slots. Default and `DURIN_RHI_VALIDATION=off`
processes each passed 1,050 cases across 12 targets, zero skipped.
The seven Stage 1 targets now include 203 RHICommandListTests cases.
The other five were RHIPipelineCreationTests 20, RenderContractTests 297,
RendererSceneContractTests 167, RendererRDGAllocatorTests 8 and
ViewportTests 182. Local receipts are `Build/Stage2RHIEnabled-99be18ce5.log`
and `Build/Stage2RHIOff-99be18ce5.log`. The `all` build passed. GBuffer,
HDRDisplayMapping, VolumetricCloud, VulkanCreation and VulkanQueue
qualification targets built only. Metal, compiled-out and timing coverage
remain open.

Stage 1 completed on 2026-12-22. Tested `cf7fa0cf9` plus the Stage 1 source and
test diff in `99be18ce5`. Subsequent documentation edits do not affect
the tested inputs. On Win64-Debug-DurinEditor with the same hardware,
Tracy and 14 slots as Stage 0, the seven targets below passed 375 cases
per mode, zero skipped. RHICommandListTests increased to 202. The other
counts are unchanged. Separate default and `DURIN_RHI_VALIDATION=off`
receipts are `Build/Stage1RHIEnabled-cf7fa0cf9.log` and
`Build/Stage1RHIOff-cf7fa0cf9.log`. The latter verifies forwarding with
validation off. The three new recorder cases exercise operations only
when validation is enabled. The same preset passed an `all` build covering
Engine and Sandbox after the shared resource and batch layouts changed.
Metal, compiled-out and timing coverage remain open for qualification.

The Stage 0 baseline below covers `7ee2a5e4e` with runtime changes
`3b38bfb9b` and `9881b6b3d`.

Win64-Debug-DurinEditor, Tracy enabled, 14 slots, GTX 1060 6GB, Vulkan
1.4.312, driver `0x91908000`. Separate default and
`DURIN_RHI_VALIDATION=off` processes each passed 372 cases, zero skipped.
Full targets and counts per mode were RHIInitializationTests 10,
RHICommandListTests 199, RHIResourceTransitionValidationTests 15,
RHIResourceViewValidationTests 7, RHITransferValidationTests 7,
RHIThreadTests 13 and VulkanRHIIntegrationTests 121. Local receipts are
`Build/Stage0RHIEnabled-7ee2a5e4e.log` and `Build/Stage0RHIOff-7ee2a5e4e.log`.
The sandbox build hit MSVC C1902. The same selection built and ran outside
the sandbox. No baseline test failures. Metal requires macOS and remains
unmeasured. Compiled-out, queue qualification and timing gates remain open.
Retain the existing Windows Vulkan restart mitigation during comparisons.

[Native Test RHI Consolidation](NativeTestRHIConsolidation.md) owns its
original parity evidence, test-device decisions and outstanding macOS Metal
gate. This plan owns subsequent architecture changes and their regression
coverage. Keep the failure semantics of [RHI Creation Contract Tightening](RHICreationContractTightening.md).
No test removal or change to Renderer or RDG call syntax is required.

Stage 7 builds on `1c6a89a0d`. UE 5.8.2 `RHIValidationCommon.h:291-335`
and `RHIValidation.cpp:896-915,2278-2336,2365-2379` separate transient
acquisition, discard, overlap checks and state reset. Durin transfers
whole allocations, so an overlap checks both endpoints and commits
discard and acquisition together. A terminal discard ends the last
owner. [Pool events](../Runtime/Rendering/RHI/RHIResourceTransitions.md#transient-ownership-and-reuse)
use the same generation state without adding GPU barriers. The renderer
retains the native completion and borrower checks. Independent allocations,
renamable CPU buffers and exports do not join alias chains.

The creation audit retained initial private access seeding, ordered Vulkan
staging and mapped write events and the Metal transfer hook. Aliasable
storage images defer their first layout transition until acquired. Buffer
state initialization publishes one backing even with concurrent first
users. Presented access and validation state live on the swapchain view.
Ordered validation holds the selected generation independently of native
retirement. Two Vulkan tests previously read a returned texture through
allocator-held references. Both now snapshot the last alias inside RDG.

Stage 7 passed on 2026-12-24 with Win64-Debug-DurinEditor, RTX 3090
and Vulkan 1.4.351. The workspace build passed (`Build/Validation7all.log`).
With `DURIN_RHI_VALIDATION` set to `on` and `off`, each run passed all 20
targets (`Build/Validation7on.log` and `Build/Validation7off.log`).

```text
RHICommandListTests RHIResourceTransitionValidationTests
RHIThreadTests RHIInitializationTests
RenderContractTests VulkanRHIIntegrationTests
VulkanQueueQualificationTests GPUSceneVulkanTests
EditorGridVulkanTests ViewportTests
RendererResourceReloadVulkanTests RendererSceneContractTests
MaterialRenderingVulkanTests GBufferQualificationTests
RHIResourceViewValidationTests RHITransferValidationTests
RendererRDGAllocatorTests StaticMeshRenderPreparationVulkanTests
MaterialSceneTexturesVulkanTests RHIPipelineCreationTests
```

With validation enabled, 40 isolated cases passed across command lists
(17), initialization (4), RDG (5), Vulkan integration (8), renderer pool
reuse (1) and allocation (5). The Vulkan queue characterization target
also passed as a whole. Local logs use `Build/Validation7<group>.log`
with groups `life`, `init`, `graph`, `gpu`, `pool`, `alloc` and `queues`.
Pool coverage includes inline and threaded execution with same-family
and dedicated queues. Compiled-out validation and Metal remain open
for Stage 8.

## Goal

A new backend should get common validation by implementing the RHI contract.
It supplies physical resource facts and native commands. The validation layer
checks logical execution state immediately and replays resource history in
submission order, independent of translation worker completion order.

### UE reference and selected boundaries

Reference UE 5.8.0 CL 53629095 under
`E:/Programs/Epic Games/UE_5.8/Engine/Source/Runtime/RHI`. Use the symbols
below to relocate the reference on other hosts. Match behavior and ownership
while preserving Durin's byte bounds checks, RAII and submission model.

| UE source and symbol | Durin decision |
| --- | --- |
| `Public/RHIValidation.h`, `FValidationRHI` | Install one device decorator at initialization. It owns wrapping, resource initialization, finalization and validation queues. Disabled devices expose the native RHI directly. |
| `Public/RHIValidationContext.h`, `FValidationContext`, `FValidationComputeContext` | One decorator with distinct graphics and compute state for Durin's combined interface. Check pass, PSO, binding and argument contracts at execution. |
| `Public/RHIValidationCommon.h`, `FResource::GetWholeResourceIdentity`, `FResourceIdentity`, `FTracker` | Track each resolved buffer generation as a whole. Keep texture state per aspect, mip and layer. |
| `Private/RHIValidation.cpp`, `FValidationCommandList`, `RHICloseTranslateChain`, `RHISubmitCommandLists` | Seal operations before native context reuse. Pair them with optional native batches or pass children. Submit each ready prefix and the serial tail through the same consumer. |
| `Private/RHIValidation.cpp`, `FOperation::Replay`, `FOpQueueState::Execute`, `FTracker::SubmitValidationOps` | Replay per logical pipeline with a resumable cursor and explicit dependencies. Keep native queue scheduling in the backend. |
| `../VulkanRHI/Private/VulkanBarriers.cpp`, `GetCurrentAllocation()`, `NeedsQueueFamilyOwnershipTransfers()` | Follow UE 5.8.2's whole-allocation buffer barrier and distinguish queue synchronization from queue-family transfer. Keep Durin's explicit handoff API. |

Keep implementation types private to RHI where possible. Expose only required
backend events and resource hooks. Preserve general checks, native bounds,
thread affinity, lifetime and device failure handling in every validation mode.
UE-specific features without a Durin producer, such as explicit UAV overlap
scopes, are outside this migration. Record any newly discovered producer in
Stage 0 before assigning coverage.

### Integration obstacles

| Obstacle in the baseline | Required resolution | Gate |
| --- | --- | --- |
| Concrete device access through globals, native extensions and test overrides can bypass a decorator. | Audit all device acquisition and teardown paths. Restrict native access to platform operations. | 0, 2 |
| Default and physical contexts are borrowed. Independent contexts transfer ownership. | Cache a single wrapper per live borrowed context. Detach uniquely owned contexts once, before native finalize. | 2, 3 |
| Serial execution can resume between parallel runs. | Submit complete batches before Vulkan extracts payloads. Preserve order across resumed handoff and empty native batches. | 3 |
| `PriorUses` currently connects resource assertions to Vulkan barriers. Metal validates transitions during encoding. | Migrate both sides of each ordered dependency together. Keep physical ownership checks independent. | 3, 4 |
| Final descriptor offsets and backing changes may only be known inside a backend. | Reuse resolved metadata or emit a narrow event at the point of resolution. Never mirror native descriptor caches. | 5, 7 |
| Logical pipelines, physical queues and queue families may differ. | Map waits to the actual sync point and logical producer. Keep native scheduling and ownership authoritative. | 4.5, 6 |
| macOS execution requires a Metal-capable host. | Retain a separate macOS gate and report unavailable hardware explicitly. | 8 |

## Execution and evidence

Use the [build workflow](../Agents/BuildAndRun.md) and
[test selection and result reuse rules](../Agents/Testing.md#choose-execution).
For shared interfaces, search source and tests in every project in
`Durin.dworkspace` including Engine and Sandbox. Migrate consumers in the
same change and validate the owner and affected targets. Use the smallest
sufficient selection unless a gate below explicitly expands coverage.

Each stage depends on the preceding stage. Keep each landed change runnable.
Use one writer per validation fact. A new recorder can be tested independently
before cutover. Never let deferred assertions observe transitions committed
early by another path. If stages 3 and 4 cannot switch independently, land
their production cutover together and record evidence for both. Do not add a
persistent choice between old and new trackers.

For each gate record revision, configuration, target and case selection,
backend, validation mode, result and remaining exclusions in Current Status.
Keep raw logs under `Build/` or in CI. For failures verify the operation,
resource range, pipeline and available pass or shader context, plus the
absence of unintended state changes. Use isolated negative cases for terminal
diagnostics and value-level tests for recoverable state algorithms.

## Implementation Stages

### Stage 0: Establish the baseline and resolve integration decisions

- [x] Trace default, queue, independent, parallel child and test contexts from
  device creation through release. Inventory concrete casts, context overrides,
  direct backend calls and submission paths that bypass `RHIGetCommandSubmission`.
- [x] Map every validation state writer and reader, including host writes,
  initialization, publication, split barriers, queue transfers and aliasing.
  Classify each as immediate contract, ordered operation or physical invariant.
- [x] Resolve and record the native device access mechanism, authoritative
  ordering point for each submission path, lifetime of backing identities,
  publication timing and the boundary where unresolved waits become errors.
  Identify any true synchronous bypass requiring immediate replay.
- [x] Select registered CPU and backend cases. Capture existing failure
  diagnostics and valid output for copy, draw, dispatch, a parallel pass and
  queue transfer. Select a representative workload and define acceptable
  validation-off overhead and validation-on memory growth before measuring.
- [x] **Exit** Record the path-to-owner and case matrix, exact baseline
  selections, measured settings, known failures and unavailable lanes.
  Every bypass has a migration owner or a justified native-only contract.

#### Stage 0 audit at `7ee2a5e4e`

Scope covers `Engine/{Source,Tests}` and `Sandbox/{Source,Tests}`. Paths below
are relative to the owning runtime module or native test directory. No
additional Sandbox implementation of the audited device, context, submission
or validation-state hooks was found. Recheck all projects on API changes.

#### Context lifetime and platform access

**Decision for Stage 2.** Give every validation context the same non-owning
reference to its inner context. Remove the wrapper's `Owned` member and
`Borrow`, `Own`, `Unwrap` split. The two lifetimes belong to the existing
device and translation chain. Avoid a registry of outstanding workers,
shared ownership, a context pool or a second lifetime policy in the decorator.

| Path and current owner | Migration and release point |
| --- | --- |
| `RHIGlobals.cpp:59-87,177-202` publishes `CreateBackend()` before inline or threaded Init, shuts down the PSO cache and deletes the device. | Install the decorator before Init, including injected devices. Keep a single public pipeline cache and forward native initialization. Drain and discard outstanding validation work, unlink wrappers before native Shutdown and clear identity on restart. |
| `RHIValidationContext.cpp:63-111,550-595` links both directions. Default and queue contexts own their outer wrapper. `VulkanContext.cpp:332,1638` selects physical contexts. Metal exposes one default in `MetalDynamicRHI.cpp:320`. | Device owns one stable outer per distinct native default or queue context. Reuse it for queue aliases. Propagate the executing logical pipeline on switches, even when native identity is unchanged. No per-command wrapper allocation. |
| `RHICommandList.cpp:290-316,1657-1670` obtains independent encoders into the chain's finalize arguments. Vulkan creates primary and secondary objects in `VulkanContext.cpp:182,266` and consumes them at 275-310. | Keep the sole native unique owner in the chain's existing per-pipeline storage. Store the optional decorator alongside it. Give recording code a reference to the active interface. Seal and destroy the decorator before moving native owners into finalize. Cancellation destroys outer then inner without publication. No mutable worker state on the device. |
| `RHICommandList.cpp:2336` wraps an executor override. Direct tests also wrap stack contexts. | Executor or scoped fixture owns only its decorator and drops it before the supplied target expires. Reuse an existing outer. Exercise overrides without a global device. |
| `DynamicRHI.h:385-395` casts directly. `FVulkanDynamicRHI::Get()` reaches VulkanMemory, VulkanViewport, test support, memory policy and creation qualification. Metal's `GetMetalSubmissionQueue` uses dynamic_cast. `VulkanContext.h` unwraps for native operations. Vulkan test support, sampling, conformance, PSO cache and diagnostics downcast the global, as do GBuffer, HDR and volumetric cloud qualification consumers. | Route CastDynamicRHI and GetMetalSubmissionQueue through a backend-only native-device accessor returning self by default and forwarding through the decorator. Check backend identity before typed access. Migrate casts, including test support, together. Keep ordinary commands on the public device. |
| StubDynamicRHI, initialization, command-list, PSO cache, GPUScene, scene viewport, PSO precache and RDG execution and allocation fixtures override entry points or replace globals. | Migrate factory overrides with the interface. Explicitly decorate execution fixtures. Keep null creation stubs and scoped global swaps local. Preserve restoration after failure. |

UE `RHIValidation.cpp:597-674,677-717` links the default once and creates
parallel outers per request. UE Vulkan `VulkanCommands.cpp:933` allocates
the independent primary and `VulkanSubmission.cpp:246-319` retains immediate
contexts and deletes completed independent ones. Durin keeps deterministic
cancellation via its existing unique owners. Stage 2 must change acquisition
and finalize arguments together so that a worker cannot return a dangling
reference or pass an outer to a backend cast.

#### Validation responsibility and write inventory

I = immediate contract checked at recording or execution. O = logically
ordered validation history. P = mandatory native or lifetime invariant.
Published access is a separate execution input in both modes.

| Current producer, mutation and reader | Decision and stage |
| --- | --- |
| `RHIResources.cpp:1034-1053` lazily creates buffer and texture states. `VulkanBuffer.h:80` redirects to the current backing. `RHITransition.cpp:187-254` validates exact or binding uses now or appends to the inner tracker. | O, 1. Initialize a stable state identity before sharing. Capture resolved backing, absolute range and retained generation at execution. Never resolve a renamed handle again at replay. Move history writes to one ordered consumer. |
| `RHICommandList.cpp:1036-1107,1436` resolves Tracked and retains resources. `RHITransition.cpp:258-341` reads publication, checks pipeline masks and publishes via `RHIContext.h:119`. Vulkan texture readback and viewport also read published access. | I + O, 4. Resolve against the execution-time snapshot. Keep whole-resource publication at accepted `RHISetTrackedAccess` before subsequent resolution, including explicit publication. Validate a captured snapshot in order. Never republish at retirement. Internal partial barriers do not publish. |
| `RHITransition.cpp:164-185,287-316` owns pending split ranges, CheckTransition, SetAccess and Commit. CommandList begins after native begin and ends before native end. Vulkan RecordBarriers and split completion commit immediate batches. `MetalResourceState.cpp` checks all then commits. | O, 4. Record begin after native begin and close before the end barrier check, preserving fallback semantics. Preflight every range before changing state. Keep open-split overlap rejection and exact before-state checks distinct from binding compatibility. |
| `VulkanBuffer.cpp:58-59,184-198,233-247` seeds creation, clears publication on backing changes and writes None or HostWrite. `VulkanTexture.cpp:320,508,563` publishes initial access and marks staging writes. Metal seeds initial data in `MetalDynamicRHI.cpp:34` and marks TransferWrite in `MetalCommandContext.cpp:683`. | O, 1/4/7. Seed private initial contents once. Order later mapped, staging, update and rename events against preceding work before consumers. Preserve partial intervals, offsets and initial pipeline masks. Native mappings and allocation retention stay P. |
| `VulkanViewport.cpp:63,85,91` exchanges access with the acquired image via `RHIResources.h:677` and sets color access. | O, 7. Associate history with the actual image generation across acquire, release and recreation. Keep image availability and presentation P. |
| `RHIValidationContext.cpp` writes pass name/layout, graphics and compute layouts and scoped diagnostics. It checks copy batches, uniform capacities, parameter updates, indirect arguments and pass compatibility. Child pass metadata is copied on acquisition. | I + O, 5. Keep immediate structure checks and shader metadata. Capture operation, pass, region and range by value for replay. Preserve compatible PSO reuse across passes and reset at frame boundaries. |
| `VulkanPendingState.cpp:42,319,617-660`, Vulkan Context AssertAccess and `MetalCommandContext.cpp:211,1097-1122,1219,1345-1387` consume actual attachments, descriptors, dynamic offsets, index and vertex ranges. | I + O, 5. Bind updates change logical slots. Draw and dispatch validate completeness and record effective reads and writes. Keep native encoding checks P. Reuse resolution helpers and emit resolved facts only where the outer lacks them. |
| `VulkanTransition.cpp:10-96` checks family ownership, replays prior uses, commits barriers and replays the tail. `VulkanQueueTransfer.cpp:145,172,232-233` checks release and commits destination access on acquire. | O + P, 4/6. Keep CanUse, Claim, ownership ranges and native release/acquire transactional in Vulkan. Move logical access to ordered operations. Preflight before committing physical ownership. Never hard-code Graphics for a future compute batch. |
| `RHICommandList.cpp:1085` retains alias endpoints. `VulkanContext.cpp:970` emits a memory barrier. The current use-only variant carries no alias lifetime. | P + O, 7. Preserve the native barrier. Record reuse and reject stale identities only for supported lifetime events. |
| RHI command-list and Vulkan transition tests seed or inspect `GetValidationState()`. Vulkan creation and queue qualification read exact ranges. RDG fixtures observe publication. | 1/4. Move deliberate setup to scoped fixtures, observe results at the same handoff point and retain tests of publication with validation off. |

#### Ordering and bypass decisions

Use UE's completed list and resumable queue model. Accept a segment once at
the earliest ordered handoff. A native flush must see the preceding accepted
segment even if it originates inside a backend. Preserve native submission
failures and never treat validation progress as GPU completion.

| Entry and bypass | Authoritative point and owner |
| --- | --- |
| `RHICommandList.cpp:1885-1914` resumes independent chains. Vulkan Enqueue immediately calls ReplayAccess before merging payloads. | Stage 3 replaced the per-batch Enqueue path. Collect submits complete ordered prefixes through the validation decorator. Direct submit consumes only the detached tail. |
| Parallel pass children finalize in Vulkan and replay in `VulkanContext.cpp:575`. | Stage 3 parent appends sealed children by execution index at EndParallelRenderPass. Discard abandoned unpublished children. Inline fallback uses the parent recorder. |
| Viewport begin, present, ordinary submit and end frame in `RHICommandList.cpp:862,888,2245-2260`. Vulkan device frame calls use the immediate context directly. | Stage 3 seal at each corresponding finalize, including validation-only work. Reset outer state on the device frame route too. Keep native frame bookkeeping local. |
| Vulkan queue switches and EndGPUSubmission call EnqueueContext at `VulkanContext.cpp:342,387`. FinalizePendingContexts can collect multiple contexts. | Stages 3/6 seal on the executing context before detachment and carry one ordered segment per logical pipeline. Record begin waits and end signals using the actual reservation. Never infer producer order from worker finish or family alone. |
| Vulkan staging and readback copies re-enter GetHighestLevelContext from Buffer, Texture and Context. Readback, idle and allocation pressure call SubmitPendingContexts directly. Descriptor waits can reach TrySubmitPendingAllocation. | Stages 3/4 retain one logical copy observation. Seal before internal submit via a narrow pre-flush hook. Allocation waits drain only the selected producer dependency closure, leaving unrelated work pending. A previously accepted payload is never replayed twice. |
| Metal commits viewport, texture update, synchronous read and queued readback directly at `MetalCommandContext.cpp:399,778,846,887,1004`, besides normal submission at 1561. | Stages 3/7 order preceding work and resolved internal access before direct commit. Keep command buffers, timelines and completion handlers native. Synchronous reads must validate their dependency prefix before returning bytes. |
| `VulkanDynamicRHI.cpp:402` exposes a raw command buffer through ExecuteSynchronousOperation. | Stage 3 seal the preceding logical prefix at entry. Treat opaque native work as P. Require explicit RHI transitions for externally visible state changes. A CPU synchronous callback alone does not imply a GPU drain. |

No general immediate replay shortcut is required. Inline and threaded paths
use the same ordered consumer. Advance ready queues on handoff and resume
blocked waits on producer arrival. Reject a missing producer or cycle only
when a required dependency closure is sealed for native submission or a
complete idle/shutdown drain cannot progress. A poll, timeout, partial
enqueue or unrelated allocation wait cannot establish a global deadlock.
On cancellation release unaccepted segments. On device failure abandon
blocked validation references through device teardown and retain native
quarantine rules.

#### Baseline case matrix and budgets

The following checks passed in the full target runs. Diagnostic fragments
are existing assertion matchers or error returns. Validation-only branches
are conditional. A passing disabled test does not imply it executed them.

| Workload | Valid result | Rejection or diagnostic |
| --- | --- | --- |
| Copy | `PublicCopyMatrixPreservesExactBytes` preserves bytes across directions. | `CopyChecksRunAtOrderedHandoffBeforeSubmission` matches `Copy source region 1` and `Copy destination region 1`. |
| Draw | `DynamicOffsetsReuseSparseArrayDescriptorsAndSelectCorrectPixels` checks pixel selection. | `ValidationReportsThePassAtExecution` matches `incompatible render targets pass=InvalidPass` and indirect offset 4, size 16. |
| Dispatch | `UniformBindingsCaptureVersionsAndStorageUsesExplicitBuffers` checks inline and threaded draw and compute output. RGBA pixels are (10,30,50,255) twice, (20,30,50,255), (20,40,50,255). | `IndirectArgumentABIAndValidationAreExact` checks 12-byte arguments and MisalignedOffset at 2. `SingleQueueRequiresGraphicsForCompute` matches `independent compute queue`. These cover argument and routing errors, not a missing compute binding at execution. |
| Parallel pass | `DescriptorSetsReuseCommonStateAcrossMaterialAndCompatiblePipelineChanges` checks secondary order via pixel readback and six native descriptor creations. `PrimaryAndChildUsesClaimAtHandoffAndRetainUntilRetirement` covers child lifetime. | `SubCommandListsRejectWrongPass` matches `ActiveRenderPass`. `SubCommandListsCannotBeSubmittedIndependently` rejects direct child admission. |
| Transfer | `SharedRHIQueueTransferRoundTripsOnSameFamily` and `SharedRHIQueueTransferRoundTripsOnDedicatedFamily` exercise producer and consumer paths. `RequiresExactAcquireAndPreservesUntransferredRanges` restores the full 64-byte range. | The latter rejects half of the 16-byte release, a wrong family or token and duplicate acquire. `RejectedMultiRangeReleaseIsTransactional` checks failure atomicity. |

**Proposed Stage 8 budgets, set before timing.** Use the
[collection workload](../Development/Build/RenderingPerformanceBaseline.md#binding-update-and-submission-workload)
on the same exclusive Vulkan host and optimized configuration at this
baseline and the candidate. Keep identical driver, Tracy settings, scenes,
three runs, 30 warm-ups and 120 samples. Compare medians of run medians and
p95s. With validation off allow at most 5% median and 10% p95 regression,
zero validation allocations and unchanged draw counts. Collect separate
recording and submission scopes because RenderView alone excludes frame
boundaries. With validation on, use the same fixed in-flight depth and
measure peak live bytes attributable to operations, ranges and retained
references. Allow at most 25% growth over the enabled baseline, zero pending
operations after full drain and no increasing retained bytes across repeated
drains. For zero baselines require explicit review of new fixed storage.
Instrument both revisions equivalently before comparison. These are local
acceptance decisions. No timing or memory qualification was run in Stage 0.

### Stage 1: Replace the resource identity and operation model

The Stage 1 cutover includes independent Vulkan full transitions from
Stage 4. Keeping the old barrier prefixes would require a second ordering
mechanism for the same operations. The native ownership preflight and
commit still bracket ordered replay. The immediate path still performs
ordered access checks and publication. Split markers share a value-only
range and access comparison across immediate and deferred execution.

The tracker now owns typed operations and transfers a move-only list.
The CPU cases exercise split, publication, alias reset and logical fence
operations directly. Their production routing stays with Stages 4, 6 and
7. A blocked list can resume, but device queue scheduling, native sync
point mapping and transient lifetime policy remain separate work.

- [x] Implement resource-associated validation state, canonical backing
  identity, byte intervals and aspect, mip and layer ranges. Preserve exact,
  binding and publication access semantics. Retain the referenced generation
  until replay or cancellation releases it.
- [x] Introduce typed operations for assertions, full and split transitions,
  tracked access, aliases, signals and waits. Store owned immutable inputs
  and diagnostics. Start with a simple tagged representation.
- [x] Build a context-local recorder and a move-only completed list. Separate
  recording from replay. Give the ordered consumer exclusive mutation of
  shared validation history after initialization.
- [x] **Exit** CPU cases distinguish overlapping and disjoint views of one
  backing, adjacent intervals, different aspects and independent mips.
  Recording and cancelling leave state unchanged. Replay survives destruction
  of caller arrays and handles. Repeated finalize cannot replay an old list.

Evidence in `FRHICommandListTests` includes
`ValidationReplayPinsBackingAcrossRenameAndCancellation`,
`ValidationReplaySeparatesImageGenerationsAndSubresources`,
`ValidationReplayResumesSplitAtWaitWithoutRepeatingPrefix` and
`CopyValidationTracksExactUsesUntilOrderedReplay`. The latter now checks
replay diagnostics and padded footprint boundaries through the sealed list.
Vulkan coverage includes the Stage 0 matrix and
`GraphicsPrimariesEncodeInterleavedBarriersAndCopiesInEitherOrder`.

### Stage 2: Install the device and context decorators

- [x] Install `FValidationRHI` at the device factory. Migrate context creation
  and finalize entry points out of the base RHI wrapping helpers. Forward
  capabilities, creation failures, native extensions and device teardown.
- [x] Keep the outer uniformly non-owning. Move native ownership to the
  chain for independent work and keep device contexts device-owned.
  Remove wrapper ownership transfer and test cancellation before finalize.
- [x] Move recorder, diagnostics and pass state to the outer context. Preserve
  logical pipeline changes, default context identity and independent ownership.
  Keep pending native facts available through narrowly scoped migration hooks.
- [x] Confirm wrapping policy for external contexts, tests and device restarts.
  Release cached wrappers before their borrowed targets disappear.
- [x] **Exit** Repeated acquisition never double-wraps. Switching pipelines
  selects the correct logical state. Null creation, cancellation, reinitialization
  and teardown release each owner once. Enabled and disabled runs forward the
  same valid native work and return the same creation results.

`DeviceDecoratorPreservesNativeResultsAndScopedContextLifetime` covers
null creation, native capability identity, repeated acquisition, external
scope teardown and two device lifetimes. Serial pipeline switching and
independent cancellation run in RHICommandListTests. Vulkan integration
covers primary and child handoff and internal barriers. The decorator
seals operations before native finalize. Stage 3 removed the temporary
`bRequireBatch` flag when common batches took over validation-only work.

### Stage 3: Preserve order through finalization and submission

- [x] Seal the recorder before native finalize or reuse. Pair operations with
  optional native work in `FValidationCommandBatch`. Keep validation-only
  batches alive. Discard unsubmitted operations on cancellation.
- [x] Implement a device-owned `FValidationSubmission` around
  `IRHICommandSubmission`. Cover local and pending finalize, viewport begin,
  present, end frame, ready prefixes and direct submit. Collect complete
  batches in chain order. Replay each prefix once before native consumption.
  Preserve serial tail order at direct submit.
- [x] Wrap parallel children. Inherit pass metadata, isolate mutable bindings
  and append child operations at the parent's execution point in child index
  order. Handle serial fallback, cancellation and parent failure.
- [x] **Exit** Force workers to finish in reverse order and pause handoff
  between children. A serial prefix, two independent batches and a serial
  tail produce the same history and first failing access as serial execution.
  Cover empty work, operations without payloads, native-only work and early
  submission followed by an explicit tail submit. No cancelled list mutates
  history or retains resources.

The Stage 3 design supersedes the Stage 0 enqueue decision. UE 5.8
`FSubmitState::Submit_SubmitToGPU` collects each contiguous ready prefix,
submits it and resumes at the first gap. Durin now follows that eager path
for independent translation. It has no separate batching switch. The
device-owned `FValidationSubmission::Submit` handles the role of UE's
`FValidationRHI::RHISubmitCommandLists` for both the device and scoped test
contexts. A serial tail is a one-element submission. Vulkan still owns
queue ordering, physical ownership and GPU retirement.

`OrdinaryPrimaryJobsCloseBeforeSerialBoundaries` pauses handoff at a gap.
`SerialListsAndReversedChildChainsShareOneOrderedSubmission` records a
dependent state change in each child and forces reverse completion.
`ValidationSubmissionConsumesDetachedSegmentsOnlyOnce` covers detached
cancellation, parent rejection, empty and native-only work, logical work
without payloads, and matching first failures in serial and grouped replay.
`PublicCopyMatrixPreservesExactBytes` observes three Vulkan tokens before
explicit submit and one more for the tail, then verifies readback.

Deferring serial checks required moving the associated barriers, split
markers, write events and publication checks into the same stream here.
Stage 4 retains its dedicated acceptance matrix and the audit of physical
ownership on failed preflight. Cross-queue blocking and resumption remain
in Stage 6. Backend-only submission and opaque Vulkan integration drain
the serial prefix at their entry boundaries.

### Stage 3.5: Track buffer access and pipeline state per whole resource

Follow UE's `GetWholeResourceIdentity()` for buffer assertions. Independent
byte states require interval splitting and merging throughout replay, while
copy bounds and native synchronization already carry their own byte ranges.

- [x] Replace `FBufferState` intervals with one access and pipeline mask per
  resolved buffer generation. Remove interval updates and use the same whole
  identity for assertions, transitions, pending splits and publication.
  Retain the captured backing across rename and keep texture subresources
  independent.
- [x] Audit RHI, RDG, renderer and backend callers for partial transitions.
  Migrate incompatible simultaneous uses to distinct logical buffers or
  order them with whole-buffer transitions. Reject conflicting after-states
  for one generation in a batch before applying any changes.
- [x] Adapt Vulkan and Metal uploads, mapped writes, staging and readback
  reuse. Preserve byte offsets and sizes for views, copies, draw bounds,
  diagnostics, RDG overlap checks, native barriers and physical queue
  ownership. Keep independent staging allocations safe during reuse.
- [x] **Exit** Replace interval-layout tests with observable behavior.
  A transition through one view changes the state seen through a disjoint
  view of the same generation. A stale prior state or use through either
  view during a split fails. Verify rename isolation, independent texture
  subresources, partial upload and readback contents, out-of-bounds rejection
  and exact native ownership ranges. Exercise serial and deferred replay
  and confirm valid transfers still work with validation off.

### Stage 4: Move transitions and access publication into ordered replay

- [x] Record assertions and full barriers in one stream. Validate a transition
  batch against its required pre-state before applying its effects. Preserve
  ordering relative to copies, host updates and backend-generated initialization.
- [x] Move split bookkeeping from `RHICommandList.cpp` to validation context
  operations. Resolve resources at execution. Preserve the open interval
  between begin and end even when the backend emits a full barrier fallback.
- [x] Separate logical validation of `RHISetTrackedAccess` from externally
  visible publication. Preserve the existing publication point and masks.
  Keep the single Vulkan stream introduced in Stage 1 and remove Metal's
  duplicate logical commits. Keep native layout transitions and queue
  family checks intact.
- [x] **Exit** Test use before barrier, use after barrier, wrong prior state,
  unmatched end, overlapping split, legal access to another buffer or a
  disjoint texture subresource during a split, invalid
  publication mask and a failing later entry in a batch. Serial and deferred
  paths agree. Failed preflight leaves ownership unchanged. Physical ownership
  violations still fail with RHI validation off.

UE 5.8.2 CL 56702186 records split operations and tracked access in
`FValidationContext`. Durin already had the ordered stream in Stage 3.
The command list retains the same-list pairing and seal checks required
by the recording contract. Resource conflicts now use the captured
generation at replay. The split batch test retries a rejected End and
verifies a third mip remains usable. The publication test observes the
external value before replay and the logical value after submission.

The audit found no remaining Metal logical commit during barrier encoding.
Metal and Vulkan tests now exercise the common replay implementation.
Vulkan still preflights physical ownership independently of validation.
A failed native preflight makes no claims in its batch. Deferred logical
failure is terminal and does not undo earlier serial encoding or claims.
See [transition ordering](../Runtime/Rendering/RHI/RHIResourceTransitions.md#vulkan-state-authority).

### Stage 4.5: Track Vulkan buffer ownership per backing and simplify same-family handoffs

Build on Stage 4 before centralizing draw and dispatch checks. RDG and RHI
validation already track one state per buffer generation. Neither can
represent independent pipeline states for disjoint views of one buffer.

- [x] Replace buffer interval splitting, merging and range-set matching with
  one owner family and at most one pending handoff per exclusive buffer
  backing. Keep the shared interval tracker for texture aspects, mips and
  layers. Preserve concurrent uniform-page sharing.
- [x] Audit `FRHIQueueTransferDesc` producers in RDG, direct RHI callers
  and tests. Require whole-buffer handoffs and reject partial requests at
  creation before recording. Migrate callers that need independent owners
  to distinct buffers. Retain exact byte bounds for views, copies, mapped
  writes, readbacks and ordinary barriers.
- [x] Resolve and retain the backing at release. Use its allocation offset
  and full logical size on both sides, including after rename. Never widen
  a handoff to adjacent allocations in a shared native buffer. Use the same
  ownership unit for serial claims, independent primaries and pass children.
- [x] Keep single-queue work on ordinary barriers. Between distinct queues
  in the same family, use `VK_QUEUE_FAMILY_IGNORED` and skip family changes
  and ownership state copies. Preserve first-use and wrong-family checks,
  handoff pairing, producer waits, memory dependencies and validation events.
- [x] Across families, keep matched release and acquire barriers for exclusive
  buffers in both synchronization2 and legacy paths. Preflight the entire
  batch before changing owners. Reject use while released, wrong family or
  token, and duplicate acquire even with RHI validation off.
- [x] **Exit** Replace partial buffer ownership expectations with whole-buffer
  rejection and round-trip tests. Cover disjoint views, rename, neighboring
  suballocations, failed batch tails and independent texture subresources.
  Verify same-family synchronization and cross-family data preservation
  with validation on and off. Exercise both barrier encoders. Use CPU tests
  for all queue topologies and run GPU cases on supporting hardware. Record
  unsupported configurations for Stage 8. Update the
  [Vulkan ownership contract](../Runtime/Rendering/RHI/RHIResourceTransitions.md#vulkan-state-authority).

### Stage 5: Centralize graphics, compute and transfer validation

- [x] Track pass scope, compatible PSO reuse, shader requirements, static
  slots, push constants, vertex and index streams and effective resource
  bindings. Define invalidation on rebind, pass inheritance and frame reset.
- [x] Validate updates at bind time and complete effective bindings at draw
  or dispatch. Record actual read and write ranges including dynamic offsets,
  views and indirect argument buffers. Preserve partial updates and array slots.
- [x] Centralize copy regions, footprints, attachment accesses and uniform
  bounds. Share existing range helpers. Keep backend-specific encoding,
  native descriptor allocation and physical safety checks local.
- [x] **Exit** Exercise valid PSO reuse, incompatible layouts, missing slots,
  undersized uniforms, stale bindings after PSO change, dynamic offsets,
  indexed and indirect bounds, attachment conflicts and invalid copy regions.
  A backend without native descriptor validation catches the same logical
  errors. A valid draw or dispatch produces the same output on both paths.

### Stage 6: Replay cross-queue dependencies

- [x] Add per-device logical queues with ordered lists, cursors and observed
  synchronization values. Record waits and signals from GPU submission
  boundaries. Match handoffs by buffer generation or texture subresource
  range. Retain waits between distinct queues even when Stage 4.5 skips
  a queue-family transfer.
- [x] Advance ready queues until progress stops. Resume a blocked list at its
  wait when a producer arrives. Distinguish shared physical queues from
  independent queues and respect capabilities. Preserve native submission
  ordering, synchronization and device failure handling.
- [x] Diagnose missing producers, cycles and incomplete transfers at the
  drain boundary selected in Stage 0. Release blocked references on device
  failure or teardown without pretending the GPU completed.
- [x] **Exit** Cover graphics to compute to graphics, consumer submitted
  first, repeated waits, wrong producer, missing acquire, cycles and
  cancellation. A temporarily blocked consumer resumes exactly once.
  A permanently blocked drain reports the queue and dependency without
  hanging. Run the independent queue case on capable Vulkan hardware.

### Stage 7: Close resource lifetime and aliasing gaps

- [x] **Prerequisite** Use the transition contracts through Stage 9.
  Keep the Stage 3 macOS gate in the transition plan and the final
  Metal qualification in Stage 8.
- [x] Route native-only initial contents, staging uploads, mapped writes,
  backing replacement and swapchain changes through the resource hooks
  identified in Stage 0. Distinguish initialization before exposure from
  ordered updates after publication.
- [x] Validate alias handoff and transient acquire, discard and reuse for
  supported resource paths. Tie outstanding operations to the correct
  generation across renames. Release validation references independently
  from native GPU completion retention.
- [x] **Exit** Reject stale access after discard, missing alias handoff and
  reads from the wrong generation. Accept legal reuse, independent buffers
  and disjoint texture subresources.
  Verify delayed replay across rename, cancelled uploads, viewport recreation
  and device restart. No stale state survives resource or device reuse.

### Stage 8: Remove legacy paths and qualify the final architecture

- [ ] Remove inner-context tracker storage, diagnostic backchannels,
  `bDeferValidation`, validation vectors on base batches and children,
  redundant wrapper helpers and common backend replay code. Audit remaining
  validation references in CommandList, Vulkan and Metal against Stage 0.
  Justify each required native event. Remove temporary migration hooks.
- [ ] Validate affected RHI, RDG, renderer, platform and project consumers.
  Run an `all` build where the final shared device and context ABI change
  prevents bounded coverage. Select native tests independently by risk.
- [ ] Run Win64 Vulkan and macOS Metal integration with validation enabled
  and runtime-disabled in separate processes using identical valid workloads.
  Include headless copy, transition, draw, compute and lifetime coverage plus
  viewport presentation and restart where supported. Exercise parallel and
  queue paths on supporting devices and record capability-based exclusions.
- [ ] Build and smoke a configuration with validation compiled out across
  all participating modules to catch layout and linkage drift. Confirm no
  decorator, validation queue or operation storage is allocated when off.
  Compare CPU recording and submission time, operation memory and retained
  resources against Stage 0 using the [rendering baseline](../Development/Build/RenderingPerformanceBaseline.md).
- [ ] Update [execution](../Runtime/Rendering/RHI/RHICommandExecution.md),
  [transitions](../Runtime/Rendering/RHI/RHIResourceTransitions.md),
  [bindings](../Runtime/Rendering/RHI/GraphicsStateAndBindings.md),
  [transfers](../Runtime/Rendering/RHI/RHIResourceViewsAndTransfers.md) and
  [diagnostics](../Runtime/Rendering/RHI/RHIDiagnosticsAndConformance.md)
  where implemented contracts changed. Review the
  [public API boundary](../Runtime/Rendering/RHI/RHIPublicAPIStability.md).
- [ ] **Exit** Every Stage 0 path has one owner and passing evidence for
  the final relevant inputs. Valid outputs match, invalid operations fail
  at the intended boundary, and measured costs meet the recorded budgets.
  Keep missing platform, hardware or timing evidence open. Record accepted
  deviations from UE and their rationale before closing the plan.

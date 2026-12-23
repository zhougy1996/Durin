# RHI Transition Architecture Plan

Summary: Unify cross-pipeline execution dependencies and resource handoffs in FRHITransition while preserving native GPU completion and retirement.

Last reviewed: 2026-12-23

Status: Active
Completed:

## Current Status

Stage 0 completed by source and contract inspection at `a612d4bbf` on
2026-12-23. Stage 1.3 (1C) is next. Execute this plan after Stage 6 and before
Stage 7 of [RHI Validation Architecture](RHIValidationArchitecture.md).
That plan retains resource reuse, transient lifetime and aliasing validation.
Stage 1.1 (1A) completed on 2026-12-23. The [creation contract](../Runtime/Rendering/RHI/RHIResourceTransitions.md#split-transition-contract)
now requires explicit effective pipelines and checks both participants even
with validation off. A same-pipeline resource split works without events.
Cross-pipeline or empty descriptors remain unsupported pending Stage 2
execution dependencies and Stage 3 resource handoffs. Ordinary empty transitions remain no-ops.

Stage 1.1 evidence at `756f8f66c` plus this change on Win64-Debug-DurinEditor
with GeForce GTX 1060 6GB and Vulkan 1.4.312. The shared API build of `all`
passed. With `DURIN_RHI_VALIDATION` on and off, 911 tests passed per mode
across the 11 Stage 6 targets plus GPUSceneVulkanTests and RendererSceneContractTests.
Vulkan integration used the default no-event path and queue qualification
enabled native splits. Local logs are `Build/Stage1ATransition{on,off}.cases.log`
and `Build/Stage1AScene{on,off}.cases.log`. Metal fallback remains unverified
and requires macOS.

Stage 1.2 (1B) revised and completed on 2026-12-23. UE 5.8 `RHITransition.h:502,518`
claims each participant atomically at execution (`RHICommandListCommandExecutes.inl:382,394`).
The initial implementation at `137306e61` required both finite roots in
one dispatch. The revision removes that restriction. UE Vulkan uses the current allocation when building barriers
(`VulkanBarriers.cpp:926,1455`) and skips same-queue Begin without events.

Durin now consumes both sides at execution. Begin publishes its state after
the backend call. End checks the executing owner before calling the backend.
A scalar count on the serial executor detects missing End at frame end or
teardown, independently of object retention. Dispatch has no pairing work.
[Discard validation](../Runtime/Rendering/RHI/RHIResourceTransitions.md#split-transition-contract)
captures the outgoing backing before either write path changes it. Native
split objects no longer retain mapped ranges. GPU use and queue ownership
transfer lifetimes are unchanged.

Stage 1.2 evidence at `ccf7830f2` on the Stage 1.1 preset,
hardware, Vulkan policies and 13 targets. The `all` build passed. Both
validation modes passed 915 tests each in `Build/Stage1BReplay{on,off}.cases.log`.
Tests cover a consumer waiting for producer replay, mixed lists across
dispatches, wrong executor, frame and teardown checks, dropped commands
and validation of discard during a split. The earlier MaterialRenderingVulkanTests
startup crash did not recur. Metal still requires macOS.

Stage 1.2.1 completed on 2026-12-23. UE 5.8 `RHICommandList.cpp:162,1535`
checks for unsubmitted commands in checked builds and schedules translation
after publication. Durin [requires submission](../Runtime/Rendering/RHI/RHICommandExecution.md#command-list-roles)
of finished nonempty ordinary lists in all configurations. The rule applies
to values and asynchronous owners. It preserves pre-publication abandonment,
failed child groups and exception cleanup. RDG already queues finished roots.
RDG and GPUScene recording tests now submit finished passes. No Sandbox caller needed
migration. Transition commands retain references without recording claims
or a cancellation callback.

Stage 1.2.1 evidence at `ccf7830f2` plus this change on the Stage 1.1 preset,
hardware, Vulkan policies and 13 targets. The `all` build passed. Both modes
passed 916 tests each in `Build/Stage1BSubmit{on,off}.cases.log`. Metal still
requires macOS. An earlier validation-on run of
`FinitePrimaryRoundTripsOwnershipAcrossQueueFamilies` observed `Submitted`
instead of `Complete` after readback (`VulkanMemoryPolicyTests.cpp:168`).
Neither final run reproduced it. The observation scope remains to be verified.

Remaining constraints before expanding participation:

- No backend rollback exists after a split starts. An unfinished
  recorder can be replaced. An executed Begin must close before frame end
  or executor teardown. Interrupted replay with an open pair is terminal.
- Parallel translation lacks ordered backing publication between the two
  contexts. Keep serial translation until reversed translation and rename
  tests prove the replacement. Cross-pipeline descriptors remain rejected.
- Stage 1.3 must settle late consumers before Stage 5 can retire `Observed`.

## Goal

Express an execution edge once. A transition identifies source and destination
pipelines and may also carry resource changes. The validation layer records the
logical edge. The backend implements its execution, visibility and ownership
requirements. A GPU sync point continues to describe native submission,
completion and retirement. Keep the existing RDG dependency graph and the
Vulkan payload scheduler.

When a required guarantee is missing, record the affected call path, the
missing contract and the test that would prove it. Keep the affected gate open.
Do not invent dummy resources, CPU waits, unconditional flushes, permissive
fallbacks or a second public synchronization API to make a case pass.

## Stage 0 audit

### UE reference

UE 5.8.0 CL 53629095 under `E:/Programs/Epic Games/UE_5.8/Engine/Source/Runtime`.
Use the symbols to relocate the reference. Preserve Durin's owning descriptors,
exact subresource ranges and GPU retirement model.

| Reference | Observed behavior and adoption boundary |
| --- | --- |
| `RHI/Public/RHITransition.h:355,446` and `RHI/Private/RHICommandList.cpp:2132` | Creation takes source and destination masks, flags, transitions and aliases. The object tracks participation. The explicit pipeline overload invokes Begin and End per participating pipeline, then publishes tracked access once. Unsupported async work resolves to graphics. |
| `RenderCore/Private/RenderGraphBuilder.cpp:1607,1661,2101` and `RenderGraphPass.cpp:267,363` | Fork and join can require a fence with zero resource changes. The initial compute-to-graphics fence passes an empty list. A separate prologue fence is a special case. Avoid emitting two edges by default. |
| `RHI/Private/RHIValidation.cpp:850,998,2464,2964,3025` and `RHI/Public/RHIValidationContext.h:94,104` | Each distinct source/destination pair gets a validation fence independent of resource count. Begin operations precede signals. Waits precede End operations. A wait consumes its fence. Queue-local sequence numbers and resource history support checks for omitted synchronization. |
| `VulkanRHI/Private/VulkanBarriers.cpp:643,1597,1632,1653` | Cross-queue semaphore handling is separate from same-queue events. Release precedes signal and wait precedes acquire. Required ownership transfers can force synchronization even with `NoFence`. Retain Durin's timeline payloads where they can express these boundaries. |

### Workspace inventory

Searched `Engine/Source`, `Engine/Tests`, `Sandbox/Source` and `Sandbox/Tests`
from `Durin.dworkspace`. The direct search for transition and queue-transfer
objects, descriptors, factories, Begin/End, release/acquire and GPU submission
entry points matched 24 Engine source files and 11 Engine test files. Two
LevelEditor hits concern level changes. No direct Sandbox hit. Also traced
`Waits`, `AddCompletionWait`, `GetGPUCompletion`, `GetSubmissionSyncPoints`,
`ERDGSubmissionDependencyCause`, `FHandoff` and `FQueueReplay`. Repeat the
search on the implementation revision, including header consumers.

Paths below are relative to `Engine/Source/Runtime` unless noted.

| Owner and evidence | Current contract or missing capability | Required resolution |
| --- | --- | --- |
| RHI `Public/Experimental/RHITransition.h:10`, `Private/DynamicRHI.cpp:95`, VulkanRHI `Private/VulkanDynamicRHI.cpp:191` | Only `Infos` is described. The base and Vulkan factories reject empty lists. `RHICommandList.cpp:3150` treats an empty ordinary transition as a no-op. | Give explicit pipeline edges their own creation semantics. Preserve existing empty calls, whole-resource manual publication and exact internal barriers. |
| RHI `Private/RHICommandList.cpp:1093,2697,2883,2947,3207` and `RHITransition.cpp:21` | `ActiveTransitions` pairs one list and prevents sealing an open split. Begin resolves mutable backing state. A submission pins the physical queue. Switching inside the scope cannot implement a cross-queue pair. | Record each side in its own legal scope. Define single-use participation, cancellation, ownership and ordered publication of the resolved generation across lists. Keep serial translation restrictions until independently proven safe. |
| RenderCore `Private/RDG/RDGCompile.cpp:755,863` and `RDGExecution.cpp:278,328,600,643,784,815` | RDG alone populates public submission waits in production. It also emits ownership pairs, initial releases and optional same-queue splits. A predecessor and an acquire can both express the same dependency. The terminal signal protects pooled allocations. | Lower the graph by actual producer and consumer boundaries. Preserve the final join, allocator opt-in, dispatch prefixes and completion even without resource barriers. |
| VulkanRHI `Private/VulkanDevice.cpp:335`, `VulkanContext.cpp:963`, `VulkanTransition.cpp:83` | Split events require synchronization2, events and opt-in. End requires the original queue. With splits off, Begin returns and End records barriers. | Select cross-queue synchronization independently of split support. A full barrier on one queue cannot satisfy an independent queue wait. |
| VulkanRHI `Private/VulkanQueueTransfer.cpp:140,175,252`, `VulkanContext.cpp:397` | Transfer creation requires resources and distinct queues. Release captures exact backing and payload. Acquire adds a completion wait. | Move native transfer behavior behind the transition. Preserve whole-buffer ownership, uniform page exclusions, nonzero offsets, rename safety, exact texture ranges and transactional preflight. An execution-only edge has no ownership mutation. |
| VulkanRHI `Private/VulkanSubmission.cpp:111,192`, RHI `Private/RHICompletion.cpp:99` | Payload dependencies can be pending without assigned values. Coalesced signals can share a value. Pressure submission selects a dependency closure. | Prove payload boundaries for empty producers and consumers, including detached work. Preserve native ordering, cancellation, failure quarantine and targeted submission. Never infer a logical edge from a numeric value. |
| MetalRHI `Private/MacOS/MetalDynamicRHI.cpp:94`, `MetalCommandContext.cpp:85` and RHI `Public/RHIContext.h:105` | Both roles use graphics queue zero. Default Begin does nothing and End applies the resource list. There is no independent Metal queue path here. | Normalize supported roles before recording. Verify same-queue execution ordering and full barriers. Reject unsupported independent execution explicitly. |
| RHI `Private/RHIValidationContext.cpp:490,542`, `RHITransition.cpp:276,390`, `Public/Backend/RHIValidationTracker.h` | Empty resource batches record no transition operation. Submission waits use `Observed` or native success. Ownership pairs use `FHandoff`. There is no per-resource proof for `NoFence`. | Generate validation edges even for empty transitions. Separate replay progress from native completion. Preserve wrong-producer, cycle, missing acquire and terminal failure diagnostics. |
| Renderer `Private/Resources/EnvironmentLightingResources.cpp:291,490`, `Renderers/SceneRenderer.cpp` and `RendererRDGAllocator.h` | Empty graphics submissions obtain completion tokens. Renderer selects async policy and the allocator opts in. | Preserve completion-only submissions, graph extraction and retirement. An empty submission returning a token serves a different purpose from an execution-only edge. |

### Lowering decisions

| RDG input | Required result |
| --- | --- |
| `QueueOrder` or logical roles mapped to one queue | Preserve FIFO and required execution and memory barriers. No cross-queue semaphore or family transfer. |
| `CrossPipeline` or `QueueJoin` without handoff | Begin on the producer after its last covered command. End on the consumer before its first dependent command. Keep the edge even when both resource lists are empty. The graphics epilogue covers the compute tail before publishing completion. |
| `ResourceHandoff` and initial graphics release | Attach resource entries to the edge at the actual release and acquire sites. Distinct queues in one family still synchronize. Across families also transfer exclusive ownership where required. |
| Multiple reasons or producers | Combine only identical ordering boundaries with compatible ranges. Keep other producer dependencies even if only one queue owns the resource. Do not move barriers across passes or serialize unrelated branches. |

A pure execution regression uses three empty passes. Graphics A precedes
compute B, which precedes graphics C. Record two edges, zero resource
transitions and no ownership changes. An unrelated graphics pass remains
independent until the declared join. Test a terminal join with no C as well.
Repeat on a shared queue and on distinct queues with split events disabled.
Verify the backend wait and its producer on independent queues. CPU call order alone cannot establish GPU ordering.

### Migration and evidence

- RHI fixtures in `Engine/Tests/Native/RHITests/Private` cover same-list
  splits, canceled pairs, scope routing and repeated waits in
  `RHICommandListTests.cpp` and `RHICommandListTestSupport.h`. Preserve
  `RHIPipelineCacheTests.cpp` submission scopes and `RHICompletionTests.cpp`
  coalescing and cancellation. Keep `EmptyCopiesAndTransitionsDoNotRecordCommands`.
- RenderCore `RDGTests.cpp` has direct split and transfer mocks.
  `FirstLiveCrossPipelineConsumerWaitsForLatestProducer` and
  `SubmissionBatchingPreservesCrossQueueForkAndLateJoin` exercise empty
  passes at compile time. Add execution and native evidence. Check
  `RDGTestAccess.h`, Engine `GPUSceneTests.cpp`, `EditorGridVulkanTests.cpp`
  and `RendererResourceReloadVulkanTests.cpp` for fallback, completion and reuse.
- Vulkan `VulkanMemoryPolicyTests.cpp` exercises both families, both barrier
  paths and coalescing. `VulkanQueueQualificationTests.cpp` uses split objects.
  `VulkanTestSupport.cpp` directly constructs transfers and tests native
  payload dependencies, cycles and pressure. Preserve that native coverage.
  `VulkanResourceTransitionTests.cpp` and `VulkanTextureSamplingTests.cpp`
  inspect logical signals. Metal `MetalRHIHeadlessTests.cpp` explicitly
  waits on the same queue. `MetalRHIResourceTests.mm` uses completion scopes.

The existing baseline from the [validation Stage 6 follow-up](RHIValidationArchitecture.md#current-status)
covers the source at `a612d4bbf`. Local `Build/Stage6Queueon.cases.log` and
`Build/Stage6Queueoff.cases.log` each report 741 passes across 11 targets on
Win64-Debug-DurinEditor with Vulkan. No new native runs in this audit.
Those results do not qualify the proposed behavior or Metal.

## Implementation Stages

### Stage 0: Audit transition and synchronization contracts

- [x] Trace UE execution-only edges, validation fences and Vulkan lowering.
- [x] Inventory workspace producers, consumers, backend paths and test seams.
- [x] Identify missing capabilities, stability obligations and ordering risks.
- [x] **Exit** Map each dependency cause to its intended owner, identify the
  pure execution test gap and sequence replacement before removal.

### Stage 1.1: 1A - Define transition pipelines and creation rules

- [x] Require explicit source and destination pipelines on transition objects.
  Validate pipeline participation at Begin and End independently of optional
  validation. Preserve the existing same-list and ordinary transition rules.
- [x] Resolve the effective RDG pipelines before creation. Separate topology
  and creation eligibility from optional native split events. Reject unsupported
  pairs until their native and validation dependencies can execute.
- [x] **Exit** Cover graphics, independent compute, graphics fallback, invalid
  masks, wrong participants and empty descriptors with validation on and off.
  Verify Vulkan full barriers without events and native splits with events.

### Stage 1.2: 1B - Own cross-list pairing and cancellation

- [x] Verify single-use Begin and End in serial
  execution order on the same executor, across dispatch and list boundaries.
  Diagnose missing End at frame or executor close. Remove list-side records
  and dispatch scanning. Preserve render-pass and queue restrictions.
- [x] Handle interrupted replay with an open Begin. A late writer can depend
  on producer replay. Never synthesize End or wait for all writers.
- [x] Remove Vulkan split write-range snapshots. Capture the old backing
  for ordered discard validation and preserve GPU use and ownership leases.
- [x] **Exit** Test duplicate and missing sides, opposite recording order,
  cancellation, cross-dispatch progress and rename with validation on and off.
  Illegal rename diagnostics belong to optional validation.

### Stage 1.2.1: Require submission of finished command lists

- [x] Tighten the stable recording contract. A finished nonempty ordinary
  list must be submitted. Preserve pre-publication abandonment, render-pass
  group rejection, exception unwinding and interrupted replay cleanup.
- [x] Remove transition recording claims and cancellation. Consume each side
  once during ordered execution, retaining executor ownership and close checks.
- [x] **Exit** Migrate all workspace callers and tests. Verify unsubmitted
  values and owners, cancellation and GPU reservations, duplicate execution,
  cross-dispatch ordering and late writers with validation on and off.
  Build `all` for the shared API change.

### Stage 1.3: 1C - Decide the late consumer and submission wait contract

- [ ] Classify public waits whose producer has closed before the consumer is
  known. Distinguish those from preplanned RDG edges and private payload waits.
- [ ] Decide which public uses must remain supported and how each is validated.
  Record migration and retirement conditions for stable callers before changing
  the API. Keep completion-only submissions and repeated observation intact.
- [ ] **Exit** Trace an already closed producer, multiple consumers, shared
  native values, cancellation and device loss to explicit owners and tests.
  Record any missing capability. Do not waive execution dependency validation.

### Stage 2: Support execution-only transitions

- [ ] Accept explicit empty cross-pipeline edges. Carry both validation and
  native synchronization through Begin and End, including empty payloads.
  Establish the queue and payload boundary for direct RHI callers.
- [ ] **Exit** Run the empty-pass scenario above through direct RHI commands.
  Verify blocked replay resumes once, native waits survive without resources,
  and ordinary empty calls and completion-only submissions keep their behavior.

### Stage 3: Unify native resource handoffs

- [ ] Route transitions with resources through the existing native ownership
  checks. Resolve the generation once. Order release before signal and wait
  before acquire. Keep same-queue event and full-barrier paths independent.
- [ ] **Exit** Exercise shared queue, same-family and dedicated-family Vulkan,
  synchronization2 and legacy barriers, delayed acquire across rename, missing
  acquire and rejected range batches without partial state changes.

### Stage 4: Migrate RDG execution edges

- [ ] Apply the lowering table at execution. Retain compilation dependencies,
  culling, first-use transfers, fan-in, fan-out and terminal retirement.
  Remove duplicate submission waits for each migrated edge in the same change.
- [ ] **Exit** Compare compiled and executed edges for empty and resource
  passes, inline and threaded recording, allocator fallback and split policy.
  Prove the final signal covers both tails and no unrelated work is waited on.

### Stage 5: Establish transition-owned validation fences

- [ ] Complete validation coverage for every supported pipeline pair and
  resource handoff. Consume one logical fence per edge. Keep GPU completion,
  repeated sync point observation and validation reference release independent.
- [ ] **Exit** Verify producer-first and consumer-first replay, fan-out,
  duplicate consumption, wrong producer, cycles, cancellation, teardown and
  device loss. Retire duplicated handoff state only where coverage migrated.
  Keep validation for remaining public waits until Stage 6.

### Stage 6: Retire redundant synchronization interfaces

- [ ] Recheck all consumers and the stable API boundary. Migrate remaining
  public execution waits and ownership calls to the qualified replacement.
  Preserve backend-private payload dependencies and completion-only clients.
  Apply the Stage 1.3 decision for late consumers. Preserve validation for
  every retained wait.
- [ ] Remove `Observed` and native-success shortcuts only when no accepted
  execution edge depends on them. Remove redundant public transfer paths
  and update the owning runtime contracts and test doubles together.
- [ ] **Exit** Demonstrate equivalent coverage for every retired path,
  including direct RHI use, graph completion and failed or canceled work.
  Verify source searches and the shared API build on the final revision.

### Stage 7: Qualify synchronization coverage and fence elision

- [ ] Compare UE's per-queue observed values and per-resource transition
  history with the implemented paths. Enable `NoFence` only with a proof
  that an existing edge covers the access and required ownership transfer.
  Otherwise leave it unavailable and record the reason.
- [ ] **Exit** Verify required fences cannot be elided, including multi-queue
  joins. Record final platform evidence and exclusions. Hand resource
  lifetime and aliasing work back to validation Stage 7.

## Acceptance and change control

Follow the [build](../Agents/BuildAndRun.md) and [test](../Agents/Testing.md)
workflows. Start with RHICommandListTests, RHIResourceTransitionValidationTests,
RHIThreadTests and RenderContractTests as applicable.
For native synchronization changes include VulkanRHIIntegrationTests and
VulkanQueueQualificationTests on capable hardware. Run Metal fallback on
macOS. Record revision, hardware, policy, validation mode, selection, result
and missing evidence for each gate. Keep unavailable required gates open.

The [public API rules](../Runtime/Rendering/RHI/RHIPublicAPIStability.md#change-and-promotion-rules)
classify split transitions as experimental and queue transfer and completion
as stable. Migrate all affected projects atomically and build `all` for shared
Engine API migrations. Qualify the stable replacement before retiring the old
contract. If deprecating, name the replacement and removal milestone in a
compiler-visible annotation. Keep the experimental aliasing scope separate.

Update [split transitions](../Runtime/Rendering/RHI/RHIResourceTransitions.md#split-transition-contract),
[recorded submissions](../Runtime/Rendering/RHI/RHICommandExecution.md#recorded-gpu-submissions),
[Vulkan completion](../Runtime/Rendering/RHI/VulkanMemoryAndGPUCompletion.md#completion-domains)
and [graph execution](../Runtime/Rendering/Pipeline/RenderGraphExecution.md#transition-and-execution-contract)
as each implementation changes behavior.

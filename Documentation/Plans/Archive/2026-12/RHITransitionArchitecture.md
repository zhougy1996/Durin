# RHI Transition Architecture Plan

Summary: Unify cross-pipeline execution dependencies and resource handoffs in FRHITransition while preserving native GPU completion and retirement.

Last reviewed: 2026-12-26

Status: Archived
Completed: 2026-12-26

## Current Status

The final Stage 3 platform gate passed on 2026-12-26 at `29b588c4b` with
the accompanying test changes. MacOS-arm64-Debug-DurinEditor built MetalRHI
as a dependency of MetalRHIHeadlessTests. All 47 cases passed outside the
sandbox on Apple M4, macOS 27.0.1 with `DURIN_RHI_VALIDATION=on` and `off`
(`Build/MetalHeadless-on.xml` and `Build/MetalHeadless-off.xml`).
DeviceAndSingleQueueInitializeInBothExecutionModes verified queue-zero
fallback across two submissions in inline and threaded mode. CPU-only replay
left both signals pending. After GPU submission, waiting on the second
completed the first and both remained complete on repeated zero-time waits.
Both were eligible for retirement. This closes the Mac gaps in the earlier
Windows records below.

Stage 0 completed by source and contract inspection at `a612d4bbf` on
2026-12-23. Execute this plan after Stage 6 and before
Stage 7 of [RHI Validation Architecture](../../RHIValidationArchitecture.md).
That plan retains resource reuse, transient lifetime and aliasing validation.
Stage 1.1 (1A) completed on 2026-12-23. The [creation contract](../../../Runtime/Rendering/RHI/RHIResourceTransitions.md#split-transition-contract)
now requires explicit effective pipelines and checks both participants even
with validation off. A same-pipeline resource split works without events.
That stage deferred empty descriptors to Stage 3 and cross-pipeline
resource handoffs to Stage 4. Ordinary empty transitions remain no-ops.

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
[Discard validation](../../../Runtime/Rendering/RHI/RHIResourceTransitions.md#split-transition-contract)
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
after publication. Durin [requires submission](../../../Runtime/Rendering/RHI/RHICommandExecution.md#command-list-roles)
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
Neither final run reproduced it. Stage 3 resolved the observation scope below.

Stage 1.3 completed by source and contract review at `40b58e2a0` on
2026-12-23 against UE 5.8.2 CL 56702186. The [selected contract](#synchronization-contract)
retires public submission waits after migration. No runtime behavior changed
and no native tests were run for this decision.
Validation moves ahead of native activation so every new edge can be
checked from its first public use. Stages 3, 4 and 5 now cover execution,
resource handoffs and RDG respectively. Earlier evidence covers only the
features enabled at the time.

Stage 1.4 completed on 2026-12-23.
[Pipeline participation](../../../Runtime/Rendering/RHI/RHIResourceTransitions.md#split-transition-contract)
remains serial. UE 5.8.2 `RHITransition.h:474,502,518` clears
individual participant bits and cleans up after the final participant.
Durin claims both pending masks atomically during a backend call so another
executor cannot consume a participant before first-Begin publication.
The last End closes executor accounting. Existing command and backend
references still determine destruction. First Begin resolves tracked
access once. Native cross-queue backing leases remain Stage 4 work.

At `ad728b5fc` plus these changes, Win64-Debug-DurinEditor passed
RHICommandListTests, RHIResourceTransitionValidationTests, RHIThreadTests
and RenderContractTests with `DURIN_RHI_VALIDATION` on and off
(`Build/Stage14on.log`, `Build/Stage14off.log`). Five focused split and
participation cases also passed in isolation. An initial multi-source
fixture hit the single-pair validation overlap check. The revised tests
inspect resolution in a mock device and exercise partial execution with
empty internal edges. Public creation remains gated in both modes.
An initial RenderContractTests run asserted in `FPipe::~FPipe`. Neither
final run reproduced it. The cause is unknown.

The same inputs passed the `all` build and both VulkanRHIIntegrationTests
and VulkanQueueQualificationTests in both validation modes on GeForce
RTX 3090, Vulkan 1.4.351. Integration used the default split policy.
Qualification enabled native events. See `Build/Stage14all.log` and
`Build/Stage14gpu{on,off}.log`. Metal fallback still requires macOS.

Stage 2 completed on 2026-12-23.
Stage 2 adds [transition-owned validation fences](../../../Runtime/Rendering/RHI/RHICommandExecution.md#queue-dependency-validation)
to the existing queue replay loop. UE 5.8.2 `RHIValidationCommon.h:564,913`
and `RHIValidation.cpp:839,2964` keep fence identity separate from the
queue sequence. Durin binds the effective physical endpoints at creation.
With two pipelines, unequal masks need at most one cross-queue pair.
Idle drain diagnoses unconsumed signals. Legacy submission waits and
ownership checks remain active. Public creation rules are unchanged.

Stage 2 evidence at `aa670be94` plus these changes on
Win64-Debug-DurinEditor, GeForce RTX 3090, Vulkan 1.4.351.
RHICommandListTests, RHIResourceTransitionValidationTests, RHIThreadTests,
RenderContractTests, VulkanRHIIntegrationTests (default split policy) and
VulkanQueueQualificationTests (native events) passed with
`DURIN_RHI_VALIDATION` on and off in `Build/Stage2Fence{on,off}.log`.
Only RHICommandListTests changed afterward. Both modes passed again
in `Build/Stage2RHI{on,off}.log` with the late-consumer wrapper case.
The final `all` build passed in `Build/Stage2FenceAll.log`.
Validation-on fixtures exercise detached signal-only and wait-only
batches, reverse arrival, nonzero queue IDs, coalesced native values,
late waits, duplicate and foreign consumption, cycles, cancellation and
failure behind a blocked edge. Validation-off runs cover existing behavior.
These fixtures qualify logical replay only. Native execution-only edges,
cross-queue resource leases and Metal fallback still need platform evidence.

Stage 3 implementation and Windows gates passed on 2026-12-23 against
base `3e5474b56`. UE 5.8.2 CL 56702186 uses ordered
payload phases in VulkanRHI `VulkanContext.h:63-89`, distinct pipeline
pairs in `VulkanBarriers.cpp:1597` and semaphore-only submits in
`VulkanQueue.cpp:345`. Durin seals a regressing phase into the existing
pending queue. A targeted submit follows the producer prefix without
pulling in its suffix. Validation and Vulkan select the same remote
participants but retain separate signals. Shared roles order locally.

Win64 Debug, RTX 3090, Vulkan 1.4.351. The nine targets listed under
acceptance and in the test logs (including GPUSceneVulkanTests,
EditorGridVulkanTests and ViewportTests) passed with RHI validation on
and off in `Build/Stage3{on,off}.log`. The full build passed in
`Build/Stage3all.log`. Four validation-on isolated Vulkan cases passed
without skips in `Build/Stage3iso.log`. With split events disabled,
auto compute exercised blocked graphics-to-compute-to-graphics work
inline and threaded, and disabled compute exercised local fallback.
Late consumers, fork/join and detached producer cancellation passed.
The cancellation case checks pre-submit failure, not device loss.

The synchronous readback in `VulkanTexture.cpp` waits for its graphics
copy. Each queue publishes completion independently in `VulkanQueue.cpp`.
The round-trip test checks bytes and immediate graphics completion,
then observes the compute signal separately with a bounded wait.

Stage 4 implementation and Windows gates passed on 2026-12-23 against
base `3f5e1892e`.
UE 5.8.2 CL 56702186 `VulkanBarriers.cpp:1286,1483,1514,1632,1653`
places layout changes on the single side of a fork or join and orders
release before signal and wait before acquire. `RHIValidation.cpp:2408,2544`
checks subresource state per executing pipeline. Durin retains exact
exclusive buffer transfers across families, synchronization2 and legacy
barriers. The [resource handoff contract](../../../Runtime/Rendering/RHI/RHIResourceTransitions.md#split-transition-contract)
qualifies shared reads only within one family. Resolve a shared queue to
graphics before creating a resource edge.

The first Begin freezes access and backing. The transition owns the native
barrier pair and lease. Its validation fence captures both halves, including
range diagnostics at idle. The stable queue-ID entry point now uses that
same transition. This removes the last producer of validation `FHandoff`
and `FTransfer`, so those operations retired here. Stage 5 still owns RDG
edge placement and removal of duplicate submission waits. Stage 6 retains
public API cleanup and removal of the temporary queue-ID adapter.

Win64-Debug-DurinEditor, RTX 3090, Vulkan 1.4.351. RHICommandListTests,
RHIResourceTransitionValidationTests, RHIThreadTests, RHIInitializationTests,
RenderContractTests, VulkanRHIIntegrationTests, VulkanQueueQualificationTests,
GPUSceneVulkanTests, EditorGridVulkanTests and ViewportTests passed with
RHI validation on and off in `Build/Stage4{on,off}.log`. RendererSceneContractTests
passed both modes in `Build/Stage4Scene{on,off}.log`. The shared API
`all` build passed in `Build/Stage4all.log`.

Eleven validation-on Vulkan cases passed in isolation without skips in
`Build/Stage4iso.log`. Disabled, same-family and dedicated compute policies
covered local fallback, read forks and joins, cross-family rejection,
threaded and finite command lists, delayed acquire after rename and producer
completion, nonzero buffer offsets, exact texture mips and GPU readback
with synchronization2 and legacy barriers. Direct transition round trips
use no public submission waits. RHI tests also cover missing acquires,
reversed arrival and whole-batch rejection. The macOS fallback gate
remains open. Metal advertises no independent resource handoffs.

Stage 5 implementation and Windows gates passed on 2026-12-23 against
base `2a4ce9d0f`.
UE 5.8.2 CL 56702186 `RenderGraphBuilder.cpp:1564-1665` places forks
and joins at producer epilogues and consumer prologues, including a
terminal join at the graph epilogue. `RenderGraphPass.cpp:267-369`
creates transition batches and selects the earliest dependent end per
pipeline. Durin keeps the compiler's first live consumer and latest
producer selection. The [execution plan](../../../Runtime/Rendering/Pipeline/RenderGraphExecution.md#execution-plan-and-queue-policy)
groups causes and ranges only at identical submission boundaries.
Stage 5 kept distinct edges explicit until Stage 7 established coverage
for redundant execution-only dependencies.

RDG no longer writes public submission waits or calls the queue-ID
transfer API. Predecessors still determine transient alias reachability.
Initial releases, resource handoffs and empty execution edges now use
`FRHITransition`. The graphics epilogue ends the compute tail before
publishing the completion point used for retirement. Local fallback
retains full barriers or event splits and orders pure execution edges
on graphics even when allocator policy disables a provisioned queue.
Upload batching shares an existing wait but cannot move a new one in
front of independent copies.

Win64-Debug-DurinEditor, RTX 3090, Vulkan 1.4.351. All 14 targets passed
with RHI validation on and off in `Build/Stage5{on,off}.log`. The selection
covered the eleven Stage 4 targets plus RendererResourceReloadVulkanTests,
MaterialRenderingVulkanTests and GBufferQualificationTests. The full
workspace build passed in `Build/Stage5all.log`. The macOS fallback gate
is still open.

Validation-on isolation passed all 17 cases without skips. Ten graph
cases in `Build/Stage5unit.log` checked compiled and recorded boundaries,
culling, shared queues, allocator fallback, upload grouping and event
policies. Six Vulkan cases in `Build/Stage5iso.log` covered same-family
and dedicated resource round trips and a blocked compute queue with
events off in inline and threaded modes. Unrelated graphics completed
while compute, the dependent consumer and graph completion stayed
blocked. The epilogue also waited when there was no consumer.
`Build/Stage5pool.log` verified the renderer withheld pool reuse until
the terminal join completed on both topologies.

Stage 6 implementation and Windows gates passed against base `221479e8c`.
Stage 6 moves the single-use object, descriptor
and creation and recording operations to the [stable contract](../../../Runtime/Rendering/RHI/RHIPublicAPIStability.md#stable-synchronization-boundary).
UE 5.8.2 CL 56702186 exposes the description and factory in
`RHI/Public/RHITransition.h:355,436`. Command execution consumes each
pipeline after its backend call in `RHICommandListCommandExecutes.inl:382,394`.
`RHIValidationContext.h:94,104` orders signals after Begin and waits
before End. Vulkan keeps semaphore placement inside
`VulkanBarriers.cpp:1632,1653`. Durin keeps shared command ownership,
a single-transition recording API and private timeline dependencies.

The Engine and Sandbox source and test audit found no remaining public
submission wait, queue-transfer adapter, experimental transition include
or legacy validation wait or signal. The parent/serial-child dependency
now starts before parent closure. Direct Vulkan tests use transitions
for handoffs, blocked graphics primaries and pressure submission.
Discarded commands release both participant references and their resources.
Coalesced native observations cannot advance validation. A blocked
submission retains only failure evidence for drain and abandonment.

2026-12-23, Win64-Debug-DurinEditor, RTX 3090, Vulkan 1.4.351.
With validation enabled, 13 of the Stage 5 targets passed in
`Build/Stage6on.log`. The new discarded-handoff fixture selected compute
without installing a dual-queue device. After configuring that fixture
and using the public factory, RHICommandListTests passed in
`Build/Stage6retry.log`. The fixes affected only that Windows test
target. All 14 targets passed with validation disabled in
`Build/Stage6off.log`. The shared workspace build passed in
`Build/Stage6all.log`.

All 20 isolated Vulkan cases passed without skips with validation enabled
in `Build/Stage6iso.log` and `Build/Stage6dedicated.log`. They covered
same-family and dedicated queues, graphics fallback, inline and threaded
scopes, both barrier paths, exact ownership readback, deferred acquire,
producer cancellation, pressure submission, coalesced completion and the
terminal RDG join. Metal queue-zero FIFO and repeated completion observations
still require macOS. The Windows run cannot close that gate.

Stage 7 implementation against base `3fbb4bbd0` follows UE 5.8.2
CL 56702186. `RHIValidation.cpp:2459-2464,2603,2967-2979` compares
the last transition sequence of a dropped participant against the
maximum awaited signal. `RenderGraphPass.h:118-129,153` and
`RenderGraphBuilder.cpp:1607,1661` select explicit fork and join fences.
`VulkanBarriers.cpp:656` forces fencing for queue family transfers.
Stage 7 recorded the next required signal for every transition and actual
access on the captured generation. Stage 9 replaces that approach with
explicit resource participants and [transition history](../../../Runtime/Rendering/RHI/RHICommandExecution.md#queue-dependency-validation).

[Graph compilation](../../../Runtime/Rendering/Pipeline/RenderGraphExecution.md#transition-and-execution-contract)
selects proof-based omission only for empty RDG edges on
independent queues. A retained edge in the same direction must start at
the same or a later source tail and end at the same or an earlier
destination prologue. Keep all resource edges and local fallback barriers.
The graph knows both ordered streams before recording. A public
`NoFence` request would lack that proof when validation is disabled.
Resource release barriers can follow an earlier signal, even in one
queue family, so an observed value alone cannot cover a new release.

2026-12-24, Win64-Debug-DurinEditor, RTX 3090, Vulkan 1.4.351.
All 14 Stage 6 targets passed with validation enabled and disabled
(`Build/Transition7on.log`, `Build/Transition7off.log`). The full workspace
build passed in `Build/Transition7all.log`. With validation enabled,
30 isolated cases passed without skips. The seven RHI and six RDG cases
in `Build/Transition7hist.log` and `Build/Transition7graph.log` checked
late reads after a wait, reversed arrivals, generation exchange, distinct
subresources, covered joins and uncovered compute tails. The recorded
independent-queue example emitted two edges for three logical dependencies.
Queue collapse preserved all three. The 16 Vulkan cases and one renderer
pool case in `Build/Transition7gpu.log` and `Build/Transition7pool.log`
covered disabled, auto, same-family and dedicated queues, inline and
threaded replay, legacy and synchronization2 readback, late acquire,
cancellation and retirement after the terminal join.

The remaining platform gate is the Stage 3 macOS run of MetalRHI and
MetalRHIHeadlessTests, including queue-zero ordering and repeated signal
observation in both execution modes. This Windows host cannot build Metal.
Keep this plan active until that gate passes. The [validation plan](../../RHIValidationArchitecture.md#stage-7-close-resource-lifetime-and-aliasing-gaps)
owns subsequent lifetime and alias work. Reuse the captured generation and
queue history for ordered uses. A covered fence proves neither alias
ownership nor GPU retirement.

Stage 8 follows the synchronization proof before validation lifetime
work. UE 5.8.2 `RHIValidationCommon.h:174-206,258-266,338-350` separates
pipeline access, resource identity and queue history.
`RHIValidation.cpp:2579-2603,2684-2738` replicates exclusive destinations
and expands whole state only for partial ranges. Durin keeps exact
split tokens as the previous and target access while a transition is open.
Stage 8 used a replay epoch per generation and recorded actual uses
to detect reads following a signal. Stage 9 removes both mechanisms.
Whole assignments still retain the maximum transition value per pipeline
and reuse the expanded allocation.

Stage 8 passed on 2026-12-24 from base `42897e50a` with local changes on
Win64-Debug-DurinEditor (RTX 3090, Vulkan 1.4.351). All 14 Stage 7 targets
passed with validation enabled and disabled in `Build/Transition8on.log`
and `Build/Transition8off.log`. The workspace build passed in
`Build/Transition8all.log`. With validation enabled, 39 isolated cases
passed without skips. The 12 history, four texture state and six RDG cases
in `Build/Transition8hist.log`, `Build/Transition8state.log` and
`Build/Transition8graph.log` covered generation changes, replay reset,
fork retry, late reads across rejoin and terminal waits. The 16 Vulkan
cases and one renderer pool case in `Build/Transition8gpu.log` and
`Build/Transition8pool.log` covered disabled, auto, same-family and
dedicated queues, inline and threaded replay, legacy and synchronization2
readback and pool reuse. The Stage 3 Metal gate remains open.

Stage 9 supersedes the actual-use history and reset model in Stages 7
and 8. UE 5.8.2 `RHIValidation.cpp:3113-3134,2967-2979` keeps stable
queues and monotonic signals. `RHIValidation.cpp:2459-2508,2603`
distinguishes an exact source mask from explicit pipeline decay and
stamps End. `RHIDefinitions.h:1514-1530` separates `NoFence` and
`AllowDecayPipelines`. Durin scopes queues to the validation device,
keeps explicit resource joins and checks the remote transition value
at acquire after its wait. No resource decay is exposed. The existing
RDG proof omits only covered empty edges. An earlier empty wait cannot
replace a later resource release.

Stage 9 passed on Windows on 2026-12-24 from base `954887943` with local
changes, Win64-Debug-DurinEditor, RTX 3090, Vulkan 1.4.351. All 14 Stage 8
targets passed with validation enabled and disabled in
`Build/Transition9on.log` and `Build/Transition9off.log`. The workspace
build passed in `Build/Transition9all.log`. The 46 isolated cases with
validation enabled passed without skips. The 19 queue and four state
cases in `Build/Transition9hist.log` and `Build/Transition9state.log`
cover sparse IDs, terminal failure, equal fence values, late reads,
explicit handoffs, shared joins and compact texture state. The six RDG,
16 Vulkan and one renderer pool cases in `Build/Transition9graph.log`,
`Build/Transition9gpu.log` and `Build/Transition9pool.log` cover empty
edge omission, retained releases, disabled, auto, same-family and
dedicated queues, inline and threaded replay, legacy and synchronization2
readback and final retirement. The Metal fixture now uses its existing
batch check. The macOS result is recorded above.

Remaining constraints before expanding participation:

- No backend rollback exists after a split starts. An unfinished
  recorder can be replaced. An executed Begin must close before frame end
  or executor teardown. Interrupted replay with an open pair is terminal.
- Parallel translation lacks ordered backing publication between the two
  contexts. Keep serial translation until reversed translation and rename
  tests prove the replacement. Exclusive resources cannot fork or join
  across different queue families. All-to-All remains unsupported.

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

The existing baseline from the [validation Stage 6 follow-up](../../RHIValidationArchitecture.md#current-status)
covers the source at `a612d4bbf`. Local `Build/Stage6Queueon.cases.log` and
`Build/Stage6Queueoff.cases.log` each report 741 passes across 11 targets on
Win64-Debug-DurinEditor with Vulkan. No new native runs in this audit.
Those results do not qualify the proposed behavior or Metal.

## Synchronization contract

These are target semantics. The Stage 0 inventory describes the original
implementation. Runtime documents continue to describe shipped behavior.

### UE evidence

Rechecked under `D:/Programs/UE_5.8/Engine/Source/Runtime`. The scope is
graphics and async compute on one device. Multi-GPU transfers are separate.

- `RHI/Private/RHICommandList.cpp:2134` normalizes unavailable async compute,
  iterates source and destination masks and publishes tracked access once.
  `RHI/Public/RHITransition.h:474,502,518` tracks each side per pipeline.
- `RenderCore/Private/RenderGraphBuilder.cpp:1607,1661,2101` places fork
  and join fences and can order previous async work at the next graph's
  entry. That new empty transition covers the source prefix at its Begin.
  It cannot select an arbitrary earlier submission. `RenderGraphPass.cpp:267`
  creates a separate fence only when the batch explicitly requires one.
- `RHI/Public/RHIResources.h:2397` and `VulkanRHI/Private/VulkanUtil.cpp:298,313`
  expose GPU fence polling and a host wait that processes completion.
  The reviewed command-list path offers no general graphics/compute queue
  wait on a historical GPU fence. A host wait cannot replace a graph edge.
- `RHI/Private/RHIValidation.cpp:839,2964` creates fences for unequal masks,
  skipping identical pipeline pairs. Each signal advances its source sequence.
  A blocked wait resumes, updates the destination's observed maximum and
  consumes the fence. `RHI/Public/RHIValidationContext.h:94,104` orders
  Begin operations before signals and waits before End operations.
- `VulkanRHI/Private/VulkanContext.h:63-89` opens a payload on phase
  regression. `VulkanBarriers.cpp:656,1597,1632,1653` places signals after
  releases and waits before acquires, including mandatory ownership work.
  `VulkanQueue.cpp:345` preserves semaphore-only work. Adopt the ordering
  with Durin timelines and retain Durin's legacy barrier coverage.

### Public boundary and migration

Stage 6 removes `FRHIGPUSubmissionDesc::Waits` and the public
`FRHIQueueTransfer` family in the same migration that promotes
`FRHITransition`. Submission scopes keep physical queue selection
and completion signals. No compatibility adapter remains.

Search at `40b58e2a0` covered submission descriptors, Begin calls, wait
writes and completion consumers in Engine and Sandbox source and tests.
At that revision only RDG constructed production public execution waits.
Stage 5 removed those calls. No Sandbox caller requires an exact
retrospective wait.

| Caller or boundary | Selected behavior and migration |
| --- | --- |
| RDG initial release and batch predecessors (`RDGExecution.cpp:621,661-664`) | Compile the exact producer and consumer sites before recording. Apply the Stage 0 lowering table. Preserve the terminal join before graph completion and allocation retirement. |
| End recorded after the source submission closed | A predeclared Begin survives submission and native completion. End consumes its own dependency on the same executor within the frame. Retain the logical edge and backing through their last users. |
| Consumer discovered after closure without Begin | Same queue uses FIFO plus required barriers. Across queues a new Begin at the current source tail is legal only when the dependency explicitly covers that entire prefix. An exact historical boundary requires planning before closure. Drop retrospective selection by token. Never silently widen a dependency, reopen a payload or insert a CPU wait. |
| Direct tests (`RHICommandListTests.cpp:157,4630`, `VulkanMemoryPolicyTests.cpp:106,112`, `MetalRHIHeadlessTests.cpp:491`) | Replace descriptor-copy and dedup coverage with owned transition inputs and distinct consumers. Declare the serial dependency before closing the parent. Fold Vulkan waits into the handoff. Verify Metal queue-zero FIFO and repeated completion observation. |
| Completion only (`EnvironmentLightingResources.cpp:279,478`, graph extraction, readback and pools) | Preserve empty submissions, repeated observation and exact signal identity. A successful readback establishes readiness of its output. Require explicit observation of each additional signal whose published completion matters. |
| Backend scheduling (`VulkanSubmission.cpp:111,192`) | Keep private payload waits, pending producer lookup, dependency closure, pressure submission and native retirement. These dependencies cannot discharge a public validation edge. |

The validation replay cursor blocks only on a transition fence. The old
`Observed` map and native-success shortcuts are gone. A canceled point
cannot satisfy a wait. Failed or lost submissions in blocked suffixes
release validation references without manufacturing a signal.

### Participation and proof

Resolve resource pipelines before creation. For execution-only edges the
factory validates logical masks before resolving participants. If a logical
edge collapses to one queue, preserve its execution ordering with a local
execution barrier where needed, even with zero resources. Emit no interqueue
wait or ownership transfer. An ordinary empty `Transition(Infos)` stays a
no-op. Reject unsupported independent queues at the backend boundary.

Track a single Begin per source
and End per destination, with one immutable description and one resolved
backing generation. Ordered execution claims all sources before the first End.
Publish manual tracked access once for the destination mask. Validation
streams may arrive in the opposite order. Keep their progress independent
of command execution, GPU completion and resource retirement.

Support single-to-single, single-to-All and All-to-single as qualified.
For unequal masks create one logical fence per distinct ordered cross-queue
pair, including empty edges. Local participants retain FIFO and barriers.
Equal masks do not imply a cross-queue join. Keep All-to-All unsupported
until independent local semantics are qualified. Reject ownership patterns
that would give exclusive storage simultaneous incompatible owners.
Multiple consumers on one destination pipeline need separate edges at
the same producer boundary unless one wait provably covers the later uses.

| Case | Owner and required evidence |
| --- | --- |
| Closed producer and fan-out | Transition owns each one-shot dependency. Extend `RHICommandListTests.cpp:3968,4002,4032` with late End after native completion, two consumers, reversed validation arrival and duplicate consumption. Prove only the ready prefix advances once. |
| Shared native value | Timeline owns logical completion identities. Extend `RHICompletionTests.cpp:352` and `VulkanMemoryPolicyTests.cpp:1136` so signaling one edge cannot release its sibling even when values coalesce. Test blocked replay with native status already Submitted or Complete. |
| Cancellation and missing work | Recorder abandonment before execution makes no claim. An executed Begin requires closure. Executor diagnoses interrupted pairs. Replay diagnoses wrong producer, cycle and missing acquire. Extend `RHICommandListTests.cpp:4064,4096` and `RHICompletionTests.cpp:486,532` without manufacturing success. |
| Failure and device loss | Device failure abandons blocked replay and releases validation references. Backend quarantines failed GPU uses. Extend `RHICommandListTests.cpp:4128`, `RHICompletionTests.cpp:583` and `VulkanTestSupport.cpp:638` with a blocked transition and retained observers. |
| Readback observation | Instrument `VulkanMemoryPolicyTests.cpp:168` to distinguish native ordering from per-queue publication. Check exact completion separately and retain a check of the actual GPU dependency. Stage 3 verified the observation scope. |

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

- [x] Classify public waits whose producer has closed before the consumer is
  known. Distinguish those from preplanned RDG edges and private payload waits.
- [x] Decide which public uses must remain supported and how each is validated.
  Record migration and retirement conditions for stable callers before changing
  the API. Keep completion-only submissions and repeated observation intact.
- [x] **Exit** Trace an already closed producer, multiple consumers, shared
  native values, cancellation and device loss to explicit owners and tests.
  Record any missing capability. Do not waive execution dependency validation.

### Stage 1.4: Track pipeline participation

- [x] Replace the single-pair execution state with source and destination
  participation masks. Retain serial executor ownership, one resolved
  generation, first-Begin and final-End accounting and frame close checks.
  Apply effective pipeline resolution consistently to RDG and direct calls.
- [x] **Exit** Exercise the participant model through internal fixtures
  for both directions, fan-in, fan-out, wrong executor, missing, early and
  duplicate sides, discard and fallback. Verify public creation still
  rejects unqualified masks and empty edges with validation on and off.

### Stage 2: Establish transition-owned validation fences

- [x] Implement the [participation and proof](#participation-and-proof)
  rules in the existing queue replay loop. Allocate independent logical
  fences even without resource operations. Record Begin before signal and
  wait before End. Advance source sequences and destination maxima on replay.
- [x] **Exit** Test the proof matrix with internal operation streams,
  including blocked replay, detached segments, cancellation and teardown.
  Verify no native status can satisfy a transition wait. Keep legacy wait
  and handoff diagnostics until their callers migrate.

### Stage 3: Support execution-only transitions

- [x] Accept explicit empty cross-pipeline edges. Carry both validation and
  native synchronization through Begin and End, including empty payloads.
  Record each side on its own legal queue. Keep a submission pinned to its
  physical queue. Direct callers must also work across submission scopes.
- [x] Order Vulkan payload phases as wait, execute, signal. Start a new
  payload on phase regression. Preserve wait-only and signal-only payloads,
  including detached work. A later unrelated command must stay outside
  the producer prefix and an earlier consumer command outside the wait.
  Preserve pending producer lookup and targeted submission without a flush.
- [x] **Exit** Run the empty-pass scenario above through direct RHI commands.
  Verify blocked replay resumes once, native waits survive without resources,
  and ordinary empty calls and completion-only submissions keep their behavior.
  Cover both directions, single-to-All and All-to-single, late End, two
  consumers, shared queue fallback, events off and native failure.
  Investigate the readback observation gate in the proof matrix.
- [x] **Platform gate** Build MetalRHI and run MetalRHIHeadlessTests on
  macOS to verify the queue-zero fallback across submission scopes.

### Stage 4: Unify native resource handoffs

- [x] Route transitions with resources through the existing native ownership
  checks. Resolve the generation once. Order release before signal and wait
  before acquire. Keep same-queue event and full-barrier paths independent.
  Reuse native transfer preflight and leases behind the transition.
  Validate exact resource ranges on the Stage 2 fences. Publish tracked
  access once. Qualify each legal mask and reject incompatible ownership
  before any participant mutates state.
- [x] **Exit** Exercise shared queue, same-family and dedicated-family Vulkan,
  synchronization2 and legacy barriers, delayed acquire across rename, missing
  acquire and rejected range batches without partial state changes.

### Stage 5: Migrate RDG execution edges

- [x] Apply the lowering table at execution. Retain compilation dependencies,
  culling, first-use transfers, fan-in, fan-out and terminal retirement.
  Remove duplicate submission waits for each migrated edge in the same change.
- [x] **Exit** Compare compiled and executed edges for empty and resource
  passes, inline and threaded recording, allocator fallback and split policy.
  Prove the final signal covers both tails and no unrelated work is waited on.

### Stage 6: Retire redundant synchronization interfaces

- [x] Recheck every workspace consumer against the [migration table](#public-boundary-and-migration).
  Promote qualified transition entry points and migrate direct callers,
  tests and backend implementations atomically. Preserve private payload
  dependencies and completion-only clients.
- [x] Remove `Observed` and native-success shortcuts only when no accepted
  execution edge depends on them. Retire public submission waits and
  redundant public transfer paths including the Stage 4 adapter
  and update the owning runtime contracts and test doubles together.
- [x] **Exit** Demonstrate equivalent coverage for every retired path,
  including direct RHI use, graph completion and failed or canceled work.
  Verify source searches and the shared API build on the final revision.

### Stage 7: Qualify synchronization coverage and fence elision

- [x] Compare UE's per-queue observed values and per-resource transition
  history with the implemented paths. Enable `NoFence` only with a proof
  that an existing edge covers the access and required ownership transfer.
  Otherwise leave it unavailable and record the reason.
- [x] **Exit** Verify required fences cannot be elided, including multi-queue
  joins. Record final platform evidence and exclusions. Hand resource
  lifetime and aliasing work back to validation Stage 7.

### Stage 8: Consolidate synchronization validation state

- [x] Give captured backing generations one owner for pipeline state,
  exact split markers and replay-scoped queue history. Preserve independent
  fork participants, exact publication and transactional joins.
- [x] Store one whole texture state until a partial mutation needs separate
  planes, layers or mips. Preserve access and fence history on expansion
  and rejoin without losing a newer remote use.
- [x] **Exit** Exercise rename, exchange, replay reset, reversed fork and
  join order, stale waits, partial ranges and whole-state recovery. Verify
  validation modes, native queue coverage and shared consumers.

### Stage 9: Align queue lifetime and transition fence validation

- [x] Bind validation queues to the device topology for its lifetime.
  Keep signal sequences across drains and make abandonment terminal.
  Remove per-generation replay epochs and temporary replay domains.
- [x] Match source participants even on discard. Require a full join for
  shared readers. Limit fence omission to proven empty RDG dependencies.
- [x] Stamp each destination on End or a complete local transition.
  Validate dropped participants against strictly newer awaited signals.
  Ordinary assertions must not change fence history or expand images.
- [x] **Exit** Verify sparse queue IDs, terminal failure, stale waits,
  reversed fork and join, generation swaps, partial ranges, RDG coverage,
  validation modes, native queue policies and shared consumers.

## Acceptance and change control

Follow the [build](../../../Agents/BuildAndRun.md) and [test](../../../Agents/Testing.md)
workflows. Start with RHICommandListTests, RHIResourceTransitionValidationTests,
RHIThreadTests and RenderContractTests as applicable.
For native synchronization changes include VulkanRHIIntegrationTests and
VulkanQueueQualificationTests on capable hardware. Run Metal fallback on
macOS. Record revision, hardware, policy, validation mode, selection, result
and missing evidence for each gate. Keep unavailable required gates open.

The [public API rules](../../../Runtime/Rendering/RHI/RHIPublicAPIStability.md#change-and-promotion-rules)
require workspace-wide migration and an `all` build for shared Engine API
changes. Stage 6 promotes the qualified replacement and retires the old
stable operations together. Keep the experimental aliasing scope separate.

Update [split transitions](../../../Runtime/Rendering/RHI/RHIResourceTransitions.md#split-transition-contract),
[recorded submissions](../../../Runtime/Rendering/RHI/RHICommandExecution.md#recorded-gpu-submissions),
[Vulkan completion](../../../Runtime/Rendering/RHI/VulkanMemoryAndGPUCompletion.md#completion-domains)
and [graph execution](../../../Runtime/Rendering/Pipeline/RenderGraphExecution.md#transition-and-execution-contract)
as each implementation changes behavior.

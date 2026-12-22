# Native Test RHI Consolidation Plan

Summary: Remove unnecessary device dependencies, merge queue-only test devices and keep hardware behavior on real backends.

Last reviewed: 2026-12-22

Status: Active
Completed:

## Current Status

Design revision against `c1c2be26a`. No test implementation has changed.
This supersedes the earlier proposal to introduce FTestDynamicRHIBase.
That proposal counted repeated methods before checking which callers actually
need a device. Start by removing fixture dependencies. Keep a small number
of observable test doubles where the stimulus or outcome is unavailable on
a normal device. No target count or line reduction is an acceptance gate.

The source inventory covers Engine and Sandbox. Following inheritance from
FDynamicRHI through named and local classes found 22 device declarations
under Engine/Tests/Native, six direct and 16 indirect. The numbered decisions
below count declarations, including local classes with reused names. They
exclude context-only helpers and resource subclasses. Source positions refer
to this revision. This is static evidence. Runtime equivalence remains to be
verified during implementation.

## Goal

For each assertion, identify the production behavior, the smallest necessary
input and the observable failure. Prefer an existing test at the owning layer.
Remove a device when its last consumer has equivalent coverage. Do not copy
an assertion into every layer or add production dispatch solely for tests.

### UE reference and limits

Reviewed the installed UE 5.8.0 CL 53629095 under
`E:/Programs/Epic Games/UE_5.8/Engine`. No matching family of test-only
FDynamicRHI subclasses was found in the available Source and Plugins trees.
This observation does not establish Epic's internal coverage.

- `Plugins/Tests/RHITests/Source/RHITests/Private/RHITests.spec.cpp:18`
  marks Rendering.RHI with NonNullRHI. RHIReadbackTests.cpp creates actual
  buffers and dispatches compute. RHIAllocatorTests.cpp checks buffer lock
  alignment. That check does not exercise Durin's renderer pool eviction.
- [FNullDynamicRHI](https://dev.epicgames.com/documentation/en-us/unreal-engine/API/Runtime/NullDrv/FNullDynamicRHI)
  in `Source/Runtime/NullDrv/Public/NullRHI.h` supplies placeholder resources,
  ignores draws and can return zero-filled readbacks. Its default context
  permits no-output execution. It cannot certify pixel or completion results.
- `Source/Runtime/RHI/Public/RHIValidation.h` validates and forwards calls
  to another device. Retain Durin's existing validation and death tests.
  A second validation backend would add another interface maintenance surface.

### Routing rules

| Required evidence | Owner | Exit condition for the current double |
| --- | --- | --- |
| Packing, keys, admission, receipt state and pure decisions | CPU test with values or owned descriptors | Same valid and invalid inputs work without device installation, command replay or a queue |
| Scheduling or recording observable before submission | CPU test using existing tasks, rendering thread or explicit command context as needed | No implicit default device lookup, same order, cancellation and ownership checks |
| Backend limits, injected failure, pending work or a forbidden call | Small local probe at the narrowest existing interface | Remove only if a smaller stimulus and an independent observation catch the same fault |
| Pixel output, GPU writes, physical aliasing, queue ownership and presentation | Existing Vulkan or Metal integration target | A named real case observes the same output on the required hardware, including failure or fallback if promised |
| Device bootstrap with intentionally unused output | Runtime NullRHI only if a concrete application needs it | No current target selected. Headless rendering and missing GPU access do not qualify |

A CPU test may construct an RHI descriptor or CPU resource object. Count it
as device-free only if no device is installed or required. Report commands
recorded on an explicit context separately from pure value tests. Never call
an injected FStubDynamicRHI a runtime NullRHI.

## Device inventory and decisions

### Renderer, viewport and initialization

| ID | Direct device | Decision and surviving coverage |
| --- | --- | --- |
| 01 | [FStubDynamicRHI](../../Engine/Tests/Native/StubDynamicRHI.h) | Keep as the existing capability fixture. Share queue data only when needed. It publishes device limits on construction. Keep it out of tests that require absent capabilities. |
| 02 | [FTestDynamicRHI](../../Engine/Tests/Native/RHITests/Private/RHIInitializationTests.cpp#L95) | Retain the lifecycle probe. Keep backend selection and execution-mode parsing device-free. RHIInitWithBackendForTests must own the backend, observe thread affinity, publish only in Init and clear on shutdown. A real device cannot expose the same internal callbacks. |
| 03 | [FRDGAllocationTestRHI](../../Engine/Tests/Native/EngineTests/Private/RDGAllocationTestRHI.h) | Remove it from family-layout policy if possible. Keep accounting for the pool and zero-allocation checks. Do not replace its 640 MiB pressure workloads with physical allocations. |
| 04 | [FGPUSceneTestRHI](../../Engine/Tests/Native/EngineTests/Private/GPUSceneTests.cpp#L183) | Split value and recording tests away. Retain delayed device shader creation, controlled pending readers, payload snapshots and independent queue observations. Reuse 01 for capability setup only after verifying limits and teardown order. |
| 05 | [FMaterialPSOTestRHI](../../Engine/Tests/Native/EngineTests/Private/PSOPrecacheTests.cpp#L29) | Remove from data validation and direct cache tests. Retain a narrow cache owner for manager tests that resolve the global cache. Keep explicit failures on bypass of the injected compiler. Do not merge those failures with a successful fake PSO factory. |
| 06 | [FViewportTestRHI](../../Engine/Tests/Native/EngineTests/Private/Viewport/SceneViewportResourceTests.cpp#L58) | Move receipt-only checks to CPU. Keep deterministic refusal, resize callbacks, presentation failure, render-thread creation and no-idle checks. Preserve startup and teardown fences. A window test still requires a desktop where declared. |

### Command lists and queue topology

Source locations below refer to [RHICommandListTests.cpp](../../Engine/Tests/Native/RHITests/Private/RHICommandListTests.cpp)
unless linked separately.

| ID | Device | Decision |
| --- | --- | --- |
| 07 | [FIndirectTestRHI](../../Engine/Tests/Native/RHITests/Private/RHICommandListTestSupport.h#L68) | Keep the eight-attachment profile. Remove the unused support constructor option after confirming no inherited false call. Its Shutdown clears capabilities and its compute creation returns empty. The production default terminates, so substituting 01 blindly changes failures. |
| 08 | FParallelTestContext, 496 | Retain for parallel acquisition, child finalization, parent fallback and retained storage. Use the existing context-only path for unsupported replay. |
| 09 | FContext, 617 | Keep the primary versus child translation matrix and ordered batch submission local. A single physical queue cannot force all combinations. |
| 10 | FParentOnlyRHI, 937 | Keep the single rejection override. Default translation accepts the binding. Preserve ordinary fallback and independent-child death checks. |
| 11 | FContext, 1254 | Keep worker finalization gates and child release counts. Immediate completion would erase the ordering regression. |
| 12 | FSubmission, 1359 | Keep the release count observed at draw time. Move to a recorder only if the submitting owner still observes the same release boundary. |
| 13 | FOwner, 2865 | Merge its queue data with 14's replacement. Keep the owner returning itself as default context and its independent versus shared queue comparison. |
| 14 | FQueueRHI, 2920 | Delete after moving its two queue-switch users to an existing fixture with explicit queue data. Preserve separate graphics and secondary recording contexts. |
| 15 | FOwner, 3504 | Retain primary thread affinity, replay storage attachment and copied offsets. Do not combine with the unrelated owner at 2865. |

### Pipeline cache and render graph

| ID | Device | Decision |
| --- | --- | --- |
| 16 | [FPipelineCacheTestRHI](../../Engine/Tests/Native/RHITests/Private/RHIPipelineCacheTests.cpp#L23) | Keep for global precache entry points, native creation counts and blocked compilation. Key equality and canonicalization already have device-free tests. Avoid adding device setup to them. |
| 17 | FScopedPipelineCacheRHI, 70 | Keep the small lexical guard for now. Moving the guard into 16 would also install devices owned by initialization tests. Delete only if no scoped callers remain. |
| 18 | FOwner, 382 | Keep worker command context acquisition, pipeline dependencies and blocked finalization in the same submission. |
| 19 | FExitTestRHI, 510 | Retain the shutdown observer under real lifecycle injection. It checks submitted draws complete before device shutdown. |
| 20 | [FSplitBarrierTestRHI](../../Engine/Tests/Native/RenderCoreTests/Private/RDGTests.cpp#L417) | Delete the device subclass after converting its four direct uses and two subclasses to explicit queue descriptions. Keep the RDG-specific topology builder local. |
| 21 | FRecordingOrderRHI, 3652 | Rebase on 01 with the split topology from 20. Retain the two-recorder rendezvous before transition creation. |
| 22 | FTestRHI, 6132 | Rebase on 01 with explicit submission topology. Keep captured buffer ranges and release/acquire identity. Hardware readback alone cannot show exact transfer declarations. |

Context-only objects such as FRecordingCommandContext, FBarrierRecordingContext,
FGPUSceneRecordingContext, FInitializationCommandContext and
[FVisibilityReadbackContext](../../Engine/Tests/Native/EngineTests/Private/MeshReadbackTestSupport.h)
do not count as additional devices. Keep their distinct observable behavior.
FTestRDGAllocator in RDGTests.cpp implements the graph allocator interface,
so it is outside the device deletion list.

## Selected migrations

### Remove device setup before introducing any new helper

| Existing case | Proposed fixture | Evidence to preserve |
| --- | --- | --- |
| GPUSceneTests.cpp, PacksSemanticParametersWithSplitOriginAndTypedIds | Plain CPU case | Split large coordinates, typed IDs, inverse transform, NaN and degenerate rejection |
| PSOPrecacheTests.cpp, PSOPrecacheDataValidatesSelectedInitializerAndPriority | Local compute initializer with an owned shader descriptor | Valid compute input, invalid replacement inputs, required flag and invalid priority. No compile request needed. |
| SceneViewportResourceTests.cpp, PresentationFailureIsScopedToTheRequestedCurrentGeneration | Offscreen viewport and output receipts without PrepareDisplay | Old failures do not contaminate the next generation. Check construction and destruction without the device. |
| RendererSceneContractTests.cpp, FamilyPipelineStateCapturesOutputLayoutAndGraphPolicy | Existing rendering-thread fixture without the counting device, if construction permits | All five layouts, output policy and optional route. Keep the device if construction legitimately needs it. |
| GPUSceneTests.cpp, ParallelRecordingGroupHonorsPrerequisites, ParallelRecordingFailureDoesNotInsertSuccessfulSiblings, AbandonedParallelRecordingGroupDrainsRegisteredWork | Existing task and rendering-thread support with a parent command list | Preserve prerequisites, rejected siblings and abandonment drain. Verify the recording path never queries a required device. |

Keep SceneRenderAuthorsIntoCallerGraphBeforeAllocation on 03. It explicitly
checks zero creations, which dropping the probe would make unobservable.
[RendererRDGAllocator.cpp](../../Engine/Source/Runtime/Renderer/Private/Renderers/RendererRDGAllocator.cpp)
calls GDynamicRHI for allocation and aliasing. Keep all eight allocator cases
until a smaller independent boundary actually exists. Pressure, quarantine,
unpublished retirement, live bytes and alias lifetimes are distinct checks.

A single GoogleTest suite cannot mix different fixture classes. Preserve
selectors by making heavy setup opt-in within the existing fixture where
simple. Otherwise record an explicit old-to-new selector map, migrate filters,
and require equivalent discovery. Do not disguise a migration by losing cases.

### Remove two queue-only device definitions

Let the existing stub accept an optional FRHIQueueCapabilities value by
construction and return its owned snapshot, defaulting to current behavior.
Keep attachment limits and indirect support independent. Forward queue data
through 07 for 13 and 14. Use the RDG-local builder for 20–22. Construct
the complete topology before installing the device. Keep split barriers,
explicit submissions, graphics IDs, compute IDs and ownership domains exact.
Do not infer one from another or silently give a default device a queue.

This change must collapse two definitions without introducing two equivalent
wrappers or a generic hook registry. If preserving defaults would require
further policy flags, keep the smaller local definitions and record why.
Do not add production API solely to reach a deletion target.

### Separate direct cache work from global routing

[FRHIPipelineStateCache](../../Engine/Source/Runtime/RHI/Public/PipelineStateCache.h#L64)
accepts capabilities and an injected compiler directly. Pilot this for
FullPSOValidationDistinguishesMissLateHitAndFailureWithProvenance and
ValidationCompactsRepeatedSuccessfulCanceledAndConcurrentAttempts when
PSO_PRECACHING_VALIDATE is enabled. Keep the gate and real cache state
transitions. Prove the tests run without changing GDynamicRHI. A disabled
validation build does not verify them.

[PSOPrecacheMaterial.cpp](../../Engine/Source/Runtime/Engine/Private/PSOPrecacheMaterial.cpp#L242)
uses the global precache functions. [PipelineStateCache.cpp](../../Engine/Source/Runtime/RHI/Private/PipelineStateCache.cpp#L202)
looks up the device cache. Manager integration still needs 05. Keep nested
device restoration, cancellation, priority and shared request outcomes.
Do not redirect manager tests around these production entry points.

### Reuse real backend evidence

Move a hardware assertion only when its input and result match an existing
case or a focused extension in the real target. The following are destination
candidates, not declarations of equivalence.

| Hardware question | Existing destination | Keep on CPU or local probe |
| --- | --- | --- |
| Aliased buffers and images preserve copied content | VulkanRHIIntegrationTests, VulkanResourceTransitionTests.cpp, TransientBufferAliasingOwnsDistinctHandlesAndPreservesCopiedBytes and TransientImageAliasingPreservesPixelsAcrossGraphs | Pool IDs, descriptor reuse, quarantine and modeled memory limits |
| Transfers preserve data across queue families | VulkanRHIIntegrationTests, VulkanMemoryPolicyTests.cpp, same-family and dedicated-family ownership readbacks | Forced topology matrix and exact ranges. A skipped family does not cover that branch. |
| Native pipeline creation and sharing | MeshPSOPrecacheVulkanTests, MaterialPSOPrecacheSharesNativeWorkAndRetiresChangedOwnersAndComponents. VulkanRHIIntegrationTests covers cache retention. | Injected errors, cancellation order and the prohibition on eager shader creation |
| Instance drawing and actual attachment values | StaticMeshRenderPreparationVulkanTests for prepared draws and MaterialRenderingVulkanTests for attachment comparison | Pending readers, exact upload counters and deterministic recording order |
| Window and device behavior | VulkanRHIIntegrationTests, DetachedWindowUsesTheExistingDeviceAndLeavesPrimaryUsable. On macOS use the owning Metal viewport and headless tests after registry discovery. | Simulated presentation failure, stale receipts and thread-affinity observations |

No existing whole case has demonstrated redundant hardware coverage. Do not
move CPU targets behind GPU locks. No runtime NullRHI consumer was found.
Reopen that design only for a named executable needing device initialization
with deliberately unused output. Require explicit selection and a negative
test that GPU-required runs reject it. A headless Vulkan or Metal run still
uses hardware. Never substitute NullRHI after a device failure.

## Implementation Stages

Follow [test selection](../Agents/Testing.md) and [build guidance](../Agents/BuildAndRun.md).
Use [quality rules](../Development/Standards/CodeQuality.md#test-observable-behavior)
to decide which layer owns a check. Coordinate overlapping fixture edits
with [Native Test Maintainability](NativeTestMaintainability.md).

### Stage 0: Freeze coverage and remove incidental setup

- [ ] Record discovered selectors, results, skips and device dependencies for
  RHICommandListTests, RHIInitializationTests, RenderContractTests,
  RendererRDGAllocatorTests, RendererSceneContractTests and ViewportTests.
  Refresh the inventory for both projects and identify external filters.
- [ ] Pilot the first three value cases above. Verify no installed device
  in isolation and no leaked state in their whole targets. Record any name
  changes and compare negative input assertions before continuing.

### Stage 1: Narrow scene and pipeline fixtures

- [ ] Try the four remaining scene and recording candidates, then the two
  validation cache cases. Record each retained dependency with a call site.
  Exercise the validation-enabled cases and distinguish a skipped configuration.
- [ ] Run RendererSceneContractTests and affected consumers. Keep 03's
  zero-creation check and run RendererRDGAllocatorTests if its helper changes.
  Retain 05's bypass failures and verify failed, canceled and pending results.

### Stage 2: Consolidate queue descriptions

- [ ] Migrate 13, 14 and 20–22 as one change. Delete 14 and 20 only when all
  consumers have moved. Remove unused indirect support options after checking
  constructor calls. Keep the unsupported and single-queue paths explicit.
- [ ] Validate RHICommandListTests and RenderContractTests. Confirm same
  and independent queues, rejection, worker order, transfer ranges and
  submission identity. Recheck all other stub consumers if the header changes.

### Stage 3: Verify hardware boundaries and retire proven duplicates

- [ ] For each proposed hardware move record the source assertion, destination
  selector and a failure it detects. Run affected real targets on the required
  backend. Keep the original until the replacement catches the same defect.
  Report missing hardware or unsupported paths without converting them to passes.
- [ ] Reconcile the six target inventories against Stage 0 and reuse unchanged
  results. Report eliminated device installations, retained probes, removed
  classes and any new GPU requirement. Preserve lifecycle ordering, real
  qualification gates and application-host opt-in. Record the tested revision
  and remaining gaps. Defer any further shared base until remaining callers
  demonstrate identical semantics and a net maintenance benefit.

# Native Test RHI Consolidation Plan

Summary: Introduce an independent runtime FValidationContext and retire only test coverage proven redundant.

Last reviewed: 2026-12-26

Status: Archived
Completed: 2026-12-26

## Current Status

Runtime design at `d9ce99aab` following the audit at `9851c960e`.
Stage 6 passed on Win64-Debug-DurinEditor. The final Stage 2 gate passed
on Apple M4, macOS 27.0.1, MacOS-arm64-Debug-DurinEditor at `29b588c4b`
with the accompanying fixture changes. MetalRHIHeadlessTests passed 47/47
with each of `DURIN_RHI_VALIDATION=on` and `off` outside the sandbox.
CopyRejectsInvalidSourceAndDestination rejects out-of-bounds second regions
on both sides in both modes. With validation on, ordered replay also rejected
the wrong source and destination access independently. Valid buffer, texture,
cube and volume copies retained their byte comparisons. Reports are
`Build/MetalHeadless-on.xml` and `Build/MetalHeadless-off.xml`.

No Metal coverage was retired. The Win64 Vulkan integration target now keeps the driver active
across RHI restarts. See the Stage 5 follow-up for the reproduced driver
fault and the limits of this mitigation.
This is the single plan for validation
parity and test device decisions. It supersedes
the FTestDynamicRHIBase proposal and revises the device-removal sequence.
[Native Test Maintainability](../../NativeTestMaintainability.md) retains its
completed work and remaining rendering test organization. Coordinate shared
fixtures there without repeating the device work.

The baseline inventory covers Engine and Sandbox. Following inheritance from
FDynamicRHI through named and local classes found 22 device declarations
under Engine/Tests/Native, six direct and 16 indirect. The numbered decisions
below count declarations, including local classes with reused names. They
exclude context-only helpers and resource subclasses. Source positions refer
to this revision. The Stage 6 reconciliation records the remaining 19 declarations.

## Goal

Catch invalid commands during normal editor and game execution on supported
validation builds. Centralize interception across Vulkan and Metal. Keep
FDynamicRHI concrete and retain one ordered stream of validation operations.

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
  Its wrapper requires an underlying backend even when validation is enabled.

## Validation audit

Compared the installed UE source above with Durin at `9851c960e`.
UE locations below are in Source/Runtime/RHI. V is Private/RHIValidation.cpp,
C is Public/RHIValidationContext.h and T is Public/RHIValidationCommon.h.
Durin paths are relative to Engine/Source/Runtime. Backend filenames refer
to VulkanRHI/Private or MetalRHI/Private/MacOS. A gap means no equivalent
was identified on the inspected path. This is a source comparison, including
Metal, without a runtime parity claim.

| Contract | UE 5.8 evidence | Durin evidence and decision |
| --- | --- | --- |
| Device selection and bypass | FValidationRHI wraps the device and exposes GetNonValidationRHI in Public/RHIValidation.h | RHIDefinitions.h and RHITransition.cpp guard optional tracking with ENABLE_RHI_VALIDATION and DURIN_RHI_VALIDATION. No transparent device wrapper. Keep mandatory checks independent of this switch. |
| Context lifetime | V:597–750 wraps default, parallel and compute contexts and handles finalization and submission | RHI/Public/RHIContext.h plus VulkanContext.cpp:212,312 attach recording to contexts and batches. Keep tracker ownership there under the outer context. Check cancellation and replay separately from immediate execution. |
| Resource creation and views | Public/RHIValidation.h initialization, V:1071–1093,1184 view and descriptor checks | RHI/Public/Backend/RHIValidation.h:272 and RHI/Private/RHIResources.cpp validate descriptions and ranges. Reuse these rules. Native format support remains device-specific. |
| Pipelines and pass attachments | V:788 and C render-pass and pipeline checks | RHI pipeline creation checks plus VulkanContext.cpp:102 and MetalCommandContext.cpp:210 validate attachments. Keep native compatibility checks. Attachment coverage alone does not establish shader access. |
| Buffer and texture state | T resource identities and V:830 transitions | RHI/Public/Backend/RHIValidation.h:11–54 and RHI/Private/RHITransition.cpp:185–240 track byte intervals, aspects, mips and layers. Retain the distinction between compatible reads and exact transition sources. |
| Split barriers and pipelines | T pipeline operations and V:830 | RHI/Private/RHICommandList.cpp:1074,1098 and FOperation::Validate check open splits and executing pipeline. Keep ordered publication and native ownership checks separate. |
| Copies | C:1196–1213 asserts whole source and destination identities. Preserve Durin's finer ranges. | VulkanContext.cpp:601,631,671,707 checks transfer access. MetalCommandContext.cpp:543,565,597,628 validates shape but lacks equivalent tracked uses in the four paths. First parity pilot. |
| Lock and update | V:1020,1093 lock checks | MetalCommandContext.cpp:680 applies update state. A state update does not prove matching lock lifetimes. Audit only exposed map or update contracts before adding bookkeeping. |
| Binding updates | C:301 shader parameter validation and V:1393 uniform checks | RHIResources.cpp:403–440 and MetalCommandContext.cpp:1045–1100 check stage, slot, kind, array and completeness. Preserve whole-batch preflight. VulkanPendingState.cpp:410 has a separate full descriptor validation switch. |
| Shader resource use | C binding tracker checks resources used by draw or dispatch | VulkanPendingState.cpp:55,76 validates texture and buffer uses. No corresponding Metal tracked check located for bound resources. Check effective views at consumption, including unchanged bindings after transitions. |
| Uniform ABI | V:1393 checks layout hashes and required bindings | RHICommandList.cpp:119 checks physical ranges. RenderCore schema checks depend on declared metadata. A physically valid dynamic range can be smaller than the shader requires. Close this at the reflection boundary. |
| Draw inputs | C draw and indirect operations, V:1483,1494 | VulkanContext.cpp:1272,1312,1332,1352 checks vertex, index and argument reads. MetalCommandContext.cpp:1175–1247 checks streams and arguments. No equivalent tracked reads located there. Use consumed bytes only. |
| Dispatch | Public/RHIValidation.h group and indirect validation | RHICommandList.cpp:3299–3376 and RHIValidation.h:215 cover argument legality. Compare Metal indirect access with VulkanContext.cpp:1219 independently of ABI checks. |
| Transient resource aliasing | V:584,830,3583 and T model acquisition, overlap and discard | RHIContext.h:27–60 FUse describes buffer or texture access. No equivalent allocator event stream identified. Leave physical reuse with allocator and backend tests until RHI owns an alias contract. |
| Explicit UAV overlap | T:191–210,577 onward models overlap scopes | No equivalent public scope identified. Do not infer permission from a writable binding or add a new public feature for parity. |
| Diagnostics | V:750,1281–1333 carries breadcrumbs and deduplicates failures | RHITransition.cpp reports resource, range, expected and tracked state. Add operation kind and available region or batch location to deferred failures. Preserve the first failure and avoid per-use string allocation. |

Do not count UE features without a matching Durin command as missing tests.
Keep platform debug layers separate from portable RHI validation. See
[resource transitions](../../../Runtime/Rendering/RHI/RHIResourceTransitions.md)
and [diagnostics](../../../Runtime/Rendering/RHI/RHIDiagnosticsAndConformance.md).

### Runtime validation architecture

Select an independent `FValidationContext final : IRHICommandContext` in
RHI/Private, backed by the existing validation library. Intercept execution
on the thread consuming the command, including direct context calls. Keep
record-time admission and snapshots in the command list. Do not validate
deferred work against global state at producer recording time.

```text
Editor / game / GPU tests
    RDG or direct RHI command list
        replay or immediate context call
            FValidationContext (when enabled)
                portable preflight and access requirements
                inner IRHICommandContext (Vulkan or Metal)
                    native ownership, barriers, descriptors and encoding
            existing ordered tracker, batch and submission path
```

UE 5.8 uses FValidationRHI as the factory. V:597–671 reuses the highest
default context, creates independent graphics and compute wrappers and
seeds a parallel child with the enclosing pass. C:447 and C:1310 link the
inner context to its wrapper and tracker. V:677–750 closes validation work
before context reuse and carries it to submission. Adopt those invariants
with the following adaptations.

| Boundary in Durin | Proposed ownership and behavior |
| --- | --- |
| [FDynamicRHI](../../../../Engine/Source/Runtime/RHI/Public/DynamicRHI.h#L267) | Keep GDynamicRHI concrete. Make RHIGetDefaultContext, RHIGetCommandContext, RHIGetParallelCommandContext and RHIFinalizeContexts nonvirtual public entry points calling protected backend implementations. Preserve return types, nulls and noexcept. This moves UE's factory responsibility to four existing boundaries. Rename overrides across all projects, including doubles. |
| Default and physical queues | Give each native serial context one stable borrowed wrapper owned by that context under the validation build guard. Link on the execution owner before publication. RHIGetQueueContext calls the inner selector once for its side effects, then returns the selected outer identity, including self. Never key by logical pipeline alone. Drain work and unlink before native teardown. |
| [Resolution and overrides](../../../../Engine/Source/Runtime/RHI/Private/RHICommandList.cpp#L284) | Audit ResolveContext, SelectQueue, FEncoderState, frame fallback and explicit graphics overrides. Store only outer pointers in active, submission and translated slots. Normalize an explicit borrowed override exactly once and preserve its lifetime. Direct backend-internal operations need an explicit native boundary and risk review. |
| [Pipeline binding](../../../../Engine/Source/Runtime/RHI/Private/RHICommandList.cpp#L252) | BindContext writes ExecutingPipeline directly and GetPipeline is nonvirtual. Centralize activation so outer and inner agree before every use, including async on a shared queue and restoration. Forward replay storage ownership. |
| Independent recording | One owned wrapper holds one unique inner context per acquired encoder. Graphics and async both return IRHICommandContext in Durin. Share one wrapper class and enforce pipeline restrictions. Never attach a borrowed wrapper to an owned encoder. |
| Parallel pass | Capture immutable pass compatibility data at RHIBeginParallelRenderPass and propagate it to child acquisition without exposing a wrapped state to native casts. Start each child with fresh bindings. Keep the parent alive until join. Do not issue a second native begin or end. |
| Finalize and cancel | At RHICommandList.cpp:1651–1661 detach each owned inner exactly once before backend finalization. Preserve empty slots and bRenderPassChild. Leave the tracker with the inner until the existing finalizer drains it. Destruction without finalization drops pending uses without publication. No wrapper reference may outlive its context. |
| Serial submit and present | Forward local, pending, viewport, present and end-frame finalizers plus RHIGetCommandSubmission. Preserve empty batches and the existing coordinator. IRHICommandContext::RHISubmitCommands is nonvirtual and relies on these virtual calls. Do not add a second submission or validation queue. |
| Native escape | Provide a narrow internal lowest-context accessor for operations such as VulkanBuffer.cpp:131,186 mapped writes. Restrict its use to audited native consumers. Verify backend identity before a concrete cast. Public command execution must stay on the outer context. |

**One ordered stream.** Unlike UE's outer tracker storage, keep Durin's
existing inner ValidationTracker. Grant the wrapper narrow internal access
to the inner ValidateAccess path. Calling its own inherited ValidateAccess
would replay immediately on an empty tracker. Preserve VulkanContext.cpp:883
Barrier.PriorUses, child finalization at 284, batch finalization at 312–319
and replay at 557. A single list-wide flush would reorder uses around
barriers. Preflight complete batches before side effects. Immediate checks
reject before forwarding. Deferred state checks reject at ordered replay
before native submission, even if encoding already happened.

**Split policy from physical effects.** VulkanContext.cpp:853–871 combines
UseBufferRange, ClaimOwnership, RecordedAccess and optional validation.
Keep the first three in Vulkan. Move only portable access requirements to
the wrapper. Resolve backing identity at the same instant as native use
(including active mapped writes), using a narrow backend resolver if needed.
For checks dependent on native resolution, keep the inner check until
logical and physical results match. Assign one emitter per use, including
when a backend implements a public operation through another operation.

**Coverage and rollout.** Explicitly override all 58 context virtual
declarations, including the 27 with defaults. Forward unsupported operations
to their existing implementation. Audit future additions with a declaration
comparison in review or build tooling, including inherited defaults. No
per-method call-count test suite. Use ENABLE_RHI_VALIDATION independently of DO_CHECK and retain the
process-start DURIN_RHI_VALIDATION=off switch. Disabled builds and runs
return raw contexts with no wrapper allocation. Mandatory legality, queue
ownership and resource lifetime rules remain active. Keep native debug
layers independently selectable.

| Phase | Checks on the real execution path | Proof before removing old checks |
| --- | --- | --- |
| Forwarding | All methods, including queries, readback, storage, lifecycle and diagnostics | Same output, queue selection, submission count, resource retirement and teardown with validation on and off |
| Copy | All four directions, exact bytes and subresources, source and destination, region index | Fault each side and a late region separately. Verify valid neighboring ranges and readback. Observe exactly one use per required range. |
| Pass and binding | Attachment ranges, pipeline compatibility, stage, partial updates, arrays, required slots and dynamic offsets | Invalidate on incompatible pipeline or pass changes. Recheck effective access at consumption even on descriptor cache hits. Keep native descriptor and ownership work. |
| Draw and dispatch | Direct and indirect calls, vertex and index streams, arguments, shader resources and executing pipeline | Exercise compute, shared and distinct queues, changed backing and unchanged bindings after transitions. Do not infer indirect counts unavailable on CPU. |
| Diagnostics | Operation, available pass or region, pipeline, resource, exact range, expected and actual state | In a real editor or GPU test path omit one transition locally and require the diagnostic at the correct operation. Restore the transition and verify output. Retain compact identifiers across replay. |

The context cannot intercept device-only creation, shader reflection,
allocator alias decisions, RDG declarations or GPU results. Keep their
existing owners. Reopen full FValidationRHI only for a named device-level
gap that cannot be closed at existing entry points.

### Cost and alternatives

Context decoration is a high-cost change. It replaces the prior helper-only
direction because the same portable rule is already missing on one backend.
Helpers remain useful inside the wrapper. Factory migration affects tests
as well as production code. A text search for the four entry points in
Engine/Tests/Native found 38 lines in 12 files, including callers and overrides.
Recheck all workspace consumers before changing the interface.

Counting virtual declarations in the four Durin class bodies, excluding
destructors and inherited declarations, gives FDynamicRHI 47 (15 pure),
IRHIComputeContext 33 (15), IRHICommandContext 25 additional (16) and
IRHICommandSubmission 2 (1). These 107 declarations, 47 pure, measure
review scope, not the number of required overrides. Inherited defaults
can bypass forwarding. The six UE RHI validation files span 7,476 lines
in this installation, which is not an estimate of Durin implementation size.

- [DynamicRHI.h](../../../../Engine/Source/Runtime/RHI/Public/DynamicRHI.h#L230)
  exposes nonvirtual device state and typed casts through GDynamicRHI.
  RHIGlobals.cpp:184 accesses the pipeline cache during teardown.
  FVulkanDynamicRHI::Get expects concrete identity. A wrapper must preserve
  one capabilities snapshot, cache and shutdown owner.
- VulkanContext.cpp:279,297 and VulkanBuffer.cpp:131,186 assume concrete
  contexts. Unwrap only at native boundaries. Verify a child or submission
  cannot escape validation or be closed twice.

### Uniform range regression

The TextureCube preview previously supplied 48 bytes for a 64-byte layout.
A transition tracker cannot infer this from access flags. Trace
SlangShaderCompiler.cpp:434 (ConstantBufferSize), ShaderParameterMap.cpp:103,168
(array allocation), ShaderParameterSchema.cpp:208 (optional layout checks)
and ShaderParameters.cpp:76–79 (uniform ranges). Verify the minimum survives
cooking and reload. Prefer checking each effective range at the first
RenderCore binding point with both reflection and range data. If needed,
carry the minimum explicitly, separate from array length. Do not guess a
size when reflection is absent. Exercise undersized, exact and larger legal
ranges, dynamic offsets, arrays and typed layout mismatches. Keep the real
thumbnail comparison for color and sampling regressions. UE's layout checks
alone do not establish that it would catch this specific input.

## Test ownership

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

### Validation test disposition

Enabling validation alone does not establish redundancy. Runtime
checks need negative tests for their own wiring. Stage 4 moved portable coverage from
[VulkanRHIIntegrationTests](../../../../Engine/Tests/Native/VulkanRHITests/Private/VulkanResourceTransitionTests.cpp#L320)
to [RHIResourceTransitionValidationTests](../../../../Engine/Tests/Native/RHITests/Private/RHIResourceTransitionValidationTests.cpp).
Keep the first three case names under FRHIResourceTransitionValidationTests.

| FVulkanResourceTransitionTests case | Remove from Vulkan after verification | Evidence to retain |
| --- | --- | --- |
| BufferIntervalsSplitAndMergeDeterministically | Whole registration | Exact split intervals, discard handling and adjacent merge |
| DrawAccessValidationIgnoresUnusedBufferCapacity | Whole registration | Index read succeeds for 48 bytes and fails for 64. This is independent of the thumbnail ABI issue. |
| TextureStateDoesNotBleedAcrossPlanesMipsOrLayers | Whole registration | Independent aspect, mip and layer and rejection of a wider range |
| DualUseTextureDescriptorLayoutFollowsBindingAndExactTrackedRange | FTextureState assertions only | Move binding access and subrange checks. Keep Vulkan storage and sampled image layout mapping. |
| MergedReadsSatisfyBindingsButTransitionsRequireExactSource | FTextureState and FBufferState assertions only | Move merged reads, exact sources and sampled depth checks. Keep Vulkan depth layout and both native access bits. |

Preserve these guarantees even when their owning selector changes.

- RHICommandListTests covers CopyValidationTracksExactUsesUntilOrderedReplay,
  SerialListsUseDeviceContextsAcrossPipelineChanges,
  PublicationRequiresMatchingPipelinesOnEveryRange and
  PublicationAndSplitChecksUseAcceptedLogicalAccess. A valid GPU frame
  cannot establish negative behavior or the timing of release.
- ReflectedBindingArraysValidateUpdateAndCompleteness and
  BindingCompletenessUsesOneOrderedLinearWalk distinguish legality from
  traversal cost. IndirectArgumentABIAndValidationAreExact and
  IndirectCommandsReplayExactBufferAndOffset distinguish admission from replay.
- Preserve failing element indices in transfer tests, Vulkan
  RejectedTailPreservesAccessAndOwnership and Metal
  ExactRangesAndRejectedBatchesPreserveState. A generic check may reject
  earlier and hide a backend mutation. Exercise the original boundary.
- Keep the TextureCube pixel regression, queue failures, controlled completion
  and resource accounting. Validation cannot generate those inputs or
  observe their outcomes. Stage 5 removed IDs 14 and 20 through queue consolidation.

### What runtime validation can replace

A positive run only exercises the commands reached by that workload.
For each deletion record the old selector, replacement selector, triggering
input, rejection point and independent observation. Disable the relevant
check locally and verify the replacement fails, then restore it. A failure
from an earlier unrelated check does not qualify. Do not trade a CPU-only
negative gate for an optional hardware run.

| Existing RHICommandListTests case | Decision after context rollout |
| --- | --- |
| ValidationTrackerRetainsUsesUntilOrderedReplayOrCancellation | Merged into CopyValidationTracksExactUsesUntilOrderedReplay in Stage 4. See the fault check below. |
| ValidationUseRequiresExecutingPipelineAndPublicationRequiresExactMask | Merged into the serial context and exact publication checks in Stage 6. Both resources distinguish graphics-only from shared access on the replay-selected async pipeline. |
| CopyCommandsOwnBatchesAndReplayAllDirections | Keep. Mutating region arrays after recording detects a lost snapshot even when both sets of arguments are legal. Record-time graphics admission is separate. |
| PreparedDeferredViewsValidateBindingKindsAndDynamicRanges | Keep. The batch factory can fail before a context exists. |
| IndirectArgumentABIAndValidationAreExact and IndirectCommandsReplayExactBufferAndOffset | Keep both. A different aligned offset can still pass runtime validation. |

Some explicit recording fixtures use synthetic resources with no published
access. For execution tests supply legal transitions. If an
existing test exercises only serialization below the public boundary,
label that coverage accordingly. Never infer
an exemption from a backend name or silently disable validation globally.
Keep a validated override case to prevent a production bypass.

## Device inventory and decisions

### Renderer, viewport and initialization

| ID | Direct device | Decision and surviving coverage |
| --- | --- | --- |
| 01 | [FStubDynamicRHI](../../../../Engine/Tests/Native/StubDynamicRHI.h) | Keep as the existing capability fixture. Share queue data only when needed. It publishes device limits on construction. Keep it out of tests that require absent capabilities. |
| 02 | [FTestDynamicRHI](../../../../Engine/Tests/Native/RHITests/Private/RHIInitializationTests.cpp#L95) | Retain the lifecycle probe. Keep backend selection and execution-mode parsing device-free. RHIInitWithBackendForTests must own the backend, observe thread affinity, publish only in Init and clear on shutdown. A real device cannot expose the same internal callbacks. |
| 03 | [FRDGAllocationTestRHI](../../../../Engine/Tests/Native/EngineTests/Private/RDGAllocationTestRHI.h) | Remove it from family-layout policy if possible. Keep accounting for the pool and zero-allocation checks. Do not replace its 640 MiB pressure workloads with physical allocations. |
| 04 | [FGPUSceneTestRHI](../../../../Engine/Tests/Native/EngineTests/Private/GPUSceneTests.cpp#L183) | Split value and recording tests away. Retain delayed device shader creation, controlled pending readers, payload snapshots and independent queue observations. Reuse 01 for capability setup only after verifying limits and teardown order. |
| 05 | [FMaterialPSOTestRHI](../../../../Engine/Tests/Native/EngineTests/Private/PSOPrecacheTests.cpp#L29) | Remove from data validation and direct cache tests. Retain a narrow cache owner for manager tests that resolve the global cache. Keep explicit failures on bypass of the injected compiler. Do not merge those failures with a successful fake PSO factory. |
| 06 | [FViewportTestRHI](../../../../Engine/Tests/Native/EngineTests/Private/Viewport/SceneViewportResourceTests.cpp#L58) | Move receipt-only checks to CPU. Keep deterministic refusal, resize callbacks, presentation failure, render-thread creation and no-idle checks. Preserve startup and teardown fences. A window test still requires a desktop where declared. |

### Command lists and queue topology

Source locations below refer to [RHICommandListTests.cpp](../../../../Engine/Tests/Native/RHITests/Private/RHICommandListTests.cpp)
unless linked separately.

| ID | Device | Decision |
| --- | --- | --- |
| 07 | [FIndirectTestRHI](../../../../Engine/Tests/Native/RHITests/Private/RHICommandListTestSupport.h#L68) | Keep the eight-attachment profile. Stage 5 removed the unused support constructor option after checking inherited calls. Its Shutdown clears capabilities and its compute creation returns empty. The production default terminates, so substituting 01 blindly changes failures. |
| 08 | FParallelTestContext, 496 | Retain for parallel acquisition, child finalization, parent fallback and retained storage. Use the existing context-only path for unsupported replay. |
| 09 | FContext, 617 | Keep the primary versus child translation matrix and ordered batch submission local. A single physical queue cannot force all combinations. |
| 10 | FParentOnlyRHI, 937 | Removed in Stage 6. ID 09 already rejects the same binding and now verifies both ordinary fallback and independent-child rejection. |
| 11 | FContext, 1254 | Keep worker finalization gates and child release counts. Immediate completion would erase the ordering regression. |
| 12 | FSubmission, 1359 | Keep the release count observed at draw time. Move to a recorder only if the submitting owner still observes the same release boundary. |
| 13 | FOwner, 2865 | Merge its queue data with 14's replacement. Keep the owner returning itself as default context and its independent versus shared queue comparison. |
| 14 | FQueueRHI, 2920 | Removed in Stage 5. Both queue-switch users now pass queue descriptions to 07. Preserve separate graphics and secondary recording contexts. |
| 15 | FOwner, 3504 | Retain primary thread affinity, replay storage attachment and copied offsets. Do not combine with the unrelated owner at 2865. |

### Pipeline cache and render graph

| ID | Device | Decision |
| --- | --- | --- |
| 16 | [FPipelineCacheTestRHI](../../../../Engine/Tests/Native/RHITests/Private/RHIPipelineCacheTests.cpp#L23) | Keep for global precache entry points, native creation counts and blocked compilation. Key equality and canonicalization already have device-free tests. Avoid adding device setup to them. |
| 17 | FScopedPipelineCacheRHI, 70 | Keep the small lexical guard for now. Moving the guard into 16 would also install devices owned by initialization tests. Delete only if no scoped callers remain. |
| 18 | FOwner, 382 | Keep worker command context acquisition, pipeline dependencies and blocked finalization in the same submission. |
| 19 | FExitTestRHI, 510 | Retain the shutdown observer under real lifecycle injection. It checks submitted draws complete before device shutdown. |
| 20 | [FSplitBarrierTestRHI](../../../../Engine/Tests/Native/RenderCoreTests/Private/RDGTests.cpp#L417) | Removed in Stage 5. Four direct uses and two subclasses now pass explicit queue descriptions to 01. Keep the RDG-specific topology builder local. |
| 21 | FRecordingOrderRHI, 3652 | Rebase on 01 with the split topology from 20. Retain the two-recorder rendezvous before transition creation. |
| 22 | FTestRHI, 6132 | Rebase on 01 with explicit submission topology. Keep captured buffer ranges and release/acquire identity. Hardware readback alone cannot show exact transfer declarations. |

Context-only objects such as FRecordingCommandContext, FBarrierRecordingContext,
FGPUSceneRecordingContext, FInitializationCommandContext and
[FVisibilityReadbackContext](../../../../Engine/Tests/Native/EngineTests/Private/MeshReadbackTestSupport.h)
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
[RendererRDGAllocator.cpp](../../../../Engine/Source/Runtime/Renderer/Private/Renderers/RendererRDGAllocator.cpp)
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

[FRHIPipelineStateCache](../../../../Engine/Source/Runtime/RHI/Public/PipelineStateCache.h#L64)
accepts capabilities and an injected compiler directly. Pilot this for
FullPSOValidationDistinguishesMissLateHitAndFailureWithProvenance and
ValidationCompactsRepeatedSuccessfulCanceledAndConcurrentAttempts when
PSO_PRECACHING_VALIDATE is enabled. Keep the gate and real cache state
transitions. Prove the tests run without changing GDynamicRHI. A disabled
validation build does not verify them.

[PSOPrecacheMaterial.cpp](../../../../Engine/Source/Runtime/Engine/Private/PSOPrecacheMaterial.cpp#L242)
uses the global precache functions. [PipelineStateCache.cpp](../../../../Engine/Source/Runtime/RHI/Private/PipelineStateCache.cpp#L202)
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

Follow [test selection](../../../Agents/Testing.md) and [build guidance](../../../Agents/BuildAndRun.md).
Use [quality rules](../../../Development/Standards/CodeQuality.md#test-observable-behavior)
to decide which layer owns a check. Coordinate overlapping fixture edits
with [Native Test Maintainability](../../NativeTestMaintainability.md).

### Stage 0: Establish runtime baselines and audit bypasses

- [x] Record discovered selectors, results, skips and device dependencies for
  RHICommandListTests, RHIInitializationTests, RenderContractTests,
  RendererRDGAllocatorTests, RendererSceneContractTests and ViewportTests.
  Include RHIResourceTransitionValidationTests, RHITransferValidationTests
  and affected Vulkan and Metal integrations. Identify external filters.
- [x] Map factory callers, overrides, native casts and direct context entry
  points across every project in Durin.dworkspace. Classify each of the 58
  methods as checked or forwarded. Record serial, async and child support
  per backend. Capture a repeatable editor scene and thumbnail baseline
  with output, diagnostics, frame CPU time and allocations in both modes.

Baseline at `5855cc432` on Win64-Debug-DurinEditor. The eight CPU targets
above plus RHIThreadTests, RHIPipelineCreationTests, RHIResourceViewValidationTests,
VulkanRHIIntegrationTests and ThumbnailVulkanTests passed 1,062 cases in
each of two processes per target (default and DURIN_RHI_VALIDATION=off).
No skips or external case filters were used. Compare the sorted discovery
lists and logs in Build/NativeAudit/ctxBefore and ctxBaseOff (.json and .log).
The two GPU targets require Vulkan. Metal is unavailable on Windows.

A temporary timing probe measured Sandbox default scene ticks 31–130
of a 135-tick editor run after warming the cache. Mean TickPostEventFrame
elapsed time excluding platform wait was 11.57 ms enabled and 11.14 ms
disabled. Both had zero new RHI memory allocations in the sample. This
includes host waits inside the frame and excludes CPU heap allocations.
These Debug observations are smoke checks, not timing qualification.

The architecture table above records the bypass audit. No Sandbox override
was found. Stage 1 forwards all 58 operations with existing checks intact,
normalizing the queue result. Vulkan provides serial, queue, independent
and child contexts. Metal inherits serial queue selection and does not
advertise independent or child translation. Explicit executors and Vulkan
mapped writes and test access require adaptation outside the four factories.

### Stage 1: Install the context and prove transparent forwarding

- [x] Implement the four factory boundaries, borrowed and owned links,
  queue normalization, pipeline propagation, override routing, native
  unwrapping and destruction. Preserve existing validation during forwarding.
  Migrate every consumer. Validate affected engine and application builds
  and test targets, including explicit recording fixtures.
- [x] Trace one command through each supported route. Prove outer identity,
  one forwarding call, preserved return values and native identity at casts.
  Exercise inline and threaded execution, parallel children, cancellation,
  viewport and shutdown. Test same-queue and independent queue selection.
  A backend without parallel support must keep its capability result.
- [x] Compare the Stage 0 workload with validation on and off in separate
  processes. Reject output differences, duplicate submission, additional
  disabled-path allocations or lost optional operations before moving rules.

Win64-Debug-DurinEditor at `ae16746a2` plus this stage's code. The
[context implementation](../../../../Engine/Source/Runtime/RHI/Private/RHIValidationContext.cpp)
forwards all 58 methods. A declaration and call comparison checked every
method name and argument order. SerialListsUseDeviceContextsAcrossPipelineChanges
now verifies outer identity, stable queue selection and matching pipeline
state. PrimaryAndChildUsesClaimAtHandoffAndRetainUntilRetirement verifies
Vulkan primary and child identity and cancellation before finalization in
both execution modes. Existing publication, ordering, viewport, readback
and thumbnail cases remained registered.

The same 13 targets passed all 1,062 cases with validation enabled and
disabled, with no reported skips. Both ctxAfter and ctxAfterOff inventories
match both Stage 0 inventories byte for byte. Receipts and CtxFrames.csv
are under Build/NativeAudit. The second warm sample measured 11.31 ms
enabled and 11.13 ms disabled with no new RHI memory allocations in either.
No timing acceptance claim. After removing the temporary probe, build all
and both 135-tick Sandbox runs passed. VulkanCreationQualificationTests
and VulkanQueueQualificationTests compiled only. Metal requires macOS.

### Stage 2: Validate copies and preserve barrier order

- [x] Implement the four copy paths in the wrapper. Separate Vulkan ownership
  from optional validation. Preserve mandatory preflight even when disabled.
  Use GraphicsPrimariesEncodeInterleavedBarriersAndCopiesInEitherOrder and
  PrimaryAndChildUsesClaimAtHandoffAndRetainUntilRetirement as ordering controls.
- [x] Run the copy faults and valid controls above on Vulkan.
  Include a bad final region, padding, adjacent mips, cancellation and
  reverse worker completion. Verify no partial publication. For deferred
  checks verify failure before native submission. Require a deliberate
  wrapper bypass to fail the new wiring test. Restore it before commit.
- [x] Remove duplicate inner validation emissions only for proven paths.
  Run RHITransferValidationTests and affected real targets. Keep Metal
  pending until tested on macOS. Never count an unsupported path as passed.

- [x] On macOS, run MetalRHIHeadlessTests with validation enabled and
  disabled. Check source and destination faults as well as valid readbacks
  on Metal. Keep this gate open until both modes have hardware evidence.

Win64-Debug-DurinEditor at `371f2dc20` plus this stage's code. The four
copy methods share the inner validation tracker. Five native Vulkan upload
and readback sites now re-enter the wrapper. Queue claims remain in Vulkan.
See the [copy contract](../../../Runtime/Rendering/RHI/RHIResourceViewsAndTransfers.md#portable-copy-contract).

The Stage 1 selection plus GPUSceneVulkanTests and MaterialSceneTexturesVulkanTests
passed 1,067 cases across 15 targets in each mode with no reported skips.
All 1,062 original selectors remain. The three additions are
CopyValidationPreflightsTheBatchBeforeCheckingAccess,
CopyValidationTracksExactUsesUntilOrderedReplay and
CopyChecksRunAtOrderedHandoffBeforeSubmission. The access-only negative
checks apply only when enabled. Bypassing the wrapper on the recording
fixture failed the ordered test with zero uses instead of ten. Restored
before both final runs. The Vulkan test rejects a bad second source or
destination at enqueue. Existing barrier-order and cancellation cases passed.
Local receipts are Build/NativeAudit/copyMutation.txt, copyFinal and
copyFinalOff (.log and .json). Build all and 135-tick Sandbox editor runs
in both modes passed. Vulkan creation and queue qualification compiled only.

#### Fixture adjustments and retirement candidates

No existing test requires a validation exemption or deletion.

| Tests | Adjustment and remaining reason to keep |
| --- | --- |
| PrimaryAndChildTranslationUseSeparateBackendCapabilities and OrdinaryPrimaryJobsCloseBeforeSerialBoundaries | Seed legal buffer states in the recorder. Preserve capability combinations, worker overlap and serial boundaries. |
| FrameReplayPreservesEventOrderAndThreadAffinity and CopyCommandsOwnBatchesAndReplayAllDirections | The recorder observes transitions without applying them. Supply the preconditions directly and retain thread, payload and lifetime assertions. |
| Metal buffer upload, pool drain and delayed GPU completion | Explicitly transition copy destinations and the compute output. Keep native object lifetime and completion evidence. |
| Metal texture round trips, row pitch, required formats, cube faces, array layers, volume mips and pitched volume readback | Supply explicit write and read transitions. Keep byte, layer and depth comparisons. Consolidate only repeated setup after macOS verification. |

### Stage 3: Validate passes, bindings, draws and dispatches

- [x] Exercise the old preview size at the reflection boundary. Verify
  cooked data and reload before changing metadata. Run affected shader
  and RenderCore tests and ThumbnailVulkanTests.
- [x] Apply the pass, binding, draw, dispatch and diagnostics gates above.
  Compare editor and GPU workloads against Stage 0. Include validation
  on and off, inline and threaded replay and independent native debug
  settings. Report measured cost and any remaining direct native paths.
- [x] Document any device-only gap before considering FValidationRHI.

#### Stage 3 evidence and remaining boundaries

Win64-Debug-DurinEditor at b6582f16e plus this stage's code. The compiled
and shared payloads already preserve ConstantBufferSize. Existing round
trips now compare nonzero sizes, including a 64-byte cooked View. No cache
or pipeline layout format change. Validation retains the minimum separately
from array length on FRHIShader. The execution context checks the resolved
parameter batch before native writes, including direct RHI callers.

- Restoring the old 48-byte input locally stopped TextureCubePreviewDisplay
  at View, set 1, binding 5, required 64 and provided 48. Omitting the color
  transition stopped BeginRenderPass in DeferredVersions at mip 0, layer 0,
  expected 256 and tracked 0 on pipeline 1. Both mutations were reverted.
  The original pixel and binding-version checks passed.
- Sandbox exposed a second mismatch in Scene.EditorAssistance. Slang aligned
  float3 after AlphaScale to byte 16, making IconStyle 32 bytes. Icon and
  line shaders now share a 16-byte scalar layout checked against the CPU
  size. EditorGridVulkanTests exercises the overlay.
- Default and physical queue wrappers link on acquisition. The five Vulkan
  staging and readback copies only query GetHighestLevelContext. Owned
  contexts link at acquisition and detach before native finalization.
  Parallel children inherit the pass name and target layout. Operation and
  pass survive ordered access replay. Indirect reads use the exact ABI size.
- Attachment resolution, descriptor completeness, partial updates, cache
  hits and stream backing selection stay with the native encoder. Vulkan
  still handles queue ownership and pipelines inherited across passes.
  Metal checks effective views, buffers and direct streams at consumption.
  Logical uniform allocations have no independent tracked buffer on Metal.
  Graphics writable storage needs RDG access information. GPU-selected
  indices and indirect counts do not supply exact CPU byte ranges.
- Direct Vulkan command-buffer integration, native staging barriers and raw
  API tests remain outside public command interception. Device creation and
  allocator aliasing retain their existing owners. No new device-only gap
  justifies FValidationRHI.

All 1,067 Stage 2 selectors remain. The same 15 targets now have 1,069
cases, adding ReflectedUniformMinimumUsesTheBoundRange and
ValidationReportsThePassAtExecution. The RDG indirect recorder applies
the barriers it observes. Metal fixtures declare compute and argument
transitions. No test was retired. With shader, reload, post-process,
Metal binding plan and editor grid coverage, 25 targets passed 1,246 cases
per mode without skips, including inline and threaded Vulkan, independent
native validation settings and shared and separate queue selection in the
recorder. Separate physical queue availability remains hardware dependent.

Build all and 135-tick Sandbox runs passed with validation on and off.
Two warm samples using the Stage 0 probe measured 10.97 and 11.88 ms
enabled, 12.85 and 14.87 ms disabled, zero new RHI memory allocations
in each. Variance exceeds the Stage 0 difference. These observations
cannot establish a speedup or a stable validation cost. The probe was
removed before final build and smoke checks. Local receipts are under
Build/NativeAudit (s3Fault, s3Omit, s3Probe0, Stage3Frames.csv,
s3Verified and s3VerifiedOff). Metal execution remains a separate gate.

### Stage 3.5: Separate RHI validation from general checks

- [x] Compile optional validation independently of DO_CHECK. Keep ordinary
  assertions, mandatory legality, ownership and native diagnostics independent.
- [x] Centralize linking, error reporting and binding layout checks. Preserve
  ordering at native barriers, cancellation and finalization.
- [x] Compare the Stage 3 inventory with validation enabled, disabled at
  startup and compiled out. Verify editor and native GPU paths.

#### Stage 3.5 evidence and decisions

Win64-Debug-DurinEditor at a4dc4d6b9 plus this stage's code. Follow UE 5.8
Core/Public/Misc/Build.h and RHI/Public/RHIValidationContext.h for the
independent compile policy and context linkage. Durin keeps the default in
RHIDefinitions.h, scoped to RHI consumers. Apply any override to every
consumer. Debug and Release still default on, Shipping defaults off and
DURIN_RHI_VALIDATION=off remains a process-start opt-out. Vulkan diagnostics
and ordinary assertions are separate.

- LinkToContext and UnlinkFromContext cover borrowed and owned encoders,
  cancellation and finalization. GetHighestLevelContext only follows an
  existing link. Keep the tracker on the encoder because the backend drains
  it after unwrapping. Ordered validation replay precedes ownership commit.
  Compiling out the validation operations preserves ownership and barriers.
- The validation context retains immutable graphics and compute layouts.
  Parameter preflight checks stage, binding type, arrays and reflected
  ranges. Native snapshots still determine completeness and actual access.
  RHI_VALIDATION_CHECK and RHI_VALIDATION_CHECKF route failures through
  ReportValidationFailure with source location and fatal assertion behavior.
- Keep the existing factories and single context type until a device-only
  rule or a distinct compute contract requires a separate wrapper. Revisit
  native snapshot sharing before duplicating descriptor state.

The 25 Stage 3 targets retained all 1,246 selectors and added
ParameterValidationFollowsTheBoundPipelineLayout. Each of three runs passed
1,247 cases with zero reported skips. Validation-only assertions execute
only when that capability is active. The compiled-out run temporarily
forced ENABLE_RHI_VALIDATION to zero with a compile assertion that DO_CHECK
remained enabled. Restored defaults for the enabled and runtime-off runs.
The RHI DLL exports for resource validation state and operation replay
disappeared in the stripped build. Both builds retained default context
acquisition and passed build all and 135-tick Sandbox smoke checks.
Vulkan creation and queue qualification targets were compiled only. Metal
requires separate macOS validation. Compare Build/NativeAudit/s35Stripped,
s35On and s35Off (.json and .log) and the s35CutExports and s35OnExports
tables locally.

### Stage 3.6: Centralize validation activation in RHI

- [x] Keep the startup policy in RHI. Use the linked context for native
  diagnostics and allocate deferred tracking only when linking an encoder.
- [x] Publish initial access, renames and CPU or staging writes through the
  same range update as transition commits. Preserve native ownership checks
  and DO_CHECK fallbacks without an associated wrapper.
- [x] Compare enabled, startup-off and compiled-out coverage with Stage 3.5.

#### Stage 3.6 evidence and decisions

UE 5.8 RHI/Private/RHIValidation.cpp links acquired encoders and
RHI/Public/RHIValidationContext.h installs the wrapping context and tracker
together. Durin keeps its process-start choice and uses the wrapper link for
command checks. Serial checks replay immediately. Deferred Vulkan trackers
are allocated on link and remain with the native encoder for finalization
after unlink. The ordered copy test also checks allocation with validation
on and off. Native queue claims and shader identity checks remain mandatory.

Direct IsEnabled calls in VulkanRHI fell from 19 to zero and in MetalRHI
from six to zero. RHI retains activation checks for context acquisition and
finalization, shader metadata, range state, split transitions and publication.
SetAccess covers writes that can precede any encoder. No live toggle or
additional device wrapper is required.

Win64-Debug-DurinEditor passed the same 1,247 selectors across 25 targets
as Stage 3.5 in all three modes, with no skips. Compare Build/NativeAudit/
s36On, s36Off and s36Stripped (.json and .log) against s35 locally.
The temporary compiled-out override asserted DO_CHECK and was removed
before the default runs. Both builds passed build all and compiled the
Vulkan creation and queue qualification targets without running those
suites. Sandbox passed 135 ticks in each mode. Metal requires macOS.

### Stage 4: Move portable cases and remove incidental devices

- [x] Map the five Vulkan cases above, update filters and compare discovery
  and results. Verify the portable cases need no device and that deliberate
  interval, aspect and read-mask faults still fail. Keep native mappings.
  Apply the retirement criteria to existing validation cases.

- [x] Pilot the first three value cases above. Verify no installed device
  in isolation and no leaked state in their whole targets. Record any name
  changes and compare negative input assertions before continuing.
- [x] Try the four remaining scene and recording candidates, then the two
  validation cache cases. Record each retained dependency with a call site.
  Exercise the validation-enabled cases and distinguish a skipped configuration.
- [x] Run RendererSceneContractTests and affected consumers. Keep 03's
  zero-creation check and run RendererRDGAllocatorTests if its helper changes.
  Retain 05's bypass failures and verify failed, canceled and pending results.

#### Stage 4 evidence and decisions

The five rows in Validation test disposition map to
FRHIResourceTransitionValidationTests. Case names are unchanged except for
DualUseTextureBindingRequiresExactTrackedRange. The final two Vulkan
selectors retain their descriptor layouts, depth layout and native access
bits. No active external filters referenced the moved names.

Nine cases now run without installing a device. Each passed in isolation
with a null GDynamicRHI. The three parallel cases still use rendering
thread and task support. The two PSO validation cases ran with validation
enabled and use FRHIPipelineStateCache directly with the injected compiler.

| Original suite | New suite or unchanged selector | Removed installations |
| --- | --- | --- |
| FGPUSceneTests | FPrimitiveUniformParameterTests for packing and FParallelRecordingTests for all three recording groups, same case names | 4 |
| FSceneViewportResourceTests | FSceneViewportReceiptTests.PresentationFailureIsScopedToTheRequestedCurrentGeneration | 1 |
| FRendererSceneContractTests | FamilyPipelineStateCapturesOutputLayoutAndGraphPolicy, same selector | 1 |
| FPSOPrecacheTests | Same data validation and two cache selectors listed above | 6 |

All four device classes retain callers. RendererSceneContractTests.cpp
checks RHI.Creates in SceneRenderAuthorsIntoCallerGraphBeforeAllocation
(03). GPUSceneTests.cpp checks ShaderCreationCount around mesh pipeline
construction (04). PSOPrecacheMaterial.cpp calls global precache entry
points that resolve GDynamicRHI in PipelineStateCache.cpp (05). Keep both
unexpected native creation failures. SceneViewportResourceTests.cpp
observes resize, GPU idle and render-thread creation callbacks (06).
The allocator helper is unchanged. Queue-only class removals remain in Stage 5.

Fault checks temporarily disabled interval coalescing, leaked depth writes
to stencil, relaxed read masks and admitted invalid index reads. All five
portable cases failed on the corresponding assertions and passed with
the implementation restored. The merged command-list case observes
reference retention and release on cancellation, single drain, rejection
before legal access, successful replay and unchanged publication. Disabling
buffer split rejection made its death test fail on source region zero
at offset 16 with size 16. Restoring rejection passed. Keep the separate
async pipeline and publication matrix because this copy runs on graphics.

Win64-Debug-DurinEditor discovery changed from 680 to 681 cases across
the five affected targets. RHICommandListTests moved from 202 to 201,
RHIResourceTransitionValidationTests from 10 to 15 and
VulkanRHIIntegrationTests from 124 to 121. RendererSceneContractTests
and ViewportTests held at 165 and 179. All previous cases were mapped.
Enabled and startup-off runs passed with zero skips. Compare local
Build/NativeAudit/s36On, s4OnRetry and s4Off. The first combined run
reported a Vulkan integration access violation after an RHI thread exit.
It did not recur on the combined rerun or two further standalone enabled
Vulkan runs. The cause remains unknown.

### Stage 5: Consolidate queue descriptions

- [x] Migrate 13, 14 and 20–22 as one change. Delete 14 and 20 only when all
  consumers have moved. Remove unused indirect support options after checking
  constructor calls. Keep the unsupported and single-queue paths explicit.
- [x] Validate RHICommandListTests and RenderContractTests. Confirm same
  and independent queues, rejection, worker order, transfer ranges and
  submission identity. Recheck all other stub consumers if the header changes.

#### Stage 5 evidence and decisions

FStubDynamicRHI owns an immutable FRHIQueueCapabilities value. An omitted
description preserves the empty queue list, shared graphics and compute
ID zero and no split barriers. FIndirectTestRHI still sets the eight-target
limit, clears capabilities on shutdown and returns empty compute pipelines.
Engine and Sandbox searches found no callers disabling indirect support.

CommandListQueues selects shared or separate compute routing without adding
submission queues. RDG uses SplitBarrierQueues for split-only tests and
SubmissionQueues for explicit graphics and optional compute submissions.
Ownership domains remain zero. IDs 13, 21 and 22 keep their default context,
worker rendezvous and transfer observations. No replacement device class
or production API was added.

On Win64-Debug-DurinEditor all 201 RHICommandListTests and 298
RenderContractTests passed with validation enabled and disabled at startup.
The selector sets match Stage 4 and Stage 3.6 respectively. No tests were
skipped. Compare Build/NativeAudit/s5On and s5Off locally.

#### Vulkan access violation follow-up

The Stage 4 log ends at RHI thread exit after device eight. In the recorded
test order this follows TimingQueryPoolGrowsOnDemandAndReusesReleasedSlots
and precedes the next logged device initialization. The trace is emitted
before join returns. RHIExit still has to release the cache, flush resources
and shut down Vulkan. The log cannot identify which operation failed.
The earlier invalid validation setting comes from the deliberate auto
input in OptionalDiagnosticsFollowValidationPolicy.

The diagnostics suite passed 12 repetitions and a further 35 with CDB
attached during the run (350 device initializations in the latter run).
Both reruns of the original five-target combination passed all 681 cases,
including one with CDB attached to the Vulkan process. See local
Build/NativeAudit/s5Stress.log, s5Combined.log and s5Parallel.log.
No crash dump or faulting stack was available for the original failure.

On a GTX 1060 6 GB with driver 582.66, repeat the diagnostics selectors
TimingQueryPoolGrowsOnDemandAndReusesReleasedSlots and
DisabledValidationPreservesCapabilitiesAndOptionalRegionsAcrossModes
in the same Win64 Debug process with GTEST_REPEAT and attach CDB.
On iteration 144 a driver worker called address zero with a return
address in nvoglv64.dll (nearest export DrvValidateVersion + 0xdf88)
while the main thread was in vkDestroyDevice. The original Stage 4
failure has no stack for comparison.

A separate Vulkan loader probe reproduced the worker fault without Durin,
debug names, explicit layers or implicit layers. Each loop creates an
instance, a device with one graphics queue and a 128-slot timestamp query
pool, waits for device idle and destroys them in reverse order. A worker
faulted three bytes before the same return address during device creation.
An empty submission with a waited fence also failed. Keeping a separate
instance alive after physical device enumeration passed 800 iterations.

VulkanRHIIntegrationTests retains only that extra instance on Windows.
Each RHI still owns its instance, validation settings, device and teardown.
The test process now exercises final driver shutdown once at the end.
This workaround does not establish a fix inside the proprietary driver
or change production RHIExit. Local evidence is in Build/NativeAudit
(race1.dbg, raw6.txt, raw6f.txt and raw8.txt).

The final Win64 Debug build passed 210 paired iterations under CDB
(630 device initializations), the full 121-case integration target
(64 device initializations) and seven instance negotiation cases with
VK_DRIVER_FILES pointing at a missing manifest. No cases were skipped.

### Stage 6: Verify hardware boundaries and retire proven duplicates

- [x] For each proposed hardware move record the source assertion, destination
  selector and a failure it detects. Run affected real targets on the required
  backend. Keep the original until the replacement catches the same defect.
  Report missing hardware or unsupported paths without converting them to passes.
- [x] Reconcile all affected inventories against their baselines and reuse unchanged
  results. Report eliminated device installations, retained probes, removed
  classes and any new GPU requirement. Preserve lifecycle ordering, real
  qualification gates and application-host opt-in. Record the tested revision
  and remaining gaps. Defer any further shared base until remaining callers
  demonstrate identical semantics and a net maintenance benefit.

#### Stage 6 evidence and decisions

Tested on Win64-Debug-DurinEditor at `57f8b5eed` plus the Stage 6 test
changes. Production sources match that revision. All five Vulkan targets
ran before fault injection. They do not consume the command-list test
fixture. No CPU test gained a GPU requirement. The following comparisons
retain independent observations on both sides.

| CPU assertion retained | Passing Vulkan selector and observable fault | Why both remain |
| --- | --- | --- |
| GraphAliasingSharesOnePoolEntryAcrossExecutions checks allocation IDs, 64 active bytes and one creation | TransientBufferAliasingOwnsDistinctHandlesAndPreservesCopiedBytes and TransientImageAliasingPreservesPixelsAcrossGraphs detect corrupt copies and wrong backing reuse | Correct bytes can hide extra allocations or unsafe quarantine. |
| PhysicalQueueSelectionLowersEachResolvedHandoffOnce checks transfer ranges, release/acquire identity and the shared queue path | SameFamilyOwnershipReadbackMatchesWithSynchronization2 and DedicatedFamilyOwnershipReadbackMatchesWithLegacyBarriers detect lost bytes after handoff. Both reciprocal combinations also ran. | Correct readback cannot establish the exact declared ranges or number of transfers. |
| MaterialPSORequestsShareWorkWithoutSharingCancellation and MeshPassDefersDeviceShadersUntilPipelineConstruction check observer independence and creation counts | MaterialPSOPrecacheSharesNativeWorkAndRetiresChangedOwnersAndComponents detects lost request sharing or stale component coverage | Real compilation cannot force cancellation order or detect all early creation calls. |
| InstanceIdUploadsRetainPendingReadersAndSkipCulledWrites checks old bytes, two creations and exact upload size | ClassifiesResolvedSectionsAndRecomputesPerViewFacts checks prepared draw identity. StableInstancesMatchDynamicMaterialsAcrossPassesAndGPUGrouping detects pixel and GBuffer divergence. | A correct image does not establish pending-reader safety or upload cost. |
| PlayWindowFailureAndCloseLeaveEditorRegistered and CreationAndResizeRunAfterEarlierRenderUploads check failure recovery and rendering-thread callbacks | DetachedWindowUsesTheExistingDeviceAndLeavesPrimaryUsable detects admission before registration and damage to the primary viewport | The native window case cannot inject editor failure or prove callback order. |

No hardware case subsumed a complete CPU test. Two overlapping CPU
registrations were retired after checking the following replacements.

| Removed FRHICommandListTests selector | Replacement and fault evidence |
| --- | --- |
| IndependentChildRejectsParentOnlyBindingsDuringRecording | FScheduledCommandListTests.PrimaryAndChildTranslationUseSeparateBackendCapabilities uses the same empty fragment batch with both capabilities disabled. Ordinary recording loses eligibility. Removing the independent recording requirement made the death check fail at SetPreparedShaderParameters. This removes FParentOnlyRHI and its scoped installation. |
| ValidationUseRequiresExecutingPipelineAndPublicationRequiresExactMask | FRHICommandListTests.SerialListsUseDeviceContextsAcrossPipelineChanges uses the linked native context after async replay. Forcing graphics in the operation validator missed both buffer and texture rejections. Shared access succeeds. FRHICommandListTests.PublicationRequiresMatchingPipelinesOnEveryRange independently rejects publishing shared access as async-only. Allowing a subset missed that rejection. |

Temporary faults were removed before final verification. The three
replacement selectors passed in isolation and the whole RHICommandListTests
target passed 199 cases with validation on and 199 with it off. Only the
enabled run exercises the optional rejections. The remaining selector
set matches Stage 5 exactly after subtracting the two rows above.

Stage 0's 13 targets went from 1,062 to 1,067 registrations. Command list
197 to 199, portable transitions 10 to 15 and Vulkan integration 123 to
121 account for the difference. Stage 4 records earlier moves. Reuse
s36On, s4OnRetry and s5On for unchanged CPU targets. Compare local
Build/NativeAudit/s6Gpu, s6FinalFault, s6Restored, s6On and s6Off.
The Vulkan run passed 180 cases with no skips across VulkanRHIIntegrationTests
(121), ThumbnailVulkanTests (25), MeshPSOPrecacheVulkanTests (7),
StaticMeshRenderPreparationVulkanTests (14) and MaterialRenderingVulkanTests
(13). Hardware qualification and application-host opt-in remain separate.

Across Stages 4 to 6 the inventory went from 22 device classes to 19
(six direct and 13 indirect). IDs 10, 14 and 20 were removed. Stage 4
eliminated 12 device installations and Stage 6 removed one more per full
suite run. The remaining lifecycle, scheduler, allocation, failure and
submission probes retain the distinct observations in the inventory.
No additional shared base is justified.

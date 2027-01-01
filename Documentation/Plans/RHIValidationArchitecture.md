# RHI Validation Architecture Plan

Summary: Move RHI validation into a UE-style device and context decorator with ordered resource operations, submission replay and queue synchronization across Vulkan and Metal.

Last reviewed: 2027-01-01

Status: Active
Completed:

## Current Status

Stage 8 passed Win64 acceptance at `085966766` on 2026-12-28.
Final exit awaits native Metal binding and replay checks on the updated
shader inputs. No further CPU timing run is required under the Stage 8C waiver.

On a GTX 1060 6GB with Vulkan 1.4.312, the following complete targets
passed without skips. Reports and case logs use
`Build/Stage8Final{onDebug,offDebug,onGame}.{xml,cases.log}`.

- Win64-Debug-DurinEditor passed 833 cases in each of two separate runs
  with `DURIN_RHI_VALIDATION=on` and `off`. RHIThreadTests (13),
  RHIInitializationTests (11), RenderContractTests (282), RHICommandListTests
  (249) and VulkanRHIIntegrationTests (178) covered the producer capture
  fix and native submission. VulkanQueueQualificationTests (15),
  RHIResourceTransitionValidationTests (17), RHIResourceViewValidationTests
  (15), RHITransferValidationTests (11), RHIPipelineCreationTests (32) and
  RendererRDGAllocatorTests (10) covered queue, resource and binding changes.
  Validation-only assertions run in the enabled process.
- Win64-Shipping-DurinGame passed 317 cases with validation requested on.
  RHICommandListTests, RHIInitializationTests, RHIResourceTransitionValidationTests,
  RHITransferValidationTests, RendererSceneTests (Vulkan), SandboxGameplayTests
  and MetalBindingPlanTests exercised the compiled-out build. All 1,022
  configuration-bearing commands selected Shipping with no validation override.
  The RHI DLL lacked the switch, FValidationRHI, FValidationContext,
  FValidationCommandBatch and invalid uniform range strings found in Debug.

The [Stage 7J results](Archive/2026-12/MetalRHIArchitectureAlignment.md#stage-7j-evidence)
cover native signal publication and retirement. The
[macOS Stage 4 run](MacOSVulkanRetirement.md#stage-4-evidence) covers the
context vtable change. Since `0d7cac84a`, the Metal translator, shader format,
shared binding layout and native fixtures have changed. The fixtures now
build explicit stage descriptors. Windows layout checks cannot exercise
Metal remaps or native draw and dispatch. Share the next run with
[shader qualification](UE58ShaderParameterArchitecture.md#stage-5-evidence).

### Earlier platform runs

[Stage 8F](#stage-8f-use-whole-buffer-barriers) passed on Windows on 2026-12-24.
On 2026-12-26 the macOS RHI matrix passed at `52346a61e` plus the queue
and lifecycle test changes below.

- On Apple M4, macOS 27.0.1, `MacOS-arm64-Debug-DurinEditor`, the `all`
  build passed. GPU tests ran outside the sandbox. Reports and logs use
  `Build/ValidationMac8-{all,on,off,isolated-on,isolated-off}.*`.
- Separate `DURIN_RHI_VALIDATION=on` and `off` runs passed the same 16
  complete targets (names omit Tests): RHICommandList, RHIInitialization,
  RHIResourceTransitionValidation, RHITransferValidation, RHIResourceViewValidation,
  RHIThread, RHIPipelineCreation, RenderContract, RendererRDGAllocator,
  RendererSceneContract, SandboxGameplay, MetalRHIHeadless, MetalBindingPlan,
  MetalSceneQualification, MetalSkyLighting and MetalCookedScenePreparation.
- Metal exercised inline and threaded execution, transfer and transition
  checks, draw and compute readbacks, delayed release, shutdown and restart,
  CAMetalLayer presentation and resize. The single queue maps async compute
  to graphics. Metal advertises neither independent compute nor parallel
  translation or parallel render passes. Vulkan comparison cases do not
  qualify those paths on Metal.
- The additional full ViewportTests target failed in both runs (252 passed,
  15 failed, five opt-in skips each). The same failures involved the FPS
  label hit test, Play World command routing and 13 outliner cases. Track
  these separately from RHI acceptance. The ten viewport fence, presentation,
  resize, redraw and teardown cases passed in isolation in each mode.
  The isolated XML reports list the exact selections.
- A moved-from libc++ callable retained the producer's capture past synchronous
  completion. EnqueueAfter now explicitly empties the producer work item.
  Lifecycle death tests re-execute the test process so thread registration
  and active render workers exist in the child. The original diagnostics
  and capture destruction assertions passed without relaxing their checks.

Tested [UAV write decay](../Runtime/Rendering/RHI/RHIResourceTransitions.md#uav-write-decay)
on `bca0f8459` plus the UAV changes on GTX 1060 6GB, Vulkan 1.4.312.
The first Vulkan run caught a repeated dispatch writing mip 0 without a
barrier. Repaired the direct command producers. Reports and logs use
`Build/UAV<run>.{xml,cases.log}`.

| Run | Preset and selection | Result |
| --- | --- | --- |
| On, Off | Win64-Debug-DurinEditor, RHICommandListTests, RHIResourceTransitionValidationTests, RenderContractTests, VulkanRHIIntegrationTests, VulkanQueueQualificationTests, GPUSceneVulkanTests and RendererSceneVulkanTests | 740 passes per mode. Negative validation cases require On. |
| Binding | Same Debug preset, validation on, VulkanCreationQualificationTests.BindingUpdateAndSubmission with `DURIN_BINDING_SHORT=1` | Direct and indirect pixel checks passed. No timing decision. |
| Shipping | Win64-Shipping-DurinGame, validation requested on, RHICommandListTests, RHIResourceTransitionValidationTests and RendererSceneVulkanTests | 260 passes. The RHI DLL omitted the UAV operation, error text and runtime switch markers present in Debug. |

Stage 8D completed the [contract and public API review](../Runtime/Rendering/RHI/RHIPublicAPIStability.md#validation-boundary)
on 2026-12-24.

Reviewed Engine and Sandbox source and tests at `472f44d68` plus this change.
No public signatures changed. The experimental pool commands used at that revision
were removed by the [RDG ownership cutover](RDGPooledResourceOwnership.md#stage-3-retire-pool-specific-rhi-validation). RDG declaration still uses the backend buffer-view
validator for descriptor checks before allocation. Neither Renderer nor
Sandbox depends on validation replay internals.

On Win64-Debug-DurinEditor, RenderContractTests (303) and
RendererRDGAllocatorTests (8) passed in separate validation-on and
validation-off runs using CPU fixtures. Logs and reports use
`Build/Validation8D{on,off}.{cases.log,xml}`. Native coverage remains
the Stage 8B Vulkan run. Metal received source review only.

Stage 8C closed on 2026-12-24. Windows output, allocation and drain checks
passed. The project owner accepted the [observed CPU variation](../Development/Build/RenderingPerformanceBaselineReceipt20261224.md#cpu-observations)
and waived further timing qualification for this stage.
See [earlier results](#earlier-validation-results) for Stage 6 queue replay
(741 passes per mode), Stage 7 and the Stage 8A audit.

Stage 8B (`a755c30e9`) passed `all` on both Win64 presets on a GTX 1060 6GB, Vulkan 1.4.312,
driver `0x91908000`. Logs use the prefix `Build/Validation8B`.

| Preset | Selection and result | Receipts |
| --- | --- | --- |
| Debug-DurinEditor | Stage 7's 20 targets plus SandboxGameplayTests in separate `DURIN_RHI_VALIDATION=on` and `off` processes. Each passed 1,197 cases. Only the opt-in Mona CPU timing case `CompareCameraRowBuilds` skipped. | `debugAll.log`, `final{On,Off}.{xml,cases.log}` |
| Shipping-DurinGame | RHICommandListTests, RHIInitializationTests, RHIResourceTransitionValidationTests, RHITransferValidationTests, RendererSceneVulkanTests and SandboxGameplayTests. All 294 cases passed with the environment requesting validation on. | `shippingAll.log`, `shipping.{xml,cases.log}` |

Both Debug runs passed 137 Vulkan integration and nine queue qualification
cases. Coverage includes copy, transitions, draw, compute, alias reuse,
parallel handoff, same-family and dedicated queues, both barrier encoders,
window presentation, swapchain recreation and repeated device lifetimes.

Executors previously constructed replay storage even without validation.
Only a bare external context with validation enabled now needs its own
scope. Shipping statically checks an empty scope and disabled switch.
All 971 compile commands declaring a Durin build configuration selected
Shipping without a validation override. The Shipping RHI DLL lacked the
14 selected tracker, queue and resource exports, five validation type markers and environment
switch present in Debug. Standalone CPU state algorithms remain available
under the [build contract](../Runtime/Rendering/RHI/RHIResourceTransitions.md).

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
| `Private/RHIValidation.cpp`, `FOperation::Replay`, `FOpQueueState::Execute`, `FTracker::SubmitValidationOps` | Share a replay cursor for logical roles on the same physical queue to preserve FIFO order. Keep native scheduling in the backend. |
| `../VulkanRHI/Private/VulkanBarriers.cpp`, `GetCurrentAllocation()`, `NeedsQueueFamilyOwnershipTransfers()` | Follow UE 5.8.2's whole-allocation buffer barrier and distinguish queue synchronization from queue-family transfer. Keep Durin's explicit handoff API. |

Durin uses one combined context and retains native owners through RAII.
Each cross-queue transition fence has one matching wait. Repeated CPU
observations of a GPU sync point cannot consume or replace that wait.
Whole-allocation alias handoffs validate both endpoints before committing
discard and acquisition together. See [queue replay](../Runtime/Rendering/RHI/RHICommandExecution.md#queue-dependency-validation)
and [transient ownership](../Runtime/Rendering/RHI/RHIResourceTransitions.md#transient-ownership-and-reuse).

Preserve native safety, thread affinity and [creation failure semantics](Archive/2026-12/RHICreationContractTightening.md)
in all modes. Explicit UAV overlap scopes have no Durin producer.
[Native Test RHI Consolidation](Archive/2026-12/NativeTestRHIConsolidation.md) and
[RHI Transition Architecture](Archive/2026-12/RHITransitionArchitecture.md) retain their
own macOS gates.

## Execution and evidence

Use the [build workflow](../Agents/BuildAndRun.md) and
[test selection and result reuse rules](../Agents/Testing.md#choose-execution).
For shared interfaces, search source and tests in every project in
`Durin.dworkspace` including Engine and Sandbox. Migrate consumers in the
same change and validate the owner and affected targets. Use the smallest
sufficient selection unless a gate below explicitly expands coverage.

For each gate record revision, configuration, target and case selection,
backend, validation mode, result and remaining exclusions in Current Status.
Keep raw logs under `Build/` or in CI. For failures verify the operation,
resource range, pipeline and available pass or shader context, plus the
absence of unintended state changes. Use isolated negative cases for terminal
diagnostics and value-level tests for recoverable state algorithms.

## Implementation Stages

### Stage 0: Establish the baseline and resolve integration decisions

- [x] Trace device, context, override, submission and teardown paths in Engine and Sandbox.
- [x] Classify immediate checks, ordered state changes and native invariants.
- [x] Assign backing identity, publication, ordering and drain ownership.
- [x] Capture valid outputs, failure diagnostics and cost budgets before timing.
- [x] **Exit** Map each bypass to an owner and record the baseline selection and exclusions.

#### Stage 0 audit at `7ee2a5e4e`

The following inventory reflects the Stage 8A audit of the original paths.
Sandbox adds no separate implementation. The full historical file and line
inventory is available in this plan at `c8856244e`.

#### Context lifetime and platform access

Device and executor scopes reuse one decorator per borrowed native context.
Independent encoders own their wrappers until sealing or cancellation.
Backend casts use `GetNativeRHI`. Parallel children inherit pass metadata
and keep separate mutable bindings. Base batches and children hold no
validation operations.

#### Validation responsibility and write inventory

| Owner | Responsibility |
| --- | --- |
| Command list | Check arguments before recording. Resolve Tracked and publish at execution. Capture outgoing backing before discard. Ordinary pool owners use standard access transitions and publication. |
| Validation decorator | Check effective graphics and compute state. Capture operation, pass, copy region and resource generation. Replay assertions, transitions, publication checks and lifetimes in submission order. |
| Vulkan | Seed private initial data. Report actual backing changes and mapped or staging writes. Route internal copies and barriers through the decorator. Preserve swapchain image generations, native pipeline metadata, undecorated input guards, descriptor safety, queue-family claims, transfers and alias barriers. |
| Metal | Seed private data and report internal transfer writes. Keep pipeline metadata, encoder checks, bound stream mask and native retention. The write-only stream mirror was removed. |
| Fixtures | Seed isolated state directly. Let the decorator replay transitions, including visibility readback. Test logical assertions separately from native ownership. |

#### Ordering and bypass decisions

Submit each ready prefix once, stop at gaps and append children in execution
order. Seal serial work at viewport, frame, queue and synchronous callback
boundaries. Vulkan internal submits and Metal standalone commits flush
preceding work. Opaque native work needs explicit RHI transitions for
visible changes. Only native completion permits retirement.

Report unresolved waits when a required dependency closure is sealed or
a complete idle or shutdown drain stalls. A poll, timeout or unrelated
allocation wait cannot establish deadlock. Cancel unpublished work and
release blocked validation references on teardown while preserving native
quarantine.

#### Baseline case matrix and budgets

These results describe the original Stage 0 runs. Stage 4.5 supersedes
the partial buffer transfer case with whole-backing handoffs. Diagnostic fragments
are existing assertion matchers or error returns. Validation-only branches
are conditional. A passing disabled test does not imply it executed them.

| Workload | Valid result | Rejection or diagnostic |
| --- | --- | --- |
| Copy | `PublicCopyMatrixPreservesExactBytes` preserves bytes across directions. | `CopyChecksRunAtOrderedHandoffBeforeSubmission` matches `Copy source region 1` and `Copy destination region 1`. |
| Draw | `DynamicOffsetsReuseSparseArrayDescriptorsAndSelectCorrectPixels` checks pixel selection. | `ValidationReportsThePassAtExecution` matches `incompatible render targets pass=InvalidPass` and indirect offset 4, size 16. |
| Dispatch | `UniformBindingsCaptureVersionsAndStorageUsesExplicitBuffers` checks inline and threaded draw and compute output. RGBA pixels are (10,30,50,255) twice, (20,30,50,255), (20,40,50,255). | `IndirectArgumentABIAndValidationAreExact` checks 12-byte arguments and MisalignedOffset at 2. `SingleQueueRequiresGraphicsForCompute` matches `independent compute queue`. These cover argument and routing errors, not a missing compute binding at execution. |
| Parallel pass | `DescriptorSetsReuseCommonStateAcrossMaterialAndCompatiblePipelineChanges` checks secondary order via pixel readback and six native descriptor creations. `PrimaryAndChildUsesClaimAtHandoffAndRetainUntilRetirement` covers child lifetime. | `SubCommandListsRejectWrongPass` matches `ActiveRenderPass`. `SubCommandListsCannotBeSubmittedIndependently` rejects direct child admission. |
| Transfer | `SharedRHIQueueTransferRoundTripsOnSameFamily` and `SharedRHIQueueTransferRoundTripsOnDedicatedFamily` exercise producer and consumer paths. `RequiresExactAcquireAndPreservesUntransferredRanges` restores the full 64-byte range. | The latter rejects half of the 16-byte release, a wrong family or token and duplicate acquire. `RejectedMultiRangeReleaseIsTransactional` checks failure atomicity. |

**Stage 8C protocol (2026-12-24, before sampling).** Stage 0 captured no
timings. Changes to RDG, RHI and submission since then would confound a
historical comparison. Use the same current source and instrumented Release
[collection workload](../Development/Build/RenderingPerformanceBaseline.md#binding-update-and-submission-workload)
with Tracy off. A compiles validation out. B and C use the same validation
build in separate processes with validation off and on respectively.

Fix the Vulkan device, driver, inline RHI execution, serial mesh recording,
scene and one frame in flight. Per mode run three sets of 30 warm-ups and
120 samples. Compare the median of run medians and the median of run p95s
for recording and submission separately. B may exceed A by at most 5% at
median and 10% at p95. Require zero validation allocations in A and B,
two draws per sample and identical output. Only quiet exclusive runs
qualify. Preserve raw CSVs, logs, build flags and reports.

Report C versus B, validation replay time, operation size, peak operation
and range storage and retained references. Replace the unmeasured historical
25% growth limit with zero pending operations and no retained growth across
full drains. Keep allocation sampling separate from timed comparisons.

### Stage 1: Replace the resource identity and operation model

- [x] Pin resolved buffer generations and texture aspects, mips and layers through replay or cancellation.
- [x] Capture typed operations, immutable inputs and owned diagnostics.
- [x] Separate recording from replay with move-only lists and a single history writer.
- [x] **Exit** Verify rename, subresource isolation, cancellation, copied inputs and single consumption.

### Stage 2: Install the device and context decorators

- [x] Install `FValidationRHI` at device creation and preserve native results.
- [x] Keep native ownership with the device or recording slot.
- [x] Move recording, pass state and diagnostics to the decorator.
- [x] Scope executor overrides and external contexts to their owners.
- [x] **Exit** Verify repeated acquisition, pipeline switches, cancellation and device restart.

### Stage 3: Preserve order through finalization and submission

- [x] Seal before native finalize or reuse, including validation-only batches.
- [x] Submit ordered prefixes and serial tails through `FValidationSubmission`.
- [x] Isolate child state and append sealed operations in execution order.
- [x] **Exit** Verify reverse completion, gaps, cancellation, parent rejection and identical first failures.

### Stage 3.5: Track buffer access and pipeline state per whole resource

- [x] Track access and pipeline mask per resolved backing instead of byte intervals.
- [x] Audit partial transitions across RHI, RDG, renderer and backends.
- [x] Keep exact byte bounds for copies, mapped writes, uploads and readbacks.
- [x] **Exit** Verify shared state across disjoint views, rename isolation and serial and deferred replay.

### Stage 4: Move transitions and access publication into ordered replay

- [x] Replay assertions and full barriers together. Preflight every entry before mutation.
- [x] Track split conflicts by captured generation and retain command-list pairing checks.
- [x] Publish immediately for Tracked resolution and validate the captured snapshot in order.
- [x] **Exit** Check wrong prior state, overlapping splits, rejected batch tails and publication masks.

### Stage 4.5: Track Vulkan buffer ownership per backing and simplify same-family handoffs

- [x] Use one owner and at most one pending handoff per exclusive backing. Keep concurrent uniform pages and per-subresource texture ownership.
- [x] Reject partial buffer handoffs at creation across RDG, RHI and test callers.
- [x] Retain allocation offset and logical size across rename without widening to neighboring allocations.
- [x] Keep ordinary single-queue barriers and same-family cross-queue waits without family transfers.
- [x] Preflight cross-family release and acquire in both Vulkan barrier encoders, even with validation off.
- [x] **Exit** Verify pairing, transactional rejection, disjoint views, rename, independent mips and round-trip data on supported queues.

See [Vulkan state authority](../Runtime/Rendering/RHI/RHIResourceTransitions.md#vulkan-state-authority)
and [exact transition descriptors](../Runtime/Rendering/RHI/RHIResourceTransitions.md#exact-transition-descriptors).

### Stage 5: Centralize graphics, compute and transfer validation

- [x] Track pass scope, compatible PSO reuse, shader requirements, static
  slots, vertex and index streams and effective resource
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

See [draw and dispatch validation](../Runtime/Rendering/RHI/GraphicsStateAndBindings.md#validation-at-draw-and-dispatch).
Pass declarations supply raster storage access. GPU-selected counts limit
stream checks to the remaining range.

### Stage 6: Replay cross-queue dependencies

- [x] Replay ordered lists per physical queue. Capture signals at transition
  Begin and waits at End. Submission status reports failure independently.
  Match handoffs by buffer generation or texture subresource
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

Use the [transition queue contracts](Archive/2026-12/RHITransitionArchitecture.md#stage-9-align-queue-lifetime-and-transition-fence-validation).
Transition fences cannot certify retirement or alias reuse.

### Stage 8: Remove legacy paths and qualify the final architecture

- [x] Remove inner-context tracker storage, diagnostic backchannels,
  `bDeferValidation`, validation vectors on base batches and children,
  redundant wrapper helpers and common backend replay code. Audit remaining
  validation references in CommandList, Vulkan and Metal against Stage 0.
  Justify each required native event. Remove temporary migration hooks.
- [x] Validate affected Win64 RHI, RDG, renderer, platform and project consumers.
  Run an `all` build where the final shared device and context ABI change
  prevents bounded coverage. Select native tests independently by risk.
- [x] Run Win64 Vulkan integration with validation enabled
  and runtime-disabled in separate processes using identical valid workloads.
  Include headless copy, transition, draw, compute and lifetime coverage plus
  viewport presentation and restart where supported. Exercise parallel and
  queue paths on supporting devices and record capability-based exclusions.
- [x] Validate macOS consumers and repeat the same integration matrix on Metal.
- [x] Recheck RHIThreadTests, RHIInitializationTests, RenderContractTests and
  RHICommandListTests on Win64 Debug with validation on and off after the
  producer capture fix. Include VulkanRHIIntegrationTests for native submission
  and retirement. The change does not alter public headers or the device ABI.
- [ ] Recheck MetalRHIHeadlessTests, MetalTypedGraphicsTests and
  MetalCookedScenePreparationTests on MacOS-arm64-Debug-DurinEditor with
  validation on and off after the shader descriptor migration. Record
  native binding, draw, dispatch and replay results for the final inputs.
- [x] Follow UE `FSubresourceState::Assert` and `DecayResourceAccess` for
  UAV writes without overlap scopes. Check all bindings of one draw or
  dispatch before consuming write permission. Preserve barrier sources,
  require a barrier even for the same access, and test buffer generations,
  texture ranges, repeated bindings, disabled validation and Vulkan producers.
- [x] Build and smoke a configuration with validation compiled out across
  all participating Win64 modules to catch layout and linkage drift.
- [x] Compare A, B and C for output, operation storage and retained resources.
  Confirm zero decorator, validation queue and operation storage allocations
  when off and stable storage after repeated drains when on.
- [x] Review recording and submission against the [B/A budgets](#baseline-case-matrix-and-budgets).
  The submission median changed by +14.85% and −3.18% in opposite run
  orders. The owner accepted this uncertainty without a formal timing pass.
- [x] Update [execution](../Runtime/Rendering/RHI/RHICommandExecution.md),
  [transitions](../Runtime/Rendering/RHI/RHIResourceTransitions.md),
  [bindings](../Runtime/Rendering/RHI/GraphicsStateAndBindings.md),
  [transfers](../Runtime/Rendering/RHI/RHIResourceViewsAndTransfers.md) and
  [diagnostics](../Runtime/Rendering/RHI/RHIDiagnosticsAndConformance.md)
  where implemented contracts changed. Review the
  [public API boundary](../Runtime/Rendering/RHI/RHIPublicAPIStability.md).
- [ ] **Exit** Every Stage 0 path has one owner and passing evidence for
  the final relevant inputs. Valid outputs match, invalid operations fail
  at the intended boundary, and costs meet the recorded budgets except
  for the Stage 8C CPU waiver. Keep missing platform and hardware evidence
  open. Record accepted deviations from UE and their rationale before closing the plan.

#### Stage 8E: Simplify transition calls and validation internals

- [x] Follow UE 5.8's single-descriptor overload in `RHICommandList.h`.
  Both paths share admission checks. Only manual whole-resource transitions
  publish tracked access. Keep `Whole` for existing callers and batch spans.
- [x] Name submit and idle checks and keep each binding with its owner.
  UE's `FUAVTracker::DrawOrDispatch` deduplicates identical views. Durin
  retains `FUAVWrites` to check all views before access decays. Overlapping
  mips or different offsets in one buffer generation could otherwise report
  a missing barrier within a single draw or dispatch.
- [x] **Exit** Build Win64 Debug Editor and Shipping Game `all` for the
  shared headers. Exercise transition, binding and affected Vulkan consumers
  with validation on, off and compiled out. Leave Metal execution to macOS.

Tested `a4e295ab3` plus Stage 8E on 2026-12-24. Both Win64 `all` builds
passed. Local reports use `Build/Stage8E<run>.{xml,cases.log}`.

| Run | Coverage | Passed |
| --- | --- | --- |
| On, Off | Debug Editor, 20 targets including RHI, RDG, Vulkan, renderer, editor and Sandbox | 995 per mode |
| Binding | Debug Vulkan BindingUpdateAndSubmission, short pixel checks | 1 |
| Shipping | Shipping Game with validation requested on, both RHI suites, RenderContractTests, RendererSceneContractTests, RendererSceneVulkanTests and SandboxGameplayTests | 714 |

The Shipping RHI DLL omitted the validation switch, UAV operation and
diagnostic, submit flush and replay check markers present in Debug.
Five Debug and three Shipping qualification targets were compile-only.
Rechecked both contract suites after aligning PSO tests with their feature
guard, expecting unconditional RDG failures and comparing GPUScene ownership
after deferred releases. No runtime checks were relaxed.

#### Stage 8F: Use whole-buffer barriers

Follow UE's `VulkanBarriers.cpp` current allocation rule. A transition covers
one logical buffer on its current backing, including its base offset.

- [x] Remove byte-range buffer transitions from RHI and RDG without an
  adapter. Reject duplicate buffers and preserve texture subresources.
- [x] Migrate backends and consumers. Preserve byte bounds on views,
  transfers and readback slices. Check shared Vulkan backing and discard.
- [x] **Exit** Build Win64 Debug Editor and Shipping Game `all`, exercise
  RHI, RDG and Vulkan consumers with validation on, off and compiled out,
  and review Metal sources pending macOS integration.

Tested `f896750ae` plus Stage 8F on 2026-12-24. Local reports use
`Build/Stage8F<run>.{xml,cases.log}`. Both Win64 `all` builds passed.
Shipping omitted the validation switch, UAV and replay markers present in Debug.

| Run | Coverage | Passed |
| --- | --- | --- |
| On, Off | Both RHI suites, RenderContractTests, Vulkan integration and queue qualification, GPUScene, renderer scene, volumetric cloud scene and Sandbox gameplay | 760 per mode |
| Binding | Vulkan BindingUpdateAndSubmission with `DURIN_BINDING_SHORT=1` | 1 |
| Shipping | Both RHI suites, RenderContractTests, RendererSceneContractTests, RendererSceneVulkanTests and SandboxGameplayTests with validation requested on | 714 |

GPUScene checked partial copy, concurrent readback requests, cancellation
and surrounding bytes. The Vulkan burst uses 64 distinct buffers. A first
queue qualification run ended in an access violation with no matching crash
report. All nine cases passed in isolation and in both reruns. The cause
remains unknown. This stage makes no timing claim.

## Earlier validation results

Stage 8A landed in `c8856244e` on 2026-12-24. The [ownership audit](#stage-0-audit-at-7ee2a5e4e)
records the remaining backend events.

Tested `fefdbecac` plus the Stage 8A changes on Win64-Debug-DurinEditor.
Separate `DURIN_RHI_VALIDATION=on` and `off` runs each passed all ten
full targets below (CPU fixtures and Vulkan). Local receipts are
`Build/Validation8Aon3.log` and `Build/Validation8Aoff.log`.

```text
RHICommandListTests RHIResourceTransitionValidationTests
RHITransferValidationTests RHIInitializationTests
VulkanRHIIntegrationTests RendererSceneContractTests
RendererRDGAllocatorTests RendererResourceReloadVulkanTests
MaterialRenderingVulkanTests StaticMeshRenderPreparationVulkanTests
```

The shared readback fixture now leaves transition replay to the decorator.
Its additional consumers `DirectionalShadowBaselineVulkanTests` and
`DirectionalShadowPerformanceVulkanTests` built only
(`Build/Validation8Ashadows.log`). Metal received source review only.

### Stages 0 through 7

All runs used Win64-Debug-DurinEditor with CPU fixtures and Vulkan.
Each row reports passing results per process with validation enabled
(default through Stage 4) and runtime-disabled. Revisions identify the
base plus that stage's changes. Log patterns are relative to `Build/`.

| Stage | Base | Coverage per mode | Receipts |
| --- | --- | --- | --- |
| 0 | `7ee2a5e4e` with `3b38bfb9b` and `9881b6b3d` | 372 cases, 7 targets | `Stage0RHI{Enabled,Off}-7ee2a5e4e.log` |
| 1 | `cf7fa0cf9` + `99be18ce5` | 375 cases, 7 targets | `Stage1RHI{Enabled,Off}-cf7fa0cf9.log` |
| 2 | `99be18ce5` + `28992f0dc` | 1,050 cases, 12 targets | `Stage2RHI{Enabled,Off}-99be18ce5.log` |
| 3 | `28992f0dc` + `8855eaff4` | 1,078 cases, 14 targets | `Stage3RHIFinal{Enabled,Off}-28992f0dc.log` |
| 3.5 | `b9d374f13` | 10 targets | `Stage35Final{Enabled,Off}.log` |
| 4 | `b5ad57158` | Stage 3.5 selection | `Stage4Final{Enabled,Off}.log` |
| 4.5 | `6aca30c6b` | Stage 3.5 selection, 122 Vulkan integration cases | `Stage45Final{Enabled,Off}.log` |
| 5 | `be2fa41dc` | 912 cases, 16 targets | `Stage5Final{On,Off}.log` |
| 6 | `bb43372e6` | 740 cases, 11 targets | `Stage6Final{on,off}.cases.log` |
| 6 follow-up | `2821221a8` | 741 cases, 11 targets. Mixed queues stop at the second wait and release the completed prefix. | `Stage6Queue{on,off}.cases.log` |
| 7 | `1c6a89a0d` | 20 targets, RTX 3090, Vulkan 1.4.351 | `Validation7{on,off}.log` |

Stages 0–3 and 6 used a GTX 1060 6GB, Vulkan 1.4.312, driver
`0x91908000` and 14 slots. Stages 0–3 used Tracy. Keep the Windows Vulkan
restart mitigation for comparisons. Stages 3.5–5 used 16 slots.
Workspace builds passed at Stages 1–3, 5 and 7. Earlier qualification
builds alone do not establish hardware coverage.

**Target selections** (names omit the `Tests` suffix)

- 0–1 used RHIInitialization, RHICommandList, RHIResourceTransitionValidation,
  RHIResourceViewValidation, RHITransferValidation, RHIThread and VulkanRHIIntegration.
- 2 added RHIPipelineCreation, RenderContract, RendererSceneContract,
  RendererRDGAllocator and Viewport. Stage 3 added StaticMeshRenderPreparationVulkan
  and MaterialRenderingVulkan.
- 3.5–4.5 used the Stage 8A selection with RHIResourceViewValidation,
  VulkanQueueQualification and RenderContract replacing RHIInitialization,
  RendererSceneContract and RendererResourceReloadVulkan.
- 5 added RHIPipelineCreation, RHIInitialization, RendererSceneContract,
  EditorGridVulkan, MaterialSceneTexturesVulkan and RendererResourceReloadVulkan
  to Stage 3.5. Both Stage 6 runs used Stage 3.5 plus RHIThread.
- 7 used Stage 5 plus RHIThread, GPUSceneVulkan, Viewport and GBufferQualification.

With validation enabled, 40 isolated cases passed across command lists
(17), initialization (4), RDG (5), Vulkan integration (8), renderer pool
reuse (1) and allocation (5). The Vulkan queue characterization target
also passed as a whole. Local logs use `Build/Validation7<group>.log`
with groups `life`, `init`, `graph`, `gpu`, `pool`, `alloc` and `queues`.
Pool coverage includes inline and threaded execution with same-family
and dedicated queues.

# Metal RHI Architecture Alignment Plan

Summary: Simplify RHI tests and transfer contracts, then align Metal recording, resource lifetime, encoder control and binding state with UE 5.8.4.

Last reviewed: 2026-12-30

Status: Archived
Completed: 2026-12-30

## Current Status

Completed through Stage 7J. Subsequent changes to RHI profiling, submission
and render pass recording invalidated the original performance baseline.
The remaining quiet-run requirement is withdrawn without follow-up. Earlier
measurements apply only to the revisions tested.

The [Win64 validation runs](../../RHIValidationArchitecture.md#current-status)
at `085966766` on a GTX 1060 passed all 15 Vulkan queue cases, including
hardware split barriers, and 178 Vulkan integration cases with RHI validation
both on and off. The [Stage 6 consumer run](../../RenderPassAuthoringRefactor.md#stage-6-evidence-2026-12-30)
on an RTX 3090 passed the Win64 Debug Editor all build and 27 native targets,
including Vulkan queue, material, static mesh and directional shadow coverage.
These runs cover the shared upload and submission paths after Stage 7J.

Stages 0–6 and [Stage 7A](#stage-7a-evidence) passed their local Debug
functional gates on Apple M4. Stage 7A supersedes the per-operation encoder decision
from [Stage 7](#stage-7-evidence). The context reuses compute and blit
encoders within a recording. Full binding submission remains in place.
The [Stage 7A Release comparison](#stage-7a-release-comparison) confirmed
repeatable CPU gains for independent compute writes and mixed readbacks.
Scene-level benefit remains unproven. [Stage 7B](#stage-7b-evidence)
resolved the Release placement retirement race. The
[Stage 7B Release comparison](#stage-7b-release-comparison) found higher
measured callback costs in texture-heavy workloads. Browser contention
limits it to diagnosis. [Stage 7C](#stage-7c-evidence) pools texture
readback staging within the existing cache limit. The measured scene
spent most of its release time on uploads. [Stage 7D](#stage-7d-evidence)
reuses whole upload blocks after successful completion. It reduces
allocation traffic in both sampled workloads. [Stage 7E](#stage-7e-evidence)
unifies submission handoff and makes the queue the lifetime owner of both
staging pools. The [Stage 7E Release comparison](#stage-7e-release-comparison)
found no repeatable handoff or lease speedup. Dropping replay references
accounted for most scene retirement time. [Stage 7F](#stage-7f-evidence)
moves recorded shader references into replay and retains each replay
owner once per Metal command buffer. [Stage 7G](#stage-7g-evidence)
coalesces repeated uniform versions within each serial recording without
a second lookup structure. The [Stage 7G Release comparison](#stage-7g-release-comparison)
found lower completion costs under heavy repetition. Normal scene gains
remain unconfirmed. [Stage 7H](#stage-7h-evidence) removes typed table
copies from Metal allocation versions. Replay keeps the selected members
alive. The [Stage 7H Release comparison](#stage-7h-release-comparison)
confirmed lower table costs. Whole-version destruction and completion
gains remain unconfirmed. [Stage 7I](#stage-7i-evidence) ties the context
to the device lifetime, orders discarded work before cancellation and
consolidates per-buffer timing ownership. [Stage 7J](#stage-7j-evidence)
moves physical signal publication to native acceptance and restricts
cancellation to discarded recordings. The [SwiftShader baseline](#stage-7j-swiftshader-baseline)
reproduced the three scene failures on Stage 7I.
[Stage 6 evidence](#stage-6-evidence) covers binding changes, allocation
versions and atomic rejection in the native state cache.
[Stage 5 evidence](#stage-5-evidence) covers encoder boundaries and native
API validation.
The [ownership trace](#stage-4-ownership-trace) and [Stage 4 evidence](#stage-4-evidence)
cover recording, cancellation and GPU retirement.
[Stage 3 evidence](#stage-3-evidence) covers buffer capacity, retirement and
texture ordering, including the [Stage 0 mixed requests](#stage-0-evidence).
[macOS Vulkan retirement](../../MacOSVulkanRetirement.md#stage-4-evidence)
supersedes the Stage 2 MoltenVK follow-up and the macOS SwiftShader scene checks.

## Goal

Let RHI establish portable guarantees once. Give each Metal operation one owner
for native state and lifetime. Tests should detect incorrect rendering, unsafe
retirement, invalid input and unexpected runtime work while allowing changes to
container layout, reference counts, caching and encoder scheduling.

Stages 0–2 settle tests and contracts before changing backend structure.
Stages 3–6 separate ownership while preserving execution behavior. Stage 7
evaluates optimizations independently so correctness changes can land without
a performance claim. Each stage requires the preceding stage's exit checks.

## Ownership and UE reference

Use UE 5.8.4 under `Engine/Source/Runtime/Apple/MetalRHI/Private` as the
reference for responsibility boundaries. Keep Durin's immutable binding plans,
packed uploads, single graphics queue, tracked hazards and optional validation.
Use concrete private components. Add no parallel backend interface hierarchy.

| Durin owner | Decision | UE reference |
| --- | --- | --- |
| RHI and validation decorator | Own payload construction, portable validation, ordered replay and access publication | RHI command list and validation layer |
| ShaderFormat | Own compiled metadata and mapping rules. Keep Metal execution state downstream | `MetalShaders.cpp`, `Shaders/Types/Templates/MetalBaseShader.h` |
| FMetalCommandContext | Choose encoder boundaries and invalidate affected bindings | `MetalRHIContext.cpp`, `MetalCommands.cpp` |
| FMetalCommandEncoder | Open and close native encoders and attach diagnostic groups | `MetalCommandEncoder.cpp`, `MetalRHIContext.cpp` |
| FMetalStateCache | Resolve stage bindings and retain current allocation versions | `MetalStateCache.cpp` |
| Metal transfer code and readback pool | Encode native copies and own staging leases | `MetalTexture.cpp`, `MetalRenderTarget.cpp`, `MetalRHIStagingBuffer.cpp` |
| Metal submission state and completion payload | Own submission order, cancellation and GPU retirement | `MetalSubmission.cpp`, `MetalCommandQueue.cpp` |

[Metal RHI Parity](../../MetalRHIParity.md) owns device qualification, heap policy,
queue scheduling and cross-platform performance gates. This plan covers encoder
reuse within a command buffer. [Metal cooked preparation](../../MetalCookedLibrariesAndLoadPreparation.md)
owns loading, prewarming and source-free execution. Preserve its observations.
Coordinate shared validation changes with [RHI validation](../../RHIValidationArchitecture.md)
and view semantics with [RHI resource views](RHIResourceViews.md). Record
affected evidence in the owning plans. No existing acceptance gate is waived.

## Implementation Stages

### Stage 0: Establish observable guarantees and baseline cases

- [x] Trace production and direct test callers through Engine and Sandbox.
  Map each assertion being changed to a surviving outcome, owning suite and
  replacement case. Identify any legitimate raw upload caller before narrowing
  the context interface.
- [x] Reproduce eight valid texture reads followed by one small buffer read in
  one explicit submission with no other buffer requests. Compare reversed
  ordering and a ninth buffer request. Record request states and returned bytes.
- [x] Capture representative repeated draws, consecutive dispatches and blits,
  a cooked scene and a mixed transfer workload. Record device, preset, replay
  mode, validation, workload inputs and comparison thresholds before tuning.
  Use the [rendering baseline](../../../Development/Build/RenderingPerformanceBaseline.md).

#### Stage 0 evidence

At `568154139`, searches of Engine and Sandbox found only
`FUpdateTextureCommand` unpacking production uploads and the validation
decorator forwarding them. The sole direct raw caller is the footprint test
below. Migrate the recording doubles in RHI initialization and command tests,
RDG support and tests, GPUScene, mesh readback and viewport tests together.
No Sandbox override or independent raw caller was found.

| Existing assertion | Surviving guarantee and replacement |
| --- | --- |
| Binding plan vector indices, capacity and synthetic visit counters | MetalBindingPlanTests compares logical element, stage and native slot independent of order. Check admitted format limits before expansion and observe real replay work separately. |
| Exact resource reference counts | Check old uniform allocation retirement after replacement and GPU completion, and retained GPU output after caller release in typed Metal tests. |
| Global binary/function creation deltas | MetalRHIHeadlessTests checks binary output and rejection. MetalCookedScenePreparationTests and MetalSceneQualificationTests observe source attempts and unexpected creation within preparation/draw scopes, allowing reuse. |
| Metal test manually combining validation helpers | RHIResourceTransitionValidationTests owns stale access, discard, exact ranges and unchanged state after batch rejection. Metal retains native identity and executed transfer checks. |
| UploadChecksSourceFootprintBeforeForwarding | RHI packing tests reject 15 bytes for 2x2 RGBA8 and accept 16, with analogous pitched volume cases. Replay checks destination compatibility. |

Reproduction on `568154139` plus the new fixture, then the same base with
the quota fix, used MacOS-arm64-Debug-DurinEditor, macOS 27.0.1, Apple M4,
Apple Clang 21.0.0. Reports and matching logs are in `Build/MetalArch/`.
With RHI validation on, `before.xml` shows eight successful RGBA8 reads
(01 02 03 04) followed by a Failed buffer request with zero bytes in both
inline and threaded replay. Buffer first returned Ready with `0x12345678`.
Eight buffer copies succeeded and the ninth failed empty. After removing
the mixed count, both orders returned the expected four bytes and the ninth
buffer still failed. `mixed-off.xml` confirms the same with validation off.

Matched functional workloads with validation on, one suite pass, default
caches, no timing warm-up or timing claim:

- `baseline-on.xml` passed MetalBindingPlanTests and MetalCookedScenePreparationTests
  (threaded, 96x64 lit cooked scene). The headless target hit a stale VulkanRHI
  binary missing `ValidateShaderParameterUpdate`. Rebuilding VulkanRHI in the
  same preset resolved loading. `headless-on.xml` passed the complete rerun.
- In MetalRHIHeadlessTests rerun `SparseDynamicArraysFanOutAcrossGraphicsStages`
  (threaded, 3x1, two draws and a partial rebind),
  `TypedBuffersAndLayeredMipsRoundTripThroughCompiledShaders` (writer/reader
  dispatches of six and two groups with transitions),
  `RecordedBufferTextureRoundTripCompletesOnGPU` (16x16 RGBA8 blits) and
  `TextureReadsDoNotConsumeBufferReadbackBudget` (orders above). The last
  three run inline and threaded. Require identical bytes and request states.

For Stage 7 compare matched Release runs in a quiet lane, three alternating
pairs with 30 warm-ups and 120 measured iterations per variant per run.
Require fewer targeted native calls and improved median CPU encoding in
each pair, no peak retained-memory increase and no CPU or GPU p95 regression
beyond measured reference repeatability. Establish the noise range from
repeated Release controls before tuning. Debug durations set no thresholds.

### Stage 1: Move tests to the boundary that owns each guarantee

- [x] Replace fixed operation order, 100 traversals and 500 visits in
  `MetalBindingPlanTests` with logical address, array, stage fan-out, slot,
  completeness and replacement checks. Exercise actual graphics and compute
  encoding with changed and unchanged bindings. Check released caller references,
  surviving recorded uses and eventual destruction instead of exact refcounts.
- [x] Remove `FMetalBindingStateCounters` and the mutable public
  `GetMetalFormatWorkCounters` hook once equivalent coverage exists. Measure
  mapping work on the actual replay thread with scoped instrumentation.
  Replace capacity-dependent plan admission with checked logical size bounds
  before allocation. Preserve the existing memory safety budget and test limits.
- [x] Replace public process-wide shader statistics used only by tests with
  scoped diagnostics covering source compilation, binary loading, function
  and PSO creation. Allow cache hits. Verify zero cooked source attempts and
  zero unexpected creation after preparation. Keep timing evidence required
  by the cooked plan before retiring unused fields.
- [x] Move stale access, discard, exact subresource and atomic batch rejection
  cases from `MetalRHIResourceTests.mm` to RHI validation coverage. Exercise
  the real decorator and replay path. Retain native identity, aliasing and GPU
  output checks on Metal. Remove duplicate validation only after covering
  resolved transitions and internal paths that bypass normal recording.

Exit when binding, transition and cooked tests catch the original failure
modes without reconstructing private execution or requiring cache misses.
Run validation-enabled rejection cases and verify valid output with validation
disabled. Preserve the raw upload rejection case until Stage 2 replaces it.

#### Stage 1 binding evidence

On `69e64b877` plus the binding changes, same Stage 0 environment and
`Build/MetalArch/` artifact root, temporary replay-thread checks around
`RHIDraw` and `EncodeComputeDispatch` observed zero added parameter lookups,
mapping vector growth, map builds or metadata decodes (`probe.xml`). These
checks and both production counter APIs were removed. ShaderFormat already
checks per-space limits at map construction and metadata decode. The two
validated maps therefore bound logical plan storage at compile time. Existing
ShaderFormatTests cover the 128/129 texture boundary and corrupt metadata.

With RHI validation on, `binding-on.xml` passed ShaderFormatTests,
MetalBindingPlanTests and MetalRHIHeadlessTests. The host suite compares
unordered stage/element mappings and drains deferred deletion after caller
release, replacement and reset. `binding-off.xml` repeated the two changed
GPU cases with validation off. Use the revised fixtures on both sides of
future comparisons. `SparseDynamicArraysFanOutAcrossGraphicsStages` draws
three pixels with an unchanged binding followed by a partial update.
`BinaryComputeWritesStorageInBothExecutionModes` accumulates twice per UAV
across two destinations, checking both words equal `0x2468acf0`. Unsubmitted
recording tests still check reference deltas across cancellation, a separate
lifetime path from the former host fixture's absolute reference counts.

#### Stage 1 creation and transition evidence

On `30996bbb5` plus this change, the private observation window covers one
isolated workload across workers. Sampling after flush clears phase counts.
Cooked preparation permits reuse, while first and repeated draws forbid new
library loads, source attempts, functions and PSOs. Source and binary library
timing remains available through profiler zones. The removed cumulative
microsecond fields had no in-tree readers. No latency gate is closed here.

Recording owns static transition batches. Resolution checks changed access,
and standalone upload checks its generated barrier. Metal checks native
identity. The RHI decorator submits exact ranges and rejects stale sources.
Nonfatal validation replay separately verifies no prefix mutation on failure.

Same Stage 0 environment, reports under `Build/MetalArch/`. With validation
on, `s1-on.xml` passed MetalRHIHeadlessTests, MetalCookedScenePreparationTests
and MetalSceneQualificationTests. Two host fixtures needed explicit transfer
usage and a direct check of untouched access without assuming queue ownership.
After test-only corrections `s1-rhi-on.xml` passed RHICommandListTests and
RHIResourceTransitionValidationTests. `s1-off.xml` passed all five targets.

### Stage 2: Pass one validated upload payload through replay

- [x] Keep public 2D and 3D recording calls. Replace the two six-argument
  context methods with `RHIUpdateTexture(FRHITexture&, const FRHITextureUploadData&)`.
  The command owns the payload through replay. A backend that defers access
  must retain the data or finish copying before returning.
- [x] Make `Pack2D` and `Pack3D` responsible for source footprint, pitch,
  bounds, normalization and packing. Move `UploadChecksSourceFootprintBeforeForwarding`
  to this boundary. Reject truncated and overflowing inputs before recording.
  Check target compatibility, access and native limits where they become known.
- [x] Migrate command replay, validation, Metal, Vulkan and every context double
  together. Search all workspace source and test roots, including RDG, RenderCore,
  GPUScene, mesh readback and viewport fixtures. Remove old overrides and
  forwarding adapters. Preserve standalone transitions and upload accounting.
- [x] Consume packed layout directly on Metal and Vulkan. Keep required staging
  copies and backend alignment conversions. Share Metal 2D and volume encoding
  through the existing normalized region, mip, layer and layout.

Exit when both backends and affected consumers compile and byte comparisons
pass for pitched sources, partial updates, array and cube layers, nonzero
mips, supported block formats and 3D depth slices. Check source mutation after
recording and invalid destination pairing. Record platform gaps explicitly.

#### Stage 2 evidence

Tested `2a3aab2f8` with the upload migration in the Stage 0 environment.
The separate fixture repair `9455389fe` restores stale material references
to the shared scene frame and does not change runtime inputs. Reports below
are under `Build/MetalArch/`. Engine and Sandbox searches found no remaining
old context overrides or raw forwarding calls. The public raw recording
entries remain. RDG uses one packed recording entry. Vulkan now stages
directly in its command context. See the [transfer contract](../../../Runtime/Rendering/RHI/RHIResourceViewsAndTransfers.md).

- `s2-build.log` passed the full non-test build after the virtual interface
  change. `s2-consumers-fixed.log` built MaterialRenderingVulkanTests,
  StaticMeshRenderPreparationVulkanTests and both directional shadow Vulkan
  targets after the fixture repair. These four targets were compile checks.
- With validation on, eight of nine targets in `s2-on.xml` passed, covering
  RHI initialization, command lists, transfer validation, RenderContractTests,
  RendererRDGAllocatorTests, RendererSceneContractTests, ViewportTests and
  MetalRHIHeadlessTests. Metal covered pitched rectangles, volume boxes,
  compressed blocks, cube faces, layers and mip tails. `s2-rhi-final-on.xml`
  passed the final RHICommandListTests, MetalCookedScenePreparationTests and
  MetalSceneQualificationTests. Cases cover short 2D/3D sources, overflow,
  source mutation, incompatible targets, ownership and retained-byte accounting.
- `s2-off.xml` passed RHICommandListTests, RHITransferValidationTests,
  RenderContractTests and the three Metal targets above with validation off.
- VulkanQueueQualificationTests ran on MoltenVK, API 1.3.334, driver 0x28a1.
  The full run failed six split-barrier cases at the unsupported
  `bSplitBarriers` precondition. No fallback counted as native events.
  `s2-vulkan-on.xml` and `s2-vulkan-off.xml` passed the targeted
  `*PackedVolumeUpload*:*ReadbackWaitsForPublishedCompletion*:*NativeAliasing*`
  selection including inline/threaded pitched 3D updates with nonzero source
  and destination offsets, both slices read back after source mutation, and
  repeated 2D transfers. This covers the upload change on macOS. The separate
  native-event gate requires a supporting ICD. Application-hosted integration
  and native Windows results are not claimed.

### Stage 3: Isolate readback budgets and texture transfer encoding

- [x] Give `FMetalReadbackPool` sole ownership of buffer admission, cached
  capacity and return. Preserve the Stage 0 mixed-order fix.
  Transfer a move-only lease to completion. Return it once outside the
  cancellation lock and prevent failed submitted copies from entering cache.
- [x] Preserve the [transfer contract](../../../Runtime/Rendering/RHI/RHIResourceViewsAndTransfers.md)
  of eight buffer requests and 64 MiB in flight, with at most eight buffers
  and 16 MiB cached. Test byte and count pressure independently, reuse of a
  larger allocation, cancellation, GPU failure and recovery without idle waits.
- [x] Share texture subresource validation, layout, staging and blit encoding
  between synchronous and asynchronous reads. Keep blocking, request state,
  active recording and standalone ordering decisions at their respective
  entry points. Avoid a helper with boolean modes for each caller.

Exit when the Stage 0 mixed-order cases pass, excess buffer work fails promptly,
and synchronous and asynchronous results match after earlier queued writes.
Verify no leaked lease or pending request after cancellation and shutdown.

#### Stage 3 evidence

On `186a1b004` plus this change, macOS 27.0.1, Apple M4,
MacOS-arm64-Debug-DurinEditor, reports under `Build/MetalArch/`:

- With RHI validation on, `s3-on.xml` passed MetalCookedScenePreparationTests,
  MetalSceneQualificationTests and MetalSkyLightingTests. The new headless
  cancellation fixture initially registered a signal twice. After passing an
  unregistered signal to the recording owner, `s3-headless-on.xml` passed
  the full MetalRHIHeadlessTests target.
- With RHI validation off, `s3-off.xml` passed all four targets.
- In inline and threaded replay, mixed texture and buffer copies preserved
  both orders and the ninth buffer failed. Pitched 5x3 RGBA8 writes inside
  and outside a submission preceded standalone asynchronous and synchronous
  reads without an intervening wait. Both returned the expected packed rows.
- In inline replay a four-byte request reused 16 MiB. A further 48 MiB filled
  the byte budget and the next request failed during recording. Canceling
  the pending submission retired the request and made the same allocation
  available again. Injecting Metal command-buffer error status at completion
  retired the failed request, excluded its allocation from reuse and restored
  the full budget. Shutdown drained both buffer and texture requests.
  No device fault was induced. These are correctness checks with the RHI
  decorator toggled, with no native Metal validation or timing claim.

### Stage 4: Unify recording and GPU retirement ownership

- [x] Trace command storage, RHI resource, native handle, uniform allocation,
  heap placement and drawable lifetimes from recording to completion. Document
  which versions can change and which Metal command buffer retention mode is
  actually used before removing any owner.
- [x] Share recording setup and sealing across explicit submissions and implicit
  render passes. Preserve externally supplied signals, implicit reservations,
  standalone transfer ordering, present, end-frame and timing boundaries.
- [x] Give the completion payload responsibility for GPU dependencies. Remove
  redundant per-draw retention only where an existing owner covers the same
  version and lifetime. Preserve release before completion publication,
  cancellation of unsubmitted work and callback drainage at shutdown.

Exit when both replay modes preserve draw results after caller release, uniform
replacement, buffer discard and heap reuse. Exercise cancellation before submit,
failed completion, resize, present and shutdown with work pending. Verify no
early recycling or surviving retired allocations.

#### Stage 4 ownership trace

The macOS SDK's `MTLCommandQueue.h` specifies strong resource references
for `commandBuffer()`. Stage 4 used that factory for all commands.
[Stage 7B](#stage-7b-evidence) revises the recorded path following a lifetime audit.

| Dependency | Owner through execution and retirement |
| --- | --- |
| Command storage and logical RHI objects | Replay moves references into the attached RHI resource owner via `Retain`. The payload keeps each distinct replay owner crossing the recording, including pass attachments, views and pipelines. The translated command list itself can retire. |
| Encoded handles and staging | Replay owns the wrappers for stable native handles. The submission owns recorded upload staging. Metal buffer discard currently queues a staging blit to stable backing. Ordered copies observe each write. |
| Uniform versions | Updates replace the allocation. The payload captures immutable constants and opaque sidecars. Replay owns selected typed members (Stage 7H). Binding slots borrow that version until reset. |
| Heap placements | Each placed native object carries its range via `RetainRange`. Replay owns the alias wrappers. A live native handle still prevents recycling after a wrapper is released. |
| Presentation | The viewport snapshots the back buffer before the copy. The command retains the encoded textures across resize and the completion payload keeps the acquired drawable. |
| Completion work | The payload owns readback leases, requests and timing intervals. The command's handler owns the payload without a reverse command reference. Release precedes timeline publication and callback drainage. |

#### Stage 4 evidence

Base `1cb24d0e7` plus this change, Apple M4, macOS 27.0.1,
MacOS-arm64-Debug-DurinEditor. Reports and logs are under `Build/MetalArch/`.

Both `s4-final-on.xml` and `s4-final-off.xml` passed MetalRHIHeadlessTests,
MetalTypedGraphicsTests, MetalCookedScenePreparationTests,
MetalSceneQualificationTests and MetalSkyLightingTests with RHI validation
enabled and disabled respectively. These runs do not qualify native Metal
API validation.

- MetalTypedGraphicsTests replaces reference-count checks with an implicit
  draw followed by two explicit draws. A discard patch through the original
  typed view and a replacement view must yield three distinct pixels and
  the matching UAV words after caller release. MetalRHIHeadlessTests checks
  compute view replacement through shader output.
- In both replay modes the original uniform version survives replay until
  submission and expires by completion. The two dispatches write 7 and 13.
  A gated placement handoff blocks recycling until completion, preserves
  17 and 29, and allows allocation again after retirement.
- Headless coverage also exercises pending readback cancellation, injected
  completion failure, delayed GPU work during shutdown, timing boundaries,
  presentation and resize from 8x8 to 12x10. Native command-buffer failure
  is simulated at the completion boundary. No device loss or timing claim.

### Stage 5: Centralize Metal encoder transitions

- [x] Extract a private `FMetalCommandEncoder` from `MetalCommandContext.cpp`.
  Route render, compute, transfer, present blits and timing markers through
  one authority for beginning, switching and ending native encoders.
  Preserve current command boundaries during extraction.
- [x] Specify when render pass end, alias handoff, transition, timing sample,
  command sealing and cancellation require ending an encoder or invalidating
  state. Preserve the tracked-heap handoff guarantee before enabling reuse.
  Keep diagnostic labels independent of encoder lifetime.

Exit when alternating render, compute and copy operations preserve attachments,
UAV visibility, alias handoffs, query intervals and debug regions. Verify
diagnostics on and off and inspect native Metal validation for encoder misuse.

#### Stage 5 encoder boundaries

As in UE's `MetalRHIContext.cpp`, the context decides when to change
encoders. `FMetalCommandEncoder` owns one native encoder at a time. It
requires the previous encoder to be closed before opening another. It has
no submission, queue, binding-cache or scheduling policy.

| Boundary | Context decision and resulting state |
| --- | --- |
| Render pass | Open with the resolved attachments. Keep the render encoder across draws. End before clearing graphics bindings and sealing an implicit recording. |
| Compute and blit | As of Stage 7A, continue on the same kind until a boundary or switch. Replay all compute bindings per dispatch. End the present blit before scheduling the drawable. |
| Transition and alias handoff | End compute or blit before the barrier. The single queue tracks hazards. Transition preserves logical bindings. Handoff checks the shared heap placement and clears tracked access before reuse. |
| Timing | End pending encoding. Emit one dedicated sampled blit with a marker fill. Keep interval membership and standalone sealing in the context. |
| Seal and cancel | Close compute or blit before sealing, then discard compute bindings. Cancellation closes any open encoder, clears both binding sets and drops the unsubmitted recording. |
| Diagnostics | Logical groups survive native encoder changes. Detach pops native groups before ending. Attach reopens them on the next encoder. Diagnostics never end encoding. |

#### Stage 5 evidence

Base `0aa0f3236` plus this change, Apple M4, macOS 27.0.1,
MacOS-arm64-Debug-DurinEditor. All runs used `MTL_DEBUG_LAYER=1`.
Reports and matching `*-native.log` files are under `Build/MetalArch/`.
Each test process logged Metal API Validation Enabled. Inspection found
no encoder validation errors.

- `s5-on.xml` and `s5-off.xml` each passed 87 tests across MetalRHIHeadlessTests,
  MetalTypedGraphicsTests, MetalCookedScenePreparationTests,
  MetalSceneQualificationTests and MetalSkyLightingTests, with
  `DURIN_RHI_DIAGNOSTICS` and `DURIN_RHI_VALIDATION` both on and both off.
- `s5-diag-only.xml` and `s5-validation-only.xml` each passed five headless
  cases with just the named RHI switch on. These covered nested native
  labels, storage writes sampled by compute and graphics, nested timing,
  gated heap handoff and viewport presentation across resize.
- Inline and threaded replay each ran two compute dispatches, a render pass
  and a readback blit in one submission under a logical region. The UAV
  result was 255. All 16 source and rendered pixels had red values of 255
  and 64 respectively. Label checks cover native names, nesting and balanced
  groups without fixing how many encoders a logical region spans.

### Stage 6: Consolidate graphics and compute binding state

- [x] Move pipeline changes, binding completeness, allocation snapshots and
  invalidation into a private `FMetalStateCache`. Keep shader metadata and
  immutable slot mapping independent of the Metal SDK.
- [x] Resolve each update once while preserving whole-batch rejection before
  mutation. Share texture, sampler and buffer resolution across graphics and
  compute. Keep stage-specific native setters in the encoder. Preserve offset,
  range, array and shared-stage semantics.
- [x] Cover pipeline replacement, encoder restart, repeated draw, partial
  rebind, uniform version change and direct versus indirect dispatch. Verify
  a rejected batch leaves the prior usable state intact at its owning boundary.

Exit when actual draws and dispatches observe the correct resources across
all invalidation cases. Confirm the context no longer duplicates binding
resolution or maintains parallel allocation arrays outside the state owner.

#### Stage 6 evidence

Base `5b121f2ba` plus this change, Apple M4, macOS 27.0.1,
MacOS-arm64-Debug-DurinEditor. Under `Build/MetalArch/`, `s6-final-on.xml`
and `s6-final-off.xml` each passed 91 cases across MetalBindingPlanTests,
MetalRHIHeadlessTests, MetalTypedGraphicsTests, MetalCookedScenePreparationTests,
MetalSceneQualificationTests and MetalSkyLightingTests. The runs set
`DURIN_RHI_VALIDATION` and `DURIN_RHI_DIAGNOSTICS` both on and both off,
respectively. With `MTL_DEBUG_LAYER=1`, the matching `*-native.log` files
confirmed Metal API validation in all five GPU targets with no validation errors.

- The host fixture now checks only immutable maps and lookup rejection.
  The native cache replaces the host fixture's mutable parameter state.
  The context chooses pass and submission boundaries. The cache resolves
  updates and checks completeness. The encoder executes native setters.
- Inline and threaded graphics replay produced magenta, red, magenta across
  three pixels with shared vertex and fragment slots, same-PSO reselection
  and a partial array update. Direct and indirect dispatches produced
  `29, 45, 64, 32` across encoder restarts and compute PSO replacement.
  Reselecting either PSO preserves unchanged bindings.
- A bad second array element rejected the whole update. Dispatch using the
  prior state returned 25. Applying the valid prefix would have produced 33.
  Deferred uniform replay also checked separate versions and release of
  the old allocation after completion.

Each draw and dispatch still emits all prepared bindings. The [Stage 7 comparison](#stage-7-evidence)
evaluated skipping unchanged setters.

### Stage 7: Measure encoder reuse and close architecture acceptance

- [x] Compare consecutive compute and blit encoder reuse against Stage 0,
  then evaluate dirty binding submission separately. Force full rebinding
  after invalidation. Never cross a required synchronization or timing boundary.
- [x] Compare matched CPU encoding time, GPU time, encoder changes, native
  binding calls and retained memory. Keep only changes meeting the declared
  criteria with identical output. Record a decision to retain simpler behavior
  when benefit is absent. Remove experimental switches and temporary probes.
- [x] Reconcile final evidence with the linked plans and update the owning
  [command execution](../../../Runtime/Rendering/RHI/RHICommandExecution.md),
  [binding](../../../Runtime/Rendering/RHI/GraphicsStateAndBindings.md) and transfer
  documents for implemented behavior. Remove superseded contracts and tests.
- [x] Repeat the Release comparison on the final Stage 7A implementation
  with separate controls for compute and blit reuse.
- [x] Resolve the intermittent Release placement retirement check.
- [x] Complete the [Vulkan platform and consumer checks](#stage-2-evidence)
  using the [Win64 results](#current-status).

The platform and consumer checks and mixed-request regression are closed.
See [Current Status](#current-status) for the performance decision.

#### Stage 7 evidence

**Stage 7 decision.** The comparison kept one encoder per dispatch or
transfer and emitted all mapped bindings. [Stage 7A](#stage-7a-evidence)
later changed the encoder policy. The experiments used the [Stage 0 workloads](#stage-0-evidence)
on `018e06793`. Stage 0 recorded functional output only, so each comparison
used the current unoptimized path as its paired control. No historical
timing comparison or scheduling change is implied.

**Measurement receipt.** Apple M4, macOS 27.0.1 (26A434), Apple Clang
21.0.0, MacOS-arm64-Release-DurinEditor. Tracy was explicitly off
(`DURIN_WITH_TRACY=0` verified for the backend and fixture), then restored
to AUTO. Threaded Metal replay, warm resources, RHI validation, diagnostics
and Metal API validation off, one CTest job. Authority is diagnostic.
Browser activity was visible in every run's process samples. The
[quiet lane requirement](../../../Development/Build/NativeTestQualification.md#performance-qualification-and-concurrent-agents)
prevents accepting these timings or setting a new threshold.

Three A/A pairs preceded independent compute, blit and dirty binding trials.
Each trial ran reference/candidate, candidate/reference, reference/candidate,
with 30 warm-ups and 120 measured iterations per side. CPU spans recording
after command buffer creation through encoder closure and compute state reset.
GPU spans use Metal command buffer start/end times. Sum spans per iteration
before computing the median and nearest-rank p95. The scene used 11 command
buffers per iteration. The spans exclude frame latency outside those intervals.

The table shows the median of the three run statistics in microseconds,
reference → candidate. Calls count native encoders of the named type or
shader resource setters for dirty binding trials.

| Trial and workload | Calls | CPU median | CPU p95 | GPU median | GPU p95 |
| --- | ---: | ---: | ---: | ---: | ---: |
| Compute, four independent outputs | 4 → 1 | 5.40 → 4.00 | 6.04 → 5.00 | 4.38 → 3.96 | 4.50 → 4.50 |
| Compute, layered source | 2 → 2 | 13.96 → 13.79 | 16.17 → 16.88 | 9.71 → 9.79 | 10.96 → 10.83 |
| Compute, layered library | 2 → 2 | 13.92 → 13.88 | 15.33 → 15.29 | 10.04 → 9.79 | 11.38 → 11.12 |
| Compute, cooked scene | 5 → 5 | 145.54 → 149.02 | 168.67 → 167.88 | 868.94 → 870.12 | 1053.79 → 1049.42 |
| Blit, 16×16 round trip | 4 → 3 | 12.12 → 11.81 | 13.54 → 13.17 | 9.25 → 9.04 | 9.33 → 9.38 |
| Blit, textures first | 9 → 1 | 29.00 → 27.69 | 30.92 → 29.38 | 2.25 → 2.25 | 2.67 → 2.62 |
| Blit, buffer first | 9 → 1 | 28.96 → 26.94 | 30.96 → 28.54 | 2.12 → 2.12 | 2.29 → 2.29 |
| Blit, eight admitted buffers | 8 → 1 | 8.54 → 7.29 | 9.08 → 7.67 | 2.46 → 3.25 | 2.79 → 3.62 |
| Blit, cooked scene | 15 → 14 | 148.25 → 148.19 | 167.46 → 174.62 | 879.02 → 867.67 | 1263.63 → 1187.63 |
| Dirty, 3×1 shared stages | 12 → 6 | 7.12 → 6.92 | 8.46 → 8.33 | 11.50 → 11.50 | 12.54 → 12.46 |
| Dirty, cooked scene | 146 → 141 | 149.50 → 146.83 | 182.17 → 169.38 | 876.96 → 879.40 | 1172.00 → 1156.79 |

- Compute reuse stayed within consecutive dispatches on one PSO. Four
  independent writes improved CPU medians in all pairs. The six-group
  writer and two-group reader required transitions. Neither this case nor
  the scene reduced encoder count.
- Blit reuse preserved transitions, timing, pass, alias and command buffer
  boundaries. The first pass covered copies and readbacks and left scene
  counts unchanged. Adding uploads saved one scene encoder, but the first
  pair increased median CPU by 4.6%. Textures first also increased by 0.6%
  in one pair. Buffer-only GPU p95 increased by 38.8% in one pair versus
  a maximum absolute A/A change of 7.2%.
- Dirty slots were cleared after all stage destinations had been emitted.
  Every new encoder rebound all resources. The first pass failed to improve
  two draw medians. On repeat, one draw CPU p95 rose 53.1% against 2.1%
  maximum absolute A/A variation. Scene CPU p95 rose 23.7% in one pair
  against 22.7% A/A. No dirty flags or deferred encoder lifetimes remain.
- Peak device allocation and per-command retained uniform and readback
  capacity sampled at seal were unchanged within each comparison. The
  scene reached 52,461,568 and 3,152 bytes respectively. Process heap
  samples varied, including a rise from 15,791,392 to 15,809,504 bytes
  for scene blits. These snapshots cannot establish whole-process peak
  equivalence. A/A CPU p95 varied by up to 148% on the round trip.

**Correctness and artifacts.** All trials checked output. Mixed reads
returned the expected bytes in both orders and rejected only the ninth
buffer. The warm 96×64 lit scene matched prepared pixels with no new shader
creation. Under `Build/MetalArch/`, `s7-{a,c,b,d}-{head,scene}.xml`, logs
and corresponding `*-native.log` files cover controls and the three trials
in order. `s7-raw.csv` has 54,000 command records including warm-ups.
`s7-pairs.csv` has 60 paired summaries. `s7-first/` preserves the initial
comparison. The temporary probe patch and header are local artifacts only.

Before instrumentation and after probe removal, `s7-release.xml` and `s7-final.xml`
passed the six Stage 6 targets, 91 cases each. The Stage 7 Engine tree
matched `018e06793`, so [Stage 6](#stage-6-evidence) covered inline and
threaded replay with validation on and off for that decision. No portable API or view rule
changed. The [Stage 2 platform gap](#stage-2-evidence) still requires a
native event-capable Vulkan implementation and Windows consumer results.

### Stage 7A: Unify compute and blit encoder lifetimes

Stage 7 measured three optional optimizations. This follow-up adopts the
UE 5.8.4 context boundary as an architectural decision. Compatible commands
share an encoder until a required boundary. Dirty binding submission stays deferred.
The earlier observations remain diagnostic. Performance qualification and
the outstanding platform gates stay separate from this functional change.

- [x] Let the context decide when to switch or end encoding. Keep one native
  owner in the encoder. Remove per-dispatch and per-transfer closure.
- [x] Reuse across direct and indirect dispatches, PSO changes, copies,
  uploads and queued reads. Close for transitions, alias handoff, render,
  timing, presentation, sealing and cancellation. Preserve standalone ordering.
- [x] Check real GPU results and native encoder reuse, including full rebinding
  after restart, balanced labels and independent readback budgets. Run inline
  and threaded replay with validation on and off. Leave no experiment controls.

#### Stage 7A evidence

On `9118c1950` plus this change, Apple M4, macOS 27.0.1,
MacOS-arm64-Debug-DurinEditor, `MTL_DEBUG_LAYER=1`. Reports and native
logs are under `Build/MetalArch/`.

- `s7a-trace.xml` exercised both execution modes with validation and
  diagnostics on. A temporary trace of encoder creation and command replay
  showed four dispatches using three compute encoders. Two same-access
  UAV barriers forced restarts. The middle pair wrote independent buffers.
  Each order of eight texture reads and one buffer read used one blit
  encoder. Eight admitted buffer reads shared one encoder and the ninth
  failed without recording a copy. The trace was removed before suite runs.
- `s7a-on.xml` and `s7a-off.xml` passed 91 cases each across
  MetalBindingPlanTests, MetalRHIHeadlessTests, MetalTypedGraphicsTests,
  MetalCookedScenePreparationTests, MetalSceneQualificationTests and
  MetalSkyLightingTests. RHI validation and diagnostics were both on and
  both off respectively. Native logs confirmed Metal API validation on all
  five GPU targets and showed no encoder validation errors.
- Inline and threaded replay accumulated `0x2468acf0` on both UAVs.
  Adjacent indirect and direct dispatches switched PSOs between independent
  targets, producing 29 and 45 on the first and 64 and 32 on the second.
  The nested timing test verified both uploads around the opening marker
  and checked interval ordering. The suites also covered alias handoff,
  cancellation, balanced labels, presentation and readback ordering.
- The [execution contract](../../../Runtime/Rendering/RHI/RHICommandExecution.md#recorded-gpu-submissions)
  owns the final switch policy. Render passes close explicitly. Changing
  compute pipelines resets logical coverage without forcing an encoder
  switch. No dirty submission path or runtime switch was added.

#### Stage 7A Release comparison

**Decision.** Keep the Stage 7A lifecycle. Both runs met all measured
criteria for four independent compute writes and the two mixed readback
orders. Median CPU encoding fell by 19.7% and 14.4% for compute, 6.3% and
5.2% for textures first, and 6.0% and 8.4% for buffer first. The gains
depend on consecutive eligible operations. Neither policy consistently
improved the cooked scene. Keep synchronization boundaries intact and
continue full binding submission. No frame-rate or general GPU speedup
is established.

**Scope.** Compared the final `b3d97fe20` implementation against two
single-variable controls. For compute, force a fresh encoder on consecutive
dispatches and keep blit reuse. For blit, force a fresh encoder on consecutive
transfers and keep compute reuse. Each control closes at the next acquisition
or normal boundary. The comparison isolates reuse within the final context,
including its normal synchronization policy. It does not compare revisions.
The same executable always committed all shader bindings.

Apple M4, macOS 27.0.1 (26A434), Apple Clang 21.0.0,
`MacOS-arm64-Release-DurinEditor`, Tracy off (all five instrumented translation
units verified), warm resources, threaded Metal, one CTest job, RHI validation,
diagnostics and Metal API validation off. The runner waited for competing
builds and GPU clients to exit. It checked processes and Metal clients at
one-second intervals and discarded whole invocations with detected contention.
The selection was independent of the measured times.

Each series started with three A/A pairs per control and then three A/B
pairs per policy, in AB, BA, AB order. Each side used 30 warm-ups and 120
measured iterations. The first A/A series included a 307% CPU p95 excursion
in the PSO workload. The complete repeat is reported separately. CPU encoding
time covers RHI replay from just after command buffer acquisition through encoder
closure and compute state reset. GPU time sums Metal start/end spans, with
11 command buffers per 96×64 cooked scene iteration. Neither includes a
full frame's latency. Apply the [Stage 0 criteria](#stage-0-evidence)
per workload and series. Use maximum absolute paired A/A p95 variation
for CPU and GPU separately. Inspect peak device allocation, process heap
and per-command uniform plus readback capacity at seal.

Times are the median of three run medians in µs, control → final. CPU wins
count pairs with a lower median, out of three. Calls count the targeted
native encoders per iteration. CPU means a median miss. Pass requires all sampled Stage 0 checks.

**Series 1**

| Policy | Workload | Calls | CPU µs | GPU µs | CPU wins | Missed checks |
| --- | --- | ---: | ---: | ---: | ---: | --- |
| Compute | Cooked scene | 5 → 5 | 150.25 → 149.54 | 895.56 → 880.23 | 2 | calls, CPU, GPU p95, memory |
| Compute | PSO switch | 4 → 3 | 6.42 → 6.38 | 7.88 → 7.75 | 2 | CPU |
| Compute | Layered source | 2 → 2 | 14.17 → 14.25 | 10.48 → 11.87 | 1 | calls, CPU, GPU p95, memory |
| Compute | Layered library | 2 → 2 | 14.27 → 14.21 | 10.60 → 10.71 | 2 | calls, CPU, memory |
| Compute | Independent UAVs | 4 → 1 | 5.92 → 4.75 | 7.00 → 4.38 | 3 | Pass |
| Blit | Textures first | 9 → 1 | 29.42 → 27.56 | 2.25 → 2.25 | 3 | Pass |
| Blit | Cooked scene | 15 → 14 | 150.12 → 149.23 | 879.33 → 894.54 | 2 | CPU, CPU p95, GPU p95 |
| Blit | 16×16 round trip | 4 → 3 | 12.08 → 11.88 | 9.25 → 6.19 | 2 | CPU |
| Blit | Buffer limit | 8 → 1 | 8.46 → 7.08 | 2.17 → 2.17 | 2 | CPU |
| Blit | Buffer first | 9 → 1 | 29.25 → 27.50 | 3.13 → 2.25 | 3 | Pass |

**Series 2**

| Policy | Workload | Calls | CPU µs | GPU µs | CPU wins | Missed checks |
| --- | --- | ---: | ---: | ---: | ---: | --- |
| Compute | Cooked scene | 5 → 5 | 148.71 → 148.44 | 901.87 → 895.48 | 2 | calls, CPU, CPU p95, memory |
| Compute | PSO switch | 4 → 3 | 6.29 → 6.42 | 7.88 → 7.88 | 1 | CPU |
| Compute | Layered source | 2 → 2 | 14.54 → 14.46 | 10.42 → 11.75 | 2 | calls, CPU, memory |
| Compute | Layered library | 2 → 2 | 14.50 → 14.33 | 11.12 → 10.50 | 2 | calls, CPU, CPU p95, memory |
| Compute | Independent UAVs | 4 → 1 | 5.79 → 4.96 | 4.00 → 4.38 | 3 | Pass |
| Blit | Textures first | 9 → 1 | 24.75 → 23.46 | 2.38 → 2.33 | 3 | Pass |
| Blit | Cooked scene | 15 → 14 | 162.50 → 158.77 | 886.81 → 890.17 | 2 | CPU |
| Blit | 16×16 round trip | 4 → 3 | 12.08 → 11.52 | 8.46 → 8.38 | 3 | CPU p95, GPU p95 |
| Blit | Buffer limit | 8 → 1 | 8.58 → 7.25 | 2.21 → 2.17 | 3 | Pass |
| Blit | Buffer first | 9 → 1 | 25.33 → 23.21 | 3.62 → 3.71 | 3 | Pass |

The four independent dispatches used separate UAVs. The PSO case mixed
direct and indirect dispatches with two UAV barriers. Layered source and
library used a six-group writer and two-group reader separated by transitions.
Mixed orders copied eight textures and one buffer. At the buffer limit the
ninth request failed as expected. All measured outputs passed, including
prepared versus demand pixels for the warm lit scene. The number of shader
setters held steady within comparisons.

The scene saved no compute encoders. Blit saved one, but only two of three
CPU pairs improved in each series. In the first series the worst blit scene
CPU/GPU p95 increases were 15.7%/26.7% against A/A ranges of 14.9%/21.7%.
In the repeat, round-trip blit p95 rose by up to 49.3%/62.2% against
15.9%/33.5%. The large A/A ranges limit conclusions about individual tails.
Device allocation and retained uniform/readback bytes were unchanged at
sampled peaks. Memory misses were process heap increases, including about
408 KiB in the layered tests, where encoder counts stayed equal. These
samples cannot isolate a retention cause or exclude between-sample peaks.

**Artifacts.** `Build/MetalArch/7A/` and its `repeat/` directory each
contain `s7-raw.csv` (54,000 command buffers including warm-ups),
`s7-pairs.csv` (60 paired summaries), `summary.csv` and `series.log`.
`s7-{x,y,c,b}-{head,scene}` identifies compute A/A, blit A/A, compute
A/B and blit A/B for MetalRHIHeadlessTests and MetalCookedScenePreparationTests.
Each has XML, DevTool and native logs and a process check log. The temporary
probe patch and analysis scripts remain local. The Engine tree was restored
to `b3d97fe20` before the final regression run.

**Release correctness follow-up.** The initial uninstrumented run
(`clean-before.xml`) passed 90/91 cases. The placement handoff case failed
its `Owner.expired()` check after the resource flush, with correct output
17 and 29. It failed 6/10 isolated repetitions (`placement-repeat.xml`).
With the temporary probe, the same assertion failed 1/10 with blit reuse
disabled and 2/10 with it enabled (`heap-b.xml`, `heap-f.xml`). In both
modes all 20 inline/threaded recordings used four blit encoders. Barriers
already separate every copy and upload. Investigate native placement
retirement and completion publication independently of encoder reuse.
The restored six-target Release suite passed all 91 cases
(`clean-after.xml`). That pass does not resolve the intermittent failure.
Tracy was restored to AUTO.

### Stage 7B: Align GPU completion and placement retirement

- [x] Identify which owner survives the resource flush and compare the UE
  command buffer, payload and deletion boundaries.
- [x] Separate submission retirement from driver cleanup while preserving
  the range lease of independently held native handles.
- [x] Verify gated inline and threaded execution, cancellation, pressure and
  native handle retention with unchanged retirement deadlines and assertions.

#### Stage 7B evidence

Apple M4, macOS arm64, base `bd8025abc`. Local reports are under
`Build/MetalArch/7B/`.

**Failure boundary.** In Release with Tracy, validation and diagnostics
off, 19 of 50 iterations failed. At the post-flush check a temporary probe
counted 21 live ranges across inline and threaded execution. Each had one
or two remaining strong references. Both wrapper lifetime witnesses had
expired in all 21 reports (`trace-native.log`). The native objects carry
the other references through `RetainRange`. Metal's retained command buffer
can still own those objects when the completion handler publishes the
signal. A CPU resource flush cannot order that driver cleanup.

**UE comparison.** UE 5.8.4 `MetalCommandQueue.cpp` defaults to
`setRetainedReferences(false)` on Mac. `MetalSubmission.cpp` checks the
work and signal buffers in `ProcessInterruptQueue`. `MetalBuffer.cpp` and
`MetalRHI.cpp` defer native deletion separately. Durin already has an
ordered completion callback and replay storage. Reuse them without adding
a second queue, a wait or an allocator callback.

**Lifetime audit.** The recorded path uses
`commandBufferWithUnretainedReferences()` when attaching the first replay
owner. Later segments join the same payload. RHI `Retain` and
the shader parameter command cover pass attachments, pipelines, vertex/index and
indirect buffers, shader resources, views and samplers, copy endpoints
and both alias occupants. Stage 7H separates typed table ownership from uniform snapshots.
Timing intervals own marker and counter storage. Readback leases own copy
destinations. The payload now also owns temporary buffer and texture
upload sources. Standalone commands and direct recordings without replay
storage keep Metal retention. The [ownership trace](#stage-4-ownership-trace)
reflects this split.

**Verification.** With the probe removed, the original gated placement case
passed 200/200 Release iterations (`placement-native.log`), covering 400
inline/threaded handoffs. Each required pressure refusal while blocked,
output 17 and 29, expiry at the first resource flush after completion and
immediate reallocation. The test source and timeouts are unchanged.
Debug with RHI validation, diagnostics and Metal API Validation enabled
passed another 100/100 iterations (200 handoffs, `debug-placement-native.log`).
The six Stage 7A targets passed 91/91 in each configuration (`final.xml`
and `debug-on.xml`), including independent native pins, cancellation and
submission failure. Release Tracy was restored to AUTO.

#### Stage 7B Release comparison

**Diagnostic only.** Chrome continued submitting Metal work during this
comparison. The results cannot qualify timing, change thresholds or
establish a regression.
The runner logged Chrome Metal activity and excluded whole invocations
with other detected contention.

**Decision.** Keep Stage 7B for deterministic placement retirement.
The measurements show no general CPU or GPU gain from changing ownership.
Keep both encoder reuse paths and full binding submission. Defer dirty
binding submission. Measure the cost of retiring dedicated texture staging
before considering any further lifetime changes.

**Controls.** Instrumented `642247832` locally. The ownership pair compares
the Stage 7A policy (retained command buffer, no payload upload pins) with
the Stage 7B policy (unretained replay, payload owns recorded uploads).
Both reuse compute and blit encoders. Within each policy, two more pairs
disable only compute or only blit reuse, then compare with both enabled.
This measures the policies in the same binary. The old control shares the
new payload layout, so it cannot measure the fixed cost of the added vector.
All variants keep barriers, full binding submission and output checks.

Apple M4, macOS arm64, `MacOS-arm64-Release-DurinEditor`, threaded Metal,
one CTest job. Tracy, RHI validation, diagnostics and Metal API validation
off. Use the [Stage 7A workloads](#stage-7a-release-comparison) plus a
textures-first case with a four-byte buffer write and a four-byte texture
update in the submission. Each workload starts with matched A/A controls.
Each comparison uses AB, BA, AB pairs with 30 warm-ups and 120 measured
iterations per side. Process and Metal client checks ran at one-second intervals.

**Metrics.** CPU encoding starts after command buffer acquisition and
ends after encoder closure and compute reset. Separately time recording
creation and `FMetalSubmissionOwners::Release`. The CPU sum adds all three
per iteration before taking medians. It excludes driver cleanup outside
the callback, readback processing, queue waits and other frame work. GPU
time sums Metal execution spans. The cooked scene sums 11 recordings per
iteration. Compare the median of three run medians in µs. Positive changes
mean more time. Compare worst paired CPU encoding and GPU p95 increases
with the largest absolute matched A/A change. Inspect device allocation,
process heap and per-recording uniform, readback and upload bytes at seal.
Count staging once under either policy. Samples cannot bound transient
peaks between observations.

**Ownership with both encoders reused.** Each cell compares retained
references → replay ownership. Columns 1 and 2 are separate series.
Wins count lower paired medians across six pairs. Encoder and shader
setter counts stayed equal.

| Workload | Encode 1 | Encode 2 | CPU sum 1 | CPU sum 2 | GPU 1 | GPU 2 | Encode wins | CPU sum wins |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Independent UAVs | 4.50 → 4.50 | 4.58 → 4.46 | 5.40 → 5.44 | 5.42 → 5.33 | 3.92 → 4.00 | 3.96 → 4.08 | 3 | 4 |
| PSO switch | 5.88 → 5.88 | 5.96 → 5.88 | 6.69 → 6.79 | 6.79 → 6.71 | 7.00 → 7.04 | 11.92 → 7.06 | 3 | 3 |
| Layered source | 14.29 → 14.42 | 14.33 → 13.83 | 15.58 → 16.79 | 15.52 → 15.81 | 10.25 → 10.25 | 11.13 → 10.10 | 4 | 0 |
| Layered library | 14.67 → 14.62 | 14.33 → 13.88 | 15.87 → 16.96 | 15.35 → 15.92 | 11.12 → 11.11 | 11.38 → 10.00 | 5 | 0 |
| Textures first | 27.58 → 27.23 | 26.79 → 26.12 | 28.46 → 31.25 | 27.69 → 30.27 | 2.25 → 2.25 | 2.21 → 2.17 | 6 | 0 |
| Buffer first | 26.83 → 26.29 | 26.11 → 26.50 | 27.69 → 30.52 | 26.98 → 30.81 | 3.58 → 2.17 | 2.12 → 2.12 | 3 | 0 |
| Buffer limit | 6.96 → 6.62 | 6.71 → 6.62 | 7.83 → 7.46 | 7.58 → 7.50 | 2.17 → 2.17 | 3.00 → 3.50 | 5 | 5 |
| 16×16 round trip | 11.81 → 11.75 | 11.92 → 11.94 | 12.65 → 13.54 | 12.79 → 13.73 | 5.38 → 5.33 | 5.38 → 5.38 | 3 | 0 |
| Upload + readback | 32.81 → 32.73 | 32.23 → 32.25 | 33.92 → 37.67 | 33.15 → 37.37 | 3.21 → 3.21 | 3.67 → 4.27 | 3 | 0 |
| Cooked scene | 145.38 → 145.50 | 149.48 → 146.88 | 153.48 → 184.00 | 158.02 → 183.00 | 883.38 → 898.39 | 864.16 → 855.54 | 3 | 0 |

The textures-first encoding median fell in all six pairs. Its CPU sum
rose in all six. With eight texture readbacks, payload release moved from
0.125 µs to 3.29 and 3.33 µs. Buffer-only readbacks reuse staging and
release stayed at 0.167 µs. This is consistent with final native releases
moving into the callback. The probe cannot attribute individual releases.

The scene's recording creation cost was similar (5.67 → 5.90 and
5.71 → 5.75 µs). Payload release rose from 2.33 → 30.81 and
2.46 → 31.17 µs. The measured CPU sum rose 19.9% and 15.8%. Driver
cleanup under the retained policy falls outside this sum. A frame-time
comparison needs submit-to-consumer latency and driver CPU traces in a
quiet run. Keep the placement expiry and independent pin checks intact.

**Effect on reuse.** Each percentage compares fresh encoders → reuse
within one ownership policy, series 1 / series 2. Negative means less
CPU encoding time. The last column counts Stage 7B CPU wins out of six.

| Reuse | Workload | Encoders | 7A CPU Δ | 7B CPU Δ | 7B CPU wins |
| --- | --- | ---: | ---: | ---: | ---: |
| Compute | Independent UAVs | 4 → 1 | -19.6% / -19.1% | -20.1% / -19.2% | 6 |
| Compute | PSO switch | 4 → 3 | -3.9% / -5.3% | -4.6% / -4.7% | 6 |
| Compute | Layered source | 2 → 2 | -1.8% / +0.3% | +1.2% / -1.2% | 3 |
| Compute | Layered library | 2 → 2 | +4.4% / -1.3% | -0.6% / -0.4% | 3 |
| Compute | Cooked scene | 5 → 5 | -3.3% / +2.0% | +10.7% / -1.6% | 2 |
| Blit | Textures first | 9 → 1 | +4.2% / -8.0% | -7.8% / -10.0% | 6 |
| Blit | Buffer first | 9 → 1 | -7.3% / -8.2% | -6.4% / -5.5% | 6 |
| Blit | Buffer limit | 8 → 1 | -18.0% / -17.2% | -17.8% / -17.8% | 6 |
| Blit | 16×16 round trip | 4 → 3 | +0.5% / -1.4% | -3.0% / -1.5% | 6 |
| Blit | Upload + readback | 11 → 2 | -6.4% / -6.7% | -6.1% / -6.0% | 6 |
| Blit | Cooked scene | 15 → 14 | +3.6% / -0.8% | -0.8% / -1.0% | 4 |

Independent compute and both mixed orders still save native calls and
encoding time. The measured CPU sum also fell in all six pairs for each
of those three workloads under Stage 7B. The old textures-first control
changed direction between series. No consistent amplification of reuse
by the ownership policy is established. Barriers leave the scene with
five compute encoders and only one eligible blit merge.

**Limits.** Independent compute reuse increased worst paired GPU p95
by 153.2% and 84.0% against matched A/A spreads of 0% and 10.8%.
The second buffer-first blit comparison reached +537.4% against 3.6%.
Noise also affected controls. A layered source A/A GPU p95 difference
reached 5,564.7%. The ownership scene CPU p95 increases were 19.0% and
16.5% against 23.7% and 14.0%. Treat tails as unresolved. Sampled device
allocation and uniform, readback and upload peaks were unchanged across
ownership and Stage 7B reuse pairs. Process heap grew by up to 417,616
bytes in the layered ownership comparison. The same scale appeared with
unchanged encoder counts. These snapshots cannot identify its cause.

**Reproduction.** Local `Build/MetalArch/7B/perf/` and `repeat/` each
contain `raw.csv` (147,600 command buffers including warm-ups), `pairs.csv`
(192 pairs including A/A), `summary.csv`, native and DevTool logs, XML,
process checks and `chrome.log`. The headless selections group compute
and blit separately. Each scene selection runs its own A/A and A/B.
The repeat reversed headless selection order. Eighteen invocations were
excluded based on detected contention, independently of timing results. In the local
probe, `a` and `f` enable both reuse paths under old and final ownership.
`c` and `b` disable compute or blit reuse under old ownership. `C` and `B`
do the same under final ownership. The probe patch stays local.
After reverting it, the Engine tree matched `642247832`. All six Release
targets passed 91/91 cases (`clean.xml`). Tracy was restored to AUTO.

### Stage 7C: Centralize readback staging and submission retirement

- [x] Compare UE readback allocation and deferred release with the Stage 7B
  callback. Give the pool sole responsibility for bounded staging reuse.
- [x] Keep buffer admission independent, share blocking and asynchronous
  failure handling and retire replay owners before signal publication.
- [x] Measure native allocation and retirement costs, verify pressure,
  cancellation, failed submissions and gated placement reuse. Keep full
  binding submission.

#### Stage 7C evidence

**Ownership.** UE 5.8.4 `MetalRenderTarget.cpp` uses
`CreatePooledBuffer` on its buffer-backed surface read path and calls
`DeferredDelete` after conversion. `MetalRHI.cpp` processes deferred
objects and `MetalBuffer.cpp` owns native storage reuse. Durin already
knows when each submitted copy completes. The submission payload resolves
readbacks and timing, then releases its dependencies before the handler
locks the timeline and publishes completion. No extra worker, idle wait
or deferred queue is needed. Replay still pins placed wrappers through
GPU use. Independent native handles still pin ranges.

The [readback pool](../../../Runtime/Rendering/RHI/RHIResourceViewsAndTransfers.md)
shares eight idle slots and 16 MiB across both sources. Only buffer copies
reserve in-flight capacity. Texture copies take exact sizes. Larger buffer
reuse charges actual capacity. A texture cannot inflate a later smaller
buffer reservation. Misses allocate outside the lock. Failed copies bypass
reuse, including failed blocking reads. Idle entries stay until reused or
the pool is destroyed. A full cache of unrelated sizes can still miss.

**Release diagnostics.** Apple M4, base `d03ee1d5f` plus this change.
Use the [Stage 7B protocol](#stage-7b-release-comparison) with both encoders
reused and full bindings throughout. Compare dedicated texture staging
against pool reuse in the same binary. The buffer path and retirement
order stay fixed. Two series per workload, each with three A/A and three
alternating A/B pairs, 30 warm-ups and 120 samples per side. The second
series ran the scene first. Chrome was allowed. Eight invocations with
other detected contention were excluded. Treat all timings as diagnostic.

Counts and requested bytes cover new native readback buffers in measured
recordings, excluding standalone work. Times in µs compare dedicated → pooled
as the median of three run medians. Release times cover payload clearing
after result delivery. They exclude driver cleanup, readback CPU copies,
timeline publication and command buffer waits.

| Workload | Allocations | Bytes | Texture allocations | Encode 1 | Encode 2 | Release 1 | Release 2 | GPU 1 | GPU 2 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| textures first | 8 → 1 | 32 → 4 | 8 → 0 | 27.42 → 14.29 | 23.06 → 13.50 | 3.46 → 1.12 | 3.96 → 1.21 | 3.38 → 2.38 | 2.25 → 2.38 |
| buffer first | 8 → 1 | 32 → 4 | 8 → 1 | 27.79 → 14.35 | 23.29 → 13.58 | 3.50 → 1.12 | 3.81 → 1.21 | 3.52 → 2.12 | 3.25 → 2.17 |
| upload | 8 → 1 | 32 → 4 | 8 → 0 | 32.75 → 20.29 | 27.50 → 17.73 | 4.17 → 1.83 | 4.46 → 1.96 | 3.17 → 3.25 | 3.13 → 3.17 |
| roundtrip | 1 → 0 | 1024 → 0 | 1 → 0 | 11.58 → 8.38 | 10.90 → 8.25 | 1.00 → 0.12 | 1.00 → 0.12 | 5.38 → 5.38 | 5.38 → 5.38 |
| buffer limit | 0 → 0 | 0 → 0 | 0 → 0 | 6.58 → 6.77 | 6.46 → 6.38 | 0.21 → 0.25 | 0.21 → 0.21 | 3.50 → 3.50 | 2.21 → 2.21 |
| scene | 0 → 0 | 0 → 0 | 0 → 0 | 146.46 → 151.96 | 150.40 → 147.46 | 29.06 → 30.21 | 29.58 → 30.46 | 893.56 → 887.17 | 893.83 → 910.65 |

Nine concurrent copies use eight idle slots. The last copy allocates
once per warmed batch. Its source depends on order. The 16×16 path
removes the recorded allocation and the subsequent blocking read reuses
returned staging. Both mixed orders lowered encoding and payload clearing
medians in all six pairs. Sampled device allocation and per-recording
payload peaks stayed equal. The first round trip had an 80,032-byte
process heap increase. Tail noise remains high, including +78.1% GPU p95
on that round trip against 4.1% A/A variation. No GPU speedup is claimed.

**Scene attribution.** The 11 measured recordings contain no readback
leases. Scene encoding changed direction between series. A separate
instrumented run timed each collection cleared by the final payload over
720 measured iterations. Summed per iteration, median clearing time was
23.81 µs including clock overhead. The largest component was the 15 upload
buffers at 16.96 µs. Replay owner release took 1.75 µs. The empty readback
collections took 0.29 µs. These independent medians need not add up.
Investigate upload reuse separately before changing the submission model.
Keep full binding submission and the Stage 7B placement lifetime.

**Artifacts.** `Build/MetalArch/7C/perf/` and `repeat/` each contain
28,800 records including warm-ups in `raw.csv`, 36 pairs in `pairs.csv`,
`summary.csv`, process logs and XML. `breakdown/costs.csv` holds the
separate collection timings. Both temporary probes were removed and the
Engine diff checked against its pre-probe copy.

**Correctness.** The six Metal targets passed 92/92 in Debug with RHI
validation, diagnostics and Metal API validation on, and 92/92 in Release
with all three off (`7C/debug-on.xml`, `7C/final.xml`). Coverage includes
sync reuse after asynchronous completion, native failure, unsubmitted
cancellation, mixed admission and a 16 MiB texture followed by a full
buffer budget. The unchanged gated placement test passed 200/200 Release
iterations (`7C/placement-native.log`), 400 inline/threaded handoffs with
immediate recovery after the first post-completion flush. Tracy was
restored to AUTO.

### Stage 7D: Bound upload staging reuse by submission lifetime

- [x] Compare UE upload pooling and range retirement. Keep staging independent
  of readback admission, placement and uniform versions.
- [x] Measure packing within a recording separately from reuse after GPU
  completion. Bound idle storage and keep large transfers independent.
- [x] Verify byte preservation, cancellation, failure, in-flight isolation,
  standalone ordering and deterministic placement retirement. Keep full bindings.

#### Stage 7D evidence

**UE comparison.** UE 5.8.4 `MetalTexture.cpp` allocates pooled shared
buffers for texture updates and schedules deferred deletion.
`FMetalSubBufferRing::Commit` in `MetalBuffer.cpp` captures the written
range and advances the read position on completion. Durin already has a
payload per command buffer and can have sealed, canceled and in-flight
work at the same time. Keep ownership local to each payload. No shared
write cursor, wrapping logic, fence polling or extra deletion queue.

**Release experiment.** Apple M4, base `139a61d2f` plus this change.
Hold readback caching, encoder boundaries, full bindings, replay storage
and placement policy fixed. Compare four policies in one temporary
binary. A allocates the requested size on every upload. P packs into
new 4 KiB pages per recording. W reuses whole 4 KiB pages with one
upload per page. F combines packing with page reuse. A/P isolates packing
without reuse, P/F isolates reuse with packing and W/F tests the
incremental value of packing on a warm pool. All controls share the same payload layout.

Repeat the [Stage 7C](#stage-7c-evidence) mixed upload and cooked scene
cases under threaded Release with Tracy, diagnostics and both validation
layers off. The mixed case writes a buffer and a texture, then verifies
both through readback. The scene verifies prepared and demand pixels.
Each series includes A/A, P/P and W/W controls. Each pair runs in AB,
BA, AB order with 30 warm-ups and 120 measured iterations per side.
Exclude whole invocations with competing work detected by the process
monitor. Chrome is allowed, so all timings are diagnostic.

Encoding starts after command buffer acquisition and ends after encoder
closure and compute reset. Retirement includes pool return and payload
clearing after readback and timing delivery. It excludes driver cleanup,
timeline publication and waits. Sum the 11 recordings in each scene
iteration before taking medians. Report the median of three run medians
in µs per series. Capacity sums logical staging lengths across recordings,
including any page reused within the iteration. It does not measure
physical residency.

**Policy decision.** Keep whole-block reuse (W). Successful command
buffers return blocks once under one pool lock. Readbacks, uniforms and
placement never enter this pool. Failed submissions and discarded
recordings release staging without recycling. The payload clears all
remaining references outside the pool lock before timeline publication.
Standalone texture updates use the same retirement payload. The command
can retain a native handle beyond completion without further GPU access.

The 15 scene uploads total 600 bytes across 11 recordings. On a cold pass
packing reduces 15 native allocations to six. On a warm pool both W and F
need zero new allocations. F cuts summed logical capacity from 60 to 24 KiB
and saves about 0.4 µs of retirement time. Its combined creation, encoding
and retirement median improves in only one of six scene pairs. The mixed
case saves one block with little change in retirement time. Remove the
page cursor, alignment arithmetic and slice offsets. Each copy uses an
exclusive buffer at offset zero. The selected 16-block idle limit covers
one measured burst. It bounds idle logical capacity to 64 KiB per queue,
without limiting work in flight. Requests above 4 KiB bypass the cache.
Large or overlapping bursts can still allocate. These are local policy
choices pending broader device measurements.

**Four-policy probe.** The arrows follow the policy order in column two.
Allocation counts exclude warm-up. The last column counts lower retirement
medians out of six pairs.

| Workload | Policies | Allocations | Logical bytes | Encode 1 | Encode 2 | Retire 1 | Retire 2 | Retire wins |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Scene | A → P | 15 → 6 | 600 → 24576 | 148.62 → 146.29 | 182.04 → 147.92 | 30.81 → 23.31 | 31.42 → 22.96 | 6 |
| Scene | A → W | 15 → 0 | 600 → 61440 | 143.31 → 115.48 | 152.52 → 115.06 | 32.10 → 4.06 | 31.98 → 4.21 | 6 |
| Scene | P → F | 6 → 0 | 24576 → 24576 | 152.00 → 115.50 | 141.94 → 119.25 | 22.77 → 3.87 | 23.13 → 3.79 | 6 |
| Scene | W → F | 0 → 0 | 61440 → 24576 | 118.98 → 121.79 | 117.00 → 117.85 | 4.38 → 4.00 | 4.31 → 3.92 | 6 |
| Scene | A → F | 15 → 0 | 600 → 24576 | 143.50 → 114.11 | 147.81 → 118.38 | 32.54 → 3.92 | 31.92 → 3.96 | 6 |
| Mixed | A → P | 2 → 1 | 8 → 4096 | 20.31 → 18.75 | 20.33 → 18.35 | 1.83 → 1.56 | 1.88 → 1.50 | 6 |
| Mixed | A → W | 2 → 0 | 8 → 8192 | 20.54 → 16.23 | 20.42 → 16.25 | 1.83 → 1.12 | 1.88 → 1.12 | 6 |
| Mixed | P → F | 1 → 0 | 4096 → 4096 | 18.44 → 16.08 | 18.33 → 16.17 | 1.54 → 1.12 | 1.54 → 1.12 | 6 |
| Mixed | W → F | 0 → 0 | 8192 → 4096 | 16.21 → 16.06 | 16.02 → 16.04 | 1.12 → 1.12 | 1.12 → 1.12 | 1 |
| Mixed | A → F | 2 → 0 | 8 → 4096 | 20.27 → 15.92 | 20.40 → 16.17 | 1.96 → 1.08 | 1.85 → 1.12 | 6 |

**Final check after removing packing.** Repeat A versus W twice in the
simplified implementation with separate A/A controls. Each workload
has six measured pairs. Both encoding and retirement medians improved
in all six in each workload. Keep full binding submission. Every measured
scene iteration retained five compute, fourteen blit and thirteen render
encoders with 146 shader setters. All 720 warmed pooled scene samples
avoided new native staging allocations. The requested transfer size
remained 600 bytes. A 4 KiB logical block per small upload increases
capacity relative to exact sizing. In-flight capacity scales with
concurrency beyond the idle cache cap.

| Workload | Series | Allocations | Encode µs | Retire µs | GPU µs |
| --- | ---: | ---: | ---: | ---: | ---: |
| Scene | 1 | 15 → 0 | 141.58 → 114.13 | 31.96 → 3.92 | 874.86 → 880.81 |
| Scene | 2 | 15 → 0 | 146.85 → 117.73 | 29.83 → 3.79 | 893.90 → 883.71 |
| Mixed | 1 | 2 → 0 | 20.54 → 16.17 | 1.83 → 1.12 | 5.15 → 3.21 |
| Mixed | 2 | 2 → 0 | 18.12 → 15.31 | 2.12 → 1.25 | 5.25 → 5.25 |

Scene retirement fell about 87% in both series. This covers all payload
clearing. The previous upload-only breakdown used a different timer.
The scene CPU encoding p95 rose by up to 50.7% against 27.7% A/A
variation in series 1. Scene GPU p95 rose by up to 34.0% against 24.1%
in series 2. Sampled peak device allocation stayed equal. Peak process
heap changed by +704 and −720 bytes for the scene. The diagnostic runs
support bounded reuse for lower allocation traffic and retirement cost.
They leave timing acceptance, tails and frame-rate impact open.

**Artifacts.** Under `Build/MetalArch/7D/perf/`, the screening series
and `repeat/` have 86,400 recordings each. The simplified comparisons in
`final/` and `final/repeat/` have 21,600 each. Counts include warm-ups.
Each directory contains `raw.csv`, `pairs.csv`, `summary.csv`, native and
process logs and XML. The local final probe uses `f` for W. Twelve whole
invocations were excluded for detected contention. The first scene
counter initially expected twice the iterations per invocation. The
complete 1,800 iterations each had 11 recordings, so the script was
corrected and the data retained. Both temporary probes were reversed and
the Engine changes checked against the uninstrumented implementation.

**Correctness.** All six targets passed 93/93 on the simplified code
in Debug with RHI validation, diagnostics and Metal API validation on
and in Release with all three off (`7D/final-debug.xml` and
`7D/final-release.xml`). Coverage includes exclusive in-flight blocks,
success reuse, failure discard, abandoned recordings, standalone and
explicit pitched uploads, layered and volume copies. With probes removed,
the original placement test passed 200/200 Release iterations
(`7D/placement-native.log`). All 400 inline/threaded handoffs preserved
17 and 29 and recovered at the first post-completion flush. No thresholds,
barriers or placement leases changed. Release Tracy was restored to AUTO.

### Stage 7E: Unify submission ownership and staging lifetimes

- [x] Review Stages 7B–7D against UE 5.8.4 queue and staging ownership.
- [x] Transfer dependencies once and release them before publishing
  completion or cancellation.
- [x] Verify Placement under pressure with unchanged gates and timeouts.
- [x] Validate upload reuse and readback admission in Debug and Release.
  Keep full binding submission. Dirty binding commits remain deferred.
- [x] Compare Release handoff, completion and warm leases against Stage 7D.
  Recheck Placement after removing the probes.

#### Stage 7E evidence

**UE comparison.** In UE 5.8.4, `MetalSubmission.h` groups queue work,
sync points and batched results in `FMetalPayload`. In `MetalSubmission.cpp`,
`ProcessInterruptQueue` checks native completion, resolves results, signals
events and deletes the payload. `MetalTexture.cpp` and `MetalRenderTarget.cpp`
use pooled transfers with deferred release. Durin keeps the distinction
between submission and allocation policy. Its Placement contract requires
the payload to drop replay references before publishing the timeline
result. Destruction of the native handler can occur later.

**Review and changes.** The context previously assembled independent command
and owner pairs for texture updates, queued texture reads and presentation.
Sealed batches copied the owner into the callback and held another reference
until submission returned. Cancellation abandoned requests but published
the canceled signal before the batch members released their dependencies.

- Use one pending submission for recorded and standalone work. Share the
  active or standalone selection across asynchronous texture transfers.
  Transfer the payload to the callback during registration. Keep blocking
  reads stack-owned and callback-free when diagnostics are off.
- Resolve requests and release the payload outside the timeline lock.
  Drop unsubmitted dependencies before canceling their signals. Preserve
  Stage 7B's native reference policy, including independent Placement pins.
- Store both pools on the queue. Every lease is scoped to a context,
  sealed batch or handler holding that queue. Remove the separate shared
  pool owner per read. Centralize native shared allocation failure handling.
  The upload pool recycles only successful batches. Readback admission,
  copy results and lease return still follow Stage 7C.
- Restrict the state cache to capturing uniform allocation versions.
  It no longer depends on submission internals. Encoder reuse and full
  binding commits are unchanged.

**Validation.** Apple M4, macOS arm64, base `88a3c53e5` plus this change.
Local reports and native logs are in `Build/MetalArch/7E/`. The cancellation
test now observes the signal from the replay owner's deleter. It must still
be pending there and canceled when the context returns.

All 93 cases passed in both DurinEditor presets (`debug.xml` and
`release.xml`). Debug enabled RHI validation, diagnostics and Metal API
validation. Release disabled all three. The six targets were
`MetalBindingPlanTests`, `MetalRHIHeadlessTests`, `MetalTypedGraphicsTests`,
`MetalCookedScenePreparationTests`, `MetalSceneQualificationTests` and
`MetalSkyLightingTests`.

Release ran the unchanged Placement handoff case 200 times with RHI
validation, diagnostics and Metal API validation off (`placement-native.log`).
All 400 inline and threaded handoffs blocked reuse while gated, preserved
17 and 29, and reclaimed the 32 MiB range on the first resource flush
after completion. No retries or timing qualification.

#### Stage 7E Release comparison

**Scope.** Compare the actual Stage 7D (`88a3c53e5`, D) and Stage 7E
(`57d7620f7`, E) trees with temporary probes. Apple M4, macOS arm64,
`MacOS-arm64-Release-DurinEditor`, threaded Metal, one CTest job.
Tracy, diagnostics, RHI validation and Metal API validation off. Keep
whole-block uploads, readback cache limits, encoder reuse, full binding
commits and native Placement pins fixed. Differences include all Stage
7E changes. The comparison cannot isolate the cost of one reference count.

**Method.** Run ED, DE, DE, ED in separate processes. D1/D2 and E3/E4
repeat the same binary in consecutive processes. Each process has three rounds of
30 warm-ups and 120 timed iterations per case. Sum command spans within
each iteration before taking the median and nearest-rank p95. Report the
median of each statistic across rounds, then across the four processes.
Use process-to-process variation and the signs of the four paired changes
to judge repeatability. Individual timestamps advance in roughly 42 ns
steps. Do not interpret a single step as a speedup.

- Empty submits one recorded command buffer and waits for its signal.
- Mixed writes a four-byte buffer and one RGBA8 pixel, then checks eight
  texture reads and one buffer read in the same submission.
- Standalone updates a pixel and reads it asynchronously outside a
  recording. It waits for both commands and checks the returned bytes.
- Cooked scene checks prepared versus demand pixels and shader reuse.
  Its 11 tracked commands contain 15 uploads. The blocking pixel copy
  has no callback with diagnostics off. It contributes to wall time.

Handoff includes installing the handler, accounting for pending callbacks
and clearing the sealed batch once. It excludes native commit. Completion
times the CPU interval from handler entry through the return of the queue
completion routine. This includes result delivery, retirement, timeline
publication and notification. Retirement covers upload recycling and
clearing payload references. Driver cleanup and later destruction of
handler captures are outside the interval, including any final D owner
destructor that runs after the callback. Wall time includes CPU work,
waits and output checks and can overlap completion.

**Results.** Each cell gives the median / p95 in µs per iteration.
The callback and retirement columns overlap. Medians of components
need not add to the median of their sum.

| Workload | Version | Handoff | Completion | Retirement | Wall |
| --- | --- | ---: | ---: | ---: | ---: |
| Empty | D | 0.167 / 0.270 | 1.063 / 1.437 | 0.125 / 0.250 | 17.87 / 23.90 |
| Empty | E | 0.188 / 0.250 | 1.250 / 1.584 | 0.105 / 0.229 | 24.08 / 28.08 |
| Mixed | D | 0.188 / 0.250 | 2.927 / 4.209 | 1.261 / 2.000 | 202.41 / 327.38 |
| Mixed | E | 0.188 / 0.251 | 2.781 / 4.334 | 1.167 / 2.104 | 198.16 / 321.00 |
| Standalone | D | 0.250 / 0.333 | 1.438 / 1.896 | 0.104 / 0.168 | 208.98 / 290.02 |
| Standalone | E | 0.271 / 0.354 | 1.438 / 1.875 | 0.104 / 0.188 | 205.12 / 241.23 |
| Cooked scene | D | 1.520 / 2.000 | 8.250 / 10.125 | 5.845 / 7.041 | 1462.51 / 2958.23 |
| Cooked scene | E | 1.501 / 2.063 | 8.479 / 11.272 | 6.094 / 7.835 | 1477.81 / 3230.94 |

Scene registration took 1.146 → 1.124 µs and clearing the sealed batch took
0.375 µs in both versions. Paired median handoff changes ranged from
−21.6% to +14.6%. The empty wall median rose 34.7%, while the D process
medians themselves spanned 46.9% and registration was 0.125 µs on both.
Mixed result delivery took 0.500 → 0.542 µs. Mixed callback medians moved
in both directions, from −16.6% to +8.9%.

Scene wall medians rose in all four pairs (+0.3% to +2.3%). The median
callback increase of 0.229 µs cannot explain the 15.30 µs wall difference
on its own. Check the tails in a quiet lane. Scene p95 rose for callback
time (+11.3%), recording including acquisition and sealing (160 → 183 µs)
and summed GPU execution (2385 → 2583 µs). These intervals overlap.
The GPU sum excludes the untracked blocking copy.

**Warm leases.** A separate CPU loop on the Metal device acquires eight
4 KiB leases, then resets all eight. Verify native buffer identities at
the first and last batches. No GPU copy, request delivery or cold allocation
in the measured loop. Per source and process use three rounds of 300 warm-up
and 3,000 timed batches. Divide batch times by eight. An individual clock
step is about 5.2 ns per lease. Both sources measured 31.25 ns median
round trip in both versions. Buffer p95 stayed at 36.5 ns and texture
p95 moved from 41.6 to 36.5 ns. Removing per-lease shared ownership
simplifies lifetimes without a resolved median speedup.

**Where the time went.** The last scene callback had zero uploads and
zero asynchronous readbacks. Its median share of retirement was 72.1%
in D and 69.5% in E. In a separate E probe, reset the first dependency
vector (`StorageOwners`) immediately before the ordinary payload reset.
This preserves release order and measures dropping references, vector
storage and any destruction triggered by the last reference. It adds
timestamps and an empty vector reset. Keep this series separate.

Three additional scene processes used the same warm-ups and rounds. Each
iteration dropped 14 replay storage references across 11 callbacks. The
last callback dropped one. Its replay release took 4.292 µs median and
4.917 µs p95, accounting for 97.2% of that callback's retirement and
61.9% of all retirement per iteration. Across all callbacks the corresponding
time was 4.958 / 5.792 µs, 71.6% of retirement and 51.9% of completion.
Shares are medians of per-iteration ratios. Absolute replay medians varied
from 1.834 to 5.042 µs across processes, while the retirement share ranged
from 67.8% to 72.8%. This identifies the stage where work occurs. It does
not distinguish individual destructors or prove a change in replay cost.

**Decision.** Keep Stage 7E for its ownership boundaries and cancellation
ordering. No repeatable handoff or lease speedup was established. Keep full
bindings and both encoder reuse paths. Next, separate final replay block
destruction from the release of captured RHI resources in a quiet run.
Look for redundant captures before changing any lifetime. Preserve the
release-before-signal rule and independent native Placement pins.

**Evidence limits.** Diagnostic only. Concurrent worktrees were active.
The process monitor waited for idle windows and rejected five entire
invocations when other work appeared. Chrome remained open and the sampled
Metal counters did not advance. One-second checks cannot certify exclusivity.
No threshold or peak-memory qualification was attempted. Local artifacts in
`Build/MetalArch/7E/perf/` include the patches, probes, runner, XML, native
logs, process logs, `rounds.csv`, `summary.csv`, `positions.csv` and
`replay.csv`. The comparison retained 54,000 callback records including
warm-ups and the separate attribution series retained 14,850.

**Clean validation.** Removed the temporary probes and verified the Engine
tree against `57d7620f7`. With the same Release flags, the original
Placement gate passed 200/200 times (`perf/placement-native.log`). All
400 inline and threaded handoffs rejected early reuse, returned 17 and
29 and recovered 32 MiB at the first resource flush. No retries or
assertion changes. `MetalRHIHeadlessTests` and
`MetalCookedScenePreparationTests` passed 71/71 (`perf/clean.xml`).
Restored Release Tracy to AUTO.

### Stage 7F: Separate replay capture retirement from command storage

- [x] Trace CPU list destruction and GPU resource ownership against UE 5.8.4.
- [x] Measure command block release, captured resources and repeated holds
  separately on the current Stage 7E tree.
- [x] Simplify lifetime transfer at its owner. Preserve failure, cancellation,
  intermediate submissions, full binding commits and native Placement pins.
- [x] Verify Release Placement under pressure and both replay modes.

#### Stage 7F evidence

**UE comparison.** In UE 5.8.4, `RHICommandList.cpp` executes and destroys
each command. `Translate_ExecuteCommandList` deletes the translated list
before chain close. `FRHICommandSetShaderParameters` in `RHICommandList.h`
uses views of command data. Metal uses unretained native references by
default on Mac and separates payload completion from deferred deletion.
Durin also destroys the list in `TranslateSlice`. The linear blocks in
`FRHICommandStorage` never reach Metal completion. The opaque lease
measured in Stage 7E owns `FRHIReplayResources`. Durin needs those pins
because replay can outlive callers and an intermediate submit can
outlive translation. Native handles can independently pin Placement.

**Ownership.** Both serial and parallel translators bind a resource owner
before replay. Use the existing reference transfer for shaders and adopt
each recorded slot reference through the same path. This removes a second
AddRef/Release pair for each shader and non-null slot. Advance the owned
span one slot at a time so interruption cannot release transferred slots
twice. Preserve the complete binding span for backend execution.

A Metal submission now stores its first replay owner inline and coalesces
reattachments by shared ownership identity. Distinct owners still spill
into the same payload. Never deduplicate across submissions. Cancellation
and completion keep the Stage 7E release order. Uniform allocation versions
remain separate. Keep compute and blit encoder reuse and full bindings.

**Release diagnosis.** Apple M4, macOS arm64, threaded Metal,
`MacOS-arm64-Release-DurinEditor` with Tracy, RHI validation, diagnostics
and Metal API validation off. Remeasure the current Stage 7E base
(`3322d39be`) because shared RHI sources changed since the earlier
comparison. Run the cooked scene with pixel and shader checks, using
three processes per variant, three rounds each, 30 warm-ups then 120
iterations per round. Sum spans by iteration, then take the median of
round medians and nearest-rank p95s, and the median across processes.

| CPU interval, µs median / p95 | 7E base | 7F transfer | 7F with resource hash set |
| --- | ---: | ---: | ---: |
| List execution | 117.50 / 134.17 | 122.69 / 143.67 | 129.94 / 188.46 |
| CPU command block free | 1.67 / 1.92 | 1.75 / 2.09 | 1.71 / 2.13 |
| Shared owner clear | 1.75 / 2.04 | 1.75 / 2.00 | 1.75 / 2.33 |
| Intrusive resource clear | 2.08 / 2.37 | 2.08 / 2.29 | 6.67 / 7.54 |
| Metal replay owner drop | 5.38 / 5.96 | 5.12 / 5.54 | 9.87 / 11.63 |
| Wall including waits | 1462 / 3462 | 1463 / 3395 | 1469 / 3193 |

The median iteration freed 27 CPU blocks (432 KiB). Block free measures
releasing the linear allocations and block vector. Typed command
destructors run inside list execution. Shared and intrusive clear sum
all resource sets, including the timer floor for empty sets. Isolating
the populated set in 7F gives 1.67 µs for shared owners and 2.00 µs for
intrusive references. Both include any final releases or deferred delete
enqueue. Metal owner drop includes nested final release
and container cleanup. These intervals overlap and cannot be added.
Repeated list or resource addresses across lifetimes are not identities.

**Duplicate census.** Separate passes counted 300 intrusive references to
115 distinct resources and 13 shared captures without repeats. Within
11 Metal command buffers, repeated replay holds went from three to zero
(14 → 11 total). There were also 30 uniform allocation holds with ten
within-payload repeats. Keep these distinct from replay captures. In the
census only, moving later references to a separate vector and clearing
it before the first holds in the populated set cost 0.17 / 0.88 µs
on the base and 0.21 / 0.92 µs on 7F for all 185 repeats. This isolates non-final decrements with warmed
metadata. It excludes classification and is not a predicted saving.

**Decision.** Keep direct transfer and one pin per replay owner in each
submission. Reject the temporary owning `std::unordered_set` in shared RHI.
It cut 300 holds to 115 but increased both replay and node teardown time.
The final vector preserves repeated logical slots. No general latency gain
is established. Execution median rose 4.4% and the three 7F process medians
ranged from 118 to 133 µs. Runs were grouped by build with other worktrees
active. Two invocations with detected contention were excluded. Treat
timings as diagnostic only. Local probes, process logs, raw native logs,
XML, `results.csv` and `summary.csv` are under `Build/MetalArch/7F/`.

**Correctness.** Restored uninstrumented code before testing. Release
with validation and diagnostics off passed all six Metal targets and
`RHICommandListTests`, `RHIThreadTests`, `RHIResourceTransitionValidationTests`,
`RHIResourceViewValidationTests` and `RHITransferValidationTests` (399 cases).
New coverage exercises interrupted binding replay with repeated slots,
discard of the unexecuted suffix and the release of multiple replay owners
on native failure. The original Placement gate passed 200/200 iterations
(`placement-native.log`). All 400 inline/threaded handoffs blocked reuse
while gated, preserved 17 and 29, and recovered the 32 MiB range on the
first resource flush after completion. No retries or assertion changes.

The combined `release.xml` includes the full Vulkan queue target. On Apple
M4 MoltenVK (API 1.3.334, driver `0x28a1`), nine Vulkan cases passed and
six failed at the unsupported `bSplitBarriers` prerequisite before binding
replay. The Stage 2 volume, completion and aliasing selection passed 7/7
in Release and Debug (`vulkan-release.xml`, `vulkan-debug.xml`).

Debug enabled RHI validation, diagnostics and Metal API validation.
All 399 Metal and RHI cases passed using the unaffected results in
`debug.xml` and the final 249 command list cases in `rhi-debug.xml`.
The first debug run exposed two additional validation slot owners in
the new interruption test. Destroy the executor and its validation
context before checking independent GPU ownership. The final reference
count must still return to one. Reran the 249 cases in Release as well.

The full `VulkanQueueQualificationTests` passed 15/15 in both configurations
on SwiftShader Device (LLVM 10.0.0), API 1.3.0, driver `0x1400000`, one
graphics/compute/transfer family with one queue (`swift-debug.xml`,
`swift-release.xml`). The task-local manifest and library match the
[recorded SwiftShader hashes](../2026-10/RdgRhiMultiQueueExecution.md)
(`icd.sha256`, `device.txt`). This covers native event semantics in software.
Hardware native events and Windows coverage remain open. Restored
Release Tracy to AUTO.

### Stage 7G: Consolidate uniform allocation capture per submission

- [x] Compare UE uniform binding and backing replacement with Metal replay.
- [x] Count repeated allocation owners independently of replay and slot owners.
- [x] Simplify capture without a second lookup structure. Preserve atomic
  rejection, independent submissions, version replacement and full commits.
- [x] Verify both replay modes and immediate Placement reuse under pressure.
- [x] Compare borrowed resolution, version coalescing and callback costs
  in Release and rerun the unchanged Placement gate.

#### Stage 7G evidence

**UE comparison.** UE 5.8.4 `MetalCommands.cpp` routes logical bindings
through `FMetalStateCache::BindUniformBuffer`. Its stage slots and
`ActiveUniformBuffers` set track wrappers. In `MetalUniformBuffer.cpp`,
`FMetalSuballocatedUniformBuffer::Update` refreshes constants and the
resource table. `PushToGPUBacking` defers deletion of the replaced backing.
Durin records table members as ordinary parameters and publishes the
logical table before ordered replay. A wrapper pin alone cannot preserve
the old bytes or their reference snapshot. Stage 7G kept the entire table with the allocation.
[Stage 7H](#stage-7h-evidence) narrows this to opaque sidecars. Keep full binding
commits and defer dirty binding submission.

**Decision.** The state cache borrows the uniform during batch validation.
Creation and ordered updates publish a complete allocation or fail terminally.
Only after the whole batch passes does the wrapper retain its version in
the submission. No update can interleave on the execution thread. The
wrapper remembers one vector index and checks both bounds and allocation
identity in the destination. A new payload, changed slot order or replacement
version needs no explicit invalidation. The index owns nothing and survives
vector growth. Avoid a set, an unbounded scan and submission back-pointers.
This assumes serial capture. Revisit the hint before parallel translation.
Independent sealed submissions still own their versions. Abandonment,
failure and completion follow the existing payload lifetime. Completion
drops those pins before timeline publication.

**Release census.** On Apple M4, compare `54ee54573` and 7G over 12
repetitions each of the resident demand draw in
`MetalCookedScenePreparationTests`. RHI validation, diagnostics and Metal
API validation were off, Tracy AUTO. A temporary probe assigned each
version its first position inside the payload at callback registration.
All iterations matched the prepared pixels. Per iteration, six of 11
payloads had no uniforms. The five populated vectors went from
1 / 6 / 1 / 13 / 9 to 1 / 3 / 1 / 7 / 8. Adjacent comparisons alone
would catch five of ten repeats. Total strong entries fell from 360 to
240 across 132 payloads per build. No remaining within-payload repeats
were observed. The census measures ownership only. Native allocation
counts and timing remain unqualified. Local artifacts are under `Build/MetalArch/7G/`
(`probe.py`, `before-native.log`, `after-native.log` and XML reports).

**Correctness.** Removed the probes. All 94 cases passed in each of
Release (validation and diagnostics off) and Debug (RHI validation,
diagnostics and Metal API validation on). The six targets cover binding
plans, headless Metal, typed graphics, cooked scene preparation, scene
qualification and sky lighting (`release.xml`, `debug.xml`). Both replay
modes cover rejected batches, interleaved uniform slots, reversed capture
order in a second payload, separate GPU outputs 7 and 13 across an update
and expiry of the original allocation at completion. The unchanged Release
Placement test passed 200/200 iterations (`placement-native.log`). All 400
inline/threaded handoffs prevented premature reuse, preserved 17 and 29
and recovered 32 MiB on the first resource flush after completion.

#### Stage 7G Release comparison

**Scope.** Apple M4, macOS 27.0.1 (26A434), Apple Clang 21,
`MacOS-arm64-Release-DurinEditor`, threaded Metal, one CTest job.
Tracy, RHI validation, diagnostics and Metal API validation off.
The temporary probe used the 7G tree (`17b9a212a`) and selected one
of three compiled state-cache bodies outside the timer in the same binary.

- A uses the 7F update path (`54ee54573`). Resolve takes a strong reference
  and moves it into the payload on acceptance.
- B borrows during resolution and copies once per accepted uniform into
  the payload. A and B acquire the same number of strong references for
  valid batches. Their difference includes smaller update records, move
  and destruction work and the timing of the reference increment.
- G uses the final 7G path. B to G isolates the checked index and
  reduced vector traffic together. A second invocation of A controls
  for repeatability. All variants share the 7G wrapper layout.

**Method.** Repeat the resident demand draw in
`MetalCookedScenePreparationTests`. Each process runs all four blocks,
alternating forward and reverse order over six processes per workload.
Each block has 30 warm-ups and 120 measured iterations. A normal draw
sequence makes 26 parameter updates covering 123 parameters, including
30 uniform bindings across five of 11 payloads. Stress repeats each
state-cache update 64 times with the same arguments before continuing
replay. This amplifies CPU work without adding draws, dispatches or
submissions. Both workloads check pixels and shader creation each time.

Sum intervals per iteration. Report the median of six process medians
and of six nearest-rank p95s in µs. Binding covers the entire accepted
update including scratch destruction. Completion covers the CPU call
to `FMetalSubmissionState::Complete` through resource retirement and
timeline publication. It excludes GPU execution and callback scheduling.
The first build also timed the move assignment that clears each populated
uniform vector in its original retirement order. The second build removed
that nested timer, reversed function layout and counterbalanced run order.
Use the second build for whole-path timings.

| Interval, median / p95 (µs) | A · 7F | B · borrow only | G · 7G |
| --- | ---: | ---: | ---: |
| Scene binding | 6.833 / 8.853 | 6.469 / 7.520 | 6.446 / 7.852 |
| Scene uniform release (first build) | 0.729 / 0.958 | 0.750 / 0.978 | 0.479 / 0.709 |
| Scene completion | 6.719 / 8.292 | 6.771 / 8.686 | 6.688 / 8.832 |
| Scene GPU command time | 710 / 2185 | 708 / 2048 | 705 / 2586 |
| Scene wall time | 1479 / 2769 | 1466 / 2749 | 1479 / 3317 |
| 64× binding | 268.509 / 306.814 | 258.323 / 294.084 | 252.541 / 285.394 |
| 64× uniform release (first build) | 13.000 / 14.750 | 13.073 / 14.646 | 0.499 / 0.708 |
| 64× completion | 17.917 / 23.544 | 18.197 / 22.687 | 6.771 / 8.686 |

**Binding.** G reduced normal scene owner entries from 30 to 20 and
summed vector capacity from 42 to 22 slots. Binding was faster in 5/6
pairs in each build. The second build's paired median saving of 0.373 µs
falls inside the maximum A/A spread of 1.107 µs. Under 64× repetition,
A and B held 1,920 entries while G still held 20. Borrowing lowered
binding time in all 12 stress pairs across the builds. The additional
index check and coalescing lowered it in 3/6 and 5/6 pairs respectively.
The stress result supports cheaper resolution under repetition. The
independent binding benefit of coalescing remains uncertain.

**Completion.** B to G reduced vector release time in 6/6 pairs for
each workload. The normal scene's A to G paired median release saving
was 0.270 µs against 0.460 µs maximum A/A variation. Whole completion
improved in only 2/6 normal pairs without the nested timer. Its p95
increased by 0.540 µs. Under stress all six pairs saved 10.50–11.77 µs
on whole completion, exceeding the 4.228 µs maximum A/A variation.
The benefit follows the reduction in reference drops and vector storage.
Borrowing alone showed no corresponding retirement benefit. Release
times from the first build cannot be subtracted from second-build totals.

**Decision.** Retain the checked index and borrowed resolution. The
ordinary workload establishes fewer owners without a second lookup
structure. It establishes no whole-frame or callback speedup. Continue
full binding commits. GPU and wall tails varied substantially. Chrome
GPU activity was observed, so these runs are diagnostic only. Excluded
six measured invocations with detected contention and two setup runs.
Scripts, patches, lane samples, native logs, XML, `raw.csv`, `runs.csv`
and `summary.txt` are under `Build/MetalArch/7G/perf/` and its `outer/`
subdirectory.

**Clean verification.** Removed both probes and verified a clean 7G
source tree. Release `MetalRHIHeadlessTests` and
`MetalCookedScenePreparationTests` passed 71/71 (`clean.xml`).
The unchanged Placement gate passed 200/200 iterations. All 400 inline
and threaded handoffs blocked early reuse, returned 17 and 29 and
recovered 32 MiB on the first resource flush after completion
(`placement-native.log`). Restored Release Tracy to AUTO.

### Stage 7H: Separate typed uniform members from Metal allocation ownership

- [x] Trace recording, replay and version retirement against UE 5.8.4.
- [x] Remove duplicate typed table ownership while preserving opaque sidecars,
  bound resources and ordered constant versions.
- [x] Verify member replacement and release in both replay modes, then run
  the unchanged Placement gate. Keep full binding commits.
- [x] Isolate typed table copying, counted references and version destruction
  in Release and verify the uninstrumented build.

#### Stage 7H evidence

**UE comparison.** UE 5.8.4 `FMetalSuballocatedUniformBuffer::Update`
copies the logical table in `MetalUniformBuffer.cpp`. `PushToGPUBacking`
replaces the constant backing and defers its deletion separately.
`MetalStateCache.cpp` uses `SetUniformBufferResourcesFromTables` to bind
shader-selected members. Durin resolves them earlier, during recording.

**Ownership.** This supersedes the full-table assumption in Stages 7B
and 7G. Trace from `2d5d2c041` through these distinct lifetimes.

| Owner | What must survive |
| --- | --- |
| Logical uniform | The current counted table for recording and cycle checks. An update publishes the new table before replay. |
| Ordered update command | Its independent bytes and references until `UpdateContents` runs or the command is discarded. Other backends can consume them. |
| Recorded parameters and replay | Static slots and explicit parameters both use `CanonicalizeShaderParameters`. Each selected member becomes an ordinary parameter, including the resolved target of a texture reference. `FSetShaderParametersCommand` transfers its counted references to replay before binding. Discard releases the unprocessed suffix. |
| Metal submission | The immutable native constants selected at binding, plus opaque sidecars for layouts with no typed members. Replay separately pins the actual bound views and resources. |

Metal never reads a typed table from a physical version. Creation and
ordered replacement now skip the per-version vector allocation and
reference increments for typed members. An unused member can be released
after replacement once independent owners let go. The current logical
table still owns all its members. Untyped sidecars cannot be selected
by index, so they stay with the captured version. No new lookup, tracking
or retirement path. Full commits and Stage 7G capture remain unchanged.

**Regression.** On the original backend, the extended deferred uniform
test observed two references to an unused sampler after table replacement
in both inline and threaded Debug replay (`control-native.log`). The
caller should be the only remaining owner. The test records a UAV by
member index, clears the table and rebinds only constants. It releases
the caller's view before submission. Check the unused sampler while the
first allocation is still alive, then check its expiry and GPU values
7 and 13 after completion. A separate case verifies that an opaque
sidecar survives replacement until its captured version is released.

**Verification.** Apple M4 arm64, all six Metal targets listed in the
Stage 7G evidence passed 95/95 in both Debug (RHI validation, diagnostics
and Metal API validation on) and Release (all off, Tracy off). The
unchanged Release Placement gate passed 200/200 iterations. All 400
inline/threaded handoffs blocked premature reuse, preserved 17 and 29
and recovered 32 MiB on the first resource flush after completion.
Restored Release Tracy to AUTO. Reports and native logs are under
`Build/MetalArch/7H/` (`debug.xml`, `release.xml`, `placement-native.log`).
These checks establish ownership and correctness only.

#### Stage 7H Release comparison

**Controls.** Apple M4, macOS 27.0.1 arm64, Apple Clang 21, threaded Metal,
`MacOS-arm64-Release-DurinEditor`, Tracy, validation, diagnostics and
Metal API validation off, one CTest job. On `a8fdc8534`, select one of
three allocation paths in the same binary. All keep the 7G version
capture policy and full binding commits.

- A restores the 7G copy loop from `2d5d2c041` under the 7H field name.
- N uses that loop with a null pointer for each typed entry in the
  allocation copy only. The logical table, ordered update and binding
  data remain intact. This preserves vector length, capacity and growth.
  A to N estimates non-null reference work including pointer access and
  branch effects. N to H estimates the remaining vector work.
- H uses the final 7H policy. Repeat A in a fourth block to measure noise.

For each workload and build, run six processes with alternating order,
30 warm-ups and 120 measured iterations per block. Sum intervals per
iteration and take the median across process medians and nearest-rank
p95s. Version samples follow the allocation from creation to destruction,
even across iteration boundaries. The first build measures the table
loop, preparation from shared allocation creation through native buffer
and table setup, table release including vector storage, and destruction
including native handle release and autorelease pool drain. Destruction
excludes the shared control block. The second build removes per-version
probes and restores the original allocation layout. Use it for the CPU
time of `FMetalSubmissionState::Complete` and elapsed times.

**Observed ownership.** Each resident draw sequence in
`MetalCookedScenePreparationTests` produced 18 new versions. Only four
had typed tables, each with one non-null entry. All four died outside
completion. The 11 payloads still held 20 allocation references. The
scene checked prepared pixels and shader reuse on each iteration.

A separate threaded workload extended the deferred uniform test with
32 ordered updates and captures of one 16-byte uniform per submission.
Each table contained 16 distinct samplers. Two dispatches checked
iteration-specific first and last values. All 32 versions remained
captured. Completion destroyed 31 and the wrapper kept the latest.
A copied 512 entries and dropped 496 in the callback. H copied none.
The first sampler's reference count after translation and before GPU
submission fell from 34 to two (caller and logical table). After
completion it fell from three to two across policies.

| CPU interval, µs median / p95 | A · 7G | N · null copy | H · 7H |
| --- | ---: | ---: | ---: |
| Scene table copy | 0.374 / 0.500 | 0.354 / 0.479 | 0.052 / 0.126 |
| Scene typed version preparation | 6.896 / 8.646 | 6.791 / 8.812 | 6.552 / 8.168 |
| Scene table release | 0.124 / 0.168 | 0.084 / 0.167 | 0.042 / 0.125 |
| Scene typed version destruction | 2.166 / 3.209 | 2.146 / 3.145 | 2.104 / 3.104 |
| Scene completion | 7.021 / 8.460 | 7.011 / 8.187 | 6.968 / 8.646 |
| Scene wall time | 1464 / 3147 | 1448 / 2677 | 1465 / 3316 |
| 32 updates · table copy | 4.605 / 5.627 | 4.292 / 5.210 | 0.438 / 0.667 |
| 32 updates · version preparation | 38.823 / 48.999 | 39.730 / 48.521 | 36.575 / 43.668 |
| 32 updates · table release | 1.039 / 1.291 | 0.626 / 0.874 | 0.459 / 0.686 |
| 32 updates · version destruction | 14.773 / 18.562 | 14.375 / 16.377 | 14.084 / 17.956 |
| 32 updates · completion | 14.812 / 18.520 | 14.448 / 17.355 | 14.146 / 17.688 |
| 32 updates · wall time | 260.781 / 337.438 | 260.989 / 302.520 | 255.698 / 312.625 |

**Attribution.** In both workloads H reduced the table copy and release
intervals in all six pairs. H still pays the probe clock and layout
check. In the update workload, removing non-null references saved a
paired median 0.272 µs on copy, within 0.503 µs maximum A/A variation.
Skipping vector construction and growth saved another 3.855 µs.
On release the larger component was dropping the counted references
(0.415 µs) followed by vector storage (0.167 µs). The normal scene has
too few entries to resolve individual reference operations reliably.
Preparation includes table copying and destruction includes table release.
Compare these overlapping intervals separately.

**Decision.** Keep typed resource ownership in replay. The evidence
supports less table work. Full destruction savings of 0.062 µs in the
scene and 0.668 µs under updates stayed inside A/A variation of 0.209
and 1.482 µs respectively. Without inner timers, completion improved
in 3/6 and 4/6 pairs. Paired median savings of 0.041 and 0.615 µs
were below maximum A/A spreads of 0.750 and 1.126 µs. No reliable
whole-callback or end-to-end speedup. Keep native retirement, opaque
sidecars and full bindings unchanged. Dirty binding submission stays
deferred.

These are diagnostic runs. Chrome was present with unchanged sampled GPU
counters. Exclusive GPU access was unverified. Waited for competing jobs
and excluded four busy setup runs. Scripts, patches, device and lane logs,
native output, XML, `raw.csv`, `runs.csv` and `summary.txt` are under
`Build/MetalArch/7H/perf/` and its `outer/` directory.

**Clean verification.** Removed all probes and verified the original
7H source tree. Release `MetalRHIHeadlessTests` and
`MetalCookedScenePreparationTests` passed 72/72 (`clean.xml`), including
the inline and threaded deferred dispatches, old version expiry and
opaque sidecar retention. The unchanged Placement gate passed 200/200
iterations (`placement-native.log`). All 400 handoffs blocked premature
reuse, preserved 17 and 29 and recovered 32 MiB on the first resource
flush after completion. Restored Release Tracy to AUTO.

### Stage 7I: Consolidate submission cancellation and timing ownership

- [x] Audit replay, binding, staging, timing, presentation and Placement
  ownership against UE 5.8.4.
- [x] Drop context and unsubmitted dependencies before publishing batch
  cancellation. Preserve completion and failure ordering.
- [x] Give each timing query one contribution per command buffer. Remove
  redundant interval ownership and marker scans without adding GPU waits.
- [x] Verify nesting, reuse, out-of-order retirement, cancellation and
  Placement. Defer uniform tuning and dirty commits.

#### Stage 7I evidence

**Review.** Starting at `c4b92a48f`, compare the single Metal queue with
UE 5.8.4. UE `MetalRHIRenderQuery.cpp` attaches the timestamp query to
the current command buffer. `MetalSubmission.cpp` resolves batched
queries and releases their references before signaling CPU events in
`ProcessInterruptQueue`. `MetalViewport.cpp` releases committed drawables
in a completion handler. Durin measures paired markers across command
buffers and must also handle cancellation before native submission.

| Boundary | Decision |
| --- | --- |
| Recording and replay | Keep the current replay segment available to later recordings. Each payload needs independent pins across slices. Cache slots support direct recording and delayed binding, including compute encoder restarts. |
| Sealed work | The queue owns the timeline and staging pools. A batch protects their lifetime until submission or cancellation. The callback takes the payload. Keep ordered batch preflight before the first commit. |
| Transfer and presentation | Uploads return only on success. Readback leases own reservations and results. Blocking copies borrow their stack lease. The drawable survives presentation while the viewport tracks the last command for teardown. |
| Native resources | Replay keeps wrappers and views live for unretained command buffers. Alias occupants independently pin their shared placement. Keep native handle release before placement release and payload retirement before timeline publication. |
| Timing | Keep interval aggregation on the reusable query. Each participating command buffer carries the query once. Remove the per-recording shared interval and the scan for duplicate markers. |

**Device boundary.** In UE, `RHIFinalizeContexts` finalizes and resets
contexts before reuse. `FMetalDynamicRHI::~FMetalDynamicRHI` in
`MetalRHI.cpp` waits for GPU idle and shuts down the submission pipe.
There is no corresponding Metal context `CancelPending` entry point in
the reviewed path. Durin's `RHIExit` already flushes to the GPU.
The queue now owns the native command queue and the common callback
drain. Construct the serial context with its submission state at device
initialization and destroy it after the drain. Remove the intermediate
context interface, reconfiguration, label reset and explicit cancellation
call. A pool of contexts would add no value to this single-context backend.

**Cancellation.** Durin exposes pending signals before native submission.
A discarded batch must terminate them without committing unwanted work.
The previous test detached replay before canceling.
Extend it to keep the same segment attached across a sealed batch and a
new open recording. On the original backend the replay deleter saw
`Canceled` instead of `Pending` (`control-native.log`). Destroying the
context now closes encoding, fails open timing scopes and drops cache,
active and attached references before destroying the sealed batch.
Abandonment releases each pending native command and its dependencies
before the batch takes the timeline lock. Independent owners in other
batches or submitted work retain their usual lifetimes.

**Timing.** RHI excludes query reuse while results are pending. Reset its
aggregation state at begin and reserve one outstanding result for the
end. Each seal adds a contribution for each still-open query. Ending
moves the open reference to the closing buffer, consuming the reservation.
A marker pair in one buffer therefore needs one result. Only fully covered
buffers extend the marker span. This preserves late GPU work without a
wait. The final contribution resolves the timestamps or invalidates the
result if any contribution failed. The mutex and span now live with the
query, including while idle. No separate interval allocation or lookup
is needed. Uniform policy and full binding submission stay unchanged.

**Verification.** The six Metal targets from Stage 7G passed 95/95
on Apple M4 in both DurinEditor presets. Debug enabled RHI validation,
diagnostics and Metal API validation. Release disabled all three and
Tracy. Cases cover normal shutdown draining replayed work, cancellation
during context destruction, readback capacity recovery, nested markers in
one and two buffers, out-of-order completion, failed query reuse and
native submission failure. The unchanged Release Placement gate passed
200/200 iterations. All 400 inline/threaded handoffs rejected early
reuse, preserved 17 and 29 and reclaimed 32 MiB on the first resource
flush after completion. Restored Release Tracy to AUTO. Local reports
and logs are under `Build/MetalArch/7I/` (`final-debug.xml`, `release.xml`
and `placement-native.log`). No performance claim.

### Stage 7J: Resolve GPU signals at native submission

- [x] Compare shared recording, submission and discard with UE 5.8.4.
- [x] Transfer discard authority once and remove numbered pending work.
- [x] Verify both queue models, renderer ownership and Placement retirement.

#### Stage 7J evidence

**UE comparison.** Starting at `921d291de`, compare UE 5.8.4
`Apple/MetalRHI/Private/MetalSubmission.cpp`. The submission thread
defers waits on unresolved sync points (339–352), chooses a completion
value and fills `ResolvedFence` as it builds the queue batch (438–445),
then encodes the native signal (512–529). CPU events follow result
processing in the interrupt queue (829). Durin follows that division of
responsibility. Its observable value stays zero until Metal commit returns
or Vulkan accepts the native submit. Vulkan can prepare private semaphore
values earlier.

**Shared RHI.** Keep the logical identity returned by `BeginGPUSubmission`.
RDG records dependencies before replay, retirement tracks exact uses,
and Vulkan may have to wait on another queue's pending producer. A caller
holding an observer cannot discard work. The open recorder transfers
exclusive discard authority to End. Begin only needs pipeline and queue
information. After replay binds the signal, the backend owns discard.
A discarded recording can end without any native submission, so Durin
keeps a terminal Canceled observation for that case. It cannot authorize
RDG output reuse or advance a queue. Failure still blocks ordinary retirement.

**Queue ownership.** Supersede the Stage 7I ordered preflight. Remove
numbered reservations, the pending registry and its lock, duplicate batch
signal storage, prefix scans and canceled holes. Metal records accepted
signals in commit order and advances only across observed callbacks.
Native and replay owners still retire before completion publication.
Vulkan keeps its FIFO watermark and coalesced signals. A discarded payload
returns command buffers and descriptor pools and releases allocations before
canceling all its signals under one lock. A failed queue retains its failure
outcome. See the [shared contract](../../../Runtime/Rendering/RHI/RHICommandExecution.md#recorded-gpu-submissions).

**Coverage.** Migrate the three-value out-of-order watermark case from
the application-hosted Vulkan fixture into shared RHI tests. Cover an
abandoned open recorder, End discarded during unwinding, split Metal
replay before End, sealed work before commit, rejected FIFO groups,
concurrent observation and device failure. The renderer test now tracks
both actual uses so discarding one cannot conceal an earlier GPU owner.
Uniform tuning and dirty binding submission remain deferred.

**Validation.** Apple M4, macOS arm64 DurinEditor. Reports and native logs
are in `Build/MetalArch/7J/`. Debug enabled diagnostics, RHI validation and
Metal API validation. Release disabled these switches and Tracy, then
restored Tracy to AUTO. Vulkan queue fixtures request their own validation.

- Debug `build all` passed (`final-build.log`). Both configurations passed
  552 cases across the six Metal targets, RHI command list, thread,
  transition, view and transfer validation, renderer scene and RDG allocator
  targets (`debug.xml` excluding the separate Vulkan queue target,
  `final-release.xml`). Scene comparisons ran with the default MoltenVK ICD.
- On Apple M4 MoltenVK (API 1.3.334, driver `0x28a1`), the initial Debug
  queue run passed nine cases and stopped six at the unsupported split
  barrier prerequisite. The final native selection passed 9/9 per build,
  covering discard order, pitched volume upload, readback and aliasing
  (`molten-debug.xml`, `molten-release.xml`). On the hash-checked Stage 7F
  SwiftShader ICD (API 1.3.0, driver `0x1400000`) the full queue target
  passed 17/17 per build, including inline and threaded discard checks
  (`queue-debug.xml`, `queue-release.xml`).
- The first Release run applied SwiftShader to the scene comparisons too
  (`release.xml`). Scene lighting pixels failed to differ, scene teardown
  trapped and sky energy checks failed. These suites passed on the default
  driver. See the baseline below for the remaining driver differences. Application-hosted
  Vulkan tests, hardware split events and Windows remain unqualified.
- The unchanged Release Placement test passed 200/200 repetitions. All
  400 inline/threaded handoffs blocked early reuse, preserved 17 and 29,
  and returned 32 MiB on the first resource flush after completion
  (`placement-native.log`). No delay, retries or relaxed assertions.
  This stage makes no performance claim.

#### Stage 7J SwiftShader baseline

- [x] Reproduce the Release failures on Stage 7I and isolate each cause
  without changing acceptance assertions.

**Result.** Stage 7I (`921d291de`) already exhibits the failures observed
on Stage 7J (`97050b9cb`). A clean detached build ran
`MetalSceneQualificationTests` and `MetalSkyLightingTests` with the same
Apple M4, Release DurinEditor preset, disabled diagnostics, validation and
Tracy, and Stage 7F SwiftShader environment script. The failure locations
and counts matched. All 1,884 ordered sky actual/expected pairs and 390
retained frame files matched exactly, including 174 SwiftShader files.
Those are the final files per path retained at the abort, not a count of
all draws. Both revisions passed all 17 cases on the default Metal and
MoltenVK combination.

**Wireframe spotlight.** The two-sided quad has a −X input normal and
the light is on its +X side. A fragment probe encoded the facing bit and
the signs of the input and shaded normals. The same line-mode triangle
reported front-facing on SwiftShader (−X shaded normal) and back-facing
on MoltenVK (+X). The existing two-sided flip in `SurfacePasses.slang`
therefore leaves the SwiftShader receiver facing away from the spot.
With only the opaque forward facing decision inverted for diagnosis,
59 soft-cone and 26 hard-cone pixels differed from the reference
without a spot in the inline run, up from zero. Both Vulkan graph cases passed. A
blanket inversion broke the translucent route.

**Sky energy.** Captured radiance stayed constant across the mip chain.
For a constant red value of 2, sampling the +X face at the center,
near an edge and near a corner produced 2, about 1 and about 0.5 on
SwiftShader. MoltenVK returned 2 at all three sites. The loss follows
linear filter footprints crossing cube faces. It also affects the
specified 32-pixel cube sampled into a 128-pixel output at mip zero.
Keeping the footprints inside each face restored the original energy
checks. Substituting the pre-SH9 `370403f92` cube filter with the current
operation mapping and separate BRDF entry reproduced all 1,884 deviations.
This isolates the sampling behavior independently of SH projection.
The probes identify the behavior of this ICD build. They do not identify
an internal driver revision or establish a safe production workaround.

**Culling and shutdown.** SwiftShader exposes `fillModeNonSolid` but lacks
`shaderDrawParameters`. Vulkan disables indirect draws. All 13 observed
culling checks reported one unsupported view, two or three direct draws
and zero candidates. The offscreen qualification still requires indirect
counts and a visibility readback. Its fatal missing-callback assertion
exits before world cleanup, triggering the active-scene shutdown assertion.
The separate fallback cases reached their direct-draw checks and failed
only the shared spotlight assertions.

**Receipts.** Under `Build/MetalArch/7J/baseline/`, compare `7i-native.log`
with the parent `release-native.log`. See `matches.json`, `frames.zip`
and `7i-molten.xml`. Temporary diagnostic logs use the prefixes `raw`,
`face`, `mvk`, `wire`, `seams`, `mvkseams`, `historic`, `cube-only` and
`fallback`. The diagnostic shaders were removed. SwiftShader scene parity
remains open. Keep hardware indirect-draw and cross-face energy assertions
intact and separate those gates from queue and direct-fallback coverage.

## Validation and handoff

Follow the [build](../../../Agents/BuildAndRun.md) and [test](../../../Agents/Testing.md)
workflows. Select affected suites per change and combine compatible targets.
Use `MetalBindingPlanTests`, `MetalRHIHeadlessTests`, `MetalCookedScenePreparationTests`,
`MetalSceneQualificationTests` and `MetalSkyLightingTests` for the relevant
mapping, transfer, lifetime, preparation and scene paths. Exercise inline and
threaded replay with RHI validation on and off for changed execution paths.
Distinguish native Metal validation from the RHI decorator.

For shared interfaces include RHI command and validation tests, affected test
doubles and native Vulkan transfer coverage on a supported host. A Mac Metal
pass cannot close an outstanding Vulkan gate. Reuse applicable passing results
under the [result reuse policy](../../../Agents/Testing.md#choose-execution).
Record revision, selection, environment, outcomes, artifact locations and
remaining gaps with each stage. Keep raw reports and timing samples under
ignored `Build/` or in retrievable CI artifacts.

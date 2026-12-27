# Metal RHI Architecture Alignment Plan

Summary: Simplify RHI tests and transfer contracts, then align Metal recording, resource lifetime, encoder control and binding state with UE 5.8.4.

Last reviewed: 2026-12-27

Status: Active
Completed:

## Current Status

Stages 0–3 passed their local Metal gates on Apple M4. Stage 4 is next.
[Stage 3 evidence](#stage-3-evidence) covers buffer capacity, retirement and
texture ordering, including the [Stage 0 mixed requests](#stage-0-evidence).
The [Stage 2 MoltenVK limitation](#stage-2-evidence) and native Windows
Vulkan qualification remain open.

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
| FMetalCommandContext | Coordinate RHI operations and pass boundaries | `MetalRHIContext.cpp`, `MetalCommands.cpp` |
| FMetalCommandEncoder | Control native encoder changes and invalidate affected bindings | `MetalCommandEncoder.cpp`, `MetalRHIContext.cpp` |
| FMetalStateCache | Resolve stage bindings and retain current allocation versions | `MetalStateCache.cpp` |
| Metal transfer code and readback pool | Encode native copies and own staging leases | `MetalTexture.cpp`, `MetalRenderTarget.cpp`, `MetalRHIStagingBuffer.cpp` |
| Metal submission state and completion payload | Own submission order, cancellation and GPU retirement | `MetalSubmission.cpp`, `MetalCommandQueue.cpp` |

[Metal RHI Parity](MetalRHIParity.md) owns device qualification, heap policy,
queue scheduling and cross-platform performance gates. This plan covers encoder
reuse within a command buffer. [Metal cooked preparation](MetalCookedLibrariesAndLoadPreparation.md)
owns loading, prewarming and source-free execution. Preserve its observations.
Coordinate shared validation changes with [RHI validation](RHIValidationArchitecture.md)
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
  Use the [rendering baseline](../Development/Build/RenderingPerformanceBaseline.md).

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
| Exact resource reference counts | Observe destruction after replacement/reset in the host fixture and retained GPU output after caller release in typed Metal tests. |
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
directly in its command context. See the [transfer contract](../Runtime/Rendering/RHI/RHIResourceViewsAndTransfers.md).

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
- [x] Preserve the [transfer contract](../Runtime/Rendering/RHI/RHIResourceViewsAndTransfers.md)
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

- [ ] Trace command storage, RHI resource, native handle, uniform allocation,
  heap placement and drawable lifetimes from recording to completion. Document
  which versions can change and which Metal command buffer retention mode is
  actually used before removing any owner.
- [ ] Share recording setup and sealing across explicit submissions and implicit
  render passes. Preserve externally supplied signals, implicit reservations,
  standalone transfer ordering, present, end-frame and timing boundaries.
- [ ] Give the completion payload responsibility for GPU dependencies. Remove
  redundant per-draw retention only where an existing owner covers the same
  version and lifetime. Preserve release before completion publication,
  cancellation of unsubmitted work and callback drainage at shutdown.

Exit when both replay modes preserve draw results after caller release, uniform
replacement, buffer discard and heap reuse. Exercise cancellation before submit,
failed completion, resize, present and shutdown with work pending. Verify no
early recycling or surviving retired allocations.

### Stage 5: Centralize Metal encoder transitions

- [ ] Extract a private `FMetalCommandEncoder` from `MetalCommandContext.cpp`.
  Route render, compute, transfer, present blits and timing markers through
  one authority for beginning, switching and ending native encoders.
  Preserve current command boundaries during extraction.
- [ ] Specify when render pass end, alias handoff, transition, timing sample,
  command sealing and cancellation require ending an encoder or invalidating
  state. Preserve the tracked-heap handoff guarantee before enabling reuse.
  Keep diagnostic labels independent of encoder lifetime.

Exit when alternating render, compute and copy operations preserve attachments,
UAV visibility, alias handoffs, query intervals and debug regions. Verify
diagnostics on and off and inspect native Metal validation for encoder misuse.

### Stage 6: Consolidate graphics and compute binding state

- [ ] Move pipeline changes, binding completeness, allocation snapshots and
  invalidation into a private `FMetalStateCache`. Keep shader metadata and
  immutable slot mapping independent of the Metal SDK.
- [ ] Resolve each update once while preserving whole-batch rejection before
  mutation. Share texture, sampler and buffer resolution across graphics and
  compute. Keep stage-specific native setters in the encoder. Preserve offset,
  range, array and shared-stage semantics.
- [ ] Cover pipeline replacement, encoder restart, repeated draw, partial
  rebind, uniform version change and direct versus indirect dispatch. Verify
  a rejected batch leaves the prior usable state intact at its owning boundary.

Exit when actual draws and dispatches observe the correct resources across
all invalidation cases. Confirm the context no longer duplicates binding
resolution or maintains parallel allocation arrays outside the state owner.

### Stage 7: Measure encoder reuse and close architecture acceptance

- [ ] Compare consecutive compute and blit encoder reuse against Stage 0,
  then evaluate dirty binding submission separately. Force full rebinding
  after invalidation. Never cross a required synchronization or timing boundary.
- [ ] Compare matched CPU encoding time, GPU time, encoder changes, native
  binding calls and retained memory. Keep only changes meeting the declared
  criteria with identical output. Record a decision to retain simpler behavior
  when benefit is absent. Remove experimental switches and temporary probes.
- [ ] Reconcile final evidence with the linked plans and update the owning
  [command execution](../Runtime/Rendering/RHI/RHICommandExecution.md),
  [binding](../Runtime/Rendering/RHI/GraphicsStateAndBindings.md) and transfer
  documents for implemented behavior. Remove superseded contracts and tests.

Exit when all required platform and consumer results cover the final inputs,
the mixed-request regression is closed and every retained optimization has
reproducible evidence. Record remaining work in Current Status until then.

## Validation and handoff

Follow the [build](../Agents/BuildAndRun.md) and [test](../Agents/Testing.md)
workflows. Select affected suites per change and combine compatible targets.
Use `MetalBindingPlanTests`, `MetalRHIHeadlessTests`, `MetalCookedScenePreparationTests`,
`MetalSceneQualificationTests` and `MetalSkyLightingTests` for the relevant
mapping, transfer, lifetime, preparation and scene paths. Exercise inline and
threaded replay with RHI validation on and off for changed execution paths.
Distinguish native Metal validation from the RHI decorator.

For shared interfaces include RHI command and validation tests, affected test
doubles and native Vulkan transfer coverage on a supported host. A Mac Metal
pass cannot close an outstanding Vulkan gate. Reuse applicable passing results
under the [result reuse policy](../Agents/Testing.md#choose-execution).
Record revision, selection, environment, outcomes, artifact locations and
remaining gaps with each stage. Keep raw reports and timing samples under
ignored `Build/` or in retrievable CI artifacts.

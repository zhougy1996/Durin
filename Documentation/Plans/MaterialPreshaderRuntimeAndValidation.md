# Material Preshader Runtime Evaluation and Structural Validation Plan

Summary: Admit immutable uniform programs at compilation or Cook load, then execute them without reconstructing structural proofs on every parameter refresh.

Last reviewed: 2026-12-27

Status: Active
Completed:

## Current Status

Stage 1 is next. No implementation stages have started. Baseline `47c2338a8`
completed the [initial Preshader migration](MaterialPreshader.md).
This plan owns the follow-up work. Keep that completed plan as historical
evidence. The current [runtime contract](../Runtime/Rendering/Materials/MaterialSystem.md#preshader-evaluation)
applies until its replacement lands.

## Goal

Make the Engine compiler and cooked loader responsible for executable
structure. Give the renderer one immutable program and one numerical
execution path. Work during a dirty update should depend on the values
to load, operations to execute and resources to bind. A clean read should
do none of that work.

The local reference is UE 5.8.2 CL 56702186 under
`Engine/Source/Runtime/Engine`. Compare the last-use remap and
`FixupAndCompress` in `Public/Materials/MaterialIRPreshader.cpp`, parameter
loads in `Private/Materials/MaterialUniformExpressions.cpp`, direct dispatch
and local bounds assertions in `Private/Shader/Preshader2.cpp`, and temporary
storage and deferred updates in `Private/Materials/MaterialRenderProxy.cpp`.
Durin keeps its pre-resolved inputs, independent texture refresh, finite
arithmetic policy, retained CPU snapshots and strict cooked-data admission.

## Architecture and decisions

```text
Editor MIR lowering ──┐
                      ├─> mutable candidate ─> validate and freeze ─> immutable uniform program
Bounded Cook decode ──┘                                                      │
                                                   admitted ShaderMap <─────┘
                                                          │
typed changes ─> resolved proxy inputs ─> numerical execution ─> immutable numeric snapshot
texture changes ────────────────────────────────────────────> resource bindings
                                          snapshot + bindings ─> published RHI range
```

A uniform program here means the numeric and texture declarations,
Preshader, output coverage and physical layout that must agree. It can
remain the finalized form of `FUniformExpressionSet`. Consume the builder
by move. Keep one copy of the records. Compiler-only MIR, allocation plans
and validator state die before runtime. Renderer and RHI never depend on MIR
or own validation rules.

| Boundary | Required checks and ownership |
| --- | --- |
| Decode before allocation | CookReader checks checksum, target, revisions, section lengths, overflow, record counts, total bytes, bounded reads and exact end. Preserve existing failure diagnostics and hard limits. |
| Candidate admission | Engine proves input uniqueness, shapes, addressing, initialization, output coverage, layout identity and resource limits for each newly created program. Reject before registration or execution. |
| Map and owner admission | Check target, requested entries, stage code and reflection, configuration, resource compatibility, collection layouts and current owner declarations. Recheck facts that can change independently of the program. |
| Input publication | Resolve inheritance and quality, reject stale identities or wrong types, convert numeric values within range, bind textures separately and commit batches atomically. |
| Execution and publication | Require correct buffer capacities and complete matching inputs. Detect dynamic arithmetic failure. Only successful results can be published. Keep queued draws alive through replacement and teardown. |

Do not add a mutable `bValidated`, program digest, second cache, legacy
reader, general checked/unchecked interpreter switch or permanent fallback
to the old path. Keep the fixed record representation unless a measured
problem justifies a separate format change. Defer variable-length bytecode,
in-place opcode families, JIT, incremental evaluation, asynchronous scheduling,
new numeric types and changes to scene depth policy.

## Delivery rules

- Land stages in order. Each commit must leave executable Editor and Game
  paths. Temporary sequencing below keeps the current checks until the
  type boundary and validator are in place. Remove superseded APIs and
  migrate callers together. No compatibility overloads for fixtures.
- Search Engine, Engine plugins, Sandbox and their tests for every changed
  shared symbol. Follow [build](../Agents/BuildAndRun.md) and
  [testing](../Agents/Testing.md) workflows. Use the final matrix to select
  affected rows at each stage. Preserve evidence for unchanged inputs.
- Update Current Status and checklists with tested revision, affected inputs,
  exact selections, counts, failures, skips, measurements and pending gates.
  Update the owning documents as each rule lands. Use this plan's path and
  exact stage heading for the implementation commit trailers.
- Baseline versions are compiler 35, generator 44, adapter 28, pass 42,
  binding schema 9, render layout 7 and cooked map schema 16. Review each
  producer boundary when changing semantics or records. Runtime-only
  refactoring need not invalidate unchanged products. Bump affected keys
  for changed outputs, reject obsolete formats and recook. Preserve authored
  assets. Keep CPU-only state out of GPU job keys.

## Implementation Stages

### Stage 1: Establish immutable program ownership and close execution bypasses

**Outcome** — Every callable evaluator receives a program produced by
successful admission. Structural checks still run during execution at this
stage so the ownership migration can be tested independently.

- [ ] Before editing production code, capture the baseline described below.
  Trace `MaterialPreshaderCompiler.cpp`, `MaterialCompiledLayout.cpp`,
  `MaterialShaderCompilation.cpp`, `MaterialCompilationOutput.cpp`,
  `MaterialCookedProgram.cpp`, `MaterialShaderMap.h` and all evaluation callers.
- [ ] Give the compiler and decoder an Engine-owned mutable builder.
  Consume it through a fallible finalizer that validates the candidate
  and moves storage into a read-only result. Ensure no retained builder
  reference or mutable container view can edit the executable afterward.
  Represent absent, empty-valid and failed programs distinctly.
- [ ] Carry the admitted program through translation, shader job completion,
  map finalization and Cook replay. Protect the program slot from replacement
  after map publication. Account for default/error materials, CPU evaluation
  before GPU completion, copied candidates and resident map reuse.

**Retire or adjust**

- [ ] Remove public execution of arbitrary mutable sets, mutation through
  copied finalized maps and implicit admission by `shared_ptr<const T>` or
  presence of `ShaderContent`. A candidate cannot enter a proxy or map cache.
- [ ] Change `MakeComputedFixture`, `MakeRenderFixture`, `CompileDirectUniforms`
  and `EvaluateTestUniforms` to build admitted unit fixtures where necessary.
  Use actual translation for end-to-end tests. Update Vulkan and Metal
  callers of the raw set evaluator. Rebuild both candidates in
  `InputOrderAndLoadDestinationsAreIndependent` instead of editing a live set.
  Move negative tests to the candidate boundary before closing the old API.

**Acceptance**

- [ ] Compile-time API checks or equivalent caller audits show no way to
  execute an unadmitted candidate. Failed finalization exposes no partially
  usable map. A failed copy cannot inherit publishable content. An admitted
  empty program works. Releasing the builder leaves retained results valid.
- [ ] Compiler, runtime, lifecycle and Cook round-trip tests pass. Exercise
  different valid input orders and allocations, stale bindings, queued
  replacement, clean reuse and evaluation without a ready GPU stage.

### Stage 2: Centralize structural validation at program admission

**Outcome** — One structural validator serves lowering and decoded
candidates. It never reads instance values or performs numerical execution.

- [ ] Replace `RunPreshader(nullptr, {})` with explicit structural validation.
  Separate inexpensive envelope checks needed before allocation from the
  semantic walk. Share record limits and operand descriptions with emission.
- [ ] Validate declarations, unique complete loads, input projections,
  constant lanes and padding, allowed opcodes, arity, shapes, unused operands,
  swizzles and result widths. Check offset arithmetic before narrowing,
  scratch bounds, initialized reads within a single owner, output protection,
  exact occupied prefixes, resource slots, dimensions and device limits.
- [ ] Model reads before writes so legal last-use reuse and contiguous views
  survive. Keep exact liveness and alias proofs in the allocator. A physical
  read mask cannot prove the last use of a logical value. Audit unread
  scratch and canonical padding rules individually. Drop rules that only
  constrain allocator choices without protecting semantics or the format.
- [ ] Route compilation and Cook through the same finalizer. A previously
  admitted immutable program may be reused. Recheck a tighter device limit
  without rewalking instructions. Retain independent map, stage and owner
  checks. Until Stage 3, the old executor can still check its own accesses.

**Retire or adjust**

- [ ] Remove repeated full program walks in `Finalize`, shader completion,
  `ValidateMaterialShaderMap` and resident installation for the same admitted
  object. Do not trust a serialized assertion of validity.
- [ ] In `RejectsInvalidPreshaderRecordsAndBounds`, assert rejection by
  finalization and absence of a result. Delete the second expectation that
  the interpreter safely runs a known-invalid object. Adapt
  `RejectsMalformedLayoutsAtTheBoundary`, copied-map corruption tests and
  `CookedPreshaderRejectsEveryTruncatedPrefix`. Retain exact and one-over
  cases for every independent cap and the combined byte cap.

**Acceptance**

- [ ] Demonstrate one semantic admission per new program and zero additional
  admissions for cache hits, inspection of the same admitted object or
  repeated owner binding. Use scoped test observation or a profiler.
- [ ] Exercise corrupt counts before allocation, trailing/truncated data,
  structurally corrupt records with a valid envelope and checksum, stale
  schema, invalid bindings and missing stages. None reaches registration,
  publication or execution. Valid aliased reads, fan-out and in-place
  last-use writes pass. Compare accepted results across Editor and Game.

### Stage 3: Reduce runtime evaluation to loads and numerical execution

**Outcome** — The interpreter consumes admitted records without rebuilding
lane ownership, liveness or types.

- [ ] Replace the dual-mode walker in `MaterialPreshader.cpp` with a typed
  execution entry taking required inputs, output storage and temporary
  storage. Keep direct loads, constants and arithmetic in one path. Gather
  operands before overwriting reused locations. Preserve zero padding.
- [ ] Check caller-owned capacities and dynamic input completeness at the
  boundary. Keep cheap development assertions close to physical accesses.
  Preserve finite conversion and arithmetic failure in all builds. Abort
  before publishing partial results and retry on corrected input.

**Retire or adjust**

- [ ] Delete runtime `FSlot`, `Owners`, `Read`, `Loaded`, nullable validation
  mode, output coverage scans and per-operation legality checks. Remove
  the shared validation arena when only numeric scratch remains. No
  validator tables, even for a direct read or an empty program.
- [ ] Replace tests observing internal masks and allocation order with
  numerical references. Retain `CacheTracksProgramAndRecoversAfterArithmeticFailure`,
  `NonFiniteUniformFailsEvaluationUntilCorrected`, rejected input writes,
  fallback, recovery, deferred coalescing and clean-read assertions.

**Acceptance**

- [ ] Trace zero structural walks and zero validator allocations on dirty
  or clean execution. Direct loads require no scratch or instructions.
  Verify full results for four packed scalars, mixed lanes, permutations,
  shared VS/PS values, a long chain, disjoint lifetimes and large scratch.
- [ ] Missing input, wrong dynamic type, non-finite input and finite operands
  causing overflow fail at the applicable boundary. No new range or stale
  preview is exposed. Corrected values recover. The measured 32-add chain
  still uses one output slot and 16 numeric scratch bytes.

### Stage 4: Dispatch executable opcodes directly to shared numeric kernels

**Outcome** — Each instruction selects its numerical implementation
directly. Folding and execution share arithmetic semantics.

- [ ] Keep MIR eligibility, operand shape analysis and lowering in the
  compiler. Share operation definitions with admission. Dispatch directly
  from `EPreshaderOpcode` to the relevant numeric kernel. Use the admitted
  widths and scalar broadcast information. Keep make and swizzle explicit.
- [ ] Preserve the supported subset, component order, dot accumulation,
  cross handedness, lerp arithmetic, signed zero where defined and rejection
  of non-finite results. Keep literal-only and GPU-only operations separate.

**Retire or adjust**

- [ ] Remove the runtime reverse scan of `UniformOperations`, translation
  back to `EOperator`, repeated `Describe`/shape inference and second generic
  dispatch. Remove redundant stored fields only when derivable without
  reconstructing types at runtime. Avoid duplicating fold and VM formulas.
- [ ] Keep `UniformOperationsMatchIndependentLaneReferences` and
  `LiteralOnlyRulesDoNotEnableUnsafeUniformOperations` independent of the
  implementation. Replace assertions about switch structure, enum order,
  generated arithmetic text and unrelated instruction sequences.

**Acceptance**

- [ ] Cover every supported opcode and legal width including scalar and
  vector weights, splats, permutations and aliased operands. Invalid
  combinations fail admission. Compare against independent CPU references
  and Vulkan pixels. Retain the documented RGBA16F tolerance of 0.002.
- [ ] No reverse lookup, MIR graph access or shape inference in a runtime
  trace. The same graph produces equivalent outputs and GPU requests.
  Check `CpuOpcodesDoNotAffectShaderRequests` and the shared WPO case.

### Stage 5: Publish compact inputs and simplify execution storage

**Outcome** — Resolve identity and convert parameters when they change.
The executor reads dense numeric data and owns no retained temporary state.

- [ ] Use the admitted declarations to bind an input set to its program.
  Resolve names, inheritance, typed indices and quality at publication.
  Convert a changed numeric value once to the required float lanes. Keep
  missing distinct from zero. Preserve type and identity checks on queued
  deltas, full replacement and rebind. A stale delta cannot edit a different
  input after map, parent or quality changes.
- [ ] Keep editable values in their authoring owners. Replace the proxy's
  generic numeric records with compact inputs. Keep texture references,
  samplers and fallbacks on their resource path. Commit batches atomically,
  skip unchanged values and preserve the queue and texture fences.
- [ ] Start with writes directly into the retained output snapshot and
  bounded evaluation-local scratch. Compare against one contiguous temporary
  address space plus copying the final output. Measure allocation, bytes
  copied, small cases and spill cases. Keep only one implementation. Prefer
  direct snapshot writes unless the contiguous approach gives a repeatable
  end-to-end advantage. Never retain the scratch tail.

**Retire or adjust**

- [ ] Remove per-load name/identity matching, variant unpacking and repeated
  float conversion from the executor. Do not keep both generic and compact
  numeric stores in a proxy. Preserve boundary validation for untrusted
  writes and runtime detection of computed overflow.
- [ ] Move stale-input expectations to binding and publication tests.
  Update `RejectsOutOfRangeAndMistypedParameterWrites`,
  `RecompiledParentResolvesDynamicOverrideByIdentity`, dormant overrides,
  pinned quality, copy/interpolation and mixed batch cases. Assert resolved
  values and unchanged siblings without pinning physical input positions.

**Acceptance**

- [ ] Prove unchanged inputs are not repacked per instruction or per draw.
  Numeric batches expose only final values. Resource-only updates reuse
  numeric bytes. Correct input clears restore inherited values. A pinned
  Low-only edit leaves High unchanged. Both recover after owner replacement.
- [ ] Measure retained bytes, peak temporary bytes and allocation behavior.
  No scratch allocation for direct loads, no per-instruction allocations,
  bounded spill for maximum programs and no scratch in retained snapshots.
  Recheck header, padding, alignment and exact/one-over capacity.

### Stage 6: Make cache ownership and publication explicit

**Outcome** — Program identity, binding readiness and RHI publication
have separate, observable meanings with a single lifetime owner.

- [ ] Let the immutable numeric snapshot retain its exact program through
  one owning reference. Obtain layout from that program. Preserve map
  association for draw selection and publication. Specify reuse under
  owner changes explicitly. Equal layout, stage bytecode or a matching
  ShaderBuild key never authorizes sharing values across distinct maps.
- [ ] Use the presence of the required immutable resource binding set to
  express readiness, including the no-texture case. Preserve independent
  invalidation on texture reload. Preserve the last published layout for
  RHI compatibility when the CPU snapshot has been discarded.
- [ ] Keep deferred requests coalesced. Depth eligibility is a legitimate
  synchronous consumer. Distinguish demand from duplicate execution. Keep
  queued draws, retained ranges, RHI release, cancellation, scene history
  and fallback behavior intact.

**Retire or adjust**

- [ ] Remove layout subobject address comparisons and resource vector
  length as proxies for cache state. Avoid duplicate map owners, unrelated
  flags or a per-draw structural hash. Keep GPU publication distinct from
  CPU success. Remove stale-result reuse after failed replacement.
- [ ] Replace internal pointer/array-size expectations with program identity,
  resource lifetime and execution-count assertions. Retain add/multiply
  map alternation, independent instances, texture replacement and sampler
  refresh, `TextureFenceCoversEitherOwnerOrder`, mapless deferred demand,
  shutdown and already-queued draw tests.

**Acceptance**

- [ ] For the same inputs, alternating add/multiply/add maps with identical
  GPU requests returns 0.75, 0.125, 0.75. A new program cannot inherit
  the old snapshot. Different instances of one map remain isolated.
- [ ] After first demand, clean draws cause zero evaluation and upload.
  Multiple edits before a single deferred demand yield one evaluation and
  publication. Texture-only changes cause zero numeric executions. Test
  synchronous depth checks separately, including overflow and recovery.
  Failed updates hide the new range while earlier sealed draws remain safe.
- [ ] Verify nonlinear post-process blending (0.5 × 0.5 = 0.25), texture
  fallback, quality switches, compatible buffer reuse, incompatible layout
  replacement and final owner release on Vulkan.

### Stage 7: Qualify Editor and Game and retire transitional contracts

**Outcome** — One admitted program and one evaluator serve both presets.
The final report distinguishes correctness, structural work and measured
costs.

- [ ] Audit production, plugins, Sandbox and tests for mutable execution
  entry points, old null-input validation, runtime owner masks, reverse
  dispatch, retained scratch, layout-address identity and alternate paths.
  Trace one numeric edit, one texture edit and one failed Cook load.
  Reconcile all versions and remove temporary probes and comparison paths.
- [ ] Update [runtime ownership](../Runtime/Rendering/Materials/MaterialSystem.md),
  [shader stages](../Runtime/Rendering/Materials/MaterialShaderStages.md),
  [expression building](../Runtime/Rendering/Materials/MaterialExpressionBuilding.md)
  and [editor diagnostics](../Editor/Architecture/Materials/MaterialEditorLifecycle.md)
  for changed contracts. Keep numerical rules in one runtime owner.
  Distinguish program inputs, opcodes, output storage, numeric scratch,
  admission-only work and retained bytes.

**Retire or adjust**

- [ ] Delete temporary builders exposed solely to tests, duplicate direct
  interpreters, fallback formats, synthetic equivalents of production
  compilation and checks of obsolete source spelling. Keep scoped
  qualification controls, independent arithmetic references and malformed
  candidate/archive coverage.

**Acceptance**

- [ ] Complete the matrix and comparison below on final relevant inputs.
  Verify zero runtime admissions, no extra dynamic shader jobs, stable
  clean reads and reference-correct pixels. Explain regressions and resolve
  unexplained repeatable increases before closing. Document unavailable
  platforms separately. Leave required unavailable gates open.
- [ ] Validate changed documents and all plans including archives. Record
  evidence in Current Status, check only passed items and set completion
  metadata. Leave physical archival to the normal archive cycle.

## Qualification matrix

Use registered targets in the applicable preset. Combine compatible
selections and reuse passing evidence only when relevant inputs and
environment still match. Add any newly affected shared API consumers.
The required end-to-end lane is Windows MSVC Debug with Vulkan. Migrate
Metal callers with shared APIs and record macOS results when available.

| Concern | Required evidence |
| --- | --- |
| Admission, ownership and math | `MaterialCompilerTests`, `MaterialRuntimeTests`, `MaterialFunctionTests`. Compiler and Cook rejection, bounds, independent opcode results, aliasing, static branches and packed GPU projections. |
| Lifecycle and publication | `MaterialCompileLifecycleTests`, `MaterialCompileShutdownTests`, `MaterialSceneVulkanTests`, `MaterialEditorInteractionTests`, `MaterialGraphEditingTests`, `MaterialEditingPersistenceTests`. Owner and quality replacement, diagnostics, queueing, cancellation, atomic updates and recovery. |
| Shader reuse | `MaterialShaderReloadTests`, `RenderShaderBuilderTests`, `RenderShaderCacheTests`, `RenderShaderContractTests`. Reuse and invalidation by entry, independent of CPU program identity. |
| Draw consumers | `MaterialRenderingVulkanTests`, `MaterialSceneTexturesVulkanTests`, `MaterialCollectionRenderQualificationTests`, `DirectionalShadowBaselineVulkanTests`, `PostProcessVulkanTests`, `StaticMeshRenderPreparationVulkanTests`, `WaterSurfaceRenderingVulkanTests`, `SceneImportVulkanTests`. Read back packed data, depth, mask, WPO, textures, collections and composition. |
| Packages and Cook | `MaterialPackageTests`, `StaticMeshMaterialTests`, `MaterialCookTests`. Follow [Cook replay](../Runtime/Rendering/Materials/MaterialSystem.md#cook-and-compatibility) with a fresh corpus. Run `MaterialGamePreparationTests` and `MaterialCookGameDrawTests` under Win64-Debug-DurinGame. Verify high/low edits, inherited overrides, missing/corrupt stages and no MIR or shader compiler dependency. |
| Uncovered binaries | Build `Sandbox`, `SandboxPluginBuild` and `DurinAssetTool` in Win64-Debug-DurinEditor and `SandboxGameReceipt` in Win64-Debug-DurinGame. Confirm the current native registry and required plugins. |
| Cost | `MaterialQualificationTests`, scoped CPU and GPU runs below and the opt-in dispatch replay with `DURIN_WRAPPED_DISPATCH_CSV`. Confirm the full case set ran. Investigate skips and initialization failures. |

## Measurement and evidence

- Use the [previous qualification](MaterialPreshader.md#stage-7-cost-comparison)
  as a historical reference, then capture a fresh pre-change baseline and
  final run on the same host, preset, driver, workload and cache state.
  Previous Debug medians were 9.8 µs direct, 20.5–20.6 µs for 32 adds,
  358.5–361.3 µs for 32 instances and 0.2 µs for one clean repeat.
  These are context, not timing thresholds.
- Run `FMaterialQualificationTests.NumericUniformRefresh` with distinct
  `DURIN_MATERIAL_REFRESH_CSV` files. Cover empty, direct, shared chain,
  batched edits, 32 instances, textures and clean repeats. Add a large
  scratch case. Separate game-thread conversion, render-thread execution,
  resource binding, range upload and GPU pass. Record demand, execution,
  admission and upload counts outside timed regions. Report input, load,
  instruction and output counts, allocation data when available, bytes
  copied, retained map/proxy bytes and peak scratch. Keep
  `WarmInputTiming` separate from dynamic updates.
- For `MaterialSceneTexturesVulkanTests` use `DURIN_MATERIAL_NUMERIC_TIMING=1`
  with the same 8×8 input and 4×4 draw. Keep readback outside timestamps.
  Run two independent processes per steady-state workload, eight warm-ups
  then 100 samples each. Verify indices 0–99. Report median and p95 at
  sorted indices 50 and 95. Follow [quiet-lane guidance](../Development/Build/NativeTestQualification.md#performance-qualification-and-concurrent-agents).
  Repeat noisy pairs. Label shared-host timings diagnostic and avoid
  attributing speedups to unmeasured work.
- Run `FMaterialShaderStageTests.PixelEditsHitWarmVertexCacheAndRequiredSetsAdmitAtomically`
  twice with `DURIN_MATERIAL_STAGE_DDC` set to one initially absent absolute
  directory. Record first-use backend jobs, resident hits, warm memory and
  fresh-process DDC by entry. Dynamic edits must submit no shader jobs.
- Store raw CSVs, traces and logs under ignored `Build/` or CI artifacts.
  Record paths, hardware, revision, selections, sample counts, variance,
  accepted tradeoffs and remaining risks in Current Status. Preserve
  correctness gates independently of timing.

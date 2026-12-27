# Material IR Instruction Optimization and Shader Map Ownership Plan

Summary: Give each MIR instruction one representation, optimize pure values during emission, and separate transient translation from shader map publication and shader job caching.

Last reviewed: 2026-12-27

Status: Active
Completed:

## Current Status

Proposed implementation starts at Stage 1. No implementation gates have run.
The baseline is `d47a2ee1c`, which completed the
[value architecture and compilation identity plan](MaterialIRValueArchitectureAndCompilationIdentity.md).
That work removed whole-graph normalization and retired installed maps on
shader-affecting edits. Keep both decisions. Its test results describe the
starting point only.

## Goal

Use one path from a selected compile request to validated shader jobs. A new
operation should need one concrete value definition, its semantic rules and
backend emission. A completed shader map should remain useful after all
compiler data has been released. ShaderBuild owns reuse of compiled code.

The local UE 5.8 references are `MaterialIR.h`, `MaterialIREmitter.cpp`
(`EmitPrototype`, `TrySimplifyOperator`), `MaterialIRModuleBuilder.cpp`,
`FMaterial::Translate_New` and `IsMaterialMapDDCEnabled` in
`ShaderCompilerJobCache.cpp`. UE selects cache policy by execution mode.
Durin keeps detached compilation, independent Slang stages and its own
numeric, binding and resource contracts.

### Decisions

| Owner | Responsibility after migration |
| --- | --- |
| Engine material graph builder | Resolve authored defaults, functions, static choices and source locations. Bound expansion before sharing. Freeze a detached module. |
| MIR module and emitter | Own stable typed values, ordered operands and roots. Infer legality, simplify, fold and intern at construction. |
| Entry analysis and Slang translator | Select live uses and crossings per entry, derive the shared layout, then generate stage requests. Keep straight-line dependency order while no dynamic control flow requires blocks. |
| Engine material compiler | Select the configuration, admit or join a map by ID, build missing products and validate complete results before publication. Own transient data until its last user finishes. |
| ShaderBuild | Derive job keys from effective requests, coalesce work and reuse verified memory or derived data cache (DDC) results. |
| MaterialEditor | Inspect small immutable statistics and request source on demand. Rendering and Game consume completed products without MIR. |

**Out of scope.** Preshader, uniform subgraph extraction, CPU evaluation
bytecode and corresponding layout or Cook changes belong to a separate future
plan. Do not add placeholders for them. Also exclude new persistent MIR,
translation or whole-map caches, general block scheduling and algebraic graph
canonicalization. Do not preserve retired APIs, formats for obsolete derived
products or alternate compilers for tests.

## Implementation Stages

### Stage 1: Unify request preparation and move synthetic inputs into tests

Depends on the completed baseline. Make real entry selection the only path to
analysis and stage generation. Capture comparable measurements before changing
the path.

- [ ] Record the baseline using the qualification matrix below. Trace one
  authored material and one synthetic input through capture, preparation,
  stage requests and publication. Inventory callers in Engine, plugins,
  Sandbox and their tests before narrowing exported APIs.
- [ ] Make `MaterialProgramTestFixture.h` supply explicit parameters, roots,
  static properties, target and registered entry selection. Route it through
  the same request validation and translation as authored graphs. Keep
  detached input validation callable at its actual trust boundary.
- [ ] Delete raw-module `GenerateMaterialProgramSlang` overloads, inferred
  parameter/layout reconstruction, the null-selection walk in
  `AnalyzeMaterialEvaluation` and the layout-to-declarations validator once
  migrated. Retain live unions needed for layout and interpolators. Move
  synthetic `PrepareMaterialProgram(Input)`, `TranslateMaterialInput` and
  `MakeMaterialShaderStageRequests` conveniences out of production. Inspect
  requests through the real job preparation function. Keep the editor source
  action working through the selected translation until Stage 5.
- [ ] Replace whole-module and value-list equality in `MaterialExpressionTests`
  and `MaterialCompilerTests` with checks of resolved operands, selected roots,
  bindings, stage source or program identity as appropriate. Remove module
  equality operators when unused. Move arbitrary replacement and mutable root
  arrays into isolated malformed-input fixtures. Do not export mutation hooks.

**Acceptance**

- [ ] The same selected request yields the same required variants, layout and
  diagnostics through the test fixture and normal compiler. No production
  caller invents a selection for source inspection or bypasses admission.
- [ ] `DetachedRootsRejectMalformedSchemaBeforeIndexedAccess`,
  `FailedPreparationNeverConstructsShaderWork` and both exact/one-over text
  budget tests still exercise production checks. Invalid input has no jobs or
  partial publication. Editor inspection submits no ShaderBuild work.

### Stage 2: Make concrete values the sole instruction representation

Depends on Stage 1. Give each kind one concrete type through construction,
analysis, hashing and generation.

- [ ] Define leaves and instructions directly under `FValue` and
  `FInstruction`. Put the operator and ordered arguments on `FOperator`,
  texture mode and operands on `FTextureRead`, and the signature and arguments
  on calls. Provide one checked kind query and one ordered use traversal.
  Keep optional operands bounded and inspectable without invalid indexing.
- [ ] Migrate the emitter, signatures, validation, fingerprinting, analysis
  and generator together. Delete `FOperationView`, `TOperation`, payload
  selector helpers, parallel `FArithmetic`/`FSample` wrappers and generic
  `MakeValue(Operation, Type, Uses)`. Remove casts that infer a second type
  from a payload. Share semantic checks between emission and detached input.
- [ ] Rewrite signature, swizzle, native function and texture mode fixtures to
  construct typed instructions. Keep negative arity, type, stage, malformed
  reference and source-location coverage at the first applicable boundary.

**Acceptance**

- [ ] Trace Add, TextureSampleGrad and a variable-arity call from authored
  build to Slang. Each reads one typed representation and visits every real
  operand in order. No generic payload translation survives in either project.
- [ ] Independent modules give deterministic effective output. Reversing
  subtraction, changing a gradient or changing a native body affects its
  consumers. Inactive fields, storage addresses and allocation order do not.

### Stage 3: Transfer value storage and lifetime to the module

Depends on Stage 2. Share a frozen module across asynchronous readers and
give its builder exclusive mutation rights.

- [ ] Allocate stable values in module-owned arena storage. Use module-local
  references with checked ownership and ordered edges. Keep addresses out of
  persisted identities. Destroy nontrivial payloads and variable-length data
  exactly once, including on aborted builds.
- [ ] Freeze values and roots together. Move capture, task, translation and
  diagnostic readers to an immutable module handle. Remove per-value
  `shared_ptr`, shared mutable `FValueList` storage, copy-on-write `Edit`,
  root `const_cast` and copy-then-patch workflows. Account for held storage
  while translation still lives on maps.
- [ ] Rewrite copy/mutation tests to build independent modules. Test growth,
  shared readers, invalid cross-module references, cancellation, owner
  destruction and shutdown. Keep source diagnostics independent of live
  authored objects.

**Acceptance**

- [ ] No per-node ownership control block or value-list clone remains. A
  worker can finish after its owner changes or disappears without touching
  reflected objects or freed storage. Last-reader release frees the arena.
- [ ] Maximum and nested graphs, function reuse, canceled subscribers and
  compile shutdown pass. Record allocation and retained-byte changes against
  Stage 1, including native function bodies.

### Stage 4: Simplify and share pure values during emission

Depends on Stage 3. Reduce work before entry traversal without rebuilding the
graph or weakening stage, numeric or expansion rules.

- [ ] Move authored expansion, occurrence depth, link and text charging to
  the builder before simplification. Retain independent detached bounds and
  generated-source limits. Return a value reference directly from emission.
  Delete `FOccurrence`, the handle-to-index table and related remapping.
  Carry path costs in the builder where different paths share a value.
- [ ] Resolve types and legality first, then simplify, fold and intern. Start
  with exact identities such as multiply by one and redundant projections
  where proven safe. Test signed zero, non-finite behavior, vector widths,
  invalid domains and stage-restricted inputs. Avoid approximate comparisons
  and unsafe cancellation. Preserve declared operand order and error origins.
- [ ] Replace the `CanShare` whitelist with semantic equality for pure
  operations and explicit exclusions for effects or distinct evaluation
  contexts. Verify equality on hash collisions. Include resource, sampler,
  coordinates, mode, gradients, bias, stage and interpolation semantics
  wherever applicable. Share identical legal reads and crossings. Preserve
  distinct bindings, derivative contexts and varying interfaces.
- [ ] Inline cheap literals and projections in Slang where safe. Keep locals
  for expensive shared values. Remove tests that count temporary names or
  demand distinct indices for equal reads. Split
  `DistinctCalculationsAndIndependentReadsKeepTheirIdentity` into positive
  sharing and semantic separation cases. Adapt
  `MaximumExpandedGraphRespectsInputBudget` to check work charged before
  sharing independently from final value count.

**Acceptance**

- [ ] A repeated identical sample feeding different channels emits one
  sample per applicable entry. Different gradients or bindings remain
  distinct. Identical legal crossings share a slot. Test live varying limits
  with genuinely distinct values and check rendered pixels.
- [ ] Folded and shared paths still reject one-over depth, work, link, input
  text and source sizes. A folded pixel-only input cannot enter a vertex
  expression. Diagnostics identify the correct authored expression.
  No second graph, global sort or reassociation pass exists.

### Stage 5: Separate translation lifetime from shader map publication

Depends on Stage 4. Give authored and cooked maps one runtime contract.

- [ ] Keep capture, MIR, evaluation, stage plans and generated source on the
  active compile operation. Release them after the last dependent task.
  Remove completed-map `TranslationData`, `HasAuthoredTranslation`,
  `CanReuseTranslation`, translation memory accounting and same-ID replacement
  based on translation presence. Remove post-publication capture retention
  used solely to enable that reuse. Keep pending capture freshness checks.
- [ ] Replace pointer-based stage shortcuts with ordinary request generation.
  Keep the registered map lookup before capture and the atomic final
  lookup/join that closes the race with worker publication. Validate target,
  completeness, bindings and collections before installation.
- [ ] Store only the small statistics required by the editor. Regenerate
  source on demand from a matching current request without shader submission.
  Report unavailable or stale source when reconstruction cannot match the
  displayed map. Do not attribute current edits to a previous program.
- [ ] Replace `ResidentMapGainsAuthoredTranslationWithoutChangingIdentity`
  with same-ID reuse across stripped and authored consumers. Remove
  translation pointer equality in `MaterialShaderReloadTests`. Verify work
  performed, entry invalidation and output instead. Migrate publication,
  statistics, preview, reload, eviction and Cook fixtures.

**Acceptance**

- [ ] A resident map remains usable after all translation storage is freed.
  Reusing a complete compatible map does not compile merely to populate
  editor data. Eviction cannot invalidate installed maps. Verify release
  after success, failure, cancellation and shutdown.
- [ ] Test source inspection during pending edits and after reload, failed
  analysis, stale completions and recovery. Shader-affecting edits and failed
  current requests leave fallback. Dynamic overrides continue sharing.
  Cooked Game loads and draws without MIR, editor services or ShaderBuild.

### Stage 6: Consolidate compilation identity and stage caching

Depends on Stage 5. Assign each lookup one owner. Distinguish a submitted
request, a cache hit and an actual backend compile in all measurements.

- [ ] Keep the authored ShaderMap ID for early lookup, in-flight joining,
  resident publication and Cook. Include producer versions, effective static
  configuration, registered permutations, target and selected dependencies.
  Keep dynamic values and presentation out. Remove the synthetic no-owner
  map ID branch after fixtures supply real owner identities.
- [ ] Delete translation-only `InputIdentity` and `ConfigurationIdentity`
  fields and redundant graph hashing. Preserve input bounds independently.
  Keep configuration encoding needed by the authored key. Scope `GraphKey`
  to actual concurrent capture sharing only. Delete the weak capture index
  if it has no remaining production beneficiary.
- [ ] Restrict selected program comparison to post-process blend compatibility.
  Preserve effective static behavior, layout and same-base rules. Test
  missing maps, differing overrides, equivalent instances and cooked maps
  before removing general-purpose selected digests.
- [ ] Remove Engine's `HashStageInput`, `InputHash` and previous-map code
  copying. Route effective stage requests through ShaderBuild. Preserve
  dependency selection and reload tracking. Drop stored `DependencyHash`
  where no consumer needs it. Avoid a second cache for generated sources.
  Verify complete request keys, subscriber cancellation and output admission.
- [ ] Rewrite `PixelEditsShareVertexProductsAndRequiredSetsAdmitAtomically`
  and reload tests around backend compile counts, dependencies, valid code
  and complete publication. Retain `SplitCompilationPreservesArtifactsAndRejectsMismatchedStages`
  and ShaderBuild cache corruption, source-tree and cancellation coverage.
  Remove redundant pointer, storage-sharing and zero-submission requirements
  from material tests where ShaderBuild owns the hit.

**Acceptance**

- [ ] An installed or resident hit bypasses translation. Concurrent equal
  requests share work. With verified warm stage products, a pixel-only edit
  with unchanged vertex inputs causes zero vertex backend compiles. A changed
  shared interface invalidates every affected entry. Test include reload,
  macro and factory changes, producer mismatch, forced rebuild and a fresh
  process with warm DDC. No stale or corrupt product can publish.
- [ ] Record the surviving key fields, owner, consumer and invalidation tests.
  Compare Stage 1 costs and resolve regressions at the responsible layer.
  Any proposed extra reuse mechanism needs measured evidence and a recorded
  design decision before implementation.

### Stage 7: Qualify the complete pipeline and retire obsolete contracts

Depends on Stages 1–6. Verify the architecture as shipped across all owners.

- [ ] Audit Engine and Sandbox source, plugins, tests and current guidance for
  retired APIs, mutation paths, identity encoders, pointer assertions and
  alternate compilation paths. Trace arithmetic and texture emission through
  to a rendered and reloaded product. Remove transitional scaffolding.
- [ ] Update [expression building](../Runtime/Rendering/Materials/MaterialExpressionBuilding.md),
  [material lifecycle](../Runtime/Rendering/Materials/MaterialSystem.md),
  [shader stages](../Runtime/Rendering/Materials/MaterialShaderStages.md),
  [vertex evaluation](../Runtime/Rendering/Materials/MaterialVertexEvaluation.md)
  and [editor inspection](../Editor/Architecture/Materials/MaterialEditorLifecycle.md)
  as their contracts change. Audit producer, adapter, pass and cooked schema
  revisions against the final formats.

**Acceptance**

- [ ] Complete the qualification matrix on final relevant inputs. Cover all
  ordinary EngineTests targets because shared ownership affects asset load,
  editor lifetime, publication and rendering beyond compiler tests. Include
  ShaderBuild consumers and uncovered Sandbox binaries. Record all skips,
  unsupported platforms and remaining gates. Resolve material regressions
  before closing the plan.
- [ ] Document final measurements and remaining ownership boundaries. Validate
  documentation and complete the plan only when required evidence is present.

## Qualification and handoff

Follow [build guidance](../Agents/BuildAndRun.md) and
[test guidance](../Agents/Testing.md). Search all projects in `Durin.dworkspace`
on shared API changes. Use affected targets at each stage and reuse applicable
results. Invalidate affected derived products in the stage that changes their
meaning. Verify a stale producer is rejected before reuse. Rebuild Cook data
when needed. Do not defer version changes to Stage 7.

| Scenario | Evidence |
| --- | --- |
| Small, maximum, repeated and nested graphs | Use `MaterialCompilerTests`, `MaterialFunctionTests` and `MaterialQualificationTests` including `WarmInputTiming`. Record expanded work, live values, allocations, peak and retained bytes, source size and phase times. |
| Cold build, installed hit, resident hit, simultaneous requests, fresh process with warm DDC | Isolate cache state per scenario. Count captures, translations, submitted jobs, memory/DDC hits and backend compiles by variant. Use `MaterialCompileLifecycleTests`, `RenderShaderBuilderTests`, `RenderShaderCacheTests` and `RenderShaderContractTests`. |
| Pixel edit, shared layout change, dynamic override, source reload and failure | Check required variants, bindings, backend work, diagnostics, cancellation, fallback and recovery in lifecycle, shader reload, editor interaction and shutdown suites. |
| Preview through Cook to Game | Use the [Cook replay](../Runtime/Rendering/Materials/MaterialSystem.md#cook-and-compatibility) with a static variant and dynamic texture override. Export fresh products with `MaterialCookTests` and run `MaterialCookGameDrawTests` and `MaterialGamePreparationTests` in the Game preset. Verify readback and missing/corrupt stages on the supported backend. |

Capture comparable CPU and cache measurements in Stage 1 and repeat affected
rows in Stages 3–6 and at final acceptance. Fix the corpus, build preset,
backend, hardware, cache preparation, warm-up and sample count. Record median
and p95 with raw samples under ignored `Build/` or a retrievable CI artifact.
Compare work counts first. Investigate reproducible timing or memory regressions
before accepting a tradeoff. Do not infer a performance gain from test success.

Update Current Status and checked tasks with the tested revision, environment,
selection, results, evidence location and open gates in each implementation
commit. Use the exact plan path and stage heading for commit trailers.

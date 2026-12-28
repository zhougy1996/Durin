# Material IR Value Architecture and Compilation Identity Plan

Summary: Build typed, module-owned material values, share pure computations during emission, and retire whole-graph canonicalization from compilation and caching.

Last reviewed: 2026-12-27

Status: Archived
Completed: 2026-12-27

## Current Status

Stage 5 completed on 2026-12-27. Validation used this commit's sources and fixtures
on base `8f447db84`. The two workspace projects have no remaining consumers of
the normalization APIs, legacy payloads, canonical byte fixtures or operand
ordering rules. Add and texture sampling both flow through the emitter,
typed module values, live entry walks and stage-local Slang generation.

The transient module has no serialized format. Compiler revision 29 changes
the builder identity used by translation, map lookup and Cook. The generator
(41), adapter (28), pass contract (39) and cooked map schema (10) keep their
versions because their formats and generated source did not change. A warm
request cannot bypass producer or pass checks. The runtime reader checks the
cooked product independently. No compatibility reader was added.

Stage 5 supersedes the Stage 4 retention policy. Scheduling a shader edit
clears the installation without attempting to rebind the previous graph.
Current failures share the retirement path. Canceled and obsolete results
remain distinct. This follows UE 5.8's failure behavior in `MaterialShared.cpp`
and `ShaderCompiler.cpp`. Immediate invalidation on edit is a Durin decision.

Windows MSVC validation used Vulkan and `Win64-Debug-DurinEditor` on
2026-12-27. There is no aggregate `EngineTests` target in this preset. All
89 ordinary targets registered under that directory plus
`RenderShaderContractTests` passed (4,217 cases). This excludes separate
characterization and performance suites. Five symlink cases lacked host
privileges and seven optional UI diagnostics lacked output paths.

- `MaterialCompilerTests` exercised independent 1 MiB input and generated
  source limits at the boundary and one byte over, expanded graph limits,
  stale producers, cold compilation, warm reuse and
  `SplitCompilationPreservesArtifactsAndRejectsMismatchedStages`.
- `MaterialCompileLifecycleTests`, `MaterialShaderReloadTests` and
  `AssetPackageReloadTests` covered replacement after edits, invalidation,
  failed analysis and recovery. The regular Vulkan run included material
  scene, scene textures and rendering. The skipped
  `FInstanceDispatchVulkanTests.WrappedDispatchAcrossViews` passed separately
  with inline RHI and `DURIN_WRAPPED_DISPATCH_CSV` (diagnostic timings only).
- `MaterialCookTests` compiled the SampleTint preview and verified that the
  leaf shared the static parent's map while selecting its own blue texture.
  With the fresh `DURIN_MATERIAL_GAME_CORPUS_DIR` export,
  `Win64-Debug-DurinGame` passed all 10 cases in `MaterialCookGameDrawTests`
  and `MaterialGamePreparationTests`, including Vulkan readback and missing
  or corrupt stages. The Game build also caught an editor-only namespace
  import, now scoped to the editor.
- Built `Sandbox`, `MaterialQualificationTests`,
  `MaterialCollectionRenderQualificationTests` and
  `MaterialCreationQualificationTests`. No Windows material gates remain.
  Metal requires macOS and was not run.

Stage 4 completed on 2026-12-27. Preparation analyzes
entry roots in definition order against the captured module. Pixel walks
allocate shared crossings and vertex walks consume their inputs. The live
union drives layout, context and statistics. Stage source uses local symbols.
Selected identity hashes live values and projected references. Normalization
revision 28 and generator revision 41 invalidate earlier derived products.

Removing the second graph also retired `NormalizeSelectedGraph`, `MIR::Normalize`
and `FNormalizationResult` ahead of Stage 5. Detached validation still rejects
malformed unused values. Domain and varying limits apply to live uses.
At this stage compatible installations survived failed analysis. Stage 5
removed this exception. Tests now check selected identity, source, bindings,
freshness and replacement instead of requiring rewritten roots or empty maps.

Stage 4 validation used `8f447db84` on base `0c99867c7`,
Windows MSVC `Win64-Debug-DurinEditor`, Vulkan, 2026-12-27.

- 614 cases passed across `MaterialCompilerTests`, `MaterialCompileLifecycleTests`,
  `MaterialShaderReloadTests`, `MaterialSceneVulkanTests`, `MaterialCookTests`,
  `MaterialRuntimeTests`, `MaterialFunctionTests`, `MaterialPackageTests`,
  `MaterialSceneTexturesVulkanTests`, `MaterialRenderingVulkanTests`,
  `MaterialEditorInteractionTests`, `WaterSurfaceRenderingVulkanTests`,
  `WaterZoneVulkanTests`, `AssetPackageReloadTests`, `MaterialEditingPersistenceTests`,
  `MaterialGraphEditingTests` and `MaterialCompileShutdownTests`. The optional
  `WrappedDispatchAcrossViews` replay skipped without `DURIN_WRAPPED_DISPATCH_CSV`.
- Built `Sandbox`, `MaterialQualificationTests`, `StaticMeshTests`,
  `StaticMeshMaterialTests`, `StaticMeshSceneVulkanTests` and `ThumbnailVulkanTests`.
- Metal requires macOS. The full EngineTests run and editor-to-cooked smoke
  test were deferred to Stage 5.

Stage 3 completed on 2026-12-27. Each build owns one
`FValueEmitter`. It validates operands and stages, charges expansion costs,
folds eligible operations and interns pure values using ordered module indices.
Build handles retain per-occurrence depth even when a deep folded branch and
a shallow literal share storage. Root binding charges the final link and
resolves the handle. Parameter values own their binding keys. Native calls
compare definitions on identity matches. Normalization revision 27 removes
post-build sharing. Stage 4 subsequently removed selection-time graph copying.

Stage 3 tests cover independent reads, explicit interpolators, native body
changes, restricted-stage scalar normalization and separate node, link, text
and depth boundaries before simplification. The native source invalidation
test now emits fresh calls for each body and checks the affected shader stages.

Stage 2 completed on 2026-12-27. Modules share immutable,
address-stable typed values across snapshots. Instruction operands refer to
earlier values by module-local index. Named operands provide the ordered uses
for traversal and hashing. Only the private builder assembles graphs.
Normalization revision 26 introduced the new value kinds.

Stages 2 and 3 each ran the following checks on Windows MSVC
`Win64-Debug-DurinEditor`, Vulkan, 2026-12-27. Stage 2 tested `f69baf35a` on
base `ba8a6e54b`. Stage 3 tested `0c99867c7` on base
`f69baf35a`.

- 422 cases passed across `MaterialCompilerTests`, `MaterialCompileLifecycleTests`,
  `MaterialShaderReloadTests`, `MaterialSceneVulkanTests`, `MaterialCookTests`,
  `MaterialRuntimeTests`, `MaterialFunctionTests`, `MaterialPackageTests`,
  `MaterialSceneTexturesVulkanTests`, `MaterialRenderingVulkanTests`,
  `MaterialEditorInteractionTests`, `WaterSurfaceRenderingVulkanTests` and
  `WaterZoneVulkanTests`. The optional `WrappedDispatchAcrossViews` replay
  skipped because `DURIN_WRAPPED_DISPATCH_CSV` was unset.
- Built `Sandbox`, `MaterialQualificationTests`, `MaterialCompileShutdownTests`,
  `MaterialGraphEditingTests`, `StaticMeshTests`, `StaticMeshMaterialTests`,
  `StaticMeshSceneVulkanTests` and `ThumbnailVulkanTests`.
- Metal qualification fixtures migrated but still need a macOS build.
  Full EngineTests and the editor-to-cooked smoke test remain final gates.

Stage 1 completed on 2026-12-27. At that point the compiler still selected
a graph and shared ordered pure nodes by typed hash and equality. The encoder,
legacy payload projection, canonical byte buffer and recursive operand sorting
were removed together. No persisted MIR reader needed the encoder, so its
Stage 2 deletion and the input/source budget split moved forward. Program
format 39 and normalization revision 25 invalidated earlier products.

| Producer | Consumer and lifetime |
| --- | --- |
| `BuildAuthoredShaderMapId` | Material resources and Cook look up installed, resident and in-flight maps before translation. A resident authored hit in `MaterialInterface.cpp` bypasses graph construction. Reload includes selected source dependencies in the ID. |
| `HashMaterialInput` | The capture and retained translation compare typed graph inputs. `CanReuseTranslation` also checks quality, feature level and configuration. This fingerprint stays in memory. |
| `HashSelectedMaterial` | Selected typed values, roots and configuration including active layouts feed detached map lookup with stage dependencies. Translation publishes the digest on the map for reuse and post-process blending. |
| Projected Slang request | Stage reuse follows effective source, compiler, options and dependencies. The shader cache owns persisted artifacts. |
| `MaterialCookedProgram.cpp` | Cook persists the map ID digest, pass contract, target, compilation output and stage records. It omits the capture and selected program digests. Blending therefore requires matching valid map IDs when either selected digest is unavailable. |

Validation used the Stage 1 source and fixtures in `ba8a6e54b` on base
`c5628537c`, Windows MSVC `Win64-Debug-DurinEditor`, 2026-12-27. All 295
cases passed across `MaterialCompilerTests` (141), `MaterialCompileLifecycleTests`
(40), `MaterialSceneVulkanTests` (32), `MaterialShaderReloadTests` (1),
`MaterialRuntimeTests` (74) and `MaterialCookTests` (7). Coverage includes
ordered subtraction, dead data, input text limits, native function changes,
collection edits, resident hits, preview and reload, weighted blending,
missing identities and same-base static variants. `MaterialQualificationTests`
built after removing the canonical-size metric. Performance qualification
was outside this stage. Remaining integration gates belong to Stage 5.

## Goal

Adopt the UE 5.8 division of work between value construction, analysis and
translation. Keep Durin's detached compilation, Slang projection and independent
stage products. A new operation should declare its typed operands and semantics
once, without acquiring a legacy payload record or a global ordering rule.

### Ownership and decisions

| Owner | Responsibility |
| --- | --- |
| Engine Materials, module builder and emitter | Expand authoring constructs, resolve types, report source errors, fold and share pure values. |
| MIR module | Own stable values and roots. Freeze the detached graph before handing it to asynchronous consumers. |
| Engine Materials, entry analysis | Select live uses, evaluation order, stage crossings and required bindings per entry. |
| Engine Materials, translation and ShaderMap lifecycle | Admit authored maps, validate translation reuse and project each entry into Slang. |
| Shader compilation and derived data | Reuse artifacts by the effective compile request. Keep MIR types out of lower layers. |
| Engine post-processing | Decide whether two instances can safely share one blend node. |

Determinism applies to the same effective input across fresh modules, allocation
orders and workers. Preserve declared operand order. No guarantee equates
`A + B` with `B + A`, or arbitrary algebraically equivalent graphs. Preserve
stable root and binding order, inactive input exclusion and independent stage
reuse. Never persist addresses, allocator order or hash table iteration order.

The migration replaces each owner and its callers together. Do not add a
second compiler, compatibility switches, exported conversion graphs or a
reader for obsolete derived data. Preserve authored asset semantics and
supported cook/load behavior. Rebuild invalidated derived products.

## Implementation Stages

### Stage 1: Separate compilation identity from graph equivalence

Start here. Make cache hits and blend compatibility explicit before changing
value storage. Work in `MaterialProgramCompiler.cpp`, `MaterialInputFingerprint.cpp`,
`MaterialShaderCompilation.cpp`, `MaterialProgramGenerator.cpp` and
`PostProcessSettings.cpp`.

- [x] Trace each identity from producer to lookup, publication and reload.
  Record the actual consumers and any persisted fields in Current Status.
  Keep authored lookup before capture through `BuildAuthoredShaderMapId`.
  Preserve static parameters, target, selected dependencies and build versions.
- [x] Keep the capture fingerprint local to translation reuse. Hash meaningful
  typed payload fields and ordered dependencies directly. Remove its dependency
  on `FLegacyInstructionPayload`. Preserve binding name rules, effective literal
  width and existing numeric semantics. Check that changes to native function
  bodies and collection layouts invalidate affected work.
- [x] For inputs without an authored ID, derive map identity from deterministic
  selected computation, effective layout, configuration and stage dependencies.
  Stream tagged fields with explicit lengths and local references in stable
  traversal order. Reuse existing request fingerprints where already available.
  Do not require source generation for a pre-translation lookup. Keep entry
  artifact keys scoped to actual projected source, options and dependencies.
- [x] Move blend compatibility into the existing post-process lookup. Keep base,
  location, priority, blendability and the base-material special case. Compare
  effective static program and binding compatibility for instances, excluding
  dynamic overrides. Reuse existing product identity where sufficient. Test
  missing maps and same-base instances before retiring the old comparison.
- [x] Remove `IsCommutative`, recursive pair comparison, its memoization budget
  and ordering-only header generation. Keep ordered pure sharing until Stage 3.
  Eliminate production use of canonical bytes for identity. Invalidate affected
  build keys at each incompatible change, including changes to emitted code.

**Contract and test changes.** In `MaterialCompilerTests.cpp`, split
`EquivalentTypedInputsProduceIdenticalCanonicalIdentity` into deterministic
output, inactive data and operand semantics cases. Remove swapped-byte and
whole-IR equality requirements. Retire `TypedInstructionsUseVersion38CanonicalNodeBytes`.
Keep `GuidRootOrderDoesNotChangeCanonicalIdentity` focused on observable
outputs. Extend `CodeAffectingInputsParticipateInIdentityAndRuntimeStateDoesNot`
and add direct blend tests alongside `CameraUpdatesBlendablesByIdentityAndSkipsZeroWeight`.

**Acceptance**

- [x] Warm authored lookup avoids translation. Cold and warm results agree.
  Fresh detached builds are reproducible. Changing live code or a binding
  contract misses affected caches. Dynamic values and dead computations leave
  effective program identity unchanged. A subtraction with reversed operands
  remains distinct. Swapped commutative inputs need no equality or inequality assertion.
- [x] Compatible instances blend with the expected parameter weights.
  Incompatible static variants stay separate. Reload and preview reuse cannot
  publish stale code. No cache or blend decision reads `CanonicalBytes`.

### Stage 2: Replace generic nodes with module-owned typed values

Depends on Stage 1. Replace the graph representation across producers and
consumers in one migration. Start in `MaterialIR.h`, expression build methods,
snapshot capture, signatures, validation, analysis, fingerprints and generation.

- [x] Give `FValue` a kind and authoritative result semantics. Model constants,
  parameters and dependency-free external inputs as leaves. Derive
  `FInstruction` from `FValue` for computations with dependencies. Model named
  operands for operators, transforms, texture modes and interpolation. Use
  bounded operand ranges for genuinely variable arity such as native calls.
- [x] Give each concrete operation one ordered dependency traversal. Use it for
  generic walks and fingerprinting. Use typed fields for operation-specific
  logic. Remove the payload variant, positional `Inputs`, fallback getters and
  duplicated arity tables once callers migrate. Do not mirror operands in a
  second mutable array.
- [x] Let `FModule` own address-stable storage including variable data and
  destruction of nontrivial payloads. Use non-owning references inside one
  module. Transfer or share immutable ownership across capture, jobs and
  translation reuse. Keep per-entry state outside frozen values. Prevent
  cross-module edges and dangling captures by construction.
- [x] Migrate roots, custom outputs, previews, functions, test fixtures and
  direct compiler inputs. Keep literal defaults without manufacturing work.
  Validate untrusted records before reference creation. Remove public mutable
  graph assembly and tests that depend on fabricating impossible internal states.
- [x] Keep ordered sharing working during the cutover. If changing storage
  requires new sharing keys, land Stage 3's typed interning with this change
  and credit its tests there. Do not build a temporary encoder or graph copier.

**Contract and test changes.** Migrate
`SnapshotIsDetachedAndExcludesDynamicParameterValues` to release or edit the
authoring objects before consuming the snapshot. Exercise delayed completion,
cancellation and owner destruction. Replace raw node permutations with fresh
builds in different construction orders. Move malformed operand, type, cycle
and authored-only operation cases to the boundary that can receive them.

**Acceptance**

- [x] Leaf, fixed-arity, optional and variable-arity examples compile through
  capture, analysis and source generation. Invalid input yields a diagnostic
  before shader work. Shared snapshots survive concurrent read-only use.
- [x] Engine and Sandbox consumers build with one value model. No production
  adapter reconstructs `FNode`, legacy payloads or positional operand vectors.
  Stage 1 identity and blend tests pass with fresh allocation addresses.

### Stage 3: Share pure values during emission

Depends on Stage 2. Make the emitter the only owner of local simplification.

- [x] Route all legal construction paths through typed emission. Resolve
  binding keys, unused components and swizzles once. Check types and legal
  stages before folding. Preserve finite-result checks and source locations.
- [x] Intern eligible values in module-local storage by kind, result semantics,
  meaningful payload and ordered operand references. Verify structural equality
  on hash matches. Avoid recursive child comparisons. Discard construction-only
  lookup state when freezing the module.
- [x] Share constants, numeric parameters, pure operators, constructors,
  swizzles and explicitly pure native calls with matching function identity.
  Preserve distinct texture reads and explicit interpolation boundaries.
  Reuse an already shared read reference. Default new operations to independent
  evaluation until their sharing semantics are specified.
- [x] Charge expansion, links and depth before sharing or folding can hide
  oversized inputs. Keep separate limits for generated output. Delete the
  post-build `PureValues` table, deduplication keys and remapping for sharing.

**Contract and test changes.** Migrate Stage 1's
`DuplicateOrderedProductsShareOneLiveComputation` to emitter-level sharing.
Extend `DistinctCalculationsAndIndependentReadsKeepTheirIdentity` to cover
different operands, function bodies and interpolation boundaries. Keep
`NewMathConstantFoldingIsFiniteDeterministicAndSourceLocated`. Exercise
`MaximumExpandedGraphRespectsInputBudget` and
`SharedDagAtMaximumDepthRemainsDeterministic` before folding can hide costs.

**Acceptance**

- [x] Repeated pure subexpressions share a result within a module. Independent
  reads remain independent. No sharing crosses modules. Folding cannot suppress
  a required diagnostic or consume an invalid operand.
- [x] Maximum legal fan-out and depth succeed. One-over-limit inputs fail
  before job submission even when all repeated expressions could collapse.
  No pass expands a shared DAG into a tree to compare or encode it.

### Stage 4: Analyze live values per shader entry

Depends on Stage 3. Replace graph reconstruction with analysis over the frozen
module, using the existing ShaderMap layout and entry selection.

- [x] Select active attributes and required custom outputs, including defaults,
  in stable definition order. Traverse each entry's live dependencies in
  deterministic dependency order. Track visited values per relevant entry and
  stage. Separate legal stages from actual use. Avoid graph copies and renumbering.
- [x] Resolve vertex-to-pixel crossings, interpolator budgets and resource
  usage from those walks. Derive the active layout from the required union.
  Feed entry-local projections to Slang generation and selected identity
  computation. Keep unrelated entries independent of local numbering.
- [x] Remove duplicate liveness scans, root rewriting and graph-wide domain
  checks superseded by typed construction and entry analysis. Keep input
  admission separate from live-use checks. Report failures before scheduling.

**Contract and test changes.** Move
`DirectIRNormalizationPrunesDeadCodeDeterministically` to projected outputs and
active bindings. Retain invalid detached input rejection where representable.
Exercise `PackedAndIndividualInputsSharePropertyActivation`,
`ReachableInterpolatorsHaveABoundedInterface` and
`TranslationPreservesIdentityAndSelectedEntryHashes`. Rename
`FailedNormalizationNeverConstructsShaderWork` around preparation failure.

**Acceptance**

- [x] Dead roots add no source, parameters or resources. Live illegal stage
  uses fail. Defaults, custom outputs and shared vertex/pixel dependencies
  resolve correctly. A pixel-only edit preserves an unaffected vertex artifact.
  A change to a shared interface invalidates every affected entry.
- [x] Surface and post-process programs compile with deterministic projections.
  No second selected MIR graph exists. Failed analysis submits no jobs and
  preserves the last valid published map.

### Stage 5: Retire normalization and qualify the pipeline

Depends on Stage 4. Finish with a single preparation path and durable contracts.

- [x] Remove the compatibility probe on shader-affecting edits. Retire a
  failed current request through the same path as a failed capture. Verify
  invalidation for manual edits, inherited resources, reload and async failure.
- [x] Audit the removal of the normalization APIs in Stage 4. Delete any
  remaining redundant validation and obsolete format constants. Verify
  Stage 1's retired encoders and byte fixtures have no remaining consumers.
- [x] Verify the independent input text and generated-source budgets at their
  owning boundaries. Check exact limits, one-over and failure publication.
  Retain independent string, resource, depth and expansion limits.
- [x] Audit build versions, adapter schemas and cooked readers. Verify an old
  derived entry cannot satisfy a new request. Check cold compile, warm reuse,
  source reload, preview, cook and load from rebuilt products. Run
  `SplitCompilationPreservesArtifactsAndRejectsMismatchedStages` and cover
  asynchronous completion after material edits.
- [x] Update [expression building](../../../Runtime/Rendering/Materials/MaterialExpressionBuilding.md),
  [material system](../../../Runtime/Rendering/Materials/MaterialSystem.md),
  [shader stages](../../../Runtime/Rendering/Materials/MaterialShaderStages.md) and
  [vertex evaluation](../../../Runtime/Rendering/Materials/MaterialVertexEvaluation.md)
  as their contracts change. Remove obsolete guarantees from current guidance.

**Acceptance**

- [x] Search both workspace projects for retired API names, legacy payloads,
  byte fixtures and ordering promises. No compatibility path or duplicate
  representation remains. Trace one arithmetic operation and one texture
  operation from construction to emitted source through the same architecture.
- [x] Complete the validation below and record evidence for all surviving
  guarantees. Resolve regressions before marking the plan complete.

## Validation and handoff

Follow [build guidance](../../../Agents/BuildAndRun.md) and
[test guidance](../../../Agents/Testing.md). Search source and test roots in both
projects declared by `Durin.dworkspace` whenever a shared API changes. Validate
the owner and discovered consumers together. Start with affected material
cases in `EngineTests` for each stage. Include editor, shader and cook targets
when their boundaries change. Build uncovered consumers separately.

For final acceptance run the full `EngineTests` target because ownership,
publication, rendering and asset loading span suites beyond compiler filters.
Include supported GPU-backed material scene cases and an editor-preview to
cooked-runtime smoke test with a static variant and dynamic override. Record
the backend, preset, selected targets, tested revision, results and remaining
gates in Current Status. Record skipped GPU cases as outstanding until covered.
Reuse [applicable results](../../../Agents/Testing.md#choose-execution) for unchanged
inputs. Validate documentation after edits. Update status and checklists with
each implementation commit and record the exact plan and stage trailers.

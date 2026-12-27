# Material Editing and Shader Production Boundary Plan

Summary: Remove expression editing and shader production from Game while retaining reflected classes, cooked admission, parameter updates and rendering.

Last reviewed: 2026-12-28

Status: Active
Completed:

## Current Status

Ready for Stage 1. No implementation gates have passed for this plan.
Baseline `5700ce0bb` completed [Material compile/runtime separation](MaterialCompileRuntimeSeparation.md).
The earlier audit covered MIR and selected producers. The Win64 Shipping
export review still found expression menu methods, uniform builder entry
points and shader library encoding. Export presence proves availability,
not execution. Use these observations to locate owners, never as count
snapshots or a reason to remove reflected classes.

## Goal

An Editor build supports graph editing and can compile, cook and replay
products headlessly.
Game can register classes, load and validate products, resolve shared code,
evaluate parameters, prepare pipelines and draw without graph editing,
compiler jobs, cache codecs or library writers. A missing or rejected
product follows resource diagnostics and fallback. No compilation retry,
retained previous graph or remote compiler is introduced.

Follow the capability split in local UE 5.8.2. Relevant paths under
`Engine/Source` are `Runtime/Engine/Public/Materials/MaterialExpression.h`
(creation, input and Build methods), `Materials/MaterialIRPreshader.h`
(in the same public tree), `Runtime/Engine/Public/MaterialShared.h`
(uniform products) and `Runtime/RenderCore/Public/ShaderCodeLibrary.h`
(Cook and save methods). Durin retains its own product formats and module
graph. UE's Developer shader format interface covers different duties from
Durin's runtime metadata codec.

## Ownership and migration rules

| Owner | Shared consumption | Editor production or editing |
| --- | --- | --- |
| Engine | Reflected assets, resource state, parameter schemas, immutable uniform programs, ShaderMap admission and publication | Expression semantics, graph traversal, MIR, layout generation, material jobs and Cook |
| MaterialEditor | No Game dependency | Palette, search, graph commands, widgets and preview orchestration |
| RenderCore | Runtime requests, stage and code references, library lookup, metadata reading and resource installation | Compiler result conversion and library writing under Editor guards |
| ShaderFormat, RHI and Renderer | Target identity, format validation, shared code resolution, native resources, PSOs and drawing | Keep source translation and backend compilation in Developer/ShaderBuild |
| ShaderBuild and DerivedDataCache | No Game dependency | Build jobs, library production orchestration and cache storage |

- Keep Engine and RenderCore as the owners of their product contracts.
  No compiler DLL, service locator, parallel expression hierarchy, empty
  Game implementations or compatibility aliases. Keep helpers private
  unless a real external caller requires them.
- `DURIN_WITH_EDITORONLY_DATA` controls authored storage and its serialization.
  `DURIN_WITH_EDITOR` controls behavior, includes, exports and dependencies.
  Editor implies editor data by `Core/Public/Misc/Build.h`. Preserve the
  distinction between binary capability and the selected asset or shader
  data domain. Editor can consume cooked data.
- At each API change search Engine, plugins, Sandbox, tools, generated
  reflection inputs and native tests across [the workspace](../../Durin.dworkspace).
  Migrate callers and fixtures with the owning change. Later cleanup stages
  never justify a temporary production shim. Keep each stage buildable.
- Preserve target identity, checksums, bounds, version checks, code sharing
  and parameter semantics. No format changes are planned. If the stored
  meaning changes, record the decision, revise the owning schema or key
  and regenerate products together. Do not add a legacy decoder.
- Follow [build](../Agents/BuildAndRun.md) and [test](../Agents/Testing.md)
  selection and result reuse. Run the affected cases in the targets below,
  confirm current ownership in the registry and include changed consumers.
  Keep raw results under `Build/`. Record revision, preset, cases, skips,
  artifacts and remaining gaps here as each stage closes.
- Coordinate shared interfaces with [Metal cooked libraries and load preparation](MetalCookedLibrariesAndLoadPreparation.md).
  Preserve typed native resources and the loading barrier. That plan owns
  its latency, RSS and platform receipts. This plan owns producer visibility
  and functional regression coverage for changed consumers.

## Implementation Stages

### Stage 1: Isolate expression editing from reflected runtime identity

**Goal.** Engine owns expression semantics for headless tools. MaterialEditor
owns discovery for UI. Game registers expressions and functions without
constructing a palette or carrying graph authoring virtual methods.

**Work and retired contracts**

- [ ] Classify base and derived methods in `MaterialExpression.h`, expression
  families, functions and plugins by caller. Guard creation names, keywords,
  menu categories, palette eligibility, graph pin editing, authoring defaults
  and graph-only type queries consistently across declarations, overrides
  and definitions. Audit texture, parameter and function helpers for actual
  serialization or runtime users before moving them.
- [ ] Move the palette catalog and CDO description cache in
  `MaterialExpressionDescription.cpp` to MaterialEditor. Keep rules needed
  by graph validation or compilation in Editor-enabled Engine. Separate
  graph presentation sanitization from shared `MaterialProgramTypes`.
  Keep reflected identity and required registration, including DHT output.
- [ ] Delete inert defaults provided solely for Game, menu exports and
  duplicate class registries. Move catalog tests to the UI owner. Retain
  headless expression and function tests, graph clipboard, layout,
  connection, menu search and transaction behavior. Drop tests expecting
  empty Game menus or identical Editor and Game vtables.

**Acceptance**

- [ ] `MaterialEditorInteractionTests`, `MaterialGraphEditingTests`,
  `MaterialEditingPersistenceTests`, `MaterialFunctionTests` and affected
  compiler and package cases cover creation, defaults, editing and persistence.
  Separately verify headless construction and Cook without loading MaterialEditor.
- [ ] Build both Debug variants and affected plugin consumers. Check
  preprocessed declarations, DHT registration and linked Engine symbols.
  Game retains class lookup and cooked loading without creation methods,
  menu caches, graph sanitization or Build slots. Editor still exposes the
  intended editing and compilation paths.

### Stage 2: Centralize capability guards and product selection

**Depends on Stage 1.** Keep authored work in cohesive Editor translation
units. Keep shared resource state and the cooked reader usable independently.

**Work and retired contracts**

- [ ] Remove unreachable missing-editor-data branches and redundant nested
  checks in `MaterialExpressionFunctionBuild.cpp`, `MaterialExpressionSnapshot.cpp`
  and other Editor-only code. Keep real errors for missing graph owners,
  recursion, invalid links and unavailable function bodies.
- [ ] Separate authored preparation, reload and cancellation from cooked
  loading in `MaterialProgramPreparation.cpp` and related lifecycle code.
  Select the path at resource entry points. Share retirement, validation
  and publication rules. Keep runtime quality, feature level and target
  selection. Audit Global Shader startup for the same distinction.
- [ ] Remove repeated capability checks, unused forwards and producer imports.
  Align module and startup dependencies with the selected variant. Preserve
  cooked replay in Editor and independent shader data initialization.
  Remove tests for impossible macro combinations and exact diagnostic text.
  Exercise real invalid inputs, cancellation and missing products instead.

**Acceptance**

- [ ] Editor authored compilation, failure, reload and shutdown, headless
  Cook and Editor cooked replay pass through their proper paths. Run
  lifecycle, shutdown, reload, compiler, Cook and relevant global shader cases.
- [ ] Debug Game preparation and replay work without authored state,
  ShaderBuild or DDC. Verify Editor-only files have no effective Game
  producer code. A guarded empty translation unit is acceptable.

### Stage 3: Separate uniform program construction from admission

**Depends on Stage 2.** Editor builds layout and bytecode. Both paths
submit complete owned data to one admission function that returns an
immutable `FUniformExpressionSet` or a validation error.

**Work and retired contracts**

- [ ] Move `FUniformExpressionBuilder`, `DeclareInputs`, output allocation,
  bytecode emission, layout sizing and generation of layout identity into
  Editor code. Narrow exports in `MaterialShaderMap.h`, `MaterialPreshader.h`
  and `MaterialCompiledLayout.cpp`. Keep runtime input binding, limits,
  identity verification and evaluation independent of compiler declarations.
- [ ] Decode directly into owned `FUniformExpressionData` in
  `MaterialCookedProgram.cpp`. Remove `FinalizeDecoded`, the reader's
  Builder and copies needed only to use a mutable writer. Share bounded
  field serialization where useful. Verify persisted widths, sizes and
  identities without repairing malformed products. Publish only after
  successful admission. Prevent retained mutable aliases.
- [ ] Preserve `DMaterialParameterCollection::BuildLayout` consumers during
  load, updates and binding. Replace the dependency on compiler parameter
  declarations in `CompileCollectionLayout` with runtime collection inputs.
  Share layout rules and limits without introducing another cooked schema.
- [ ] Migrate compiler, render representation, proxy, collection and
  qualification fixtures. Keep generation tests in Editor. Exercise valid
  decoded products and malformed bytecode, slots, bindings, limits and
  identity through the admission boundary. Retire Builder round trips
  from runtime tests and remove admission-count hooks as callers migrate.

**Acceptance**

- [ ] Editor generation and cooked replay agree on layout identity,
  binding and evaluated values. Invalid data fails before installation.
  Repeated draws and scalar, vector and collection updates reuse admitted
  programs without structural walks, generation or compiler state.
- [ ] Material compiler, runtime, Cook, render and Game cases pass. The
  Game API and link inputs contain no uniform builder or emission methods.
  Runtime collection refresh works with the compiler absent.

### Stage 4: Restrict shader production to Editor capabilities

**Depends on Stage 3.** RenderCore accepts runtime stage products and
reads shared libraries. ShaderBuild drives compilation and production.
A cooked load never needs a compiler request, output or diagnostic object.

**Work and retired contracts**

- [ ] Trace `ShaderCookedLibrary`, `ShaderCompiledOutput`, `ShaderCompilerCore`,
  `ShaderMap`, ShaderBuild and global shader consumers. Guard
  `FShaderCookedLibraryRecord`, `EncodeShaderCookedLibrary` and library
  writers in RenderCore. Move compiler-output conversion and cache-only
  encode/decode behind Editor contracts. Delete unconsumed full-output
  helpers after checking production callers, including unqualified calls.
- [ ] Install stages through runtime product types. Move the
  `FShaderMapBase::Initialize` overload taking `FShaderCompilerOutput` to
  the producer side. Replace compiler options used for metadata reading
  with the required target, stage and binding facts. Keep shared wire
  primitives, metadata decoding, code hashes and library lookup in one
  place. Preserve format validation used by both finalization and decoding.
- [ ] Review Engine, RenderCore, ShaderFormat, ShaderBuild, Launch and RHI
  module edges. Keep runtime ShaderFormat decoding and shared code
  resolution. Isolate producer-only translations, compiler diagnostics,
  DDC and tool includes. Preserve cooked global shader initialization even
  when an entry point has a historical compile-oriented name.
- [ ] Move producer fixtures in `ShaderReflectionTests.cpp`,
  `ShaderDerivedDataTests.cpp`, cooked library tests and
  `MetalTypedGraphicsTests.mm` to Editor or consume Editor-built data.
  Delete codec tests for removed test-only APIs. Test deterministic real
  writes, cold and warm cache results, target mismatches, corrupt metadata,
  missing stages and invalid shared code at their owning boundaries.

**Acceptance**

- [ ] Render shader builder, cache, contract, Cook integration, cooked
  library and ShaderFormat suites pass. Editor produces global and
  material libraries headlessly. Game reads them, resolves shared code
  on demand and creates native shaders and PSOs without writer exports,
  compiler output conversion or compiler module loads.
- [ ] Validate Vulkan and affected Metal consumers on their supported
  hosts. Check load preparation, code lifetime, target rejection and
  pipeline readiness. Record unavailable platform evidence explicitly.

### Stage 5: Remove test-driven runtime state and compatibility fixtures

**Depends on Stages 1 through 4.** Tests observe products and resource
transitions. Production objects carry only state needed by real consumers.

**Work and retired contracts**

- [ ] Finish removal of `FScopedPreshaderAdmissions`, global atomic counters,
  exported test probes and exact walk-count expectations in compiler,
  render representation, collection and qualification cases. Retain one
  structural admission path by construction. Test invalid products,
  immutable reuse, correct repeated evaluation and performance separately.
- [ ] Recheck `FMaterialParameterCollectionCounters` and `GetCounters`
  across all projects and delete the unused API, storage and increments.
  Test unchanged updates, rejected batches, changed values and publication
  through snapshots and observable render results. Keep unrelated live
  diagnostics and profiling.
- [ ] Inventory remaining test friends, private header access, compatibility
  wrappers, setup modules and fixtures. Remove those serving retired
  behavior. Keep compiler algorithm tests in Editor and negative admission
  tests in Game. Use fresh Cook products with targeted mutations for bad
  data. Never link a writer to Game for fixture setup.
- [ ] Consolidate repeated module absence checks around startup and replay
  while preserving detection of unexpected loads. Keep tests for fallback,
  actual diagnostics, cancellation and absence of stale publication.
  Remove assertions on private cache shape and exact diagnostic prose.

**Acceptance**

- [ ] Runtime and Game tests build without producer headers, libraries
  or test-only production hooks. Independent Game processes can replay
  valid and damaged products with authored inputs unavailable.
- [ ] Run affected material runtime, collection, lifecycle, rendering and
  qualification cases. Verify parameter-only updates preserve program
  identity and render the expected change. Retain existing performance
  gates and record comparable samples for performance claims.

### Stage 6: Qualify the final Editor and Game boundary

**Depends on Stages 1 through 5.** Demonstrate the capability split in
real builds, deployed products and independent rendering processes.

**Work and retired contracts**

- [ ] Refine [MaterialBoundaryAudit](../Development/Build/BuildSystem.md#material-boundary-audit).
  Use existing build tooling for target selection and artifacts. Isolate
  toolchain parsing from material policy. Replace assumptions about PCH
  argument order and individual node names with
  effective compile flags, public capability probes, actual linked inputs
  and a small set of representative producer and consumer controls.
- [ ] Inspect generated registration, definitions and unresolved references,
  imports, exports and deployed module closure. Include ShaderFormat and
  affected plugin edges. Distinguish workspace fingerprint inputs from
  runtime modules. Verify receipt hashes. Require link maps or debug
  evidence when optimization hides symbols. Fail on missing, stale or
  inconclusive evidence. Exercise failure paths with a leaked producer,
  missing input and invalid receipt. Keep the audit explicit.
- [ ] Build Win64 Debug Editor and Game independently, including Sandbox,
  SandboxPluginBuild, DurinAssetTool and the Debug Game receipt. Use full
  builds for reflected virtual ABI and shared module changes. Check the
  Release Game receipt closure and Shipping Game full build for optimized
  symbol and packaging differences. Shipping currently supplies linked
  images only. Reuse results for unchanged final inputs.
- [ ] Run affected Editor graph, compiler, Cook, cache, package, reload,
  preview, thumbnail, render, global shader and PSO suites. Generate a
  fresh corpus, replay it in Editor and run `MaterialGamePreparationTests`
  and `MaterialCookGameDrawTests` in separate Game processes. Verify real
  Vulkan draws, nested functions without graph dependencies, parameter
  overrides, shared stages, missing and corrupt data and fallback.
- [ ] Update [material ownership](../Runtime/Rendering/Materials/MaterialSystem.md),
  [graph operations](../Editor/Architecture/Materials/MaterialGraphOperations.md),
  [shader cache](../Runtime/Rendering/Shaders/ShaderCache.md),
  [global shaders](../Runtime/Rendering/Shaders/GlobalShaders.md) and
  build guidance where contracts changed. Validate changed documents
  and all plans including archives.

**Acceptance**

- [ ] Editor positive controls demonstrate graph editing, MIR generation,
  uniform construction, library writing, cache reuse and headless Cook.
  Game retains reflection, metadata reading, admission, Preshader execution,
  parameter updates and PSO creation. No active Game editing, MIR,
  uniform generation, compiler conversion or library writing capability
  remains in the audited closure. No ShaderBuild or DDC dependency loads.
- [ ] Record evidence by revision, configuration and platform. Separate
  static checks from executed rendering and identify skipped cases.
  Keep required gates open until covered, including impacted platform
  consumers. Complete the plan only after all acceptance checks pass.

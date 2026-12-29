# Material Editing and Shader Production Boundary Plan

Summary: Remove expression editing and shader production from Game while retaining reflected classes, cooked admission, parameter updates and rendering.

Last reviewed: 2026-12-29

Status: Active
Completed:

## Current Status

Stages 1–5 complete. Stage 6 passed on Win64. Native macOS qualification
remains open.

### Stage 5 follow-up

Expression, function and collection tests now compile authored materials at
the requested quality and feature level. Removed the public snapshot API,
the detached compiler input and the test graph capture helpers. The compiler
environment and graph snapshot definitions are private to Engine. Launch
uses the compile lifecycle header for warmup.

Removed `MaterialTestCompilation.h`. Compiler and GPU tests now request
rendering through material objects. Cook replay uses the published package
hashes for fault injection. Metal qualification cooks and reloads assets
with ShaderBuild unloaded during replay. Removed the manager's standalone
Cook entry point and the default all-shader dependency inventory.

The compiler now owns the build, adapter and pass revisions used by the
authored key. Removed tests that edited dependency hashes and version
fields. A missing factory binding exercises failure without publication.

ShaderMap tests now use compiled materials, typed shader selection and
named parameter queries. Removed synthetic map construction, raw stage
lookup helpers and global cache resets from compiler tests.

Removed the compiler test that encoded, edited and resealed material maps.
The Cook codec and entry selection stay internal to Engine. Existing Game
replay covers missing stages, recovery and corrupt code on first use.
These five cleanups received static review only. The runs below predate them.

Collection tests now use authored expressions, world updates, Vulkan
readback and cooked Game replay. Removed synthetic map assembly and
payload comparisons. Only Cook requests retain collection snapshots for
encoding. See [world-scoped collections](../Runtime/Rendering/Materials/MaterialSystem.md#world-scoped-parameter-collections).

Win64 Debug on the working tree based on `0713a4bf2` passed
`MaterialRuntimeTests`, `MaterialRenderingVulkanTests`, `MaterialCompilerTests`,
`MaterialCookTests` and `WorldTests` in Editor. Game passed
`MaterialCookGameDrawTests` and `MaterialGamePreparationTests` using the
fresh Cook export.

The standalone Uniform test target and its private layout and bytecode
fixtures have been retired. Editor tests now use compiled expressions.
Game tests use the cooked instance and its render proxy. The
[uniform program boundary](../Runtime/Rendering/Materials/MaterialSystem.md#preshader-evaluation)
describes the current coverage.

Win64 Debug on the working tree based on `ef11dfb55` passed
`MaterialCompilerTests`, `MaterialRuntimeTests`, `MaterialSceneTests`,
`MaterialThumbnailTests`, `MaterialSceneTexturesVulkanTests` and
`MaterialCookTests` in Editor. Both Editor and Game passed
`MaterialCookGameDrawTests` with that fresh Cook export, including
overflow and recovery on the same proxy. Game also passed
`MaterialGamePreparationTests`.

### Stage 6 result

Evidence from the working tree based on `09d6df34d` on Win64, MSVC x64.
The audit remains an explicit target. Toolchain parsing is separate from
material policy. Header probes reuse actual flags with PCH disabled.
Game coverage follows linked DurinGame images including ShaderFormat,
Water and Sandbox. Receipt checks use the existing publisher in temporary
output to verify inputs, plugin selection and every product hash.

**Builds and static evidence**

- Debug Editor and Game `all` passed separately. Sandbox, SandboxPluginBuild,
  DurinAssetTool and Debug and Release SandboxGameReceipt passed. Shipping
  Game `all` passed. Shipping has no deployment receipt.
- MaterialBoundaryAudit passed for six Editor images and 488 linked objects
  and for 22 Game images and 775 linked objects per configuration. Both
  receipts matched all 24 products. Checks covered registration, public
  APIs, COFF definitions and references, imports and separate export tables.
  Release and Shipping results are static only.
- Negative checks rejected the real Editor MaterialPreshaderCompiler object
  under Game policy, a missing link input and an altered product hash.
  These checks used isolated inputs without changing deployed products.

**Executed Win64 Debug coverage**

- 26 Editor targets passed 950 cases including graph editing, compiler,
  lifecycle, package reload, preview, thumbnail, global shaders, cache,
  headless Cook, rendering and PSOs. Three more targets passed 13 cases
  including host-independent Metal binding plans and inventory isolation.
- Fresh `Build/MB6Cook` data passed ten Editor replay cases. Three Game
  targets passed 23 cases in separate processes covering preparation,
  uniform programs and Vulkan replay. Tests exercised nested functions,
  shared stages, parameter changes, missing and corrupted products,
  fallback and recovery with producer modules absent. No selected test
  reported a skip.

**Open platform evidence**

- [ ] On macOS run MetalShaderCookIntegrationTests and
  MetalCookedScenePreparationTests. Run MetalTypedGraphicsTests in Editor
  and then Game with the same fresh `DURIN_TYPED_GRAPHICS_COOK_DIR`.
  Record the revision, configurations, native library loading, lifetime,
  PSO creation and replay results before closing this plan. The Windows
  host cannot execute native Metal tests.

### Stage 5 result

Validated the working tree based on `525a57bda`. Collection overrides and
asset refreshes share one pending publication flag. Removed collection
counters, uniform walk tracing and the runtime inventory reset. Stage 3
already removed the admission probe. Editor cache diagnostics and
ShaderBuild profiling still have real consumers.

At that revision, `MaterialUniformProgramTests` covered immutable reuse,
evaluation and malformed inputs in both builds. Its fixtures shared the
private layout hash. Only Editor tests used the private Preshader codec.
Removed the exported serialization wrapper, shared representation fixture,
cache byte assertions and diagnostic prose checks. Cooked startup and
replay share module checks.

Win64 Debug evidence

- Thirteen Editor targets passed 790 cases including compiler, lifecycle,
  runtime, World, Cook, scene and Vulkan coverage. Five Game targets passed
  27 cases. Both runs explicitly included the three process-isolated
  `RenderShaderInventoryCharacterizationTests` cases.
- Fresh `Build/MES5Cook` products passed ten Editor replay cases and ten
  Game replay cases included in the Game total. Coverage includes missing
  stages, corrupt shared code and recovery. Changing a normal parameter
  changed lit Vulkan output and restoring it reproduced the original
  pixels with the same ShaderMap and uniform program. The standalone
  Game failure test passed again after removing the synthetic manifest.
- Eleven material qualification cases and one collection render case
  passed serially before the final include cleanup. Collection median
  and p95 in nanoseconds were 1220700/1383700, 1208600/1356500 and
  1200200/1308900. These are diagnostic samples without an exclusive
  GPU or a comparative performance claim.
- Removed the directory-wide private DDC include from EngineTests.
  Nine Editor and all five Game targets passed on rerun. Game test
  compile commands no longer include producer paths. MSVC public API
  and export checks passed along with Game receipt and symbol checks
  across nine images and 559 objects. Optimized and native macOS
  qualification remain in Stage 6.

### Stage 4 result

Validated the working tree based on `1f14d4369`. RenderCore keeps the
registered request inventory and [shared metadata reader](../Runtime/Rendering/Shaders/ShaderCache.md#package-compiled-output-payload).
Only Editor builds expose compiler requests, diagnostics, results, cache
descriptors and library production. ShaderBuild still drives production.
Removed the test-only inline DSHD codec and the conversion from a runtime
request to compile options. The shared storage tag and schema are unchanged.

Shader type registration retains the permutation predicate in both builds.
Only Editor registrations carry the environment callback. The Editor
ShaderMap adapter passes stages to the same installation and reflection
binding path used by runtime products. Global initialization still resolves
the registered types in Game. ShaderFormat retains shared stage validation,
metadata decoding and code resolution. Cache decoding and Metal library
conversion are Editor-only. Existing Engine and Launch optional dependencies
remain sufficient. Runtime contract tests no longer use private ShaderBuild
or DDC include paths.

Win64 Debug evidence:

- Eleven Editor targets passed 765 cases covering builder, cache, shader
  contracts, headless Cook integration, cooked libraries, ShaderFormat,
  Metal binding plans, render contracts, material compiler and Cook, and
  Vulkan integration. Tests exercise deterministic writes, cold and warm
  results, invalid metadata, target mismatches and corrupt shared code.
- Fresh `Build/MES4Cook` data passed ten Editor replay cases. Six Game
  targets passed 308 cases across cooked libraries, formats, Metal binding
  plans, render contracts, material preparation and draw replay. Coverage
  includes stage resolution, lifetime, native Vulkan shaders and PSOs.
  No skips were reported.
- SandboxGameReceipt passed. Preprocessed Editor and Game headers and
  inspected exports, imports, nine Game images including ShaderFormat,
  and 559 linked objects. Game retained metadata and code lookup without
  compiler requests, outputs, diagnostics, cache conversion, library writers
  or imports of ShaderBuild and DerivedDataCache.
- Native Metal execution is unverified on this Windows host. The typed
  graphics fixture already produces its library only in Editor and consumes
  it in Game. Run native library loading, preparation, lifetime and PSO
  validation on macOS. Optimized and platform checks remain in Stage 6.

### Stage 3 result

Validated the working tree based on `5a973a6cb`. Engine now confines
input declaration, output packing, emission and layout generation to
the private Editor builder. The [uniform program boundary](../Runtime/Rendering/Materials/MaterialSystem.md#preshader-evaluation)
accepts complete owned candidates from MIR or bounded cooked decoding.
It verifies the stored program before publication. The codec shares
field order without cloning an entire map, collection list or uniform
program for writing. The cooked schema is unchanged.

Collection layout and default payloads share one GUID order and use
runtime declarations directly. Resource limits are shared independently
of compiler declarations. Removed `FinalizeDecoded`, the builder import
constructor and global admission counters. Fixtures exercise malformed
records, retained aliases, identity, slot counts and device limits.
Program reuse and evaluated values replace assertions about walk counts.

Win64 Debug evidence:

- Eight Editor targets passed 381 cases across compiler, lifecycle,
  functions, runtime, scene, packages, Cook and Vulkan rendering.
  Fresh `Build/MES3Cook` products passed ten Editor replay cases and
  eleven cases across both Game targets. Replay updates a cooked world
  collection, publishes the override and restores the default while
  retaining the same ShaderMap and uniform program.
- All eleven MaterialQualificationTests passed in a separate run with
  the migrated storage fixtures. No skips were reported. The final
  correctness rerun included the additional layout and collection checks.
- SandboxGameReceipt passed. Checked preprocessed Editor and Game APIs,
  exports, eight linked Game images, receipt products and 555 objects.
  Game contains no uniform builder, output allocator or compiler
  parameter declaration. Optimized and cross-platform checks remain
  scheduled for Stage 6.

### Stage 2 result

Validated the working tree based on `9a273b364`. Editor-only files rely
on the Editor-implies-data build invariant. Authored requests, cancellation
and reload now live in Editor code. The resource selects the cooked reader
or authored preparation once and shares map installation and retirement.
The [collection binding rules](../Runtime/Rendering/Materials/MaterialSystem.md#world-scoped-parameter-collections)
use captured Cook data, the owning graph or the exact cooked asset.
Removed the process-wide collection search and the graph-origin flag.

Launch already loads RenderCore and confines ShaderBuild and DDC startup
to Editor. Removed redundant material-side module loads. Global shader
sections use the shader data domain independently of asset payload policy.
Tests cover an unowned live collection, missing or incompatible bindings,
invalid inputs and stopped compilation without requiring exact error text.
Updated two lifecycle tests still using the retired nested compiler input.

Win64 Debug evidence:

- Ten Editor targets passed 410 cases across compiler, functions, lifecycle,
  shutdown, reload, runtime, Cook, Vulkan rendering, shader contracts and
  cooked libraries. Fresh `Build/MES2Cook` data passed ten Editor replay
  cases and eleven cases across both Game targets. No test skips reported.
- SandboxGameReceipt passed. Checked eight linked Game images, receipt
  products and 555 selected objects for forbidden dependencies and producer
  symbols. Eight Editor-only units showed only MSVC delete and runtime
  checking support in Game. Editor objects contained MIR, authored
  installation, collection binding, reload and cancellation controls.
  Optimized and cross-platform qualification remains in Stage 6.

### Stage 1 result

The working tree based on `1378f0d11` keeps reflected classes, serialized
fields and static custom-output definitions in Engine and Water. Creation
metadata, authored pin access and storage traversal, including the reflected
field address cache, are Editor capabilities. The MaterialEditor graph
registry owns CDO discovery, palette lookup and displayed input fallbacks.
[Expression ownership](../Runtime/Rendering/Materials/MaterialExpressionBuilding.md#header-ownership)
documents the boundary.

The catalog test moved to graph editing. It checks the discovered classes
and their defaults without assuming cache addresses. The compiler and
Cook fixtures use expression construction independently of graph widgets.
Their targets no longer declare MaterialEditor includes or links. Both
ran headlessly and recursive PE import checks found no MaterialEditor.

Win64 Debug validation on the final code:

- Editor and Game full builds passed, including Water. Sandbox, plugin
  inventory, DurinAssetTool and the Debug Sandbox Game receipt also passed.
- The seven Editor targets for interaction, graph editing, editing persistence,
  functions, compiler, packages and Cook passed 440 cases. Fresh Cook data
  in `Build/MES1Cook` passed 10 Editor replay cases and 11 cases across
  the Game preparation and draw processes. No test skips were reported.
- MSVC preprocessing with each variant's Engine and Water flags verified
  editor-only creation, input and Build APIs. DHT retained expression and
  function registration. Engine and Water exports matched the capability
  split and the catalog appeared only in MaterialEditor. The Debug Game
  scan covered eight images and 555 linked objects with runtime controls.
  Release, Shipping and cross-platform qualification remain in Stage 6.

### Starting point

Baseline `5700ce0bb` completed [Material compile/runtime separation](Archive/2026-12/MaterialCompileRuntimeSeparation.md).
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

- [x] Classify base and derived methods in `MaterialExpression.h`, expression
  families, functions and plugins by caller. Guard creation names, keywords,
  menu categories, palette eligibility, graph pin editing, authoring defaults
  and graph-only type queries consistently across declarations, overrides
  and definitions. Audit texture, parameter and function helpers for actual
  serialization or runtime users before moving them.
- [x] Move the palette catalog and CDO description cache in
  `MaterialExpressionDescription.cpp` to MaterialEditor. Keep rules needed
  by graph validation or compilation in Editor-enabled Engine. Separate
  graph presentation sanitization from shared `MaterialProgramTypes`.
  Keep reflected identity and required registration, including DHT output.
- [x] Delete inert defaults provided solely for Game, menu exports and
  duplicate class registries. Move catalog tests to the UI owner. Retain
  headless expression and function tests, graph clipboard, layout,
  connection, menu search and transaction behavior. Drop tests expecting
  empty Game menus or identical Editor and Game vtables.

**Acceptance**

- [x] `MaterialEditorInteractionTests`, `MaterialGraphEditingTests`,
  `MaterialEditingPersistenceTests`, `MaterialFunctionTests` and affected
  compiler and package cases cover creation, defaults, editing and persistence.
  Separately verify headless construction and Cook without loading MaterialEditor.
- [x] Build both Debug variants and affected plugin consumers. Check
  preprocessed declarations, DHT registration and linked Engine symbols.
  Game retains class lookup and cooked loading without creation methods,
  menu caches, graph sanitization or Build slots. Editor still exposes the
  intended editing and compilation paths.

### Stage 2: Centralize capability guards and product selection

**Depends on Stage 1.** Keep authored work in cohesive Editor translation
units. Keep shared resource state and the cooked reader usable independently.

**Work and retired contracts**

- [x] Remove unreachable missing-editor-data branches and redundant nested
  checks in `MaterialExpressionFunctionBuild.cpp`, `MaterialExpressionSnapshot.cpp`
  and other Editor-only code. Keep real errors for missing graph owners,
  recursion, invalid links and unavailable function bodies.
- [x] Separate authored preparation, reload and cancellation from cooked
  loading in `MaterialProgramPreparation.cpp` and related lifecycle code.
  Select the path at resource entry points. Share retirement, validation
  and publication rules. Keep runtime quality, feature level and target
  selection. Audit Global Shader startup for the same distinction.
- [x] Remove repeated capability checks, unused forwards and producer imports.
  Align module and startup dependencies with the selected variant. Preserve
  cooked replay in Editor and independent shader data initialization.
  Remove tests for impossible macro combinations and exact diagnostic text.
  Exercise real invalid inputs, cancellation and missing products instead.

**Acceptance**

- [x] Editor authored compilation, failure, reload and shutdown, headless
  Cook and Editor cooked replay pass through their proper paths. Run
  lifecycle, shutdown, reload, compiler, Cook and relevant global shader cases.
- [x] Debug Game preparation and replay work without authored state,
  ShaderBuild or DDC. Verify Editor-only files have no effective Game
  producer code. A guarded empty translation unit is acceptable.

### Stage 3: Separate uniform program construction from admission

**Depends on Stage 2.** Editor builds layout and bytecode. Both paths
submit complete owned data to one admission function that returns an
immutable `FUniformExpressionSet` or a validation error.

**Work and retired contracts**

- [x] Move `FUniformExpressionBuilder`, `DeclareInputs`, output allocation,
  bytecode emission, layout sizing and generation of layout identity into
  Editor code. Narrow exports in `MaterialShaderMap.h`, `MaterialPreshader.h`
  and `MaterialCompiledLayout.cpp`. Keep runtime input binding, limits,
  identity verification and evaluation independent of compiler declarations.
- [x] Decode directly into owned `FUniformExpressionData` in
  `MaterialCookedProgram.cpp`. Remove `FinalizeDecoded`, the reader's
  Builder and copies needed only to use a mutable writer. Share bounded
  field serialization where useful. Verify persisted widths, sizes and
  identities without repairing malformed products. Publish only after
  successful admission. Prevent retained mutable aliases.
- [x] Preserve `DMaterialParameterCollection::BuildLayout` consumers during
  load, updates and binding. Replace the dependency on compiler parameter
  declarations in `CompileCollectionLayout` with runtime collection inputs.
  Share layout rules and limits without introducing another cooked schema.
- [x] Migrate compiler, render representation, proxy, collection and
  qualification fixtures. Keep generation tests in Editor. Exercise valid
  decoded products and malformed bytecode, slots, bindings, limits and
  identity through the admission boundary. Retire Builder round trips
  from runtime tests and remove admission-count hooks as callers migrate.

**Acceptance**

- [x] Editor generation and cooked replay agree on layout identity,
  binding and evaluated values. Invalid data fails before installation.
  Repeated draws and scalar, vector and collection updates reuse admitted
  programs without structural walks, generation or compiler state.
- [x] Material compiler, runtime, Cook, render and Game cases pass. The
  Game API and link inputs contain no uniform builder or emission methods.
  Runtime collection refresh works with the compiler absent.

### Stage 4: Restrict shader production to Editor capabilities

**Depends on Stage 3.** RenderCore accepts runtime stage products and
reads shared libraries. ShaderBuild drives compilation and production.
A cooked load never needs a compiler request, output or diagnostic object.

**Work and retired contracts**

- [x] Trace `ShaderCookedLibrary`, `ShaderCompiledOutput`, `ShaderCompilerCore`,
  `ShaderMap`, ShaderBuild and global shader consumers. Guard
  `FShaderCookedLibraryRecord`, `EncodeShaderCookedLibrary` and library
  writers in RenderCore. Move compiler-output conversion and cache-only
  encode/decode behind Editor contracts. Delete unconsumed full-output
  helpers after checking production callers, including unqualified calls.
- [x] Install stages through runtime product types. Move the
  `FShaderMapBase::Initialize` overload taking `FShaderCompilerOutput` to
  the producer side. Replace compiler options used for metadata reading
  with the required target, stage and binding facts. Keep shared wire
  primitives, metadata decoding, code hashes and library lookup in one
  place. Preserve format validation used by both finalization and decoding.
- [x] Review Engine, RenderCore, ShaderFormat, ShaderBuild, Launch and RHI
  module edges. Keep runtime ShaderFormat decoding and shared code
  resolution. Isolate producer-only translations, compiler diagnostics,
  DDC and tool includes. Preserve cooked global shader initialization even
  when an entry point has a historical compile-oriented name.
- [x] Move producer fixtures in `ShaderReflectionTests.cpp`,
  `ShaderDerivedDataTests.cpp`, cooked library tests and
  `MetalTypedGraphicsTests.mm` to Editor or consume Editor-built data.
  Delete codec tests for removed test-only APIs. Test deterministic real
  writes, cold and warm cache results, target mismatches, corrupt metadata,
  missing stages and invalid shared code at their owning boundaries.

**Acceptance**

- [x] Render shader builder, cache, contract, Cook integration, cooked
  library and ShaderFormat suites pass. Editor produces global and
  material libraries headlessly. Game reads them, resolves shared code
  on demand and creates native shaders and PSOs without writer exports,
  compiler output conversion or compiler module loads.
- [x] Validate Vulkan and affected Metal consumers on their supported
  hosts. Check load preparation, code lifetime, target rejection and
  pipeline readiness. Record unavailable platform evidence explicitly.

### Stage 5: Remove test-driven runtime state and compatibility fixtures

**Depends on Stages 1 through 4.** Tests observe products and resource
transitions. Production objects carry only state needed by real consumers.

**Work and retired contracts**

- [x] Finish removal of `FScopedPreshaderAdmissions`, global atomic counters,
  exported test probes and exact walk-count expectations in compiler,
  render representation, collection and qualification cases. Retain one
  structural admission path by construction. Test invalid products,
  immutable reuse, correct repeated evaluation and performance separately.
- [x] Recheck `FMaterialParameterCollectionCounters` and `GetCounters`
  across all projects and delete the unused API, storage and increments.
  Test unchanged updates, rejected batches, changed values and publication
  through snapshots and observable render results. Keep unrelated live
  diagnostics and profiling.
- [x] Inventory remaining test friends, private header access, compatibility
  wrappers, setup modules and fixtures. Remove those serving retired
  behavior. Keep compiler algorithm tests in Editor and negative admission
  tests in Game. Use fresh Cook products with targeted mutations for bad
  data. Never link a writer to Game for fixture setup.
- [x] Consolidate repeated module absence checks around startup and replay
  while preserving detection of unexpected loads. Keep tests for fallback,
  actual diagnostics, cancellation and absence of stale publication.
  Remove assertions on private cache shape and exact diagnostic prose.

**Acceptance**

- [x] Runtime and Game tests build without producer headers, libraries
  or test-only production hooks. Independent Game processes can replay
  valid and damaged products with authored inputs unavailable.
- [x] Run affected material runtime, collection, lifecycle, rendering and
  qualification cases. Verify parameter-only updates preserve program
  identity and render the expected change. Retain existing performance
  gates and record comparable samples for performance claims.

### Stage 6: Qualify the final Editor and Game boundary

**Depends on Stages 1 through 5.** Demonstrate the capability split in
real builds, deployed products and independent rendering processes.

**Work and retired contracts**

- [x] Refine [MaterialBoundaryAudit](../Development/Build/BuildSystem.md#material-boundary-audit).
  Use existing build tooling for target selection and artifacts. Isolate
  toolchain parsing from material policy. Replace assumptions about PCH
  argument order and individual node names with
  effective compile flags, public capability probes, actual linked inputs
  and a small set of representative producer and consumer controls.
- [x] Inspect generated registration, definitions and unresolved references,
  imports, exports and deployed module closure. Include ShaderFormat and
  affected plugin edges. Distinguish workspace fingerprint inputs from
  runtime modules. Verify receipt hashes. Require link maps or debug
  evidence when optimization hides symbols. Fail on missing, stale or
  inconclusive evidence. Exercise failure paths with a leaked producer,
  missing input and invalid receipt. Keep the audit explicit.
- [x] Build Win64 Debug Editor and Game independently, including Sandbox,
  SandboxPluginBuild, DurinAssetTool and the Debug Game receipt. Use full
  builds for reflected virtual ABI and shared module changes. Check the
  Release Game receipt closure and Shipping Game full build for optimized
  symbol and packaging differences. Shipping currently supplies linked
  images only. Reuse results for unchanged final inputs.
- [x] Run affected Editor graph, compiler, Cook, cache, package, reload,
  preview, thumbnail, render, global shader and PSO suites. Generate a
  fresh corpus, replay it in Editor and run `MaterialGamePreparationTests`
  and `MaterialCookGameDrawTests` in separate Game processes. Verify real
  Vulkan draws, nested functions without graph dependencies, parameter
  overrides, shared stages, missing and corrupt data and fallback.
- [x] Update [material ownership](../Runtime/Rendering/Materials/MaterialSystem.md),
  [graph operations](../Editor/Architecture/Materials/MaterialGraphOperations.md),
  [shader cache](../Runtime/Rendering/Shaders/ShaderCache.md),
  [global shaders](../Runtime/Rendering/Shaders/GlobalShaders.md) and
  build guidance where contracts changed. Validate changed documents
  and all plans including archives.

**Acceptance**

- [x] Editor positive controls demonstrate graph editing, MIR generation,
  uniform construction, library writing, cache reuse and headless Cook.
  Game retains reflection, metadata reading, admission, Preshader execution,
  parameter updates and PSO creation. No active Game editing, MIR,
  uniform generation, compiler conversion or library writing capability
  remains in the audited closure. No ShaderBuild or DDC dependency loads.
- [ ] Record evidence by revision, configuration and platform. Separate
  static checks from executed rendering and identify skipped cases.
  Keep required gates open until covered, including impacted platform
  consumers. Complete the plan only after all acceptance checks pass.

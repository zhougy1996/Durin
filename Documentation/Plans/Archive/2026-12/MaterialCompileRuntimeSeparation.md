# Material Compile-Time and Runtime Separation Plan

Summary: Keep material semantics in Engine, compile MIR and authored shader production only for Editor, and make Game consume validated cooked ShaderMaps without compiler dependencies.

Last reviewed: 2026-12-28

Status: Archived
Completed: 2026-12-28

## Current Status

All seven stages are complete. The [material lifecycle](../../../Runtime/Rendering/Materials/MaterialSystem.md#compile-lifecycle)
and [build audit](../../../Development/Build/BuildSystem.md#material-boundary-audit)
own the lasting contracts.

### Stage 7 result and decisions

Validated the Stage 7 working tree based on `0d64d86e0`. The reflected
classes remain in Engine as in UE 5.8. Only Editor exposes MIR, Build and
Cook production. Durin uses its existing variant flags and synchronous
cooked admission without a remote compiler or a second compiler module.
Removed the test-only graph capture friend, exact diagnostic forwarding
assertions and hand-picked expression vtable probes. Lifecycle tests observe
failure, completion and publication. The cross-variant probe covers the
public material headers and generated expression and function registration.

Win64 results for the final code and build graph:

| Preset | Build and binary evidence |
| --- | --- |
| Debug Editor | Full build, Sandbox, SandboxPluginBuild and DurinAssetTool passed. Engine exported MIR expression Build. Checked 393 linked objects. |
| Debug Game | Full build and SandboxGameReceipt passed. Eight linked images and 557 objects checked. Receipt product hashes matched. |
| Release Game | SandboxGameReceipt built the closure. Eight images and 557 objects checked. Receipt product hashes matched. |
| Shipping Game | Full build passed. Eight images and 557 objects checked. No receipt target exists for Shipping, so no deployment claim is made. |

`MaterialBoundaryAudit` passed. No checked Game producer appeared in active
headers, reflection, object definitions or references, or PE imports and
exports. The Game closure excludes ShaderBuild and DerivedDataCache.
Workspace fingerprints still describe build tools. Runtime controls included
class registration, cooked map decode definitions and references, uniform
evaluation and map validation. Counts above describe this run only.

All 22 selected Editor targets passed (802 cases), including graph editing,
compiler and cache, Cook, lifecycle, preview, rendering, thumbnails, reload,
qualification and PSO coverage. Fresh Cook data passed ten separate Editor
replay cases and eleven cases across the two Game processes. Win64 Vulkan
coverage included parameter changes, shader sharing, missing and corrupt
code and fallback. No test skips were reported. macOS and Metal were
unavailable on this Windows host. Release and Shipping evidence is static,
with rendering exercised in Debug.

### Earlier validation context

Stage 1 evidence covers
the changes based on `e8f52a05e`. Stage 2 evidence covers the working tree
based on `68b909be2`. The later Game-only API probe does not change
Editor, Engine or Water inputs. Remaining edits were documentation only.

### Stage 6 result and decisions

Stage 6 builds on `867d096c0`. Engine owns [material Cook and loading](../../../Runtime/Rendering/Materials/MaterialSystem.md#cook-and-compatibility).
Only Editor builds register the material Cook overrides, prepare graph
inputs, construct dependency recipes, encode maps and transfer packages.
Generic package preparation resolves a target platform only in Editor.
Both profiles retain reflected classes and share cooked fields, bounds,
typed defaults and bulk loading. Schema 16 is unchanged.

One configuration table drives recipe, preparation, storage and lookup.
Opening a borrowed payload verifies its checksum, target, schema and all
section bounds. Decoding selects one section, admits its uniform program
once, checks the shader contract and finalizes stage references. Shared
archive primitives replace the entry adapter. ShaderMap validation owns
canonical properties, registered selection and reflected bindings. Resource
installation checks collection and parameter compatibility before registration.

Same-platform transfer opens the payload once for all six sections. The
previous code iterated temporary stages after finalization had cleared
them. Transfer now retrieves each distinct code payload from the library
by hash and verifies its identity against the finalized stage. Corrupt
code rejects capture before a package enters the pending list.

### Stage 6 verification

Win64 Debug MSVC and Vulkan. Both profiles built `all` and Game built
SandboxGameReceipt. Eleven Editor targets passed 436 cases across Cook,
compilation, package reload, functions, runtime, scene and shader libraries.
One Cook path case skipped because Windows denied directory symlink creation.
The prerequisite test registration fix `22c09a70e` keeps the outliner
fixture in ViewportTests and excludes it in Game. Its separate Editor run
passed 286 cases. Five optional CSV and comparison cases skipped.

Headless MaterialCookTests, including FMaterialFunctionCookTests, exported
`Build/MCS6Fresh`. Cooked linker checks covered imports, exports and editor
properties. The nested surface emitted just the material asset. Editor
passed ten replay cases, including transfer and corruption, and Game passed
eleven preparation and draw cases against that corpus. Editor also replayed
the corpus written before the archive simplification. Both qualities load
without the nested source functions. Missing stages prevent publication.
Restoring the library permits retry and rendering. Resealed mutations cover
wrong platform, stale pass, invalid binding identity, truncation, oversized
records, invalid Preshader operands and trailing bytes.

Reviewed public includes and Game DHT output. The 512 current link objects
in Engine, RenderCore, Renderer, Launch and Water retained expression and
function registration, cooked serialization, opening, decoding and ShaderMap
validation. No audited material Cook hooks, encoder, transfer, compiler or
MIR symbols were present. Game loaded VulkanRHI without ShaderBuild.
Release, Shipping and the automated boundary check remain in Stage 7.

### Stage 5 result and decisions

Stage 5 builds on `892adc3b6`. [Resource status](../../../Runtime/Rendering/Materials/MaterialSystem.md#results-and-diagnostics)
follows the configuration selected for drawing, including inherited maps.
A preview or Cook consumer observes its own handle. Editor scheduling
checks pending associations across local configurations independently of
the drawing resource. Canceled work has no persistent resource outcome.
Readiness derives from the current map, failure category and, in Editor,
pending delivery and source currency. Owner revisions, edit deadlines,
capture, task identity, waiting and diagnostic node locations are Editor-only.

Shared preparation owns selection, cooked admission, installation, failure,
proxy publication and release. Game enters the cooked path directly.
Failed admission clears the map and PSO references. Render commands retain
their submitted resources. A broken parent chain can report a local error
without exposing a detached preview. No wire format changed.

Retired compile-status adapters and tests that called an inherited map
unrequested or expected empty diagnostics on a dynamic instance. Queue,
shutdown and publication timing fixtures observe the requested consumer
independently of the parent. The missing-stage fixture restores the complete
library, retries on the same resource and continues through PSOs and drawing.

### Stage 5 verification

Win64 Debug MSVC and Vulkan. Both profiles built `all`. Game also built
SandboxGameReceipt. Editor passed 864 cases across 31 targets, counting
each target once after reruns. Coverage included lifecycle, shared request
cancellation, shutdown, failure recovery, reload, graph and preview editing,
package replacement, import, thumbnails, proxy lifetime, PSO precaching,
rendering and qualification. Two optional cases skipped. SceneImportTests
requires a preserved writer run and DirectionalShadowPerformanceVulkanTests
requires an exclusive CSV timing lane.

The new Cook corpus passed nine Editor replay cases (included above).
Game passed ten cases across MaterialGamePreparationTests and
MaterialCookGameDrawTests, including the rejection and recovery draw
without ShaderBuild. Scanned 512 current Game link objects across Engine,
RenderCore, Renderer, Launch and Water. Resource status, diagnostics, cooked
loading and map registration were present. No matches for the retired
status APIs, authored preparation, task ID, wait, cancellation or delivery
symbols. Release and Shipping remain Stage 7 gates.

### Stage 4 result and decisions

Stage 4 builds on `632fd04a8`. Engine owns authored map IDs, material
translation, requests and invalidation in Editor. Launch loads ShaderBuild
for authored work. Engine uses RenderCore's Editor module interface and no
longer declares its own optional ShaderBuild dependency. Compiler startup,
asset compiler registration, job preparation, reload and their direct cook
callers compile only in Editor. Game has no unavailable-compiler stubs.

[Shader selection](../../../Runtime/Rendering/Materials/MaterialShaderStages.md#independent-stage-products)
shares eligibility, registration, opaque IDs and resident code. Source
manifests, environment mutation and compilation statistics stay in Editor.
Removed the compile types umbrella and duplicate compiler identity on maps.
Vertex factories own geometry defines. RenderCore applies binding spaces.
[Resource retry](../../../Runtime/Rendering/Pipeline/RendererResourceRecovery.md)
remains available with cooked data. Source reload is Editor-only.

### Stage 4 verification

Win64 Debug MSVC and Vulkan. Both profiles built `all` and Game built
SandboxGameReceipt. Editor passed 730 cases across 22 targets covering
material compilation, shutdown, qualification, lifecycle, reload, runtime,
functions, rendering, cook, asset compilation, shader contracts, cache,
builders, cooked libraries, integration, renderer recovery, scene contracts,
mesh PSOs, post process and Water. One Cook path case skipped because the
account could not create a directory symlink. The shader foundation fixture
now declares required entries before finalization. Qualification passed in
the initial run and the other 21 targets passed on rerun.

Cold requests sent six stages to the backend. A pixel edit reused four
in memory and compiled two. A separate process reused the six and two
from DDC. Replay hit memory for all six in each process. Tests cover
concurrent sharing, reload invalidation and no job submissions on resident
hits or dynamic changes. Fresh cooked data passed nine additional Editor
replay cases and ten Game cases across MaterialGamePreparationTests and
MaterialCookGameDrawTests, including the ShaderBuild absence check.

Inspected 512 current Ninja link objects across Game Engine, RenderCore,
Renderer, Launch and Water. No matches for the audited MIR, translation
codec, authored ID, warmup, preparation, job submission, source fingerprint
or reload symbols. Map registration, lookup, validation and cooked requests
were present. DLL imports and exports for the first four modules retained
runtime ShaderFormat dependencies without ShaderBuild or DDC imports.
Game replay logged Engine, RenderCore and VulkanRHI. Release and Shipping
audits remain in Stage 7.

### Stage 3 result and decisions

Stage 3 builds on `d7e3d9ebe`. Editor graph capture, parameter definition
projection, binding repair, function dependency checks and edit notifications
stay in Engine. Function reload and rename follow that boundary. The graph
lives in editor-only data. Cooked materials deserialize typed definitions
and retain their texture assets through explicit reference collection.
Reflected expression types and shared input descriptions remain available.

[Authored reachability](../../../Editor/Architecture/Materials/MaterialEditorLifecycle.md#reachable-parameter-views)
shares the root expression summary's dependency checks. Removed the parallel
program revision, per-interface cache, panel rebuild flag and compiler
snapshot's duplicate owner list. Compiler capture returns the detached
input directly. Tests check row visibility, diagnostics, object replacement
and preserved overrides.

[Runtime edits](../../../Runtime/Rendering/Materials/MaterialSystem.md#material-instances)
use typed ShaderMap lookup across prepared configurations. The paired draw
suite now also runs in Windows Editor. Its first replay exposed a default
surface check that replaced the admitted pass policy with the host's
Editor flag. Selection now uses the compilation output in both profiles.
Cooked admission still rejects Editor passes.

### Stage 3 verification

Win64 Debug. Editor ran the Stage 2 selection plus SceneImportTests,
SceneImportVulkanTests, AssetPackageReloadTests, AssetPackageReloadVulkanTests,
MaterialSceneTexturesVulkanTests and MaterialCollectionRenderQualificationTests.
The writer passed 691 cases across 23 targets. The opt-in scene reader
passed separately against its preserved writer output. Editor replay
passed 9 cases. Game passed 10 cases across MaterialGamePreparationTests
and MaterialCookGameDrawTests. Both replays used the same fresh
`DURIN_MATERIAL_GAME_CORPUS_DIR=Build/MCS3Cook`. Run MaterialCookTests
first and replay separately to avoid concurrent reads during generation.

Built SandboxGameReceipt, Editor Sandbox, SandboxPluginBuild and DurinAssetTool.
Game Engine DLL exports retain FindParameterInput, IsParameterValueOrphanByInfo
and ApplyDynamicParameterUpdates. No MIR, authored reachability, function
dependency queries, binding repair or expression parameter definition
projection exports were found. Logs are under `Build/MCS3*`. The Metal
test caller was migrated by inspection only on Windows.

### Stage 2 result and decisions

Engine and Water retain reflected types. Build and emitter declarations,
MIR, graph capture, optimization, translation, Slang generation and
material compiler environments now compile only in Editor. Shared input
descriptions and water output registration remain available. Custom output
root construction moved into the IR builder. See
[expression building](../../../Runtime/Rendering/Materials/MaterialExpressionBuilding.md).

The compiler layout and snapshot types were also consumed by authored
preparation, preview requests and source reload. Guarded those callers
together in Stage 2 to avoid Game stubs or a second layout contract.
Game enters cooked loading directly. Editor still supports cooked replay.
Stage 3 removed the remaining runtime parameter name cache. Stage 4
removed generic jobs and producer dependencies from Game. Stage 5 separated
resource readiness from Editor jobs. `MaterialTranslationCodec.cpp` and
`MaterialInputFingerprint.cpp` have no current translation units.

### Stage 2 verification

Win64 Debug MSVC, Vulkan. Editor passed 606 cases in 17 targets.
The selection was the first ten Stage 1 Editor targets through
`WaterSurfaceRenderingVulkanTests` plus `MaterialGraphEditingTests`,
`MaterialEditingPersistenceTests`, `MaterialEditorInteractionTests`,
`MaterialPackageTests`, `MaterialCompileShutdownTests`, `WaterZoneVulkanTests`
and `StaticMeshMaterialTests`. MIR, function and expression Build cases
were already Editor-only. No Game fake emitter fixtures were found.
Added Game compile-time checks for absence of the Build API on the
base and Add class. Both Stage 1 Game suites passed all 10 cases using
fresh `DURIN_MATERIAL_GAME_CORPUS_DIR=Build/MCS2Cook`. No skips.
Built SandboxGameReceipt, Editor Sandbox, SandboxPluginBuild and
DurinAssetTool. Logs are under `Build/MCS2*.log`.

Inspected guarded public and private sources, DHT output and MSVC
DLL exports. Engine guards the base and 82 overrides, Water guards four.
Game Engine and Water each have zero `@MIR@` exports and zero emitter
Build methods. Editor controls show 142 and 4 MIR exports respectively,
including 82 and 4 Build methods. Add and WaterFourWay registration
survives in both profiles. Game retains selection and ShaderMap validation.
Raw export lists are in `Build/MCS2-*.exports`.

Scanned all 390 Engine and 19 Water object inputs from the Debug Game
Ninja DLL link edges (`Build/MCS2inputs.txt`). No decorated MIR names,
graph capture, compiler environment, producer version accessors,
translated program, request validator, material Slang generator,
Preshader compiler or job preparation symbols were found. Generated
registration and validation symbols provided positive controls.
Four stale objects elsewhere in the build directories matched the scan
but appear in neither link edge. Use the current link inputs for Stage 7.
Release, Shipping and Metal were outside this Debug Windows gate.

### Stage 1 result and Game baseline

The compiler and compilation output project their existing fields into
one `FMaterialShaderSelectionContext`. Layout caching, entry selection,
default surface completeness and mesh partition construction use this
context. Cooked admission derives the required variants independently.
Map finalization accepts mesh partitions directly. Runtime validation
owns the pass contract, entry descriptors and binding checks. MIR root
construction moved to the IR builder. Removed the default inventory
shortcut, unused compiled-entry list and test-only binding overload.
See [shader stage selection](../../../Runtime/Rendering/Materials/MaterialShaderStages.md).

Win64 Debug Game inspection used MSVC dumpbin on the linked Engine DLL
and Engine objects. The baseline included direct compiler headers in
attribute definitions, binding schemas and ShaderMap code. Shader selection,
compilation output and ShaderMap objects each referenced both producer
version functions. After separation, `MaterialShader`, `MaterialShaderMap`,
`MaterialShaderMapValidation`, `MaterialBindingSchema`, `MaterialCookedProgram`
and `MaterialAttributeDefinitionMap` have no external MIR, compiler environment,
builder or adapter version symbols. Raw inventories are in
`Build/MCS1Before.*` and `Build/MCS1After.*`.

At Stage 1 the full DLL still exported 140 symbols containing `@MIR@`, including 82
expression Build methods, plus authored `GenerateWholeMaterialSlang` and
`ValidateMaterialCompileRequest`. Stage 2 targeted these and the
remaining producer includes such as `MaterialTranslatedProgram.h` in
`MaterialShader.cpp`. DHT registration in `MaterialExpressionArithmetic.gen.cpp`,
`Z_Construct_DClass_DMaterialExpressionAdd`, `SelectMaterialShaderEntries`
and `ValidateMaterialShaderMap` are positive controls. Engine imports
`IShaderBuildModule::Get` from RenderCore without a ShaderBuild DLL
import. Stage 4 owns residual producer access. Rebuild Release and Shipping
in Stage 7 before drawing conclusions about those configurations.

### Stage 1 verification

Windows MSVC Debug, Vulkan. Editor passed 366 cases across
`MaterialCompilerTests`, `MaterialRuntimeTests`, `MaterialCompileLifecycleTests`,
`MaterialFunctionTests`, `MaterialShaderReloadTests`, `MaterialCookTests`,
`MaterialRenderingVulkanTests`, `MeshPSOPrecacheVulkanTests`, `PostProcessVulkanTests`,
`WaterSurfaceRenderingVulkanTests`, `MaterialSceneTexturesVulkanTests`,
`StaticMeshRenderPreparationVulkanTests` and `WaterZoneVulkanTests`.
Game passed all 10 cases in `MaterialGamePreparationTests` and
`MaterialCookGameDrawTests` using fresh `DURIN_MATERIAL_GAME_CORPUS_DIR=Build/MCS1Cook`.
No skips. Added ordered variant comparisons across geometry and pass masks,
editor-pass policies and supported quality/feature pairs. Existing tests
cover malformed products, VF membership, default maps and actual draws.

Built Editor Sandbox, SandboxPluginBuild, DurinAssetTool, the shared fixture
consumer MaterialQualificationTests and Game SandboxGameReceipt. Logs are
under `Build/MCS1*.log`. Performance qualification was compile-only.
Metal consumers remain unverified on this Windows host.

## Goal

Game can load, validate, share, bind and draw cooked materials with dynamic
parameters. Its Engine has no material graph compilation capability.
Editor can perform those same operations and additionally edit, compile,
cache and cook materials. Both consume one runtime product contract.

## Module ownership and UE 5.8 reference

Paths below are relative to the local UE 5.8 `Engine/Source` tree. Use
module ownership and target boundaries as the reference. Keep Durin's
Slang backend, package format and existing generic shader build service.

| Owner in Durin | UE evidence and selected boundary |
| --- | --- |
| Runtime/Engine, reflected assets | UE `Runtime/Engine/Public/Materials/MaterialExpression.h:266-293`, `MaterialExpressionAdd.h:12-41` and `MaterialExpressionMaterialFunctionCall.h:122-186` retain classes while guarding Build. Keep expression and function type identity, reflection and material asset ownership in Engine. Use `DURIN_WITH_EDITORONLY_DATA` for graph storage and serialized editor properties. |
| Runtime/Engine, Editor builds | UE `Runtime/Engine/Public/Materials/MaterialIR.h:13`, `MaterialIREmitter.h:10`, `MaterialIRPreshader.cpp:7`, `Private/Materials/MaterialIRModuleBuilder.cpp:5` and `MaterialIRToHLSLTranslator.cpp:28` use `WITH_EDITOR`. Keep Build, MIR, optimization, translation, material job orchestration and Cook production in Engine under `DURIN_WITH_EDITOR`. |
| Runtime/Engine, all builds | UE `Runtime/Engine/Public/MaterialShared.h:883,1304-1396,1612` separates compilation output and cooked identity from editor key inputs. `Private/Materials/MaterialUniformExpressions.cpp:1558` calls Preshader2 at runtime. Keep product types, runtime IDs, cooked admission, resource publication, Preshader execution and material shader policies here. |
| Runtime/RenderCore and Renderer | UE `Runtime/RenderCore/Public/ShaderCore.h`, `ShaderCompilerCore.h` and `ShaderCodeLibrary.h` provide generic shader infrastructure. Keep generic shader contracts and code access below Engine. Renderer consumes material bindings and registers pass policies without MIR. |
| Developer/ShaderBuild | UE has generic orchestration in `Runtime/Engine/Private/ShaderCompiler/ShaderCompiler.cpp`. Durin already delegates backend work to ShaderBuild. Preserve this intentional difference. Editor Engine submits generic jobs to ShaderBuild, which depends on RenderCore, ShaderFormat and DDC and stays independent of Engine material types. |
| Editor/MaterialEditor and asset tools | As in UE `Editor/MaterialEditor/MaterialEditor.Build.cs`, tools consume Engine APIs. Own graph UI, transactions, previews and import workflows here. Headless Cook must operate without initializing material editing UI. |

Keep one Engine module. Organize producer files together within Engine and
guard declarations, includes and definitions consistently. A guarded empty
translation unit is acceptable. Prefer existing target source selection
where available. Do not introduce a MaterialCompiler DLL, a runtime compiler
registry, per-node adapters, a new build system or a second expression
hierarchy. Retain reflected classes deliberately. Their presence alone
does not imply a graph compiler. Avoid copying UE's unrelated module cycles,
on-demand remote compilation or legacy Preshader paths.

### Dependency and migration rules

- Editor tools and Engine producers depend on the same Engine product types
  that Game consumes. Runtime headers compile without MIR, translator,
  authored cache or ShaderBuild interfaces. Generic shader metadata may
  remain in RenderCore. Classify dependencies by purpose.
- Compile capabilities out of Game. A payload policy may select cooked
  execution inside Editor. It must never enable authored work in Game.
  Reject unsupported source requests at the asset or preparation boundary.
- Move mixed owners before deleting their dependencies. Each stage must
  leave working Editor and Game targets. Migrate callers, test fixtures and
  generated declarations together. Remove obsolete exports, aliases,
  no-op overrides, dual APIs and assertions about obsolete implementation
  details in the same stage. Never export internals just for testing.
- Preserve the immutable uniform program, one-time structural admission,
  exact program identity on parameter updates, resource lifetime and draw
  fallback. Keep runtime ABI, pass and package versions distinct from
  producer cache invalidation. Change versions only for affected contracts.
  Regenerate incompatible products instead of adding compatibility readers.
- Follow the [material contracts](../../../Runtime/Rendering/Materials/MaterialSystem.md),
  [build workflow](../../../Agents/BuildAndRun.md) and
  [test workflow](../../../Agents/Testing.md). Search Engine and Sandbox sources,
  tests and plugins for every changed shared API. Use the current registry
  to map named suites and fixtures below to targets. Combine affected
  targets per preset and build uncovered consumers separately.
- Each stage depends on the preceding stage. Record decisions, evidence
  and open gates here. Update lasting owner documentation as behavior lands.
  Store raw results under `Build/`. Record revision, preset, target selection,
  environment, failures and skips. Reuse applicable results on unchanged inputs.

## Implementation Stages

### Stage 1: Separate shader selection and product contracts from compiler inputs

**Outcome.** Cooked admission and mesh shader selection require only
runtime descriptors. Editor and Game use one permutation policy.

- [x] Inventory Game includes, generated code, objects, imports and exports
  before changes. Classify MIR, authored-only non-MIR symbols, reflected
  types and required runtime entry points separately for later comparison.
- [x] Split `MaterialProgramCompiler.h`. Move shared limits, output types,
  shader entry selection and descriptor declarations to their runtime owners.
  Reuse configuration and target types for a small selection context
  covering target, feature level, quality and editor-pass policy. Keep
  domain and static properties explicit. Use the runtime pass contract
  for entry identity. Make producer inputs compose this shared information.
- [x] Migrate `VisitMaterialPermutations`, `SelectMaterialShaderEntries`,
  `DescribeMaterialEntry`, `BuildMeshPartitions` and their callers.
  Remove default compiler construction, nullable compiler fallbacks and
  build-version queries from validation and partition reconstruction.
- [x] Split MIR use analysis and output production from
  `CheckMaterialCompilationOutput` and `ValidateMaterialShaderMap`.
  Retain shared entry, root-ID, binding, collection and layout rules.
  Move MIR root construction out of `MaterialAttributeDefinitionMap.cpp`.
  Keep runtime attribute descriptors free of module values.

**Retire and test.** Replace synthetic compiler environments in shader
inventory, registration, render representation and cooked validation
fixtures with product inputs. Remove assertions that compiler versions
drive runtime admission. Keep Editor cache invalidation tests.

**Acceptance**

- [x] Exercise surface and post-process selection, feature/quality changes,
  editor-pass exclusion, mesh/VF partitions and malformed entries. Cooked
  reconstruction matches the producer's selected entries and bindings.
- [x] Compile the affected consumers in both profiles. Validation and
  reconstruction have no dependency on compiler identity, graph snapshots,
  builder versions, source dependencies or resource budgets.

### Stage 2: Compile expression lowering and MIR only in Editor

**Outcome.** Engine keeps reflected material classes in both targets.
Game has no Build slot, emitter, MIR definitions or lowering code.

- [x] Guard the base Build contract and every override, including function
  calls, custom outputs, water and attribute nodes. Guard the corresponding
  definitions and include trees. Check DHT output and generated constructors
  under both macro sets. Keep asset storage under the data macro.
- [x] Isolate IR types, module roots, builder, validation, value folding,
  emitter, expression lowering, optimization, evaluation analysis and
  Preshader lowering. Split mixed helpers into runtime descriptors and
  Editor algorithms. Keep common numeric execution in its runtime owner.
- [x] Close all remaining direct MIR dependencies now, including snapshot
  input types, compile-request validation, translated program declarations,
  source generation, signatures and translation codec. Guard producer
  callers as a unit. Extract cooked consumers first where necessary.
  Stages 3 and 4 finish removing non-MIR authoring and job dependencies.

**Retire and test.** Move MIR and node Build coverage in
`MaterialCompilerTests`, `MaterialExpressionTests` and function fixtures
to Editor. Remove Game fake emitters, stub Build expectations and tests
requiring reflected nodes to compile. Keep class registration, loading,
graph persistence in Editor and end-to-end Cook coverage.

**Acceptance**

- [x] Editor builds and optimizes representative expressions, functions,
  custom outputs and uniform subgraphs. Invalid graphs still produce
  diagnostics. Game compiles generated reflection and loads cooked assets.
- [x] Inspect Debug Game public headers, active definitions, objects and
  DLL. No MIR types in the active API, Build overrides, MIR references,
  IR builders, translators or material source-generation implementations
  remain. Guarded empty objects do not count as implementations.

### Stage 3: Separate authored graph queries from runtime parameter lookup

**Outcome.** Editor queries authored graphs. Cooked assets and dynamic
instances resolve parameters from admitted programs and runtime metadata.

- [x] Split `MaterialExpressionSnapshot.cpp` and function dependency
  tracking. Keep graph capture, revision stamps, editing, reachability,
  ownership repair and graph change notifications in Editor. Audit import,
  package reload and duplication callers. Preserve runtime parameter
  definitions, defaults, inheritance, collections and texture references.
- [x] Replace cooked name-set construction in `GetParameterReachability`
  and associated caches with typed input lookup by full parameter identity.
  Use the requested configuration for scoped queries. For unscoped
  instance edits and orphan checks accept a matching input in any active
  prepared program, then update only matching programs. Reject missing
  or wrong-type writes without mutation. Preserve local override clearing
  before preparation. Keep editor graph diagnostics separate.
- [x] Remove Game function revision lists, snapshot invalidation, empty
  graph accessors and authored metadata reconstruction. Check reflected
  asset properties and cooked dependency traversal for graph references.

**Retire and test.** Migrate `MaterialInstanceTests`, graph parameter,
function, package reload and import cases. Remove assertions about cached
name sets, traversal counts and empty Game graphs. Exercise inherited,
shadowed and same-name distinct inputs, quality-specific inputs, stale
program replacement, missing resources, textures and collections.

**Acceptance**

- [x] Editor graph editing, parameter panels and imports work before
  compilation. Game and Editor cooked replay agree on lookup and orphan
  results, including multi-configuration instances and unavailable maps.
- [x] Game parameter queries perform no graph traversal, snapshot capture,
  function revision checks or secondary name-set construction. Dynamic
  updates trigger neither compilation nor program readmission.

### Stage 4: Isolate material shader production and derived data

**Outcome.** Only Editor Engine can create authored shader identities,
produce jobs, consult translation caches or invalidate source dependencies.

- [x] Finish separating `MaterialProgramCompiler`, translation and stage
  keys, shader job preparation, compiler warmup, reload and cache lifecycle.
  Keep material-specific orchestration in Engine and generic backend work
  in ShaderBuild. Audit Launch, module descriptors and optional dependencies.
- [x] Separate cooked ShaderMap identity and runtime registration from
  authored key construction. Retain stable lookup, stage code identity and
  resource sharing. Remove producer-only dependency manifests and source
  freshness queries from Game. Split material permutation eligibility
  from compile-option mutation without duplicating selection rules.
- [x] Remove Game compiler accessors, cache initialization, dummy source
  fingerprints, unavailable-module fallbacks and authored compilation
  failure stubs. Move job submission and its direct callers under Editor.
  Preserve genuine errors for unavailable build services in Editor.

**Retire and test.** Move cache, reload, compiler environment and job
fixtures to Editor. Update `MaterialShaderReloadTests`,
`MaterialCompilerTests` and `MaterialQualificationTests` to verify
observable invalidation and reuse. Drop Game tests calling producer APIs
to assert rejection. Keep the no-ShaderBuild replay assertion.

**Acceptance**

- [x] Editor verifies cold compilation, warm memory reuse, independent
  process DDC reuse, targeted source invalidation and concurrent request
  sharing. Dynamic changes and resident map hits issue no new jobs.
- [x] Game Engine has no material translation codec, authored key builder,
  warmup, shader job submission or source reload path. Inspect link inputs
  and loaded modules. Generic RenderCore shader code and PSO creation work.

### Stage 5: Decouple resource readiness from Editor compile jobs

**Outcome.** Shared resource state describes preparation and publication.
Editor exclusively owns asynchronous compiler state.

- [x] Split `MaterialProgramPreparation`, `MaterialInterface`,
  `MaterialCompileLifecycle` and result handling. Share map installation,
  configuration lookup, readiness, diagnostics, invalidation and release.
  Keep pending jobs, request deduplication, cancellation, waiting, source
  currency and node diagnostics in the Editor producer.
- [x] Use one resource status API for unrequested, preparing, ready and
  failed resources. Reuse existing state where equivalent. Migrate Engine,
  Renderer, preview, thumbnails, tools, Sandbox and tests. Remove duplicate
  compile-status adapters, fake completed jobs and Game compilation loops.
  Keep resource lifetime protection and stale-result rejection.
- [x] Make Game preparation enter the cooked consumer directly. Editor
  may also select it by payload policy. On missing or rejected data report
  preparation failure and use normal fallback. Failed authored analysis
  invalidates the current preview. Never restore a previous valid map to
  mask failure. Retain already submitted resources until safe release.

**Retire and test.** Rewrite `MaterialGamePreparationTests` and
`MaterialCookGameDrawTests` around readiness, actionable failure category,
resource visibility and draw behavior. Remove exact compiler wording and
job-count requirements from Game. Retain Editor lifecycle, publication,
shutdown and reload tests for races, cancellation and recovery.

**Acceptance**

- [x] Queries have no preparation side effects. Missing, invalid, replaced
  and released maps cannot publish stale bindings. Successful retry restores
  rendering. Verify render-proxy lifetime and PSO precaching independently
  of material compilation.
- [x] Editor handles concurrent requests, late results, preview failure,
  recompile and shutdown. Game owns no compile queue, wait, task identity
  or authored diagnostics and cannot fall through to source compilation.

### Stage 6: Separate Cook production from cooked admission and loading

**Outcome.** Engine produces cooked products in Editor and admits them
through the same bounded reader in both profiles.

- [x] Separate Cook recipes, platform enumeration, encoding and authored
  preparation from `MaterialCookedProgram` decoding, bulk data loading and
  `SerializeCooked`. Share field definitions and format limits. Audit
  generic asset hooks and cooked-to-cooked transfer before removing any
  writer. Keep a required generic transfer independent of graph production.
- [x] Retain target, configuration, pass compatibility, entry completeness,
  binding reflection, code identity, collection, resource and layout checks.
  Admit Preshader data once before publishing the immutable program.
  Remove graph reconstruction, repeated structural checks during execution,
  source-key regeneration and parallel validation implementations.
- [x] Verify DHT, class registration, package reference collection, asset
  reload and Cook stripping. Keep Engine expression and function classes.
  Remove graph payload, editor property references and accidental authored
  dependencies from cooked packages. Confirm Engine runtime public includes
  do not pull producer APIs through umbrella headers or generated code.

**Retire and test.** Use Editor `MaterialCookTests` and
`MaterialFunctionCookTests` to produce fixtures. Game consumes fresh
packages without constructing graphs or synthetic programs. Keep focused
corruption tests at admission. Remove tests requiring graph round trips
through Game or duplicate checks per draw.

**Acceptance**

- [x] Headless Cook succeeds for base, inherited, function-derived,
  textured, collection and quality variants. Both profiles consume the
  same products. Inspect cooked references for retained graph objects.
- [x] Reject truncated, oversized, wrong-target, stale-pass, missing-stage,
  invalid-binding and malformed-uniform products before registration.
  Verify fallback and absence of partial publication or source repair.
  Fully admitted maps execute without structural rescans.

### Stage 7: Qualify Editor and Game binaries and retire transitional contracts

**Outcome.** The target boundary is observable in generated code, artifacts
and real rendering. All temporary migration contracts are gone.

- [x] Audit Engine, Sandbox, plugins, generated reflection, public includes
  and tests. Remove temporary guards around dead branches, aliases, unused
  compiler exports, compatibility fixtures and test-only access paths.
  Keep the permanent Editor capability and editor-data guards.
- [x] Build Win64 Debug Editor and Game consumers including Sandbox,
  SandboxPluginBuild, DurinAssetTool and SandboxGameReceipt where applicable.
  Exercise independent Editor and Game build graphs because reflected
  virtual interfaces, public headers and module dependencies changed.
  Build matched Release and Shipping Game artifacts to catch configuration
  differences, optimization masking and accidental packaging dependencies.
  Inspect the actual linked Engine image or monolithic executable per preset.
- [x] Automate a bounded regression check using existing build/test
  tooling. Inspect effective source selection and preprocessed API probes,
  generated code, defined and unresolved object symbols, imports, exports
  and receipts. Use link maps or debug symbols when stripping or LTO hides
  internals. Include positive controls for known runtime symbols and an
  Editor MIR producer. Fail on missing artifacts or an inconclusive scan.
  Avoid an exact symbol-count snapshot or a ban on all shader-related names.
- [x] Run affected Editor graph, compiler, DDC, lifecycle, Cook, rendering,
  preview, thumbnail, reload and PSO suites. Produce fresh Cook data and
  run both Game suites in separate processes. Exercise actual Vulkan draws,
  parameter changes, missing data and fallback. Validate changed platform
  consumers on supported hosts and record remaining platform gaps.
- [x] Publish lasting ownership and capability rules in the material and
  relevant build or asset documentation. Record final evidence and any
  deliberate differences from UE. Validate changed documentation and
  all plans including archives before completing the plan.

**Retire and test.** Replace checks for compiler availability, expression
vtable shape, old cache internals and exact diagnostics with cross-target
capability checks and product behavior. Keep Editor algorithm tests and
Game negative admission tests at their owning boundaries.

**Acceptance**

- [x] Debug, Release and Shipping Game include zero active MIR APIs,
  emitter Build slots, MIR implementations or references, material source
  generators, translation caches and authored compiler entry points.
  No material producer dependency on ShaderBuild or DDC appears in Game
  linkage, startup or replay. Class registration, shader code sharing,
  Preshader execution and PSO creation remain available.
- [x] Editor produces and caches shaders, edits graphs and cooks without
  UI dependencies in the headless path. Game loads, updates and draws the
  products without authored data, compiler loading or runtime recompilation.
  Attach concise per-preset artifact and behavioral results, explain any
  skipped coverage and leave unmet required gates open.

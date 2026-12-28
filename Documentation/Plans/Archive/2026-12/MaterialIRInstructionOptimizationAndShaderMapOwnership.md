# Material IR Instruction Optimization and Shader Map Ownership Plan

Summary: Give each MIR instruction one representation, optimize pure values during emission, and separate transient translation from shader map publication and shader job caching.

Last reviewed: 2026-12-27

Status: Archived
Completed: 2026-12-27

## Current Status

Stage 7 completed on 2026-12-27. All seven stages are complete.

#### Stage 7 implementation

The shader manager now handles generated material requests through its
ordinary ordered result slots. It requires one shader per material job.
Only final assembly pairs those products with the ordered entries. This
removes the job wrapper, back-pointers into a translation, a second sort
and a per-entry search. A translation used for inspection owns no stage
products. Cancellation and failure drain accepted work before delivery.

The output validator checks the complete registered selection and each
stage's variant, target, entry point, frequency, layout, schema and bindings.
The compiler uses its frozen selection. Cooked admission independently
derives the selection and checks the serialized list. Removed the parallel
stage-only validator and migrated malformed input and Metal fixtures to
the full map check. Statistics now describe a current installed map or
return no snapshot. Failed edits leave fallback and no stale statistics.

The Engine and Sandbox source, plugin, fixture and documentation audit
found no surviving legacy instruction views, exported module mutation,
pre-fold depth, selected digests, prior-map reuse or material-side stage
cache. Value interning remains local to emission. Pointer checks for
borrowed MIR lifetime and actual resident map ownership remain meaningful.
The shared fixture builds a detached input and calls the same selection,
translation and job generation as production.

The Cook fixture samples TintTexture at an off-center UV, adds a switched
tint at high quality and uses the sample alone at low quality. Game reloads
the serialized stage inventory, checks code hashes and reads back the
rendered colors for inherited, static and texture overrides. Source reload
separately covers a changed water include, shared interface changes,
failure and recovery.

No derived format or shader meaning changed in Stage 7. The final versions
are compiler 31, generator 42, adapter 28, authored map key v5, pass contract
39, binding schema 7 and cooked map schema 10. Preshaders remain separate.

#### Stage 7 validation

Windows MSVC Debug Vulkan on the Stage 1 host, changes over `8e66ee717`.
Fixture repairs in `b30aeb0c6` move a local RDG queue out of an MSVC
command lambda and confine static mesh material authoring to Editor.
Both presets still exercise the shared scene tests.

- Win64-Debug-DurinEditor passed 4,341 cases in 100 targets. Both presets
  covered every ordinary EngineTests target, plus the relevant ShaderBuild
  consumers. Editor included material, collection, creation and ShaderBuild
  qualification and the WaterBodiesDemo scene. Vulkan dispatch recorded
  432 samples. Five cases lacked symlink privileges (two asset deletion,
  three DDC). Seven optional profiling cases lacked CSV settings (two
  Content Browser, one Details, four Outliner). No material skips.
- Built Sandbox, DurinAssetTool, SandboxPluginBuild and SandboxGameReceipt.
  Exported fresh material products and cooked WaterBodiesDemo. With both
  corpus directories set, Win64-Debug-DurinGame passed all 489 cases in
  24 targets including cooked shader libraries, material preparation,
  missing and corrupt products, Game draw and cooked water Vulkan replay.
- After removing the cache probes, eight Editor targets passed 257 cases.
  The optional dispatch replay skipped in this rerun had already passed
  above. WarmInputTiming passed again after removing the emission probe.
  Metal fixture changes await macOS validation. No Windows gates remain.

| Input | Emissions | Stored / live | Arena blocks | Module bytes | Slang bytes | Estimated map bytes | Isolated median/p95 µs |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | --- |
| Large | 191 | 191 / 191 | 6 | 13,444 | 7,542 | 146,876 | 464/588 and 459/544 |
| Nested | 13 | 6 / 5 | 1 | 1,332 | 3,192 | 146,844 | 497/660 and 493/616 |

Two fresh processes used eight warm-ups and 100 alternating installed
requests per workload, sorted indices 50 and 95. Storage sampling used
separate captures outside timing. Total emission attempts and stored values
match Stage 1. Estimated map sizes match Stage 6. Native small and large
MIR storage tests reported 1,426 and 5,522 bytes. The repeated constant
case stored one value for 4,096 attempts and rejected the next attempt.
Maximum layout measured 6,133/8,168 µs concurrently and 2,890/3,205 and
2,953/3,205 µs alone. Peak process working set reached 137,261,056 bytes.
Small publication median/p95 over five samples was 43,911/69,036 µs
synchronously and 32,065/36,658 µs asynchronously with submission
3,342/9,072 µs. No timing improvement is assumed.

- Installed and resident hits added zero captures, translations or jobs.
  Explicit source inspection translated once on CPU. Three queued users
  including one cancellation shared one capture, one translation and six
  DDC hits. No backend work was needed.
- In each of two processes the initial six requests hit DDC. Roughness
  0.4876123 hit memory for both vertex entries, Shadow and HitProxy and
  DDC for GeometryFragmentMain and FragmentMain. Dropping resident maps
  produced six memory hits. A fresh 0.4876721 edit compiled only those
  two pixel entries. They hit DDC in the next process.
- ShaderBuild batches of eight after one warm-up measured median cold,
  DDC and memory times of 521.519, 34.7283 and 3.9597 ms over three batches.
  Profiler allocation samples were unavailable. MIR block counts above
  measure arena allocations only.

Local evidence under `Build/` includes `MIR7-Editor.txt` and
`MIR7-Game.txt` with target lists and matching logs, `MIR7-final.log`,
`MIR7-clean.log`, `MIR7isolated*.csv`, `MIR7-layout*.log`,
`MIR7-Material*.csv`, `MIR7Dispatch.csv`, `MIR7-emit.log`,
`MIR7-stage*.log`, `MIR7-cold*.log`, `MIR7-Initial*.log`,
`MIR7-Authored*.log` and `MIR7-Cancel*.log`.

Stage 6 completed in `8e66ee717`.

#### Stage 6 implementation

Engine admits one authored ShaderMap ID. The owner state must be valid.
Detached fixtures supply their own revision and use the same key as Cook.
Compiler revision 31 and key format v5 invalidate old map identities. The
generator and ShaderBuild output formats are unchanged. The graph fingerprint,
selected program digest, prior-map stage copying and stored stage input and
dependency hashes are gone. Detached validation enforces input bounds.
Only local MIR interning hashes individual values during emission.

| Decision | Owner and consumer | Inputs and invalidation coverage |
| --- | --- | --- |
| Admit, join, install and Cook | Engine builds the authored ID. Resources, the compiling manager, the resident registry and Cook consume it. | Owner revision, expression dependencies, effective static booleans, quality, feature level, target, limits, compiler, builder, adapter and pass versions, registered layout contract and ordered selected source dependencies. Configuration, source reload, stale producer, function and binding tests exercise changes. Dynamic and scheduling edits reuse the ID. |
| Share a pending capture | The expression summary holds weak captures under that same ID. | Concurrent users share detached input. Summary replacement checks freshness. Release, cancellation and shutdown tests cover lifetime. |
| Reuse a stage | ShaderBuild prepares immutable requests and owns memory, in-flight and DDC lookup. | Generated path and source, verified imports, macros, compiler environment, target, entry, frequency and static uniforms. Factory, permutation, shared interface, include, macro, forced build, corrupt product and subscriber cancellation tests cover invalidation and admission. |
| Blend within one base | Post-process settings first match base, location and priority. The maps compare published products directly. | Both maps must exist. Matching IDs suffice. Otherwise compare target, variants, canonical static properties, uniform and collection layouts and ordered stage code hashes. Tests cover missing, equivalent, alpha override and cooked programs. |

The opt-in ShaderBuild trace records requests, memory hits, validated DDC hits
and actual backend entry compilation at their respective boundaries. It keeps
no shader products. A map miss generates all selected requests. The manager
only publishes a complete validated group.

#### Stage 6 validation

Windows MSVC Debug Vulkan on the Stage 1 host, changes over `acbb259b4`.
All 999 cases in 28 Editor targets passed without skips. The selection adds two targets to the Stage 5 suite,
`RenderShaderBuilderTests` and `RenderShaderCacheTests`. Rebuilt
Sandbox, the Game receipt, the material replay corpus and WaterBodiesDemo.
All 11 Game cases passed in `MaterialCookGameDrawTests`,
`MaterialGamePreparationTests` and `CookedWaterBodiesDemoVulkanTests`.
Metal requires macOS and remains untested.

Two separate processes replayed the Stage 1 roughness value 0.4876123.
Each first request hit DDC for all six stages. The resident repeat submitted
nothing. Changing only roughness submitted six requests, hit memory for both
vertex stages, Shadow and HitProxy, and hit DDC for GeometryFragmentMain and
FragmentMain. Clearing only resident maps yielded six memory hits.
To exercise cold pixel products without clearing user caches, a separate
probe used 0.4876321. Only GeometryFragmentMain and FragmentMain reached
the backend. Both hit DDC in the next process. Neither run compiled a vertex
stage. Temporary capture and translation probes showed one capture, one
translation and six DDC hits for three queued consumers including a canceled
consumer. An installed repeat added no capture or translation. A resident
hit skipped capture and translation until explicit source inspection.
The probes were removed before the final compiler, lifecycle and reload run.

A unique shared vertex interface edit exercised the backend for all affected
entry points. The split compilation test still rejects mismatched stages.

| Workload | Live | Slang bytes | Estimated map bytes | Stage 1 median/p95 µs | Stage 6 isolated median/p95 µs |
| --- | ---: | ---: | ---: | ---: | --- |
| Large | 191 | 7,542 | 146,876 | 505/938 | 477/704 and 473/642 |
| Nested | 5 | 3,192 | 146,844 | 549/1,083 | 507/664 and 515/676 |

Eight warm-ups and 100 alternating samples per workload in each process.
Installed requests submitted no jobs. Each map retained 208 fewer estimated
bytes than Stage 5. Peak working set was 137,072,640 bytes. Maximum graph
layout measured 6,562/13,142 µs during the concurrent run. The higher p95
did not reproduce in isolation (2,835/3,162 and 2,924/3,204 µs versus Stage 1
6,597/7,503 µs). No timing gain is inferred.

Local evidence under ignored `Build/` includes `MIR6-editor.log`,
`MIR6-game.log`, `MIR6-final.log`, `MIR6-selectors.log`, `MIR6Dispatch.csv`
(432 samples), `MIR6-stage*.log`, `MIR6-cold*.log`, `MIR6-Initial*.log`,
`MIR6-Authored*.log`, `MIR6-Cancel*.log` and `MIR6isolated*.csv`.
Stage 7 repeats the complete acceptance run and reviews remaining contracts.

Stage 5 completed in `acbb259b4`.

#### Stage 5 implementation

Pending consumers retain a capture and layout for freshness and binding
checks. Compile jobs own the translated module and linked evaluation through
result processing. Published maps retain compiled output and an optional
live value count. No translation or source is installed. The resident lookup
before capture and the final lookup under the join lock both accept complete
same-ID maps regardless of origin. Registration no longer replaces a map
to add editor data. Installed references survive cache eviction.

Editor source inspection checks the displayed ID, current dependencies and
rebuilt request, then translates on demand without submitting shader jobs.
Pending, failed and mismatched requests cannot supply source for an old map.
Reload generates ordinary stage requests. Stage 6 still owns removal of the
capture fingerprint and the material-side stage input hash used to reuse
prior code. The translation's duplicate identity fields are gone. This stage
changes neither generated shader semantics nor the Cook payload format.

#### Stage 5 validation

Windows MSVC Debug Vulkan on the Stage 1 host, changes over `8f1b54411`.
All 943 cases across 26 Editor targets passed, including lifecycle, shutdown,
reload, editor interaction, compilation, Cook, rendering and Water. Tests
observe capture release after shared success, failure, cancellation and
shutdown. A stripped resident hit supports inspection without changing the
request, retained size or registered map. Reload checks stage work and output.

All 11 cases in the Game targets `MaterialCookGameDrawTests`,
`MaterialGamePreparationTests` and `CookedWaterBodiesDemoVulkanTests` passed
using fresh material and Sandbox Water products. The shared inspection and
volume fixtures use the runtime frame helper to keep ShaderBuild out of Game.
The replay covers texture overrides, static variants, readback and missing
or corrupt stages. Metal qualification still requires macOS.

| Warm input | Live values | Slang bytes | Stage 4 map bytes | Stage 5 map bytes |
| --- | ---: | ---: | ---: | ---: |
| Large | 191 | 7,542 | 168,648 | 147,084 |
| Nested | 5 | 3,192 | 153,236 | 147,052 |

Map sizes are retention estimates. The full run reported a peak process
working set of 136,994,816 bytes and maximum layout median/p95 of 4,545/6,653
microseconds. Two isolated processes measured installed request median/p95
in microseconds of 471/555 and 474/556 for large, 505/539 and 514/654 for
nested, using eight warm-ups and 100 samples per workload. These measurements
do not establish a speedup. Local evidence under ignored `Build/` includes
`MIR5-editor.log`, `MIR5-game.log`, `MIR5-recheck.log`, `MIR5-rendering.log`,
`MIR5isolated1.csv`, `MIR5isolated2.csv` and 432 Vulkan dispatch samples in
`MIR5Dispatch.csv`. Repeat the end-to-end gate after Stage 6.

Stage 4 completed in `8f1b54411`.

#### Stage 4 implementation

Expression and Water builders pass borrowed `MIR::FValueRef` values directly.
Durin uses an alias for `const FValue*`. UE 5.8 also carries input provenance
on its reference. Durin already records the current expression and function
in the graph builder. Neither a handle table nor path metadata is needed.

The depth requirement was revised after the UE comparison. Recursion bounds
the active expression stack. Expansion budgets charge nodes, links and input
text before simplification. Stored MIR depth is computed once per new value
from earlier operands and independently verified on detached input. The
regression test folds 128 square roots of one, accepts an identity applied
to a depth-64 value and rejects an actual 65th level.

`FValueBuilder` validates type and stage, eliminates exact identities, folds
eligible constants and interns pure values by hash and structural equality.
Ordered operands distinguish gradients and native arguments. Stage-local
Slang generation inlines constants and projections and materializes shared
samples once. Compiler and generator revisions advanced to 30 and 42.

#### Stage 4 validation

Windows MSVC Debug on the Stage 1 host, changes over `dd7bf2e13`.
All 861 cases in 22 editor targets passed without skips, including compiler,
function, lifecycle, qualification, Water, static mesh and Vulkan suites.
`Sandbox` built and the Game preset passed `MaterialGamePreparationTests`.
The full Cook-to-Game replay remains a Stage 7 gate. Metal was not run.
The per-entry source test checks a shared sample feeding two channels and
separate resource, gradient, coordinate, mode and bias cases. One crossing
feeds two consumers in the interface test. The Vulkan readback compares
two independently authored crossings with the direct pixel-stage time value.
The live varying limit uses distinct inputs. The tests also cover invalid
domains, exact one versus adjacent floats, signed zero, non-finite operands,
stage restrictions, original diagnostics and exact/one-over budget checks.

| Warm input | Stored / live | Arena blocks | Map bytes | Stage 1 Slang bytes | Stage 4 Slang bytes |
| --- | ---: | ---: | ---: | ---: | ---: |
| Large | 191 / 191 | 6 | 168,648 | 9,740 | 7,542 |
| Nested | 6 / 5 | 1 | 153,236 | 3,221 | 3,192 |

Both workloads retain the Stage 3 value counts, arena blocks and map sizes.
The expansion test admits 4,096 repeated constants into one stored value
and rejects the next attempt. Maximum layout median/p95 was 3,648/6,070
microseconds. Peak process working set reached 138,510,336 bytes.

With eight warm-ups and 100 alternating samples per workload, installed
request median/p95 in microseconds was 876/994 large and 967/1,131 nested
during the full run. Two isolated processes measured 497/680 and 483/567
large, 538/717 and 518/604 nested. The higher full-run medians did not
recur in isolation. These timings do not establish a speedup. Local evidence
under ignored `Build/` includes `MIR4-editor.log`, `MIR4Warm.csv`,
`MIR4isolated1.csv`, `MIR4isolated2.csv` and 432 Vulkan dispatch samples
in `MIR4Dispatch.csv`.

Stage 3 completed in `dd7bf2e13`.

#### Stage 3 implementation

The builder owns stable arena values until freeze publishes one immutable
module with its domain and roots. The local index checks membership and
doubles as the destruction list on abort or last release. Native calls own
their payloads. Readers share the module without a mutable list, per-value
control blocks or root patching. Tests build independent inputs and cover
growth, foreign references and worker access after the original reader
releases its handle. The occurrence table remained until Stage 4.

#### Stage 3 validation

Windows MSVC Debug, same host and Vulkan workloads as Stage 1, on the
Stage 3 changes over `ba4f69349`. All 860 cases in 22 editor targets
passed, including all ten qualification cases, shutdown, cancellation,
function reuse and the rendering and static mesh consumers. See local
`Build/MIR3-editor.log` and 432 replay samples in `Build/MIR3Dispatch.csv`.
`Sandbox` built and the Game preset passed `MaterialGamePreparationTests`.
After removing the default test graph factory, the four affected targets
passed all 310 cases again. The Metal fixture migrated but macOS execution remains open.

| Warm input | Stored values | Arena blocks | Module bytes | Map bytes | Change from Stage 1 |
| --- | ---: | ---: | ---: | ---: | ---: |
| Large | 191 | 6 | 13,444 | 168,648 | +2,872 |
| Nested | 6 | 1 | 1,332 | 153,236 | +400 |

The 197 individually owned values in Stage 1 now occupy seven arena
blocks. Nested stores six values of which five are live. Block counts
exclude the index, roots and variable payload allocations. Map estimates
now include unused arena space, index and root capacity and dynamic payload
capacity. The old estimate omitted ownership blocks and native bodies.
Adding 4,096 bytes to a native body raised the module estimate from 1,426
to 5,522 bytes. These numbers do not establish a change in total heap use.

With the Stage 1 warm-up and alternating order, 100 installed requests per
input measured median/p95 of 508/643 microseconds for large and 547/672
for nested. See `Build/MIR3Warm.csv` and `Build/MIR3Timing.log`.
The medians remain close to Stage 1.

Stage 2 completed in `ba4f69349`.

#### Stage 2 validation

On Windows, the final editor run passed 625 cases across 17 targets,
including compiler, function, lifecycle, shader reload, graph editing,
persistence, package, cook, runtime, Water and Vulkan tests. All ten
`MaterialQualificationTests` ran. The large Vulkan dispatch replay
completed with 432 samples in the local `Build/MIR2Dispatch.csv`.
`Sandbox` built and `MaterialGamePreparationTests` passed on the Game preset.
The shared fixtures also passed 232 cases in `StaticMeshTests`,
`StaticMeshSceneVulkanTests`, `StaticMeshMaterialTests` and
`ThumbnailVulkanTests`, bringing the editor total to 857 cases.
The Metal fixture was migrated by source inspection. Metal execution
requires macOS. End-to-end cooked replay remains a Stage 7 gate.

#### Stage 2 implementation

The [value and operand contract](../../../Runtime/Rendering/Materials/MaterialExpressionBuilding.md#validation-and-publication)
now applies to the emitter, detached validation, analysis, fingerprints and
Slang generation. The signature checks actual arity before reading a slot.
Both validation paths check each reference against preceding values before
resolving its semantics. Fixture code uses the same semantic resolver.
The old tag order and fingerprint field sequence are unchanged. Module
storage, folding policy and shader map ownership remain with later stages.

| Authored path | Concrete value and ordered uses | Slang consumer |
| --- | --- | --- |
| Add through `BinaryArithmetic` | `FOperator` carries Add and the converted left and right operands | The operator switch uses slots 0 and 1 when the value survives folding. |
| `EmitTextureRead` with Grad | `FTextureRead` carries dimension, mode, texture, coordinates, DDX and DDY | `SampleGrad` selects the sampler from the resource and passes slots 1 through 3 in order. |
| Water Gerstner waves through `CallShaderFunctionFile` | `FShaderFunctionCall` owns the detached definition and a bounded argument list | The definition digest names the generated function. The call visits every argument in order, including repeated uses. |

`OrderedArgumentsDetermineTheSelectedProgram` compares program identity
and whole Slang across independent builds with reversed allocation order
and reversed subtraction. The texture mode cases verify active slots,
authored gradient order, changed DDY, vertex legality and resource reflection
for 2D and cube reads. Native body edits change the consuming stage requests.
Malformed references, missing and excess operands, incompatible stages,
swizzle widths, source diagnostics and inactive lanes remain covered.
A source and test search in Engine, plugins and Sandbox found no remaining
operation views, payload selectors, generic value factory or wrapper casts.

#### Stage 1 implementation

Stage 1 completed in `105bcfcf3`. Measurements use the actual starting
revision `7a363aa8f` following the [previous plan](MaterialIRValueArchitectureAndCompilationIdentity.md).
Commit `726b322ff` separately fixed stale geometry frame qualifications
in the Vulkan test consumer.

Authored requests capture selected roots, enter `BeginCompileShaderMap`,
translate the validated graph and prepare jobs before atomic publication.
The synthetic PBR fixture provides detached roots, declarations, static
properties and target. Shared test support resolves registered entries from
the final request, since individual tests vary those inputs. It uses the same
validation, translation and job preparation functions. Ownerless requests
still derive an ID before entering the cook manager pending Stage 6.
Only the detached compiler test fixture can edit raw root arrays.
Source inspection uses the selected translation and uniform set without
submitting jobs.
The API cleanup changes neither emitted code nor persisted formats.

#### Stage 1 baseline

Windows MSVC `Win64-Debug-DurinEditor`, Vulkan, i7-14700KF and RTX 3090.
Diagnostic measurements only. Raw samples are local under ignored
`Build/MIR1/` unless specified. Repeat with the same inputs and cache
preparation. Do not treat the host timings as regression thresholds.

- All 10 `MaterialQualificationTests` passed before migration. Maximum graph
  layout median/p95 was 6,597/7,503 microseconds over 100 samples after the
  first layout (`Build/MIR1-before.layout.csv`). Publication workloads
  recorded 374,116,352 bytes peak process working set. See `qualification.log`.
- Two fresh `WarmInputTiming` processes used temporary event counters and
  exported `warm.csv`, `repeat.csv`, `first.log` and `repeat.log`. With
  eight warm-ups and 100 alternating samples each, first-run installed
  request median/p95 in microseconds was 505/938 for large and 549/1,083
  for nested (sorted indices 50 and 95). No installed request reached worker
  translation. The two captures took 204 emission attempts and appended
  197 allocated values. Large and nested respectively had 191 and 5 live
  values, 165,776 and 152,836 retained map bytes, and 9,740 and 3,221
  whole-source bytes. Node counts exclude temporary prototypes.
- After warming shared stages, a default surface with roughness 0.4876123
  requested six jobs. Four hit memory. GeometryFragmentMain and FragmentMain
  built locally on the first run and hit DDC in the next process. A repeated
  resident request submitted zero jobs. Clearing only the map cache produced
  six memory hits. This isolates cold pixel products without clearing shared
  user caches. `behavior-before.log` covers compiler, lifecycle, function
  and reload tests including concurrent subscribers, layout changes and
  failure. The probes were removed before implementation.

#### Stage 1 validation

- The final Windows editor run passed 557 cases in `MaterialCompilerTests`,
  `MaterialCompileLifecycleTests`, `MaterialFunctionTests`,
  `MaterialShaderReloadTests`, `MaterialRuntimeTests`, `MaterialCookTests`,
  `MaterialEditorInteractionTests`, `WaterZoneVulkanTests`,
  `RenderShaderBuilderTests`, `RenderShaderCacheTests`,
  `RenderShaderContractTests`, `MaterialSceneVulkanTests`,
  `MaterialSceneTexturesVulkanTests`, `MaterialRenderingVulkanTests`,
  `StaticMeshRenderPreparationVulkanTests` and
  `WaterSurfaceRenderingVulkanTests`. See `Build/MIR1/final-editor.log`.
  The one skipped `WrappedDispatchAcrossViews` case passed separately with
  inline RHI and `Build/MIR1/Dispatch.csv` (correctness only).
- Authored success and rejected scene reads agreed with detached translation
  on variant selection, layout, generated source or rejection diagnostics.
  Malformed roots, exact/one-over budgets, failed job preparation, split
  compilation and editor inspection passed. The source action reaches the
  same selected generator without a job submission call.
- `WarmInputTiming` passed after migration. Built `Sandbox` and passed
  `MaterialGamePreparationTests` on `Win64-Debug-DurinGame`. Symbol search
  included Engine, plugins, Sandbox and tests. Metal consumers require macOS
  and were not run. The full preview-to-Game replay remains a Stage 7 gate.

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

- [x] Record the baseline using the qualification matrix below. Trace one
  authored material and one synthetic input through capture, preparation,
  stage requests and publication. Inventory callers in Engine, plugins,
  Sandbox and their tests before narrowing exported APIs.
- [x] Make `MaterialProgramTestFixture.h` supply explicit parameters, roots,
  static properties, target and registered entry selection. Route it through
  the same request validation and translation as authored graphs. Keep
  detached input validation callable at its actual trust boundary.
- [x] Delete raw-module `GenerateMaterialProgramSlang` overloads, inferred
  parameter/layout reconstruction, the null-selection walk in
  `AnalyzeMaterialEvaluation` and the layout-to-declarations validator once
  migrated. Retain live unions needed for layout and interpolators. Move
  synthetic `PrepareMaterialProgram(Input)`, `TranslateMaterialInput` and
  `MakeMaterialShaderStageRequests` conveniences out of production. Inspect
  requests through the real job preparation function. Keep the editor source
  action working through the selected translation until Stage 5.
- [x] Replace whole-module and value-list equality in `MaterialExpressionTests`
  and `MaterialCompilerTests` with checks of resolved operands, selected roots,
  bindings, stage source or program identity as appropriate. Remove module
  equality operators when unused. Move arbitrary replacement and mutable root
  arrays into isolated malformed-input fixtures. Do not export mutation hooks.

**Acceptance**

- [x] The same selected request yields the same required variants, layout and
  diagnostics through the test fixture and normal compiler. No production
  caller invents a selection for source inspection or bypasses admission.
- [x] `DetachedRootsRejectMalformedSchemaBeforeIndexedAccess`,
  `FailedPreparationNeverConstructsShaderWork` and both exact/one-over text
  budget tests still exercise production checks. Invalid input has no jobs or
  partial publication. Editor inspection submits no ShaderBuild work.

### Stage 2: Make concrete values the sole instruction representation

Depends on Stage 1. Give each kind one concrete type through construction,
analysis, hashing and generation.

- [x] Define leaves and instructions directly under `FValue` and
  `FInstruction`. Put the operator and ordered arguments on `FOperator`,
  texture mode and operands on `FTextureRead`, and the signature and arguments
  on calls. Provide one checked kind query and one ordered use traversal.
  Keep optional operands bounded and inspectable without invalid indexing.
- [x] Migrate the emitter, signatures, validation, fingerprinting, analysis
  and generator together. Delete `FOperationView`, `TOperation`, payload
  selector helpers, parallel `FArithmetic`/`FSample` wrappers and generic
  `MakeValue(Operation, Type, Uses)`. Remove casts that infer a second type
  from a payload. Share semantic checks between emission and detached input.
- [x] Rewrite signature, swizzle, native function and texture mode fixtures to
  construct typed instructions. Keep negative arity, type, stage, malformed
  reference and source-location coverage at the first applicable boundary.

**Acceptance**

- [x] Trace Add, TextureSampleGrad and a variable-arity call from authored
  build to Slang. Each reads one typed representation and visits every real
  operand in order. No generic payload translation survives in either project.
- [x] Independent modules give deterministic effective output. Reversing
  subtraction, changing a gradient or changing a native body affects its
  consumers. Inactive fields, storage addresses and allocation order do not.

### Stage 3: Transfer value storage and lifetime to the module

Depends on Stage 2. Share a frozen module across asynchronous readers and
give its builder exclusive mutation rights.

- [x] Allocate stable values in module-owned arena storage. Use module-local
  references with checked ownership and ordered edges. Keep addresses out of
  persisted identities. Destroy nontrivial payloads and variable-length data
  exactly once, including on aborted builds.
- [x] Freeze values and roots together. Move capture, task, translation and
  diagnostic readers to an immutable module handle. Remove per-value
  `shared_ptr`, shared mutable `FValueList` storage, copy-on-write `Edit`,
  root `const_cast` and copy-then-patch workflows. Account for held storage
  while translation still lives on maps.
- [x] Rewrite copy/mutation tests to build independent modules. Test growth,
  shared readers, invalid cross-module references, cancellation, owner
  destruction and shutdown. Keep source diagnostics independent of live
  authored objects.

**Acceptance**

- [x] No per-node ownership control block or value-list clone remains. A
  worker can finish after its owner changes or disappears without touching
  reflected objects or freed storage. Last-reader release frees the arena.
- [x] Maximum and nested graphs, function reuse, canceled subscribers and
  compile shutdown pass. Record allocation and retained-byte changes against
  Stage 1, including native function bodies.

### Stage 4: Simplify and share pure values during emission

Depends on Stage 3. Reduce work before entry traversal without rebuilding the
graph or weakening stage, numeric or expansion rules.

- [x] Charge authored work, links and text in the builder before
  simplification. Bound recursive traversal and actual stored MIR depth
  independently. Remove pre-fold path depth from the contract. Return a
  borrowed value reference directly from emission. Delete the occurrence
  table, handle remapping and per-path metadata. Keep detached validation
  and generated-source limits independent.
- [x] Resolve types and legality first, then simplify, fold and intern. Start
  with exact identities such as multiply by one and redundant projections
  where proven safe. Test signed zero, non-finite behavior, vector widths,
  invalid domains and stage-restricted inputs. Avoid approximate comparisons
  and unsafe cancellation. Preserve declared operand order and error origins.
- [x] Replace the `CanShare` whitelist with semantic equality for pure
  operations and explicit exclusions for effects or distinct evaluation
  contexts. Verify equality on hash collisions. Include resource, sampler,
  coordinates, mode, gradients, bias, stage and interpolation semantics
  wherever applicable. Share identical legal reads and crossings. Preserve
  distinct bindings, derivative contexts and varying interfaces.
- [x] Inline cheap literals and projections in Slang where safe. Keep locals
  for expensive shared values. Remove tests that count temporary names or
  demand distinct indices for equal reads. Split
  `DistinctCalculationsAndIndependentReadsKeepTheirIdentity` into positive
  sharing and semantic separation cases. Adapt
  `MaximumExpandedGraphRespectsInputBudget` to check work charged before
  sharing independently from final value count.

**Acceptance**

- [x] A repeated identical sample feeding different channels emits one
  sample per applicable entry. Different gradients or bindings remain
  distinct. Identical legal crossings share a slot. Test live varying limits
  with genuinely distinct values and check rendered pixels.
- [x] Reject one-over recursion, stored depth, work, link, input text and
  source sizes. Allow long folded chains when their actual MIR and work
  fit these limits. A pixel-only input cannot become legal in a vertex
  expression. Diagnostics identify the correct authored expression.
  No second graph, global sort or reassociation pass exists.

### Stage 5: Separate translation lifetime from shader map publication

Depends on Stage 4. Give authored and cooked maps one runtime contract.

- [x] Keep capture, MIR, evaluation, stage plans and generated source on the
  active compile operation. Release them after the last dependent task.
  Remove completed-map `TranslationData`, `HasAuthoredTranslation`,
  `CanReuseTranslation`, translation memory accounting and same-ID replacement
  based on translation presence. Remove post-publication capture retention
  used solely to enable that reuse. Keep pending capture freshness checks.
- [x] Replace pointer-based stage shortcuts with ordinary request generation.
  Keep the registered map lookup before capture and the atomic final
  lookup/join that closes the race with worker publication. Validate target,
  completeness, bindings and collections before installation.
- [x] Store only the small statistics required by the editor. Regenerate
  source on demand from a matching current request without shader submission.
  Report unavailable or stale source when reconstruction cannot match the
  displayed map. Do not attribute current edits to a previous program.
- [x] Replace `ResidentMapGainsAuthoredTranslationWithoutChangingIdentity`
  with same-ID reuse across stripped and authored consumers. Remove
  translation pointer equality in `MaterialShaderReloadTests`. Verify work
  performed, entry invalidation and output instead. Migrate publication,
  statistics, preview, reload, eviction and Cook fixtures.

**Acceptance**

- [x] A resident map remains usable after all translation storage is freed.
  Reusing a complete compatible map does not compile merely to populate
  editor data. Eviction cannot invalidate installed maps. Verify release
  after success, failure, cancellation and shutdown.
- [x] Test source inspection during pending edits and after reload, failed
  analysis, stale completions and recovery. Shader-affecting edits and failed
  current requests leave fallback. Dynamic overrides continue sharing.
  Cooked Game loads and draws without MIR, editor services or ShaderBuild.

### Stage 6: Consolidate compilation identity and stage caching

Depends on Stage 5. Assign each lookup one owner. Distinguish a submitted
request, a cache hit and an actual backend compile in all measurements.

- [x] Keep the authored ShaderMap ID for early lookup, in-flight joining,
  resident publication and Cook. Include producer versions, effective static
  configuration, registered permutations, target and selected dependencies.
  Keep dynamic values and presentation out. Remove the synthetic no-owner
  map ID branch after fixtures supply real owner identities.
- [x] Delete translation-only `InputIdentity` and `ConfigurationIdentity`
  fields and redundant graph hashing. Preserve input bounds independently.
  Keep configuration encoding needed by the authored key. Scope `GraphKey`
  to actual concurrent capture sharing only. Delete the weak capture index
  if it has no remaining production beneficiary.
- [x] Restrict selected program comparison to post-process blend compatibility.
  Preserve effective static behavior, layout and same-base rules. Test
  missing maps, differing overrides, equivalent instances and cooked maps
  before removing general-purpose selected digests.
- [x] Remove Engine's `HashStageInput`, `InputHash` and previous-map code
  copying. Route effective stage requests through ShaderBuild. Preserve
  dependency selection and reload tracking. Drop stored `DependencyHash`
  where no consumer needs it. Avoid a second cache for generated sources.
  Verify complete request keys, subscriber cancellation and output admission.
- [x] Rewrite `PixelEditsShareVertexProductsAndRequiredSetsAdmitAtomically`
  and reload tests around backend compile counts, dependencies, valid code
  and complete publication. Retain `SplitCompilationPreservesArtifactsAndRejectsMismatchedStages`
  and ShaderBuild cache corruption, source-tree and cancellation coverage.
  Remove redundant pointer, storage-sharing and zero-submission requirements
  from material tests where ShaderBuild owns the hit.

**Acceptance**

- [x] An installed or resident hit bypasses translation. Concurrent equal
  requests share work. With verified warm stage products, a pixel-only edit
  with unchanged vertex inputs causes zero vertex backend compiles. A changed
  shared interface invalidates every affected entry. Test include reload,
  macro and factory changes, producer mismatch, forced rebuild and a fresh
  process with warm DDC. No stale or corrupt product can publish.
- [x] Record the surviving key fields, owner, consumer and invalidation tests.
  Compare Stage 1 costs and resolve regressions at the responsible layer.
  Any proposed extra reuse mechanism needs measured evidence and a recorded
  design decision before implementation.

### Stage 7: Qualify the complete pipeline and retire obsolete contracts

Depends on Stages 1–6. Verify the architecture as shipped across all owners.

- [x] Audit Engine and Sandbox source, plugins, tests and current guidance for
  retired APIs, mutation paths, identity encoders, pointer assertions and
  alternate compilation paths. Trace arithmetic and texture emission through
  to a rendered and reloaded product. Remove transitional scaffolding.
- [x] Update [expression building](../../../Runtime/Rendering/Materials/MaterialExpressionBuilding.md),
  [material lifecycle](../../../Runtime/Rendering/Materials/MaterialSystem.md),
  [shader stages](../../../Runtime/Rendering/Materials/MaterialShaderStages.md),
  [vertex evaluation](../../../Runtime/Rendering/Materials/MaterialVertexEvaluation.md)
  and [editor inspection](../../../Editor/Architecture/Materials/MaterialEditorLifecycle.md)
  as their contracts change. Audit producer, adapter, pass and cooked schema
  revisions against the final formats.

**Acceptance**

- [x] Complete the qualification matrix on final relevant inputs. Cover all
  ordinary EngineTests targets because shared ownership affects asset load,
  editor lifetime, publication and rendering beyond compiler tests. Include
  ShaderBuild consumers and uncovered Sandbox binaries. Record all skips,
  unsupported platforms and remaining gates. Resolve material regressions
  before closing the plan.
- [x] Document final measurements and remaining ownership boundaries. Validate
  documentation and complete the plan only when required evidence is present.

## Qualification and handoff

Follow [build guidance](../../../Agents/BuildAndRun.md) and
[test guidance](../../../Agents/Testing.md). Search all projects in `Durin.dworkspace`
on shared API changes. Use affected targets at each stage and reuse applicable
results. Invalidate affected derived products in the stage that changes their
meaning. Verify a stale producer is rejected before reuse. Rebuild Cook data
when needed. Do not defer version changes to Stage 7.

| Scenario | Evidence |
| --- | --- |
| Small, maximum, repeated and nested graphs | Use `MaterialCompilerTests`, `MaterialFunctionTests` and `MaterialQualificationTests` including `WarmInputTiming`. Record expanded work, live values, allocations, peak and retained bytes, source size and phase times. |
| Cold build, installed hit, resident hit, simultaneous requests, fresh process with warm DDC | Isolate cache state per scenario. Count captures, translations, submitted jobs, memory/DDC hits and backend compiles by variant. Use `MaterialCompileLifecycleTests`, `RenderShaderBuilderTests`, `RenderShaderCacheTests` and `RenderShaderContractTests`. |
| Pixel edit, shared layout change, dynamic override, source reload and failure | Check required variants, bindings, backend work, diagnostics, cancellation, fallback and recovery in lifecycle, shader reload, editor interaction and shutdown suites. |
| Preview through Cook to Game | Use the [Cook replay](../../../Runtime/Rendering/Materials/MaterialSystem.md#cook-and-compatibility) with a static variant and dynamic texture override. Export fresh products with `MaterialCookTests` and run `MaterialCookGameDrawTests` and `MaterialGamePreparationTests` in the Game preset. Verify readback and missing/corrupt stages on the supported backend. |

Capture comparable CPU and cache measurements in Stage 1 and repeat affected
rows in Stages 3–6 and at final acceptance. Fix the corpus, build preset,
backend, hardware, cache preparation, warm-up and sample count. Record median
and p95 with raw samples under ignored `Build/` or a retrievable CI artifact.
Compare work counts first. Investigate reproducible timing or memory regressions
before accepting a tradeoff. Do not infer a performance gain from test success.

Update Current Status and checked tasks with the tested revision, environment,
selection, results, evidence location and open gates in each implementation
commit. Use the exact plan path and stage heading for commit trailers.

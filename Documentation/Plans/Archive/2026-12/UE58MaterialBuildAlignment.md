# UE 5.8 Material Build Alignment Plan

Summary: Align material resource caching, MIR analysis and ShaderMap compilation with UE 5.8 while retaining Slang stage reuse, reflection and detached worker inputs.

Last reviewed: 2026-12-14

Status: Archived
Completed: 2026-12-14

## Current Status

Stage 7 completed on 2026-12-14 at `bc2efb1c0` plus the final stage
projection cleanup. `FMaterialIRToSlangTranslation` owns the projected
request and its input hash. The workspace audit found no old resource alias,
alternate whole-program job path, duplicate target parser or temporary
compiling map. Only assembly and cooked decoding construct mutable maps in
production. The runtime and editor contracts document ownership, weak
references, detached analysis, Slang projection and reflection.

Final DevTool evidence on Win64 Debug (885 passed, counting each case once):

- DurinEditor `all` built Engine, Sandbox, RoadWeaver and editor consumers.
  MaterialCompilerTests (139), MaterialCompileLifecycleTests (41),
  MaterialCompileShutdownTests (1), MaterialShaderReloadTests (1),
  MaterialRuntimeTests (108), MaterialFunctionTests (32), MaterialPackageTests
  (14), MaterialEditingPersistenceTests (66), MaterialGraphEditingTests (115)
  and MaterialEditorInteractionTests (80 plus one opt-in case) passed.
- The opt-in WaterVulkanPreviewMatchesDirectRuntimeSubmission case passed
  separately with `DURIN_WATER_PREVIEW_PROOF_DIR`. The two 128x128 RGBA8
  readbacks matched byte for byte. WaterSurfaceRenderingVulkanTests and
  WaterZoneVulkanTests were build-only checks.
- RenderShaderContractTests (88), RenderShaderCookIntegrationTests (1),
  RendererSceneContractTests (182) and the StagedBuildWorkloadBaseline CPU
  qualification (1) passed. This is correctness evidence only.
- MaterialCookTests (6) exported fresh data under
  `Build/MaterialCookGameReplay-UE58-bc2efb1c0`. DurinGame passed
  MaterialGamePreparationTests (1) and MaterialCookGameDrawTests (8) on
  NVIDIA GeForce GTX 1060 6GB, Vulkan 1.4.312. The draw gate included
  disabled and cleared overrides, depth and culling changes, texture
  readback, missing stages and corrupt library data.
- The Windows host checked all three target contracts. The target label
  encoding, generated Metal code path, physical bindings and native library
  consumption are unchanged. No native Mac or Metal run is claimed.

### Earlier stage evidence

Stage 6 passed on Win64-Debug-DurinEditor at `18706c248` plus this stage's
manager changes. DevTool passed MaterialCompileLifecycleTests
(41), MaterialCompilerTests (139), MaterialCompileShutdownTests (1) and
MaterialShaderReloadTests (1). Known IDs use a single synchronized admission
and publication path. The detached pre-ID table remains for shared normalization.
The compilation owns subscribers and a transient number. The second active
index and temporary shader maps are gone. Forced fanout now checks exact
delivery counts for one cancellation, one installation and a failed callback.
Selected finish, replacement, stale completion and shutdown passed.

Stage 5 passed on Win64-Debug-DurinEditor at `c08cc009d` plus this stage's
resource changes. DevTool passed MaterialPackageTests (14),
MaterialCompileLifecycleTests (41), MaterialRuntimeTests (108),
MaterialShaderReloadTests (1), MaterialFunctionTests (32),
MaterialEditorInteractionTests (80) and MaterialCookTests (6).
The concrete resource resolves its base through one weak owner to avoid
stale ancestry. Disabled static overrides and dynamic instances inherit the
selected rendering resource. Explicit editor requests retain local status.
All installation paths check the map and live collections. Pending lookup is
synchronous so only compilation needs a finish operation. Stage 7 covered the Editor all
build and cooked Game replay.

Stage 4 passed on Win64-Debug-DurinEditor at `09688363e` plus this stage's
analysis changes. DevTool passed MaterialCompilerTests (139),
MaterialShaderReloadTests (1), MaterialCompileLifecycleTests (41),
MaterialRuntimeTests (108), MaterialFunctionTests (32) and the CPU qualification
case MaterialQualificationTests.StagedBuildWorkloadBaseline (1). The latter
exercised projected jobs and cold/warm counts. Timings are diagnostic only.
Fresh and reused analysis share one map identity and output path. Source-only
reload retains the linked evaluation. Whole-material inspection creates no jobs.
No generated shader language or binding format changed.

Stage 3 passed on Win64-Debug-DurinEditor at `8d84ecace` plus this stage's
snapshot changes. DevTool passed MaterialCompilerTests (139),
MaterialCompileLifecycleTests (41), MaterialShaderReloadTests (1),
MaterialPackageTests (14), MaterialEditorInteractionTests (80),
MaterialFunctionTests (32), MaterialCookTests (6), MaterialRuntimeTests (108)
and RendererSceneContractTests (182). MaterialQualificationTests and
WaterSurfaceRenderingVulkanTests built only. Owner requests share an immutable
graph independently of the current shader environment. The detached input
adapter remains for direct callers. Invalid source ordinals are rejected even
when an authored map is resident. Stage 7 records final platform coverage.

Stage 2 passed on Win64-Debug-DurinEditor at `adf46534f` plus this stage's
layout changes. DevTool passed MaterialCompilerTests (138),
MaterialCompileLifecycleTests (41), MaterialShaderReloadTests (1),
MaterialCookTests (6), MaterialRuntimeTests (108), MaterialFunctionTests (32),
RenderShaderContractTests (88) and RenderShaderCookIntegrationTests (1).
The registration fixture observed one root and environment callback per
selected test variant per layout, including finalization. Map construction
no longer chooses default variants. The shared source manifest retains its
independent default inventory for cache compatibility. The private key
encoding is derived once during layout construction and kept for reuse
by existing IDs. Cooked validation still recomputes expected variants.

Stage 1 passed on Win64-Debug-DurinEditor at `5bb3e7d34` plus the target
migration in this commit. DevTool passed MaterialCompilerTests
(138), MaterialCompileLifecycleTests (41), MaterialShaderReloadTests (1),
MaterialCookTests (6), RenderShaderContractTests (88),
RenderShaderCookIntegrationTests (1) and RendererSceneContractTests
`FPSOPrecacheTests.*` (39). PSO request sharing also consumed the old
string and now compares typed targets. The three key/archive labels are
unchanged. Host tests verified projection for all profiles and rejection of
unknown labels and altered digests. Native Metal execution remains untested.

Stage 0 passed on Win64-Debug-DurinEditor with the instrumentation and
tests committed in `5bb3e7d34`. DevTool ran
MaterialCompileLifecycleTests (41), MaterialCompilerTests (137) and
MaterialShaderReloadTests (1). All passed outside the sandbox after MSVC
C1902 prevented the sandbox build. No behavioral baseline failures.

- `InitialCompilationQueriesDoNotSelectAnInvalidMaterial` forces a request
  between cache registration and delivery. One cold layout, capture and
  translation produced one job per required variant with forced DDC misses.
  The resident request added no capture, jobs or backend compilations.
  Exactly one map was installed after both requests retired.
- `DistinctTranslationsShareOneProgram` observed two detached translations,
  one job set and two installations. The forced miss backend compiled once
  per default variant. `SharedFailureUsesEachRequestingGraphsDiagnosticOrigin`
  separately tests node, port and call-path mapping at result delivery.
- `WaterLightingOnlyRequestsWaterZoneSurface` changed the lighting include.
  Only water color variants generated jobs. Graph capture and translation
  deltas were zero, with one installation. Backend hit rates are cache-dependent.
- The remaining regression rows apply as the owning stages change, including
  final Cook/Game and platform gates. No timing or GPU qualification claimed.

### Stage 0 baseline

| Path | Ownership and handoff at d188ddf80 |
| --- | --- |
| Authored | On the game thread, `MaterialProgramPreparation.cpp` selects a resource. `MaterialInterface.cpp` resolves the environment and authored ID, checks resident maps and captures on a miss. `MaterialCompileLifecycle.cpp` associates the request. |
| Detached | `MaterialCompilationResults.cpp` groups matching input requests. `MaterialShaderCompilation.cpp` resolves a content ID on the worker for graphs without a base ID. Distinct inputs can join after normalization. The manager runs inline without a scheduler. |
| Delivery | Manager completion detaches subscribers, queues owner results and rebinds diagnostic origins. Game-thread admission checks association and freshness. `SetGameThreadShaderMap` installs and dirties the proxy for ordered render publication. |
| Preview | MaterialEditor's `MaterialPreview.cpp` requests background preparation for the selected feature level and quality. UI source inspection uses `GenerateMaterialProgramSlang`. |
| Cook | `MaterialCook.cpp` captures the platform configurations on the owning thread, submits detached work to `CompileMaterial`, waits or polls and verifies input freshness before writing. Scoped offline preparation in the lifecycle bypasses the resource queue and waits for the selected handle. |
| Cooked Game | `MaterialProgramPreparation.cpp` reads and decodes the configured map on the game thread, registers and installs it. `MaterialCook.cpp` also decodes during Cook validation. Neither reader needs graph translation. |

Direct source and test consumers include Engine, Renderer, DurinEd,
MaterialEditor, EngineTests, RenderCoreTests and Metal shader/RHI tests.
The initial workspace search found no direct use of the resource, ShaderMap,
MIR, compiler environment, shader target identity or cache entry symbols in
Sandbox or RoadWeaver source and tests. Repeat symbol searches per migration.

- `MaterialBuildVersion.h` has normalization 24, generator 40 and adapter 28.
  `GetMaterialBuildVersion` also accounts for GLM. Program format is 32,
  binding schema 3 and cooked map schema 3.
- `BuildAuthoredShaderMapId` writes `Durin.AuthoredMaterialShaderMap.v3`.
  Detached maps hash `DurinMaterialShaderMap`, canonical content and stage
  dependencies. `HashMaterialInput` and `BuildMaterialRequestKey` serve
  pre-translation reuse. `HashStageInput` covers projected compiler input.
- Stage 1 should preserve the three established target labels in keys and
  serialized map/entry fields. `MaterialCookedProgram.cpp` already stores
  typed stage targets including the profile digest. Require exact agreement
  and reject unknown labels. No format change is intended.
- `MakeMaterialShaderCompileRequest` and `MakeMaterialShaderStageRequests`
  are inspection helpers in tests. Production uses `PrepareMaterialShaderJobs`.
  Keep the production path distinct from whole-source preview.

## Goal

Give each build decision one owner. A material resource requests a map for one
configuration. A single resolved layout determines the required variants.
The builder produces one analyzed module. The Slang translator projects that
module into independent jobs. Only complete maps reach the render proxy.

Follow the [material roadmap](../../../Roadmaps/MaterialSystem.md) and preserve the
existing [compile lifecycle](../../../Runtime/Rendering/Materials/MaterialSystem.md#compile-lifecycle),
[expression semantics](../../../Runtime/Rendering/Materials/MaterialExpressionBuilding.md),
[stage sharing](../../../Runtime/Rendering/Materials/MaterialShaderStages.md) and
[editor workflow](../../../Editor/Architecture/Materials/MaterialEditorLifecycle.md)
through each cutover.

### Reference and ownership

Use symbols under UE 5.8 `Engine/Source/Runtime/Engine/Private/Materials/`
as behavioral references. Follow the new MIR branch of `FMaterial::Translate`.
Implement the contracts in Durin with its existing thread and module boundaries.

| UE 5.8 reference | Durin destination and responsibility |
| --- | --- |
| `MaterialShared.cpp` — `GetShaderMapId`, `BeginCacheShaders`, `FinishCacheShaders`, `BeginCompileShaderMap`, `SetGameThreadShaderMap` | `FMaterial` owns the cache lifecycle. `FMaterialResource` supplies the concrete material or static instance and configuration. `DMaterialInterface` selects resources and schedules edits. |
| `MaterialShader.cpp` — `AcquireMaterialShaderMapLayout`, `SubmitCompileJobs`, `IsComplete` | Acquire one immutable variant layout. Job submission and completeness use the same ordered requirements. |
| `MaterialIRModuleBuilder.cpp` — `Build`, graph analysis, linking and finalization | Keep `DMaterialExpression::Build(MIR::FEmitter&)`. Split the builder at the immutable snapshot boundary. Perform normalization and module analysis on workers. |
| `MaterialShared.cpp` — `Translate_New`, and `MaterialIRToHLSLTranslator.cpp` | `FMaterialIRToSlangTranslation` consumes the analyzed module. ShaderBuild owns compilation and reflection. Engine validates logical bindings against physical allocations. |
| `MaterialShader.cpp` — `Compile`, `AddCompilingDependency`, `AcquireFinalizedClone` | Share a producer across requesting resources. Publish an immutable completed map. Durin keeps cancellation, freshness and diagnostic locations per subscriber. |

Keep per-stage Slang source projection, independent VS/PS reuse, typed
Shader/VF registration, reflection-driven bindings, bounded detached data and
ordered render publication. Keep the existing ShaderBuild cache and cooked
library boundary. Coordinate profile and payload changes with
[Metal Cooked Libraries and Load Preparation](../../MetalCookedLibrariesAndLoadPreparation.md).

Exclude legacy CodeChunk translation, a second production translator,
new shading features, mandatory Slang generics, asset graph format changes
and persistent whole-map DDC. Evaluate whole-map caching separately only if
cold-process measurements establish a need.

### Identity and invalidation

| Question | Authority | Reuse rule |
| --- | --- | --- |
| Can the resource accept this result? | Request association and owner input stamp | Match the current resource, edit and dependency generation before installation. |
| Can requests share a complete map? | `FMaterialShaderMapId` | Authored IDs precede graph capture. Detached inputs without an authored ID derive a content ID after normalization. Both include relevant target and dependency state. |
| Can analysis be reused? | Translation key owned by the analyzed module | Match selected graph semantics, roots, parameter and collection schemas and analysis settings. Exclude source-only changes that leave analysis unchanged. |
| Can a stage be reused? | Shader job input identity | Match projected source, variant, target profile, compiler, macros, schema and applicable source dependencies. A whole-map change alone cannot invalidate shared code. |

Keep declaration IDs, layout compatibility and diagnostic source ordinals
separate. Revisions and owner pointers never enter portable content keys.
A dependency fingerprint may skip source projection only when the previous
analysis and every input to that projection are known compatible.

## Implementation Stages

Stages are sequential. In each stage migrate callers and tests with the
owning change, remove the superseded path and update the affected contract
documentation. Search source and test roots for all projects declared in
`Durin.dworkspace` before changing shared APIs. Use the
[build workflow](../../../Agents/BuildAndRun.md) and
[test workflow](../../../Agents/Testing.md#choose-execution) for affected targets.
Record the tested revision, selections, results and remaining gates in Current
Status. Keep raw reports under `Build/`. Reuse applicable passing evidence.

### Stage 0: Characterize the build and freeze observable behavior

- [x] Trace authored, detached, preview, offline Cook and cooked Game entry
  points through `MaterialInterface.cpp`, `MaterialProgramPreparation.cpp`,
  `MaterialCompileLifecycle.cpp`, `MaterialCompilationResults.cpp` and
  `MaterialShaderCompilation.cpp`. Record owners, thread transitions and
  affected consumers in Engine, Sandbox and RoadWeaver.
- [x] Extend existing material fixtures where coverage is missing. Observe
  layout resolution, graph capture, translation, per-variant jobs, cache hits
  and installations on cold, resident, joined and reload paths. Separate
  generated jobs from backend executions and DDC hits.
- [x] Inventory key encodings, cooked readers, compiler versions and test-only
  entry points. Identify any intentional changes before modifying persistent
  bytes. Record baseline failures separately.
- [x] Exit when the regression matrix below has named fixtures and reproducible
  baseline observations, including a forced producer/completion race and
  independent subscriber diagnostics.

### Stage 1: Unify shader target identity

- [x] Carry the existing RHI `FShaderTargetIdentity` through environment,
  selection, generation, reload, finalization and Cook. Preserve platform,
  backend, intermediate/output formats and settings digest.
- [x] Remove target prefix tests and fallback-to-Vulkan branches from
  `MaterialProgramCompiler.cpp`, `Shader/MaterialShader.cpp`,
  `MaterialProgramGenerator.cpp`, `MaterialShaderCompilation.cpp` and
  `MaterialShaderReload.cpp`. Use a single checked codec at text boundaries.
- [x] Migrate synthetic version-string identity tests to typed profile
  changes or explicit invalid-input tests. Preserve stable encodings where
  possible. Version affected cache or Cook formats and reject incompatible
  data before use if their meaning changes.
- [x] Exit when SPIR-V, MSL source and metallib resolve consistently through
  selection, jobs and validation. Unknown labels, invalid combinations and
  mismatched digests cannot silently select a backend or alias a product.

### Stage 2: Resolve one material shader map layout

- [x] Evolve `FResolvedMaterialShaders` into `FMaterialShaderMapLayout`.
  Resolve registered types, VF, available passes, permutation parameters and
  callbacks once per layout. Store a canonical variant sequence with entry
  roots, schema inputs, macros and source roots. Derive lookup indexes from it.
- [x] Replace repeated registry scans in `SelectMaterialShaderEntries`,
  `GetMaterialShaderCompilationOptions` and `CaptureShaderContracts`.
  Derive graph root unions and required custom outputs from the layout.
  Bind current source fingerprints separately from structural selection.
- [x] Consume the layout in snapshot capture, ID construction, job formation,
  finalization and `IsComplete`. Retain a compact immutable requirements
  projection on completed maps. Remove independently mutable copies of
  `Names`, `RequiredEntries` and hand-maintained contract bytes where derived.
  Keep independent verification at cooked and external input boundaries.
- [x] Exit when each fresh layout chooses the baseline variants, roots and
  macros once, including editor exclusions, VF permutations and required
  outputs with no color pass. Missing, duplicate or wrong stages fail admission.

### Stage 3: Separate graph capture from compilation configuration

- [x] Split `MIR::FCompilerInput` into an immutable graph snapshot and
  explicit build inputs. Keep selected MIR, declarations, collection data and
  source ordinals together. Keep owner stamps and request-specific navigation
  on the owning thread. Select roots and static branches before dispatch.
- [x] Replace the overlapping `AcceptedGraphInput`, `CachedCompilerInput`
  and saved-environment predicates in `FMaterial::BeginCacheShaders` with
  one snapshot compatibility decision. Check function revisions, collection
  schema, selected roots and effective static state. Always supply current
  shader dependencies to a reused graph.
- [x] Validate external and offline inputs through the same checked boundary.
  Retire duplicate request validation between manager admission and
  `TranslateMaterialInput`. Keep structural checks on each distinct IR form,
  source bounds and owner freshness checks at publication.
- [x] Exit when source-only reload reuses compatible graph data, changed
  selectors or schema invalidate it, and workers cannot access mutable
  authoring objects. Preserve lazy location recovery on resident hits.

### Stage 4: Build one analyzed MIR module and project Slang jobs

- [x] Consolidate normalization, active parameters and collections, uniform
  layout, stage analysis, linking and source remapping in the module builder.
  Evolve `FMaterialTranslationData` into the immutable analyzed result.
  Give `FMaterialCompilationOutput` one producer for semantic facts and let
  finalization add verified bindings. Preserve multiple origins after folding.
- [x] Give the Slang translator one production path from module and layout
  to projected stage requests. Reuse it for job inspection. Keep whole-material
  source in the editor diagnostic API. Migrate tests off the parallel
  `MakeMaterialShaderCompileRequest` path and delete it.
- [x] Centralize the identity rules above. Keep input fingerprints private to
  graph reuse and stage dependency shortcuts private to job preparation.
  Remove duplicate identity assembly from fresh and rebound translations.
  Preserve authored lookup before translation and detached content sharing.
- [x] Exit when equivalent graphs, changed functions, WPO, interpolation,
  texture samples and custom outputs retain baseline semantics. A pixel-only
  edit can share vertex code. Reflection mismatches prevent publication.
  Editor source inspection submits zero compilation jobs.

### Stage 5: Align material resources and cache lifecycle

- [x] Replace `using FMaterialResource = FMaterial` in
  `MaterialCompileLifecycle.h` with the concrete owner binding described by
  UE `Public/MaterialShared.h` (`FMaterialResource : public FMaterial`) and
  `UMaterial::AllocateResource`. Move base material, optional static instance,
  effective properties and owner-specific capture there. Keep Durin weak
  owner references and configuration-specific ownership. Avoid an empty
  subclass or duplicate request state.
- [x] Move common ID resolution, cache lookup, compile initiation, finish,
  cancellation and installed map access onto `FMaterial`. Align
  `BuildShaderMapId` with `GetShaderMapId`. Distinguish finishing a pending
  cache lookup from waiting for compilation only where the operations differ.
  Retire `DMaterialInterface::RequestProgramCompile` orchestration and
  overlapping lifecycle helpers after migrating callers. Keep edit policy
  and resource selection on the interface.
- [x] Route resident, fresh and cooked products through the same installation
  checks for configuration, completeness, parameters and live collections.
  Keep owner freshness checks for pending requests and ordered proxy updates.
  Cooked Game must never invoke authoring or Slang compilation.
- [x] Exit when None, Background and Synchronous modes, local preview
  configurations, static overrides, inherited lookups and dynamic parameters
  preserve behavior. Inheriting instances allocate no redundant local resource.
  A compatible installed map stays usable during replacement.

### Stage 6: Unify admission and completion in the compiling manager

- [x] Give `FShaderCompilingManager` one synchronized decision for a known
  map ID. Return a resident result, attach to a live producer, start one or
  fail explicitly. Keep the early authored lookup before capture and recheck
  under synchronization at handoff. Admit detached inputs when their ID is
  known. Never hold the manager lock during owner capture, waits or callbacks.
- [x] Let each request own its subscriber state and each compilation own its
  subscribers and jobs. Retire temporary maps used solely for dependency
  bookkeeping, duplicate join logic in `CacheMaterialShaders` and
  `AdmitShaderMap`, and redundant indexes after migrating finish, priority,
  cancellation, shutdown and statistics. Keep a pre-ID index only for
  genuinely distinct detached work.
- [x] Deliver outcomes through one resource association and generation check.
  Rebind diagnostics per subscriber. Preserve failure, cancellation and
  installation errors as distinct outcomes. Keep offline and synchronous
  execution on the same product path.
- [x] Exit when forced interleavings cover completion during admission, one
  canceled subscriber, last-subscriber cancellation, stale completion after
  edit, producer error, selected finish and shutdown drain. Assert one live
  producer per ID, one terminal delivery per accepted subscriber, no stale
  installation and no stranded work.

### Stage 7: Qualify consumers and retire remaining legacy contracts

- [x] Audit all workspace callers, public headers and test fixtures for old
  aliases, target parsing, alternate selection and translation paths, and
  mutable half-built maps. Remove compatibility forwarding and obsolete tests
  only after their behavioral assertions have a new owner.
- [x] Verify the matrix against final relevant inputs. Require an Editor
  `all` build for the public resource hierarchy and shared header changes
  across modules. Cover affected Game and Cook consumers separately because
  editor-only data can hide invalid dependencies. Record platform coverage
  precisely and leave unexecuted required gates open.
- [x] Update the owning runtime and editor contracts, record differences from
  UE and the rationale for each, validate documentation and close only with
  evidence for every required row.

## Regression matrix

Use the existing material test files under
`Engine/Tests/Native/EngineTests/Private/Materials/` as starting points.
Preserve existing behavior unless a stage explicitly replaces an invalid input
contract. Compare deterministic counts and outputs before making timing claims.

| Scenario | Starting fixtures | Required observation |
| --- | --- | --- |
| Cold, warm and joined requests | `MaterialCompileLifecycleTests`, `MaterialProgramPublicationTests` | Cold build installs a complete map. Resident hit needs no graph emission or jobs before installation. Joined requests share translation and preserve separate locations. |
| Graph and variant changes | `MaterialCompilerTests`, `MaterialExpressionTests`, `MaterialFunctionTests` | Selected roots, defaults, function calls, invalid graphs, canonical sharing and per-stage job sets match expectations. Detached equivalent inputs share code without losing request configuration. |
| Source and data changes | `MaterialShaderReloadTests`, `MaterialParameterCollectionTests`, `MaterialInstanceTests` | Source-only changes refresh affected stages. Value-only edits cause zero jobs. Schema changes cannot reuse incompatible bindings. |
| Editor and concurrency | `MaterialPreviewTests`, `MaterialEditingSessionTests`, `MaterialCompileShutdownTests` | Compile, Apply, Save, preview quality, cancellation and shutdown preserve resource isolation and freshness. |
| Cook and rendering | `MaterialCookTests`, `MaterialCookGameDrawTests`, `MaterialRenderingTests` | Fresh Win64 Vulkan Cook and Game draw verify base and static instance output, exact bindings and fallback. Reject corrupt or incompatible maps. |
| Target profiles | `MaterialCompilerTests`, `MaterialGamePreparationTests` | Exercise all three profile contracts and invalid combinations on the host. Require native Mac validation of affected source or library paths if generated Metal code, bindings or library consumption changes. Host checks alone establish no native Metal result. |

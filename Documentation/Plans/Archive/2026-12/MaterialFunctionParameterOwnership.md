# Material Function Parameter Ownership Plan

Summary: Let functions own their editable parameters, collect them into the calling material's schema and remove 22 forwarding inputs from WaterZoneSurface without changing instance behavior.

Last reviewed: 2026-12-30

Status: Archived
Completed: 2026-12-30

## Current Status

Completed on Win64. Functions own the 22 defaults and expose only the
two normal inputs across both calls. The [runtime contract](../../../Runtime/Rendering/Materials/MaterialSystem.md#reusable-functions)
and [Water authoring guide](../../../Runtime/World/WaterSurfaces.md#surface-detail)
describe the shipped behavior. Stage 3.5 supersedes the earlier duplicate
and caller validation rules. Stage 0 reviewed UE 5.8.2 CL 56702186 against
Durin `6736e4b9e`. Stage 3.5 rechecked local UE 5.8.0 CL 53629095 at `e83e76070d`.

The [resource and proxy plan](../../MaterialResourceAndProxyOwnership.md) supplies
the runtime ownership model. Its native Metal qualification remains separate.

### Stage 6 evidence

Tested with MSVC x64 and Vulkan on Win64 Debug. The original Stage 1
revision and local artifacts were unavailable in this checkout. Recreated
the pre-migration controls at `04b4020c9` with the unchanged shipped assets.
This isolates the asset migration. It does not compare the Stage 1 and
Stage 6 engine binaries. Local evidence is under `Build/MFPOStage6/`.

- Saved a pre-migration `/Game/WaterBefore.WaterBefore` instance and recorded
  the two surviving call edges, 22 definitions and four CPU queries.
  Two independent processes and a default instance produced identical
  near and far images. Used the Stage 1 Sandbox coordinates, time 0.75 s,
  257 by 257 SRGBA8, StudioSky ready and view heights 5 and 75.
- On a copy of the plugin content, matched each input by port GUID,
  replaced eleven terminals per function with the original declarations,
  refreshed call bindings and removed the forwarding nodes. Used
  `SetFunctionExpressions`, `SetMaterialExpressions` and `SavePackage`.
  Reloaded the candidate in a clean process before installing all three
  packages. Both original normal port GUIDs and their links survived.
  Low and High programs used all 22 names. The old instance retained both
  numeric overrides, explicit null and SharedClamp. Clear restored defaults.
- Compared `variants` and `verified` in separate processes. The declaration
  manifest, normal links, ocean, lake, river and mouth queries matched.
  All eight images matched byte for byte across the two heights with
  defaults, numeric overrides plus either null texture, and restored values.
  Each override variant changed pixels. Clear restored the default images.
- Final SHA-256 under `/Plugins/Water/Materials`:
  `WaterZoneSurface` `e4279ca1de2841e555960b8f813932b392a84c93eb0b443a1a0d63a183afe889`,
  `WaterTextureSurface` `7a13926baec01a80704ee4bc5bee9fa3e3a1300a788d92900e00aea08b81fb92`,
  `WaterRiverFlowmaps` `f71cfa63c53ae328cf4684982afed279d4e8e6158d94270a4e464e851a7f1be2`.
- Cooked `/Game/Levels/WaterBodiesDemo` with the Sandbox project and
  Win64 Debug Game receipt into `Build/MFPOStage6/Cooked`. All 16 packages
  published with zero hits and zero omissions. The material and its normal
  texture were present without authored function packages. With
  `DURIN_WATER_DEMO_COOK_DIR` pointing there, Game passed
  CookedWaterBodiesDemoTests. Editor passed the same cooked scene checks
  using a temporary fixture with the Editor Water subsystem registration.
- Removed probes before the final Editor run. `final.xml` records 13
  targets passed, zero failed or skipped, including WaterZoneTests,
  WaterBodiesDemoSceneTests, the Stage 4 suites, persistence, runtime,
  function, compiler, expression, scene and Cook tests. Only assets,
  WaterZoneTests and documentation changed since the Stage 5 runtime
  qualification. The generic replay inputs are unchanged. No additional
  platform is claimed.

### Stage 5 evidence

Based on `40a238a59` with the implementation in this commit. Moving the only
reference to a default texture into a nested function initially produced five
runtime packages instead of six. Cook retained the function as a build input
but missed its texture. Object hooks now report additional hard references
from cooked serialization. The material reports effective texture defaults.
No shader or package format change was needed.

MSVC x64 Win64-Debug-DurinEditor passed AssetCookTests, CookFunctionalTests,
PackagePersistenceTests and MaterialCookTests. The final fixture releases its
two authored function packages during cleanup. `Build/MFPOStage5/Cook5` contains
the exported corpus. The texture variant contains both textures, three material
assets and a collection. Neither authored function package is required.
A nested scalar edit recaptured the base, subsequent unchanged inputs hit,
and the shared shader library remained byte-identical across hits.
Separate Editor and Win64-Debug-DurinGame processes passed MaterialCookGameDrawTests
with that corpus, including Low and High bindings, overrides and clear, missing
and damaged stage data, recovery and the ShaderBuild exclusion check.
Game also passed MaterialGamePreparationTests. Both presets built `all`
after the shared Cook context change. See `Build/mfpo5-4.log` for the
three unaffected suites, `Build/mfpo5-5.log`, `Build/mfpo5replay.log` and
`Build/mfpo5game.log` for final material coverage.

### Stage 4 evidence

Based on `f68da76b5` with the implementation in this commit. MSVC x64,
Win64-Debug-DurinEditor passed all four Stage 4 exit targets plus
MaterialFunctionTests, MaterialCompilerTests, MaterialRuntimeTests,
MaterialExpressionTests and MaterialCookTests (9/9, `Build/mfpo4d.log`).
Function and material menus now use expression eligibility directly.
Tests covered cross-asset paste with UV links, sample conversion and undo,
isolated default edits, Apply, rename, history and reopening a fresh draft.
Nested mixed input/parameter graphs exposed declaration paths separately
from inherited values. Existing preview, orphan and dependency tests passed.
A connected texture resource must be disconnected explicitly before converting
its sample. No Water packages changed.

### Stage 3.5 evidence

Based on `9910dc792` with the implementation in this commit. MSVC x64,
Win64-Debug-DurinEditor passed MaterialFunctionTests, MaterialExpressionTests,
MaterialCompilerTests, MaterialRuntimeTests, MaterialGraphEditingTests,
MaterialEditingSessionTests and MaterialCookTests (7/7, `Build/mfpo2.log`).
Tests exercised shared defaults in authored order, instance overrides across
a source change, GUID rename repair, one invalid caller alongside a compiling
caller, and recovery. No new runtime provenance or cross-asset transaction.
The existing Cook suite does not replace Stage 5 replay.

### Stage 3 evidence

Based on `f4479e469`, tested with MSVC x64 at the revision carrying this
entry. Local reports are under `Build/MFPOStage3/`.

- Body replacement and reflected edits classify changes from the same
  structural comparison. Function editor revisions advance independently
  of persisted shader state. A nested default edit notified the caller
  once and retained its reachability view and map. Presentation edits kept
  the map. Saving and reloading an edited function preserved the caller's
  shader map ID. Renaming a parameter repaired a GUID-bound override,
  retired a pending compilation and produced a new map.
- Capture rejects emitted inputs outside the effective schema. Low and
  High programs used disjoint inputs. Existing invocation, static pruning
  and selected output tests passed. Configured previews kept their maps
  on default edits and requested a refresh on structural edits.
- Two independent callers shared defaults and retained separate overrides.
  Tests covered reads before compilation, late first use, parent shadowing,
  dynamic leaves, explicit null textures, clear, texture reload, garbage
  collection and retained uniform snapshots.
- Win64-Debug-DurinEditor passed 18 targets in `final.xml`, including all
  four exit targets, shutdown, graph, editing, reload, Cook and Water tests.
  After strengthening only scene and texture assertions, both affected
  targets passed again in `extra.xml`. The other results still apply.
  MaterialCookTests exported `Cook2`. Editor and Win64-Debug-DurinGame
  passed MaterialCookGameDrawTests in separate processes. Game also passed
  MaterialGamePreparationTests. See `Replay.xml` and `Game.xml`. No targets
  failed or skipped. Function-owned Cook fixtures remain a Stage 5 gate.

### Stage 2 evidence

Based on `f1ddcc99e`, tested with MSVC x64 at the revision carrying this
entry. Reports are under `Build/MFPOStage2/`.

- The Engine dependency walk validates declarations and ports, tracks active
  and completed functions separately and sorts the result by GUID. Tests
  cover repeated and diamond calls, reversed order, preview roots, conflicts
  with both sources, the aggregate limit and atomic cycle rejection. Unbound
  calls contribute no declarations. Dependency validation still rejects them,
  while a preview can compile a different output.
- Authored package reload and duplication preserve function declarations.
  Reloading a nested function removes a discarded declaration from the caller.
  Root setters reject projected defaults, including equal values. A reachable
  parameter accepts an instance override that survives a default change.
- Win64-Debug-DurinEditor passed 17 targets in `final.xml`, including the
  three exit targets, compiler, graph, editing, reload, render, thumbnail,
  Cook and Water coverage. MaterialCookTests exported `Cook2`. Separate
  Editor and Win64-Debug-DurinGame processes passed MaterialCookGameDrawTests
  with this corpus. Game also passed MaterialGamePreparationTests. See
  `Replay.xml` and `Game.xml`. No failed or skipped targets. This exercises
  the existing corpus. Function-specific Cook and Game qualification remains
  in Stage 5.

### Stage 1 evidence

Baseline revision `7e9e2a795` and the Stage 1 changes on that revision
used MSVC x64 and Win64-Debug-DurinEditor. The final source revision is
the commit carrying this evidence. Local artifacts are in `Build/MFPOStage1/`.

- Engine's `Private::CollectLocalParameterDefinitions` reads an expression
  collection and returns validated definitions or a diagnostic. Storage
  validation and Cook use temporary projections. Graph replacement, PostLoad
  and reflected edits publish successful results. Cooked loads validate before
  publishing. The two function prohibitions remain in place.
- Static search covered Engine, plugins and Sandbox. Stage 2 must distinguish
  `Material.cpp` default setters and `GetParameterDeclarations` from read-only
  views. `MaterialReferenceReplacement.cpp` swaps projected data. Graph command
  validation flows through `ValidateStorage`. Function previews use a transient
  root in `MaterialExpressionSnapshot.cpp`. Check the inspector, parameter
  panel, thumbnails, instance reachability, `MaterialCook.cpp` graph capture
  and `SerializeCooked` when extending the schema.
- The complete mounted demo index contained 49 packages. Both functions
  have only `WaterZoneSurface` as a direct caller. `WaterBodiesDemo` references
  it and Water Zone also selects it by default. Workspace asset and source
  searches found no additional callers. Each function has 12 inputs and
  one output. Preserve the Wave Normal input `9a796fcc-6615-44b1-9f22-655da29d8460`
  and Surface Normal input `a25ad274-358e-4b1f-a437-e1cedfa60017`.
- `reference/schema.tsv` records all 24 links, port and node GUIDs, 22
  declaration identities and metadata, texture paths, usage and sampling.
  Both Low and High use all 22. The two texture defaults share an asset
  but have separate GUIDs. `WaterSurfaceDetailNormal` has group `None`.
  `before/WaterBefore.dasset` reloads as `/Game/WaterBefore.WaterBefore`
  with `WaterNearStrength` 0.31, `RiverFlowSpeed` 0.375, explicit null
  `WaterSurfaceDetailNormal` and `RiverFlowNormal` using SharedClamp.
- `reference/demo.tsv` records the caller edges and four CPU samples.
  Sandbox WaterBodiesDemo used Vulkan on an RTX 3090, ES3_1, High, the
  authored StudioSky after readiness, time 0.75 s and 257 x 257 SRGBA8.
  Orthographic views at (0,0,5) and (0,0,75) preserve the same footprint
  with half-width 257/9. Ocean (12,0), lake (-18,12), river (-14,-10.6)
  and mouth (1.5,-9) all differ from the dry control. Three captures per
  height across independent processes were byte-identical. Require zero
  differing bytes under these conditions. Rebaseline repeated controls
  before comparing on another device or driver.
- To reproduce on the baseline revision, apply local `probe.patch` and set
  `MFPO_DIR` to a fresh absolute directory ending in `before`. Run
  `.\DevTool.bat test WaterZoneTests WaterBodiesDemoSceneTests`. Repeat
  with a sibling `reference` directory to reload the old fixture, then a
  `verified` directory on the candidate. `python Build/MFPOStage1/compare.py verified`
  confirmed exact agreement for the manifest, queries and seven images.
  Stage 6 must compare surviving links and declarations by GUID instead
  of expecting the removed links in its new manifest.
- Removed the probe before final tests. `final.xml` records ten passing
  Editor targets, including the four exit suites, WaterBodiesDemoSceneTests,
  graph editing, package, compiler, editing session and Cook tests.
  MaterialCookTests exported `FinalCook`. Separate Editor and
  Win64-Debug-DurinGame processes passed MaterialCookGameDrawTests with
  that corpus. Game also passed MaterialGamePreparationTests. See
  `Replay.xml` and `Game.xml`. No targets failed or skipped. This verifies
  existing cooked behavior. Function-owned defaults remain a Stage 5 gate.

## Goal

Keep function pins for data supplied by a particular call. Let an artist
edit shared defaults where the behavior is authored and override them on
a material instance without wiring them through every caller. Migrate
`/Plugins/Water/Materials/WaterZoneSurface` first. Preserve its appearance,
existing instances, independent textures, shader selection and Water data.

### Reference and decisions

Local UE source is under `Engine/Source/Runtime/Engine/Private/Materials/MaterialCachedData.cpp`.

| UE 5.8.2 reference | Durin decision |
| --- | --- |
| `FMaterialCachedExpressionData::UpdateForFunction` visits dependencies and records function state. | Collect the transitive authored graph once per distinct function. Reuse existing dependency tracking. Invocation-specific MIR expansion remains separate. |
| `UpdateForExpressions` visits ordinary calls with `GlobalParameter` and index -1 and collects parameter metadata. | Keep one global namespace per calling material. Repeated calls share an override. Independent values at different call sites still use explicit function inputs. |
| `AddParameter` and `CheckDuplicateParameterValuesEqual` track duplicates. UE latches the first value and can diagnose disagreement. | Share compatible global parameters. Use the first declaration in authored order, root before dependencies. Diagnose differing defaults. |
| `UpdateOriginalMaterial` publishes before `UpdateMaterialFunctionInternal` refreshes dependents. | Keep publication local. A loaded caller veto would make Apply depend on which assets happen to be open. |

### Target contract

| Concern | Rule |
| --- | --- |
| Authored owner | A concrete parameter expression belongs to exactly one material or function. Its owner stores its GUID, name, type, default, texture sampling data and presentation. Function ports keep their own GUIDs, types, fallback values and call bindings. A parameter creates no port. |
| Effective schema | Engine derives `DMaterial::ParameterSchema` from the root and the transitive ordinary function calls, including branches unused by one permutation. Keep `GetParameterDefinitions()` a borrowed, read-only view. Keep editor provenance sufficient to locate the declaring asset and node. No second mutable copy of defaults in the caller. |
| Identity | Global parameter info and compatible type identify one override. GUIDs track declarations for editing and rename repair. Equal names across owners may share despite distinct GUIDs or presentation. A GUID must not designate different names. Reject same-name type and texture dimension conflicts because MIR and instance lookup require a unique name. |
| Conflict and failure | Validate the edited asset before replacement. Never preflight all callers or roll back unrelated assets. Invalidate a failed caller's effective data, report the conflict, reject invalid compilation and Cook, and recover when fixed. Source paths and nodes aid editor diagnostics only. |
| Reads and writes | Local instance override → nearest parent override → effective base default. A function is never an instance parent. Keep global `FMaterialParameterInfo` and existing typed overrides. A caller cannot edit a function default through a root setter. Direct users to the declaring function or an instance override. Explicit null textures shadow inheritance. Clear restores it. |
| Reachability | The authored schema, the editor's reachable controls and a selected program's live inputs have different lifetimes. Preserve the existing reachability and orphan rules, GUID rename repair, compatible reparenting and map-specific runtime checks. Unused declarations must not add shader inputs. |
| Publication | A default change refreshes affected base projections, texture dependencies and proxy-local values. Presentation-only edits refresh editor views. Neither changes shader identity. Name, type, dimension, graph and port changes invalidate affected state as appropriate. Preserve ordered retirement, deferred uniform evaluation and compatible buffers. |
| Cook and Game | Serialize the effective typed schema and required asset references on the base material. Game consumes cooked data without function bodies, editor provenance, new parameter scopes or shader production. Existing authored port-based functions remain valid. |

Scope covers existing scalar, vector and texture parameter expressions,
including parameterized samples. Keep static switches, collections, Material
Layers, function instances, per-call parameter namespaces and new shader
formats out of scope. No Water-specific logic in Engine, MaterialEditor or
Renderer. Keep `FMaterialResource`, `FMaterialRenderProxy` and bindings under
their existing owners. Reducing graph wiring makes no GPU cost claim.

## Implementation Stages

### Stage 0: Define the parameter ownership contract

- [x] Compare the local UE collection and duplicate rules with Durin. Set
  ownership, collision, default editing, reachability and Cook decisions above.
- [x] Locate both prohibitions in `DMaterialExpressionParameter::IsAllowedIn`
  and `Private::ValidateFunctionStorage`. Identify the root-only schema derivation
  in `MaterialExpressionOwner.cpp`, the second derivation in `DMaterial::SerializeCooked`
  and the function state IDs consumed by `MaterialExpressionSnapshot.cpp`.
- [x] Select the two Water functions and the existing `WaterZoneTests` parameter
  inventory. The 20 scalar and two texture names are the compatibility surface.
  Static inspection establishes the scope. Stage 1 captures executable evidence.

### Stage 1: Establish the baseline and separate declaration collection from graph ownership

Depends on Stage 0. Keep existing assets and public authoring restrictions intact.

- [x] Search Engine, plugins and Sandbox for schema derivation, parameter
  setters, function validation, previews, reference replacement and Cook.
  Trace every caller of the two Water functions, including asset references.
- [x] Load the shipped assets through supported tooling. Record actual call
  port GUIDs and links, declaration GUIDs, names, defaults, groups, order,
  ranges, sampler settings, texture paths and reachable inputs. Save a pre-migration
  instance fixture with scalar and distinct texture overrides for later replay.
- [x] Capture fixed-time near/far ocean, lake, river and mouth references with
  fixed camera, backend, level, quality and lighting. Record comparison tolerance
  from repeated captures before migration. Preserve the commands and revision.
- [x] Extract owner-local declaration validation from
  `DMaterial::DeriveExpressionParameterSchema`. Separate owner mutation from
  reading a derived schema. Reuse existing definition validation and limits.
- [x] Exit with unchanged root-only behavior in MaterialExpressionTests,
  MaterialFunctionTests, MaterialRuntimeTests and WaterZoneTests. Record the
  baseline and actual asset consumers before changing any function signature.

### Stage 2: Admit function parameters and derive one effective schema

Depends on Stage 1. Land storage admission and caller collection together.

- [x] Replace both blanket bans with the same owner-local validation. Replace
  the forbidden-parameter assertion in `MaterialFunctionTests.cpp` while
  preserving invalid port and duplicate node coverage. Support authored
  save, load and duplication without changing existing port-based assets.
- [x] Extend the existing function dependency walk for schema collection.
  Distinguish the active recursion path from completed functions. Include
  transient function preview roots. Keep deterministic ordering and bounded
  aggregation. Do not deduplicate different MIR calls by asset.
- [x] Use the same candidate projection for graph replacement, PostLoad,
  transaction replay and validation. Guard root default setters and reference
  replacement from writing through projected function entries. Never publish
  partial results. Keep parameter creation UI closed until Stage 4.
- [x] Exit when direct, nested, repeated and diamond calls expose exactly one
  definition per declaration before compilation. Test conflicting names,
  GUIDs and types, reversed call order, cycle rejection and failed-edit
  atomicity in MaterialFunctionTests, MaterialPackageTests and MaterialRuntimeTests.

### Stage 3: Propagate edits through compilation, instances and rendering

Depends on Stage 2. Use synthetic graphs before migrating plugin content.

- [x] Audit `SetFunctionExpressions`, reflected edits, `NotifyMaterialFunctionChanged`
  and expression cache stamps. Separate dependency refresh from shader state
  changes. Keep the shader key stable on value and presentation edits, including
  after save and reload. Refresh nested callers once and reject stale completions.
- [x] Validate emitted MIR declarations against the effective schema. Keep
  invocation-specific inputs, output selection, static pruning and Low/High
  reachability. Reuse current Preshader and program input mapping.
- [x] Route value changes through affected base materials and the existing
  dependent-cache invalidation path. Cover no-map reads, late first use,
  parent shadowing, dynamic leaves, explicit empty textures, clear, GC,
  texture reload and retained snapshots. No descendant input expansion.
- [x] Exit when two independent callers share defaults but retain independent
  overrides. Verify unchanged map identity on default edits and correct
  replacement on structural edits using MaterialCompilerTests, MaterialRuntimeTests,
  MaterialResourceTests and MaterialSceneTests.

### Stage 3.5: Simplify parameter identity and dependency contracts

Depends on Stage 3. Engine owns projection and caller invalidation.

- [x] Audit the 128-entry limit. Retain it for bounded Cook records, compiled
  layouts and fixed Preshader input storage. Count merged entries.
- [x] Publish locally. Verify one invalid caller cannot retain stale definitions
  or prevent another caller updating. Exercise recovery and compilation.
- [x] Merge compatible declarations across owners. Keep local editing identities,
  validate every contribution and diagnose default disagreements. Verify a
  single reachable override, rename repair, metadata and source changes.
- [x] Review tests and runtime documentation against the new boundaries.
  Keep provenance editor-only and avoid a second mutable parameter store.

### Stage 4: Enable authoring and instance editing at the correct owner

Depends on Stage 3.5. MaterialEditor consumes Engine's schema and provenance.

- [x] Enable parameter creation, promotion, duplication, paste, rename and
  texture sample conversion in function graphs. Preserve deliberate sharing
  within an owner and avoid accidental GUID aliases on cross-asset paste.
- [x] Show one reachable instance row per merged key with its source,
  group and ordering. Keep function defaults editable in the function draft.
  Report dependent failures on the affected material. Do not dirty source
  assets on preview, cancel or failed Apply.
- [x] Exercise functions with only internal parameters and functions mixing
  parameters with explicit inputs. Check nested previews, Apply, undo/redo,
  reopen, rename repair, orphan removal and dependency refresh.
- [x] Exit when editing a function default updates callers without new pins
  or broken links. Cover MaterialGraphEditingTests, MaterialEditorInteractionTests,
  MaterialEditingSessionTests and MaterialThumbnailTests.

### Stage 5: Cook and replay function-owned defaults without authored graphs

Depends on Stage 4. Prove the generic path before changing shipped assets.

- [x] Verify the effective projection already used by SerializeCooked.
  Verify texture discovery, GC references, dependency stamps, incremental
  recook after default changes and deterministic output. Do not mutate the
  live authored schema during serialization. Reuse the current typed records.
- [x] Add a nested function case to MaterialCookTests and MaterialCookGameDrawTests.
  Export a fresh corpus and replay it in separate Editor and Game processes
  using the same `DURIN_MATERIAL_GAME_CORPUS_DIR`. Exclude authored function
  packages from runtime requirements.
- [x] Exit when both qualities resolve numeric and texture defaults and
  instance overrides, including clear. Validate missing or incompatible data,
  fallback and recovery with MaterialGamePreparationTests. Verify the Game
  process uses no ShaderBuild. Record any demonstrated format blocker before
  widening scope.

### Stage 6: Migrate WaterZoneSurface and qualify the final contract

Depends on Stage 5. This is the first shipped asset migration.

| Destination under `/Plugins/Water/Materials` | Move from WaterZoneSurface | Preserve |
| --- | --- | --- |
| `WaterTextureSurface` | Ten Water Detail scalars and `WaterSurfaceDetailNormal` | Incoming wave normal and normal output |
| `WaterRiverFlowmaps` | Ten River Flow scalars and `RiverFlowNormal` | Incoming surface normal and normal output |
| `WaterZoneSurface` | Remove the 22 forwarded parameter bindings and redundant root declarations | Gerstner height, normal chain, surface properties and Single Layer Water outputs |

- [x] Migrate the three packages together through supported graph editing and
  asset save tooling. Use migration-specific tooling to preserve GUIDs without a general
  cross-asset transaction API. Update every affected call by port GUID. Preserve all 22 parameter
  identities and metadata, surviving port GUIDs and independent texture slots
  even though both textures initially reference the same asset. Leave
  `WaterZoneGerstner`, WaterData, mesh channels and CPU queries unchanged.
- [x] Reload in a clean process. Compare the pre-migration manifest and existing
  instance using the controls documented above. Require zero forwarding pins for those 22 controls, one editable
  entry per name, matching defaults and correct independent override and clear.
  Confirm that the two functions still exchange the expected normals.
- [x] Exercise WaterZoneTests and WaterBodiesDemoSceneTests with the Sandbox
  water demo at fixed time.
  Compare the baseline captures and water queries. Test default, overridden
  and restored values, both qualities and both texture slots. Re-export and
  replay the migrated water material in Editor and Game with the Water plugin
  available. Editor-only WaterZoneTests cannot establish Game compatibility.
- [x] Update [runtime ownership](../../../Runtime/Rendering/Materials/MaterialSystem.md),
  [graph editing](../../../Editor/Architecture/Materials/MaterialGraphOperations.md),
  [editor lifecycle](../../../Editor/Architecture/Materials/MaterialEditorLifecycle.md)
  and [water authoring](../../../Runtime/World/WaterSurfaces.md) as behavior lands.
  Retire obsolete prohibitions and migration-only support.
- [x] Close with tested revisions, configurations, asset identities, skipped
  cases and final-input applicability. Follow the [build](../../../Agents/BuildAndRun.md),
  [test](../../../Agents/Testing.md) and [documentation](../../../Agents/Documentation.md)
  workflows. Reuse unchanged evidence. Validate changed docs and all plans
  including archives. Record any outstanding platform or content gate explicitly.

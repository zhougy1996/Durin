# Package Extensions and Map Packages Plan

Summary: Introduce .dmap for authored maps, centralize physical package resolution and migrate existing World packages without changing logical references.

Last reviewed: 2026-12-20

Status: Archived
Completed: 2026-12-20

## Current Status

Stages 0 through 5 passed. On `965b607b6` plus Stage 5, Win64-Debug-DurinEditor
passed all 20 selected native targets (Stage 3 plus SandboxGameplayTests and
GameExportContractTests). The suite exercised legacy and new maps, ambiguous
packages, redirectors, Save As, PIE, travel and partition streaming. In
RoadSceneIntegrationTests the cooked cell failed package-only map selection
and then streamed successfully with cross-Actor references intact.

Both projects passed DevTool editor startup with `--startup-diagnostics
--exit-after-ticks=30`. After building ExportComponent, ran
`DevTool.bat export --project <project> --output-dir <fresh-directory> --configuration Debug --verify`
for each project. Both staged games completed their 30-tick runs and produced
ExportComplete.json. Sandbox delivered GrayboxStage15.dmap. RoadWeaver
delivered L_RoadWalk.dmap and 29 generated Cell_*.dasset files.
The first export attempts exposed two missing Win64 Debug CRT imports
(msvcp140_1d and msvcp140_2d) and a missing default surface. Added the two
observed imports to the developer CRT policy and included DefaultMaterial
as a Game-target Cook root. Both deliveries contained DefaultMaterial.dasset.

Validation covers Win64 Debug on this development host. Release, clean-machine
and other platform exports remain unverified. Subsequent v17 cleanup retired
offline migration and legacy map filenames after the repository migration.
See the [current package contract](../../../Runtime/Assets/Packages/AssetPackages.md#paths-and-mounts).

On `031b7420b` plus Stage 4, Win64-Debug-DurinEditor built the asset
tool and project plugin inventories. Previewed and applied `--migrate-maps`
to `/Game/Levels` for Sandbox and RoadWeaver. All six verified Linker graphs
retained their object paths. Repeat previews skipped four and two respectively
with zero blocked. EditorAssetWorkflowTests covered external bulk, collision,
failed staging, exclusive access, verification rollback, interrupted rename
recovery and partial cancellation. WorldTests, ProjectAssetReferencesTests,
EditorHostToolTests, RoadSceneIntegrationTests and RoadEditorIntegrationTests
passed after migration. The DevTool asset audit suite passed 35 tests.

On `003a78fdb` plus Stage 3, Win64-Debug-DurinEditor passed the union
of the Stage 1 and Stage 2 targets plus EditorOperationTests (18 targets).
FWorldTests.CookedTravelStreamsRequiredMapWithoutAuthoredFiles committed travel
and activated a required sublevel from a staged Cook with its source hidden.
Covered cache collisions, legacy-name saves, removal of the last World, editor
Save As and warm Cook reuse.

On `b1e699725` with Stage 2 changes, Win64-Debug-DurinEditor built all
for the DObject virtual interface and passed PrimaryAssetTests,
ProjectAssetReferencesTests, PackageRegistryContractTests, AssetMetadataQueryTests,
AssetPackageTests, WorldTests, EditorHostToolTests, RoadSceneIntegrationTests,
RoadEditorIntegrationTests and CookFunctionalTests. Repeated the first three
after adding legacy derived-class lookup and its regression test. The v16 role is the only tag retained
by Cook. The live flag is computed from current exports.

On `eca3920e6` with Stage 1 changes, Win64-Debug-DurinEditor built
DurinAssetTool and Sandbox and passed PackageWriterContractTests,
PackagePersistenceTests, PackageRegistryContractTests, AssetMetadataQueryTests,
AssetPackageTests, AssetPackageReloadTests, AssetCookTests, ContentBrowserDataTests,
ContentBrowserWorkflowTests, EditorAssetWorkflowTests, RoadSceneIntegrationTests
and RoadEditorIntegrationTests. Remaining literal uses are diagnostics, asset-only
import dialogs, test data and extension definitions.

On Win64-Debug-DurinEditor at
`50e879d1b`, WorldTests and EditorHostToolTests passed including redirect travel
and wrong-object rejection. RoadSceneIntegrationTests and RoadEditorIntegrationTests
passed on that baseline with the new package resolution assertion. At this baseline, `/Game/Levels/L_RoadNet` resolved to
`/Game/Levels/L_RoadNet.NewLevel` and loaded successfully. The extension migration
preserved this name. A subsequent explicit rename changed the World path to
`/Game/Levels/L_RoadNet.L_RoadNet`. Tests use temporary content copies.

## Baseline and role policy

The v16 summary, name table and Registry records of all 39 tracked packages
show one top-level export each. Sandbox has four Worlds (GPUInstanceCulling64,
GrayboxStage15, NewLevel, WaterBodiesDemo), RoadWeaver two (L_RoadNet,
L_RoadWalk), Engine none. The remaining 33 include three cooked fixtures.
The literal audit found 34 Engine source files across persistence, Registry,
Engine, editor, maintenance and CLI, one RoadWeaver asset dialog, 44 Engine
and two RoadWeaver test files, two DevTool audit fixtures and no Sandbox
code or separate staging script. Update `.gitattributes` alongside discovery.
See [package paths](../../../Runtime/Assets/Packages/AssetPackages.md#paths-and-mounts)
and [levels](../../../Runtime/World/LevelSystem.md).

| Package role | New source | Cook output | ContainsMap | Map lookup |
| --- | --- | --- | --- | --- |
| Ordinary or redirector only | .dasset | .dasset if retained | No | Follow redirects to a valid target only |
| Unique authored or streaming World, with or without other exports | .dmap | .dmap | Yes | Select the unique World by its serialized name |
| Legacy unique World | .dasset until migration | .dmap | Yes | Same as authored |
| Multiple Worlds | .dasset | .dasset | Yes | Explicit object only |
| PIE | Memory only | None | From exports | Session only |
| Generated cell | None | .dasset | Yes | Streaming only |

Keep DAST v16 and use its extensible Registry tags for map role version 1.
Mark generated cells during Cook. Mark legacy-name saves explicitly and accept
untagged v16 Worlds by class for backwards compatibility. Reject tagged role
mismatches, unknown role versions and duplicate physical identities. A missing
class cannot establish an untagged derived World. Preserve unknown-class
diagnostics during selection and defer migration until classes are available.
Invalidate Registry schema 9 on rollout and re-evaluate roles on cache hits.

## Goal

Make authored maps recognizable to filesystem tools and let engine consumers
query map content consistently without loading a World. Preserve the shared
`DPackage`, DAST codec, Linker, dependency graph and asset lifetime model.
Loading a map still leaves scene activation to the World lifecycle.

### Selected design

- Keep `FPackagePath` extension-free. For example, changing the file from
  `Maps/Main.dasset` to `Maps/Main.dmap` preserves `/Game/Maps/Main` and
  `/Game/Maps/Main.Main`. Preserve explicit export names even when they differ
  from the file stem. No redirector or reference rewrite is needed for this change.
- Put physical extension handling in the shared package path layer. Distinguish
  finding an existing file from choosing a new destination. Two main files for
  one mounted identity are an error even when a cache names only one of them.
  Both extensions use the same stem-based `.dbulk`.
- Extend the existing `EPackageFlags` with `ContainsMap` and expose a matching
  Registry fact. Engine derives it from top-level Worlds, including subclasses.
  CoreDObject and AssetRegistry stay independent of Engine. Persist only the
  content fact, never the live flag mask or session state.
- Use `.dmap` for new authored maps and `.dasset` for ordinary assets and
  redirector-only packages. A map entry point requires exactly one top-level
  World. Other exports retain their identities. Keep generated cells distinct
  from user-openable maps using Cook provenance. A content flag alone cannot
  authorize travel, editing or selection as a startup map.
- Keep legacy World files readable. Opening, scanning and ordinary in-place
  saves preserve their filenames until explicit migration. Defer removal of
  legacy support, external Actor storage and changes to streaming behavior.

## Implementation Stages

### Stage 0: Freeze compatibility and package roles

Depends on the current single-extension behavior. Record the baseline before
changing any reader or writer.

- [x] Inventory extension checks and path construction in Engine, Sandbox and
  RoadWeaver source, tests, tools, staging rules and content tracking rules.
  Identify actual map files through metadata and report ambiguous packages.
- [x] Record a decision table for ordinary assets, authored and streaming maps,
  mixed exports, multiple Worlds, redirectors, PIE and generated cells. Specify
  source and cooked extensions, map flags, openability and invalid combinations.
  Preserve explicit object addressing where package-only lookup is ambiguous.
- [x] Select the DAST version transition and Registry cache invalidation rule
  under the [version policy](../../../Runtime/ObjectSystem/Versioning.md#archive-version-context).
  Define legacy classification when a class is unavailable and how current
  legacy-name saves remain distinguishable from mismatched files.

Exit when the table covers every discovered role and baseline fixtures reproduce
legacy loading, redirect resolution and map selection without rewriting content.

### Stage 1: Centralize physical package resolution

Depends on Stage 0. Keep production discovery and output limited to `.dasset`.

- [x] Introduce `EPackageExtension` and shared parsing, lookup, destination and
  companion-path operations. Keep physical details out of logical identity,
  equality, hashing and serialized object paths.
- [x] Replace scattered concatenation, suffix lengths and extension checks in
  persistence, Registry scan/query/cache, loading, inspection, mutation, reload,
  import metadata, Cook, staging and tools. Retain intentional asset-only filters.
- [x] Test mounted paths, missing files, invalid suffixes, sidecars and cache
  reconstruction. Audit remaining literals against the Stage 0 inventory.

Exit when existing content round-trips with unchanged paths and all consumers
use the same physical resolution rules.

### Stage 2: Publish map content metadata

Depends on Stage 1. Establish the content query before changing filenames.

- [x] Derive map content from the final export set on save and refresh live
  state when exports change. Project the versioned fact through bounded reads,
  Registry snapshots, cache rebuilds and saved metadata publication.
- [x] Validate the fact against exports where type information is available.
  Apply the Stage 0 fallback to older packages without constructing Worlds.
  Preserve errors for unknown types and ambiguous default maps.
- [x] Share the selection rules between `ResolveLevelWorld` and resident
  `FindPackagedWorld`. Keep redirect resolution separate from physical
  classification. Test derived Worlds, mixed exports, redirect cycles, stale
  metadata and generated cells.

Exit when disk, cached and resident queries agree for the same content and
map selection still checks the requested object and its lifecycle requirements.

### Stage 3: Enable both extensions across readers and writers

Depends on Stage 2. Enable readers before producing any new map files.

- [x] Admit both extensions in discovery, cache validation, direct loading,
  inspection, reload and mutation. Reject duplicate stems before publication
  or overwrite, report both paths and validate extension against package role.
- [x] Route creation, Save As, duplication, move, rename, deletion and redirector
  replacement through the destination policy. Preserve the existing extension
  on ordinary saves. Test collision handling with a warm cache and cold scan.
- [x] Carry the resolved extension through Cook manifests, companion checks,
  staging and runtime lookup. Apply the cell policy to generated outputs.
  Include tracked maps in the repository's existing binary storage policy.

Exit when new maps save and reopen as `.dmap`, legacy maps still open, ordinary
assets remain `.dasset` and a staged build can travel and stream using logical
paths without access to source content.

### Stage 4: Migrate legacy maps through canonical resave

Implementation decision (2026-12-20). Use the canonical resave planner with an
offline, metadata-only writer for this operation. Rebuilding live Worlds can
apply unrelated schema and constructor changes. Instead, rewrite the v16 Linker
tables, require unchanged exports, references and bulk bytes, and publish the
verified Registry delta before discarding the backup. Require unloaded packages
to avoid invalidating resident disk digests. Explicitly recover interrupted
file replacements from their deterministic backups.

Depends on Stage 3. Extend [canonical resave](../../../Runtime/Assets/Packages/AssetPackages.md#compatibility-and-canonical-resave)
with an explicit map-extension operation.

- [x] Provide a read-only preview listing old and new paths, selected roles,
  conflicts and skipped files. Exclude generated outputs. Recheck fingerprints,
  Dirty state, writability and destination availability at apply time.
- [x] Stage and verify each replacement as a single package operation. Protect
  the old main file and shared bulk bytes until verification succeeds. Publish
  one Registry update and retire the old name without exposing duplicate entries.
  Restore the original closure and Registry state on failure.
- [x] Inject failures during write, replacement and verification. Test cancellation
  between packages, recovery after interruption and repeat execution. Compare
  identities, dependencies, export paths and hard and soft references before
  and after migration, including packages with external bulk data.
- [x] Apply the reviewed selection to repository-owned maps and update physical
  fixtures and tooling references. Keep legacy compatibility fixtures intact.

Exit when migrated maps have exactly one main file, a second preview proposes
no further changes for that selection and rollback tests preserve original bytes.

### Stage 5: Verify integration and publish contracts

Depends on Stage 4. Follow the [build](../../../Agents/BuildAndRun.md) and
[test](../../../Agents/Testing.md) workflows throughout. Validate affected owners and
consumers across all projects declared in `Durin.dworkspace`.

- [x] Exercise editor startup, map selection, Save As, PIE, travel, streaming,
  partitioned Cook and staged runtime startup with mixed legacy and new content.
  Confirm generated cells stay out of authored map selection.
- [x] Record tested revisions, selections, results and remaining limitations
  here. Reuse applicable evidence under the [test execution policy](../../../Agents/Testing.md#choose-execution).
- [x] Update the owning package, object persistence, Registry, level, Cook and
  [resave guide](../../../Editor/Guides/CanonicalResave.md) documents. Validate the
  changed documentation and complete the plan under the [plan rules](../../AGENTS.md).

Exit when the compatibility table has passing evidence, the migration procedure
is reproducible and no implementation or documentation gates remain open.

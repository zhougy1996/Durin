# UE Asset Editing and Cook Alignment Plan

Summary: Use AssetManager for Cook policy, project settings for configuration references and ordinary package saves for redirector repair.

Last reviewed: 2026-12-19

Status: Archived
Completed: 2026-12-19

## Current Status

Stages 0–5 complete. The previous
[Asset Reference Simplification](AssetReferenceSimplification.md) removed
standalone traversal and provider-supplied package writes. Editor Fix Up now uses ordinary saves.

### Stage 5 evidence

Windows at `4385dd8f3` plus this stage. Compared UE 5.8 AssetRenameManager,
AssetFixUpRedirectors, CookOnTheFlyServer and AssetManager. No open gates.

| Before | Final owner and migration |
| --- | --- |
| One LevelEditor registration, IAssetReferenceStore, handle, five record types and seven free functions | Zero registrations. AssetTools edits three project keys through the settings store. AssetManager.ModifyCook handles additional roots. |
| Public mapping, RewriteAssetPackageReferences and FingerprintAssetPackageBytes, private staging and FixupPackageAliases | No editor byte writer. IAssetTools::FixupReferencers uses the rename manager and ordinary saves. Cook alone remaps output packages. AssetTools keeps failure backups only for retiring aliases. |
| FindRedirectorsTo scanned all packages, plus a separate repair graph and occurrence cache | Use snapshot References.FindReferencers and filter Redirect. Group selections by common owners. Re-read ambiguous exports. Refresh snapshots after publication. |
| Loaded soft collection per target package | CollectLoadedAssetPackageSoftReferences takes the owner and output only. The editor filters exact paths in one traversal. External C++ callers must migrate and rebuild. |
| Separate delete snapshots and repeated lookups | AssetDeleteModel shares one analysis snapshot, rejects revision changes and performs independent live and file checks at commit. Outside companion checks run only for relevant selections. |

- Win64-Debug-DurinEditor passed all 13 targets in `Build/stage01-ue5b.log`.
  This is the Stage 0 set with ProjectAssetReferencesTests replacing
  AssetReferenceStoreTests, plus PackageRegistryContractTests and
  ContentBrowserDataTests. LevelEditor, MaterialEditor, DurinAssetTool,
  DurinLauncher and RoadWeaverEditor built, as did SandboxGameReceipt in
  Win64-Debug-DurinGame. No compatibility wrappers or production test hooks
  were added.
- RetryFixupReopenAndCook uses the in-process test shader module. A read-only
  project write retained the old map. Retry and runtime restart verified
  alias removal, game and editor maps, exact data and sibling exports.
  Two game Cooks selected the map, data and plugin package, with manager
  provenance, three hits on retry and identical manifests. Missing, wrong-type
  and NeverCook selections preserved the previous generation.
- Independent Sandbox processes in `Build/Alignment5/Cooked` matched all ten
  Stage 0 packages, zero omissions or failures, and the GrayboxPawn chain
  from Game.DefaultData through PlayerPawnDefaults.Mesh. Zero then ten hits,
  5,939,099 bytes reused. All 20 published files matched between runs and
  after rejection of /Game/AlignmentMissingRoot. Manifest SHA-256 was
  `AF0FFA07A0DA0D6BD2B83F4DE7D2CF6AAC199F18DA8F8300B743B58ECB9FECE5`.
- Compared all 18 manifest entries to Stage 0. Ten packages, four bulk
  payloads, registry and shader library matched. CookState also matched.
  Only RuntimeCook.json and ExportEvidence.json changed, specifically
  TargetReceiptSha256, CookCompatibility and Host.CookCompatibility.
  Plugin selection, startup configuration and mounts were unchanged.
  Logs are under `Build/align5*.log` with hashes in `Build/align5hashes.json`.

### Stage 4 evidence

At `c39df0949` plus this stage, Engine, Sandbox and RoadWeaver have no
consumer of the old byte rewrite, fingerprint export, mapping type, alias
mode or staging protocol. CanonicalizeCookOutput owns its internal package
remap. Editor callers keep mutation admission, identity publication and
loaded soft reference collection. Outside tools must migrate to object
editing and saving or use Cook for output generation.

- AssetTools checks the header and loaded digest before recovery capture,
  validates project bytes before updating settings and uses native removal
  for ownership and revision checks. Recheck writable files and hashes after
  release callbacks. Keep alias backups on failure and fence partial removal.
- The eleven editor targets passed across two runs. After correcting the
  missing recovery directory check on Windows, all four affected targets
  passed again. Built LevelEditor, MaterialEditor, DurinAssetTool, DurinLauncher,
  RoadWeaverEditor and the game SandboxGameReceipt.

### Stage 3 evidence

Windows at `9c49c8610` plus this stage. Compared the local UE 5.8
AssetFixUpRedirectors.cpp discovery, load, rename, save and deletion sequence.
The editor has no caller of RewriteAssetPackageReferences. Alias preimages
remain for recovery. Shared owners save once per group.

- The eleven Win64-Debug-DurinEditor targets passed. Coverage includes chain
  resolution, mixed siblings, retention, pinned and read-only deletion, settings
  failure, a locked second save and retry, and a dirty hard reference absent
  from the disk index. A read-only alias was reopened before retrying deletion.
- A custom serializer and external bulk sibling exposed a loader issue. Explicit
  native fields now load by matching their tag and checking struct versions
  separately. Reopen verified native scalar, hard and soft values, zero false
  discards and identical companion bytes. Removed fields still skip dependencies.
- LevelEditor, MaterialEditor, DurinAssetTool and the Win64-Debug-DurinGame
  SandboxGameReceipt built. Sandbox clean and incremental Cook in
  `Build/Alignment3/Cooked` produced ten packages, zero then ten hits and
  5,939,099 reused bytes. Both manifest hashes were
  `A1A3600AA908EFC81E9345DCAB061D5DEEEB9D868168964C0C9FEC33BB57EF1E`.
  Stage 1 package payloads and the GrayboxPawn reason were unchanged.
  Only the manifest and two JSON snapshots differed among published files.
  Changed JSON keys were CookCompatibility and TargetReceiptSha256.

### Stage 2 evidence

Windows at `6df9286f1` plus this stage. No store registration, dispatch,
contribution or test-double consumers remain in Engine, Sandbox or RoadWeaver.
ProjectAssetReferencesTests replaces AssetReferenceStoreTests and no longer
compiles LevelEditor private code. External extensions using the retired
mutation provider API must now maintain their own data.

- The Stage 0 selection with the renamed target passed across Win64-Debug-DurinEditor
  runs. The first run found stale fixture state and retry fencing after an
  unsuccessful settings write. The affected four asset and editor targets were
  rerun after correcting that behavior. The settings target passed again
  after correcting package sort expectations for the real /Game mount.
- Tests use the active project and actual file edits. A read-only failure
  preserves the alias and its byte-identical recovery copy. A committed
  settings write followed by invalid collision configuration retains the
  alias until retry reloads the repaired file. Tests also cover both delete
  scopes, exact siblings, invalid startup settings and cross-mount rejection.
- LevelEditor, MaterialEditor and DurinAssetTool built together.
  Win64-Debug-DurinGame SandboxGameReceipt built successfully.

### Stage 1 evidence

Windows at `27f89bf59` plus these changes. All eleven Stage 0 targets passed
together on Win64-Debug-DurinEditor. AssetReferenceStoreTests passed again
after tightening the per-run call checks. Its RetryFixupReopenAndCookWithoutEditorStore
case passed alone. Later edits touched only that test and documentation.

- CookCoordinator and FCookDependencyDiscovery no longer include or dispatch
  mutation stores. The workspace has no remaining bCookRoot, bForCook, filtered
  registration or RootClass diagnostic users. ExpectedClass remains for editor
  deletion. The reentrant capture and self-retirement cases still run.
- The reopened fixture selects Tests::DPluginCookManager by configuration.
  It uses a mounted extension content directory and a test shader module.
  Base rules apply. Ordinary, explained incremental and dry runs each invoke
  ModifyCook once and select Defaults, Levels/New and Extras/Plugin. The
  explanation names AssetManager.ModifyCook. Missing, wrong-type and NeverCook
  selections preserve the last manifest. Switching to the game default removes
  the plugin root and deduplicates the result. This exercises policy after
  mounting. It does not test plugin descriptor admission.
- Win64-Debug-DurinGame SandboxGameReceipt rebuilt successfully. Independent
  Sandbox Cook under `Build/Alignment1/Cooked` retained all ten packages and
  the Stage 0 GrayboxPawn explanation. Zero then ten hits, 5,939,099 bytes
  reused, zero failures or omissions. Clean and incremental SHA-256 for the
  manifest was `6932C1B4D76CA61C5CBBB3E9A36BA995A1930862D20FDC558C757317A500C519`.
  Compared to Stage 0, only the manifest and its two JSON snapshots changed
  among published files. JSON differences were limited to CookCompatibility
  and TargetReceiptSha256, including the host compatibility entry.

### Stage 0 evidence

Windows at `8add52484`, Win64-Debug-DurinEditor. AssetReferenceStoreTests, AssetPackageTests, AssetCookTests, EditorOperationTests, ContentBrowserWorkflowTests, CookFunctionalTests, WorldTests, SandboxGameplayTests, GameExportContractTests, PrimaryAssetTests, MaterialFunctionTests
all passed together, including invalid settings preserving the previous
generation. The matching Win64-Debug-DurinGame SandboxGameReceipt from the
previous plan remains applicable. Only tests and documentation changed since
that product build. The standalone tool admitted the receipt on both runs.

- Clean and incremental Sandbox runs under `Build/Alignment0/Cooked` selected
  DefaultCubeSky, Box, Sphere, DefaultSkyCube, DefaultStudioCube,
  PlayerPawnDefaults, GrayboxStage15, GrayboxPawn, VT_Cloud_Base_Voronoi_128
  and VT_Cloud_Detail_Voronoi_64. No omissions or failures. GrayboxPawn came
  from Game.DefaultData via PlayerPawnDefaults.Mesh. Zero then ten hits,
  5,939,099 bytes reused. Both manifests had SHA-256
  `B5DB2E538DF17603E8E622470A6B9D7618983F911C66853CD6730C1F4306B91D`.
- Engine, Sandbox and RoadWeaver source, tests and build files show one
  production registration in LevelEditorModule, no independent plugin
  producer and only AssetRedirectorFixup calling RewriteAssetPackageReferences.
  Out-of-tree callers must drop the registration filter argument. Move root
  selection to the configured manager, validate typed inputs there and call
  base policy. Independent provider registration for Cook will be removed.
  ExpectedClass remains necessary for partial map deletion.

| Current coverage and ownership | Migration or retirement |
| --- | --- |
| PackageTests reentrant registration and self-retirement | Keep editor capture protection until Stage 2. Retire the captured Cook store lifetime test when discovery receives only owned package names. |
| PackageTests canonical published bytes, redirected roots and changing selection | Use explicit roots for package identity and a configured manager for changing roots. CookedAssetTests keeps limits and first failure. Replace unknown provider class with typed settings and manager validation. |
| FactoryTests shared capture and external edit, ContentBrowserModelTests fingerprint | Replace capture counts with a coordinated YAML edit and actual stale-file checks. Keep rejection at save and confirmation. |
| ProjectSettingsReferenceStoreTests shared maps, exact sibling, warnings, host parity, retry and reopen | Retain real settings fixtures. Move only extra root selection to manager policy. |
| PackageTests injected write failure, hard/soft/external repair, two-hop map route | Keep backup and retry with real settings failure, reload referencers and inspect persisted targets. |

Repair trace from code and passing cases, without inferring physical writes
from scan counts. RenameAndPersist saves the destination before changed
referencers. Explicit FixupRedirectorGroup requests hard saves too.
Mixed selections save the surviving package after live and persisted checks.
Whole-package chains enter FixupPackageAliases, where only remaining matching
edges contribute byte rewrites. It rechecks source bytes, applies settings
and verifies before removal. Dirty hard referencers are saved, read-only
or unloadable participants retain aliases, and failed store publication
retains backups. Shared keys and exact siblings survive reopen. Cook tests
cover bundles, cycles and exclusions separately. Isolating the ordinary
writer for custom serialization, cycles and bulk preservation remains the
Stage 3 gate. Existing combined success does not prove it can work alone.

## Goal

Give each operation one owner. A project setting should require a typed
setting and its consumers. A Cook rule should require a change to existing
manager policy. A normal reference repair should use the same loader and
writer as an editor save. Remove unused extension points together with their
callers, test doubles and lifetime machinery.

### Source comparison and decisions

UE paths below are relative to `D:/Programs/UE_5.8/Engine/Source`. Use symbols
to locate the corresponding code if line numbers move.

| Responsibility | Local UE 5.8 reference | Durin decision |
| --- | --- | --- |
| Authored map references | `Runtime/EngineSettings/Classes/GameMapsSettings.h` 159, 209 and `Private/EngineSettingsModule.cpp` GetGameDefaultMap, FixMapAssetRef | Let existing settings code own parsing and persistence. Preserve Durin's package-valued maps and unique-world lookup even when the export name differs from the leaf. |
| Root policy | `Editor/UnrealEd/Private/CookOnTheFlyServer.cpp` GetGameDefaultObjects, CollectFilesToCook and `Runtime/Engine/Private/AssetManager.cpp` ModifyCook, ModifyCookReferences | Read game defaults explicitly. Use the configured manager for additional packages and managed edges. |
| Dependency discovery | `Editor/UnrealEd/Private/Cooker/CookRequestCluster.cpp` 1862–1880 | Preserve distinct game, editor and soft dependencies. Keep Durin's existing discovery and build-input validation. |
| Finding and updating references | `Developer/AssetTools/Private/AssetRenameManager.cpp` 843, 1581 | Query the reverse index, match exact objects in loaded packages and share soft path updates between Rename and Fix Up. |
| Saving and deleting | `Developer/AssetTools/Private/AssetFixUpRedirectors.cpp` 598, 686, 863, 875, 983 | Find, load, repair, save, verify and only then remove eligible redirectors. Track failures per affected group. |

UE is a guide to ownership and sequencing. Durin keeps automatic YAML repair,
warnings by key, mixed packages, exact object paths, recovery evidence and
safe retries. These are local requirements. Preserve existing YAML, DAST,
BulkData, Cook state and output formats. Leave source control integration,
general reflection changes, new plugin registries and a new transaction
framework outside this work.

### Ownership after migration

- Runtime Engine settings own the existing YAML reader, typed access and
  update serialization. AssetTools owns editor decisions and uses those
  settings directly. No AssetTools dependency on LevelEditor.
- AssetManager selects additional roots. CookCoordinator admits game defaults
  and runs policy. FCookDependencyDiscovery consumes package roots and policy.
  Plugin admission, target receipts and runtime plugin snapshots stay separate.
- AssetRegistry finds candidates. Loaded objects supply exact editable values.
  SavePackage persists them. The editor verifies remaining persisted references
  and live owners before deleting an alias. Cook and offline inspection keep
  their own read-only file validation.

## Implementation Stages

### Stage 0: Establish behavior and migration boundaries

Depends on the completed simplification work. Produce an evidence table in
Current Status before removing interfaces.

- [x] Audit Engine, Sandbox and RoadWeaver source and tests from
  `Durin.dworkspace`, including build files, public includes and plugin
  registrations. Record production users separately from tests. At planning
  time LevelEditorModule is the sole production store registration. Identify
  any independent plugin root contributor or byte-rewrite caller added since.
  Record the source break for out-of-tree providers and their migration path.
- [x] Trace AssetOperations.cpp RenameAndPersist and FixupRedirectorGroup
  through AssetRedirectorFixup.cpp. For each scenario below record which
  path rewrites which package, which save commits and what remains on failure.
  Check residual aliases after ordinary save. A second scan alone does not
  prove a second write.
- [x] Map every provider-based assertion in PackageTests, CookedAssetTests,
  FactoryTests, ContentBrowserModelTests and ProjectSettingsReferenceStoreTests
  to a real settings, package or manager fixture, or justify retirement of a
  protocol-only case. Preserve failure injection at the operation it exercises.
- [x] Establish native and standalone Sandbox baselines using the coverage
  below. Record revision, preset, selected cases, package set, root explanations,
  manifest digest, incremental hits and prior-output behavior on failure.
  Keep raw files under `Build/`. Reuse verified earlier runs for unchanged inputs.

| Case | Evidence required after fresh load |
| --- | --- |
| Pure package alias, two-hop chain, multiple selected aliases, cycle | Canonical target or explicit failure, no deletion on unresolved chains |
| Two exports, one renamed within a package or moved across packages | Exact hard and soft destinations, unaffected sibling, ambiguous package-only owner retains alias |
| World with a nonmatching leaf, shared game/editor map, distinct editor map | Correct unique world, one coordinated YAML update, no editor-only game root |
| Tagged, nested, custom serialized references and bulk companions | Reopen from disk, check values, placement and payload bytes, preserve unrelated data |
| Dirty, unloaded, unloadable, read-only, externally edited or failed save | No silent overwrite, useful diagnostic, valid alias and retry, recovery copy where previously promised |
| Explicit, managed and plugin-supplied roots, bundles, NeverCook | Same selection and meaningful explanations with and without tracing |

Exit when each behavior has an owner and a test. Resolve any new production
consumer before deleting its route. Record a narrow exception if the platform
cannot reproduce a case.

### Stage 1: Route additional Cook roots through AssetManager

Depends on Stage 0. Remove the runtime dependence of Cook on mutation stores.

- [x] Keep explicit roots and the existing Game.DefaultLevel and Game.DefaultData
  resolution in CookCoordinator.cpp. Validate exact object and class before
  converting to a package. Use configured DAssetManager::ModifyCook for
  additional required roots and ModifyCookReferences for per-package edges.
  Preserve base rules, rule conflicts, deduplication, bounds and deterministic
  order. Confirm ExplainCookRules invokes the same policy once.
- [x] Migrate the synthetic plugin root to a test manager selected through
  AssetManagerSettings and ResolveManagerClass. Exercise a root in enabled
  plugin content and a changing selection across runs. Keep the stock Sandbox
  manager. A plugin providing content can be selected by project policy.
  Independent provider registration is an intentional API removal. If the
  audit finds a real producer, migrate its policy before removing registration.
- [x] Check ordering explicitly. Previously external roots entered Acquire
  after ModifyCook. A mandatory root conflicting with NeverCook must still
  fail before publication. Preserve missing target and wrong-class rejection
  at the owner, plus root provenance through existing tracing. Do not convert
  all managed dependencies into required roots.
- [x] Remove the external capture argument from Acquire and all call sites,
  including direct tests. Remove Cook-only occurrence fields, bForCook and
  editor-only registration filtering once unused. Keep editor stores working
  until Stage 2. Remove retirement tests for Cook only when their guarantees
  no longer apply. Leave plugin snapshot generation intact.

Exit when ordinary, explained and dry-run selection agree, the manager fixture
includes the extra package and excludes Editor.StartupMap, invalid roots leave
the previous output intact, and Cook has no mutation-store symbols.

### Stage 2: Return project references to settings owners

Depends on Stage 1. Replace the sole production store and remove its protocol
in the same stage.

- [x] Move the useful logic from ProjectSettingsReferenceStore.cpp to the
  existing settings implementation and private AssetTools call sites. Reuse
  FProjectGameSettingsStore, DGameMapsSettings and BuildReferenceUpdate.
  Read the current document once per analysis. Use named fields and existing
  redirect mappings. Avoid a generic key descriptor, callback registry or
  replacement snapshot interface.
- [x] In AssetRenameReferences, AssetOperations and AssetRedirectorFixup,
  check the old exact export for DefaultData and the resolved world for each
  map key. Validate class and editor mount. Preserve malformed unrelated
  settings, unknown YAML keys and siblings. Never infer an export from a
  package leaf or redirect an ambiguous package owner.
- [x] Prepare one YAML edit for all affected keys. Recheck the original file
  before committing, write atomically, reload the active project and verify
  destinations before alias removal. Keep the alias on failure. On committed
  write followed by reload failure, retry from disk without replaying stale
  bytes. Preserve read-only and missing-file behavior.
- [x] Use the same matching rules in AssetDeleteModel and AssetDeletion.
  Report distinct affected keys in feedback and confirmation. Allow confirmed
  deletion and invalidate stale confirmation on relevant file changes. Check
  partial selections and whole packages independently.
- [x] Remove LevelEditor registration, IAssetReferenceStore, its handles,
  snapshots, contributions, revision dispatch, registry files and test doubles.
  Remove only orphaned headers, dependencies and build entries. Retain real
  file-change tests in place of registration callbacks. Rename test targets
  only if their names become misleading and update test selection accordingly.

Exit when editing works without LevelEditor registration, one read-only
failure followed by retry repairs all intended keys, stale confirmation is
rejected and a workspace search finds no remaining store consumers.

### Stage 3: Repair redirectors through loaded objects and ordinary saves

Depends on Stage 2. Establish the working replacement before removing the
old implementation. Keep a single editor path at the end of this stage.

- [x] Reuse FAssetRenameManager and FixupRedirectorGroup. Resolve the final
  destination of each selected redirector, reject cycles and group overlapping
  repairs. Persist destinations first. Query FindReferencers for each affected
  package, include relevant loaded objects and deduplicate by owning package.
  Hold objects alive until serialization finishes.
- [x] Check writable mounts, dirty state and source identity before editing.
  Load unloaded candidates with the ordinary loader. Verify that hard
  references resolve to the destination and get resaved even if only the
  serialized import changed. Apply exact old-to-final soft paths through the
  existing rename serializer. Handle already loaded hard references and
  custom serialization explicitly. Never assume that loading repairs a soft path.
- [x] Save changed referencers through FEditorFileUtils::PromptForCheckoutAndSave
  and normal package persistence. Batch shared referencers where possible.
  Check save results and registry publication separately. Preserve writable
  user edits, file-change detection and existing recovery copies. Test with
  the byte writer bypassed before deleting any code. Avoid a permanent mode
  switch or silent fallback to the old writer.
- [x] Apply the settings edit after required saves. Refresh affected registry
  entries and check current persisted edges and live owners. Respect
  LeaveFixedUpRedirectors. For deletion, retain unselected siblings, save
  mixed packages normally and use existing package removal for empty packages.
  Keep aliases on pending projections, remaining references or uncertain ownership.
- [x] For partial failure, report failed packages and recovery paths. Keep
  committed saves, preserve a resolvable redirector and retry from current
  state. Demonstrate failure after the first successful save, failure during
  settings write and failure while removing the alias. Reopen and retry each.
  Do not claim a cross-file atomic transaction.

Exit when the Stage 0 repair matrix passes without editor byte rewrites.
If a supported package only works through the byte path, fix its load,
reference visitation or save behavior first. Record a blocker and keep the
affected path until coverage passes. A warning alone cannot replace a
previously successful repair.

### Stage 4: Remove redundant byte rewriting and transaction state

Depends on successful Stage 3 coverage. Reduce the implementation to the
checks still needed at actual write and deletion boundaries.

- [x] Remove the unused byte staging and publication branches in
  AssetRedirectorFixup.cpp, including FFixupPackageState and obsolete portions
  of FAssetRedirectorFixupState. Remove FixupPackageAliases and its mode if
  no other caller remains. Keep the public redirector retention option.
- [x] Check RewriteAssetPackageReferences, FAssetPackageReferenceMapping,
  FingerprintAssetPackageBytes and helpers in PackageEditing.h and
  AssetPackageEditing.cpp across all projects. Delete unused functions and
  exports. Keep shared loaded-reference collection, mutation guards, ordinary
  package staging, BulkData handling and read-only inspection where used.
- [x] Map each remaining check to a failure it prevents. Retain source-change
  checks at write time, stale delete confirmation, user-visible recovery
  evidence and registry fencing on publication failure. Remove duplicate
  comparisons and private pre/post images only after normal persistence
  demonstrates the same required recovery behavior. Keep Cook publication
  checks independent.
- [x] Replace tests of private staging structures with assertions on saved
  contents, failure diagnostics, backups and retry. Remove obsolete fixtures,
  headers and build entries. Search for indirect consumers of changed public
  headers and rebuild affected tools and hosts.

Exit when no editor operation invokes the byte writer, no unused public
rewrite contract remains and failure tests pass through real saves.
Record any remaining independent utility and its concrete caller.

### Stage 5: Consolidate reference queries and verify integration

Depends on Stage 4. Keep the existing index as the starting point for package
queries and prove the final behavior across consumers.

- [x] Audit AssetRenameReferences.cpp, AssetOperations.cpp, AssetDeletion.cpp
  and AssetDeleteModel.cpp. Use FindReferencers for candidate lookup. Reuse
  a current catalog snapshot within analysis and refresh after writes.
  Keep exact disk reads only when the index cannot distinguish exports or
  establish freshness. Retain live-object checks for unsaved references.
  Remove redundant full scans and unused caches. Avoid a second graph.
- [x] Repeat one integrated scenario with a renamed map, exact data export
  and sibling, distinct editor startup map and manager-selected plugin asset.
  Fail one settings write, retry, unload, reopen, verify exact objects and
  absence of the old alias, then run two game Cooks without editor services.
  Check membership, provenance, hits and byte-identical unchanged manifests.
- [x] Compare real Sandbox clean and incremental runs with Stage 0. Check
  package and bulk hashes, registry, shader library, explanations and omitted
  packages. Investigate cross-build manifest differences by entry, including
  target receipts and plugin snapshots. Verify invalid roots cannot replace
  the last good generation. Keep process-level evidence separate from tests
  using an in-process shader double.
- [x] Record before/after production registrations, public types and functions,
  repair entry points and remaining exceptional paths with owners. Review
  the final diff for compatibility wrappers, unused abstractions and test-only
  production hooks. Update the owning documents below and close passed gates
  with revision, selections, evidence applicability and outstanding issues.

Exit when all required behavior is verified and each retained abstraction
has a concrete consumer. Close the plan only after validation passes.

## Validation and handoff

Use the [build workflow](../../../Agents/BuildAndRun.md) and
[test workflow](../../../Agents/Testing.md). Confirm registered targets at execution
time. Batch compatible targets and reuse passing results for unchanged inputs
under the [result reuse policy](../../../Agents/Testing.md#choose-execution).

| Change | Initial coverage |
| --- | --- |
| Stage 0 and final integration | Union of applicable rows below on Win64-Debug-DurinEditor and a matching Win64-Debug-DurinGame SandboxGameReceipt |
| Manager rules and Cook discovery | PrimaryAssetTests, AssetCookTests, AssetPackageTests, CookFunctionalTests, AssetReferenceStoreTests, GameExportContractTests |
| Project settings and editor operations | AssetReferenceStoreTests or successor, EditorOperationTests, ContentBrowserWorkflowTests, WorldTests, SandboxGameplayTests |
| Package repair, public headers and index | AssetPackageTests, EditorOperationTests, ContentBrowserWorkflowTests, MaterialFunctionTests and discovered direct or transitive consumers |
| Standalone publication | DurinAssetTool with Sandbox/Sandbox.dproject, isolated output under Build, clean then unchanged incremental, explain /Game/Models/GrayboxPawn via PlayerPawnDefaults.Mesh |

Build uncovered editor, tool and game consumers separately. Check RoadWeaver
for new users at each shared API change. Expand to a broad build or test gate
only if the affected graph or ABI cannot be bounded, documenting the risk.
Update [Cooking](../../../Runtime/Assets/Build/Cooking.md),
[Primary Asset Management](../../../Runtime/Assets/Packages/PrimaryAssetManagement.md),
[Asset Catalog and Mutation](../../../Runtime/Assets/Packages/AssetCatalogAndMutation.md)
and [Workspace Projects](../../../Workspace/WorkspaceProjects.md) as their behavior
changes. Follow the [documentation workflow](../../../Agents/Documentation.md).
